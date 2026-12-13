/* user/apps/about.c —— 内核「关于 VimtuOS」窗口（kernel/gui64.cpp:3467-3506 的
 * about_draw / app_about_open64，200,100 起 400×260）搬到 ring-3 的等价版本。
 *
 * 为什么要搬（而不是调内核）：② 的终局是「内核里只留通道，应用全在用户态」。
 * 这一版搬走的：整窗自绘（标题行 / 说明行 / build 行 / 引导行 / 桌面行 / 物理内存行）。
 * 留在内核的：surface 表 / shm / seat 事件 / 合成上屏（wl64 那一层）+ 字形光栅化
 *   （34 号 text_raster）+ /proc 的合成渲染本身。
 *
 * 数据来源（**只读合成文件**，运行期不碰内核表）：
 *   /proc/version        一行：VimtuOS <version> x86_64 (VimtuOS kernel; /proc is synthetic)
 *   /proc/vimtu/meminfo  首行：pages total=<n> free=<n> heap_used=<n> heap_total=<n>
 *                              ram_top=0x<hex> ram=<MiB>
 *   ★ 版本行必须是**读出来的真值**（内核版是编译期常量，ring-3 版只能读文件）；
 *     "物理内存 <n> MB" 用 meminfo 的 ram=<MiB>（内核版用 mem_total_ram_64()）。
 *   ★ 本程序是**静态页**：只在启动时各读一次（不需要每秒刷新；界面每秒重提交同一帧
 *     只是为了 1 fps 重绘节奏 + 帧号证据，不重读 /proc）。
 *
 * ★ ring-3 三条硬性（与 taskmgr.c / notepad.c / mines.c 同一套骨架）：
 *   1) 缓冲区第 0..24 行属于标题栏（合成器画，也不会把点击路由进来），所以 400×260 的
 *      surface 里有 25 行是装饰区，内容从 AB_DECO=25 起画（ab_fill / ab_text 都夹取）；
 *   2) 颜色用 0xFFRRGGBB（bit31..24 = alpha，0x00 = 全透明被跳过）；
 *   3) 未 commit + wl_display_dispatch 不上屏（每次重绘都 attach+damage+commit+dispatch）。
 *
 * ★ 64 KiB 装载区约束：**不内置**字库/大字符串表，所有文字都走 34 号 wl_text_raster
 *   借内核字形（拿 8-bit 覆盖率自己按 alpha 合成）。全局缓冲 ~13.5 KiB，最大一块 12288 B。
 *
 * 打点契约（验收夹具按这个 grep，格式别改；一行一次 printf）：
 *   [ABOUT] ver=1 pid=%d w=%d h=%d
 *   [ABOUT] seat=%d surf=%d shm=%d bytes=%d
 *   [ABOUT] map va=0x%x w=%d h=%d
 *   [ABOUT] src name=version bytes=%d ok=%d
 *   [ABOUT] verline text=%s
 *   [ABOUT] src name=vimtu/meminfo bytes=%d ok=%d
 *   [ABOUT] ram mb=%d
 *   [ABOUT] frame f=%d rc=%d                      （只 f<=3 或 f%30==0 才打）
 *   [ABOUT] exit reason=%s frames=%d
 */

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何（surface 坐标；内容绝不进入 y<25，也绝不越过 y=260） ----------------
 * 加总自检（行高 22、左边距 14、起点 y = 25 + 8 = 33）：
 *   装饰区        0 .. 24     （合成器画的标题栏）
 *   行 1 标题     33 .. 56    "VimtuOS 64-bit"
 *   行 2 说明     55 .. 78    "纯 x86_64 长模式内核，全手写。"
 *   行 3 版本     77 .. 100   "版本 <version from /proc/version>"
 *   行 4 build    99 .. 122   "build: clang++ -target x86_64-elf"
 *   行 5 引导     121 .. 144  "引导：BIOS 光盘 / U 盘 hybrid / UEFI"
 *   行 6 桌面     143 .. 166  "桌面：已移植应用（…）"
 *   行 7 内存     165 .. 188  "物理内存 <ram> MB"
 *   ＞ 188 之后全是背景（夹取保证不出 400×260）
 */
#define AB_W        400            /* surface 宽 = 窗口宽 */
#define AB_H        260            /* surface 高（含 25 行装饰区） */
#define AB_DECO     25             /* 合成器画标题栏的那 25 行：内容不许画进去 */
#define AB_PAD      14             /* 左边距（与内核 about_draw 的 x = client_x + 14 一致） */
#define AB_LH       22             /* 行高（任务书口径） */
#define AB_TOP      (AB_DECO + 8)  /* 33：第一行 em 框顶端（y=25+8） */

/* ---------------- 缓冲上限（全部静态，运行时不要堆） ---------------- */
#define AB_COV_W     512           /* 覆盖率盒宽上限 = 内核 SC64_TEXT_W_MAX64（同 taskmgr.c） */
#define AB_RAST_H    24            /* 单次光栅化的覆盖率盒高（>= 行高） */
#define AB_IN_MAX    180           /* 单次 UTF-8 字节上限（内核硬上限 191，留余量） */
#define AB_TEXT_MAX  160           /* 一行显示文本的最大字节数 */
#define AB_READ_MAX  512           /* /proc/version 与 meminfo 的单次读缓冲 */
#define AB_VER_MAX   48            /* 版本号 token 的保留字节数 */
#define AB_PERIOD    250ul         /* 1 秒 = 250 PIT tick（kernel PIT 250 Hz） */

/* ---------------- 颜色（0xFFRRGGBB，取值与内核 about_draw 的 rgb(...) 对齐） ---------------- */
#define CO_BG        0xFFF7F8FAu   /* 客户区背景 */
#define CO_TITLE     0xFF003C78u   /* rgb(0, 60, 120)   —— "VimtuOS 64-bit" / 版本行 */
#define CO_TEXT      0xFF282828u   /* rgb(40, 40, 40)   —— 说明行 / 物理内存行 */
#define CO_DIM       0xFF5A5A5Au   /* rgb(90, 90, 90)   —— build / 引导 / 桌面 */

/* ---------------- 状态 ---------------- */
static uint32_t* g_px = 0;
static int g_surf = 0, g_shm = 0, g_seat = 0;

static int g_ram = 0;                          /* meminfo 的 ram=<MiB> */
static int g_frame = 1;                        /* 帧号（每次 commit 一帧） */

/* 静态缓冲（估算：12288 + 512 + 512 + 160 + 48 + 240 + ~64 ≈ 13.8 KiB） */
static unsigned char g_cov[AB_COV_W * AB_RAST_H];
static char g_fbuf[AB_READ_MAX];               /* 读文件用 */
static char g_verline[AB_READ_MAX];            /* /proc/version 的第一行（原样，裁到 '\n'） */
static char g_ver[AB_VER_MAX];                 /* 从 g_verline 取出的版本 token（显示用） */
static char g_text[AB_TEXT_MAX];
static struct v64_text_req g_req;

/* ================= 小工具（运行时只有 4 KiB 堆，全部静态） ================= */
static int ab_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void ab_scpy(char* d, const char* s, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void ab_scat(char* d, const char* s, int cap) {
    int n = ab_slen(d);
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    if (cap > 0) d[n] = 0;
}
static void ab_sdec(char* d, int cap, int v) {
    char t[16]; int k = 0;
    if (v < 0) v = 0;
    if (v == 0) t[k++] = '0';
    while (v > 0) { t[k++] = (char)('0' + (v % 10)); v /= 10; }
    int n = ab_slen(d);
    while (k > 0 && n < cap - 1) d[n++] = t[--k];
    if (cap > 0) d[n] = 0;
}

/* ================= ASCII 解析：只认 "<key>=<十进制>" =================
 * key 必须从 token 边界起步（行首 / 空白）——否则 "total" 会命中 "heap_total"、
 * "ram" 会命中 "ram_top"（后者还带 0x）。值必须是十进制数字。 */
static int ab_is_sep(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

static int ab_kv(const char* buf, int len, const char* key, long* out) {
    const int klen = ab_slen(key);
    if (!buf || !key || klen <= 0 || len <= 0) return 0;
    for (int i = 0; i + klen < len; i++) {
        if (i > 0 && !ab_is_sep(buf[i - 1])) continue;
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

/* ================= 读 /proc 合成文件（open/read/close，只读） ================= */
static int ab_read(const char* path, char* buf, int cap) {
    if (!buf || cap <= 1) return 0;
    buf[0] = 0;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;                       /* 文件不在/没有权限：如实 0 字节 */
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

/* 把一段文本的第一行裁出来（去掉 '\n' / 尾部 '\r'）。返回长度。 */
static int ab_first_line(const char* buf, int n, char* dst, int cap) {
    int k = 0;
    if (!dst || cap <= 0) return 0;
    for (int i = 0; i < n && k < cap - 1 && buf[i] && buf[i] != '\n'; i++) dst[k++] = buf[i];
    while (k > 0 && (dst[k - 1] == '\r' || dst[k - 1] == ' ' || dst[k - 1] == '\t')) k--;
    dst[k] = 0;
    return k;
}

/* 从 "VimtuOS <version> x86_64 ..." 里取第 2 个空白分隔 token（= 版本号）。
 * 取不到就退回整行（宁可长一点，也不许把版本行写成常量）。 */
static void ab_ver_token(const char* line, char* dst, int cap) {
    int i = 0;
    if (!dst || cap <= 0) return;
    dst[0] = 0;
    if (!line || !line[0]) return;
    while (line[i] && !ab_is_sep(line[i])) i++;              /* 跳过第 1 个 token（"VimtuOS"） */
    while (line[i] && ab_is_sep(line[i])) i++;               /* 跳过空白 */
    int k = 0;
    while (line[i] && !ab_is_sep(line[i]) && k < cap - 1) dst[k++] = line[i++];
    dst[k] = 0;
    if (k == 0) ab_scpy(dst, line, cap);                     /* 兜底：整行（仍是真值） */
}

/* ================= 画布基础（全部带边界夹取；绝不进入装饰区） ================= */
static void ab_fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < AB_DECO ? AB_DECO : y;
    int x1 = x + w; if (x1 > AB_W) x1 = AB_W;
    int y1 = y + h; if (y1 > AB_H) y1 = AB_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* r = g_px + (long)yy * AB_W;
        for (int xx = x0; xx < x1; xx++) r[xx] = c;
    }
}

/* ================= 文字：向内核要 8-bit 覆盖率（34 号），自己按 alpha 合成 ================= */
static int ab_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
static int ab_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > AB_IN_MAX) k = AB_IN_MAX;
    if (box > AB_COV_W) box = AB_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = AB_COV_W;
    g_req.out_w = box;
    g_req.out_h = AB_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
static inline uint32_t ab_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int r = (((fg >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    const int g = (((fg >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    const int b = (((fg) & 0xFF) * a + ((dst) & 0xFF) * ia) / 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 在 (x,y) 画一段文字（左上角 = em 框顶端，与内核 font_draw_text 同锚点）。返回总宽。 */
static int ab_text(int x, int y, const char* s, uint32_t color, int maxw) {
    if (!s || y < AB_DECO) return 0;            /* 装饰区归合成器：绝不画进 y<25 */
    if (x < 0) x = 0;
    if (maxw > AB_W - x) maxw = AB_W - x;
    const int n = ab_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < AB_IN_MAX) {
            const int st = ab_u8_step(s, off + k);
            if (k + st > AB_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = ab_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < AB_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < AB_DECO || dy >= AB_H) continue;
            const unsigned char* rw = g_cov + ry * AB_COV_W;
            uint32_t* dr = g_px + (long)dy * AB_W;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= AB_W) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = ab_blend(dr[dx], color, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}

/* ================= 整帧（静态页：只画缓存下来的数据） ================= */
static void ab_draw(void) {
    ab_fill(0, AB_DECO, AB_W, AB_H - AB_DECO, CO_BG);
    const int maxw = AB_W - 2 * AB_PAD;
    int y = AB_TOP;

    (void)ab_text(AB_PAD, y, "VimtuOS 64-bit", CO_TITLE, maxw);  y += AB_LH;
    (void)ab_text(AB_PAD, y, "纯 x86_64 长模式内核，全手写。", CO_TEXT, maxw); y += AB_LH;

    /* 版本行：<version> 来自 /proc/version（读出来的真值，绝不写死） */
    g_text[0] = 0;
    ab_scat(g_text, "版本 ", AB_TEXT_MAX);
    ab_scat(g_text, g_ver, AB_TEXT_MAX);
    (void)ab_text(AB_PAD, y, g_text, CO_TITLE, maxw); y += AB_LH;

    (void)ab_text(AB_PAD, y, "build: clang++ -target x86_64-elf", CO_DIM, maxw); y += AB_LH;
    (void)ab_text(AB_PAD, y, "引导：BIOS 光盘 / U 盘 hybrid / UEFI", CO_DIM, maxw); y += AB_LH;
    (void)ab_text(AB_PAD, y, "桌面：已移植应用（计算器/扫雷/记事本/任务管理器/监视器/关于）",
                  CO_DIM, maxw); y += AB_LH;

    /* 物理内存 <ram> MB：来自 /proc/vimtu/meminfo 的 ram=<MiB> */
    g_text[0] = 0;
    ab_scat(g_text, "物理内存 ", AB_TEXT_MAX);
    ab_sdec(g_text, AB_TEXT_MAX, g_ram);
    ab_scat(g_text, " MB", AB_TEXT_MAX);
    (void)ab_text(AB_PAD, y, g_text, CO_TEXT, maxw);
}

static int ab_submit(int f) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, AB_W, AB_H);
    const int rc = wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    if (f <= 3 || (f % 30) == 0) printf("[ABOUT] frame f=%d rc=%d\n", f, rc);
    return rc;
}

/* ================= 启动时各读一次（静态页，不需要每秒刷新） ================= */
static void ab_load(void) {
    long v = 0;
    int bytes = 0;

    /* ---- 1) /proc/version：一行 "VimtuOS <version> x86_64 (...)" ---- */
    bytes = ab_read("/proc/version", g_fbuf, AB_READ_MAX);
    printf("[ABOUT] src name=version bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    g_verline[0] = 0;
    if (bytes > 0) (void)ab_first_line(g_fbuf, bytes, g_verline, AB_READ_MAX);
    printf("[ABOUT] verline text=%s\n", g_verline);
    ab_ver_token(g_verline, g_ver, AB_VER_MAX);

    /* ---- 2) /proc/vimtu/meminfo：首行 pages ... ram_top=0x.. ram=<MiB> ---- */
    g_ram = 0;
    bytes = ab_read("/proc/vimtu/meminfo", g_fbuf, AB_READ_MAX);
    printf("[ABOUT] src name=vimtu/meminfo bytes=%d ok=%d\n", bytes, bytes > 0 ? 1 : 0);
    if (bytes > 0 && ab_kv(g_fbuf, bytes, "ram", &v)) g_ram = (int)v;
    printf("[ABOUT] ram mb=%d\n", g_ram);
}

int main(void) {
    printf("[ABOUT] ver=1 pid=%d w=%d h=%d\n", getpid(), AB_W, AB_H);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(AB_W, AB_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(AB_W * AB_H * 4));
    printf("[ABOUT] seat=%d surf=%d shm=%d bytes=%d\n", g_seat, g_surf, g_shm, AB_W * AB_H * 4);
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) { printf("[ABOUT] FAILED seat/surface/shm\n"); return 1; }

    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(AB_W * AB_H * 4), &va) != 0 || !va) {
        printf("[ABOUT] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "关于 VimtuOS");
    (void)wl_surface_set_app(g_surf, "about");
    printf("[ABOUT] map va=0x%x w=%d h=%d\n", (unsigned)(unsigned long)va, AB_W, AB_H);

    /* 先读后画（不画空窗口）：一次读两份合成文件 -> 绘制 -> 提交 */
    ab_load();
    ab_draw();
    (void)ab_submit(g_frame);
    g_frame++;
    unsigned long next = vimtu64_ticks() + AB_PERIOD;

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) {
            printf("[ABOUT] dispatch rc=%d\n", n);
            break;
        }
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ CLOSE 是**控制类事件**——按 kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，
               控制类事件的 se.surf **恒为 0**（只有 x/y 是几何量：CLOSE = 窗口位置、
               RESIZE = 新宽高），内核把窗口从屏上摘掉之后才把 type=7 投给拥有者。
               所以这里**不能**再要求 `e->surf == g_surf`：旧写法实测后果是——点关闭
               按钮窗口消失了，但 `[ABOUT] exit` 一行都没有、进程永远留在 dispatch
               循环里（窗口与进程双泄漏）。一条 type=7 的语义就是「你的窗口被关了」。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[ABOUT] exit reason=close frames=%d\n", g_frame - 1);
                return 0;
            }
            /* 静态页：点击不做任何事（内核版 about 窗口也没有交互控件） */
        }
        /* 1 秒（250 tick）重提交同一帧：静态内容，**不重读** /proc */
        const unsigned long now = vimtu64_ticks();
        if ((long)(now - next) >= 0) {
            next = now + AB_PERIOD;
            ab_draw();
            (void)ab_submit(g_frame);
            g_frame++;
        }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[ABOUT] exit reason=loop frames=%d\n", g_frame - 1);
    return 0;
}
