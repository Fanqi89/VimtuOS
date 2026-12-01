// mt64.h - ★ 本批：任务/进程解耦的**线程**侧（clone(CLONE_THREAD) + 线程退出 + exit_group）
//
// ============================ 一页纸 ============================
// 建模（与 Linux 完全同构，只是名字换了）：
//   Proc64 = 进程（TGID，地址空间 + fd 表 + 信号状态 + 凭证）
//   Task64 = 线程（TID，内核栈 + 中断帧 + 调度状态）
//   → 一个进程可以有多个任务（兄弟线程），它们的 Task64.proc 指向同一个 Proc64。
//   在这之前是"1 进程 1 任务"（proc64.h 第 1 条的旧说法），所以本批的核心是：
//   **线程只建任务，绝不建进程**。
//
// 为什么 clone 不能走 proc64_create64（这是最容易写错的一步）：
//   proc64_create64 会建一整套新东西 —— 新 PML4/PDPT（新地址空间）、新 fd 表、新 pid、
//   新信号状态。而 CLONE_THREAD 的语义恰好相反：**共享**地址空间、fd 表、pid（tgid）、
//   信号处理。所以线程路径只做三件事：
//     1) 从内核堆分配一份 MtFrame64（子线程的用户帧 + 记账），
//     2) task_create64("thr", mt64_thread_entry64, frame) 建**任务**，
//     3) task_bind_proc64(tid, p, p->cr3, fs) 把任务绑到**父进程**的地址空间上。
//
// ★ 帧块为什么必须动态分配（本项目踩过的原型坑）：
//   proc64.cpp 的用户帧是静态数组 s_frames[PROC64_MAX] / s_cframes[PROC64_MAX]，按**进程槽位**
//   索引。同一进程的第二个线程若也用它，会**覆盖第一个线程的帧** —— 两个线程回到 ring3 时
//   弹的是同一份 rip/rsp（症状：两个线程各跑各的，但其中一个一恢复就跳回另一个的现场）。
//   所以线程帧一律 kmalloc_64 一份，指针挂在 Task64.mt 上，任务回收时由 task64.cpp 的
//   回收路径 kfree（绝不在线程自己的栈上/静态区里）。
//
// 打点（格式冻结，验收脚本按这个 grep）：
//   [MT] clone tid=<child> proc=<pid> threads=<n> stack=0x.. ctid=0x..
//   [MT] clone deny why=limit|flags|stack
//   [MT] clone deny why=limit tid=<n> proc=<pid> threads=<n>
//   [MT] thread exit tid=<n> proc=<pid> others=<n>          （由 proc64_thread_exit64 打）
//   [MT] clear_child_tid tid=<n> va=0x.. wake=<0|1>
//   [MT] group exit pid=<pid> killed=<n>
//   [MT] selftest PASS|FAIL mask=<n>
//
// 如实边界（别把没做的说成做了）：
//   * 只支持 CLONE_VM|CLONE_THREAD（+ CLONE_SETTLS / CLONE_PARENT_SETTID / CLONE_CHILD_CLEARTID
//     这三个"记账位"）。CLONE_FS / CLONE_SIGHAND / CLONE_FILES 等**不认**：要么本来就共享
//     （fd 表、信号状态在 Proc64 上，天然共享），要么本内核没有对应设施（CLONE_FS 的 cwd 也是
//     进程属性）。带这些位的调用不会报错，但也不会产生额外语义 —— 这一点在下面如实注明。
//   * 没有 pthread_cancel / 没有 CLONE_PARENT / 没有命名空间；线程数上限 MT64_MAX_THREADS_PER_PROC。
//   * 被 exit_group 杀掉的兄弟线程**不会跑自己的用户态清理**（Linux 也一样：整个组一起死）。
#pragma once
#include <stdint.h>
#include "x86_64.h"     // pt_regs64

// 单进程线程数上限（含进程主任务自己）。为什么是 32：
//   * 任务表 128 槽，进程表 128 槽共用同一个上限（见 task64.h 的说明），一个进程开太多线程
//     会把任务槽吃光、别的进程建不出来；
//   * 每个线程 32KB 内核栈 + 一份 MtFrame64，32 个已经很可观；
//   * 触发上限时**如实拒绝**（-EAGAIN）并打 deny why=limit，绝不静默截断。
static const int MT64_MAX_THREADS_PER_PROC = 32;

// clone 的 flags 位（Linux x86_64 取值，只列本模块认的；其余位被忽略但不报错 —— 见上面边界）
static const uint64_t MT64_CLONE_VM              = 0x00000100ULL;
static const uint64_t MT64_CLONE_FS              = 0x00000200ULL;
static const uint64_t MT64_CLONE_FILES           = 0x00000400ULL;
static const uint64_t MT64_CLONE_SIGHAND         = 0x00000800ULL;
static const uint64_t MT64_CLONE_THREAD          = 0x00010000ULL;
static const uint64_t MT64_CLONE_SETTLS          = 0x00080000ULL;
static const uint64_t MT64_CLONE_PARENT_SETTID   = 0x00100000ULL;
static const uint64_t MT64_CLONE_CHILD_CLEARTID  = 0x00200000ULL;
static const uint64_t MT64_CLONE_CHILD_SETTID    = 0x01000000ULL;

// 错误码（正数；返回值取负）。口径 = Linux errno 同号。
static const int64_t MT64_EINVAL  = 22;    // flags/stack 不合法
static const int64_t MT64_EAGAIN  = 11;    // 线程数到上限 / 任务表满 / 内存不足
static const int64_t MT64_ESRCH   = 3;     // 没有进程上下文（内核线程不能 clone 线程）
static const int64_t MT64_ENOMEM  = 12;    // 帧块分配失败

// ==================== 对外入口 ====================
// clone(CLONE_VM|CLONE_THREAD, stack, ptid, ctid, tls)：
//   r        = **父线程这一次系统调用的帧**（子线程从它复制，rax 改 0，rsp 改 stack）
//   flags    = Linux clone 的 flags（低 8 位是 exit 信号，本内核不投递，忽略）
//   stack    = 子线程的用户栈顶（0 = 沿用父的 rsp；非 0 必须 16 字节对齐）
//   ptid_va  = 非 0 时把子 tid 写进这个用户地址（CLONE_PARENT_SETTID）
//   tls      = 非 0 时作为子线程的 IA32_FS_BASE（CLONE_SETTLS）
//   ctid_va  = 非 0 时作为子线程的 clear_child_tid（CLONE_CHILD_CLEARTID）：退出时清零 + FUTEX_WAKE 1
// 返回子 tid（>= 1）或负的 MT64_E*。**绝不**创建新进程（见文件头）。
int64_t mt64_clone_thread64(pt_regs64* r, uint64_t flags, uint64_t stack,
                            uint64_t ptid_va, uint64_t tls, uint64_t ctid_va);

// 非组长线程退出（线程自己调用；在 mt64_thread_entry64 里、ring3 返回之后）：
//   写 clear_child_tid -> FUTEX_WAKE -> 摘 futex 链 -> 交给 proc64_thread_exit64 的统一门控
//   （门控决定"只死这个线程"还是"整个进程收尾"）。**不返回**（内部 task_exit64）。
void mt64_thread_exit64(uint32_t rc);

// exit_group(231)：先杀同 proc 的兄弟线程，再走同一个门控做完整回收。**不返回**。
void mt64_group_exit64(uint32_t rc);

// 启动期自检（位掩码，0 = 全过）：常量/flag 自洽、wake 对不存在的任务是空操作、
// 当前任务 id 的两条取法一致。不做任何会阻塞或建任务的动作（boot 期调度器可能还没开）。
int mt64_selftest64();
