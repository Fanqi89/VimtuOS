// sha512_64.cpp - SHA-512 核心（FIPS 180-4），freestanding：无 libc / 无堆 / 无 SSE
//
// 只依赖 <stdint.h> 的定宽整型；缓冲拷贝自己写循环（不借 memset/memcpy）。
// 与 sha256_64.h 的风格保持一致（同一批代码的维护习惯）。
#include "sha512_64.h"

namespace {

// FIPS 180-4 的 80 个轮常量（SHA-512 专用；不要和 SHA-256 的 64 个混用）
const uint64_t kSha512K64[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};

inline uint64_t rotr64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

inline uint64_t load_be64(const uint8_t* p) {
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) |
           ((uint64_t)p[3] << 32) | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8)  | (uint64_t)p[7];
}

// 处理一个 128 字节块（就地压缩；不分配）
void sha512_block64(Sha512Ctx64* c, const uint8_t* p) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) w[i] = load_be64(p + i * 8);
    for (int i = 16; i < 80; i++) {
        const uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        const uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint64_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 80; i++) {
        const uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const uint64_t ch = (e & f) ^ ((~e) & g);
        const uint64_t t1 = h + S1 + ch + kSha512K64[i] + w[i];
        const uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const uint64_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        const uint64_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

} // namespace

void sha512_init64(Sha512Ctx64* c) {
    c->h[0] = 0x6a09e667f3bcc908ull; c->h[1] = 0xbb67ae8584caa73bull;
    c->h[2] = 0x3c6ef372fe94f82bull; c->h[3] = 0xa54ff53a5f1d36f1ull;
    c->h[4] = 0x510e527fade682d1ull; c->h[5] = 0x9b05688c2b3e6c1full;
    c->h[6] = 0x1f83d9abfb41bd6bull; c->h[7] = 0x5be0cd19137e2179ull;
    c->bits = 0;
    c->n = 0;
}

// ★ 128 字节缓冲：先攒满一整块再压缩 —— 每字节只搬一次
void sha512_update64(Sha512Ctx64* c, const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
    c->bits += (uint64_t)len * 8ull;
    // 1) 补齐已有的半块
    if (c->n > 0) {
        uint32_t take = 128u - c->n;
        if (take > len) take = len;
        for (uint32_t i = 0; i < take; i++) c->buf[c->n + i] = p[i];
        c->n += take;
        p += take;
        len -= take;
        if (c->n < 128u) return;          // 还是没满，等下次
        sha512_block64(c, c->buf);
        c->n = 0;
    }
    // 2) 整块直接压缩（不经过缓冲）
    while (len >= 128u) {
        sha512_block64(c, p);
        p += 128u;
        len -= 128u;
    }
    // 3) 尾巴留在缓冲里
    for (uint32_t i = 0; i < len; i++) c->buf[i] = p[i];
    c->n = len;
}

void sha512_final64(Sha512Ctx64* c, uint8_t out[64]) {
    const uint64_t bits = c->bits;        // 先记下（下面 update 会改 bits）
    const uint8_t pad = 0x80;
    sha512_update64(c, &pad, 1);
    const uint8_t zero = 0;
    while (c->n != 112u) sha512_update64(c, &zero, 1);   // 112 = 128 - 16（长度字段 16 字节）
    uint8_t lenb[16];
    for (int i = 0; i < 8; i++) {
        lenb[i]     = 0;                                  // 高 64 位恒 0（消息 < 2^64 比特）
        lenb[8 + i] = (uint8_t)((bits >> (56 - 8 * i)) & 0xFFu);   // 低 64 位 = 比特数（大端）
    }
    sha512_update64(c, lenb, 16);
    for (int i = 0; i < 8; i++) {
        out[i * 8 + 0] = (uint8_t)(c->h[i] >> 56);
        out[i * 8 + 1] = (uint8_t)(c->h[i] >> 48);
        out[i * 8 + 2] = (uint8_t)(c->h[i] >> 40);
        out[i * 8 + 3] = (uint8_t)(c->h[i] >> 32);
        out[i * 8 + 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 8 + 5] = (uint8_t)(c->h[i] >> 16);
        out[i * 8 + 6] = (uint8_t)(c->h[i] >> 8);
        out[i * 8 + 7] = (uint8_t)(c->h[i]);
    }
}
