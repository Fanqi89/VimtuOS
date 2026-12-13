// user/apps/mines.c —— 内核内扫雷（kernel/mines64.cpp, 903 行）搬到 ring-3 的第一版。
//
// 为什么要自己做（而不是调内核）：② 的终局是"内核里只留通道，应用全在用户态"。
// 这一版搬走的：窗口内容（自绘）、棋盘状态机、布雷/洪水展开、点击命中、LED/笑脸/难度按钮。
// 留在内核的：surface 表 / shm / seat 事件 / 合成上屏（wl64 的那一层）。
//
// ★ 与内核版的三处**有意**差异（都写在这里，不藏）：
//   1) 缓冲区第 0..24 行属于标题栏（合成器会盖住、也不会把点击路由进来），所以整块画布高
//      CH=420 里有 25 行是"装饰区"，客户区从 DECO_Y=25 开始画。
//   2) 颜色用 0xFFRRGGBB（不透明）；/bin/wm 合成路按 bit31..24 当 alpha，0x00 会被当全透明跳过。
//   3) 没有 gui64_set_min_size / fit_window_to_client；本版固定 300x420，三档难度在同一块
//      画布里靠 cell 自适应（内核版是换窗口尺寸）。
//
// 打点契约（验收夹具按这个 grep，格式别改）：
//   [MINE] ver=1 pid=%d
//   [MINE] seat=%d surf=%d shm=%d bytes=%d
//   [MINE] map va=0x%x w=%d h=%d deco=%d
//   [MINE] new diff=%d cols=%d rows=%d mines=%d cell=%d gx=%d gy=%d
//   [MINE] click btn=%s sx=%d sy=%d col=%d row=%d state=%d opened=%d flags=%d
//   [MINE] cell col=%d row=%d from=%d to=%d   （每一次状态变化，供夹具对账）
//   [MINE] over won=%d opened=%d flags=%d secs=%d
//   [MINE] frame f=%d rc=%d
//   [MINE] exit reason=%s frames=%d presses=%d

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何 ---------------- */
#define CW        300          /* surface 宽（= 窗口宽） */
#define CH        420          /* surface 高（含 25 行装饰） */
#define DECO_Y    25           /* 合成器画标题栏的那 25 行：内容不许画进去 */
#define PAD       8
#define BAND_H    38           /* LED + 笑脸那一条 */
#define BTN_H     24           /* 底部三个难度按钮 */
#define BOARD_TOP (DECO_Y + BAND_H + 4)
#define BOARD_BOT (CH - BTN_H - 8)

#define MAXC 30
#define MAXR 16

/* ---------------- 颜色（0xFFRRGGBB，不透明） ---------------- */
#define CO_BG      0x00F0F0F0u
#define CO_CLOSED  0x00C0C0C0u
#define CO_OPEN    0x00E0E0E0u
#define CO_BOOM    0x00FF8080u
#define CO_HI      0x00FFFFFFu
#define CO_LO      0x00808080u
#define CO_TEXT    0x00000000u
#define CO_RED     0x00FF0000u
#define CO_LED_BG  0x00000000u
#define CO_LED_FG  0x00FF3030u
#define CO_FACE    0x00FFFF00u
#define CO_BTN     0x00F0F0F0u
#define CO_BTN_SEL 0x00108CE0u
#define CO_LINE    0x00808080u

static const uint32_t kNumCol[8] = {
    0x000000FFu, 0x00008000u, 0x00FF0000u, 0x00000080u,
    0x00800000u, 0x00008080u, 0x00000000u, 0x00808080u
};

/* ---------------- 画布 ---------------- */
static uint32_t* g_px;
static int g_surf;
static int g_shm;

static void fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > CW ? CW : x + w, y1 = y + h > CH ? CH : y + h;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* row = g_px + (uint32_t)yy * CW;
        for (int xx = x0; xx < x1; xx++) row[xx] = c;
    }
}

static void bevel(int x, int y, int w, int h, uint32_t ti, uint32_t lo) {
    fill(x, y, w, 2, ti);
    fill(x, y, 2, h, ti);
    fill(x, y + h - 2, w, 2, lo);
    fill(x + w - 2, y, 2, h, lo);
}

/* ---------------- 5x7 点阵（数字 + 少量字母，自带、零依赖） ---------------- */
/* 每个字符 5 列，每列 7 位（bit0 = 最上）。只做 LED 数字与 A/B 不需要，直接数字 0-9。 */
static const uint8_t kDigit[10][5] = {
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0 */
    {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 1 */
    {0x42, 0x61, 0x51, 0x49, 0x46}, /* 2 */
    {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 3 */
    {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 4 */
    {0x27, 0x45, 0x45, 0x45, 0x39}, /* 5 */
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 6 */
    {0x01, 0x71, 0x09, 0x05, 0x03}, /* 7 */
    {0x36, 0x49, 0x49, 0x49, 0x36}, /* 8 */
    {0x06, 0x49, 0x49, 0x29, 0x1E}  /* 9 */
};

static void draw_digit(int x, int y, int scale, int d, uint32_t c) {
    if (d < 0 || d > 9) return;
    for (int col = 0; col < 5; col++) {
        const uint8_t bits = kDigit[d][col];
        for (int row = 0; row < 7; row++) {
            if (!(bits & (1u << row))) continue;
            fill(x + col * scale, y + row * scale, scale, scale, c);
        }
    }
}

/* 三位 LED（0..999，负数显示 --- ） */
static void draw_led(int x, int y, int w, int h, int v) {
    fill(x, y, w, h, CO_LED_BG);
    const int scale = 2;
    const int gw = 5 * scale + scale;      /* 字形宽 + 字距 */
    const int tw = gw * 3 - scale;
    int gx = x + (w - tw) / 2;
    const int gy = y + (h - 7 * scale) / 2;
    for (int i = 2; i >= 0; i--) {
        int d = (v < 0) ? 10 : (v % 10);
        v /= 10;
        if (d == 10) fill(gx, gy + 3 * scale, 5 * scale, scale, CO_LED_FG);   /* '-' */
        else draw_digit(gx, gy, scale, d, CO_LED_FG);
        gx += gw;
    }
}

/* ---------------- 棋盘 ---------------- */
enum { ST_CLOSED = 0, ST_OPEN = 1, ST_FLAG = 2, ST_QUEUED = 3 };

typedef struct {
    int diff;                     /* 0 简单 / 1 中等 / 2 困难 */
    int cols, rows, mines;
    uint8_t mine[MAXR][MAXC];
    uint8_t state[MAXR][MAXC];
    int inited, over, won;
    int opened, flags;
    uint32_t start_ms;
    int started;
    int cell, gx, gy;
    int cur_x, cur_y;
} Board;

static Board g_b;
static uint32_t g_rng = 0x2545F491u;

static uint32_t rnd(void) {
    g_rng = g_rng * 1103515245u + 12345u;
    return (g_rng >> 16) & 0x7FFFu;
}

static void dims_of(int d, int* c, int* r, int* m) {
    if (d == 2) { *c = 30; *r = 16; *m = 99; }
    else if (d == 1) { *c = 16; *r = 9; *m = 40; }
    else { *c = 9; *r = 9; *m = 10; }
}

static int now_secs(void) {
    if (!g_b.started) return 0;
    const unsigned long ms = vimtu64_ticks() * 4ul;   /* 250 Hz -> ms */
    const unsigned long dt = ms - (unsigned long)g_b.start_ms;
    int s = (int)(dt / 1000ul);
    if (s < 0) s = 0;
    if (s > 999) s = 999;
    return s;
}

static void recompute_geom(void) {
    const int avail_w = CW - 2 * PAD;
    const int avail_h = BOARD_BOT - BOARD_TOP;
    int cw = avail_w / g_b.cols;
    int chh = avail_h / g_b.rows;
    int cell = cw < chh ? cw : chh;
    if (cell > 30) cell = 30;
    if (cell < 6) cell = 6;
    g_b.cell = cell;
    g_b.gx = (CW - g_b.cols * cell) / 2;
    g_b.gy = BOARD_TOP + (avail_h - g_b.rows * cell) / 2;
}

static void new_game(int diff) {
    int c, r, m;
    dims_of(diff, &c, &r, &m);
    g_b.diff = diff;
    g_b.cols = c;
    g_b.rows = r;
    g_b.mines = m;
    for (int y = 0; y < MAXR; y++)
        for (int x = 0; x < MAXC; x++) { g_b.mine[y][x] = 0; g_b.state[y][x] = ST_CLOSED; }
    g_b.inited = 0;
    g_b.over = 0;
    g_b.won = 0;
    g_b.opened = 0;
    g_b.flags = 0;
    g_b.started = 0;
    g_b.start_ms = 0;
    g_b.cur_x = c / 2;
    g_b.cur_y = r / 2;
    recompute_geom();
    printf("[MINE] new diff=%d cols=%d rows=%d mines=%d cell=%d gx=%d gy=%d\n",
           diff, c, r, m, g_b.cell, g_b.gx, g_b.gy);
}

static void place_mines(int avoid_x, int avoid_y) {
    int placed = 0;
    const int total = g_b.cols * g_b.rows;
    while (placed < g_b.mines && placed < total) {
        const int x = (int)(rnd() % (uint32_t)g_b.cols);
        const int y = (int)(rnd() % (uint32_t)g_b.rows);
        if (x == avoid_x && y == avoid_y) continue;
        if (g_b.mine[y][x]) continue;
        g_b.mine[y][x] = 1;
        placed++;
    }
    g_b.inited = 1;
}

static int neighbours(int x, int y) {
    int n = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            if (!dx && !dy) continue;
            const int nx = x + dx, ny = y + dy;
            if (nx < 0 || ny < 0 || nx >= g_b.cols || ny >= g_b.rows) continue;
            if (g_b.mine[ny][nx]) n++;
        }
    return n;
}

/* 洪水展开（显式栈，和内核版同一套状态位） */
static void reveal(int x, int y) {
    static int stack[MAXC * MAXR];
    int sp = 0;
    stack[sp++] = y * MAXC + x;
    g_b.state[y][x] = ST_QUEUED;
    while (sp > 0) {
        const int v = stack[--sp];
        const int cx = v % MAXC, cy = v / MAXC;
        if (g_b.state[cy][cx] == ST_OPEN) continue;
        const int from = g_b.state[cy][cx];
        g_b.state[cy][cx] = ST_OPEN;
        if (from != ST_OPEN) {
            g_b.opened++;
            printf("[MINE] cell col=%d row=%d from=%d to=%d\n", cx, cy, from, ST_OPEN);
        }
        if (g_b.mine[cy][cx]) { g_b.over = 1; g_b.won = 0; return; }
        if (neighbours(cx, cy) != 0) continue;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                const int nx = cx + dx, ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= g_b.cols || ny >= g_b.rows) continue;
                if (g_b.state[ny][nx] != ST_CLOSED || g_b.mine[ny][nx]) continue;
                g_b.state[ny][nx] = ST_QUEUED;
                stack[sp++] = ny * MAXC + nx;
            }
    }
    if (g_b.opened >= g_b.cols * g_b.rows - g_b.mines) { g_b.won = 1; g_b.over = 1; }
}

/* ---------------- 画一帧 ---------------- */
static void draw_mine(int x, int y, int s) {
    const int cx = x + s / 2, cy = y + s / 2;
    fill(cx - 1, y + 1, 2, s - 2, CO_TEXT);
    fill(x + 1, cy - 1, s - 2, 2, CO_TEXT);
    for (int i = 1; i < s - 1; i++) {
        fill(x + i, y + i, 1, 1, CO_TEXT);
        fill(x + s - 1 - i, y + i, 1, 1, CO_TEXT);
    }
    const int r = s / 5;
    fill(cx - r, cy - r, 2 * r, 2 * r, CO_TEXT);
    fill(cx - r + 1, cy - r + 1, 1, 1, CO_HI);
}

static void draw_flag(int x, int y, int s) {
    const int px = x + s / 3;
    fill(px, y + s / 4, 2, s - s / 2, CO_TEXT);
    fill(px + 2, y + s / 4, s / 4, s / 6, CO_RED);
    fill(x + s / 4, y + s - s / 4, s / 2, 2, CO_TEXT);
}

static void draw_cell(int x, int y, int s, int c, int r) {
    const uint8_t st = g_b.state[r][c];
    if (st == ST_OPEN || g_b.over) {
        if (g_b.mine[r][c] && (g_b.over || st == ST_OPEN)) {
            fill(x, y, s, s, CO_BOOM);
            fill(x, y, s, 1, CO_LINE);
            fill(x, y, 1, s, CO_LINE);
            draw_mine(x, y, s);
            return;
        }
    }
    if (st == ST_OPEN) {
        fill(x, y, s, s, CO_OPEN);
        fill(x, y, s, 1, CO_LINE);
        fill(x, y, 1, s, CO_LINE);
        const int n = neighbours(c, r);
        if (n > 0 && s >= 10) draw_digit(x + s / 2 - 5, y + s / 2 - 7, 1, n, kNumCol[(n - 1) & 7]);
        else if (n > 0) fill(x + s / 2 - 1, y + s / 2 - 1, 2, 2, kNumCol[(n - 1) & 7]);
        return;
    }
    fill(x, y, s, s, CO_CLOSED);
    bevel(x, y, s, s, CO_HI, CO_LO);
    if (st == ST_FLAG) draw_flag(x, y, s);
    if (c == g_b.cur_x && r == g_b.cur_y) {
        fill(x, y, s, 1, CO_RED);
        fill(x, y + s - 1, s, 1, CO_RED);
        fill(x, y, 1, s, CO_RED);
        fill(x + s - 1, y, 1, s, CO_RED);
    }
}

static void draw_face(int cx, int cy) {
    fill(cx - 11, cy - 11, 22, 22, CO_FACE);
    bevel(cx - 11, cy - 11, 22, 22, CO_HI, CO_LO);
    fill(cx - 6, cy - 5, 3, 3, CO_TEXT);
    fill(cx + 3, cy - 5, 3, 3, CO_TEXT);
    if (g_b.over && !g_b.won) {           /* 死：× 嘴 */
        fill(cx - 5, cy + 5, 3, 1, CO_TEXT);
        fill(cx - 3, cy + 7, 1, 3, CO_TEXT);
    } else if (g_b.won) {                 /* 胜：笑 */
        fill(cx - 6, cy + 5, 12, 2, CO_TEXT);
        fill(cx - 7, cy + 4, 2, 2, CO_TEXT);
        fill(cx + 5, cy + 4, 2, 2, CO_TEXT);
    } else {
        fill(cx - 5, cy + 5, 10, 1, CO_TEXT);
    }
}

static void draw(void) {
    fill(0, 0, CW, CH, CO_BG);
    /* 装饰区与客户区之间留一条浅分隔（标题栏由合成器画） */
    fill(0, DECO_Y - 1, CW, 1, CO_LINE);

    const int led_y = DECO_Y + 5;
    draw_led(PAD, led_y, 52, 26, g_b.mines - g_b.flags);
    draw_face(CW / 2, led_y + 13);
    draw_led(CW - PAD - 52, led_y, 52, 26, now_secs());

    for (int r = 0; r < g_b.rows; r++)
        for (int c = 0; c < g_b.cols; c++)
            draw_cell(g_b.gx + c * g_b.cell, g_b.gy + r * g_b.cell, g_b.cell, c, r);

    /* 三个难度按钮 */
    const int bw = (CW - 2 * PAD - 2 * 6) / 3;
    const int by = CH - BTN_H - 6;
    for (int d = 0; d < 3; d++) {
        const int bx = PAD + d * (bw + 6);
        fill(bx, by, bw, BTN_H, d == g_b.diff ? CO_BTN_SEL : CO_BTN);
        bevel(bx, by, bw, BTN_H, CO_HI, CO_LO);
        const int nd = d == 0 ? 9 : (d == 1 ? 16 : 30);
        draw_digit(bx + bw / 2 - 11, by + 5, 2, nd / 10, d == g_b.diff ? CO_HI : CO_TEXT);
        draw_digit(bx + bw / 2 - 1, by + 5, 2, nd % 10, d == g_b.diff ? CO_HI : CO_TEXT);
    }
}

static int submit(int f) {
    int rc = wl_surface_attach(g_surf, g_shm, 0);
    if (rc == 0) rc = wl_surface_damage(g_surf, 0, 0, CW, CH);
    if (rc == 0) rc = wl_surface_commit(g_surf);
    if (rc == 0) rc = wl_display_dispatch(0, 0, 0);
    printf("[MINE] frame f=%d rc=%d\n", f, rc);
    return rc;
}

int main(void) {
    printf("[MINE] ver=1 pid=%d\n", getpid());

    const int seat = wl_seat_get();
    g_surf = wl_surface_create(CW, CH, V64_WL_FORMAT_XRGB8888);
    g_shm = shm_create((unsigned)(CW * CH * 4));
    printf("[MINE] seat=%d surf=%d shm=%d bytes=%d\n", seat, g_surf, g_shm, CW * CH * 4);
    if (seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[MINE] FAILED seat/surface/shm\n");
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(CW * CH * 4), &va) != 0 || !va) {
        printf("[MINE] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, 1u, "扫雷");
    (void)wl_surface_set_app(g_surf, "mines");
    printf("[MINE] map va=0x%x w=%d h=%d deco=%d\n", (unsigned)(unsigned long)va, CW, CH, DECO_Y);

    g_rng ^= (uint32_t)vimtu64_ticks() * 2654435761u;
    new_game(0);
    draw();
    (void)submit(1);

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    int f = 1, presses = 0;
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) { printf("[MINE] dispatch rc=%d\n", n); break; }
        int dirty = 0;
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ CLOSE 是**控制类事件**——按 kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，
               控制类事件的 se.surf **恒为 0**（只有 x/y 是几何量：CLOSE = 窗口位置），
               内核把窗口从屏上摘掉之后才把 type=7 投给拥有者。所以这里**不能**再要求
               `e->surf == g_surf`：旧写法实测后果是——点关闭按钮窗口消失了，但
               `[MINE] exit` 一行都没有、进程永远留在 dispatch 循环里（窗口与进程双泄漏）。
               一条 type=7 的语义就是"你的窗口被关了"。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[MINE] exit reason=close frames=%d presses=%d\n", f, presses);
                return 0;
            }
            if (e->ev.type != V64_EV_MOUSE_DOWN) continue;
            if (!e->inside || e->surf != (uint32_t)g_surf) continue;
            if (e->sy < DECO_Y) continue;             /* 标题栏不接 */
            presses++;

            const int right = (e->ev.code == 2) || ((e->ev.buttons & 2u) != 0);
            /* 难度按钮 */
            const int bw = (CW - 2 * PAD - 2 * 6) / 3;
            const int by = CH - BTN_H - 6;
            if (e->sy >= by && e->sy < by + BTN_H) {
                for (int d = 0; d < 3; d++) {
                    const int bx = PAD + d * (bw + 6);
                    if (e->sx >= bx && e->sx < bx + bw) { new_game(d); dirty = 1; break; }
                }
                if (dirty) { draw(); f++; (void)submit(f); continue; }
            }
            /* 笑脸重开 */
            if (e->sy >= DECO_Y + 5 && e->sy < DECO_Y + 31 &&
                e->sx >= CW / 2 - 12 && e->sx < CW / 2 + 12) {
                new_game(g_b.diff);
                dirty = 1;
                draw();
                f++;
                (void)submit(f);
                continue;
            }
            /* 棋盘 */
            const int col = (e->sx - g_b.gx) / (g_b.cell > 0 ? g_b.cell : 1);
            const int row = (e->sy - g_b.gy) / (g_b.cell > 0 ? g_b.cell : 1);
            if (col < 0 || row < 0 || col >= g_b.cols || row >= g_b.rows) continue;
            if (g_b.over) continue;
            if (right) {
                const int from = g_b.state[row][col];
                if (from == ST_CLOSED) { g_b.state[row][col] = ST_FLAG; g_b.flags++; }
                else if (from == ST_FLAG) { g_b.state[row][col] = ST_CLOSED; g_b.flags--; }
                else continue;
                printf("[MINE] cell col=%d row=%d from=%d to=%d\n", col, row, from, g_b.state[row][col]);
                printf("[MINE] flag col=%d row=%d flags=%d\n", col, row, g_b.flags);
                dirty = 1;
            } else {
                if (g_b.state[row][col] == ST_FLAG) continue;
                if (!g_b.inited) { place_mines(col, row); g_b.started = 1; g_b.start_ms = vimtu64_ticks() * 4u; }
                if (!g_b.started) { g_b.started = 1; g_b.start_ms = vimtu64_ticks() * 4u; }
                const int before = g_b.opened;
                reveal(col, row);
                printf("[MINE] click btn=left sx=%d sy=%d col=%d row=%d state=%d opened=%d flags=%d\n",
                       e->sx, e->sy, col, row, g_b.state[row][col], g_b.opened, g_b.flags);
                if (g_b.opened != before) dirty = 1;
                if (g_b.over) {
                    printf("[MINE] over won=%d opened=%d flags=%d secs=%d\n",
                           g_b.won, g_b.opened, g_b.flags, now_secs());
                    dirty = 1;
                }
            }
            if (dirty) { draw(); f++; (void)submit(f); }
        }
        /* 计时只改 LED 区域：整帧重画（本版简单优先，一帧 ~300x420 的填充） */
        if (!dirty && !g_b.over && g_b.started) {
            static int last_s = -1;
            const int s = now_secs();
            if (s != last_s) { last_s = s; draw(); f++; (void)submit(f); }
        }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[MINE] exit reason=loop frames=%d presses=%d\n", f, presses);
    return 0;
}
