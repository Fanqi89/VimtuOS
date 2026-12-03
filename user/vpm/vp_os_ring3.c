/* vp_os_ring3.c - vpm 的 ring3 后端：所有设备/内核交互只在这一层
 *
 * 约定一律照抄 user/store/vs_io.c（同一套 ABI，别处已经跑通）：
 *   * 文件 IO / mmap / statfs / stat / access / socket → `__v64_syscall(nr, ...)`（Linux 号段，返回 -errno）；
 *   * 目录枚举 → `__v64_int80(50/51/52, ...)`（自有 ABI，12 字节记录头）。内核没给这条做 Linux 号段。
 *
 * ==================== 依据（每条都去内核里查过，不是猜的） ====================
 *
 * ① open 的 flags 位（本文件 vp_open）
 *    kernel/fd64.h:95-103 定义的就是内核真正接受的那几位：
 *        FD64_O_RDONLY 0x0000 / FD64_O_WRONLY 0x0001 / FD64_O_RDWR 0x0002 /
 *        FD64_O_CREAT  0x0040 (= 八进制 0100) / FD64_O_TRUNC 0x0200 (= 八进制 01000) /
 *        FD64_O_APPEND 0x0400 (= 02000)
 *    kernel/fd64.cpp:400-433（fd64_prepare_64）用它们判"要不要建/能不能写目录"，
 *    kernel/fd64.cpp:516-582 用它们判 writable / O_TRUNC 落地。
 *    ★ 注意 vpm.h:244-247 的 VP_O_* 是 **vpm 自己的位掩码**（VP_O_CREAT=2、VP_O_TRUNC=4），
 *      与 Linux 的位值**数值不同**（Linux 的 2 是 O_RDWR！）。所以 vp_open 必须翻译一次，
 *      绝不把 VP_O_* 原样丢给内核（那会把"创建"变成"读写"、把"截断"变成别的）。
 *
 * ② rename —— **内核有，号是 82**（syscall 指令路径）
 *    kernel/syscall64.cpp:3795  case 82 → lx64_rename64（实现见 2114-2150）。
 *    同目录改名走 vfs64_rename64；跨目录移动走 fs64_rename_to64（改 parent+name，一次落盘）。
 *    ★★ 但它**不覆盖已存在的目标**：kernel/syscall64.cpp:2131-2137 明确
 *       "目标已存在：vfs64 不会覆盖（Linux 会覆盖）—— 如实返回 -EEXIST"。
 *       所以 vp_rename 在 ring3 **做不到** POSIX rename 的原子替换语义：
 *       vp_db_save 必须退化成 "写 installed.new → 独立读回校验 → unlink(installed) → rename(...)"，
 *       中间有一个极短窗口是"库文件不存在"（不是"库文件半新半旧"）。这个窗口必须写进报告/日志，
 *       绝不假装是原子替换。宿主后端（vp_os_host.c）用 MoveFileExA(MOVEFILE_REPLACE_EXISTING)，
 *       那里是真原子替换 —— 两个后端在这一条上**行为不同**，调用方只能依赖"最坏情况 = 临时缺失"。
 *
 * ③ stat(4) 的字段偏移（本文件 vp_stat）
 *    kernel/syscall64.cpp:1311-1322（lx64_fill_stat64_ex）：st_mode @ +24（u32）、st_size @ +48（u64），
 *    结构共 144 B。与 user/store/vs_io.c:206-228 用的偏移一致（那边也是 st[24..27] / st[48..51]）。
 *
 * ④ statfs(137)：kernel/syscall64.cpp:1226-1252（lx64_statfs_fill64）：
 *    f_bsize @ +8、f_bfree @ +24（u64，但只写低 32 位有效值），结构 120 B。照抄 vs_io.c:230-241。
 *
 * ⑤ sleep：**自有 ABI 号 5**（`int 0x80`，V64_NR_SLEEP_MS，见 user/lib/vimtu64.h:18；
 *    内核实现 kernel/syscall64.cpp:471-480，有调度器就真睡，否则 hlt 忙等）。
 *    Linux 号段里 35 是 nanosleep，也能用，但没必要绕。
 *
 * ⑥ 时钟：clock_gettime(228) 是**真实现**（kernel/syscall64.cpp:1705-1719，PIT tick + RTC 锚点，
 *    CLOCK_REALTIME=0 给 epoch 秒）；拿不到就退化成自有 ABI 的 ticks()（号 4，250 Hz）换算秒。
 *
 * ⑦ socket：41/socket、42/connect、44/send、45/recv、close 走 3
 *    （kernel/syscall64.cpp:3760-3764 的分派；connect 的 sockaddr_in 布局见 2482-2495：
 *      family 小端 2B、port **网络序** 2B、addr 4B 网络序字节）。用法与 user/tls/httpsprobe.c:229-248 同款。
 *
 * ⑧ vp_dns：够呛 —— 内核只有 socket 层，**没有** getaddrinfo / resolv 之类的东西
 *    （httpsprobe 的 getaddrinfo 来自 musl 的 libc，用户态自己做 UDP DNS 查询；
 *     本项目的 vpm 链的是 user/lib 这个极小运行时，没有 netdb）。
 *    所以 ring3 侧只做"点分十进制直通 + localhost 特判"，域名一律如实返回 -1 并写清原因。
 *    这不影响 file:// 源；http:// 源必须写成 IP（或以后在 vp_http.c 里另做一个 DNS 客户端）。
 */
#include "vimtu64.h"     /* __v64_syscall / __v64_int80 / V64_LX_* —— 只允许在这个文件里出现 */
#include "vpm.h"

/* 内核号段里 vimtu64.h 没列的那几个（来源见文件头注释 ②④⑤⑥⑦） */
#define VP_LX_MMAP        9
#define VP_LX_ACCESS     21
#define VP_LX_RENAME     82
#define VP_LX_MKDIR      83
#define VP_LX_STATFS    137
#define VP_LX_CLOCK_GETTIME 228
#define VP_LX_SOCKET     41
#define VP_LX_CONNECT    42
#define VP_LX_SEND       44
#define VP_LX_RECV       45

/* 内核单次 read/write 上限（kernel/syscall64.cpp:739 LX64_READ_MAX=4096、LX64_WRITE_MAX=1024） */
#define VP_SYS_READ_MAX   4096
#define VP_SYS_WRITE_MAX  1024

/* 目录枚举记录头（与 sdk/software-template/include/vimtu/dir64.c、vs_io.c:243-288 同款） */
#define VP_DIR_ENT_HDR    12
#define VP_DIR_ENT_MAX    44
#define VP_DIR_BATCH      (VP_DIR_ENT_MAX * 5)

/* ==================== 原始句柄封装 ==================== */
int vp_open(const char* path, int flags) {
    /* VP_O_* -> 内核 FD64_O_*（依据见文件头 ①）。VP_O_RDONLY 就是 0，不用翻译。 */
    int kf = 0;
    if (flags & VP_O_WRONLY) kf |= 0x1;      /* FD64_O_WRONLY */
    if (flags & VP_O_CREAT)  kf |= 0x40;     /* FD64_O_CREAT  = 0100 */
    if (flags & VP_O_TRUNC)  kf |= 0x200;    /* FD64_O_TRUNC  = 01000 */
    return (int)__v64_syscall(V64_LX_OPEN, (long)(unsigned long)path, kf, 0, 0, 0);
}

long vp_read(int fd, void* buf, long n) {
    /* 单次 read 上限 4096（内核直接拒 >4096 而不是截断），这里先夹住并如实少读，
     * 由调用方（vp_read_file / 各解析器）自己循环 —— 保持 read() 的"可能短读"语义。 */
    if (n > VP_SYS_READ_MAX) n = VP_SYS_READ_MAX;
    if (n < 0) n = 0;
    return __v64_syscall(V64_LX_READ, fd, (long)(unsigned long)buf, n, 0, 0);
}

long vp_write(int fd, const void* buf, long n) {
    long done = 0;
    if (!buf || n <= 0) return 0;
    /* 内核 write 单次上限 1024（超过直接 -EINVAL），所以 >1024 的写必须自己分块。
     * ★ 分块意味着"一次调用 = 多次 write()"，只有 ≤1024 字节的调用能保证整行原子
     *   （vp_log 的 640 B 缓冲正好在这个范围内）。 */
    while (done < n) {
        long chunk = n - done;
        if (chunk > VP_SYS_WRITE_MAX) chunk = VP_SYS_WRITE_MAX;
        const long w = __v64_syscall(V64_LX_WRITE, fd,
                                     (long)(unsigned long)((const unsigned char*)buf + done), chunk, 0, 0);
        if (w <= 0) return (done > 0) ? done : w;   /* 写一半也算失败，但已写的字节如实回报 */
        done += w;
    }
    return done;
}

/* ★ v0.14.0：按偏移读（系统调用 17 = pread64，内核 kernel/syscall64.cpp:2016 -> fs64_read_range64）。
 *   * **不动** fd 游标（Linux 语义），落盘索引的分页/搜索全靠它；
 *   * 内核单次上限 LX64_READ_MAX = 4096（超了内核**自己夹短**，不报错）——
 *     ★ 实测坑：`page --page-size 24` 一次要 4800 B，内核只给 4096，
 *       调用方若把"短读"当 IO 错就永远读不出第 1 页（v0.14.0 第一轮 P1-4a/5a 就是这么红的）。
 *     所以这里**替调用方循环**，语义与 POSIX pread 一致：**只有到 EOF 才可能短读**；
 *   * off < 0 直接拒（内核会把 off 截成 uint32，不能让它把"负偏移"变成"从 4 GiB 处读"）。 */
long vp_pread(int fd, void* buf, long len, long long off) {
    long done = 0;
    if (fd < 0 || !buf || len <= 0 || off < 0) return -22;      /* -EINVAL */
    while (done < len) {
        long chunk = len - done;
        long got;
        if (chunk > VP_SYS_READ_MAX) chunk = VP_SYS_READ_MAX;
        got = __v64_syscall(V64_LX_PREAD, (long)fd,
                            (long)(unsigned long)((unsigned char*)buf + done),
                            chunk, (long)(off + done), 0);
        if (got < 0) return (done > 0) ? done : got;      /* 读了一部分就先交代已读的 */
        if (got == 0) break;                              /* EOF */
        done += got;
        if (got < chunk) break;                           /* 短读 = 到文件尾 */
    }
    return done;
}

/* ★ v0.14.0：按偏移写 —— **内核没有 pwrite（18 号未实现）**，这里如实退化成 lseek+write：
 *   * 会移动 fd 游标（顺序写无所谓；随机写要靠调用方自己恢复）；
 *   * 不是原子写（内核 write 也没有跨块的原子性承诺）；
 *   * 落盘索引构建只用"顺序追加 + 末尾回填头"这一种写法，正好落在公共子集里。 */
long vp_pwrite(int fd, const void* buf, long len, long long off) {
    if (fd < 0 || !buf || off < 0) return -22;
    const long s = __v64_syscall(V64_LX_LSEEK, (long)fd, (long)off, 0 /*SEEK_SET*/, 0, 0);
    if (s < 0) return s;
    return vp_write(fd, buf, len);
}

int vp_close(int fd) { return (int)__v64_syscall(V64_LX_CLOSE, fd, 0, 0, 0, 0); }

int vp_unlink(const char* path) {
    return (int)__v64_syscall(V64_LX_UNLINK, (long)(unsigned long)path, 0, 0, 0, 0);
}

int vp_mkdir(const char* path, int mode) {
    (void)mode;                              /* 内核 mkdir(83) 只认路径，权限由 vfs64 定，如实忽略 */
    return (int)__v64_syscall(VP_LX_MKDIR, (long)(unsigned long)path, 0755, 0, 0, 0);
}

/* 删空目录：rmdir(84)，内核 kernel/syscall64.cpp:3797（lx64_rmdir64）有真实现。
 * 非空目录会返回 -ENOTEMPTY —— 那意味着"里面还有别人的文件"，调用方必须如实计数。 */
int vp_rmdir(const char* path) {
    return (int)__v64_syscall(84, (long)(unsigned long)path, 0, 0, 0, 0);
}

/* 依据见文件头 ②：内核有 rename(82)，但**目标已存在时返回 -EEXIST**，不做原子替换。 */
int vp_rename(const char* from, const char* to) {
    return (int)__v64_syscall(VP_LX_RENAME, (long)(unsigned long)from, (long)(unsigned long)to, 0, 0, 0);
}

int vp_stat(const char* path, struct VpStat* st) {
    unsigned char raw[144];                  /* x86_64 struct stat = 144 B */
    if (!st) return -22;
    const long rc = __v64_syscall(V64_LX_STAT, (long)(unsigned long)path, (long)(unsigned long)raw, 0, 0, 0);
    if (rc < 0) return (int)rc;
    const unsigned int mode = (unsigned int)raw[24] | ((unsigned int)raw[25] << 8) |
                              ((unsigned int)raw[26] << 16) | ((unsigned int)raw[27] << 24);
    long long size = 0;
    for (int i = 7; i >= 0; i--) size = (size << 8) | (long long)raw[48 + i];   /* st_size @ +48，小端 */
    st->size = size;
    st->kind = ((mode & 0xF000u) == 0x4000u) ? VP_KIND_DIR : VP_KIND_FILE;
    return 0;
}

int vp_exists(const char* path) {
    /* access(21)：F_OK 语义 —— 权限不足也算"存在" */
    return (__v64_syscall(VP_LX_ACCESS, (long)(unsigned long)path, 0, 0, 0, 0) == 0) ? 1 : 0;
}

int vp_isdir(const char* path) {
    struct VpStat st;
    if (vp_stat(path, &st) != 0) return 0;
    return (st.kind == VP_KIND_DIR) ? 1 : 0;
}

long long vp_free_bytes(const char* path) {
    unsigned char sb[120];
    for (int i = 0; i < 120; i++) sb[i] = 0;
    if (__v64_syscall(VP_LX_STATFS, (long)(unsigned long)path, (long)(unsigned long)sb, 0, 0, 0) < 0) return -1;
    const long long bsize = (long long)(sb[8] | ((unsigned)sb[9] << 8) | ((unsigned)sb[10] << 16) |
                                         ((unsigned)sb[11] << 24));
    const long long bfree = (long long)(sb[24] | ((unsigned)sb[25] << 8) | ((unsigned)sb[26] << 16) |
                                         ((unsigned)(unsigned long)sb[27] << 24));
    if (bsize <= 0) return -1;
    return bsize * bfree;
}

void* vp_map(long len) {
    if (len <= 0) return (void*)0;
    /* prot=3（READ|WRITE）、flags=0x22（MAP_PRIVATE|MAP_ANONYMOUS）、fd=-1：与 vs_io.c:375-380 同参数 */
    const long rc = __v64_syscall(VP_LX_MMAP, 0, len, 3, 0x22, -1);
    if (rc < 0) return (void*)0;
    return (void*)(unsigned long)rc;
}

/* ==================== 目录枚举（自有 ABI 50/51/52） ====================
 * 内核一次给一批（记录头 12 B + 名字 + 1 B NUL）；这里照 vs_io.c 的做法缓存一批。
 * 线程/重入：单进程单线程（vpm.h 的全局状态就是按这个前提设计的），只保留一个活动游标，
 * 打开第二个目录会先关掉上一个 —— 与 vs_dir_open 行为一致，不假装支持嵌套枚举。 */
static char g_dirbuf[VP_DIR_BATCH];
static int g_dirlen, g_diroff, g_dirfd = -1;

int vp_dir_open(const char* path) {
    if (g_dirfd >= 0) { (void)__v64_int80(52, g_dirfd, 0, 0, 0); g_dirfd = -1; }
    const long rc = __v64_int80(50, (long)(unsigned long)path, 0, 0, 0);
    if (rc < 0) return (int)rc;
    g_dirfd = (int)rc;
    g_dirlen = 0;
    g_diroff = 0;
    return g_dirfd;
}

int vp_dir_next(int fd, char* name, int cap, int* kind, long long* size) {
    if (fd < 0 || !name || cap <= 0) return -22;
    if (g_diroff >= g_dirlen) {
        const long got = __v64_int80(51, fd, (long)(unsigned long)g_dirbuf, VP_DIR_BATCH, 0);
        if (got < 0) return (int)got;
        if (got == 0) { g_dirlen = 0; g_diroff = 0; return 0; }
        g_dirlen = (int)got;
        g_diroff = 0;
    }
    const char* rec = g_dirbuf + g_diroff;
    const unsigned nl = (unsigned)((unsigned char)rec[0] | ((unsigned char)rec[1] << 8));
    if (nl == 0 || nl > 31) return -22;                 /* 单段上限 31 B（VimtuFS2） */
    unsigned n = nl;
    if ((int)n > cap - 1) n = (unsigned)(cap - 1);       /* 名字被截断（调用方的 cap 太小） */
    for (unsigned i = 0; i < n; i++) name[i] = rec[VP_DIR_ENT_HDR + i];
    name[n] = 0;
    if (kind) *kind = (rec[2] == 2) ? VP_KIND_DIR : VP_KIND_FILE;
    if (size) {
        const unsigned sz = (unsigned char)rec[4] | ((unsigned)rec[4 + 1] << 8) |
                            ((unsigned)rec[5 + 1] << 16) | ((unsigned)rec[6 + 1] << 24);
        *size = (long long)sz;
    }
    g_diroff += (int)(VP_DIR_ENT_HDR + nl + 1);
    return 1;
}

int vp_dir_close(int fd) {
    if (fd < 0) return -9;
    if (fd == g_dirfd) g_dirfd = -1;
    return (int)__v64_int80(52, fd, 0, 0, 0);
}

/* ==================== 整文件读写 ==================== */
int vp_read_file(const char* path, unsigned char* buf, int cap) {
    const int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return -1;
    int total = 0;
    for (;;) {
        if (total >= cap) { (void)vp_close(fd); return -2; }   /* 超 cap：不静默截断 */
        const long got = vp_read(fd, buf + total, (long)(cap - total));
        if (got < 0) { (void)vp_close(fd); return -1; }
        if (got == 0) break;
        total += (int)got;
    }
    (void)vp_close(fd);
    return total;
}

int vp_write_file(const char* path, const unsigned char* buf, int len) {
    const int fd = vp_open(path, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd < 0) return fd;
    int off = 0;
    while (off < len) {
        int chunk = len - off;
        if (chunk > 1024) chunk = 1024;              /* 与 user/lib write() 的分块口径一致 */
        const long w = vp_write(fd, buf + off, (long)chunk);
        if (w <= 0) { (void)vp_close(fd); return (int)(w ? w : -5); }
        off += (int)w;
    }
    (void)vp_close(fd);
    return 0;
}
/* ==================== 网络 ==================== */
int vp_tcp_connect(const char* host, int port, char* err, int errcap) {
    char ip[64];
    ip[0] = 0;
    if (vp_dns(host, ip, (int)sizeof(ip), err, errcap) != 0) return -1;
    if (port <= 0 || port > 65535) {
        vp_fmt(err, errcap, "bad port %d", port);
        return -1;
    }
    const int fd = (int)__v64_syscall(VP_LX_SOCKET, 2 /*AF_INET*/, 1 /*SOCK_STREAM*/, 0, 0, 0);
    if (fd < 0) {
        vp_fmt(err, errcap, "socket errno=%d", -fd);
        return -1;
    }
    /* sockaddr_in 16 B：family 小端、port 网络序、addr 4 字节网络序（文件头 ⑦） */
    unsigned char sa[16];
    for (int i = 0; i < 16; i++) sa[i] = 0;
    sa[0] = 2; sa[1] = 0;
    sa[2] = (unsigned char)((port >> 8) & 0xFF);
    sa[3] = (unsigned char)(port & 0xFF);
    /* vp_dns 已经保证 ip 是 a.b.c.d，这里只做字节拆分（不重复校验，也不猜） */
    int oct[4] = { 0, 0, 0, 0 };
    int oi = 0;
    for (int i = 0; ip[i] && oi < 4; i++) {
        const char c = ip[i];
        if (c >= '0' && c <= '9') oct[oi] = oct[oi] * 10 + (c - '0');
        else if (c == '.') oi++;
        else { oi = 4; break; }
    }
    if (oi != 3) {
        (void)__v64_syscall(V64_LX_CLOSE, fd, 0, 0, 0, 0);
        vp_fmt(err, errcap, "bad ip %s", ip);
        return -1;
    }
    for (int i = 0; i < 4; i++) sa[4 + i] = (unsigned char)(oct[i] & 0xFF);
    const long rc = __v64_syscall(VP_LX_CONNECT, fd, (long)(unsigned long)sa, 16, 0, 0);
    if (rc < 0) {
        vp_fmt(err, errcap, "connect %s:%d errno=%d", ip, port, -(int)rc);
        (void)__v64_syscall(V64_LX_CLOSE, fd, 0, 0, 0, 0);
        return -1;
    }
    return fd;
}

long vp_net_send(int fd, const void* buf, long n) {
    if (fd < 0 || !buf || n <= 0) return -1;
    /* sendto 的第 5 参数（目标地址）传 0 = 用 connect 定下的对端 */
    return __v64_syscall(VP_LX_SEND, fd, (long)(unsigned long)buf, n, 0, 0);
}

long vp_net_recv(int fd, void* buf, long n) {
    if (fd < 0 || !buf || n <= 0) return -1;
    return __v64_syscall(VP_LX_RECV, fd, (long)(unsigned long)buf, n, 0, 0);
}

int vp_net_close(int fd) {
    if (fd < 0) return -9;
    return (int)__v64_syscall(V64_LX_CLOSE, fd, 0, 0, 0, 0);   /* close(3) 认得 socket handle */
}

/* ring3 只有"点分十进制直通"（依据见文件头 ⑧）。
 * localhost 特判成 127.0.0.1：这是唯一一个不需要 DNS 就能确定的"名字"。 */
int vp_dns(const char* host, char* ip_out, int cap, char* err, int errcap) {
    int oct[4], oi = 0, cur = 0, digits = 0;
    if (!host || !host[0] || !ip_out || cap <= 0) {
        vp_fmt(err, errcap, "dns: empty host");
        return -1;
    }
    if (vp_streq(host, "localhost")) {
        if (vp_strcpy_cap(ip_out, cap, "127.0.0.1") != 0) {
            vp_fmt(err, errcap, "dns: ip buffer too small");
            return -1;
        }
        return 0;
    }
    for (int i = 0;; i++) {
        const char c = host[i];
        if (c == '.' || c == 0) {
            if (!digits || oi >= 4) break;                 /* 空段/段太多 = 不是 IPv4 */
            oct[oi++] = cur;
            cur = 0;
            digits = 0;
            if (c == 0) {
                if (oi != 4) break;
                for (int k = 0; k < 4; k++) {
                    if (oct[k] < 0 || oct[k] > 255) {
                        vp_fmt(err, errcap, "dns: bad octet in %s", host);
                        return -1;
                    }
                }
                if (vp_strcpy_cap(ip_out, cap, host) != 0) {
                    vp_fmt(err, errcap, "dns: ip buffer too small");
                    return -1;
                }
                return 0;
            }
            continue;
        }
        if (c < '0' || c > '9') break;
        cur = cur * 10 + (c - '0');
        if (cur > 255 || ++digits > 3) break;
    }
    /* 不是 IPv4 字面量：ring3 没有解析器，如实报"只支持 IP"，绝不编一个地址出来 */
    vp_fmt(err, errcap, "dns: no resolver in ring3, use a dotted IPv4 (host=%s)", host);
    return -1;
}

/* ==================== 时钟 / 睡眠 ==================== */
long long vp_now(void) {
    unsigned char ts[16];
    for (int i = 0; i < 16; i++) ts[i] = 0;
    /* clock_gettime(CLOCK_REALTIME=0, ts)：真实现（PIT tick + RTC 锚点），tv_sec 在 +0 */
    if (__v64_syscall(VP_LX_CLOCK_GETTIME, 0, (long)(unsigned long)ts, 0, 0, 0) == 0) {
        long long sec = 0;
        for (int i = 7; i >= 0; i--) sec = (sec << 8) | (long long)ts[i];
        return sec;
    }
    /* 退路：自有 ABI 的 ticks()（号 4，250 Hz）—— 秒数是"开机以来的秒"，不是 epoch，
     * 但只要 RTC 读不出来就没有任何办法给出 epoch；这里如实返回单调秒，绝不编日期。 */
    {
        const long t = __v64_int80(4, 0, 0, 0, 0);
        if (t < 0) return 0;
        return (long long)(t / 250);
    }
}

void vp_sleep_ms(int ms) {
    if (ms <= 0) return;
    (void)__v64_int80(5, (long)ms, 0, 0, 0);   /* 自有 ABI 号 5 = sleep_ms */
}
/* ==================== ★ v0.12.20（工程三）：文件锁 / 进程原语 ====================
 * 依据（都去内核里查过，不是猜的）：
 *   ⑨ flock = **73 号**（syscall 指令路径，kernel/syscall64.cpp 的 case 73 ->
 *      kernel/flock64.cpp）。op 位与 Linux 同值：SH=1 EX=2 NB=4 UN=8。
 *      冲突（别人拿着）返回 -11；带 NB 立刻返回，不带 NB 内核有界等 30 s。
 *      ★ 内核按 **pid** 记属主，fork 出来的子进程**不继承**（见 flock64.h ①）。
 *   ⑩ fork=57 / exit_group=231 / wait4=61 / getpid=39（syscall 指令路径，
 *      kernel/syscall64.cpp 的 case 57/231/61/39）。wait4 是**真阻塞**（v0.7.7 起）。
 */
#define VP_LX_FLOCK      73
#define VP_LX_FORK       57
#define VP_LX_EXIT_GROUP 231
#define VP_LX_WAIT4      61
#define VP_LX_GETPID     39

int vp_flock(int fd, int op) {
    return (int)__v64_syscall(VP_LX_FLOCK, (long)fd, (long)op, 0, 0, 0);
}

int vp_fork(void) {
    return (int)__v64_syscall(VP_LX_FORK, 0, 0, 0, 0, 0);
}

int vp_waitpid(int pid, int* status) {
    return (int)__v64_syscall(VP_LX_WAIT4, (long)pid, (long)status, 0, 0, 0);
}

void vp_exit_now(int code) {
    (void)__v64_syscall(VP_LX_EXIT_GROUP, (long)code, 0, 0, 0, 0);
    for (;;) { }                              /* 退出失败也绝不回落到调用方 */
}

int vp_getpid(void) {
    return (int)__v64_syscall(VP_LX_GETPID, 0, 0, 0, 0, 0);
}

/* 事务锁：<root>/var/lib/vpm/lock。
 * ★ 必须**以可写方式打开并一直持有 fd**：本内核的 flock 归属 pid，close(fd) 会放锁
 *   （flock64_on_close64）。所以这个 fd **不能**用完就关 —— 它同时是"我还活着"的凭证。 */
int vp_lock_acquire(int mode, int nb) {
    char path[VP_MAX_PATH];
    if (vp_path(path, (int)sizeof(path), g_root, VP_FILE_LOCK) != 0) return -VP_E_IO;
    int fd = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
    if (fd < 0) {
        /* 打不开就退化成"目录不存在"——先建目录再试一次（同 vp_progress 的口径） */
        (void)vp_mkdir(VP_DIR_STATE, 0755);
        fd = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
        if (fd < 0) return -VP_E_IO;
    }
    const int rc = vp_flock(fd, mode | (nb ? VP_LOCK_NB : 0));
    if (rc != 0) { (void)vp_close(fd); return (rc < 0) ? rc : -VP_E_IO; }
    return fd;
}

void vp_lock_release(int h) {
    if (h < 0) return;
    (void)vp_flock(h, VP_LOCK_UN);
    (void)vp_close(h);
}

/* fcntl(72) 的记录锁：struct flock 按**字节**自己铺（x86_64 布局，32 B）——
 *   +0 short l_type / +2 short l_whence / +8 off_t l_start / +16 off_t l_len / +24 pid_t l_pid
 * 不用 C 的 struct 是为了不依赖编译器对齐/ABI 细节（本文件里所有结构都是这么处理的）。 */
int vp_fcntl_lock(int fd, int cmd, int type, int* out_type, int* out_pid) {
    unsigned char b[32];
    for (int i = 0; i < 32; i++) b[i] = 0;
    b[0] = (unsigned char)(type & 0xFF);
    b[1] = (unsigned char)((type >> 8) & 0xFF);
    /* l_whence = SEEK_SET(0)、l_start = 0、l_len = 0 = 整文件锁 */
    const long r = __v64_syscall(72, (long)fd, (long)cmd, (long)(unsigned long)b, 0, 0);
    if (r != 0) return (int)r;
    if (cmd == VP_F_GETLK) {
        if (out_type) *out_type = (int)(int16_t)(unsigned)(b[0] | ((unsigned)b[1] << 8));
        if (out_pid)  *out_pid  = (int)(unsigned)((unsigned)b[24] | ((unsigned)b[25] << 8) |
                                                 ((unsigned)b[26] << 16) | ((unsigned)b[27] << 24));
    }
    return 0;
}
