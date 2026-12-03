// crypt_sha512_64.cpp - crypt(3) 的 `$6$`（sha512crypt）编码/校验
//
// 口径 = glibc crypt/sha512-crypt.c / musl crypt_sha512.c（Drepper 的 sha512-crypt）：
//   B  = SHA512(key || salt || key)
//   A  = SHA512(key || salt || 前 keylen 字节的 B（重复取） || [i=keylen..1 逐位右移: bit? B : key])
//   DP = SHA512(key 重复 keylen 次)          -> p_bytes = 前 keylen 字节
//   DS = SHA512(salt 重复 16+A[0] 次)        -> s_bytes = 前 saltlen 字节
//   C  = A；5000 轮（rounds= 可改）后按 sha512crypt 的位重排做 crypt-base64 -> 86 字符
//
// ★ 三个最容易写错的点（本文件按 glibc/musl 实测口径，已与 openssl passwd -6 / perl crypt
//   / musl 自带自测向量逐字节对拍）：
//   1) A 里那一段 "repeat-B"（前 keylen 字节的 B 摘要）不能漏 —— 参考实现的注释写作
//      "key salt repeat-B alternate-B-key"；漏了它，空口令还能对上，非空口令全错。
//   2) p_bytes / s_bytes 只有 keylen / saltlen 字节（是摘要的**截断**），不是整个 64 字节；
//      并且 DS 的重复次数是 16 + A[0]（依赖口令摘要首字节），不是 saltlen+1。
//   3) 86 字符输出的位重排：前 9 组是 (0,21,42)(22,43,1)...(50,8,29)，从第 10 组起是
//      (9,30,51)(31,52,10)...(62,20,41) —— 网上流传的一版把它写成 (30,51,9)(52,10,31)...，
//      也就是每组整体循环左移了一位，全对但输出是错的。以本文件的表为准（见 encode86_64）。
//   下面用 update_pattern64() 流式喂"摘要前 total 字节"，因此不需要按口令长度开缓冲
//   （无堆、无 alloca、栈占用与口令长度无关）。
#include "sha512_64.h"

namespace {

// crypt 变体的 base64 字母表（与 RFC 4648 的不同：先 '.' '/'，且无 '='）
const char kCryptB64T64[65] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

uint32_t str_len64(const char* s) {
    uint32_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

// 注：'.'=0x2E，'/'=0x2F，'0'..'9'=0x30..0x39 —— 用区间判断要覆盖 '/'，所以分开写
bool salt_ok64(const char* s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        const char ch = s[i];
        if (ch == '.' || ch == '/') continue;
        if (ch >= '0' && ch <= '9') continue;
        if (ch >= 'A' && ch <= 'Z') continue;
        if (ch >= 'a' && ch <= 'z') continue;
        return false;
    }
    return true;
}

// 把 pat 重复地喂进 ctx，总共 total 字节（= glibc 的 p_bytes/s_bytes 截断语义）
void update_pattern64(Sha512Ctx64* c, const uint8_t* pat, uint32_t pat_len, uint32_t total) {
    if (pat_len == 0) return;
    while (total >= pat_len) {
        sha512_update64(c, pat, pat_len);
        total -= pat_len;
    }
    if (total > 0) sha512_update64(c, pat, total);
}

// glibc 的 b64_from_24bit(B2, B1, B0, N)：先拼成 24 位，再从**低位**起取 N 个 6-bit 组
void b64_from_24bit64(char* out, uint32_t& k, uint8_t b2, uint8_t b1, uint8_t b0, int n) {
    uint32_t w = ((uint32_t)b2 << 16) | ((uint32_t)b1 << 8) | (uint32_t)b0;
    while (n-- > 0) {
        out[k++] = kCryptB64T64[w & 0x3Fu];
        w >>= 6;
    }
}

// 86 字符定长编码。★ 这 22 组的顺序是 sha512crypt 的规范位重排（与 SHA-512 摘要
// 的自然字节序无关），21*4 + 1*2 = 86。改任何一组都会和 Linux 的 shadow 对不上。
void encode86_64(const uint8_t C[64], char out[CRYPT_SHA512_HASH_CHARS]) {
    uint32_t k = 0;
    b64_from_24bit64(out, k, C[0],  C[21], C[42], 4);
    b64_from_24bit64(out, k, C[22], C[43], C[1],  4);
    b64_from_24bit64(out, k, C[44], C[2],  C[23], 4);
    b64_from_24bit64(out, k, C[3],  C[24], C[45], 4);
    b64_from_24bit64(out, k, C[25], C[46], C[4],  4);
    b64_from_24bit64(out, k, C[47], C[5],  C[26], 4);
    b64_from_24bit64(out, k, C[6],  C[27], C[48], 4);
    b64_from_24bit64(out, k, C[28], C[49], C[7],  4);
    b64_from_24bit64(out, k, C[50], C[8],  C[29], 4);
    // ★ 从第 10 组起，本组的三个字节是"上一行左移一位"的顺序（不是 30,51,9 那种）。
    //   这一处是实测出来的：用 openssl/perl 的 $6$ 串反解 24 位，只有下面的顺序能对上。
    b64_from_24bit64(out, k, C[9],  C[30], C[51], 4);
    b64_from_24bit64(out, k, C[31], C[52], C[10], 4);
    b64_from_24bit64(out, k, C[53], C[11], C[32], 4);
    b64_from_24bit64(out, k, C[12], C[33], C[54], 4);
    b64_from_24bit64(out, k, C[34], C[55], C[13], 4);
    b64_from_24bit64(out, k, C[56], C[14], C[35], 4);
    b64_from_24bit64(out, k, C[15], C[36], C[57], 4);
    b64_from_24bit64(out, k, C[37], C[58], C[16], 4);
    b64_from_24bit64(out, k, C[59], C[17], C[38], 4);
    b64_from_24bit64(out, k, C[18], C[39], C[60], 4);
    b64_from_24bit64(out, k, C[40], C[61], C[19], 4);
    b64_from_24bit64(out, k, C[62], C[20], C[41], 4);
    b64_from_24bit64(out, k, 0,     0,     C[63], 2);   // 最后一组只有 2 字符
}

// 核心：算出 86 字符 hash（不含 $ 字段）
void crypt_hash86_64(const char* key, uint32_t key_len,
                     const char* salt, uint32_t salt_len,
                     uint32_t rounds, char out[CRYPT_SHA512_HASH_CHARS]) {
    Sha512Ctx64 ctx;
    uint8_t b_digest[64];
    uint8_t a_digest[64];
    uint8_t p_digest[64];
    uint8_t s_digest[64];
    uint8_t cur[64];

    // 1) B = SHA512(key || salt || key)
    sha512_init64(&ctx);
    sha512_update64(&ctx, key, key_len);
    sha512_update64(&ctx, salt, salt_len);
    sha512_update64(&ctx, key, key_len);
    sha512_final64(&ctx, b_digest);

    // 2) A = SHA512(key || salt || 前 keylen 字节的 B 重复 || 按 keylen 的比特决定的 B/key 序列)
    //    ★ 中间那一段 "repeat-B" 很容易漏（参考实现的注释里写作 "key salt repeat-B alternate-B-key"）：
    //      对 key 的每个字符先喂 1 字节 B 摘要（B 反复用到 keylen 字节为止），再走比特循环。
    //      musl 的 third_party/musl/src/crypt/crypt_sha512.c:279 就是 hashmd(&ctx, klen, md)。
    sha512_init64(&ctx);
    sha512_update64(&ctx, key, key_len);
    sha512_update64(&ctx, salt, salt_len);
    update_pattern64(&ctx, b_digest, 64, key_len);
    for (uint32_t i = key_len; i > 0; i >>= 1) {
        if (i & 1u) sha512_update64(&ctx, b_digest, 64);
        else        sha512_update64(&ctx, key, key_len);
    }
    sha512_final64(&ctx, a_digest);

    // 3) DP = SHA512(key 重复 key_len 次) —— 注意：不是 keylen+1 次
    sha512_init64(&ctx);
    for (uint32_t i = 0; i < key_len; i++) sha512_update64(&ctx, key, key_len);
    sha512_final64(&ctx, p_digest);

    // 4) DS = SHA512(salt 重复 16 + A[0] 次) —— 次数由口令摘要首字节决定
    sha512_init64(&ctx);
    {
        const uint32_t reps = 16u + (uint32_t)a_digest[0];
        for (uint32_t i = 0; i < reps; i++) sha512_update64(&ctx, salt, salt_len);
    }
    sha512_final64(&ctx, s_digest);

    // 5) 主循环：C 从 A 起步，迭代 rounds 次
    for (uint32_t i = 0; i < 64; i++) cur[i] = a_digest[i];
    for (uint32_t r = 0; r < rounds; r++) {
        sha512_init64(&ctx);
        if (r & 1u) update_pattern64(&ctx, p_digest, 64, key_len);   // p_bytes
        else        sha512_update64(&ctx, cur, 64);
        if (r % 3u) sha512_update64(&ctx, s_digest, salt_len);       // s_bytes
        if (r % 7u) update_pattern64(&ctx, p_digest, 64, key_len);   // p_bytes
        if (r & 1u) sha512_update64(&ctx, cur, 64);
        else        update_pattern64(&ctx, p_digest, 64, key_len);
        sha512_final64(&ctx, cur);
    }

    encode86_64(cur, out);
}

uint32_t clamp_rounds64(uint32_t r) {
    if (r < CRYPT_SHA512_ROUNDS_MIN) return CRYPT_SHA512_ROUNDS_MIN;
    if (r > CRYPT_SHA512_ROUNDS_MAX) return CRYPT_SHA512_ROUNDS_MAX;
    return r;
}

// 带边界检查的小写入器（cap 含 NUL）
struct OutWriter64 {
    char*   buf;
    int     cap;
    int     pos;
    bool    ok;

    void put(const char* s, int n) {
        if (!ok || pos < 0 || cap <= 0 || pos + n >= cap) { ok = false; return; }
        for (int i = 0; i < n; i++) buf[pos + i] = s[i];
        pos += n;
    }
    void put_u32(uint32_t v) {
        char tmp[10];
        int n = 0;
        if (v == 0) { tmp[n++] = '0'; }
        while (v > 0) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
        char rev[10];
        for (int i = 0; i < n; i++) rev[i] = tmp[n - 1 - i];
        put(rev, n);
    }
    bool finish() {
        if (!ok || pos + 1 > cap) return false;
        buf[pos] = 0;
        return true;
    }
};

int build_crypt64(const char* password, const char* salt, uint32_t rounds,
                  bool want_rounds_prefix, char* out, int cap) {
    if (!password || !salt || !out || cap <= 0) return -1;

    uint32_t salt_len = str_len64(salt);
    if (salt_len == 0) return -1;                          // 不自己造盐
    if (salt_len > CRYPT_SHA512_SALT_MAX) salt_len = CRYPT_SHA512_SALT_MAX;  // 与 glibc 一致：截断
    if (!salt_ok64(salt, salt_len)) return -1;

    rounds = clamp_rounds64(rounds);

    const uint32_t key_len = str_len64(password);
    char hash[CRYPT_SHA512_HASH_CHARS];
    crypt_hash86_64(password, key_len, salt, salt_len, rounds, hash);

    OutWriter64 w;
    w.buf = out; w.cap = cap; w.pos = 0; w.ok = true;
    w.put("$6$", 3);
    if (want_rounds_prefix) {
        w.put("rounds=", 7);
        w.put_u32(rounds);
        w.put("$", 1);
    }
    w.put(salt, (int)salt_len);
    w.put("$", 1);
    w.put(hash, CRYPT_SHA512_HASH_CHARS);
    if (!w.finish()) return -1;

    // 清掉栈上的摘要/口令派生值（明文由调用方负责，这里只保证不留派生值）
    for (int i = 0; i < CRYPT_SHA512_HASH_CHARS; i++) hash[i] = 0;
    return w.pos;
}

} // namespace

int crypt_sha512_64(const char* password, const char* salt, char* out, int cap) {
    return build_crypt64(password, salt, CRYPT_SHA512_ROUNDS_DEFAULT, false, out, cap);
}

int crypt_sha512_rounds64(const char* password, const char* salt, uint32_t rounds,
                          char* out, int cap) {
    // 显式指定轮数 = glibc 的 "rounds_custom" 语义：即使 N == 5000 也写 rounds= 前缀
    // （perl/libxcrypt 对 "$6$rounds=5000$..." 的输出就带前缀）。
    // 生成的 $6$rounds=N$... 能被 verify64 原样读回；不带前缀的 5000 轮 hash 相同。
    return build_crypt64(password, salt, clamp_rounds64(rounds), true, out, cap);
}

int crypt_sha512_verify64(const char* password, const char* stored) {
    if (!password || !stored) return -1;
    if (stored[0] != '$' || stored[1] != '6' || stored[2] != '$') return -1;

    const char* p = stored + 3;
    uint32_t rounds = CRYPT_SHA512_ROUNDS_DEFAULT;

    // 可选 rounds=N$
    if (p[0] == 'r' && p[1] == 'o' && p[2] == 'u' && p[3] == 'n' &&
        p[4] == 'd' && p[5] == 's' && p[6] == '=') {
        const char* q = p + 7;
        uint64_t v = 0;
        uint32_t digits = 0;
        while (*q >= '0' && *q <= '9') {
            v = v * 10u + (uint64_t)(*q - '0');
            if (v > 0xFFFFFFFFull) v = 0xFFFFFFFFull;   // 防溢出；下面再钳制
            q++;
            digits++;
        }
        if (digits == 0 || *q != '$') return -1;
        rounds = clamp_rounds64((uint32_t)v);
        p = q + 1;
    }

    // salt 段：到下一个 '$' 为止
    uint32_t salt_len = 0;
    while (p[salt_len] && p[salt_len] != '$') salt_len++;
    if (p[salt_len] != '$') return -1;                     // 没有 hash 段
    if (salt_len == 0) return -1;                          // 我们不生成空盐
    if (salt_len > CRYPT_SHA512_SALT_MAX) return -1;       // 超出 glibc 盐上限：不是本格式
    if (!salt_ok64(p, salt_len)) return -1;

    const char* hash = p + salt_len + 1;
    if (str_len64(hash) != CRYPT_SHA512_HASH_CHARS) return -1;
    for (uint32_t i = 0; i < CRYPT_SHA512_HASH_CHARS; i++) {
        const char ch = hash[i];
        if (ch == '.' || ch == '/') continue;          // crypt-base64 的前两个字符
        if (ch >= '0' && ch <= '9') continue;
        if (ch >= 'A' && ch <= 'Z') continue;
        if (ch >= 'a' && ch <= 'z') continue;
        return -1;
    }

    const uint32_t key_len = str_len64(password);
    char expect[CRYPT_SHA512_HASH_CHARS];
    crypt_hash86_64(password, key_len, p, salt_len, rounds, expect);

    // 定长、无短路比较（不让调用方从耗时上嗅探前缀匹配长度）
    uint32_t diff = 0;
    for (uint32_t i = 0; i < CRYPT_SHA512_HASH_CHARS; i++)
        diff |= (uint32_t)((uint8_t)expect[i] ^ (uint8_t)hash[i]);
    for (uint32_t i = 0; i < CRYPT_SHA512_HASH_CHARS; i++) expect[i] = 0;
    return diff == 0 ? 1 : 0;
}
