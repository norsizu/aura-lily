/**
 * minigame_render.c — 1-bit visual renderer for 白日梦大冒险
 *
 * Screen  400×300  ST7305 RLCD — 0=black, 255=white in graybuf.
 *
 * Draws to a private PSRAM graybuf, thresholds to the shared
 * renderer framebuf, then calls rlcd_flush().
 *
 * Layout summary
 * ─────────────────────────────────────────────────────
 *  DIFFICULTY   centered boxes, inverted selected item
 *  STORY_EVENT  left panel (stats) | right panel (narrative+choices)
 *  ENCOUNTER    full-screen dark box, enemy name, knight art
 *  BATTLE       header bar + vs area + HP bars + log + status
 *  WIN_DAY      stats summary, prompt to continue
 *  WIN_GAME     celebration with star icons
 *  GAME_OVER    all-black background, white text
 */
#include "minigame_render.h"
#include "minigame_state.h"
#include "minigame_data.h"
#include "renderer.h"
#include "rlcd_driver.h"
#include "author_qr.h"
#include "font.h"
#include "ui_icons.h"
#include "aura_config.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const char *TAG = "mg_render";

/* ── Render buffer ───────────────────────────────────────────────── */
static uint8_t *s_buf = NULL;   /* 400×300 graybuf in PSRAM */

static void gb_fill(uint8_t *graybuf, int x, int y, int w, int h, uint8_t c);

#define DESSERT_ASSET_COUNT 8
typedef struct {
    uint8_t *data;
    int width;
    int height;
    bool loaded;
    bool tried;
} dessert_asset_t;

static dessert_asset_t s_dessert_assets[DESSERT_ASSET_COUNT] = {0};

static void load_dessert_asset(int index)
{
    static const char *const paths[DESSERT_ASSET_COUNT] = {
        "/spiffs/desserts/pudding.bin",
        "/spiffs/desserts/dorayaki.bin",
        "/spiffs/desserts/ice_cream.bin",
        "/spiffs/desserts/matcha_parfait.bin",
        "/spiffs/desserts/strawberry_cake.bin",
        "/spiffs/desserts/strawberry_tart.bin",
        "/spiffs/desserts/chocolate_sundae.bin",
        "/spiffs/desserts/celebration_mille.bin",
    };
    if (index < 0 || index >= DESSERT_ASSET_COUNT) return;
    dessert_asset_t *asset = &s_dessert_assets[index];
    if (asset->loaded || asset->tried) return;
    asset->tried = true;

    FILE *file = fopen(paths[index], "rb");
    if (!file) {
        ESP_LOGW(TAG, "Dessert asset not found: %s", paths[index]);
        return;
    }
    uint32_t width = 0, height = 0;
    if (fread(&width, sizeof(width), 1, file) != 1 ||
        fread(&height, sizeof(height), 1, file) != 1 ||
        width == 0 || height == 0 || width > RLCD_WIDTH || height > RLCD_HEIGHT) {
        fclose(file);
        ESP_LOGW(TAG, "Invalid dessert asset header: %s", paths[index]);
        return;
    }
    size_t size = (size_t)width * height;
    asset->data = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!asset->data || fread(asset->data, 1, size, file) != size) {
        fclose(file);
        if (asset->data) heap_caps_free(asset->data);
        asset->data = NULL;
        return;
    }
    fclose(file);
    asset->width = (int)width;
    asset->height = (int)height;
    asset->loaded = true;
    ESP_LOGI(TAG, "Dessert asset loaded: %s (%lux%lu)", paths[index],
             (unsigned long)width, (unsigned long)height);
}

static void draw_dessert_asset(uint8_t *graybuf, int index,
                               int x, int y, int box_w, int box_h)
{
    gb_fill(graybuf, x, y, box_w, box_h, 0xFE);
    load_dessert_asset(index);
    if (index < 0 || index >= DESSERT_ASSET_COUNT ||
        !s_dessert_assets[index].loaded) return;

    const dessert_asset_t *asset = &s_dessert_assets[index];
    int draw_w = box_w;
    int draw_h = (asset->height * draw_w) / asset->width;
    if (draw_h > box_h) {
        draw_h = box_h;
        draw_w = (asset->width * draw_h) / asset->height;
    }
    int ox = x + (box_w - draw_w) / 2;
    int oy = y + (box_h - draw_h) / 2;
    for (int dy = 0; dy < draw_h; dy++) {
        int sy = dy * asset->height / draw_h;
        for (int dx = 0; dx < draw_w; dx++) {
            int sx = dx * asset->width / draw_w;
            graybuf[(oy + dy) * RLCD_WIDTH + ox + dx] =
                asset->data[sy * asset->width + sx];
        }
    }
}

/* ── Low-level drawing helpers (all use s_buf internally) ─────────── */

static inline void _set(int x, int y, uint8_t c)
{
    if (x >= 0 && x < RLCD_WIDTH && y >= 0 && y < RLCD_HEIGHT)
        s_buf[y * RLCD_WIDTH + x] = c;
}

static void mg_fill(int x, int y, int w, int h, uint8_t c)
{
    int x1 = x + w, y1 = y + h;
    if (x  < 0)          x  = 0;
    if (y  < 0)          y  = 0;
    if (x1 > RLCD_WIDTH) x1 = RLCD_WIDTH;
    if (y1 > RLCD_HEIGHT)y1 = RLCD_HEIGHT;
    for (int row = y; row < y1; row++)
        memset(s_buf + row * RLCD_WIDTH + x, c, x1 - x);
}

static void mg_hline(int x, int y, int w, uint8_t c) { mg_fill(x, y, w, 1, c); }
static void mg_vline(int x, int y, int h, uint8_t c) { mg_fill(x, y, 1, h, c); }

static void mg_stroke(int x, int y, int w, int h, uint8_t c)
{
    mg_hline(x,       y,       w, c);
    mg_hline(x,       y+h-1,   w, c);
    mg_vline(x,       y,       h, c);
    mg_vline(x+w-1,   y,       h, c);
}

/* Helpers for overlay panels drawn onto the shared renderer graybuf.
 * Keep these separate from mg_fill/mg_stroke, which target the minigame's
 * private s_buf. */
static void gb_fill(uint8_t *gb, int x, int y, int w, int h, uint8_t c)
{
    int x1 = x + w, y1 = y + h;
    if (x  < 0)           x  = 0;
    if (y  < 0)           y  = 0;
    if (x1 > RLCD_WIDTH)  x1 = RLCD_WIDTH;
    if (y1 > RLCD_HEIGHT) y1 = RLCD_HEIGHT;
    if (x >= x1 || y >= y1) return;
    for (int row = y; row < y1; row++)
        memset(gb + row * RLCD_WIDTH + x, c, x1 - x);
}

static void gb_hline(uint8_t *gb, int x, int y, int w, uint8_t c)
{
    gb_fill(gb, x, y, w, 1, c);
}

static void gb_vline(uint8_t *gb, int x, int y, int h, uint8_t c)
{
    gb_fill(gb, x, y, 1, h, c);
}

static void gb_stroke(uint8_t *gb, int x, int y, int w, int h, uint8_t c)
{
    gb_hline(gb, x,       y,       w, c);
    gb_hline(gb, x,       y+h-1,   w, c);
    gb_vline(gb, x,       y,       h, c);
    gb_vline(gb, x+w-1,   y,       h, c);
}

static void gb_dashed_hline(uint8_t *gb, int x, int y, int w, uint8_t c)
{
    for (int i = 0; i < w; i += 4)
        gb_fill(gb, x + i, y, 2, 1, c);
}

static void gb_corner_marks(uint8_t *gb, int x, int y, int w, int h, uint8_t c)
{
    const int l = 9;
    gb_hline(gb, x,         y,         l, c);
    gb_vline(gb, x,         y,         l, c);
    gb_hline(gb, x + w - l, y,         l, c);
    gb_vline(gb, x + w - 1, y,         l, c);
    gb_hline(gb, x,         y + h - 1, l, c);
    gb_vline(gb, x,         y + h - l, l, c);
    gb_hline(gb, x + w - l, y + h - 1, l, c);
    gb_vline(gb, x + w - 1, y + h - l, l, c);
}

static void gb_utf8(uint8_t *graybuf, int x, int y, const char *text, uint8_t color)
{
    if (!graybuf || !text || !*text) return;
    if (y < 0 || y + 16 > RLCD_HEIGHT) return;
    font_draw_utf8(graybuf, RLCD_WIDTH, x, y, text, color);
}

static void gb_ascii(uint8_t *graybuf, int x, int y, const char *text, uint8_t color)
{
    if (!graybuf || !text || !*text) return;
    if (y < 0 || y + 7 > RLCD_HEIGHT) return;
    font_draw_string(graybuf, RLCD_WIDTH, x, y, text, color);
}

static inline int gb_utf8_cy(int box_y, int box_h)
{
    return box_y + (box_h - 14) / 2;
}

static inline int gb_ascii_cy(int box_y, int box_h)
{
    return box_y + (box_h - 7) / 2;
}

/* Progress bar: white bg + black border + left-fill */
static void mg_bar(int x, int y, int w, int h, int val, int maxv)
{
    mg_fill(x, y, w, h, 255);
    mg_stroke(x, y, w, h, 0);
    if (maxv > 0 && val > 0) {
        int fill = val * (w - 2) / maxv;
        if (fill > w - 2) fill = w - 2;
        if (fill > 0) mg_fill(x + 1, y + 1, fill, h - 2, 0);
    }
}

/* Text helpers wrapping font.h — all draw to s_buf */
static void mg_cn(int x, int y, const char *s, uint8_t c)
{
    font_draw_utf8(s_buf, RLCD_WIDTH, x, y, s, c);
}
static void mg_ascii(int x, int y, const char *s, uint8_t c)
{
    font_draw_string(s_buf, RLCD_WIDTH, x, y, s, c);
}
static void mg_ascii2x(int x, int y, const char *s, uint8_t c)
{
    font_draw_string_2x(s_buf, RLCD_WIDTH, x, y, s, c);
}
static void mg_cn_cx(int cx, int y, const char *s, uint8_t c)
{
    int w = font_utf8_width(s);
    mg_cn(cx - w / 2, y, s, c);
}
static void mg_ascii_cx(int cx, int y, const char *s, uint8_t c)
{
    int w = font_string_width(s);
    mg_ascii(cx - w / 2, y, s, c);
}
static void mg_ascii2x_cx(int cx, int y, const char *s, uint8_t c)
{
    int w = font_string_width_2x(s);
    mg_ascii2x(cx - w / 2, y, s, c);
}

static const char *move_name(int move_id)
{
    switch (move_id) {
    case MG_MOVE_DOUBLE_STRIKE: return "连击";
    case MG_MOVE_COUNTER:       return "反弹";
    case MG_MOVE_FIRST_BURST:   return "首击";
    case MG_MOVE_QI_SURGE:      return "气势";
    default:                    return "";
    }
}

static void draw_delta_line(int *y, const char *label, int delta)
{
    if (delta == 0) return;
    char buf[48];
    snprintf(buf, sizeof(buf), "%s %+d", label, delta);
    mg_ascii(92, *y, buf, 0);
    *y += 16;
}

/* ── Threshold s_buf → shared framebuf → rlcd_flush ─────────────── */
static void mg_flush(void)
{
    uint8_t *fb = renderer_get_framebuffer();
    memset(fb, 0xFF, RLCD_FB_SIZE);
    for (int y = 0; y < RLCD_HEIGHT; y++) {
        for (int x = 0; x < RLCD_WIDTH; x++) {
            if (s_buf[y * RLCD_WIDTH + x] < 128)
                rlcd_set_pixel(fb, x, y, true);
        }
    }
    rlcd_flush(fb);
}

/* ── Placeholder character art ───────────────────────────────────── */

/* Hollow circle outline (±1 px tolerance) */
static void circle_ring(int cx, int cy, int r)
{
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 >= (r - 1) * (r - 1) && d2 <= (r + 1) * (r + 1))
                _set(cx + dx, cy + dy, 0);
        }
    }
}

/* Filled circle */
static void circle_fill(int cx, int cy, int r, uint8_t c)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r)
                _set(cx + dx, cy + dy, c);
}

/* 豆豆: round cat-ear character, 36×52 px footprint */
static void draw_doudou(int cx, int cy)
{
    /* White face disc */
    circle_fill(cx, cy, 16, 255);
    /* Head outline */
    circle_ring(cx, cy, 16);
    /* Cat ears (two small wedges) */
    for (int i = 0; i < 6; i++) {
        mg_hline(cx - 14 + i, cy - 16 - i, 3, 0);  /* left ear  */
        mg_hline(cx + 11 - i, cy - 16 - i, 3, 0);  /* right ear */
    }
    /* Eyes (4×4 squares) */
    mg_fill(cx - 8, cy - 5, 5, 5, 0);
    mg_fill(cx + 3, cy - 5, 5, 5, 0);
    /* Nose dot */
    mg_fill(cx - 1, cy + 2, 3, 2, 0);
    /* Mouth (U-shape) */
    mg_fill(cx - 5, cy + 8,  2, 3, 0);
    mg_fill(cx + 3, cy + 8,  2, 3, 0);
    mg_hline(cx - 3, cy + 10, 7, 0);
    /* Body (rounded rectangle) */
    mg_fill(cx - 11, cy + 18, 22, 22, 0);
    mg_fill(cx - 9,  cy + 20, 18, 18, 255);  /* white interior */
    /* Tiny button on shirt */
    mg_fill(cx - 1, cy + 24, 3, 3, 0);
}

/* 霓虹骑士: angular armoured figure, ~28×56 px footprint */
static void draw_knight(int cx, int cy)
{
    /* Helmet box */
    mg_fill(cx - 12, cy - 28, 24, 20, 0);
    mg_fill(cx - 8,  cy - 24, 16, 10, 255);  /* visor opening */
    mg_fill(cx - 6,  cy - 20, 12,  4, 0);   /* visor slit */
    /* Shoulder guards */
    mg_fill(cx - 16, cy - 8,  6, 7, 0);
    mg_fill(cx + 10, cy - 8,  6, 7, 0);
    /* Torso armour */
    mg_fill(cx - 10, cy - 8,  20, 26, 0);
    mg_fill(cx - 7,  cy - 5,  14, 20, 255);  /* chest plate cutout */
    mg_fill(cx - 3,  cy - 2,   6,  6, 0);   /* centre emblem */
    /* Legs */
    mg_fill(cx - 10, cy + 18,  8, 16, 0);
    mg_fill(cx + 2,  cy + 18,  8, 16, 0);
    /* Lance (right) */
    mg_vline(cx + 16, cy - 34, 62, 0);
    mg_fill(cx + 13,  cy - 36,  8,  5, 0);   /* spear tip */
}

/* ── Screen: DIFFICULTY ──────────────────────────────────────────── */
static void draw_difficulty(const mg_run_state_t *r)
{
    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);
    mg_stroke(2, 2, 396, 296, 0);

    /* Title */
    mg_cn_cx(200, 26, "白日梦大冒险", 0);
    mg_ascii_cx(200, 50, "- Daydream Adventure -", 0);

    /* Decorative stars */
    font_draw_star(s_buf, RLCD_WIDTH,  18, 26, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 370, 26, 0);

    /* Divider */
    mg_hline(30, 72, 340, 0);

    /* Option boxes */
    static const char *names[3] = {"轻松  8日", "普通 20日", "困难 30日"};
    static const char *stats[3] = {
        "HP:200  ATK:30  DEF:10",
        "HP:180  ATK:32  DEF:9",
        "HP:160  ATK:34  DEF:8",
    };
    const int bx = 100, bw = 200, bh = 34;
    const int ys[3] = {84, 126, 168};

    for (int i = 0; i < 3; i++) {
        int by = ys[i];
        if (i == r->sel) {
            mg_fill(bx, by, bw, bh, 0);
            mg_stroke(bx, by, bw, bh, 0);
            mg_cn_cx(bx + bw / 2, by + 9, names[i], 255);
        } else {
            mg_fill(bx, by, bw, bh, 255);
            mg_stroke(bx, by, bw, bh, 0);
            mg_cn_cx(bx + bw / 2, by + 9, names[i], 0);
        }
    }

    /* Selected difficulty stat hint */
    mg_ascii_cx(200, 218, stats[r->sel], 0);

    /* Bottom hint */
    mg_ascii_cx(200, 244, "Right: switch   Left: confirm", 0);
    mg_ascii_cx(200, 256, "Left long: exit", 0);
}

/* ── Screen: STORY_EVENT ─────────────────────────────────────────── */
static void draw_story_event(const mg_run_state_t *r)
{
    const mg_event_t  *ev = &mg_events[r->event_index];
    const mg_player_t *p  = &r->player;

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);

    /* Vertical divider (double line for visual weight) */
    mg_vline(180, 0, RLCD_HEIGHT, 0);
    mg_vline(181, 0, RLCD_HEIGHT, 0);

    /* ── Left panel ────────────────────────────────────────────── */

    /* Day header */
    char buf[48];
    snprintf(buf, sizeof(buf), "Day %d / %d", r->day_current, r->days_total);
    mg_ascii(4, 4, buf, 0);
    mg_hline(0, 16, 180, 0);

    /* Character art centred in left panel, y=20..140 */
    draw_doudou(88, 80);

    /* Resource bars (y=152 downwards, 18 px per row) */
    int by = 152;

    font_draw_heart(s_buf, RLCD_WIDTH, 4, by, 0);
    snprintf(buf, sizeof(buf), "%d", p->hp);
    mg_ascii(18, by, buf, 0);
    mg_bar(52, by, 122, 9, p->hp, p->hp_max);
    by += 18;

    font_draw_bolt(s_buf, RLCD_WIDTH, 4, by, 0);
    snprintf(buf, sizeof(buf), "%d", p->mp);
    mg_ascii(18, by, buf, 0);
    mg_bar(52, by, 122, 9, p->mp, p->mp_max);
    by += 18;

    font_draw_sparkle(s_buf, RLCD_WIDTH, 4, by, 0);
    snprintf(buf, sizeof(buf), "%d", p->en);
    mg_ascii(18, by, buf, 0);
    mg_bar(52, by, 122, 9, p->en, p->en_max);
    by += 18;

    mg_ascii(4, by, "QI", 0);
    snprintf(buf, sizeof(buf), "%d", p->qi);
    mg_ascii(18, by, buf, 0);
    mg_bar(52, by, 122, 9, p->qi, 100);
    by += 18;

    font_draw_star(s_buf, RLCD_WIDTH, 4, by, 0);
    snprintf(buf, sizeof(buf), "x%d", p->shard);
    mg_ascii(18, by, buf, 0);
    by += 18;

    /* Unlocked moves */
    if (p->moves[MG_MOVE_DOUBLE_STRIKE]) {
        mg_ascii(4, by, "[连击]", 0);
        by += 10;
    }
    if (p->moves[MG_MOVE_COUNTER]) {
        mg_ascii(4, by, "[反弹]", 0);
        by += 10;
    }
    if (p->moves[MG_MOVE_FIRST_BURST]) {
        mg_ascii(4, by, "[首击]", 0);
        by += 10;
    }

    /* ── Right panel (x=184..399, w=216, cx=292) ───────────────── */
    const int rx = 184, rcx = 292;

    /* Title bar (inverted) */
    mg_fill(182, 0, 218, 22, 0);
    mg_cn_cx(rcx, 3, ev->title, 255);

    /* Narrative (4 lines, CN16 = 16 px each, +4 px gap) */
    for (int i = 0; i < 4; i++) {
        if (ev->lines[i]) {
            mg_cn(rx, 26 + i * 20, ev->lines[i], 0);
        }
    }

    /* Separator */
    mg_hline(182, 108, 218, 0);

    /* Action header */
    mg_ascii(rx, 112, "ACTION:", 0);

    /* Choice boxes (each 42 px tall, with 4 px gap between) */
    /* Choice A  y=122..163 */
    {
        int cy = 122, ch = 42;
        if (r->sel == 0) {
            mg_fill(182, cy, 218, ch, 0);
            mg_cn(rx, cy + 2, ev->choices[0].tag,  255);
            mg_cn(rx, cy + 22, ev->choices[0].text, 255);
        } else {
            mg_stroke(182, cy, 218, ch, 0);
            mg_cn(rx, cy + 2, ev->choices[0].tag,  0);
            mg_cn(rx, cy + 22, ev->choices[0].text, 0);
        }
    }

    /* Choice B  y=169..210 */
    {
        int cy = 169, ch = 42;
        if (r->sel == 1) {
            mg_fill(182, cy, 218, ch, 0);
            mg_cn(rx, cy + 2, ev->choices[1].tag,  255);
            mg_cn(rx, cy + 22, ev->choices[1].text, 255);
        } else {
            mg_stroke(182, cy, 218, ch, 0);
            mg_cn(rx, cy + 2, ev->choices[1].tag,  0);
            mg_cn(rx, cy + 22, ev->choices[1].text, 0);
        }
    }

    /* Bottom hint */
    mg_ascii_cx(rcx, 222, "Right: switch   Left: confirm", 0);
}

/* ── Screen: CHOICE_RESULT ──────────────────────────────────────── */
static void draw_choice_result(const mg_run_state_t *r)
{
    const mg_event_t *ev = &mg_events[r->event_index];
    int choice = r->last_choice;
    if (choice < 0 || choice > 1) choice = 0;
    const mg_choice_t *ch = &ev->choices[choice];
    char buf[64];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);
    mg_stroke(2, 2, 396, 296, 0);
    mg_stroke(6, 6, 388, 288, 0);

    mg_fill(0, 0, RLCD_WIDTH, 26, 0);
    mg_cn_cx(200, 5, "选择结果", 255);

    snprintf(buf, sizeof(buf), "Day %d / %d", r->day_current, r->days_total);
    mg_ascii(14, 36, buf, 0);
    mg_cn(14, 58, ev->title, 0);

    mg_hline(14, 82, 372, 0);
    mg_cn(28, 96, ch->tag, 0);
    mg_cn(28, 118, ch->text, 0);

    mg_hline(14, 148, 372, 0);
    mg_ascii(28, 162, "CHANGE:", 0);

    int y = 184;
    draw_delta_line(&y, "HP", r->last_hp_delta);
    if (r->last_hpmax_delta != 0) {
        snprintf(buf, sizeof(buf), "MaxHP %+d", r->last_hpmax_delta);
        mg_ascii(92, y, buf, 0);  y += 16;
    }
    draw_delta_line(&y, "MP", r->last_mp_delta);
    draw_delta_line(&y, "EN", r->last_en_delta);
    draw_delta_line(&y, "QI", r->last_qi_delta);
    draw_delta_line(&y, "Shard", r->last_shard_delta);
    if (r->last_unlocked_move >= 0) {
        snprintf(buf, sizeof(buf), "Move unlocked: %s", move_name(r->last_unlocked_move));
        mg_ascii(92, y, buf, 0);
        y += 16;
    }
    if (y == 184) {
        mg_cn(92, y, "没有明显变化", 0);
    }

    mg_hline(30, 252, 340, 0);
    mg_ascii_cx(200, 266, "Left: continue", 0);
}

/* ── Screen: ENCOUNTER ───────────────────────────────────────────── */
static void draw_encounter(const mg_run_state_t *r)
{
    const mg_event_t *ev = &mg_events[r->event_index];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);

    /* Heavy outer frame */
    for (int t = 0; t < 4; t++)
        mg_stroke(t, t, RLCD_WIDTH - t * 2, RLCD_HEIGHT - t * 2, 0);

    /* Horizontal drama lines */
    mg_fill(0, 52, RLCD_WIDTH, 4, 0);
    mg_fill(0, 244, RLCD_WIDTH, 4, 0);

    /* Alert box  300×88  centred */
    const int bx = 50, by = 106, bw = 300, bh = 88;
    mg_fill(bx, by, bw, bh, 0);
    mg_stroke(bx - 2, by - 2, bw + 4, bh + 4, 0);  /* double border */

    /* "遭遇战！" */
    mg_cn_cx(200, by + 4, "遭遇战！", 255);
    /* Enemy name */
    mg_cn_cx(200, by + 28, ev->title, 255);
    /* Sub-label */
    mg_ascii_cx(200, by + 52, "White Day Dream Battle!", 255);
    mg_ascii_cx(200, by + 66, "Prepare...", 255);

    /* Knight art, left and right flanking */
    draw_knight(100, 176);
    draw_knight(300, 176);

    /* Bottom caption */
    mg_ascii_cx(200, 264, "Dream combat imminent...", 0);
}

/* ── Screen: BATTLE ──────────────────────────────────────────────── */
static void draw_battle(const mg_run_state_t *r)
{
    const mg_battle_t *b = &r->battle;
    const mg_player_t *p = &r->player;
    char buf[64];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);

    /* Header bar (inverted) */
    mg_fill(0, 0, RLCD_WIDTH, 20, 0);
    snprintf(buf, sizeof(buf), "Round %d", b->round);
    mg_ascii(6, 7, buf, 255);
    mg_cn_cx(200, 2, "豆豆 vs 霓虹骑士", 255);

    mg_hline(0, 20, RLCD_WIDTH, 0);
    mg_hline(0, 21, RLCD_WIDTH, 0);

    /* VS area divider */
    mg_vline(199, 22, 96, 0);
    mg_vline(200, 22, 96, 0);

    /* Left: 豆豆 */
    mg_cn(6, 24, "豆豆", 0);
    draw_doudou(90, 72);

    /* Right: enemy */
    mg_cn(212, 24, b->enemy.name, 0);
    draw_knight(295, 72);

    mg_hline(0, 118, RLCD_WIDTH, 0);

    /* HP bars row */
    mg_ascii(4, 122, "HP", 0);
    snprintf(buf, sizeof(buf), "%d/%d", p->hp, p->hp_max);
    mg_ascii(20, 122, buf, 0);
    mg_bar(4, 134, 186, 9, p->hp, p->hp_max);

    mg_ascii(206, 122, "HP", 0);
    snprintf(buf, sizeof(buf), "%d/%d", b->enemy_hp, b->enemy.hp);
    mg_ascii(222, 122, buf, 0);
    mg_bar(206, 134, 186, 9, b->enemy_hp, b->enemy.hp);

    /* QI bar (player only) */
    mg_ascii(4, 147, "QI", 0);
    snprintf(buf, sizeof(buf), "%d", p->qi);
    mg_ascii(20, 147, buf, 0);
    mg_bar(4, 159, 186, 6, p->qi, 100);

    mg_hline(0, 169, RLCD_WIDTH, 0);
    mg_hline(0, 170, RLCD_WIDTH, 0);

    /* Battle log (3 lines, CN16) */
    for (int i = 0; i < MG_BATTLE_LOG_LINES; i++) {
        int idx = (b->log_head - MG_BATTLE_LOG_LINES + i + 100 * MG_BATTLE_LOG_LINES)
                  % MG_BATTLE_LOG_LINES;
        if (b->log[idx][0]) {
            font_draw_utf8(s_buf, RLCD_WIDTH, 6, 173 + i * 17, b->log[idx], 0);
        }
    }

    mg_hline(0, 226, RLCD_WIDTH, 0);

    /* Status / result */
    if (b->battle_over) {
        if (b->player_won) {
            mg_fill(0, 228, RLCD_WIDTH, 26, 0);
            mg_cn_cx(200, 233, "豆豆获胜！梦境碎片+5", 255);
        } else {
            mg_cn_cx(200, 233, "豆豆倒下了...", 0);
        }
        mg_ascii_cx(200, 264, "Left: confirm result", 0);
        return;
    } else {
        mg_ascii_cx(200, 234, "Auto battle in progress...", 0);
    }

    /* Ultimate banner (if fired this round — check most recent log) */
    bool ult = false;
    for (int i = 0; i < MG_BATTLE_LOG_LINES; i++) {
        if (b->log[i][0] && strstr(b->log[i], "大招")) {
            ult = true;
            break;
        }
    }
    if (ult && !b->battle_over) {
        mg_fill(80, 258, 240, 22, 0);
        mg_ascii_cx(200, 264, "** Daydream Strike!! **", 255);
    } else {
        snprintf(buf, sizeof(buf), "ATK:%d  DEF:%d  Shard:%d",
                 p->atk, p->def, p->shard);
        mg_ascii_cx(200, 264, buf, 0);
    }
}

/* ── Screen: LEVEL_UP ────────────────────────────────────────────── */
static const char *s_upg_name[MG_UPGRADE_COUNT] = {
    "强化拳法",   /* ATK_PLUS   */
    "体魄强化",   /* HPMAX_PLUS */
    "梦境续命",   /* HEAL_FULL  */
    "连击本能",   /* PERIODIC   */
    "铠甲强化",   /* DEF_PLUS   */
};
static const char *s_upg_desc[MG_UPGRADE_COUNT] = {
    " ATK +5",
    " MaxHP+30",
    " HP Full",
    " /3rd +hit",
    " DEF +3",
};

static void draw_level_up(const mg_run_state_t *r)
{
    const mg_player_t *p = &r->player;
    char buf[48];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);
    mg_stroke(2, 2, 396, 296, 0);
    mg_stroke(6, 6, 388, 288, 0);

    font_draw_star(s_buf, RLCD_WIDTH, 24, 22, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 362, 22, 0);
    mg_cn_cx(200, 18, "梦境升级", 0);
    snprintf(buf, sizeof(buf), "Lv.%d  -> Lv.%d  Choose your power!", p->level, p->level + 1);
    mg_ascii_cx(200, 42, buf, 0);
    mg_hline(16, 60, 368, 0);

    /* 3 option cards (stacked vertically) */
    for (int i = 0; i < 3; i++) {
        mg_upgrade_t upg  = r->upgrade_choices[i];
        int           ry   = 70 + i * 60;   /* top of card */
        bool          sel  = (r->sel == i);
        uint8_t       bg   = sel ? 0   : 255;
        uint8_t       fg   = sel ? 255 : 0;

        mg_fill(16, ry, 368, 52, bg);
        mg_stroke(16, ry, 368, 52, sel ? 255 : 0);

        /* selector arrow */
        if (sel) mg_ascii(24, ry + 18, ">", fg);

        /* upgrade name (CN16) + desc (ASCII8) on the same baseline */
        mg_cn   (44, ry + 18, s_upg_name[upg], fg);
        mg_ascii(44 + 64 + 4, ry + 22, s_upg_desc[upg], fg);  /* 4 CN chars = 64px */
    }

    mg_hline(16, 252, 368, 0);
    snprintf(buf, sizeof(buf), "HP %d/%d  ATK %d  DEF %d  Shard %d",
             p->hp, p->hp_max, p->atk, p->def, p->shard);
    mg_ascii_cx(200, 264, buf, 0);
    mg_ascii_cx(200, 280, "Right: move   Left: pick", 0);
}

/* ── Screen: WIN_DAY ─────────────────────────────────────────────── */
static void draw_win_day(const mg_run_state_t *r)
{
    const mg_player_t *p = &r->player;
    char buf[48];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);
    mg_stroke(2, 2, 396, 296, 0);
    mg_stroke(6, 6, 388, 288, 0);

    font_draw_star(s_buf, RLCD_WIDTH, 24, 28, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 360, 28, 0);

    snprintf(buf, sizeof(buf), "Day %d  Clear!", r->day_current - 1);
    mg_ascii2x_cx(200, 44, buf, 0);

    mg_cn_cx(200, 76, "通关！继续前进", 0);

    mg_hline(30, 108, 340, 0);

    /* Stats */
    snprintf(buf, sizeof(buf), "HP : %d / %d", p->hp, p->hp_max);
    mg_ascii_cx(200, 124, buf, 0);
    snprintf(buf, sizeof(buf), "QI : %d      ATK : %d", p->qi, p->atk);
    mg_ascii_cx(200, 138, buf, 0);
    snprintf(buf, sizeof(buf), "Shard : %d", p->shard);
    mg_ascii_cx(200, 152, buf, 0);

    /* Moves */
    if (p->moves[MG_MOVE_DOUBLE_STRIKE]) mg_ascii_cx(200, 172, "[DOUBLE STRIKE unlocked]", 0);

    mg_hline(30, 195, 340, 0);
    mg_ascii_cx(200, 248, "Left: continue to next day", 0);
}

/* ── Screen: WIN_GAME ────────────────────────────────────────────── */
static void draw_win_game(const mg_run_state_t *r)
{
    const mg_player_t *p = &r->player;
    char buf[48];

    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 255);
    for (int t = 0; t < 4; t++)
        mg_stroke(t, t, RLCD_WIDTH - t * 2, RLCD_HEIGHT - t * 2, 0);

    /* Stars scattered */
    font_draw_star(s_buf, RLCD_WIDTH, 24, 28, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 46, 18, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 340, 28, 0);
    font_draw_star(s_buf, RLCD_WIDTH, 362, 18, 0);
    font_draw_sparkle(s_buf, RLCD_WIDTH, 192, 14, 0);
    font_draw_sparkle(s_buf, RLCD_WIDTH, 210, 14, 0);

    mg_cn_cx(200, 36, "白日梦大冒险", 0);
    mg_ascii2x_cx(200, 66, "ALL CLEAR!", 0);

    mg_cn_cx(200, 96, "豆豆从梦中醒来", 0);
    mg_ascii_cx(200, 120, "The adventure ends safely.", 0);

    mg_hline(30, 140, 340, 0);

    snprintf(buf, sizeof(buf), "Final HP  : %d / %d", p->hp, p->hp_max);
    mg_ascii_cx(200, 156, buf, 0);
    snprintf(buf, sizeof(buf), "Dream Shards : %d", p->shard);
    mg_ascii_cx(200, 170, buf, 0);
    snprintf(buf, sizeof(buf), "Days cleared : %d", r->day_current - 1);
    mg_ascii_cx(200, 184, buf, 0);

    mg_ascii_cx(200, 252, "Left: return to Doudou", 0);
}

/* ── Screen: GAME_OVER ───────────────────────────────────────────── */
static void draw_game_over(const mg_run_state_t *r)
{
    char buf[48];

    /* All-black for drama */
    mg_fill(0, 0, RLCD_WIDTH, RLCD_HEIGHT, 0);

    /* White double frame */
    mg_stroke(4, 4, 392, 292, 255);
    mg_stroke(8, 8, 384, 284, 255);

    mg_cn_cx(200, 56, "豆豆倒下了", 255);
    mg_ascii2x_cx(200, 86, "GAME OVER", 255);
    mg_ascii_cx(200, 116, "The daydream ends here...", 255);

    mg_hline(40, 140, 320, 255);

    snprintf(buf, sizeof(buf), "Reached Day %d", r->day_current);
    mg_ascii_cx(200, 156, buf, 255);
    snprintf(buf, sizeof(buf), "Dream Shards : %d", r->player.shard);
    mg_ascii_cx(200, 170, buf, 255);

    mg_ascii_cx(200, 248, "Left: return to Doudou", 255);
}

/* ── Public API ──────────────────────────────────────────────────── */

esp_err_t mg_render_init(void)
{
    s_buf = heap_caps_calloc(1, RLCD_WIDTH * RLCD_HEIGHT, MALLOC_CAP_SPIRAM);
    if (!s_buf) {
        ESP_LOGE(TAG, "Failed to alloc minigame graybuf (120KB PSRAM)");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Minigame renderer ready (%d bytes PSRAM)", RLCD_WIDTH * RLCD_HEIGHT);
    return ESP_OK;
}

void mg_render_frame(void)
{
    if (!s_buf) return;
    const mg_run_state_t *r = mg_get_run();

    memset(s_buf, 255, RLCD_WIDTH * RLCD_HEIGHT);

    switch (r->screen) {
    case MG_SCREEN_DIFFICULTY:  draw_difficulty(r);  break;
    case MG_SCREEN_STORY_EVENT: draw_story_event(r); break;
    case MG_SCREEN_CHOICE_RESULT: draw_choice_result(r); break;
    case MG_SCREEN_ENCOUNTER:   draw_encounter(r);   break;
    case MG_SCREEN_BATTLE:      draw_battle(r);      break;
    case MG_SCREEN_LEVEL_UP:    draw_level_up(r);    break;
    case MG_SCREEN_WIN_DAY:     draw_win_day(r);     break;
    case MG_SCREEN_WIN_GAME:    draw_win_game(r);    break;
    case MG_SCREEN_GAME_OVER:   draw_game_over(r);   break;
    default:                                          break;
    }

    mg_flush();
}

static void mg_draw_utf8_clipped(uint8_t *graybuf, int x, int y,
                                 int max_width, const char *text,
                                 uint8_t color);

/* ── Main-menu overlay (drawn on the renderer's own graybuf) ─────── */
void mg_draw_main_menu(uint8_t *graybuf, int sel, bool volume_mode,
                       const char *header, const char *const *opts,
                       int opt_count)
{
    if (!graybuf) return;
    const int item_count = opt_count > 0 ? opt_count : (volume_mode ? 3 : 5);
    const int row_step = item_count > 9 ? 20 : (item_count > 8 ? 22 : 24);
    const int row_h = item_count > 9 ? 18 : (item_count > 8 ? 20 : 22);
    int bw = 94;
    if (header && header[0]) {
        int hw = font_utf8_width(header) + 12;
        if (hw > bw) bw = hw;
    }
    if (opts) {
        for (int i = 0; i < item_count; i++) {
            if (opts[i] && opts[i][0]) {
                int lw = font_utf8_width(opts[i]) + 26;
                if (lw > bw) bw = lw;
            }
        }
    }
    if (bw > 170) bw = 170;
    const int bx = 394 - bw;
    const int by = volume_mode ? 74 : (item_count > 9 ? 21 : (item_count > 8 ? 24 : 48));
    const int footer_height = volume_mode ? 0 : 16;
    const int bh = 24 + item_count * row_step + 6 + footer_height;

    /* White box background */
    for (int y = by; y < by + bh; y++) {
        if (y >= 0 && y < RLCD_HEIGHT)
            memset(graybuf + y * RLCD_WIDTH + bx, 255, bw);
    }

    /* 2-px black border */
    for (int y = by; y < by + bh; y++) {
        if (y < 0 || y >= RLCD_HEIGHT) continue;
        for (int x = bx; x < bx + bw; x++) {
            if (y < by + 2 || y >= by + bh - 2 ||
                x < bx + 2 || x >= bx + bw - 2)
                graybuf[y * RLCD_WIDTH + x] = 0;
        }
    }

    /* Inverted header. */
    for (int y = by + 2; y < by + 20; y++) {
        if (y >= 0 && y < RLCD_HEIGHT)
            memset(graybuf + y * RLCD_WIDTH + bx + 2, 0, bw - 4);
    }
    mg_draw_utf8_clipped(graybuf, bx + 4, gb_utf8_cy(by + 2, 18), bw - 8,
                         header ? header : (volume_mode ? "音量设置" : "菜单"), 255);
    if (sel < 0) sel = 0;
    if (sel >= item_count) sel = item_count - 1;

    const int text_dy = (row_h - 14) / 2;
    const int arrow_dy = (row_h - 7) / 2;
    for (int i = 0; i < item_count; i++) {
        int oy = by + 22 + i * row_step;
        const char *label = (opts && opts[i]) ? opts[i] : "";
        if (i == sel) {
            for (int y = oy; y < oy + row_h; y++) {
                if (y >= 0 && y < RLCD_HEIGHT)
                    memset(graybuf + y * RLCD_WIDTH + bx + 2, 0, bw - 4);
            }
            gb_ascii(graybuf, bx + 6, oy + arrow_dy, ">", 255);
            mg_draw_utf8_clipped(graybuf, bx + 18, oy + text_dy, bw - 22, label, 255);
        } else {
            mg_draw_utf8_clipped(graybuf, bx + 18, oy + text_dy, bw - 22, label, 0);
        }
    }

    if (!volume_mode) {
        const int footer_y = by + 22 + item_count * row_step;
        const esp_app_desc_t *app = esp_app_get_description();
        char version[34];
        snprintf(version, sizeof(version), "v%s",
                 app && app->version[0] ? app->version : "?");
        if (footer_y >= 0 && footer_y < RLCD_HEIGHT) {
            for (int x = bx + 8; x < bx + bw - 8; x += 4) {
                graybuf[footer_y * RLCD_WIDTH + x] = 0;
            }
        }
        gb_ascii(graybuf, bx + 18, footer_y + 4, version, 0);
    }
}

static int rrect_dx(int r, int dy)
{
    if (r <= 0 || dy <= 0) return 0;
    if (dy >= r) return r;
    int dx = 0;
    while ((dx + 1) * (dx + 1) + dy * dy <= r * r) {
        dx++;
    }
    return r - dx;
}

static void rrect_row_span(int x, int y, int w, int h, int r, int row, int *x0, int *x1)
{
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int inset = 0;
    if (row < r) {
        inset = rrect_dx(r, r - row);
    } else if (row >= h - r) {
        inset = rrect_dx(r, row - (h - 1 - r));
    }
    *x0 = x + inset;
    *x1 = x + w - inset;
}

static void gb_fill_rrect(uint8_t *gb, int x, int y, int w, int h, int r, uint8_t c)
{
    if (w <= 0 || h <= 0) return;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= RLCD_HEIGHT) continue;
        int x0, x1;
        rrect_row_span(x, y, w, h, r, row, &x0, &x1);
        if (x0 < 0) x0 = 0;
        if (x1 > RLCD_WIDTH) x1 = RLCD_WIDTH;
        if (x1 > x0) {
            memset(gb + py * RLCD_WIDTH + x0, c, (size_t)(x1 - x0));
        }
    }
}

static void gb_stroke_rrect(uint8_t *gb, int x, int y, int w, int h, int r,
                            int thickness, uint8_t c)
{
    if (w <= 0 || h <= 0 || thickness <= 0) return;
    int ir = r - thickness;
    if (ir < 0) ir = 0;
    for (int row = 0; row < h; row++) {
        int py = y + row;
        if (py < 0 || py >= RLCD_HEIGHT) continue;
        int ox0, ox1;
        rrect_row_span(x, y, w, h, r, row, &ox0, &ox1);
        if (row < thickness || row >= h - thickness) {
            gb_hline(gb, ox0, py, ox1 - ox0, c);
        } else {
            int ix0, ix1;
            rrect_row_span(x + thickness, y + thickness,
                           w - thickness * 2, h - thickness * 2,
                           ir, row - thickness, &ix0, &ix1);
            if (ix0 > ox0) gb_hline(gb, ox0, py, ix0 - ox0, c);
            if (ox1 > ix1) gb_hline(gb, ix1, py, ox1 - ix1, c);
        }
    }
}

static void gb_paper_card(uint8_t *gb, int x, int y, int w, int h, int r, bool active)
{
    gb_fill_rrect(gb, x, y, w, h, r, 0xFF);
    gb_stroke_rrect(gb, x, y, w, h, r, active ? 2 : 1, 0x00);
}

static void gb_fill_paper_bg(uint8_t *gb, int x, int y, int w, int h)
{
    gb_fill(gb, x, y, w, h, 0xFF);
}

static void gb_draw_studio_chrome(uint8_t *gb, const char *title,
                                  const char *right_badge, const char *footer)
{
    gb_fill(gb, 0, 0, RLCD_WIDTH, 24, 0x00);
    font_draw_string(gb, RLCD_WIDTH, 10, gb_ascii_cy(0, 24), "* AURA", 0xFF);
    const char *hdr = (title && title[0]) ? title : "Aura";
    int hw = font_utf8_width(hdr);
    int hx = (hw > 0 && hw < RLCD_WIDTH - 140) ? (RLCD_WIDTH - hw) / 2 : 164;
    font_draw_utf8(gb, RLCD_WIDTH, hx, gb_utf8_cy(0, 24), hdr, 0xFF);
    if (right_badge && right_badge[0]) {
        int bw = font_utf8_width(right_badge) + 12;
        int bx = RLCD_WIDTH - 8 - bw;
        if (bx < 244) {
            bx = 244;
            bw = RLCD_WIDTH - 8 - bx;
        }
        gb_fill_rrect(gb, bx, 3, bw, 18, 4, 0xFF);
        int tw = font_utf8_width(right_badge);
        int tx = (tw > 0 && tw <= bw - 6) ? (bx + (bw - tw) / 2) : (bx + 3);
        mg_draw_utf8_clipped(gb, tx, gb_utf8_cy(3, 18), bw - 6, right_badge, 0x00);
    }

    gb_fill(gb, 0, 276, RLCD_WIDTH, 24, 0x00);
    const char *ft = (footer && footer[0]) ? footer : "右键切换  左键进入  长按返回";
    int fw = font_utf8_width(ft);
    int fx = (fw > 0 && fw < RLCD_WIDTH - 16) ? (RLCD_WIDTH - fw) / 2 : 8;
    mg_draw_utf8_clipped(gb, fx, gb_utf8_cy(276, 24), RLCD_WIDTH - 16, ft, 0xFF);
}

void mg_draw_bottom_dock(uint8_t *graybuf, int sel,
                         const char *const *opts, int opt_count,
                         const char *footer)
{
    if (!graybuf) return;
    static const ui_icon_1bit_t *const s_dock_icons[5] = {
        &UI_ICON_DOCK_STORE,
        &UI_ICON_DOCK_WARDROBE,
        &UI_ICON_DOCK_MUSIC,
        &UI_ICON_DOCK_FILES,
        &UI_ICON_DOCK_SETTINGS,
    };

    const int count = (opt_count > 0 && opt_count <= 5) ? opt_count : 5;
    if (sel < 0) sel = 0;
    if (sel >= count) sel = count - 1;

    /* Clean full-width edge-to-edge architectural Dock (y=224..299). */
    gb_fill(graybuf, 0, 224, RLCD_WIDTH, 2, 0x00);
    gb_fill(graybuf, 0, 226, RLCD_WIDTH, 50, 0xFF);

    for (int i = 0; i < count; i++) {
        int x0 = (i * RLCD_WIDTH) / count;
        int x1 = ((i + 1) * RLCD_WIDTH) / count;
        int cw = x1 - x0;
        bool active = (i == sel);

        if (active) {
            gb_fill_rrect(graybuf, x0 + 3, 228, cw - 6, 46, 6, 0x00);
        }

        const ui_icon_1bit_t *icon = s_dock_icons[i < 5 ? i : 4];
        int ix = x0 + (cw - (int)icon->w) / 2;
        ui_icon_draw(graybuf, RLCD_WIDTH, RLCD_HEIGHT, icon, ix, 231,
                     active ? 0xFF : 0x00);

        const char *label = (opts && opts[i]) ? opts[i] : "";
        int lw = font_utf8_width(label);
        int draw_w = (lw > 0 && lw <= cw - 6) ? lw : (cw - 6);
        int lx = x0 + (cw - draw_w) / 2;
        mg_draw_utf8_clipped(graybuf, lx, 257, cw - 6, label,
                             active ? 0xFF : 0x00);
    }

    gb_fill(graybuf, 0, 276, RLCD_WIDTH, 24, 0x00);
    if (footer && footer[0]) {
        int fw = font_utf8_width(footer);
        int fx = (fw > 0 && fw <= RLCD_WIDTH - 16) ? ((RLCD_WIDTH - fw) / 2) : 8;
        mg_draw_utf8_clipped(graybuf, fx, gb_utf8_cy(276, 24),
                             RLCD_WIDTH - 16, footer, 0xFF);
    }
}

void mg_draw_settings_grid(uint8_t *graybuf, int sel,
                           const char *title, const char *version,
                           const char *const *titles,
                           const char *const *values,
                           int count, const char *footer)
{
    if (!graybuf) return;
    static const ui_icon_1bit_t *const s_settings_icons[6] = {
        &UI_ICON_SET_VOLUME,
        &UI_ICON_SET_SLEEP,
        &UI_ICON_SET_LANGUAGE,
        &UI_ICON_SET_WIFI,
        &UI_ICON_SET_UPDATE,
        &UI_ICON_SET_ABOUT,
    };

    const int n = (count > 0 && count <= 6) ? count : 6;
    if (sel < 0) sel = 0;
    if (sel >= n) sel = n - 1;

    char ver_buf[36];
    snprintf(ver_buf, sizeof(ver_buf), "v%s",
             (version && version[0]) ? version : "?");
    gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
    gb_draw_studio_chrome(graybuf, (title && title[0]) ? title : "设置", ver_buf, footer);

    const int cw = 120, ch = 110, gap_x = 10, gap_y = 10, gx = 10, gy = 34;
    for (int i = 0; i < n; i++) {
        int col = i % 3;
        int row = i / 3;
        int cx = gx + col * (cw + gap_x);
        int cy = gy + row * (ch + gap_y);
        bool active = (i == sel);

        gb_paper_card(graybuf, cx, cy, cw, ch, 8, active);

        const ui_icon_1bit_t *icon = s_settings_icons[i < 6 ? i : 5];
        int ix = cx + (cw - (int)icon->w) / 2;
        int iy = cy + 9;
        ui_icon_draw(graybuf, RLCD_WIDTH, RLCD_HEIGHT, icon, ix, iy, 0x00);

        const char *ct = (titles && titles[i]) ? titles[i] : "";
        int tw = font_utf8_width(ct);
        int draw_tw = (tw > 0 && tw <= cw - 12) ? tw : (cw - 12);
        mg_draw_utf8_clipped(graybuf, cx + (cw - draw_tw) / 2, cy + 49,
                             cw - 12, ct, 0x00);

        /* Rounded value pill badge */
        const char *cv = (values && values[i]) ? values[i] : "";
        int pill_x = cx + 10, pill_y = cy + 74, pill_w = cw - 20, pill_h = 26;
        if (active) {
            gb_fill_rrect(graybuf, pill_x, pill_y, pill_w, pill_h, 5, 0x00);
        } else {
            gb_stroke_rrect(graybuf, pill_x, pill_y, pill_w, pill_h, 5, 1, 0x00);
        }
        int val_w = font_utf8_width(cv);
        int draw_vw = (val_w > 0 && val_w <= pill_w - 8) ? val_w : (pill_w - 8);
        mg_draw_utf8_clipped(graybuf, pill_x + (pill_w - draw_vw) / 2,
                             gb_utf8_cy(pill_y, pill_h),
                             pill_w - 8, cv, active ? 0xFF : 0x00);
    }
}

void mg_draw_store_hub(uint8_t *graybuf, int sel, int coins,
                       const char *title, const char *currency,
                       const char *clothes_title, const char *clothes_sub,
                       const char *dessert_title, const char *dessert_sub,
                       const char *enter_label, const char *switch_label,
                       const char *footer)
{
    if (!graybuf) return;
    static const ui_icon_1bit_t *const s_store_icons[2] = {
        &UI_ICON_HERO_BOUTIQUE,
        &UI_ICON_HERO_PATISSERIE,
    };

    if (sel < 0) sel = 0;
    if (sel > 1) sel = 1;

    char coin_buf[32];
    snprintf(coin_buf, sizeof(coin_buf), "%d %s", coins,
             (currency && currency[0]) ? currency : "金币");
    gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
    gb_draw_studio_chrome(graybuf, (title && title[0]) ? title : "商店", coin_buf, footer);

    const char *titles[2] = {
        (clothes_title && clothes_title[0]) ? clothes_title : "服装店",
        (dessert_title && dessert_title[0]) ? dessert_title : "甜品店",
    };
    const char *subs[2] = {
        (clothes_sub && clothes_sub[0]) ? clothes_sub : "",
        (dessert_sub && dessert_sub[0]) ? dessert_sub : "",
    };
    const char *enter_txt = (enter_label && enter_label[0]) ? enter_label : "左键进入";
    const char *switch_txt = (switch_label && switch_label[0]) ? switch_label : "右键切换";

    const int cw = 180, ch = 222, gap = 16, gx = 12, gy = 38;
    for (int i = 0; i < 2; i++) {
        int cx = gx + i * (cw + gap);
        int cy = gy;
        bool active = (i == sel);

        gb_paper_card(graybuf, cx, cy, cw, ch, 8, active);

        const ui_icon_1bit_t *icon = s_store_icons[i];
        int ix = cx + (cw - (int)icon->w) / 2;
        int iy = cy + 12;
        ui_icon_draw(graybuf, RLCD_WIDTH, RLCD_HEIGHT, icon, ix, iy, 0x00);

        int tw = font_utf8_width(titles[i]);
        int draw_tw = (tw > 0 && tw <= cw - 16) ? tw : (cw - 16);
        mg_draw_utf8_clipped(graybuf, cx + (cw - draw_tw) / 2, cy + 98,
                             cw - 16, titles[i], 0x00);

        gb_dashed_hline(graybuf, cx + 22, cy + 122, cw - 44, 0x00);

        if (subs[i][0]) {
            int sw = font_utf8_width(subs[i]);
            int draw_sw = (sw > 0 && sw <= cw - 16) ? sw : (cw - 16);
            mg_draw_utf8_clipped(graybuf, cx + (cw - draw_sw) / 2, cy + 132,
                                 cw - 16, subs[i], 0x00);
        }

        const int pill_x = cx + 22, pill_y = cy + 174, pill_w = cw - 44, pill_h = 30;
        if (active) {
            gb_fill_rrect(graybuf, pill_x, pill_y, pill_w, pill_h, 6, 0x00);
            int ew = font_utf8_width(enter_txt);
            int draw_ew = (ew > 0 && ew <= pill_w - 8) ? ew : (pill_w - 8);
            mg_draw_utf8_clipped(graybuf, pill_x + (pill_w - draw_ew) / 2,
                                 gb_utf8_cy(pill_y, pill_h), pill_w - 8, enter_txt, 0xFF);
        } else {
            gb_stroke_rrect(graybuf, pill_x, pill_y, pill_w, pill_h, 6, 1, 0x00);
            int sw = font_utf8_width(switch_txt);
            int draw_sw = (sw > 0 && sw <= pill_w - 8) ? sw : (pill_w - 8);
            mg_draw_utf8_clipped(graybuf, pill_x + (pill_w - draw_sw) / 2,
                                 gb_utf8_cy(pill_y, pill_h), pill_w - 8, switch_txt, 0x00);
        }
    }
}

void mg_draw_sleep_panel(uint8_t *graybuf, int sel, const char *title,
                         const char *deep_title, const char *deep_val,
                         const char *deep_desc, const char *screen_title,
                         const char *screen_val, const char *screen_desc,
                         const char *cycle_label, const char *footer)
{
    if (!graybuf) return;
    if (sel < 0) sel = 0;
    if (sel > 1) sel = 1;

    gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
    gb_draw_studio_chrome(graybuf, (title && title[0]) ? title : "休眠与息屏",
                          "POWER", footer);

    static const ui_icon_1bit_t *const s_sleep_icons[2] = {
        &UI_ICON_HERO_MOON_SLEEP,
        &UI_ICON_HERO_SCREEN_TIMER,
    };
    const char *titles[2] = {
        (deep_title && deep_title[0]) ? deep_title : "深度休眠",
        (screen_title && screen_title[0]) ? screen_title : "屏幕休眠",
    };
    const char *vals[2] = {
        (deep_val && deep_val[0]) ? deep_val : "--",
        (screen_val && screen_val[0]) ? screen_val : "--",
    };
    const char *descs[2] = {
        (deep_desc && deep_desc[0]) ? deep_desc : "",
        (screen_desc && screen_desc[0]) ? screen_desc : "",
    };
    const char *act_txt = (cycle_label && cycle_label[0]) ? cycle_label : "左键切换";

    const int cw = 180, ch = 222, gap = 16, gx = 12, gy = 38;
    for (int i = 0; i < 2; i++) {
        int cx = gx + i * (cw + gap);
        int cy = gy;
        bool active = (i == sel);

        gb_paper_card(graybuf, cx, cy, cw, ch, 8, active);
        const ui_icon_1bit_t *icon = s_sleep_icons[i];
        ui_icon_draw(graybuf, RLCD_WIDTH, RLCD_HEIGHT, icon,
                     cx + (cw - (int)icon->w) / 2, cy + 10, 0x00);

        int tw = font_utf8_width(titles[i]);
        int draw_tw = (tw > 0 && tw <= cw - 16) ? tw : (cw - 16);
        mg_draw_utf8_clipped(graybuf, cx + (cw - draw_tw) / 2, cy + 94,
                             cw - 16, titles[i], 0x00);

        /* Value pill */
        const int vx = cx + 16, vy = cy + 120, vw = cw - 32, vh = 30;
        if (active) {
            gb_fill_rrect(graybuf, vx, vy, vw, vh, 6, 0x00);
        } else {
            gb_stroke_rrect(graybuf, vx, vy, vw, vh, 6, 1, 0x00);
        }
        int val_w = font_utf8_width(vals[i]);
        int draw_vw = (val_w > 0 && val_w <= vw - 8) ? val_w : (vw - 8);
        mg_draw_utf8_clipped(graybuf, vx + (vw - draw_vw) / 2,
                             gb_utf8_cy(vy, vh),
                             vw - 8, vals[i], active ? 0xFF : 0x00);

        if (descs[i][0]) {
            int dw = font_utf8_width(descs[i]);
            int draw_dw = (dw > 0 && dw <= cw - 18) ? dw : (cw - 18);
            mg_draw_utf8_clipped(graybuf, cx + (cw - draw_dw) / 2, cy + 157,
                                 cw - 18, descs[i], 0x00);
        }

        const int bx = cx + 26, by = cy + 183, bw = cw - 52, bh = 25;
        if (active) {
            gb_stroke_rrect(graybuf, bx, by, bw, bh, 5, 1, 0x00);
            int aw = font_utf8_width(act_txt);
            int draw_aw = (aw > 0 && aw <= bw - 8) ? aw : (bw - 8);
            mg_draw_utf8_clipped(graybuf, bx + (bw - draw_aw) / 2,
                                 gb_utf8_cy(by, bh),
                                 bw - 8, act_txt, 0x00);
        } else {
            gb_dashed_hline(graybuf, cx + 24, cy + 195, cw - 48, 0x00);
        }
    }
}

void mg_draw_volume_panel(uint8_t *graybuf, int sel, int volume_pct,
                          int wake_level, float wake_threshold,
                          const char *title, const char *minus_label,
                          const char *plus_label, const char *wake_title,
                          const char *const wake_labels[3],
                          const char *footer)
{
    if (!graybuf) return;
    if (sel < 0) sel = 0;
    if (sel > 2) sel = 2;
    if (volume_pct < 0) volume_pct = 0;
    if (volume_pct > 100) volume_pct = 100;
    if (wake_level < 0) wake_level = 0;
    if (wake_level > 2) wake_level = 2;

    char badge[24];
    snprintf(badge, sizeof(badge), "%d%% · %.1f", volume_pct, wake_threshold);
    gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
    gb_draw_studio_chrome(graybuf, (title && title[0]) ? title : "声音与唤醒", badge, footer);

    /* Card A: Output Volume */
    const int cx = 16, cy = 32, cw = 368, ch = 134;
    gb_paper_card(graybuf, cx, cy, cw, ch, 8, sel <= 1);

    ui_icon_draw(graybuf, RLCD_WIDTH, RLCD_HEIGHT, &UI_ICON_HERO_SPEAKER,
                 cx + 10, cy + 8, 0x00);

    char vol_big[16];
    snprintf(vol_big, sizeof(vol_big), "%d%%", volume_pct);
    int v1w = font_string_width(vol_big);
    if (v1w > 0 && v1w <= 48) {
        uint8_t tmp[48 * 8];
        memset(tmp, 0xFF, sizeof(tmp));
        font_draw_string(tmp, 48, 0, 0, vol_big, 0x00);
        const int sx0 = cx + 98;
        const int sy0 = cy + 12;
        for (int r = 0; r < 7; r++) {
            for (int c = 0; c < v1w; c++) {
                if (tmp[r * 48 + c] < 128) {
                    gb_fill(graybuf, sx0 + c * 3, sy0 + r * 3, 3, 3, 0x00);
                }
            }
        }
    }
    const char *sub = "OUTPUT GAIN";
    int sub_w = font_string_width(sub);
    font_draw_string(graybuf, RLCD_WIDTH, cx + cw - 14 - sub_w, cy + 18, sub, 0x00);

    /* 20-segment Equalizer Bar */
    const int seg_count = 20;
    const int seg_w = 10, seg_gap = 3, seg_h = 22;
    const int sx = cx + 98;
    const int sy = cy + 48;
    const int lit = (volume_pct + 2) / 5;
    for (int i = 0; i < seg_count; i++) {
        int bx = sx + i * (seg_w + seg_gap);
        if (i < lit) {
            gb_fill_rrect(graybuf, bx, sy, seg_w, seg_h, 2, 0x00);
        } else {
            gb_stroke_rrect(graybuf, bx, sy, seg_w, seg_h, 2, 1, 0x00);
        }
    }

    /* 2 Tactile Volume Buttons (- / +) */
    const char *lbls[2] = {
        (minus_label && minus_label[0]) ? minus_label : "音量 -",
        (plus_label && plus_label[0]) ? plus_label : "音量 +",
    };
    const int btn_w = 162, btn_h = 34, btn_gap = 16;
    const int btn_x0 = cx + (cw - (btn_w * 2 + btn_gap)) / 2;
    const int btn_y = cy + 88;
    for (int i = 0; i < 2; i++) {
        int bx = btn_x0 + i * (btn_w + btn_gap);
        bool active = (i == sel);
        uint8_t fg = active ? 0xFF : 0x00;
        if (active) {
            gb_fill_rrect(graybuf, bx, btn_y, btn_w, btn_h, 6, 0x00);
        } else {
            gb_fill_rrect(graybuf, bx, btn_y, btn_w, btn_h, 6, 0xFF);
            gb_stroke_rrect(graybuf, bx, btn_y, btn_w, btn_h, 6, 1, 0x00);
        }
        int lw = font_utf8_width(lbls[i]);
        int draw_lw = (lw > 0 && lw <= btn_w - 16) ? lw : (btn_w - 16);
        mg_draw_utf8_clipped(graybuf, bx + (btn_w - draw_lw) / 2,
                             gb_utf8_cy(btn_y, btn_h),
                             btn_w - 16, lbls[i], fg);
    }

    /* Card B: Wake Word Sensitivity */
    const int wx = 16, wy = 176, ww = 368, wh = 92;
    bool wake_focused = (sel == 2);
    gb_paper_card(graybuf, wx, wy, ww, wh, 8, wake_focused);

    const char *wtitle = (wake_title && wake_title[0]) ? wake_title : "唤醒灵敏度";
    mg_draw_utf8_clipped(graybuf, wx + 14, wy + 10, 220, wtitle, 0x00);

    char thr_txt[24];
    snprintf(thr_txt, sizeof(thr_txt), "THR %.1f", wake_threshold);
    int thr_w = font_string_width(thr_txt);
    font_draw_string(graybuf, RLCD_WIDTH, wx + ww - 14 - thr_w, wy + 15, thr_txt, 0x00);

    gb_dashed_hline(graybuf, wx + 12, wy + 33, ww - 24, 0x00);

    static const char *const k_default_wake[3] = { "高 0.2", "中 0.4", "一般 0.6" };
    const int pw = 106, ph = 36, pgap = 10;
    const int px0 = wx + (ww - (pw * 3 + pgap * 2)) / 2;
    const int py = wy + 43;
    for (int i = 0; i < 3; i++) {
        int px = px0 + i * (pw + pgap);
        bool selected = (i == wake_level);
        const char *plbl = (wake_labels && wake_labels[i] && wake_labels[i][0])
            ? wake_labels[i] : k_default_wake[i];
        if (selected) {
            gb_fill_rrect(graybuf, px, py, pw, ph, 6, 0x00);
            if (wake_focused) {
                gb_ascii(graybuf, px + 6, gb_ascii_cy(py, ph), ">", 0xFF);
                gb_ascii(graybuf, px + pw - 12, gb_ascii_cy(py, ph), "<", 0xFF);
            }
        } else {
            gb_fill_rrect(graybuf, px, py, pw, ph, 6, 0xFF);
            gb_stroke_rrect(graybuf, px, py, pw, ph, 6, 1, 0x00);
        }
        int plw = font_utf8_width(plbl);
        int max_lbl_w = pw - 22;
        int draw_pw = (plw > 0 && plw <= max_lbl_w) ? plw : max_lbl_w;
        mg_draw_utf8_clipped(graybuf, px + (pw - draw_pw) / 2,
                             gb_utf8_cy(py, ph),
                             max_lbl_w, plbl, selected ? 0xFF : 0x00);
    }
}

void mg_draw_sheet_menu(uint8_t *graybuf, int sel, const char *title,
                        const char *badge, const char *const *opts,
                        int count, const char *footer)
{
    if (!graybuf) return;
    int n = count > 0 ? count : 0;
    if (n == 0) {
        gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
        gb_draw_studio_chrome(graybuf, title, badge, footer);
        return;
    }
    if (sel < 0) sel = 0;
    if (sel >= n) sel = n - 1;

    char pos_badge[24];
    if (badge && badge[0]) {
        snprintf(pos_badge, sizeof(pos_badge), "%.20s", badge);
    } else {
        snprintf(pos_badge, sizeof(pos_badge), "%d/%d", sel + 1, n);
    }
    gb_fill_paper_bg(graybuf, 0, 24, RLCD_WIDTH, 252);
    gb_draw_studio_chrome(graybuf, title, pos_badge, footer);

    const int cx = 20, cy = 36, cw = 360, ch = 226;
    gb_paper_card(graybuf, cx, cy, cw, ch, 8, false);

    const int max_vis = 7;
    int win_start = 0;
    if (n > max_vis) {
        win_start = sel - max_vis / 2;
        if (win_start < 0) win_start = 0;
        if (win_start + max_vis > n) win_start = n - max_vis;
    }
    int vis_count = (n - win_start < max_vis) ? (n - win_start) : max_vis;
    bool has_scroll = (n > max_vis);
    const int rx = cx + 10;
    const int rw = has_scroll ? (cw - 28) : (cw - 20);
    const int ry0 = cy + 10;
    const int row_step = 29;
    const int row_h = 26;

    for (int r = 0; r < vis_count; r++) {
        int idx = win_start + r;
        int ry = ry0 + r * row_step;
        bool active = (idx == sel);
        uint8_t fg = active ? 0xFF : 0x00;
        const char *lbl = (opts && opts[idx]) ? opts[idx] : "";

        if (active) {
            gb_fill_rrect(graybuf, rx, ry, rw, row_h, 5, 0x00);
            gb_ascii(graybuf, rx + 8, gb_ascii_cy(ry, row_h), ">", 0xFF);
            gb_ascii(graybuf, rx + rw - 16, gb_ascii_cy(ry, row_h), "<", 0xFF);
        } else if (r + 1 < vis_count) {
            gb_dashed_hline(graybuf, rx + 8, ry + row_h + 1, rw - 16, 0x00);
        }
        mg_draw_utf8_clipped(graybuf, rx + 22, gb_utf8_cy(ry, row_h), rw - 44, lbl, fg);
    }

    if (has_scroll) {
        int sb_x = cx + cw - 13, sb_y = ry0 + 2, sb_h = ch - 24;
        gb_stroke_rrect(graybuf, sb_x, sb_y, 5, sb_h, 2, 1, 0x00);
        int th = (sb_h - 2) * max_vis / n;
        if (th < 14) th = 14;
        int ty = sb_y + 1 + (sb_h - 2 - th) * win_start / (n - max_vis);
        gb_fill_rrect(graybuf, sb_x + 1, ty, 3, th, 1, 0x00);
    }
}

/* ── 服装店：设备可落地版 ───────────────────────────────────────────
 *
 * Reference art wants a dense shop grid, but the real 400x300 1-bit panel
 * needs fewer decisions per screen. This keeps a focused "try-on + product
 * sheet" layout while borrowing the shop-like chrome: section title, carousel
 * arrows, receipt-style price rows, and a clear action strip.
 * ----------------------------------------------------------------- */
void mg_draw_shop_panel(uint8_t *graybuf, int sel, int coins, bool owned,
                        const char *name, int price, const char *tag,
                        const char *title, const char *currency,
                        const char *owned_label, const char *new_label,
                        const char *price_label, const char *style_label,
                        const char *status_label, const char *owned_status,
                        const char *not_owned_status, const char *balance_label,
                        const char *after_buy_label, const char *short_label,
                        const char *not_enough_label, const char *wear_label,
                        const char *buy_label, bool pending,
                        const char *pending_label, const char *footer)
{
    for (int y = 0; y < RLCD_HEIGHT; y++)
        memset(graybuf + y * RLCD_WIDTH, 0xFE, RLCD_WIDTH);

    if (sel < 0) sel = 0;
    if (sel > 5) sel = 5;
    if (!name) name = "?";
    if (!tag) tag = "-";

    /* Top status bar. */
    gb_fill(graybuf, 0, 0, RLCD_WIDTH, 24, 0x00);
    font_draw_string(graybuf, RLCD_WIDTH, 8, gb_ascii_cy(0, 24), "* Aura", 0xFF);
    font_draw_utf8(graybuf, RLCD_WIDTH, 164, gb_utf8_cy(0, 24), title ? title : "服装商店", 0xFF);
    char coin_buf[24];
    snprintf(coin_buf, sizeof(coin_buf), "%d %s", coins, currency ? currency : "金币");
    font_draw_utf8(graybuf, RLCD_WIDTH, 318, gb_utf8_cy(0, 24), coin_buf, 0xFF);
    gb_hline(graybuf, 0, 25, RLCD_WIDTH, 0x00);

    /* Left preview room. Character is drawn by caller after this panel. */
    const int px = 4, py = 30, pw = 198, ph = 244;
    gb_stroke(graybuf, px, py, pw, ph, 0x00);
    gb_stroke(graybuf, px + 3, py + 3, pw - 6, ph - 6, 0x00);
    gb_corner_marks(graybuf, px + 8, py + 8, pw - 16, ph - 16, 0x00);
    /* Small carousel hints, matching the single-button navigation model. */
    font_draw_string(graybuf, RLCD_WIDTH, 202, 145, ">", 0x00);

    /* Right product receipt card. */
    const int cx = 210, cy = 36, cw = 184, ch = 234;
    gb_stroke(graybuf, cx, cy, cw, ch, 0x00);
    gb_corner_marks(graybuf, cx + 4, cy + 4, cw - 8, ch - 8, 0x00);
    gb_fill(graybuf, cx + 1, cy + 1, cw - 2, 27, 0x00);
    char page_buf[24];
    snprintf(page_buf, sizeof(page_buf), "%d/6", sel + 1);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 10, gb_utf8_cy(cy + 1, 27),
                   owned ? (owned_label ? owned_label : "已拥有") : (new_label ? new_label : "新品推荐"),
                   0xFF);
    font_draw_string(graybuf, RLCD_WIDTH, cx + cw - 10 - font_string_width(page_buf),
                     gb_ascii_cy(cy + 1, 27), page_buf, 0xFF);

    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 16, cy + 46, name, 0x00);
    gb_dashed_hline(graybuf, cx + 14, cy + 70, cw - 28, 0x00);

    char price_buf[32];
    snprintf(price_buf, sizeof(price_buf), "%s      %d %s",
             price_label ? price_label : "价格", price, currency ? currency : "金币");
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 84, price_buf, 0x00);

    char tag_buf[32];
    snprintf(tag_buf, sizeof(tag_buf), "%s      %s",
             style_label ? style_label : "风格", tag);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 110, tag_buf, 0x00);

    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 134,
                   status_label ? status_label : "状态", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 82, cy + 134,
                   owned ? (owned_status ? owned_status : "已拥有") : (not_owned_status ? not_owned_status : "未购买"),
                   0x00);

    gb_dashed_hline(graybuf, cx + 14, cy + 156, cw - 28, 0x00);
    char balance_buf[40];
    if (owned) {
        snprintf(balance_buf, sizeof(balance_buf), "%s      %d %s",
                 balance_label ? balance_label : "余额", coins, currency ? currency : "金币");
    } else if (coins >= price) {
        snprintf(balance_buf, sizeof(balance_buf), "%s    %d %s",
                 after_buy_label ? after_buy_label : "购买后", coins - price, currency ? currency : "金币");
    } else {
        snprintf(balance_buf, sizeof(balance_buf), "%s      %d %s",
                 short_label ? short_label : "还差", price - coins, currency ? currency : "金币");
    }
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 168, balance_buf, 0x00);

    const int btn_x = cx + 12, btn_y = cy + 194, btn_w = cw - 24, btn_h = 28;
    const char *btn_txt = NULL;
    bool btn_filled = false;
    if (!owned && pending) {
        /* Waiting for the server receipt: no second purchase is possible. */
        btn_txt = pending_label ? pending_label : "结算中...";
    } else if (!owned && coins < price) {
        btn_txt = not_enough_label ? not_enough_label : "金币不足";
    } else {
        btn_filled = true;
        btn_txt = owned ? (wear_label ? wear_label : "左键穿上") : (buy_label ? buy_label : "左键购买");
    }
    if (btn_filled) {
        gb_fill(graybuf, btn_x, btn_y, btn_w, btn_h, 0x00);
    } else {
        gb_stroke(graybuf, btn_x, btn_y, btn_w, btn_h, 0x00);
    }
    int btw = font_utf8_width(btn_txt);
    int btx = (btw > 0 && btw <= btn_w - 8) ? (btn_x + (btn_w - btw) / 2) : (btn_x + 4);
    mg_draw_utf8_clipped(graybuf, btx, gb_utf8_cy(btn_y, btn_h),
                         btn_w - 8, btn_txt, btn_filled ? 0xFF : 0x00);

    gb_fill(graybuf, 0, 280, RLCD_WIDTH, 20, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, 8, gb_utf8_cy(280, 20),
                   footer ? footer : "右键翻页  左键确认  左键长按退出", 0xFF);
}

/* Keep dessert text inside the narrow detail card. */
static void mg_draw_utf8_clipped(uint8_t *graybuf, int x, int y,
                                 int max_width, const char *text,
                                 uint8_t color)
{
    if (!graybuf || !text || max_width <= 0) return;
    if (y < 0 || y + 16 > RLCD_HEIGHT) return;
    if (font_utf8_width(text) <= max_width) {
        font_draw_utf8(graybuf, RLCD_WIDTH, x, y, text, color);
        return;
    }
    char clipped[96];
    size_t out = 0;
    int used = 0;
    const int ellipsis_width = 27;
    int content_width = max_width > ellipsis_width ? max_width - ellipsis_width : 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p && out + 4 < sizeof(clipped) && used < content_width) {
        size_t char_len = (*p < 0x80) ? 1 : ((*p & 0xE0) == 0xC0 ? 2 :
                            ((*p & 0xF0) == 0xE0 ? 3 : 4));
        int char_width = (*p < 0x80) ? 9 : 17;
        if (used + char_width > content_width) break;
        memcpy(clipped + out, p, char_len);
        out += char_len;
        used += char_width;
        p += char_len;
    }
    memcpy(clipped + out, "...", 4);
    font_draw_utf8(graybuf, RLCD_WIDTH, x, y, clipped, color);
}

static void mg_draw_effect_lines(uint8_t *graybuf, int x, int y,
                                 int max_width, const char *effect,
                                 uint8_t color)
{
    if (!effect || !*effect) return;
    const char *line = effect;
    for (int row = 0; row < 2 && *line; row++) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char text[96];
        if (len >= sizeof(text)) len = sizeof(text) - 1;
        memcpy(text, line, len);
        text[len] = '\0';
        mg_draw_utf8_clipped(graybuf, x, y + row * 16, max_width, text, color);
        if (!end) break;
        line = end + 1;
    }
}

/* ── 甜品店：即时状态加成，不占用世界模型日程槽位 ─────────────── */
void mg_draw_dessert_panel(uint8_t *graybuf, int sel, int item_count, int coins,
                           const char *name, int price, const char *effect,
                           const char *title, const char *currency,
                           const char *price_label, const char *effect_label,
                           const char *balance_label, const char *buy_label,
                           const char *not_enough_label, const char *pending_label,
                           bool pending, const char *footer)
{
    for (int y = 0; y < RLCD_HEIGHT; y++)
        memset(graybuf + y * RLCD_WIDTH, 0xFE, RLCD_WIDTH);

    if (item_count < 1) item_count = 1;
    if (sel < 0) sel = 0;
    if (sel >= item_count) sel = item_count - 1;
    if (!name) name = "?";
    if (!effect) effect = "-";

    gb_fill(graybuf, 0, 0, RLCD_WIDTH, 24, 0x00);
    font_draw_string(graybuf, RLCD_WIDTH, 8, gb_ascii_cy(0, 24), "* Aura", 0xFF);
    font_draw_utf8(graybuf, RLCD_WIDTH, 160, gb_utf8_cy(0, 24), title ? title : "甜品店", 0xFF);
    char coin_buf[24];
    snprintf(coin_buf, sizeof(coin_buf), "%d %s", coins, currency ? currency : "金币");
    font_draw_utf8(graybuf, RLCD_WIDTH, 318, gb_utf8_cy(0, 24), coin_buf, 0xFF);
    gb_hline(graybuf, 0, 25, RLCD_WIDTH, 0x00);

    const int px = 4, py = 30, pw = 198, ph = 244;
    gb_stroke(graybuf, px, py, pw, ph, 0x00);
    gb_stroke(graybuf, px + 3, py + 3, pw - 6, ph - 6, 0x00);
    gb_corner_marks(graybuf, px + 8, py + 8, pw - 16, ph - 16, 0x00);
    draw_dessert_asset(graybuf, sel, px + 34, py + 16, pw - 68, 136);
    font_draw_utf8(graybuf, RLCD_WIDTH, 62, 192, "SWEET", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, 50, 212, "+ mood", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, 44, 232, "- stress", 0x00);
    font_draw_string(graybuf, RLCD_WIDTH, 202, 145, ">", 0x00);

    const int cx = 210, cy = 36, cw = 184, ch = 234;
    gb_stroke(graybuf, cx, cy, cw, ch, 0x00);
    gb_corner_marks(graybuf, cx + 4, cy + 4, cw - 8, ch - 8, 0x00);
    gb_fill(graybuf, cx + 1, cy + 1, cw - 2, 27, 0x00);
    char page_buf[24];
    snprintf(page_buf, sizeof(page_buf), "%d/%d", sel + 1, item_count);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 10, gb_utf8_cy(cy + 1, 27), "MENU", 0xFF);
    font_draw_string(graybuf, RLCD_WIDTH, cx + cw - 10 - font_string_width(page_buf),
                     gb_ascii_cy(cy + 1, 27), page_buf, 0xFF);

    mg_draw_utf8_clipped(graybuf, cx + 14, cy + 46, cw - 28, name, 0x00);
    gb_dashed_hline(graybuf, cx + 14, cy + 70, cw - 28, 0x00);
    char price_buf[32];
    snprintf(price_buf, sizeof(price_buf), "%s  %d %s",
             price_label ? price_label : "价格", price, currency ? currency : "金币");
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 84, price_buf, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 112,
                   effect_label ? effect_label : "效果", 0x00);
    mg_draw_effect_lines(graybuf, cx + 14, cy + 128, cw - 28, effect, 0x00);
    gb_dashed_hline(graybuf, cx + 14, cy + 162, cw - 28, 0x00);
    char balance_buf[40];
    snprintf(balance_buf, sizeof(balance_buf), "%s  %d %s",
             balance_label ? balance_label : "余额", coins, currency ? currency : "金币");
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 168, balance_buf, 0x00);

    bool enough = coins >= price && !pending;
    const int btn_x = cx + 12, btn_y = cy + 194, btn_w = cw - 24, btn_h = 28;
    const char *btn_txt = pending ? (pending_label ? pending_label : "处理中...")
                        : (!enough ? (not_enough_label ? not_enough_label : "金币不足")
                                   : (buy_label ? buy_label : "购买"));
    if (enough) {
        gb_fill(graybuf, btn_x, btn_y, btn_w, btn_h, 0x00);
    } else {
        gb_stroke(graybuf, btn_x, btn_y, btn_w, btn_h, 0x00);
    }
    int btw = font_utf8_width(btn_txt);
    int btx = (btw > 0 && btw <= btn_w - 8) ? (btn_x + (btn_w - btw) / 2) : (btn_x + 4);
    mg_draw_utf8_clipped(graybuf, btx, gb_utf8_cy(btn_y, btn_h),
                         btn_w - 8, btn_txt, enough ? 0xFF : 0x00);

    gb_fill(graybuf, 0, 280, RLCD_WIDTH, 20, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, 8, gb_utf8_cy(280, 20),
                   footer ? footer : "右键翻页  左键购买  长按返回", 0xFF);
}

/* ── 衣柜：与商店统一的大预览详情页，只浏览已拥有服装 ───────────── */
void mg_draw_wardrobe_panel(uint8_t *graybuf, int outfit_idx,
                            int page, int page_count, const char *name,
                            const char *title, const char *owned_label,
                            const char *id_label, const char *status_label,
                            const char *wearable_label, const char *source_label,
                            const char *wardrobe_label, const char *wear_label,
                            const char *footer)
{
    for (int y = 0; y < RLCD_HEIGHT; y++)
        memset(graybuf + y * RLCD_WIDTH, 0xFE, RLCD_WIDTH);

    if (!name) name = "?";
    if (page_count < 1) page_count = 1;
    if (page < 0) page = 0;
    if (page >= page_count) page = page_count - 1;

    gb_fill(graybuf, 0, 0, RLCD_WIDTH, 24, 0x00);
    font_draw_string(graybuf, RLCD_WIDTH, 8, gb_ascii_cy(0, 24), "* Aura", 0xFF);
    font_draw_utf8(graybuf, RLCD_WIDTH, 164, gb_utf8_cy(0, 24), title ? title : "我的衣柜", 0xFF);
    char page_buf[24];
    snprintf(page_buf, sizeof(page_buf), "%d/%d", page + 1, page_count);
    font_draw_string(graybuf, RLCD_WIDTH, 338, gb_ascii_cy(0, 24), page_buf, 0xFF);
    gb_hline(graybuf, 0, 25, RLCD_WIDTH, 0x00);

    const int px = 4, py = 30, pw = 198, ph = 244;
    gb_stroke(graybuf, px, py, pw, ph, 0x00);
    gb_stroke(graybuf, px + 3, py + 3, pw - 6, ph - 6, 0x00);
    gb_corner_marks(graybuf, px + 8, py + 8, pw - 16, ph - 16, 0x00);
    font_draw_string(graybuf, RLCD_WIDTH, 202, 145, ">", 0x00);

    const int cx = 210, cy = 36, cw = 184, ch = 234;
    gb_stroke(graybuf, cx, cy, cw, ch, 0x00);
    gb_corner_marks(graybuf, cx + 4, cy + 4, cw - 8, ch - 8, 0x00);
    gb_fill(graybuf, cx + 1, cy + 1, cw - 2, 27, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 10, gb_utf8_cy(cy + 1, 27),
                   owned_label ? owned_label : "已拥有", 0xFF);
    font_draw_string(graybuf, RLCD_WIDTH, cx + cw - 10 - font_string_width(page_buf),
                     gb_ascii_cy(cy + 1, 27), page_buf, 0xFF);

    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 16, cy + 48, name, 0x00);
    gb_dashed_hline(graybuf, cx + 14, cy + 74, cw - 28, 0x00);
    char idx_buf[32];
    snprintf(idx_buf, sizeof(idx_buf), "%s      %02d",
             id_label ? id_label : "编号", outfit_idx);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 92, idx_buf, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 122,
                   status_label ? status_label : "状态", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 82, cy + 122,
                   wearable_label ? wearable_label : "可穿戴", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 14, cy + 152,
                   source_label ? source_label : "来源", 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, cx + 82, cy + 152,
                   wardrobe_label ? wardrobe_label : "衣柜", 0x00);
    gb_dashed_hline(graybuf, cx + 14, cy + 176, cw - 28, 0x00);
    const int w_btn_x = cx + 12, w_btn_y = cy + 194, w_btn_w = cw - 24, w_btn_h = 28;
    const char *w_btn_txt = wear_label ? wear_label : "左键穿上";
    gb_fill(graybuf, w_btn_x, w_btn_y, w_btn_w, w_btn_h, 0x00);
    int wtw = font_utf8_width(w_btn_txt);
    int wtx = (wtw > 0 && wtw <= w_btn_w - 8) ? (w_btn_x + (w_btn_w - wtw) / 2) : (w_btn_x + 4);
    mg_draw_utf8_clipped(graybuf, wtx, gb_utf8_cy(w_btn_y, w_btn_h), w_btn_w - 8, w_btn_txt, 0xFF);

    gb_fill(graybuf, 0, 280, RLCD_WIDTH, 20, 0x00);
    font_draw_utf8(graybuf, RLCD_WIDTH, 8, gb_utf8_cy(280, 20),
                   footer ? footer : "右键换衣  左键穿上  左键长按返回", 0xFF);
}

static int mg_draw_utf8_wrapped(uint8_t *graybuf, int x, int y,
                                int max_width, int line_step, int max_lines,
                                const char *text, uint8_t color)
{
    if (!graybuf || !text || !*text || max_width <= 0 || max_lines <= 0) return 0;
    const char *p = text;
    int lines = 0;
    while (*p && lines < max_lines) {
        while (*p == ' ') p++;
        if (!*p) break;

        const char *scan = p;
        const char *best_end = p;
        const char *last_break = NULL;
        int used = 0;

        while (*scan) {
            const unsigned char ch = (unsigned char)*scan;
            size_t char_len = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 :
                                ((ch & 0xF0) == 0xE0 ? 3 : 4));
            int cw = (ch < 0x80) ? 9 : 17;
            int next_used = used == 0 ? (cw - 1) : (used + 1 + (cw - 1));
            if (next_used > max_width) break;
            used = next_used;
            scan += char_len;
            best_end = scan;
            if (ch == ' ' || ch == '|') {
                last_break = scan;
            }
        }

        if (best_end == p) {
            const unsigned char ch = (unsigned char)*p;
            size_t char_len = (ch < 0x80) ? 1 : ((ch & 0xE0) == 0xC0 ? 2 :
                                ((ch & 0xF0) == 0xE0 ? 3 : 4));
            best_end = p + char_len;
        } else if (*best_end != '\0' && last_break && last_break > p) {
            best_end = last_break;
        }

        char line[96];
        size_t len = (size_t)(best_end - p);
        while (len > 0 && p[len - 1] == ' ') len--;
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        gb_utf8(graybuf, x, y + lines * line_step, line, color);
        lines++;
        p = best_end;
    }
    return lines;
}

void mg_draw_about_page(uint8_t *graybuf, const char *version, const char *footer)
{
    if (!graybuf) return;

    /* Pure 0xFF white background avoids ordered-dither speckle on 1-bit QR. */
    gb_fill(graybuf, 0, 0, RLCD_WIDTH, RLCD_HEIGHT, 0xFF);

    const int lx = 6, ly = 10, lw = 191, lh = 262;
    gb_stroke(graybuf, lx, ly, lw, lh, 0x00);
    gb_corner_marks(graybuf, lx + 4, ly + 4, lw - 8, lh - 8, 0x00);

    const int qr_scale = 5;
    const int qr_modules = AUTHOR_QR_SIZE + 2 * AUTHOR_QR_QUIET_ZONE; /* 37 -> 185px */
    const int qr_px = qr_modules * qr_scale;
    const int qr_x = lx + (lw - qr_px) / 2;
    const int qr_y = ly + (lh - qr_px) / 2;
    for (int my = 0; my < qr_modules; my++) {
        for (int mx = 0; mx < qr_modules; mx++) {
            uint8_t c = author_qr_get(mx - 4, my - 4) ? 0x00 : 0xFF;
            gb_fill(graybuf, qr_x + mx * qr_scale, qr_y + my * qr_scale,
                    qr_scale, qr_scale, c);
        }
    }

    const int rx = 201, ry = 10, rw = 193, rh = 262;
    const int tx = rx + 8;
    const int max_w = rw - 16;
    gb_stroke(graybuf, rx, ry, rw, rh, 0x00);
    gb_corner_marks(graybuf, rx + 4, ry + 4, rw - 8, rh - 8, 0x00);
    gb_fill(graybuf, rx + 1, ry + 1, rw - 2, 27, 0x00);
    gb_utf8(graybuf, rx + 10, gb_utf8_cy(ry + 1, 27), "关于作者", 0xFF);

    char ver_buf[48];
    snprintf(ver_buf, sizeof(ver_buf), "Aura RLCD v%s", version ? version : "");
    gb_ascii(graybuf, tx, ry + 42, ver_buf, 0x00);
    gb_dashed_hline(graybuf, tx, ry + 60, max_w, 0x00);

    mg_draw_utf8_wrapped(graybuf, tx, ry + 76, max_w, 19, 2,
                         "小红书号：南闲 | 造物日记", 0x00);
    mg_draw_utf8_wrapped(graybuf, tx, ry + 132, max_w, 19, 2,
                         "用 AI 把想法做成能玩的作品", 0x00);
    gb_dashed_hline(graybuf, tx, ry + 184, max_w, 0x00);

    mg_draw_utf8_wrapped(graybuf, tx, ry + 202, max_w, 19, 2,
                         "扫码交流 · 意见反馈", 0x00);

    const char *foot_text = (footer && footer[0]) ? footer : "KEY/BOOT 返回";
    gb_fill(graybuf, 0, 278, RLCD_WIDTH, 22, 0x00);
    int fw = font_utf8_width(foot_text);
    int fx = (fw > 0 && fw < RLCD_WIDTH - 16) ? (RLCD_WIDTH - fw) / 2 : 8;
    mg_draw_utf8_clipped(graybuf, fx, gb_utf8_cy(278, 22), RLCD_WIDTH - 16, foot_text, 0xFF);
}

void mg_draw_onboarding_card(uint8_t *graybuf, const char *title,
                             const char *line1, const char *line2,
                             const char *line3, const char *footer)
{
    if (!graybuf) return;

    const int cx = 20;
    const int cy = 28;
    const int cw = 360;
    const int ch = 156;
    const int pad_x = 14;
    const int max_w = cw - pad_x * 2;

    /* Clean flat 1-bit card body between status bar and dialogue. */
    gb_fill(graybuf, cx, cy, cw, ch, 0xFF);

    gb_stroke(graybuf, cx, cy, cw, ch, 0x00);
    gb_stroke(graybuf, cx + 1, cy + 1, cw - 2, ch - 2, 0x00);
    gb_corner_marks(graybuf, cx + 5, cy + 5, cw - 10, ch - 10, 0x00);

    gb_fill(graybuf, cx + 2, cy + 2, cw - 4, 28, 0x00);
    mg_draw_utf8_clipped(graybuf, cx + pad_x, gb_utf8_cy(cy + 2, 28), max_w,
                         (title && title[0]) ? title : "Aura 引导", 0xFF);

    const char *lines[3] = {line1, line2, line3};
    for (int i = 0; i < 3; i++) {
        if (lines[i] && lines[i][0]) {
            mg_draw_utf8_clipped(graybuf, cx + pad_x, cy + 40 + i * 26,
                                 max_w, lines[i], 0x00);
        }
    }

    gb_dashed_hline(graybuf, cx + pad_x, cy + 120, max_w, 0x00);
    if (footer && footer[0]) {
        mg_draw_utf8_clipped(graybuf, cx + pad_x, cy + 129, max_w, footer, 0x00);
    }
}
