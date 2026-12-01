/* vp_util.c - vpm 基础层：字符串 / 格式化 / 日志 / 哈希 / 路径 / 池
 *
 * 为什么整份文件**一个 libc 符号都不用**：同一份源码要喂两个后端——
 *   ring3（clang --target=x86_64-unknown-none-elf -nostdinc，链接 user/lib 的极小运行时）
 *   与宿主（mingw gcc，给 tests/vpm_host_test.py 用）。
 *   任何 <string.h>/<stdio.h> 依赖都会让其中一侧编不过，或者让行为在两侧不一致
 *   （最典型的是 sprintf 的截断返回值：glibc/musl/msvcrt 三家口径各不相同）。
 *
 * 日志这一层的规矩（vpm.h 铁律 4）：**一行只准一次 write**。
 *   user/lib 的 stdout 是 128 B 行缓冲，超过就会被拆成两次 write，内核的 [SYSCALL]
 *   追踪行会插进这一行中间，验收脚本按行 grep 全红。所以这里先在本栈缓冲里拼完整行，
 *   最后只调一次 vp_write(1, ...)。
 */
#include "vpm.h"

/* ==================== 内部小工具（全部带 up_ 前缀，避免与宿主 libc 撞名） ==================== */
static void up_zero(void* p, int n) {
    unsigned char* b = (unsigned char*)p;
    if (!b) return;
    for (int i = 0; i < n; i++) b[i] = 0;
}

static int up_isspace(char c) {
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') ? 1 : 0;
}

static char up_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

static int up_hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* ==================== 字符串 ==================== */
int vp_strlen(const char* s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

int vp_streq(const char* a, const char* b) {
    int i = 0;
    if (!a || !b) return (a == b) ? 1 : 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return 0;
        i++;
    }
    return (a[i] == 0 && b[i] == 0) ? 1 : 0;
}

/* a 的前 n 个字节是否与 b（长度必须正好 n）相等：stanza 解析里按前缀切字段用 */
int vp_streq_n(const char* a, const char* b, int n) {
    if (!a || !b || n < 0) return 0;
    for (int i = 0; i < n; i++) {
        if (a[i] == 0 || b[i] == 0) return 0;
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

int vp_starts(const char* s, const char* pre) {
    int i = 0;
    if (!s || !pre) return 0;
    while (pre[i]) {
        if (s[i] != pre[i]) return 0;
        i++;
    }
    return 1;
}

int vp_find(const char* hay, const char* needle) {
    if (!hay || !needle) return -1;
    const int nh = vp_strlen(hay), nn = vp_strlen(needle);
    if (nn == 0) return 0;                     /* 空针 = 命中在 0（与 strstr 一致） */
    if (nh < nn) return -1;
    for (int i = 0; i + nn <= nh; i++) {
        int k = 0;
        while (k < nn && hay[i + k] == needle[k]) k++;
        if (k == nn) return i;
    }
    return -1;
}

int vp_icontains(const char* hay, const char* needle) {
    if (!hay || !needle) return 0;
    const int nh = vp_strlen(hay), nn = vp_strlen(needle);
    if (nn == 0) return 1;
    if (nh < nn) return 0;
    for (int i = 0; i + nn <= nh; i++) {
        int k = 0;
        while (k < nn && up_lower(hay[i + k]) == up_lower(needle[k])) k++;
        if (k == nn) return 1;
    }
    return 0;
}

/* 装不下时**清空 dst**并返回 -1：调用方拿到的永远是"要么完整、要么空"，
 * 不会出现半截路径（半截路径会被内核当成另一个路径写出去）。 */
int vp_strcpy_cap(char* dst, int cap, const char* src) {
    int i = 0;
    if (!dst || cap <= 0) return -1;
    dst[0] = 0;
    if (!src) return 0;
    while (src[i]) {
        if (i + 1 >= cap) { dst[0] = 0; return -1; }
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
    return 0;
}

/* 复制 src 的最多 n 个字节（n < 0 = 全部） */
int vp_strncpy_cap(char* dst, int cap, const char* src, int n) {
    int i = 0;
    if (!dst || cap <= 0) return -1;
    dst[0] = 0;
    if (!src) return 0;
    while (src[i]) {
        if (n >= 0 && i >= n) break;
        if (i + 1 >= cap) { dst[0] = 0; return -1; }
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
    return 0;
}

char* vp_trim(char* s) {
    if (!s) return s;
    int i = 0;
    while (s[i] && up_isspace(s[i])) i++;
    int j = 0;
    if (i > 0) {
        while (s[i]) s[j++] = s[i++];
        s[j] = 0;
    }
    int n = vp_strlen(s);
    while (n > 0 && up_isspace(s[n - 1])) s[--n] = 0;
    return s;
}

int vp_atoi(const char* s) {
    int v = 0, neg = 0, i = 0;
    if (!s) return 0;
    while (s[i] && up_isspace(s[i])) i++;
    if (s[i] == '-') { neg = 1; i++; }
    else if (s[i] == '+') i++;
    while (s[i] >= '0' && s[i] <= '9') {
        /* 溢出按饱和处理：包大小行被写坏时不至于变成负数再被当成"空间足够" */
        if (v > 214748364) return neg ? (-2147483647 - 1) : 2147483647;
        v = v * 10 + (s[i] - '0');
        i++;
    }
    return neg ? -v : v;
}

/* ==================== 格式化（禁 libc，所以自己拆十进制） ==================== */
/* 把 uv（绝对值）按 base 写进 dst（有界），neg=1 时先写 '-'。返回**实际写入**的字符数。 */
static int up_put_num(char* dst, int cap, unsigned long long uv, int neg, int base, int upper) {
    char tmp[24];
    const char* dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int k = 0, o = 0;
    if (!dst || cap <= 0) return 0;
    if (uv == 0) tmp[k++] = '0';
    while (uv > 0 && k < (int)sizeof(tmp)) {
        tmp[k++] = dig[(int)(uv % (unsigned long long)base)];
        uv /= (unsigned long long)base;
    }
    if (neg && o < cap - 1) dst[o++] = '-';
    while (k > 0) {
        if (o >= cap - 1) break;               /* 截断：不越界，返回实际长度 */
        dst[o++] = tmp[--k];
    }
    dst[o] = 0;
    return o;
}

/* 支持 %s %d %u %llu %lld %x %c %% %ld（以及 %lu/%lx——同一个 long 分支）。
 * 不认识的转换按**字面**输出（"%q" -> "q"），绝不假装算过。 */
static int up_vfmt(char* dst, int cap, const char* fmt, va_list ap) {
    int o = 0;
    if (!dst || cap <= 0) return 0;
    dst[0] = 0;
    if (!fmt) return 0;
    for (int i = 0; fmt[i]; i++) {
        if (fmt[i] != '%') {
            if (o < cap - 1) dst[o++] = fmt[i];
            continue;
        }
        i++;
        if (fmt[i] == 0) break;
        if (fmt[i] == '%') { if (o < cap - 1) dst[o++] = '%'; continue; }

        int nlong = 0;
        while (fmt[i] == 'l') { nlong++; i++; if (nlong > 2) nlong = 2; }
        if (fmt[i] == 0) break;                /* "%l" 结尾：当作不完整转换，直接收尾 */
        const char conv = fmt[i];

        if (conv == 'c' || conv == 's' || conv == 'd' || conv == 'u' || conv == 'x' ||
            conv == 'X' || conv == 'i') {
            if (conv == 'c') {
                const int c = va_arg(ap, int);
                if (o < cap - 1) dst[o++] = (char)c;
            } else if (conv == 's') {
                const char* s = va_arg(ap, const char*);
                for (int k = 0; s && s[k]; k++) {
                    if (o >= cap - 1) break;
                    dst[o++] = s[k];
                }
            } else if (nlong == 2) {
                if (conv == 'u') {
                    const unsigned long long uv = va_arg(ap, unsigned long long);
                    o += up_put_num(dst + o, cap - o, uv, 0, (conv == 'u') ? 10 : 16, conv == 'X');
                } else if (conv == 'x' || conv == 'X') {
                    const unsigned long long uv = va_arg(ap, unsigned long long);
                    o += up_put_num(dst + o, cap - o, uv, 0, 16, conv == 'X');
                } else {
                    const long long sv = va_arg(ap, long long);
                    const int neg = (sv < 0) ? 1 : 0;
                    /* -LLONG_MIN 会溢出：先转成 unsigned 再取负（补码下等价） */
                    const unsigned long long uv = neg ? (~(unsigned long long)sv + 1ull)
                                                      : (unsigned long long)sv;
                    o += up_put_num(dst + o, cap - o, uv, neg, 10, 0);
                }
            } else if (nlong == 1) {
                if (conv == 'u') {
                    const unsigned long uv = va_arg(ap, unsigned long);
                    o += up_put_num(dst + o, cap - o, (unsigned long long)uv, 0, 10, 0);
                } else if (conv == 'x' || conv == 'X') {
                    const unsigned long uv = va_arg(ap, unsigned long);
                    o += up_put_num(dst + o, cap - o, (unsigned long long)uv, 0, 16, conv == 'X');
                } else {
                    const long sv = va_arg(ap, long);
                    const int neg = (sv < 0) ? 1 : 0;
                    const unsigned long long uv = neg ? (~(unsigned long long)sv + 1ull)
                                                      : (unsigned long long)sv;
                    o += up_put_num(dst + o, cap - o, uv, neg, 10, 0);
                }
            } else {
                if (conv == 'u') {
                    const unsigned int uv = va_arg(ap, unsigned int);
                    o += up_put_num(dst + o, cap - o, (unsigned long long)uv, 0, 10, 0);
                } else if (conv == 'x' || conv == 'X') {
                    const unsigned int uv = va_arg(ap, unsigned int);
                    o += up_put_num(dst + o, cap - o, (unsigned long long)uv, 0, 16, conv == 'X');
                } else {
                    const int sv = va_arg(ap, int);
                    const int neg = (sv < 0) ? 1 : 0;
                    const unsigned long long uv = neg ? (~(unsigned long long)(long long)sv + 1ull)
                                                      : (unsigned long long)(long long)sv;
                    o += up_put_num(dst + o, cap - o, uv, neg, 10, 0);
                }
            }
            continue;
        }
        /* 不认识的转换：按字面写转换符本身（例如 "%q" -> "q"） */
        if (o < cap - 1) dst[o++] = conv;
    }
    if (o > cap - 1) o = cap - 1;
    dst[o] = 0;
    return o;
}

int vp_fmt(char* dst, int cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = up_vfmt(dst, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* ==================== 日志（整行一次 write） ==================== */
static void up_log_v(const char* tag, const char* fmt, va_list ap) {
    char line[640];
    const char* t = tag ? tag : VP_TAG;
    int o = 0;
    if (o < (int)sizeof(line) - 8) line[o++] = '[';
    for (int i = 0; t[i]; i++) {
        if (o >= 64) break;                     /* tag 不参与"内容截断"，先夹住 */
        line[o++] = t[i];
    }
    if (o + 2 < (int)sizeof(line)) { line[o++] = ']'; line[o++] = ' '; }

    int m = up_vfmt(line + o, (int)sizeof(line) - o, fmt, ap);
    const int room = (int)sizeof(line) - o - 1;      /* 内容最多能放几个字符（不含 NUL） */
    if (m >= room) {
        /* 真的被截断了：砍到能给 "..." + '\n' + NUL 腾出位置，再补点号。
         * 为什么不是简单地 m-=3：截断发生在缓冲尾部时，末尾那 "\n\0" 会把最后一个点挤掉，
         * 串口上看到的就是 ".."（少了点，但会让人以为没截断）。这里按剩余空间硬算。 */
        const int maxm = (int)sizeof(line) - o - 5;
        if (m > maxm) m = maxm;
        if (m < 0) m = 0;
        line[o + m] = '.';
        line[o + m + 1] = '.';
        line[o + m + 2] = '.';
        m += 3;
    }
    o += m;
    line[o++] = '\n';
    line[o] = 0;
    (void)vp_write(1, line, (long)o);            /* ★ 一次 write = 一行，不被 [SYSCALL] 打断 */
}

void vp_log(const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    up_log_v(tag, fmt, ap);
    va_end(ap);
}

void vp_dbg(const char* tag, const char* fmt, ...) {
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    up_log_v(tag, fmt, ap);
    va_end(ap);
}

/* ==================== hex ==================== */
void vp_hex(const unsigned char* b, int n, char* out65) {
    static const char H[17] = "0123456789abcdef";
    if (!out65) return;
    if (!b || n < 0) n = 0;
    for (int i = 0; i < n; i++) {
        out65[i * 2] = H[(b[i] >> 4) & 0xF];
        out65[i * 2 + 1] = H[b[i] & 0xF];
    }
    out65[n * 2] = 0;
}

int vp_hex2bin(const char* hex, unsigned char* out, int cap) {
    int n = 0;
    if (!hex || !out || cap < 0) return -1;
    for (int i = 0; hex[i]; i += 2) {
        const int hi = up_hexval(hex[i]);
        const int lo = hex[i + 1] ? up_hexval(hex[i + 1]) : -1;
        if (hi < 0 || lo < 0) return -1;         /* 奇数长度也算非法 */
        if (n >= cap) return -1;
        out[n++] = (unsigned char)((hi << 4) | lo);
    }
    return n;
}

/* ==================== sha256（FIPS 180-4 标准实现） ====================
 * 会被 tests/vpm_host_test.py 用 Python hashlib 逐字节对照，所以这里不玩花样：
 *   * 轮常数就是规范里那 64 个（前 64 位小数部分的立方根）；
 *   * 消息填充 = 0x80 + 若干 0x00 + 64 bit 大端长度，且必须处理
 *     **"填完 0x80 后正好越过 56 字节边界"** 的情况（要再来一整块全零）；
 *   * vp_sha256_final 直接操作 s->buf，不回调 update —— 否则 s->bytes 会被填充字节污染，
 *     长度字段就错了（vs_io.c 那版靠 buflen 循环绕开，这里用显式边界更省事也更好对照）。
 */
static const uint32_t SH_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t up_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void up_sha_block(struct VpSha256* s, const unsigned char* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        const uint32_t s0 = up_ror(w[i - 15], 7) ^ up_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = up_ror(w[i - 2], 17) ^ up_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        const uint32_t S1 = up_ror(e, 6) ^ up_ror(e, 11) ^ up_ror(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + S1 + ch + SH_K[i] + w[i];
        const uint32_t S0 = up_ror(a, 2) ^ up_ror(a, 13) ^ up_ror(a, 22);
        const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

void vp_sha256_init(struct VpSha256* s) {
    if (!s) return;
    s->h[0] = 0x6a09e667u; s->h[1] = 0xbb67ae85u; s->h[2] = 0x3c6ef372u; s->h[3] = 0xa54ff53au;
    s->h[4] = 0x510e527fu; s->h[5] = 0x9b05688cu; s->h[6] = 0x1f83d9abu; s->h[7] = 0x5be0cd19u;
    s->bytes = 0;
    s->buflen = 0;
    up_zero(s->buf, (int)sizeof(s->buf));
}

void vp_sha256_update(struct VpSha256* s, const unsigned char* p, int n) {
    if (!s || !p || n <= 0) return;
    s->bytes += (uint64_t)n;
    while (n > 0) {
        if (s->buflen == 0 && n >= 64) {          /* 整块直通（省一次拷贝） */
            up_sha_block(s, p);
            p += 64;
            n -= 64;
            continue;
        }
        const int take = (n < 64 - s->buflen) ? n : (64 - s->buflen);
        for (int i = 0; i < take; i++) s->buf[s->buflen + i] = p[i];
        s->buflen += take;
        p += take;
        n -= take;
        if (s->buflen == 64) { up_sha_block(s, s->buf); s->buflen = 0; }
    }
}

void vp_sha256_final(struct VpSha256* s, char out_hex65[65]) {
    unsigned char raw[32];
    if (!s || !out_hex65) { if (out_hex65) out_hex65[0] = 0; return; }
    const uint64_t bits = s->bytes * 8ull;

    /* 0x80 之后若越过 56 字节（含 buflen 已经是 56 的情况）就必须多补一整块 */
    s->buf[s->buflen++] = 0x80;
    if (s->buflen > 56) {
        while (s->buflen < 64) s->buf[s->buflen++] = 0;
        up_sha_block(s, s->buf);
        s->buflen = 0;
    }
    while (s->buflen < 56) s->buf[s->buflen++] = 0;
    for (int i = 0; i < 8; i++) s->buf[56 + i] = (unsigned char)((bits >> (56 - i * 8)) & 0xFFull);
    up_sha_block(s, s->buf);
    s->buflen = 0;

    for (int i = 0; i < 8; i++) {
        raw[i * 4]     = (unsigned char)(s->h[i] >> 24);
        raw[i * 4 + 1] = (unsigned char)(s->h[i] >> 16);
        raw[i * 4 + 2] = (unsigned char)(s->h[i] >> 8);
        raw[i * 4 + 3] = (unsigned char)(s->h[i]);
    }
    vp_hex(raw, 32, out_hex65);
}

void vp_sha256_buf(const unsigned char* p, int n, char out_hex65[65]) {
    struct VpSha256 s;
    vp_sha256_init(&s);
    vp_sha256_update(&s, p, n);
    vp_sha256_final(&s, out_hex65);
}

/* ==================== crc32（zlib 口径：反射多项式 0xEDB88320，初值/终值都补 0xFFFFFFFF） ==================== */
unsigned int vp_crc32(const unsigned char* p, int n) {
    unsigned int c = 0xFFFFFFFFu;
    if (!p || n < 0) n = 0;
    for (int i = 0; i < n; i++) {
        c ^= (unsigned int)p[i];
        for (int k = 0; k < 8; k++) {
            if (c & 1u) c = 0xEDB88320u ^ (c >> 1);
            else        c = c >> 1;
        }
    }
    return c ^ 0xFFFFFFFFu;
}

/* ==================== 路径 ==================== */
int vp_path(char* out, int cap, const char* root, const char* rel) {
    int o = 0;
    if (!out || cap <= 0) return -1;
    out[0] = 0;
    const char* r = (root && root[0]) ? root : 0;
    const char* q = rel ? rel : "";
    if (!r) {
        if (vp_strcpy_cap(out, cap, q) != 0) return -1;
        return 0;
    }
    for (int i = 0; r[i]; i++) {
        if (o + 1 >= cap) { out[0] = 0; return -1; }
        out[o++] = r[i];
    }
    /* 拼接规则：两个斜杠最多留一个。
     *   root 结尾无 '/'、rel 开头有 '/' -> 直接用 rel 的前导 '/'（vpm.h:230-232 的例子）；
     *   root 结尾有 '/'、rel 开头有 '/' -> 跳过 rel 的前导 '/'（否则出来是 "//x"）；
     *   两边都没有 -> 补一个。 */
    if (o > 0 && out[o - 1] == '/' && q[0] == '/') q++;
    else if (o > 0 && out[o - 1] != '/' && q[0] != '/') {
        if (o + 1 >= cap) { out[0] = 0; return -1; }
        out[o++] = '/';
    }
    for (int i = 0; q[i]; i++) {
        if (o + 1 >= cap) { out[0] = 0; return -1; }
        out[o++] = q[i];
    }
    out[o] = 0;
    return 0;
}

/* 落盘相对路径的规矩（VimtuFS2 的硬约束，见 vpm.h 铁律 3）：
 * 不以 '/' 开头、非空、无 ".."、无空段（"//" 或结尾 '/'）、每段 ≤31 B、整条 < 128 B、不含反斜杠。 */
int vp_rel_path_ok(const char* rel) {
    int n = 0, seg = 0;
    if (!rel || !rel[0]) return VP_E_PATH;
    if (rel[0] == '/') return VP_E_PATH;
    for (int i = 0; rel[i]; i++) {
        const char c = rel[i];
        if (c == '\\') return VP_E_PATH;                 /* Windows 风格分隔符一律不认 */
        if (n >= VP_MAX_PATH - 1) return VP_E_PATH;      /* 总长必须 < VP_MAX_PATH */
        if (c == '/') {
            if (seg == 0) return VP_E_PATH;              /* 空段 */
            seg = 0;
        } else {
            seg++;
            if (seg > 31) return VP_E_PATH;              /* 单段上限（VimtuFS2） */
        }
        n++;
    }
    if (seg == 0) return VP_E_PATH;                      /* 以 '/' 结尾 */
    /* ".." 段：按段比对（"..foo" 是合法文件名，不能只看前两个字符） */
    {
        int s = 0;
        for (int i = 0;; i++) {
            const char c = rel[i];
            if (c == '/' || c == 0) {
                if (i - s == 2 && rel[s] == '.' && rel[s + 1] == '.') return VP_E_PATH;
                if (c == 0) break;
                s = i + 1;
            }
        }
    }
    return VP_OK;
}

int vp_name_ok(const char* name) {
    int n = 0;
    if (!name || !name[0]) return 0;
    for (int i = 0; name[i]; i++) {
        const char c = name[i];
        const int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '.' || c == '_' || c == '+' || c == '-';
        if (!ok) return 0;
        n++;
    }
    return (n <= VP_MAX_NAME - 1) ? 1 : 0;
}

/* 包名 -> 单段文件名：非法字符换 '_'，>31 B 截到 31 B。
 * 返回 1 表示**发生了截断**（调用方必须打日志，因为两个不同的包名可能撞成同一个目录名）。 */
int vp_name_to_segment(const char* name, char* out, int cap) {
    int n = 0, trunc = 0, limit = 31;
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    if (cap - 1 < limit) limit = cap - 1;
    for (int i = 0; name && name[i]; i++) {
        if (n >= limit) { trunc = 1; break; }
        const char c = name[i];
        const int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '.' || c == '_' || c == '+' || c == '-';
        out[n++] = ok ? c : '_';
    }
    out[n] = 0;
    return trunc;
}

/* ==================== 池 ==================== */
int vp_pool_put(struct VpPool* p, const char* s, int n) {
    int len = 0;
    if (!p || !p->base || p->cap <= 0) return -1;
    if (p->failed) return -1;
    if (s) {
        if (n < 0) n = vp_strlen(s);
        len = n;
    }
    /* 空串一律落在偏移 0（池头永远是一个 NUL），这样 o_xxx == 0 天然表示"没这一项" */
    if (len == 0) return 0;
    if (p->used < 0) p->used = 0;
    if (p->used + len + 1 > p->cap) { p->failed = 1; return -1; }
    const int off = p->used;
    for (int i = 0; i < len; i++) p->base[off + i] = s[i];
    p->base[off + len] = 0;
    p->used = off + len + 1;
    return off;
}

const char* vp_pool_str(const struct VpPool* p, int off) {
    if (!p || !p->base || off < 0 || off >= p->cap) return "";
    return p->base + off;
}

int vp_iput(struct VpInts* p, int v) {
    if (!p || !p->v || p->cap <= 0) return -1;
    if (p->failed) return -1;
    if (p->used < 0) p->used = 0;
    if (p->used >= p->cap) { p->failed = 1; return -1; }
    p->v[p->used] = v;
    return p->used++;
}
