/* user/term/termmain.c —— 第五十一批（terminal64 本体切片 3/4：引擎/格网/回滚/排版）的 ring-3 自证探针
 *
 * 它是什么：terminal64 本体第 3 片「引擎/格网/回滚/排版」落到 ring-3 之后，把引擎的六个面
 *   （格网着色 / 按宽度回绕+控制字符 / 滚动进历史 / 回滚视口 / reflow 重排 / 光标块）画进一个
 *   ring-3 wl 窗口并逐相位打点，供 tests/termeng_ev.py 用「串口 + 像素」取证。
 *
 * 它不是什么（如实边界，4/4 的活）：
 *   * 不接管内核 terminal64 的窗口/回调/会话（#1/#2/#7/#8/#9 未解）→ 内核 terminal64.cpp 一字未动；
 *   * 不读键、不进 fd 0/1 会话、不做默认 exec 切换（那是 4/4：/bin/term.elf）；
 *   * 探针**不进系统卷、不进内核**：build64.sh 只产 build64/termeng，tests/termeng_ev.py 把它
 *     注入临时盘副本的 /bin/termeng，终端敲 `elfrun bg /bin/termeng` 发射（照 p2probe 同一条链）。
 *
 * 画布：XRGB8888（顶字节 0xFF），720x420；客户区从 y=25 起（25 行是合成器装饰带；utk_canvas 的 y_min）。
 * 排版算式（与引擎同源）：cols = (720-4)/8 = 89；rows = ((420-25)-4)/20 = 19；usable_w = 716。
 *
 * 单变量反向对照开关 = user/term/termeng64.h 的 TERM_ENGINE_64（scratch/termeng_line.py on|off）：
 *   on  = 引擎打开：跑完 grid / wrap / scroll / hist / reflow 五个相位（+ done）
 *   off = 只撤本批引擎：不建引擎、不进任何引擎相位，只画一帧兜底文字 + [TENG] engine=0 / phase=off
 *
 * 打点契约（tests/termeng_ev.py 按这个 grep；**每行一次 printf**，格式别改）：
 *   [TENG] ver=1 pid=<n>
 *   [TENG] geom q=<rc> x=<n> y=<n> w=<n> h=<n>
 *   [TENG] engine=<0|1> cols=<n> rows=<n> stride=<n> sb_lines=<n> cell_h=<n> half=<n> usable=<n>
 *   [TENG] phase=grid cur=<r>,<c> hist=<n>
 *   [TENG] phase=wrap ascii=<r>,<c> cjk=<r>,<c> tab=<r>,<c> bs=<r>,<c>
 *   [TENG] phase=scroll hist=<n> rows=<n> cur=<r>,<c>
 *   [TENG] phase=hist off=<n> hist=<n> rows=<n>
 *   [TENG] scroll off=<n> hist=<n> rows=<n> dz=<n> (up)
 *   [TENG] scroll off=0 hist=<n> rows=<n> dz=<n> (down)
 *   [TENG] phase=reflow cols=<n> rows=<n> hist=<n>
 *   [TENG] phase=off
 *   [TENG] done=0
 *   ★ 时序：每个相位的 `[TENG] …` 行都在 `te_draw(); te_submit();` **之后**打印（看到串口行即
 *     画面已提交给合成器；te_draw 是逐字符 ABI 34，19 行要 >1 s —— 不能在绘制前打点）；
 *     打完停 `vimtu64_sleep_ms(8000)` —— 含 down 在内六个相位一律 8000。
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "vimtu64.h"
#include "wl.h"
#include "utk.h"
#include "termeng64.h"
#include "termeng.h"

#define TE_W      720
#define TE_H      420
#define TE_DECO    25

static int g_surf = 0, g_shm = 0, g_seat = 0;
static uint32_t* g_px = 0;

/* 引擎的三块缓冲（.bss：24*96*3 + 64*96*3 = 25,344 B；探针整体要落在 64 KiB 老装载区里） */
static uint16_t g_cells[TE_ROWS_CAP * TE_STRIDE];
static uint8_t  g_attrs[TE_ROWS_CAP * TE_STRIDE];
static uint16_t g_sb[TE_SB_LINES * TE_STRIDE];
static uint8_t  g_sba[TE_SB_LINES * TE_STRIDE];
static TermEng  g_e;

static void te_submit(void) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, TE_W, TE_H);
    (void)wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
}

/* 一个码点 -> UTF-8（BMP；>0xFFFF 引擎已折成 '?'） */
static int te_u8_enc(uint32_t cp, char* b) {
    if (cp < 0x80u) { b[0] = (char)cp; return 1; }
    if (cp < 0x800u) {
        b[0] = (char)(0xC0u | (cp >> 6));
        b[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    b[0] = (char)(0xE0u | (cp >> 12));
    b[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    b[2] = (char)(0x80u | (cp & 0x3Fu));
    return 3;
}

static void te_draw_cell(int x, int y, uint16_t cp, uint32_t fg) {
    char b[8];
    int n = te_u8_enc((uint32_t)cp, b);
    b[n] = 0;
    (void)utk_text(x, y, b, fg);
}

/* 整窗重画：黑底 + 可见行（历史环 + 活网格拼成的行流，同内核 term_draw:792-818）+ 光标块（同 :822-831） */
static void te_draw(void) {
    utk_fill(0, 0, TE_W, TE_H, TE_BG);
    const TermEng* e = &g_e;
    const int fit_c = te_layout_cols(TE_W);
    const int fit_r = te_layout_rows(TE_H - TE_DECO);
    const int dc = (e->cols < fit_c) ? e->cols : fit_c;
    const int dr = (e->rows < fit_r) ? e->rows : fit_r;
    const int base_li = e->sb_count - e->sb_off;
    for (int r = 0; r < dr; r++) {
        const uint16_t* row = 0;
        const uint8_t* rowa = 0;
        if (!te_line(e, base_li + r, &row, &rowa)) continue;
        const int ty = TE_DECO + TE_PAD_Y + r * TE_CELL_H;
        int tx = TE_PAD_X;
        for (int c = 0; c < dc; c++) {
            const uint16_t cp = row[c];
            const int adv = (cp >= 0x20) ? te_adv((uint32_t)cp) : TE_HALF_W;
            if (tx + adv > TE_W) break;
            if (cp >= 0x20) te_draw_cell(tx, ty, cp, te_attr_fg(rowa[c]));
            tx += adv;
        }
    }
    /* 光标块（绿底黑字；看历史时不画 —— 同内核 :821-822） */
    if (e->sb_off == 0 && e->cur_r >= 0 && e->cur_r < dr && e->cur_c >= 0 && e->cur_c < dc) {
        const int cx = TE_PAD_X + te_row_px(e, e->cur_r, e->cur_c);
        const int cy = TE_DECO + TE_PAD_Y + e->cur_r * TE_CELL_H;
        const uint16_t cp = e->cells[e->cur_r * TE_STRIDE + e->cur_c];
        const int adv = (cp >= 0x20) ? te_adv((uint32_t)cp) : TE_HALF_W;
        utk_fill(cx, cy, adv, TE_CELL_H, TE_CUR);
        if (cp >= 0x20) te_draw_cell(cx, cy, cp, TE_CURFG);
    }
}

#if TERM_ENGINE_64
/* 发一行 "L<nn> teng scrollback line"（手工拼，不用 snprintf） */
static void te_emit_line(int n) {
    char b[40];
    int k = 0;
    b[k++] = 'L';
    b[k++] = (char)('0' + (n / 10) % 10);
    b[k++] = (char)('0' + n % 10);
    b[k++] = ' ';
    const char* w = "teng scrollback line";
    for (int i = 0; w[i] && k < 38; i++) b[k++] = w[i];
    b[k++] = '\n';
    b[k] = 0;
    te_puts(&g_e, b);
}

/* 'W' × n 的串（wrap 相位用） */
static void te_emit_fill(char ch, int n) {
    for (int i = 0; i < n; i++) te_putc(&g_e, (uint32_t)(unsigned char)ch);
}

static void te_run_engine_phases(void) {
    const int cols0 = te_layout_cols(TE_W);
    const int rows0 = te_layout_rows(TE_H - TE_DECO);
    const int usable0 = TE_W - TE_PAD_X;
    te_init(&g_e, g_cells, g_attrs, g_sb, g_sba, cols0, rows0, usable0);
    printf("[TENG] engine=1 cols=%d rows=%d stride=%d sb_lines=%d cell_h=%d half=%d usable=%d\n",
           g_e.cols, g_e.rows, TE_STRIDE, TE_SB_LINES, TE_CELL_H, TE_HALF_W, usable0);

    /* ---------- 相位 1：格网 + SGR 16 色（绿/红/亮蓝/加粗黄；含中文整格 16px） ---------- */
    te_clear(&g_e);
    te_puts(&g_e, "\x1b[32m[ OK ]\x1b[0m teng grid: ring-3 terminal engine (3/4)\n");
    te_puts(&g_e, "中文格网 排版 回滚 引擎：汉字 16px = 两个半格\n");
    te_puts(&g_e, "\x1b[31mred\x1b[0m \x1b[94mbrightblue\x1b[0m \x1b[1;33mbold-yellow\x1b[0m tail\n");
    te_puts(&g_e, "cursor->");
    te_draw();
    te_submit();
    printf("[TENG] phase=grid cur=%d,%d hist=%d\n", g_e.cur_r, g_e.cur_c, g_e.sb_count);
    vimtu64_sleep_ms(8000);

    /* ---------- 相位 2：换行/回绕/制表/回退 四则运算（先算数、再拼一屏看得见的 wrap 画面） ---------- */
    te_clear(&g_e);
    te_emit_fill('A', 120);                                  /* 89 半格列 + 像素宽 716 -> 拆两行 */
    const int a_r = g_e.cur_r, a_c = g_e.cur_c;
    te_clear(&g_e);
    for (int i = 0; i < 50; i++) te_puts(&g_e, "\xE6\xB1\x89");   /* '汉' ×50：16px/字 -> 44 + 6 */
    const int c_r = g_e.cur_r, c_c = g_e.cur_c;
    te_clear(&g_e);
    te_puts(&g_e, "a\tb");                                   /* 4 格制表：'b' 落在 col 4 */
    const int t_r = g_e.cur_r, t_c = g_e.cur_c;
    te_clear(&g_e);
    te_puts(&g_e, "XY\bZ");                                  /* 回退清格再写：col1 = 'Z' */
    const int b_r = g_e.cur_r, b_c = g_e.cur_c;
    te_clear(&g_e);
    te_emit_fill('W', 95);                                   /* 2 行：89 + 6 */
    te_puts(&g_e, "\n");
    for (int i = 0; i < 50; i++) te_puts(&g_e, "\xE6\xB1\x89");   /* 2 行：44 + 6 */
    te_draw();
    te_submit();
    printf("[TENG] phase=wrap ascii=%d,%d cjk=%d,%d tab=%d,%d bs=%d,%d\n",
           a_r, a_c, c_r, c_c, t_r, t_c, b_r, b_c);
    vimtu64_sleep_ms(8000);

    /* ---------- 相位 3：输出 25 行（rows=19）-> 滚 7 行进历史环 ---------- */
    te_clear(&g_e);
    for (int i = 0; i < 25; i++) te_emit_line(i);
    te_draw();
    te_submit();
    printf("[TENG] phase=scroll hist=%d rows=%d cur=%d,%d\n", g_e.sb_count, g_e.rows, g_e.cur_r, g_e.cur_c);
    vimtu64_sleep_ms(8000);

    /* ---------- 相位 4：回滚（滚轮 +1 两格 -> off=6；再 -1 两格 -> off=0） ---------- */
    (void)te_wheel(&g_e, 1);
    (void)te_wheel(&g_e, 1);
    te_draw();
    te_submit();
    printf("[TENG] phase=hist off=%d hist=%d rows=%d\n", g_e.sb_off, g_e.sb_count, g_e.rows);
    printf("[TENG] scroll off=%d hist=%d rows=%d dz=%d (up)\n", g_e.sb_off, g_e.sb_count, g_e.rows, 1);
    vimtu64_sleep_ms(8000);
    (void)te_wheel(&g_e, -1);
    (void)te_wheel(&g_e, -1);
    te_draw();
    te_submit();
    printf("[TENG] scroll off=%d hist=%d rows=%d dz=%d (down)\n", g_e.sb_off, g_e.sb_count, g_e.rows, 1);
    vimtu64_sleep_ms(8000);

    /* ---------- 相位 5：reflow（列 89 -> 56、行 19 -> 10：保留左上交集，其余清空） ---------- */
    te_reflow(&g_e, 56, 10, 56 * TE_HALF_W);
    te_draw();
    te_submit();
    printf("[TENG] phase=reflow cols=%d rows=%d hist=%d\n", g_e.cols, g_e.rows, g_e.sb_count);
    vimtu64_sleep_ms(8000);

    printf("[TENG] done=0\n");
}
#endif

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("[TENG] ver=1 pid=%d\n", getpid());

    /* 先睡 6000 tick-ms：测试在这段时间按 Ctrl+Shift+W 把终端最小化 -> 探针窗口可见 */
    vimtu64_sleep_ms(6000);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(TE_W, TE_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(TE_W * TE_H * 4));
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[TENG] FAILED seat=%d surf=%d shm=%d\n", g_seat, g_surf, g_shm);
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(TE_W * TE_H * 4), &va) != 0 || !va) {
        printf("[TENG] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    utk_canvas(g_px, TE_W, TE_H, TE_DECO);
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "终端引擎 3/4");
    (void)wl_surface_set_app(g_surf, "termeng");
    {
        int xy[4] = { 0, 0, 0, 0 };
        const int q = wl_surface_geom(g_surf, xy);
        printf("[TENG] geom q=%d x=%d y=%d w=%d h=%d\n", q, xy[0], xy[1], xy[2], xy[3]);
    }

#if TERM_ENGINE_64
    te_run_engine_phases();
#else
    /* 单变量反向对照（TERM_ENGINE_64=0）：只撤本批引擎 —— 不建引擎、不进任何引擎相位 */
    printf("[TENG] engine=0\n");
    utk_fill(0, 0, TE_W, TE_H, TE_BG);
    (void)utk_text(24, TE_DECO + 40, "TERM_ENGINE_64=0  (ring-3 terminal engine OFF)", TE_FG);
    te_submit();
    printf("[TENG] phase=off\n");
    vimtu64_sleep_ms(8000);
    printf("[TENG] done=0\n");
#endif

    (void)wl_surface_destroy(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    return 0;
}
