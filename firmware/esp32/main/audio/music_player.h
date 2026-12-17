#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MUSIC_MODE_SEQUENTIAL = 0,
    MUSIC_MODE_SHUFFLE,
    MUSIC_MODE_REPEAT_ONE,
} music_mode_t;

typedef struct {
    bool active, paused;
    char title[160];
    char folder[64];
    int index, count; /* 0-based index within active playlist (-1 if none), total tracks in active folder */
    music_mode_t mode;
    uint32_t elapsed_ms, duration_ms;
} music_player_status_t;

esp_err_t music_player_init(void);
void music_player_loop(void);
esp_err_t music_player_request_play(bool wait_for_tts_window);
esp_err_t music_player_request_play_from_directory(bool wait_for_tts_window, const char *directory);
esp_err_t music_player_request_stop(void);
/* Server actions are idempotent.  Do not reuse the UI toggle here: receiving
 * a duplicate pause request must not resume playback. */
esp_err_t music_player_request_pause(void);
esp_err_t music_player_request_next(void);
esp_err_t music_player_toggle_pause(void);
esp_err_t music_player_pause_for_interaction(void);
esp_err_t music_player_resume_after_interaction(void);
bool music_player_is_active(void);
bool music_player_is_paused(void);
const char *music_player_current_track(void);

esp_err_t music_player_request_prev(void);
esp_err_t music_player_request_resume(void);
esp_err_t music_player_request_play_query(const char *folder, const char *query, bool wait_for_tts_window);
esp_err_t music_player_set_mode(music_mode_t mode);
music_mode_t music_player_get_mode(void);
esp_err_t music_player_rescan(void);
void music_player_get_status(music_player_status_t *out);
int music_player_list_folders(char out[][64], int max);
esp_err_t music_player_select_folder(const char *folder);
void music_player_set_storage_locked(bool locked);
uint32_t music_player_get_control_seq(void);
int music_player_get_playlist_window(int start_idx, char out_titles[][160],
                                     int max_items, int *total_out, int *active_idx_out);
esp_err_t music_player_request_play_index(int playlist_pos);

#ifdef __cplusplus
}
#endif
