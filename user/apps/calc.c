/* user/apps/calc.c —— ★ v0.14.2 第十七批：内核内「计算器」搬到 ring 3
 *
 * 为什么先搬它：它是内核里**最小、最自足**的一个应用（kernel/calc64.cpp，639 行）——
 *   不碰 VFS、不起线程、不读配置、没有图片，窗口里只有数字和按钮。
 *   按 docs/内核边界与架构规则.md 的宪法（"内核不再添加新功能，新功能一律加在用户态"）与
 *   §2 外置顺序（内置应用先于 GUI 专用），第二个搬的才是 terminal64/settings64。
 *
 * 内核侧只留「传话 + 递东西」：wl surface / shm 缓冲 / seat 事件 —— 决定"长什么样"的活
 *   （窗口尺寸、按钮网格、命中判定、状态机、数字字形）全在这份用户态代码里。
 *
 * 交付纪律与 /bin/fontdemo.elf、/wlclient.elf 相同：**内核二进制里一个字节都不加**，
 *   产物只落 build64/calc.elf，由 tools/fontdemo_pack_win.py 装进系统卷的 /bin/calc.elf。
 *   文件必须 <= 64 KiB（用户窗口老装载区 4GiB..4GiB+64KiB 的上限，打包器会拦）。
 *
 * 为什么不用字库：字库走 font_load + 四份 TTF 子集（约 300 页 mmap + 1 MiB 光栅化区），
 *   对一个计算器是纯负担，也把"旧行为对照"搅浑。这里自带 5x7 点阵数字/符号，
 *   于是**没有任何外部依赖**：不读盘、不 fork 合成器、不依赖字库在不在。
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include "vimtu64.h"
#include "wl.h"

#define CW 300
#define CH 420

#define CO_BG      0x001B1F27u
#define CO_BOX     0x00101620u
#define CO_BTN      0x002A3040u
#define CO_BTN_HOT  0x00384255u
#define CO_TXT     0x00FFFFFFu
#define CO_ACCENT  0x000078D7u

static uint32_t* g_px;
static int g_surf;
static int g_shm;

static char g_disp[24];
static long long g_cur;        /* 千分位定标：内部 = 值 x100 */
static long long g_acc;
static char g_op;              /* 0 + - * / */
static int g_entering;
static int g_frac;             /* 已输入的小数位（0..2），-1 = 没有小数点 */

/* ------------------------------------------------------------------ 5x7 点阵 */
/* 每个字形 7 行，每行 5 bit；字表顺序 = "0123456789.-+x/=%C" */
static const unsigned char kGlyph[16][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},   /* 0 */
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},   /* 1 */
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},   /* 2 */
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},   /* 3 */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},   /* 4 */
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},   /* 5 */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},   /* 6 */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},   /* 7 */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},   /* 8 */
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},   /* 9 */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C},   /* . */
    {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00},   /* - */
    {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00},   /* + */
    {0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x00},   /* x */
    {0x03, 0x04, 0x04, 0x04, 0x04, 0x04, 0x03},   /* / */
    {0x00, 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11},   /* = */
};

static int glyph_of(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    switch (c) {
    case '.': return 10;
    case '-': return 11;
    case '+': return 12;
    case 'x': return 13;
    case '/': return 14;
    case '=': return 15;
    default: return -1;                    /* 'C' 与 '%' 不画字形（用文字带过） */
    }
}

static void fill(int x, int y, int w, int h, uint32_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > CW) w = CW - x;
    if (y + h > CH) h = CH - y;
    for (int j = 0; j < h; j++) {
        uint32_t* row = g_px + (y + j) * CW + x;
        for (int i = 0; i < w; i++) row[i] = col;
    }
}

static void glyph(int gx, int gy, int scale, uint32_t col, char c) {
    const int g = glyph_of(c);
    if (g < 0) return;
    for (int r = 0; r < 7; r++) {
        const unsigned char bits = kGlyph[g][r];
        for (int b = 0; b < 5; b++) {
            if (bits & (1u << (4 - b)))
                fill(gx + b * scale, gy + r * scale, scale, scale, col);
        }
    }
}

static int text_w(const char* s, int scale) {
    int n = 0;
    for (; *s; s++) { n += (glyph_of(*s) >= 0 ? 6 : 5) * scale; }
    return n;
}

static void text(int x, int y, const char* s, int scale, uint32_t col) {
    for (; *s; s++) {
        if (glyph_of(*s) >= 0) { glyph(x, y, scale, col, *s); x += 6 * scale; }
        else if (*s == 'C' || *s == '%') {
            /* 这两个只有按钮面上用：画一个 5x7 的空框，够辨认、不引入字形表 */
            for (int i = 0; i < 5 * scale; i++) {
                fill(x + i, y, 1, 7 * scale, col);
                fill(x + i, y + 6 * scale, 1, scale, col);
            }
            fill(x, y, scale, 7 * scale, col);
            fill(x + 4 * scale, y, scale, 7 * scale, col);
            x += 6 * scale;
        } else {
            x += 5 * scale;
        }
    }
}

/* ------------------------------------------------------------------ 布局（全部在用户态决定） */
typedef struct { const char* label; int x, y, w, h; char key; } Btn;

static Btn g_btns[] = {
    { "C",  10, 100, 65, 58, 'C' }, { "N",  81, 100, 65, 58, 'n' }, { "%",  152, 100, 65, 58, '%' }, { "/", 223, 100, 65, 58, '/' },
    { "7",  10, 164, 65, 58, '7' }, { "8",  81, 164, 65, 58, '8' }, { "9",  152, 164, 65, 58, '9' }, { "x", 223, 164, 65, 58, 'x' },
    { "4",  10, 228, 65, 58, '4' }, { "5",  81, 228, 65, 58, '5' }, { "6",  152, 228, 65, 58, '6' }, { "-", 223, 228, 65, 58, '-' },
    { "1",  10, 292, 65, 58, '1' }, { "2",  81, 292, 65, 58, '2' }, { "3",  152, 292, 65, 58, '3' }, { "+", 223, 292, 65, 58, '+' },
    { "0",  10, 356, 136, 58, '0' }, { ".", 152, 356, 65, 58, '.' }, { "=", 223, 356, 65, 58, '=' },
};
#define NB ((int)(sizeof(g_btns) / sizeof(g_btns[0])))

static void fmt_value(char* out, long long v) {          /* v = 值 x100 */
    char tmp[24];
    int n = 0;
    unsigned long long a = (v < 0) ? (unsigned long long)(-v) : (unsigned long long)v;
    unsigned long long ip = a / 100ull;
    const unsigned lo = (unsigned)(a % 100ull);
    if (v < 0) out[n++] = '-';
    char rev[20];
    int r = 0;
    if (ip == 0) rev[r++] = '0';
    while (ip > 0) { rev[r++] = (char)('0' + (int)(ip % 10ull)); ip /= 10ull; }
    while (r > 0) out[n++] = rev[--r];
    if (lo) {
        out[n++] = '.';
        out[n++] = (char)('0' + (int)(lo / 10u));
        if (lo % 10u) out[n++] = (char)('0' + (int)(lo % 10u));
    }
    out[n] = 0;
    (void)tmp;
}

static void sync_disp(void) {
    if (g_entering) fmt_value(g_disp, g_cur);
    else if (g_acc) fmt_value(g_disp, g_acc);
    else { g_disp[0] = '0'; g_disp[1] = 0; }
}

static long long apply(long long a, long long b, char op) {
    switch (op) {
    case '+': return a + b;
    case '-': return a - b;
    case 'x': return (a * b) / 100ll;
    case '/': return (b == 0) ? 0 : (a * 100ll) / b;
    default:  return b;
    }
}

static void on_key(char k) {
    if (k >= '0' && k <= '9') {
        if (g_frac >= 0) {                       /* 输小数 */
            if (g_frac == 0) g_cur = g_cur + (long long)(k - '0') * 10ll;
            else if (g_frac == 1) g_cur = g_cur + (long long)(k - '0');
            if (g_frac < 2) g_frac++;
        } else {
            g_cur = g_cur * 10ll + (long long)(k - '0') * 100ll;
        }
        g_entering = 1;
        return;
    }
    switch (k) {
    case '.': if (g_frac < 0) g_frac = 0; g_entering = 1; return;
    case 'C': g_cur = 0; g_acc = 0; g_op = 0; g_frac = -1; g_entering = 0; return;
    case 'n': g_cur = -g_cur; g_entering = 1; return;
    case '%': g_cur = g_cur / 100ll; g_entering = 1; return;
    case '+': case '-': case 'x': case '/':
        g_acc = g_entering ? apply(g_acc, g_cur, g_op) : g_acc;
        if (!g_entering && !g_acc) g_acc = g_cur;
        g_op = k; g_cur = 0; g_frac = -1; g_entering = 0;
        return;
    case '=':
        g_acc = apply(g_acc, g_cur, g_op);
        g_cur = 0; g_op = 0; g_frac = -1; g_entering = 0;
        return;
    default: return;
    }
}

static void draw(void) {
    fill(0, 0, CW, CH, CO_BG);
    fill(10, 10, CW - 20, 80, CO_BOX);
    /* 显示区：右对齐，字号随长度自适应（12 -> 6 -> 4） */
    int scale = 12;
    while (scale > 3 && text_w(g_disp, scale) > CW - 40) scale -= 2;
    const int tw = text_w(g_disp, scale);
    text(CW - 16 - tw, 10 + (80 - 7 * scale) / 2, g_disp, scale, CO_TXT);
    for (int i = 0; i < NB; i++) {
        const Btn* b = &g_btns[i];
        const int is_op = (b->key == '+' || b->key == '-' || b->key == 'x' ||
                           b->key == '/' || b->key == '=');
        fill(b->x, b->y, b->w, b->h, is_op ? CO_ACCENT : CO_BTN);
        const int s = 4;
        const int lw = text_w(b->label, s);
        text(b->x + (b->w - lw) / 2, b->y + (b->h - 7 * s) / 2, b->label, s, CO_TXT);
    }
}

static int submit(int f) {
    int rc = wl_surface_attach(g_surf, g_shm, 0);
    if (rc == 0) rc = wl_surface_damage(g_surf, 0, 0, CW, CH);
    if (rc == 0) rc = wl_surface_commit(g_surf);
    if (rc == 0) rc = wl_display_dispatch(0, 0, 0);
    printf("[CALC] frame f=%d rc=%d disp=%s\n", f, rc, g_disp);
    (void)fflush(0);
    return rc;
}

int main(void) {
    printf("[CALC] ver=1 pid=%d\n", getpid());

    const int seat = wl_seat_get();
    g_surf = wl_surface_create(CW, CH, V64_WL_FORMAT_XRGB8888);
    g_shm = shm_create((unsigned)(CW * CH * 4));
    printf("[CALC] seat=%d surf=%d shm=%d bytes=%d\n", seat, g_surf, g_shm, CW * CH * 4);
    if (seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[CALC] FAILED seat/surface/shm\n");
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(CW * CH * 4), &va) != 0 || !va) {
        printf("[CALC] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, 1u, "计算器");
    (void)wl_surface_set_app(g_surf, "计算器");
    printf("[CALC] map va=0x%x w=%d h=%d\n", (unsigned)(unsigned long)va, CW, CH);

    g_disp[0] = '0'; g_disp[1] = 0;
    g_frac = -1;
    draw();
    submit(1);

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    int frames = 1;
    int pressed = 0;
    for (int loop = 0; loop < 6000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) { printf("[CALC] dispatch rc=%d\n", n); break; }
        int dirty = 0;
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ CLOSE 是**控制类事件**——按 kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，
               控制类事件的 se.surf **恒为 0**（只有 x/y 是几何量：CLOSE = 窗口位置），
               内核把窗口从屏上摘掉之后才把 type=7 投给拥有者。所以这里**不能**再要求
               `e->surf == g_surf`：旧写法实测后果是——点关闭按钮窗口消失了，但
               `[CALC] exit` 一行都没有、进程永远留在 dispatch 循环里（窗口与进程双泄漏）。
               一条 type=7 的语义就是"你的窗口被关了"。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                printf("[CALC] close event\n");
                (void)wl_surface_destroy(g_surf);
                printf("[CALC] exit reason=close frames=%d\n", frames);
                return 0;
            }
            if (e->ev.type != V64_EV_MOUSE_DOWN) continue;
            if (!e->inside || e->surf != (uint32_t)g_surf) continue;
            for (int b = 0; b < NB; b++) {
                const Btn* bt = &g_btns[b];
                if (e->sx < bt->x || e->sx >= bt->x + bt->w) continue;
                if (e->sy < bt->y || e->sy >= bt->y + bt->h) continue;
                on_key(bt->key);
                sync_disp();
                pressed++;
                printf("[CALC] press key=%c sx=%d sy=%d disp=%s\n", bt->key, e->sx, e->sy, g_disp);
                dirty = 1;
                break;
            }
        }
        if (dirty) { draw(); submit(++frames); }
        if (pressed && loop % 200 == 199) (void)fflush(0);
    }
    (void)wl_surface_destroy(g_surf);
    printf("[CALC] exit reason=loop frames=%d presses=%d\n", frames, pressed);
    return 0;
}
