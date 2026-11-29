// gfx64.cpp - 现代图元层实现（见 gfx64.h 的设计说明）：
//   圆角(带 4x4 亚像素覆盖)/双层阴影(预生成 alpha mask + LRU)/毛玻璃(壁纸模糊一次 + 内容层
//   区域模糊缓存)/渐变填充/壁纸 6 种适应模式/局部方差度量。
//
// 无浮点、无 libc：定点整数 + kmalloc_64。
#include "gfx64.h"
#include "fb.h"
#include "config64.h"
#include "mem_64.h"
#include "debug64.h"
#include "x86_64.h"     // ticks64
#include "panic64.h"    // panic64_watchdog_pause64/unpause64（整屏重建是长操作，见 wall_ensure64）


// ==================== 画布 / 裁剪 ====================
static uint32_t* g_fb = nullptr;
static int g_fw = 0, g_fh = 0;

static inline uint32_t* canvas64() {
    if (!g_fb) g_fb = fb_surface64(&g_fw, &g_fh);
    return g_fb;
}
static inline void clip_get64(int* x, int* y, int* w, int* h) { fb_get_clip64(x, y, w, h); }
// 与裁剪区求交（半开区间）；返回 false = 全被裁掉
static inline bool rect_clip64(int* x, int* y, int* w, int* h) {
    int cx, cy, cw, ch;
    clip_get64(&cx, &cy, &cw, &ch);
    if (*x < cx) { *w += *x - cx; *x = cx; }
    if (*y < cy) { *h += *y - cy; *y = cy; }
    if (*x + *w > cx + cw) *w = cx + cw - *x;
    if (*y + *h > cy + ch) *h = cy + ch - *y;
    return (*w > 0 && *h > 0);
}

// ==================== 颜色 / 混合 ====================
static inline int cc_r(uint32_t c) { return (int)((c >> 16) & 0xFF); }
static inline int cc_g(uint32_t c) { return (int)((c >> 8) & 0xFF); }
static inline int cc_b(uint32_t c) { return (int)(c & 0xFF); }

// ★ 性能关键：每像素混合里**不能有除法**（QEMU TCG 下整数除要几十个周期；双层阴影 + 毛玻璃
//   每帧要混合十几万像素，用 /255 会把一帧拖到几百毫秒，进而把看门狗/宿主验收的时序拖崩）。
//   v/255 用 (v*257+128)>>16 近似：对 0..65535 的 v 误差 <= 1 级，肉眼与验收都无差。
static inline int div255_64(int v) { return (v * 257 + 128) >> 16; }

// 窗口和归一化（盒子模糊 v/win）：win <= 4097 时 v <= 255*win < 2^20，
// floor(v*inv >> 40) == v / win 精确相等（inv = ceil(2^40/win)，误差 v/2^40 < 1/win）。
// 省掉整屏模糊里 4 * W * H 次整数除（1280x800 = 400 万次；QEMU TCG 下每次几十周期）。
static inline int div_win40_64(int v, uint64_t inv40) { return (int)((uint64_t)(uint32_t)v * inv40 >> 40); }

static inline uint32_t blend_c64(uint32_t dst, uint32_t c, int a) {
    if (a >= 255) return c & 0x00FFFFFF;
    if (a <= 0) return dst;
    const int ia = 255 - a;
    const int r = div255_64(cc_r(c) * a + cc_r(dst) * ia);
    const int g = div255_64(cc_g(c) * a + cc_g(dst) * ia);
    const int b = div255_64(cc_b(c) * a + cc_b(dst) * ia);
    return (uint32_t)((r << 16) | (g << 8) | b);
}

void gfx64_blend64(int x, int y, uint32_t c, int a) {
    uint32_t* px = canvas64();
    int cx, cy, cw, ch;
    clip_get64(&cx, &cy, &cw, &ch);
    if (x < cx || y < cy || x >= cx + cw || y >= cy + ch) return;
    px[(uint64_t)y * g_fw + x] = blend_c64(px[(uint64_t)y * g_fw + x], c, a);
}

// 水平整段混合（内部快路径：a>=255 直接写）
static inline void blend_run64(uint32_t* row, int x0, int x1, uint32_t c, int a) {
    if (a >= 255) {
        const uint32_t v = c & 0x00FFFFFF;
        for (int x = x0; x < x1; x++) row[x] = v;
        return;
    }
    if (a <= 0) return;
    for (int x = x0; x < x1; x++) row[x] = blend_c64(row[x], c, a);
}

// ==================== 圆角覆盖率表（4x4 亚像素）====================
// 表按半径缓存（最多 4 个半径：Dock 24 / 窗口 14 / 卡片 12 / 图标 10）。
#define GFX64_COV_MAX_R 32
#define GFX64_COV_SLOTS 8
static uint8_t g_cov_tab[GFX64_COV_SLOTS][GFX64_COV_MAX_R * GFX64_COV_MAX_R];
static int     g_cov_r[GFX64_COV_SLOTS] = {0, 0, 0, 0};
static int     g_cov_next = 0;

static const uint8_t* cov_table64(int r) {
    if (r <= 0) return nullptr;
    if (r > GFX64_COV_MAX_R) r = GFX64_COV_MAX_R;
    for (int i = 0; i < GFX64_COV_SLOTS; i++)
        if (g_cov_r[i] == r) return g_cov_tab[i];
    const int slot = g_cov_next;
    g_cov_next = (g_cov_next + 1) % GFX64_COV_SLOTS;
    uint8_t* tab = g_cov_tab[slot];
    g_cov_r[slot] = r;
    for (int j = 0; j < r; j++) {
        for (int i = 0; i < r; i++) {
            int inside = 0;
            // 圆心在 (r, r)（连续坐标）；像素 [i,i+1)x[j,j+1) 的 4x4 子采样
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    const int px8 = i * 8 + 1 + sx * 2;      // 1/8 像素定点
                    const int py8 = j * 8 + 1 + sy * 2;
                    const int dx8 = px8 - r * 8, dy8 = py8 - r * 8;
                    if ((int64_t)dx8 * dx8 + (int64_t)dy8 * dy8 <= (int64_t)(r * 8) * (r * 8)) inside++;
                }
            }
            tab[j * r + i] = (uint8_t)(inside * 255 / 16);
        }
    }
    return tab;
}

// 单像素覆盖率（dx/dy = 相对矩形左上角的整数坐标）
static inline int cov_px64(const uint8_t* tab, int r, int w, int h, int dx, int dy) {
    if (!tab) return 255;
    int i = -1, j = -1;
    if (dx < r) i = dx; else if (dx >= w - r) i = w - 1 - dx;
    if (dy < r) j = dy; else if (dy >= h - r) j = h - 1 - dy;
    if (i < 0 || j < 0) return 255;
    return tab[j * r + i];
}

// ==================== 圆角矩形填充 / 渐变 / 描边 ====================
static void fill_round_impl64(int x, int y, int w, int h, int r, uint32_t c, int a, int grad_diag,
                              uint32_t c1) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!rect_clip64(&x0, &y0, &ww, &hh)) return;
    uint32_t* px = canvas64();
    const uint8_t* tab = cov_table64(r);
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = px + (uint64_t)yy * g_fw;
        const int dy = yy - y;
        const bool mid_row = (dy >= r) && (dy < h - r);
        if (mid_row) {
            if (grad_diag == 0 && c1 == c) {
                blend_run64(row, x0, x0 + ww, c, a);
            } else {
                for (int xx = x0; xx < x0 + ww; xx++) {
                    uint32_t col = c;
                    if (c1 != c) {
                        const int dx = xx - x;
                        int t = grad_diag ? (dx + dy) * 256 / (w + h ? w + h : 1) : dx * 256 / (w ? w : 1);
                        if (t < 0) t = 0; if (t > 255) t = 255;
                        const int it = 255 - t;
                        const int rr = div255_64(cc_r(c) * it + cc_r(c1) * t);
                        const int gg = div255_64(cc_g(c) * it + cc_g(c1) * t);
                        const int bb = div255_64(cc_b(c) * it + cc_b(c1) * t);
                        col = (uint32_t)((rr << 16) | (gg << 8) | bb);
                    }
                    row[xx] = blend_c64(row[xx], col, a);
                }
            }
            continue;
        }
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int cov = cov_px64(tab, r, w, h, xx - x, dy);
            if (cov <= 0) continue;
            const int aa = div255_64(cov * a);
            if (aa <= 0) continue;
            uint32_t col = c;
            if (c1 != c) {
                const int dx2 = xx - x;
                int t = grad_diag ? (dx2 + dy) * 256 / (w + h ? w + h : 1) : dx2 * 256 / (w ? w : 1);
                if (t < 0) t = 0; if (t > 255) t = 255;
                const int it = 255 - t;
                const int rr = div255_64(cc_r(c) * it + cc_r(c1) * t);
                const int gg = div255_64(cc_g(c) * it + cc_g(c1) * t);
                const int bb = div255_64(cc_b(c) * it + cc_b(c1) * t);
                col = (uint32_t)((rr << 16) | (gg << 8) | bb);
            }
            row[xx] = blend_c64(row[xx], col, aa);
        }
    }
}

void gfx64_fill_round64(int x, int y, int w, int h, int r, uint32_t c, int a) {
    fill_round_impl64(x, y, w, h, r, c, a, 0, c);
}
void gfx64_grad_round64(int x, int y, int w, int h, int r, uint32_t c0, uint32_t c1, int diag, int a) {
    fill_round_impl64(x, y, w, h, r, c0, a, diag, c1);
}

// 1px 描边（只遍历周带；角上用覆盖率差做 AA）
void gfx64_stroke_round64(int x, int y, int w, int h, int r, uint32_t c, int a) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!rect_clip64(&x0, &y0, &ww, &hh)) return;
    if (r <= 0) {                      // 直角矩形：四条 1px 边
        for (int xx = x0; xx < x0 + ww; xx++)
            for (int k = 0; k < 2; k++) {
                const int yy = (k == 0) ? y : y + h - 1;
                if (yy >= y0 && yy < y0 + hh) gfx64_blend64(xx, yy, c, a);
            }
        for (int yy = y0; yy < y0 + hh; yy++)
            for (int k = 0; k < 2; k++) {
                const int xx = (k == 0) ? x : x + w - 1;
                if (xx >= x0 && xx < x0 + ww) gfx64_blend64(xx, yy, c, a);
            }
        return;
    }
    uint32_t* px = canvas64();
    const uint8_t* tab = cov_table64(r);
    const uint8_t* tabi = cov_table64(r > 1 ? r - 1 : 0);
    const int iw = w - 2, ih = h - 2;      // 内矩形（1px 厚）
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = px + (uint64_t)yy * g_fw;
        const int dy = yy - y;
        const bool horiz_edge = (dy == 0) || (dy == h - 1);
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int dx = xx - x;
            if (!horiz_edge && dx != 0 && dx != w - 1) continue;   // 周带之外的像素不碰
            int co = cov_px64(tab, r, w, h, dx, dy);
            int ci = 0;
            if (dx >= 1 && dx <= w - 2 && dy >= 1 && dy <= h - 2)
                ci = cov_px64(tabi, r > 1 ? r - 1 : 0, iw, ih, dx - 1, dy - 1);
            const int cov = co - ci;
            if (cov <= 0) continue;
            row[xx] = blend_c64(row[xx], c, div255_64(cov * a));
        }
    }
}

// ==================== 双层阴影（预生成 alpha mask + LRU）====================
// mask 以 1/2 分辨率生成（ds=2）：阴影是低频渐变，最近邻放大肉眼无差，写入带宽省 3/4。
// ★ P2：开始菜单/四个弹窗/toast/电源按钮/头像再多 5 种 (w,h,r) 键 —— 6 槽会互相淘汰
//   （每帧重建阴影 mask，实测帧率掉到 1~2Hz）。纯缓存，加槽不改变任何绘制结果。
#define GFX64_SH_SLOTS 24      // ★ v0.8.0：10 -> 24。Dock 宽度随图标数变化（每种宽度是一个键）+ 多窗口
struct Gfx64ShMask {
    bool     used;
    int      w, h, r;
    int      nw, nh, fw, fh;          // 半分辨率尺寸
    uint8_t* near_m;
    uint8_t* far_m;
    int      near_x, near_y, far_x, far_y;   // mask 左上角（屏幕坐标，已含 y 偏移）
    uint32_t stamp;
};
static Gfx64ShMask g_shmask[GFX64_SH_SLOTS];
static uint32_t g_sh_stamp = 0;
static uint32_t g_sh_hit = 0, g_sh_miss = 0;

// 半分辨率 mask 生成：先按覆盖率写形状，再做 2 趟盒子模糊（半径 = Token 模糊/2 / ds）
static void mask_build64(uint8_t* m, int mw, int mh, int ox, int oy, int w, int h, int r, int blur) {
    const uint8_t* tab = cov_table64(r);
    const int radius = (blur / 2) / 2;         // ds=2 + 两趟
    const int pad = radius * 2;
    for (int my = 0; my < mh; my++) {
        for (int mx = 0; mx < mw; mx++) {
            // 半分辨率像素 = 2x2 全分辨率块，取 4 个象限中心的覆盖平均
            int cov = 0;
            for (int q = 0; q < 4; q++) {
                const int fx = ox + mx * 2 + (q & 1) + 0;        // 全分辨率坐标（块内偏移 0/1）
                const int fy = oy + my * 2 + ((q >> 1) & 1) + 0;
                const int dx = fx, dy = fy;
                if (dx < 0 || dy < 0 || dx >= w || dy >= h) continue;
                cov += cov_px64(tab, r, w, h, dx, dy);
            }
            m[(uint64_t)my * mw + mx] = (uint8_t)(cov / 4);
        }
    }
    if (radius <= 0) return;
    // 水平 + 垂直各若干趟（就地，用一条临时行/列）。趟数：小半径（近层 4px）2 趟就够；
    // 大半径（远层 32px）用 3 趟 —— 盒式 3 趟的尾巴更接近高斯（CSS box-shadow blur 的观感）。
    // ★ 用**滑动窗口**（O(1)/像素）：早期版本每像素重算 2r+1 次和，700x460 的窗口要 1.2 秒，
    //   多开几个窗口就把主循环拖过看门狗 5s（实测 PANIC64 stop=WATCHDOG_TIMEOUT）。
    const int npass = (blur >= 16) ? 3 : 2;
    static uint8_t rowbuf[4096];
    static uint8_t colbuf[2048];
    for (int pass = 0; pass < npass; pass++) {
        for (int my = 0; my < mh; my++) {
            uint8_t* row = m + (uint64_t)my * mw;
            const int n = mw > 4096 ? 4096 : mw;
            for (int i = 0; i < n; i++) rowbuf[i] = row[i];
            const int win = 2 * radius + 1;
            int sum = 0;
            for (int i = -radius; i <= radius; i++) {
                const int xi = i < 0 ? 0 : (i >= mw ? mw - 1 : i);
                sum += (xi < n ? rowbuf[xi] : row[xi]);
            }
            for (int mx = 0; mx < mw; mx++) {
                row[mx] = (uint8_t)(sum / win);
                const int xa = mx - radius, xb = mx + radius + 1;
                const int ia = xa < 0 ? 0 : (xa >= mw ? mw - 1 : xa);
                const int ib = xb < 0 ? 0 : (xb >= mw ? mw - 1 : xb);
                sum += (ib < n ? rowbuf[ib] : row[ib]) - (ia < n ? rowbuf[ia] : row[ia]);
            }
        }
        for (int mx = 0; mx < mw; mx++) {
            const int nh = mh > 2048 ? 2048 : mh;
            for (int i = 0; i < nh; i++) colbuf[i] = m[(uint64_t)i * mw + mx];
            const int win = 2 * radius + 1;
            int sum = 0;
            for (int i = -radius; i <= radius; i++) {
                const int yi = i < 0 ? 0 : (i >= mh ? mh - 1 : i);
                sum += (yi < nh ? colbuf[yi] : m[(uint64_t)yi * mw + mx]);
            }
            for (int my = 0; my < mh; my++) {
                m[(uint64_t)my * mw + mx] = (uint8_t)(sum / win);
                const int ya = my - radius, yb = my + radius + 1;
                const int ia = ya < 0 ? 0 : (ya >= mh ? mh - 1 : ya);
                const int ib = yb < 0 ? 0 : (yb >= mh ? mh - 1 : yb);
                sum += ((ib < nh ? colbuf[ib] : m[(uint64_t)ib * mw + mx]) -
                        (ia < nh ? colbuf[ia] : m[(uint64_t)ia * mw + mx]));
            }
        }
        (void)pad;
    }
}

static Gfx64ShMask* sh_mask_get64(int w, int h, int r, const char* why) {
    for (int i = 0; i < GFX64_SH_SLOTS; i++)
        if (g_shmask[i].used && g_shmask[i].w == w && g_shmask[i].h == h && g_shmask[i].r == r) {
            g_shmask[i].stamp = ++g_sh_stamp;
            g_sh_hit++;
            return &g_shmask[i];
        }
    g_sh_miss++;
    // 淘汰最旧
    int victim = 0;
    for (int i = 1; i < GFX64_SH_SLOTS; i++)
        if (!g_shmask[i].used || g_shmask[i].stamp < g_shmask[victim].stamp) victim = i;
    Gfx64ShMask* s = &g_shmask[victim];
    if (s->used) {
        if (s->near_m) kfree_64(s->near_m);
        if (s->far_m) kfree_64(s->far_m);
    }
    *s = Gfx64ShMask{};
    s->used = true;
    s->w = w; s->h = h; s->r = r;
    const int pad_n = THEME64_SH_N_BLUR * 2 + 2;
    const int pad_f = THEME64_SH_F_BLUR * 2 + 2;
    const int box_n = w + pad_n * 2, box_f = w + pad_f * 2;
    const int boxy_n = h + pad_n * 2, boxy_f = h + pad_f * 2;
    s->nw = (box_n + 1) / 2; s->nh = (boxy_n + 1) / 2;
    s->fw = (box_f + 1) / 2; s->fh = (boxy_f + 1) / 2;
    s->near_x = -pad_n; s->near_y = -pad_n + THEME64_SH_N_DY;
    s->far_x  = -pad_f; s->far_y  = -pad_f + THEME64_SH_F_DY;
    const uint64_t t0 = ticks64();
    s->near_m = (uint8_t*)kmalloc_64((uint64_t)s->nw * s->nh);
    s->far_m  = (uint8_t*)kmalloc_64((uint64_t)s->fw * s->fh);
    // ★ mask 原点必须是 **-pad**：mask 像素 m 对应屏幕 (x-pad+2m)，所以它的"外形坐标"从 -pad 起算。
    //   （写 +pad 会让形状在 mask 里整体偏移 2*pad，阴影会缺一半并错位。）
    if (s->near_m) mask_build64(s->near_m, s->nw, s->nh, -pad_n, -pad_n, w, h, r, THEME64_SH_N_BLUR);
    if (s->far_m)  mask_build64(s->far_m, s->fw, s->fh, -pad_f, -pad_f, w, h, r, THEME64_SH_F_BLUR);
    // ★ 临时诊断（本批次调试阴影强度用；确认后可删）：把两条 mask 沿 Dock 中线的采样打进串口
    if (s->near_m && s->far_m) {
        const int row_n = s->nh / 2, row_f = s->fh / 2;
        dbg64_line_begin64();
        dbg64_str("[GFX64] shadow probe");
        for (int off = -70; off <= 6; off += 8) {
            const int mxn = (off + pad_n) / 2, mxf = (off + pad_f) / 2;
            dbg64_str(" o=");
            dbg64_dec((uint64_t)(unsigned)(off < 0 ? -off : off));
            dbg64_str("/");
            dbg64_str(off < 0 ? "L" : "I");
            dbg64_str(" n=");
            dbg64_dec((uint64_t)((mxn >= 0 && mxn < s->nw && row_n >= 0 && row_n < s->nh) ? s->near_m[(uint64_t)row_n * s->nw + mxn] : 0));
            dbg64_str(" f=");
            dbg64_dec((uint64_t)((mxf >= 0 && mxf < s->fw && row_f >= 0 && row_f < s->fh) ? s->far_m[(uint64_t)row_f * s->fw + mxf] : 0));
        }
        dbg64_nl();
        dbg64_line_end64();
    }
    dbg64_line_begin64();
    dbg64_str("[GFX64] shadow mask build w=");
    dbg64_dec((uint64_t)w);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)h);
    dbg64_str(" r=");
    dbg64_dec((uint64_t)r);
    dbg64_str(" ds=2 near=");
    dbg64_dec((uint64_t)s->nw);
    dbg64_str("x");
    dbg64_dec((uint64_t)s->nh);
    dbg64_str(" far=");
    dbg64_dec((uint64_t)s->fw);
    dbg64_str("x");
    dbg64_dec((uint64_t)s->fh);
    dbg64_str(" why=");
    dbg64_str(why ? why : "?");
    dbg64_str(" ticks=");
    dbg64_dec((uint64_t)(ticks64() - t0));
    dbg64_nl();
    dbg64_line_end64();
    return s;
}

// 把半分辨率 mask 按 2x2 块铺到屏幕（与裁剪求交；a 为图层 alpha 0..255）
static void mask_blit64(const uint8_t* m, int mw, int mh, int mx0, int my0, int a, uint32_t col) {
    if (!m || a <= 0) return;
    int cx, cy, cw, ch;
    clip_get64(&cx, &cy, &cw, &ch);
    uint32_t* px = canvas64();
    int my1 = (cy - my0 + 1) / 2, my2 = (cy + ch - my0 + 1) / 2;
    if (my1 < 0) my1 = 0;
    if (my2 > mh) my2 = mh;
    for (int my = my1; my < my2; my++) {
        int sy = my0 + my * 2;
        int hgt = 2;
        if (sy < cy) { hgt -= (cy - sy); sy = cy; }
        if (sy + hgt > cy + ch) hgt = cy + ch - sy;
        if (hgt <= 0) continue;
        const uint8_t* row = m + (uint64_t)my * mw;
        int mx1 = (cx - mx0 + 1) / 2, mx2 = (cx + cw - mx0 + 1) / 2;
        if (mx1 < 0) mx1 = 0;
        if (mx2 > mw) mx2 = mw;
        for (int mx = mx1; mx < mx2; mx++) {
            const int ma = div255_64(row[mx] * a);
            if (ma <= 2) continue;                    // 极浅的阴影不落笔（也省带宽）
            int sx = mx0 + mx * 2;
            int wid = 2;
            if (sx < cx) { wid -= (cx - sx); sx = cx; }
            if (sx + wid > cx + cw) wid = cx + cw - sx;
            if (wid <= 0) continue;
            for (int i = 0; i < hgt; i++) {
                uint32_t* r = px + (uint64_t)(sy + i) * g_fw;
                for (int j = 0; j < wid; j++) r[sx + j] = blend_c64(r[sx + j], col, ma);
            }
        }
    }
}

void gfx64_shadow64(int x, int y, int w, int h, int r, const Theme64Tokens* t) {
    if (w <= 0 || h <= 0 || !t) return;
    Gfx64ShMask* s = sh_mask_get64(w, h, r, "shadow");
    if (!s) return;
    if (s->far_m)  mask_blit64(s->far_m, s->fw, s->fh, x + s->far_x, y + s->far_y, THEME64_SH_F_A, t->shadow_far);
    if (s->near_m) mask_blit64(s->near_m, s->nw, s->nh, x + s->near_x, y + s->near_y, THEME64_SH_N_A, t->shadow_near);
}

// ==================== 模糊（可分离盒子模糊多趟 ≈ 高斯）====================
// ★ 性能（本轮修"改壁纸适应模式后桌面不重绘"的根因）：
//   整屏背景层模糊是 QEMU TCG 下最贵的一段（1280x800 r=24 实测 ≈ 5.4s，占"整屏壁纸重建"的
//   96%）。它把**壁纸重排的提交**推迟了 5 秒多 —— 改适应模式/切主题之后，新壁纸要等这段算完
//   才随帧刷到屏幕上；宿主验收在 ~5.6s 截图，于是抓到的是**旧壁纸**（桌面片 0 变化）。本批
//   两处优化都在**不改输出**的前提下做（核外 262 组随机/边界样本逐像素比对：0 处不同）：
//     a) 一维滑窗三段式（左边缘/无分支中段/右边缘）—— 中段去掉 clamp 与索引重算；
//     b) 垂直滑窗改"逐行顺序 + 每列窗口和 + 源/目标分开"—— 旧实现逐列走，每步跨 w*4 字节
//        （1280 宽 = 5KB ≈ 1.25 个 4K 页），QEMU TCG 的 softmmu 每步都要走页表，这才是大头。
//   （只做 (a) 时整屏模糊 3094 -> 2764 ticks；(b) 才把它降到 ~1/3。）
// 窗口内归一化：把 (sr,sg,sb) 按 win 定点打包成一个像素（与旧实现同一表达式）
// 一维滑窗的行暂存（水平方向用；同一时刻只用一条线）
static uint32_t g_blur_scratch[4096];
static inline uint32_t pack_win64(int sr, int sg, int sb, uint64_t win_inv) {
    return (uint32_t)(((uint32_t)div_win40_64(sr, win_inv) << 16) |
                      ((uint32_t)div_win40_64(sg, win_inv) << 8) |
                      (uint32_t)div_win40_64(sb, win_inv));
}

// 垂直滑窗需要的"第二块缓冲"：**懒分配 + 常驻复用**（只在需要更大时重分配一次）。
// 只有大图（整屏）走这条路径，所以它平时就是整屏大小的一份 4MB；堆 48MB，与 g_surface/
// g_surface_blur 同量级。这样每次模糊不再做整幅 kmalloc/kfree（区域模糊根本不走这里）。
static uint32_t* g_blur_tmp = nullptr;
static uint64_t g_blur_tmp_px = 0;
static uint32_t* blur_tmp64(uint64_t px) {
    if (g_blur_tmp && g_blur_tmp_px >= px) return g_blur_tmp;
    if (g_blur_tmp) { kfree_64(g_blur_tmp); g_blur_tmp = nullptr; g_blur_tmp_px = 0; }
    uint32_t* p = (uint32_t*)kmalloc_64(px * 4);
    if (!p) return nullptr;
    g_blur_tmp = p; g_blur_tmp_px = px;
    return p;
}

// 垂直滑窗的**每列窗口和**（1280 列时 15KB，全在 cache 里）
static int g_blur_acc[3 * 4096];

// 一维盒子模糊（半径 r，边缘复制）：src = 连续 n 像素；结果写 dst[0], dst[ds], dst[2*ds], ...
static void box_blur_line64(const uint32_t* src, uint32_t* dst, int n, int ds, int r,
                            int win, uint64_t win_inv) {
    const int nm1 = n - 1;
    int sr = 0, sg = 0, sb = 0;
    for (int i = -r; i <= r; i++) {              // x=0 的窗口和（索引 clamp 到 [0,n-1]）
        const int k = i < 0 ? 0 : (i > nm1 ? nm1 : i);
        const uint32_t c = src[k];
        sr += cc_r(c); sg += cc_g(c); sb += cc_b(c);
    }
    int x = 0;
    uint32_t* d = dst;
    const int xl = (r < n) ? r : n;
    for (; x < xl; x++, d += ds) {               // 左边缘：x-r < 0 -> 取 src[0]
        *d = pack_win64(sr, sg, sb, win_inv);
        const int xb = x + r + 1;
        const uint32_t ca = src[0];
        const uint32_t cb = src[xb > nm1 ? nm1 : xb];
        sr += cc_r(cb) - cc_r(ca); sg += cc_g(cb) - cc_g(ca); sb += cc_b(cb) - cc_b(ca);
    }
    const int xmid = n - 2 - r;                  // 最后一个"窗口完全在内"的 x（pb 不越界）
    if (x <= xmid) {                             // 中段：无 clamp、无索引重算（最热）
        const uint32_t* pa = src + (x - r);
        const uint32_t* pb = src + (x + r + 1);
        for (; x <= xmid; x++, d += ds, pa++, pb++) {
            *d = pack_win64(sr, sg, sb, win_inv);
            const uint32_t ca = *pa, cb = *pb;
            sr += cc_r(cb) - cc_r(ca); sg += cc_g(cb) - cc_g(ca); sb += cc_b(cb) - cc_b(ca);
        }
    }
    for (; x < n; x++, d += ds) {                 // 右边缘
        *d = pack_win64(sr, sg, sb, win_inv);
        const int xa = x - r, xb = x + r + 1;
        const uint32_t ca = src[xa < 0 ? 0 : (xa > nm1 ? nm1 : xa)];
        const uint32_t cb = src[xb > nm1 ? nm1 : xb];
        sr += cc_r(cb) - cc_r(ca); sg += cc_g(cb) - cc_g(ca); sb += cc_b(cb) - cc_b(ca);
    }
}

// 垂直滑窗（按行推进 + 每列窗口和）：输出与逐列实现**逐像素一致**，但内存访问全部是
// **顺序**的。源/目标**必须分开**：滑窗的"移出项"是半径 r 之前的**原始**行，就地覆盖会把它
// 写掉（旧按列实现靠 g_blur_scratch 拷整列才躲过这一点）。调用方给 dst 另开一块缓冲。
static void box_blur_vert_to64(const uint32_t* src, uint32_t* dst, int w, int h, int r,
                               uint64_t win_inv) {
    const int nm1 = h - 1;
    int* ar = g_blur_acc;
    int* ag = g_blur_acc + 4096;
    int* ab = g_blur_acc + 8192;
    for (int x = 0; x < w; x++) { ar[x] = 0; ag[x] = 0; ab[x] = 0; }
    for (int i = -r; i <= r; i++) {                 // y=0 的窗口和（索引 clamp 到 [0,h-1]）
        const int k = i < 0 ? 0 : (i > nm1 ? nm1 : i);
        const uint32_t* row = src + (uint64_t)k * w;
        for (int x = 0; x < w; x++) {
            const uint32_t c = row[x];
            ar[x] += cc_r(c); ag[x] += cc_g(c); ab[x] += cc_b(c);
        }
    }
    for (int y = 0; y < h; y++) {
        uint32_t* out = dst + (uint64_t)y * w;
        const int ya = y - r, yb = y + r + 1;
        const uint32_t* sub = src + (uint64_t)(ya < 0 ? 0 : ya) * w;
        const uint32_t* add = src + (uint64_t)(yb > nm1 ? nm1 : yb) * w;
        for (int x = 0; x < w; x++) {
            const uint32_t ca = sub[x], cb = add[x];
            const int r0 = ar[x], g0 = ag[x], b0 = ab[x];
            out[x] = pack_win64(r0, g0, b0, win_inv);
            ar[x] = r0 + cc_r(cb) - cc_r(ca);
            ag[x] = g0 + cc_g(cb) - cc_g(ca);
            ab[x] = b0 + cc_b(cb) - cc_b(ca);
        }
    }
}
// 原就地实现（2 趟：逐行 + 逐列，列方向用 g_blur_scratch 拷整列）：**保持原样**。
// 用途：小区域模糊（行距小、页工作集 < softmmu TLB 容量，逐列不抖）与 >4096 的极端尺寸兜底 ——
//   保证设置页/卡片这类**小区域模糊的时序与改动前完全一致**（逐像素也一致）。
static void box_blur_buf_inplace64(uint32_t* buf, int w, int h, int r, int win, uint64_t win_inv) {
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < h; y++) {
            uint32_t* row = buf + (uint64_t)y * w;
            const int n = w > 4096 ? 4096 : w;
            for (int i = 0; i < n; i++) g_blur_scratch[i] = row[i];
            int sr = 0, sg = 0, sb = 0;
            for (int i = -r; i <= r; i++) {
                const int xi = i < 0 ? 0 : (i >= w ? w - 1 : i);
                const uint32_t c = (xi < n ? g_blur_scratch[xi] : row[xi]);
                sr += cc_r(c); sg += cc_g(c); sb += cc_b(c);
            }
            for (int x = 0; x < w; x++) {
                row[x] = pack_win64(sr, sg, sb, win_inv);
                const int xa = x - r, xb = x + r + 1;
                const int ia = xa < 0 ? 0 : (xa >= w ? w - 1 : xa);
                const int ib = xb < 0 ? 0 : (xb >= w ? w - 1 : xb);
                const uint32_t ca = (ia < n ? g_blur_scratch[ia] : row[ia]);
                const uint32_t cb = (ib < n ? g_blur_scratch[ib] : row[ib]);
                sr += cc_r(cb) - cc_r(ca);
                sg += cc_g(cb) - cc_g(ca);
                sb += cc_b(cb) - cc_b(ca);
            }
        }
        for (int x = 0; x < w; x++) {
            const int n = h > 4096 ? 4096 : h;
            for (int i = 0; i < n; i++) g_blur_scratch[i] = buf[(uint64_t)i * w + x];
            int sr = 0, sg = 0, sb = 0;
            for (int i = -r; i <= r; i++) {
                const int yi = i < 0 ? 0 : (i >= h ? h - 1 : i);
                const uint32_t c = (yi < n ? g_blur_scratch[yi] : buf[(uint64_t)yi * w + x]);
                sr += cc_r(c); sg += cc_g(c); sb += cc_b(c);
            }
            for (int y = 0; y < h; y++) {
                buf[(uint64_t)y * w + x] = pack_win64(sr, sg, sb, win_inv);
                const int ya = y - r, yb = y + r + 1;
                const int ia = ya < 0 ? 0 : (ya >= h ? h - 1 : ya);
                const int ib = yb < 0 ? 0 : (yb >= h ? h - 1 : yb);
                const uint32_t ca = (ia < n ? g_blur_scratch[ia] : buf[(uint64_t)ia * w + x]);
                const uint32_t cb = (ib < n ? g_blur_scratch[ib] : buf[(uint64_t)ib * w + x]);
                sr += cc_r(cb) - cc_r(ca);
                sg += cc_g(cb) - cc_g(ca);
                sb += cc_b(cb) - cc_b(ca);
            }
        }
    }
}

// 2 趟盒子模糊（半径 r，≈ 高斯），源/目标是 RGBA 缓冲（w x h，stride = w）
static void box_blur_buf64(uint32_t* buf, int w, int h, int r) {
    if (r <= 0 || w <= 0 || h <= 0) return;
    // ★ 性能（TCG）：归一化 v/win 在 QEMU TCG 下每次整数除要几十周期，整屏模糊要做
    //   4 * W * H = 400 万次（1280x800, r=24）。改成 40 位定点倒数乘法（见 div_win40_64）。
    const int win = 2 * r + 1;
    const uint64_t win_inv = ((1ULL << 40) + (uint64_t)win - 1) / (uint64_t)win;
    // ★ 本批根因修复：整屏背景层模糊原先走"逐列就地"实现，每步跨 w*4 字节 —— 1280 宽整屏
    //   行距 5KB ≈ 1.25 个 4K 页，QEMU TCG 的 softmmu 每步都要走页表（实测 3094 ticks ≈ 6.0s，
    //   占整屏壁纸重建的 96%），把"改壁纸适应模式/切主题"后的桌面重绘推迟到验收截图之后。
    //   换"逐行顺序 + 每列窗口和 + 源/目标分开"后实测 3094 -> 158 ticks（1280x800 r=24）。
    //   小区域（设置卡片 622x292 这类）也走同一条路径：常驻复用的临时块 + 行序访问，
    //   同样比逐列快（且逐像素一致）。
    if (w > 4096 || h > 4096) {                    // 极端尺寸（本内核 FB 上限 3840x2160）：原实现兜底
        box_blur_buf_inplace64(buf, w, h, r, win, win_inv);
        return;
    }
    // 2 趟 ≈ 高斯；每趟 = 水平（就地，靠 g_blur_scratch 拷整行）+ 垂直（逐行顺序，写另一块）。
    // 两块缓冲轮转，省掉最后的整幅回拷：pass0 = buf -> tmp，pass1 = tmp -> buf。
    // 临时块**常驻复用**（只在需要更大时重分配一次；整屏 4MB，堆 48MB）—— 避免每次模糊
    // 都做整幅 kmalloc/kfree，把区域模糊的时序扰动降到 0。
    uint32_t* tmp = blur_tmp64((uint64_t)w * h);
    if (!tmp) { box_blur_buf_inplace64(buf, w, h, r, win, win_inv); return; }
    uint32_t* cur = buf;
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < h; y++) {                  // 水平：先把行拷进 scratch（就地覆盖安全）
            uint32_t* row = cur + (uint64_t)y * w;
            for (int i = 0; i < w; i++) g_blur_scratch[i] = row[i];
            box_blur_line64(g_blur_scratch, row, w, 1, r, win, win_inv);
        }
        uint32_t* dst = (cur == buf) ? tmp : buf;
        box_blur_vert_to64(cur, dst, w, h, r, win_inv);  // 垂直：逐行顺序读/写（见该函数注释）
        cur = dst;
    }
}

// 区域模糊（内容层玻璃用；结果进 LRU 缓存）
#define GFX64_BLUR_SLOTS 24    // ★ v0.8.0：8 -> 24。Dock 宽度随图标数变化 + 多窗口/弹窗：8 个槽会抖动到“每帧重算模糊”
struct Gfx64BlurEnt {
    bool used;
    int  x, y, w, h, r;
    uint32_t* buf;
    uint32_t stamp;
};
static Gfx64BlurEnt g_blur_cache[GFX64_BLUR_SLOTS];
static uint32_t g_blur_stamp = 0;
static uint32_t g_blur_hit = 0, g_blur_miss = 0;
static uint32_t g_blur_miss_log = 0;

// ★ v0.8.0 排查：把两个缓存的命中/缺失计数读出（reset 时清零）。
void gfx64_perf_stats64(uint32_t* blur_hit, uint32_t* blur_miss, uint32_t* sh_hit, uint32_t* sh_miss, int reset) {
    if (blur_hit)  *blur_hit  = g_blur_hit;
    if (blur_miss) *blur_miss = g_blur_miss;
    if (sh_hit)    *sh_hit    = g_sh_hit;
    if (sh_miss)   *sh_miss   = g_sh_miss;
    if (reset) { g_blur_hit = 0; g_blur_miss = 0; g_sh_hit = 0; g_sh_miss = 0; }
}
static uint32_t* panel_blur64(int x, int y, int w, int h, int r) {
    for (int i = 0; i < GFX64_BLUR_SLOTS; i++)
        if (g_blur_cache[i].used && g_blur_cache[i].x == x && g_blur_cache[i].y == y &&
            g_blur_cache[i].w == w && g_blur_cache[i].h == h && g_blur_cache[i].r == r) {
            g_blur_cache[i].stamp = ++g_blur_stamp;
            g_blur_hit++;
            return g_blur_cache[i].buf;
        }
    g_blur_miss++;
    int victim = 0;
    for (int i = 1; i < GFX64_BLUR_SLOTS; i++)
        if (!g_blur_cache[i].used || g_blur_cache[i].stamp < g_blur_cache[victim].stamp) victim = i;
    Gfx64BlurEnt* e = &g_blur_cache[victim];
    if (e->used && e->buf) { kfree_64(e->buf); e->buf = nullptr; }
    if (!e->used) { *e = Gfx64BlurEnt{}; e->used = true; }
    e->x = x; e->y = y; e->w = w; e->h = h; e->r = r;
    e->buf = (uint32_t*)kmalloc_64((uint64_t)w * h * 4);
    if (!e->buf) return nullptr;
    // 从壁纸面取（含 3r 边缘扩展，避免边界变暗）——壁纸面不存在时用主题底色
    int sw = 0, sh = 0;
    const uint32_t* src = gfx64_wall_surface64(&sw, &sh);
    const Theme64Tokens* t = theme64_tokens64();
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            int sx = x + i, sy = y + j;
            uint32_t c = t->desktop_base;
            if (src && sx >= 0 && sy >= 0 && sx < sw && sy < sh) c = src[(uint64_t)sy * sw + sx];
            e->buf[(uint64_t)j * w + i] = c;
        }
    }
    box_blur_buf64(e->buf, w, h, r);
    if (g_blur_miss_log < 12) {
        g_blur_miss_log++;
        dbg64_line_begin64();
        dbg64_str("[GFX64] blur region miss x=");
        dbg64_dec((uint64_t)(unsigned)x);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)(unsigned)y);
        dbg64_str(" wh=");
        dbg64_dec((uint64_t)w);
        dbg64_str("x");
        dbg64_dec((uint64_t)h);
        dbg64_str(" r=");
        dbg64_dec((uint64_t)r);
        dbg64_nl();
        dbg64_line_end64();
    }
    return e->buf;
}

// ==================== 毛玻璃面板 ====================
void gfx64_glass64(int x, int y, int w, int h, int r, int layer, uint32_t tint, int alpha,
                   uint32_t border_color, int border_alpha, const Theme64Tokens* t) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!rect_clip64(&x0, &y0, &ww, &hh)) return;
    // 1) backdrop：背景层 = 预模糊壁纸（模糊只算过一次）；内容层 = 区域模糊缓存
    const uint32_t* back = nullptr;
    int bw = 0, bh = 0;
    int bx = 0, by = 0;
    if (layer == 0) {
        back = gfx64_wall_blur64(&bw, &bh);
        bx = 0; by = 0;
    } else {
        const int br = THEME64_BLUR_CONTENT;
        // 区域稍微扩展（避免刚移动时边缘露出未更新的模糊）
        back = panel_blur64(x - 2, y - 2, w + 4, h + 4, br);
        bw = w + 4; bh = h + 4; bx = x - 2; by = y - 2;
    }
    const Theme64Tokens* tk = t ? t : theme64_tokens64();
    uint32_t* px = canvas64();
    const uint8_t* tab = cov_table64(r);
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = px + (uint64_t)yy * g_fw;
        const int dy = yy - y;
        const bool mid_row = (dy >= r) && (dy < h - r);
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int dx = xx - x;
            int cov = 255;
            if (!mid_row) cov = cov_px64(tab, r, w, h, dx, dy);
            else if (dx < r || dx >= w - r) cov = cov_px64(tab, r, w, h, dx, dy);
            if (cov <= 0) continue;
            uint32_t src = tk->desktop_base;
            if (back) {
                const int sx = xx - bx, sy = yy - by;
                if (sx >= 0 && sy >= 0 && sx < bw && sy < bh) src = back[(uint64_t)sy * bw + sx];
            }
            const uint32_t glass = blend_c64(src, tint, alpha);
            if (cov >= 255) row[xx] = glass;
            else row[xx] = blend_c64(row[xx], glass, cov);
        }
    }
    // 2) 1px 半透明边框（玻璃厚度/高光边缘）
    gfx64_stroke_round64(x, y, w, h, r, border_color, border_alpha);
    // 3) 暗色主题：顶边 1px 内高光
    if (tk->dark) {
        for (int xx = x + r; xx < x + w - r; xx++)
            gfx64_blend64(xx, y + 1, tk->highlight, THEME64_A_HIGHLIGHT);
    }
}

// ==================== 壁纸 ====================
// 内置兜底壁纸：1200x900（4:3，与 1280x800 的 16:10 不同 → 6 种适应模式在像素上可区分）
#define GFX64_DEF_W 1200
#define GFX64_DEF_H 900
#define GFX64_DEF_MARK 16
#define GFX64_DEF_INSET 96

static uint32_t* g_wallpx = nullptr;       // 壁纸源（RGBA）
static int g_wallw = 0, g_wallh = 0;
static const char* g_wall_desc = "none";
static int g_mode = GFX64_WALL_FILL;
static int g_mode_cfg = -1;

static uint32_t* g_surface = nullptr;      // 铺好的整屏壁纸面（RGBA）
static uint32_t* g_surface_blur = nullptr; // 壁纸模糊一次的结果（背景层玻璃用）
static int g_sw = 0, g_sh = 0;
static bool g_surface_valid = false;
static int g_surface_theme = -99;
static int g_surface_mode = -99;
static const uint32_t* g_surface_src = nullptr;

static char g_wall_geom[320] = {0};
static int  g_wall_log_budget = 12;        // [GFX64] wall 行上限（防刷屏）
static uint64_t g_wall_build_count = 0;
// ---- 计量（回归定位用）：内置壁纸生成/铺图/模糊各段 ticks + 实际画出的定位标记数 ----
static uint64_t g_wall_markers_drawn = 0;   // 每次 gfx64_wall_build_default64 里真实落笔的标记数（4 = 正常）
static uint64_t g_wall_build_ticks = 0;     // 最近一次 gfx64_wall_build_default64 用时
static uint64_t g_wall_compose_ticks = 0;   // 最近一次 wall_compose64 像素铺图用时（不含模糊）
static uint64_t g_wall_blur_ticks = 0;      // 最近一次整屏模糊用时
// ★ 缺陷 5：内置兜底壁纸的四角**定位标记**（测试用）—— 生产默认完全不可见。
//   开关 = config64 的 `ui.wall.markers`（默认 0；1 = 画出 4 个标记）。
//   gui64 里 Ctrl+Shift+M 可以在运行时切换它（测试脚本用），切换后 gfx64_wall_tick64 重建壁纸。
static int g_markers_cfg = -1;              // -1 = 还没读过配置

// ---- 内置壁纸生成（也是模糊证据的载体：细颗粒在玻璃下被抹平）----
// 组成：主题渐变（对角） + 网格柔光斑（160 间距，半径 62） + 细颗粒（±4）
//   + 仅当 ui.wall.markers=1 时：4 个定位标记
//   标记（16x16，不透明，写在最后）：红 TL(96,96) 绿 TR(1088,96) 蓝 BL(96,788) 黄 BR(1088,788)
//
// ★ v0.12.13：把"像素生成"从 gfx64_wall_build_default64() 里抽出来，做成参数化尺寸的
//   wall_default_into64(dst, w, h) —— 只写调用方给的缓冲，**不碰** g_wallpx / g_wall_desc。
//   需求来源：锁屏壁纸与桌面壁纸解耦后，"锁屏没有自己的壁纸路径"时必须有一份**自己的**兜底
//   渐变；旧做法只能借用桌面那份 g_wallpx（用完还要重建，会把用户设的桌面壁纸顶掉），
//   而借用正是"换桌面壁纸、锁屏跟着变"这个 bug 的来源。
//   柔光斑网格/定位标记按 w/GFX64_DEF_W、h/GFX64_DEF_H 等比缩放：DEF 尺寸下比例系数全是 1
//   且取整精确，所以产出与旧实现**逐像素一致**（既有像素断言不受影响）；别的尺寸下是
//   "同一张壁纸换个尺寸"，观感一致。
//   返回实际落笔的定位标记数（4 = 正常；ui.wall.markers=0 时不画，返回 0）。
static int wall_default_into64(uint32_t* dst, int w, int h) {
    if (!dst || w <= 0 || h <= 0) return 0;
    const Theme64Tokens* t = theme64_tokens64();
    const int wa_r = cc_r(t->wall_a), wa_g = cc_g(t->wall_a), wa_b = cc_b(t->wall_a);
    const int wb_r = cc_r(t->wall_b), wb_g = cc_g(t->wall_b), wb_b = cc_b(t->wall_b);
    const int bl_r = cc_r(t->wall_blob), bl_g = cc_g(t->wall_blob), bl_b = cc_b(t->wall_blob);
    const int denom = w + h;
    // 柔光斑网格（周期 / 半径）按宽度等比缩放；DEF 尺寸 = 160 / 62（与旧实现相同）
    int per = (160 * w + GFX64_DEF_W / 2) / GFX64_DEF_W;
    int rad = (62 * w + GFX64_DEF_W / 2) / GFX64_DEF_W;
    if (per < 2) per = 2;
    if (rad < 1) rad = 1;
    const int half = per / 2;
    for (int y = 0; y < h; y++) {
        uint32_t* row = dst + (uint64_t)y * w;
        for (int x = 0; x < w; x++) {
            const int tt = (x + y) * 256 / denom;
            const int it = 255 - tt;
            int r = (wa_r * it + wb_r * tt) / 255;
            int g = (wa_g * it + wb_g * tt) / 255;
            int b = (wa_b * it + wb_b * tt) / 255;
            // 柔光斑：网格中心 (half + per*i, half + per*j)，半径 rad，软边
            const int gx = ((x % per) - half), gy = ((y % per) - half);
            const int d2 = gx * gx + gy * gy;
            if (d2 < rad * rad) {
                const int a = (rad * rad - d2) * 90 / (rad * rad);   // 0..~90/255
                r = (bl_r * a + r * (255 - a)) / 255;
                g = (bl_g * a + g * (255 - a)) / 255;
                b = (bl_b * a + b * (255 - a)) / 255;
            }
            // 细颗粒（确定性哈希；±4 —— 玻璃模糊后局部方差显著下降 = 真模糊的像素级证据）
            const uint32_t hs = ((uint32_t)x * 73856093u) ^ ((uint32_t)y * 19349663u);
            const int grain = (int)((hs >> 5) & 7) - 4;
            r += grain; g += grain; b += grain;
            if (r < 0) r = 0; if (r > 255) r = 255;
            if (g < 0) g = 0; if (g > 255) g = 255;
            if (b < 0) b = 0; if (b > 255) b = 255;
            row[x] = (uint32_t)((r << 16) | (g << 8) | b);
        }
    }
    // 定位标记（测试用）：inset / 边长也按同一比例缩放（DEF 尺寸 = 96 / 16，与旧实现相同）
    const int ins_x = (GFX64_DEF_INSET * w + GFX64_DEF_W / 2) / GFX64_DEF_W;
    const int ins_y = (GFX64_DEF_INSET * h + GFX64_DEF_H / 2) / GFX64_DEF_H;
    int mk = (GFX64_DEF_MARK * w + GFX64_DEF_W / 2) / GFX64_DEF_W;
    if (mk < 1) mk = 1;
    struct Mark { int x, y; uint32_t c; const char* n; };
    const Mark marks[4] = {
        { ins_x,           ins_y,           rgb(192, 48, 48),  "r" },
        { w - ins_x - mk,  ins_y,           rgb(32, 160, 64),  "g" },
        { ins_x,           h - ins_y - mk,  rgb(48, 64, 192),  "b" },
        { w - ins_x - mk,  h - ins_y - mk,  rgb(224, 192, 48), "y" },
    };
    // ★ 缺陷 5：默认**不画**（生产观感优先）。只有 ui.wall.markers != 0 时才落笔（测试用）。
    const int want_marks = cfg64_wall_markers64();
    int marks_drawn = 0;
    if (want_marks) {
        for (int m = 0; m < 4; m++) {
            bool in_range = true;
            for (int y = marks[m].y; y < marks[m].y + mk; y++) {
                if (y < 0 || y >= h) { in_range = false; continue; }
                uint32_t* row = dst + (uint64_t)y * w;
                for (int x = marks[m].x; x < marks[m].x + mk; x++) {
                    if (x < 0 || x >= w) { in_range = false; continue; }
                    row[x] = marks[m].c;
                }
            }
            if (in_range) marks_drawn++;
        }
    }
    return marks_drawn;
}

// ★ v0.12.13：内置兜底壁纸 -> **调用方缓冲**（w*h，0x00RRGGBB）。锁屏在没有自己的壁纸路径时用它，
//   与桌面内置壁纸同一套产出，但完全不改桌面壁纸源（g_wallpx / g_wall_desc 一动不动）。
int gfx64_wall_default_into64(uint32_t* dst, int w, int h) {
    return wall_default_into64(dst, w, h);
}

void gfx64_wall_build_default64() {
    const uint64_t t_build0 = ticks64();
    if (g_wallpx) { kfree_64(g_wallpx); g_wallpx = nullptr; }
    g_wallw = GFX64_DEF_W;
    g_wallh = GFX64_DEF_H;
    g_wallpx = (uint32_t*)kmalloc_64((uint64_t)g_wallw * g_wallh * 4);
    if (!g_wallpx) { g_wallw = g_wallh = 0; return; }
    g_markers_cfg = cfg64_wall_markers64();
    const int marks_drawn = wall_default_into64(g_wallpx, g_wallw, g_wallh);
    g_wall_markers_drawn = (uint64_t)marks_drawn;
    g_wall_build_ticks = ticks64() - t_build0;
    g_wall_desc = "builtin(default wallpaper)";
    // 打点里给的是 DEF 尺寸下的标记位置（= wall_default_into64 在 1200x900 下算出来的那四个）
    const int mx_r = GFX64_DEF_INSET;
    const int mx_g = GFX64_DEF_W - GFX64_DEF_INSET - GFX64_DEF_MARK;
    const int my_b = GFX64_DEF_H - GFX64_DEF_INSET - GFX64_DEF_MARK;
    dbg64_line_begin64();
    dbg64_str("[GFX64] wall markers r=");
    dbg64_dec((uint64_t)mx_r); dbg64_str(","); dbg64_dec((uint64_t)mx_r);
    dbg64_str(" g="); dbg64_dec((uint64_t)mx_g); dbg64_str(","); dbg64_dec((uint64_t)mx_r);
    dbg64_str(" b="); dbg64_dec((uint64_t)mx_r); dbg64_str(","); dbg64_dec((uint64_t)my_b);
    dbg64_str(" y="); dbg64_dec((uint64_t)mx_g); dbg64_str(","); dbg64_dec((uint64_t)my_b);
    dbg64_str(" size=");
    dbg64_dec((uint64_t)GFX64_DEF_MARK);
    dbg64_str(" markers_drawn=");
    dbg64_dec((uint64_t)marks_drawn);
    dbg64_str(" build_ticks=");
    dbg64_dec(g_wall_build_ticks);
    dbg64_str(" src=");
    dbg64_dec((uint64_t)g_wallw); dbg64_str("x"); dbg64_dec((uint64_t)g_wallh);
    dbg64_nl();
    dbg64_line_end64();
}

int gfx64_wall_set_source64(const uint32_t* px, int w, int h, int copy, const char* from) {
    if (!px || w <= 0 || h <= 0) return -1;
    if (g_wallpx) { kfree_64(g_wallpx); g_wallpx = nullptr; }
    if (copy) {
        g_wallpx = (uint32_t*)kmalloc_64((uint64_t)w * h * 4);
        if (!g_wallpx) return -1;
        for (uint64_t i = 0; i < (uint64_t)w * h; i++) g_wallpx[i] = px[i] & 0x00FFFFFF;
    } else {
        g_wallpx = (uint32_t*)px;
    }
    g_wallw = w; g_wallh = h;
    g_wall_desc = from ? from : "?";
    gfx64_wall_invalidate64();
    dbg64_line_begin64();
    dbg64_str("[GFX64] wall source set ");
    dbg64_dec((uint64_t)w);
    dbg64_str("x");
    dbg64_dec((uint64_t)h);
    dbg64_str(" from=");
    dbg64_str(g_wall_desc);
    dbg64_str(" copy=");
    dbg64_dec((uint64_t)copy);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

int gfx64_wall_src_w64() { return g_wallw; }
int gfx64_wall_src_h64() { return g_wallh; }
const char* gfx64_wall_src_desc64() { return g_wall_desc; }
const char* gfx64_wall_last_geom64() { return g_wall_geom; }

void gfx64_blur_invalidate64() {
    for (int i = 0; i < GFX64_BLUR_SLOTS; i++) {
        if (g_blur_cache[i].used && g_blur_cache[i].buf) kfree_64(g_blur_cache[i].buf);
        g_blur_cache[i] = Gfx64BlurEnt{};
    }
}

void gfx64_wall_invalidate64() {
    g_surface_valid = false;
    // 内容层模糊缓存与壁纸面绑定 → 一起失效
    gfx64_blur_invalidate64();
}

static const char* mode_name64(int m) {
    switch (m) {
        case GFX64_WALL_FILL:    return "fill";
        case GFX64_WALL_FIT:     return "fit";
        case GFX64_WALL_STRETCH: return "stretch";
        case GFX64_WALL_TILE:    return "tile";
        case GFX64_WALL_CENTER:  return "center";
        case GFX64_WALL_SPAN:    return "span";
        default:                 return "?";
    }
}
const char* gfx64_wall_mode_name64(int m) { return mode_name64(m); }
int gfx64_wall_mode64() { return g_mode; }

static void log_wall_geom64(int mode, int dx, int dy, int dw, int dh, int num, int den, int tiles_x, int tiles_y) {
    // 裁剪量（源坐标系之外的可见范围 → 上下/左右各裁掉多少）
    int crop_l = 0, crop_t = 0, crop_r = 0, crop_b = 0;
    if (dx < 0) crop_l = -dx;
    if (dy < 0) crop_t = -dy;
    if (dx + dw > fb_width()) crop_r = dx + dw - fb_width();
    if (dy + dh > fb_height()) crop_b = dy + dh - fb_height();
    // 组装打点行（同时留一份给 [GFX64] wall_last，便于验收双查）
    char* o = g_wall_geom;
    struct W {
        static void s(char*& p, const char* s) { while (*s) *p++ = *s++; }
        static void d(char*& p, int v) {
            char t[12]; int n = 0;
            if (v < 0) { *p++ = '-'; v = -v; }
            if (v == 0) t[n++] = '0';
            while (v > 0) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
            while (n > 0) *p++ = t[--n];
        }
    };
    W::s(o, "mode=");     W::d(o, mode);
    W::s(o, " name=");    W::s(o, mode_name64(mode));
    W::s(o, " src=");     W::d(o, g_wallw); W::s(o, "x"); W::d(o, g_wallh);
    W::s(o, " screen=");  W::d(o, fb_width()); W::s(o, "x"); W::d(o, fb_height());
    W::s(o, " dst=");     W::d(o, dx); W::s(o, ","); W::d(o, dy); W::s(o, ",");
    W::d(o, dw); W::s(o, "x"); W::d(o, dh);
    W::s(o, " scale=");   W::d(o, num); W::s(o, "/"); W::d(o, den);
    W::s(o, " crop=l");   W::d(o, crop_l); W::s(o, ",t"); W::d(o, crop_t);
    W::s(o, ",r");        W::d(o, crop_r); W::s(o, ",b"); W::d(o, crop_b);
    W::s(o, " tiles=");   W::d(o, tiles_x); W::s(o, "x"); W::d(o, tiles_y);
    *o = 0;
    if (g_wall_log_budget > 0) {
        g_wall_log_budget--;
        dbg64_line_begin64();
        dbg64_str("[GFX64] wall ");
        dbg64_str(g_wall_geom);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 源的定点采样（双线性，Q16.16）
// ★ v0.12.13：参数化成 src_sample_of64(源像素, 源宽, 源高, ...) —— 桌面壁纸面与**锁屏自己的**
//   壁纸面（见 gfx64_wall_surface_of64）共用这一份采样/适应几何，不再各写一份。
//   桌面路径行为不变：src_sample64 只是把 g_wallpx/g_wallw/g_wallh 传进去的薄壳。
static inline uint32_t src_sample_of64(const uint32_t* px, int sw, int sh, int fx16, int fy16) {
    // fx16/fy16 = 源坐标 * 65536
    int x0i = fx16 >> 16, y0i = fy16 >> 16;
    int xf = (fx16 >> 8) & 0xFF, yf = (fy16 >> 8) & 0xFF;
    if (x0i < 0) { x0i = 0; xf = 0; }
    if (y0i < 0) { y0i = 0; yf = 0; }
    int x1i = x0i + 1, y1i = y0i + 1;
    if (x0i >= sw) x0i = sw - 1;
    if (y0i >= sh) y0i = sh - 1;
    if (x1i >= sw) { x1i = sw - 1; xf = 0; }
    if (y1i >= sh) { y1i = sh - 1; yf = 0; }
    const uint32_t c00 = px[(uint64_t)y0i * sw + x0i];
    const uint32_t c10 = px[(uint64_t)y0i * sw + x1i];
    const uint32_t c01 = px[(uint64_t)y1i * sw + x0i];
    const uint32_t c11 = px[(uint64_t)y1i * sw + x1i];
    const int i00 = (255 - xf) * (255 - yf), i10 = xf * (255 - yf);
    const int i01 = (255 - xf) * yf, i11 = xf * yf;
    const int r = (cc_r(c00) * i00 + cc_r(c10) * i10 + cc_r(c01) * i01 + cc_r(c11) * i11) / (255 * 255);
    const int g = (cc_g(c00) * i00 + cc_g(c10) * i10 + cc_g(c01) * i01 + cc_g(c11) * i11) / (255 * 255);
    const int b = (cc_b(c00) * i00 + cc_b(c10) * i10 + cc_b(c01) * i01 + cc_b(c11) * i11) / (255 * 255);
    return (uint32_t)((r << 16) | (g << 8) | b);
}
static inline uint32_t src_sample64(int fx16, int fy16) {
    return src_sample_of64(g_wallpx, g_wallw, g_wallh, fx16, fy16);
}

// ★ v0.12.13：适应模式 -> 目标矩形（fill / fit / stretch / tile / center / span）。
//   从 wall_compose64() 里**原样**抽出（数值一个没改），让锁屏自己的壁纸面走同一套几何。
//   sw/sh = 源尺寸，W/H = 屏幕尺寸；dx,dy,dw,dh = 目标矩形；num/den = 缩放比（只给日志用）；
//   tiles_x/tiles_y = 平铺块数（只给日志用）。
static void wall_geom64(int sw, int sh, int mode, int W, int H,
                        int* dx, int* dy, int* dw, int* dh,
                        int* num, int* den, int* tiles_x, int* tiles_y) {
    int lx = 0, ly = 0, lw = W, lh = H, ln = 1000, ld = 1000, tx = 1, ty = 1;
    if (sw <= 0 || sh <= 0) sw = sh = 1;
    if (mode == GFX64_WALL_TILE) {
        lw = sw; lh = sh; lx = 0; ly = 0;
        tx = (W + sw - 1) / sw;
        ty = (H + sh - 1) / sh;
        ln = 1000; ld = 1000;
    } else if (mode == GFX64_WALL_CENTER) {
        lw = sw; lh = sh;
        lx = (W - lw) / 2; ly = (H - lh) / 2;
        ln = 1000; ld = 1000;
    } else if (mode == GFX64_WALL_STRETCH) {
        lw = W; lh = H; lx = 0; ly = 0;
    } else {
        // fill / fit / span：等比缩放
        const int n1 = W * 1000 / sw, n2 = H * 1000 / sh;
        const bool fit = (mode == GFX64_WALL_FIT);
        ln = fit ? (n1 < n2 ? n1 : n2) : (n1 > n2 ? n1 : n2);
        ld = 1000;
        // 填充/跨屏必须**铺满**：向上取整（否则最右/最下会留 1px 底色缝）；适应则向下取整不变形
        lw = fit ? (sw * ln / 1000) : ((sw * ln + 999) / 1000);
        lh = fit ? (sh * ln / 1000) : ((sh * ln + 999) / 1000);
        if (lw < 1) lw = 1;
        if (lh < 1) lh = 1;
        lx = (W - lw) / 2;
        ly = (H - lh) / 2;
    }
    if (dx) *dx = lx;
    if (dy) *dy = ly;
    if (dw) *dw = lw;
    if (dh) *dh = lh;
    if (num) *num = ln;
    if (den) *den = ld;
    if (tiles_x) *tiles_x = tx;
    if (tiles_y) *tiles_y = ty;
}

// ★ v0.12.13：**通用**导出 —— "给一份像素源，按适应模式产出整屏面"。
//   需求来源（用户实测 bug）：锁屏壁纸跟着桌面壁纸变。根因是锁屏直接复用桌面那份合成面
//   （gfx64_wall_surface64），ui.wall.lock_mode 只在日志里出现、从不参与合成 —— 也就是说锁屏
//   根本没有自己的图。锁屏改用 cfg64_lock_wall_path64() 自己的源之后，需要按 lock_mode 铺图，
//   于是把桌面这套 fit/adapt 几何 + 双线性采样复用出来，**锁屏与桌面共用一份**（不再各写一份）。
//   dst 由**调用方**提供（dst_w*dst_h 像素，输出 0x00RRGGBB）：本模块不为第二个壁纸面
//   偷偷分配巨块，占用多少由调用方一头说清（见 locklogin64.cpp 的 g_lw_px 与注释）。
//   留白用当前主题的 desktop_base 填（与桌面同一口径）。返回 dst；参数非法返回 nullptr。
const uint32_t* gfx64_wall_surface_of64(const uint32_t* px, int w, int h, int mode,
                                        uint32_t* dst, int dst_w, int dst_h) {
    if (!px || w <= 0 || h <= 0 || !dst || dst_w <= 0 || dst_h <= 0) return nullptr;
    if (mode < 0 || mode >= GFX64_WALL_MODE_COUNT) mode = GFX64_WALL_FILL;
    const Theme64Tokens* t = theme64_tokens64();
    int dx = 0, dy = 0, dw = dst_w, dh = dst_h, num = 1000, den = 1000, tx = 1, ty = 1;
    wall_geom64(w, h, mode, dst_w, dst_h, &dx, &dy, &dw, &dh, &num, &den, &tx, &ty);
    (void)num; (void)den; (void)tx; (void)ty;
    // 1) 底色（留白）
    for (uint64_t i = 0; i < (uint64_t)dst_w * (uint64_t)dst_h; i++) dst[i] = t->desktop_base;
    // 2) 铺图（行常量在 x 循环外算一次，与 wall_compose64 同一写法）
    const bool tile = (mode == GFX64_WALL_TILE);
    for (int y = 0; y < dst_h; y++) {
        if (!tile && (y < dy || y >= dy + dh)) continue;
        uint32_t* row = dst + (uint64_t)y * dst_w;
        int sy16 = 0;
        if (tile) {
            int sy = (y - dy) % h; if (sy < 0) sy += h;
            sy16 = sy << 16;
        } else {
            sy16 = (int)(((int64_t)(y - dy) * h << 16) / dh);
        }
        for (int x = 0; x < dst_w; x++) {
            if (!tile && (x < dx || x >= dx + dw)) continue;
            int sx16;
            if (tile) {
                int sx = (x - dx) % w; if (sx < 0) sx += w;
                sx16 = sx << 16;
            } else {
                sx16 = (int)(((int64_t)(x - dx) * w << 16) / dw);
            }
            row[x] = src_sample_of64(px, w, h, sx16, sy16);
        }
    }
    return dst;
}
static void wall_compose64() {
    const int W = fb_width(), H = fb_height();
    if (!g_wallpx || g_wallw <= 0 || g_wallh <= 0 || W <= 0 || H <= 0) return;
    if (g_sw != W || g_sh != H) {
        if (g_surface) { kfree_64(g_surface); g_surface = nullptr; }
        if (g_surface_blur) { kfree_64(g_surface_blur); g_surface_blur = nullptr; }
        g_sw = W; g_sh = H;
        g_surface = (uint32_t*)kmalloc_64((uint64_t)W * H * 4);
        g_surface_blur = (uint32_t*)kmalloc_64((uint64_t)W * H * 4);
    }
    if (!g_surface) return;
    const Theme64Tokens* t = theme64_tokens64();
    const uint64_t t0 = ticks64();
    int dx = 0, dy = 0, dw = W, dh = H, num = 1000, den = 1000, tiles_x = 1, tiles_y = 1;
    const int mode = g_mode;
    // ★ v0.12.13：几何计算抽到 wall_geom64()（锁屏/桌面共用，见 gfx64_wall_surface_of64）
    wall_geom64(g_wallw, g_wallh, mode, W, H, &dx, &dy, &dw, &dh, &num, &den, &tiles_x, &tiles_y);
    // 1) 底色（留白）
    for (uint64_t i = 0; i < (uint64_t)W * H; i++) g_surface[i] = t->desktop_base;
    // 2) 铺图
    const bool tile = (mode == GFX64_WALL_TILE);
    // ★ 性能：行常量（sy16/sy）在 x 循环外算一次 —— 原来每个像素都要做一次 64 位除法
    //   （1280x800 就是 100 万次；QEMU TCG 下占可见比例），值不变。
    for (int y = 0; y < H; y++) {
        // ★ 平铺模式：图块会**重复**到 dst 之外，所以不能按 dst 裁剪（否则右边/下边留底色）
        if (!tile && (y < dy || y >= dy + dh)) continue;
        uint32_t* row = g_surface + (uint64_t)y * W;
        int sy16 = 0;
        if (tile) {
            int sy = (y - dy) % g_wallh; if (sy < 0) sy += g_wallh;
            sy16 = sy << 16;
        } else {
            sy16 = (int)(((int64_t)(y - dy) * g_wallh << 16) / dh);
        }
        for (int x = 0; x < W; x++) {
            if (!tile && (x < dx || x >= dx + dw)) continue;
            int sx16;
            if (tile) {
                int sx = (x - dx) % g_wallw; if (sx < 0) sx += g_wallw;
                sx16 = sx << 16;
            } else {
                sx16 = (int)(((int64_t)(x - dx) * g_wallw << 16) / dw);
            }
            row[x] = src_sample64(sx16, sy16);
        }
    }
    const uint64_t t1 = ticks64();
    log_wall_geom64(mode, dx, dy, dw, dh, num, den, tiles_x, tiles_y);
    // 3) 墙纸模糊：**只算一次**（背景层玻璃 = r=Token 24）
    if (g_surface_blur) {
        for (uint64_t i = 0; i < (uint64_t)W * H; i++) g_surface_blur[i] = g_surface[i];
        const uint64_t t_blur0 = ticks64();
        box_blur_buf64(g_surface_blur, W, H, THEME64_BLUR_BACKDROP);
        g_wall_blur_ticks = ticks64() - t_blur0;
        g_wall_compose_ticks = t1 - t0;
        dbg64_line_begin64();
        dbg64_str("[GFX64] wall blur once r=");
        dbg64_dec((uint64_t)THEME64_BLUR_BACKDROP);
        dbg64_str(" src=");
        dbg64_dec((uint64_t)W); dbg64_str("x"); dbg64_dec((uint64_t)H);
        dbg64_str(" compose_ticks=");
        dbg64_dec((uint64_t)(t1 - t0));
        dbg64_str(" blur_ticks=");
        dbg64_dec(g_wall_blur_ticks);
        dbg64_str(" ticks=");
        dbg64_dec((uint64_t)(ticks64() - t0));
        dbg64_str(" builds=");
        dbg64_dec(++g_wall_build_count);
        dbg64_nl();
        dbg64_line_end64();
        // 真模糊证据：同一块区域（Dock 背后）在原图与模糊图上的局部方差
        const int vx = (W - 600) / 2, vy = H - THEME64_DOCK_MARGIN - THEME64_DOCK_H;
        const uint64_t vs = gfx64_var64(g_surface, W, vx, vy, 32, 32);
        const uint64_t vd = gfx64_var64(g_surface_blur, W, vx, vy, 32, 32);
        dbg64_line_begin64();
        dbg64_str("[GFX64] blur tile x=");
        dbg64_dec((uint64_t)vx);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)vy);
        dbg64_str(" wh=32x32 var_src=");
        dbg64_dec(vs);
        dbg64_str(" var_dst=");
        dbg64_dec(vd);
        dbg64_nl();
        dbg64_line_end64();
    }
    g_surface_valid = true;
    g_surface_theme = theme64_id64();
    g_surface_mode = g_mode;
    g_surface_src = g_wallpx;
}

static void wall_ensure64() {
    if (!g_wallpx) gfx64_wall_build_default64();
    if (!g_surface_valid || g_surface_theme != theme64_id64() || g_surface_mode != g_mode ||
        g_surface_src != g_wallpx || g_sw != fb_width() || g_sh != fb_height()) {
        panic64_watchdog_pause64();
        const uint64_t t_ensure0 = ticks64();
        // ★ 整屏壁纸 + 模糊面重建在 QEMU TCG 下单次要几秒（切主题/切适应模式都会走这里），
        //   而 GUI 帧心跳的看门狗阈值只有 5s —— 这是**正常的长操作**，不是卡死。
        //   照 kernel/terminal64.cpp 对"大文件 I/O 长操作"的既有做法：暂停看门狗，做完再恢复
        //   （pause/unpause 都会刷新 kick 时间）。不这么做时，主题切换在 TCG 下会偶发
        //   [WD64] watchdog fire stale≈5.1s -> [PANIC64] WATCHDOG_TIMEOUT（本批实测踩到）。
        // 主题变了 → 内置壁纸要按新主题重生成（文件壁纸不受主题影响）
        uint64_t t_build = 0;
        if (g_wall_desc && g_wall_desc[0] == 'b' && g_surface_theme != theme64_id64()) {
            const uint64_t tb = ticks64();
            gfx64_wall_build_default64();
            t_build = ticks64() - tb;
            g_wall_log_budget = 12;
        }
        wall_compose64();
        const uint64_t t_ensure = ticks64() - t_ensure0;
        panic64_watchdog_unpause64();
        dbg64_line_begin64();
        dbg64_str("[GFX64] wall ensure rebuild=1 build_ticks=");
        dbg64_dec(t_build);
        dbg64_str(" compose_ticks=");
        dbg64_dec(g_wall_compose_ticks);
        dbg64_str(" blur_ticks=");
        dbg64_dec(g_wall_blur_ticks);
        dbg64_str(" total_ticks=");
        dbg64_dec(t_ensure);
        dbg64_str(" markers_drawn=");
        dbg64_dec(g_wall_markers_drawn);
        dbg64_str(" src_wh=");
        dbg64_dec((uint64_t)g_wallw); dbg64_str("x"); dbg64_dec((uint64_t)g_wallh);
        dbg64_str(" mode=");
        dbg64_dec((uint64_t)g_mode);
        dbg64_nl();
        dbg64_line_end64();
    }
}

const uint32_t* gfx64_wall_surface64(int* w, int* h) {
    wall_ensure64();
    if (w) *w = g_sw;
    if (h) *h = g_sh;
    return g_surface_valid ? g_surface : nullptr;
}
const uint32_t* gfx64_wall_blur64(int* w, int* h) {
    wall_ensure64();
    if (w) *w = g_sw;
    if (h) *h = g_sh;
    return g_surface_valid ? g_surface_blur : nullptr;
}

void gfx64_wall_draw64(int x, int y, int w, int h) {
    wall_ensure64();
    if (!g_surface_valid) return;
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!rect_clip64(&x0, &y0, &ww, &hh)) return;
    uint32_t* px = canvas64();
    for (int yy = y0; yy < y0 + hh; yy++) {
        const uint32_t* src = g_surface + (uint64_t)yy * g_sw + x0;
        uint32_t* dst = px + (uint64_t)yy * g_fw + x0;
        for (int i = 0; i < ww; i++) dst[i] = src[i];
    }
    // ★ v0.9.35 诊断（前 3 次）：把这次**真正写进去**的像素打出来 —— 用来在 QEMU/VMware 之间
    //   对比"壁纸到底有没有落进后备缓冲"。只在有 /etc/gpu3d_probe 的取证启动里才会被读到（见 fb.h）。
    {
        static int wp_dbg_n = 0;
        if (wp_dbg_n < 3) {
            wp_dbg_n++;
            const uint32_t sv = g_surface[(uint64_t)y0 * g_sw + x0] & 0x00FFFFFFu;
            const uint32_t dv = px[(uint64_t)y0 * g_fw + x0] & 0x00FFFFFFu;
            dbg64_line_begin64();
            dbg64_str("[GFX64] wall draw n="); dbg64_dec((uint64_t)wp_dbg_n);
            dbg64_str(" req=");  dbg64_dec((uint64_t)x);   dbg64_str(","); dbg64_dec((uint64_t)y);
            dbg64_str(" ");      dbg64_dec((uint64_t)w);   dbg64_str("x"); dbg64_dec((uint64_t)h);
            dbg64_str(" -> ");   dbg64_dec((uint64_t)x0);  dbg64_str(","); dbg64_dec((uint64_t)y0);
            dbg64_str(" ");      dbg64_dec((uint64_t)ww);  dbg64_str("x"); dbg64_dec((uint64_t)hh);
            dbg64_str(" sw=");   dbg64_dec((uint64_t)g_sw);
            dbg64_str(" src_px=");  dbg64_hex64((uint64_t)sv);
            dbg64_str(" dst_px=");  dbg64_hex64((uint64_t)dv);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
}

void gfx64_wall_set_mode64(int mode, const char* why) {
    if (mode < 0 || mode >= GFX64_WALL_MODE_COUNT) return;
    g_mode = mode;
    g_mode_cfg = mode;
    cfg64_set_wall_mode64(mode);
    gfx64_wall_invalidate64();
    g_wall_log_budget = 12;
    dbg64_line_begin64();
    dbg64_str("[GFX64] switch wall mode=");
    dbg64_dec((uint64_t)mode);
    dbg64_str(" name=");
    dbg64_str(mode_name64(mode));
    dbg64_str(" why=");
    dbg64_str(why ? why : "?");
    dbg64_str(" persisted=cfg64.ui.wall.mode");
    dbg64_nl();
    dbg64_line_end64();
}

int gfx64_wall_tick64() {
    if (g_mode_cfg < 0) {
        const int m = cfg64_wall_mode64();
        if (m != g_mode) {
            g_mode = m;
            g_mode_cfg = m;
            gfx64_wall_invalidate64();
            dbg64_line_begin64();
            dbg64_str("[GFX64] switch wall mode=");
            dbg64_dec((uint64_t)m);
            dbg64_str(" name=");
            dbg64_str(mode_name64(m));
            dbg64_str(" why=cfg hotkey/db");
            dbg64_nl();
            dbg64_line_end64();
            return 1;
        }
        // ★ 缺陷 5：首次读到 cfg 就把 g_mode_cfg 固定下来（g_mode 与 cfg 相同的情况）——
        //   否则 g_mode_cfg 永远是 -1，下面的"cfg 变了 / 标记开关变了"两条检查都走不到。
        //   （原来只有"cfg != 当前模式"才会置 g_mode_cfg，导致这两条检查在这条路径上永不生效。）
        g_mode_cfg = m;
    }
    const int m = cfg64_wall_mode64();
    if (m != g_mode_cfg && m >= 0 && m < GFX64_WALL_MODE_COUNT) {
        g_mode = m; g_mode_cfg = m;
        gfx64_wall_invalidate64();
        dbg64_line_begin64();
        dbg64_str("[GFX64] switch wall mode=");
        dbg64_dec((uint64_t)m);
        dbg64_str(" name=");
        dbg64_str(mode_name64(m));
        dbg64_str(" why=cfg");
        dbg64_nl();
        dbg64_line_end64();
        return 1;
    }
    // ★ 缺陷 5：`ui.wall.markers` 开关变了 -> 内置兜底壁纸要重建（四角定位标记只在测试里开）。
    //   只在"用的是内置壁纸"时重建（文件壁纸里没有标记，重建没意义）。
    if (g_markers_cfg < 0) g_markers_cfg = cfg64_wall_markers64();
    {
        const int wm = cfg64_wall_markers64();
        if (wm != g_markers_cfg && g_wall_desc && g_wall_desc[0] == 'b') {
            const int prev = g_markers_cfg;
            g_markers_cfg = wm;
            gfx64_wall_build_default64();
            gfx64_wall_invalidate64();
            dbg64_line_begin64();
            dbg64_str("[GFX64] wall markers cfg ");
            dbg64_dec((uint64_t)(prev != 0 ? 1 : 0));
            dbg64_str("->");
            dbg64_dec((uint64_t)(wm != 0 ? 1 : 0));
            dbg64_str(" (ui.wall.markers; default 0 = invisible)");
            dbg64_nl();
            dbg64_line_end64();
            return 1;
        }
        g_markers_cfg = wm;
    }
    return 0;
}

// ==================== 度量 // 圆角裁切：方形客户区的窗口要用它把 4 个"圆角外"的像素补回 backdrop（layer 0 = 预模糊壁纸）采样。
// 只在 cov < 255 的像素上动手：内部像素与 1px 边框原样保留。
void gfx64_corner_cut64(int x, int y, int w, int h, int r, int layer) {
    if (r <= 0 || w <= 2 * r || h <= 2 * r) return;
    const uint8_t* tab = cov_table64(r);
    if (!tab) return;
    int bw = 0, bh = 0;
    const uint32_t* back = gfx64_wall_blur64(&bw, &bh);
    if (!back) return;
    (void)layer;
    uint32_t* px = canvas64();
    int cx, cy, cw, ch;
    clip_get64(&cx, &cy, &cw, &ch);
    for (int c = 0; c < 4; c++) {
        const int ox = (c & 1) ? (x + w - r) : x;
        const int oy = (c & 2) ? (y + h - r) : y;
        for (int j = 0; j < r; j++) {
            const int sy = oy + j;
            if (sy < cy || sy >= cy + ch) continue;
            uint32_t* row = px + (uint64_t)sy * g_fw;
            for (int i = 0; i < r; i++) {
                const int sx = ox + i;
                if (sx < cx || sx >= cx + cw) continue;
                int cov;
                if (c == 0)      cov = tab[j * r + i];
                else if (c == 1) cov = tab[j * r + (r - 1 - i)];
                else if (c == 2) cov = tab[(r - 1 - j) * r + i];
                else             cov = tab[(r - 1 - j) * r + (r - 1 - i)];
                if (cov >= 255) continue;
                const int covr = 255 - cov;
                uint32_t out = row[sx];
                if (sx < bw && sy < bh) {
                    const uint32_t src = back[(uint64_t)sy * bw + sx];
                    if (cov <= 0) out = src;
                    else out = blend_c64(out, src, covr);
                } else if (cov <= 0) {
                    out = theme64_tokens64()->desktop_base;
                }
                row[sx] = out;
            }
        }
    }
}

// ==================== 度量 / 报告 ====================
uint64_t gfx64_var64(const uint32_t* px, int stride, int x, int y, int w, int h) {
    if (!px) return 0;
    int64_t sum = 0, sum2 = 0;
    int n = 0;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            const int g = cc_g(px[(uint64_t)(y + j) * stride + (x + i)]);
            sum += g;
            sum2 += (int64_t)g * g;
            n++;
        }
    }
    if (n <= 0) return 0;
    const int64_t mean = sum / n;
    int64_t var = sum2 / n - mean * mean;
    if (var < 0) var = 0;
    return (uint64_t)(var * 100);
}

void gfx64_report64(const char* tag) {
    dbg64_line_begin64();
    dbg64_str("[GFX64] cache");
    if (tag && tag[0]) { dbg64_str(" tag="); dbg64_str(tag); }
    dbg64_str(" blur_hit=");
    dbg64_dec((uint64_t)g_blur_hit);
    dbg64_str(" blur_miss=");
    dbg64_dec((uint64_t)g_blur_miss);
    dbg64_str(" shadow_hit=");
    dbg64_dec((uint64_t)g_sh_hit);
    dbg64_str(" shadow_miss=");
    dbg64_dec((uint64_t)g_sh_miss);
    dbg64_str(" wall_builds=");
    dbg64_dec(g_wall_build_count);
    dbg64_str(" wall_mode=");
    dbg64_str(mode_name64(g_mode));
    dbg64_str(" wall_src=");
    dbg64_str(g_wall_desc ? g_wall_desc : "?");
    dbg64_str(" surface=");
    dbg64_dec((uint64_t)fb_width());
    dbg64_str("x");
    dbg64_dec((uint64_t)fb_height());
    dbg64_nl();
    dbg64_line_end64();
}

// ==== v0.11.6 append: 顶部两角 90° 弧（标题带玻璃 + 圆角裁切）====
// 用户点名的渲染 bug（原文）：
//   "所有程序窗口的左上角和右上角应该为两角圆（只取一个整圆四等分里的第 1 份贴左上角、
//    第 2 份贴右上角，两段都是 90 度弧，共用同一个半径 r…底边保持全宽直线）。
//    当前的错：标题栏被当成独立图形单独画圆角，把第 1、第 2 份各自撑成 180 度半圆端帽，
//    半径吃到标题栏半高。"
// 根因：gfx64_glass64() 对标题带（高 27px）做**四角**圆角时把 r 夹到 h/2（=13），
//   于是左右两块各自成半圆端帽、底边两角也被啃掉。
// 修法：新增"只有上面两角是弧"的两个原语，调用点换成它们，r 一律用 THEME64_R_WINDOW。
static int gfxtop_cov64(const uint8_t* tab, int r, int w, int dx, int dy) {
    if (dy >= r) return 255;                        // 弧以下：整行满覆盖（底部两角保持直角）
    if (dx < r) return tab[dy * r + dx];            // 左上：圆的第 1 个四等分
    if (dx >= w - r) return tab[dy * r + (r - 1 - (dx - (w - r)))];   // 右上：第 2 个四等分
    return 255;                                     // 顶边中间的直线段
}

// 标题带毛玻璃：只有上面两角圆（下面两角直角）。参数与 gfx64_glass64 的 tint/alpha/layer 同义。
void gfx64_glass_top64(int x, int y, int w, int h, int r, int layer, uint32_t tint, int alpha,
                       const Theme64Tokens* t) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h) r = h;                               // ★ 不再夹到 h/2 —— 这正是"半圆端帽"的来源
    int x0 = x, y0 = y, ww = w, hh = h;
    if (!rect_clip64(&x0, &y0, &ww, &hh)) return;
    const uint32_t* back = nullptr;
    int bw = 0, bh = 0, bx = 0, by = 0;
    if (layer == 0) {
        back = gfx64_wall_blur64(&bw, &bh);
        bx = 0; by = 0;
    } else {
        const int br = THEME64_BLUR_CONTENT;
        back = panel_blur64(x - 2, y - 2, w + 4, h + 4, br);
        bw = w + 4; bh = h + 4; bx = x - 2; by = y - 2;
    }
    const Theme64Tokens* tk = t ? t : theme64_tokens64();
    uint32_t* px = canvas64();
    const uint8_t* tab = cov_table64(r);
    for (int yy = y0; yy < y0 + hh; yy++) {
        uint32_t* row = px + (uint64_t)yy * g_fw;
        const int dy = yy - y;
        for (int xx = x0; xx < x0 + ww; xx++) {
            const int dx = xx - x;
            const int cov = tab ? gfxtop_cov64(tab, r, w, dx, dy) : 255;
            if (cov <= 0) continue;
            uint32_t src = tk->desktop_base;
            if (back) {
                const int sx = xx - bx, sy = yy - by;
                if (sx >= 0 && sy >= 0 && sx < bw && sy < bh) src = back[(uint64_t)sy * bw + sx];
            }
            const uint32_t glass = blend_c64(src, tint, alpha);
            if (cov >= 255) row[xx] = glass;
            else row[xx] = blend_c64(row[xx], glass, cov);
        }
    }
}

// 圆角裁切（按位选角）：mask bit0 左上 / bit1 右上 / bit2 左下 / bit3 右下。
// 与 gfx64_corner_cut64 逐像素同一套覆盖表，只是可以只切上面两角。
void gfx64_corner_cut_mask64(int x, int y, int w, int h, int r, int mask, int layer) {
    if (r <= 0 || w <= 2 * r || h <= 2 * r) return;
    const uint8_t* tab = cov_table64(r);
    if (!tab) return;
    int bw = 0, bh = 0;
    const uint32_t* back = gfx64_wall_blur64(&bw, &bh);
    if (!back) return;
    (void)layer;
    uint32_t* px = canvas64();
    int cx, cy, cw, ch;
    clip_get64(&cx, &cy, &cw, &ch);
    for (int c = 0; c < 4; c++) {
        if (!(mask & (1 << c))) continue;
        const int ox = (c & 1) ? (x + w - r) : x;
        const int oy = (c & 2) ? (y + h - r) : y;
        for (int j = 0; j < r; j++) {
            const int sy = oy + j;
            if (sy < cy || sy >= cy + ch) continue;
            uint32_t* row = px + (uint64_t)sy * g_fw;
            for (int i = 0; i < r; i++) {
                const int sx = ox + i;
                if (sx < cx || sx >= cx + cw) continue;
                int cov;
                if (c == 0)      cov = tab[j * r + i];
                else if (c == 1) cov = tab[j * r + (r - 1 - i)];
                else if (c == 2) cov = tab[(r - 1 - j) * r + i];
                else             cov = tab[(r - 1 - j) * r + (r - 1 - i)];
                if (cov >= 255) continue;
                const int covr = 255 - cov;
                uint32_t out = row[sx];
                if (sx < bw && sy < bh) {
                    const uint32_t src = back[(uint64_t)sy * bw + sx];
                    if (cov <= 0) out = src;
                    else out = blend_c64(out, src, covr);
                } else if (cov <= 0) {
                    out = theme64_tokens64()->desktop_base;
                }
                row[sx] = out;
            }
        }
    }
}
