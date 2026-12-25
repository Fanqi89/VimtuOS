/* sh64.h - ★ A4-1：ring3 shell 与内核终端之间的**共享邮箱** ABI（用户侧这一份）
 *
 * 为什么需要它（数据流的唯一定义点，内核侧同一份在 kernel/terminal64.cpp 的
 * "A4-1: ring3 shell" 段，**改一处必须同步另一处**）：
 *   终端窗口的按键 -> 内核 terminal64 的 term_key -> 邮箱 in 环 -> shell 的 stdin；
 *   shell 的 stdout -> 邮箱 out 环 -> 内核 term_tick 抽干 -> 终端窗口 + 串口。
 *
 * 内存从哪来：内核在 `shell` 命令里 page_alloc_64() 拿一页物理页，把它按 U|W 映射进
 * **这个 shell 进程**的地址空间，固定 VA = SH64_MAIL_VA64。shell 侧只是按这个固定 VA 直接读写
 * （不需要任何系统调用）。
 *
 * 环语义（单生产者/单消费者，单核，无锁）：
 *   in  ：内核写 in_w、shell 读 in_r；空 = in_r == in_w；满 = (w + 1) % CAP == r
 *   out ：shell 写 out_w、内核读 out_r；同上
 *   magic：shell 把整页清零后写 SH64_MAGIC 表示"就绪"；内核只在这个值对时才动环。
 *
 * ★ 邮箱 VA 为什么在**用户窗口**（4GiB+384KiB）而不是 A1 的 FB 区（5GiB）：
 *   内核的 user64_range_ok64() 只认 1MiB 用户窗口（usermode64.cpp:500），而 shell 用
 *   `read(3, VA, 1)` 探"邮箱在不在"这一招**必须**落在窗口里才行 —— 落在 5GiB 上 probe 一定
 *   返回 -EFAULT（哪怕页真映射着），直接读未映射页又是 ring3 #PF（= 内核 PANIC）。
 *   4GiB+384KiB 在窗口内的空闲缝里（ELF 装载区 / 用户栈 / brk / mmap 都不碰它）。
 * ★ 这一页在**进程自己的用户区**里，所以随进程回收一起 page_free（内核侧不再释放一次）。
 */
#include <stddef.h>    /* offsetof（下面的布局自检用） */
#include <stdint.h>

#ifndef VIMTU64_SH64_H
#define VIMTU64_SH64_H

#define SH64_MAIL_VA64   0x0000000100060000ULL   /* 4GiB + 384KiB（用户窗口内的空闲缝，见上面的说明） */
#define SH64_MAGIC       0x53483634u             /* 'SH64'：shell 写完 = 邮箱就绪 */
#define SH64_IN_CAP      512                     /* in 环（内核 -> shell）字节数 */
#define SH64_OUT_CAP     2048                    /* out 环（shell -> 内核）字节数 */

/* 行首控制字节（只有**行首**才有意义；正文里的同值字节是普通数据）：
 *   0x01 = shell -> 内核的**服务请求**（如 "LS <path>"）
 *   0x02 = 内核 -> shell 的**服务应答**行（如 "D <name>" / "F <size> <name>" / "E <n>"） */

#define SH64_REQ_LS      0x01
#define SH64_RSP_LS      0x02

/* 服务应答的三种行（去掉行首的 0x02 之后的内容）：
 *   "D <name>"            子目录
 *   "F <size> <name>"     普通文件 + 字节数
 *   "E <n>"               结束：n = 0 正常；n != 0 = 失败（1 = 打不开/不是目录） */
#define SH64_LS_DIR      'D'
#define SH64_LS_FILE     'F'
#define SH64_LS_END      'E'

struct Sh64Mail {
    volatile uint32_t magic;      /* +0    见上 */
    volatile uint32_t in_w;       /* +4    内核写 */
    volatile uint32_t in_r;       /* +8    shell 读 */
    volatile uint32_t out_w;      /* +12   shell 写 */
    volatile uint32_t out_r;      /* +16   内核读 */
    volatile uint32_t pad[3];     /* +20..+31 保留（结构体布局固定，别改顺序）；pad[0] = 会话 caps 字（第四十二批：bit0 = SH64_CAP_STDIN_FIFO） */
    char inb[SH64_IN_CAP];        /* +32   in 环 */
    char outb[SH64_OUT_CAP];      /* +544  out 环 */
};
/* 布局自检（用户侧编译期断言；内核侧的 static_assert 在 terminal64.cpp） */
typedef char sh64_layout_in_ok[(offsetof(struct Sh64Mail, inb) == 32) ? 1 : -1];
typedef char sh64_layout_out_ok[(offsetof(struct Sh64Mail, outb) == 544) ? 1 : -1];
typedef char sh64_layout_size_ok[(sizeof(struct Sh64Mail) <= 4096) ? 1 : -1];

/* ★ 第三十九批（终端前置接口第一刀）：ring-3 shell 的 `ls` 走哪条路 —— 单变量反向对照开关
 *   1 = 自有 ABI 50/51/52（dir_open / dir_read / dir_close）**自助枚举**（出厂；shell 不再向内核
 *       邮箱发 `LS <path>` 请求，内核侧 kernel/terminal64.cpp 的 sh64_serve64 保留共存期为兜底）
 *   0 = 旧路：邮箱代列 RPC（0x01 LS -> 内核 fd64 目录原语 -> 0x02 应答行）
 *   scratch/shs_line.py abi|rpc 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh。 */
#define SH64LS_ABI64 1

/* ★ 第四十批（终端前置接口第二刀）：shell 的 **stdin** 走哪条路 —— 单变量反向对照开关
 *   1 = 通用 fd 0（/dev/tty；内核把 shell 会话的邮箱 in 环当这个前端的输入队列；串口见证
 *       `[SH64] stdin fd0 pid=<p> bytes=<n>` 首读一行 + 退出时 `[SH64] stdin fd0 total=<n>`）
 *   0 = 旧路：直接读邮箱 in 环（mb_in_get / pump_mailbox）
 *   scratch/shin_line.py fd0|mb 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh。
 *   ★ 与第三十九批开关的关系：rpc 反向态（SH64LS_ABI64=0）下 in 环还要承载 0x02 应答行，
 *     所以 stdin 外置只在 ABI 态生效 -> 用派生宏 SH64IN_USE_FD0_64（编译期常量，死路被折叠）。 */
#define SH64IN_FD0_64 1
#define SH64IN_USE_FD0_64 (SH64IN_FD0_64 && SH64LS_ABI64)

/* ★ 第四十一批（终端前置接口第三刀）：shell 的 **stdout** 走哪条路 —— 单变量反向对照开关
 *   1 = 通用 fd 1（/dev/tty；内核前端口 term64_shell_out64 直接把字节画进本会话终端窗口 + 串口；
 *       串口见证 `[SH64] stdout fd1 pid=<p> bytes=<n>` 首写一行 + 退出 `[SH64] stdout fd1 total=<n>`）
 *   0 = 旧路：壳自己写邮箱 out 环（mb_out_bytes / mb_wait_drain），内核 sh64_poll64 每 tick 抽干
 *   scratch/shout_line.py fd1|mb 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh。
 *   ★ 与 39 批开关的关系：rpc 反向态（SH64LS_ABI64=0）下 out 环还要承载 0x01 LS 请求行（rpc_send_ls 直写
 *     邮箱），所以 stdout 外置只在 ABI 态生效 -> 派生宏 SH64OUT_USE_FD1_64（编译期常量，死路被折叠）。 */
#define SH64OUT_FD1_64 1
#define SH64OUT_USE_FD1_64 (SH64OUT_FD1_64 && SH64LS_ABI64)


/* ★ 第四十二批（终端前置接口第四刀）：shell 的 stdin 字节直取内核会话 FIFO —— 单变量反向对照开关
 *   1 = 在 mb_init() 里把会话控制字 Sh64Mail.pad[0] 的 caps 位 SH64_CAP_STDIN_FIFO 置位，告诉内核：
 *       「我的 fd0 stdin 直取 2048 B 内核会话 FIFO（g_sh_pend64）—— 别再把 FIFO 搬进 512 B 私有 in 环」；
 *       内核 term64_stdin_read64 的 shell 分支按同一位选路（读 FIFO），sh64_drain64 见位即返回（in 环零流量）；
 *       串口见证 `[SH64] stdin fifo pid=<p> bytes=<n>` 首读一行 + 退出 `[SH64] stdin fifo total=<N>`
 *   0 = 旧路：内核 sh64_drain64 每 tick 把 FIFO 搬进 in 环，fd0 read 从 in 环取（`[SH64] stdin fd0` 见证）
 *   scratch/shfifo_line.py fifo|ring 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh。
 *   ★ 与 39/40 批开关的关系：只有 fd0 前端口真的启用（ABI 态 + SH64IN_FD0_64）时直取才有意义 ->
 *     派生宏 SH64IN_USE_FIFO_64（rpc / mb 反向态自动回旧路：in 环照旧承载 0x02 应答行与按键）。 */
#define SH64IN_FIFO_64 1
#define SH64IN_USE_FIFO_64 (SH64IN_FIFO_64 && SH64IN_USE_FD0_64)

/* 会话控制字 pad[0] 的 caps 位（与 kernel/terminal64.cpp 的 SH64_CAP64_STDIN_FIFO 同值；改一处必须同步另一处） */
#define SH64_CAP_STDIN_FIFO 0x1u


/* ★ 第四十三批（终端前置接口第五刀 / 收束刀）：ABI 态下 shell 不再依赖私有邮箱页 —— 单变量反向对照开关
 *   1 = 无邮箱态：main() 跳过 mb_probe()（不发 read(3) 探针）与 mb_init()（不清页、不写 magic/pad，g_mb 保持空）；
 *       内核把「shell 会话已登记（g_sh_pid64）但邮箱 magic 从未置位」认作无邮箱态：fd 0 直取会话 FIFO、
 *       fd 1 输出直通（不再要求 magic==SH64_MAGIC64）；见证 `[SH64] nomail pid=<p>` 首读一行 + 退出
 *       `[SH64] nomail total=<N>`（有界两行；`[SH64] stdin fd0` / `[SH64] stdin fifo` / `[SH64] stdout fd1` 照旧）
 *   0 = 旧路：壳 mb_probe() + mb_init()（写 magic；FIFO 直取由 pad[0] caps 位选路，第四十~四十二批原样）
 *   scratch/shnomail_line.py nomail|mail 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh。
 *   ★ 与 39/40/41/42 批开关的关系：无邮箱态只在「ls 走 ABI + stdin fd0 + stdout fd1 + 直取 FIFO」四刀全开时成立
 *     -> 派生宏 SH64NOMAIL_USE_64（rpc / mb / ring 反向态自动回旧路：该写 magic 的照写、该走 in 环的照走）。 */
#define SH64NOMAIL_64 1
#define SH64NOMAIL_USE_64 (SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64)

/* ★ 第四十九批（terminal64 本体切片 1/4：命令表 · 只读系统信息组外置到 ring-3 shell）—— 单变量反向对照开关
 *   1 = ring-3 shell 内置 12 条只读信息命令（hw/hwinfo · disp/display · lspci/pci · audio · state ·
 *       session · update · store · preload · users · syslog · dmesg）：数据源 = 第四十五~四十八批封版的
 *       /proc/vimtu/<name> 只读合成面（Linux open(2)/read(0)/close(3) -> lx64_proc_open64 合成层；零新 ABI、
 *       零新表、零写路径），输出 = 合成文件整行原样（与 `cat /proc/vimtu/<name>` 逐字节一致）；
 *       lspci/pci 逐行族走 pci0..pciN（越界行 0 字节 = 结束，同 proc<i> 空槽语义）
 *   0 = 旧路：这 15 个名字不是 ring-3 shell 内置命令（未知名照旧走 /bin 兜底 ->
 *       `run: no such program: /<name>` 如实失败）
 *   scratch/shinfo_line.py on|off 只改这一行（幂等）；改完必须重编 user/shell/build_shell.sh（纯用户态，不必重建内核）。
 *   ★ 内核 terminal64 的同名命令表一字未动（共存期兜底；既有 29 个测试文件的 `[TERM] cmd …` 判据不动）；
 *     shell 的 help 文本一字未改（sh64_test 对 help 整段逐字节断言）。 */
#define SH64INFO_64 1

#endif /* VIMTU64_SH64_H */
