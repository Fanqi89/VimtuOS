// futex64.h - ★ 本批：真 futex（等待队列，只做 WAIT/WAKE 两个 cmd）
//
// ============================ 为什么要重做 ============================
// v0.7.1 的 futex 是**轮询**的：WAIT 里每 1ms 睡一下就重新读一次 *uaddr，WAKE 里什么都不做
// （只 `return val`）。它能跑 glibc 的最简单场景，但有三个真问题：
//   1) WAKE 返回"用户给的 nwake"而不是"真唤醒数" —— 调用方（glibc 的 futex 封装）拿到的
//      返回值是假的：没有等待者时 Linux 返回 0，这里会返回 1/INT_MAX；
//   2) 等待者靠"值变了"自己退出，所以它**必须**每 1ms 醒一次（250Hz 的系统 tick 下等于
//      每个等待者每秒 1000 次无效唤醒），CPU 空转；
//   3) 没有"值已变"的竞态答案：Linux 的 -EAGAIN 语义（进内核后发现值变了就立刻返回）
//      原来靠 `if (*a != val) return -LX64_EAGAIN;` 只做了一次，进循环后就不再区分。
//
// 现在：键 = (asid, uaddr)，asid = **当前进程 pid**（pid 单调分配、不复用，够唯一）。
//   表 = FUTEX64_BUCKETS 桶 × FUTEX64_WAYS 路 = FUTEX64_SLOTS 项（≈6 KiB BSS），
//   表操作用 __atomic_compare_exchange_n 的自旋锁保护（**不是** cli：内核可能 SMP），
//   临界区里只做表读写（绝不阻塞、绝不唤醒/建任务/分配内存）。
//
// ============================ 语义（与 Linux 的对应）============================
//   WAIT(uaddr, val, timeout_va):
//     进临界区 -> **重新读** *uaddr -> 不等 val 就 -EAGAIN（值已变，这是竞态的答案）
//     -> 否则登记 (asid,uaddr,tid) -> 出临界区 -> task64_block64(deadline) 真睡
//     -> 被 WAKE 唤醒返回 0；到点返回 -ETIMEDOUT。
//     deadline：用户给的 timespec（相对时间）换算成 tick；**没有 timeout 时用 60 秒安全上限**
//     （绝不无限期挂在一条可能永远不来的唤醒上 —— 这是本内核的既有纪律）。
//   WAKE(uaddr, nwake): 只唤醒该键上的等待者，返回**实际唤醒数**（不是 nwake）。
//   线程退出/被杀必须摘链（futex64_thread_exit64），否则槽位泄漏。
//
// ============================ 打点（格式冻结）============================
//   [FUTEX] wait tid=<n> key=0x<asid>:0x<uaddr> val=<v> sleepers=<n>
//   [FUTEX] wake tid=<n> key=0x<asid>:0x<uaddr> woke=<n> sleepers=<n>
//   [FUTEX] eagain tid=<n> key=0x<asid>:0x<uaddr> val=<now>
//   [FUTEX] timeout tid=<n> key=0x<asid>:0x<uaddr>
//   [FUTEX] selftest PASS|FAIL mask=<n>
//
// 如实边界：没有 FUTEX_REQUEUE/WAIT_BITSET/PI/robust list；PRIVATE 标志位（128）被忽略
//   （进程内 futex 与进程间 futex 在本内核里走同一张表，键里已经有 pid）。
#pragma once
#include <stdint.h>

// 表规模（≈ 6 KiB BSS：64 * 4 * 24B）
static const int FUTEX64_BUCKETS = 64;
static const int FUTEX64_WAYS    = 4;
static const int FUTEX64_SLOTS   = FUTEX64_BUCKETS * FUTEX64_WAYS;   // = 256

// 没有用户 timeout 时的**安全上限**（秒）。理由：等待队列一旦因为唤醒方死掉而失去唤醒，
//   无限期挂起会把这条内核栈永远占住（任务槽 + 32KB 栈），且用户态再也查不出原因。
//   60 秒足够覆盖所有正常同步原语的等待，又不会让"卡死"变成"永远卡死"。
static const uint32_t FUTEX64_SAFETY_SEC = 60;

// 错误码（正数；返回值取负）。与 Linux errno 同号。
static const int64_t FUTEX64_EAGAIN   = 11;    // 值已变（进内核后重新读发现不等）
static const int64_t FUTEX64_ENOMEM   = 12;    // 表满（该桶 4 路都占满了）
static const int64_t FUTEX64_EFAULT   = 14;    // 用户指针不可读
static const int64_t FUTEX64_EINVAL   = 22;    // uaddr == 0
static const int64_t FUTEX64_ENOSYS   = 38;    // 没有进程上下文（内核线程不能 futex）
static const int64_t FUTEX64_ETIMEDOUT = 110;  // 到点

// ==================== 对外入口 ====================
// FUTEX_WAIT：0 = 被唤醒；-EAGAIN/-ETIMEDOUT/-EFAULT/-ENOMEM/-ENOSYS。
int64_t futex64_wait64(uint64_t uaddr, int32_t val, uint64_t timeout_va);

// FUTEX_WAKE：返回**实际唤醒数**（>= 0）；-ENOSYS/-EFAULT。
int64_t futex64_wake64(uint64_t uaddr, int32_t nwake);

// 把某条线程从**所有**等待槽上摘掉（线程正常退出、被 task64 回收时都要调）。
// 为什么必须两条路都调：被杀死的线程不会跑到自己的退出码，只能靠回收路径兜一层。
void futex64_thread_exit64(uint32_t tid);

// 启动期自检（位掩码，0 = 全过）：锁、桶映射、登记/摘除记账、桶满边界、表规模。
// ★ 只用**显式 asid** 的内部助手，不碰用户内存、不睡、不需要进程上下文。
int futex64_selftest64();
