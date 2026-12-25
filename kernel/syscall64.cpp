// syscall64.cpp - Vimtu64 系统调用：int 0x80（自有 ABI）+ syscall 指令（Linux x86_64 ABI）
//
// ============================ 安全模型（两条路径共用，别省）============================
//   所有来自用户态的指针参数都必须先过 user64_range_ok64()：要求整段落在用户窗口
//   （4GiB..4GiB+16MiB，★ A4-2b-2 起；窗口尺寸的唯一真源是 usermode64.h）内、且四级页表都是 present + U/S（已映射的用户页）。越界/未映射
//   一律返回错误并打 [SYSCALL] deny nr=<n> arg=<ptr>。**绝不能**让用户传一个内核地址就把
//   内核内存读出去：ring0 读内核地址是合法的，唯一的闸门就是这里的范围校验。
//   write 另加一条：单次 len 上限（演示/日志用途，别用它搬大块数据）。
//
// ============================ Linux x86_64 系统调用号映射表 ============================
//   ★ 这是 syscall 指令路径（int_no = SYSCALL64_INSM_FRAME_MARK64）专用的号段，与
//     int 0x80 的自有号段完全隔离：同一个数字在两条路径上含义不同（例如 1 都表示 write，
//     但 2 在 int 0x80 是 exit、在 Linux 是 open）。
//
//   号  名称               实现状态（★ 批次 C 之后；"真" / "部分" / "-ENOSYS"）
//   ---- ----------------- ------------------------------------------------------------------
//   0    read              真：fd=0（stdin）返回 0 = EOF（没有键盘输入流，如实）；fd>=3 走 kernel/fd64.cpp
//                           的 FD 层（读整文件 + 按游标切片，单次最多 4096B）；其它 fd → -EBADF。
//   1    write             真：fd=1 → 串口 + 屏幕；fd=2 → 只串口；fd>=3 → 真文件（fd64，写到游标处并
//                           立刻整体落盘）；len 上限 4096；越界 -EFAULT。
//   2    open              真：走 fd64（单层路径 /name；O_CREAT|O_TRUNC 支持）；不存在 -ENOENT。
//   3    close             真：fd64_close64 释放 fd 槽 → 0；fd 非法/标准流 → -EBADF。
//   4    stat              真（最小）：按路径走 vfs64_stat，填 144B struct stat；不存在 -ENOENT。
//   5    fstat             真：fd 0/1/2 → 字符设备最小三字段；fd>=3 → fd64_stat64（文件大小/目录 mode）。
//   6    lstat             **部分**：与 stat 同一实现（本文件系统没有符号链接，所以等价）。
//   8    lseek             真：fd>=3 → fd64_lseek64（SET/CUR/END，游标 0..67584）；fd 0..2 → -ESPIPE。
//   9    mmap              真（批次 C 起**每进程**）：进程内 bump 分配器（USER64_MMAP_VA64 起），
//                           页 P|U|W|NX；MAP_FIXED 按调用方地址；空间不足 -ENOMEM（已映射的页回滚）。
//                           没有进程上下文（任务 0 / 共享模式）时退回原来的共享窗口实现。
//   10   mprotect          真（每进程）：逐页改叶子权限（PROT_READ/WRITE/EXEC → 清 NX）。
//   11   munmap            真（每进程）：逐页解除映射 + page_free_64 回收 → 0；范围非法 -EINVAL。
//   12   brk               真（每进程）：首次调用映射 64KiB 可写区，之后按进程维护 brk 端点。
//   13   rt_sigaction      **只记录不投递**：只在**有进程上下文**时读用户 struct 的 handler 存进
//                           进程（无进程时直接返回 0）：内核没有任何信号投递路径（没有用户栈信号帧、
//                           没有 rt_sigreturn、没有 vDSO/restorer）。**不假装投递**。
//   14   rt_sigprocmask    **只记录不投递**：记录屏蔽字；语义同上。
//   15   rt_sigreturn      **-ENOSYS**：没有信号帧可恢复。
//   16   ioctl             真（最小）：TIOCGWINSZ → 25x80 struct winsize；TIOCSWINSZ 忽略返回 0；
//                           其它 → -ENOTTY（与 Linux 对非 tty 一致）。
//   19   readv            真：最多 8 个 iovec；按顺序读、**短读立即返回**（★ A4-4：musl 的 stdio
//                           读路径就是 readv —— Lua 的脚本装载与 io.read 依赖它）。
//   20   writev            真：fd∈{1,2}，最多 8 个 iovec；iovcnt 超限 -EINVAL。
//   21   access            真（最小）：存在性检查（本内核没有权限模型 → mode 忽略，如实注明）。
//   22   pipe / pipe2      **真实现（批次 D；★ 本批：默认阻塞）**：fd64 的 64 B 环形缓冲 + 读端/写端
//                           两个 fd（写进用户给的 int[2]）。读空/写满默认**阻塞**（有界 5 秒，task_sleep64
//                           让出，不忙等）；F_SETFL O_NONBLOCK 后读空 -EAGAIN / 写满短写；写端全关读 0（EOF）；
//                           读端全关写 -EPIPE（不投递 SIGPIPE，如实）。fork 后父子各持一端可通信。
//   24   sched_yield       真：task_yield64() 让出到下一个 tick；没有调度器时直接返回 0。
//   32   dup               真（批次 D 修正语义）：fd64_dup64 —— 新旧 fd 指向**同一个打开文件对象**
//                           （共享偏移游标），引用计数 +1；fd<3 → -EBADF。
//   33   dup2              真（批次 D 修正语义）：目标 fd>=3 时先关旧目标再共享同一个对象；
//                           目标 <=2（重定向标准流）仍 -ENOSYS（没有真设备层）。
//   34   pause             **部分**：本内核不投递信号 -> 有界等待 1 秒后返回 -EINTR（绝不死等）。
//   35   nanosleep         真：走调度器睡眠（有界 60 秒上限，防挂死）。
//   37   alarm             **只记录不投递**：记进程的 alarm 秒数，返回上一次的值（不投 SIGALRM）。
//   39   getpid            真：**进程 pid**（批次 C 起；没有进程上下文时退回任务 id）。
//   56   clone             **部分**：clone 支持 CLONE_VM|CLONE_THREAD（**真线程**：只建任务、共享地址空间/
//                           fd 表/信号状态，见 kernel/mt64.h）；flags=0 / SIGCHLD(17) 仍走 fork 语义；
//                           其它组合（CLONE_VM 但没有 CLONE_THREAD 等）→ -EINVAL 并打 [MT] clone deny。
//   57   fork              真：**整页物理复制**（不做 COW，取舍见 kernel/proc64.h 第 5 条）；
//                           子进程从父的 syscall 下一条指令继续、rax=0；父进程 rax=子 pid。
//   58   vfork             **等同 fork**（没有"共享地址空间直到 execve"的优化语义，如实注明）。
//   59   execve            真（静态 ELF）：释放旧映像 → 复用 elf64 装载 → 重建初始栈/auxv →
//                           改写帧直接回到新入口。argv 过 user64_range_ok64；envp 恒为空。
//                           ★ 装载失败会按退出码 127 终止进程（Linux 会保留旧映像继续跑，见 proc64.cpp）。
//   61   wait4             真：阻塞轮询（task_sleep64 + 有界 5 秒超时）；status = (code & 0xFF) << 8；
//                           支持 pid>0 与 -1（任一子）；WNOHANG(1) 支持。
//   62   kill              部分：SIGKILL(9)/SIGTERM(15) → 立即终止（TERM 记退出码 143）；
//                           其它信号"记录但不投递"；不允许自杀（-EINVAL，如实）。
//   63   uname             真：写一份静态 struct utsname（6 x 65B）。
//   72   fcntl             ★ 本批（最小真实现）：F_GETFL(3)/F_SETFL(4)—— 只认 O_NONBLOCK/O_APPEND，
//                           未知 cmd/flag → -EINVAL；状态在 fd64 的打开文件对象里（dup/fork 共享）。
//                           没有 F_DUPFD/F_GETFD/F_SETFD（如实）。
//   74   fsync             **部分**：走到 0（本内核的 fd 只有只读缓存，没有脏数据要刷）。
//   79   getcwd            真：把 "/" 写进用户 buf（len>=2）并返回 buf 指针。
//   82   rename            真：同目录改名（A4-2a）；**跨目录移动**（A4-4b：改 inode 的 parent+name，
//                           一次落盘，目录移动维护两边 nlink 并拒绝移进自己的子树）。
//   83   mkdir             真（走 vfs64，真写盘）；单飞行者：并发调用返回 -EBUSY。
//   84   rmdir             真（A4-2a 起，走 vfs64）：非空 -ENOTEMPTY / 文件 -ENOTDIR / 根 -EBUSY。
//   87   unlink            真（走 vfs64，真写盘）；单飞行者同上。
//   89   readlink          **部分**：只对 "/proc/self/exe" 返回当前进程的映像路径；其它 -ENOENT。
//   96   gettimeofday      真：用 g_ticks64（250Hz PIT）造近似值（tv_usec 4ms 粒度）；tz 恒 0。
//   97   getrlimit         部分：本内核没有 per-process 配额 → 返回 RLIM_INFINITY（STACK/NOFILE 给常量）。
//   102  getuid            真：0（没有用户/权限模型，如实）
//   104  getgid            真：0
//   110  getppid           真：**进程 ppid**（没有进程上下文时 0）。
//   158  arch_prctl        **真（批次 C 起写 MSR）**：ARCH_SET_FS 真写 IA32_FS_BASE(0xC0000100)
//                           并记进进程（任务切换时保存/恢复）；非规范地址 -EINVAL；
//                           GET_FS 写回用户指针；SET_GS/GET_GS 等 → -EINVAL。
//   160  setrlimit         **-EPERM**：没有配额可改（不假装成功）。
//   186  gettid            真：**线程 id**（= 任务 id；进程级 getpid(39) 返回 pid）。之前是 -ENOSYS，
//                           于是 glibc/musl 的 pthread_self()/TLS 初始化拿不到 tid（每线程缓存失效）。
//   202  futex             **真实现（本批）**：FUTEX_WAIT/FUTEX_WAKE 走**内核等待队列**
//                           （键 = (pid, uaddr)，见 kernel/futex64.h）；WAIT 返回 0/-EAGAIN/-ETIMEDOUT，
//                           WAKE 返回**实际唤醒数**。其余 cmd（REQUEUE/PI/WAIT_BITSET…）→ -ENOSYS。
//   218  set_tid_address   真：ctid 记进当前任务；线程退出时清零 + FUTEX_WAKE 1（pthread_join 的判据）；
//                           返回**当前 tid**（Linux 语义）。没有调度器时退化成返回 0。
//   228  clock_gettime     真：PIT tick 造近似值；clockid 0..3；其它 → -EINVAL。
//   231  exit_group        **真（本批的变化）**：线程/进程语义由退出门控执行 —— 先杀同 proc 的
//                           兄弟线程，等**最后一个线程**退出时才拆地址空间（见 proc64_thread_exit64）。
//   257  openat            open 的现代入口：dirfd 忽略（只支持 AT_FDCWD）；相对路径要求以 '/' 开头。
//   318  getrandom         真（**非密码学安全**）：ticks + TSC + xorshift 伪随机，单次上限 256 字节。
//   137  statfs            ★ 本批：按路径（走 fs64/vfs64 的存在性+权限判定，同刻卷统计）填 120B 的
//                           struct statfs（x86_64）：f_type/f_bsize=512/f_blocks/f_bfree/f_bavail/
//                           f_files/f_ffree/f_namelen/f_frsize；-ENOENT（不存在）/ -EACCES（权限）/
//                           -EFAULT（指针）。打点：[FS64] statfs path=<p> bsize=<n> blocks=<n> bfree=<n>
//   138  fstatfs           ★ 本批：fd 版（fd64_where64 取卷+路径后与 137 同一份填充）；pipe/tty
//                           没有卷 -> -ENOENT（如实）；fd 非法 -> -EBADF。
//
//   ★ v0.9.30：188 setxattr / 191 getxattr  **真实现**（Linux 号段；值字节按 posix_acl_xattr 规范）
//   ★ v0.9.30：1024 vmtu_snapshot_take / 1025 vmtu_snapshot_mount / 1026 vmtu_quota_set /
//               1027 vmtu_quota_get / 1028 vmtu_feature_enable  **VimtuOS 私有号**（Linux 没有对应调用，别谎称兼容）
//   其它所有号：**-ENOSYS(-38)** 并且同一个号只打一次 `[SYSCALL] enosys nr=<n>`（防刷屏）。
//   已实现号里做不到的分支一律返回**具体负 errno**（-EBADF/-EFAULT/-EINVAL/-ENOMEM/...），
//   绝不返回 0 假装成功。
//
// ============================ 打点策略 ============================
//   int 0x80（旧路径，行为不变）：只对 write(1)/exit(2) 打 [SYSCALL] nr=...
//   syscall 指令（新路径）：**每个调用都打**
//     `[SYSCALL] insn nr=<n> rdi=<hex> rsi=<hex> rdx=<hex> ret=<hex>`
//     理由：这条路径目前只有演示程序在用（启动期个位数调用），全量打点给出的证据链最完整
//     （"哪个号真的进来了、返回了什么"一目了然），也便于自动验收 grep。代价是刷屏风险：
//     将来若有程序在循环里调 getpid，要么改成"只打 write/exit/失败"，要么加节流。
//   deny / enosys 两条路径共用。
//
// ============================ 已知边界（别把没做的说成做了）============================
//   * 地址空间：**批次 C 起每进程私有**（BIOS 路径，见 kernel/proc64.h）：fork 整页复制、
//     execve 换映像、wait4/kill 都有真语义。但在 **UEFI（固件页表）** 下运行期 mov cr3 不可用
//     （VMware EFI 下已知会立刻复位），于是自动进"共享地址空间模式"：fork/vfork/clone/execve/wait4
//     一律 -ENOSYS、brk/mmap 退回共享窗口、启动期多进程演示跳过 —— 串口打印
//     `[PROC64] cr3 isolation OFF ...` 如实标注，**绝不假装隔离成立**。
//   * 信号：**只记录不投递**（rt_sigaction/rt_sigprocmask 只记录；kill 只有 KILL/TERM 的立即终止）。
//   * 文件 fd（批次 D 起**每进程一张 fd 表**）：进程结构挂 FdTable64（fd64.h），fork 逐槽共享
//     打开文件对象（共享偏移）、execve 默认保留 fd、close 只是引用计数 -1；没有进程上下文
//     （终端/桌面 = 任务 0、安装介质内核）时退回**内核表**。底层是 vfs64（VimtuFS2 单层目录）：
//     路径只有 "/name"、单文件 <= 67584B、没有权限/子目录树；写是"整文件覆盖 + 立刻落盘"。
//     O_APPEND 真实现；pipe(22) 真实现（64B 环形缓冲，★ 本批起默认阻塞、F_SETFL O_NONBLOCK 可切）。边界详见 kernel/fd64.h 与
//     docs/应用层与系统调用说明.md 的 fd 语义表。
//   * glibc/发行版二进制**没有端到端验证过**：PT_INTERP+动态链接器、完整 TLS/vDSO、socket/网络 ABI、
//     /proc 与 pty、uid/gid 权限模型大多不在这里。★ 本批起 **真 futex（等待队列）+ clone 线程**已经有了
//     （kernel/futex64.h / kernel/mt64.h），所以 pthread 的地基在，但仍没有端到端跑过 pthread 夹具。
//     这里验证的是"自有静态 ELF64（ld.lld -static -nostdlib）能 load → ring3 → fork/execve/wait4 → exit"。
//     差距清单见 docs/应用层与系统调用说明.md 的"离 glibc 还差什么"。
//   * 用户态没有 swapgs/per-CPU gs：SYSCALL 入口**不能**用 gs 取内核数据结构，所以内核栈顶
//     只能靠内核内存里的镜像变量（见 syscall_entry64.asm；批次 C 起它是每任务一份的）。
#include "syscall64.h"
#include "cross64.h"     // ★ 第三十四批：EXPLORER_CROSS64_CHANNEL（ABI 54 op=4/op=5 的单变量开关）
#include "p1_64.h"       // ★ 第三十六批（P1）：EXPLORER_P1_CHANNEL（ABI 54 op=6 / int 0x80 37 cfg_read 的单变量开关）
#include "usermode64.h"     // user64_range_ok64 / user64_exit_to_kernel64 / 用户窗口常量
#include "vfs64.h"          // Linux open/read 走真实文件系统
#include "fd64.h"           // 批次 B：FD 层（open/read/write/close/lseek/fstat/dup 的公共底座）
#include "sock64.h"         // ★ v0.7.4（P2 第三批）：Linux socket 层（AF_INET）
#ifndef VIMTU_INSTALLER_MEDIA
#include "net64.h"          // ★ v0.12.2：net64_poll64（poll 等 socket 时要自己泵收包）+ net64_send_ipv4
                            //   安装程序内核不带网络（net64.cpp 不在 SRCS_INSTALLER 里），整段不编。
#endif

// ★ v0.9.39：fd -> socket handle 的翻译（定义在 socket 段，使用点在 close/dup2 等更前面）
#ifndef VIMTU_INSTALLER_MEDIA
static int sc64_sock_handle_of_fd(uint64_t fd);
#endif
#include "input64.h"        // ★ A5 前置：自有 ABI 12 的落点 ev64_poll64（事件队列/焦点/背压）
#include "fs64.h"           // ★ P4：统一卷分派（stat/access/chmod/chown 按当前卷 + 权限判定）
#include "flock64.h"        // ★ v0.12.20：文件锁（flock(73) + fcntl 的 F_GETLK/F_SETLK/F_SETLKW）
#include "drive64.h"        // ★ v0.9.29：合成 /proc/mounts 要盘符/分区号（设备名 /dev/sda2）
#ifndef VIMTU_INSTALLER_MEDIA
#include "r3drv64.h"        // ★ v0.9.33：ring3 驱动框架（安装介质内核不带 proc64，整段不编）
#endif

// ---- 批次 C：proc64（进程/地址空间）的**弱引用** ----
// proc64.cpp 只在系统内核里链接（安装介质内核没有进程/地址空间、没有 task64/elf64）。
// 所以这里全部按弱引用声明：安装内核里这些符号是 0，调用点必须**先判空**——
// 判空失败就按"这个功能不存在"处理（-ENOSYS 或退回共享实现），绝不假装成功。
int  proc64_isolate64()                      __attribute__((weak));
int  proc64_current_pid64()                  __attribute__((weak));
extern "C" int term64_shell_is_current64(void) __attribute__((weak));   // ★ 第四十一批：shell 会话 stdout 前端口（trace 抑制用）
int  proc64_current_ppid64()                 __attribute__((weak));
int  proc64_exe_path64(char*, uint32_t)      __attribute__((weak));
uint64_t proc64_brk64(uint64_t)              __attribute__((weak));
int64_t  proc64_mmap64(uint64_t, uint64_t, uint64_t, uint64_t, int, uint64_t) __attribute__((weak));
int64_t  proc64_munmap64(uint64_t, uint64_t)              __attribute__((weak));
int64_t  proc64_mprotect64(uint64_t, uint64_t, uint64_t)  __attribute__((weak));
int64_t  proc64_fork64(pt_regs64*)                        __attribute__((weak));
int64_t  proc64_execve64(pt_regs64*, const char*, const char* const*, uint32_t) __attribute__((weak));
int64_t  proc64_wait4(int, int*, uint32_t)                __attribute__((weak));
int64_t  proc64_kill64(int, int)                          __attribute__((weak));
int64_t  proc64_set_fs_base64(uint64_t)                   __attribute__((weak));
uint64_t proc64_get_fs_base64()                           __attribute__((weak));
// ★ v0.9.45（W2）：IA32_GS_BASE（TEB/PEB 的地基，私有号 1037/1038）
int64_t  proc64_set_gs_base64(uint64_t)                   __attribute__((weak));
uint64_t proc64_get_gs_base64()                           __attribute__((weak));
// ★ A4-5：进程组（setpgid(109)；sig64 的"终端前台进程组"靠它登记）
int  proc64_setpgid64(int, int)                            __attribute__((weak));
int  proc64_alarm_set64(int)                              __attribute__((weak));
// ★ P4：每进程凭证（proc64.cpp；安装内核不链它 -> weak 为 0 -> 退化为会话身份/EPERM）
int  proc64_get_cred64(uint32_t*, uint32_t*, uint32_t*, uint32_t*)    __attribute__((weak));
int  proc64_set_cred64(uint32_t, uint32_t, uint32_t, uint32_t)        __attribute__((weak));
// ★ A4-2a：每进程 cwd（proc64.cpp；安装内核不链它 -> weak 为 0 -> getcwd 退回 "/"、chdir 返回 -ENOSYS）
int  proc64_cwd64(char*, uint32_t)                        __attribute__((weak));
// ★ A5 前置：共享内存缓冲（proc64.cpp 的 shm 对象表；安装内核不链它 -> 0 -> 号 13/14 返回 -1）
int64_t proc64_shm_create64(uint64_t)                             __attribute__((weak));
int64_t proc64_shm_map64(uint64_t, uint64_t, uint64_t, uint64_t)  __attribute__((weak));
int  proc64_chdir64(const char*)                          __attribute__((weak));
// ★ 本批：设备 BAR 映射的落地（proc64.cpp 的设备映射窗；安装内核不链 proc64.cpp -> 0 -> 号 48
//   返回 -1 并打 [SYSCALL] deny —— 安装介质里根本没有 ring3，这条只是防御性写法）。
int64_t proc64_devmap64(uint32_t, uint32_t, uint64_t, uint64_t, uint64_t)  __attribute__((weak));
// ★ v0.9.12：DRM/KMS + evdev 门面（kernel/drm64.cpp，**只进系统内核**）。安装介质内核不链它
//   -> weak 为 0 -> ioctl(16) 对这两个设备返回 -ENOTTY（不假装成功）。
int     drm64_ioctl64(uint64_t, uint64_t, uint64_t)                 __attribute__((weak));
int     evdev64_ioctl64(int, uint64_t, uint64_t)                    __attribute__((weak));
// ★ 本批：凭证查询（root 判定用；同上，安装内核为 0 -> 当"拿不到凭证"处理=拒绝）
int     proc64_get_cred64(uint32_t*, uint32_t*, uint32_t*, uint32_t*)       __attribute__((weak));
// ★ 本批：BAR 解码（kernel/pci64.cpp，**两份内核都链**它，所以这里是强引用而不是弱引用）
#include "pci64.h"
// ★ A5：Wayland 基础骨架（kernel/wl64.cpp；安装内核不链它 -> 0 -> 号 15..21 返回 -1 并打
//   [SYSCALL] deny，绝不假装成功）。这些落点内部会用到 proc64/shm 与 fb，只有系统内核才有全套。
int64_t wl64_surface_create64(uint64_t, uint64_t, uint64_t)       __attribute__((weak));
int64_t wl64_surface_attach64(uint64_t, uint64_t, uint64_t)       __attribute__((weak));
int64_t wl64_surface_damage64(uint64_t, uint64_t, uint64_t)       __attribute__((weak));
int64_t wl64_surface_commit64(uint64_t)                           __attribute__((weak));
int64_t wl64_surface_destroy64(uint64_t)                          __attribute__((weak));
int64_t wl64_seat_get64()                                        __attribute__((weak));
int64_t wl64_display_dispatch64(uint64_t, uint64_t, uint64_t)     __attribute__((weak));
// ★ B-wm：Ring 3 合成器（kernel/wl64.cpp 的 22..26；安装内核不链 wl64.cpp -> 0 -> 返回 -1 并 deny）
int64_t wl64_composer_get64(uint64_t)                              __attribute__((weak));
int64_t wl64_surface_export64(uint64_t, uint64_t)                 __attribute__((weak));
int64_t wl64_surface_map64(uint64_t, uint64_t)                    __attribute__((weak));
int64_t wl64_surface_ack64(uint64_t)                              __attribute__((weak));
int64_t wl64_seat_post64(uint64_t)                                __attribute__((weak));
int64_t wl64_surface_move64(uint64_t, uint64_t)                   __attribute__((weak));   // ★ W3 第二批：27
int64_t wl64_surface_set_decor64(uint64_t, uint64_t, uint64_t)     __attribute__((weak));   // ★ v0.11.1：28
int64_t wl64_surface_ctl64(uint64_t, uint64_t)                     __attribute__((weak));   // ★ v0.11.2：30
int64_t wl64_surface_title64(uint64_t, uint64_t, uint64_t)         __attribute__((weak));   // ★ v0.11.2：29
// ★ v0.11.4：31/32/33（中文标题位图 / 应用身份 / 应用图标）。同一条纪律：weak + 判空 ——
//   安装介质内核不链 wl64.cpp，这三个号那时返回 -1 并打 [SYSCALL] deny（不假装成功）。
int64_t wl64_surface_title_alpha64(uint64_t, uint64_t, uint64_t)       __attribute__((weak));
int64_t wl64_surface_set_app64(uint64_t, uint64_t)                     __attribute__((weak));
int64_t wl64_surface_app_icon64(uint64_t, uint64_t, uint64_t)          __attribute__((weak));
// ★ v0.14.1：35 = wl_surface_resize(surf, w, h)（ring3 窗口改自己的客户区尺寸）。同一条 weak 纪律。
int64_t wl64_surface_resize64(uint64_t, uint64_t, uint64_t)            __attribute__((weak));
// ★ 第三十一批：36 = wl_surface_geom(surf, out)（ring3 读自己窗口的装饰框矩形）。同一条 weak 纪律。
int64_t wl64_surface_geom64(uint64_t, uint64_t)                         __attribute__((weak));
// ★ A4-5：信号投递（kernel/sig64.cpp）**两份内核都链**它，所以这里是强引用（不是弱引用）；
//   它内部对 proc64 的访问才是弱引用（安装内核没有进程表 -> 只做参数校验，如实不投递）。
static inline bool lx64_have_proc64() { return proc64_isolate64 != nullptr; }
#include "mem_64.h"         // PAGE_SIZE_64 / page_free_64 / PTE_*
#include "debug64.h"
#include "kpti64.h"        // ★ v0.11.9：KPTI（LSTAR 是否指向共享入口区）
#include "iso64.h"         // ★ v0.12.0：SMAP（用户访存开窗 iso64_stac64/clac64）
#include "rand64.h"        // ★ v0.12.3：密码学级 CSPRNG（getrandom 318 的真正落点）
#include "fb.h"             // 屏幕输出（fb_draw_text / fb_flip_region）
#include "font.h"            // ★ v0.12.14：34 text_raster64（font_select / font_raster_text64）
#include "vimtufiles64.h"    // ★ 第二十二批：/proc/vimtu/{tasks,proc<i>,meminfo,sysinfo} 只读渲染器
#include "termproc64.h"    // ★ 第四十五批：/proc/vimtu/{hw,display,audio,state} 只读合成面（开关 TERM_PROC64_CHANNEL）
#include "termproc2.h"    // ★ 第四十六批：/proc/vimtu/{session,update,preload,store,users,syslog,dmesg} 只读合成面第二刀（开关 TERM_PROC64_CHANNEL2）
#include "termproc3.h"    // ★ 第四十七批：/proc/vimtu/{disp<i>,pci<i>,mod<i>} 只读合成面第三刀（开关 TERM_PROC64_CHANNEL3）
#include "termproc4.h"    // ★ 第四十八批：/proc/vimtu/{syslog<i>,dmesg<i>} 只读合成面第四刀 / 收束刀（开关 TERM_PROC64_CHANNEL4）
#include "proc64.h"         // 批次 C：进程/地址空间（fork/execve/wait4/kill/每进程 brk&mmap/FS 基址）
// ★ 本批：卷切换 ABI（55 vol）—— 盘符/当前卷的唯一真源在 drive64（两个内核都链 -> 强引用，不是 weak）
#include "drive64.h"
// ★ 系统音效：音频 ABI（49 audio_play）**只转发**给 hda64 驱动（不新增驱动能力）。
//   ★ hda64.cpp 只链进**系统内核**（安装介质内核的 SRCS 里没有它）—— 所以这里必须用**弱引用**
//   + 空值检查（与 wl64_*/proc64_devmap64 同一套做法）。写成强引用会让安装介质内核链接失败
//   （实测：`ld.lld: error: undefined symbol: hda64_ready64()`）。
int hda64_ready64() __attribute__((weak));
int hda64_play64(const int16_t* pcm, size_t frames) __attribute__((weak));
// ★ P9：用户态网络栈的"原始帧收发"ABI（自有 int 0x80 号 53 net_raw）。语义/错误码/打点/宪法四
//   条件对照的唯一权威 = kernel/netraw64.h（一页纸）+ 本文件头部的号段表。
//   kernel/netraw64.cpp 只链进**系统内核**（build64.sh 的 SRCS_OS），安装介质内核不链它 ——
//   所以这里与 hda64_*/wl64_* 同一套做法：**弱引用 + 判空**（符号为 0 -> 号 53 返回 -1 并打
//   [SYSCALL] deny，绝不假装成功）。长度口径常量（NETRAW64_*）也来自这个头文件（唯一来源）。
#include "netraw64.h"
int64_t netraw64_tx64(uint64_t, uint64_t)   __attribute__((weak));
int64_t netraw64_rx64(uint64_t, uint64_t)   __attribute__((weak));
int64_t netraw64_mac64(uint64_t)            __attribute__((weak));
int64_t netraw64_link64()                   __attribute__((weak));

// ★ 本批：回收站虚拟项通道（自有 ABI 54）—— 落点在 kernel/desktopops64.cpp（**只进系统内核**：
//   build64.sh 的 SRCS_DESKTOP 与 kernel64_os.elf 的显式清单里；安装介质内核不链它）-> weak + 判空，
//   与 wl64_* 同一套纪律（写成强引用会让安装介质内核链接失败）。
int desktopops64_vrecycle_count64()          __attribute__((weak));
int desktopops64_vrecycle_kinds64(int*, int) __attribute__((weak));
int desktopops64_vrecycle_restore64(int)     __attribute__((weak));
int desktopops64_vrecycle_delete64(int)      __attribute__((weak));
int desktopops64_count64()                   __attribute__((weak));   // ★ 第三十一批：ABI 54 op=3（桌面项总数 g_n）
// ★ 第三十四批（explorer 跨窗口接口批）：ABI 54 op=4 lookup / op=5 drop_file 的转发目标
//   （安装介质内核不链 gui64/startmenu64/desktopops64 -> 弱符号为 0 -> -ENOSYS + deny，与 op 0..3 同口径）
int  gui64_hit_window64(int, int)            __attribute__((weak));
int  gui64_dock_top64()                      __attribute__((weak));
int  gui64_taskbar_h()                       __attribute__((weak));
int  gui64_screen_w()                        __attribute__((weak));
int  gui64_screen_h()                        __attribute__((weak));
bool startmenu64_is_open64()                 __attribute__((weak));
int  desktopops64_hit64(int, int)            __attribute__((weak));
int  desktopops64_kind64(int)                __attribute__((weak));
void desktopops64_pos64(int, int*, int*)     __attribute__((weak));
int  desktopops64_add_file_ex64(int, const char*, int, int, int, const char*) __attribute__((weak));
// ★ 第三十六批（P1 explorer ring-3 最小前置接口批）：ABI 54 op=6 to_recycle + int 0x80 号 37 cfg_read 的转发目标
//   （trash64.cpp / config64.cpp / gui64.cpp 同样**只进系统内核**，安装介质内核不链 -> weak + 判空 -> -ENOSYS + deny）
int  trash64_put64(int, const char*, char*, int)   __attribute__((weak));
int  cfg64_explorer_show_system64()                __attribute__((weak));
bool gui64_lang_zh()                               __attribute__((weak));

// task64.cpp 提供（安装程序内核不链接它 -> weak 引用后按"没有调度器"处理）
extern "C" void     task_sleep_ms64(uint32_t ms) __attribute__((weak));
extern "C" uint32_t task_current_id_64() __attribute__((weak));
extern "C" void     task_yield64() __attribute__((weak));

// ★ 本批：线程/futex 的任务侧原语（同样只在 task64.cpp 里；安装介质内核不链它 -> weak 为 0）。
//   为什么逐个手写弱声明而不是 include "task64.h"：task64.h 里同一批符号是**强**声明，
//   两处同时出现会让"安装介质内核没有它"这条约束在链接期直接炸（见本文件既有纪律）。
//   链接名必须与 task64.h 的声明**逐字一致**（C++ 名字，非 extern "C"）—— 写错就是静默失效。
void     task64_set_clear_child_tid64(uint64_t va) __attribute__((weak));
uint32_t task64_current_tid64() __attribute__((weak));
void     task64_set_want_group_exit64(uint32_t v) __attribute__((weak));

// ★ 本批（协作式终止）：syscall 出口的**安全点**。定义在 task64.cpp 的
//   extern "C" void task64_kill_safepoint64(void)（task64.h 里是同一行声明）——
//   extern "C" 保证链接名不受 C++ 重整影响（这是本项目最常踩的静默失效点）。
//   安装介质内核不链 task64.cpp -> 弱引用为 0 -> 判空跳过（那里没有调度器/进程）。
//   为什么必须在出口调一次：futex WAIT 被唤醒、sleep/poll 返回之后，这里是**回 ring3 之前的
//   最后一个内核位置**；被杀的任务只有在这里（或 task_sleep64/task64_block64 的返回点）
//   才能在自己的上下文里退栈 —— 否则回收路径就要在它仍站在内核栈上时 kfree，就是 use-after-free。
extern "C" void task64_kill_safepoint64(void) __attribute__((weak));

// ★ 本批：两个新模块（kernel/mt64.cpp / kernel/futex64.cpp）。
//   它们**自带**安装介质空实现（VIMTU_INSTALLER_MEDIA 分支），所以这里可以是强引用：
//   头文件是唯一真源，链接名不可能写错（这正是上个批次静默失效的教训）。
#include "mt64.h"        // clone(CLONE_VM|CLONE_THREAD) 线程
#include "futex64.h"     // 真等待队列（WAIT/WAKE）

static const uint64_t SYSCALL64_WRITE_MAX = 1024;    // int 0x80 write 单次上限（见文件头说明）
static const uint64_t LX64_WRITE_MAX      = 4096;    // Linux write 单次上限
static const int64_t  LX64_EPERM  = 1;
static const int64_t  LX64_ENOENT = 2;
static const int64_t  LX64_ESRCH  = 3;
static const int64_t  LX64_EINTR  = 4;
static const int64_t  LX64_EBADF  = 9;
static const int64_t  LX64_ECHILD = 10;
static const int64_t  LX64_EAGAIN = 11;
static const int64_t  LX64_ENOMEM = 12;
static const int64_t  LX64_EACCES = 13;
static const int64_t  LX64_EFAULT = 14;
static const int64_t  LX64_EBUSY  = 16;
// ★ A4-2a：新系统调用（chdir/rename/rmdir/utime）要用的错误码
static const int64_t  LX64_EEXIST = 17;
static const int64_t  LX64_ENOTDIR = 20;
static const int64_t  LX64_EISDIR = 21;
static const int64_t  LX64_ERANGE = 34;
static const int64_t  LX64_EINVAL = 22;
static const int64_t  LX64_EMFILE = 24;
static const int64_t  LX64_ENOTTY = 25;
static const int64_t  LX64_ENOSPC = 28;    // ★ v0.9.30：配额表满 / 写不进去
static const int64_t  LX64_ESPIPE = 29;
static const int64_t  LX64_ENOLCK = 37;     // ★ v0.12.20：文件锁表满（flock/fcntl 的记录锁）
static const int64_t  LX64_ENOSYS = 38;
static const int64_t  LX64_ENOTEMPTY = 39;
// ★ v0.13.1（B1）：软链接展开层数超限。VFS 层返回 -VFS64_ELOOP(=40)，本文件的"负错误码 = -errno 同一口径"
//   会把它直接透传给用户态 —— 这里加常量是为了让**对外承诺的错误码表**（下面那条 static_assert）也覆盖它，
//   避免"内核能返回 -40，但文档/测试的口径里没有 40"这种漂移。
static const int64_t  LX64_ELOOP = 40;

// ★ A4-4b：132）utime 的显式时间路径要用的错误码（与 Linux 取值一致）
static const int64_t  LX64_EIO   = 5;    // 写盘失败 / 旧卷没有 mtime 字段
static const int64_t  LX64_EROFS = 30;   // 只读卷（fs64 在 FAT 卷上返回 -FS64_EROFS）

// ★ v0.9.33：ring3 驱动框架用的错误码（Linux 同号）
static const int64_t  LX64_ENODEV = 19;  // 没有这个驱动槽 / 没有这个共享对象

// 这些 errno 目前没有调用点，但它们是**对外承诺的错误码表**（文档/测试按这个口径读）；
// 这里用 static_assert 钉住取值 —— 顺带消掉 -Wextra 的"未被引用"告警（本文件要求零告警）。
static_assert(LX64_ESRCH == 3 && LX64_ECHILD == 10 && LX64_EAGAIN == 11 && LX64_EMFILE == 24 &&
              LX64_ESPIPE == 29 && LX64_ENOTEMPTY == 39 && LX64_EEXIST == 17 && LX64_ENOTDIR == 20 &&
              LX64_EISDIR == 21 && LX64_ERANGE == 34 && LX64_ELOOP == 40, "LX64_* 错误码表（= -errno）");

// 批次 C：有"当前进程"（且隔离模式开着）时，brk/mmap/mprotect/munmap 走每进程实现；
// 否则退回原来的共享窗口实现（UEFI/固件页表 -> 共享地址空间模式，行为与批次 B 完全一致）。
static inline bool lx64_per_proc_mm64() {
    return lx64_have_proc64() && proc64_current_pid64() > 0;
}
// ==================== syscall 指令路径的跨模块变量 ====================
// ==================== syscall 指令路径的跨模块变量 ====================
// ★ syscall 指令入口**专用内核栈**（16KiB，静态 .bss，不进镜像）。
//   为什么不用 TSS.rsp0：TSS.rsp0 是"ring3 -> ring0 的中断/异常"切栈用的栈顶，中断帧压在
//   [rsp0-0xD0, rsp0)。SYSCALL 不换栈，入口若也用同一个 rsp0，两者就会**共用同一段内存**
//   ——中断帧与 syscall 帧的 rip/cs/rflags/rsp/ss 槽地址完全重合，任何时序重叠都会让后写的
//   帧覆盖先写的那个（rip/cs 槽首当其冲）。专用栈把这条耦合彻底断开：
//   SYSCALL 入口 -> 分发（全程 IF=0，不可能嵌套）-> sysret；TSS.rsp0 只留给中断。
//   （代价：多 16KiB .bss；好处：syscall 路径和调度/中断路径再无共享内存。）
static uint8_t g_syscall64_stack64[16 * 1024] __attribute__((aligned(16)));
// 内核栈顶（入口汇编 mov rsp, [g_syscall64_kstack64] 用）。
// ★ 批次 C：它是**每任务一份**的（有调度器时由 task64.cpp 的 task_apply_ctx64 在切换时更新；
//   任务 0 / 没有调度器时保持初值 = 下面那块静态专用栈顶）。
extern "C" uint64_t g_syscall64_kstack64 =
    (uint64_t)(uintptr_t)(g_syscall64_stack64 + sizeof(g_syscall64_stack64));
// 静态专用栈顶（任务 0 / 没有调度器时用）：task64.cpp 与 usermode64.cpp 都靠它兜底。
// 为什么保留它而不是彻底删掉这块 .bss：安装介质内核不链接 task64.cpp（没有任务表），
// 那里的 syscall 指令路径仍然需要一个确定的切栈目标。
uint64_t syscall64_static_kstack_top64() {
    return (uint64_t)(uintptr_t)(g_syscall64_stack64 + sizeof(g_syscall64_stack64));
}
// 1 = 本帧已走 exit，入口别 sysret（见 syscall_entry64.asm 的出口 B）
extern "C" uint64_t g_syscall64_exit_to_kernel64 = 0;

// ==================== 打点 ====================
// ★ v0.10.2（帧预算）：热路径 trace 预算。**为什么**：本项目的日志出口是 COM1，
//   每个 outb 都是一次 VM exit（QEMU TCG 实测 ≈1.4 ms/行）。一次窗口拖动里
//   **每个鼠标事件**要打 11 行（syscall trace 5 + [WL64] route 4 + [WM] 2），
//   合成器实测 175 ms/帧里约 170 ms 花在打点上 —— 它被自己的日志锁在 ~6 fps。
//   口径不变：每个号的前 SYSCALL64_LOG_NR_MAX64 条**照旧原文全打**（验收要 grep
//   的证据行仍然出现在同一个位置、同一个格式），之后每 POOL 条打一条。
static const uint32_t SYSCALL64_LOG_NR_N64    = 1088u;   // 自有 ABI 号段到 1038，留余量
static const uint32_t SYSCALL64_LOG_NR_MAX64  = 256u;
static const uint32_t SYSCALL64_LOG_NR_POOL64 = 8192u;
static uint16_t g_sc64_nr_logged64[SYSCALL64_LOG_NR_N64];

static bool syscall64_trace_budget64(uint64_t nr) {
    if (nr >= (uint64_t)SYSCALL64_LOG_NR_N64) return true;      // 表外的号：照旧逐条
    const uint32_t n = g_sc64_nr_logged64[nr];
    if (g_sc64_nr_logged64[nr] != 0xFFFFu) g_sc64_nr_logged64[nr] = (uint16_t)(n + 1u);
    if (n < SYSCALL64_LOG_NR_MAX64) return true;
    return ((n - SYSCALL64_LOG_NR_MAX64) % SYSCALL64_LOG_NR_POOL64) == 0;
}

static void syscall64_log64(uint64_t nr, uint64_t rdi, uint64_t rsi, uint64_t rdx, int64_t ret) {
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] nr=");
    dbg64_dec(nr);
    dbg64_str(" rdi=");
    dbg64_hex64(rdi);
    dbg64_str(" rsi=");
    dbg64_hex64(rsi);
    dbg64_str(" rdx=");
    dbg64_hex64(rdx);
    dbg64_str(" ret=");
    dbg64_hex64((uint64_t)ret);
    dbg64_nl();
    dbg64_line_end64();
}

// syscall 指令路径的打点：格式与上面不同（多一个 insn 标记），自动验收靠它区分两条路径。

// ★ v0.9.34：私有号 1029..1035（ring3 驱动框架的 register/beat/kick/dma/copy/status/route）
//   是**服务每拍都要调**的控制面调用。逐条打 trace 会把串口撑爆（实测 40 ms 心跳 ->
//   约 25 行/秒、单次运行 1 MB 串口）；它们是框架内部心跳，不是"用户态看见了内核什么"，
//   所以**不进 trace**。Linux 真号与本框架之外的号一律照旧逐条打印。
static bool syscall64_trace_skip64(uint64_t nr) {
    return (nr >= 1029ull && nr <= 1036ull);      // ★ v0.9.40：+ WRITE(1036)
}
static void syscall64_log_insn64(uint64_t nr, uint64_t rdi, uint64_t rsi, uint64_t rdx, int64_t ret) {
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] insn nr=");
    dbg64_dec(nr);
    dbg64_str(" rdi=");
    dbg64_hex64(rdi);
    dbg64_str(" rsi=");
    dbg64_hex64(rsi);
    dbg64_str(" rdx=");
    dbg64_hex64(rdx);
    dbg64_str(" ret=");
    dbg64_hex64((uint64_t)ret);
    dbg64_nl();
    dbg64_line_end64();
}

static void syscall64_deny64(uint64_t nr, uint64_t arg) {
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] deny nr=");
    dbg64_dec(nr);
    dbg64_str(" arg=");
    dbg64_hex64(arg);
    dbg64_nl();
    dbg64_line_end64();
}

// 未实现的号：每个号只打一次（防刷屏），返回值仍然是 -ENOSYS。
static void syscall64_enosys_once64(uint64_t nr) {
    static uint8_t seen[512];
    if (nr < sizeof(seen)) {
        if (seen[nr]) return;
        seen[nr] = 1;
    }
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] enosys nr=");
    dbg64_dec(nr);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 屏幕输出（write 用）====================
// 串口走 dbg64_putc（同时写 debugcon），屏幕走 8x8 内置字体 + 局部提交。
// ★ v0.9.5：串口输出统一走"按行原子"的 syscall64_serial_linewise64()（实现在下面 lx64_console_out64
//   上方；这里先声明，因为 int 0x80 的 write 路径在它之前）。理由见那份实现的注释：逐字符裸写会被
//   抢占切成半行、再被内核日志劈开（实测 `… -j2 al[SHM64] …`）。
static void syscall64_serial_linewise64(const char* p, uint64_t len);
// ★ v0.12.0（SMAP）：write 的 bounce —— 定义在下面（fd 层那一段），这里先声明，int 0x80 路径要用。
static uint8_t g_lx_writebuf64[4096];
static void lx64_copy_from_user64(void* dst, uint64_t uva, uint64_t n);
// 只画一行（覆盖上一次的内容）：用户态日志很短，够证明"输出到了屏幕"。
// ★ v0.12.9：**屏幕镜像改成夹具开关，默认关**。
//   用户点名的“启动图片查看器时左上角弹出的黑底白字调试小窗”就是这里：
//   每个 ring3 的 write(1) 都会在 (8,8) 画一行白字黑底并 fb_flip_region
//   直接上屏，**绕过合成器**（所以只能等桌面下一次整体重绘才被盖掉）。
//   串口一字不改（所有验收都读串口）；要做“用户态输出到屏幕”取证时，
//   在卷里放 /etc/lxconsole.on 就能把旧行为原样打开。
static int g_lx_screen_echo = -1;      // -1 = 还没查过
static int lx_screen_echo64(void) {
    if (g_lx_screen_echo >= 0) return g_lx_screen_echo;
    char probe = 0;
    g_lx_screen_echo = (vfs64_read64("/etc/lxconsole.on", &probe, 1) > 0) ? 1 : 0;
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] screen echo=");
    dbg64_str(g_lx_screen_echo ? "on (/etc/lxconsole.on)" : "off (serial only)");
    dbg64_nl();
    dbg64_line_end64();
    return g_lx_screen_echo;
}
static void syscall64_screen_puts64(const char* s, uint64_t n) {
    if (!lx_screen_echo64()) return;                 // 默认不画屏幕（不再留调试小窗）
    if (fb_width() <= 0) return;                     // 还没建帧缓冲（理论上不会）
    static char line[100];
    uint32_t k = 0;
    for (uint64_t i = 0; i < n && k < sizeof(line) - 1; i++) {
        char c = s[i];
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        line[k++] = c;
    }
    if (k == 0) return;
    line[k] = 0;
    const int x = 8, y = 8;
    fb_draw_text(x, y, line, 0xFFFFFFFFu, 0xFF000000u, 1);   // 白字黑底
    fb_flip_region(x, y, (int)k * 8 + 2, 10);
}

// ==================== 入口 1）int 0x80：write(fd, buf, len) ====================
static int64_t syscall64_write64(uint64_t nr, uint64_t fd, uint64_t buf, uint64_t len) {
    // ★ v0.12.19：**fd 目标不再硬编成 stdout**。
    //   旧行为只有 `if (fd != 1) deny` —— 于是 ring3 往管道/文件写一定失败，
    //   "dup2 把 stdout 接到管道再读它" 这种最普通的做法在这台 OS 上根本不成立。
    //   实测（v0.12.19 商店第一跑）：runner 提交命令 100% 失败，日志是
    //     [STORE] runner pid=27 ... nonblock=0
    //     [STORE] FAILED stage=submit cmd=list        <- 写管道被这里 deny 掉
    //   新行为（判据是"这个 fd 到底是控制台还是别的"）：
    //     * fd == 1 且 fd 表里没有这个槽位（最常见：谁也没 open 过）  -> 老路径（串口 + 屏幕）
    //     * fd == 1 且槽位是 tty（显式 open 过 /dev/console）        -> 老路径
    //     * 其它（管道 / 文件 / 被 dup2 到 1 的管道）                -> 走 fd 表（fd64_write64）
    //   read(7)/close(8)/open(6) 本来就是走 fd 表的，这里只是把 write 补齐 ——
    //   与工程三（dpkg/apt 要抓子进程输出）同一条基础能力。
    if (len == 0 || len > SYSCALL64_WRITE_MAX) { syscall64_deny64(nr, len); return -1; }
    if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -1; }

    const int ifd = (int)fd;
    const int in_tab = (fd64_slot_used64 != 0) && fd64_slot_used64(ifd);
    const int to_console = (fd == 1) && (!in_tab || ((fd64_slot_is_tty64 != 0) && fd64_slot_is_tty64(ifd)));

    // ★ v0.12.0（SMAP）：先把用户缓冲拷进内核 bounce，两条路径都只碰内核内存。
    lx64_copy_from_user64(g_lx_writebuf64, buf, len);
    if (!to_console) {
        const int n = fd64_write64(ifd, g_lx_writebuf64, (int)len);
        if (n < 0) { syscall64_deny64(nr, fd); return -1; }
        return (int64_t)n;
    }
    const char* p = (const char*)g_lx_writebuf64;
    syscall64_serial_linewise64(p, len);                             // ★ v0.9.5：按行原子（原来逐字符裸写）
    syscall64_screen_puts64(p, len);
    return (int64_t)len;
}

// ==================== 入口 1）int 0x80：sleep_ms(ms) ====================
static int64_t syscall64_sleep64(uint32_t ms) {
    if (ms == 0) return 0;
    if (task_sleep_ms64) { task_sleep_ms64(ms); return 0; }
    // 没有调度器（安装程序内核）：退化为按 tick 忙等，别死自旋
    const uint64_t until = g_ticks64 + ms_to_ticks64(ms);
    uint64_t guard = 0;
    while (g_ticks64 < until && ++guard < 2000000000ULL) __asm__ volatile("hlt");
    return 0;
}

// ==================== A1：用户态绘图（fb_map 9 / fb_flip 10 / fb_present 11）====================
// 只走**自有 ABI（int 0x80）**：号 9/10/11 在 Linux 号段里是 mmap/mprotect/munmap，语义完全不同，
// 两条路径各用各的 switch（见 syscall64_dispatch64），绝不共号。接口/结构/错误码见 kernel/syscall64.h。
// 目标：内核只做"把后备缓冲映射给用户 + 把用户画好的区域提交上屏"，**绘制本身全在 ring3**。
static int64_t sc64_fb_pid64() {
    return (proc64_current_pid64 && lx64_have_proc64()) ? (int64_t)proc64_current_pid64() : -1;
}
// 带符号的十进制（越界 flip 的负坐标要如实打出来）
static void sc64_fb_dec64(int64_t v) {
    if (v < 0) { dbg64_str("-"); dbg64_dec((uint64_t)(-v)); }
    else       { dbg64_dec((uint64_t)v); }
}
// 打点：clip=ok（原样提交）/ clipped（见 sub= 的夹取后矩形）/ reject（不提交）
// ★ v0.10.2：每次 flip 一行 = 一次 VM exit 级开销（~1.4 ms）。合成器 60 fps 下
//   这就是最多 84 ms/s 的纯日志。前 64 条照旧全打（验收 grep 用），之后每 2048 条一条。
static uint32_t g_sc64_fb_flip_logged64 = 0;
static void sc64_fb_log_flip64(int64_t x, int64_t y, int64_t w, int64_t h, const char* clip,
                              int has_sub, int64_t sx, int64_t sy, int64_t sw, int64_t sh) {
    const uint32_t nn = g_sc64_fb_flip_logged64++;
    if (nn >= 16u && ((nn - 16u) % 2048u) != 0u) return;
    dbg64_line_begin64();
    dbg64_str("[FB64] flip pid=");
    sc64_fb_dec64(sc64_fb_pid64());
    dbg64_str(" x="); sc64_fb_dec64(x);
    dbg64_str(" y="); sc64_fb_dec64(y);
    dbg64_str(" w="); sc64_fb_dec64(w);
    dbg64_str(" h="); sc64_fb_dec64(h);
    dbg64_str(" clip="); dbg64_str(clip);
    if (has_sub) {
        dbg64_str(" sub=");
        sc64_fb_dec64(sx); dbg64_str(",");
        sc64_fb_dec64(sy); dbg64_str(",");
        sc64_fb_dec64(sw); dbg64_str(",");
        sc64_fb_dec64(sh);
    }
    dbg64_nl();
    dbg64_line_end64();
}

// ★ v0.10.2：fb_map 的 2 MiB 大页开关（默认 0）。见下面 fb_map 里的说明。
static const int FB64_HUGE_ENABLE = 0;

// fb_map(out_va**, out_info**)：把后备缓冲逐页映射进**当前地址空间**（用户可读写、不可执行）。
// 幂等：本地址空间里那个 VA 已经有映射 -> 直接复用（页表项写法相同，重写一遍无副作用，打点 re=1）。
static int64_t sc64_fb_map64(uint64_t out_va_uptr, uint64_t out_info_uptr) {
    const int64_t pid = sc64_fb_pid64();
    if (!user64_available64()) {                       // UEFI 固件页表：用户窗口建不起来，如实失败
        dbg64_line_begin64();
        dbg64_str("[FB64] map FAILED pid="); sc64_fb_dec64(pid);
        dbg64_str(" reason=user-window-unavailable err="); sc64_fb_dec64(SYSCALL64_FB_EPERM64);
        dbg64_nl(); dbg64_line_end64();
        return SYSCALL64_FB_EPERM64;
    }
    int bw = 0, bh = 0, bytes = 0;
    uint32_t* bb = fb_surface64(&bw, &bh);
    const uint64_t phys = fb_surface_phys64(&bytes);
    if (!bb || !phys || bw <= 0 || bh <= 0 || bytes <= 0) {
        dbg64_line_begin64();
        dbg64_str("[FB64] map FAILED pid="); sc64_fb_dec64(pid);
        dbg64_str(" reason=no-back-buffer/"); sc64_fb_dec64((int64_t)bw);
        dbg64_str("x"); sc64_fb_dec64((int64_t)bh);
        dbg64_str(" err="); sc64_fb_dec64(SYSCALL64_FB_ENODEV64);
        dbg64_nl(); dbg64_line_end64();
        return SYSCALL64_FB_ENODEV64;
    }
    // 出参指针必须先过用户窗口校验（ring0 直接写用户内存，越界就是踩内核）
    if (!user64_range_ok64(out_va_uptr, 8) ||
        !user64_range_ok64(out_info_uptr, (uint64_t)SYSCALL64_FB_INFO_SIZE64)) {
        syscall64_deny64(9, out_va_uptr);
        return SYSCALL64_FB_EFAULT64;
    }
    const uint64_t pages = ((uint64_t)bytes + PAGE_SIZE_64 - 1) / PAGE_SIZE_64;
    if (pages == 0 || pages > (USER64_FB_BYTES64 / PAGE_SIZE_64)) {
        return SYSCALL64_FB_ENOMEM64;                   // 后备缓冲比 FB 映射区还大：如实拒绝
    }
    const int re = user64_page_is_user_ok64(USER64_FB_VA64) ? 1 : 0;   // 幂等：已映射过？
    // ★ v0.10.2（帧预算）：后备缓冲按 **2 MiB 大页**映射（物理与 VA 都 2 MiB 对齐时）。
    //   合成器每帧都要写它，这是整条链路最热的一跳；4 KiB 页时实测 64 KiB 拷贝要 2 ms。
    //   尾部不足 2 MiB 的部分仍走 4 KiB 逐页（同一块里混两种页，是因为尾巴本来就不满一页）。
    uint64_t i = 0;
    // ★ v0.10.2（帧预算）：fb 的 2 MiB 大页映射**默认关闭**（发版口径）。
    //   为什么关：大页映射本身生效（`[FB64] map huge … blocks=1`），但 wm64_test ⑤/⑦ 出现像素回归
    //   （点击后开关区域读回 0x000000；交回时 erased=13672，而打开前是 erased=0）。
    //   本会话没能定位到机制；按纪律不带红判据发版。重新打开的前提：wm64_test 89/89。
    if (FB64_HUGE_ENABLE &&
        (phys & (PAGE_SIZE_2MB_64 - 1)) == 0 && (USER64_FB_VA64 & (PAGE_SIZE_2MB_64 - 1)) == 0) {
        const uint64_t PAGES2M = PAGE_SIZE_2MB_64 / PAGE_SIZE_64;      // 512
        const uint64_t nblk = pages / PAGES2M;
        for (uint64_t b = 0; b < nblk; b++) {
            if (!user64_map_phys_2mb64(USER64_FB_VA64 + b * PAGE_SIZE_2MB_64,
                                       phys + b * PAGE_SIZE_2MB_64,
                                       PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64)) {
                dbg64_line_begin64();
                dbg64_str("[FB64] map FAILED pid="); sc64_fb_dec64(pid);
                dbg64_str(" reason=huge map failed at block="); dbg64_dec(b);
                dbg64_str(" huge_blocks="); dbg64_dec(nblk);
                dbg64_nl(); dbg64_line_end64();
                break;                                                 // 退回逐页（下面接着映射）
            }
            i = (b + 1) * PAGES2M;
        }
        if (i) {
            dbg64_line_begin64();
            dbg64_str("[FB64] map huge pid="); sc64_fb_dec64(pid);
            dbg64_str(" blocks="); dbg64_dec(i / PAGES2M);
            dbg64_str(" va=0x"); dbg64_hex64(USER64_FB_VA64);
            dbg64_str(" pa=0x"); dbg64_hex64(phys);
            dbg64_nl(); dbg64_line_end64();
        }
    }
    for (; i < pages; i++) {
        // 同一批**物理页**（后备缓冲）挂到用户页表：写就是写后备缓冲，内核 fb_flip 负责上屏。
        if (!user64_map_phys_page64(USER64_FB_VA64 + i * PAGE_SIZE_64,
                                    phys + i * PAGE_SIZE_64,
                                    PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64)) {
            dbg64_line_begin64();
            dbg64_str("[FB64] map FAILED pid="); sc64_fb_dec64(pid);
            dbg64_str(" reason=map failed at page="); dbg64_dec(i);
            dbg64_str(" err="); sc64_fb_dec64(SYSCALL64_FB_ENOMEM64);
            dbg64_nl(); dbg64_line_end64();
            return SYSCALL64_FB_ENOMEM64;
        }
    }
    user64_paging_sync64();                             // 批量改完页表后投递一次（重载 CR3）
    const int u = user64_page_is_user_ok64(USER64_FB_VA64) ? 1 : 0;

    ISO64_STAC64();                                                    // ★ v0.12.0：两个出参都写用户页
    *(uint64_t*)(uintptr_t)out_va_uptr = USER64_FB_VA64;               // 出参 1：用户 VA
    Fb64Info info;                                                     // 出参 2：几何
    info.width  = (uint32_t)bw;
    info.height = (uint32_t)bh;
    info.pitch  = (uint32_t)(bw * 4);
    info.format = SYSCALL64_FB_FMT_XRGB8888;
    info.size   = (uint64_t)bytes;
    info.va     = USER64_FB_VA64;
    *(Fb64Info*)(uintptr_t)out_info_uptr = info;
    ISO64_CLAC64();

    dbg64_line_begin64();
    dbg64_str("[FB64] map pid="); sc64_fb_dec64(pid);
    dbg64_str(" va=0x"); dbg64_hex64(USER64_FB_VA64);
    dbg64_str(" pa=0x"); dbg64_hex64(phys);
    dbg64_str(" w=");    dbg64_dec((uint64_t)bw);
    dbg64_str(" h=");    dbg64_dec((uint64_t)bh);
    dbg64_str(" pitch="); dbg64_dec((uint64_t)(bw * 4));
    dbg64_str(" fmt=");  dbg64_dec(SYSCALL64_FB_FMT_XRGB8888);
    dbg64_str(" pages="); dbg64_dec(pages);
    dbg64_str(" re=");   dbg64_dec((uint64_t)re);
    dbg64_str(" u=");    dbg64_dec((uint64_t)u);
    dbg64_str(" bytes="); dbg64_dec((uint64_t)bytes);
    dbg64_nl();
    dbg64_line_end64();
    if (!u) return SYSCALL64_FB_ENOMEM64;               // 说好"用户可访问"：没做到就如实失败
    return 0;
}

// fb_flip(x, y, w, h)：把后备缓冲的矩形提交到屏幕。越界**夹取 or 拒绝**，绝不越界写、不崩。
static int64_t sc64_fb_flip64(uint64_t x, uint64_t y, uint64_t w, uint64_t h) {
    const int fw = fb_width(), fh = fb_height();
    if (fw <= 0 || fh <= 0 || !fb_surface64(nullptr, nullptr) || !fb_surface_phys64(nullptr)) {
        return SYSCALL64_FB_ENODEV64;                   // 还没有帧缓冲（理论上到不了这里）
    }
    const int64_t sx = (int64_t)x, sy = (int64_t)y, sw = (int64_t)w, sh = (int64_t)h;
    if (sw <= 0 || sh <= 0 ||
        sx >= (int64_t)fw || sy >= (int64_t)fh || sx + sw <= 0 || sy + sh <= 0) {
        sc64_fb_log_flip64(sx, sy, sw, sh, "reject", 0, 0, 0, 0, 0);   // 完全在外：拒绝并打点
        return SYSCALL64_FB_REJECT64;
    }
    int clamped = 0;
    int64_t cx = sx, cy = sy, cw = sw, ch = sh;
    if (cx < 0) { cw += cx; cx = 0; clamped = 1; }
    if (cy < 0) { ch += cy; cy = 0; clamped = 1; }
    if (cx + cw > (int64_t)fw) { cw = (int64_t)fw - cx; clamped = 1; }
    if (cy + ch > (int64_t)fh) { ch = (int64_t)fh - cy; clamped = 1; }
    if (cw <= 0 || ch <= 0) {
        sc64_fb_log_flip64(sx, sy, sw, sh, "reject", 0, 0, 0, 0, 0);
        return SYSCALL64_FB_REJECT64;
    }
    fb_user_flip64((int)cx, (int)cy, (int)cw, (int)ch);  // 用户自己的提交（不受内核绘制开关影响）
    sc64_fb_log_flip64(sx, sy, sw, sh, clamped ? "clamped" : "ok", clamped, cx, cy, cw, ch);
    return SYSCALL64_FB_FLIPPED64;
}

// fb_present()：整屏提交（缩放模式下走整帧最近邻放大路径）。
static int64_t sc64_fb_present64() {
    const int fw = fb_width(), fh = fb_height();
    if (fw <= 0 || fh <= 0 || !fb_surface64(nullptr, nullptr)) return SYSCALL64_FB_ENODEV64;
    fb_user_flip64(0, 0, fw, fh);
    dbg64_line_begin64();
    dbg64_str("[FB64] present pid="); sc64_fb_dec64(sc64_fb_pid64());
    dbg64_str(" w="); dbg64_dec((uint64_t)fw);
    dbg64_str(" h="); dbg64_dec((uint64_t)fh);
    dbg64_str(" zoom="); dbg64_dec((uint64_t)fb_get_zoom());
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================================================================================
// 入口 2）syscall 指令：Linux x86_64 号段（映射表见文件头）
// ==================================================================================

static void lx64_wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
// ★ A4-5：读 32 位（TCSETS 解析用户给的 struct termios；调用方已过 user64_range_ok64）
static uint32_t lx64_rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void lx64_wr64(uint8_t* p, uint64_t v) {
    lx64_wr32(p, (uint32_t)v);
    lx64_wr32(p + 4, (uint32_t)(v >> 32));
}
// 拷到用户态（调用方保证已过 user64_range_ok64）
// 从用户态拷进内核 bounce（★ v0.12.0：SMAP 窗口只包住拷贝，之后的处理全在内核内存上）。
static void lx64_copy_from_user64(void* dst, uint64_t uva, uint64_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)(uintptr_t)uva;
    ISO64_STAC64();
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
    ISO64_CLAC64();
}
// ★ v0.12.0：SMAP —— 往用户页写必须开窗（AC=1）。窗口只包住这次拷贝，不包调用方。
static void lx64_copy_to_user64(uint64_t uva, const void* src, uint64_t n) {
    const uint8_t* s = (const uint8_t*)src;
    ISO64_STAC64();
    uint8_t* d = (uint8_t*)(uintptr_t)uva;
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
    ISO64_CLAC64();
}
// 从用户态拷一个 NUL 结尾的短字符串（逐字节校验：一旦跨出已映射的用户页立刻拒绝）。
// 返回 0 = 成功（out 已 NUL 结尾）；-1 = 越界 / 超长 / 没有 NUL。
static int lx64_user_str64(uint64_t uva, char* out, uint32_t cap) {
    if (cap == 0) return -1;
    for (uint32_t i = 0; i + 1u < cap; i++) {
        if (!user64_range_ok64(uva + i, 1)) return -1;
        ISO64_STAC64();                                  // ★ v0.12.0：只开这一个字节的窗
        const char c = *(const char*)(uintptr_t)(uva + i);
        ISO64_CLAC64();
        out[i] = c;
        if (c == 0) return 0;
    }
    out[cap - 1u] = 0;
    return -1;
}

// ---- fd 表：交给 kernel/fd64.cpp 的 FD 层（32 项；路径单层、单文件 <= 67584 B）----
// 本轮把这里原来那份"只读、缓存前 512B、只有 4 项"的内联小表整个删掉：
//   * open/read/close/lseek/fstat/dup/fsync 全部转调 fd64_*；
//   * 终端文件命令与 ring3 系统调用因此看到**同一张表**（如实边界见 fd64.h）；
//   * 读不到 offset 原语的限制由 fd64 内部处理（它读整文件到自己的缓冲再切片）。
// ★ 本批：路径缓冲 32 -> 128（= VFS64_PATH_MAX）。老值 32 让**所有 ≥31 字符的路径**在 execve 上
//   直接 `[SYSCALL] deny nr=59` + EFAULT（实测：/lxcorpus/dynhello-with-a-long-name.elf = 38 字符）。
//   同一个常量下面还有 readlink 等旧调用点，一起放宽（它们本来也按 VFS64_PATH_MAX 设计）。
static const uint32_t LX64_PATH_MAX = 128;
// ★ A4-2a：路径解析缓冲 —— 相对路径要拼上 cwd，最长 = VFS64_PATH_MAX(128)。
static const uint32_t LX64_PATHR_MAX = 128;
static const uint32_t LX64_READ_MAX = 4096;     // 单次 read 上限（fd64 内部读整文件，这里只限制拷贝量）
// 为什么放在系统调用层：VFS 层没有"当前目录"（见 vfs64.h），POSIX 的 cwd 是**进程属性**
// （kernel/proc64.cpp 的 Proc64::cwd）。这里只做"拼前缀"；'.' / '..' / 多级路径交给 vfs64 解析。
// 返回 0 = out 已填（绝对路径）；-LX64_EFAULT = 用户指针读不了；-LX64_EINVAL = 太长/非法。
static int lx64_resolve_path64(uint64_t path_va, char* out, uint32_t cap) {
    if (lx64_user_str64(path_va, out, cap) != 0) return -LX64_EFAULT;
    if (out[0] == '/') return 0;                             // 已经是绝对路径
    char cwd[PROC64_CWD_MAX];
    int have = 0;
    if (lx64_have_proc64() && proc64_cwd64) have = proc64_cwd64(cwd, (uint32_t)sizeof(cwd));
    if (!have || cwd[0] != '/') { cwd[0] = '/'; cwd[1] = 0; }   // 没有进程上下文 = 根
    char buf[LX64_PATHR_MAX];
    uint32_t n = 0;
    for (uint32_t i = 0; cwd[i] && n + 2u < (uint32_t)sizeof(buf); i++) buf[n++] = cwd[i];
    if (n == 0 || buf[n - 1] != '/') buf[n++] = '/';
    for (uint32_t i = 0; out[i] && n + 1u < (uint32_t)sizeof(buf); i++) buf[n++] = out[i];
    if (n == 0 || n + 1u > cap) return -LX64_EINVAL;
    for (uint32_t i = 0; i <= n; i++) out[i] = buf[i];
    return 0;
}
// ring3 read 的内核 bounce（syscall 路径全程 IF=0：单 CPU 上不会被别的任务穿插）
static uint8_t g_lx_readbuf64[LX64_READ_MAX];
// （g_lx_writebuf64 的定义在上面的 forward 声明处：int 0x80 的 write 也要用同一个 bounce）
// ★ A4-2a：控制台输出 = 串口（总是）+ 屏幕（fd 1 才画；fd 2 = 只串口，与旧行为一致）。
//   fd64 的"控制台 tty"对象通过下面的 extern "C" 钩子复用同一份实现（弱符号，见 fd64.cpp）。
// ★ v0.9.5 真缺陷修复（make64_test 的 `-j2` 断言抓到）：客人的 stdout 原来是**逐字符**直接
//   `dbg64_putc`，既不取行锁、也挡不住抢占 —— 任务可能在一条输出行的**中间**被 PIT 切走、
//   内核顺手打一条日志，串口上就成了"半行 + 内核行 + 半行"。实测截下来长这样：
//     `… -j2 al[SHM64] inherit pid=37 from=24 held=0 refs_plus=1`
//   （本应是 `run: /bin/make -C /make-demo -j2 all`，`al` 与 `l` 被劈开）。
//   修法：**按行发** —— 每行 `dbg64_line_begin64()`（= cli + 行锁）-> 写这一行 -> 放锁。
//   关中断窗口被压到"一行"（通常 < 200 字符 ≈ 1 ms），比"整次 write 都关中断"安全得多；
//   这也是项目里既有的"行原子"约定（见 kernel/debug64.h 顶部说明）。
static void syscall64_serial_linewise64(const char* p, uint64_t len) {
    uint64_t i = 0;
    while (i < len) {
        uint64_t j = i;
        while (j < len && p[j] != '\n') j++;
        const bool has_nl = (j < len);
        dbg64_line_begin64();
        for (uint64_t k = i; k < j; k++) dbg64_putc(p[k]);
        if (has_nl) dbg64_putc('\n');
        dbg64_line_end64();
        i = has_nl ? (j + 1u) : j;
    }
}
// ★ A4-2a：控制台输出 = 串口（总是）+ 屏幕（fd 1 才画；fd 2 = 只串口，与旧行为一致）。
//   fd64 的"控制台 tty"对象通过下面的 extern "C" 钩子复用同一份实现（弱符号，见 fd64.cpp）。
static void lx64_console_out64(const char* p, uint64_t len, bool screen) {
    syscall64_serial_linewise64(p, len);      // ★ v0.9.5：按行原子（见上）
    // ★ v0.12.9：屏幕镜像受 /etc/lxconsole.on 控制（默认关）—— 见 syscall64_screen_puts64 的说明
    if (screen && lx_screen_echo64()) syscall64_screen_puts64(p, len);
}
extern "C" void syscall64_console_write64(const char* buf, int len) {
    if (buf && len > 0) lx64_console_out64(buf, (uint64_t)len, true);
}
// ---- 0）read ----（★ A4-2a：fd 0..2 的槽**空** = 虚拟标准流（stdin 立刻 EOF）；
//   槽被 dup2 绑了对象（文件 / pipe / tty）-> 与 fd >= 3 完全同一条 FD 层路径）----
// ==================== ★ v0.4.7：getdents64(217) + 最小 /proc ====================
// 用户点名："Linux 的 getdents(217) 尚未实现，虚拟文件系统 /proc 也未提供，这会阻碍直接移植
// Linux 工具链或运行现有开源软件"。这里把这两块补成**能用的最小闭环**，边界如实写在下面。

// ---- 1) getdents64 ----
// 布局按 x86_64 Linux：linux_dirent64 { u64 d_ino; s64 d_off; u16 d_reclen; u8 d_type; char d_name[]; }
// d_type：4 = DT_DIR、8 = DT_REG（Linux 取值）。
// ★ 边界（如实）：底层 fd64_readdir64 是**单向游标**，所以"缓冲区装不下的那一条"必须留到下次 ——
//   这里做了**单条回退槽**（按 pid+fd 归属）。标准工具（ls/cp/find）都用 32KB 缓冲，实际不会触发；
//   但语义是对的（不会静默丢条目）。
struct Lx64DirPend { int used; int pid; int fd; uint32_t type; uint32_t size; char name[64]; };
static Lx64DirPend g_dir_pend;

static int64_t lx64_getdents64(int fd, void* buf, uint64_t count) {
    // ★ v0.12.0（SMAP）：这个函数**直接在用户缓冲里拼 dirent**，所以整函数都在用户访存里。
    //   作用域守卫：任何 return 路径都会 CLAC（窗口 = 一次 getdents，里面只有 fd64 的内存操作）。
    Iso64UserAccess64 ua;
    if (!buf) return -LX64_EFAULT;
    if (count < 32) return -LX64_EINVAL;
    if (fd < 3) return -LX64_EBADF;
    const int pid = proc64_current_pid64 ? proc64_current_pid64() : 0;
    uint8_t* out = (uint8_t*)buf;
    uint64_t used = 0;
    for (;;) {
        char nm[64];
        uint32_t ty = 0, sz = 0;
        int rc;
        if (g_dir_pend.used && g_dir_pend.pid == pid && g_dir_pend.fd == fd) {
            int i = 0;
            while (i < (int)sizeof(nm) - 1 && g_dir_pend.name[i]) { nm[i] = g_dir_pend.name[i]; i++; }
            nm[i] = 0;
            ty = g_dir_pend.type; sz = g_dir_pend.size;
            g_dir_pend.used = 0;
            rc = 1;
        } else {
            rc = fd64_readdir64(fd, nm, (int)sizeof(nm), &ty, &sz);
        }
        if (rc < 0) { if (used) break; return rc; }
        if (rc == 0) break;                                    // 枚举结束
        int nl = 0;
        while (nm[nl] && nl < (int)sizeof(nm) - 1) nl++;
        uint16_t reclen = (uint16_t)((19 + nl + 1 + 7) & ~7u);
        if (used + reclen > count) {                            // 装不下：留到下次（不丢）
            g_dir_pend.used = 1; g_dir_pend.pid = pid; g_dir_pend.fd = fd;
            g_dir_pend.type = ty; g_dir_pend.size = sz;
            int i = 0;
            while (i < (int)sizeof(g_dir_pend.name) - 1 && nm[i]) { g_dir_pend.name[i] = nm[i]; i++; }
            g_dir_pend.name[i] = 0;
            break;
        }
        uint8_t* e = out + used;
        *(uint64_t*)(e + 0) = (uint64_t)(used + 1);            // d_ino
        *(int64_t*)(e + 8)  = (int64_t)(used + reclen);         // d_off
        *(uint16_t*)(e + 16) = reclen;
        e[18] = (uint8_t)((ty == 1) ? 4 : 8);
        for (int i = 0; i < nl; i++) e[19 + i] = (uint8_t)nm[i];
        e[19 + nl] = 0;
        for (int i = 19 + nl + 1; i < reclen; i++) e[i] = 0;     // 尾部清零（不泄露内核数据）
        used += reclen;
    }
    return (int64_t)used;
}

// ---- 2) 最小 /proc ----
// 为什么用"保留 fd 号段"而不是造一个真文件系统：内核体积与改动面（这一版内核已接近预算上限）。
// 对用户态的语义等价（open 得 fd、read 出内容、close 释放），且**不与真 fd 冲突**（fd64 表远小于 900）。
// 提供：/proc/version、/proc/self/status、/proc/self/cmdline、/proc/self/exe。
// ★ 边界（如实）：没有 /proc/<pid>/…（只认 self）、没有 /proc/cpuinfo、没有可写的 /proc/sys。
#define LX64_PROC_FD_BASE 900
#define LX64_PROC_SLOTS   8
#define LX64_PROC_MAX     512
struct Lx64ProcFile { int used; int fd; char name[24]; uint32_t len, pos; char data[LX64_PROC_MAX]; };
static Lx64ProcFile g_proc_file[LX64_PROC_SLOTS];

static int lx64_proc_is64(const char* p) {
    if (!p) return 0;
    return p[0] == '/' && p[1] == 'p' && p[2] == 'r' && p[3] == 'o' && p[4] == 'c' && p[5] == '/';
}
static Lx64ProcFile* lx64_proc_lookup64(int fd) {
    if (fd < LX64_PROC_FD_BASE || fd >= LX64_PROC_FD_BASE + LX64_PROC_SLOTS) return nullptr;
    Lx64ProcFile* f = &g_proc_file[fd - LX64_PROC_FD_BASE];
    return f->used ? f : nullptr;
}
static void lx64_proc_fill64(Lx64ProcFile* f, const char* src) {
    f->pos = 0;
    f->len = 0;
    while (src[f->len] && f->len < LX64_PROC_MAX - 1) { f->data[f->len] = src[f->len]; f->len++; }
    f->data[f->len] = 0;
}
static void lx64_proc_u64(char* out, uint64_t v) {
    char t[24];
    int n = 0;
    if (!v) t[n++] = '0';
    while (v && n < (int)sizeof(t)) { t[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    int i = 0;
    while (n > 0) out[i++] = t[--n];
    out[i] = 0;
}
static int lx64_proc_streq64(const char* a, const char* b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}
// ★ v0.9.29：/proc/mounts —— 合成一张**真**的挂载表（Linux 格式 `设备 挂载点 类型 选项 dump pass`）。
// 为什么必须做（实测缺陷，证据见 tests/statfs64_test.py 的串口日志）：busybox 的 `df`（以及 `mount`）
//   不是问内核要卷列表，而是**先读 /proc/mounts**，再对每条挂载点调 statvfs -> statfs(137)。
//   本内核的 /proc 是合成层，原来只认 version / self/status / self/cmdline / self/exe 四条，其它
//   /proc/<name> 一律直接回 -ENOENT —— 于是连**盘上放着的** /proc/mounts 也被挡死：实测
//   `df: /proc/mounts: No such file or directory`，statfs(137) 虽然实现了却永远等不到调用者。
// 口径（全部既有、只读，不编数字）：
//   * 设备名 = /dev/sd<盘字母><分区项号>：disk 0/1/2 -> a/b/c；part = MBR 分区项号 1..4；
//     part=0（整盘、没有分区表）时不带数字（与 Linux 的 sdX 一致）。
//   * 类型 = vimtufs2 / vfat（FAT32/FAT16 在 Linux 上就是 vfat 驱动名）。
//   * 选项 = ro（只读卷）/ rw。
//   * 挂载点 = "/"：本内核的命名空间里**只有当前卷**真的挂在 /（其它盘符靠
//     drive64_activate_letter64 切换，不是挂载点）。不给别的卷编造 /mnt/d 之类不存在的目录 ——
//     df 会对每条挂载点 stat，编出来的路径只会得到 ENOENT 垃圾行。
//   * dump/pass = 0 0（Linux 惯用值）。
// 边界（如实）：没有 /proc/self/mountinfo（busybox df 不读它）；没有真正的挂载树，所以只有一行。
static int lx64_proc_put64(char* t, int i, int cap, const char* s) {
    while (*s && i < cap - 1) t[i++] = *s++;
    if (i < cap) t[i] = 0;
    return i;
}
static int lx64_proc_putu64(char* t, int i, int cap, uint64_t v) {
    char num[24];
    lx64_proc_u64(num, v);
    return lx64_proc_put64(t, i, cap, num);
}
// 系统卷（system=true 且可浏览）；没有就退到第一块可浏览的卷（两趟扫描，语义清楚）。
static int lx64_proc_root_drive64(DriveInfo64* out) {
    const int n = drive64_count64();
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            DriveInfo64 d;
            if (drive64_info64(i, &d) != 0) continue;
            if (!d.present || !d.browsable) continue;
            if (pass == 0 && !d.system) continue;
            if (out) *out = d;
            return 1;
        }
    }
    return 0;
}
static int lx64_proc_mounts64(char* t, int cap) {
    if (!t || cap < 8) return 0;
    t[0] = 0;
    if (drive64_count64() == 0) (void)drive64_scan64();
    DriveInfo64 d;
    if (!lx64_proc_root_drive64(&d)) return 0;                  // 没有可浏览的卷：空表（如实）
    int i = 0;
    i = lx64_proc_put64(t, i, cap, "/dev/sd");
    {
        char dl[2];
        dl[0] = (char)('a' + (d.disk & 0x1F));
        dl[1] = 0;
        i = lx64_proc_put64(t, i, cap, dl);
    }
    if (d.part > 0) i = lx64_proc_putu64(t, i, cap, (uint64_t)d.part);
    i = lx64_proc_put64(t, i, cap, " / ");
    i = lx64_proc_put64(t, i, cap, (d.fskind == DRV64_FS_FAT32 || d.fskind == DRV64_FS_FAT12_16)
                                       ? "vfat" : "vimtufs2");
    i = lx64_proc_put64(t, i, cap, d.readonly ? " ro 0 0\n" : " rw 0 0\n");
    return i;
}
// ★ v0.9.30：/proc/vimtu/* 的三个渲染函数（定义在文件后部的 ring-3 入口小节；proc 层在它前面）。
static int lx64_vmtu_features64(char* t, uint32_t cap);
static int lx64_vmtu_journal64(char* t, uint32_t cap);
static int lx64_vmtu_snaps64(char* t, uint32_t cap);
// ★ 第二十二批：/proc/vimtu/proc<slot> 的**前缀**匹配 —— 合成层只做等值比较，
//   逐槽文件（单文件 512 B 装不下 128 行）必须在这里自己把下标解析出来。
//   返回 0..4095 = 槽位；-1 = 不是这个名字 / 尾巴不是纯数字 / 越界。
static int lx64_proc_slot_index64(const char* nm) {
    const char* p = "vimtu/proc";
    int i = 0;
    for (; p[i]; i++) if (nm[i] != p[i]) return -1;
    const char* d = nm + i;
    if (!d[0]) return -1;
    int v = 0;
    for (int k = 0; d[k]; k++) {
        if (d[k] < '0' || d[k] > '9') return -1;
        v = v * 10 + (d[k] - '0');
        if (v > 4095) return -1;
    }
    return v;
}
// ★ 第四十七批：/proc/vimtu/{disp<i>,pci<i>,mod<i>} 的**前缀 + 十进制下标**匹配（同 proc<slot> 先例）。
//   返回 0..4095 = 行下标；-1 = 不是这个名字 / 尾巴不是纯数字 / 越界。
static int lx64_proc_fam_index64(const char* nm, const char* pfx) {
    if (!nm || !pfx) return -1;
    int i = 0;
    for (; pfx[i]; i++) if (nm[i] != pfx[i]) return -1;
    const char* d = nm + i;
    if (!d[0]) return -1;
    int v = 0;
    for (int k = 0; d[k]; k++) {
        if (d[k] < '0' || d[k] > '9') return -1;
        v = v * 10 + (d[k] - '0');
        if (v > 4095) return -1;
    }
    return v;
}
static int64_t lx64_proc_open64(const char* path, int flags) {
    if (!lx64_proc_is64(path)) return -9999;                    // 不是 /proc：交回原路径
    if (flags & (0x1 | 0x40 | 0x200 | 0x400)) return -13;       // 只读：O_WRONLY/O_CREAT/O_TRUNC -> EACCES
    const char* rel = path + 6;
    int slot = -1;
    for (int i = 0; i < LX64_PROC_SLOTS; i++) { if (!g_proc_file[i].used) { slot = i; break; } }
    if (slot < 0) return -24;                                   // EMFILE
    Lx64ProcFile* f = &g_proc_file[slot];
    f->used = 1;
    f->fd = LX64_PROC_FD_BASE + slot;
    int k = 0;
    while (rel[k] && k < (int)sizeof(f->name) - 1) { f->name[k] = rel[k]; k++; }
    f->name[k] = 0;
    if (lx64_proc_streq64(f->name, "version")) {
        char t[96];
        int i = 0;
        const char* w = "VimtuOS ";
        while (*w && i < 80) t[i++] = *w++;
        const char* v = VIMTUOS_VERSION_STR;
        while (*v && i < 88) t[i++] = *v++;
        const char* tail = " x86_64 (VimtuOS kernel; /proc is synthetic)";
        while (*tail && i < 95) t[i++] = *tail++;
        t[i] = 0;
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "self/status")) {
        char t[LX64_PROC_MAX];
        char num[24];
        int i = 0;
        const char* p1 = "Name:\tvimtu\nPid:\t";
        while (*p1 && i < 400) t[i++] = *p1++;
        lx64_proc_u64(num, (uint64_t)(proc64_current_pid64 ? proc64_current_pid64() : 0));
        for (int j = 0; num[j] && i < 440; j++) t[i++] = num[j];
        const char* p2 = "\nPPid:\t";
        while (*p2 && i < 460) t[i++] = *p2++;
        lx64_proc_u64(num, (uint64_t)(proc64_current_ppid64 ? proc64_current_ppid64() : 0));
        for (int j = 0; num[j] && i < 480; j++) t[i++] = num[j];
        const char* p3 = "\nState:\tR\nUid:\t1000\t1000\t1000\t1000\nGid:\t1000\t1000\t1000\t1000\n";
        while (*p3 && i < LX64_PROC_MAX - 2) t[i++] = *p3++;
        t[i] = 0;
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "self/cmdline")) {
        char exe[96];
        exe[0] = 0;
        if (proc64_exe_path64) (void)proc64_exe_path64(exe, (uint32_t)sizeof(exe));
        if (!exe[0]) { exe[0] = '/'; exe[1] = 0; }
        f->pos = 0;
        f->len = 0;
        int i = 0;
        while (exe[i] && i < 250) { f->data[i] = exe[i]; i++; }
        f->data[i++] = 0;                                       // cmdline 以 NUL 分隔
        f->len = (uint32_t)i;
        f->data[i] = 0;
    } else if (lx64_proc_streq64(f->name, "self/exe")) {
        char exe[96];
        exe[0] = 0;
        if (proc64_exe_path64) (void)proc64_exe_path64(exe, (uint32_t)sizeof(exe));
        lx64_proc_fill64(f, exe[0] ? exe : "/");
    } else if (lx64_proc_streq64(f->name, "mounts") ||
               lx64_proc_streq64(f->name, "self/mounts")) {
        char t[LX64_PROC_MAX];
        lx64_proc_mounts64(t, (int)sizeof(t));
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "vimtu/features")) {
        char t[LX64_PROC_MAX];
        if (lx64_vmtu_features64(t, (uint32_t)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "vimtu/journal")) {
        char t[LX64_PROC_MAX];
        if (lx64_vmtu_journal64(t, (uint32_t)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "vimtu/snapshots")) {
        char t[LX64_PROC_MAX];
        if (lx64_vmtu_snaps64(t, (uint32_t)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    } else if (lx64_proc_streq64(f->name, "vimtu/quota")) {
        char t[LX64_PROC_MAX];
        if (vfs64_quota_dump64(t, (uint32_t)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#ifndef VIMTU_INSTALLER_MEDIA
    else if (lx64_proc_streq64(f->name, "vimtu/drivers")) {
        // ★ v0.9.33：ring3 驱动框架的状态表（只读合成文件）。
        //   为什么放 /proc 而不是加 syscall：ring3 的看门狗进程（/usr/bin/drvwatch）与
        //   任何人用 `cat /proc/vimtu/drivers` 都要能看到"服务在不在、重启过几次、
        //   零拷贝搬了多少字节" —— 一条 open/read 就够，零 ABI 成本。
        char t[LX64_PROC_MAX];
        if (r3drv64_render64(t, (uint32_t)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
#ifndef VIMTU_INSTALLER_MEDIA
    // ★ 第二十二批：taskmgr 的 4 组**只读**前置合成文件（渲染器在 kernel/vimtufiles64.cpp）。
    //   为什么逐槽一文件：单文件 LX64_PROC_MAX = 512 B 装不下 128 行；而名字必须是**固定可拼**的
    //   （本合成层没有目录枚举、没有 /proc/<pid> 通配 —— 这条事实别删）。
    //   为什么不再加 syscall：taskmgr 只需要 open/read 就够，零 ABI 成本，也不碰任何写路径。
    else if (lx64_proc_streq64(f->name, "vimtu/tasks")) {
        char t[LX64_PROC_MAX];
        if (vimtu_tasks64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/meminfo")) {
        char t[LX64_PROC_MAX];
        if (vimtu_meminfo64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/sysinfo")) {
        char t[LX64_PROC_MAX];
        if (vimtu_sysinfo64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#if TERM_PROC64_CHANNEL
    // ★ 第四十五批：/proc/vimtu/{hw,display,audio,state} 只读合成面第一刀（零新 ABI 号；开关 kernel/termproc64.h）
    else if (lx64_proc_streq64(f->name, "vimtu/hw")) {
        char t[LX64_PROC_MAX];
        if (vimtu_hw64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/display")) {
        char t[LX64_PROC_MAX];
        if (vimtu_display64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/audio")) {
        char t[LX64_PROC_MAX];
        if (vimtu_audio64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/state")) {
        char t[LX64_PROC_MAX];
        if (vimtu_state64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
#if TERM_PROC64_CHANNEL2
    // ★ 第四十六批：/proc/vimtu/{session,update,preload,store,users,syslog,dmesg} 只读合成面第二刀（零新 ABI 号；开关 kernel/termproc2.h）
    else if (lx64_proc_streq64(f->name, "vimtu/session")) {
        char t[LX64_PROC_MAX];
        if (vimtu_session64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/update")) {
        char t[LX64_PROC_MAX];
        if (vimtu_update64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/preload")) {
        char t[LX64_PROC_MAX];
        if (vimtu_preload64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/store")) {
        char t[LX64_PROC_MAX];
        if (vimtu_store64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/users")) {
        char t[LX64_PROC_MAX];
        if (vimtu_users64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/syslog")) {
        char t[LX64_PROC_MAX];
        if (vimtu_syslog64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_streq64(f->name, "vimtu/dmesg")) {
        char t[LX64_PROC_MAX];
        if (vimtu_dmesg64(t, (unsigned)sizeof(t)) < 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
#if TERM_PROC64_CHANNEL3
    // ★ 第四十七批：/proc/vimtu/{disp<i>,pci<i>,mod<i>} 只读合成面第三刀（逐行族一；零新 ABI 号；开关 kernel/termproc3.h）
    else if (lx64_proc_fam_index64(f->name, "vimtu/disp") >= 0) {
        char t[LX64_PROC_MAX];
        if (vimtu_disp64(lx64_proc_fam_index64(f->name, "vimtu/disp"), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_fam_index64(f->name, "vimtu/pci") >= 0) {
        char t[LX64_PROC_MAX];
        if (vimtu_pci64(lx64_proc_fam_index64(f->name, "vimtu/pci"), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_fam_index64(f->name, "vimtu/mod") >= 0) {
        char t[LX64_PROC_MAX];
        if (vimtu_mod64(lx64_proc_fam_index64(f->name, "vimtu/mod"), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
#if TERM_PROC64_CHANNEL4
    // ★ 第四十八批：/proc/vimtu/{syslog<i>,dmesg<i>} 只读合成面第四刀 / 收束刀（逐行族二；零新 ABI 号；开关 kernel/termproc4.h）
    else if (lx64_proc_fam_index64(f->name, "vimtu/syslog") >= 0) {
        char t[LX64_PROC_MAX];
        if (vimtu_syslogline64(lx64_proc_fam_index64(f->name, "vimtu/syslog"), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
    else if (lx64_proc_fam_index64(f->name, "vimtu/dmesg") >= 0) {
        char t[LX64_PROC_MAX];
        if (vimtu_dmesgline64(lx64_proc_fam_index64(f->name, "vimtu/dmesg"), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
    else if (lx64_proc_slot_index64(f->name) >= 0) {
        char t[LX64_PROC_MAX];
        // 空槽：渲染器返回 0 且不写内容 -> 0 字节文件（应用侧据此跳行，不当错误）
        if (vimtu_procslot64(lx64_proc_slot_index64(f->name), t, (unsigned)sizeof(t)) <= 0) t[0] = 0;
        lx64_proc_fill64(f, t);
    }
#endif
    else {
        f->used = 0;
        // ★ v0.9.29：**未知 /proc 条目交回盘上的真实 VFS**（原来一律 -ENOENT）。实测缺陷：盘上
        //   的 /proc/mounts 被这层合成树挡住，busybox df 读不到挂载表就不再调 statfs(137)。
        //   -9999 = "本层没接这个路径，交给 fd64 走真文件系统"（下面的 open 调用点就是这么判的）。
        return -9999;
    }
    dbg64_line_begin64();
    dbg64_str("[LX64] proc open ");
    dbg64_str(path);
    dbg64_str(" fd=");
    dbg64_dec((uint64_t)f->fd);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)f->len);
    dbg64_nl();
    dbg64_line_end64();
    return f->fd;
}
static int64_t lx64_proc_read64(int fd, void* buf, uint64_t n) {
    Lx64ProcFile* f = lx64_proc_lookup64(fd);
    if (!f) return -9999;
    if (!buf) return -LX64_EFAULT;
    uint64_t left = f->len - f->pos;
    if (n > left) n = left;
    for (uint64_t i = 0; i < n; i++) ((uint8_t*)buf)[i] = (uint8_t)f->data[f->pos + i];
    f->pos += (uint32_t)n;
    return (int64_t)n;
}
static int64_t lx64_proc_close64(int fd) {
    Lx64ProcFile* f = lx64_proc_lookup64(fd);
    if (!f) return -9999;
    f->used = 0;
    return 0;
}

static int64_t lx64_read64(uint64_t nr, uint64_t fd, uint64_t buf, uint64_t len) {
    {   // ★ v0.4.7：/proc 合成文件（保留 fd 号段）先过一遍
        const int64_t pr = lx64_proc_read64((int)fd, (void*)(uintptr_t)buf, len);
        if (pr != -9999) return pr;
    }
    if (len == 0) return 0;
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (fd <= 2 && !fd64_slot_used64((int)fd)) {
        if (fd == 0) return 0;                              // stdin：没有输入流 -> 立刻 EOF（如实）
        syscall64_deny64(nr, fd); return -LX64_EBADF;        // 1/2 空槽不可读
    }
    if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
    if (len > LX64_READ_MAX) len = LX64_READ_MAX;
    const int n = fd64_read64((int)fd, g_lx_readbuf64, (int)len);
    if (n < 0) return (int64_t)n;                           // fd64 的负错误码 = -errno（同一口径）
    if (n > 0) lx64_copy_to_user64(buf, g_lx_readbuf64, (uint64_t)n);
    return (int64_t)n;
}

// ---- 1）write ----（★ A4-2a：fd 1/2 的槽空 = 内核控制台（串口+屏幕 / 只串口）；
//   槽被 dup2 绑了对象 -> FD 层（文件/pipe/tty），这正是"外部命令 > 文件"的落地方式）----
static int64_t lx64_write64(uint64_t nr, uint64_t fd, uint64_t buf, uint64_t len) {
    if (fd <= 2 && !fd64_slot_used64((int)fd)) {
        if (fd == 0) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
        if (len == 0) return 0;
        if (len > LX64_WRITE_MAX) { syscall64_deny64(nr, len); return -LX64_EINVAL; }
        if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
        lx64_copy_from_user64(g_lx_writebuf64, buf, len);       // ★ v0.12.0：先落地到内核 bounce
        lx64_console_out64((const char*)g_lx_writebuf64, len, fd == 1);
        return (int64_t)len;
    }
    if (fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (len == 0) return 0;
    if (len > LX64_WRITE_MAX) { syscall64_deny64(nr, len); return -LX64_EINVAL; }
    if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
    // 用户指针已经过范围校验；★ v0.12.0：仍然先拷进内核 bounce（SMAP 下内核不能直接读用户页）
    lx64_copy_from_user64(g_lx_writebuf64, buf, len);
    const int n = fd64_write64((int)fd, (const void*)g_lx_writebuf64, (int)len);
    return (int64_t)n;
}


// ---- 2 / 257）open / openat ----（走 fd64；flags 按 Linux 子集原样映射，dirfd 仍然忽略）
// ★ A4-2a：接受**相对路径**（按当前进程的 cwd 拼成绝对路径；cwd 默认 "/"）。
static int64_t lx64_open64(uint64_t nr, uint64_t path_va, uint64_t flags) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    {   // ★ v0.4.7：/proc（合成文件，只读）
        const int64_t pv = lx64_proc_open64(path, (int)flags);
        if (pv != -9999) return pv;
    }
    const int fd = fd64_open64(path, (uint32_t)flags);
    return (int64_t)fd;                                      // fd64 的负错误码 = -errno（同一口径）
}

// ---- 3）close ----（★ A4-2a：fd 0..2 的槽**空** = 虚拟标准流（没有对象可关 -> -EBADF）；
//   槽被 dup2 绑了对象 -> 真的 close（Linux 也允许关 0/1/2），关掉后该 fd 回到控制台语义）----
static int64_t lx64_close64(uint64_t nr, uint64_t fd) {
    {   // ★ v0.4.7：/proc 合成文件
        const int64_t pc = lx64_proc_close64((int)fd);
        if (pc != -9999) return pc;
    }
#ifndef VIMTU_INSTALLER_MEDIA
    {   // ★ v0.9.39：socket（或它的别名槽）关闭。
        //   两种形态要分开（这是 xmove_fd = dup2 + close(原 handle) 的关键）：
        //     ① 关的是**别名槽**（fd 0..31）：真释放 socket；
        //     ② 关的是**原始 handle**：如果这个 socket 已经被挪进某个槽，只放掉号码，
        //        绝不释放 —— 否则 busybox 的 `ping` 一 xmove_fd 就把自己的 socket 关死了。
        const int sh = sc64_sock_handle_of_fd(fd);
        if (sh > 0) {
            if (fd < (uint64_t)FD64_MAX) {
                fd64_sock_alias_clear64((int)fd);
                return sock64_close64(sh) == 0 ? 0 : -LX64_EBADF;
            }
            if (fd64_sock_alias_find64(sh) >= 0) return 0;      // 号码放掉，socket 活着
            return sock64_close64(sh) == 0 ? 0 : -LX64_EBADF;
        }
    }
#endif
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    // ★ v0.9.42（P0.3）：fd 0..2 的**空槽** = 内核控制台虚拟标准流 —— 它一直是"打开"的，
    //   所以 close 必须**成功返回 0**，不能返回 -EBADF。这不是放宽，是把一处内部矛盾修掉。
    //
    //   矛盾是什么（旧行为）：槽空时 `read`/`write` 一律落到内核控制台并**成功**
    //   （fd64 层对 0..2 的空槽直接放行，见 fd64.h 的"虚拟标准流"段），但 close 却说
    //   "没有对象可关 -> -EBADF"。于是一个**能写的 fd 说自己不存在**。
    //
    //   实测后果（本轮真证据，完整链路见 docs/多生态加载盘点与路线图.md §5）：
    //     [SYSCALL] insn nr=1  rdi=1 … ret=14          <- write(1,"Hello, world!\n") 成功
    //     [SYSCALL] deny nr=3  arg=1                   <- close(1) 拿 -EBADF
    //     /lxcorpus/gnuhello: write error: Bad file descriptor   <- glibc 的 _IO_cleanup 抱怨
    //     [SYSCALL] insn nr=231 rdi=1                  <- exit_group(1)
    //   即 Debian 的 hello **打印成功了却退出码 1**，linuxapp64_test 的 ③ 因此只能验输出、
    //   不能验退出码。修掉之后它 `exited code=0`。
    //
    //   取舍（如实写清，别当成"关掉了"）：本内核的 0..2 是**不可关闭的内核控制台流** ——
    //   close 返回 0 之后 write 仍然落到控制台（a42a64 探针的 `write1_after_close=34` 钉的就是
    //   这条，本批不改它）。所以这里等价于"关一个不可关的特殊流"= 幂等成功。
    //   同时**不再打 deny**：deny 是"安全闸门拒绝"的打点，正常语义不该污染日志。
    if (fd <= 2 && !fd64_slot_used64((int)fd)) return 0;
    const int r = fd64_close64((int)fd);
    if (r != 0) { syscall64_deny64(nr, fd); return r; }
    return 0;
}

// ---- 72）fcntl ----（★ 本批：F_GETFL(3) / F_SETFL(4)；状态在 fd64 的 OpenFile64.flags 里，
//   dup/fork 共享同一份，与 Linux 一致）。语义/错误码的唯一说明见 kernel/fd64.h 的 fd64_fcntl64。
//   ★ v0.12.20（工程三）：F_GETLK(5) / F_SETLK(6) / F_SETLKW(7) 三条**记录锁**命令落到
//   kernel/flock64.cpp 的同一张锁表（flock 与它共享）。struct flock 的布局与 Linux x86_64 一致
//   （32 B：l_type+0 / l_whence+2 / l_start+8 / l_len+16 / l_pid+24）；**只支持整文件锁**
//   （l_whence=SEEK_SET、l_start=0、l_len=0），其余如实 -ENOSYS 并打 [FLOCK64] deny range。
static uint64_t lx64_ld64u(const uint8_t* p) {          // 小端读 8 字节（不依赖对齐）
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)p[i];
    return v;
}
static void lx64_st64u(uint8_t* p, uint64_t v) {         // 小端写 8 字节
    for (int i = 0; i < 8; i++) { p[i] = (uint8_t)(v & 0xFFu); v >>= 8; }
}
static uint32_t lx64_ld32u(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void lx64_st32u(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu); p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static int64_t lx64_fcntl_lock64(uint64_t nr, uint64_t fd, int cmd, uint64_t uaddr) {
    if (!user64_range_ok64(uaddr, FLOCK64_STRUCT_SIZE)) {
        syscall64_deny64(nr, uaddr);
        return -LX64_EFAULT;
    }
    uint8_t* p = (uint8_t*)(uintptr_t)uaddr;
    const int16_t type   = (int16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
    const int16_t whence = (int16_t)((uint32_t)p[2] | ((uint32_t)p[3] << 8));
    const int64_t start  = (int64_t)lx64_ld64u(p + 8);
    const int64_t len    = (int64_t)lx64_ld64u(p + 16);
    // 只支持整文件锁：区间锁明确不实现（见 kernel/flock64.h 的 ②）
    if (whence != 0 /*SEEK_SET*/ || start != 0 || len != 0) {
        dbg64_line_begin64();
        dbg64_str("[FLOCK64] deny why=range whence=");
        dbg64_dec((uint64_t)(whence < 0 ? 0 : whence));
        dbg64_str(" start=");
        dbg64_dec((uint64_t)(start < 0 ? 0 : start));
        dbg64_str(" len=");
        dbg64_dec((uint64_t)(len < 0 ? 0 : len));
        dbg64_nl();
        dbg64_line_end64();
        return -LX64_ENOSYS;
    }
    if (cmd == FLOCK64_F_GETLK) {
        int ot = FLOCK64_F_UNLCK, op = 0;
        const int r = flock64_getlk64((int)fd, (int)type, &ot, &op);
        if (r < 0) return (int64_t)r;
        p[0] = (uint8_t)(ot & 0xFF); p[1] = (uint8_t)((ot >> 8) & 0xFF);
        lx64_st32u(p + 24, (uint32_t)op);
        return 0;
    }
    const int r = flock64_setlk64((int)fd, (int)type, cmd == FLOCK64_F_SETLKW ? 1 : 0);
    return (int64_t)r;                                  // 冲突 -> -EAGAIN(11)，Linux 同
}
static int64_t lx64_fcntl64(uint64_t nr, uint64_t fd, uint64_t cmd, uint64_t arg) {
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (cmd >= (uint64_t)FLOCK64_F_GETLK && cmd <= (uint64_t)FLOCK64_F_SETLKW) {
        return lx64_fcntl_lock64(nr, fd, (int)cmd, arg);     // ★ 记录锁（不碰 fd64 的 flags 路径）
    }
    if (fd <= 2 && !fd64_slot_used64((int)fd)) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    return (int64_t)fd64_fcntl64((int)fd, (int)cmd, arg);        // 负错误码 = -errno（同一口径）
}

// ---- 73）flock ----（★ v0.12.20：BSD 文件锁，dpkg/apt 保护 /var/lib/dpkg/lock 就是它）
// op = LOCK_SH(1) / LOCK_EX(2) / LOCK_NB(4) / LOCK_UN(8)。语义与边界见 kernel/flock64.h。
// 冲突时：带 LOCK_NB -> -EAGAIN(11)；不带 -> 有界阻塞（30 s）后仍是 -EAGAIN，绝不无限挂死。
static int64_t lx64_flock_64(uint64_t nr, uint64_t fd, uint64_t op) {
    if (fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    const int r = flock64_flock64((int)fd, (int)op);
    // ★ 只有"fd 本身不对"才打安全 deny；锁被占（-EAGAIN）是**正常语义**，不许污染 deny 日志
    if (r == -FLOCK64_EBADF) syscall64_deny64(nr, fd);
    return (int64_t)r;
}

// ---- 137）statfs / 138）fstatfs ----（★ 本批：Linux 兼容头字段；数据 = **既有**卷统计，同刻）
// 为什么这样填（口径来源，全部既有、只读）：
//   * f_bsize / f_frsize = 512 —— vfs64/fs64 的空闲块统计口径就是 512B 块（fs64.h 的 fs64_free64）。
//   * f_blocks / f_bfree / f_bavail = fs64_vol_info64 的 total_kb×2 / free_kb×2（= 与 [DRV64] 的
//     free_kb、vfs64 的空闲块位图计数**同刻**一致；free_known=0（FAT 的 FSInfo 无效）时 bfree/bavail = 0，
//     如实当"未知"，不编数字）。
//   * f_files / f_ffree = vfs64_inode_stats_on64（VimtuFS2 的超级块 inode 总数 / 空槽数；
//     FAT 没有 inode 概念 -> 0/0）。
//   * f_type = 'VFS2'(0x32534656) / MSDOS_SUPER_MAGIC(0x4d44)；f_namelen = 31 / FAT64_NAME_MAX-1。
// 错误码：-EFAULT（用户指针）/ -ENOENT（路径不存在、或 fd 没有卷：pipe/tty）/ -EACCES（vfs64 的 -13 透传）。
// 打点：[FS64] statfs path=<p> bsize=<n> blocks=<n> bfree=<n> files=<n> ffree=<n>
//   （bsize/blocks/bfree 是指定格式；files/ffree 是**追加**的 inode 字段 —— 验收要拿它与
//    宿主侧独立解析的 inode 表逐值比对，见 tests/statfs64_test.py）
static const uint32_t LX64_STATFS_SIZE64 = 120;                  // x86_64 的 struct statfs = 120B
static const uint64_t LX64_STATFS_MAGIC_VFS2_64 = 0x32534656ull; // 'VFS2'（VimtuFS2）
static const uint64_t LX64_STATFS_MAGIC_FAT64  = 0x4d44ull;      // Linux 的 MSDOS_SUPER_MAGIC
static uint64_t lx64_rd64(const uint8_t* p) {                    // 打点用：读回已填好的字段
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)p[i];
    return v;
}
static void lx64_statfs_fill64(uint8_t* st, int vol) {
    uint64_t type = LX64_STATFS_MAGIC_VFS2_64, namelen = VFS64_NAME_MAX;
    uint64_t blocks = 0, bfree = 0, files = 0, ffree = 0;
    Fs64Vol64 vi;
    if (fs64_vol_info64(vol, &vi) == 0) {
        blocks = vi.total_kb * 2u;                               // KB -> 512B 块
        bfree  = vi.free_known ? (vi.free_kb * 2u) : 0u;         // 未知 -> 0（不编数字）
        if (vi.kind == FS64_KIND_FAT32) {
            type = LX64_STATFS_MAGIC_FAT64;
            namelen = (uint64_t)FAT64_NAME_MAX - 1u;
        } else if (vi.vfs_slot >= 0) {
            uint32_t nf = 0, nfree = 0;
            if (vfs64_inode_stats_on64(vi.vfs_slot, &nf, &nfree) == 0) { files = nf; ffree = nfree; }
        }
    }
    for (uint32_t i = 0; i < LX64_STATFS_SIZE64; i++) st[i] = 0;
    lx64_wr64(st + 0,  type);        // f_type
    lx64_wr64(st + 8,  512);         // f_bsize（= 空闲块统计口径）
    lx64_wr64(st + 16, blocks);      // f_blocks
    lx64_wr64(st + 24, bfree);       // f_bfree
    lx64_wr64(st + 32, bfree);       // f_bavail（没有 root 保留块）
    lx64_wr64(st + 40, files);       // f_files
    lx64_wr64(st + 48, ffree);       // f_ffree
    lx64_wr64(st + 64, namelen);     // f_namelen
    lx64_wr64(st + 72, 512);         // f_frsize
    lx64_wr64(st + 80, 0);           // f_flags（本内核没有 ST_* 标志）
}
static void lx64_statfs_log64(const char* path, const uint8_t* st) {
    dbg64_line_begin64();
    dbg64_str("[FS64] statfs path=");
    dbg64_str(path);
    dbg64_str(" bsize=");
    dbg64_dec(lx64_rd64(st + 8));
    dbg64_str(" blocks=");
    dbg64_dec(lx64_rd64(st + 16));
    dbg64_str(" bfree=");
    dbg64_dec(lx64_rd64(st + 24));
    dbg64_str(" files=");                                        // ★ 追加字段（验收要比 inode 表）
    dbg64_dec(lx64_rd64(st + 40));
    dbg64_str(" ffree=");
    dbg64_dec(lx64_rd64(st + 48));
    dbg64_nl();
    dbg64_line_end64();
}
static int64_t lx64_statfs64(uint64_t nr, uint64_t path_va, uint64_t st_va) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (!user64_range_ok64(st_va, LX64_STATFS_SIZE64)) { syscall64_deny64(nr, st_va); return -LX64_EFAULT; }
    const int vol = fs64_current_vol64();
    Fs64Stat64 fst;
    const int sr = fs64_stat64(vol, path, &fst);                 // 存在性 + 权限（vfs64 既有判定）
    if (sr != 0) {
        if (sr == -13) return -LX64_EACCES;
        return -LX64_ENOENT;
    }
    uint8_t st[LX64_STATFS_SIZE64];
    lx64_statfs_fill64(st, vol);
    lx64_copy_to_user64(st_va, st, LX64_STATFS_SIZE64);
    lx64_statfs_log64(path, st);
    return 0;
}
static int64_t lx64_fstatfs64(uint64_t nr, uint64_t fd, uint64_t st_va) {
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (fd <= 2 && !fd64_slot_used64((int)fd)) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (!user64_range_ok64(st_va, LX64_STATFS_SIZE64)) { syscall64_deny64(nr, st_va); return -LX64_EFAULT; }
    int vol = -1;
    char fpath[FD64_PATH_MAX];
    const int wr = fd64_where64((int)fd, &vol, fpath, (int)sizeof(fpath));
    if (wr == -FD64_EINVAL) return -LX64_ENOENT;                 // pipe/tty：没有卷可查（如实）
    if (wr != 0) return (int64_t)wr;                             // -EBADF
    Fs64Stat64 fst;
    const int sr = fs64_stat64(vol, fpath, &fst);
    if (sr != 0) return (sr == -13) ? -LX64_EACCES : -LX64_ENOENT;
    uint8_t st[LX64_STATFS_SIZE64];
    lx64_statfs_fill64(st, vol);
    lx64_copy_to_user64(st_va, st, LX64_STATFS_SIZE64);
    lx64_statfs_log64(fpath, st);
    return 0;
}
// ---- 5）fstat / 4）stat / 6）lstat（x86_64 的 struct stat = 144 字节，字段偏移见 Linux asm/stat.h）----
static const uint32_t LX64_S_IFCHR = 0020000u;
static const uint32_t LX64_S_IFDIR = 0040000u;
static const uint32_t LX64_S_IFREG = 0100000u;
// ★ P4：st_uid/st_gid 不再恒 0；mode 也不再恒 0755/0444 —— 由调用方给出真实值。
static void lx64_fill_stat64_ex(uint8_t* st, uint32_t mode, uint64_t size, uint32_t uid, uint32_t gid) {
    for (uint32_t i = 0; i < 144; i++) st[i] = 0;
    lx64_wr64(st + 0,  1);                          // st_dev
    lx64_wr64(st + 8,  1);                          // st_ino
    lx64_wr64(st + 16, 1);                          // st_nlink
    lx64_wr32(st + 24, mode);                       // st_mode
    lx64_wr32(st + 28, uid);                        // st_uid
    lx64_wr32(st + 32, gid);                        // st_gid
    lx64_wr64(st + 48, size);                       // st_size
    lx64_wr64(st + 56, 4096);                       // st_blksize
    lx64_wr64(st + 64, (size + 511) / 512);         // st_blocks
}
static void lx64_fill_stat64(uint8_t* st, uint32_t mode, uint64_t size) {
    lx64_fill_stat64_ex(st, mode, size, 0, 0);
}
static int64_t lx64_fstat64(uint64_t nr, uint64_t fd, uint64_t st_va) {
    if (!user64_range_ok64(st_va, 144)) { syscall64_deny64(nr, st_va); return -LX64_EFAULT; }
    uint8_t st[144];
    if (fd <= 2 && !fd64_slot_used64((int)fd)) {
        lx64_fill_stat64(st, LX64_S_IFCHR | 0666u, 0);      // 空槽标准流：字符设备（最小三字段）
    } else if (fd64_slot_is_tty64((int)fd)) {
        lx64_fill_stat64(st, LX64_S_IFCHR | 0620u, 0);      // ★ A4-2a：控制台 tty = 字符设备
    } else {
        int fvol = -1;
        char fpath[FD64_PATH_MAX];
        if (fd64_where64((int)fd, &fvol, fpath, (int)sizeof(fpath)) == 0) {
            Fs64Stat64 si;
            if (fs64_stat64(fvol, fpath, &si) == 0) {
                uint32_t mode = si.mode;
                if ((mode & VFS64_S_IFMT) == 0) mode = (si.type == VFS64_TYPE_DIR) ? (LX64_S_IFDIR | 0755u) : (LX64_S_IFREG | 0644u);
                lx64_fill_stat64_ex(st, mode, si.size, si.uid, si.gid);   // ★ P4：真实 uid/gid/mode
            } else {
                uint32_t ty = 0, sz = 0;
                const int r = fd64_stat64((int)fd, &ty, &sz);
                if (r != 0) { syscall64_deny64(nr, fd); return r; }
                lx64_fill_stat64(st, (ty == VFS64_TYPE_DIR) ? (LX64_S_IFDIR | 0755u) : (LX64_S_IFREG | 0644u), sz);
            }
        } else {
            uint32_t ty = 0, sz = 0;
            const int r = fd64_stat64((int)fd, &ty, &sz);
            if (r != 0) { syscall64_deny64(nr, fd); return r; }
            lx64_fill_stat64(st, (ty == VFS64_TYPE_DIR) ? (LX64_S_IFDIR | 0755u) : (LX64_S_IFREG | 0644u), sz);
        }
    }
    lx64_copy_to_user64(st_va, st, 144);
    return 0;
}

// ---- 8）lseek ----（fd >= 3 走 fd64；标准流 -> -ESPIPE）
static int64_t lx64_lseek64(uint64_t nr, uint64_t fd, int64_t off, uint64_t whence) {
    const int64_t r = fd64_lseek64((int)fd, off, (int)whence);
    if (r < 0) { syscall64_deny64(nr, fd); return r; }
    return r;
}

// ---- 9）mmap：用户窗口内的**首适配**分配器（★ 本批：匿名 + **文件映射** + MAP_FIXED 语义）----
// 支持（Linux 号段/位值）：
//   MAP_SHARED(0x01) / MAP_PRIVATE(0x02) / MAP_FIXED(0x10) / MAP_ANONYMOUS(0x20)
//   MAP_FIXED_NOREPLACE(0x100000)（占用时 -EEXIST，与 Linux 同 —— glibc 的 ld.so 靠它做重试）
// 语义（如实，见报告边界）：
//   * **文件映射**（fd >= 0 且没有 MAP_ANONYMOUS）：把文件 [off, off+len) 按页**读进**新页 ——
//     这就是 MAP_PRIVATE 的正确落地（读私有副本）。MAP_SHARED 文件映射（要写回文件）**不支持**，
//     返回 -EINVAL；超出文件末尾的页按 0 填充（Linux 是 SIGBUS，这里更宽 —— 如实写明）。
//   * MAP_FIXED：目标区间若已映射，先逐页解除映射并回收物理页（Linux 语义 = 丢弃旧内容）；
//     落进 DEV/SHM 窗（设备 BAR / shm 共享页）一律拒绝，绝不回收那些页。
//   prot 位 = PROT_READ(1)/PROT_WRITE(2)/PROT_EXEC(4)：**先按 P|W|U 映射并写内容、最后按 prot 收紧**
//   （与 elf64.cpp 的做法同一个理由：CR0.WP=1 时 ring0 也写不了只读页）。
static void    lx64_mmap_apply_prot64(uint64_t va, uint64_t len, uint64_t prot);
static uint64_t g_lx_mmap_next64 = 0;         // 非进程模式（引导期/UEFI 降级）的 mmap 起点提示
static int64_t lx64_mmap64(uint64_t len, uint64_t flags, uint64_t addr, uint64_t prot, int fd, uint64_t off) {
    if (len == 0) return -LX64_EINVAL;
    const uint64_t n = (len + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1);
    const uint64_t win_top = USER64_CODE_VA64 + USER64_WINDOW_BYTES64;
    const bool anon = (flags & 0x20u) != 0 || fd < 0;   // ★ fd<0 也算匿名（Linux 同：-1 + 无 ANONYMOUS 仍当匿名）
    const bool fixed = (flags & 0x10u) != 0;
    const bool noreplace = (flags & 0x100000u) != 0;
    if (!anon && fd >= 0) {
        if (flags & 0x1u) return -LX64_EINVAL;               // MAP_SHARED 文件映射：不支持写回
    } else if (!anon) {
        return -LX64_EINVAL;                                 // 既没 fd 也没 ANONYMOUS
    }
    if (n > USER64_WINDOW_BYTES64) return -LX64_ENOMEM;

    // ---- 落点 ----
    uint64_t va = 0;
    if (fixed) {
        va = addr & ~((uint64_t)PAGE_SIZE_64 - 1);
        if (va < USER64_MMAP_VA64 || n > win_top - va) return -LX64_ENOMEM;
    } else {
        const uint64_t hint = addr & ~((uint64_t)PAGE_SIZE_64 - 1);
        if (hint >= USER64_MMAP_VA64 && user64_find_free64(hint, n) == hint) va = hint;
        else va = user64_find_free64(g_lx_mmap_next64 ? g_lx_mmap_next64 : USER64_MMAP_VA64, n);
        if (va == 0) return -LX64_ENOMEM;
    }
    // DEV/SHM 映射窗：里面是设备 BAR / shm 对象页，绝不能被 mmap 覆盖（回收会污染页池）
    if (va + n > USER64_LOADER_BIG_TOP_VA64) return -LX64_ENOMEM;

    // ---- MAP_FIXED 的"丢弃旧内容" + NOREPLACE 的 EEXIST ----
    if (fixed) {
        for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) {
            if (user64_page_is_user_ok64(a)) {
                if (noreplace) return -LX64_EEXIST;
                const uint64_t ph = user64_unmap_page64(a);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
        }
    }

    for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) {
        uint64_t phys = 0;
        if (!user64_map_page64(a, PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64, 1, &phys)) {
            for (uint64_t b = va; b < a; b += PAGE_SIZE_64) {          // 回滚
                const uint64_t ph = user64_unmap_page64(b);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
            user64_paging_sync64();
            return -LX64_ENOMEM;
        }
    }
    user64_paging_sync64();

    // ---- 文件内容：按页读进来（MAP_PRIVATE 的读副本）----
    if (!anon && fd >= 0) {
        int vol = -1;
        char path[FD64_PATH_MAX];
        if (fd64_where64(fd, &vol, path, (int)sizeof(path)) != 0) {
            for (uint64_t b = va; b < va + n; b += PAGE_SIZE_64) {
                const uint64_t ph = user64_unmap_page64(b);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
            user64_paging_sync64();
            return -LX64_EBADF;
        }
        for (uint64_t k = 0; k < n; k += PAGE_SIZE_64) {
            uint32_t got = 0;
            uint8_t* dstp = (uint8_t*)(uintptr_t)(va + k);
            if (fs64_read_range64(vol, path, (uint32_t)(off + k), dstp, (uint32_t)PAGE_SIZE_64, &got) != 0) {
                got = 0;                                        // 读失败/到 EOF：这一页按 0（见函数头边界）
            }
            for (uint32_t b = got; b < PAGE_SIZE_64; b++) dstp[b] = 0;
            if (got < PAGE_SIZE_64) break;                      // 到文件末尾：剩下的页保持 0
        }
    }

    lx64_mmap_apply_prot64(va, n, prot);                        // 最后按 prot 收紧（可写/可执行位）
    if (va + n > g_lx_mmap_next64) g_lx_mmap_next64 = va + n;
    return (int64_t)va;
}

// ---- 9b）mmap 的 prot 落地：只把 PROT_EXEC 真落地（不加 NX），PROT_WRITE 不强制 ----
// ★ 如实边界：本内核的 mmap 历来给的就是**可写页**，自有动态链接器（user/libs/ldvimtu.so）
//   依赖这条（实测：按 prot 真收紧成只读之后，ldvimtu 在装载 libfoo.so 阶段就停了）。
//   而 musl/glibc 的动态链接器需要的是"库的 .text 可执行"（这里真落地）；
//   写回文件（MAP_SHARED）本来就不支持（-EINVAL）。
static void lx64_mmap_apply_prot64(uint64_t va, uint64_t len, uint64_t prot) {
    const uint64_t f = PTE_USER_64 | PTE_WRITE_64
                     | ((prot & 4u) ? 0u : PTE_NX_64);
    const uint64_t n = (len + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1);
    for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) user64_remap_flags64(a, f);
    user64_paging_sync64();
}

// ---- 10）mprotect：逐页改叶子权限（PROT_READ=1 / WRITE=2 / EXEC=4）----
static int64_t lx64_mprotect64(uint64_t addr, uint64_t len, uint64_t prot) {
    if (len == 0) return 0;
    const uint64_t n = (len + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1);
    if (addr < USER64_CODE_VA64 || addr > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) return -LX64_EINVAL;
    if (n > (USER64_CODE_VA64 + USER64_WINDOW_BYTES64) - addr) return -LX64_EINVAL;
    const uint64_t flags = PTE_USER_64
                         | ((prot & 2u) ? PTE_WRITE_64 : 0u)
                         | ((prot & 4u) ? 0u : PTE_NX_64);
    for (uint64_t a = addr; a < addr + n; a += PAGE_SIZE_64) {
        if (!user64_remap_flags64(a, flags)) return -LX64_EINVAL;
    }
    user64_paging_sync64();
    return 0;
}

// ---- 11）munmap：逐页解除映射 + 回收物理页 ----
static int64_t lx64_munmap64(uint64_t addr, uint64_t len) {
    if (len == 0) return 0;
    const uint64_t n = (len + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1);
    if (addr < USER64_CODE_VA64 || addr > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) return -LX64_EINVAL;
    if (n > (USER64_CODE_VA64 + USER64_WINDOW_BYTES64) - addr) return -LX64_EINVAL;
    for (uint64_t a = addr; a < addr + n; a += PAGE_SIZE_64) {
        const uint64_t phys = user64_unmap_page64(a);
        if (!phys) return -LX64_EINVAL;                       // 未映射：Linux 也返回 -EINVAL
        page_free_64((void*)(uintptr_t)phys);
    }
    user64_paging_sync64();
    return 0;
}

// ---- 12）brk：固定 64KiB 可写区，首次调用时整块映射 ----
static uint64_t g_lx_brk64 = 0;
static int64_t lx64_brk64(uint64_t addr) {
    if (g_lx_brk64 == 0) {
        for (uint64_t a = USER64_BRK_VA64; a < USER64_BRK_VA64 + USER64_BRK_BYTES64; a += PAGE_SIZE_64) {
            uint64_t phys = 0;
            if (!user64_map_page64(a, PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64, 1, &phys)) return -LX64_ENOMEM;
        }
        user64_paging_sync64();
        g_lx_brk64 = USER64_BRK_VA64;
    }
    if (addr == 0) return (int64_t)g_lx_brk64;                                  // brk(0)：问当前 brk
    if (addr < USER64_BRK_VA64 || addr > USER64_BRK_VA64 + USER64_BRK_BYTES64) {
        return (int64_t)g_lx_brk64;                                            // 失败：返回旧 brk（Linux 同）
    }
    g_lx_brk64 = addr;
    return (int64_t)addr;
}

// ---- 16）ioctl（★ A4-2a 最小控制台 tty；★ A4-5 起 termios 是**真状态**）----
// 语义表（对"虚拟控制台"（fd 0..2 空槽）与"/dev/console" tty 对象都一样）：
//   TIOCGWINSZ(0x5413)  -> 25x80 像素 640x200（8x8 字体网格），写回 8B struct winsize
//   TIOCSWINSZ(0x5414)  -> 0（接受但忽略：我们改不了分辨率；**不假装改了**）
//   TCGETS(0x5401)      -> 写回**当前** 36B struct termios（初值 = ISIG|ICANON|ECHO + CS8|38400 …）
//   TCSETS/TCSETSW/TCSETSF(0x5402/03/04) -> ★ A4-5：**存下来**（真状态，不是忽略）
//   普通文件/pipe        -> -ENOTTY（与 Linux 一致）
// ★ A4-5 为什么要有真状态：交互式编辑器要"进入 raw 模式、退出还原"，而"设了没有 / 还原了没有"
//   必须可核对 —— 编辑器退出时再 TCGETS 一次，读回来的就是这里存的值（tests/edit64_test.py 断言）。
// 如实边界：内核**没有**行规程消费者（按键不走 fd 0；终端 Ctrl+C 由 terminal64 按前台进程组投递），
//   所以这份 termios 目前只被 TCGETS/TCSETS 读写 —— 这是"编辑器侧的语义与证据"，不是真 ttys。
struct LxWinsize64 { uint16_t row, col, xpixel, ypixel; };
static uint32_t g_tty64_iflag = 0x500u;    // ICRNL|IXON
static uint32_t g_tty64_oflag = 0x5u;      // OPOST|ONLCR
static uint32_t g_tty64_cflag = 0xBFu;     // CS8|CREAD|B38400
static uint32_t g_tty64_lflag = 0xBu;      // ISIG|ICANON|ECHO
static uint8_t  g_tty64_cc[19] = { 3, 28, 127, 21, 4, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static void lx64_tty_fill64(uint8_t* t) {
    for (uint32_t i = 0; i < 36; i++) t[i] = 0;
    lx64_wr32(t + 0,  g_tty64_iflag);
    lx64_wr32(t + 4,  g_tty64_oflag);
    lx64_wr32(t + 8,  g_tty64_cflag);
    lx64_wr32(t + 12, g_tty64_lflag);
    for (uint32_t i = 0; i < 19; i++) t[17 + i] = g_tty64_cc[i];
}
static int64_t lx64_tty_ioctl64(uint64_t nr, uint64_t req, uint64_t arg) {
    if (req == 0x5413u) {                                          // TIOCGWINSZ
        if (!user64_range_ok64(arg, sizeof(LxWinsize64))) { syscall64_deny64(nr, arg); return -LX64_EFAULT; }
        LxWinsize64 ws{};
        ws.row = 25; ws.col = 80; ws.xpixel = 640; ws.ypixel = 200;  // 终端是 8x8 字体字符网格
        lx64_copy_to_user64(arg, &ws, sizeof(ws));
        return 0;
    }
    if (req == 0x5414u) return 0;                                  // TIOCSWINSZ：忽略（我们改不了分辨率）
    if (req == 0x5401u) {                                           // TCGETS：36 B 的**当前** termios
        if (!user64_range_ok64(arg, 36)) { syscall64_deny64(nr, arg); return -LX64_EFAULT; }
        uint8_t t[36];
        lx64_tty_fill64(t);
        lx64_copy_to_user64(arg, t, 36);
        return 0;
    }
    if (req == 0x5402u || req == 0x5403u || req == 0x5404u) {       // TCSETS*：**存下来**（A4-5）
        if (!user64_range_ok64(arg, 36)) { syscall64_deny64(nr, arg); return -LX64_EFAULT; }
        // ★ v0.12.0（SMAP）：这 36 字节是用户传进来的 termios，读它必须开窗。
        const uint8_t* p = (const uint8_t*)(uintptr_t)arg;
        ISO64_STAC64();
        g_tty64_iflag = lx64_rd32(p + 0);
        g_tty64_oflag = lx64_rd32(p + 4);
        g_tty64_cflag = lx64_rd32(p + 8);
        g_tty64_lflag = lx64_rd32(p + 12);
        for (uint32_t i = 0; i < 19; i++) g_tty64_cc[i] = p[17 + i];
        ISO64_CLAC64();
        return 0;
    }
    return -LX64_ENOTTY;                                           // 其它请求：与 Linux 对 tty 的口径一致
}
static int64_t lx64_ioctl64(uint64_t nr, uint64_t fd, uint64_t req, uint64_t arg) {
    // ★ A4-2a：fd 0..2 空槽 = 虚拟控制台（老语义，行为不变）；绑了 tty 对象 = 同一套请求；
    //   绑了文件/pipe（fd 3+ 亦然）-> -ENOTTY。
    if (fd <= 2 && !fd64_slot_used64((int)fd)) return lx64_tty_ioctl64(nr, req, arg);
    if (fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (fd64_slot_is_tty64((int)fd)) return lx64_tty_ioctl64(nr, req, arg);
    // ★ v0.9.12：设备特判（**在 tty 分支之后**，既有 tty/文件/pipe 的行为一个字节都不动）。
    //   /dev/dri/card0 -> drm64_ioctl64（枚举模式 / dumb buffer / page flip / vblank）；
    //   /dev/input/event0|1 -> evdev64_ioctl64（EVIOCGNAME / EVIOCGVERSION / EVIOCGBIT）。
    //   两个落点都是 weak：安装介质内核不链 drm64.cpp -> 落到最后的 -ENOTTY（不假装成功）。
    {
        int which = 0;
        const int dk = fd64_slot_dev_kind64((int)fd, &which);
        if (dk == FD64_KIND_DRM) {
            if (!drm64_ioctl64) return -LX64_ENOTTY;
            return (int64_t)drm64_ioctl64(req, arg, (uint64_t)sc64_fb_pid64());
        }
        if (dk == FD64_KIND_EVDEV) {
            if (!evdev64_ioctl64) return -LX64_ENOTTY;
            return (int64_t)evdev64_ioctl64(which, req, arg);
        }
    }
    return -LX64_ENOTTY;
}

// ---- 20）writev ----（★ A4-2a：fd 1/2 的槽空 = 控制台；绑了对象 -> 与 write 同一分派）
static int64_t lx64_writev64(uint64_t nr, uint64_t fd, uint64_t iov_va, uint64_t iovcnt) {
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (fd == 0) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (iovcnt == 0) return 0;
    if (iovcnt > 64) { syscall64_deny64(nr, iovcnt); return -LX64_EINVAL; }
    if (!user64_range_ok64(iov_va, iovcnt * 16)) { syscall64_deny64(nr, iov_va); return -LX64_EFAULT; }
    int64_t total = 0;
    for (uint64_t i = 0; i < iovcnt; i++) {
        const uint8_t* e = (const uint8_t*)(uintptr_t)(iov_va + i * 16);
        uint64_t base = 0, len = 0;
        for (int k = 0; k < 8; k++) { base |= (uint64_t)e[k] << (8 * k); len |= (uint64_t)e[8 + k] << (8 * k); }
        if (len == 0) continue;
        const int64_t r = lx64_write64(nr, fd, base, len);
        if (r < 0) return r;
        total += r;
    }
    return total;
}

// ---- 19）readv ----（★ A4-4：musl 的 stdio **读**路径用 readv —— Lua 的脚本装载与 io.read 依赖它）
// 语义与 Linux 一致（简化版）：按 iovec 顺序读进用户缓冲；**短读立即返回**已读字节数；
// 第一个 iovec 就出错且还没读到任何字节 -> 返回错误码；iovcnt 上限 8（与 writev 同口径）。
// 为什么它是"工具需要的系统调用"：musl 的 __stdio_read 对带缓冲的 FILE 发的是 readv(19)，
// 内核没有它 -> ENOSYS -> Lua 报 "cannot read xxx: Function not implemented"（实测踩过）。
static int64_t lx64_readv64(uint64_t nr, uint64_t fd, uint64_t iov_va, uint64_t iovcnt) {
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd); return -LX64_EBADF; }
    if (iovcnt == 0) return 0;
    if (iovcnt > 64) { syscall64_deny64(nr, iovcnt); return -LX64_EINVAL; }
    if (!user64_range_ok64(iov_va, iovcnt * 16)) { syscall64_deny64(nr, iov_va); return -LX64_EFAULT; }
    int64_t total = 0;
    for (uint64_t i = 0; i < iovcnt; i++) {
        const uint8_t* e = (const uint8_t*)(uintptr_t)(iov_va + i * 16);
        uint64_t base = 0, len = 0;
        for (int k = 0; k < 8; k++) { base |= (uint64_t)e[k] << (8 * k); len |= (uint64_t)e[8 + k] << (8 * k); }
        if (len == 0) continue;
        const int64_t r = lx64_read64(nr, fd, base, len);
        if (r < 0) return (total > 0) ? total : r;      // 已读到字节：按 Linux 返回已读（短读语义）
        total += r;
        if ((uint64_t)r < len) break;                   // 短读 = 数据到头（别越过后面的 iovec 再读）
    }
    return total;
}

// ---- 63）uname ----
static int64_t lx64_uname64(uint64_t nr, uint64_t buf) {
    if (!user64_range_ok64(buf, 390)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }   // 6 x 65
    static const char* const F[6] = { "VimtuOS", "vimtu64", VIMTUOS_VERSION_STR,
                                      "#1 ring3+syscall", "x86_64", "(none)" };
    uint8_t out[390];
    for (uint32_t i = 0; i < 390; i++) out[i] = 0;
    for (uint32_t f = 0; f < 6; f++) {
        uint32_t k = 0;
        while (F[f][k] && k < 64) { out[f * 65u + k] = (uint8_t)F[f][k]; k++; }
    }
    lx64_copy_to_user64(buf, out, 390);
    return 0;
}

// ---- 79）getcwd：把**当前进程的 cwd**写进用户 buf，返回 buf 指针（Linux 语义）----
// ★ A4-2a：cwd 现在由 chdir(80) 真改变（每进程一份，fork 继承）；没有进程上下文时 = "/"。
static int64_t lx64_getcwd64(uint64_t nr, uint64_t buf, uint64_t size) {
    char cwd[PROC64_CWD_MAX];
    const int have = (lx64_have_proc64() && proc64_cwd64) ? proc64_cwd64(cwd, (uint32_t)sizeof(cwd)) : 0;
    if (!have) { cwd[0] = '/'; cwd[1] = 0; }
    uint32_t n = 0;
    while (cwd[n]) n++;
    if (size < (uint64_t)n + 1u) return -LX64_ERANGE;            // Linux：缓冲太小 = ERANGE
    if (!user64_range_ok64(buf, (uint64_t)n + 1u)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
    lx64_copy_to_user64(buf, cwd, (uint64_t)n + 1u);
    return (int64_t)buf;
}

// ---- 228）clock_gettime ----
// ★ v0.12.4：CLOCK_REALTIME(0) 现在给**真墙钟**：RTC 锚点 + tick 增量。
//   改之前它返回"开机以来的秒数"（≈1970-01-01），于是 mbedTLS 的证书有效期判定会把
//   **每一个真站点**都判成 not valid yet —— 这类失败极容易被误读成"TLS 没实现对"。
//   CLOCK_MONOTONIC(1)/PROCESS_CPUTIME(2)/THREAD_CPUTIME(3) 保持原样（单调、不含纪元）。
//   边界（如实）：RTC 读不出来时**不伪装成 1970**，退回老行为并在串口打点
//   `[TIME64] rtc UNREADABLE`；那时证书校验必然失败，探针如实报 UNTRUSTED。
static uint64_t g_rt_base64 = 0;        // RTC 锚点（纪元秒；0 = 不可信）
static uint64_t g_rt_tick64 = 0;        // 取锚点时的 tick
static int      g_rt_state64 = 0;       // 0 = 没取过
static void lx64_rt_anchor64(void) {
    if (g_rt_state64) return;
    g_rt_state64 = 1;
    g_rt_tick64  = g_ticks64;
    g_rt_base64  = rtc_epoch64();
    dbg64_line_begin64();
    if (g_rt_base64) {
        dbg64_str("[TIME64] clock_gettime realtime anchor=rtc epoch=");
        dbg64_dec(g_rt_base64);
    } else {
        dbg64_str("[TIME64] clock_gettime realtime anchor=NONE rtc UNREADABLE "
                  "-> cert validity UNTRUSTED (tls probe will report it)");
    }
    dbg64_str(" ticks=");
    dbg64_dec(g_rt_tick64);
    dbg64_nl();
    dbg64_line_end64();
}
static int64_t lx64_clock_gettime64(uint64_t nr, uint64_t clockid, uint64_t ts_va) {
    if (clockid > 3) return -LX64_EINVAL;                       // CLOCK_REALTIME/MONOTONIC/PROCESS_CPUTIME/THREAD
    if (!user64_range_ok64(ts_va, 16)) { syscall64_deny64(nr, ts_va); return -LX64_EFAULT; }
    const uint64_t t = g_ticks64;
    uint64_t sec = t / PIT_HZ_64;
    if (clockid == 0) {                                          // CLOCK_REALTIME：加 RTC 锚点
        lx64_rt_anchor64();
        if (g_rt_base64) sec = g_rt_base64 + (t - g_rt_tick64) / PIT_HZ_64;
    }
    uint8_t ts[16];
    lx64_wr64(ts + 0, sec);                                     // tv_sec
    lx64_wr64(ts + 8, (t % PIT_HZ_64) * (1000000000ULL / PIT_HZ_64));  // tv_nsec（250Hz -> 4ms 粒度）
    lx64_copy_to_user64(ts_va, ts, 16);
    return 0;
}

// ==================================================================================
// 批次 C 新增/改写的号（Linux x86_64 号段）：进程、每进程内存、以及一批能实现的补充号
// 每一条的实现状态都在文件头的大表里如实标注（真实现 / 部分 / -ENOSYS）。
// ==================================================================================

// ---- 12）brk / 9）mmap / 10）mprotect / 11）munmap：每进程（有进程时）----
// 为什么保留旧的共享实现：UEFI（固件页表）下没有每进程地址空间 -> 进程建不出来，
// brk/mmap 仍然只能落在引导期那个共享窗口里，行为与批次 B 完全一致（这是"降级但不装"）。
static int64_t lx64_brk_disp64(uint64_t addr) {
    if (lx64_per_proc_mm64()) return (int64_t)proc64_brk64(addr);
    return lx64_brk64(addr);
}
static int64_t lx64_mmap_disp64(uint64_t len, uint64_t flags, uint64_t addr, uint64_t prot,
                                int fd, uint64_t off) {
    if (lx64_per_proc_mm64()) return proc64_mmap64(len, flags, addr, prot, fd, off);
    return lx64_mmap64(len, flags, addr, prot, fd, off);
}
// 兼容老调用点（纯匿名映射：没有文件 fd）
static int64_t lx64_mmap_disp64(uint64_t len, uint64_t flags, uint64_t addr, uint64_t prot) {
    return lx64_mmap_disp64(len, flags, addr, prot, -1, 0);
}
static int64_t lx64_mprotect_disp64(uint64_t addr, uint64_t len, uint64_t prot) {
    if (lx64_per_proc_mm64()) return proc64_mprotect64(addr, len, prot);
    return lx64_mprotect64(addr, len, prot);
}
static int64_t lx64_munmap_disp64(uint64_t addr, uint64_t len) {
    if (lx64_per_proc_mm64()) return proc64_munmap64(addr, len);
    return lx64_munmap64(addr, len);
}

// ---- 39）getpid / 110）getppid：有进程时返回**进程 pid**（Linux 语义），否则退回任务 id ----
static int64_t lx64_getpid64() {
    if (!lx64_have_proc64()) return task_current_id_64 ? (int64_t)task_current_id_64() : 0;
    const int pid = proc64_current_pid64();
    if (pid > 0) return (int64_t)pid;
    return task_current_id_64 ? (int64_t)task_current_id_64() : 0;
}
static int64_t lx64_getppid64() {
    return lx64_have_proc64() ? (int64_t)proc64_current_ppid64() : 0;
}
// ---- 57/58/56）fork / vfork / clone ----
// vfork 在 Linux 里是"共享地址空间直到 execve"的优化；本内核没有 COW，也没必要为演示程序
// 保留那个语义，所以 vfork **等同 fork**（如实注释，不假装）。
static int64_t lx64_fork64(uint64_t nr, pt_regs64* r) {
    if (!lx64_have_proc64()) { syscall64_enosys_once64(nr); return -LX64_ENOSYS; }
    return proc64_fork64(r);
}
// clone：**两条路**（★ 本批起的唯一变化，别把线程又塞回 fork）：
//   * flags 里有 CLONE_THREAD（或 CLONE_VM）-> mt64_clone_thread64：**只建任务**、共享当前进程的
//     地址空间/fd 表/信号状态（真线程，见 kernel/mt64.h）。参数顺序按 Linux x86_64：
//     rdi=flags / rsi=stack / rdx=ptid / **r10=ctid** / **r8=tls** —— 注意 syscall64 的 a4/a5
//     分别就是 r10/r8（见 syscall64_linux64 顶部），所以 ctid 在 a4、tls 在 a5。
//     ★ 这两个位置写反是**致命**的：ctid 拿到 TLS 基址（一个指针）时，线程退出会往那个地址写 0，
//       等于把用户内存写坏（第一次读到就成了"TLS 莫名其妙变 0"）。所以这里按 Linux 的真实顺序传。
//   * flags=0 / SIGCHLD(17)（无 VM/THREAD）-> 原来的 fork 语义（整页复制）。其它组合 → -ENOSYS。
static const uint64_t LX64_CLONE_VM64     = 0x00000100ULL;
static const uint64_t LX64_CLONE_THREAD64 = 0x00010000ULL;
static int64_t lx64_clone64(uint64_t nr, pt_regs64* r, uint64_t flags, uint64_t stack,
                            uint64_t ptid, uint64_t ctid, uint64_t tls) {
    if (flags & (LX64_CLONE_THREAD64 | LX64_CLONE_VM64)) {
        if (!lx64_have_proc64()) { syscall64_enosys_once64(nr); return -LX64_ENOSYS; }
        return mt64_clone_thread64(r, flags, stack, ptid, tls, ctid);
    }
    if (flags != 0 && flags != 17u) return -LX64_ENOSYS;
    return lx64_fork64(nr, r);
}

// ---- 59）execve ----
// argv/envp 都是**用户态指针**：先过 user64_range_ok64 校验、再逐级拷进内核缓冲，
// 然后才允许释放旧映像（顺序不能反：拷完才丢地址空间，否则读 argv 时页已经没了）。
static const uint32_t LX64_EXEC_ARGV_MAX   = 8;
static const uint32_t LX64_EXEC_ARGV_BYTES = 96;
static int64_t lx64_execve64(pt_regs64* r, uint64_t path_va, uint64_t argv_va, uint64_t envp_va) {
    if (!lx64_have_proc64()) { syscall64_enosys_once64(59); return -LX64_ENOSYS; }   // 安装内核没有进程
    (void)envp_va;                                       // 本内核没有环境变量（如实：enviroment 恒为空）
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, LX64_PATH_MAX) != 0) { syscall64_deny64(59, path_va); return -LX64_EFAULT; }
    if (path[0] != '/') { syscall64_deny64(59, path_va); return -LX64_EINVAL; }

    static char argv_buf[LX64_EXEC_ARGV_MAX][LX64_EXEC_ARGV_BYTES];
    const char* argv[LX64_EXEC_ARGV_MAX + 1];
    uint32_t argc = 0;
    if (argv_va) {
        for (; argc < LX64_EXEC_ARGV_MAX; argc++) {
            if (!user64_range_ok64(argv_va + (uint64_t)argc * 8, 8)) { syscall64_deny64(59, argv_va); return -LX64_EFAULT; }
            ISO64_STAC64();                                  // ★ v0.12.0：读用户 argv[] 里的一个指针
            const uint64_t p = *(const uint64_t*)(uintptr_t)(argv_va + (uint64_t)argc * 8);
            ISO64_CLAC64();
            if (p == 0) break;
            if (lx64_user_str64(p, argv_buf[argc], LX64_EXEC_ARGV_BYTES) != 0) { syscall64_deny64(59, p); return -LX64_EFAULT; }
            argv[argc] = argv_buf[argc];
        }
    }
    argv[argc] = nullptr;
    const int64_t rc = proc64_execve64(r, path, argv, argc);
    if (rc == 0) {
        // ★ 本批：execve **成功后**才按 FD_CLOEXEC 关 fd（Linux 语义；失败保留旧映像 = fd 也保留）。
        //   这是 busybox ash 的管道写端"不被 exec 的子进程继承"能成立的前提（关了才会给读者 EOF）。
        const int n = fd64_cloexec_close_current64();
        if (n > 0) {
            dbg64_line_begin64();
            dbg64_str("[FD64] cloexec close n=");
            dbg64_dec((uint64_t)n);
            dbg64_str(" path=");
            dbg64_str(path);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    return rc;
}

// ---- 61）wait4 ----
static int64_t lx64_wait4_64(uint64_t pid, uint64_t status_va, uint64_t options) {
    if (!lx64_have_proc64()) { syscall64_enosys_once64(61); return -LX64_ENOSYS; }
    if (status_va && !user64_range_ok64(status_va, 4)) { syscall64_deny64(61, status_va); return -LX64_EFAULT; }
    int status = 0;
    const int64_t rc = proc64_wait4((int)(int32_t)pid, &status, (uint32_t)options);
    if (rc > 0 && status_va) {
        uint8_t b[4];
        lx64_wr32(b, (uint32_t)status);
        lx64_copy_to_user64(status_va, b, 4);
    }
    return rc;
}
// ---- 62）kill ----
static int64_t lx64_kill_wrap64(uint64_t pid, uint64_t sig) {
    if (!lx64_have_proc64()) { syscall64_enosys_once64(62); return -LX64_ENOSYS; }
    return proc64_kill64((int)(int32_t)pid, (int)(int32_t)sig);
}

// ---- 13/14/15）信号：★ A4-5 起**真投递**（实现全部在 kernel/sig64.cpp；本文件只做转调）----
// 语义（帧布局、restorer、默认动作、阻塞/未决、异常映射）与打点格式见 kernel/sig64.h 的文件头。
// 为什么把实现搬到 sig64.cpp：投递要在**三条**路径上发生（syscall 出口 / IRQ0 抢占出口 /
//   CPU 异常），而异常那条在 x86_64.cpp —— 放在这里就变成三处互相看不见的复制。
// 安装介质内核也链 sig64.cpp；它不链 proc64.cpp -> sig64 里的 proc64 访问器是弱引用（0），
//   那时 rt_sigaction/rt_sigprocmask 只做参数校验（老行为），绝不假装投递成功。
static int64_t lx64_rt_sigaction64(uint64_t sig, uint64_t act_va, uint64_t old_va, uint64_t sigsetsize) {
    return sig64_sys_rt_sigaction64(sig, act_va, old_va, sigsetsize);
}
static int64_t lx64_rt_sigprocmask64(uint64_t how, uint64_t set_va, uint64_t old_va, uint64_t sigsetsize) {
    return sig64_sys_rt_sigprocmask64(how, set_va, old_va, sigsetsize);
}
// ---- 109）setpgid（★ A4-5：本内核"最小作业控制替代"的入口）----
// 语义裁剪：没有会话（session）、没有权限模型，只允许改**自己**的进程组；setpgid(0,0) 会让该进程
// 自立一个新进程组，并被 sig64 登记成**终端会话的前台进程组**（终端 Ctrl+C 只打它）。
static int64_t lx64_setpgid64(uint64_t pid, uint64_t pgid) {
    if (!lx64_have_proc64()) { syscall64_enosys_once64(109); return -LX64_ENOSYS; }
    return (int64_t)proc64_setpgid64((int)(int32_t)pid, (int)(int32_t)pgid);
}

// ---- 4/6）stat / lstat：按路径（走 fs64 的统一分派；不区分符号链接 —— 本文件系统没有）----
// ★ P4：st_uid/st_gid/st_mode 现在给**真实值**（之前恒 0/0755/0444）；缺 x 进不去 -> -EACCES。
// ★ A4-2a：接受相对路径（按当前进程的 cwd 拼成绝对路径）。
static int64_t lx64_stat_path64(uint64_t nr, uint64_t path_va, uint64_t st_va) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (!user64_range_ok64(st_va, 144)) { syscall64_deny64(nr, st_va); return -LX64_EFAULT; }
    Fs64Stat64 si;
    const int rc = fs64_stat64(-1, path, &si);
    if (rc != 0) return (rc == -13) ? -LX64_EACCES : -LX64_ENOENT;
    uint32_t mode = si.mode;
    if ((mode & VFS64_S_IFMT) == 0) mode = (si.type == VFS64_TYPE_DIR) ? (LX64_S_IFDIR | 0755u) : (LX64_S_IFREG | 0644u);
    uint8_t st[144];
    lx64_fill_stat64_ex(st, mode, si.size, si.uid, si.gid);
    lx64_copy_to_user64(st_va, st, 144);
    return 0;
}

// ---- 17）pread64（★ 本批新增）：从文件偏移 off 读 len 字节，**不动** fd 的游标 ----
// 为什么必须有它：动态链接器（musl 的 map_library）读 ELF 头/程序头表用的是 pread；
// glibc 的 ld.so 也有 pread 路径。老实现没有这个号 -> `[SYSCALL] enosys nr=17`。
// 落地：fd -> (统一卷号, 规范化路径)（fd64_where64）-> fs64_read_range64（按偏移分块读）——
// 与 fd64 的普通 read 走同一套底层原语，但**不**碰 OpenFile64.off（Linux 语义）。
static int64_t lx64_pread64(uint64_t nr, uint64_t fd_va, uint64_t buf, uint64_t len, uint64_t off) {
    const int fd = (int)fd_va;
    if (len == 0) return 0;
    if (fd > 2 && fd >= (uint64_t)FD64_MAX) { syscall64_deny64(nr, fd_va); return -LX64_EBADF; }
    if (fd <= 2 && !fd64_slot_used64(fd)) { syscall64_deny64(nr, fd_va); return -LX64_EBADF; }
    if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
    if (len > LX64_READ_MAX) len = LX64_READ_MAX;
    int vol = -1;
    char path[FD64_PATH_MAX];
    if (fd64_where64(fd, &vol, path, (int)sizeof(path)) != 0) {
        syscall64_deny64(nr, fd_va);
        return -LX64_EINVAL;                         // pipe/tty 之类没有偏移语义（Linux 是 -ESPIPE）
    }
    uint32_t got = 0;
    if (fs64_read_range64(vol, path, (uint32_t)off, (void*)(uintptr_t)buf, (uint32_t)len, &got) != 0) {
        syscall64_deny64(nr, fd_va);
        return -LX64_EIO;
    }
    return (int64_t)got;                             // 到 EOF 返回短读（Linux 同）
}
// ---- 21）access：真按 r/w/x 判定（★ P4；FAT/旧卷没有权限模型 -> 恒允许）----
// ★ A4-2a：接受相对路径。
static int64_t lx64_access64(uint64_t nr, uint64_t path_va, uint64_t mode) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    const int rc = fs64_access64(-1, path, (uint32_t)mode & 7u);
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    return -LX64_ENOENT;
}
// ==================== ★ P4：身份 / 模式 / 属主 系统调用 ====================
// 凭证来源（与 VFS 完全同一份，见 vfs64.h 的"★ P4 权限"）：
//   * 有进程上下文（ring3 程序）-> proc64 的**每进程** uid/gid/euid/egid；
//   * 没有（终端/桌面 = 任务 0、安装介质内核）-> vfs64 的会话身份（userdb64 设的那份）。
// 语义裁剪（如实标注）：
//   * x86_64 **没有** seteuid/setegid 系统调用（glibc 用 setresuid/setresgid 实现）—— 这里实现
//     105 setuid / 106 setgid / 113 setreuid / 114 setregid / 117 setresgid / 118 setresuid；
//     "-1"（0xFFFFFFFF）表示"这一项不改"（Linux 语义）。
//   * **不维护 saved-set-uid**（setresuid 的第三项忽略）；因此"root 降权之后还能不能再回来"按
//     Linux 的 setuid 语义走：root 调 setuid(x) 会把 ruid/euid 都设成 x，之后就不是 root 了（不可逆）。
static void lx64_cred64(uint32_t* uid, uint32_t* gid, uint32_t* euid, uint32_t* egid) {
    uint32_t u = 0, g = 0, eu = 0, eg = 0;
    if (proc64_get_cred64 && proc64_get_cred64(&u, &g, &eu, &eg) == 0) {
        if (uid) *uid = u; if (gid) *gid = g; if (euid) *euid = eu; if (egid) *egid = eg;
        return;
    }
    Vfs64Cred64 c;
    vfs64_get_cred64(&c);
    if (uid) *uid = c.uid; if (gid) *gid = c.gid; if (euid) *euid = c.euid; if (egid) *egid = c.egid;
}
// 统一入口：-1（0xFFFFFFFF）= 不改；非 root 只允许在"已有的 uid/euid（gid/egid）"里取值。
// 没有进程上下文（安装内核）-> -EPERM（诚实：那里没有身份可改）。
static int64_t lx64_apply_cred64(uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid) {
    uint32_t cu = 0, cg = 0, ceu = 0, ceg = 0;
    lx64_cred64(&cu, &cg, &ceu, &ceg);
    const uint32_t nu  = (uid  == 0xFFFFFFFFu) ? cu  : uid;
    const uint32_t ng  = (gid  == 0xFFFFFFFFu) ? cg  : gid;
    const uint32_t neu = (euid == 0xFFFFFFFFu) ? ceu : euid;
    const uint32_t neg = (egid == 0xFFFFFFFFu) ? ceg : egid;
    if (ceu != 0) {                                   // 非 root：不能凭空提权
        const bool uok = (nu == cu || nu == ceu) && (neu == cu || neu == ceu);
        const bool gok = (ng == cg || ng == ceg) && (neg == cg || neg == ceg);
        if (!uok || !gok) return -LX64_EPERM;
    }
    if (!(proc64_set_cred64 && proc64_current_pid64 && proc64_current_pid64() > 0)) return -LX64_EPERM;
    if (proc64_set_cred64(nu, ng, neu, neg) != 0) return -LX64_EPERM;
    return 0;
}
static int64_t lx64_getuid64()  { uint32_t v = 0; lx64_cred64(&v, nullptr, nullptr, nullptr); return (int64_t)v; }
static int64_t lx64_geteuid64() { uint32_t v = 0; lx64_cred64(nullptr, nullptr, &v, nullptr); return (int64_t)v; }
static int64_t lx64_getgid64()  { uint32_t v = 0; lx64_cred64(nullptr, &v, nullptr, nullptr); return (int64_t)v; }
static int64_t lx64_getegid64() { uint32_t v = 0; lx64_cred64(nullptr, nullptr, nullptr, &v); return (int64_t)v; }
// chmod/fchmod：mode 原样交给 vfs64（它只接受类型位 + 0777）；越权/只读卷/旧卷按 errno 原样回报。
static int64_t lx64_chmod_path64(uint64_t path_va, uint64_t mode) {
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, LX64_PATH_MAX) != 0) return -LX64_EFAULT;
    const int rc = fs64_chmod64(-1, path, (uint32_t)mode);
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    return -LX64_EPERM;                              // -1：非属主/非 root / 不存在 / 旧卷无字段
}
static int64_t lx64_fchmod64(uint64_t fd, uint64_t mode) {
    int fvol = -1;
    char fpath[FD64_PATH_MAX];
    const int r = fd64_where64((int)fd, &fvol, fpath, (int)sizeof(fpath));
    if (r != 0) return r;
    const int rc = fs64_chmod64(fvol, fpath, (uint32_t)mode);
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    return -LX64_EPERM;
}
// chown/fchown：只有 root 能改（vfs64 内部判定）；owner/group 传 -1 = 不改那一项（Linux 语义）。
static int64_t lx64_chown_path64(uint64_t path_va, uint64_t owner, uint64_t group) {
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, LX64_PATH_MAX) != 0) return -LX64_EFAULT;
    const int rc = fs64_chown64(-1, path, (uint32_t)owner, (uint32_t)group);
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    return -LX64_EPERM;                              // 非 root / 不存在 / 旧卷无字段
}
static int64_t lx64_fchown64(uint64_t fd, uint64_t owner, uint64_t group) {
    int fvol = -1;
    char fpath[FD64_PATH_MAX];
    const int r = fd64_where64((int)fd, &fvol, fpath, (int)sizeof(fpath));
    if (r != 0) return r;
    const int rc = fs64_chown64(fvol, fpath, (uint32_t)owner, (uint32_t)group);
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    return -LX64_EPERM;
}
// umask：只影响**新建**文件/目录的模式（vfs64 内部：默认模式 & ~umask）。返回旧值（Linux 语义）。
static int64_t lx64_umask64(uint64_t mask) { return (int64_t)vfs64_umask64((uint32_t)mask); }

// ---- 89）readlink：只对 /proc/self/exe 给出真实值（当前进程的映像路径）----
static int64_t lx64_readlink64(uint64_t nr, uint64_t path_va, uint64_t buf_va, uint64_t size) {
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, LX64_PATH_MAX) != 0) { syscall64_deny64(nr, path_va); return -LX64_EFAULT; }
    if (size == 0) return -LX64_EINVAL;
    char exe[PROC64_PATH_MAX];
    const int have = lx64_have_proc64() ? proc64_exe_path64(exe, (uint32_t)sizeof(exe)) : 0;
    if (have == 0 && !(path[0] == '/' && path[1] == 'p' && path[2] == 'r' && path[3] == 'o' &&
                       path[4] == 'c' && path[5] == '/' && path[6] == 's' && path[7] == 'e' &&
                       path[8] == 'l' && path[9] == 'f' && path[10] == '/' && path[11] == 'e' &&
                       path[12] == 'x' && path[13] == 'e' && path[14] == 0)) {
        // ★ v0.7.0（P1）：不是 /proc/self/exe -> 试 VFS 里的符号链接
        //   Linux 语义：不是符号链接 -> EINVAL；目标比 size 长 -> 截断返回（不报错）。
        char tgt2[LX64_PATHR_MAX];
        const int tl = vfs64_readlink64(path, tgt2, (int)sizeof(tgt2));
        if (tl < 0) return -LX64_EINVAL;
        uint32_t tkc = (uint32_t)tl;
        if (tkc > (uint32_t)size) tkc = (uint32_t)size;
        if (!user64_range_ok64(buf_va, tkc)) { syscall64_deny64(nr, buf_va); return -LX64_EFAULT; }
        lx64_copy_to_user64(buf_va, tgt2, (int)tkc);
        return (int64_t)tkc;
    }
    uint32_t n = 0;
    while (exe[n] && n + 1u < (uint32_t)size) n++;
    if (!user64_range_ok64(buf_va, n)) { syscall64_deny64(nr, buf_va); return -LX64_EFAULT; }
    lx64_copy_to_user64(buf_va, exe, n);                  // readlink 不补 NUL（Linux 语义）
    return (int64_t)n;
}
// ---- 83）mkdir / 87）unlink：真写盘（走 vfs64）----
// 为什么要临时开中断：ATA 的等待是"IRQ14 中断驱动 + 超时回退 PIO 轮询"，全程关中断会走慢路径。
// 为什么现在开中断是安全的：批次 C 起 syscall 入口用的是**每任务**自己的内核栈
// （见 task64.cpp），中断帧压在同一个栈的更高处，不会覆盖 syscall 帧；再用一个 busy 标志
// 把"VFS 变更"变成单飞行者（另一个进程同时来会拿到 -EBUSY，而不是交错写坏卷）。
static volatile int g_lx_vfs_busy64 = 0;
static int64_t lx64_fs_mutate64(uint64_t nr, uint64_t path_va, int is_mkdir) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));   // ★ A4-2a：相对路径
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    const int rc = is_mkdir ? vfs64_mkdir(path) : vfs64_unlink(path);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    return rc == 0 ? 0 : -LX64_ENOENT;
}

// ---- ★ v0.7.0（P1）：88）symlink / 86）link ----
// 为什么 P1 先做这两个：跑真实 Linux 程序（含包管理器）时，`/usr/lib/libc.so -> libc.so.6`
// 这种**文件级符号链接**是硬需求；而 VimtuFS2 以前只有 FILE/DIR 两种 inode 类型，建不出来。
// 现在卷格式加了 type=3（目标字符串存第一个数据块），VFS 侧 `path_resolve` 会跟随**最后一级**
// 符号链接（最多 8 层）——目录级别名由路径映射层负责，所以这里不需要展开中间段。
static int64_t lx64_symlink64(uint64_t nr, uint64_t tgt_va, uint64_t link_va) {
    char tgt[LX64_PATHR_MAX];
    char lnk[LX64_PATHR_MAX];
    if (lx64_user_str64(tgt_va, tgt, (uint32_t)sizeof(tgt)) != 0) { syscall64_deny64(nr, tgt_va); return -LX64_EFAULT; }
    const int rr = lx64_resolve_path64(link_va, lnk, (uint32_t)sizeof(lnk));
    if (rr != 0) { syscall64_deny64(nr, link_va); return rr; }
    if (!tgt[0]) return -LX64_ENOENT;
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    const int rc = vfs64_symlink64(tgt, lnk);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    return rc == 0 ? 0 : -LX64_EACCES;
}

// 86）link：VimtuFS2 的目录项**内嵌在 inode 里**（一个 inode 只有一个名字），所以不支持硬链接。
// 如实拒绝 + 打点，不假装成功 —— 假装成功会让程序以为两个名字共享同一份内容。
static int64_t lx64_link64(uint64_t nr, uint64_t old_va, uint64_t new_va) {
    (void)old_va; (void)new_va;
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] link unsupported (VimtuFS2 inode carries its own name) nr=");
    dbg64_dec(nr);
    dbg64_nl();
    dbg64_line_end64();
    return -LX64_EPERM;
}

// ==================== ★ A4-2a：工具链必需的新系统调用 ====================
// 80）chdir / 82）rename / 84）rmdir / 132）utime —— 语义与错误码逐条写在 docs/应用层与系统调用说明.md
// 的"A4-2a"一节；这里只放实现要点：
//   * chdir：每进程 cwd（proc64 里那份），相对路径由 lx64_resolve_path64 拼绝对路径；
//   * rename：同目录改名走 vfs64_rename64（只改 name）；**跨目录移动**走 vfs64_rename_to64
//     （★ A4-4b：改 inode 的 parent+name，一次落盘；目录移动维护两边 nlink、拒绝移进自己的子树）；
//   * rmdir：非空目录先自己判断（-ENOTEMPTY），文件 -ENOTDIR，不存在 -ENOENT（Linux 口径）；
//   * utime：路径必须存在（-ENOENT），times == NULL 是幂等成功；**显式时间**（★ A4-4b 起）
//     把 struct utimbuf 的 modtime（Unix 秒，UTC）写进 inode mtime（actime 无字段可落 -> 日志里
//     如实写明"只落了 mtime"）；超出 2000..2063 -> -EINVAL。
// VFS 变更单飞行者（与 mkdir/unlink 同一套：见上面 g_lx_vfs_busy64 的注释）。

// 取"父目录"（写进 out）与"最后一段名字"（返回指向 path 内部的指针；没有 '/' 返回 nullptr）
static const char* lx64_split_path64(const char* path, char* out, uint32_t cap) {
    int last = -1;
    for (int i = 0; path[i]; i++) if (path[i] == '/') last = i;
    if (last < 0) return nullptr;
    const char* base = path + last + 1;
    int n = 0;
    if (last == 0) { out[0] = '/'; out[1] = 0; return base; }     // 根下的名字
    for (int i = 0; i < last && n + 1 < (int)cap; i++) out[n++] = path[i];
    out[n] = 0;
    return base;
}

// ---- 80）chdir ----
static int64_t lx64_chdir64(uint64_t nr, uint64_t path_va) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (!proc64_chdir64) return -LX64_ENOSYS;                // 安装内核不链 proc64：如实 -ENOSYS
    const int rc = proc64_chdir64(path);
    if (rc == 0) return 0;
    if (rc == -2)  return -LX64_ENOENT;                      // 不存在
    if (rc == -20) return -LX64_ENOTDIR;                     // 不是目录
    return -LX64_ENOSYS;                                     // 没有进程上下文（终端/内核线程）
}

// ---- 82）rename ----
static int64_t lx64_rename64(uint64_t nr, uint64_t old_va, uint64_t new_va) {
    char oldp[LX64_PATHR_MAX], newp[LX64_PATHR_MAX];
    int rr = lx64_resolve_path64(old_va, oldp, (uint32_t)sizeof(oldp));
    if (rr != 0) { syscall64_deny64(nr, old_va); return rr; }
    rr = lx64_resolve_path64(new_va, newp, (uint32_t)sizeof(newp));
    if (rr != 0) { syscall64_deny64(nr, new_va); return rr; }
    char odir[LX64_PATHR_MAX], ndir[LX64_PATHR_MAX];
    const char* obase = lx64_split_path64(oldp, odir, (uint32_t)sizeof(odir));
    const char* nbase = lx64_split_path64(newp, ndir, (uint32_t)sizeof(ndir));
    if (!obase || !nbase || !obase[0] || !nbase[0]) return -LX64_EINVAL;
    // 源必须存在（Linux：源缺失 = ENOENT）；vfs64 的 rename 也会判，这里先给出准确 errno
    Fs64Stat64 src_st;
    if (fs64_stat64(-1, oldp, &src_st) != 0) return -LX64_ENOENT;
    // 同一父目录？比较字符串：不等 = 跨目录移动（★ A4-4b 起有原语：fs64_rename_to64）
    int same_dir = 1;
    for (int i = 0; odir[i] || ndir[i]; i++) { if (odir[i] != ndir[i]) { same_dir = 0; break; } }
    // 目标已存在时怎么办：★ v0.14.2 改口径。POSIX rename 对**已存在的普通文件目标**是
    // "替换"，而这里旧代码一见目标存在就 `-EEXIST` 直接返回，连 vfs64 都不进 —— 于是所有
    // "写 tmp 再 rename 发布"的原子保存全废。实机证据（浏览器 localStorage，同目录
    // ls.dat.tmp -> ls.dat 且 ls.dat 已存在）：
    //   [JS] localStorage save FAIL rename errno=17
    // 现在：普通文件目标放行给 vfs64（它会释放目标 inode 再改名）；目标还是目录就照旧拒绝。
    {
        Fs64Stat64 dst_st;
        int same_name = 1;
        for (int i = 0; oldp[i] || newp[i]; i++) { if (oldp[i] != newp[i]) { same_name = 0; break; } }
        if (!same_name && fs64_stat64(-1, newp, &dst_st) == 0 &&
            dst_st.type == VFS64_TYPE_DIR)
            return -LX64_EEXIST;                 // 目标目录已存在：不做目录替换（保持原语义）
    }
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    // 同目录 -> vfs64_rename64（只改 name）；跨目录 -> fs64_rename_to64（改 parent+name，一次落盘）
    const int rc = same_dir ? vfs64_rename64(oldp, nbase) : fs64_rename_to64(-1, oldp, newp);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    if (rc == 0) return 0;
    if (rc == -LX64_EACCES) return -LX64_EACCES;             // 目录 w+x 不足（vfs64 已打点）
    if (rc == -LX64_EROFS)  return -LX64_EROFS;              // 只读卷（FAT -> -FS64_EROFS）
    if (rc == -LX64_EINVAL) return -LX64_EINVAL;             // 目录移进自己的子树（vfs64 返回 -22）
    if (rc == -21) return -21;                               // 目标是非目录但不可替换（vfs64 EISDIR）
    return -LX64_ENOENT;                                     // 源不存在/名字非法/目标已存在/目标父目录不可用
}

// ---- 84）rmdir ----
static int64_t lx64_rmdir64(uint64_t nr, uint64_t path_va) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (path[0] == '/' && path[1] == 0) return -LX64_EBUSY;  // 根目录不可删（Linux：EBUSY）
    Fs64Stat64 si;
    if (fs64_stat64(-1, path, &si) != 0) return -LX64_ENOENT;
    if (si.type != VFS64_TYPE_DIR) return -LX64_ENOTDIR;
    // 非空判定：用目录句柄列一次（fd64 的缓存）；有任一条 -> -ENOTEMPTY（Linux 口径）
    {
        const int dfd = fd64_opendir64(path);
        if (dfd < 0) return (dfd == -13) ? -LX64_EACCES : -LX64_ENOENT;
        char nm[FD64_NAME_MAX];
        uint32_t fty = 0, fsz = 0;
        const int has = fd64_readdir64(dfd, nm, (int)sizeof(nm), &fty, &fsz);
        (void)fd64_close64(dfd);
        if (has != 0) return -LX64_ENOTEMPTY;
    }
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    const int rc = vfs64_rmdir64(path);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    return rc == 0 ? 0 : -LX64_ENOENT;
}

// ★ A4-4b：Unix 秒 -> VimtuOS 打包时间（utime(132) 显式时间用）。
// 口径 **UTC**（本内核没有时区/夏令时；vfs64_pack_time64 只接受 2000..2063 的打包格式）。
// 算法 = Howard Hinnant 的 civil_from_days（整数、无闰秒表、不需要任何 libc 时间函数）。
// 返回 0 = 成功（*out 已填）；-1 = 超出可表示范围（packed == 0）。
static int lx64_pack_unix_time64(int64_t sec, uint32_t* out) {
    int64_t days = sec / 86400;
    int64_t rem  = sec % 86400;
    if (rem < 0) { rem += 86400; days -= 1; }              // 负秒数（1970 之前）：向负无穷取整
    const int hour = (int)(rem / 3600);
    const int minu = (int)((rem % 3600) / 60);
    const int secd = (int)(rem % 60);
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const uint32_t doe = (uint32_t)(z - era * 146097);                        // [0, 146096]
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;   // [0, 399]
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);             // [0, 365]
    const uint32_t mp  = (5 * doy + 2) / 153;                                 // [0, 11]
    const int day   = (int)(doy - (153 * mp + 2) / 5 + 1);                    // [1, 31]
    const int month = (int)mp + (mp < 10 ? 3 : -9);                           // [1, 12]
    const int year  = (int)yoe + (int)(era * 400) + (month <= 2 ? 1 : 0);
    const uint32_t packed = vfs64_pack_time64(year, month, day, hour, minu, secd);
    if (packed == 0) return -1;
    if (out) *out = packed;
    return 0;
}
// ---- 132）utime(path, const struct utimbuf*) ----
static int64_t lx64_utime64(uint64_t nr, uint64_t path_va, uint64_t times_va) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    Fs64Stat64 si;
    if (fs64_stat64(-1, path, &si) != 0) return -LX64_ENOENT;
    if (times_va == 0) {
        // utime(path, NULL) = "两个时间都置为现在"。本内核的文件时间由**写路径**打戳（vfs64 每次写
        // 都更新 mtime），所以"置为现在"对刚调用它的 gzip 来说就是**当前状态**：幂等返回 0。
        return 0;
    }
    if (!user64_range_ok64(times_va, 16)) { syscall64_deny64(nr, times_va); return -LX64_EFAULT; }
    // ★ A4-4b：显式时间。struct utimbuf { time_t actime; time_t modtime; }（16 B）。
    // 只落地 **modtime -> inode mtime**（VimtuFS2 没有 atime 字段：actime 如实忽略并写在日志里，
    // 不假装两个都写了）。时间口径 = Unix 秒按 **UTC** 折算；超出 2000..2063 -> -EINVAL。
    const uint8_t* tp = (const uint8_t*)(uintptr_t)times_va;
    int64_t modtime = 0;
    for (int i = 0; i < 8; i++) modtime |= (int64_t)((uint64_t)tp[8 + i] << (8 * i));
    uint32_t packed = 0;
    if (lx64_pack_unix_time64(modtime, &packed) != 0) {
        dbg64_line_begin64();
        dbg64_str("[SYSCALL] utime nr=132 path=");
        dbg64_str(path);
        dbg64_str(" sec=");
        dbg64_dec((uint64_t)modtime);
        dbg64_str(" -> -EINVAL (out of 2000..2063 representable range)\n");
        dbg64_nl();
        dbg64_line_end64();
        return -LX64_EINVAL;
    }
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    const int rc = fs64_set_mtime64(-1, path, packed);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    if (rc == 0) {
        dbg64_line_begin64();
        dbg64_str("[SYSCALL] utime nr=132 path=");
        dbg64_str(path);
        dbg64_str(" mtime=");
        dbg64_dec((uint64_t)modtime);
        dbg64_str(" (actime ignored: no atime field in VimtuFS2)\n");
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    if (rc == -LX64_EACCES) return -LX64_EACCES;
    if (rc == -LX64_EROFS)  return -LX64_EROFS;
    return -LX64_EIO;                                        // 写盘失败 / 旧卷没有 mtime 字段（已打点）
}

// ---- 24）sched_yield / 35）nanosleep / 34）pause / 37）alarm ----
static int64_t lx64_nanosleep64(uint64_t nr, uint64_t req_va, uint64_t rem_va) {
    (void)rem_va;
    if (!user64_range_ok64(req_va, 16)) { syscall64_deny64(nr, req_va); return -LX64_EFAULT; }
    const uint8_t* p = (const uint8_t*)(uintptr_t)req_va;
    uint64_t sec = 0, nsec = 0;
    ISO64_STAC64();                                     // ★ v0.12.0：读用户 timespec 的 16 字节
    for (int i = 0; i < 8; i++) { sec |= (uint64_t)p[i] << (8 * i); nsec |= (uint64_t)p[8 + i] << (8 * i); }
    ISO64_CLAC64();
    uint64_t ms = sec * 1000u + nsec / 1000000u;
    if (ms > 60000u) ms = 60000u;                        // 有界：最多 60 秒（防挂死）
    if (ms == 0 && nsec > 0) ms = 1;
    if (ms) {
        if (task_sleep_ms64) task_sleep_ms64((uint32_t)ms);
        else {
            const uint64_t until = g_ticks64 + ms_to_ticks64((uint32_t)ms);
            uint64_t guard = 0;
            while (g_ticks64 < until && ++guard < 2000000000ULL) __asm__ volatile("hlt");
        }
    }
    return 0;
}
// ==================== ★ v0.7.1（P2）：futex + poll/select ====================
// 为什么是"轮询式等待"：本内核没有等待队列（task_sleep 是按 tick 唤醒扫描），
//   所以 FUTEX_WAIT / poll 用"每 1 ms 重查一次条件 + 有界超时"实现。
//   语义正确（值变了/有数据了就返回），代价是最多 1 ms 的唤醒延迟；不是忙等。
//   如实边界：FUTEX_WAKE 返回 val（"唤醒了 val 个"），而实际被唤醒的是轮询者 —— 打点里写明。
static const int64_t  LX64_POLLIN64   = 0x0001;
static const int64_t  LX64_POLLOUT64  = 0x0004;
static const int64_t  LX64_POLLERR64  = 0x0008;
static const int64_t  LX64_POLLHUP64  = 0x0010;
static const int64_t  LX64_POLLNVAL64 = 0x0020;
static const int64_t  LX64_ETIMEDOUT64 = 110;

struct Lx64PollFd64 { int32_t fd; int16_t events; int16_t revents; };

static void lx64_sleep_1ms64() {
    if (task_sleep_ms64) task_sleep_ms64(1);
    else {
        const uint64_t until = g_ticks64 + 1;
        uint64_t g = 0;
        while (g_ticks64 < until && ++g < 200000u) __asm__ volatile("hlt");
    }
}

// pf 指向**用户内存**（已过 range 检查）；返回就绪条数
static int64_t lx64_poll_core64(Lx64PollFd64* pf, uint32_t nfds, uint64_t timeout_ms) {
    const uint64_t t0 = g_ticks64;
    for (;;) {
        int ready = 0;
        bool has_sock = false;
        for (uint32_t i = 0; i < nfds; i++) {
            const int32_t fd = pf[i].fd;
            int32_t rev = 0;
            if (fd >= 0) {
                // ★ v0.12.2：socket handle 不进 fd 表（= 200+idx），原来这里一律 POLLNVAL。
                //   后果是 musl 的 getaddrinfo 在 `poll()` 上等不到 DNS 回包 ——
                //   这正是 `ping baidu.com` 报错的第二个根因。现在按 sock64 自己的就绪位判。
                int st;
#ifndef VIMTU_INSTALLER_MEDIA
                const bool is_sock = (fd >= (int32_t)SOCK64_FD_BASE) && sock64_is_socket64((int)fd);
                st = is_sock ? sock64_ready64((int)fd) : fd64_ready64((int)fd);
                if (is_sock) has_sock = true;
#else
                st = fd64_ready64((int)fd);          // 安装程序内核没有 socket 层
#endif
                if (st < 0) rev = (int32_t)LX64_POLLNVAL64;
                else {
                    if (st & FD64_READY_IN)  rev |= (int32_t)LX64_POLLIN64;
                    if (st & FD64_READY_OUT) rev |= (int32_t)LX64_POLLOUT64;
                    if (st & FD64_READY_HUP) rev |= (int32_t)LX64_POLLHUP64;
                }
                rev &= (int32_t)(pf[i].events | LX64_POLLERR64 | LX64_POLLHUP64 | LX64_POLLNVAL64);
            }
            pf[i].revents = (int16_t)rev;
            if (rev) ready++;
        }
        if (ready) return ready;
        if (timeout_ms == 0) return 0;
        if (timeout_ms != 0xFFFFFFFFull) {
            const uint64_t el_ms = (g_ticks64 - t0) * 1000u / PIT_HZ_64;
            if (el_ms >= timeout_ms) return 0;
        }
        // ★ v0.12.2：等 socket 的时候必须**自己驱动收包**（本内核的网卡是轮询式，没有收包中断）
#ifndef VIMTU_INSTALLER_MEDIA
        if (has_sock) net64_poll64();
#else
        (void)has_sock;                                    // 安装程序内核没有 socket 层
#endif
        lx64_sleep_1ms64();
    }
}

// ---- 7）poll(fds, nfds, timeout_ms) ----
static int64_t lx64_poll64(uint64_t nr, uint64_t fds_va, uint64_t nfds, uint64_t timeout_ms) {
    if (nfds > 64u) return -LX64_EINVAL;                 // 有界：> 64 个 fd 直接拒（不静默截断）
    if (nfds == 0) {
        if (timeout_ms) lx64_sleep_1ms64();              // poll(nullptr,0,ms) = sleep(ms)
        return 0;
    }
    if (!user64_range_ok64(fds_va, nfds * sizeof(Lx64PollFd64))) { syscall64_deny64(nr, fds_va); return -LX64_EFAULT; }
    const int64_t r = lx64_poll_core64((Lx64PollFd64*)(uintptr_t)fds_va, (uint32_t)nfds, timeout_ms);
    return r;
}

// ---- 271）ppoll(fds, nfds, timespec*, sigmask, sigsetsize) ----
static int64_t lx64_ppoll64(uint64_t nr, uint64_t fds_va, uint64_t nfds, uint64_t ts_va,
                            uint64_t sm_va, uint64_t sm_size) {
    (void)sm_va; (void)sm_size;                          // 本内核不投递信号：sigmask 忽略（如实）
    uint64_t ms = 0xFFFFFFFFull;
    if (ts_va) {
        if (!user64_range_ok64(ts_va, 16)) { syscall64_deny64(nr, ts_va); return -LX64_EFAULT; }
        const uint8_t* p = (const uint8_t*)(uintptr_t)ts_va;
        uint64_t sec = 0, nsec = 0;
        for (int i = 0; i < 8; i++) { sec |= (uint64_t)p[i] << (8 * i); nsec |= (uint64_t)p[8 + i] << (8 * i); }
        ms = sec * 1000u + nsec / 1000000u;
        if (ms > 600000u) ms = 600000u;                  // 有界 10 分钟
    }
    return lx64_poll64(nr, fds_va, nfds, ms);
}

// ---- 23）select(nfds, rd, wr, ex, timeval*)，只支持 nfds <= 64（fd_set 前 64 位）----
static int64_t lx64_select64(uint64_t nr, uint64_t nfds, uint64_t rd_va, uint64_t wr_va,
                             uint64_t ex_va, uint64_t tv_va) {
    (void)ex_va;                                         // 异常集合忽略（Linux 上基本不用）
    if (nfds > 64u) {
        dbg64_line_begin64();
        dbg64_str("[SYSCALL] select nfds>64 -> EINVAL nfds=");
        dbg64_dec(nfds);
        dbg64_nl();
        dbg64_line_end64();
        return -LX64_EINVAL;                             // 有界，不静默忽略高位
    }
    uint64_t rd = 0, wr = 0;
    if (rd_va) {
        if (!user64_range_ok64(rd_va, 8)) { syscall64_deny64(nr, rd_va); return -LX64_EFAULT; }
        for (int i = 0; i < 8; i++) rd |= (uint64_t)((const uint8_t*)(uintptr_t)rd_va)[i] << (8 * i);
    }
    if (wr_va) {
        if (!user64_range_ok64(wr_va, 8)) { syscall64_deny64(nr, wr_va); return -LX64_EFAULT; }
        for (int i = 0; i < 8; i++) wr |= (uint64_t)((const uint8_t*)(uintptr_t)wr_va)[i] << (8 * i);
    }
    uint64_t ms = 0xFFFFFFFFull;
    if (tv_va) {
        if (!user64_range_ok64(tv_va, 16)) { syscall64_deny64(nr, tv_va); return -LX64_EFAULT; }
        const uint8_t* p = (const uint8_t*)(uintptr_t)tv_va;
        uint64_t sec = 0, us = 0;
        for (int i = 0; i < 8; i++) { sec |= (uint64_t)p[i] << (8 * i); us |= (uint64_t)p[8 + i] << (8 * i); }
        ms = sec * 1000u + us / 1000u;
        if (ms > 600000u) ms = 600000u;
    }
    Lx64PollFd64 pf[64];
    uint32_t n = 0;
    for (uint32_t i = 0; i < (uint32_t)nfds && n < 64u; i++) {
        int16_t ev = 0;
        if ((rd >> i) & 1u) ev |= (int16_t)LX64_POLLIN64;
        if ((wr >> i) & 1u) ev |= (int16_t)LX64_POLLOUT64;
        if (!ev) continue;
        pf[n].fd = (int32_t)i; pf[n].events = ev; pf[n].revents = 0;
        n++;
    }
    const int64_t r = lx64_poll_core64(pf, n, ms);
    // 回写 fd_set（就绪的位保留，其余清 0）
    uint64_t orr = 0, owr = 0;
    for (uint32_t k = 0; k < n; k++) {
        if (!pf[k].revents) continue;
        const uint32_t fd = (uint32_t)pf[k].fd;
        if (pf[k].revents & (LX64_POLLIN64 | LX64_POLLHUP64)) orr |= 1ull << fd;
        if (pf[k].revents & LX64_POLLOUT64) owr |= 1ull << fd;
    }
    if (rd_va) for (int i = 0; i < 8; i++) ((uint8_t*)(uintptr_t)rd_va)[i] = (uint8_t)(orr >> (8 * i));
    if (wr_va) for (int i = 0; i < 8; i++) ((uint8_t*)(uintptr_t)wr_va)[i] = (uint8_t)(owr >> (8 * i));
    return r;
}

// ---- \u2605 v0.7.3\uff08P2 \u7b2c\u4e8c\u6279\uff09\uff1a291 epoll_create1 / 233 epoll_ctl / 232 epoll_wait ----
// struct epoll_event \u5728 x86_64 \u4e0a\u662f **packed 12 \u5b57\u8282**\uff08uint32 events + uint64 data\uff09\uff0c
// \u6240\u4ee5\u8fd9\u91cc\u6309\u5b57\u8282\u624b\u5199\u5e8f\u5217\u5316\uff0c\u4e0d\u80fd\u76f4\u63a5\u7528\u7ed3\u6784\u4f53\u8d4b\u503c\uff08\u4f1a\u5bf9\u9f50\u5230 16 \u5b57\u8282\uff09\u3002
// ==================== \u2605 v0.7.4\uff08P2 \u7b2c\u4e09\u6279\uff09\uff1aLinux socket ====================
// handle \u4e0d\u8fdb fd \u8868\uff08= SOCK64_FD_BASE + idx\uff0c\u4e0e epoll \u540c\u4e00\u7b56\u7565\uff09\u3002
// \u5b9e\u5982\u8fb9\u754c\uff1asocket handle \u4e0d\u80fd\u76f4\u63a5\u4e22\u7ed9 poll/select\uff08\u90a3\u91cc\u6309 fd \u8868\u67e5\uff09\u3002
#ifndef VIMTU_INSTALLER_MEDIA      // 安装程序内核不带 socket 层（无网络）：实现与 case 都不编
static int64_t lx64_socket64(uint64_t nr, uint64_t dom, uint64_t type, uint64_t proto) {
    (void)nr;
    if (dom != 2u) return -97;                                // -EAFNOSUPPORT（只支持 AF_INET）
    const int t = (int)(type & 0xFu);                          // 去掉 SOCK_NONBLOCK/CLOEXEC 位
    int k = 0;
    if (t == 1) k = SOCK64_T_TCP;
    else if (t == 2) k = SOCK64_T_UDP;
    // ★ v0.9.39：SOCK_RAW(3) + IPPROTO_ICMP(1) = busybox `ping` 要的那种 socket。
    //   只放行 ICMP 这一种原始协议（其它 raw 协议一律 -EPROTONOSUPPORT，不假装支持）。
    else if (t == 3 && proto == 1u) k = SOCK64_T_ICMP;
    else if (t == 3) return -93;                              // -EPROTONOSUPPORT
    const int h = sock64_create64(k);
    if (h < 0) return -24;                                    // -EMFILE（实例用尽）
    dbg64_str("[SOCK64] create dom=2 type=");
    dbg64_dec((uint64_t)t);
    dbg64_str(" proto=");
    dbg64_dec(proto);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)h);
    dbg64_str(" ok=1");
    dbg64_nl();
    return (int64_t)h;
}

// ★ v0.9.39：bind(49)。raw ICMP 必须能成功（busybox 的 xbind 失败即整个退出）。
//   非 socket 的 fd 仍保留既有 -EOPNOTSUPP 语义，不改变别人的行为。
// 前向声明：lx64_bind_s64 要用它，而它的定义在这个文件更下面（sockaddr_in 解析）
static int lx64_sockaddr_in64(uint64_t nr, uint64_t va, uint32_t* ip_out, uint16_t* port_out);

static int64_t lx64_bind_s64(uint64_t nr, uint64_t fd, uint64_t va, uint64_t len) {
    (void)len;
    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -95;                                   // -EOPNOTSUPP（不是 socket）
    uint32_t ip = 0;
    uint16_t port = 0;
    const int rc = lx64_sockaddr_in64(nr, va, &ip, &port);
    if (rc != 0) return rc;
    const int b = sock64_bind64(sh, ip, port);
    if (b == 0) return 0;
    return (b == -88) ? -88 : -22;
}

// sockaddr_in\uff1afamily(2) port(2, \u7f51\u7edc\u5e8f) addr(4, \u7f51\u7edc\u5e8f)
static int lx64_sockaddr_in64(uint64_t nr, uint64_t va, uint32_t* ip_out, uint16_t* port_out) {
    if (!va) return -LX64_EFAULT;
    if (!user64_range_ok64(va, 16)) { syscall64_deny64(nr, va); return -LX64_EFAULT; }
    const uint8_t* p = (const uint8_t*)(uintptr_t)va;
    if (((uint16_t)p[0] | ((uint16_t)p[1] << 8)) != 2u) return -97;
    if (ip_out) {
        uint32_t ip = 0;
        for (int i = 0; i < 4; i++) ip |= (uint32_t)p[4 + i] << (8 * i);
        *ip_out = ip;
    }
    if (port_out) *port_out = (uint16_t)(((uint16_t)p[2] << 8) | p[3]);
    return 0;
}

static int64_t lx64_connect_s64(uint64_t nr, uint64_t fd, uint64_t va, uint64_t len) {
    (void)len;
    uint32_t ip = 0;
    uint16_t port = 0;
    const int rc = lx64_sockaddr_in64(nr, va, &ip, &port);
    if (rc != 0) return rc;
    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -88;
    const int c = sock64_connect64(sh, ip, port, 3000);
    if (c == 0) return 0;
    return (c == -2) ? -110 : -111;                           // ETIMEDOUT / ECONNREFUSED
}

static int64_t lx64_sendto_s64(uint64_t nr, uint64_t fd, uint64_t buf_va, uint64_t len,
                               uint64_t flags, uint64_t addr_va, uint64_t addr_len) {
    (void)flags; (void)addr_len;
    if (!user64_range_ok64(buf_va, len)) { syscall64_deny64(nr, buf_va); return -LX64_EFAULT; }
    if (addr_va) {
        uint32_t ip = 0;
        uint16_t port = 0;
        const int rc = lx64_sockaddr_in64(nr, addr_va, &ip, &port);
        if (rc != 0) return rc;
        sock64_sendto_target64(sc64_sock_handle_of_fd(fd), ip, port);
    }
    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -LX64_EBADF;
    // ★ v0.12.2：socket 层会直接读用户缓冲 —— SMAP 打开时必须开窗（原来这里没有 STAC）。
    ISO64_STAC64();
    const int n = sock64_send64(sh, (const void*)(uintptr_t)buf_va, (int)len);
    ISO64_CLAC64();
    return n < 0 ? -32 : (int64_t)n;                          // -EPIPE
}

static int64_t lx64_recvfrom_s64(uint64_t nr, uint64_t fd, uint64_t buf_va, uint64_t len,
                                 uint64_t flags, uint64_t addr_va, uint64_t addr_len_va) {
    (void)flags;
    if (!user64_range_ok64(buf_va, len)) { syscall64_deny64(nr, buf_va); return -LX64_EFAULT; }
    // ★ v0.9.39：-EINTR 要原样透出（busybox `ping` 的 recvfrom 只在 errno==EINTR 时安静重试；
    //   被包成 -ECONNRESET 就会每被打断一次刷一行错误）。
    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -LX64_EBADF;
    // ★ v0.12.2：超时不再被吞成 ECONNRESET —— -EAGAIN 必须原样透出（"这一刻没数据" ≠ "连接断了"）；
    //   同时 socket 层会直接写用户缓冲，SMAP 下必须开窗（原来这里没有 STAC）。
    ISO64_STAC64();
    const int n = sock64_recv64(sh, (void*)(uintptr_t)buf_va, (int)len, 0);
    ISO64_CLAC64();
    if (n == -4) return -4;                                   // ★ v0.9.39：-EINTR 原样透出
    if (n == -11) return -11;                                 // ★ v0.12.2：-EAGAIN 原样透出
    if (n < 0) return -104;                                   // -ECONNRESET
    if (addr_va) {                                            // 回填源地址（UDP / ICMP 都回）
        uint32_t ip = 0;
        uint16_t port = 0;
        if (sock64_getname64(sh, &ip, &port, 1) == 0 && user64_range_ok64(addr_va, 16)) {
            ISO64_STAC64();
            uint8_t* q = (uint8_t*)(uintptr_t)addr_va;
            q[0] = 2; q[1] = 0;
            q[2] = (uint8_t)(port >> 8); q[3] = (uint8_t)port;
            for (int i = 0; i < 4; i++) q[4 + i] = (uint8_t)(ip >> (8 * i));
            for (int i = 8; i < 16; i++) q[i] = 0;
            if (addr_len_va && user64_range_ok64(addr_len_va, 4))
                *((uint32_t*)(uintptr_t)addr_len_va) = 16u;
            ISO64_CLAC64();
        }
    }
    return (int64_t)n;
}

// ==================== ★ v0.12.2：sendmsg(46) / recvmsg(47) ====================
// 为什么必须有：musl 的 `getaddrinfo` 收 DNS 回包走的是 **recvmsg**（它要靠 msg_name 拿到
// 回包的源地址来判断是哪个 nameserver 答的）。没有 47 号 → `[SYSCALL] enosys nr=47`，
// 查询发出去了、poll 也说可读（v0.12.2 修好了 poll 与 UDP 头），但**取不出来**，
// 最后仍然 `nslookup: can't resolve`。这是 `ping baidu.com` 报错的**第三个代码根因**。
//
// 结构体布局（x86_64 Linux，写死字节偏移，不 include 用户头）：
//   msghdr: 0 msg_name / 8 msg_namelen(4B) / 16 msg_iov / 24 msg_iovlen(8B)
//           32 msg_control / 40 msg_controllen(8B) / 48 msg_flags(4B)   —— 共 56 B
//   iovec : 0 iov_base / 8 iov_len(8B)                                 —— 共 16 B
// 如实边界：**只填 iov[0]**（iovlen>1 时余下的置 0、不报错）。DNS/HTTP 客户端都是单 iov。
static int64_t lx64_recvmsg64(uint64_t nr, uint64_t fd, uint64_t msg_va, uint64_t flags) {
    (void)flags;
    if (!user64_range_ok64(msg_va, 56)) { syscall64_deny64(nr, msg_va); return -LX64_EFAULT; }
    const uint8_t* mh = (const uint8_t*)(uintptr_t)msg_va;
    uint64_t name_va = 0, iov_va = 0, iovlen = 0, controllen = 0;
    uint32_t namelen = 0;
    ISO64_STAC64();
    for (int i = 0; i < 8; i++) name_va |= (uint64_t)mh[0 + i] << (8 * i);
    for (int i = 0; i < 4; i++) namelen |= (uint32_t)mh[8 + i] << (8 * i);
    for (int i = 0; i < 8; i++) iov_va |= (uint64_t)mh[16 + i] << (8 * i);
    for (int i = 0; i < 8; i++) iovlen |= (uint64_t)mh[24 + i] << (8 * i);
    for (int i = 0; i < 8; i++) controllen |= (uint64_t)mh[40 + i] << (8 * i);
    ISO64_CLAC64();
    (void)controllen;
    if (!iov_va || iovlen < 1 || !user64_range_ok64(iov_va, 16)) {
        syscall64_deny64(nr, iov_va); return -LX64_EFAULT;
    }
    uint64_t base = 0, blen = 0;
    ISO64_STAC64();
    const uint8_t* iov = (const uint8_t*)(uintptr_t)iov_va;
    for (int i = 0; i < 8; i++) base |= (uint64_t)iov[0 + i] << (8 * i);
    for (int i = 0; i < 8; i++) blen |= (uint64_t)iov[8 + i] << (8 * i);
    ISO64_CLAC64();
    if (blen > 65536u) blen = 65536u;                       // 有界
    if (!user64_range_ok64(base, blen)) { syscall64_deny64(nr, base); return -LX64_EFAULT; }

    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -LX64_EBADF;
    ISO64_STAC64();                                          // socket 层会直接写用户缓冲
    const int n = sock64_recv64(sh, (void*)(uintptr_t)base, (int)blen, 0);
    ISO64_CLAC64();
    if (n == -4) return -4;                                  // -EINTR
    if (n == -11) return -11;                                // -EAGAIN
    if (n < 0) return -104;                                  // -ECONNRESET

    uint32_t ip = 0;
    uint16_t port = 0;
    const bool have_peer = (sock64_getname64(sh, &ip, &port, 1) == 0);
    ISO64_STAC64();
    if (name_va && namelen >= 16u && user64_range_ok64(name_va, 16)) {
        uint8_t* q = (uint8_t*)(uintptr_t)name_va;
        q[0] = 2; q[1] = 0;
        q[2] = (uint8_t)(port >> 8); q[3] = (uint8_t)port;
        for (int i = 0; i < 4; i++) q[4 + i] = (uint8_t)(ip >> (8 * i));
        for (int i = 8; i < 16; i++) q[i] = 0;
        *((uint32_t*)(uintptr_t)(msg_va + 8)) = 16u;          // msg_namelen = 16
    } else if (name_va) {
        *((uint32_t*)(uintptr_t)(msg_va + 8)) = 0u;
    }
    *((uint32_t*)(uintptr_t)(msg_va + 48)) = 0u;              // msg_flags = 0
    ISO64_CLAC64();
    (void)have_peer;
    return (int64_t)n;
}

static int64_t lx64_sendmsg64(uint64_t nr, uint64_t fd, uint64_t msg_va, uint64_t flags) {
    (void)flags;
    if (!user64_range_ok64(msg_va, 56)) { syscall64_deny64(nr, msg_va); return -LX64_EFAULT; }
    const uint8_t* mh = (const uint8_t*)(uintptr_t)msg_va;
    uint64_t name_va = 0, iov_va = 0, iovlen = 0;
    ISO64_STAC64();
    for (int i = 0; i < 8; i++) name_va |= (uint64_t)mh[0 + i] << (8 * i);
    for (int i = 0; i < 8; i++) iov_va |= (uint64_t)mh[16 + i] << (8 * i);
    for (int i = 0; i < 8; i++) iovlen |= (uint64_t)mh[24 + i] << (8 * i);
    ISO64_CLAC64();
    if (!iov_va || iovlen < 1 || !user64_range_ok64(iov_va, 16)) {
        syscall64_deny64(nr, iov_va); return -LX64_EFAULT;
    }
    uint64_t base = 0, blen = 0;
    ISO64_STAC64();
    const uint8_t* iov = (const uint8_t*)(uintptr_t)iov_va;
    for (int i = 0; i < 8; i++) base |= (uint64_t)iov[0 + i] << (8 * i);
    for (int i = 0; i < 8; i++) blen |= (uint64_t)iov[8 + i] << (8 * i);
    ISO64_CLAC64();
    if (!user64_range_ok64(base, blen)) { syscall64_deny64(nr, base); return -LX64_EFAULT; }
    return lx64_sendto_s64(nr, fd, base, blen, 0, name_va, 0);
}

static int64_t lx64_sockname_s64(uint64_t nr, uint64_t fd, uint64_t va, uint64_t len_va, int peer) {
    uint32_t ip = 0;
    uint16_t port = 0;
    const int sh = sc64_sock_handle_of_fd(fd);
    if (sh < 0) return -88;                                   // -ENOTSOCK
    if (sock64_getname64(sh, &ip, &port, peer) != 0) return -88;
    if (va) {
        if (!user64_range_ok64(va, 16)) { syscall64_deny64(nr, va); return -LX64_EFAULT; }
        uint8_t* q = (uint8_t*)(uintptr_t)va;
        q[0] = 2; q[1] = 0;
        q[2] = (uint8_t)(port >> 8); q[3] = (uint8_t)port;
        for (int i = 0; i < 4; i++) q[4 + i] = (uint8_t)(ip >> (8 * i));
        for (int i = 8; i < 16; i++) q[i] = 0;
    }
    if (len_va && user64_range_ok64(len_va, 4)) *((uint32_t*)(uintptr_t)len_va) = 16u;
    return 0;
}

static int64_t lx64_sock_close64(uint64_t fd) {
    return sock64_close64((int)fd) == 0 ? 0 : -88;
}
#endif  // VIMTU_INSTALLER_MEDIA

static int64_t lx64_epoll_create1_64(uint64_t nr, uint64_t flags) {
    (void)nr; (void)flags;
    const int ep = fd64_epoll_create64();
    if (ep < 0) return -24;                                   // -EMFILE\uff08\u5b9e\u4f8b\u7528\u5c3d\uff09
    return (int64_t)ep;
}

static int64_t lx64_epoll_ctl_64(uint64_t nr, uint64_t ep, uint64_t op, uint64_t fd, uint64_t ev_va) {
    uint32_t events = 0;
    uint64_t data = 0;
    if (ev_va) {
        if (!user64_range_ok64(ev_va, 12)) { syscall64_deny64(nr, ev_va); return -LX64_EFAULT; }
        const uint8_t* p = (const uint8_t*)(uintptr_t)ev_va;
        for (int i = 0; i < 4; i++) events |= (uint32_t)p[i] << (8 * i);
        for (int i = 0; i < 8; i++) data |= (uint64_t)p[4 + i] << (8 * i);
    }
    const int rc = fd64_epoll_ctl64((int)ep, (int)op, (int)fd, events, data);
    return rc == 0 ? 0 : -LX64_EINVAL;
}

static int64_t lx64_epoll_wait_64(uint64_t nr, uint64_t ep, uint64_t ev_va, uint64_t maxev, uint64_t timeout_ms) {
    if (maxev == 0 || maxev > FD64_EP_ITEMS) return -LX64_EINVAL;
    if (!user64_range_ok64(ev_va, maxev * 12)) { syscall64_deny64(nr, ev_va); return -LX64_EFAULT; }
    uint32_t evs[FD64_EP_ITEMS];
    uint64_t ds[FD64_EP_ITEMS];
    const int n = fd64_epoll_wait64((int)ep, evs, ds, (int)maxev, timeout_ms);
    if (n < 0) return -LX64_EINVAL;
    uint8_t* p = (uint8_t*)(uintptr_t)ev_va;
    for (int k = 0; k < n; k++) {
        uint8_t* q = p + (uint32_t)k * 12u;
        for (int i = 0; i < 4; i++) q[i] = (uint8_t)(evs[k] >> (8 * i));
        for (int i = 0; i < 8; i++) q[4 + i] = (uint8_t)(ds[k] >> (8 * i));
    }
    return n;
}

// ---- 202）futex(uaddr, op, val, timeout, uaddr2, val3) ----
// ★ 本批：**整段重写**（原来 1ms 轮询 + WAKE 什么都不做，只 `return val` 假装成功）。
//   现在：内核等待队列（kernel/futex64.h）。这一层只做三件事 ——
//     1) 参数/指针校验（用户指针、cmd 白名单），失败按既有口径打 [SYSCALL] deny + 具体 -errno；
//     2) cmd & 0x7F 分派：0 = WAIT、1 = WAKE，其余如实 -ENOSYS（不假装支持 REQUEUE/PI）；
//     3) 把结果原样返回（WAKE 的返回值 = **实际唤醒数**，调用方据此决定要不要重试）。
//   ★ 删掉了原来的 1ms 轮询循环：WAIT 现在真睡在队列上，被 WAKE 精确唤醒，
//     CPU 不再为每个等待者每秒空转 1000 次。
// 错误码口径自证：两套常量必须一致（futex 模块只认识自己的 FUTEX64_*，syscall 层用 LX64_*）。
static_assert(LX64_ETIMEDOUT64 == (int64_t)FUTEX64_ETIMEDOUT, "futex 超时错误码必须同号");
static_assert(LX64_EAGAIN == (int64_t)FUTEX64_EAGAIN, "futex 竞态错误码必须同号");
static int64_t lx64_futex64(uint64_t nr, uint64_t uaddr, uint64_t op, uint64_t val,
                            uint64_t timeout_va, uint64_t uaddr2, uint64_t val3) {
    (void)uaddr2; (void)val3;
    const uint32_t cmd = (uint32_t)(op & 0x7Fu);
    if (uaddr == 0) { syscall64_deny64(nr, uaddr); return -LX64_EINVAL; }
    if (!user64_range_ok64(uaddr, 4)) { syscall64_deny64(nr, uaddr); return -LX64_EFAULT; }
    if (cmd == 0) {                                      // FUTEX_WAIT
        return futex64_wait64(uaddr, (int32_t)val, timeout_va);
    }
    if (cmd == 1) {                                      // FUTEX_WAKE
        return futex64_wake64(uaddr, (int32_t)val);
    }
    return -LX64_ENOSYS;                                 // REQUEUE/PI/WAIT_BITSET…：如实不支持
}

// 安装介质内核不链 proc64.cpp（没有进程表），这里用**弱引用**：缺了就当不支持，
// 绝不制造未定义符号（本仓既有规矩，同 netraw64_* 的弱引用）。
int64_t proc64_setitimer64(int which, uint64_t val_ms, uint64_t iv_ms, uint64_t* out_old)
    __attribute__((weak));

// ★ v0.9.39：setitimer(38)。Linux 的 struct itimerval =
//   { struct timeval it_interval; struct timeval it_value; }，每项 { long tv_sec; long tv_usec; }
//   => 4 × 8 字节 = 32 字节。只有 ITIMER_REAL(0) 有真实现（SIGALRM）。
//   ★ 放在 socket 的 #ifndef VIMTU_INSTALLER_MEDIA 之外：定时器不需要网络，
//     安装介质内核也该有它。
static int64_t lx64_setitimer64(uint64_t nr, uint64_t which, uint64_t new_va, uint64_t old_va) {
    if (!proc64_setitimer64) return -LX64_ENOSYS;              // 没有进程表的内核：如实不支持
    uint64_t val_ms = 0, iv_ms = 0;
    if (new_va) {
        if (!user64_range_ok64(new_va, 32)) { syscall64_deny64(nr, new_va); return -LX64_EFAULT; }
        const int64_t* q = (const int64_t*)(uintptr_t)new_va;
        if (q[0] > 0 || q[1] > 0) iv_ms  = (uint64_t)((q[0] > 0 ? q[0] : 0) * 1000 + (q[1] > 0 ? q[1] : 0) / 1000);
        if (q[2] > 0 || q[3] > 0) val_ms = (uint64_t)((q[2] > 0 ? q[2] : 0) * 1000 + (q[3] > 0 ? q[3] : 0) / 1000);
    }
    uint64_t old[2] = {0, 0};
    const int64_t r = proc64_setitimer64((int)which, val_ms, iv_ms, old_va ? old : nullptr);
    if (r != 0) return r;
    if (old_va) {
        if (!user64_range_ok64(old_va, 32)) return -LX64_EFAULT;
        int64_t* o = (int64_t*)(uintptr_t)old_va;
        o[0] = (int64_t)(old[1] / 1000u); o[1] = (int64_t)((old[1] % 1000u) * 1000u);
        o[2] = (int64_t)(old[0] / 1000u); o[3] = (int64_t)((old[0] % 1000u) * 1000u);
    }
    return 0;
}

static int64_t lx64_pause64() {
    // pause(2) 在 Linux 上是"睡到收到信号"。本内核的 SIGALRM 只有 ITIMER 到期才会来，
    // 所以这里做**有界等待**并如实返回 -EINTR，绝不死等（与 alarm/setitimer 的语义一致）。
    if (task_sleep_ms64) task_sleep_ms64(1000);
    return -LX64_EINTR;
}
static int64_t lx64_alarm64(uint64_t sec) {
    const int prev = lx64_have_proc64() ? proc64_alarm_set64((int)sec) : 0;
    return prev < 0 ? 0 : (int64_t)prev;                 // ★ v0.9.39：到期真投递 SIGALRM（proc64_itimer_tick64）
}

// ---- 96）gettimeofday / 97）getrlimit / 160）setrlimit / 318）getrandom ----
static int64_t lx64_gettimeofday64(uint64_t nr, uint64_t tv_va, uint64_t tz_va) {
    if (!user64_range_ok64(tv_va, 16)) { syscall64_deny64(nr, tv_va); return -LX64_EFAULT; }
    const uint64_t t = g_ticks64;
    uint8_t b[16];
    lx64_wr64(b + 0, t / PIT_HZ_64);                                  // tv_sec
    lx64_wr64(b + 8, (t % PIT_HZ_64) * (1000000ULL / PIT_HZ_64));     // tv_usec
    lx64_copy_to_user64(tv_va, b, 16);
    if (tz_va) {
        if (!user64_range_ok64(tz_va, 8)) { syscall64_deny64(nr, tz_va); return -LX64_EFAULT; }
        uint8_t z[8];
        for (uint32_t i = 0; i < 8; i++) z[i] = 0;
        lx64_copy_to_user64(tz_va, z, 8);
    }
    return 0;
}
// rlimit：本内核没有配额（堆/页池是全局的、没有 per-process 记账）。如实给出"无限/常量"，
// 而不是假装有配额。setrlimit 只接受"不大于当前值"的请求，其余 -EPERM（Linux 对硬限制也是 -EPERM）。
static int64_t lx64_getrlimit64(uint64_t nr, uint64_t res, uint64_t rlim_va) {
    if (!user64_range_ok64(rlim_va, 16)) { syscall64_deny64(nr, rlim_va); return -LX64_EFAULT; }
    uint64_t cur = 0xFFFFFFFFFFFFFFFFULL, max = 0xFFFFFFFFFFFFFFFFULL;   // RLIM_INFINITY
    if (res == 3) { cur = max = 8 * 1024 * 1024; }                       // RLIMIT_STACK = 8MiB（常量声明）
    if (res == 7) { cur = max = 8; }                                     // RLIMIT_NOFILE = 8（0..2 + 4 文件 + 2 pipe 预留）
    uint8_t b[16];
    lx64_wr64(b + 0, cur);
    lx64_wr64(b + 8, max);
    lx64_copy_to_user64(rlim_va, b, 16);
    return 0;
}
static int64_t lx64_setrlimit64(uint64_t nr, uint64_t res, uint64_t rlim_va) {
    if (!user64_range_ok64(rlim_va, 16)) { syscall64_deny64(nr, rlim_va); return -LX64_EFAULT; }
    (void)res;
    return -LX64_EPERM;                                  // 没有配额可改：如实拒绝（不死循环、不假装成功）
}
// getrandom(318)：★ v0.12.3 —— 换成**密码学级** CSPRNG（kernel/rand64.cpp）。
// 旧实现是 "TSC + ticks + xorshift"，文件头自己都写着"不是密码学安全随机"。
// TLS 的会话密钥 / client random / ECDHE 私钥全从这里取，弱随机等于没有加密，所以必须先换掉。
// 新实现：RDRAND（有则直用）或 SHA-256 计数器 DRBG（种子来自 RDSEED / TSC 抖动），
// 判据见 [RAND64] selftest 一行（分布/去重/两次不同）。
static int64_t lx64_getrandom64(uint64_t nr, uint64_t buf, uint64_t len, uint64_t flags) {
    (void)flags;
    if (len == 0) return 0;
    if (len > 4096) len = 4096;                          // 有界（原来 256 太窄：TLS 一次要 32~64B 没问题，
                                                         // 但 mbedTLS 的 DRBG 会一次要 384B 以上，放宽到 4 KiB）
    if (!user64_range_ok64(buf, len)) { syscall64_deny64(nr, buf); return -LX64_EFAULT; }
    ISO64_STAC64();                                      // 直接写用户缓冲（SMAP 下必须开窗）
    rand64_bytes64((void*)(uintptr_t)buf, (uint32_t)len);
    ISO64_CLAC64();
    return (int64_t)len;
    return (int64_t)len;
}

// ---- 32/33）dup / dup2 / 74）fsync：只对"真实文件/pipe fd"（>= 3）有意义，全部走 fd64 ----
// ★ 批次 D 语义修正：dup/dup2 返回的新 fd 与旧的**指向同一个打开文件对象**（共享偏移游标、
//   共享目录游标），引用计数 +1；这正是 Linux 的行为（旧实现是"独立游标复制"，已改对）。
// ★ A4-2a：目标 fd 0..31 全部支持 —— **含 0/1/2**（这就是"把 fd 换成标准流"的关键动作：
//   外部用户程序重定向自己的 stdout/stderr、把某个 fd 作为 0/1/2 传给子进程都靠它）。
//   newfd == oldfd：Linux 语义 = 不动、直接返回（但 oldfd 必须有效）。
// 32）dup 与 33）dup2 共用下面这一条路径（newfd >= 0 = 指定槽位，newfd < 0 = 自动分配）
// ★ v0.9.39：把"用户给的 fd"翻译成 socket handle。两种写法都要认：
//   ① 直接用 handle（>= SOCK64_FD_BASE，curl/apk 那批就是这么用的）；
//   ② dup2(sock, 0..31) 之后的**别名槽**（busybox `ping` 的 xmove_fd(sock, 0) 走这条）。
//   安装介质内核没有 socket 层：整段被 #ifndef VIMTU_INSTALLER_MEDIA 圈住，不会引到未定义符号。
#ifndef VIMTU_INSTALLER_MEDIA
static int sc64_sock_handle_of_fd(uint64_t fd) {
    if (fd >= SOCK64_FD_BASE && sock64_is_socket64((int)fd)) return (int)fd;
    if (fd < (uint64_t)FD64_MAX) {
        const int alias = fd64_sock_alias_get64((int)fd);
        if (alias > 0 && sock64_is_socket64(alias)) return alias;
    }
    return -1;
}
#endif

static int64_t lx64_dup64(uint64_t fd) {
    const int nf = fd64_dup64((int)fd, -1);              // -1 = 自动分配新槽（>= 3）
    return (int64_t)nf;
}
static int64_t lx64_dup2_64(uint64_t oldfd, uint64_t newfd) {
#ifndef VIMTU_INSTALLER_MEDIA
    {   // ★ v0.9.39：dup2(socket, 0..31) —— busybox `ping` 的 xmove_fd(sock, 0) 正是这一条
        const int sh = sc64_sock_handle_of_fd(oldfd);
        if (sh > 0) {
            if (newfd >= (uint64_t)FD64_MAX) return -LX64_EBADF;
            if (oldfd != newfd && fd64_sock_alias_set64((int)newfd, sh) != 0) return -LX64_EBADF;
            return (int64_t)newfd;
        }
    }
#endif
    if (newfd >= (uint64_t)FD64_MAX) return -LX64_EBADF;
    if (oldfd == newfd) return fd64_slot_used64((int)oldfd) ? (int64_t)newfd : -LX64_EBADF;
    const int nf = fd64_dup64((int)oldfd, (int)newfd);   // 0..31（含换标准流）；负错误码原样上报
    return (int64_t)nf;
}
static int64_t lx64_fsync64(uint64_t fd) {
    if (fd <= 2) return 0;                               // 标准流是虚拟的：无脏页
    return (int64_t)fd64_fsync64((int)fd);               // 写路径即时落盘 -> 无脏页
}
// ---- ★ v0.9.26：76）truncate / 77）ftruncate ----
// 到 v0.9.25 为止这两个号落在 ENOSYS 兜底里（[SYSCALL] enosys nr=76/77），
// 所以 log 轮转、`truncate -s`、写临时文件后收缩这类工具都会失败。
// 本批把"真正能改文件大小"的原语接上来：VimtuFS2 = vfs64_truncate64（缩小回收块/扩展补零）、
// FAT32 = fat64_vol_truncate64；只读卷（FAT 固定盘 / 光盘）如实 -EROFS。
static int64_t lx64_truncate64(uint64_t nr, uint64_t path_va, uint64_t len) {
    char path[LX64_PATHR_MAX];
    const int rr = lx64_resolve_path64(path_va, path, (uint32_t)sizeof(path));
    if (rr != 0) { syscall64_deny64(nr, path_va); return rr; }
    if (len > 0xFFFFFFFFull) return -LX64_EINVAL;
    Fs64Stat64 st;
    if (fs64_stat64(-1, path, &st) != 0) return -LX64_ENOENT;   // Linux：不存在 = ENOENT
    if (st.type == VFS64_TYPE_DIR) return -LX64_EISDIR;
    if (fs64_is_readonly64(-1)) return -LX64_EROFS;
    if (g_lx_vfs_busy64) return -LX64_EBUSY;
    g_lx_vfs_busy64 = 1;
    __asm__ volatile("sti" ::: "memory");
    const int rc = fs64_truncate64(-1, path, (uint32_t)len);
    __asm__ volatile("cli" ::: "memory");
    g_lx_vfs_busy64 = 0;
    if (rc == 0) return 0;
    if (rc == -LX64_EACCES) return -LX64_EACCES;                // 写权限不足（vfs64 已打 [PERM64] deny）
    if (rc == -LX64_EROFS) return -LX64_EROFS;
    if (rc == -LX64_EISDIR) return -LX64_EISDIR;
    return -LX64_EIO;                                           // 空间不足/超上限/写盘失败（本内核不细分 ENOSPC）
}
static int64_t lx64_ftruncate64(uint64_t fd, uint64_t len) {
    if (fd >= (uint64_t)FD64_MAX) return -LX64_EBADF;
    if (len > 0xFFFFFFFFull) return -LX64_EINVAL;
    const int rc = fd64_truncate64((int)fd, (uint32_t)len);
    if (rc == 0) return 0;
    if (rc == -FD64_EBADF) return -LX64_EBADF;
    if (rc == -FD64_EISDIR) return -LX64_EISDIR;
    if (rc == -FD64_ESPIPE) return -LX64_ESPIPE;
    if (rc == -FD64_EROFS) return -LX64_EROFS;
    if (rc == -FD64_EACCES) return -LX64_EACCES;
    if (rc == -FD64_EFBIG) return -LX64_EIO;
    return -LX64_EIO;
}
// ★ 批次 C 起不再只是"存进内核变量"：glibc 的 TLS 完全依赖 FS.base 真的生效
//   （__thread / errno / stack canary 都从 FS 取）。写入策略：
//     * 记进进程结构（proc64）—— 进程切换时由 task_apply_ctx64 保存/恢复这个 MSR；
//     * 立刻写 MSR（当前任务正在跑，立刻生效）；非规范地址返回 -EINVAL（wrmsr 会 #GP）。
//   没有进程上下文时（例如任务 0 里的 int 0x80）退回按值记录，仍然返回 0 并如实说明。
static uint64_t g_lx_fs_base64 = 0;
// ★ A3 下半：待补的 FS 基址（0 = 没有）。见下面 ARCH_SET_FS 的兜底说明。
static uint64_t g_lx_fs_pending64 = 0;
// 在"有进程"的系统调用入口调一次：把待补的 FS 基址落到进程 + 当前任务 + MSR 上。
// 为什么放在分发入口（而不是挂在 fork/execve 上）：竞态窗口里那次 ARCH_SET_FS 之后，
// 进程的下一次系统调用**一定**已经在 proc64 绑好之后了（task_bind_proc64 紧随
// task_create64），所以这里补写就是"第一次机会、且确实有效"。
static void lx64_fs_pending_flush64() {
    if (!g_lx_fs_pending64) return;
    if (!lx64_have_proc64() || proc64_current_pid64() <= 0) return;
    const uint64_t v = g_lx_fs_pending64;
    g_lx_fs_pending64 = 0;
    if (proc64_set_fs_base64(v) != 0) g_lx_fs_pending64 = v;        // 失败（非规范地址）：留着
}
static int64_t lx64_arch_prctl64(uint64_t nr, uint64_t code, uint64_t arg) {
    if (code == 0x1002u) {                                          // ARCH_SET_FS
        if (lx64_have_proc64() && proc64_current_pid64() > 0) return proc64_set_fs_base64(arg);
        // ★ A3 下半兜底（真缺陷，详见 task64.cpp 的 task_bind_proc64 注释）：
        //   proc64_start_elf64 是"先建任务（立刻 READY）再绑定进程"，PIT 正好落进那两条语句
        //   之间时，新任务会先跑起来 —— 此时 g_tasks[].proc 还是 nullptr，于是本行上面的
        //   proc64_set_fs_base64 **走不到**：FS.base 从来没写进 MSR。musl 的 TLS/errno 就在
        //   %fs 上，立刻 #PF（实测 cr2=0、时序相关：同一份内核有的启动过、有的不过）。
        //   兜底：记住这次请求，等这个进程真正有了 pid 的下一次系统调用再补写
        //   （proc64_set_fs_base64 会同时更新进程记账 + 当前任务 + MSR，之后任务切换也能恢复）。
        //   真正的修法在 proc64.cpp（先绑再放行 / task_create64 收 proc 参数）—— 本批不动它。
        g_lx_fs_base64 = arg;
        g_lx_fs_pending64 = arg;
        return 0;
    }
    if (code == 0x1003u) {                                          // ARCH_GET_FS
        if (!user64_range_ok64(arg, 8)) { syscall64_deny64(nr, arg); return -LX64_EFAULT; }
        const uint64_t v = (lx64_have_proc64() && proc64_current_pid64() > 0) ? proc64_get_fs_base64() : g_lx_fs_base64;
        lx64_copy_to_user64(arg, &v, 8);
        return 0;
    }
    return -LX64_EINVAL;                                            // SET_GS/GET_GS 等：本内核没有
}
// ---- 22）pipe / pipe2 ----（批次 D：fd64 的真管道对象；pipe2 的 flags 忽略并如实注明）
// 语义：64 字节环形缓冲 + 读端/写端两个 fd（fd64_pipe64）。**没有阻塞**（没有等待队列/
//   唤醒原语）：写满 -> 短写；完全没有空间 -> -EAGAIN；读空且写端还开着 -> -EAGAIN；
//   写端全关 -> 读返回 0（EOF）。fork 之后父子各自持有一端（fd 表逐槽共享同一个对象）。
// fds_va 必须能放下两个 int32（8 字节）且落在已映射的用户页里。
static int64_t lx64_pipe64(uint64_t nr, uint64_t fds_va) {
    if (!user64_range_ok64(fds_va, 8)) { syscall64_deny64(nr, fds_va); return -LX64_EFAULT; }
    int rf = -1, wf = -1;
    const int rc = fd64_pipe64(&rf, &wf);
    if (rc < 0) return (int64_t)rc;                        // fd64 的负错误码 = -errno
    int32_t out[2];
    out[0] = (int32_t)rf;
    out[1] = (int32_t)wf;
    lx64_copy_to_user64(fds_va, out, 8);
    return 0;
}

// ==================== ★ 本批：用户态设备映射（自有 ABI 48 pci_map_bar）====================
// 语义/权限/错误码/打点格式的唯一定义点：kernel/syscall64.h 上面那一段 + kernel/pci64.h。
// 这里只写"分发入口"这一层：权限 -> 指针 -> BAR 解码 -> 落地映射 -> 打点。
//   rax=48, rdi=bdf, rsi=bar_index, rdx=out_va(用户指针), r10=out_len(用户指针)
// ★ 打点是给自动化验收（tests/drvsvc64_test.py）与排障用的，格式勿改；失败行有上限防刷屏。
static uint32_t g_pcimap64_logged64 = 0;                 // FAILED/deny 已打条数
static const uint32_t PCIMAP64_LOG_MAX64 = 12;           // 上限：超过它以后失败行静默（防刷屏）

static void pcimap64_fail64(uint64_t pid, uint64_t bdf, uint64_t bar, const char* reason, int64_t err, int deny) {
    if (g_pcimap64_logged64 >= PCIMAP64_LOG_MAX64) return;   // 上限：之后的失败静默（防刷屏，见 syscall64.h）
    g_pcimap64_logged64++;
    dbg64_line_begin64();
    dbg64_str(deny ? "[PCIMAP] deny pid=" : "[PCIMAP] FAILED pid=");
    dbg64_dec(pid);
    dbg64_str(" bdf=0x");
    dbg64_hex64(bdf);
    dbg64_str(" bar=");
    dbg64_dec(bar);
    dbg64_str(" reason=");
    dbg64_str(reason);
    dbg64_str(" err=");
    dbg64_dec((uint64_t)(err < 0 ? -err : err));
    dbg64_nl();
    dbg64_line_end64();
}

static int64_t sc64_pci_map_bar64(uint64_t bdf, uint64_t bar_index, uint64_t out_va, uint64_t out_len) {
    const int64_t pid = (lx64_have_proc64() && proc64_current_pid64) ? (int64_t)proc64_current_pid64() : -1;
    // ① 必须有进程上下文（映射要落进"当前进程"的地址空间）+ 必须是 root(euid=0)
    if (pid <= 0) {
        pcimap64_fail64(0, bdf, bar_index, "no-process-context", PCIMAP64_EPERM64, 1);
        syscall64_deny64(SYSCALL64_PCIMAP_NR64, bdf);
        return PCIMAP64_EPERM64;
    }
    uint32_t uid = 0, gid = 0, euid = 0, egid = 0;
    if (!proc64_get_cred64 || proc64_get_cred64(&uid, &gid, &euid, &egid) != 0) {
        pcimap64_fail64((uint64_t)pid, bdf, bar_index, "no-cred", PCIMAP64_EPERM64, 1);
        syscall64_deny64(SYSCALL64_PCIMAP_NR64, bdf);
        return PCIMAP64_EPERM64;
    }
    if (euid != 0) {                                     // ★ 只允许 root（userdb64 的 root 会话 / 内核启动期）
        // 拒绝时**不**在这里打 euid：用户程序自己会打（DRVDEMO init euid=…），内核打点是
        // "谁在什么位置被拒 + 错误码"，两边各出一半证据（省字节也省一次格式化）。
        pcimap64_fail64((uint64_t)pid, bdf, bar_index, "not-root", PCIMAP64_EPERM64, 1);
        syscall64_deny64(SYSCALL64_PCIMAP_NR64, bdf);
        return PCIMAP64_EPERM64;
    }
    // ② 两个 out 指针都必须是用户可写（各 8 字节）
    if (!user64_range_ok64(out_va, 8) || !user64_range_ok64(out_len, 8)) {
        pcimap64_fail64((uint64_t)pid, bdf, bar_index, "bad-out-ptr", PCIMAP64_EFAULT64, 0);
        return PCIMAP64_EFAULT64;
    }
    // ③ BAR 解码（I/O 端口 -> -EINVAL；没有设备/BAR 未实现/在 4GiB 之上 -> -ENODEV）
    Pci64Bar64 bar{};                                    // 清零：早期返回路径下也要能安全地读 is_io
    const int pr = pci64_bar_probe64((uint32_t)bdf, (uint8_t)bar_index, &bar);
    if (pr != 0) {
        pcimap64_fail64((uint64_t)pid, bdf, bar_index,
                        bar.is_io ? "bar-is-io-port" : (pr == PCI64_EINVAL64 ? "bad-arg" : "no-such-bar"),
                        pr, 0);
        return (int64_t)pr;
    }
    // ★ BAR 解码结果**始终**打一行（哪怕后面映射失败）：排障时要能一眼看出"解出来的大小/基址"，
    //   否则 ENOMEM 到底是"BAR 太大"还是"页表页不够"无法区分（本批实测踩过）。
    dbg64_line_begin64();
    dbg64_str("[PCIMAP] bar pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" bdf=0x");
    dbg64_hex64(bdf);
    dbg64_str(" bar=");
    dbg64_dec(bar_index);
    dbg64_str(" pa=0x");
    dbg64_hex64(bar.phys);
    dbg64_str(" size=");
    dbg64_dec(bar.size);
    dbg64_str(" b64=");
    dbg64_dec(bar.is_64 ? 1u : 0u);
    dbg64_str(" slot_need=");
    dbg64_dec((bar.size + PAGE_SIZE_64 - 1) / PAGE_SIZE_64);
    dbg64_str(" pages");
    dbg64_nl();
    dbg64_line_end64();
    // ④ 落地映射（页对齐后的长度；用户看到的 out_len 仍是 **BAR 实际大小**）
    const uint64_t map_len = (bar.size + PAGE_SIZE_64 - 1) & ~(PAGE_SIZE_64 - 1);
    if ((bar.phys & (PAGE_SIZE_64 - 1)) != 0) {          // 极小 BAR（< 一页且基址不对齐）：如实拒绝
        pcimap64_fail64((uint64_t)pid, bdf, bar_index, "bar-base-not-page-aligned", PCIMAP64_ENODEV64, 0);
        return PCIMAP64_ENODEV64;
    }
    const int64_t mr = proc64_devmap64
                           ? proc64_devmap64((uint32_t)bdf, (uint32_t)bar_index, bar.phys, map_len, out_va)
                           : PCIMAP64_EPERM64;
    if (mr < 0) {
        pcimap64_fail64((uint64_t)pid, bdf, bar_index,
                        (mr == PCIMAP64_ENOMEM64) ? "window-full-or-no-pagetable" : "map-failed", mr, 0);
        return mr;
    }
    *(uint64_t*)(uintptr_t)out_len = bar.size;           // 长度 = BAR 实际大小（写全 1 回读法）
    const uint64_t va = *(const uint64_t*)(uintptr_t)out_va;
    dbg64_line_begin64();
    dbg64_str("[PCIMAP] map pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" bdf=0x");
    dbg64_hex64(bdf);
    dbg64_str(" bar=");
    dbg64_dec(bar_index);
    dbg64_str(" pa=0x");
    dbg64_hex64(bar.phys);
    dbg64_str(" len=");
    dbg64_dec(bar.size);
    dbg64_str(" va=0x");
    dbg64_hex64(va);
    dbg64_str(" pages=");
    dbg64_dec(map_len / PAGE_SIZE_64);
    dbg64_str(" u=");
    dbg64_dec(user64_page_is_user_ok64(va) ? 1u : 0u);   // ★ 说好"用户可访问"就必须真的是
    dbg64_str(" re=");
    dbg64_dec((mr == 1) ? 1u : 0u);
    dbg64_str(" b64=");
    dbg64_dec(bar.is_64 ? 1u : 0u);
    dbg64_str(" pool_free=");                              // 映射后页池水位（回收判据：见 [PCIMAP] release）
    dbg64_dec(page_count_free_64());
    dbg64_nl();
    dbg64_line_end64();
    return 0;                                            // 用户可见：0 = 成功（复用也是 0）
}
// ==================== ★ 系统音效：audio_play（自有 ABI 49）====================
// 语义/错误码/打点格式的唯一说明见 kernel/syscall64.h 的"系统音效"一段。这里只做四件事：
//   ① 参数校验（格式 -> 长度 -> 用户缓冲范围 -> 驱动 -> 忙：顺序就是判错顺序）；
//   ② **转发**给 hda64 已有的播放接口（hda64_play64：按 <=8KiB 分块、有界等待，绝不挂死）；
//   ③ 把驱动的失败如实映射成错误码（-2 超时 -> -4 EAGAIN；-1 参数/驱动 -> -5 ENODEV）；
//   ④ 打一行 [SND64]（两条各 64 行上限，防刷屏）。
// 内核**不做混音、不选素材、不碰音量/静音/采样率/输出源** —— 那些策略全在用户态。
static int          g_snd64_log_budget64  = 64;
static int          g_snd64_deny_budget64 = 64;
static volatile int g_snd64_busy64        = 0;     // 单流（SD0）驱动：同一时刻只允许一段流在跑
static const char*  g_snd64_reason64      = "none";

static void snd64_play_log64(uint64_t va, uint64_t frames, uint64_t fmt, int64_t rc) {
    if (g_snd64_log_budget64 <= 0) return;
    g_snd64_log_budget64--;
    dbg64_line_begin64();
    dbg64_str("[SND64] play va=0x");
    dbg64_hex64(va);
    dbg64_str(" frames=");
    dbg64_dec(frames);
    dbg64_str(" fmt=0x");
    dbg64_hex64(fmt);
    dbg64_str(" rc=");
    if (rc < 0) { dbg64_str("-"); dbg64_dec((uint64_t)(-rc)); } else { dbg64_dec((uint64_t)rc); }
    dbg64_nl();
    dbg64_line_end64();
}

static void snd64_deny_log64(const char* reason, int64_t err) {
    g_snd64_reason64 = reason;
    if (g_snd64_deny_budget64 <= 0) return;
    g_snd64_deny_budget64--;
    dbg64_line_begin64();
    dbg64_str("[SND64] deny reason=");
    dbg64_str(reason);
    dbg64_str(" err=");
    dbg64_dec((uint64_t)(-err));
    dbg64_nl();
    dbg64_line_end64();
}

static int64_t sc64_audio_play64(uint64_t pcm_va, uint64_t frames, uint64_t fmt) {
    if (fmt != (uint64_t)SND64_FMT_48K16S2) {
        snd64_deny_log64("bad-fmt", SND64_EINVAL64);
        snd64_play_log64(pcm_va, frames, fmt, SND64_EINVAL64);
        return SND64_EINVAL64;
    }
    if (frames == 0 || frames > SND64_MAX_FRAMES64) {       // 长度闸门先于范围校验：frames*4 不可能溢出
        snd64_deny_log64("bad-frames", SND64_EINVAL64);
        snd64_play_log64(pcm_va, frames, fmt, SND64_EINVAL64);
        return SND64_EINVAL64;
    }
    if (!user64_range_ok64(pcm_va, frames * 4u)) {           // 用户窗口内 + 逐页 present/U（内核地址一律拒）
        snd64_deny_log64("bad-buf", SND64_EFAULT64);
        syscall64_deny64(SYSCALL64_SND_NR64, pcm_va);
        snd64_play_log64(pcm_va, frames, fmt, SND64_EFAULT64);
        return SND64_EFAULT64;
    }
    if (!hda64_ready64 || !hda64_ready64()) {                // 没有控制器/通路没建立/本内核没链驱动：如实 ENODEV
        snd64_deny_log64("no-driver", SND64_ENODEV64);
        snd64_play_log64(pcm_va, frames, fmt, SND64_ENODEV64);
        return SND64_ENODEV64;
    }
    if (!hda64_play64) {
        snd64_deny_log64("no-driver", SND64_ENODEV64);
        snd64_play_log64(pcm_va, frames, fmt, SND64_ENODEV64);
        return SND64_ENODEV64;
    }
    if (g_snd64_busy64) {
        snd64_deny_log64("stream-busy", SND64_EAGAIN64);
        snd64_play_log64(pcm_va, frames, fmt, SND64_EAGAIN64);
        return SND64_EAGAIN64;
    }
    g_snd64_busy64 = 1;
    const int drc = hda64_play64((const int16_t*)(uintptr_t)pcm_va, (size_t)frames);
    g_snd64_busy64 = 0;
    int64_t rc = 0;
    if (drc == -2) {
        rc = SND64_EAGAIN64;
        snd64_deny_log64("stream-timeout", rc);
    } else if (drc != 0) {
        rc = SND64_ENODEV64;
        snd64_deny_log64("no-driver", rc);
    }
    snd64_play_log64(pcm_va, frames, fmt, rc);
    return rc;
}

// ==================== ★ P9：原始帧收发 ABI（自有 int 0x80 号 53 net_raw）====================
// 语义 / 错误码 / 打点格式 / 宪法四条件对照的唯一说明见 kernel/netraw64.h（一页纸）与
// kernel/syscall64.h 的"net_raw（53）"段。本层只做两件事：
//   ① op 合法性（0..3）与**用户态缓冲范围**校验（user64_range_ok64：落在用户窗口内 + 已映射为
//      用户页）+ 长度闸门的**安全钳制**（超口径的长度不拿去做页表遍历，见下面的分支说明）；
//   ② 按 op **转发**给 kernel/netraw64.cpp（长度/网卡口径的判定与 [NETRAW] deny 打点都在那里）。
// 内核**不做协议解析**：帧里是什么（ARP/IPv4/DHCP/DNS/TCP…）本层一个字节都不看 —— 那些策略
// 全在 ring3 的 /bin/netd。安装内核里 netraw64_* 是弱符号 0 -> 返回 -1 + deny（不假装成功）。
static int64_t sc64_net_raw64(uint64_t op, uint64_t a2, uint64_t a3) {
    switch (op) {
    case NETRAW64_OP_TX:                                        // tx(frame_va, len)
    case NETRAW64_OP_RX: {                                      // rx(buf_va, cap)
        /* ★ 长度口径的**唯一真源**在 kernel/netraw64.cpp（它按硬件口径判 -3 长度非法 / -6 超口径
         *   并打 [NETRAW] deny 行）。本层只负责**用户态指针**这一件事：
         *     * 0 < 长度 <= 硬件口径：按声明的长度做范围校验（越界 -> -2 EFAULT）；
         *     * 长度 == 0：不碰指针，直接放行给 netraw64 判 -3（结构性非法）；
         *     * 长度 > 硬件口径：**连指针都不碰**（绝不拿一个超大 len 去翻页表），
         *       同样放行给 netraw64 判 -6。 */
        const uint64_t hi = (op == NETRAW64_OP_TX) ? (uint64_t)NETRAW64_MTU : (uint64_t)NETRAW64_RX_MAX;
        if (a3 != 0 && a3 <= hi && !user64_range_ok64(a2, a3)) {
            syscall64_deny64(53, a2);
            return NETRAW64_EFAULT;
        }
        break;
    }
    case NETRAW64_OP_MAC:                                       // mac(out_va)
        if (!user64_range_ok64(a2, 6)) {
            syscall64_deny64(53, a2);
            return NETRAW64_EFAULT;
        }
        break;
    case NETRAW64_OP_LINK:                                      // link()
        break;
    default:                                                    // 未知 op
        syscall64_deny64(53, op);
        return NETRAW64_EINVAL;
    }
    if (netraw64_tx64 == nullptr) {                             // 安装内核：没有这一路
        syscall64_deny64(53, op);
        return -1;
    }
    switch (op) {
    case NETRAW64_OP_TX:   return netraw64_tx64(a2, a3);
    case NETRAW64_OP_RX:   return netraw64_rx64(a2, a3);
    case NETRAW64_OP_MAC:  return netraw64_mac64(a2);
    default:               return netraw64_link64();
    }
}


// ==================== ★ 本批：目录枚举 ABI（自有 int 0x80 号 50/51/52）====================
// 语义 / 记录布局 / 错误码 / 回收承诺的唯一说明见 kernel/syscall64.h 的"目录枚举 ABI（50/51/52）"段。
// 这里只做**校验 + 转发**：每一个调用都转给 kernel/fd64.cpp 的既有**每进程目录 fd**
// （fd64_opendir64 / fd64_readdir64 / fd64_close64）—— 路径解析、权限判定（vfs64 的 [PERM64] deny）、
// 卷身份、以及"进程退出 / execve 时随 fd 表回收"全部复用 fd64 的既有语义。**不加新策略**。
// ★ 目录枚举要读盘 —— 与终端 cmd_ls / sh64_serve64 同款：长操作期间临时停表看门狗（panic64.cpp 只在
//   系统内核里链，安装介质不链它 -> 弱引用 + 判空，与 hda64_ready64 同一套写法）。
void panic64_watchdog_pause64()   __attribute__((weak));
void panic64_watchdog_unpause64() __attribute__((weak));
static uint32_t g_dir64_log_open64  = 0;
static uint32_t g_dir64_log_openfail64 = 0;
static uint32_t g_dir64_log_read64  = 0;
static uint32_t g_dir64_log_close64 = 0;
static const uint32_t DIR64_LOG_MAX64   = 96;    // 成功 open / read / close 各自的行数上限（防刷屏）
static const uint32_t DIR64_LOG_FAIL64  = 48;    // 失败 open 的**独立**上限（拒绝证据不会被成功行淹没）
static const uint32_t DIR64_MAX_BATCH64 = 32;    // 单次 dir_read 最多产出的条目数（有界）
static uint8_t g_dir64_page64[1024];             // dir_read 的 bounce（先攒好，再一次性拷给用户）
static void dir64_log_open64(const char* path, int slot, int err) {
    if (err == 0) {
        if (g_dir64_log_open64 >= DIR64_LOG_MAX64) return;
        g_dir64_log_open64++;
        dbg64_line_begin64();
        dbg64_str("[DIR64] open path=");
        dbg64_str(path);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)slot);
    } else {
        if (g_dir64_log_openfail64 >= DIR64_LOG_FAIL64) return;
        g_dir64_log_openfail64++;
        dbg64_line_begin64();
        dbg64_str("[DIR64] open FAILED path=");
        dbg64_str(path);
        dbg64_str(" err=");
        dbg64_dec((uint64_t)(-err));
    }
    dbg64_nl();
    dbg64_line_end64();
}
static void dir64_log_read64(int slot, int items) {
    if (g_dir64_log_read64 >= DIR64_LOG_MAX64) return;
    g_dir64_log_read64++;
    dbg64_line_begin64();
    dbg64_str("[DIR64] read slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)items);
    dbg64_nl();
    dbg64_line_end64();
}
static void dir64_log_close64(int slot, int err) {
    if (g_dir64_log_close64 >= DIR64_LOG_MAX64) return;
    g_dir64_log_close64++;
    dbg64_line_begin64();
    if (err == 0) {
        dbg64_str("[DIR64] close slot=");
        dbg64_dec((uint64_t)slot);
    } else {
        dbg64_str("[DIR64] close FAILED slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(" err=");
        dbg64_dec((uint64_t)(-err));
    }
    dbg64_nl();
    dbg64_line_end64();
}
// 50 dir_open(path)：-> 每进程目录 fd（>=3）或 -errno。
static int64_t sc64_dir_open64(uint64_t path_va) {
    char path[LX64_PATHR_MAX];
    if (lx64_user_str64(path_va, path, (uint32_t)sizeof(path)) != 0) {
        syscall64_deny64(SYSCALL64_DIR64_OPEN_NR64, path_va);
        return -LX64_EFAULT;
    }
    if (path[0] == 0) { syscall64_deny64(SYSCALL64_DIR64_OPEN_NR64, path_va); return -LX64_EINVAL; }
    if (panic64_watchdog_pause64) panic64_watchdog_pause64();       // 要读盘：临时停表（与终端 cmd_ls 同款）
    const int fd = fd64_opendir64(path);            // 路径解析 + 权限判定都在 fd64/vfs64 的既有路径里
    uint32_t ty = 0;                                // 只读打开的普通文件不是目录句柄 -> 明确 ENOTDIR
    int64_t rc = (int64_t)fd;
    if (fd >= 0 && (fd64_stat64(fd, &ty, nullptr) != 0 || ty != VFS64_TYPE_DIR)) {
        (void)fd64_close64(fd);
        rc = -LX64_ENOTDIR;
    }
    if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
    dir64_log_open64(path, (rc >= 0) ? (int)rc : 0, (rc >= 0) ? 0 : (int)rc);
    return rc;
    return (int64_t)fd;
}
// 51 dir_read(fd, out, cap)：把**尽可能多**的目录项写进用户缓冲，返回写入字节数（0 = 枚举结束）。
static int64_t sc64_dir_read64(uint64_t fd_va, uint64_t out_va, uint64_t cap_va) {
    const int fd = (int)fd_va;
    const uint32_t cap = (uint32_t)cap_va;
    if (cap < DIR64_BUF_MIN64) { syscall64_deny64(SYSCALL64_DIR64_READ_NR64, cap_va); return -LX64_EINVAL; }
    if (!user64_range_ok64(out_va, cap)) { syscall64_deny64(SYSCALL64_DIR64_READ_NR64, out_va); return -LX64_EFAULT; }
    // 父目录的规范化绝对路径 + 卷号：只为了给每条记录填 mtime（stat 不到就填 0 = 未知，绝不假装）。
    char parent[FD64_PATH_MAX];
    int pvol = -1;
    const bool have_parent = (fd64_where64(fd, &pvol, parent, (int)sizeof(parent)) == 0);
    const uint32_t outcap = (cap < (uint32_t)sizeof(g_dir64_page64)) ? cap : (uint32_t)sizeof(g_dir64_page64);
    uint32_t used = 0;
    int items = 0;
    int err = 0;
    if (panic64_watchdog_pause64) panic64_watchdog_pause64();        // 要读盘：临时停表（与终端 cmd_ls 同款）
    for (;;) {
        if (used + DIR64_ENT_MAX64 > outcap) break;                  // 放不下下一条（按最长记录算）
        if (items >= (int)DIR64_MAX_BATCH64) break;
        char nm[FD64_NAME_MAX];
        uint32_t ty = 0, sz = 0;
        const int r = fd64_readdir64(fd, nm, (int)sizeof(nm), &ty, &sz);
        if (r < 0) { err = r; break; }            // -errno（含 -EBADF / -ENOTDIR）
        if (r == 0) break;                                           // 枚举结束
        uint32_t nl = 0;
        while (nl < (uint32_t)VFS64_NAME_MAX && nm[nl] != 0) nl++;
        uint32_t mt = 0;
        if (have_parent) {
            char full[FD64_PATH_MAX + FD64_NAME_MAX + 2];
            uint32_t f = 0;
            for (uint32_t k = 0; parent[k] != 0 && f + 1u < (uint32_t)sizeof(full); k++) full[f++] = parent[k];
            if (f == 0 || full[f - 1u] != '/') { if (f + 1u < (uint32_t)sizeof(full)) full[f++] = '/'; }
            for (uint32_t k = 0; k < nl && f + 1u < (uint32_t)sizeof(full); k++) full[f++] = nm[k];
            full[f] = 0;
            Fs64Stat64 st;
            if (fs64_stat64(pvol, full, &st) == 0) mt = st.mtime;     // 与 shell ls -l 同一口径
        }
        // 记录 = 定长头 12B + 名字 + NUL（逐字节写，避免对 struct 的跨界写/别名问题）
        uint8_t* e = g_dir64_page64 + used;
        e[0]  = (uint8_t)(nl & 0xFFu);                 e[1]  = (uint8_t)((nl >> 8) & 0xFFu);
        e[2]  = (ty == VFS64_TYPE_DIR) ? (uint8_t)DIR64_KIND_DIR64 : (uint8_t)DIR64_KIND_FILE64;
        e[3]  = 0u;
        const uint32_t esz = (ty == VFS64_TYPE_DIR) ? 0u : sz;
        e[4]  = (uint8_t)(esz & 0xFFu);        e[5]  = (uint8_t)((esz >> 8) & 0xFFu);
        e[6]  = (uint8_t)((esz >> 16) & 0xFFu); e[7]  = (uint8_t)((esz >> 24) & 0xFFu);
        e[8]  = (uint8_t)(mt & 0xFFu);         e[9]  = (uint8_t)((mt >> 8) & 0xFFu);
        e[10] = (uint8_t)((mt >> 16) & 0xFFu); e[11] = (uint8_t)((mt >> 24) & 0xFFu);
        for (uint32_t k = 0; k < nl; k++) e[DIR64_ENT_HDR64 + k] = (uint8_t)nm[k];
        e[DIR64_ENT_HDR64 + nl] = 0u;
        used += DIR64_ENT_HDR64 + nl + 1u;
        items++;
    }
    if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
    if (used != 0) lx64_copy_to_user64(out_va, g_dir64_page64, (uint64_t)used);
    dir64_log_read64(fd, items);
    if (err != 0) return (int64_t)err;           // 出错：把 -errno 原样给用户（已经读到的部分丢弃）
    return (int64_t)used;                                            // 0 = 枚举结束（EOF）
}
// 52 dir_close(fd)：释放目录句柄（= fd64_close64；引用计数 -1，进程退出时随 fd 表一起回收）。
static int64_t sc64_dir_close64(uint64_t fd_va) {
    const int fd = (int)fd_va;
    uint32_t ty = 0;
    if (fd64_stat64(fd, &ty, nullptr) != 0 || ty != VFS64_TYPE_DIR) {   // 不是有效的（目录）句柄
        dir64_log_close64(fd, -LX64_EBADF);
        return -LX64_EBADF;
    }
    const int r = fd64_close64(fd);
    dir64_log_close64(fd, r);
    return (int64_t)r;
}
// ==================== ★ 本批：dir64 续读通道（自有 int 0x80 号 56 dir_page）====================
// 语义 / 页头布局 / 错误码 / 打点唯一说明：kernel/syscall64.h 的「dir64 续读通道（56）」段。
// 只做校验 + 转发：按游标调既有 fs64_list64(-1=当前卷, path, &one, 1, &cursor)（**0 行 FS 代码**）；
//   ★ 不碰 fd64、**不扩任何表**（FD64_DIR_CACHE=64 / FD64_DIRC_MAX=4 / FD64_PATH_MAX=64 一个都没动）。
// ★ 单变量反向对照开关 = kernel/fd64.h 的 EXPLORER_PREP64_CHANNEL（0 = 本批三个面全撤；case 56 -> -ENOSYS）。
static uint32_t g_dirpage_log64 = 0;
static const uint32_t DIRPAGE_LOG_MAX64 = 96;
static void dirpage_log64(const char* path, int64_t rc, uint32_t total, int got, uint32_t cin, uint32_t cout) {
    if (g_dirpage_log64 >= DIRPAGE_LOG_MAX64) return;
    g_dirpage_log64++;
    dbg64_line_begin64();
    dbg64_str("[DIR64P] page path=");
    dbg64_str(path);
    dbg64_str(" rc=");
    if (rc < 0) dbg64_str("-"); else dbg64_dec((uint64_t)rc);
    dbg64_str(" total=");
    dbg64_dec((uint64_t)total);
    dbg64_str(" got=");
    dbg64_dec((uint64_t)got);
    dbg64_str(" cursor=");
    dbg64_dec((uint64_t)cin);
    dbg64_str("->");
    dbg64_dec((uint64_t)cout);
    dbg64_nl();
    dbg64_line_end64();
}
// 56 dir_page(path_va, out_va, cap_va, cur_va)：rdi=path / rsi=out / rdx=cap / r10=起始游标（0 = 第一条）。
static int64_t sc64_dir_page64(uint64_t path_va, uint64_t out_va, uint64_t cap_va, uint64_t cur_va) {
    char path[LX64_PATHR_MAX];
    if (lx64_user_str64(path_va, path, (uint32_t)sizeof(path)) != 0) {
        syscall64_deny64(SYSCALL64_DIRPAGE_NR64, path_va);
        return -LX64_EFAULT;
    }
    if (path[0] == 0) { syscall64_deny64(SYSCALL64_DIRPAGE_NR64, path_va); return -LX64_EINVAL; }
    if (cap_va < (uint64_t)DIR64_BUF_MIN64 || cap_va > (uint64_t)DIR64PAGE_BUF64) {
        syscall64_deny64(SYSCALL64_DIRPAGE_NR64, cap_va);         // ★ 64 位比：不截断高 32 位
        return -LX64_EINVAL;
    }
    if (cur_va > 0xFFFFFFFFull) {
        syscall64_deny64(SYSCALL64_DIRPAGE_NR64, cur_va);
        return -LX64_EINVAL;
    }
    if (!user64_range_ok64(out_va, cap_va)) {
        syscall64_deny64(SYSCALL64_DIRPAGE_NR64, out_va);
        return -LX64_EFAULT;
    }
    const uint32_t outcap = (uint32_t)cap_va;      // <= DIR64PAGE_BUF64 = sizeof(g_dir64_page64)
    // 存在性 / 目录性：与 dir_open(50) 同一组错误码（-2 ENOENT / -13 EACCES / -20 ENOTDIR）
    if (panic64_watchdog_pause64) panic64_watchdog_pause64();     // 要读盘：临时停表（与 dir_read 同款）
    Fs64Stat64 st;
    const int sr = fs64_stat64(-1, path, &st);
    if (sr != 0 || st.type != VFS64_TYPE_DIR) {
        if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
        syscall64_deny64(SYSCALL64_DIRPAGE_NR64, path_va);
        if (sr != 0) return (sr == -13) ? -LX64_EACCES : -LX64_ENOENT;
        return -LX64_ENOTDIR;
    }
    // 页：从 cur 起最多 DIR64PAGE_MAX64(32) 条 / 不超 outcap（16 B 页头 + 记录区）
    uint32_t cursor = (uint32_t)cur_va;
    const uint32_t cursor_in = cursor;
    uint32_t used = DIR64PAGE_HDR64;
    int got = 0;
    int err = 0;
    for (;;) {
        if (used + DIR64_ENT_MAX64 > outcap) break;               // 放不下下一条（按最长记录算）
        if (got >= (int)DIR64PAGE_MAX64) break;
        Fs64Dirent64 one;
        const int r = fs64_list64(-1, path, &one, 1, &cursor);    // 每次 1 条：五个卷分支口径一致
        if (r < 0) { err = (r == -13) ? -LX64_EACCES : -LX64_EIO; break; }
        if (r == 0) break;                                        // EOF
        uint32_t nl = 0;
        while (nl < (uint32_t)VFS64_NAME_MAX && one.name[nl] != 0) nl++;
        uint8_t* e = g_dir64_page64 + used;                       // 逐字节写（与 ABI 51 的记录逐字节同构）
        e[0]  = (uint8_t)(nl & 0xFFu);                  e[1]  = (uint8_t)((nl >> 8) & 0xFFu);
        e[2]  = (one.type == VFS64_TYPE_DIR) ? (uint8_t)DIR64_KIND_DIR64 : (uint8_t)DIR64_KIND_FILE64;
        e[3]  = 0u;
        const uint32_t esz = (one.type == VFS64_TYPE_DIR) ? 0u : one.size;
        e[4]  = (uint8_t)(esz & 0xFFu);                 e[5]  = (uint8_t)((esz >> 8) & 0xFFu);
        e[6]  = (uint8_t)((esz >> 16) & 0xFFu);         e[7]  = (uint8_t)((esz >> 24) & 0xFFu);
        e[8]  = (uint8_t)(one.mtime & 0xFFu);           e[9]  = (uint8_t)((one.mtime >> 8) & 0xFFu);
        e[10] = (uint8_t)((one.mtime >> 16) & 0xFFu);   e[11] = (uint8_t)((one.mtime >> 24) & 0xFFu);
        for (uint32_t k = 0; k < nl; k++) e[DIR64_ENT_HDR64 + k] = (uint8_t)one.name[k];
        e[DIR64_ENT_HDR64 + nl] = 0u;
        used += DIR64_ENT_HDR64 + nl + 1u;
        got++;
    }
    // 总条数：从 0 数到末尾（与传入游标无关；与内核 explorer 的计数同口径）
    uint32_t total = 0;
    if (err == 0) {
        uint32_t c0 = 0;
        for (;;) {
            Fs64Dirent64 one;
            const int r0 = fs64_list64(-1, path, &one, 1, &c0);
            if (r0 <= 0) break;
            total++;
        }
    }
    if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
    if (err != 0) { dirpage_log64(path, (int64_t)err, total, got, cursor_in, cursor); return (int64_t)err; }
    if (got == 0) { dirpage_log64(path, 0, total, 0, cursor_in, cursor); return 0; }   // EOF：不写任何字节
    uint8_t* h = g_dir64_page64;                                  // 页头（16 B，LE）
    h[0]  = (uint8_t)(total & 0xFFu);          h[1]  = (uint8_t)((total >> 8) & 0xFFu);
    h[2]  = (uint8_t)((total >> 16) & 0xFFu);  h[3]  = (uint8_t)((total >> 24) & 0xFFu);
    h[4]  = (uint8_t)(got & 0xFFu);            h[5]  = (uint8_t)((got >> 8) & 0xFFu);
    h[6]  = (uint8_t)((got >> 16) & 0xFFu);    h[7]  = (uint8_t)((got >> 24) & 0xFFu);
    h[8]  = (uint8_t)(cursor & 0xFFu);         h[9]  = (uint8_t)((cursor >> 8) & 0xFFu);
    h[10] = (uint8_t)((cursor >> 16) & 0xFFu); h[11] = (uint8_t)((cursor >> 24) & 0xFFu);
    h[12] = (uint8_t)(used & 0xFFu);           h[13] = (uint8_t)((used >> 8) & 0xFFu);
    h[14] = (uint8_t)((used >> 16) & 0xFFu);   h[15] = (uint8_t)((used >> 24) & 0xFFu);
    lx64_copy_to_user64(out_va, g_dir64_page64, (uint64_t)used);
    dirpage_log64(path, (int64_t)used, total, got, cursor_in, cursor);
    return (int64_t)used;
}





// ==================== ★ 本批：回收站虚拟项 ABI（自有 int 0x80 号 54 recycle_virt）====================
// 语义 / 错误码 / 打点唯一说明：kernel/syscall64.h 的「回收站虚拟项 ABI（54）」段。
// 只做校验 + 转发：三个动作全转给 kernel/desktopops64.cpp 里与窗口行点击**同一份**代码
//   （rec_virt_restore_index / rec_virt_delete_index / set_cache_sync）—— 不新增回收站策略。
// ★ 单变量反向对照开关（scratch/rvirt_line.py off|on 只改下面这一行）：
//   1 = 通道在；0 = 通道撤掉（case 54 直接 -ENOSYS + [SYSCALL] deny，其余一行不动）。
#define RVIRT64_CHANNEL 1
// ★ 第三十四批（explorer 跨窗口接口批）：op=4/op=5 的打点上限（≤ RVIRT64_LOG_CROSS_MAX64 = 96 行）
static uint32_t g_rv64_log_cross64 = 0;
static void sc64_rv64_put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
static int sc64_rv64_log_room() {
    if (g_rv64_log_cross64 >= RVIRT64_LOG_CROSS_MAX64) return 0;
    g_rv64_log_cross64++;
    return 1;
}
static int64_t sc64_recycle_virt64(uint64_t op, uint64_t a2, uint64_t a3, uint64_t a4) {
    // 安装介质内核不链 desktopops64.cpp -> 弱符号为 0 -> 如实 -ENOSYS（不假装成功）
    if (!desktopops64_vrecycle_kinds64 || !desktopops64_vrecycle_restore64 ||
        !desktopops64_vrecycle_delete64 || !desktopops64_vrecycle_count64) {
        syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
        return -LX64_ENOSYS;
    }
    if (op == RVIRT64_OP_LIST64) {                       // list(out_va, cap)
        const uint32_t cap = (uint32_t)a3;
        if (cap == 0 || cap > RVIRT64_LIST_MAX64) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, cap);
            return -LX64_EINVAL;
        }
        if (!user64_range_ok64(a2, cap)) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EFAULT;
        }
        int kinds[RVIRT64_LIST_MAX64];
        int n = desktopops64_vrecycle_kinds64(kinds, (int)RVIRT64_LIST_MAX64);
        if (n < 0) n = 0;
        if (n > (int)RVIRT64_LIST_MAX64) n = (int)RVIRT64_LIST_MAX64;
        const int w = (n < (int)cap) ? n : (int)cap;
        uint8_t outb[RVIRT64_LIST_MAX64];
        for (int i = 0; i < w; i++) outb[i] = (uint8_t)(kinds[i] & 0x7F);
        if (w > 0) lx64_copy_to_user64(a2, outb, (uint64_t)w);
        dbg64_line_begin64();
        dbg64_str("[RV64] list n=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" cap=");
        dbg64_dec((uint64_t)cap);
        dbg64_str(" kinds=");
        if (w <= 0) dbg64_str("-");
        for (int i = 0; i < w; i++) {
            if (i) dbg64_str(",");
            dbg64_dec((uint64_t)(uint32_t)outb[i]);
        }
        dbg64_nl();
        dbg64_line_end64();
        return (int64_t)n;
    }
    if (op == RVIRT64_OP_RESTORE64 || op == RVIRT64_OP_DELETE64) {
        const int kind = (int)a2;
        if (kind < 0 || kind > 7) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        const int rc = (op == RVIRT64_OP_RESTORE64)
                           ? desktopops64_vrecycle_restore64(kind)
                           : desktopops64_vrecycle_delete64(kind);
        dbg64_line_begin64();
        dbg64_str(op == RVIRT64_OP_RESTORE64 ? "[RV64] restore kind=" : "[RV64] delete kind=");
        dbg64_dec((uint64_t)(uint32_t)kind);
        dbg64_str(" rc=");
        if (rc == 0) dbg64_str("0"); else dbg64_str("-2");
        dbg64_nl();
        dbg64_line_end64();
        return (rc == 0) ? 0 : -LX64_ENOENT;
    }
    if (op == RVIRT64_OP_DESKTOP64) {                    // ★ 第三十一批：desktop() —— 桌面项总数（g_n）
        if (!desktopops64_count64) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        const int dn = desktopops64_count64();
        dbg64_line_begin64();
        dbg64_str("[RV64] desktop n=");
        dbg64_dec((uint64_t)(dn > 0 ? dn : 0));
        dbg64_nl();
        dbg64_line_end64();
        return (int64_t)(dn > 0 ? dn : 0);
    }
    if (op == RVIRT64_OP_LOOKUP64) {                    // ★ 第三十四批：lookup(xy, out_va) —— 落点查询（24 B 定长记录）
        if (!EXPLORER_CROSS64_CHANNEL) {                // 单变量反向对照：只撤本批面（op 0..3 逐字节不变）
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        if (!gui64_hit_window64 || !gui64_dock_top64 || !gui64_taskbar_h || !gui64_screen_w ||
            !gui64_screen_h || !startmenu64_is_open64 || !desktopops64_hit64 ||
            !desktopops64_kind64 || !desktopops64_pos64) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        const int32_t lx = (int32_t)(uint32_t)(a2 & 0xFFFFFFFFull);
        const int32_t ly = (int32_t)(uint32_t)((a2 >> 32) & 0xFFFFFFFFull);
        if (!user64_range_ok64(a3, (uint64_t)RVIRT64_LOOKUP_SIZE64)) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a3);
            return -LX64_EFAULT;
        }
        const int sw = gui64_screen_w(), sh = gui64_screen_h();
        if (lx < 0 || ly < 0 || lx >= sw || ly >= sh) {     // 坐标越界：如实拒（不钳成合法点）
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        int kind = 0, idx = -1, rx = 0, ry = 0, rw = 0, rh = 0;
        if (gui64_hit_window64((int)lx, (int)ly)) {
            kind = 1;                                        // 内核 Window（ring-3 surface 不在 gui64 的账上，如实边界见头文件）
        } else {
            const int dock_top = gui64_dock_top64();
            const int taskbar = gui64_taskbar_h();
            if (dock_top > 0 && (int)ly >= dock_top) {
                kind = 4; rx = 0; ry = dock_top; rw = sw; rh = sh - dock_top;
            } else if ((int)ly >= sh - taskbar) {
                kind = 5; rx = 0; ry = sh - taskbar; rw = sw; rh = taskbar;
            } else if (startmenu64_is_open64()) {
                kind = 6; rx = 0; ry = 0; rw = sw; rh = sh;     // 与 exp_desktop_target 同口径：开菜单时整屏不算桌面空白
            } else {
                const int k = desktopops64_hit64((int)lx, (int)ly);
                if (k >= 0) {
                    idx = k;
                    kind = (desktopops64_kind64(k) == RVIRT64_DESK_KIND_RECYCLE64) ? 3 : 2;
                    int ix = 0, iy = 0;
                    desktopops64_pos64(k, &ix, &iy);
                    rx = ix - 4; ry = iy - 4; rw = 56; rh = 70;   // 与 desktopops64_hit64（desktopops64.cpp:1232）同一格
                }
            }
        }
        uint8_t rec[RVIRT64_LOOKUP_SIZE64];
        for (int i = 0; i < (int)RVIRT64_LOOKUP_SIZE64; i++) rec[i] = 0;
        rec[0] = (uint8_t)(kind & 0xFF);
        sc64_rv64_put32(rec + 4, (uint32_t)idx);
        sc64_rv64_put32(rec + 8, (uint32_t)rx);
        sc64_rv64_put32(rec + 12, (uint32_t)ry);
        sc64_rv64_put32(rec + 16, (uint32_t)rw);
        sc64_rv64_put32(rec + 20, (uint32_t)rh);
        lx64_copy_to_user64(a3, rec, (uint64_t)RVIRT64_LOOKUP_SIZE64);
        if (sc64_rv64_log_room()) {
            dbg64_line_begin64();
            dbg64_str("[RV64] lookup x="); dbg64_dec((uint64_t)(uint32_t)lx);
            dbg64_str(" y=");              dbg64_dec((uint64_t)(uint32_t)ly);
            dbg64_str(" kind=");           dbg64_dec((uint64_t)(uint32_t)kind);
            dbg64_str(" idx=");
            if (idx < 0) dbg64_str("-1"); else dbg64_dec((uint64_t)(uint32_t)idx);
            dbg64_nl();
            dbg64_line_end64();
        }
        return 0;
    }
    if (op == RVIRT64_OP_DROPFILE64) {                  // ★ 第三十四批：drop_file(letter|is_dir, xy, path) —— 放到桌面（源卷=入参）
        if (!EXPLORER_CROSS64_CHANNEL) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        if (!desktopops64_add_file_ex64 || !desktopops64_count64) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        const uint32_t sel = (uint32_t)(a2 & 0xFFFFFFFFull);
        char L = (char)(sel & 0xFFu);
        const int is_dir = (int)((sel >> 8) & 1u);
        if ((a2 >> 32) != 0u || (sel & ~0x1FFu) != 0u) {   // 只认低 32 位里的 bit0..7（字母）+ bit8（is_dir）；高 32 位与别的位一律拒
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        if (L >= 'a' && L <= 'z') L = (char)(L - 'a' + 'A');
        if (L != 0 && !(L >= 'A' && L <= 'Z')) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        const int32_t lx = (int32_t)(uint32_t)(a3 & 0xFFFFFFFFull);
        const int32_t ly = (int32_t)(uint32_t)((a3 >> 32) & 0xFFFFFFFFull);
        char path[LX64_PATHR_MAX];
        if (lx64_user_str64(a4, path, (uint32_t)sizeof(path)) != 0) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a4);
            return -LX64_EFAULT;
        }
        if (path[0] != '/') {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a4);
            return -LX64_EINVAL;
        }
        int src_vol = -1;
        if (L == 0) {
            src_vol = fs64_current_vol64();             // 0 = 当前卷（与旧行为一致）
        } else {
            int di = -1;
            int drc = -1;
            DriveInfo64 dinfo;
            for (int k = 0; k < (int)sizeof(dinfo); k++) ((uint8_t*)&dinfo)[k] = 0;
            if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // drive64_info64 会刷实时容量（读位图/FSInfo）
            di = drive64_by_letter64(L);
            if (di >= 0) drc = drive64_info64(di, &dinfo);
            if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
            if (di < 0 || drc != 0 || !dinfo.present) {
                syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
                return -LX64_ENOENT;                    // 没有这个盘符 / 条目不在
            }
            src_vol = dinfo.vol;                        // ★ 源卷 = 入参（不是全局当前卷）
        }
        if (src_vol < 0) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_ENOENT;
        }
        int rc = 0;
        if (desktopops64_count64() >= RVIRT64_DESK_MAX_ITEMS64) {
            rc = -28;                                   // ENOSPC：桌面项满（不扩表）
        } else {
            if (panic64_watchdog_pause64) panic64_watchdog_pause64();  // 真移动（readdir/rename/写 /etc/desktop.links）
            const int ok = desktopops64_add_file_ex64(src_vol, path, is_dir, (int)lx, (int)ly, "explorer-cross");
            if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
            rc = ok ? 0 : -2;                           // 0 成功；-2 = move-failed（细分理由看 [DESK64] file add reject …）
        }
        if (sc64_rv64_log_room()) {
            dbg64_line_begin64();
            dbg64_str("[RV64] drop_file letter=");
            if (L) { char ls[2]; ls[0] = L; ls[1] = 0; dbg64_str(ls); } else dbg64_str("-");
            dbg64_str(" x="); dbg64_dec((uint64_t)(uint32_t)lx);
            dbg64_str(" y="); dbg64_dec((uint64_t)(uint32_t)ly);
            dbg64_str(" rc=");
            if (rc == 0) dbg64_str("0"); else if (rc == -28) dbg64_str("-28"); else dbg64_str("-2");
            dbg64_str(" path="); dbg64_str(path);
            dbg64_nl();
            dbg64_line_end64();
        }
        return (int64_t)rc;
    }
    if (op == RVIRT64_OP_TORECYCLE64) {                 // ★ 第三十六批（P1）：to_recycle(letter, path) —— 删除入回收站
        if (!EXPLORER_P1_CHANNEL) {                     // 反向对照：只撤本批接口（不校验参数，照 op=4/5 口径）
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        if (!trash64_put64) {                           // 安装介质内核不链 trash64.cpp -> 如实 -ENOSYS
            syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
            return -LX64_ENOSYS;
        }
        const uint32_t sel = (uint32_t)(a2 & 0xFFFFFFFFull);
        char L = (char)(sel & 0xFFu);
        if ((a2 >> 32) != 0u || (sel & ~0xFFu) != 0u) { // 只认低 8 位盘符字母；高 32 位与别的位一律拒（照 op=5 口径）
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        if (L >= 'a' && L <= 'z') L = (char)(L - 'a' + 'A');
        if (L != 0 && !(L >= 'A' && L <= 'Z')) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_EINVAL;
        }
        char path[LX64_PATHR_MAX];
        if (lx64_user_str64(a3, path, (uint32_t)sizeof(path)) != 0) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a3);
            return -LX64_EFAULT;
        }
        if (path[0] != '/') {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a3);
            return -LX64_EINVAL;
        }
        int vol = -1;
        if (L == 0) {
            vol = fs64_current_vol64();                 // 0 = 当前卷
        } else {
            int di = -1;
            int drc = -1;
            DriveInfo64 dinfo;
            for (int k = 0; k < (int)sizeof(dinfo); k++) ((uint8_t*)&dinfo)[k] = 0;
            if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // drive64_info64 会刷实时容量（读位图/FSInfo）
            di = drive64_by_letter64(L);
            if (di >= 0) drc = drive64_info64(di, &dinfo);
            if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
            if (di < 0 || drc != 0 || !dinfo.present) {
                syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
                return -LX64_ENOENT;                    // 没有这个盘符 / 条目不在
            }
            vol = dinfo.vol;
        }
        if (vol < 0) {
            syscall64_deny64(SYSCALL64_RVIRT_NR64, a2);
            return -LX64_ENOENT;
        }
        char moved[64];                                 // 条目名出参（≥ FS64_NAME_MAX+1；不引 trash64.h）
        moved[0] = 0;
        if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // 真改名 + 写 /Recycle/.meta/<n>.txt
        const int putrc = trash64_put64(vol, path, moved, (int)sizeof(moved));
        if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
        int rc;
        if (putrc == 0) rc = 0;
        else if (putrc == -30) rc = -30;                // -FS64_EROFS（fs64.h:41 = 30）：只读卷
        else rc = -2;                                   // -ENOENT：源不存在 / 改名失败 / 写 meta 失败（看 [TRASH64] put why=）
        if (sc64_rv64_log_room()) {
            dbg64_line_begin64();
            dbg64_str("[RV64] to_recycle letter=");
            if (L) { char ls[2]; ls[0] = L; ls[1] = 0; dbg64_str(ls); } else dbg64_str("-");
            dbg64_str(" path="); dbg64_str(path);
            dbg64_str(" rc=");
            if (rc == 0) dbg64_str("0"); else if (rc == -30) dbg64_str("-30"); else dbg64_str("-2");
            dbg64_nl();
            dbg64_line_end64();
        }
        return (int64_t)rc;
    }
    syscall64_deny64(SYSCALL64_RVIRT_NR64, op);
    return -LX64_EINVAL;
}
// ★ 第三十六批（P1）：int 0x80 号 37 cfg_read(op) —— 只读两个配置位（op=0 show_system / op=1 lang_zh）。
//   语义 / 错误码 / 打点唯一说明 = kernel/syscall64.h 的「只读配置位 ABI（37）」段。
//   只做校验 + 转发：config64 的内存 KV（cfg64_explorer_show_system64）+ GUI 运行时语言位（gui64_lang_zh）。
//   弱符号为 0（安装介质内核不链 config64/gui64）-> -ENOSYS + deny，不假装有值。
static uint32_t g_cfg64_log64 = 0;
static int64_t sc64_cfg_read64(uint64_t op) {
    if (!EXPLORER_P1_CHANNEL) {                         // 反向对照：只撤本批接口
        syscall64_deny64(SYSCALL64_CFG_NR64, op);
        return -LX64_ENOSYS;
    }
    int val = -1;
    const char* key = nullptr;
    if (op == CFG64_OP_SHOW_SYSTEM64) {
        if (!cfg64_explorer_show_system64) {
            syscall64_deny64(SYSCALL64_CFG_NR64, op);
            return -LX64_ENOSYS;
        }
        val = cfg64_explorer_show_system64() ? 1 : 0;
        key = "show_system";
    } else if (op == CFG64_OP_LANG_ZH64) {
        if (!gui64_lang_zh) {
            syscall64_deny64(SYSCALL64_CFG_NR64, op);
            return -LX64_ENOSYS;
        }
        val = gui64_lang_zh() ? 1 : 0;
        key = "lang_zh";
    } else {
        syscall64_deny64(SYSCALL64_CFG_NR64, op);
        return -LX64_EINVAL;
    }
    if (g_cfg64_log64 < CFG64_LOG_MAX64) {
        g_cfg64_log64++;
        dbg64_line_begin64();
        dbg64_str("[CFG64] get key=");
        dbg64_str(key);
        dbg64_str(" val=");
        dbg64_dec((uint64_t)(uint32_t)val);
        dbg64_nl();
        dbg64_line_end64();
    }
    return (int64_t)val;
}
// ==================== ★ 本批：卷切换 ABI（自有 int 0x80 号 55 vol）====================
// 语义 / 错误码 / 打点唯一说明：kernel/syscall64.h 的「卷切换 ABI（55）」段。
// 只做校验 + 转发：切卷 = drive64_activate_letter64(letter)（与内核终端 `vol D:` 同一条路径）。
// ★ 单变量反向对照开关（scratch/vol_line.py off|on 只改下面这一行）：
//   1 = 通道在；0 = 通道撤掉（case 55 直接 -ENOSYS + [SYSCALL] deny，其余一行不动）。
#define VOL64_CHANNEL 1
// ★ 本批（explorer 前置接口批）：op=3 info 的打点上限（≤96 行；验收 grep 用）
static uint32_t g_vol64_log_info64 = 0;
static const uint32_t VOL64_LOG_INFO_MAX64 = 96;
static void sc64_vol64_log_letter(const char* tag, char L) {
    dbg64_str(tag);
    if (L) { char s[2]; s[0] = L; s[1] = 0; dbg64_str(s); } else dbg64_str("-");
}
static int64_t sc64_volume64(uint64_t op, uint64_t a2, uint64_t a3) {
    if (op == VOL64_OP_CURRENT64) {                    // current()
        const char L = drive64_current_letter64();
        dbg64_line_begin64();
        sc64_vol64_log_letter("[VOL64] current letter=", L);
        dbg64_str(" code=");
        dbg64_dec((uint64_t)(L ? (unsigned char)L : 0));
        dbg64_nl();
        dbg64_line_end64();
        return (int64_t)(L ? (int)(unsigned char)L : 0);
    }
    if (op == VOL64_OP_SWITCH64) {                     // switch(letter)
        const int c = (int)a2;
        char L = (c > 0 && c < 256) ? (char)c : 0;
        if (!((L >= 'A' && L <= 'Z') || (L >= 'a' && L <= 'z'))) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
            return -LX64_EINVAL;
        }
        if (L >= 'a' && L <= 'z') L = (char)(L - 'a' + 'A');
        if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // 与 dir64 同款：卷切换可能读盘
        const int rc = drive64_activate_letter64(L);   // 失败时 drive64 自己已打 [DRV64] activate FAILED …
        if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
        dbg64_line_begin64();
        sc64_vol64_log_letter("[VOL64] switch letter=", L);
        dbg64_str(" rc=");
        if (rc == 0) dbg64_str("0"); else dbg64_str("-2");
        dbg64_nl();
        dbg64_line_end64();
        return (rc == 0) ? 0 : -LX64_ENOENT;
    }
    if (op == VOL64_OP_LIST64) {                       // list(out_va, cap)
        const uint32_t cap = (uint32_t)a3;
        if (cap == 0 || cap > VOL64_LIST_MAX64) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, cap);
            return -LX64_EINVAL;
        }
        if (!user64_range_ok64(a2, cap)) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
            return -LX64_EFAULT;
        }
        uint8_t letters[VOL64_LIST_MAX64];
        int n = 0;
        const int cnt = drive64_count64();
        if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // drive64_info64 会刷实时容量（读位图/FSInfo）
        for (int i = 0; i < cnt && n < (int)VOL64_LIST_MAX64; i++) {
            DriveInfo64 d;
            if (drive64_info64(i, &d) != 0) continue;
            if (!d.present || !d.browsable || d.letter == 0) continue;
            letters[n++] = (uint8_t)(unsigned char)d.letter;
        }
        if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
        const int w = (n < (int)cap) ? n : (int)cap;
        if (w > 0) lx64_copy_to_user64(a2, letters, (uint64_t)w);
        dbg64_line_begin64();
        dbg64_str("[VOL64] list n=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" cap=");
        dbg64_dec((uint64_t)cap);
        dbg64_str(" letters=");
        if (w <= 0) dbg64_str("-");
        for (int i = 0; i < w; i++) {
            if (i) dbg64_str(",");
            char s[2]; s[0] = (char)letters[i]; s[1] = 0; dbg64_str(s);
        }
        dbg64_nl();
        dbg64_line_end64();
        return (int64_t)n;
    }
    if (op == VOL64_OP_INFO64) {                       // ★ 本批：info(sel, out_va) —— 盘符表一条（48 B 定长记录）
        if (!EXPLORER_PREP64_CHANNEL) {                // 单变量反向对照：只撤本批这个 op（op 0/1/2 逐字节不变）
            syscall64_deny64(SYSCALL64_VOL64_NR64, op);
            return -LX64_ENOSYS;
        }
        const uint64_t sel = a2;
        if (!user64_range_ok64(a3, (uint64_t)VOL64_INFO_SIZE64)) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a3);
            return -LX64_EFAULT;
        }
        int idx = -1;
        char sel_letter = 0;                           // 0 = 按表下标选；非 0 = 按字母选（打点用）
        if (sel < (uint64_t)DRV64_MAX_ENTRIES) {
            idx = (int)sel;
        } else if (sel < 256u) {
            char L = (char)(unsigned char)sel;
            if (L >= 'a' && L <= 'z') L = (char)(L - 'a' + 'A');
            if (!(L >= 'A' && L <= 'Z')) {
                syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
                return -LX64_EINVAL;
            }
            idx = drive64_by_letter64(L);
            sel_letter = L;
            if (idx < 0) {
                syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
                return -LX64_ENOENT;                   // 没有这个盘符
            }
        } else {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a2);   // ★ 64 位比：不把超宽的 sel 截断成合法值
            return -LX64_EINVAL;
        }
        if (idx < 0 || idx >= drive64_count64()) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
            return -LX64_ENOENT;                       // 表下标越界
        }
        if (panic64_watchdog_pause64) panic64_watchdog_pause64();   // drive64_info64 会刷实时容量（读位图/FSInfo）
        DriveInfo64 d;
        const int ir = drive64_info64(idx, &d);
        if (panic64_watchdog_unpause64) panic64_watchdog_unpause64();
        if (ir != 0 || !d.present) {
            syscall64_deny64(SYSCALL64_VOL64_NR64, a2);
            return -LX64_ENOENT;
        }
        uint8_t rec[VOL64_INFO_SIZE64];
        for (uint32_t k = 0; k < VOL64_INFO_SIZE64; k++) rec[k] = 0u;
        rec[0] = (uint8_t)(unsigned char)d.letter;
        rec[1] = (uint8_t)d.fskind;
        rec[2] = (uint8_t)d.skip;
        rec[3] = (uint8_t)((d.present ? 0x01u : 0u) | (d.browsable ? 0x02u : 0u) | (d.system ? 0x04u : 0u) |
                           (d.readonly ? 0x08u : 0u) | (d.total_known ? 0x10u : 0u) |
                           (d.free_known ? 0x20u : 0u) | (d.usb_rw ? 0x40u : 0u));
        rec[4] = (uint8_t)d.slot;
        rec[5] = (uint8_t)d.fatvol;
        rec[6] = (uint8_t)(int8_t)d.vol;
        rec[7] = 0u;
        const uint64_t u_disk = (uint64_t)(uint32_t)d.disk;
        const uint64_t u_part = (uint64_t)(uint32_t)d.part;
        const uint64_t u_lba  = (uint64_t)d.start_lba;
        const uint64_t u_sec  = (uint64_t)d.sectors;
        const uint64_t u_tot  = d.total_known ? d.total_kb : 0ull;
        const uint64_t u_free = d.free_known  ? d.free_kb  : 0ull;
        for (uint32_t k = 0; k < 4; k++) {
            rec[8 + k]  = (uint8_t)((u_disk >> (8 * k)) & 0xFFu);
            rec[12 + k] = (uint8_t)((u_part >> (8 * k)) & 0xFFu);
        }
        for (uint32_t k = 0; k < 8; k++) {
            rec[16 + k] = (uint8_t)((u_lba  >> (8 * k)) & 0xFFu);
            rec[24 + k] = (uint8_t)((u_sec  >> (8 * k)) & 0xFFu);
            rec[32 + k] = (uint8_t)((u_tot  >> (8 * k)) & 0xFFu);
            rec[40 + k] = (uint8_t)((u_free >> (8 * k)) & 0xFFu);
        }
        lx64_copy_to_user64(a3, rec, (uint64_t)VOL64_INFO_SIZE64);
        if (g_vol64_log_info64 < VOL64_LOG_INFO_MAX64) {         // ≤96 行（防刷屏；验收 grep 用）
            g_vol64_log_info64++;
            dbg64_line_begin64();
            dbg64_str("[VOL64] info idx=");
            dbg64_dec((uint64_t)idx);
            dbg64_str(" sel=");
            if (sel_letter) sc64_vol64_log_letter("", sel_letter);
            else dbg64_dec((uint64_t)idx);
            dbg64_str(" letter=");
            if (d.letter) sc64_vol64_log_letter("", d.letter); else dbg64_str("-");
            dbg64_str(" fskind=");
            dbg64_dec((uint64_t)d.fskind);
            dbg64_str(" skip=");
            dbg64_dec((uint64_t)d.skip);
            dbg64_str(" total_kb=");
            dbg64_dec(d.total_known ? d.total_kb : 0ull);
            dbg64_str(" free_kb=");
            dbg64_dec(d.free_known ? d.free_kb : 0ull);
            dbg64_nl();
            dbg64_line_end64();
        }
        return 0;
    }
    syscall64_deny64(SYSCALL64_VOL64_NR64, op);
    return -LX64_EINVAL;
}
// ---- Linux 号段分发 ----
// 返回：>= 0 正常返回；< 0 = -errno。exit/execve 走特例：
//   exit   -> 改写帧把控制权交回内核（入口看 g_syscall64_exit_to_kernel64）
//   execve -> 成功时帧已被改写成"回到新入口"，这里直接返回（调用方立刻返回，让 sysret 落地）
// 每个号的状态见文件头大表（真实现 / 部分 / -ENOSYS），未列出的号一律 -ENOSYS 且只打一次日志。
// ==================== ★ v0.9.30：ACL / 配额 / 日志 / 快照 的 ring-3 入口 ====================
// 背景（用户的判断是对的）：v0.9.28 把这四项做进了内核与 VimtuFS2 v5，但**没有系统调用、没有终端命令**
//   —— 对用户而言等于不存在（"有实现、没用户"）。本批把入口补上，并且按"能证明"的方式补。
// 号段策略（如实，绝不混口径）：
//   * 188 setxattr / 191 getxattr —— **Linux x86_64 的真号**，参数/返回/错误码按 Linux。
//     值的字节格式按 Linux 的 posix_acl_xattr（`{u32 a_version = 2}` + 8N 字节条目）；
//     vfs64 侧把 4 B 版本头剥掉再落盘（盘上仍是裸条目数组，v0.9.28 的 40 B 断言不变）。
//   * 1024..1027 —— **VimtuOS 私有号**（Linux 没有对应调用），只做本内核独有的四件事：
//       1024 vmtu_snapshot_take(want_blocks)     -> id(>=1) / -EIO
//       1025 vmtu_snapshot_mount(id)             -> 卷槽号 / -ENOENT
//       1026 vmtu_quota_set(uid, limit)          -> 0 / -ENOSPC|-EACCES|-EIO（limit = 0xFFFFFFFF = 不限）
//       1027 vmtu_quota_get(uid, *limit, *used)  -> 0 / -EIO
//     为什么不实现 quotactl(179)：Linux 的 if_dqblk/qc_dqblk 两套结构 + 1K 块/字节两种单位口径都有歧义，
//     照抄一半反而会骗人；私有号能如实表达本内核的"512B 块数"口径。**判据/文档必须写"私有号"**。
// 打点：`[VMTU] <op> pid=<n> uid=<n> [path=..] [name=..] len=<n> rc=<n> ok|fail`
//   —— pid 非 0 就能证明这条调用真来自 ring 3（内核自检走的是 vfs64_* 直调，不经过这里）。
static const uint32_t LX64_XATTR_MAX64 = 4096u;      // xattr 值上限（xattr 块本身 512 B，这里先挡异常大请求）
static int64_t lx64_vmtu_err64(int rc) {
    if (rc == 0) return 0;
    if (rc == -13) return -LX64_EACCES;
    if (rc == -2) return -LX64_ENOENT;
    return -LX64_EIO;                                 // vfs64 的 -1：失败已打点（写盘失败/没开特性/表满）
}
// ★ v0.9.30：显式传 `ok`，不能用 `rc == 0` 当成功判据 —— getxattr 的返回值是**字节数**，
//   rc=32 是成功（实测抓到：原来打成 `rc=32 fail`，把成功读取写成了失败）。
static void lx64_vmtu_log64(const char* op, const char* path, const char* name,
                            uint32_t len, int rc, int ok) {
    dbg64_line_begin64();
    dbg64_str("[VMTU] ");
    dbg64_str(op);
    dbg64_str(" pid=");
    dbg64_dec((uint64_t)(proc64_current_pid64 ? proc64_current_pid64() : 0));
    dbg64_str(" uid=");
    dbg64_dec((uint64_t)lx64_geteuid64());
    if (path && path[0]) { dbg64_str(" path="); dbg64_str(path); }
    if (name && name[0]) { dbg64_str(" name="); dbg64_str(name); }
    dbg64_str(" len=");
    dbg64_dec((uint64_t)len);
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(rc < 0 ? -rc : rc));
    dbg64_str(ok ? " ok" : " fail");
    dbg64_nl();
    dbg64_line_end64();
}
static int64_t lx64_setxattr64(uint64_t nr, uint64_t path_va, uint64_t name_va,
                               uint64_t val_va, uint64_t size) {
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, (uint32_t)sizeof(path)) != 0) {
        syscall64_deny64(nr, path_va);
        return -LX64_EFAULT;
    }
    char name[96];
    if (lx64_user_str64(name_va, name, (uint32_t)sizeof(name)) != 0) {
        syscall64_deny64(nr, name_va);
        return -LX64_EFAULT;
    }
    if (size > (uint64_t)LX64_XATTR_MAX64) {
        lx64_vmtu_log64("setxattr", path, name, (uint32_t)size, -(int)LX64_EINVAL, 0);
        return -LX64_EINVAL;
    }
    if (size != 0 && !user64_range_ok64(val_va, size)) {
        syscall64_deny64(nr, val_va);
        return -LX64_EFAULT;
    }
    const int rc = vfs64_setxattr64(path, name,
                                    (size != 0) ? (const void*)(uintptr_t)val_va : nullptr,
                                    (uint32_t)size);
    lx64_vmtu_log64("setxattr", path, name, (uint32_t)size, rc, rc == 0);
    return lx64_vmtu_err64(rc);
}
static int64_t lx64_getxattr64(uint64_t nr, uint64_t path_va, uint64_t name_va,
                               uint64_t buf_va, uint64_t size) {
    char path[LX64_PATH_MAX];
    if (lx64_user_str64(path_va, path, (uint32_t)sizeof(path)) != 0) {
        syscall64_deny64(nr, path_va);
        return -LX64_EFAULT;
    }
    char name[96];
    if (lx64_user_str64(name_va, name, (uint32_t)sizeof(name)) != 0) {
        syscall64_deny64(nr, name_va);
        return -LX64_EFAULT;
    }
    if (size != 0 && !user64_range_ok64(buf_va, size)) {
        syscall64_deny64(nr, buf_va);
        return -LX64_EFAULT;
    }
    const int rc = vfs64_getxattr64(path, name,
                                    (size != 0) ? (void*)(uintptr_t)buf_va : nullptr,
                                    (uint32_t)size);
    lx64_vmtu_log64("getxattr", path, name, (uint32_t)size, rc, rc >= 0);
    if (rc < 0) return -LX64_ENOENT;                  // 没有这个 xattr / 没开 ACL（Linux 同样 eNOENT）
    return (int64_t)rc;                               // Linux 语义：缓冲不够也只回长度，不拷
}
static int64_t lx64_vmtu_quota_set64(uint64_t nr, uint64_t uid, uint64_t limit) {
    if (uid > 0xFFFFFFFFull || limit > 0xFFFFFFFFull) {
        syscall64_deny64(nr, uid);
        return -LX64_EINVAL;
    }
    const int rc = vfs64_quota_set64((uint32_t)uid, (uint32_t)limit);
    lx64_vmtu_log64("quota_set", nullptr, nullptr, (uint32_t)uid, rc, rc == 0);
    if (rc != 0) return (rc == -13) ? -LX64_EACCES : -LX64_ENOSPC;   // 表满/没开特性 -> 空间类错误
    return 0;
}
static int64_t lx64_vmtu_quota_get64(uint64_t nr, uint64_t uid,
                                     uint64_t lim_va, uint64_t used_va) {
    if (!user64_range_ok64(lim_va, 4) || !user64_range_ok64(used_va, 4)) {
        syscall64_deny64(nr, lim_va);
        return -LX64_EFAULT;
    }
    uint32_t lim = 0, used = 0;
    const int rc = vfs64_quota_get64((uint32_t)uid, &lim, &used);
    if (rc == 0) {
        lx64_copy_to_user64(lim_va, &lim, 4);
        lx64_copy_to_user64(used_va, &used, 4);
    }
    lx64_vmtu_log64("quota_get", nullptr, nullptr, (uint32_t)uid, rc, rc == 0);
    return lx64_vmtu_err64(rc);
}
static int64_t lx64_vmtu_snap_take64(uint64_t nr, uint64_t want) {
    (void)nr;
    const int rc = vfs64_snapshot_take64((uint32_t)(want > 0xFFFFFFFFull ? 0u : want));
    lx64_vmtu_log64("snap_take", nullptr, nullptr, (uint32_t)(want > 0xFFFFFFFFull ? 0u : want),
                    rc >= 1 ? 0 : -1, rc >= 1);
    return (rc >= 1) ? (int64_t)rc : -LX64_EIO;
}
static int64_t lx64_vmtu_snap_mount64(uint64_t nr, uint64_t id) {
    (void)nr;
    const int rc = vfs64_snapshot_mount64((uint32_t)id);
    lx64_vmtu_log64("snap_mount", nullptr, nullptr, (uint32_t)id, rc >= 0 ? 0 : -1, rc >= 0);
    return (rc >= 0) ? (int64_t)rc : -LX64_ENOENT;
}
// 1028 vmtu_feature_enable(bits)：打开 VimtuFS2 的四个特性（**root only**）。
//   为什么必须有这个号（实测缺口）：v0.9.28 的四项特性只会被**内核自检在假盘上**打开，
//   真实安装好的系统卷 feature_bits 一直是 0 —— 于是 ACL/配额/日志/快照在真机上**全是关闭的**，
//   连"有实现、没用户"都算不上，是"没入口、也没开"。这里给 root 一个显式开关（幂等：已开的位直接算成功）。
static int64_t lx64_vmtu_feat_enable64(uint64_t nr, uint64_t bits) {
    if (lx64_geteuid64() != 0) {
        syscall64_deny64(nr, bits);
        lx64_vmtu_log64("feat_enable", nullptr, nullptr, (uint32_t)bits, -(int)LX64_EPERM, 0);
        return -LX64_EPERM;
    }
    if (bits == 0 || (bits & ~(uint64_t)VFS64_FEAT_ALL) != 0) {
        lx64_vmtu_log64("feat_enable", nullptr, nullptr, (uint32_t)bits, -(int)LX64_EINVAL, 0);
        return -LX64_EINVAL;                              // 不认识的位：如实拒绝，不猜
    }
    uint32_t want = 0, done = 0;
    for (int b = 0; b < 4; b++) {
        const uint32_t bit = 1u << b;
        if ((uint32_t)bits & bit) want++;
    }
    for (int b = 0; b < 4; b++) {
        const uint32_t bit = 1u << b;
        if (((uint32_t)bits & bit) == 0) continue;
        if ((vfs64_features64() & bit) != 0) { done++; continue; }   // 幂等
        if (vfs64_feature_enable64(bit) == 0) done++;
    }
    lx64_vmtu_log64("feat_enable", nullptr, nullptr, (uint32_t)bits, (done == want) ? 0 : -1,
                    done == want);
    return (done == want) ? 0 : -LX64_EIO;
}
// /proc/vimtu/* : 把内核里的四张表渲染成**只读合成文件**，让用户态 cat 就能看（不需要任何工具）。
//   为什么放 /proc 而不是新 syscall：读文本是 Linux 世界最通用的"看状态"方式，零 ABI 成本。
static int lx64_vmtu_features64(char* t, uint32_t cap) {
    if (cap < 16u) return -1;
    const uint32_t bits = vfs64_features64();
    int n = 0;
    n = lx64_proc_put64(t, n, (int)cap, "features bits=");
    n = lx64_proc_putu64(t, n, (int)cap, bits);
    n = lx64_proc_put64(t, n, (int)cap, " journal=");
    n = lx64_proc_putu64(t, n, (int)cap, (bits & VFS64_FEAT_JOURNAL) ? 1u : 0u);
    n = lx64_proc_put64(t, n, (int)cap, " quota=");
    n = lx64_proc_putu64(t, n, (int)cap, (bits & VFS64_FEAT_QUOTA) ? 1u : 0u);
    n = lx64_proc_put64(t, n, (int)cap, " acl=");
    n = lx64_proc_putu64(t, n, (int)cap, (bits & VFS64_FEAT_ACL) ? 1u : 0u);
    n = lx64_proc_put64(t, n, (int)cap, " snapshot=");
    n = lx64_proc_putu64(t, n, (int)cap, (bits & VFS64_FEAT_SNAPSHOT) ? 1u : 0u);
    n = lx64_proc_put64(t, n, (int)cap, "\n");
    return n;
}
static int lx64_vmtu_journal64(char* t, uint32_t cap) {
    if (cap < 16u) return -1;
    uint32_t st = 0, nb = 0, cm = 0, tx = 0;
    const int rc = vfs64_journal_info64(&st, &nb, &cm, &tx);
    int n = 0;
    if (rc != 0) return lx64_proc_put64(t, 0, (int)cap, "journal off (not mounted)\n");
    n = lx64_proc_put64(t, n, (int)cap, "journal start_blk=");
    n = lx64_proc_putu64(t, n, (int)cap, st);
    n = lx64_proc_put64(t, n, (int)cap, " blocks=");
    n = lx64_proc_putu64(t, n, (int)cap, nb);
    n = lx64_proc_put64(t, n, (int)cap, " commits=");
    n = lx64_proc_putu64(t, n, (int)cap, cm);
    n = lx64_proc_put64(t, n, (int)cap, " txid=");
    n = lx64_proc_putu64(t, n, (int)cap, tx);
    n = lx64_proc_put64(t, n, (int)cap, " state=");
    n = lx64_proc_put64(t, n, (int)cap, nb ? "on" : "off");
    n = lx64_proc_put64(t, n, (int)cap, "\n");
    return n;
}
static int lx64_vmtu_snaps64(char* t, uint32_t cap) {
    if (cap < 16u) return -1;
    Vfs64SnapInfo64 sn[8];
    const int cnt = vfs64_snapshot_list64(sn, 8);
    if (cnt <= 0) return lx64_proc_put64(t, 0, (int)cap, "snapshots 0\n");
    int n = 0;
    n = lx64_proc_put64(t, n, (int)cap, "snapshots ");
    n = lx64_proc_putu64(t, n, (int)cap, (uint32_t)cnt);
    n = lx64_proc_put64(t, n, (int)cap, "\n");
    for (int i = 0; i < cnt; i++) {
        n = lx64_proc_put64(t, n, (int)cap, "id=");
        n = lx64_proc_putu64(t, n, (int)cap, sn[i].id);
        n = lx64_proc_put64(t, n, (int)cap, " start=");
        n = lx64_proc_putu64(t, n, (int)cap, sn[i].start_blk);
        n = lx64_proc_put64(t, n, (int)cap, " blocks=");
        n = lx64_proc_putu64(t, n, (int)cap, sn[i].blocks);
        n = lx64_proc_put64(t, n, (int)cap, " taken=");
        n = lx64_proc_putu64(t, n, (int)cap, sn[i].taken);
        n = lx64_proc_put64(t, n, (int)cap, " state=");
        n = lx64_proc_putu64(t, n, (int)cap, sn[i].state);
        n = lx64_proc_put64(t, n, (int)cap, sn[i].slot == 0xFFFFFFFFu ? " ro=unmounted" : " ro=mounted");
        n = lx64_proc_put64(t, n, (int)cap, "\n");
        if ((uint32_t)n + 96u >= cap) break;
    }
    return n;
}

// ==================== ★ v0.12.14：34 = text_raster64(req) —— 把内核字形借给 ring3 ====================
// 为什么要这个调用（用户实测缺陷）：/bin/browser 的字形来源是**构建期预烘**的 ASCII 4-bit 字模
//   （user/wm/wm_ttf.h），非 ASCII 一律画一条短横 —— 于是**中文网页整页都是横线**。
//   内核已经有唯一的一份字形来源（rasterize_glyph + 四面查询链 + 字形缓存 + stem/gamma），
//   把它借给 ring3，浏览器才可能画出真汉字，而且拿到的是 **8-bit 覆盖率**（不是 4-bit）。
// 请求结构（固定布局，定义同步在 user/lib/wl.h 的 v64_text_req）：
//     u64 out_ptr;  i64 stride, out_w, out_h, in_len, flags;  char in[192];
//   * out_ptr/stride/out_h : 覆盖率缓冲（stride 字节/行，共 out_h 行，8-bit/px）；
//   * out_w                : 每行最多写多少字节（= 允许的最大文字宽度，像素）；
//   * in_len / in[]        : UTF-8 串（<=191 字节，内核负责补 NUL，不信任调用方的结尾）。
// 返回：实际栅格化宽度（像素，0..out_w）；负值 = 错误（-2 EFAULT 指针/几何非法，-5 EINVAL 参数非法）。
// 语义与 font_raster_text64 **逐式相同**：左上角 = em 框顶端、只写覆盖率、不写屏幕、不动裁剪框、
//   不改变任何渲染状态（除了 font_select(2) 这一条：与内核 UI 正文同一条字体查询链）。
// 权限：本调用只读字形、只写调用方自己的缓冲，不涉及任何进程/卷状态 —— 不设额外闸门。
#define SC64_TEXT_IN_MAX64   192
#define SC64_TEXT_W_MAX64    512
#define SC64_TEXT_H_MAX64    48
static uint8_t  g_sc64_cov64[SC64_TEXT_H_MAX64 * SC64_TEXT_W_MAX64];
static uint32_t g_sc64_text_calls64 = 0;
static uint32_t g_sc64_text_fail64  = 0;

struct Sc64TextReq64 {
    uint64_t out_ptr;
    int64_t  stride, out_w, out_h, in_len, flags;
    char     in[SC64_TEXT_IN_MAX64];
};

static long sc64_text_raster64(uint64_t req_uptr) {
    Sc64TextReq64 rq;
    uint8_t* dst = (uint8_t*)&rq;
    for (uint64_t i = 0; i < (uint64_t)sizeof(rq); i++) {
        if (!user64_range_ok64(req_uptr + i, 1)) { g_sc64_text_fail64++; return -2; }
        dst[i] = *(const uint8_t*)(uintptr_t)(req_uptr + i);
    }
    const int bad = (rq.in_len < 0 || rq.in_len >= SC64_TEXT_IN_MAX64 ||
                     rq.out_w < 1 || rq.out_w > SC64_TEXT_W_MAX64 ||
                     rq.out_h < 1 || rq.out_h > SC64_TEXT_H_MAX64 ||
                     rq.stride < rq.out_w || rq.stride > SC64_TEXT_W_MAX64);
    if (bad) { g_sc64_text_fail64++; return -5; }
    const uint64_t span = (uint64_t)rq.stride * (uint64_t)rq.out_h;
    if (!user64_range_ok64(rq.out_ptr, span)) { g_sc64_text_fail64++; return -2; }
    rq.in[(int)rq.in_len] = 0;                       // 不信任调用方的结尾（in_len <= 191）
    // 与内核 UI 正文同一条字体查询链（face 2 = 等宽面；汉字经查询链落到 CJK 面，不会豆腐块）
    font_select(2);
    const int w = font_raster_text64(rq.in, g_sc64_cov64, (int)rq.out_w, (int)rq.out_w, (int)rq.out_h);
    const int ww = (w > 0) ? w : 0;
    // 落墨像素数（只有真字形才会有几百个非零覆盖率；"缺字占位/没画"必然是 0）
    uint32_t ink = 0;
    for (int i = 0; i < (int)rq.out_w * (int)rq.out_h; i++) if (g_sc64_cov64[i]) ink++;
    // 逐行按调用方的 stride 拷出去（只写 [0, out_w) 这一段；缓冲其余部分保持调用方原值）
    for (int y = 0; y < (int)rq.out_h; y++) {
        const uint8_t* src = g_sc64_cov64 + (uint64_t)y * (uint64_t)rq.out_w;
        const uint64_t rowoff = rq.out_ptr + (uint64_t)y * (uint64_t)rq.stride;
        for (int x = 0; x < (int)rq.out_w; x++)
            *(uint8_t*)(uintptr_t)(rowoff + (uint64_t)x) = src[x];
    }
    g_sc64_text_calls64++;
    // 打点：只打前 3 次（这是"浏览器终于拿到内核字形"的硬证据行，别删）。
    if (g_sc64_text_calls64 <= 3u) {
        dbg64_line_begin64();
        dbg64_str("[TEXT64] raster n=");  dbg64_dec((uint64_t)g_sc64_text_calls64);
        dbg64_str(" bytes=");             dbg64_dec((uint64_t)rq.in_len);
        dbg64_str(" w=");                 dbg64_dec((uint64_t)ww);
        dbg64_str(" ink=");               dbg64_dec((uint64_t)ink);
        dbg64_str(" cp=0x");              dbg64_hex64((uint64_t)font_utf8_decode(rq.in, nullptr));
        dbg64_str(" geom=");              dbg64_dec((uint64_t)rq.out_w);
        dbg64_str("x");                   dbg64_dec((uint64_t)rq.out_h);
        dbg64_str("\n");
        dbg64_line_end64();
    }
    return (long)ww;
}

static int64_t syscall64_linux64(pt_regs64* r) {
    const uint64_t nr = r->rax;
    const uint64_t a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
    const uint64_t a4 = r->r10, a5 = r->r8, a6 = r->r9;

    switch (nr) {
    case 0:   return lx64_read64(nr, a1, a2, a3);
    case 1:   return lx64_write64(nr, a1, a2, a3);
    case 2:   return lx64_open64(nr, a1, a2);                       // open(path, flags, mode)
    case 3:   return lx64_close64(nr, a1);
    case 4:   return lx64_stat_path64(nr, a1, a2);                 // stat：按路径（最小实现）
    case 5:   return lx64_fstat64(nr, a1, a2);
    case 6:   return lx64_stat_path64(nr, a1, a2);                 // lstat：同上（无符号链接）
    case 8:   return lx64_lseek64(nr, a1, (int64_t)a2, a3);
    case 9:   return lx64_mmap_disp64(a2, a4, a1, a3, (int)(int32_t)a5, a6);   // mmap(addr,len,prot,flags,fd,off)
    case 10:  return lx64_mprotect_disp64(a1, a2, a3);              // ★ 本批：这条 case 被我自己的编辑误删过（glibc 的 RELRO mprotect 因此拿到 -ENOSYS）
    case 17:  return lx64_pread64(nr, a1, a2, a3, a4);              // ★ 本批：pread64(fd,buf,len,off)
    case 262: return lx64_stat_path64(nr, a2, a3);                  // ★ 本批：newfstatat(dirfd,path,buf,flags)
    case 11:  return lx64_munmap_disp64(a1, a2);                   // ★ 收口：这条 case 在 A4-4 的 WIP 里被误删 —— musl/libc 的 munmap 会掉进 default -> [SYSCALL] enosys nr=11（musl64_test/dynlink64_test 的"不得出现 enosys"断言必失败）。恢复。
    case 12:  return lx64_brk_disp64(a1);                           // brk
    case 13:  return lx64_rt_sigaction64(a1, a2, a3, a4);          // ★ A4-5：真注册（handler/restorer/mask）
    case 14:  return lx64_rt_sigprocmask64(a1, a2, a3, a4);        // ★ A4-5：真屏蔽（阻塞 -> 挂未决）
    case 15:  return sig64_sys_rt_sigreturn64(r);                  // ★ A4-5：按用户栈上的信号帧恢复现场
    case 16:  return lx64_ioctl64(nr, a1, a2, a3);
    case 19:  return lx64_readv64(nr, a1, a2, a3);                  // ★ A4-4：musl stdio 的 readv
    case 20:  return lx64_writev64(nr, a1, a2, a3);
    case 21:  return lx64_access64(nr, a1, a2);
    case 22:  return lx64_pipe64(nr, a1);                          // pipe(int[2])：fd64 真管道（批次 D）
    case 24:  if (task_yield64) task_yield64(); return 0;           // sched_yield：真让出
    case 32:  return lx64_dup64(a1);
    case 33:  return lx64_dup2_64(a1, a2);
    case 34:  return lx64_pause64();                                // 有界等待后 -EINTR（如实）
    case 35:  return lx64_nanosleep64(nr, a1, a2);
    case 7:   return lx64_poll64(nr, a1, a2, a3);                  // ★ v0.7.1：poll(fds,nfds,ms)
    case 23:  return lx64_select64(nr, a1, a2, a3, a4, a5);        // ★ v0.7.1：select（nfds<=64）
    case 202: return lx64_futex64(nr, a1, a2, a3, a4, a5, a6);     // ★ 本批：真等待队列（WAIT/WAKE）
    case 232: return lx64_epoll_wait_64(nr, a1, a2, a3, a4);      // ★ v0.7.3：epoll_wait
    case 233: return lx64_epoll_ctl_64(nr, a1, a2, a3, a4);       // ★ v0.7.3：epoll_ctl(ADD/DEL/MOD)
    case 291: return lx64_epoll_create1_64(nr, a1);              // ★ v0.7.3：epoll_create1
#ifndef VIMTU_INSTALLER_MEDIA
    case 41:  return lx64_socket64(nr, a1, a2, a3);              // ★ v0.7.4：socket(AF_INET)
    case 42:  return lx64_connect_s64(nr, a1, a2, a3);           // ★ v0.7.4：connect（TCP 三次握手）
    case 43:  return -95;                                        // ★ v0.7.4：accept 不支持（仅客户端）
    case 44:  return lx64_sendto_s64(nr, a1, a2, a3, a4, a5, a6); // ★ v0.7.4：sendto / send
    case 45:  return lx64_recvfrom_s64(nr, a1, a2, a3, a4, a5, a6); // ★ v0.7.4：recvfrom / recv
    case 46:  return lx64_sendmsg64(nr, a1, a2, a3);          // ★ v0.12.2：sendmsg（单 iov）
    case 47:  return lx64_recvmsg64(nr, a1, a2, a3);          // ★ v0.12.2：recvmsg（musl 的 DNS 用它取回包）
    case 48:  return lx64_sock_close64(a1);                       // ★ v0.7.4：shutdown ≈ close
    case 49:  return lx64_bind_s64(nr, a1, a2, a3);              // ★ v0.9.39：bind（raw ICMP/UDP 真支持；TCP 仍 -EOPNOTSUPP）
    case 50:  return -95;                                        // ★ v0.7.4：listen 不支持
    case 51:  return lx64_sockname_s64(nr, a1, a2, a3, 0);        // ★ v0.7.4：getsockname
    case 52:  return lx64_sockname_s64(nr, a1, a2, a3, 1);        // ★ v0.7.4：getpeername
    case 54:  return 0;                                          // ★ v0.7.4：setsockopt 接受并忽略
    case 55:  return 0;                                          // ★ v0.7.4：getsockopt 接受并忽略
#endif  // VIMTU_INSTALLER_MEDIA
    case 270: return lx64_ppoll64(nr, a1, a2, a3, a4, a5);         // ★ v0.7.1：pselect6 ≈ ppoll（忽略 sigmask）
    case 271: return lx64_ppoll64(nr, a1, a2, a3, a4, a5);         // ★ v0.7.1：ppoll
    case 37:  return lx64_alarm64(a1);                              // 只记录，不投递 SIGALRM
    case 38:  return lx64_setitimer64(nr, a1, a2, a3);           // ★ v0.9.39：setitimer(ITIMER_REAL) -> SIGALRM
    case 39:  return lx64_getpid64();
    // clone(flags, stack, ptid, ctid, tls)：a1=flags a2=stack a3=ptid a4=r10=**ctid** a5=r8=**tls**
    //   ★ 线路由见 lx64_clone64 的注释：有 CLONE_THREAD|CLONE_VM 走**真线程**（mt64），否则 fork。
    case 56:  return lx64_clone64(nr, r, a1, a2, a3, a4, a5);
    case 57:  return lx64_fork64(nr, r);
    case 58:  return lx64_fork64(nr, r);                             // vfork：等同 fork（如实，见函数注释）
    case 59:  return lx64_execve64(r, a1, a2, a3);
    case 61:  return lx64_wait4_64(a1, a2, a3);
    case 62:  return lx64_kill_wrap64(a1, a2);                     // ★ A4-5：真投递（含进程组/自杀）
    case 63:  return lx64_uname64(nr, a1);
    case 72:  return lx64_fcntl64(nr, a1, a2, a3);                   // F_GETFL/F_SETFL + ★ v0.12.20 的 F_GETLK/F_SETLK/F_SETLKW
    case 73:  return lx64_flock_64(nr, a1, a2);                      // ★ v0.12.20：flock(fd, LOCK_SH|EX|NB|UN)
    case 74:  return lx64_fsync64(a1);
    case 76:  return lx64_truncate64(nr, a1, a2);                    // ★ v0.9.26：truncate(path, len)
    case 77:  return lx64_ftruncate64(a1, a2);                       // ★ v0.9.26：ftruncate(fd, len)
    case 137: return lx64_statfs64(nr, a1, a2);                       // ★ 本批：statfs(path, struct statfs)
    case 138: return lx64_fstatfs64(nr, a1, a2);                      // ★ 本批：fstatfs(fd, struct statfs)
    case 79:  return lx64_getcwd64(nr, a1, a2);                       // 真：当前进程 cwd（★ A4-2a）
    case 80:  return lx64_chdir64(nr, a1);                           // ★ A4-2a：chdir(80)
    case 82:  return lx64_rename64(nr, a1, a2);                      // ★ A4-2a：rename(82)（同目录）
    case 83:  return lx64_fs_mutate64(nr, a1, 1);                    // mkdir：真写盘
    case 84:  return lx64_rmdir64(nr, a1);                           // ★ A4-2a：rmdir(84)
    case 87:  return lx64_fs_mutate64(nr, a1, 0);                    // unlink：真写盘（★ A4-2a 误删过一次，已恢复）
    case 132: return lx64_utime64(nr, a1, a2);                       // ★ A4-2a：utime(132)
    case 89:  return lx64_readlink64(nr, a1, a2, a3);                // 只对 /proc/self/exe 有值
    case 88:  return lx64_symlink64(nr, a1, a2);              // ★ v0.7.0：symlink(target, linkpath)
    case 86:  return lx64_link64(nr, a1, a2);                 // ★ v0.7.0：硬链接不支持（如实 -EPERM）
    case 96:  return lx64_gettimeofday64(nr, a1, a2);
    case 97:  return lx64_getrlimit64(nr, a1, a2);
    case 90:  return lx64_chmod_path64(a1, a2);                     // ★ P4：chmod(path, mode)
    case 91:  return lx64_fchmod64(a1, a2);                         // ★ P4：fchmod(fd, mode)
    case 92:  return lx64_chown_path64(a1, a2, a3);                 // ★ P4：chown(path, owner, group)
    case 93:  return lx64_fchown64(a1, a2, a3);                     // ★ P4：fchown(fd, owner, group)
    case 95:  return lx64_umask64(a1);                              // ★ P4：umask（返回旧值）
    case 102: return lx64_getuid64();                               // ★ P4：真实 uid
    case 104: return lx64_getgid64();                               // ★ P4：真实 gid
    case 105: return lx64_apply_cred64((uint32_t)a1, 0xFFFFFFFFu, (uint32_t)a1, 0xFFFFFFFFu);   // setuid
    case 106: return lx64_apply_cred64(0xFFFFFFFFu, (uint32_t)a1, 0xFFFFFFFFu, (uint32_t)a1);   // setgid
    case 107: return lx64_geteuid64();                              // ★ P4：真实 euid
    case 108: return lx64_getegid64();                              // ★ P4：真实 egid
    case 109: return lx64_setpgid64(a1, a2);                       // ★ A4-5：setpgid（最小作业控制替代）
    case 110: return lx64_getppid64();
    case 113: return lx64_apply_cred64((uint32_t)a1, 0xFFFFFFFFu, (uint32_t)a2, 0xFFFFFFFFu);   // setreuid
    case 117: return lx64_apply_cred64(0xFFFFFFFFu, (uint32_t)a1, 0xFFFFFFFFu, (uint32_t)a2);   // setresgid
    case 118: return lx64_apply_cred64((uint32_t)a1, 0xFFFFFFFFu, (uint32_t)a2, 0xFFFFFFFFu);   // setresuid
    case 120: return 0;                                             // getgroups：没有附加组（返回 0 个）
    case 158: return lx64_arch_prctl64(nr, a1, a2);                  // FS.base：真写 MSR
    case 160: return lx64_setrlimit64(nr, a1, a2);
    case 217: {                                                 // ★ v0.4.7：getdents64
        if (!user64_range_ok64(a2, a3)) { syscall64_deny64(nr, a2); return -LX64_EFAULT; }
        return lx64_getdents64((int)a1, (void*)(uintptr_t)a2, a3);
    }
    // 186）gettid：**线程 id**（不是 pid）。★ 之前这个号整个缺席 -> 掉进 default 打
    //   `[SYSCALL] enosys nr=186`，于是 glibc/musl 的 pthread_self()/TLS 初始化拿不到 tid
    //   （每线程缓存永远指向同一个值）。没有调度器时退回 0（与 getpid 的降级口径一致）。
    case 186: return task_current_id_64 ? (int64_t)task_current_id_64() : 0;
    // 218）set_tid_address(ctid)：把 ctid 记进**当前任务**并返回当前 tid（Linux 语义）。
    //   线程退出时由 mt64 清零这个地址并 FUTEX_WAKE 1 —— 这是 pthread_join 醒来的唯一机制。
    //   没有 task64（安装介质内核）时两个 weaken 符号都是 0：只返回 0，不改任何状态（如实降级）。
    case 218: {
        if (task64_set_clear_child_tid64) task64_set_clear_child_tid64(a1);
        return task64_current_tid64 ? (int64_t)task64_current_tid64() : 0;
    }
    case 228: return lx64_clock_gettime64(nr, a1, a2);
    case 257: return lx64_open64(nr, a2, a3);                       // openat(dirfd, path, flags, mode)
    case 318: return lx64_getrandom64(nr, a1, a2, a3);               // 伪随机（非密码学安全，如实标注）
    case 188: return lx64_setxattr64(nr, a1, a2, a3, a4);            // ★ v0.9.30：Linux setxattr
    case 191: return lx64_getxattr64(nr, a1, a2, a3, a4);            // ★ v0.9.30：Linux getxattr
    case 1024: return lx64_vmtu_snap_take64(nr, a1);                 // ★ v0.9.30：私有号 拍快照
    case 1025: return lx64_vmtu_snap_mount64(nr, a1);                 // ★ v0.9.30：私有号 挂载快照
    case 1026: return lx64_vmtu_quota_set64(nr, a1, a2);              // ★ v0.9.30：私有号 设配额
    case 1027: return lx64_vmtu_quota_get64(nr, a1, a2, a3);          // ★ v0.9.30：私有号 查配额
    case 1028: return lx64_vmtu_feat_enable64(nr, a1);               // ★ v0.9.30：私有号 开特性（root）
    // ==================== ★ v0.9.45（W2）：TEB/PEB 的 GS.base ====================
    // 为什么需要：Windows PE 的 TEB 是经 `%gs:0x30`（TEB 自身）/ `%gs:0x60`（PEB 指针）
    //   访问的。Linux 生态的 glibc 用 FS.base（158/ARCH_SET_FS），Windows 生态用 GS.base ——
    //   两条路互不干扰，所以各给一个私有号。
    // 为什么不用 WRGSBASE 指令：那要 CR4.FSGSBASE(bit16) 且要在每个 CPU 上开；
    //   私有 syscall 与既有 158 完全同构，且不依赖 CPU 特性位。
    case 1037: {                                    // set_gs_base(addr) -> 0 / -EINVAL
        if (!proc64_set_gs_base64) return -LX64_ENOSYS;
        return proc64_set_gs_base64(a1);
    }
    case 1038: {                                    // get_gs_base(out_u64) -> 0 / -EFAULT
        if (!proc64_get_gs_base64) return -LX64_ENOSYS;
        if (!user64_range_ok64(a1, 8)) { syscall64_deny64(nr, a1); return -LX64_EFAULT; }
        const uint64_t v = proc64_get_gs_base64();
        lx64_copy_to_user64(a1, &v, 8);
        return 0;
    }
#ifndef VIMTU_INSTALLER_MEDIA
    // ==================== ★ v0.9.33：ring3 驱动框架（私有号，只许追加）====================
    // 为什么在 syscall 层做字符串/指针校验、而不是塞进 r3drv64.cpp：
    //   `lx64_user_str64` / `user64_range_ok64` / `lx64_copy_to_user64` 这套用户指针校验
    //   全都只在本文件里（static）。框架层拿到的是**已校验的内核值**，它不碰用户指针 ——
    //   这样"某个驱动占用了错误指针"永远只会在这一层被拒，不会在机制层里到处补检查。
    case R3DRV_NR_REGISTER: {                       // (name, proto, disk, shm_id, bytes)
        char nm[24];
        if (lx64_user_str64(a1, nm, (uint32_t)sizeof(nm)) != 0) {
            syscall64_deny64(nr, a1);
            return -LX64_EFAULT;
        }
        const int64_t rc = r3drv64_register64(nm, (uint32_t)a2, (uint32_t)a3, (int32_t)a4, a5);
        return (rc >= 0) ? rc : -((rc == -1) ? LX64_EPERM : (rc == -3) ? LX64_EINVAL
                                  : (rc == -13) ? LX64_EACCES : LX64_ENOMEM);
    }
    case R3DRV_NR_BEAT:   return r3drv64_beat64();               // 心跳（监督器据此判活）
    case R3DRV_NR_KICK:   return r3drv64_kick64((int32_t)a1);    // 门铃：消费共享环
    case R3DRV_NR_DMA:    return r3drv64_dma_read64((int32_t)a1, a2, a3, (uint32_t)a4);   // 单发零拷贝
    case R3DRV_NR_COPY:   return r3drv64_copy_read64((int32_t)a1, a2, a3, (uint32_t)a4);  // 单发对照
    case R3DRV_NR_WRITE:  return r3drv64_write64((int32_t)a1, a2, a3, (uint32_t)a4);      // ★ v0.9.40 单发零拷贝写
    case R3DRV_NR_STATUS: {                         // (slot, out R3drvInfo, len)
        if (!user64_range_ok64(a2, a3) || a3 < (uint64_t)sizeof(R3drvInfo)) {
            syscall64_deny64(nr, a2);
            return -LX64_EINVAL;
        }
        R3drvInfo info;
        const int ok = r3drv64_info64((uint32_t)a1, &info);
        if (!ok) return -LX64_ENODEV;
        lx64_copy_to_user64(a2, &info, (uint64_t)sizeof(info));
        return 0;
    }
    case R3DRV_NR_ROUTE:                            // (disk, lba) -> R3DRV_ROUTE_*
        return (int64_t)r3drv64_route64((uint32_t)a1, (uint32_t)a2, nullptr);
#endif  // VIMTU_INSTALLER_MEDIA
    default:
        break;
    }
    (void)a5; (void)a6;
    syscall64_enosys_once64(nr);
    return -LX64_ENOSYS;
}

// ==================== 分发（两条路径共用一个入口）====================
extern "C" void syscall64_dispatch64(pt_regs64* r) {
    // syscall 指令路径：int_no = SYSCALL64_INSM_FRAME_MARK64（见 syscall_entry64.asm）
    // ★ v0.12.0：进内核先 CLAC（AC=0）—— SMAP 下"默认碰不到用户页"，要碰的地方自己 iso64_stac64()。
    //   int 0x80 那条路径在 isr_handler64 开头已经做过一次，这里管的是 `syscall` 指令那条。
    ISO64_CLAC_ON_ENTRY();
    if (r->int_no == SYSCALL64_INSM_FRAME_MARK64) {
        const uint64_t nr = r->rax;
        const uint64_t a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
        int64_t ret;
        lx64_fs_pending_flush64();          // ★ A3 下半：补写竞态窗口里没落地的 ARCH_SET_FS
        if (nr == 60 || nr == 231) {                       // exit / exit_group
            syscall64_log_insn64(nr, a1, a2, a3, 0);
            // ★ 本批：线程/进程的分野就记在这一位上（**不在这里拆任何东西**）。
            //   exit(60)       -> want_group_exit = 0：只死这一条任务；
            //   exit_group(231)-> want_group_exit = 1：trampoline 侧先杀同 proc 的兄弟线程。
            //   真正的收尾在 proc64_thread_exit64 的那个门控里（最后一个线程才拆地址空间 / fd 表），
            //   而 trampoline 回到哪条路径由 user64_exit_to_kernel64 的返回值决定（原语不动）。
            if (task64_set_want_group_exit64) task64_set_want_group_exit64(nr == 231 ? 1u : 0u);
            if (user64_exit_to_kernel64(r, a1)) {
                g_syscall64_exit_to_kernel64 = 1;          // 入口看到它就 jmp ring0 蹦床（别 sysret）
                return;
            }
            ret = 0;                                       // 不在 ring3：当普通调用返回 0
        } else {
            ret = syscall64_linux64(r);
            // ★ 第四十一批（第三刀）：**shell 会话进程的 write(1) 不打 trace** —— 它的 stdout 已走 fd 1 前端口
            //   （term64_shell_out64 自己逐段写串口；证据 = 有界见证 `[SH64] stdout fd1 pid=/total=`）。壳每行输出
            //   就是一次 write(1)，逐条打会撑爆串口（一屏 help ~100 行 × 106 B）并把 shell 文本流打碎；
            //   与 syscall64_trace_skip64 对 1029..1036 心跳号的同一口径。只跳「当前进程就是 shell 会话进程 + 号 1」。
            const bool sh_out_skip = (nr == 1 && term64_shell_is_current64 && term64_shell_is_current64());
            if (!sh_out_skip && !syscall64_trace_skip64(nr) && syscall64_trace_budget64(nr))
        syscall64_log_insn64(nr, a1, a2, a3, ret);
        }
        // ---- 出口前自检：sysret 只能回"用户窗口内的地址 + CS=0x2B/SS=0x23" ----
        // 帧一旦被谁改坏（本模块踩过：syscall 帧与中断帧共用栈顶导致 rip/cs 槽被覆盖），
        // 直接 sysret 会在**用户的 CS/RSP 上下文里**抛 #GP，非常难查。这里改成：发现异常就
        // 不 sysret，改走内核蹦床（user64_resume_tramp64）回 ring0，并留下证据。
        if ((r->rip < USER64_CODE_VA64 || r->rip >= USER64_CODE_VA64 + USER64_WINDOW_BYTES64) ||
            r->cs != SEL64_UCODE || r->ss != SEL64_UDATA) {
            dbg64_line_begin64();
            dbg64_str("[SYSCALL] insn frame bad rip=");
            dbg64_hex64(r->rip);
            dbg64_str(" cs=");
            dbg64_hex64(r->cs);
            dbg64_str(" ss=");
            dbg64_hex64(r->ss);
            dbg64_str(" -> kernel trampoline\n");
            dbg64_line_end64();
            r->rax = (uint64_t)ret;
            if (user64_exit_to_kernel64(r, 0)) { g_syscall64_exit_to_kernel64 = 1; return; }
            return;                                        // 实在回不去：保持原样（不该发生）
        }
        // ★ 每次正常返回前都必须**重新**清掉出口开关：它是全局量，而本任务的系统调用
        //   可能在 wait4/nanosleep 里被挂起（让别的任务跑），别的任务那会儿走 exit 会把这个
        //   全局置 1；等本任务回来时若不再清一次，入口汇编就会误判"本帧已 exit"并 jmp 到
        //   ring0 蹦床（实测症状：父进程 wait4 返回后整机停住 —— 蹦床按 ctx 复位栈、ret 进
        //   已释放的内核栈）。
        g_syscall64_exit_to_kernel64 = 0;
        r->rax = (uint64_t)ret;
        // ★ 本批：**安全点**（最高优先级覆盖点）。futex WAIT 被唤醒后一定经过这里；
        //   当前任务若是被 exit_group 请求终止的兄弟线程，就在这里走自己的退栈路径
        //   （task_exit64 不返回）—— 回收路径因此只在它真的 DEAD 之后才 kfree 它的内核栈。
        //   放在 sig64_deliver64 之前：被杀的任务不该再往用户栈写信号帧（用户区可能马上要被拆）。
        //   弱引用（安装介质内核没有 task64.cpp）：判空后调用。
        if (task64_kill_safepoint64) task64_kill_safepoint64();
        sig64_deliver64(r, "syscall");                              // ★ A4-5：回用户态前投递未决信号
        return;
    }

    // int 0x80 路径（Vimtu64 自有 ABI）：行为与引入 syscall 指令之前完全一致
    const uint64_t nr = r->rax;
    const uint64_t a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
    int64_t ret = -1;

    switch (nr) {
    case 1:                                                     // write(fd, buf, len)
        ret = syscall64_write64(nr, a1, a2, a3);
        if (syscall64_trace_budget64(nr)) syscall64_log64(nr, a1, a2, a3, ret);
        break;

    case 2:                                                     // exit(code)
        if (syscall64_trace_budget64(nr)) syscall64_log64(nr, a1, a2, a3, 0);
        if (user64_exit_to_kernel64(r, a1)) return;             // 帧已改写：不回用户态
        ret = -1;                                               // 不在 ring3：当普通调用处理
        break;

    case 3:                                                     // getpid()
        // ★ A4-5：有进程上下文时返回**进程 pid**（与 Linux 号段 39 一致）—— 用户 lib 的 getpid()
        //   走的就是这一号，而 raise()/setpgid(0,0)/kill(-pgid) 全都要真 pid（拿任务 id 会打错对象：
        //   实测症状 = `[SIG64] send FAILED pid=223 (no such process)`，raise 根本没打到自己）。
        //   没有进程上下文（任务 0 / 共享模式）时退回任务 id（老行为）。
        ret = (lx64_have_proc64() && proc64_current_pid64 && proc64_current_pid64() > 0)
                  ? (int64_t)proc64_current_pid64()
                  : (int64_t)(task_current_id_64 ? task_current_id_64() : 0);
        break;

    case 4:                                                     // ticks()
        ret = (int64_t)g_ticks64;
        break;

    case 5:                                                     // sleep_ms(ms)
        ret = syscall64_sleep64((uint32_t)a1);
        break;

    case 6: {                                                   // open(path)：本轮接真 FD 层（只读）
        char path[LX64_PATH_MAX];
        if (lx64_user_str64(a1, path, LX64_PATH_MAX) != 0) { ret = -1; break; }
        {   // ★ 第二十二批：/proc 合成文件在**自有 ABI** 这条路上也要能开（同 7/8 号的理由：
            //   user/lib 的 open() 在只读且不带 CREAT/TRUNC 时走 6 号，不到 LX 2 号）
            const int64_t pv = lx64_proc_open64(path, 0);
            if (pv != -9999) { ret = pv; break; }
        }
        const int f = fd64_open64(path, 0);
        ret = (f < 0) ? -1 : (int64_t)f;
        break;
    }

    case 7: {                                                   // read(fd, buf, len)
        if (a1 < 3 || a3 == 0) { ret = (a1 < 3) ? -1 : 0; break; }
        uint64_t len = a3;
        if (len > LX64_READ_MAX) len = LX64_READ_MAX;
        if (!user64_range_ok64(a2, len)) { ret = -1; break; }
        {   // ★ 第二十二批：ring-3 的 read() 包装在只读时走**自有 7 号**、到不了 LX 0 号；
            //   不补这一句，taskmgr 开了 /proc 合成文件后读回来是 -1（fd64 不认 900.. 号段）。
            const int64_t pr = lx64_proc_read64((int)a1, (void*)(uintptr_t)a2, len);
            if (pr != -9999) { ret = pr; break; }
        }
        const int n = fd64_read64((int)a1, g_lx_readbuf64, (int)len);
        if (n < 0) { ret = -1; break; }
        if (n > 0) lx64_copy_to_user64(a2, g_lx_readbuf64, (uint64_t)n);
        ret = n;
        break;
    }

    case 8:                                                     // close(fd)
        {   // ★ 第二十二批：/proc 合成文件的 fd 先还给合成层（fd 号段 900..）
            const int64_t pc = lx64_proc_close64((int)a1);
            if (pc != -9999) { ret = pc; break; }
        }
        ret = (fd64_close64((int)a1) == 0) ? 0 : -1;
        break;

    // ★ A1：用户态绘图（自有 ABI 专用号；Linux 号段的 9/10/11 是 mmap/mprotect/munmap，别混）
    case 9:                                                     // fb_map(out_va, out_info)
        ret = sc64_fb_map64(a1, a2);
        break;

    case 10:                                                    // fb_flip(x, y, w, h)：第 4 个参数在 r10
        ret = sc64_fb_flip64(a1, a2, a3, r->r10);
        break;

    case 11:                                                    // fb_present()
        ret = sc64_fb_present64();
        break;

    // ★ A5 前置：自有 ABI 12/13/14（用户态输入事件投递 + 共享内存缓冲）。
    //   语义/结构体/错误码：kernel/input64.h（12）与 kernel/proc64.h 的 A5 段（13/14）。
    //   安装介质内核不链 proc64.cpp -> 13/14 的 weak 引用为 0 -> 返回 -1（**不假装成功**）。
    case 12:                                                    // input_poll(out, max, flags)
        ret = ev64_poll64(a1, (uint32_t)a2, (uint32_t)a3);
        break;

    case 13:                                                    // shm_create(size)
        ret = proc64_shm_create64 ? proc64_shm_create64(a1) : -1;
        if (!proc64_shm_create64) syscall64_deny64(nr, a1);
        break;

    case 14:                                                    // shm_map(id, offset, len, out_va)：out_va 在 r10
        ret = proc64_shm_map64 ? proc64_shm_map64(a1, a2, a3, r->r10) : -1;
        if (!proc64_shm_map64) syscall64_deny64(nr, r->r10);
        break;

    // ★ A5：Wayland 基础骨架（自有 ABI 15..21）。语义/结构/错误码：kernel/wl64.h。
    //   号位对应（rdi/rsi/rdx/r10 = 参数 1..4）：
    //     15 wl_surface_create(w, h, format)
    //     16 wl_surface_attach(surf, shm_id, offset)
    //     17 wl_surface_damage(surf, x|y<<32, w|h<<32)     ← 5 个分量打包进 2 个寄存器（见 wl64.h）
    //     18 wl_surface_commit(surf)
    //     19 wl_surface_destroy(surf)
    //     20 wl_seat_get()
    //     21 wl_display_dispatch(timeout_ms, out, max)
    //   安装介质内核不链 wl64.cpp -> weak 为 0 -> 返回 -1 并打 [SYSCALL] deny（**不假装成功**）。
    case 15:                                                    // wl_surface_create(w, h, format)
        ret = wl64_surface_create64 ? wl64_surface_create64(a1, a2, a3) : -1;
        if (!wl64_surface_create64) syscall64_deny64(nr, a1);
        break;

    case 16:                                                    // wl_surface_attach(surf, shm_id, offset)
        ret = wl64_surface_attach64 ? wl64_surface_attach64(a1, a2, a3) : -1;
        if (!wl64_surface_attach64) syscall64_deny64(nr, a1);
        break;

    case 17:                                                    // wl_surface_damage(surf, xy, wh)
        ret = wl64_surface_damage64 ? wl64_surface_damage64(a1, a2, a3) : -1;
        if (!wl64_surface_damage64) syscall64_deny64(nr, a1);
        break;

    case 18:                                                    // wl_surface_commit(surf)
        ret = wl64_surface_commit64 ? wl64_surface_commit64(a1) : -1;
        if (!wl64_surface_commit64) syscall64_deny64(nr, a1);
        break;

    case 19:                                                    // wl_surface_destroy(surf)
        ret = wl64_surface_destroy64 ? wl64_surface_destroy64(a1) : -1;
        if (!wl64_surface_destroy64) syscall64_deny64(nr, a1);
        break;

    case 20:                                                    // wl_seat_get()
        ret = wl64_seat_get64 ? wl64_seat_get64() : -1;
        if (!wl64_seat_get64) syscall64_deny64(nr, 0);
        break;

    case 21:                                                    // wl_display_dispatch(timeout_ms, out, max)
        ret = wl64_display_dispatch64 ? wl64_display_dispatch64(a1, a2, a3) : -1;
        if (!wl64_display_dispatch64) syscall64_deny64(nr, a2);
        break;

    // ★ B-wm：Ring 3 合成器（自有 ABI 22..26）。语义/结构/错误码：kernel/wl64.h 的 "B-wm" 段。
    //   号位对应（rdi/rsi/rdx/r10 = 参数 1..4）：
    //     22 wl_composer_get()
    //     23 wl_surface_export(idx, out)
    //     24 wl_surface_map(surf, out)
    //     25 wl_surface_ack(surf)
    //     26 wl_seat_post(out_ev)
    //   只有注册过的合成器进程能调（权限判定在 wl64.cpp 里，这里只转交）。
    //   安装介质内核不链 wl64.cpp -> weak 为 0 -> 返回 -1 并打 [SYSCALL] deny（**不假装成功**）。
    case 22:                                                    // wl_composer_get(out_rect)
        ret = wl64_composer_get64 ? wl64_composer_get64(a1) : -1;
        if (!wl64_composer_get64) syscall64_deny64(nr, 0);
        break;

    case 23:                                                    // wl_surface_export(idx, out)
        ret = wl64_surface_export64 ? wl64_surface_export64(a1, a2) : -1;
        if (!wl64_surface_export64) syscall64_deny64(nr, a2);
        break;

    case 24:                                                    // wl_surface_map(surf, out)
        ret = wl64_surface_map64 ? wl64_surface_map64(a1, a2) : -1;
        if (!wl64_surface_map64) syscall64_deny64(nr, a2);
        break;

    case 25:                                                    // wl_surface_ack(surf)
        ret = wl64_surface_ack64 ? wl64_surface_ack64(a1) : -1;
        if (!wl64_surface_ack64) syscall64_deny64(nr, a1);
        break;

    case 26:                                                    // wl_seat_post(out_ev)
        ret = wl64_seat_post64 ? wl64_seat_post64(a1) : -1;
        if (!wl64_seat_post64) syscall64_deny64(nr, a1);
        break;                                              // ★ 这条 case 的 break 不能少：少了会掉进 48 号（pci_map_bar）

    // ★ W3 第二批：27 = wl_surface_move(surf, xy) —— 窗口重定位（拖动）。语义/权限/夹取：kernel/wl64.h。
    //   xy = (x 低 32 位) | (y 高 32 位)，与 17 号 damage 的打包口径一致。
    case 27:                                                    // wl_surface_move(surf, xy)
        ret = wl64_surface_move64 ? wl64_surface_move64(a1, a2) : -1;
        if (!wl64_surface_move64) syscall64_deny64(nr, a1);
        break;

    // ★ v0.11.1（第二步 wl_surface → Window）：28 = wl_surface_set_decor(surf, flags, title)。
    //   语义/权限/错误码/打点：kernel/wl64.h 的 WL64_ABI_SURFACE_DECOR64 段。
    //   把 surface 声明成窗口 -> 装饰（标题栏/三按钮/圆角/边框）由**合成器**画，
    //   客户端不再自绘；装饰不改几何，所以几何类的老验收判据全部不变。
    case 28:                                                    // wl_surface_set_decor(surf, flags, title)
        ret = wl64_surface_set_decor64 ? wl64_surface_set_decor64(a1, a2, a3) : -1;
        if (!wl64_surface_set_decor64) syscall64_deny64(nr, a1);
        break;

    case 29:                                                    // wl_surface_title(surf, out, cap)
        ret = wl64_surface_title64 ? wl64_surface_title64(a1, a2, a3) : -1;
        if (!wl64_surface_title64) syscall64_deny64(nr, a1);
        break;

    // ★ v0.11.2：30 = wl_surface_ctl(surf, action) —— 标题栏三按钮的真实语义。
    //   action 1=close（销毁 + 给拥有者投 type=7 的 CLOSE 事件）/ 2=collapse 开关 / 3=maximize 开关。
    //   状态由内核的 surface 表持有（两条合成路共用一份，见 kernel/wl64.h）。
    case 30:                                                    // wl_surface_ctl(surf, action)
        ret = wl64_surface_ctl64 ? wl64_surface_ctl64(a1, a2) : -1;
        if (!wl64_surface_ctl64) syscall64_deny64(nr, a1);
        break;
    // ★ v0.11.4：31/32/33 —— 中文标题位图 / 应用身份 / 应用图标（合成器不再自己光栅化、自己认图标）。
    //   语义/权限/错误码：kernel/wl64.h 的 WL64_ABI_SURFACE_TITLEALPHA64/SETAPP64/APPICON64 段。
    //   31 返回 (宽<<16)|高；32/33 返回 0/kind。安装介质内核不链 wl64.cpp -> weak 为 0 -> deny。
    case 31:                                                    // wl_surface_title_alpha(surf, out, cap)
        ret = wl64_surface_title_alpha64 ? wl64_surface_title_alpha64(a1, a2, a3) : -1;
        if (!wl64_surface_title_alpha64) syscall64_deny64(nr, a1);
        break;

    case 32:                                                    // wl_surface_set_app(surf, name)
        ret = wl64_surface_set_app64 ? wl64_surface_set_app64(a1, a2) : -1;
        if (!wl64_surface_set_app64) syscall64_deny64(nr, a1);
        break;

    case 33:                                                    // wl_surface_app_icon(surf, out, cap)
        ret = wl64_surface_app_icon64 ? wl64_surface_app_icon64(a1, a2, a3) : -1;
        if (!wl64_surface_app_icon64) syscall64_deny64(nr, a1);
        break;
    // ★ v0.12.14：34 = text_raster64(req) —— ring3 借内核字形（浏览器中文 + 8-bit 覆盖率）。
    //   语义/结构/错误码见本文件上方 sc64_text_raster64 的注释块与 kernel/syscall64.h。
    case 34:                                                    // text_raster64(req_uptr)
        ret = sc64_text_raster64(a1);
        break;
    // ★ v0.14.1：35 = wl_surface_resize(surf, w, h) —— ring3 窗口改自己的客户区尺寸（像素预算 4 MiB / 1,048,576 px）。
    //   为什么需要：surface 尺寸原本**只在创建时写一次**，于是"窗口变宽 → 网格列数变化"没有任何入口。
    //   内核侧只校验（w,h>0、w*h ≤ WL64_MAX_PIXELS64、w*h*4 ≤ 该 surface 的 shm 字节数）并投一条
    //   WL64_EV_RESIZE64（type=8，x=新w、y=新h），**不碰焦点**（焦点只在 appload 装载成功后由
    //   ev64_focus_set64 设置 —— 把授焦点放进建窗/改尺寸路径会让合成器抢焦点，v0.14.0 实测过）。
    //   返回码：0 / -1 EPERM（无 wl64）/ -3 ENOENT / -4 EINVAL / -6 ENOSPC。
    case 35:                                                    // wl_surface_resize(surf, w, h)
        ret = wl64_surface_resize64 ? wl64_surface_resize64(a1, a2, a3) : -1;
        if (!wl64_surface_resize64) syscall64_deny64(nr, a1);
        break;
    // ★ 第三十一批：36 = wl_surface_geom(surf, out_uptr) —— ring3 读自己窗口的装饰框矩形 (x,y,w,h)
    //   （ring-3 回收站窗口打 geom/row/btn 屏幕坐标用）。语义/权限/错误码：kernel/wl64.h 的 36 号段。
    case 36:                                                    // wl_surface_geom(surf, out_uptr)
        ret = wl64_surface_geom64 ? wl64_surface_geom64(a1, a2) : -1;
        if (!wl64_surface_geom64) syscall64_deny64(nr, a1);
        break;
    // ★ 本批：用户态设备映射（48 pci_map_bar）。语义/权限/错误码：kernel/syscall64.h 的那一段。
    //   第 4 个参数（out_len）在 r10 —— 与 fb_flip(10) 同款（自有 ABI 只有 rdi/rsi/rdx + r10）。
    //   安装介质内核不链 proc64.cpp -> proc64_devmap64 为 0 -> 返回 -1 并 deny（不假装成功）。
    case 48:                                                    // pci_map_bar(bdf, bar, out_va, out_len)
        ret = sc64_pci_map_bar64(a1, a2, a3, r->r10);
        break;
        break;
    // ★ 本批：系统音效（49 audio_play）。语义/错误码/打点：kernel/syscall64.h 的那一段。
    //   rdi=pcm_va / rsi=frames / rdx=format；只用三个参数（第 4 个参数 r10 不参与）。
    //   内核**只校验 + 转发**给 hda64_play64；策略（素材/音量/静音/采样率/混音）全在用户态。
    case 49:                                                    // audio_play(pcm_va, frames, format)
        ret = sc64_audio_play64(a1, a2, a3);
        break;

    // ★ 本批：目录枚举 ABI（自有 int 0x80 号 50/51/52）。语义/布局/错误码/打点：kernel/syscall64.h。
    //   内核**只校验 + 转发**给 fd64 的每进程目录 fd；策略（排序/过滤/递归）全在用户态
    //   （user/busybox/vimtu_dirent.c）。这三号**不是 enosys 号**。
    case 50:                                                    // dir_open(path)
        ret = sc64_dir_open64(a1);
        break;

    case 51:                                                    // dir_read(fd, out, cap)
        ret = sc64_dir_read64(a1, a2, a3);
        break;

    case 52:                                                    // dir_close(fd)
        ret = sc64_dir_close64(a1);
        break;

    // ★ P9：原始帧收发 ABI（自有 int 0x80 号 53 net_raw）。语义/错误码/打点：kernel/netraw64.h。
    //   本号**不是 enosys 号**：它做校验 + 转发给 e1000 既有的收发（内核里没有协议解析；
    //   DHCP/DNS/UDP/TCP/ARP 全在 ring3 的 /bin/netd）。安装内核里弱符号为 0 -> -1 + deny。
    case 53:                                                    // net_raw(op, arg1, arg2)
        ret = sc64_net_raw64(a1, a2, a3);
        break;


    // ★ 本批：回收站虚拟项 ABI（自有 int 0x80 号 54 recycle_virt；op=0 list / 1 restore / 2 delete）。
    //   语义 / 错误码 / 打点唯一说明 = kernel/syscall64.h 的「回收站虚拟项 ABI（54）」段；
    //   落点是 kernel/desktopops64.cpp 里与回收站窗口行点击**同一份**代码（不新增策略）。
    //   本号**不是 enosys 号**：安装介质内核不链 desktopops64.cpp -> 弱符号为 0 -> -ENOSYS + deny。
    case 54:                                                    // recycle_virt(op, arg1, arg2)
        if (!RVIRT64_CHANNEL) { syscall64_deny64(nr, a1); ret = -LX64_ENOSYS; break; }
        ret = sc64_recycle_virt64(a1, a2, a3, r->r10);
        break;

    // ★ 本批：卷切换 ABI（自有 int 0x80 号 55 vol；op=0 current / 1 switch / 2 list）。
    //   语义 / 错误码 / 打点唯一说明 = kernel/syscall64.h 的「卷切换 ABI（55）」段；
    //   切卷 = drive64_activate_letter64（与内核终端 `vol D:` 同一条路径，不新增策略）。
    //   本号**不是 enosys 号**（drive64.cpp 两个内核都链）；通道开关见 VOL64_CHANNEL。
    case 55:                                                    // vol(op, arg1, arg2)
        if (!VOL64_CHANNEL) { syscall64_deny64(nr, a1); ret = -LX64_ENOSYS; break; }
        ret = sc64_volume64(a1, a2, a3);
        break;
    // ★ 本批（explorer 前置接口批）：dir64 续读通道（自有 int 0x80 号 56 dir_page）。
    //   语义 / 页头 / 错误码 / 打点唯一说明 = kernel/syscall64.h 的「dir64 续读通道（56）」段；
    //   只按游标转发既有 fs64_list64（0 行 FS 代码；不碰 fd64、不扩任何表）。
    //   通道开关 = kernel/fd64.h 的 EXPLORER_PREP64_CHANNEL（0 -> -ENOSYS + deny；op 50/51/52 不受影响）。
    case 56:                                                    // dir_page(path, out, cap, cursor)
        if (!EXPLORER_PREP64_CHANNEL) { syscall64_deny64(nr, a1); ret = -LX64_ENOSYS; break; }
        ret = sc64_dir_page64(a1, a2, a3, r->r10);
        break;
    // ★ 第三十六批（P1 explorer ring-3 最小前置接口批）：只读配置位 ABI（自有 int 0x80 号 37 cfg_read）。
    //   语义 / 错误码 / 打点唯一说明 = kernel/syscall64.h 的「只读配置位 ABI（37）」段；
    //   只转发 config64 的内存 KV 与 GUI 运行时语言位（只读、不落盘、不新增策略）。
    //   通道开关 = kernel/p1_64.h 的 EXPLORER_P1_CHANNEL（0 -> -ENOSYS + deny）；安装介质内核弱符号为 0 -> -ENOSYS。
    case 37:                                                    // cfg_read(op)
        ret = sc64_cfg_read64(a1);
        break;
    default:
        ret = -1;
        break;
    }
    r->rax = (uint64_t)ret;
    // ★ 本批：int 0x80 出口的**安全点**（与 syscall 指令路径同一处语义）。
    //   自有 ABI 的 sleep/poll/futex 都走这条路径；被杀的任务在这里退栈，绝不带着
    //   "还会被调度的内核帧"回到已被拆掉的地址空间。
    if (task64_kill_safepoint64) task64_kill_safepoint64();
    // ★ A4-5：int 0x80 路径也一样 —— 系统调用出口是"阻塞在 sleep/wait4 里的进程"最先能收到
    //   信号的地方（帧是中断帧，iretq 会照改后的 rip/rsp 回到 handler 或内核蹦床）。
    sig64_deliver64(r, "syscall-int80");
    sig64_deliver64(r, "syscall-int80");
}

// ==================== MSR：打开 syscall/sysret ====================
static inline uint64_t sc64_rdmsr(uint32_t msr) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static inline void sc64_wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

#define MSR64_EFER   0xC0000080u
#define MSR64_STAR   0xC0000081u
#define MSR64_LSTAR  0xC0000082u
#define MSR64_FMASK  0xC0000084u

// FMASK：入口自动清掉 RFLAGS 的这些位。0x700 = TF(0x100) | IF(0x200) | DF(0x400)。
//   IF -> 入口先关中断（入口自己决定何时开；本实现全程关，sysret 时用 r11 恢复用户 IF）
//   DF -> 保证入口汇编里的字符串/内存操作方向是"向上"（本入口只有 push/pop，防御性）
static const uint32_t SC64_FMASK64 = 0x700u;
// STAR[63:48] = 0x1B -> sysret 的 CS = 0x2B、SS = 0x23；[47:32] = 0x08 -> syscall 的 CS = 0x08、SS = 0x10
static const uint64_t SC64_STAR64  = ((uint64_t)0x1B << 48) | ((uint64_t)0x08 << 32);

// 打开 EFER.SCE + 写 STAR/LSTAR/FMASK。幂等，可重复调用（自检里也调一次，保证测的是配置后的现场）。
// ★ v0.11.9（KPTI）：LSTAR 的目标在下面定义（KPTI 打开时会指向共享入口区）
uint64_t syscall64_lstar_target64();

// 打开 EFER.SCE + 写 STAR/LSTAR/FMASK。幂等，可重复调用（自检里也调一次，保证测的是配置后的现场）。
static void syscall64_init_msr64() {
    uint64_t efer = sc64_rdmsr(MSR64_EFER);
    if (!(efer & 1u)) {
        sc64_wrmsr(MSR64_EFER, efer | 1u);                      // EFER.SCE = bit0
    }
    sc64_wrmsr(MSR64_STAR,  SC64_STAR64);
    sc64_wrmsr(MSR64_LSTAR, syscall64_lstar_target64());
    sc64_wrmsr(MSR64_FMASK, SC64_FMASK64);

    // 留证（自动验收 grep；回读 MSR 确认真的写进去了）
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] msr init EFER.SCE=");
    dbg64_dec(sc64_rdmsr(MSR64_EFER) & 1u);
    dbg64_str(" star=");
    dbg64_hex64(sc64_rdmsr(MSR64_STAR));
    dbg64_str(" lstar=");
    dbg64_hex64(sc64_rdmsr(MSR64_LSTAR));
    dbg64_str(" fmask=");
    dbg64_hex64(sc64_rdmsr(MSR64_FMASK));
    dbg64_nl();
    dbg64_line_end64();
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] syscall insn entry ready (rustar: STAR=0x1B<<48|0x08<<32 -> CS=0x2B SS=0x23)\n");
    dbg64_line_end64();
}

// ★ v0.11.9（KPTI）：LSTAR 到底指向谁。
//   默认 = kernel/syscall_entry64.asm 的 syscall64_insn_entry64（内核高半区）；
//   KPTI 启用后 = 共享入口区里的 kpti64_syscall_entry64 标号（用户表里也能取指，
//   入口先切栈再切 CR3，出口最后一刻切回用户表 —— 见 kernel/kpti_blob64.asm）。
//   自检断言也用这个函数，保证"断言的就是真正写进 MSR 的值"。
uint64_t syscall64_lstar_target64() {
    const uint64_t t = kpti64_syscall_entry_va64();
    return t ? t : (uint64_t)(uintptr_t)syscall64_insn_entry64;
}

// 给 kernel/kpti64.cpp 用：KPTI 启用后把 LSTAR 重新指到共享入口（幂等）。
void syscall64_kpti_set_lstar64(uint64_t entry) {
    if (!entry) return;
    sc64_wrmsr(MSR64_LSTAR, entry);
}

// ==================== 自检 ====================
// 位含义：bit0 ABI/用户窗口常量自洽、bit1 GDT 现场（选择子/段类型）、bit2 范围校验负例、
//         bit3 syscall 指令路径的 MSR 现场（EFER.SCE / STAR / LSTAR / FMASK / 帧标记）
int syscall64_selftest64() {
    int fail = 0;

    // ---- bit0：ABI 常量 ----
    if (USER64_CODE_VA64 < 0x100000000ULL) fail |= 1;                       // 用户窗口必须在 4GiB 以上
    if (USER64_STACK_VA64 < USER64_CODE_VA64) fail |= 1;
    if (USER64_STACK_VA64 + USER64_STACK_BYTES64 > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) fail |= 1;
    if (SEL64_UCODE != 0x2B || SEL64_UDATA != 0x23) fail |= 1;
    // Linux 路径的固定区必须都落在窗口内、且互不重叠（改常量时这里会先报）
    if (USER64_BRK_VA64 <= USER64_STACK_VA64 + USER64_STACK_BYTES64) fail |= 1;
    if (USER64_BRK_VA64 + USER64_BRK_BYTES64 > USER64_MMAP_VA64) fail |= 1;
    if (USER64_MMAP_VA64 < USER64_BRK_VA64 + USER64_BRK_BYTES64) fail |= 1;
    if (USER64_MMAP_VA64 + USER64_MMAP_MIN_BYTES64 > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) fail |= 1;
    // ★ A1：FB 映射区必须"在用户半区（< 0x0000_8000_0000_0000 的规范用户地址）、与用户窗口不重叠、
    //   且装得下 4K 后备缓冲（3840x2160x4 ≈ 33MiB）"——这三个常量是 fb_map(9) 的地址依据。
    if (USER64_FB_VA64 < 0x100000000ULL) fail |= 1;
    if (USER64_FB_VA64 <= USER64_CODE_VA64 + USER64_WINDOW_BYTES64) fail |= 1;
    if (USER64_FB_VA64 + USER64_FB_BYTES64 > 0x0000800000000000ULL) fail |= 1;
    if (USER64_FB_BYTES64 < 3840ULL * 2160ULL * 4ULL) fail |= 1;

    // ---- bit1：GDT 现场（access 字节 = 原始描述符 bits 40..47；gran = bits 48..55）----
    // ★ 屏蔽 CPU 会自己置的位：段被加载时置"访问位 A"（type bit0），ltr 把 TSS 类型
    //   从 0x9（可用）置成 0xB（忙）。屏蔽后才是描述符的静态编码。
    if (((gdt_entry_raw64(1) >> 40) & 0xFE) != 0x9A) fail |= 2;             // 内核代码（未变）
    if (((gdt_entry_raw64(2) >> 40) & 0xFE) != 0x92) fail |= 2;             // 内核数据（未变）
    if (((gdt_entry_raw64(4) >> 40) & 0xFE) != 0xF2) fail |= 2;             // 用户数据 DPL=3
    if (((gdt_entry_raw64(5) >> 40) & 0xFE) != 0xFA) fail |= 2;             // 用户代码 DPL=3
    if (((gdt_entry_raw64(5) >> 48) & 0x20) != 0x20) fail |= 2;             // 用户代码 L=1
    if (((gdt_entry_raw64(6) >> 40) & 0xFD) != 0x89) fail |= 2;             // TSS 在 index 6

    // ---- bit2：范围校验必须拒绝内核地址/窗口外/溢出（安全闸门的最关键用例）----
    if (user64_range_ok64(0x100000, 16)) fail |= 4;                                 // 内核镜像
    if (user64_range_ok64(0xFFFFFFFF80100000ULL, 16)) fail |= 4;                    // 内核高半区
    if (user64_range_ok64(USER64_CODE_VA64 - 1, 2)) fail |= 4;                      // 窗口下界前
    if (user64_range_ok64(USER64_CODE_VA64 + USER64_WINDOW_BYTES64, 8)) fail |= 4;  // 窗口上界外
    if (user64_range_ok64(USER64_CODE_VA64 + USER64_WINDOW_BYTES64 - 1, 4096)) fail |= 4;  // 跨上界
    if (user64_range_ok64(USER64_CODE_VA64, 0)) fail |= 4;                          // len=0
    if (user64_range_ok64(0xFFFFFFFFFFFFFFFFULL, 4096)) fail |= 4;                  // 溢出

    // ---- bit3：syscall 指令路径的 MSR 现场（配一次再看，保证测的是配置后的值）----
    syscall64_init_msr64();
    {
        if (!(sc64_rdmsr(MSR64_EFER) & 1u)) fail |= 8;                              // EFER.SCE
        if (sc64_rdmsr(MSR64_STAR) != SC64_STAR64) fail |= 8;                       // STAR 全 64 位比对
        // ★ v0.11.9：KPTI 打开后 LSTAR 指向共享入口区（syscall64_lstar_target64 是唯一真源）
        if (sc64_rdmsr(MSR64_LSTAR) != syscall64_lstar_target64()) fail |= 8;
        if (sc64_rdmsr(MSR64_FMASK) != (uint64_t)SC64_FMASK64) fail |= 8;
        if ((SC64_STAR64 >> 48) != 0x1Bu) fail |= 8;                                // sysret CS/SS 的来源
        if (SEL64_UCODE != (uint16_t)(((SC64_STAR64 >> 48) + 16) & 0xFFFF)) fail |= 8;
        if (SEL64_UDATA != (uint16_t)(((SC64_STAR64 >> 48) + 8) & 0xFFFF)) fail |= 8;
        if (SYSCALL64_INSM_FRAME_MARK64 == 0x80ULL) fail |= 8;                      // 必须与 int 0x80 区分
        if (g_syscall64_kstack64 == 0) fail |= 8;                                   // 入口换栈用的栈顶
    }

    return fail;
}

// ==================== 初始化 ====================
void syscall64_init64() {
    // 1) int 0x80 门：idt_build() 里已经装成 0xEE（DPL=3 中断门）；这里再显式装一次并留证，
    //    让"ring3 能 int 0x80"这件事不依赖任何构建顺序。
    idt_set_gate64(128, (uint64_t)(uintptr_t)isr128_64, SEL64_KCODE, 0xEE, 0);
    dbg64_line_begin64();
    dbg64_str("[SYSCALL] int 0x80 gate installed (dpl=3, abi: rax=nr rdi/rsi/rdx=args ret=rax)\n");
    dbg64_line_end64();

    // 2) syscall 指令路径：EFER.SCE + STAR/LSTAR/FMASK（Linux 程序唯一会用的入口）
    syscall64_init_msr64();

    // 3) 自检（含 MSR 现场）
    const int st = syscall64_selftest64();
    if (st == 0) {
        dbg64_line_begin64();
        dbg64_str("[SYSCALL] selftest PASS\n");
        dbg64_line_end64();
    } else {
        dbg64_line_begin64();
        dbg64_str("[SYSCALL] selftest FAIL mask=");
        dbg64_dec((uint64_t)st);
        dbg64_nl();
        dbg64_line_end64();
    }
}
