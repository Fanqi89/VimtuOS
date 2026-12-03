/* vp_os_host.c - vpm 的**宿主**后端（mingw gcc，给 tests/vpm_host_test.py 用）
 *
 * 与 vp_os_ring3.c 是同一批函数的另一份实现：签名/返回值语义逐条对齐（vpm.h 242-282 行），
 * 但底层换成 Win32 + CRT。**这个文件允许用 libc**（只有它允许）：
 * 宿主侧不需要控制二进制大小，也不需要担心 16 KiB 用户栈。
 *
 * 与 ring3 后端的唯一**行为差异**（必须知道，否则测试会"在 Windows 上过、在系统里挂"）：
 *   vp_rename：这里用 MoveFileExA(MOVEFILE_REPLACE_EXISTING) = **真原子替换**；
 *              ring3 的 rename(82) **不覆盖已存在目标**（返回 -EEXIST），
 *   所以调用方（vp_db_save）只能依赖两者的**公共子集**："目标可能临时不存在"。
 *
 * 编译：gcc -std=c11 -O1 -Wall -Wextra -I user\vpm -c user\vpm\vp_os_host.c
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <sys/stat.h>   /* _S_IREAD / _S_IWRITE（mingw 放在这儿，不在 <fcntl.h> 里） */
#include <errno.h>
#include <fcntl.h>
#include <direct.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "vpm.h"

/* ==================== 小工具 ==================== */
/* CRT 失败 -> 负 errno（vpm.h 的错误码口径是"0/负值"，绝不用 -1 混过去） */
static int h_neg_errno(void) {
    const int e = errno;
    return (e > 0) ? -e : -1;
}

/* Win32 失败 -> 负 errno（只映射宿主侧真正会用到的那几个） */
static int h_neg_lasterror(void) {
    switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:  return -ENOENT;
        case ERROR_ACCESS_DENIED:   return -EACCES;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:  return -EEXIST;
        case ERROR_DISK_FULL:       return -ENOSPC;
        default:                    return -1;
    }
}

/* 目录枚举的槽（Win32 的 HANDLE 是 64 位指针，不能直接塞进 int fd）。
 * pending：FindFirstFileA 已经把"第一条"读进 first 了（Win32 的 API 就是这样），
 * 必须缓存下来，否则第一条会被 FindNextFileA 跳过 —— 这是把 Win32 枚举包成
 * readdir 语义时最容易丢条的地方。 */
#define H_DIR_SLOTS 8
static struct {
    HANDLE          h;
    WIN32_FIND_DATAA first;
    int             used;
    int             pending;
} g_dirs[H_DIR_SLOTS];

/* socket 槽：同理，SOCKET 是 UINT_PTR */
#define H_SOCK_SLOTS 8
static SOCKET g_socks[H_SOCK_SLOTS];
static int    g_sock_used[H_SOCK_SLOTS];
#define H_SOCK_FD_BASE 300

/* WSAStartup 只做一次（进程级）；g_wsa_state: 0 未做 / 1 成功 / -1 失败 */
static int g_wsa_state = 0;
static int h_wsa(void) {
    if (g_wsa_state == 0) {
        WSADATA w;
        memset(&w, 0, sizeof w);
        g_wsa_state = (WSAStartup(MAKEWORD(2, 2), &w) == 0) ? 1 : -1;
    }
    return (g_wsa_state > 0) ? 0 : -1;
}

/* ==================== 文件 ==================== */
int vp_open(const char* path, int flags) {
    /* VP_O_* -> CRT 的 _O_*（数值见 user/lib/fcntl.h / mingw <fcntl.h>：
     * _O_WRONLY=1 / _O_CREAT=0x100 / _O_TRUNC=0x200；与内核的 0x40/0x200 不同，所以必须翻译） */
    int f = _O_RDONLY;
    if (flags & VP_O_WRONLY) f = _O_WRONLY;
    if (flags & VP_O_CREAT)  f |= _O_CREAT;
    if (flags & VP_O_TRUNC)  f |= _O_TRUNC;
    /* 第三个参数（pmode）只在 _O_CREAT 时才被用；CRT 里传了也无害 */
    const int fd = _open(path, f | _O_BINARY, _S_IREAD | _S_IWRITE);
    return (fd < 0) ? h_neg_errno() : fd;
}

long vp_read(int fd, void* buf, long n) {
    if (fd < 0 || !buf || n <= 0) return 0;
    unsigned int want = (n > 0x40000000L) ? 0x40000000u : (unsigned int)n;
    const int got = _read(fd, buf, want);
    return (got < 0) ? (long)h_neg_errno() : (long)got;
}

long vp_write(int fd, const void* buf, long n) {
    long done = 0;
    if (fd < 0 || !buf || n <= 0) return 0;
    while (done < n) {
        long chunk = n - done;
        if (chunk > 0x40000000L) chunk = 0x40000000L;
        const int w = _write(fd, (const unsigned char*)buf + done, (unsigned int)chunk);
        if (w <= 0) return (done > 0) ? done : (long)h_neg_errno();
        done += w;
    }
    return done;
}

/* ★ v0.14.0：按偏移读/写（与 vp_os_ring3.c 同名同签名，行为差异如实标注）。
 *   宿主侧没有可靠的 pread（mingw 的实现要看 CRT 版本），所以统一用
 *   _lseeki64 + _read/_write 实现 —— 会移动 fd 游标，但本进程没有第二个读者
 *   （vpm_host_test 是单进程单线程）。ring3 侧也是同一套"游标会动"的公共子集
 *   （内核只有 pread64、没有 pwrite），所以调用方看到的行为是一致的。 */
long vp_pread(int fd, void* buf, long len, long long off) {
    long done = 0;
    if (fd < 0 || !buf || len <= 0 || off < 0) return -EINVAL;
    if (_lseeki64(fd, (__int64)off, 0 /* SEEK_SET */) < 0) return h_neg_errno();
    /* 与 ring3 后端同一语义：循环到读满或 EOF（**短读只可能发生在文件尾**）。 */
    while (done < len) {
        long chunk = len - done;
        int got;
        if (chunk > 0x40000000L) chunk = 0x40000000L;
        got = _read(fd, (unsigned char*)buf + done, (unsigned int)chunk);
        if (got < 0) return (done > 0) ? done : (long)h_neg_errno();
        if (got == 0) break;
        done += got;
        if (got < chunk) break;
    }
    return done;
}

long vp_pwrite(int fd, const void* buf, long len, long long off) {
    if (fd < 0 || !buf || len <= 0 || off < 0) return -EINVAL;
    if (_lseeki64(fd, (__int64)off, 0 /* SEEK_SET */) < 0) return h_neg_errno();
    return vp_write(fd, buf, len);
}

int vp_close(int fd) { return (_close(fd) == 0) ? 0 : h_neg_errno(); }

int vp_unlink(const char* path) { return (_unlink(path) == 0) ? 0 : h_neg_errno(); }

int vp_mkdir(const char* path, int mode) {
    (void)mode;                                 /* Windows 没有 POSIX 权限位；如实忽略 */
    return (_mkdir(path) == 0) ? 0 : h_neg_errno();
}

/* 删空目录：Windows 的 _rmdir（与内核 rmdir(84) 语义一致：非空失败）。 */
int vp_rmdir(const char* path) { return (_rmdir(path) == 0) ? 0 : h_neg_errno(); }

/* ★ 真原子替换：MoveFileExA 带 MOVEFILE_REPLACE_EXISTING 时，目标存在也会被换掉
 *   （MoveFileA 会失败，必须用 Ex）。跨卷会退化成复制+删除 —— 本项目所有 rename
 *   都在同一个 /var/lib/vpm 目录里，不会踩到这条。 */
int vp_rename(const char* from, const char* to) {
    if (!from || !to) return -EINVAL;
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) return 0;
    return h_neg_lasterror();
}

int vp_stat(const char* path, struct VpStat* st) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!st) return -EINVAL;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return h_neg_lasterror();
    st->size = ((long long)d.nFileSizeHigh << 32) | (long long)d.nFileSizeLow;
    st->kind = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? VP_KIND_DIR : VP_KIND_FILE;
    return 0;
}

int vp_exists(const char* path) {
    return (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
}

int vp_isdir(const char* path) {
    const DWORD a = GetFileAttributesA(path);
    if (a == INVALID_FILE_ATTRIBUTES) return 0;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
}

long long vp_free_bytes(const char* path) {
    char full[MAX_PATH];
    DWORD n = GetFullPathNameA(path ? path : ".", (DWORD)sizeof(full), full, NULL);
    if (n == 0 || n >= (DWORD)sizeof(full)) return -1;
    /* 取盘根（"C:\"）—— GetDiskFreeSpaceExA 要的是卷，不是文件/目录 */
    char root[4] = { full[0], ':', '\\', 0 };
    if (full[1] != ':') root[0] = 0;             /* 相对路径/UNC：交给当前盘 */
    ULARGE_INTEGER avail;
    avail.QuadPart = 0;
    if (!GetDiskFreeSpaceExA(root[0] ? root : NULL, &avail, NULL, NULL)) return -1;
    return (long long)avail.QuadPart;
}

void* vp_map(long len) {
    if (len <= 0) return 0;
    /* calloc 而不是 malloc：vpm 的池/表都假定"映射出来是 0"（ring3 的 mmap 也是 0 页） */
    return calloc(1, (size_t)len);
}

/* ==================== 目录枚举 ==================== */
int vp_dir_open(const char* path) {
    char pat[MAX_PATH];
    size_t pl;
    int slot = -1;
    HANDLE h;
    if (!path) return -EINVAL;
    for (int i = 0; i < H_DIR_SLOTS; i++) if (!g_dirs[i].used) { slot = i; break; }
    if (slot < 0) return -EMFILE;                /* 槽满：不静默复用别人的句柄 */
    pl = strlen(path);
    if (pl + 3 >= sizeof pat) return -ENAMETOOLONG;
    memcpy(pat, path, pl);
    if (pl > 0 && path[pl - 1] != '\\' && path[pl - 1] != '/') {
        pat[pl] = '\\';
        pat[pl + 1] = 0;
    }
    strncat(pat, "*", sizeof(pat) - strlen(pat) - 1);
    memset(&g_dirs[slot].first, 0, sizeof g_dirs[slot].first);
    h = FindFirstFileA(pat, &g_dirs[slot].first);
    if (h == INVALID_HANDLE_VALUE) {
        memset(&g_dirs[slot].first, 0, sizeof g_dirs[slot].first);
        return h_neg_lasterror();
    }
    g_dirs[slot].h = h;
    g_dirs[slot].used = 1;
    g_dirs[slot].pending = 1;                    /* 第一条已经拿到，等 next 取走 */
    return slot;
}

int vp_dir_next(int fd, char* name, int cap, int* kind, long long* size) {
    WIN32_FIND_DATAA d;
    if (fd < 0 || fd >= H_DIR_SLOTS || !g_dirs[fd].used) return -EBADF;
    if (!name || cap <= 0) return -EINVAL;
    for (;;) {
        if (g_dirs[fd].pending) {
            d = g_dirs[fd].first;                /* 首条：FindFirstFileA 已经填好了 */
            g_dirs[fd].pending = 0;
        } else {
            memset(&d, 0, sizeof d);
            if (!FindNextFileA(g_dirs[fd].h, &d)) {
                if (GetLastError() == ERROR_NO_MORE_FILES) return 0;
                return h_neg_lasterror();
            }
        }
        if (strcmp(d.cFileName, ".") == 0 || strcmp(d.cFileName, "..") == 0) continue;
        {
            const size_t l = strlen(d.cFileName);
            const size_t n = (l > (size_t)(cap - 1)) ? (size_t)(cap - 1) : l;
            memcpy(name, d.cFileName, n);
            name[n] = 0;
        }
        if (kind) *kind = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? VP_KIND_DIR : VP_KIND_FILE;
        if (size) *size = ((long long)d.nFileSizeHigh << 32) | (long long)d.nFileSizeLow;
        return 1;
    }
}

int vp_dir_close(int fd) {
    if (fd < 0 || fd >= H_DIR_SLOTS) return -EBADF;
    if (!g_dirs[fd].used) return -EBADF;
    FindClose(g_dirs[fd].h);
    g_dirs[fd].h = INVALID_HANDLE_VALUE;
    g_dirs[fd].used = 0;
    g_dirs[fd].pending = 0;
    return 0;
}

/* ==================== 整文件读写 ==================== */
int vp_read_file(const char* path, unsigned char* buf, int cap) {
    const int fd = vp_open(path, VP_O_RDONLY);
    int total = 0;
    if (fd < 0) return -1;
    for (;;) {
        if (total >= cap) { (void)vp_close(fd); return -2; }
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
    int off = 0;
    if (fd < 0) return fd;
    while (off < len) {
        int chunk = len - off;
        if (chunk > 1024) chunk = 1024;
        const long w = vp_write(fd, buf + off, (long)chunk);
        if (w <= 0) { (void)vp_close(fd); return (int)(w ? w : -EIO); }
        off += (int)w;
    }
    (void)vp_close(fd);
    return 0;
}

/* ==================== 网络 ==================== */
static int h_sock_slot(int fd) {
    if (fd < H_SOCK_FD_BASE) return -1;
    const int i = fd - H_SOCK_FD_BASE;
    if (i < 0 || i >= H_SOCK_SLOTS || !g_sock_used[i]) return -1;
    return i;
}

/* 域名 -> IPv4 点分十进制（宿主侧有 getaddrinfo，与 ring3 后端的能力差异如实写在文件头） */
int vp_dns(const char* host, char* ip_out, int cap, char* err, int errcap) {
    struct addrinfo hints;
    struct addrinfo* res = NULL;
    if (!host || !host[0] || !ip_out || cap <= 0) {
        vp_fmt(err, errcap, "dns: empty host");
        return -1;
    }
    if (h_wsa() != 0) {
        vp_fmt(err, errcap, "dns: WSAStartup failed");
        return -1;
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    const int gr = getaddrinfo(host, NULL, &hints, &res);
    if (gr != 0 || !res) {
        vp_fmt(err, errcap, "dns: getaddrinfo(%s) rc=%d", host, gr);
        if (res) freeaddrinfo(res);
        return -1;
    }
    {
        const struct sockaddr_in* sin = (const struct sockaddr_in*)res->ai_addr;
        const unsigned char* b = (const unsigned char*)&sin->sin_addr;
        vp_fmt(ip_out, cap, "%u.%u.%u.%u",
               (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3]);
    }
    freeaddrinfo(res);
    return 0;
}

int vp_tcp_connect(const char* host, int port, char* err, int errcap) {
    struct addrinfo hints;
    struct addrinfo* res = NULL;
    char portstr[8];
    int slot = -1;
    SOCKET s = INVALID_SOCKET;
    if (!host || port <= 0 || port > 65535) {
        vp_fmt(err, errcap, "tcp: bad args");
        return -1;
    }
    if (h_wsa() != 0) {
        vp_fmt(err, errcap, "tcp: WSAStartup failed");
        return -1;
    }
    for (int i = 0; i < H_SOCK_SLOTS; i++) if (!g_sock_used[i]) { slot = i; break; }
    if (slot < 0) {
        vp_fmt(err, errcap, "tcp: no free socket slot");
        return -1;
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    vp_fmt(portstr, (int)sizeof(portstr), "%d", port);
    const int gr = getaddrinfo(host, portstr, &hints, &res);
    if (gr != 0 || !res) {
        vp_fmt(err, errcap, "tcp: getaddrinfo(%s) rc=%d", host, gr);
        if (res) freeaddrinfo(res);
        return -1;
    }
    s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        vp_fmt(err, errcap, "tcp: socket err=%d", WSAGetLastError());
        freeaddrinfo(res);
        return -1;
    }
    if (connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        vp_fmt(err, errcap, "tcp: connect %s:%d err=%d", host, port, WSAGetLastError());
        closesocket(s);
        freeaddrinfo(res);
        return -1;
    }
    freeaddrinfo(res);
    g_socks[slot] = s;
    g_sock_used[slot] = 1;
    return H_SOCK_FD_BASE + slot;
}

long vp_net_send(int fd, const void* buf, long n) {
    const int i = h_sock_slot(fd);
    if (i < 0 || !buf || n <= 0) return -1;
    const int sent = send(g_socks[i], (const char*)buf, (int)n, 0);
    return (sent == SOCKET_ERROR) ? -1 : (long)sent;
}

long vp_net_recv(int fd, void* buf, long n) {
    const int i = h_sock_slot(fd);
    if (i < 0 || !buf || n <= 0) return -1;
    const int got = recv(g_socks[i], (char*)buf, (int)n, 0);
    return (got == SOCKET_ERROR) ? -1 : (long)got;
}

int vp_net_close(int fd) {
    const int i = h_sock_slot(fd);
    if (i < 0) return -EBADF;
    closesocket(g_socks[i]);
    g_socks[i] = INVALID_SOCKET;
    g_sock_used[i] = 0;
    return 0;
}

/* ==================== 时钟 / 睡眠 ==================== */
long long vp_now(void) {
    const time_t t = time(NULL);
    return (t == (time_t)-1) ? 0 : (long long)t;
}

void vp_sleep_ms(int ms) {
    if (ms > 0) Sleep((DWORD)ms);
}

/* ==================== ★ v0.12.20（工程三）：文件锁 / 进程原语（宿主侧）====================
 * ★ 如实登记：**宿主后端没有跨进程文件锁**。
 *   Windows 没有与 flock 对应的"按路径的 pid 锁"，而 vpm_host_test 是**单进程**跑完
 *   79 条断言（没有并发读者/写者），在这里用 CreateFileA(share=0) 模拟只会引入新的
 *   "句柄占用 -> 后续 rename 失败"的假故障。
 *   所以：vp_flock 返回 0（no-op）、vp_lock_acquire 返回 1、vp_lock_release 什么也不做。
 *   跨进程阻塞语义的**唯一**证据在 ring3 侧（`vpm lockprobe` + tests/flock64_test.py）。
 *   fork 同理：Windows 没有 fork，vpm_fork 返回 -ENOSYS(38)。
 */
int vp_flock(int fd, int op) { (void)fd; (void)op; return 0; }
int vp_fork(void) { return -38; }                 /* -ENOSYS：宿主侧不 fork */
int vp_waitpid(int pid, int* status) { (void)pid; if (status) *status = 0; return -38; }
void vp_exit_now(int code) { ExitProcess((UINT)code); }
int vp_getpid(void) { return (int)GetCurrentProcessId(); }
int vp_lock_acquire(int mode, int nb) { (void)mode; (void)nb; return 1; }   /* no-op 句柄 */
void vp_lock_release(int h) { (void)h; }
/* fcntl 的记录锁：宿主侧同样 no-op（见上面那段说明），但**返回值口径一致**：
 * F_GETLK 报"没有冲突"（UNLCK/0），SETLK 报成功。 */
int vp_fcntl_lock(int fd, int cmd, int type, int* out_type, int* out_pid) {
    (void)fd; (void)type;
    if (cmd == VP_F_GETLK) {
        if (out_type) *out_type = VP_F_UNLCK;
        if (out_pid)  *out_pid = 0;
    }
    return 0;
}
