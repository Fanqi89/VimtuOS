/* user/lib/utk.c —— v0.14.2 第三十七批 P2：用户态 GUI 工具箱（ring3 重写样板）实现
 *
 * 逐项照内核语义抄（每段注释标了内核出处），只改一件事：**顶字节**。
 *   内核 gfx64 画的是不透明 fb，写 `0x00RRGGBB`；ring3 画布是给 /lib/wm.elf 合成器看的
 *   （user/wm/wm.c:830-834 把像素顶字节当 alpha：0xFF 直接抄、0x00 整块跳过），
 *   所以本文件**每一次写像素都产出 `0xFFRRGGBB`** —— 踩了就是整窗不可见。
 *
 * 依赖只有 freestanding 头：<stdint.h> + "wl.h"（ABI 34 wl_text_raster）+ "utk.h"。
 * 不用 libc（memcpy/memset/strlen 一律自己写小循环）。
 * 反向对照开关：user/lib/p2_64.h 的 EXPLORER_P2_CHANNEL（1 = 工具箱；0 = 逐项退化）。 */
#include <stdint.h>
#include "wl.h"
#include "utk.h"

/* ==================== 0) 画布状态 ==================== */
/* 画布：px = 0xFFRRGGBB 的 XRGB8888；stride 恒 g_w 像素；g_ymin = 不落笔的上边界（装饰区 25）。 */
static uint32_t* g_px = 0;
static int g_w = 0, g_h = 0, g_ymin = 0;

void utk_canvas(uint32_t* px, int w, int h, int y_min) {
    g_px = px;
    g_w = w > 0 ? w : 0;
    g_h = h > 0 ? h : 0;
    g_ymin = y_min < 0 ? 0 : y_min;
    if (g_ymin > g_h) g_ymin = g_h;
}
uint32_t* utk_px(void) { return g_px; }
int utk_w(void) { return g_w; }
int utk_h(void) { return g_h; }

/* ==================== 1) 混合 / 裁剪 ==================== */
/* 口径 A（gfx64，div255）：kernel/gfx64.cpp:43-58 的 div255_64 / blend_c64，顶字节改 0xFF。
 *   v/255 用 (v*257+128)>>16 近似（v ∈ 0..65535 时误差 ≤ 1 级）。 */
static inline int utk_div255(int v) { return (v * 257 + 128) >> 16; }
static inline int utk_cc_r(uint32_t c) { return (int)((c >> 16) & 0xFF); }
static inline int utk_cc_g(uint32_t c) { return (int)((c >> 8) & 0xFF); }
static inline int utk_cc_b(uint32_t c) { return (int)(c & 0xFF); }
static inline uint32_t utk_blend(uint32_t dst, uint32_t c, int a) {
    if (a >= 255) return 0xFF000000u | (c & 0xFFFFFFu);
    if (a <= 0) return dst;
    const int ia = 255 - a;
    const int r = utk_div255(utk_cc_r(c) * a + utk_cc_r(dst) * ia);
    const int g = utk_div255(utk_cc_g(c) * a + utk_cc_g(dst) * ia);
    const int b = utk_div255(utk_cc_b(c) * a + utk_cc_b(dst) * ia);
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 口径 B（p2ui，整数截断）：kernel/startmenu64.cpp:124-132 的 p2_blend64。
 *   每通道 d + (s-d)*a/255（C 整数除法向零截断）；a<=0 返回 dst；a>=255 直接给 0xFF|c。
 *   utk_fill_mixed / utk_stroke_mixed / utk_popup 的 a*cov/255、a*cov/256 口径照 startmenu64 原式。 */
static inline uint32_t utk_p2_blend(uint32_t dst, uint32_t c, int a) {
    if (a <= 0) return dst;
    if (a >= 255) return 0xFF000000u | (c & 0xFFFFFFu);
    const int dr = utk_cc_r(dst), dg = utk_cc_g(dst), db = utk_cc_b(dst);
    const int r = dr + ((utk_cc_r(c) - dr) * a) / 255;
    const int g = dg + ((utk_cc_g(c) - dg) * a) / 255;
    const int b = db + ((utk_cc_b(c) - db) * a) / 255;
    return 0xFF000000u | ((uint32_t)(r & 0xFF) << 16) | ((uint32_t)(g & 0xFF) << 8) | (uint32_t)(b & 0xFF);
}

/* 矩形夹到画布 [0,g_w) × [g_ymin,g_h)（kernel/gfx64.cpp rect_clip64 的画布版） */
static int utk_rect_clip(int* x, int* y, int* w, int* h) {
    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < g_ymin) { *h += *y - g_ymin; *y = g_ymin; }
    if (*x + *w > g_w) *w = g_w - *x;
    if (*y + *h > g_h) *h = g_h - *y;
    return (*w > 0 && *h > 0);
}
/* 单像素 blend（夹到画布；越界/无画布直接丢弃 —— 等价内核 gfx64_blend64 的裁剪判定） */
static inline void utk_put_blend(int x, int y, uint32_t c, int a) {
    if (!g_px || x < 0 || y < g_ymin || x >= g_w || y >= g_h) return;
    uint32_t* p = g_px + (int64_t)y * g_w + x;
    *p = utk_blend(*p, c, a);
}
/* 循环框求交（kernel/startmenu64.cpp:171-184 p2_loop_box64 的画布版：裁剪框 = 画布） */
static void utk_loop_box(int x, int y, int w, int h, int* i0, int* j0, int* i1, int* j1) {
    *i0 = 0; *j0 = 0; *i1 = w; *j1 = h;
    const int kx0 = 0 - x, ky0 = g_ymin - y, kx1 = g_w - x, ky1 = g_h - y;
    if (kx0 > *i0) *i0 = kx0;
    if (ky0 > *j0) *j0 = ky0;
    if (kx1 < *i1) *i1 = kx1;
    if (ky1 < *j1) *j1 = ky1;
    if (*i0 < 0) *i0 = 0;
    if (*j0 < 0) *j0 = 0;
    if (*i1 > w) *i1 = w;
    if (*j1 > h) *j1 = h;
}

/* ==================== 2) 主题表（kernel/theme64.cpp:15-273 的 kThemes[7] 等值） ==================== */
/* 本表由脚本从 kernel/theme64.cpp 的 kThemes 解析生成（rgb(r,g,b) → 0xFFRRGGBB），
 * 字段顺序与 kernel/theme64.h:85-134 的 Theme64Tokens 逐字一致。
 * 7 套：0 white / 1 dark / 2 bluegrad / 3 pinkgrad / 4 pinkgreen / 5 pinkpurple / 6 purplegrad。 */
static const struct UtkTokens kUtkThemes[7] = {
    // ---- 0：white ----
    {
        "white", 0,
        0xFFC6CAD2u, 0xFFF6F7F9u, 0xFFEEF0F3u, 0xFF202020u,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF141414u, 0xFF545860u, 0xFF0078D7u,      // client_bg, text, text_dim, accent
        0xFF106EBEu, 0xFF0078D7u, 0xFFFFFFFFu, 0xFF202020u,      // accent2, sel_bg, sel_border, icon_txt
        0xFF0078D7u, 0xFF40A0FFu, 0xFFF3F3F3u, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF282C34u, 0xFF0078D7u, 0xFF0078D7u, 0xFFE4E8F0u,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFFAFBFDu, 0xFFE2EBF6u, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFF78AAFAu, 0xFF0078D7u, 0xFFF3F4F6u, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 1：dark ----
    {
        "dark", 1,
        0xFF484A52u, 0xFF2A2C32u, 0xFF222428u, 0xFFF0F0F2u,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFF282A2Eu, 0xFFECECF0u, 0xFF9EA0A8u, 0xFF60A5FAu,      // client_bg, text, text_dim, accent
        0xFF3B82F6u, 0xFF386EC8u, 0xFFDCE2ECu, 0xFFEEEEF2u,      // accent2, sel_bg, sel_border, icon_txt
        0xFF386EC8u, 0xFF78B4FFu, 0xFF202024u, 0xFF787C86u,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFFE8EAF0u, 0xFF60A5FAu, 0xFF60A5FAu, 0xFF383A40u,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFF3C3C42u, 0xFF505058u, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFF12141Au, 0xFF262C3Au, 0xFF4668A0u,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFF60A5FAu, 0xFF3B82F6u, 0xFF18191Cu, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 2：bluegrad ----
    {
        "bluegrad", 0,
        0xFFBACAE0u, 0xFFF0F6FDu, 0xFFE6EEF8u, 0xFF182A44u,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF182438u, 0xFF566884u, 0xFF2563EBu,      // client_bg, text, text_dim, accent
        0xFF1D4ED8u, 0xFF2563EBu, 0xFFFFFFFFu, 0xFF182438u,      // accent2, sel_bg, sel_border, icon_txt
        0xFF2563EBu, 0xFF5AA0FAu, 0xFFEEF5FFu, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF1C3052u, 0xFF2563EBu, 0xFF2563EBu, 0xFFDAE8FCu,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFDBEAFEu, 0xFF8CB4F6u, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFF60A5FAu, 0xFF2563EBu, 0xFFECF3FCu, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 3：pinkgrad ----
    {
        "pinkgrad", 0,
        0xFFE0C4D6u, 0xFFFDF5FAu, 0xFFF6ECF3u, 0xFF3C1A2Eu,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF341C2Cu, 0xFF805E72u, 0xFFDB2777u,      // client_bg, text, text_dim, accent
        0xFFBE185Du, 0xFFDB2777u, 0xFFFFFFFFu, 0xFF341C2Cu,      // accent2, sel_bg, sel_border, icon_txt
        0xFFDB2777u, 0xFFF496C3u, 0xFFFFF4FAu, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF482238u, 0xFFDB2777u, 0xFFDB2777u, 0xFFFCE4F2u,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFFFF1F8u, 0xFFF6B2D6u, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFFF472B6u, 0xFFDB2777u, 0xFFFCF1F8u, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 4：pinkgreen ----
    {
        "pinkgreen", 0,
        0xFFC8D6CEu, 0xFFF8FAF8u, 0xFFEEF2EEu, 0xFF1C342Cu,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF182C26u, 0xFF60786Eu, 0xFF10A078u,      // client_bg, text, text_dim, accent
        0xFF06805Eu, 0xFF10A078u, 0xFFFFFFFFu, 0xFF182C26u,      // accent2, sel_bg, sel_border, icon_txt
        0xFF10A078u, 0xFF50C8A0u, 0xFFF6FCF8u, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF1A3A2Eu, 0xFF10A078u, 0xFF10A078u, 0xFFE2F6EEu,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFFFE8F0u, 0xFFC4F0D6u, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFFF472B6u, 0xFF10A078u, 0xFFF0F8F4u, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 5：pinkpurple ----
    {
        "pinkpurple", 0,
        0xFFD4CAE2u, 0xFFFAF6FDu, 0xFFF2ECF8u, 0xFF2E1E42u,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF281A3Au, 0xFF706084u, 0xFF9333EAu,      // client_bg, text, text_dim, accent
        0xFF7C22C8u, 0xFF9333EAu, 0xFFFFFFFFu, 0xFF281A3Au,      // accent2, sel_bg, sel_border, icon_txt
        0xFF9333EAu, 0xFFBE96FAu, 0xFFFAF4FFu, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF302046u, 0xFF9333EAu, 0xFF9333EAu, 0xFFF0E4FCu,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFFFE4F4u, 0xFFCEC4FFu, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFFEC4899u, 0xFF8B5CF6u, 0xFFF8F4FCu, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
    // ---- 6：purplegrad ----
    {
        "purplegrad", 0,
        0xFFCEC4E2u, 0xFFF8F5FFu, 0xFFF0ECFAu, 0xFF281E3Eu,      // win_frame, title_bg, title_bg_ina, title_txt
        0xFFF0F0F0u, 0xFF241C38u, 0xFF786892u, 0xFF7C4DFFu,      // client_bg, text, text_dim, accent
        0xFF693CDCu, 0xFF7C4DFFu, 0xFFFFFFFFu, 0xFF241C38u,      // accent2, sel_bg, sel_border, icon_txt
        0xFF7C4DFFu, 0xFFB296FFu, 0xFFF6F3FFu, 0xFFFFFFFFu,      // sel_fill, sel_edge, dock_bg, dock_border
        0xFF2E2246u, 0xFF7C4DFFu, 0xFF7C4DFFu, 0xFFE9E2FCu,      // dock_txt, dock_dot, dock_bar, dock_hover_bg
        0xFFE0E0E0u, 0xFFCECECEu, 0xFFC42B1Cu, 0xFFE81123u,      // btn_bg, btn_bg_hover, btn_close, btn_close_hover
        0xFFFFFFFFu, 0xFFE8E0FAu, 0xFFFFFFFFu, 0xFFFFFFFFu,      // btn_glyph, wall_a, wall_b, wall_blob
        0xFFA880FFu, 0xFFFFFFFFu, 0xFFF8F5FFu, 0xFF000000u,      // grad_a, grad_b, desktop_base, shadow_near
        0xFF000000u, 0xFFFFFFFFu,                                // shadow_far, highlight
    },
};
static int g_utk_theme_id = 0;                       /* 当前主题（出厂 0 = white；不读 config64） */
#define UTK_THEME_COUNT 7
const struct UtkTokens* utk_theme_by_id(int id) {
    if (id < 0 || id >= UTK_THEME_COUNT) id = 0;     /* 非法回落 0（= kernel theme_of） */
    return &kUtkThemes[id];
}
const struct UtkTokens* utk_theme(void) { return utk_theme_by_id(g_utk_theme_id); }
void utk_theme_set_id(int id) {
    if (id < 0 || id >= UTK_THEME_COUNT) id = 0;
    g_utk_theme_id = id;
}

/* ==================== 3) 平填 ==================== */
void utk_fill(int x, int y, int w, int h, uint32_t c) {
    if (!g_px) return;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!utk_rect_clip(&x0, &y0, &ww, &hh)) return;
    const uint32_t v = 0xFF000000u | (c & 0xFFFFFFu);
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = g_px + (int64_t)yy * g_w;
        for (int xx = x0; xx < x0 + ww; xx++) row[xx] = v;
    }
}

/* ==================== 4) 圆角覆盖率表（kernel/gfx64.cpp:79-122） ==================== */
#if EXPLORER_P2_CHANNEL
#define UTK_COV_MAX_R 32          /* = GFX64_COV_MAX_R。★ 偏差：内核只把表夹到 32、cov_px 仍用原 r（r>32 越界读表）；utk 直接把 r 夹到 32（行为确定）。token 半径 ≤24，逐值相同 */
/* 4x4 亚像素覆盖率表：tab[j*r+i]，r×r 的左上角小方块（不缓存 —— 调用很少，省 BSS） */
static void utk_cov_build(uint8_t* tab, int r) {
    for (int j = 0; j < r; j++) {
        for (int i = 0; i < r; i++) {
            int inside = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    const int px8 = i * 8 + 1 + sx * 2;      /* 1/8 像素定点 */
                    const int py8 = j * 8 + 1 + sy * 2;
                    const int dx8 = px8 - r * 8, dy8 = py8 - r * 8;
                    if ((int64_t)dx8 * dx8 + (int64_t)dy8 * dy8 <= (int64_t)(r * 8) * (r * 8)) inside++;
                }
            }
            tab[j * r + i] = (uint8_t)(inside * 255 / 16);
        }
    }
}
/* 单像素覆盖率（dx/dy = 相对矩形左上角的整数坐标）；tab==0 → 255（直角/无角） */
static inline int utk_cov_px(const uint8_t* tab, int r, int w, int h, int dx, int dy) {
    if (!tab) return 255;
    int i = -1, j = -1;
    if (dx < r) i = dx; else if (dx >= w - r) i = w - 1 - dx;
    if (dy < r) j = dy; else if (dy >= h - r) j = h - 1 - dy;
    if (i < 0 || j < 0) return 255;
    return tab[j * r + i];
}
#endif /* EXPLORER_P2_CHANNEL */

/* ==================== 5) 圆角填充 / 描边（kernel/gfx64.cpp:125-229） ==================== */
void utk_fill_round(int x, int y, int w, int h, int r, uint32_t c, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：圆角 → 直角（直接平填） */
    (void)r; (void)a;
    utk_fill(x, y, w, h, c);
#else
    /* 照 fill_round_impl64（只取纯色路径：grad_diag=0、c1==c） */
    if (!g_px || w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    if (r > UTK_COV_MAX_R) r = UTK_COV_MAX_R;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!utk_rect_clip(&x0, &y0, &ww, &hh)) return;
    uint8_t tab[UTK_COV_MAX_R * UTK_COV_MAX_R];
    const uint8_t* tp = 0;
    if (r > 0) { utk_cov_build(tab, r); tp = tab; }
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = g_px + (int64_t)yy * g_w;
        const int dy = yy - y;
        if (dy >= r && dy < h - r) {                 /* 中间行：整行（blend_run64 语义） */
            if (a >= 255) {
                const uint32_t v = 0xFF000000u | (c & 0xFFFFFFu);
                for (int xx = x0; xx < x0 + ww; xx++) row[xx] = v;
            } else if (a > 0) {
                for (int xx = x0; xx < x0 + ww; xx++) row[xx] = utk_blend(row[xx], c, a);
            }
            continue;
        }
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int cov = utk_cov_px(tp, r, w, h, xx - x, dy);
            if (cov <= 0) continue;
            const int aa = utk_div255(cov * a);
            if (aa <= 0) continue;
            row[xx] = utk_blend(row[xx], c, aa);
        }
    }
#endif
}

void utk_stroke_round(int x, int y, int w, int h, int r, uint32_t c, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：描边 → 直框（四条 1px 直边，用 c 平填） */
    (void)r; (void)a;
    utk_fill(x, y, w, 1, c);
    utk_fill(x, y + h - 1, w, 1, c);
    utk_fill(x, y, 1, h, c);
    utk_fill(x + w - 1, y, 1, h, c);
#else
    /* 照 gfx64_stroke_round64：只扫周带，角上用覆盖率差做 AA */
    if (!g_px || w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    if (r > UTK_COV_MAX_R) r = UTK_COV_MAX_R;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!utk_rect_clip(&x0, &y0, &ww, &hh)) return;
    if (r <= 0) {                                    /* 直角矩形：四条 1px 边 */
        for (int xx = x0; xx < x0 + ww; xx++)
            for (int k = 0; k < 2; k++) {
                const int yy = (k == 0) ? y : y + h - 1;
                if (yy >= y0 && yy < y0 + hh) utk_put_blend(xx, yy, c, a);
            }
        for (int yy = y0; yy < y0 + hh; yy++)
            for (int k = 0; k < 2; k++) {
                const int xx = (k == 0) ? x : x + w - 1;
                if (xx >= x0 && xx < x0 + ww) utk_put_blend(xx, yy, c, a);
            }
        return;
    }
    uint8_t tab[UTK_COV_MAX_R * UTK_COV_MAX_R];
    uint8_t tabi[UTK_COV_MAX_R * UTK_COV_MAX_R];
    utk_cov_build(tab, r);
    const int ri = r > 1 ? r - 1 : 0;
    if (ri > 0) utk_cov_build(tabi, ri);
    const uint8_t* tip = ri > 0 ? tabi : 0;         /* ri==0 → 内覆盖率恒 255（同内核 nullptr 口径） */
    const int iw = w - 2, ih = h - 2;                /* 内矩形（1px 厚） */
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = g_px + (int64_t)yy * g_w;
        const int dy = yy - y;
        const int horiz_edge = (dy == 0) || (dy == h - 1);
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int dx = xx - x;
            if (!horiz_edge && dx != 0 && dx != w - 1) continue;   /* 周带之外的像素不碰 */
            const int co = utk_cov_px(tab, r, w, h, dx, dy);
            int ci = 0;
            if (dx >= 1 && dx <= w - 2 && dy >= 1 && dy <= h - 2)
                ci = utk_cov_px(tip, ri, iw, ih, dx - 1, dy - 1);
            const int cov = co - ci;
            if (cov <= 0) continue;
            row[xx] = utk_blend(row[xx], c, utk_div255(cov * a));
        }
    }
#endif
}

/* ==================== 6) 双层浅阴影（kernel/gfx64.cpp:231-436） ==================== */
#if EXPLORER_P2_CHANNEL
/* 半分辨率 mask 的 O(1)/像素盒式模糊（滑动窗口）：kernel/gfx64.cpp:250-315 的 mask_build64。
 * 内核用 static rowbuf[4096]/colbuf[2048]（占 BSS）；这里换成**栈上环形缓冲 ring[]**
 * （只存"窗口里已被就地覆盖的那几个原值"），逐像素结果与内核逐值相同，且不占 BSS。
 * 半径 = (blur/2)/2 ≤ 8（近 4 → 1、远 32 → 8），ring 容量给到 65（半径 ≤ 32）足够。 */
#define UTK_SH_RING 65
static void utk_box_blur_h(uint8_t* m, int mw, int mh, int radius) {
    if (radius <= 0 || mw <= 0) return;
    const int win = 2 * radius + 1;
    uint8_t ring[UTK_SH_RING];
    for (int my = 0; my < mh; my++) {
        uint8_t* row = m + (int64_t)my * mw;
        int sum = 0;
        for (int i = 0; i < win; i++) {
            const int xi = i - radius;
            const int cx = xi < 0 ? 0 : (xi >= mw ? mw - 1 : xi);
            const uint8_t v = row[cx];
            ring[i] = v;
            sum += (int)v;
        }
        int head = 0;                                     /* ring[head] = 窗口最左（mx-radius）的原值 */
        for (int mx = 0; mx < mw; mx++) {
            row[mx] = (uint8_t)(sum / win);
            if (mx + 1 >= mw) break;
            const int xb = mx + radius + 1;               /* > mx → 这个位置还没被覆盖 */
            const int cxb = xb >= mw ? mw - 1 : xb;
            const uint8_t vnew = row[cxb];
            sum += (int)vnew - (int)ring[head];
            ring[head] = vnew;
            head = (head + 1 == win) ? 0 : head + 1;
        }
    }
}
static void utk_box_blur_v(uint8_t* m, int mw, int mh, int radius) {
    if (radius <= 0 || mh <= 0) return;
    const int win = 2 * radius + 1;
    uint8_t ring[UTK_SH_RING];
    for (int mx = 0; mx < mw; mx++) {
        int sum = 0;
        for (int i = 0; i < win; i++) {
            const int yi = i - radius;
            const int cy = yi < 0 ? 0 : (yi >= mh ? mh - 1 : yi);
            const uint8_t v = m[(int64_t)cy * mw + mx];
            ring[i] = v;
            sum += (int)v;
        }
        int head = 0;
        for (int my = 0; my < mh; my++) {
            m[(int64_t)my * mw + mx] = (uint8_t)(sum / win);
            if (my + 1 >= mh) break;
            const int yb = my + radius + 1;
            const int cyb = yb >= mh ? mh - 1 : yb;
            const uint8_t vnew = m[(int64_t)cyb * mw + mx];
            sum += (int)vnew - (int)ring[head];
            ring[head] = vnew;
            head = (head + 1 == win) ? 0 : head + 1;
        }
    }
}
/* 半分辨率 mask 生成：先按覆盖率写形状（每个半分辨率像素 = 2x2 全分辨率块取 4 个子块左上像素 cov/4），
 * 再 2~3 趟盒式模糊（blur>=16 → 3 趟、否则 2 趟；先水平后垂直，边界 clamp 复制）。
 * 原点 (ox,oy) 必须是 -pad：mask 像素 m 对应屏幕 (x-pad+2m)。 */
static void utk_mask_build(uint8_t* m, int mw, int mh, int ox, int oy, int w, int h, int r, int blur) {
    if (r < 0) r = 0;
    if (r > UTK_COV_MAX_R) r = UTK_COV_MAX_R;
    uint8_t tab[UTK_COV_MAX_R * UTK_COV_MAX_R];
    const uint8_t* tp = 0;
    if (r > 0) { utk_cov_build(tab, r); tp = tab; }
    for (int my = 0; my < mh; my++) {
        for (int mx = 0; mx < mw; mx++) {
            int cov = 0;
            for (int q = 0; q < 4; q++) {
                const int fx = ox + mx * 2 + (q & 1);            /* 全分辨率坐标（块内偏移 0/1） */
                const int fy = oy + my * 2 + ((q >> 1) & 1);
                if (fx < 0 || fy < 0 || fx >= w || fy >= h) continue;
                cov += utk_cov_px(tp, r, w, h, fx, fy);
            }
            m[(int64_t)my * mw + mx] = (uint8_t)(cov / 4);
        }
    }
    const int radius = (blur / 2) / 2;                   /* ds=2 + 两趟 */
    if (radius <= 0) return;
    const int npass = (blur >= 16) ? 3 : 2;
    for (int pass = 0; pass < npass; pass++) {
        utk_box_blur_h(m, mw, mh, radius);
        utk_box_blur_v(m, mw, mh, radius);
    }
}
/* 把半分辨率 mask 按 2x2 块铺到画布（kernel/gfx64.cpp:396-428 的 mask_blit64）：
 *   ma = div255(row[mx]*a)，ma<=2 不落笔（极浅阴影省带宽）；与画布求交。 */
static void utk_mask_blit(const uint8_t* m, int mw, int mh, int mx0, int my0, int a, uint32_t col) {
    if (!m || a <= 0 || !g_px) return;
    const int cx = 0, cy = g_ymin, cw = g_w, ch = g_h - g_ymin;
    if (cw <= 0 || ch <= 0) return;
    int my1 = (cy - my0 + 1) / 2, my2 = (cy + ch - my0 + 1) / 2;
    if (my1 < 0) my1 = 0;
    if (my2 > mh) my2 = mh;
    for (int my = my1; my < my2; my++) {
        int sy = my0 + my * 2;
        int hgt = 2;
        if (sy < cy) { hgt -= (cy - sy); sy = cy; }
        if (sy + hgt > cy + ch) hgt = cy + ch - sy;
        if (hgt <= 0) continue;
        const uint8_t* row = m + (int64_t)my * mw;
        int mx1 = (cx - mx0 + 1) / 2, mx2 = (cx + cw - mx0 + 1) / 2;
        if (mx1 < 0) mx1 = 0;
        if (mx2 > mw) mx2 = mw;
        for (int mx = mx1; mx < mx2; mx++) {
            const int ma = utk_div255(row[mx] * a);
            if (ma <= 2) continue;                       /* 极浅的阴影不落笔（也省带宽） */
            int sx = mx0 + mx * 2;
            int wid = 2;
            if (sx < cx) { wid -= (cx - sx); sx = cx; }
            if (sx + wid > cx + cw) wid = cx + cw - sx;
            if (wid <= 0) continue;
            for (int i = 0; i < hgt; i++) {
                uint32_t* r = g_px + (int64_t)(sy + i) * g_w;
                for (int j = 0; j < wid; j++) r[sx + j] = utk_blend(r[sx + j], col, ma);
            }
        }
    }
}
#endif /* EXPLORER_P2_CHANNEL */

void utk_shadow(int x, int y, int w, int h, int r, const struct UtkTokens* t) {
#if !EXPLORER_P2_CHANNEL
    /* 关：不打阴影 */
    (void)x; (void)y; (void)w; (void)h; (void)r; (void)t;
#else
    if (!g_px || w <= 0 || h <= 0) return;
    const struct UtkTokens* tk = t ? t : utk_theme();
    if (r < 0) r = 0;
    if (r > UTK_COV_MAX_R) r = UTK_COV_MAX_R;
    /* mask 缓冲在**栈**上（用户栈 252 KiB，22528 B 安全）；nw*nh 超上限的那一层直接跳过 */
    uint8_t m[UTK_SH_MASK_MAX];
    const int pad_n = UTK_SH_N_BLUR * 2 + 2;         /* 10 */
    const int pad_f = UTK_SH_F_BLUR * 2 + 2;         /* 66 */
    /* 先远层（SH_F：0/12/32，a=31，t->shadow_far） */
    {
        const int box = w + pad_f * 2, boxy = h + pad_f * 2;
        const int nw = (box + 1) / 2, nh = (boxy + 1) / 2;
        if (nw > 0 && nh > 0 && (int64_t)nw * nh <= UTK_SH_MASK_MAX) {
            utk_mask_build(m, nw, nh, -pad_f, -pad_f, w, h, r, UTK_SH_F_BLUR);
            utk_mask_blit(m, nw, nh, x - pad_f, y - pad_f + UTK_SH_F_DY, UTK_SH_F_A, tk->shadow_far);
        }
    }
    /* 后近层（SH_N：0/2/4，a=20，t->shadow_near） */
    {
        const int box = w + pad_n * 2, boxy = h + pad_n * 2;
        const int nw = (box + 1) / 2, nh = (boxy + 1) / 2;
        if (nw > 0 && nh > 0 && (int64_t)nw * nh <= UTK_SH_MASK_MAX) {
            utk_mask_build(m, nw, nh, -pad_n, -pad_n, w, h, r, UTK_SH_N_BLUR);
            utk_mask_blit(m, nw, nh, x - pad_n, y - pad_n + UTK_SH_N_DY, UTK_SH_N_A, tk->shadow_near);
        }
    }
#endif
}

/* ==================== 7) 上下圆角可不同（mixed）与弹层 ==================== */
/* 牛顿迭代整数开方（kernel/startmenu64.cpp:133-138 p2_isqrt64） */
static int utk_isqrt(int64_t v) {
    if (v <= 0) return 0;
    int64_t x = v, y = (x + 1) / 2;
    while (y < x) { x = y; y = (x + v / x) / 2; }
    return (int)x;
}
#if EXPLORER_P2_CHANNEL
/* 圆角覆盖率（8.8 定点）：kernel/startmenu64.cpp:140-148 corner_cov64，1px 抗锯齿 */
static int utk_corner_cov(int px8, int py8, int cx8, int cy8, int r) {
    if (r <= 0) return 255;
    const int dx = px8 - cx8, dy = py8 - cy8;
    const int d8 = utk_isqrt((int64_t)dx * dx + (int64_t)dy * dy);
    int cov = r * 256 - d8 + 128;
    if (cov <= 0) return 0;
    if (cov >= 256) return 255;
    return cov;
}
/* 混合圆角（上 rt / 下 rb）矩形在像素 (i,j) 的覆盖率：kernel/startmenu64.cpp:150-167 mixed_cov64 */
static int utk_mixed_cov(int i, int j, int w, int h, int rt, int rb) {
    const int x8 = i * 256 + 128, y8 = j * 256 + 128;
    if (rt > w / 2) rt = w / 2;
    if (rb > w / 2) rb = w / 2;
    if (rt > h / 2) rt = h / 2;
    if (rb > h / 2) rb = h / 2;
    if (j < rt) {
        if (i < rt)      return utk_corner_cov(x8, y8, rt * 256, rt * 256, rt);
        if (i >= w - rt) return utk_corner_cov(x8, y8, (w - rt) * 256, rt * 256, rt);
        return 255;
    }
    if (j >= h - rb) {
        if (i < rb)      return utk_corner_cov(x8, y8, rb * 256, (h - rb) * 256, rb);
        if (i >= w - rb) return utk_corner_cov(x8, y8, (w - rb) * 256, (h - rb) * 256, rb);
        return 255;
    }
    return 255;
}
#endif /* EXPLORER_P2_CHANNEL */

void utk_fill_mixed(int x, int y, int w, int h, int rt, int rb, uint32_t c, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：平填（无圆角） */
    (void)rt; (void)rb; (void)a;
    utk_fill(x, y, w, h, c);
#else
    /* 照内核 p2 工具箱的 fill_mixed（kernel/startmenu64.cpp:186-195）：cov → blend(c, a*cov/255)（/255 口径） */
    if (!g_px || w <= 0 || h <= 0 || a <= 0) return;
    int i0, j0, i1, j1;
    utk_loop_box(x, y, w, h, &i0, &j0, &i1, &j1);
    for (int j = j0; j < j1; j++)
        for (int i = i0; i < i1; i++) {
            const int cov = utk_mixed_cov(i, j, w, h, rt, rb);
            if (cov <= 0) continue;
            utk_put_blend(x + i, y + j, c, a * cov / 255);
        }
#endif
}

void utk_stroke_mixed(int x, int y, int w, int h, int rt, int rb, uint32_t c, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：空操作（弹层描边整条撤掉） */
    (void)x; (void)y; (void)w; (void)h; (void)rt; (void)rb; (void)c; (void)a;
#else
    /* 照内核 p2 工具箱的 stroke_mixed（kernel/startmenu64.cpp:218-231）：外覆盖率 - 内覆盖率 = 1px 边 */
    if (!g_px || w <= 2 || h <= 2 || a <= 0) return;
    int i0, j0, i1, j1;
    utk_loop_box(x, y, w, h, &i0, &j0, &i1, &j1);
    for (int j = j0; j < j1; j++)
        for (int i = i0; i < i1; i++) {
            const int outer = utk_mixed_cov(i, j, w, h, rt, rb);
            if (outer <= 0) continue;
            const int inner = utk_mixed_cov(i - 1, j - 1, w - 2, h - 2,
                                            rt > 0 ? rt - 1 : 0, rb > 0 ? rb - 1 : 0);
            const int edge = outer - inner;
            if (edge <= 0) continue;
            utk_put_blend(x + i, y + j, c, a * edge / 255);
        }
#endif
}

void utk_popup(int x, int y, int w, int h, int rt, int rb, const struct UtkTokens* t, uint32_t tint, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：只做平填 —— rect 内每像素 dst = p2_blend(dst, tint, a)（无圆角、无描边、无阴影、无高光） */
    (void)rt; (void)rb; (void)t;
    if (!g_px || w <= 0 || h <= 0) return;
    int i0, j0, i1, j1;
    utk_loop_box(x, y, w, h, &i0, &j0, &i1, &j1);
    for (int j = j0; j < j1; j++) {
        uint32_t* row = g_px + (int64_t)(y + j) * g_w;
        for (int i = i0; i < i1; i++) row[x + i] = utk_p2_blend(row[x + i], tint, a);
    }
#else
    /* 照内核 p2 工具箱的 popup（kernel/startmenu64.cpp:238-246）：四条顺序一个不改 */
    if (!g_px || w <= 0 || h <= 0) return;
    const struct UtkTokens* tk = t ? t : utk_theme();
    /* ① 双层浅阴影（**只用 rt**，忽略 rb） */
    utk_shadow(x, y, w, h, rt, tk);
    /* ② 亚克力底（如实边界）：ring3 拿不到壁纸面、也不做整屏模糊 →
     *    底色直接取「画布当前像素」：glass = p2_blend(dst, tint, a)，再按 cov 混回（/255 口径）。 */
    int i0, j0, i1, j1;
    utk_loop_box(x, y, w, h, &i0, &j0, &i1, &j1);
    for (int j = j0; j < j1; j++)
        for (int i = i0; i < i1; i++) {
            const int cov = utk_mixed_cov(i, j, w, h, rt, rb);
            if (cov <= 0) continue;
            uint32_t* p = g_px + (int64_t)(y + j) * g_w + (x + i);
            const uint32_t glass = utk_p2_blend(*p, tint, a);
            *p = utk_blend(*p, glass, cov);
        }
    /* ③ 1px 半透明白高光边（UTK_A_EDGE） */
    utk_stroke_mixed(x, y, w, h, rt, rb, 0xFFFFFFu, UTK_A_EDGE);
    /* ④ 暗色主题：顶边内高光（UTK_A_HIGHLIGHT） */
    if (tk->dark)
        for (int i = rt; i < w - rt; i++) utk_put_blend(x + i, y + 1, tk->highlight, UTK_A_HIGHLIGHT);
#endif
}

/* ==================== 8) 线性图元（kernel/startmenu64.cpp:249-302） ==================== */
/* 点到线段距离铺 1px 覆盖，粗度 = thick（端点圆润）。覆盖率 × alpha 用 a*cov/256（不是 /255）。 */
void utk_line(int x0, int y0, int x1, int y1, int thick, uint32_t c, int a) {
    if (!g_px) return;
    if (thick < 1) thick = 1;
    const int half = thick / 2;
    const int bx0 = x0 < x1 ? x0 : x1, bx1 = x0 < x1 ? x1 : x0;
    const int by0 = y0 < y1 ? y0 : y1, by1 = y0 < y1 ? y1 : y0;
    const int dx = x1 - x0, dy = y1 - y0;
    const int64_t len2 = (int64_t)dx * dx + (int64_t)dy * dy;
    for (int py = by0 - half - 2; py <= by1 + half + 2; py++) {
        for (int px = bx0 - half - 2; px <= bx1 + half + 2; px++) {
            int64_t t = 0;                           /* len2==0 → 按点处理（t=0），防除零 */
            if (len2 > 0) {
                t = ((int64_t)(px - x0) * dx + (int64_t)(py - y0) * dy) * 256 / len2;
                if (t < 0) t = 0;
                if (t > 256) t = 256;
            }
            const int qx = x0 + (int)(t * dx / 256);
            const int qy = y0 + (int)(t * dy / 256);
            const int ddx = px - qx, ddy = py - qy;
            const int d8 = utk_isqrt(((int64_t)ddx * ddx + (int64_t)ddy * ddy) * 256);
            const int rr8 = thick * 128;             /* 半径 = thick/2（8.8 定点），圆端点 */
            int cov = rr8 - d8 + 128;
            if (cov <= 0) continue;
            if (cov > 256) cov = 256;
            utk_put_blend(px, py, c, a * cov / 256);
        }
    }
}
void utk_ring(int cx, int cy, int r, int thick, uint32_t c, int a) {
    if (!g_px) return;
    if (thick < 1) thick = 1;
    const int o = r + thick / 2 + 2;
    for (int j = -o; j <= o; j++)
        for (int i = -o; i <= o; i++) {
            const int d8 = utk_isqrt(((int64_t)i * i + (int64_t)j * j) * 256);
            int diff = d8 - r * 256;
            if (diff < 0) diff = -diff;
            int cov = thick * 128 - diff + 128;      /* 环 |d-r| <= thick/2（带 1px AA） */
            if (cov <= 0) continue;
            if (cov > 256) cov = 256;
            utk_put_blend(cx + i, cy + j, c, a * cov / 256);
        }
}
void utk_fill_circle(int cx, int cy, int r, uint32_t c, int a) {
    if (!g_px) return;
    for (int j = -r - 1; j <= r + 1; j++)
        for (int i = -r - 1; i <= r + 1; i++) {
            const int d8 = utk_isqrt(((int64_t)i * i + (int64_t)j * j) * 256);
            int cov = r * 256 - d8 + 128;
            if (cov <= 0) continue;
            if (cov > 256) cov = 256;
            utk_put_blend(cx + i, cy + j, c, a * cov / 256);
        }
}

#if EXPLORER_P2_CHANNEL
/* ---- 整数三角（kernel/startmenu64.cpp:83-97）：cos*1024 表 0..90°，无浮点、无 libm ---- */
static const int16_t kCos1024[91] = {
    1024, 1024, 1023, 1022, 1021, 1020, 1018, 1017, 1014, 1011, 1008, 1005, 1002,  998,  994,  989,
     984,  979,  973,  968,  962,  956,  949,  943,  936,  928,  920,  913,  904,  896,  887,  878,
     868,  859,  849,  839,  828,  818,  807,  796,  785,  773,  761,  749,  737,  724,  711,  698,
     685,  672,  658,  644,  630,  616,  602,  587,  573,  558,  543,  528,  512,  496,  481,  465,
     449,  433,  417,  401,  384,  368,  351,  334,  317,  300,  283,  265,  248,  231,  214,  196,
     179,  162,  145,  127,  110,   93,   76,   59,   42,   25,    0
};
static int utk_cos(int deg) {
    int d = ((deg % 360) + 360) % 360;
    if (d > 180) d = 360 - d;
    if (d > 90) d = 180 - d;
    return kCos1024[d];
}
static int utk_sin(int deg) { return utk_cos(90 - deg); }

/* 椭圆（kernel/startmenu64.cpp:303-314）：96 步参数采样 + 圆点描边 */
static void utk_ellipse(int cx, int cy, int rx, int ry, int thick, uint32_t c, int a) {
    const int steps = 96;
    int ppx = 0, ppy = 0;
    for (int s = 0; s <= steps; s++) {
        const int ang = s * 360 / steps;
        const int nx = cx + utk_cos(ang) * rx / 1024;
        const int ny = cy + utk_sin(ang) * ry / 1024;
        if (s > 0) utk_line(ppx, ppy, nx, ny, thick, c, a);
        ppx = nx; ppy = ny;
    }
}
/* 圆弧（kernel/startmenu64.cpp:315-329）：0° = 右、顺时针（y 向下）；steps = clamp(|deg1-deg0|,2,96) */
static void utk_arc(int cx, int cy, int r, int deg0, int deg1, int thick, uint32_t c, int a) {
    const int span = deg1 - deg0;
    int steps = span < 0 ? -span : span;
    if (steps < 2) steps = 2;
    if (steps > 96) steps = 96;
    int ppx = 0, ppy = 0;
    for (int s = 0; s <= steps; s++) {
        const int ang = deg0 + span * s / steps;
        const int nx = cx + utk_cos(ang) * r / 1024;
        const int ny = cy + utk_sin(ang) * r / 1024;
        if (s > 0) utk_line(ppx, ppy, nx, ny, thick, c, a);
        ppx = nx; ppy = ny;
    }
}
#endif /* EXPLORER_P2_CHANNEL */

/* ==================== 9) 文字（user/apps/recycle.c:171-253 的 rc_* 文字段改名） ==================== */
/* 静态缓冲**别放大**（BSS 省着用）：覆盖率 256×24 = 6144 B + 请求 240 B。 */
#define UTK_COV_W 256
#define UTK_RAST_H 24
#define UTK_IN_MAX 180
static unsigned char g_cov_buf[UTK_COV_W * UTK_RAST_H];
static struct v64_text_req g_req;

static int utk_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static int utk_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
/* 单块光栅化：填 g_req（stride=UTK_COV_W、out_w=box、out_h=24、flags=0）→ ABI 34 拿宽度 */
static int utk_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > UTK_IN_MAX) k = UTK_IN_MAX;
    if (box > UTK_COV_W) box = UTK_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = UTK_COV_W;
    g_req.out_w = box;
    g_req.out_h = UTK_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov_buf;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
int utk_line_h(void) { return 20; }                 /* em16 + 4，与内核 font_line_height() 默认一致 */
int utk_text_w(const char* s) {
    if (!s) return 0;
    /* 逐码点量宽：单字形最多 16px（CJK），永远触不到 rq.out_w=256 的上限；
     * ★ 第一版按 180 字节分块、拿 box=UTK_COV_W(256) 去量，一旦块内字形超过 256px
     *   内核会整字停下（font.cpp 的 "整字放不下就停"），但外层照样 off += k —— 宽串的
     *   宽度会少报（>256px 的串全被算成 256）。这里改成按码点逐个量，任何长度都准。 */
    const int n = utk_slen(s);
    int off = 0, total = 0;
    while (off < n) {
        int st = utk_u8_step(s, off);
        if (st < 1) st = 1;
        if (off + st > n) st = n - off;              /* 串尾残字节：只读到 NUL 为止，不越界 */
        const int w = utk_raster_chunk(s + off, st, UTK_COV_W);
        if (w > 0) total += w;
        off += st;
    }
    return total;
}
int utk_text(int x, int y, const char* s, uint32_t c) {
    if (!s || !g_px || y < g_ymin) return 0;
    if (x < 0) x = 0;
    int maxw = g_w - x;
    const int n = utk_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < UTK_IN_MAX) {
            const int st = utk_u8_step(s, off + k);
            if (k + st > UTK_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = utk_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < UTK_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < g_ymin || dy >= g_h) continue;
            const unsigned char* rw = g_cov_buf + ry * UTK_COV_W;
            uint32_t* dr = g_px + (int64_t)dy * g_w;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= g_w) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = utk_blend(dr[dx], c, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}

/* ==================== 10) 图标（kernel/startmenu64.cpp:344-461 的回落矢量几何） ==================== */
#if EXPLORER_P2_CHANNEL
static void utk_ic_globe(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s / 2;
    utk_ring(cx, cy, r, lw, c, a);
    utk_ellipse(cx, cy, r / 2, r, lw, c, a);                         /* 经线 */
    utk_line(cx - r, cy, cx + r, cy, lw, c, a);                      /* 赤道 */
    utk_line(cx - r * 4 / 5, cy - r / 2, cx + r * 4 / 5, cy - r / 2, lw, c, a);
    utk_line(cx - r * 4 / 5, cy + r / 2, cx + r * 4 / 5, cy + r / 2, lw, c, a);
}
static void utk_ic_ethernet(int x, int y, int s, uint32_t c, int a, int lw) {
    /* RJ45 插头（极简线条）：插头体 + 上方线缆 + 3 根引脚 */
    const int w = s * 3 / 5, h = s * 2 / 5;
    const int bx = x + (s - w) / 2, by = y + (s - h) / 2 + 1;
    utk_stroke_mixed(bx, by, w, h, 2, 2, c, a);
    utk_line(bx + w / 2, by, bx + w / 2, by - s / 6, lw, c, a);      /* 线缆 */
    for (int i = 0; i < 3; i++) {
        const int px = bx + w / 4 + i * (w / 4);
        utk_line(px, by + h - 1, px, by + h / 2, 1, c, a);
    }
}
static void utk_ic_wifi(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s / 2;
    for (int i = 0; i < 3; i++)
        utk_arc(cx, cy + r - 1, r - i * (r / 3), 225, 315, lw, c, a);
    utk_fill_circle(cx, cy + r - 1, lw, c, a);
}
static void utk_ic_sound(int x, int y, int s, uint32_t c, int a, int lw, int muted) {
    const int cy = y + s / 2;
    const int wx = x + s / 6, ww = s / 5, wh = s / 3;
    utk_fill_mixed(wx, cy - wh / 2, ww, wh, 1, 1, c, a);              /* 音箱体 */
    /* 喇叭锥（两条斜线 + 右边线画成梯形轮廓） */
    utk_line(wx + ww, cy - wh / 2, wx + ww + s / 4, cy - s / 3, lw, c, a);
    utk_line(wx + ww, cy + wh / 2, wx + ww + s / 4, cy + s / 3, lw, c, a);
    utk_line(wx + ww + s / 4, cy - s / 3, wx + ww + s / 4, cy + s / 3, lw, c, a);
    if (muted) {
        const int mx = x + s * 3 / 4;
        utk_line(mx - s / 6, cy - s / 6, x + s, cy + s / 6, lw, c, a);
        utk_line(mx - s / 6, cy + s / 6, x + s, cy - s / 6, lw, c, a);
    } else {
        utk_arc(x + s / 2 + s / 8, cy, s / 3, 300, 60, lw, c, a);
        utk_arc(x + s / 2 + s / 8, cy, s / 2 - 1, 300, 60, lw, c, a);
    }
}
static void utk_ic_bell(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s * 2 / 5;
    utk_arc(cx, cy, r, 180, 360, lw, c, a);                           /* 钟形上半圆 */
    utk_line(cx - r, cy, cx - r, cy + s / 6, lw, c, a);               /* 两侧竖边 */
    utk_line(cx + r, cy, cx + r, cy + s / 6, lw, c, a);
    utk_line(cx - r, cy + s / 6, cx + r, cy + s / 6, lw, c, a);       /* 钟口 */
    utk_line(cx, cy + s / 6, cx, cy + s / 4, lw, c, a);               /* 钟舌 */
    utk_line(cx - s / 8, cy - r, cx + s / 8, cy - r, lw, c, a);       /* 顶提手 */
}
static void utk_ic_search(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s * 2 / 5;
    utk_ring(cx - s / 10, cy - s / 10, r, lw, c, a);
    utk_line(cx - s / 10 + r * 3 / 4, cy - s / 10 + r * 3 / 4, cx + s / 2 - 1, cy + s / 2 - 1, lw, c, a);
}
static void utk_ic_close(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s / 3;
    utk_line(cx - r, cy - r, cx + r, cy + r, lw, c, a);
    utk_line(cx - r, cy + r, cx + r, cy - r, lw, c, a);
}
static void utk_ic_power(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s * 2 / 5;
    utk_arc(cx, cy + 1, r, 300, 240, lw, c, a);
    utk_line(cx, cy - r - 1, cx, cy, lw, c, a);
}
static void utk_ic_gear(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s / 4;
    utk_ring(cx, cy, r, lw, c, a);
    for (int i = 0; i < 8; i++) {
        const int ang = i * 45;                                      /* 8 个齿：整数三角，无浮点 */
        const int ox = utk_cos(ang), oy = utk_sin(ang);
        utk_line(cx + ox * r / 1024, cy + oy * r / 1024,
                 cx + ox * (s / 2) / 1024, cy + oy * (s / 2) / 1024, lw, c, a);
    }
}
static void utk_ic_lock(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int bw = s * 2 / 3, bh = s * 2 / 5;
    utk_stroke_mixed(cx - bw / 2, cy, bw, bh, 2, 2, c, a);
    utk_arc(cx, cy, s / 4, 180, 360, lw, c, a);
    utk_fill_circle(cx, cy + bh / 2, 1 + lw / 2, c, a);
}
static void utk_ic_reboot(int cx, int cy, int s, uint32_t c, int a, int lw) {
    const int r = s * 2 / 5;
    utk_arc(cx, cy, r, 300, 200, lw, c, a);
    utk_line(cx + r * 3 / 4, cy - r * 3 / 4, cx + r * 9 / 10, cy - r / 3, lw, c, a);
    utk_line(cx + r * 3 / 4, cy - r * 3 / 4, cx + r / 3, cy - r * 9 / 10, lw, c, a);
}
static void utk_ic_chev(int cx, int cy, int s, uint32_t c, int a, int lw, int right) {
    const int w = s / 4, h = s / 3;
    if (right) {
        utk_line(cx - w / 2, cy - h, cx + w / 2, cy, lw, c, a);
        utk_line(cx + w / 2, cy, cx - w / 2, cy + h, lw, c, a);
    } else {
        utk_line(cx + w / 2, cy - h, cx - w / 2, cy, lw, c, a);
        utk_line(cx - w / 2, cy, cx + w / 2, cy + h, lw, c, a);
    }
}
static void utk_ic_person(int cx, int cy, int s, uint32_t c, int a, int lw) {
    utk_ring(cx, cy - s / 5, s / 5, lw, c, a);
    utk_arc(cx, cy + s / 2, s / 2 - 1, 200, 340, lw, c, a);
}
static void utk_ic_usb(int x, int y, int s, uint32_t c, int a, int lw) {
    const int cy = y + s / 2;
    utk_stroke_mixed(x + s / 4, cy - s / 4, s / 2, s / 2, 2, 2, c, a);
    utk_line(x + s / 4 + s / 4, cy - s / 4, x + s / 4 + s / 4, cy - s / 3, lw, c, a);
    utk_fill_circle(x + s / 4 + s / 4, cy - s / 3 - 1, lw, c, a);
}
static void utk_ic_monitor(int x, int y, int s, uint32_t c, int a, int lw) {
    const int w = s - 2, h = s * 2 / 3;
    utk_stroke_mixed(x + 1, y, w, h, 2, 2, c, a);
    utk_line(x + s / 2, y + h, x + s / 2, y + h + s / 8, lw, c, a);
    utk_line(x + s / 4, y + h + s / 8, x + s * 3 / 4, y + h + s / 8, lw, c, a);
}
static void utk_ic_check(int cx, int cy, int s, uint32_t c, int a, int lw) {
    utk_line(cx - s / 3, cy, cx - s / 10, cy + s / 4, lw, c, a);
    utk_line(cx - s / 10, cy + s / 4, cx + s / 3, cy - s / 4, lw, c, a);
}
#endif /* EXPLORER_P2_CHANNEL */

void utk_icon(int kind, int x, int y, int size, uint32_t c, int a) {
#if !EXPLORER_P2_CHANNEL
    /* 关：图标 → 实心方块占位 */
    (void)kind; (void)a;
    utk_fill(x, y, size, size, c);
#else
    const int lw = UTK_SM_ICON_LINE;
    const int cx = x + size / 2, cy = y + size / 2;
    /* kind 号 = kernel/icons64.h 的 ICON64_K_*（不重排；20/64..74/0/越界 → 什么都不画） */
    switch (kind) {
        case 1:  utk_ic_globe(cx, cy, size, c, a, lw); break;            /* GLOBE */
        case 2:  utk_ic_ethernet(x, y, size, c, a, lw); break;           /* ETHERNET */
        case 3:  utk_ic_wifi(cx, cy, size, c, a, lw); break;             /* WIFI */
        case 4:  utk_ic_sound(x, y, size, c, a, lw, 0); break;           /* VOLUME */
        case 5:  utk_ic_sound(x, y, size, c, a, lw, 1); break;           /* VOLUME_MUTE */
        case 6:  utk_ic_bell(cx, cy, size, c, a, lw); break;             /* BELL */
        case 7:  utk_ic_search(cx, cy, size, c, a, lw); break;           /* SEARCH */
        case 8:  utk_ic_close(cx, cy, size, c, a, lw); break;            /* CLOSE */
        case 9:  utk_ic_power(cx, cy, size, c, a, lw); break;            /* POWER */
        case 10: utk_ic_gear(cx, cy, size, c, a, lw); break;             /* GEAR */
        case 11: utk_ic_lock(cx, cy, size, c, a, lw); break;             /* LOCK */
        case 12: utk_ic_reboot(cx, cy, size, c, a, lw); break;           /* REBOOT */
        case 13: utk_ic_chev(cx, cy, size, c, a, lw, 0); break;          /* CHEV_L */
        case 14: utk_ic_chev(cx, cy, size, c, a, lw, 1); break;          /* CHEV_R */
        case 15:                                                          /* PLUS：两条正交线 */
            utk_line(cx - size / 4, cy, cx + size / 4, cy, lw, c, a);
            utk_line(cx, cy - size / 4, cx, cy + size / 4, lw, c, a);
            break;
        case 16: utk_ic_person(cx, cy, size, c, a, lw); break;           /* PERSON */
        case 17: utk_ic_usb(x, y, size, c, a, lw); break;                /* USB */
        case 18: utk_ic_monitor(x, y, size, c, a, lw); break;            /* MONITOR */
        case 19: utk_ic_check(cx, cy, size, c, a, lw); break;            /* CHECK */
        case 21: {                                                        /* CHEV_UP（★ 本批补：内核回落矢量里没有） */
            /* kernel/startmenu64.cpp 的 icon_chev64 只有左右两个方向；上箭头按**同一把尺子**
             * 把 right 形状旋转 −90°（x/y 互换）：w = s/4（原竖向半宽）→ 现在横向，
             * h = s/3（原横向半高）→ 现在纵向；顶点在 (cx, cy - w/2)。 */
            const int w = size / 4, h = size / 3;
            utk_line(cx - h, cy + w / 2, cx, cy - w / 2, lw, c, a);
            utk_line(cx, cy - w / 2, cx + h, cy + w / 2, lw, c, a);
            break;
        }
        default: break;                                                   /* 20 BATTERY / 64..74 应用图标 / 越界 → 不画 */
    }
#endif
}

/* ==================== 11) 双语串表（kernel/gui64.cpp:820 gui64_tr 同式） ==================== */
/* 与 gui64_tr 同式：没有翻译查找表 —— 调用点**同时给 en/zh 两个字面量**，
 * 全局 bool 选一个返回（en / zh）。开关关掉（EXPLORER_P2_CHANNEL==0）→ 永远 en。 */
static int g_utk_lang_zh = 1;
int  utk_lang_zh(void) { return (EXPLORER_P2_CHANNEL && g_utk_lang_zh) ? 1 : 0; }
const char* utk_tr(const char* en, const char* zh) { return utk_lang_zh() ? zh : en; }
void utk_lang_set(int zh) { g_utk_lang_zh = zh ? 1 : 0; }
