/* user/apps/monitor.c —— 内核「系统监视器」（kernel/gui64.cpp:3371-3452 的 mon_draw / app_monitor_open64，
 * 420×340）搬到 ring-3 的 /bin/monitor.elf（**只读**，第一版）。
 *
 * 为什么搬（而不是调内核）：② 的终局是"内核里只留通道，应用全在用户态"。
 * 这一版搬走的：整窗自绘（标题 / CPU 行 / 中断 tick 行 / 物理内存 / 页池 / 内核堆 /
 *   堆归属明细最多 6 条 / 窗口数），1 秒周期**重读 /proc 合成文件**并重绘
 *   （数据来源从内核表改成读文件）。
 * 留在内核的：surface 表 / shm / seat 事件 / 合成上屏（wl64 那一层）+ 字形光栅化
 *   （34 号 wl_text_raster）+ /proc/vimtu 的合成渲染本身。
 *
 * 与内核窗口 1:1 对齐的字段（行序 / 行高 / 左边距 / 缩进 / 颜色口径都照 mon_draw）：
 *   系统监视器（实时）
 *   外壳忙占比 : <cpu>%    帧率 <fps>
 *   中断总数 <irq>   ticks <ticks>
 *   物理内存 <ram> MB
 *   页池 <free/1024> / <total/1024> MB free
 *   内核堆 <heap_used/1024> / <heap_total/1024> KB
 *   堆归属明细：
 *     <name>  <bytes/1024> KB        （bytes==0 跳过，最多 6 条，缩进 +8）
 *   窗口数：<wins>
 * 内核原版的行距：标题 -> +26、正文 -> +20、堆归属标题 -> +24（lh+4）、owner -> +16（lh-4）、
 *   窗口数 -> owner 末行 +4。这里逐条照抄。
 *
 * ★ 本版**有意**不做：没有点击动作（左键只打一行 [MON] click … action=none）、
 *   没有滚动 / 选中 / 缩放（surface 固定 420×340）、不写任何文件。
 *
 * ★ ring-3 三条硬性（与 taskmgr.c / notepad.c 同一套骨架）：
 *   1) 缓冲区第 0..24 行属于标题栏（合成器画、也不会把点击路由进来），所以 420×340 的 surface 里
 *      有 25 行是装饰区，内容从 MON_DECO=25 起画（mon_fill / mon_text 都夹取）；
 *   2) 颜色用 0xFFRRGGBB（bit31..24 = alpha，0x00 = 全透明被跳过）；
 *   3) 未 commit + wl_display_dispatch 不上屏（每次刷新都 attach+damage+commit+dispatch）。
 *
 * ★ 64 KiB 装载区约束：**不内置**字库/大字符串表/大数组，所有文字都走 34 号 wl_text_raster
 *   借内核字形（拿 8-bit 覆盖率自己按 alpha 合成）。最大全局数组 = 覆盖率盒 512*24 = 12288 B。
 *
 * 数据来源（只读合成文件）：
 *   /proc/vimtu/sysinfo  一行：cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz>
 *   /proc/vimtu/meminfo  首行：pages total=<n> free=<n> heap_used=<n> heap_total=<n> ram_top=0x<hex> ram=<MiB>
 *                        其后每行：owner name=<ASCII<=8> bytes=<n>
 *
 * 打点契约（验收夹具按这个 grep，格式别改；一行一次 printf）：
 *   [MON] ver=1 pid=%d w=%d h=%d
 *   [MON] seat=%d surf=%d shm=%d bytes=%d
 *   [MON] map va=0x%x w=%d h=%d
 *   [MON] src name=vimtu/sysinfo bytes=%d ok=%d
 *   [MON] src name=vimtu/meminfo bytes=%d ok=%d
 *   [MON] sys cpu=%d pct fps=%d wins=%d
 *   [MON] mem ram=%d total=%d free=%d heap=%d hypertotal=%d
 *   [MON] owner i=%d name=%s kb=%d
 *   [MON] rows=%d
 *   [MON] refresh n=%d
 *   [MON] frame f=%d rc=%d                                      （f<=3 或 f%30==0 才打）
 *   [MON] click sx=%d sy=%d action=none                         （左键只记录，无动作）
 *   [MON] exit reason=%s frames=%d refresh=%d
 */

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何（surface 坐标；内容绝不进入 y<25，也绝不越过 y=340） ----------------
 * 加总自检（行高 20，左边距 12，从 y=25+10 起）：
 *   装饰区            0 .. 24      （归合成器，内容不画）
 *   标题              35 .. 59     （光栅盒 24 高；可见字形约 37..53）
 *   CPU 行            61 .. 85
 *   中断/ticks 行     81 -> 由 MON_IRQ_Y 决定（CPU 行 +20）
 *   物理内存          101
 *   页池              121
 *   内核堆            141
 *   堆归属明细：      165
 *   每条 owner        185 / 201 / 217 / 233 / 249 / 265（+16，最多 6 条）
 *   窗口数：          285（末条 owner +4，字形到 ~309）
 * 最坏情况 309 < 340：永不越界。
 */
#define MON_W        420           /* surface 宽 = 窗口宽（与内核窗口一致） */
#define MON_H        340           /* surface 高（含 25 行装饰区） */
#define MON_DECO     25            /* 合成器画标题栏的那 25 行：内容不许画进去 */
#define MON_PAD      12            /* 左边距（= 内核 mon_draw 的 client_x + 12） */
#define MON_LH       20            /* 行高 */

#define MON_TITLE_Y  (MON_DECO + 10)            /* 35 */
#define MON_CPU_Y    (MON_TITLE_Y + MON_LH + 6)/* 61（内核标题后 y += lh + 6） */
#define MON_IRQ_Y    (MON_CPU_Y + MON_LH)       /* 81 */
#define MON_RAM_Y    (MON_IRQ_Y + MON_LH)       /* 101 */
#define MON_POOL_Y   (MON_RAM_Y + MON_LH)       /* 121 */
#define MON_HEAP_Y   (MON_POOL_Y + MON_LH)      /* 141 */
#define MON_OWN_Y    (MON_HEAP_Y + MON_LH + 4)  /* 165（内核 lh + 4） */
#define MON_OWN_STEP (MON_LH - 4)               /* 16（内核 lh - 4） */
#define MON_OWN_MAX  6                          /* 最多画 6 条 owner */
#define MON_OWN_XOFF 8                          /* owner 行缩进 +8（内核 x + 8） */
#define MON_ROWS_FIXED 8                        /* 固定 8 行正文（见上图，owner 不计） */

/* ---------------- 缓冲上限（全部静态，运行时不要堆） ---------------- */
#define MON_COV_W     512           /* 覆盖率盒宽上限 = 内核 SC64_TEXT_W_MAX64（同 notepad.c） */
#define MON_RAST_H    24            /* 单次光栅化的覆盖率盒高（>= MON_LH） */
#define MON_IN_MAX    180           /* 单次 UTF-8 字节上限（内核硬上限 191，留余量） */
#define MON_TEXT_MAX  160           /* 一行显示文本的最大字节数 */
#define MON_NAME_MAX  12            /* owner 名（ASCII<=8）的保留字节数 */
#define MON_SMALL_MAX 1024          /* sysinfo / meminfo 单次读缓冲 */
#define MON_PERIOD    250ul         /* 1 秒 = 250 PIT tick（内核 PIT 250 Hz） */

/* ---------------- 颜色（0xFFRRGGBB，与 mon_draw 的 rgb() 对齐） ---------------- */
#define CO_BG        0xFFF7F8FAu   /* 客户区底色（浅灰，暗字判据靠它衬托） */
#define CO_TITLE     0xFF003C78u   /* rgb(0,60,120)：标题 + 堆归属明细标题 */
#define CO_TEXT      0xFF282828u   /* rgb(40,40,40)：正文 */
#define CO_OWNER     0xFF3C3C3Cu   /* rgb(60,60,60)：owner 行 */

/* ---------------- 状态 ---------------- */
static uint32_t* g_px = 0;
static int g_surf = 0, g_shm = 0, g_seat = 0;

/* sysinfo 首行 */
static int g_cpu = 0, g_fps = 0, g_wins = 0;
static long g_ticks = 0, g_irq = 0;
/* meminfo 首行 */
static int g_pg_total = 0, g_pg_free = 0;
static int g_heap_used = 0, g_heap_total = 0;
static int g_ram_mb = 0;
/* meminfo 的 owner 行（bytes==0 跳过） */
static int  g_owner_n = 0;
static char g_owner_name[MON_OWN_MAX][MON_NAME_MAX];
static int  g_owner_kb[MON_OWN_MAX];

static int g_rows = 0;                                      /* 本次实画的正文行数 */
static int g_frame = 1;                                     /* 帧号（每次 commit 一帧） */
static int g_refresh = 0;                                   /* 刷新次数（每次重读 /proc） */

/* 静态缓冲（实测合计：12288 + 1024 + 160 + 240 + 72 + 24 = 13808 B ≈ 13.5 KiB） */
static unsigned char g_cov[MON_COV_W * MON_RAST_H];
static char g_fbuf[MON_SMALL_MAX];
static char g_text[MON_TEXT_MAX];
static struct v64_text_req g_req;

/* ================= 小工具（运行时只有 4 KiB 堆，全部静态） ================= */
static int mon_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void mon_scat(char* d, const char* s, int cap) {
    int n = mon_slen(d);
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    if (cap > 0) d[n] = 0;
}
/* 十进制追加（ticks/irq 可能是大数，统一走 unsigned long long） */
static void mon_sdec(char* d, int cap, unsigned long long v) {
    char t[24]; int k = 0;
    if (v == 0) t[k++] = '0';
    while (v) { t[k++] = (char)('0' + (int)(v % 10)); v /= 10; }
    int n = mon_slen(d);
    while (k > 0 && n < cap - 1) d[n++] = t[--k];
    if (cap > 0) d[n] = 0;
}

/* ================= ASCII 解析：只认 "<key>=<十进制>" =================
 * key 必须从 token 边界起步（行首 / 空白）——否则 "total" 会命中 "heap_total"、
 * "ram" 会命中 "ram_top"、"pid" 会命中 "ppid"。（与 taskmgr.c 的 tm_kv 同一口径。）
 * 溢出保护：超过 9 位就夹住不再放大。
 */
static int mon_is_sep(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

static int mon_kv(const char* buf, int len, const char* key, long* out) {
    const int klen = mon_slen(key);
    if (!buf || !key || klen <= 0 || len <= 0) return 0;
    for (int i = 0; i + klen < len; i++) {
        if (i > 0 && !mon_is_sep(buf[i - 1])) continue;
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
static int mon_kvs(const char* buf, int len, const char* key, const char** pv, int* pn) {
    const int klen = mon_slen(key);
    if (!buf || !key || klen <= 0 || len <= 0) return 0;
    for (int i = 0; i + klen < len; i++) {
        if (i > 0 && !mon_is_sep(buf[i - 1])) continue;
        int k = 0;
        while (k < klen && buf[i + k] == key[k]) k++;
        if (k != klen) continue;
        if (buf[i + klen] != '=') continue;
        int j = i + klen + 1, n = 0;
        while (j + n < len && !mon_is_sep(buf[j + n]) && n < MON_TEXT_MAX) n++;
        *pv = buf + j;
        *pn = n;
        return 1;
    }
    return 0;
}

/* name 值 -> 显示/打点用的安全字符串：非可打印字节一律换成 '.'（绝不让原始字节进 %s）。 */
static void mon_sanitize(char* dst, const char* src, int n, int cap) {
    int k = 0;
    if (cap <= 0) return;
    for (int i = 0; i < n && k < cap - 1; i++) {
        const unsigned char b = (unsigned char)src[i];
        dst[k++] = (b >= 0x20u && b < 0x7Fu) ? (char)b : '.';
    }
    dst[k] = 0;
}

/* ================= 读 /proc 合成文件（open/read/close，只读） ================= */
static int mon_read(const char* path, char* buf, int cap) {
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

/* ================= 画布基础（全部带边界夹取；绝不进入装饰区） ================= */
static void mon_fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < MON_DECO ? MON_DECO : y;
    int x1 = x + w; if (x1 > MON_W) x1 = MON_W;
    int y1 = y + h; if (y1 > MON_H) y1 = MON_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* r = g_px + (long)yy * MON_W;
        for (int xx = x0; xx < x1; xx++) r[xx] = c;
    }
}

/* ================= 文字：向内核要 8-bit 覆盖率（34 号），自己按 alpha 合成 ================= */
static int mon_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
static int mon_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > MON_IN_MAX) k = MON_IN_MAX;
    if (box > MON_COV_W) box = MON_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = MON_COV_W;
    g_req.out_w = box;
    g_req.out_h = MON_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
static inline uint32_t mon_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int r = (((fg >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    const int g = (((fg >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    const int b = (((fg) & 0xFF) * a + ((dst) & 0xFF) * ia) / 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 在 (x,y) 画一段文字（左上角 = em 框顶端，与内核 font_draw_text 同锚点）。返回总宽。 */
static int mon_text(int x, int y, const char* s, uint32_t color, int maxw) {
    if (!s || y < MON_DECO || y >= MON_H) return 0;          /* 装饰区/画面外：不画 */
    if (x < 0) x = 0;
    if (x >= MON_W) return 0;
    if (maxw > MON_W - x) maxw = MON_W - x;
    const int n = mon_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < MON_IN_MAX) {
            const int st = mon_u8_step(s, off + k);
            if (k + st > MON_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = mon_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < MON_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < MON_DECO || dy >= MON_H) continue;
            const unsigned char* rw = g_cov + ry * MON_COV_W;
            uint32_t* dr = g_px + (long)dy * MON_W;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= MON_W) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = mon_blend(dr[dx], color, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}

/* ================= 整帧（行序 / 间距 / 缩进 1:1 对齐内核 mon_draw） ================= */
static void mon_draw(void) {
    mon_fill(0, MON_DECO, MON_W, MON_H - MON_DECO, CO_BG);

    /* 1) 标题 */
    (void)mon_text(MON_PAD, MON_TITLE_Y, "系统监视器（实时）", CO_TITLE, MON_W - 2 * MON_PAD);

    /* 2) 外壳忙占比 : <cpu>%    帧率 <fps> */
    g_text[0] = 0;
    mon_scat(g_text, "外壳忙占比 : ", MON_TEXT_MAX); mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_cpu);
    mon_scat(g_text, "%    帧率 ", MON_TEXT_MAX);    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_fps);
    (void)mon_text(MON_PAD, MON_CPU_Y, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    /* 3) 中断总数 <irq>   ticks <ticks> */
    g_text[0] = 0;
    mon_scat(g_text, "中断总数 ", MON_TEXT_MAX);   mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_irq);
    mon_scat(g_text, "   ticks ", MON_TEXT_MAX);   mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_ticks);
    (void)mon_text(MON_PAD, MON_IRQ_Y, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    /* 4) 物理内存 <ram> MB */
    g_text[0] = 0;
    mon_scat(g_text, "物理内存 ", MON_TEXT_MAX);   mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_ram_mb);
    mon_scat(g_text, " MB", MON_TEXT_MAX);
    (void)mon_text(MON_PAD, MON_RAM_Y, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    /* 5) 页池 <free/1024> / <total/1024> MB free */
    g_text[0] = 0;
    mon_scat(g_text, "页池 ", MON_TEXT_MAX);
    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)(g_pg_free / 1024));
    mon_scat(g_text, " / ", MON_TEXT_MAX);
    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)(g_pg_total / 1024));
    mon_scat(g_text, " MB free", MON_TEXT_MAX);
    (void)mon_text(MON_PAD, MON_POOL_Y, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    /* 6) 内核堆 <heap_used/1024> / <heap_total/1024> KB */
    g_text[0] = 0;
    mon_scat(g_text, "内核堆 ", MON_TEXT_MAX);
    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)(g_heap_used / 1024));
    mon_scat(g_text, " / ", MON_TEXT_MAX);
    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)(g_heap_total / 1024));
    mon_scat(g_text, " KB", MON_TEXT_MAX);
    (void)mon_text(MON_PAD, MON_HEAP_Y, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    /* 7) 堆归属明细：+ 每条 owner 一行（缩进 +8，行距 16） */
    (void)mon_text(MON_PAD, MON_OWN_Y, "堆归属明细：", CO_TITLE, MON_W - 2 * MON_PAD);
    int y = MON_OWN_Y + MON_LH;
    for (int i = 0; i < g_owner_n && i < MON_OWN_MAX; i++) {
        g_text[0] = 0;
        mon_scat(g_text, g_owner_name[i], MON_TEXT_MAX);
        mon_scat(g_text, "  ", MON_TEXT_MAX);
        mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_owner_kb[i]);
        mon_scat(g_text, " KB", MON_TEXT_MAX);
        (void)mon_text(MON_PAD + MON_OWN_XOFF, y, g_text, CO_OWNER, MON_W - 2 * MON_PAD - MON_OWN_XOFF);
        y += MON_OWN_STEP;
    }

    /* 8) 窗口数：<wins>（末条 owner +4） */
    g_text[0] = 0;
    mon_scat(g_text, "窗口数：", MON_TEXT_MAX);
    mon_sdec(g_text, MON_TEXT_MAX, (unsigned long long)g_wins);
    (void)mon_text(MON_PAD, y + 4, g_text, CO_TEXT, MON_W - 2 * MON_PAD);

    g_rows = MON_ROWS_FIXED + (g_owner_n < MON_OWN_MAX ? g_owner_n : MON_OWN_MAX);
}

static int mon_submit(int f) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, MON_W, MON_H);
    const int rc = wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    if (f <= 3 || (f % 30) == 0) printf("[MON] frame f=%d rc=%d\n", f, rc);
    return rc;
}

/* meminfo 的 owner 行：从第 2 行起每行一条 "owner name=<..> bytes=<n>" */
static void mon_parse_owners(int bytes) {
    g_owner_n = 0;
    int line = 0, p = 0;
    while (p < bytes && g_owner_n < MON_OWN_MAX) {
        int e = p;
        while (e < bytes && g_fbuf[e] != '\n' && g_fbuf[e] != '\r') e++;
        const int len = e - p;
        if (line > 0 && len > 0) {
            long bb = 0;
            if (mon_kv(g_fbuf + p, len, "bytes", &bb) && bb > 0) {
                const char* nv = 0;
                int nl = 0;
                if (mon_kvs(g_fbuf + p, len, "name", &nv, &nl))
                    mon_sanitize(g_owner_name[g_owner_n], nv, nl, MON_NAME_MAX);
                else
                    g_owner_name[g_owner_n][0] = 0;
                g_owner_kb[g_owner_n] = (int)(bb / 1024);
                g_owner_n++;
            }
        }
        line++;
        p = e + 1;
        while (p < bytes && (g_fbuf[p] == '\n' || g_fbuf[p] == '\r')) p++;
    }
}

/* ================= 一次刷新：重读 /proc -> 解析 -> 打点 -> 重绘 -> 提交 ================= */
static void mon_refresh(void) {
    long v = 0;
    int bytes = 0;

    /* ---- 1) /proc/vimtu/sysinfo：cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz> ---- */
    g_cpu = g_fps = g_wins = 0;
    g_ticks = g_irq = 0;
    bytes = mon_read("/proc/vimtu/sysinfo", g_fbuf, MON_SMALL_MAX);
    printf("[MON] src name=vimtu/sysinfo bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0) {
        if (mon_kv(g_fbuf, bytes, "cpu", &v))   g_cpu = (int)v;
        if (mon_kv(g_fbuf, bytes, "fps", &v))   g_fps = (int)v;
        if (mon_kv(g_fbuf, bytes, "wins", &v))  g_wins = (int)v;
        if (mon_kv(g_fbuf, bytes, "ticks", &v)) g_ticks = v;
        if (mon_kv(g_fbuf, bytes, "irq", &v))   g_irq = v;
        (void)mon_kv(g_fbuf, bytes, "pit", &v);      /* pit 界面没有位置，读一遍确认文件完整 */
    }

    /* ---- 2) /proc/vimtu/meminfo：首行 pages total=.. free=.. heap_used=.. heap_total=..
     *        ram_top=0x.. ram=<MiB>；其后每行 owner name=<..> bytes=<n> ---- */
    g_pg_total = g_pg_free = g_heap_used = g_heap_total = 0;
    g_ram_mb = 0;
    bytes = mon_read("/proc/vimtu/meminfo", g_fbuf, MON_SMALL_MAX);
    printf("[MON] src name=vimtu/meminfo bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0) {
        /* 只认首行：把 len 截到第一个换行，避免 owner 行里的同名键干扰 */
        int hlen = 0;
        while (hlen < bytes && g_fbuf[hlen] != '\n' && g_fbuf[hlen] != '\r') hlen++;
        if (mon_kv(g_fbuf, hlen, "total", &v))       g_pg_total = (int)v;   /* 不会命中 heap_total */
        if (mon_kv(g_fbuf, hlen, "free", &v))        g_pg_free = (int)v;
        if (mon_kv(g_fbuf, hlen, "heap_used", &v))   g_heap_used = (int)v;
        if (mon_kv(g_fbuf, hlen, "heap_total", &v))  g_heap_total = (int)v;
        /* ram_top=0x.. 不是十进制：mon_kv 自己跳过；ram=<MiB> 才命中 */
        if (mon_kv(g_fbuf, hlen, "ram", &v))         g_ram_mb = (int)v;
        mon_parse_owners(bytes);
    } else {
        g_owner_n = 0;
    }

    /* ---- 3) 打点（与契约逐字一致） ---- */
    printf("[MON] sys cpu=%d pct fps=%d wins=%d\n", g_cpu, g_fps, g_wins);
    printf("[MON] mem ram=%d total=%d free=%d heap=%d hypertotal=%d\n",
           g_ram_mb, g_pg_total, g_pg_free, g_heap_used, g_heap_total);
    for (int i = 0; i < g_owner_n; i++)
        printf("[MON] owner i=%d name=%s kb=%d\n", i, g_owner_name[i], g_owner_kb[i]);

    /* ---- 4) 重绘 + 提交 ---- */
    g_refresh++;
    mon_draw();
    printf("[MON] rows=%d\n", g_rows);
    printf("[MON] refresh n=%d\n", g_refresh);
    (void)mon_submit(g_frame);
    g_frame++;
}

int main(void) {
    printf("[MON] ver=1 pid=%d w=%d h=%d\n", getpid(), MON_W, MON_H);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(MON_W, MON_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(MON_W * MON_H * 4));
    printf("[MON] seat=%d surf=%d shm=%d bytes=%d\n", g_seat, g_surf, g_shm, MON_W * MON_H * 4);
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) { printf("[MON] FAILED seat/surface/shm\n"); return 1; }

    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(MON_W * MON_H * 4), &va) != 0 || !va) {
        printf("[MON] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "系统监视器");
    (void)wl_surface_set_app(g_surf, "monitor-app");
    printf("[MON] map va=0x%x w=%d h=%d\n", (unsigned)(unsigned long)va, MON_W, MON_H);

    /* 第 1 帧：先读一次 /proc 再画（不画空窗口） */
    mon_refresh();
    unsigned long next = vimtu64_ticks() + MON_PERIOD;

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) {
            printf("[MON] dispatch rc=%d\n", n);
            break;
        }
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ CLOSE 是**控制类事件**——按 kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，
               控制类事件的 se.surf **恒为 0**（只有 x/y 是几何量：CLOSE = 窗口位置、
               RESIZE = 新宽高），内核把窗口从屏上摘掉之后才把 type=7 投给拥有者。
               所以这里**不能**再要求 `e->surf == g_surf`：旧写法实测后果是——点关闭
               按钮窗口消失了，但 `[MON] exit` 一行都没有、进程永远留在 dispatch
               循环里（窗口与进程双泄漏）。一条 type=7 的语义就是「你的窗口被关了」。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[MON] exit reason=close frames=%d refresh=%d\n", g_frame - 1, g_refresh);
                return 0;
            }
            if (e->ev.type != V64_EV_MOUSE_DOWN) continue;
            if (e->surf != (uint32_t)g_surf || !e->inside) continue;
            if ((e->ev.code & V64_EV_BTN_LEFT) || (e->ev.buttons & V64_EV_BTN_LEFT)) {
                /* 本版不接任何动作：只记一行（不滚动 / 不选中 / 不写文件） */
                printf("[MON] click sx=%d sy=%d action=none\n", e->sx, e->sy);
            }
        }
        /* 1 秒（250 tick）刷一次：重新读 /proc + 重绘 + commit */
        const unsigned long now = vimtu64_ticks();
        if ((long)(now - next) >= 0) {
            next = now + MON_PERIOD;
            mon_refresh();
        }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[MON] exit reason=loop frames=%d refresh=%d\n", g_frame - 1, g_refresh);
    return 0;
}
