#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t w;
    uint16_t h;
    uint16_t stride;
    const uint8_t *bits;
} ui_icon_1bit_t;

static inline void ui_icon_draw(uint8_t *graybuf, int buf_w, int buf_h,
                                const ui_icon_1bit_t *icon, int x, int y, uint8_t fg_color)
{
    if (!graybuf || !icon || !icon->bits) return;
    for (int r = 0; r < (int)icon->h; r++) {
        int py = y + r;
        if (py < 0 || py >= buf_h) continue;
        const uint8_t *row_ptr = icon->bits + r * (int)icon->stride;
        for (int c = 0; c < (int)icon->w; c++) {
            if ((row_ptr[c >> 3] >> (7 - (c & 7))) & 1U) {
                int px = x + c;
                if (px >= 0 && px < buf_w) {
                    graybuf[py * buf_w + px] = fg_color;
                }
            }
        }
    }
}

extern const ui_icon_1bit_t UI_ICON_HERO_BOUTIQUE;
extern const ui_icon_1bit_t UI_ICON_HERO_PATISSERIE;
extern const ui_icon_1bit_t UI_ICON_HERO_MOON_SLEEP;
extern const ui_icon_1bit_t UI_ICON_HERO_SCREEN_TIMER;
extern const ui_icon_1bit_t UI_ICON_HERO_SPEAKER;
extern const ui_icon_1bit_t UI_ICON_HERO_VINYL_DECK;
extern const ui_icon_1bit_t UI_ICON_HERO_WIFI_OFFLINE;
extern const ui_icon_1bit_t UI_ICON_HERO_FILES;
extern const ui_icon_1bit_t UI_ICON_DOCK_STORE;
extern const ui_icon_1bit_t UI_ICON_DOCK_WARDROBE;
extern const ui_icon_1bit_t UI_ICON_DOCK_MUSIC;
extern const ui_icon_1bit_t UI_ICON_DOCK_FILES;
extern const ui_icon_1bit_t UI_ICON_DOCK_SETTINGS;
extern const ui_icon_1bit_t UI_ICON_SET_VOLUME;
extern const ui_icon_1bit_t UI_ICON_SET_SLEEP;
extern const ui_icon_1bit_t UI_ICON_SET_LANGUAGE;
extern const ui_icon_1bit_t UI_ICON_SET_WIFI;
extern const ui_icon_1bit_t UI_ICON_SET_UPDATE;
extern const ui_icon_1bit_t UI_ICON_SET_ABOUT;

#ifdef __cplusplus
}
#endif
