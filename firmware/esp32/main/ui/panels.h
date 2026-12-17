/**
 * 面板系统 — 左侧状态 / 右侧Agent / 底部对话
 */
#pragma once
#include <stdint.h>
#include "renderer.h"

void panels_draw_left(uint8_t *graybuf, int width, int height, const aura_state_t *state);
void panels_draw_right(uint8_t *graybuf, int width, int height, const aura_state_t *state);
void panels_draw_dialogue(uint8_t *graybuf, int width, int height, const aura_state_t *state);
void panels_draw_info_board(uint8_t *graybuf, int width, int height, const aura_state_t *state);

typedef struct {
    bool active;
    bool paused;
    const char *title;
    const char *folder;
    int index;
    int count;
    int mode; /* 0=sequential, 1=shuffle, 2=repeat_one */
    uint32_t elapsed_ms;
    uint32_t duration_ms;
    uint32_t anim_tick;
    int cursor_index;          /* 0-based highlighted track in playlist */
    int list_start;            /* 0-based playlist index of list_titles[0] */
    int list_count;            /* visible rows in list_titles (0..5) */
    const char *const *list_titles;
} panels_music_view_t;

typedef struct {
    bool needs_wifi;
    const char *url_ip;
    const char *url_mdns;
    uint32_t bytes_written;
    uint8_t active_uploads;
    bool busy_warning;
} panels_transfer_view_t;

void panels_draw_music_now_playing(uint8_t *graybuf, int width, int height,
                                   const aura_state_t *state,
                                   const panels_music_view_t *mv);
void panels_draw_file_transfer(uint8_t *graybuf, int width, int height,
                               const aura_state_t *state,
                               const panels_transfer_view_t *tv);
