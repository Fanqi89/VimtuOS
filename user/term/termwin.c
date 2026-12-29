/* user/term/termwin.c —— 第五十二批（terminal64 本体切片 4/4 第一切片：窗口表面 + 键盘回调 + 会话）
 *
 * 它是什么（ring-3 终端窗口探针；**不进系统卷、不进内核**，由 tests/termwin_ev.py 注入临时盘副本取证）：
 *   1) 窗口表面：wl surface 720×420 + decor「终端 - vimtu64」+ set_app "terminal"（标题带/边框归合成器）
 *   2) 键盘回调：wl_display_dispatch 取 seat 事件（V64_EV_KEY_DOWN）—— 可打印/退格/回车/Ctrl+C/ESC
 *   3) 会话：pipe×2 + fork + 子进程 dup2(p2c[0],0)/dup2(c2p[1],1) + execve("/bin/shell.bin")；
 *            父：非阻塞读 shell stdout → 3/4 引擎 te_putc → 整窗重画；键入字节写回 shell stdin
 *   4) 渲染 = 3/4 的 user/term/termeng.{h,c} 引擎 + user/lib/utk（ABI 34 text_raster，face2 em16）
 *
 * 它不是什么（如实边界，4/4 第二切片的事；见 §3 断点）：
 *   - **不切默认 exec**：kernel/app64.cpp:519 仍是 builtin:term（kernel/terminal64.cpp 一字未动），
 *     既有 [APP] term opened / [TERM] cmd / [SH64] 全套契约照旧由内核终端提供；
 *   - 不是 tty（无 termios / 无作业控制 / 无 Ctrl+C→前台进程组信号；Ctrl+C 在这里只是 kill 子壳）；
 *   - 无输入法（内核 EV64 键码只有单字节 ASCII/控制码，见 user/lib/vimtu64.h:81-96）。
 *
 * 打点（tests/termwin_ev.py 按这些 grep，格式别改）：
 *   [TWN] ver=1 pid=<n>
 *   [TWN] win=0                                    （TERM_WIN_64=0：只有这一行 + done）
 *   [TWN] geom q=<rc> x=<n> y=<n> w=<n> h=<n>
 *   [TWN] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716
 *   [TWN] sh spawn pid=<n>
 *   [TWN] sh out n=<bytes> total=<bytes>
 *   [TWN] sh exit status=0x<hex>
 *   [TWN] key code=0x<hex>
 *   [TWN] done=0
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "vimtu64.h"
#include "wl.h"
#include "utk.h"
#include "termwin64.h"
#include "termeng.h"

#define TW_W      720
#define TW_H      420
#define TW_DECO    25

/* Linux 号段（syscall 指令）的最小包装：负值 = -errno。只用 4/4 会话这一组号。 */
static long tw_sys(long nr, long a1, long a2, long a3, long a4, long a5) {
    return __v64_syscall(nr, a1, a2, a3, a4, a5);
}

static int g_surf = 0, g_shm = 0, g_seat = 0;
static uint32_t* g_px = 0;

/* 引擎的三块缓冲（.bss：24*96*3 + 64*96*3 = 25,344 B；探针整体要落在 64 KiB 老装载区里） */
static uint16_t g_cells[TE_ROWS_CAP * TE_STRIDE];
static uint8_t  g_attrs[TE_ROWS_CAP * TE_STRIDE];
static uint16_t g_sb[TE_SB_LINES * TE_STRIDE];
static uint8_t  g_sba[TE_SB_LINES * TE_STRIDE];
static TermEng  g_e;

static int g_sh_in = -1;                 /* 父 -> shell stdin（p2c 写端） */
static int g_sh_out = -1;                /* shell stdout -> 父（c2p 读端，O_NONBLOCK） */
static int g_child = 0;
static int g_out_total = 0, g_out_logged = 0, g_key_logged = 0;
static int g_dirty = 1, g_quit = 0;

static void te_submit(void) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, TW_W, TW_H);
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
    const int n = te_u8_enc((uint32_t)cp, b);
    b[n] = 0;
    (void)utk_text(x, y, b, fg);
}

/* 整窗重画：黑底 + 可见行（历史环 + 活网格拼成的行流，同内核 term_draw:792-818）+ 光标块（同 :822-831） */
static void te_draw(void) {
    utk_fill(0, 0, TW_W, TW_H, TE_BG);
    const TermEng* e = &g_e;
    const int fit_c = te_layout_cols(TW_W);
    const int fit_r = te_layout_rows(TW_H - TW_DECO);
    const int dc = (e->cols < fit_c) ? e->cols : fit_c;
    const int dr = (e->rows < fit_r) ? e->rows : fit_r;
    const int base_li = e->sb_count - e->sb_off;
    for (int r = 0; r < dr; r++) {
        const uint16_t* row = 0;
        const uint8_t* rowa = 0;
        if (!te_line(e, base_li + r, &row, &rowa)) continue;
        const int ty = TW_DECO + TE_PAD_Y + r * TE_CELL_H;
        int tx = TE_PAD_X;
        int c = 0;
        while (c < dc) {
            const uint16_t cp = row[c];
            const int adv = (cp >= 0x20) ? te_adv((uint32_t)cp) : TE_HALF_W;
            if (tx + adv > TW_W) break;
            if (cp < 0x20) { tx += adv; c++; continue; }      /* 空格/控制格不落墨 */
            if (cp < 0x80) {
                /* 同色 ASCII 连续格合成一次 utk_text（ABI 34 单次可吃整串）—— 避免逐字符 syscall 的 1700 次 */
                const uint32_t fg = te_attr_fg(rowa[c]);
                const int x0 = tx;
                char buf[180];
                int bl = 0;
                while (c < dc && bl < 176) {
                    const uint16_t p = row[c];
                    if (p < 0x20 || p >= 0x80) break;
                    if (te_attr_fg(rowa[c]) != fg) break;
                    buf[bl++] = (char)p;
                    tx += TE_HALF_W;
                    c++;
                }
                buf[bl] = 0;
                if (bl > 0) (void)utk_text(x0, ty, buf, fg);
            } else {
                te_draw_cell(tx, ty, cp, te_attr_fg(rowa[c]));
                tx += adv;
                c++;
            }
        }
    }
    /* 光标块（绿底黑字；看历史时不画 —— 同内核 :821-822） */
    if (e->sb_off == 0 && e->cur_r >= 0 && e->cur_r < dr && e->cur_c >= 0 && e->cur_c < dc) {
        const int cx = TE_PAD_X + te_row_px(e, e->cur_r, e->cur_c);
        const int cy = TW_DECO + TE_PAD_Y + e->cur_r * TE_CELL_H;
        const uint16_t cp = e->cells[e->cur_r * TE_STRIDE + e->cur_c];
        const int adv = (cp >= 0x20) ? te_adv((uint32_t)cp) : TE_HALF_W;
        utk_fill(cx, cy, adv, TE_CELL_H, TE_CUR);
        if (cp >= 0x20) te_draw_cell(cx, cy, cp, TE_CURFG);
    }
}

#if TERM_WIN_64
/* 会话：pipe×2 + fork → 子 dup2 把 shell 的 fd 0/1 接到管道 → execve /bin/shell.bin。
 * 返回子 pid（>0）或负错误码。 */
static int sh_start(void) {
    int p2c[2] = { -1, -1 };
    int c2p[2] = { -1, -1 };
    if (tw_sys(22 /*pipe*/, (long)(uintptr_t)p2c, 0, 0, 0, 0) != 0) return -1;
    if (tw_sys(22, (long)(uintptr_t)c2p, 0, 0, 0, 0) != 0) {
        (void)tw_sys(3, p2c[0], 0, 0, 0, 0); (void)tw_sys(3, p2c[1], 0, 0, 0, 0);
        return -2;
    }
    const int pid = fork();
    if (pid < 0) {
        (void)tw_sys(3, p2c[0], 0, 0, 0, 0); (void)tw_sys(3, p2c[1], 0, 0, 0, 0);
        (void)tw_sys(3, c2p[0], 0, 0, 0, 0); (void)tw_sys(3, c2p[1], 0, 0, 0, 0);
        return -3;
    }
    if (pid == 0) {
        /* 子：stdin = p2c 读端，stdout = c2p 写端（dup2 到 0/1 走 fd64 的 FD 层） */
        (void)tw_sys(33 /*dup2*/, p2c[0], 0, 0, 0, 0);
        (void)tw_sys(33, c2p[1], 1, 0, 0, 0);
        (void)tw_sys(3, p2c[0], 0, 0, 0, 0);
        (void)tw_sys(3, p2c[1], 0, 0, 0, 0);
        (void)tw_sys(3, c2p[0], 0, 0, 0, 0);
        (void)tw_sys(3, c2p[1], 0, 0, 0, 0);
        char* av[2];
        av[0] = (char*)"/bin/shell.bin";
        av[1] = 0;
        (void)tw_sys(59 /*execve*/, (long)(uintptr_t)"/bin/shell.bin",
                     (long)(uintptr_t)av, 0, 0, 0);
        _exit(127);                              /* execve 失败：如实退出（不假装成功） */
    }
    /* 父：关掉不用的端；shell stdout 读端切 O_NONBLOCK（fcntl 72：F_SETFL=4 / O_NONBLOCK=0x800） */
    (void)tw_sys(3, p2c[0], 0, 0, 0, 0);
    (void)tw_sys(3, c2p[1], 0, 0, 0, 0);
    g_sh_in = p2c[1];
    g_sh_out = c2p[0];
    (void)tw_sys(72, g_sh_out, 4, 0x800, 0, 0);
    g_child = pid;
    return pid;
}

static void sh_stop(void) {
    if (g_child > 0) {
        (void)tw_sys(62 /*kill*/, g_child, 15 /*SIGTERM*/, 0, 0, 0);
        {
            int st = 0;
            (void)tw_sys(61 /*wait4*/, g_child, (long)(uintptr_t)&st, 0, 0, 0);
        }
        g_child = 0;
    }
    if (g_sh_in >= 0) { (void)tw_sys(3, g_sh_in, 0, 0, 0, 0); g_sh_in = -1; }
    if (g_sh_out >= 0) { (void)tw_sys(3, g_sh_out, 0, 0, 0, 0); g_sh_out = -1; }
}
#endif

int main(void) {
    printf("[TWN] ver=1 pid=%d\n", getpid());
#if !TERM_WIN_64
    /* 单变量反向对照（TERM_WIN_64=0）：只撤本批这一处 —— 不建窗、不 fork、不读键 */
    printf("[TWN] win=0\n");
    printf("[TWN] done=0\n");
    return 0;
#else
    /* 先睡 6000 tick-ms：测试在这段时间按 Ctrl+Shift+W 把内核终端最小化 -> 探针窗口可见 */
    vimtu64_sleep_ms(6000);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(TW_W, TW_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(TW_W * TW_H * 4));
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[TWN] FAILED seat=%d surf=%d shm=%d\n", g_seat, g_surf, g_shm);
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(TW_W * TW_H * 4), &va) != 0 || !va) {
        printf("[TWN] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    utk_canvas(g_px, TW_W, TW_H, TW_DECO);
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "终端 - vimtu64");
    (void)wl_surface_set_app(g_surf, "terminal");
    {
        int xy[4] = { 0, 0, 0, 0 };
        const int q = wl_surface_geom(g_surf, xy);
        printf("[TWN] geom q=%d x=%d y=%d w=%d h=%d\n", q, xy[0], xy[1], xy[2], xy[3]);
    }

    const int cols0 = te_layout_cols(TW_W);
    const int rows0 = te_layout_rows(TW_H - TW_DECO);
    const int usable0 = TW_W - TE_PAD_X;
    te_init(&g_e, g_cells, g_attrs, g_sb, g_sba, cols0, rows0, usable0);
    printf("[TWN] engine=1 cols=%d rows=%d stride=%d sb_lines=%d cell_h=%d half=%d usable=%d\n",
           g_e.cols, g_e.rows, TE_STRIDE, TE_SB_LINES, TE_CELL_H, TE_HALF_W, usable0);

    te_draw();
    te_submit();

    {
        const int sp = sh_start();
        if (sp > 0) printf("[TWN] sh spawn pid=%d\n", sp);
        else printf("[TWN] FAILED sh_start=%d\n", sp);
    }

    for (int it = 0; it < 12000 && !g_quit; it++) {
        struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
        const int n = wl_display_dispatch(16, evs, V64_WL_MAX_EVENTS);
        if (n < 0) break;
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* se = &evs[i];
            if (se->ev.type == V64_WL_EV_CLOSE) { g_quit = 1; break; }
            if (se->ev.type != V64_EV_KEY_DOWN) continue;
            const unsigned code = se->ev.code;
            if (g_key_logged < 24) { g_key_logged++; printf("[TWN] key code=0x%x\n", code); }
            if (code == V64_KEY_ESC) { g_quit = 1; break; }
            if (code == 0x03u) {                          /* Ctrl+C：只 kill 子壳（无作业控制，如实） */
                if (g_child > 0) (void)tw_sys(62, g_child, 15, 0, 0, 0);
                continue;
            }
            unsigned char ch = (unsigned char)code;
            if (ch == '\r') ch = '\n';
            if (g_sh_in >= 0 && (code >= 0x20u || ch == '\n' || ch == '\b' || ch == 0x7Fu))
                (void)tw_sys(1, g_sh_in, (long)(uintptr_t)&ch, 1, 0, 0);
        }
        /* shell 输出 -> 引擎 -> 重画；镜像到串口（write(1) -> 内核控制台）以便取证 */
        for (;;) {
            char ob[512];
            const long r = tw_sys(0, g_sh_out, (long)(uintptr_t)ob, (long)sizeof ob, 0, 0);
            if (r <= 0) break;
            for (long k = 0; k < r; k++) te_putc(&g_e, (uint32_t)(unsigned char)ob[k]);
            g_out_total += (int)r;
            if (g_out_logged < 24) {
                g_out_logged++;
                printf("[TWN] sh out n=%d total=%d\n", (int)r, g_out_total);
            }
            (void)tw_sys(1, 1, (long)(uintptr_t)ob, r, 0, 0);
            g_dirty = 1;
        }
        if (g_child > 0) {
            int st = 0;
            const int w = (int)tw_sys(61, g_child, (long)(uintptr_t)&st, 1 /*WNOHANG*/, 0, 0);
            if (w == g_child) {
                printf("[TWN] sh exit status=0x%x\n", (unsigned)st);
                g_child = 0;
                g_dirty = 1;
            }
        }
        if (g_dirty) { te_draw(); te_submit(); g_dirty = 0; }
    }

    sh_stop();
    (void)wl_surface_destroy(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    printf("[TWN] done=0\n");
    return 0;
#endif
}
