#include "state_helpers.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"

static portMUX_TYPE s_ui_state_mux = portMUX_INITIALIZER_UNLOCKED;
/* 休眠屏（信息板）延迟：默认 5 分钟，语音 set_sleep_timeout 可改为 1–120 分钟，存 NVS 重启保留。 */
#define INFO_BOARD_IDLE_DEFAULT_MIN 5
#define INFO_BOARD_IDLE_MIN_MIN 1
#define INFO_BOARD_IDLE_MAX_MIN 120
static volatile uint32_t s_info_board_idle_min = INFO_BOARD_IDLE_DEFAULT_MIN;
/* E4：待机/睡眠超过 10 分钟没有新对话时，情绪回到平静（不新开定时器，
 * 直接搭在 aura_ui_display_tick 已有的空闲计时上）。 */
#define EMOTION_IDLE_CALM_MS (10LL * 60LL * 1000LL)

static void interrupt_idle_surface_locked(int64_t now_ms);

void aura_ui_load_idle_minutes(void)
{
    nvs_handle_t nvs = 0;
    uint16_t minutes = 0;
    if (nvs_open("companion", NVS_READONLY, &nvs) != ESP_OK) return;
    if (nvs_get_u16(nvs, "idle_min", &minutes) == ESP_OK &&
        minutes >= INFO_BOARD_IDLE_MIN_MIN && minutes <= INFO_BOARD_IDLE_MAX_MIN) {
        s_info_board_idle_min = minutes;
    } else if (nvs_get_u16(nvs, "sleep_min", &minutes) == ESP_OK &&
        minutes >= INFO_BOARD_IDLE_MIN_MIN && minutes <= INFO_BOARD_IDLE_MAX_MIN) {
        s_info_board_idle_min = minutes;
    }
    nvs_close(nvs);
}

uint32_t aura_ui_idle_minutes(void)
{
    return s_info_board_idle_min;
}

esp_err_t aura_ui_set_idle_minutes(uint32_t minutes)
{
    if (minutes < INFO_BOARD_IDLE_MIN_MIN || minutes > INFO_BOARD_IDLE_MAX_MIN) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t nvs = 0;
    esp_err_t err = nvs_open("companion", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_u16(nvs, "idle_min", (uint16_t)minutes);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err == ESP_OK) {
        const int64_t now_ms = esp_timer_get_time() / 1000;
        portENTER_CRITICAL(&s_ui_state_mux);
        s_info_board_idle_min = minutes;
        interrupt_idle_surface_locked(now_ms);
        g_state.dirty = true;
        portEXIT_CRITICAL(&s_ui_state_mux);
    }
    return err;
}

void aura_ui_sleep_timeout_init(void)
{
    aura_ui_load_idle_minutes();
}

bool aura_ui_set_sleep_timeout_minutes(int minutes)
{
    if (minutes < INFO_BOARD_IDLE_MIN_MIN || minutes > INFO_BOARD_IDLE_MAX_MIN) {
        return false;
    }
    return aura_ui_set_idle_minutes((uint32_t)minutes) == ESP_OK;
}

int aura_ui_get_sleep_timeout_minutes(void)
{
    return (int)aura_ui_idle_minutes();
}

static void copy_text(char *dst, size_t dst_size, const char *src)
{
    if (!dst || dst_size == 0) return;
    if (!src) src = "";
    strncpy(dst, src, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static void clear_dialogue_locked(void)
{
    g_state.display_text[0] = '\0';
    g_state.text_char_index = 0;
    g_state.dialogue_page_tick = 0;
    g_state.dialogue_ticks_left = 0;
}

static void clear_agent_panel_locked(void)
{
    g_state.agent_panel_visible = false;
    g_state.agent_progress = 0;
    g_state.agent_title[0] = '\0';
    g_state.agent_status[0] = '\0';
}

static void interrupt_idle_surface_locked(int64_t now_ms)
{
    g_state.idle_since_ms = now_ms;
    g_state.info_board_visible = false;
}

void aura_ui_mark_dirty(void)
{
    portENTER_CRITICAL(&s_ui_state_mux);
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_enter_listening(int pose, int mic_level)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (mic_level < 0) mic_level = 0;
    if (mic_level > 100) mic_level = 100;

    portENTER_CRITICAL(&s_ui_state_mux);
    g_state.ui_mode = AURA_UI_LISTENING;
    g_state.ui_anim_tick = 0;
    g_state.mic_level = mic_level;
    if (pose >= 0) {
        g_state.current_pose = pose;
    }
    clear_dialogue_locked();
    clear_agent_panel_locked();
    interrupt_idle_surface_locked(now_ms);
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

bool aura_ui_ensure_listening(int pose, int min_mic_level)
{
    bool changed = false;
    const int64_t now_ms = esp_timer_get_time() / 1000;

    if (min_mic_level < 0) min_mic_level = 0;
    if (min_mic_level > 100) min_mic_level = 100;

    portENTER_CRITICAL(&s_ui_state_mux);

    if (g_state.ui_mode != AURA_UI_LISTENING) {
        g_state.ui_mode = AURA_UI_LISTENING;
        g_state.ui_anim_tick = 0;
        changed = true;
    }
    if (pose >= 0 && g_state.current_pose != pose) {
        g_state.current_pose = pose;
        changed = true;
    }
    if (g_state.mic_level < min_mic_level) {
        g_state.mic_level = min_mic_level;
        changed = true;
    }
    if (g_state.display_text[0] != '\0' ||
        g_state.text_char_index != 0 ||
        g_state.dialogue_page_tick != 0 ||
        g_state.dialogue_ticks_left != 0) {
        clear_dialogue_locked();
        changed = true;
    }
    if (g_state.agent_panel_visible || g_state.agent_progress != 0 ||
        g_state.agent_title[0] != '\0' || g_state.agent_status[0] != '\0') {
        clear_agent_panel_locked();
        changed = true;
    }
    if (g_state.info_board_visible) {
        interrupt_idle_surface_locked(now_ms);
        changed = true;
    }

    if (changed) {
        g_state.dirty = true;
    }

    portEXIT_CRITICAL(&s_ui_state_mux);
    return changed;
}

void aura_ui_set_continuous_dialogue(bool active)
{
    portENTER_CRITICAL(&s_ui_state_mux);
    if (g_state.continuous_dialogue_active != active) {
        g_state.continuous_dialogue_active = active;
        g_state.dirty = true;
    }
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_set_dialogue(const char *text, int ttl_ticks)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_ui_state_mux);
    if (g_state.ui_mode == AURA_UI_LISTENING && text && text[0] != '\0') {
        /*
         * LISTENING is modal: late status/dialogue writes must not cover the
         * recording capsule. Empty dialogue is still accepted as an explicit
         * clear operation from state transitions.
         */
        clear_dialogue_locked();
        g_state.dirty = true;
        portEXIT_CRITICAL(&s_ui_state_mux);
        return;
    }
    if (text) {
        copy_text(g_state.display_text, sizeof(g_state.display_text), text);
        g_state.text_char_index = 0;
        g_state.dialogue_page_tick = 0;
    }
    g_state.dialogue_ticks_left = ttl_ticks;
    if ((text && text[0] != '\0') || ttl_ticks > 0) {
        interrupt_idle_surface_locked(now_ms);
    }
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_clear_dialogue(void)
{
    portENTER_CRITICAL(&s_ui_state_mux);
    clear_dialogue_locked();
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_set_dialogue_progress(int progress_permille)
{
    if (progress_permille < 0) progress_permille = 0;
    if (progress_permille > 999) progress_permille = 999;

    portENTER_CRITICAL(&s_ui_state_mux);
    if (g_state.dialogue_page_tick != progress_permille) {
        g_state.dialogue_page_tick = progress_permille;
        g_state.dirty = true;
    }
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_limit_dialogue_ttl(int ttl_ticks)
{
    if (ttl_ticks < 0) ttl_ticks = 0;

    portENTER_CRITICAL(&s_ui_state_mux);
    if (g_state.display_text[0] != '\0' &&
        (g_state.dialogue_ticks_left <= 0 || g_state.dialogue_ticks_left > ttl_ticks)) {
        g_state.dialogue_ticks_left = ttl_ticks;
        g_state.dirty = true;
    }
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_set_agent_panel(bool visible, int progress,
                             const char *title, const char *status)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    if (progress < 0) progress = 0;
    if (progress > 100) progress = 100;

    portENTER_CRITICAL(&s_ui_state_mux);
    g_state.agent_panel_visible = visible;
    g_state.agent_progress = progress;
    if (title) {
        copy_text(g_state.agent_title, sizeof(g_state.agent_title), title);
    }
    if (status) {
        copy_text(g_state.agent_status, sizeof(g_state.agent_status), status);
    }
    if (visible) {
        interrupt_idle_surface_locked(now_ms);
    }
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_set_agent_visible(bool visible)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_ui_state_mux);
    g_state.agent_panel_visible = visible;
    if (visible) {
        interrupt_idle_surface_locked(now_ms);
    }
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_set_ws_connected(bool connected)
{
    portENTER_CRITICAL(&s_ui_state_mux);
    g_state.ws_connected = connected;
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

void aura_ui_reset_idle_surface(void)
{
    const int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_ui_state_mux);
    interrupt_idle_surface_locked(now_ms);
    g_state.dirty = true;
    portEXIT_CRITICAL(&s_ui_state_mux);
}

bool aura_ui_copy_and_clear_dirty(aura_state_t *snapshot)
{
    bool should_draw = false;
    if (!snapshot) return false;

    portENTER_CRITICAL(&s_ui_state_mux);
    if (g_state.dirty) {
        memcpy(snapshot, &g_state, sizeof(*snapshot));
        g_state.dirty = false;
        should_draw = true;
    }
    portEXIT_CRITICAL(&s_ui_state_mux);
    return should_draw;
}

bool aura_ui_display_tick(bool hold_dialogue, int page_ticks, aura_state_t *snapshot)
{
    bool should_draw = false;
    bool board_became_visible = false;
    if (!snapshot) return false;

    portENTER_CRITICAL(&s_ui_state_mux);

    const int64_t now_ms = esp_timer_get_time() / 1000;

    if (g_state.ui_mode == AURA_UI_LISTENING) {
        clear_dialogue_locked();
        clear_agent_panel_locked();
        g_state.dirty = true;
    }

    if (g_state.display_text[0] != '\0' &&
        g_state.text_char_index < (int)strlen(g_state.display_text)) {
        g_state.text_char_index += 2;
        g_state.dirty = true;
    }
    (void)page_ticks;

    if (g_state.dialogue_ticks_left > 0) {
        if (!hold_dialogue) {
            g_state.dialogue_ticks_left--;
        }
        if (g_state.dialogue_ticks_left == 0 &&
            g_state.ui_mode != AURA_UI_LISTENING &&
            g_state.ui_mode != AURA_UI_PROCESSING) {
            clear_dialogue_locked();
            g_state.dirty = true;
        }
    }

    if (g_state.ui_mode != AURA_UI_IDLE || g_state.agent_panel_visible) {
        g_state.ui_anim_tick++;
        g_state.dirty = true;
    }

    const bool truly_idle =
        g_state.ui_mode == AURA_UI_IDLE &&
        g_state.dialogue_ticks_left <= 0 &&
        !g_state.agent_panel_visible;
    if (!truly_idle) {
        g_state.idle_since_ms = 0;
        g_state.info_board_visible = false;
    } else {
        if (g_state.idle_since_ms <= 0) {
            g_state.idle_since_ms = now_ms;
        }
        if (!g_state.info_board_visible &&
            now_ms - g_state.idle_since_ms >= (int64_t)s_info_board_idle_min * 60LL * 1000LL) {
            g_state.info_board_visible = true;
            g_state.dirty = true;
            board_became_visible = true;
        }
        /* 情绪只保持到下一轮对话；待机 10 分钟没人说话就回到平静。
         * 这里不改 dirty — 屏幕上没有任何可见变化（头像这会儿也没在画），
         * g_state 里的新值会随下一次脏帧一起进 snapshot。 */
        if (g_state.current_emotion[0] != '\0' &&
            strcmp(g_state.current_emotion, "neutral") != 0 &&
            now_ms - g_state.idle_since_ms >= EMOTION_IDLE_CALM_MS) {
            copy_text(g_state.current_emotion, sizeof(g_state.current_emotion), "neutral");
        }
    }

    if (g_state.dirty) {
        memcpy(snapshot, &g_state, sizeof(*snapshot));
        g_state.dirty = false;
        should_draw = true;
    }

    portEXIT_CRITICAL(&s_ui_state_mux);

    if (board_became_visible) {
        ESP_LOGI("ui", "Idle settled for %u minutes -> information board", (unsigned)s_info_board_idle_min);
    }
    return should_draw;
}
