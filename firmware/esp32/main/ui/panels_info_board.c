/* Card-based information board used by the production idle surface. */
#include "panels_info_board.h"
#include "font.h"
#include "aura_config.h"
#include "esp_timer.h"
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define BOARD_WHITE 255
#define BOARD_BLACK 0

static int ib_clamp(int value, int lo, int hi) { return value < lo ? lo : (value > hi ? hi : value); }

static void ib_fill(uint8_t *buf, int bw, int bh, int x, int y, int w, int h, uint8_t color)
{
    if (!buf || w <= 0 || h <= 0) return;
    int x0 = ib_clamp(x, 0, bw), y0 = ib_clamp(y, 0, bh);
    int x1 = ib_clamp(x + w, 0, bw), y1 = ib_clamp(y + h, 0, bh);
    for (int py = y0; py < y1; ++py)
        for (int px = x0; px < x1; ++px) buf[py * bw + px] = color;
}

static void ib_stroke(uint8_t *buf, int bw, int bh, int x, int y, int w, int h, uint8_t color)
{
    if (w < 2 || h < 2) return;
    ib_fill(buf, bw, bh, x, y, w, 1, color);
    ib_fill(buf, bw, bh, x, y + h - 1, w, 1, color);
    ib_fill(buf, bw, bh, x, y, 1, h, color);
    ib_fill(buf, bw, bh, x + w - 1, y, 1, h, color);
}

static void ib_card(uint8_t *buf, int bw, int bh, int x, int y, int w, int h, uint8_t bg, uint8_t fg)
{
    ib_fill(buf, bw, bh, x, y, w, h, bg);
    ib_stroke(buf, bw, bh, x, y, w, h, fg);
    const int c = 6;
    ib_fill(buf, bw, bh, x + 5, y + 5, c, 1, fg);
    ib_fill(buf, bw, bh, x + 5, y + 5, 1, c, fg);
    ib_fill(buf, bw, bh, x + w - 11, y + 5, c, 1, fg);
    ib_fill(buf, bw, bh, x + w - 6, y + 5, 1, c, fg);
    ib_fill(buf, bw, bh, x + 5, y + h - 6, c, 1, fg);
    ib_fill(buf, bw, bh, x + 5, y + h - 11, 1, c, fg);
    ib_fill(buf, bw, bh, x + w - 11, y + h - 6, c, 1, fg);
    ib_fill(buf, bw, bh, x + w - 6, y + h - 11, 1, c, fg);
}

static void ib_dotted_hline(uint8_t *buf, int bw, int bh, int x, int y, int w, uint8_t color)
{
    for (int i = 0; i < w; ++i) if ((i % 5) < 3) ib_fill(buf, bw, bh, x + i, y, 1, 1, color);
}

static void ib_dotted_vline(uint8_t *buf, int bw, int bh, int x, int y, int h, uint8_t color)
{
    for (int i = 0; i < h; ++i) if ((i % 5) < 3) ib_fill(buf, bw, bh, x, y + i, 1, 1, color);
}

/* Clean numeric face for the date/clock. The 5x7 glyphs stay aligned when
 * enlarged, unlike the legacy 8x12 bitmap which makes diagonals look torn. */
static int ib_clean_scaled_width(const char *text, int scale)
{
    if (!text || scale < 1) return 0;
    int count = (int)strlen(text);
    return count > 0 ? count * (6 * scale) - scale : 0;
}

static void ib_clean_scaled(uint8_t *buf, int bw, int bh, int x, int y,
                            int scale, const char *text, uint8_t fg)
{
    if (!buf || !text || scale < 1) return;
    while (*text) {
        uint8_t glyph[5 * 7];
        memset(glyph, fg == BOARD_WHITE ? BOARD_BLACK : BOARD_WHITE, sizeof(glyph));
        font_draw_char(glyph, 5, 0, 0, *text, fg);
        for (int gy = 0; gy < 7; ++gy) {
            for (int gx = 0; gx < 5; ++gx) {
                if (glyph[gy * 5 + gx] == fg)
                    ib_fill(buf, bw, bh, x + gx * scale, y + gy * scale,
                            scale, scale, fg);
            }
        }
        x += 6 * scale;
        ++text;
    }
}

static void ib_right_utf8(uint8_t *buf, int bw, int right, int y, const char *text, uint8_t color)
{
    if (!text || !text[0]) return;
    font_draw_utf8(buf, bw, right - font_utf8_width(text), y, text, color);
}

static void ib_center_utf8(uint8_t *buf, int bw, int x, int w, int y, const char *text, uint8_t color)
{
    if (!text || !text[0]) return;
    font_draw_utf8(buf, bw, x + (w - font_utf8_width(text)) / 2, y, text, color);
}

static const char *ib_zodiac_name(const aura_state_t *state)
{
    if (!state || !state->zodiac_sun_sign[0]) return "";
    if (state->ui_language == 1 && state->zodiac_name_en[0]) return state->zodiac_name_en;
    if (state->ui_language == 2 && state->zodiac_name_ja[0]) return state->zodiac_name_ja;
    if (state->zodiac_name_zh[0]) return state->zodiac_name_zh;
    return state->zodiac_sun_sign;
}

static int ib_weekday(const aura_state_t *state)
{
    time_t now = time(NULL); struct tm local = {0}; int year = 2026;
    if (now > 0 && localtime_r(&now, &local) && local.tm_year >= 100) year = local.tm_year + 1900;
    int month = ib_clamp(state->month, 1, 12), day = ib_clamp(state->day, 1, 31);
    if (month < 3) { month += 12; --year; }
    /* Zeller's congruence returns 0=Saturday; UI arrays use 0=Sunday. */
    return (year + year / 4 - year / 100 + year / 400 + (13 * (month + 1)) / 5 + day + 6) % 7;
}

static int ib_display_year(void)
{
    time_t now = time(NULL); struct tm local = {0};
    if (now > 0 && localtime_r(&now, &local) && local.tm_year >= 70)
        return local.tm_year + 1900;
    return 2026;
}

static void ib_date(uint8_t *buf, int bw, int bh, int x, int y, int month, int day, int lang, uint8_t color)
{
    month = ib_clamp(month, 1, 12); day = ib_clamp(day, 1, 31);
    char date[12];
    int year = ib_display_year();
    if (lang == 1) {
        static const char *const names[] = {"", "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
        snprintf(date, sizeof(date), "%d %s %02d", year, names[month], day);
    } else {
        snprintf(date, sizeof(date), "%d.%02d.%02d", year, month, day);
    }
    int date_width = ib_clean_scaled_width(date, 2);
    ib_clean_scaled(buf, bw, bh, x + (180 - date_width) / 2, y + 3, 2, date, color);
}

static bool ib_cloud_inside(int px, int py, int yoff)
{
    int cy = py - yoff;
    int dlx = px - 11, dly = cy - 20;
    if (dlx * dlx + dly * dly <= 36) return true;
    int dcx = px - 19, dcy = cy - 15;
    if (dcx * dcx + dcy * dcy <= 58) return true;
    int drx = px - 26, dry = cy - 20;
    if (drx * drx + dry * dry <= 30) return true;
    if (px >= 11 && px <= 26 && cy >= 18 && cy <= 26) return true;
    return false;
}

static void ib_weather_icon(uint8_t *buf, int bw, int bh, int x, int y, int icon, uint8_t bg, uint8_t fg)
{
    icon = ib_clamp(icon, 0, 3);
    if (icon == 0) {
        /* Hollow disc keeps the sun recognisable at 1-bit resolution. The
         * previous filled square plus four bars read as a cross on-device. */
        for (int py = 8; py < 28; ++py) {
            for (int px = 8; px < 28; ++px) {
                int dx = px - 18;
                int dy = py - 18;
                int distance = dx * dx + dy * dy;
                if (distance >= 52 && distance <= 92)
                    ib_fill(buf, bw, bh, x + px, y + py, 1, 1, fg);
            }
        }
        ib_fill(buf, bw, bh, x + 17, y + 1, 2, 5, fg);
        ib_fill(buf, bw, bh, x + 17, y + 30, 2, 5, fg);
        ib_fill(buf, bw, bh, x + 1, y + 17, 5, 2, fg);
        ib_fill(buf, bw, bh, x + 30, y + 17, 5, 2, fg);
        ib_fill(buf, bw, bh, x + 5, y + 5, 3, 3, fg);
        ib_fill(buf, bw, bh, x + 28, y + 5, 3, 3, fg);
        ib_fill(buf, bw, bh, x + 5, y + 28, 3, 3, fg);
        ib_fill(buf, bw, bh, x + 28, y + 28, 3, 3, fg);
        return;
    }

    int yoff = (icon == 1) ? 0 : -3;
    for (int py = 0; py < 36; ++py) {
        for (int px = 0; px < 36; ++px) {
            if (!ib_cloud_inside(px, py, yoff)) continue;
            bool border = false;
            for (int dy = -2; dy <= 2 && !border; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (dx * dx + dy * dy <= 4 && !ib_cloud_inside(px + dx, py + dy, yoff)) {
                        border = true;
                        break;
                    }
                }
            }
            ib_fill(buf, bw, bh, x + px, y + py, 1, 1, border ? fg : bg);
        }
    }

    if (icon == 2) {
        for (int i = 0; i < 3; ++i) {
            int rx = 11 + i * 7;
            for (int k = 0; k < 6; ++k) {
                ib_fill(buf, bw, bh, x + rx - (k / 2), y + 27 + k, 2, 1, fg);
            }
        }
    } else if (icon == 3) {
        static const int snow_cx[3] = { 11, 19, 27 };
        static const int snow_cy[3] = { 29, 31, 29 };
        static const int pts[9][2] = {
            {0, 0}, {-2, 0}, {2, 0}, {0, -2}, {0, 2},
            {-1, -1}, {1, -1}, {-1, 1}, {1, 1}
        };
        for (int i = 0; i < 3; ++i) {
            for (int p = 0; p < 9; ++p) {
                ib_fill(buf, bw, bh, x + snow_cx[i] + pts[p][0],
                        y + snow_cy[i] + pts[p][1], 1, 1, fg);
            }
        }
    }
}

static void ib_degree_ring_lg(uint8_t *buf, int bw, int bh, int x, int y, uint8_t fg)
{
    static const uint8_t rows[7] = {
        0x1C, /* ..###.. */
        0x36, /* .##.##. */
        0x63, /* ##...## */
        0x63, /* ##...## */
        0x63, /* ##...## */
        0x36, /* .##.##. */
        0x1C, /* ..###.. */
    };
    for (int r = 0; r < 7; ++r) {
        for (int c = 0; c < 7; ++c) {
            if (rows[r] & (1 << (6 - c))) {
                ib_fill(buf, bw, bh, x + c, y + r, 1, 1, fg);
            }
        }
    }
}

static void ib_degree_ring_sm(uint8_t *buf, int bw, int bh, int x, int y, uint8_t fg)
{
    static const uint8_t rows[4] = {
        0x6, /* .##. */
        0x9, /* #..# */
        0x9, /* #..# */
        0x6, /* .##. */
    };
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (rows[r] & (1 << (3 - c))) {
                ib_fill(buf, bw, bh, x + c, y + r, 1, 1, fg);
            }
        }
    }
}

static const char *ib_weather_label(int icon, int lang)
{
    icon = ib_clamp(icon, 0, 3);
    if (lang == 1) {
        static const char *const en[4] = { "SUN", "CLOUD", "RAIN", "SNOW" };
        return en[icon];
    }
    if (lang == 2) {
        static const char *const ja[4] = { "晴れ", "くもり", "雨", "雪" };
        return ja[icon];
    }
    static const char *const zh[4] = { "晴", "多云", "雨", "雪" };
    return zh[icon];
}

static void ib_segment_bar(uint8_t *buf, int bw, int bh, int x, int y, int w, int h, int pct, uint8_t bg, uint8_t fg)
{
    const int count = 12, gap = 2, pad = 3;
    int inner_w = w - pad * 2, seg_w = (inner_w - gap * (count - 1)) / count;
    int filled = (count * ib_clamp(pct, 0, 100) + 99) / 100;
    ib_stroke(buf, bw, bh, x, y, w, h, fg);
    for (int i = 0; i < count; ++i) {
        int sx = x + pad + i * (seg_w + gap);
        ib_fill(buf, bw, bh, sx, y + pad, seg_w, h - pad * 2, i < filled ? fg : bg);
    }
}

static void ib_checkbox(uint8_t *buf, int bw, int bh, int x, int y, bool checked, uint8_t color)
{
    ib_stroke(buf, bw, bh, x, y, 11, 11, color);
    if (checked) ib_fill(buf, bw, bh, x + 2, y + 2, 7, 7, color);
}

static int ib_digits_before(const char *start, const char *end)
{
    const char *p = end;
    while (p > start && p[-1] >= '0' && p[-1] <= '9') --p;
    return p < end ? atoi(p) : -1;
}

/* Older gateway payloads put the window prefix in the display text, e.g.
 * "5h 99%". The panel only needs the normalized value, not that transport
 * label. */
static int ib_quota_percent(const aura_state_t *state, bool primary)
{
    if (!state->quota_ready) return 0;
    float limit = primary ? state->quota_primary_limit : state->quota_secondary_limit;
    float remaining = primary ? state->quota_primary_remaining : state->quota_secondary_remaining;
    int percent = primary ? state->quota_primary_percent : state->quota_secondary_percent;
    const char *text = primary ? state->quota_primary_text : state->quota_secondary_text;

    if (limit > 0.0f) {
        percent = (int)((remaining * 100.0f / limit) + 0.5f);
    } else if (text && text[0]) {
        const char *pct = strchr(text, '%');
        if (pct) {
            int parsed = ib_digits_before(text, pct);
            if (parsed >= 0) percent = parsed;
        } else {
            const char *slash = strchr(text, '/');
            if (slash) {
                int used = ib_digits_before(text, slash);
                int right = ib_digits_before(slash + 1, text + strlen(text));
                if (used >= 0 && right > 0) percent = (used * 100 + right / 2) / right;
            }
        }
    }
    return ib_clamp(percent, 0, 100);
}

static void ib_quota_value(const aura_state_t *state, bool primary, char *out, size_t out_size)
{
    if (!state->quota_ready) { snprintf(out, out_size, "--"); return; }
    float limit = primary ? state->quota_primary_limit : state->quota_secondary_limit;
    float remaining = primary ? state->quota_primary_remaining : state->quota_secondary_remaining;
    int percent = ib_quota_percent(state, primary);
    const char *text = primary ? state->quota_primary_text : state->quota_secondary_text;
    if (limit > 0.0f) {
        if (!primary || limit == 100.0f) snprintf(out, out_size, "%d%%", percent);
        else snprintf(out, out_size, "%.0f/%.0f", remaining, limit);
    } else if (!primary && percent > 0) snprintf(out, out_size, "%d%%", percent);
    else if (text && text[0]) {
        if (primary) {
            const char *slash = strchr(text, '/');
            if (slash) {
                int left = ib_digits_before(text, slash);
                int right = ib_digits_before(slash + 1, text + strlen(text));
                if (left >= 0 && right >= 0) snprintf(out, out_size, "%d/%d", left, right);
                else snprintf(out, out_size, "%s", text);
            } else snprintf(out, out_size, "%s", text);
        } else snprintf(out, out_size, "%d%%", percent);
    }
    else snprintf(out, out_size, "--");
}

void panels_draw_info_board(uint8_t *graybuf, int width, int height, const aura_state_t *state)
{
    if (!graybuf || !state || width < 300 || height < STATUS_BAR_HEIGHT) return;
    const bool sleeping = state->world_sleeping;
    const uint8_t bg = state->world_sleeping ? BOARD_BLACK : BOARD_WHITE;
    const uint8_t fg = sleeping ? BOARD_WHITE : BOARD_BLACK;
    const int lang = ib_clamp(state->ui_language, 0, 2);
    (void)(esp_timer_get_time() / 1000);

    /* Only the body is cleared; the original top status bar stays intact. */
    ib_fill(graybuf, width, height, 0, STATUS_BAR_HEIGHT, width, height - STATUS_BAR_HEIGHT, bg);

    ib_card(graybuf, width, height, 8, 23, 201, 208, bg, fg);
    ib_card(graybuf, width, height, 218, 23, 174, 104, bg, fg);
    ib_card(graybuf, width, height, 218, 130, 174, 49, bg, fg);
    ib_card(graybuf, width, height, 218, 182, 174, 49, bg, fg);
    ib_card(graybuf, width, height, 8, 234, 384, 63, bg, fg);

    ib_date(graybuf, width, height, 18, 38, state->month, state->day, lang, fg);
    char clock_text[8]; snprintf(clock_text, sizeof(clock_text), "%02d:%02d", ib_clamp(state->hour, 0, 23), ib_clamp(state->minute, 0, 59));
    int clock_width = ib_clean_scaled_width(clock_text, 4);
    ib_clean_scaled(graybuf, width, height, 18 + (180 - clock_width) / 2, 91, 4, clock_text, fg);
    ib_dotted_hline(graybuf, width, height, 18, 150, 180, fg);

    static const char *const week_zh[] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
    static const char *const week_en[] = {"SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY"};
    static const char *const week_ja[] = {"日曜日", "月曜日", "火曜日", "水曜日", "木曜日", "金曜日", "土曜日"};
    int weekday = ib_weekday(state);
    const char *weekday_text = lang == 1 ? week_en[weekday] :
                               (lang == 2 ? week_ja[weekday] : week_zh[weekday]);
    const char *zodiac_name = ib_zodiac_name(state);
    char calendar_line[64];
    if (zodiac_name[0]) {
        snprintf(calendar_line, sizeof(calendar_line), "%s  %s%s",
                 weekday_text, zodiac_name, state->birthday_today ? " *" : "");
    } else {
        strlcpy(calendar_line, weekday_text, sizeof(calendar_line));
    }
    ib_center_utf8(graybuf, width, 18, 180, 158, calendar_line, fg);
    char status_top[64], status_bottom[64];
    if (lang == 1) {
        snprintf(status_top, sizeof(status_top), "MOOD %d   ENERGY %d",
                 ib_clamp(state->mood, 0, 100), ib_clamp(state->energy, 0, 100));
        snprintf(status_bottom, sizeof(status_bottom), "FULL %d   LV %d",
                 ib_clamp(state->satiety, 0, 100), ib_clamp(state->affinity_level, 0, 99));
    } else if (lang == 2) {
        snprintf(status_top, sizeof(status_top), "気分%d   体力%d",
                 ib_clamp(state->mood, 0, 100), ib_clamp(state->energy, 0, 100));
        snprintf(status_bottom, sizeof(status_bottom), "満腹%d   LV%d",
                 ib_clamp(state->satiety, 0, 100), ib_clamp(state->affinity_level, 0, 99));
    } else {
        snprintf(status_top, sizeof(status_top), "心情%d   体力%d",
                 ib_clamp(state->mood, 0, 100), ib_clamp(state->energy, 0, 100));
        snprintf(status_bottom, sizeof(status_bottom), "饱腹%d   好感Lv%d",
                 ib_clamp(state->satiety, 0, 100), ib_clamp(state->affinity_level, 0, 99));
    }
    ib_center_utf8(graybuf, width, 18, 180, 184, status_top, fg);
    ib_center_utf8(graybuf, width, 18, 180, 207, status_bottom, fg);

    const char *city = state->weather_valid && state->weather_city[0] ? state->weather_city : "--";
    font_draw_utf8(graybuf, width, 230, 33, city, fg);
    if (state->weather_valid) {
        const char *cond = ib_weather_label(state->weather_icon, lang);
        int city_w = font_utf8_width(city);
        int cond_w = font_utf8_width(cond);
        if (230 + city_w + 8 + cond_w <= 382) {
            ib_right_utf8(graybuf, width, 382, 33, cond, fg);
        }
    }
    ib_weather_icon(graybuf, width, height, 229, 53, state->weather_valid ? state->weather_icon : 0, bg, fg);
    char temp_num[16];
    if (state->weather_valid) snprintf(temp_num, sizeof(temp_num), "%.0f", state->temperature);
    else strlcpy(temp_num, "--", sizeof(temp_num));
    ib_clean_scaled(graybuf, width, height, 274, 54, 4, temp_num, fg);
    {
        int cur_x = 274 + ib_clean_scaled_width(temp_num, 4) + 4;
        ib_degree_ring_lg(graybuf, width, height, cur_x, 54, fg);
        cur_x += 10;
        ib_clean_scaled(graybuf, width, height, cur_x, 56, 2, "C", fg);
    }
    {
        if (state->weather_valid && state->weather_low > -90.0f && state->weather_high > -90.0f) {
            char low_s[12], high_s[12];
            snprintf(low_s, sizeof(low_s), "%.0f", state->weather_low);
            snprintf(high_s, sizeof(high_s), "%.0f", state->weather_high);
            int rx = 274;
            int ry = 95;
            font_draw_utf8(graybuf, width, rx, ry, low_s, fg);
            rx += font_utf8_width(low_s) + 1;
            ib_degree_ring_sm(graybuf, width, height, rx, ry + 2, fg);
            rx += 6 + 3;
            font_draw_utf8(graybuf, width, rx, ry, "~", fg);
            rx += 8 + 3;
            font_draw_utf8(graybuf, width, rx, ry, high_s, fg);
            rx += font_utf8_width(high_s) + 1;
            ib_degree_ring_sm(graybuf, width, height, rx, ry + 2, fg);
            rx += 6;
            font_draw_utf8(graybuf, width, rx, ry, "C", fg);
        }
    }

    const char *aura_label = "AURA 5H";
    font_draw_string_2x(graybuf, width, 230, 138, aura_label, fg);
    font_draw_string_2x(graybuf, width, 230, 190, "AGENT", fg);
    char aura_value[32], agent_value[32]; ib_quota_value(state, true, aura_value, sizeof(aura_value)); ib_quota_value(state, false, agent_value, sizeof(agent_value));
    ib_right_utf8(graybuf, width, 382, 139, aura_value, fg); ib_right_utf8(graybuf, width, 382, 191, agent_value, fg);
    ib_segment_bar(graybuf, width, height, 231, 155, 148, 20, ib_quota_percent(state, true), bg, fg);
    ib_segment_bar(graybuf, width, height, 231, 207, 148, 20, ib_quota_percent(state, false), bg, fg);

    ib_dotted_vline(graybuf, width, height, 136, 241, 49, fg); ib_dotted_vline(graybuf, width, height, 264, 241, 49, fg);
    int count = ib_clamp(state->note_count, 0, AURA_NOTE_COUNT);
    for (int i = 0; i < AURA_NOTE_COUNT; ++i) {
        int cell_x = 8 + i * 128;
        if (i < count) {
            ib_checkbox(graybuf, width, height, cell_x + 13, 249, state->notes[i].done, fg);
            font_draw_string_2x(graybuf, width, cell_x + 39, 250, state->notes[i].time[0] ? state->notes[i].time : "--:--", fg);
            font_draw_utf8(graybuf, width, cell_x + 13, 273, state->notes[i].text[0] ? state->notes[i].text : "--", fg);
        } else if (state->info_notes[i][0]) {
            ib_checkbox(graybuf, width, height, cell_x + 13, 249, false, fg);
            font_draw_string_2x(graybuf, width, cell_x + 39, 250, "--:--", fg);
            font_draw_utf8(graybuf, width, cell_x + 13, 273, state->info_notes[i], fg);
        } else {
            ib_checkbox(graybuf, width, height, cell_x + 13, 249, false, fg);
            font_draw_string_2x(graybuf, width, cell_x + 39, 250, "--:--", fg);
            font_draw_utf8(graybuf, width, cell_x + 13, 273, lang == 1 ? "No notes" : (lang == 2 ? "メモなし" : "暂无便签"), fg);
        }
    }
}
