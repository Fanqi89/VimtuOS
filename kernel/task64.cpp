// task64.cpp - VimtuOS 64 位内核任务与调度器（时间片轮转 + 真实抢占）
//
// 与 32 位 kernel/task.cpp 的关系：
//   32 位那份是完整的任务系统（进程/线程/信号量），但它绑死 32 位中断帧与 32 位内联汇编，
//   64 位构建不编它。本文件是 64 位从零实现的最小可用调度器：任务表 + 轮转 + 睡眠 + 退出回收。
//
// 切换是怎么发生的（一句话）：
//   IRQ0(PIT 250Hz) -> isr_stubs64.asm 压出 0xD0 字节中断帧 -> isr_handler64
//   -> pic_eoi(0) -> schedule64(帧指针) -> [本文件]存帧 / 选下一个 / task_switch_iret64(下一个的帧)
//   下一个任务的帧被 task_switch_iret64 抬栈 iretq 恢复，于是"从它上次被打断的地方继续跑"。
//
// ★ 三条必须记住的约束：
//   1) 帧布局只有一份权威定义（isr_stubs64.asm 顶部）。本文件构造初始帧时逐字段对齐：
//      0x00 gs/fs/es/ds -> 0x10，0x20..0x90 GPR，0x98 int_no，0xA0 err，
//      0xA8 rip，0xB0 cs(=0x08)，0xB8 rflags(IF=1)，0xC0 rsp，0xC8 ss。
//   2) 新任务的 rsp 必须满足 System V 对齐（进入函数时 rsp % 16 == 8）：
//      栈顶先 16 字节对齐再减 8。
//   3) 只允许在**任务上下文**（不是中断上下文）里 kfree_64：中断里只把死任务挂到
//      待回收队列，真正的 kfree 放到 task_yield64() 里做（避免在中断中动内核堆）。
#include "task64.h"
#include "debug64.h"
#include "mem_64.h"
#include "usb64.h"      // USB 主机（UHCI）：kusb 内核线程只调 usb64_poll64()
#include "syscall64.h"  // g_syscall64_kstack64：SYSCALL 入口专用栈顶（每任务一份，见 task_apply_ctx64）
#include "sig64.h"      // ★ A4-5：信号投递钩子（IRQ0 出口 —— 纯用户态死循环也能收到信号）
#include "r3drv64.h"    // ★ v0.9.33：ring3 驱动服务监督器（kheart 线程里推进状态机）
// ★ v0.9.39：ITIMER_REAL / alarm() 的到期扫描（kheart 的 16 Hz 切片里调）。
//   只前向声明而不 include proc64.h：task64 与 proc64 是两条互不包含的编译单元，
//   这里只需要一个函数符号（定义在 proc64.cpp，那里才有 Proc64 私有结构）。
void proc64_itimer_tick64();
// ★ 本批：协作式终止的安全点要走的退出**统一门控**（定义在 proc64.cpp）。
//   本文件只链进系统内核（SRCS_OS），而 proc64.cpp 也在那里 —— 强引用是安全的；
//   **链接名必须逐字一致**（proc64.h 里同样是 C++ 名字，没有 extern "C"）。
void proc64_thread_exit64(uint32_t rc, uint32_t death_sig);
// ★ 本批（任务 1）：ppid=0 的孤儿进程没有父进程 wait4，槽位只能由内核自己收。
//   定义在 proc64.cpp（**C++ 链接名**，与 proc64.h 逐字一致：`int proc64_reap_orphans64(void)`）。
//   weak：task64.cpp 单独链接做单元测试时不该被硬依赖卡住（安装介质内核里本文件根本不编）。
int proc64_reap_orphans64(void) __attribute__((weak));
// ★ 本批：协作式终止的**兜底收尾**（定义在 proc64.cpp，同一个 C++ 链接名 —— 与 proc64.h 逐字一致）。
//   为什么需要它：kill_req 之后"谁是最后一个线程"不可判定（组长常最先退），others>0 的分支只把
//   退出语义记进 p->exit_pending；真正的进程收尾必须由这里（任务上下文、≈256 ms 一拍）在
//   "确实没有活任务"时补上。weak 纪律与上面那条相同。
int proc64_finish_pending_exits64(void) __attribute__((weak));
// ★ 本批（①）：**强杀也要在进程上记账**（定义在 proc64.cpp，C++ 链接名 —— 与 proc64.h 逐字一致）。
//   为什么需要：task64_force_dead64 把"到不了安全点"的任务强杀置 DEAD 之后，若没有人置
//   p->exit_pending，兜底收尾（proc64_finish_pending_exits64）的判据永远不成立 ——
//   进程停在非 EXITED，wait4 一直等、Proc64 槽泄漏（纯 ring3 自旋线程的典型后果）。
//   weak 纪律与上面两条相同：安装介质内核不链 proc64.cpp；task64.cpp 单独链接做单测时也不该被硬依赖卡住。
//   ★ 链接名：proc64.h 里没有 extern "C"，这里也**不能**加（加了弱引用就永远解析不到，静默变 0）。
int proc64_note_exit_pending64(void* proc, uint32_t code) __attribute__((weak));
#include "vmware64.h"   // ★ v0.9.37：VMware 呈现心跳（kheart 线程按时把整屏标脏）
#include "futex64.h"    // ★ 本批：任务被回收时摘掉它的 futex 等待槽（否则槽位泄漏）
#include "kpti64.h"     // ★ v0.14.1：KPTI64_BASE / kpti64_idt_va64 —— frame probe 的共享区白名单

// ==================== ring3 槽位状态清理钩子（批次 B：缺陷根治）====================
// usermode64.cpp 的 in_ring3 是**按任务槽位**的位图；ring3 进程被 kill 时不会从
// user64_enter64 正常返回，位就永远留在那个槽上 -> 复用该槽的新任务进 ring3 会失败
// （[USER64] enter FAILED reason=2）。所以任务被强杀/退出/回收时，必须把该槽的
// ring3 状态清干净（位 + 每任务保存区），这就是本文件四处调用点的唯一目的：
//   task_kill64（标记 DEAD）/ task_drain_reap（真正回收）/ task_exit64（自杀）/ task64_force_remove64。
// 用 weak 引用：安装介质内核不链 task64.cpp（这条无所谓），而反过来 task64.cpp 单独链接
// 做单元测试时也不该被硬依赖卡住；判空后调用即可。
extern "C" void user64_slot_release64(int slot) __attribute__((weak));
static inline void task64_release_ring3_slot64(int slot) {
    if (user64_slot_release64) user64_slot_release64(slot);
}

// ==================== 任务表 ====================
struct Task64 {
    uint64_t frame;          // 保存的中断帧指针（0 = 未启动/已死）
    uint64_t stack_base;     // 内核栈底（kmalloc_64 分配的连续内存）
    uint64_t stack_top;      // 内核栈顶（已按 ABI 对齐）
    uint64_t ticks;          // 累计运行的 tick 数
    uint64_t switches;       // 被切入次数
    uint64_t wake_tick;      // SLEEP 状态下的唤醒 tick
    void   (*entry)(void*);
    void*    arg;
    uint32_t id;
    uint32_t state;
    uint32_t slice_left;
    uint32_t started;
    uint32_t quiet;          // 1 = 压力子任务（create/exit/reap 都不打日志，见 kstress 段）
    // 批次 A 后半：每任务时间片 + 关键任务标志（32 位 task.cpp 的 slice_ticks / critical）
    uint32_t slice_ticks;    // 本任务的时间片（tick）；默认 TASK64_SLICE_TICKS，task64_set_slice64 可改
    uint32_t critical;       // 1 = 关键任务：task_kill64 拒绝（打点 reason=critical）
    void*    proc;           // 拥有本任务的进程（0 = 纯内核线程；批次 C 新增）
    uint64_t mm_cr3;         // 切到这个任务时要装载的 CR3（0 = 内核地址空间；proc64 算好）
    uint64_t mm_fs_base;     // IA32_FS_BASE（TLS）：进程私有的 FS 基址（0 = 内核默认）
    uint64_t mm_gs_base;     // ★ v0.9.45（W2）IA32_GS_BASE：Windows PE 的 TEB 基址
    uint64_t syscall_kstack; // SYSCALL 入口专用栈顶（= stack_top - 4KB；任务 0 / 无则 0）
    // ★ 本批（线程 + 真 futex）：线程语义与 futex 等待队列要用的四个字段。
    //   清零口径：task_init64 的 tz_memset(g_tasks) 与 task_create_ex64 的 tz_memset(t) 已经把它们
    //   清 0（新槽从 TASK64_FREE 起），create 里再显式写一遍是"不依赖 memset 顺序"的保险。
    uint64_t clear_child_tid;   // 线程退出时要清零（并 FUTEX_WAKE 1）的用户 VA；0 = 没有（clone ctid / 218）
    uint32_t is_thread;         // 1 = clone(CLONE_THREAD) 出来的线程（不是进程组长）
    uint32_t want_group_exit;   // 1 = 本任务按 exit_group(231) 退出（先杀同 proc 兄弟再走门控）
    // ★ 本批：**协作式终止**（真缺陷修复；完整说明见 task64.h 那一整段）。
    //   kill_req = 有人请求本任务自杀；真正的退栈发生在它自己的上下文里（安全点），
    //   在那之前回收路径**不许**碰它的内核栈。kill_deadline_tick = 兜底截止（0 = 没有请求）。
    //   kill_forced = 1 表示"没能协作退栈，只能硬收 TCB"，回收路径据此**跳过 kfree 内核栈**。
    uint32_t kill_req;
    uint32_t kill_forced;
    uint64_t kill_deadline_tick;
    // ★ 本批（②）：强杀的**有界延迟栈回收**期（g_ticks64 的相对值；0 = 没排期）。
    //   强杀时置 = 现在 + TASK64_RECLAIM_GRACE_TICKS64（2 秒）；task_drain_reap 到点之后才
    //   kfree 那块 32 KiB 内核栈与 mt 帧块，并打 `[TASK64] stack reclaim …`。
    uint32_t stack_reclaim_tick;
    void*    mt;                // mt64 的帧块（MtFrame64*，内核堆分配；回收路径 kfree）
    // ★ A3 下半：FPU/xmm 上下文（fxsave64 区，512 字节，必须 16 字节对齐 —— 见文件里
    //   task64_fpu_* 那一整段：为什么必须做、在哪两处保存/恢复、怎么证明互不污染）
    uint8_t  fpu_area[512] __attribute__((aligned(16)));
    uint32_t fpu_valid;      // 1 = fpu_area 里是这个任务的有效现场（0 = 从没用过 FPU）
    char     name[TASK64_NAME_MAX];
};

static Task64   g_tasks[TASK64_MAX];
static int      g_cur          = -1;      // 当前任务槽位下标
static bool     g_sched_on     = false;   // 抢占开关（task_start64 后为 true）
static uint64_t g_switch_total = 0;
static uint64_t g_next_id      = 1;
static uint32_t g_task_count   = 0;

// 待回收队列：中断里挂名，任务上下文里真正 kfree（见文件头约束 3）
static int g_reap_slot[TASK64_MAX];
static int g_reap_count = 0;

// ==================== 任务退出压力路径的计数与自增助手 ====================
// 为什么放在这里：task_drain_reap（上面）要用回收计数；真正的压力线程在文件下部（kstress）。
// 说明与串口证据格式见 kstress 那一段。
#ifndef VIMTU_INSTALLER_MEDIA
static volatile uint64_t g_stress_spawn     = 0;        // 已创建
static volatile uint64_t g_stress_done      = 0;        // 已跑到 task_exit64
static volatile uint64_t g_stress_reap      = 0;        // 已回收（quiet 的压力子任务）
static volatile uint32_t g_stress_target    = 200;      // 一轮要跑多少个短命任务
static volatile uint64_t g_stress_pad_iters = 200000;   // 放大镜自旋上界（kstress 启动时标定）
static inline void stress_inc64(volatile uint64_t* p) {
    __asm__ volatile("lock incq %0" : "+m"(*p) : : "memory");   // 多任务并发自增：单核也要原子
}

// ★ 压力放大镜（只为让"回收路径被抢占"这条竞态在验收里稳定复现）：
//   修复前 task_drain_reap 的临界区是 IF=1 的，"判完状态 -> kfree/memset"之间可能被 PIT 切走；
//   这段自旋把那个窗口拉长到 ~8 个 tick，别的任务几乎必然在这期间把同一个槽处理掉 —— 于是
//   过期的那半截会二次释放 / 重复减 g_task_count（不放大时这条竞态要很多次回收才撞上一次）。
//   修复后临界区在 cli 保护里（IF=0），这里**直接返回**：正常系统零开销、也不延长关中断时间。
static void stress_reap_pad64(void) {
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0" : "=r"(fl));
    if (!(fl & 0x200ULL)) return;                        // IF=0（修复后的形态）：不放大
    volatile uint64_t spin = 0;
    const uint64_t t0 = g_ticks64;
    while (spin < g_stress_pad_iters && g_ticks64 - t0 < 8) spin++;
}
#endif

// 内置内核线程的计数（任务管理器 / 验收脚本用）
static volatile uint64_t g_heart_beats = 0;
static volatile uint64_t g_work_iters  = 0;

// ==================== TSS.rsp0 维护（ring3 能回来靠它）====================
// 为什么必须维护：ring3 -> ring0 的中断/系统调用切栈时，CPU 用的是 TSS.rsp0，
// 不是当前任务的栈指针。所以**每次切到一个任务之前**都必须把 rsp0 指向那个任务
// 的内核栈顶；否则用户在 ring3 跑的时候来了中断，CPU 会把帧压到上一个任务的栈上
// （轻则踩栈，重则三重故障）。
// 任务 0（kmain）直接用引导期内核栈，stack_base/stack_top 都是 0，没有登记栈顶，
// 用下面的常量做它的 rsp0：
//   来源 = kernel/x86_64.cpp 的 tss_init64(0x80000) 现场值（M1 起就用的安全区）。
//   entry64.asm 把引导栈顶设为 0x7C000（向下生长），0x80000 在其上方 16KB，
//   所以从 0x80000 向下使用的这块栈不会碰到引导流程正在用的栈。
static const uint64_t TASK64_TASK0_RSP0 = 0x80000;
// 新任务的**内核 C 栈预留**（见 task_build_frame）：顶部留给 ring3 中断帧（0xD0）与
// SYSCALL 专用栈（0x1000），C 执行栈从 stack_top - 0x4000 起。
// ★ v0.7.6（真缺陷，指令级实测）：原来预留 0x2000 —— 于是 SYSCALL 处理器只有
//   0x2000-0x1000-0xD0 = 0xF30（≈3.9KB）可用。而 execve -> VFS -> 磁盘读
//   （dev_read_at -> ata_wait_drq_irq / ata_wait_done_irq）实测压到 stack_top-0x22A0（≈8.7KB），
//   处理器侧用了 4.5KB —— 正好盖住"从 ring3 回来"的返回地址槽，子进程 exit 后
//   ret 到 0x40 跳飞（[PANIC] cpu exception 6 rip=0x47）。预留 0x4000 后处理器有 12080B。
static const uint64_t TASK64_ENTRY_RSP_RESERVE = 0x4000;

static inline uint64_t task_rsp0_of(const Task64* t) {
    return t->stack_top ? t->stack_top : TASK64_TASK0_RSP0;
}

// ==================== 每进程地址空间的装载（与 TSS.rsp0 同一处）====================
// 为什么必须在这里：CR3 与 IA32_FS_BASE 都是**全局**的 CPU 状态；只有"切任务的那三处"
// （schedule64 / task_exit64 / task_start64）能保证"下一个任务跑起来之前"它们已装载好。
// proc64 只把值算好交进来（task_bind_proc64），本文件不认识 Proc64 结构 ——
// 因此既有任务语义 / 打点 / 回收竞态修复一行都不用动。
static uint64_t g_task64_kernel_cr364 = 0;   // 内核地址空间（task_init64 时读到的 CR3）
static uint64_t g_task64_cr3_active64 = 0;   // 当前装在 CR3 里的值（"相同就跳过"的缓存）
static uint64_t g_task64_fs_active64  = 0;   // 当前 IA32_FS_BASE（同一份缓存）
static uint64_t g_task64_gs_active64  = 0;   // ★ v0.9.45（W2）当前 IA32_GS_BASE

static inline uint64_t t64_rd_cr364() {
    uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v;
}
void task64_load_cr364(uint64_t cr3) {
    if ((cr3 & ~0xFFFULL) == (g_task64_cr3_active64 & ~0xFFFULL)) return;   // 同一个地址空间：不切
    // 切 CR3 会自动刷新非全局 TLB 项 + 分页结构缓存（用户页 PTE 都没打 PTE_GLOBAL），
    // 所以这里**不**额外 invlpg 全表（那会连内核自己的 TLB 一起冲掉，代价更大）。
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    g_task64_cr3_active64 = cr3;
}
void task64_load_fs_base64(uint64_t v) {
    if (v == g_task64_fs_active64) return;
    // IA32_FS_BASE(0xC0000100)：glibc 的 arch_prctl(ARCH_SET_FS) 写的就是它。
    __asm__ volatile("wrmsr" : : "c"(0xC0000100u), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
    g_task64_fs_active64 = v;
}
// ★ v0.9.45（W2）：IA32_GS_BASE(0xC0000101) —— Windows PE 的 TEB 基址。
//   为什么可以安全地按进程设置：本内核**不用 swapgs**、也**没有 per-CPU gs**
//   （见 kernel/syscall_entry64.asm 文件头第 37 行与 syscall64.cpp 第 134 行的说明），
//   所以 GS.base 在这套内核里完全是"用户态的空寄存器"，内核从不读它。
void task64_load_gs_base64(uint64_t v) {
    if (v == g_task64_gs_active64) return;
    __asm__ volatile("wrmsr" : : "c"(0xC0000101u), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
    g_task64_gs_active64 = v;
}
uint64_t task64_kernel_cr364() { return g_task64_kernel_cr364; }

// ★ P4：每进程凭证（uid/gid/euid/egid）的装载钩子。任务表**不认识** Proc64 结构，所以这里只把
//   proc 指针转给 proc64.cpp 定义的强符号（安装介质内核不链 proc64.cpp -> 该符号缺失，
//   weak 引用为 0，直接跳过：安装介质的任务没有权限语义）。
extern "C" void task64_cred_hook64(void* proc) __attribute__((weak));

// 切换前的统一装载：rsp0 / syscall 栈顶 / CR3 / FS 基址 / ★ P4 凭证（互不依赖，顺序无关）
static void task_apply_ctx64(Task64* n) {
    tss_set_rsp0(task_rsp0_of(n));
    if (n->syscall_kstack) {
        g_syscall64_kstack64 = n->syscall_kstack;               // SYSCALL 入口的切栈目标
    } else {
        g_syscall64_kstack64 = syscall64_static_kstack_top64();  // 任务 0 / 无调度器：静态专用栈
    }
    task64_load_cr364(n->mm_cr3 ? n->mm_cr3 : g_task64_kernel_cr364);
    task64_load_fs_base64(n->proc ? n->mm_fs_base : 0);
    task64_load_gs_base64(n->proc ? n->mm_gs_base : 0);      // ★ v0.9.45（W2）
    if (task64_cred_hook64) task64_cred_hook64(n->proc);        // ★ P4：proc=nullptr -> 恢复会话身份
}

// ==================== ★ A3 下半：FPU/xmm 上下文切换 ====================
// 为什么必须做（真缺陷，不是"加固"）：
//   xmm0..15 与 MXCSR 是**全局 CPU 状态**。ring3 程序会用 SSE（musl 的静态库、C 的浮点、
//   以及本批的 /xmmsse.elf），任务切换若不保存/恢复它们，两个进程交替做浮点/SSE 运算时
//   会互相污染 —— 症状是"数值随机错"，极难定位。修法：每个 TCB 一个 512B 的 fxsave64 区
//   （fpu_area，16 字节对齐）：切走前对旧任务 fxsave64、切进来前对新任务 fxrstor64。
// 在哪两处（任务真正换人的地方只有这两处）：
//   * schedule64（PIT 抢占式切换）：时间片用完、真换人时；
//   * task_exit64（任务自杀式切换）：死任务的现场不用存，取目标任务的即可。
// 没跑过 FPU 的任务：fpu_valid = 0 -> 恢复**启动期抓的干净模板**（xmm 全 0、MXCSR=0x1F80）。
// 打点：只打前 8 次切换（PIT 250Hz 全打会刷屏）：[TASK64] fpu save slot=<a> restore slot=<b> n=<k>
//   —— 与用户态 /xmmsse.elf 两个进程各自的 ok=1 一起构成"xmm 互不污染"的证据。
// 打开条件：FXSAVE 需要 CR4.OSFXSR=1、CR0.EM/TS=0。usermode64.cpp 的 u64_fpu_enable64 只在
// "进 ring3 之前"开，而调度器可能更早就在内核线程之间切换任务，所以这里在 task_init64 里
// 也开一次（同一个动作；打点 [TASK64] fpu init …）。
static uint8_t  g_task64_fpu_init64[512] __attribute__((aligned(16)));
static uint32_t g_task64_fpu_switches64 = 0;
static uint32_t g_task64_fpu_logged64 = 0;

static inline void t64_fxsave64(void* p) { __asm__ volatile("fxsave64 (%0)" :: "r"(p) : "memory"); }
static inline void t64_fxrstor64(const void* p) { __asm__ volatile("fxrstor64 (%0)" :: "r"(p) : "memory"); }

static void task64_fpu_enable64() {
    uint64_t cr0 = 0, cr4 = 0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    const uint64_t cr0_new = cr0 & ~((uint64_t)0x4u | (uint64_t)0x8u);   // 清 CR0.EM/CR0.TS
    if (cr0_new != cr0) __asm__ volatile("mov %0, %%cr0" :: "r"(cr0_new) : "memory");
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    const uint64_t cr4_new = cr4 | ((uint64_t)1u << 9) | ((uint64_t)1u << 10);   // OSFXSR | OSXMMEXCPT
    if (cr4_new != cr4) __asm__ volatile("mov %0, %%cr4" :: "r"(cr4_new) : "memory");

    // 干净模板：xmm0..15 清零 + MXCSR = 默认 0x1F80，然后 fxsave64 抓下来
    uint32_t mxcsr = 0x1F80u;
    __asm__ volatile(
        "xorps %%xmm0, %%xmm0\n\t"  "xorps %%xmm1, %%xmm1\n\t"  "xorps %%xmm2, %%xmm2\n\t"
        "xorps %%xmm3, %%xmm3\n\t"  "xorps %%xmm4, %%xmm4\n\t"  "xorps %%xmm5, %%xmm5\n\t"
        "xorps %%xmm6, %%xmm6\n\t"  "xorps %%xmm7, %%xmm7\n\t"  "xorps %%xmm8, %%xmm8\n\t"
        "xorps %%xmm9, %%xmm9\n\t"  "xorps %%xmm10, %%xmm10\n\t" "xorps %%xmm11, %%xmm11\n\t"
        "xorps %%xmm12, %%xmm12\n\t" "xorps %%xmm13, %%xmm13\n\t" "xorps %%xmm14, %%xmm14\n\t"
        "xorps %%xmm15, %%xmm15\n\t"
        "ldmxcsr %0\n\t"
        "fxsave64 %1\n\t"
        :: "m"(mxcsr), "m"(g_task64_fpu_init64) : "memory");
    dbg64_line_begin64();
    dbg64_str("[TASK64] fpu init sse=1 cr4=");
    dbg64_hex64(cr4_new);
    dbg64_str(" cr0=");
    dbg64_hex64(cr0_new);
    dbg64_str(" template=clean (xmm0-15=0 mxcsr=0x1f80)\n");
    dbg64_line_end64();
}

// 切换点的唯一入口：存旧、取新、计数、前 8 次打点。
// slot_from / slot_to 只用于打点（-1 = 无，例如"从没有任务的上下文切过来"）。
static void task64_fpu_switch64(Task64* from, Task64* to, int slot_from, int slot_to) {
    if (from) { t64_fxsave64(from->fpu_area); from->fpu_valid = 1; }
    if (to) {
        if (to->fpu_valid) t64_fxrstor64(to->fpu_area);
        else t64_fxrstor64(g_task64_fpu_init64);
    }
    g_task64_fpu_switches64++;
    if (g_task64_fpu_logged64 < 8) {
        g_task64_fpu_logged64++;
        dbg64_line_begin64();
        dbg64_str("[TASK64] fpu save slot=");
        dbg64_dec((uint64_t)(slot_from < 0 ? 0 : slot_from));
        dbg64_str(" restore slot=");
        dbg64_dec((uint64_t)(slot_to < 0 ? 0 : slot_to));
        dbg64_str(" n=");
        dbg64_dec(g_task64_fpu_switches64);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ==================== 小工具 ====================
static void tz_memset(void* p, int v, uint64_t n) {
    uint8_t* d = (uint8_t*)p;
    for (uint64_t i = 0; i < n; i++) d[i] = (uint8_t)v;
}
static void tz_strcpy_n(char* dst, const char* src, int max) {
    int i = 0;
    if (max <= 0) return;
    for (; src && src[i] && i < max - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

// ==================== 帧校验（切走前的最后一道闸）====================
// 背景：task_switch_iret64 只做 "mov rsp, frame; pop…; iretq"，**不校验帧内容**。一旦某个
//   任务的 frame 指向一段"已经不是它的"内存（栈被回收后复用 / 被别的执行流覆盖 / 压根没建
//   好），iretq 就会从垃圾里弹 cs/ss —— 现象是"rip 落在 task_switch_iret64 的 iretq 上、
//   err 是个不像错误码的选择子"的 #GP（上游 apic64 验收偶发过：err=0x9834 rip=…8A72）。
// 这里做**只读**校验，且**先判地址、后判内容**（顺序不能反：地址不可信时解引用会自己踩 #PF）。
//   返回 0 = 可以切；非 0 = 原因码。调用方打印报告后 cli;hlt，绝不带病 iretq。
static uint64_t g_frame_probe_fail = 0;      // 触发次数（压力路径/验收测试读它判定 FAIL）
// ★ v0.14.1：**被白名单放行**的次数（KPTI 共享入口区里的合法内核帧）。20 次冷启动统计靠它
//   区分"根本没触发"与"触发了但被正确放行"——只报 FAIL=0 不能证明这条修对了。
static uint64_t g_frame_probe_kpti_allow = 0;

static uint32_t task_frame_probe64(const Task64* t) {
    const uint64_t f = t->frame;
    if (f == 0) return 1;                                    // 空帧：从没建过 / 已被清 0
    if (f & 7) return 2;                                     // 未对齐：不可能是本内核的中断帧
    if (t->stack_base) {                                     // 有独立内核栈：帧必须落在自己的栈内
        if (f < t->stack_base || f + (uint64_t)PR64_SIZE > t->stack_top + 0x10) return 3;
    } else {                                                 // 任务 0：引导栈 / rsp0 安全区 / syscall 专用栈(.bss 高半区)
        const bool low  = (f >= 0x30000ull) && (f + (uint64_t)PR64_SIZE <= 0x80000ull);
        const bool high = (f >= 0xFFFFFFFF80000000ull) &&
                          (f + (uint64_t)PR64_SIZE <= 0xFFFFFFFF90000000ull);
        if (!low && !high) return 3;
    }
    const pt_regs64* r = (const pt_regs64*)(uintptr_t)f;
    if (r->cs != SEL64_KCODE && r->cs != SEL64_UCODE) return 4;      // cs 只能是 08（内核）或 2B（用户）
    if (r->cs == SEL64_UCODE) {
        if (r->ss != SEL64_UDATA) return 5;                          // ring3 帧必须带用户 ss
        if (r->rip < 0x10000ull || r->rip >= 0x0000800000000000ull) return 6;  // rip 必须在用户半区
    } else {
        // ★ v0.14.1：**KPTI 共享入口区是合法的内核 rip**（本机实测 kpti=1、共享区在 6 GiB
        //   `KPTI64_BASE=0x0000000180000000`，远低于内核高半区 0xFFFFFFFF80000000）。
        //   旧判据是 KPTI 之前写的，只认高半区 —— 于是任何"在共享区里被时钟中断打断"的内核帧
        //   都会被判成坏帧并 `cli;hlt` 停机（实测现象：偶发 `frameprobe FAIL code=7 where=sched
        //   slot=3 name=init`，一启动就 halt；重跑又好了 —— 概率窗口极窄，正是"共享区里
        //   IF=1 时被抢占"）。
        //   修法：允许 rip 落在共享区 [KPTI64_BASE, KPTI64_BASE+KPTI64_AREA_MAX) 内，
        //   并且**第一次命中时打一行 allow 打点**（这样 20 次冷启动统计能直接看出是不是这条）。
        const uint64_t kbase = KPTI64_BASE;
        // 上界用真实共享区末尾（IDT 页之后一页）；kpti64 未启用时退化成 4 页的保守上界。
        const uint64_t kidt  = kpti64_idt_va64();
        const uint64_t kend  = kidt ? (kidt + 0x1000ull) : (KPTI64_BASE + 0x4000ull);
        if (r->rip < 0xFFFFFFFF80000000ull) {
            if (r->rip >= kbase && r->rip < kend) {
                g_frame_probe_kpti_allow++;
                if (g_frame_probe_kpti_allow == 1) {
                    dbg64_line_begin64();
                    dbg64_str("[TASK64] frameprobe allow=1 reason=kpti-shared-area rip=0x");
                    dbg64_hex64(r->rip);
                    dbg64_str(" area=0x");
                    dbg64_hex64(kbase);
                    dbg64_nl();
                    dbg64_line_end64();
                }
                return 0;
            }
            return 7;                                                // 其它低地址内核 rip：仍然拒绝
        }
    }
    if ((r->rflags & 0x2ull) == 0) return 8;                         // rflags.bit1 恒为 1（否则 iretq 自己 #GP）
    if ((r->rflags >> 22) != 0) return 9;                            // 保留位必须为 0
    return 0;
}

// 校验不过就**停下**并留下可定位的报告（比 iretq 进垃圾帧后变成"ISR 区域里的 #GP"强得多）
static void task_frame_guard64(const char* where, const Task64* n, int slot) {
    const uint32_t c = task_frame_probe64(n);
    if (c == 0) return;
    g_frame_probe_fail++;
    dbg64_line_begin64();
    dbg64_str("[TASK64] frameprobe FAIL code=");
    dbg64_dec((uint64_t)c);
    dbg64_str(" where=");
    dbg64_str(where);
    dbg64_str(" slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" name=");
    dbg64_str(n->name);
    dbg64_str(" state=");
    dbg64_dec((uint64_t)n->state);
    dbg64_str(" sees=");
    dbg64_dec(n->switches);
    dbg64_nl();
    dbg64_str("[TASK64] frameprobe FAIL frame=0x");
    dbg64_hex64(n->frame);
    dbg64_str(" base=0x");
    dbg64_hex64(n->stack_base);
    dbg64_str(" top=0x");
    dbg64_hex64(n->stack_top);
    dbg64_str(" cur_slot=");
    dbg64_dec((uint64_t)(g_cur < 0 ? 0 : g_cur));
    dbg64_str(" cur=");
    dbg64_str(task_current_name64());
    dbg64_str(" tick=");
    dbg64_dec(g_ticks64);
    dbg64_nl();
    if (c >= 4) {                                   // 地址判过了才敢读内容
        const pt_regs64* r = (const pt_regs64*)(uintptr_t)n->frame;
        dbg64_str("[TASK64] frameprobe FAIL raw cs=0x");
        dbg64_hex64(r->cs);
        dbg64_str(" ss=0x");
        dbg64_hex64(r->ss);
        dbg64_str(" rip=0x");
        dbg64_hex64(r->rip);
        dbg64_str(" rflags=0x");
        dbg64_hex64(r->rflags);
        dbg64_str(" int_no=0x");
        dbg64_hex64(r->int_no);
        dbg64_nl();
    }
    dbg64_str("[TASK64] frameprobe FAIL -> halt（拒绝把 iretq 送进垃圾帧）\n");
    dbg64_line_end64();
    for (;;) __asm__ volatile("cli; hlt");
}
extern "C" [[noreturn]] void task_trampoline64();

// ==================== 初始帧构造 ====================
// 在任务栈顶下方搭一个"看起来刚被 IRQ 打断"的帧：rt 指向蹦床，IF=1，cs=0x08。
static uint64_t task_build_frame(uint64_t stack_top) {
    const uint64_t base = stack_top - (uint64_t)PR64_SIZE;
    pt_regs64* f = (pt_regs64*)(uintptr_t)base;
    tz_memset(f, 0, PR64_SIZE);

    f->gs = 0x10; f->fs = 0x10; f->es = 0x10; f->ds = 0x10;   // 内核数据段（出口会跳过这 4 槽）
    f->rip    = (uint64_t)(uintptr_t)task_trampoline64;
    f->cs     = 0x08;                                          // 内核代码段（与 GDT/IDT 一致）
    f->rflags = 0x202;                                         // IF=1：新任务一跑起来就允许中断
    // ★ 任务的**内核 C 栈从 stack_top - TASK64_ENTRY_RSP_RESERVE 开始**（不是 stack_top）：
    //   rsp0 = stack_top，ring3 的中断帧压在 [stack_top-0xD0, stack_top)；若入口函数直接用
    //   stack_top 向下，它的栈帧就会和中断帧**重叠**（本模块踩过：proc64 的子进程从 ring3
    //   回来时 ret 到 0x3 —— 栈顶那几个字被中断帧覆盖了）。留 16KB（32KB 栈）：
    //     顶部 0x0000..0x0D0   ring3 中断帧（rsp0 = stack_top）
    //         0x1000         SYSCALL 入口专用栈顶（帧在它下方 0xD0 内，见 task_create_ex64）
    //         0x10D0..0x4000 SYSCALL 处理器可用深度（≈12KB；磁盘读链路实测 4.5KB）
    //         0x4000 起       任务自己的内核 C 执行栈（向下生长，剩 16KB）
    f->rsp    = stack_top - TASK64_ENTRY_RSP_RESERVE;          // 同特权级 iretq 不弹 rsp，这里给出真正的起点
    f->ss     = 0x10;
    return base;
}

// ==================== 调度策略 ====================
// 轮转：从 cur 之后按环形扫描第一个 READY。cur 自己不被选中（无任务可换时返回 -1，
// 调用方保持当前任务继续跑）。
static int pick_next_in(const Task64* tbl, int cur, int n) {
    for (int k = 1; k <= n; k++) {
        const int i = (cur + k) % n;
        if (i == cur) continue;
        if (tbl[i].state == TASK64_READY) return i;
    }
    return -1;
}

// 睡眠任务唤醒扫描（在中断里调用，只改状态，不分配/不释放）
static void task_wake_scan() {
    for (int i = 0; i < TASK64_MAX; i++) {
        Task64* t = &g_tasks[i];
        if (t->state == TASK64_SLEEP && g_ticks64 >= t->wake_tick) {
            t->state = TASK64_READY;
        }
    }
}

// 把死任务挂到待回收队列（不在中断里 kfree）
static void task_queue_reap(int slot) {
    for (int i = 0; i < g_reap_count; i++) if (g_reap_slot[i] == slot) return;
    if (g_reap_count < TASK64_MAX) g_reap_slot[g_reap_count++] = slot;
}

// ==================== ★ 本批：协作式终止的公共助手 ====================
// 打点口径（格式冻结）：`[TASK64] kill id=<n> name=<thr> reason=<why>`。
//   测试脚本按 `[TASK64] kill id=` + `name=thr` 两个子串判"请求已发出"，改格式就是改判据。
static void task64_kill_log64(const Task64* t, const char* why) {
    dbg64_line_begin64();
    dbg64_str("[TASK64] kill id=");
    dbg64_dec(t->id);
    dbg64_str(" name=");
    dbg64_str(t->name);
    dbg64_str(" reason=");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}

// 表级唤醒助手（真表与自检的本地表共用）：1 = 真的把一条 SLEEP 任务改成 READY。
static int task64_wake_in64(Task64* tbl, int n, uint32_t id) {
    for (int i = 0; i < n; i++) {
        Task64* t = &tbl[i];
        if (t->state == TASK64_FREE || t->state == TASK64_DEAD) continue;
        if (t->id != id) continue;
        if (t->state != TASK64_SLEEP) return 0;    // 醒着/READY：没什么可唤醒的
        t->state     = TASK64_READY;
        t->wake_tick = 0;                          // 0 = 这次醒来是"被唤醒"（见 task64_block64 的口径）
        return 1;
    }
    return 0;                                      // 没这条任务
}

// 安全点判据（表级，自检也用它）：1 = 当前任务已被请求终止，必须走自己的退栈路径。
static int task64_safepoint_action_in64(const Task64* t) {
    if (!t) return 0;
    if (t->state == TASK64_FREE || t->state == TASK64_DEAD) return 0;
    return t->kill_req ? 1 : 0;
}

// 兜底判据（表级，自检也用它）：kill_req 已过截止 tick 且还没 DEAD -> 必须强杀。
static int task64_kill_expired_in64(const Task64* t, uint64_t now) {
    if (!t) return 0;
    if (t->state == TASK64_FREE || t->state == TASK64_DEAD) return 0;
    if (!t->kill_req || !t->kill_deadline_tick) return 0;
    return (now >= t->kill_deadline_tick) ? 1 : 0;
}

// ==================== ★ 本批（②）：强杀任务的**有界延迟栈回收** ====================
// 为什么要有这一段（真缺陷）：旧做法是"用泄漏换安全" —— 强杀置 DEAD 之后**永不** kfree 那
//   32 KiB 内核栈（每次强杀泄漏 32 KiB，串口里的 stack_leaked=1 就是这本账）。代价是硬的：
//   proc64_destroy64 / proc64_sig_die_other64 每强拆一个多线程进程就漏 N×32 KiB，
//   反复崩溃/被杀几十次就能把内核堆吃掉。现在改成**有界延迟回收**：强杀时排一个 2 秒后的
//   回收期，到期后走**与普通回收完全相同**的那段 kfree。
// ★ 安全依据（三条，缺一条就不能做这件事 —— 后来人若要改小宽限期，先读完这三条）：
//   1) DEAD 的任务**绝不会**再被调度：pick_next_in() 只挑 `state == TASK64_READY`
//      （本文件上面那个函数，逐字如此），task_wake_scan() 只把 SLEEP 改成 READY，
//      没有任何一条路径能把 DEAD 改回 READY。槽必须先被回收成 FREE、再由 task_create_ex64
//      重新初始化（那时挂的已经是新分配的栈）。
//   2) DEAD 的任务**不可能是** g_cur：置 DEAD 的三个入口全部跳过当前槽 ——
//      task64_force_dead64 的两个调用点（task64_maintenance64 的 `if (i == g_cur) continue;`、
//      task64_kill_proc_force64 -> task64_kill_candidate64 的 `if (i == g_cur) return 0;`）
//      与 task_exit64（自杀路径，切走之后才轮到别人）；task_drain_reap 自己还有 `slot != g_cur`。
//   3) 2 秒宽限期覆盖"已经发生但还没完成"的上下文切换：换栈只发生在 IF=0 的临界区
//      （task_exit64 那一整段 cli 到 task_switch_iret64），PIT 进不去；因此置 DEAD 之后
//      不可能再有"正踩在那块栈上"的半截切换。宽限期是**冗余保险**（例如某个长临界区让
//      tick 记账落后），代价只是这个任务槽晚 2 秒才可复用。
// 时序：t0 强杀 -> 槽留 DEAD（栈/mt 都在）-> t0+2s 的那一拍 drain 里回收并打
//   `[TASK64] stack reclaim id=<n> name=<s> after_ms=<n>`。
static const uint32_t TASK64_RECLAIM_GRACE_TICKS64 = (uint32_t)PIT_HZ_64 * 2u;   // 2 秒（250Hz -> 500 tick）
// 强杀没有正常的退出码来源：按"被 SIGKILL 打死"的既有口径记 128+9 = 137
//   （与 proc64_sig_die_current64 的 `code = 128 + death_sig` 同源），死因由 proc64 侧记 SIGKILL。
static const uint32_t TASK64_KILL_CODE64 = 128u + 9u;

// 回收判据（表级，自检也用它）：1 = 这个 DEAD 槽的内核栈/mt 现在可以 kfree 了。
//   * kill_forced=0（协作式退出/自杀）：栈早就在它自己的上下文里退干净了 -> 立即回收（原行为）；
//   * kill_forced=1：必须**已过** stack_reclaim_tick（宽限期）；
//   * stack_reclaim_tick=0（没排期，正常路径不会出现）：立即回收 —— 宁可早一点回收，
//     也绝不把一个槽永久卡在 DEAD（槽泄漏比栈泄漏更糟：128 个槽吃完就再也建不了任务）。
static int task64_reclaim_due_in64(const Task64* t, uint32_t now32) {
    if (!t) return 0;
    if (t->state != TASK64_DEAD) return 0;          // 还活着：绝不碰
    if (!t->kill_forced) return 1;                  // 协作式退出：普通回收路径
    if (!t->stack_reclaim_tick) return 1;           // 没排期：不许把槽卡死
    return ((int32_t)(now32 - t->stack_reclaim_tick) >= 0) ? 1 : 0;   // uint32 回绕安全
}

// 强杀到回收之间实际等了多久（ms）：kill 时刻 = stack_reclaim_tick - 宽限期。
static uint32_t task64_reclaim_after_ms64(const Task64* t, uint32_t now32) {
    if (!t || !t->stack_reclaim_tick) return 0;
    const uint32_t kill32 = t->stack_reclaim_tick - TASK64_RECLAIM_GRACE_TICKS64;
    return (now32 - kill32) * (uint32_t)TICK_MS_64;
}

// 强杀一个槽：置 DEAD + 挂回收队列，打上 kill_forced（= 回收路径要走有界延迟那一支），
// 并在**进程**上记一笔退出（见下面的 ① 说明：不记账 -> 进程永远不 EXITED）。
static void task64_force_dead64(int slot, const char* why) {
    const uint64_t if_save = dbg64_irq_save64();
    Task64* t = &g_tasks[slot];
    const uint32_t tid = t->id;
    t->kill_req           = 1;
    t->kill_forced        = 1;              // 回收路径：走"宽限期到了才 kfree"那一支
    t->kill_deadline_tick = 0;
    // ★ 本批（②）：排一个有界的栈回收期（现在 + 2 秒）。到点之前这个槽在 task_drain_reap 里
    //   整槽跳过（TCB/栈/mt 全留），到点之后走与普通回收同一段 kfree。
    t->stack_reclaim_tick = (uint32_t)(g_ticks64 + (uint64_t)TASK64_RECLAIM_GRACE_TICKS64);
    t->state              = TASK64_DEAD;
    t->frame              = 0;
    task64_release_ring3_slot64(slot);
    // ★ 本批（①）：**强杀也必须记账**，否则进程永远不 EXITED。
    //   完整因果链（这就是"纯 ring3 自旋线程到不了安全点"的后果链）：
    //     线程在 ring3 自旋、不调任何系统调用 -> 永远走不到安全点 -> kill_req 2 秒超时
    //     -> 这里把它置 DEAD。旧代码到此为止：没有人置 p->exit_pending，于是
    //     proc64_finish_pending_exits64 的判据（exit_pending）永远不成立 ->
    //     进程停在非 EXITED（wait4 一直等、Proc64 槽泄漏）。
    //   现在在置 DEAD 的同一拍把"退出语义"记到进程上（退出码 137 / 死因 SIGKILL，
    //   口径与 proc64_thread_exit64 的 others>0 分支一致：group_exit 时不覆盖发起者的值）：
    //     强杀 -> proc->exit_pending=1 -> task64_proc_live64 跳过 DEAD 归零
    //     -> 维护节拍里的 proc64_finish_pending_exits64 接管（[PROC64] exit + exit-late + reap）。
    //   顺序：必须在 state=DEAD **之后**记 —— 否则那一拍维护会看到"exit_pending=1 但还有活任务"
    //   而空转（不出错，只是晚一拍）。
    int noted = 0;
    if (t->proc && proc64_note_exit_pending64) {
        noted = proc64_note_exit_pending64(t->proc, TASK64_KILL_CODE64);
    }
    task_queue_reap(slot);
    dbg64_irq_restore64(if_save);
    dbg64_line_begin64();
    dbg64_str("[TASK64] kill force id=");
    dbg64_dec(tid);
    dbg64_str(" name=");
    dbg64_str(t->name);
    // 不再打 stack_leaked=1：栈现在是"2 秒后有界回收"，不是泄漏。
    //   stack_reclaim_in_ms 是承诺，[TASK64] stack reclaim 那行是兑现。
    dbg64_str(" stack_reclaim_in_ms=");
    dbg64_dec((uint64_t)TASK64_RECLAIM_GRACE_TICKS64 * (uint32_t)TICK_MS_64);
    dbg64_str(" proc_noted=");
    dbg64_dec((uint64_t)noted);
    dbg64_str(" why=");
    dbg64_str(why ? why : "?");
    dbg64_nl();
    dbg64_line_end64();
}

// 每 TASK64_MAINT_PERIOD 次 drain 跑一次的**任务上下文**维护：kill 超时强杀 + 孤儿进程回收 + 兜底收尾。
// ★ 为什么只能在这里做（不能放 IRQ）：两条路都会进内核堆/锁 ——
//   proc64_destroy64 要关 fd 表、放页表、调 flock64_proc_release64（都会拿锁/碰堆）；
//   task64_force_dead64 会挂回收队列（回收路径的 kfree 也在任务上下文里）。
//   task_drain_reap 的调用点只有 task_yield64（任务上下文），是既有代码里最合适的节拍。
// ★ 本批（②）：强杀任务的 32 KiB 栈回收**不在这里单独做**，而是复用 task_drain_reap 的同一段
//   kfree（那里的判据是 task64_reclaim_due_in64：宽限期到了才回收）。本函数只负责"到点强杀"
//   与"到期后把槽重新挂进回收队列"那一拍 —— 两条路都不在 IRQ 里碰堆。
static void task64_maintenance64() {
    const uint64_t now = g_ticks64;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (i == g_cur) continue;                  // 自己绝不强杀：正站在这块栈上
        if (!task64_kill_expired_in64(&g_tasks[i], now)) continue;
        task64_force_dead64(i, "deadline");
    }
    // ★ 任务 1：ppid==0 的孤儿进程（app64 用 proc64_start_elf64 拉起的那些）没有父进程 wait4，
    //   退出后槽位会一直是 PROC64_EXITED。回收必须由内核自己做（详见 proc64_reap_orphans64）。
    //   弱引用：安装介质内核不链 proc64.cpp（判空即可；task64.cpp 本身也不进安装内核）。
    if (proc64_reap_orphans64) (void)proc64_reap_orphans64();
    // ★ 本批（收尾竞态）：协作式终止下"最后一个线程"不可判定（组长常最先退），只死自己的那些
    //   线程把退出语义记进了 p->exit_pending。这里在"确实没有活任务"时补做进程收尾 ——
    //   同一条节拍、同一份任务上下文纪律（会关 fd 表/放页表/调 flock64 等回收钩子）。
    //   顺序放在孤儿回收之后：先收僵尸槽，再补收尾（两者互不重叠：孤儿只认 EXITED，
    //   兜底只认 state != EXITED）。
    if (proc64_finish_pending_exits64) (void)proc64_finish_pending_exits64();
}

// 真正回收（只在任务上下文调用）
static uint32_t g_maint_tick64 = 0;
static const uint32_t TASK64_MAINT_PERIOD64 = 64;   // 64 次 drain ≈ 256 ms（250 Hz 下）

static void task_drain_reap() {
    // ★ 维护节拍放在最前面：回收队列为空（绝大多数 tick）时也要到期执行。
    //   限速理由：每次维护要扫 128 个任务槽（超时判定）+ 128 个进程槽（孤儿回收），
    //   每 tick（4 ms）全表扫是浪费；256 ms 的响应对"2 秒兜底"与僵尸槽回收绰绰有余。
    bool maint = false;
    if (++g_maint_tick64 >= TASK64_MAINT_PERIOD64) { g_maint_tick64 = 0; maint = true; }

    if (g_reap_count > 0) {
        for (int i = 0; i < g_reap_count; i++) {
            // ★ 一个槽的"判状态 + 打印 + kfree + 清零 + 置 FREE + 计数"必须是**不可被抢占的一步**。
            //   为什么（真缺陷，压力路径下必现）：原来这段是 IF=1 的，PIT 可以在判定之后 / 打印
            //   之后 / kfree 之后 / memset 中间把回收者切走；回收者回来时槽位可能**已经被别的回收者
            //   处理掉、并且已被新任务复用** —— 过期的那半截于是会 kfree 掉**新任务正在使用的栈**
            //   （use-after-free），而新任务的帧就在那段内存里：下一次切入它的 iretq 弹到的就是
            //   垃圾 cs/ss（= task_switch_iret64 的 iretq 上 #GP、err 是个不像错误码的选择子）。
            //   它同时修掉"同一个槽被回收两遍"（重复 reap 日志 + g_task_count 双减 + 状态错写）。
            // ★ 本批：先把这个任务的 futex 等待槽摘掉（**在关中断之前**做：futex64 的表锁是
            //   自旋锁，若在 IF=0 里等别的 CPU 放锁会把中断关很久）。tid 只当过滤键用，
            //   tid 单调分配不复用，读racy一点也没有副作用（摘错一个不存在的 tid 是空操作）。
            //   ★ 只对**真的 DEAD** 的槽摘：队列里可能有过期项、槽也可能已被复用 —— 那两条都不许
            //   把一条活任务的等待槽摘掉（否则它的 FUTEX_WAKE 就永远等不到了）。
            //   幂等：futex64_thread_exit64 只摘 used && tid 匹配的槽，重复调用是空操作。
            {
                const int rs = g_reap_slot[i];
                if (rs >= 0 && rs < TASK64_MAX && g_tasks[rs].state == TASK64_DEAD)
                    futex64_thread_exit64(g_tasks[rs].id);
            }
            const uint64_t if_save = dbg64_irq_save64();
            const int slot = g_reap_slot[i];
            Task64* t = &g_tasks[slot];
            if (t->state == TASK64_DEAD && slot != g_cur) {
                // ★ 批次 B：先把该槽的 ring3 状态清干净，再回收 TCB（缺陷根治，见文件首的说明）。
                //   必须在 tz_memset 之前、在同一个关中断临界区里做。
                task64_release_ring3_slot64(slot);
                // ★ 本批（②）：强杀任务的**有界延迟回收**。宽限期没到就整槽跳过 ——
                //   TCB / 32 KiB 内核栈 / mt 帧块**全部留着**，g_task_count 不减、槽不被复用
                //   （槽只有变 FREE 才会被 task_create_ex64 拿走，所以这段宽限期内它不可能被
                //   另一条任务当成自己的栈）。下一拍 schedule64 会把它重新挂进回收队列，
                //   到点的第一拍就在这里整段回收（走下面**同一段** kfree，不另开一条释放路径）。
                //   安全性见 task64_force_dead64 上面那三条依据（DEAD 永不被 pick_next_in 选中 /
                //   DEAD 不可能是 g_cur / 2 秒宽限期覆盖"已发生未完成"的切换）。
                //   ★ 这个 continue 必须在恢复中断之后做（否则会把 IF=0 带出本函数）。
                const uint32_t now32 = (uint32_t)g_ticks64;
                if (t->kill_forced && !task64_reclaim_due_in64(t, now32)) {
                    dbg64_irq_restore64(if_save);
                    continue;
                }
#ifndef VIMTU_INSTALLER_MEDIA
                if (t->quiet) stress_reap_pad64();   // 压力放大镜：只对压力子任务、且只在可被中断时放大
#endif
                if (!t->quiet) {
                    dbg64_line_begin64();
                    dbg64_str("[TASK64] reap name=");
                    dbg64_str(t->name);
                    dbg64_str(" id=");
                    dbg64_dec(t->id);
                    dbg64_str(" stack_bytes=");
                    dbg64_dec((uint64_t)TASK64_STACK_BYTES);
                    // 强杀的任务**到点之后**在这里被回收，所以 stack_leaked 只在"还没到点"时
                    // 才是真的；那条分支上面已经 continue（留着栈，不打本行）。
                    if (t->kill_forced) dbg64_str(" stack_reclaimed=1");
                    dbg64_nl();
                    dbg64_line_end64();
                }
                if (t->kill_forced) {
                    // ★ 本批（②）的可观测打点：强杀 -> 2 秒 -> 栈真的还回去了。
                    //   after_ms = 从强杀那一拍算起的实际等待（正常 ≥ 2000）。
                    dbg64_line_begin64();
                    dbg64_str("[TASK64] stack reclaim id=");
                    dbg64_dec(t->id);
                    dbg64_str(" name=");
                    dbg64_str(t->name);
                    dbg64_str(" after_ms=");
                    dbg64_dec((uint64_t)task64_reclaim_after_ms64(t, now32));
                    dbg64_nl();
                    dbg64_line_end64();
                }
                // ★ 本批（②）：回收门控的最终形态 —— 协作式退出的任务走这里（栈早退干净了），
                //   强杀的任务也走这里（宽限期已过，见上面的 continue）。**同一段** kfree。
                if (t->mt) { kfree_64(t->mt); t->mt = nullptr; }   // 线程的帧块（mt64 kmalloc 的）
                if (t->stack_base) kfree_64((void*)(uintptr_t)t->stack_base);
#ifndef VIMTU_INSTALLER_MEDIA
                if (t->quiet) stress_inc64(&g_stress_reap);   // 压力子任务的回收计数
#endif
                tz_memset(t, 0, sizeof(Task64));
                t->state = TASK64_FREE;
                if (g_task_count > 0) g_task_count--;
            }
            dbg64_irq_restore64(if_save);
        }
        // 清队列也原子化：不然可能把别的上下文刚挂上来的槽丢掉（丢了还能靠下一个 tick 的
        // schedule64 重扫补回来，但不该靠兜底）。
        const uint64_t if_save2 = dbg64_irq_save64();
        g_reap_count = 0;
        dbg64_irq_restore64(if_save2);
    }

    if (maint) task64_maintenance64();
}

// ==================== 中断里的调度钩子 ====================
// 由 isr_handler64 在 IRQ0（已发 EOI）里调用。不许返回"切走"以外的副作用。
extern "C" void schedule64(pt_regs64* r) {
    if (!g_sched_on || g_cur < 0) return;

    Task64* c = &g_tasks[g_cur];
    c->frame = (uint64_t)(uintptr_t)r;      // ★ 先存帧：这是"回到被打断现场"的唯一凭据
    c->ticks++;
    c->ticks++;
    // ★ A4-5：IRQ0 出口投递（**必须**在 c->frame 存好之后、决定要不要换人之前做）：
    //   被打断的现场是 ring3（r->cs == 0x2B）-> 直接改 r：本 tick iretq 回去就进 handler。
    //   价值：纯用户态死循环（不调任何系统调用）的程序也能在 ~4ms 内收到信号 —— 只靠系统调用
    //   出口投递的话，spinning 的进程永远收不到（这是"真投递"的判据之一）。
    //   sig64_deliver64 对内核帧（cs=0x08）直接返回，不产生任何副作用。
    sig64_deliver64(r, "irq");
    task_wake_scan();
    for (int i = 0; i < TASK64_MAX; i++) {
        if (i != g_cur && g_tasks[i].state == TASK64_DEAD) task_queue_reap(i);
    }

    // ★ A3 下半：时间片用完、真换人时才做 FPU/xmm 上下文切换（没换人就什么都不用做）

    if (c->slice_left > 0) c->slice_left--;
    if (c->slice_left > 0) return;          // 时间片未用完：iretq 回去继续跑

    if (c->state == TASK64_RUNNING) c->state = TASK64_READY;
    const int next = pick_next_in(g_tasks, g_cur, TASK64_MAX);
    if (next < 0) {                         // 没有别的就绪任务：自己继续
        c->state = TASK64_RUNNING;
        return;
    }

    Task64* n = &g_tasks[next];
    g_cur = next;
    n->state = TASK64_RUNNING;
    n->switches++;
    n->slice_left = n->slice_ticks ? n->slice_ticks : TASK64_SLICE_TICKS;   // 每任务时间片（set_slice 可改）
    g_switch_total++;
    task64_fpu_switch64(c, n, (int)(c - &g_tasks[0]), next);  // ★ A3 下半：存旧任务的 xmm0-15/MXCSR、取新任务的
    task_apply_ctx64(n);                    // ★ rsp0 + syscall 栈顶 + CR3（每进程地址空间）+ FS 基址
    task_frame_guard64("sched", n, next);    // ★ 同上：目标帧不自洽就停下报告，不 iretq
    // ★ A4-5：切进去之前对**目标任务**的保存帧做一次投递。为什么必须在 task_apply_ctx64 之后：
    //   投递要往用户栈写信号帧、要用 user64_range_ok64 校验页表 —— 那两件事都要求"当前 CR3
    //   已经是目标进程的"（apply_ctx 刚做完这件事）。
    sig64_deliver64((pt_regs64*)(uintptr_t)n->frame, "irq-switch");
    task_switch_iret64(n->frame);           // 不返回
}

// ==================== 任务蹦床 ====================
// 每个新任务的第一个 rip。从 g_cur 取自己的 entry/arg（调度器切进来之前已设好）。
extern "C" [[noreturn]] void task_trampoline64() {
    Task64* t = (g_cur >= 0 && g_cur < TASK64_MAX) ? &g_tasks[g_cur] : nullptr;
    if (!t || !t->entry) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] trampoline: bad task table state\n");
        dbg64_line_end64();
        task_exit64();
    }
    t->started = 1;
    t->entry(t->arg);
    // entry 正常返回 = 任务结束
    dbg64_line_begin64();
    dbg64_str("[TASK64] entry returned: ");
    dbg64_str(t->name);
    dbg64_nl();
    dbg64_line_end64();
    task_exit64();
}

// ==================== 对外：生命周期 ====================
void task_init64() {
    if (g_cur >= 0) return;                 // 幂等
    tz_memset(g_tasks, 0, sizeof(g_tasks));
    task64_fpu_enable64();                   // ★ A3 下半：开 CR4.OSFXSR + 抓"干净 xmm 模板"（见上）
    g_reap_count = 0;

    Task64* t = &g_tasks[0];
    t->id         = 0;
    t->state      = TASK64_RUNNING;
    t->slice_left = TASK64_SLICE_TICKS;
    t->started    = 1;
    t->slice_ticks = TASK64_SLICE_TICKS;
    t->critical    = 1;                     // idle（任务 0）不可杀：既由 id==0 护栏，也标成关键任务
    tz_strcpy_n(t->name, "kmain", TASK64_NAME_MAX);
    // 任务 0 = 当前执行流（内核主流程，最终进入桌面消息循环），栈就是引导期内核栈。
    t->stack_base = 0;
    t->stack_top  = 0;
    // 任务 0 **没有**进程（mm_cr3 = 0 -> 用内核地址空间；mm_fs_base 不生效），
    // 它的 syscall 入口用 syscall64.cpp 的静态专用栈（syscall_kstack = 0）。
    // 为什么必须先记下内核地址空间：后面每个进程任务切走时都要切回它
    // （否则会停在某个已释放的进程 PML4 上 —— 那是立刻 #PF/复位级的错误）。
    g_task64_kernel_cr364 = t64_rd_cr364();
    g_task64_cr3_active64 = g_task64_kernel_cr364;

    g_cur        = 0;
    g_task_count = 1;

    // 任务 0 的 rsp0（它用引导期栈，stack_top==0 -> 用 TASK64_TASK0_RSP0）。
    // 这一步保证"调度器上线后第一次进 ring3"时 rsp0 / syscall 栈顶就是对的，不必等一次任务切换。
    task_apply_ctx64(t);

    dbg64_line_begin64();
    dbg64_str("[TASK64] init idle=kmain max=");
    dbg64_dec((uint64_t)TASK64_MAX);
    dbg64_str(" stack_bytes=");
    dbg64_dec((uint64_t)TASK64_STACK_BYTES);
    dbg64_str(" slice_ticks=");
    dbg64_dec((uint64_t)TASK64_SLICE_TICKS);
    dbg64_str(" hz=");
    dbg64_dec((uint64_t)PIT_HZ_64);
    dbg64_nl();
    dbg64_line_end64();
}

// quiet=1 时连 create 日志都不打（压力子任务的用法与原因见下面 kstress 段的"为什么安静"）
static int task_create_ex64(const char* name, void (*entry)(void*), void* arg, uint32_t quiet) {
    if (!entry) return -1;

    int slot = -1;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (g_tasks[i].state == TASK64_FREE) { slot = i; break; }
    }
    if (slot < 0) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] create FAILED (no free slot): ");
        dbg64_str(name ? name : "?");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }

    void* stk = kmalloc_64(TASK64_STACK_BYTES);
    if (!stk) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] create FAILED (kmalloc): ");
        dbg64_str(name ? name : "?");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }

    Task64* t = &g_tasks[slot];
    tz_memset(t, 0, sizeof(Task64));
    // ★ 本批：线程/futex 的四个新字段显式清零（tz_memset 已经清过；这里写明白是为了让
    //   "新任务不带脏值"这件事**不依赖 memset 的存在**——它们是 clone/退出门控的真值）。
    t->clear_child_tid = 0;
    t->is_thread       = 0;                  // 只有 mt64_clone_thread64 出来的任务自己置 1
    t->want_group_exit = 0;
    t->kill_req        = 0;                  // ★ 本批：协作式终止（kill_req / 截止 tick / 强杀标记）
    t->kill_forced     = 0;
    t->kill_deadline_tick = 0;
    t->stack_reclaim_tick = 0;               // ★ 本批（②）：强杀的延迟回收期（0 = 没排期）
    t->mt              = nullptr;
    t->stack_base = (uint64_t)(uintptr_t)stk;
    t->stack_top  = (t->stack_base + TASK64_STACK_BYTES) & ~(uint64_t)0xF;
    t->stack_top -= 8;                       // ★ 进入函数时 rsp % 16 == 8（System V ABI）
    t->entry      = entry;
    t->arg        = arg;
    // ★ SYSCALL 入口专用栈（每任务一份）：SYSCALL 不换栈，入口汇编要自己切到"内核栈"，
    //   而 ring3 中断用的是 TSS.rsp0（= stack_top，帧压在 [stack_top-0xD0, stack_top)）。
    //   两者若共用同一个栈顶，syscall 帧与中断帧的 rip/cs/rsp 槽会**完全重叠**（既有模块
    //   为此单独开过一个全局专用栈）。多进程后每个任务都可能阻塞在系统调用里，全局共用
    //   会让 A 的 syscall 帧被 B 的 syscall 覆盖 —— 所以改成每任务在**自己内核栈顶下方 4KB**
    //   开一块：向上给 ring3 中断帧留 4KB（够 0xD0 的帧），向下是任务自己的内核栈。
    t->syscall_kstack = t->stack_top - 0x1000;
    t->quiet      = quiet;                   // 1 = 压力子任务：create/exit/reap 都不打日志
    // ★ 发布顺序（真缺陷）：state = READY 是"这个槽可以被调度"的唯一开关，必须**最后**设。
    //   原来它写在这里（frame 之前），中间那几行若被 PIT 打断，pick_next_in 就会选中一个
    //   frame 还是 0 的任务 -> task_switch_iret64(0) -> 从物理低地址（恒等映射的 IVT/BDA）
    //   弹 cs/ss -> iretq 上 #GP、err 是个不像错误码的选择子（与上游那次偶发 panic 同型）。
    //   改成"部件都装好了再挂牌"：tz_memset 之后 state=FREE，直到下面最后一行才 READY。
    t->slice_left = TASK64_SLICE_TICKS;
    t->slice_ticks = TASK64_SLICE_TICKS;     // 每任务时间片（task64_set_slice64 可改）
    t->critical    = 0;                      // 普通任务：可被 task_kill64 终止
    t->id         = (uint32_t)g_next_id++;
    tz_strcpy_n(t->name, name ? name : "task", TASK64_NAME_MAX);
    t->frame      = task_build_frame(t->stack_top);
    // ★ A3 下半修的真缺陷（调度侧兜底）：**新任务不能在本语句之后立刻可跑**。
    //   原来这里直接 state = READY —— 而"建任务"与"把任务绑到进程"（proc64_start_elf64 里的
    //   task_bind_proc64(…)）是**两条语句**：PIT 正好落进去时新任务会先跑起来，此时
    //   g_tasks[slot].proc 还是 nullptr -> proc64_current_pid64() == -1（fd 表 / FS 基址 / pid
    //   全丢）。实测两种症状：① musl 的 arch_prctl(ARCH_SET_FS) 走不到 proc64_set_fs_base64，
    //   之后 %fs 访问 #PF（cr2=0）；② fork 出来的子进程 close(3)/read(3) 得 EBADF，
    //   ring3 pipe 演示 TIMEOUT（[PROC64] pipe-demo TIMEOUT）。
    //   改成 SLEEP 到下一个 tick（≥1 tick = 4ms）：task_wake_scan 在下一个 PIT 里把它唤醒，
    //   而 proc64 的绑定就在同一段内核代码里紧随其后（期间不会让出 CPU）—— 窗口从此不存在。
    //   代价：每个新任务晚起 1 个 tick；所有调用方都是秒级超时，无感。
    t->state      = TASK64_SLEEP;
    t->wake_tick  = g_ticks64 + 1;

    g_task_count++;

    if (!quiet) {                             // quiet=1：压力子任务不打 create 日志（见 kstress 段）
        dbg64_line_begin64();
        dbg64_str("[TASK64] create id=");
        dbg64_dec(t->id);
        dbg64_str(" name=");
        dbg64_str(t->name);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(" stack=0x");
        dbg64_hex64(t->stack_base);
        dbg64_str(" frame=0x");
        dbg64_hex64(t->frame);
        dbg64_nl();
        dbg64_line_end64();
    }
    return (int)t->id;
}

// 对外接口：与原来完全一样（quiet=0）
int task_create64(const char* name, void (*entry)(void*), void* arg) {
    return task_create_ex64(name, entry, arg, 0);
}

// ==================== 内置内核线程 ====================
// kheart：心跳线程。证明"别的任务真的在跑"（桌面外壳闲置时也在被抢占）。
static void kheart_entry(void* arg) {
    (void)arg;
    // ★ v0.9.34：监督器原来只在"1 秒一次的 beat"里跑 -> 服务崩了最坏要等 1 s 才被发现，
    //   "1 秒内拉起"这件事根本不可证。现在把循环切片到 PIT_HZ/16（250Hz -> 15 tick = 60ms）
    //   跑监督 tick；**心跳打点仍然 1 秒一次**（日志格式与既有断言一字不变）。
    const uint64_t slice = (PIT_HZ_64 / 16u) ? (PIT_HZ_64 / 16u) : 1u;
    uint64_t t_sup  = g_ticks64;
    uint64_t t_beat = g_ticks64;
    for (;;) {
        task_yield64();
        if (g_ticks64 - t_sup >= slice) {        // ~16 次/秒：推进服务状态机（不做磁盘 I/O 分支）
            t_sup = g_ticks64;
            r3drv64_tick64();
            // ★ v0.9.37：VMware 呈现心跳（内部自己限到 4 Hz）。放在定时器线程而不是帧循环：
            //   静止桌面时帧循环不会提交任何东西，而宿主只认 UPDATE 声明的矩形 —— 必须有人按时敲。
            vmware64_present_tick64();
            // ★ v0.9.39：ITIMER_REAL / alarm() 到期投递 SIGALRM（busybox `ping` 的 1 秒节拍就靠它）。
            //   放在这 16 Hz 切片里：到期精度 ~60ms，够 ping 用；且它只走"置未决位"，
            //   真正的投递仍在 syscall 出口 / IRQ 抢占出口（sig64 的那两条路径）。
            proc64_itimer_tick64();
        }
        if (g_ticks64 - t_beat < PIT_HZ_64) continue;   // 打点仍约 1 秒一次
        t_beat = g_ticks64;
        // ★ v0.9.33：ring3 驱动服务监督器。放在心跳线程而不是 GUI 帧循环：
        //   它可能**拉起进程**（要读 ELF = 磁盘 I/O），放进帧循环会撞看门狗
        //   （见 kernel-gui-frame-disk-io-safety 那条规矩）；而心跳线程本来就是空闲线程。
        g_heart_beats++;
        dbg64_line_begin64();
        dbg64_str("[TASK64] kheart beat=");
        dbg64_dec(g_heart_beats);
        dbg64_str(" switches=");
        dbg64_dec(g_switch_total);
        dbg64_str(" ticks_now=");
        dbg64_dec(g_ticks64);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// kwork：真占用 CPU 的计算线程（任务管理器的 CPU 曲线有了真数据来源）。
static void kwork_entry(void* arg) {
    (void)arg;
    static uint32_t buf[1024];
    for (uint32_t i = 0; i < 1024; i++) buf[i] = i * 2654435761u;

    uint64_t iters = 0;
    for (;;) {
        uint32_t acc = 0x9E3779B9u;
        for (int r = 0; r < 32; r++) {
            for (uint32_t i = 0; i < 1024; i++) acc = acc * 31u + buf[i];
        }
        iters++;
        g_work_iters = iters;
        buf[iters & 1023u] = acc;
        if (iters <= 3 || (iters % 256) == 0) {
            dbg64_line_begin64();
            dbg64_str("[TASK64] kwork iters=");
            dbg64_dec(iters);
            dbg64_str(" acc=0x");
            dbg64_hex64(acc);
            dbg64_nl();
            dbg64_line_end64();
        }
        task_yield64();                       // 礼貌线程：主动让出，别饿着桌面
    }
}

// ksum：有终点的一次性任务 —— 跑完自杀，验证"退出 + 回收"这条路径。
static void ksum_entry(void* arg) {
    (void)arg;
    uint64_t sum = 0;
    for (uint32_t i = 1; i <= 100000; i++) sum += (uint64_t)i * (uint64_t)(i & 0xFF);
    dbg64_line_begin64();
    dbg64_str("[TASK64] ksum done sum=0x");
    dbg64_hex64(sum);
    dbg64_str(" iters=100000\n");
    dbg64_line_end64();
    task_exit64();                            // 不返回
}

// ==================== kusb：USB 主机轮询线程（低优先级"礼貌"线程）====================
// 为什么放在 task64.cpp：内核里只有这里能创建内核线程（系统内核才有调度器；安装介质不编本文件）。
// 策略（不饿着桌面的关键）：
//   * 只在 g_ticks64 走过 USB64_POLL_TICKS（3 tick = 12ms，任务要求约 10ms；PIT 250Hz 下
//     2 tick=8ms、3 tick=12ms，取 3 更省 CPU）才调一次 usb64_poll64()；
//   * 其余时间全部 task_yield64()（sti; hlt 等到下一个 tick 再被轮转），所以一轮里它最多
//     花掉"读一次中断 TD 状态 + 解析一次 8 字节 HID 报告"的时间，桌面（任务 0）不会被占住；
//   * 调度器是轮转（没有优先级字段），"低优先级"就靠这里主动让出来体现。
// 时序：PIT 每 4ms 一个 tick -> 一次 poll 的间隔 <= 3 tick = 12ms；加上 UHCI 硬件每帧
//   （1ms）都会去试一次中断端点，按键从设备到桌面的延迟在 15ms 量级。
#ifndef VIMTU_INSTALLER_MEDIA
#define USB64_POLL_TICKS 3
static void kusb_entry(void* arg) {
    (void)arg;
    uint64_t last = g_ticks64;
    for (;;) {
        if (g_ticks64 - last >= USB64_POLL_TICKS) {
            last = g_ticks64;
            usb64_poll64();                  // 处理已完成的 HID 报告 + 重新武装中断 TD
        }
        task_yield64();                      // 其余时间让出 CPU（桌面/其它线程照常跑）
    }
}
#endif

// ==================== 任务退出压力路径（kstress，只进系统内核）====================
// 为什么需要它：调度器的"创建 → 运行 → 退出 → 回收"这条路平时只有 ksum 在启动期走一次，
//   帧错位 / 栈被回收后复用这类缺陷概率极低（上游一次 apic64 验收里偶发过一次 #GP：err=0x9834、
//   rip=…8A72 正是 task_switch_iret64 的那条 iretq，重跑 3 次都没复现）。kstress 用一个内置
//   内核线程反复创建/退出 N 个短命任务，把"正在退出的任务"和"正在回收别的任务栈的任务"
//   在时间上高频重叠。
// 触发方式：**系统内核启动时自动跑一小轮**（环境没法传参），轮数见 g_stress_target；
//   安装介质内核不编 task64.cpp，另外还用 #ifndef VIMTU_INSTALLER_MEDIA 挡一层，
//   保证压力路径绝不会跟着安装介质跑（task_stress_set_rounds64 只改轮数，不跑）。
// 为什么安静（子任务的 create/exit/reap 都不打日志，只在最后打一行汇总）：
//   每个子任务本来要打 3 行、200 个子任务就是 600 行、约 200 行/秒的串口写。这不是"日志多"
//   而已：别的模块里有一些**不持行锁**的长行（例如 [STORE64] init/kv 行），一旦被本压力路径
//   的日志从中间插进去，靠整行 exact-match 判定的验收脚本就会假失败（开发中 store64_test
//   就被这么搞挂过一次）。所以：压力子任务整体安静，判定改成"计数不变量 + 汇总行"。
// 串口证据（自动验收 tests/sched_stress_test.py 读它）：
//   [TASK64] stress spawn=<n> done=<n> reap=<n> live=<n> count=<n> fail=<mask> PASS|FAIL
//   fail 位：bit0 没创建够、bit1 回收没跟上、bit2 帧校验触发（致命）、bit3 有子任务没走到退出、
//            bit4 任务表占用槽位数与 g_task_count 不一致（回收路径被抢占过就会不一致）。
#ifndef VIMTU_INSTALLER_MEDIA
static const uint32_t    STRESS_BATCH    = 4;     // 一批同时创建几个
static void kstress_child_entry(void* arg) {
    // 干一点活再自杀：让子任务真的被 trampoline 调用过、被 PIT 抢占过，
    // 而不是"创建即销毁" —— 这样"正在跑的任务"和"刚变成 DEAD 的任务"在时间上重叠。
    uint64_t acc = (uint64_t)(uintptr_t)arg;
    for (int i = 0; i < 16; i++) acc = acc * 6364136223846793005ull + (uint64_t)i;
    stress_inc64(&g_stress_done);
    task_exit64();                            // 不返回：压力路径的主目标
}
static void kstress_entry(void* arg) {
    (void)arg;
    const uint32_t target = g_stress_target;
    uint32_t spawned = 0, stalls = 0;

    // 标定"一个 tick 大约自旋多少次"：放大镜用它做上界，保证中断被关掉时也能有界退出
    {
        volatile uint64_t spin = 0;
        const uint64_t t0 = g_ticks64;
        while (g_ticks64 == t0 && spin < 4000000ull) spin++;
        g_stress_pad_iters = spin ? spin * 12ull : 200000ull;
    }

    while (spawned < target) {
        uint32_t made = 0;
        for (uint32_t k = 0; k < STRESS_BATCH && spawned < target; k++) {
            // quiet=1：子任务的 create/exit/reap 都不打日志（原因见上面"为什么安静"）
            const int id = task_create_ex64("kstk", kstress_child_entry,
                                            (void*)(uintptr_t)(spawned + 1), 1);
            if (id < 0) break;                // 槽位/堆暂时不够：让出去，等回收跟上再来
            spawned++; made++;
            g_stress_spawn = spawned;
        }
        if (made == 0) {
            if (++stalls > (uint32_t)(8 * PIT_HZ_64)) break;   // 长时间创建不成功 -> 记 FAIL
        } else {
            stalls = 0;
        }
        task_yield64();                       // 让子任务跑起来、退出、被别人回收
    }

    // 有界等待回收跟上：回收发生在别的任务的 task_yield64 里，所以这里必须一直让出
    uint64_t spin = 0;
    while (g_stress_reap < g_stress_spawn && spin < (uint64_t)(16 * PIT_HZ_64)) {
        task_yield64();
        spin++;
    }

    // ★ 硬不变量：任务表里"被占用的槽位数"必须等于调度器自己的计数（g_task_count）。
    //   为什么查这个：回收路径一旦被抢占，"过期的那半截"会重复处理同一个槽
    //   （二次 kfree / 重复 g_task_count-- / 把已被新任务复用的槽写成 FREE）。
    //   这里直接把两者对拍，不一致就是 FAIL（不依赖日志行数，安静模式下也照样抓得到）。
    uint64_t live = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        Task64Info inf;
        if (task_info64(i, &inf)) live++;
    }

    uint32_t fail = 0;
    if (g_stress_spawn < target)              fail |= 1;    // 没能创建够
    if (g_stress_reap < g_stress_spawn)       fail |= 2;    // 回收没跟上
    if (g_frame_probe_fail != 0)              fail |= 4;    // 帧校验触发（致命）
    if (g_stress_done != g_stress_spawn)      fail |= 8;    // 有子任务没走到退出
    if (live != (uint64_t)task_count64())     fail |= 16;   // 槽位数与 g_task_count 不一致

    dbg64_line_begin64();
    dbg64_str("[TASK64] stress spawn=");
    dbg64_dec(g_stress_spawn);
    dbg64_str(" done=");
    dbg64_dec(g_stress_done);
    dbg64_str(" reap=");
    dbg64_dec(g_stress_reap);
    dbg64_str(" live=");
    dbg64_dec(live);
    dbg64_str(" count=");
    dbg64_dec((uint64_t)task_count64());
    dbg64_str(" fail=");
    dbg64_dec((uint64_t)fail);
    dbg64_str(fail == 0 ? " PASS\n" : " FAIL\n");
    dbg64_line_end64();

    task_exit64();                            // 压力线程自己也走一遍退出（不返回）
}

// 只调轮数（不跑）：留给"想压更大一轮"的调用点（终端命令/验收脚本）用；0 = 不改。
void task_stress_set_rounds64(uint32_t n) { if (n) g_stress_target = n; }
#endif

// 批次 A 后半：新增 API 的启动自检（都在抢占打开之前；只做可逆/只读操作，失败就打 FAIL）。
// 用到的操作都有明确护栏，不会影响随后要跑的内置线程：
//   * find_by_name：真名（kwork）必须找到、假名必须 -1；
//   * mark_critical + task_kill64：关键任务必须被**拒绝**（-2），然后撤销标记；
//   * set_slice：设 3 再设回默认 2；
//   * force_remove：建一个临时线程（只让出 CPU）后强杀，必须成功且名字随之消失；
//   * force_remove(idle) / 不存在的 id：必须被护栏拒绝；
//   * diag：打印任务表诊断（一行一个槽 + 汇总），供串口/终端核验。
static void task64_force_dummy_entry(void* arg) {
    (void)arg;
    for (;;) task_yield64();
}

static int task64_api_selftest64() {
    int fail = 0;
    const int kid = task64_find_by_name64("kwork");
    if (kid <= 0) fail |= 1;
    if (task64_find_by_name64("no-such-task-64") != -1) fail |= 1;
    if (kid > 0) {
        if (task64_mark_critical64((uint32_t)kid, 1) != 0) fail |= 2;
        if (task_kill64((uint32_t)kid) != -2) fail |= 4;          // 关键任务拒绝（-2）
        if (task64_mark_critical64((uint32_t)kid, 0) != 0) fail |= 8;
        if (task64_set_slice64((uint32_t)kid, 3) != 0) fail |= 16;
        if (task64_set_slice64((uint32_t)kid, TASK64_SLICE_TICKS) != 0) fail |= 16;
    }
    if (task64_force_remove64(0) != -1) fail |= 32;               // idle 护栏
    if (task64_force_remove64(0xFFFFFFFFu) != -1) fail |= 32;     // 不存在的 id
    const int tmp = task_create64("kforce", task64_force_dummy_entry, nullptr);
    if (tmp <= 0) {
        fail |= 64;
    } else {
        const uint32_t tid = (uint32_t)tmp;
        if (task64_force_remove64(tid) != 0) fail |= 64;
        if (task64_find_by_name64("kforce") != -1) fail |= 64;
    }
    if (task64_proc_threads64(0xFFFFFFFFu) != 0) fail |= 128;     // 无此任务的进程视角统计
    if (task64_proc_cpu_permille64(0xFFFFFFFFu) != 0) fail |= 128;
    task64_diag64();                                              // 诊断输出（真实槽位快照）

    dbg64_line_begin64();
    dbg64_str(fail == 0 ? "[TASK64] api selftest PASS\n" : "[TASK64] api selftest FAIL mask=");
    if (fail) { dbg64_dec((uint64_t)fail); dbg64_nl(); }
    dbg64_line_end64();
    return fail;
}

void task_start64() {
    if (g_sched_on) return;

    const int st = task_selftest64();
    if (st != 0) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] selftest FAIL mask=");
        dbg64_dec((uint64_t)st);
        dbg64_nl();
        dbg64_line_end64();
    }

    task_create64("kheart", kheart_entry, nullptr);
    task_create64("kwork",  kwork_entry,  nullptr);
    task_create64("ksum",   ksum_entry,   nullptr);
#ifndef VIMTU_INSTALLER_MEDIA
    // 退出压力路径：只在系统内核启动时跑（见下面 kstress 的说明；安装介质内核不编本文件）
    task_create64("kstress", kstress_entry, nullptr);
    // USB 主机轮询线程（kusb）：启动期先建好，usb64_init64() 之后它就有活可干
    // （init 之前 usb64_poll64() 会因为 !g_ready 直接返回，不会碰到半初始化状态）。
    task_create64("kusb", kusb_entry, nullptr);
#endif
    // 批次 A 后半：新增 API 的启动自检（抢占打开之前做，临时线程 kforce 会被立刻强杀回收）
    (void)task64_api_selftest64();


    g_sched_on = true;
    task_apply_ctx64(&g_tasks[g_cur < 0 ? 0 : g_cur]);   // 抢占打开前先把当前任务的上下文装好（任务 0 -> 0x80000）
    dbg64_line_begin64();
    dbg64_str("[TASK64] scheduler up tasks=");
    dbg64_dec((uint64_t)g_task_count);
    dbg64_str(" cur=");
    dbg64_str(task_current_name64());
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 对外：任务侧接口 ====================
void task_yield64() {
    task_drain_reap();                       // 任务上下文：这里才允许 kfree
    __asm__ volatile("sti; hlt");            // 等到下一个 tick，由调度器轮转
    // ★ 本批（③）：**安全点**。task_kill64 现在只置 kill_req + 唤醒（不再当场置 DEAD + 回收栈），
    //   而被杀的任务必须**自己**走到某个安全点才会退栈。只挂 task_sleep64 / task64_block64 不够：
    //   纯 task_yield64 循环的内核线程（kheart / kusb / ext4vol 的有界等待）永远到不了那里 ——
    //   于是 task_kill64 每次都退化成"2 秒后的强杀 + 泄漏栈"（③ 等于没修）。
    //   放在 hlt **之后**而不是之前：只有"已经被重新调度回来"才算安全点（此刻本任务的现场在
    //   自己的内核栈上是完整的，PIT 帧也早已被 iretq 消费）。没有 kill_req 时只有一次 load + 分支。
    task64_kill_safepoint64();
}

void task_sleep64(uint32_t ms) {
    if (g_cur < 0) return;
    Task64* c = &g_tasks[g_cur];
    const uint64_t until = g_ticks64 + (uint64_t)ms_to_ticks64(ms ? ms : 1);
    if (until <= g_ticks64) return;
    c->state     = TASK64_SLEEP;
    c->wake_tick = until;
    while (g_tasks[g_cur].state == TASK64_SLEEP && g_cur >= 0) {
        task_yield64();
        if (g_tasks[g_cur].state == TASK64_SLEEP && g_ticks64 >= until) {
            g_tasks[g_cur].state = TASK64_READY;      // 兜底（万一错过唤醒扫描）
        }
    }
    // ★ 本批：**安全点**。这里覆盖 sleep 型等待（fd64 的 pipe/poll、sock64、flock64、
    //   proc64 wait4 的轮询都在 task_sleep_ms64 上）。为什么在这里而不是只靠 syscall 出口：
    //   exit_group 杀掉的兄弟可能正卡在"醒了以后再访问一次用户内存"的循环里；在那之前退栈，
    //   就不会用到一个已经被 p64_exit64 拆掉的地址空间。
    //   没有 kill_req 时它只多一次 load + 分支（热路径可以接受）。
    task64_kill_safepoint64();
}

[[noreturn]] void task_exit64() {
    if (g_cur < 0) {
        for (;;) __asm__ volatile("cli; hlt");
    }
    const int me = g_cur;
    Task64* c = &g_tasks[me];

    // ★ 本批：被**协作式 kill** 的任务不再打 `[TASK64] exit` —— 它的"退栈证据"已经是
    //   task64_kill_proc64 打的那条 `[TASK64] kill id=… name=thr`（kill_req 就是这个标记）。
    //   为什么必须二选一：tests/mt64_test.py 的 R18 用不变量 `reap == exit + kill` 判"线程栈
    //   没泄漏"；同一条线程若既打 kill 又打 exit，两边各 +1 会让 n_treap 少算，判据假红。
    //   注意：只跳过 exit 行，reap 行照样打（quiet 不动），泄漏仍然可观测。
    if (!c->quiet && !c->kill_req) {          // 压力子任务安静退出（原因见下面 kstress 段的"为什么安静"）
        dbg64_line_begin64();
        dbg64_str("[TASK64] exit name=");
        dbg64_str(c->name);
        dbg64_str(" id=");
        dbg64_dec(c->id);
        dbg64_str(" ticks=");
        dbg64_dec(c->ticks);
        dbg64_nl();
        dbg64_line_end64();
    }

    // ★ 从"置 DEAD"到"切走"这一段必须**不可被中断**（这里原来是 IF=1 的，真缺陷）：
    //   否则 PIT 会落在"g_cur 已经指向下一个任务、而 CPU 还站在正在死掉的这个任务的栈上"的
    //   窗口里 —— schedule64 会把 next->frame 记成"死任务栈上的一个帧"，而那个栈紧接着就会被
    //   回收（还会被新任务复用）；之后 iretq 进那个帧弹到的就是垃圾 cs/ss（现象同上游那次：
    //   task_switch_iret64 的 iretq 上 #GP、err 是个不像错误码的选择子）。cli 之后这个窗口不存在。
    //   不恢复 IF：本函数不返回，切走靠目标帧的 rflags 恢复（IF=1）；halt 分支本来就要 IF=0。
    const uint64_t if_hold = dbg64_irq_save64();
    (void)if_hold;
    c->state = TASK64_DEAD;
    c->frame = 0;                            // 死任务不再需要帧
    task64_release_ring3_slot64(me);         // ★ 批次 B：自杀路径也清 ring3 槽位状态（见文件首说明）
    int next = pick_next_in(g_tasks, me, TASK64_MAX);
    if (next < 0) next = 0;                  // 没有别的就绪任务：回 idle（任务 0）
    if (next == me) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] idle exited -> halt\n");
        dbg64_line_end64();
        for (;;) __asm__ volatile("cli; hlt");
    }

    Task64* n = &g_tasks[next];
    g_cur = next;
    n->state = TASK64_RUNNING;
    n->switches++;
    n->slice_left = n->slice_ticks ? n->slice_ticks : TASK64_SLICE_TICKS;   // 同上：每任务时间片
    g_switch_total++;                            // ★ 自杀路径也算一次切换（原来就在这条语句上，
                                                 //   A3 下半插 FPU 那一行时**别把它挤掉** ——
                                                 //   task_switch_total64() 是 taskmgr/诊断打点的来源）
    task64_fpu_switch64(nullptr, n, me, next);   // ★ A3 下半：死任务的现场不用存，只取目标任务的
    task_apply_ctx64(n);                     // ★ 同上：交给下一个任务前把上下文全部装载好
    task_frame_guard64("exit", n, next);     // ★ 切走前校验目标帧（垃圾帧 -> 停下报告，绝不 iretq）
    task_switch_iret64(n->frame);            // 不返回
    for (;;) __asm__ volatile("cli; hlt");   // 不可达
}

// ==================== 对外：查询 ====================
// ★ 给 kernel/usermode64.cpp 用：进 ring3 之前把 TSS.rsp0 指向**当前任务**的内核栈顶
//   （ring3 -> ring0 的中断/系统调用靠它切栈）。任务 0（kmain）没有登记的栈顶，
//   返回引导期安全栈顶 TASK64_TASK0_RSP0（= 0x80000，来源见本文件上方说明）。
//   注意：本函数只报告"当前任务的栈顶"，不改调度算法。
extern "C" uint64_t task_kstack_top_current64() {
    if (g_cur < 0) return TASK64_TASK0_RSP0;
    return task_rsp0_of(&g_tasks[g_cur]);
}

// syscall64 的 getpid/sleep_ms 走这两个薄封装（C 链接，便于 weak 引用）
extern "C" uint32_t task_current_id_64() { return task_current_id64(); }
extern "C" void     task_sleep_ms64(uint32_t ms) { task_sleep64(ms); }

uint32_t task_current_id64() {
    if (g_cur < 0) return 0xFFFFFFFFu;
    return g_tasks[g_cur].id;
}

const char* task_current_name64() {
    if (g_cur < 0) return "none";
    return g_tasks[g_cur].name;
}
int task_count64() { return (int)g_task_count; }
uint64_t task_switch_total64() { return g_switch_total; }
uint64_t task_heartbeats64()    { return g_heart_beats; }
uint64_t task_work_iters64()    { return g_work_iters; }

// ==================== 批次 C：进程 / 地址空间相关的访问器 ====================
// 说明：本文件不认识 Proc64（proc64.cpp 的私有结构），只保存 proc64 交进来的三个数值。
// 这样做的好处是"调度器切换"这条最敏感的路径上不引入任何跨模块调用/分配/日志。
void* task_proc_of_current64() {
    if (g_cur < 0) return nullptr;
    return g_tasks[g_cur].proc;
}
extern "C" int task_slot_current64() { return g_cur; }
int task_slot_of_id64(uint32_t id) {
    for (int i = 0; i < TASK64_MAX; i++) {
        if (g_tasks[i].state != TASK64_FREE && g_tasks[i].id == id) return i;
    }
    return -1;
}
// 把一个任务绑定到进程的地址空间。必须在任务被调度到之前调用（proc64 在 fork 里
// 是在关中断的系统调用上下文里做的，PIT 进不来，不存在"先跑起来再绑定"的窗口）。
// ★ A3 下半实测提醒：**这条假设在 proc64_start_elf64 的"建任务 -> 绑定"路径上不成立**
//   （任务建好就 READY，PIT 正好落进那两条语句之间时新任务会先跑起来、proc 还是 nullptr；
//   症状是 musl 的 arch_prctl(ARCH_SET_FS) 走不到 proc64_set_fs_base64，TLS/errno 立刻 #PF
// 把一个任务绑定到进程的地址空间。必须在任务被调度到之前调用（proc64 在 fork 里
// 是在关中断的系统调用上下文里做的，PIT 进不来，不存在"先跑起来再绑定"的窗口）。
// ★ A3 下半实测提醒：**这条假设在 proc64_start_elf64 / fork 的"建任务 -> 绑定"路径上不成立**
//   （任务建好就 READY，PIT 正好落进那两条语句之间时新任务会先跑起来、proc 还是 nullptr；
//   症状是 musl 的 arch_prctl(ARCH_SET_FS) 走不到 proc64_set_fs_base64，TLS/errno 立刻 #PF
//   cr2=0）。task_create_ex64 因此把新任务先挂成 TASK64_SLEEP(wake=下一 tick)，
//   这里**绑定成功就立刻放行**（把窗口收成"零"：绑定语句一执行任务就可跑）。
int task_bind_proc64(uint32_t task_id, void* proc, uint64_t cr3, uint64_t fs_base) {
    const int slot = task_slot_of_id64(task_id);
    if (slot < 0) return -1;
    Task64* t = &g_tasks[slot];
    t->proc        = proc;
    t->mm_cr3      = cr3;
    t->mm_fs_base  = fs_base;
    if (t->state == TASK64_SLEEP && t->wake_tick > g_ticks64) {   // 还没到"下一 tick"：立刻放行
        t->wake_tick = 0;
        t->state = TASK64_READY;
    }
    return 0;
}
// 只改地址空间参数（arch_prctl(ARCH_SET_FS) 之后要立刻生效；CR3 在 execve 后不变）
void task_update_mm64(uint32_t task_id, uint64_t cr3, uint64_t fs_base) {
    const int slot = task_slot_of_id64(task_id);
    if (slot < 0) return;
    if (cr3) g_tasks[slot].mm_cr3 = cr3;
    g_tasks[slot].mm_fs_base = fs_base;
}
// ★ v0.9.45（W2）：只改 TEB 基址（proc64_set_gs_base64 调；与 task_update_mm64 分开，
//   因为 CR3/FS 在 execve 后会整批换，而 GS.base 只在进程自己请求时变）。
void task_update_gs64(uint32_t task_id, uint64_t gs_base) {
    const int slot = task_slot_of_id64(task_id);
    if (slot < 0) return;
    g_tasks[slot].mm_gs_base = gs_base;
}
// 临时把当前任务的地址空间换成 cr3（0 = 恢复内核地址空间）；见 task64.h 的说明。
void task_set_current_mm64(uint64_t cr3, uint64_t fs_base) {
    if (g_cur < 0) return;
    g_tasks[g_cur].mm_cr3 = cr3;
    g_tasks[g_cur].mm_fs_base = fs_base;
    task64_load_cr364(cr3 ? cr3 : g_task64_kernel_cr364);
    task64_load_fs_base64(g_tasks[g_cur].proc ? fs_base : 0);
}
// 给 usermode64.cpp 用：进 ring3 之前要把 SYSCALL 入口的切栈目标指到当前任务的专用栈
extern "C" uint64_t task_syscall_stack_top64() {
    if (g_cur < 0) return syscall64_static_kstack_top64();
    const Task64* t = &g_tasks[g_cur];
    return t->syscall_kstack ? t->syscall_kstack : syscall64_static_kstack_top64();
}
// 给 proc64.cpp 用：当前进程对应的任务 id（进程里有 1 个任务时就是它）
uint32_t task_current_id64_via_slot64() {
    if (g_cur < 0) return 0xFFFFFFFFu;
    return g_tasks[g_cur].id;
}

int task_info64(int idx, Task64Info* out) {
    if (!out || idx < 0 || idx >= TASK64_MAX) return 0;
    const Task64* t = &g_tasks[idx];
    if (t->state == TASK64_FREE) { tz_memset(out, 0, sizeof(Task64Info)); return 0; }

    out->id          = t->id;
    out->state       = t->state;
    out->ticks       = t->ticks;
    out->switches    = t->switches;
    out->stack_bytes = (uint64_t)TASK64_STACK_BYTES;
    out->is_current  = (idx == g_cur) ? 1u : 0u;
    for (int i = 0; i < TASK64_NAME_MAX; i++) out->name[i] = t->name[i];
    out->name[TASK64_NAME_MAX - 1] = 0;
    return 1;
}

// ==================== 自检 ====================
// 位含义：bit0 帧布局、bit1 轮转顺序、bit2 槽位扫描、bit3 栈对齐/ABI
int task_selftest64() {
    int fail = 0;

    // ---- bit0：初始帧逐字段校验（用一个本地缓冲当栈顶）----
    static uint8_t tmp_stack[512] __attribute__((aligned(16)));
    tz_memset(tmp_stack, 0xA5, sizeof(tmp_stack));
    const uint64_t top = (((uint64_t)(uintptr_t)tmp_stack) + sizeof(tmp_stack)) & ~(uint64_t)0xF;
    const uint64_t fbase = task_build_frame(top);
    if (fbase != top - (uint64_t)PR64_SIZE) fail |= 1;

    const pt_regs64* f = (const pt_regs64*)(uintptr_t)fbase;
    if (f->gs != 0x10 || f->fs != 0x10 || f->es != 0x10 || f->ds != 0x10) fail |= 1;
    if (f->cs != 0x08) fail |= 1;
    if (f->rflags != 0x202) fail |= 1;
    if (f->rip != (uint64_t)(uintptr_t)task_trampoline64) fail |= 1;
    if (PR64_SIZE != 0xD0) fail |= 1;
    if ((uint64_t)(uintptr_t)f + PR64_SIZE != top) fail |= 1;

    // ---- bit1：轮转顺序（本地表，不动真表）----
    {
        // 为什么必须 static（真缺陷级）：128 槽 × sizeof(Task64)=688 B = 86 KiB，放栈上直接压穿
        //   TASK64_STACK_BYTES(32 KiB) 的内核栈 —— 一进自检就踩烂任务 0 的栈。
        //   能 static 的前提已核对：task_selftest64 只被 task_start64 调用一次（g_sched_on 幂等闸门），
        //   不递归、不重入，也没有第二个上下文会同时用它；函数内自己 memset，与真表 g_tasks 无交集。
        static Task64 tbl[TASK64_MAX];
        tz_memset(tbl, 0, sizeof(tbl));
        tbl[1].state = TASK64_READY;
        tbl[2].state = TASK64_READY;
        if (pick_next_in(tbl, 0, TASK64_MAX) != 1) fail |= 2;
        if (pick_next_in(tbl, 1, TASK64_MAX) != 2) fail |= 2;
        if (pick_next_in(tbl, 2, TASK64_MAX) != 1) fail |= 2;
        tbl[1].state = TASK64_FREE;
        if (pick_next_in(tbl, 0, TASK64_MAX) != 2) fail |= 2;
        tbl[2].state = TASK64_FREE;
        if (pick_next_in(tbl, 0, TASK64_MAX) != -1) fail |= 2;   // 没有就绪任务 -> -1
    }

    // ---- bit2：槽位扫描（FREE 槽必须能被找到，且创建过的槽不是 FREE）----
    {
        int free_slots = 0, used_slots = 0;
        for (int i = 0; i < TASK64_MAX; i++) {
            if (g_tasks[i].state == TASK64_FREE) free_slots++;
            else used_slots++;
        }
        if (used_slots != (int)g_task_count) fail |= 4;
        if (free_slots + used_slots != TASK64_MAX) fail |= 4;
    }

    // ---- bit3：栈对齐（ABI）----
    {
        static const uint64_t kTop = 0x10000;
        const uint64_t aligned = (kTop + TASK64_STACK_BYTES) & ~(uint64_t)0xF;
        if ((aligned - 8) % 16 != 8) fail |= 8;
    }

    // ---- bit4（★ 本批）：协作式终止的状态机（表级，不建真任务）----
    //   验的是这条链：kill_req -> wake -> 安全点自杀 -> 才 DEAD/reap。
    //   只要有一条不成立就说明"杀掉兄弟之后立刻回收栈"的窗口又回来了。
    {
        Task64 t;
        tz_memset(&t, 0, sizeof(t));
        t.id    = 0x7100u;                       // 假 tid：绝不与真任务撞
        t.state = TASK64_SLEEP;
        t.wake_tick = 1234;
        t.kill_req  = 1;                         // 模拟 task64_kill_proc64 的请求
        // ① 请求 + 唤醒之后必须是 READY（能被调度到），且**仍然不是 DEAD** ——
        //    "唤醒"不等于"已经退栈"，此时回收路径绝不能碰它的栈。
        if (task64_wake_in64(&t, 1, t.id) != 1) fail |= 16;
        if (t.state != TASK64_READY) fail |= 16;
        if (t.state == TASK64_DEAD) fail |= 16;
        // ② 安全点判据：有 kill_req -> 必须自杀；没有 -> 绝不许自杀。
        if (!task64_safepoint_action_in64(&t)) fail |= 16;
        t.kill_req = 0;
        if (task64_safepoint_action_in64(&t)) fail |= 16;
        // ③ 自杀之后才轮到 DEAD（task_exit64 的产物）；DEAD 之后安全点不再动作。
        t.kill_req = 1;
        t.state    = TASK64_DEAD;
        t.frame    = 0;
        if (task64_safepoint_action_in64(&t)) fail |= 16;
        // ④ 兜底判据：未到截止 tick 不许强杀；到了才许；已经 DEAD 的绝不再强杀。
        Task64 q;
        tz_memset(&q, 0, sizeof(q));
        q.state = TASK64_SLEEP;
        q.kill_req = 1;
        q.kill_deadline_tick = 100;
        if (task64_kill_expired_in64(&q, 99)) fail |= 16;
        if (!task64_kill_expired_in64(&q, 100)) fail |= 16;
        q.state = TASK64_DEAD;
        if (task64_kill_expired_in64(&q, 500)) fail |= 16;      // 已 DEAD：不许二次强杀
        q.state = TASK64_READY;
        q.kill_req = 0;
        if (task64_kill_expired_in64(&q, 500)) fail |= 16;      // 没有请求：不许强杀
    }

    // ---- bit5（★ 本批 ②）：强杀任务的**有界延迟栈回收**判据（表级，不建任务、不 kfree）----
    //   验的是：只有 kill_forced + DEAD + **已过** stack_reclaim_tick 才允许回收那块 32 KiB 内核栈。
    //   任何一条不成立却没被拒绝 -> 就是"还可能被调度/正在用的栈被 free"的窗口。
    {
        Task64 s;
        tz_memset(&s, 0, sizeof(s));
        s.id                 = 0x7200u;          // 假 tid：绝不与真任务撞
        s.state              = TASK64_DEAD;
        s.kill_forced        = 1;
        s.stack_reclaim_tick = 1000;
        if (task64_reclaim_due_in64(&s, 999))  fail |= 32;   // 宽限期内：绝不许回收
        if (!task64_reclaim_due_in64(&s, 1000)) fail |= 32;  // 到点：必须回收
        if (!task64_reclaim_due_in64(&s, 5000)) fail |= 32;  // 过了点也回收（单调）
        s.state = TASK64_READY;
        if (task64_reclaim_due_in64(&s, 5000)) fail |= 32;   // 还活着（READY）：绝不许回收
        s.state = TASK64_DEAD;
        s.kill_forced = 0;
        if (!task64_reclaim_due_in64(&s, 5000)) fail |= 32;  // 协作式退出（栈已自己退干净）：走普通回收
        s.kill_forced        = 1;
        s.stack_reclaim_tick = 0;
        if (!task64_reclaim_due_in64(&s, 5000)) fail |= 32;  // 没排期（不该出现）：立即回收，绝不把槽卡死
    }
    if (fail & 32) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] stack-reclaim selftest FAIL mask=32\\n");
        dbg64_line_end64();
    }
    if (fail & 16) {
        dbg64_line_begin64();
        dbg64_str("[TASK64] kill-gate selftest FAIL mask=16\\n");
        dbg64_line_end64();
    }

    if (fail == 0) { dbg64_line_begin64(); dbg64_str("[TASK64] selftest PASS\\n"); dbg64_line_end64(); }
    return fail;
}

// ==================== 终止其它任务 ====================
int task_kill64(uint32_t id) {
    if (id == 0) return -1;                       // idle 不可杀
    for (int i = 0; i < TASK64_MAX; i++) {
        Task64* t = &g_tasks[i];
        if (t->state == TASK64_FREE || t->id != id) continue;
        if (i == g_cur) return -1;                // 不能杀当前正在跑的任务
        if (t->state == TASK64_DEAD) return -1;   // 已经在死队列里
        // 关键任务（task64_mark_critical64 / idle）：拒绝并打点（32 位 task_kill_by_id 的语义）
        //   ★ 这条打点**必须继续存在**：boot 自检（task64_api_selftest64 = mark_critical 之后
        //     task_kill64 必须得 -2）与 tests/mt64_test.py 的 R20 都按
        //     `[TASK64] kill denied reason=critical` 判"关键任务被拒绝"。
        if (t->critical) {
            dbg64_line_begin64();
            dbg64_str("[TASK64] kill denied reason=critical id=");
            dbg64_dec(t->id);
            dbg64_str(" name=");
            dbg64_str(t->name);
            dbg64_nl();
            dbg64_line_end64();
            return -2;
        }

        // ★ 本批（③）：**安全点收口**（与 task64_kill_proc64 同一纪律）。
        //   旧写法是"置 DEAD + 挂回收队列（+ 回收路径 kfree 栈）"：目标若正阻塞在内核里
        //   （futex 等待 / sleep / poll / 磁盘读），它的调用帧还压在 32 KiB 内核栈上 ——
        //   栈被 kfree 之后再被恢复就是 use-after-free（task64_kill_proc64 踩过同一条）。
        //   现在只置 kill_req + 截止 tick 并唤醒，什么都不碰：
        //     内核线程（proc == nullptr）：下一个安全点（task_sleep64 / task64_block64 /
        //       task_yield64）-> task64_kill_safepoint64 -> proc64_thread_exit64 的 p==NULL
        //       分支 -> task_exit64 退栈；
        //     进程里的任务：同上，但 proc64_thread_exit64 走线程/进程门控。
        //   它自己走 task_exit64 之后才 DEAD，才轮到 task_drain_reap 回收栈。
        //   2 秒内没到安全点 -> task64_maintenance64 强杀兜底（task64_force_dead64，有界延迟回收）。
        if (t->kill_req) return 0;                // 已经请求过：不重复打点
                                                  //   （判据按"kill 行数 == 回收行数"，重复行会假红）
        const uint32_t tid = t->id;
        // 置请求 + 唤醒必须一步完成（PIT 若落在中间，SLEEP 的那条会错过这次唤醒）。
        const uint64_t if_save = dbg64_irq_save64();
        t->kill_req           = 1;
        t->kill_deadline_tick = g_ticks64 + (uint64_t)PIT_HZ_64 * 2ULL;   // 与 kill_proc 同一条兜底
        (void)task64_wake_in64(g_tasks, TASK64_MAX, tid);   // 只改 state/wake_tick，不分配/不打点
        dbg64_irq_restore64(if_save);
        // 打点格式由 task64_kill_log64 保证：`[TASK64] kill id=<n> name=<s> reason=kill64`。
        //   ★ 两个子串 `[TASK64] kill id=` 与 `name=` 是判据依赖，格式勿改。
        task64_kill_log64(t, "kill64");
        return 0;
    }
    return -1;
}

// ==================== ★ 本批：线程 / futex 用的任务侧原语 ====================
// 为什么单独一段而不是复用 task_sleep64（★ 这是本批最容易写错的地方）：
//   task_sleep64 的循环里有一条"兜底"：`if (还在睡 && g_ticks64 >= until) state = READY`。
//   它把"到点了"和"被唤醒"混成一件事 —— futex 的语义要求**被唤醒立即返回 0**、
//   超时才返回 -ETIMEDOUT，而那条兜底会让"超时判定"永远先于调用方的判定成立。
//   所以这里单独写一个**只判状态、不改状态**的等待循环：谁把 state 改掉谁负责语义。
//
// 为什么用 wake_tick==0 区分"被唤醒"与"超时"：
//   task64_block64 把 wake_tick 设成 deadline；task_wake_scan 到点只改 state（wake_tick 保持 deadline）；
//   而 task64_wake64 显式把 wake_tick 清 0。于是循环退出后读 wake_tick 就能把两者分开，
//   不需要额外的"被唤醒"标志位（也就不会多一个可能不更新的字段）。
int task64_block64(uint64_t deadline_tick) {
    if (g_cur < 0) return 1;                       // 没有调度器：不可能真睡，按超时处理（绝不忙等）
    const int me = g_cur;
    if (deadline_tick == 0) deadline_tick = 1;     // 0 的意思是"立刻超时"，但心跳扫描要 >= 1
    Task64* c = &g_tasks[me];
    c->state     = TASK64_SLEEP;
    c->wake_tick = deadline_tick;
    while (g_tasks[me].state == TASK64_SLEEP) {
        task_yield64();                            // 让出到下一个 tick（内部 sti;hlt + 回收）
    }
    // ★ 本批：安全点。futex WAIT 被 task64_wake64 唤醒之后就走这里退栈（不再回到
    //   futex64_wait64 的摘链/统计代码）—— 即使调用方还没回到 syscall 出口也安全。
    task64_kill_safepoint64();
    // state 已经不是 SLEEP 了：被 task64_wake64 显式唤醒（wake_tick=0）、超时唤醒（wake_tick=deadline）。
    //   只有第一种算"被唤醒"。（"或者被杀（DEAD）"那一支现在由上面的安全点接管，不会再落到这里。）
    return (g_tasks[me].wake_tick == 0) ? 0 : 1;
}

// 只挂牌不等待：给 futex 的"登记 -> 睡"这段窗口用（见 futex64_wait64 的丢失唤醒说明）。
//   ★ 调用方必须保证"挂牌"与"出临界区"之间不会有第二个 CPU 的唤醒动作看不到本任务
//     —— 单核下靠关中断即可（futex64 就是这么用的）。
void task64_sleep_arm64(uint64_t deadline_tick) {
    if (g_cur < 0) return;
    Task64* c = &g_tasks[g_cur];
    c->state     = TASK64_SLEEP;
    c->wake_tick = deadline_tick ? deadline_tick : 1;
}

int task64_wake64(uint32_t id) {
    // ★ 本批：真表与自检共用表级助手（自检要验"kill_req -> wake -> 安全点 -> 才 reap"这条链，
    //   但不许建真任务，所以判据必须只依赖传入的表）。
    return task64_wake_in64(g_tasks, TASK64_MAX, id);
}

// ==================== ★ 本批：协作式终止的安全点 ====================
uint32_t task64_current_kill_req64(void) {
    if (g_cur < 0) return 0;
    return g_tasks[g_cur].kill_req ? 1u : 0u;
}

// 安全点：**只在自己的上下文里**退栈。没有 kill_req 时立即返回（热路径只有一次 load + 分支）。
// ★ 为什么必须在这里而不是让 kill 方替它收尾：kill 方替它置 DEAD + kfree 栈的时候，
//   这条任务可能还阻塞在内核里（futex/sleep/poll），栈一 free 再恢复就是 use-after-free。
// 退出路径与 mt64 的尾巴同源：futex 摘链（幂等）-> proc64_thread_exit64 的统一门控 -> task_exit64。
//   * proc64_thread_exit64 末尾一定是 task_exit64（不返回），所以本函数只有"不该死"时才返回；
//   * 先清 want_group_exit：组退出是**发起者**的事（它已经按 proc 指针把兄弟都请求了一遍），
//     被请求者只该死自己，不许再按组杀一遍。
extern "C" void task64_kill_safepoint64(void) {
    if (g_cur < 0) return;
    Task64* c = &g_tasks[g_cur];
    if (!task64_safepoint_action_in64(c)) return;

    const uint32_t tid = c->id;
    c->want_group_exit    = 0;
    c->kill_deadline_tick = 0;
    // ★ kill_req **故意不清**：task_exit64 靠它识别"这条线程的退栈证据是 kill 行，
    //   不要再打 [TASK64] exit"（见 task_exit64 里那段解释，tests/mt64_test.py R18 依赖它）。
    dbg64_line_begin64();
    dbg64_str("[TASK64] kill self id=");
    dbg64_dec(tid);
    dbg64_str(" name=");
    dbg64_str(c->name);
    dbg64_str(" reason=safepoint");
    dbg64_nl();
    dbg64_line_end64();
    futex64_thread_exit64(tid);          // 幂等：先把可能还挂着的等待槽摘掉
    proc64_thread_exit64(0, 0);          // 统一门控（others>0 只死自己 / 否则完整收尾），内部不返回
    task_exit64();                       // 防御：没有进程上下文时（不该发生）也必须退栈
}


uint32_t task64_current_tid64() { return task_current_id64(); }

void task64_set_clear_child_tid64(uint64_t va) {
    if (g_cur < 0) return;
    g_tasks[g_cur].clear_child_tid = va;
}
uint64_t task64_current_clear_child_tid64() {
    if (g_cur < 0) return 0;
    return g_tasks[g_cur].clear_child_tid;
}
int task64_current_is_thread64() {
    if (g_cur < 0) return 0;
    return (int)g_tasks[g_cur].is_thread;
}
void task64_set_thread_flags64(uint32_t is_thread, uint32_t want_group_exit) {
    if (g_cur < 0) return;
    g_tasks[g_cur].is_thread       = is_thread ? 1u : 0u;
    g_tasks[g_cur].want_group_exit = want_group_exit ? 1u : 0u;
}
void task64_set_want_group_exit64(uint32_t v) {
    if (g_cur < 0) return;
    g_tasks[g_cur].want_group_exit = v ? 1u : 0u;
}
int task64_current_want_group_exit64() {
    if (g_cur < 0) return 0;
    return (int)g_tasks[g_cur].want_group_exit;
}
void task64_clear_mt64(uint32_t id) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return;
    g_tasks[slot].mt = nullptr;                    // **只摘指针**：kfree 由调用方做（见 task64.h）
}
int task64_bind_mt64(uint32_t id, void* mt) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return -1;
    g_tasks[slot].mt = mt;
    return 0;
}

// ==================== ★ 本批：协作式 kill（统一起点）====================
// 公共扫描骨架：护栏与 task_kill64 同源（idle / 当前任务 / critical / FREE / DEAD / except_tid）。
// 返回 1 = 这个槽可以动；0 = 跳过（critical 已在此打点）。
static int task64_kill_candidate64(int i, void* proc, uint32_t except_tid) {
    Task64* t = &g_tasks[i];
    if (t->state == TASK64_FREE || t->state == TASK64_DEAD) return 0;
    if (t->proc != proc) return 0;
    if (t->id == 0) return 0;                  // idle 不可杀（同 task_kill64 的护栏）
    if (except_tid && t->id == except_tid) return 0;
    if (i == g_cur) return 0;                  // 自己：交给调用方的 task_exit64
    if (t->critical) {                         // 关键任务：拒绝并留痕（照 task_kill64 的口径）
        dbg64_line_begin64();
        dbg64_str("[TASK64] kill denied reason=critical id=");
        dbg64_dec(t->id);
        dbg64_str(" name=");
        dbg64_str(t->name);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    return 1;
}

// 杀同一个进程的全部任务（exit_group / 回收门控）—— **协作式**。
//   * 按 **proc 指针**筛（线程解耦后一个进程有多条任务，pid/tgid 不再一一对应）；
//   * 只置 kill_req + deadline 并唤醒，**不**改 state / **不**清帧 / **不** kfree 任何东西；
//   * 真正的退栈由被杀任务自己走到 task64_kill_safepoint64 完成（栈的 kfree 只在
//     task_drain_reap 里、且只在它 state == DEAD 之后 —— 这就把"杀兄弟之后立刻自由栈"的
//     use-after-free 从根上删掉了）。
int task64_kill_proc64(void* proc, uint32_t except_tid) {
    if (!proc) return 0;
    int killed = 0;
    // 兜底截止：2 秒（250Hz -> 500 tick）。过了这个点还不自杀的，由 task64_maintenance64
    // 强制置 DEAD（并**泄漏**它的内核栈，见 task64_force_dead64 的代价说明）。
    const uint64_t deadline = g_ticks64 + (uint64_t)PIT_HZ_64 * 2ULL;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (!task64_kill_candidate64(i, proc, except_tid)) continue;
        Task64* t = &g_tasks[i];
        if (t->kill_req) continue;             // 已经请求过：不重复打点、不刷新截止时间
        const uint32_t tid = t->id;
        // 置请求 + 唤醒必须一步完成（PIT 若落在中间，SLEEP 的那条会错过这次唤醒）。
        const uint64_t if_save = dbg64_irq_save64();
        t->kill_req           = 1;
        t->kill_deadline_tick = deadline;
        (void)task64_wake_in64(g_tasks, TASK64_MAX, tid);   // 只改 state/wake_tick，不分配/不打点
        dbg64_irq_restore64(if_save);
        task64_kill_log64(t, "proc-exit");
        killed++;
    }
    return killed;
}

// **强杀**变体（只有 proc64 的两条"立刻拆地址空间"路径用，理由见 task64.h）。
// 与协作式的唯一差别：立刻置 DEAD + 挂回收队列，并打上 kill_forced —— 回收路径**不 kfree 内核栈**。
int task64_kill_proc_force64(void* proc, uint32_t except_tid) {
    if (!proc) return 0;
    int killed = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (!task64_kill_candidate64(i, proc, except_tid)) continue;
        Task64* t = &g_tasks[i];
        task64_kill_log64(t, "proc-exit");     // 先打"请求已发出"（判据要它）
        task64_force_dead64(i, "proc-teardown");
        killed++;
    }
    return killed;
}

// ==================== 批次 A 后半：任务统计 / 关键任务 / 强制移除 / 诊断 ====================
// CPU 千分比的采样状态（口径见 task64.h 的说明）：
//   窗口 = PIT_HZ_64 个系统 tick；g_cpu_snap 记录每个槽上一次采样时的 ticks。
static uint32_t g_cpu_permille[TASK64_MAX];
static uint64_t g_cpu_snap   [TASK64_MAX];
static uint64_t g_cpu_last_tick = 0;

// 懒采样：窗口到了才重算（调用点在任意上下文；只读写本文件的静态数组，无分配/无日志）
static void task64_cpu_sample64() {
    const uint64_t now = g_ticks64;
    const uint64_t dt  = now - g_cpu_last_tick;
    if (dt == 0) return;
    for (int i = 0; i < TASK64_MAX; i++) {
        const uint64_t cur = g_tasks[i].ticks;
        // 槽被回收/复用会清零 ticks：回绕时按 0 处理，绝不产生天文数字
        const uint64_t d = (cur >= g_cpu_snap[i]) ? (cur - g_cpu_snap[i]) : 0;
        g_cpu_snap[i] = cur;
        // 分子 /2：调度器每 tick 给当前任务记 2（既有记账，见 schedule64 的两次 c->ticks++）
        uint64_t pm = (d / 2ULL) * 1000ULL / dt;
        if (pm > 1000ULL) pm = 1000ULL;
        g_cpu_permille[i] = (uint32_t)pm;
    }
    g_cpu_last_tick = now;
}

uint32_t task64_cpu_permille64(uint32_t id) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return 0;
    if ((uint64_t)(g_ticks64 - g_cpu_last_tick) >= (uint64_t)PIT_HZ_64) task64_cpu_sample64();
    return g_cpu_permille[slot];
}

// 名字比较（与 task_find_by_name 同口径：完整相等）
static bool task64_name_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

int task64_find_by_name64(const char* name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (g_tasks[i].state == TASK64_FREE) continue;
        if (task64_name_eq(g_tasks[i].name, name)) return (int)g_tasks[i].id;
    }
    return -1;
}

int task64_mark_critical64(uint32_t id, int critical) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return -1;
    g_tasks[slot].critical = critical ? 1u : 0u;
    dbg64_line_begin64();
    dbg64_str("[TASK64] critical id=");
    dbg64_dec(g_tasks[slot].id);
    dbg64_str(" name=");
    dbg64_str(g_tasks[slot].name);
    dbg64_str(" on=");
    dbg64_dec((uint64_t)g_tasks[slot].critical);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// 批次 B：安静开关（只改字段，不打点 —— 打点就会把 reap/create 日志带回来，见 task64.h 的说明）。
int task64_set_quiet64(uint32_t id, int quiet) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return -1;
    g_tasks[slot].quiet = quiet ? 1u : 0u;
    return 0;
}
int task64_set_slice64(uint32_t id, uint32_t ticks) {
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return -1;
    if (ticks < 1u) ticks = 1u;
    if (ticks > 100u) ticks = 100u;              // 与 32 位 task_set_slice 同上限
    g_tasks[slot].slice_ticks = ticks;
    g_tasks[slot].slice_left  = ticks;           // 立刻生效（32 位也重置 ticks_left）
    dbg64_line_begin64();
    dbg64_str("[TASK64] slice id=");
    dbg64_dec(g_tasks[slot].id);
    dbg64_str(" name=");
    dbg64_str(g_tasks[slot].name);
    dbg64_str(" ticks=");
    dbg64_dec((uint64_t)ticks);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

int task64_proc_threads64(uint32_t main_task_id) {
    const int slot = task_slot_of_id64(main_task_id);
    if (slot < 0) return 0;
    void* pr = g_tasks[slot].proc;
    if (!pr) return 0;
    int n = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        // 只统计**活着**的同进程任务：FREE 是空槽；DEAD 是已退出、只是还没被回收的槽
        //   （它的 proc 指针可能指向已被复用的 Proc64 结构 —— 计进去会把线程数/CPU‰ 算大）。
        if (g_tasks[i].state == TASK64_FREE || g_tasks[i].state == TASK64_DEAD) continue;
        if (g_tasks[i].proc == pr) n++;
    }
    return n;
}

// ★ 本批：按 **proc 指针**数"还活着"的任务（FREE/DEAD 不算；与上面同一口径）。
//   为什么需要（真缺陷）：线程组的组长通常最先退出、先被 task_drain_reap 回收 —— 槽位一变 FREE，
//   task64_proc_threads64(p->task_id) 就因 task_slot_of_id64 返回 -1 而**直接返回 0**，而兄弟
//   线程还活着。proc64 的兜底收尾（proc64_finish_pending_exits64）若据此判"没人了"，就会把兄弟
//   正在用的地址空间/fd 表拆掉 —— 它们下一次访存立刻 #PF。proc 指针在 TCB 释放前是稳定的键。
//   与 task64_proc_threads64 的唯一差别：**筛选用指针，不经过 task_id -> 槽位**。
int task64_proc_live64(void* proc) {
    if (!proc) return 0;
    int n = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        if (g_tasks[i].state == TASK64_FREE || g_tasks[i].state == TASK64_DEAD) continue;
        if (g_tasks[i].proc == proc) n++;
    }
    return n;
}

// 强制摘除 + 立即回收（只在任务上下文调用；32 位 task_force_remove 的 64 位版）。
// 护栏（比 32 位更严，原因见文件头的回收竞态说明）：
//   id == 0（idle / 桌面线程）        -> -1
//   找不到槽位                        -> -1
//   目标是当前任务                    -> -2（杀掉正在跑的自己没有意义，还会破坏调度器状态）
//   目标已 DEAD                       -> -3（回收路径会处理它，不能再动）
// 实现：整个"判状态 -> kfree -> 清零 -> 计数"在关中断里一步完成（与 task_drain_reap 同源的
//   竞态修复口径）；g_reap_slot 里可能残留的同一槽会在回收时看到 state=FREE 而跳过。
int task64_force_remove64(uint32_t id) {
    if (id == 0) return -1;
    const int slot = task_slot_of_id64(id);
    if (slot < 0) return -1;

    const uint64_t if_save = dbg64_irq_save64();
    Task64* t = &g_tasks[slot];
    if (slot == g_cur) { dbg64_irq_restore64(if_save); return -2; }
    if (t->state == TASK64_DEAD) { dbg64_irq_restore64(if_save); return -3; }

    const uint32_t tid = t->id;
    char nm[TASK64_NAME_MAX];
    tz_strcpy_n(nm, t->name, TASK64_NAME_MAX);
    task64_release_ring3_slot64(slot);            // ★ 批次 B：强制移除也清 ring3 槽位状态
    if (t->stack_base) kfree_64((void*)(uintptr_t)t->stack_base);
    tz_memset(t, 0, sizeof(Task64));
    t->state = TASK64_FREE;
    if (g_task_count > 0) g_task_count--;
    dbg64_irq_restore64(if_save);

    dbg64_line_begin64();
    dbg64_str("[TASK64] force-remove id=");
    dbg64_dec((uint64_t)tid);
    dbg64_str(" name=");
    dbg64_str(nm);
    dbg64_str(" slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" state=FREE\n");
    dbg64_line_end64();
    return 0;
}

void task64_diag64() {
    uint64_t live = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        Task64* t = &g_tasks[i];
        if (t->state == TASK64_FREE) continue;
        live++;
        dbg64_line_begin64();
        dbg64_str("[TASK64] diag slot=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" id=");
        dbg64_dec(t->id);
        dbg64_str(" name=");
        dbg64_str(t->name);
        dbg64_str(" state=");
        dbg64_dec((uint64_t)t->state);
        dbg64_str(" ticks=");
        dbg64_dec(t->ticks);
        dbg64_str(" switches=");
        dbg64_dec(t->switches);
        dbg64_str(" proc=0x");
        dbg64_hex64((uint64_t)(uintptr_t)t->proc);
        dbg64_str(" critical=");
        dbg64_dec((uint64_t)t->critical);
        dbg64_str(" slice=");
        dbg64_dec((uint64_t)t->slice_ticks);
        // ★ 本批（②）：强杀后的有界延迟回收状态（0/0 = 从没被强杀过）。
        //   判据：kill_forced=1 且 state=DEAD 且 reclaim_tick 已过 -> 下一拍就该看到 stack reclaim。
        dbg64_str(" kill_forced=");
        dbg64_dec((uint64_t)t->kill_forced);
        dbg64_str(" reclaim_tick=");
        dbg64_dec((uint64_t)t->stack_reclaim_tick);
        dbg64_str(" cpu_permille=");
        dbg64_dec((uint64_t)g_cpu_permille[i]);
        dbg64_nl();
        dbg64_line_end64();
    }
    dbg64_line_begin64();
    dbg64_str("[TASK64] diag tasks=");
    dbg64_dec(live);
    dbg64_str(" cur=");
    dbg64_dec((uint64_t)(g_cur < 0 ? 0 : g_cur));
    dbg64_str(" switches_total=");
    dbg64_dec(g_switch_total);
    dbg64_str(" kernel_cr3=0x");
    dbg64_hex64(g_task64_kernel_cr364);
    dbg64_nl();
    dbg64_line_end64();
}

uint32_t task64_proc_cpu_permille64(uint32_t main_task_id) {
    const int slot = task_slot_of_id64(main_task_id);
    if (slot < 0) return 0;
    void* pr = g_tasks[slot].proc;
    if (!pr) return 0;
    // 先按窗口采样一次（懒采样只在需要时重算），再直接读结果，保证同一快照口径
    if ((uint64_t)(g_ticks64 - g_cpu_last_tick) >= (uint64_t)PIT_HZ_64) task64_cpu_sample64();
    uint32_t sum = 0;
    for (int i = 0; i < TASK64_MAX; i++) {
        // 与 task64_proc_threads64 同一口径：DEAD（已退出未回收）不算，避免把已复用的
        //   Proc64 结构地址上的旧任务算进本进程。
        if (g_tasks[i].state == TASK64_FREE || g_tasks[i].state == TASK64_DEAD) continue;
        if (g_tasks[i].proc != pr) continue;
        sum += g_cpu_permille[i];
    }
    if (sum > 1000u) sum = 1000u;
    return sum;
}
