/* =============================================================================
 * user/vpm/vp_idx.h —— ★ v0.14.0：落盘索引 /var/lib/vpm/index/vpm.db 的**唯一格式真源**
 *
 * 为什么要有这个文件（用户任务书「第一铁律 / 第二铁律」）：
 *   旧实现把 3 个源的 Packages 解析进 `g_index[VP_MAX_PKGS=4096]`（mmap 的定长大表），
 *   商店再把 `vpm list --json` 的输出塞进 `StPkg p[ST_MAX_PKGS=64]` 静态数组。
 *   两道硬上限把「5000 个软件」挡在门外，而且两边上限还是各改各的、必然脱节。
 *
 * 现在的分工（一份格式、两个用户，谁都不许另写一份）：
 *   * **写**：`vp_idx.c`（vpm 侧）。update 时流式解析 stanza -> 立即追加定长记录，
 *     写完回填头、rename 原子生效。**stanza 正文从不驻留在内存里**。
 *   * **读**：`vp_idx.c`（vpm 侧 list/search/install 用）与
 *     `user/store/st_db.c`（商店分页用）。两边都只 `#include` 本文件，不许手抄常量。
 *
 * ================== 磁盘格式（全部小端、无对齐填充）==================
 *
 * 文件头 64 B：
 *   偏移  长度  字段
 *   0     4    u32  magic      = VPIDX_MAGIC
 *   4     2    u16  ver        = VPIDX_VER（★ v0.14.1 起 = 2；**读侧兼容 1**，见下面"版本兼容"）
 *   6     2    u16  rec_size   = 该版本记录的字节宽度（v2=328 / v1=200）
 *                              —— 读侧必须按它算偏移，不等就 VP_E_FORMAT
 *   8     4    u32  rec_count  去重后的记录条数（= 可分页条数）
 *   12    4    u32  raw_count  去重前的 stanza 总数（诊断用，打点 `raw=<n>`）
 *   16    4    u32  flags      bit0=1 本次走全量；bit0=0 走增量差异
 *   20    4    u32  build_ms   构建耗时（毫秒，诊断）
 *   24    8    u64  built_unix 构建时刻（unix 秒）
 *   32    32   u8   sha256     **记录区**（从 VPIDX_HDR 到文件尾）的 sha256
 *
 * 记录（定长，第 i 条在 **VPIDX_HDR + i*rec_size**）：
 *   偏移  长度  字段                                        v1   v2
 *   0     64   char name[64]      Package（ASCII，vp_name_ok） ✓    ✓
 *   64    24   char ver[24]       Version                      ✓    ✓
 *   88    8    char type[8]       native | linux | windows     ✓    ✓
 *   96    96   char summary[96]   Summary（UTF-8，中文显示名）  ✓    ✓
 *   192   4    u32  size          Filename 的字节数（0 = 没给） ✓    ✓
 *   196   2    u16  state         VPIDX_ST_*                    ✓    ✓
 *   198   1    u8   src           源序号（sources.list 下标）    ✓    ✓
 *   199   1    u8   flags         bit0 = 索引里给了 SHA256      ✓    ✓
 *   200   128  char icon[128]     卷内绝对路径或空串            ✗    ✓
 *
 * ★ 字符串一律 NUL 结尾；超长在 **UTF-8 字符边界**截断（绝不在多字节中间劈开，
 *     否则中文显示名会被劈成乱码 —— 见 vp_idx_trunc_utf8）。
 * ★ 定长记录 = 第 i 条偏移可直接算，不需要页目录；这也是「分页 O(1)」的根据。
 *
 * ================== 版本兼容（v0.14.1，**旧库必须能读**）==================
 * 为什么要升版本：v2 把记录从 200 B 扩到 328 B（尾部加 `icon[128]`）。**绝不静默改坏**：
 *   * 写侧只写 v2（VPIDX_VER=2 / VPIDX_REC=328），`update` 之后旧库自然被整份替换；
 *   * 读侧（本目录 vp_idx.c 与 user/store/st_db.c）接受下面的**合法配对**：
 *       ver=1 ⇄ rec_size=200  → 只读前 200 B，`icon` 视为空串（商店回退色块 + reason=old-index）
 *       ver=2 ⇄ rec_size=328  → 正常
 *     非法配对（rec_size 与 ver 不匹配 / 未知 ver）→ VP_E_FORMAT，打
 *     `[VPM] index ERR reason=bad-rec-size got=<rec_size> want=<该版本宽度>`，绝不"读多少算多少"；
 *   * 所有偏移**一律用头里的 rec_size**，不许拿 VPIDX_REC 当偏移（那正是旧库读不了的写法）。
 *
 * 记录顺序：**按 name 字节序升序**。
 *   为什么定死顺序：① 两次 update 必须产出**逐字节相同**的文件（任务书 §5.1 判据），
 *   顺序不定就没法比；② 主页面按「既有排序」可见 = 索引顺序，不需要商店再排一遍；
 *   ③ 同名去重后天然唯一，读侧不用再判重。
 *
 * 原子性：
 *   * 构建期只写 `vpm.db.tmp`（**只追加**，头先占位、末尾回填），
 *     失败一律 unlink .tmp，旧 vpm.db 一个字节都没被碰过；
 *   * 成功 = 回填头 + fsync 语义的 rename(.tmp -> .db)；rename 在 VFS 里是原子的；
 *   * 记录级「删除」不存在：索引是**整份重建**的（增量模式也是重建后 rename），
 *     所以不存在「只加不删」导致的幽灵数据。
 *
 * 内存口径（任务书要求量化，实测打点 `[VPM] index build mem=…`）：
 *   ① 解析阶段 O(1)：一条 stanza 缓冲 4 KiB + 一条定长记录，**不随总条数增长**；
 *   ② 去重/排序阶段 O(N)：每条只留 name（64 B）+ 胜出记录定位（8 B）= 72 B/条，
 *      5000 条 ≈ 360 KB；**stanza 正文（summary/desc 全文）全程不驻留**；
 *   ③ 读侧 O(page)：一页默认 24 条 = 24*328 = 7872 B，搜索 O(1)（一次扫读块 4 KiB）。
 * ============================================================================= */
#ifndef VIMTU_VP_IDX_H
#define VIMTU_VP_IDX_H

#include <stdint.h>
#include <stddef.h>

/* ==================== 格式常量 ==================== */
#define VPIDX_MAGIC      0x58444956u   /* "VIDX"（小端字节序列 V I D X） */
#define VPIDX_VER        2u            /* ★ v0.14.1：记录扩到 328 B（尾部 icon[128]） */
#define VPIDX_HDR        64
#define VPIDX_REC        328           /* v2 记录宽度（写侧只写这个） */
#define VPIDX_REC_V1     200           /* v1 记录宽度（**只读兼容**：icon 视为空串） */
#define VPIDX_NAME       64
#define VPIDX_VER_S      24
#define VPIDX_TYPE       8
#define VPIDX_SUM        96
#define VPIDX_ICON       128           /* icon[] 的字节数（含 NUL；有效内容 <= 127 B） */

/* 分页 */
#define VPIDX_PAGE_DEF   24            /* 每页默认 24 条（任务书指定） */
#define VPIDX_PAGE_MAX   128           /* 一次最多 128 条（= 25600 B，调用方缓冲上限） */

/* 记录状态（商店卡片角标 / 侧栏计数都用它） */
#define VPIDX_ST_AVAIL   0
#define VPIDX_ST_INST    1
#define VPIDX_ST_UPG     2

/* 记录 flags */
#define VPIDX_F_SHA      0x01u

/* ==================== 读侧兼容的两个小工具（两端共用的唯一判定）====================
 * 为什么要在这里：读侧有**两个**实现（vpm 的 vp_idx.c 与商店的 st_db.c），而"哪两种
 * (ver, rec_size) 组合合法"必须是**同一个判据** —— 否则一边接受 v1、另一边境拒，症状是
 * "vpm page 能看、商店白屏"。`static inline` 才能两端零成本共用（header-only，不新增 TU）。 */
static inline int vp_idx_rec_w(unsigned ver) {
    if (ver == 1u) return VPIDX_REC_V1;
    if (ver == 2u) return VPIDX_REC;
    return 0;                                  /* 未知版本 */
}
static inline int vp_idx_rec_ok(unsigned ver, unsigned rec_size) {
    const int want = vp_idx_rec_w(ver);
    return want > 0 && rec_size == (unsigned)want;
}

/* ==================== 一条记录（定长，可直接 memcpy 读写）==================== */
struct VpIdxRec {
    char     name[VPIDX_NAME];
    char     ver[VPIDX_VER_S];
    char     type[VPIDX_TYPE];
    char     summary[VPIDX_SUM];
    uint32_t size;
    uint16_t state;
    uint8_t  src;
    uint8_t  flags;
    /* ★ v0.14.1：卷内绝对路径（"/usr/share/<name>/icon.png"）或空串。
     *   v1 库读出来的记录这一格**一律为空串**（读侧按 rec_size 只拷前 200 B 并清零尾巴）。 */
    char     icon[VPIDX_ICON];
};
/* 编译期自检：结构体必须正好等于 VPIDX_REC（偏移由上面的排布决定，不许有填充） */
typedef char vp_idx_rec_size_check[(sizeof(struct VpIdxRec) == VPIDX_REC) ? 1 : -1];
/* 编译期自检：v1 的前 200 B 与 v2 的前 200 B 必须逐字段同偏移（否则 v1 只读前 200 B 会错位） */
typedef char vp_idx_rec_v1_prefix_check[
    (offsetof(struct VpIdxRec, icon) == VPIDX_REC_V1) ? 1 : -1];
/* ==================== 头（64 B，读侧解析到结构体里）==================== */
struct VpIdxHdr {
    uint32_t magic;
    uint16_t ver;
    uint16_t rec_size;
    uint32_t rec_count;
    uint32_t raw_count;
    uint32_t flags;
    uint32_t build_ms;
    uint64_t built_unix;
    uint8_t  sha256[32];
};
typedef char vp_idx_hdr_size_check[(sizeof(struct VpIdxHdr) == VPIDX_HDR) ? 1 : -1];

/* ==================== 路径 ==================== */
#define VP_DIR_INDEX     "/var/lib/vpm/index"      /* root 非空时一律拼在 root 后面 */
#define VP_FILE_INDEX    "/var/lib/vpm/index/vpm.db"
#define VP_FILE_INDEX_TMP "/var/lib/vpm/index/vpm.db.tmp"
#define VP_FILE_MARK     "/var/lib/vpm/lists"      /* 每源一份 <name>.Packages + <name>.mark */

/* ==================== 打点契约（测试按这些行计数，格式勿改）====================
 * 构建：
 *   [VPM] index begin path=/var/lib/vpm/index/vpm.db srcs=<n>
 *   [VPM] index rec name=<包名> ver=<版本> type=<t> src=<i> raw=<n>     （只在 --verbose 下逐条）
 *   [VPM] index build recs=<n> raw=<n> dedup=<n> bytes=<n> mem=<n> ms=<n> full=<0|1>
 *   [VPM] index commit ok path=… sha=<前 16 位 hex>
 *   [VPM] update source=<name> type=<type> url=<url> mode=full|delta|unchanged|failed pkgs=<n> bytes=<n>
 *   [VPM] update delta +<新增> -<下架> ~<替换> totals=<n>
 * 读：
 *   [VPM] page n=<page> size=<n> got=<n> total=<n> bytes=<n>
 *   [VPM] search kw=<kw> skip=<n> limit=<n> hits=<n> scanned=<n> bytes=<n>
 *   [VPM] index ERR reason=<bad-magic|bad-ver|bad-rec-size|truncated|short-read> got=<n> want=<n>
 *         （★ bad-rec-size 的 got = 头里的 rec_size，want = 该版本该有的宽度；
 *            v1 库（200 B）**不是**错误：正常读、icon 当空串、商店回退色块加 reason=old-index）
 * ============================================================================= */

/* ==================== 写侧（vp_idx.c）====================
 * 全部**只有一个实现**：update 用它建，store 不许另写一份写入器。 */

/* 按 **UTF-8 字符边界**截断 src 到 dst（cap 含结尾 NUL）；返回写进的字节数。
 * 绝不在多字节字符中间劈开（中文显示名一旦被劈成半个字符 = 乱码卡片）。
 * src 为 NULL / 空 → 写空串返回 0。 */
int vp_idx_trunc_utf8(char* dst, int cap, const char* src);

/* 增量打点的三个数（`[VPM] update delta +a -r ~c totals=n`）。
 * valid=0 表示"新/旧索引读不动，这三个数不可信"，调用方**不许**打 delta 行。
 * had_old=0 表示"构建时没有旧索引可比"（首次构建 / 旧索引损坏）—— 这时 +N 不是增量而是
 * 整份新建，同样**不打** delta 行（方案 §5 的 delta 定义是"与上一版记录逐条比对"）。 */
struct VpIdxDiff {
    int add;      /* 新增（新索引有、旧索引没有） */
    int del;      /* 下架（旧索引有、新索引没有） */
    int chg;      /* 替换（同名但 version/size/summary/type 有变） */
    int valid;
    int had_old;  /* 1 = 真的拿旧索引当基线比过 */
};

/* 流式构建整份索引：逐源流式解析 <root>/var/lib/vpm/lists/<name>.Packages，
 * 去重/排序后写 <root>/var/lib/vpm/index/vpm.db.tmp，尾部回填头 + rename。
 *   flags bit0 = 1 表本次走**全量**（写进文件头，纯诊断）。
 *   out_recs/out_raw/diff 可为 NULL。
 * 返回 VP_OK / VP_E_PATH / VP_E_IO / VP_E_NOMEM / VP_E_CORRUPT（= 一个源都没有 / 表已满）。
 * ★ 失败一律 unlink(.tmp)，旧 vpm.db 一个字节都没被碰过。 */
int vp_idx_build(unsigned flags, int* out_recs, int* out_raw,
                 struct VpIdxDiff* diff, char* err, int errcap);

/* ==================== 读侧（vp_idx.c / store 的 st_db.c）====================
 * 错误码口径（与方案 §2.3 表逐条对应，绝不"截断当成功"）：
 *   VP_E_USAGE(1)   page<1 / page_size 越界 / cap 不够
 *   VP_E_UNKNOWN(9) 索引文件不存在（= 还没 update 过）
 *   VP_E_IO(11)     打开失败 / 短读
 *   VP_E_FORMAT(10) magic / ver / rec_size 不符
 *   VP_E_CORRUPT(16) 文件被截断 / page 起点越界
 * 失败一律打点 `[VPM] index ERR reason=<bad-magic|bad-ver|bad-rec-size|truncated|short-read> got=<n> want=<n>`。 */
int vp_idx_open(const char* path, struct VpIdxHdr* h);
int vp_idx_read_page(const char* path, int page, int page_size,
                     struct VpIdxRec* out, int cap, int* got, int* total);
int vp_idx_search(const char* path, const char* kw, int skip, int limit,
                  int (*cb)(const struct VpIdxRec*, void*), void* ud,
                  int* hits, int* scanned);
/* 把整份索引装成 struct VpPkg*（g_index，容量 = 记录条数，写进 g_index_cap）。
 * ★ 如实登记的裁剪：定长记录里**没有** Filename / SHA256 / Depends / Arch，
 *   所以装出来的是"摘要级"记录（install 必须另走 vp_index_load_full，见 vpm.h）。
 *   v2 的 icon 会一起带出来（o_m_icon）；v1 库读出来是空串。 */
int vp_idx_load_all(char* err, int errcap);

/* ==================== ★ 落盘 state 同步（装/卸/update 之后）====================
 * 为什么要有它：`st_db.c` 按偏移读**原始记录**、`st_model.c:st_model_state()` 直接信
 * `r->state` —— 商店**没有** g_db，只有 vpm 进程内才有。所以记录里的 state 必须
 * 是**真值**，不能"留给读侧现算"（v0.14.0 第一版就是那么写的，于是商店的
 * "已安装/可升级"角标与侧栏计数永远是 0）。
 *
 * 语义（与 vp_db.c / vp_rel.c 同口径）：
 *   · 索引里没有这个名字                    -> VPIDX_ST_AVAIL
 *   · 已装版本 **<** 索引版本（vp_vercmp）   -> VPIDX_ST_UPG（可升级）
 *   · 已装版本 >= 索引版本                  -> VPIDX_ST_INST（已装，不降级）
 *
 * 做法：读已装库 -> 顺序扫记录区（4 KiB 块、一次最多 128 条）-> 只对**值变了**的那一条记录
 * 用 `vp_pwrite` 原地写回 -> 重算记录区 sha256 并回填头。**绝不整份重写索引**
 * （索引里那些字节是 update 的产物，state 只是它的一个派生位）。
 *
 * 打点：
 *   [VPM] index state done total=<n> inst=<n> upg=<n> patched=<n> bytes=<n> ms=<n>
 *   [VPM] index state ERR reason=<db|io|corrupt> rc=<n>
 *   [VPM] index state skip reason=no-index        （还没 update 过：不是错误）
 * 返回 VP_OK / VP_E_CORRUPT / VP_E_IO / 已装库的错误码（VP_E_CORRUPT 等）。
 * ★ 失败**不删索引**：索引本身可用，只是 state 没同步 —— 日志说清楚，由调用方决定要不要报错。 */
int vp_idx_sync_state(const char* path);

#endif /* VIMTU_VP_IDX_H */
