/* vp_globals.c - ★ vpm 的全局共享状态：定义 + 一次性 mmap 初始化
 *
 * 为什么这些表是**指针**而不是静态数组（vpm.h 313-317 行已经写明，这里再说一遍，
 * 因为它是本项目最容易踩的坑）：构建一律 -fno-zero-initialized-in-bss。
 *   静态数组要么落进 .data（跟着 ELF 文件走，直接撞 96 KiB 的二进制上限），
 *   要么落进 .bss（p_memsz 涨 3 MB 以上，装载器按 memsz 建映像，老装载区 64 KiB 直接拒）。
 * 所以：g_files / g_db / g_src / 两个池**全部**在这里 vp_map() 出来，
 * 只在 .data 里留指针（8 B）与几个标量。
 * ★ v0.14.0：g_index **不在本文件映射** —— 索引正文落盘（user/vpm/vp_idx.h），
 *   需要整表时按实际条数 vp_map（vp_idx_load_all / vp_index_load_full），容量在 g_index_cap。
 *
 * 谁调：vpm_main 开头一次。**没调**就用 g_files/g_db/g_src/两个池是空指针解引用，直接页错误；
 *   g_index 还要额外过一次装载函数（否则 g_index == 0、g_index_cap == 0）。
 */
#include "vpm.h"

/* 两个池（小结构体，标量，留在 .data 无所谓：24 B / 24 B） */
struct VpPool g_pool;
struct VpInts g_ints;
int  g_index_cap;

/* 大表：全是指针，内容在 mmap 区 */
struct VpFile*   g_files;
struct VpPkg*    g_index;
struct VpInst*   g_db;
struct VpSource* g_src;

int  g_nindex;
int  g_ndb;
int  g_nsrc;

/* root 前缀（"" = 真实根）。**必须是数组**：vpm.h 就是这么声明的，
 * 而且 128 B 的零在 .data 里可接受（铁律 3 的路径上限）。 */
char g_root[VP_MAX_PATH];
int  g_verbose;

/* CLI/GUI 选项（--yes / --dry-run / --json ...），vpm.c 填 */
struct VpOpts g_opts;

/* 本文件内部：把一段 mmap 区清零。
 * 不用 memset：ring3 侧不链 libc，而且内核给的匿名页本来就全 0，
 * 这一遍是防御性的（万一映射复用了旧页/被别的映射挤掉）。 */
static void gp_zero(void* p, long n) {
    unsigned char* b = (unsigned char*)p;
    if (!b) return;
    for (long i = 0; i < n; i++) b[i] = 0;
}

/* 一张表 = 一次映射 + 清零；失败就打 fatal 并返回 VP_E_NOMEM。
 * 为什么 what 要写进日志：三张表的尺寸不同，只看 "nomem" 分不清是谁先挂的。 */
static int gp_map_table(void** out, long bytes, const char* what) {
    void* p = vp_map(bytes);
    if (!p) {
        vp_log(VP_TAG, "fatal stage=init reason=nomem what=%s bytes=%ld", what, bytes);
        return VP_E_NOMEM;
    }
    gp_zero(p, bytes);
    *out = p;
    return VP_OK;
}

int vp_global_init(void) {
    void* hole = 0;
    int rc;

    /* ① 字符串池 */
    g_pool.base = 0;
    g_pool.cap = 0;
    g_pool.used = 0;
    g_pool.failed = 0;
    rc = gp_map_table(&hole, (long)VP_POOL_BYTES, "pool");
    if (rc != VP_OK) return rc;
    g_pool.base = (char*)hole;
    g_pool.cap = VP_POOL_BYTES;
    /* 池头永远是一个 NUL：这样 o_xxx == 0 天然表示"没有这一项"，
     * 而不是"指向池第一个字节"（否则每个空字段都会读出下一个字段的内容）。 */
    g_pool.base[0] = 0;
    g_pool.used = 1;

    /* ② 依赖组池（int 数组） */
    g_ints.v = 0;
    g_ints.cap = 0;
    g_ints.used = 0;
    g_ints.failed = 0;
    rc = gp_map_table(&hole, (long)VP_INT_POOL * (long)sizeof(int), "ints");
    if (rc != VP_OK) return rc;
    g_ints.v = (int*)hole;
    g_ints.cap = VP_INT_POOL;

    /* ③ 落盘清单表 */
    g_files = 0;
    rc = gp_map_table(&hole, (long)VP_MAX_FILES * (long)sizeof(struct VpFile), "files");
    if (rc != VP_OK) return rc;
    g_files = (struct VpFile*)hole;

    /* ④ 索引表：★ v0.14.0 **不再在这里映射**。
     *   索引正文落盘在 /var/lib/vpm/index/vpm.db（格式真源 user/vpm/vp_idx.h），
     *   内存里只留"一页"就够；install/list 需要整表时由 vp_idx_load_all() /
     *   vp_index_load_full() 按**实际条数** vp_map，容量写进 g_index_cap。
     *   把 4096 条定长表换成"按需精确映射"就是这次废除 5000 条硬上限的落点。 */
    g_index = 0;
    g_nindex = 0;
    g_index_cap = 0;

    /* ⑤ 已装库表（本轮不动：仍是 VP_MAX_DB=4096 的定长表，
     *    已装库与落盘清单的落盘改造不在这一轮范围） */
    g_db = 0;
    g_ndb = 0;
    rc = gp_map_table(&hole, (long)VP_MAX_DB * (long)sizeof(struct VpInst), "db");
    if (rc != VP_OK) return rc;
    g_db = (struct VpInst*)hole;

    /* ⑥ 源表 */
    g_src = 0;
    g_nsrc = 0;
    rc = gp_map_table(&hole, (long)VP_MAX_SOURCES * (long)sizeof(struct VpSource), "sources");
    if (rc != VP_OK) return rc;
    g_src = (struct VpSource*)hole;

    return VP_OK;
}

/* 用量摘要（`vpm selftest` / -v 用）。
 * files_used：表里没有"已用条数"这个计数器（条数由各包自己的 nfiles 记账），
 *   所以这里数"被写过的槽"——o_path 非 0 或 size 非 0 即视为占用。
 *   它只用于日志/自检，不参与任何判定，数错不会造成行为差异。 */
void vp_global_usage(int* pool_used, int* files_used, int* ints_used) {
    int nf = 0;
    if (g_files) {
        for (int i = 0; i < VP_MAX_FILES; i++) {
            if (g_files[i].o_path != 0 || g_files[i].size != 0 || g_files[i].sha256[0] != 0) nf++;
        }
    }
    if (pool_used) *pool_used = g_pool.used;
    if (files_used) *files_used = nf;
    if (ints_used) *ints_used = g_ints.used;
}

/* 错误码 -> 短名（日志/退出码里必须分得开，vpm.h 57-75 行每个一个） */
const char* vp_err_name(int code) {
    switch (code) {
        case VP_OK:        return "ok";
        case VP_E_USAGE:   return "usage";
        case VP_E_PATH:    return "path";
        case VP_E_HASH:    return "hash";
        case VP_E_SIZE:    return "size";
        case VP_E_DEPENDS: return "depends";
        case VP_E_SPACE:   return "space";
        case VP_E_CONFLICT:return "conflict";
        case VP_E_CYCLE:   return "cycle";
        case VP_E_UNKNOWN: return "unknown";
        case VP_E_FORMAT:  return "format";
        case VP_E_IO:      return "io";
        case VP_E_NOMEM:   return "nomem";
        case VP_E_NOTINST: return "notinstalled";
        case VP_E_TXN:     return "txn";
        case VP_E_UNSUP:   return "unsupported";
        case VP_E_CORRUPT: return "corrupt";
        case VP_E_SIG:     return "signature";
        case VP_E_STOPPED: return "stopped";
        default:           return "unknown";
    }
}
