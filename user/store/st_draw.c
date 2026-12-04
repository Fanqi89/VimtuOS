/* st_draw.c - ★ v0.12.19：商店的绘制原语 + 脏矩形累积
 *
 * 全部是**直接写自家 shm 画布**（CPU 渲染，无 GPU、无后端）。每条原语都自带裁剪：
 * 画到画布外一个像素都不写 —— 因为 font_draw_text / 矩形填充在这里是裸指针写，
 * 越界就是踩别的映射。
 *
 * 脏矩形只维护**包围盒**（struct StDirty 的注释说明了为什么不是多矩形）：
 *   内核 wl_surface_damage 两次之间并成 bbox，合成器也只吃一个矩形。
 * 所以"局部重绘"在这里是硬事实：滚动只重画列表区（高度 478 < 窗口 560），
 * 侧栏/顶栏/状态栏一个像素都不碰 → st_flush 交出去的 damage 高度就是 478。
 */
#include "st.h"

/* ---------------- 脏矩形 ---------------- */
void st_dirty_reset(struct StDirty* d) {
    d->n = 0;
    d->x0 = d->y0 = 0x7FFFFFFF;
    d->x1 = d->y1 = -1;
}

int st_dirty_empty(const struct StDirty* d) { return d->n == 0; }
int st_dirty_w(const struct StDirty* d) { return d->n ? (d->x1 - d->x0) : 0; }
int st_dirty_h(const struct StDirty* d) { return d->n ? (d->y1 - d->y0) : 0; }

/* ★ v0.14.1：这里**不再**夹到 ST_W/ST_H（窗口尺寸运行时可变，这个函数看不到 a）。
 *   add 时只把左上角夹到 >=0（bbox 的 min 必须有意义），右/下边界在 st_flush 里按
 *   当前 a->cv.w/h 夹一次（交出去的 damage 因此永远是合法的）。
 *   900×560 下与原实现**逐值等价**：几何派生量本来就落在窗口内，原来的夹取一次都没生效过。 */
void st_dirty_add(struct StDirty* d, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= x1 || y >= y1) return;
    if (d->n == 0) { d->x0 = x; d->y0 = y; d->x1 = x1; d->y1 = y1; d->n = 1; return; }
    if (x < d->x0) d->x0 = x;
    if (y < d->y0) d->y0 = y;
    if (x1 > d->x1) d->x1 = x1;
    if (y1 > d->y1) d->y1 = y1;
    d->n++;
}

/* ---------------- 基础原语 ---------------- */
static inline int cl(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* ★ v0.14.1：画布宽度/高度 = **当前窗口尺寸**（a->cv.w / a->cv.h），不是编译期常量 ——
 *   合成器按 surface 的 w/h 取像素（每行 w 个 uint32），所以**行距就是 cv.w**。
 *   夹取用同一对值，越界一个像素都不写。 */
void st_fill(struct StApp* a, int x, int y, int w, int h, uint32_t color) {
    if (!a->px) return;
    const int cw = a->cv.w, ch = a->cv.h;
    const int x0 = cl(x, 0, cw), y0 = cl(y, 0, ch);
    const int x1 = cl(x + w, 0, cw), y1 = cl(y + h, 0, ch);
    if (x0 >= x1 || y0 >= y1) return;
    const uint32_t c = color | 0xFF000000u;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* p = a->px + (unsigned long)yy * (unsigned long)cw;
        for (int xx = x0; xx < x1; xx++) p[xx] = c;
    }
}

/* 1px 边框（只画四条边，不填内部） */
void st_rect(struct StApp* a, int x, int y, int w, int h, uint32_t color) {
    st_fill(a, x, y, w, 1, color);
    st_fill(a, x, y + h - 1, w, 1, color);
    st_fill(a, x, y, 1, h, color);
    st_fill(a, x + w - 1, y, 1, h, color);
}

/* 圆角矩形的行内缩进（整数算术，无浮点；本内核用户态默认不开 FP） */
static int round_inset(int r, int y, int h) {
    int dy;
    if (y < r)               dy = r - y - 1;
    else if (y >= h - r)     dy = y - (h - r);
    else                     return 0;
    if (dy < 0) dy = 0;
    /* 找最小的 i 使 (r-dy)^2 + (r-i)^2 <= r^2，即该行从 i 起才在圆内 */
    for (int i = 0; i <= r; i++) {
        const int a = r - dy, b = r - i;
        if (a * a + b * b <= r * r) return i;
    }
    return r;
}

void st_round(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color) {
    if (r <= 1 || w < 2 * r + 2 || h < 2 * r + 2) { st_fill(a, x, y, w, h, color); return; }
    for (int yy = 0; yy < h; yy++) {
        const int ins = round_inset(r, yy, h);
        st_fill(a, x + ins, y + yy, w - 2 * ins, 1, color);
    }
}


/* 竖向渐变（顶栏用；逐行 lerp，纯整数） */
void st_vgrad(struct StApp* a, int x, int y, int w, int h, uint32_t c0, uint32_t c1) {
    if (h <= 0) return;
    for (int i = 0; i < h; i++) {
        const int t = (i * 255) / (h > 1 ? (h - 1) : 1);
        const int r0 = (int)((c0 >> 16) & 0xFF), g0 = (int)((c0 >> 8) & 0xFF), b0 = (int)(c0 & 0xFF);
        const int r1 = (int)((c1 >> 16) & 0xFF), g1 = (int)((c1 >> 8) & 0xFF), b1 = (int)(c1 & 0xFF);
        const int r = r0 + ((r1 - r0) * t) / 255;
        const int g = g0 + ((g1 - g0) * t) / 255;
        const int b = b0 + ((b1 - b0) * t) / 255;
        st_fill(a, x, y + i, w, 1, 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
    }
}

/* ---------------- 文字 ---------------- */
int st_text_w(struct StApp* a, const char* s, int px) {
    if (!a->font || !s) return 0;
    return font64_text_width(a->font, s, px);
}

void st_text(struct StApp* a, int x, int y, const char* s, int px, uint32_t color) {
    if (!a->font || !s || !s[0]) return;
    if (y < 0 || y + px + 6 > a->cv.h) return;      /* 窗口高：运行时值（原 ST_H=560） */
    (void)font_draw_text(a->font, &a->cv, x, y, s, px, color);
}

void st_round_line(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color) {
    if (r <= 1 || w < 2 * r + 2 || h < 2 * r + 2) { st_rect(a, x, y, w, h, color); return; }
    for (int yy = 0; yy < h; yy++) {
        const int ins = round_inset(r, yy, h);
        if (yy < r || yy >= h - r) {
            st_fill(a, x + ins, y + yy, w - 2 * ins, 1, color);   /* 圆角段：整行画（就是轮廓本身） */
        } else {
            st_fill(a, x, y + yy, 1, 1, color);                   /* 直边段：只画左右两条 1px */
            st_fill(a, x + w - 1, y + yy, 1, 1, color);
        }
    }
}

/* 裁剪到 maxw：逐码点累计推进，超了就截断并补 "..."（按 font64 的推进口径，不做 kerning） */
void st_text_fit(struct StApp* a, int x, int y, int maxw, const char* s, int px, uint32_t color) {
    if (!a->font || !s || !s[0] || maxw <= 4) return;
    const int full = font64_text_width(a->font, s, px);
    if (full <= maxw) { st_text(a, x, y, s, px, color); return; }
    /* ★ v0.14.0：缓冲按 vp_idx.h 的 summary 上限（VPIDX_SUM=96）开，并**给 "..." 留 4 字节**。
     *   旧版按 ST_SUM_MAX(81)+8 开：索引记录的 summary 最长可到 95 字节，
     *   真按 88 字节填满再补三个点就会越界写 2 字节 —— 这里连同守卫一起修掉。 */
    char buf[VPIDX_SUM + 8];
    int acc = 0, o = 0;
    const int reserve = font64_text_width(a->font, "...", px);
    const char* p = s;
    while (*p) {
        int adv = 1;
        const uint32_t cp = (uint32_t)font64_utf8_decode(p, &adv);
        if (!cp || adv <= 0) break;
        const int w = font64_advance(a->font, cp, px);
        if (acc + w > maxw - reserve) break;
        if (o + adv >= (int)sizeof(buf) - 4) break;
        for (int i = 0; i < adv; i++) buf[o++] = p[i];
        acc += w;
        p += adv;
    }
    buf[o++] = '.'; buf[o++] = '.'; buf[o++] = '.';
    buf[o] = 0;
    st_text(a, x, y, buf, px, color);
}

/* ==================== 位图原语（★ v0.14.1：卡片真图标）====================
 * 纪律：**纯整数**，不新增浮点、不碰 SSE（本文件在 build_store.sh 里是 -mno-sse*-mno-sse2*）。
 * 缩放口径 = 最近邻：目标区就是 ST_CARD_ICON(40×40)，源图 ≤256×256；双线性要权重表/乘累加，
 * 而 40×40 的卡片图标看不出差别 —— 选最近邻是**能用整数写清楚**的那一个。
 * 混合口径 = 整数 alpha（与 st_fill/st_vgrad 的整色口径一致）：
 *   d = (s*a + d*(255-a) + 127) / 255；a=255 直接覆盖（省 3 次乘法）。
 */
/* ★ v0.14.1：最近邻缩放（纯函数，不碰画布）—— 输出**统一 RGBA**。
 *   st_blit_fit（画到屏幕）与 st_img.c（解码后立刻缩进缓存槽）都调它，缩放口径只有这一份。
 *   整数算术：sx = x*sw/dw，sy = y*sh/dh（不引入浮点、不用 SSE）。 */
void st_scale_nn_rgba(uint8_t* dst, int dw, int dh,
                      const uint8_t* src, int sw, int sh, int comp) {
    if (!dst || !src || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    if (comp != 3 && comp != 4) return;
    for (int y = 0; y < dh; y++) {
        const int sy = (int)(((long)y * sh) / dh);
        const uint8_t* srow = src + (long)sy * sw * comp;
        uint8_t* drow = dst + (long)y * dw * 4;
        for (int x = 0; x < dw; x++) {
            const int sx = (int)(((long)x * sw) / dw);
            const uint8_t* s = srow + (long)sx * comp;
            drow[x * 4 + 0] = s[0];
            drow[x * 4 + 1] = s[1];
            drow[x * 4 + 2] = s[2];
            drow[x * 4 + 3] = (comp == 4) ? s[3] : 255;
        }
    }
}

void st_blit_fit(struct StApp* a, int dx, int dy, int dw, int dh,
                 const uint8_t* px, int sw, int sh, int comp) {
    if (!a->px || !px || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (comp != 3 && comp != 4) return;
    for (int y = 0; y < dh; y++) {
        const int ty = dy + y;
        const int cw = a->cv.w, ch = a->cv.h;      /* ★ 运行时画布尺寸（行距 = cv.w） */
        if (ty < 0 || ty >= ch) continue;
        const int sy = (int)(((long)y * sh) / dh);                 /* 最近邻（整数除法） */
        uint32_t* drow = a->px + (unsigned long)ty * (unsigned long)cw;
        for (int x = 0; x < dw; x++) {
            const int tx = dx + x;
            if (tx < 0 || tx >= cw) continue;
            const int sx = (int)(((long)x * sw) / dw);
            const uint8_t* s = px + ((long)sy * sw + sx) * comp;
            const int sr = s[0], sg = s[1], sb = s[2];
            const int sa = (comp == 4) ? s[3] : 255;
            if (sa <= 0) continue;                                 /* 全透明：不写（保留底色） */
            if (sa >= 255) {
                drow[tx] = 0xFF000000u | ((uint32_t)sr << 16) | ((uint32_t)sg << 8) | (uint32_t)sb;
                continue;
            }
            const uint32_t o = drow[tx];
            const int dr = (int)((o >> 16) & 0xFF), dg = (int)((o >> 8) & 0xFF), db = (int)(o & 0xFF);
            const int r = (sr * sa + dr * (255 - sa) + 127) / 255;
            const int g = (sg * sa + dg * (255 - sa) + 127) / 255;
            const int b = (sb * sa + db * (255 - sa) + 127) / 255;
            drow[tx] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

/* 圆角遮罩：把圆角矩形**之外**的四个角填成 color。
 * 用途：真图标是"方"的，卡片上的图标位是 10px 圆角 —— 先 blit 再把这四个角盖回卡片底色，
 * 几何与 st_round 逐行一致（同一个 round_inset），所以贴上去的圆角和色块时代的圆角完全对齐。 */
void st_round_cut(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color) {
    if (r <= 1 || w < 2 * r + 2 || h < 2 * r + 2) return;
    for (int yy = 0; yy < h; yy++) {
        const int ins = round_inset(r, yy, h);
        if (ins <= 0) continue;
        st_fill(a, x, y + yy, ins, 1, color);                    /* 左侧圆角缺口 */
        st_fill(a, x + w - ins, y + yy, ins, 1, color);           /* 右侧圆角缺口 */
    }
}

/* 估算折行行数（详情面板按它算高度；口径与绘制一致 = 累计推进 <= maxw） */
int st_wrap_lines(struct StApp* a, const char* s, int px, int maxw) {
    if (!a->font || !s || !s[0]) return 1;
    int lines = 1, acc = 0;
    const char* p = s;
    while (*p) {
        int adv = 1;
        const uint32_t cp = (uint32_t)font64_utf8_decode(p, &adv);
        if (!cp || adv <= 0) break;
        const int w = font64_advance(a->font, cp, px);
        if (acc + w > maxw) { lines++; acc = 0; }
        acc += w;
        p += adv;
    }
    return lines;
}

/* 十进制整数 -> "1234" + 可选后缀（本 libc 的 printf 能用 %d，这里只是避免拼串时踩行缓冲） */
void st_digits(char* out, int cap, int v, const char* suffix) {
    char t[12];
    int k = 0, o = 0;
    unsigned x = (v < 0) ? (unsigned)(-v) : (unsigned)v;
    if (v < 0 && o < cap - 1) out[o++] = '-';
    if (x == 0) t[k++] = '0';
    while (x && k < (int)sizeof(t)) { t[k++] = (char)('0' + (int)(x % 10u)); x /= 10u; }
    while (k > 0 && o < cap - 1) out[o++] = t[--k];
    if (suffix) for (int i = 0; suffix[i] && o < cap - 1; i++) out[o++] = suffix[i];
    out[o] = 0;
}
