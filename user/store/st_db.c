/* st_db.c - ★ v0.14.0：落盘索引 /var/lib/vpm/index/vpm.db 的**只读分页**（商店侧唯一入口）
 *
 * 为什么要有这个文件（任务书第一/第二铁律）：
 *   旧实现是 `vpm list --json` -> `StPkg p[ST_MAX_PKGS=64]`（st.h 里的静态数组）。
 *   那道 64 条硬上限把"5000 个软件"整个挡在门外，而且上限与 vpm 侧的 4096 各改各的、必然脱节。
 *
 * 现在只做一件事：**按偏移读一页**。
 *   格式真源 = `user/vpm/vp_idx.h`（64 B 头 + **定长记录**，第 i 条在 VPIDX_HDR + i*头里的 rec_size）。
 *   本文件一个格式常量都不抄，全部用 vp_idx.h 的宏与 vp_idx_rec_w/vp_idx_rec_ok 判据；
 *   ★ v0.14.1：兼容 v1 旧库（200 B 记录，icon 当空串）与 v2（328 B，尾部 icon[128]）；
 *   其它 (ver, rec_size) 组合直接报 bad-rec-size / bad-ver（不猜、不错位读）。
 *
 * 内存口径（方案 §2.5）：一次读 `n * rec_size`（一页 24 条 = 7872 B(v2) / 4800 B(v1)）。
 *   **绝不整文件读进内存**：既没有 mmap，也没有"读整个记录区再切片"。
 *   本内核单次 read/pread 上限 4096 B（kernel/syscall64.cpp:797 的 LX64_READ_MAX），
 *   所以一页 4800 B 必然分两次 —— read_at() 就是那个循环。
 * 为什么用 pread（★ v0.14.0 起 user/lib 已就位：unistd.h 声明 + syscall.c 包 Linux 号段 17）：
 *   pread 按偏移读、**不动** fd 游标，正是"只读一页"该用的原语；本内核单次 pread 上限
 *   LX64_READ_MAX=4096 B（kernel/syscall64.cpp:797），超了内核截短返回短读 ——
 *   所以 read_at() 必须循环，一页 4800 B 天然是两次。
 *   （若哪天 user/lib 又把 pread 拿掉：把它换回 lseek(SEEK_SET)+read 即可，
 *     本文件语义不变 —— 这也是方案 §2.3 允许的两种口径。）
 *
 * 打点（失败必须可分辨，绝不静默降级）：
 *   [STORE] db ERR reason=<no-file|bad-magic|bad-ver|bad-rec-size|truncated|page-oob|short-read>
 *           got=<n> want=<n>
 *   [STORE] db open path=… magic=… ver=… rec=… total=… bytes=…
 *   [STORE] db page n=<page> got=<n> total=<n> off=<n> bytes=<n>
 */
#include "st.h"
#include <string.h>

static int  g_fd = -1;        /* 索引 fd（st_db_open 之后一直开着；只用 pread 按偏移读） */
static int  g_total = 0;      /* 头里的 rec_count（= 可分页条数） */
static long g_bytes = 0;      /* 文件字节数（lseek SEEK_END 量出来的，用来判截断） */
static int  g_ver = 0;        /* ★ v0.14.1：头里的 ver（1 = 旧库 200 B 记录 / 2 = 328 B） */
static int  g_rec = 0;        /* ★ v0.14.1：头里的 rec_size（**所有偏移都按它算**） */

/* v1 旧库的规整缓冲：一次最多 ST_PAGE 条 × 200 B = 4800 B（v2 走零拷贝直读，不用它） */
static unsigned char g_v1raw[ST_PAGE * VPIDX_REC_V1];

static void db_err(const char* reason, long got, long want) {
    printf("[STORE] db ERR reason=%s got=%d want=%d\n", reason, (int)got, (int)want);
    (void)fflush(0);
}

/* 按偏移读满 n 字节：单次上限 4096 B（LX64_READ_MAX），所以分段循环。
 * 返回实际读到的字节数；-1 = 读错误。 */
static int read_at(int fd, char* out, int n, off_t off) {
    int got = 0;
    while (got < n) {
        int chunk = n - got;
        if (chunk > 4096) chunk = 4096;
        const ssize_t r = pread(fd, out + got, (size_t)chunk, off + (off_t)got);
        if (r < 0) return -1;
        if (r == 0) break;              /* 提前 EOF */
        got += (int)r;
    }
    return got;
}

int st_db_open(void) {
    if (g_fd >= 0) { (void)close(g_fd); g_fd = -1; }
    g_total = 0;
    g_bytes = 0;
    g_ver = 0;
    g_rec = 0;

    const int fd = open(ST_DB_PATH, O_RDONLY);
    if (fd < 0) {
        db_err("no-file", 0, VPIDX_HDR);
        return ST_DB_E_NOFILE;
    }

    struct VpIdxHdr h;
    memset(&h, 0, sizeof(h));
    const int got = read_at(fd, (char*)&h, VPIDX_HDR, 0);
    if (got < 0) {
        (void)close(fd);
        db_err("short-read", -1, VPIDX_HDR);
        return ST_DB_E_IO;
    }
    if (got != VPIDX_HDR) {
        (void)close(fd);
        db_err("truncated", got, VPIDX_HDR);
        return ST_DB_E_TRUNC;
    }
    if (h.magic != VPIDX_MAGIC) {
        (void)close(fd);
        db_err("bad-magic", (long)h.magic, (long)VPIDX_MAGIC);
        return ST_DB_E_BADMAGIC;
    }
    /* ★ v0.14.1：**兼容旧库**。合法配对只有 (ver=1,rec=200) 与 (ver=2,rec=328)，
     *   判据是 vp_idx.h 的 vp_idx_rec_w/vp_idx_rec_ok（与 vpm 的 vp_idx.c 共用的**同一份**）。
     *   v1 库不是错误：下面按它的 200 B 宽度读，icon 一律当空串（卡片回退色块）。
     *   其它组合（未知 ver / rec_size 与 ver 不匹配）-> reason=bad-rec-size，绝不猜。 */
    if (vp_idx_rec_w((unsigned)h.ver) == 0) {
        (void)close(fd);
        db_err("bad-ver", (long)h.ver, (long)VPIDX_VER);
        return ST_DB_E_BADVER;
    }
    if (!vp_idx_rec_ok((unsigned)h.ver, (unsigned)h.rec_size)) {
        (void)close(fd);
        db_err("bad-rec-size", (long)h.rec_size, (long)vp_idx_rec_w((unsigned)h.ver));
        return ST_DB_E_BADREC;
    }

    /* 只量长度（不读内容）判截断：头说 rec_count 条，文件就必须 >= 64 + rec_count*rec_size */
    const off_t sz = lseek(fd, 0, SEEK_END);
    if (sz < 0) {
        (void)close(fd);
        db_err("short-read", -1, 0);
        return ST_DB_E_IO;
    }
    const long want = (long)VPIDX_HDR + (long)h.rec_count * (long)h.rec_size;
    if ((long)sz < want) {
        (void)close(fd);
        db_err("truncated", (long)sz, want);
        return ST_DB_E_TRUNC;
    }
    /* 头读完就完事：后面每页都用 pread 按偏移读，**不再依赖 fd 游标** */

    g_fd = fd;
    g_total = (int)h.rec_count;
    g_bytes = (long)sz;
    g_ver = (int)h.ver;
    g_rec = (int)h.rec_size;
    printf("[STORE] db open path=%s magic=0x%x ver=%d rec=%d total=%d bytes=%d\n",
           ST_DB_PATH, (unsigned)h.magic, (int)h.ver, (int)h.rec_size, g_total, (int)g_bytes);
    (void)fflush(0);
    return ST_DB_OK;
}

int st_db_total(void) { return g_total; }
int st_db_ver(void)   { return g_ver; }
int st_db_rec(void)   { return g_rec; }

int st_db_page(int page, struct VpIdxRec* out, int cap, int* got) {
    if (got) *got = 0;
    if (page < 1 || !out || cap < 1) {
        db_err("page-oob", page, 1);
        return ST_DB_E_OOB;
    }
    if (g_fd < 0) {
        db_err("no-file", 0, VPIDX_HDR);
        return ST_DB_E_NOFILE;
    }
    const int start = (page - 1) * ST_PAGE;            /* 本页第一条的记录序号（0 起） */
    if (start >= g_total) {
        db_err("page-oob", start, g_total);
        return ST_DB_E_OOB;
    }
    int n = g_total - start;                           /* 最后一页不足是**正常**（got < cap） */
    if (n > cap) n = cap;
    if (n > VPIDX_PAGE_MAX) n = VPIDX_PAGE_MAX;
    if (n > ST_PAGE) n = ST_PAGE;                      /* g_v1raw 的容量就是 ST_PAGE 条（v1 路径要用） */

    /* ★ v0.14.1：偏移与宽度**一律用头里的 rec_size**（g_rec = 200 或 328）。 */
    const off_t off = (off_t)((long)VPIDX_HDR + (long)start * (long)g_rec);
    const int want = n * g_rec;
    if (g_rec == VPIDX_REC) {
        /* v2：记录宽度与 struct VpIdxRec 相同 -> 直接读进 out[]（零拷贝） */
        const int g = read_at(g_fd, (char*)out, want, off);
        if (g < 0) {
            db_err("short-read", -1, want);
            return ST_DB_E_IO;
        }
        if (g != want) {
            db_err("truncated", g, want);
            return ST_DB_E_TRUNC;
        }
    } else {
        /* v1 旧库：读进 200 B 步进的原始缓冲，再逐条**规整**成 328 B（icon 清零 = 空串）。
         * 不规整就是错位读 —— 那正是"旧库能读"这条要求最容易写错的地方。 */
        const int g = read_at(g_fd, (char*)g_v1raw, want, off);
        if (g < 0) {
            db_err("short-read", -1, want);
            return ST_DB_E_IO;
        }
        if (g != want) {
            db_err("truncated", g, want);
            return ST_DB_E_TRUNC;
        }
        for (int i = 0; i < n; i++) {
            const unsigned char* s = g_v1raw + (long)i * g_rec;
            unsigned char* d = (unsigned char*)&out[i];
            memset(d, 0, sizeof(struct VpIdxRec));
            memcpy(d, s, (size_t)g_rec);               /* g_rec == VPIDX_REC_V1 == 200 */
        }
    }
    if (got) *got = n;
    printf("[STORE] db page n=%d got=%d total=%d off=%d bytes=%d ver=%d\n",
           page, n, g_total, (int)off, want, g_ver);
    (void)fflush(0);
    return ST_DB_OK;
}
