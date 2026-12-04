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
 *   [STORE] icon decode ok name=<pkg> path=<path> w=<w> h=<h> bytes=<n> sha256=<16hex>
 *   [STORE] icon decode count=<n> frame=<f>          （每次真解码后一行）
 *   [STORE] icon fallback name=<pkg> icon=<原文> reason=<no-path|old-index|sysname|dotdot|url|too-long|ext|open|too-big|decode>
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

/* 商店口径的三个上限（-D 也可覆盖，但这些值就是本进程的正确值，写在源码里更好核对） */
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

/* ==================== 缓存 ==================== */
static struct StIcon g_icon[ST_ICON_CACHE];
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
    /* 打点一次：arena 是 mmap 的（不进 ELF），把字节数摊在串口上以便验收对账 */
    printf("[STORE] img arena bytes=%u ok=%d\n",
           (unsigned)stbi64_arena_bytes(), g_fbuf ? 1 : 0);
    sti_log_fflush();
    return (g_fbuf && stbi64_arena_bytes()) ? 1 : 0;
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
    /* ② 不以 '/' 开头 = 系统图标名（方案 §A3 的另一种形态）：本轮**不解**系统图标包，如实回退 */
    if (icon[0] != '/')
        return sti_fallback(pkg, icon, "sysname", 0);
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

    /* ⑦ 缓存命中：**每帧只打第一行**（一屏 9~15 张卡片，逐张打会把串口刷满）。
     *   ★ 命中时像素已经在槽里（40×40 RGBA），所以下面这条 blit 打点能证明"画的不是色块"。 */
    for (int i = 0; i < ST_ICON_CACHE; i++) {
        if (!g_icon[i].used || !sti_streq(g_icon[i].path, icon)) continue;
        struct StIcon* e = &g_icon[i];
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

    /* ⑧ 读文件 */
    const int n = sti_read_file(icon);
    if (n <= 0)
        return sti_fallback(pkg, icon, "open", 0);

    /* ⑨ 先探尺寸：单边 > 256 就拒绝（在**解码前**拒绝，否则 arena 会先被撑爆） */
    {
        int w = 0, h = 0, c = 0;
        if (!stbi_info_from_memory(g_fbuf, n, &w, &h, &c))
            return sti_fallback(pkg, icon, "decode", 0);
        if (w <= 0 || h <= 0 || w > ST_ICON_MAX_PX || h > ST_ICON_MAX_PX) {
            char ex[32];
            (void)st_fmt(ex, (int)sizeof ex, " w=%d h=%d", w, h);
            return sti_fallback(pkg, icon, "too-big", ex);
        }
        /* ⑩ 真解码：有 alpha 的图要 4 通道（卡片是圆角，透明度得留住），否则 3 通道省 1/4 内存。
         *   ★ arena 在这一步之前一定是空的（下面每条路径都 reset），所以不会再"吃光"。 */
        int dw = 0, dh = 0, dc = 0;
        const int want = (c >= 4) ? 4 : 3;
        stbi64_arena_reset();
        if (!stbi64_decode(g_fbuf, n, want, &dw, &dh, &dc)) {
            char ex[64];
            (void)st_fmt(ex, (int)sizeof ex, " why=%s", stbi64_err());
            stbi64_arena_reset();                       /* 失败也回收：下一次解码从干净状态开始 */
            return sti_fallback(pkg, icon, "decode", ex);
        }
        const uint8_t* src = stbi64_pixels();
        if (!src || dw <= 0 || dh <= 0) {
            stbi64_arena_reset();
            return sti_fallback(pkg, icon, "decode", 0);
        }
        /* ⑪ 落缓存：**先把像素缩进槽自己的缓冲**，再回收 arena。
         *   这一步是"缓存不再被后续解码覆盖"的唯一保证（见文件头 ★★）。 */
        const int slot = sti_slot();
        struct StIcon* e = &g_icon[slot];
        int k = 0;
        for (; icon[k] && k < (int)sizeof(e->path) - 1; k++) e->path[k] = icon[k];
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
        printf("[STORE] icon decode ok name=%s path=%s w=%d h=%d bytes=%d sha256=%s\n",
               pkg, icon, dw, dh, n, sha16);
        printf("[STORE] icon decode count=%d frame=%d\n", g_decodes, g_frame);
        sti_log_fflush();
        return 1;
    }
}
