/* st_vpm.c - ★ v0.12.19：商店与 vpm 的**唯一** IPC（预 fork 的 runner + 两条管道 + 进度文件）
 *
 * 为什么不是"每次 install 现 fork 一次"：
 *   本内核的 fork 是**整页物理复制**，上限 256 页（≈1 MiB，见 kernel/proc64.cpp 的
 *   fork_max_pages）。商店自己映射了 2 MB 画布（shm）+ 1.1 MB 中文字库，早就超了 ——
 *   fork 会如实返回 -ENOMEM。所以 **runner 在加载字库/映射画布之前**就 fork 出来，
 *   之后所有 vpm 调用都发给它，由它（一个几乎空的进程）去 fork+exec vpm。
 *
 * 结构（两条管道，都是"父写子读/子写父读"的单向流）：
 *
 *   store ──cmd pipe──▶ runner ──fork+exec──▶ /bin/vpm list|install|remove
 *     ▲                                          │
 *     └──────────out pipe（vpm 的 stdout）◀──────┘
 *
 *   * vpm 的 stdout 直接就是 out pipe：runner 在 exec 前只 dup2 了 stdout，**vpm 一行都没改**；
 *   * runner 自己只在每条命令结束时写一行内部协议 `##ST-DONE <code>`，
 *     父进程把它截走（不上串口、不进日志），所以对用户来说看到的全是 vpm 自己的输出。
 *   * 进度不走管道：vpm 每个阶段覆盖写 /var/lib/vpm/progress（phase= pct= name=），
 *     商店直接读这个文件 —— 天然跨进程、原子覆盖、不需要额外协议。
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] runner pid=<n> argv=/bin/vpm
 *   [STORE] vpm spawn cmd=<list|install|remove> arg=<x>
 *   [STORE] vpm line "<vpm 的原话>"
 *   [STORE] vpm exit code=<n> lines=<n>
 */
#include "st.h"
#include <stdarg.h>
#include <unistd.h>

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
static char g_line[160];

/* ==================== runner（子进程那一侧）==================== */
static void runner_loop(int rfd) {
    static char cmd[32];
    static char arg[40];
    char chunk[64];
    int have = 0;                       /* g_line 里已有的字节数（跨 chunk 续行用） */
    g_line[0] = 0;
    for (;;) {
        /* ★ 一次读一整块（不是一字节一次）：一字节一次会让内核每读一个字符打一行
         *   [FD64] pipe read n=1，而且实测出现过命令行被串成 "pist" 的怪状；
         *   整块读 + 行内切分把这个环节彻底变成纯用户态逻辑。 */
        const long r = (long)read(rfd, chunk, (int)sizeof(chunk));
        if (r <= 0) sys_exit(0);        /* 父进程没了：跟着退 */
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

            char* argv[4];
            argv[0] = (char*)(unsigned long)ST_VPM_PATH;
            argv[1] = cmd;
            int narg = 2;
            if (arg[0]) { argv[2] = arg; narg = 3; }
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

int st_run_submit(const char* line) {
    if (g_cmd_fd < 0 || g_dead) return -1;
    int n = 0;
    while (line[n]) n++;
    const ssize_t w = write(g_cmd_fd, line, (size_t)n);
    const ssize_t w2 = write(g_cmd_fd, "\n", 1);
    if (w != n || w2 != 1) return -1;
    return 0;
}

/* 非阻塞读：把 out pipe 里现有的字节全读走，按行切分。
 *   * 内部协议行（##ST-DONE）→ 写 *code_out，不进日志；
 *   * 其它行 → 进日志（[STORE] vpm line "..."）+ 若是 list 命令则同时进 JSON 缓冲。
 * 返回处理的行数。 */
int st_run_poll(struct StApp* a, int* code_out) {
    static char acc[512];
    static int acc_n = 0;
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
                continue;
            }
            acc[acc_n] = 0;
            acc_n = 0;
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
                const int is_pid = tagged && (acc[5] == 'P');
                const int is_done = tagged && (acc[5] == 'D');
                const int is_cmd = tagged && (acc[5] == 'C');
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
                lines++;
                continue;
            }
            /* 真正的 vpm 输出行 */
            a->vcmd_lines++;
            if (a->vcmd == ST_CMD_LIST && a->vjson_n + acc_n + 2 < (int)sizeof(a->vjson)) {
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

/* 读一次进度并记录到 a（去重 + 单调性由调用方判定）。返回 1 = 有变化。
 * distinct = 已经见过的不同 pct 个数（验收判据要求 >= 3）。 */
int st_vpm_progress_track(struct StApp* a, int* distinct) {
    char ph[24];
    int pct = -1;
    if (!st_vpm_progress_read(ph, (int)sizeof(ph), &pct)) return 0;
    int changed = 0;
    /* ★ pct 对外是**单调不减**的（= 见过的最大值）：vpm 装多包时每个包都从 10 走到 100，
     *   原样显示会让进度条来回跳。原值另存 pct_raw 并逐条打出来（诚实、可核对）。 */
    if (pct >= 0) {
        a->pct_raw = pct;
        if (pct > a->pct) { a->pct = pct; changed = 1; }
    }
    for (int i = 0; ph[i] || a->phase[i]; i++) { if (ph[i] != a->phase[i]) { changed = 1; break; } }
    for (int i = 0; i < (int)sizeof(a->phase) - 1; i++) {
        a->phase[i] = ph[i];
        if (!ph[i]) break;
    }
    if (pct >= 0) {
        int seen = 0;
        for (int i = 0; i < a->nprog && i < 16; i++) if (a->prog_seen[i] == pct) seen = 1;
        if (!seen && a->nprog < 16) a->prog_seen[a->nprog++] = pct;
    }
    if (distinct) *distinct = a->nprog;
    return changed;
}
