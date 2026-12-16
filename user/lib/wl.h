/* wl.h - ★ A5：Wayland 基础骨架的**用户态包装**（Vimtu64 用户态 C 运行时）
 *
 * 与内核侧 kernel/wl64.h 是同一份约定（调用号/结构布局/错误码/语义），本文件只是把它包成 C。
 * 用户程序写的是 Wayland 术语（surface / buffer / damage / commit / seat / dispatch），
 * 底下走的是 int 0x80 自有 ABI 的 15..21 号（**不是** Unix domain socket + wl_display 协议）。
 *
 *   int wl_surface_create(int w, int h, int format);              -> surface id (>=1) / 负错误码
 *   int wl_surface_attach(int surf, int shm_id, int offset);      -> 0 / 负错误码
 *   int wl_surface_damage(int surf, int x, int y, int w, int h);  -> 0 / 负错误码（内部打包成两个寄存器）
 *   int wl_surface_commit(int surf);                              -> 0 / 负错误码（入提交队列）
 *   int wl_surface_destroy(int surf);                             -> 0 / 负错误码
 *   int wl_seat_get(void);                                        -> seat id (>=1) / 负错误码
 *   int wl_display_dispatch(unsigned timeout_ms, struct Wl64SeatEvent* out, unsigned max);
 *         -> 本次投递的 seat 事件条数（>=0）/ 负错误码；同一轮里内核把提交队列合成上屏
 *   int wl_surface_resize(int surf, int w, int h);                -> 0 / 负错误码（★ v0.14.1：号 35，
 *         改 surface 尺寸；成功后内核投一条 ev.type = V64_WL_EV_RESIZE（x=w、y=h））
 *
 * 语义要点（详细版在 kernel/wl64.h 的注释里，这里是用户侧要记住的部分）：
 *   * **未提交不显示**：往共享缓冲里写、却不 commit，屏幕上不会有任何变化；
 *   * commit 之后要**调一次 wl_display_dispatch**（哪怕 timeout_ms=0）才会真的合成上屏；
 *   * **damage 为空 = 整面**；两次 damage 之间并成包围盒；框外的屏幕像素不动；
 *   * 一个 surface 同时只 attach 一块缓冲；换缓冲/销毁时内核会还给 shm 对象一个引用，
 *     所以"提交（+ dispatch）返回之后，那块缓冲就可以重画了"——可以 ping-pong 两块缓冲；
 *   * seat 事件 = input_poll 的 40 字节事件 + surf/sx/sy/inside（见下面结构体）。 */
#ifndef VIMTU64_WL_H
#define VIMTU64_WL_H

#include <stdint.h>
#include "vimtu64.h"

/* ---------------- 自有 ABI 号段（★ A5：15..21；内核侧定义见 kernel/wl64.h） ---------------- */
#define V64_NR_WL_SURFACE_CREATE  15
#define V64_NR_WL_SURFACE_ATTACH  16
#define V64_NR_WL_SURFACE_DAMAGE  17
#define V64_NR_WL_SURFACE_COMMIT  18
#define V64_NR_WL_SURFACE_DESTROY 19
#define V64_NR_WL_SEAT_GET        20
#define V64_NR_WL_DISPATCH        21
/* ★ v0.11.1（第二步 wl_surface → Window）：28 = wl_surface_set_decor(surf, flags, title)
 *   语义见 kernel/wl64.h 的 WL64_ABI_SURFACE_DECOR64 段：flags bit0 = 1 -> 这条 surface 是
 *   "窗口"，标题栏（含三按钮）/ 圆角 / 1px 玻璃边框 / 阴影全部由**合成器**画，
 *   客户端只画客户区内容（顶部 WL64_DECOR_H64 = 25 行归合成器）。 */
#define V64_NR_WL_SURFACE_DECOR   28
#define V64_WL_DECOR_WINDOW       0x1u
/* ★ v0.11.2：30 = wl_surface_ctl(surf, action) —— 标题栏三按钮的真实语义（close / collapse / maximize）。
 *   窗口状态由**内核**持有（两条合成路共用），合成器从 23 号导出的 flags 位读：
 *     V64_WM_DECOR / V64_WM_COLLAPSED / V64_WM_MAXED（见 user/lib/wmabi.h）。
 *   close 还会给拥有者投一条 type=V64_WL_EV_CLOSE 的事件（客户端据此关窗）。 */
#define V64_NR_WL_SURFACE_CTL     30
#define V64_NR_WL_SURFACE_TITLE   29
#define V64_WL_CTL_CLOSE          1
#define V64_WL_CTL_COLLAPSE       2
#define V64_WL_CTL_MAX            3
#define V64_WL_CTL_MIN2DOCK       4   /* ★ v0.11.3：最小化收容到 Dock（整窗从屏幕摘掉） */
#define V64_WL_CTL_RESTORE        5   /* ★ v0.11.3：从 Dock 恢复（几何逐像素还原） */
/* ★ 第三十四批（explorer 跨窗口接口批）：27 = wl_surface_move(surf, x, y) —— 客户端自己摆位置
 *   （幽灵残影跟指针用；内核 wl64_surface_move64 按 x|y<<32 打包；wm 不会把它挪回）。
 *   权限：拥有者进程 或 注册合成器。返回 0 / -1 EPERM / -3 ENOENT（wl.h 错误码口径）。 */
#define V64_NR_WL_SURFACE_MOVE    27
int wl_surface_move(int surf, int x, int y);
#define V64_WL_EV_CLOSE           7u
/* ★ v0.14.1（B6）：8 = resize —— surface 尺寸被改过（客户端自己调 35 号 wl_surface_resize）。
 *   复用 40 B 事件结构（不扩结构）：ev.x = **新宽**、ev.y = **新高**（这条事件的 x/y 是尺寸，
 *   不是屏幕坐标 —— 内核 dispatch 也不会拿它做命中测试），其余字段 0，t_ms = 当前 tick。
 *   客户端拿到它就该按新尺寸重建/重画画布（内核已经改完 s->w/h，缓冲不够时 35 号会返回 -6）。 */
#define V64_WL_EV_RESIZE          8u
/* ★ 第三十四批（explorer 跨窗口接口批）：9 = volume —— 卷/盘符表可能变了（USB 热插拔重扫后的广播）。
 * 只判 ev.type（控制类事件 surf 恒 0）；ev.code = 0 attach / 1 detach / 2 其它重扫；ev.x = 0（盘符未知，自己拉 ABI 55）。 */
#define V64_WL_EV_VOLUME          9u
/* ★ v0.11.4：31/32/33 —— 让"中文标题"和"应用图标"成为内核能力，而不是合成器自己的能力。
 *   为什么：/lib/wm.elf 的 ELF64 装载窗口只有 64 KiB（装不下 stb_truetype），v0.11.3 只能内置
 *   一张构建期预光栅化的 ASCII 字模 -> 中文标题在 wm 路下画不出来。这里改成向内核要字形/图标：
 *     31 wl_surface_title_alpha(surf, out, cap)  -> (宽<<16)|高
 *        把标题文字用**内核自己的字形缓存**光栅化成 8-bit 覆盖率（stride = 宽，左上角 = em 框顶）。
 *        cap 必须 >= 320*24 = 7680 B。中文/标点只要字体面里有就画得出。
 *     32 wl_surface_set_app(surf, name)          -> 0
 *        声明应用身份（UTF-8 名字，如 "image-viewer"），内核换成图标包 kind：标题栏图标 +
 *        Dock 运行项图标 + 33 号导出的 RGBA 都用它。名字 0 = 清掉。 */
#define V64_NR_WL_SURFACE_TITLE_ALPHA 31
#define V64_NR_WL_SURFACE_SET_APP     32
#define V64_NR_WL_SURFACE_APP_ICON    33
#define V64_WL_TITLE_BMP_W   320      /* 标题覆盖率位图上限宽（px） */
#define V64_WL_TITLE_BMP_H   24       /* 标题覆盖率位图高（px） */
#define V64_WL_APP_ICON_PX   16       /* 标题栏/Dock 图标边长（px） */
/* ★ v0.12.14：34 = text_raster(req) —— ring3 借内核字形（浏览器中文就靠它）
 *   为什么要这个号：浏览器的字形来源是构建期预烘的 ASCII 4-bit 字模（wm_ttf.h），
 *   非 ASCII 只能画短横 -> 中文页面整页都是横线。内核本来就是唯一字形来源（四面查询链 +
 *   字形缓存 + stem/gamma），借给 ring3 即可画真汉字，而且拿到的是 8-bit 覆盖率。
 *   几何与内核 font_raster_text64 逐式相同：左上角 = em 框顶端、只写覆盖率、不写屏幕。
 *   返回：实际宽度（0..out_w）；-2 指针/几何越界，-5 参数非法 */
#define V64_NR_TEXT_RASTER   34
#define V64_TEXT_IN_MAX      192      /* 单次光栅化的 UTF-8 上限（字节） */
struct v64_text_req {
    unsigned long long out_ptr;  /* 覆盖率缓冲（8-bit/px，stride*out_h 字节） */
    long stride;                 /* 每行字节（>= out_w） */
    long out_w, out_h;           /* 几何（1..512 / 1..48） */
    long in_len;                 /* in[] 里的 UTF-8 字节数（0..191） */
    long flags;                  /* 保留，必须 0 */
    char in[V64_TEXT_IN_MAX];
};
/* ★ v0.14.1（B6/B7）：35 = wl_surface_resize(surf, w, h) —— ring3 自己改窗口尺寸。
 *   为什么由客户端调：ring3 窗口的"窗口尺寸"就是 surface 尺寸（内核 Window 的八向缩放是另一条路）。
 *   返回：0 = 已改（尺寸没变也是 0，幂等、不投事件）；-4 = 参数非法（w/h=0 或 w*h > V64_WL_MAX_PIXELS）；
 *   -6 = 缓冲不够（w*h*4 > 该 surface 当前 shm 可用字节，**绝不越界**）；-3 = 没有这个 surface；
 *   -1 = 不是自己的 surface（也不是注册合成器）。
 *   成功后内核会给拥有者投一条 ev.type == V64_WL_EV_RESIZE 的事件（x=新 w、y=新 h）。 */
#define V64_NR_WL_SURFACE_RESIZE  35
/* ★ 第三十一批：36 = wl_surface_geom(surf, out[4]) —— ring3 读**自己窗口的装饰框矩形** (x,y,w,h)。
 *   out = int32[4]（16 B）；返回 0 / -1 EPERM / -2 EFAULT / -3 ENOENT。只读、零副作用、不打点。
 *   语义与 kernel/wl64.h 的 WL64_ABI_SURFACE_GEOM64 段逐条一致（正常 = (x,y,w,h)；折叠 h=25；最大化 = 屏）。 */
#define V64_NR_WL_SURFACE_GEOM    36


/* 错误码（与 kernel/wl64.h 的 WL64_* 逐值一致） */
#define V64_WL_EPERM    (-1)   /* 没有进程上下文 / surface 不属于本进程 */
#define V64_WL_EFAULT   (-2)   /* 用户指针非法 */
#define V64_WL_ENOENT   (-3)   /* 没有这个 surface / shm 对象 / 句柄 */
#define V64_WL_EINVAL   (-4)   /* 参数非法（尺寸/格式/offset/越界/max 超上限） */
#define V64_WL_ENODEV   (-5)   /* 没有可用的显示（fb 未初始化 / 面板放不下） */
#define V64_WL_ENOSPC   (-6)   /* surface 表满 / 引用计数 */

/* 像素格式（与 A1 的 Fb64Info.format 同一口径）：0 = XRGB8888 */
#define V64_WL_FORMAT_XRGB8888  0

/* 上限（与内核常量一致；超了内核用错误码拒绝，用户侧提前判更省事） */
/* ★ v0.14.1（B7）：16384 -> **1,048,576**（= 4 MiB 缓冲 / 4 字节，与 kernel/wl64.h 的
 *   WL64_MAX_PIXELS64 同一个数）。旧值 16384（64 KiB）从 v0.5.0 起就与内核不一致 ——
 *   那时候内核已经是 524288，这条注释一直写着"64 KiB"，口径漂移了整整两个版本。 */
#define V64_WL_MAX_PIXELS   1048576u
#define V64_WL_MAX_EVENTS   32u      /* 一次 dispatch 最多取多少条 seat 事件 */

/* ---------------- seat 事件（ABI：64 字节 POD，与内核 Wl64SeatEvent 逐字节一致）----------------
 * 前 40 字节就是 input_poll 的 struct Ev64Event（见 vimtu64.h），所以 ev 字段可以直接当事件用。 */
struct Wl64SeatEvent {
    struct Ev64Event ev;   /* +0  输入事件本体（type/code/x/y/dx/dy/buttons/mods/t_ms） */
    uint32_t seat;         /* +40 座位 id（wl_seat_get 的返回值） */
    uint32_t surf;         /* +44 路由到的 surface id；0 = 没有（指针不在自己任何 surface 上） */
    int32_t  sx;           /* +48 surface 局部坐标 x；inside=0 或键盘事件 = -1 */
    int32_t  sy;           /* +52 surface 局部坐标 y */
    uint32_t inside;       /* +56 1 = 事件坐标落在该 surface 矩形内（键盘事件恒 1） */
    uint32_t pad;          /* +60 对齐填充 */
};
#define V64_WL_SEAT_EVENT_SIZE 64

int wl_surface_create(int w, int h, int format);
int wl_surface_attach(int surf, int shm_id, int offset);
int wl_surface_damage(int surf, int x, int y, int w, int h);
int wl_surface_commit(int surf);
int wl_surface_destroy(int surf);
int wl_seat_get(void);
int wl_display_dispatch(unsigned timeout_ms, struct Wl64SeatEvent* out, unsigned max);
int wl_surface_set_decor(int surf, unsigned flags, const char* title);   /* ★ v0.11.1：28 */
int wl_surface_ctl(int surf, int action);                                /* ★ v0.11.2：30 */
int wl_surface_title(int surf, char* out, unsigned cap);                 /* ★ v0.11.2：29 */
int wl_surface_resize(int surf, int w, int h);                           /* ★ v0.14.1：35 */
int wl_surface_geom(int surf, int* out_xywh);                           /* ★ 第三十一批：36（读装饰框矩形） */

/* ★ v0.11.4：标题覆盖率位图 / 应用身份 / 应用图标（语义见上面 V64_NR_WL_SURFACE_TITLE_ALPHA 段） */
int wl_surface_title_alpha(int surf, unsigned char* out, unsigned cap);   /* 31；返回 (w<<16)|h */
int wl_surface_set_app(int surf, const char* name);                       /* 32；0 = 成功 */
int wl_surface_app_icon(int surf, unsigned char* out, unsigned cap);      /* 33；返回 kind 或 -1 */


/* ★ v0.12.14：34 —— 把一段 UTF-8 光栅化成 8-bit 覆盖率（与内核同一份字形，汉字自动有） */
int wl_text_raster(struct v64_text_req* req);

#endif /* VIMTU64_WL_H */
