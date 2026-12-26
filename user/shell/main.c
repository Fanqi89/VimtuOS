/* main.c - ★ A4-1：**Ring 3 shell**（Vimtu64；静态链接，用 user/lib 的自研最小 libc + 自有 ABI 包装）
 *
 * 这个程序从哪来（交付方式，**不内嵌内核**）：
 *   它是**系统卷里的一个文件** /bin/shell.bin（build64.sh 用 tools/make_shellvol.py 把它写进
 *   VimtuFS2 卷；内核只负责"按请求把它当 ELF 装载进用户态"）。内核镜像里一个字节的 shell
 *   代码都没有 —— 见 kernel/terminal64.cpp 的 cmd_shell / sh64_start64。
 *
 * 谁来跑它：终端窗口里敲 `shell`（别名 sh）-> 内核 proc64_create64 + proc64_start_elf64
 *   真进程 + 独立 CR3。本进程的 stdin/stdout **不是 fd 0/1**，而是"终端服务"共享邮箱
 *   （struct Sh64Mail，见 user/shell/sh64.h）—— 数据流：
 *     按键  : 终端窗口 -> term_key -> 邮箱 in 环 -> 本程序 read_line（回显也走 out 环）
 *     输出  : 本程序 out_* -> 邮箱 out 环 -> 内核 term_tick 抽干 -> 终端窗口 + 串口
 *     服务  : 本程序 rpc_send_ls -> out 环（行首 0x01）-> 内核 fd64 目录原语 ->
 *             应答行走 in 环（行首 0x02）-> 本程序 rpc_line
 *   外部命令（run）走 fork(57) + execve(59) + wait4(61) 真进程；它的 stdout 是**内核控制台**
 *   （串口 + 屏幕左上角覆盖层），不是这个窗口 —— 本轮如实边界（内核 dup2 到 0/1 是 -ENOSYS，
 *   见 abi.c 的说明），报告里列明。
 *
 * 内置命令：help echo pwd cd ls cat stat mkdir rm run exit（未知命令按外部程序试跑）
 * 重定向  ：> >> <（内置命令；外部命令的 > / < 不做 —— 同一个 dup2 边界）
 * 管道    ：|（内置命令之间；实现 = 上一段的输出捕获进内存缓冲，作为下一段的输入）
 * ★ B5：`-c "命令"`（见文件末尾的"B5 段"）——GNU make 的每条 recipe 都是 `/bin/sh -c '<recipe>'`，
 *   所以本 shell 必须能当这个 sh 用：`;` / `&&` / `||` 串接、`set -e`、`$?`、`NAME=VALUE`
 *   与 `$X` / `${X}` 展开、`#` 注释、'…' 原样 / "…" 可展开。不做（如实）：命令替换 $(...)/`...`、
 *   通配符、后台 `&`、算术/条件/循环、**跨进程管道**（管道仍只在内置命令之间成立）。
 * 不做（如实）：'~' 展开（没有 home 查询的口子）、转义 `\`、通配符、后台任务。
 */
#include <stddef.h>
#include <stdint.h>

#include "abi.h"
#include "sh64.h"
#include "../../kernel/termcmd2.h"   /* ★ 第五十批（2/4）：与内核共用的单变量开关（1 = ring-3 接管 + 内核同名分支退役 / 0 = 整批回退） */

/* ==================== 常量 ==================== */
#define SH_LINE_MAX   128     /* 命令行缓冲（内核把整行按键灌进 in 环，这里只按行收） */
#define SH_PATH_MAX   128     /* 与内核 VFS64_PATH_MAX 一致 */
#define SH_CAP_MAX    2048    /* 管道/`<` 每一步的捕获缓冲（三块各 2KB：装载窗口 64KiB 内要留余量） */
#define SH_PEND_MAX   256     /* 按键挂起队列（内核 in 环满时会丢键，这里也做一次上界） */
#define SH_ARGV_MAX   12
#define SH_STAGES_MAX 4

/* Linux 的 open 标志（与 user/lib/fcntl.h、kernel/fd64.h 的取值一致） */
#define SH_O_RDONLY 00000000
#define SH_O_WRONLY 00000001
#define SH_O_CREAT  00000100
#define SH_O_TRUNC  00001000
#define SH_O_APPEND 00002000

/* ==================== 状态 ==================== */
static struct Sh64Mail* g_mb;                 /* 共享邮箱（固定 VA，见 sh64.h） */
/* shell 自己的 cwd：内核没有 chdir(80)（syscall64.cpp 的表里没有这个号），所以相对路径
 * 由本程序解析成绝对路径 —— 这是"cd 生效"的**唯一**实现点，如实写在报告里。 */
static char g_cwd[SH_PATH_MAX] = "/";

/* 输出汇（一次 run_stage 期间唯一）：
 *   g_cap != 0    -> 捕获进内存（管道的前几段）
 *   g_out_fd >= 0 -> 写这个文件 fd（`>` / `>>`）
 *   g_nomb != 0   -> ★ B5：没有终端邮箱（`-c` 模式）-> 直接写 fd 1
 *   否则          -> 邮箱（-> 终端窗口 + 串口） */
static char* g_cap;
static int   g_cap_len;
static int   g_cap_ovf;
static int   g_out_fd = -1;
static int   g_nomb;                            /* ★ B5：1 = 本进程没有信箱（-c），输出走 fd 1 */

/* 输入汇（`<` 文件 或 上一段捕获；只有 cat 会消费） */
static const char* g_in;
static int         g_in_len;

/* 按键挂起队列 + 服务应答行收集 */
static char g_pend[SH_PEND_MAX];
static int  g_pend_n;
static int  g_ctrl;                            /* 1 = 正在收一行 0x02 开头的服务应答 */
static char g_ctrl_buf[192];
static int  g_ctrl_n;
static int  g_rpc_state;                       /* 0 = 空闲、1 = 等应答、2 = 已完成 */
static int  g_rpc_err;                         /* 应答 "E <n>" 里的 n */

/* 捕获缓冲（两个交替：当前段写 A 时，输入来自 B，绝不重叠） */
static char g_cap_a[SH_CAP_MAX];
static char g_cap_b[SH_CAP_MAX];
static char g_in_slot[SH_CAP_MAX];
static char* g_cur_slot = g_cap_a;             /* exec_line 每段之前设置 */

/* ==================== 邮箱（共享页）==================== */
static int  mb_wait_drain(void);
static int  mb_out_bytes(const char* p, int n);
static void rpc_line(const char* s, int n);

#if !SH64NOMAIL_USE_64
/* 探测邮箱在不在：read(3, 邮箱VA, 1) —— 内核 read 先做 user64_range_ok64（未映射 -> -EFAULT），
 * 再走 fd 层（fd 3 不存在 -> -EBADF）。所以：
 *   -14（EFAULT）= 没映射 = **不是从终端服务启动的**（例如手工 elfrun /bin/shell.bin）
 *   其它值       = 映射好了
 * 价值：没有邮箱时**不崩**（不撞 #PF），而是给一句清楚的话然后退出。 */
static int mb_probe(void) {
    const long r = sh_read(3, (void*)(uintptr_t)SH64_MAIL_VA64, 1);
    return (r == -14) ? 0 : 1;
}

static void mb_init(void) {
    char* p = (char*)(uintptr_t)SH64_MAIL_VA64;
    for (unsigned i = 0; i < 4096u; i++) p[i] = 0;       /* 整页清零（内核只保证"物理页已映射"）*/
    g_mb = (struct Sh64Mail*)(uintptr_t)SH64_MAIL_VA64;
    g_mb->in_w = 0; g_mb->in_r = 0; g_mb->out_w = 0; g_mb->out_r = 0;
#if SH64IN_USE_FIFO_64
    g_mb->pad[0] = SH64_CAP_STDIN_FIFO;                  /* ★ 第四十二批：fd0 stdin 直取内核会话 FIFO（内核别再搬 in 环） */
#endif
    g_mb->magic = SH64_MAGIC;                            /* 最后一笔：宣布"就绪" */
}
#endif /* !SH64NOMAIL_USE_64 */

/* 等内核把 out 环抽空：最多 ~3 秒（250Hz tick -> 750 tick） */
static int mb_wait_drain(void) {
    const unsigned long t0 = sh_ticks();
    while (g_mb->out_r == g_mb->out_w) {
        if (sh_ticks() - t0 > 750ul) return 0;
        sh_sleep_ms(2);
    }
    return 1;
}

/* out 环写 n 字节：环满就等内核抽干（有界；真的超时就丢并返回 -1，绝不假装写进去了） */
static int mb_out_bytes(const char* p, int n) {
    int sent = 0;
    while (sent < n) {
        volatile struct Sh64Mail* m = g_mb;
        const unsigned w = m->out_w, r = m->out_r;
        unsigned space = (r + SH64_OUT_CAP - 1u - w) % SH64_OUT_CAP;   /* 留一格区分空/满 */
        if (space == 0) {
            if (!mb_wait_drain()) return -1;
            continue;
        }
        unsigned chunk = (unsigned)(n - sent);
        if (chunk > space) chunk = space;
        for (unsigned i = 0; i < chunk; i++) m->outb[(w + i) % SH64_OUT_CAP] = p[sent + (int)i];
        m->out_w = (w + chunk) % SH64_OUT_CAP;
        sent += (int)chunk;
    }
    return 0;
}

/* in 环读一字节：-1 = 暂时没有 */
static int mb_in_get(void) {
    volatile struct Sh64Mail* m = g_mb;
#if SH64NOMAIL_USE_64
    if (!m) return -1;                                   /* ★ 第四十三批（第五刀）：无邮箱态 g_mb 为空 -> 如实「没有」 */
#endif
    if (m->in_r == m->in_w) return -1;
    const int c = (unsigned char)m->inb[m->in_r];
    m->in_r = (m->in_r + 1u) % SH64_IN_CAP;
    return c;
}

/* ==================== 输出 ==================== */
static void out_bytes(const char* p, int n);
static void out_str(const char* s);
static void out_dec(long v);
static void out_hex(unsigned long v);
static void out_ch(char c);

static void out_bytes(const char* p, int n) {
    if (n <= 0) return;
    if (g_cap) {                                     /* 捕获（管道的前几段） */
        for (int i = 0; i < n; i++) {
            if (g_cap_len < SH_CAP_MAX) g_cap[g_cap_len++] = p[i];
            else { g_cap_ovf = 1; break; }
        }
        return;
    }
    if (g_out_fd >= 0) {                             /* 重定向到文件 */
        int off = 0;
        while (off < n) {
            const long w = sh_write(g_out_fd, p + off, (unsigned long)(n - off));
            if (w <= 0) return;                      /* 写失败：停止（不假装写完） */
            off += (int)w;
        }
        return;
    }
    /* ★ 第四十一批（终端前置接口第三刀）：出厂 ABI 态下 shell 的正常输出也走 fd 1
     *   （内核前端口 -> 本会话终端窗口 + 串口）；反向态（SH64OUT_USE_FD1_64=0）仍走邮箱 out 环。 */
    if (g_nomb || SH64OUT_USE_FD1_64) {              /* ★ B5：-c 模式没有邮箱 -> 写 fd 1 */
        int off = 0;
        while (off < n) {
            const long w = sh_write(1, p + off, (unsigned long)(n - off));
            if (w <= 0) return;                      /* 写失败：停止（不假装写完） */
            off += (int)w;
        }
        return;
    }
    (void)mb_out_bytes(p, n);                        /* 正常：邮箱 -> 终端窗口 */
}

static void out_str(const char* s) {
    int n = 0;
    while (s[n]) n++;
    out_bytes(s, n);
}

static void out_dec(long v) {
    char t[24];
    int n = 0;
    unsigned long u = (v < 0) ? (unsigned long)(-v) : (unsigned long)v;
    if (v < 0) out_ch('-');
    if (u == 0) t[n++] = '0';
    while (u) { t[n++] = (char)('0' + (int)(u % 10ul)); u /= 10ul; }
    while (n > 0) out_ch(t[--n]);
}

static void out_hex(unsigned long v) {
    static const char H[] = "0123456789abcdef";
    char t[17];
    int n = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = H[v & 0xful]; v >>= 4; }
    while (n > 0) out_ch(t[--n]);
}

static void out_ch(char c) { out_bytes(&c, 1); }

/* ==================== 输入泵 ==================== */
static int pump_mailbox(void) {
    int got = 0;
    for (;;) {
        const int c = mb_in_get();
        if (c < 0) break;
        got = 1;
        if (g_ctrl) {                                /* 收一行服务应答（0x02 开头，到 '\n'） */
            if (c == '\n') { g_ctrl = 0; rpc_line(g_ctrl_buf, g_ctrl_n); g_ctrl_n = 0; }
            else if (g_ctrl_n < (int)sizeof(g_ctrl_buf) - 1) g_ctrl_buf[g_ctrl_n++] = (char)c;
            continue;
        }
        if (c == SH64_RSP_LS && g_rpc_state == 1) { g_ctrl = 1; g_ctrl_n = 0; continue; }
        if (g_pend_n < (int)sizeof(g_pend)) g_pend[g_pend_n++] = (char)c;   /* 普通按键 */
    }
    return got;
}


static int pend_get(void) {
    for (;;) {
        if (g_pend_n > 0) {
            const int c = (unsigned char)g_pend[0];
            for (int i = 1; i < g_pend_n; i++) g_pend[i - 1] = g_pend[i];
            g_pend_n--;
            return c;
        }
#if SH64IN_USE_FD0_64
        /* ★ 第四十批（终端前置接口第二刀）：stdin 走通用 fd 0（/dev/tty 前端口）。
         *   内核 cmd_shell 已把 /dev/tty 绑到本进程 fd 0；read(0) 阻塞到有键（fd64 TTY read
         *   -> term64_stdin_read64 的 shell 分支读邮箱 in 环）。一次一字节：与旧路 mb_in_get 同粒度，
         *   回显/退格/控制字节的过滤仍全在本函数上方的 read_line 里（一字不改）。
         *   fd 0 不可用（r < 0，理论上不该发生）时**如实退回邮箱读**，绝不假装没输入。 */
        {
            unsigned char c0 = 0;
            const long r = sh_read(0, &c0, 1);
            if (r == 1) return (int)c0;
            if (r < 0) { if (!pump_mailbox()) sh_sleep_ms(3); }
            else sh_sleep_ms(3);
            continue;
        }
#else
        if (!pump_mailbox()) sh_sleep_ms(3);
#endif
    }
}

/* ==================== 服务：目录列表（内核没有 getdents(217)，见报告）==================== */
static int rpc_wait(unsigned timeout_ms) {
    const unsigned long t0 = sh_ticks();
    while (g_rpc_state == 1) {
        if (!pump_mailbox()) sh_sleep_ms(2);
        if ((sh_ticks() - t0) * 4ul > timeout_ms) { g_rpc_state = 0; g_rpc_err = 9; break; }
    }
    return g_rpc_err;
}

/* 发一条服务请求（**直接进邮箱**，不经过输出汇：重定向时输出进文件，请求仍走服务） */
static void rpc_send_ls(const char* path) {
    char req[192];
    int n = 0;
    req[n++] = (char)SH64_REQ_LS;
    req[n++] = 'L';
    req[n++] = 'S';
    req[n++] = ' ';
    for (int i = 0; path[i] && n < (int)sizeof(req) - 2; i++) req[n++] = path[i];
    req[n++] = '\n';
    (void)mb_out_bytes(req, n);
}

/* 应答行（行首的 0x02 已在泵里吃掉）：'D <name>' / 'F <size> <name>' / 'E <n>' */
static void rpc_line(const char* s, int n) {
    if (g_rpc_state != 1 || n < 1) return;
    if (s[0] == SH64_LS_END) {
        int v = 0, i = 1;
        while (i < n && s[i] == ' ') i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i] - '0'); i++; }
        g_rpc_err = v;
        g_rpc_state = 2;
        return;
    }
    /* 条目：直接打印（'D <name>' -> "name/"；'F <size> <name>' -> "name  N bytes"）。
     * ★ 已知边界（内核侧既有缺陷，fd64.cpp 本轮不许改，已写进报告）：fd64_readdir64 对
     *   "大小 0"的条目用 "斜杠+名字"（相对卷根，而不是相对被列目录）去 stat 判类型 —— 所以
     *   子目录里的子目录会被报成 FILE（显示成 "sub  0 bytes" 而不是 "sub/"）。根目录不受影响。*/
    if (s[0] == SH64_LS_DIR && n > 2) {              /* "D <name>" */
        out_str("  ");
        out_bytes(s + 2, n - 2);
        out_str("/\n");
        return;
    }
    if (s[0] == SH64_LS_FILE && n > 2) {             /* "F <size> <name>" */
        int i = 1;
        long sz = 0;
        while (i < n && s[i] == ' ') i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') { sz = sz * 10 + (s[i] - '0'); i++; }
        while (i < n && s[i] == ' ') i++;
        out_str("  ");
        out_bytes(s + i, n - i);
        out_str("  ");
        out_dec(sz);
        out_str(" bytes\n");
    }
}

/* ==================== 路径解析 ====================
 * 支持：绝对/相对、'.'、'..'（根的 .. 还是根）、连续 '/'、结尾 '/'（忽略）。
 * 不支持（如实）：'~'（内核没有给 ring3 的 home 查询口子）、符号链接（文件系统没有）。 */
static int path_resolve(const char* in, char* out, int cap) {
    const char* segs[24];
    int seg_len[24];
    int nseg = 0;
    if (!in || !in[0]) return -1;

    int i = 0;
    if (in[0] != '/') {                              /* 相对：从 cwd 起步 */
        if (g_cwd[0] != '/') return -1;
        for (;;) {
            while (g_cwd[i] == '/') i++;
            if (!g_cwd[i]) break;
            const int s0 = i;
            while (g_cwd[i] && g_cwd[i] != '/') i++;
            if (nseg < 24) { segs[nseg] = g_cwd + s0; seg_len[nseg] = i - s0; nseg++; }
        }
        i = 0;
    }
    if (in[0] == '~') return -1;
    while (in[i]) {
        while (in[i] == '/') i++;
        if (!in[i]) break;
        const int s0 = i;
        while (in[i] && in[i] != '/') i++;
        const int len = i - s0;
        if (len == 1 && in[s0] == '.') continue;
        if (len == 2 && in[s0] == '.' && in[s0 + 1] == '.') {
            if (nseg > 0) nseg--;
            continue;
        }
        if (len > 31) return -1;                     /* VimtuFS2 单段名字上限 31 */
        for (int k = 0; k < len; k++) {
            const unsigned char ch = (unsigned char)in[s0 + k];
            if (ch < 0x21 || ch > 0x7E) return -1;
        }
        if (nseg >= 24) return -1;                   /* 层数上界（内核 VFS64_PATH_DEPTH_MAX=16） */
        segs[nseg] = in + s0;
        seg_len[nseg] = len;
        nseg++;
    }

    int o = 0;
    if (nseg == 0) {
        if (cap < 2) return -1;
        out[o++] = '/';
    } else {
        for (int k = 0; k < nseg; k++) {
            if (o >= cap - 1) return -1;
            out[o++] = '/';
            for (int m = 0; m < seg_len[k]; m++) {
                if (o >= cap - 1) return -1;
                out[o++] = segs[k][m];
            }
        }
    }
    out[o] = 0;
    return 0;
}

/* ==================== 内置命令 ==================== */
static int bi_help(int argc, char** argv);
static int bi_echo(int argc, char** argv);
static int bi_pwd(int argc, char** argv);
static int bi_cd(int argc, char** argv);
static int bi_ls(int argc, char** argv);
static int bi_cat(int argc, char** argv);
static int bi_stat(int argc, char** argv);
static int bi_mkdir(int argc, char** argv);
static int bi_rm(int argc, char** argv);
#if SH64INFO_64
static int bi_info(int argc, char** argv);
#endif
#if TERM_CMD2_64
static int bi_text(int argc, char** argv);
#endif
static int run_external(int argc, char** argv);

/* ★ 第三十九批（终端前置接口第一刀）：ls 的内核侧**自有 ABI 50/51/52** 自助实现
 *   —— 契约唯一说明：kernel/syscall64.h 的"目录枚举 ABI（50/51/52）"段。
 *   50 dir_open(path) -> fd(>=3) | -errno；51 dir_read(fd, out, cap) -> 写入字节数 | 0(EOF) | -errno；
 *   52 dir_close(fd) -> 0 | -errno。记录（缓冲里连续排布，与内核逐字节同构）：
 *     {u16 name_len; u8 kind; u8 rsvd; u32 size; u32 mtime; char name[name_len + 1]}
 *     记录长度 = 12 + name_len + 1；kind = 1 普通文件 / 2 目录（0xFFFF/未知一律按文件打，不猜）。
 *   打印格式与旧路 rpc_line() **逐字节一致**：目录 "  <name>/\n"；文件 "  <name>  <十进制 size> bytes\n"。
 *   次序：ABI 51 与旧 RPC 同走 fd64_readdir64（同一条枚举次序 / 同一个 FD64_DIR_CACHE=64 上限）。
 *   ★ 附带修好：`-c` 模式（没有邮箱，g_mb==NULL）以前 ls 会空指针解引用，现在自然能跑。 */
static int bi_ls_dir64(const char* path) {
    const long fd = sh_intsys(50, (long)(uintptr_t)path, 0, 0, 0);
    if (fd < 0) return (int)(-fd);                 /* 打不开 / 不是目录：返回正 errno（与旧路 E <n> 同形） */
    static char buf[2048];
    int err = 0;
    for (;;) {
        const long n = sh_intsys(51, fd, (long)(uintptr_t)buf, (long)sizeof(buf), 0);
        if (n < 0) { err = (int)(-n); break; }
        if (n == 0) break;
        int o = 0;
        while (o + 12 <= (int)n) {
            const int nl = (int)(unsigned char)buf[o] | ((int)(unsigned char)buf[o + 1] << 8);
            const int kind = (int)(unsigned char)buf[o + 2];
            const unsigned long sz = (unsigned long)(unsigned char)buf[o + 4] |
                                     ((unsigned long)(unsigned char)buf[o + 5] << 8) |
                                     ((unsigned long)(unsigned char)buf[o + 6] << 16) |
                                     ((unsigned long)(unsigned char)buf[o + 7] << 24);
            if (o + 12 + nl + 1 > (int)n) break;
            out_str("  ");
            out_bytes(buf + o + 12, nl);
            if (kind == 2) {
                out_str("/\n");
            } else {
                out_str("  "); out_dec((long)sz); out_str(" bytes\n");
            }
            o += 12 + nl + 1;
        }
    }
    (void)sh_intsys(52, fd, 0, 0, 0);
    return err;
}

static int bi_ls(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc > 2) { out_str("ls: usage: ls [path]\n"); return 2; }
    const char* want = (argc > 1) ? argv[1] : g_cwd;
    if (path_resolve(want, path, (int)sizeof(path)) != 0) {
        out_str("ls: bad path: "); out_str(want); out_str("\n");
        return 2;
    }
    out_str(path); out_str(":\n");
    int err;
    if (SH64LS_ABI64) {
        /* ★ 第三十九批：自有 ABI 50/51/52 自助枚举（见 bi_ls_dir64 的说明）。
         *   常量分支 -> 编译器会把没走的那条路整段删掉（每个构建只有一个路在镜像里）。 */
        err = bi_ls_dir64(path);
    } else {
        g_rpc_err = 0;
        g_rpc_state = 1;
        rpc_send_ls(path);                        /* 应答行由 rpc_line 直接打印（见那里的说明） */
        err = rpc_wait(4000);                     /* 等应答（期间按键进挂起队列） */
        g_rpc_state = 0;
        if (err == 9) { out_str("ls: no reply from the terminal service\n"); return 9; }
    }
    if (err != 0) {
        out_str("ls: cannot list "); out_str(path);
        out_str(" (service err="); out_dec(err); out_str(")\n");
        return 1;
    }
    return 0;                                        /* 空目录：只打目录名（与 Linux 一致） */
}

static int bi_cat(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc == 1) {                                 /* 无参数：消费输入汇（管道或 `<`） */
        if (g_in && g_in_len > 0) { out_bytes(g_in, g_in_len); return 0; }
        out_str("cat: no input (not a pipeline stage and no '<' redirect)\n");
        return 2;
    }
    int rc = 0;
    for (int a = 1; a < argc; a++) {
        if (path_resolve(argv[a], path, (int)sizeof(path)) != 0) {
            out_str("cat: bad path: "); out_str(argv[a]); out_str("\n"); rc = 2; continue;
        }
        const int fd = sh_open(path, SH_O_RDONLY);
        if (fd < 0) { out_str("cat: cannot open "); out_str(path); out_str("\n"); rc = 1; continue; }
        char buf[512];
        for (;;) {
            const long n = sh_read(fd, buf, sizeof buf);
            if (n <= 0) break;
            out_bytes(buf, (int)n);
        }
        (void)sh_close(fd);
    }
    return rc;
}

#if TERM_CMD2_64
/* ★ 第五十批（terminal64 本体切片 2/4：命令表 · 纯用户态文件/文本组）——
 *   把内核终端命令表里「纯用户态文件/文本组」这一组在 ring-3 shell 落地（9 个名字）：
 *     ver / uname · about · tree · lang（只读）· chmod · chown / chgrp · umask
 *   数据面只用既有 ABI（零新 ABI / 零新表 / 零写路径）：
 *     Linux uname(63) / chmod(90) / chown(92) / umask(95) / stat(4)；
 *     int 0x80 37 cfg_read(op=1 lang_zh)（只读）；ABI 50/51/52（dir_open/dir_read/dir_close）；sh_ticks()。
 *   ★ 与内核共用单变量开关 kernel/termcmd2.h 的 TERM_CMD2_64（0 = 整批回退到上一批状态；
 *     内核侧同名 4 条分支 ver/uname · echo · about · tree 同批退役）。
 *   ★ 诚实边界：chown/chgrp 只收数字 uid/gid（名字要 userdb 读口 —— 缺口 #5）；非 root（euid=1000）
 *     调 chown 内核会如实返回 EPERM（与 kernel cmd_chown 同一权限口径）；clear/cls 与 lang 写不在本批
 *     （ring-3 无清屏口 / 配置写 = 缺口 #6）。 */
static int sh_t_eq(const char* a, const char* b) {
    int k = 0;
    while (a[k] && b[k] && a[k] == b[k]) k++;
    return (a[k] == 0 && b[k] == 0) ? 1 : 0;
}

/* Linux uname(63)：6 个 65 字节字段（sysname/nodename/release/version/machine/domain）到 out[390] */
static int sh_uname(char* out) {
    for (int i = 0; i < 390; i++) out[i] = 0;
    const long r = sh_sys(63, (long)(uintptr_t)out, 0, 0, 0, 0);
    return (r < 0) ? (int)(-r) : 0;
}

static int bi_ver(int argc, char** argv) {
    (void)argc; (void)argv;
    char u[390];
    const int e = sh_uname(u);
    if (e != 0) { out_str("ver: uname failed (err="); out_dec(e); out_str(")\n"); return 1; }
    out_str(u); out_ch(' '); out_str(u + 130); out_ch(' '); out_str(u + 260);
    out_str(" (VimtuOS 64-bit)\n");
    out_str("  arch: "); out_str(u + 260);
    out_str(" long mode, 4-level paging, page size 4096 bytes\n");
    out_str("  tick: 250 Hz PIT, ticks="); out_dec((long)sh_ticks());
    out_str(", uptime="); out_dec((long)(sh_ticks() / 250ul)); out_str(" sec\n");
    return 0;
}

static int bi_about(int argc, char** argv) {
    (void)argc; (void)argv;
    char u[390];
    const int e = sh_uname(u);
    if (e != 0) { out_str("about: uname failed (err="); out_dec(e); out_str(")\n"); return 1; }
    out_str("VimtuOS "); out_str(u + 130); out_str(" (VimtuOS 64-bit) - ring-3 shell about\n");
    out_str("  - 64-bit x86 kernel, long mode, hand-written GDT/IDT/PIC/PIT/RTC\n");
    out_str("  - 4-level paging (4KB pages), kernel heap + physical page pool\n");
    out_str("  - drivers: PS/2 keyboard + mouse, VBE LFB framebuffer, TrueType fonts\n");
    out_str("  - desktop shell: windows, apps, taskbar, dirty-rect flips\n");
    out_str("  - files: VimtuFS2 (vfs64) + kernel/fd64.cpp; settings in /store.a|/store.b\n");
    out_str("  - terminal64 body slice 2/4: this `about` is the ring-3 shell copy\n");
    return 0;
}

/* lang（只读）：int 0x80 37 cfg_read(op=1 lang_zh) —— 配置写（lang zh|en / set lang）是缺口 #6，仍在 kernel cmd_lang */
static int bi_lang(int argc, char** argv) {
    (void)argc; (void)argv;
    const long r = sh_intsys(37, 1, 0, 0, 0);
    if (r < 0) { out_str("lang: cfg_read(lang_zh) failed (err="); out_dec(-r); out_str(")\n"); return 1; }
    if (r) out_str("lang=zh (gui64_lang_zh=1)\n");
    else   out_str("lang=en (gui64_lang_zh=0)\n");
    return 0;
}

static void sh_tree_indent(int depth) {
    for (int i = 0; i < depth; i++) out_str("  ");
}

/* tree：ABI 50/51/52 逐层枚举（记录布局与 bi_ls_dir64 同一份契约）；depth<=4；逐层缓冲用栈局部（256 B 足够） */
static int sh_tree_walk(const char* path, int depth, int* count) {
    char dbuf[1024];                 /* 栈局部（深度<=5，栈 252 KiB）：不用 5x1024 静态数组（64 KiB 装载窗口吃紧） */
    char cpath[SH_PATH_MAX];
    if (depth > 4) return 0;
    const long fd = sh_intsys(50, (long)(uintptr_t)path, 0, 0, 0);
    if (fd < 0) { out_str("tree: cannot open "); out_str(path); out_str("\n"); return 1; }
    char* buf = dbuf;
    int rc = 0;
    for (;;) {
        const long n = sh_intsys(51, fd, (long)(uintptr_t)buf, (long)sizeof(dbuf), 0);
        if (n < 0) { rc = (int)(-n); break; }
        if (n == 0) break;
        int o = 0;
        while (o + 12 <= (int)n) {
            const int nl = (int)(unsigned char)buf[o] | ((int)(unsigned char)buf[o + 1] << 8);
            const int kind = (int)(unsigned char)buf[o + 2];
            if (o + 12 + nl + 1 > (int)n) break;
            if (nl > 0 && nl < 32) {
                char nm[33];
                for (int k = 0; k < nl; k++) nm[k] = buf[o + 12 + k];
                nm[nl] = 0;
                sh_tree_indent(depth);
                out_str(nm);
                if (kind == 2) {
                    out_str("/\n");
                    (*count)++;
                    if (depth < 4) {
                        int p = 0;
                        for (int k = 0; path[k] && p < SH_PATH_MAX - 1; k++) cpath[p++] = path[k];
                        if (!(p == 1 && cpath[0] == '/')) cpath[p++] = '/';
                        for (int k = 0; nm[k] && p < SH_PATH_MAX - 1; k++) cpath[p++] = nm[k];
                        cpath[p] = 0;
                        if (sh_tree_walk(cpath, depth + 1, count) != 0) rc = 1;
                    }
                } else {
                    unsigned long v = (unsigned long)(unsigned char)buf[o + 4] |
                                      ((unsigned long)(unsigned char)buf[o + 5] << 8) |
                                      ((unsigned long)(unsigned char)buf[o + 6] << 16) |
                                      ((unsigned long)(unsigned char)buf[o + 7] << 24);
                    char t[24], sz[24];
                    int ti = 0, q = 0;
                    if (v == 0) t[ti++] = '0';
                    while (v > 0) { t[ti++] = (char)('0' + (v % 10)); v /= 10; }
                    while (ti > 0) sz[q++] = t[--ti];
                    sz[q] = 0;
                    out_str("  "); out_str(sz); out_str(" bytes\n");
                    (*count)++;
                }
            }
            o += 12 + nl + 1;
        }
    }
    (void)sh_intsys(52, fd, 0, 0, 0);
    return rc;
}

static int bi_tree(int argc, char** argv) {
    char path[SH_PATH_MAX];
    const char* want = (argc > 1) ? argv[1] : "/";
    if (path_resolve(want, path, (int)sizeof(path)) != 0) {
        out_str("tree: bad path: "); out_str(want); out_str("\n"); return 2;
    }
    out_str(path); out_str(":\n");
    int count = 0;
    const int rc = sh_tree_walk(path, 0, &count);
    out_str("tree: entries="); out_dec(count); out_ch('\n');
    return rc;
}

static int sh_parse_long(const char* s, long* out) {
    if (!s || !s[0]) return -1;
    int i = 0, neg = 0;
    if (s[i] == '-') { neg = 1; i++; }
    if (!s[i]) return -1;
    long v = 0;
    for (; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (long)(s[i] - '0');
        if (v > 4294967295L) return -1;
    }
    *out = neg ? -v : v;
    return 0;
}

static int bi_chmod(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc != 3) { out_str("chmod: usage: chmod MODE PATH   (MODE octal, e.g. 600 / 644 / 755)\n"); return 2; }
    int mode = 0, digits = 0;
    for (int i = 0; argv[1][i] && digits < 4; i++) {
        if (argv[1][i] < '0' || argv[1][i] > '7') { out_str("chmod: MODE must be octal (0..7 per digit)\n"); return 2; }
        mode = mode * 8 + (argv[1][i] - '0');
        digits++;
    }
    if (digits == 0) { out_str("chmod: MODE must be octal\n"); return 2; }
    if (path_resolve(argv[2], path, (int)sizeof(path)) != 0) { out_str("chmod: bad path\n"); return 2; }
    const long r = sh_sys(90, (long)(uintptr_t)path, (long)mode, 0, 0, 0);
    if (r < 0) { out_str("chmod: failed "); out_str(path); out_str(" (err="); out_dec(-r); out_str(")\n"); return 1; }
    out_str("chmod: ok "); out_str(path); out_ch('\n');
    return 0;
}

/* chown UID[:GID] PATH / chgrp GID PATH（数字口径；名字要 userdb 读口 —— 缺口 #5）。
 * 权限口径与 kernel cmd_chown 同：只有 root 能改 -> 非 root 内核如实返回 EPERM（-LX64_EPERM = 1）。 */
static int bi_chown(int argc, char** argv) {
    const int is_grp = sh_t_eq(argv[0], "chgrp");
    char path[SH_PATH_MAX];
    if (is_grp) {
        long gid = 0;
        if (argc != 3) { out_str("chgrp: usage: chgrp GID PATH   (numeric; names need a userdb read ABI)\n"); return 2; }
        if (sh_parse_long(argv[1], &gid) != 0 || gid < 0) {
            out_str("chgrp: GID must be numeric (names need a userdb read ABI)\n"); return 2;
        }
        if (path_resolve(argv[2], path, (int)sizeof(path)) != 0) { out_str("chgrp: bad path\n"); return 2; }
        const long r = sh_sys(92, (long)(uintptr_t)path, -1L, gid, 0, 0);
        if (r < 0) { out_str("chgrp: failed "); out_str(path); out_str(" (err="); out_dec(-r); out_str(")\n"); return 1; }
        out_str("chgrp: ok gid="); out_dec(gid); out_str(" path="); out_str(path); out_ch('\n');
        return 0;
    }
    if (argc != 3) { out_str("chown: usage: chown UID[:GID] PATH   (numeric; only root can chown)\n"); return 2; }
    char spec[40];
    int n = 0;
    for (int i = 0; argv[1][i] && n < (int)sizeof(spec) - 1; i++) spec[n++] = argv[1][i];
    spec[n] = 0;
    char* colon = 0;
    for (int i = 0; spec[i]; i++) if (spec[i] == ':') { colon = spec + i; *colon = 0; break; }
    long uid = -1, gid = -1;
    if (sh_parse_long(spec, &uid) != 0) { out_str("chown: UID must be numeric (names need a userdb read ABI)\n"); return 2; }
    if (colon) {
        if (sh_parse_long(colon + 1, &gid) != 0) { out_str("chown: GID must be numeric (names need a userdb read ABI)\n"); return 2; }
    } else {
        gid = (uid <= 0) ? 0 : uid;            /* 组缺省 = 该用户的 gid（本系统 gid = uid；与 kernel cmd_chown 同口径） */
    }
    if (path_resolve(argv[2], path, (int)sizeof(path)) != 0) { out_str("chown: bad path\n"); return 2; }
    const long r = sh_sys(92, (long)(uintptr_t)path, uid, gid, 0, 0);
    if (r < 0) { out_str("chown: failed "); out_str(path); out_str(" (err="); out_dec(-r); out_str(")\n"); return 1; }
    out_str("chown: ok uid="); out_dec(uid); out_str(" gid="); out_dec(gid); out_str(" path="); out_str(path); out_ch('\n');
    return 0;
}

static void sh_out_oct3(unsigned v) {
    char b[4];
    b[0] = (char)('0' + ((v >> 6) & 7u));
    b[1] = (char)('0' + ((v >> 3) & 7u));
    b[2] = (char)('0' + (v & 7u));
    b[3] = 0;
    out_str(b);
}

/* umask [MASK]：Linux 95（vfs64_umask64，与 kernel cmd_umask 同一份内核状态）。
 * 无参数读当前值 = umask(0) 拿旧值后立刻还原（Linux umask 语义：设置并返回旧值）。 */
static int bi_umask(int argc, char** argv) {
    if (argc == 1) {
        const long old = sh_sys(95, 0, 0, 0, 0, 0);
        if (old < 0) { out_str("umask: failed (err="); out_dec(-old); out_str(")\n"); return 1; }
        (void)sh_sys(95, old, 0, 0, 0, 0);
        out_str("umask: current = 0"); sh_out_oct3((unsigned)old); out_ch('\n');
        return 0;
    }
    unsigned m = 0;
    int digits = 0;
    for (int i = 0; argv[1][i] && digits < 4; i++) {
        if (argv[1][i] < '0' || argv[1][i] > '7') { out_str("umask: MASK must be octal (0..7 per digit)\n"); return 2; }
        m = m * 8u + (unsigned)(argv[1][i] - '0');
        digits++;
    }
    if (digits == 0) { out_str("umask: MASK must be octal\n"); return 2; }
    const long old = sh_sys(95, (long)m, 0, 0, 0, 0);
    if (old < 0) { out_str("umask: failed (err="); out_dec(-old); out_str(")\n"); return 1; }
    out_str("umask: 0"); sh_out_oct3((unsigned)old); out_str(" -> 0"); sh_out_oct3(m); out_ch('\n');
    return 0;
}

static int bi_text(int argc, char** argv) {
    const char* nm = argv[0];
    if (sh_t_eq(nm, "ver") || sh_t_eq(nm, "uname")) return bi_ver(argc, argv);
    if (sh_t_eq(nm, "about")) return bi_about(argc, argv);
    if (sh_t_eq(nm, "tree"))  return bi_tree(argc, argv);
    if (sh_t_eq(nm, "lang"))  return bi_lang(argc, argv);
    if (sh_t_eq(nm, "chmod")) return bi_chmod(argc, argv);
    if (sh_t_eq(nm, "chown") || sh_t_eq(nm, "chgrp")) return bi_chown(argc, argv);
    if (sh_t_eq(nm, "umask")) return bi_umask(argc, argv);
    return 2;
}
#endif

#if SH64INFO_64
/* ★ 第四十九批（terminal64 本体切片 1/4：命令表 · 只读系统信息组外置到 ring-3 shell）：
 *   把内核终端命令表里 12 条只读信息命令（hw/hwinfo · disp/display · lspci/pci · audio · state ·
 *   session · update · store · preload · users · syslog · dmesg）在 ring-3 这一侧落地：
 *   数据源 = 第四十五~四十八批封版的 /proc/vimtu/<name> 只读合成面（Linux open(2)/read(0)/close(3)
 *   -> lx64_proc_open64 合成层），输出 = 合成文件整行原样（与 `cat /proc/vimtu/<name>` 逐字节一致）；
 *   零新 ABI、零新表、零写路径。分派用**数据表**（对照内核 terminal64 shell_exec 的 if/else 串）。
 *   单变量反向对照开关 = sh64.h 的 SH64INFO_64；内核 terminal64 的同名命令表一字未动（共存期兜底）。 */
struct sh_info_rec { const char* name; const char* path; };
static const struct sh_info_rec k_sh_info[] = {
    { "hw",      "/proc/vimtu/hw"      }, { "hwinfo",  "/proc/vimtu/hw"      },
    { "disp",    "/proc/vimtu/display" }, { "display", "/proc/vimtu/display" },
    { "audio",   "/proc/vimtu/audio"   }, { "state",   "/proc/vimtu/state"   },
    { "session", "/proc/vimtu/session" }, { "update",  "/proc/vimtu/update"  },
    { "store",   "/proc/vimtu/store"   }, { "preload", "/proc/vimtu/preload" },
    { "users",   "/proc/vimtu/users"   }, { "syslog",  "/proc/vimtu/syslog"  },
    { "dmesg",   "/proc/vimtu/dmesg"   },
};

static int sh_info_eq(const char* a, const char* b) {
    int k = 0;
    while (a[k] && b[k] && a[k] == b[k]) k++;
    return (a[k] == 0 && b[k] == 0) ? 1 : 0;
}

/* 把 /proc/vimtu/<one> 的整行原样打到当前输出汇；返回 0 = 有内容，1 = 打不开 / 空 */
static int bi_info_one(const char* path) {
    const int fd = sh_open(path, SH_O_RDONLY);
    if (fd < 0) { out_str("info: cannot open "); out_str(path); out_str("\n"); return 1; }
    char buf[512];
    int got = 0;
    for (;;) {
        const long n = sh_read(fd, buf, sizeof buf);
        if (n <= 0) break;
        if (n > (long)sizeof buf) break;
        out_bytes(buf, (int)n);
        got += (int)n;
        if (got >= 4096) break;                     /* 单文件 <= 512 B；有界兜底 */
    }
    (void)sh_close(fd);
    if (got == 0) { out_str("info: empty "); out_str(path); out_str("\n"); return 1; }
    return 0;
}

static int bi_info(int argc, char** argv) {
    (void)argc;
    const char* nm = argv[0];
    if (sh_info_eq(nm, "lspci") || sh_info_eq(nm, "pci")) {
        /* 逐行族（第四十七批）：/proc/vimtu/pci<i>，i=0..count-1；越界行返回 0 字节（空槽语义）-> 结束 */
        static const char PFX[] = "/proc/vimtu/pci";
        int n = 0;
        for (int i = 0; i < 32; i++) {
            char path[32];
            int o = 0;
            for (int k = 0; PFX[k]; k++) path[o++] = PFX[k];
            if (i >= 10) path[o++] = (char)('0' + (i / 10));
            path[o++] = (char)('0' + (i % 10));
            path[o] = 0;
            const int fd = sh_open(path, SH_O_RDONLY);
            if (fd < 0) break;
            char buf[256];
            const long k = sh_read(fd, buf, sizeof buf);
            (void)sh_close(fd);
            if (k <= 0) break;
            if (k > (long)sizeof buf) break;
            out_bytes(buf, (int)k);
            n++;
        }
        if (n == 0) { out_str("lspci: no pci rows\n"); return 1; }
        return 0;
    }
    for (unsigned i = 0; i < (unsigned)(sizeof k_sh_info / sizeof k_sh_info[0]); i++) {
        if (sh_info_eq(nm, k_sh_info[i].name)) return bi_info_one(k_sh_info[i].path);
    }
    return 2;
}
#endif

static int bi_echo(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        if (i > 1) out_ch(' ');
        out_str(argv[i]);
    }
    out_ch('\n');
    return 0;
}

static int bi_pwd(int argc, char** argv) {
    (void)argc; (void)argv;
    out_str(g_cwd); out_ch('\n');
    return 0;
}

static int bi_cd(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc > 2) { out_str("cd: usage: cd [path]\n"); return 2; }
    if (path_resolve((argc > 1) ? argv[1] : "/", path, (int)sizeof(path)) != 0) {
        out_str("cd: bad path\n"); return 2;
    }
    struct { long v[18]; } st;                       /* 144 B = Linux struct stat 的尺寸 */
    if (sh_stat(path, &st) != 0) {
        out_str("cd: no such directory: "); out_str(path); out_str("\n"); return 1;
    }
    const unsigned mode = (unsigned)(st.v[3] & 0xFFFFl);     /* st_mode 在 +24 */
    if ((mode & 0170000u) != 0040000u) {
        out_str("cd: not a directory: "); out_str(path); out_str("\n"); return 1;
    }
    int i = 0;
    while (path[i] && i < SH_PATH_MAX - 1) { g_cwd[i] = path[i]; i++; }
    g_cwd[i] = 0;
    return 0;
}

static int bi_mkdir(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc != 2) { out_str("mkdir: usage: mkdir <path>\n"); return 2; }
    if (path_resolve(argv[1], path, (int)sizeof(path)) != 0) { out_str("mkdir: bad path\n"); return 2; }
    const int r = sh_mkdir(path, 0755);
    if (r != 0) {
        out_str("mkdir: failed "); out_str(path);
        out_str(" (err="); out_dec(-r); out_str(")\n");
        return 1;
    }
    out_str("mkdir: ok "); out_str(path); out_ch('\n');
    return 0;
}

static int bi_rm(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc != 2) { out_str("rm: usage: rm <file>\n"); return 2; }
    if (path_resolve(argv[1], path, (int)sizeof(path)) != 0) { out_str("rm: bad path\n"); return 2; }
    const int r = sh_unlink(path);
    if (r != 0) {
        out_str("rm: failed "); out_str(path);
        out_str(" (err="); out_dec(-r); out_str(")\n");
        return 1;
    }
    out_str("rm: ok "); out_str(path); out_ch('\n');
    return 0;
}

static int bi_stat(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (argc != 2) { out_str("stat: usage: stat <path>\n"); return 2; }
    if (path_resolve(argv[1], path, (int)sizeof(path)) != 0) { out_str("stat: bad path\n"); return 2; }
    struct { long v[18]; } st;
    for (int i = 0; i < 18; i++) st.v[i] = 0;
    if (sh_stat(path, &st) != 0) {
        out_str("stat: no such file: "); out_str(path); out_str("\n"); return 1;
    }
    const unsigned long mode = (unsigned long)(st.v[3] & 0xFFFFl);
    const unsigned long ifmt = mode & 0170000ul;
    out_str("  file: "); out_str(path); out_ch('\n');
    out_str("  type: ");
    out_str((ifmt == 0040000ul) ? "directory" : ((ifmt == 0100000ul) ? "regular" : "other"));
    out_ch('\n');
    out_str("  size: "); out_dec(st.v[6]); out_ch('\n');           /* st_size 在 +48 */
    out_str("  mode: 0"); out_hex(mode & 07777ul); out_ch('\n');
    out_str("  uid: "); out_dec((long)((unsigned long)st.v[3] >> 32) & 0xFFFFl); out_ch('\n');
    out_str("  gid: "); out_dec((long)((unsigned long)st.v[3] >> 48) & 0xFFFFl); out_ch('\n');
    return 0;
}

static int bi_help(int argc, char** argv) {
    (void)argc; (void)argv;
    out_str("VimtuOS ring3 shell (sh64) - built-in commands:\n"
            "  help                 this help\n"
            "  echo TEXT...         print TEXT\n"
            "  pwd                  print the shell cwd\n"
            "  cd [PATH]            change the shell cwd (kernel has no chdir(80))\n"
            "  ls [PATH]            list a directory (terminal service -> kernel fd64 readdir)\n"
            "  cat FILE...          print files ('cat' alone reads a pipeline/'<' input)\n"
            "  stat PATH            file status (type/size/mode/uid/gid)\n"
            "  mkdir PATH           create a directory\n"
            "  rm FILE              remove a file\n"
            "  run PATH [ARG...]    run an external program (fork+execve+wait4)\n"
            "  exit [CODE]          leave the shell\n"
            "redirection: > >> < (built-ins)    pipeline: a | b (built-ins)\n"
            "external programs get the kernel console for stdout (dup2 to fd 0/1 = -ENOSYS)\n");
    return 0;
}

/* 外部程序：fork + execve + wait4（本内核的真进程路径；未实现的号会被内核如实拒绝）
 * ★ 先 stat 一次再 fork：本内核的 **execve 失败路径有个已知缺陷**（proc64.cpp：装载失败时旧映像
 *   已经被释放、进程却还在 ring3 取指 -> #PF -> PANIC，见报告"A4-1 发现的既有缺陷"）。shell 不碰
 *   内核代码，就用**用户态预检**把它绕开：目标不存在/不是普通文件 -> 只打一行错误，不 fork。 */
/* ★ B5：裸命令名的 /bin 兜底 —— make 的 recipe 里 `tcc -c x.c`（不带路径）很常见；本内核没有
 *   PATH 环境变量，这里等价于一个**写死的 PATH=/bin**：只在 cwd 相对路径不存在、且名字里没有
 *   '/' 时才试 /bin/<name>。绝对路径与相对路径（含 '/'）的行为一个字不变。 */
static int try_bin_fallback(const char* name, char* path, void* st144) {
    for (int i = 0; name[i]; i++) if (name[i] == '/') return 0;
    static const char PFX[] = "/bin/";
    char alt[SH_PATH_MAX];
    int n = 0;
    for (int i = 0; PFX[i] && n < SH_PATH_MAX - 1; i++) alt[n++] = PFX[i];
    for (int i = 0; name[i] && n < SH_PATH_MAX - 1; i++) alt[n++] = name[i];
    alt[n] = 0;
    if (sh_stat(alt, (long*)st144) != 0) return 0;                /* 兜底也不存在：如实失败 */
    for (int i = 0; i <= n; i++) path[i] = alt[i];
    return 1;
}

static int run_external(int argc, char** argv) {
    char path[SH_PATH_MAX];
    if (path_resolve(argv[0], path, (int)sizeof(path)) != 0) {
        out_str("run: bad path: "); out_str(argv[0]); out_str("\n");
        return 2;
    }
    struct { long v[18]; } st;
    for (int i = 0; i < 18; i++) st.v[i] = 0;
    if (sh_stat(path, &st) != 0 && !try_bin_fallback(argv[0], path, &st)) {
        out_str("run: no such program: "); out_str(path); out_str("\n");
        return 1;
    }
    if (((unsigned long)st.v[3] & 0170000ul) == 0040000ul) {      /* 目录 */
        out_str("run: is a directory: "); out_str(path); out_str("\n");
        return 1;
    }
    const int pid = sh_fork();
    if (pid < 0) {
        out_str("run: fork failed (err="); out_dec(-pid);
        out_str(") - shared address space mode? see the serial log\n");
        return 2;
    }
    if (pid == 0) {
        char* av[SH_ARGV_MAX + 1];
        int n = 0;
        av[n++] = path;
        for (int i = 1; i < argc && n < SH_ARGV_MAX; i++) av[n++] = argv[i];
        av[n] = 0;
        /* ★ A4-2b：`run PATH > FILE` 的重定向落地在**子进程**里 —— dup2(fd, 1) 之后再 execve。
         *   为什么现在才做：批次 D 才把内核的 dup2 修成"目标 0/1/2 也走 FD 层"（
         *   kernel/syscall64.cpp:567 的注释："槽被 dup2 绑了对象 -> FD 层（文件/pipe/tty），
         *   这正是\"外部命令 > 文件\"的落地方式"）；在那之前，目标 1 是 -ENOSYS，shell 只能对
         *   内置命令做「把输出写进文件 fd」的替代实现（见 out_bytes）。子进程 fork 出来的 fd
         *   表是**复制**的，execve 也保留（proc64.cpp 的 fds_kept），所以这里绑好 fd 1 就行。 */
        if (g_out_fd >= 0) {
            const int r = sh_dup(g_out_fd, 1);
            if (r < 0) {
                const int saved = g_out_fd;
                g_out_fd = -1;
                out_str("run: dup2 to fd 1 failed (err="); out_dec(-r); out_str(")\n");
                g_out_fd = saved;
            }
        }
#if SH64IN_USE_FD0_64
        /* ★ 第四十批：外部命令子进程**不继承 fd 0**（旧行为：shell 本来没有 fd 0）。
         *   本批为了 stdin 前端口把 /dev/tty 绑到了 shell 的 fd 0；fork 会把它复制给子进程，
         *   读 stdin 的程序（cat / busybox sh …）就会一直等键并偷走 shell 的输入。这里关掉，
         *   恢复「外部命令没有 stdin（read(0) -> -EBADF）」的既有语义。 */
        (void)sh_close(0);
#endif
        (void)sh_execve(path, av, 0);
        sh_exit_group(127);                          /* 装载失败：本内核按 127 终止（如实） */
    }
    int st2 = 0;
    /* ★ A4-2b：父进程的"run: … exited code=N"这一行要回**终端**而不是重定向文件
     *   （真 shell 也是这个语义：重定向只作用在那个命令的 stdout 上）。 */
    const int saved_out_fd = g_out_fd;
    g_out_fd = -1;
    /* ★ 实测修：内核的 wait4(61) 对**还在跑**的子进程 5 秒后返回 -EAGAIN(-11)
     *   （kernel/proc64.cpp 的 PROC64_WAIT_TIMEOUT_SEC）。交互式 `run 慢命令` 时那只是
     *   "看不到汇总行"（既有边界，验收脚本都按这条口径写的）；但 **make 的 recipe 是
     *   `/bin/sh -c '<recipe>'`** —— recipe 一慢（tcc 编译 / 链接）这里就返回 2，于是
     *   `&&` 短路、make 报 `make: *** [Makefile:27: hello] Error 2` 整个构建断掉，
     *   而那个 tcc 其实**成功退出**了（实测：[PROC64] exit pid=31 code=0 在 sh 退出之后）。
     *   修法：EAGAIN 不是失败，就是把那个 5 秒窗口**续下去**（上限 240 个窗口 ≈ 20 分钟）。 */
    int r = sh_wait4(pid, &st2, 0);
    for (int guard = 0; r == -11 && guard < 240; guard++) r = sh_wait4(pid, &st2, 0);
    if (r < 0) {
        out_str("run: wait4 failed (err="); out_dec(-r); out_str(")\n");
        g_out_fd = saved_out_fd;
        return 2;
    }
    g_out_fd = saved_out_fd;
    const int code = (st2 >> 8) & 0xFF;
    out_str("run: "); out_str(path);
    out_str(" pid="); out_dec(r);
    out_str(" exited code="); out_dec(code); out_ch('\n');
    return code;
}

/* run 内置命令：argv[1] 才是程序路径（argv[0] = "run"）——不带这个包装的话，
 * `run /musl_hello.elf` 会被当成"执行一个叫 run 的程序"（本轮实测踩到过）。 */
static int bi_run(int argc, char** argv) {
    if (argc < 2) { out_str("run: usage: run <path> [ARG...]\n"); return 2; }
    return run_external(argc - 1, argv + 1);
}

static int is_builtin(const char* name) {
    static const char* N[] = { "help", "echo", "pwd", "cd", "ls", "cat", "stat", "mkdir", "rm", "run",
#if SH64INFO_64
                               "hw", "hwinfo", "disp", "display", "lspci", "pci", "audio", "state",
                               "session", "update", "store", "preload", "users", "syslog", "dmesg",
#endif
#if TERM_CMD2_64
                               "ver", "uname", "about", "tree", "lang", "chmod", "chown", "chgrp", "umask",
#endif
    };
    for (unsigned i = 0; i < sizeof N / sizeof N[0]; i++) {
        const char* a = N[i];
        int k = 0;
        while (a[k] && name[k] && a[k] == name[k]) k++;
        if (a[k] == 0 && name[k] == 0) return (int)i;
    }
    return -1;
}

static int call_builtin(int which, int argc, char** argv) {
    switch (which) {
        case 0: return bi_help(argc, argv);
        case 1: return bi_echo(argc, argv);
        case 2: return bi_pwd(argc, argv);
        case 3: return bi_cd(argc, argv);
        case 4: return bi_ls(argc, argv);
        case 5: return bi_cat(argc, argv);
        case 6: return bi_stat(argc, argv);
        case 7: return bi_mkdir(argc, argv);
        case 8: return bi_rm(argc, argv);
        case 9: return bi_run(argc, argv);
        default: break;
    }
    {
        int r = 2;
#if SH64INFO_64
        if (which >= 10 && which < 25) r = bi_info(argc, argv);
#endif
#if TERM_CMD2_64
        if (which >= 25 && which < 34) r = bi_text(argc, argv);
#endif
        return r;
    }
}

/* 切一个以空白分隔的 token（原地改 s）；返回 token 起始指针，*pp 指向下一个位置
 * ★ B5：引号内的空格在展开阶段被写成 SHC_QSP 占位符（见 expand_cmd），这里还原成空格 ——
 *   于是 `echo "a b"` 是一个 token（内容是 `a b`），而不是两个。 */
#define SHC_QSP 0x01
/* ★ B5：交互行（终端里敲的那一行）也支持引号 —— 没有这一条，
 *   `run /bin/shell.bin -c "echo hi | cat > /tmp/o"` 会被**外层** shell 先按空格/`|`/`>`
 *   切开（`run` 就把 `echo`、`hi` 当成两个参数、`|` 当成管道、`>` 当成重定向）。
 *   read_line 之后先跑 quote_fold()：把引号里的整段包进 0x02 … 0x03 标记（空格写成 SHC_QSP），
 *   于是 exec_line 的 `|` 切分与 run_stage 的 `>`/`<` 识别都**跳过引号组**，tok() 把整组当
 *   一个 token 交出来。引号里的内容原样（不做转义/嵌套，如实）。 */
#define SHC_QB 0x02
#define SHC_QE 0x03
static void quote_fold(char* line) {
    int inq = 0;                                          /* 0 无 / 1 双引号组 / 2 单引号组 */
    char* w = line;
    for (char* r = line; *r; r++) {
        const char c = *r;
        /* ★ 收口修：引号**按种类配对**。原来任何 `'`/`"` 都翻转 inq，于是
         *   `lua -e 'print("a".."b")'` 被切碎（内外引号互相闭合：组变成 print( / a / .. / b / …），
         *   本该传给 Lua 的 `"` 反而被折叠吃掉 -> lua64_test 的 `-e` 字符串断言红。
         *   现在：组内出现**另一种**引号时按普通字面量保留（POSIX 口径，也正是 /bin/sh 自己的
         *   `-c` 解析（expand_cmd，按 quote=1/2 分类配对）已有的行为）—— 交互行与 `-c` 行口径一致。 */
        if ((c == '\'' || c == '"') && (inq == 0 || inq == (c == '\'' ? 2 : 1))) {
            *w++ = inq ? (char)SHC_QE : (char)SHC_QB;
            inq = inq ? 0 : ((c == '\'') ? 2 : 1);
            continue;
        }
        if (inq && (c == ' ' || c == '\t')) *w++ = (char)SHC_QSP;
        else *w++ = c;
    }
    if (inq) *w++ = (char)SHC_QE;                          /* 引号没闭合：补上（不报错） */
    *w = 0;
}

static char* tok(char** pp) {
    char* s = *pp;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) { *pp = s; return 0; }
    char* b = s;
    if (*s == SHC_QB) {                                  /* 引号组：整体一个 token（空格还原） */
        s++;
        char* w = b;
        while (*s && *s != SHC_QE) { *w++ = (*s == SHC_QSP) ? ' ' : *s; s++; }
        if (*s == SHC_QE) s++;
        *w = 0;
        *pp = s;
        return b;
    }
    while (*s && *s != ' ' && *s != '\t') s++;
    if (*s) *s++ = 0;
    *pp = s;
    for (char* t = b; *t; t++) if (*t == SHC_QSP) *t = ' ';
    return b;
}

/* 字符串相等 / 十进制解析（只给 exit 的退出码用；非法一律当 0） */
static int s_eq(const char* a, const char* b) {
    int k = 0;
    while (a[k] && b[k] && a[k] == b[k]) k++;
    return (a[k] == 0 && b[k] == 0) ? 1 : 0;
}

static int dec_of(const char* s) {
    int v = 0;
    for (int i = 0; s[i] >= '0' && s[i] <= '9'; i++) v = v * 10 + (s[i] - '0');
    return v;
}

/* ==================== 一段命令：解析重定向 + 派发 ==================== */
static int run_stage(char* stage, const char* in_buf, int in_len, int last) {
    char* argv[SH_ARGV_MAX + 1];
    int argc = 0;
    char* out_file = 0;
    char* in_file = 0;
    int   append = 0;

    char* p = stage;
    for (;;) {
        char* t = tok(&p);
        if (!t) break;
        {
            const int was_quoted = (t[0] == SHC_QB);
            if (was_quoted) t++;                         /* 引号组里的字符都是字面量 */
            if (was_quoted) { if (argc < SH_ARGV_MAX) argv[argc++] = t; continue; }
        }
        if (t[0] == '>' && !out_file) {
            append = (t[1] == '>');
            char* f = (t[1] == '>') ? (t + 2) : (t + 1);
            if (!*f) f = tok(&p);
            if (!f) { out_str("sh: syntax error: '>' without a file name\n"); return 2; }
            out_file = f;
            continue;
        }
        if (t[0] == '<' && !in_file) {
            char* f = t + 1;
            if (!*f) f = tok(&p);
            if (!f) { out_str("sh: syntax error: '<' without a file name\n"); return 2; }
            in_file = f;
            continue;
        }
        if (argc < SH_ARGV_MAX) argv[argc++] = t;
    }
    argv[argc] = 0;
    if (argc == 0) {
        if (!in_file && !out_file) return 0;                       /* 空段（如 "a | | b"）*/
        out_str("sh: syntax error: no command name\n");
        return 2;
    }

    /* 输入汇：`<` 优先，其次上一段的捕获 */
    g_in = 0; g_in_len = 0;
    if (in_file) {
        char path[SH_PATH_MAX];
        if (path_resolve(in_file, path, (int)sizeof(path)) != 0) { out_str("sh: bad path\n"); return 2; }
        const int fd = sh_open(path, SH_O_RDONLY);
        if (fd < 0) { out_str("sh: cannot open "); out_str(path); out_str("\n"); return 1; }
        g_in = g_in_slot; g_in_len = 0;
        for (;;) {
            const long n = sh_read(fd, g_in_slot + g_in_len, (unsigned long)(SH_CAP_MAX - g_in_len));
            if (n <= 0) break;
            g_in_len += (int)n;
            if (g_in_len >= SH_CAP_MAX) break;
        }
        (void)sh_close(fd);
    } else if (in_len > 0 && in_buf) {
        g_in = in_buf; g_in_len = in_len;
    }

    /* exit 先处理（不走输出汇/文件重定向：它只结束本进程） */
    if (s_eq(argv[0], "exit")) {
        sh_exit_group((argc > 1) ? dec_of(argv[1]) : 0);
    }

    const int which = is_builtin(argv[0]);

    /* 输出汇 */
    g_cap = 0; g_cap_len = 0; g_cap_ovf = 0; g_out_fd = -1;
    if (last && out_file) {
        /* ★ A4-2b：`>` / `>>` 现在对**外部程序**也生效 —— 内置命令走 out_bytes 的"直接写文件
         *   fd"，外部程序走子进程里的 dup2(fd, 1) + execve（见 run_external）。两条路都不依赖
         *   内核的"标准流可替换"（批次 D 之后 dup2 到 0/1/2 已经走 FD 层，见上面那段注释）。 */
        char path[SH_PATH_MAX];
        if (path_resolve(out_file, path, (int)sizeof(path)) != 0) { out_str("sh: bad path\n"); return 2; }
        const int fd = sh_open(path, SH_O_WRONLY | SH_O_CREAT | (append ? SH_O_APPEND : SH_O_TRUNC));
        if (fd < 0) { out_str("sh: cannot create "); out_str(path); out_str("\n"); return 1; }
        g_out_fd = fd;
    } else if (!last) {
        g_cap = g_cur_slot;                          /* 捕获给下一段当输入 */
    }

    int rc;
    if (which >= 0) {
        rc = call_builtin(which, argc, argv);
    } else if (!last) {
        out_str("sh: external programs cannot be a pipeline stage (no process-to-process pipe)\n");
        rc = 2;
    } else if (g_in) {
        out_str("sh: external programs cannot take '<' (kernel dup2 to fd 0 = -ENOSYS)\n");
        rc = 2;
    } else {
        rc = run_external(argc, argv);
    }

    if (g_out_fd >= 0) { (void)sh_close(g_out_fd); g_out_fd = -1; }
    g_cap = 0;
    if (g_cap_ovf) out_str("sh: pipeline buffer full (4 KiB) - output truncated\n");
    return rc;
}

/* ==================== 一行：按 '|' 切段，顺序执行（前段输出 = 后段输入）==================== */
static int exec_line(char* line) {
    char* stages[SH_STAGES_MAX];
    int nstage = 0;
    stages[nstage++] = line;
    int inq = 0;
    for (char* p = line; *p; p++) {
        if (*p == SHC_QB) { inq = 1; continue; }
        if (*p == SHC_QE) { inq = 0; continue; }
        if (*p == '|' && !inq) {
            *p = 0;
            if (nstage >= SH_STAGES_MAX) {
                out_str("sh: too many pipeline stages (max 4)\n");
                return 2;
            }
            stages[nstage++] = p + 1;
        }
    }
    int rc = 0;
    const char* prev = 0;
    int prev_len = 0;
    for (int i = 0; i < nstage; i++) {
        const int last = (i == nstage - 1);
        g_cur_slot = (i & 1) ? g_cap_b : g_cap_a;    /* 与输入缓冲交替，绝不重叠 */
        rc = run_stage(stages[i], prev, prev_len, last);
        if (!last) {
            prev = g_cur_slot;
            prev_len = g_cap_len;                    /* run_stage 刚写完的捕获长度 */
        }
    }
    return rc;
}

/* ==================== 行编辑 + 主循环 ==================== */
static int read_line(char* buf, int max) {
    int n = 0;
    for (;;) {
        const int c = pend_get();
        if (c < 0) continue;
        if (c == '\n' || c == '\r') { out_ch('\n'); break; }
        if (c == 0x08 || c == 0x7F) {                /* 退格：本地回显 "\b \b" */
            if (n > 0) { n--; out_str("\b \b"); }
            continue;
        }
        if (c >= 0x20 && c < 0x7F) {
            if (n < max - 1) {
                buf[n++] = (char)c;
                out_ch((char)c);                     /* 回显（经邮箱 -> 终端窗口）*/
            }
            continue;
        }
        /* 其它控制字节（含内核的 0x01/0x02 之类）：丢掉 */
    }
    buf[n] = 0;
    return n;
}

static void prompt(void) {
    out_str("sh64:");
    out_str(g_cwd);
    out_str("$ ");
}

/* ==================== ★ B5：`-c "命令"` 与 make 需要的 shell 语义子集 ====================
 * 谁在用：GNU make 的每条 recipe（含 shell 元字符时）都是 `/bin/sh -c '<recipe>'`；本内核没有
 *   别的 sh，所以 ring3 shell 必须能当这个 sh 用。`-c` 模式下**没有终端邮箱**（进程不是终端
 *   服务启动的）：输出直接写 fd 1（内核控制台；被 `run … > file` 重定向时就是那个文件），
 *   也不打 banner/提示符。
 *
 * 支持的语法（tests/make64_test.py 逐条断言）：
 *   `;` 串接、`&&` / `||` 短路、`set -e` / `set +e`、`$?`、`NAME=VALUE` 赋值、
 *   `$X` / `${X}` 展开（未定义 = 空串，与 sh 一致）、`#` 注释（到行尾）、换行等价 `;`、
 *   '…' 原样 / "…" 内仍展开、`>` / `>>` / `<` / `|`（沿用本 shell 既有实现）。
 * 不支持（如实）：命令替换 $(…)/`…`、算术/条件/循环/函数、通配符、后台 `&`、转义 `\`、
 *   **跨进程管道**（`run a | run b` 仍是既有边界"外部命令不能做管道段"）。
 * 退出码：最后一条执行的命令的退出码（`set -e` 下 = 第一条失败命令的退出码）。
 */
#define SHC_MAX      512        /* -c 脚本文本缓冲（argv 字符串；超出如实截断并告警） */
#define SH_VAR_MAX   8          /* 变量表（make 的 recipe 一般只用 1~2 个） */
#define SH_VAR_NAME  12
#define SH_VAR_VAL   64

static char g_scratch[SHC_MAX];                 /* -c 文本的可写副本 */
static char g_expand[SHC_MAX];                  /* 变量展开后的文本（交给 run_stage） */
static struct { char name[SH_VAR_NAME]; char value[SH_VAR_VAL]; } g_vars[SH_VAR_MAX];
static int  g_var_n;
static int  g_last_status;                      /* $? */
static int  g_set_e;                            /* set -e */

static int name_len(const char* s) { int n = 0; while (s[n]) n++; return n; }
static int is_name_ch(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
static int var_find(const char* name, int nlen) {
    for (int i = 0; i < g_var_n; i++) {
        int k = 0;
        while (k < nlen && g_vars[i].name[k] && g_vars[i].name[k] == name[k]) k++;
        if (k == nlen && g_vars[i].name[k] == 0) return i;
    }
    return -1;
}
static void var_set(const char* name, int nlen, const char* val, int vlen) {
    if (nlen <= 0 || nlen >= SH_VAR_NAME) return;             /* 超长名字：忽略（如实） */
    int i = var_find(name, nlen);
    if (i < 0) {
        if (g_var_n >= SH_VAR_MAX) return;                    /* 表满：忽略（如实） */
        i = g_var_n++;
        for (int k = 0; k < nlen; k++) g_vars[i].name[k] = name[k];
        g_vars[i].name[nlen] = 0;
    }
    if (vlen > SH_VAR_VAL - 1) vlen = SH_VAR_VAL - 1;         /* 值截断：不假装完整 */
    for (int k = 0; k < vlen; k++) g_vars[i].value[k] = val[k];
    g_vars[i].value[vlen] = 0;
}

/* 展开一条命令：引号剥离、`$X`/`${X}`/`$?` 展开、引号内的空格写成占位符（tok 还原）。
 * `#` 在**词首**时 = 注释（到命令结尾；POSIX 语义，make 的 recipe 里有 `# comment` 的写法）。
 * 返回 0 = 成功；-1 = 文本被截断（已尽量拷进去，调用方负责告警）。 */
static int expand_cmd(const char* src, char* dst, int cap) {
    int o = 0, quote = 0, trunc = 0;                          /* quote: 0 无 / 1 " / 2 ' */
    int word_start = 1;
    for (int i = 0; src[i]; ) {
        char c = src[i];
        if (c == '#' && quote == 0 && word_start) break;      /* 注释：余下整段丢掉 */
        if (c == ' ' || c == '\t') word_start = 1; else word_start = 0;
        if (c == '\'') { quote = (quote == 2) ? 0 : (quote == 0 ? 2 : quote); i++; continue; }
        if (c == '"')  { quote = (quote == 1) ? 0 : (quote == 0 ? 1 : quote); i++; continue; }
        if (c == '$' && quote != 2) {
            char nb[SH_VAR_NAME];
            int nl = 0;
            i++;
            if (src[i] == '{') {
                i++;
                while (src[i] && src[i] != '}' && nl < SH_VAR_NAME - 1) nb[nl++] = src[i++];
                if (src[i] == '}') i++;
            } else if (src[i] == '?') {
                nb[nl++] = '?'; i++;
            } else {
                while (src[i] && is_name_ch(src[i]) && nl < SH_VAR_NAME - 1) nb[nl++] = src[i++];
            }
            nb[nl] = 0;
            if (nl == 0) {                                    /* 裸 '$'：原样 */
                if (o < cap - 1) dst[o++] = '$'; else trunc = 1;
                continue;
            }
            char vb[SH_VAR_VAL];
            const int vi = (nl == 1 && nb[0] == '?') ? -2 : var_find(nb, nl);
            const char* vs = "";
            if (vi >= 0) vs = g_vars[vi].value;
            else if (vi == -2) {                              /* $?：上一条命令的退出码 */
                int v = g_last_status, k = 0;
                if (v < 0) v = 0;
                if (v == 0) vb[k++] = '0';
                while (v > 0 && k < SH_VAR_VAL - 1) { vb[k++] = (char)('0' + (v % 10)); v /= 10; }
                for (int a = 0, b2 = k - 1; a < b2; a++, b2--) { const char t = vb[a]; vb[a] = vb[b2]; vb[b2] = t; }
                vb[k] = 0;
                vs = vb;
            }                                                 /* 未定义 = 空串 */
            for (int k = 0; vs[k]; k++) {
                char ec = vs[k];
                if (ec == ' ' && quote) ec = SHC_QSP;
                if (o < cap - 1) dst[o++] = ec; else { trunc = 1; break; }
            }
            continue;
        }
        if (c == ' ' && quote) c = SHC_QSP;
        if (o < cap - 1) dst[o++] = c; else { trunc = 1; i++; continue; }
        i++;
    }
    dst[o] = 0;
    return trunc ? -1 : 0;
}

/* 执行一条简单命令：`set` / 赋值 / 走 run_stage（重定向 + 内置 + run）。
 * 返回退出码。 */
static int exec_one(char* cmd) {
    /* 前导空白 */
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    if (!*cmd) return 0;

    if (expand_cmd(cmd, g_expand, (int)sizeof(g_expand)) != 0)
        out_str("sh: command line truncated (512 B buffer)\n");
    char* e = g_expand;
    while (*e == ' ' || *e == '\t') e++;
    if (!e[0]) return 0;                                      /* 只有引号/变量且展开成空 */

    /* set -e / set +e（make 的 recipe 常带 `set -e`）*/
    if (e[0] == 's' && e[1] == 'e' && e[2] == 't' && (e[3] == ' ' || e[3] == 0)) {
        char* q = e + 3;
        char* t = tok(&q);
        if (t && t[0] == '-' && t[1] == 'e') { g_set_e = 1; return 0; }
        if (t && t[0] == '+' && t[1] == 'e') { g_set_e = 0; return 0; }
        out_str("sh: set: only -e/+e is supported\n");
        return 2;
    }

    /* 纯赋值 `NAME=VALUE`（作为**整条命令**时才成立；`NAME=VALUE cmd` 不支持，如实） */
    {
        int i = 0;
        while (is_name_ch(e[i]) && i < SH_VAR_NAME - 1) i++;
        if (i > 0 && e[i] == '=') {
            const int nl = i;
            const char* v = e + i + 1;
            int vl = name_len(v);
            /* ★ 实测修：纯赋值的值要**去掉尾部空白**。原来 `X=hello ; echo ${X}world` 会把
             *   "hello "（带那个分隔用的空格）存进变量，于是展开成 "hello world" 而不是
             *   "helloworld"（tests/make64_test.py 的 ${X} 检查就是这么撞出来的）。 */
            while (vl > 0 && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
            var_set(e, nl, v, vl);
            return 0;
        }
    }

    /* 走既有的一段命令实现（重定向/管道/内置/run 全都在那里）。
     * ★ 实测修：走 **exec_line** 而不是 run_stage —— exec_line 会按 `|` 切段（把前一段的捕获
     *   喂给后一段），于是 `-c 'echo hi | cat > /tmp/o'` 的管道才真的是管道。原来直接调
     *   run_stage 时 `|` 被当普通 token，`echo hi | cat` 会原样打出 "hi | cat"（实测原文），
     *   与 main.c 头部注释承诺的"`|` 沿用本 shell 既有实现"不符。 */
    return exec_line(e);
}

/* 执行 `-c` 的脚本：`;` / `&&` / `||` / 换行 串接 + `set -e`。返回退出码 = 最后一条命令。 */
static int exec_script(const char* src) {
    int o = 0, trunc = 0;
    for (; src[o]; o++) {
        if (o >= SHC_MAX - 1) { trunc = 1; break; }
        g_scratch[o] = src[o];
    }
    g_scratch[o] = 0;
    if (trunc) out_str("sh: -c script truncated (512 B buffer)\n");

    char* p = g_scratch;
    int status = 0;
    int skip = 0;                                             /* 短路：跳过下一条 */
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (!*p) break;

        /* 找这条命令的结尾（引号感知：引号里的 ; && || 不算分隔符） */
        char* q = p;
        int quote = 0;
        while (*q) {
            const char c = *q;
            if (c == '\'') { quote = !quote; q++; continue; }
            if (!quote) {
                if (c == '\n' || c == ';') break;
                if (c == '&' && q[1] == '&') break;
                if (c == '|' && q[1] == '|') break;
            }
            q++;
        }
        char op = 0;
        char* next = q;
        if (*q == '\n' || *q == ';') { op = 0; next = q + 1; }
        else if (*q == '&') { op = '&'; next = q + 2; }
        else if (*q == '|') { op = '|'; next = q + 2; }
        const char saved = *q;
        *q = 0;
        if (!skip) status = exec_one(p);
        *q = saved;
        g_last_status = status;
        if (g_set_e && status != 0) {
            out_str("sh: set -e: command failed with code ");
            out_dec(status);
            out_str("; exiting\n");
            return status;
        }
        if (op == '&') skip = (status != 0);
        else if (op == '|') skip = (status == 0);
        else skip = 0;
        p = next;
    }
    return status;
}
int main(int argc, char** argv) {
    /* ★ B5：`sh -c "命令"` —— 没有邮箱、不打 banner/提示符，跑完就 exit(最后一条的退出码)。
     *   `argc < 3`（`-c` 后面没东西）也走这里：如实报用法并返回 2（**不去碰邮箱**）。 */
    if (argc >= 2 && argv[1] && argv[1][0] == '-' && argv[1][1] == 'c' && argv[1][2] == 0) {
        g_nomb = 1;
        if (argc < 3) {
            static const char U[] = "sh: -c requires a command string\n";
            (void)sh_write(1, U, sizeof U - 1u);
            return 2;
        }
        /* cwd 从**内核**拿（本进程可能是 make 的子进程，cwd 由 make 的 chdir 决定）；
         * 交互模式下 shell 自己维护 g_cwd（内核 chdir 号段不可用时也能 cd）。 */
        if (sh_getcwd(g_cwd, (unsigned long)sizeof(g_cwd)) == 0) { g_cwd[0] = '/'; g_cwd[1] = 0; }
        const int rc = exec_script(argv[2]);
        sh_exit_group(rc);                                  /* 不返回 */
    }
#if !SH64NOMAIL_USE_64
    if (!mb_probe()) {
        static const char MSG[] =
            "[sh64] no terminal mailbox at 0x100060000: this shell must be started by the\n"
            "       terminal command 'shell' (kernel terminal service), not by elfrun.\n";
        (void)sh_write(1, MSG, sizeof MSG - 1u);
        return 2;
    }
    mb_init();
#else
    /* ★ 第四十三批（终端前置接口第五刀）：无邮箱态 —— 不发 fd 3 探针、不写 magic/pad（g_mb 保持为空；
     *   内核按「会话已登记、magic 未写」认无邮箱态：fd 0 直取会话 FIFO、fd 1 输出直通）。 */
#endif
    out_str("VimtuOS ring3 shell (sh64) - /bin/shell.bin, built-ins only, no fork for these\n");
    out_str("type 'help' for the command list\n");
    for (;;) {
        prompt();
        char line[SH_LINE_MAX];
        const int n = read_line(line, (int)sizeof(line));
        if (n > 0) {
            quote_fold(line);                            /* ★ B5：引号折叠（见 quote_fold 的说明） */
            (void)exec_line(line);
        }
    }
}
