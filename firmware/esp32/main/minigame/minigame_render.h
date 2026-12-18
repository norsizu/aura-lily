/**
 * minigame_render.h — 白日梦大冒险 screen drawing API
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

esp_err_t mg_render_init(void);
void mg_render_frame(void);

/** 二级弹出菜单；volume_mode=true 时隐藏底部的版本号。 */
void mg_draw_main_menu(uint8_t *graybuf, int sel, bool volume_mode,
                       const char *header, const char *const *opts,
                       int opt_count);

/** 底部拓麻歌子式 Dock 栏（5 个一级入口 + 16x16 像素图标 + 底栏提示）。 */
void mg_draw_bottom_dock(uint8_t *graybuf, int sel,
                         const char *const *opts, int opt_count,
                         const char *footer);

/** 全屏 2x3 像素图标卡片设置页（6 项设置 + 实时值 + 底栏提示）。 */
void mg_draw_settings_grid(uint8_t *graybuf, int sel,
                           const char *title, const char *version,
                           const char *const *titles,
                           const char *const *values,
                           int count, const char *footer);

/** 全屏双卡片商店入口（服装店 / 甜品店，4x 像素图标 + 底栏提示）。 */
void mg_draw_store_hub(uint8_t *graybuf, int sel, int coins,
                       const char *title, const char *currency,
                       const char *clothes_title, const char *clothes_sub,
                       const char *dessert_title, const char *dessert_sub,
                       const char *enter_label, const char *switch_label,
                       const char *footer);

/** 全屏 Studio 休眠与息屏设置面板（左：深度休眠时段，右：自动息屏时间）。 */
void mg_draw_sleep_panel(uint8_t *graybuf, int sel, const char *title,
                         const char *deep_title, const char *deep_val,
                         const char *deep_desc, const char *screen_title,
                         const char *screen_val, const char *screen_desc,
                         const char *cycle_label, const char *footer);

/** 全屏 Studio 声音与唤醒调节面板（上：音量调节，下：唤醒灵敏度三档切换）。 */
void mg_draw_volume_panel(uint8_t *graybuf, int sel, int volume_pct,
                          int wake_level, float wake_threshold,
                          const char *title, const char *minus_label,
                          const char *plus_label, const char *wake_title,
                          const char *const wake_labels[3],
                          const char *footer);

/** 全屏 Studio 列表选择页（用于 Wi-Fi / 音乐菜单 / 目录选择等二级弹窗）。 */
void mg_draw_sheet_menu(uint8_t *graybuf, int sel, const char *title,
                        const char *badge, const char *const *opts,
                        int count, const char *footer);

/** 服装店信息面板（叠加在已绘制的 graybuf 上）
 *  @param sel    当前浏览的商品 0-5
 *  @param coins  玩家当前豆豆数
 *  @param owned  当前商品是否已购买
 *  @param name   商品名
 *  @param price  商品价格
 *  @param tag    商品风格标签
 */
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
                        const char *pending_label, const char *footer);

/** 甜品店信息面板。甜品是即时世界行为，不占用日程槽位。 */
void mg_draw_dessert_panel(uint8_t *graybuf, int sel, int item_count, int coins,
                           const char *name, int price, const char *effect,
                           const char *title, const char *currency,
                           const char *price_label, const char *effect_label,
                           const char *balance_label, const char *buy_label,
                           const char *not_enough_label, const char *pending_label,
                           bool pending, const char *footer);

/** 衣柜详情面板（只展示已拥有服装）
 *  @param outfit_idx 当前高亮的服装序号
 *  @param page       已拥有列表中的页码（0-based）
 *  @param page_count 已拥有服装数量
 *  @param name       服装名
 */
void mg_draw_wardrobe_panel(uint8_t *graybuf, int outfit_idx,
                            int page, int page_count, const char *name,
                            const char *title, const char *owned_label,
                            const char *id_label, const char *status_label,
                            const char *wearable_label, const char *source_label,
                            const char *wardrobe_label, const char *wear_label,
                            const char *footer);

/** 关于作者二维码页（400×300 1-bit 黑白卡片） */
void mg_draw_about_page(uint8_t *graybuf, const char *version, const char *footer);

/** 首次配网 / 绑定码 2 分钟开箱引导浮卡（避开状态栏与底部对话区） */
void mg_draw_onboarding_card(uint8_t *graybuf, const char *title,
                             const char *line1, const char *line2,
                             const char *line3, const char *footer);
