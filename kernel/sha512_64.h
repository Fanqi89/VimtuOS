// sha512_64.h - SHA-512 核心 + crypt(3) 的 `$6$`（sha512crypt）变体
//
// 设计口径：
//   * freestanding：只用 <stdint.h> 的定宽整型，无 libc（不 memset/memcpy/malloc）、
//     无堆、无 SSE、无异常/RTTI —— 上下文是 POD，可放栈上。
//   * 与 glibc 的 crypt/sha512-crypt.c **逐字节一致**（B7 批：/etc/shadow 要能被
//     Linux 的 su/login/PAM 校验；也用 `openssl passwd -6` / perl crypt 做过对拍）。
//   * 本文件只放声明与编译期常量；K 表等实现细节留在 .cpp 里，避免"头文件里的
//     static 常量在某个 TU 里没被引用"引出 -Wunused 噪音。
//
// 谁会用：kernel/userdb64.cpp（/etc/shadow 的 $6$ 字段）、locklogin64、安装向导。
#ifndef SHA512_64_H
#define SHA512_64_H

#include <stdint.h>

// ==================== SHA-512 原始摘要（64 字节，大端输出）====================
// 状态：8 个 64 位字 + 已处理的比特数 + 128 字节块缓冲 + 缓冲内字节数。
// 128 字节缓冲是为了让 update() 只做一次整块拷贝（省掉跨块逐字节搬运）。
struct Sha512Ctx64 {
    uint64_t h[8];
    uint64_t bits;
    uint8_t  buf[128];
    uint32_t n;
};

void sha512_init64(Sha512Ctx64* c);
void sha512_update64(Sha512Ctx64* c, const void* data, uint32_t len);
void sha512_final64(Sha512Ctx64* c, uint8_t out[64]);

// ==================== $6$（sha512crypt）====================
#define CRYPT_SHA512_SALT_MAX        16          // glibc 的盐上限（超出截断）
#define CRYPT_SHA512_HASH_CHARS      86          // base64 变体编码后的定长
#define CRYPT_SHA512_ROUNDS_DEFAULT  5000u       // 不写 rounds= 时的轮数
#define CRYPT_SHA512_ROUNDS_MIN      1000u       // glibc 的上下限（超出钳制，不报错）
#define CRYPT_SHA512_ROUNDS_MAX      999999999u

// 生成完整 crypt 串：$6$<salt>$<86 字符 hash>
//   salt 由调用方给（1..16 字符，字符集 [./0-9A-Za-z]）；salt 为空/含非法字符 → -1
//   （**不自己造随机数**，随机由调用方负责）
//   不写 rounds= 前缀（与 `openssl passwd -6` 一致，即 5000 轮）。
// 返回：写入的字符数（不含 NUL）；失败 -1（参数非法或 cap 不够）
int crypt_sha512_64(const char* password, const char* salt, char* out, int cap);

// 同上，但显式指定轮数，**总是**输出 $6$rounds=N$<salt>$<hash>
// （glibc 对"显式给了 rounds="的串即使 N==5000 也保留前缀；perl/libxcrypt 同样如此）。
// 用于 /etc/shadow 里已有的 rounds= 行、以及给测试/基准用。
int crypt_sha512_rounds64(const char* password, const char* salt, uint32_t rounds,
                          char* out, int cap);

// 校验：stored 形如 $6$<salt>$<hash> 或 $6$rounds=N$<salt>$<hash>
// 返回：1 = 匹配，0 = 不匹配，-1 = stored 格式不支持（不是 $6$、字段非法、hash 不是 86 字符）
int crypt_sha512_verify64(const char* password, const char* stored);

#endif // SHA512_64_H
