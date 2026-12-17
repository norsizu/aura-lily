#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t w;
    uint16_t h;
    uint16_t stride;
    uint8_t frame_count;
    const uint8_t *frames; /* frame_count * h * stride bytes, MSB-first 1 = ink */
} ui_anim_1bit_t;

static inline void ui_anim_draw_1bit(uint8_t *graybuf, int buf_w, int buf_h,
                                     const ui_anim_1bit_t *anim, uint8_t frame_idx,
                                     int x, int y, int scale,
                                     uint8_t fg_color, uint8_t bg_color)
{
    if (!graybuf || !anim || !anim->frames || anim->frame_count == 0 || scale <= 0) return;
    uint8_t idx = (uint8_t)(frame_idx % anim->frame_count);
    const uint8_t *base = anim->frames + (size_t)idx * (size_t)anim->h * (size_t)anim->stride;
    for (int r = 0; r < (int)anim->h; r++) {
        const uint8_t *row_ptr = base + r * (int)anim->stride;
        for (int c = 0; c < (int)anim->w; c++) {
            uint8_t color = ((row_ptr[c >> 3] >> (7 - (c & 7))) & 1U) ? fg_color : bg_color;
            int px0 = x + c * scale;
            int py0 = y + r * scale;
            for (int sy = 0; sy < scale; sy++) {
                int py = py0 + sy;
                if (py < 0 || py >= buf_h) continue;
                for (int sx = 0; sx < scale; sx++) {
                    int px = px0 + sx;
                    if (px >= 0 && px < buf_w) {
                        graybuf[py * buf_w + px] = color;
                    }
                }
            }
        }
    }
}

extern const ui_anim_1bit_t UI_ANIM_MUSIC_AURA;
extern const ui_anim_1bit_t UI_ANIM_WORK_AURA;

#ifdef __cplusplus
}
#endif
