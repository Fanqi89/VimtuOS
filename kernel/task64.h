// task64.h - VimtuOS 64 位内核任务与调度器（多任务）
//
// 设计要点（为什么这么做）：
//   * 任务上下文**复用中断帧**（pt_regs64，0xD0 字节），不另立一套寄存器保存格式 ——
//     唯一权威定义在 kernel/isr_stubs64.asm 顶部，改帧布局必须同步三处。
//   * 抢占发生在 IRQ0（PIT 250Hz）里：isr_handler64 先 pic_eoi(0) 再调 schedule64(r)，
//     调度器把当前任务的中断帧指针存进 TCB，然后 task_switch_iret64(next->frame) 抬栈 iretq。
//     因此"切换"不需要任何额外汇编，switch64.asm 的 yield 版也不参与（保留备用）。
//   * 每个任务有独立内核栈（内核堆分配，连续内存），初始帧手工构造，rip 指向统一
//     蹦床 task_trampoline64：蹦床读 g_cur 取 TCB 里的 entry/arg 再调用。
//   * 时间片 = TASK64_SLICE_TICKS 个 tick（4ms/tick）。内核线程要"礼貌"：
//     长循环里主动 task_yield64()，否则桌面外壳（任务 0）会被饿着。
//
// 自动验收断言（串口，tests/sched64_test.py 读日志判定）：
//   [TASK64] scheduler up tasks=N    调度器接管
//   [TASK64] kheart beat=N           内核线程被真实调度（N 会持续增长）
//   [TASK64] ksum done sum=0x...     任务跑完并自杀
//   [TASK64] reap name=ksum          退出回收路径生效
//   [TASK64] selftest PASS           帧布局 / 轮转 / 槽位自检
#pragma once
#include <stdint.h>
#include "x86_64.h"     // pt_regs64 / PR64_SIZE / task_switch_iret64

// ---- 任务状态 ----
enum Task64State : uint32_t {
    TASK64_FREE    = 0,
    TASK64_READY   = 1,
    TASK64_RUNNING = 2,
    TASK64_SLEEP   = 3,
    TASK64_DEAD    = 4
};

// 为什么是 128 且必须与 PROC64_MAX **相等**（数值不动，语义已随线程解耦）：
//   v0.12.21 起 Task64 = **线程**（TID），Proc64 = **进程**（TGID），一个进程可以有多个任务
//   （clone(CLONE_THREAD) 建出来的兄弟线程），但任务槽与进程槽仍共用同一个容量上限 ——
//   `proc64_selftest64` 的 bit3（PROC64_MAX == TASK64_MAX）与 task64 的槽位扫描两处自检钉住它。
//   ★ 这个等式**不再**意味着"1 进程 1 任务"：它只表示两侧的槽位规模一致（进程数上限 = 任务数上限，
//     线程也占任务槽 —— 所以一个进程的线程越多，能同时存在的进程就越少）。
static const int      TASK64_MAX         = 128;   // 任务（线程）槽（必须 == PROC64_MAX：两侧容量上限共用）
static const int      TASK64_NAME_MAX    = 16;
// ★ v0.7.6：16KB -> 32KB。真缺陷实测：16KB 栈里 SYSCALL 处理器只有
//   0x2000-0x1000-0xD0 = 0xF30（≈3.9KB）可用，而 execve -> VFS -> 磁盘读链路实测要
//   ≈4.5KB，直接把"从 ring3 回来"的返回地址压成 0x40 -> exit 时跳飞
//   （[PANIC] cpu exception 6 rip=0x47）。翻倍后处理器有 12080B、入口侧 C 栈 16KB。
static const uint32_t TASK64_STACK_BYTES = 32 * 1024;   // 每任务 32KB 内核栈（内核堆分配）
static const uint32_t TASK64_SLICE_TICKS = 2;           // 时间片 = 2 tick = 8ms

// 任务信息快照（任务管理器 / terminal ps 用；纯值拷贝，不暴露内部指针）
struct Task64Info {
    uint32_t id;
    uint32_t state;                    // Task64State
    char     name[TASK64_NAME_MAX];    // ASCII
    uint64_t ticks;                    // 累计运行 tick
    uint64_t switches;                 // 被切入次数
    uint64_t stack_bytes;
    uint32_t is_current;
};

// ---- 调度钩子（强符号，覆盖 kernel/x86_64.cpp 里的 weak 空实现）----
extern "C" void schedule64(pt_regs64* r);

// ---- 生命周期 ----
void task_init64();                                       // 把当前执行流登记为任务 0（idle/桌面）
int  task_create64(const char* name, void (*entry)(void*), void* arg);  // 返回任务 id 或 -1
void task_start64();                                      // 建内置内核线程 + 打开抢占（幂等）

// ---- 任务侧接口（只能从任务上下文调用）----
void task_yield64();                                      // 让出到下一个 tick（sti; hlt）
void task_sleep64(uint32_t ms);
[[noreturn]] void task_exit64();                          // 任务自杀（不返回）

// ---- 查询（任意上下文可调用）----
uint32_t    task_current_id64();
const char* task_current_name64();
int         task_count64();                               // 已占用槽位数（含 idle）
int         task_info64(int idx, Task64Info* out);        // 按槽位下标取快照（0 = 该槽空）
uint64_t    task_switch_total64();                        // 累计上下文切换次数
// ★ 给 usermode64 用：当前任务的内核栈顶（= 应该写进 TSS.rsp0 的值；任务 0 返回
//   引导期安全栈顶 0x80000）。ring3 -> ring0 的中断/系统调用靠 TSS.rsp0 切栈。
//   声明成 extern "C"：安装程序内核不链 task64.cpp，usermode64.cpp 用 weak 引用它。
extern "C" uint64_t task_kstack_top_current64();
// ★ 给 syscall64 用的 C 链接薄封装（sleep_ms / getpid）。syscall64.cpp 用 weak 引用它们：
//   安装程序内核不链接 task64.cpp，这两个调用点要能退化成"没有调度器"的行为。
extern "C" void     task_sleep_ms64(uint32_t ms);
extern "C" uint32_t task_current_id_64();
uint64_t    task_heartbeats64();                          // kheart 心跳计数（调度器活着的最强证据）
uint64_t    task_work_iters64();                          // kwork 迭代次数
int         task_selftest64();                            // 位掩码自检，0 = 全过

// 终止其它任务（任务管理器"结束任务" / 终端 kill 用）。
// 返回 0 = **终止请求已发出**；-1 = 不允许或找不到；-2 = 关键任务被拒绝（打 `kill denied reason=critical`）。
//   规则：idle（任务 0）、**当前任务**、已 DEAD/FREE、critical 一律拒绝（critical 的那条打点
//   `[TASK64] kill denied reason=critical id=<n> name=<s>` 是 boot 自检与 mt64_test 的判据，勿改）。
//   ★ 本批（③）：实现改成与 task64_kill_proc64 **同一纪律** —— 只置 kill_req + 截止 tick
//   （2 秒兜底）并 task64_wake64 唤醒，**不**碰 state / 帧 / 栈；目标自己在安全点
//   （syscall 出口 / task_sleep64 / task64_block64 / task_yield64）上走
//   task64_kill_safepoint64 -> proc64_thread_exit64 -> task_exit64 退栈，DEAD 之后才由
//   task_drain_reap 回收栈（不能在中断里动内核堆，见文件头约束 3）。
//   旧写法是"置 DEAD + 挂回收队列 + kfree 栈"，目标若阻塞在内核里就是同一类 use-after-free。
//   打点 `[TASK64] kill id=<n> name=<s> reason=kill64`（`[TASK64] kill id=` 与 `name=` 两个
//   子串是判据依赖）。2 秒内没到安全点 -> 维护节拍里的强杀兜底接手。
//   内核线程没有 proc：到安全点后走 proc64_thread_exit64 的 p==NULL 分支 -> task_exit64。
int task_kill64(uint32_t id);
// ==================== ★ 本批：线程/futex 用的任务侧原语 ====================
// 为什么需要这一组（Task64 = 线程之后才有的语义，别在别处重复实现）：
//   * futex 的等待者必须"真睡着、可被精确唤醒"，所以有了 block/wake 这一对；
//   * clear_child_tid 是 clone() 的 ctid 参数与 set_tid_address(218) 的落点 —— 线程退出时
//     内核把它清零并 FUTEX_WAKE 1（这是 pthread_join 醒来的**唯一**机制）；
//   * is_thread / want_group_exit 是 exit(60) 与 exit_group(231) 的分野（见 proc64_thread_exit64）；
//   * mt 是 mt64 的帧块指针（MtFrame64*，内核堆分配；任务回收时由回收路径 kfree）。
//     ★ 为什么不能用静态帧数组：proc64 的 s_frames/s_cframes 按**进程槽位**索引，
//       同一进程的第二个线程会覆盖第一个的帧 —— 线程的帧必须每任务一份动态分配。
// 语义约定（调用方必须知道）：
//   * task64_block64(idle 上下文之外) 只从**任务上下文**调用；它返回时本任务一定又在上跑。
//   * deadline_tick 是**上限**（~0ULL = 不限，但仍受调用方给的兜底上限约束）。
// 打点：本组原语**不**打点（futex/mt64 负责打点），只在拒绝时由调用方打。
int      task64_block64(uint64_t deadline_tick);            // 0 = 被唤醒；1 = 超时/没有调度器
int      task64_wake64(uint32_t id);                        // 1 = 真唤醒了一个 SLEEP 任务；0 = 没这条任务/不在睡
void     task64_sleep_arm64(uint64_t deadline_tick);        // 只置 SLEEP + wake_tick，不 yield（丢失唤醒窗口用）
uint32_t task64_current_tid64();                            // = task_current_id64() 的薄封装
void     task64_set_clear_child_tid64(uint64_t va);         // 写当前任务的 clear_child_tid（0 = 没有）
uint64_t task64_current_clear_child_tid64();                // 读当前任务的 clear_child_tid
int      task64_current_is_thread64();                      // 1 = 当前任务是 clone 出来的线程
void     task64_set_thread_flags64(uint32_t is_thread, uint32_t want_group_exit);   // 写当前任务的两个标志
void     task64_set_want_group_exit64(uint32_t v);          // 只写 want_group_exit（exit/exit_group 用）
int      task64_current_want_group_exit64();                // 读 want_group_exit（退出门控用）
// ==================== ★ 本批：协作式终止（kill_req + 安全点自杀）====================
// 为什么要有这一组（真缺陷）：task64_kill_proc64 原来把同 proc 的任务**当场**置 DEAD 并挂回收队列，
//   而那条任务可能正阻塞在内核里（futex 等待 / sleep / poll / socket），它仍然站在自己的 32 KiB 内核栈上 ——
//   栈被 task_drain_reap 的 kfree 掉之后再被"恢复"就是 use-after-free。
//   新的契约：kill_proc 只置 kill_req + 唤醒；被杀的任务**在自己的上下文里**从内核等待返回、
//   走到安全点（task64_kill_safepoint64）才知道自己该死，然后走正常的 task_exit64 退栈；
//   只有它真的死了（state == TASK64_DEAD）回收路径才会碰它的栈。
//   * task64_current_kill_req64：当前任务是否被请求终止（0 = 没有 / 没有调度器）；
//   * task64_kill_safepoint64：**安全点入口**（extern "C"：syscall64.cpp 不 include 本头文件，
//     它用弱引用取这个名字；安装介质内核不链 task64.cpp -> 弱引用为 0 -> 什么都不做）。
//     当前任务没有 kill_req 时立即返回；有则走 proc64_thread_exit64(0,0) / task_exit64()，**不返回**。
uint32_t task64_current_kill_req64(void);
extern "C" void task64_kill_safepoint64(void);
void     task64_clear_mt64(uint32_t id);                    // 把 mt 摘走（**不** kfree：调用方做）
int      task64_bind_mt64(uint32_t id, void* mt);           // 把 mt64 的帧块挂到任务上（建线程时调）
// 请求终止**同一个进程的全部任务**（exit_group / 回收门控用）—— **协作式**：
//   只置 kill_req + kill_deadline_tick（g_ticks64 + 2s）并 task64_wake64 唤醒（可能 SLEEP 的它），
//   **不**改 state、**不**清帧、**不** kfree 任何东西。被杀的任务从内核等待里返回后由
//   task64_kill_safepoint64 在自己的上下文里退栈（见上面那一段的完整说明）。
//   护栏与 task_kill64 同源：idle(任务 0)、当前任务、critical、已 DEAD/FREE 一律跳过
//   （critical 照旧打 `[TASK64] kill denied reason=critical`）；except_tid 非 0 时跳过这条任务。
//   打点 `[TASK64] kill id=<n> name=<thr> reason=proc-exit`（测试脚本按 `[TASK64] kill id=`
//   + `name=thr` 两个子串判"请求已发出"，格式勿改）。返回真的发出请求的条数。
//   为什么不做成循环调 task_kill64：那需要先枚举"同 proc 的 tid"，而任务表只有本文件认识。
int      task64_kill_proc64(void* proc, uint32_t except_tid);
// **强杀**变体：只给"调用方马上就要拆掉整个地址空间"的两条路径用（proc64_destroy64 的非 EXITED 分支、
//   proc64_sig_die_other64）。语义 = kill_req 的那一套**加**立刻置 DEAD + 挂回收队列，kill_forced=1。
//   为什么这两条路径不能协作式：它们紧接着就 free 掉 PML4/PDPT/用户页 —— 被杀的任务若还能被调度，
//   切进去就会装载一块已释放的 CR3（立刻 #PF/三重故障），比栈的处理复杂得多。
//   ★ 本批（②）：栈不再永久泄漏，改成**有界延迟回收** —— 置 DEAD 时排一个 2 秒后的回收期
//   （Task64.stack_reclaim_tick），到期后由 task_drain_reap 走**与普通回收同一段** kfree 把
//   32 KiB 内核栈与 mt 帧块还回去，并打 `[TASK64] stack reclaim id=<n> name=<s> after_ms=<n>`。
//   安全依据（DEAD 永不被 pick_next_in 选中 / 不可能是 g_cur / 2 秒宽限期覆盖"已发生未完成"
//   的切换）写在 kernel/task64.cpp 的 task64_force_dead64 上面，改宽限期前必须先读那三条。
//   ★ 本批（①）：强杀**也必须记账** —— 若该任务有 proc 指针，同一拍在进程上置 exit_pending
//   （退出码 137 / 死因 SIGKILL，group_exit 时不覆盖发起者的值），否则
//   proc64_finish_pending_exits64 永远不进，进程停在非 EXITED、wait4 一直等、槽泄漏。
//   打点 `[TASK64] kill id=<n> name=<thr> reason=proc-exit` +
//   `[TASK64] kill force id=<n> name=<thr> stack_reclaim_in_ms=2000 proc_noted=<0|1> why=<…>`
//   （不再打 stack_leaked=1：栈不再是泄漏，是延迟回收）。
int      task64_kill_proc_force64(void* proc, uint32_t except_tid);

// ==================== 任务统计 / 关键任务（批次 A 后半：从 32 位 task.cpp 搬语义）====================
// 与 32 位 kernel/task.cpp 的对应关系：
//   task64_cpu_permille64      <- task_sample_cpu + task_cpu_pct（口径见 task64.cpp 的注释）
//   task64_find_by_name64      <- task_find_by_name（64 位返回**任务 id**，不是槽位下标：
//                                 64 位的 id 才是对外句柄 —— task_kill64/task_info64 都吃 id）
//   task64_mark_critical64     <- task_mark_critical（关键任务在 task_kill64 里被拒绝并打点）
//   task64_set_slice64         <- task_set_slice（每任务时间片；默认值仍是 TASK64_SLICE_TICKS）
//   task64_force_remove64      <- task_force_remove（硬清理；护栏更严：idle/当前/已 DEAD 一律拒绝）
//   task64_diag64              <- 32 位 task_diag_log 的逐槽版本（一行一个槽，供终端/测试读）
//
// CPU 千分比口径（★ 与 32 位的差别必须说明）：
//   采样窗口 = 1 秒（PIT_HZ_64 个 tick），懒采样（第一次查询时若窗口已过就重算）。
//   分子 = 该任务 ticks 增量 / 2 —— 调度器**每个 tick 给当前任务记 2**（既有记账，
//         见 schedule64 的 c->ticks++ 两次），所以除以 2 才是"真实 tick 数"；
//   分母 = 系统 tick 增量（g_ticks64，250Hz）。
//   满载单任务读到 1000‰（单核）；所有任务之和可以超过 1000‰（含内核线程），不做归一化。
uint32_t task64_cpu_permille64(uint32_t id);            // 千分比（0..1000）；无此 id 返回 0
int  task64_set_slice64(uint32_t id, uint32_t ticks);   // 每任务时间片（1..100 tick）；0 / -1
int  task64_find_by_name64(const char* name);           // 返回任务 id（只扫非 FREE 槽）；-1 = 找不到
int  task64_force_remove64(uint32_t id);                // 强制摘除+回收；见实现里的返回码注释
int  task64_mark_critical64(uint32_t id, int critical); // 0 = 已设置；-1 = 无此 id
// 批次 B：把某任务标成"安静"（create/exit/reap 都不打日志），语义 = task_create64 内部 quiet 参数。
// 唯一用途 = "ring3 槽位复用"回归自检（kernel64.cpp）：它要连续 4 轮建/杀 ring3 进程，若照常打
//   [TASK64] reap 行，会打破 sched_stress_test 的既有断言"[TASK64] reap 行 <= 4"（那条断言在核验
//   压力路径的安静性，不该被回归自检影响）。返回 0 = 已设置；-1 = 无此 id。
int  task64_set_quiet64(uint32_t id, int quiet);
void task64_diag64();                                   // 打印任务表诊断（一行一个槽 + 汇总）
// 进程（proc64）视角的两个只读统计：以"该进程主任务绑定的 proc 指针"为键。
//   用途 = 任务管理器进程页的线程数 / CPU‰；没有 proc 的内核线程返回 0。
int      task64_proc_threads64(uint32_t main_task_id);        // 任务表里绑定到同一进程的任务数
uint32_t task64_proc_cpu_permille64(uint32_t main_task_id);   // 这些任务的 CPU‰ 之和（截断 1000）
// ★ 本批：按 **proc 指针**数"还活着"的任务（FREE/DEAD 不算；与 task64_proc_threads64 同一口径）。
//   为什么不能只用上面那个（真缺陷）：线程组里**组长**通常最先退出、先被回收 —— 一旦它的槽位变
//   FREE，task64_proc_threads64(p->task_id) 会因"找不到槽位"直接返回 0，而兄弟线程还活着。
//   proc64 的兜底收尾（proc64_finish_pending_exits64）若据此判"没人了"，就会拆掉兄弟正在用的
//   地址空间（立刻 #PF）。proc 指针是稳定的键（槽释放前 TCB 里的那个值）。
//   返回 = 绑定到该 proc 且 state != FREE/DEAD 的任务数；proc == nullptr 返回 0。
int      task64_proc_live64(void* proc);
// ==================== 每进程地址空间（批次 C：进程级 CR3 / FS 基址）====================
// 为什么在这里、为什么只有这几个函数（最小改动的理由）：
//   任务的"上下文"除了中断帧之外还多了两样**全局**的东西要在切换时装载：
//     * CR3（页表根）：每进程私有用户窗口的入口；
//     * IA32_FS_BASE(0xC0000100)：glibc 的 arch_prctl(ARCH_SET_FS) 写的就是这个 MSR，
//       它是**全局**的 —— 进程切换时必须保存/恢复，否则进程间互相泄漏 TLS。
//   调度器不需要知道 Proc64 的内部布局：proc64.cpp 在建进程时用 task_bind_proc64()
//   把"切到这个任务前要装载的三个数值"交给任务表：
//     cr3（0 = 用内核地址空间）、fs_base、syscall 专用栈顶（= 每任务内核栈顶下方 4KB，
//     见 kernel/syscall_entry64.asm：SYSCALL 不换栈，入口靠它切栈）。
//   装载点与 TSS.rsp0 完全同一处（task_apply_ctx64）：schedule64 / task_exit64 / task_start64。
int  task_bind_proc64(uint32_t task_id, void* proc, uint64_t cr3, uint64_t fs_base);
void task_update_mm64(uint32_t task_id, uint64_t cr3, uint64_t fs_base);
void task_update_gs64(uint32_t task_id, uint64_t gs_base);     // ★ v0.9.45（W2）TEB 基址
void* task_proc_of_current64();
// ★ 必须是 extern "C"：usermode64.cpp 用**弱引用**取它（安装介质内核不链 task64.cpp），
//   弱符号按 C 名解析；若这里用 C++ 名字（_Z20task_slot_current64v），弱引用就永远解析不到、
//   静默变成 0 —— 症状是"所有任务都被当成槽位 0"，多进程下 in_ring3 位图张冠李戴。
extern "C" int task_slot_current64();             // 当前任务槽位；-1 = 没有调度器/未登记
int  task_slot_of_id64(uint32_t id);              // 任务 id -> 槽位；-1 = 找不到
// 当前任务的 syscall 入口专用栈顶（没有调度器时 = 静态专用栈，见 syscall64.cpp）
extern "C" uint64_t task_syscall_stack_top64();
// 两个装载原语：与调度器共用同一份"值相同就跳过"的缓存，避免出现两套缓存各自漂移
void     task64_load_cr364(uint64_t cr3);
void     task64_load_fs_base64(uint64_t v);
void     task64_load_gs_base64(uint64_t v);                    // ★ v0.9.45（W2）IA32_GS_BASE
uint64_t task64_kernel_cr364();                   // 内核地址空间（task_init64 时读到的 CR3）
// ---- 任务退出压力路径（kstress，只进系统内核；安装介质内核没有这些符号）----
// 系统内核启动时自动跑一小轮（反复创建/退出短命任务，压"创建→退出→回收"这条路），
// 串口打点见 kernel/task64.cpp 的 kstress 段（子任务整体安静，只在最后打一行）：
//   [TASK64] stress spawn=<n> done=<n> reap=<n> live=<n> count=<n> fail=<mask> PASS|FAIL
//   fail bit4 = 任务表占用槽位数与 g_task_count 不一致（回收路径被抢占过就会不一致）。
// 临时把**当前任务**的地址空间换成 cr3（cr3 = 0 表示恢复"内核地址空间"）。
// 为什么需要：proc64 装载/释放进程映像时要求"这段时间里 CR3 一直是该进程的"，但任务
// 可能被 PIT 抢占（任务 0 的 mm_cr3 本来是 0 = 内核地址空间，一被抢占再切回来就变回内核
// CR3 了 —— 症状是"映像被装进了共享窗口，进程自己的地址空间是空的"）。改 TCB 里的值
// 之后，调度器每次切回本任务都会把它恢复成 cr3，装载因此对抢占是安全的。
// ★ 调用方负责在结束后再调一次 task_set_current_mm64(0, 0) 恢复内核地址空间。
void task_set_current_mm64(uint64_t cr3, uint64_t fs_base);
// 自检脚本：tests/sched_stress_test.py。这里只提供"改轮数"（0 = 不改）；不跑。
#ifndef VIMTU_INSTALLER_MEDIA
void task_stress_set_rounds64(uint32_t n);
#endif
