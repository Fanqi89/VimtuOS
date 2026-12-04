/* st_img.c - ★ v0.14.1：应用商店的**真图标**链路（解码 + 缓存 + 解析/回退，方案 §A1/A4/A5）
 *
 * 这个文件做三件事，只做这三件：
 *   ① 把 vendored stb_image 编进商店（**唯一**编译它的 TU）：实现体在
 *      `user/lib/stb_image_impl64.c`（与 /bin/viewer 同一个真源），这里用 `-D` 把上限
 *      压到商店口径：arena 512 KiB / 单文件 1 MiB / 像素 256×256；
 *   ② 解析索引记录里的 `icon`（卷内绝对路径）并解码，所有失败分支**如实回退**；
 *   ③ 按**路径字符串**缓存"已经缩成 40×40 RGBA 的像素"：一页 24 张图标只解一次，
 *      之后每帧只 blit（零缩放、零解码）。
 *
 * ★★ v0.14.1 修（测试实测的真缺陷，务必别再退回去）：缓存里**不能**存 `stbi64_pixels()`
 *   返回的指针。arena 是 bump 分配器（没有 free），第 2/3 次解码就会把前一张的像素覆盖掉：
 *   实测 ≤3 次解码时"图标区像素覆盖 0.922"，16 次之后全部退成色块 —— 而 `icon decode ok`
 *   与 `cache hit` **照打**（假绿）。现在的做法：
 *     解码成功 -> `st_scale_nn_rgba()` 立刻缩成 40×40 RGBA 写进**该缓存槽自己的固定缓冲**
 *     （`struct StIcon.px`，与 arena 无关）-> `stbi64_arena_reset()` 把 arena 整片回收。
 *   `stbi64_arena_reset()` 在**每一条**路径上都调（info 失败 / too-big / 解码失败 / 成功），
 *   所以 arena 永远不会被吃光（不再有 `evict=all reason=arena` 这种掩盖症状的兜底）。
 *
 * 为什么 arena 仍是 512 KiB（而不是更小）：它现在**只服务一次解码**（解完即 reset），
 *   单张 ≤256×256 的峰值（256 KiB 输出 + JPEG 分量面）仍在 512 KiB 内；打点 `bytes=524288`
 *   是验收脚本对账用的固定值（tests/appstore_icon_test.py a1）。
 *
 * 打点（验收按这些行 grep，格式勿改）：
 *   [STORE] img arena bytes=<n> ok=<0|1>
 *   [STORE] icon pool bytes=307200 ok=<0|1> slots=48       （★ v0.14.2：图标缓存池在 mmap 里，不进 ELF）
 *   [STORE] iconpack open path=/etc/iconpack.bin bytes=<n> entries=<n> ok=1
 *   [STORE] iconpack absent reason=<no-buf|open|header|magic|version|entries|size|table> path=…
 *   [STORE] icon decode ok name=<pkg> path=<path> w=<w> h=<h> bytes=<n> sha256=<16hex> kind=<file|sysname>
 *                                  （★ kind=file = 卷内 PNG；kind=sysname = 内置图标包里的**同名同源**图标，
 *                                     path 形如 pack:apps/terminal@48.png）
 *   [STORE] icon decode count=<n> frame=<f>          （每次真解码后一行）
 *   [STORE] icon fallback name=<pkg> icon=<原文> reason=<no-path|old-index|sysname|dotdot|url|too-long|ext|open|too-big|decode|no-pool>
 *                                  （★ v0.14.2：系统图标名的回退原因细分 reason=<name-missing|bad-entry>+why=；
 *                                     `sysname` 这一条**只在旧库里出现过**，现在名字形态会真的解码）
 *                                  （★ **同一 icon 原文只打一行**：卡片每帧重画，逐帧打会把串口刷爆，
 *                                     也会放大成"每帧一次失败的 open"。安装/卸载清该包缓存后会重新打一次）
 *   [STORE] icon cache hit name=<pkg> path=<path>     （**每帧第一次**命中才打，避免刷屏）
 *   [STORE] icon blit name=<pkg> px=40x40 src=<sw>x<sh>（**每帧第一次**画真图时打，证明走的是缓存槽）
 *   [STORE] icon clear scope=<pkg|all> n=<n> [evict=none]（安装/卸载/update 之后的作用域与条数）
 *
 * 编译口径：本 TU 按 `-w` 编（里面是上游 stb 代码，风格告警不属于本仓库）；
 *   SSE 开关的**实测结论**写在 user/store/build_store.sh 的编译行注释里。
 */
#include "st.h"
#include <string.h>

/* 内置图标包（名字表 + 包格式）：与内核 kernel/icons64.cpp 的表逐条对拍，见头文件注释 */
#include "../lib/iconpack64.h"

#ifndef STBI64_ARENA_BYTES
#define STBI64_ARENA_BYTES (512u * 1024u)
#endif
#ifndef STBI64_MAX_FILE
#define STBI64_MAX_FILE    (1u * 1024u * 1024u)
#endif
#ifndef STBI64_MAX_PIXELS
#define STBI64_MAX_PIXELS  ((unsigned)(ST_ICON_MAX_PX) * (unsigned)(ST_ICON_MAX_PX))
#endif

/* 共享实现体（arena + stb_image 配置 + stbi64_decode）—— 与 viewer 是**同一份代码** */
#include "../lib/stb_image_impl64.c"

/* 图标路径长度上限（字符）：>120 直接回退（记录上限 127 B，留出余量给日志/拼接） */
#define STI_ICON_PATH_MAX 120

/* ==================== 缓存（★ v0.14.2：像素在 mmap 池里，不进 ELF）==================== */
static struct StIcon g_icon[ST_ICON_CACHE];
static uint8_t* g_pool;           /* 48 × 6400 B = 307,200 B mmap 池（分配失败则图标全回退） */
static int    g_frame;            /* 当前帧号（st_img_frame 写） */
static int    g_hit_logged;       /* 本帧是否已经打过 cache hit / blit（每帧各只打一行） */
static int    g_decodes;          /* 累计真解码次数（decode count 的分子） */

/* "当前这张"（st_img_icon 成功后由 st_img_size/pixels/comp 读）—— 指向缓存槽里的 40×40 */
static const uint8_t* g_cur_px;
static int            g_cur_w, g_cur_h, g_cur_comp;

/* 读文件用的缓冲：mmap 1 MiB（不占栈、不进 ELF；单次 read 上限 4096，所以要循环） */
static unsigned char* g_fbuf;
static unsigned long   g_fbuf_cap;

/* ★ 回退的"负缓存"：`[STORE] icon fallback …` 与"每帧都去 open() 一个不存在的文件"
 *   都必须**只发生一次**。为什么这是硬要求：卡片每帧都重画，没有这张表的话
 *   一屏 9 张没有图标的卡片 = 60 帧/秒 × 9 行日志 + 9 次失败的 open 系统调用（内核还会给
 *   每次 open 打一行串口日志）—— 串口立刻被打爆，验收 grep 也会被淹。
 *   key = icon 原文（空串单独一档），清空时机与图标缓存一致（安装/卸载之后按包清）。
 *   ★ 这是**如实**的取舍：失败原因一旦确定就不会自己变（除非文件被装/卸），
 *     所以只在"第一次遇到"打一行，并在清缓存后重来一次。 */
#define STI_MISS_MAX 64
static struct { char key[VPIDX_ICON]; uint8_t kind; uint8_t used; } g_miss[STI_MISS_MAX];

static void sti_log_fflush(void) { (void)fflush(0); }

int st_img_init(void) {
    (void)stbi64_arena_init();
    if (!g_fbuf) {
        const long rc = (long)__v64_syscall(9, 0, (long)STBI64_MAX_FILE, 3, 0x22, -1);
        if (rc > 0) {
            g_fbuf = (unsigned char*)(unsigned long)rc;
            g_fbuf_cap = (unsigned long)STBI64_MAX_FILE;
        }
    }
    /* ★ v0.14.2：图标缓存池（48 槽 × 40×40 RGBA）。以前是 307 KB 静态数组，因为本目录用
     *   `-fno-zero-initialized-in-bss` 会**真的写进 store.elf 的 .data**（实测 128 KB -> 518 KB）；
     *   改成 mmap 之后 ELF 里只多一条分配调用。分配失败不致命：px=0 时图标走 no-pool 回退。 */
    if (!g_pool) {
        const long rc = (long)__v64_syscall(9, 0, (long)ST_ICON_POOL_BYTES, 3, 0x22, -1);
        if (rc > 0) g_pool = (uint8_t*)(unsigned long)rc;
    }
    for (int i = 0; i < ST_ICON_CACHE; i++)
        g_icon[i].px = g_pool ? (g_pool + (unsigned long)i * (unsigned long)(ST_CARD_ICON * ST_CARD_ICON * 4)) : 0;
    /* 打点一次：arena 是 mmap 的（不进 ELF），把字节数摊在串口上以便验收对账 */
    printf("[STORE] img arena bytes=%u ok=%d\n",
           (unsigned)stbi64_arena_bytes(), g_fbuf ? 1 : 0);
    printf("[STORE] icon pool bytes=%u ok=%d slots=%d\n",
           (unsigned)ST_ICON_POOL_BYTES, g_pool ? 1 : 0, ST_ICON_CACHE);
    sti_log_fflush();
    return (g_fbuf && stbi64_arena_bytes() && g_pool) ? 1 : 0;
}

void st_img_frame(int frame) {
    g_frame = frame;
    g_hit_logged = 0;
}

int st_img_size(int* w, int* h) {
    if (w) *w = g_cur_w;
    if (h) *h = g_cur_h;
    return g_cur_h > 0;
}

int st_img_comp(void) { return g_cur_comp; }
const uint8_t* st_img_pixels(void) { return g_cur_px; }

/* ==================== 小工具 ==================== */
static int sti_streq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static int sti_strlen(const char* s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static int sti_has(const char* s, const char* sub) {
    const int n = sti_strlen(sub);
    if (n <= 0) return 0;
    for (int i = 0; s[i]; i++) {
        int k = 0;
        while (k < n && s[i + k] == sub[k]) k++;
        if (k == n) return 1;
    }
    return 0;
}

/* ==================== 缓存作用域清理（★ 按包精确清，不再整片清）====================
 * pkg 为空 -> 整片清（update 把索引整份重建时才需要）；否则只丢掉 path 里含 "/<pkg>/" 的槽
 * 与同包的负缓存条目（icon 约定 = /usr/share/<pkg>/icon.png）。
 * 为什么像素不需要跟着 arena 一起作废：像素在**槽自己的缓冲**里，与 arena 无关。 */
int st_img_cache_clear(const char* pkg) {
    int n = 0;
    const int all = (!pkg || !pkg[0]);
    char needle[ST_NAME_MAX + 4];
    int nl = 0;
    if (!all) {
        needle[nl++] = '/';
        for (int i = 0; pkg[i] && nl < (int)sizeof needle - 3; i++) needle[nl++] = pkg[i];
        needle[nl++] = '/';
        needle[nl] = 0;
    }
    for (int i = 0; i < ST_ICON_CACHE; i++) {
        if (!g_icon[i].used) continue;
        if (!all && !sti_has(g_icon[i].path, needle)) continue;
        g_icon[i].used = 0;
        g_icon[i].w = g_icon[i].h = 0;
        g_icon[i].path[0] = 0;
        n++;
    }
    /* 负缓存：默认全清（它只是"打点闸门"，清多了最多多打一行，清少了会掩盖新结论）；
     * 但保持与像素缓存**同一作用域**更可解释：按包清时只丢同包的。 */
    for (int i = 0; i < STI_MISS_MAX; i++) {
        if (!g_miss[i].used) continue;
        if (!all && !sti_has(g_miss[i].key, needle)) continue;
        g_miss[i].used = 0;
    }
    if (all) {
        g_cur_px = 0;
        g_cur_w = g_cur_h = g_cur_comp = 0;
    }
    printf("[STORE] icon clear scope=%s n=%d%s\n",
           all ? "all" : pkg, n, (n == 0) ? " evict=none" : "");
    sti_log_fflush();
    return n;
}

/* 找一个空槽（满 48 条就按 LRU 挪掉一格；槽里的像素是**自己**的，挪掉即回收） */
static int sti_slot(void) {
    for (int i = 0; i < ST_ICON_CACHE; i++) if (!g_icon[i].used) return i;
    int victim = 0;
    for (int i = 1; i < ST_ICON_CACHE; i++)
        if (g_icon[i].last < g_icon[victim].last) victim = i;
    printf("[STORE] icon cache evict=cnt reason=full victim=%s\n", g_icon[victim].path);
    sti_log_fflush();
    g_icon[victim].used = 0;
    return victim;
}

/* ==================== sha256（本 TU 自带，只用前 16 位 hex 做打点）====================
 * 为什么不复用 user/store/vs_io.c 的 vs_sha256_*：**store.elf 根本不链 vs_io.c**
 *   （build_store.sh 的 store 链接行只有 st_*.c + wl + font64 + libc；vs_* 只进 /bin/vpkg
 *    与 vpm runner 那个子进程）。为了日志里的 16 个十六进制字符把整个 vs_io 拖进 GUI 二进制，
 *   比这 60 行更糟。这里只做 sha256（FIPS 180-4），不写任何 IO。 */
static uint32_t sti_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sti_sha_block(uint32_t h[8], const unsigned char* p) {
    static const uint32_t K[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = sti_ror(w[i - 15], 7) ^ sti_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = sti_ror(w[i - 2], 17) ^ sti_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t S1 = sti_ror(e, 6) ^ sti_ror(e, 11) ^ sti_ror(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
        const uint32_t S0 = sti_ror(a, 2) ^ sti_ror(a, 13) ^ sti_ror(a, 22);
        const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

/* 前 16 位十六进制（+ NUL），与 vpm 的 `sha=<16hex>` 同一个口径 */
static void sti_sha16(const unsigned char* p, int n, char out[17]) {
    uint32_t h[8] = { 0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                      0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u };
    int i = 0;
    while (n - i >= 64) { sti_sha_block(h, p + i); i += 64; }
    unsigned char tail[128];
    const int rem = n - i;
    for (int k = 0; k < rem; k++) tail[k] = p[i + k];
    tail[rem] = 0x80;
    const int tot = (rem + 1 <= 56) ? 64 : 128;
    for (int k = rem + 1; k < tot - 8; k++) tail[k] = 0;
    {
        const uint64_t bits = (uint64_t)n * 8ull;
        for (int k = 0; k < 8; k++)
            tail[tot - 8 + k] = (unsigned char)((bits >> (56 - k * 8)) & 0xFFu);
    }
    sti_sha_block(h, tail);
    if (tot == 128) sti_sha_block(h, tail + 64);
    static const char* hexd = "0123456789abcdef";
    int o = 0;
    for (int k = 0; k < 8 && o < 16; k++) {
        const uint32_t b = h[k];
        for (int s = 28; s >= 0 && o < 16; s -= 4) out[o++] = hexd[(b >> s) & 0xFu];
    }
    out[o] = 0;
}

/* ==================== 路径形状判定（方案 §A4 的逐条分支）==================== */
/* 扩展名是不是 stb 支持的三种（png/bmp/jpg/jpeg，大小写不敏感）。 */
static int sti_ext_ok(const char* path) {
    int n = sti_strlen(path);
    int dot = -1;
    for (int i = n - 1; i >= 0 && i >= n - 8; i--) {
        if (path[i] == '.') { dot = i; break; }
        if (path[i] == '/') break;
    }
    if (dot < 0 || dot + 1 >= n) return 0;
    const char* e = path + dot + 1;
    char lo[ST_ICON_EXT_MAX + 1];
    int k = 0;
    for (; e[k] && k < ST_ICON_EXT_MAX; k++) {
        char c = e[k];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        lo[k] = c;
    }
    lo[k] = 0;
    if (k != sti_strlen(e)) return 0;                 /* 扩展名太长：不懂 */
    return sti_streq(lo, "png") || sti_streq(lo, "bmp") ||
           sti_streq(lo, "jpg") || sti_streq(lo, "jpeg");
}

/* 读整个文件到 g_fbuf（单次 read 上限 4096，循环）。返回字节数；<0 = 失败。 */
static int sti_read_file(const char* path) {
    if (!g_fbuf) return -1;
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int total = 0;
    for (;;) {
        if ((unsigned long)total >= g_fbuf_cap) { (void)close(fd); return -1; }  /* 超上限 */
        int chunk = (int)(g_fbuf_cap - (unsigned long)total);
        if (chunk > 4096) chunk = 4096;
        const ssize_t r = read(fd, g_fbuf + total, (size_t)chunk);
        if (r < 0) { (void)close(fd); return -1; }
        if (r == 0) break;
        total += (int)r;
    }
    (void)close(fd);
    return total;
}

/* 负缓存登记：返回 1 = 第一次见到（**该打点**），0 = 已经打过（静默回退）。 */
static int sti_miss_add(const char* key, int kind) {
    for (int i = 0; i < STI_MISS_MAX; i++) {
        if (!g_miss[i].used) continue;
        if (g_miss[i].kind != (uint8_t)kind) continue;
        if (!sti_streq(g_miss[i].key, key)) continue;
        return 0;                                   /* 已经打过了 */
    }
    int slot = -1;
    for (int i = 0; i < STI_MISS_MAX; i++) if (!g_miss[i].used) { slot = i; break; }
    if (slot < 0) slot = 0;                          /* 环形覆盖 */
    int k = 0;
    for (; key[k] && k < (int)sizeof(g_miss[slot].key) - 1; k++) g_miss[slot].key[k] = key[k];
    g_miss[slot].key[k] = 0;
    g_miss[slot].kind = (uint8_t)kind;
    g_miss[slot].used = 1;
    return 1;
}

/* 统一回退打点（**同一行格式**，reason 是 §A4 表里的那一个）：
 *   [STORE] icon fallback name=<pkg> icon=<原文> reason=<…>[ 额外字段] */
static int sti_fallback(const char* pkg, const char* icon, const char* reason, const char* extra) {
    const char* ic = icon ? icon : "";
    if (sti_miss_add(ic, (icon && icon[0]) ? 1 : 0)) {
        printf("[STORE] icon fallback name=%s icon=%s reason=%s%s\n",
               pkg, ic, reason, extra ? extra : "");
        sti_log_fflush();
    }
    return 0;
}

/* ==================== 缓存命中 / 落缓存（两条来源共用）====================
 * ★ key 是**缓存 key**（路径形态 = 卷内绝对路径；系统图标名形态 = "pack:<sub>/<name>@<size>.png"），
 *   logpath 只是打点里 path= 的显示值。两条来源走**同一段**落缓存代码，
 *   所以"解码后立刻缩进槽自有缓冲 + 立刻 reset arena"这条假绿防线只有一处实现（见文件头 ★★）。 */
static int sti_cache_take(const char* pkg, const char* key) {
    for (int i = 0; i < ST_ICON_CACHE; i++) {
        if (!g_icon[i].used || !sti_streq(g_icon[i].path, key)) continue;
        struct StIcon* e = &g_icon[i];
        if (!e->px) continue;                       /* 池没分到：当作没命中，让调用方走回退 */
        e->last = (uint32_t)g_frame;
        g_cur_px = e->px;
        g_cur_w = ST_CARD_ICON;
        g_cur_h = ST_CARD_ICON;
        g_cur_comp = 4;
        if (!g_hit_logged) {
            g_hit_logged = 1;
            printf("[STORE] icon cache hit name=%s path=%s\n", pkg, e->path);
            printf("[STORE] icon blit name=%s px=%dx%d src=%dx%d\n",
                   pkg, ST_CARD_ICON, ST_CARD_ICON, e->w, e->h);
            sti_log_fflush();
        }
        return 1;
    }
    return 0;
}

/* 把 n 字节图像（在 g_fbuf 里）缩成 40×40 落进缓存槽。
 *   tint_kind != 0 -> 这是**包里的掩膜图标**（白形 + alpha），按 kind 上色后再缩放；
 *   tint_kind == 0 -> 原色（应用自带的彩色 PNG）。
 * 返回 1 = 成功（并已打 decode ok）；0 = 失败（已打 fallback）。 */
static int sti_store_image(const char* pkg, const char* key, const char* logpath, int n, int tint_kind) {
    int w = 0, h = 0, c = 0;
    if (!stbi_info_from_memory(g_fbuf, n, &w, &h, &c))
        return sti_fallback(pkg, logpath, "decode", 0);
    if (w <= 0 || h <= 0 || w > ST_ICON_MAX_PX || h > ST_ICON_MAX_PX) {
        char ex[32];
        (void)st_fmt(ex, (int)sizeof ex, " w=%d h=%d", w, h);
        return sti_fallback(pkg, logpath, "too-big", ex);
    }
    int dw = 0, dh = 0, dc = 0;
    const int want = (c >= 4) ? 4 : 3;
    stbi64_arena_reset();
    if (!stbi64_decode(g_fbuf, n, want, &dw, &dh, &dc)) {
        char ex[64];
        (void)st_fmt(ex, (int)sizeof ex, " why=%s", stbi64_err());
        stbi64_arena_reset();                       /* 失败也回收：下一次解码从干净状态开始 */
        return sti_fallback(pkg, logpath, "decode", ex);
    }
    const uint8_t* src = stbi64_pixels();
    if (!src || dw <= 0 || dh <= 0) {
        stbi64_arena_reset();
        return sti_fallback(pkg, logpath, "decode", 0);
    }
    /* ★ 掩膜上色：包里的图标是"白色形状 + alpha 覆盖率"，RGB 换成 palette 才与开始菜单同色。
     *   只对 4 通道（有 alpha）做，且必须在**缩放之前**做。 */
    if (tint_kind > 0 && dc >= 4) {
        const uint32_t rgb = (tint_kind >= 64) ? iconpk_app_color64(tint_kind) : ICONPK_SYS_FG64;
        uint8_t* m = (uint8_t*)(unsigned long)(const unsigned long)src;
        const uint8_t r = (uint8_t)((rgb >> 16) & 0xFFu);
        const uint8_t g = (uint8_t)((rgb >> 8) & 0xFFu);
        const uint8_t b = (uint8_t)(rgb & 0xFFu);
        for (int i = 0, np = dw * dh; i < np; i++) { m[i * 4] = r; m[i * 4 + 1] = g; m[i * 4 + 2] = b; }
    }
    const int slot = sti_slot();
    struct StIcon* e = &g_icon[slot];
    if (!e->px) {                                   /* 池没分到：绝不往空指针写 */
        stbi64_arena_reset();
        return sti_fallback(pkg, logpath, "no-pool", 0);
    }
    int k = 0;
    for (; key[k] && k < (int)sizeof(e->path) - 1; k++) e->path[k] = key[k];
    e->path[k] = 0;
    e->w = dw;
    e->h = dh;
    st_scale_nn_rgba(e->px, ST_CARD_ICON, ST_CARD_ICON, src, dw, dh, dc);
    e->last = (uint32_t)g_frame;
    e->used = 1;
    char sha16[17];
    sti_sha16(g_fbuf, n, sha16);
    {   /* sha1 字段 = sha256 前 8 个十六进制字符数值化（诊断用身份，不是独立哈希） */
        uint32_t id = 0;
        for (int i = 0; i < 8; i++) {
            const char ch = sha16[i];
            const uint32_t nib = (ch >= 'a') ? (uint32_t)(ch - 'a' + 10)
                                            : (uint32_t)(ch - '0');
            id = (id << 4) | nib;
        }
        e->sha1 = id;
    }
    stbi64_arena_reset();                           /* 像素已拷进槽：整片 arena 立刻回收 */
    g_decodes++;
    g_cur_px = e->px;
    g_cur_w = ST_CARD_ICON;
    g_cur_h = ST_CARD_ICON;
    g_cur_comp = 4;
    printf("[STORE] icon decode ok name=%s path=%s w=%d h=%d bytes=%d sha256=%s kind=%s\n",
           pkg, logpath, dw, dh, n, sha16, (tint_kind > 0) ? "sysname" : "file");
    printf("[STORE] icon decode count=%d frame=%d\n", g_decodes, g_frame);
    sti_log_fflush();
    return 1;
}
/* ==================== ★ v0.14.2：系统图标名 -> 内置图标包 ====================
 * 现场：`Manifest-Icon: terminal` 这类**不以 '/' 开头**的图标名，以前只打 reason=sysname 就回退。
 * 现在按"名字 -> kind -> 包内 (kind,size) 条目 -> PNG 字节 -> stb 解码 -> 着色 -> 40×40"解析。
 *
 * 为什么直接读 `/etc/iconpack.bin` 而不是 /icons/<sub>/<name>@<size>.png：
 *   · 包是**每个卷都一定有的单个文件**（38,401 B，tools/demo_pack_win.py 无条件装卷），
 *     而逐文件 PNG 依赖 build/icons 的收集结果（还混着历史 @48 残留）；
 *   · 包里的字节与内核 icons64 解码的是**同一段 blob**，sha256 能逐字对上 —— 这就是"同源"的硬证据；
 *   · 不需要动内核 ABI（ring3 自己解析 24 B 头 + 32 B 条目，格式见 user/lib/iconpack64.h）。
 * 回退仍然存在且可触发：包缺失/坏包 -> reason=name-missing why=no-pack；
 *   名字不在表里 -> reason=name-missing why=not-in-table；条目非法 -> reason=bad-entry。绝不假装有图标。 */
struct StiPackEnt { uint32_t kind, size, off, len, crc, flags, w, h; };
static struct {
    int       state;        /* 0=还没试过 1=可用 2=不可用 */
    int       fd;
    int       entries;
    uint32_t  bytes;
    struct StiPackEnt e[ICONPK_MAX_ENTRIES];
} g_pack;

static uint32_t sti_rd32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* pread 补齐（内核单次 pread 上限 4096，见 kernel/syscall64.cpp 的 LX64_READ_MAX）。
 * 返回实际读到的字节数（< len 表示文件短了/出错）。 */
static int sti_pread_all(int fd, void* buf, int len, long off) {
    int got = 0;
    while (got < len) {
        int chunk = len - got;
        if (chunk > 4096) chunk = 4096;
        const ssize_t r = pread(fd, (unsigned char*)buf + got, (size_t)chunk, (off_t)(off + got));
        if (r < 0) return -1;
        if (r == 0) break;
        got += (int)r;
    }
    return got;
}

/* 惰性打开 + 解析包头/条目表（整个进程只做一次）。返回 1 = 可用。 */
static int sti_pack_ensure(void) {
    if (g_pack.state) return g_pack.state == 1;
    g_pack.state = 2;
    if (!g_fbuf) {
        printf("[STORE] iconpack absent reason=no-buf\n");
        sti_log_fflush();
        return 0;
    }
    g_pack.fd = open(ICONPK_VFS_PATH, O_RDONLY);
    if (g_pack.fd < 0) {
        printf("[STORE] iconpack absent reason=open path=%s\n", ICONPK_VFS_PATH);
        sti_log_fflush();
        return 0;
    }
    const char* why = 0;
    if (sti_pread_all(g_pack.fd, g_fbuf, (int)ICONPK_HDR_BYTES, 0) != (int)ICONPK_HDR_BYTES) why = "header";
    else {
        static const char MAG[ICONPK_MAGIC_LEN + 1] = "VIMTUI01";
        for (unsigned i = 0; i < ICONPK_MAGIC_LEN && !why; i++)
            if (g_fbuf[i] != (unsigned char)MAG[i]) why = "magic";
        if (!why && sti_rd32(g_fbuf + 8) != 1u) why = "version";
        const uint32_t ents = why ? 0u : sti_rd32(g_fbuf + 12);
        const uint32_t tot  = why ? 0u : sti_rd32(g_fbuf + 16);
        if (!why && (ents == 0u || ents > ICONPK_MAX_ENTRIES)) why = "entries";
        if (!why && (tot < ICONPK_HDR_BYTES + ICONPK_REC_BYTES * ents || tot > ICONPK_MAX_BYTES)) why = "size";
        if (!why) {
            const int tab = (int)(ICONPK_REC_BYTES * ents);
            if (sti_pread_all(g_pack.fd, g_fbuf, tab, (long)ICONPK_HDR_BYTES) != tab) why = "table";
        }
        if (!why) {
            g_pack.entries = (int)ents;
            g_pack.bytes = tot;
            for (int i = 0; i < g_pack.entries; i++) {
                const unsigned char* p = g_fbuf + (unsigned)(i * (int)ICONPK_REC_BYTES);
                struct StiPackEnt* t = &g_pack.e[i];
                t->kind  = sti_rd32(p + 0);  t->size  = sti_rd32(p + 4);
                t->off   = sti_rd32(p + 8);  t->len   = sti_rd32(p + 12);
                t->crc   = sti_rd32(p + 16); t->flags = sti_rd32(p + 20);
                t->w     = sti_rd32(p + 24); t->h     = sti_rd32(p + 28);
            }
        }
    }
    if (why) {
        printf("[STORE] iconpack absent reason=%s path=%s\n", why, ICONPK_VFS_PATH);
        sti_log_fflush();
        return 0;
    }
    g_pack.state = 1;
    printf("[STORE] iconpack open path=%s bytes=%u entries=%d ok=1\n",
           ICONPK_VFS_PATH, (unsigned)g_pack.bytes, g_pack.entries);
    sti_log_fflush();
    return 1;
}

/* 同一个 kind 选档：优先"不小于需求的最小档"，没有更大的就取最大档（与内核 ic_pick 同语义）。 */
static const struct StiPackEnt* sti_pack_pick(int kind, int want) {
    const struct StiPackEnt* best = 0;
    for (int i = 0; i < g_pack.entries; i++) {
        const struct StiPackEnt* e = &g_pack.e[i];
        if ((int)e->kind != kind || (int)e->size < want) continue;
        if (!best || e->size < best->size) best = e;
    }
    if (best) return best;
    for (int i = 0; i < g_pack.entries; i++) {
        const struct StiPackEnt* e = &g_pack.e[i];
        if ((int)e->kind != kind) continue;
        if (!best || e->size > best->size) best = e;
    }
    return best;
}

/* 名字形态入口：返回 1 = 有真图；0 = 回退（已打点）。 */
static int sti_sysname(const char* pkg, const char* icon) {
    const int kind = iconpk_kind_by_name64(icon);
    if (kind < 0)
        return sti_fallback(pkg, icon, "name-missing", " why=not-in-table");
    if (!sti_pack_ensure())
        return sti_fallback(pkg, icon, "name-missing", " why=no-pack");
    const struct StiPackEnt* pe = sti_pack_pick(kind, ST_CARD_ICON);
    if (!pe)
        return sti_fallback(pkg, icon, "name-missing", " why=no-entry");
    if (pe->len == 0u || pe->len > ICONPK_BLOB_MAX || pe->off < ICONPK_HDR_BYTES ||
        pe->off >= g_pack.bytes || (unsigned long)pe->off + pe->len > (unsigned long)g_pack.bytes) {
        char ex[48];
        (void)st_fmt(ex, (int)sizeof ex, " off=%u len=%u", (unsigned)pe->off, (unsigned)pe->len);
        return sti_fallback(pkg, icon, "bad-entry", ex);
    }
    const struct IconpkName64* nm = iconpk_by_kind64(kind);
    /* 缓存 key 用伪路径（打点也用它）：一眼能看出"这是包里的、第几档" */
    char key[VPIDX_ICON];
    {
        int k = 0;
        const char* pre = "pack:";
        for (int i = 0; pre[i] && k < (int)sizeof key - 1; i++) key[k++] = pre[i];
        if (nm) {
            for (int i = 0; nm->sub[i] && k < (int)sizeof key - 1; i++) key[k++] = nm->sub[i];
            if (k < (int)sizeof key - 1) key[k++] = '/';
            for (int i = 0; nm->name[i] && k < (int)sizeof key - 1; i++) key[k++] = nm->name[i];
        } else {
            for (int i = 0; icon[i] && k < (int)sizeof key - 1; i++) key[k++] = icon[i];
        }
        if (k < (int)sizeof key - 1) key[k++] = '@';
        {   /* size 的十进制 */
            char rev[12];
            int rn = 0;
            uint32_t v = pe->size;
            if (!v) rev[rn++] = '0';
            while (v && rn < (int)sizeof rev) { rev[rn++] = (char)('0' + (int)(v % 10u)); v /= 10u; }
            while (rn > 0 && k < (int)sizeof key - 1) key[k++] = rev[--rn];
        }
        const char* ext = ".png";
        for (int i = 0; ext[i] && k < (int)sizeof key - 1; i++) key[k++] = ext[i];
        key[k] = 0;
    }
    if (sti_cache_take(pkg, key)) return 1;
    const int got = sti_pread_all(g_pack.fd, g_fbuf, (int)pe->len, (long)pe->off);
    if (got != (int)pe->len)
        return sti_fallback(pkg, icon, "open", " why=pack-read");
    /* flags bit0=0 -> 白形掩膜要上色；bit0=1 -> 颜色已烘焙，按原色画 */
    return sti_store_image(pkg, key, key, got, (pe->flags & 1u) ? 0 : kind);
}
/* ==================== 解析 + 解码（唯一入口）====================
 * 分支顺序就是方案 §A4 表的顺序；每个分支都打**同一行**格式的 fallback（reason 不同）。
 * 返回 1 = 有真图（g_cur_* 指向该槽的 40×40）；0 = 回退（调用方画色块 + 首字母）。 */
int st_img_icon(const char* name, const char* icon) {
    const char* pkg = (name && name[0]) ? name : "-";
    g_cur_px = 0;
    g_cur_w = g_cur_h = g_cur_comp = 0;

    /* ① 空串：v1 旧库的 icon 一律是空串（记录里根本没有这一格），要能分辨出来 */
    if (!icon || !icon[0])
        return sti_fallback(pkg, "", (st_db_ver() == 1) ? "old-index" : "no-path", 0);
    /* ② URL（含 "://"）：图标只认卷内路径，**不联网取图**（铁律：只有点安装才下载包体）。
     *   ★ v0.14.3 修一个从 v0.14.1 起就存在的死分支：这一条原来排在"系统图标名"之后，
     *     而 `http://example.com/i.png` 不以 '/' 开头 → 永远被 ③ 吃掉，打成 reason=name-missing，
     *     于是 reason=url **一次都不可能触发**。现在把它提到 ③ 之前。
     *     （连带好处：URL 永远不会被当成名字去翻图标包，不会白读 /etc/iconpack.bin。） */
    if (sti_has(icon, "://"))
        return sti_fallback(pkg, icon, "url", 0);
    /* ③ 不以 '/' 开头 = 系统图标名（如 terminal / settings）：★ v0.14.2 起真的去内置图标包里解码。
     *   包缺失、名字不在表里、条目非法都如实回退（reason=name-missing / bad-entry），绝不假装有图标。 */
    if (icon[0] != '/')
        return sti_sysname(pkg, icon);
    /* ③ 路径穿越：卷内绝对路径里出现 ".." 一律不认 */
    if (sti_has(icon, ".."))
        return sti_fallback(pkg, icon, "dotdot", 0);
    /* ④ URL（"://"）：图标只认卷内路径，不联网取图（铁律：只有点安装才下载包体） */
    if (sti_has(icon, "://"))
        return sti_fallback(pkg, icon, "url", 0);
    /* ⑤ 太长（记录上限 127 B，这里再收一道 120） */
    if (sti_strlen(icon) > STI_ICON_PATH_MAX)
        return sti_fallback(pkg, icon, "too-long", 0);
    /* ⑥ 扩展名：只认 stb 编进来的三种（png/bmp/jpg/jpeg） */
    if (!sti_ext_ok(icon))
        return sti_fallback(pkg, icon, "ext", 0);

    /* ⑦ 缓存命中（每帧只打第一行；命中时像素已在槽里，blit 打点能证明画的是真图） */
    if (sti_cache_take(pkg, icon)) return 1;

    /* ⑧ 读文件 */
    const int n = sti_read_file(icon);
    if (n <= 0)
        return sti_fallback(pkg, icon, "open", 0);

    /* ⑨~⑪ 探尺寸 / 真解码 / 落缓存：与系统图标名那条走**同一段**（见 sti_store_image） */
    return sti_store_image(pkg, icon, icon, n, 0);
}
