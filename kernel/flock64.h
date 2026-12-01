// kernel/flock64.h - ★ v0.12.20（工程三 / apt 底层铺路第 1 批）：**文件锁**
//
// 这一层只做一件事：给 `flock(2)`（Linux 73 号）与 `fcntl(2)`（72 号）的
//   F_GETLK / F_SETLK / F_SETLKW 提供**同一张锁表**。dpkg/apt 用 `flock` 保护
//   /var/lib/dpkg/lock（"另一个进程正在运行"），我们的 vpm 用它保护
//   /var/lib/vpm/lock（状态库 installed + 事务 journal），两者语义一样。
//
// ==================== 语义（**与 Linux 的差异如实写在这里，绝不假装一致**）====================
// ① 锁的归属 = **进程**（pid），不是"打开文件描述"。Linux 的 flock 归属
//    open-file-description：dup/fork 共享同一把锁，两个独立 open 才冲突。
//    这里按 pid 记：fork 出来的子进程**不继承**父进程的锁（子进程要锁就自己取）。
//    为什么可以这样：dpkg/apt/vpm 的用法都是"单进程拿锁 -> 干活 -> 退出/释放"，
//    归属口径的差别不影响它们的正确性；而按 pid 记让"进程一死锁就自动没了"
//    变成结构上必然（见 ③）。这条差异对 fcntl 的记录锁来说反而**正是 POSIX 语义**。
// ② 只支持**整文件锁**（byte-range 锁明确不实现）：fcntl 的三个命令进来时，
//    struct flock 的 l_whence 必须是 SEEK_SET、l_start 必须是 0、l_len 必须是 0，
//    否则返回 -ENOSYS 并打一行 `[FLOCK64] deny range=…`。
//    为什么：本内核的 VFS 没有 inode 锁区间管理，也没有 mmap/部分写（见 fd64.h），
//    "区间锁"无处落地；整文件锁是 dpkg/apt/vpm 的**全部**用法。
// ③ 进程退出自动释放：proc64 的 exit / destroy 两条路径都会调
//    flock64_proc_release64(pid)（weak 引用，安装介质内核没有 proc64 时自然是空）。
//    没有这条，一个崩掉的包管理器会永久占着锁 —— dpkg 的经典"死锁"故障。
// ④ 阻塞等待是**有界**的：FLOCK64_WAIT_MS（30 s）之后返回 -EAGAIN，不无限挂死。
//    等待走 task_sleep_ms64（让出 CPU，不忙等）；没有调度器的内核（安装介质）
//    退回 5 ms 忙等短循环，仍在同一个上限内退出。
// ⑤ 锁表是**固定槽**（FLOCK64_SLOTS 条）：满了返回 -ENOLCK（Linux 同码）。
//    不动态分配的原因：持锁期间去申请内存可能触发 VFS/页池路径，那是最不该做的事。
//
// ==================== 号段（与 Linux x86_64 完全同值）====================
//   flock 的 op：LOCK_SH=1 / LOCK_EX=2 / LOCK_NB=4 / LOCK_UN=8
//   fcntl 的 cmd：F_GETLK=5 / F_SETLK=6 / F_SETLKW=7
//   struct flock 的 l_type：F_RDLCK=0 / F_WRLCK=1 / F_UNLCK=2
//
// ==================== 打点（自动验收 grep，格式勿改）====================
//   [FLOCK64] flock pid=<p> path=<p> op=<sh|ex|un> nb=<0|1> rc=<n> hold=<n>
//   [FLOCK64] wait pid=<p> path=<p> holder=<pid> ms=<n>          （发生真阻塞时一行）
//   [FLOCK64] release pid=<p> n=<count>                          （进程退出回收了几把）
//   [FLOCK64] fcntl pid=<p> path=<p> cmd=<getlk|setlk|setlkw> type=<rd|wr|un> rc=<n>
//   [FLOCK64] deny pid=<p> why=<range|slot|badfd|badop> path=<p>
//   [FLOCK64] selftest PASS / [FLOCK64] selftest FAIL mask=<n>
#pragma once
#include <stdint.h>

#define FLOCK64_SLOTS      64        // 锁表槽数（固定；满了 -ENOLCK）
#define FLOCK64_PATH_MAX   64        // 与 FD64_PATH_MAX 一致
#define FLOCK64_WAIT_MS    30000u    // 有界阻塞等待上限（与 FD64_PIPE_WAIT_MS 同一口径）
#define FLOCK64_POLL_MS    5u        // 阻塞等待的轮询粒度

// flock(2) 的 op 位（Linux 同值）
#define FLOCK64_LOCK_SH 1
#define FLOCK64_LOCK_EX 2
#define FLOCK64_LOCK_NB 4
#define FLOCK64_LOCK_UN 8

// fcntl(2) 的 F_*（Linux 同值）
#define FLOCK64_F_GETLK  5
#define FLOCK64_F_SETLK  6
#define FLOCK64_F_SETLKW 7
// struct flock 的 l_type（Linux 同值）
#define FLOCK64_F_RDLCK  0
#define FLOCK64_F_WRLCK  1
#define FLOCK64_F_UNLCK  2
// x86_64 的 struct flock = 32 B：short l_type(+0) short l_whence(+2) 4 B 填充
//   off_t l_start(+8) off_t l_len(+16) pid_t l_pid(+24) 4 B 填充
#define FLOCK64_STRUCT_SIZE 32u

// 负错误码（= -errno，与 LX64_*/FD64_* 同一口径）
#define FLOCK64_EBADF    9
#define FLOCK64_EAGAIN   11
#define FLOCK64_EINVAL   22
#define FLOCK64_ENOLCK   37
#define FLOCK64_ENOSYS   38

// ==================== flock(73) ====================
// fd < 0 或槽位无效 -> -EBADF；op 里没有（或同时有两个）SH/EX/UN -> -EINVAL；
// pipe/tty 这类没有卷路径的 fd -> -EINVAL（Linux 给 EINVAL，同）；
// 冲突 + LOCK_NB -> -EAGAIN；冲突 + 阻塞 -> 最多等 FLOCK64_WAIT_MS 后 -EAGAIN。
// 成功返回 0。**同一 pid 重复取同一把锁 = 成功**（计数 +1，与 flock 的可重入一致）。
int flock64_flock64(int fd, int op);

// ==================== fcntl(72) 的记录锁 ====================
// type = FLOCK64_F_RDLCK / F_WRLCK / F_UNLCK。blocking = 1 表示 F_SETLKW。
// 成功 0；错误同上（区间锁 -> -ENOSYS）。
int flock64_setlk64(int fd, int type, int blocking);

// F_GETLK：没有任何冲突时 *out_type = F_UNLCK、*out_pid = 0；有冲突时填**对方**的
//   l_type 与 l_pid（Linux 语义）。返回 0 或负错误码。
int flock64_getlk64(int fd, int type, int* out_type, int* out_pid);

// 关闭一个 fd 时放掉本进程在它那个 (卷, 路径) 上的锁（POSIX 记录锁语义）。
// 由 kernel/fd64.cpp 的 fd64_close64 用 weak 引用调用。
void flock64_on_close64(int fd);

// ==================== 生命周期 ====================
// 进程 exit / destroy：放掉它持有的**全部**锁。返回放掉的条数（打一行 [FLOCK64] release）。
// 由 kernel/proc64.cpp 用 weak 引用调用（安装介质内核没有 proc64，自然也调不到）。
int  flock64_proc_release64(int pid);
// 当前被持有的锁条数（诊断/自检用）。
int  flock64_held_count64();
// 引导期自检：只验**表逻辑**（取/冲突/释放/槽满），不碰磁盘、不需要第二个进程。
// 真正的跨进程阻塞由 ring3 夹具（vpm lockprobe）证明 —— 这里绝不假装验过。
int  flock64_selftest64();       // 0 = PASS
