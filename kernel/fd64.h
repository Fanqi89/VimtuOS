// fd64.h - Vimtu64 的 FD 层：**每进程** fd 表 + 引用计数的打开文件对象 + pipe
//
// ★ A4-2a：**标准流槽可替换**（dup2 到 0/1/2 真生效）+ 最小"控制台 tty"对象 + readdir 类型判定修正。
//   * **表按进程**：每张 FdTable64 有 32 个槽，**槽号就是 fd 号**（0..31）；槽 0/1/2 是**标准流槽**，
//     默认**空** —— 空 = 老语义（0 = 立刻 EOF、1 = 串口+屏幕、2 = 只串口，由 syscall64 认）；
//     一旦被 dup2 绑上真实对象（文件 / pipe / tty），该 fd 的 read/write/close/ioctl 就走本层对象，
//     与 fd >= 3 完全同一条路径。分配新 fd 时从槽 3 起（0/1/2 不会被自动占用）。
//     FdTable64*（fd64_table_alloc64 从池里取）；任务经 task_proc_of_current64()
//     找到自己的进程再拿到表；**没有进程上下文**时（任务 0 = 桌面/终端、安装介质内核、
//     启动早期）退回**内核表** fd64_kernel_table64()——“终端”就是这张表的拥有者。
//   * **打开文件对象 + 引用计数**：fd 槽指向一个 OpenFile64（路径、flags、**偏移游标**、
//     引用计数、目录缓存、pipe 端）。语义严格按 Linux：
//       - dup/dup2：两张槽指向**同一个** OpenFile64（共享游标）；dup2 的 newfd 可以是 0/1/2；
//       - **tty 对象**（FD64_TTY_PATH = "/dev/console"、"/dev/tty"）：write 直连控制台
//         （串口 + 屏幕），read 立刻返回 0（本内核没有"给用户程序的键盘输入流"，如实），
//         ioctl 认 TIOCGWINSZ/TCGETS/TCSETS（见 syscall64）；
//       - fork：整张表**逐槽共享**（引用计数 +1），父子共享偏移；
//       - execve：默认保留所有 fd，**除了**打了 FD_CLOEXEC 的（★ 本批真实现：F_SETFD/O_CLOEXEC
//         置位 -> execve 成功后由 fd64_cloexec_close_current64 关掉；Linux 语义）；
//       - close：引用计数 -1，归零才真正释放对象。
//   * **O_APPEND(0x400)** 真实现：每次 write 都先定位到文件末尾（写后游标 = 末尾）。
//   * **pipe(22)** 真实现：64 字节环形缓冲 + 两个 fd（读端/写端）。★ 本批：**默认阻塞**
//     （POSIX 语义）—— 读空且写端还开着 -> 睡等（task_sleep64 -> task_yield64，不忙等，有界
//     FD64_PIPE_WAIT_MS）；写满 -> 睡等到能全写完。`fcntl(72) F_SETFL O_NONBLOCK(0x800)`
//     切回**非阻塞**（读空 -> -EAGAIN、写满 -> 短写/无空间 -> -EAGAIN）。写端全关 -> read 返回 0
//     （EOF）；读端全关后 write -> -EPIPE（**不投递 SIGPIPE**，见下面的边界段）。fork 后父子各持一端即可通信。
//   * 底层只有 vfs64（VimtuFS2）：路径形如 "/dir/sub/name"（也接受 "name" = 从根开始），
//     大小写敏感、**支持多级路径**（v3 起；'.'/'..' 交给 vfs64 解析）、单文件 <= **8 MiB**
//     （FD64_FILE_MAX = VFS64_MAX_FILE_BYTES；v2 旧卷仍是 67584 B，由 vfs64 按卷布局把关），
//     没有权限、不能删非空目录。
//   * ★ 批次 M：读/写都走 vfs64 的**按偏移分块**原语（fs64_read_range64 / fs64_write_at64），
//     **不再有 8MiB 级别的全局读写缓冲**：`read` 直接读进调用方的缓冲；`write` 只改被覆盖的块
//     （保留原内容、缺块按需分配、seek 过末尾的洞补零）。所以"写一个字节"不再需要把整个文件过一遍内存，
//     8 MiB 的文件也能用 64KB 的小缓冲分块读写（推荐每次 ≤ VFS64_READ_CHUNK_BYTES）。
//   * 偏移/长度：对外都是 **64 位**（fd64_lseek64 收 int64_t）。内部按单文件上限（8 MiB < 4GiB）
//     用 32 位保存，**超出上限一律 -EINVAL/-EFBIG，绝不回绕**。
//   * 写：vfs64_write_at64 是"部分写"，写到上限/空间不足时**先失败**（不会写一半）；
//     每次写后游标 = 写完的位置；O_APPEND 每次先定位到末尾（以盘上的当前大小为准）。
//   * 目录句柄：fd64_opendir64 + fd64_readdir64（线性枚举，第一次重列目录后缓存 16 条）。
//
// 边界（如实写在文档里，别把没做的说成做了）：
//   * 没有文件权限/属主；fcntl 只做 F_GETFL/F_SETFL/F_GETFD/F_SETFD（没有 F_DUPFD；F_SETFD 只认 FD_CLOEXEC）；
//   * select/poll/epoll **已实现**（v0.7.1 就绪查询 + v0.7.3 epoll_create1/epoll_ctl/epoll_wait，
//     边界见 fd64.cpp:1581 起：epoll handle 不进 fd 表、不能再塞进 poll/select）；仍没有文件的 mmap、
//     没有硬链接/符号链接；
//   * pipe 容量固定 64 B，最多 8 条同时在用；等待**有界**（超时 -> 读 -EAGAIN / 写返回已写字节或
//     -EAGAIN，绝不无限挂死）；没有 select/poll、**不投递 SIGPIPE**（读端全关的 write 只回 -EPIPE）；
//   * 单文件上限 8 MiB（v2 卷 67584 B）：单次 read/write 的长度受调用方缓冲限制（推荐 ≤64KB/次）；
//     没有 O_SYNC/mmap/直接 I/O；写失败（空间不足/超上限）是**部分写也没有**（先失败）。
//   * ★ A4-2a 的 tty 对象**没有输入流**：read(tty) 立刻返回 0（本内核没有把键盘输入交给用户程序的
//     通道 —— 终端的行编辑是内核侧对象）。想要输入的程序只能从文件/pipe 读。**不假装有输入**。
//
// 打点（自动验收 grep，格式勿改）：
//   [FD64] open path=<p> fd=<n> flags=<n>
//   [FD64] read fd=<n> n=<n>
//   [FD64] write fd=<n> n=<n> total=<n>
//   [FD64] close fd=<n> refs=<n>
//   [FD64] pipe read n=<n> data=<s>
//   [FD64] dup old=<n> new=<n> refs=<n> path=<p>        （dup/dup2 共享对象；new <= 2 = 换标准流）
//   [FD64] tty open fd=<n> path=/dev/console            （最小控制台 tty 对象）
//   [FD64] pipe wait pid=<p> fd=<n> why=empty|full ticks=<t> writers=<n> readers=<n>
//        （发生阻塞等待时一行；ticks = 等待 tick 数；writers/readers = 等待那一刻两端的引用计数）
//   [FD64] fcntl fd=<n> setfl=0x<hex> ok=<0|1>          （F_GETFL/F_SETFL；ok=0 = -EINVAL/无效 fd）
//   [FD64] selftest PASS / [FD64] selftest FAIL mask=<n>
#pragma once
#include <stdint.h>
#include "proc64.h"   // 只为拿 PROC64_MAX：fd 表池容量必须**派生**自进程表容量（见下面 FD64_TABLE_MAX）。
                      // 无循环依赖：proc64.h 只前向声明 `struct FdTable64;`，从不 include 本文件。
// ★ A4-2a：**槽号 = fd 号**（0..31）。0/1/2 是标准流槽（默认空 = 由 syscall64 认的控制台语义）；
//   自动分配新 fd 时从 FD64_STDIO_MAX(3) 起，所以 0/1/2 只会被显式 dup2 占用。
#define FD64_MAX        32u          // 每张 fd 表的槽位数（= 最大 fd 号 + 1）
#define FD64_STDIO_MAX  3u           // 标准流槽数（0 = stdin / 1 = stdout / 2 = stderr）
#define FD64_TTY_PATH   "/dev/console"   // ★ 最小"控制台 tty"对象的路径（"/dev/tty" 也认）
// 为什么派生而不是写死：一张 fd 表**每进程一张**（proc64_create64 取不到表就建不了进程），
// 进程表 16 -> 128 之后写死 20 会让第 20 个进程起不来。+8 = 内核表 + 余量（早期任务 / 临时表）。
#define FD64_TABLE_MAX  (PROC64_MAX + 8u)   // fd 表池 = 每进程一张 + 内核表 + 8 张余量
#define FD64_OPEN_MAX   64u          // OpenFile64 对象池（引用计数，不按进程复制）
#define FD64_PIPE_MAX   8u           // pipe 对象池（每条 FD64_PIPE_BYTES = 4096 B 环形缓冲，静态 32 KB）
#define FD64_PIPE_BYTES 4096u        // ★ pipe 容量（POSIX PIPE_BUF = 4096 B；读/写默认**阻塞**，见文件头）
//   ★ v0.7.8：64 → 4096。旧值下 `dpkg -i` 要 25-30 s（每次 read(512) 只能拿 64 B，且每次唤醒按 tick）；
//   4096 是 Linux 的 PIPE_BUF（原子写上限），吞吐量提一个量级。
// ★ 单次阻塞等待上限（毫秒；超时 -> 读 -EAGAIN / 写返回已写字节或 -EAGAIN）。走既有 task_sleep64
//   （task_yield64 让出，不忙等）；没有调度器（安装介质内核）时退回非阻塞，如实。
//   实测口径：本内核的 ring3 程序装载（bbdrv 逐段拷贝 500KB 的 busybox.bin）单次可达数秒，
//   5 秒会误伤**正常**管线（读者先起跑时 EAGAIN）—— 30 秒仍是有界 + 可被打断（关端立即退出）。
#define FD64_PIPE_WAIT_MS 30000u
#define FD64_PATH_MAX   64u          // 路径缓冲：支持多级路径（"/apps/demo/file.txt" 这种）
#define FD64_NAME_MAX   32u          // 目录项名字缓冲（与 vfs64_ls 的 [][32] 对齐；v3 名字上限 31）

// ★ 本批（explorer 前置接口批）单变量反向对照开关 —— **只撤本批新增的三个面**（其余一行不动）：
//   1) ABI 55 op=3 info（盘符表定长记录：syscall64.cpp 的 VOL64_OP_INFO64 分支）
//   2) ABI 56 dir_page（dir64 续读通道：syscall64.cpp 的 case 56）
//   3) fd64_norm_path64 的字节白名单（接受 UTF-8 多字节 / 空格：fd64.cpp 的 #if 段）
//   1 = 在（出厂）；0 = 撤（op=3 / 56 -> -38 ENOSYS + [SYSCALL] deny；norm_path 回到旧规则）。
//   只改这一行（scratch/expif_line.py on|off）；VOL64_CHANNEL / RVIRT64_CHANNEL 不受影响。
#define EXPLORER_PREP64_CHANNEL 1
#define FD64_FILE_MAX   VFS64_MAX_FILE_BYTES   // ★ 批次 M：单文件上限 8 MiB（= VFS64_MAX_FILE_BYTES；
                                               //   v2 旧卷由 vfs64 按卷布局把关成 67584 B）
#define FD64_IO_CHUNK   4096u                  // 单次 read/write 的**推荐**分块（缓冲由调用方给；
                                               //   一次更大的长度也支持，只是调用方要装得下）

// open 标志（Linux 的一个子集；不认识的高位一律忽略）
#define FD64_O_RDONLY    0x0000u
#define FD64_O_WRONLY    0x0001u
#define FD64_O_RDWR      0x0002u
#define FD64_O_CREAT     0x0040u
#define FD64_O_TRUNC     0x0200u
#define FD64_O_APPEND    0x0400u     // ★ 批次 D：真实现（每次写定位到末尾）
#define FD64_O_DIRECTORY 0x10000u
#define FD64_O_CLOEXEC   0x080000u   // ★ 本批：真实现（execve 成功时按 FD_CLOEXEC 关这个 fd）
#define FD64_O_NONBLOCK  0x0800u     // ★ 本批：真实现（pipe 读空/写满立刻返回，不睡眠）

// seek whence（与 Linux 对齐）
#define FD64_SEEK_SET 0
#define FD64_SEEK_CUR 1
#define FD64_SEEK_END 2

// 负错误码（= -errno；与 syscall64 的 LX64_* 同一口径）
#define FD64_EBADF   9
#define FD64_ENOENT  2
#define FD64_EMFILE  24
#define FD64_EFAULT  14
#define FD64_EINVAL  22
#define FD64_EFBIG   27
#define FD64_EISDIR  21
#define FD64_ENOTDIR 20
#define FD64_ESPIPE  29
#define FD64_ENOSPC  28
// 负错误码（= -errno；与 syscall64 的 LX64_* 同一口径）
#define FD64_EPERM   1
#define FD64_EAGAIN  11
#define FD64_EPIPE   32   // ★ 本批：读端全关后的 write（**不投递 SIGPIPE**，如实）
#define FD64_EROFS   30   // ★ 只读文件系统（FAT32 卷：打开写模式一律被拒）
#define FD64_ENOSYS  38   // ★ v0.9.12：这台内核里那条通道不存在（例如安装介质内核没有 evdev 实现）
// ★ v0.9.12：**设备特判路径**（与 /dev/console 同一套做法：不查盘、不建文件，open 命中就给对应 kind）。
//   DRM = /dev/dri/card0（DRM/KMS 门面，ioctl(16) 认 kernel/drm64.h 的命令）；
//   EVDEV = /dev/input/event0（键盘）/ event1（鼠标）：read 出 struct input_event、ioctl 认
//   EVIOCGNAME/EVIOCGVERSION/EVIOCGBIT。write 一律 -EINVAL 并打一条 [FD64] deny。
//   ★ 注意：DRM/EVDEV 的 kind **号位**（6/7）与 fd64.cpp 内部的 FD64_KIND_* 同一套值；
//     fd64_slot_dev_kind64() 就是对外的查询入口（返回 0 / 6 / 7）。
#define FD64_DRM_PATH        "/dev/dri/card0"
#define FD64_EVDEV0_PATH     "/dev/input/event0"
#define FD64_EVDEV1_PATH     "/dev/input/event1"
#define FD64_KIND_DRM        6      // = kernel/drm64.h 的 DRM 门面
#define FD64_KIND_EVDEV      7      // = kernel/drm64.h 的 evdev 门面

#define FD64_EACCES  13   // ★ P4：权限不足（vfs64 的 -EACCES 透传；与 LX64_EACCES 同值）
// ★ 本批：fcntl(72) 的最小命令集（与 Linux 同值）与 F_SETFL 可接受的位。
//   F_GETFD/F_SETFD 管 **FD_CLOEXEC(1)**：位存在 **fd 表槽**里（FdTable64.cloexec）；execve **成功**
//   之后按它关 fd（Linux 语义）—— 这是 busybox ash「管道写端不该被 exec 的子进程继承」能成立的前提。
#define FD64_F_GETFD 1
#define FD64_F_SETFD 2
#define FD64_F_GETFL 3
#define FD64_F_SETFL 4
#define FD64_FD_CLOEXEC 1u
#define FD64_F_SETFL_MASK64 ((uint32_t)(FD64_O_NONBLOCK | FD64_O_APPEND))
// 路径规范化：接受 "/dir/sub/name" 与 "dir/sub/name"（相对路径 = 从根开始）；折叠连续的 '/'、
// 去掉结尾 '/'、去前导空白；".." **原样保留**（父目录语义由 vfs64 负责）；拒绝空串、'/'、控制字符、超长。
// 成功返回 0 并把规范形式（含 '/' 前缀）写进 out；失败返回负错误码。
// ★ 本批（EXPLORER_PREP64_CHANNEL）：字节白名单与 vfs64 的名字尺子（name_utf8_ok64）同一口径 ——
//   接受空格 0x20 与 UTF-8 多字节（>= 0x80）；仍拒控制字符 (<0x20) / 0x7F；只有 \t \r \n 仍是「空白终止符」。
//   名字是否真合法仍由下游 FS（vfs64 / fat64 / iso9660）说了算。★ 与 FD64_PATH_MAX 64→128 无关：
//   cap 由调用方给，本函数只按 cap 判长度（净长上限 cap-2）。
int fd64_norm_path64(const char* in, char* out, int cap);

// ==================== fd 表（每进程一张；有内核表兜底）====================
// 不透明类型：外部（proc64）只持有指针，槽位布局是 fd64.cpp 的实现细节。
struct FdTable64;

FdTable64* fd64_kernel_table64();                    // 内核/桌面（终端）用的那张表
FdTable64* fd64_current_table64();                   // 有进程上下文 = 进程表；否则内核表
FdTable64* fd64_table_alloc64();                     // 池满返回 nullptr
void       fd64_table_free64(FdTable64* t);          // 必须已 close_all
int        fd64_table_clone64(FdTable64* dst, const FdTable64* src);   // fork：逐槽引用 +1
void       fd64_table_close_all64(FdTable64* t);     // exit/destroy：逐槽 close（引用计数 -1）
uint32_t   fd64_table_used64(const FdTable64* t);    // 已占用槽位数
uint64_t   fd64_object_id64(int fd);                 // 该 fd 指向的 OpenFile64 标识（0 = 无效）

// 文件句柄（fd >= 3）。错误一律返回负 errno。
// ★ 多卷（批次 K 起统一走 fs64）：vol = **统一卷号**（0..3 = VimtuFS2 卷槽、>=4 = FAT 卷；
// -1 = 当前卷）。之后这个 fd 的读/写/stat/目录枚举都锁定在打开的卷上 —— 用户切盘不会
// 让已打开的 fd 读到另一块盘的同名文件。**只读卷（FAT32）上带写意图的打开直接
// 返回 -FD64_EROFS**（打点 [FD64] open FAILED ... ro=1），不会创建/截断任何文件。
// 默认 fd64_open64 就是 fd64_open_on64(fs64_current_vol64(), ...) 的包装。
int fd64_open_on64(int vol, const char* path, uint32_t flags);
int fd64_open64(const char* path, uint32_t flags);
int fd64_close64(int fd);
int fd64_read64(int fd, void* buf, int len);
int fd64_write64(int fd, const void* buf, int len);
int fd64_lseek64(int fd, int64_t off, int whence);
int fd64_stat64(int fd, uint32_t* type_out, uint32_t* size_out);
int fd64_fsync64(int fd);
// ★ v0.9.26：ftruncate(77) 的底座 —— 按 fd 对应路径截断/加长（不改文件游标，但刷新 of->size）。
//   目录 -> -EISDIR；管道 -> -ESPIPE；只读打开的 fd -> -EBADF；只读卷 -> -EROFS；
//   空间不足/超上限 -> -ENOSPC / -EFBIG（与 write 同一套口径）。
int fd64_truncate64(int fd, uint32_t len);
// dup：newfd >= 0 时占用该槽（**含 0/1/2 = 换标准流**）；newfd < 0 时自动分配一个新槽（>= 3）。
// 返回新 fd 或负错误码（-EBADF：oldfd 无效 / newfd 越界 0..31）。
// ★ Linux 语义：新旧 fd 指向**同一个 OpenFile64**（共享偏移/目录游标），引用计数 +1。
int fd64_dup64(int oldfd, int newfd);

// ★ P4：fd -> (统一卷号, 规范化路径)。fchmod/fchown 用（内核没有 inode 句柄可直接改，按路径改）。
// 返回 0 = 已填入；-FD64_EBADF = fd 无效；-FD64_EINVAL = 缓冲太小。
int fd64_where64(int fd, int* out_vol, char* path_out, int cap);

// ★ 本批：fcntl(72) 的最小真实现（Linux 号段）：
//   FD64_F_GETFL(3) -> 当前 flags（>= 0）；FD64_F_SETFL(4) -> 改 flags（只认 FD64_F_SETFL_MASK64）。
//   FD64_F_GETFD(1) -> FD_CLOEXEC 位（0/1）；FD64_F_SETFD(2) -> 设置/清除该位（只认 FD64_FD_CLOEXEC）。
// 错误：-FD64_EBADF（fd 无效）；-FD64_EINVAL（未知 cmd / 未知 flag）。
// 状态归属（与 Linux 一致）：flags 在 OpenFile64（打开文件描述，dup/fork 共享）；FD_CLOEXEC 在
//   fd 表的槽位里（dup/dup2 到新槽会清掉、fork 带过去、execve 成功后才生效）。
// 打点：[FD64] fcntl fd=<n> setfl=0x<hex> ok=<0|1>
int fd64_fcntl64(int fd, int cmd, uint64_t arg);
// ★ 本批：execve **成功之后**由 syscall64 调用：关掉当前表里所有 FD_CLOEXEC 的 fd。
// 返回关掉的个数（0 = 没有被标记的 fd）。见 syscall64.cpp 的 lx64_execve64。
int fd64_cloexec_close_current64();

// ==================== pipe（64 B 环形缓冲；★ 本批：读/写默认阻塞）====================
// 成功返回 0 并填入读端/写端两个 fd；失败返回负错误码（-EMFILE 池/fd 槽满）。
// 语义见文件头：默认阻塞（有界等待，task_sleep64 让出）、F_SETFL O_NONBLOCK 切非阻塞、
// 写端全关 -> read 0（EOF）、读端全关 -> write -EPIPE（不投递 SIGPIPE）。
int fd64_pipe64(int* fd_r, int* fd_w);
// 从**当前表**把 srcfd 的对象绑到**另一张表** dst 的 newfd 槽（内核启动外部进程时把 fd 交给子进程用：
// 先在本表 open，再 dup 进子进程的表，然后 close 本表那份）。返回 newfd 或负错误码。
int fd64_dup_into64(FdTable64* dst, int srcfd, int newfd);

// ==================== 标准流槽（A4-2a）====================
// 1 = 当前表的槽 fd（0..31）绑着真实对象（则这个 fd 必须走本层，而不是 syscall64 的控制台语义）。
// ★ v0.7.1（P2）：fd 就绪查询 —— poll/select/epoll 的唯一基础原语。
//   返回位掩码：FD64_READY_IN / _OUT / _HUP；0 = 都没就绪；-1 = 坏 fd（Linux 的 POLLNVAL）。
//   pipe 读端就绪 = 有字节 或 写端全关；写端就绪 = 还有空间 或 读端全关。
//   文件/目录/tty 一律视为可读写（VFS 是同步的，不会阻塞）。
#define FD64_READY_IN   1
#define FD64_READY_OUT  2
#define FD64_READY_HUP  4
int fd64_ready64(int fd);

// ★ v0.7.3（P2 第二批）：epoll —— Linux 的 epoll_create1/ctl/wait。
//   放在 FD 层（不是 syscall 层）是为了让 VFS 自检能直接验证（syscall 层实现是 static）。
//   handle = 1000 + 实例下标（Linux 的 fd 只是句柄；它不进 fd 表，所以 poll(epfd) 会用不到，
//   如实记录为边界）。op：1=ADD 2=DEL 3=MOD。
#define FD64_EP_MAX     8
#define FD64_EP_ITEMS   16
#define FD64_EPOLL_BASE 1000
int fd64_epoll_create64(void);
int fd64_epoll_ctl64(int ep, int op, int fd, uint32_t events, uint64_t data);
// 返回就绪条数；ev_out/data_out 由调用方给（容量 max）
int fd64_epoll_wait64(int ep, uint32_t* ev_out, uint64_t* data_out, int max, uint64_t timeout_ms);
int fd64_epoll_close64(int ep);

int fd64_slot_used64(int fd);
// ★ v0.9.12：这个 fd 是不是**设备特判**对象（DRM / evdev）。
//   返回 0 = 不是（普通文件/目录/pipe/tty）；FD64_KIND_DRM(6) = /dev/dri/card0；
//   FD64_KIND_EVDEV(7) = /dev/input/event0|1。*which_out（可空）= evdev 的 which：
//   0 = event0（键盘）/ 1 = event1（鼠标）；DRM 与非 evdev 一律写 0。
//   给 syscall64 的 ioctl(16) / read 分派用（fd 类型 -> drm64_ioctl64 / evdev64_ioctl64）。
int fd64_slot_dev_kind64(int fd, int* which_out);
// 1 = 当前表的槽 fd 绑的是"控制台 tty"对象（ioctl 认 TIOCGWINSZ/TCGETS/TCSETS）。
int fd64_slot_is_tty64(int fd);

// ★ v0.9.39：socket 别名（每进程每槽）。为什么要它：busybox 的 `ping` 是
//   `enum { pingsock = 0 }` + `xmove_fd(sock, pingsock)` —— 它把 raw socket **挪到 fd 0** 再用。
//   而本内核的 socket handle 不进 fd 表（= SOCK64_FD_BASE + idx），所以这里给每个槽
//   留一个“这个 fd 其实是哪个 socket”的别名：dup2 建立 / close 清除 / fork 随表复制。
//   如实边界：**不做引用计数** —— 同一 socket 若被挪进多个槽，任一槽 close 都会关掉它。
int  fd64_sock_alias_set64(int fd, int handle);      // 0 = 成功；-FD64_EBADF = fd 越界
int  fd64_sock_alias_get64(int fd);                  // >= 0 = socket handle；-1 = 没有
void fd64_sock_alias_clear64(int fd);
// 这个 socket handle 有没有被挪进某个槽（有则返回槽号，否则 -1）。
// ★ xmove_fd(dup2 + close 原 handle) 的语义要靠它：原号码可以被放掉，socket 不能死。
int  fd64_sock_alias_find64(int handle);
// 把 fd 的"是谁"写成一行串口证据（仅当槽已绑对象；用于 dup2 重定向的证据链）。
void fd64_log_slot64(int fd, const char* tag);

// 目录句柄
int fd64_opendir64(const char* path);
// 返回 1 = 下一条（name_out 已 NUL 结尾）、0 = 枚举结束、<0 = -errno。type_out/size_out 可空。
// ★ A4-2a 修正：**大小为 0 的条目**要按**父目录**（本句柄打开的路径）拼路径再 stat，
// 老代码拼的是相对卷根的 "/<name>"，于是子目录里的子目录被误判成普通文件（ls 显示 "sub 0 bytes"）。
int fd64_readdir64(int fd, char* name_out, int name_cap, uint32_t* type_out, uint32_t* size_out);

// FD 语义演示（终端 `fdtest` 命令）：独立游标 / dup 共享游标 / O_APPEND / pipe 环回。
// 打点前缀 [FD64] demo ...；返回 0 = 全过，非 0 = 失败位掩码。不碰任何已有文件：
// 只用 /fdtest.a、/fdtest.b（跑完删掉）。
int fd64_demo64();

// 自检（路径规范化 + fd 表分配/释放 + dup 共享对象 + 已挂载时的目录句柄）。0 = 全过。
// 内部打印 [FD64] selftest PASS / FAIL mask=<n> 与实测行 [FD64] selftest table=... vfs=...
int fd64_selftest64();

// 串口打点：当前 fd 表占用 + 每槽 path/off/size + 对象引用计数（验收/诊断用）。
void fd64_dump64();
