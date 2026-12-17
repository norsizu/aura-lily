/**
 * UI 面板系统 — GB RPG 风格
 * 左侧属性块 + 工作场景 + 录音胶囊 + 对话框(带头像)
 */
#include "panels.h"
#include "status_bar.h"
#include "font.h"
#include "ui_icons.h"
#include "ui_anim_sprites.h"
#include "qr_tiny.h"
#include "aura_config.h"
#include "protocol/messages.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>

#define UI_WHITE 255
#define UI_BLACK 0

static const char *TAG = "panels";

typedef struct {
    uint8_t *data;
    int frame_count;
    int frame_w;
    int frame_h;
    bool loaded;
    bool tried;
} mini_sprite_t;

static mini_sprite_t s_work_sprite = {0};
static mini_sprite_t s_talk_sprite = {0};

/* 前向声明 */
static int clamp_i(int value, int lo, int hi);
static void fill_rect(uint8_t *buf, int buf_w, int buf_h, int x, int y, int w, int h, uint8_t color);
static void stroke_rect(uint8_t *buf, int buf_w, int buf_h, int x, int y, int w, int h, uint8_t color);
static void draw_rounded_dark_box(uint8_t *buf, int buf_w, int buf_h, int x, int y, int w, int h, int r);
static int beans_progress_pct(int beans);

/* ── 头像 28×28 灰度 (legacy, kept for fallback) ── */
static uint8_t *s_avatar_data = NULL;
static int s_avatar_w = 0, s_avatar_h = 0;
static bool s_avatar_loaded = false;
static bool s_avatar_tried = false;

static void load_avatar(void)
{
    if (s_avatar_loaded || s_avatar_tried) return;
    s_avatar_tried = true;
    FILE *f = fopen("/spiffs/avatar.bin", "rb");
    if (!f) { ESP_LOGW(TAG, "Avatar not found"); return; }
    uint16_t w = 0, h = 0;
    if (fread(&w, 2, 1, f) != 1 || fread(&h, 2, 1, f) != 1) { fclose(f); return; }
    size_t sz = (size_t)w * h;
    s_avatar_data = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
    if (!s_avatar_data) { fclose(f); return; }
    if (fread(s_avatar_data, 1, sz, f) != sz) {
        fclose(f); heap_caps_free(s_avatar_data); s_avatar_data = NULL; return;
    }
    fclose(f);
    s_avatar_w = w; s_avatar_h = h;
    s_avatar_loaded = true;
    ESP_LOGI(TAG, "Avatar loaded: %dx%d", w, h);
}

/* ── Outfit face portrait (9 outfits × 115×115 grayscale) ──
 * face_115.bin 按 outfit 索引排列（0睡衣 1洋装 2睡裙 3休闲1 4休闲2
 * 5冬装 6旗袍 7马面裙 8汉服），对话框头像跟随当前穿着。 */
#define FACE_SIZE 115
#define FACE_COUNT 9

static uint8_t *s_face_data = NULL;
static bool s_face_loaded = false;
static bool s_face_tried = false;

static void load_face(void)
{
    if (s_face_loaded || s_face_tried) return;
    s_face_tried = true;
    FILE *f = fopen("/spiffs/face_115.bin", "rb");
    if (!f) { ESP_LOGW(TAG, "face_115.bin not found"); return; }
    size_t total = FACE_COUNT * FACE_SIZE * FACE_SIZE;
    s_face_data = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (!s_face_data) { fclose(f); return; }
    if (fread(s_face_data, 1, total, f) != total) {
        fclose(f); heap_caps_free(s_face_data); s_face_data = NULL; return;
    }
    fclose(f);
    s_face_loaded = true;
    ESP_LOGI(TAG, "Face portraits loaded: %d × %dx%d", FACE_COUNT, FACE_SIZE, FACE_SIZE);
}

/* ── Emoji portrait system (9 emotions × 48×48 grayscale) ── */
#define EMOJI_SIZE 48
#define EMOJI_COUNT 9

static uint8_t *s_emoji_data = NULL;
static bool s_emoji_loaded = false;
static bool s_emoji_tried = false;

static void load_emoji(void)
{
    if (s_emoji_loaded || s_emoji_tried) return;
    s_emoji_tried = true;
    FILE *f = fopen("/spiffs/emoji_48.bin", "rb");
    if (!f) { ESP_LOGW(TAG, "emoji_48.bin not found"); return; }
    size_t total = EMOJI_COUNT * EMOJI_SIZE * EMOJI_SIZE;
    s_emoji_data = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (!s_emoji_data) { fclose(f); return; }
    if (fread(s_emoji_data, 1, total, f) != total) {
        fclose(f); heap_caps_free(s_emoji_data); s_emoji_data = NULL; return;
    }
    fclose(f);
    s_emoji_loaded = true;
    ESP_LOGI(TAG, "Emoji sprites loaded: %d × %dx%d", EMOJI_COUNT, EMOJI_SIZE, EMOJI_SIZE);
}

/* ── Emotion face portraits (8 E1 emotions × 115×115 grayscale, optional) ──
 * emotion_115.bin 严格按 E1 顺序排列（见 protocol/messages.h 的 E1_EMOTION_NAMES），
 * 由 tools/build_emotion_faces.py 生成。资源缺失或长度不对就整体放弃，
 * 由 draw_face 回落到 emoji_48 / 服装脸。 */
#define EMOTION_FACE_SIZE 115
#define EMOTION_FACE_COUNT 8

static uint8_t *s_emotion_face_data = NULL;
static bool s_emotion_face_loaded = false;
static bool s_emotion_face_tried = false;

static void load_emotion_faces(void)
{
    if (s_emotion_face_loaded || s_emotion_face_tried) return;
    s_emotion_face_tried = true;
    FILE *f = fopen("/spiffs/emotion_115.bin", "rb");
    if (!f) { ESP_LOGW(TAG, "emotion_115.bin not found, using fallback"); return; }
    size_t total = EMOTION_FACE_COUNT * EMOTION_FACE_SIZE * EMOTION_FACE_SIZE;
    s_emotion_face_data = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (!s_emotion_face_data) { fclose(f); return; }
    if (fread(s_emotion_face_data, 1, total, f) != total) {
        fclose(f); heap_caps_free(s_emotion_face_data); s_emotion_face_data = NULL; return;
    }
    fclose(f);
    s_emotion_face_loaded = true;
    ESP_LOGI(TAG, "Emotion faces loaded: %d × %dx%d",
             EMOTION_FACE_COUNT, EMOTION_FACE_SIZE, EMOTION_FACE_SIZE);
}

/* Blit a src_dim×src_dim 8-bit gray sprite into buf at (x,y), scaled to
 * size×size. Every portrait layer goes through here so they stay identical. */
static void draw_gray_sprite(uint8_t *buf, int buf_w, int buf_h,
                             int x, int y, int size, const uint8_t *src, int src_dim)
{
    for (int dy = 0; dy < size; dy++) {
        int src_y = dy * src_dim / size;
        for (int dx = 0; dx < size; dx++) {
            int src_x = dx * src_dim / size;
            int px = x + dx, py = y + dy;
            if (px >= 0 && px < buf_w && py >= 0 && py < buf_h) {
                buf[py * buf_w + px] = src[src_y * src_dim + src_x];
            }
        }
    }
    /* Thin white border around portrait */
    stroke_rect(buf, buf_w, buf_h, x - 1, y - 1, size + 2, size + 2, UI_WHITE);
}

/* E1 情绪 → emoji_48.bin 索引。emoji_48 只有 9 格，情绪脸资源缺失时拿它兜底：
 * neutral→neutral, happy→proud(闭眼笑), excited→excited, shy→shy,
 * sad→apologetic(低头), worried→thinking, pouty→assertive, surprised→surprised。 */
static const int E1_TO_EMOJI[E1_EMOTION_COUNT] = {
    0,  /* neutral     → neutral    */
    1,  /* happy       → proud      */
    7,  /* excited     → excited    */
    6,  /* shy         → shy        */
    4,  /* sad         → apologetic */
    2,  /* worried     → thinking   */
    5,  /* pouty       → assertive  */
    3,  /* surprised   → surprised  */
};

/* Map emotion string → index (0-8), default 0 (neutral).
 * E1 值优先（与 emotion_115.bin 同一套词表），旧词表继续兼容。 */
static int emotion_to_index(const char *emotion)
{
    if (!emotion || emotion[0] == '\0') return 0;
    int e1 = msg_emotion_to_index(emotion);
    if (e1 >= 0) return E1_TO_EMOJI[e1];
    static const char *names[] = {
        "neutral", "proud", "thinking",
        "surprised", "apologetic", "assertive",
        "shy", "excited", "relaxed"
    };
    for (int i = 0; i < EMOJI_COUNT; i++) {
        if (strcmp(emotion, names[i]) == 0) return i;
    }
    return 0;  /* fallback: neutral */
}

/* Draw emoji portrait at (x,y), size×size pixels, from emotion index */
static void draw_emoji(uint8_t *buf, int buf_w, int buf_h,
                       int x, int y, int size, int emotion_idx)
{
    load_emoji();
    if (!s_emoji_loaded || !s_emoji_data) {
        /* Fallback: draw old avatar or blank box */
        load_avatar();
        if (s_avatar_loaded && s_avatar_data) {
            for (int dy = 0; dy < size && dy < s_avatar_h; dy++)
                for (int dx = 0; dx < size && dx < s_avatar_w; dx++) {
                    int px = x + dx, py = y + dy;
                    if (px >= 0 && px < buf_w && py >= 0 && py < buf_h)
                        buf[py * buf_w + px] = s_avatar_data[dy * s_avatar_w + dx];
                }
        } else {
            fill_rect(buf, buf_w, buf_h, x, y, size, size, UI_WHITE);
        }
        stroke_rect(buf, buf_w, buf_h, x, y, size, size, UI_WHITE);
        return;
    }

    emotion_idx = clamp_i(emotion_idx, 0, EMOJI_COUNT - 1);
    const uint8_t *src = s_emoji_data + emotion_idx * EMOJI_SIZE * EMOJI_SIZE;
    draw_gray_sprite(buf, buf_w, buf_h, x, y, size, src, EMOJI_SIZE);
}

/* Draw the dialogue portrait at (x,y) scaled to size×size.
 *
 * Priority (DESIGN.md E4):
 *   1. current_emotion 是 E1 值且 emotion_115.bin 已加载 → 画情绪脸
 *      （neutral 也画情绪脸的 neutral，让资源表保持权威）
 *   2. 否则只要不是 neutral / 空 → 用 emoji_48 兜底
 *   3. 否则（neutral / 空）→ 服装脸，行为不变
 */
static void draw_face(uint8_t *buf, int buf_w, int buf_h,
                      int x, int y, int size, int outfit_idx, const char *emotion)
{
    load_emotion_faces();
    if (s_emotion_face_loaded && s_emotion_face_data) {
        int e1 = msg_emotion_to_index(emotion);
        if (e1 >= 0) {
            const uint8_t *src = s_emotion_face_data +
                                 (size_t)e1 * EMOTION_FACE_SIZE * EMOTION_FACE_SIZE;
            draw_gray_sprite(buf, buf_w, buf_h, x, y, size, src, EMOTION_FACE_SIZE);
            return;
        }
    }
    if (emotion && emotion[0] != '\0' && strcmp(emotion, "neutral") != 0) {
        draw_emoji(buf, buf_w, buf_h, x, y, size, emotion_to_index(emotion));
        return;
    }
    load_face();
    if (!s_face_loaded || !s_face_data) {
        draw_emoji(buf, buf_w, buf_h, x, y, size, emotion_to_index(emotion));
        return;
    }
    outfit_idx = clamp_i(outfit_idx, 0, FACE_COUNT - 1);
    const uint8_t *src = s_face_data + (size_t)outfit_idx * FACE_SIZE * FACE_SIZE;
    draw_gray_sprite(buf, buf_w, buf_h, x, y, size, src, FACE_SIZE);
}

static int clamp_i(int value, int lo, int hi)
{
    if (value < lo) return lo;
    if (value > hi) return hi;
    return value;
}

static int beans_progress_pct(int beans)
{
    int clamped = clamp_i(beans, 0, AURA_BEANS_MAX);
    return (clamped * 100 + (AURA_BEANS_MAX / 2)) / AURA_BEANS_MAX;
}

static int affinity_progress_pct(const aura_state_t *state)
{
    static const int thresholds[] = {0, 50, 150, 400, 1000, 1000};
    int level = clamp_i(state->affinity_level, 1, 5);
    int xp = state->affinity;
    int current_floor = thresholds[level - 1];
    int next_floor = thresholds[level];

    if (level >= 5) return 100;

    if (xp <= current_floor) return 0;
    if (xp >= next_floor) return 100;

    int span = next_floor - current_floor;
    if (span <= 0) return 0;
    return clamp_i(((xp - current_floor) * 100) / span, 0, 100);
}

static void fill_rect(uint8_t *buf, int buf_w, int buf_h,
                      int x, int y, int w, int h, uint8_t color)
{
    if (w <= 0 || h <= 0) return;
    int x0 = clamp_i(x, 0, buf_w);
    int y0 = clamp_i(y, 0, buf_h);
    int x1 = clamp_i(x + w, 0, buf_w);
    int y1 = clamp_i(y + h, 0, buf_h);
    for (int py = y0; py < y1; py++)
        for (int px = x0; px < x1; px++)
            buf[py * buf_w + px] = color;
}

static void stroke_rect(uint8_t *buf, int buf_w, int buf_h,
                        int x, int y, int w, int h, uint8_t color)
{
    if (w < 2 || h < 2) return;
    fill_rect(buf, buf_w, buf_h, x, y, w, 1, color);
    fill_rect(buf, buf_w, buf_h, x, y + h - 1, w, 1, color);
    fill_rect(buf, buf_w, buf_h, x, y, 1, h, color);
    fill_rect(buf, buf_w, buf_h, x + w - 1, y, 1, h, color);
}

static void draw_light_box(uint8_t *buf, int buf_w, int buf_h,
                           int x, int y, int w, int h)
{
    fill_rect(buf, buf_w, buf_h, x, y, w, h, UI_WHITE);
    stroke_rect(buf, buf_w, buf_h, x, y, w, h, UI_BLACK);
}

static void draw_dark_box(uint8_t *buf, int buf_w, int buf_h,
                          int x, int y, int w, int h)
{
    fill_rect(buf, buf_w, buf_h, x, y, w, h, UI_BLACK);
    stroke_rect(buf, buf_w, buf_h, x, y, w, h, UI_WHITE);
    if (w >= 6 && h >= 6)
        stroke_rect(buf, buf_w, buf_h, x + 2, y + 2, w - 4, h - 4, UI_WHITE);
}

static void draw_progress_bar(uint8_t *buf, int buf_w, int buf_h,
                              int x, int y, int w, int pct)
{
    int fill_w = (w - 4) * clamp_i(pct, 0, 100) / 100;
    fill_rect(buf, buf_w, buf_h, x, y, w, 6, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, x + 1, y + 1, w - 2, 4, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x + 2, y + 2, fill_w, 2, UI_WHITE);
}

static void draw_cut_corner_box(uint8_t *buf, int buf_w, int buf_h,
                                int x, int y, int w, int h, int cut)
{
    fill_rect(buf, buf_w, buf_h, x, y + cut, w, h - 2 * cut, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, x + cut, y, w - 2 * cut, h, UI_WHITE);
    
    stroke_rect(buf, buf_w, buf_h, x, y + cut, w, h - 2 * cut, UI_BLACK);
    stroke_rect(buf, buf_w, buf_h, x + cut, y, w - 2 * cut, h, UI_BLACK);
    
    for (int i = 0; i < cut; i++) {
        fill_rect(buf, buf_w, buf_h, x + cut - 1 - i, y + i, 1, 1, UI_BLACK);
        fill_rect(buf, buf_w, buf_h, x + w - cut + i, y + i, 1, 1, UI_BLACK);
        fill_rect(buf, buf_w, buf_h, x + cut - 1 - i, y + h - 1 - i, 1, 1, UI_BLACK);
        fill_rect(buf, buf_w, buf_h, x + w - cut + i, y + h - 1 - i, 1, 1, UI_BLACK);
    }
}

static void draw_cut_corner_modal(uint8_t *buf, int buf_w, int buf_h,
                                  int x, int y, int w, int h, int cut)
{
    fill_rect(buf, buf_w, buf_h, x, y + cut, w, h - 2 * cut, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x + cut, y, w - 2 * cut, h, UI_BLACK);
    
    stroke_rect(buf, buf_w, buf_h, x, y + cut, w, h - 2 * cut, UI_WHITE);
    stroke_rect(buf, buf_w, buf_h, x + cut, y, w - 2 * cut, h, UI_WHITE);
    
    for (int i = 0; i < cut; i++) {
        fill_rect(buf, buf_w, buf_h, x + cut - 1 - i, y + i, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - cut + i, y + i, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + cut - 1 - i, y + h - 1 - i, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - cut + i, y + h - 1 - i, 1, 1, UI_WHITE);
    }
}

static void draw_dotted_rule(uint8_t *buf, int buf_w, int buf_h,
                             int x, int y, int w, uint8_t color)
{
    for (int dx = 0; dx < w; dx += 4) {
        fill_rect(buf, buf_w, buf_h, x + dx, y, 2, 1, color);
    }
}

static void draw_segmented_bar(uint8_t *buf, int buf_w, int buf_h,
                               int x, int y, int w, int h, int pct, int segments)
{
    int filled = (segments * clamp_i(pct, 0, 100) + 99) / 100;
    if (segments < 1) segments = 1;
    draw_light_box(buf, buf_w, buf_h, x, y, w, h);
    int inner_x = x + 2;
    int inner_y = y + 2;
    int inner_w = w - 4;
    int inner_h = h - 4;
    int gap = 1;
    int seg_w = (inner_w - gap * (segments - 1)) / segments;
    if (seg_w < 2) seg_w = 2;
    for (int i = 0; i < segments; i++) {
        int sx = inner_x + i * (seg_w + gap);
        int sw = seg_w;
        if (sx + sw > x + w - 2) sw = (x + w - 2) - sx;
        if (sw <= 0) break;
        if (i < filled) {
            fill_rect(buf, buf_w, buf_h, sx, inner_y, sw, inner_h, UI_BLACK);
        } else {
            fill_rect(buf, buf_w, buf_h, sx, inner_y + inner_h / 2, sw, 1, UI_BLACK);
        }
    }
}

static void draw_wave_bars(uint8_t *buf, int buf_w, int buf_h,
                           int cx, int cy, int amp, uint8_t color, bool invert_phase)
{
    int max_h = 14;
    for (int i = 0; i < 3; i++) {
        int h = (amp * (3 - i)) / 3;
        if (invert_phase) h = (amp * (i + 1)) / 3;
        if (h > max_h) h = max_h;
        if (h < 2) h = 2;
        fill_rect(buf, buf_w, buf_h, cx + i * 6, cy - h / 2, 4, h, color);
    }
}

static int recording_meter_width(void)
{
    /* 21 bars × (3px + 2px gap) - trailing gap = 103px */
    return 21 * (3 + 2) - 2;
}

static void draw_recording_meter(uint8_t *buf, int buf_w, int buf_h,
                                 int x, int y, int amp, int tick)
{
    static const float weights[] = {
        0.18f, 0.24f, 0.30f, 0.36f, 0.42f, 0.50f, 0.58f, 0.68f, 0.78f, 0.88f,
        1.00f,
        0.88f, 0.78f, 0.68f, 0.58f, 0.50f, 0.42f, 0.36f, 0.30f, 0.24f, 0.18f
    };
    static float envelope = 0.0f;
    const int segments = (int)(sizeof(weights) / sizeof(weights[0]));
    const int bar_w = 3;
    const int gap = 2;
    const int max_h = 16;
    const int min_h = 4;
    float target = (float)clamp_i(amp, 0, 100) / 100.0f;

    if (tick <= 1) {
        envelope = target;
    } else if (target > envelope) {
        envelope += (target - envelope) * 0.40f;
    } else {
        envelope += (target - envelope) * 0.15f;
    }

    envelope = (envelope < 0.0f) ? 0.0f : ((envelope > 1.0f) ? 1.0f : envelope);

    int total_h = min_h + max_h;
    for (int i = 0; i < segments; i++) {
        uint32_t seed = (uint32_t)(tick * 1103515245u + (i + 1) * 12345u);
        float jitter = (((seed >> 16) & 0xFFu) / 255.0f) * 0.06f - 0.03f;
        float level = (0.12f + envelope * 1.85f) * weights[i] * (1.0f + jitter);
        int h = min_h + (int)(level * (float)max_h + 0.5f);
        int sx = x + i * (bar_w + gap);
        h = clamp_i(h, min_h, total_h);
        fill_rect(buf, buf_w, buf_h, sx, y + (total_h - h) / 2, bar_w, h, UI_WHITE);
    }
}

static void draw_large_mic(uint8_t *buf, int buf_w, int buf_h, int x, int y, uint8_t color)
{
    /*
     * 13×18 pixel-art microphone, rendered at 2x = 26×36 px.
     * Capsule head (rows 0-8) with grille lines,
     * U-shaped holder (rows 9-11), stem (rows 12-15), base (rows 16-17).
     */
    static const uint16_t bmp[] = {
        /* head top */
        0b0000111110000,  /* row  0: rounded cap      */
        0b0001111111000,  /* row  1                    */
        0b0011101011100,  /* row  2: grille line 1     */
        0b0011111111100,  /* row  3                    */
        0b0011101011100,  /* row  4: grille line 2     */
        0b0011111111100,  /* row  5                    */
        0b0011101011100,  /* row  6: grille line 3     */
        0b0001111111000,  /* row  7                    */
        0b0000111110000,  /* row  8: rounded bottom    */
        /* holder */
        0b0100000000010,  /* row  9: U-holder arms     */
        0b0100000000010,  /* row 10                    */
        0b0010000000100,  /* row 11                    */
        0b0001111111000,  /* row 12: holder bottom     */
        /* stem */
        0b0000001000000,  /* row 13                    */
        0b0000001000000,  /* row 14                    */
        /* base */
        0b0000111110000,  /* row 15                    */
        0b0001111111000,  /* row 16                    */
    };
    const int rows = (int)(sizeof(bmp) / sizeof(bmp[0]));
    for (int row = 0; row < rows; row++) {
        for (int col = 0; col < 13; col++) {
            if (bmp[row] & (1 << (12 - col))) {
                int px = x + col * 2;
                int py = y + row * 2;
                fill_rect(buf, buf_w, buf_h, px, py, 2, 2, color);
            }
        }
    }
}

static void draw_centered_utf8(uint8_t *buf, int buf_w,
                               int box_x, int box_w, int y,
                               const char *text, uint8_t color)
{
    int tw = font_utf8_width(text);
    int tx = box_x + (box_w - tw) / 2;
    font_draw_utf8(buf, buf_w, tx, y, text, color);
}

static void draw_centered_ascii(uint8_t *buf, int buf_w,
                                int box_x, int box_w, int y,
                                const char *text, uint8_t color)
{
    int tw = font_string_width(text);
    int tx = box_x + (box_w - tw) / 2;
    font_draw_string(buf, buf_w, tx, y, text, color);
}

static void utf8_char_metrics(const char *p, int *clen, int *char_w)
{
    uint8_t c = (uint8_t)*p;
    *clen = 1;
    *char_w = 9;
    if ((c & 0xF8) == 0xF0 &&
        ((uint8_t)p[1] & 0xC0) == 0x80 &&
        ((uint8_t)p[2] & 0xC0) == 0x80 &&
        ((uint8_t)p[3] & 0xC0) == 0x80) {
        *clen = 4;
        *char_w = 17;
    } else if ((c & 0xF0) == 0xE0 &&
               ((uint8_t)p[1] & 0xC0) == 0x80 &&
               ((uint8_t)p[2] & 0xC0) == 0x80) {
        *clen = 3;
        *char_w = 17;
    } else if ((c & 0xE0) == 0xC0 &&
               ((uint8_t)p[1] & 0xC0) == 0x80) {
        *clen = 2;
        *char_w = 17;
    }
}

static int wrapped_utf8_page_count(const char *text, int x, int max_x, int max_lines)
{
    if (!text || !*text || max_lines <= 0) return 1;
    int tx = x;
    int line = 0;
    int pages = 1;
    const char *p = text;
    while (*p) {
        int clen = 1, char_w = 9;
        utf8_char_metrics(p, &clen, &char_w);
        if (tx + char_w > max_x) {
            tx = x;
            line++;
            if (line >= max_lines) {
                pages++;
                line = 0;
            }
        }
        tx += char_w;
        p += clen;
    }
    return pages;
}

static void draw_wrapped_utf8_page_ex(uint8_t *buf, int buf_w, int x, int y,
                                      int max_x, int max_lines, int line_step,
                                      const char *text, int page_index, uint8_t color)
{
    int tx = x;
    int line = 0;
    int page = 0;
    const char *p = text;
    while (*p) {
        int clen = 1, char_w = 9;
        utf8_char_metrics(p, &clen, &char_w);
        if (tx + char_w > max_x) {
            tx = x;
            line++;
            if (line >= max_lines) {
                page++;
                line = 0;
                if (page > page_index) break;
            }
        }
        if (page == page_index) {
            char tmp[5] = {0};
            memcpy(tmp, p, clen);
            font_draw_utf8(buf, buf_w, tx, y + line * line_step, tmp, color);
        }
        tx += char_w;
        p += clen;
    }
}

static void draw_wrapped_utf8_page(uint8_t *buf, int buf_w, int x, int y,
                                   int max_x, int max_lines, const char *text,
                                   int page_index, uint8_t color)
{
    draw_wrapped_utf8_page_ex(buf, buf_w, x, y, max_x, max_lines, 16,
                              text, page_index, color);
}

/* ── 7x7 心形（实心） ── */
static const uint8_t HEART_FILLED[7][7] = {
    {0,1,1,0,1,1,0},
    {1,1,1,1,1,1,1},
    {1,1,1,1,1,1,1},
    {1,1,1,1,1,1,1},
    {0,1,1,1,1,1,0},
    {0,0,1,1,1,0,0},
    {0,0,0,1,0,0,0},
};
/* ── 7x7 心形（空心） ── */
static const uint8_t HEART_OUTLINE[7][7] = {
    {0,1,1,0,1,1,0},
    {1,0,0,1,0,0,1},
    {1,0,0,0,0,0,1},
    {1,0,0,0,0,0,1},
    {0,1,0,0,0,1,0},
    {0,0,1,0,1,0,0},
    {0,0,0,1,0,0,0},
};

static void draw_heart_7(uint8_t *buf, int buf_w, int buf_h,
                         int x, int y, bool filled, uint8_t color)
{
    const uint8_t (*bmp)[7] = filled ? HEART_FILLED : HEART_OUTLINE;
    for (int dy = 0; dy < 7; dy++)
        for (int dx = 0; dx < 7; dx++)
            if (bmp[dy][dx]) {
                int px = x + dx, py = y + dy;
                if (px >= 0 && px < buf_w && py >= 0 && py < buf_h)
                    buf[py * buf_w + px] = color;
            }
}

static void load_mini_sprite(const char *path, mini_sprite_t *sprite)
{
    if (sprite->loaded || sprite->tried) return;
    sprite->tried = true;
    FILE *f = fopen(path, "rb");
    if (!f) { ESP_LOGW(TAG, "Sprite not found: %s", path); return; }
    uint32_t count = 0, w = 0, h = 0;
    if (fread(&count, 4, 1, f) != 1 || fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1) {
        fclose(f); return;
    }
    size_t sz = (size_t)count * w * h;
    sprite->data = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
    if (!sprite->data) { fclose(f); return; }
    if (fread(sprite->data, 1, sz, f) != sz) {
        fclose(f); heap_caps_free(sprite->data); sprite->data = NULL; return;
    }
    fclose(f);
    sprite->frame_count = (int)count;
    sprite->frame_w = (int)w;
    sprite->frame_h = (int)h;
    sprite->loaded = true;
    ESP_LOGI(TAG, "Sprite loaded: %s (%dx%d x %d)", path, (int)w, (int)h, (int)count);
}

static void draw_sprite_in_box(uint8_t *buf, int buf_w, int buf_h,
                               int x, int y, int w, int h,
                               const aura_state_t *state, bool invert)
{
    mini_sprite_t *sprite = (state->ui_mode == AURA_UI_SPEAKING)
        ? &s_talk_sprite : &s_work_sprite;
    load_mini_sprite("/spiffs/sprites/work_sprite.bin", &s_work_sprite);
    load_mini_sprite("/spiffs/sprites/talk_sprite.bin", &s_talk_sprite);

    if (!sprite->loaded || !sprite->data || sprite->frame_count <= 0) {
        const char *working = state->ui_language == 1 ? "Working" :
                              state->ui_language == 2 ? "処理中" : "工作中";
        font_draw_utf8(buf, buf_w, x + (w - font_utf8_width(working)) / 2,
                       y + h/2 - 8, working,
                       invert ? UI_WHITE : UI_BLACK);
        return;
    }
    int frame = (state->ui_anim_tick / 2) % sprite->frame_count;
    int ox = x + (w - sprite->frame_w) / 2;
    int oy = y + (h - sprite->frame_h) / 2;
    const uint8_t *src = sprite->data + frame * sprite->frame_w * sprite->frame_h;
    for (int py = 0; py < sprite->frame_h; py++)
        for (int px = 0; px < sprite->frame_w; px++) {
            uint8_t val = src[py * sprite->frame_w + px];
            int dx = ox + px, dy = oy + py;
            if (val == 0xFF) continue;
            if (dx < 0 || dx >= buf_w || dy < 0 || dy >= buf_h) continue;
            if (invert) {
                buf[dy * buf_w + dx] = (val < 180) ? UI_WHITE : UI_BLACK;
            } else {
                buf[dy * buf_w + dx] = val;
            }
        }
}

/* ================================================================== */
/*  左面板 — 属性小块                                                  */
/* ================================================================== */
void panels_draw_left(uint8_t *graybuf, int width, int height,
                      const aura_state_t *state)
{
    /*
     * Left status panel — clean, compact, same design language.
     *
     * ┌──────────────────────────┐
     * │ ▌▌▌ STATUS ▌▌▌   L2     │  dark title bar
     * │                          │
     * │  ☺  ████████░░░░  100   │  each stat: icon + fill bar + value
     * │  ⚡  ██████░░░░░░   89   │
     * │  YI  █████░░░░░░░   85   │
     * │  ◆  █████████░░░  141   │
     * │  · · · · · · · · · · ·  │  dotted rule
     * │  ⏱  ░░░░░░░░░░░░    0%  │
     * │  📅  ██████████░░  100%  │
     * └──────────────────────────┘
     *
     * 100×136, 4px from left, STATUS_BAR_HEIGHT+6 from top
     */
    int bx = BLOCK_MARGIN;
    int by = STATUS_BAR_HEIGHT + BLOCK_MARGIN + 2;
    int bw = 100;
    int panel_h = 136;
    char val[24];
    bool ready = state->companion_state_ready;

    /* ── Panel background: single thin border ── */
    int r = 3;
    fill_rect(graybuf, width, height, bx + r, by, bw - 2 * r, panel_h, UI_WHITE);
    fill_rect(graybuf, width, height, bx, by + r, bw, panel_h - 2 * r, UI_WHITE);
    fill_rect(graybuf, width, height, bx + 1, by + 1, r, r, UI_WHITE);
    fill_rect(graybuf, width, height, bx + bw - r - 1, by + 1, r, r, UI_WHITE);
    fill_rect(graybuf, width, height, bx + 1, by + panel_h - r - 1, r, r, UI_WHITE);
    fill_rect(graybuf, width, height, bx + bw - r - 1, by + panel_h - r - 1, r, r, UI_WHITE);
    /* Border */
    fill_rect(graybuf, width, height, bx + r, by, bw - 2 * r, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + r, by + panel_h - 1, bw - 2 * r, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx, by + r, 1, panel_h - 2 * r, UI_BLACK);
    fill_rect(graybuf, width, height, bx + bw - 1, by + r, 1, panel_h - 2 * r, UI_BLACK);
    /* Corner pixels */
    fill_rect(graybuf, width, height, bx + 1, by + r - 1, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + r - 1, by + 1, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + bw - 2, by + r - 1, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + bw - r, by + 1, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + 1, by + panel_h - r, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + r - 1, by + panel_h - 2, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + bw - 2, by + panel_h - r, 1, 1, UI_BLACK);
    fill_rect(graybuf, width, height, bx + bw - r, by + panel_h - 2, 1, 1, UI_BLACK);

    /* ── Dark title bar ── */
    fill_rect(graybuf, width, height, bx + 2, by + 2, bw - 4, 12, UI_BLACK);
    draw_centered_ascii(graybuf, width, bx, bw - 22, by + 5, "STATUS", UI_WHITE);
    if (ready) {
        snprintf(val, sizeof(val), "L%d", state->affinity_level);
    } else {
        snprintf(val, sizeof(val), "--");
    }
    font_draw_string(graybuf, width, bx + bw - 20, by + 5, val, UI_WHITE);

    /* ── Stat rows ── */
    int icon_x = bx + 6;
    int bar_x  = bx + 18;
    int bar_w  = 44;
    int val_x  = bx + 66;
    int iy = by + 20;
    const int row_h = 15;

    /* Helper macro for each stat row */
    #define DRAW_STAT_ROW(draw_icon_fn, value, pct) do { \
        draw_icon_fn(graybuf, width, icon_x, iy, UI_BLACK); \
        draw_progress_bar(graybuf, width, height, bar_x, iy, bar_w, ready ? clamp_i(pct, 0, 100) : 0); \
        snprintf(val, sizeof(val), "%d", ready ? (value) : 0); \
        font_draw_string(graybuf, width, val_x, iy, ready ? val : "--", UI_BLACK); \
    } while(0)

    /* 1. Mood */
    DRAW_STAT_ROW(font_draw_smile, state->mood, state->mood);
    iy += row_h;

    /* 2. Energy */
    DRAW_STAT_ROW(font_draw_bolt, state->energy, state->energy);
    iy += row_h;

    /* 3. Satiety */
    DRAW_STAT_ROW(font_draw_fork_knife, state->satiety, state->satiety);
    iy += row_h;

    /* 4. Beans */
    font_draw_bean(graybuf, width, icon_x, iy, UI_BLACK);
    draw_progress_bar(graybuf, width, height, bar_x, iy, bar_w, ready ? beans_progress_pct(state->coins) : 0);
    snprintf(val, sizeof(val), "%d", ready ? clamp_i(state->coins, 0, AURA_BEANS_MAX) : 0);
    font_draw_string(graybuf, width, val_x, iy, ready ? val : "--", UI_BLACK);

    #undef DRAW_STAT_ROW

    /* ── Dotted rule ── */
    iy += row_h + 2;
    draw_dotted_rule(graybuf, width, height, bx + 6, iy, bw - 12, UI_BLACK);

    /* ── Quota rows (current token plan + real remaining windows) ── */
    /* Keep both quota bars inside the 136px status panel.  The previous
     * spacing put the second bar at y=157..162, outside the panel and into
     * the scene, which appeared as a fixed dark line on the display. */
    iy += 4;
    const char *quota_title =
        (state->quota_ready && state->quota_headline[0]) ? state->quota_headline :
        (state->quota_ready && state->quota_provider[0]) ? state->quota_provider :
        "TOKEN";
    const char *quota_primary_text =
        (state->quota_ready && state->quota_primary_text[0]) ? state->quota_primary_text :
        (state->quota_ready && state->quota_text[0]) ? state->quota_text :
        "--";
    const char *quota_secondary_text =
        (state->quota_ready && state->quota_secondary_text[0]) ? state->quota_secondary_text :
        (state->quota_ready && state->quota_secondary_label[0]) ? state->quota_secondary_label :
        "--";
    int quota_primary_pct = state->quota_ready ? clamp_i(state->quota_primary_percent, 0, 100) : 0;
    int quota_secondary_pct = state->quota_ready ? clamp_i(state->quota_secondary_percent, 0, 100) : 0;
    if (state->quota_ready && quota_primary_pct == 0 && strstr(quota_primary_text, "INCL")) {
        quota_primary_pct = 100;
    }
    draw_centered_ascii(graybuf, width, bx + 4, bw - 8, iy, quota_title, UI_BLACK);

    iy += 11;
    draw_centered_ascii(graybuf, width, bx + 6, bw - 12, iy, quota_primary_text, UI_BLACK);
    draw_progress_bar(graybuf, width, height, bx + 14, iy + 8, bw - 28, quota_primary_pct);

    iy += 16;
    draw_centered_ascii(graybuf, width, bx + 6, bw - 12, iy, quota_secondary_text, UI_BLACK);
    draw_progress_bar(graybuf, width, height, bx + 14, iy + 8, bw - 28, quota_secondary_pct);
}

/* ================================================================== */
/*  右面板 → 统一底部工作/结算面板 (暗底，同位置原地过渡)              */
/* ================================================================== */

/* Draw 112×112 1-bit pixel Aura work animation at 1:1 native RLCD resolution */
static void draw_work_sprite(uint8_t *buf, int buf_w, int buf_h,
                             int x, int y, int dst_w, int dst_h, int tick)
{
    if (!buf || UI_ANIM_WORK_AURA.frame_count == 0) return;
    int scale = dst_w / (int)UI_ANIM_WORK_AURA.w;
    if (scale < 1) scale = 1;
    int draw_w = (int)UI_ANIM_WORK_AURA.w * scale;
    int draw_h = (int)UI_ANIM_WORK_AURA.h * scale;
    int ox = x + (dst_w - draw_w) / 2;
    int oy = y + (dst_h - draw_h) / 2;
    fill_rect(buf, buf_w, buf_h, x, y, dst_w, dst_h, UI_WHITE);
    uint8_t frame = (uint8_t)((tick / 3) % UI_ANIM_WORK_AURA.frame_count);
    ui_anim_draw_1bit(buf, buf_w, buf_h, &UI_ANIM_WORK_AURA, frame,
                      ox, oy, scale, UI_BLACK, UI_WHITE);
}

void panels_draw_right(uint8_t *graybuf, int width, int height,
                       const aura_state_t *state)
{
    if (!state->agent_panel_visible) return;

    bool is_settle = (strcmp(state->agent_title, "SETTLE") == 0);

    if (!is_settle && (state->ui_mode == AURA_UI_LISTENING || state->ui_mode == AURA_UI_SPEAKING)) {
        return;
    }

    const int panel_w = 126;
    const int panel_h = is_settle ? 80 : 136;
    const int r = 5;
    /* 右边框与底部对话框（376 宽居中，右边距 12）严格对齐 */
    const int panel_x = width - panel_w - 12;
    /* 位置固定：始终停在对话框上方（对话框 376×80、底边距 26、间隙 4），
     * 不管对话框当下是否可见——避免面板在两个位置之间跳动。 */
    const int panel_y = height - 80 - 26 - panel_h - 4;

    draw_rounded_dark_box(graybuf, width, height, panel_x, panel_y, panel_w, panel_h, r);

    if (is_settle) {
        /* ── SETTLE ── vertically centered layout
         * Total content: REWARD(8) + gap(4) + rule(1) + gap(6) + icons(10) + gap(6) + rule(1) + gap(6) + text(12) = 54
         * Margin: (80 - 54) / 2 = 13 top
         */
        int top_margin = (panel_h - 54) / 2;

        draw_centered_ascii(graybuf, width, panel_x, panel_w, panel_y + top_margin, "REWARD", UI_WHITE);
        fill_rect(graybuf, width, height, panel_x + 12, panel_y + top_margin + 12, panel_w - 24, 1, UI_WHITE);

        int iy = panel_y + top_margin + 19;
        int col_w = (panel_w - 24) / 3;  /* ~34px per column */
        int cx = panel_x + 12;
        char val[12];

        font_draw_bean(graybuf, width, cx + 2, iy, UI_WHITE);
        snprintf(val, sizeof(val), "%+d", state->settle_beans_delta);
        font_draw_string(graybuf, width, cx + 12, iy, val, UI_WHITE);

        cx += col_w;
        font_draw_bolt(graybuf, width, cx + 2, iy, UI_WHITE);
        snprintf(val, sizeof(val), "%+d", state->settle_energy_delta);
        font_draw_string(graybuf, width, cx + 12, iy, val, UI_WHITE);

        cx += col_w;
        font_draw_smile(graybuf, width, cx + 2, iy, UI_WHITE);
        snprintf(val, sizeof(val), "%+d", state->settle_mood_delta);
        font_draw_string(graybuf, width, cx + 12, iy, val, UI_WHITE);

        fill_rect(graybuf, width, height, panel_x + 12, iy + 15, panel_w - 24, 1, UI_WHITE);

        const char *continue_text = state->ui_language == 1 ? "Press key" :
                                    state->ui_language == 2 ? "ボタンで続ける" : "按键继续";
        draw_centered_utf8(graybuf, width, panel_x, panel_w,
                           panel_y + panel_h - top_margin - 12,
                           continue_text, UI_WHITE);

    } else {
        /* ── WORK ── remade 56x56→112x112 pixel Aura, hearts centered below */
        int sp_sz = 112;
        int sp_x = panel_x + (panel_w - sp_sz) / 2;
        int sp_y = panel_y + 6;
        draw_work_sprite(graybuf, width, height, sp_x, sp_y, sp_sz, sp_sz,
                         state->ui_anim_tick);

        /* Hearts vertically centered in remaining space */
        int prog = clamp_i(state->agent_progress, 0, 100);
        int n_hearts = 10;
        int solid = (n_hearts * prog) / 100;
        bool flash_next = (prog % 10) != 0 && solid < n_hearts;
        int heart_h = 7;
        int remaining = panel_h - (sp_y - panel_y) - sp_sz;  /* space below sprite */
        int hy = sp_y + sp_sz + (remaining - heart_h) / 2;
        int heart_spacing = 10;
        int hearts_w = n_hearts * heart_spacing;
        int hx = panel_x + (panel_w - hearts_w) / 2;
        for (int i = 0; i < n_hearts; i++) {
            bool filled = (i < solid);
            if (flash_next && i == solid && ((state->ui_anim_tick / 2) % 2) == 0)
                filled = true;
            draw_heart_7(graybuf, width, height, hx, hy, filled, UI_WHITE);
            hx += heart_spacing;
        }
    }
}

/* ================================================================== */
/*  录音胶囊                                                           */
/* ================================================================== */
static void draw_rounded_dark_box(uint8_t *buf, int buf_w, int buf_h,
                                  int x, int y, int w, int h, int r)
{
    /* Black-filled rectangle with rounded corners and white border */
    fill_rect(buf, buf_w, buf_h, x + r, y, w - 2 * r, h, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x, y + r, w, h - 2 * r, UI_BLACK);

    /* Fill corner rects */
    fill_rect(buf, buf_w, buf_h, x + 1, y + 1, r - 1, r - 1, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x + w - r, y + 1, r - 1, r - 1, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x + 1, y + h - r, r - 1, r - 1, UI_BLACK);
    fill_rect(buf, buf_w, buf_h, x + w - r, y + h - r, r - 1, r - 1, UI_BLACK);

    /* Outer border — horizontal */
    fill_rect(buf, buf_w, buf_h, x + r, y, w - 2 * r, 1, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, x + r, y + h - 1, w - 2 * r, 1, UI_WHITE);
    /* Outer border — vertical */
    fill_rect(buf, buf_w, buf_h, x, y + r, 1, h - 2 * r, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, x + w - 1, y + r, 1, h - 2 * r, UI_WHITE);

    /* Corner pixels for smooth rounding (r=3 or similar) */
    if (r >= 3) {
        /* top-left */
        fill_rect(buf, buf_w, buf_h, x + 1, y + r - 1, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + r - 1, y + 1, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + 2, y + 1, r - 3, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + 1, y + 2, 1, r - 3, UI_WHITE);
        /* top-right */
        fill_rect(buf, buf_w, buf_h, x + w - 2, y + r - 1, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - r, y + 1, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - r + 1, y + 1, r - 3, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - 2, y + 2, 1, r - 3, UI_WHITE);
        /* bottom-left */
        fill_rect(buf, buf_w, buf_h, x + 1, y + h - r, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + r - 1, y + h - 2, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + 2, y + h - 2, r - 3, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + 1, y + h - r + 1, 1, r - 3, UI_WHITE);
        /* bottom-right */
        fill_rect(buf, buf_w, buf_h, x + w - 2, y + h - r, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - r, y + h - 2, 1, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - r + 1, y + h - 2, r - 3, 1, UI_WHITE);
        fill_rect(buf, buf_w, buf_h, x + w - 2, y + h - r + 1, 1, r - 3, UI_WHITE);
    }

    /* Inner border (3px inset) */
    int ix = x + 3, iy = y + 3, iw = w - 6, ih = h - 6;
    int ir = (r > 3) ? r - 2 : 1;
    fill_rect(buf, buf_w, buf_h, ix + ir, iy, iw - 2 * ir, 1, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, ix + ir, iy + ih - 1, iw - 2 * ir, 1, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, ix, iy + ir, 1, ih - 2 * ir, UI_WHITE);
    fill_rect(buf, buf_w, buf_h, ix + iw - 1, iy + ir, 1, ih - 2 * ir, UI_WHITE);
}

static void draw_recording_capsule(uint8_t *graybuf, int width, int height,
                                   const aura_state_t *state)
{
    /*
     * "Listening Bar" — the waveform is the message.
     *
     * ┌──────────────────────────────────────────────────────────┐
     * │  ●  ▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌▌  │
     * │                 按住录音 · 松开发送                       │
     * └──────────────────────────────────────────────────────────┘
     *
     * 280×44, centered, 6px from bottom.
     * Single thin border. No inner border. No mic icon. No title.
     * The waveform itself communicates "listening".
     */
    const int pw = 280;
    const int ph = 44;
    const int r = 5;
    int x = (width - pw) / 2;
    int y = height - ph - 28;  /* raised for better visual balance */
    int amp = clamp_i(state->mic_level, 0, 100);

    /* ── Dark capsule: single thin white border ── */
    fill_rect(graybuf, width, height, x + r, y, pw - 2 * r, ph, UI_BLACK);
    fill_rect(graybuf, width, height, x, y + r, pw, ph - 2 * r, UI_BLACK);
    fill_rect(graybuf, width, height, x + 2, y + 2, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + pw - r - 1, y + 2, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + 2, y + ph - r - 1, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + pw - r - 1, y + ph - r - 1, r - 1, r - 1, UI_BLACK);
    /* Single border */
    fill_rect(graybuf, width, height, x + r, y, pw - 2 * r, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r, y + ph - 1, pw - 2 * r, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x, y + r, 1, ph - 2 * r, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 1, y + r, 1, ph - 2 * r, UI_WHITE);
    /* Smooth corners (r=5) */
    fill_rect(graybuf, width, height, x + 1, y + r - 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r - 1, y + 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 2, y + 1, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + 2, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + r - 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r, y + 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r + 1, y + 1, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + 2, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + ph - r, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r - 1, y + ph - 2, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 2, y + ph - 2, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + ph - r + 1, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + ph - r, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r, y + ph - 2, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r + 1, y + ph - 2, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + ph - r + 1, 1, r - 3, UI_WHITE);

    /* ── Pulsing indicator dot (5×5) ── */
    {
        int dx = x + 12;
        int dy = y + 9;
        bool filled = ((state->ui_anim_tick / 3) % 2) == 0;
        static const uint8_t dot_f[] = {0x0E,0x1F,0x1F,0x1F,0x0E};
        static const uint8_t dot_r[] = {0x0E,0x11,0x11,0x11,0x0E};
        const uint8_t *bmp = filled ? dot_f : dot_r;
        for (int row = 0; row < 5; row++)
            for (int col = 0; col < 5; col++)
                if (bmp[row] & (1 << (4 - col)))
                    graybuf[(dy + row) * width + dx + col] = UI_WHITE;
    }

    /* ── Wide waveform (32 bars) ── */
    {
        static const float w32[] = {
            0.15f,0.22f,0.30f,0.38f,0.46f,0.54f,0.62f,0.72f,
            0.80f,0.86f,0.92f,0.96f,0.99f,1.00f,0.99f,0.96f,
            0.96f,0.99f,1.00f,0.99f,0.96f,0.92f,0.86f,0.80f,
            0.72f,0.62f,0.54f,0.46f,0.38f,0.30f,0.22f,0.15f
        };
        static float env = 0.0f;
        const int bars = 32, bw = 3, bg = 2;
        const int max_h = 14, min_h = 2;
        float tgt = (float)clamp_i(amp, 0, 100) / 100.0f;
        int tick = state->ui_anim_tick;
        if (tick <= 1) {
            env = tgt;
        } else if (tgt > env) {
            env += (tgt - env) * 0.35f;
        } else {
            env += (tgt - env) * 0.12f;
        }
        if (env < 0) env = 0;
        if (env > 1) env = 1;

        int wave_total = bars * (bw + bg) - bg;  /* 158px */
        int wave_left = x + 24;
        int wave_right = x + pw - 10;
        int wave_x = wave_left + ((wave_right - wave_left) - wave_total) / 2;
        int wave_cy = y + 11;  /* vertical center of waveform row */

        for (int i = 0; i < bars; i++) {
            uint32_t seed = (uint32_t)(tick * 1103515245u + (i + 1) * 12345u);
            float jit = (((seed >> 16) & 0xFF) / 255.0f) * 0.05f - 0.025f;
            float lv = (0.08f + env * 1.9f) * w32[i] * (1.0f + jit);
            int h = min_h + (int)(lv * max_h + 0.5f);
            h = clamp_i(h, min_h, max_h + min_h);
            int sx = wave_x + i * (bw + bg);
            fill_rect(graybuf, width, height, sx, wave_cy - h / 2, bw, h, UI_WHITE);
        }
    }

    /* ── Hint — understated, centered ── */
    const char *record_hint = state->continuous_dialogue_active
        ? (state->ui_language == 1 ? "Press left to exit continuous chat" :
           state->ui_language == 2 ? "左キーで連続会話を終了" :
                                      "按左键退出连续聊天")
        : (state->ui_language == 1 ? "Hold to talk · Release to send" :
           state->ui_language == 2 ? "長押しで話す・離して送信" :
                                      "按住说话 · 松开发送");
    draw_centered_utf8(graybuf, width, x, pw, y + 25, record_hint, UI_WHITE);
}

/* ================================================================== */
/*  对话框 — 暗底 + Emoji 头像                                         */
/* ================================================================== */
void panels_draw_dialogue(uint8_t *graybuf, int width, int height,
                          const aura_state_t *state)
{
    if (state->ui_mode == AURA_UI_LISTENING) {
        draw_recording_capsule(graybuf, width, height, state);
        return;
    }
    if (state->ui_mode == AURA_UI_PROCESSING) return;
    if (state->display_text[0] == '\0' || state->dialogue_ticks_left <= 0) return;

    /*
     * Dialogue box — dark fill, same design language as listening bar.
     *
     * ┌──────────────────────────────────────────────────────────────────┐
     * │                                                                  │
     * │  北京现在多云，23度，                                 ┌──────┐  │
     * │  湿度42%。                                           │ emoji │  │
     * │                                              ▼       └──────┘  │
     * │                                                                  │
     * └──────────────────────────────────────────────────────────────────┘
     *
     * 376×80, centered, 8px from bottom
     */
    const int pw = 376;
    const int ph = 80;
    const int r = 5;
    int x = (width - pw) / 2;
    int y = height - ph - 26;

    /* ── Dark box with single thin white border (same as listening bar) ── */
    fill_rect(graybuf, width, height, x + r, y, pw - 2 * r, ph, UI_BLACK);
    fill_rect(graybuf, width, height, x, y + r, pw, ph - 2 * r, UI_BLACK);
    fill_rect(graybuf, width, height, x + 2, y + 2, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + pw - r - 1, y + 2, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + 2, y + ph - r - 1, r - 1, r - 1, UI_BLACK);
    fill_rect(graybuf, width, height, x + pw - r - 1, y + ph - r - 1, r - 1, r - 1, UI_BLACK);
    /* Border */
    fill_rect(graybuf, width, height, x + r, y, pw - 2 * r, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r, y + ph - 1, pw - 2 * r, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x, y + r, 1, ph - 2 * r, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 1, y + r, 1, ph - 2 * r, UI_WHITE);
    /* Smooth corners */
    fill_rect(graybuf, width, height, x + 1, y + r - 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r - 1, y + 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 2, y + 1, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + 2, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + r - 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r, y + 1, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r + 1, y + 1, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + 2, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + ph - r, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + r - 1, y + ph - 2, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 2, y + ph - 2, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + 1, y + ph - r + 1, 1, r - 3, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + ph - r, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r, y + ph - 2, 1, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - r + 1, y + ph - 2, r - 3, 1, UI_WHITE);
    fill_rect(graybuf, width, height, x + pw - 2, y + ph - r + 1, 1, r - 3, UI_WHITE);

    /* ── Face portrait (bottom-right corner, follows emotion -> outfit) ── */
    const int emoji_sz = 52;  /* rendered size */
    int emoji_x = x + pw - emoji_sz - 10;
    int emoji_y = y + (ph - emoji_sz) / 2;
    draw_face(graybuf, width, height, emoji_x, emoji_y, emoji_sz,
              state->current_outfit, state->current_emotion);

    /* ── Text area (white text on dark bg, left of portrait) ── */
    int txt_x = x + 14;
    int txt_y = y + 12;
    int txt_max_x = emoji_x - 14;
    int txt_max_y = y + ph - 12;
    int max_lines = (txt_max_y - txt_y) / 16;
    if (max_lines < 1) max_lines = 1;
    int page_count = wrapped_utf8_page_count(state->display_text, txt_x, txt_max_x, max_lines);
    int page_index = 0;
    if (page_count > 1) {
        int progress = state->dialogue_page_tick;
        if (progress < 0) progress = 0;
        if (progress > 999) progress = 999;
        page_index = (progress * page_count) / 1000;
        if (page_index >= page_count) page_index = page_count - 1;
    }
    draw_wrapped_utf8_page(graybuf, width,
                           txt_x, txt_y, txt_max_x, max_lines,
                           state->display_text, page_index, UI_WHITE);

    /* ── Pulsing ▼ indicator ── */
    if ((state->ui_anim_tick / 3) % 2 == 0) {
        int tri_cx = emoji_x - 14;
        int tri_y = y + ph - 16;
        fill_rect(graybuf, width, height, tri_cx - 3, tri_y,     7, 1, UI_WHITE);
        fill_rect(graybuf, width, height, tri_cx - 2, tri_y + 1, 5, 1, UI_WHITE);
        fill_rect(graybuf, width, height, tri_cx - 1, tri_y + 2, 3, 1, UI_WHITE);
        fill_rect(graybuf, width, height, tri_cx,     tri_y + 3, 1, 1, UI_WHITE);
    }
    if (page_count > 1) {
        char page_label[24];
        snprintf(page_label, sizeof(page_label), "%d/%d", page_index + 1, page_count);
        font_draw_string(graybuf, width, emoji_x - 38, y + ph - 15, page_label, UI_WHITE);
    }
}

/* ================================================================== */
/*  信息板 — legacy inline layout (kept out of production builds)       */
/* ================================================================== */

/* The production information board lives in panels_info_board.c. The former
 * inline implementation is retained below as source history only and is not
 * compiled, preventing two definitions of panels_draw_info_board(). */
#if 0

static void info_board_scaled_large_text(uint8_t *buf, int buf_w, int buf_h,
                                         int x, int y, int scale,
                                         const char *text, uint8_t fg,
                                         uint8_t bg)
{
    if (!text || scale < 1) return;
    while (*text) {
        uint8_t glyph[8 * 12];
        memset(glyph, bg, sizeof(glyph));
        font_draw_char_large(glyph, 8, 0, 0, *text, fg);
        for (int gy = 0; gy < 12; gy++) {
            for (int gx = 0; gx < 8; gx++) {
                uint8_t value = glyph[gy * 8 + gx];
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        int px = x + gx * scale + dx;
                        int py = y + gy * scale + dy;
                        if (px >= 0 && px < buf_w && py >= 0 && py < buf_h)
                            buf[py * buf_w + px] = value;
                    }
                }
            }
        }
        x += 9 * scale;
        text++;
    }
}

static void info_board_center_utf8(uint8_t *buf, int buf_w, int x, int w,
                                   int y, const char *text, uint8_t color)
{
    int text_w = font_utf8_width(text ? text : "");
    font_draw_utf8(buf, buf_w, x + (w - text_w) / 2, y,
                   text ? text : "", color);
}

static int info_board_weekday(const aura_state_t *state)
{
    /* Gregorian weekday, Sunday=0. The year is only needed for the weekday;
     * use the synchronized system year and keep a deterministic fallback. */
    time_t now = time(NULL);
    struct tm local = {0};
    int year = 2026;
    if (now > 0 && localtime_r(&now, &local) && local.tm_year >= 100)
        year = local.tm_year + 1900;
    int month = clamp_i(state->month, 1, 12);
    int day = clamp_i(state->day, 1, 31);
    if (month < 3) {
        month += 12;
        year--;
    }
    return (year + year / 4 - year / 100 + year / 400 +
            (13 * (month + 1)) / 5 + day) % 7;
}

static void info_board_progress(uint8_t *buf, int bw, int bh,
                                int x, int y, int w, int h, int pct,
                                uint8_t bg, uint8_t fg)
{
    const int segments = 12;
    const int gap = 2;
    int inner_x = x + 2;
    int inner_y = y + 2;
    int inner_w = w - 4;
    int seg_w = (inner_w - gap * (segments - 1)) / segments;
    int filled = (segments * clamp_i(pct, 0, 100) + 99) / 100;
    stroke_rect(buf, bw, bh, x, y, w, h, fg);
    for (int i = 0; i < segments; i++) {
        int sx = inner_x + i * (seg_w + gap);
        fill_rect(buf, bw, bh, sx, inner_y, seg_w, h - 4,
                  i < filled ? fg : bg);
    }
}

static void info_board_weather_icon(uint8_t *buf, int bw, int bh,
                                    int x, int y, int icon, uint8_t color)
{
    icon = clamp_i(icon, 0, 4);
    if (icon == 0) {
        fill_rect(buf, bw, bh, x + 5, y + 5, 5, 5, color);
        fill_rect(buf, bw, bh, x + 6, y + 2, 3, 1, color);
        fill_rect(buf, bw, bh, x + 6, y + 11, 3, 1, color);
        fill_rect(buf, bw, bh, x + 2, y + 6, 1, 3, color);
        fill_rect(buf, bw, bh, x + 11, y + 6, 1, 3, color);
        fill_rect(buf, bw, bh, x + 3, y + 3, 1, 1, color);
        fill_rect(buf, bw, bh, x + 10, y + 3, 1, 1, color);
        fill_rect(buf, bw, bh, x + 3, y + 10, 1, 1, color);
        fill_rect(buf, bw, bh, x + 10, y + 10, 1, 1, color);
        return;
    }
    fill_rect(buf, bw, bh, x + 2, y + 8, 11, 4, color);
    fill_rect(buf, bw, bh, x + 4, y + 6, 7, 5, color);
    fill_rect(buf, bw, bh, x + 7, y + 4, 4, 6, color);
    if (icon == 1) return;
    if (icon == 4) {
        fill_rect(buf, bw, bh, x + 1, y + 10, 4, 2, color);
        fill_rect(buf, bw, bh, x + 9, y + 3, 3, 2, color);
        return;
    }
    if (icon == 2) {
        for (int i = 0; i < 3; i++) {
            fill_rect(buf, bw, bh, x + 3 + i * 4, y + 12, 1, 2, color);
            fill_rect(buf, bw, bh, x + 4 + i * 4, y + 14, 1, 1, color);
        }
    } else {
        fill_rect(buf, bw, bh, x + 3, y + 12, 2, 2, color);
        fill_rect(buf, bw, bh, x + 7, y + 13, 2, 2, color);
        fill_rect(buf, bw, bh, x + 11, y + 12, 2, 2, color);
    }
}

static bool info_board_stale(int64_t updated_ms, int64_t now_ms)
{
    return updated_ms > 0 && (now_ms - updated_ms) > (30LL * 60LL * 1000LL);
}

void panels_draw_info_board(uint8_t *graybuf, int width, int height,
                            const aura_state_t *state)
{
    if (!graybuf || !state) return;

    const int64_t now_ms = esp_timer_get_time() / 1000;
    const bool sleeping = state->world_sleeping;
    const uint8_t bg = sleeping ? UI_BLACK : UI_WHITE;
    const uint8_t fg = sleeping ? UI_WHITE : UI_BLACK;
    const int lang = clamp_i(state->ui_language, 0, 2);
    /* The production status bar is rendered by renderer.c first. Never clear
     * or redraw it here: panel-test is only a replacement for the body. */
    const int content_top = STATUS_BAR_HEIGHT;
    fill_rect(graybuf, width, height, 0, content_top,
              width, height - content_top, bg);

    /* A: date, weekday, and optional calendar metadata. */
    char date_text[12];
    snprintf(date_text, sizeof(date_text), "%02d/%02d",
             clamp_i(state->month, 1, 12), clamp_i(state->day, 1, 31));
    info_board_scaled_large_text(graybuf, width, height, 12, 28, 3, date_text, fg, bg);

    static const char *const week_zh[] = {"星期日", "星期一", "星期二", "星期三",
                                          "星期四", "星期五", "星期六"};
    static const char *const week_en[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    static const char *const week_ja[] = {"日曜日", "月曜日", "火曜日", "水曜日",
                                          "木曜日", "金曜日", "土曜日"};
    int weekday = info_board_weekday(state);
    const char *weekday_text = lang == 1 ? week_en[weekday] :
                               lang == 2 ? week_ja[weekday] : week_zh[weekday];
    font_draw_utf8(graybuf, width, 162, 38, weekday_text, fg);
    fill_rect(graybuf, width, height, 12, 72, 188, 1, fg);
    font_draw_utf8(graybuf, width, 12, 80, state->lunar_text[0] ? state->lunar_text : "--", fg);
    font_draw_utf8(graybuf, width, 12, 100, state->season_text[0] ? state->season_text : "--", fg);

    /* B: weather is real only after a gateway update; stale values get a dot. */
    bool weather_current = state->weather_valid && state->last_weather_update_ms > 0;
    bool weather_stale = info_board_stale(state->last_weather_update_ms, now_ms);
    if (weather_current) info_board_weather_icon(graybuf, width, height, 216, 30, state->weather_icon, fg);
    char temp[20];
    if (weather_current) {
        snprintf(temp, sizeof(temp), "%.0f*%s", state->temperature, weather_stale ? "." : "");
        info_board_scaled_large_text(graybuf, width, height, 240, 28, 3, temp, fg, bg);
    } else {
        info_board_scaled_large_text(graybuf, width, height, 240, 28, 3, "--*", fg, bg);
    }
    font_draw_utf8(graybuf, width, 216, 66,
                   weather_current && state->weather_city[0] ? state->weather_city : "--", fg);
    fill_rect(graybuf, width, height, 216, 84, 176, 1, fg);
    char range[24];
    if (weather_current && state->weather_low > -90.0f && state->weather_high > -90.0f) {
        snprintf(range, sizeof(range), "%.0f* - %.0f*", state->weather_low, state->weather_high);
    } else {
        strlcpy(range, "--* - --*", sizeof(range));
    }
    font_draw_string_2x(graybuf, width, 216, 88, range, fg);

    /* C: quota values are drawn only after a real status payload arrives. */
    fill_rect(graybuf, width, height, 8, 120, 384, 1, fg);
    const char *aura_title = lang == 1 ? "AURA 5H" : lang == 2 ? "AURA 5時間" : "AURA 5小时";
    font_draw_utf8(graybuf, width, 12, 128, aura_title, fg);
    char quota_value[32];
    int aura_pct = 0;
    if (state->quota_ready && state->quota_primary_limit > 0.0f) {
        if (state->quota_primary_limit == 100.0f)
            snprintf(quota_value, sizeof(quota_value), "%.0f%%%s", state->quota_primary_remaining,
                     info_board_stale(state->last_quota_update_ms, now_ms) ? "." : "");
        else
            snprintf(quota_value, sizeof(quota_value), "%.0f/%.0f%s", state->quota_primary_remaining,
                     state->quota_primary_limit, info_board_stale(state->last_quota_update_ms, now_ms) ? "." : "");
        aura_pct = state->quota_primary_percent;
    } else {
        strlcpy(quota_value, "--", sizeof(quota_value));
    }
    font_draw_string_2x(graybuf, width, 120, 128, quota_value, fg);
    info_board_progress(graybuf, width, height, 200, 129, 188, 12, aura_pct, bg, fg);

    font_draw_string_2x(graybuf, width, 12, 150, "TOKEN", fg);
    int token_pct = 0;
    if (state->quota_ready && state->quota_secondary_limit > 0.0f) {
        token_pct = state->quota_secondary_percent;
        snprintf(quota_value, sizeof(quota_value), "%d%%%s", clamp_i(token_pct, 0, 100),
                 info_board_stale(state->last_quota_update_ms, now_ms) ? "." : "");
    } else {
        strlcpy(quota_value, "--", sizeof(quota_value));
    }
    font_draw_string_2x(graybuf, width, 120, 150, quota_value, fg);
    info_board_progress(graybuf, width, height, 200, 151, 188, 12, token_pct, bg, fg);

    /* D: three real note slots; no placeholder tasks are inserted. */
    fill_rect(graybuf, width, height, 8, 174, 384, 1, fg);
    int note_count = clamp_i(state->note_count, 0, AURA_NOTE_COUNT);
    if (note_count == 0) {
        info_board_center_utf8(graybuf, width, 100, 288, 184,
                               lang == 1 ? "No notes" : lang == 2 ? "メモなし" : "暂无便签", fg);
    }
    for (int i = 0; i < note_count; i++) {
        int y = 183 + i * 24;
        stroke_rect(graybuf, width, height, 12, y + 1, 10, 10, fg);
        if (state->notes[i].done) fill_rect(graybuf, width, height, 14, y + 3, 6, 6, fg);
        font_draw_string_2x(graybuf, width, 28, y,
                            state->notes[i].time[0] ? state->notes[i].time : "--:--", fg);
        font_draw_utf8(graybuf, width, 100, y,
                       state->notes[i].text[0] ? state->notes[i].text : "--", fg);
    }
}
#endif /* legacy inline information board disabled */

/* ================================================================== */
/*  Dedicated Music Now Playing & Wi-Fi File Transfer Pages (400x300) */
/* ================================================================== */

static void draw_utf8_clipped_box(uint8_t *buf, int buf_w, int x, int y,
                                  int max_w, const char *text, uint8_t color)
{
    if (!buf || !text || !text[0] || max_w <= 0) return;
    if (font_utf8_width(text) <= max_w) {
        font_draw_utf8(buf, buf_w, x, y, text, color);
        return;
    }
    char out[128];
    size_t pos = 0;
    int used = 0;
    const int ellipsis_w = 26;
    int limit = max_w > ellipsis_w ? (max_w - ellipsis_w) : max_w;
    const char *p = text;
    while (*p && pos + 5 < sizeof(out)) {
        int clen = 1, cw = 9;
        utf8_char_metrics(p, &clen, &cw);
        if (used + cw > limit) break;
        if (pos + (size_t)clen + 4 >= sizeof(out)) break;
        memcpy(out + pos, p, (size_t)clen);
        pos += (size_t)clen;
        used += cw;
        p += clen;
    }
    if (max_w > ellipsis_w && pos + 4 <= sizeof(out)) {
        memcpy(out + pos, "...", 4);
    } else {
        out[pos] = '\0';
    }
    font_draw_utf8(buf, buf_w, x, y, out, color);
}

static void draw_corner_ticks(uint8_t *buf, int bw, int bh,
                              int x, int y, int w, int h, uint8_t color)
{
    const int len = 7;
    fill_rect(buf, bw, bh, x, y, len, 1, color);
    fill_rect(buf, bw, bh, x, y, 1, len, color);
    fill_rect(buf, bw, bh, x + w - len, y, len, 1, color);
    fill_rect(buf, bw, bh, x + w - 1, y, 1, len, color);
    fill_rect(buf, bw, bh, x, y + h - 1, len, 1, color);
    fill_rect(buf, bw, bh, x, y + h - len, 1, len, color);
    fill_rect(buf, bw, bh, x + w - len, y + h - 1, len, 1, color);
    fill_rect(buf, bw, bh, x + w - 1, y + h - len, 1, len, color);
}

static void draw_play_pause_glyph(uint8_t *buf, int bw, int bh,
                                  int x, int y, bool paused, uint8_t color)
{
    if (paused) {
        fill_rect(buf, bw, bh, x + 1, y + 1, 3, 10, color);
        fill_rect(buf, bw, bh, x + 7, y + 1, 3, 10, color);
    } else {
        /* 11px tall crisp right-pointing triangle */
        for (int row = 0; row < 11; row++) {
            int span = (row <= 5) ? (row * 2 + 1) : ((10 - row) * 2 + 1);
            int w = (span + 1) / 2 + 1;
            if (w > 8) w = 8;
            fill_rect(buf, bw, bh, x + 2, y + 1 + row, w, 1, color);
        }
    }
}

static void draw_folder_glyph(uint8_t *buf, int bw, int bh,
                              int x, int y, uint8_t color)
{
    fill_rect(buf, bw, bh, x, y + 1, 5, 2, color);
    stroke_rect(buf, bw, bh, x, y + 3, 13, 9, color);
    fill_rect(buf, bw, bh, x + 1, y + 4, 11, 2, color);
}

static void draw_vinyl_disc(uint8_t *buf, int bw, int bh,
                            int cx, int cy, int r, bool playing, uint32_t anim_tick)
{
    /* Outer disc & grooves in crisp 1-bit pixel art */
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            int px = cx + dx;
            int py = cy + dy;
            if (px < 0 || px >= bw || py < 0 || py >= bh) continue;
            if (d2 <= r * r && d2 >= (r - 2) * (r - 2)) {
                buf[py * bw + px] = UI_BLACK;
            } else if (d2 <= (r - 5) * (r - 5) && d2 >= (r - 6) * (r - 6)) {
                buf[py * bw + px] = UI_BLACK;
            } else if (d2 <= (r - 11) * (r - 11) && d2 >= (r - 12) * (r - 12)) {
                buf[py * bw + px] = UI_BLACK;
            } else if (d2 <= 11 * 11 && d2 >= 4 * 4) {
                buf[py * bw + px] = UI_BLACK;
            }
        }
    }
    /* Animated tonearm / specular spoke when playing */
    int phase = playing ? (int)(anim_tick % 4) : 0;
    int sx = (phase == 0 || phase == 2) ? (cx + 12) : (cx - 14);
    int sy = (phase < 2) ? (cy - 14) : (cy + 12);
    fill_rect(buf, bw, bh, sx, sy, 3, 3, UI_BLACK);
    /* Tonearm bar from top-right corner toward disc */
    fill_rect(buf, bw, bh, cx + r - 3, cy - r + 2, 4, 4, UI_BLACK);
    int arm_len = playing ? 16 : 12;
    for (int i = 0; i < arm_len; i++) {
        fill_rect(buf, bw, bh, cx + r - 2 - i / 2, cy - r + 5 + i, 2, 1, UI_BLACK);
    }
}

static void format_mm_ss(uint32_t ms, char *out, size_t out_sz)
{
    uint32_t total_sec = ms / 1000u;
    uint32_t mins = total_sec / 60u;
    uint32_t secs = total_sec % 60u;
    if (mins > 999u) mins = 999u;
    snprintf(out, out_sz, "%02lu:%02lu", (unsigned long)mins, (unsigned long)secs);
}

static inline int p_utf8_cy(int box_y, int box_h)
{
    return box_y + (box_h - 14) / 2;
}

static inline int p_ascii_cy(int box_y, int box_h)
{
    return box_y + (box_h - 7) / 2;
}

static inline int p_ascii2x_cy(int box_y, int box_h)
{
    return box_y + (box_h - 14) / 2;
}

static int p_rrect_dx(int r, int dy)
{
    if (r <= 0 || dy <= 0) return 0;
    if (dy >= r) return r;
    int dx = 0;
    while ((dx + 1) * (dx + 1) + dy * dy <= r * r) {
        dx++;
    }
    return r - dx;
}

static void p_rrect_span(int x, int w, int h, int r, int row, int *x0, int *x1)
{
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int inset = 0;
    if (row < r) {
        inset = p_rrect_dx(r, r - row);
    } else if (row >= h - r) {
        inset = p_rrect_dx(r, row - (h - 1 - r));
    }
    *x0 = x + inset;
    *x1 = x + w - inset;
}

static void fill_rrect(uint8_t *buf, int bw, int bh,
                       int x, int y, int w, int h, int r, uint8_t color)
{
    if (!buf || w <= 0 || h <= 0) return;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= bh) continue;
        int x0, x1;
        p_rrect_span(x, w, h, r, row, &x0, &x1);
        fill_rect(buf, bw, bh, x0, py, x1 - x0, 1, color);
    }
}

static void stroke_rrect(uint8_t *buf, int bw, int bh,
                         int x, int y, int w, int h, int r,
                         int thickness, uint8_t color)
{
    if (!buf || w <= 0 || h <= 0 || thickness <= 0) return;
    int ir = r - thickness;
    if (ir < 0) ir = 0;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= bh) continue;
        int ox0, ox1;
        p_rrect_span(x, w, h, r, row, &ox0, &ox1);
        if (row < thickness || row >= h - thickness) {
            fill_rect(buf, bw, bh, ox0, py, ox1 - ox0, 1, color);
        } else {
            int ix0, ix1;
            p_rrect_span(x + thickness, w - thickness * 2, h - thickness * 2,
                         ir, row - thickness, &ix0, &ix1);
            if (ix0 > ox0) fill_rect(buf, bw, bh, ox0, py, ix0 - ox0, 1, color);
            if (ox1 > ix1) fill_rect(buf, bw, bh, ix1, py, ox1 - ix1, 1, color);
        }
    }
}

static void draw_paper_card(uint8_t *buf, int bw, int bh,
                            int x, int y, int w, int h, int r, bool heavy)
{
    fill_rrect(buf, bw, bh, x, y, w, h, r, UI_WHITE);
    stroke_rrect(buf, bw, bh, x, y, w, h, r, heavy ? 2 : 1, UI_BLACK);
}

static void draw_eq_bars(uint8_t *buf, int bw, int bh,
                         int x, int y, bool playing, uint32_t tick, uint8_t color)
{
    if (!playing) {
        fill_rect(buf, bw, bh, x + 2, y + 2, 3, 9, color);
        fill_rect(buf, bw, bh, x + 7, y + 2, 3, 9, color);
        return;
    }
    static const int s_h[4][3] = {
        { 10, 5, 8 },
        { 6, 11, 4 },
        { 4, 8, 11 },
        { 9, 4, 7 },
    };
    const int *bars = s_h[tick & 3u];
    for (int i = 0; i < 3; i++) {
        int h = bars[i];
        fill_rect(buf, bw, bh, x + i * 4, y + (11 - h), 3, h, color);
    }
}

static const char *music_mode_label(int mode, int lang)
{
    if (lang == 1) {
        switch (mode) {
            case 1: return "SHUF";
            case 2: return "REP1";
            default: return "SEQ";
        }
    }
    if (lang == 2) {
        switch (mode) {
            case 1: return "ランダム";
            case 2: return "1曲リピート";
            default: return "順番";
        }
    }
    switch (mode) {
        case 1: return "随机";
        case 2: return "单曲";
        default: return "顺序";
    }
}

void panels_draw_music_now_playing(uint8_t *graybuf, int width, int height,
                                   const aura_state_t *state,
                                   const panels_music_view_t *mv)
{
    if (!graybuf || !state || !mv) return;
    const int lang = clamp_i(state->ui_language, 0, 2);

    /* Pure Paper & Ink canvas + shared top status bar */
    fill_rect(graybuf, width, height, 0, 0, width, height, UI_WHITE);
    status_bar_draw(graybuf, width, state);

    /* ── Top Hero Now-Playing Paper Card (y = 22..149) ── */
    const int nx = 10, ny = 22, nw = 380, nh = 128;
    draw_paper_card(graybuf, width, height, nx, ny, nw, nh, 8, false);

    /* 1:1 native RLCD (108x116) NB3 pixel-art animated Aura with headphones */
    uint8_t music_frame = (mv->active && !mv->paused && UI_ANIM_MUSIC_AURA.frame_count > 0)
        ? (uint8_t)(mv->anim_tick % UI_ANIM_MUSIC_AURA.frame_count)
        : 0;
    int music_scale = (UI_ANIM_MUSIC_AURA.w <= 60) ? 2 : 1;
    ui_anim_draw_1bit(graybuf, width, height, &UI_ANIM_MUSIC_AURA, music_frame,
                      nx + 7, ny + 8, music_scale, UI_BLACK, UI_WHITE);

    for (int vy = ny + 10; vy < ny + nh - 10; vy += 3) {
        if (vy >= 0 && vy < height) {
            graybuf[vy * width + (nx + 121)] = UI_BLACK;
        }
    }

    const int meta_x = nx + 129;
    const int meta_w = nw - 139;

    /* Row 1: Status badge (left) + mode pill + index (right) */
    const char *state_label = !mv->active
        ? (lang == 1 ? "STOPPED" : lang == 2 ? "停止" : "已停止")
        : (mv->paused
           ? (lang == 1 ? "PAUSED" : lang == 2 ? "停止中" : "已暂停")
           : (lang == 1 ? "PLAYING" : lang == 2 ? "再生中" : "播放中"));
    const int badge_w = font_utf8_width(state_label) + 20;
    fill_rrect(graybuf, width, height, meta_x, ny + 8, badge_w, 19, 4, UI_BLACK);
    draw_play_pause_glyph(graybuf, width, height, meta_x + 4, ny + 11,
                          mv->paused || !mv->active, UI_WHITE);
    font_draw_utf8(graybuf, width, meta_x + 17, p_utf8_cy(ny + 8, 19), state_label, UI_WHITE);

    char idx_buf[24];
    int cur_idx = (mv->count > 0 && mv->index >= 0) ? (mv->index + 1) : 0;
    snprintf(idx_buf, sizeof(idx_buf), "%d/%d", cur_idx, mv->count > 0 ? mv->count : 0);
    int idx_w = font_string_width_2x(idx_buf);
    int idx_x = meta_x + meta_w - idx_w;
    font_draw_string_2x(graybuf, width, idx_x, p_ascii2x_cy(ny + 8, 19), idx_buf, UI_BLACK);

    const char *mode_txt = music_mode_label(mv->mode, lang);
    int mode_w = font_utf8_width(mode_txt) + 12;
    int mode_x = idx_x - mode_w - 6;
    stroke_rrect(graybuf, width, height, mode_x, ny + 8, mode_w, 19, 4, 1, UI_BLACK);
    draw_centered_utf8(graybuf, width, mode_x, mode_w, p_utf8_cy(ny + 8, 19), mode_txt, UI_BLACK);

    /* Row 2: Dedicated Folder Row */
    const char *folder_txt = (mv->folder && mv->folder[0])
        ? mv->folder
        : (lang == 1 ? "All" : lang == 2 ? "全曲" : "全部音乐");
    draw_folder_glyph(graybuf, width, height, meta_x, ny + 33, UI_BLACK);
    draw_utf8_clipped_box(graybuf, width, meta_x + 16, ny + 32,
                          meta_w - 16, folder_txt, UI_BLACK);

    draw_dotted_rule(graybuf, width, height, meta_x, ny + 51, meta_w, UI_BLACK);

    /* Active Track Title (2 wrapped lines + auto-paging) */
    const char *title_txt = (mv->title && mv->title[0])
        ? mv->title
        : (mv->count == 0
           ? (lang == 1 ? "No audio tracks" : lang == 2 ? "音楽ファイルなし" : "暂无可播放曲目")
           : (lang == 1 ? "Select a track" : lang == 2 ? "曲を選択" : "请选择曲目"));
    const int title_y = ny + 56;
    const int title_max_lines = 2;
    const int title_line_step = 20;
    int title_pages = wrapped_utf8_page_count(title_txt, meta_x, meta_x + meta_w, title_max_lines);
    int title_page = 0;
    if (title_pages > 1) {
        title_page = (int)((mv->anim_tick / 16u) % (uint32_t)title_pages);
    }
    draw_wrapped_utf8_page_ex(graybuf, width, meta_x, title_y, meta_x + meta_w,
                              title_max_lines, title_line_step, title_txt, title_page, UI_BLACK);

    /* Progress bar row */
    char elapsed_str[16];
    char total_str[16];
    format_mm_ss(mv->elapsed_ms, elapsed_str, sizeof(elapsed_str));
    if (mv->duration_ms > 0) {
        format_mm_ss(mv->duration_ms, total_str, sizeof(total_str));
    } else {
        strlcpy(total_str, "--:--", sizeof(total_str));
    }
    int el_w = font_string_width(elapsed_str);
    int tot_w = font_string_width(total_str);
    const int prog_y = ny + 106;
    font_draw_string(graybuf, width, meta_x, prog_y + 2, elapsed_str, UI_BLACK);
    font_draw_string(graybuf, width, meta_x + meta_w - tot_w, prog_y + 2, total_str, UI_BLACK);

    const int bar_x = meta_x + el_w + 6;
    const int bar_w = meta_w - el_w - tot_w - 12;
    const int bar_h = 10;
    if (bar_w > 24) {
        fill_rrect(graybuf, width, height, bar_x, prog_y, bar_w, bar_h, 3, UI_WHITE);
        stroke_rrect(graybuf, width, height, bar_x, prog_y, bar_w, bar_h, 3, 1, UI_BLACK);
        if (mv->duration_ms > 0) {
            uint64_t num = (uint64_t)mv->elapsed_ms * (uint64_t)(bar_w - 4);
            int fill_w = (int)(num / (uint64_t)mv->duration_ms);
            if (fill_w > bar_w - 4) fill_w = bar_w - 4;
            if (fill_w > 0) {
                fill_rect(graybuf, width, height, bar_x + 2, prog_y + 2, fill_w, bar_h - 4, UI_BLACK);
            }
        } else if (mv->active && !mv->paused) {
            int seg_w = 28;
            int span = bar_w - 4 - seg_w;
            if (span > 0) {
                int pos = (int)((mv->anim_tick * 12u) % (uint32_t)span);
                fill_rect(graybuf, width, height, bar_x + 2 + pos, prog_y + 2, seg_w, bar_h - 4, UI_BLACK);
            }
        }
    }

    /* ── Bottom Interactive 4-Row Playlist Paper Card (y = 154..271) ── */
    const int lx = 10, ly = 154, lw = 380, lh = 118;
    draw_paper_card(graybuf, width, height, lx, ly, lw, lh, 8, false);

    if (state->dialogue_ticks_left > 0 && state->display_text[0] != '\0') {
        fill_rrect(graybuf, width, height, lx + 4, ly + 3, lw - 8, 20, 4, UI_BLACK);
        draw_utf8_clipped_box(graybuf, width, lx + 12, p_utf8_cy(ly + 3, 20), lw - 24,
                              state->display_text, UI_WHITE);
    } else {
        const char *list_hdr = lang == 1 ? "PLAYLIST" : lang == 2 ? "プレイリスト" : "播放列表";
        int hdr_w = font_utf8_width(list_hdr) + 14;
        if (hdr_w < 74) hdr_w = 74;
        fill_rrect(graybuf, width, height, lx + 8, ly + 4, hdr_w, 18, 4, UI_BLACK);
        draw_centered_utf8(graybuf, width, lx + 8, hdr_w, p_utf8_cy(ly + 4, 18), list_hdr, UI_WHITE);

        bool can_pick = (mv->count > 0 && (!mv->active || mv->cursor_index != mv->index));
        const char *sub_cap = can_pick
            ? (lang == 1 ? "KEY Play Selected" : lang == 2 ? "KEY 選択曲を再生" : "按左键播放选中曲目")
            : (lang == 1 ? "BOOT Next Track" : lang == 2 ? "BOOT 曲選択" : "右键滚动浏览选歌");
        char cur_pos_buf[24];
        int show_cur = (mv->count > 0 && mv->cursor_index >= 0) ? (mv->cursor_index + 1) : 0;
        snprintf(cur_pos_buf, sizeof(cur_pos_buf), "%d/%d", show_cur, mv->count > 0 ? mv->count : 0);
        int cpw = font_string_width(cur_pos_buf);
        int sub_x = lx + 8 + hdr_w + 8;
        int sub_max = (lx + lw - 14 - cpw) - sub_x;
        if (sub_max > 24) {
            draw_utf8_clipped_box(graybuf, width, sub_x, p_utf8_cy(ly + 4, 18),
                                  sub_max, sub_cap, UI_BLACK);
        }
        font_draw_string(graybuf, width, lx + lw - 12 - cpw,
                         p_ascii_cy(ly + 4, 18), cur_pos_buf, UI_BLACK);
    }
    fill_rect(graybuf, width, height, lx + 8, ly + 24, lw - 16, 1, UI_BLACK);

    const int max_vis = 4;
    const int rows_y = ly + 27;
    const int row_h = 22;
    const bool has_scroll = (mv->count > max_vis);
    const int row_w = has_scroll ? (lw - 24) : (lw - 16);
    const int row_x = lx + 8;

    if (mv->count <= 0 || mv->list_count <= 0 || !mv->list_titles) {
        const char *empty_txt = lang == 1 ? "No audio tracks"
                              : lang == 2 ? "音楽ファイルなし"
                                          : "未找到音频文件（请检查 TF 卡 /music 目录）";
        draw_centered_utf8(graybuf, width, lx, lw, ly + 60, empty_txt, UI_BLACK);
    } else {
        int max_rows = mv->list_count < max_vis ? mv->list_count : max_vis;
        for (int r = 0; r < max_rows; r++) {
            int track_idx = mv->list_start + r;
            int ry = rows_y + r * row_h;
            bool is_cursor = (track_idx == mv->cursor_index);
            bool is_playing = (mv->active && track_idx == mv->index);
            uint8_t fg = is_cursor ? UI_WHITE : UI_BLACK;

            if (is_cursor) {
                fill_rrect(graybuf, width, height, row_x, ry, row_w, row_h - 1, 4, UI_BLACK);
                draw_play_pause_glyph(graybuf, width, height, row_x + 5, ry + 5, false, UI_WHITE);
            } else {
                if (is_playing) {
                    fill_rect(graybuf, width, height, row_x + 1, ry + 3, 3, row_h - 7, UI_BLACK);
                }
                if (r + 1 < max_rows) {
                    draw_dotted_rule(graybuf, width, height, row_x + 6, ry + row_h - 1,
                                     row_w - 12, UI_BLACK);
                }
            }

            char num_buf[16];
            snprintf(num_buf, sizeof(num_buf), "%02d", (track_idx + 1) % 10000);
            font_draw_string(graybuf, width, row_x + 17, p_ascii_cy(ry, row_h - 1), num_buf, fg);

            int right_reserve = is_playing ? 24 : (is_cursor ? 36 : 8);
            const char *row_title = (mv->list_titles[r] && mv->list_titles[r][0])
                ? mv->list_titles[r] : "---";
            draw_utf8_clipped_box(graybuf, width, row_x + 35, p_utf8_cy(ry, row_h - 1),
                                  row_w - 40 - right_reserve, row_title, fg);

            if (is_playing) {
                draw_eq_bars(graybuf, width, height, row_x + row_w - 18, ry + 5,
                             !mv->paused, mv->anim_tick, fg);
            } else if (is_cursor) {
                const char *pick_lbl = lang == 1 ? "PLAY" : lang == 2 ? "再生" : "播放";
                int pw = font_utf8_width(pick_lbl);
                font_draw_utf8(graybuf, width, row_x + row_w - pw - 8,
                               p_utf8_cy(ry, row_h - 1), pick_lbl, UI_WHITE);
            }
        }

        if (has_scroll) {
            int sb_x = lx + lw - 12;
            int sb_y = rows_y + 2;
            int sb_h = row_h * max_vis - 5;
            stroke_rrect(graybuf, width, height, sb_x, sb_y, 5, sb_h, 2, 1, UI_BLACK);
            int thumb_h = (sb_h - 2) * max_vis / mv->count;
            if (thumb_h < 12) thumb_h = 12;
            int max_start = mv->count - max_vis;
            int thumb_y = sb_y + 1;
            if (max_start > 0) {
                thumb_y += (sb_h - 2 - thumb_h) * mv->list_start / max_start;
            }
            fill_rrect(graybuf, width, height, sb_x + 1, thumb_y, 3, thumb_h, 1, UI_BLACK);
        }
    }

    /* ── Contextual Bottom 2-Button Hint Bar (y = 276..299) ── */
    bool cursor_diff = (mv->count > 0 && mv->cursor_index >= 0 &&
                        (!mv->active || mv->cursor_index != mv->index));
    const char *footer = cursor_diff
        ? (lang == 1 ? "BOOT Scroll  KEY Play  Hold:Exit  B-Hold:Menu"
           : lang == 2 ? "BOOT 選択  KEY 再生  長押終了  右長メニュー"
                       : "右键选歌  左键播此曲  长按退出播放  右长菜单")
        : (lang == 1 ? "BOOT Scroll  KEY Pause  Hold:Exit  B-Hold:Menu"
           : lang == 2 ? "BOOT 選択  KEY 停止  長押終了  右長メニュー"
                       : "右键选歌  左键播/停  长按退出播放  右长菜单");
    fill_rect(graybuf, width, height, 0, 276, width, 24, UI_BLACK);
    draw_centered_utf8(graybuf, width, 0, width, p_utf8_cy(276, 24), footer, UI_WHITE);
}

static void format_bytes_compact(uint32_t bytes, char *out, size_t out_sz)
{
    if (bytes >= 1024u * 1024u) {
        snprintf(out, out_sz, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024u) {
        snprintf(out, out_sz, "%lu KB", (unsigned long)(bytes / 1024u));
    } else {
        snprintf(out, out_sz, "%lu B", (unsigned long)bytes);
    }
}

void panels_draw_file_transfer(uint8_t *graybuf, int width, int height,
                               const aura_state_t *state,
                               const panels_transfer_view_t *tv)
{
    if (!graybuf || !state || !tv) return;
    const int lang = clamp_i(state->ui_language, 0, 2);

    fill_rect(graybuf, width, height, 0, 0, width, height, UI_WHITE);
    status_bar_draw(graybuf, width, state);

    /* Rounded Top Header Strip (y = 22..46) */
    const char *title = lang == 1 ? "Wi-Fi File Transfer"
                      : lang == 2 ? "Wi-Fi ファイル転送"
                                  : "Wi-Fi 文件传输";
    fill_rrect(graybuf, width, height, 10, 22, width - 20, 24, 5, UI_BLACK);
    font_draw_utf8(graybuf, width, 18, p_utf8_cy(22, 24), title, UI_WHITE);

    const char *badge = tv->needs_wifi
        ? (lang == 1 ? "OFFLINE" : lang == 2 ? "未接続" : "未连网")
        : (tv->active_uploads > 0
           ? (lang == 1 ? "UPLOADING" : lang == 2 ? "転送中" : "上传中")
           : (lang == 1 ? "READY" : lang == 2 ? "待機中" : "已就绪"));
    int badge_w = font_utf8_width(badge) + 12;
    fill_rrect(graybuf, width, height, width - 14 - badge_w, 25, badge_w, 18, 4, UI_WHITE);
    draw_centered_utf8(graybuf, width, width - 14 - badge_w, badge_w,
                       p_utf8_cy(25, 18), badge, UI_BLACK);

    if (tv->needs_wifi) {
        const int cx = 20, cy = 60, cw = 360, ch = 198;
        draw_paper_card(graybuf, width, height, cx, cy, cw, ch, 8, false);
        ui_icon_draw(graybuf, width, height, &UI_ICON_HERO_WIFI_OFFLINE,
                     cx + (cw - 56) / 2, cy + 20, UI_BLACK);

        const char *msg1 = lang == 1 ? "Connect Wi-Fi first"
                         : lang == 2 ? "先に Wi-Fi に接続してください"
                                     : "请先连接 Wi-Fi 网络";
        draw_centered_utf8(graybuf, width, cx, cw, cy + 92, msg1, UI_BLACK);
        draw_dotted_rule(graybuf, width, height, cx + 36, cy + 122, cw - 72, UI_BLACK);

        const char *msg2 = lang == 1 ? "Go to Setup -> Wi-Fi to connect"
                         : lang == 2 ? "設定 -> Wi-Fi から接続してください"
                                     : "请前往 设置 -> Wi-Fi 中连接网络";
        draw_centered_utf8(graybuf, width, cx, cw, cy + 138, msg2, UI_BLACK);
    } else {
        const char *ip_url = (tv->url_ip && tv->url_ip[0]) ? tv->url_ip : "http://0.0.0.0";
        const char *mdns_url = (tv->url_mdns && tv->url_mdns[0]) ? tv->url_mdns : "http://aura-rlcd.local";

        /* ── Left QR Paper Card ── */
        const int qx = 10, qy = 52, qw = 136, qh = 216;
        draw_paper_card(graybuf, width, height, qx, qy, qw, qh, 8, false);

        qr_tiny_t qr;
        if (qr_tiny_encode(ip_url, &qr) && qr.size > 0) {
            int scale = (qr.size <= 25) ? 4 : 3;
            int qr_px = qr.size * scale;
            int qr_x = qx + (qw - qr_px) / 2;
            int qr_y = qy + 18 + ((114 - qr_px) > 0 ? (114 - qr_px) / 2 : 0);
            fill_rect(graybuf, width, height, qr_x - 6, qr_y - 6, qr_px + 12, qr_px + 12, UI_WHITE);
            for (int my = 0; my < qr.size; my++) {
                for (int mx = 0; mx < qr.size; mx++) {
                    if (qr_tiny_get(&qr, mx, my)) {
                        fill_rect(graybuf, width, height,
                                  qr_x + mx * scale, qr_y + my * scale,
                                  scale, scale, UI_BLACK);
                    }
                }
            }
        }
        draw_dotted_rule(graybuf, width, height, qx + 14, qy + 148, qw - 28, UI_BLACK);
        const char *qr_cap1 = lang == 1 ? "Scan QR" : lang == 2 ? "QRスキャン" : "手机扫码打开";
        const char *qr_cap2 = lang == 1 ? "Same LAN Wi-Fi" : lang == 2 ? "同一LAN内" : "同一局域网";
        fill_rrect(graybuf, width, height, qx + 12, qy + 158, qw - 24, 22, 5, UI_BLACK);
        draw_centered_utf8(graybuf, width, qx + 12, qw - 24, p_utf8_cy(qy + 158, 22), qr_cap1, UI_WHITE);
        draw_centered_utf8(graybuf, width, qx + 8, qw - 16, qy + 188, qr_cap2, UI_BLACK);

        /* ── Right Info & Telemetry Paper Card ── */
        const int rx = 154, ry = 52, rw = 236, rh = 216;
        draw_paper_card(graybuf, width, height, rx, ry, rw, rh, 8, false);

        const char *open_hint = lang == 1 ? "LAN Browser URL"
                              : lang == 2 ? "ブラウザURL"
                                          : "电脑 / 手机浏览器打开";
        font_draw_utf8(graybuf, width, rx + 12, ry + 11, open_hint, UI_BLACK);

        stroke_rrect(graybuf, width, height, rx + 12, ry + 32, rw - 24, 26, 5, 2, UI_BLACK);
        draw_centered_utf8(graybuf, width, rx + 14, rw - 28, p_utf8_cy(ry + 32, 26), ip_url, UI_BLACK);

        stroke_rrect(graybuf, width, height, rx + 12, ry + 64, rw - 24, 24, 5, 1, UI_BLACK);
        draw_centered_utf8(graybuf, width, rx + 14, rw - 28, p_utf8_cy(ry + 64, 24), mdns_url, UI_BLACK);

        draw_dotted_rule(graybuf, width, height, rx + 12, ry + 96, rw - 24, UI_BLACK);

        /* 2 Rounded Telemetry Tiles */
        const int tw = 100, th = 54, ty = ry + 104;
        bool uploading = (tv->active_uploads > 0);
        if (uploading) {
            fill_rrect(graybuf, width, height, rx + 12, ty, tw, th, 6, UI_BLACK);
        } else {
            fill_rrect(graybuf, width, height, rx + 12, ty, tw, th, 6, UI_WHITE);
            stroke_rrect(graybuf, width, height, rx + 12, ty, tw, th, 6, 1, UI_BLACK);
        }
        const char *up_lbl = lang == 1 ? "UPLOADS" : lang == 2 ? "転送タスク" : "上传任务";
        draw_centered_utf8(graybuf, width, rx + 12, tw, ty + 6, up_lbl,
                           uploading ? UI_WHITE : UI_BLACK);
        char act_num[16];
        snprintf(act_num, sizeof(act_num), "%u", (unsigned)tv->active_uploads);
        int anw = font_string_width_2x(act_num);
        font_draw_string_2x(graybuf, width, rx + 12 + (tw - anw) / 2, ty + 29, act_num,
                            uploading ? UI_WHITE : UI_BLACK);

        const int tx2 = rx + 12 + tw + 12;
        fill_rrect(graybuf, width, height, tx2, ty, tw, th, 6, UI_WHITE);
        stroke_rrect(graybuf, width, height, tx2, ty, tw, th, 6, 1, UI_BLACK);
        const char *wr_lbl = lang == 1 ? "WRITTEN" : lang == 2 ? "書込済" : "已写入";
        draw_centered_utf8(graybuf, width, tx2, tw, ty + 6, wr_lbl, UI_BLACK);
        char size_str[24];
        format_bytes_compact(tv->bytes_written, size_str, sizeof(size_str));
        draw_centered_utf8(graybuf, width, tx2 + 4, tw - 8, ty + 28, size_str, UI_BLACK);

        /* Bottom Status Strip inside Telemetry Card */
        const int by = ry + 168, bh = 34;
        if (tv->busy_warning || uploading) {
            const char *warn = tv->busy_warning
                ? (lang == 1 ? "Wait for upload to finish!"
                   : lang == 2 ? "転送中は終了できません"
                               : "正在传输文件，请稍候退出")
                : (lang == 1 ? "Receiving... Do not power off"
                   : lang == 2 ? "ファイル受信中..."
                               : "正在接收文件，请勿断电");
            fill_rrect(graybuf, width, height, rx + 12, by, rw - 24, bh, 5,
                       tv->busy_warning ? UI_BLACK : UI_WHITE);
            if (!tv->busy_warning) {
                stroke_rrect(graybuf, width, height, rx + 12, by, rw - 24, bh, 5, 1, UI_BLACK);
            }
            draw_centered_utf8(graybuf, width, rx + 14, rw - 28, p_utf8_cy(by, bh), warn,
                               tv->busy_warning ? UI_WHITE : UI_BLACK);
        } else {
            const char *tip = lang == 1 ? "Music & voice paused"
                            : lang == 2 ? "音楽・音声を一時停止中"
                                        : "传输期间已暂停音乐与唤醒";
            stroke_rrect(graybuf, width, height, rx + 12, by, rw - 24, bh, 5, 1, UI_BLACK);
            draw_centered_utf8(graybuf, width, rx + 14, rw - 28, p_utf8_cy(by, bh), tip, UI_BLACK);
        }
    }

    const char *footer = (tv->active_uploads > 0)
        ? (lang == 1 ? "Uploading... wait before exit"
           : lang == 2 ? "転送中... 完了後に終了"
                       : "上传中请勿退出 (KEY/BOOT)")
        : (lang == 1 ? "KEY / BOOT Exit Transfer"
           : lang == 2 ? "KEY / BOOT 転送を終了"
                       : "KEY / BOOT 退出传输");
    fill_rect(graybuf, width, height, 0, 276, width, 24, UI_BLACK);
    draw_centered_utf8(graybuf, width, 0, width, p_utf8_cy(276, 24), footer, UI_WHITE);
}
