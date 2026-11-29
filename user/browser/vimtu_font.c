/* user/browser/vimtu_font.c - 字形表 + 度量（见 vimtu_font.h 的"为什么"）
 *
 * 数据来自 user/wm/wm_ttf.h（构建期预光栅化的 ASCII 16px em 字模）。
 * 这里只做三件事：查表、把 pt 换算成整数倍率、解 UTF-8。
 * 不在这里画像素：绘制统一走 vimtu_canvas_text()，保证"量"和"画"用的是同一份度量。
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* netsurf/plot_style.h 用了 assert() 与 libwapcaplet，但不自带 assert.h */
#include <assert.h>

#include "utils/errors.h"
#include "netsurf/plot_style.h"
#include "vimtu_font.h"
#include "vimtu_abi.h"
#include <stdarg.h>
#include <stdio.h>   /* vsnprintf（仅用于 cjk 日志） */    /* ★ v0.12.14：34 text_raster（借内核字形给汉字） */

/* 字模数据（static const，只在本 TU 里用）。相对路径而不是改 -I：构建脚本的 INCS 不该为
 * 一个数据文件再加一条 include 路径（判据是硬要求，加路径属于改判据的邻域，能不加就不加）。 */
#include "../wm/wm_ttf.h"

/* ==================== ★ v0.12.14：非 ASCII（中文等）字形来自内核 ====================
 * 现场（用户实测）：浏览器只有构建期预烘的 ASCII 4-bit 字模，非 ASCII 一律画一条短横 ->
 *   中文页面整页都是横线（看不到一个汉字）。
 * 修法：逐个码点向内核要一张 8-bit 覆盖率位图（内核 34 号，与它自己画 UI
 *   用的是**同一份字形缓存**），在 ring3 做一份小缓存（一屏页面里汉字重复率很高）。
 * 为什么不每次都调：一页 2000 个汉字 = 2000 次系统调用，滚动时会卡。
 * 尺寸：64 槽 × (24×24 = 576 B) ≈ 37 KB BSS；命中后只做像素混合。
 * 注：缓存键只有码点（不带内核 em 尺寸）—— 浏览器不改全局字号；若以后有人让它改，
 *   记得连带清缓存（否则中文会保留旧字号的位图）。 */
#define VIMTU_CJK_SLOTS 64
#define VIMTU_CJK_W     24
#define VIMTU_CJK_H     24
struct vimtu_cjk_slot {
    uint32_t cp;
    int      w;                                  /* 实际宽（像素，0 = 上次失败） */
    unsigned char cov[VIMTU_CJK_W * VIMTU_CJK_H];
};
static struct vimtu_cjk_slot g_cjk[VIMTU_CJK_SLOTS];
static int g_cjk_next;
static struct V64TextReq g_req;
static int g_cjk_logs;

/* 最小日志：直接走 1 号系统调用写串口（与 vimtu_main.c 的 vimtu_log 同一个出口），
 * 为什么不引用 vimtu_main.c 的：那个是 static，且这里不想为一行日志加一个头文件依赖。 */
static void vimtu_font_log(const char *fmt, ...)
{
    char buf[128];
    int n = 0;
    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        (void)v64_sys(1, 1, (long)(unsigned long)buf, (long)n, 0);
    }
}                /* 系统调用请求（静态：不走堆） */

static struct vimtu_cjk_slot *cjk_slot_find(uint32_t cp)
{
    int i;
    for (i = 0; i < VIMTU_CJK_SLOTS; i++) {
        if (g_cjk[i].cp == cp && g_cjk[i].w != 0) {
            return &g_cjk[i];
        }
    }
    return NULL;
}

/* 码点 -> UTF-8（1..4 字节）；内核要的是字节串而不是码点 */
static int cjk_utf8(uint32_t cp, char *out)
{
    if (cp < 0x80u) { out[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* 取（必要时光栅化）一个非 ASCII 字形。返回 NULL = 内核也没有这个字形（画缺字块）。 */
static struct vimtu_cjk_slot *cjk_slot_get(uint32_t cp)
{
    struct vimtu_cjk_slot *s = cjk_slot_find(cp);
    int n, w;
    if (s != NULL) {
        return s;
    }
    s = &g_cjk[g_cjk_next];
    g_cjk_next = (g_cjk_next + 1) % VIMTU_CJK_SLOTS;
    s->cp = cp;
    s->w = 0;
    n = cjk_utf8(cp, g_req.in);
    g_req.in_len = (long)n;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)s->cov;
    g_req.stride = VIMTU_CJK_W;
    g_req.out_w = VIMTU_CJK_W;
    g_req.out_h = VIMTU_CJK_H;
    w = (int)v64_sys(V64_NR_TEXT_RASTER, (long)(unsigned long)&g_req, 0, 0, 0);
    /* ★ v0.12.14：前 8 次真实请求都打一行——“浏览器要了哪个码点、内核回了多宽”
     *   是中文渲染的第一手证据；宽度 <0 就是调用本身被拒（不假装有字形）。 */
    if (g_cjk_logs < 8) {
        g_cjk_logs++;
        vimtu_font_log("[BROWSER] cjk cp=0x%X len=%d w=%d\n", (unsigned)cp, n, w);
    }
    if (w <= 0) {
        return NULL;                             /* 内核也没有：画缺字块，不假装有字形 */
    }
    s->w = w;
    return s;
}

/* 字模覆盖 ASCII 32..126；其余字符走内核（上面的缓存） */
bool vimtu_font_glyph(uint32_t ucs4, struct vimtu_glyph *out)
{
    const struct WmTfGlyph *g;

    if (out == NULL) {
        return false;
    }
    if (ucs4 < (uint32_t)WM_TF_FIRST || ucs4 > (uint32_t)WM_TF_LAST) {
        /* ★ v0.12.14：非 ASCII -> 向内核要字形（汉字终于画得出来）。
         *   宽度/adv 由 vimtu_font_advance_cp 统一给，这里不另算一份。 */
        struct vimtu_cjk_slot *cs = cjk_slot_get(ucs4);
        if (cs == NULL) {
            return false;
        }
        out->w = cs->w;
        out->h = VIMTU_CJK_H;
        out->bx = 0;
        out->by = 0;
        out->adv = VIMTU_FONT_ADV * 2;
        out->alpha = cs->cov;
        out->depth = 8;
        return true;
    }

    g = &g_wm_tf[ucs4 - (uint32_t)WM_TF_FIRST];

    out->w = (int)g->w;
    out->h = (int)g->h;
    out->bx = (int)g->bx;
    out->by = (int)g->by;
    out->adv = (g->adv != 0) ? (int)g->adv : VIMTU_FONT_ADV;
    /* w/h == 0（空格）时 off 是"下一个字形的起点"，解引用它也不算错，但没必要 */
    out->alpha = (g->w != 0 && g->h != 0) ? &g_wm_tf_alpha[(int)g->off] : NULL;
    out->depth = 4;

    return true;
}

/* 字号 -> 整数倍率。
 *   fstyle->size 是 22:10 定点 pt（PLOT_STYLE_SCALE = 1024）。
 *   px = pt * 96 / 72 = pt * 4 / 3。
 * 默认配置下 font_size = 128（= 12.8pt）-> px = 17 -> scale 1（16px 字模），
 * h1（2em = 25.6pt）-> px = 34 -> scale 2。倍率封顶 3，避免超大标题把字模糊成马赛克。 */
int vimtu_font_scale(const struct plot_font_style *fstyle)
{
    int px;
    int scale;

    if (fstyle == NULL) {
        return 1;
    }

    px = (int)(((int64_t)fstyle->size * 4) / ((int64_t)PLOT_STYLE_SCALE * 3));
    if (px < VIMTU_FONT_EM) {
        return 1;                       /* 小字号也至少给一份完整字模，不做亚像素缩放 */
    }

    scale = (px + (VIMTU_FONT_EM / 2)) / VIMTU_FONT_EM;
    if (scale < 1) {
        scale = 1;
    }
    if (scale > 3) {
        scale = 3;
    }
    return scale;
}

int vimtu_font_advance(const struct plot_font_style *fstyle)
{
    return VIMTU_FONT_ADV * vimtu_font_scale(fstyle);
}

/* ★ v0.12.14：按码点的推进宽度（ASCII 9px / 汉字等宽 2 倍 = 18px，都乘整数倍率）。
 *   layout 的 width/position/split 与 plot 的 text 都必须用它——否则“量出来 800px、画出来 700px”，
 *   行尾就会错位/重叠（这个坑在 v0.12.6 已经踩过一次）。 */
int vimtu_font_advance_cp(const struct plot_font_style *fstyle, uint32_t ucs4)
{
    const int scale = vimtu_font_scale(fstyle);
    const int cell = (ucs4 < 0x80u) ? VIMTU_FONT_ADV : (VIMTU_FONT_ADV * 2);
    return cell * scale;
}
int vimtu_font_line_height(const struct plot_font_style *fstyle)
{
    return VIMTU_FONT_EM * vimtu_font_scale(fstyle);
}

/* 解一个 UTF-8 字符。
 * 为什么自己写 20 行而不是用 utils/utf8.h：那一层的 utf8_next() 对"截断/非法序列"的
 * 前进量有它自己的口径（可能一次吞掉多字节），而这里必须保证 **len 内一定前进** ——
 * 页面里出现被 layout 切断的半截 UTF-8 是常态（文本按字节数切给 plotter），
 * 一旦不前进就是死循环。 */
size_t vimtu_font_utf8_next(const char *s, size_t len, size_t off, uint32_t *ucs4)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned char c;
    uint32_t val;
    size_t need;
    size_t i;

    if (ucs4 != NULL) {
        *ucs4 = 0xFFFD;
    }
    if (s == NULL || off >= len) {
        return len;
    }

    c = p[off];
    if (c < 0x80) {
        if (ucs4 != NULL) {
            *ucs4 = (uint32_t)c;
        }
        return off + 1;
    }

    if ((c & 0xE0) == 0xC0) {
        need = 1;
        val = (uint32_t)(c & 0x1Fu);
    } else if ((c & 0xF0) == 0xE0) {
        need = 2;
        val = (uint32_t)(c & 0x0Fu);
    } else if ((c & 0xF8) == 0xF0) {
        need = 3;
        val = (uint32_t)(c & 0x07u);
    } else {
        return off + 1;                 /* 非法首字节：按 1 字节前进 */
    }

    /* 序列必须完整落在 [off, len) 里；被 len 边界切开的按 1 字节前进，绝不越界读 */
    if (off + need >= len) {
        return off + 1;
    }


    for (i = 1; i <= need; i++) {
        if ((p[off + i] & 0xC0) != 0x80) {
            return off + 1;             /* 续字节不合法 */
        }
        val = (val << 6) | (uint32_t)(p[off + i] & 0x3F);
    }

    if (ucs4 != NULL) {
        *ucs4 = val;
    }
    return off + need + 1;
}
