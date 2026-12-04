/* st_vpm.c - ★ v0.14.0：商店与 vpm 的**唯一** IPC（预 fork 的 runner + 两条管道 + 进度）
 *
 * 为什么不是"每次 install 现 fork 一次"：
 *   本内核的 fork 是**整页物理复制**，上限 256 页（≈1 MiB，见 kernel/proc64.cpp 的
 *   fork_max_pages）。商店自己映射了 2 MB 画布（shm）+ 1.1 MB 中文字库，早就超了 ——
 *   fork 会如实返回 -ENOMEM。所以 **runner 在加载字库/映射画布之前**就 fork 出来，
 *   之后所有 vpm 调用都发给它，由它（一个几乎空的进程）去 fork+exec vpm。
 *
 * 结构（两条管道，都是"父写子读/子写父读"的单向流）：
 *
 *   store ──cmd pipe──▶ runner ──fork+exec──▶ /bin/vpm update|search|install|remove
 *     ▲                                          │
 *     └──────────out pipe（vpm 的 stdout）◀──────┘
 *
 *   * vpm 的 stdout 直接就是 out pipe：runner 在 exec 前只 dup2 了 stdout，**vpm 一行都没改**；
 *   * runner 自己只在每条命令结束时写一行内部协议 `##ST-DONE <code>`，
 *     父进程把它截走（不上串口、不进日志），所以对用户来说看到的全是 vpm 自己的输出。
 *   * ★ v0.14.0：runner 把命令的 arg 段**按空格拆成多个 argv 词元**再 exec（见下面那段注释），
 *     所以 `search --json --limit 24 --skip 0 <kw>` 能被 vpm 正确解析成 5 个参数；
 *     `list --json` 那条路已整体删除（浏览态改走落盘索引分页，见 st_db.c）。
 *   * 进度**也走管道**（★ v0.12.20 起）：runner 给每条 vpm 命令追加 --machine-progress，
 *     vpm 每个阶段多打一行 `##ST-PROG <phase> <pct> <name>`，父进程截走并喂 st_vpm_progress_feed。
 *     v0.12.19 是"商店每 150 ms 读一次 /var/lib/vpm/progress"，那是真实的磁盘访问，
 *     与 vpm 的写盘并发，实测约 1/6 次 install 返回 VP_E_IO(11) —— 那条路已**彻底删除**。
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] runner pid=<n> argv=/bin/vpm
 *   [STORE] vpm spawn cmd=<update|search|install|remove> arg=<x>
 *   [STORE] vpm line "<vpm 的原话>"
 *   [STORE] vpm exit code=<n> lines=<n>
 */
#include "st.h"
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>          /* ★ v0.14.1：submit 失败打点要 errno（pipe 满 -EAGAIN / 读端关 -EPIPE） */

#define ST_VPM_PATH "/bin/vpm"

static int g_cmd_fd = -1;      /* 父 -> runner */
static int g_out_fd = -1;      /* runner -> 父（= vpm 的 stdout） */
static int g_runner = 0;
static int g_dead = 0;

/* 内部协议行前缀：runner 写完命令后打一行，父进程据此判定"这一条结束了" */
#define ST_DONE_TAG "##ST-DONE "

/* ---------------- 裸系统调用（user/lib 没有 pipe/dup2/fcntl 的包装）---------------- */
static long sys_pipe(int* fds)          { return __v64_syscall(22, (long)(unsigned long)fds, 0, 0, 0, 0); }
static long sys_dup2(int oldfd, int nfd){ return __v64_syscall(33, oldfd, nfd, 0, 0, 0); }
static long sys_close(int fd)           { return __v64_int80(8, fd, 0, 0, 0); }
static long sys_execve(const char* p, char* const av[], char* const ev[]) {
    return __v64_syscall(59, (long)(unsigned long)p, (long)(unsigned long)av, (long)(unsigned long)ev, 0, 0);
}
static void sys_exit(int code) { (void)__v64_int80(2, code, 0, 0, 0); for (;;) { } }
/* F_SETFL(4) + O_NONBLOCK(0x800) —— kernel/fd64.h:103/146 真有这个位（pipe 读空立刻返回） */
static long sys_nonblock(int fd) { return __v64_syscall(72, fd, 4, 0x800, 0, 0); }

/* 每次 fork 都在父/子各拷一份的静态缓冲（子进程里用，父进程看不见） */
static char g_line[192];

/* ==================== runner（子进程那一侧）==================== */
static void runner_loop(int rfd) {
    static char cmd[36];
    static char arg[96];              /* ★ v0.14.0：搜索命令更长（--json --limit 24 --skip 0 <kw>） */
    char chunk[64];
    int have = 0;                       /* g_line 里已有的字节数（跨 chunk 续行用） */
    g_line[0] = 0;
    for (;;) {
        /* ★ 一次读一整块（不是一字节一次）：一字节一次会让内核每读一个字符打一行
         *   [FD64] pipe read n=1，而且实测出现过命令行被串成 "pist" 的怪状；
         *   整块读 + 行内切分把这个环节彻底变成纯用户态逻辑。 */
        /* ★ v0.14.1 修（实测抓到的真缺陷）：这里**不能**把 `r <= 0` 一律当 EOF。
         *   内核 pipe 的**阻塞读**是"有界等待"（kernel/fd64.h FD64_PIPE_WAIT_MS = 30 s）：
         *   30 s 没有命令就返回 -EAGAIN（< 0），而不是 0。旧代码写的是 `if (r <= 0) sys_exit(0)`，
         *   于是"商店安静 30 s"（验收任务里就有 `wait 30000`）→ runner **自己退出** →
         *   之后任何 submit 都拿到 EOF（父侧 g_dead=1），串口出现
         *   `[STORE] submit FAILED cmd=search … dead=1` + `[STORE] FAILED stage=submit cmd=search`。
         *   实测证据（serialA.log）：`[FD64] pipe wait pid=27 fd=3 why=empty ticks=7502` →
         *   `[PROC64] exit pid=27`（27 = runner，fork 自 store 所以任务名也是 store）→ 下一帧 submit 失败。
         *   现在：r < 0 = 空等超时 -> **继续等**；r == 0 = 真 EOF（父进程没了）-> 才退。 */
        const long r = (long)read(rfd, chunk, (int)sizeof(chunk));
        if (r < 0) continue;            /* -EAGAIN：这一轮没命令，接着等（不是 EOF） */
        if (r == 0) sys_exit(0);        /* 父进程没了：跟着退 */
        for (long i = 0; i < r; i++) {
            const char c = chunk[i];
            if (c != '\n') {
                if (have < (int)sizeof(g_line) - 1) g_line[have++] = c;
                continue;
            }
            g_line[have] = 0;
            have = 0;
            if (!g_line[0]) continue;
            if (g_line[0] == 'q' && g_line[1] == 'u') sys_exit(0);      /* quit */

            /* 拆成 cmd / arg（命令最多两个词：update / list --json / install <name> / remove <name>） */
            int k = 0, i2 = 0;
            while (g_line[i2] && g_line[i2] != ' ' && k < (int)sizeof(cmd) - 1) cmd[k++] = g_line[i2++];
            cmd[k] = 0;
            k = 0;
            while (g_line[i2] == ' ') i2++;
            while (g_line[i2] && k < (int)sizeof(arg) - 1) arg[k++] = g_line[i2++];
            arg[k] = 0;

            /* ★ 回显：runner 到底把命令解析成什么（验收/排障的第一手证据） */
            printf("##ST-CMD %s %s\n", cmd, arg[0] ? arg : "-");
            (void)fflush(0);

            /* ★ v0.12.20：固定追加 --machine-progress —— vpm 会把每个阶段额外打一行
             *   `##ST-PROG <phase> <pct> <name>` 到 stdout（= 我们接着的这条 out pipe）。
             *   这就是**并发修复的落地**：商店不再去读 /var/lib/vpm/progress，
             *   一次盘都不用碰，vpm 写盘期间没有任何并发读者（原因见 st_vpm.c 文件头）。 */
            /* ★ v0.14.0：把 arg 按空格**拆成多个 argv 词元**再交给 vpm。
             *   之前整段 arg 只当一个参数：`list --json` 恰好只有一个词元所以看不出问题，
             *   但 `search --json --limit 24 --skip 0 <kw>` 若整段当一个参数，vpm 收到的是
             *   一个带空格的畸形参数（必挂）。拆词后两条命令的 argv 形态都正确：
             *     vpm list --json --machine-progress
             *     vpm search --json --limit 24 --skip 0 <kw> --machine-progress
             *   ★ 内部协议（##ST-DONE/##ST-PROG/##ST-PID/##ST-CMD）一个字都没改。 */
            static char mflag[] = "--machine-progress";
            static char toks[6][40];
            char* argv[10];
            int narg = 0;
            argv[narg++] = (char*)(unsigned long)ST_VPM_PATH;
            argv[narg++] = cmd;
            {
                int ti = 0, i3 = 0;
                while (arg[i3] && ti < (int)(sizeof(toks) / sizeof(toks[0]))) {
                    int k2 = 0;
                    while (arg[i3] == ' ') i3++;
                    if (!arg[i3]) break;
                    while (arg[i3] && arg[i3] != ' ' && k2 < (int)sizeof(toks[0]) - 1)
                        toks[ti][k2++] = arg[i3++];
                    toks[ti][k2] = 0;
                    ti++;
                }
                for (int t = 0; t < ti && narg < 8; t++) argv[narg++] = toks[t];
            }
            argv[narg++] = mflag;
            argv[narg] = 0;
            static char* envp[1];
            envp[0] = 0;

            const int pid = fork();
            if (pid == 0) {
                (void)sys_execve(ST_VPM_PATH, argv, envp);
                sys_exit(127);
            }
            /* 把 vpm 自己的 pid 也告诉父进程：这是**孙进程**的 pid（runner 才是子进程），
             * 父进程据此打 "[STORE] install name=X pid=<真正的 vpm pid>" —— 不拿 runner 的 pid 冒充。 */
            if (pid > 0) { printf("##ST-PID %d\n", pid); (void)fflush(0); }
            int status = 0;
            int code = -1;
            if (pid > 0) {
                (void)wait4(pid, &status, 0, 0);
                code = (status >> 8) & 0xFF;
            }
            printf(ST_DONE_TAG "%d\n", code);
            (void)fflush(0);
        }
    }
}

/* ==================== 父进程那一侧 ==================== */
int st_run_init(void) {
    int c2r[2], r2c[2];
    if (sys_pipe(c2r) != 0) { printf("[STORE] FAILED stage=pipe cmd rc=-1\n"); return -1; }
    if (sys_pipe(r2c) != 0) { printf("[STORE] FAILED stage=pipe out rc=-1\n"); (void)sys_close(c2r[0]); (void)sys_close(c2r[1]); return -1; }

    const int pid = fork();
    if (pid == 0) {
        /* runner：把 stdout 接到 r2c 写端，命令从 c2r 读端来 */
        (void)sys_close(c2r[1]);
        (void)sys_close(r2c[0]);
        (void)sys_dup2(r2c[1], 1);
        (void)sys_close(r2c[1]);
        runner_loop(c2r[0]);
        sys_exit(0);
    }
    (void)sys_close(c2r[0]);
    (void)sys_close(r2c[1]);
    if (pid < 0) {
        printf("[STORE] FAILED stage=fork runner rc=%d\n", pid);
        (void)sys_close(c2r[1]);
        (void)sys_close(r2c[0]);
        return -2;
    }
    g_cmd_fd = c2r[1];
    g_out_fd = r2c[0];
    g_runner = pid;
    const long nb = sys_nonblock(g_out_fd);
    printf("[STORE] runner pid=%d argv=%s nonblock=%d\n", pid, ST_VPM_PATH, (int)nb);
    (void)fflush(0);
    return 0;
}

/* ★ v0.14.1：命令在途计数（**取证用**，不改协议）。
 *   0 = 上一条命令已经收到 runner 的 `##ST-DONE`；1 = 还没收到就又 submit 了（管道竞争）。 */
static int g_inflight;

int st_run_submit_named(const char* line, const char* cmd) {
    const char* cn = (cmd && cmd[0]) ? cmd : "-";
    int n = 0;
    while (line[n]) n++;
    if (g_cmd_fd < 0 || g_dead) {
        /* fd 已经不可用（runner 没了）：也得留下**可诊断**的一行，而不是只说 FAILED */
        printf("[STORE] submit FAILED cmd=%s fd=%d len=%d wrote=%d errno=%d pending=%d dead=%d\n",
               cn, g_cmd_fd, n + 1, 0, 0, g_inflight, g_dead);
        (void)fflush(0);
        return -1;
    }
    /* ★ v0.14.1：**一次写完**（line + '\n' 同一个 write）。
     *   为什么要改：早先分两次写（先 line、再单独的 "\n"），而内核 pipe 的写是"有界等待"
     *   （kernel/fd64.h 的 FD64_PIPE_WAIT_MS）：第一次写把环形缓冲填到边界时，第二次那 1 字节
     *   的写会等 reader 排空；reader（runner）此刻正阻塞在 wait4 里等 vpm → 超时返回 0/-EAGAIN
     *   → `st_run_submit` 判失败 → 串口出现 `[STORE] FAILED stage=submit cmd=search`（偶发 1 次）。
     *   一次写完就不会有"半个命令 + 一个悬空的换行"这种中间态；短写仍按有界重试补完（协议不变：
     *   线上字节流依旧是 `<line>\n`）。 */
    char buf[192];
    if (n + 1 >= (int)sizeof buf) return -1;
    for (int i = 0; i < n; i++) buf[i] = line[i];
    buf[n] = '\n';
    const int want = n + 1;
    int off = 0, tries = 0;
    while (off < want) {
        const ssize_t w = write(g_cmd_fd, buf + off, (size_t)(want - off));
        if (w > 0) { off += (int)w; continue; }
        if (++tries > 3) break;                  /* 连续 EAGAIN：如实放弃并打点（下面那行） */
    }
    if (off != want) {
        printf("[STORE] submit FAILED cmd=%s fd=%d len=%d wrote=%d errno=%d pending=%d"
               " dead=%d tries=%d\n",
               cn, g_cmd_fd, want, off, errno, g_inflight, g_dead, tries);
        (void)fflush(0);
        return -1;
    }
    if (g_inflight) {
        /* 上一条还没 DONE：**不改协议**，只把它记下来（管道本身能缓冲，runner 处理完上一条就会读到） */
        printf("[STORE] submit overlap cmd=%s pending=%d\n", cn, g_inflight);
        (void)fflush(0);
    }
    g_inflight = 1;
    return 0;
}

int st_run_submit(const char* line) { return st_run_submit_named(line, "-"); }

/* 非阻塞读：把 out pipe 里现有的字节全读走，按行切分。
 *   * 内部协议行（##ST-DONE）→ 写 *code_out，不进日志；
 *   * 其它行 → 进日志（[STORE] vpm line "..."）+ 若是 search 命令则同时进 JSON 缓冲。
 * 返回处理的行数。
 *
 * ★ v0.14.0：JSON 缓冲只服务 `vpm search --json`（浏览态走落盘索引的分页读取，
 *   不再有 `list --json` 全量灌数组那条路）。行缓冲从 512 涨到 1024：
 *   一条 JSON 对象最长约 400 B（summary 96 + name 64 + 版本/类型/尺寸），
 *   缓冲区不够时**如实打** [STORE] vpm truncated bytes=<n>，不假装解析完整。 */
int st_run_poll(struct StApp* a, int* code_out) {
    static char acc[1024];
    static int acc_n = 0;
    static int acc_drop = 0;              /* 本行因缓冲不够被丢掉的字节数（如实记账） */
    int lines = 0;
    if (g_out_fd < 0 || !a) return 0;

    for (int guard = 0; guard < 8; guard++) {
        char buf[256];
        const ssize_t r = read(g_out_fd, buf, sizeof(buf));
        if (r <= 0) {
            if (r < 0) break;                       /* -EAGAIN：现在没数据 */
            g_dead = 1;                             /* 0 = EOF：runner 退了 */
            break;
        }
        for (ssize_t i = 0; i < r; i++) {
            const char c = buf[i];
            if (c == '\r') continue;
            if (c != '\n') {
                if (acc_n < (int)sizeof(acc) - 1) acc[acc_n++] = c;
                else acc_drop++;
                continue;
            }
            acc[acc_n] = 0;
            acc_n = 0;
            if (acc_drop > 0) {
                /* 一行超长：这一行解析必然不完整 —— 如实打点，绝不当作完整 JSON 用 */
                printf("[STORE] vpm truncated bytes=%d\n", acc_drop);
                (void)fflush(0);
                acc_drop = 0;
            }
            if (!acc[0]) continue;
            if (acc[0] == '#' && acc[1] == '#' && acc[2] == 'S') {
                /* 取标签**后面**那个十进制数（标签自己带 '-'，不能从行首开始扫数字，
                 * 否则 "##ST-DONE 0" 会把 ST-DONE 的连字符当成负号 —— 实测踩过） */
                const char* p = acc;
                while (*p && *p != ' ') p++;
                while (*p == ' ') p++;
                /* 标签是 "##ST-PID"/"##ST-DONE" —— 前 4 个字符 "##ST" 相同，
                 * 区别在第 6 个字符（下标 5）：'P' = PID，'D' = DONE。
                 * ★ 这里一度写成 acc[3]（恒为 'T'），结果每条命令都被自己的 PID 行
                 *   当成 DONE 提前收尾（实测 rc=28/30 = vpm 的 pid，lines=0）。 */
                const int tagged = (acc[3] == 'T' && acc[4] == '-');
                /* ★ v0.12.20：`##ST-PROG` 与 `##ST-PID` **前 6 个字符完全相同**（都是 "##ST-P"），
                 *   必须看第 7 个字符（下标 6）：'I' = PID / 'R' = PROG。
                 *   v0.12.19 在 ##ST-PID / ##ST-DONE 上踩过同一类坑（当时错用 acc[3]），
                 *   所以这里把四个标签的判定写成一行一张表的样子，别再用"前缀够像"当判据。 */
                const int is_pid  = tagged && acc[5] == 'P' && acc[6] == 'I';
                const int is_prog = tagged && acc[5] == 'P' && acc[6] == 'R';
                const int is_done = tagged && acc[5] == 'D';
                const int is_cmd  = tagged && acc[5] == 'C';
                if (is_prog) {
                    /* ##ST-PROG <phase> <pct> <name>：vpm 的机器可读进度。
                     * ★ 这条分支就是"商店不再读 /var/lib/vpm/progress"的落地点：
                     *   进度跟着 vpm 的 stdout 一起过来，**零磁盘访问**。 */
                    char ph[24]; int pct = -1; char nm[ST_NAME_MAX];
                    const char* q = p;
                    int i = 0;
                    while (*q && *q != ' ' && i < (int)sizeof(ph) - 1) ph[i++] = *q++;
                    ph[i] = 0;
                    while (*q == ' ') q++;
                    int any2 = 0, vv = 0;
                    while (*q >= '0' && *q <= '9') { vv = vv * 10 + (*q - '0'); q++; any2 = 1; }
                    if (any2) pct = vv;
                    while (*q == ' ') q++;
                    int j = 0;
                    while (*q && *q != ' ' && *q != '\n' && j < (int)sizeof(nm) - 1) nm[j++] = *q++;
                    nm[j] = 0;
                    (void)st_vpm_progress_feed(a, ph, pct, nm);
                    lines++;
                    continue;
                }
                int v = 0, any = 0, neg = 0;
                if (!is_cmd) {
                    if (*p == '-') { neg = 1; p++; }
                    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; any = 1; }
                }
                if (is_cmd) {
                    /* ##ST-CMD <cmd> <arg>：runner 回显它解析出的命令（排障第一手证据） */
                    while (*p == ' ') p++;
                    printf("[STORE] vpm child cmd=\"%s\"\n", p);
                    (void)fflush(0);
                    lines++;
                    continue;
                }
                if (!is_pid && !is_done) { lines++; continue; }   /* 不认识的协议行：忽略，不进日志 */
                if (is_pid) {
                    /* ##ST-PID <pid>：runner 转报的 vpm 孙进程 pid */
                    if (any) {
                        a->vcmd_pid = v;
                        if (a->vcmd == ST_CMD_INSTALL)
                            printf("[STORE] install name=%s pid=%d\n", a->vname, v);
                        else if (a->vcmd == ST_CMD_REMOVE)
                            printf("[STORE] remove name=%s pid=%d\n", a->vname, v);
                        else
                            printf("[STORE] vpm pid=%d\n", v);
                        (void)fflush(0);
                    }
                    lines++;
                    continue;
                }
                /* ##ST-DONE <code> */
                if (any && code_out) *code_out = neg ? -v : v;
                g_inflight = 0;                /* ★ 上一条命令真的收尾了（见 submit 的 pending=） */
                lines++;
                continue;
            }
            /* 真正的 vpm 输出行 */
            a->vcmd_lines++;
            /* JSON 只截 `vpm search --json` 的输出（v0.14.0：list --json 已整体删除） */
            if (a->vcmd == ST_CMD_SEARCH && a->vjson_n + acc_n + 2 < (int)sizeof(a->vjson)) {
                for (int k = 0; acc[k] && a->vjson_n + 1 < (int)sizeof(a->vjson); k++)
                    a->vjson[a->vjson_n++] = acc[k];
                a->vjson[a->vjson_n++] = '\n';
                a->vjson[a->vjson_n] = 0;
            }
            st_log(a, acc);
            printf("[STORE] vpm line \"%s\"\n", acc);
            lines++;
        }
    }
    return lines;
}

/* ==================== 进度文件（vpm 每个阶段覆盖写）==================== */
int st_vpm_progress_read(char* phase, int phasecap, int* pct) {
    if (phase && phasecap > 0) phase[0] = 0;
    if (pct) *pct = -1;
    const int fd = open("/var/lib/vpm/progress", O_RDONLY);
    if (fd < 0) return 0;
    char b[192];
    const ssize_t n = read(fd, b, sizeof(b) - 1);
    (void)close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    const char* s = b;
    if (s[0] == 'p' && s[1] == 'h' && s[2] == 'a') {
        s += 6;                                     /* "phase=" */
        int i = 0;
        while (s[i] && s[i] != ' ' && i < phasecap - 1) { if (phase) phase[i] = s[i]; i++; }
        if (phase) phase[i] = 0;
    }
    const char* q = b;
    while (*q && !(q[0] == 'p' && q[1] == 'c' && q[2] == 't' && q[3] == '=')) q++;
    if (*q && pct) {
        q += 4;
        int v = 0, any = 0;
        while (*q >= '0' && *q <= '9') { v = v * 10 + (*q - '0'); q++; any = 1; }
        if (any) *pct = v;
    }
    return 1;
}

void st_vpm_progress_reset(struct StApp* a) {
    a->phase[0] = 0;
    a->pct = -1;
    a->pct_raw = -1;
    a->nprog = 0;
    for (int i = 0; i < 16; i++) a->prog_seen[i] = -1;
}

/* ★ v0.12.20：真正的落点 —— 把一条进度（来自 `##ST-PROG` 管道行）记进 a。
 *   返回 1 = 有变化（调用方据此重画状态栏并打 [STORE] progress 行）。
 *   单调性同 v0.12.19：对外 a->pct = 见过的最大值，原值另存 pct_raw 供核对。 */
int st_vpm_progress_feed(struct StApp* a, const char* phase, int pct, const char* name) {
    int changed = 0;
    if (phase) {
        for (int i = 0; phase[i] || a->phase[i]; i++) { if (phase[i] != a->phase[i]) { changed = 1; break; } }
        for (int i = 0; i < (int)sizeof(a->phase) - 1; i++) {
            a->phase[i] = phase[i];
            if (!phase[i]) break;
        }
        a->phase[(int)sizeof(a->phase) - 1] = 0;
    }
    /* ★ v0.12.20：`##ST-PROG` 行里的 name **故意不用**。
     *   为什么（实测踩到）：vpm 在 main() 里打 `vp_progress("start", 0, cmd)` —— 那个 name
     *   是**命令名**（"remove"），于是 a->vname 被覆盖成 "remove"，收尾行变成
     *   `[STORE] remove done name=remove …`，R15 判据直接红。
     *   vname 属于"动作"（st_action_install/remove 设的包名），进度只能改 phase/pct。 */
    (void)name;
    if (pct >= 0) {
        a->pct_raw = pct;
        if (pct > a->pct) { a->pct = pct; changed = 1; }
        int seen = 0;
        for (int i = 0; i < a->nprog && i < 16; i++) if (a->prog_seen[i] == pct) seen = 1;
        if (!seen && a->nprog < 16) a->prog_seen[a->nprog++] = pct;
    }
    if (changed) a->prog_changed = 1;
    return changed;
}

/* 兼容入口：仍可从进度文件读一次（CLI/排障用）。**商店的帧循环不再调用它** ——
 * 那就是 v0.12.19 那个并发 Bug 的来源（每 150 ms 一次真实磁盘读）。 */
int st_vpm_progress_track(struct StApp* a, int* distinct) {
    char ph[24];
    int pct = -1;
    if (!st_vpm_progress_read(ph, (int)sizeof(ph), &pct)) return 0;
    const int changed = st_vpm_progress_feed(a, ph, pct, 0);
    if (distinct) *distinct = a->nprog;
    return changed;
}
