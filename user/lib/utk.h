/* user/lib/utk.h —— v0.14.2 第三十七批 P2：用户态 GUI 工具箱（User ToolKit）公共接口
 *
 * 这是什么：内核 kernel/gfx64.cpp + kernel/startmenu64.cpp 的 **p2 UI 工具箱**在 ring3 的重写样板。
 *   ring3 进程（/lib/wm.elf 合成器、/bin 下的各应用）各拿一块自己的 XRGB8888 画布，
 *   用本工具箱的静态接口画圆角卡片 / 描边 / 双层浅阴影 / 混合圆角弹层 / 线性图标 / 文字。
 *   所有几何、透明度、阴影、混合口径都与内核逐式同源（注释里标了对应内核行号），
 *   这样"内核画的一帧"与"用户态画的一帧"肉眼与验收都一致。
 *
 * 像素约定（★ 踩了整窗不可见）：用户态画布的**顶字节 = alpha** —— user/wm/wm.c 的合成器
 *   把 `v >> 24` 当 alpha（0xFF 直接抄、0x00 整块跳过）。所以 utk.c 每一次写像素都产出
 *   `0xFFRRGGBB`（内核 gfx64 写 `0x00RRGGBB` 是因为内核 fb 不透明，**别照抄顶字节**）。
 *
 * 前缀：全新代码一律 `utk_`（内核侧 p2 工具箱的旧前缀已被占用，两边互不混用）。
 * 反向对照开关：user/lib/p2_64.h 的 EXPLORER_P2_CHANNEL（1 = 工具箱打开；0 = 逐项退化成老画法）。
 *
 * 外部依赖只有一个 freestanding 头：<stdint.h>（user/lib/stdint.h）+ "wl.h"（ABI 34 wl_text_raster）。
 * 不用 libc 的 memcpy/memset/strlen —— utk.c 自己写小循环。 */
#ifndef VIMTU64_UTK_H
#define VIMTU64_UTK_H
#include <stdint.h>
#include "p2_64.h"

/* ---- 主题令牌（与 kernel/theme64.h:85-134 的 Theme64Tokens 同序同值） ----
 * 字段顺序逐字对齐 Theme64Tokens（name, dark, 然后 34 个 uint32），
 * 数值由 kernel/theme64.cpp 的 kThemes[7] 脚本生成（7 套：white/dark/bluegrad/
 * pinkgrad/pinkgreen/pinkpurple/purplegrad），颜色已是 0xFFRRGGBB 形式（rgb() 宏展开）。 */
struct UtkTokens {
    const char* name; int dark;
    uint32_t win_frame, title_bg, title_bg_ina, title_txt, client_bg, text, text_dim,
             accent, accent2, sel_bg, sel_border, icon_txt, sel_fill, sel_edge,
             dock_bg, dock_border, dock_txt, dock_dot, dock_bar, dock_hover_bg,
             btn_bg, btn_bg_hover, btn_close, btn_close_hover, btn_glyph,
             wall_a, wall_b, wall_blob, grad_a, grad_b, desktop_base,
             shadow_near, shadow_far, highlight;
};
/* 主题查询/切换（对应 kernel/theme64.cpp:283-286 的 theme_of / theme64_tokens64 / theme64_id64）：
 *   utk_theme_by_id(id)：非法 id（<0 或 >6）回落 0（white）；utk_theme() 返回当前（出厂 0）；
 *   utk_theme_set_id(id) 设当前（非法回落 0）。**不读 config64、不打点**（ring3 自己的状态）。 */
const struct UtkTokens* utk_theme(void);
const struct UtkTokens* utk_theme_by_id(int id);
void utk_theme_set_id(int id);

/* 常量（与 kernel/theme64.h 同值） */
#define UTK_R_WINDOW 14         /* THEME64_R_WINDOW：窗口 12–16 → 14 */
#define UTK_R_CARD 12           /* THEME64_R_CARD：卡片 12 */
#define UTK_R_BUTTON 9          /* THEME64_R_BUTTON：按钮 8–10 → 9 */
#define UTK_R_ICON 10           /* THEME64_R_ICON：图标圆角正方形 10 */
#define UTK_A_CARD 204          /* THEME64_A_CARD：0.80 → 204 */
#define UTK_A_BORDER 110        /* THEME64_A_BORDER：1px 玻璃边框 */
#define UTK_A_HIGHLIGHT 38      /* THEME64_A_HIGHLIGHT：暗色主题内高光 */
#define UTK_A_EDGE 90           /* THEME64_A_EDGE：1px 半透明白高光边 */
#define UTK_A_POP 232           /* THEME64_A_POP：弹窗主体不透明度（浅色） */
#define UTK_A_POP_DARK 190      /* THEME64_A_POP_DARK：暗色深灰亚克力 */
#define UTK_POP_R 14            /* THEME64_POP_R：弹窗圆角 12–16 */
#define UTK_POP_R_SMALL 10      /* THEME64_POP_R_SMALL */
#define UTK_SH_N_DY 2           /* THEME64_SH_N_DY：近层偏移 y */
#define UTK_SH_N_BLUR 4         /* THEME64_SH_N_BLUR：近层模糊 */
#define UTK_SH_N_A 20           /* THEME64_SH_N_A：近层 alpha = 0.08*255 */
#define UTK_SH_F_DY 12          /* THEME64_SH_F_DY：远层偏移 y */
#define UTK_SH_F_BLUR 32        /* THEME64_SH_F_BLUR：远层模糊 */
#define UTK_SH_F_A 31           /* THEME64_SH_F_A：远层 alpha = 0.12*255 */
#define UTK_SM_ICON_LINE 2      /* THEME64_SM_ICON_LINE：线性图标线宽 */
#define UTK_SH_MASK_MAX 22528   /* 阴影 mask 栈上上限（半分辨率 mask 字节数）。★ 偏差：nw*nh 超限的那一层静默跳过
                                   （约 >250px 宽的矩形远层会丢阴影，近层仍画）；内核是堆分配无上限。样板 180x104 / 220x100 都在限内 */

/* 画布：px = 0xFFRRGGBB 的 XRGB8888 缓冲，stride 恒 w 像素；y_min = 不落笔的上边界（窗口装饰区 25） */
void utk_canvas(uint32_t* px, int w, int h, int y_min);
uint32_t* utk_px(void);
int utk_w(void);
int utk_h(void);

/* 平填 / 混合
 * utk_fill：整块不透明写 0xFF|(c&0xFFFFFF)（裁剪到 [0,g_w)×[y_min,g_h)）；
 *   混合口径 = kernel/gfx64.cpp:43-58 的 div255 版 blend_c64（顶字节 0xFF）。 */
void utk_fill(int x, int y, int w, int h, uint32_t c);

/* 圆角矩形（gfx64 语义）
 *   utk_fill_round   ← kernel/gfx64.cpp:125-186 fill_round_impl64（4x4 亚像素覆盖率表 cov_table64）；
 *   utk_stroke_round ← kernel/gfx64.cpp:189-229 gfx64_stroke_round64（1px，周带 + 覆盖率差 AA）；
 *   utk_shadow       ← kernel/gfx64.cpp:231-436 双层浅阴影（半分辨率 mask + 2~3 趟盒式模糊，
 *                       先远层 SH_F 后近层 SH_N；t==0 用 utk_theme()）。mask 缓冲在**栈**上（UTK_SH_MASK_MAX）。 */
void utk_fill_round(int x, int y, int w, int h, int r, uint32_t c, int a);
void utk_stroke_round(int x, int y, int w, int h, int r, uint32_t c, int a);
void utk_shadow(int x, int y, int w, int h, int r, const struct UtkTokens* t);

/* 上下圆角可不同（p2ui mixed 语义）与弹层
 *   utk_fill_mixed   ← kernel/startmenu64.cpp:186-195 的 fill_mixed；
 *   utk_stroke_mixed ← kernel/startmenu64.cpp:218-231 的 stroke_mixed；
 *   utk_popup        ← kernel/startmenu64.cpp:238-246 的 popup：
 *                       ① 双层浅阴影（只用 rt，忽略 rb）② 亚克力底（ring3 取不到壁纸面 →
 *                       底色 = 画布当前像素，不做整屏模糊）③ 1px 半透明白高光边
 *                       ④ 暗色主题顶边内高光（A_HIGHLIGHT）。 */
void utk_fill_mixed(int x, int y, int w, int h, int rt, int rb, uint32_t c, int a);
void utk_stroke_mixed(int x, int y, int w, int h, int rt, int rb, uint32_t c, int a);
void utk_popup(int x, int y, int w, int h, int rt, int rb, const struct UtkTokens* t, uint32_t tint, int a);

/* 线性图元（kernel/startmenu64.cpp:249-302 的 line/ring/fill_circle，端点圆润，
 *   覆盖率 × 图层 alpha 用 a*cov/256 —— 是 /256 不是 /255，别改） */
void utk_line(int x0, int y0, int x1, int y1, int thick, uint32_t c, int a);
void utk_ring(int cx, int cy, int r, int thick, uint32_t c, int a);
void utk_fill_circle(int cx, int cy, int r, uint32_t c, int a);

/* 文字（ABI 34 wl_text_raster：face2 等宽面、em16、行高 20、ASCII 8px / CJK 16px）
 *   utk_line_h()：行高常数 20（em16 + 4，与内核 font_line_height() 默认值一致）；
 *   utk_text_w()：只量宽（分块光栅化到静态覆盖率缓冲后丢弃）；
 *   utk_text()  ：画一串 UTF-8（8-bit 覆盖率逐像素 blend 到画布），返回总宽。 */
int utk_line_h(void);
int utk_text_w(const char* s);
int utk_text(int x, int y, const char* s, uint32_t c);

/* 图标几何（kind = kernel/icons64.h 的 kind 号：1..19 + 21；回落矢量几何）
 *   kind 与 kernel/icons64.h 的 ICON64_K_* 同号（不重排）：
 *     1 GLOBE 2 ETHERNET 3 WIFI 4 VOLUME 5 VOLUME_MUTE 6 BELL 7 SEARCH 8 CLOSE
 *     9 POWER 10 GEAR 11 LOCK 12 REBOOT 13 CHEV_L 14 CHEV_R 15 PLUS 16 PERSON
 *     17 USB 18 MONITOR 19 CHECK 21 CHEV_UP（21 是本批按 chev 旋转 −90° 补的）；
 *     其它 kind（20 BATTERY、64..74 应用图标、越界）→ 什么都不画。
 *   几何逐式照 kernel/startmenu64.cpp:344-461 的 icon_*64 回落矢量；线宽 = UTK_SM_ICON_LINE。 */
void utk_icon(int kind, int x, int y, int size, uint32_t c, int a);

/* 双语串表（gui64_tr 同式）
 * 调用点同时给 en/zh 两个字面量，全局 bool 选一个返回（kernel/gui64.cpp:820 gui64_tr）；
 * **没有翻译查找表**。utk_lang_zh()：工具箱开着且 g_lang_zh 时 1，否则 0（关掉开关 → 永远 en）。 */
const char* utk_tr(const char* en, const char* zh);
int utk_lang_zh(void);
void utk_lang_set(int zh);

#endif /* VIMTU64_UTK_H */
