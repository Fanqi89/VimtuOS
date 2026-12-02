/* user/browser/vimtu_download.c - ★ v0.13：网页文件下载（非 HTML 内容 -> 流式写 /home/vimtu/Downloads/）
 *
 * 这个文件为什么必须存在（现状是"点了没反应"的根因）：
 *   NetSurf 核心的下载链是 desktop/download.c：它在 HAD_HEADERS 里解析
 *   Content-Type / Content-Length / Content-Disposition，然后调
 *   `guit->download->create(ctx, parent)` 把"落盘"这件事**完全交给前端**。
 *   前端（vimtu_table.c）以前把 `table.download` 留成 NULL，gui_factory.c 于是填上它自己的
 *   默认表（gui_factory.c:299-305 的 gui_default_download_*），而默认 create 直接
 *   **返回 NULL** -> download.c:158-165 返回 NSERROR_NOMEM -> 调用方 llcache_handle_abort
 *   -> 串口上什么都没有，用户看到的就是"点了没反应"。所以缺的就是这四个回调。
 *
 * 触发路径（两条，条件写在这里，细节见 docs/browser_download_v013.md）：
 *   ① 不可渲染 MIME（.zip/.pdf/.deb/octet-stream…）：
 *        content_factory 查不到 handler -> CONTENT_NONE
 *        -> content/hlcache.c:376-392（flags 带 HLCACHE_RETRIEVE_MAY_DOWNLOAD 才走）
 *        -> llcache_handle_force_stream + CONTENT_MSG_DOWNLOAD
 *        -> desktop/browser_window.c:1470-1473 -> convert_to_download()(:673-692)
 *        -> download_context_create() -> download.c:158 -> **本文件的 create()**
 *      我们前端的所有导航（地址栏回车 / watchdog 兜底）都走 browser_window_navigate，
 *      而 browser_window.c:3544-3547 只要不是 BW_NAVIGATE_UNVERIFIABLE 就加上
 *      HLCACHE_RETRIEVE_MAY_DOWNLOAD —— 所以这条路**不需要**前端做任何"是不是下载"的判断，
 *      只要把 gui_download_table 接上。
 *   ② 显式 BW_NAVIGATE_DOWNLOAD（browser_window.c:3386-3397 -> browser_window_download()）：
 *      本前端目前不发这个 flag（没有"另存为"入口），但表接上之后这条路也自动可用。
 *   ③ `Content-Disposition: attachment` **不是**本树的触发器：全仓只有 download.c:117-140
 *      解析它，且只用来取文件名。要"服务器声明 attachment 就下载"，得在**我们自己的 fetcher**
 *      （user/browser/fetchers/vimtu.c 的 emit_headers）记一个标志再改走 BW_NAVIGATE_DOWNLOAD。
 *      本版**没做**（原因与改动量见 docs/browser_download_v013.md §6）。
 *
 * 为什么写盘是**流式**（绝不整文件进内存）：
 *   llcache 在有 LLCACHE_RETRIEVE_STREAM_DATA（force_stream 设的）时，每收到一块就把
 *   LLCACHE_EVENT_HAD_DATA 往上抛，download.c:197-218 在**那个回调栈里同步**调用本文件的
 *   data(dw, buf, len)。我们的 fetcher 每块 <= VIMTU_RX_CHUNK = 32768（fetchers/vimtu.c:70），
 *   所以本文件的内存占用是**常数**：
 *       fetch 侧一块缓冲 32 KiB（它本来就有，与本文件无关）
 *     + 本文件 0 字节缓冲（直接 write，不做 memcpy 汇编）
 *     + 内核 4 KiB bounce（kernel/syscall64.cpp 的 lx64_write64，与块大小无关）
 *   => 峰值 ≈ 96 KiB/对象，与文件总大小无关。若改成"收满再写"，256 KiB 的包就要多占 256 KiB，
 *      8 MiB 的包直接把 16 MiB 的用户窗口打爆（本系统 GUI 进程只有 16 MiB 用户内存）。
 *   注意 4 KiB：LX64_WRITE_MAX = 4096（kernel/syscall64.cpp:293），单次 write 超过它内核直接
 *   -EINVAL。所以下面写盘循环里**主动**把每次 write 夹到 4096，短写继续写。
 *
 * 单文件上限（"几 MiB 的锁"的真相，两层，别混）：
 *   ① **内核天花板是按卷布局现算的**（kernel/vfs64.cpp:3161-3167 的 vfs64_max_file_bytes64）：
 *        v6 卷（有 t_ind）= VFS64_MAX_FILE_BYTES = 512 MiB；
 *        v3/v4/v5（有 dind 没 t_ind）= VFS64_MAX_FILE_BYTES_V5 = 8 MiB；
 *        v2（只有一级间接）= 67584 B。
 *      ★ 实测这棵树当前 build64/sysdisk.img 的超级块 ver=6 -> 天花板其实是 512 MiB
 *        （用 tests/volreloc64_test.py 的 Vol 读 ver 得到，见 docs/browser_download_v013.md §4）。
 *        所以"发行卷 = v4 = 8 MiB"这个说法**对当前构建不成立**，别照抄。
 *   ② **本前端自己设 8 MiB 的策略上限**（VIMTU_DL_LIMIT_BYTES）：ring3 没有"问内核要单文件
 *      上限"的系统调用，而且这块系统卷总共只有 ~25 MB（52517 扇区），8 MiB 已经占三分之一；
 *      再大的文件既装不下、又没有断点续传/取消，硬写进去只会把卷写满。
 *      所以在 v6 卷上我们是**比内核更严**，在 v4/v5 卷上正好等于内核上限。
 *   ⇒ total 已知且超限 -> 在 create() 里就拒绝（连空文件都不建）；
 *      收流过程中超限 -> 打 [DL] too-big、关 fd、删半成品、让核心 abort。
 *   **绝不**写到一半才发现（那时磁盘上已经躺着半个文件）。
 *   ★ 打点里的 `limit=` 打的就是 **VIMTU_DL_LIMIT_BYTES 这个常量的十进制值**（8388608），
 *     不是"内核上限"、也不是"卷剩余空间"——tests/browserdl64_test.py 只认这条格式，
 *     两层的口径差异写在 docs/browser_download_v013.md §4（策略上限 vs 卷能力），别混。
 *
 * 打点契约（★ 冻结，tests/browserdl64_test.py 按这个匹配，别改格式）：
 *   [DL] start file=%s total=%lld slot=%d
 *   [DL] progress file=%s got=%llu total=%lld
 *   [DL] done file=%s bytes=%llu ok=%d
 *   [DL] error file=%s code=%d
 *   [DL] too-big file=%s limit=%llu
 *   [DL] open FAILED path=%s rc=%d
 *   [DL] dir mkdir=%s rc=%d        rc=0 = **目录就绪**（本次新建成功 / 本来就在且可写）；非 0 = 确实建不出来
 *   [DL] dir exists path=%s         mkdir 报了失败但目录其实已经在 —— EEXIST 的等效证据
 *                                  （内核把 EEXIST/EPERM 压成同一个码，见 dl_mkdir 的注释）
 *   [DL] dir not-writable path=%s uid=%d  目录在，但当前身份 w+x 不成立（EPERM 的真身）—— create() 当场失败
 *
 * `rc` 的这两行为什么这么定：**不能靠 mkdir 的返回码分辨 EEXIST 与 EPERM**（内核压码，
 * 见 dl_mkdir 上方 12 行注释）。所以判定一律走 dl_dir_state()（stat + access），
 * mkdir 的原始码只在"确实不可用"时才如实打出来。
 *
 * 四个回调都**必须**容忍 dw == NULL / 槽没找到（核心在异常路径上什么都可能传进来），
 * 且全程不 malloc 大块：槽表是静态数组，路径是槽内定长 buffer。
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* ★ 目录就绪判定用 stat + access（内核 4/6/262 与 21 都已实现，见 kernel/syscall64.cpp:3846/3862）：
 *   mkdir 的返回码在本树**不足以分辨 EEXIST 与 EPERM**，见下面 dl_mkdir 的注释。 */
#include <sys/stat.h>
#include <unistd.h>

/* utils/errors.h 必须先来：netsurf 系列头用了 nserror 却不自带这个头（与 vimtu_table.c 同口径） */
#include "utils/errors.h"
#include "netsurf/download.h"
#include "desktop/download.h"        /* download_context_* 访问器 + typedef */

#include "vimtu_abi.h"               /* v64_sys：mkdir（83）在内核 Linux 号段里 */
#include "vimtu_app.h"               /* vimtu_log */

/* gui_download_window 在核心侧是**不透明**类型（netsurf/download.h 只用它做参数/返回值）：
 * 我们直接把自己的槽地址当成它返回，data/error/done 收到同一个指针再换回槽。 */
struct gui_download_window;

/* ============================================================ 常量（都不是可调参数） */

/* 并发上限 4：每个槽 = 1 个 fd + 一条 160 B 路径 + 6 个计数器，槽表总共 < 1 KiB 静态内存。
 * 为什么不是 16：一次真实的"点十个下载"在本机根本排不满（单窗口、无下载列表 UI），
 * 而槽位越多，"槽满"这个错误路径就越难被看见 —— 宁可早失败并打点。 */
#define VIMTU_DL_SLOTS        4

#define VIMTU_DL_HOME         "/home/vimtu"
#define VIMTU_DL_DIR          "/home/vimtu/Downloads"

/* 路径总长夹在 120：内核 lx64_resolve_path64 的 LX64_PATHR_MAX = 128
 * （kernel/syscall64.cpp:792），留 8 B 余量，避免"文件名合法但整条路径被内核拒掉"。 */
#define VIMTU_DL_PATH_MAX     160
#define VIMTU_DL_PATH_LIMIT   120

/* 本前端自己的单文件策略上限 = 8 MiB。
 * ★ 这是**策略**，不是内核天花板：v4/v5 卷的内核上限正好也是 8 MiB
 *   （VFS64_MAX_FILE_BYTES_V5，kernel/vfs64.h:195），当前构建的 v6 卷是 512 MiB。
 *   为什么仍然选 8 MiB：系统卷总共 ~25 MB（52517 扇区），且没有断点续传/取消 ——
 *   与其把一个装不下的文件硬写进去把卷写满，不如提前拒绝并打 [DL] too-big。
 *   详见文件头"单文件上限"那段与 docs/browser_download_v013.md §4。 */
#define VIMTU_DL_LIMIT_BYTES  (8ull * 1024ull * 1024ull)

/* 单次 write 的字节数：LX64_WRITE_MAX = 4096（kernel/syscall64.cpp:293），超了内核 -EINVAL。
 * ★ 这是本文件与"普通 POSIX 写法"最容易踩偏的地方：llcache 一次给 32 KiB，
 *   原样 write() 会直接 -EINVAL —— 所以下面写盘循环自己切片。 */
#define VIMTU_DL_WRITE_CHUNK  4096u

/* 进度打点节流：每 >= 256 KiB 或每 16 次 data() 打一条。
 * 为什么不能每块都打：256 KiB 的包 = 8 块，8 MiB 的包 = 256 块；串口是 115200 级，
 * 每块一条会把 [BROWSER]/[VIMTU] 那些真正用来判案的行淹掉。 */
#define VIMTU_DL_LOG_STEP     (256ull * 1024ull)
#define VIMTU_DL_LOG_CALLS    16u

/* 内核的 mkdir 号（Linux 兼容号段）与"槽满"用的返回码 */
#define VIMTU_DL_NR_MKDIR     83
#define VIMTU_DL_RC_NO_SLOT   (-16)     /* -EBUSY：4 个槽全占了 */

/* ============================================================ 槽表 */

struct dl_slot {
    int used;
    int fd;
    char path[VIMTU_DL_PATH_MAX];
    unsigned long long got;
    unsigned long long total;
    int failed;
    /* ---- 以下是实现内部字段（不是契约的一部分）---- */
    unsigned calls;                     /* 距上次进度打点过了几次 data() */
    unsigned long long next_log;        /* 下一次按字节打点的阈值 */
    int err_code;                       /* 失败时的负 errno（error() 打点用） */
    struct download_context *ctx;       /* 核心把 ctx 的所有权交给了前端（download.h:43-46） */
};

static struct dl_slot g_dl[VIMTU_DL_SLOTS];

/* download-<n>.bin 的序号：只在"没有可用文件名"时才用，进程内单调递增 */
static unsigned g_dl_name_seq;

static struct dl_slot *dl_find(struct gui_download_window *dw)
{
    int i;

    if (dw == NULL) {
        return NULL;
    }
    for (i = 0; i < VIMTU_DL_SLOTS; i++) {
        if (g_dl[i].used && (struct gui_download_window *)&g_dl[i] == dw) {
            return &g_dl[i];
        }
    }
    return NULL;
}

static struct dl_slot *dl_alloc(void)
{
    int i;

    for (i = 0; i < VIMTU_DL_SLOTS; i++) {
        if (!g_dl[i].used) {
            memset(&g_dl[i], 0, sizeof(g_dl[i]));
            g_dl[i].used = 1;
            g_dl[i].fd = -1;
            return &g_dl[i];
        }
    }
    return NULL;
}

static void dl_release(struct dl_slot *s)
{
    if (s == NULL) {
        return;
    }
    /* 只放槽，不碰 ctx：ctx 的归还由 done()/error() 显式做（见 dl_destroy_ctx） */
    s->used = 0;
    s->fd = -1;
    s->got = 0;
    s->total = 0;
    s->failed = 0;
    s->calls = 0;
    s->next_log = 0;
    s->err_code = 0;
    s->path[0] = '\0';
}

/* 核心把 download_context 的所有权交给前端（desktop/download.h:43-46），而本前端**没有**
 * "下载窗口"可以挂在上面等用户关掉 —— 所以 done()/error() 就是它的终点，必须在这里 destroy，
 * 否则每次下载都漏一个 llcache handle（真机上是可见的缓存条目泄漏）。
 * 这是安全的：llcache_handle_release() 在回调栈里会把 user 标 queued_for_delete
 * （third_party/netsurf/content/llcache.c:4100-4120），核心自己的错误路径也是这么做的
 * （desktop/download.c:192 / 205 就在回调里直接 download_context_destroy）。 */
static void dl_destroy_ctx(struct dl_slot *s)
{
    struct download_context *ctx;

    if (s == NULL) {
        return;
    }
    ctx = s->ctx;
    s->ctx = NULL;
    if (ctx != NULL) {
        download_context_destroy(ctx);
    }
}

/* 关闭 fd 并删掉半成品（失败路径唯一出口：任何一处失败都必须走这里，绝不留下半个文件） */
static void dl_drop_file(struct dl_slot *s)
{
    if (s == NULL) {
        return;
    }
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    if (s->path[0] != '\0') {
        (void)unlink(s->path);           /* 失败就算了：路径本身已经打点过 */
    }
}

/* mkdir 走内核 Linux 号段 83（kernel/syscall64.cpp:2165-2176）：返回 0 或负 errno。
 *
 * ★ 读码 + 实机结论（**这个返回码分辨不出原因**）：
 *   kernel/vfs64.cpp:5431  "already exists"          -> -1
 *   kernel/vfs64.cpp:5429  "parent not found"        -> -1
 *   kernel/vfs64.cpp:5427/5436 父目录或新目录缺 w+x   -> -VFS64_EACCES(-13)
 *   而 kernel/syscall64.cpp:2175 把**所有非 0** 压成 -LX64_ENOENT(-2)。
 *   ⇒ ring3 看到的 EEXIST 与 EPERM/EACCES 是同一个数，所以"目录能不能用"一律按
 *     dl_dir_state() 的**事实**判（stat + access），mkdir 的 rc 只用来如实打点。
 *   （这是内核侧的 errno 压码问题，按交接单**只记录、不动内核**。） */
static int dl_mkdir(const char *path)
{
    return (int)v64_sys(VIMTU_DL_NR_MKDIR, (long)(uintptr_t)path, 0755, 0, 0);
}

/* 目录现状探针（**不看 mkdir 的返回码**）：
 *    0 = 在，且当前身份 w+x 成立（可以往里写文件）
 *   -1 = 不在（stat 也看不了 -> 当"不存在"，让调用方试一次 mkdir）
 *   -2 = 在，但不是目录 / 不可写 —— EPERM 的真身
 * 这两个号内核都有：stat = 4/6/262（kernel/syscall64.cpp:3846/3853）、access = 21（:3862）。 */
static int dl_dir_state(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return -2;                       /* 同名普通文件挡路：mkdir 也会失败 */
    }
    if (access(path, W_OK | X_OK) != 0) {
        return -2;                       /* 在，但不是"我的"：uid=1000 对 root:0755 就是这个 */
    }
    return 0;
}

/* 确保目录就绪（幂等：已存在就当成功）。返回 0 = 可以往里写；负 = 不行。
 * ★ 失败语义在这里定死，create() 拿到负值必须**当场失败**（不静默重试、不硬往下开文件）：
 *   - 就绪（新建成功 / 本来就在）           -> rc=0，打 [DL] dir mkdir=... rc=0
 *   - mkdir 报失败但目录确实在了（EEXIST）  -> rc=0 + 追加 [DL] dir exists path=...（等效证据）
 *   - 在但不可写（EPERM）                   -> 打 [DL] dir mkdir=... rc=-1 与
 *                                             [DL] dir not-writable path=... uid=...，返回 -EPERM
 *   - 建不出来（父目录不在/不可写/卷只读）   -> 原样打 mkdir 的 rc，返回它
 * 为什么"不可写"必须单独打一条：以前 EEXIST 与 EPERM 都打 rc=-1，看串口的人会以为
 * "目录已经建好了，只是内核啰嗦"，真正的权限问题就被掩盖掉了。 */
static int dl_ensure_dir(const char *path)
{
    const int rc = dl_mkdir(path);       /* 在就 EEXIST —— 不当错误 */
    const int st = dl_dir_state(path);   /* 用事实复核，不信 rc */

    if (st == 0) {
        vimtu_log("[DL] dir mkdir=%s rc=%d\n", path, 0);
        if (rc != 0) {
            vimtu_log("[DL] dir exists path=%s\n", path);
        }
        return 0;
    }
    if (st == -2) {                      /* 在但不可写：EPERM 真身 */
        vimtu_log("[DL] dir mkdir=%s rc=%d\n", path, -EPERM);
        vimtu_log("[DL] dir not-writable path=%s uid=%d\n", path, (int)getuid());
        return -EPERM;
    }
    /* st == -1：还是不在。rc 原样上报（-2 / -13 / ... 都照打，别美化成"权限"） */
    vimtu_log("[DL] dir mkdir=%s rc=%d\n", path, (rc != 0) ? rc : -ENOENT);
    return (rc != 0) ? rc : -ENOENT;
}

/* 文件名清理：拒绝对路径分隔符、`..`、控制字符；空/非法一律回落到 download-<n>.bin。
 * 为什么必须做：文件名来自 URL 末段或服务器的 Content-Disposition，**是外部输入**。
 * 放任 ../.. 就等于让远端决定往卷里哪儿写。 */
static bool dl_name_ok(const char *name)
{
    const char *p;

    if (name == NULL || name[0] == '\0') {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    if (strstr(name, "..") != NULL) {
        return false;                    /* 任何位置的 .. 都拒（不给编码绕过留缝） */
    }
    for (p = name; *p != '\0'; p++) {
        const unsigned char ch = (unsigned char)*p;

        if (ch == '/' || ch == '\\' || ch == ':') {
            return false;
        }
        if (ch < 0x20u || ch == 0x7Fu) {
            return false;
        }
    }
    return strlen(name) < VIMTU_DL_PATH_LIMIT;
}

/* 把"目录 + 文件名"拼进槽里；拼不下就返回 false（调用方改用回落名） */
static bool dl_join(char *out, size_t cap, const char *name)
{
    const int n = snprintf(out, cap, "%s/%s", VIMTU_DL_DIR, name);

    if (n < 0 || (size_t)n >= cap || (size_t)n > VIMTU_DL_PATH_LIMIT) {
        return false;
    }
    return true;
}

/* ============================================================ ① create */

static struct gui_download_window *vimtu_dl_create(struct download_context *ctx,
                                                  struct gui_window *parent)
{
    struct dl_slot *s;
    const char *fn;
    char name[VIMTU_DL_PATH_LIMIT + 8];
    unsigned long long total;
    int rc;
    int fd;

    (void)parent;                        /* 没有下载窗口 UI：父窗口只用于定位，这里不用 */

    if (ctx == NULL) {
        return NULL;                     /* 核心异常路径：什么都不打，安静地拒绝 */
    }

    s = dl_alloc();
    if (s == NULL) {
        /* 槽满：4 个下载同时跑。打 open FAILED 这一条（契约里没有单独的"槽满"行），
         * rc = -EBUSY，path 打的是"拿不到名字"的占位 —— 文档里写明这条 rc 的含义。 */
        vimtu_log("[DL] open FAILED path=- rc=%d\n", VIMTU_DL_RC_NO_SLOT);
        return NULL;
    }

    /* ---- 目录：**正常应由卷预置**（tools/vpm_pack_win.py 的 preset_home_dirs 在建卷时就把
     *      /home/vimtu 与 /home/vimtu/Downloads 建成 uid=1000 gid=1000 0755），这里只是兜底：
     *      缺就建一次；建不出来 / 在但不可写 -> **当场失败并返回 NULL**（不静默重试、不往下开文件）。
     *      为什么兜底一定要能失败得清楚：uid=1000 对 root:0755 的 /home 是**必然 EPERM**，
     *      以前这条只打一行 rc=-1，看不出"是权限问题"还是"已经建好了"。 */
    rc = dl_ensure_dir(VIMTU_DL_HOME);
    if (rc != 0) {
        dl_release(s);
        return NULL;
    }
    rc = dl_ensure_dir(VIMTU_DL_DIR);
    if (rc != 0) {
        dl_release(s);
        return NULL;
    }

    /* ---- 文件名：先用核心给的建议名（来自 Content-Disposition 或 URL 末段），再做清理 */
    fn = download_context_get_filename(ctx);
    if (!dl_name_ok(fn)) {
        g_dl_name_seq++;
        snprintf(name, sizeof(name), "download-%u.bin", g_dl_name_seq);
        fn = name;
    }
    if (!dl_join(s->path, sizeof(s->path), fn)) {
        /* 名字合法但整条路径超长 -> 同样回落到短名（绝不截断文件名：截断会撞名） */
        g_dl_name_seq++;
        snprintf(name, sizeof(name), "download-%u.bin", g_dl_name_seq);
        if (!dl_join(s->path, sizeof(s->path), name)) {
            vimtu_log("[DL] open FAILED path=%s rc=%d\n", s->path, -ENAMETOOLONG);
            dl_release(s);
            return NULL;
        }
    }

    total = download_context_get_total_length(ctx);

    /* ---- 上限：total 已知就**现在**拒（连空文件都不建）。total 未知只能边收边查（见 data）。 */
    if (total != 0ull && total > VIMTU_DL_LIMIT_BYTES) {
        vimtu_log("[DL] too-big file=%s limit=%llu\n", s->path + strlen(VIMTU_DL_DIR) + 1,
                  VIMTU_DL_LIMIT_BYTES);
        dl_release(s);
        return NULL;
    }

    /* ---- 打开（O_TRUNC：同名文件直接覆盖，不留旧内容的尾巴）---- */
    fd = open(s->path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        /* ★ rc=-28(ENOSPC) **不等于"卷满"**：父目录不存在时，fd64 的 O_CREAT 走
         *   fs64_write64 -> vfs64_write64，失败码在 kernel/fd64.cpp:431-434 被一律改写成
         *   -FD64_ENOSPC（只有 -EROFS/-EACCES 被单独挑出来）。所以串口上
         *   `path=/home/vimtu/Downloads/dl.bin rc=-28` 的真实含义是"父目录不在"。
         *   这是内核侧 errno 不准（已如实记录在 docs/browser_download_v013.md），
         *   **不在本文件里改判据**：真正要做的是上面把目录做成已知就绪，见 dl_ensure_dir。 */
        vimtu_log("[DL] open FAILED path=%s rc=%d\n", s->path, -errno);
        dl_release(s);
        return NULL;
    }
    s->fd = fd;
    s->got = 0ull;
    s->total = total;
    s->failed = 0;
    s->calls = 0;
    s->next_log = VIMTU_DL_LOG_STEP;
    s->err_code = 0;
    s->ctx = ctx;

    vimtu_log("[DL] start file=%s total=%lld slot=%d\n",
              s->path + strlen(VIMTU_DL_DIR) + 1,
              (total != 0ull) ? (long long)total : (long long)-1,
              (int)(s - g_dl));

    return (struct gui_download_window *)s;
}

/* ============================================================ ② data（流式写的唯一落点） */

/* 超限：打点 + 关 fd + 删半成品 + 标记失败。返回给核心的 nserror 由调用方决定。 */
static void dl_too_big(struct dl_slot *s)
{
    vimtu_log("[DL] too-big file=%s limit=%llu\n",
              s->path + strlen(VIMTU_DL_DIR) + 1, VIMTU_DL_LIMIT_BYTES);
    dl_drop_file(s);
    s->failed = 1;
    s->err_code = -EFBIG;
}

/* 写失败：打 [DL] error、收拾干净。为了**只打一条** [DL] error，随后的 error() 回调
 * 看到 failed=1 就只归还 ctx，不再重复打点。 */
static void dl_write_fail(struct dl_slot *s, int err)
{
    vimtu_log("[DL] error file=%s code=%d\n",
              s->path + strlen(VIMTU_DL_DIR) + 1, err);
    dl_drop_file(s);
    s->failed = 1;
    s->err_code = err;
}

static nserror vimtu_dl_data(struct gui_download_window *dw, const char *data, unsigned int size)
{
    struct dl_slot *s = dl_find(dw);
    unsigned off = 0u;

    if (s == NULL) {
        /* 槽没找到 = 指针不是我们的（核心异常路径）。不崩，如实报参数错让核心 abort。 */
        vimtu_log("[DL] error file=- code=%d\n", (int)NSERROR_BAD_PARAMETER);
        return NSERROR_BAD_PARAMETER;
    }
    if (data == NULL || size == 0u) {
        return NSERROR_OK;               /* 空块不是错误（llcache 会发 0 长的 tail） */
    }
    if (s->failed || s->fd < 0) {
        return NSERROR_SAVE_FAILED;      /* 已经坏了：别再写，也别再打点 */
    }

    /* ---- 上限：total 未知时这是**唯一**的护栏。先判再写，绝不"写超了才发现"。 ---- */
    if (s->got + (unsigned long long)size > VIMTU_DL_LIMIT_BYTES) {
        dl_too_big(s);
        return NSERROR_NOSPACE;
    }

    /* ---- 流式写：直接 write，不经任何中转缓冲。短写继续写，EINTR 重来。
     *      每次 <= 4096（LX64_WRITE_MAX），见文件头。 ---- */
    while (off < size) {
        const unsigned want = (size - off > VIMTU_DL_WRITE_CHUNK)
                              ? VIMTU_DL_WRITE_CHUNK : (size - off);
        const ssize_t n = write(s->fd, data + off, (size_t)want);

        if (n > 0) {
            off += (unsigned)n;
            s->got += (unsigned long long)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        dl_write_fail(s, (n < 0) ? -errno : -EIO);
        return NSERROR_SAVE_FAILED;
    }

    /* ---- 进度打点（节流：每 256 KiB 或每 16 次 data() 一条）---- */
    s->calls++;
    if (s->got >= s->next_log || s->calls >= VIMTU_DL_LOG_CALLS) {
        vimtu_log("[DL] progress file=%s got=%llu total=%lld\n",
                  s->path + strlen(VIMTU_DL_DIR) + 1, s->got,
                  (s->total != 0ull) ? (long long)s->total : (long long)-1);
        s->calls = 0;
        s->next_log = s->got + VIMTU_DL_LOG_STEP;
    }
    return NSERROR_OK;
}

/* ============================================================ ③ error */

static void vimtu_dl_error(struct gui_download_window *dw, const char *error_msg)
{
    struct dl_slot *s = dl_find(dw);

    (void)error_msg;                     /* 核心给的是给人看的英文句子，不进契约字段 */

    if (s == NULL) {
        vimtu_log("[DL] error file=- code=%d\n", (int)NSERROR_UNKNOWN);
        return;
    }
    if (!s->failed) {
        /* 网络/HTTP 层错误（data() 没参与）：唯一的 [DL] error 打在这里 */
        vimtu_log("[DL] error file=%s code=%d\n",
                  s->path + strlen(VIMTU_DL_DIR) + 1, (int)NSERROR_UNKNOWN);
        dl_drop_file(s);                 /* ★ 删半成品：失败就是失败，不留垃圾 */
        s->failed = 1;
        s->err_code = (int)NSERROR_UNKNOWN;
    }
    dl_destroy_ctx(s);
    dl_release(s);
}

/* ============================================================ ④ done */

static void vimtu_dl_done(struct gui_download_window *dw)
{
    struct dl_slot *s = dl_find(dw);
    const int ok = (s != NULL && !s->failed && s->fd >= 0) ? 1 : 0;

    if (s == NULL) {
        vimtu_log("[DL] done file=- bytes=0 ok=0\n");
        return;
    }

    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    if (!ok) {
        dl_drop_file(s);                 /* 失败：文件必须消失（ok=0 的语义就是这个） */
    }
    vimtu_log("[DL] done file=%s bytes=%llu ok=%d\n",
              s->path + strlen(VIMTU_DL_DIR) + 1, s->got, ok);

    dl_destroy_ctx(s);
    dl_release(s);
}

/* ============================================================ 表 + 给 shell/main 的只读访问器 */

static struct gui_download_table vimtu_download_table = {
    .create = vimtu_dl_create,
    .data = vimtu_dl_data,
    .error = vimtu_dl_error,
    .done = vimtu_dl_done,
};

struct gui_download_table *vimtu_get_download_table(void)
{
    return &vimtu_download_table;
}

unsigned vimtu_dl_active(void)
{
    unsigned n = 0;
    int i;

    for (i = 0; i < VIMTU_DL_SLOTS; i++) {
        if (g_dl[i].used) {
            n++;
        }
    }
    return n;
}

bool vimtu_dl_peek(int nth, const char **file, unsigned long long *got,
                   unsigned long long *total)
{
    int i;
    int k = 0;

    if (nth < 0) {
        return false;
    }
    for (i = 0; i < VIMTU_DL_SLOTS; i++) {
        if (!g_dl[i].used) {
            continue;
        }
        if (k++ != nth) {
            continue;
        }
        if (file != NULL) {
            *file = g_dl[i].path + strlen(VIMTU_DL_DIR) + 1;
        }
        if (got != NULL) {
            *got = g_dl[i].got;
        }
        if (total != NULL) {
            *total = g_dl[i].total;
        }
        return true;
    }
    return false;
}
