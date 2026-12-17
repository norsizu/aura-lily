#include "music_player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "audio_pipeline.h"
#include "music_library.h"
#include "sd_card.h"
#include "network/ws_client.h"
#include "esp_audio_simple_player.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#define MUSIC_ROOT_DIR "/sdcard/music"
#define MUSIC_DIRECTORY_MAX_LEN 16
#define MUSIC_QUEUE_WATERMARK_BYTES (128 * 1024)
#define MUSIC_TTS_WAIT_TIMEOUT_MS 8000
#define MUSIC_NVS_NAMESPACE "music"
#define MUSIC_NVS_KEY_MODE "mode"
#define MUSIC_SHUFFLE_HISTORY_LEN 16

static const char *TAG = "music_player";

static esp_asp_handle_t s_player = NULL;
static SemaphoreHandle_t s_mutex = NULL;

static music_library_t s_library = {0};
static bool s_library_initialized = false;
static bool s_library_scanned = false;

static int *s_playlist = NULL; /* PSRAM array of indices into s_library.tracks */
static size_t s_playlist_count = 0;
static int s_playlist_pos = -1;

static int s_shuffle_history[MUSIC_SHUFFLE_HISTORY_LEN];
static size_t s_shuffle_history_count = 0;

static char s_selected_folder[MUSIC_LIBRARY_FOLDER_MAX] = "";
static char s_music_directory[MUSIC_DIRECTORY_MAX_LEN] = "music";
static bool s_auto_next_enabled = true;

static volatile bool s_running = false;
static volatile bool s_paused = false;
static volatile bool s_stop_requested = false;
static volatile bool s_transitioning = false;
static volatile bool s_pending_play = false;
static volatile bool s_pending_auto_next = false;
static volatile bool s_wait_for_tts_window = false;
static volatile bool s_wait_observed_audio = false;
static int64_t s_pending_play_requested_ms = 0;
static volatile bool s_resume_after_interaction = false;
static volatile bool s_interaction_paused = false;
static volatile bool s_storage_locked = false;
static volatile uint32_t s_control_seq = 0;
static music_mode_t s_mode = MUSIC_MODE_SEQUENTIAL;

static char s_active_track_path[MUSIC_LIBRARY_PATH_MAX] = "";
static char s_active_track_title[160] = "";
static char s_active_track_folder[64] = "";
static uint32_t s_active_track_duration_ms = 0;
static uint32_t s_active_track_file_size = 0;
static int s_active_library_index = -1;

static uint32_t s_elapsed_accum_ms = 0;
static int64_t s_segment_start_ms = 0;

static void bump_control_seq(void)
{
    __atomic_add_fetch(&s_control_seq, 1, __ATOMIC_SEQ_CST);
}

static bool is_valid_mode(music_mode_t mode)
{
    return mode == MUSIC_MODE_SEQUENTIAL ||
           mode == MUSIC_MODE_SHUFFLE ||
           mode == MUSIC_MODE_REPEAT_ONE;
}

static void load_mode_from_nvs(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(MUSIC_NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        s_mode = MUSIC_MODE_SEQUENTIAL;
        return;
    }
    uint8_t val = 0;
    if (nvs_get_u8(nvs, MUSIC_NVS_KEY_MODE, &val) == ESP_OK && is_valid_mode((music_mode_t)val)) {
        s_mode = (music_mode_t)val;
    } else {
        s_mode = MUSIC_MODE_SEQUENTIAL;
    }
    nvs_close(nvs);
}

static esp_err_t save_mode_to_nvs(music_mode_t mode)
{
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open(MUSIC_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(nvs, MUSIC_NVS_KEY_MODE, (uint8_t)mode);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return err;
}

static esp_err_t ensure_library_allocated_locked(void)
{
    if (!s_library_initialized) {
        esp_err_t err = music_library_init(&s_library, MUSIC_LIBRARY_MAX_TRACKS, MUSIC_LIBRARY_MAX_FOLDERS);
        if (err != ESP_OK) {
            return err;
        }
        s_library_initialized = true;
    }
    if (!s_playlist) {
        s_playlist = (int *)heap_caps_calloc(MUSIC_LIBRARY_MAX_TRACKS, sizeof(int),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_playlist) {
            s_playlist = (int *)calloc(MUSIC_LIBRARY_MAX_TRACKS, sizeof(int));
        }
        if (!s_playlist) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

static void freeze_elapsed_locked(void)
{
    if (s_segment_start_ms > 0) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms > s_segment_start_ms) {
            s_elapsed_accum_ms += (uint32_t)(now_ms - s_segment_start_ms);
        }
        s_segment_start_ms = 0;
    }
}

static void sync_active_track_metadata_locked(int playlist_pos)
{
    if (playlist_pos < 0 || playlist_pos >= (int)s_playlist_count) {
        s_playlist_pos = -1;
        s_active_library_index = -1;
        s_active_track_path[0] = '\0';
        s_active_track_title[0] = '\0';
        music_library_utf8_copy(s_active_track_folder, sizeof(s_active_track_folder), s_selected_folder);
        s_active_track_duration_ms = 0;
        s_active_track_file_size = 0;
        return;
    }

    int lib_idx = s_playlist[playlist_pos];
    if (lib_idx < 0 || lib_idx >= (int)s_library.count) {
        return;
    }
    const music_track_t *tr = &s_library.tracks[lib_idx];
    s_playlist_pos = playlist_pos;
    s_active_library_index = lib_idx;
    strncpy(s_active_track_path, tr->path, sizeof(s_active_track_path) - 1);
    s_active_track_path[sizeof(s_active_track_path) - 1] = '\0';
    music_library_utf8_copy(s_active_track_title, sizeof(s_active_track_title), tr->title);
    music_library_utf8_copy(s_active_track_folder, sizeof(s_active_track_folder), tr->folder);
    s_active_track_duration_ms = tr->duration_ms;
    s_active_track_file_size = tr->file_size;
}

static void rebuild_playlist_locked(const char *preserve_path)
{
    s_playlist_count = 0;
    s_playlist_pos = -1;
    s_shuffle_history_count = 0;

    bool filter_folder = (strcmp(s_music_directory, "music") == 0) && (s_selected_folder[0] != '\0');
    int matched_pos = -1;

    for (size_t i = 0; i < s_library.count && s_playlist_count < MUSIC_LIBRARY_MAX_TRACKS; i++) {
        if (filter_folder && strcasecmp(s_library.tracks[i].folder, s_selected_folder) != 0) {
            continue;
        }
        if (preserve_path && preserve_path[0] != '\0' &&
            strcmp(s_library.tracks[i].path, preserve_path) == 0) {
            matched_pos = (int)s_playlist_count;
        }
        s_playlist[s_playlist_count++] = (int)i;
    }

    if (matched_pos >= 0) {
        sync_active_track_metadata_locked(matched_pos);
    } else if (s_playlist_count > 0) {
        s_playlist_pos = 0;
        sync_active_track_metadata_locked(0);
    } else {
        sync_active_track_metadata_locked(-1);
    }
}

static esp_err_t rescan_tracks_locked(bool preserve_active)
{
    esp_err_t err = ensure_library_allocated_locked();
    if (err != ESP_OK) {
        return err;
    }
    if (!sd_card_is_mounted()) {
        s_library.count = 0;
        s_library.folder_count = 0;
        rebuild_playlist_locked(NULL);
        return ESP_ERR_INVALID_STATE;
    }

    char prev_path[MUSIC_LIBRARY_PATH_MAX] = "";
    if (preserve_active && s_active_track_path[0] != '\0') {
        strncpy(prev_path, s_active_track_path, sizeof(prev_path) - 1);
        prev_path[sizeof(prev_path) - 1] = '\0';
    }

    char root_dir[MUSIC_LIBRARY_PATH_MAX];
    snprintf(root_dir, sizeof(root_dir), "/sdcard/%s", s_music_directory);
    bool scan_subfolders = (strcmp(s_music_directory, "music") == 0);
    err = music_library_scan(&s_library, root_dir, scan_subfolders);
    s_library_scanned = (strcmp(s_music_directory, "music") == 0);

    if (scan_subfolders && s_selected_folder[0] != '\0') {
        bool folder_exists = false;
        for (size_t i = 0; i < s_library.folder_count; i++) {
            if (strcasecmp(s_library.folders[i], s_selected_folder) == 0) {
                /* Normalize case to scanned folder name. */
                music_library_utf8_copy(s_selected_folder, sizeof(s_selected_folder), s_library.folders[i]);
                folder_exists = true;
                break;
            }
        }
        if (!folder_exists) {
            s_selected_folder[0] = '\0';
        }
    }

    rebuild_playlist_locked(prev_path[0] ? prev_path : NULL);
    return err;
}

static void push_shuffle_history_locked(int pos)
{
    if (pos < 0) {
        return;
    }
    if (s_shuffle_history_count > 0 && s_shuffle_history[s_shuffle_history_count - 1] == pos) {
        return;
    }
    if (s_shuffle_history_count >= MUSIC_SHUFFLE_HISTORY_LEN) {
        memmove(&s_shuffle_history[0], &s_shuffle_history[1],
                sizeof(s_shuffle_history[0]) * (MUSIC_SHUFFLE_HISTORY_LEN - 1));
        s_shuffle_history_count = MUSIC_SHUFFLE_HISTORY_LEN - 1;
    }
    s_shuffle_history[s_shuffle_history_count++] = pos;
}

static int choose_random_pos_locked(int avoid_pos)
{
    if (s_playlist_count == 0) {
        return -1;
    }
    if (s_playlist_count == 1) {
        return 0;
    }
    uint32_t rnd = esp_random();
    int index = (int)(rnd % s_playlist_count);
    if (index == avoid_pos) {
        index = (index + 1 + (int)((rnd >> 8) % (s_playlist_count - 1))) % (int)s_playlist_count;
    }
    return index;
}

static int choose_next_pos_locked(bool manual_step)
{
    if (s_playlist_count == 0) {
        return -1;
    }
    if (!manual_step && s_mode == MUSIC_MODE_REPEAT_ONE &&
        s_playlist_pos >= 0 && s_playlist_pos < (int)s_playlist_count) {
        return s_playlist_pos;
    }
    if (s_mode == MUSIC_MODE_SHUFFLE) {
        push_shuffle_history_locked(s_playlist_pos);
        return choose_random_pos_locked(s_playlist_pos);
    }
    if (s_playlist_pos < 0) {
        return 0;
    }
    return (s_playlist_pos + 1) % (int)s_playlist_count;
}

static int choose_prev_pos_locked(void)
{
    if (s_playlist_count == 0) {
        return -1;
    }
    if (s_mode == MUSIC_MODE_SHUFFLE && s_shuffle_history_count > 0) {
        int prev_pos = s_shuffle_history[--s_shuffle_history_count];
        if (prev_pos >= 0 && prev_pos < (int)s_playlist_count && prev_pos != s_playlist_pos) {
            return prev_pos;
        }
    }
    if (s_playlist_pos < 0) {
        return 0;
    }
    return (s_playlist_pos - 1 + (int)s_playlist_count) % (int)s_playlist_count;
}

static int music_out_callback(uint8_t *data, int data_size, void *ctx)
{
    (void)ctx;
    if (!data || data_size <= 0) {
        return 0;
    }

    while (!s_stop_requested && audio_get_playback_queued_bytes() >= MUSIC_QUEUE_WATERMARK_BYTES) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_stop_requested) {
        return 0;
    }

    if (s_segment_start_ms == 0 && s_running && !s_paused) {
        s_segment_start_ms = esp_timer_get_time() / 1000;
    }

    esp_err_t ret = audio_queue_pcm_copy_source(
        data,
        (size_t)data_size,
        AUDIO_PLAYBACK_SOURCE_MUSIC
    );
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to queue decoded music PCM: ret=0x%x bytes=%d", ret, data_size);
        return -1;
    }
    /* esp_audio_simple_player's output callback follows the component's
     * release-write contract: zero means the sink accepted the block. */
    return 0;
}

static int music_event_callback(esp_asp_event_pkt_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->payload) {
        return 0;
    }

    if (event->type == ESP_ASP_EVENT_TYPE_MUSIC_INFO &&
        event->payload_size == sizeof(esp_asp_music_info_t)) {
        esp_asp_music_info_t info = {0};
        memcpy(&info, event->payload, sizeof(info));
        ESP_LOGI(
            TAG,
            "Track info rate=%d channels=%d bits=%d bitrate=%d",
            info.sample_rate,
            info.channels,
            info.bits,
            info.bitrate
        );
        if (s_active_track_duration_ms == 0 && info.bitrate > 0 && s_active_track_file_size > 0) {
            uint32_t est_ms = (uint32_t)(((uint64_t)s_active_track_file_size * 8000ULL) /
                                         (uint64_t)info.bitrate);
            s_active_track_duration_ms = est_ms;
            if (s_active_library_index >= 0 && s_active_library_index < (int)s_library.count) {
                s_library.tracks[s_active_library_index].duration_ms = est_ms;
            }
        }
        return 0;
    }

    if (event->type == ESP_ASP_EVENT_TYPE_STATE &&
        event->payload_size == sizeof(esp_asp_state_t)) {
        esp_asp_state_t state = ESP_ASP_STATE_NONE;
        memcpy(&state, event->payload, sizeof(state));
        ESP_LOGI(TAG, "Simple player state: %s", esp_audio_simple_player_state_to_str(state));

        if (s_transitioning) {
            return 0;
        }

        if (state == ESP_ASP_STATE_FINISHED) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = false;
            s_resume_after_interaction = false;
            s_pending_auto_next = s_auto_next_enabled && !s_stop_requested && !s_storage_locked;
        } else if (state == ESP_ASP_STATE_ERROR) {
            ESP_LOGE(TAG, "Simple player ERROR track='%s' internal_free=%u largest=%u",
                     s_active_track_path,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            freeze_elapsed_locked();
            s_running = false;
            s_paused = false;
            s_resume_after_interaction = false;
            s_pending_auto_next = false;
        } else if (state == ESP_ASP_STATE_STOPPED) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = false;
            s_resume_after_interaction = false;
            s_pending_auto_next = false;
        } else if (state == ESP_ASP_STATE_RUNNING) {
            s_running = true;
            s_paused = false;
            if (s_segment_start_ms == 0) {
                s_segment_start_ms = esp_timer_get_time() / 1000;
            }
        } else if (state == ESP_ASP_STATE_PAUSED) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = true;
        }
    }
    return 0;
}

static esp_err_t ensure_player_initialized(void)
{
    if (s_player) {
        return ESP_OK;
    }

    esp_asp_cfg_t cfg = {
        .out.cb = music_out_callback,
        .out.user_ctx = NULL,
        .task_prio = 5,
        .task_stack = 8 * 1024,
        /* 解码任务避开 core 0 的 Wi-Fi 驱动，防止连接期间供给中断 */
        .task_core = 1,
        /* 栈必须在内部 RAM：flash cache 短暂关闭时 PSRAM 栈不可访问 */
        .task_stack_in_ext = false,
    };

    esp_gmf_err_t err = esp_audio_simple_player_new(&cfg, &s_player);
    if (err != ESP_GMF_ERR_OK || !s_player) {
        ESP_LOGE(TAG, "Failed to create music player: %d", (int)err);
        s_player = NULL;
        return ESP_FAIL;
    }
    err = esp_audio_simple_player_set_event(s_player, music_event_callback, NULL);
    if (err != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Failed to set music event callback: %d", (int)err);
        esp_audio_simple_player_destroy(s_player);
        s_player = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void stop_underlying_player_locked(void)
{
    s_stop_requested = true;
    audio_stop_playback();
    if (s_player) {
        esp_asp_state_t st = ESP_ASP_STATE_NONE;
        if (esp_audio_simple_player_get_state(s_player, &st) == ESP_GMF_ERR_OK &&
            (st == ESP_ASP_STATE_RUNNING || st == ESP_ASP_STATE_PAUSED)) {
            s_transitioning = true;
            esp_audio_simple_player_stop(s_player);
            s_transitioning = false;
        }
    }
    audio_stop_playback();
    s_running = false;
    s_paused = false;
    s_segment_start_ms = 0;
}

static void destroy_player_locked(void)
{
    if (s_player) {
        esp_audio_simple_player_destroy(s_player);
        s_player = NULL;
        ESP_LOGI(TAG, "Destroyed lazy simple player instance to reclaim internal RAM");
    }
}

static void stop_player_locked(void)
{
    s_pending_play = false;
    s_pending_auto_next = false;
    s_wait_for_tts_window = false;
    s_wait_observed_audio = false;
    s_pending_play_requested_ms = 0;
    s_resume_after_interaction = false;
    s_interaction_paused = false;
    stop_underlying_player_locked();
    destroy_player_locked();
    s_elapsed_accum_ms = 0;
}

static esp_err_t start_playlist_pos_locked(int playlist_pos, bool allow_resume_same)
{
    if (s_storage_locked || !sd_card_is_mounted()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (playlist_pos < 0 || playlist_pos >= (int)s_playlist_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ensure_player_initialized() != ESP_OK) {
        return ESP_FAIL;
    }

    int target_lib_idx = s_playlist[playlist_pos];
    const char *target_path = s_library.tracks[target_lib_idx].path;

    esp_asp_state_t player_state = ESP_ASP_STATE_NONE;
    if (esp_audio_simple_player_get_state(s_player, &player_state) == ESP_GMF_ERR_OK) {
        if (allow_resume_same && player_state == ESP_ASP_STATE_PAUSED &&
            strcmp(target_path, s_active_track_path) == 0) {
            s_stop_requested = false;
            esp_gmf_err_t resume_err = esp_audio_simple_player_resume(s_player);
            if (resume_err == ESP_GMF_ERR_OK) {
                s_pending_auto_next = false;
                s_running = true;
                s_paused = false;
                s_resume_after_interaction = false;
                s_segment_start_ms = esp_timer_get_time() / 1000;
                ESP_LOGI(TAG, "Resumed local music: %s", target_path);
                return ESP_OK;
            }
            ESP_LOGW(TAG, "Failed to resume paused music (%d), restarting track", (int)resume_err);
        }
        if (player_state == ESP_ASP_STATE_RUNNING || player_state == ESP_ASP_STATE_PAUSED) {
            stop_underlying_player_locked();
        }
    }

    sync_active_track_metadata_locked(playlist_pos);
    s_elapsed_accum_ms = 0;
    s_segment_start_ms = 0;

    char uri[MUSIC_LIBRARY_PATH_MAX + 8];
    if (strncmp(s_active_track_path, "/sdcard/", 8) == 0) {
        snprintf(uri, sizeof(uri), "file://sdcard/%s", s_active_track_path + 8);
    } else if (strncmp(s_active_track_path, "sdcard/", 7) == 0) {
        snprintf(uri, sizeof(uri), "file://%s", s_active_track_path);
    } else {
        snprintf(uri, sizeof(uri), "file://%s", s_active_track_path);
    }

    s_stop_requested = false;
    s_pending_auto_next = false;
    esp_gmf_err_t err = esp_audio_simple_player_run(s_player, uri, NULL);
    if (err != ESP_GMF_ERR_OK) {
        ESP_LOGE(TAG, "Failed starting track %s: %d (internal_free=%u largest=%u)",
                 uri, (int)err,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        s_running = false;
        s_paused = false;
        return ESP_FAIL;
    }
    s_running = true;
    s_paused = false;
    s_segment_start_ms = esp_timer_get_time() / 1000;
    ESP_LOGI(TAG, "Playing local music [%d/%u]: %s (folder='%s')",
             playlist_pos + 1, (unsigned)s_playlist_count,
             s_active_track_title, s_active_track_folder);
    return ESP_OK;
}

static bool device_audio_or_interaction_busy(void)
{
    return audio_is_non_music_playing() || ws_client_is_tts_active();
}

static int find_query_match_locked(const char *query)
{
    if (!query || query[0] == '\0') {
        return (s_playlist_count > 0) ? ((s_mode == MUSIC_MODE_SHUFFLE) ? choose_random_pos_locked(-1) : 0) : -1;
    }
    for (size_t i = 0; i < s_playlist_count; i++) {
        const music_track_t *tr = &s_library.tracks[s_playlist[i]];
        if (music_library_utf8_contains_icase(tr->title, query) ||
            music_library_utf8_contains_icase(tr->path, query)) {
            return (int)i;
        }
    }
    return -1;
}

esp_err_t music_player_init(void)
{
    if (!s_mutex) {
        s_mutex = xSemaphoreCreateMutex();
        if (!s_mutex) {
            return ESP_ERR_NO_MEM;
        }
    }
    load_mode_from_nvs();
    if (!sd_card_is_mounted()) {
        ESP_LOGW(TAG, "SD card not mounted, local music disabled");
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t ret = rescan_tracks_locked(false);
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_request_play_query(const char *folder, const char *query, bool wait_for_tts_window)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    bool switching_dir = strcmp(s_music_directory, "music") != 0;
    if (switching_dir && (s_running || s_paused || s_pending_play)) {
        stop_player_locked();
    }
    strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
    s_music_directory[sizeof(s_music_directory) - 1] = '\0';
    s_auto_next_enabled = true;

    bool has_folder_arg = (folder != NULL);
    const char *req_folder = (folder && folder[0] != '\0') ? folder : "";
    bool has_query = (query != NULL && query[0] != '\0');

    /* Rescan if not scanned yet, switching from ring, or idle/stopped with empty library. */
    if (!s_library_scanned || switching_dir || (!s_running && !s_paused) || s_library.count == 0) {
        esp_err_t scan_ret = rescan_tracks_locked(s_running || s_paused);
        if (scan_ret != ESP_OK && s_library.count == 0) {
            xSemaphoreGive(s_mutex);
            return scan_ret;
        }
    }

    if (s_library.count == 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NOT_FOUND;
    }

    /* Validate requested folder before altering active playback. */
    char prev_selected_folder[MUSIC_LIBRARY_FOLDER_MAX];
    strncpy(prev_selected_folder, s_selected_folder, sizeof(prev_selected_folder));
    bool folder_changed = has_folder_arg && (strcasecmp(req_folder, prev_selected_folder) != 0);

    if (has_folder_arg) {
        if (req_folder[0] != '\0') {
            bool found_folder = false;
            for (size_t i = 0; i < s_library.folder_count; i++) {
                if (strcasecmp(s_library.folders[i], req_folder) == 0) {
                    music_library_utf8_copy(s_selected_folder, sizeof(s_selected_folder), s_library.folders[i]);
                    found_folder = true;
                    break;
                }
            }
            if (!found_folder) {
                xSemaphoreGive(s_mutex);
                return ESP_ERR_NOT_FOUND;
            }
        } else {
            s_selected_folder[0] = '\0';
        }
        rebuild_playlist_locked((!has_query && (s_running || s_paused)) ? s_active_track_path : NULL);
    } else if (s_playlist_count == 0) {
        rebuild_playlist_locked(NULL);
    }

    if (s_playlist_count == 0) {
        strncpy(s_selected_folder, prev_selected_folder, sizeof(s_selected_folder));
        rebuild_playlist_locked(s_running || s_paused ? s_active_track_path : NULL);
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NOT_FOUND;
    }

    /* Simple "play music" with no folder change or query while already running: keep playing. */
    if (!folder_changed && !has_query && s_running) {
        bump_control_seq();
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    /* Simple "play music" with no folder change or query while paused: resume current track. */
    if (!folder_changed && !has_query && s_paused && s_playlist_pos >= 0) {
        bump_control_seq();
        s_resume_after_interaction = false;
        s_interaction_paused = false;
        s_stop_requested = false;
        if (!wait_for_tts_window && !device_audio_or_interaction_busy()) {
            esp_err_t ret = start_playlist_pos_locked(s_playlist_pos, true);
            xSemaphoreGive(s_mutex);
            return ret;
        }
        s_pending_play = true;
        s_wait_for_tts_window = wait_for_tts_window;
        s_wait_observed_audio = device_audio_or_interaction_busy();
        s_pending_play_requested_ms = esp_timer_get_time() / 1000;
        s_paused = false;
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    int target_pos = find_query_match_locked(has_query ? query : NULL);
    if (target_pos < 0) {
        /* Restore previous folder if query failed so active playback stays intact. */
        if (has_folder_arg) {
            strncpy(s_selected_folder, prev_selected_folder, sizeof(s_selected_folder));
            rebuild_playlist_locked((s_running || s_paused) ? s_active_track_path : NULL);
        }
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NOT_FOUND;
    }

    bump_control_seq();

    /* Stop any existing playback before switching to the new track/folder. */
    if (s_running || s_paused || s_pending_play) {
        stop_underlying_player_locked();
        s_pending_play = false;
        s_pending_auto_next = false;
    }

    sync_active_track_metadata_locked(target_pos);
    s_elapsed_accum_ms = 0;
    s_segment_start_ms = 0;
    s_resume_after_interaction = false;
    s_interaction_paused = false;
    s_stop_requested = false;

    if (!wait_for_tts_window && !device_audio_or_interaction_busy()) {
        esp_err_t ret = start_playlist_pos_locked(target_pos, false);
        xSemaphoreGive(s_mutex);
        return ret;
    }

    s_pending_play = true;
    s_wait_for_tts_window = wait_for_tts_window;
    s_wait_observed_audio = device_audio_or_interaction_busy();
    s_pending_play_requested_ms = esp_timer_get_time() / 1000;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t music_player_request_play_from_directory(bool wait_for_tts_window, const char *directory)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *requested = (directory && directory[0]) ? directory : "music";
    if (strcmp(requested, "music") == 0) {
        return music_player_request_play_query(NULL, NULL, wait_for_tts_window);
    }
    if (strcmp(requested, "ring") != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    bump_control_seq();

    bool switching_directory = strcmp(requested, s_music_directory) != 0;
    if (switching_directory && (s_running || s_paused || s_pending_play)) {
        ESP_LOGI(TAG, "Interrupting %s playback for %s request", s_music_directory, requested);
        stop_player_locked();
    }

    strncpy(s_music_directory, requested, sizeof(s_music_directory) - 1);
    s_music_directory[sizeof(s_music_directory) - 1] = '\0';
    s_auto_next_enabled = false;
    s_library_scanned = false;

    esp_err_t ret = rescan_tracks_locked(false);
    if (ret == ESP_OK) {
        if (!s_running) {
            int pos = choose_random_pos_locked(-1);
            sync_active_track_metadata_locked(pos);
            s_elapsed_accum_ms = 0;
            s_segment_start_ms = 0;
            s_pending_play = true;
            s_wait_for_tts_window = wait_for_tts_window;
            s_wait_observed_audio = device_audio_or_interaction_busy();
            s_pending_play_requested_ms = esp_timer_get_time() / 1000;
            s_stop_requested = false;
            s_paused = false;
            s_resume_after_interaction = false;
            s_interaction_paused = false;
        }
    }
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_request_play(bool wait_for_tts_window)
{
    return music_player_request_play_from_directory(wait_for_tts_window, "music");
}

esp_err_t music_player_request_stop(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bump_control_seq();
    stop_player_locked();
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t music_player_request_pause(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (s_player && s_running && !s_paused) {
        esp_gmf_err_t err = esp_audio_simple_player_pause(s_player);
        if (err == ESP_GMF_ERR_OK) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = true;
            s_resume_after_interaction = false;
            s_interaction_paused = false;
            audio_stop_playback();
            bump_control_seq();
            ret = ESP_OK;
        } else {
            ESP_LOGW(TAG, "Failed to pause music: %d", (int)err);
            ret = ESP_FAIL;
        }
    } else if (s_paused || s_pending_play) {
        /* Idempotent pause (including explicit pause during voice interaction):
         * clear auto-resume and advance control_seq so main.c knows user paused. */
        s_pending_play = false;
        s_wait_for_tts_window = false;
        s_paused = (s_playlist_pos >= 0 && s_active_track_path[0] != '\0');
        s_resume_after_interaction = false;
        s_interaction_paused = false;
        bump_control_seq();
        ret = s_paused ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_request_resume(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    if (s_running) {
        bump_control_seq();
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }
    if (s_pending_play) {
        s_interaction_paused = false;
        s_resume_after_interaction = false;
        bump_control_seq();
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }
    if (!s_paused || s_playlist_pos < 0 || s_playlist_pos >= (int)s_playlist_count) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    bump_control_seq();
    s_resume_after_interaction = false;
    s_interaction_paused = false;
    s_stop_requested = false;

    if (device_audio_or_interaction_busy()) {
        s_pending_play = true;
        s_wait_for_tts_window = true;
        s_wait_observed_audio = true;
        s_pending_play_requested_ms = esp_timer_get_time() / 1000;
        s_paused = false;
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    esp_err_t ret = start_playlist_pos_locked(s_playlist_pos, true);
    xSemaphoreGive(s_mutex);
    return ret;
}

static esp_err_t step_track_internal(bool forward)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    bool switching_dir = strcmp(s_music_directory, "music") != 0;
    if (switching_dir) {
        if (s_running || s_paused || s_pending_play) {
            stop_player_locked();
        }
        strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
        s_music_directory[sizeof(s_music_directory) - 1] = '\0';
        s_auto_next_enabled = true;
    }

    if (!s_library_scanned || switching_dir || s_library.count == 0) {
        esp_err_t scan_ret = rescan_tracks_locked(s_running || s_paused);
        if (scan_ret != ESP_OK && s_library.count == 0) {
            xSemaphoreGive(s_mutex);
            return scan_ret;
        }
    }

    if (s_playlist_count == 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NOT_FOUND;
    }

    int target_pos = forward ? choose_next_pos_locked(true) : choose_prev_pos_locked();
    if (target_pos < 0) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_NOT_FOUND;
    }

    bump_control_seq();
    if (s_running || s_paused || s_pending_play) {
        stop_underlying_player_locked();
        s_pending_play = false;
        s_pending_auto_next = false;
    }

    sync_active_track_metadata_locked(target_pos);
    s_elapsed_accum_ms = 0;
    s_segment_start_ms = 0;
    s_resume_after_interaction = false;
    s_stop_requested = false;

    if (device_audio_or_interaction_busy() || s_interaction_paused) {
        s_interaction_paused = false;
        s_pending_play = true;
        s_wait_for_tts_window = true;
        s_wait_observed_audio = device_audio_or_interaction_busy();
        s_pending_play_requested_ms = esp_timer_get_time() / 1000;
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    esp_err_t ret = start_playlist_pos_locked(target_pos, false);
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_request_next(void)
{
    return step_track_internal(true);
}

esp_err_t music_player_request_prev(void)
{
    return step_track_internal(false);
}

esp_err_t music_player_toggle_pause(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = ESP_ERR_INVALID_STATE;
    if (s_player && s_paused) {
        esp_gmf_err_t err = esp_audio_simple_player_resume(s_player);
        if (err == ESP_GMF_ERR_OK) {
            s_running = true;
            s_paused = false;
            s_resume_after_interaction = false;
            s_segment_start_ms = esp_timer_get_time() / 1000;
            bump_control_seq();
            ret = ESP_OK;
        } else if (s_playlist_pos >= 0 && s_playlist_pos < (int)s_playlist_count) {
            ret = start_playlist_pos_locked(s_playlist_pos, false);
            if (ret == ESP_OK) {
                bump_control_seq();
            }
        } else {
            ESP_LOGW(TAG, "Failed to resume music: %d", (int)err);
            ret = ESP_FAIL;
        }
    } else if (s_player && s_running) {
        esp_gmf_err_t err = esp_audio_simple_player_pause(s_player);
        if (err == ESP_GMF_ERR_OK) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = true;
            s_resume_after_interaction = false;
            audio_stop_playback();
            bump_control_seq();
            ret = ESP_OK;
        } else {
            ESP_LOGW(TAG, "Failed to pause music: %d", (int)err);
            ret = ESP_FAIL;
        }
    }
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_pause_for_interaction(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t ret = ESP_OK;
    if (s_player && s_running && !s_paused) {
        esp_gmf_err_t err = esp_audio_simple_player_pause(s_player);
        if (err == ESP_GMF_ERR_OK) {
            freeze_elapsed_locked();
            s_running = false;
            s_paused = true;
            s_resume_after_interaction = true;
            s_interaction_paused = true;
            audio_stop_playback();
        } else {
            ESP_LOGW(TAG, "Failed to pause music for interaction: %d", (int)err);
            ret = ESP_FAIL;
        }
    } else if (s_pending_play) {
        s_interaction_paused = true;
    } else {
        s_resume_after_interaction = false;
    }
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_resume_after_interaction(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t ret = ESP_OK;
    s_interaction_paused = false;
    if (s_storage_locked) {
        s_resume_after_interaction = false;
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_player && s_paused && s_resume_after_interaction) {
        esp_gmf_err_t err = esp_audio_simple_player_resume(s_player);
        if (err == ESP_GMF_ERR_OK) {
            s_running = true;
            s_paused = false;
            s_resume_after_interaction = false;
            s_segment_start_ms = esp_timer_get_time() / 1000;
        } else {
            ESP_LOGW(TAG, "Failed to resume music after interaction: %d", (int)err);
            ret = ESP_FAIL;
        }
    }
    xSemaphoreGive(s_mutex);
    return ret;
}

esp_err_t music_player_set_mode(music_mode_t mode)
{
    if (!is_valid_mode(mode)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mutex) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
    s_mode = mode;
    esp_err_t err = save_mode_to_nvs(mode);
    if (s_mutex) {
        xSemaphoreGive(s_mutex);
    }
    return err;
}

music_mode_t music_player_get_mode(void)
{
    return s_mode;
}

esp_err_t music_player_rescan(void)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
    s_music_directory[sizeof(s_music_directory) - 1] = '\0';
    s_auto_next_enabled = true;
    esp_err_t ret = rescan_tracks_locked(s_running || s_paused);
    xSemaphoreGive(s_mutex);
    return ret;
}

void music_player_get_status(music_player_status_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->index = -1;
    out->mode = s_mode;

    if (!s_mutex) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    out->active = s_running || s_pending_play || s_paused;
    out->paused = s_paused;
    out->mode = s_mode;
    out->count = (int)s_playlist_count;
    out->index = s_playlist_pos;
    music_library_utf8_copy(out->title, sizeof(out->title), s_active_track_title);
    music_library_utf8_copy(out->folder, sizeof(out->folder),
                            (out->active || s_active_track_folder[0] != '\0')
                                ? s_active_track_folder : s_selected_folder);
    out->duration_ms = s_active_track_duration_ms;

    uint32_t elapsed = s_elapsed_accum_ms;
    if (s_running && !s_paused && s_segment_start_ms > 0) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms > s_segment_start_ms) {
            elapsed += (uint32_t)(now_ms - s_segment_start_ms);
        }
    }
    if (out->duration_ms > 0 && elapsed > out->duration_ms) {
        elapsed = out->duration_ms;
    }
    out->elapsed_ms = elapsed;
    xSemaphoreGive(s_mutex);
}

int music_player_list_folders(char out[][64], int max)
{
    if (!out || max <= 0) {
        return 0;
    }
    if (!s_mutex) {
        out[0][0] = '\0';
        return 1;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (!s_library_scanned && !s_storage_locked && sd_card_is_mounted()) {
        strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
        s_music_directory[sizeof(s_music_directory) - 1] = '\0';
        (void)rescan_tracks_locked(s_running || s_paused);
    }

    int count = 0;
    out[count][0] = '\0'; /* "" = 全部 */
    count++;

    for (size_t i = 0; i < s_library.folder_count && count < max; i++) {
        music_library_utf8_copy(out[count], 64, s_library.folders[i]);
        count++;
    }
    xSemaphoreGive(s_mutex);
    return count;
}

esp_err_t music_player_select_folder(const char *folder)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    if (!s_library_scanned) {
        strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
        s_music_directory[sizeof(s_music_directory) - 1] = '\0';
        (void)rescan_tracks_locked(s_running || s_paused);
    }

    const char *target = (folder && folder[0] != '\0') ? folder : "";
    if (target[0] != '\0') {
        bool found = false;
        for (size_t i = 0; i < s_library.folder_count; i++) {
            if (strcasecmp(s_library.folders[i], target) == 0) {
                music_library_utf8_copy(s_selected_folder, sizeof(s_selected_folder), s_library.folders[i]);
                found = true;
                break;
            }
        }
        if (!found) {
            xSemaphoreGive(s_mutex);
            return ESP_ERR_NOT_FOUND;
        }
    } else {
        s_selected_folder[0] = '\0';
    }

    bump_control_seq();
    bool was_active = (s_running || s_paused);
    bool was_running = s_running;
    rebuild_playlist_locked(was_active ? s_active_track_path : NULL);

    /* If active track is outside the newly selected folder, switch cleanly to track 0 of the folder. */
    if (was_active && s_playlist_count > 0) {
        bool still_in_folder = false;
        if (s_selected_folder[0] == '\0') {
            still_in_folder = true;
        } else if (strcasecmp(s_active_track_folder, s_selected_folder) == 0) {
            still_in_folder = true;
        }
        if (!still_in_folder) {
            stop_underlying_player_locked();
            sync_active_track_metadata_locked(0);
            s_elapsed_accum_ms = 0;
            s_segment_start_ms = 0;
            if (was_running) {
                if (!device_audio_or_interaction_busy()) {
                    (void)start_playlist_pos_locked(0, false);
                } else {
                    s_pending_play = true;
                    s_wait_for_tts_window = true;
                    s_wait_observed_audio = true;
                    s_pending_play_requested_ms = esp_timer_get_time() / 1000;
                    s_stop_requested = false;
                }
            } else {
                s_paused = true;
            }
        }
    }

    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void music_player_set_storage_locked(bool locked)
{
    if (!s_mutex) {
        s_storage_locked = locked;
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_storage_locked = locked;
    if (locked) {
        if (s_running || s_paused || s_pending_play || s_pending_auto_next) {
            bump_control_seq();
        }
        stop_player_locked();
    }
    xSemaphoreGive(s_mutex);
}

uint32_t music_player_get_control_seq(void)
{
    return __atomic_load_n(&s_control_seq, __ATOMIC_SEQ_CST);
}

int music_player_get_playlist_window(int start_idx, char out_titles[][160],
                                     int max_items, int *total_out, int *active_idx_out)
{
    if (total_out) *total_out = 0;
    if (active_idx_out) *active_idx_out = -1;
    if (!s_mutex) {
        return 0;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (!s_library_scanned && !s_storage_locked && sd_card_is_mounted()) {
        strncpy(s_music_directory, "music", sizeof(s_music_directory) - 1);
        s_music_directory[sizeof(s_music_directory) - 1] = '\0';
        (void)rescan_tracks_locked(s_running || s_paused);
    }
    int total = (int)s_playlist_count;
    if (total_out) *total_out = total;
    if (active_idx_out) *active_idx_out = s_playlist_pos;

    int written = 0;
    if (out_titles && max_items > 0 && total > 0) {
        if (start_idx < 0) start_idx = 0;
        if (start_idx >= total) start_idx = total - 1;
        for (int i = 0; i < max_items && (start_idx + i) < total; i++) {
            int lib_idx = s_playlist[start_idx + i];
            if (lib_idx >= 0 && lib_idx < (int)s_library.count) {
                music_library_utf8_copy(out_titles[written], 160, s_library.tracks[lib_idx].title);
            } else {
                out_titles[written][0] = '\0';
            }
            written++;
        }
    }
    xSemaphoreGive(s_mutex);
    return written;
}

esp_err_t music_player_request_play_index(int playlist_pos)
{
    if (!s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_storage_locked || !sd_card_is_mounted()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (playlist_pos < 0 || playlist_pos >= (int)s_playlist_count) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mode == MUSIC_MODE_SHUFFLE && s_playlist_pos >= 0 && s_playlist_pos != playlist_pos) {
        push_shuffle_history_locked(s_playlist_pos);
    }

    bump_control_seq();
    if (s_running || s_paused || s_pending_play) {
        stop_underlying_player_locked();
        s_pending_play = false;
        s_pending_auto_next = false;
    }

    sync_active_track_metadata_locked(playlist_pos);
    s_elapsed_accum_ms = 0;
    s_segment_start_ms = 0;
    s_resume_after_interaction = false;
    s_interaction_paused = false;
    s_stop_requested = false;

    if (!device_audio_or_interaction_busy()) {
        esp_err_t ret = start_playlist_pos_locked(playlist_pos, false);
        xSemaphoreGive(s_mutex);
        return ret;
    }

    s_pending_play = true;
    s_wait_for_tts_window = false;
    s_wait_observed_audio = true;
    s_pending_play_requested_ms = esp_timer_get_time() / 1000;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

void music_player_loop(void)
{
    if (!s_mutex) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (s_storage_locked || !sd_card_is_mounted()) {
        if (s_running || s_paused || s_pending_play || s_pending_auto_next) {
            stop_player_locked();
        }
        xSemaphoreGive(s_mutex);
        return;
    }

    if (s_pending_play) {
        if (s_interaction_paused) {
            xSemaphoreGive(s_mutex);
            return;
        }
        bool device_audio_active = audio_is_playing() || ws_client_is_tts_active();
        if (s_wait_for_tts_window) {
            if (device_audio_active) {
                s_wait_observed_audio = true;
            }

            int64_t now_ms = esp_timer_get_time() / 1000;
            bool timeout = (now_ms - s_pending_play_requested_ms) >= MUSIC_TTS_WAIT_TIMEOUT_MS;
            bool ready = (s_wait_observed_audio && !device_audio_active) || timeout;
            if (!ready) {
                xSemaphoreGive(s_mutex);
                return;
            }
        } else if (device_audio_active) {
            xSemaphoreGive(s_mutex);
            return;
        }

        int next_pos = (s_playlist_pos >= 0 && s_playlist_pos < (int)s_playlist_count)
            ? s_playlist_pos : choose_next_pos_locked(false);
        esp_err_t start_ret = start_playlist_pos_locked(next_pos, true);
        if (start_ret == ESP_OK) {
            s_pending_play = false;
            s_wait_for_tts_window = false;
            s_wait_observed_audio = false;
            s_pending_play_requested_ms = 0;
        } else {
            ESP_LOGW(TAG, "Dropping pending music request after start failure: %d", (int)start_ret);
            s_pending_play = false;
            s_wait_for_tts_window = false;
            s_wait_observed_audio = false;
            s_pending_play_requested_ms = 0;
        }
    } else if (s_pending_auto_next && !audio_is_playing() && !ws_client_is_tts_active() && !s_interaction_paused) {
        s_pending_auto_next = false;
        if (s_playlist_count > 0) {
            int next_pos = choose_next_pos_locked(false);
            start_playlist_pos_locked(next_pos, false);
        }
    }

    xSemaphoreGive(s_mutex);
}

bool music_player_is_active(void)
{
    return s_running || s_pending_play || s_paused;
}

bool music_player_is_paused(void)
{
    return s_paused;
}

const char *music_player_current_track(void)
{
    if (s_active_track_path[0] == '\0') {
        return "";
    }
    return s_active_track_path;
}
