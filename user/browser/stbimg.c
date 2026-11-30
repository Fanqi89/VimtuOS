/* user/browser/stbimg.c - image/png / image/jpeg / image/gif 内容处理器（stb_image）
 *
 * 为什么自己写一个 handler（而不接 libpng/libjpeg）：
 *   NetSurf 的 png.c / jpeg.c 绑死 libpng/libjpeg 的 API，仓库里没有这两个库；
 *   而 third_party/stb/stb_image.h 已经是**单头文件**实现，PNG/JPEG/GIF/BMP 全覆盖。
 *   现场（v0.12.15）：真实页面（bing）整页是"深底 + 一根白条"，因为图片全解不出来
 *   —— 无图模式下 bing 自己会叠一层半透明遮罩（rgba(0,0,0,.86)），文字对白底变成 36 灰，
 *   看着就是"页面没渲染"。所以图片解码不是锦上添花，是真实网页能不能看的前置条件。
 *
 * 与 NetSurf 的契约（照 content/handlers/image/bmp.c 的口径，不自己发明）：
 *   create -> data_complete 里解码 + 建 bitmap -> content_set_ready/done
 *   redraw -> ctx->plot->bitmap(...)，repeat 位映射成 BITMAPF_REPEAT_X/Y
 *   像素布局：解码给 RGBA（R8G8B8A8），再用 bitmap_format_to_client() 转成前端声明的
 *   B8G8R8A8（vimtu_bitmap.c 的口径），贴图侧就不用再判格式。
 *
 * 判据：每张图一条 [IMG64] 行（w/h/comp/bytes/ok）—— "有没有图"这件事必须能在串口上看见。
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_HDR
#define STBI_NO_LINEAR
/* ★ 本工具链是 freestanding 的，没有 emmintrin.h：必须关掉 stb 的 SSE2 快路径
 *   （否则 fatal error: emmintrin.h file not found）。纯 C 路径结果相同，只是慢一点。 */
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#include "../../third_party/stb/stb_image.h"

/* utils/errors.h 必须先来：netsurf 系列头里用了 nserror 却不自带它 */
#include "utils/errors.h"
#include "utils/log.h"
#include "utils/utils.h"
#include "netsurf/bitmap.h"
#include "netsurf/content.h"
#include "netsurf/plotters.h"
#include "content/llcache.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/bitmap.h"
#include "desktop/gui_internal.h"

/* 单张图的像素上限：2000x2000。再大就跳过（日志如实说 skipped）——
 * 浏览器进程的堆只有几十 MB，一张 6000x4000 的照片会把 malloc 打穿。 */
#define STBIMG_MAX_PIXELS (4 * 1000 * 1000)

/* ★ 本前端的判据一律直写 fd 1：NetSurf 的 NSLOG 在这套 GUI 表下不落串口
 *   （实测串口里 'vimtu:' 前缀计数 = 0），所以"解码成功/失败"必须自己写。 */
static void stbimg_say(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        ssize_t w = write(1, buf, (size_t)((n > (int)sizeof(buf) - 2) ? (int)sizeof(buf) - 2 : n));
        (void)w;
    }
}

typedef struct stbimg_content {
    struct content base;
    struct bitmap *bitmap;
    int w;
    int h;
} stbimg_content;

static void stbimg_destroy(struct content *c);

static nserror stbimg_create(const struct content_handler *handler,
                             lwc_string *imime_type,
                             const struct http_parameter *params,
                             llcache_handle *llcache,
                             const char *fallback_charset,
                             bool quirks,
                             struct content **c)
{
    stbimg_content *img;
    nserror error;

    img = calloc(1, sizeof(stbimg_content));
    if (img == NULL) {
        return NSERROR_NOMEM;
    }
    error = content__init(&img->base, handler, imime_type, params,
                          llcache, fallback_charset, quirks);
    if (error != NSERROR_OK) {
        free(img);
        return error;
    }
    *c = (struct content *)img;
    return NSERROR_OK;
}

/* 解码：data_complete 时一次做完（stb 没有流式接口，图片也不大） */
static bool stbimg_convert(struct content *c)
{
    stbimg_content *img = (stbimg_content *)c;
    const uint8_t *data;
    size_t size = 0;
    int w = 0;
    int h = 0;
    int comp = 0;
    stbi_uc *px;
    unsigned char *buf;
    size_t stride;
    int y;

    data = content__get_source_data(c, &size);
    if (data == NULL || size == 0) {
        content_broadcast_error(c, NSERROR_UNKNOWN, "image: empty body");
        return false;
    }

    stbimg_say("[IMG64] decode begin bytes=%u\n", (unsigned)size);
    px = stbi_load_from_memory((const stbi_uc *)data, (int)size, &w, &h, &comp, 4);
    if (px == NULL) {
        stbimg_say("[IMG64] decode FAILED bytes=%u\n", (unsigned)size);
        NSLOG(netsurf, INFO, "stbimg: decode FAILED bytes=%zu", size);
        content_broadcast_error(c, NSERROR_UNKNOWN, "image: unsupported or corrupt");
        return false;
    }
    if (w <= 0 || h <= 0 || (int64_t)w * (int64_t)h > STBIMG_MAX_PIXELS) {
        stbimg_say("[IMG64] skip too big %dx%d\n", w, h);
        NSLOG(netsurf, INFO, "stbimg: skip too big %dx%d", w, h);
        stbi_image_free(px);
        content_broadcast_error(c, NSERROR_UNKNOWN, "image: too big");
        return false;
    }

    img->bitmap = guit->bitmap->create(w, h, BITMAP_CLEAR);
    if (img->bitmap == NULL) {
        stbi_image_free(px);
        content_broadcast_error(c, NSERROR_NOMEM, NULL);
        return false;
    }
    buf = guit->bitmap->get_buffer(img->bitmap);
    stride = guit->bitmap->get_rowstride(img->bitmap);
    if (buf == NULL || stride < (size_t)w * 4u) {
        stbi_image_free(px);
        content_broadcast_error(c, NSERROR_UNKNOWN, "image: no pixel buffer");
        return false;
    }
    for (y = 0; y < h; y++) {
        memcpy(buf + (size_t)y * stride, px + (size_t)y * (size_t)w * 4u, (size_t)w * 4u);
    }
    stbi_image_free(px);

    /* 解码给的是 RGBA：交给核心转成前端声明的 B8G8R8A8（唯一一处格式换算） */
    bitmap_format_to_client(img->bitmap, &(bitmap_fmt_t){ .layout = BITMAP_LAYOUT_R8G8B8A8 });
    guit->bitmap->modified(img->bitmap);
    if (comp == 3) {
        guit->bitmap->set_opaque(img->bitmap, true);   /* 没有 alpha 通道：贴图可用不透明路径 */
    }

    img->w = w;
    img->h = h;
    c->width = w;
    c->height = h;
    c->size += (size_t)w * (size_t)h * 4u + 64u;

    /* ★ 判据：一行一图。没有这行，"页面看不到图"就分不清是"没取到"还是"没解码"。 */
    stbimg_say("[IMG64] ok %dx%d comp=%d bytes=%u\n", w, h, comp, (unsigned)size);
    NSLOG(netsurf, INFO, "stbimg: ok %dx%d comp=%d bytes=%zu", w, h, comp, size);

    content_set_ready(c);
    content_set_done(c);
    content_set_status(c, "");
    return true;
}

static bool stbimg_redraw(struct content *c, struct content_redraw_data *data,
                          const struct rect *clip, const struct redraw_context *ctx)
{
    stbimg_content *img = (stbimg_content *)c;
    bitmap_flags_t flags = BITMAPF_NONE;

    if (img->bitmap == NULL) {
        return false;
    }
    if (data->repeat_x) {
        flags |= BITMAPF_REPEAT_X;
    }
    if (data->repeat_y) {
        flags |= BITMAPF_REPEAT_Y;
    }
    return (ctx->plot->bitmap(ctx, img->bitmap, data->x, data->y,
                              data->width, data->height,
                              data->background_colour, flags) == NSERROR_OK);
}

static void stbimg_destroy(struct content *c)
{
    stbimg_content *img = (stbimg_content *)c;

    if (img->bitmap != NULL) {
        guit->bitmap->destroy(img->bitmap);
        img->bitmap = NULL;
    }
}

static nserror stbimg_clone(const struct content *old, struct content **newc)
{
    stbimg_content *img;
    nserror error;

    img = calloc(1, sizeof(stbimg_content));
    if (img == NULL) {
        return NSERROR_NOMEM;
    }
    error = content__clone(old, &img->base);
    if (error != NSERROR_OK) {
        content_destroy(&img->base);
        return error;
    }
    if (old->status == CONTENT_STATUS_READY || old->status == CONTENT_STATUS_DONE) {
        if (!stbimg_convert(&img->base)) {
            content_destroy(&img->base);
            return NSERROR_CLONE_FAILED;
        }
    }
    *newc = (struct content *)img;
    return NSERROR_OK;
}

static void *stbimg_get_internal(const struct content *c, void *context)
{
    stbimg_content *img = (stbimg_content *)c;

    (void)context;
    return img->bitmap;
}

static content_type stbimg_content_type(void)
{
    return CONTENT_IMAGE;
}

static bool stbimg_is_opaque(struct content *c)
{
    stbimg_content *img = (stbimg_content *)c;

    if (img->bitmap != NULL) {
        return guit->bitmap->get_opaque(img->bitmap);
    }
    return false;
}

static const content_handler stbimg_content_handler = {
    .create = stbimg_create,
    .data_complete = stbimg_convert,
    .destroy = stbimg_destroy,
    .redraw = stbimg_redraw,
    .clone = stbimg_clone,
    .get_internal = stbimg_get_internal,
    .type = stbimg_content_type,
    .is_opaque = stbimg_is_opaque,
    .no_share = false,
};

/* 注意：**不要**把 image/bmp 列进来 —— bmp.c 已经注册过，
 * 重复注册会让本函数的循环在第一个元素就失败返回，后面几个 mime 全部注册不上。 */
static const char *stbimg_types[] = {
    "image/png",
    "image/x-png",
    "image/jpeg",
    "image/jpg",
    "image/pjpeg",
    "image/gif",
};

CONTENT_FACTORY_REGISTER_TYPES(nsstb, stbimg_types, stbimg_content_handler)
