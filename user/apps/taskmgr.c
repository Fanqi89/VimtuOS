// user/apps/taskmgr.c —— 内核系统监视器（kernel/taskmgr64.cpp，2752 行）搬到 ring-3 的**第一版**（只读）。
//
// 为什么要搬（而不是调内核）：② 的终局是"内核里只留通道，应用全在用户态"。
// 这一版搬走的：整窗自绘（表头 / 内存行 / 分隔线 / 进程列表 / 底部提示）、
//   1 秒周期**重新读 /proc 合成文件**并重绘（数据来源从内核表读改成读文件）。
// 留在内核的：surface 表 / shm / seat 事件 / 合成上屏（wl64 那一层）+ 字形光栅化（34 号 text_raster）
//   + /proc/vimtu 的合成渲染本身。
//
// ★ 本版**有意**不做（上一批裁决 + 本批范围）：
//   1) 不结束任务：内核任务（taskmgr/desktop…）**不可结束**，底部固定提示
//      "kernel task: end NOT available (n/a)"；收到左键点击只打一行 [TMGR] click action=none；
//   2) 不杀进程（进程 kill 本批不接）；没有排序 / 没有滚动 / 没有选中；
//   3) meminfo 的 owner 行不解析（只用首行 pages/heap）。
//
// ★ ring-3 三条硬性（与 mines.c / notepad.c 同一套骨架）：
//   1) 缓冲区第 0..24 行属于标题栏（合成器画、也不会把点击路由进来），所以 640×420 的 surface 里
//      有 25 行是装饰区，内容从 TM_DECO=25 起画（tm_fill / tm_text 都夹取）；
//   2) 颜色用 0xFFRRGGBB（bit31..24 = alpha，0x00 = 全透明被跳过）；
//   3) 未 commit + wl_display_dispatch 不上屏（每次刷新都 attach+damage+commit+dispatch）。
//
// ★ 64 KiB 装载区约束：**不内置**字库/大字符串表，所有文字都走 34 号 wl_text_raster 借内核字形
//   （与 notepad.c 同一口径：拿 8-bit 覆盖率自己按 alpha 合成）。全局缓冲总和 ~13.5 KiB。
//
// 打点契约（验收夹具按这个 grep，格式别改；一行一次 printf）：
//   [TMGR] ver=1 pid=%d w=%d h=%d
//   [TMGR] seat=%d surf=%d shm=%d bytes=%d
//   [TMGR] map va=0x%x w=%d h=%d
//   [TMGR] src name=vimtu/tasks bytes=%d ok=%d
//   [TMGR] src name=vimtu/sysinfo bytes=%d ok=%d
//   [TMGR] src name=vimtu/meminfo bytes=%d ok=%d
//   [TMGR] tasks n=%d procs=%d max=%d
//   [TMGR] sys cpu=%d pct fps=%d wins=%d
//   [TMGR] mem total=%d free=%d heap=%d
//   [TMGR] slot i=%d pid=%d kind=%s cpu=%d pages=%d name=%s      （只打前 3 个存活槽）
//   [TMGR] rows=%d shown=%d
//   [TMGR] refresh n=%d
//   [TMGR] frame f=%d rc=%d                                      （f<=3 或 f%30==0 才打）
//   [TMGR] click sx=%d sy=%d action=none
//   [TMGR] exit reason=%s frames=%d refresh=%d

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何（surface 坐标；内容绝不进入 y<25，也绝不越过 y=420） ----------------
 * 加总自检：
 *   装饰区        0 .. 24
 *   表头（CPU）   27 .. 51   （光栅盒 24 高；可见字形约 29..45）
 *   内存行        47 .. 71   （可见字形约 49..65）
 *   分隔线        69
 *   进程行 ×15    75 .. 375  （每行 20，最后一行字形到 ~373）
 *   底部固定提示  377 .. 401
 */
#define TM_W        640            /* surface 宽 = 窗口宽 */
#define TM_H        420            /* surface 高（含 25 行装饰区） */
#define TM_DECO     25             /* 合成器画标题栏的那 25 行：内容不许画进去 */
#define TM_PAD      8              /* 左边距 */
#define TM_LH       20             /* 行高（= 内核默认 em 16 + 4，与 notepad.c 同口径） */

#define TM_HDR_Y    (TM_DECO + 2)              /* 27 */
#define TM_MEM_Y    (TM_HDR_Y + TM_LH)         /* 47 */
#define TM_SEP_Y    (TM_MEM_Y + TM_LH + 2)     /* 69 */
#define TM_PROCS_Y  (TM_SEP_Y + 6)             /* 75 */
#define TM_ROWS     15                         /* 最多显示的进程行数 */
#define TM_HINT_Y   (TM_PROCS_Y + TM_ROWS * TM_LH + 2)   /* 377（+24 = 401 < 420） */

/* ---------------- 缓冲上限（全部静态，运行时不要堆） ---------------- */
#define TM_COV_W     512           /* 覆盖率盒宽上限 = 内核 SC64_TEXT_W_MAX64（同 notepad.c） */
#define TM_RAST_H    24            /* 单次光栅化的覆盖率盒高（>= TM_LH） */
#define TM_IN_MAX    180           /* 单次 UTF-8 字节上限（内核硬上限 191，留余量） */
#define TM_TEXT_MAX  160           /* 一行显示文本的最大字节数 */
#define TM_NAME_MAX  24            /* 进程名的最大保留字节数（显示用，非可打印转 '.'） */
#define TM_SMALL_MAX 512           /* tasks / sysinfo / meminfo 单次读缓冲 */
#define TM_LINE_MAX  256           /* /proc/vimtu/proc<i> 单次读缓冲 */
#define TM_PERIOD    250ul         /* 1 秒 = 250 PIT tick（kernel PIT 250 Hz） */

/* ---------------- 颜色（0xFFRRGGBB） ---------------- */
#define CO_BG        0xFFF7F8FAu
#define CO_HEAD      0xFF1E2A38u
#define CO_MEM       0xFF3C4658u
#define CO_SEP       0xFFCED2DAu
#define CO_TEXT      0xFF26262Au
#define CO_HINT      0xFF8A8E96u
#define CO_EMPTY     0xFF96989Eu

/* ---------------- 状态 ---------------- */
struct tm_slot {
    int  idx;                       /* 槽位号 i（= /proc/vimtu/proc<i> 的 i） */
    int  pid;
    int  cpu;                       /* ‰（千分比） */
    int  pages;
    char name[TM_NAME_MAX];
};

static uint32_t* g_px = 0;
static int g_surf = 0, g_shm = 0, g_seat = 0;

static struct tm_slot g_slot[TM_ROWS];

/* /proc 合成文件解析出来的字段 */
static int g_n = 0, g_procs = 0, g_max = 0;                 /* tasks 首行 */
static int g_cpu = 0, g_fps = 0, g_wins = 0;                /* sysinfo 首行 */
static int g_pg_total = 0, g_pg_free = 0;                   /* meminfo 首行 */
static int g_heap_used = 0, g_heap_total = 0;
static int g_rows = 0, g_shown = 0;                         /* 本次尝试的行数 / 实画行数 */

static int g_frame = 1;                                     /* 帧号（每次 commit 一帧） */
static int g_refresh = 0;                                   /* 刷新次数（每次重读 /proc） */

/* 静态缓冲（估算：12288 + 512 + 256 + 160 + 64 + ~232 + 15*36 ≈ 13.5 KiB） */
static unsigned char g_cov[TM_COV_W * TM_RAST_H];
static char g_fbuf[TM_SMALL_MAX];
static char g_line[TM_LINE_MAX];
static char g_text[TM_TEXT_MAX];
static char g_path[64];
static struct v64_text_req g_req;

/* ================= 小工具（运行时只有 4 KiB 堆，全部静态） ================= */
static int tm_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void tm_scpy(char* d, const char* s, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void tm_scat(char* d, const char* s, int cap) {
    int n = tm_slen(d);
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    if (cap > 0) d[n] = 0;
}
static void tm_sdec(char* d, int cap, int v) {
    char t[16]; int k = 0;
    if (v < 0) v = 0;
    if (v == 0) t[k++] = '0';
    while (v > 0) { t[k++] = (char)('0' + (v % 10)); v /= 10; }
    int n = tm_slen(d);
    while (k > 0 && n < cap - 1) d[n++] = t[--k];
    if (cap > 0) d[n] = 0;
}

/* ================= ASCII 解析：只认 "<key>=<十进制>" =================
 * key 必须从 token 边界起步（行首 / 空白）——否则 "total" 会命中 "heap_total"、
 * "pid" 会命中 "ppid"。值必须是十进制数字（"0x.." 这类字段本版不解析）。
 * 溢出保护：超过 9 位就夹到 999999999。 */
static int tm_is_sep(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

static int tm_kv(const char* buf, int len, const char* key, long* out) {
    const int klen = tm_slen(key);
    if (!buf || !key || klen <= 0 || len <= 0) return 0;
    for (int i = 0; i + klen < len; i++) {
        if (i > 0 && !tm_is_sep(buf[i - 1])) continue;
        int k = 0;
        while (k < klen && buf[i + k] == key[k]) k++;
        if (k != klen) continue;
        if (buf[i + klen] != '=') continue;
        int j = i + klen + 1;
        if (j >= len || buf[j] < '0' || buf[j] > '9') continue;
        long v = 0;
        while (j < len && buf[j] >= '0' && buf[j] <= '9') {
            if (v < 100000000L) v = v * 10 + (long)(buf[j] - '0');
            j++;
        }
        *out = v;
        return 1;
    }
    return 0;
}

/* 取 "<key>=<到行尾/空白为止>" 的值（name= 用）。返回 1 = 找到。 */
static int tm_kvs(const char* buf, int len, const char* key, const char** pv, int* pn) {
    const int klen = tm_slen(key);
    if (!buf || !key || klen <= 0 || len <= 0) return 0;
    for (int i = 0; i + klen < len; i++) {
        if (i > 0 && !tm_is_sep(buf[i - 1])) continue;
        int k = 0;
        while (k < klen && buf[i + k] == key[k]) k++;
        if (k != klen) continue;
        if (buf[i + klen] != '=') continue;
        int j = i + klen + 1, n = 0;
        while (j + n < len && !tm_is_sep(buf[j + n]) && n < TM_TEXT_MAX) n++;
        *pv = buf + j;
        *pn = n;
        return 1;
    }
    return 0;
}

/* name 值 -> 显示/打点用的安全字符串：非可打印字节一律换成 '.'（绝不让原始字节进 %s）。 */
static void tm_sanitize(char* dst, const char* src, int n, int cap) {
    int k = 0;
    if (cap <= 0) return;
    for (int i = 0; i < n && k < cap - 1; i++) {
        const unsigned char b = (unsigned char)src[i];
        dst[k++] = (b >= 0x20u && b < 0x7Fu) ? (char)b : '.';
    }
    dst[k] = 0;
}

/* ================= 读 /proc 合成文件（open/read/close，只读） ================= */
static int tm_read(const char* path, char* buf, int cap) {
    if (!buf || cap <= 1) return 0;
    buf[0] = 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;                       /* 文件还没有/没有权限：如实 0 字节 */
    int n = 0;
    for (int guard = 0; guard < 8 && n < cap - 1; guard++) {
        const int rc = (int)read(fd, buf + n, (unsigned)(cap - 1 - n));
        if (rc <= 0) break;
        n += rc;
    }
    (void)close(fd);
    buf[n] = 0;
    return n;
}
static const char* tm_proc_path(int i) {
    tm_scpy(g_path, "/proc/vimtu/proc", (int)sizeof(g_path));
    tm_sdec(g_path, (int)sizeof(g_path), i);
    return g_path;
}

/* ================= 画布基础（全部带边界夹取；绝不进入装饰区） ================= */
static void tm_fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < TM_DECO ? TM_DECO : y;
    int x1 = x + w; if (x1 > TM_W) x1 = TM_W;
    int y1 = y + h; if (y1 > TM_H) y1 = TM_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* r = g_px + (long)yy * TM_W;
        for (int xx = x0; xx < x1; xx++) r[xx] = c;
    }
}
static void tm_hline(int x, int y, int w, uint32_t c) { tm_fill(x, y, w, 1, c); }

/* ================= 文字：向内核要 8-bit 覆盖率（34 号），自己按 alpha 合成 ================= */
static int tm_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
static int tm_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > TM_IN_MAX) k = TM_IN_MAX;
    if (box > TM_COV_W) box = TM_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = TM_COV_W;
    g_req.out_w = box;
    g_req.out_h = TM_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
static inline uint32_t tm_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int r = (((fg >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    const int g = (((fg >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    const int b = (((fg) & 0xFF) * a + ((dst) & 0xFF) * ia) / 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 在 (x,y) 画一段文字（左上角 = em 框顶端，与内核 font_draw_text 同锚点）。返回总宽。 */
static int tm_text(int x, int y, const char* s, uint32_t color, int maxw) {
    if (!s || y < TM_DECO) return 0;            /* 装饰区归合成器：绝不画进 y<25 */
    if (x < 0) x = 0;
    if (maxw > TM_W - x) maxw = TM_W - x;
    const int n = tm_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < TM_IN_MAX) {
            const int st = tm_u8_step(s, off + k);
            if (k + st > TM_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = tm_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < TM_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < TM_DECO || dy >= TM_H) continue;
            const unsigned char* rw = g_cov + ry * TM_COV_W;
            uint32_t* dr = g_px + (long)dy * TM_W;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= TM_W) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = tm_blend(dr[dx], color, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}

/* ================= 整帧 ================= */
static void tm_draw(void) {
    tm_fill(0, TM_DECO, TM_W, TM_H - TM_DECO, CO_BG);

    /* 表头：CPU <x>%  FPS <y>  WIN <z> */
    g_text[0] = 0;
    tm_scat(g_text, "CPU ", TM_TEXT_MAX);       tm_sdec(g_text, TM_TEXT_MAX, g_cpu);
    tm_scat(g_text, "%  FPS ", TM_TEXT_MAX);    tm_sdec(g_text, TM_TEXT_MAX, g_fps);
    tm_scat(g_text, "  WIN ", TM_TEXT_MAX);     tm_sdec(g_text, TM_TEXT_MAX, g_wins);
    (void)tm_text(TM_PAD, TM_HDR_Y, g_text, CO_HEAD, TM_W - 2 * TM_PAD);

    /* 内存行：PAGES <tot>/<free>  HEAP <used>/<total> */
    g_text[0] = 0;
    tm_scat(g_text, "PAGES ", TM_TEXT_MAX);     tm_sdec(g_text, TM_TEXT_MAX, g_pg_total);
    tm_scat(g_text, "/", TM_TEXT_MAX);          tm_sdec(g_text, TM_TEXT_MAX, g_pg_free);
    tm_scat(g_text, "  HEAP ", TM_TEXT_MAX);    tm_sdec(g_text, TM_TEXT_MAX, g_heap_used);
    tm_scat(g_text, "/", TM_TEXT_MAX);          tm_sdec(g_text, TM_TEXT_MAX, g_heap_total);
    (void)tm_text(TM_PAD, TM_MEM_Y, g_text, CO_MEM, TM_W - 2 * TM_PAD);

    tm_hline(TM_PAD, TM_SEP_Y, TM_W - 2 * TM_PAD, CO_SEP);

    /* 进程行：[<i>] pid=<pid> <name>  cpu=<‰>‰  pages=<p> */
    int y = TM_PROCS_Y;
    for (int r = 0; r < g_shown && r < TM_ROWS; r++) {
        const struct tm_slot* s = &g_slot[r];
        g_text[0] = 0;
        tm_scat(g_text, "[", TM_TEXT_MAX);          tm_sdec(g_text, TM_TEXT_MAX, s->idx);
        tm_scat(g_text, "] pid=", TM_TEXT_MAX);     tm_sdec(g_text, TM_TEXT_MAX, s->pid);
        tm_scat(g_text, " ", TM_TEXT_MAX);          tm_scat(g_text, s->name, TM_TEXT_MAX);
        tm_scat(g_text, "  cpu=", TM_TEXT_MAX);     tm_sdec(g_text, TM_TEXT_MAX, s->cpu);
        tm_scat(g_text, "\xE2\x80\xB0  pages=", TM_TEXT_MAX);   /* U+2030 ‰ */
        tm_sdec(g_text, TM_TEXT_MAX, s->pages);
        (void)tm_text(TM_PAD, y, g_text, CO_TEXT, TM_W - 2 * TM_PAD);
        y += TM_LH;
    }
    if (g_shown == 0)
        (void)tm_text(TM_PAD, TM_PROCS_Y, "(no live task slot)", CO_EMPTY, TM_W - 2 * TM_PAD);

    /* 底部固定提示：本版不接结束任务 */
    (void)tm_text(TM_PAD, TM_HINT_Y, "kernel task: end NOT available (n/a)", CO_HINT, TM_W - 2 * TM_PAD);
}

static int tm_submit(int f) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, TM_W, TM_H);
    const int rc = wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    if (f <= 3 || (f % 30) == 0) printf("[TMGR] frame f=%d rc=%d\n", f, rc);
    return rc;
}

/* ================= 一次刷新：重读 /proc -> 解析 -> 打点 -> 重绘 -> 提交 ================= */
static void tm_refresh(void) {
    long v = 0;
    int bytes = 0;

    /* ---- 1) /proc/vimtu/tasks：头一行 tasks n=<N> procs=<M> max=<K> ver=1 ---- */
    g_n = g_procs = g_max = 0;
    bytes = tm_read("/proc/vimtu/tasks", g_fbuf, TM_SMALL_MAX);
    printf("[TMGR] src name=vimtu/tasks bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0) {
        if (tm_kv(g_fbuf, bytes, "n", &v))     g_n = (int)v;
        if (tm_kv(g_fbuf, bytes, "procs", &v)) g_procs = (int)v;
        if (tm_kv(g_fbuf, bytes, "max", &v))   g_max = (int)v;
    }
    printf("[TMGR] tasks n=%d procs=%d max=%d\n", g_n, g_procs, g_max);

    /* ---- 2) /proc/vimtu/sysinfo：cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz> ---- */
    g_cpu = g_fps = g_wins = 0;
    bytes = tm_read("/proc/vimtu/sysinfo", g_fbuf, TM_SMALL_MAX);
    printf("[TMGR] src name=vimtu/sysinfo bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0) {
        if (tm_kv(g_fbuf, bytes, "cpu", &v))  g_cpu = (int)v;
        if (tm_kv(g_fbuf, bytes, "fps", &v))  g_fps = (int)v;
        if (tm_kv(g_fbuf, bytes, "wins", &v)) g_wins = (int)v;
        /* ticks / irq / pit 本版不显示（界面没有位置），但仍读一遍确认文件完整 */
        (void)tm_kv(g_fbuf, bytes, "ticks", &v);
        (void)tm_kv(g_fbuf, bytes, "irq", &v);
        (void)tm_kv(g_fbuf, bytes, "pit", &v);
    }
    printf("[TMGR] sys cpu=%d pct fps=%d wins=%d\n", g_cpu, g_fps, g_wins);

    /* ---- 3) /proc/vimtu/meminfo：首行 pages total=.. free=.. heap_used=.. heap_total=.. ram_top=0x.. ---- */
    g_pg_total = g_pg_free = g_heap_used = g_heap_total = 0;
    bytes = tm_read("/proc/vimtu/meminfo", g_fbuf, TM_SMALL_MAX);
    printf("[TMGR] src name=vimtu/meminfo bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0) {
        if (tm_kv(g_fbuf, bytes, "total", &v))      g_pg_total = (int)v;
        if (tm_kv(g_fbuf, bytes, "free", &v))       g_pg_free = (int)v;
        if (tm_kv(g_fbuf, bytes, "heap_used", &v))  g_heap_used = (int)v;
        if (tm_kv(g_fbuf, bytes, "heap_total", &v)) g_heap_total = (int)v;
    }
    printf("[TMGR] mem total=%d free=%d heap=%d\n", g_pg_total, g_pg_free, g_heap_used);

    /* ---- 4) /proc/vimtu/proc<i>，i = 0 .. min(n-1, 可见行数-1)；空文件 = 槽位不存活 -> 跳过 ---- */
    g_rows = (g_n < TM_ROWS) ? g_n : TM_ROWS;
    if (g_rows < 0) g_rows = 0;
    g_shown = 0;
    int logged = 0;
    for (int i = 0; i < g_rows; i++) {
        const int b = tm_read(tm_proc_path(i), g_line, TM_LINE_MAX);
        if (b <= 0) continue;                    /* 不存活：读回 0 字节，不是错误 */
        long pid = 0, cpu = 0, pages = 0;
        struct tm_slot* s = &g_slot[g_shown];
        (void)tm_kv(g_line, b, "pid", &pid);
        (void)tm_kv(g_line, b, "cpu", &cpu);
        (void)tm_kv(g_line, b, "pages", &pages);
        s->idx = i;
        s->pid = (int)pid;
        s->cpu = (int)cpu;
        s->pages = (int)pages;
        s->name[0] = 0;
        const char* nv = 0;
        int nl = 0;
        if (tm_kvs(g_line, b, "name", &nv, &nl)) tm_sanitize(s->name, nv, nl, TM_NAME_MAX);
        if (logged < 3) {                        /* 只打前 3 个存活槽 */
            printf("[TMGR] slot i=%d pid=%d kind=%s cpu=%d pages=%d name=%s\n",
                   i, s->pid, (s->pid > 0) ? "proc" : "task", s->cpu, s->pages, s->name);
            logged++;
        }
        g_shown++;
    }
    printf("[TMGR] rows=%d shown=%d\n", g_rows, g_shown);

    g_refresh++;
    printf("[TMGR] refresh n=%d\n", g_refresh);

    tm_draw();
    (void)tm_submit(g_frame);
    g_frame++;
}

int main(void) {
    printf("[TMGR] ver=1 pid=%d w=%d h=%d\n", getpid(), TM_W, TM_H);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(TM_W, TM_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(TM_W * TM_H * 4));
    printf("[TMGR] seat=%d surf=%d shm=%d bytes=%d\n", g_seat, g_surf, g_shm, TM_W * TM_H * 4);
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) { printf("[TMGR] FAILED seat/surface/shm\n"); return 1; }

    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(TM_W * TM_H * 4), &va) != 0 || !va) {
        printf("[TMGR] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "任务管理器");
    (void)wl_surface_set_app(g_surf, "tmgr");
    printf("[TMGR] map va=0x%x w=%d h=%d\n", (unsigned)(unsigned long)va, TM_W, TM_H);

    /* 第 1 帧：先读一次 /proc 再画（不画空窗口） */
    tm_refresh();
    unsigned long next = vimtu64_ticks() + TM_PERIOD;

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) {
            printf("[TMGR] dispatch rc=%d\n", n);
            break;
        }
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ CLOSE 是**控制类事件**——按 kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，
               控制类事件的 se.surf **恒为 0**（只有 x/y 是几何量：CLOSE = 窗口位置、
               RESIZE = 新宽高），内核把窗口从屏上摘掉之后才把 type=7 投给拥有者。
               所以这里**不能**再要求 `e->surf == g_surf`：旧写法实测后果是——点关闭
               按钮窗口消失了，但 `[TMGR] exit` 一行都没有、进程永远留在 dispatch
               循环里（窗口与进程双泄漏）。一条 type=7 的语义就是「你的窗口被关了」。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[TMGR] exit reason=close frames=%d refresh=%d\n", g_frame - 1, g_refresh);
                return 0;
            }
            if (e->ev.type != V64_EV_MOUSE_DOWN) continue;
            if (e->surf != (uint32_t)g_surf || !e->inside) continue;
            if ((e->ev.code & V64_EV_BTN_LEFT) || (e->ev.buttons & V64_EV_BTN_LEFT)) {
                /* 本版不接任何动作（内核任务不可结束；进程 kill 本批不接） */
                printf("[TMGR] click sx=%d sy=%d action=none\n", e->sx, e->sy);
            }
        }
        /* 1 秒（250 tick）刷一次：重新读 /proc + 重绘 + commit */
        const unsigned long now = vimtu64_ticks();
        if ((long)(now - next) >= 0) {
            next = now + TM_PERIOD;
            tm_refresh();
        }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[TMGR] exit reason=loop frames=%d refresh=%d\n", g_frame - 1, g_refresh);
    return 0;
}
