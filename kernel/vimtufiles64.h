// vimtufiles64.h - /proc/vimtu/* 的四个**只读合成文件**渲染器（ring-3 任务管理器唯一的数据入口）
//
// ==================== 为什么需要这一层（三条硬约束决定的形状，不是随手设计）====================
// 1) ring-3 的任务管理器**读不到内核内存**：它没有内核页映射（KPTI 之后更没有），也拿不到
//    Proc64 / Task64 的内部指针 —— 所以"进程表 / 任务表 / 页池与堆 / 整机状态"必须由内核
//    渲染成**纯文本**才可能被它看见。
// 2) 本内核的 /proc 是一层**合成树**（kernel/syscall64.cpp 的 lx64_proc_*，见 syscall64.cpp:920
//    起的说明）：只认**固定名字**（version / self/status / self/cmdline / self/exe / mounts /
//    vimtu/*），没有目录枚举、没有 /proc/<pid> 通配 —— 所以名字必须有限、可数、可拼。
// 3) 合成层的单文件缓冲上限是 LX64_PROC_MAX = 512 字节（syscall64.cpp:927），而"一行一个进程"
//    放不下 128 个槽（128 x ~90 B ≈ 11 KiB）—— 于是进程视图拆成 **/proc/vimtu/proc<i> 逐槽一文件**
//    （i = 0..PROC64_MAX-1），应用侧逐个 open/read；返回 0 字节 = 该槽不存活（空槽）。
//
// ==================== 四个文件（字段名与顺序是**给应用组与夹具组的契约**，改格式 = 改 ABI）====
//   /proc/vimtu/tasks     一行:  tasks n=<存活槽数> procs=<其中有进程上下文的数量> max=<表上限> ver=1
//   /proc/vimtu/proc<i>   一行(每个存活槽一个文件, i=0..max-1, 上限 128 字节):
//                               pid=<n> ppid=<n> st=<n> task=<task_id> thr=<n> cpu=<千分比>
//                               ticks=<u64> sw=<u64> cr3=0x<hex> pages=<n> name=<ASCII>
//   /proc/vimtu/meminfo   第一行: pages total=<n> free=<n> heap_used=<n> heap_total=<n> ram_top=0x<hex>
//                         其后每行一个归属条目: owner name=<名称> bytes=<n>
//                         总长超过 512 字节时，最后一行写 trunc=1 并停
//   /proc/vimtu/sysinfo   一行:  cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz>
//   `name=` 里凡是 <0x20 或 >=0x7F 的字节一律写成 '?'（合成文件是 ASCII，应用侧按 ASCII 解析）。
//
// ==================== 边界（逐条实现过，别当口号）====================
//   * **不含任何写路径**：不动 VFS（open/read 的合成层在 syscall64.cpp 里，本文件只提供"渲染成
//     一串字节"这一个纯函数）、不写盘、不碰 fd 表、不改进程表 / 任务表 / 页池 / 堆的**任何**状态，
//     也不碰 KPTI 的页表选择 —— 全是 const 视角的读取。
//   * **不分配内存**：没有 kmalloc_64，没有全局数组（最大缓冲是函数内的 40 字节 token 缓冲）。
//   * **不打串口日志**：渲染会被任务管理器每秒轮询，任何日志都会把串口刷爆。
//   * **freestanding**：不 include <string.h>/<stdio.h>/<stdlib.h>；u64 -> 十进制 / 十六进制
//     是本文件自带的 12 行小工具（风格参照 kernel/syscall64.cpp:946 的 lx64_proc_u64）。
//   * 对 proc64 / task64 / gui64 的取数一律 **weak 引用**（安装介质内核不链那三个 .cpp ——
//     那时这些符号是 0，本文件如实返回 0 / 占位值，绝不假装有数据）。
#pragma once

// ==================== 上限（字节预算；与契约里的"上限 N 字节"是同一个数）====================
#define VIMTUF64_MIN_CAP64      8u      // 小于它一律 -1（连一个最短 token + 结尾 NUL 都装不下）
#define VIMTUF64_TASKS_CAP64    64u     // /proc/vimtu/tasks   最坏 36 B
#define VIMTUF64_PROC_CAP64     128u    // /proc/vimtu/proc<i> 契约上限 128 B
#define VIMTUF64_SYSINFO_CAP64  128u    // /proc/vimtu/sysinfo 最坏 96 B
#define VIMTUF64_MEMINFO_CAP64  512u    // /proc/vimtu/meminfo 契约上限 512 B
#define VIMTUF64_TRUNC_LINE64   8u      // "trunc=1\n"（512 B 预算里固定预留这 8 字节）
#define VIMTUF64_HW_CAP64       512u    // /proc/vimtu/hw      第四十五批
#define VIMTUF64_DISPLAY_CAP64  256u    // /proc/vimtu/display 第四十五批
#define VIMTUF64_AUDIO_CAP64    256u    // /proc/vimtu/audio   第四十五批
#define VIMTUF64_STATE_CAP64    192u    // /proc/vimtu/state   第四十五批
#define VIMTUF64_SESSION_CAP64  128u    // /proc/vimtu/session 第四十六批
#define VIMTUF64_UPDATE_CAP64   256u    // /proc/vimtu/update  第四十六批
#define VIMTUF64_PRELOAD_CAP64  384u    // /proc/vimtu/preload 第四十六批
#define VIMTUF64_STORE_CAP64    128u    // /proc/vimtu/store   第四十六批
#define VIMTUF64_USERS_CAP64    192u    // /proc/vimtu/users   第四十六批
#define VIMTUF64_SYSLOG_CAP64   192u    // /proc/vimtu/syslog  第四十六批
#define VIMTUF64_DMESG_CAP64    192u    // /proc/vimtu/dmesg   第四十六批
#define VIMTUF64_DISP_CAP64     128u    // /proc/vimtu/disp<i> 第四十七批（逐行）
#define VIMTUF64_PCI_CAP64      160u    // /proc/vimtu/pci<i>  第四十七批（逐行）
#define VIMTUF64_MOD_CAP64      128u    // /proc/vimtu/mod<i>  第四十七批（逐行）
#define VIMTUF64_SYSLOGLINE_CAP64 192u  // /proc/vimtu/syslog<i> 第四十八批（逐行）
#define VIMTUF64_DMESGLINE_CAP64  256u  // /proc/vimtu/dmesg<i>  第四十八批（逐行）

// ==================== 四个渲染入口 ====================
// 返回：写入 out 的字节数（>= 0，已含结尾 NUL 之前的全部内容，不含 NUL 本身）；
//       -1 = 参数非法（out 为空 / cap < VIMTUF64_MIN_CAP64 / slot 越界）。
// 全部只读、无分配、无 libc、无日志、无副作用；可以任意上下文调用（内部只做逐槽只读扫描）。
#ifdef __cplusplus
extern "C" {
#endif

// /proc/vimtu/tasks：n = 任务表状态 ∈ {READY,RUNNING,SLEEP} 的槽数；
//                    procs = 进程表状态 ∈ {READY,RUNNING,SLEEP} 的槽数；
//                    max = 表上限（TASK64_MAX == PROC64_MAX == 128）。
int vimtu_tasks64(char* out, unsigned cap);

// /proc/vimtu/proc<slot>：slot = 0..127；该槽不存活（空槽 / 没有进程表）返回 0 且**不写内容**。
int vimtu_procslot64(int slot, char* out, unsigned cap);

// /proc/vimtu/meminfo：首行 + 每 owner 一行；超过 512 B 时最后一行是 trunc=1。
int vimtu_meminfo64(char* out, unsigned cap);

// /proc/vimtu/sysinfo：一行整机状态（cpu 百分比 / 帧率 / 窗口数 / tick / 中断数 / PIT 频率）。
int vimtu_sysinfo64(char* out, unsigned cap);

// ==================== 第四十五批：/proc/vimtu/{hw,display,audio,state}（只读合成面第一刀）====
// 全部只读、无分配、无 libc、无日志、无副作用；数据源全是既有 POD getter（弱引用，安装介质内核不链这些模块时如实 0/占位）。
// /proc/vimtu/hw      一行: hw magic=<0|1> [vendor= brand= cores= hv= pci= scanned= ide= storage= net= vga= disks=]
// /proc/vimtu/display 一行: display [w= h= bpp= mode_num= modes= refresh= src= edid= match= init= fb=] 或 display ready=0
// /proc/vimtu/audio   一行: audio found=<0|1> [ready= codecs= loc=<b>:<d>.<f> vol= mute= outs= sel= out<0..3>= runs= bytes=]
// /proc/vimtu/state   一行: state=<STATE> gen= modules= failed= health=<UP|DEGRADED|DOWN>
int vimtu_hw64(char* out, unsigned cap);
int vimtu_display64(char* out, unsigned cap);
int vimtu_audio64(char* out, unsigned cap);
int vimtu_state64(char* out, unsigned cap);

// ==================== 第四十六批：/proc/vimtu/{session,update,preload,store,users,syslog,dmesg}（只读合成面第二刀）====
// 全部只读、无分配、无 libc、无日志、无副作用；数据源全是既有只读 getter（弱引用，安装介质内核不链这些模块时如实 0/占位）。
// /proc/vimtu/session 一行: session policy=<VOLATILE|PERSIST> apps=<n> open=<n> resets=<n> last=<name>
// /proc/vimtu/update  一行: update version=<x.y.z> applied=<ver|(none)> carrier=<vfs|raw|none> slot=<A|B|none> store_gen=<n> pending=/update.pending done=/update.done
// /proc/vimtu/preload 一行: preload runs=<n> glyphs_new=<n> glyph_cached=<n> cache_cap=<n> lru_cap=<n> cn_unique=<n> icons_cached=<n> ms_glyphs=<n> ms_total=<n> paint_before=<n> paint_after=<n>
// /proc/vimtu/store   一行: store keys=<n> slot=<A|B|none> carrier=<vfs|raw|none> gen=<n> max=64
// /proc/vimtu/users   一行: users count=<n> normal=<n> session=<name> euid=<n> gui=<name> last=<name>
// /proc/vimtu/syslog  一行: syslog lines=<n> ring=64 last=<最新一行>
// /proc/vimtu/dmesg   一行: dmesg lines=<n> ring=16384 text_max=160 buffered=<n> head=<n> dropped=<n> trunc=<n> init=<0|1>
int vimtu_session64(char* out, unsigned cap);
int vimtu_update64(char* out, unsigned cap);
int vimtu_preload64(char* out, unsigned cap);
int vimtu_store64(char* out, unsigned cap);
int vimtu_users64(char* out, unsigned cap);
int vimtu_syslog64(char* out, unsigned cap);
int vimtu_dmesg64(char* out, unsigned cap);

// ==================== 第四十七批：/proc/vimtu/{disp<i>,pci<i>,mod<i>}（只读合成面第三刀：逐行族一）====
// 全部只读、无分配、无 libc、无日志、无副作用；数据源全是既有只读 getter（弱引用，安装介质内核不链这些模块时如实 0/占位）。
// 逐行族（返回：写入字节数 >= 0；越界 / 无数据返回 0 且不写内容（调用方写空文件）；-1 = 参数非法）：
// /proc/vimtu/disp<i> 第 i 行: disp i=<n> mode=0x<hex> w=<n> h=<n> bpp=<n>
// /proc/vimtu/pci<i>  第 i 行: pci i=<n> bus=<n> dev=<n> fn=<n> vendor=0x<hex> device=0x<hex> class=<n> subclass=<n> rev=<n>
// /proc/vimtu/mod<i>  第 i 行: mod i=<n> name=<name> state=<STATE> health=<UP|DEGRADED|unknown|DOWN>
int vimtu_disp64(int i, char* out, unsigned cap);
int vimtu_pci64(int i, char* out, unsigned cap);
int vimtu_mod64(int i, char* out, unsigned cap);

// ==================== 第四十八批：/proc/vimtu/{syslog<i>,dmesg<i>}（只读合成面第四刀 / 收束刀：逐行族二）====
// 全部只读、无分配、无 libc、无日志、无副作用；数据源全是既有只读 getter（弱引用）。
// 逐行族（返回：写入字节数 >= 0；越界 / 无数据返回 0 且不写内容（调用方写空文件）；-1 = 参数非法）：
// /proc/vimtu/syslog<i> 第 i 行: syslog i=<n> lines=<cnt> text=<第 i 行，i=0 最新；ASCII 净化，最长 119 字符>
// /proc/vimtu/dmesg<i>  第 i 行: dmesg i=<n> text=<第 i 行，i=0 最旧；含 [时间戳] 前缀；ASCII 净化>
int vimtu_syslogline64(int i, char* out, unsigned cap);
int vimtu_dmesgline64(int i, char* out, unsigned cap);

#ifdef __cplusplus
}
#endif
