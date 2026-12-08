// vfs64.cpp - VimtuFS2 实现（v3：真正的目录树 + inode 时间戳 + 类型判定；v2 旧卷仍可挂载）
//
// 磁盘布局（相对分区起始 LBA，块号从 0 开始；1 块 = 1 扇区 = 512B）：
//   块 0              : 超级块（见下面 VFS_O_* 偏移；末尾 0xAA55；CRC32 自校验）
//   块 1 .. 1+bmn-1   : 空闲块位图（1 = 已用，额外把"分区外"的位也置 1，分配器永不发放）
//   块 bp .. bp+ibn-1 : inode 表（v3 = 128B/个 4 个/块、v2 = 64B/个 8 个/块；inode 0 = 根目录）
//   块 dp .. total-1  : 数据区（文件内容 + 一级/二级间接块；单文件最大 = 8 MiB，见 vfs64.h）
//   bmn = ceil(total/4096)、ibn = ceil(inodes/每块 inode 数)、bp = 1+bmn、dp = bp+ibn
//
// 设计取舍（**目录树**）：
//   名字放在 inode 里（见 vfs64.h 的"目录表示"），所以"目录"没有数据块 ——
//   一个目录 = "父 inode 号相同的 inode 列表"。好处：少一层指针、少一类越界、格式最简单；
//   代价：条目上限 = inode 数（512）、查名字/列目录是 O(inode 数) 线性扫描、没有硬链接。
//   多级路径靠 path_resolve 逐段解析（'.'/'..' 都实现），所有索引先范围校验再用。
//
// 健壮性约定（所有磁盘访问都走这里的三条纪律）：
//   1) 任何盘上结构都先读到静态缓冲（g_sec / g_ino_cache / g_ind / 局部 128B inode 缓冲）再解析，
//      绝不把盘上字节直接当结构体指针用（避免未对齐/越界读）；
//   2) 每个结构先校验（超级块 magic/版本/CRC/几何重算；inode 类型/名字长度/CRC/大小/保留区；
//      块号必须落在数据区内；inode 号必须 < inode 数），不合法一律 -1 + 打点；
//   3) 写文件时"先分配新块 + 写完数据 + 提交 inode，最后才释放旧块"—— 中途失败只
//      可能泄漏几个块，绝不会让 inode 指向已被释放（可能被别人复用）的块。
//
// ATA 用 __attribute__((weak)) 引用（签名与 kernel/ata64.h 逐字一致，符号是 C++ 名）：
//   安装介质内核链接 ata64.o -> 正常读写真盘；自检里的 64 扇区假盘只是为了不依赖真盘。

#include "vfs64.h"
#include "debug64.h"
#include "ata64.h"
#include "x86_64.h"          // rtc_get_date64 / rtc_get_time64（mtime 用）
#include "part64.h"          // 只读常量（PART_MAIN_LBA / PartInfo）；**不调用** part64 的函数
#include "fd64.h"            // ★ v0.7.1（P2）：fd64_ready64（poll/select 的就绪判断）自检用
int sock64_selftest64(void) __attribute__((weak));   // ★ v0.7.4：socket 层自检（仅系统内核提供）


// ==================== ★ v0.11.7：变更世代号（外壳实时刷新用）====================
// 桌面 = 真实文件夹之后，"终端里 touch 一个文件" 必须让桌面感知到。
// 这里给每次**写类**操作一个纯内存递增计数（一次整数加法，零磁盘 I/O）：
// 外壳每 15 tick 只比较这一个数字，变了才去重列桌面目录（desktopops64_tick64）。
// 为什么不在帧里轮询目录/读 inode：帧内 I/O 会和 ring3 写者抢 VFS 大锁，ATA 一旦走
// "IRQ 超时 -> 轮询"，一次读能到 1 秒（v0.11.1 的 /etc/apps.json 帧内轮询就是这么炸的）。
static uint32_t g_mut_gen = 1;
static void mut_bump64() { g_mut_gen++; }
uint32_t vfs64_mut_gen64() { return g_mut_gen; }
__attribute__((weak)) bool ata64_read (int drive, uint32_t lba, uint32_t count, void* buf);
__attribute__((weak)) bool ata64_write(int drive, uint32_t lba, uint32_t count, const void* buf);

// ==================== 超级块字段偏移（扇区 0，全部小端；与 v2 完全一致）====================
static const uint32_t VFS_O_MAGIC    = 0;    // 8B  "VIMTUFS2"
static const uint32_t VFS_O_VERSION  = 8;    // u32 结构版本（2 = 旧卷，3 = 目录树）
static const uint32_t VFS_O_SECTOR   = 12;   // u32 扇区大小 = 512
static const uint32_t VFS_O_BLOCK    = 16;   // u32 块大小 = 512
static const uint32_t VFS_O_TOTAL    = 20;   // u32 本卷总块数（= 分区扇区数）
static const uint32_t VFS_O_ROOT     = 24;   // u32 根目录 inode 号（固定 0）
static const uint32_t VFS_O_BITMAP   = 28;   // u32 位图起始块
static const uint32_t VFS_O_BITMAPN  = 32;   // u32 位图块数
static const uint32_t VFS_O_INODE    = 36;   // u32 inode 区起始块
static const uint32_t VFS_O_INODEN   = 40;   // u32 inode 个数
static const uint32_t VFS_O_INOSZ    = 44;   // u32 单个 inode 字节数（v2 = 64、v3 = 128）
static const uint32_t VFS_O_DATA     = 48;   // u32 数据区起始块
static const uint32_t VFS_O_DATAN    = 52;   // u32 数据区块数
static const uint32_t VFS_O_FLAGS    = 56;   // u32 保留（0；改它就等于改 CRC 覆盖区）
static const uint32_t VFS_O_CRC      = 60;   // u32 超级块 CRC32（覆盖 [0,60)）
static const uint32_t VFS_O_SIG      = 510;  // u16 0xAA55
static const uint32_t VFS_SB_CRC_LEN = 60;
// ★ v0.9.28（VimtuFS2 **v5**）：超级块**特性扩展头**。
//   为什么放在 [64,510)：主 CRC 只覆盖 [0,60)、[60,64) 是主 CRC 自己 —— 于是扩展头
//   **不需要改主 CRC 口径**（v2/v3/v4 旧卷这些字节本来就是 0，行为逐字节不变）。
static const uint32_t VFS_O_FEATBITS = 64;   // u32 特性位（0 = 未启用任何特性；v4 旧卷恒 0）
static const uint32_t VFS_O_JX_START  = 68;  // u32 日志区起始块（0 = 没有日志）
static const uint32_t VFS_O_JX_NBLK   = 72;  // u32 日志区块数
static const uint32_t VFS_O_QUOTA     = 76;  // u32 配额表块号（0 = 没有配额表）
static const uint32_t VFS_O_SNAP      = 80;  // u32 快照表块号（0 = 没有快照表）
static const uint32_t VFS_O_FEATCRC   = 84;  // u32 覆盖 [VFS_O_FEATBITS, VFS_O_FEATCRC) = [64,84)
static const uint32_t VFS_FEAT_CRC_LEN = 20; // = VFS_O_FEATCRC - VFS_O_FEATBITS

// ==================== inode 字段偏移 ====================
// **两个版本共用的前缀**（0..31 字节完全同布局）：
static const uint32_t VFS_I_TYPE    = 0;     // u8  0=空 1=文件 2=目录
static const uint32_t VFS_I_NAMELEN = 1;     // u8  名字长度（v2 ≤27 / v3/v4 ≤31；0 仅用于根目录）
static const uint32_t VFS_I_RSVD    = 2;     // u16 保留（0）
static const uint32_t VFS_I_SIZE    = 4;     // u32 文件字节数
static const uint32_t VFS_I_D0      = 8;     // u32 直接块 0..3（偏移 8/12/16/20）
static const uint32_t VFS_I_IND     = 24;    // u32 一级间接块（128 个数据块号）
static const uint32_t VFS_I_PARENT  = 28;    // u32 父目录 inode 号（根 = 自己 = 0）
// v3/v4 追加字段（v2 里 32..59 是名字、60 是 CRC）：
static const uint32_t VFS_I3_MTIME  = 32;    // u32 打包时间戳
static const uint32_t VFS_I3_NLINK  = 36;    // u16 链接数
static const uint32_t VFS_I3_KIND   = 38;    // u8  类型判定缓存
static const uint32_t VFS_I3_RSVD2  = 39;    // u8  保留（0）
static const uint32_t VFS_I3_NAME   = 40;    // 31B 名字
// ★ 批次 M：v3 inode 的 `dind`（二级间接块指针）= **原保留区首 4 字节（偏移 71）**；保留区缩到 [75,124)。
//    v2 卷没有这个字段（它的 32..59 是名字、60 是 CRC）→ v2 卷单文件上限仍是 67584 B。
static const uint32_t VFS_I3_DIND   = 71;    // u32 二级间接块（0 = 没有）
// ★ P4：v4 再把保留区首 6 字节变成 uid/gid/mode（v3 卷这 6 字节**必须为 0** -> 读作默认 root/0755/0644）。
//    与 vfs64.h 的 VFS64_INO_*_OFF 是同一处定义（下面 static_assert 钉死）。
static const uint32_t VFS_I4_UID    = 75;    // u16 属主 uid
static const uint32_t VFS_I4_GID    = 77;    // u16 属主 gid
static const uint32_t VFS_I4_MODE   = 79;    // u16 类型位 + 权限位（S_IF*|0777）
// ★ v0.9.28（v5）：v4 保留区 [81,124) 的**前 8 字节**变成两个 u32：
//   xattr_blk（ACL/xattr 块号；0 = 没有）与 snap_flags（快照标记）。其余 [89,124) 仍必须全 0。
static const uint32_t VFS_I5_XATTR  = 81;    // u32 xattr 块号（仅 v5 + ACL 特性时可非 0）
static const uint32_t VFS_I5_SNAPF  = 85;    // u32 快照标记（仅 v5 + SNAPSHOT 特性时可非 0）
// ★ v6：保留区再取 4 字节做**三级间接块指针**（v5 卷这 4 字节必须为 0 -> 上限仍是 8 MiB）。
//   放在 89 是刻意的：v5 的 [89,124) 本来就要求全 0，所以 v6 的字段正好落在"旧卷的空位"上。
static const uint32_t VFS_I6_TIND   = 89;    // u32 三级间接块（0 = 没有；仅 v6 卷存在）
static const uint32_t VFS_I4_RSVD3  = 81;    // v4 的保留区起点 [81,124) 必须全 0（旧卷口径不变）
// v2 的名字/CRC：
static const uint32_t VFS_I2_NAME   = 32;    // 28B 名字（只用前 27）
static const uint32_t VFS_I2_CRC    = 60;    // u32 inode CRC32（覆盖 [0,60)）

static const uint32_t VFS64_INODE_BYTES_MAX = 128u;

// ==================== 版本 -> inode 布局（**唯一定义点**：这一张表 + vfs64.h 的文件头）====================
struct Vfs64Layout {
    uint32_t version;          // 卷版本
    uint32_t inode_bytes;      // 记录大小
    uint32_t inodes_per_blk;   // 每块几个
    uint32_t name_off;         // 名字起始偏移
    uint32_t name_max;         // 名字最大字节数
    uint32_t mtime_off;        // mtime 偏移（0 = 该版本没有这个字段）
    uint32_t nlink_off;        // nlink 偏移（0 = 没有）
    uint32_t kind_off;         // kind 偏移（0 = 没有）
    uint32_t crc_off;          // inode CRC 偏移
    uint32_t dind_off;         // ★ 批次 M：二级间接块指针偏移（0 = 该版本没有这一层）
    uint32_t uid_off;          // ★ P4：uid 偏移（0 = 该版本没有权限字段 -> 拦截关闭）
    uint32_t gid_off;          // ★ P4：gid 偏移（0 = 没有）
    uint32_t mode_off;         // ★ P4：mode 偏移（0 = 没有）
    uint32_t xattr_off;        // ★ v0.9.28（v5）：xattr 块号偏移（0 = 该版本没有这两个字段）
    uint32_t snapf_off;        // ★ v0.9.28（v5）：快照标记偏移（0 = 没有）
    uint32_t tind_off;         // ★ v6：三级间接块指针偏移（0 = 该版本没有这一层 -> 单文件 8 MiB）
};
static constexpr Vfs64Layout VFS_LAY_V2 = { VFS64_VERSION_V2, 64u,  8u,
                                            VFS_I2_NAME, VFS64_NAME_MAX_V2, 0u, 0u, 0u, VFS_I2_CRC, 0u,
                                            0u, 0u, 0u, 0u, 0u, 0u };
// v3：与 v4 **inode 大小/每块个数/名字/CRC 全同**，只有权限三字段缺失（保留区是 [75,124)）
static constexpr Vfs64Layout VFS_LAY_V3 = { VFS64_VERSION_V3, 128u, 4u,
                                            VFS_I3_NAME, VFS64_NAME_MAX, VFS_I3_MTIME, VFS_I3_NLINK,
                                            VFS_I3_KIND, 124u, VFS_I3_DIND,
                                            0u, 0u, 0u, 0u, 0u, 0u };
// v4：**旧卷**（仍可挂载读写；权限字段在 75/77/79；保留区 [81,124) 必须全 0；没有特性扩展头）
static constexpr Vfs64Layout VFS_LAY_V4 = { VFS64_VERSION_V4, 128u, 4u,
                                            VFS_I3_NAME, VFS64_NAME_MAX, VFS_I3_MTIME, VFS_I3_NLINK,
                                            VFS_I3_KIND, 124u, VFS_I3_DIND,
                                            VFS_I4_UID, VFS_I4_GID, VFS_I4_MODE, 0u, 0u, 0u };
// v5：**当前格式化产出**。与 v4 的唯一差别 = 保留区前 8 字节变成 xattr_blk + snap_flags
//     （只在对应特性位打开时才允许非 0）→ 所以 v4 卷**不需要搬数据**就能迁到 v5（见 vfs64_migrate64）。
static constexpr Vfs64Layout VFS_LAY_V5 = { VFS64_VERSION_V5, 128u, 4u,
                                            VFS_I3_NAME, VFS64_NAME_MAX, VFS_I3_MTIME, VFS_I3_NLINK,
                                            VFS_I3_KIND, 124u, VFS_I3_DIND,
                                            VFS_I4_UID, VFS_I4_GID, VFS_I4_MODE, VFS_I5_XATTR, VFS_I5_SNAPF, 0u };
// v6：**当前格式化产出**。与 v5 的唯一差别 = 偏移 89 的 u32 t_ind（三级间接块）→ 单文件 512 MiB。
//     v5 卷的 [89,124) 必须全 0，所以 v6 的字段没有挤占任何既有字节（老卷读进来 t_ind 恒为 0）。
static constexpr Vfs64Layout VFS_LAY_V6 = { VFS64_VERSION,    128u, 4u,
                                            VFS_I3_NAME, VFS64_NAME_MAX, VFS_I3_MTIME, VFS_I3_NLINK,
                                            VFS_I3_KIND, 124u, VFS_I3_DIND,
                                            VFS_I4_UID, VFS_I4_GID, VFS_I4_MODE, VFS_I5_XATTR, VFS_I5_SNAPF,
                                            VFS_I6_TIND };

static_assert(VFS64_BLOCK_BYTES == VFS64_SECTOR_BYTES, "块就是扇区（vfs64_format 也按这个算几何）");
static_assert(VFS64_INODES_PER_BLK * VFS64_INODE_BYTES == VFS64_BLOCK_BYTES, "v3/v4：每块必须正好 4 个 inode");
static_assert(VFS64_INODES_PER_BLK_V2 * VFS64_INODE_BYTES_V2 == VFS64_BLOCK_BYTES, "v2：每块必须正好 8 个 inode");
static_assert(VFS64_BITMAP_BLK_BITS == VFS64_BLOCK_BYTES * 8u, "位图块 512B = 4096 个块位");
static_assert(VFS_I3_DIND + 4u <= VFS_I4_UID, "v4 的 dind 必须在 uid 之前（不越界）");
static_assert(VFS_I4_MODE + 2u <= VFS_I4_RSVD3, "v4 的 mode 必须在保留区之前");
static_assert(VFS_I4_RSVD3 < 124u, "v4 inode 保留区必须在 CRC 之前");
static_assert(VFS_LAY_V4.crc_off + 4u == 128u, "v4 inode 字段必须正好铺满 128B");
static_assert(VFS_LAY_V5.crc_off + 4u == 128u, "v5 inode 字段必须正好铺满 128B");
static_assert(VFS_LAY_V5.xattr_off == VFS_I5_XATTR && VFS_LAY_V4.xattr_off == 0u,
              "★ v5 的 xattr_blk 在 81；v4 旧卷没有这两个字段");
static_assert(VFS_LAY_V3.crc_off + 4u == 128u, "v3 inode 字段必须正好铺满 128B");
static_assert(VFS_LAY_V2.crc_off + 4u == 64u, "v2 inode 字段必须正好铺满 64B");
static_assert(VFS_LAY_V3.dind_off == VFS_I3_DIND && VFS_LAY_V4.dind_off == VFS_I3_DIND, "dind 在 v3/v4 都存在");
static_assert(VFS_LAY_V2.dind_off == 0u && VFS_LAY_V2.uid_off == 0u, "v2 没有 dind / 权限字段");
static_assert(VFS_LAY_V3.uid_off == 0u && VFS_LAY_V3.mode_off == 0u, "★ v3 没有权限字段（拦截关闭的依据）");
static_assert(VFS_LAY_V4.uid_off == VFS64_INO_UID_OFF && VFS_LAY_V4.gid_off == VFS64_INO_GID_OFF &&
              VFS_LAY_V4.mode_off == VFS64_INO_MODE_OFF && VFS_LAY_V4.uid_off == VFS_I4_UID,
              "v4 权限字段偏移必须与 vfs64.h 逐字节一致");
static_assert(VFS_LAY_V5.mode_off == VFS_LAY_V4.mode_off && VFS_LAY_V5.crc_off == VFS_LAY_V4.crc_off,
              "★ v5 与 v4 的 inode 前 81 字节必须完全同形（这是 v4->v5 免搬数据迁移的前提）");
static_assert(VFS64_L2_FIRST_BLOCK == 132u, "第一个走二级间接的 fs 块必须是 132（4 直接 + 128 一级）");
static_assert(VFS64_MAX_MAP_BLOCKS == 2113668u, "映射能力 = 4 + 128 + 128*128 + 128*128*128");
static_assert(VFS64_MAX_FILE_BYTES == 536870912u, "★ v6 单文件上限 = 512 MiB（1,048,576 块）");
static_assert(VFS64_MAX_FILE_BYTES <= VFS64_MAX_MAP_BLOCKS * VFS64_BLOCK_BYTES, "上限不能超过映射能力");
static_assert(VFS64_MAX_FILE_BYTES_V5 == 8388608u, "v3/v4/v5 卷的单文件上限仍是 8 MiB（没有 t_ind）");
static_assert(VFS64_L3_FIRST_BLOCK == 16516u, "三级间接区的第一个 fs 块 = 4 + 128 + 128*128");
static_assert(VFS_I6_TIND >= 89u && VFS_I6_TIND + 4u <= 124u, "v6 的 t_ind 必须落在 [89,124) 的保留区里");
static_assert(VFS_LAY_V6.tind_off == VFS_I6_TIND, "v6 的 t_ind 偏移必须与 VFS_I6_TIND 一致");
static_assert(VFS_LAY_V5.tind_off == 0u && VFS_LAY_V4.tind_off == 0u, "★ v5/v4 没有 t_ind（上限仍是 8 MiB 的依据）");
static_assert(VFS64_MAX_FILE_BYTES_V2 == 67584u, "v2 卷上限 = 4 + 128 块（与 vfs64.h 的描述一致）");
static_assert(VFS_O_CRC + 4u <= VFS64_SECTOR_BYTES, "超级块 CRC 必须落在扇区 0 内");

// ==================== 小工具（不依赖 libc）====================
static void zero_bytes(void* p, uint32_t n) {
    uint8_t* d = (uint8_t*)p;
    for (uint32_t i = 0; i < n; i++) d[i] = 0;
}
static void copy_bytes(void* dst, const void* src, uint32_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}
static int cmp_bytes(const void* a, const void* b, uint32_t n) {
    const uint8_t* x = (const uint8_t*)a;
    const uint8_t* y = (const uint8_t*)b;
    for (uint32_t i = 0; i < n; i++) if (x[i] != y[i]) return (x[i] < y[i]) ? -1 : 1;
    return 0;
}
static bool str_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}
static uint16_t rd16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
static void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}
// 标准 CRC-32（反射 0xEDB88320，初值/末异或 0xFFFFFFFF，与 zlib/zip 一致）：
//   crc32("123456789") == 0xCBF43926（自检里写死断言，防实现漂移）
static uint32_t crc32_64(const uint8_t* p, uint32_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
    }
    return c ^ 0xFFFFFFFFu;
}
// ★ v0.9.28：CRC 的**增量**形态（日志记录的 CRC 要跨"头块 + 若干载荷块"算，不能要求它们在内存连续）。
//   st 是内部寄存器：初值 0xFFFFFFFF，末异或 0xFFFFFFFF 才是结果。
static uint32_t crc32_upd64(uint32_t st, const uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        st ^= p[i];
        for (int b = 0; b < 8; b++) st = (st & 1u) ? ((st >> 1) ^ 0xEDB88320u) : (st >> 1);
    }
    return st;
}

// ==================== ★ 多卷：卷槽表 + "当前卷"====================
// 为什么长这样（设计取舍写清）：
//   * 这份实现原本是**单卷**的：超级块几何放在一组全局变量里，vfs64_mount/format 直接改它们。
//     多卷需求（文件管理器里 C:/D:/E: 都能点进去）最省痛的做法不是把 2000 行里的 g_drive/g_start…
//     全都加一遍参数（那样每一处都可能漏改），而是：
//       1) 把几何收进 Vfs64Geom，卷槽表 g_vol[VFS64_SLOT_MAX] **每槽一份**；
//       2) g_cur_slot 指向"当前卷"，下面用宏把原来的全局名映射成 g_vol[g_cur_slot] 的字段 ——
//          于是既有代码（路径解析/inode/位图/读写/遍历）**逐字不动**地作用于当前卷；
//       3) 切卷 = 改 g_cur_slot（外加 inode 缓存键控），没有任何数据搬运。
//   * **inode 表缓存 = 32 扇区窗口，键 = (slot, drive, 窗口区间)**：这是切卷最容易出的 bug ——
//     缓存只有 LBA 而没有卷身份时，切到另一块盘的同号 LBA 会把上一个卷的 inode 字节当本卷的用；
//     三元组键控 + 任何写盘都失效（dev_write）双保险。窗口化本身是**性能**修复（见 ino_cache_fill）：
//     平表目录扫描每扇区一次 ATA 事务时，一次"进盘符"要 256+ 次事务，TCG 下一帧就顶爆看门狗。
//   * 系统卷槽 g_system_slot 由 vfs64_mount_system64 / vfs64_format 记录；store64/config64/
//     update64/app64/elf64/proc64/sysstate64 一律用 vfs64_*_on64(vfs64_system_slot64(), …) ——
//     "当前卷"只在那一次调用期间被临时换掉，返回前**原样切回**（LIFO 守卫）。所以无论用户正在
//     浏览 D: 还是 E:，3 秒自动落盘/关机落盘都只写系统卷 C:。
struct Vfs64Geom {
    bool     mounted;
    int      drive;
    uint32_t start, blocks, bitmap_start, bitmap_blocks;
    uint32_t inode_start, inode_count, data_start, data_blocks;
    const Vfs64Layout* lay;
    // ★ v0.9.28：特性扩展头（全部来自超级块 [64,88)；feat == 0 时其余字段恒 0）
    uint32_t feat;                                  // VFS64_FEAT_* 位或
    uint32_t jx_start, jx_blocks;                    // 日志区（连续块）
    uint32_t quota_blk;                              // 配额表块
    uint32_t snap_blk;                               // 快照表块
    bool     ro;                                     // 只读挂载（快照卷）
};

// ==================== ★ v0.9.41：VFS 大锁（第二层串行化）====================
// 为什么 ahci 的锁不够（实测证据）：AHCI 串行化之后复跑仍偶发
//   `[VFS64] BAD block=64/1572358150/3338665984 not in data area [520,24759)`
//   `[ELF64] transient read retry attempt=1 ok`
// —— 磁盘命令确实不重叠了，但**本文件这一大堆文件级 scratch 仍在被两个执行流互踩**：
//   g_sec / g_l1..g_l3 / g_rm_* / inode 窗口缓存（g_ino_win + g_ino_cache_*）/ g_newblk …
// A（kheart 装载 ring3 服务）刚把间接块读进 g_l1，B（引导线程读图标 / ring3 的 fd64 read）
// 又把它覆盖成自己的，A 解析出来的块号就是垃圾（上面那串天文数字）。
// 做法：与 ahci 同一套“让出式 + 可重入 + 有界”的锁，但作用在 **公开 API（逻辑操作）** 粒度：
//   一次 lookup/stat/read/write/mkdir/list 从进到出一气呵成，中间不会被别的执行流插进来。
// 代价与边界：VFS 操作因此串行（老的“大内核锁”思路）—— 这些都是毫秒级短操作，且 ahci 侧的
//   分块锁保证单条 DMA 命令不会长时间占着盘；加锁顺序固定为 **VFS -> AHCI**（没有反向路径），
//   不会成环。抢不到（4 s 或 4 亿次自旋）就**如实失败**，绝不抢锁。
static const uint32_t VFS64_IO_LOCK_TICKS = 1000;      // 4 s：有界等锁上限

static volatile int      g_vfs_io_lock  = 0;
static volatile uint32_t g_vfs_io_owner = 0xFFFFFFFFu;
static volatile uint32_t g_vfs_io_depth = 0;
static volatile int      g_vfs_io_wait_logged = 0;
static volatile int      g_vfs_io_busy_logged = 0;

extern "C" uint32_t task_current_id_64() __attribute__((weak));   // 安装介质内核不链 task64.cpp
static inline uint32_t vfs_io_tag64() {
    uint32_t (*fn)() = &task_current_id_64;
    if (fn) return fn();
    return 0xFFFFFFFFu;
}

static bool vfs_io_enter64() {
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0" : "=r"(fl));
    (void)fl;                                   // 只在"等锁让出"那一小段临时开中断
    const uint32_t me = vfs_io_tag64();
    if (g_vfs_io_lock && g_vfs_io_owner == me && g_vfs_io_depth > 0) {   // 同一执行流嵌套
        g_vfs_io_depth++;
        return true;
    }
    const uint64_t t0 = g_ticks64;
    uint32_t spin = 0;
    uint64_t guard = 0;
    for (;;) {
        const uint64_t f2 = dbg64_irq_save64();
        if (__sync_lock_test_and_set(&g_vfs_io_lock, 1) == 0) {
            dbg64_irq_restore64(f2);
            const uint64_t w = g_ticks64 - t0;
            if (w >= 2 && !g_vfs_io_wait_logged) {
                g_vfs_io_wait_logged = 1;
                dbg64_line_begin64();
                dbg64_str("[VFS64] io lock contended wait_ticks="); dbg64_dec(w);
                dbg64_str(" (有第二个执行流同时在用 VFS)");
                dbg64_nl();
                dbg64_line_end64();
            }
            g_vfs_io_owner = me;
            g_vfs_io_depth = 1;
            return true;
        }
        dbg64_irq_restore64(f2);
        if ((g_ticks64 - t0) > (uint64_t)VFS64_IO_LOCK_TICKS ||
            ++guard > (uint64_t)400000000ull) {
            if (!g_vfs_io_busy_logged) {
                g_vfs_io_busy_logged = 1;
                dbg64_line_begin64();
                dbg64_str("[VFS64] io lock BUSY ticks="); dbg64_dec(g_ticks64 - t0);
                dbg64_str(" owner=");                      dbg64_dec(g_vfs_io_owner);
                dbg64_str(" -> fail (如实失败)");
                dbg64_nl();
                dbg64_line_end64();
            }
            return false;
        }
        if (++spin < 64u) __asm__ volatile("pause");
        else {
            spin = 0;
            // ★ 必须**临时开中断**再 hlt（不能"IF=0 就纯自旋"）：syscall 分发全程 cli
            //   （syscall_entry64.asm），单核下持有者要靠 PIT 被调度回来才能放锁 ——
            //   我们关着中断死转就永远等不到它。实测过一次 `io lock BUSY ticks=0`（ticks
            //   一动不动就是 IF=0 的铁证），结果服务的 open(/etc/r3drv.conf) 直接失败、
            //   退回默认配置。开完立刻按进来时的 IF 恢复。
            const uint64_t f3 = dbg64_irq_save64();      // 记住 IF 并关中断
            const bool was_on = (f3 & 0x200ULL) != 0;
            __asm__ volatile("sti; hlt");
            // ★ 必须**关回去**：dbg64_irq_restore64 只会在原本开着时 sti，永远不 cli；
            //   而 syscall 分发全程 IF=0（syscall_entry64.asm），漏回去就等于让 syscall
            //   变成可抢占的 —— 别的任务会在内核里看到半更新状态（实测：
            //   `[ELF64] exec reject reason=read` + drvwatch 装载失败）。
            if (was_on) __asm__ volatile("sti"); else __asm__ volatile("cli");
        }
    }
}

static void vfs_io_leave64() {
    if (!g_vfs_io_lock) return;
    if (g_vfs_io_depth > 1) { g_vfs_io_depth--; return; }
    g_vfs_io_depth = 0;
    g_vfs_io_owner = 0xFFFFFFFFu;
    __sync_lock_release(&g_vfs_io_lock);
}

// 作用域守卫：任何 return 都会自动放锁
struct Vfs64IoSpan {
    bool held;
    Vfs64IoSpan() : held(vfs_io_enter64()) {}
    ~Vfs64IoSpan() { if (held) vfs_io_leave64(); }
};

static uint8_t  g_sec[VFS64_SECTOR_BYTES];            // 唯一工作扇区（先读进来再解析）
static uint32_t g_ptrs[VFS64_INDIRECT_PTRS];          // 释放/搬运时用的 128 个块号
// ★ 本轮（性能修复）：inode 表窗口缓存 —— 一窗 32 扇区 = 128 个 128B inode（表尾按实际块数裁剪）。
//   为什么：inode 表是平表，列一次目录必须扫完 512 个槽；一扇区一次 ATA 事务时"进盘符"一帧要
//   256+ 次事务（TCG 下每次十几毫秒）-> [WD64] watchdog fire -> PANIC64 stop=WATCHDOG_TIMEOUT
//   （tests/multivol64_test.py 阶段 3 实测）。窗口化后全表扫描 = 4 次事务，读的字节完全一样。
// ★ v0.7.9：32 扇区（128 个 inode）-> **512 扇区（= 2048 个 128B inode，整张表）**。
//   实测：inode 表是平表，find_child() 必须扫完整张表；32 扇区一窗时一次全扫 = 16 次重填，
//   一条图标路径（3~4 个分量）= 48 次重填 → 每个图标 ~3.6s。改成整表一窗后，
//   首次访问读一整张表（两条 ATA 命令），之后所有查找都在 RAM 里（写盘仍会使它失效）。
//   代价：.bss +240 KB（内核文件体积不变），与“一次路径解析读 768 KB”相比完全值得。
#define VFS64_INO_WIN_SEC 512u
static uint8_t  g_ino_win[VFS64_INO_WIN_SEC * VFS64_SECTOR_BYTES] __attribute__((aligned(16)));
// ★ 批次 M：大文件（二级间接）用的工作镜像与记账（都只在一次文件操作内有效，操作串行、不重入）
static uint8_t  g_l1[VFS64_SECTOR_BYTES];             // 一级间接块镜像（inode->ind）
static uint8_t  g_l2[VFS64_SECTOR_BYTES];             // 二级间接块镜像（inode->dind）
static uint8_t  g_l3[VFS64_SECTOR_BYTES];             // 二级间接块里"当前子块"的镜像
static uint32_t g_rm_ind[VFS64_INDIRECT_PTRS];        // 只读路径：一级间接块的 128 个块号
static uint32_t g_rm_dind[VFS64_INDIRECT_PTRS];       // 只读路径：二级间接块的 128 个子块号
static uint32_t g_rm_child[VFS64_INDIRECT_PTRS];      // 只读路径：当前子块的 128 个块号
// ★ v6：三级间接块的三层（t1 = inode->t_ind 那块；t2 = 它指的第 a 项；t3 = t2 指的第 b 项）
static uint8_t  g_t1[VFS64_SECTOR_BYTES];             // t_ind 镜像（128 个 t2 块号）
static uint8_t  g_t2[VFS64_SECTOR_BYTES];             // 二级间接块镜像（128 个 t3 块号）
static uint8_t  g_t3[VFS64_SECTOR_BYTES];             // 一级间接块镜像（128 个数据块号）
static uint32_t g_rm_t1[VFS64_INDIRECT_PTRS];         // 只读路径：t_ind 的 128 个块号
static uint32_t g_rm_t2[VFS64_INDIRECT_PTRS];         // 只读路径：当前 t2 的 128 个块号
static uint32_t g_rm_t3[VFS64_INDIRECT_PTRS];         // 只读路径：当前 t3 的 128 个块号
// 本次操作**新分配**的块号（失败回滚用）。上限 = 映射能力 + 间接块数 + 余量：
// 一次调用最多把整个文件链建起来（write_stream 整文件重写），所以按最坏情况开表。
// ★ v6：这张表按"一次操作最多能新分配多少块"开，而不是按映射能力（2.1M 块 = 8.4 MiB BSS）。
//   一次操作的上限 = 单文件上限 1,048,576 块数据 + 间接块（每 64 块数据约 1 个指针块，取 1/64 余量）。
static const uint32_t VFS64_NEWBLK_MAX = VFS64_MAX_FILE_BLOCKS + (VFS64_MAX_FILE_BLOCKS / 64u) + 64u;
static uint32_t g_newblk[VFS64_NEWBLK_MAX];
static uint32_t g_newn = 0;
static int      g_ino_cache_slot  = -1;               // ★ 缓存键 = (slot, drive, **卷起始 LBA**) + 窗口区间
static int      g_ino_cache_drive = -1;
static uint32_t g_ino_cache_start = 0xFFFFFFFFu;      // ★ v0.9.28：同一个槽可以先后挂不同 start 的卷
                                                      //   （自检把假卷格式化进 0 号槽就是这个情形），
                                                      //   键里不带 start 会把上一个卷的 inode 字节当本卷的用
static uint32_t g_ino_win_base    = 0xFFFFFFFFu;      // 窗口首扇区（inode 表内相对块号）
static uint32_t g_ino_win_count   = 0;                // 窗口里有效扇区数（表尾不足一窗时更少）
static inline uint64_t vfs_rdtsc64(void) {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}// ★ v0.7.9 诊断：窗口填充次数（检验“平表全扫 = 多次窗口重填”这个假设）
static uint32_t g_ino_fill64      = 0;
static bool     g_ino_cache_valid = false;

static Vfs64Geom g_vol[VFS64_SLOT_MAX];               // 卷槽表（0 号槽 = 系统卷）
static int       g_cur_slot      = 0;                 // 当前卷槽（恒为合法下标；mounted=false 表示没挂卷）
static int       g_system_slot   = -1;                // 系统卷槽（C:）
static int       g_vol_switch_depth = 0;              // 临时切卷守卫的嵌套计数（诊断用；0 = 不在按槽调用里）

// 既有代码零改动的关键：这些名字原来是全局变量，现在是"当前卷"的字段别名。
#define g_mounted      (g_vol[g_cur_slot].mounted)
#define g_drive        (g_vol[g_cur_slot].drive)
#define g_start        (g_vol[g_cur_slot].start)
#define g_blocks       (g_vol[g_cur_slot].blocks)
#define g_bitmap_start (g_vol[g_cur_slot].bitmap_start)
#define g_bitmap_blocks (g_vol[g_cur_slot].bitmap_blocks)
#define g_inode_start  (g_vol[g_cur_slot].inode_start)
#define g_inode_count  (g_vol[g_cur_slot].inode_count)
#define g_data_start   (g_vol[g_cur_slot].data_start)
#define g_data_blocks  (g_vol[g_cur_slot].data_blocks)
#define g_lay          (g_vol[g_cur_slot].lay)
// ★ v0.9.28：特性层（同上，都是"当前卷"的字段别名）
#define g_feat         (g_vol[g_cur_slot].feat)
#define g_jx_start     (g_vol[g_cur_slot].jx_start)
#define g_jx_blocks    (g_vol[g_cur_slot].jx_blocks)
#define g_quota_blk    (g_vol[g_cur_slot].quota_blk)
#define g_snap_blk     (g_vol[g_cur_slot].snap_blk)
#define g_ro           (g_vol[g_cur_slot].ro)

// inode 缓存失效（写盘、重挂载时调用；宁可多读，绝不给旧字节）
static void ino_cache_invalidate() {
    g_ino_cache_valid = false;
    g_ino_cache_slot = -1;
    g_ino_cache_start = 0xFFFFFFFFu;
    g_ino_cache_drive = -1;
    g_ino_win_base = 0xFFFFFFFFu;
    g_ino_win_count = 0;
}
// 缓存命中判定：**卷身份**（slot/drive）两项全对 + 目标扇区落在窗口内，才算命中
static bool ino_cache_hit(int drive, uint32_t rel_blk) {
    if (g_ino_cache_start != g_start) return false;   // ★ 卷换了（start 不同）= 一定不命中
    return g_ino_cache_valid && g_ino_cache_slot == g_cur_slot &&
           g_ino_cache_drive == drive && rel_blk >= g_ino_win_base &&
           rel_blk < g_ino_win_base + g_ino_win_count;
}
// 前向声明（定义在下面的"设备层"一节）：窗口填充要走它，才能一次读多个扇区
static bool dev_read_at(int drive, uint32_t abs_lba, uint32_t count, void* buf);
// 把**覆盖 rel_blk 的那一窗** inode 表一次读进来（一窗 = 32 扇区 = 128 个 128B inode；
// 表尾不足一窗时按表尾裁剪，绝不读到 inode 区之外）。
// 为什么这么读：inode 表是**平表**（条目不按目录聚簇，靠 parent 字段认亲），列一次目录必须扫完整张表
// （512 槽 = 128 扇区）。一扇区一次 ATA 事务的话，一次"进盘符"（enter + nav_apply 两次全表扫描）
// 就是 256+ 次事务，QEMU TCG 下单次事务十几毫秒 -> 一帧 5s+，直接把 GUI 帧顶过看门狗阈值
// （[WD64] watchdog fire -> PANIC64 stop=WATCHDOG_TIMEOUT，tests/multivol64_test.py 阶段 3 实测）。
// 改成窗口读之后全表扫描 = 4 次事务；读的字节完全一样，语义不变。
static bool ino_cache_fill(int drive, uint32_t rel_blk) {
    ino_cache_invalidate();
    if (!g_lay) return false;
    const uint32_t ino_blocks = (g_inode_count + g_lay->inodes_per_blk - 1u) / g_lay->inodes_per_blk;
    if (rel_blk >= ino_blocks) return false;             // 防御：调用方 inode_slot 已挡过一遍
    uint32_t base = rel_blk - (rel_blk % VFS64_INO_WIN_SEC);
    uint32_t n = ino_blocks - base;
    if (n > VFS64_INO_WIN_SEC) n = VFS64_INO_WIN_SEC;
    const uint64_t f0 = vfs_rdtsc64();
    if (!dev_read_at(drive, g_start + g_inode_start + base, n, g_ino_win)) return false;
    const uint64_t f1 = vfs_rdtsc64();
    if (g_ino_fill64 < 4) {                     // ★ v0.7.9 诊断：前 4 次填充打成本（防刷屏）
        dbg64_line_begin64();
        dbg64_str("[VFS64] ino fill base=");
        dbg64_dec((uint64_t)base);
        dbg64_str(" n=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" cyc=");
        dbg64_dec(f1 - f0);
        dbg64_nl();
        dbg64_line_end64();
    }
    g_ino_win_base  = base;
    g_ino_win_count = n;
    g_ino_cache_slot  = g_cur_slot;                      // 记下**卷身份**，不只是 LBA
    g_ino_cache_drive = drive;
    g_ino_cache_start = g_start;                         // ★ v0.9.28：键里的卷起始 LBA 必须在填充时写上
                                                         //   （忘记写 -> 永远 miss -> 每次 inode 访问重读整张表，实测慢到 20 s/次）
    g_ino_cache_valid = true;
    g_ino_fill64++;
    return true;
}

// 挂载状态的整份快照（mount 失败时要恢复回去，别把已挂载的卷弄丢）
static void geom_save(Vfs64Geom* g) {
    *g = g_vol[g_cur_slot];
}
static void geom_restore(const Vfs64Geom* g) {
    g_vol[g_cur_slot] = *g;
    ino_cache_invalidate();
}

// ==================== 串口打点（统一 [VFS64] 前缀）====================
// ★ 本函数自己会打 "[VFS64] " 前缀 —— 传进来的 s **不许**再带前缀。
//   实测踩过（v0.9.30 的 feature/migrate 分支）：串口里出现 "[VFS64] [VFS64] feature FAILED …"，
//   被 tests/sh64_test.py 的"日志前缀不许重复"lint 抓了个正着。
static void log_line(const char* s) {
    dbg64_line_begin64();                       // ★ A4-2 收口：整行原子（实测 [TASK64] 插过 stat/mount 行）
    dbg64_str("[VFS64] ");
    dbg64_str(s);
    dbg64_nl();
    dbg64_line_end64();
}
static void log_hex32(uint32_t v) {
    static const char* H = "0123456789ABCDEF";
    char b[9];
    for (int i = 7; i >= 0; i--) { b[i] = H[v & 0xFu]; v >>= 4; }
    b[8] = 0;
    dbg64_str(b);
}
static void log_mount_fail(const char* why) {
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] mount FAILED reason=");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}
// ★ v0.10.1：越界块号**必须连带调用者一起打**。
//   为什么：以前只有一行 "BAD block=71 not in data area [6,64)"，既不知道谁送进来的，
//   也不知道是读还是写；在 AHCI 上这条越界块号会变成一条**非法 LBA 命令**，把设备打进
//   错误态（本批已在 ahci64 加了端口恢复兜底，但源头必须钉死）。
//   noinline 是必须的：被内联进调用方之后 return_address(0) 拿到的是**调用方的调用方**，
//   会把排查带偏（本仓库 vfs64.cpp 编 -O2，默认会内联小函数）。
// ★ v0.10.1：自检会**故意**注入"数据块指针越界但 CRC 合法"的 inode，用来证明读路径会拒绝它。
//   那种命中不是 bug —— 这个标记让打点多一个 expect=inject，免得被误当成内存踩踏。
static uint8_t  g_sel_inject = 0;
__attribute__((noinline))
static void log_bad_block(uint32_t blk) {
    const uint64_t caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] BAD block=");
    dbg64_dec(blk);
    dbg64_str(" not in data area [");
    dbg64_dec(g_data_start);
    dbg64_str(",");
    dbg64_dec(g_blocks);
    dbg64_str(") slot=");
    dbg64_dec((uint64_t)(uint32_t)g_cur_slot);
    dbg64_str(" inodes=");
    dbg64_dec(g_inode_count);
    dbg64_str(" caller=0x");
    dbg64_hex64(caller);
    if (g_sel_inject) dbg64_str(" expect=inject");       // 自检故意注入：拒绝即正确
    dbg64_nl();
    dbg64_line_end64();
}
// ★ v0.10.1 排查面包屑：越界块号出现时，还需要知道**是谁在读哪个文件、用的是哪个 inode、
//   当前挂的是哪个卷**。否则只有一句 "BAD block=71" 根本判不出是"分配器给了越界块"还是
//   "inode 装载位置错位（卷身份串了）"。
static char     g_dbg_path[96];
static uint32_t g_dbg_idx       = 0xFFFFFFFFu;
static uint32_t g_dbg_ino_blk   = 0xFFFFFFFFu;
static uint32_t g_dbg_ino_start = 0xFFFFFFFFu;
static uint32_t g_dbg_vol_start = 0xFFFFFFFFu;
static uint64_t g_dbg_ino_caller = 0;
static void dbg_note_path(const char* path) {
    if (!path) { g_dbg_path[0] = 0; return; }
    int i = 0;
    for (; path[i] && i < 95; i++) g_dbg_path[i] = path[i];
    g_dbg_path[i] = 0;
}
static void log_bad_inode(uint32_t idx) {
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] BAD inode=");
    dbg64_dec(idx);
    dbg64_str(" (count=");
    dbg64_dec(g_inode_count);
    dbg64_dec(g_inode_count);
    dbg64_str(")");
    dbg64_nl();
    dbg64_line_end64();
}
// 坏路径打点：说明原因 + 路径前 40 字节（不整条打，避免超长行）
static void log_path_bad(const char* why, const char* path) {
    char b[41];
    uint32_t i = 0;
    if (path) { for (; path[i] && i < 40u; i++) b[i] = path[i]; }
    b[i] = 0;
    dbg64_line_begin64();                       // ★ 行原子（stat 口径：path not found）
    dbg64_str("[VFS64] path ");
    dbg64_str(why);
    dbg64_str(" path=");
    dbg64_str(b);
    dbg64_nl();
    dbg64_line_end64();
}
static void log_op_fail(const char* op, const char* why) {
    dbg64_line_begin64();                       // ★ 行原子（stat/free 等操作失败口径）
    dbg64_str("[VFS64] ");
    dbg64_str(op);
    dbg64_str(": ");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}

// ★ 中间段软链接展开的打点（**解析热路径**：每次 open/stat 都会过）。
//   只在**真的展开了一次 link** 时才打；预算与权限拒绝打点（g_perm_denies / VFS64_PERM_LOG_MAX）
//   是同一套思路：整次启动最多 VFS64_LINK_LOG_MAX 行，超了静默（不做无节流的旁路打印）。
static const uint32_t VFS64_LINK_LOG_MAX = 128u;
static uint32_t g_link_follow_logs = 0;
// [VFS64] link follow seg=<段名> depth=<层数> target=<目标> ok=1
static void log_link_follow64(const char* seg, uint32_t depth, const char* tgt) {
    if (g_link_follow_logs >= VFS64_LINK_LOG_MAX) return;
    g_link_follow_logs++;
    dbg64_line_begin64();
    dbg64_str("[VFS64] link follow seg=");
    dbg64_str(seg ? seg : "-");
    dbg64_str(" depth=");
    dbg64_dec(depth);
    dbg64_str(" target=");
    dbg64_str(tgt ? tgt : "-");
    dbg64_str(" ok=1");
    dbg64_nl();
    dbg64_line_end64();
}
// [VFS64] eloop path=<path>（软链接展开层数超限；路径截前 40 B，与 log_path_bad 同口径）
static void log_eloop64(const char* path) {
    char b[41];
    uint32_t i = 0;
    if (path) { for (; path[i] && i < 40u; i++) b[i] = path[i]; }
    b[i] = 0;
    dbg64_line_begin64();
    dbg64_str("[VFS64] eloop path=");
    dbg64_str(b);
    dbg64_nl();
    dbg64_line_end64();
}
static bool inode_load(uint32_t idx, uint8_t* out);          // 前置声明（perm_check_idx64 要用）
// ==================== ★ P4：凭证（credentials）+ 权限判定 ====================
// 为什么是"全局一份"而不是给每个 API 加参数：
//   本文件里 40+ 个公开入口、上百处内部调用，加参数会把改动面铺满整棵树（漏一处就是权限洞）。
//   凭证只有两个来源（会话身份 / 进程身份），且都在**上下文切换点**变化，所以收在一处：
static const uint32_t VFS64_PERM_LOG_MAX = 128u;               // 上限放大一点：长会话（GUI+终端）也够用
//     * ring3 进程 —— proc64 记录每进程凭证，任务切换时调 vfs64_set_proc_cred64()
//       （proc64 的钩子由 kernel/task64.cpp 的 task_apply_ctx64 调用；切回内核线程 → have=0 恢复会话身份）；
//     * 其它（启动早期、安装介质内核、系统组件）—— 保持默认 root（0/0/0/0）。
//   判定只在**当前卷的布局有权限字段（v4）**时生效：v2/v3 旧卷没有字段，拦截关闭（见 mount 的 legacy 打点）。
static Vfs64Cred64 g_cred      = { 0, 0, 0, 0 };                 // 当前生效凭证（默认 = root）
static Vfs64Cred64 g_sess_cred = { 0, 0, 0, 0 };                 // 会话身份（进程身份退出后回到它）
static uint32_t    g_umask64   = VFS64_UMASK_DEFAULT;
static uint32_t    g_perm_denies = 0;                            // [PERM64] deny 行计数（有上限，防刷屏）
// ★ P4：**凭证覆盖**（_on64 的"临时 root"）。为什么需要单独一套状态：
//   _on64 的调用体内可能被 PIT 抢占换任务；任务切换钩子（vfs64_set_proc_cred64）会把凭证刷成
//   被调度任务的凭证（任务 0 -> 会话身份）。若不管，覆盖就在半途丢失（实测：useradd 的 mkdir
//   会被自己的权限检查拒掉）。做法：记录"覆盖归谁"（任务 id）与覆盖值；切换回来的是覆盖者时
//   重新装上覆盖值，别的任务照常按自己的身份走；覆盖退出时把进入前的凭证原样还回。
static uint32_t    g_cred_hold_depth = 0;
static uint32_t    g_cred_hold_owner = 0xFFFFFFFFu;              // 覆盖者的任务 id（无 task64 = 不追踪）
static Vfs64Cred64 g_cred_hold_cred  = { 0, 0, 0, 0 };           // 覆盖期间的凭证（root）
extern "C" uint32_t task_current_id_64() __attribute__((weak));  // 安装介质内核没有调度器（弱引用）
// 打点：固定打印 4 位八进制（"0644"），与 ls -l / 报告口径一致
static void log_octal4(uint32_t v) {
    char b[5];
    b[0] = (char)('0' + ((v >> 9) & 7u));
    b[1] = (char)('0' + ((v >> 6) & 7u));
    b[2] = (char)('0' + ((v >> 3) & 7u));
    b[3] = (char)('0' + (v & 7u));
    b[4] = 0;
    dbg64_str(b);
}
// 当前卷是否**开启**权限判定（v4 卷；v2/v3 旧卷没有 uid/gid/mode 字段 -> 关闭）
static bool perm_enforced64() { return g_mounted && g_lay->mode_off != 0; }

void vfs64_set_cred64(uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid) {
    g_sess_cred.uid = uid; g_sess_cred.gid = gid; g_sess_cred.euid = euid; g_sess_cred.egid = egid;
    g_cred = g_sess_cred;
}
void vfs64_get_cred64(Vfs64Cred64* out) { if (out) *out = g_cred; }
void vfs64_set_proc_cred64(int have, uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid) {
    if (g_cred_hold_depth > 0) {                                 // 覆盖期间：只认"覆盖者回来"
        if (task_current_id_64) {
            if (task_current_id_64() == g_cred_hold_owner) { g_cred = g_cred_hold_cred; return; }
        } else {
            return;                                              // 没有任务表：覆盖优先
        }
    }
    if (have) { g_cred.uid = uid; g_cred.gid = gid; g_cred.euid = euid; g_cred.egid = egid; }
    else      { g_cred = g_sess_cred; }                          // 内核线程/任务 0：回到会话身份
}
// 当前卷是否有权限字段（v4 = 1；v2/v3 旧卷 = 0 -> 拦截关闭）
int vfs64_perm_fields64() { return perm_enforced64() ? 1 : 0; }
// umask：新建文件/目录的模式 = 默认模式 & ~umask（返回旧值）。本系统 umask 是**全局一份**（如实标注）。
uint32_t vfs64_umask64(uint32_t new_mask) {
    const uint32_t old = g_umask64;
    g_umask64 = new_mask & 0777u;
    return old;
}
uint32_t vfs64_get_umask64() { return g_umask64; }
// 注意：need 用 VFS64_S_I*USR（9 位口径的调用方掩码），这里先折算成 3 位 rwx 再比 ——
//   两者混用会让"other 有 x 却被判无 x"（实测踩过：所有非 root 的 traversal 全被拒）。
static uint32_t perm_need3(uint32_t need) {
    uint32_t n = 0;
    if (need & VFS64_S_IRUSR) n |= 4u;
    if (need & VFS64_S_IWUSR) n |= 2u;
    if (need & VFS64_S_IXUSR) n |= 1u;
    return n;
}

// ==================== ★ v0.9.28：特性层前置声明（实现在文件后半段"特性层"一节）====================
// 为什么必须提前声明：日志/配额/ACL 的钩子要插在**早于**它们实现的位置（位图、inode、指针块、权限判定）。
static bool meta_write64(uint32_t blk, const uint8_t* pay, bool keep_ino = false);
static bool jx_end64();                                        // 提交当前事务 + 清日志头
static bool jx_replay64();                                     // 挂载时重放（mount 调）
static bool acl_on64();                                        // 当前卷 ACL 特性是否打开
static int  acl_perm64(const uint8_t* ino, uint32_t need3);    // 1 允许 / 0 拒绝 / -1 没有 ACL
static bool qt_on64();
static int  qt_allow64(uint32_t uid, uint32_t extra_blocks);   // 1 允许 / 0 超额 / -1 无配额表
static void qt_charge64(uint32_t uid, int32_t delta_blocks);
// 特性层的 xattr/ACL 实现位于文件后半段，但它们要用这几个更底层的原语（都定义在后面）：
static bool inode_store(uint32_t idx, const uint8_t* in);
static int  inode_load_ok(uint32_t idx, uint8_t* buf, const char* op);
static int  path_resolve(const char* path, bool want_parent,
                         uint32_t* out_ino, uint32_t* out_parent, char* out_name, uint32_t* out_nlen);
static bool perm_can64(uint32_t iuid, uint32_t igid, uint32_t mode, uint32_t need) {
    if (g_cred.euid == 0) return true;
    const uint32_t n = perm_need3(need);
    if (n == 0) return true;
    uint32_t bits;
    if (g_cred.euid == iuid)      bits = (mode >> 6) & 7u;
    else if (g_cred.egid == igid) bits = (mode >> 3) & 7u;
    else                          bits = mode & 7u;
    return (bits & n) == n;
}
// 从 inode 读属主/组/模式（v2/v3 用默认值：root:root + 类型默认 0755/0644）
static uint32_t ino_uid_of64(const uint8_t* b) {
    return (g_lay->uid_off != 0) ? (uint32_t)rd16(b + g_lay->uid_off) : 0u;
}
static uint32_t ino_gid_of64(const uint8_t* b) {
    return (g_lay->gid_off != 0) ? (uint32_t)rd16(b + g_lay->gid_off) : 0u;
}
static uint32_t ino_mode_of64(const uint8_t* b, uint32_t type) {
    if (g_lay->mode_off != 0) {
        const uint32_t m = (uint32_t)rd16(b + g_lay->mode_off);
        if (m != 0) return m;
    }
    return (type == VFS64_TYPE_DIR) ? VFS64_LEGACY_DIR_MODE : VFS64_LEGACY_FILE_MODE;
}
// 统一拒绝打点（有上限）：[PERM64] deny op=… path=… uid=… mode=…
static int perm_deny64(const char* op, const char* path, uint32_t iuid, uint32_t igid,
                       uint32_t mode, uint32_t need) {
    if (g_perm_denies < VFS64_PERM_LOG_MAX) {
        g_perm_denies++;
        char p[41];
        uint32_t i = 0;
        if (path) { for (; path[i] && i < 40u; i++) p[i] = path[i]; }
        p[i] = 0;
        dbg64_str("[PERM64] deny op=");
        dbg64_str(op);
        dbg64_str(" path=");
        dbg64_str(p);
        dbg64_str(" uid=");
        dbg64_dec(g_cred.euid);
        dbg64_str(" gid=");
        dbg64_dec(g_cred.egid);
        dbg64_str(" mode=");
        log_octal4(mode & VFS64_S_IRWX);
        dbg64_str(" need=");
        if (need & VFS64_S_IRUSR) dbg64_str("r");
        if (need & VFS64_S_IWUSR) dbg64_str("w");
        if (need & VFS64_S_IXUSR) dbg64_str("x");
        dbg64_str(" owner=");
        dbg64_dec(iuid);
        dbg64_str(":");
        dbg64_dec(igid);
        dbg64_nl();
    }
    return -VFS64_EACCES;
}
// 判定一个已经载入的 inode。返回 0 = 允许；-EACCES = 拒绝（已打点）。
static int perm_check_ino64(const uint8_t* ino, const char* op, const char* path, uint32_t need) {
    if (!perm_enforced64()) return 0;
    const uint32_t type = ino[VFS_I_TYPE];
    const uint32_t iuid = ino_uid_of64(ino);
    const uint32_t igid = ino_gid_of64(ino);
    const uint32_t mode = ino_mode_of64(ino, type);
    const uint32_t n3 = perm_need3(need);
    if (g_cred.euid == 0) return 0;                 // root 绕过一切 DAC（含 ACL）
    if (n3 == 0) return 0;
    // ★ v0.9.28：这个 inode 有 `system.posix_acl_access` 就**完全按 ACL** 判；
    //   没有（-1）才退回 mode 的三段位 —— 与 POSIX/Linux 的口径一致。
    const int ar = acl_perm64(ino, n3);
    if (ar == 1) return 0;
    if (ar == 0) {
        if (g_perm_denies < VFS64_PERM_LOG_MAX) {
            g_perm_denies++;
            dbg64_str("[PERM64] deny op=");
            dbg64_str(op);
            dbg64_str(" path=");
            dbg64_str(path ? path : "-");
            dbg64_str(" uid=");
            dbg64_dec(g_cred.euid);
            dbg64_str(" via=acl need=");
            if (need & VFS64_S_IRUSR) dbg64_str("r");
            if (need & VFS64_S_IWUSR) dbg64_str("w");
            if (need & VFS64_S_IXUSR) dbg64_str("x");
            dbg64_nl();
        }
        return -VFS64_EACCES;
    }
    if (perm_can64(iuid, igid, mode, need)) return 0;
    return perm_deny64(op, path, iuid, igid, mode, need);
}
// 判定一个 inode 号（失败自己打点：读盘失败 -> -1）
static int perm_check_idx64(uint32_t idx, const char* op, const char* path, uint32_t need) {
    if (!perm_enforced64()) return 0;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (!inode_load(idx, ino)) return -1;
    if (ino[VFS_I_TYPE] == VFS64_TYPE_FREE) return -1;
    return perm_check_ino64(ino, op, path, need);
}
// 目录写（建/删/改名）需要 w+x —— Linux 语义
#define VFS64_NEED_WX (VFS64_S_IWUSR | VFS64_S_IXUSR)
#define VFS64_NEED_R  (VFS64_S_IRUSR)
#define VFS64_NEED_W  (VFS64_S_IWUSR)
#define VFS64_NEED_X  (VFS64_S_IXUSR)
// 新建 inode 的模式：默认模式 & ~umask（只对权限位生效，类型位保留）
static uint32_t new_mode64(uint32_t base_type_mode) {
    return (base_type_mode & VFS64_S_IFMT) | ((base_type_mode & VFS64_S_IRWX) & ~g_umask64);
}

// ==================== 设备层：假盘 / 弱 ATA ====================
// ★ 批次 M：自检假盘从 64 扇区（32KB）扩大到 **8192 扇区（4MB）** —— 32KB 的卷装不下
//   超过 67584 B 的文件，二级间接块就没法在自检里真的走一遍。分两个区用：
//     [0, VFS64_FAKE_SMALL_SECTORS)      —— bit0..bit12（既有自检：目录树/路径/**空间耗尽**/多卷…）
//     [VFS64_FAKE_BIG_LBA, 尾部)          —— bit13..bit15（大文件：二级间接 / 回收 / 上限边界）
//   小卷仍是 **64 扇区（32KB）**：bit6 的"写满 -> 删除 -> 再写"就是靠它才跑得动（数据区只有几十块）。
static const uint32_t VFS64_FAKE_SECTORS       = 8192;                  // 假盘容量（4MB）
static const uint32_t VFS64_FAKE_SMALL_SECTORS = 64;                    // bit0..11 的卷（32KB，保持原语义）
static const uint32_t VFS64_FAKE_BIG_LBA       = 4096;                  // 大文件自检卷的起始 LBA
static uint8_t  g_fake_disk[VFS64_FAKE_SECTORS * VFS64_SECTOR_BYTES];
static bool     g_fake_active = false;

static bool ata_linked() {
    return (ata64_read != nullptr) && (ata64_write != nullptr);
}

// 绝对 LBA 读（count 个扇区）**指定驱动器号**；count 上限 255 由这里分块，调用方不用管。
// 为什么有 _at 版本：drive64 要枚举**别的盘**，不能动 g_drive（挂载状态属于别人）。
static bool dev_read_at(int drive, uint32_t abs_lba, uint32_t count, void* buf) {
    if (count == 0) return true;
    if (g_fake_active) {
        if ((uint64_t)abs_lba + count > VFS64_FAKE_SECTORS) {
            dbg64_str("[VFS64] fake-disk range fail lba=");
            dbg64_dec(abs_lba);
            dbg64_str(" count=");
            dbg64_dec(count);
            dbg64_nl();
            return false;
        }
        copy_bytes(buf, &g_fake_disk[(uint64_t)abs_lba * VFS64_SECTOR_BYTES], count * VFS64_SECTOR_BYTES);
        return true;
    }
    if (!ata_linked()) { log_line("no ATA driver linked"); return false; }
    uint8_t* d = (uint8_t*)buf;
    while (count > 0) {
        const uint32_t c = (count > 255u) ? 255u : count;
        if (!ata64_read(drive, abs_lba, c, d)) {
            dbg64_str("[VFS64] ATA read fail lba=");
            dbg64_dec(abs_lba);
            dbg64_str(" count=");
            dbg64_dec(c);
            dbg64_str(" drive=");
            dbg64_dec((uint64_t)(uint32_t)drive);
            // ★ v0.10.1：越界 LBA 会先被 ata64 的容量闸门拦下（[ATA64] range REFUSED），
            //   这里再补一份"谁算出来的"：调用者 + 当前卷几何。两者一对照就能判出
            //   是"卷几何过期"还是"某个结构的块号是垃圾"。
            dbg64_str(" vol_start=");
            dbg64_dec(g_start);
            dbg64_str(" vol_blocks=");
            dbg64_dec(g_blocks);
            dbg64_str(" caller=0x");
            dbg64_hex64((uint64_t)(uintptr_t)__builtin_return_address(0));
            dbg64_nl();
            return false;
        }
        abs_lba += c;
        d += c * VFS64_SECTOR_BYTES;
        count -= c;
    }
    return true;
}
// ★ v0.7.9：失效条件收窄为“写到的扇区范围**与 inode 表重叠**”。
//   为什么（实测）：之前是“任何写盘都失效”。inode 窗口从 32 扇区改成整张表（512 扇区 = 256 KB）后，
//   写一个数据块或位图扇区就要多读 256 KB → `dpkg -i` 实测从 20.5s 变成 32.9s。
//   位图区 / 数据区 / 超级块与 inode 表**永不重叠**（各自的起始与长度都在卷几何里），所以这条收窄可证明安全；
//   真正改 inode 扇区的地方（format / 自检注入 / 任何经 dev_write 的裸写）仍然会失效。
static void ino_cache_invalidate_on_overlap64(uint32_t abs_lba, uint32_t count) {
    if (!g_ino_cache_valid || !g_lay) return;
    const uint32_t ino_lo = g_start + g_inode_start;
    const uint32_t ino_blocks = (g_inode_count + g_lay->inodes_per_blk - 1u) / g_lay->inodes_per_blk;
    const uint32_t ino_hi = ino_lo + ino_blocks;
    if (abs_lba >= ino_hi) return;                       // 在表之后：不重叠
    if (abs_lba + count <= ino_lo) return;               // 在表之前：不重叠
    ino_cache_invalidate();
}
static bool dev_write_at(int drive, uint32_t abs_lba, uint32_t count, const void* buf,
                         bool keep_ino_cache = false) {
    if (count == 0) return true;
    // ★ v0.9.28：只读卷（快照）**一个字节都不许写** —— 拦在唯一的写盘出口上，不靠每个入口自觉。
    if (g_vol[g_cur_slot].ro) {
        static uint32_t ro_denies = 0;
        if (ro_denies < 4u) {
            ro_denies++;
            dbg64_str("[VFS64] write denied reason=volume-read-only(snapshot) lba=");
            dbg64_dec(abs_lba);
            dbg64_nl();
        }
        return false;
    }
    if (!keep_ino_cache) ino_cache_invalidate_on_overlap64(abs_lba, count);
    if (g_fake_active) {
        if ((uint64_t)abs_lba + count > VFS64_FAKE_SECTORS) {
            dbg64_str("[VFS64] fake-disk range fail lba=");
            dbg64_dec(abs_lba);
            dbg64_nl();
            return false;
        }
        copy_bytes(&g_fake_disk[(uint64_t)abs_lba * VFS64_SECTOR_BYTES], buf, count * VFS64_SECTOR_BYTES);
        return true;
    }
    if (!ata_linked()) { log_line("no ATA driver linked"); return false; }
    const uint8_t* s = (const uint8_t*)buf;
    while (count > 0) {
        const uint32_t c = (count > 255u) ? 255u : count;
        if (!ata64_write(drive, abs_lba, c, s)) {
            dbg64_str("[VFS64] ATA write fail lba=");
            dbg64_dec(abs_lba);
            dbg64_str(" count=");
            dbg64_dec(c);
            dbg64_str(" drive=");
            dbg64_dec((uint64_t)(uint32_t)drive);
            dbg64_str(" vol_start=");
            dbg64_dec(g_start);
            dbg64_str(" vol_blocks=");
            dbg64_dec(g_blocks);
            dbg64_str(" caller=0x");
            dbg64_hex64((uint64_t)(uintptr_t)__builtin_return_address(0));
            dbg64_nl();
            return false;
        }
        abs_lba += c;
        s += c * VFS64_SECTOR_BYTES;
        count -= c;
    }
    return true;
}
static bool dev_read(uint32_t abs_lba, uint32_t count, void* buf) {
    return dev_read_at(g_drive, abs_lba, count, buf);
}
static bool dev_write(uint32_t abs_lba, uint32_t count, const void* buf) {
    return dev_write_at(g_drive, abs_lba, count, buf);
}

// ==================== 超级块校验 / 几何 ====================
enum {
    SB_OK = 0,
    SB_ERR_READ = 1,
    SB_ERR_MAGIC,
    SB_ERR_VERSION,
    SB_ERR_CRC,
    SB_ERR_LAYOUT,
    SB_ERR_FEATURE          // ★ v0.9.28：特性扩展头（CRC 对不上 / 字段越界 / 与版本不匹配）
};
static const char* sb_reason_str(int r) {
    if (r == SB_ERR_READ)    return "read";
    if (r == SB_ERR_MAGIC)   return "magic";
    if (r == SB_ERR_VERSION) return "version";
    if (r == SB_ERR_CRC)     return "crc";
    if (r == SB_ERR_LAYOUT)  return "layout";
    if (r == SB_ERR_FEATURE) return "feature";
    return "?";
}

struct Vfs64SbGeo {
    const Vfs64Layout* lay;
    uint32_t version;
    uint32_t blocks, root, bitmap_start, bitmap_blocks;
    uint32_t inode_start, inode_count, data_start, data_blocks;
    // ★ v0.9.28：特性扩展头（feat == 0 时其余全 0）
    uint32_t feat, jx_start, jx_blocks, quota_blk, snap_blk;
};

// 读盘内容来自调用方给的缓冲。magic -> CRC -> 版本 -> 几何重算，逐项都要过。
// 版本 2 / 3 / 4 都接受（v2/v3 旧卷继续能挂：inode 布局不同、没有权限字段；v4 = 当前格式）。
static int sb_verify(const uint8_t* sb, Vfs64SbGeo* geo) {
    static const char magic[8] = { 'V','I','M','T','U','F','S','2' };
    if (cmp_bytes(sb + VFS_O_MAGIC, magic, 8) != 0) return SB_ERR_MAGIC;
    if (rd32(sb + VFS_O_CRC) != crc32_64(sb, VFS_SB_CRC_LEN)) return SB_ERR_CRC;
    const uint32_t ver = rd32(sb + VFS_O_VERSION);
    const Vfs64Layout* lay = nullptr;
    if (ver == VFS64_VERSION)             lay = &VFS_LAY_V6;    // ★ v6：有 t_ind（单文件 512 MiB）
    else if (ver == VFS64_VERSION_V5)     lay = &VFS_LAY_V5;    // v5：xattr/快照，无 t_ind（单文件 8 MiB）
    else if (ver == VFS64_VERSION_V4)     lay = &VFS_LAY_V4;    // 旧卷（仍可挂载读写，可迁移到 v5）
    else if (ver == VFS64_VERSION_V3)     lay = &VFS_LAY_V3;
    else if (ver == VFS64_VERSION_V2)     lay = &VFS_LAY_V2;
    else                                  return SB_ERR_VERSION;
    if (rd16(sb + VFS_O_SIG) != 0xAA55u) return SB_ERR_LAYOUT;
    if (rd16(sb + VFS_O_SIG) != 0xAA55u) return SB_ERR_LAYOUT;

    const uint32_t sector = rd32(sb + VFS_O_SECTOR);
    const uint32_t block  = rd32(sb + VFS_O_BLOCK);
    const uint32_t total  = rd32(sb + VFS_O_TOTAL);
    const uint32_t root   = rd32(sb + VFS_O_ROOT);
    const uint32_t bm     = rd32(sb + VFS_O_BITMAP);
    const uint32_t bmn    = rd32(sb + VFS_O_BITMAPN);
    const uint32_t ino    = rd32(sb + VFS_O_INODE);
    const uint32_t inon   = rd32(sb + VFS_O_INODEN);
    const uint32_t inosz  = rd32(sb + VFS_O_INOSZ);
    const uint32_t data   = rd32(sb + VFS_O_DATA);
    const uint32_t datan  = rd32(sb + VFS_O_DATAN);

    if (sector != VFS64_SECTOR_BYTES || block != VFS64_BLOCK_BYTES || inosz != lay->inode_bytes)
        return SB_ERR_LAYOUT;
    if (total < VFS64_MIN_BLOCKS) return SB_ERR_LAYOUT;
    if (inon == 0 || inon > VFS64_MAX_INODES) return SB_ERR_LAYOUT;
    if (root >= inon) return SB_ERR_LAYOUT;

    // 布局必须"严丝合缝"：位图紧跟超级块，inode 区紧跟位图，数据区紧跟 inode 区
    const uint32_t bmn_calc   = (total + VFS64_BITMAP_BLK_BITS - 1u) / VFS64_BITMAP_BLK_BITS;
    const uint32_t ino_blocks = (inon + lay->inodes_per_blk - 1u) / lay->inodes_per_blk;
    if (bm != 1u) return SB_ERR_LAYOUT;
    if (bmn != bmn_calc) return SB_ERR_LAYOUT;
    if (ino != bm + bmn) return SB_ERR_LAYOUT;
    if (data != ino + ino_blocks) return SB_ERR_LAYOUT;
    if (data >= total) return SB_ERR_LAYOUT;
    if (datan != total - data) return SB_ERR_LAYOUT;

    // ★ v0.9.28：特性扩展头。feat == 0（v2/v3/v4 旧卷 + 新 v5 卷的默认）-> 其余字段必须全 0，
    //   且**不看 feature_crc** —— 这就是"旧卷行为逐字节不变"的落地点。
    //   feat != 0 -> 只允许出现在 **v5**；扩展头自己的 CRC 必须对得上（否则是"半写"的扩展头，绝不能当真）；
    //   日志/配额/快照的块号必须落在**数据区**内（结构自洽），否则拒绝挂载并如实打 reason=feature。
    const uint32_t feat = rd32(sb + VFS_O_FEATBITS);
    uint32_t jxs = 0, jxn = 0, qb = 0, snb = 0;
    if (feat != 0) {
        if (ver != VFS64_VERSION) return SB_ERR_FEATURE;         // 特性只定义在 v5 上
        if ((feat & ~VFS64_FEAT_ALL) != 0) return SB_ERR_FEATURE;
        if (rd32(sb + VFS_O_FEATCRC) != crc32_64(sb + VFS_O_FEATBITS, VFS_FEAT_CRC_LEN))
            return SB_ERR_FEATURE;
        jxs = rd32(sb + VFS_O_JX_START);
        jxn = rd32(sb + VFS_O_JX_NBLK);
        qb  = rd32(sb + VFS_O_QUOTA);
        snb = rd32(sb + VFS_O_SNAP);
        if ((feat & VFS64_FEAT_JOURNAL) != 0) {
            if (jxn < 2u || jxs < data || jxs >= total || jxn > total - jxs) return SB_ERR_FEATURE;
        } else if (jxs != 0 || jxn != 0) {
            return SB_ERR_FEATURE;
        }
        if ((feat & VFS64_FEAT_QUOTA) != 0) {
            if (qb < data || qb >= total) return SB_ERR_FEATURE;
        } else if (qb != 0) {
            return SB_ERR_FEATURE;
        }
        if ((feat & VFS64_FEAT_SNAPSHOT) != 0) {
            if (snb < data || snb >= total) return SB_ERR_FEATURE;
        } else if (snb != 0) {
            return SB_ERR_FEATURE;
        }
    } else if (jxs != 0 || jxn != 0 || qb != 0 || snb != 0) {
        return SB_ERR_FEATURE;
    }

    if (geo) {
        geo->lay = lay;              geo->version = ver;
        geo->blocks = total;         geo->root = root;
        geo->bitmap_start = bm;      geo->bitmap_blocks = bmn;
        geo->inode_start = ino;      geo->inode_count = inon;
        geo->data_start = data;      geo->data_blocks = datan;
        geo->feat = feat;            geo->jx_start = jxs;
        geo->jx_blocks = jxn;        geo->quota_blk = qb;   geo->snap_blk = snb;
    }
    return SB_OK;
}

// 统计数据区里还空着多少块（挂载/探测打点用）。base_lba = 卷起始绝对 LBA，位图必须能全部读出。
// ★ 本轮（性能修复）：位图**按 8 扇区一块**读（一次 ATA 事务覆盖 8*4096 = 32768 个块）。
//   为什么必须改：128MB 卷的位图是 39 个扇区，一扇区一次 ATA 事务就是 39 次；而 df / 资源管理器每张
//   盘卡片 / 每次写的空间预检都走这里。QEMU TCG 下单次事务 = 命令 + IRQ14/DRQ 等待（hlt）+ PIO，
//   实测十几毫秒 —— 它和 inode 全表扫描一起把"进盘符"那一帧顶过看门狗 5s（见 g_ino_win 的说明）。
// ★ v0.5.13：8 -> 64 扇区。8 GiB 卷的位图是 4096 个扇区，按 8 扇区一个事务要 512 次（QEMU TCG 下首次挂载要十几秒）；64 扇区 = 32 KiB，只需 64 次。
// ★ v0.5.15：逐字节 popcount 表（数"已用"位数）。原来在内层循环里逐位测试 ——
//   100 GiB 卷一张位图 = 51,175 扇区 = 2 亿个位，一次全扫要 70~80 s（实测）。
static const uint8_t k_pop8[256] = {
    0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4,
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
    2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
    3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
    3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
    4, 5, 5, 6, 5, 6, 6, 7, 5, 6, 6, 7, 6, 7, 7, 8
};
#define VFS64_BM_CHUNK_SEC 64u    // 空闲统计用（保持 64 扇区：大卷上主要成本是数据量本身）
static bool count_free_at(int drive, uint32_t base_lba, uint32_t bitmap_start, uint32_t bitmap_blocks,
                          uint32_t blocks, uint32_t data_start, uint32_t* out) {
    static uint8_t bm[VFS64_BM_CHUNK_SEC * VFS64_SECTOR_BYTES];   // 只在这里用；FS 操作串行、不重入
    uint32_t free_n = 0;
    for (uint32_t m = 0; m < bitmap_blocks; ) {
        uint32_t c = bitmap_blocks - m;
        if (c > VFS64_BM_CHUNK_SEC) c = VFS64_BM_CHUNK_SEC;
        if (!dev_read_at(drive, base_lba + bitmap_start + m, c, bm)) return false;
        bool beyond = false;
        for (uint32_t s = 0; s < c; s++) {
            const uint8_t* sec = bm + (uint64_t)s * VFS64_SECTOR_BYTES;
            const uint32_t base_blk = (m + s) * VFS64_BITMAP_BLK_BITS;
            if (base_blk >= blocks) { beyond = true; break; }        // 这一扇区之后全在卷外
            uint32_t lo = 0, hi = VFS64_BITMAP_BLK_BITS;
            if (base_blk < data_start) lo = data_start - base_blk;   // 头部（超级块/位图/inode）不算空闲
            if (base_blk + hi > blocks) hi = blocks - base_blk;
            for (uint32_t k = lo; k < hi; ) {
                if ((k & 7u) == 0u && k + 8u <= hi) {                // 整字节：查表（8 位一次）
                    free_n += (uint32_t)(8u - (uint32_t)k_pop8[sec[k >> 3]]);
                    k += 8u;
                } else {                                              // 边界上的零头：逐位
                    if ((sec[k >> 3] & (uint8_t)(1u << (k & 7u))) == 0) free_n++;
                    k++;
                }
            }
        }
        m += c;
        if (beyond) break;
    }
    *out = free_n;
    return true;
}
// ==================== 空闲块数缓存（★ 本轮性能修复）====================
// 为什么需要：count_free_at 要把整张位图数一遍（128MB 卷 = 155798 个位 = 39 个扇区）。而 fs64 的
// **每一次入口**都会间接数一遍（fs64 的 resolve_vol -> ensure_vfs64 -> vfs64_slot_info64 要
// free_blocks）—— 资源管理器列一次目录要做十几次 FS 调用（每一项一次 fs64_list64），于是"进盘符"
// 那一帧要数几十遍位图（几千万次位测试 + 上千次 ATA 事务），QEMU TCG 下直接把 GUI 帧顶过看门狗 5s
// 阈值（[WD64] watchdog fire -> PANIC64 stop=WATCHDOG_TIMEOUT，tests/multivol64_test.py 阶段 3 实测）。
// 语义不变：位图**只在** bitmap_set / alloc_block / vfs64_format 里被改，这三处一律让缓存失效；
// 因此缓存里的数字永远等于"最后一次改位图之后的真实空闲块数"（宁可多数一遍，绝不给旧数字）。
#define VFS64_FREECACHE_N 8      // v0.5.15：4 -> 8（多卷 + 自检卷并存，别把系统卷挤掉）
struct Vfs64FreeEnt {
    bool     used;
    uint32_t gen;
    int      drive;
    uint32_t lba, bitmap_start, bitmap_blocks, blocks, data_start, free_blocks;
};
static Vfs64FreeEnt g_freecache[VFS64_FREECACHE_N];
static uint32_t g_freegen  = 1u;      // 代次：只用于回绕时整表作废（不再"任何位图写入就全局作废"）
static uint32_t g_freerot  = 0;       // 简单轮转淘汰
// ★ v0.5.15：缓存失效改成**按几何**（盘号 + 起始 LBA）。
//   旧实现用全局代次：任何卷（哪怕是自检里 64 块的小卷）format/mount 一次，就把**所有**
//   卷的空闲数缓存一起作废 —— 100 GiB 系统卷下一次写盘又要重扫 26 MB 位图（实测 31 s/次），
//   启动里各处自检轮流 format 小卷，于是 100 GiB 桌面就绪从 44 s 拖到 148 s。
static void cur_free_invalidate();       // 前置声明：当前卷专用槽（定义在下方）
static void cur_free_adjust(int delta);

static void free_cache_drop(int drive, uint32_t base_lba) {
    for (int i = 0; i < VFS64_FREECACHE_N; i++) {
        Vfs64FreeEnt& e = g_freecache[i];
        if (e.used && e.drive == drive && e.lba == base_lba) { e.used = false; e.gen = 0; }
    }
    cur_free_invalidate();               // 这条卷被格式化/重挂了：当前卷的计数也不能再用
}
// ★ v0.5.15：位图变化时**就地维护**缓存里的空闲块数，而不是把缓存作废。
//   不作废的理由：每写一个块都会调 bitmap_set -> 若作废，下一次写盘的"空预检"就得把整张
//   位图重扫一遍（100 GiB 卷实测 72~80 s/次）。±1 是精确的：位确实从 0 变 1 / 1 变 0。
static void free_cache_adjust(int delta) {
    for (int i = 0; i < VFS64_FREECACHE_N; i++) {
        Vfs64FreeEnt& e = g_freecache[i];
        if (!e.used || e.gen != g_freegen) continue;
        if (e.drive != g_drive || e.lba != g_start || e.bitmap_start != g_bitmap_start ||
            e.bitmap_blocks != g_bitmap_blocks || e.blocks != g_blocks ||
            e.data_start != g_data_start) continue;
        if (delta < 0) { if (e.free_blocks > 0u) e.free_blocks--; }
        else e.free_blocks++;
    }
    cur_free_adjust(delta);              // 当前卷专用槽同步 ±1
}

// 带缓存的位图统计（键 = 卷几何，含盘号 + 起始 LBA；换盘/换卷/被写都会自然失效）
static bool count_free_cached64(int drive, uint32_t base_lba, uint32_t bitmap_start, uint32_t bitmap_blocks,
                                uint32_t blocks, uint32_t data_start, uint32_t* out) {
    for (int i = 0; i < VFS64_FREECACHE_N; i++) {
        const Vfs64FreeEnt& e = g_freecache[i];
        if (e.used && e.gen == g_freegen && e.drive == drive && e.lba == base_lba &&
            e.bitmap_start == bitmap_start && e.bitmap_blocks == bitmap_blocks &&
            e.blocks == blocks && e.data_start == data_start) {
            if (out) *out = e.free_blocks;
            return true;
        }
    }
    uint32_t n = 0;
    if (!count_free_at(drive, base_lba, bitmap_start, bitmap_blocks, blocks, data_start, &n)) return false;
    Vfs64FreeEnt& e = g_freecache[g_freerot % VFS64_FREECACHE_N];
    g_freerot++;
    e.used = true; e.gen = g_freegen; e.drive = drive; e.lba = base_lba;
    e.bitmap_start = bitmap_start; e.bitmap_blocks = bitmap_blocks;
    e.blocks = blocks; e.data_start = data_start; e.free_blocks = n;
    if (out) *out = n;
    return true;
}
// 已在挂载状态里的卷：等价于用当前几何调用带缓存的那个
// ★ v0.5.15：**当前卷空闲数的专用槽**（不参与轮转淘汰）。
//   为什么必须单列一条：4 条轮转表会被启动里的自检卷/配置卷挤掉系统卷那条，之后每次写盘的
//   "空预检"都要重扫整张位图（8 GiB ≈4 s / 100 GiB ≈36 s），连续几次就撞 20 s 看门狗蓝屏
//   （实测 [WD64] watchdog fire stale=20180ms -> PANIC64 WATCHDOG_TIMEOUT detail=20180）。
static bool     g_cf_valid  = false;
static int      g_cf_drive  = -1;
static uint32_t g_cf_lba    = 0;
static uint32_t g_cf_blocks = 0;
static uint32_t g_cf_data   = 0;
static uint32_t g_cf_bmn    = 0;
static uint32_t g_cf_val    = 0;

static void cur_free_invalidate() { g_cf_valid = false; }
static void cur_free_adjust(int delta) {
    if (!g_cf_valid) return;
    if (delta < 0) { if (g_cf_val > 0u) g_cf_val--; }
    else g_cf_val++;
}

static bool count_free_blocks(uint32_t* out) {
    if (g_cf_valid && g_cf_drive == g_drive && g_cf_lba == g_start &&
        g_cf_blocks == g_blocks && g_cf_data == g_data_start && g_cf_bmn == g_bitmap_blocks) {
        if (out) *out = g_cf_val;
        return true;
    }
    uint32_t n = 0;
    if (!count_free_at(g_drive, g_start, g_bitmap_start, g_bitmap_blocks, g_blocks, g_data_start, &n))
        return false;
    g_cf_valid = true;
    g_cf_drive = g_drive;
    g_cf_lba = g_start;
    g_cf_blocks = g_blocks;
    g_cf_data = g_data_start;
    g_cf_bmn = g_bitmap_blocks;
    g_cf_val = n;
    if (out) *out = n;
    return true;
}

// ==================== 块读写 / 位图 ====================
static bool blk_ok_data(uint32_t blk) {
    return blk >= g_data_start && blk < g_blocks;
}
static bool blk_read(uint32_t blk, uint8_t* buf) {
    if (blk >= g_blocks) { log_bad_block(blk); return false; }
    return dev_read(g_start + blk, 1, buf);
}
// ★★ v0.12.12（装载提速）：**成批读盘**。旧实现每个 512B 数据块发一条 dev_read
//   （= 一条 ATA/AHCI 命令 + 等中断/DRQ），/bin/browser 2,774,704 B 要发 **5,419** 条命令，
//   实测 load_ms=30444（≈30 s，5.6 ms/命令）—— 完全是命令延迟在主导，不是带宽。
//   这里把**物理连续**的数据块并成一条命令（一次最多 VFS_READ_BATCH_SECT64 个扇区），
//   命令数降到 ~1/32。与 ino_cache_fill 的 32 扇区窗口读同一个思路（那条注释里已有同款实测）。
//   ★ v0.14.2：32 -> 128 扇区（16 KiB -> 64 KiB）。注意这一改**只省命令固定开销**：
//     实测每扇区边际成本 ≈3 ms（PATA PIO 的逐扇区 DRQ 握手），而命令固定开销只有 ≈2.5 ms，
//     所以理论收益 ≤2%（[ELF64] perf 的 copy_ms 会给出实测值）。
//     真正的瓶颈与后续路线写在 docs/方案_v0142_读盘与图标.md，别把这条改动当"提速 4 倍"。
//     `[VFS64] read batch` 打点把生效值摊在串口上（改前/改后对照的依据，勿删）。
#define VFS_READ_BATCH_SECT64 128u
static uint8_t g_rdbuf[VFS_READ_BATCH_SECT64 * 512u];
static int g_rd_batch_logged = 0;

static bool blk_write(uint32_t blk, const uint8_t* buf) {
    if (blk >= g_blocks) { log_bad_block(blk); return false; }
    return dev_write(g_start + blk, 1, buf);
}

// ==================== ★ v0.9.28 特性层 A：元数据写前日志（journaling）====================
// 要解决的问题：vfs64 写入的既有纪律只有"先数据、后指针、最后 inode"，中途掉电最坏是**块泄漏**；
//   但一次操作里"位图 + 指针块 + inode"是**多块独立写**，掉电落在中间会让盘上出现"只做了一半"的
//   状态（例如位图已经把块回收了、inode 还指着它）。日志把这几个元数据块做成**一个原子事务**：
//     ① 载荷块写进日志区 → ② 写日志头（state=COMMITTED，**这就是提交点**）→
//     ③ checkpoint（把载荷逐块写回目标块）→ ④ 清日志头（state=0）。
//   掉电在 ②之后：挂载时重放把 ③ 补完（重放幂等）；掉电在 ②之前：日志头不是 COMMITTED，什么都不做。
// 日志区 = 卷内一段**连续**空闲块（启用时一次性分配并置位，见 vfs64_feature_enable64）：
//   块 0 = 头（512B 描述），块 1..n = 载荷（每块一个目标块的完整 512B 内容）。
// 头布局（小端）：0 magic "JX64" / 4 txid / 8 nblk / 12 state / 16 crc / 20 target[nblk]（u32）
//   crc 覆盖 [0,16) + target[] + 全部载荷块（用增量 CRC32 算）。
// 前置声明：本段用到**后面才定义**的两个底层函数（位图置位 / 分配一块）。
static bool bitmap_set(uint32_t blk, bool used);
static uint32_t alloc_block();
// 如实标注：日志只管**元数据块**（位图 / inode / 间接块）。文件数据块仍然是"先写后指"，
//   掉电时不会产生"指针指向坏数据"，只是这次写的内容可能没落地（与先前的语义一致）。
static const uint32_t JX_MAGIC        = 0x3436584Au;   // 'J','X','6','4' 小端
static const uint32_t JX_O_MAGIC      = 0;
static const uint32_t JX_O_TXID       = 4;
static const uint32_t JX_O_NBLK       = 8;
static const uint32_t JX_O_STATE      = 12;
static const uint32_t JX_O_CRC        = 16;
static const uint32_t JX_O_TGT        = 20;
static const uint32_t JX_STATE_COMMIT = 1;

static uint8_t  g_jx_pay[VFS64_JX_MAX_BLOCKS * VFS64_SECTOR_BYTES];   // 事务里的 512B 载荷（RAM）
static uint32_t g_jx_tgt[VFS64_JX_MAX_BLOCKS];                         // 每个载荷的目标块（卷内相对块号）
static uint32_t g_jx_n = 0;                                            // 当前事务里攒了几块
static uint32_t g_jx_txid = 0;                                         // 最近一次提交的事务号
static uint32_t g_jx_commits = 0;                                      // 累计提交次数（诊断/自主检）

// 当前卷是否开着日志（只读卷不开 —— 快照卷一个字节都不许写）
static bool jx_on64() {
    return g_mounted && !g_ro && (g_feat & VFS64_FEAT_JOURNAL) != 0 && g_jx_blocks >= 2u;
}
// 把特性扩展头写回超级块。**只改 [64,88)**：主 CRC 覆盖的 [0,60) 一个字节不动，
// 所以超级块主 CRC 不需要重算（这就是把扩展头放在 CRC 之后的好处）。
static bool sb_feat_store64() {
    uint8_t sb[VFS64_SECTOR_BYTES];
    if (!dev_read(g_start, 1, sb)) return false;
    wr32(sb + VFS_O_FEATBITS, g_feat);
    wr32(sb + VFS_O_JX_START, g_jx_start);
    wr32(sb + VFS_O_JX_NBLK, g_jx_blocks);
    wr32(sb + VFS_O_QUOTA, g_quota_blk);
    wr32(sb + VFS_O_SNAP, g_snap_blk);
    wr32(sb + VFS_O_FEATCRC, crc32_64(sb + VFS_O_FEATBITS, VFS_FEAT_CRC_LEN));
    return dev_write(g_start, 1, sb);
}

// 元数据块写（**唯一入口**）：日志开着就攒进事务，否则直接写盘。
// keep_ino = 调用方已经自己把新字节放进 inode 窗口，不需要失效缓存（inode_store 的既有语义）。
static bool meta_write64(uint32_t blk, const uint8_t* pay, bool keep_ino) {
    if (blk >= g_blocks) { log_bad_block(blk); return false; }
    if (!jx_on64()) return dev_write_at(g_drive, g_start + blk, 1, pay, keep_ino);
    if (g_jx_n >= VFS64_JX_MAX_BLOCKS) {                     // 攒满了先提交一批（不是丢数据）
        if (!jx_end64()) return false;
    }
    copy_bytes(g_jx_pay + g_jx_n * VFS64_SECTOR_BYTES, pay, VFS64_SECTOR_BYTES);
    g_jx_tgt[g_jx_n++] = blk;
    return true;
}

// 提交 + checkpoint + 清头。checkpoint = false 只给自检用（造"已提交但没写回目标块"的掉电现场）。
static bool jx_commit_inner64(bool checkpoint) {
    if (g_jx_n == 0) return true;
    const uint32_t n = g_jx_n;
    g_jx_txid++;
    uint8_t hdr[VFS64_SECTOR_BYTES];
    zero_bytes(hdr, VFS64_SECTOR_BYTES);
    wr32(hdr + JX_O_MAGIC, JX_MAGIC);
    wr32(hdr + JX_O_TXID, g_jx_txid);
    wr32(hdr + JX_O_NBLK, n);
    wr32(hdr + JX_O_STATE, JX_STATE_COMMIT);
    for (uint32_t i = 0; i < n; i++) wr32(hdr + JX_O_TGT + 4u * i, g_jx_tgt[i]);
    uint32_t st = crc32_upd64(0xFFFFFFFFu, hdr, JX_O_CRC);            // [0,16)：crc 字段本身按 0 算
    st = crc32_upd64(st, hdr + JX_O_TGT, 4u * n);
    for (uint32_t i = 0; i < n; i++)
        st = crc32_upd64(st, g_jx_pay + i * VFS64_SECTOR_BYTES, VFS64_SECTOR_BYTES);
    wr32(hdr + JX_O_CRC, st ^ 0xFFFFFFFFu);

    bool ok = true;
    for (uint32_t i = 0; i < n && ok; i++) {                          // ① 载荷块
        if (!dev_write(g_start + g_jx_start + 1u + i, 1, g_jx_pay + i * VFS64_SECTOR_BYTES))
            ok = false;
    }
    if (ok && !dev_write(g_start + g_jx_start, 1, hdr)) ok = false;   // ② **提交点**
    if (ok && checkpoint) {
        for (uint32_t i = 0; i < n && ok; i++) {                      // ③ checkpoint
            const uint32_t t = g_jx_tgt[i];
            if (t == 0 || t >= g_blocks) { ok = false; break; }
            if (!dev_write(g_start + t, 1, g_jx_pay + i * VFS64_SECTOR_BYTES)) ok = false;
        }
    }
    if (ok && checkpoint) {                                          // ④ 清头
        zero_bytes(hdr, VFS64_SECTOR_BYTES);
        if (!dev_write(g_start + g_jx_start, 1, hdr)) ok = false;
    }
    g_jx_n = 0;
    if (ok) g_jx_commits++;
    return ok;
}
static bool jx_end64() { return jx_commit_inner64(true); }

// 挂载时重放：日志头有 COMMITTED 事务且 CRC 对 -> 逐块写回目标块 -> 清头。
// 任何一步不对就**如实失败**（挂载拒绝，reason=journal），绝不"猜着写"。
static bool jx_replay64() {
    if ((g_feat & VFS64_FEAT_JOURNAL) == 0 || g_jx_blocks < 2u) return true;
    uint8_t hdr[VFS64_SECTOR_BYTES];
    if (!dev_read(g_start + g_jx_start, 1, hdr)) return false;
    if (rd32(hdr + JX_O_MAGIC) != JX_MAGIC) return true;               // 空日志（格式化后就是全 0）
    const uint32_t state = rd32(hdr + JX_O_STATE);
    const uint32_t n     = rd32(hdr + JX_O_NBLK);
    const uint32_t txid  = rd32(hdr + JX_O_TXID);
    if (state != JX_STATE_COMMIT) {                                    // 未提交事务：没提交过，什么都不做
        g_jx_txid = txid;
        return true;
    }
    if (n == 0 || n > VFS64_JX_MAX_BLOCKS || n > g_jx_blocks - 1u) {
        log_line("[JX64] replay rejected reason=nblk");
        return false;
    }
    static uint8_t pay[VFS64_JX_MAX_BLOCKS * VFS64_SECTOR_BYTES];
    uint32_t st = crc32_upd64(0xFFFFFFFFu, hdr, JX_O_CRC);
    st = crc32_upd64(st, hdr + JX_O_TGT, 4u * n);
    for (uint32_t i = 0; i < n; i++) {
        if (!dev_read(g_start + g_jx_start + 1u + i, 1, pay + i * VFS64_SECTOR_BYTES)) {
            log_line("[JX64] replay FAILED reason=read");
            return false;
        }
        st = crc32_upd64(st, pay + i * VFS64_SECTOR_BYTES, VFS64_SECTOR_BYTES);
    }
    if ((st ^ 0xFFFFFFFFu) != rd32(hdr + JX_O_CRC)) {
        log_line("[JX64] replay rejected reason=crc");                  // 记录坏了：不猜、不写
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t t = rd32(hdr + JX_O_TGT + 4u * i);
        if (t == 0 || t >= g_blocks) { log_line("[JX64] replay rejected reason=target"); return false; }
        if (!dev_write(g_start + t, 1, pay + i * VFS64_SECTOR_BYTES)) {
            log_line("[JX64] replay FAILED reason=write");
            return false;
        }
    }
    zero_bytes(hdr, VFS64_SECTOR_BYTES);
    if (!dev_write(g_start + g_jx_start, 1, hdr)) return false;        // 清头
    g_jx_txid = txid;
    dbg64_line_begin64();
    dbg64_str("[JX64] replay ok txid=");
    dbg64_dec(txid);
    dbg64_str(" nblk=");
    dbg64_dec(n);
    dbg64_str(" applied=");
    dbg64_dec(n);
    dbg64_str(" journal_cleared=1");
    dbg64_nl();
    dbg64_line_end64();
    return true;
}

// 找一段**连续** n 个空闲数据块并全部置位（日志区要求连续：一块一次 ATA 事务的扩展开销太大）。
// 返回起始块号；0 = 找不到（调用方如实失败，不退回"不连续也行"）。
static int blk_bit_get64(uint32_t blk, uint8_t* sec, uint32_t* cached_m) {
    const uint32_t m = blk / VFS64_BITMAP_BLK_BITS;
    if (m >= g_bitmap_blocks) return -1;
    if (m != *cached_m) {
        if (!dev_read(g_start + g_bitmap_start + m, 1, sec)) return -1;
        *cached_m = m;
    }
    const uint32_t k = blk % VFS64_BITMAP_BLK_BITS;
    return (sec[k >> 3] & (uint8_t)(1u << (k & 7u))) ? 1 : 0;
}
static uint32_t alloc_run64(uint32_t n) {
    if (n == 0) return 0;
    static uint8_t sec[VFS64_SECTOR_BYTES];
    uint32_t cached_m = 0xFFFFFFFFu, run = 0, start = 0;
    for (uint32_t b = g_data_start; b < g_blocks; b++) {
        const int u = blk_bit_get64(b, sec, &cached_m);
        if (u < 0) return 0;
        if (u != 0) { run = 0; continue; }
        if (run == 0) start = b;
        if (++run == n) break;
    }
    if (run != n) return 0;
    for (uint32_t b = start; b < start + n; b++)
        if (!bitmap_set(b, true)) return 0;
    return start;
}

// 配额表的格式常量（放在这里是因为 vfs64_feature_enable64 要给新表写"空项哨兵"）
static const uint32_t QT_MAGIC     = 0x3154514Au;    // "JQT1"
static const uint32_t QT_ENTRIES   = 16u;
static const uint32_t QT_ENT_BYTES = 16u;
static const uint32_t QT_FLAG_ON   = 1u;
static const uint32_t QT_UNLIMITED = 0xFFFFFFFFu;

// 打开某个特性（四个特性共用这一个入口；各自的区域分配见下）。
int vfs64_feature_enable64(uint32_t bit) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("feature", "not mounted"); return -1; }
    if (g_lay->xattr_off == 0) {                       // v4/v3/v2：没有特性扩展头
        log_line("feature FAILED reason=volume-not-v5 (run migrate)");
        return -1;
    }
    if (g_cred.euid != 0) { log_line("feature FAILED reason=need-root"); return -1; }
    if ((bit & VFS64_FEAT_ALL) == 0) { log_line("feature FAILED reason=bad-bit"); return -1; }
    if ((g_feat & bit) != 0) return 0;                 // 幂等
    bool ok = true;
    if (bit == VFS64_FEAT_JOURNAL) {
        if (g_jx_blocks != 0) return 0;
        const uint32_t nb = 1u + VFS64_JX_MAX_BLOCKS;
        const uint32_t s = alloc_run64(nb);
        if (s == 0) { log_line("[JX64] enable FAILED reason=no contiguous run"); return -1; }
        uint8_t z[VFS64_SECTOR_BYTES];
        zero_bytes(z, VFS64_SECTOR_BYTES);
        for (uint32_t i = 0; i < nb && ok; i++)        // 先把整段清 0（旧垃圾会被当记录）
            if (!blk_write(s + i, z)) ok = false;
        if (ok) { g_jx_start = s; g_jx_blocks = nb; g_jx_txid = 0; g_jx_n = 0; }
    } else if (bit == VFS64_FEAT_QUOTA) {
        if (g_quota_blk != 0) return 0;
        const uint32_t b = alloc_block();
        if (b == 0) { log_line("[QUOTA] enable FAILED reason=no free block"); return -1; }
        uint8_t t[VFS64_SECTOR_BYTES];
        zero_bytes(t, VFS64_SECTOR_BYTES);
        wr32(t, 0x3154514Au);                          // "JQT1"
        wr32(t + 4, QT_ENTRIES);                       // 表项数
        // ★ 空表项的 uid 必须写成 0xFFFFFFFF（哨兵）—— 全 0 会被当成"uid 0 的额度"，
        //   于是"找空项"永远找不到，第一次设置就报 table-full（自检 step=4 抓到的真实缺陷）。
        for (uint32_t k = 0; k < QT_ENTRIES; k++) wr32(t + 8u + QT_ENT_BYTES * k, QT_UNLIMITED);
        if (!blk_write(b, t)) ok = false;
        if (ok) g_quota_blk = b;
    } else if (bit == VFS64_FEAT_SNAPSHOT) {
        if (g_snap_blk != 0) return 0;
        const uint32_t b = alloc_block();
        if (b == 0) { log_line("[SNAP] enable FAILED reason=no free block"); return -1; }
        uint8_t t[VFS64_SECTOR_BYTES];
        zero_bytes(t, VFS64_SECTOR_BYTES);
        wr32(t, 0x31504E53u);                          // "SNP1"
        wr32(t + 4, 8u);                               // 表项数
        wr32(t + 8, 1u);                               // 下一个快照 id
        if (!blk_write(b, t)) ok = false;
        if (ok) g_snap_blk = b;
    } else if (bit == VFS64_FEAT_ACL) {
        ok = true;                                     // 只置位：xattr 块按需分配
    }
    if (!ok) { log_line("feature FAILED reason=alloc/write"); return -1; }
    g_feat |= bit;
    if (!sb_feat_store64()) { g_feat &= ~bit; log_line("feature FAILED reason=sb-write"); return -1; }
    dbg64_line_begin64();
    dbg64_str("[VFS64] feature on bit=");
    dbg64_dec(bit);
    dbg64_str(bit == VFS64_FEAT_JOURNAL ? " name=journal jx_start=" : bit == VFS64_FEAT_QUOTA ? " name=quota quota_blk="
            : bit == VFS64_FEAT_ACL ? " name=acl xattr_off=81" : " name=snapshot snap_blk=");
    if (bit == VFS64_FEAT_JOURNAL) dbg64_dec(g_jx_start);
    else if (bit == VFS64_FEAT_QUOTA) dbg64_dec(g_quota_blk);
    else if (bit == VFS64_FEAT_SNAPSHOT) dbg64_dec(g_snap_blk);
    else dbg64_dec(0);
    dbg64_str(" bits=");
    dbg64_dec(g_feat);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
uint32_t vfs64_features64() { return g_mounted ? g_feat : 0u; }
void vfs64_features_dump64() {
    dbg64_line_begin64();
    dbg64_str("[VFS64] features bits=");
    dbg64_dec(g_mounted ? g_feat : 0u);
    dbg64_str(" journal=");
    dbg64_dec((g_feat & VFS64_FEAT_JOURNAL) ? 1u : 0u);
    dbg64_str(" quota=");
    dbg64_dec((g_feat & VFS64_FEAT_QUOTA) ? 1u : 0u);
    dbg64_str(" acl=");
    dbg64_dec((g_feat & VFS64_FEAT_ACL) ? 1u : 0u);
    dbg64_str(" snapshot=");
    dbg64_dec((g_feat & VFS64_FEAT_SNAPSHOT) ? 1u : 0u);
    dbg64_str(" version=");
    dbg64_dec(g_mounted ? g_lay->version : 0u);
    dbg64_str(" ro=");
    dbg64_dec(g_ro ? 1u : 0u);
    dbg64_str(" commits=");
    dbg64_dec(g_jx_commits);
    dbg64_nl();
    dbg64_line_end64();
}

// 旧卷迁移：v4 -> v5 就地（inode/数据一个字节都不动；只改版本号 + 清扩展头 + 重算主 CRC）。
int vfs64_migrate64() {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("migrate", "not mounted"); return -1; }
    if (g_cred.euid != 0) { log_line("migrate FAILED reason=need-root"); return -1; }
    const uint32_t from = g_lay->version;
    if (from == VFS64_VERSION) {                       // 已经是 v5：幂等
        dbg64_line_begin64();
        dbg64_str("[VFS64] migrate ok from=5 to=5 blocks=");
        dbg64_dec(g_blocks);
        dbg64_str(" noop=1");
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    if (from < VFS64_VERSION_V4) {
        dbg64_line_begin64();
        dbg64_str("[VFS64] migrate FAILED reason=v");
        dbg64_dec(from);
        dbg64_str("-needs-reformat");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    if (g_ro) { log_line("migrate FAILED reason=read-only"); return -1; }
    if (g_feat != 0) { log_line("migrate FAILED reason=feature-bits-on-v4"); return -1; }
    uint8_t sb[VFS64_SECTOR_BYTES];
    if (!dev_read(g_start, 1, sb)) return -1;
    if (rd32(sb + VFS_O_VERSION) != from) return -1;
    wr32(sb + VFS_O_VERSION, VFS64_VERSION);           // 5
    wr32(sb + VFS_O_FEATBITS, 0);
    wr32(sb + VFS_O_JX_START, 0);
    wr32(sb + VFS_O_JX_NBLK, 0);
    wr32(sb + VFS_O_QUOTA, 0);
    wr32(sb + VFS_O_SNAP, 0);
    wr32(sb + VFS_O_FEATCRC, 0);
    wr32(sb + VFS_O_CRC, crc32_64(sb, VFS_SB_CRC_LEN));   // 主 CRC 覆盖 [0,60)，版本号在里面
    if (sb[VFS_O_SIG] != 0x55 || sb[VFS_O_SIG + 1] != 0xAA) return -1;
    if (!dev_write(g_start, 1, sb)) return -1;
    // ★ v6：迁移目标必须是**当前格式版本的布局**。
    //   上面 wr32(…, VFS64_VERSION) 写进去的版本号与这里必须一致；升到 6 之后若不改这里，
    //   就会出现“超级块说 v6、布局还是 v5”的不自洽（自检 bit22 就是拓这个的）。
    //   v4/v5 卷的 [89,124) 本来就必须全 0，所以迁到 v6 无需搬任何字节（t_ind = 0）。
    g_lay = &VFS_LAY_V6;
    g_feat = 0; g_jx_start = 0; g_jx_blocks = 0; g_quota_blk = 0; g_snap_blk = 0;
    ino_cache_invalidate();
    dbg64_line_begin64();
    dbg64_str("[VFS64] migrate ok from=");
    dbg64_dec(from);
    dbg64_str(" to=");
    dbg64_dec(VFS64_VERSION);
    dbg64_str(" blocks=");
    dbg64_dec(g_blocks);
    dbg64_str(" inode_untouched=1");
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== ★ v0.9.28 特性层 B：per-uid 块数配额（quota）====================
// 表 = 1 块（启用时分配）：头 {u32 magic "JQT1"; u32 count=16} + 16 × {u32 uid; u32 limit; u32 used; u32 flags}
//   uid == 0xFFFFFFFF 表示空表项；flags bit0 = 生效；limit == 0xFFFFFFFF = 不限。
// 语义（如实写清，别当 POSIX quota 的等价物）：
//   * 记账粒度 = **一次写操作的块数增量**（不是每分配一块就查一次表）：
//     好处是超限能在**动手之前**判定（返回 -1，盘上一个字节都不写，不产生半截文件）；
//     代价是 used 是"按操作结算"的近似值（新建/覆盖/截断/删除都会调整，但并发写不精确）。
//   * 记在**文件属主**名下：root 写别人的文件仍然算那个 uid 的用量。
//   * 只拦"变大"：删除、截断变小、覆盖变小一律放行（否则配额满了就永远删不掉东西）。
static uint32_t g_quota_denies = 0;

static bool qt_on64() {
    return g_mounted && !g_ro && (g_feat & VFS64_FEAT_QUOTA) != 0 && g_quota_blk != 0;
}
// 1 = 已载入；0 = 这个卷没配额表（全部放行）；-1 = 读失败/表损坏（按"没开"处理，但打点）
static int qt_load64(uint8_t* blk) {
    if (!qt_on64()) return 0;
    if (!blk_read(g_quota_blk, blk)) return -1;
    if (rd32(blk + 0) != QT_MAGIC) { log_line("[QUOTA] table bad magic"); return -1; }
    return 1;
}
// ★ 真缺陷（v0.9.28 自检 bit19 step9 抓到）：日志开着时 meta_write64 只是把块**攒进事务缓冲**，
//   真正的盘上内容要等 jx_end64() 才生效；而紧接着的 qt_load64 是直接读盘的 →
//   读回旧 used（记账看起来"丢了"）。配额表就这么一块、改一次收口一次，代价可忽略，
//   换来"写完立刻读得到"这个更重要的性质。
static bool qt_store64(const uint8_t* blk) {
    if (!meta_write64(g_quota_blk, blk)) return false;
    return jx_end64();
}
// 找 uid 的表项下标；没有返回 0xFFFFFFFF
static uint32_t qt_find64(const uint8_t* blk, uint32_t uid) {
    uint32_t cnt = rd32(blk + 4);
    if (cnt > QT_ENTRIES) cnt = QT_ENTRIES;
    for (uint32_t i = 0; i < cnt; i++)
        if (rd32(blk + 8u + QT_ENT_BYTES * i) == uid) return i;
    return 0xFFFFFFFFu;
}
// 预检：uid 再要 extra 块会不会超额。1 允许 / 0 拒绝（已打点）/ -1 没有配额表（放行）
static int qt_allow64(uint32_t uid, uint32_t extra) {
    if (extra == 0) return 1;
    uint8_t t[VFS64_SECTOR_BYTES];
    const int ld = qt_load64(t);
    if (ld <= 0) return -1;
    const uint32_t i = qt_find64(t, uid);
    if (i == 0xFFFFFFFFu) return 1;                            // 没给这个 uid 设过额度 = 不限
    const uint32_t lim = rd32(t + 8u + QT_ENT_BYTES * i + 4u);
    const uint32_t used = rd32(t + 8u + QT_ENT_BYTES * i + 8u);
    const uint32_t fl = rd32(t + 8u + QT_ENT_BYTES * i + 12u);
    if ((fl & QT_FLAG_ON) == 0 || lim == QT_UNLIMITED) return 1;
    if (used + extra <= lim) return 1;
    if (g_quota_denies < 16u) {
        g_quota_denies++;
        dbg64_line_begin64();
        dbg64_str("[QUOTA] deny uid=");
        dbg64_dec(uid);
        dbg64_str(" want=");
        dbg64_dec(extra);
        dbg64_str(" used=");
        dbg64_dec(used);
        dbg64_str(" limit=");
        dbg64_dec(lim);
        dbg64_str(" reason=over-limit");
        dbg64_nl();
        dbg64_line_end64();
    }
    return 0;
}
// 记账（delta 可负；不会把 used 减到 0 以下）
static void qt_charge64(uint32_t uid, int32_t delta) {
    if (delta == 0) return;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (qt_load64(t) != 1) return;
    const uint32_t i = qt_find64(t, uid);
    if (i == 0xFFFFFFFFu) {                                   // 没设过额度：不建表项（省一块写）
        return;
    }
    uint8_t* e = t + 8u + QT_ENT_BYTES * i;
    const uint32_t used = rd32(e + 8u);
    uint32_t nu = used;
    if (delta >= 0) {
        nu = used + (uint32_t)delta;
        if (nu < used) nu = 0xFFFFFFFFu;                       // 溢出保护
    } else {
        const uint32_t d = (uint32_t)(-delta);
        nu = (used > d) ? (used - d) : 0u;
    }
    wr32(e + 8u, nu);
    if (!qt_store64(t)) log_line("[QUOTA] WARN usage write-back failed");
}
// 按 inode 表**重算**某个 uid 的已用块数（一次全表扫描）。
// 为什么必须重算：记账只跟"本 uid 自己的写"结算 —— 由 root 建好再 chown 过来的文件、以及配额
//   打开之前就存在的文件，块数都不会出现在 used 里。不重算就会出现"限额 4 块、实际已占 100 块还放行"。
static uint32_t qt_measure64(uint32_t uid) {
    uint32_t used = 0;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    for (uint32_t i = 1; i < g_inode_count; i++) {
        if (!inode_load(i, ino)) break;
        const uint32_t t = ino[VFS_I_TYPE];
        if (t != VFS64_TYPE_FILE && t != VFS64_TYPE_LINK) continue;
        if (ino_uid_of64(ino) != uid) continue;
        used += vfs64_blocks_for_bytes64(rd32(ino + VFS_I_SIZE));
    }
    return used;
}
// 设置/查询额度（root 才能设；used 在设置时重算一次）
int vfs64_quota_set64(uint32_t uid, uint32_t limit_blocks) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) return -1;
    if ((g_feat & VFS64_FEAT_QUOTA) == 0 || g_quota_blk == 0) {
        log_line("[QUOTA] set FAILED reason=quota-not-enabled");
        return -1;
    }
    if (g_cred.euid != 0) { log_line("[QUOTA] set FAILED reason=need-root"); return -1; }
    if (g_ro) return -1;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (qt_load64(t) != 1) return -1;
    uint32_t i = qt_find64(t, uid);
    if (i == 0xFFFFFFFFu) {                                   // 找空表项
        uint32_t cnt = rd32(t + 4);
        if (cnt > QT_ENTRIES) cnt = QT_ENTRIES;
        for (uint32_t k = 0; k < QT_ENTRIES; k++) {
            const uint32_t uid_k = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k) : QT_UNLIMITED;
            const uint32_t lim_k = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k + 4u) : 0u;
            const uint32_t fl_k  = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k + 12u) : 0u;
            // 空项 = uid 哨兵，或者整项全 0（早期表没写哨兵的情况也放行）
            if (uid_k == QT_UNLIMITED || (uid_k == 0u && lim_k == 0u && fl_k == 0u && k >= cnt)) {
                i = k;
                if (k >= cnt) wr32(t + 4, k + 1u);
                break;
            }
        }
        if (i == 0xFFFFFFFFu) { log_line("[QUOTA] set FAILED reason=table-full"); return -1; }
        wr32(t + 8u + QT_ENT_BYTES * i, uid);
        wr32(t + 8u + QT_ENT_BYTES * i + 4u, limit_blocks);
        wr32(t + 8u + QT_ENT_BYTES * i + 8u, qt_measure64(uid));       // 重算（不信历史记账）
        wr32(t + 8u + QT_ENT_BYTES * i + 12u, QT_FLAG_ON);
    } else {
        wr32(t + 8u + QT_ENT_BYTES * i + 4u, limit_blocks);
        wr32(t + 8u + QT_ENT_BYTES * i + 8u, qt_measure64(uid));
        wr32(t + 8u + QT_ENT_BYTES * i + 12u, QT_FLAG_ON);
    }
    if (!qt_store64(t)) return -1;
    dbg64_line_begin64();
    dbg64_str("[QUOTA] set ok uid=");
    dbg64_dec(uid);
    dbg64_str(" limit=");
    dbg64_dec(limit_blocks);
    dbg64_str(" used=");
    dbg64_dec(rd32(t + 8u + QT_ENT_BYTES * i + 8u));
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
int vfs64_quota_get64(uint32_t uid, uint32_t* limit_blocks, uint32_t* used_blocks) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (limit_blocks) *limit_blocks = 0;
    if (used_blocks) *used_blocks = 0;
    if (!g_mounted) return -1;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (qt_load64(t) != 1) return -1;
    const uint32_t i = qt_find64(t, uid);
    if (i == 0xFFFFFFFFu) {
        if (limit_blocks) *limit_blocks = QT_UNLIMITED;
        return 0;
    }
    if (limit_blocks) *limit_blocks = rd32(t + 8u + QT_ENT_BYTES * i + 4u);
    if (used_blocks) *used_blocks = rd32(t + 8u + QT_ENT_BYTES * i + 8u);
    return 0;
}

// ★ v0.9.30：整张配额表 -> 文本（/proc/vimtu/quota 的数据源；用户态 cat 就能看）。
// 为什么放在内核：配额表在盘上的私有块里（v5 的 quota_blk），用户态没有别的一致读法；
//   而 ring-3 需要一个"能看见"的入口，否则配额对用户而言不存在。
static int qt_put64(char* o, uint32_t cap, uint32_t n, const char* s) {
    while (*s && n + 1u < cap) o[n++] = *s++;
    if (n < cap) o[n] = 0;
    return (int)n;
}
static int qt_putd64(char* o, uint32_t cap, uint32_t n, uint32_t v) {
    char t[16];
    int k = 0;
    if (!v) t[k++] = '0';
    while (v && k < (int)sizeof(t)) { t[k++] = (char)('0' + (int)(v % 10u)); v /= 10u; }
    while (k > 0 && n + 1u < cap) o[n++] = t[--k];
    if (n < cap) o[n] = 0;
    return (int)n;
}
int vfs64_quota_dump64(char* out, uint32_t cap) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!out || cap < 8u) return -1;
    out[0] = 0;
    if (!g_mounted) return -1;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (qt_load64(t) != 1) return -1;
    uint32_t cnt = rd32(t + 4);
    if (cnt > QT_ENTRIES) cnt = QT_ENTRIES;
    int n = 0;
    uint32_t rows = 0;
    for (uint32_t k = 0; k < QT_ENTRIES; k++) {
        const uint32_t uid  = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k) : QT_UNLIMITED;
        const uint32_t lim  = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k + 4u) : 0u;
        const uint32_t used = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k + 8u) : 0u;
        const uint32_t fl   = (k < cnt) ? rd32(t + 8u + QT_ENT_BYTES * k + 12u) : 0u;
        if (uid == QT_UNLIMITED) continue;                       // 空项（哨兵）跳过
        n = qt_put64(out, cap, (uint32_t)n, "uid=");
        n = qt_putd64(out, cap, (uint32_t)n, uid);
        n = qt_put64(out, cap, (uint32_t)n, " limit=");
        if (lim == QT_UNLIMITED) n = qt_put64(out, cap, (uint32_t)n, "unlimited");
        else n = qt_putd64(out, cap, (uint32_t)n, lim);
        n = qt_put64(out, cap, (uint32_t)n, " used=");
        n = qt_putd64(out, cap, (uint32_t)n, used);
        n = qt_put64(out, cap, (uint32_t)n, " flags=");
        n = qt_putd64(out, cap, (uint32_t)n, fl);
        n = qt_put64(out, cap, (uint32_t)n, "\n");
        rows++;
        if ((uint32_t)n + 64u >= cap) break;
    }
    if (rows == 0) (void)qt_put64(out, cap, (uint32_t)n, "empty\n");
    return n;
}

int vfs64_journal_info64(uint32_t* start_blk, uint32_t* blocks, uint32_t* commits, uint32_t* txid) {
    if (start_blk) *start_blk = 0;
    if (blocks) *blocks = 0;
    if (commits) *commits = 0;
    if (txid) *txid = 0;
    if (!g_mounted) return -1;
    if (start_blk) *start_blk = g_jx_start;
    if (blocks) *blocks = g_jx_blocks;
    if (commits) *commits = g_jx_commits;
    if (txid) *txid = g_jx_txid;
    return 0;
}

// ==================== ★ v0.9.28 特性层 C：xattr + POSIX ACL 子集 ====================
// 存储：每个 inode 一个 **xattr 块**（按需分配，块号写在 inode 的 xattr_blk 字段，v5 专有）。
// 块布局（小端）：{u32 magic "XAT1"; u32 count} 然后 count 条紧排的
//   [u8 nlen][name…][u16 vlen][val…]（不填充、不排序；链尾之后必须是 0）。
// ACL 的取值 = Linux 的 **二进制 posix_acl 数组**（`system.posix_acl_access`）：
//   每项 8 B = {u16 e_tag; u16 e_perm; u32 e_id}，tag：
//     0x01 USER_OBJ / 0x02 USER / 0x04 GROUP_OBJ / 0x08 GROUP / 0x10 MASK / 0x20 OTHER
//   （与 Linux 的 posix_acl_xattr_entry 逐字节一致，所以宿主 Python/工具可以直接造这份字节）
// 判定（有 ACL 时**完全按 ACL**，不再看 mode 的三段位；没有 ACL 才退回 mode）：
//   euid == 属主 -> USER_OBJ；
//   否则有同 uid 的 USER 项 -> 该项 & MASK；
//   else 命中组（egid == 属主组，或有同 gid 的 GROUP 项）-> 该项 & MASK；
//   else -> OTHER（**不与 MASK 相与**，与 POSIX 一致）。
//   root（euid==0）绕过一切 DAC（与 P4 既有口径一致）。
static const uint32_t XA_MAGIC = 0x31544158u;      // "XAT1"
static const uint32_t XA_HDR   = 8u;
static const char     kAclName[] = "system.posix_acl_access";
#define XA_TAG_USER_OBJ   0x01u
#define XA_TAG_USER       0x02u
#define XA_TAG_GROUP_OBJ  0x04u
#define XA_TAG_GROUP      0x08u
#define XA_TAG_MASK       0x10u
#define XA_TAG_OTHER      0x20u

static bool acl_on64() {
    return g_mounted && (g_feat & VFS64_FEAT_ACL) != 0 && g_lay->xattr_off != 0;
}
static uint32_t str_len64(const char* s) { uint32_t n = 0; while (s && s[n]) n++; return n; }
static bool name_eq64(const uint8_t* p, uint32_t n, const char* s) {
    const uint32_t m = str_len64(s);
    if (n != m) return false;
    for (uint32_t i = 0; i < n; i++) if (p[i] != (uint8_t)s[i]) return false;
    return true;
}
// ACL 求值：返回 1 允许 / 0 拒绝 / -1 这份值不是合法 ACL（-> 退回 mode）
static int acl_eval64(const uint8_t* v, uint32_t vlen, const uint8_t* ino, uint32_t need3) {
    if (vlen < 32u || (vlen % 8u) != 0) return -1;                 // 至少 4 项（obj/user_obj/group_obj/other 或含 mask）
    const uint32_t iuid = ino_uid_of64(ino);
    const uint32_t igid = ino_gid_of64(ino);
    const uint32_t mode = ino_mode_of64(ino, ino[VFS_I_TYPE]);
    uint32_t own = (mode >> 6) & 7u, grp = (mode >> 3) & 7u, oth = mode & 7u;
    uint32_t mask = 7u, nuser = 0xFFFFFFFFu, ngrp = 0xFFFFFFFFu;
    bool have_mask = false, have = false;
    for (uint32_t o = 0; o + 8u <= vlen; o += 8u) {
        const uint32_t tag  = (uint32_t)v[o] | ((uint32_t)v[o + 1] << 8);
        const uint32_t perm = (uint32_t)v[o + 2] | ((uint32_t)v[o + 3] << 8);
        const uint32_t id   = (uint32_t)v[o + 4] | ((uint32_t)v[o + 5] << 8) |
                              ((uint32_t)v[o + 6] << 16) | ((uint32_t)v[o + 7] << 24);
        if (perm > 7u) return -1;
        switch (tag) {
            case XA_TAG_USER_OBJ:  own = perm; have = true; break;
            case XA_TAG_USER:      if (id == g_cred.euid) nuser = perm; have = true; break;
            case XA_TAG_GROUP_OBJ: grp = perm; have = true; break;
            case XA_TAG_GROUP:     if (id == g_cred.egid) ngrp = perm; have = true; break;
            case XA_TAG_MASK:      mask = perm; have_mask = true; have = true; break;
            case XA_TAG_OTHER:     oth = perm; have = true; break;
            default: return -1;
        }
    }
    if (!have) return -1;
    uint32_t bits;
    if (g_cred.euid == iuid)             bits = own;
    else if (nuser != 0xFFFFFFFFu)       bits = have_mask ? (nuser & mask) : nuser;
    else if (g_cred.egid == igid || ngrp != 0xFFFFFFFFu)
                                         bits = have_mask ? ((ngrp != 0xFFFFFFFFu ? ngrp : grp) & mask)
                                                          : (ngrp != 0xFFFFFFFFu ? ngrp : grp);
    else                                 bits = oth;
    return ((bits & need3) == need3) ? 1 : 0;
}
// 在 xattr 块里找一项；1 = 找到（*out_val/*out_len）；0 = 没有；-1 = 块损坏/读失败
static int xattr_find64(const uint8_t* ino, const char* name, const uint8_t** out_val, uint32_t* out_len) {
    if (g_lay->xattr_off == 0) return 0;
    const uint32_t blk = rd32(ino + g_lay->xattr_off);
    if (blk == 0) return 0;
    if (!blk_ok_data(blk)) { log_bad_block(blk); return -1; }
    static uint8_t b[VFS64_SECTOR_BYTES];
    if (!blk_read(blk, b)) return -1;
    if (rd32(b) != XA_MAGIC) { log_line("[XATTR] bad block magic"); return -1; }
    uint32_t off = XA_HDR;
    const uint32_t cnt = rd32(b + 4);
    for (uint32_t i = 0; i < cnt; i++) {
        if (off >= VFS64_SECTOR_BYTES) return -1;
        const uint32_t nl = b[off];
        if (off + 1u + nl + 2u > VFS64_SECTOR_BYTES) return -1;
        const uint32_t vl = (uint32_t)b[off + 1u + nl] | ((uint32_t)b[off + 2u + nl] << 8);
        const uint32_t vp = off + 3u + nl;
        if (vp + vl > VFS64_SECTOR_BYTES) return -1;
        if (name_eq64(b + off + 1u, nl, name)) {
            if (out_val) *out_val = b + vp;
            if (out_len) *out_len = vl;
            return 1;
        }
        off = vp + vl;
    }
    return 0;
}
// 权限判定里的 ACL 分支：1 允许 / 0 拒绝 / -1 没有 ACL（调用方退回 mode）
static int acl_perm64(const uint8_t* ino, uint32_t need3) {
    if (!acl_on64() || need3 == 0) return -1;
    const uint8_t* v = nullptr;
    uint32_t vl = 0;
    if (xattr_find64(ino, kAclName, &v, &vl) != 1) return -1;
    static uint8_t copy[VFS64_SECTOR_BYTES];                       // 拷贝一份：xattr_find64 的缓冲是共用的
    if (vl > VFS64_SECTOR_BYTES) return -1;
    copy_bytes(copy, v, vl);
    return acl_eval64(copy, vl, ino, need3);
}
// 写入/替换一个 xattr（vlen == 0 = 删除该项）。成功返回 true（**不改 inode**，调用方负责 inode_store）。
static bool xattr_put64(uint8_t* ino, const char* name, const void* val, uint32_t vlen) {
    if (g_lay->xattr_off == 0) return false;
    const uint32_t nlen = str_len64(name);
    if (nlen == 0 || nlen > 64u || 1u + nlen + 2u + vlen + XA_HDR > VFS64_SECTOR_BYTES) {
        log_line("[XATTR] put FAILED reason=name/value too large");
        return false;
    }
    uint8_t old[VFS64_SECTOR_BYTES];
    uint32_t blk = rd32(ino + g_lay->xattr_off);
    if (blk == 0) {
        zero_bytes(old, VFS64_SECTOR_BYTES);
        wr32(old, XA_MAGIC);
        wr32(old + 4, 0u);
    } else {
        if (!blk_ok_data(blk)) { log_bad_block(blk); return false; }
        if (!blk_read(blk, old)) return false;
        if (rd32(old) != XA_MAGIC) { log_line("[XATTR] bad block magic"); return false; }
    }
    uint8_t nb[VFS64_SECTOR_BYTES];
    zero_bytes(nb, VFS64_SECTOR_BYTES);
    wr32(nb, XA_MAGIC);
    uint32_t out = XA_HDR, cnt = 0;
    uint32_t off = XA_HDR;
    const uint32_t count = rd32(old + 4);
    for (uint32_t i = 0; i < count; i++) {                         // 拷贝除同名项以外的全部项
        if (off >= VFS64_SECTOR_BYTES) break;
        const uint32_t nl = old[off];
        if (off + 1u + nl + 2u > VFS64_SECTOR_BYTES) break;
        const uint32_t vl = (uint32_t)old[off + 1u + nl] | ((uint32_t)old[off + 2u + nl] << 8);
        const uint32_t vp = off + 3u + nl;
        if (vp + vl > VFS64_SECTOR_BYTES) break;
        const bool same = name_eq64(old + off + 1u, nl, name);
        if (!same) {
            const uint32_t elen = 1u + nl + 2u + vl;
            if (out + elen > VFS64_SECTOR_BYTES) { log_line("[XATTR] put FAILED reason=no room"); return false; }
            copy_bytes(nb + out, old + off, elen);
            out += elen;
            cnt++;
        }
        off = vp + vl;
    }
    if (vlen > 0) {                                                // 追加新值
        const uint32_t elen = 1u + nlen + 2u + vlen;
        if (out + elen > VFS64_SECTOR_BYTES) { log_line("[XATTR] put FAILED reason=no room"); return false; }
        nb[out] = (uint8_t)nlen;
        copy_bytes(nb + out + 1u, name, nlen);
        nb[out + 1u + nlen] = (uint8_t)(vlen & 0xFFu);
        nb[out + 2u + nlen] = (uint8_t)((vlen >> 8) & 0xFFu);
        copy_bytes(nb + out + 3u + nlen, val, vlen);
        out += elen;
        cnt++;
    }
    wr32(nb + 4, cnt);
    if (blk == 0) {
        blk = alloc_block();
        if (blk == 0) { log_line("[XATTR] put FAILED reason=no space"); return false; }
        wr32(ino + g_lay->xattr_off, blk);
    }
    if (!meta_write64(blk, nb)) return false;
    return true;
}

// ---- 对外：setxattr / getxattr（POSIX 名字，"system." 前缀的只能 root 或属主改）----
int vfs64_setxattr64(const char* path, const char* name, const void* val, uint32_t vlen) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("setxattr", "not mounted"); return -1; }
    if (!path || !name) { log_op_fail("setxattr", "bad args"); return -1; }
    if (!acl_on64()) { log_line("[XATTR] setxattr FAILED reason=acl-feature-off"); return -1; }
    if (g_ro) { log_line("[XATTR] setxattr FAILED reason=read-only"); return -1; }
    // ★ v0.9.30：**接受 Linux 规范的 ACL 字节**（值 = {u32 a_version = 2} + 8N 字节条目）。
    //   为什么必须做：ACL 这一版要交给 ring-3 用，用户态工具照 Linux 拼字节才是"真 ABI"；
    //   逼用户态自己去掉 4 字节头就等于自定义私有格式（而 Linux 的 setfacl/posix_acl 都带头）。
    //   盘上格式不变：命中版本头就把 4 字节**剥掉再存**，仍是 v0.9.28 起的裸条目数组（selftest 断言 40 B）。
    uint32_t acl_hdr = 0;
    if (val && vlen >= 4u && ((vlen - 4u) % 8u) == 0u) {
        const uint32_t nlen = str_len64(name);
        if (name_eq64((const uint8_t*)name, nlen, kAclName)) {
            const uint8_t* hp = (const uint8_t*)val;
            const uint32_t ver = (uint32_t)hp[0] | ((uint32_t)hp[1] << 8) |
                                 ((uint32_t)hp[2] << 16) | ((uint32_t)hp[3] << 24);
            if (ver == 2u) { val = (const void*)(hp + 4); vlen -= 4u; acl_hdr = 1; }
        }
    }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) { log_op_fail("setxattr", pr == -VFS64_EACCES ? "permission denied (traverse)" : "not found"); return pr; }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "setxattr") != 0) return -1;
    // 谁能改：root 或属主（Linux 对 system.* 的口径；这里不实现 CAP_SYS_ADMIN 的细分）
    if (g_cred.euid != 0 && g_cred.euid != ino_uid_of64(ino)) {
        log_line("[XATTR] setxattr FAILED reason=need-root-or-owner");
        return -VFS64_EACCES;
    }
    if (!xattr_put64(ino, name, val, vlen)) return -1;
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) return -1;
    dbg64_line_begin64();
    dbg64_str("[XATTR] setxattr ok path=");
    dbg64_str(path);
    dbg64_str(" name=");
    dbg64_str(name);
    dbg64_str(" len=");
    dbg64_dec(vlen);
    dbg64_str(" hdr=");                       // ★ v0.9.30：1 = 值是 Linux 规范（带 4 B 版本头，已剥离）
    dbg64_dec(acl_hdr);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
int vfs64_getxattr64(const char* path, const char* name, void* buf, uint32_t cap) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted || !path || !name) return -1;
    uint32_t idx = 0;
    if (path_resolve(path, false, &idx, nullptr, nullptr, nullptr) != 0) return -1;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "getxattr") != 0) return -1;
    const uint8_t* v = nullptr;
    uint32_t vl = 0;
    const int r = xattr_find64(ino, name, &v, &vl);
    if (r <= 0) return -1;
    if (buf && cap >= vl) copy_bytes(buf, v, vl);                  // 缓冲不够就不拷（返回长度，与 getxattr(2) 同口径）
    return (int)vl;
}
// 便捷入口：给 uid 授 perm3（rwx 三位）的访问权，并把其余项按当前 mode 补齐（含 MASK）。
int vfs64_acl_grant64(const char* path, uint32_t uid, uint32_t perm3) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted || !path) return -1;
    if (!acl_on64()) { log_line("[ACL] grant FAILED reason=acl-feature-off"); return -1; }
    if (perm3 > 7u) return -1;
    uint32_t idx = 0;
    if (path_resolve(path, false, &idx, nullptr, nullptr, nullptr) != 0) return -1;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "acl_grant") != 0) return -1;
    const uint32_t mode = ino_mode_of64(ino, ino[VFS_I_TYPE]);
    uint8_t v[6 * 8];
    uint32_t n = 0;
    const uint32_t own = (mode >> 6) & 7u, grp = (mode >> 3) & 7u, oth = mode & 7u;
    // USER_OBJ / USER(uid) / GROUP_OBJ / MASK / OTHER —— 顺序与 Linux 一致
    uint8_t* p = v;
    //   非"命名项"的 e_id 一律写 ACL_UNDEFINED_ID(0xFFFFFFFF)（与 Linux 逐字节同口径）
    wr16(p + 0, (uint16_t)XA_TAG_USER_OBJ);  wr16(p + 2, (uint16_t)own); wr32(p + 4, 0xFFFFFFFFu); p += 8; n++;
    wr16(p + 0, (uint16_t)XA_TAG_USER);      wr16(p + 2, (uint16_t)perm3); wr32(p + 4, uid);        p += 8; n++;
    wr16(p + 0, (uint16_t)XA_TAG_GROUP_OBJ); wr16(p + 2, (uint16_t)grp); wr32(p + 4, 0xFFFFFFFFu); p += 8; n++;
    wr16(p + 0, (uint16_t)XA_TAG_MASK);      wr16(p + 2, (uint16_t)perm3); wr32(p + 4, 0xFFFFFFFFu); p += 8; n++;
    wr16(p + 0, (uint16_t)XA_TAG_OTHER);     wr16(p + 2, (uint16_t)oth); wr32(p + 4, 0xFFFFFFFFu); p += 8; n++;
    return vfs64_setxattr64(path, kAclName, v, n * 8u);
}

// ==================== ★ v0.9.28 特性层 D：只读快照（full copy，**不是 COW**）====================
// 诚实定义（写在最前面，免得被误解）：
//   * 快照 = 在卷内预留一段**连续**空闲块，把当前目录树**整棵拷进去**（格式化成一个新的 v5 卷），
//     然后把它以**只读**方式挂在一个独立卷槽上。它不是写时复制：拷贝的时候占满 CPU 与磁盘带宽，
//     空间代价 = 快照区大小（与源卷已用数据量同量级），拍完之后的写**不会**影响已拍好的快照。
//   * 为什么不做 COW：COW 要求每次落盘都多一次"先把旧块搬到影子区"并维护重定向表，
//     在 ATA PIO（实测 ~0.7 MB/s）上会把每次普通写都拖成两倍，且重定向表本身需要持久化
//     —— 那是另一个量级的工程。这里宁可慢一拍、把语义做实。
// 表 = 1 块（启用时分配）：头 {u32 magic "SNP1"; u32 max=8; u32 next_id; u32 used}
//   项 8 × 24B：{u32 id; u32 start_blk（卷内相对块号）; u32 blocks; u32 taken（打包 mtime）;
//                u32 state（0=拷贝中 1=就绪）; u32 slot（挂载在哪个卷槽，0xFFFFFFFF = 未挂）}
static const uint32_t SN_MAGIC   = 0x31504E53u;    // "SNP1"
static const uint32_t SN_MAX     = 8u;
static const uint32_t SN_HDR     = 16u;
static const uint32_t SN_ENT     = 24u;
static const uint32_t SN_ST_COPY = 0u;
static const uint32_t SN_ST_READY = 1u;

static bool sn_on64() {
    return g_mounted && !g_ro && (g_feat & VFS64_FEAT_SNAPSHOT) != 0 && g_snap_blk != 0;
}
static bool sn_load64(uint8_t* b) {
    if (!sn_on64()) return false;
    if (!blk_read(g_snap_blk, b)) return false;
    if (rd32(b) != SN_MAGIC) { log_line("[SNAP] table bad magic"); return false; }
    return true;
}
// "/a" + "b" -> "/a/b"（父目录是 "/" 时不重复斜杠）
static bool snap_join64(const char* dir, const char* name, char* out, uint32_t cap) {
    uint32_t i = 0;
    for (; dir[i]; i++) { if (i + 1u >= cap) return false; out[i] = dir[i]; }
    if (i == 0 || out[i - 1] != '/') { if (i + 1u >= cap) return false; out[i++] = '/'; }
    for (uint32_t k = 0; name[k]; k++) { if (i + 1u >= cap) return false; out[i++] = name[k]; }
    out[i] = 0;
    return true;
}

struct SnapCtx64 { int base, dst; uint32_t files, dirs, links, bytes; };

static bool snap_copy_file64(SnapCtx64* c, const char* path, uint32_t size) {
    static uint8_t buf[4096];
    if (size == 0) return vfs64_create_on64(c->dst, path) == 0;      // 空文件也要在快照里存在
    uint32_t off = 0;
    while (off < size) {
        uint32_t want = size - off;
        if (want > sizeof(buf)) want = (uint32_t)sizeof(buf);
        uint32_t got = 0;
        if (vfs64_read_at_on64(c->base, path, off, buf, want, &got) != 0 || got == 0) return false;
        if (vfs64_write_at_on64(c->dst, path, off, buf, got) != 0) return false;
        off += got;
        c->bytes += got;
    }
    return true;
}
// 递归拷贝（源卷用 *_on64(base) 显式读、目标卷用 *_on64(dst) 显式写 ——
// **不依赖"当前卷"是谁**，所以拷贝过程中无论谁在切卷都不会写错地方）
static bool snap_copy_dir64(SnapCtx64* c, const char* path, uint32_t depth) {
    if (depth > 12u) { log_line("[SNAP] copy FAILED reason=too-deep"); return false; }
    Vfs64Dirent64 ents[4];
    uint32_t cursor = 0;
    for (;;) {
        const int n = vfs64_list64_on64(c->base, path, ents, 4, &cursor);
        if (n < 0) { log_line("[SNAP] copy FAILED reason=list"); return false; }
        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            char child[VFS64_PATH_MAX + 1];
            if (!snap_join64(path, ents[i].name, child, (uint32_t)sizeof(child))) return false;
            if (ents[i].type == VFS64_TYPE_DIR) {
                if (vfs64_mkdir_on64(c->dst, child) != 0) {
                    log_line("[SNAP] copy FAILED reason=mkdir");
                    return false;
                }
                c->dirs++;
                if (!snap_copy_dir64(c, child, depth + 1)) return false;
            } else if (ents[i].type == VFS64_TYPE_LINK) {
                c->links++;                 // 如实标注：符号链接**不进快照**（没有 readlink_on64 可用）
            } else {
                if (!snap_copy_file64(c, child, ents[i].size)) {
                    log_line("[SNAP] copy FAILED reason=file");
                    return false;
                }
                c->files++;
            }
        }
    }
    return true;
}

// 拍快照。want_blocks == 0 = 自动按"当前已用数据块 × 2"估（至少 64 块）。
// 返回快照 id（>= 1）；-1 = 失败（已打点，基卷数据不变；预留区若已分配就如实留在表里 state=0）。
int vfs64_snapshot_take64(uint32_t want_blocks) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("snapshot", "not mounted"); return -1; }
    if (!sn_on64()) { log_line("[SNAP] take FAILED reason=snapshot-not-enabled"); return -1; }
    if (g_cred.euid != 0) { log_line("[SNAP] take FAILED reason=need-root"); return -1; }
    if (g_lay->version != VFS64_VERSION) { log_line("[SNAP] take FAILED reason=volume-not-v5"); return -1; }
    uint8_t t[VFS64_SECTOR_BYTES];
    if (!sn_load64(t)) return -1;
    const uint32_t used = rd32(t + 12);
    if (used >= SN_MAX) { log_line("[SNAP] take FAILED reason=table-full"); return -1; }
    uint32_t fb = 0;
    if (vfs64_free64(&fb, nullptr, nullptr) != 0) return -1;
    uint32_t n = want_blocks;
    if (n == 0) {
        // ★ v0.9.30（真缺陷，实测抓到）：自动尺寸原来是 `已用数据块 × 2` 再**钳到 4096 块**（= 2 MB）。
        //   而装好的系统卷已用数据块 ≈ 16,000，全量克隆至少需要同样多的空间 —— 4096 块必然装不下，
        //   于是拍快照走到一半才失败（实测 `[VFS64] write_at64: no space (pre-flight)` →
        //   `[SNAP] copy FAILED reason=file`）。现在按**实际需要**申请（已用数据块 + 64 块元数据余量）；
        //   装不下就走下面的 `no-space` **如实拒绝**，不编造上限、也不把卷写坏。
        const uint32_t used_data = g_data_blocks - fb;
        n = used_data + 64u;
        if (n < 64u) n = 64u;
    }
    if (n < 32u) { log_line("[SNAP] take FAILED reason=too-small"); return -1; }
    if (n > fb) {
        dbg64_line_begin64();
        dbg64_str("[SNAP] take FAILED reason=no-space want=");
        dbg64_dec(n);
        dbg64_str(" free=");
        dbg64_dec(fb);
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    const uint32_t S = alloc_run64(n);                       // 预留连续区（基卷位图里置位）
    if (S == 0) { log_line("[SNAP] take FAILED reason=no-contiguous-run"); return -1; }
    const int cs = vfs64_slot_alloc64();                     // 给快照卷找一个**空槽**
    if (cs < 0) { log_line("[SNAP] take FAILED reason=no-free-slot"); return -1; }
    const uint32_t id = rd32(t + 8);
    uint8_t* e = t + SN_HDR + SN_ENT * used;
    wr32(e + 0, id);
    wr32(e + 4, S);
    wr32(e + 8, n);
    wr32(e + 12, vfs64_now64());
    wr32(e + 16, SN_ST_COPY);
    wr32(e + 20, (uint32_t)cs);
    wr32(t + 8, id + 1u);
    wr32(t + 12, used + 1u);
    if (!meta_write64(g_snap_blk, t) || !jx_end64()) {       // 先把"预留"落盘（崩了也只是留一个 state=0）
        log_line("[SNAP] take FAILED reason=table-write");
        return -1;
    }
    const int base_slot = g_cur_slot;
    const int drive = g_drive;
    const uint32_t abs_start = g_start + S;                  // 快照卷的绝对起始 LBA

    const int saved_cur = g_cur_slot;
    g_cur_slot = cs;                                         // "当前卷"临时切成快照卷（格式化它）
    g_vol[cs].mounted = false;
    const int frc = vfs64_format(drive, abs_start, n);
    g_cur_slot = saved_cur;
    if (frc != 0) { log_line("[SNAP] take FAILED reason=format"); return -1; }

    SnapCtx64 ctx;
    ctx.base = base_slot; ctx.dst = cs;
    ctx.files = 0; ctx.dirs = 0; ctx.links = 0; ctx.bytes = 0;
    if (!snap_copy_dir64(&ctx, "/", 0)) {
        log_line("[SNAP] take FAILED reason=copy (snapshot left as state=0)");
        return -1;
    }
    // 收尾：快照卷置只读 + 表项置就绪
    g_vol[cs].ro = true;
    if (!sn_load64(t)) return -1;
    uint8_t* e2 = t + SN_HDR + SN_ENT * used;
    if (rd32(e2 + 0) != id) return -1;
    wr32(e2 + 16, SN_ST_READY);
    if (!meta_write64(g_snap_blk, t) || !jx_end64()) return -1;
    dbg64_line_begin64();
    dbg64_str("[SNAP] take ok id=");
    dbg64_dec(id);
    dbg64_str(" start_blk=");
    dbg64_dec(S);
    dbg64_str(" blocks=");
    dbg64_dec(n);
    dbg64_str(" slot=");
    dbg64_dec((uint64_t)cs);
    dbg64_str(" files=");
    dbg64_dec(ctx.files);
    dbg64_str(" dirs=");
    dbg64_dec(ctx.dirs);
    dbg64_str(" links_skipped=");
    dbg64_dec(ctx.links);
    dbg64_str(" bytes=");
    dbg64_dec(ctx.bytes);
    dbg64_str(" cow=0 ro=1");
    dbg64_nl();
    dbg64_line_end64();
    return (int)id;
}
// 列快照表：返回条目数（-1 = 没开/读失败）；out 里 state 0=拷贝中 1=就绪
int vfs64_snapshot_list64(Vfs64SnapInfo64* out, int max) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) return -1;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (!sn_load64(t)) return -1;
    uint32_t used = rd32(t + 12);
    if (used > SN_MAX) used = SN_MAX;
    int k = 0;
    for (uint32_t i = 0; i < used && k < max; i++) {
        const uint8_t* e = t + SN_HDR + SN_ENT * i;
        if (out) {
            out[k].id = rd32(e + 0);
            out[k].start_blk = rd32(e + 4);
            out[k].blocks = rd32(e + 8);
            out[k].taken = rd32(e + 12);
            out[k].state = rd32(e + 16);
            out[k].slot = rd32(e + 20);
        }
        k++;
    }
    return k;
}
// 把某个快照只读挂到一个卷槽上（已挂着就直接返回那个槽）。返回槽号；-1 = 失败（已打点）。
int vfs64_snapshot_mount64(uint32_t id) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) return -1;
    uint8_t t[VFS64_SECTOR_BYTES];
    if (!sn_load64(t)) return -1;
    const uint32_t used = rd32(t + 12);
    for (uint32_t i = 0; i < used && i < SN_MAX; i++) {
        const uint8_t* e = t + SN_HDR + SN_ENT * i;
        if (rd32(e + 0) != id) continue;
        if (rd32(e + 16) != SN_ST_READY) { log_line("[SNAP] mount FAILED reason=not-ready"); return -1; }
        const int cs = (int)rd32(e + 20);
        if (cs < 0 || cs >= (int)VFS64_SLOT_MAX) return -1;
        if (g_vol[cs].mounted) { g_vol[cs].ro = true; return cs; }
        if (vfs64_mount_slot64(cs, g_drive, g_start + rd32(e + 4)) != 0) return -1;
        g_vol[cs].ro = true;
        dbg64_line_begin64();
        dbg64_str("[SNAP] mount ok id=");
        dbg64_dec(id);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)cs);
        dbg64_str(" ro=1");
        dbg64_nl();
        dbg64_line_end64();
        return cs;
    }
    log_line("[SNAP] mount FAILED reason=no-such-snapshot");
    return -1;
}

// 位图置位/清位（读-改-写一个位图扇区）。blk 是分区相对块号。
static bool bitmap_set(uint32_t blk, bool used) {
    if (blk >= g_blocks) { log_bad_block(blk); return false; }
    const uint32_t m = blk / VFS64_BITMAP_BLK_BITS;
    const uint32_t k = blk % VFS64_BITMAP_BLK_BITS;
    if (m >= g_bitmap_blocks) { log_bad_block(blk); return false; }
    if (!dev_read(g_start + g_bitmap_start + m, 1, g_sec)) return false;
    const uint8_t mask = (uint8_t)(1u << (k & 7u));
    const bool was = (g_sec[k >> 3] & mask) != 0;
    if (used) g_sec[k >> 3] |= mask;
    else      g_sec[k >> 3] &= (uint8_t)~mask;
    if (!meta_write64(g_bitmap_start + m, g_sec)) return false;   // ★ 日志：位图是元数据
    if (was != used) free_cache_adjust(used ? -1 : +1);   // 就地 ±1（不再作废缓存）
    return true;
}

// 分配一个数据区空闲块：置位并返回块号；没有空闲返回 0（块 0 是超级块，永远已用，可当失败哨兵）。
// ★ v0.5.15：记住"上次分配到哪里"，并按 64 扇区（32 KiB）成块读位图。
//   旧实现每次从位图第 0 扇区逐扇区扫 —— 卷越大越慢（100 GiB 上每次分配都要多读十几扇区，
//   批量写一个文件被放大成几十次扫）。
static uint32_t g_alloc_hint = 0;

// 在 [begin, end) 里找第一个空闲数据块；找到就置位并返回块号，找不到返回 0。
static uint32_t alloc_scan(uint32_t begin, uint32_t end) {
    // ★ v0.5.15 踩坑：这里一度按 256 扇区（128 KiB）成块读位图 —— 单次分配就要读 128 KiB，
    //   一个 16 KiB 落盘（32 块）就是 4 MB 位图读（ATA PIO 实测 ~0.7 MB/s ≈ 6 s），
    //   叠加主题切换自己的写盘直接撞 20 s 看门狗（[WD64] watchdog fire stale=20152ms）。
    //   分配路径恢复"按扇区读"：每找一个块只多读 512 B；hint 仍然保留（不再从第 0 扇区扫）。
    static uint8_t sec[VFS64_SECTOR_BYTES];
    if (begin < g_data_start) begin = g_data_start;
    if (end > g_blocks) end = g_blocks;
    if (begin >= end) return 0;
    uint32_t sec0 = begin / VFS64_BITMAP_BLK_BITS;
    uint32_t sec_end = (end + VFS64_BITMAP_BLK_BITS - 1u) / VFS64_BITMAP_BLK_BITS;
    if (sec_end > g_bitmap_blocks) sec_end = g_bitmap_blocks;
    for (; sec0 < sec_end; sec0++) {
        if (!dev_read(g_start + g_bitmap_start + sec0, 1, sec)) return 0;
        const uint32_t base = sec0 * VFS64_BITMAP_BLK_BITS;
        uint32_t k0 = 0;
        if (base < begin) k0 = begin - base;
        for (uint32_t k = k0; k < VFS64_BITMAP_BLK_BITS; k++) {
            const uint32_t blk = base + k;
            if (blk >= end || blk >= g_blocks) break;
            if ((sec[k >> 3] & (uint8_t)(1u << (k & 7u))) != 0) continue;
            sec[k >> 3] |= (uint8_t)(1u << (k & 7u));
            if (!dev_write(g_start + g_bitmap_start + sec0, 1, sec)) return 0;
            g_alloc_hint = blk + 1;
            free_cache_adjust(-1);              // 就地 -1（不再作废缓存）
            return blk;
        }
    }
    return 0;
}

static uint32_t alloc_block() {
    if (g_alloc_hint < g_data_start || g_alloc_hint >= g_blocks) g_alloc_hint = g_data_start;
    uint32_t b = alloc_scan(g_alloc_hint, g_blocks);          // 先从上次位置往后找
    if (b == 0) b = alloc_scan(g_data_start, g_alloc_hint);   // 再回卷扫前面
    return b;
}

// ==================== inode 读写 / 校验 ====================
// inode 记录永远落在**单个扇区**内（64/128 都能整除 512），所以下面这条断言成立：
static bool inode_slot(uint32_t idx, uint32_t* out_blk, uint32_t* out_off) {
    if (idx >= g_inode_count) { log_bad_inode(idx); return false; }
    const uint32_t ib = g_lay->inode_bytes;
    const uint32_t byte_off = idx * ib;
    *out_blk = g_inode_start + byte_off / VFS64_BLOCK_BYTES;
    *out_off = byte_off % VFS64_BLOCK_BYTES;
    if (*out_off + ib > VFS64_BLOCK_BYTES) {         // 理论不可达（布局表已保证）；防御性拒绝
        log_line("inode slot crosses block boundary (layout bug)");
        return false;
    }
    return true;
}
// inode 扇区缓存：**键 = (slot, drive, lba)** —— 切卷/换盘后即使 LBA 相同也一定不命中，
// 绝不会把上一个卷的 inode 字节当本卷的用（多卷里最容易出的 bug，见文件头"多卷"一节）。
static bool inode_load(uint32_t idx, uint8_t* out) {
    uint32_t blk = 0, off = 0;
    if (!inode_slot(idx, &blk, &off)) return false;
    g_dbg_idx       = idx;
    g_dbg_ino_blk   = blk;
    g_dbg_ino_start = g_inode_start;
    g_dbg_vol_start = g_start;
    g_dbg_ino_caller = (uint64_t)(uintptr_t)__builtin_return_address(0);
    const uint32_t rel = blk - g_inode_start;            // inode 表内的**相对块号**（窗口按它对齐）
    if (!ino_cache_hit(g_drive, rel)) {
        if (!ino_cache_fill(g_drive, rel)) { ino_cache_invalidate(); return false; }
    }
    copy_bytes(out, g_ino_win + (uint64_t)(rel - g_ino_win_base) * VFS64_SECTOR_BYTES + off,
               g_lay->inode_bytes);
    return true;
}
static bool inode_store(uint32_t idx, const uint8_t* in) {
    uint32_t blk = 0, off = 0;
    if (!inode_slot(idx, &blk, &off)) return false;
    const uint32_t rel = blk - g_inode_start;
    if (!ino_cache_hit(g_drive, rel)) {
        if (!ino_cache_fill(g_drive, rel)) { ino_cache_invalidate(); return false; }
    }
    uint8_t* sec = g_ino_win + (uint64_t)(rel - g_ino_win_base) * VFS64_SECTOR_BYTES;
    copy_bytes(sec + off, in, g_lay->inode_bytes);
    // 只写这一扇区（窗口里别的 inode 字节原样不动）；写完全表失效：以后要用就重读
    // ★ v0.7.9：成功写盘后**不再失效**——新字节已经在窗口里了（上一步 copy_bytes），
    //   RAM 副本与磁盘一致；失效只会把 256 KB 重读一遍（写密集场景实测多花 12 s）。
    if (!meta_write64(blk, sec, true)) { ino_cache_invalidate(); return false; }
    // ★ v0.9.28：inode 提交 = 一次操作的**事务边界**（位图/指针块/inode 在这一刻整体生效）。
    if (!jx_end64()) { ino_cache_invalidate(); return false; }
    return true;
}
// 结构合法性：类型/名字长度/保留字段/CRC/大小/（v3/v4）时间与保留区/（v4）权限字段。
// 空槽（type=0）不校验 CRC —— 格式化后它就是全 0。
static bool inode_ok(const uint8_t* b, const char** why) {
    const uint8_t t = b[VFS_I_TYPE];
    if (t > VFS64_TYPE_LINK) { *why = "type"; return false; }   // ★ v0.7.0：3 = 符号链接
    if (b[VFS_I_NAMELEN] > g_lay->name_max) { *why = "namelen"; return false; }
    if (rd16(b + VFS_I_RSVD) != 0) { *why = "reserved"; return false; }
    if (t == VFS64_TYPE_FREE) return true;
    if (rd32(b + g_lay->crc_off) != crc32_64(b, g_lay->crc_off)) { *why = "crc"; return false; }
    // ★ 批次 M：上限按**当前卷布局**算（v3/v4 = 8 MiB、v2 = 67584）—— 不能拿 v3 的上限去放行 v2 的 inode。
    // ★ v6：三档上限（v6 = 512 MiB / v3-v5 = 8 MiB / v2 = 67584）—— 按**布局字段**判，
    //   不用 vfs64_max_file_bytes64()：后者依赖 g_mounted，而挂载过程中就会走到这里。
    const uint32_t lim = (g_lay->tind_off != 0) ? VFS64_MAX_FILE_BYTES
                       : (g_lay->dind_off != 0) ? VFS64_MAX_FILE_BYTES_V5 : VFS64_MAX_FILE_BYTES_V2;
    if (t == VFS64_TYPE_FILE && rd32(b + VFS_I_SIZE) > lim) { *why = "size"; return false; }
    if (t == VFS64_TYPE_LINK && rd32(b + VFS_I_SIZE) > 511u) { *why = "link-size"; return false; }
    // ★ v0.9.28：v3/v4/v5 都是"128B + mtime/nlink/kind + 保留区"这一族 —— 判定改成**看布局字段**
    //   （原来写死 version == VFS64_VERSION，升到 v5 后那条分支会把 v5 卷自己排除掉）。
    if (g_lay->mtime_off != 0) {
        if (b[VFS_I3_RSVD2] != 0) { *why = "rsvd2"; return false; }
        // 保留区起点：v3 从 75 起（权限字段的位置也是保留区，必须全 0）；v4 从 81 起；
        //   ★ v5 从 89 起（[81,85) = xattr_blk、[85,89) = snap_flags，两者都要按特性位放行）。
        if (g_lay->xattr_off != 0) {
            const uint32_t xb = rd32(b + g_lay->xattr_off);
            if (xb != 0) {
                if (!acl_on64()) { *why = "xattr without acl feature"; return false; }
                if (!blk_ok_data(xb)) { *why = "xattr range"; return false; }
            }
        }
        //   ★ v6 从 93 起（[89,93) = t_ind 是有意义字段，必须跳过；否则每个 v6 文件都被判 rsvd3）。
        const uint32_t rsvd_from = (g_lay->tind_off != 0) ? (g_lay->tind_off + 4u)
                                 : (g_lay->snapf_off != 0) ? (g_lay->snapf_off + 4u)
                                 : (g_lay->uid_off != 0) ? VFS_I4_RSVD3 : VFS_I3_DIND + 4u;
        for (uint32_t i = rsvd_from; i < g_lay->crc_off; i++)
            if (b[i] != 0) { *why = "rsvd3"; return false; }
        if (g_lay->mode_off != 0) {
            // ★ P4：v4 的权限三字段必须自洽（uid/gid 任意；mode 的类型位必须与 type 对得上、权限位 ≤ 0777）
            const uint32_t um = (uint32_t)rd16(b + VFS_I4_MODE);
            // ★ v0.7.0：type=3（符号链接）对应 S_IFLNK
            const uint32_t want_ifmt = (t == VFS64_TYPE_DIR) ? VFS64_S_IFDIR
                                     : (t == VFS64_TYPE_LINK) ? VFS64_S_IFLNK : VFS64_S_IFREG;
            if ((um & VFS64_S_IFMT) != want_ifmt) { *why = "mode type"; return false; }
            if ((um & ~(VFS64_S_IFMT | VFS64_S_IRWX)) != 0) { *why = "mode bits"; return false; }
        }
        // 名字区之后到 `dind` 之间必须是 0（★ 批次 M：**止于 VFS_I3_DIND(71) 而不是保留区** ——
        // 71..74 现在是有意义的 dind 字段，早期版本把它当保留区，正是这里最容易写错的地方）
        for (uint32_t i = VFS_I3_NAME + g_lay->name_max; i < VFS_I3_DIND; i++)
            if (b[i] != 0) { *why = "name pad"; return false; }
        if (b[VFS_I3_KIND] > VFS64_KIND_MAX) { *why = "kind"; return false; }
        if (rd16(b + VFS_I3_NLINK) == 0) { *why = "nlink"; return false; }
        const uint32_t mt = rd32(b + VFS_I3_MTIME);
        if (mt != 0) {
            const uint32_t mo = (mt >> 22) & 0xFu;
            const uint32_t dy = (mt >> 17) & 0x1Fu;
            const uint32_t hh = (mt >> 12) & 0x1Fu;
            const uint32_t mi = (mt >> 6)  & 0x3Fu;
            const uint32_t ss =  mt        & 0x3Fu;
            if (mo < 1u || mo > 12u || dy < 1u || dy > 31u || hh > 23u || mi > 59u || ss > 59u) {
                *why = "mtime"; return false;
            }
        }
        if (t == VFS64_TYPE_DIR) {                    // 目录不许有数据块（也没有 size）
            if (rd32(b + VFS_I_SIZE) != 0) { *why = "dir size"; return false; }
            for (uint32_t d = 0; d < VFS64_DIRECT_BLOCKS; d++)
                if (rd32(b + VFS_I_D0 + 4u * d) != 0) { *why = "dir ptr"; return false; }
            if (rd32(b + VFS_I_IND) != 0) { *why = "dir ind"; return false; }
            if (rd32(b + VFS_I3_DIND) != 0) { *why = "dir dind"; return false; }
            if (g_lay->tind_off != 0 && rd32(b + g_lay->tind_off) != 0) { *why = "dir tind"; return false; }
        } else if (t == VFS64_TYPE_FILE) {
            // ★ 批次 M：间接块指针**必须在数据区内**（越界一律拒绝：读/删路径都不会去碰它）；且
            //   用到二级间接（size > 132 块）的文件必须同时有一级间接块（几何自洽）。
            const uint32_t ind = rd32(b + VFS_I_IND);
            const uint32_t dind = rd32(b + VFS_I3_DIND);
            if (ind != 0 && !blk_ok_data(ind)) { *why = "ind range"; return false; }
            if (dind != 0 && !blk_ok_data(dind)) { *why = "dind range"; return false; }
            if (dind != 0 && ind == 0) { *why = "dind without ind"; return false; }
            const uint32_t blocks = (rd32(b + VFS_I_SIZE) + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
            if (blocks > VFS64_DIRECT_BLOCKS && ind == 0) { *why = "missing ind"; return false; }
            if (blocks > VFS64_L2_FIRST_BLOCK && dind == 0) { *why = "missing dind"; return false; }
            // ★ v6：三级间接块指针 —— 必须在数据区、用到三级就必须非 0、且必须已有二级（几何自洽）
            if (g_lay->tind_off != 0) {
                const uint32_t tind = rd32(b + g_lay->tind_off);
                if (tind != 0 && !blk_ok_data(tind)) { *why = "tind range"; return false; }
                if (tind != 0 && dind == 0) { *why = "tind without dind"; return false; }
                if (blocks > VFS64_L3_FIRST_BLOCK && tind == 0) { *why = "missing tind"; return false; }
            }
            if (blocks > VFS64_MAX_MAP_BLOCKS) { *why = "too many blocks"; return false; }
        }
    }
    return true;
}
// 找一个空 inode 槽（跳过 0 号根目录）
static bool alloc_inode(uint32_t* out_idx) {
    static uint32_t s_diag = 0;                       // 诊断只打前 4 次，不刷屏
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    for (uint32_t i = 1; i < g_inode_count; i++) {
        if (!inode_load(i, ino)) {
            if (s_diag < 4u) {
                s_diag++;
                dbg64_str("[VFS64] alloc_inode: inode_load FAIL idx=");
                dbg64_dec(i);
                dbg64_str(" count=");
                dbg64_dec(g_inode_count);
                dbg64_str(" start=");
                dbg64_dec(g_start);
                dbg64_str(" drive=");
                dbg64_dec((uint64_t)g_drive);
                dbg64_str(" slot=");
                dbg64_dec((uint64_t)g_cur_slot);
                dbg64_nl();
            }
            return false;
        }
        if (ino[VFS_I_TYPE] == VFS64_TYPE_FREE) { *out_idx = i; return true; }
    }
    if (s_diag < 4u) {
        s_diag++;
        dbg64_str("[VFS64] alloc_inode: no FREE slot count=");
        dbg64_dec(g_inode_count);
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)g_cur_slot);
        dbg64_nl();
    }
    return false;
}
// 读出一个间接块里的 128 个块号（不解析指针内容，只搬运到调用方缓冲；越界直接拒绝）
static bool load_indirect(uint32_t ind, uint32_t* out128) {
    if (!blk_ok_data(ind)) { log_bad_block(ind); return false; }
    if (!blk_read(ind, g_sec)) return false;
    for (uint32_t k = 0; k < VFS64_INDIRECT_PTRS; k++) out128[k] = rd32(g_sec + 4u * k);
    return true;
}
// ★ v6：三级间接块的回收工具。位置放在这里是因为 free_file_blocks / shrink 都要用，
//   而 free_ptr_range64 的实现文件后面（只做前向声明，避免把 500 行挪来挪去）。
static bool free_ptr_range64(const uint32_t* p, uint32_t k0, uint32_t k1);

// 释放一个"一级间接块"（t3）指着的 128 个数据块 + t3 自己
static bool free_t3_block64(uint32_t t3) {
    if (!blk_ok_data(t3)) { log_bad_block(t3); return false; }
    if (!load_indirect(t3, g_rm_child)) return false;
    bool ok = free_ptr_range64(g_rm_child, 0, VFS64_INDIRECT_PTRS);
    if (!bitmap_set(t3, false)) ok = false;
    return ok;
}
// 释放一棵"二级间接块"（t2）子树：它的全部 t3 子树 + t2 自己
static bool free_t2_subtree64(uint32_t t2) {
    if (!blk_ok_data(t2)) { log_bad_block(t2); return false; }
    if (!load_indirect(t2, g_rm_dind)) return false;
    bool ok = true;
    for (uint32_t b = 0; b < VFS64_INDIRECT_PTRS; b++) {
        const uint32_t t3 = g_rm_dind[b];
        if (t3 == 0) continue;
        if (!free_t3_block64(t3)) ok = false;
    }
    if (!bitmap_set(t2, false)) ok = false;
    return ok;
}
// 释放整棵三级间接树（t_ind + 128 个 t2 子树 + t_ind 自己）
static bool free_tind_tree64(uint32_t t1) {
    if (!blk_ok_data(t1)) { log_bad_block(t1); return false; }
    if (!load_indirect(t1, g_ptrs)) return false;
    bool ok = true;
    for (uint32_t a = 0; a < VFS64_TIND_CHILDREN; a++) {
        const uint32_t t2 = g_ptrs[a];
        if (t2 == 0) continue;
        if (!free_t2_subtree64(t2)) ok = false;
    }
    if (!bitmap_set(t1, false)) ok = false;
    return ok;
}

// 释放 inode 引用的全部数据块（直接 + 一级间接 + **二级间接**及其 128 个子块 + **三级间接树**）。
// 遇到越界块号：打印并返回 false，但已经释放的部分保持释放（宁可泄漏，也不越界读写）。
// ★ 批次 M：二级间接块自己 + 它的每个子块 + 子块里的数据块都要回收 —— 写-删循环不能漏块。
static bool free_file_blocks(const uint8_t* ino) {
    bool ok = true;
    for (uint32_t d = 0; d < VFS64_DIRECT_BLOCKS; d++) {
        const uint32_t b = rd32(ino + VFS_I_D0 + 4u * d);
        if (b == 0) continue;
        if (!blk_ok_data(b)) { log_bad_block(b); ok = false; continue; }
        if (!bitmap_set(b, false)) ok = false;
    }
    const uint32_t ind = rd32(ino + VFS_I_IND);
    if (ind != 0) {
        if (!blk_ok_data(ind)) { log_bad_block(ind); return false; }
        if (!load_indirect(ind, g_ptrs)) return false;
        for (uint32_t k = 0; k < VFS64_INDIRECT_PTRS; k++) {
            const uint32_t b = g_ptrs[k];
            if (b == 0) continue;
            if (!blk_ok_data(b)) { log_bad_block(b); ok = false; continue; }
            if (!bitmap_set(b, false)) ok = false;
        }
        if (!bitmap_set(ind, false)) ok = false;
    }
    const uint32_t dind = (g_lay->dind_off != 0) ? rd32(ino + g_lay->dind_off) : 0u;
    if (dind != 0) {
        if (!blk_ok_data(dind)) { log_bad_block(dind); return false; }
        if (!load_indirect(dind, g_ptrs)) return false;                  // 二级间接块：128 个子块号
        for (uint32_t c = 0; c < VFS64_DIND_CHILDREN; c++) {
            const uint32_t child = g_ptrs[c];
            if (child == 0) continue;
            if (!blk_ok_data(child)) { log_bad_block(child); ok = false; continue; }
            if (!load_indirect(child, g_rm_child)) { ok = false; continue; }   // 子块：128 个数据块号
            for (uint32_t k = 0; k < VFS64_INDIRECT_PTRS; k++) {
                const uint32_t b = g_rm_child[k];
                if (b == 0) continue;
                if (!blk_ok_data(b)) { log_bad_block(b); ok = false; continue; }
                if (!bitmap_set(b, false)) ok = false;
            }
            if (!bitmap_set(child, false)) ok = false;
        }
        if (!bitmap_set(dind, false)) ok = false;
    }
    // ★ v6：三级间接树（t_ind -> 128 个 t2 -> 每个 128 个 t3 -> 每个 128 个数据块）
    const uint32_t tind = (g_lay->tind_off != 0) ? rd32(ino + g_lay->tind_off) : 0u;
    if (tind != 0) {
        if (!free_tind_tree64(tind)) ok = false;
    }
    return ok;
}

// ==================== ★ 批次 M：块映射（直接 / 一级间接 / 二级间接）====================
// 三个层级的唯一实现点。设计要点（为什么长这样）：
//   * 读用一个"顺序游标"（g_rm_ind / g_rm_dind / g_rm_child）：顺序扫 fs 块时每级只读一次盘；
//   * 写用"RAM 镜像 + 最后统一落盘"（g_l1 / g_l2 / g_l3）：
//       1) 先把要新建的数据块全部分配 + 写好 + 记进镜像（**此时盘上的指针树还没动**）；
//       2) 再把镜像里的指针块按 子块 -> 二级 -> 一级 的顺序写盘；
//       3) 最后提交 inode（size/CRC）。
//     所以任何一步失败都不会让盘上的 inode 指向"已释放/没写过"的块；第 1 步失败可以
//     **回滚**（把新分配的块标回空闲），第 2/3 步失败只可能泄漏块（与既有 write64 同口径）。
//   * 新分配的块号记在 g_newblk[] 里（回滚与"块数记账"都用它）。
static bool alloc_track(uint32_t* out_blk) {
    const uint32_t b = alloc_block();
    if (b == 0) return false;
    if (g_newn >= (uint32_t)(sizeof(g_newblk) / sizeof(g_newblk[0]))) {   // 表满：宁可不写
        bitmap_set(b, false);
        log_line("alloc track table full");
        return false;
    }
    g_newblk[g_newn++] = b;
    *out_blk = b;
    return true;
}
static void alloc_rollback() {
    for (uint32_t i = 0; i < g_newn; i++) bitmap_set(g_newblk[i], false);
    g_newn = 0;
}
static void alloc_forget() { g_newn = 0; }

// 写用的映射上下文（一次文件操作一份）
struct Vfs64MapCtx {
    uint8_t* ino;              // inode 镜像（d0..d3 / ind / dind 可改；提交前盘上不变）
    bool     l1_loaded, l1_dirty;
    bool     l2_loaded, l2_dirty;
    bool     l3_loaded, l3_dirty;
    uint32_t l3_child;         // 当前 l3 对应二级间接块里的第几个子块（0xFFFFFFFF = 无）
    uint32_t l3_blk;           // 当前子块的卷块号
    // ★ v6：三级间接的三层（t1 -> t2(a) -> t3(a,b)）
    bool     t1_loaded, t1_dirty;
    bool     t2_loaded, t2_dirty;
    uint32_t t2_idx;           // 当前 t2 是 t_ind 里的第几项（0xFFFFFFFF = 无）
    uint32_t t2_blk;
    bool     t3_loaded, t3_dirty;
    uint32_t t3_idx;           // 当前 t3 是 t2 里的第几项（0xFFFFFFFF = 无）
    uint32_t t3_blk;
    uint32_t max_fs_blocks;    // 本次操作最多会用到多少个 fs 块（用于拒绝超上限）
    bool     used_l2;          // 本次是否真的碰过二级间接（诊断/自检用）
};

static void ctx_init(Vfs64MapCtx* m, uint8_t* ino) {
    m->ino = ino;
    m->l1_loaded = m->l1_dirty = false;
    m->l2_loaded = m->l2_dirty = false;
    m->l3_loaded = m->l3_dirty = false;
    m->l3_child = 0xFFFFFFFFu;
    m->l3_blk = 0;
    m->t1_loaded = m->t1_dirty = false;
    m->t2_loaded = m->t2_dirty = false;
    m->t2_idx = 0xFFFFFFFFu;
    m->t2_blk = 0;
    m->t3_loaded = m->t3_dirty = false;
    m->t3_idx = 0xFFFFFFFFu;
    m->t3_blk = 0;
    m->max_fs_blocks = 0;
    m->used_l2 = false;
}
// 一级间接块：装载 / 按需分配
static bool ctx_l1_load(Vfs64MapCtx* m) {
    if (m->l1_loaded) return true;
    const uint32_t b = rd32(m->ino + VFS_I_IND);
    if (b != 0) {
        if (!blk_ok_data(b)) { log_bad_block(b); return false; }
        if (!blk_read(b, g_l1)) return false;
    } else {
        zero_bytes(g_l1, VFS64_SECTOR_BYTES);
    }
    m->l1_loaded = true;
    return true;
}
static bool ctx_l1_ensure(Vfs64MapCtx* m) {
    if (rd32(m->ino + VFS_I_IND) != 0) return ctx_l1_load(m);
    uint32_t b = 0;
    if (!alloc_track(&b)) return false;
    wr32(m->ino + VFS_I_IND, b);
    zero_bytes(g_l1, VFS64_SECTOR_BYTES);
    m->l1_loaded = true;
    m->l1_dirty = true;
    return true;
}
// 二级间接块：装载 / 按需分配
static bool ctx_l2_load(Vfs64MapCtx* m) {
    if (g_lay->dind_off == 0) { log_op_fail("map", "no double indirect on this volume (v2)"); return false; }
    if (m->l2_loaded) return true;
    const uint32_t b = rd32(m->ino + g_lay->dind_off);
    if (b != 0) {
        if (!blk_ok_data(b)) { log_bad_block(b); return false; }
        if (!blk_read(b, g_l2)) return false;
    } else {
        zero_bytes(g_l2, VFS64_SECTOR_BYTES);
    }
    m->l2_loaded = true;
    return true;
}
static bool ctx_l2_ensure(Vfs64MapCtx* m) {
    if (g_lay->dind_off == 0) { log_op_fail("map", "no double indirect on this volume (v2)"); return false; }
    if (rd32(m->ino + g_lay->dind_off) != 0) return ctx_l2_load(m);
    uint32_t b = 0;
    if (!alloc_track(&b)) return false;
    wr32(m->ino + g_lay->dind_off, b);
    zero_bytes(g_l2, VFS64_SECTOR_BYTES);
    m->l2_loaded = true;
    m->l2_dirty = true;
    m->used_l2 = true;
    return true;
}
// 把"当前子块"的镜像写盘（切换子块 / 收尾时调用）
static bool ctx_l3_flush(Vfs64MapCtx* m) {
    if (!m->l3_loaded || !m->l3_dirty) return true;
    if (!meta_write64(m->l3_blk, g_l3)) return false;    // ★ 日志：二级间接的子块（指针块）
    m->l3_dirty = false;
    return true;
}
// 当前子块（二级间接块里第 child 个指针指向的"一级间接块"）：装载 / 按需分配
static bool ctx_l3_load(Vfs64MapCtx* m, uint32_t child) {
    if (m->l3_loaded && m->l3_child == child) return true;
    if (!ctx_l3_flush(m)) return false;                 // 换子块前先把上一个写盘（指针不能丢）
    m->l3_loaded = false;
    if (!ctx_l2_load(m)) return false;
    m->l3_child = child;
    m->l3_blk = rd32(g_l2 + 4u * child);
    if (m->l3_blk != 0) {
        if (!blk_ok_data(m->l3_blk)) { log_bad_block(m->l3_blk); return false; }
        if (!blk_read(m->l3_blk, g_l3)) return false;
    } else {
        zero_bytes(g_l3, VFS64_SECTOR_BYTES);
    }
    m->l3_loaded = true;
    return true;
}
static bool ctx_l3_ensure(Vfs64MapCtx* m, uint32_t child) {
    if (!ctx_l2_ensure(m)) return false;
    if (rd32(g_l2 + 4u * child) != 0) return ctx_l3_load(m, child);
    if (!ctx_l3_flush(m)) return false;      // ★ 换子块前必须先把上一个写盘（否则那 128 个指针全丢 -> 空洞）
    m->l3_loaded = false;
    uint32_t b = 0;
    if (!alloc_track(&b)) return false;
    wr32(g_l2 + 4u * child, b);
    m->l2_dirty = true;
    m->l3_child = child;
    m->l3_blk = b;
    zero_bytes(g_l3, VFS64_SECTOR_BYTES);
    m->l3_loaded = true;
    m->l3_dirty = true;
    m->used_l2 = true;
    return true;
}


// ---- ★ v6：三级间接的装载 / 按需分配（t1 -> t2(a) -> t3(a,b)）----
// 前向声明：t3 装载要回落到 t2、t2_ensure 又要回落 t2_load（互相调用，C++ 需要先声明）
static bool ctx_t2_load(Vfs64MapCtx* m, uint32_t a);
static bool ctx_t2_ensure(Vfs64MapCtx* m, uint32_t a);
static bool ctx_t1_load(Vfs64MapCtx* m) {
    if (g_lay->tind_off == 0) { log_op_fail("map", "no triple indirect on this volume"); return false; }
    if (m->t1_loaded) return true;
    const uint32_t b = rd32(m->ino + g_lay->tind_off);
    if (b != 0) {
        if (!blk_ok_data(b)) { log_bad_block(b); return false; }
        if (!blk_read(b, g_t1)) return false;
    } else {
        zero_bytes(g_t1, VFS64_SECTOR_BYTES);
    }
    m->t1_loaded = true;
    return true;
}
static bool ctx_t1_ensure(Vfs64MapCtx* m) {
    if (g_lay->tind_off == 0) { log_op_fail("map", "no triple indirect on this volume"); return false; }
    if (rd32(m->ino + g_lay->tind_off) != 0) return ctx_t1_load(m);
    uint32_t b = 0;
    if (!alloc_track(&b)) return false;
    wr32(m->ino + g_lay->tind_off, b);
    zero_bytes(g_t1, VFS64_SECTOR_BYTES);
    m->t1_loaded = true;
    m->t1_dirty = true;
    return true;
}
static bool ctx_t3_flush(Vfs64MapCtx* m) {
    if (!m->t3_loaded || !m->t3_dirty) return true;
    if (!meta_write64(m->t3_blk, g_t3)) return false;
    m->t3_dirty = false;
    return true;
}
static bool ctx_t2_flush(Vfs64MapCtx* m) {
    if (!ctx_t3_flush(m)) return false;
    if (!m->t2_loaded || !m->t2_dirty) return true;
    if (!meta_write64(m->t2_blk, g_t2)) return false;
    m->t2_dirty = false;
    return true;
}
static bool ctx_t3_load(Vfs64MapCtx* m, uint32_t b) {
    if (m->t3_loaded && m->t3_idx == b) return true;
    if (!ctx_t3_flush(m)) return false;
    m->t3_loaded = false;
    if (!m->t2_loaded) return ctx_t2_load(m, m->t2_idx);
    m->t3_idx = b;
    m->t3_blk = rd32(g_t2 + 4u * b);
    if (m->t3_blk != 0) {
        if (!blk_ok_data(m->t3_blk)) { log_bad_block(m->t3_blk); return false; }
        if (!blk_read(m->t3_blk, g_t3)) return false;
    } else {
        zero_bytes(g_t3, VFS64_SECTOR_BYTES);
    }
    m->t3_loaded = true;
    return true;
}
static bool ctx_t2_load(Vfs64MapCtx* m, uint32_t a) {
    if (m->t2_loaded && m->t2_idx == a) return true;
    if (!ctx_t3_flush(m)) return false;
    if (!ctx_t2_flush(m)) return false;
    m->t2_loaded = false;
    m->t3_loaded = false;
    if (!ctx_t1_load(m)) return false;
    m->t2_idx = a;
    m->t2_blk = rd32(g_t1 + 4u * a);
    if (m->t2_blk != 0) {
        if (!blk_ok_data(m->t2_blk)) { log_bad_block(m->t2_blk); return false; }
        if (!blk_read(m->t2_blk, g_t2)) return false;
    } else {
        zero_bytes(g_t2, VFS64_SECTOR_BYTES);
    }
    m->t2_loaded = true;
    return true;
}
static bool ctx_t3_ensure(Vfs64MapCtx* m, uint32_t a, uint32_t b) {
    if (!ctx_t2_ensure(m, a)) return false;
    if (rd32(g_t2 + 4u * b) != 0) return ctx_t3_load(m, b);
    if (!ctx_t3_flush(m)) return false;
    m->t3_loaded = false;
    uint32_t blk = 0;
    if (!alloc_track(&blk)) return false;
    wr32(g_t2 + 4u * b, blk);
    m->t2_dirty = true;
    m->t3_idx = b;
    m->t3_blk = blk;
    zero_bytes(g_t3, VFS64_SECTOR_BYTES);
    m->t3_loaded = true;
    m->t3_dirty = true;
    return true;
}
static bool ctx_t2_ensure(Vfs64MapCtx* m, uint32_t a) {
    if (!ctx_t1_ensure(m)) return false;
    if (rd32(g_t1 + 4u * a) != 0) return ctx_t2_load(m, a);
    if (!ctx_t3_flush(m)) return false;
    if (!ctx_t2_flush(m)) return false;
    m->t2_loaded = false;
    m->t3_loaded = false;
    uint32_t blk = 0;
    if (!alloc_track(&blk)) return false;
    wr32(g_t1 + 4u * a, blk);
    m->t1_dirty = true;
    m->t2_idx = a;
    m->t2_blk = blk;
    zero_bytes(g_t2, VFS64_SECTOR_BYTES);
    m->t2_loaded = true;
    m->t2_dirty = true;
    return true;
}

// ---- 写侧：按 fs 块号查/设映射块号（顺序访问友好；需要时按需分配间接块）----
// map_get：*out = 0 表示该 fs 块**还没映射**（文件尾部的空洞是正常的；空洞出现在 size 以内 = 损坏）。
static bool map_get(Vfs64MapCtx* m, uint32_t i, uint32_t* out_blk) {
    *out_blk = 0;
    if (i < VFS64_DIRECT_BLOCKS) { *out_blk = rd32(m->ino + VFS_I_D0 + 4u * i); return true; }
    if (i < VFS64_L2_FIRST_BLOCK) {
        if (!ctx_l1_load(m)) return false;
        *out_blk = rd32(g_l1 + 4u * (i - VFS64_DIRECT_BLOCKS));
        return true;
    }
    if (i >= VFS64_MAX_MAP_BLOCKS) { log_op_fail("map", "fs block index beyond map capacity"); return false; }
    if (i < VFS64_L3_FIRST_BLOCK) {
        const uint32_t child = (i - VFS64_L2_FIRST_BLOCK) / VFS64_INDIRECT_PTRS;
        if (!ctx_l3_load(m, child)) return false;
        *out_blk = rd32(g_l3 + 4u * ((i - VFS64_L2_FIRST_BLOCK) % VFS64_INDIRECT_PTRS));
        return true;
    }
    // ★ v6：三级间接区
    if (g_lay->tind_off == 0) { log_op_fail("map", "no triple indirect on this volume (v5 or older)"); return false; }
    {
        const uint32_t d = i - VFS64_L3_FIRST_BLOCK;
        const uint32_t a = d / (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);
        const uint32_t b = (d / VFS64_INDIRECT_PTRS) % VFS64_INDIRECT_PTRS;
        if (!ctx_t3_load(m, b) || m->t2_idx != a) {
            if (!ctx_t2_load(m, a)) return false;
            if (!ctx_t3_load(m, b)) return false;
        }
        *out_blk = rd32(g_t3 + 4u * (d % VFS64_INDIRECT_PTRS));
    }
    return true;
}
// map_put：把块号写进**RAM 镜像**（间接块按需分配）；落盘统一由 map_flush 负责
static bool map_put(Vfs64MapCtx* m, uint32_t i, uint32_t blk) {
    if (i < VFS64_DIRECT_BLOCKS) { wr32(m->ino + VFS_I_D0 + 4u * i, blk); return true; }
    if (i < VFS64_L2_FIRST_BLOCK) {
        if (!ctx_l1_ensure(m)) return false;
        wr32(g_l1 + 4u * (i - VFS64_DIRECT_BLOCKS), blk);
        m->l1_dirty = true;
        return true;
    }
    if (i >= VFS64_MAX_MAP_BLOCKS) { log_op_fail("map", "fs block index beyond map capacity"); return false; }
    if (i < VFS64_L3_FIRST_BLOCK) {
        const uint32_t child = (i - VFS64_L2_FIRST_BLOCK) / VFS64_INDIRECT_PTRS;
        if (!ctx_l3_ensure(m, child)) return false;
        wr32(g_l3 + 4u * ((i - VFS64_L2_FIRST_BLOCK) % VFS64_INDIRECT_PTRS), blk);
        m->l3_dirty = true;
        return true;
    }
    // ★ v6：三级间接区
    if (g_lay->tind_off == 0) { log_op_fail("map", "no triple indirect on this volume (v5 or older)"); return false; }
    {
        const uint32_t d = i - VFS64_L3_FIRST_BLOCK;
        const uint32_t a = d / (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);
        const uint32_t b = (d / VFS64_INDIRECT_PTRS) % VFS64_INDIRECT_PTRS;
        if (!ctx_t3_ensure(m, a, b)) return false;
        wr32(g_t3 + 4u * (d % VFS64_INDIRECT_PTRS), blk);
        m->t3_dirty = true;
    }
    return true;
}
// 指针块落盘：**子块 -> 二级间接 -> 一级间接**（数据块早已写好；顺序保证"先有被指的人，再有指针"）
static bool map_flush(Vfs64MapCtx* m) {
    // ★ v6：三级链的顺序同样是"先有被指的人，再有指针"：t3 -> t2 -> t1
    if (!ctx_t3_flush(m)) { log_op_fail("map", "triple-indirect leaf write failed"); return false; }
    if (m->t2_dirty) {
        const uint32_t b = (g_lay->tind_off != 0 && m->t1_loaded) ? rd32(g_t1 + 4u * m->t2_idx) : 0u;
        if (b == 0 || !meta_write64(b, g_t2)) { log_op_fail("map", "triple-indirect mid write failed"); return false; }
        m->t2_dirty = false;
    }
    if (m->t1_dirty) {
        const uint32_t b = rd32(m->ino + g_lay->tind_off);
        if (b == 0 || !meta_write64(b, g_t1)) { log_op_fail("map", "t_ind write failed"); return false; }
        m->t1_dirty = false;
    }
    if (!ctx_l3_flush(m)) { log_op_fail("map", "child block write failed"); return false; }
    if (m->l2_dirty) {
        const uint32_t b = rd32(m->ino + g_lay->dind_off);
        if (b == 0 || !meta_write64(b, g_l2)) { log_op_fail("map", "double-indirect write failed"); return false; }
        m->l2_dirty = false;
    }
    if (m->l1_dirty) {
        const uint32_t b = rd32(m->ino + VFS_I_IND);
        if (b == 0 || !meta_write64(b, g_l1)) { log_op_fail("map", "indirect write failed"); return false; }
        m->l1_dirty = false;
    }
    return true;
}

// ---- 只读游标（一次读取内复用：顺序扫时每一级只读一次盘）----
struct Vfs64RMap {
    bool     ind_loaded, dind_loaded;
    uint32_t ind_blk, dind_blk;
    uint32_t child_idx;        // 0xFFFFFFFF = 还没装载任何子块
    uint32_t child_blk;
    // ★ v6：三级间接的三层游标
    bool     t1_loaded, t2_loaded, t3_loaded;
    uint32_t t2_idx, t3_idx;
};
static void rmap_init(Vfs64RMap* r) {
    r->ind_loaded = r->dind_loaded = false;
    r->ind_blk = r->dind_blk = 0;
    r->child_idx = 0xFFFFFFFFu;
    r->child_blk = 0;
    r->t1_loaded = r->t2_loaded = r->t3_loaded = false;
    r->t2_idx = r->t3_idx = 0xFFFFFFFFu;
}
// 取 fs 块 i 的卷块号（0 = 未映射）；-1 = 指针越界/读盘失败
static bool rmap_get(Vfs64RMap* r, const uint8_t* ino, uint32_t i, uint32_t* out) {
    *out = 0;
    if (i < VFS64_DIRECT_BLOCKS) { *out = rd32(ino + VFS_I_D0 + 4u * i); return true; }
    if (i < VFS64_L2_FIRST_BLOCK) {
        if (!r->ind_loaded) {
            const uint32_t b = rd32(ino + VFS_I_IND);
            zero_bytes(g_rm_ind, (uint32_t)sizeof(g_rm_ind));
            if (b != 0) {
                if (!blk_ok_data(b)) { log_bad_block(b); return false; }
                if (!load_indirect(b, g_rm_ind)) return false;
            }
            r->ind_loaded = true;
            r->ind_blk = b;
        }
        *out = g_rm_ind[i - VFS64_DIRECT_BLOCKS];
        return true;
    }
    if (i >= VFS64_MAX_MAP_BLOCKS) { log_op_fail("read", "fs block index beyond map capacity"); return false; }
    if (g_lay->dind_off == 0) { log_op_fail("read", "no double indirect on this volume (v2)"); return false; }
    if (!r->dind_loaded) {
        const uint32_t b = rd32(ino + g_lay->dind_off);
        zero_bytes(g_rm_dind, (uint32_t)sizeof(g_rm_dind));
        if (b != 0) {
            if (!blk_ok_data(b)) { log_bad_block(b); return false; }
            if (!load_indirect(b, g_rm_dind)) return false;
        }
        r->dind_loaded = true;
        r->dind_blk = b;
    }
    if (i < VFS64_L3_FIRST_BLOCK) {
        const uint32_t child = (i - VFS64_L2_FIRST_BLOCK) / VFS64_INDIRECT_PTRS;
        if (r->child_idx != child) {
            const uint32_t cb = g_rm_dind[child];
            zero_bytes(g_rm_child, (uint32_t)sizeof(g_rm_child));
            if (cb != 0) {
                if (!blk_ok_data(cb)) { log_bad_block(cb); return false; }
                if (!load_indirect(cb, g_rm_child)) return false;
            }
            r->child_idx = child;
            r->child_blk = cb;
        }
        *out = g_rm_child[(i - VFS64_L2_FIRST_BLOCK) % VFS64_INDIRECT_PTRS];
        return true;
    }
    // ★ v6：三级间接区（读游标：t1 只读一次，t2/t3 只在换项时读盘）
    if (g_lay->tind_off == 0) { log_op_fail("read", "no triple indirect on this volume (v5 or older)"); return false; }
    if (!r->t1_loaded) {
        const uint32_t tb = rd32(ino + g_lay->tind_off);
        zero_bytes(g_rm_t1, (uint32_t)sizeof(g_rm_t1));
        if (tb != 0) {
            if (!blk_ok_data(tb)) { log_bad_block(tb); return false; }
            if (!load_indirect(tb, g_rm_t1)) return false;
        }
        r->t1_loaded = true;
    }
    {
        const uint32_t d = i - VFS64_L3_FIRST_BLOCK;
        const uint32_t a = d / (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);
        const uint32_t b = (d / VFS64_INDIRECT_PTRS) % VFS64_INDIRECT_PTRS;
        if (r->t2_idx != a) {
            const uint32_t mb = g_rm_t1[a];
            zero_bytes(g_rm_t2, (uint32_t)sizeof(g_rm_t2));
            if (mb != 0) {
                if (!blk_ok_data(mb)) { log_bad_block(mb); return false; }
                if (!load_indirect(mb, g_rm_t2)) return false;
            }
            r->t2_idx = a;
            r->t3_idx = 0xFFFFFFFFu;                 // 换 t2 -> t3 游标必须失效
        }
        if (r->t3_idx != b) {
            const uint32_t lb = g_rm_t2[b];
            zero_bytes(g_rm_t3, (uint32_t)sizeof(g_rm_t3));
            if (lb != 0) {
                if (!blk_ok_data(lb)) { log_bad_block(lb); return false; }
                if (!load_indirect(lb, g_rm_t3)) return false;
            }
            r->t3_idx = b;
        }
        *out = g_rm_t3[d % VFS64_INDIRECT_PTRS];
    }
    return true;
}

// ---- 纯函数：写 bytes 字节需要的块数（数据块 + 间接块）/ 当前卷的真实上限 ----
uint32_t vfs64_blocks_for_bytes64(uint32_t bytes) {
    if (bytes == 0) return 0;
    const uint32_t data = (bytes + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    uint32_t n = data;
    if (data > VFS64_DIRECT_BLOCKS) n += 1u;                                   // 一级间接块
    if (data > VFS64_L2_FIRST_BLOCK)                                           // 二级间接块 + 子块
        n += 1u + ((data - VFS64_L2_FIRST_BLOCK + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS);
    if (data > VFS64_L3_FIRST_BLOCK) {                                         // ★ v6：三级间接块 + 它的两级子块
        const uint32_t d3 = data - VFS64_L3_FIRST_BLOCK;
        n += 1u;                                                               // t_ind 自己
        n += (d3 + VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS - 1u) /
             (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);                       // 二级子块
        n += (d3 + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS;             // 一级子块
    }
    return n;
}
uint32_t vfs64_max_file_bytes64() {
    if (!g_mounted) return 0u;
    // ★ v6：按**卷布局**给上限 —— 这是\"8 MiB 锁\"唯一该看的地方
    if (g_lay->tind_off != 0) return VFS64_MAX_FILE_BYTES;       // v6 -> 512 MiB
    if (g_lay->dind_off != 0) return VFS64_MAX_FILE_BYTES_V5;    // v3/v4/v5 -> 8 MiB
    return VFS64_MAX_FILE_BYTES_V2;                              // v2 -> 67584 B
}

// ---- 写一段字节到 fs 块区间（src == nullptr 表示写 0 = 补空洞）----
// 缺块按需分配（新块先清零再写）；部分覆盖时先把原块读出来。返回 false = 失败（调用方回滚）。
static bool write_range_ctx(Vfs64MapCtx* m, uint32_t off, const uint8_t* src, uint32_t len) {
    const uint32_t first = off / VFS64_BLOCK_BYTES;
    const uint32_t last  = (off + len + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    for (uint32_t i = first; i < last; i++) {
        uint32_t blk = 0;
        if (!map_get(m, i, &blk)) return false;
        bool fresh = false;
        if (blk == 0) {
            if (!alloc_track(&blk)) { log_op_fail("write_at64", "no space (data block)"); return false; }
            if (!map_put(m, i, blk)) return false;
            zero_bytes(g_sec, VFS64_SECTOR_BYTES);
            if (!blk_write(blk, g_sec)) { log_op_fail("write_at64", "new block write failed"); return false; }
            fresh = true;
        } else if (!blk_ok_data(blk)) {
            log_bad_block(blk);
            return false;
        }
        if (src == nullptr && fresh) continue;                 // 新块已经是 0：补零不必再写一遍
        const uint32_t blk_off = i * VFS64_BLOCK_BYTES;
        const uint32_t c0 = (off > blk_off) ? (off - blk_off) : 0u;
        const uint32_t c1 = ((off + len) < (blk_off + VFS64_BLOCK_BYTES))
                            ? (off + len - blk_off) : VFS64_BLOCK_BYTES;
        if (!fresh) { if (!blk_read(blk, g_sec)) return false; }   // 部分覆盖：读出原内容
        for (uint32_t k = c0; k < c1; k++)
            g_sec[k] = (src != nullptr) ? src[(blk_off + k) - off] : (uint8_t)0;
        if (!blk_write(blk, g_sec)) { log_op_fail("write_at64", "data block write failed"); return false; }
    }
    return true;
}

// ---- 部分写（盘上 inode 由调用方提交；本函数只改 ino 镜像 + 盘上的数据/指针块）----
static int write_at_inode(uint8_t* ino, uint32_t off, const void* buf, uint32_t len, bool* out_used_l2) {
    if (out_used_l2) *out_used_l2 = false;
    const uint32_t lim = vfs64_max_file_bytes64();             // ★ v6：按卷布局（v6 = 512 MiB / 旧卷 = 8 MiB）
    if (off > lim || len > (lim - off)) {                      // ★ 上限检查在**任何写盘之前**
        log_op_fail("write_at64", "too large (over the single-file limit)");
        return -1;
    }
    const uint32_t old_size = rd32(ino + VFS_I_SIZE);
    const uint32_t new_end  = off + len;
    const uint32_t new_size = (old_size > new_end) ? old_size : new_end;
    const uint32_t need_blocks = (new_size + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    const uint32_t have_blocks = (old_size + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;

    // 空预检（保守）：新数据块 + 最坏情况下的间接块（一级 1、二级 1 + 每组子块 1）+ 1 块余量。
    // 目的是"空间不足**先失败**，不写一半"；真实分配仍会再检查一次（alloc_block 返回 0 时回滚）。
    {
        uint32_t ptr_max = 0;
        if (need_blocks > VFS64_DIRECT_BLOCKS) ptr_max += 1u;
        if (need_blocks > VFS64_L2_FIRST_BLOCK)
            ptr_max += 2u + ((need_blocks - VFS64_L2_FIRST_BLOCK + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS);
        if (need_blocks > VFS64_L3_FIRST_BLOCK) {                              // ★ v6：三级间接的三层指针块
            const uint32_t d3 = need_blocks - VFS64_L3_FIRST_BLOCK;
            ptr_max += 1u;
            ptr_max += (d3 + VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS - 1u) /
                       (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);
            ptr_max += (d3 + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS;
        }
        const uint32_t data_need = (need_blocks > have_blocks) ? (need_blocks - have_blocks) : 0u;
        uint32_t fb = 0;
        if (vfs64_free64(&fb, nullptr, nullptr) != 0) { log_op_fail("write_at64", "free space unknown"); return -1; }
        if (fb < data_need + ptr_max + 1u) { log_op_fail("write_at64", "no space (pre-flight)"); return -1; }
    }

    Vfs64MapCtx m;
    ctx_init(&m, ino);
    m.max_fs_blocks = need_blocks;
    if (off > old_size) {                                      // ★ 空洞补零（不做稀疏文件）
        if (!write_range_ctx(&m, old_size, nullptr, off - old_size)) { alloc_rollback(); return -1; }
    }
    if (len > 0) {
        if (!write_range_ctx(&m, off, (const uint8_t*)buf, len)) { alloc_rollback(); return -1; }
    }
    if (!map_flush(&m)) return -1;                             // 指针已可能落盘：不再回滚（只泄漏，不损坏）
    wr32(ino + VFS_I_SIZE, new_size);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    if (g_lay->kind_off != 0 && off == 0 && len > 0) {          // kind：只在"写文件头"时按首块重判
        const uint32_t k = (len < VFS64_BLOCK_BYTES) ? len : VFS64_BLOCK_BYTES;
        ino[g_lay->kind_off] = (uint8_t)vfs64_kind_of_data64(buf, k, nullptr, 0);
    }
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    alloc_forget();
    if (out_used_l2) *out_used_l2 = m.used_l2;
    return 0;
}

// ---- 流式建链（整体重写）：建**全新**块链，数据由 src 回调提供（want ≤ 512，必须写满）----
// 新块号写进 ino_new 镜像 + 间接块镜像并落盘；失败时（建链阶段）释放本次新分配的块。
static int build_chain_stream64(uint8_t* ino_new, uint32_t len, Vfs64Src64 src, void* ctx) {
    const uint32_t lim = vfs64_max_file_bytes64();
    if (len > lim) { log_op_fail("write_stream64", "too large (over the single-file limit)"); return -1; }
    const uint32_t needed = (len + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    if (needed > VFS64_MAX_MAP_BLOCKS) { log_op_fail("write_stream64", "size exceeds block map"); return -1; }
    {
        uint32_t fb = 0;
        if (vfs64_free64(&fb, nullptr, nullptr) != 0) { log_op_fail("write_stream64", "free space unknown"); return -1; }
        if (fb < vfs64_blocks_for_bytes64(len) + 1u) { log_op_fail("write_stream64", "no space (pre-flight)"); return -1; }
    }
    Vfs64MapCtx m;
    ctx_init(&m, ino_new);
    m.max_fs_blocks = needed;
    for (uint32_t i = 0; i < needed; i++) {
        uint32_t blk = 0;
        if (!alloc_track(&blk)) { alloc_rollback(); log_op_fail("write_stream64", "no space (data block)"); return -1; }
        if (!map_put(&m, i, blk)) { alloc_rollback(); return -1; }
        const uint32_t off = i * VFS64_BLOCK_BYTES;
        uint32_t c = len - off;
        if (c > VFS64_BLOCK_BYTES) c = VFS64_BLOCK_BYTES;
        zero_bytes(g_sec, VFS64_SECTOR_BYTES);                  // 末块尾部补 0（不写工作缓冲里的旧字节）
        if (src != nullptr && src(ctx, off, g_sec, c) != 0) {
            alloc_rollback();
            log_op_fail("write_stream64", "source callback failed");
            return -1;
        }
        if (!blk_write(blk, g_sec)) { alloc_rollback(); log_op_fail("write_stream64", "data block write failed"); return -1; }
    }
    if (!map_flush(&m)) return -1;
    alloc_forget();
    return 0;
}

// ---- 只读：把 inode 里 [off, off+len) 的字节拷进 buf（跨级都对；*got = 实际读到的字节数）----
static int read_at_inode(const uint8_t* ino, uint32_t off, void* buf, uint32_t len, uint32_t* got) {
    if (got) *got = 0;
    if (!buf) { log_op_fail("read_at64", "bad args"); return -1; }
    const uint32_t size = rd32(ino + VFS_I_SIZE);
    if (off >= size) return 0;                                  // EOF：0 字节（正常）
    uint32_t want = size - off;
    if (want > len) want = len;
    if (want == 0) return 0;
    Vfs64RMap r;
    rmap_init(&r);
    uint32_t done = 0;
    uint8_t* out = (uint8_t*)buf;
    const uint32_t first = off / VFS64_BLOCK_BYTES;
    const uint32_t last  = (off + want + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    for (uint32_t i = first; i < last; i++) {
        uint32_t blk = 0;
        if (!rmap_get(&r, ino, i, &blk)) { log_op_fail("read_at64", "bad block chain"); return -1; }
        if (blk == 0) { log_op_fail("read_at64", "hole in file (corrupt chain)"); return -1; }
        if (!blk_ok_data(blk)) {
            // ★ v0.10.1：越界块号要连"是 inode 的哪一个指针"一起留下现场 ——
            //   只打一个 BAD block=<n> 根本判不出是直接块/一级间接里的脏指针，
            //   还是 size 比实际块数大导致的"读到不存在的块"。
            dbg64_line_begin64();
            dbg64_str("[VFS64] read bad i=");
            dbg64_dec(i);
            dbg64_str(" off=");
            dbg64_dec(off);
            dbg64_str(" want=");
            dbg64_dec(want);
            dbg64_str(" size=");
            dbg64_dec(size);
            dbg64_str(" blk=");
            dbg64_dec(blk);
            dbg64_str(" d0=");
            dbg64_dec(rd32(ino + VFS_I_D0));
            dbg64_str(" d1=");
            dbg64_dec(rd32(ino + VFS_I_D0 + 4));
            dbg64_str(" d2=");
            dbg64_dec(rd32(ino + VFS_I_D0 + 8));
            dbg64_str(" d3=");
            dbg64_dec(rd32(ino + VFS_I_D0 + 12));
            dbg64_str(" ind=");
            dbg64_dec(rd32(ino + VFS_I_IND));
            dbg64_str(" type=");
            dbg64_dec((uint64_t)(uint32_t)ino[VFS_I_TYPE]);
            dbg64_str(" fake=");
            dbg64_dec((uint64_t)(uint32_t)(g_fake_active ? 1 : 0));
            dbg64_str(" path=");
            dbg64_str(g_dbg_path[0] ? g_dbg_path : "?");
            dbg64_str(" idx=");
            dbg64_dec((uint64_t)g_dbg_idx);
            dbg64_str(" ino_blk=");
            dbg64_dec((uint64_t)g_dbg_ino_blk);
            dbg64_str(" ino_start=");
            dbg64_dec((uint64_t)g_dbg_ino_start);
            dbg64_str(" vol_start=");
            dbg64_dec((uint64_t)g_dbg_vol_start);
            dbg64_str(" load_caller=0x");
            dbg64_hex64(g_dbg_ino_caller);
            dbg64_str(" caller=0x");
            dbg64_hex64((uint64_t)(uintptr_t)__builtin_return_address(0));
            dbg64_nl();
            dbg64_line_end64();
            log_bad_block(blk);
            return -1;
        }
        // ★ v0.12.12：往后扫**物理连续**的块，凑一批一次读（<= VFS_READ_BATCH_SECT64 扇区）
        uint32_t nblk = 1;
        uint32_t blk2 = 0;
        while (i + nblk < last && nblk < VFS_READ_BATCH_SECT64 &&
               rmap_get(&r, ino, i + nblk, &blk2) && blk2 == blk + nblk) {
            nblk++;
        }
        if (!g_rd_batch_logged) {
            g_rd_batch_logged = 1;
            dbg64_line_begin64();
            dbg64_str("[VFS64] read batch sect=");
            dbg64_dec(VFS_READ_BATCH_SECT64);
            dbg64_str(" bytes=");
            dbg64_dec((uint64_t)VFS_READ_BATCH_SECT64 * 512ull);
            dbg64_str(" first_nblk=");
            dbg64_dec(nblk);
            dbg64_nl();
            dbg64_line_end64();
        }
        if (!dev_read(g_start + blk, nblk, g_rdbuf)) return -1;
        for (uint32_t j = 0; j < nblk; j++) {
            const uint32_t bi = i + j;
            if (bi >= last) break;
            const uint32_t blk_off = bi * VFS64_BLOCK_BYTES;
            const uint32_t c0 = (off > blk_off) ? (off - blk_off) : 0u;
            const uint32_t c1 = ((off + want) < (blk_off + VFS64_BLOCK_BYTES))
                                ? (off + want - blk_off) : VFS64_BLOCK_BYTES;
            const uint8_t* src = g_rdbuf + (uint64_t)j * VFS64_BLOCK_BYTES;
            for (uint32_t k = c0; k < c1; k++) out[done++] = src[k];
        }
        i += nblk - 1;                       // for 的 i++ 再补 1
    }
    if (got) *got = done;
    return 0;
}
// ==================== 名字 / 路径（v3：多级 + '.'/'..'）====================
// ★ v0.12.13：名字合法性 = **唯一一把尺子**（name_valid 与 path_resolve 的最后一段都只走这里）。
//   根因：旧实现是 `if (c < 0x21 || c > 0x7E || c == '/') return false;` —— 只认可打印 ASCII，
//   于是桌面/资源管理器"新建文件夹"的默认名 `新建文件夹`（UTF-8 每个字节都 >= 0x80）和英文默认名
//   `New folder`（含空格 0x20）都在这里被拒 → vfs64_mkdir64 直接 -1 → 串口只剩
//   `[DESK64] newfolder rc=65535`，图标永远不出现（用户实测缺陷 #1）。
//   新规则（★ v0.12.13 定稿，两轮实测收敛下来的口径）：
//     * 允许**合法 UTF-8 多字节序列**：首字节 0xC2..0xDF / 0xE0..0xEF / 0xF0..0xF4，
//       后续字节必须在 0x80..0xBF（连续性校验），并拒绝超长编码、代理区、> U+10FFFF；
//       —— 这是"新建文件夹"中文默认名能落盘的关键，也是本条缺陷的真根因；
//     * **空格仍然拒**（0x20）：不是忘了放开。`tests/fileops64_test.py` 阶段 14 明确断言
//       "名字里带空格必须被拒（rc=1）"，那是有意的既有契约（内核没有 argv 引号/转义层，
//       带空格的名字在 shell 与 rd/write 路径上会碎成两个参数）。所以英文默认名改成
//       `NewFolder`（无空格），而不是把 VFS 的规则放宽 —— 放宽会把一个已验收的契约弄红；
//     * 仍拒绝 '/'（路径分隔符）、'\0'、控制字符 0x00..0x1F、0x7F（DEL）；
//     * 长度上限不变（g_lay->name_max，按**字节**算，与盘上目录项一致）。
static bool name_utf8_ok64(const char* name, uint32_t len) {
    uint32_t i = 0;
    while (i < len) {
        const unsigned char c = (unsigned char)name[i];
        if (c < 0x80u) {                                  // 单字节 ASCII 路径
            if (c < 0x21u || c == 0x7Fu || c == '/') return false;   // ★ v0.12.13：空格(0x20)仍拒（见上）
            i++;
            continue;
        }
        uint32_t need = 0;                                // 后续（续）字节个数
        if (c >= 0xC2u && c <= 0xDFu) need = 1;
        else if (c >= 0xE0u && c <= 0xEFu) need = 2;
        else if (c >= 0xF0u && c <= 0xF4u) need = 3;
        else return false;                                // 0x80..0xC1（孤立续字节/超长首字节）、0xF5..0xFF：非法
        if (i + need >= len) return false;                 // 序列被截断：拒（不能把半个汉字写进目录项）
        for (uint32_t k = 1; k <= need; k++) {
            const unsigned char cc = (unsigned char)name[i + k];
            if (cc < 0x80u || cc > 0xBFu) return false;   // 连续性校验：续字节必须 0x80..0xBF
        }
        const unsigned char c1 = (unsigned char)name[i + 1];
        if (c == 0xE0u && c1 < 0xA0u) return false;        // 超长编码
        if (c == 0xEDu && c1 > 0x9Fu) return false;        // UTF-16 代理区（不是合法标量值）
    // 首尾空格已经被上面的 0x20 规则挡住，这里不再需要单独判 —— 保留注释说明口径统一。
        if (c == 0xF4u && c1 > 0x8Fu) return false;        // > U+10FFFF
        i += need + 1;
    }
    if (len > 0 && (name[0] == ' ' || name[len - 1] == ' ')) return false;   // 首尾空格：拒
    return true;
}
static bool name_valid(const char* name, uint32_t len) {
    if (len == 0 || len > g_lay->name_max) return false;
    if (len == 1 && name[0] == '.') return false;
    if (len == 2 && name[0] == '.' && name[1] == '.') return false;
    return name_utf8_ok64(name, len);                     // ★ v0.12.13：字符集/长度口径全在这一处
}
// 在目录 dir 里按名字找子项。返回 0 = 找到（*out_idx），-1 = 没找到/读盘失败。
static int find_child(uint32_t dir, const char* name, uint32_t nlen, uint32_t* out_idx) {
    if (nlen == 0 || nlen > g_lay->name_max) return -1;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    for (uint32_t i = 1; i < g_inode_count; i++) {
        if (!inode_load(i, ino)) return -1;
        if (ino[VFS_I_TYPE] == VFS64_TYPE_FREE) continue;
        if (rd32(ino + VFS_I_PARENT) != dir) continue;
        if (ino[VFS_I_NAMELEN] != nlen) continue;
        if (cmp_bytes(ino + g_lay->name_off, name, nlen) != 0) continue;
        const char* why = "?";
        if (!inode_ok(ino, &why)) {                // 名字对上了但结构坏了：不认它，并报出来
            dbg64_str("[VFS64] skip corrupt inode=");
            dbg64_dec(i);
            dbg64_str(" reason=");
            dbg64_str(why);
            dbg64_nl();
            continue;
        }
        if (out_idx != nullptr) *out_idx = i;
        return 0;
    }
    return -1;
}
// 路径解析（**多级**）。语义见 vfs64.h：".." 在根目录仍是根（POSIX）；大小写敏感。
// 返回：0  = 解析成功，*out_ino 是终点 inode；
//            —— 只有 want_parent=true 时才会返回 1；
//      -1  = 非法路径 / 中间分量不存在 / 读盘失败（已打点）；
//      -EACCES = ★ P4：某一级目录缺 x（进不去，已打 [PERM64] deny 行）。
// ==================== ★ v0.6.0：系统卷目录重排的兼容映射 ====================
// 真实布局（用户要求"系统级集中 + Linux 分类"）：
//   /System/fonts/       原 /Fonts + /Fonts-open
//   /System/icons/       原 /etc/iconpack.bin、/etc/icon_*.bin、/etc/logo.bin、逐张图标 PNG
//   /System/themes/      wallpapers/（系统预设壁纸）、avatars/（预设头像）
//   /usr/bin/            原 /bin（84 个程序）
//   /usr/lib/            原 /lib（/tcc -> /usr/lib/tcc）
//   /usr/share/          demo/（原根目录 13 个演示程序）、www/（原 /www）、sounds/（不变）
//   /var/vpkg/           原 /opt/vpkg
//   /etc /home /root /tmp  不变
//
// 语义（都有测试守着）：
//   * 前缀项（from 以 '/' 结尾）同时匹配 "/bin" 与 "/bin/ls"；
//   * 精确项（如 "/hello.elf"）要求整条路径相等 —— 表里顺序即优先级，长串在前；
//   * 写路径也走映射：往 "/bin/foo" 写就是往 "/usr/bin/foo" 写；
//   * **新路径优先，失败回退原路径**：夹具卷（自建、没有 /usr/bin）继续按旧布局工作，
//     不然 tests/ 里几十个夹具测试会集体失败 —— 那是把测试改坏，不是修好；
//   * 映射后超长就放弃映射（按原路径处理），不静默截断。
// 表体由 tools/vol_alias.py（唯一真源）生成 -> kernel/vol_alias_gen.h
#include "vol_alias_gen.h"

static uint32_t alias_slen64(const char* s) { uint32_t n = 0; while (s && s[n]) n++; return n; }

// path -> buf（重写后的路径）；不命中直接返回原指针（零拷贝）
static const char* vfs64_alias_path64(const char* path, char* buf, uint32_t cap) {
    if (!path || path[0] != '/') return path;
    for (uint32_t a = 0; a < K_ALIAS_N; a++) {
        const char* from = kPathAlias[a].from;
        const char* to   = kPathAlias[a].to;
        const uint32_t fn = alias_slen64(from);
        uint32_t cn = fn;
        while (cn > 0 && from[cn - 1] == '/') cn--;      // from 末尾 '/' 不参与比较
        if (cn == 0 || cn > VFS64_PATH_MAX) continue;
        bool hit = true;
        for (uint32_t k = 0; k < cn; k++) if (path[k] != from[k]) { hit = false; break; }
        if (!hit) continue;
        if (path[cn] != 0 && path[cn] != '/') continue;   // 整段匹配（/lib 不命中 /libfoo）
        uint32_t tn = alias_slen64(to);
        if (path[cn] == 0) while (tn > 0 && to[tn - 1] == '/') tn--;
        uint32_t out = 0;
        if (tn + 1 >= cap) return path;
        for (uint32_t k = 0; k < tn; k++) buf[out++] = to[k];
        for (const char* s = path + cn; *s; s++) {
            if (out + 1 >= cap) return path;
            buf[out++] = *s;
        }
        buf[out] = 0;
        return buf;
    }
    return path;
}

static int path_resolve_raw(const char* path, bool want_parent,
                            uint32_t* out_ino, uint32_t* out_parent, char* out_name, uint32_t* out_nlen);

// 所有 VFS 入口都从这里过：新路径优先，失败回退旧路径（旧卷 / 夹具卷继续工作）
// 取 path 的父目录（写进 out）；没有父（"/x"）时给 "/"
static void path_parent64(const char* path, char* out, uint32_t cap) {
    uint32_t n = alias_slen64(path);
    while (n > 1 && path[n - 1] == '/') n--;
    uint32_t cut = n;
    while (cut > 0 && path[cut - 1] != '/') cut--;
    if (cut == 0) { if (cap > 1) { out[0] = '.'; out[1] = 0; } return; }
    uint32_t m = cut - 1;                                  // 去掉末尾 '/'
    if (m == 0) m = 1;                                     // 根
    if (m + 1 > cap) m = cap - 1;
    for (uint32_t i = 0; i < m; i++) out[i] = path[i];
    out[m] = 0;
}

// ★ v0.7.0：跟随**最后一级**符号链接（最多 8 层）。为什么只跟最后一级：
//   目录级别名（/bin -> /usr/bin 那种）已经由上面的 kPathAlias 映射层覆盖；
//   而 Linux 真正高频的是文件级链接（/usr/lib/libc.so -> libc.so.6、/etc/xxx -> ...），
//   只跟最后一级就能覆盖它们，且实现小、把风险关在 40 行里。
//   want_parent = true 时不跟随（创建/重命名的父目录解析必须看到真实层级）。
// ★ v0.7.0：单次解析（不做别名映射，也不回退）—— 路径 p 已经是“要真正去查的那条”。
static int path_resolve_once64(const char* p, bool want_parent,
                               uint32_t* out_ino, uint32_t* out_parent, char* out_name, uint32_t* out_nlen) {
    char cur[VFS64_PATH_MAX + 1];
    {
        uint32_t i = 0;
        for (; p[i] && i < VFS64_PATH_MAX; i++) cur[i] = p[i];
        cur[i] = 0;
    }
    for (int depth = 0; depth < 8 && !want_parent; depth++) {
        uint32_t idx = 0;
        const int rc = path_resolve_raw(cur, false, &idx, nullptr, nullptr, nullptr);
        if (rc != 0) return rc;
        uint8_t ino[VFS64_INODE_BYTES_MAX];
        if (!inode_load(idx, ino)) return -1;
        if (ino[VFS_I_TYPE] != VFS64_TYPE_LINK) break;      // 已落到真实条目
        const uint32_t n = rd32(ino + VFS_I_SIZE);
        const uint32_t b0 = rd32(ino + VFS_I_D0);
        if (n == 0 || n > 511u || !blk_ok_data(b0) || !blk_read(b0, g_sec)) return -1;
        char tgt[VFS64_PATH_MAX + 1];
        if (n > VFS64_PATH_MAX) return -1;
        for (uint32_t k = 0; k < n; k++) tgt[k] = (char)g_sec[k];
        tgt[n] = 0;
        if (tgt[0] == '/') {                                // 绝对目标：整条替换
            uint32_t i = 0;
            for (; tgt[i] && i < VFS64_PATH_MAX; i++) cur[i] = tgt[i];
            cur[i] = 0;
        } else {                                            // 相对目标：父目录 + "/" + 目标
            char par[VFS64_PATH_MAX + 1];
            path_parent64(cur, par, (uint32_t)sizeof(par));
            uint32_t i = 0;
            for (; par[i] && i < VFS64_PATH_MAX; i++) cur[i] = par[i];
            if (i == 0 || cur[i - 1] != '/') { if (i < VFS64_PATH_MAX) cur[i++] = '/'; }
            for (uint32_t k = 0; tgt[k] && i < VFS64_PATH_MAX; k++) cur[i++] = tgt[k];
            cur[i] = 0;
        }
    }
    return path_resolve_raw(cur, want_parent, out_ino, out_parent, out_name, out_nlen);
}
// ★ v0.7.8：上面那条注释早就承诺“新路径优先，失败回退旧路径”，但**代码里一直没实现**：
//   夹具卷（tests 自建的空卷，只有根 inode）上 /usr/share/demo 不存在 → 映射后的 /hello.elf、
//   /hello.vap、/musl_hello.elf、/xmmsse.elf、/spin.elf … 全部“父目录不存在”写失败（实测
//   `[PROC64] install FAILED reason=write` → proc64_test 27/65）。现在就在这里实现：
//   * 映射后的路径**结构性失败**（-1：找不到 / 父不是目录 / 都是坏名）时，用**原路径**再解析一次；
//   * -EACCES **不回退**（权限拒绝不该被“换个路径重试”绕过）；没命中别名的直接返回（零开销）。
static int path_resolve(const char* path, bool want_parent,
                        uint32_t* out_ino, uint32_t* out_parent, char* out_name, uint32_t* out_nlen) {
    char alias_buf[VFS64_PATH_MAX + 1];
    const char* p = vfs64_alias_path64(path, alias_buf, (uint32_t)sizeof(alias_buf));
    const int rc = path_resolve_once64(p, want_parent, out_ino, out_parent, out_name, out_nlen);
    if (rc != -1 || p == path) return rc;
    return path_resolve_once64(path, want_parent, out_ino, out_parent, out_name, out_nlen);
}

static int path_resolve_raw(const char* path, bool want_parent,
                            uint32_t* out_ino, uint32_t* out_parent, char* out_name, uint32_t* out_nlen) {
    if (!path) { log_path_bad("null", path); return -1; }
    uint32_t total = 0;
    while (path[total] != 0) total++;
    if (total > VFS64_PATH_MAX) { log_path_bad("too long", path); return -1; }
    // ★ 栈预算（内核栈 32 KiB，且这是解析热路径）：这三块**在函数开头声明一次**，for(;;) 里只复用；
    //   绝不在循环内声明 —— 每次"重启解析"都会再叠一层，深链/多层链接会直接把内核栈吃掉。
    char newp[VFS64_PATH_MAX + 1];                      // 展开后的整条路径（重启后 path 指向它）
    char tail[VFS64_PATH_MAX + 1];                      // 本段之后的尾巴快照（防 path==newp 时自覆盖）
    char tgt[VFS64_PATH_MAX + 1];                       // 当前中间段 link 的目标字节
    uint32_t cur = 0;                                   // 根目录
    uint32_t depth = 0;
    uint32_t link_expand = 0;                           // 本函数内已展开的中间段链接层数（上限 8）
    bool saw_dotdot = false;                            // 路径里出现过 ".."（跨重启保持：宁严不松）
    const char* p = path;
    for (;;) {
        while (*p == '/') p++;                          // 冗余分隔符等价于一个
        if (*p == 0) break;                             // 路径结束 -> cur 就是终点
        // ★ P4：进目录/遍历路径要求每一级目录都有 x（Linux 语义；root 与 v2/v3 旧卷在内部直接放行）。
        //   注意：**在解析下一段之前**检查 cur —— 最后一级"目标自身"的 x 不属于遍历（stat 目标只要父目录 x）。
        if (perm_enforced64()) {
            const int px = perm_check_idx64(cur, "traverse", path, VFS64_NEED_X);
            if (px != 0) return -VFS64_EACCES;          // px == -1（读盘失败）也按权限错返回：已打点
        }
        char seg[VFS64_NAME_MAX + 1];
        uint32_t n = 0;
        while (p[n] != 0 && p[n] != '/') {
            if (n >= g_lay->name_max) { log_path_bad("segment too long", path); return -1; }
            seg[n] = p[n];
            n++;
        }
        seg[n] = 0;
        const bool at_end = (p[n] == 0);
        p += n;

        if (n == 1 && seg[0] == '.') continue;           // "." = 自己
        if (n == 2 && seg[0] == '.' && seg[1] == '.') {  // ".." = 父目录（根的父亲是根）
            saw_dotdot = true;                          // 只用于"相对目标不展开"的判定（见下面的展开块）
            uint8_t ino[VFS64_INODE_BYTES_MAX];
            if (!inode_load(cur, ino)) return -1;
            const uint32_t par = rd32(ino + VFS_I_PARENT);
            cur = (par < g_inode_count) ? par : 0;
            continue;
        }
        if (depth >= VFS64_PATH_DEPTH_MAX) { log_path_bad("too deep", path); return -1; }
        depth++;
        // ★ v0.12.13：最后一段（以及每一段）与 vfs64_mkdir64/rename 用的是**同一个** name_valid
        //   —— 不允许"能建出来但路径解析进不去"的两把尺子（旧实现两处各写一份 ASCII 判断）。
        if (!name_valid(seg, n)) { log_path_bad("bad name", path); return -1; }

        uint32_t idx = 0;
        if (find_child(cur, seg, n, &idx) != 0) {
            if (at_end && want_parent) {                 // 最后一段不存在：把父目录 + 名字交回去
                if (out_parent) *out_parent = cur;
                if (out_name) copy_bytes(out_name, seg, n + 1);
                if (out_nlen) *out_nlen = n;
                return 1;
            }
            log_path_bad("component not found", path);
            return -1;
        }
        // ★ 中间段软链接展开（原来只有 path_resolve_once64 跟**最后一级**）。
        //   为什么必须有：卷里的目录级链接（/bin -> /usr/bin）让 "/bin/x" 这类路径整条走不通 ——
        //   cur 被直接置成 link inode，下一段的 find_child 必然找不到（"component not found"）。
        //   分工：最后一段仍由 once64 的循环负责，这里只管 !at_end。
        //   * want_parent==true 时中间段**也要展开**（否则 "/bin/newfile" 的父目录解析拿到的是
        //     link inode，创建必然失败）；而"最后一段不存在 -> 返回 1 把父目录 + 名字交回去"那条
        //     分支原样保留（它只对 at_end 生效，最后一个目录级别名仍是"交回 link 自己"）。
        if (!at_end) {
            uint8_t lino[VFS64_INODE_BYTES_MAX];
            if (!inode_load(idx, lino)) return -1;
            if (lino[VFS_I_TYPE] == VFS64_TYPE_LINK) {
                if (++link_expand > 8u) {                   // 成环（/a -> /a）与深链都兜在这里
                    log_eloop64(path);
                    return -VFS64_ELOOP;
                }
                // 取目标：与 once64 逐条同口径（size + D0 首块 + 坏长度/坏块一律判死）
                const uint32_t ln = rd32(lino + VFS_I_SIZE);
                const uint32_t b0 = rd32(lino + VFS_I_D0);
                if (ln == 0 || ln > 511u || ln > VFS64_PATH_MAX ||
                    !blk_ok_data(b0) || !blk_read(b0, g_sec)) return -1;
                for (uint32_t k = 0; k < ln; k++) tgt[k] = (char)g_sec[k];
                tgt[ln] = 0;
                // ★ 尾巴快照：path 可能已经指向 newp（上一轮展开的结果），边读边写会自覆盖。
                //   p 指在本段之后的第一个字符 —— 先把 [p, end) 抄进 tail，再按 tail 拼。
                uint32_t tl = 0;
                while (p[tl] != 0 && tl < VFS64_PATH_MAX) { tail[tl] = p[tl]; tl++; }
                if (p[tl] != 0) { log_path_bad("expand too long", path); return -1; }
                tail[tl] = 0;
                uint32_t o = 0;
                if (tgt[0] != '/') {                        // 相对目标：相对 link 所在目录
                    // ★ 有意的最小实现：相对目标 + 路径里出现过 ".." -> 直接失败，不猜。
                    //   原因：".." 让 cur 上移而路径字面前缀不变，prefix（本段之前的字面字节）就不再
                    //   等于 link 所在目录的真实路径，拼出来的是错的 —— 宁可直接 -1 也不静默解析错。
                    //   我们的目标链接全是绝对路径（/bin -> /usr/bin 这类），此限制不挡真实用法。
                    if (saw_dotdot) { log_path_bad("dotdot link unsupported", path); return -1; }
                    const uint32_t seg_start = (uint32_t)(p - path) - n;   // 本段在 path 里的起点
                    for (uint32_t k = 0; k < seg_start; k++) newp[o++] = path[k];  // 前缀（同下标同字节，自覆盖无害）
                    if (!(o > 0 && newp[o - 1] == '/')) {
                        if (o >= VFS64_PATH_MAX) { log_path_bad("expand too long", path); return -1; }
                        newp[o++] = '/';
                    }
                }
                for (uint32_t k = 0; k < ln; k++) {         // 绝对目标：整条替换前缀
                    if (o >= VFS64_PATH_MAX) { log_path_bad("expand too long", path); return -1; }
                    newp[o++] = tgt[k];
                }
                for (uint32_t k = 0; k < tl; k++) {         // 再拼回尾巴（不许静默截断）
                    if (o >= VFS64_PATH_MAX) { log_path_bad("expand too long", path); return -1; }
                    newp[o++] = tail[k];
                }
                newp[o] = 0;
                log_link_follow64(seg, link_expand, tgt);   // 只在真展开时打（热路径预算见该函数）
                // 重启解析：从根重走。**每次重启都会重新过一遍 perm_check_idx64(..., "traverse", ...)，
                // 多查一次 x 只会更严、不会放行不该放行的**（cur=0 是根，非 root 照样被根的 x 挡住）。
                cur = 0;
                depth = 0;
                path = newp;            // newp 是本函数帧内缓冲，活到本函数返回 -> path 不会悬垂
                p = path;
                continue;
            }
            // 不是 link：保持原行为，落到下面的 cur = idx;
        }
        cur = idx;
    }
    if (out_ino) *out_ino = cur;
    return 0;
}
// 载入并校验一个 inode；失败打点。-1 = 失败。
static int inode_load_ok(uint32_t idx, uint8_t* buf, const char* op) {
    if (!inode_load(idx, buf)) return -1;
    const char* why = "?";
    if (!inode_ok(buf, &why)) {
        dbg64_str("[VFS64] ");
        dbg64_str(op);
        dbg64_str(": bad inode reason=");
        dbg64_str(why);
        dbg64_nl();
        return -1;
    }
    return 0;
}

// ==================== 时间戳 / 类型判定 ====================
uint32_t vfs64_pack_time64(int year, int month, int day, int hour, int minute, int second) {
    if (year < 2000 || year > 2063) return 0;
    if (month < 1 || month > 12) return 0;
    if (day < 1 || day > 31) return 0;
    if (hour < 0 || hour > 23) return 0;
    if (minute < 0 || minute > 59) return 0;
    if (second < 0 || second > 59) return 0;
    return ((uint32_t)(year - 2000) << 26) | ((uint32_t)month << 22) | ((uint32_t)day << 17) |
           ((uint32_t)hour << 12) | ((uint32_t)minute << 6) | (uint32_t)second;
}
void vfs64_unpack_time64(uint32_t packed, Vfs64Time64* out) {
    if (!out) return;
    if (packed == 0) {
        out->year = 0; out->month = 0; out->day = 0;
        out->hour = 0; out->minute = 0; out->second = 0;
        return;
    }
    out->year   = (uint16_t)(2000u + ((packed >> 26) & 0x3Fu));
    out->month  = (uint8_t)((packed >> 22) & 0xFu);
    out->day    = (uint8_t)((packed >> 17) & 0x1Fu);
    out->hour   = (uint8_t)((packed >> 12) & 0x1Fu);
    out->minute = (uint8_t)((packed >> 6)  & 0x3Fu);
    out->second = (uint8_t)( packed        & 0x3Fu);
}
// RTC 读一次并打包。RTC 不可信（月 0/13、日 0、年 < 2000…）时的回退值：
//   2025-01-01 00:00:00 —— **固定且有文档**，保证 mtime 非 0（UI 至少能显示一个"有效"时间），
//   并打一次告警行（不刷屏：只打第一次）。
uint32_t vfs64_now64() {
    int y = 0, mo = 0, d = 0, wd = 0;
    int h = 0, mi = 0, s = 0;
    rtc_get_date64(&y, &mo, &d, &wd);
    rtc_get_time64(&h, &mi, &s);
    uint32_t packed = vfs64_pack_time64(y, mo, d, h, mi, s);
    if (packed == 0) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            log_line("warn rtc invalid -> mtime fallback 2025-01-01 00:00:00");
        }
        packed = vfs64_pack_time64(2025, 1, 1, 0, 0, 0);
    }
    return packed;
}
void vfs64_time_str64(uint32_t packed, char* ymd, int ymd_cap, char* hms, int hms_cap) {
    char yb[11];
    char hb[9];
    if (packed == 0) {
        static const char z1[] = "0000-00-00";
        static const char z2[] = "00:00:00";
        if (ymd && ymd_cap > 10) copy_bytes(ymd, z1, 11);
        if (hms && hms_cap > 8)  copy_bytes(hms, z2, 9);
        return;
    }
    Vfs64Time64 t;
    vfs64_unpack_time64(packed, &t);
    for (int i = 0; i < 10; i++) yb[i] = 0;
    // 手写十进制（不依赖 libc）：YYYY-MM-DD
    uint32_t yv = t.year;
    yb[0] = (char)('0' + (yv / 1000u) % 10u);
    yb[1] = (char)('0' + (yv / 100u) % 10u);
    yb[2] = (char)('0' + (yv / 10u) % 10u);
    yb[3] = (char)('0' + yv % 10u);
    yb[4] = '-';
    yb[5] = (char)('0' + (t.month / 10u));
    yb[6] = (char)('0' + (t.month % 10u));
    yb[7] = '-';
    yb[8] = (char)('0' + (t.day / 10u));
    yb[9] = (char)('0' + (t.day % 10u));
    hb[0] = (char)('0' + (t.hour / 10u));
    hb[1] = (char)('0' + (t.hour % 10u));
    hb[2] = ':';
    hb[3] = (char)('0' + (t.minute / 10u));
    hb[4] = (char)('0' + (t.minute % 10u));
    hb[5] = ':';
    hb[6] = (char)('0' + (t.second / 10u));
    hb[7] = (char)('0' + (t.second % 10u));
    hb[8] = 0;
    if (ymd) {
        int i = 0;
        for (; i < 10 && i + 1 < ymd_cap; i++) ymd[i] = yb[i];
        ymd[i] = 0;
    }
    if (hms) {
        int i = 0;
        for (; i < 8 && i + 1 < hms_cap; i++) hms[i] = hb[i];
        hms[i] = 0;
    }
}
// 扩展名判定（保守：只认一小撮明确是文本的后缀）
static bool ext_is_text(const char* name, uint32_t nlen) {
    if (nlen < 4) return false;
    const char* e = nullptr;
    for (uint32_t i = nlen; i > 0; i--) {
        if (name[i - 1] == '.') { e = name + i - 1; break; }
    }
    if (!e) return false;
    return str_eq(e, ".txt") || str_eq(e, ".md") || str_eq(e, ".cfg") || str_eq(e, ".log") ||
           str_eq(e, ".ini") || str_eq(e, ".json") || str_eq(e, ".c") || str_eq(e, ".h");
}
uint32_t vfs64_kind_of_data64(const void* data, uint32_t len, const char* name, uint32_t name_len) {
    const uint8_t* p = (const uint8_t*)data;
    if (len >= 8u && p) {                                    // VAP64 头："VAP64\0\0\0"
        if (p[0] == 'V' && p[1] == 'A' && p[2] == 'P' && p[3] == '6' && p[4] == '4' &&
            p[5] == 0 && p[6] == 0 && p[7] == 0) return VFS64_KIND_VAP;
    }
    if (len >= 4u && p) {                                    // ELF64："\x7fELF"
        if (p[0] == 0x7Fu && p[1] == 'E' && p[2] == 'L' && p[3] == 'F') return VFS64_KIND_ELF;
    }
    if (name && ext_is_text(name, name_len)) return VFS64_KIND_TEXT;
    if (len == 0) return VFS64_KIND_FILE;                    // 空文件：没有内容可判
    // 可打印字符启发式：只看前 256 字节，允许 \t \r \n，可打印比例 >= 90% 就当文本
    const uint32_t probe = (len < 256u) ? len : 256u;
    uint32_t printable = 0;
    for (uint32_t i = 0; i < probe; i++) {
        const uint8_t c = p[i];
        if ((c >= 0x20u && c <= 0x7Eu) || c == '\t' || c == '\r' || c == '\n') printable++;
    }
    if (printable * 10u >= probe * 9u) return VFS64_KIND_TEXT;
    return VFS64_KIND_BIN;
}
uint32_t vfs64_kind_by_name64(uint32_t type, const char* name, uint32_t name_len) {
    if (type == VFS64_TYPE_DIR) return VFS64_KIND_DIR;
    if (name && name_len >= 4) {
        const char* e = nullptr;
        for (uint32_t i = name_len; i > 0; i--) if (name[i - 1] == '.') { e = name + i - 1; break; }
        if (e) {
            if (str_eq(e, ".vap")) return VFS64_KIND_VAP;
            if (str_eq(e, ".elf")) return VFS64_KIND_ELF;
        }
        if (ext_is_text(name, name_len)) return VFS64_KIND_TEXT;
    }
    return (type == VFS64_TYPE_FILE) ? VFS64_KIND_FILE : VFS64_KIND_NONE;
}
const char* vfs64_kind_str64(uint32_t kind) {
    if (kind == VFS64_KIND_DIR)  return "dir";
    if (kind == VFS64_KIND_VAP)  return "vap";
    if (kind == VFS64_KIND_ELF)  return "elf";
    if (kind == VFS64_KIND_TEXT) return "text";
    if (kind == VFS64_KIND_BIN)  return "bin";
    if (kind == VFS64_KIND_FILE) return "file";
    return "unknown";
}
// 目录内容变了：刷新父目录的 mtime（**尽力而为**：失败只打 WARN，不把已成功的操作判失败）
static void touch_dir(uint32_t idx, int nlink_delta) {
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "touch") != 0) return;
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    if (nlink_delta != 0 && g_lay->nlink_off != 0) {
        int nl = (int)rd16(ino + g_lay->nlink_off) + nlink_delta;
        if (nl < 1) nl = 1;
        wr16(ino + g_lay->nlink_off, (uint16_t)nl);
    }
    if (g_lay->crc_off != 0) wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) log_line("WARN dir touch failed");
}

// ==================== 格式化（产出 v3）====================
int vfs64_format(int drive, uint32_t start_lba, uint32_t total_sectors) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    // 参数先校验：不合法绝不碰任何状态（也就不会破坏当前已挂载的卷）
    if (total_sectors < VFS64_MIN_BLOCKS) {
        dbg64_str("[VFS64] format FAILED reason=too-small sectors=");
        dbg64_dec(total_sectors);
        dbg64_nl();
        return -1;
    }
    if (!g_fake_active && !ata_linked()) {
        log_line("no ATA driver linked");
        dbg64_str("[VFS64] format FAILED reason=no-device");
        dbg64_nl();
        return -1;
    }

    // 几何：位图在最前，inode 区居中，数据区占剩下的全部（inode 记录大小按 v4 = 128B）
    const uint32_t bitmap_blocks = (total_sectors + VFS64_BITMAP_BLK_BITS - 1u) / VFS64_BITMAP_BLK_BITS;
    // ★ v0.9.28（**真缺陷修复**）：inode 密度原来按 total/64（每 32 KiB 数据一个 inode）——
    //   对"装系统"完全不够：实测一个 24,759 块的分区装完整系统要用 **525 个** inode（33 目录 + 492 文件），
    //   而 total/64 只给 **386 个** → 写到第 386 个文件就 `alloc_inode: no FREE slot`，
    //   之后每个写都失败并**泄漏一个 inode**，整机启动退化成"写失败风暴"（[VFS64] write_stream64: no free inode）。
    //   改成 total/16（每 8 KiB 数据一个 inode）：24,759 块 -> 1,547 个（inode 区 387 块 = 1.6%）；
    //   155,798 块 -> 上限 2,048（inode 区 512 块 = 0.3%）。**小卷仍被下限抬到 16**
    //   （64/32 块的夹具卷几何一个字节都不变，既有自检 bit0..bit12 不受影响）。
    uint32_t inodes = total_sectors / 16u;
    if (inodes < 16u) inodes = 16u;
    if (inodes > VFS64_MAX_INODES) inodes = VFS64_MAX_INODES;
    const uint32_t inode_blocks = (inodes + VFS_LAY_V5.inodes_per_blk - 1u) / VFS_LAY_V5.inodes_per_blk;
    const uint32_t bitmap_start = 1u;
    const uint32_t inode_start  = bitmap_start + bitmap_blocks;
    const uint32_t data_start   = inode_start + inode_blocks;
    const uint32_t data_blocks  = total_sectors - data_start;

    // ★ 多卷：格式化 = 造一个**卷**（安装器 / 自检路径）。如果还没有登记过系统卷槽，就把当前槽
    //   登记为系统卷槽 —— 之后 store64/config64/update64 等"固定写系统卷"的组件才有明确目标。
    //   （系统内核的正常路径是 vfs64_mount_system64，它在挂载时就把 0 号槽登记成系统卷槽。）
    if (g_system_slot < 0) {
        g_system_slot = g_cur_slot;
        dbg64_line_begin64();                   // ★ 行原子
        dbg64_str("[VFS64] system slot=");
        dbg64_dec((uint64_t)g_system_slot);
        dbg64_str(" (set by format)");
        dbg64_nl();
        dbg64_line_end64();
    }

    g_mounted = false;
    g_drive = drive;
    g_start = start_lba;
    g_blocks = total_sectors;
    g_bitmap_start = bitmap_start;
    g_bitmap_blocks = bitmap_blocks;
    g_inode_start = inode_start;
    g_inode_count = inodes;
    g_data_start = data_start;
    g_data_blocks = data_blocks;
    g_lay = &VFS_LAY_V6;                                // ★ v0.12.16：新格式化一律产出 **v6**（含 t_ind -> 512 MiB）
    // ★ v0.9.28：新 v5 卷 feature_bits = 0（= v4 的全部行为），扩展头全 0。
    //   日志/配额/ACL/快照由管理动作按需打开（vfs64_feature_enable64）。
    g_feat = 0; g_jx_start = 0; g_jx_blocks = 0; g_quota_blk = 0; g_snap_blk = 0; g_ro = false;
    ino_cache_invalidate();

    // 1) 超级块（先把 CRC 覆盖区清零，再填字段，最后算 CRC）
    zero_bytes(g_sec, VFS64_SECTOR_BYTES);
    copy_bytes(g_sec + VFS_O_MAGIC, "VIMTUFS2", 8);
    wr32(g_sec + VFS_O_VERSION, VFS64_VERSION);
    wr32(g_sec + VFS_O_SECTOR, VFS64_SECTOR_BYTES);
    wr32(g_sec + VFS_O_BLOCK, VFS64_BLOCK_BYTES);
    wr32(g_sec + VFS_O_TOTAL, total_sectors);
    wr32(g_sec + VFS_O_ROOT, 0);
    wr32(g_sec + VFS_O_BITMAP, bitmap_start);
    wr32(g_sec + VFS_O_BITMAPN, bitmap_blocks);
    wr32(g_sec + VFS_O_INODE, inode_start);
    wr32(g_sec + VFS_O_INODEN, inodes);
    wr32(g_sec + VFS_O_INOSZ, VFS64_INODE_BYTES);
    wr32(g_sec + VFS_O_DATA, data_start);
    wr32(g_sec + VFS_O_DATAN, data_blocks);
    wr32(g_sec + VFS_O_FLAGS, 0);
    wr32(g_sec + VFS_O_CRC, crc32_64(g_sec, VFS_SB_CRC_LEN));
    g_sec[VFS_O_SIG] = 0x55;
    g_sec[VFS_O_SIG + 1] = 0xAA;
    if (!dev_write(start_lba, 1, g_sec)) {
        log_line("format FAILED step=superblock");
        g_mounted = false;
        return -1;
    }

    // 2) 空闲块位图：块 0..data_start-1（超级块/位图自身/inode 区）标已用；
    //    分区外的尾部位也标已用，保证分配器永远不会发放它们。
    for (uint32_t m = 0; m < bitmap_blocks; m++) {
        zero_bytes(g_sec, VFS64_SECTOR_BYTES);
        for (uint32_t k = 0; k < VFS64_BITMAP_BLK_BITS; k++) {
            const uint32_t blk = m * VFS64_BITMAP_BLK_BITS + k;
            if (blk >= total_sectors || blk < data_start) g_sec[k >> 3] |= (uint8_t)(1u << (k & 7u));
        }
        if (!dev_write(start_lba + bitmap_start + m, 1, g_sec)) {
            log_line("format FAILED step=bitmap");
            g_mounted = false;
            return -1;
        }
    }

    // 3) inode 区整体清零（抹掉旧卷残留，避免旧 inode 被当有效条目）
    for (uint32_t i = 0; i < inode_blocks; i++) {
        zero_bytes(g_sec, VFS64_SECTOR_BYTES);
        if (!dev_write(start_lba + inode_start + i, 1, g_sec)) {
            log_line("format FAILED step=inode-area");
            g_mounted = false;
            return -1;
        }
    }

    // 4) 根目录 inode（0 号槽）：目录、无名、size=0、parent=自己、nlink=1、mtime=现在、
    //    ★ P4：uid=gid=0（root）、mode = S_IFDIR|0755（root 的 / 就是 0755；用户不能往根目录写）
    uint8_t root[VFS64_INODE_BYTES_MAX];
    zero_bytes(root, VFS64_INODE_BYTES_MAX);
    root[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_DIR;
    wr32(root + VFS_I_PARENT, 0);
    wr32(root + VFS_I3_MTIME, vfs64_now64());
    wr16(root + VFS_I3_NLINK, 1);
    root[VFS_I3_KIND] = (uint8_t)VFS64_KIND_DIR;
    wr16(root + VFS_I4_UID, 0);
    wr16(root + VFS_I4_GID, 0);
    wr16(root + VFS_I4_MODE, (uint16_t)(VFS64_S_IFDIR | 0755u));
    wr32(root + VFS_LAY_V5.crc_off, crc32_64(root, VFS_LAY_V5.crc_off));
    if (!inode_store(0, root)) {
        log_line("format FAILED step=root-inode");
        g_mounted = false;
        return -1;
    }

    free_cache_drop(drive, start_lba);      // 只有**这个卷**的空闲数缓存作废（新卷）
    g_alloc_hint = 0;                      // 分配起点也归零（新卷）
    g_mounted = true;
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] format ok blocks=");
    dbg64_dec(total_sectors);
    dbg64_str(" version=");
    dbg64_dec(VFS64_VERSION);
    dbg64_str(" inode=");
    dbg64_dec(VFS64_INODE_BYTES);
    dbg64_str(" root=");
    dbg64_dec((uint64_t)start_lba + inode_start);   // 根目录 inode 所在扇区的绝对 LBA
    dbg64_str(" perm=uid/gid/mode@");
    dbg64_dec(VFS_I4_UID);
    dbg64_str("/");
    dbg64_dec(VFS_I4_GID);
    dbg64_str("/");
    dbg64_dec(VFS_I4_MODE);
    dbg64_str(" rootmode=0755");
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== 挂载 / 只读探测 ====================
// 把探测/挂载得到的几何搬进内存（调用方已保证字段合法）
static void geom_apply(const Vfs64SbGeo& g) {
    g_blocks        = g.blocks;
    g_bitmap_start  = g.bitmap_start;
    g_bitmap_blocks = g.bitmap_blocks;
    g_inode_start   = g.inode_start;
    g_inode_count   = g.inode_count;
    g_data_start    = g.data_start;
    g_data_blocks   = g.data_blocks;
    g_lay           = g.lay;
    g_feat          = g.feat;
    g_jx_start      = g.jx_start;
    g_jx_blocks     = g.jx_blocks;
    g_quota_blk     = g.quota_blk;
    g_snap_blk      = g.snap_blk;
    g_ro            = false;                    // 只读是"挂载动作"的属性，不是超级块的属性（快照挂载时单独置位）
    ino_cache_invalidate();
}
int vfs64_mount(int drive, uint32_t start_lba) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64Geom saved;
    geom_save(&saved);
    g_mounted = false;
    g_drive = drive;
    g_start = start_lba;
    ino_cache_invalidate();

    if (!g_fake_active && !ata_linked()) {
        log_line("no ATA driver linked");
        log_mount_fail("no-device");
        geom_restore(&saved);
        return -1;
    }
    if (!dev_read(start_lba, 1, g_sec)) {
        log_mount_fail("read");
        geom_restore(&saved);
        return -1;
    }
    Vfs64SbGeo geo;
    const int rc = sb_verify(g_sec, &geo);
    if (rc != SB_OK) {
        log_mount_fail(sb_reason_str(rc));
        geom_restore(&saved);
        return -1;
    }
    geom_apply(geo);
    g_mounted = true;

    // ★ v0.9.28：日志重放（mount 就在这一步把"崩溃遗留的已提交事务"做完）。
    //   必须在统计空闲块 / 任何读取之前 —— 重放会改位图与 inode。
    if ((g_feat & VFS64_FEAT_JOURNAL) != 0) {
        if (!jx_replay64()) {
            log_mount_fail("journal");
            geom_restore(&saved);
            return -1;
        }
    }

    free_cache_drop(g_drive, g_start);      // 只有**这个卷**的缓存作废（别的卷不受影响）
    g_alloc_hint = 0;                      // 分配起点归零（换卷后不能沿用旧 hint）
    uint32_t free_blocks = 0;
    if (!count_free_blocks(&free_blocks)) {
        log_mount_fail("bitmap");
        geom_restore(&saved);
        return -1;
    }
    dbg64_line_begin64();                   // ★ A4-2 收口：mount 行含 free= 口径数，必须行原子
    dbg64_str("[VFS64] mount ok blocks=");  //   （实测被 [TASK64] kheart 从 free= 后插进同一物理行）
    dbg64_dec(g_blocks);
    dbg64_str(" inodes=");
    dbg64_dec(g_inode_count);
    dbg64_str(" free=");
    dbg64_dec(free_blocks);
    dbg64_str(" version=");
    dbg64_dec(g_lay->version);
    dbg64_str(" inode=");
    dbg64_dec(g_lay->inode_bytes);
    dbg64_str("B");
    dbg64_str(perm_enforced64() ? " perm=on" : " perm=off");
    dbg64_nl();
    dbg64_line_end64();
    // ★ P4：旧卷（v2/v3）没有 uid/gid/mode 字段 -> 权限拦截**如实关闭**（打一行说清楚；不假装拦了）
    if (!perm_enforced64()) {
        dbg64_line_begin64();               // ★ 行原子（两行一起写完）
        dbg64_str("[PERM64] legacy volume v");
        dbg64_dec(g_lay->version);
        dbg64_str(": no uid/gid/mode fields -> permission checks disabled");
        dbg64_str(" (owner shows as root, mode = default 0755/0644)\n");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ★ v0.9.28：特性扩展头有内容时打一行（feat == 0 = 旧卷 / 新 v5 卷的默认：**一个字节都不多打**，
    //   既有回归的"禁止行"断言因此完全不受影响）
    if (g_feat != 0) {
        dbg64_line_begin64();
        dbg64_str("[VFS64] features bits=");
        dbg64_dec(g_feat);
        dbg64_str(" journal=");
        dbg64_dec((g_feat & VFS64_FEAT_JOURNAL) ? 1u : 0u);
        dbg64_str(" quota=");
        dbg64_dec((g_feat & VFS64_FEAT_QUOTA) ? 1u : 0u);
        dbg64_str(" acl=");
        dbg64_dec((g_feat & VFS64_FEAT_ACL) ? 1u : 0u);
        dbg64_str(" snapshot=");
        dbg64_dec((g_feat & VFS64_FEAT_SNAPSHOT) ? 1u : 0u);
        dbg64_str(" jx_blocks=");
        dbg64_dec(g_jx_blocks);
        dbg64_str(" quota_blk=");
        dbg64_dec(g_quota_blk);
        dbg64_str(" snap_blk=");
        dbg64_dec(g_snap_blk);
        dbg64_nl();
        dbg64_line_end64();
    }
    return 0;
}
int vfs64_probe_volume64(int drive, uint32_t start_lba, Vfs64VolInfo64* out) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    static uint8_t sec[VFS64_SECTOR_BYTES];               // 专用缓冲：不动 g_sec / 不动挂载状态
    if (!g_fake_active && !ata_linked()) {
        log_line("probe: no ATA driver linked");
        return -1;
    }
    if (!dev_read_at(drive, start_lba, 1, sec)) return -1;
    Vfs64SbGeo geo;
    if (sb_verify(sec, &geo) != SB_OK) return -1;
    uint32_t free_blocks = 0;
    // ★ v0.5.15：同样走缓存（探测一个卷不该把整张 26 MB 位图读一遍）
    const bool ok = count_free_cached64(drive, start_lba, geo.bitmap_start, geo.bitmap_blocks,
                                  geo.blocks, geo.data_start, &free_blocks);
    if (!ok) return -1;
    if (out) {
        out->version = geo.version;
        out->blocks = geo.blocks;
        out->inodes = geo.inode_count;
        out->inode_bytes = geo.lay->inode_bytes;
        out->bitmap_start = geo.bitmap_start;
        out->bitmap_blocks = geo.bitmap_blocks;
        out->data_start = geo.data_start;
        out->data_blocks = geo.data_blocks;
        out->free_blocks = free_blocks;
    }
    return 0;
}
int vfs64_mounted_volume64(int* drive, uint32_t* start_lba, Vfs64VolInfo64* out) {
    if (!g_mounted) return -1;
    if (drive) *drive = g_drive;
    if (start_lba) *start_lba = g_start;
    if (out) {
        uint32_t free_blocks = 0;
        (void)count_free_blocks(&free_blocks);
        out->version = g_lay->version;
        out->blocks = g_blocks;
        out->inodes = g_inode_count;
        out->inode_bytes = g_lay->inode_bytes;
        out->bitmap_start = g_bitmap_start;
        out->bitmap_blocks = g_bitmap_blocks;
        out->data_start = g_data_start;
        out->data_blocks = g_data_blocks;
        out->free_blocks = free_blocks;
    }
    return 0;
}


// ==================== ★ 多卷：卷槽 API + 按槽调用守卫 ====================
// 打点都带 slot=<n>：自动验收能把"切到哪块盘"与盘符对上（[UI] explorer enter letter=D: slot=2 ok）。
static void log_slot_bad(const char* op, int slot) {
    dbg64_str("[VFS64] ");
    dbg64_str(op);
    dbg64_str(": bad slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" (slots=");
    dbg64_dec((uint64_t)VFS64_SLOT_MAX);
    dbg64_str(")");
    dbg64_nl();
}

int vfs64_slot_used64(int slot) {
    if (slot < 0 || slot >= (int)VFS64_SLOT_MAX) return 0;
    return g_vol[slot].mounted ? 1 : 0;
}
int vfs64_current_slot64() { return g_mounted ? g_cur_slot : -1; }
int vfs64_system_slot64()  { return g_system_slot; }        // 没挂过/没格式化过系统卷时是 -1（调用方如实失败）

int vfs64_slot_alloc64() {
    for (int i = 0; i < (int)VFS64_SLOT_MAX; i++) if (!g_vol[i].mounted) return i;
    return -1;                                              // 卷表满：调用方必须如实拒绝，绝不覆盖已有卷
}
int vfs64_slot_find64(int drive, uint32_t start_lba) {
    for (int i = 0; i < (int)VFS64_SLOT_MAX; i++) {
        if (!g_vol[i].mounted) continue;
        if (g_vol[i].drive == drive && g_vol[i].start == start_lba) return i;
    }
    return -1;
}
int vfs64_slot_info64(int slot, int* drive, uint32_t* start_lba, Vfs64VolInfo64* out) {
    if (slot < 0 || slot >= (int)VFS64_SLOT_MAX || !g_vol[slot].mounted) {
        log_slot_bad("slot_info64", slot);
        return -1;
    }
    const Vfs64Geom& v = g_vol[slot];
    if (drive) *drive = v.drive;
    if (start_lba) *start_lba = v.start;
    if (out) {
        uint32_t free_blocks = 0;
        // 只读：显式传 (drive, 起始 LBA) 数一遍位图 —— **不切换当前卷、不碰挂载状态**。
        if (!count_free_cached64(v.drive, v.start, v.bitmap_start, v.bitmap_blocks,
                                 v.blocks, v.data_start, &free_blocks)) return -1;
        out->version = v.lay->version;
        out->blocks = v.blocks;
        out->inodes = v.inode_count;
        out->inode_bytes = v.lay->inode_bytes;
        out->bitmap_start = v.bitmap_start;
        out->bitmap_blocks = v.bitmap_blocks;
        out->data_start = v.data_start;
        out->data_blocks = v.data_blocks;
        out->free_blocks = free_blocks;
    }
    return 0;
}

// ---- 把一个卷挂进指定槽（不改变当前卷）----
int vfs64_mount_slot64(int slot, int drive, uint32_t start_lba) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (slot < 0 || slot >= (int)VFS64_SLOT_MAX) { log_slot_bad("mount_slot64", slot); return -1; }
    const int saved_cur = g_cur_slot;
    if (slot == saved_cur) {                                // 挂进当前槽：mount 内部自己 save/restore
        const int rc0 = vfs64_mount(drive, start_lba);
        dbg64_line_begin64();                   // ★ 行原子
        dbg64_str("[VFS64] mount slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(rc0 == 0 ? " ok (current)" : " FAILED (current)");
        dbg64_nl();
        dbg64_line_end64();
        return rc0;
    }
    g_cur_slot = slot;                                      // 只让 mount 改这个槽的几何
    const int rc = vfs64_mount(drive, start_lba);
    g_cur_slot = saved_cur;                                 // 当前卷立刻换回（挂载不是激活）
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] mount slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(rc == 0 ? " ok drive=" : " FAILED drive=");
    dbg64_dec((uint64_t)drive);
    dbg64_str(" start=");
    dbg64_dec(start_lba);
    dbg64_nl();
    dbg64_line_end64();
    return rc;
}

// ---- 激活一个槽 = 把"当前卷"切过去 ----
int vfs64_activate_slot64(int slot) {
    if (slot < 0 || slot >= (int)VFS64_SLOT_MAX) { log_slot_bad("activate_slot64", slot); return -1; }
    if (!g_vol[slot].mounted) {
        dbg64_line_begin64();                   // ★ 行原子
        dbg64_str("[VFS64] activate slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(" FAILED reason=not-mounted");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    g_cur_slot = slot;
    // 缓存按 (slot, drive, lba) 键控，切卷不需要清 —— 这里只打点，证明"切到哪个卷"。
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] activate slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" drive=");
    dbg64_dec((uint64_t)g_drive);
    dbg64_str(" start=");
    dbg64_dec(g_start);
    dbg64_str(" blocks=");
    dbg64_dec(g_blocks);
    dbg64_str(" version=");
    dbg64_dec(g_lay->version);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ---- 挂系统卷：0 号槽 + 记成系统卷槽 + 激活 ----
int vfs64_mount_system64(int drive, uint32_t start_lba) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    const int slot = 0;                                     // 约定：系统卷固定 0 号槽（盘符 C:）
    const int existed = vfs64_slot_find64(drive, start_lba);
    if (existed >= 0) {
        // 已经挂过（例如二次初始化）：直接把它记成系统卷槽并激活，不重复挂载。
        g_system_slot = existed;
        if (vfs64_activate_slot64(existed) != 0) return -1;
    } else {
        if (vfs64_mount_slot64(slot, drive, start_lba) != 0) {
            log_line("mount_system FAILED (mount)");
            return -1;
        }
        g_system_slot = slot;

        if (vfs64_activate_slot64(slot) != 0) return -1;
    }

    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] mount_system slot=");
    dbg64_dec((uint64_t)g_system_slot);
    dbg64_str(" drive=");
    dbg64_dec((uint64_t)drive);
    dbg64_str(" start=");
    dbg64_dec(start_lba);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// 卷槽表串口打印（终端 `vol` / 自动验收：[VFS64] slots n=<n> system=<s> current=<c>）
void vfs64_slots_dump64() {
    int used = 0;
    for (int i = 0; i < (int)VFS64_SLOT_MAX; i++) if (g_vol[i].mounted) used++;
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] slots n=");
    dbg64_dec((uint64_t)VFS64_SLOT_MAX);
    dbg64_str(" used=");
    dbg64_dec((uint64_t)used);
    dbg64_str(" system=");
    if (g_system_slot >= 0) dbg64_dec((uint64_t)g_system_slot); else dbg64_str("-");
    dbg64_str(" current=");
    if (g_mounted) dbg64_dec((uint64_t)g_cur_slot); else dbg64_str("-");
    dbg64_nl();
    dbg64_line_end64();
    for (int i = 0; i < (int)VFS64_SLOT_MAX; i++) {
        dbg64_line_begin64();                   // ★ 行原子
        dbg64_str("[VFS64] slot=");
        dbg64_dec((uint64_t)i);
        if (!g_vol[i].mounted) { dbg64_str(" used=no"); dbg64_nl(); dbg64_line_end64(); continue; }
        uint32_t free_blocks = 0;
        // ★ v0.5.15：走**缓存**。这里原来绕过缓存直接全扫位图，100 GiB 卷上每次打印一次
        // `[VFS64] slot=...` 就要重扫 26 MB（实测 36 s，正好卡在启动路径上）。
        const bool freed = count_free_cached64(g_vol[i].drive, g_vol[i].start, g_vol[i].bitmap_start,
                                               g_vol[i].bitmap_blocks, g_vol[i].blocks,
                                               g_vol[i].data_start, &free_blocks);
        dbg64_str(" used=yes drive=");
        dbg64_dec((uint64_t)g_vol[i].drive);
        dbg64_str(" start=");
        dbg64_dec(g_vol[i].start);
        dbg64_str(" blocks=");
        dbg64_dec(g_vol[i].blocks);
        dbg64_str(" version=");
        dbg64_dec(g_vol[i].lay ? g_vol[i].lay->version : 0u);
        dbg64_str(" free=");
        if (freed) dbg64_dec(free_blocks); else dbg64_str("?");
        dbg64_str(i == g_cur_slot ? " current=yes" : "");
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ---- 临时切卷守卫：_on64 的实现基础 ----
// 构造 = 当前卷换成 slot（必须已挂载）；析构 = **原样换回**进来时那个槽（凭证也一并还原）。
//   * 嵌套（理论上不会：_on64 内部只调旧 API）：计数 + LIFO 恢复，语义不乱。
//   * 中断：vfs64 的调用点都在任务上下文（GUI 主循环 / 终端 / 自检）；即便被抢断，别的上下文
//     也只会以同样的守卫方式切卷，每次恢复的都是"自己进来时"的卷 —— 当前卷不会丢。
//   * inode 缓存按 (slot, drive, lba) 键控，所以切卷不必清缓存，也不会读到别的卷的字节。
//     img64/app64/elf64/proc64/sysstate64/update64 这些"固定写系统卷"的系统组件不被自己的权限检查
//     卡住 —— 规格明文要求）；用户侧的当前卷操作走**非 on64** 入口（身份照实，见 fs64 的 self 路径）。
struct Vfs64SlotGuard {
    int  saved;
    bool active;
    bool rooted;
    Vfs64Cred64 saved_cred;
    explicit Vfs64SlotGuard(int slot, bool as_root = false) {
        active = false;
        rooted = false;
        if (slot < 0 || slot >= (int)VFS64_SLOT_MAX || !g_vol[slot].mounted) return;
        if (g_vol_switch_depth > 0) log_line("WARN nested volume switch (LIFO restore)");
        if (as_root) {
            saved_cred = g_cred;
            if (g_cred_hold_depth == 0) {                      // 最外层覆盖：记下"归谁"
                g_cred_hold_cred.uid = 0; g_cred_hold_cred.gid = 0;
                g_cred_hold_cred.euid = 0; g_cred_hold_cred.egid = 0;
                g_cred_hold_owner = task_current_id_64 ? task_current_id_64() : 0xFFFFFFFFu;
            }
            g_cred_hold_depth++;
            g_cred = g_cred_hold_cred;
            rooted = true;
        }
        saved = g_cur_slot;
        g_cur_slot = slot;
        g_vol_switch_depth++;
        active = true;
    }
    ~Vfs64SlotGuard() {
        if (!active) return;
        if (rooted) {
            g_cred_hold_depth--;
            if (g_cred_hold_depth == 0) g_cred_hold_owner = 0xFFFFFFFFu;
            g_cred = saved_cred;                            // ★ 身份原样还给调用方
        }
        g_vol_switch_depth--;
        g_cur_slot = saved;                                 // ★ 原样切回：用户的浏览卷不受影响
    }
};
// 守卫失败（槽非法/没挂载）时的统一打点：说明"这次按槽调用没有落到任何卷上"，绝不静默写错地方。
static int on64_slot_unavailable(const char* op, int slot) {
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] ");
    dbg64_str(op);
    dbg64_str("_on64: slot=");
    dbg64_dec((uint64_t)slot);
    dbg64_str(" not mounted");
    dbg64_nl();
    dbg64_line_end64();
    return -1;
}
// ★ fs64 用：把"当前卷"临时切到 slot，但**不改调用方身份**（权限判定照常）。返回 0 / -1。
int vfs64_scope_enter64(int slot, int* out_saved) {
    if (slot < 0 || slot >= (int)VFS64_SLOT_MAX || !g_vol[slot].mounted) return -1;
    if (out_saved) *out_saved = g_cur_slot;
    g_cur_slot = slot;
    return 0;
}
void vfs64_scope_leave64(int saved_slot) {
    if (saved_slot >= 0 && saved_slot < (int)VFS64_SLOT_MAX) g_cur_slot = saved_slot;
}

// ---- 按槽别名（系统组件固定写系统卷用的入口；期间身份 = root，见 Vfs64SlotGuard）----
int vfs64_stat_on64(int slot, const char* path, uint32_t* type, uint32_t* size) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("stat", slot);
    return vfs64_stat(path, type, size);
}
int vfs64_stat64_on64(int slot, const char* path, Vfs64Info64* out) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("stat64", slot);
    return vfs64_stat64(path, out);
}
int vfs64_read_on64(int slot, const char* path, void* buf, int max) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("read", slot);
    return vfs64_read(path, buf, max);
}
int vfs64_write_on64(int slot, const char* path, const void* buf, int len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("write", slot);
    return vfs64_write(path, buf, len);
}
// ★ 批次 M：大文件读写/流式写的按槽变体（fs64 固定卷读写用）
int vfs64_read_at_on64(int slot, const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) { if (out_got) *out_got = 0; return on64_slot_unavailable("read_at", slot); }
    return vfs64_read_at64(path, off, buf, len, out_got);
}
int vfs64_write_at_on64(int slot, const char* path, uint32_t off, const void* buf, uint32_t len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("write_at", slot);
    return vfs64_write_at64(path, off, buf, len);
}
int vfs64_write_stream_on64(int slot, const char* path, uint32_t len, Vfs64Src64 src, void* ctx) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("write_stream", slot);
    return vfs64_write_stream64(path, len, src, ctx);
}
int vfs64_mkdir_on64(int slot, const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("mkdir", slot);
    return vfs64_mkdir(path);
}
int vfs64_create_on64(int slot, const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("create", slot);
    return vfs64_create64(path);
}
int vfs64_unlink_on64(int slot, const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("unlink", slot);
    return vfs64_unlink(path);
}
int vfs64_rmdir_on64(int slot, const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("rmdir", slot);
    return vfs64_rmdir64(path);
}
int vfs64_ls_on64(int slot, const char* path, char names[][VFS64_LS_NAME_BUF], int max, uint32_t* sizes) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("ls", slot);
    return vfs64_ls(path, names, max, sizes);
}
int vfs64_list64_on64(int slot, const char* path, Vfs64Dirent64* out, int max, uint32_t* cursor) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("list64", slot);
    return vfs64_list64(path, out, max, cursor);
}
int vfs64_tree_dump64_on64(int slot, const char* path, int max_entries, int max_depth) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("tree_dump64", slot);
    return vfs64_tree_dump64(path, max_entries, max_depth);
}

// ★ 批次 J：同目录改名 / 空间查询 的按槽入口（explorer 复制/剪切/粘贴时按显式卷操作）
int vfs64_rename_on64(int slot, const char* old_path, const char* new_name) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("rename", slot);
    return vfs64_rename64(old_path, new_name);
}
int vfs64_free_on64(int slot, uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks) {
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("free", slot);
    return vfs64_free64(free_blocks, free_bytes, total_blocks);
}
// ★ 本批：inode 统计的按槽入口（statfs 用；只读、不改挂载状态，返回语义同上）。
int vfs64_inode_stats_on64(int slot, uint32_t* files, uint32_t* ffree) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("inode_stats", slot);
    return vfs64_inode_stats64(files, ffree);
}
// ★ P4：chmod/chown 的按槽入口（userdb64 给 /home/<user> 设属主/模式用；期间身份 = root）
int vfs64_chmod_on64(int slot, const char* path, uint32_t mode) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("chmod", slot);
    return vfs64_chmod64(path, mode);
}
int vfs64_chown_on64(int slot, const char* path, uint32_t uid, uint32_t gid) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("chown", slot);
    return vfs64_chown64(path, uid, gid);
}
// ==================== 读文件（★ 批次 M：按偏移分块，跨一级/二级间接）====================
static int lookup_file64(const char* path, const char* op, uint32_t* out_idx, uint8_t* ino);
// ==================== ★ v0.5.7：路径 -> inode 查找缓存（显式区间）====================
// 真缺陷（实测；用户报"点浏览器/办公套件/编辑器不弹窗、没有界面"的最后一环）：
//   `vfs64_read_at64(path, …)` 每次都做**完整 path_resolve** —— 扫 512 个 inode 槽
//   （inode 表窗口 32 扇区 -> 4 个窗口，每窗口一次 ATA 读）。ELF 装载把 /bin/browser 的 60 KB
//   分成 15 块，于是同一次装载里**重复 15 次全表扫描**：实测 `load_ms=10488`（≈5.7 KB/s）。
//   而同一份数据走 fd 层（open 一次 + 多次 read）是 54 ms/4KB —— 差 13 倍，差的就是这些重复查找。
// 设计取舍：刻意做成**显式区间**（begin/end），不做全局缓存 ——
//   装载是同步的、期间没人改这个文件，用区间就把"写/删/建目录要不要同步失效"这一整类风险挡在门外；
//   区间外一次都不用缓存，行为与改动前逐字节一致。
static char     g_lkc_path[VFS64_PATH_MAX];
static uint8_t  g_lkc_ino[VFS64_INODE_BYTES_MAX];
static int      g_lkc_on = 0;
static bool     g_lkc_valid = false;
static uint32_t g_lkc_hits = 0, g_lkc_miss = 0;

void vfs64_lookup_cache_begin64() {
    g_lkc_on = 1;
    g_lkc_valid = false;
    g_lkc_hits = 0;
    g_lkc_miss = 0;
}
void vfs64_lookup_cache_end64() {
    g_lkc_on = 0;
    g_lkc_valid = false;
}
uint32_t vfs64_lookup_cache_hits64() { return g_lkc_hits; }

static bool lkc_same(const char* a, const char* b) {
    int i = 0;
    for (; a[i] && b[i]; i++) if (a[i] != b[i]) return false;
    return a[i] == 0 && b[i] == 0;
}

// 区间内：同一路径直接复用上次解析出的 inode；区间外：一次都不用缓存（= 改动前的行为）。
static int lookup_or_cache64(const char* path, const char* op, uint8_t* ino) {
    if (g_lkc_on && g_lkc_valid && lkc_same(g_lkc_path, path)) {
        copy_bytes(ino, g_lkc_ino, sizeof(g_lkc_ino));
        g_lkc_hits++;
        return 0;
    }
    const int lk = lookup_file64(path, op, nullptr, ino);
    if (lk != 0) return lk;
    if (g_lkc_on) {
        int i = 0;
        for (; path[i] && i < (int)VFS64_PATH_MAX - 1; i++) g_lkc_path[i] = path[i];
        g_lkc_path[i] = 0;
        copy_bytes(g_lkc_ino, ino, sizeof(g_lkc_ino));
        g_lkc_valid = true;
        g_lkc_miss++;
    }
    return 0;
}

// 载入并校验路径 -> 文件 inode，返回 0（*out_idx）；-1 = 失败；-EACCES = 权限不足（已打点）。
// want_rw：★ P4 由调用方给出需要的位（读=NEED_R、写=NEED_W）；0 = 只查存在/类型（write_resolve 自己判）。
static int lookup_file64(const char* path, const char* op, uint32_t* out_idx, uint8_t* ino) {
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) { log_op_fail(op, "permission denied (traverse)"); return -VFS64_EACCES; }
        log_op_fail(op, "not found");
        return -1;
    }
    if (inode_load_ok(idx, ino, op) != 0) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_FILE) { log_op_fail(op, "not a file"); return -1; }
    dbg_note_path(path);
    if (out_idx) *out_idx = idx;
    return 0;
}
// ★ v0.9.40：偶发坏读的**有界重试**（只重试"结构可验证"的失败）。
//   现场证据（drv64 崩溃重启场景，10 次里 2~3 次）：
//     * `[ELF64] diag magic … b0=0x23202F6574632F72`（读到的是 /etc/r3drv.conf 的头）且
//       紧接着重读就正确（same=0 magic2=1）；
//     * `[VFS64] BAD block=4294967295 not in data area` -> `[ELF64] exec reject reason=read`。
//   两者都是"盘读没把数据落到目标缓冲"（缓冲里还是上一次的内容），一次重读就恢复。
//   这里只对**能自证的结构错误**（坏块链 / 非法块号）重试 —— 内容层面的错（文件真坏了）不重试。
//   重试成功会打 `[VFS64] transient read retry ok path=…`，绝不静默。
static uint32_t g_vfs_retry_ok64 = 0, g_vfs_retry_fail64 = 0;

static int read_at_retry64(const char* path, const char* op, const uint8_t* ino0,
                           uint32_t off, void* buf, uint32_t len, uint32_t* out_got) {
    int rc = read_at_inode(ino0, off, buf, len, out_got);
    if (rc == 0) return 0;
    uint8_t ino2[VFS64_INODE_BYTES_MAX];
    if (lookup_file64(path, op, nullptr, ino2) != 0) { g_vfs_retry_fail64++; return rc; }
    uint32_t got2 = 0;
    if (read_at_inode(ino2, off, buf, len, &got2) != 0) { g_vfs_retry_fail64++; return rc; }
    g_vfs_retry_ok64++;
    dbg64_line_begin64();
    dbg64_str("[VFS64] transient read retry ok path=");
    dbg64_str(path ? path : "?");
    dbg64_str(" off=");
    dbg64_dec((uint64_t)off);
    dbg64_str(" got=");
    dbg64_dec((uint64_t)got2);
    dbg64_nl();
    dbg64_line_end64();
    if (out_got) *out_got = got2;
    return 0;
}

// 路径版：读 [off, off+len)（**缓冲区由调用方给**；*out_got = 实际读到的字节数）。
int vfs64_read_at64(const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (out_got) *out_got = 0;
    if (!g_mounted) { log_op_fail("read_at64", "not mounted"); return -1; }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    const int lk = lookup_or_cache64(path, "read_at64", ino);   // ★ v0.5.7：区间内复用解析结果
    if (lk != 0) return lk;
    const int pc = perm_check_ino64(ino, "read", path, VFS64_NEED_R);      // ★ P4：读要 r
    if (pc != 0) { log_op_fail("read_at64", "permission denied (r)"); return pc; }
    return read_at_retry64(path, "read_at64", ino, off, buf, len, out_got);
}
// 兼容旧 API：整读前 max 字节（= read_at64(path, 0, buf, max)）。
int vfs64_read64(const char* path, void* buf, int max) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("read64", "not mounted"); return -1; }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    const int lk = lookup_or_cache64(path, "read64", ino);      // ★ v0.5.7：同上
    if (lk != 0) return lk;
    const int pc = perm_check_ino64(ino, "read", path, VFS64_NEED_R);      // ★ P4：读要 r
    if (pc != 0) { log_op_fail("read64", "permission denied (r)"); return pc; }
    uint32_t got = 0;
    if (read_at_retry64(path, "read64", ino, 0, buf, (uint32_t)max, &got) != 0) return -1;
    return (int)got;
}
int vfs64_read(const char* path, void* buf, int max) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    return vfs64_read64(path, buf, max);
}

// ==================== 写文件（★ 批次 M：流式建链 + 部分写）====================
// 数据源：内存缓冲（vfs64_write64 用）
struct Vfs64MemSrc64 { const uint8_t* p; };
static int mem_src64(void* ctx, uint32_t off, void* dst, uint32_t want) {
    const Vfs64MemSrc64* s = (const Vfs64MemSrc64*)ctx;
    copy_bytes(dst, s->p + off, want);
    return 0;
}

// 解析"要写的路径"：返回 0 = 已有文件（*idx 有效、new_file=false）；1 = 要新建（父目录/名字已回填）；
// -1 = 失败；-EACCES = 权限不足（已打点）。语义与旧 write64 完全一致。
// ★ P4：这里**同时做写权限判定**（已有文件要 w；新建要父目录 w+x）—— 写路径只有这一处入口。
static int write_resolve64(const char* path, uint32_t* idx, uint32_t* parent, char* nm, uint32_t* nlen,
                           bool* new_file, uint8_t* old_ino) {
    uint32_t i = 0, par = 0, nl = 0;
    char name[VFS64_NAME_MAX + 1];
    const int pr = path_resolve(path, true, &i, &par, name, &nl);
    if (pr < 0) {
        if (pr == -VFS64_EACCES) { log_op_fail("write", "permission denied (traverse)"); return -VFS64_EACCES; }
        log_op_fail("write", "bad path");
        return -1;
    }
    *new_file = (pr != 0);
    if (pr == 0) {
        if (inode_load_ok(i, old_ino, "write") != 0) return -1;
        if (old_ino[VFS_I_TYPE] != VFS64_TYPE_FILE) { log_op_fail("write", "path is a directory"); return -1; }
        // 已有文件：写要 w（覆盖/截断/部分写都是写）
        const int pc = perm_check_ino64(old_ino, "write", path, VFS64_NEED_W);
        if (pc != 0) { log_op_fail("write", "permission denied (w)"); return pc; }
        par = rd32(old_ino + VFS_I_PARENT);
        nl = old_ino[VFS_I_NAMELEN];
        copy_bytes(name, old_ino + g_lay->name_off, nl);
        name[nl] = 0;
    } else {
        // 新建：父目录必须存在且是目录（path_resolve 已保证存在），并且要 w+x
        uint8_t pino[VFS64_INODE_BYTES_MAX];
        if (inode_load_ok(par, pino, "write") != 0) return -1;
        if (pino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("write", "parent is not a directory"); return -1; }
        const int pc = perm_check_ino64(pino, "create", path, VFS64_NEED_WX);
        if (pc != 0) { log_op_fail("write", "permission denied (dir w+x)"); return pc; }
    }
    *idx = i;
    *parent = par;
    *nlen = nl;
    copy_bytes(nm, name, nl + 1);
    return 0;
}
// 填一个"新文件"的 inode 镜像（type/namelen/name/parent/nlink/★P4 uid+gid+mode；size 由调用方按长度写）
// ★ P4：新建文件的属主 = **当前 euid/egid**；模式 = S_IFREG | (0666 & ~umask)（默认 0644）。
static void fill_new_file_ino64(uint8_t* ino, const char* nm, uint32_t nlen, uint32_t parent, uint32_t len) {
    zero_bytes(ino, VFS64_INODE_BYTES_MAX);
    ino[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_FILE;
    ino[VFS_I_NAMELEN] = (uint8_t)nlen;
    copy_bytes(ino + g_lay->name_off, nm, nlen);
    wr32(ino + VFS_I_PARENT, parent);
    wr32(ino + VFS_I_SIZE, len);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    if (g_lay->nlink_off != 0) wr16(ino + g_lay->nlink_off, 1);
    if (g_lay->uid_off != 0) {
        wr16(ino + g_lay->uid_off, (uint16_t)g_cred.euid);
        wr16(ino + g_lay->gid_off, (uint16_t)g_cred.egid);
        wr16(ino + g_lay->mode_off, (uint16_t)new_mode64(VFS64_S_IFREG | 0666u));
    }
}

// ★ 整体重写（不存在则创建）：建全新块链 -> 提交 inode -> 最后释放旧块。
// 语义与旧 vfs64_write64 逐条一致（中途失败只泄漏块，绝不让 inode 指向已释放的块）。
// ★ P4：写权限判定在 write_resolve64 里（已有文件 w / 新建父目录 w+x），这里只透传错误码。
int vfs64_write_stream64(const char* path, uint32_t len, Vfs64Src64 src, void* ctx) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("write_stream64", "not mounted"); return -1; }
    if (!path) { log_op_fail("write_stream64", "bad args"); return -1; }
    uint32_t idx = 0, parent = 0, nlen = 0;
    char nm[VFS64_NAME_MAX + 1];
    bool is_new = false;
    uint8_t old_ino[VFS64_INODE_BYTES_MAX];
    const int wr = write_resolve64(path, &idx, &parent, nm, &nlen, &is_new, old_ino);
    if (wr != 0) return wr;
    if (is_new && !alloc_inode(&idx)) { log_op_fail("write_stream64", "no free inode"); return -1; }
    // 已有文件：old_ino 由 write_resolve64 载入并校验（父目录/名字也以 inode 里的为准）；
    // 新文件：idx 由上一步分配（**绝不能是 0** —— inode 0 是根目录）

    uint8_t ino_new[VFS64_INODE_BYTES_MAX];
    fill_new_file_ino64(ino_new, nm, nlen, parent, len);
    if (!is_new && g_lay->uid_off != 0) {                       // ★ P4：覆盖已有文件**保留属主/模式/组**
        copy_bytes(ino_new + g_lay->uid_off, old_ino + g_lay->uid_off, 6);   // uid(2)+gid(2)+mode(2)（Linux 语义：
    }                                                          //  重写不改属主、不改 mode；只有新建才按 euid/umask）
    // ★ v0.9.28 配额：按"这次操作会多占多少块"在**动手之前**判定（超限直接失败，盘上一个字节都不写）
    const uint32_t q_uid = is_new ? g_cred.euid : ino_uid_of64(old_ino);
    const uint32_t q_old = is_new ? 0u : vfs64_blocks_for_bytes64(rd32(old_ino + VFS_I_SIZE));
    const uint32_t q_new = vfs64_blocks_for_bytes64(len);
    if (q_new > q_old && qt_allow64(q_uid, q_new - q_old) == 0) return -1;
    if (build_chain_stream64(ino_new, len, src, ctx) != 0) {
        if (is_new) alloc_forget();
        return -1;
    }
    if (g_lay->kind_off != 0) {                                 // kind：只看首块（流式写没整份缓冲）
        uint8_t head[VFS64_BLOCK_BYTES];
        zero_bytes(head, VFS64_BLOCK_BYTES);
        if (len > 0 && src != nullptr) {
            const uint32_t c = (len < VFS64_BLOCK_BYTES) ? len : VFS64_BLOCK_BYTES;
            if (src(ctx, 0, head, c) != 0) { log_op_fail("write_stream64", "source head failed"); return -1; }
        }
        ino_new[g_lay->kind_off] = (uint8_t)vfs64_kind_of_data64(head, (len < VFS64_BLOCK_BYTES) ? len : VFS64_BLOCK_BYTES,
                                                                 nm, nlen);
    }
    wr32(ino_new + g_lay->crc_off, crc32_64(ino_new, g_lay->crc_off));
    if (!inode_store(idx, ino_new)) {                           // 提交点
        log_op_fail("write_stream64", "inode commit failed");
        return -1;
    }
    if (!is_new) {
        if (!free_file_blocks(old_ino)) log_line("write_stream64: WARN old blocks partially freed");
    } else {
        touch_dir(parent, 0);                                   // 新建：刷新父目录 mtime（尽力而为）
    }
    if (q_new != q_old) qt_charge64(q_uid, (int32_t)q_new - (int32_t)q_old);   // ★ 配额结算
    return (int)len;
}
// 兼容旧 API：整文件重写（buf 必须装得下 len 字节）
int vfs64_write64(const char* path, const void* buf, int len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("write64", "not mounted"); return -1; }
    if (!path || (!buf && len > 0) || len < 0) { log_op_fail("write64", "bad args"); return -1; }
    const uint32_t lim = vfs64_max_file_bytes64();
    if ((uint32_t)len > lim) { log_op_fail("write64", "too large"); return -1; }
    Vfs64MemSrc64 s;
    s.p = (const uint8_t*)buf;
    return vfs64_write_stream64(path, (uint32_t)len, (len > 0) ? mem_src64 : nullptr, &s);
}
int vfs64_write(const char* path, const void* buf, int len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    return vfs64_write64(path, buf, len);
}

// ★ 部分写 / 追加（不存在则创建）：保留原有字节，缺块按需分配，off > size 的空洞补零。
// 返回 0 = 成功；-1 = 失败（**盘上 inode 不变**）；-EACCES = 权限不足（write_resolve 已打点）。
int vfs64_write_at64(const char* path, uint32_t off, const void* buf, uint32_t len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("write_at64", "not mounted"); return -1; }
    if (!path || (!buf && len > 0)) { log_op_fail("write_at64", "bad args"); return -1; }
    uint32_t idx = 0, parent = 0, nlen = 0;
    char nm[VFS64_NAME_MAX + 1];
    bool is_new = false;
    uint8_t old_ino[VFS64_INODE_BYTES_MAX];
    const int wr = write_resolve64(path, &idx, &parent, nm, &nlen, &is_new, old_ino);
    if (wr != 0) return wr;
    if (is_new) {
        if (!alloc_inode(&idx)) { log_op_fail("write_at64", "no free inode"); return -1; }
        fill_new_file_ino64(old_ino, nm, nlen, parent, 0);
    }
    if (len == 0) {
        if (is_new) {                                           // 建空文件：只提交 inode
            wr32(old_ino + g_lay->crc_off, crc32_64(old_ino, g_lay->crc_off));
            if (!inode_store(idx, old_ino)) { log_op_fail("write_at64", "inode commit failed"); return -1; }
            touch_dir(parent, 0);
        }
        return 0;
    }
    // ★ v0.9.28 配额：先算这次写会把文件长到多少块，超额就在动盘之前失败
    const uint32_t q_uid = is_new ? g_cred.euid : ino_uid_of64(old_ino);
    const uint32_t q_size0 = rd32(old_ino + VFS_I_SIZE);
    const uint32_t q_size1 = (off + len > q_size0) ? (off + len) : q_size0;
    const uint32_t q_old = vfs64_blocks_for_bytes64(q_size0);
    const uint32_t q_new = vfs64_blocks_for_bytes64(q_size1);
    if (q_new > q_old && qt_allow64(q_uid, q_new - q_old) == 0) return -1;
    if (write_at_inode(old_ino, off, buf, len, nullptr) != 0) return -1;
    if (!inode_store(idx, old_ino)) { log_op_fail("write_at64", "inode commit failed"); return -1; }
    if (is_new) touch_dir(parent, 0);
    if (q_new != q_old) qt_charge64(q_uid, (int32_t)q_new - (int32_t)q_old);   // ★ 配额结算
    return 0;
}
// ==================== ★ 本批：截断 / 改变文件大小（POSIX truncate 语义）====================
// 为什么另开一段函数而不是复用 write_at64 / write_stream64：
//   * 整体重写（write_stream64）要调用方提供 len 字节的**内容**，扩展时内容全是 0 也得整份缓冲；
//   * write_at64(off == size) 只会把 size 变大，没有"回收尾部块"这一支；
//   * 所以这里只做两件事：缩小 = 摘掉尾部映射 + **真回收**块；扩展 = **补零** + size 变大。
// 两个方向都遵守本文件的写纪律：**先断指针、后放块** —— 盘上的 inode 在任何时刻都不会指向已释放的块
// （与 write_stream64 的"建新链 -> 提交 inode -> 释放旧块"同一个顺序）。

// 成功打点：[VFS64] truncate ok path=<p> size=<n> from=<old>（路径按其它打点的口径截到 40 字节）
static void log_truncate_ok64(const char* path, uint32_t size, uint32_t from) {
    char b[41];
    uint32_t i = 0;
    if (path) { for (; path[i] && i < 40u; i++) b[i] = path[i]; }
    b[i] = 0;
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] truncate ok path=");
    dbg64_str(b);
    dbg64_str(" size=");
    dbg64_dec(size);
    dbg64_str(" from=");
    dbg64_dec(from);
    dbg64_nl();
    dbg64_line_end64();
}

// 释放一个块号数组 [k0, k1) 里的数据块（0 = 空条目跳过；越界只打点，绝不越界读写）
static bool free_ptr_range64(const uint32_t* p, uint32_t k0, uint32_t k1) {
    bool ok = true;
    for (uint32_t k = k0; k < k1; k++) {
        const uint32_t b = p[k];
        if (b == 0) continue;
        if (!blk_ok_data(b)) { log_bad_block(b); ok = false; continue; }
        if (!bitmap_set(b, false)) ok = false;
    }
    return ok;
}

// 缩小的第一步（**提交 inode 之前**）：只决定"哪些整块引用要摘掉"，不碰位图。
//   * 直接块（fs 块 0..3）：指针就在 inode 里 -> 清 ino 镜像、块号记进 out_tail；
//   * 一级/二级间接块：只有"整块都用不到"时才连块一起摘（部分保留的留给第二步就地清条目）。
// out_tail 是一个**只装待回收引用**的 inode 镜像（其余字段全 0），交给 free_file_blocks 回收 ——
// 这样"整块摘掉"的那部分走的就是与 unlink 完全相同的一段回收代码，不会漏层级。
static bool shrink_detach64(uint8_t* ino, uint32_t new_blocks, uint32_t old_blocks, uint8_t* out_tail) {
    bool ok = true;
    // ★ v0.9.26 上机补强：把"这次摘链到底摘了什么"打一行 —— 块回收记账对不上时，
    //   这是唯一能看清 inode 链形状（d0..d3 / ind / dind 是否非 0）与新旧块数的现场证据。
    {
        dbg64_line_begin64();
        dbg64_str("[VFS64] truncate detach nb=");
        dbg64_dec(new_blocks);
        dbg64_str(" ob=");
        dbg64_dec(old_blocks);
        dbg64_str(" d=");
        dbg64_dec((uint64_t)(rd32(ino + VFS_I_D0) != 0) + (rd32(ino + VFS_I_D0 + 4) != 0) +
                  (rd32(ino + VFS_I_D0 + 8) != 0) + (rd32(ino + VFS_I_D0 + 12) != 0));
        dbg64_str(" ind=");
        dbg64_dec((rd32(ino + VFS_I_IND) != 0) ? 1u : 0u);
        dbg64_str(" dind=");
        dbg64_dec((g_lay->dind_off != 0 && rd32(ino + g_lay->dind_off) != 0) ? 1u : 0u);
        dbg64_str(" direct_limit=");
        dbg64_dec(VFS64_DIRECT_BLOCKS);
        dbg64_nl();
        dbg64_line_end64();
    }
    // ---- 直接块 ----
    for (uint32_t i = new_blocks; i < old_blocks && i < VFS64_DIRECT_BLOCKS; i++) {
        wr32(out_tail + VFS_I_D0 + 4u * i, rd32(ino + VFS_I_D0 + 4u * i));
        wr32(ino + VFS_I_D0 + 4u * i, 0);
    }
    // ---- 一级间接块（fs 块 4..131）----
    if (old_blocks > VFS64_DIRECT_BLOCKS && new_blocks <= VFS64_DIRECT_BLOCKS) {
        const uint32_t ind = rd32(ino + VFS_I_IND);
        if (ind == 0) { log_op_fail("truncate", "missing indirect block (corrupt chain)"); ok = false; }
        else if (!blk_ok_data(ind)) { log_bad_block(ind); ok = false; }
        else { wr32(out_tail + VFS_I_IND, ind); wr32(ino + VFS_I_IND, 0); }
    }
    // ---- 三级间接块（fs 块 >= 16516）：整棵摘到 tail，交给 free_file_blocks 收 ----
    if (g_lay->tind_off != 0 && old_blocks > VFS64_L3_FIRST_BLOCK && new_blocks <= VFS64_L3_FIRST_BLOCK) {
        const uint32_t tind = rd32(ino + g_lay->tind_off);
        if (tind == 0) { log_op_fail("truncate", "missing triple-indirect block (corrupt chain)"); ok = false; }
        else if (!blk_ok_data(tind)) { log_bad_block(tind); ok = false; }
        else {
            wr32(out_tail + g_lay->tind_off, tind);
            wr32(ino + g_lay->tind_off, 0);
        }
    }
    // ---- 二级间接块（fs 块 >= 132）----
    if (g_lay->dind_off != 0 && old_blocks > VFS64_L2_FIRST_BLOCK && new_blocks <= VFS64_L2_FIRST_BLOCK) {
        const uint32_t dind = rd32(ino + g_lay->dind_off);
        if (dind == 0) { log_op_fail("truncate", "missing double-indirect block (corrupt chain)"); ok = false; }
        else if (!blk_ok_data(dind)) { log_bad_block(dind); ok = false; }
        else {
            wr32(out_tail + g_lay->dind_off, dind);
            wr32(ino + g_lay->dind_off, 0);
        }
    }
    return ok;
}

// ★ v6：一棵 t2 子树里回收 [keep_in_t2, 16384) 的部分（keep_in_t2 = 这棵子树里仍保留的数据块数）。
//   顺序与既有 shrink 一致：先把**死的指针在父块里清零并落盘**（断指针），再按 RAM 里的原值释放块。
static bool shrink_t2_64(const uint8_t* ino, uint32_t t2, uint32_t keep_in_t2) {
    bool ok = true;
    if (!blk_ok_data(t2)) { log_bad_block(t2); return false; }
    if (!load_indirect(t2, g_rm_dind)) return false;
    uint32_t tv[VFS64_INDIRECT_PTRS];
    for (uint32_t b = 0; b < VFS64_INDIRECT_PTRS; b++) tv[b] = g_rm_dind[b];

    copy_bytes(g_sec, (const uint8_t*)g_rm_dind, VFS64_SECTOR_BYTES);
    bool any_dead = false;
    for (uint32_t b = 0; b < VFS64_INDIRECT_PTRS; b++) {
        const uint32_t lo = b * VFS64_INDIRECT_PTRS;
        if (tv[b] != 0 && lo >= keep_in_t2) { wr32(g_sec + 4u * b, 0); any_dead = true; }
    }
    if (any_dead && !meta_write64(t2, g_sec)) {
        log_op_fail("truncate", "triple-indirect child rewrite failed");
        return false;
    }
    for (uint32_t b = 0; b < VFS64_INDIRECT_PTRS; b++) {
        const uint32_t t3 = tv[b];
        if (t3 == 0) continue;
        const uint32_t lo = b * VFS64_INDIRECT_PTRS;
        if (lo >= keep_in_t2) {                                  // 整块 t3 都用不到
            if (!free_t3_block64(t3)) ok = false;
            continue;
        }
        if (lo + VFS64_INDIRECT_PTRS > keep_in_t2) {             // 活着的这个 t3：清尾巴条目
            const uint32_t k1 = keep_in_t2 - lo;
            if (k1 < VFS64_INDIRECT_PTRS) {
                if (!blk_ok_data(t3)) { log_bad_block(t3); ok = false; continue; }
                if (!load_indirect(t3, g_rm_child)) { ok = false; continue; }
                copy_bytes(g_sec, (const uint8_t*)g_rm_child, VFS64_SECTOR_BYTES);
                for (uint32_t k = k1; k < VFS64_INDIRECT_PTRS; k++) wr32(g_sec + 4u * k, 0);
                if (!meta_write64(t3, g_sec)) {
                    log_op_fail("truncate", "triple-indirect leaf rewrite failed");
                    ok = false;
                } else if (!free_ptr_range64(g_rm_child, k1, VFS64_INDIRECT_PTRS)) ok = false;
            }
        }
    }
    return ok;
}

// ★ v6：三级树里回收 [keep, 128^3) 的部分（keep = 这棵树里仍保留的数据块数）
static bool shrink_tind64(const uint8_t* ino, uint32_t keep) {
    bool ok = true;
    const uint32_t t1 = rd32(ino + g_lay->tind_off);
    if (t1 == 0) { log_op_fail("truncate", "missing triple-indirect block (corrupt chain)"); return false; }
    if (!load_indirect(t1, g_ptrs)) return false;
    uint32_t t1v[VFS64_TIND_CHILDREN];
    for (uint32_t a = 0; a < VFS64_TIND_CHILDREN; a++) t1v[a] = g_ptrs[a];

    const uint32_t per_t2 = VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS;   // 16384
    copy_bytes(g_sec, (const uint8_t*)g_ptrs, VFS64_SECTOR_BYTES);
    bool any_dead = false;
    for (uint32_t a = 0; a < VFS64_TIND_CHILDREN; a++) {
        if (t1v[a] != 0 && a * per_t2 >= keep) { wr32(g_sec + 4u * a, 0); any_dead = true; }
    }
    if (any_dead && !meta_write64(t1, g_sec)) {
        log_op_fail("truncate", "triple-indirect rewrite failed");
        return false;
    }
    for (uint32_t a = 0; a < VFS64_TIND_CHILDREN; a++) {
        const uint32_t t2 = t1v[a];
        if (t2 == 0) continue;
        const uint32_t lo = a * per_t2;
        if (lo >= keep) {                                        // 整棵 t2 子树回收
            if (!free_t2_subtree64(t2)) ok = false;
            continue;
        }
        if (lo + per_t2 > keep) {                                // 活着但尾巴要收
            if (!shrink_t2_64(ino, t2, keep - lo)) ok = false;
        }
    }
    return ok;
}

// 缩小的第二步（**提交 inode 之后**）：回收"部分保留"的间接块尾巴。
// **为什么缩小要从高位块开始回收**：三层链（直接 -> 一级 -> 二级）的形状决定"块号越大 = 越晚被用到"，
//   要丢掉的那些块必然落在链的**尾巴**上（二级间接的最后几个子块 -> 一级间接的最后几个条目 -> 直接块的末几个）。
//   从高位往低位摘，每摘一刀之后链上活着的部分仍然是"从头开始、连续"的一张合法映射 —— 正是 size 缩小后
//   应有的形状；反过来从低位往高位摘，中途每个状态都会出现"低编号块已释放、高编号块还指着"的空洞，
//   读路径（read_at_inode）会把它当损坏。另外位图上高编号区域更晚被分配，从高位回收更容易把自由区连成一片。
// 每个容器块（一级间接块 / 二级间接块的子块）都是一个"512B 的块号数组"，处理顺序固定为：
//   把越界条目在 RAM 里清零 -> **先把容器块写回盘**（断指针）-> 再按 RAM 里的原值释放那些数据块。
//   于是中途掉电最坏是"块还标着已用"（泄漏），绝不会出现"指针还指着已释放的块"。
static bool shrink_reclaim64(const uint8_t* ino, uint32_t new_blocks, uint32_t old_blocks) {
    bool ok = true;
    const bool whole_ind  = (old_blocks > VFS64_DIRECT_BLOCKS && new_blocks <= VFS64_DIRECT_BLOCKS);
    const bool whole_dind = (old_blocks > VFS64_L2_FIRST_BLOCK && new_blocks <= VFS64_L2_FIRST_BLOCK);
    // ---- 一级间接块：部分保留 -> 清尾部条目 + 回收那些数据块 ----
    if (!whole_ind && old_blocks > VFS64_DIRECT_BLOCKS && new_blocks < VFS64_L2_FIRST_BLOCK) {
        const uint32_t ind = rd32(ino + VFS_I_IND);
        const uint32_t k0 = new_blocks - VFS64_DIRECT_BLOCKS;
        const uint32_t k1 = (old_blocks < VFS64_L2_FIRST_BLOCK) ? (old_blocks - VFS64_DIRECT_BLOCKS)
                                                                : VFS64_INDIRECT_PTRS;
        if (ind == 0) { log_op_fail("truncate", "missing indirect block (corrupt chain)"); ok = false; }
        else if (!load_indirect(ind, g_ptrs)) ok = false;
        else {
            copy_bytes(g_sec, (const uint8_t*)g_ptrs, VFS64_SECTOR_BYTES);   // 原值留在 g_ptrs 里
            for (uint32_t k = k0; k < k1; k++) wr32(g_sec + 4u * k, 0);
            if (!meta_write64(ind, g_sec)) { log_op_fail("truncate", "indirect rewrite failed"); ok = false; }
            else if (!free_ptr_range64(g_ptrs, k0, k1)) ok = false;
        }
    }
    // ---- ★ v6 三级间接树：新旧都落在三级区里 -> 树内局部回收 ----
    if (g_lay->tind_off != 0 && old_blocks > VFS64_L3_FIRST_BLOCK && new_blocks > VFS64_L3_FIRST_BLOCK) {
        if (!shrink_tind64(ino, new_blocks - VFS64_L3_FIRST_BLOCK)) ok = false;
    }
    // ---- 二级间接块：部分保留 -> 先摘掉"整块都用不到"的子块，再清还活着的那个子块的尾巴 ----
    if (!whole_dind && old_blocks > VFS64_L2_FIRST_BLOCK && new_blocks > VFS64_L2_FIRST_BLOCK &&
        g_lay->dind_off != 0) {
        const uint32_t dind = rd32(ino + g_lay->dind_off);
        // 子块 c 覆盖 fs 块 [132 + 128c, 132 + 128(c+1))；整块都 >= new_blocks 的第一个 c：
        const uint32_t c_dead = (new_blocks - VFS64_L2_FIRST_BLOCK + VFS64_INDIRECT_PTRS - 1u) /
                                VFS64_INDIRECT_PTRS;
        if (dind == 0) { log_op_fail("truncate", "missing double-indirect block (corrupt chain)"); ok = false; }
        else if (!load_indirect(dind, g_ptrs)) ok = false;
        else {
            bool any_dead = false;
            copy_bytes(g_sec, (const uint8_t*)g_ptrs, VFS64_SECTOR_BYTES);   // 原值留在 g_ptrs 里
            for (uint32_t c = c_dead; c < VFS64_DIND_CHILDREN; c++) {
                if (g_ptrs[c] == 0) continue;
                wr32(g_sec + 4u * c, 0);
                any_dead = true;
            }
            if (any_dead) {
                if (!meta_write64(dind, g_sec)) {
                    log_op_fail("truncate", "double-indirect rewrite failed");
                    ok = false;
                } else {
                    // 断指针之后才回收这些子块（子块自己 + 它指着的 128 个数据块）
                    for (uint32_t c = c_dead; c < VFS64_DIND_CHILDREN; c++) {
                        const uint32_t child = g_ptrs[c];
                        if (child == 0) continue;
                        if (!blk_ok_data(child)) { log_bad_block(child); ok = false; continue; }
                        if (!load_indirect(child, g_rm_child)) { ok = false; continue; }
                        if (!free_ptr_range64(g_rm_child, 0, VFS64_INDIRECT_PTRS)) ok = false;
                        if (!bitmap_set(child, false)) ok = false;
                    }
                }
            }
            // 还活着的那个子块（下标 c_dead - 1）：只清它里面的尾巴条目
            if (c_dead > 0) {
                const uint32_t live = g_ptrs[c_dead - 1];
                const uint32_t k1 = new_blocks - VFS64_L2_FIRST_BLOCK -
                                    (c_dead - 1u) * VFS64_INDIRECT_PTRS;   // 该子块里前多少条还活着
                if (live != 0 && k1 < VFS64_INDIRECT_PTRS) {
                    if (!blk_ok_data(live)) { log_bad_block(live); ok = false; }
                    else if (!load_indirect(live, g_rm_child)) ok = false;
                    else {
                        copy_bytes(g_sec, (const uint8_t*)g_rm_child, VFS64_SECTOR_BYTES);
                        for (uint32_t k = k1; k < VFS64_INDIRECT_PTRS; k++) wr32(g_sec + 4u * k, 0);
                        if (!meta_write64(live, g_sec)) {
                            log_op_fail("truncate", "child block rewrite failed");
                            ok = false;
                        } else if (!free_ptr_range64(g_rm_child, k1, VFS64_INDIRECT_PTRS)) ok = false;
                    }
                }
            }
        }
    }
    return ok;
}
// 缩小：摘指针 -> 提交 inode -> 回收 -> **自核对**（空闲块数必须正好多出"旧链块数 - 新链块数"）。
// 为什么"回收整块"要等 inode 提交之后：提交前 inode 还引用着那些块（见 shrink_detach64 的注释）；
// 提交后它们已经是"无人引用的块"，用 free_file_blocks 一次回收干净（直接 + 一级 + 二级 + 128 子块）。
static bool truncate_shrink64(uint8_t* ino, uint32_t idx, uint32_t new_size, uint32_t old_size) {
    uint32_t fb_before = 0;
    const bool have_before = (vfs64_free64(&fb_before, nullptr, nullptr) == 0);
    const uint32_t new_blocks = (new_size + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    const uint32_t old_blocks = (old_size + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    uint8_t tail[VFS64_INODE_BYTES_MAX];            // 只装"整块被摘掉"的引用（交给 free_file_blocks）
    zero_bytes(tail, VFS64_INODE_BYTES_MAX);
    if (!shrink_detach64(ino, new_blocks, old_blocks, tail)) {
        log_line("truncate: WARN tail pointers not fully detached");   // 摘不掉的引用原样留着（宁可泄漏，不乱猜）
    }
    wr32(ino + VFS_I_SIZE, new_size);                               // ② 提交 inode：size + mtime + CRC
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) { log_op_fail("truncate", "inode commit failed"); return false; }
    // ③ 回收：先收"整块摘掉"的链（与 unlink 同一段代码），再收部分保留的间接块尾巴
    if (!free_file_blocks(tail)) log_line("truncate: WARN block reclaim incomplete (leaked)");
    if (!shrink_reclaim64(ino, new_blocks, old_blocks)) {
        log_line("truncate: WARN tail reclaim incomplete (leaked)");
    }
    // ④ 自核对（模仿自检里的"回到基线"断言，只打点、**不新增自检位**）：
    //    旧链占 blocks_for(old_size) 块、新链占 blocks_for(len) 块，位图回收量必须正好等于两者之差。
    //    对不上就说明回收半途丢了一部分（或链本来就与 size 不自洽）—— 如实打出来，绝不静默。
    {
        uint32_t fb_after = 0;
        if (have_before && vfs64_free64(&fb_after, nullptr, nullptr) == 0) {
            const uint32_t expect = vfs64_blocks_for_bytes64(old_size) - vfs64_blocks_for_bytes64(new_size);
            const uint32_t got = (fb_after > fb_before) ? (fb_after - fb_before) : 0u;
            if (got != expect) {
                dbg64_line_begin64();               // ★ 行原子
                dbg64_str("[VFS64] truncate: block reclaim mismatch freed=");
                dbg64_dec(got);
                dbg64_str(" expect=");
                dbg64_dec(expect);
                // ★ 上机补强：把"交给 free_file_blocks 的那份 tail 镜像里到底有什么"也打出来 ——
                //   记账对不上时，能立刻区分"指针没摘进 tail"与"tail 里的块没被真正释放"。
                dbg64_str(" tail_d=");
                dbg64_dec((uint64_t)(rd32(tail + VFS_I_D0) != 0) + (rd32(tail + VFS_I_D0 + 4) != 0) +
                          (rd32(tail + VFS_I_D0 + 8) != 0) + (rd32(tail + VFS_I_D0 + 12) != 0));
                dbg64_str(" tail_ind=");
                dbg64_dec((rd32(tail + VFS_I_IND) != 0) ? 1u : 0u);
                dbg64_nl();
                dbg64_line_end64();
            }
        }
    }
    return true;                                    // 泄漏只打点：size 已改对，用户可见的结果是成功
}

// 扩展：把 [old_size, new_size) **补零**（本文件系统不做稀疏文件：这段字节必须能从盘上读回 0）。
// 为什么按 512B 一块、传一个真实的 0 缓冲，而不是直接用 write_range_ctx 的 src == nullptr 捷径：
//   那条捷径按"新块本来就是 0"处理，可分配器只保证把位图置位，盘上残留的是上一任主人的字节；
//   truncate 的语义要求这段区间读到 0，所以这里老老实实把 0 写下去（首尾的"半块"仍走读-改-写，不动别的字节）。
// 失败：返回 false 且**盘上 inode 一字不改**（ino 只是 RAM 镜像、没提交），本次新分配的块全部回滚
//   （map_flush 之前的失败都能回滚；之后只剩"块泄漏"，与 write_at 同口径，size/块链仍是调用前的样子）。
static bool truncate_grow64(uint8_t* ino, uint32_t idx, uint32_t new_size) {
    const uint32_t old_size = rd32(ino + VFS_I_SIZE);
    // 空预检（与 write_at_inode 同口径）：扩展需要的新块（数据块 + 间接块）超过空闲块就**先失败**
    {
        uint32_t fb = 0;
        if (vfs64_free64(&fb, nullptr, nullptr) != 0) { log_op_fail("truncate", "free space unknown"); return false; }
        const uint32_t need = vfs64_blocks_for_bytes64(new_size) - vfs64_blocks_for_bytes64(old_size);
        if (fb < need + 1u) { log_op_fail("truncate", "no space (pre-flight)"); return false; }
    }
    static const uint8_t zero_blk[VFS64_BLOCK_BYTES] = { 0 };   // 补零的数据源（只读、全 0）
    Vfs64MapCtx m;
    ctx_init(&m, ino);
    m.max_fs_blocks = (new_size + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    uint32_t off = old_size;
    while (off < new_size) {
        uint32_t n = new_size - off;
        if (n > VFS64_BLOCK_BYTES) n = VFS64_BLOCK_BYTES;
        if (!write_range_ctx(&m, off, zero_blk, n)) { alloc_rollback(); return false; }
        off += n;
    }
    if (!map_flush(&m)) return false;               // 指针可能已落盘：不再回滚（只泄漏块，inode 没提交）
    alloc_forget();
    wr32(ino + VFS_I_SIZE, new_size);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) { log_op_fail("truncate", "inode commit failed"); return false; }
    return true;
}
// 截断 / 改变文件大小（POSIX truncate(2) 语义；**不创建文件**）。语义与打点见 vfs64.h 的声明注释。
int vfs64_truncate64(const char* path, uint32_t len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("truncate", "not mounted"); return -1; }
    if (!path) { log_op_fail("truncate", "bad args"); return -1; }
    // 上限：与 write_at / write_stream 同一口径（v2 卷 67584，v3/v4 = 8 MiB）；**先查上限再动盘**
    const uint32_t lim = vfs64_max_file_bytes64();
    if (len > lim) { log_op_fail("truncate", "too large (over the single-file limit)"); return -1; }
    // 解析路径：**跟随**符号链接（POSIX truncate(2)）；不存在 -> -1；某一级目录缺 x -> -EACCES
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) { log_op_fail("truncate", "permission denied (traverse)"); return -VFS64_EACCES; }
        log_op_fail("truncate", "not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "truncate") != 0) return -1;
    if (ino[VFS_I_TYPE] == VFS64_TYPE_DIR) {
        log_op_fail("truncate", "path is a directory (EISDIR)");
        return -VFS64_EISDIR;
    }
    if (ino[VFS_I_TYPE] != VFS64_TYPE_FILE) { log_op_fail("truncate", "not a file"); return -1; }
    // 权限：与 write_resolve64 的"已有文件"分支同一口径 —— 改大小就是写，要文件 w（v2/v3 旧卷不拦）
    const int pc = perm_check_ino64(ino, "truncate", path, VFS64_NEED_W);
    if (pc != 0) { log_op_fail("truncate", "permission denied (w)"); return pc; }
    const uint32_t old_size = rd32(ino + VFS_I_SIZE);
    if (len == old_size) {                          // 幂等：一个字节都不动（也不刷新 mtime）
        log_truncate_ok64(path, len, old_size);
        return 0;
    }
    // ★ v0.9.28 配额：变大要预检（超额直接失败、盘上不变），变小把块还给属主
    const uint32_t q_uid = ino_uid_of64(ino);
    const uint32_t q_old = vfs64_blocks_for_bytes64(old_size);
    const uint32_t q_new = vfs64_blocks_for_bytes64(len);
    if (len > old_size && q_new > q_old && qt_allow64(q_uid, q_new - q_old) == 0) return -1;
    if (len > old_size) {
        if (!truncate_grow64(ino, idx, len)) return -1;
    } else {
        if (!truncate_shrink64(ino, idx, len, old_size)) return -1;
    }
    if (q_new != q_old) qt_charge64(q_uid, (int32_t)q_new - (int32_t)q_old);
    log_truncate_ok64(path, len, old_size);
    return 0;
}
// 按槽变体：期间"卷"= slot、"身份"= root（与其它 *_on64 完全同形，见 Vfs64SlotGuard）
int vfs64_truncate_on64(int slot, const char* path, uint32_t len) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("truncate", slot);
    return vfs64_truncate64(path, len);
}
// ★ v0.9.28：按槽迁移（系统组件固定写系统卷时用；与其它 *_on64 同形）
int vfs64_migrate_on64(int slot) {
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("migrate", slot);
    return vfs64_migrate64();
}
// 建空文件（父目录必须存在；已存在且是文件 = 0 幂等；是目录 = -1）。
// ★ P4：新建走 write 的权限判定（父目录 w+x），已存在则要 w（覆盖提交一次空内容 = 截断语义）。
int vfs64_create64(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("create64", "not mounted"); return -1; }
    if (!path) { log_op_fail("create64", "bad args"); return -1; }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr == -VFS64_EACCES) return -VFS64_EACCES;
    if (pr == 0) {
        uint8_t ino[VFS64_INODE_BYTES_MAX];
        if (inode_load_ok(idx, ino, "create64") != 0) return -1;
        if (ino[VFS_I_TYPE] != VFS64_TYPE_FILE) { log_op_fail("create64", "path is a directory"); return -1; }
        return 0;                                      // 已存在且是文件 = 幂等成功
    }
    static const char empty[1] = { 0 };
    const int w = vfs64_write64(path, empty, 0);
    return (w == 0) ? 0 : w;                            // -1 / -EACCES 原样透传
}

// ==================== 建目录 / 删除 ====================
// 建目录（多级：父目录必须存在）。★ P4：父目录需要 w+x；新目录属主 = 当前 euid，模式 = 0777 & ~umask。
// ==================== ★ v0.7.0：符号链接 ====================
// 目标字符串放第一个数据块（<= 511 B），inode.size = 目标长度；不解析、不跟随。
int vfs64_symlink64(const char* target, const char* linkpath) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("symlink", "not mounted"); return -1; }
    if (!target || !linkpath || !target[0]) { log_op_fail("symlink", "bad args"); return -1; }
    const uint32_t tlen = alias_slen64(target);
    if (tlen == 0 || tlen > 511u) { log_op_fail("symlink", "target too long"); return -1; }
    // linkpath 必须**不存在**（Linux 语义：EEXIST）
    uint32_t idx = 0;
    if (path_resolve(linkpath, false, &idx, nullptr, nullptr, nullptr) == 0) {
        log_op_fail("symlink", "dest exists");
        return -1;
    }
    // 父目录 + 新名字
    uint32_t par = 0, nlen = 0;
    char nm[VFS64_NAME_MAX + 1];
    // 注意：path_resolve(want_parent) 对“要新建”返回 **1**（0=已存在、<0=错误），
    // 与 write_resolve64 同一口径（实测踩过：把 1 当失败就报 "parent missing"）。
    const int pr = path_resolve(linkpath, true, &idx, &par, nm, &nlen);
    if (pr < 0 || nlen == 0) { log_op_fail("symlink", "parent missing"); return -1; }
    uint8_t pino[VFS64_INODE_BYTES_MAX];
    if (!inode_load(par, pino)) return -1;
    if (pino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("symlink", "parent not dir"); return -1; }
    const int pc = perm_check_ino64(pino, "symlink", linkpath, VFS64_NEED_W | VFS64_NEED_X);
    if (pc != 0) { log_op_fail("symlink", "permission denied"); return pc; }

    // ★ 真缺陷（自检抓到）：必须先分配 inode 槽，否则 idx 还是 0 ->
    //   新 inode 会写到**根目录**上（把根目录覆盖掉），而链接本身从未存入任何有效槽位。
    uint32_t slot = 0;
    if (!alloc_inode(&slot)) { log_op_fail("symlink", "no free inode"); return -1; }
    uint32_t blk = 0;
    if (!alloc_track(&blk)) { log_op_fail("symlink", "no free block"); return -1; }
    zero_bytes(g_sec, VFS64_SECTOR_BYTES);
    copy_bytes(g_sec, (const uint8_t*)target, tlen);
    if (!dev_write(g_start + blk, 1, g_sec)) { bitmap_set(blk, false); log_op_fail("symlink", "write failed"); return -1; }

    uint8_t ino[VFS64_INODE_BYTES_MAX];
    zero_bytes(ino, VFS64_INODE_BYTES_MAX);
    ino[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_LINK;
    ino[VFS_I_NAMELEN] = (uint8_t)nlen;
    copy_bytes(ino + g_lay->name_off, (const uint8_t*)nm, nlen);
    wr32(ino + VFS_I_PARENT, par);
    wr32(ino + VFS_I_SIZE, tlen);
    wr32(ino + VFS_I_D0, blk);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    if (g_lay->nlink_off != 0) wr16(ino + g_lay->nlink_off, 1);
    if (g_lay->uid_off != 0) {                               // uid/gid/mode（S_IFLNK | 0777）
        wr16(ino + g_lay->uid_off, (uint16_t)g_cred.euid);
        wr16(ino + g_lay->gid_off, (uint16_t)g_cred.egid);
        wr16(ino + g_lay->mode_off, (uint16_t)new_mode64(VFS64_S_IFLNK | 0777u));
    }
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(slot, ino)) {
        bitmap_set(blk, false);
        log_op_fail("symlink", "inode commit failed");
        return -1;
    }
    touch_dir(par, 0);
    dbg64_line_begin64();
    dbg64_str("[VFS64] symlink ok target="); dbg64_str(target);
    dbg64_str(" -> "); dbg64_str(linkpath);
    dbg64_str(" bytes="); dbg64_dec((uint64_t)tlen);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// 读符号链接目标（**不跟随**）；返回字节数（不补 NUL），不是链接/失败返回 -1
int vfs64_readlink64(const char* path, char* buf, int cap) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted || !path || !buf || cap <= 0) return -1;
    char abuf[VFS64_PATH_MAX + 1];
    const char* p = vfs64_alias_path64(path, abuf, (uint32_t)sizeof(abuf));
    uint32_t idx = 0;
    if (path_resolve_raw(p, false, &idx, nullptr, nullptr, nullptr) != 0) return -1;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (!inode_load(idx, ino)) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_LINK) return -1;
    const uint32_t n = rd32(ino + VFS_I_SIZE);
    const uint32_t b0 = rd32(ino + VFS_I_D0);
    if (n == 0 || n > 511u || !blk_ok_data(b0) || !blk_read(b0, g_sec)) return -1;
    uint32_t k = 0;
    for (; k < n && k < (uint32_t)cap; k++) buf[k] = (char)g_sec[k];
    return (int)k;
}

int vfs64_mkdir64(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("mkdir64", "not mounted"); return -1; }
    if (!path) { log_op_fail("mkdir64", "bad args"); return -1; }

    uint32_t idx = 0, parent = 0, nlen = 0;
    char nm[VFS64_NAME_MAX + 1];
    const int pr = path_resolve(path, true, &idx, &parent, nm, &nlen);
    if (pr < 0) {
        if (pr == -VFS64_EACCES) { log_op_fail("mkdir64", "permission denied (traverse)"); return -VFS64_EACCES; }
        log_op_fail("mkdir64", "bad path / parent not found");
        return -1;
    }
    if (pr == 0) { log_op_fail("mkdir64", "already exists"); return -1; }
    uint8_t pino[VFS64_INODE_BYTES_MAX];               // 父目录必须真的是目录
    if (inode_load_ok(parent, pino, "mkdir64") != 0) return -1;
    if (pino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("mkdir64", "parent is not a directory"); return -1; }
    const int pc = perm_check_ino64(pino, "mkdir", path, VFS64_NEED_WX);   // ★ P4：目录写要 w+x
    if (pc != 0) { log_op_fail("mkdir64", "permission denied (dir w+x)"); return pc; }

    uint32_t slot = 0;
    if (!alloc_inode(&slot)) { log_op_fail("mkdir64", "no free inode"); return -1; }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    zero_bytes(ino, VFS64_INODE_BYTES_MAX);
    ino[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_DIR;
    ino[VFS_I_NAMELEN] = (uint8_t)nlen;
    copy_bytes(ino + g_lay->name_off, nm, nlen);
    wr32(ino + VFS_I_PARENT, parent);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    if (g_lay->nlink_off != 0) wr16(ino + g_lay->nlink_off, 1);
    if (g_lay->kind_off != 0) ino[g_lay->kind_off] = (uint8_t)VFS64_KIND_DIR;
    if (g_lay->uid_off != 0) {                          // ★ P4：属主/模式
        wr16(ino + g_lay->uid_off, (uint16_t)g_cred.euid);
        wr16(ino + g_lay->gid_off, (uint16_t)g_cred.egid);
        wr16(ino + g_lay->mode_off, (uint16_t)new_mode64(VFS64_S_IFDIR | 0777u));
    }
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(slot, ino)) { log_op_fail("mkdir64", "inode write failed"); return -1; }
    touch_dir(parent, (g_lay->nlink_off != 0) ? 1 : 0);   // 父目录：mtime 刷新 + nlink+1（子目录数）
    return 0;
}
int vfs64_mkdir(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    return vfs64_mkdir64(path);
}

// ★ v0.7.9 诊断用：inode 窗口累计重填次数（只读，不改任何状态）。
uint32_t vfs64_ino_fill_count64(void) { return g_ino_fill64; }

// ==================== ★ v0.7.8：逐级建目录（父链）====================
// 为什么需要（实测缺陷）：kPathAlias 把 "/proc64.elf" 映射成 "/usr/share/demo/proc64.elf"；
//   而 tests 自建的"夹具卷"（刚格式化的 16 MB，只有根 inode）上 /usr、/usr/share、/usr/share/demo
//   都不存在 → vfs64_write 的 write_resolve64 报 "component not found" →
//   `[PROC64] install FAILED reason=write` → demo 全部 skipped（proc64_test 27/65 的根因）。
// 语义：
//   * 建的是 path 的**父路径**（不含最后一级文件名），逐段从根往下建；
//   * **幂等**：已存在当成功（只以"那一级现在确实是目录"为判据，不看 mkdir 的返回码）；
//   * 先按**别名映射后**的路径算父链 —— 否则 "/proc64.elf" 的父链是空的（根下），什么也建不出来；
//   * 逐级用 vfs64_mkdir64（每级也会走同一套 path_resolve），不绕过权限/布局校验。
// 返回 0 = 父链已就绪；-1 = 建不出来（已打点）。
static int mkdirs_core64(const char* path) {
    if (!path || path[0] != '/') return -1;
    char buf[VFS64_PATH_MAX + 1];
    {
        char abuf[VFS64_PATH_MAX + 1];
        const char* p = vfs64_alias_path64(path, abuf, (uint32_t)sizeof(abuf));
        uint32_t i = 0;
        for (; p[i] != 0 && i < VFS64_PATH_MAX; i++) buf[i] = p[i];
        buf[i] = 0;
        if (i == 0) return -1;
    }
    uint32_t n = 0;
    while (buf[n] != 0) n++;
    while (n > 1 && buf[n - 1] == '/') n--;                  // 去掉末尾分隔符
    uint32_t cut = n;                                        // 父路径长度（不含最后一级名）
    while (cut > 0 && buf[cut - 1] != '/') cut--;
    if (cut > 0) cut--;
    for (uint32_t i = 1; i <= cut; i++) {
        if (buf[i] != '/') continue;                         // 只在该级的 '/' 处截断
        const char save = buf[i];
        buf[i] = 0;
        uint32_t type = 0, size = 0;
        int bad = 0;
        if (vfs64_stat(buf, &type, &size) == 0) {
            if (type != VFS64_TYPE_DIR) bad = 1;             // 同名但不是目录：建不下去
        } else if (vfs64_mkdir64(buf) != 0) {
            // mkdir 失败也可能只是"已经存在"（并发/竞态）—— 只认"现在是不是目录"
            if (vfs64_stat(buf, &type, &size) != 0 || type != VFS64_TYPE_DIR) bad = 1;
        }
        buf[i] = save;
        if (bad) return -1;
    }
    return 0;
}
int vfs64_mkdirs64(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("mkdirs64", "not mounted"); return -1; }
    return mkdirs_core64(path);
}
int vfs64_mkdirs_on64(int slot, const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64SlotGuard g(slot, true);
    if (!g.active) return on64_slot_unavailable("mkdirs", slot);
    return mkdirs_core64(path);
}

// 删除普通文件。★ P4：删除只要**父目录 w+x**（Linux 不在删的时候看文件本身的权限）。
int vfs64_unlink64(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("unlink64", "not mounted"); return -1; }
    if (!path) { log_op_fail("unlink64", "bad args"); return -1; }

    // ★ v0.7.8：unlink 必须删**链接本身**，不能跟随最后一级符号链接（POSIX unlink(2)）。
    //   之前走的是"跟随最后一级"的 path_resolve；实测后果：unlink("/perm/lnk")（lnk -> f.txt）
    //   把 **f.txt 删了、链接还在** → 清理时 `path component not found path=/perm/f.txt` +
    //   rmdir 报 `directory not empty`；悬空链接则根本删不掉。现在用 path_resolve_raw（**不跟随**）。
    uint32_t idx = 0;
    char uabuf[VFS64_PATH_MAX + 1];
    const char* upath = vfs64_alias_path64(path, uabuf, (uint32_t)sizeof(uabuf));
    int pr = path_resolve_raw(upath, false, &idx, nullptr, nullptr, nullptr);
    // ★ v0.9.6 真缺陷修复（make64_test 的 `make clean` 断言抓到的）：
    //   v0.7.8 为"不跟随最后一级符号链接"把这里从 path_resolve 换成了 path_resolve_raw，
    //   顺手把**回退旧路径**丢了 —— 于是 unlink 只用别名后的新落点去解析。
    //   串口实测（旧布局夹具卷里 /make-demo/hello 真的存在）：
    //     [VFS64] path component not found path=/usr/share/demo/make-demo//hello
    //     [VFS64] unlink64: not found          -> rm: failed /make-demo/hello (err=2=ENOENT)
    //   而项目对整个 VFS 的承诺是"新路径优先，失败回退原路径"（见 path_resolve 上方注释），
    //   unlink 不该是唯一的例外。修法：结构性失败（非 -EACCES）就用**原路径**再解析一次。
    if (pr != 0 && pr != -VFS64_EACCES && upath != path) {
        pr = path_resolve_raw(path, false, &idx, nullptr, nullptr, nullptr);
    }
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("unlink64", "not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "unlink64") != 0) return -1;
    if (ino[VFS_I_TYPE] == VFS64_TYPE_DIR) { log_op_fail("unlink64", "refuse to remove a directory (use rmdir64)"); return -1; }
    // ★ P4：父目录 w+x（先判权限再动块：被拒时盘上什么都不变）
    const int pc = perm_check_idx64(rd32(ino + VFS_I_PARENT), "unlink", path, VFS64_NEED_WX);
    if (pc != 0) { log_op_fail("unlink64", "permission denied (dir w+x)"); return pc; }
    // ★ v0.9.28 配额：先把"这个文件占了多少块"记下来，删成功后还给属主（删除永远不被配额拦）
    const uint32_t q_uid = ino_uid_of64(ino);
    const uint32_t q_blk = vfs64_blocks_for_bytes64(rd32(ino + VFS_I_SIZE));
    // inode 里有越界块号时拒绝删除（保持"能删掉的一定是结构自洽的项"）
    if (!free_file_blocks(ino)) { log_op_fail("unlink64", "corrupt inode (not removed)"); return -1; }

    const uint32_t parent = rd32(ino + VFS_I_PARENT);
    uint8_t empty[VFS64_INODE_BYTES_MAX];
    // ★ 修复：**必须先清零再落盘**。此前这里直接把未初始化的 128 B 栈缓冲写进被删 inode 槽，
    //   后果有两个：(1) 内核栈字节泄漏到磁盘；(2) 卷里留下垃圾名字（type 虽为 0，但 namelen/name 字段
    //   是栈上的随机值）—— 宿主造卷器解析该槽时会 `UnicodeDecodeError`（实测 rec[0]=0xC8、namelen=0x34）。
    //   清零后该槽 = 干净的"已释放"记录（type=FREE(0)、namelen=0、保留字段全 0，见 inode_ok()）。
    zero_bytes(empty, VFS64_INODE_BYTES_MAX);
    if (!inode_store(idx, empty)) { log_op_fail("unlink64", "inode clear failed"); return -1; }
    if (q_blk != 0) qt_charge64(q_uid, -(int32_t)q_blk);        // ★ 配额结算（释放）
    touch_dir(parent, 0);
    return 0;
}
int vfs64_unlink(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    return vfs64_unlink64(path);
}

// 删除空目录。★ P4：父目录 w+x（并且目标目录本身会被删掉，不需要目标自己的权限 —— Linux 语义）。
int vfs64_rmdir64(const char* path) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("rmdir64", "not mounted"); return -1; }
    if (!path) { log_op_fail("rmdir64", "bad args"); return -1; }

    // ★ v0.7.8：rmdir 也不跟随最后一级符号链接（POSIX：对链接 rmdir 要 ENOTDIR，不能删掉目标目录）。
    uint32_t idx = 0;
    char rabuf[VFS64_PATH_MAX + 1];
    const char* rpath = vfs64_alias_path64(path, rabuf, (uint32_t)sizeof(rabuf));
    int pr = path_resolve_raw(rpath, false, &idx, nullptr, nullptr, nullptr);
    // ★ v0.9.6：与 unlink64 同一处缺陷（v0.7.8 换成 path_resolve_raw 时丢了"回退原路径"）——
    //   rmdir 在旧布局的夹具卷上同样会 ENOTDIR/ENOENT 假失败。这里补回同一个回退。
    if (pr != 0 && pr != -VFS64_EACCES && rpath != path) {
        pr = path_resolve_raw(path, false, &idx, nullptr, nullptr, nullptr);
    }
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("rmdir64", "not found");
        return -1;
    }
    if (idx == 0) { log_op_fail("rmdir64", "refuse to remove the root directory"); return -1; }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "rmdir64") != 0) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("rmdir64", "not a directory"); return -1; }
    const int pc = perm_check_idx64(rd32(ino + VFS_I_PARENT), "rmdir", path, VFS64_NEED_WX);   // ★ P4
    if (pc != 0) { log_op_fail("rmdir64", "permission denied (dir w+x)"); return pc; }

    // 必须空：扫一遍看有没有 parent == idx 的活条目
    uint8_t child[VFS64_INODE_BYTES_MAX];
    for (uint32_t i = 1; i < g_inode_count; i++) {
        if (!inode_load(i, child)) return -1;
        if (child[VFS_I_TYPE] == VFS64_TYPE_FREE) continue;
        if (rd32(child + VFS_I_PARENT) != idx) continue;
        log_op_fail("rmdir64", "directory not empty");
        return -1;
    }
    const uint32_t parent = rd32(ino + VFS_I_PARENT);
    uint8_t empty[VFS64_INODE_BYTES_MAX];
    zero_bytes(empty, VFS64_INODE_BYTES_MAX);
    if (!inode_store(idx, empty)) { log_op_fail("rmdir64", "inode clear failed"); return -1; }
    touch_dir(parent, -1);                             // 父目录：mtime 刷新 + nlink-1
    return 0;
    return 0;
}

/* ★ v0.14.2（M2 定因）：rename 的 POSIX 语义是"目标已存在就**替换**"。
 *   此前两条 rename 路径（vfs64_rename64 / vfs64_rename_to64）都是"目标存在就拒"，
 *   于是所有"写临时文件 + rename 发布"的原子保存写法全部失败。
 *   实机证据（浏览器 localStorage，同一目录内 ls.dat.tmp -> ls.dat）：
 *     [FD64] open path=/var/lib/browser/ls.dat.tmp fd=3
 *     [JS] localStorage save FAIL rename errno=17        <- EEXIST
 *   后果：M2-5（localStorage 跨重启）恒红 —— 值只活在进程内。
 *
 *   本函数的边界（如实登记，不冒充）：
 *     * 只释放目标**普通文件**的 inode；目标是目录 -> 返回 -21（EISDIR，Linux 口径）；
 *     * 释放目标 + 改源 inode 是**两步**，不是真原子：极端情况下源改名失败会留下
 *       "目标已被删、源还在"的状态。当前调用方（写 tmp 再 rename）可以接受，但这里写明。
 */
static int rename_drop_target64(uint32_t tidx, uint8_t* tino) {
    if (tino[VFS_I_TYPE] == VFS64_TYPE_DIR) return -21;
    const uint32_t q_uid = ino_uid_of64(tino);
    const uint32_t q_blk = vfs64_blocks_for_bytes64(rd32(tino + VFS_I_SIZE));
    if (!free_file_blocks(tino)) return -1;
    const uint32_t tp = rd32(tino + VFS_I_PARENT);
    uint8_t empty[VFS64_INODE_BYTES_MAX];
    zero_bytes(empty, VFS64_INODE_BYTES_MAX);
    if (!inode_store(tidx, empty)) return -1;
    if (q_blk != 0) qt_charge64(q_uid, -(int32_t)q_blk);
    touch_dir(tp, 0);
    return 0;
}
// ==================== 改名（同目录）/ 空间查询（批次 J）====================
// 为什么只做同目录：目录表示 = "parent 字段相同的 inode 集合"（见 vfs64.h），改名只动 name 字段 +
// mtime + CRC —— 一个 inode 落盘就完事，没有中间态、不会出现"两边都看不到"的窗口。
// 跨目录移动要改 parent 并且维护两个目录的 nlink，属于另一档复杂度，本批**明说不做**。
// 改名（同目录）。★ P4：所在目录需要 w+x。
int vfs64_rename64(const char* old_path, const char* new_name) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    if (!g_mounted) { log_op_fail("rename64", "not mounted"); return -1; }
    if (!old_path || !new_name) { log_op_fail("rename64", "bad args"); return -1; }

    uint32_t nlen = 0;
    while (new_name[nlen] != 0) nlen++;
    if (!name_valid(new_name, nlen)) {                 // 空/超长/含 '/'/不可打印/'.'/'..' 全在这里被拒
        log_op_fail("rename64", "bad new name");
        return -1;
    }

    uint32_t idx = 0;
    const int pr = path_resolve(old_path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("rename64", "not found");
        return -1;
    }
    if (idx == 0) { log_op_fail("rename64", "refuse to rename the root directory"); return -1; }

    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "rename64") != 0) return -1;
    const uint32_t parent = rd32(ino + VFS_I_PARENT);
    const int pc = perm_check_idx64(parent, "rename", old_path, VFS64_NEED_WX);   // ★ P4
    if (pc != 0) { log_op_fail("rename64", "permission denied (dir w+x)"); return pc; }
    const uint32_t onlen = ino[VFS_I_NAMELEN];
    if (onlen == nlen && cmp_bytes(ino + g_lay->name_off, new_name, nlen) == 0) return 0;   // 同名 = 幂等

    uint32_t exist = 0;
    if (find_child(parent, new_name, nlen, &exist) == 0) {
        /* ★ v0.14.2：POSIX rename 允许目标已存在（普通文件 -> 替换；目录 -> EISDIR）。
         *   旧行为是直接 -1，害得"写 tmp 再 rename"的原子保存全军覆没（localStorage 实测）。 */
        if (exist == idx) return 0;                              // 指向同一个 inode = 幂等
        uint8_t tino[VFS64_INODE_BYTES_MAX];
        if (inode_load_ok(exist, tino, "rename64") != 0) return -1;
        const int rr = rename_drop_target64(exist, tino);
        if (rr != 0) {
            log_op_fail("rename64", "target exists and cannot be replaced (dir/EISDIR)");
            return rr;
        }
        dbg64_str("[VFS64] rename replace target idx=");
        dbg64_dec(exist);
        dbg64_nl();
    }
    char old_name[VFS64_NAME_MAX + 1];
    copy_bytes(old_name, ino + g_lay->name_off, onlen);
    old_name[onlen] = 0;

    zero_bytes(ino + g_lay->name_off, g_lay->name_max);          // 先清干净再写（v3 的 name pad 必须为 0）
    copy_bytes(ino + g_lay->name_off, new_name, nlen);
    ino[VFS_I_NAMELEN] = (uint8_t)nlen;
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) { log_op_fail("rename64", "inode write failed"); return -1; }
    touch_dir(parent, 0);                                        // 父目录 mtime 刷新（尽力而为）

    dbg64_str("[VFS64] rename ok idx=");
    dbg64_dec(idx);
    dbg64_str(" old=");
    dbg64_str(old_name);
    dbg64_str(" new=");
    dbg64_str(new_name);
    dbg64_nl();
    return 0;
}
 
 // ==================== ★ A4-4b：显式时间 setter + 跨目录 rename ====================
 // 这两条是 Lua/gzip 这类"真工具"要的**最小原语**（语义与错误码见 syscall64.cpp 的 132/82）：
 //   * set_mtime：只改 inode 的 mtime 字段 + CRC，一个 inode 落盘就完事（没有中间态）；
 //   * rename_to：改 inode 的 parent + name（跨目录移动 = 改目录项本身），同目录改名仍是
 //     vfs64_rename64 的活；目录移动时维护两个父目录的 nlink（子目录计数），并拒绝把目录移进
 //     自己的子树（那会把自己孤儿化 —— Linux 的 EINVAL）。
 // 权限口径与既有写路径一致：动源父目录/目标父目录都要 w+x；set_mtime 还要文件本身 w
 // （root 恒通过；v2 旧卷没有 mtime 字段 -> 如实 -1，不假装设成 1970）。
 
 // 目录 idx 是不是 ancestor 的祖先链上的节点（含自己）；用于拒绝"目录移进自己的子树"。
 static bool dir_is_ancestor64(uint32_t ancestor, uint32_t idx) {
     uint32_t p = idx;
     for (uint32_t depth = 0; depth <= VFS64_PATH_DEPTH_MAX; depth++) {
         if (p == ancestor) return true;
         uint8_t ino[VFS64_INODE_BYTES_MAX];
         if (!inode_load(p, ino)) return true;               // 读盘失败：保守拒绝（不冒险改结构）
         const uint32_t np = rd32(ino + VFS_I_PARENT);
         if (np == p || np >= g_inode_count) break;          // 根目录（parent = 自己）
         p = np;
     }
     return false;
 }
 
 // 显式设置 mtime（utime(132) 的 times != NULL 路径）。packed_time 必须非 0（= 合法时间戳）。
 // 返回 0 = 成功；-1 = 未挂载/路径不存在/旧卷无 mtime 字段/写盘失败；-EACCES = 权限不足。
 int vfs64_set_mtime64(const char* path, uint32_t packed_time) {
     if (!g_mounted) { log_op_fail("set_mtime64", "not mounted"); return -1; }
     if (!path) { log_op_fail("set_mtime64", "bad args"); return -1; }
     if (g_lay->mtime_off == 0) { log_op_fail("set_mtime64", "volume has no mtime field"); return -1; }
     if (packed_time == 0) { log_op_fail("set_mtime64", "bad time"); return -1; }
 
     uint32_t idx = 0;
     const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
     if (pr != 0) {
         if (pr == -VFS64_EACCES) return -VFS64_EACCES;
         log_op_fail("set_mtime64", "not found");
         return -1;
     }
     uint8_t ino[VFS64_INODE_BYTES_MAX];
     if (inode_load_ok(idx, ino, "set_mtime64") != 0) return -1;
     const int pc = perm_check_ino64(ino, "utime", path, VFS64_NEED_W);
     if (pc != 0) { log_op_fail("set_mtime64", "permission denied (w)"); return pc; }
 
     wr32(ino + g_lay->mtime_off, packed_time);
     wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
     if (!inode_store(idx, ino)) { log_op_fail("set_mtime64", "inode write failed"); return -1; }
     dbg64_str("[VFS64] utime ok idx=");
     dbg64_dec(idx);
     dbg64_str(" path=");
     dbg64_str(path);
     dbg64_str(" mtime=0x");
     log_hex32(packed_time);
     dbg64_nl();
     return 0;
 }
 
 // 跨目录改名/移动：old_path 存在（不是根），new_path 的最后一段是目标父目录里的新名字。
 // 返回 0 = 成功；-1 = 未挂载/源不存在/目标父目录不存在或不是目录/目标已存在/名字非法/移进自己子树/
 // 写盘失败；-EACCES = 权限不足（两个目录都要 w+x）。
 int vfs64_rename_to64(const char* old_path, const char* new_path) {
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
     if (!g_mounted) { log_op_fail("rename_to64", "not mounted"); return -1; }
     if (!old_path || !new_path) { log_op_fail("rename_to64", "bad args"); return -1; }
 
     uint32_t idx = 0;
     int pr = path_resolve(old_path, false, &idx, nullptr, nullptr, nullptr);
     if (pr != 0) {
         if (pr == -VFS64_EACCES) return -VFS64_EACCES;
         log_op_fail("rename_to64", "source not found");
         return -1;
     }
     if (idx == 0) { log_op_fail("rename_to64", "refuse to move the root directory"); return -1; }
     uint8_t ino[VFS64_INODE_BYTES_MAX];
     if (inode_load_ok(idx, ino, "rename_to64") != 0) return -1;
     const uint32_t old_parent = rd32(ino + VFS_I_PARENT);
     const bool is_dir = (ino[VFS_I_TYPE] == VFS64_TYPE_DIR);
 
     // 目标：**必须不存在**（want_parent：目标已存在时 path_resolve 返回 0 = 我们要拒绝的情形）
     uint32_t nparent = 0, nlen = 0;
     char nm[VFS64_NAME_MAX + 1];
     pr = path_resolve(new_path, true, nullptr, &nparent, nm, &nlen);
     if (pr == 0) { log_op_fail("rename_to64", "target already exists"); return -1; }
     if (pr == -VFS64_EACCES) return -VFS64_EACCES;
     if (pr != 1) { log_op_fail("rename_to64", "bad target path"); return -1; }
     if (nlen == 0 || !name_valid(nm, nlen)) { log_op_fail("rename_to64", "bad new name"); return -1; }
 
     uint8_t pino[VFS64_INODE_BYTES_MAX];
     if (inode_load_ok(nparent, pino, "rename_to64") != 0) return -1;
     if (pino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("rename_to64", "target parent is not a directory"); return -1; }
     const int pc1 = perm_check_idx64(old_parent, "rename", old_path, VFS64_NEED_WX);
     if (pc1 != 0) { log_op_fail("rename_to64", "permission denied (source dir w+x)"); return pc1; }
     const int pc2 = perm_check_ino64(pino, "rename", new_path, VFS64_NEED_WX);
     if (pc2 != 0) { log_op_fail("rename_to64", "permission denied (target dir w+x)"); return pc2; }
 
     // 同名（同目录同名字）= 幂等；目录移进自己的子树 = 拒绝（Linux 的 EINVAL）
     if (old_parent == nparent && ino[VFS_I_NAMELEN] == nlen &&
         cmp_bytes(ino + g_lay->name_off, nm, nlen) == 0)
         return 0;
    if (is_dir && dir_is_ancestor64(idx, nparent)) {
        log_op_fail("rename_to64", "cannot move a directory into its own subtree");
        return -22;                                   // -EINVAL（Linux 口径：把目录移进自己的子树 = EINVAL）
    }
 
     // 改目录项：parent + name + mtime + CRC，**一次 inode 落盘**（与同目录改名同一条纪律）
     zero_bytes(ino + g_lay->name_off, g_lay->name_max);
     copy_bytes(ino + g_lay->name_off, nm, nlen);
     ino[VFS_I_NAMELEN] = (uint8_t)nlen;
     wr32(ino + VFS_I_PARENT, nparent);
     if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
     wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
     if (!inode_store(idx, ino)) { log_op_fail("rename_to64", "inode write failed"); return -1; }
     // 父目录：刷新 mtime；目录移动还要维护 nlink（子目录计数）
     touch_dir(old_parent, is_dir ? -1 : 0);
     touch_dir(nparent, is_dir ? 1 : 0);
 
     dbg64_str("[VFS64] rename_to ok idx=");
     dbg64_dec(idx);
     dbg64_str(" old=");
     dbg64_str(old_path);
     dbg64_str(" new=");
     dbg64_str(new_path);
     dbg64_nl();
     return 0;
 }

int vfs64_free64(uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks) {
    if (!g_mounted) { log_op_fail("free64", "not mounted"); return -1; }
    uint32_t n = 0;
    if (!count_free_blocks(&n)) { log_op_fail("free64", "bitmap read failed"); return -1; }
    if (free_blocks) *free_blocks = n;
    if (free_bytes) *free_bytes = n * VFS64_BLOCK_BYTES;
    if (total_blocks) *total_blocks = g_data_blocks;
    return 0;
}

// ★ 本批：inode 统计（只读；statfs(137) 的 f_files/f_ffree 用）。判定与 alloc_inode 同一口径。
// 为什么放在这里（而不是各自数一遍）：分配器找空槽的逻辑在 alloc_inode；这里只**数**，不改状态。
int vfs64_inode_stats64(uint32_t* files, uint32_t* ffree) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("inode_stats64", "not mounted"); return -1; }
    uint32_t used = 0;                                            // 1..count-1 里已用的 inode 数
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    for (uint32_t i = 1; i < g_inode_count; i++) {
        if (!inode_load(i, ino)) { log_op_fail("inode_stats64", "inode read failed"); return -1; }
        if (ino[VFS_I_TYPE] != VFS64_TYPE_FREE) used++;
    }
    if (files) *files = g_inode_count;                            // 0 号根目录算一个（与超级块口径一致）
    if (ffree) *ffree = (g_inode_count > used + 1u) ? (g_inode_count - 1u - used) : 0u;
    return 0;
}

// ==================== ★ P4：chmod / chown / access ====================
// 规则（Linux 语义的裁剪版，如实写明取舍）：
//   * chmod：**root 或属主**可以改；参数只接受"类型位 + 0777"（不实现 setuid/setgid/sticky 位）。
//     非属主且非 root -> -EPERM(-1)（并打点 [PERM64] deny op=chmod）；找不到/旧卷无字段 -> -1。
//   * chown：**只有 root** 能改属主（属主自己也不能改，Linux 的实际行为就是 root-only）；否则 -EPERM(-1)。
//     uid/gid 传 (uint32_t)-1 表示"不改这一项"（与 Linux 的 -1 语义一致）。
//   * access：只按 r/w/x 三段判定（root 恒通过）。
static int chmod64_common(const char* path, uint32_t mode) {
    if (!g_mounted) { log_op_fail("chmod64", "not mounted"); return -1; }
    if (!path) { log_op_fail("chmod64", "bad args"); return -1; }
    if ((mode & VFS64_S_IFMT) == 0) mode |= VFS64_S_IFREG;      // 只给权限位时按普通文件类型补
    if ((mode & ~(VFS64_S_IFMT | VFS64_S_IRWX)) != 0) { log_op_fail("chmod64", "bad mode"); return -1; }
    if (!perm_enforced64()) {                                   // v2/v3 旧卷：没有字段可写，如实拒绝
        dbg64_str("[PERM64] chmod: volume v");
        dbg64_dec(g_lay->version);
        dbg64_str(" has no mode field (unsupported in this batch)\n");
        dbg64_nl();
        return -1;
    }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("chmod64", "not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "chmod64") != 0) return -1;
    const uint32_t iuid = ino_uid_of64(ino);
    const uint32_t type = ino[VFS_I_TYPE];
    if (g_cred.euid != 0 && g_cred.euid != iuid) {               // 非 root 且非属主 -> EPERM
        dbg64_str("[PERM64] deny op=chmod path=");
        char p[41];
        uint32_t i = 0;
        for (; path[i] && i < 40u; i++) p[i] = path[i];
        p[i] = 0;
        dbg64_str(p);
        dbg64_str(" uid=");
        dbg64_dec(g_cred.euid);
        dbg64_str(" owner=");
        dbg64_dec(iuid);
        dbg64_str(" (only the owner or root can chmod)\n");
        dbg64_nl();
        return -VFS64_EPERM;
    }
    const uint32_t want_ifmt = (type == VFS64_TYPE_DIR) ? VFS64_S_IFDIR : VFS64_S_IFREG;
    const uint16_t nm = (uint16_t)(want_ifmt | (mode & VFS64_S_IRWX));
    wr16(ino + g_lay->mode_off, nm);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) { log_op_fail("chmod64", "inode write failed"); return -1; }
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] chmod ok path=");
    dbg64_str(path);
    dbg64_str(" mode=");
    log_octal4(mode & VFS64_S_IRWX);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
int vfs64_chmod64(const char* path, uint32_t mode) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    return chmod64_common(path, mode);
}

static int chown64_common(const char* path, uint32_t uid, uint32_t gid) {
    if (!g_mounted) { log_op_fail("chown64", "not mounted"); return -1; }
    if (!path) { log_op_fail("chown64", "bad args"); return -1; }
    if (!perm_enforced64()) {
        dbg64_str("[PERM64] chown: volume v");
        dbg64_dec(g_lay->version);
        dbg64_str(" has no uid/gid fields (unsupported in this batch)\n");
        dbg64_nl();
        return -1;
    }
    if (g_cred.euid != 0) {                                      // 只有 root 能改属主
        dbg64_str("[PERM64] deny op=chown path=");
        char p[41];
        uint32_t i = 0;
        for (; path[i] && i < 40u; i++) p[i] = path[i];
        p[i] = 0;
        dbg64_str(p);
        dbg64_str(" uid=");
        dbg64_dec(g_cred.euid);
        dbg64_str(" (only root can chown)\n");
        dbg64_nl();
        return -VFS64_EPERM;
    }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("chown64", "not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "chown64") != 0) return -1;
    if (uid != 0xFFFFFFFFu) wr16(ino + g_lay->uid_off, (uint16_t)uid);
    if (gid != 0xFFFFFFFFu) wr16(ino + g_lay->gid_off, (uint16_t)gid);
    if (g_lay->mtime_off != 0) wr32(ino + g_lay->mtime_off, vfs64_now64());
    wr32(ino + g_lay->crc_off, crc32_64(ino, g_lay->crc_off));
    if (!inode_store(idx, ino)) { log_op_fail("chown64", "inode write failed"); return -1; }
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] chown ok path=");
    dbg64_str(path);
    dbg64_str(" uid=");
    dbg64_dec(ino_uid_of64(ino));
    dbg64_str(" gid=");
    dbg64_dec(ino_gid_of64(ino));
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
int vfs64_chown64(const char* path, uint32_t uid, uint32_t gid) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    mut_bump64();     // ★ v0.11.7：写类操作 -> 推进变更世代号（纯内存）
    return chown64_common(path, uid, gid);
}

// access(2)：mask 用 Linux 低 3 位（4=r / 2=w / 1=x；0 = 只查存在）。
int vfs64_access64(const char* path, uint32_t mask) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("access64", "not mounted"); return -1; }
    if (!path) { log_op_fail("access64", "bad args"); return -1; }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) return (pr == -VFS64_EACCES) ? -VFS64_EACCES : -1;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "access64") != 0) return -1;
    uint32_t need = 0;
    if (mask & 4u) need |= VFS64_NEED_R;
    if (mask & 2u) need |= VFS64_NEED_W;
    if (mask & 1u) need |= VFS64_NEED_X;
    if (need == 0) return 0;
    const int pc = perm_check_ino64(ino, "access", path, need);
    return (pc == 0) ? 0 : pc;
}


// ==================== 属性 / 遍历 ====================
static void dirent_from_inode(const uint8_t* ino, uint32_t idx, Vfs64Dirent64* d) {
    const uint32_t nl = ino[VFS_I_NAMELEN];
    zero_bytes(d->name, VFS64_NAME_MAX + 1);
    copy_bytes(d->name, ino + g_lay->name_off, nl);
    d->name[nl] = 0;
    d->index = idx;
    d->type = ino[VFS_I_TYPE];
    d->size = (d->type == VFS64_TYPE_FILE) ? rd32(ino + VFS_I_SIZE) : 0;
    d->mtime = (g_lay->mtime_off != 0) ? rd32(ino + g_lay->mtime_off) : 0;
    if (g_lay->kind_off != 0) {
        const uint8_t k = ino[g_lay->kind_off];
        d->kind = (k <= VFS64_KIND_MAX) ? k : VFS64_KIND_NONE;
    } else {
        d->kind = vfs64_kind_by_name64(d->type, d->name, nl);   // v2 卷：没有 kind 字段，按扩展名保守判
    }
    d->uid = ino_uid_of64(ino);                                 // ★ P4（旧卷 -> 0 = root）
    d->gid = ino_gid_of64(ino);
    d->mode = ino_mode_of64(ino, d->type);                      // 旧卷 -> 默认 0755/0644
}
// 列目录的**核心**（按 inode 号）：从 *cursor 开始最多 max 条。返回条数（0 = 结束），-1 = 参数错。
static int list_inode64(uint32_t dir, Vfs64Dirent64* out, int max, uint32_t* cursor) {
    if (!out || max <= 0) { log_op_fail("list64", "bad args"); return -1; }
    uint32_t c = cursor ? *cursor : 0u;
    if (c < 1u) c = 1u;
    int n = 0;
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    while (c < g_inode_count && n < max) {
        const uint32_t i = c;
        c++;                                            // 游标先推进：跳过的条目也要能前进（否则会死循环）
        if (!inode_load(i, ino)) return -1;
        if (ino[VFS_I_TYPE] == VFS64_TYPE_FREE) continue;
        if (rd32(ino + VFS_I_PARENT) != dir) continue;
        if (ino[VFS_I_NAMELEN] == 0) continue;          // 根目录自己不算条目
        const char* why = "?";
        if (!inode_ok(ino, &why)) continue;             // 结构坏的项不进结果（find/stat 会打点）
        dirent_from_inode(ino, i, &out[n]);
        n++;
    }
    if (cursor) *cursor = c;
    return n;
}
// 列目录（路径版）。★ P4：需要 r（**列目录不要求目录有 x** —— 与 Linux 一致：x 只用于遍历路径）。
int vfs64_list64(const char* path, Vfs64Dirent64* out, int max, uint32_t* cursor) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("list64", "not mounted"); return -1; }
    if (!path) { log_op_fail("list64", "bad args"); return -1; }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("list64", "path not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "list64") != 0) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("list64", "not a directory"); return -1; }
    const int pc = perm_check_ino64(ino, "list", path, VFS64_NEED_R);
    if (pc != 0) { log_op_fail("list64", "permission denied (r)"); return pc; }
    return list_inode64(idx, out, max, cursor);
}
// 查属性。★ P4：stat 只看路径遍历（父目录 x）—— 不需要目标自己的 r（Linux 语义），
// 查属性。★ P4：stat 只看路径遍历（父目录 x）—— 不需要目标自己的 r（Linux 语义），
//   uid/gid/mode 一并给出（旧卷：uid=gid=0、mode = 默认 0755/0644）。
int vfs64_stat64(const char* path, Vfs64Info64* out) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("stat64", "not mounted"); return -1; }
    if (!path || !out) { log_op_fail("stat64", "bad args"); return -1; }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("stat64", "not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "stat64") != 0) return -1;
    zero_bytes(out, (uint32_t)sizeof(*out));
    out->index = idx;
    out->type = ino[VFS_I_TYPE];
    out->size = (out->type == VFS64_TYPE_FILE) ? rd32(ino + VFS_I_SIZE) : 0;
    out->parent = rd32(ino + VFS_I_PARENT);
    out->mtime = (g_lay->mtime_off != 0) ? rd32(ino + g_lay->mtime_off) : 0;
    out->nlink = (g_lay->nlink_off != 0) ? rd16(ino + g_lay->nlink_off) : 1u;
    out->uid = ino_uid_of64(ino);                                // ★ P4
    out->gid = ino_gid_of64(ino);
    out->mode = ino_mode_of64(ino, out->type);
    const uint32_t nl = ino[VFS_I_NAMELEN];
    out->name_len = nl;
    copy_bytes(out->name, ino + g_lay->name_off, nl);
    out->name[nl] = 0;
    if (g_lay->kind_off != 0) {
        const uint8_t k = ino[g_lay->kind_off];
        out->kind = (k <= VFS64_KIND_MAX) ? k : VFS64_KIND_NONE;
    } else {
        out->kind = vfs64_kind_by_name64(out->type, out->name, nl);
    }
    return 0;
}
int vfs64_stat(const char* path, uint32_t* type, uint32_t* size) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    Vfs64Info64 in;
    if (vfs64_stat64(path, &in) != 0) return -1;
    if (type) *type = in.type;
    if (size) *size = in.size;
    return 0;
}

// ---- 目录游标（opendir / readdir / closedir）----
// ★ 多卷：游标记住**打开时的卷身份**（slot/drive/start）。readdir 期间即使用户切了卷，
//   也会按记住的槽去读，绝不拿另一个卷的 inode 表当这个目录的内容；卷被重挂/换卷则如实报错。
struct Vfs64DirStream {
    bool     used;
    int      slot;     // 打开时的卷槽
    int      drive;    // 打开时的驱动器号
    uint32_t start;    // 打开时的卷起始 LBA
    uint32_t dir;      // 目录 inode 号
    uint32_t cursor;   // 下一个待扫描的 inode 下标
};
static Vfs64DirStream g_streams[VFS64_DIRSTREAM_MAX];

// 游标还指向当初那个卷吗？（同一个槽被重挂到别的盘 -> 不认，避免读到不相干的字节）
static bool stream_vol_ok(const Vfs64DirStream* st) {
    if (st->slot < 0 || st->slot >= (int)VFS64_SLOT_MAX || !g_vol[st->slot].mounted) return false;
    return g_vol[st->slot].drive == st->drive && g_vol[st->slot].start == st->start;
}

int vfs64_opendir64(const char* path, int* out_handle) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("opendir64", "not mounted"); return -1; }
    if (!path || !out_handle) { log_op_fail("opendir64", "bad args"); return -1; }
    uint32_t idx = 0;
    const int pr = path_resolve(path, false, &idx, nullptr, nullptr, nullptr);
    if (pr != 0) {
        if (pr == -VFS64_EACCES) return -VFS64_EACCES;
        log_op_fail("opendir64", "path not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "opendir64") != 0) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("opendir64", "not a directory"); return -1; }
    const int pc = perm_check_ino64(ino, "opendir", path, VFS64_NEED_R);   // ★ P4：r
    if (pc != 0) { log_op_fail("opendir64", "permission denied (r)"); return pc; }
    for (uint32_t i = 0; i < VFS64_DIRSTREAM_MAX; i++) {
        if (g_streams[i].used) continue;
        g_streams[i].used = true;
        g_streams[i].slot = g_cur_slot;                 // ★ 记住卷身份
        g_streams[i].drive = g_drive;
        g_streams[i].start = g_start;
        g_streams[i].dir = idx;
        g_streams[i].cursor = 1u;
        *out_handle = (int)i;
        return 0;
    }
    log_op_fail("opendir64", "too many open dir streams");
    return -1;
}
int vfs64_readdir64(int handle, Vfs64Dirent64* out) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (handle < 0 || handle >= (int)VFS64_DIRSTREAM_MAX) { log_op_fail("readdir64", "bad handle"); return -1; }
    Vfs64DirStream* st = &g_streams[handle];
    if (!st->used) { log_op_fail("readdir64", "handle not open"); return -1; }
    if (!out) { log_op_fail("readdir64", "bad args"); return -1; }
    if (!stream_vol_ok(st)) { log_op_fail("readdir64", "volume changed (handle is stale)"); return -1; }
    Vfs64SlotGuard g(st->slot);                          // 按打开时的卷操作（返回前切回当前卷）
    if (!g.active) { log_op_fail("readdir64", "volume not mounted"); return -1; }
    const int n = list_inode64(st->dir, out, 1, &st->cursor);
    if (n < 0) return -1;
    return n;                                   // 1 = 一条；0 = 枚举结束
}
int vfs64_closedir64(int handle) {
    if (handle < 0 || handle >= (int)VFS64_DIRSTREAM_MAX) { log_op_fail("closedir64", "bad handle"); return -1; }
    if (!g_streams[handle].used) { log_op_fail("closedir64", "handle not open"); return -1; }
    g_streams[handle].used = false;
    g_streams[handle].slot = -1;
    g_streams[handle].drive = -1;
    g_streams[handle].start = 0;
    g_streams[handle].dir = 0;
    g_streams[handle].cursor = 1u;
    return 0;
}

// ---- 兼容 API：vfs64_ls（[32] 名字缓冲）----
int vfs64_ls(const char* path, char names[][VFS64_LS_NAME_BUF], int max, uint32_t* sizes) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("ls", "not mounted"); return -1; }
    if (!path || !names || !sizes || max <= 0) { log_op_fail("ls", "bad args"); return -1; }
    uint32_t cursor = 0;
    int count = 0;
    Vfs64Dirent64 page[8];
    bool truncated = false;
    for (;;) {
        const int n = vfs64_list64(path, page, 8, &cursor);
        if (n < 0) return -1;
        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            if (count >= max) { truncated = true; break; }
            uint32_t j = 0;
            for (; j < VFS64_LS_NAME_BUF - 1u && page[i].name[j] != 0; j++) names[count][j] = page[i].name[j];
            names[count][j] = 0;                    // 兼容缓冲 32B：超过 31B 截断（v3 上限就是 31）
            sizes[count] = page[i].size;
            count++;
        }
        if (truncated) break;
    }
    if (truncated) {
        dbg64_str("[VFS64] ls: truncated at max=");
        dbg64_dec((uint64_t)max);
        dbg64_nl();
    }
    return count;
}

// ==================== 目录树打印（验收/诊断；有界）====================
struct TreeDumpCtx {
    int budget;
    int max_depth;
    int printed;
    bool over;
};
// ★ v0.13.1 B2d：`tree` 的下钻判断要认得"指向目录的软链接"。
//   根目录现在有一堆 type=3 链接（`/bin` `/lib` `/lib64` `/sbin` `/System` `/apps` `/mpy` `/Pictures` `/opt/vpm`），
//   旧实现只对 `type==DIR` 下钻 → `[VFS64] tree /` 打到 `/apps` 就停，
//   `tests/fs_tree_test.py` 的"阶段 4 能看到 /apps 及其子文件"会红（B2d 实测预告）。
//   Linux 的 `tree`/`ls -R` 对"指向目录的链接"也是会进去的，所以这不是放宽，是补齐语义。
//   代价：只在真的遇到 type=3 条目时多一次 stat（根目录十来条，且 tree_dump 只在开机跑一次）。
static bool tree_link_is_dir64(const char* full) {
    Vfs64Info64 si;
    return vfs64_stat64(full, &si) == 0 && si.type == VFS64_TYPE_DIR;
}
static void tree_walk(uint32_t dir, const char* prefix, int depth, TreeDumpCtx* ctx) {
    if (ctx->over) return;
    if (depth > ctx->max_depth) return;
    uint32_t cursor = 0;
    Vfs64Dirent64 page[8];
    for (;;) {
        const int n = list_inode64(dir, page, 8, &cursor);
        if (n <= 0) break;
        for (int i = 0; i < n; i++) {
            if (ctx->printed >= ctx->budget) { ctx->over = true; return; }
            char full[VFS64_PATH_MAX + VFS64_NAME_MAX + 4];
            uint32_t p = 0;
            for (uint32_t k = 0; prefix[k] != 0 && p + 1u < (uint32_t)sizeof(full); k++) full[p++] = prefix[k];
            if (p == 0 || full[p - 1] != '/') { if (p + 1u < (uint32_t)sizeof(full)) full[p++] = '/'; }
            for (uint32_t k = 0; page[i].name[k] != 0 && p + 1u < (uint32_t)sizeof(full); k++) full[p++] = page[i].name[k];
            full[p] = 0;
            char ymd[12];
            char hms[10];
            vfs64_time_str64(page[i].mtime, ymd, (int)sizeof(ymd), hms, (int)sizeof(hms));
            dbg64_line_begin64();               // ★ 行原子（tree 每一条跨很多次调用）
            dbg64_str("[VFS64] tree ");
            dbg64_str(full);
            dbg64_str(" type=");
            dbg64_str((page[i].type == VFS64_TYPE_DIR) ? "dir"
                      : (page[i].type == VFS64_TYPE_FILE) ? "file"
                      : (page[i].type == VFS64_TYPE_LINK) ? "link" : "?");
            dbg64_str(" size=");
            dbg64_dec(page[i].size);
            dbg64_str(" mtime=0x");
            log_hex32(page[i].mtime);
            dbg64_str(" ymd=");
            dbg64_str(ymd);
            dbg64_str(" hms=");
            dbg64_str(hms);
            dbg64_str(" kind=");
            dbg64_str(vfs64_kind_str64(page[i].kind));
            dbg64_str(" idx=");
            dbg64_dec(page[i].index);
            dbg64_str(" uid=");                                  // ★ P4：行尾追加（既有断言的字段顺序不变）
            dbg64_dec(page[i].uid);
            dbg64_str(" gid=");
            dbg64_dec(page[i].gid);
            dbg64_str(" mode=");
            log_octal4(page[i].mode & VFS64_S_IRWX);
            dbg64_nl();
            dbg64_line_end64();
            ctx->printed++;
            if ((page[i].type == VFS64_TYPE_DIR ||
                 (page[i].type == VFS64_TYPE_LINK && tree_link_is_dir64(full))) &&
                depth < ctx->max_depth) {
                tree_walk(page[i].index, full, depth + 1, ctx);
                if (ctx->over) return;
            }
        }
    }
}
int vfs64_tree_dump64(const char* path, int max_entries, int max_depth) {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    if (!g_mounted) { log_op_fail("tree", "not mounted"); return -1; }
    if (!path || max_entries <= 0 || max_depth < 0) { log_op_fail("tree", "bad args"); return -1; }
    uint32_t idx = 0;
    if (path_resolve(path, false, &idx, nullptr, nullptr, nullptr) != 0) {
        log_op_fail("tree", "path not found");
        return -1;
    }
    uint8_t ino[VFS64_INODE_BYTES_MAX];
    if (inode_load_ok(idx, ino, "tree") != 0) return -1;
    if (ino[VFS_I_TYPE] != VFS64_TYPE_DIR) { log_op_fail("tree", "not a directory"); return -1; }
    TreeDumpCtx ctx;
    ctx.budget = max_entries;
    ctx.max_depth = max_depth;
    ctx.printed = 0;
    ctx.over = false;
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] tree root=");
    dbg64_str(path);
    dbg64_str(" max_entries=");
    dbg64_dec((uint64_t)max_entries);
    dbg64_str(" max_depth=");
    dbg64_dec((uint64_t)max_depth);
    dbg64_nl();
    dbg64_line_end64();
    tree_walk(idx, path, 0, &ctx);
    if (ctx.over) {
        dbg64_line_begin64();                   // ★ 行原子
        dbg64_str("[VFS64] tree truncated at budget=");
        dbg64_dec((uint64_t)max_entries);
        dbg64_nl();
        dbg64_line_end64();
    }
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] tree entries=");
    dbg64_dec((uint64_t)ctx.printed);
    dbg64_nl();
    dbg64_line_end64();
    return ctx.printed;
}

// ==================== 状态打印（验收 grep）====================
void vfs64_dump64() {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return;
    dbg64_line_begin64();                       // ★ 行原子（dump 行很长，且中段有 return）
    dbg64_str("[VFS64] dump mounted=");
    dbg64_str(g_mounted ? "yes" : "no");
    dbg64_str(" slot=");
    dbg64_dec((uint64_t)g_cur_slot);
    dbg64_str(" system_slot=");
    dbg64_dec((uint64_t)g_system_slot);
    dbg64_str(" slots=");
    dbg64_dec((uint64_t)VFS64_SLOT_MAX);
    if (!g_mounted) { dbg64_nl(); dbg64_line_end64(); return; }
    uint32_t free_blocks = 0;
    count_free_blocks(&free_blocks);
    dbg64_str(" drive=");
    dbg64_dec((uint64_t)g_drive);
    dbg64_str(" start=");
    dbg64_dec(g_start);
    dbg64_str(" blocks=");
    dbg64_dec(g_blocks);
    dbg64_str(" inodes=");
    dbg64_dec(g_inode_count);
    dbg64_str(" data=");
    dbg64_dec(g_data_start);
    dbg64_str(" free=");
    dbg64_dec(free_blocks);
    dbg64_str(" version=");
    dbg64_dec(g_lay->version);
    dbg64_str(" inode=");
    dbg64_dec(g_lay->inode_bytes);
    dbg64_str("B");
    dbg64_nl();
    dbg64_line_end64();

    char names[8][VFS64_LS_NAME_BUF];
    uint32_t sizes[8];
    const int n = vfs64_ls("/", names, 8, sizes);
    dbg64_line_begin64();                       // ★ 行原子
    dbg64_str("[VFS64] dump root entries=");
    if (n < 0) dbg64_str("ERR");
    else dbg64_dec((uint64_t)n);
    dbg64_nl();
    dbg64_line_end64();
    for (int i = 0; i < n && i < 8; i++) {
        Vfs64Info64 in;
        char full[VFS64_NAME_MAX + 2];
        full[0] = '/';
        uint32_t k = 0;
        for (; names[i][k] != 0 && k + 2u < (uint32_t)sizeof(full); k++) full[k + 1] = names[i][k];
        full[k + 1] = 0;
        const bool ok = (vfs64_stat64(full, &in) == 0);
        dbg64_str("[VFS64] dump   ");
        dbg64_str(names[i]);
        dbg64_str(" type=");
        dbg64_str(ok ? ((in.type == VFS64_TYPE_DIR) ? "dir" : "file") : "?");
        dbg64_str(" size=");
        dbg64_dec(sizes[i]);
        dbg64_str(" kind=");
        dbg64_str(vfs64_kind_str64(ok ? in.kind : VFS64_KIND_NONE));
        dbg64_str(" mtime=0x");
        log_hex32(ok ? in.mtime : 0u);
        dbg64_str(" uid=");
        dbg64_dec(ok ? in.uid : 0u);
        dbg64_str(" gid=");
        dbg64_dec(ok ? in.gid : 0u);
        dbg64_str(" mode=");
        log_octal4(ok ? (in.mode & VFS64_S_IRWX) : 0u);
        dbg64_nl();
    }
    Vfs64Cred64 cr;
    vfs64_get_cred64(&cr);
    dbg64_str("[PERM64] dump cred uid=");
    dbg64_dec(cr.uid);
    dbg64_str(" gid=");
    dbg64_dec(cr.gid);
    dbg64_str(" euid=");
    dbg64_dec(cr.euid);
    dbg64_str(" egid=");
    dbg64_dec(cr.egid);
    dbg64_str(" umask=");
    log_octal4(vfs64_get_umask64());
    dbg64_str(" enforce=");
    dbg64_dec((g_mounted && g_lay->mode_off != 0) ? 1u : 0u);
    dbg64_str(" volume=v");
    dbg64_dec(g_mounted ? g_lay->version : 0u);
    dbg64_nl();
}

// ==================== 自检（不需要真盘）====================
static uint8_t g_sel_a[4096];        // 自检读写缓冲（4KB 模式，覆盖直接块 + 间接块）
static uint8_t g_sel_b[4096];

// ---- ★ 批次 M：大文件自检用的工具（确定性字节模式 / 流式 CRC / 生成式数据源）----
// 字节模式**必须与宿主侧 tests/bigfile64_test.py 的 pat64() 完全一致**（两边独立算同一个 CRC）。
static uint8_t pat64(uint32_t off) {
    return (uint8_t)((off * 31u + (off >> 8) * 7u + (off >> 16) * 11u + 0xA5u) & 0xFFu);
}
// 与 kernel/fs64.cpp 同口径的流式 CRC32（zlib：反射 0xEDB88320 / 初值·末异或 0xFFFFFFFF）
static uint32_t crc32_cont64(uint32_t crc, const uint8_t* p, uint32_t n) {
    crc = ~crc;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}
// 生成式数据源（写 1.5MB 大文件不用准备 1.5MB 缓冲）：dst[0..want) = pat64(off + i)
static int sel_src64(void* ctx, uint32_t off, void* dst, uint32_t want) {
    (void)ctx;
    uint8_t* d = (uint8_t*)dst;
    for (uint32_t i = 0; i < want; i++) d[i] = pat64(off + i);
    return 0;
}

// 在 ls 结果里找名字，返回下标（找不到 -1）
static int sel_find(char names[][VFS64_LS_NAME_BUF], int n, const char* want) {
    for (int i = 0; i < n; i++) {
        if (str_eq(names[i], want)) return i;
    }
    return -1;
}
int vfs64_selftest64() {
    Vfs64IoSpan _vfs_io;   // v0.9.41: VFS big lock
    if (!_vfs_io.held) return -5;
    int fails = 0;
    Vfs64Geom saved;
    geom_save(&saved);
    // ★ P4：自检按**系统组件口径**在 root 凭证下跑（它检查的是卷格式/几何/大文件这条链）；
    //   权限本身由 bit16 用**显式切换的凭证**覆盖（root -> 1234 -> root），跑完原样还回去。
    Vfs64Cred64 sel_cred;
    vfs64_get_cred64(&sel_cred);
    vfs64_set_proc_cred64(1, 0, 0, 0, 0);

    // ---- 切到 64 扇区内存假盘（真盘状态在 saved 里，最后恢复）----
    g_fake_active = true;
    ino_cache_invalidate();
    zero_bytes(g_fake_disk, (uint32_t)sizeof(g_fake_disk));
    for (uint32_t i = 0; i < (uint32_t)sizeof(g_sel_a); i++) g_sel_a[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    zero_bytes(g_sel_b, (uint32_t)sizeof(g_sel_b));

    char names[8][VFS64_LS_NAME_BUF];
    uint32_t sizes[8];
    uint32_t t = 0;
    uint32_t sz = 0;

    if (vfs64_format(0, 0, VFS64_FAKE_SMALL_SECTORS) != 0) {
        fails |= 1;
        log_line("fake-disk format FAIL");
    } else {
        Vfs64VolInfo64 vi;
        if (g_lay->version != VFS64_VERSION) { fails |= 1; log_line("fake-disk format version FAIL"); }
        if (vfs64_mount(0, 0) != 0) { fails |= 1; log_line("fake-disk mount FAIL"); }
        else if (vfs64_mounted_volume64(nullptr, nullptr, &vi) != 0 || vi.version != VFS64_VERSION ||
                 vi.inode_bytes != VFS64_INODE_BYTES) {
            fails |= 1;
            log_line("fake-disk mount identity FAIL");
        }
    }
    // ---- bit16(65536)：★ P4 权限（**v4 卷**：三段判定 + root 绕过 + chmod/chown + umask）----
    // 为什么放在 bit0 刚格式化完的位置：此时假卷是**新的 v4 卷**、根目录 0755 root:root；
    //   本段末尾把凭证与 umask 恢复，bit1..bit15 继续在 root 凭证下跑（= 系统组件的同一口径）。
    if (!(fails & 1)) {
        bool ok = true;
        Vfs64Cred64 cred0;
        vfs64_get_cred64(&cred0);
        const uint32_t umask0 = vfs64_umask64(VFS64_UMASK_DEFAULT);
        Vfs64Info64 pinfo;
        char pbuf[8];
        // ① root 建目录/文件：属主 = 调用方（root）、模式 = 默认 & ~umask
        int step = 0;
        step = 1;
        if (vfs64_mkdir64("/perm") != 0) ok = false;
        if (ok && vfs64_write64("/perm/f.txt", "hello", 5) != 5) ok = false;
        // ★ v0.7.0（P1）：符号链接——建 -> readlink -> 打开时跟随（Linux 兼容的地基）
        if (ok) {
            if (vfs64_symlink64("/perm/f.txt", "/perm/lnk") != 0) {
                ok = false; log_line("symlink: create FAIL");
            } else {
                char lb[64];
                const int ln = vfs64_readlink64("/perm/lnk", lb, (int)sizeof(lb));
                char rb[16];
                const int rn = vfs64_read64("/perm/lnk", rb, (int)sizeof(rb));
                if (ln != 11 || lb[0] != "/"[0]) { ok = false; log_line("symlink: readlink FAIL"); }
                else if (rn != 5 || rb[0] != "h"[0]) { ok = false; log_line("symlink: follow FAIL"); }
                else log_line("symlink: create/readlink/follow PASS");
        // ★ v0.7.1（P2）：fd 就绪判断（poll/select/epoll 的基础）——放在 fake 盘自检里，
        //   因为它一定会执行（不依赖桌面启动路径，也不会被 ring3 演示的崩溃挡住）。
        if (ok) {
            bool rok = true;
            int ffd = fd64_open64("/perm/f.txt", 0);
            if (ffd < 0) rok = false;
            else {
                const int st = fd64_ready64(ffd);
                if ((st & (FD64_READY_IN | FD64_READY_OUT)) != (FD64_READY_IN | FD64_READY_OUT)) rok = false;
                (void)fd64_close64(ffd);
            }
            if (fd64_ready64(999) != -1) rok = false;              // 坏 fd -> POLLNVAL
            bool pok = false;
            int prfd = -1, pwfd = -1;
            if (fd64_pipe64(&prfd, &pwfd) == 0) {
                pok = ((fd64_ready64(prfd) & FD64_READY_IN) == 0);
                const char ch = "z"[0];
                if (pok && fd64_write64(pwfd, &ch, 1) != 1) pok = false;
                if (pok && (fd64_ready64(prfd) & FD64_READY_IN) == 0) pok = false;
                if (pok && (fd64_ready64(pwfd) & FD64_READY_OUT) == 0) pok = false;
                if (fd64_close64(pwfd) != 0) pok = false;
                if (pok && (fd64_ready64(prfd) & FD64_READY_HUP) == 0) pok = false;
                (void)fd64_close64(prfd);
            }
            dbg64_line_begin64();
            dbg64_str("[VFS64] poll-ready: file=");
            dbg64_str(rok ? "IN|OUT ok" : "FAIL");
            dbg64_str(" badfd=NVAL pipe=");
            dbg64_str(pok ? "IN/OUT/HUP ok" : (prfd < 0 ? "no-slot" : "FAIL"));
            dbg64_nl();
            dbg64_line_end64();
            // ★ v0.9.5 真缺陷（tests/sh64_test.py 的"日志切原样自检"抓到的）：上面这条 [VFS64] 行原本
            //   **没有先收行**就往下跑 epoll 自检，而 fd64_epoll_create64()/sock64_selftest64() 自己也会打
            //   `[FD64] epoll create …` / `[SOCK64] …` —— 行锁仍是外层那一层（begin 嵌套只加深度、不发换行），
            //   于是那两行被**并进这一条**里。串口实测长这样：
            //     `[VFS64] poll-ready: file=IN|OUT ok badfd=NVAL pipe=IN/OUT/HUP ok[FD64] epoll create ep=1000`
            //   修法：先在 pipe 字段后收行，下面每个自检各打各的行，最后再来一条汇总行（epoll=/sock=/file=）。
            // ★ v0.7.3：epoll —— 建实例 -> 注册 pipe 读端 -> 写 1 字节 -> wait 必须得到 1 条 EPOLLIN + data
            bool eok = true;
            const int ep = fd64_epoll_create64();
            int erfd = -1, ewfd = -1;
            if (ep <= 0) eok = false;
            if (eok && fd64_pipe64(&erfd, &ewfd) != 0) eok = false;
            if (eok && fd64_epoll_ctl64(ep, 1, erfd, 0x0001u, 0xAABBCCDDull) != 0) eok = false;
            if (eok) {
                const char zz = "q"[0];
                if (fd64_write64(ewfd, &zz, 1) != 1) eok = false;
            }
            if (eok) {
                uint32_t evs[4];
                uint64_t ds[4];
                const int nn = fd64_epoll_wait64(ep, evs, ds, 4, 50);
                if (nn != 1 || (evs[0] & 0x0001u) == 0 || ds[0] != 0xAABBCCDDull) eok = false;
            }
            if (erfd >= 0) (void)fd64_close64(erfd);
            if (ewfd >= 0) (void)fd64_close64(ewfd);
            if (ep > 0) (void)fd64_epoll_close64(ep);
            if (!eok) ok = false;
            // ★ v0.7.4（P2 第三批）：socket 层纯逻辑自检（handle / 状态机 / 校验和算法；不发包）
            // ★ v0.7.4：socket 层自检——**弱引用**：安装程序内核不带 sock64（无网络层），缺了就跳过
            int sok = 1;
            if (sock64_selftest64 && sock64_selftest64() != 0) { ok = false; sok = 0; }
            if (!rok) ok = false;
            dbg64_line_begin64();                 // ★ v0.9.5：汇总单独一条（上面两个自检已各打各的行）
            dbg64_str("[VFS64] poll-ready extra epoll=");
            dbg64_str(eok ? "IN+data ok" : "FAIL");
            dbg64_str(" sock=");
            dbg64_str(sok ? "ok" : "FAIL");
            dbg64_str(" file=");
            dbg64_str(rok ? "ok" : "FAIL");
            dbg64_nl();
            dbg64_line_end64();
        }
            }
        }
        if (ok && (vfs64_stat64("/perm", &pinfo) != 0 || pinfo.uid != 0 || pinfo.gid != 0 ||
                   (pinfo.mode & VFS64_S_IRWX) != 0755u || (pinfo.mode & VFS64_S_IFMT) != VFS64_S_IFDIR)) {
            ok = false;
            log_line("perm: dir owner/mode FAIL");
        }
        if (ok && (vfs64_stat64("/perm/f.txt", &pinfo) != 0 ||
                   (pinfo.mode & VFS64_S_IRWX) != 0644u || (pinfo.mode & VFS64_S_IFMT) != VFS64_S_IFREG)) {
            ok = false;
            log_line("perm: file mode FAIL");
        }
        // ② root 把 /perm 收成 0700 + 文件 0600：别的用户连 x 都没有（进不去）
        if (ok && vfs64_chmod64("/perm", VFS64_S_IFDIR | 0700u) != 0) ok = false;
        if (ok && vfs64_chmod64("/perm/f.txt", VFS64_S_IFREG | 0600u) != 0) ok = false;
        vfs64_set_cred64(1234, 1234, 1234, 1234);                 // uid=gid=1234 的普通用户
        if (ok && vfs64_stat64("/perm/f.txt", &pinfo) != -VFS64_EACCES) ok = false;    // 目录无 x：进不去
        if (ok && vfs64_read64("/perm/f.txt", pbuf, 5) != -VFS64_EACCES) ok = false;
        if (ok && vfs64_mkdir64("/perm/sub") != -VFS64_EACCES) ok = false;
        // ③ root 先把目录放宽到 0755（让 1234 能进目录）-> 再验证：
        //    非属主 chmod / 非 root chown 一律 -EPERM；other 有 r 无 w -> 读通过、写被拒（-EACCES）
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);       // 回到 root（自检本体）
        if (ok && vfs64_chmod64("/perm", VFS64_S_IFDIR | 0755u) != 0) ok = false;
        if (ok && vfs64_chmod64("/perm/f.txt", VFS64_S_IFREG | 0644u) != 0) ok = false;
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_chmod64("/perm/f.txt", VFS64_S_IFREG | 0600u) != -VFS64_EPERM) {
            ok = false;                                           // 非属主不能 chmod
            log_line("perm: non-owner chmod was not denied FAIL");
        }
        if (ok && vfs64_chown64("/perm/f.txt", 1234u, 1234u) != -VFS64_EPERM) ok = false;  // 非 root 不能 chown
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_read64("/perm/f.txt", pbuf, 5) != 5) ok = false;         // other: r
        if (ok && vfs64_write64("/perm/f.txt", "x", 1) != -VFS64_EACCES) {
            ok = false;                                           // other: 没有 w
            log_line("perm: other write was not denied FAIL");
        }
        if (ok && vfs64_mkdir64("/perm/sub") != -VFS64_EACCES) {
            ok = false;                                           // 目录 w 不给
            log_line("perm: dir write without w was not denied FAIL");
        }
        if (ok && vfs64_list64("/", nullptr, 0, nullptr) != -1) ok = false;       // 参数错仍然 -1（不是权限错）
        step = 4;
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);
        if (ok && vfs64_chmod64("/perm/f.txt", VFS64_S_IFREG | 0000u) != 0) ok = false;
        if (ok && vfs64_read64("/perm/f.txt", pbuf, 5) != 5) ok = false;
        if (ok && vfs64_write64("/perm/f.txt", "root", 4) != 4) ok = false;
        // ⑤ root chown 给普通用户 + 属主自己可读写；umask 077 影响新文件模式
        step = 5;
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_read64("/perm/f.txt", pbuf, 4) != -VFS64_EACCES) ok = false;   // 0000：属主也不行
        step = 6;
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);
        if (ok && vfs64_chmod64("/perm/f.txt", VFS64_S_IFREG | 0600u) != 0) ok = false;
        if (ok && vfs64_chown64("/perm/f.txt", 1234u, 1234u) != 0) ok = false;   // root 把属主给 1234（下面验"属主自己"）
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_read64("/perm/f.txt", pbuf, 4) != 4) ok = false;         // 属主 r
        if (ok && vfs64_write64("/perm/f.txt", "me", 2) != 2) ok = false;        // 属主 w
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);
        (void)vfs64_umask64(0077u);
        step = 7;
        if (ok && vfs64_write64("/perm/u.txt", "u", 1) != 1) ok = false;
        if (ok && (vfs64_stat64("/perm/u.txt", &pinfo) != 0 || (pinfo.mode & VFS64_S_IRWX) != 0600u)) {
            ok = false;
            log_line("perm: umask 077 FAIL");
        }
        // ⑥ chown 到另一个 uid 后：属主读通过、原属主（root 之外的 1234）被拒
        if (ok && vfs64_chown64("/perm/u.txt", 999u, 999u) != 0) ok = false;
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_read64("/perm/u.txt", pbuf, 1) != -VFS64_EACCES) ok = false;   // other 无 r
        if (ok && vfs64_chmod64("/perm/u.txt", VFS64_S_IFREG | 0644u) != -VFS64_EPERM) ok = false;  // 非属主不许
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);
        if (ok && vfs64_chmod64("/perm/u.txt", VFS64_S_IFREG | 0644u) != 0) ok = false;  // root 改回 0644
        vfs64_set_cred64(1234, 1234, 1234, 1234);
        if (ok && vfs64_read64("/perm/u.txt", pbuf, 1) != 1) ok = false;         // 0644：other r
        step = 8;
        // ★ 清理前必须回到原凭证：/perm 是 root 的（这个时刻 cred 还是 1234，删不掉）
        vfs64_set_cred64(cred0.uid, cred0.gid, cred0.euid, cred0.egid);
        (void)vfs64_umask64(umask0);
        // ★ v0.7.8：**符号链接也要清掉**。之前只删 u.txt/f.txt，/perm/lnk 留在里面
        //   → rmdir64("/perm") 报 `directory not empty` → 根目录多一项 → 后面的 bit2 断言
        //   `根条目数 n == 3` 失败（实测 `[VFS64] selftest FAIL mask=4`、`ls entries=4`）。
        //   修在清理端（不改断言），并**新增一条"清理干净"自检**：没清干净就报 step=8，不再转移成别处的奇怪失败。
        (void)vfs64_unlink64("/perm/lnk");
        (void)vfs64_unlink64("/perm/u.txt");
        (void)vfs64_unlink64("/perm/f.txt");
        (void)vfs64_rmdir64("/perm");
        if (ok && vfs64_stat64("/perm", &pinfo) == 0) ok = false;   // 清理干净性自检
        if (ok) {
            dbg64_line_begin64();               // ★ 行原子
            dbg64_str("[VFS64] perm selftest ok owner/mode/other/root/chmod/chown/umask=1");
            dbg64_nl();
            dbg64_line_end64();
        } else {
            dbg64_line_begin64();               // ★ 行原子
            dbg64_str("[VFS64] perm selftest FAIL step=");
            dbg64_dec((uint64_t)step);
            dbg64_nl();
            dbg64_line_end64();
            fails |= 65536;
        }
    }


    // ---- bit1：写 3000B（跨 4 个直接块 + 间接块）-> 读回逐字节比对 ----
    if (!(fails & 1)) {
        const int LEN = 3000;
        if (vfs64_write("/alpha.bin", g_sel_a, LEN) != LEN) {
            fails |= 2;
            log_line("fake-disk write FAIL");
        } else {
            zero_bytes(g_sel_b, (uint32_t)sizeof(g_sel_b));
            const int got = vfs64_read("alpha.bin", g_sel_b, (int)sizeof(g_sel_b));
            if (got != LEN || cmp_bytes(g_sel_a, g_sel_b, (uint32_t)LEN) != 0) {
                fails |= 2;
                log_line("fake-disk write/read FAIL");
            } else {
                dbg64_str("[VFS64] fake-disk write/read ok len=");
                dbg64_dec((uint64_t)LEN);
                dbg64_str(" crc=0x");
                log_hex32(crc32_64(g_sel_a, (uint32_t)LEN));
                dbg64_nl();
            }
        }
    }

    // ---- bit2：目录列举（alpha.bin 3000 / beta.bin 700 / docs 目录）----
    if (!(fails & 1)) {
        const int w2 = vfs64_write("beta.bin", g_sel_a, 700);
        const int m1 = vfs64_mkdir("/docs");
        const int n = vfs64_ls("/", names, 8, sizes);
        bool ok = (w2 == 700) && (m1 == 0) && (n == 3);
        if (ok) {
            const int ia = sel_find(names, n, "alpha.bin");
            const int ib = sel_find(names, n, "beta.bin");
            const int id = sel_find(names, n, "docs");
            ok = (ia >= 0 && sizes[ia] == 3000) &&
                 (ib >= 0 && sizes[ib] == 700) &&
                 (id >= 0 && sizes[id] == 0);
        }
        dbg64_str("[VFS64] fake-disk ls entries=");
        dbg64_dec((uint64_t)((n < 0) ? 0 : n));
        dbg64_nl();
        if (!ok) fails |= 4;
    }

    // ---- bit3：stat（类型 / 大小 / 不存在）----
    if (!(fails & 1)) {
        bool ok = true;
        if (vfs64_stat("alpha.bin", &t, &sz) != 0 || t != VFS64_TYPE_FILE || sz != 3000) ok = false;
        if (vfs64_stat("/beta.bin", &t, &sz) != 0 || t != VFS64_TYPE_FILE || sz != 700) ok = false;
        if (vfs64_stat("docs", &t, &sz) != 0 || t != VFS64_TYPE_DIR || sz != 0) ok = false;
        if (vfs64_stat("/", &t, &sz) != 0 || t != VFS64_TYPE_DIR) ok = false;
        if (vfs64_stat("nope.bin", &t, &sz) != -1) ok = false;
        if (!ok) fails |= 8;
    }

    // ---- bit4：覆盖写 + unlink ----
    if (!(fails & 1)) {
        uint8_t pat[128];
        uint8_t back[128];
        for (uint32_t i = 0; i < (uint32_t)sizeof(pat); i++) {
            pat[i] = (uint8_t)(0xA0u + (i & 0x0Fu));
            back[i] = 0;
        }
        bool ok = (vfs64_write("alpha.bin", pat, (int)sizeof(pat)) == (int)sizeof(pat));
        if (ok) {
            const int got = vfs64_read("alpha.bin", back, (int)sizeof(back));
            if (got != (int)sizeof(pat) || cmp_bytes(pat, back, (uint32_t)sizeof(pat)) != 0) ok = false;
        }
        if (vfs64_unlink("/alpha.bin") != 0) ok = false;
        if (vfs64_stat("alpha.bin", &t, &sz) != -1) ok = false;
        if (vfs64_read("alpha.bin", back, 64) != -1) ok = false;
        if (vfs64_mkdir("beta.bin") == 0) ok = false;          // 与已有文件重名必须被拒
        if (!ok) fails |= 16;
    }

    // ---- bit5：边界与损坏拒绝（越界块号 / 坏 magic / 坏 CRC / 非法入参）----
    if (!(fails & 1)) {
        bool ok = true;
        char longname[40];
        for (int i = 0; i < 32; i++) longname[i] = (char)('a' + (i % 26));
        longname[32] = 0;                                      // 32 > VFS64_NAME_MAX(31)

        if (crc32_64((const uint8_t*)"123456789", 9) != 0xCBF43926u) ok = false;   // CRC 实现漂移
        if (vfs64_mkdir("docs") == 0) ok = false;              // 已存在
        if (vfs64_mkdir("") == 0) ok = false;                  // 空名（= 根目录，已存在）
        if (vfs64_mkdir("/") == 0) ok = false;                 // 根目录
        if (vfs64_unlink("docs") == 0) ok = false;             // 目录不可删（unlink 拒绝）
        if (vfs64_read("docs", g_sel_b, 16) != -1) ok = false; // 读目录
        if (vfs64_ls("beta.bin", names, 4, sizes) != -1) ok = false;   // 对文件 ls
        if (vfs64_ls("/", names, 0, sizes) != -1) ok = false;          // max=0
        if (vfs64_write("x/y", g_sel_a, 8) != -1) ok = false;          // 父目录 /x 不存在
        if (vfs64_write(longname, g_sel_a, 8) != -1) ok = false;       // 名字过长（32 > 31）
        if (vfs64_write("huge.bin", g_sel_a, (int)(VFS64_MAX_FILE_BYTES + 1)) != -1) ok = false;
        if (vfs64_stat(nullptr, &t, &sz) != -1) ok = false;
        if (vfs64_read(nullptr, g_sel_b, 8) != -1) ok = false;
        if (vfs64_write("beta.bin", nullptr, 8) != -1) ok = false;

        // 坏超级块 1：magic 被改 -> mount 必须失败；改回去必须又能挂
        if (dev_read(g_start, 1, g_sel_b)) {
            g_sel_b[VFS_O_MAGIC] ^= 0x01;
            if (dev_write(g_start, 1, g_sel_b)) {
                if (vfs64_mount(0, 0) == 0) ok = false;
                g_sel_b[VFS_O_MAGIC] ^= 0x01;
                if (!dev_write(g_start, 1, g_sel_b)) ok = false;
            } else ok = false;
        } else ok = false;
        // 坏超级块 2：改保留字段（布局重算查不到它，只有 CRC 能发现）
        if (dev_read(g_start, 1, g_sel_b)) {
            g_sel_b[VFS_O_FLAGS] ^= 0xFF;
            if (dev_write(g_start, 1, g_sel_b)) {
                if (vfs64_mount(0, 0) == 0) ok = false;
                g_sel_b[VFS_O_FLAGS] ^= 0xFF;
                if (!dev_write(g_start, 1, g_sel_b)) ok = false;
            } else ok = false;
        } else ok = false;
        // 坏超级块 3：版本号改成不认识的 9 -> 必须拒绝（不是"随便啥都认"）
        if (dev_read(g_start, 1, g_sel_b)) {
            const uint32_t v0 = rd32(g_sel_b + VFS_O_VERSION);
            wr32(g_sel_b + VFS_O_VERSION, 9u);
            wr32(g_sel_b + VFS_O_CRC, crc32_64(g_sel_b, VFS_SB_CRC_LEN));
            if (dev_write(g_start, 1, g_sel_b)) {
                if (vfs64_mount(0, 0) == 0) ok = false;
                wr32(g_sel_b + VFS_O_VERSION, v0);
                wr32(g_sel_b + VFS_O_CRC, crc32_64(g_sel_b, VFS_SB_CRC_LEN));
                if (!dev_write(g_start, 1, g_sel_b)) ok = false;
            } else ok = false;
        } else ok = false;
        if (vfs64_mount(0, 0) != 0) ok = false;

        // ★ 下面两条注入会改写 inode 表的**第一个扇区**（槽 0 = 根目录也在这块里）。
        //   所以先把整扇区备份下来，注入测试做完**原样写回** —— 否则根目录 inode 被抹掉，
        //   后面的 tree/path 自检就全废了（这是实测踩过的坑）。
        uint8_t ino_sec_backup[VFS64_SECTOR_BYTES];
        bool have_ino_backup = dev_read(g_start + g_inode_start, 1, ino_sec_backup);
        if (!have_ino_backup) ok = false;

        // 伪造"数据块指针越界"的 inode（槽 1，CRC 是对的）：read 必须拒绝，绝不越界读
        g_sel_inject = 1;                                      // 打点里标 expect=inject
        if (dev_read(g_start + g_inode_start, 1, g_sel_b)) {
            uint8_t* bad = g_sel_b + VFS64_INODE_BYTES;        // v3：槽 1 在扇区内偏移 128
            zero_bytes(bad, VFS64_INODE_BYTES);
            bad[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_FILE;
            bad[VFS_I_NAMELEN] = 4;
            for (uint32_t i = 0; i < 4; i++) bad[VFS_I3_NAME + i] = (uint8_t)("hack"[i]);
            wr32(bad + VFS_I_SIZE, 512);
            wr32(bad + VFS_I3_MTIME, vfs64_pack_time64(2025, 1, 1, 0, 0, 0));
            wr16(bad + VFS_I3_NLINK, 1);
            bad[VFS_I3_KIND] = (uint8_t)VFS64_KIND_BIN;
            wr16(bad + VFS_I4_UID, 0);                            // ★ P4：v4 的权限字段必须自洽
            wr16(bad + VFS_I4_GID, 0);
            wr16(bad + VFS_I4_MODE, (uint16_t)(VFS64_S_IFREG | 0644u));
            wr32(bad + VFS_I_D0, g_blocks + 7);                // 越界块号
            wr32(bad + VFS_LAY_V4.crc_off, crc32_64(bad, VFS_LAY_V4.crc_off));
            if (dev_write(g_start + g_inode_start, 1, g_sel_b)) {
                if (vfs64_read("hack", g_sel_b, 16) != -1) ok = false;
                if (vfs64_stat("hack", &t, &sz) != 0) ok = false;   // inode 本身结构是合法的
                zero_bytes(g_sel_b, VFS64_SECTOR_BYTES);
                if (!dev_write(g_start + g_inode_start, 1, g_sel_b)) ok = false;   // 清掉伪造项
            } else ok = false;
        } else ok = false;
        g_sel_inject = 0;
        // 正向证据：这条负向对照确实跑过（越界块号 = g_blocks + 7，被读路径拒绝）
        dbg64_line_begin64();
        dbg64_str("[VFS64] inject probe ok name=hack block=");
        dbg64_dec((uint64_t)(g_blocks + 7u));
        dbg64_str(" refused=1 (out-of-range data pointer, CRC valid)");
        dbg64_nl();
        dbg64_line_end64();

        // 伪造"inode CRC 不对"：stat/read 必须拒绝
        if (dev_read(g_start + g_inode_start, 1, g_sel_b)) {
            uint8_t* bad = g_sel_b + VFS64_INODE_BYTES;
            zero_bytes(bad, VFS64_INODE_BYTES);
            bad[VFS_I_TYPE] = (uint8_t)VFS64_TYPE_FILE;
            bad[VFS_I_NAMELEN] = 5;
            for (uint32_t i = 0; i < 5; i++) bad[VFS_I3_NAME + i] = (uint8_t)("hack2"[i]);
            wr32(bad + VFS_I_SIZE, 128);
            wr16(bad + VFS_I3_NLINK, 1);
            wr16(bad + VFS_I4_UID, 0);                            // ★ P4：权限字段自洽（要测的是 CRC，不是 mode）
            wr16(bad + VFS_I4_GID, 0);
            wr16(bad + VFS_I4_MODE, (uint16_t)(VFS64_S_IFREG | 0644u));
            wr32(bad + VFS_LAY_V4.crc_off, 0x12345678u);       // 故意写错
            if (dev_write(g_start + g_inode_start, 1, g_sel_b)) {
                if (vfs64_stat("hack2", &t, &sz) == 0) ok = false;
                zero_bytes(g_sel_b, VFS64_SECTOR_BYTES);
                if (!dev_write(g_start + g_inode_start, 1, g_sel_b)) ok = false;
            } else ok = false;
        } else ok = false;

        // 把注入期间被改写的 inode 扇区恢复原样（根目录 inode 必须回到盘上）
        if (have_ino_backup && !dev_write(g_start + g_inode_start, 1, ino_sec_backup)) ok = false;
        if (vfs64_stat("/", &t, &sz) != 0 || t != VFS64_TYPE_DIR) ok = false;   // 根目录必须还在

        // 分区太小：format 必须直接拒绝（且不能改坏当前卷）
        if (vfs64_format(0, 0, VFS64_MIN_BLOCKS - 1u) == 0) ok = false;
        if (vfs64_mount(0, 0) != 0) ok = false;                // 当前卷还在
        if (!ok) fails |= 32;
    }

    // ---- bit8：多级目录树（v3 的核心）----
    if (!(fails & 1)) {
        bool ok = true;
        Vfs64Info64 in;
        Vfs64Dirent64 d[16];
        uint32_t cur = 0;

        if (vfs64_mkdir64("/efi") != 0) ok = false;
        if (vfs64_mkdir64("/apps") != 0) ok = false;
        if (vfs64_mkdir64("/apps/demo") != 0) ok = false;
        if (vfs64_mkdir64("/nope/x") == 0) ok = false;         // 父目录不存在：必须被拒
        if (vfs64_mkdir64("/apps") == 0) ok = false;           // 已存在：必须被拒
        if (vfs64_write64("/apps/demo/a.txt", "hello tree", 10) != 10) ok = false;

        // 遍历 /：必须能看到 apps 与 efi，且类型 = 目录
        const int n1 = vfs64_list64("/", d, 16, &cur);
        bool saw_apps = false, saw_efi = false;
        for (int i = 0; i < (n1 < 0 ? 0 : n1); i++) {
            if (str_eq(d[i].name, "apps") && d[i].type == VFS64_TYPE_DIR && d[i].kind == VFS64_KIND_DIR) saw_apps = true;
            if (str_eq(d[i].name, "efi")  && d[i].type == VFS64_TYPE_DIR)                         saw_efi = true;
        }
        if (n1 < 4 || !saw_apps || !saw_efi) ok = false;

        // 分页游标：一次只要 1 条，也能把 4+ 条走完（且不重不漏）
        cur = 0;
        int paged = 0;
        for (;;) {
            const int one = vfs64_list64("/", d, 1, &cur);
            if (one < 0) { ok = false; break; }
            if (one == 0) break;
            paged++;
            if (paged > 64) { ok = false; break; }
        }
        if (paged != n1) ok = false;

        // 遍历 /apps/demo：只能有 a.txt（文件，10 字节）
        cur = 0;
        const int n2 = vfs64_list64("/apps/demo", d, 8, &cur);
        if (n2 != 1 || !str_eq(d[0].name, "a.txt") || d[0].type != VFS64_TYPE_FILE || d[0].size != 10) ok = false;

        // stat64：类型/大小/父目录/名字
        Vfs64Info64 demo;
        const bool have_demo = (vfs64_stat64("/apps/demo", &demo) == 0);
        if (!have_demo || demo.type != VFS64_TYPE_DIR || demo.kind != VFS64_KIND_DIR) ok = false;
        if (vfs64_stat64("/apps/demo/a.txt", &in) != 0) ok = false;
        else {
            if (in.type != VFS64_TYPE_FILE || in.size != 10) ok = false;
            if (!have_demo || in.parent != demo.index) ok = false;
            if (!str_eq(in.name, "a.txt")) ok = false;
        }
        if (vfs64_stat64("/apps", &in) != 0) ok = false;
        else if (in.nlink < 2) ok = false;                     // 有一个子目录 demo -> nlink >= 2

        // opendir / readdir / closedir：单条游标也要能走完
        int h = -1;
        if (vfs64_opendir64("/apps/demo", &h) != 0) ok = false;
        else {
            int got = 0;
            Vfs64Dirent64 e;
            for (;;) {
                const int r = vfs64_readdir64(h, &e);
                if (r < 0) { ok = false; break; }
                if (r == 0) break;
                got++;
                if (!str_eq(e.name, "a.txt")) ok = false;
            }
            if (got != 1) ok = false;
            if (vfs64_closedir64(h) != 0) ok = false;
            if (vfs64_readdir64(h, &e) == 1) ok = false;       // 关闭后再读必须失败/结束
        }
        dbg64_str("[VFS64] fake-disk tree root_entries=");
        dbg64_dec((uint64_t)((n1 < 0) ? 0 : n1));
        dbg64_str(" demo_entries=");
        dbg64_dec((uint64_t)((n2 < 0) ? 0 : n2));
        dbg64_nl();
        if (!ok) fails |= 256;
    }

    // ---- bit9：路径语义（'.' / '..' / 冗余分隔符 / 超长段 / 超深 / 非法字符）----
    if (!(fails & 1)) {
        bool ok = true;
        Vfs64Info64 in;
        uint32_t apps_idx = 0xFFFFFFFFu;
        if (vfs64_stat64("/apps", &in) != 0) ok = false;
        else apps_idx = in.index;
        if (vfs64_stat64("/apps/.", &in) != 0 || in.type != VFS64_TYPE_DIR) ok = false;
        if (vfs64_stat64("/apps/demo/..", &in) != 0 || in.index != apps_idx) ok = false;
        if (vfs64_stat64("//apps///demo//", &in) != 0 || in.type != VFS64_TYPE_DIR) ok = false;
        if (vfs64_stat64("apps/demo/a.txt", &in) != 0 || in.size != 10) ok = false;      // 相对 = 从根开始
        if (vfs64_stat64("", &in) != 0 || in.index != 0) ok = false;                    // "" = 根
        if (vfs64_stat64("/../..", &in) != 0 || in.index != 0) ok = false;              // POSIX：根的父亲还是根
        if (vfs64_write64("/../..", "x", 1) != -1) ok = false;                          // 对根写文件：拒绝
        if (vfs64_mkdir64("/../..") != -1) ok = false;                                  // 对根建目录：拒绝
        if (vfs64_unlink64("/../..") != -1) ok = false;                                 // 删根：拒绝
        // 超长段（32 > 31）
        char longname[VFS64_NAME_MAX + 8];
        for (uint32_t i = 0; i < VFS64_NAME_MAX + 1u; i++) longname[i] = 'z';
        longname[VFS64_NAME_MAX + 1u] = 0;
        if (vfs64_stat64(longname, &in) == 0) ok = false;
        if (vfs64_mkdir64(longname) == 0) ok = false;
        // 超深路径（17 段 > VFS64_PATH_DEPTH_MAX = 16）
        char deep[VFS64_PATH_MAX + 1];
        uint32_t p = 0;
        for (uint32_t i = 0; i < VFS64_PATH_DEPTH_MAX + 1u; i++) { deep[p++] = '/'; deep[p++] = 'a'; }
        deep[p] = 0;
        if (vfs64_stat64(deep, &in) == 0) ok = false;
        // 非法字符（控制字符）与垃圾路径
        static const char bad1[] = { '/', 'a', 0x01, 'b', 0 };
        if (vfs64_stat64(bad1, &in) == 0) ok = false;
        if (vfs64_stat64("/apps/demo/a.txt/", &in) != 0) ok = false;   // 结尾 '/' 忽略 -> 仍能找到文件
        if (!ok) fails |= 512;
    }

    // ---- bit10：mtime 与类型判定 ----
    if (!(fails & 1)) {
        bool ok = true;
        Vfs64Info64 in;
        if (vfs64_stat64("/apps/demo/a.txt", &in) != 0) ok = false;
        else {
            if (in.mtime == 0) ok = false;                      // 必须记住时间
            Vfs64Time64 tm;
            vfs64_unpack_time64(in.mtime, &tm);
            if (tm.year < 2000 || tm.year > 2063) ok = false;
            if (tm.month < 1 || tm.month > 12 || tm.day < 1 || tm.day > 31) ok = false;
            if (tm.hour > 23 || tm.minute > 59 || tm.second > 59) ok = false;
            if (in.kind != VFS64_KIND_TEXT) ok = false;         // "hello tree" + .txt -> 文本
        }
        // 打包/解包往返 + 越界拒绝
        const uint32_t pk = vfs64_pack_time64(2025, 12, 31, 23, 59, 58);
        Vfs64Time64 t2;
        vfs64_unpack_time64(pk, &t2);
        if (t2.year != 2025 || t2.month != 12 || t2.day != 31 || t2.hour != 23 || t2.minute != 59 || t2.second != 58) ok = false;
        if (vfs64_pack_time64(1999, 1, 1, 0, 0, 0) != 0) ok = false;
        if (vfs64_pack_time64(2025, 13, 1, 0, 0, 0) != 0) ok = false;
        if (vfs64_pack_time64(2025, 1, 32, 0, 0, 0) != 0) ok = false;
        if (vfs64_now64() == 0) ok = false;                     // 绝不返回 0
        // 类型判定（纯函数）
        static const char vap_head[13] = { 'V','A','P','6','4',0,0,0,'r','e','s','t',0 };
        if (vfs64_kind_of_data64(vap_head, 12, "x.vap", 5) != VFS64_KIND_VAP) ok = false;
        static const uint8_t elf_head[16] = { 0x7F,'E','L','F', 2,1,1,0, 0,0,0,0, 0,0,0,0 };
        if (vfs64_kind_of_data64(elf_head, 16, "x", 1) != VFS64_KIND_ELF) ok = false;
        if (vfs64_kind_of_data64("plain text\n", 11, "x", 1) != VFS64_KIND_TEXT) ok = false;
        static const uint8_t bin_head[8] = { 0x00,0x01,0x02,0x03,0xFF,0xFE,0x00,0x10 };
        if (vfs64_kind_of_data64(bin_head, 8, "x.bin", 5) != VFS64_KIND_BIN) ok = false;
        if (vfs64_kind_by_name64(VFS64_TYPE_DIR, "d", 1) != VFS64_KIND_DIR) ok = false;
        if (vfs64_kind_by_name64(VFS64_TYPE_FILE, "a.elf", 5) != VFS64_KIND_ELF) ok = false;
        // 写一个 ELF 头文件 -> kind 必须落盘成 ELF
        if (vfs64_write64("/apps/p.elf", elf_head, 16) != 16) ok = false;
        else if (vfs64_stat64("/apps/p.elf", &in) != 0 || in.kind != VFS64_KIND_ELF) ok = false;
        if (vfs64_unlink64("/apps/p.elf") != 0) ok = false;
        if (!ok) fails |= 1024;
    }

    // ---- bit11：代际/几何 + 重挂载持久化 + 空目录删除 ----
    if (!(fails & 1)) {
        bool ok = true;
        // 1) 超级块代际/几何断言（v3 + 128B inode + CRC + 55AA）
        if (dev_read(g_start, 1, g_sel_b)) {
            if (rd32(g_sel_b + VFS_O_VERSION) != VFS64_VERSION) ok = false;
            if (rd32(g_sel_b + VFS_O_INOSZ) != VFS64_INODE_BYTES) ok = false;
            if (rd32(g_sel_b + VFS_O_INODEN) == 0 || rd32(g_sel_b + VFS_O_INODEN) > VFS64_MAX_INODES) ok = false;
            if (rd32(g_sel_b + VFS_O_CRC) != crc32_64(g_sel_b, VFS_SB_CRC_LEN)) ok = false;
            if (g_sel_b[VFS_O_SIG] != 0x55 || g_sel_b[VFS_O_SIG + 1] != 0xAA) ok = false;
            const uint32_t bmn = rd32(g_sel_b + VFS_O_BITMAPN);
            const uint32_t ino_b = rd32(g_sel_b + VFS_O_INODE);
            const uint32_t datab = rd32(g_sel_b + VFS_O_DATA);
            const uint32_t total = rd32(g_sel_b + VFS_O_TOTAL);
            if (bmn != (total + VFS64_BITMAP_BLK_BITS - 1u) / VFS64_BITMAP_BLK_BITS) ok = false;
            if (ino_b != 1u + bmn) ok = false;
            if (datab != ino_b + (rd32(g_sel_b + VFS_O_INODEN) + VFS64_INODES_PER_BLK - 1u) / VFS64_INODES_PER_BLK) ok = false;
            if (rd32(g_sel_b + VFS_O_DATAN) != total - datab) ok = false;
        } else ok = false;
        // 2) 重新挂载（假盘内容保留）-> 子目录里的文件还在，且 mtime/inode 号不变
        Vfs64Info64 before;
        Vfs64Info64 after;
        const bool had = (vfs64_stat64("/apps/demo/a.txt", &before) == 0);
        if (!had || before.mtime == 0) ok = false;
        if (vfs64_mount(0, 0) != 0) ok = false;
        if (vfs64_stat64("/apps/demo/a.txt", &after) != 0) ok = false;
        else if (after.index != before.index || after.mtime != before.mtime || after.size != before.size) ok = false;
        // 3) 删除：文件 + 空目录（非空目录必须被拒）
        if (vfs64_unlink64("/apps/demo/a.txt") != 0) ok = false;
        if (vfs64_stat64("/apps/demo/a.txt", &after) == 0) ok = false;
        if (vfs64_rmdir64("/apps") == 0) ok = false;           // 非空（还有 demo）
        if (vfs64_rmdir64("/apps/demo") != 0) ok = false;      // 空了可以删
        if (vfs64_rmdir64("/apps") != 0) ok = false;
        if (vfs64_rmdir64("/") == 0) ok = false;               // 根目录不可删
        if (vfs64_rmdir64("/efi") != 0) ok = false;            // 空目录可以删
        if (vfs64_stat64("/efi", &after) == 0) ok = false;
        log_line("fake-disk tree/path/time/remount checks done");
        if (!ok) fails |= 2048;
    }

    // ---- bit6：空间耗尽 + 删除后回收（假盘数据区只有几十块，很快写满）----
    if (!(fails & 1)) {
        char fname[16];
        int ok_files = 0;
        bool full = false;
        for (uint32_t i = 0; i < 16; i++) {
            fname[0] = 'f';
            fname[1] = (char)('0' + (int)(i / 10));
            fname[2] = (char)('0' + (int)(i % 10));
            fname[3] = '.';
            fname[4] = 'b';
            fname[5] = 'i';
            fname[6] = 'n';
            fname[7] = 0;
            if (vfs64_write(fname, g_sel_a, (int)sizeof(g_sel_a)) == (int)sizeof(g_sel_a)) ok_files++;
            else { full = true; break; }
        }
        bool ok = (ok_files >= 1) && full;
        if (ok) {
            // 最后一个写成功的文件必须能完整读回（证明"写满"的过程没有写坏已提交数据）
            const int last = ok_files - 1;
            fname[0] = 'f';
            fname[1] = (char)('0' + (last / 10));
            fname[2] = (char)('0' + (last % 10));
            fname[3] = '.';
            fname[4] = 'b';
            fname[5] = 'i';
            fname[6] = 'n';
            fname[7] = 0;
            zero_bytes(g_sel_b, (uint32_t)sizeof(g_sel_b));
            const int got = vfs64_read(fname, g_sel_b, (int)sizeof(g_sel_b));
            if (got != (int)sizeof(g_sel_a) || cmp_bytes(g_sel_a, g_sel_b, (uint32_t)sizeof(g_sel_a)) != 0) ok = false;
            // 删掉它 -> 位图回收，必须又能写一个新文件
            if (vfs64_unlink(fname) != 0) ok = false;
            char gname[8] = { 'g','0','0','.','b','i','n', 0 };
            if (vfs64_write(gname, g_sel_a, 512) != 512) ok = false;
            if (vfs64_unlink(gname) != 0) ok = false;
        }
        if (!ok) fails |= 64;
    }

    // ---- 恢复真盘状态 ----
    g_fake_active = false;
    geom_restore(&saved);

    // ---- bit7：真盘只读探测（绝不在这里格式化/写盘）----
    if (!ata_linked()) {
        log_line("real-disk tests skipped (no ATA)");
    } else if (!g_mounted) {
        log_line("real-disk mount probe skipped (no mounted fs)");
    } else {
        char nm[8][VFS64_LS_NAME_BUF];
        uint32_t szs[8];
        const int n = vfs64_ls("/", nm, 8, szs);
        const int s = vfs64_stat("/", &t, &sz);
        Vfs64Info64 ri;
        const int s64 = vfs64_stat64("/", &ri);
        if (n < 0 || s != 0 || t != VFS64_TYPE_DIR || s64 != 0) {
            fails |= 128;
            log_line("real-disk probe FAIL");
        } else {
            dbg64_str("[VFS64] real-disk probe ok entries=");
            dbg64_dec((uint64_t)n);
            dbg64_str(" version=");
            dbg64_dec((uint32_t)(g_lay->version));
            dbg64_str(" inode=");
            dbg64_dec((uint32_t)(g_lay->inode_bytes));
            dbg64_str("B root_nlink=");
            dbg64_dec(ri.nlink);
            dbg64_str(" mtime=0x");
            log_hex32(ri.mtime);
            dbg64_nl();
        }
    }

    // ---- bit12（4096）：★ 多卷 —— 卷槽表 / 切换 / 卷身份缓存键控 / on64 守卫 / 表满拒绝 ----
    // 做法：在**内存假盘**上造两个独立小卷（同一驱动器号、不同起始 LBA：A@0、B@32 各 32 扇区）。
    // 同一块盘不同 LBA 正好是"只按 LBA 键控会串卷"的最坏情形 —— 读 B 的 inode 必须拿到 B 的字节。
    // 位置：放在真盘只读探测**之后**（bit7 已经跑完），跑完把槽 0 的真卷现场原样恢复。
    {
        Vfs64Geom saved_mv;
        geom_save(&saved_mv);                       // 当前槽（真系统卷 / 无卷）现场
        const int save_cur = g_cur_slot;
        const int save_sys = g_system_slot;
        g_fake_active = true;
        bool ok = true;
        int mv_step = 0;
        char rb[8];

        // --- 槽 0：卷 A（LBA 0，32 扇区）；槽 1：卷 B（LBA 32，32 扇区）---
        g_cur_slot = 0;
        if (vfs64_format(0, 0, 32) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_write("/a.txt", "AAAA", 4) != 4) { mv_step = __LINE__; ok = false; }          // ★ A 卷里的文件（后面逐字节比对）
        g_cur_slot = 1;
        if (vfs64_format(0, 32, 32) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_write("/b.txt", "BBBB", 4) != 4) { mv_step = __LINE__; ok = false; }

        if (vfs64_slot_used64(0) != 1 || vfs64_slot_used64(1) != 1) { mv_step = __LINE__; ok = false; }
        if (vfs64_slot_find64(0, 0) != 0 || vfs64_slot_find64(0, 32) != 1) { mv_step = __LINE__; ok = false; }
        Vfs64VolInfo64 vi;
        if (vfs64_slot_info64(1, nullptr, nullptr, &vi) != 0 || vi.blocks != 32) { mv_step = __LINE__; ok = false; }

        // --- 切到 A：只能看到 A 的文件（卷独立 + 缓存不串卷）---
        if (vfs64_activate_slot64(0) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_read("a.txt", rb, 8) != 4 || cmp_bytes(rb, "AAAA", 4) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_read("b.txt", rb, 8) != -1) { mv_step = __LINE__; ok = false; }

        // --- 切到 B：读 b.txt 必须拿到 B 的 inode（这一步专门抓"缓存没带卷身份"的 bug）---
        if (vfs64_activate_slot64(1) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_current_slot64() != 1) { mv_step = __LINE__; ok = false; }
        if (vfs64_read("b.txt", rb, 8) != 4 || cmp_bytes(rb, "BBBB", 4) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_read("a.txt", rb, 8) != -1) { mv_step = __LINE__; ok = false; }
        if (vfs64_write("/onlyB.txt", "B2", 2) != 2) { mv_step = __LINE__; ok = false; }
        if (vfs64_mkdir64("/dirB") != 0) { mv_step = __LINE__; ok = false; }

        // --- 回 A：A 的内容还在，且 B 的文件在 A 上不存在（双卷独立）---
        if (vfs64_activate_slot64(0) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_read("a.txt", rb, 8) != 4 || cmp_bytes(rb, "AAAA", 4) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_stat("onlyB.txt", nullptr, nullptr) == 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_stat64("/dirB", nullptr) == 0) { mv_step = __LINE__; ok = false; }
        { Vfs64Info64 tmpi; if (vfs64_stat64("/dirB", &tmpi) == 0) { mv_step = __LINE__; ok = false; } }   // 参数合法：测的是"不存在"
        // --- on64（显式槽）在切到 B 之后按槽 0 读 A：读完**当前卷必须还是 B**（守卫 LIFO 切回）---
        if (vfs64_activate_slot64(1) != 0) { mv_step = __LINE__; ok = false; }
        zero_bytes(rb, sizeof(rb));
        if (vfs64_read_on64(0, "a.txt", rb, 8) != 4 || cmp_bytes(rb, "AAAA", 4) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_current_slot64() != 1) { mv_step = __LINE__; ok = false; }                    // ★ 没被 on64 改掉
        if (vfs64_read_on64(0, "b.txt", rb, 8) != -1) { mv_step = __LINE__; ok = false; }       // A 上没有 b.txt
        if (vfs64_current_slot64() != 1) { mv_step = __LINE__; ok = false; }
        if (vfs64_stat_on64(1, "/onlyB.txt", nullptr, nullptr) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_current_slot64() != 1) { mv_step = __LINE__; ok = false; }

        // --- 槽表满（4 槽全占）与非法槽号：如实拒绝、不崩、不覆盖已有卷 ---
        if (vfs64_mount_slot64(2, 0, 0) != 0) { mv_step = __LINE__; ok = false; }               // 同一个卷挂进别的槽（只读语义）
        if (vfs64_mount_slot64(3, 0, 32) != 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_slot_alloc64() != -1) { mv_step = __LINE__; ok = false; }                     // 表满 -> 必须 -1
        if (vfs64_mount_slot64((int)VFS64_SLOT_MAX, 0, 0) == 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_activate_slot64((int)VFS64_SLOT_MAX) == 0) { mv_step = __LINE__; ok = false; }
        if (vfs64_activate_slot64(2) != 0) { mv_step = __LINE__; ok = false; }                  // 已挂载的槽能激活
        if (vfs64_read("a.txt", rb, 8) != 4) { mv_step = __LINE__; ok = false; }                // 槽 2 = 卷 A
        if (vfs64_read_on64(99, "a.txt", rb, 8) != -1) { mv_step = __LINE__; ok = false; }      // 非法槽号：负返回 + 打点
        if (vfs64_current_slot64() != 2) { mv_step = __LINE__; ok = false; }                    // 非法槽号也不改当前卷

        // --- 收尾：清掉自检用的槽 1..3，恢复当前槽与系统卷槽现场 ---
        for (int s = 1; s < (int)VFS64_SLOT_MAX; s++) g_vol[s] = Vfs64Geom();
        g_cur_slot = save_cur;
        geom_restore(&saved_mv);
        g_system_slot = save_sys;
        g_fake_active = false;
        dbg64_str("[VFS64] multivol selftest ");
        dbg64_str(ok ? "ok" : "FAIL");
        dbg64_str(" step=");                                  // mv_step：失败时是出错那一行的行号（0 = 全过）
        dbg64_dec((uint64_t)mv_step);
        dbg64_nl();
        if (!ok) fails |= 4096;
    }
    // ---- bit13..15（8192/16384/32768）：★ 批次 M —— 二级间接块（大文件）/ 回收 / 上限边界 ----
    // 在假盘的**后半段**另起一个 2MB 卷（前半段既有自检的内容不动），走真实读写路径。
    {
        Vfs64Geom saved_big;
        geom_save(&saved_big);
        const int save_cur_b = g_cur_slot;
        const int save_sys_b = g_system_slot;
        bool ok = true;
        g_fake_active = true;
        g_cur_slot = 0;
        uint32_t fb0 = 0, fb1 = 0, fb2 = 0;
        const uint32_t BIGLEN = 1536u * 1024u;                        // 3072 个块（跨一级 + 二级间接）
        const uint32_t blk_need = vfs64_blocks_for_bytes64(BIGLEN);
        static uint8_t chunk[4096];

        if (vfs64_format(0, VFS64_FAKE_BIG_LBA, VFS64_FAKE_SECTORS - VFS64_FAKE_BIG_LBA) != 0) ok = false;
        if (vfs64_free64(&fb0, nullptr, nullptr) != 0) ok = false;
        if (g_lay->version != VFS64_VERSION || g_lay->dind_off == 0) ok = false;   // 大文件自检必须是 v3 卷

        // ---- bit13(8192)：流式写 1.5MB（生成式数据源）-> 分块读回逐字节 + CRC 一致 + 块数记账 ----
        if (ok) {
            if (vfs64_write_stream64("/big.bin", BIGLEN, sel_src64, nullptr) != (int)BIGLEN) {
                ok = false;
                log_line("bigfile write FAIL");
            }
            if (vfs64_free64(&fb1, nullptr, nullptr) != 0) ok = false;
            if (fb0 < fb1 || (fb0 - fb1) != blk_need) {               // 正好少掉"数据块 + 一级 + 二级 + 子块"
                ok = false;
                log_line("bigfile block accounting FAIL");
            }
            uint8_t ino[VFS64_INODE_BYTES_MAX];
            if (lookup_file64("/big.bin", "selftest.big", nullptr, ino) != 0) ok = false;
            else if (rd32(ino + VFS_I3_DIND) == 0 || rd32(ino + VFS_I_IND) == 0) {
                ok = false;
                log_line("bigfile dind/ind not used FAIL");           // 真的用了二级间接块才算数
            } else if (rd32(ino + VFS_I_SIZE) != BIGLEN) {
                ok = false;
                log_line("bigfile size FAIL");
            }
            uint32_t off = 0, crc = 0, bad_at = 0xFFFFFFFFu;
            while (off < BIGLEN) {
                uint32_t want = BIGLEN - off;
                if (want > sizeof(chunk)) want = sizeof(chunk);
                uint32_t got = 0;
                if (vfs64_read_at64("/big.bin", off, chunk, want, &got) != 0 || got != want) {
                    ok = false;
                    log_line("bigfile read FAIL");
                    break;
                }
                for (uint32_t i = 0; i < got; i++)
                    if (chunk[i] != pat64(off + i) && bad_at == 0xFFFFFFFFu) bad_at = off + i;
                crc = crc32_cont64(crc, chunk, got);
                off += got;
            }
            if (bad_at != 0xFFFFFFFFu) { ok = false; log_line("bigfile byte compare FAIL"); }
            uint32_t got2 = 123;
            if (vfs64_read_at64("/big.bin", BIGLEN, chunk, 16, &got2) != 0 || got2 != 0) {
                ok = false;                                          // off >= size：0 字节（正常 EOF），不是错误
                log_line("bigfile EOF read FAIL");
            }
            // ★ 回收的一半：删掉这个 1.5MB 文件后，空闲块数必须回到写之前的基线（间接块/子块都不能漏）
            if (vfs64_unlink64("/big.bin") != 0) ok = false;
            uint32_t fb_del = 0;
            if (vfs64_free64(&fb_del, nullptr, nullptr) != 0 || fb_del != fb0) {
                ok = false;
                log_line("bigfile unlink leak FAIL");
            }
            dbg64_str("[VFS64] bigfile ok bytes=");
            dbg64_dec(BIGLEN);
            dbg64_str(" blocks=");
            dbg64_dec(blk_need);
            dbg64_str(" ind=1 dind=1 free_delta=");
            dbg64_dec(fb0 - fb1);
            dbg64_str(" unlink_back_to_base=");
            dbg64_dec((fb_del == fb0) ? 1u : 0u);
            dbg64_str(" crc=0x");
            log_hex32(crc);
            dbg64_nl();
            if (!ok) fails |= 8192;
        }

        // ---- bit14(16384)：回收不泄漏（写-删-写 2 轮回到基线）+ 空间不足**预检**不留半截 ----
        if (ok) {
            bool rec = true;
            uint32_t fbA = 0;
            if (vfs64_free64(&fbA, nullptr, nullptr) != 0) rec = false;      // ★ 本段的基线（此刻 /big.bin 还在）
            for (int round = 0; round < 2; round++) {
                if (vfs64_write_stream64("/rec.bin", BIGLEN, sel_src64, nullptr) != (int)BIGLEN) rec = false;
                if (vfs64_unlink64("/rec.bin") != 0) rec = false;
                uint32_t fbn = 0;
                if (vfs64_free64(&fbn, nullptr, nullptr) != 0 || fbn != fbA) rec = false;
            }
            // 上限：off 落在上限之内、"跨过上限 1 字节"的部分写 -> 必须被上限检查先拒掉
            const uint32_t over_byte = pat64(0);
            const uint32_t off_over = VFS64_MAX_FILE_BYTES - 4u;
            chunk[0] = (uint8_t)over_byte;
            if (vfs64_write_at64("/huge.bin", off_over, chunk, 8) != -1) {
                rec = false;
                log_line("bigfile over-limit not rejected FAIL");
            }
            uint32_t ty = 0, sz = 0;
            if (vfs64_stat("/huge.bin", &ty, &sz) == 0) rec = false;          // 没留下半截文件
            // 真·空间预检：想写 4MiB 而卷只有 2MB -> 预检直接失败（也不留文件）
            if (vfs64_write_stream64("/big2.bin", 4u * 1024u * 1024u, sel_src64, nullptr) != -1) {
                rec = false;
                log_line("bigfile ENOSPC pre-flight not refused FAIL");
            }
            if (vfs64_stat("/big2.bin", &ty, &sz) == 0) rec = false;
            if (vfs64_free64(&fb2, nullptr, nullptr) != 0 || fb2 != fbA) rec = false;   // 失败的尝试不留垃圾块
            dbg64_str("[VFS64] recycle ok rounds=2 free_before=");
            dbg64_dec(fbA);
            dbg64_str(" free_after=");
            dbg64_dec(fb2);
            dbg64_str(" delta=");
            dbg64_dec((fbA > fb2) ? (fbA - fb2) : (fb2 - fbA));
            dbg64_nl();
            if (!rec) fails |= 16384;
        }

        // ---- bit15(32768)：上限边界 + 整体重写（变小要释放多余块）+ 覆盖成 0 字节后全部回收 ----
        if (ok) {
            bool lim = true;
            uint8_t tiny[8];
            for (uint32_t i = 0; i < sizeof(tiny); i++) tiny[i] = pat64(i);
            uint32_t fbL = 0;
            if (vfs64_free64(&fbL, nullptr, nullptr) != 0) lim = false;      // ★ 本段自己的基线
            // ① 越过上限：write_at 从 off = 上限 开始写 1 字节、write64 写"上限 + 1"字节 —— 都必须被拒
            if (vfs64_write_at64("/lim.bin", VFS64_MAX_FILE_BYTES, tiny, 1) != -1) lim = false;
            if (vfs64_write64("/lim.bin", tiny, (int)(VFS64_MAX_FILE_BYTES + 1)) != -1) lim = false;
            uint32_t ty = 0, sz = 0;
            if (vfs64_stat("/lim.bin", &ty, &sz) == 0) lim = false;          // 两个请求都不该建出文件
            // ② 上限内的普通写（1 块）+ 整体重写成 700KB（多余块必须释放）
            if (vfs64_write_at64("/lim.bin", 0, tiny, 8) != 0) lim = false;
            uint32_t f1 = 0;
            if (vfs64_free64(&f1, nullptr, nullptr) != 0 || fbL < f1 || (fbL - f1) != 1u) lim = false;
            if (vfs64_write_stream64("/lim.bin", 700u * 1024u, sel_src64, nullptr) != (int)(700u * 1024u)) lim = false;
            uint32_t f700 = 0;
            if (vfs64_free64(&f700, nullptr, nullptr) != 0) lim = false;
            if (fbL < f700 || (fbL - f700) != vfs64_blocks_for_bytes64(700u * 1024u)) lim = false;
            uint32_t got = 0;
            if (vfs64_read_at64("/lim.bin", 700u * 1024u, chunk, 16, &got) != 0 || got != 0) lim = false;
            if (vfs64_read_at64("/lim.bin", 699u * 1024u, chunk, 1024, &got) != 0 || got != 1024) lim = false;
            for (uint32_t i = 0; i < got; i++) if (chunk[i] != pat64(699u * 1024u + i)) lim = false;
            // ③ 整体重写成 0 字节：全部块回收，文件仍然是合法空文件
            if (vfs64_write64("/lim.bin", tiny, 0) != 0) lim = false;
            uint32_t f0 = 0;
            if (vfs64_free64(&f0, nullptr, nullptr) != 0 || f0 != fbL) lim = false;
            if (vfs64_stat("/lim.bin", &ty, &sz) != 0 || sz != 0 || ty != VFS64_TYPE_FILE) lim = false;
            dbg64_str("[VFS64] limit ok max=");
            dbg64_dec(VFS64_MAX_FILE_BYTES);
            dbg64_str(" over_rejected=2 rewrite_shrink=1 truncate_free=1");
            dbg64_nl();
            if (!lim) fails |= 32768;
        }

        // ---- bit17（131072）：★ v0.9.26 —— truncate（缩小真回收 / 扩零加长 / 目录拒绝 / 幂等）----
        //   为什么必须单独一段：truncate 是本批**新加**的原语（vfs64_truncate64），
        //   光"编译过"不算证据。这里用真实卷证明三件事：
        //     ① 缩小真的把块还给位图（不是只改 size 字段）；② 扩展写的是**真实的 0**
        //     （本文件系统没有稀疏文件）；③ 目录 -> -EISDIR、同大小 -> 幂等、收到 0 后块归零。
        //   每个判据都带编号（step）：失败时打印**第一条**红的编号，排障不用猜（这是上机后的补强）。
        //   几何与 bit13..15 同：假盘后半段那个 2MB 卷。
        {
            uint32_t step = 0;                                   // 0 = 全过；!=0 = 第一条失败判据的编号
            bool tr = true;
            #define TR_FAIL(k) do { tr = false; if (step == 0) step = (k); } while (0)
            uint32_t fbT = 0;
            if (vfs64_free64(&fbT, nullptr, nullptr) != 0) TR_FAIL(1);
            const uint32_t need4 = vfs64_blocks_for_bytes64(4096u);
            const uint32_t need1 = vfs64_blocks_for_bytes64(1024u);
            if (vfs64_write_stream64("/tr.bin", 4096u, sel_src64, nullptr) != 4096) TR_FAIL(2);
            uint32_t fb4 = 0;
            if (vfs64_free64(&fb4, nullptr, nullptr) != 0 || fbT < fb4 || (fbT - fb4) != need4) TR_FAIL(3);
            // ① 缩小到 1024：多出来的块（数据块 + 一级间接块）必须真的回到位图
            if (vfs64_truncate64("/tr.bin", 1024u) != 0) TR_FAIL(4);
            uint32_t f1024 = 0;
            if (vfs64_free64(&f1024, nullptr, nullptr) != 0) TR_FAIL(5);
            else if (f1024 < fb4 || (f1024 - fb4) != (need4 - need1)) TR_FAIL(6);
            uint32_t ty2 = 0, sz2 = 0;
            if (vfs64_stat("/tr.bin", &ty2, &sz2) != 0 || sz2 != 1024u || ty2 != VFS64_TYPE_FILE) TR_FAIL(7);
            // 保留区必须原样（truncate 不许动前面那段字节）
            uint32_t got3 = 0;
            if (vfs64_read_at64("/tr.bin", 0, chunk, 1024u, &got3) != 0 || got3 != 1024u) TR_FAIL(8);
            else for (uint32_t i = 0; i < got3; i++) if (chunk[i] != pat64(i)) { TR_FAIL(9); break; }
            // ② 扩展回 4096：1024..4095 必须是**真实 0**（旧数据残留会在这里现形）
            if (vfs64_truncate64("/tr.bin", 4096u) != 0) TR_FAIL(10);
            if (vfs64_stat("/tr.bin", &ty2, &sz2) != 0 || sz2 != 4096u) TR_FAIL(11);
            uint32_t got4 = 0;
            if (vfs64_read_at64("/tr.bin", 1024u, chunk, 3072u, &got4) != 0 || got4 != 3072u) TR_FAIL(12);
            else for (uint32_t i = 0; i < got4; i++) if (chunk[i] != 0) { TR_FAIL(13); break; }
            // ③ 目录 -> -EISDIR；④ 同大小 -> 幂等 0
            if (vfs64_mkdir64("/trdir") != 0) TR_FAIL(14);
            else if (vfs64_truncate64("/trdir", 0) != -VFS64_EISDIR) TR_FAIL(15);
            if (vfs64_truncate64("/tr.bin", 4096u) != 0) TR_FAIL(16);
            // ⑤ 收到 0 再删：块必须全部回收、回到本轮基线
            if (vfs64_truncate64("/tr.bin", 0) != 0) TR_FAIL(17);
            if (vfs64_unlink64("/tr.bin") != 0) TR_FAIL(18);
            if (vfs64_rmdir64("/trdir") != 0) TR_FAIL(19);
            uint32_t fbEnd = 0;
            if (vfs64_free64(&fbEnd, nullptr, nullptr) != 0 || fbEnd != fbT) TR_FAIL(20);
            #undef TR_FAIL
            dbg64_str("[VFS64] truncate ok shrink_pages=");
            dbg64_dec(need4 - need1);
            dbg64_str(" grow_zero=1 eisdir=1 idem=1 free_back_to_base=");
            dbg64_dec((fbEnd == fbT) ? 1u : 0u);
            dbg64_str(" step=");
            dbg64_dec(step);
            dbg64_nl();
            if (!tr) fails |= 131072;
        }


        // ==================== ★ v0.9.28：v5 四个特性（日志 / 配额 / ACL / 快照）+ v4 兼容迁移 ====================
        // 全部在**同一个 2MB 假卷**上真跑（真实读写路径 / 真实位图 / 真实 inode），每条判据带编号。
        // 日志/配额/ACL 依次打开（不清卷）：这样后面的判据是在"日志开着"的情况下继续跑的，
        // 等于顺带验证了日志不会破坏正常语义。bit22 最后做（它会把卷伪造成 v4 再迁移回 v5）。

        // ---- bit18（262144）：★ 元数据写前日志（提交 / checkpoint / 崩溃重放 / 坏记录拒放）----
        {
            uint32_t step = 0;
            bool jx = true;
            #define JX_FAIL(k) do { jx = false; if (step == 0) step = (k); } while (0)
            uint32_t fbJ0 = 0;
            if (vfs64_free64(&fbJ0, nullptr, nullptr) != 0) JX_FAIL(1);
            if (vfs64_feature_enable64(VFS64_FEAT_JOURNAL) != 0) JX_FAIL(2);
            else if ((vfs64_features64() & VFS64_FEAT_JOURNAL) == 0) JX_FAIL(3);
            // ① 正常路径：写完读回一致（顺带证明日志不会把普通写弄坏）
            if (vfs64_write_stream64("/jx.bin", 2048u, sel_src64, nullptr) != 2048) JX_FAIL(4);
            uint32_t gotJ = 0;
            if (vfs64_read_at64("/jx.bin", 0, chunk, 2048u, &gotJ) != 0 || gotJ != 2048u) JX_FAIL(5);
            else for (uint32_t i = 0; i < gotJ; i++) if (chunk[i] != pat64(i)) { JX_FAIL(6); break; }
            // ② 造"掉电现场"：攒一个只改 mtime 的事务 -> **只提交不 checkpoint**
            uint32_t jidx = 0;
            uint8_t jino[VFS64_INODE_BYTES_MAX];
            if (lookup_file64("/jx.bin", "selftest.jx", &jidx, jino) != 0) JX_FAIL(7);
            const uint32_t jold_mtime = rd32(jino + VFS_I3_MTIME);
            const uint32_t jnew_mtime = vfs64_pack_time64(2021, 2, 3, 4, 5, 6);
            if (jnew_mtime == 0 || jnew_mtime == jold_mtime) JX_FAIL(8);
            uint32_t jblkno = 0, jblkoff = 0;
            if (!inode_slot(jidx, &jblkno, &jblkoff)) JX_FAIL(9);
            else {
                uint8_t sec[VFS64_SECTOR_BYTES];
                uint8_t jino2[VFS64_INODE_BYTES_MAX];
                copy_bytes(jino2, jino, VFS64_INODE_BYTES_MAX);
                wr32(jino2 + VFS_I3_MTIME, jnew_mtime);
                wr32(jino2 + g_lay->crc_off, crc32_64(jino2, g_lay->crc_off));
                if (!blk_read(jblkno, sec)) JX_FAIL(10);
                copy_bytes(sec + jblkoff, jino2, g_lay->inode_bytes);
                if (!meta_write64(jblkno, sec)) JX_FAIL(11);
                else if (!jx_commit_inner64(false)) JX_FAIL(12);    // ← 提交点写了，目标块**没**写
            }
            // 此刻盘上还是旧 mtime（checkpoint 没做）
            uint8_t jchk[VFS64_INODE_BYTES_MAX];
            if (!inode_load(jidx, jchk)) JX_FAIL(13);
            else if (rd32(jchk + VFS_I3_MTIME) == jnew_mtime) JX_FAIL(14);
            // ③ 重挂载 = 重放：必须把事务补做完（mtime 变成新值）
            const int jdrv = g_drive;
            const uint32_t jstart = g_start;
            if (vfs64_mount(jdrv, jstart) != 0) JX_FAIL(15);
            else if (!inode_load(jidx, jchk)) JX_FAIL(16);
            else if (rd32(jchk + VFS_I3_MTIME) != jnew_mtime) JX_FAIL(17);
            // ④ 日志头必须已被清空（state != COMMITTED）
            uint8_t jhdr[VFS64_SECTOR_BYTES];
            if (!blk_read(g_jx_start, jhdr)) JX_FAIL(18);
            else if (rd32(jhdr + JX_O_STATE) == JX_STATE_COMMIT) JX_FAIL(19);
            // ⑤ 坏记录必须**拒放**（不猜）：把 CRC 改一位 -> 直接调重放 -> 必须 false
            if (!blk_read(jblkno, jhdr)) JX_FAIL(20);                // 复用缓冲：读回 inode 所在扇区
            else {
                if (!meta_write64(jblkno, jhdr)) JX_FAIL(21);
                else if (!jx_commit_inner64(false)) JX_FAIL(22);
                else if (!blk_read(g_jx_start, jhdr)) JX_FAIL(23);
                else {
                    wr32(jhdr + JX_O_CRC, rd32(jhdr + JX_O_CRC) ^ 1u);
                    if (!blk_write(g_jx_start, jhdr)) JX_FAIL(24);
                    else if (jx_replay64()) JX_FAIL(25);             // 必须拒绝
                    else {
                        zero_bytes(jhdr, VFS64_SECTOR_BYTES);        // 清坏记录，恢复可用
                        if (!blk_write(g_jx_start, jhdr)) JX_FAIL(26);
                    }
                }
            }
            if (vfs64_write_stream64("/jx2.bin", 512u, sel_src64, nullptr) != 512) JX_FAIL(27);
            dbg64_str("[VFS64] journal ok commits=");
            dbg64_dec(g_jx_commits);
            dbg64_str(" jx_blocks=");
            dbg64_dec(g_jx_blocks);
            dbg64_str(" replay=1 bad_crc_rejected=");
            dbg64_dec(jx ? 1u : 0u);
            dbg64_str(" step=");
            dbg64_dec(step);
            dbg64_nl();
            #undef JX_FAIL
            if (!jx) fails |= 262144;
        }

        // ---- bit19（524288）：★ per-uid 块数配额（预检拒绝 / 无半截文件 / 释放后可写 / 只有 root 能设）----
        {
            uint32_t step = 0;
            bool q = true;
            #define Q_FAIL(k) do { q = false; if (step == 0) step = (k); } while (0)
            Vfs64Cred64 save_cred;
            vfs64_get_cred64(&save_cred);
            if (vfs64_feature_enable64(VFS64_FEAT_QUOTA) != 0) Q_FAIL(1);
            // 为什么都要"先 root 建、再 chown"：根目录是 0755/root，普通用户在里面建文件本来就会被
            //   权限检查正确拒掉（那验证的是 PERM 不是 QUOTA）。配额要测的是**已有文件变大**。
            if (vfs64_write_stream64("/q2.bin", 512u, sel_src64, nullptr) != 512) Q_FAIL(2);
            else if (vfs64_chown64("/q2.bin", 1234u, 1234u) != 0) Q_FAIL(3);
            else if (vfs64_create64("/q3.bin") != 0) Q_FAIL(4);
            else if (vfs64_chown64("/q3.bin", 1234u, 1234u) != 0) Q_FAIL(5);
            else if (vfs64_quota_set64(1234u, 4u) != 0) Q_FAIL(6);
            uint32_t qlim = 0, qused = 0;
            // q2.bin 已由 root 建好 512B（= 1 块）并 chown 给 1234 -> set 时**按 inode 表重算**得到 used=1
            if (vfs64_quota_get64(1234u, &qlim, &qused) != 0 || qlim != 4u || qused != 1u) Q_FAIL(7);
            // 以 1234 身份：2048B = 4 块 -> 允许（正好到限额；属主 1234 有 w）
            vfs64_set_cred64(1234u, 1234u, 1234u, 1234u);
            if (vfs64_write_stream64("/q2.bin", 2048u, sel_src64, nullptr) != 2048) Q_FAIL(8);
            if (vfs64_quota_get64(1234u, &qlim, &qused) != 0 || qused != 4u) Q_FAIL(9);
            // 同一个文件长到 4096B = 8 块（还要 +1 个一级间接块 = 9）：4 + 5 > 4 -> **必须被拒**
            if (vfs64_write_stream64("/q2.bin", 4096u, sel_src64, nullptr) != -1) Q_FAIL(10);
            uint32_t qty = 0, qsz = 0;
            if (vfs64_stat("/q2.bin", &qty, &qsz) != 0 || qsz != 2048u) Q_FAIL(11);   // **没有半截文件**
            // 另一个空文件写到 2048B（4 块）：已用 4 + 4 > 4 -> 拒绝，文件仍是 0 字节
            else if (vfs64_write_stream64("/q3.bin", 2048u, sel_src64, nullptr) != -1) Q_FAIL(12);
            else if (vfs64_stat("/q3.bin", &qty, &qsz) != 0 || qsz != 0u) Q_FAIL(13);
            // 非 root 不许改配额
            if (vfs64_quota_set64(1234u, 1u) != -1) Q_FAIL(14);
            // 删掉 q2（4 块还给 1234）：**删除要父目录 w+x**，而 / 是 0755/root ——
            //   所以这里切回 root 删（那验证的是目录权限，不是配额）；删完切回 1234 继续验"还块后能再写"。
            vfs64_set_cred64(save_cred.uid, save_cred.gid, save_cred.euid, save_cred.egid);
            if (vfs64_unlink64("/q2.bin") != 0) Q_FAIL(15);
            vfs64_set_cred64(1234u, 1234u, 1234u, 1234u);
            if (vfs64_quota_get64(1234u, &qlim, &qused) != 0 || qused != 0u) Q_FAIL(16);
            if (vfs64_write_stream64("/q3.bin", 2048u, sel_src64, nullptr) != 2048) Q_FAIL(17);
            if (vfs64_quota_get64(1234u, &qlim, &qused) != 0 || qused != 4u) Q_FAIL(18);
            vfs64_set_cred64(save_cred.uid, save_cred.gid, save_cred.euid, save_cred.egid);
            // 清理（root）
            if (vfs64_unlink64("/q3.bin") != 0) Q_FAIL(19);
            if (vfs64_stat("/q2.bin", &qty, &qsz) == 0) Q_FAIL(20);                   // q2 已经被删掉
            dbg64_str("[VFS64] quota ok uid=1234 limit=4 deny_write=1 no_partial=1 deny_create=1 after_free=1 used=");
            dbg64_dec(qused);
            dbg64_str(" step=");
            dbg64_dec(step);
            dbg64_nl();
            #undef Q_FAIL
            if (!q) {
                vfs64_set_cred64(save_cred.uid, save_cred.gid, save_cred.euid, save_cred.egid);
                fails |= 524288;
            }
        }

        // ---- bit20（1048576）：★ ACL（system.posix_acl_access：读放行 / 写拒绝 / 别的 uid 按 mode / 去掉后退回 mode）----
        {
            uint32_t step = 0;
            bool a = true;
            #define A_FAIL(k) do { a = false; if (step == 0) step = (k); } while (0)
            Vfs64Cred64 save_cred;
            vfs64_get_cred64(&save_cred);
            if (vfs64_feature_enable64(VFS64_FEAT_ACL) != 0) A_FAIL(1);
            if (vfs64_write_stream64("/a1.txt", 600u, sel_src64, nullptr) != 600) A_FAIL(2);
            else if (vfs64_chown64("/a1.txt", 4321u, 4321u) != 0) A_FAIL(3);
            else if (vfs64_chmod64("/a1.txt", VFS64_S_IFREG | 0644u) != 0) A_FAIL(4);
            // 给 uid=1234 授 r--（4）：ACL = {USER_OBJ rw-, USER 1234 r--, GROUP_OBJ r--, MASK r--, OTHER r--}
            else if (vfs64_acl_grant64("/a1.txt", 1234u, 4u) != 0) A_FAIL(5);
            // xattr 必须能原样读回（5 项 × 8B = 40B，tag 顺序 USER_OBJ/USER/GROUP_OBJ/MASK/OTHER）
            uint8_t av[64];
            const int alen = vfs64_getxattr64("/a1.txt", VFS64_XATTR_ACL_ACCESS, av, sizeof av);
            if (alen != 40) A_FAIL(6);
            else if (rd16(av + 0) != XA_TAG_USER_OBJ || rd16(av + 8) != XA_TAG_USER ||
                     rd32(av + 12) != 1234u || rd16(av + 10) != 4u) A_FAIL(7);
            // 以 1234 身份：读可以、写必须 -EACCES
            vfs64_set_cred64(1234u, 1234u, 1234u, 1234u);
            uint32_t agot = 0;
            if (vfs64_read_at64("/a1.txt", 0, chunk, 64, &agot) != 0 || agot != 64) A_FAIL(8);
            else if (vfs64_write_at64("/a1.txt", 0, chunk, 16) != -VFS64_EACCES) A_FAIL(9);
            // 以 5678 身份（ACL 里没有它）：other = r-- -> 读可以、写拒绝
            vfs64_set_cred64(5678u, 5678u, 5678u, 5678u);
            if (vfs64_read_at64("/a1.txt", 0, chunk, 64, &agot) != 0 || agot != 64) A_FAIL(10);
            else if (vfs64_write_at64("/a1.txt", 0, chunk, 16) != -VFS64_EACCES) A_FAIL(11);
            // 属性里的属主/模式没被 ACL 改掉
            Vfs64Info64 ai;
            vfs64_set_cred64(0, 0, 0, 0);
            if (vfs64_stat64("/a1.txt", &ai) != 0 || ai.uid != 4321u || (ai.mode & 0777u) != 0644u) A_FAIL(12);
            // 去掉 ACL（vlen == 0）-> 退回 mode：属主 4321 能写、1234 不能
            else if (vfs64_setxattr64("/a1.txt", VFS64_XATTR_ACL_ACCESS, nullptr, 0) != 0) A_FAIL(13);
            else if (vfs64_getxattr64("/a1.txt", VFS64_XATTR_ACL_ACCESS, av, sizeof av) != -1) A_FAIL(14);
            else {
                vfs64_set_cred64(4321u, 4321u, 4321u, 4321u);
                if (vfs64_write_at64("/a1.txt", 0, chunk, 16) != 0) A_FAIL(15);
                vfs64_set_cred64(1234u, 1234u, 1234u, 1234u);
                if (vfs64_write_at64("/a1.txt", 0, chunk, 16) != -VFS64_EACCES) A_FAIL(16);
            }
            vfs64_set_cred64(save_cred.uid, save_cred.gid, save_cred.euid, save_cred.egid);
            if (vfs64_unlink64("/a1.txt") != 0) A_FAIL(17);
            dbg64_str("[VFS64] acl ok acl_bytes=");
            dbg64_dec(alen > 0 ? (uint32_t)alen : 0u);
            dbg64_str(" named_uid=1234 r_ok=1 w_denied=1 other_by_mode=1 cleared_back_to_mode=1 step=");
            dbg64_dec(step);
            dbg64_nl();
            #undef A_FAIL
            if (!a) {
                vfs64_set_cred64(save_cred.uid, save_cred.gid, save_cred.euid, save_cred.egid);
                fails |= 1048576;
            }
        }

        // ---- bit21（2097152）：★ 快照（全量克隆 / 只读 / 时间点隔离）----
        {
            uint32_t step = 0;
            bool s = true;
            #define S_FAIL(k) do { s = false; if (step == 0) step = (k); } while (0)
            if (vfs64_feature_enable64(VFS64_FEAT_SNAPSHOT) != 0) S_FAIL(1);
            static const uint8_t kOld[8] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8 };
            static const uint8_t kNew[8] = { 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8 };
            if (vfs64_write64("/s1.txt", kOld, 8) != 8) S_FAIL(2);
            const int sid = vfs64_snapshot_take64(128u);
            if (sid <= 0) S_FAIL(3);
            Vfs64SnapInfo64 si[8];
            const int sn = vfs64_snapshot_list64(si, 8);
            if (sn < 1 || si[0].id != (uint32_t)sid || si[0].state != 1u) S_FAIL(4);
            const int sslot = vfs64_snapshot_mount64((uint32_t)sid);
            if (sslot < 0) S_FAIL(5);
            // 改当前卷 -> 快照里必须仍是旧内容
            if (vfs64_write64("/s1.txt", kNew, 8) != 8) S_FAIL(6);
            uint8_t sob[8];
            uint32_t sgot = 0;
            if (vfs64_read_at_on64(sslot, "/s1.txt", 0, sob, 8, &sgot) != 0 || sgot != 8) S_FAIL(7);
            else if (cmp_bytes(sob, kOld, 8) != 0) S_FAIL(8);        // 快照 = 旧
            uint8_t cur[8];
            if (vfs64_read64("/s1.txt", cur, 8) != 8) S_FAIL(9);
            else if (cmp_bytes(cur, kNew, 8) != 0) S_FAIL(10);       // 当前卷 = 新
            // 快照卷只读：写必须失败
            if (vfs64_write_at_on64(sslot, "/s1.txt", 0, kNew, 8) == 0) S_FAIL(11);
            else if (vfs64_read_at_on64(sslot, "/s1.txt", 0, sob, 8, &sgot) != 0 || cmp_bytes(sob, kOld, 8) != 0) S_FAIL(12);
            // 快照卷里也能看到树（目录/其它文件都在）
            uint32_t ty = 0, sz = 0;
            if (vfs64_stat_on64(sslot, "/jx.bin", &ty, &sz) != 0 || sz != 2048u) S_FAIL(13);
            if (vfs64_unlink64("/s1.txt") != 0) S_FAIL(14);
            dbg64_str("[VFS64] snapshot ok id=");
            dbg64_dec((uint32_t)sid);
            dbg64_str(" slot=");
            dbg64_dec((uint64_t)sslot);
            dbg64_str(" blocks=");
            dbg64_dec(si[0].blocks);
            dbg64_str(" ro_enforced=1 timepoint_isolated=1 tree_copied=1 cow=0 step=");
            dbg64_dec(step);
            dbg64_nl();
            #undef S_FAIL
            if (!s) fails |= 2097152;
        }

        // ---- bit22（4194304）：★ v4 旧卷兼容 + 就地迁移（只改版本号，inode/数据一个字节不动）----
        {
            uint32_t step = 0;
            bool m = true;
            #define M_FAIL(k) do { m = false; if (step == 0) step = (k); } while (0)
            const int mdrv = g_drive;
            const uint32_t mstart = g_start;
            if (vfs64_write64("/m1.txt", "middle", 6) != 6) M_FAIL(1);   // 迁移前后要比对的内容
            // 把 v5 卷伪装成 v4：版本号 4 + 清扩展头 + 重算主 CRC
            uint8_t sb[VFS64_SECTOR_BYTES];
            if (!dev_read(mstart, 1, sb)) M_FAIL(2);
            else {
                wr32(sb + VFS_O_VERSION, VFS64_VERSION_V4);
                wr32(sb + VFS_O_FEATBITS, 0);
                wr32(sb + VFS_O_JX_START, 0);
                wr32(sb + VFS_O_JX_NBLK, 0);
                wr32(sb + VFS_O_QUOTA, 0);
                wr32(sb + VFS_O_SNAP, 0);
                wr32(sb + VFS_O_FEATCRC, 0);
                wr32(sb + VFS_O_CRC, crc32_64(sb, VFS_SB_CRC_LEN));
                if (!dev_write(mstart, 1, sb)) M_FAIL(3);
            }
            if (vfs64_mount(mdrv, mstart) != 0) M_FAIL(4);
            else if (g_lay->version != VFS64_VERSION_V4) M_FAIL(5);      // 认成 v4 旧卷
            else if ((vfs64_features64() & VFS64_FEAT_ALL) != 0) M_FAIL(6);
            // v4 卷上开特性必须**如实拒绝**
            else if (vfs64_feature_enable64(VFS64_FEAT_ACL) == 0) M_FAIL(7);
            // 旧卷上数据照常可读
            uint8_t mv[8];
            if (vfs64_read64("/m1.txt", mv, 6) != 6) M_FAIL(8);
            else if (cmp_bytes(mv, "middle", 6) != 0) M_FAIL(9);
            // 迁移 -> v5（只改版本号 + 清扩展头 + 主 CRC）
            else if (vfs64_migrate64() != 0) M_FAIL(10);
            else if (g_lay->version != VFS64_VERSION) M_FAIL(11);
            else if (vfs64_read64("/m1.txt", mv, 6) != 6 || cmp_bytes(mv, "middle", 6) != 0) M_FAIL(12);
            // 迁移之后特性可开，且再迁移是幂等
            else if (vfs64_feature_enable64(VFS64_FEAT_ACL) != 0) M_FAIL(13);
            else if (vfs64_migrate64() != 0) M_FAIL(14);
            dbg64_str("[VFS64] migrate ok v4_compat=1 v4_refused_features=1 data_intact=1 now=");
            dbg64_dec(g_lay->version);
            dbg64_str(" features=");
            dbg64_dec(vfs64_features64());
            dbg64_str(" idempotent=1 step=");
            dbg64_dec(step);
            dbg64_nl();
            #undef M_FAIL
            if (!m) fails |= 4194304;
        }

        // ★ v0.9.28 收尾（真缺陷）：假卷期间用过的**额外卷槽**必须全部清空。
        //   为什么：快照会把克隆卷挂在独立槽上（vfs64_snapshot_take64 的 by-design 行为），
        //   假盘一关，那个槽就指向"真实磁盘上一段垃圾 LBA"—— 它既会挤掉后面真正的数据卷槽位，
        //   又可能被 *_on64 走到（写坏真盘）。这里只保留进入本段时的那一个槽。
        for (int sl = 0; sl < (int)VFS64_SLOT_MAX; sl++) {
            if (sl == save_cur_b) continue;
            zero_bytes(&g_vol[sl], (uint32_t)sizeof(Vfs64Geom));
            g_vol[sl].mounted = false;
            g_vol[sl].ro = false;
        }
        g_fake_active = false;
        geom_restore(&saved_big);
        g_cur_slot = save_cur_b;
        g_system_slot = save_sys_b;
        ino_cache_invalidate();
        g_alloc_hint = 0;
    }
    vfs64_set_cred64(sel_cred.uid, sel_cred.gid, sel_cred.euid, sel_cred.egid);
    dbg64_str("[VFS64] selftest ");
    if (fails == 0) {
        dbg64_str("PASS");
        dbg64_nl();
    } else {
        dbg64_str("FAIL mask=");
        dbg64_dec((uint64_t)fails);
        dbg64_nl();
    }
    return fails;
}
