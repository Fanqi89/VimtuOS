/* wl.c - ★ A5：Wayland 基础骨架的用户态包装（int 0x80 自有 ABI 号 15..21）
 *
 * 只做三件事：按 ABI 摆寄存器、把 64 位返回值截成 int、把 damage 的 5 个分量打包成 2 个寄存器。
 * **不发明任何语义**（语义/错误码的唯一定义点是 kernel/wl64.h；这里与 user/lib/wl.h 的头注释一一对应）。 */
#include "wl.h"
#include "vimtu64.h"

/* 打包：(x, y) -> x | y<<32；(w, h) -> w | h<<32（内核按有符号 32 位解释两个半区，与 kernel/wl64.h 一致） */
static long pack2(int lo, int hi) {
    return (long)((unsigned)lo | ((unsigned long)(unsigned)hi << 32));
}

int wl_surface_create(int w, int h, int format) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_CREATE, (long)w, (long)h, (long)format, 0);
}

int wl_surface_attach(int surf, int shm_id, int offset) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_ATTACH, (long)surf, (long)shm_id, (long)offset, 0);
}

int wl_surface_damage(int surf, int x, int y, int w, int h) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_DAMAGE, (long)surf, pack2(x, y), pack2(w, h), 0);
}

int wl_surface_commit(int surf) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_COMMIT, (long)surf, 0, 0, 0);
}

int wl_surface_destroy(int surf) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_DESTROY, (long)surf, 0, 0, 0);
}

int wl_seat_get(void) {
    return (int)__v64_int80(V64_NR_WL_SEAT_GET, 0, 0, 0, 0);
}

int wl_display_dispatch(unsigned timeout_ms, struct Wl64SeatEvent* out, unsigned max) {
    return (int)__v64_int80(V64_NR_WL_DISPATCH, (long)timeout_ms, (long)(unsigned long)out, (long)max, 0);
}

/* ★ v0.11.1：把 surface 声明成窗口（装饰归合成器画）。title 可为 0 = 保留原标题。 */
int wl_surface_set_decor(int surf, unsigned flags, const char* title) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_DECOR, (long)surf, (long)flags,
                            (long)(unsigned long)title, 0);
}

/* ★ v0.11.2：窗口控制（close / collapse / maximize）与标题读回 */
int wl_surface_ctl(int surf, int action) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_CTL, (long)surf, (long)action, 0, 0);
}
int wl_surface_title(int surf, char* out, unsigned cap) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_TITLE, (long)surf, (long)(unsigned long)out, (long)cap, 0);
}

/* ★ v0.14.1（B6/B7）：ring3 自己改窗口尺寸（号 35）。语义/错误码见 user/lib/wl.h 的
 *   V64_NR_WL_SURFACE_RESIZE 段；内核侧落点 wl64_surface_resize64。 */
int wl_surface_resize(int surf, int w, int h) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_RESIZE, (long)surf, (long)w, (long)h, 0);
}

/* ★ v0.11.4：标题覆盖率位图（内核光栅化，中文靠它）/ 应用身份 / 应用图标。
 *   为什么要走内核：/lib/wm.elf 的装载窗口只有 64 KiB，装不下 stb_truetype ——
 *   客户端与合成器都不该自己带字体/图标解码器，内核是唯一来源（与装饰单一真源同一思路）。 */
int wl_surface_title_alpha(int surf, unsigned char* out, unsigned cap) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_TITLE_ALPHA, (long)surf,
                            (long)(unsigned long)out, (long)cap, 0);
}
int wl_surface_set_app(int surf, const char* name) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_SET_APP, (long)surf,
                            (long)(unsigned long)name, 0, 0);
}
int wl_surface_app_icon(int surf, unsigned char* out, unsigned cap) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_APP_ICON, (long)surf,
                            (long)(unsigned long)out, (long)cap, 0);
}

/* ★ v0.12.14：把 req 整个交给内核（内核自己逐字节取并验证，这里只传指针）。 */
int wl_text_raster(struct v64_text_req* req) {
    return (int)__v64_int80(V64_NR_TEXT_RASTER, (long)(unsigned long)req, 0, 0, 0);
}

/* ★ 第三十一批：36 = wl_surface_geom(surf, out[4]) —— 读自己窗口的装饰框矩形 (x,y,w,h)（4×int32，16 B） */
int wl_surface_geom(int surf, int* out_xywh) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_GEOM, (long)surf, (long)(unsigned long)out_xywh, 0, 0);
}

/* ★ 第三十四批（explorer 跨窗口接口批）：27 = wl_surface_move(surf, x, y)（xy = x | y<<32，与内核同一打包） */
int wl_surface_move(int surf, int x, int y) {
    return (int)__v64_int80(V64_NR_WL_SURFACE_MOVE, (long)surf, pack2(x, y), 0, 0);
}
