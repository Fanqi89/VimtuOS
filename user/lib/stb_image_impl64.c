/* stb_image_impl64.c - ★ v0.14.1：vendored stb_image 的**唯一实现体**（共享编译单元）
 *
 * 为什么从 user/viewer/stb_image_impl.c 搬到这里（方案 §A1）：
 *   解码器原来只有 /bin/viewer 一个用户。v0.14.1 起应用商店要给卡片画**真图标**，
 *   第二份拷贝是绝不允许的（两份 stb、两套上限、两次修 bug），所以实现体上移成这个
 *   **被两个薄壳 `#include` 的编译单元**：
 *     * `user/viewer/stb_image_impl.c`：arena 32 MiB / 文件 4 MiB / 250 万像素（原有口径，一行行为都不变）；
 *     * `user/store/st_img.c`         ：arena 512 KiB / 文件 1 MiB / 65536 像素（商店只解 ≤256×256 图标）。
 *   ★ 本文件**不是**独立 TU：它没有 include guard，靠上面的 `-D` 决定 arena 与上限，
 *     所以**必须**由薄壳 `#include`，不能加进任何 build 脚本的源文件列表。
 *
 * 为什么"移植"而不是"手搓"（v0.10.5 的原始决策，继续有效）：
 *   内核侧的 kernel/img64.cpp 有 PNG/BMP 的**纯整数**解码器，但它是 ring0 的、而且 JPEG
 *   明确未实现。用户态要三种格式（PNG/JPG/BMP），所以把单头文件库搬进来：
 *     * stb_image v2.32（public domain / MIT 双许可，见 third_party/stb/README.md）；
 *     * 只保留 PNG + JPEG + BMP 三个解码器（其余用 STBI_NO_* 编掉，省体积）；
 *     * 零 stdio（STBI_NO_STDIO）：文件由调用方读成内存，再 stbi_load_from_memory；
 *     * 零 math.h（STBI_NO_HDR + STBI_NO_LINEAR 之后 pow/ldexp 整段被编掉）。
 *
 * 为什么要自己实现分配器（不是"忘了用 malloc"）：
 *   user/lib/stdlib.c 的堆只有 4 KiB（V64_HEAP_BYTES），装不下任何一张真图。
 *   这里用 mmap(9) 拿 STBI64_ARENA_BYTES、16 字节对齐 bump 分配，STBI_FREE 是空操作。
 *   ★ viewer 是**一次性**进程（看完图退出，内核回收整片地址空间），所以不回收是正确的口径。
 *   ★ 商店是**常驻**进程，靠 stbi64_arena_reset()（只有它能调）在"整片用完"时重新开始，
 *     见 st_img.c 的缓存逐出策略；单个图标释放不存在（bump 分配器没有 free），这是如实的设计。
 *
 * 编译纪律（与 v0.10.5 相同）：
 *   * 上游代码用 `-w` 关掉风格告警（本仓库自己的文件仍然 -Wall -Wextra -Werror）；
 *   * viewer 侧 **-msse -msse2**（stb 里有 float 路径，例如 JPEG 的通用重采样），
 *     与 user/lib/font64.c（stb_truetype）同一条规矩；窗口壳 viewer.c 仍然 -mno-sse；
 *   * 商店侧同样按 SSE 编（实测结论见 user/store/build_store.sh 的编译行与交接单）。
 */
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "vimtu64.h"

/* ==================== ① 可被 -D 覆盖的三个上限 ==================== */
/* arena 字节数：viewer 32 MiB（实测：解 1600x1200 RGBA PNG 峰值 20.18 MiB）、
 * 商店 512 KiB（只解 ≤256×256 的图标，UI 侧目标区 40×40）。 */
#ifndef STBI64_ARENA_BYTES
#define STBI64_ARENA_BYTES (32u * 1024u * 1024u)
#endif
/* 输入文件上限：竞技场要同时装"压缩字节 + 解码峰值"，所以两边一起算。 */
#ifndef STBI64_MAX_FILE
#define STBI64_MAX_FILE (4u * 1024u * 1024u)
#endif
/* 解码后的像素上限（w*h）。viewer 2,500,000 px；商店 256*256 = 65,536 px。 */
#ifndef STBI64_MAX_PIXELS
#define STBI64_MAX_PIXELS (2500000u)
#endif

/* ==================== ② 竞技场（mmap + bump） ==================== */
/* 内核 mmap(9)：prot = 3（READ|WRITE）、flags = 0x22（MAP_PRIVATE|MAP_ANONYMOUS）。
 * 与 user/store/vs_io.c 的 vs_mmap 同一写法（那条路已经在上千次装包里跑过）。 */
static unsigned char* g_arena;
static unsigned int   g_arena_used;
static unsigned int   g_arena_cap;

int stbi64_arena_init(void) {
    if (g_arena) return 1;
    const long rc = __v64_syscall(9, 0, (long)STBI64_ARENA_BYTES, 3, 0x22, -1);
    if (rc < 0) return 0;
    g_arena = (unsigned char*)(unsigned long)rc;
    g_arena_used = 0;
    g_arena_cap = (unsigned int)STBI64_ARENA_BYTES;
    return 1;
}

void stbi64_arena_destroy(void) {
    /* 不做 munmap：viewer 进程马上就退出了，内核在 exit 时整片回收。故意留空并写明，
     * 免得以后有人以为"漏了"。 */
    g_arena = (unsigned char*)0;
    g_arena_used = 0;
    g_arena_cap = 0;
}

/* 把整片 arena 重新开始用（**只给商店**：清除图标缓存之后调）。
 * 为什么要它：bump 分配器没有 free，而商店是常驻进程 —— 缓存里的像素都在这片 arena 里，
 * 只清缓存表而不重置 used 就是内存泄漏（几页图标之后必然解不出图）。 */
void stbi64_arena_reset(void) {
    g_arena_used = 0;
}

unsigned long stbi64_arena_free(void) {
    if (!g_arena) return 0;
    if (g_arena_used >= g_arena_cap) return 0;
    return (unsigned long)(g_arena_cap - g_arena_used);
}

unsigned long stbi64_arena_bytes(void) { return (unsigned long)g_arena_cap; }

static void* stbi64_arena_alloc(unsigned long n) {
    if (!g_arena) return (void*)0;
    if (n == 0) n = 16;
    n = (n + 15u) & ~15u;                       /* 16 字节对齐（stb 里 float 数组要它） */
    if ((unsigned long)g_arena_used + n > (unsigned long)g_arena_cap) return (void*)0;
    void* p = g_arena + g_arena_used;
    g_arena_used += (unsigned int)n;
    return p;
}

/* STBI_REALLOC 只需要"变大的那段还能用"：bump 分配器里新块永远是新的，
 * 老内容原样拷过去即可。stb 只用它来按需放大 token 缓冲。 */
static void* stbi64_arena_realloc(void* p, unsigned long n) {
    if (!p) return stbi64_arena_alloc(n);
    if (!g_arena) return (void*)0;
    /* 老块多大？stb 没告诉我们 —— 但它的用法是"同一个缓冲变大"。
     * 保守做法：把**已用区从 p 起**的整段拷过去（p 之后只会是同一逻辑块的旧尾部或空闲，
     * 拷多不会越界：上限就是 g_arena_used）。*/
    const unsigned long have = (unsigned long)(g_arena + g_arena_used - (unsigned char*)p);
    void* q = stbi64_arena_alloc(n);
    if (!q) return (void*)0;
    const unsigned long cp = (n < have) ? n : have;
    memcpy(q, p, (size_t)cp);
    return q;
}

/* ==================== ③ stb_image 配置（唯一的实现点） ==================== */
#define STBI_NO_STDIO                    /* 文件由调用方读成内存 */
#define STBI_NO_HDR                      /* 不做 Radiance HDR（省体积 + 去掉 pow/ldexp） */
#define STBI_NO_LINEAR                   /* 不做 HDR->LDR 的线性转换（同上） */
#define STBI_NO_PSD
#define STBI_NO_TGA
#define STBI_NO_GIF
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_THREAD_LOCALS            /* 不假设 __thread 可用 */
#define STBI_NO_FAILURE_STRINGS          /* 失败原因用我们自己的静态串，见 stbi64_err */
#define STBI_NO_SIMD                     /* 不用 SSE intrinsic，走纯 C 路径（更可复现） */
#define STBI_ASSERT(x) ((void)0)         /* 环 3 里 assert 只能整进程死；解码失败走返回值 */
/* 分配全部指向竞技场（默认的 4 KiB 堆装不下任何真图）。 */
#define STBI_MALLOC(sz)            stbi64_arena_alloc((unsigned long)(sz))
#define STBI_REALLOC(p, sz)        stbi64_arena_realloc((p), (unsigned long)(sz))
#define STBI_FREE(p)               ((void)(p))
#define STBI_MEMCPY(d, s, n)       memcpy((d), (s), (size_t)(n))
#define STBI_MEMSET(d, c, n)       memset((d), (c), (size_t)(n))

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

/* ==================== ④ 对外壳（两个薄壳共用的原语） ==================== */
static const unsigned char* g_pixels;
static const char*          g_err = "";

const unsigned char* stbi64_pixels(void) { return g_pixels; }
const char*          stbi64_err(void)    { return g_err; }

/* 解一段内存里的图片（PNG / JPEG / BMP）。
 *   want_comp = 0 用图片自己的通道数；3 = 强制 RGB；4 = 强制 RGBA。
 * 返回 1 = 成功（out_w/out_h/out_comp 有值）；0 = 失败，原因见 stbi64_err()。 */
int stbi64_decode(const unsigned char* data, int len, int want_comp,
                  int* out_w, int* out_h, int* out_comp) {
    g_pixels = (const unsigned char*)0;
    g_err = "";
    if (!data || len <= 0) { g_err = "no-data"; return 0; }
    if (!g_arena) { g_err = "no-arena"; return 0; }
    if ((unsigned)len > (unsigned)STBI64_MAX_FILE) { g_err = "file-too-big"; return 0; }

    int w = 0, h = 0, comp = 0;
    /* 先只读文件头拿尺寸：这样超大图可以在**解码前**就拒绝（否则竞技场先被撑爆）。 */
    if (!stbi_info_from_memory(data, len, &w, &h, &comp)) {
        g_err = stbi_failure_reason();
        if (!g_err || !g_err[0]) g_err = "probe";
        return 0;
    }
    if (w <= 0 || h <= 0) { g_err = "bad-size"; return 0; }
    if ((unsigned long)w * (unsigned long)h > (unsigned long)STBI64_MAX_PIXELS) {
        g_err = "too-many-pixels";
        return 0;
    }

    unsigned char* px = stbi_load_from_memory(data, len, &w, &h, &comp, want_comp);
    if (!px) {
        g_err = stbi_failure_reason();
        if (!g_err || !g_err[0]) g_err = "decode";
        return 0;
    }
    g_pixels = px;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    if (out_comp) *out_comp = (want_comp > 0) ? want_comp : comp;
    return 1;
}
