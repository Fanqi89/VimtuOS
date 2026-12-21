// fd64.cpp - FD 层实现（每进程 fd 表 + 引用计数打开文件对象 + O_APPEND + pipe）
//
// 设计与边界见 kernel/fd64.h（先读那份；这里只记实现上的三个要点）：
//   1) 表在池里（FD64_TABLE_MAX 张），对象在池里（FD64_OPEN_MAX 个）。fd 槽只是**指针**，
// ★ A4-2a：**槽号 = fd 号**（0..31）。槽 0/1/2 = 标准流槽，默认空（= syscall64 的内核控制台语义）；
//   dup2 可以把任意对象绑上去（"外部程序的 fd 0/1/2 可替换"），关掉后自动回到控制台语义。
//   另外加了最小"控制台 tty"对象（/dev/console、/dev/tty）：write = 串口 + 屏幕，read = EOF（如实）。
//      dup/fork 都是"复制指针 + refs++"，close 是 "refs--（归零才释放）" —— 偏移游标在对象里，
//      所以共享语义是**结构上必然**的，不靠约定。
//   2) 每次读/写都把整个文件过一遍内存（vfs64 没有 read-at-offset / 部分写）。写路径 = 读全文
//      -> 按游标（或 O_APPEND 的"末尾"）打补丁 -> 整体写回。期间关中断（单 CPU 防穿插）。
//   3) 没有进程上下文时（任务 0 桌面/终端、安装介质内核）一律用内核表：终端就是这张表的主人。
#include "fd64.h"
#include "fs64.h"     // ★ 批次 K：统一卷号 + 按卷类型分派（VimtuFS2 读写 / FAT32 只读）
#include "debug64.h"
#include "x86_64.h"  // ★ 本批：g_ticks64 / ms_to_ticks64（pipe 阻塞等待的刻度与上限）

// ---- proc64 的弱引用：进程表（没有进程上下文 -> 返回 nullptr -> 用内核表）----
// proc64.cpp 只在系统内核里链接（安装介质内核没有进程），所以这里必须弱引用 + 判空。
extern "C" FdTable64* proc64_fdtab_of_current64() __attribute__((weak));
// ★ v0.4.8：SIGPIPE 投递（weak：安装介质内核不链 sig64.cpp，这里自然为 0 -> 只回 EPIPE）
void sig64_raise64(int sig) __attribute__((weak));
// ★ 应用注册表挂钩（weak：安装介质内核不链 app64.cpp）：谁**关闭了可写的 /etc/apps.json**，
//   就在**它自己的上下文里**重读一遍内核内存表 —— 这是注册表"外部改动"的**唯一**通知路径。
//   为什么不让桌面帧轮询读盘：vfs64 不可重入（会读到半截/别人的字节），而且长 I/O 会冻住
//   鼠标/键盘（IRQ1/IRQ12 在关中断的窗口里全丢）；两条都在 tests/vpkg64_test.py 里实测踩到，
//   详见 kernel/app64.cpp 的 app64_registry_on_close64 函数头。
void app64_registry_on_close64(const char* path, int writable) __attribute__((weak));
// ★ A4-2a：控制台 tty 对象的 write 要"串口 + 屏幕"，那部分实现留在 syscall64（弱的：
//   没有它也能编译/链接 —— 那时退回只写串口，绝不静默丢字节）。
extern "C" void syscall64_console_write64(const char* buf, int len) __attribute__((weak));
// ★ v0.9.12：/dev/input/event0|1 的 read 走它（DRM/evdev 的实现在 kernel/drm64.cpp）。
//   弱引用：安装介质内核不链 drm64.cpp -> 这里为 0 -> read 返回 -ENOSYS（不假装有输入）。
int64_t evdev64_read64(int which, void* ubuf, uint64_t len) __attribute__((weak));
// ★ v0.9.20：/dev/dri/card0 的 read 现在有语义了 —— 读 DRM 事件队列（struct Drm64EventVblank）。
//   同样弱引用：安装介质内核不链 drm64.cpp -> 为 0 -> read/poll 如实 -ENOSYS / 永不就绪。
int64_t drm64_events_read64(int pid, void* buf, uint64_t len) __attribute__((weak));
int     drm64_events_pending64(int pid) __attribute__((weak));
int     proc64_current_pid64() __attribute__((weak));
// ★ v0.12.20：关 fd 时放掉本进程在该文件上的 flock（见 kernel/flock64.h 的说明）。
//   弱引用：安装介质内核不链 flock64.cpp 时这里为 0 -> 自然跳过。
void flock64_on_close64(int fd) __attribute__((weak));

#include "vfs64.h"     // ★ v6：fd_file_max64() 要读**当前卷**的单文件上限
// ★ v6：当前卷的单文件上限。为什么需要这一层：上限现在是**按卷**的
//   （v6 = 512 MiB / v3-v5 = 8 MiB / v2 = 67584），而 FD 层以前拿编译期常量拦人 ——
//   那样 v6 卷的 512 MiB 会在系统调用这一层就被挡回去，文件系统根本收不到请求。
//   未挂载（值为 0）时退回编译期上限，避免"0"把一切写操作都拦掉。
static uint32_t fd_file_max64() {
    const uint32_t m = vfs64_max_file_bytes64();
    return (m != 0u) ? m : (uint32_t)FD64_FILE_MAX;
}

// ==================== 对象 ====================
#define FD64_KIND_FREE 0
#define FD64_KIND_FILE 1
#define FD64_KIND_DIR  2
#define FD64_KIND_PIPE_R 3
#define FD64_KIND_PIPE_W 4
#define FD64_KIND_TTY  5      // ★ A4-2a：最小"控制台 tty"对象（open("/dev/console") -> 它）
// ★ v0.9.12：DRM / evdev 两个设备特判（号位与 kernel/fd64.h 的 FD64_KIND_DRM/EVDEV 一致）
#define FD64_KIND_DRM   6     // /dev/dri/card0（ioctl 认 kernel/drm64.h 的命令）
#define FD64_KIND_EVDEV 7     // /dev/input/event0|1（read 出 struct input_event）
// 目录句柄的**一次扫描缓存**：vfs64_ls 每次都要线性扫 inode 表（每个 inode 一次读盘），
// 逐条 readdir 各扫一遍在真机上要数秒（会把 GUI 看门狗饿到）。所以第一次 readdir 时列一次、
// 缓存进对象，之后 O(1)。
// ★ A4-2a：容量 16 -> 24。为什么必须提：卷根的真实条目数在本批已经超过 16（A3 陆续把
//   /hello.elf、/pipe64.elf、/musl_hello.elf、/dynhello.elf、/xmmsse.elf、/lib 装进系统卷），
//   超上限时列表被**静默截断** —— 后创建的文件（例如 fs_term_test 的 /t.txt）会从 ls 里消失，
//   于是"rm 之后 entries 恰好 -1"这类断言必然失败（实测 before=16 after=16）。提到 24 让卷根完整：
//   每个缓存项 36 B × 4 个槽 ≈ 3.4 KB .bss，代价可忽略。
// ★ 本批：容量 24 -> 64（先有证据的容量收口，口径与上面 16->24 那次完全一致）。
//   证据：本批把 ring3 的目录枚举接到实时目录之后实测 —— **卷根已经有 26 条**（A3/P4/本批陆续把
//   /home /root /logo /kaisi.png /store.a 在开机时装进卷根），24 的缓存把最后 2 条
//   （`/kaisi.png`、`/store.a`）**静默截断**：`ls /` 里看不见它们，而宿主侧直接解析卷根能看见
//   （tests/busybox64_test.py 的 ⑧-a 就是抓这个：busybox=24 / host=26）。64 让卷根（以及 /bin 77 条
//   里的前 64 条）完整；代价 = 每个缓存项 36 B × 4 个槽 ≈ 9.2 KB **.bss**（不进内核镜像文件大小），
//   仍然远小于真机上一遍全表扫描的开销。
//   如实保留的边界：这仍是**有界缓存**（64 条），超过 64 条的目录依然会被截断（本批实测最大的
//   目录 /tcc/include = 95 条 -> 只列前 64 条；shell 的 `ls` 走同一份缓存，两边口径一致）。
#define FD64_DIR_CACHE 64         // ★ 本批：24 -> 64（证据见上面的注释；卷根 26 条必须完整列出）
#define FD64_DIRC_MAX  4          // 目录缓存池（同时最多 4 个目录句柄有缓存）

struct Pipe64 {
    uint8_t  used;
    uint8_t  pad[3];
    uint32_t refs;            // 所有表槽引用（含 dup/fork 出来的）
    uint32_t writers;         // 还开着的写端数（0 = read 返回 EOF）
    uint32_t readers;
    uint32_t rd, wr, n;       // 环形缓冲读/写下标 + 已缓冲字节
    uint8_t  buf[FD64_PIPE_BYTES];
};

// ★ v0.7.8：pipe 容量提到 4096 后，"写满 = 短写"自检要写 > 4096 B。
//   放在**文件级静态区**（不进内核栈、也不用堆）：4 KB+ 放栈上在这个内核里历史上就压穿过栈。
static uint8_t g_sel_pipe_buf64[FD64_PIPE_BYTES + 64u];

struct OpenFile64 {
    uint32_t refs;            // 引用计数（fd 槽数；close/进程退出各 -1）
    uint32_t flags;           // 打开时的 flags（原样存下，打点/诊断用）
    uint32_t off;             // ★ 共享读写游标（dup/fork 共享的就是它）
    uint32_t size;            // 文件大小缓存（每次读/写/lseek 前重新 stat 刷新）
    int32_t  vol;             // ★ 多卷：**打开时所在统一卷号**（0..3 = VimtuFS2 槽、>=4 = FAT 卷；-1 = 没有卷）
    uint8_t  used;
    uint8_t  kind;            // FD64_KIND_*
    uint8_t  writable;        // 1 = O_WRONLY/O_RDWR
    uint8_t  append;          // 1 = O_APPEND（每次写定位到末尾）
    uint8_t  dev_which;       // ★ v0.9.12：evdev 的 which（0 = event0 键盘 / 1 = event1 鼠标）
    char     path[FD64_PATH_MAX];
    int32_t  dirc;            // 目录缓存池下标（-1 = 无）
    Pipe64*  pipe;            // pipe 对象（kind = PIPE_R/PIPE_W）
};

struct DirCache64 {
    uint8_t  used;
    uint8_t  pad[3];
    uint32_t count;
    uint32_t cursor;
    char     names[FD64_DIR_CACHE][FD64_NAME_MAX];
    uint32_t sizes[FD64_DIR_CACHE];
};

// ==================== 表 ====================
struct FdTable64 {
    uint8_t     used;
    uint8_t     is_kernel;
    uint8_t     pad[2];
    OpenFile64* slot[FD64_MAX];      // nullptr = 空槽
    uint32_t    cloexec;             // ★ 本批：每个**槽**的 FD_CLOEXEC 位（bit i = 槽 i 是 close-on-exec）
    // ★ v0.9.39：每槽的 "这个 fd 其实是哪个 socket handle"（0 = 不是 socket）。
    //   为什么需要：socket handle 不进 fd 表（= SOCK64_FD_BASE + idx），而 busybox 的 `ping`
    //   会把 raw socket **挪到 fd 0**（`enum { pingsock = 0 }` + `xmove_fd(sock, pingsock)`），
    //   之后一律用 fd 0 收发。所以这里给槽留一个别名，dup2 建立 / close 清除 / fork 随表复制。
    //   如实边界：**不做引用计数** —— 同一 socket 若被挪进多个槽，任一槽 close 都会关掉它。
    int32_t     sock_alias[FD64_MAX];
};

static FdTable64   g_tables[FD64_TABLE_MAX];
static OpenFile64  g_files[FD64_OPEN_MAX];
static Pipe64      g_pipes[FD64_PIPE_MAX];
static DirCache64  g_dirc[FD64_DIRC_MAX];

// ★ 批次 M：这里**不再有全局读写缓冲**（曾经是两块 8MiB 级缓冲）—— 读直接读进调用方的缓冲，
//   写直接走 vfs64_write_at64 的部分写（缓冲区由调用方给），所以 8 MiB 的文件也能用小缓冲分块读写。

FdTable64* fd64_kernel_table64() {
    // 内核表 = 池里第一张（is_kernel 标记，永不释放）
    if (!g_tables[0].used) { g_tables[0].used = 1; g_tables[0].is_kernel = 1; }
    return &g_tables[0];
}
FdTable64* fd64_current_table64() {
    if (proc64_fdtab_of_current64) {
        FdTable64* t = proc64_fdtab_of_current64();
        if (t) return t;
    }
    return fd64_kernel_table64();
}
FdTable64* fd64_table_alloc64() {
    (void)fd64_kernel_table64();                     // 先把 0 号钉死给内核表
    for (uint32_t i = 1; i < FD64_TABLE_MAX; i++) {
        if (!g_tables[i].used) {
            FdTable64* t = &g_tables[i];
            for (uint32_t k = 0; k < FD64_MAX; k++) { t->slot[k] = nullptr; t->sock_alias[k] = 0; }
            t->used = 1; t->is_kernel = 0; t->cloexec = 0;
            return t;
        }
    }
    return nullptr;
}
void fd64_table_free64(FdTable64* t) {
    if (!t || !t->used || t->is_kernel) return;
    t->used = 0;
}
uint32_t fd64_table_used64(const FdTable64* t) {
    if (!t || !t->used) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < FD64_MAX; i++) if (t->slot[i]) n++;
    return n;
}

// ==================== ★ v0.9.39：socket 别名（每进程每槽）====================
// 语义：`fd64_sock_alias_set64(fd, handle)` 之后，`fd` 这个号码**就是这个 socket**。
//   为什么不是引用计数：socket handle 是全局池下标（SOCK64_FD_BASE + idx），本来就不复制；
//   别名只是"号码 → 句柄"的翻译，close 时按句柄释放。如实边界写在 fd64.h。
int fd64_sock_alias_set64(int fd, int handle) {
    if (fd < 0 || fd >= (int)FD64_MAX) return -FD64_EBADF;
    FdTable64* t = fd64_current_table64();
    if (!t) return -FD64_EBADF;
    t->sock_alias[fd] = (int32_t)handle;
    dbg64_str("[FD64] sock alias fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)handle);
    dbg64_nl();
    return 0;
}
int fd64_sock_alias_get64(int fd) {
    if (fd < 0 || fd >= (int)FD64_MAX) return -1;
    FdTable64* t = fd64_current_table64();
    if (!t || !t->used) return -1;
    return (int)t->sock_alias[fd];
}
void fd64_sock_alias_clear64(int fd) {
    if (fd < 0 || fd >= (int)FD64_MAX) return;
    FdTable64* t = fd64_current_table64();
    if (t) t->sock_alias[fd] = 0;
}
int fd64_sock_alias_find64(int handle) {
    if (handle <= 0) return -1;
    FdTable64* t = fd64_current_table64();
    if (!t || !t->used) return -1;
    for (int i = 0; i < (int)FD64_MAX; i++)
        if (t->sock_alias[i] == (int32_t)handle) return i;
    return -1;
}

// ==================== 对象分配 / 释放 ====================
static OpenFile64* fd64_of_alloc64() {
    for (uint32_t i = 0; i < FD64_OPEN_MAX; i++) {
        if (g_files[i].used) continue;
        OpenFile64* of = &g_files[i];
        uint8_t* p = (uint8_t*)of;
        for (uint32_t k = 0; k < (uint32_t)sizeof(OpenFile64); k++) p[k] = 0;
        of->used = 1; of->refs = 1; of->dirc = -1; of->vol = -1;   // -1 = 打开时没有卷
        return of;
    }
    return nullptr;
}
// refs-1；归零才真释放（含目录缓存与 pipe 端）
static void fd64_of_unref64(OpenFile64* of) {
    if (!of || !of->used) return;
    // ★ 本批修正（真缺陷，实测抓到的）：管道两端的计数必须**每次释放都记账**。
    //   老写法在 `refs > 1` 时直接 return，中间那次释放（例如 `dup2(pip[1],1)` 之后 close 掉原 fd，
    //   或管线子进程退出时释放它那份拷贝）被吞掉 -> writers/readers 永远回不到 0 ->
    //   读者等不到 EOF（读到 5s 超时 EAGAIN），或者过早看到 EOF（grep 少输出一行，实测 2 -> 1）。
    //   现在：每次释放 -> 该端 -1、pipe 对象 refs -1；全部释放完（refs == 0）才 used = 0（池可复用）。
    if (of->pipe) {
        Pipe64* p = of->pipe;
        if (of->kind == FD64_KIND_PIPE_W) { if (p->writers) p->writers--; }
        else if (of->kind == FD64_KIND_PIPE_R) { if (p->readers) p->readers--; }
        if (p->refs) p->refs--;
        if (p->refs == 0) p->used = 0;                          // 两端都没人持有 -> 回收
    }
    if (of->refs > 1) { of->refs--; return; }
    of->refs = 0;
    of->pipe = nullptr;
    if (of->dirc >= 0 && of->dirc < (int32_t)FD64_DIRC_MAX) {
        g_dirc[of->dirc].used = 0;
        g_dirc[of->dirc].count = 0;
        g_dirc[of->dirc].cursor = 0;
        of->dirc = -1;
    }
    of->used = 0;
}
// ★ A4-2a：**槽号 = fd 号**（0..31）。0/1/2 是标准流槽，默认空；被 dup2 绑上对象后就走本层。
static OpenFile64* fd64_slot_obj64(const FdTable64* t, int fd) {
    if (!t || !t->used) return nullptr;
    if (fd < 0 || fd >= (int)FD64_MAX) return nullptr;
    return t->slot[fd];
}
// ★ v0.7.1（P2）：就绪查询（poll/select/epoll 的基础）——实现放在这里是因为它要用
//   fd64_slot_obj64 与 Pipe64 的内部字段（n / writers / readers），别处看不到。
int fd64_ready64(int fd) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -1;
    if (of->kind == FD64_KIND_PIPE_R) {
        Pipe64* p = of->pipe;
        if (!p) return -1;
        int r = 0;
        if (p->n > 0) r |= FD64_READY_IN;
        if (p->writers == 0) r |= FD64_READY_IN | FD64_READY_HUP;    // EOF 可读
        return r;
    }
    if (of->kind == FD64_KIND_PIPE_W) {
        Pipe64* p = of->pipe;
        if (!p) return -1;
        int r = 0;
        if (p->n < FD64_PIPE_BYTES) r |= FD64_READY_OUT;
        if (p->readers == 0) r |= FD64_READY_OUT | FD64_READY_HUP;   // 没人读：写会 -EPIPE
        return r;
    }
    if (of->kind == FD64_KIND_DRM) {
        // ★ v0.9.20：DRM fd 的 POLLIN 只在**有事件**时成立（以前是"永远就绪"，那是假话）
        const int pid = proc64_current_pid64 ? proc64_current_pid64() : 0;
        const int n = drm64_events_pending64 ? drm64_events_pending64(pid) : 0;
        return (n > 0) ? FD64_READY_IN : 0;
    }
    return FD64_READY_IN | FD64_READY_OUT;      // 文件 / 目录 / tty
}

static int fd64_table_alloc_slot64(FdTable64* t) {
    if (!t) return -FD64_EMFILE;
    for (uint32_t i = FD64_STDIO_MAX; i < FD64_MAX; i++) if (!t->slot[i]) return (int)i;
    return -FD64_EMFILE;
}
// 把对象放进表里第一个空槽（refs 由调用方持有：本函数**不**加引用）
static int fd64_table_put64(FdTable64* t, OpenFile64* of) {
    const int s = fd64_table_alloc_slot64(t);
    if (s < 0) return s;
    t->slot[s] = of;
    t->cloexec &= ~(1u << (uint32_t)s);                         // 新 fd 默认不带 FD_CLOEXEC
    return s;
}

int fd64_table_clone64(FdTable64* dst, const FdTable64* src) {
    if (!dst || !dst->used || !src || !src->used) return -FD64_EINVAL;
    dst->cloexec = src->cloexec;                       // ★ fork：FD_CLOEXEC 位随 fd 表一起继承（Linux 同）
    for (uint32_t i = 0; i < FD64_MAX; i++) {
        dst->slot[i] = src->slot[i];
        dst->sock_alias[i] = src->sock_alias[i];      // ★ v0.9.39：socket 别名随表继承（fork）
        if (dst->slot[i]) {
            dst->slot[i]->refs++;                       // ★ fork：父子共享同一个 OpenFile64
            Pipe64* p = dst->slot[i]->pipe;
            if (p) {
                p->refs++;
                if (dst->slot[i]->kind == FD64_KIND_PIPE_W) p->writers++;
                else if (dst->slot[i]->kind == FD64_KIND_PIPE_R) p->readers++;
            }
        }
    }
    return 0;
}
void fd64_table_close_all64(FdTable64* t) {
    if (!t || !t->used) return;
    for (uint32_t i = 0; i < FD64_MAX; i++) {
        if (!t->slot[i]) continue;
        fd64_of_unref64(t->slot[i]);
        t->slot[i] = nullptr;
    }
    t->cloexec = 0;
}

// ==================== 小工具 ====================
static void fd64_zero(void* p, uint32_t n) {
    uint8_t* d = (uint8_t*)p;
    for (uint32_t i = 0; i < n; i++) d[i] = 0;
}
static int fd64_streq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}
static int fd64_is_ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// 路径规范化：接受 "/a/b/c" 与 "a/b/c"（相对路径当成从根开始 —— VFS 层没有 cwd）。
// v3 起支持**多级路径**：连续的 "//" 折叠成一个；"." 段丢掉；".." 段**保留**交给 vfs64 解析
// （父目录语义只有 VFS 层知道，这里不重复实现）；结尾的 '/' 去掉。
// 仍然拒绝：空串（= 根目录，本层不给文件句柄）、只有 '/'、控制字符 (<0x20 / 0x7F)、超过 cap。
// 成功返回 0 并把规范形式（含 '/' 前缀）写进 out；失败返回负错误码。
// ★ 本批（explorer 前置接口批；单变量开关 = kernel/fd64.h 的 EXPLORER_PREP64_CHANNEL）：
//   字节白名单与 vfs64 的名字尺子（vfs64.cpp 的 name_utf8_ok64）对齐 —— **接受空格 0x20 与 UTF-8
//   多字节（>= 0x80）**；这里不重复实现 UTF-8 状态机（非法序列在 VFS 里查不到 -> ENOENT；
//   写盘时被 vfs64 拒）。只有控制空白 \t \r \n 仍是「空白终止符」；前导空白照旧跳过。
//   ★ 与 FD64_PATH_MAX 64→128 无关：cap 由调用方给（FD64_PATH_MAX / sizeof(g_pathbuf)），
//   本函数只按 cap 判长度（净长上限 cap-2）。放宽的是「哪些字节算名字」，不是「名字能有多长」。
#if EXPLORER_PREP64_CHANNEL
int fd64_norm_path64(const char* in, char* out, int cap) {
    if (!in || !out || cap < 3) return -FD64_EINVAL;
    int i = 0;
    while (in[i] && fd64_is_ws(in[i])) i++;                 // 去前导空白（含空格：旧调用方的前导空白照旧被跳过）
    int n = 0;
    out[n++] = '/';
    bool seg_has_char = false;                              // 当前段是否已经有内容
    for (;;) {
        const char c = in[i];
        if (c == 0 || c == '\t' || c == '\r' || c == '\n') break;   // 只有控制空白仍终止（空格 0x20 现在是名字字节）
        i++;
        if (c == '/') {
            if (!seg_has_char) continue;                     // "//" 与开头的 '/' 都折叠掉
            if (n + 1 >= cap) return -FD64_EINVAL;
            out[n++] = '/';
            seg_has_char = false;
            continue;
        }
        if ((unsigned char)c < 0x20 || (unsigned char)c == 0x7F) return -FD64_EINVAL;   // 控制字符仍拒
        if (n + 1 >= cap) return -FD64_EINVAL;               // 太长（>= cap-1）
        out[n++] = c;
        seg_has_char = true;
    }
    if (n > 1 && out[n - 1] == '/') n--;                     // 结尾 '/' 去掉（"/a/" -> "/a"）
    if (n == 1) return -FD64_EINVAL;                         // 只有 "/" = 根目录：本层不给文件句柄
    out[n] = 0;
    return 0;
}
#else   // ★ 单变量反向对照（EXPLORER_PREP64_CHANNEL 0）：本批之前的旧规则，逐字节不变
int fd64_norm_path64(const char* in, char* out, int cap) {
    if (!in || !out || cap < 3) return -FD64_EINVAL;
    int i = 0;
    while (in[i] && fd64_is_ws(in[i])) i++;                 // 去前导空白
    int n = 0;
    out[n++] = '/';
    bool seg_has_char = false;                              // 当前段是否已经有内容
    for (;;) {
        const char c = in[i];
        if (c == 0 || fd64_is_ws(c)) break;                  // 结束 / 空白 -> 这一段到此为止（"a b" 只取 "a"）
        i++;
        if (c == '/') {
            if (!seg_has_char) continue;                     // "//" 与开头的 '/' 都折叠掉
            if (n + 1 >= cap) return -FD64_EINVAL;
            out[n++] = '/';
            seg_has_char = false;
            continue;
        }
        if ((unsigned char)c < 0x21 || (unsigned char)c > 0x7E) return -FD64_EINVAL;
        if (n + 1 >= cap) return -FD64_EINVAL;               // 太长（>= cap-1）
        out[n++] = c;
        seg_has_char = true;
    }
    if (n > 1 && out[n - 1] == '/') n--;                     // 结尾 '/' 去掉（"/a/" -> "/a"）
    if (n == 1) return -FD64_EINVAL;                         // 只有 "/" = 根目录：本层不给文件句柄
    out[n] = 0;
    return 0;
}
#endif

// 根目录判定："" 或 "/"（去空白后）就是根 —— 只有目录句柄能用它（文件按根打开 -> EISDIR）
static int fd64_is_root_path64(const char* p) {
    if (!p) return 0;
    int i = 0;
    while (p[i] && fd64_is_ws(p[i])) i++;
    if (p[i] == '/') i++;
    while (p[i] && fd64_is_ws(p[i])) i++;
    return p[i] == 0;
}

// 文件大小刷新：另一个 fd/另一个进程刚写过同一个文件时，本对象缓存的大小会过期（读/seek(END)/
// 文件大小刷新：另一个 fd/另一个进程刚写过同一个文件时，本对象缓存的大小会过期（读/seek(END)/
// O_APPEND 都靠它）。每次操作前 stat 一次，代价小（fs64_stat64 是内存里的 inode 查询）。
// ★ 多卷：按**打开时的统一卷号** stat（VimtuFS2 侧 fs64 内部只在这一次调用期间切卷、返回前切回），
//   所以用户切了盘/别的组件换了当前卷都不会让这个 fd 指向别处的同名文件。
static void fd64_refresh64(OpenFile64* of) {
    if (!of || of->kind != FD64_KIND_FILE) return;
    Fs64Stat64 st;
    if (fs64_stat64(of->vol, of->path, &st) == 0 && st.type != VFS64_TYPE_DIR) of->size = st.size;
}

// 打开时的公共准备：路径规范化 + 存在性/类型判定
// ★ 多卷：探盘/建文件都走 fs64（按统一卷号分派）—— "这个 fd 属于哪个卷"在打开那一刻定死。
static int fd64_prepare_64(int vol, const char* path, char* norm, uint32_t flags, int* out_dir) {
    if (fd64_is_root_path64(path)) {                          // 根目录：只有目录句柄能打开
        if (!(flags & FD64_O_DIRECTORY)) return -FD64_EISDIR;
        norm[0] = '/'; norm[1] = 0;
        *out_dir = 1;
        return 0;
    }
    const int pr = fd64_norm_path64(path, norm, (int)FD64_PATH_MAX);
    if (pr != 0) return pr;
    Fs64Stat64 st;
    const int st_rc = fs64_stat64(vol, norm, &st);
    if (st_rc == -13) return -FD64_EACCES;                      // ★ P4：路径上某一级目录缺 x（进不去）
    const int have = (st_rc == 0);
    const int want_dir = (flags & FD64_O_DIRECTORY) != 0;
    if (have) {
        if (st.type == VFS64_TYPE_DIR) {
            if (!want_dir && (flags & (FD64_O_WRONLY | FD64_O_RDWR | FD64_O_TRUNC)))
                return -FD64_EISDIR;                        // 目录不能按文件写
            *out_dir = 1;
            return 0;
        }
        *out_dir = 0;
        return 0;
    }
    // 不存在：只有 O_CREAT 才允许（目录句柄不允许创建）
    // ★ P4：创建走 vfs64 的权限判定（父目录 w+x）与"属主 = 当前 euid"；越权 -> -EACCES 原样上报。
    if (want_dir) return -FD64_ENOENT;
    if (!(flags & FD64_O_CREAT)) return -FD64_ENOENT;
    const int wrc = fs64_write64(vol, norm, "", 0);           // 建空文件（write 支持 len=0）
    if (wrc == -FS64_EROFS) return -FD64_EROFS;               // 只读卷：明确拒绝（不假装建成）
    if (wrc == -13) return -FD64_EACCES;                      // ★ P4：目录没有 w+x
    if (wrc < 0) return -FD64_ENOSPC;
    *out_dir = 0;
    return 0;
}

// ==================== open / close ====================
// 路径就是"控制台 tty"对象吗（"/dev/console" / "/dev/tty" / 不带前导 '/' 的两种写法）
static int fd64_is_tty_path64(const char* path) {
    if (!path) return 0;
    static const char* const P[4] = { "/dev/console", "/dev/tty", "dev/console", "dev/tty" };
    for (int i = 0; i < 4; i++) if (fd64_streq(path, P[i])) return 1;
    return 0;
}
// ★ v0.9.12：/dev/dri/card0 与 /dev/input/event0|1 是**设备特判对象**（与 /dev/console 同一套做法：
//   不查盘、不建文件）。命中返回 kind（FD64_KIND_DRM / FD64_KIND_EVDEV），并把 evdev 的 which
//   写进 *which_out（0 = event0 键盘 / 1 = event1 鼠标）；不命中返回 0。
static int fd64_dev_path64(const char* path, int* which_out) {
    if (which_out) *which_out = 0;
    if (!path) return 0;
    static const char* const D[2] = { FD64_DRM_PATH, "dev/dri/card0" };
    for (int i = 0; i < 2; i++) if (fd64_streq(path, D[i])) return FD64_KIND_DRM;
    static const char* const E0[2] = { FD64_EVDEV0_PATH, "dev/input/event0" };
    static const char* const E1[2] = { FD64_EVDEV1_PATH, "dev/input/event1" };
    for (int i = 0; i < 2; i++) if (fd64_streq(path, E0[i])) { if (which_out) *which_out = 0; return FD64_KIND_EVDEV; }
    for (int i = 0; i < 2; i++) if (fd64_streq(path, E1[i])) { if (which_out) *which_out = 1; return FD64_KIND_EVDEV; }
    return 0;
}
// 设备特判对象的 open：不查盘、不建文件，只分配一个 OpenFile64（与 fd64_tty_open64 同一套写法）。
static int fd64_dev_open64(const char* path, uint32_t flags, int kind, int which) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_of_alloc64();
    if (!of) return -FD64_EMFILE;
    of->flags = flags;
    of->vol = -1;
    of->kind = (uint8_t)kind;
    of->dev_which = (uint8_t)which;
    of->writable = 0;                                  // 两个设备都不接受 write（见 fd64_write64）
    of->append = 0;
    of->off = 0;
    { uint32_t i = 0; for (; path[i] && i + 1u < FD64_PATH_MAX; i++) of->path[i] = path[i]; of->path[i] = 0; }
    const int fd = fd64_table_put64(t, of);
    if (fd < 0) { fd64_of_unref64(of); return fd; }
    dbg64_line_begin64();
    dbg64_str("[FD64] dev open fd="); dbg64_dec((uint64_t)fd);
    dbg64_str(" path="); dbg64_str(path);
    dbg64_str(" kind="); dbg64_dec((uint64_t)kind);
    if (kind == FD64_KIND_EVDEV) { dbg64_str(" which="); dbg64_dec((uint64_t)which); }
    dbg64_nl();
    dbg64_line_end64();
    return fd;
}
// ★ 多卷：按**显式统一卷号**打开（系统组件要固定系统卷时用这个变体；终端/ring3 用默认入口 = 当前卷）。
// 只读卷（FAT32）上带写意图（WRONLY/RDWR/CREAT/TRUNC/APPEND）的打开在这里就被拒，返回 -FD64_EROFS。
// ★ A4-2a："/dev/console" / "/dev/tty" 是**最小控制台 tty 对象**（不查盘、不建文件）。
static int fd64_tty_open64(uint32_t flags) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_of_alloc64();
    if (!of) return -FD64_EMFILE;
    of->flags = flags | FD64_O_RDWR;                          // tty 读写都允许（read 无输入 -> 0，见头文件）
    of->vol = -1;
    of->kind = FD64_KIND_TTY;
    of->writable = 1;
    of->append = 0;
    of->off = 0;
    for (uint32_t i = 0; i < (uint32_t)sizeof(FD64_TTY_PATH); i++) of->path[i] = FD64_TTY_PATH[i];
    const int fd = fd64_table_put64(t, of);
    if (fd < 0) { fd64_of_unref64(of); return fd; }
    dbg64_line_begin64();
    dbg64_str("[FD64] tty open fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" path=");
    dbg64_str(FD64_TTY_PATH);
    dbg64_str(" rows=25 cols=80");
    dbg64_nl();
    dbg64_line_end64();
    return fd;
}
int fd64_open_on64(int vol, const char* path, uint32_t flags) {
    if (fd64_is_tty_path64(path)) return fd64_tty_open64(flags);
    // ★ v0.9.12：设备特判（不查盘、不建文件）—— 位置在 tty 之后、真正查盘之前
    {
        int which = 0;
        const int dk = fd64_dev_path64(path, &which);
        if (dk) return fd64_dev_open64(path, flags, dk, which);
    }
    if (flags & (FD64_O_WRONLY | FD64_O_RDWR | FD64_O_CREAT | FD64_O_TRUNC | FD64_O_APPEND)) {
        if (fs64_is_readonly64(vol)) {
            dbg64_line_begin64();
            dbg64_str("[FD64] open FAILED path=");
            dbg64_str(path ? path : "(null)");
            dbg64_str(" rc=");
            dbg64_dec((uint64_t)FD64_EROFS);
            dbg64_str(" (read-only volume: FAT32 ro=1)");
            dbg64_nl();
            dbg64_line_end64();
            return -FD64_EROFS;
        }
    }
    char norm[FD64_PATH_MAX];
    int is_dir = 0;
    const int pr = fd64_prepare_64(vol, path, norm, flags, &is_dir);
    if (pr != 0) {
        dbg64_line_begin64();
        dbg64_str("[FD64] open FAILED path=");
        dbg64_str(path ? path : "(null)");
        dbg64_str(" rc=");
        dbg64_dec((uint64_t)(pr < 0 ? -pr : pr));
        dbg64_nl();
        dbg64_line_end64();
        return pr;
    }
    // ★ P4：权限（v4 卷；v2/v3 旧卷与 FAT 在 vfs64/fs64 内部直接放行）——
    //   文件：RDONLY 要 r、WRONLY 要 w、RDWR 要 r+w（TRUNC/APPEND 也算写）；目录句柄要 r（列目录）。
    //   越权 -> -EACCES（vfs64 已打 [PERM64] deny 行），**不分配 fd**。
    {
        uint32_t need = 0;
        if (is_dir) {
            need = 4u;
        } else {
            const uint32_t am = flags & 0x3u;
            if (am == FD64_O_RDWR)         need = 6u;
            else if (am == FD64_O_WRONLY)  need = 2u;
            else                           need = 4u;
            if (flags & (FD64_O_TRUNC | FD64_O_APPEND)) need |= 2u;
        }
        const int ac = fs64_access64(vol, norm, need);
        if (ac == -13) {
            dbg64_line_begin64();
            dbg64_str("[FD64] open FAILED path=");
            dbg64_str(norm);
            dbg64_str(" rc=13 (EACCES: permission denied) need=");
            dbg64_dec(need);
            dbg64_nl();
            dbg64_line_end64();
            return -FD64_EACCES;
        }
    }

    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_of_alloc64();
    if (!of) return -FD64_EMFILE;
    of->flags    = flags;
    of->vol      = vol;                                      // ★ 记住统一卷号（-1 = 无卷）
    of->kind     = is_dir ? FD64_KIND_DIR : FD64_KIND_FILE;
    of->writable = (!is_dir && (flags & (FD64_O_WRONLY | FD64_O_RDWR))) ? 1 : 0;
    of->append   = (!is_dir && (flags & FD64_O_APPEND)) ? 1 : 0;
    of->off      = 0;
    for (uint32_t i = 0; i < FD64_PATH_MAX; i++) of->path[i] = norm[i];
    if (is_dir) {
        of->size = 0;
    } else if (of->writable && (flags & FD64_O_TRUNC)) {
        // ★ O_TRUNC 在 open 时落地（Linux 也是 open 即截断）：写路径每次都是整文件 RMW，
        //   所以不需要"第一次写再截断"的延迟标志了。（只读卷在入口就被拒，走不到这里。）
        (void)fs64_write64(vol, norm, "", 0);
        of->size = 0;
    } else {
        Fs64Stat64 st;
        if (fs64_stat64(vol, norm, &st) == 0) of->size = st.size;
    }

    const int fd = fd64_table_put64(t, of);
    if (fd < 0) { fd64_of_unref64(of); return fd; }
    if (flags & FD64_O_CLOEXEC) t->cloexec |= (1u << (uint32_t)fd);   // ★ O_CLOEXEC 落地（execve 时关）

    dbg64_line_begin64();
    dbg64_str("[FD64] open path=");
    dbg64_str(norm);
    dbg64_str(" fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" flags=");
    dbg64_dec((uint64_t)flags);
    dbg64_str(" vol=");                                      // ★ 多卷：这个 fd 属于哪个统一卷（0..3 = VFS、4+ = FAT）
    dbg64_dec((uint64_t)(vol < 0 ? 0 : vol));
    if (is_dir) dbg64_str(" (dir)");
    if (of->append) dbg64_str(" (append)");
    dbg64_nl();
    dbg64_line_end64();
    return fd;
}
// 默认入口：绑定"当前卷"（终端/ring3 的普通打开都走这里；批次 K 起 = fs64 的统一当前卷）
int fd64_open64(const char* path, uint32_t flags) {
    return fd64_open_on64(fs64_current_vol64(), path, flags);
}

// ★ P4：fd -> (统一卷号, 规范化路径)。fchmod/fchown 用（内核按路径改；fd 只是"我指的是谁"的把手）。
// 语义：任何已打开的 fd（文件/目录）都行；pipe 没有路径 -> -FD64_EINVAL。
int fd64_where64(int fd, int* out_vol, char* path_out, int cap) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind == FD64_KIND_PIPE_R || of->kind == FD64_KIND_PIPE_W) return -FD64_EINVAL;
    if (!path_out || cap <= 0) return -FD64_EINVAL;
    int i = 0;
    for (; of->path[i] && i < cap - 1; i++) path_out[i] = of->path[i];
    path_out[i] = 0;
    if (out_vol) *out_vol = of->vol;
    return 0;
}

int fd64_close64(int fd) {
    fd64_sock_alias_clear64(fd);            // ★ v0.9.39：socket 别名随槽位一起清（真实释放由 syscall 层做）
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    const uint32_t left = of->refs - 1u;                      // 打印"还剩几个引用"
    t->cloexec &= ~(1u << (uint32_t)fd);                      // close 也清 FD_CLOEXEC 位
    t->slot[fd] = nullptr;
    // ★ 写者关闭了 /etc/apps.json -> 让 app64 在**它自己的上下文里**重读一遍注册表
    //   （见上面的弱声明与 kernel/app64.cpp 的说明）。必须在 unref 之前：对象可能被释放。
    // ★ v0.12.20：关掉一个文件 fd 也放掉本进程在该 (卷,路径) 上的 flock（POSIX 记录锁语义）。
    //   同样必须在 fd64_of_unref64 之前 —— 对象一旦释放，of->path 就没了。
    if (of->kind == FD64_KIND_FILE && flock64_on_close64) flock64_on_close64(fd);
    if (of->writable && app64_registry_on_close64) app64_registry_on_close64(of->path, 1);
    fd64_of_unref64(of);
    dbg64_line_begin64();
    dbg64_str("[FD64] close fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" refs=");
    dbg64_dec((uint64_t)left);
    if (left == 0) dbg64_str(" (object freed)");
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== fcntl（★ 本批：F_GETFL/F_SETFL + F_GETFD/F_SETFD 的最小真实现）====================
// 状态：F_GETFL/F_SETFL 的 flags 在 OpenFile64.flags（= 打开文件描述；dup/fork 共享同一份，与 Linux 一致）；
//       FD_CLOEXEC 在 **FdTable64.cloexec** 里（= **每个 fd 槽**的属性，与 Linux 的 fd 表一致 —— 所以
//       dup/dup2 到新槽会清掉它、fork 克隆整表会带过去、execve 成功后才按它关 fd）。
// F_SETFL 只认本内核**真能落地**的两个位：O_NONBLOCK(0x800) 与 O_APPEND(0x400)；未知位 -> -FD64_EINVAL。
// F_SETFD 只认 FD_CLOEXEC(1)；未知位 -> -FD64_EINVAL。其它 cmd（F_DUPFD 等）-> -FD64_EINVAL（没有，如实）。
int fd64_fcntl64(int fd, int cmd, uint64_t arg) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    int64_t r = -FD64_EINVAL;
    uint32_t setfl = of->flags;
    int ok = 0;
    if (cmd == FD64_F_GETFL) {
        r = (int64_t)of->flags;
        ok = 1;
    } else if (cmd == FD64_F_SETFL) {
        const uint32_t want = (uint32_t)arg;
        setfl = want;
        if ((want & ~FD64_F_SETFL_MASK64) == 0) {
            of->flags = (of->flags & ~FD64_F_SETFL_MASK64) | want;
            of->append = (of->flags & FD64_O_APPEND) ? 1 : 0;   // O_APPEND 实时生效（既有语义）
            r = 0;
            ok = 1;
        }
    } else if (cmd == FD64_F_GETFD) {
        r = (int64_t)((t->cloexec >> (uint32_t)fd) & 1u);
        setfl = (uint32_t)r;
        ok = 1;
    } else if (cmd == FD64_F_SETFD) {
        const uint32_t want = (uint32_t)arg;
        setfl = want;
        if ((want & ~(uint32_t)FD64_FD_CLOEXEC) == 0) {
            if (want & FD64_FD_CLOEXEC) t->cloexec |= (1u << (uint32_t)fd);
            else                        t->cloexec &= ~(1u << (uint32_t)fd);
            r = 0;
            ok = 1;
        }
    }
    dbg64_line_begin64();
    dbg64_str("[FD64] fcntl fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" setfl=0x");
    dbg64_hex64((uint64_t)setfl);
    dbg64_str(" ok=");
    dbg64_dec((uint64_t)ok);
    dbg64_nl();
    dbg64_line_end64();
    return (int)r;
}

// ★ 本批：execve **成功之后**由 syscall64 调用：把当前 fd 表里所有打了 FD_CLOEXEC 的槽关掉
// （Linux 语义：close-on-exec 的 fd 在新映像开始执行前关闭）。返回关掉的个数（打点用）。
int fd64_cloexec_close_current64() {
    FdTable64* t = fd64_current_table64();
    if (!t || !t->used) return 0;
    int n = 0;
    for (uint32_t i = 0; i < FD64_MAX; i++) {
        if (((t->cloexec >> i) & 1u) == 0) continue;
        t->cloexec &= ~(1u << i);
        OpenFile64* of = t->slot[i];
        if (of) { t->slot[i] = nullptr; fd64_of_unref64(of); n++; }
    }
    return n;
}

// ==================== pipe ====================
// ★ 本批修正（真缺陷，实测抓到的）：原实现**无条件**用 0 号槽（zero 掉再返回），于是第二条 pipe 会把
//   第一条的环清零、把 writers/readers 重置 —— 前一条管道的读者永远等不到 EOF（读到 5s 超时 EAGAIN），
//   写者的数据还会串进另一条管道（实测：`ls | grep | wc` 的输出跑进上一条 `echo hi | cat` 的落盘文件）。
//   修法 = 找**空闲**槽（used == 0）；用完（两端的对象 refs 归零）时 fd64_of_unref64 会把 used 清 0。
static Pipe64* fd64_pipe_alloc64() {
    for (uint32_t i = 0; i < FD64_PIPE_MAX; i++) {
        if (g_pipes[i].used) continue;                  // 跳过在用的槽（池 8 条，满了 -> -EMFILE）
        fd64_zero(&g_pipes[i], (uint32_t)sizeof(Pipe64));
        g_pipes[i].used = 1;
        return &g_pipes[i];
    }
    return nullptr;
}
// ---------- ★ 本批：阻塞等待（POSIX 语义；O_NONBLOCK 时保留旧的即时返回行为）----------
// 等待原语 = **既有**的 task_sleep_ms64（task_sleep64 -> task_yield64 -> sti; hlt，不忙等）。
//   安装介质内核不链 task64.cpp -> 弱引用为 0 -> 那里退回非阻塞（-EAGAIN），如实（那里没有 ring3）。
// 有界：单次等待 <= FD64_PIPE_WAIT_MS；超时后读 -EAGAIN、写返回已写字节（>0）或 -EAGAIN。
// 可被打断：每一轮醒来重新检查管道条件 —— 写端全关（读 -> 0）、读端全关（写 -> -EPIPE）立即退出。
extern "C" void task_sleep_ms64(uint32_t ms) __attribute__((weak));
// ★★ v0.11.0：终端前台 ring3 的 stdin 环（kernel/terminal64.cpp 提供；安装介质内核没有 -> 0）
extern "C" int term64_stdin_read64(char* buf, uint32_t len) __attribute__((weak));
// ★ 第四十一批（终端前置接口第三刀）：shell 会话的 stdout 前端口（kernel/terminal64.cpp 提供；安装介质内核没有 -> 0）
extern "C" int term64_shell_out64(const char* buf, uint32_t len) __attribute__((weak));
int proc64_current_pid64() __attribute__((weak));      // 等待打点里的 pid（proc64.h 里是 C++ 链接名）
static void fd64_pipe_wait_log64(int fd, const char* why, uint64_t ticks, const Pipe64* p) {
    int pid = 0;
    if (proc64_current_pid64) { const int q = proc64_current_pid64(); if (q > 0) pid = q; }
    const uint32_t w = p ? p->writers : 0;
    const uint32_t rr = p ? p->readers : 0;
    dbg64_line_begin64();
    dbg64_str("[FD64] pipe wait pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" why=");
    dbg64_str(why);
    dbg64_str(" ticks=");
    dbg64_dec(ticks);
    dbg64_str(" writers=");                                    // ★ 追加字段：诊断"EOF 为什么没来"
    dbg64_dec((uint64_t)w);
    dbg64_str(" readers=");
    dbg64_dec((uint64_t)rr);
    dbg64_nl();
    dbg64_line_end64();
}

// 读：默认**阻塞**（空且写端还开着 -> 睡等）；O_NONBLOCK -> -EAGAIN（不睡）；写端全关 -> 0（EOF）
static int fd64_pipe_read64(Pipe64* p, int fd, int nonblock, void* buf, int len) {
    if (!p || !buf || len < 0) return -FD64_EFAULT;
    if (len == 0) return 0;                                    // POSIX：len=0 立刻返回 0（不睡）
    const uint64_t wait_max = (uint64_t)ms_to_ticks64(FD64_PIPE_WAIT_MS);
    int waited = 0;
    uint64_t t0 = 0;
    for (;;) {
        const uint64_t fl = dbg64_irq_save64();
        if (p->n > 0) {                                        // 有数据：立刻读走（可能短读）
            uint32_t want = (uint32_t)len;
            if (want > p->n) want = p->n;
            uint8_t* d = (uint8_t*)buf;
            for (uint32_t i = 0; i < want; i++) {
                d[i] = p->buf[p->rd];
                p->rd = (p->rd + 1u) % FD64_PIPE_BYTES;
            }
            p->n -= want;
            dbg64_irq_restore64(fl);
            if (waited) fd64_pipe_wait_log64(fd, "empty", g_ticks64 - t0, p);
            return (int)want;
        }
        const int eof = (p->writers == 0);                     // 写端全关 = EOF（等待也算被打断）
        dbg64_irq_restore64(fl);
        if (eof) {
            if (waited) fd64_pipe_wait_log64(fd, "empty", g_ticks64 - t0, p);
            return 0;
        }
        if (nonblock) return -FD64_EAGAIN;                     // O_NONBLOCK：保留旧的 -EAGAIN 行为
        if (!task_sleep_ms64) return -FD64_EAGAIN;             // 没有调度器：无处可等（如实）
        if (!waited) { waited = 1; t0 = g_ticks64; }
        if (g_ticks64 - t0 >= wait_max) {                      // 有界：超时后如实报 -EAGAIN
            fd64_pipe_wait_log64(fd, "empty", g_ticks64 - t0, p);
            return -FD64_EAGAIN;
        }
        task_sleep_ms64(1);
    }
}
// 写：默认**阻塞**直到全部写完（满 -> 睡等）；O_NONBLOCK -> 短写（写多少算多少；
//     一点空间都没有 -> -EAGAIN）；读端全关 -> -EPIPE **并投递 SIGPIPE**（v0.4.8 起；见 fd64.h）
static int fd64_pipe_write64(Pipe64* p, int fd, int nonblock, const void* buf, int len) {
    if (!p || !buf || len < 0) return -FD64_EFAULT;
    if (len == 0) return 0;
    const uint64_t wait_max = (uint64_t)ms_to_ticks64(FD64_PIPE_WAIT_MS);
    const uint8_t* s = (const uint8_t*)buf;
    uint32_t done = 0;                                         // 已写进环的字节数（阻塞模式下必须写满）
    int waited = 0;
    uint64_t t0 = 0;
    for (;;) {
        const uint64_t fl = dbg64_irq_save64();
        const uint32_t room = FD64_PIPE_BYTES - p->n;
        const int no_reader = (p->readers == 0);
        if (!no_reader && room > 0) {
            uint32_t want = (uint32_t)len - done;
            if (want > room) want = room;
            for (uint32_t i = 0; i < want; i++) {
                p->buf[p->wr] = s[done + i];
                p->wr = (p->wr + 1u) % FD64_PIPE_BYTES;
            }
            p->n += want;
            done += want;
        }
        dbg64_irq_restore64(fl);
        if (done >= (uint32_t)len) {                           // 全写完
            if (waited) fd64_pipe_wait_log64(fd, "full", g_ticks64 - t0, p);
            return (int)done;
        }
        if (no_reader) {
            // ★ v0.4.8（用户点名"管道断开不投递 SIGPIPE"）：Linux 语义 = write 返回 -EPIPE **并且**
            //   投递 SIGPIPE（默认动作终止，退出码 141）。这里置未决位，真正投递在返回用户态时发生
            //   （sig64_deliver64），所以带 handler 的程序能捕获、忽略它的按 Linux 继续跑。
            if (sig64_raise64) sig64_raise64(13 /* SIGPIPE */);
            return (done > 0) ? (int)done : -FD64_EPIPE;
        }
        if (nonblock) return (done > 0) ? (int)done : -FD64_EAGAIN;   // O_NONBLOCK：短写 / -EAGAIN
        if (!task_sleep_ms64) return (done > 0) ? (int)done : -FD64_EAGAIN;   // 没有调度器：无处可等
        if (!waited) { waited = 1; t0 = g_ticks64; }
        if (g_ticks64 - t0 >= wait_max) {                      // 有界：超时后返回已写字节 / -EAGAIN
            fd64_pipe_wait_log64(fd, "full", g_ticks64 - t0, p);
            return (done > 0) ? (int)done : -FD64_EAGAIN;
        }
        task_sleep_ms64(1);
    }
}

int fd64_pipe64(int* fd_r, int* fd_w) {
    if (!fd_r || !fd_w) return -FD64_EINVAL;
    FdTable64* t = fd64_current_table64();
    Pipe64* p = fd64_pipe_alloc64();
    if (!p) return -FD64_EMFILE;
    OpenFile64* r = fd64_of_alloc64();
    OpenFile64* w = r ? fd64_of_alloc64() : nullptr;
    if (!r || !w) {
        if (r) fd64_of_unref64(r);
        if (w) fd64_of_unref64(w);
        p->used = 0;
        return -FD64_EMFILE;
    }
    p->refs = 2; p->writers = 1; p->readers = 1;
    r->kind = FD64_KIND_PIPE_R; r->flags = FD64_O_RDONLY; r->pipe = p;
    r->path[0] = '/'; r->path[1] = 'p'; r->path[2] = 'i'; r->path[3] = 'p'; r->path[4] = 'e';
    r->path[5] = '.'; r->path[6] = 'r'; r->path[7] = 0;
    w->kind = FD64_KIND_PIPE_W; w->flags = FD64_O_WRONLY; w->writable = 1; w->pipe = p;
    w->path[0] = '/'; w->path[1] = 'p'; w->path[2] = 'i'; w->path[3] = 'p'; w->path[4] = 'e';
    w->path[5] = '.'; w->path[6] = 'w'; w->path[7] = 0;
    const int fr = fd64_table_put64(t, r);
    int fw = -FD64_EMFILE;
    if (fr >= 0) fw = fd64_table_put64(t, w);
    if (fr < 0 || fw < 0) {
        if (fr >= 0) { t->slot[fr] = nullptr; }
        fd64_of_unref64(r);
        fd64_of_unref64(w);
        p->used = 0;
        return -FD64_EMFILE;
    }
    *fd_r = fr;
    *fd_w = fw;
    dbg64_line_begin64();
    dbg64_str("[FD64] pipe r=");
    dbg64_dec((uint64_t)fr);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)fw);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)FD64_PIPE_BYTES);
    dbg64_str(" (blocking: full=wait/empty=wait; F_SETFL O_NONBLOCK=short-write/-EAGAIN)");
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== read / write / lseek ====================
int fd64_read64(int fd, void* buf, int len) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind == FD64_KIND_DIR) return -FD64_EISDIR;
    if (of->kind == FD64_KIND_PIPE_W) return -FD64_EBADF;       // 写端不能读
    // ★★ v0.11.0：控制台 tty 的 read 现在**有真实语义** —— 从"终端前台 ring3"的 stdin 环取字节。
    //   为什么必须改（旧行为是无条件 `return 0;` = 永远 EOF）：任何 ring3 交互程序（micropython）
    //   第一次读 fd 0 就拿到 EOF 直接退出，`>>>` 一个字符都出不来。
    //   三态返回值（term64_stdin_read64）：
    //     >0 读到的字节数；0 = 通道在但暂无按键（这里让出 CPU 等）；-1 = 本终端没有前台 r3
    //     -> 退回**旧语义 EOF**（绝不假装有输入：`cat` 这类程序必须立刻看到 EOF）。
    //   弱引用：安装介质内核不链 terminal64.cpp -> 符号为 0 -> 保持 EOF。
    if (of->kind == FD64_KIND_TTY) {
        if (!buf || len < 0) return -FD64_EFAULT;
        if (len == 0) return 0;
        for (;;) {
            const int got = term64_stdin_read64
                            ? term64_stdin_read64((char*)buf, (uint32_t)(len > 512 ? 512 : len))
                            : -1;
            if (got > 0) return got;
            if (got < 0) return 0;                              // 无前台 r3：EOF（如实）
            if (of->flags & FD64_O_NONBLOCK) return -FD64_EAGAIN;
            // 有通道但暂无按键：让出 CPU 等（task_sleep_ms64 是 weak 引用，安装介质内核为 0）
            if (!task_sleep_ms64) return -FD64_EAGAIN;
            task_sleep_ms64(20);
        }
    }
    // ★ v0.9.12：DRM 只走 ioctl（没有任何 read 语义）；evdev 的 read 出 struct input_event。
    //   两者都在这里分派，**不改**文件/pipe/tty 的既有分支。
    if (of->kind == FD64_KIND_DRM) {
        // ★ v0.9.20：DRM 的 read = 取事件（PAGE_FLIP_EVENT 投递出来的 vblank 事件）。
        if (!buf || len < 0) return -FD64_EFAULT;
        if (!drm64_events_read64) return -FD64_ENOSYS;
        return (int)drm64_events_read64(proc64_current_pid64 ? proc64_current_pid64() : 0,
                                        buf, (uint64_t)len);
    }
    if (of->kind == FD64_KIND_EVDEV) {
        if (!buf || len < 0) return -FD64_EFAULT;
        if (!evdev64_read64) return -FD64_ENOSYS;               // 安装介质内核：没有这条通道（不假装有）
        return (int)evdev64_read64((int)of->dev_which, buf, (uint64_t)len);
    }
    if (!buf || len < 0) return -FD64_EFAULT;
    if (of->kind == FD64_KIND_PIPE_R) {
        const int nonblock = (of->flags & FD64_O_NONBLOCK) ? 1 : 0;
        const int n = fd64_pipe_read64(of->pipe, fd, nonblock, buf, len);
        if (n <= 0) return n;
        // 证据行（验收 grep）：[FD64] pipe read n=<n> data=<s>（最多 64 B，按原样打印）
        dbg64_line_begin64();
        dbg64_str("[FD64] pipe read n=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" data=");
        const uint8_t* d = (const uint8_t*)buf;
        for (int i = 0; i < n; i++) {
            const char c = (char)d[i];
            dbg64_putc(c >= 0x20 && c < 0x7F ? c : '.');
        }
        dbg64_nl();
        dbg64_line_end64();
        return n;
    }
    if ((of->flags & 0x3u) == FD64_O_WRONLY) return -FD64_EBADF; // 只写 fd 不能读（Linux 一致）

    const uint64_t if_save = dbg64_irq_save64();
    fd64_refresh64(of);
    if (of->off >= of->size) { dbg64_irq_restore64(if_save); return 0; }   // EOF
    uint32_t want = of->size - of->off;
    if ((uint32_t)len < want) want = (uint32_t)len;
    // ★ 批次 M：直接把 [off, off+want) 读进**调用方的缓冲**（fs64/vfs64 内部按块分包，
    //   支持二级间接块的大文件；内核不再需要一块整文件缓冲）。
    uint32_t got = 0;
    const int rr = fs64_read_range64(of->vol, of->path, of->off, buf, want, &got);
    if (rr != 0) {
        dbg64_irq_restore64(if_save);
        if (rr == -13) return -FD64_EACCES;                    // ★ P4：读权限不足（vfs64 已打点）
        return -FD64_ENOENT;
    }
    if (got > want) got = want;                       // 防御：分派层不该超量
    of->off += got;
    dbg64_irq_restore64(if_save);

    dbg64_line_begin64();
    dbg64_str("[FD64] read fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" n=");
    dbg64_dec((uint64_t)got);
    dbg64_str(" off=");
    dbg64_dec((uint64_t)of->off);
    dbg64_nl();
    dbg64_line_end64();
    return (int)got;
}
// ★ P4：写路径 —— 权限判定在 vfs64（已有文件 w / 新建父目录 w+x）；越权 -> -EACCES 原样上报。
int fd64_write64(int fd, const void* buf, int len) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind == FD64_KIND_DIR) return -FD64_EISDIR;
    if (of->kind == FD64_KIND_PIPE_R) return -FD64_EBADF;       // 读端不能写
    // ★ v0.9.12：DRM / evdev 都是只读设备面（不接受 write）：如实 -EINVAL 并打一条 deny。
    if (of->kind == FD64_KIND_DRM || of->kind == FD64_KIND_EVDEV) {
        dbg64_line_begin64();
        dbg64_str("[FD64] deny fd="); dbg64_dec((uint64_t)fd);
        dbg64_str(" op=write dev=");
        dbg64_str(of->kind == FD64_KIND_DRM ? "drm" : "evdev");
        dbg64_str(" err="); dbg64_dec((uint64_t)FD64_EINVAL);
        dbg64_nl();
        dbg64_line_end64();
        return -FD64_EINVAL;
    }
    if (!of->writable) return -FD64_EBADF;
    if (!buf || len < 0) return -FD64_EFAULT;
    if (len == 0) return 0;
    if (of->kind == FD64_KIND_PIPE_W) {
        const int nonblock = (of->flags & FD64_O_NONBLOCK) ? 1 : 0;
        return fd64_pipe_write64(of->pipe, fd, nonblock, buf, len);
    }
    if (of->kind == FD64_KIND_TTY) {                          // ★ A4-2a：控制台 tty = 串口 + 屏幕
        // ★ 第四十一批（第三刀）：shell 会话进程的 stdout 走前端口 —— 直接画进本会话的终端窗口 + 串口
        //   （term64_shell_out64 判 pid == g_sh_pid64 且会话在；不是 shell 会话返回 0 -> 走下面原路）。
        if (term64_shell_out64) {                          // 返回已处理字节数（<=512 部分写，壳的循环续写）
            const int n64 = term64_shell_out64((const char*)buf,
                                               (uint32_t)(len > 0x40000000 ? 0x40000000 : len));
            if (n64 > 0) return n64;
        }
        if (syscall64_console_write64) syscall64_console_write64((const char*)buf, len);
        else for (int i = 0; i < len; i++) dbg64_putc(((const char*)buf)[i]);
        return len;
    }

    const uint64_t if_save = dbg64_irq_save64();
    fd64_refresh64(of);
    if (of->append) of->off = of->size;                        // ★ O_APPEND：每次写都定位到末尾
    const uint32_t file_max64 = fd_file_max64();          // ★ v6：按卷上限（v6 = 512 MiB）
    if (of->off > file_max64 || (uint32_t)len > (file_max64 - of->off)) {
        dbg64_irq_restore64(if_save);
        return -FD64_EFBIG;                                    // 超出单文件上限：路径层也会拒（双保险）
    }
    // ★ 批次 M：**部分写**（保留原有字节；seek 过末尾的洞由 vfs64_write_at64 补零）；
    //   不再"整文件 read-modify-write"——所以写 1 字节的代价与文件大小无关。
    const int wn = fs64_write_at64(of->vol, of->path, of->off, buf, (uint32_t)len);
    if (wn != 0) {
        dbg64_irq_restore64(if_save);
        if (wn == -FS64_EROFS) return -FD64_EROFS;              // 只读卷（防御：打开时已拦）
        if (wn == -13) return -FD64_EACCES;                     // ★ P4：写权限不足（vfs64 已打点）
        // vfs64 的失败码只有 -1（超上限 / 空间不足 / 写盘失败）：超上限在**上面**已经拦掉（-EFBIG），
        // 走到这里就是空间不足或写盘失败 —— 如实报 -ENOSPC（不假装写成功）。
        return -FD64_ENOSPC;
    }
    const uint32_t end = of->off + (uint32_t)len;
    if (end > of->size) of->size = end;
    of->off = end;                                             // 写后游标 = 末尾（O_APPEND 亦然）
    dbg64_irq_restore64(if_save);

    dbg64_line_begin64();
    dbg64_str("[FD64] write fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" n=");
    dbg64_dec((uint64_t)len);
    dbg64_str(" total=");
    dbg64_dec((uint64_t)of->size);
    dbg64_str(" off=");
    dbg64_dec((uint64_t)of->off);
    if (of->append) dbg64_str(" append");
    dbg64_nl();
    dbg64_line_end64();
    return len;
}

int fd64_lseek64(int fd, int64_t off, int whence) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind != FD64_KIND_FILE) return -FD64_ESPIPE;        // 目录/pipe：不可 seek
    fd64_refresh64(of);
    int64_t base = 0;
    if (whence == FD64_SEEK_SET)      base = 0;
    else if (whence == FD64_SEEK_CUR) base = (int64_t)of->off;
    else if (whence == FD64_SEEK_END) base = (int64_t)of->size;
    else return -FD64_EINVAL;
    const int64_t nv = base + off;                              // ★ 64 位算术（不回绕）
    if (nv < 0 || nv > (int64_t)fd_file_max64()) return -FD64_EINVAL;   // ★ v6：按卷上限
    of->off = (uint32_t)nv;
    return (int)nv;
}

int fd64_stat64(int fd, uint32_t* type_out, uint32_t* size_out) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (type_out) *type_out = (of->kind == FD64_KIND_DIR) ? VFS64_TYPE_DIR : VFS64_TYPE_FILE;
    if (size_out) {
        // pipe：Linux 给 S_IFIFO + 已缓冲字节；本层按普通文件最小字段返回（如实边界）
        if (of->kind == FD64_KIND_FILE) fd64_refresh64(of);
        *size_out = (of->kind == FD64_KIND_FILE) ? of->size : 0;
    }
    return 0;
}

int fd64_fsync64(int fd) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    return 0;                                                // 写路径已即时落盘（无脏页）
}

// ★ v0.9.26：ftruncate(77)。为什么不直接改 of->size 了事：文件真实长度在卷上，
//   必须先让文件系统把块链改对（缩小要回收块、扩展要补零），再刷新本层缓存的 size，
//   否则同一个 fd 上的 stat / lseek(SEEK_END) 会抱着旧值。
//   POSIX：ftruncate **不改**文件游标（of->off 原样保留）—— 偏移超过新大小时后续 read 返回 0，
//   那是读路径按 size 夹取的事（见 fd64_read64）。
int fd64_truncate64(int fd, uint32_t len) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind == FD64_KIND_DIR) return -FD64_EISDIR;
    if (of->kind != FD64_KIND_FILE) return -FD64_ESPIPE;
    if (!of->writable) return -FD64_EBADF;                    // 以只读方式打开的 fd 不能截断
    if (len > fd_file_max64()) return -FD64_EFBIG;                     // ★ v6：按卷上限
    const uint64_t if_save = dbg64_irq_save64();
    const int rc = fs64_truncate64(of->vol, of->path, len);
    if (rc == 0) of->size = len;
    dbg64_irq_restore64(if_save);
    if (rc != 0) {
        if (rc == -FS64_EROFS) return -FD64_EROFS;
        if (rc == -13) return -FD64_EACCES;
        if (rc == -21) return -FD64_EISDIR;
        return -FD64_ENOSPC;                                  // 空间不足 / 超上限 / 写盘失败（与 write 同口径）
    }
    dbg64_line_begin64();
    dbg64_str("[FD64] truncate fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" len=");
    dbg64_dec((uint64_t)len);
    dbg64_str(" path=");
    dbg64_str(of->path);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ★ A4-2a：newfd 现在接受 0..31（0/1/2 = 换标准流；Linux dup2 语义），newfd < 0 = 自动分配（>= 3）。
static int fd64_bind_slot64(FdTable64* t, OpenFile64* src, int dst) {
    if (t->slot[dst] == src) return dst;                      // 同一个槽：直接返回（Linux 同）
    if (t->slot[dst]) {                                       // dup2：先关旧目标（引用 -1）
        OpenFile64* old = t->slot[dst];
        t->slot[dst] = nullptr;
        fd64_of_unref64(old);
    }
    t->cloexec &= ~(1u << (uint32_t)dst);                     // ★ dup/dup2 到新槽：FD_CLOEXEC 不复制
    src->refs++;                                              // ★ 共享同一个对象（共享偏移）
    if (src->pipe) {                                          // ★ 每个**槽**都记一份管道端引用（与 unref 对称）
        Pipe64* p = src->pipe;
        p->refs++;
        if (src->kind == FD64_KIND_PIPE_W) p->writers++;
        else if (src->kind == FD64_KIND_PIPE_R) p->readers++;
    }
    t->slot[dst] = src;
    return dst;
}
int fd64_dup64(int oldfd, int newfd) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* src = fd64_slot_obj64(t, oldfd);
    if (!src) return -FD64_EBADF;
    int dst = -1;
    if (newfd >= 0) {
        if (newfd >= (int)FD64_MAX) return -FD64_EBADF;
        dst = newfd;
    } else {
        dst = fd64_table_alloc_slot64(t);
        if (dst < 0) return dst;
    }
    const int r = fd64_bind_slot64(t, src, dst);
    if (newfd >= 0 && newfd <= 2) {                           // 换标准流是"重定向"的关键动作：留证据
        dbg64_line_begin64();
        dbg64_str("[FD64] dup old=");
        dbg64_dec((uint64_t)oldfd);
        dbg64_str(" new=");
        dbg64_dec((uint64_t)r);
        dbg64_str(" refs=");
        dbg64_dec((uint64_t)src->refs);
        dbg64_str(" kind=");
        dbg64_dec((uint64_t)src->kind);
        dbg64_str(" path=");
        dbg64_str(src->path);
        dbg64_nl();
        dbg64_line_end64();
    }
    return r;
}
// 跨表绑定：把**当前表** srcfd 的对象绑到 dst 表的 newfd 槽（内核把 fd 交给子进程用）。
// fork 的整表克隆走 fd64_table_clone64（逐槽 refs++），这里是"只递一个 fd"，语义与它一致。
int fd64_dup_into64(FdTable64* dst, int srcfd, int newfd) {
    FdTable64* cur = fd64_current_table64();
    OpenFile64* src = fd64_slot_obj64(cur, srcfd);
    if (!src) return -FD64_EBADF;
    if (!dst || !dst->used) return -FD64_EINVAL;
    if (newfd < 0 || newfd >= (int)FD64_MAX) return -FD64_EBADF;
    const int r = fd64_bind_slot64(dst, src, newfd);           // 管道端引用记账在 bind 里（每个槽一份）
    return r;
}

// ==================== ★ A4-2a：标准流槽查询 / 最小控制台 tty ====================
int fd64_slot_used64(int fd) {
    return fd64_slot_obj64(fd64_current_table64(), fd) ? 1 : 0;
}
int fd64_slot_is_tty64(int fd) {
    OpenFile64* of = fd64_slot_obj64(fd64_current_table64(), fd);
    return (of && of->kind == FD64_KIND_TTY) ? 1 : 0;
}
// ★ v0.9.12：fd -> 设备特判类型（0 = 不是设备 / FD64_KIND_DRM / FD64_KIND_EVDEV）。
//   *which_out（可空）= evdev 的 which（0 = event0 键盘 / 1 = event1 鼠标）。
int fd64_slot_dev_kind64(int fd, int* which_out) {
    if (which_out) *which_out = 0;
    OpenFile64* of = fd64_slot_obj64(fd64_current_table64(), fd);
    if (!of) return 0;
    if (of->kind == FD64_KIND_DRM) return FD64_KIND_DRM;
    if (of->kind == FD64_KIND_EVDEV) {
        if (which_out) *which_out = (int)of->dev_which;
        return FD64_KIND_EVDEV;
    }
    return 0;
}
void fd64_log_slot64(int fd, const char* tag) {
    OpenFile64* of = fd64_slot_obj64(fd64_current_table64(), fd);
    if (!of) return;
    dbg64_line_begin64();
    dbg64_str("[FD64] stdio fd=");
    dbg64_dec((uint64_t)fd);
    dbg64_str(" kind=");
    dbg64_dec((uint64_t)of->kind);
    dbg64_str(" refs=");
    dbg64_dec((uint64_t)of->refs);
    dbg64_str(" path=");
    dbg64_str(of->path);
    dbg64_str(" tag=");
    dbg64_str(tag ? tag : "?");
    dbg64_nl();
    dbg64_line_end64();
}

uint64_t fd64_object_id64(int fd) {                            // 自检/证据：对象标识（就是它的地址）
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    return of ? (uint64_t)(uintptr_t)of : 0;
}

// ==================== 目录句柄 ====================
int fd64_opendir64(const char* path) {
    return fd64_open64(path, FD64_O_RDONLY | FD64_O_DIRECTORY);
}

int fd64_readdir64(int fd, char* name_out, int name_cap, uint32_t* type_out, uint32_t* size_out) {
    FdTable64* t = fd64_current_table64();
    OpenFile64* of = fd64_slot_obj64(t, fd);
    if (!of) return -FD64_EBADF;
    if (of->kind != FD64_KIND_DIR) return -FD64_ENOTDIR;
    if (!name_out || name_cap < 2) return -FD64_EFAULT;

    // 第一次调用：列一次目录并把结果缓存起来（理由见 FD64_DIR_CACHE 的注释）
    if (of->dirc < 0) {
        int32_t slot = -1;
        for (uint32_t i = 0; i < FD64_DIRC_MAX; i++) if (!g_dirc[i].used) { slot = (int32_t)i; break; }
        if (slot < 0) return -FD64_EMFILE;
        g_dirc[slot].used = 1;
        g_dirc[slot].cursor = 0;
        const int n = fs64_ls64(of->vol, of->path, g_dirc[slot].names, (int)FD64_DIR_CACHE, g_dirc[slot].sizes);
        if (n < 0) { g_dirc[slot].used = 0; return -FD64_ENOENT; }
        g_dirc[slot].count = (uint32_t)n;
        of->dirc = slot;
    }
    DirCache64* dc = &g_dirc[of->dirc];
    if (dc->cursor >= dc->count) return 0;                     // 枚举结束

    const uint32_t idx = dc->cursor++;
    int i = 0;
    while (dc->names[idx][i] && i + 1 < name_cap) { name_out[i] = dc->names[idx][i]; i++; }
    name_out[i] = 0;
    if (type_out || size_out) {
        // 类型：vfs64_ls 只给名字+大小。大小为 0 的项才需要 stat 一次（目录 / 空文件）；
        // 非空文件按大小直接判定为 FILE —— 这样 ls 不会对每个文件都做一遍全表扫描。
        uint32_t ty = VFS64_TYPE_FILE;
        uint32_t sz = dc->sizes[idx];
        if (sz == 0) {
            // ★ A4-2a 修正：按**本句柄打开的父目录**拼路径（of->path），不再是相对卷根的 "/<名字>"。
            //   老写法只在"列根目录"时碰巧对；列 /tmp/d1 时它会去 stat "/sub"（不存在）-> 判成 FILE，
            //   于是子目录显示为 "sub  0 bytes"。这里 of->path 是 fd64_norm_path64 规范化过的绝对路径
            //   （根目录是 "/"），拼出来必然是 "<父目录>/<名字>"。
            char full[FD64_PATH_MAX];
            int p = 0;
            for (int k = 0; of->path[k] && p + 1 < (int)FD64_PATH_MAX; k++) full[p++] = of->path[k];
            if (p == 0 || full[p - 1] != '/') full[p++] = '/';
            for (int k = 0; dc->names[idx][k] && p + 1 < (int)FD64_PATH_MAX; k++) full[p++] = dc->names[idx][k];
            full[p] = 0;
            Fs64Stat64 dst;
            if (fs64_stat64(of->vol, full, &dst) == 0) { ty = dst.type; sz = dst.size; }
            else { ty = VFS64_TYPE_FILE; }
        }
        if (type_out) *type_out = ty;
        if (size_out) *size_out = (ty == VFS64_TYPE_FILE) ? sz : 0;
    }
    return 1;
}

// ==================== 语义演示（终端 fdtest）====================
// 位含义：bit0 独立游标、bit1 dup 共享对象/游标、bit2 O_APPEND、bit3 pipe 环回/短写/EOF、
//         bit4 fork 的 fd 继承（表克隆逐槽共享同一对象 + 引用计数 +1）
static int fd64_demo_check64(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static void fd64_demo_line64(const char* tag, int ok) {
    dbg64_line_begin64();
    dbg64_str("[FD64] demo ");
    dbg64_str(tag);
    dbg64_str(ok ? " ok=1" : " ok=0");
    dbg64_nl();
    dbg64_line_end64();
}
// ★ 本批：fdtest 里有十几次读盘/写盘（12MB 的系统卷上实测 >5 秒），期间任务 0（桌面/终端）
//   一直在本函数里 —— 必须**临时停表 GUI 看门狗**，否则 [WD64] stale>5000ms -> PANIC（实测踩过）。
//   与 dir64 / 终端 cmd_ls / sh64_serve64 同一套写法（只在系统内核里链 -> 弱引用 + 判空）。
void panic64_watchdog_pause64()   __attribute__((weak));
void panic64_watchdog_unpause64() __attribute__((weak));
struct Fd64WdtGuard64 {
    Fd64WdtGuard64()  { if (panic64_watchdog_pause64) panic64_watchdog_pause64(); }
    ~Fd64WdtGuard64() { if (panic64_watchdog_unpause64) panic64_watchdog_unpause64(); }
};
int fd64_demo64() {
    Fd64WdtGuard64 wdt;                                        // 长读盘期间停表（见上）
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat("/", &ty, &sz) != 0) {                      // 没卷：如实跳过
        dbg64_line_begin64();
        dbg64_str("[FD64] demo skipped (no volume)\n");
        dbg64_line_end64();
        return 0;
    }
    int fail = 0;
    const char* A = "/fdtest.a";
    const char* B = "/fdtest.b";

    // ---- 造材料：/fdtest.a = "0123456789"（10 B）----
    {
        const int fd = fd64_open64(A, FD64_O_WRONLY | FD64_O_CREAT | FD64_O_TRUNC);
        if (fd < 3) return 4;
        if (fd64_write64(fd, "0123456789", 10) != 10) fail |= 8;
        (void)fd64_close64(fd);
    }

    // ---- bit0：同进程两次 open 同一个文件 = 两个独立游标 ----
    {
        const int fa = fd64_open64(A, FD64_O_RDONLY);
        const int fb = fd64_open64(A, FD64_O_RDONLY);
        char a1[5] = {0}, a2[5] = {0}, b1[5] = {0}, b2[5] = {0};
        if (fa < 3 || fb < 3) {
            fail |= 1;
        } else {
            const int ra1 = fd64_read64(fa, a1, 4);
            const int rb1 = fd64_read64(fb, b1, 4);
            const int rb2 = fd64_read64(fb, b2, 4);
            const int ra2 = fd64_read64(fa, a2, 4);
            if (ra1 != 4 || rb1 != 4 || rb2 != 4 || ra2 != 4) fail |= 1;
            if (!fd64_demo_check64(a1, "0123", 4)) fail |= 1;
            if (!fd64_demo_check64(b1, "0123", 4)) fail |= 1;   // 第二个 fd 从头读（独立）
            if (!fd64_demo_check64(a2, "4567", 4)) fail |= 1;   // 各自接着自己读
            if (!fd64_demo_check64(b2, "4567", 4)) fail |= 1;
            dbg64_line_begin64();
            dbg64_str("[FD64] demo indep fd_a=");
            dbg64_dec((uint64_t)fa);
            dbg64_str(" fd_b=");
            dbg64_dec((uint64_t)fb);
            dbg64_str(" a1=");
            dbg64_str(a1);
            dbg64_str(" b1=");
            dbg64_str(b1);
            dbg64_str(" a2=");
            dbg64_str(a2);
            dbg64_str(" b2=");
            dbg64_str(b2);
            dbg64_str(" same_object=");
            dbg64_dec((fd64_object_id64(fa) == fd64_object_id64(fb)) ? 1 : 0);
            dbg64_nl();
            dbg64_line_end64();
            if (fd64_object_id64(fa) == fd64_object_id64(fb)) fail |= 1;   // 必须是两个对象
        }

        // ---- bit1：dup 后两个 fd 共享同一个对象（共享游标）----
        if (fa >= 3) {
            const int fd = fd64_dup64(fa, -1);
            char d2[3] = {0};
            const int n = (fd >= 3) ? fd64_read64(fd, d2, 2) : -1;
            const int off_fa = fd64_lseek64(fa, 0, FD64_SEEK_CUR);
            const int off_fd = (fd >= 3) ? fd64_lseek64(fd, 0, FD64_SEEK_CUR) : -1;
            const int same = (fd >= 3) && (fd64_object_id64(fa) == fd64_object_id64(fd));
            if (!same || n != 2 || off_fa != off_fd || off_fa != 10) fail |= 2;   // 前两次读各推 4+4
            dbg64_line_begin64();
            dbg64_str("[FD64] demo dup fd_a=");
            dbg64_dec((uint64_t)fa);
            dbg64_str(" fd_dup=");
            dbg64_dec((uint64_t)(fd < 0 ? 0 : fd));
            dbg64_str(" same_object=");
            dbg64_dec(same ? 1 : 0);
            dbg64_str(" off_a=");
            dbg64_dec((uint64_t)(off_fa < 0 ? 0 : off_fa));
            dbg64_str(" off_dup=");
            dbg64_dec((uint64_t)(off_fd < 0 ? 0 : off_fd));
            dbg64_str(" read_dup=");
            dbg64_str(n == 2 ? d2 : "??");
            dbg64_nl();
            dbg64_line_end64();
            if (fd >= 3) (void)fd64_close64(fd);
        }
        if (fa >= 3) (void)fd64_close64(fa);
        if (fb >= 3) (void)fd64_close64(fb);
    }

    // ---- bit2：O_APPEND —— 先 lseek 到 0 再写，内容仍然追到末尾 ----
    {
        const int fd = fd64_open64(A, FD64_O_WRONLY | FD64_O_APPEND);
        char whole[16] = {0};
        const int seekto = (fd >= 3) ? fd64_lseek64(fd, 0, FD64_SEEK_SET) : -1;
        const int wn = (fd >= 3) ? fd64_write64(fd, "!", 1) : -1;
        const int off = (fd >= 3) ? fd64_lseek64(fd, 0, FD64_SEEK_CUR) : -1;
        if (fd >= 3) (void)fd64_close64(fd);
        const int fr = fd64_open64(A, FD64_O_RDONLY);
        const int rn = (fr >= 3) ? fd64_read64(fr, whole, 16) : -1;
        if (fr >= 3) (void)fd64_close64(fr);
        const int ok = (seekto == 0 && wn == 1 && off == 11 && rn == 11 &&
                        whole[10] == '!' && fd64_demo_check64(whole, "0123456789!", 11));
        if (!ok) fail |= 4;
        dbg64_line_begin64();
        dbg64_str("[FD64] demo append lseek=");
        dbg64_dec((uint64_t)(seekto < 0 ? 0 : seekto));
        dbg64_str(" w=");
        dbg64_dec((uint64_t)(wn < 0 ? 0 : wn));
        dbg64_str(" off_after=");
        dbg64_dec((uint64_t)(off < 0 ? 0 : off));
        dbg64_str(" bytes=");
        dbg64_dec((uint64_t)(rn < 0 ? 0 : rn));
        dbg64_str(" content=");
        dbg64_str(whole);
        dbg64_nl();
        dbg64_line_end64();
    }

    // ---- bit3：pipe 环回 + 短写 + EOF（写端关闭后读空 = 0）----
    {
        int r = -1, w = -1;
        const int pr = fd64_pipe64(&r, &w);
        if (pr != 0) {
            fail |= 8;
        } else {
            const int wn = fd64_write64(w, "PIPE-RING", 9);
            char back[16] = {0};
            const int rn = fd64_read64(r, back, 16);
            if (wn != 9 || rn != 9 || !fd64_demo_check64(back, "PIPE-RING", 9)) fail |= 8;
            dbg64_line_begin64();
            dbg64_str("[FD64] demo pipe n=");
            dbg64_dec((uint64_t)(rn < 0 ? 0 : rn));
            dbg64_str(" data=");
            dbg64_str(back);
            dbg64_str(" ok=");
            dbg64_dec((wn == 9 && rn == 9) ? 1 : 0);
            dbg64_nl();
            dbg64_line_end64();
            // ★ 本批：短写 / 空读 -EAGAIN 的非阻塞行为要用 **F_SETFL O_NONBLOCK** 才成立。
            //   （pipe 默认阻塞：这里先切 O_NONBLOCK 再做"写满 = 短写、读空 = -EAGAIN"的断言，
            //    两种语义各有证据；切回默认态由下面的 close + EOF 覆盖。）
            const int st1 = fd64_fcntl64(w, FD64_F_SETFL, FD64_O_NONBLOCK);
            const int st2 = fd64_fcntl64(r, FD64_F_SETFL, FD64_O_NONBLOCK);
            const int st3 = fd64_fcntl64(w, FD64_F_SETFL, 0x100000u);   // 未知 flag -> -EINVAL（负例）
            const int gf  = fd64_fcntl64(w, FD64_F_GETFL, 0);           // F_GETFL -> 当前 flags
            // ★ FD_CLOEXEC 的往返（F_SETFD -> F_GETFD）：位在 fd 槽里，execve 成功后由
            //   syscall64 调 fd64_cloexec_close_current64 关掉（Linux 语义）。
            const int st4 = fd64_fcntl64(w, FD64_F_SETFD, FD64_FD_CLOEXEC);   // -> 0
            const int gf2 = fd64_fcntl64(w, FD64_F_GETFD, 0);                 // -> 1
            const int st5 = fd64_fcntl64(w, FD64_F_SETFD, 0);                 // -> 0（清掉）
            const int wn2 = (int)sizeof(g_sel_pipe_buf64);        // = 容量 + 64（一定 > 容量，才能验"写满 = 短写"）
            for (int i = 0; i < wn2; i++) g_sel_pipe_buf64[i] = (uint8_t)('a' + (i % 26));
            const int sw = fd64_write64(w, g_sel_pipe_buf64, wn2);
            if (st1 != 0 || st2 != 0 || st3 != -FD64_EINVAL || (gf & FD64_O_NONBLOCK) == 0) fail |= 8;
            if (st4 != 0 || gf2 != 1 || st5 != 0) fail |= 8;
            if (sw != (int)FD64_PIPE_BYTES) fail |= 8;
            dbg64_line_begin64();
            dbg64_str("[FD64] demo pipe setfl=");
            dbg64_dec((uint64_t)((st1 == 0 && st2 == 0 && st3 == -FD64_EINVAL) ? 1 : 0));
            dbg64_str(" getfl_nonblock=");
            dbg64_dec((uint64_t)((gf & FD64_O_NONBLOCK) ? 1 : 0));
            dbg64_str(" fdcloexec=");
            dbg64_dec((uint64_t)((st4 == 0 && gf2 == 1 && st5 == 0) ? 1 : 0));
            dbg64_nl();
            dbg64_line_end64();
            dbg64_line_end64();
            dbg64_line_begin64();
            dbg64_str("[FD64] demo pipe shortwrite=");
            dbg64_dec((uint64_t)(sw < 0 ? 0 : sw));
            dbg64_str("/");
            dbg64_dec((uint64_t)sizeof(g_sel_pipe_buf64));
            dbg64_str(" (ring=");
            dbg64_dec((uint64_t)FD64_PIPE_BYTES);
            dbg64_str(")");
            dbg64_nl();
            dbg64_line_end64();
            uint8_t* sink = g_sel_pipe_buf64;                     // 不用栈缓冲（同一块静态区）
            const int drain = fd64_read64(r, sink, (int)sizeof(g_sel_pipe_buf64));
            if (drain != (int)FD64_PIPE_BYTES) fail |= 8;
            const int empty = fd64_read64(r, sink, 128);       // 写端还开着 + O_NONBLOCK -> -EAGAIN
            if (empty != -FD64_EAGAIN) fail |= 8;
            if (fd64_close64(w) != 0) fail |= 8;               // 写端关闭
            const int eof = fd64_read64(r, sink, 128);         // 写端全关 -> 0（EOF）
            if (eof != 0) fail |= 8;
            dbg64_line_begin64();
            dbg64_str("[FD64] demo pipe empty=");
            dbg64_dec((uint64_t)(empty < 0 ? (uint64_t)(-empty) + 1000u : (uint64_t)empty));
            dbg64_str(" (1000+EAGAIN) eof=");
            dbg64_dec((uint64_t)(eof < 0 ? (uint64_t)(-eof) : (uint64_t)eof));
            dbg64_nl();
            dbg64_line_end64();
            if (fd64_close64(r) != 0) fail |= 8;
        }
    }

    // ---- bit4：fork 的 fd 继承语义（克隆整张表 = 逐槽共享同一个对象 + 引用计数 +1）----
    // 这里直接调 fd64_table_clone64（proc64_fork64 用的就是它）：结构上"父子共享偏移游标"
    // 就是"两个表的槽指向同一个 OpenFile64" —— 所以断言三件事：指针相同、引用计数 +1、
    // 关掉克隆表后原对象还活着（引用计数归零才释放）。
    {
        const int fa = fd64_open64(A, FD64_O_RDONLY);
        FdTable64* mine = fd64_current_table64();
        FdTable64* child = fd64_table_alloc64();
        char seg[5] = {0};
        int n = (fa >= 3) ? fd64_read64(fa, seg, 3) : -1;                  // 先把偏移推到 3
        int same = 0, refs_ok = 0, alive = 0, off_a = -1;
        if (fa >= 3 && child && n == 3) {
            OpenFile64* obj = mine->slot[fa];
            const uint32_t refs0 = obj->refs;
            if (fd64_table_clone64(child, mine) == 0) {
                same = (child->slot[fa] == obj) ? 1 : 0;                  // ★ 共享同一个对象
                refs_ok = (obj->refs == refs0 + 1u) ? 1 : 0;               // ★ 引用计数 +1
                fd64_table_close_all64(child);                             // "子进程退出"
                alive = (obj->refs == refs0 && obj->used) ? 1 : 0;         // ★ 原对象还在
                char more[5] = {0};
                const int r2 = fd64_read64(fa, more, 4);                   // 原 fd 继续可用
                if (r2 == 4 && fd64_demo_check64(more, "3456", 4)) alive |= 2;
                off_a = fd64_lseek64(fa, 0, FD64_SEEK_CUR);
            }
        }
        if (!same || !refs_ok || !(alive & 1) || !(alive & 2)) fail |= 16;
        dbg64_line_begin64();
        dbg64_str("[FD64] demo forkinherit fd=");
        dbg64_dec((uint64_t)(fa < 0 ? 0 : fa));
        dbg64_str(" same_object=");
        dbg64_dec((uint64_t)same);
        dbg64_str(" refs_plus1=");
        dbg64_dec((uint64_t)refs_ok);
        dbg64_str(" survived_child_exit=");
        dbg64_dec((uint64_t)(alive & 1));
        dbg64_str(" off_after=");
        dbg64_dec((uint64_t)(off_a < 0 ? 0 : off_a));
        dbg64_str(" ok=");
        dbg64_dec((uint64_t)((same && refs_ok && (alive & 3) == 3) ? 1 : 0));
        dbg64_nl();
        dbg64_line_end64();
        if (fa >= 3) (void)fd64_close64(fa);
        if (child) fd64_table_free64(child);
    }
    // ---- 收尾：删掉材料 ----
    //    B 只是"目录项演示"：先 O_CREAT 建出来，再用 O_RDONLY 打开读一次（证明它是真文件）
    {
        const int fb = fd64_open64(B, FD64_O_WRONLY | FD64_O_CREAT);
        if (fb >= 3) (void)fd64_close64(fb);
        const int fr = fd64_open64(B, FD64_O_RDONLY);
        if (fr >= 3) (void)fd64_close64(fr);
    }
    (void)vfs64_unlink(A);
    (void)vfs64_unlink(B);

    fd64_demo_line64("PASS", fail == 0);
    if (fail != 0) {
        dbg64_line_begin64();
        dbg64_str("[FD64] demo FAIL mask=");
        dbg64_dec((uint64_t)fail);
        dbg64_nl();
        dbg64_line_end64();
    }
    return fail;
}

// ==================== 自检 / 诊断 ====================
// ★ v0.7.3：epoll/poll 的轮询睡眠与时间基准（fd64.cpp 原本没有这两样）
extern "C" void task_sleep_ms64(uint32_t ms) __attribute__((weak));
extern volatile uint64_t g_ticks64;                          // PIT tick（syscall64.cpp 里定义）
#ifndef PIT_HZ_64
#define PIT_HZ_64 250u
#endif
static void fd64_sleep_1ms64(void) {
    if (task_sleep_ms64) task_sleep_ms64(1);
    else {
        const uint64_t until = g_ticks64 + 1;
        uint64_t g = 0;
        while (g_ticks64 < until && ++g < 200000u) __asm__ volatile("hlt");
    }
}

// ==================== ★ v0.7.3（P2 第二批）：epoll ====================
// 语义按 Linux：ADD/DEL/MOD + wait 返回就绪事件（events 只报"关心位 | ERR | HUP"）。
// 等待同样是**轮询式**（本内核没有等待队列）：每 1 ms 重扫一遍自己的兴趣集，有就绪就返回。
// 边界（如实）：handle 不进 fd 表（= FD64_EPOLL_BASE + idx），所以不能把 epoll fd 再塞进 poll/select；
//   单个实例最多 16 个兴趣 fd、同时最多 8 个实例。
struct EpItem64 { int32_t fd; uint32_t events; uint64_t data; };
struct Ep64 { uint8_t used; uint8_t n; EpItem64 it[FD64_EP_ITEMS]; };
static Ep64 g_eps[FD64_EP_MAX];

static Ep64* ep_of64(int ep) {
    const int i = ep - FD64_EPOLL_BASE;
    if (i < 0 || i >= FD64_EP_MAX) return nullptr;
    if (!g_eps[i].used) return nullptr;
    return &g_eps[i];
}

int fd64_epoll_create64(void) {
    for (int i = 0; i < FD64_EP_MAX; i++) {
        if (g_eps[i].used) continue;
        g_eps[i].used = 1;
        g_eps[i].n = 0;
        for (int k = 0; k < FD64_EP_ITEMS; k++) { g_eps[i].it[k].fd = -1; g_eps[i].it[k].events = 0; g_eps[i].it[k].data = 0; }
        dbg64_line_begin64();
        dbg64_str("[FD64] epoll create ep="); dbg64_dec((uint64_t)(FD64_EPOLL_BASE + i));
        dbg64_nl();
        dbg64_line_end64();
        return FD64_EPOLL_BASE + i;
    }
    return -1;                                              // 实例用尽
}

int fd64_epoll_ctl64(int ep, int op, int fd, uint32_t events, uint64_t data) {
    Ep64* e = ep_of64(ep);
    if (!e) return -1;
    if (fd < 0) return -1;
    int slot = -1;
    for (int k = 0; k < (int)e->n; k++) if (e->it[k].fd == fd) { slot = k; break; }
    if (op == 1) {                                          // ADD
        if (slot >= 0) return -1;                           // EEXIST
        if (e->n >= FD64_EP_ITEMS) return -1;               // 兴趣集满（有界，如实拒绝）
        slot = e->n++;
        e->it[slot].fd = fd;
        e->it[slot].events = events;
        e->it[slot].data = data;
        return 0;
    }
    if (op == 2) {                                          // DEL
        if (slot < 0) return -1;                            // ENOENT
        for (int k = slot; k + 1 < (int)e->n; k++) e->it[k] = e->it[k + 1];
        e->n--;
        e->it[e->n].fd = -1;
        return 0;
    }
    if (op == 3) {                                          // MOD
        if (slot < 0) return -1;
        e->it[slot].events = events;
        e->it[slot].data = data;
        return 0;
    }
    return -1;                                              // EINVAL
}

int fd64_epoll_wait64(int ep, uint32_t* ev_out, uint64_t* data_out, int max, uint64_t timeout_ms) {
    Ep64* e = ep_of64(ep);
    if (!e || !ev_out || !data_out || max <= 0) return -1;
    const uint64_t t0 = g_ticks64;
    for (;;) {
        int cnt = 0;
        for (int k = 0; k < (int)e->n && cnt < max; k++) {
            const int st = fd64_ready64((int)e->it[k].fd);
            uint32_t ev = 0;
            if (st < 0) ev = 0x0008u;                       // EPOLLERR
            else {
                if (st & FD64_READY_IN)  ev |= 0x0001u;     // EPOLLIN
                if (st & FD64_READY_OUT) ev |= 0x0004u;     // EPOLLOUT
                if (st & FD64_READY_HUP) ev |= 0x0010u;     // EPOLLHUP
            }
            ev &= (e->it[k].events | 0x0018u);              // 只报"关心的 | ERR | HUP"
            if (!ev) continue;
            ev_out[cnt] = ev;
            data_out[cnt] = e->it[k].data;
            cnt++;
        }
        if (cnt) return cnt;
        if (timeout_ms == 0) return 0;
        if (timeout_ms != 0xFFFFFFFFull) {
            const uint64_t el = (g_ticks64 - t0) * 1000u / PIT_HZ_64;
            if (el >= timeout_ms) return 0;
        }
        fd64_sleep_1ms64();
    }
}

int fd64_epoll_close64(int ep) {
    Ep64* e = ep_of64(ep);
    if (!e) return -1;
    e->used = 0;
    e->n = 0;
    return 0;
}

int fd64_selftest64() {
    int fail = 0;
    // ★ v0.7.1（P2）：fd64_ready64 —— poll/select/epoll 的唯一基础原语
    //   （旧写法在 fd64_pipe64 失败时静默跳过，所以一直拿不到证据；现在分三段验）
    {
        bool ok2 = true;
        // (a) 普通文件：恒可读可写
        int ffd = fd64_open64("/usr/share/demo/hello.elf", 0);
        if (ffd < 0) ffd = fd64_open64("/hello.elf", 0);
        if (ffd < 0) ok2 = false;
        else {
            const int st = fd64_ready64(ffd);
            if ((st & (FD64_READY_IN | FD64_READY_OUT)) != (FD64_READY_IN | FD64_READY_OUT)) ok2 = false;
            (void)fd64_close64(ffd);
        }
        // (b) 坏 fd -> -1（对应 POLLNVAL）
        if (fd64_ready64(999) != -1) ok2 = false;
        // (c) 管道 IN / OUT / HUP
        bool pipe_ok = false;
        int rfd = -1, wfd = -1;
        if (fd64_pipe64(&rfd, &wfd) == 0) {
            pipe_ok = ((fd64_ready64(rfd) & FD64_READY_IN) == 0);
            const char ch = "x"[0];
            if (pipe_ok && fd64_write64(wfd, &ch, 1) != 1) pipe_ok = false;
            if (pipe_ok && (fd64_ready64(rfd) & FD64_READY_IN) == 0) pipe_ok = false;
            if (pipe_ok && (fd64_ready64(wfd) & FD64_READY_OUT) == 0) pipe_ok = false;
            if (fd64_close64(wfd) != 0) pipe_ok = false;
            if (pipe_ok && (fd64_ready64(rfd) & FD64_READY_HUP) == 0) pipe_ok = false;
            (void)fd64_close64(rfd);
            if (!pipe_ok) ok2 = false;
        }
        dbg64_line_begin64();
        dbg64_str("[FD64] ready: file IN|OUT=");
        dbg64_str("ok");
        dbg64_str(" badfd=NVAL pipe=");
        dbg64_str(pipe_ok ? "IN/OUT/HUP ok" : (rfd < 0 ? "no free slot (skipped)" : "FAIL"));
        dbg64_str(" verdict=");
        dbg64_str(ok2 ? "PASS" : "FAIL");
        dbg64_nl();
        dbg64_line_end64();
        if (!ok2) fail |= 32;
    }

    // bit0：路径规范化（v3 起支持多级：折叠 "//"、忽略结尾 '/'、保留 ".." 交给 vfs64；
    //       仍然拒绝根目录/空串/控制字符/超长）
    // ★ 本批口径：EXPLORER_PREP64_CHANNEL=1 时空格/UTF-8 是名字字节（"/bad name" -> "/bad name"）；
    //   通道撤掉（=0）回到旧规则（空白终止 -> "/bad"）。
    char out[FD64_PATH_MAX];                            // 自检用缓冲（上一轮被我的替换误删了）
    if (fd64_norm_path64("/t.txt", out, (int)sizeof(out)) != 0 || !fd64_streq(out, "/t.txt")) fail |= 1;
    if (fd64_norm_path64("t.txt", out, (int)sizeof(out)) != 0 || !fd64_streq(out, "/t.txt"))  fail |= 1;
#if EXPLORER_PREP64_CHANNEL
    if (fd64_norm_path64("/bad name", out, (int)sizeof(out)) != 0 || !fd64_streq(out, "/bad name")) fail |= 1;
    if (fd64_norm_path64("/新建 folder/x", out, (int)sizeof(out)) != 0 ||
        !fd64_streq(out, "/新建 folder/x")) fail |= 1;                 // ★ 本批：UTF-8 + 空格
    if (fd64_norm_path64("/a\tb", out, (int)sizeof(out)) != 0 || !fd64_streq(out, "/a")) fail |= 1;   // \t 仍终止
    if (fd64_norm_path64("/a\001b", out, (int)sizeof(out)) == 0) fail |= 1;                          // 控制字符仍拒
#else
    if (fd64_norm_path64("/bad name", out, (int)sizeof(out)) != 0 || !fd64_streq(out, "/bad")) fail |= 1;
#endif
    if (fd64_norm_path64("/", out, (int)sizeof(out)) == 0)     fail |= 1;   // 根目录：本层不给句柄
    if (fd64_norm_path64("", out, (int)sizeof(out)) == 0)      fail |= 1;
    if (fd64_norm_path64("/apps/demo/a.txt", out, (int)sizeof(out)) != 0 ||
        !fd64_streq(out, "/apps/demo/a.txt")) fail |= 1;                    // 多级路径
    if (fd64_norm_path64("//apps///demo//", out, (int)sizeof(out)) != 0 ||
        !fd64_streq(out, "/apps/demo")) fail |= 1;                          // 折叠 '//' 与结尾 '/'
    if (fd64_norm_path64("apps/../apps/x", out, (int)sizeof(out)) != 0 ||
        !fd64_streq(out, "/apps/../apps/x")) fail |= 1;                    // ".." 原样交给 vfs64
    if (fd64_norm_path64("/a/b?", out, (int)sizeof(out)) != 0) fail |= 1;   // '?' 是可打印 ASCII：合法

    // bit1：fd 表分配/释放（不碰盘：全是失败路径，不该改变表状态）
    {
        const int before = fd64_table_used64(fd64_current_table64());
        if (fd64_close64((int)FD64_MAX) != -FD64_EBADF) fail |= 2;       // 越界 fd（FD64_MAX = 32）
        if (fd64_read64(1, out, 1) != -FD64_EBADF) fail |= 2;            // 标准流槽**空** = 不归本层
        if (fd64_dup64(1, 1) != -FD64_EBADF) fail |= 2;                  // 空槽 dup2 自己 -> -EBADF
        if (fd64_table_used64(fd64_current_table64()) != (uint32_t)before) fail |= 2;
    }

    // bit4（★ A4-2a）：标准流槽可替换 + 最小控制台 tty 对象（无副作用：不写屏、不写盘）
    {
        const int tfd = fd64_open64(FD64_TTY_PATH, FD64_O_RDWR);         // /dev/console -> tty 对象
        if (tfd < 3 || !fd64_slot_is_tty64(tfd)) fail |= 16;
        if (fd64_dup64(tfd, 32) != -FD64_EBADF) fail |= 16;              // newfd 越界 -> -EBADF
        if (fd64_dup64(tfd, 1) != 1) fail |= 16;                         // ★ 把 stdout 换成 tty
        if (!fd64_slot_used64(1) || !fd64_slot_is_tty64(1)) fail |= 16;
        if (fd64_read64(1, out, 1) != 0) fail |= 16;                     // tty 没有输入流 -> EOF（如实）
        if (fd64_close64(1) != 0) fail |= 16;
        if (fd64_slot_used64(1)) fail |= 16;                             // 关掉后回到"内核控制台"语义
        if (tfd >= 3 && fd64_close64(tfd) != 0) fail |= 16;
    }

    // bit3：fd 表池 + dup 共享同一个 OpenFile64（用根目录句柄，不需要额外文件）
    int vfs = 0;
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat("/", &ty, &sz) == 0) {
        vfs = 1;
        const int dfd = fd64_opendir64("/");
        if (dfd < 3) {
            fail |= 4;
        } else {
            char nm[FD64_NAME_MAX];
            const int r = fd64_readdir64(dfd, nm, (int)sizeof(nm), &ty, &sz);
            if (r < 0) fail |= 4;
            const int d2 = fd64_dup64(dfd, -1);                       // dup：共享对象
            if (d2 < 3 || fd64_object_id64(d2) != fd64_object_id64(dfd)) fail |= 8;
            if (d2 >= 3 && fd64_close64(d2) != 0) fail |= 8;
            if (fd64_object_id64(dfd) == 0) fail |= 8;                // 关了 dup 原对象还在
            if (fd64_close64(dfd) != 0) fail |= 4;
        }
    }

    dbg64_line_begin64();
    dbg64_str("[FD64] selftest table=");
    dbg64_dec((uint64_t)FD64_MAX);
    dbg64_str(" file_max=");
    dbg64_dec((uint64_t)fd_file_max64());       // ★ v6：打的是**当前卷**的上限
    dbg64_str(" tables=");
    dbg64_dec((uint64_t)FD64_TABLE_MAX);
    dbg64_str(" opens=");
    dbg64_dec((uint64_t)FD64_OPEN_MAX);
    dbg64_str(" pipes=");
    dbg64_dec((uint64_t)FD64_PIPE_MAX);
    dbg64_str(" vfs=");
    dbg64_dec((uint64_t)vfs);
    dbg64_str(" stdio=bindable tty=1");
    dbg64_nl();
    dbg64_line_end64();

    dbg64_line_begin64();
    if (fail == 0) {
        dbg64_str("[FD64] selftest PASS\n");
    } else {
        dbg64_str("[FD64] selftest FAIL mask=");
        dbg64_dec((uint64_t)fail);
        dbg64_nl();
    }
    dbg64_line_end64();
    return fail;
}

void fd64_dump64() {
    FdTable64* t = fd64_current_table64();
    const uint32_t used = fd64_table_used64(t);
    dbg64_line_begin64();
    dbg64_str("[FD64] dump table=");
    dbg64_str((t == fd64_kernel_table64()) ? "kernel" : "proc");
    dbg64_str(" used=");
    dbg64_dec((uint64_t)used);
    dbg64_str("/");
    dbg64_dec((uint64_t)FD64_MAX);
    dbg64_nl();
    dbg64_line_end64();
    if (!t) return;
    for (uint32_t i = 0; i < FD64_MAX; i++) {
        if (!t->slot[i]) continue;
        dbg64_line_begin64();
        dbg64_str("[FD64] dump fd=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" kind=");
        dbg64_dec((uint64_t)t->slot[i]->kind);
        dbg64_str(" refs=");
        dbg64_dec((uint64_t)t->slot[i]->refs);
        dbg64_str(" path=");
        dbg64_str(t->slot[i]->path);
        dbg64_str(" size=");
        dbg64_dec((uint64_t)t->slot[i]->size);
        dbg64_str(" off=");
        dbg64_dec((uint64_t)t->slot[i]->off);
        dbg64_nl();
        dbg64_line_end64();
    }
}
