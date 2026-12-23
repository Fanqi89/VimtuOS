// vimtufiles64.cpp - /proc/vimtu/{tasks,proc<i>,meminfo,sysinfo} 的**只读**渲染实现
//
// ==================== 为什么是这样（三条约束 -> 这个形状）====================
// 1) 目标读者是 **ring-3 任务管理器**：它拿不到内核指针、也没有内核页映射（KPTI 之后更没有），
//    所以进程表 / 任务表 / 页池与堆 / 整机状态只能由内核渲染成**纯文本**交给它。
// 2) 本内核的 /proc 是一层**合成树**（kernel/syscall64.cpp:920 起）：只认固定名字，没有目录枚举、
//    没有 /proc/<pid> 通配 —— 名字必须有限、可数、可拼。
// 3) 合成层单文件缓冲上限 LX64_PROC_MAX = 512 B（syscall64.cpp:927），而"一行一个进程"放不下
//    128 个槽（128 x ~90 B ≈ 11 KiB）—— 于是进程视图拆成 **/proc/vimtu/proc<i> 逐槽一文件**：
//    应用侧按 i = 0..127 逐个 open/read，读到 0 字节就是空槽。这也是本文件存在的全部理由。
//
// ==================== 只读边界（一句话：这里没有写路径）====================
//   * 不写盘 / 不碰 VFS 写路径 / 不改 fd 表 / 不改进程表、任务表、页池、堆的**任何**状态；
//   * 不碰 KPTI（不改页表、不切 CR3）—— 只读调用既有查询函数与既有全局计数；
//   * 不分配内存（无 kmalloc_64、无全局数组；最大缓冲是函数内的 48 B token 缓冲）；
//   * 不打串口日志（任务管理器每秒轮询，任何日志都会把串口刷爆）；
//   * freestanding：不 include <string.h>/<stdio.h>/<stdlib.h>，自己写 u64 -> 十进制 / 十六进制
//     （风格参照 kernel/syscall64.cpp:946 的 lx64_proc_u64 / :976 的 lx64_proc_put64）。
//
// ==================== 截断纪律 ====================
// 每一次写入前都判 `i + 需要 < cap`；装不下的 token **整段不写**（绝不写半个字段）：
// 应用侧按 ASCII 的 key=value 解析，"看起来合法但被切了一半的数字"比"缺一个字段"危险得多。
// 因此任何一行被截断时，截断点一定落在两个字段**之间**；被截断的行可能没有行尾 '\n'。
// meminfo 是唯一例外：它在 512 B 预算里**固定预留** 8 字节（"trunc=1\n"），保证截断时
// 最后一行一定是 `trunc=1`。
#include "vimtufiles64.h"

#include <stdint.h>

#include "proc64.h"      // Proc64Info / PROC64_MAX / PROC64_NAME_MAX / Proc64State（进程表快照）
#include "task64.h"      // Task64Info / TASK64_MAX / Task64State / 进程视角统计
#include "mem_64.h"      // page_count_*_64 / heap_*_64 / mem_owner_*_64 / MEM_OWNER_COUNT_64
#include "gui64.h"       // gui64_fps / gui64_cpu_busy_pct / gui64_window_count
#include "x86_64.h"      // g_ticks64 / g_irq_total64 / PIT_HZ_64
#include "hwinfo64.h"    // 第四十五批：HwInfo64 / hw_info64()（hw 只读合成）
#include "display64.h"    // 第四十五批：Disp64Info / display64_info64()（display 只读合成）
#include "hda64.h"        // 第四十五批：Hda64Info / hda64_info64()（audio 只读合成）
#include "sysstate64.h"   // 第四十五批：sysstate64_* getter（state 只读合成）

// ==================== 弱引用（安装介质内核不链 proc64.cpp / task64.cpp / gui64.cpp）==========
// ★ 名字必须与头文件**逐字一致**：这些都是 C++ 名字，差一个参数类型就是另一个符号 ——
//   弱引用会永远解析不到、静默变成 0（kernel/task64.h:222 记过这个坑）。
// ★ "先 include 头文件、再用 weak 重声明"是本仓库已验证过的写法：kernel/sig64.cpp:14-28
//   （clang 保留先声明的 weak 链接，nm 里是 'w'；链接到真实现时自然是强定义）。
int      proc64_info64(int idx, Proc64Info* out)               __attribute__((weak));
int      task_info64(int idx, Task64Info* out)                 __attribute__((weak));
int      task_slot_of_id64(uint32_t id)                        __attribute__((weak));
int      task64_proc_threads64(uint32_t main_task_id)          __attribute__((weak));
uint32_t task64_proc_cpu_permille64(uint32_t main_task_id)     __attribute__((weak));
uint32_t gui64_fps()                                           __attribute__((weak));
uint8_t  gui64_cpu_busy_pct()                                  __attribute__((weak));
int      gui64_window_count()                                  __attribute__((weak));
// ★ 第四十五批：/proc/vimtu/{hw,display,audio,state} 的 4 组数据源弱引用（安装介质不链这些模块 -> 0 -> 如实占位）
const HwInfo64*    hw_info64()                                    __attribute__((weak));
const Disp64Info*  display64_info64()                             __attribute__((weak));
int                display64_refresh_str64(char* out, int cap)    __attribute__((weak));
const char*        display64_src_name64(int src)                  __attribute__((weak));
const Hda64Info*   hda64_info64()                                 __attribute__((weak));
int                hda64_ready64()                                __attribute__((weak));
int                hda64_get_volume64()                           __attribute__((weak));
int                hda64_get_mute64()                             __attribute__((weak));
int                hda64_outputs64()                              __attribute__((weak));
int                hda64_get_output64()                           __attribute__((weak));
const char*        hda64_output_name64(int i)                     __attribute__((weak));
const char*        sysstate64_state_text64()                      __attribute__((weak));
uint32_t           sysstate64_generation64()                      __attribute__((weak));
int                sysstate64_module_count64()                    __attribute__((weak));
int                sysstate64_module_failed_count64()             __attribute__((weak));
const char*        sysstate64_health_text64()                     __attribute__((weak));

// mem_64.h 的那几个函数在 SRCS_CORE 里（kernel/mem64.cpp），两份内核都真实存在 —— 用强引用，
// 一旦链接配置错了就在构建期暴露，而不是静默显示 0 字节内存。

// ==================== 极小的写缓冲：一次写不完整就整段不写 ====================
struct VfW64 {
    char*    o;      // 调用方的缓冲（只写 [0, cap)，绝不越界）
    unsigned cap;    // 上限（已把结尾 NUL 的 1 字节算在内）
    unsigned i;      // 已写字节数
    unsigned full;   // 1 = 已经写不下：此后所有写入都被丢弃
};

static void vf_reset(VfW64* w, char* out, unsigned cap) {
    w->o    = out;
    w->cap  = cap;
    w->i    = 0;
    w->full = (out && cap) ? 0u : 1u;
    if (!w->full) out[0] = 0;
}

// 在已写好的前缀后面接着写（meminfo 的"整条一起提交/回滚"要用它，不能清缓冲）
static void vf_seed(VfW64* w, char* out, unsigned cap, unsigned i) {
    w->o    = out;
    w->cap  = cap;
    w->i    = i;
    w->full = (out && cap && i < cap) ? 0u : 1u;
}

static void vf_str(VfW64* w, const char* s) {
    if (w->full || !s) return;
    unsigned n = 0;
    while (s[n]) n++;
    if (n == 0) return;
    if (w->i + n >= w->cap) { w->full = 1; return; }   // 装不下：这一整段不写（不留半个 token）
    for (unsigned k = 0; k < n; k++) w->o[w->i + k] = s[k];
    w->i += n;
    w->o[w->i] = 0;
}

// u64 -> 十进制（NUL 结尾；b 至少 24 字节）
static void vf_fmt_dec(char* b, uint64_t v) {
    char t[24];
    unsigned n = 0;
    if (!v) t[n++] = '0';
    while (v && n < (unsigned)sizeof(t)) { t[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; }
    unsigned k = 0;
    while (n) b[k++] = t[--n];
    b[k] = 0;
}

// u64 -> 小写十六进制，**不带 0x**（调用方在 key 里自带 "0x"；NUL 结尾；b 至少 17 字节）
static void vf_fmt_hex(char* b, uint64_t v) {
    const char* H = "0123456789abcdef";
    char t[16];
    unsigned n = 0;
    if (!v) t[n++] = '0';
    while (v && n < (unsigned)sizeof(t)) { t[n++] = H[(unsigned)(v & 0xFu)]; v >>= 4; }
    unsigned k = 0;
    while (n) b[k++] = t[--n];
    b[k] = 0;
}

// key + 十进制值（拼在本地缓冲里**一次**写出：绝不出现"key 写了、值没写"的半截）
static void vf_kv_dec(VfW64* w, const char* key, uint64_t v) {
    if (w->full) return;
    char num[24];
    vf_fmt_dec(num, v);
    char t[48];
    unsigned k = 0;
    while (key[k] && k < 20u) { t[k] = key[k]; k++; }
    unsigned m = 0;
    while (num[m] && k < (unsigned)sizeof(t) - 1u) t[k++] = num[m++];
    t[k] = 0;
    vf_str(w, t);
}

// key（自带 "0x" 前缀）+ 十六进制值
static void vf_kv_hex(VfW64* w, const char* key, uint64_t v) {
    if (w->full) return;
    char num[24];
    vf_fmt_hex(num, v);
    char t[48];
    unsigned k = 0;
    while (key[k] && k < 20u) { t[k] = key[k]; k++; }
    unsigned m = 0;
    while (num[m] && k < (unsigned)sizeof(t) - 1u) t[k++] = num[m++];
    t[k] = 0;
    vf_str(w, t);
}

// key + **ASCII 化的字符串**：<0x20 或 >=0x7F 的字节一律写 '?'（契约：合成文件是纯 ASCII）
static void vf_kv_name(VfW64* w, const char* key, const char* name, unsigned maxlen) {
    if (w->full) return;
    char t[48];
    unsigned k = 0;
    while (key[k] && k < 20u) { t[k] = key[k]; k++; }
    unsigned m = 0;
    while (name && name[m] && m < maxlen && k < (unsigned)sizeof(t) - 1u) {
        unsigned char c = (unsigned char)name[m];
        t[k++] = (c < 0x20u || c >= 0x7Fu) ? '?' : (char)c;
        m++;
    }
    t[k] = 0;
    vf_str(w, t);
}

// ==================== /proc/vimtu/tasks ====================
// 一行：tasks n=<存活槽数> procs=<其中有进程上下文的数量> max=<表上限> ver=1
// 口径（写在文档里，应用组按这个断言）：
//   * n     = 任务表里 state ∈ {READY,RUNNING,SLEEP} 的槽数（FREE/DEAD 不算"存活"）；
//   * procs = 进程表里 state ∈ {READY,RUNNING,SLEEP} 的槽数（CPU-可运行的活进程上下文；
//             EXITED 僵尸与 FREE 空槽都不算）—— 每个活进程至少要有一条活任务，所以 procs <= n；
//   * max   = 表上限 TASK64_MAX（== PROC64_MAX，两侧共用这个容量，见 task64.h:33-39）。
// 数据源：task_info64()（task64.h:76）+ proc64_info64()（proc64.h:209），都是快照式只读。
int vimtu_tasks64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_TASKS_CAP64) ? VIMTUF64_TASKS_CAP64 : cap;

    uint64_t n = 0, procs = 0;
    if (task_info64) {
        for (int i = 0; i < TASK64_MAX; i++) {
            Task64Info ti;
            if (task_info64(i, &ti) == 0) continue;
            if (ti.state == TASK64_FREE || ti.state == TASK64_DEAD) continue;
            n++;
        }
    }
    if (proc64_info64) {
        for (int i = 0; i < PROC64_MAX; i++) {
            Proc64Info pi;
            if (proc64_info64(i, &pi) == 0) continue;
            if (pi.state == PROC64_FREE || pi.state == PROC64_EXITED) continue;
            procs++;
        }
    }

    VfW64 w;
    vf_reset(&w, out, lim);
    vf_str(&w, "tasks");
    vf_kv_dec(&w, " n=", n);
    vf_kv_dec(&w, " procs=", procs);
    vf_kv_dec(&w, " max=", (uint64_t)TASK64_MAX);
    vf_str(&w, " ver=1\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/proc<slot> ====================
// 一行（上限 128 B）：
//   pid= ppid= st= task= thr= cpu= ticks= sw= cr3=0x pages= name=<ASCII>
// 数据源 / 口径：
//   pid/ppid/st/task/pages/cr3/name = Proc64Info（proc64.h:89-100，值拷贝，无内部指针）
//   thr    = task64_proc_threads64(task_id)        （task64.h:198：绑定到同一进程的任务数）
//   cpu    = task64_proc_cpu_permille64(task_id)   （task64.h:199：千分比，内核侧已截断到 1000）
//   ticks/sw = 该进程**主任务**的累计 tick / 被切入次数（task_slot_of_id64 + task_info64，
//             即 task64.h:226 / :76）。进程级没有独立的 tick/switch 计数器 —— 这是既有口径里
//             最接近"这个进程跑了多少"的真值，取不到（主任务已回收）时如实写 0。
// 该槽不存活（空槽 / 没有进程表）时返回 0 且**一个字节都不写**。
int vimtu_procslot64(int slot, char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    if (slot < 0 || slot >= PROC64_MAX) return -1;
    if (!proc64_info64) return 0;                       // 没有进程表（安装介质内核）：该槽不存活

    Proc64Info in;
    if (proc64_info64(slot, &in) == 0) return 0;        // 空槽：不写内容
    const unsigned lim = (cap > VIMTUF64_PROC_CAP64) ? VIMTUF64_PROC_CAP64 : cap;

    uint64_t thr = 0, cpu = 0, ticks = 0, sw = 0;
    if (task64_proc_threads64)     thr = (uint64_t)task64_proc_threads64(in.task_id);
    if (task64_proc_cpu_permille64) cpu = (uint64_t)task64_proc_cpu_permille64(in.task_id);
    if (cpu > 1000u) cpu = 1000u;                       // 千分比口径上界（防御性钳位，不改状态）
    if (task_info64 && task_slot_of_id64) {
        const int ts = task_slot_of_id64(in.task_id);
        if (ts >= 0) {
            Task64Info ti;
            if (task_info64(ts, &ti) != 0) { ticks = ti.ticks; sw = ti.switches; }
        }
    }

    VfW64 w;
    vf_reset(&w, out, lim);
    vf_kv_dec(&w, "pid=", (uint64_t)in.pid);
    vf_kv_dec(&w, " ppid=", (uint64_t)in.ppid);
    vf_kv_dec(&w, " st=", (uint64_t)in.state);
    vf_kv_dec(&w, " task=", (uint64_t)in.task_id);
    vf_kv_dec(&w, " thr=", thr);
    vf_kv_dec(&w, " cpu=", cpu);
    vf_kv_dec(&w, " ticks=", ticks);
    vf_kv_dec(&w, " sw=", sw);
    vf_kv_hex(&w, " cr3=0x", in.cr3);
    vf_kv_dec(&w, " pages=", (uint64_t)in.pages);
    vf_kv_name(&w, " name=", in.name, (unsigned)(PROC64_NAME_MAX - 1));
    vf_str(&w, "\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/meminfo ====================
// 首行：pages total= free= heap_used= heap_total= ram_top=0x<hex>
//   total/free     = page_count_total_64() / page_count_free_64()   （mem_64.h:17 / :18，单位 = 4 KiB 页）
//   heap_used/total= heap_used_64() / heap_total_64()               （mem_64.h:24 / :25，单位 = 字节）
//   ram_top        = mem_pool_end_64()                              （mem_64.h:254，页池物理上界**地址**）
// 其后每行：owner name=<名称> bytes=<n>
//   owner 名称 = mem_owner_name_64(i)（mem_64.h:44，实现 mem64.cpp:403-408，最长 "terminal"/"settings"）
//   bytes      = mem_owner_bytes_64(i)（mem_64.h:43，该归属当前占用的堆字节数）
//   条目数     = MEM_OWNER_COUNT_64 = 8（mem_64.h:39；**没有** mem_owner_count_64() 这个函数）
// 截断：512 B 预算里预留 8 B 给 "trunc=1\n"；某一条整行放不下就**整条不写**，改用 trunc=1 收尾。
int vimtu_meminfo64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim  = (cap > VIMTUF64_MEMINFO_CAP64) ? VIMTUF64_MEMINFO_CAP64 : cap;
    const unsigned body = (lim > VIMTUF64_TRUNC_LINE64) ? (lim - VIMTUF64_TRUNC_LINE64) : lim;

    VfW64 w;
    vf_reset(&w, out, body);
    vf_str(&w, "pages");
    vf_kv_dec(&w, " total=", page_count_total_64());
    vf_kv_dec(&w, " free=", page_count_free_64());
    vf_kv_dec(&w, " heap_used=", heap_used_64());
    vf_kv_dec(&w, " heap_total=", heap_total_64());
    vf_kv_hex(&w, " ram_top=0x", mem_pool_end_64());
    // ★ 第二十三批：ram = 物理内存总量（MiB）。为什么加：ring-3 的「关于」/「系统监视器」两个窗口
    //   在内核版里用 mem_total_ram_64() 直接显示"，而 ring-3 只能读合成文件 —— 不补这一格，
    //   搬过去就得把"物理内存"那行**悄悄删掉或换成页池**（那是降级，不是等价搬迁）。
    //   纯追加一个 token，键名解析的旧读者不受影响（taskmgr 只认它要的 key）。
    vf_kv_dec(&w, " ram=", mem_total_ram_64() / (1024ull * 1024ull));
    vf_str(&w, "\n");

    unsigned trunc = 0;
    for (int o = 0; o < MEM_OWNER_COUNT_64; o++) {
        if (w.full) { trunc = 1; break; }
        // 一整条先写到临时视图里：放得下才提交（回滚 = 把终止符写回原位置，缓冲内容无所谓）
        VfW64 t;
        vf_seed(&t, out, body, w.i);
        vf_str(&t, "owner");
        vf_kv_name(&t, " name=", mem_owner_name_64(o), 16u);
        vf_kv_dec(&t, " bytes=", mem_owner_bytes_64(o));
        vf_str(&t, "\n");
        if (t.full) { trunc = 1; out[w.i] = 0; break; }
        w.i = t.i;
        out[w.i] = 0;
    }
    if (trunc) {
        // 用完整 lim（含预留的 8 B）写尾行：body = lim - 8 保证了它一定放得下
        VfW64 z;
        vf_seed(&z, out, lim, w.i);
        vf_str(&z, "trunc=1\n");
        if (!z.full) { w.i = z.i; out[w.i] = 0; }
    }
    return (int)w.i;
}

// ==================== /proc/vimtu/sysinfo ====================
// 一行：cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz>
//   cpu   = gui64_cpu_busy_pct()   （gui64.h:188，外壳忙占比百分比，纯 getter，不采样）
//   fps   = gui64_fps()            （gui64.h:187，外壳实测帧率）
//   wins  = gui64_window_count()   （gui64.h:157，当前窗口数）
//   ticks = g_ticks64              （x86_64.h:109，PIT 250Hz 的累计 tick）
//   irq   = g_irq_total64          （x86_64.h:110，累计中断次数）
//   pit   = PIT_HZ_64              （x86_64.h:98，= 250）
// 注意 `pct` 是**字面量单位标记**（按契约逐字输出，没有值）；解析方按"空格分隔的 token"读即可。
int vimtu_sysinfo64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_SYSINFO_CAP64) ? VIMTUF64_SYSINFO_CAP64 : cap;

    uint64_t cpu = gui64_cpu_busy_pct ? (uint64_t)gui64_cpu_busy_pct() : 0u;
    if (cpu > 100u) cpu = 100u;
    uint64_t fps  = gui64_fps ? (uint64_t)gui64_fps() : 0u;
    uint64_t wins = 0;
    if (gui64_window_count) {
        const int c = gui64_window_count();
        wins = (c > 0) ? (uint64_t)c : 0u;
    }

    VfW64 w;
    vf_reset(&w, out, lim);
    vf_kv_dec(&w, "cpu=", cpu);
    vf_str(&w, " pct");
    vf_kv_dec(&w, " fps=", fps);
    vf_kv_dec(&w, " wins=", wins);
    vf_kv_dec(&w, " ticks=", (uint64_t)g_ticks64);
    vf_kv_dec(&w, " irq=", (uint64_t)g_irq_total64);
    vf_kv_dec(&w, " pit=", (uint64_t)PIT_HZ_64);
    vf_str(&w, "\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/hw（第四十五批） ====================
// 一行：hw magic=1 vendor=<ASCII> brand=<ASCII> cores=<n> hv=<ASCII>
//        pci=<count> scanned=<n> ide=<n> storage=<n> net=<n> vga=<n> disks=<n>
// 数据源：hw_info64()（hwinfo64.h:113，纯 POD 指针；结构见 :89-95）—— 无锁、无分配、无日志。
// 未初始化（magic != HW64_INFO_MAGIC）或没有 hwinfo64（安装介质 / 弱符号缺）-> `hw magic=0\n`。
int vimtu_hw64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_HW_CAP64) ? VIMTUF64_HW_CAP64 : cap;
    VfW64 w;
    vf_reset(&w, out, lim);
    vf_str(&w, "hw");
    const HwInfo64* hw = hw_info64 ? hw_info64() : nullptr;
    if (!hw || hw->magic != HW64_INFO_MAGIC) {
        vf_str(&w, " magic=0\n");
        return (int)w.i;
    }
    vf_str(&w, " magic=1");
    vf_kv_name(&w, " vendor=", hw->cpu.vendor, 12u);
    vf_kv_name(&w, " brand=", hw->cpu.brand, 28u);
    vf_kv_dec(&w, " cores=", (uint64_t)hw->cpu.cores);
    vf_kv_name(&w, " hv=", hw->cpu.hypervisor, 12u);
    vf_kv_dec(&w, " pci=", (uint64_t)hw->pci.count);
    vf_kv_dec(&w, " scanned=", (uint64_t)hw->pci.scanned);
    vf_kv_dec(&w, " ide=", (uint64_t)hw->pci.ide);
    vf_kv_dec(&w, " storage=", (uint64_t)hw->pci.storage);
    vf_kv_dec(&w, " net=", (uint64_t)hw->pci.net);
    vf_kv_dec(&w, " vga=", (uint64_t)hw->pci.vga);
    vf_kv_dec(&w, " disks=", (uint64_t)hw->disk_count);
    vf_str(&w, "\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/display（第四十五批） ====================
// 一行：display w=<n> h=<n> bpp=<n> mode_num=<n> modes=<n> refresh=<hz|unknown> src=<name>
//        edid=<edid_x10> match=<0|1> init=<0|1> fb=<0|1>
// 数据源：display64_info64()（display64.h:78，POD 静态 g_info）；refresh 串 = display64_refresh_str64()（:83）；
//         src 名 = display64_src_name64()（:90）。无 display64（弱符号缺）-> `display ready=0\n`。
int vimtu_display64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_DISPLAY_CAP64) ? VIMTUF64_DISPLAY_CAP64 : cap;
    VfW64 w;
    vf_reset(&w, out, lim);
    const Disp64Info* di = display64_info64 ? display64_info64() : nullptr;
    if (!di) {
        vf_str(&w, "display ready=0\n");
        return (int)w.i;
    }
    char hz[16];
    hz[0] = 0;
    if (display64_refresh_str64) (void)display64_refresh_str64(hz, (int)sizeof(hz));
    const char* sn = display64_src_name64 ? display64_src_name64(di->src) : nullptr;
    if (!sn || !sn[0]) sn = "none";
    vf_str(&w, "display");
    vf_kv_dec(&w, " w=", (uint64_t)(di->w > 0 ? di->w : 0));
    vf_kv_dec(&w, " h=", (uint64_t)(di->h > 0 ? di->h : 0));
    vf_kv_dec(&w, " bpp=", (uint64_t)(di->bpp > 0 ? di->bpp : 0));
    vf_kv_dec(&w, " mode_num=", (uint64_t)di->mode_num);
    vf_kv_dec(&w, " modes=", (uint64_t)(di->mode_count > 0 ? di->mode_count : 0));
    vf_str(&w, " refresh=");
    vf_str(&w, hz[0] ? hz : "unknown");
    vf_kv_name(&w, " src=", sn, 12u);
    vf_kv_dec(&w, " edid=", (uint64_t)(di->edid_x10 > 0 ? di->edid_x10 : 0));
    vf_kv_dec(&w, " match=", (uint64_t)(di->edid_match ? 1u : 0u));
    vf_kv_dec(&w, " init=", (uint64_t)(di->init_done ? 1u : 0u));
    vf_kv_dec(&w, " fb=", (uint64_t)(di->from_fb ? 1u : 0u));
    vf_str(&w, "\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/audio（第四十五批） ====================
// 一行：audio found=1 ready=<0|1> codecs=<n> loc=<bus>:<dev>.<fn> vol=<n> mute=<0|1>
//        outs=<n> sel=<n> out0=<name> out1=<name> out2=<name> out3=<name> runs=<n> bytes=<n>
// 数据源：hda64_info64()（hda64.h:77，永远非空、未初始化时 found=0）+ hda64_ready64()（:76）+
//         hda64_get_volume64()（:94）/ hda64_get_mute64()（:96）/ hda64_outputs64()（:97）/
//         hda64_get_output64()（:99）/ hda64_output_name64()（:98）—— 全为只读 getter。
int vimtu_audio64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_AUDIO_CAP64) ? VIMTUF64_AUDIO_CAP64 : cap;
    VfW64 w;
    vf_reset(&w, out, lim);
    const Hda64Info* h = hda64_info64 ? hda64_info64() : nullptr;
    if (!h || !h->found) {
        vf_str(&w, "audio found=0\n");
        return (int)w.i;
    }
    vf_str(&w, "audio found=1");
    vf_kv_dec(&w, " ready=", (uint64_t)((hda64_ready64 && hda64_ready64() == 1) ? 1u : 0u));
    vf_kv_dec(&w, " codecs=", (uint64_t)(h->codecs > 0 ? h->codecs : 0));
    {
        char nb[24];
        vf_str(&w, " loc=");
        vf_fmt_dec(nb, (uint64_t)h->bus);   vf_str(&w, nb);
        vf_str(&w, ":");
        vf_fmt_dec(nb, (uint64_t)h->dev);   vf_str(&w, nb);
        vf_str(&w, ".");
        vf_fmt_dec(nb, (uint64_t)h->fn);    vf_str(&w, nb);
    }
    const int vol = hda64_get_volume64 ? hda64_get_volume64() : 0;
    vf_kv_dec(&w, " vol=", (uint64_t)(vol < 0 ? 0 : (vol > 100 ? 100 : vol)));
    vf_kv_dec(&w, " mute=", (uint64_t)((hda64_get_mute64 && hda64_get_mute64() == 1) ? 1u : 0u));
    const int outs = hda64_outputs64 ? hda64_outputs64() : 0;
    const int outs_n = (outs < 0) ? 0 : (outs > HDA64_MAX_OUT ? HDA64_MAX_OUT : outs);
    vf_kv_dec(&w, " outs=", (uint64_t)outs_n);
    const int sel = hda64_get_output64 ? hda64_get_output64() : 0;
    vf_kv_dec(&w, " sel=", (uint64_t)(sel < 0 ? 0 : sel));
    for (int i = 0; i < outs_n; i++) {
        char key[8];
        key[0] = ' '; key[1] = 'o'; key[2] = 'u'; key[3] = 't'; key[4] = (char)('0' + i); key[5] = '='; key[6] = 0;
        const char* nm = hda64_output_name64 ? hda64_output_name64(i) : nullptr;
        vf_kv_name(&w, key, nm ? nm : "?", 15u);
    }
    vf_kv_dec(&w, " runs=", (uint64_t)h->runs);
    vf_kv_dec(&w, " bytes=", (uint64_t)h->bytes);
    vf_str(&w, "\n");
    return (int)w.i;
}

// ==================== /proc/vimtu/state（第四十五批） ====================
// 一行：state=<STATE> gen=<n> modules=<n> failed=<n> health=<UP|DEGRADED|DOWN>
// 数据源：sysstate64_state_text64()（sysstate64.h:89）/ sysstate64_generation64()（:90）/
//         sysstate64_module_count64()（:91）/ sysstate64_module_failed_count64()（:92）/
//         sysstate64_health_text64()（:100）—— 全为只读 getter。
int vimtu_state64(char* out, unsigned cap) {
    if (!out || cap < VIMTUF64_MIN_CAP64) return -1;
    const unsigned lim = (cap > VIMTUF64_STATE_CAP64) ? VIMTUF64_STATE_CAP64 : cap;
    VfW64 w;
    vf_reset(&w, out, lim);
    const char* st = sysstate64_state_text64 ? sysstate64_state_text64() : nullptr;
    if (!st || !st[0]) {
        vf_str(&w, "state none\n");
        return (int)w.i;
    }
    const char* ht = sysstate64_health_text64 ? sysstate64_health_text64() : nullptr;
    if (!ht || !ht[0]) ht = "unknown";
    vf_kv_name(&w, "state=", st, 12u);
    vf_kv_dec(&w, " gen=", (uint64_t)(sysstate64_generation64 ? sysstate64_generation64() : 0u));
    {
        const int mc = sysstate64_module_count64 ? sysstate64_module_count64() : 0;
        vf_kv_dec(&w, " modules=", (uint64_t)(mc < 0 ? 0 : mc));
    }
    {
        const int mf = sysstate64_module_failed_count64 ? sysstate64_module_failed_count64() : 0;
        vf_kv_dec(&w, " failed=", (uint64_t)(mf < 0 ? 0 : mf));
    }
    vf_kv_name(&w, " health=", ht, 10u);
    vf_str(&w, "\n");
    return (int)w.i;
}
