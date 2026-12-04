/* stb_image_impl.c - ★ v0.14.1：vendored stb_image 的**viewer 薄壳**（实现体已上移）
 *
 * 为什么改成薄壳（方案 §A1）：
 *   应用商店要给卡片画真图标，需要同一个解码器。实现体上移到 `user/lib/stb_image_impl64.c`
 *   （**唯一真源**），这里只做两件事：
 *     ① 用本进程的口径定下三/四个上限（arena / 文件 / 像素）；
 *     ② 把 `stbi64_*` 原语映射成 viewer 原有的 `vi_*` 接口（vi_img.h 一行没动）。
 *   ★ `build_viewer.sh` 的编译行**一个字节都不用改**：本文件仍是 viewer 侧唯一编译 stb_image
 *     的 TU（仍然按 `-msse -msse2 -w` 编），体积与行为都与 v0.14.0 逐字节等价 ——
 *     差别只有"函数体住在哪个文件"。
 *
 * 上限口径与 v0.10.5 完全相同（理由见 vi_img.h 的注释，这里不重复，只指向它）：
 *   arena = VI_ARENA_BYTES(32 MiB)：实测解 1600x1200 RGBA PNG 峰值 20.18 MiB；
 *   文件  = VI_MAX_FILE(4 MiB)；像素 = VI_MAX_PIXELS(2,500,000)。
 */
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "vimtu64.h"
#include "vi_img.h"

/* ① 上限：直接引用 vi_img.h 的宏（保持 32 MiB / 4 MiB / 250 万像素，不在这里另抄数字） */
#define STBI64_ARENA_BYTES  VI_ARENA_BYTES
#define STBI64_MAX_FILE     VI_MAX_FILE
#define STBI64_MAX_PIXELS   VI_MAX_PIXELS

/* ② 共享实现体（含竞技场 + stb_image 配置 + stbi64_decode） */
#include "../lib/stb_image_impl64.c"

/* ==================== ③ viewer 的对外壳（vi_img.h 的 7 个函数） ==================== */
int vi_arena_init(void) { return stbi64_arena_init(); }

void vi_arena_destroy(void) { stbi64_arena_destroy(); }

const unsigned char* vi_pixels(void) { return stbi64_pixels(); }
const char*          vi_err(void)    { return stbi64_err(); }

int vi_decode(const unsigned char* data, int len, int* out_w, int* out_h, int* out_comp) {
    /* 请求 3 通道（RGB）：viewer 的画布会自己补 alpha=0xFF，省 1/4 内存。 */
    return stbi64_decode(data, len, 3, out_w, out_h, out_comp);
}
