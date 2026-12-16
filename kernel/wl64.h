// wl64.h - ★ A5：Wayland 基础骨架（surface / buffer / commit / seat / 合成器）
//
// ============================ 这是什么、不是什么 ============================
// 这是**按 Wayland 术语设计的最小内核接口 + 一个最小合成器**，目的是给"移植真 Wayland"
// 打地基：客户端在**用户态**画进共享缓冲（A5 前置的 shm_create(13)/shm_map(14)）→
// `wl_surface_commit` 提交 → 内核合成器把已提交的 surface 画进后备缓冲并**真的上屏**
// （fb_user_flip64，见下面"上屏路径"）→ 客户端用 `wl_display_dispatch` 收 seat 事件
// （复用 A5 前置 input_poll(12) 的 40 B 事件 + 路由语义）。
//
// **不是**真 Wayland（逐条差距见 docs/应用层与系统调用说明.md 文末"Wayland 基础骨架（A5）"节）：
//   * 没有 Unix domain socket、没有 `wl_display` 协议编解码 —— 调用走 int 0x80 自有号段；
//   * 没有 memfd/wl_shm 池、没有 wl_buffer 对象与 release 事件 —— 缓冲 = shm_create(13) 的对象；
//   * 没有 wl_surface 状态机（attach/damage/commit 之外的状态、帧回调、subsurface、输入区域）；
//   * 没有 DRM/KMS 原子提交、没有 epoll 事件循环、没有客户端库 libwayland-client；
//   * surface 的**位置/尺寸/层级由这个最小组合器定**（默认面板 + 槽位 + id 升序 z 序；
//     ★ W3 第二批起，拥有者或注册合成器可以用 27 号 wl_surface_move 改屏幕位置 = 窗口拖动），
//     真 Wayland 里这些由 shell/合成器策略与 xdg-shell 决定。
//
// ============================ 调用号（int 0x80 自有 ABI）============================
//   15 wl_surface_create(w, h, format)               -> surface id (>=1) / 负错误码
//   16 wl_surface_attach(surf, shm_id, offset)       -> 0 / 负错误码
//   17 wl_surface_damage(surf, xy, wh)               -> 0 / 负错误码   ★见下"damage 寄存器打包"
//   18 wl_surface_commit(surf)                       -> 0 / 负错误码（入提交队列，dispatch 里合成）
//   19 wl_surface_destroy(surf)                      -> 0 / 负错误码
//   20 wl_seat_get()                                 -> seat id (>=1) / 负错误码
//   21 wl_display_dispatch(timeout_ms, out, max)     -> 本次投递给客户端的 seat 事件条数 / 负错误码
//   35 wl_surface_resize(surf, w, h)                -> 0 / 负错误码（★ v0.14.1：改 surface 尺寸 +
//                                                      给拥有者投 type=8 的 RESIZE 事件；不碰焦点/位置）
//
// 参数寄存器（与 A1/A5 前置同一条约定）：rdi/rsi/rdx/r10 = 参数 1..4；rax = 返回（负数 = 错误）。
// ★ damage 的寄存器打包（4 个参数放不下 5 个分量）：rdi=surf、rsi=(x | y<<32)、rdx=(w | h<<32)。
//   两个 32 位半区都按**有符号**解释：x/y 允许为负（合成时按 surface 矩形裁剪），w/h 必须 > 0。
//   用户态包装（user/lib/wl.c 的 wl_surface_damage）负责打包，调用方写的是 (surf,x,y,w,h)。
//
// ============================ 语义（提交模型 / 缓冲生命周期 / 事件路由）============================
// 1) 未提交不显示：surface 只有经过 attach + commit 之后才有内容；客户端写共享缓冲却不 commit，
//    屏幕上**一个像素都不会变**（测试 tests/wl64_test.py 断言这一条）。
// 2) 提交是**异步的**：commit 只把 surface 放进提交队列并打点 `[WL64] commit`；真正的合成发生在
//    `wl_display_dispatch`（事件循环）里 —— 一轮 dispatch 会把队列里的提交按 **id 升序**合成一遍，
//    然后打一行 `[WL64] composite n=.. bytes=.. us=..`（n = 本轮合成的 surface 数）。
//    也就是说客户端必须调 dispatch（真 Wayland 里是 wl_display_flush/roundtrip 的等价物）。
// 3) 双缓冲 / 缓冲生命周期（**最小实现，如实标注**）：一个 surface 同时只 attach **一块**缓冲；
//    attach 会在 shm 对象上**持有一个引用**（`[SHM64] hold`/`refs` 打点），换缓冲或销毁 surface
//    时把旧引用还回去。合成是**同步的**（dispatch 里当场把像素拷进后备缓冲 + 提交上屏），
//    所以"提交返回之后旧缓冲就可以重用"成立：客户端可以 ping-pong 两块缓冲（两块不同的 shm
//    对象，或同一对象里两个 4KiB 对齐的 offset），客户端自己保证不写"当前已 attach 的那块"。
//    真 Wayland 用 wl_buffer + release 事件表达这件事（我们没有 release 事件）。
// 4) damage：`wl_surface_damage` 可以调多次，**最小实现把它们并成一个包围盒**（真 Wayland 用矩形
//    列表/区域）。**一次 commit 期间一个 damage 都没有 = 整面**（damage 为空 -> 整面）。
//    合成时只把 damage 矩形里的像素拷进后备缓冲：框外的屏幕像素**不动**（测试断言"框外差≈0"）。
// 5) 裁剪：damage 会依次被 ① surface 矩形 ② 可见区域（面板）③ 更高层 surface 的可见矩形
//    ④ 屏幕 裁剪；surface 比缓冲大/缓冲比对象小的组合一律在 attach 时用错误码拒绝（不猜）。
// 6) 布局与 z 序（组合器策略，不是协议）：surface 落在**固定可见区域**（一块面板）里的槽位上
//    （槽位 = 创建序号 % WL64_MAX_SLOTS64），z 序 = **surface id 升序**（后创建的在上面），
//    重叠处上层遮住下层。真 Wayland 里位置/层级由 shell 定（xdg_surface.configure/commit）。
// 7) seat（座位）：`wl_seat_get()` 让当前进程成为座位持有者（申请键盘焦点 + 指针捕获 ——
//    复用 A5 前置 input_poll 的 flags 语义）并返回 seat id。事件投递（dispatch 的 out 数组）
//    用的就是 input_poll 的 40 B 结构（Ev64Event），**追加** 4 个字段回答"这条事件属于哪个
//    surface、坐标在不在它里面"（见 Wl64SeatEvent）：
//      * 指针事件（MOVE/DOWN/UP/WHEEL）：对 (x,y) 做**全表命中测试**（id 升序里的最上层、
//        且内容已提交的 surface）；命中者属于本进程 -> surf=该 id、inside=1、sx/sy=局部坐标；
//        命中者是**别的进程**的 surface 或没命中 -> surf=0、inside=0、sx=sy=-1。
//      * 键盘事件（KEY_DOWN/UP）：路由到本进程**最近一次指针命中的** surface（没有就取本进程
//        id 最大的 surface）；inside=1、sx=sy=-1（键盘没有坐标）。
// 8) 错误码（负数；口径与 A1/A5 前置一致，不与 Linux 号段共用）：见下面 WL64_E* 常量。
//
// ============================ 上屏路径（为什么这么做）============================
// 组合器**不改 kernel/fb.***：它用 fb_surface64() 拿后备缓冲基址直写像素（像用户程序一样），
// 再用 **fb_user_flip64(x,y,w,h)** 提交矩形上屏。为什么不用 fb_flip_region()/fb_fill_rect()：
// 那些是"内核侧绘制/提交"入口，会被 A1 的 fb_kernel_paint64(0) 开关挡掉（那个开关的语义是
// "用户程序独占屏幕"）；而组合器的提交在语义上就是**用户内容的提交**，走 fb_user_flip64
// 既不受开关影响，也不改 fb 的任何代码。像素**来源**是共享内存对象的物理页（恒等映射直读，
// 见 kernel/proc64.cpp 的 SHM64 段与 memlayout64.h 的恒等映射）。
//
// 串口打点（tests/wl64_test.py 按这些串 grep；格式勿改）：
//   [WL64] init fb=<w>x<h> panel=<x>,<y>,<w>,<h> slots=<n> bpp_us=<n>
//   [WL64] panel x=<n> y=<n> w=<n> h=<n> painted=<n>
//   [WL64] surface create id=<n> w=<n> h=<n> shm=<0|id> pid=<n> px=<n> fmt=<n>
//   [WL64] attach id=<surf> shm=<id> off=<n> bytes=<n> refs=<n> pages=<n> prev=<0|id>
//   [WL64] commit surf=<n> damage=<x>,<y>,<w>,<h> n=<n> full=<0|1> queue=<n>
//   [WL64] blit surf=<n> shm=<id> off=<n> src=<x>,<y>,<w>,<h> dst=<x>,<y> bytes=<n> clip=<ok|none>
//   [WL64] composite n=<n> bytes=<n> us=<n>
//   [WL64] seat event surf=<n> type=<n> x=<n> y=<n> inside=<0|1> sx=<n> sy=<n> code=<n>
//   [WL64] seat no-surface pid=<n> type=<n> x=<n> y=<n>            （指针不在自己任何 surface 上）
//   [WL64] seat drops pid=<n> suppressed=<n>
//   [WL64] surface destroy id=<n> pid=<n> shm=<0|id> refs_after=<n> held=<n> why=<client|exit>
//   [WL64] surface resize id=<n> pid=<n> from=<WxH> to=<WxH> px=<n> cap=<n> shm=<n>   （★ v0.14.1：35 号）
//   [WL64] surface resize FAILED id=<n> reason=bad-arg w=<n> h=<n> cap_px=<n> err=<n>
//   [WL64] surface resize FAILED id=<n> reason=no-buffer need=<n> avail=<n> err=<n>
//   [WL64] release pid=<n> surfs=<n> shm_refs_ret=<n>               （进程退出/销毁时的兜底回收）
//   [WL64] selftest PASS / [WL64] selftest FAIL mask=<n>
//   [WL64] demo start pid=<n> mode=<full|short> path=<p> pool_free=<n>
//   [WL64] demo done pid=<n> exited=<n> ticks=<n> pool_free=<n> pool_delta=<±n> surfs=<n> seat_users=<n> seat_logged=<n> seat_supp=<n>
//   [WL64] composer pid=<n> seat=<n> gpu=<0|1> backend=<s> surfs=<n>     （Ring 3 合成器注册）
//   [WL64] export i=<n> id=<n> pid=<n> rect=<x>,<y>,<w>,<h> buf=<0|id> off=<n> dmg=<..> flags=<hex>
//   [WL64] surfmap id=<n> shm=<id> va=0x<hex> bytes=<n> pages=<n> re=<0|1> u=<0|1>
//   [WL64] ack id=<n> dmg=<x>,<y>,<w>,<h> pending=<0|1>
//   [WL64] seatpost surf=<n> pid=<n> type=<n> x=<n> y=<n>
//   [WL64] wm start pid=<n> … / [WL64] wm done …                      （Ring 3 合成器的启动期驱动）
//   [WL64] demo skipped (...)
#pragma once
#include <stdint.h>
#include "usermode64.h"   // ★ B-wm：合成器的缓冲映射窗落在 FB 映射区顶部（wl64_surf_win_*）
#include "input64.h"      // 复用 40 B 的 Ev64Event（seat 事件 = 它 + 路由字段）

// ==================== 规模/常量 ====================
static const uint32_t WL64_MAX_SURFACES64 = 12;   // surface 表槽数（v0.14.2 第十八批：8 -> 12，见下）
static const uint32_t WL64_MAX_SLOTS64    = 6;    // 可见区域的槽位数（第十八批：2 -> 6，见下面映射窗一节）
// ★ v0.14.2 第十八批（扩表批）——为什么是 12 / 6，不是"随手放大"：
//   实测需求：`/bin/viewer` + `/bin/browser` + `/bin/calc.elf` + `/bin/store` 四个常驻窗口 = 4 条 surface；
//   `/bin/store` 还会 fork `/lib/wm.elf`（user/store/store_main.c 的 spawn_wm），桌面期真的会跑到
//   ring3 合成器那条路；再算上启动期 `/lib/wm` 自建的背景对象与演示残留，8 条已经贴着天花板。
//   槽位 6 的硬依据是**地址**：每个槽 = 4 MiB（= 单 surface 缓冲上限），映射窗 VA 预留
//   `USER64_FB_BYTES64 - USER64_FB_DRM_END64 = 96 - 72 = 24 MiB` ⇒ 最多 6 槽，一个不多。
//   ⚠ 槽位不是"能开几个窗口"的唯一条件：大 surface 的落点见 wl64_place64（按槽级联），
//     第 7 个窗口会与第 1 个共用槽 0（登记为已知上限，不假装更多）。
// ★ B-wm：可见区域 = **屏幕右下角的"外部面板区" 320x200**（Ring 3 合成器租用的那块地）。
//   放不下时按屏幕缩小（两侧各留 MARGIN）；底部给 Dock 让位（Dock 高 60 + 离底边 16 = 76，
//   再留 8 像素间隙 = BOTTOM 84）。改这两个常量等于改"外部面板区"的位置，验收脚本按 [WL64] init
//   打出来的 panel= 反推，所以不需要同步改脚本。
static const uint32_t WL64_PANEL_W64      = 320;
static const uint32_t WL64_PANEL_H64      = 200;
static const uint32_t WL64_PANEL_MARGIN64 = 12;   // 距屏幕右边缘
static const uint32_t WL64_PANEL_BOTTOM64 = 84;   // 距屏幕下边缘（Dock 76 + 8 间隙）
// 槽位相对面板原点的偏移（槽位 = 创建序号 % WL64_MAX_SLOTS64；两块槽位**故意重叠**，用于验证 z 序）。
// 用内联函数而不是 static const 数组：头文件被多个 TU 包含，未使用的数组可能触发 -Wunused-const-variable。
static inline uint32_t wl64_slot_dx64(uint32_t slot) { return (slot & 1u) ? 112u : 16u; }
static inline uint32_t wl64_slot_dy64(uint32_t slot) { return (slot & 1u) ?  88u : 16u; }
// ★ v0.5.0（大窗口）：单 surface 像素上限 16384 -> **524288**（= 2 MiB 缓冲 / 4B = 896x585 级别），
//   帧表长度跟随 shm 单对象页数上限（512 页）。旧值 16384 像素 = 128x128 —— 浏览器/办公套件这类
//   真窗口根本放不下。
// ★ v0.14.1（B7 像素预算，路线①）：524288 -> **1048576**（= 4 MiB 缓冲 / 4B = 1328x560 级别的
//   自适应网格窗口；5 列 216x112 卡片需要 743,680 px，2 MiB 上限下**不可能**）。帧表跟随
//   shm 单对象页数上限（proc64.h 的 SHM64_MAX_PAGES64 = 1024 页 = 4 MiB），两者由下面的自检
//   断言钉死（WL64_MAX_PIXELS64*4 == SHM64_MAX_PAGES64*4KiB、MAX_FRAMES == SHM64_MAX_PAGES64），
//   所以这两个数不是"拍出来的上限"：改一个必须改另一个。合成器的映射窗步长
//   （WL64_SURF_WIN_STRIDE64）也必须同步 >= 这个缓冲上限，见下面的映射窗一节。
static const uint32_t WL64_MAX_PIXELS64   = 1048576;      // 单 surface 像素上限（= 4 MiB 缓冲 / 4B）
static const uint32_t WL64_MAX_FRAMES64   = 1024;         // = proc64.h 的 SHM64_MAX_PAGES64（1024 页 = 4 MiB）

// 像素格式（与 A1 的 Fb64Info.format 同一口径）
static const uint32_t WL64_FORMAT_XRGB888864 = 0;

// ==================== seat 事件（ABI：64 字节 POD，字段顺序固定）====================
// 前 40 字节就是 input_poll 的事件本体（**逐字节相同**，所以两边的 C 结构可以直接互转）；
// 追加字段回答"事件属于哪个 surface、坐标是否在它里面"。
struct Wl64SeatEvent {
    Ev64Event ev;        // +0   ← 与 kernel/input64.h 的 Ev64Event 布局一致（40 B）
    uint32_t  seat;      // +40  wl_seat_get() 返回的座位 id
    uint32_t  surf;      // +44  路由到的 surface id；0 = 没有（指针不在自己任何 surface 上 / 没有 surface）
    int32_t   sx;        // +48  surface **局部**坐标 x；inside=0 或键盘事件 = -1
    int32_t   sy;        // +52  surface 局部坐标 y
    uint32_t  inside;    // +56  1 = 事件坐标落在该 surface 矩形内（键盘事件恒 1）
    uint32_t  pad;       // +60  对齐填充（结构 64 B）
};
static const uint32_t WL64_SEAT_EVENT_SIZE64 = 64;
static_assert(sizeof(Wl64SeatEvent) == 64, "Wl64SeatEvent 必须是 64 字节（ABI）");
static_assert(EV64_EVENT_SIZE64 == 40, "seat 事件的前 40 字节必须是 input_poll 的 40 字节事件");

// ==================== 错误码（负数）====================
static const int64_t WL64_EPERM64  = -1;   // 没有进程上下文 / surface 不属于本进程
static const int64_t WL64_EFAULT64 = -2;   // 用户指针非法（没通过 user64_range_ok64）
static const int64_t WL64_ENOENT64 = -3;   // 没有这个 surface / 没有这个 shm 对象 / 本进程没有该句柄
static const int64_t WL64_EINVAL64 = -4;   // 参数非法（尺寸/格式/offset/越界/max 超上限/未知格式）
static const int64_t WL64_ENODEV64 = -5;   // 没有可用的显示（fb 未初始化 / 面板放不下）
static const int64_t WL64_ENOSPC64 = -6;   // 资源满（surface 表满 / 引用计数无法 +1）

// ==================== 启动期 ====================
// 几何/面板布局 + 计时标定（rdtsc -> us）+ 自检；幂等，可重复调用（每次都会重打 init 行）。
// 位置：os_boot_path 里 ring3 演示之前（kernel64.cpp 的 wl64_demo64 之前自动调用）。
void wl64_init64();
int  wl64_selftest64();                 // 位掩码，0 = 全过（bit0 ABI 布局 / bit1 纯函数 / bit2 负例 / bit3 几何）

// ==================== 系统调用落点（int 0x80 号 15..21）====================
int64_t wl64_surface_create64(uint64_t w, uint64_t h, uint64_t format);
int64_t wl64_surface_attach64(uint64_t surf, uint64_t shm_id, uint64_t offset);
int64_t wl64_surface_damage64(uint64_t surf, uint64_t xy, uint64_t wh);
int64_t wl64_surface_commit64(uint64_t surf);
int64_t wl64_surface_destroy64(uint64_t surf);
int64_t wl64_seat_get64();
// timeout_ms：没有事件时最多等这么久（0 = 只查一次不等待）；out = Wl64SeatEvent 数组，max <= 32。
// 返回：本次投递给客户端的 seat 事件条数（>= 0）；提交队列的合成在同一轮里完成（[WL64] composite）。
int64_t wl64_display_dispatch64(uint64_t timeout_ms, uint64_t out_uptr, uint64_t max);
// ★ 第三十四批（explorer 跨窗口接口批）：wl 事件类型 9 WL64_EV_VOLUME64 的广播（USB 热插拔重扫后发）。
//   code = 0 attach / 1 detach / 2 其它重扫；letter = 0（盘符未知：客户端自己用 ABI 55 拉盘符表）。
//   只投给「持有 wl surface 的 pid」（g_wl64_surfs 表按 pid 去重，<= WL64_MAX_SURFACES64），
//   投递 = proc64_evq_of64(pid) + ev64_push64（与 CLOSE/RESIZE 同一条每进程队列）。
//   打点：`[WL64] volpush type=9 code=<n> letter=<n> n=<pid 数>`（≤96 行）。开关 = cross64.h 的 EXPLORER_CROSS64_CHANNEL。
void wl64_broadcast_volume64(int code, int letter);

// ==================== 给 proc64 的回收钩子（进程退出/销毁时调用）====================
// surface 与它 attach 的 shm 引用都按 pid 回收（幂等：没有 surface 时只打一行 held=0 的 release 行）。
// **必须是 extern "C"**：proc64.cpp 用弱引用取它（与 ev64_proc_release64 同一条纪律）。
extern "C" void wl64_proc_release64(int pid);

// 当前进程持有的 surface 数（诊断/自检用；没有进程上下文 = 0）
int wl64_surfaces_held64();

// ==================== 启动期演示（/wlclient.elf：真进程 + ring3）====================
// ★ 交付方式：/wlclient.elf **不内嵌进内核** —— 它是**系统卷里的文件**（与 /bin/shell、/bin/tcc、
//   /bin/lua、/bin/gzip、/bin/edit 同一条纪律；验收夹具把它写进卷）。内核只在卷里按路径找它，
//   找不到就如实打一行 [WL64] demo skipped (no elf on vfs)，不假装跑过。
//   以**真进程**跑 user/apps/wlclient.c：
//   wl_seat_get -> wl_surface_create x2 -> shm_create/shm_map（A 两块缓冲、B 一块两块缓冲）
//   -> 每帧画进共享缓冲 -> damage + commit -> wl_display_dispatch 收 seat 事件 -> 销毁 surface 退出。
// 两种模式（**为其它验收脚本的启动时间着想**，见 wl64.cpp 里 WL64_PROBE_PATH64 的说明）：
//   * full ：系统卷里存在 /etc/wl64_probe（本批验收脚本的夹具盘写的）-> 完整 3 阶段演示（~15 s + 监听）；
//   * short：没有它 -> 2 帧提交 + 立即销毁退出（~1 s），别的脚本只多几行 [WL64] 打点。
// 返回 0 = 跑完（含跳过/超时，只打点）。
int wl64_demo64(const char* path);

// ==================== ★ B-wm：Ring 3 合成器（自有 ABI 22..26）+ 启动期驱动 ====================
// 目标：把"合成 + 上屏"从内核搬到 **Ring 3 的合成器进程**（交付物 /bin/wm）。角色划分：
//   内核（本文件 + fb + proc64/shm + input64）= ①surface 表 ②提交队列 ③把客户端缓冲页映射给
//   合成器 ④seat 事件的路由与投递 ⑤fb_map/fb_flip 的映射与提交 —— **一个像素都不合成**；
//   合成器（用户态）= fb_map 后备缓冲 -> 按 surface 表在用户态 blit/遮挡/alpha -> fb_flip 上屏。
// 两条路共存（同一个内核、互不影响；这是"只加不改语义"的前提）：
//   * 没有合成器注册（g_wl64_wm_pid == 0）：行为与 A5 逐条一致（dispatch 里内核合成，打
//     [WL64] composite / [WL64] blit）—— tests/wl64_test.py 的 91 项既有验收原样通过；
//   * 有合成器注册：dispatch 只投 seat 事件，提交队列交给合成器（**不再**出现 [WL64] composite）。
// 调用号（rdi/rsi/rdx/r10 = 参数 1..4）：
//   22 wl_composer_get()            -> (seat id) | (gpu<<8)；注册当前进程为合成器 + 申请焦点/捕获
//   23 wl_surface_export(idx, out)  -> 0 = 填好 *(Wl64SurfaceInfo*)out；1 = 该下标没有 surface；负错误
//   24 wl_surface_map(surf, out)    -> 0 = 缓冲页已映射（*(Wl64SurfaceMap*)out 填 VA/bytes/pages）
//   25 wl_surface_ack(surf)         -> 0；合成器声明"这条我合成完了"（清 pending/damage、content=1）
//   26 wl_seat_post(out_ev)         -> 投递到的 pid（>=1）/ 0 = 目标 surface 没了 / 负错误
//   27 wl_surface_move(surf, xy)    -> 0；把 surface 的屏幕位置改成 (x | y<<32)（两个 32 位半区按有符号解释）
//      ★ W3 第二批（全屏合成器）：**拥有者进程**或**注册合成器**可调；坐标夹到"至少 32 px 仍可见"，
//      这样窗口可以拖到屏幕边缘之外但绝不会变成"再也点不到"。层级仍是 id 升序（内核不改 z 序）。
// 权限模型（最小、如实）：22..26 **只有注册过的合成器进程**能调（别的进程一律 WL64_EPERM64）；
//   没有合成器时也是一律 EPERM（不假装有合成器）。注册幂等（同一进程再调只重打一行）；换进程
//   注册会把旧的那个顶掉（旧的再调用就 EPERM）。
static const uint32_t WL64_ABI_COMPOSER_GET64   = 22;
static const uint32_t WL64_ABI_SURFACE_EXPORT64 = 23;
static const uint32_t WL64_ABI_SURFACE_MAP64    = 24;
static const uint32_t WL64_ABI_SURFACE_ACK64    = 25;
static const uint32_t WL64_ABI_SEAT_POST64      = 26;
static const uint32_t WL64_ABI_SURFACE_MOVE64   = 27;   // ★ W3 第二批：窗口重定位（拖动）
// ★ v0.11.1（第二步 wl_surface → Window）：28 = wl_surface_set_decor(surf, flags, title)
//   语义：把这条 surface 声明成**窗口** —— 装饰（24px 标题栏 + 三个按钮 + 1px 玻璃边框 +
//   四角圆角 + 阴影）由**合成器**画，客户端不再自己画标题栏（否则一人一个样，这正是本刀
//   之前的现状：PE 对话框自绘 1px 直角边 + 22px 蓝条，与内核窗口完全两套外观）。
//   flags：bit0 = 1 有装饰（0 = 取消，退回"裸 surface"的旧口径）；其余位保留必须为 0（否则 EINVAL）。
//   title：用户态 NUL 结尾 UTF-8 指针（0 = 保留原标题），拷进内核最多 31 字节 + 结尾 0。
//   权限与 27 号一致：**拥有者进程**或**注册合成器**；别的进程 EPERM。
//   与 27 号的关系：装饰只是"合成器怎么画"，**不改几何**（surface 的 x/y/w/h 仍是 27 号/槽位
//   给的那个矩形），所以老验收的几何判据（居中/槽位/拖动位移）一个字都不变。
//   打点：[WL64] decor id=<n> pid=<n> flags=<n> title="<s>"（状态真的变了才打，防刷屏）
//         [WL64] deco paint surf=<n> rect=<x>,<y>,<w>,<h> title="<s>" btns=3 corner=<r> parts=<n>
static const uint32_t WL64_ABI_SURFACE_DECOR64  = 28;
static const uint32_t WL64_DECOR_F_WINDOW64     = 0x1u;   // 有装饰（合成器画标题栏/圆角/三按钮）
// ★ 第三十四批（explorer 跨窗口接口批）：**纯覆盖层**位（28 号 flags 的 bit1；bit0 清 = 不装饰、不登记 Dock）。
//   语义：不是窗口、**也不是点击/命中目标** —— /bin/wm 的命中测试跳过带这个位的面（EXPLORER_CROSS64_CHANNEL 门控）。
//   为什么必须有它：wm 的 wmpanel/wmclock 是 decor=0 的**可点**裸面（wm64_test 断言 [WMPANEL] click … state=1），
//   所以不能一刀切"裸面不命中"；幽灵残影用它声明"我在最上层但不吃点击"。
static const uint32_t WL64_DECOR_F_NOHIT64      = 0x2u;
static const uint32_t WL64_DECOR_H64            = 25;     // 装饰占掉的高度（标题栏 24 + 上边框 1）
// ★ v0.11.2：30 = wl_surface_ctl(surf, action) —— 三个标题栏按钮的**真实语义**。
//   为什么把它放进内核而不是各合成器自己记：同一个窗口会被两条合成路画（内核路 = 常态桌面、
//   Ring 3 的 /bin/wm 路 = 演示/验收），**状态只能有一份**，否则"我在 wm 里点了关闭、回到内核
//   合成它又回来了"。所以窗口状态（折叠/最大化）由内核的 surface 表持有，两条路都从 23 号导出里读。
//   action：1 = close（销毁 surface + 给拥有者投一条 type=7 的 CLOSE 事件）
//           2 = collapse 开关（折叠成只留 25px 标题带；再点一次展开）
//           3 = maximize 开关（工作区占满：装饰框铺满整屏，客户区内容**按比例缩放铺满**整屏 ——
//               实现见 wl64.cpp 的 wl64_blit_scaled64；v0.11.2 的旧注释写的是"原尺寸贴左上"，
//               代码从 v0.11.3 起就是等比缩放铺满，这里把口径改对。仍然不改变 surface 尺寸
//               —— 尺寸只由 15 号 create 或 35 号 resize 决定）
//   权限：拥有者进程 或 注册合成器（与 27/28 号同一条）。
static const uint32_t WL64_ABI_SURFACE_CTL64    = 30;
static const uint32_t WL64_CTL_CLOSE64          = 1;
static const uint32_t WL64_CTL_COLLAPSE64       = 2;
static const uint32_t WL64_CTL_MAX64            = 3;
// 23 号导出的 flags 增补（v0.11.2）
static const uint32_t WL64_SURFINFO_DECOR64     = 0x8u;   // 该 surface 要画窗口装饰（28 号设的）
static const uint32_t WL64_SURFINFO_COLLAPSED64 = 0x10u;  // 已折叠（只画 25px 标题带）
static const uint32_t WL64_SURFINFO_MAXED64     = 0x20u;  // 已最大化（装饰框 = 整屏工作区）
// ★ v0.11.3：Dock × 窗口生命周期
//   为什么不用 collapse 承担"最小化"：collapse 是"收成 25px 标题带"（还占屏幕一行、还能拖），
//   任务栏语义要求**整窗从屏幕摘掉**（窗口矩形逐像素回到桌面背景），点 Dock 图标才回来。
//   状态仍在内核 surface 表（两条合成路看到同一份），Dock 项由内核在 28 号注册装饰时建立。
static const uint32_t WL64_CTL_MIN2DOCK64      = 4;       // 30 号动作：最小化收容到 Dock（frame 高 0）
static const uint32_t WL64_CTL_RESTORE64       = 5;       // 30 号动作：从 Dock 恢复（几何逐像素还原）
static const uint32_t WL64_SURFINFO_MINIMIZED64 = 0x40u;  // 已最小化（内容与标题带都不合成；不可命中）
// ★ 第三十四批：23 号 flags 的 0x80 = 纯覆盖层（28 号设了 WL64_DECOR_F_NOHIT64）—— 合成器命中测试跳过它
static const uint32_t WL64_SURFINFO_NOHIT64     = 0x80u;
// 合成器/内核通知客户端的事件类型（Ev64Event.type；与 input64.h 的 1..6 不冲突）：
//   7 = close ：窗口被关掉了（30 号 close 按钮）。x/y 是**窗口屏幕位置**（诊断用）。
// ★ v0.14.1（B6）：8 = resize —— surface 尺寸被改过（客户端自己调 35 号 wl_surface_resize）。
//   复用 40 B 事件结构，**不扩结构**：ev.x = 新宽、ev.y = 新高（对这条事件来说 x/y 是**尺寸**，
//   不是屏幕坐标，所以 21 号 dispatch 不对它做命中测试/焦点切换）；其余字段 0，
//   t_ms = 当前 tick（与 CLOSE 同一条投递路径：ev64_push64 到拥有者的队列）。
static const uint32_t WL64_EV_CLOSE64           = 7u;
static const uint32_t WL64_EV_RESIZE64          = 8u;
// ★ 第三十四批（explorer 跨窗口接口批）：9 = volume —— 卷/盘符表可能变了（USB 热插拔重扫后广播）。
//   复用 40 B Ev64Event：ev.code = 0 attach / 1 detach / 2 其它重扫（attached(already-configured) 等）；ev.x = 0（盘符未知）。
//   投递 = wl64_broadcast_volume64（只投给持有 wl surface 的 pid，按 pid 去重）；dispatch 的 type>=7 分支自动给
//   surf=0/inside=0/sx=sy=-1（不做命中、不碰焦点）。客户端只认 type（recycle.c:823-843 同口径：未知 type 直接 continue）。
//   开关 = kernel/cross64.h 的 EXPLORER_CROSS64_CHANNEL（0 -> 不广播、0 打点）。
static const uint32_t WL64_EV_VOLUME64          = 9u;
// ★ v0.11.2：29 = wl_surface_title(surf, out, cap) —— 合成器要画标题栏文字，得先能读到标题。
//   out = 用户缓冲（cap 字节，含结尾 0），最多 31 B 有效内容；权限同 23 号（注册合成器 / 拥有者）。
static const uint32_t WL64_ABI_SURFACE_TITLE64  = 29;

// ==================== ★ v0.11.4：中文标题 + 窗口图标（两条合成路的字形/图标同源）====================
// 背景（本版要解决的两个"合成器只会画 ASCII 箭头/ASCII 标题"的硬边界）：
//   ① /bin/wm 的标题字形来自构建期预光栅化的 ASCII 字模（user/wm/wm_ttf.h）——**中文画不出来**；
//   ② 窗口/任务栏只有"默认图标"（外部窗口 app_id = NONE），没有应用身份。
// 修法：**内核当唯一来源**（与"装饰单一真源"同一思路）。合成器不再自己光栅化/自己认图标：
//   31 wl_surface_title_alpha(surf, out, cap) -> (w<<16)|h
//        把该 surface 的标题文字用**内核自己的字形缓存**（四字体面 / 查询链 / stem 加厚）光栅化成
//        8-bit 覆盖率缓冲（stride = w，左上角 = em 框顶端，与 gui64_deco_frame64 的 ty 同一把尺子）。
//        cap 必须 >= WL64_TITLE_BMP_W64*WL64_TITLE_BMP_H64；返回 w(0..320) 与 h(=24)。
//        **权限同 29 号**（拥有者 / 注册合成器）。中文/日文/符号只要字体面里有就画得出来。
//   32 wl_surface_set_app(surf, name_uptr) -> 0
//        给 surface 一个**应用身份名**（UTF-8，最长 31 B；例如 "image-viewer"/"terminal"）。
//        内核用 icons64_kind_by_name64() 换成图标包 kind，存进 surface 表；标题栏图标、Dock 运行项
//        图标、23 号导出的 pad 字段（= kind）都从这里出。名字不认识 -> 图标 kind = 0（如实"没有图标"，
//        不假装成功、也不报错：应用身份是可选装饰，不是窗口功能）。名字 0 = 清掉身份。
//        权限同 27/28 号（拥有者 / 注册合成器）。
//   33 wl_surface_app_icon(surf, out, cap) -> 0 / -1
//        把该 surface 的**应用图标**按 16x16 RGBA 写进调用方缓冲（cap >= 16*16*4），
//        颜色 = icons64_app_color64(kind)（品牌色），alpha = 覆盖率。没有身份/图标包不可用 -> -1。
//        为什么给 RGBA 而不是让合成器自己查包：图标包在系统卷 / 原始区，ring3 合成器不该也不会去解析它
//        （而且 /bin/wm 只有 64 KiB 装载窗口，装不下解码器）。
static const uint32_t WL64_ABI_SURFACE_TITLEALPHA64 = 31;
static const uint32_t WL64_ABI_SURFACE_SETAPP64     = 32;
static const uint32_t WL64_ABI_SURFACE_APPICON64    = 33;
static const uint32_t WL64_TITLE_BMP_W64            = 320;   // 标题位图上限宽（px）
static const uint32_t WL64_TITLE_BMP_H64            = 24;    // 标题位图高（px；标题栏 24 行，含降部余量）
static const uint32_t WL64_APP_ICON_PX64            = 16;    // 标题栏/Dock 图标边长（px）
static const uint32_t WL64_APP_NAME_MAX64           = 32;    // 应用身份名缓冲（31 B + NUL）

// 合成器的缓冲映射窗：FB 映射区（5GiB..+88MiB）里的 **[+72MiB, +80MiB) = 槽位数 × 4 MiB**。
// 为什么放这里而不是新开一段 VA：① 5GiB 起那一段已经在
//   usermode64.cpp 的 u64_va_in_user_area64() 白名单里（页级原语的唯一范围判据，不去动它）；
//   ② 后备缓冲 <= 3840x2160x4 约 33 MiB，而 DRM 窗占到 +72MiB —— 自检里断言两者不重叠；
//   ③ 建页表项走的就是 fb_map 用的 user64_map_phys_page64()。
// ★ v0.10.5：每个 surface 的映射窗 = WL64_SURF_WIN_STRIDE64，必须 >= 单 surface 缓冲上限
//   （WL64_MAX_PIXELS64 * 4），否则合成器 map 到一半就 ENOSPC —— 实测 695x541 的
//   图片窗口（368 页）在旧 64 KiB/槽 的窗口里 page=112 就失败，窗口在那儿但内容全黑。
// ★ v0.14.1（B7）：步长 2 MiB -> **4 MiB**（跟上 WL64_MAX_PIXELS64 = 1,048,576 px）；
//   窗总长 = **槽位数** × 步长，不再是 WL64_MAX_SURFACES64 × 步长。两个理由，都是硬约束不是省：
//     ① 映射窗 VA 是按 surface 的**槽位**索引的（wl64_surf_win_va64(s->slot)，而
//        slot = 创建序号 % WL64_MAX_SLOTS64），所以只有 WL64_MAX_SLOTS64 块地会被用到；
//     ② 窗必须整段落在 FB 映射区白名单里（u64_va_in_user_area64 只认到 USER64_FB_BYTES64）。
// ★ v0.14.2 第十八批（扩表批）：槽位 2 -> **6**，窗总长 8 MiB -> **24 MiB**，
//   同步把 usermode64.h 的 USER64_FB_BYTES64 由 72+16 = 88 MiB 抬到 72+24 = **96 MiB**
//   （FB 映射区上方到 KPTI(6 GiB) 还有 936 MiB 空隙，抬 8 MiB 不动任何别的区）。
//   为什么不是更多：每槽 4 MiB 是"单 surface 缓冲上限"的硬绑定，再想要第 7 块地就得继续抬
//   USER64_FB_BYTES64 —— 那会顺带放宽 fb_map 的页上限（syscall64.cpp:614 直接拿它当上限），
//   本批不动，登记为已知上限。
//   下面的自检把"总长 == 槽位数 × 步长""步长 >= 像素上限 × 4""窗尾不越出 FB 映射区"三条
//   同时钉住，所以这次放大没有削弱任何断言。
static const uint32_t WL64_SURF_WIN_SLOTS64  = WL64_MAX_SLOTS64;              // 映射窗个数 = 槽位数（6）
static const uint64_t WL64_SURF_WIN_STRIDE64 = 4096ULL * 1024ULL;             // 4 MiB = 单 surface 缓冲上限
static const uint64_t WL64_SURF_WIN_BYTES64  =
    (uint64_t)WL64_SURF_WIN_SLOTS64 * WL64_SURF_WIN_STRIDE64;    // 6 * 4 MiB = 24 MiB（FB 区留了 24 MiB）
// ★ 窗底 = DRM 映射窗的结束处（不是"FB 区顶端减去窗长"—— 那样会压在 DRM 窗上）。
static inline uint64_t wl64_surf_win_base64() { return USER64_FB_VA64 + USER64_FB_DRM_END64; }
static inline uint64_t wl64_surf_win_va64(uint32_t slot) { return wl64_surf_win_base64() + (uint64_t)slot * WL64_SURF_WIN_STRIDE64; }

// ---- 23 的出参：一条 surface 的只读快照（64 B POD，字段顺序固定）----
// ---- Wl64Rect：一个屏幕矩形（16 B POD）。★ W3 第二批：22 号给出的是**整屏**（0,0,fb_w,fb_h）——
//      合成器据此知道"可画范围"（它现在是全屏窗口层，不再是租一角地盘）。原来的"外部面板区"
//      几何仍在 [WL64] init 的 panel= 与 22 号行尾的 panel= 里（既有验收照旧可对账）。----
struct Wl64Rect { int32_t x, y, w, h; };
static const uint32_t WL64_RECT_SIZE64 = 16;

// ---- 23 的出参：一条 surface 的只读快照（64 B POD，字段顺序固定）----
struct Wl64SurfaceInfo {
    uint32_t id;        // +0  surface id
    int32_t  pid;       // +4  拥有者进程
    uint32_t w, h;      // +8,+12  逻辑尺寸
    int32_t  x, y;      // +16,+20 屏幕坐标（组合器策略给的槽位）
    int32_t  shm_id;    // +24 attach 的 shm 对象（0 = 还没有缓冲）
    uint32_t shm_off;   // +28 缓冲在对象里的字节偏移
    uint32_t shm_bytes; // +32 缓冲字节数
    uint32_t refs;      // +36 该对象的引用数（诊断）
    int32_t  dmg_x, dmg_y, dmg_w, dmg_h;   // +40..+52 damage 包围盒（surface 局部坐标）
    uint32_t flags;     // +56 bit0 pending / bit1 content / bit2 has_buf
    uint32_t pad;       // +60
};
static const uint32_t WL64_SURFINFO_SIZE64    = 64;
static const uint32_t WL64_SURFINFO_PENDING64 = 0x1u;
static const uint32_t WL64_SURFINFO_CONTENT64 = 0x2u;
static const uint32_t WL64_SURFINFO_HASBUF64  = 0x4u;

// ---- 24 的出参：缓冲页的映射结果（16 B POD）。像素地址 = va + shm_off + y*pitch + x*4 ----
struct Wl64SurfaceMap {
    uint64_t va;        // +0  用户可读 VA（对象页 0 的映射基址）
    uint32_t bytes;     // +8  已映射字节数（= pages * 4096）
    uint32_t pages;     // +12 页数
};
static const uint32_t WL64_SURFMAP_SIZE64 = 16;

// ---- 系统调用落点（int 0x80 号 22..26）----
int64_t wl64_composer_get64(uint64_t out_rect_uptr);            // 22（out_rect 可为 0）
int64_t wl64_surface_export64(uint64_t idx, uint64_t out_uptr);  // 23
int64_t wl64_surface_map64(uint64_t surf, uint64_t out_uptr);    // 24
int64_t wl64_surface_ack64(uint64_t surf);                       // 25
int64_t wl64_seat_post64(uint64_t out_ev_uptr);                  // 26
int     wl64_composer_pid64();
// ★ v0.12.12：没有合成器时由外壳每帧调一次 —— 把活着的客户 surface 全部重新贴到 framebuffer。
int     wl64_composite_all64();                                   // 当前注册的合成器（0 = 没有）
// ★ v0.14.2 第十八批：外壳每次重绘后按**脏矩形**把相交的 ring3 surface 重贴一遍
//   （render() 的图层里没有 surface，壁纸一铺就把窗口盖回壁纸）。返回重贴的 surface 数。
//   有 ring3 合成器 / 系统卷上有 `/etc/noreplay64.on` 时返回 0。
uint32_t wl64_replay_dirty64(int x0, int y0, int x1, int y1);
// ★ v0.11.3：Dock × 窗口生命周期 —— 当前"活动窗口"（最高 id 的、有内容且未最小化的 surface；0 = 没有）。
//   Dock 用它给那条运行项画高亮（活动窗口切换 -> 高亮跟着换，有像素判据）。
int     wl64_active_surface64();
int64_t wl64_surface_move64(uint64_t surf, uint64_t xy);          // 27（★ W3 第二批）
// 28（★ v0.11.1）：把 surface 声明成窗口 —— 装饰由合成器画（语义见上面 WL64_ABI_SURFACE_DECOR64）
int64_t wl64_surface_set_decor64(uint64_t surf, uint64_t flags, uint64_t title_uptr);
// 30（★ v0.11.2）：标题栏三按钮的真实语义（close / collapse 开关 / maximize 开关）。见上面常量段。
int64_t wl64_surface_ctl64(uint64_t surf, uint64_t action);
// ★ v0.14.1（B6/B7）：35 = wl_surface_resize(surf, w, h) —— **ring3 自己改窗口尺寸**。
//   为什么需要：ring3 窗口的"窗口尺寸"本来就是 surface 尺寸（内核 Window 的八向缩放只作用于
//   gui64 的 Window，ring3 surface 在 gui64 眼里只是 Dock 项），所以拖边/拖角由**客户端自己**
//   （user/wm）调这个号 —— 与内核 Window 的八向缩放是两条独立路径，互不影响。
//   校验（绝不允许越界）：w,h > 0 且 w*h <= WL64_MAX_PIXELS64（否则 EINVAL）；
//   w*h*4 <= 该 surface 当前 shm 可用字节（否则 ENOSPC）。尺寸没变 = 幂等（返回 0，不打点不投事件）。
//   成功：改 s->w/h + 重新入队合成 + 给拥有者投一条 type=8 的 RESIZE 事件（x=w、y=h）+ 打点
//   `[WL64] surface resize id=.. pid=.. from=WxH to=WxH px=.. cap=.. shm=..`。
//   ★ **不碰焦点**（ev64_focus_set64 只在 appload 成功时调），也不改 x/y/z 序（窗口位置不变）。
//   权限：拥有者进程 或 注册合成器（与 27/28 号同一条）。
static const uint32_t WL64_ABI_SURFACE_RESIZE64  = 35;
int64_t wl64_surface_resize64(uint64_t surf, uint64_t w, uint64_t h);   // 35（★ v0.14.1）
// ★ 第三十一批：36 = wl_surface_geom(surf, out_uptr) —— ring3 客户端**读自己窗口的装饰框矩形**。
//   为什么需要：ring-3 回收站窗口（/bin/recycle.elf）要打 `[RECYCLE64] geom/row/btn … x= y= w= h=` 与
//   `[RECYCLE64] confirm dialog confirm_btn=x,y-wxh cancel_btn=x,y-wxh`（**屏幕绝对坐标**，既有自动验收
//   照这些坐标点击），而 surface 的屏幕位置由内核 wl64_place64 按槽位算 —— 客户端此前无从得知
//   （23/24 号 export/map 只给合成器；seat 事件里的 ev.x/ev.y 只有点击那一刻才有）。
//   语义：把 wl64_frame_of64 的四个量 (x, y, w, h) 按 4×int32 写到 out_uptr（16 B；与合成器导出同一把尺子：
//   正常 = (x,y,w,h)；折叠 = (x,y,w,25)；最大化 = (0,0,fb_w,fb_h)；最小化 h=0）。
//   返回 0 成功；-1 EPERM（不是自己的 surface，也不是注册合成器）；-2 EFAULT（out 不在用户可写范围）；
//   -3 ENOENT（没有这个 surface）。**只读、零副作用、不打点**（每次窗口创建/重开才调一次）。
static const uint32_t WL64_ABI_SURFACE_GEOM64    = 36;
int64_t wl64_surface_geom64(uint64_t surf, uint64_t out_uptr);          // 36（★ 第三十一批）
// 29（★ v0.11.2）：读标题栏文字（合成器画标题用）。返回写入的字节数（含结尾 0），负 = 错误。
int64_t wl64_surface_title64(uint64_t surf, uint64_t out_uptr, uint64_t cap);
// ★ v0.11.4：31 标题覆盖率位图 / 32 应用身份 / 33 应用图标（语义见上面常量段）
int64_t wl64_surface_title_alpha64(uint64_t surf, uint64_t out_uptr, uint64_t cap);
int64_t wl64_surface_set_app64(uint64_t surf, uint64_t name_uptr);
int64_t wl64_surface_app_icon64(uint64_t surf, uint64_t out_uptr, uint64_t cap);
// 标题文字缓冲（UTF-8，含结尾 0）。v0.11.4 由 32 B 放宽到 64 B：中文 3 B/字，32 B 只够 10 个汉字
//   （"图片查看器 1280x800" 都放不下）。放宽只动内核表与两条合成路的缓冲，不动对外 ABI 结构体。
static const uint32_t WL64_TITLE_MAX64 = 64;
// 装饰框矩形（折叠/最大化会改变它；导出给合成器时也是这一把尺子）：
//   正常 = (x,y,w,h)；折叠 = (x,y,w,25)；最大化 = (0,0,fb_w,fb_h)
void wl64_frame_of64(uint32_t surf, int32_t* out_xywh);
int     wl64_composer_pid64();                                   // 当前注册的合成器（0 = 没有）

// ==================== ★ B-wm：启动期驱动（/bin/wm + 两个客户端：卷交付）====================
// 与 wl64_demo64 同一条纪律（**不内嵌**：/bin/wm.elf 是系统卷里的文件，找不到就如实打一行
// [WL64] wm skipped），但启动的是一组进程：/bin/wm.elf（合成器）+ wmclock/wmpanel（两个真客户端，
// 只在 full 模式起）。模式判据与客户端**同一个文件**：卷里有 /etc/wm_probe = full（起 3 个进程 +
// 有界等待），没有 = short（只起 wm，它自己映射 fb + 注册合成器 + 合成约 1 s 就退出）。
// 返回 0 = 跑完（含跳过/超时，只打点）。
int wl64_wm64(const char* wm_path);
