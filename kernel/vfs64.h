// vfs64.h - VimtuFS2：Vimtu64 的极简但**真实**的磁盘文件系统
//           （v4 = 目录树 + 二级间接块 + **uid/gid/mode 权限位**；v3/v2 旧卷仍可挂载）
//
// 为什么自研格式而不是 FAT16/32：
//   本阶段需求是"格式化 / 挂载 / 建多级目录 / 建文件 / 写 / 读 / 删 / 遍历 + 元数据自校验"，
//   不允许引入 libc / 堆 / 浮点。自研的 8 字段超级块 + 固定 inode 规则全部写在源码里，
//   验收时可以直接按扇区对偏移做检查，比猜 FAT 的 BPB/簇链语义更省事。
//
// ==================== 磁盘布局（相对**分区起始 LBA**；1 块 = 1 扇区 = 512B，块号从 0 开始）====================
//   块 0                : 超级块（magic "VIMTUFS2"，末尾 0xAA55，自带 CRC32）
//   块 1 .. 1+bmn-1     : 空闲块位图（每块 512B = 4096 个块位，1 = 已用）
//   块 bp .. bp+ibn-1   : inode 表（固定大小记录，见下；inode 0 = 根目录）
//   块 dp .. 总块数-1   : 数据区（文件内容 + 一级间接块）
//   其中 bmn = ceil(总块数/4096)、ibn = ceil(inode 数/每块 inode 数)、bp = 1+bmn、dp = bp+ibn；
//   这些数字都写在超级块里，挂载时**逐项重算校验**（不信任盘上数字，见 sb_verify）。
//
// ==================== 卷版本（**唯一定义点就是本节 + vfs64.cpp 的 LAY_V2/V3/V4/V5**）====================
//   版本字段：超级块偏移 8（u32）；inode 记录大小：超级块偏移 44（u32）。
//   * **v5（★ v0.9.28 起 vfs64_format 的产出）= v4 + 特性扩展头 + inode 的 xattr/快照字段**：
//       超级块 [64,88) = 特性扩展头（feature_bits / journal_start / journal_blocks / quota_blk /
//       snap_blk / feature_crc；主 CRC 仍只覆盖 [0,60)，所以扩展头不影响主 CRC 口径）；
//       inode 保留区前 8 字节 = xattr_blk(81) + snap_flags(85)，其余 [89,124) 仍必须全 0。
//       **feature_bits == 0（默认）= 行为与 v4 逐字节相同**；四个特性由 vfs64_feature_enable64 打开。
//       与 v4 的 inode 前 81 字节/位图/几何/主 CRC 全同 -> v4 卷**不需要搬数据**就能 vfs64_migrate64 就地升 v5。
//   * **v4（旧卷，仍可挂载读写；可用 vfs64_migrate64 升到 v5）= 本文档描述的格式 + 权限字段**：
//       超级块：块 0，偏移见 vfs64.cpp 的 VFS_O_*（CRC32 覆盖 [0,60)，签名 0xAA55）**与 v3 逐字节相同**
//       inode ：**128 B/个**（每块 4 个），布局见下（v3 的保留区首 6 字节变成 uid/gid/mode）
//       名字上限 31 B；inode 上限 512；单文件上限 8 MiB（二级间接块）；目录树多级路径
//   * **v3（旧卷，仍能挂载读写）**：超级块/几何/inode 大小全同 v4；**没有 uid/gid/mode 字段**
//       （偏移 75..123 是"必须为 0"的保留区）→ 读作 属主 root(0/0)、模式按类型默认
//       （目录 0755、文件 0644）；**权限拦截对 v3/v2 旧卷如实关闭**（没有字段就无法表达属主，
//       见 .cpp 的 [PERM64] legacy 打点）——不编造一个属主然后拦住用户。
//   * **v2（旧卷，仍能挂载）**：版本=2、inode=64 B/个、8 个/块、名字上限 27 B、
//       没有 mtime/kind/nlink 字段，按"单层语义"工作；同样没有权限字段。
//
// ---- v4 inode（128 B，全部小端；偏移为**唯一权威定义**，vfs64.cpp 有 static_assert）----
//   0   u8  type      0 = 空槽 / 1 = 普通文件 / 2 = 目录
//   1   u8  namelen   名字字节数 0..31（0 只用于根目录）
//   2   u16 rsvd      必须为 0
//   4   u32 size      文件字节数（目录恒为 0：目录没有数据块）
//   8   u32 d0        直接块 0
//   12  u32 d1        直接块 1
//   16  u32 d2        直接块 2
//   20  u32 d3        直接块 3
//   24  u32 ind       一级间接块（512B / 4B = 128 个块号）
//   28  u32 parent    父目录 inode 号（根目录 = 自己 = 0）
//   32  u32 mtime     **修改时间**，打包编码见下；0 = 未知（v2 卷/无 RTC）
//   36  u16 nlink     链接数：普通文件 = 1；目录 = 1 + 直接子目录数（只维护计数，**不提供链接原语**）
//   38  u8  kind      类型判定缓存（VFS64_KIND_*，写文件时按内容算好，供 UI 直接用）
//   39  u8  rsvd2     必须为 0
//   40  31B name      名字（ASCII 可打印，NUL 不写盘，长度看 namelen）
//   71  u32 dind      **二级间接块**（128 个"一级间接块"号，每个再指 128 个数据块 -> 16384 块）
//                     0 = 没有（<= 67584 B 的文件 / 批次 M 之前写的 v3 卷 / v2 卷没有这个字段）
//   ---- ★ P4（v4 新增；v3 卷这 6 字节必须是 0）----
//   75  u16 uid       属主用户 ID（0 = root）
//   77  u16 gid       属主组 ID（0 = root；本系统"每组一个用户"：普通用户 gid = uid）
//   79  u16 mode      **Linux 风格模式**：类型位 + 权限位（S_IFDIR|0755 / S_IFREG|0644）；
//                     权限位只有 0777（不实现 setuid/setgid/sticky —— 如实标注）
//   81  ..  123       保留区，必须全 0
//                     （★ v5 且 ACL/快照特性打开时：81 = u32 xattr_blk、85 = u32 snap_flags，其余 [89,124) 仍全 0）
//   124 u32 crc32     inode CRC32（覆盖 [0,124)）
//   **mtime 打包编码**：(年-2000)<<26 | 月<<22 | 日<<17 | 时<<12 | 分<<6 | 秒
//     （6+4+5+5+6+6 = 32 位；年 2000..2063、月 1..12、日 1..31、时 0..23、分/秒 0..59；
//      与 kernel/x86_64.cpp 的 rtc_get_date64（月 1..12、年已加 2000）口径一致）
//
// ---- v3 -> v4 的映射（读旧卷时唯一要做的事）----
//   旧 v3 inode 的 [75,124) 全 0（旧内核的 rsvd3 检查）→ v4 内核按布局读：
//     uid = 0（root）、gid = 0（root）、mode = S_IFDIR|0755（目录）/ S_IFREG|0644（文件）。
//   反过来：v4 卷上新写的 inode 在**旧 v3 内核**眼里保留区非 0 -> 那一个 inode 会被拒（单向升级，
//   与"批次 M 的 dind"同一口径，如实标注）。

// ==================== ★ 批次 M：二级间接块 / ★ P4：权限字段（都是"保留区再利用"）====================
// 批次 M：v3 inode 的保留区首 4 字节（偏移 **71**）从"必须为 0"变成 u32 **`dind`（二级间接块）**；
//   块链层级（"唯一权威定义"= 下面这张表 + vfs64.cpp 的 VFS_I_*/VFS64_MAX_* 常量）：
//      fs 块 0..3          : inode 的 d0..d3（4 块 = 2048 B）
//      fs 块 4..131        : inode->ind 指向的一级间接块里的 128 个块号（64 KiB）
//      fs 块 132..16515    : inode->dind 指向的二级间接块里的 128 个"子块号"，每个子块 128 个块号
//                            （128×128 = 16384 块 = 8 MiB）
//   合计映射能力 16516 块 = 8456192 B；**对外上限取整到 16384 块 = 8388608 B（8 MiB）**。
// P4（本批）：保留区**再取 6 字节**（偏移 75/77/79 = uid/gid/mode），保留区缩到 [81,124)。
//   inode 仍是 128 B、每块仍是 4 个、inode 区几何、CRC 覆盖区间 [0,124)、名字上限 31 B、
//   inode 总数上限 512 —— 超级块、位图、几何计算、CRC 规则**全都没变**，只有版本号从 3 升到 4
//   （v3 卷没有这 6 字节，读出来是"默认属主 root + 默认模式"，权限拦截对旧卷关闭）。
// v2 卷：inode 只有 64 B、**没有 dind / uid / gid / mode 字段**（32..59 是名字、60 是 CRC）→ 上限仍 67584 B。
// ---- 目录表示（取舍写清）----
//   名字**放在 inode 里**（不另设目录项结构、目录没有数据块）："目录" = 父 inode 号等于它的
//   那批 inode 的集合。取舍：
//     好处：少一层指针（目录数据块）→ 少一类越界与一类坏链；一个目录天然支持多个子项；
//           读写/删除路径完全复用文件那套块管理；格式小到一页纸能写清。
//     代价：条目总数上限 = inode 数（512）；列目录/查名字是 O(inode 数) 线性扫描
//           （vfs64.cpp 用一个"inode 所在扇区"缓存把扫描的读盘次数降到 1/4）；
//           **没有硬链接/符号链接**；目录不能有"第二个名字"。
//
// ---- 路径语义（v3 起；大小写敏感、ASCII）----
//   * 绝对路径 "/dir/sub/file"；相对路径 "dir/file" 等价于 "/dir/file"
//     （VFS 层没有"当前目录"概念 —— 终端/应用自己维护 cwd，见 kernel/fd64.h）。
//   * 分隔符 '/'：连续的 "//" 等价于一个；结尾的 '/' 忽略；"" 与 "/" 都是根目录。
//   * "." = 当前目录（跳过）；".." = 父目录（**根目录的父目录还是根目录**，POSIX 语义）。
//   * 单段长度 ≤ 该卷的名字上限（v3 = 31 B、v2 = 27 B）；整条路径 ≤ VFS64_PATH_MAX(128) B；
//     路径段数 ≤ VFS64_PATH_DEPTH_MAX(16)。
//   * 段内字符必须是可打印 ASCII（0x21..0x7E，'/' 除外）：不合法一律 -1 + 打点。
//   * 所有索引（inode 号 / 块号 / 段下标）**先范围校验再用**，越界一律打点 + 返回 -1，绝不越界读写。
//
// ---- 如实标注的限制 ----
//   * 单文件上限：**v6 卷 = 512 MiB（536,870,912 B = 1,048,576 块）**；v3/v4/v5 卷 = 8 MiB；v2 卷 = 67584 B。
//       v6 的块链：直接 4 块 + 一级间接 128 块 + 二级间接 128×128 块 + **三级间接 128³ = 2,097,152 块**
//       （偏移 89 的 u32 `t_ind`）→ 映射能力 2,113,668 块；对外上限取 1,048,576 块（512 MiB）。
//       v3/v4/v5 卷没有 `t_ind` 字段（[89,124) 必须全 0），所以它们**仍按 8 MiB 工作** —— 这是刻意的：
//       旧盘升级到 v6 需要重排 inode 保留区，做不到"就地无损"，所以只让新格式化的卷拿到 512 MiB。
//     **只有 v3 及以后有间接块与权限字段**；v2 卷的 inode 只有 64 B → 单文件上限仍是 67584 B。
//     空间语义：**没有稀疏文件**（size 以内的每个 fs 块必须有映射块；read 碰到未映射块 = 损坏 -> -1 打点）。
//     写空洞由上层（fd64 的"seek 过末尾再写"）**补零**，FS 层只负责把块写满。
//   * 名字上限 31 B（v3/v4/v5）/ 27 B（v2）；inode 总数上限 512（格式化上限 2048）；目录深度上限 16 层；
//     **没有硬链接**（符号链接从 v0.7.0 起支持）；**v5 起有 ACL/xattr 与元数据日志/配额/快照**
//     （见"★ v5 特性"一节），v4 及更旧卷没有这四样（写纪律仍只有"先数据后 inode"的提交顺序）。
//     权限模型见"★ P4 权限"一节。
//   * 删除：文件可以删（vfs64_unlink64）；**空目录**可以删（vfs64_rmdir64）；非空目录必须自己先清空。
//   * 兼容 API vfs64_ls 的名字缓冲是 [32]，实现里把超过 31 B 的名字截断（v3 上限就是 31，所以
//     实际不会截断）；新代码请用 vfs64_list64 / opendir+readdir（报告完整名字 + 类型 + 时间）。
//   * **改名**（批次 J）：vfs64_rename64 只能**同目录改名**（改 inode 的 name 字段）；
//     **没有跨目录移动、没有递归删除**（非空目录只能自己先清空）。
//   * **空间查询**（批次 J）：vfs64_free64 给数据区空闲块/字节数（写前估用；位图读失败如实返回 -1）。
//
// ---- 使用顺序 ----
//   vfs64_format(drive, start_lba, sectors)   // 建 v4 卷（成功后新卷即处于已挂载状态）
//   vfs64_mount(drive, start_lba)             // 或者挂载已有卷（v2/v3/v4 都认）
//   vfs64_list64 / read64 / write64 / mkdir64 / unlink64 / rmdir64 / stat64 / create64
//   vfs64_chmod64 / vfs64_chown64             // ★ P4：改模式/属主（Linux 语义的裁剪版）
//   vfs64_opendir64 / readdir64 / closedir64  // 游标式遍历（适合长列表，不一次读爆缓冲）
//   vfs64_tree_dump64("/", 64, 4)             // 串口打目录树（验收 grep；有界，超出打 truncated）
//   vfs64_dump64()                            // 串口打当前状态
//   vfs64_selftest64()                        // 64 扇区假盘自检 + 真盘只读探测
//
// ==================== ★ v5 特性（v0.9.28：日志 / 配额 / ACL / 快照）====================
// 四个特性都是**格式级**能力（要能在盘上表达出来），所以升到 v5；但它们默认**全部关闭**
// （feature_bits == 0 -> 与 v4 逐字节相同），由 vfs64_feature_enable64 逐个打开：
//   * JOURNAL（bit0）：元数据写前日志。一次操作里"位图 + 指针块 + inode"被做成一个原子事务
//     （日志头 state=COMMITTED 是提交点）；挂载时 jx_replay64() 把崩溃遗留的已提交事务补做完。
//     **只管元数据**：文件数据块仍是"先写数据后写指针"，掉电不会产生悬空指针，只是这次内容可能没落地。
//   * QUOTA（bit1）：per-uid 块数上限。记账粒度 = 一次写操作的块数增量，超限在**动手之前**失败
//     （返回 -1，不产生半截文件）；删除/变小永远放行。打点 [QUOTA] deny uid=.. want=.. limit=..
//   * ACL（bit2）：`system.posix_acl_access`（Linux 二进制 posix_acl 数组）存在 inode 的 xattr 块里；
//     有 ACL 时权限判定**完全按 ACL**（含 MASK），没有才退回 mode 三段位。root 一律绕过。
//   * SNAPSHOT（bit3）：只读快照 = 在卷内预留一段连续区，把当前树**全量克隆**成一个独立 v5 卷
//     并挂成只读槽。**不是 COW**（空间与时间代价如实标注：拍一次 = 全量读 + 全量写）。
//
// ==================== ★ P4：权限（Linux 语义的裁剪版）====================
// 调用方身份 = 一份**凭证**（credentials）：uid/gid/euid/egid。
//   * 终端/桌面（内核任务 0）用**会话身份**：userdb64 在 login/su/sudo -i/exit 时调
//     vfs64_set_cred64()（见 kernel/userdb64.cpp）；启动早期/系统组件 = root（默认值 0/0/0/0）。
//   * ring3 进程（proc64）**每进程一份**：proc64 记录 uid/gid/euid/egid，fork/execve 继承，
//     任务被调度时由 proc64 的钩子把当前凭证发布给 VFS（vfs64_set_proc_cred64）；
//     切回内核线程（任务 0）时自动恢复会话身份。setuid/setgid/seteuid 系统调用改的就是这份。
// 判定规则（三段：owner / group / other；**没有附加组**，group 只比 gid 与 egid）：
//   读文件/列目录 需要 `r`；写/改 需要 `w`；进目录/遍历路径 需要 `x`（每一级都要）；
//   目录里建/删/改名 需要该目录 `w+x`（Linux 语义）。
//   **root（euid == 0）绕过所有 DAC 检查**（Linux 的 CAP_DAC_OVERRIDE 口径：root 连 x 都不要；
//   本实现取"完全绕过"这一档，且**只在 v4 卷上做检查** —— v2/v3 旧卷没有字段，见上）。
//   违反时返回 **-EACCES(-13)** 并打点（有上限）：
//     [PERM64] deny op=<op> path=<p> uid=<euid> mode=<4 位八进制> need=<r|w|x 组合>
//   chmod：root 或属主；chown：**仅 root**（属主/组也不许改，如实标注）。
//   umask：新建文件的模式 = (目录 0777 / 文件 0666) & ~umask（默认 022）。
#pragma once
#include <stdint.h>

// ---- 卷头/几何常量（与 vfs64.cpp 的偏移注释一一对应）----
#define VFS64_MAGIC            "VIMTUFS2"   // 8B；老占位超级块是 "VIMTUFS1"，故意区分
#define VFS64_VERSION          6u           // ★ v0.12.16：新格式化产出（v6 = v5 + 三级间接块 t_ind -> 单文件 512 MiB）
#define VFS64_VERSION_V6       6u           // 与 VFS64_VERSION 同值（显式名字，给"按版本选布局"读得懂）
#define VFS64_VERSION_V4       4u           // 旧卷（P4 的 v4：有权限字段、无特性扩展头；仍可挂载读写，可迁移到 v5）
#define VFS64_VERSION_V3       3u           // 旧卷（批次 M 的 v3：有 dind、无权限字段；仍可挂载）
#define VFS64_VERSION_V2       2u           // 旧卷（仍可挂载）
#define VFS64_SECTOR_BYTES     512u
#define VFS64_BLOCK_BYTES      512u         // 1 块 = 1 扇区（不做块缓存，够简单）
#define VFS64_INODE_BYTES      128u         // v3/v4 inode 记录大小
#define VFS64_INODES_PER_BLK   4u           // 512 / 128
#define VFS64_INODE_BYTES_V2   64u          // v2 inode 记录大小
#define VFS64_INODES_PER_BLK_V2 8u          // 512 / 64
#define VFS64_NAME_MAX         31u          // v3/v4 名字上限（[32] 兼容缓冲够用）
#define VFS64_NAME_MAX_V2      27u          // v2 名字上限
#define VFS64_DIRECT_BLOCKS    4u           // 直接块（2 KiB）
#define VFS64_INDIRECT_PTRS    128u         // 一级间接块 = 512B / 4B = 128 个数据块号
#define VFS64_DIND_CHILDREN    128u         // 二级间接块 = 128 个"一级间接块"号（每个再指 128 块）
#define VFS64_TIND_CHILDREN    128u         // ★ v6：三级间接块 = 128 个"二级间接块"号（每个再 128×128 块）
#define VFS64_L2_FIRST_BLOCK   (VFS64_DIRECT_BLOCKS + VFS64_INDIRECT_PTRS)   // 132：第一个走二级间接的 fs 块
// ★ v6：三级间接区从 16516 开始。t_ind 指向 128 个"二级间接块"，每个再展开 128×128 块。
#define VFS64_L3_FIRST_BLOCK   (VFS64_L2_FIRST_BLOCK + VFS64_DIND_CHILDREN * VFS64_INDIRECT_PTRS)  // 16516
#define VFS64_T3_CAPACITY      (VFS64_TIND_CHILDREN * VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS)   // 2,097,152 块
#define VFS64_MAX_MAP_BLOCKS   (VFS64_L3_FIRST_BLOCK + VFS64_T3_CAPACITY)    // 2,113,668 块的**映射能力**
// ★ v6：单文件上限 1,048,576 块 = **512 MiB**（映射能力 2,113,668 块，留 2 倍余量给未来的更高版本）。
//   为什么是 512 MiB 而不是"用满映射能力"：inode.size 是 u32（理论 4 GiB-1），但 512 MiB 已经
//   覆盖"塞一个安装包/一份镜像"的实际需求；上限越小，disk 上可能出现的半坏链的最大扫描深度越小。
#define VFS64_MAX_FILE_BLOCKS  1048576u     // 1,048,576 块
#define VFS64_MAX_FILE_BYTES   (VFS64_MAX_FILE_BLOCKS * VFS64_BLOCK_BYTES)   // 536870912（512 MiB）
#define VFS64_MAX_FILE_BYTES_V5 8388608u    // ★ v3/v4/v5 卷的上限（没有 t_ind 字段）：4 + 128 + 128*128 块 = 8 MiB
#define VFS64_MAX_FILE_BYTES_V2 67584u      // v2 卷（inode 没有 dind 字段）的上限：4 + 128 块
#define VFS64_READ_CHUNK_BYTES 4096u        // ★ 推荐分块大小（上层一次读/写这么多；见 fd64/explorer）
// ★ v0.6.0：512 -> 2048。512 个 inode 在装完全部交付物后只剩 108 个空闲，而"把图标包
//   （/System/icons）拆成单个 PNG"要再多 280 个左右 —— 先放开上限，再搬目录。
//   为什么不取 4096：inode 表大小 = inodes/4 扇区（512 -> 128、2048 -> 512、4096 -> 1024），
//   列目录要扫全表，按 ATA PIO 实测 0.72 MB/s 折算 64KB≈89ms / 256KB≈356ms / 512KB≈730ms。
//   2048 已留 3 倍余量（现用 404 + 图标 280 + 目录 10 ≈ 700）。
// ★ v0.9.28：**密度也一起改了** —— vfs64_format 从 total/64 提到 **total/16**（每 8 KiB 数据一个 inode）。
//   为什么：total/64 对 24,759 块的分区只给 386 个 inode，而装完整系统要用 525 个 —— 越界后果不是
//   "报错"，而是写失败 + 每次失败泄漏一个 inode，整机启动退化成写失败风暴（实测）。
//   旧卷（inon=512）仍然能挂：挂载只校验 inon <= VFS64_MAX_INODES。
#define VFS64_MAX_INODES       2048u        // inode 总数上限（v3/v4 格式化上限；v2 卷历史上最多 256）
#define VFS64_BITMAP_BLK_BITS  4096u        // 512B * 8
#define VFS64_MIN_BLOCKS       32u          // 格式化下限（16KB 分区）
#define VFS64_PATH_MAX         128u         // 整条路径字节上限
#define VFS64_PATH_DEPTH_MAX   16u          // 路径段数上限
#define VFS64_LS_NAME_BUF      32u          // 兼容 API vfs64_ls 的名字缓冲（旧调用方写死 32）
#define VFS64_DIRSTREAM_MAX    8u           // 同时打开的目录游标数
// 当前卷是否有权限字段（v4 = 1）。旧卷（v2/v3）没有字段 -> chmod/chown 无意义（属主显示 root、模式默认）。
int vfs64_perm_fields64();
#define VFS64_SLOT_MAX         4u           // ★ 多卷：卷槽数（0 = 系统卷，另外最多 3 个数据卷 -> D:/E:/F:）

// ==================== ★ v0.9.28：VimtuFS2 **v5** 与四个特性位 ====================
// 为什么升 v5（而不是往 v4 里塞）：日志/配额/ACL/快照是**格式级**能力，必须能在盘上表达出来；
// 但 v5 与 v4 的 inode 前 81 字节、位图、几何、主 CRC 口径**完全同形**，差别只有两处：
//   ① 超级块 [64,88) 的**特性扩展头**（v4 这些字节必须全 0）：
//        +64 u32 feature_bits / +68 u32 journal_start_blk / +72 u32 journal_blocks
//        +76 u32 quota_blk    / +80 u32 snap_blk / +84 u32 feature_crc（覆盖 [64,84)）
//   ② inode 保留区前 8 字节：+81 u32 xattr_blk、+85 u32 snap_flags（其余 [89,124) 仍必须全 0）
// 因此 **v4 卷不需要搬一个字节就能迁移到 v5**（vfs64_migrate64 只改版本号 + 扩展头 + 主 CRC）。
// v2/v3/v4 旧卷继续能挂载：v2/v3 没有权限字段与特性；v4 有权限字段但不能开特性。
// 铁律：feature_bits == 0 时行为与 v4 逐字节相同（这是所有既有夹具/回归的前提）。
#define VFS64_VERSION_V5       5u
#define VFS64_FEAT_JOURNAL     1u           // 元数据写前日志（崩溃一致性）
#define VFS64_FEAT_QUOTA       2u           // per-uid 块数配额
#define VFS64_FEAT_ACL         4u           // POSIX ACL 子集（xattr：system.posix_acl_access）
#define VFS64_FEAT_SNAPSHOT    8u           // 只读快照（全量克隆，**非** COW）
#define VFS64_FEAT_ALL         (VFS64_FEAT_JOURNAL | VFS64_FEAT_QUOTA | VFS64_FEAT_ACL | VFS64_FEAT_SNAPSHOT)
#define VFS64_INO_XATTR_OFF    81u          // ★ v5：u32 xattr 块号（ACL 特性打开时才允许非 0）
#define VFS64_INO_SNAPF_OFF    85u          // ★ v5：u32 快照标记
#define VFS64_JX_MAX_BLOCKS    16u          // 单个日志事务最多携带的元数据块数

// 当前挂载卷的特性位（未挂载 = 0）。
uint32_t vfs64_features64();
// 打开一个特性（只对**当前卷**；需要 root；v5 卷）。返回 0 = 已生效/本来就是开的，-1 = 失败（已打点）。
//   JOURNAL : 在数据区找一段**连续**空闲块当日志区（1 + VFS64_JX_MAX_BLOCKS 块）
//   QUOTA   : 分配 1 块配额表（16 项 × {uid,limit,used,flags}）
//   ACL     : 只置位（xattr 块按需分配）
//   SNAPSHOT: 分配 1 块快照表（8 项 × {id,start,blocks,taken}）
// 打点：[VFS64] feature on bit=<n> name=<...> ...（失败 reason=...）
int vfs64_feature_enable64(uint32_t bit);
// 串口打一行当前卷的特性状态（终端 `vol` / 自动验收 grep）。
void vfs64_features_dump64();
// ★ 旧卷迁移：v4 -> v5 **就地**（只改版本号 + 清扩展头 + 重算主 CRC；inode/数据一个字节都不动）。
// 返回 0 = 成功（或本来就是 v5）；-1 = 未挂载/是 v2/v3（如实拒绝，要求重新格式化）。打点 [VFS64] migrate。
int vfs64_migrate64();
// ★ v0.9.28：xattr / ACL（名字取 POSIX 风格；值就是 Linux 的二进制 posix_acl 数组）。
//   setxattr：vlen == 0 = 删除该项；只有 root 或属主能改；返回 0 / -1 / -EACCES。
//   getxattr：返回值的字节数（缓冲不够就只返回长度，不拷）；-1 = 没有这个 xattr / 没开 ACL。
//   acl_grant：便捷入口 —— 造一份 {USER_OBJ, USER(uid), GROUP_OBJ, MASK, OTHER} 的 ACL 并写入，
//   其余项按文件当前 mode 补齐（这样"只改一个 uid 的权限"不会顺带放宽别人）。
int vfs64_setxattr64(const char* path, const char* name, const void* val, uint32_t vlen);
int vfs64_getxattr64(const char* path, const char* name, void* buf, uint32_t cap);
int vfs64_acl_grant64(const char* path, uint32_t uid, uint32_t perm3);
#define VFS64_XATTR_ACL_ACCESS "system.posix_acl_access"
// 配额设置/查询（root 才能设；limit == 0xFFFFFFFF = 不限）。打点 [QUOTA] set ok uid=.. limit=.. used=.. / [QUOTA] deny。
//   ★ used **在设置时按 inode 表重算一次**（不是只信"本 uid 自己的写"的历史记账）：
//     否则 root 建好再 chown 过来的文件、以及配额打开之前就存在的文件都不会被算进去。
int vfs64_quota_set64(uint32_t uid, uint32_t limit_blocks);
int vfs64_quota_get64(uint32_t uid, uint32_t* limit_blocks, uint32_t* used_blocks);
#define VFS64_QUOTA_UNLIMITED  0xFFFFFFFFu
// ★ v0.9.30：把整张配额表渲染成文本（给合成文件 /proc/vimtu/quota 用）。
//   每行 `uid=<n> limit=<n|unlimited> used=<n> flags=<n>`；空项（哨兵 uid=0xFFFFFFFF）跳过。
//   返回写入字节数（不含结尾 0）；表没开/读失败 -> -1。
int vfs64_quota_dump64(char* out, uint32_t cap);
// ★ v0.9.30：日志区只读信息（给 /proc/vimtu/journal 用）。
//   返回 0；-1 = 没挂载。commits/txid 是**运行时**视图（commits 从挂载起累计）。
int vfs64_journal_info64(uint32_t* start_blk, uint32_t* blocks, uint32_t* commits, uint32_t* txid);

// ==================== ★ v0.9.28：只读快照（**全量克隆，不是 COW**）====================
// 快照表 = 1 块：头 {u32 magic "SNP1"; u32 max=8; u32 next_id; u32 used}
//   项 8 × 24B：{id; start_blk; blocks; taken; state(0=拷贝中 1=就绪); slot}
// take：在数据区预留一段**连续**空闲块 -> 在预留区里格式化一个**独立的 v5 卷** ->
//       把当前目录树整棵拷进去 -> 该卷以**只读**方式挂在一个独立卷槽上。
// 语义边界（如实写清）：拍完之后的写不影响已拍好的快照；符号链接不进快照（没有 readlink_on64）。
// 空间代价 = 预留区大小；时间代价 = 全部数据读一遍 + 写一遍（ATA PIO 上很慢，这是非 COW 的代价）。
struct Vfs64SnapInfo64 {
    uint32_t id;
    uint32_t start_blk;      // 卷内相对块号（快照卷起始）
    uint32_t blocks;         // 快照卷块数
    uint32_t taken;          // 打包 mtime
    uint32_t state;          // 0 = 拷贝中 / 1 = 就绪
    uint32_t slot;           // 挂载在哪个卷槽（0xFFFFFFFF = 未挂）
};
// 返回快照 id（>= 1）；-1 = 失败（已打点）。want_blocks == 0 = 自动估（已用数据块 × 2，64..4096 块）。
int vfs64_snapshot_take64(uint32_t want_blocks);
int vfs64_snapshot_list64(Vfs64SnapInfo64* out, int max);
int vfs64_snapshot_mount64(uint32_t id);      // 返回卷槽号（只读）；-1 = 失败

// ---- ★ P4：inode 权限字段偏移（唯一权威定义；vfs64.cpp 有 static_assert 钉住）----
#define VFS64_INO_UID_OFF      75u          // u16 属主 uid（v4 才有；v3 该处必须为 0）
#define VFS64_INO_GID_OFF      77u          // u16 属主 gid
#define VFS64_INO_MODE_OFF     79u          // u16 类型位 + 权限位（S_IF*|0777）
#define VFS64_INO_RSVD4_OFF    81u          // v4 保留区起点 [81,124)

// ---- mode 的位（Linux 风格的裁剪：只有类型位 + 0777；不实现 setuid/setgid/sticky）----
#define VFS64_S_IFMT           0170000u     // 类型掩码
#define VFS64_S_IFREG          0100000u     // 普通文件
#define VFS64_S_IFDIR          0040000u     // 目录
#define VFS64_S_IFLNK          0120000u     // ★ v0.7.0：符号链接（Linux 同值）
#define VFS64_S_IRWXU          0000700u
#define VFS64_S_IRWXG          0000070u
#define VFS64_S_IRWXO          0000007u
#define VFS64_S_IRWX           0000777u
#define VFS64_S_IRUSR          0000400u
#define VFS64_S_IWUSR          0000200u
#define VFS64_S_IXUSR          0000100u
#define VFS64_DEF_DIR_MODE     (VFS64_S_IFDIR | 0755u)   // 新建目录默认模式（再 & ~umask）
#define VFS64_DEF_FILE_MODE    (VFS64_S_IFREG | 0644u)   // 新建文件默认模式（再 & ~umask）
#define VFS64_LEGACY_DIR_MODE  (VFS64_S_IFDIR | 0755u)   // v2/v3 旧卷"读出来的默认模式"
#define VFS64_LEGACY_FILE_MODE (VFS64_S_IFREG | 0644u)
#define VFS64_UMASK_DEFAULT    022u
#define VFS64_EACCES           13            // -EACCES：权限不足（VFS 层的"权限错"）
#define VFS64_EISDIR           21            // -EISDIR：拿目录当文件（truncate 用）
#define VFS64_EPERM            1             // -EPERM：chown 等"只有 root 能做"的操作
#define VFS64_ELOOP            40            // -ELOOP：软链接展开层数超限（与 Linux 同值）

// 一次调用期间"调用方身份"（不落盘；只影响 DAC 判定）
struct Vfs64Cred64 {
    uint32_t uid, gid, euid, egid;
};

// 设置/读取**会话身份**（userdb64 的 login/su/exit 调；同时立即成为当前生效凭证）。
void vfs64_set_cred64(uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid);
void vfs64_get_cred64(Vfs64Cred64* out);
// 进程身份发布（proc64 的任务切换钩子调）：have = 0 -> 恢复会话身份（内核任务 0）。
void vfs64_set_proc_cred64(int have, uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid);
// umask：返回旧值（new_mask & 0777）。本系统 umask 是**全局一份**（会话/进程退出不重置，如实标注）。
uint32_t vfs64_umask64(uint32_t new_mask);
uint32_t vfs64_get_umask64();

// access(2) 的最小实现：mask 用 Linux 低 3 位（4=r / 2=w / 1=x，0 只查存在）。
// 返回 0 = 允许；-EACCES = 权限不足；-1 = 路径不存在/非法/未挂载。
int vfs64_access64(const char* path, uint32_t mask);

// chmod / chown（Linux 语义的裁剪版：mode 只取类型位 + 0777；chown 只有 root 能做）。
// 返回 0 = 成功；-VFS64_EACCES(-13) = 非属主且非 root；-1 = 只有 root 能做/不存在/旧卷无字段。
int vfs64_chmod64(const char* path, uint32_t mode);
int vfs64_chown64(const char* path, uint32_t uid, uint32_t gid);   // uid/gid 传 (uint32)-1 = 不改
int vfs64_chmod_on64(int slot, const char* path, uint32_t mode);
int vfs64_chown_on64(int slot, const char* path, uint32_t uid, uint32_t gid);

// ★ fs64 用：把"当前卷"临时切到 slot **但不改调用方身份**（权限判定照常）。
// 返回 0 = 已进入（*out_saved = 进入前的槽号，退出时原样交回）；-1 = 槽非法/未挂载。
int  vfs64_scope_enter64(int slot, int* out_saved);
void vfs64_scope_leave64(int saved_slot);

// 写 bytes 字节需要占用多少块（数据块 + 需要的间接块：一级 1 块、二级 dind 1 块 + 每个 128 块组 1 个子块）。
// 纯函数（不碰盘），explorer 的"粘贴前估空间"与 vfs64 自己的预检都用它。
uint32_t vfs64_blocks_for_bytes64(uint32_t bytes);

// 当前挂载卷的**真实**单文件上限（v3 = 8388608、v2 = 67584；未挂载 = 0）。
uint32_t vfs64_max_file_bytes64();

// inode 类型（磁盘字段 type）
#define VFS64_TYPE_FREE        0u
#define VFS64_TYPE_FILE        1u
#define VFS64_TYPE_DIR         2u
// ★ v0.7.0（P1 Linux 兼容）：符号链接。目标字符串存在**第一个数据块**里（不补 NUL），
//   inode 的 size 就是目标长度（<= 511）。这样不需要改卷格式版本：type 字段本来就有余量，
//   老内核会把它当未知类型拒绝（配套升级，不假装兼容）。
#define VFS64_TYPE_LINK        3u

// 类型判定（磁盘字段 kind；供 UI 直接显示，判定规则见 vfs64.cpp 的 vfs64_kind_of_data64）
#define VFS64_KIND_NONE        0u   // 未知/未判定
#define VFS64_KIND_FILE        1u   // 普通文件（内容不像已知类型）
#define VFS64_KIND_DIR         2u   // 目录
#define VFS64_KIND_VAP         3u   // VAP64 应用（头 8B = "VAP64\0\0\0"）
#define VFS64_KIND_ELF         4u   // ELF64 程序（头 4B = 7F 'E' 'L' 'F'）
#define VFS64_KIND_TEXT        5u   // 文本（扩展名 .txt/.md/.cfg 或可打印字符启发式）
#define VFS64_KIND_BIN         6u   // 二进制
#define VFS64_KIND_MAX         6u

// ==================== 元数据（vfs64_stat64 / list64 / readdir64 共用）====================
struct Vfs64Info64 {
    uint32_t index;                       // inode 号
    uint32_t type;                        // VFS64_TYPE_*
    uint32_t size;                        // 字节数（目录 = 0）
    uint32_t mtime;                       // 打包时间戳（0 = 未知；v2 卷恒为 0）
    uint32_t parent;                      // 父目录 inode 号
    uint32_t nlink;                       // 链接数（v2 卷恒报 1）
    uint32_t kind;                        // VFS64_KIND_*
    uint32_t uid;                         // ★ P4：属主 uid（v2/v3 旧卷恒 0 = root）
    uint32_t gid;                         // ★ P4：属主 gid（v2/v3 旧卷恒 0 = root）
    uint32_t mode;                        // ★ P4：模式（类型位 + 0777；旧卷按默认值给出）
    char     name[VFS64_NAME_MAX + 1];    // NUL 结尾（根目录 = ""）
    uint32_t name_len;
};

// 目录项（遍历用；不带 parent/nlink —— 省栈省拷贝）
struct Vfs64Dirent64 {
    char     name[VFS64_NAME_MAX + 1];
    uint32_t index;
    uint32_t type;
    uint32_t size;
    uint32_t mtime;
    uint32_t kind;
    uint32_t uid;                         // ★ P4（与 Vfs64Info64 同一口径）
    uint32_t gid;
    uint32_t mode;
};

// 解包后的时间（供 UI 显示；year 是真实年份，例如 2025）
struct Vfs64Time64 {
    uint16_t year;
    uint8_t  month, day, hour, minute, second;
};

// 卷信息（只读探测 / 盘符层用）
struct Vfs64VolInfo64 {
    uint32_t version;        // 2 / 3 / 4
    uint32_t blocks;         // 总块数（= 分区扇区数）
    uint32_t inodes;         // inode 总数
    uint32_t inode_bytes;    // 单个 inode 字节数（v2 = 64、v3/v4 = 128）
    uint32_t bitmap_start;
    uint32_t bitmap_blocks;
    uint32_t data_start;
    uint32_t data_blocks;
    uint32_t free_blocks;    // 数据区空闲块数
};

// ==================== 时间戳 / 类型判定（纯函数，UI 与工具都能直接用）====================
// 打包/解包 mtime（编码见文件头）；参数越界时返回 0（= 未知）。
uint32_t vfs64_pack_time64(int year, int month, int day, int hour, int minute, int second);
void     vfs64_unpack_time64(uint32_t packed, Vfs64Time64* out);
// 读 RTC 打包成 u32；RTC 值不合法（月 0/13、日 0…）时回退到固定值并打一次打点，**绝不返回 0**。
uint32_t vfs64_now64();
// 打包值 -> 字符串：ymd 至少 11 B（"YYYY-MM-DD"）、hms 至少 9 B（"HH:MM:SS"）；0 -> "0000-00-00"/"00:00:00"
void     vfs64_time_str64(uint32_t packed, char* ymd, int ymd_cap, char* hms, int hms_cap);
// 按内容 + 名字判定类型（写文件时就调用，结果存进 inode 的 kind 字段）
// ★ v0.7.0：符号链接（Linux symlink/readlink 的落地）
int vfs64_symlink64(const char* target, const char* linkpath);      // 0 = 成功
int vfs64_readlink64(const char* path, char* buf, int cap);         // 返回目标长度（不补 NUL）；-1 = 不是链接/失败
uint32_t vfs64_kind_of_data64(const void* data, uint32_t len, const char* name, uint32_t name_len);
// 只按类型 + 名字判定（读 v2 卷/没有内容时用；保守：只认扩展名）
uint32_t vfs64_kind_by_name64(uint32_t type, const char* name, uint32_t name_len);
// kind -> 稳定小写字符串（"dir"/"file"/"vap"/"elf"/"text"/"bin"/"unknown"）
const char* vfs64_kind_str64(uint32_t kind);

// ==================== 卷生命周期 ====================
// 格式化：写超级块 + 空闲块位图 + 清零 inode 区 + 根目录 inode（**v4**：root/root、目录 0755）。
// 成功返回 0（并且卷已挂载），失败返回 -1（已打印原因）。start_lba = 分区起始绝对 LBA；
// total_sectors = 分区扇区数。
// 打点：[VFS64] format ok blocks=<n> version=5 inode=<128> root=<绝对 LBA>（v0.9.28 起产出 v5）
int  vfs64_format(int drive, uint32_t start_lba, uint32_t total_sectors);

// 挂载：读扇区 0，校验 magic / CRC32 / 版本（2 / 3 / 4）/ 几何自洽（位图与 inode 区必须严丝合缝地接在数据区前）。
// 成功打印 "[VFS64] mount ok blocks=<n> inodes=<n> free=<n> version=<v> inode=<n>B"，失败打印 reason=<...>。
// v2/v3 旧卷（没有权限字段）：额外打一行 [PERM64] legacy ...，权限拦截对该卷关闭。
int  vfs64_mount(int drive, uint32_t start_lba);

// 只读探测：读 (drive, start_lba) 的超级块并校验（含几何重算与空闲块统计），把几何填进 *out。
// **不改任何挂载状态**（drive64 枚举所有盘时用）。返回 0 = 是合法 VimtuFS2 卷；-1 = 不是/读不到。
int  vfs64_probe_volume64(int drive, uint32_t start_lba, Vfs64VolInfo64* out);

// 当前挂载卷的身份（drive + 起始 LBA）；未挂载返回 -1。out 参数都可传 nullptr。
int  vfs64_mounted_volume64(int* drive, uint32_t* start_lba, Vfs64VolInfo64* out);

// ==================== ★ 多卷（卷槽表 + 按盘符/槽切换）====================
// 模型（为什么这样设计见 vfs64.cpp 的"多卷"一节）：
//   * 卷槽表 g_vol[0..VFS64_SLOT_MAX-1]：每个槽独立保存一份卷几何（drive/起始 LBA/位图/inode/数据区/布局）。
//   * g_cur_slot = **当前卷**：所有旧 API（vfs64_stat64/read64/write64/ls/opendir…）都作用于当前卷 —— 
//     fd64/终端/explorer 不必改调用点（"当前卷"就是用户在文件管理器里点进去的那块盘）。
//   * 系统组件（store64/config64/update64/app64/elf64/proc64/sysstate64/img64）**必须**用
//     vfs64_*_on64(vfs64_system_slot64(), ...)：写盘只在这一次调用期间临时切到系统卷槽，
//     调用返回前原样切回（不可重入计数 + LIFO 恢复）—— 用户在浏览 D: 时 3 秒自动落盘也不会写到 D:。
//     ★ P4：这一族 **同时把调用方身份临时置成 root**（"固定写系统卷的系统组件不被自己的权限检查卡住"，
//     与规格明文一致）；用户侧的当前卷操作走**非 on64** 入口（身份照实）—— fs64 对"当前卷"就转非 on64，
//     跨卷时才用 on64（它等价于内核上下文）。
//   * inode 扇区缓存按 (slot, drive, lba) 三元组键控（见 vfs64.cpp），切卷绝不会读到上一个卷的字节。

// 挂系统卷：挂进 **0 号槽**并激活它，同时把它记成"系统卷槽"（store64 等固定写卷的依据）。返回 0/-1。
int  vfs64_mount_system64(int drive, uint32_t start_lba);

// 把一个卷挂进指定槽（**不改变**当前卷）。失败时该槽保持调用前的状态。返回 0/-1。
// 打点：[VFS64] mount slot=<n> ok blocks=.. / mount slot=<n> FAILED reason=<..>
int  vfs64_mount_slot64(int slot, int drive, uint32_t start_lba);

// 激活某个槽（= 把"当前卷"切到这个槽）。0 = 成功；-1 = 槽号非法/该槽没挂载。
// 打点：[VFS64] activate slot=<n> drive=<d> start=<lba> blocks=<n> version=<v>
int  vfs64_activate_slot64(int slot);

// 当前卷槽号；没有挂载任何卷时返回 -1。
int  vfs64_current_slot64();

// 系统卷槽号（C:；固定写卷用）。从未挂载/格式化过系统卷时返回 -1。
int  vfs64_system_slot64();

// 槽占用查询：1 = 该槽已挂载一个卷；0 = 空槽/槽号非法。
int  vfs64_slot_used64(int slot);

// 找一个**空槽**（不挂载、不激活）；-1 = 卷表满（调用方必须如实拒绝，不能偷偷覆盖已有卷）。
int  vfs64_slot_alloc64();

// (drive, start_lba) 那个卷在哪个槽；-1 = 没挂载过。drive64 靠它做"重扫幂等"。
int  vfs64_slot_find64(int drive, uint32_t start_lba);

// 槽的卷信息（几何 + 剩余块数，**只读**，不切换当前卷、不碰挂载状态）。
// drive/start_lba 可传 nullptr。0 = 该槽有卷；-1 = 空槽/槽号非法。
// 串口打印卷槽表（终端 `vol` 与自动验收用，每槽一行：used/drive/start/blocks/version/free）。
void vfs64_slots_dump64();

int  vfs64_slot_info64(int slot, int* drive, uint32_t* start_lba, Vfs64VolInfo64* out);

// ---- 按槽操作（显式卷号；语义与同名旧 API 逐字一致，只是"当前卷"在调用期间临时换成 slot）----
// 这些是**系统组件固定写系统卷**的入口：调用返回前一定把当前卷切回去（见 .cpp 的守卫实现）；
// 期间调用方身份 = root（见上）。返回值与同名 API 一致，权限不足时是 -EACCES(-13)。
int  vfs64_stat_on64(int slot, const char* path, uint32_t* type, uint32_t* size);
int  vfs64_read_on64(int slot, const char* path, void* buf, int max);
int  vfs64_write_on64(int slot, const char* path, const void* buf, int len);
int  vfs64_mkdir_on64(int slot, const char* path);
// ★ v0.7.8：逐级建目录（把 path 的**父路径**全部建出来；已存在当成功）。
//   空卷/夹具卷上装自带 blob 时用：kPathAlias 映射后的父链（如 /usr/share/demo）可能还没建过。
int  vfs64_mkdirs_on64(int slot, const char* path);
int  vfs64_create_on64(int slot, const char* path);
int  vfs64_unlink_on64(int slot, const char* path);
int  vfs64_rmdir_on64(int slot, const char* path);
int  vfs64_ls_on64(int slot, const char* path, char names[][VFS64_LS_NAME_BUF], int max, uint32_t* sizes);
int  vfs64_stat64_on64(int slot, const char* path, Vfs64Info64* out);
int  vfs64_list64_on64(int slot, const char* path, Vfs64Dirent64* out, int max, uint32_t* cursor);
int  vfs64_tree_dump64_on64(int slot, const char* path, int max_entries, int max_depth);
int  vfs64_rename_on64(int slot, const char* old_path, const char* new_name);
int  vfs64_free_on64(int slot, uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks);
// ★ 本批：inode 统计（**只读**，不分配、不改任何状态；statfs(137) 的 f_files/f_ffree 用）。
//   *files = 超级块里的 inode 总槽数（0 号根目录算一个）；*ffree = 空槽数
//   （判定与 alloc_inode 同一口径：VFS_I_TYPE == VFS64_TYPE_FREE）。
//   代价 = 线性读一遍 inode 表（与 ls 的建缓存那次同款；inode 扇区有缓存）。
//   返回 0 = 已填；-1 = 未挂载/槽空/inode 读失败。两个指针可传 nullptr。
int  vfs64_inode_stats64(uint32_t* files, uint32_t* ffree);
int  vfs64_inode_stats_on64(int slot, uint32_t* files, uint32_t* ffree);

// ==================== v3/v4 新 API（多级路径）====================
// 查属性（含 type/size/mtime/parent/nlink/kind/名字/**uid/gid/mode**）。返回 0 = 找到；
// -1 = 不存在/非法/未挂载；-EACCES = 路径上某一级目录没有 x（进不去）。
int  vfs64_stat64(const char* path, Vfs64Info64* out);

// 列目录（**路径版 + 游标分页**）：从 *cursor 开始最多读 max 条进 out[]，并把 *cursor 推进到下一个待读位置。
// 返回填充条数（0 = 枚举结束）；-1/-EACCES = 路径非法/缺 x/缺 r（v4 卷）/未挂载。cursor 可传 nullptr。
// 不排序（按 inode 号顺序 = 创建顺序），条目多时调用方自己分页，别一次要一大片。
int  vfs64_list64(const char* path, Vfs64Dirent64* out, int max, uint32_t* cursor);

// 目录游标（opendir/readdir/closedir；句柄是内部静态表下标 0..VFS64_DIRSTREAM_MAX-1）。
// readdir 每次只扫一个 inode（游标推进），所以长列表不会被一次性拷进大缓冲。
int  vfs64_opendir64(const char* path, int* out_handle);
int  vfs64_readdir64(int handle, Vfs64Dirent64* out);      // 1 = 一条；0 = 枚举结束；-1 = 错
int  vfs64_closedir64(int handle);

// 建目录（**多级**：父目录必须已存在，否则 -1 + 打点）
int  vfs64_mkdir64(const char* path);
int  vfs64_mkdirs64(const char* path);            // 当前卷：逐级建 path 的父目录（幂等）
uint32_t vfs64_ino_fill_count64(void);            // ★ v0.7.9 诊断：inode 窗口累计重填次数

// 建空文件（父目录必须存在；已存在且是文件 = 返回 0 幂等；是目录 = -1）
int  vfs64_create64(const char* path);

// 写文件（不存在则创建，存在则**整体覆盖**）：父目录必须存在。语义不变
// （先分配新块 + 写完数据 + 提交新 inode，最后才释放旧块 —— 中途失败只泄漏块，绝不指向已释放的块）。
// 顺带写入 mtime 与 kind（kind 只看**首个数据块**的内容 + 名字）。返回写入字节数或 -1。
// ★ 批次 M：内部走"流式建链"（vfs64_write_stream64），可以跨一级/二级间接块，上限 8 MiB。
//   **调用方必须自己提供 len 字节的缓冲** —— 大文件请改用分块写（vfs64_write_at64）或流式写。
int  vfs64_write64(const char* path, const void* buf, int len);

// 读文件：最多把 max 字节拷进 buf，返回实际读到的字节数；不存在/是目录/越界返回 -1。
// ★ 批次 M：支持跨一级/二级间接块的大文件；一次调用最多读调用方缓冲能装下的字节数（内核不做内部分包
//   缓冲，缓冲区由调用方给）。大文件建议按 VFS64_READ_CHUNK_BYTES 分块（见 vfs64_read_at64）。
int  vfs64_read64(const char* path, void* buf, int max);

// ==================== ★ 批次 M：大文件读写（二级间接块；缓冲区一律由调用方给）====================
// 三件事（为什么要新增：旧 API 是"整文件一把梭"，8 MiB 的文件不可能让调用方准备 8 MiB 缓冲）：
//   1) vfs64_read_at64    —— **按偏移分块读**：只读 [off, off+len)（跨直接/一级/二级间接块都对）；
//   2) vfs64_write_at64   —— **部分写 / 追加**（不存在则创建）：保留原有字节，缺块按需分配，
//        off > 当前 size 时中间空洞**补零**（与 fd64"seek 过末尾再写"的既有语义一致）；
//        **空间预检**：新块（数据块 + 需要的间接块 + 1 块余量）超过空闲块时**先失败**，
//        不会写一半（打点 [VFS64] write_at64: no space (pre-flight)）；
//   3) vfs64_write_stream64 —— **整体重写**（不存在则创建、len = 新长度、旧块提交后释放），
//        数据由回调 src(ctx, off, dst, want) 提供（want ≤ 512，必须写满 want 字节）；
//        这是 vfs64_write64 的底层实现，也给"生成式写大文件"（终端 bigtest）用。
// 上限：**8 MiB（vfs64_max_file_bytes64()，v2 卷仍 67584）**；超上限一律先返回 -1 + 打点，**不产生半截文件**。
// 空洞语义（如实写明）：**不做稀疏文件** —— write_at 把空洞按 0 写实；read 遇到未映射块 = 损坏 -> -1。
// 分块粒度：src 回调每次 ≤ VFS64_BLOCK_BYTES（512 B）；read/write 一次调用建议 ≤ 64 KiB（再大也支持，
//   只是调用方的缓冲要装得下）。返回值：0 = 成功（read 的 *out_got 是实际读到的字节数）。
typedef int (*Vfs64Src64)(void* ctx, uint32_t off, void* dst, uint32_t want);
int vfs64_read_at64(const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got);
int vfs64_write_at64(const char* path, uint32_t off, const void* buf, uint32_t len);

// ★ v0.5.7：路径 -> inode 查找缓存（**显式区间**，区间外零影响）。
//   begin 之后，同一路径的 vfs64_read_at64/vfs64_read64 复用第一次解析出的 inode；
//   end 之后立刻回到"每次都重新解析"的旧行为。给 ELF 装载这类"同一文件连读多块"的场景用。
//   为什么不做全局缓存：那样必须让写/删/建目录/挂载全部同步失效，漏一处就是读到旧 inode
//   （size/块链错 = 数据损坏）。显式区间把这类风险挡在门外。
void     vfs64_lookup_cache_begin64();
void     vfs64_lookup_cache_end64();
uint32_t vfs64_lookup_cache_hits64();
int vfs64_write_stream64(const char* path, uint32_t len, Vfs64Src64 src, void* ctx);
// 按槽变体（fs64 / 系统组件固定卷用；语义逐字与上面三个一致）
int vfs64_read_at_on64(int slot, const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got);
int vfs64_write_at_on64(int slot, const char* path, uint32_t off, const void* buf, uint32_t len);
int vfs64_write_stream_on64(int slot, const char* path, uint32_t len, Vfs64Src64 src, void* ctx);

// ★ 本批：截断 / 改变文件大小（POSIX truncate(2) 语义；**不创建文件** —— 不存在返回 -1）。
//   len < size：释放覆盖不到的块（直接 / 一级间接 / 二级间接三层都要回收，位图不能泄漏），size 改为 len；
//   len > size：把 [size, len) **补零**（本文件系统没有稀疏文件，与 write_at 的"空洞补零"一致），
//               size 改为 len；空间不足时**先失败**（[VFS64] truncate: no space (pre-flight)），
//               返回前盘上的 size 与块链保持调用前的样子（本次新分配的块全部回滚）；
//   len == size：什么都不做，返回 0（幂等）。
// 返回 0 = 成功（成功后 mtime = 现在、inode CRC 重算落盘）；
//      -1 = 未挂载 / 不存在 / 非普通文件 / 超过单文件上限 / 空间不足 / 写盘失败；
//      -VFS64_EISDIR(-21) = path 是目录；-VFS64_EACCES(-13) = 文件不可写（要 w）或路径某一级目录缺 x。
// 打点：[VFS64] truncate ok path=<p> size=<n> from=<old> / [VFS64] truncate: <why>
int vfs64_truncate64(const char* path, uint32_t len);
int vfs64_truncate_on64(int slot, const char* path, uint32_t len);   // 按槽变体（fs64 固定卷用）

// 删除**普通文件**（目录一律拒绝并打点：用 vfs64_rmdir64）。
// ★ 批次 M：**回收全部间接块**（一级 + 二级 + 二级的 128 个子块 + 所有数据块）—— 写-删循环不泄漏块。
int  vfs64_unlink64(const char* path);

// 删除**空目录**（非空/根目录/不存在一律 -1 + 打点；成功后父目录 nlink-1）。
int  vfs64_rmdir64(const char* path);

// ★ 批次 J：同目录改名（**不移动位置**，没有"跨目录移动"）。old_path 必须存在且不是根目录；
// new_name 是**单个名字段**（不含 '/'，长度/字符规则与建目录一致），只改 inode 的 name + mtime + CRC。
// 同名（old 的最后一段 == new_name）幂等返回 0；同目录已有同名项 -> -1 + 打点（不覆盖）。
// 返回 0 = 成功；-1 = 未挂载/路径不存在/是根目录/名字非法或超长/重名/写盘失败。
// 打点：[VFS64] rename ok idx=<n> old=<a> new=<b> / rename64: <why>
int  vfs64_rename64(const char* old_path, const char* new_name);
 
 // ★ A4-4b：**跨目录**改名/移动（rename(82) 的 times != NULL… 即 new 路径与 old 不在同一父目录）。
 // old_path 必须存在且不是根目录；new_path 的最后一段是目标父目录里的新名字（目标**必须不存在**）。
 // 最小实现 = 改 inode 的 parent + name + mtime + CRC（一次落盘，没有"两边都看不到"的窗口），
 // 目录移动额外维护两个父目录的 nlink（子目录计数）并拒绝移进自己的子树。
 // 返回 0 = 成功；-1 = 未挂载/源不存在/目标父目录不是目录/目标已存在/名字非法/移进自己子树/写盘失败；
 // -EACCES = 权限不足（源父目录与目标父目录都要 w+x）。打点：[VFS64] rename_to ok idx=<n> old=<a> new=<b>。
 int  vfs64_rename_to64(const char* old_path, const char* new_path);

// ★ v0.11.7：**变更世代号**（纯内存递增；每次写类操作 +1，读操作一个字节都不动）。
//   用途：外壳要"实时刷新"某个真实目录（桌面 = <home>/Desktop）时，只比较这一个数字，
//   变了才去重列目录 —— 于是帧内零 I/O 轮询、又能在终端 `touch` 之后立刻看到图标。
//   为什么不做成"每帧 stat 目录 mtime"：帧内 I/O 会与 ring3 写者抢 VFS 大锁，
//   ATA 一旦回退轮询，单次读可达 1 秒（v0.11.1 的 /etc/apps.json 帧内轮询就是这么把输入打死的）。
uint32_t vfs64_mut_gen64();
 
 // ★ A4-4b：**显式设置 mtime**（utime(132) 的 times != NULL 路径）。packed_time = vfs64_pack_time64()
 // 的打包格式（必须非 0）。只要文件本身可写（w；root 恒通过），父目录要可遍历（x）。
 // 返回 0 = 成功；-1 = 未挂载/路径不存在/旧卷（v2）没有 mtime 字段/写盘失败；-EACCES = 权限不足。
 // 打点：[VFS64] utime ok idx=<n> path=<p> mtime=0x<hex>。
 int  vfs64_set_mtime64(const char* path, uint32_t packed_time);

// ★ 批次 J：写前空间查询（当前卷数据区）。*free_bytes = 空闲块数 × 512（"还能写多少字节"的**上限**，
// 因为还要扣间接块；调用方按自己需要的块数（含间接块）留 1 块的余量更稳）。
// 任何指针都可传 nullptr。返回 0 = 成功；-1 = 未挂载/位图读失败。
int  vfs64_free64(uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks);
// 目录树串口打印（有界）：从 path 开始（递归 ≤ max_depth 层、全树 ≤ max_entries 条），每行
//   [VFS64] tree <完整路径> type=<dir|file> size=<n> mtime=0x<hex> ymd=<YYYY-MM-DD> hms=<HH:MM:SS> kind=<str> idx=<inode> uid=<n> gid=<n> mode=0<ooo>
//   （★ P4 在行尾追加 uid/gid/mode；既有断言用的是行首字段的前缀匹配，不受影响）
// 返回打印的条目数；越界/不存在返回 -1（并打点）。供启动自检与自动验收 grep。
int  vfs64_tree_dump64(const char* path, int max_entries, int max_depth);

// ==================== 兼容 API（旧单层调用方一行都不用改：内部转调新实现）====================
// 列举目录：names 是调用方给的 [][32] 二维数组（最多填 max 条，名字 NUL 结尾，**超过 31 B 截断**），
// sizes[i] 是该条目字节数（目录为 0）。返回实际填充条数，路径非法/非目录返回 -1。
int  vfs64_ls(const char* path, char names[][VFS64_LS_NAME_BUF], int max, uint32_t* sizes);
int  vfs64_read(const char* path, void* buf, int max);      // = vfs64_read64
int  vfs64_write(const char* path, const void* buf, int len); // = vfs64_write64
int  vfs64_unlink(const char* path);                        // = vfs64_unlink64（目录拒绝）
int  vfs64_mkdir(const char* path);                         // = vfs64_mkdir64（现在支持多级）
// 查属性：*type 取 VFS64_TYPE_FILE / VFS64_TYPE_DIR，*size 取字节数（目录为 0）。两个指针都可传 nullptr。
int  vfs64_stat(const char* path, uint32_t* type, uint32_t* size);

// 自检（位掩码，0 = 全过；打印 [VFS64] selftest PASS|FAIL mask=<n>）：
//   bit0(1)    假盘格式化 + 挂载（**v4**）
//   bit1(2)    写 3000B（跨直接+间接块）读回逐字节比对
//   bit2(4)    根目录列举
//   bit3(8)    stat（类型/大小/不存在）
//   bit4(16)   覆盖写 + unlink
//   bit5(32)   边界与损坏拒绝（越界块号 / 坏 magic / 坏 CRC / 非法入参 / 超长名字）
//   bit6(64)   空间耗尽与删除后回收
//   bit7(128)  真盘**只读**探测（绝不在自检里格式化真盘）
//   bit8(256)  **多级目录树**：mkdir /efi、/apps、/apps/demo、父目录不存在被拒、在 /apps/demo 里写文件、
//              遍历 / 与 /apps/demo、stat64 的类型/大小/parent
//   bit9(512)  **路径语义**："." 与 ".."、/../.. = 根、超长段被拒、超深路径被拒、坏路径不崩
//   bit10(1024) **mtime 与类型判定**：写入后 mtime 非 0 且字段在合法范围；.txt -> TEXT、VAP64 头 -> VAP、
//              ELF 头 -> ELF、二进制 -> BIN
//   bit11(2048) **代际/几何 + 重挂载持久化**：超级块版本=4、inode=128B、几何自洽；重新 mount 后子目录文件仍在
//   ★ 批次 M（真实假盘从 32KB 扩大到 2MB，才能真的走二级间接）：
//   bit12(4096) **二级间接块大文件**：写 1.5 MB 模式文件（跨一级+二级间接）-> 分块读回逐块 CRC 一致；
//              断言 inode 的 dind 字段非 0（真的用了二级间接）+ 块数记账 = 数据块 + 子块 + dind + ind
//   bit13(8192) **回收不泄漏**：写大文件 -> 删 -> 再写（2 轮）后空闲块数回到基线；空间不足时
//              **预检直接失败**且不产生半截文件（大小/内容不变）
//   bit14(16384) **上限边界与流式重写**：write_at 到 off = 上限 -> 被拒（不越界、不半截）；
//              write64(上限+1) -> 被拒；write_stream64 整体重写后 CRC 一致；覆盖成 0 字节后块全部回收
//   ★ P4：
//   bit15(32768) **权限**：v4 假卷上 root 建文件/目录 -> uid/gid/mode = 调用方与默认模式；
//              换非 root 凭证：读 0644 文件可以、写被拒（-EACCES）、少 r 读被拒、目录缺 x 进不去、
//              目录写要 w+x、root 绕过、chmod（root/属主）与 chown（仅 root）、umask 影响新文件；
//              v3 旧卷 -> 拦截关闭（[PERM64] legacy 打点）
int  vfs64_selftest64();
// ★ v0.9.28 自检位（bit18..bit21，假盘 2MB v5 卷上真跑，见 .cpp 的 selftest）
//   bit18(262144) **日志**：开启 -> 元数据事务提交后可见 -> 造"崩溃"（已提交但未 checkpoint）
//                 -> 重挂载重放 -> 目标块被改回 -> 日志清空；事务 CRC 被破坏时必须拒放（不猜）
//   bit19(524288) **配额**：uid 限额 8 块 -> 超限写被拒且无半截文件 -> 释放后可写 -> 只有 root 能设
//   bit20(1048576)**ACL**：u:<uid>:r-- -> 该 uid 读可以、写被拒（-EACCES）；别的 uid 按 mode；
//                 getxattr 读回原始 POSIX ACL 字节；去掉 ACL 后退回 mode
//   bit21(2097152)**快照**：拍快照 -> 改文件 -> 快照卷读到旧内容、当前卷是新内容；
//                 快照卷只读（写被拒）；快照表项可见
//   bit22(4194304)**v4 旧卷兼容 + 迁移**：v4 卷照常挂载（无特性）-> 开特性被拒 -> migrate 到 v5
//                 -> 特性可开 -> 数据一个字节没变
// 串口打印当前挂载状态 + 根目录条目（供自动验收 grep）。
void vfs64_dump64();
