# HANDOVER v0.12.15 批二 · 文档债务清理 + 拆掉 8 MiB 单文件墙 + 进程表 16→128

- 日期：2026-11-30
- 版本串：`0.12.15`（`build64.sh` 唯一真源；本轮**未再 bump**，与浏览器那批同版本）
- 本单性质：按用户"先清债、再拆硬限制"的顺序执行。**第一优先级两项全部落地并实测通过**；
  第二/第三优先级（多线程、COW、移植 NTFS/exFAT/MuPDF/FFmpeg/QuickJS/Rime）**尚未开工**。
- 关联：第三方审计 `docs/审计报告_v0.12.11.md`（原样存档，一个字未改）

---

## 0. 三条经验

1. **"改常量"不等于"解除限制"。** 把 `VFS64_MAX_FILE_BLOCKS` 从 16384 改成 1048576 只会让**检查放行**，
   真正写 9 MiB 时 `map_get` 会按 `(i-132)/128` 算出 child ≥ 128 → 越界写进相邻全局变量。
   解除上限必须同时**补出第四层链**（t_ind）、回收路径、截断路径、预检块数。这是本轮最贵的一课。
2. **超级块说 v6、布局表还说 v5，自检会立刻抓到。** `vfs64_migrate64()` 把版本号写进超级块，
   却仍把 `g_lay` 指向 `VFS_LAY_V5` → `[VFS64] selftest FAIL mask=4194304`（bit22 = v4 兼容/迁移）。
   **两个真源必须一起改**；判据是那一行 mask 的具体位，不是"有没有 FAIL"。
3. **夹具的卷和内核自检的卷不是同一块。** `bigfile64_test` 的 C: 是宿主造的 **v3 卷**（上限 8 MiB），
   而 `[VFS64] limit ok max=` 来自内核启动自检的 **v6 假盘**（512 MiB）。
   把两者的数字混用，会得到"永远对不上"的假红 —— 判据必须写清"这条数字来自哪块卷"。

---

## 1. 第一优先级-1：文档债务（审计报告逐条对账）

| 项 | 旧值（审计指出） | 实测新值 | 依据 |
|---|---|---|---|
| 版本串 | `0.12.1` | **`0.12.15`** | `build64.sh` 唯一真源（审计对的是 0.12.11，之后已前进 4 版） |
| 内核映像 | 3,575,808 B | **3,653,840 B**（23.2% / 15 MiB 闸门） | `build64/kernel64_os.bin` |
| 测试脚本 | 160 个 / 151 `*_test.py` / 101 带门禁 | **163 / 154 / 106** | `tests/*.py` 实测计数 |
| 测试代码量 | 78,224 行（非空 70,131） | **79,405 行（非空 71,165）** | 逐文件统计 |
| inode 上限 | README 写 512 | **2048**（`kernel/vfs64.h:198`） | `VFS64_MAX_INODES` |
| ext4 | README 写"读 + 写" | **只读**（`FS64_KIND_EXT4R`，写入口 `-EROFS`） | 卷类型名 + 审计 §11 |

- 审计报告已原样存进 `docs/审计报告_v0.12.11.md`（48,563 B，逐字节复制），并挂进 README 文档矩阵。
- README 共改 **14 处**（版本/内核大小×3/脚本数×6/inode/ext4/导航），全部是实测值，不是"想要的值"。

---

## 2. 第一优先级-2：8 MiB 单文件墙 → 512 MiB（VimtuFS2 **v6**）

### 2.1 盘上格式变更（唯一改动点）

inode 保留区偏移 **89** 拿 4 字节做 `u32 t_ind`（v5 里 `[89,124)` 本来就要求全 0，所以**没挤占任何既有字节**）：

```
fs 块 0..3        : inode d0..d3                    4 块
fs 块 4..131      : ind   -> 128 个数据块            128 块
fs 块 132..16515  : dind  -> 128 × (128 个数据块)    16384 块
fs 块 16516..     : t_ind -> 128 × 128 × (128 个数据块)  2,097,152 块
映射能力 = 2,113,668 块；对外上限 = 1,048,576 块 = 512 MiB
```

- 版本号 5 → **6**；`VFS_LAY_V5`（含 xattr/snap 字段、`tind_off=0`）原样保留 → **v3/v4/v5 旧卷照旧挂载**，上限仍是 8 MiB / 67584 B。这是刻意的：旧卷没有 `t_ind` 字段，做不到"就地无损"升到 512 MiB，只有新格式化的卷拿到新上限。
- 上限判定收敛到一个函数：`vfs64_max_file_bytes64()`（v6 = 512 MiB / v3-v5 = 8 MiB / v2 = 67584 B），
  写路径四处（`write_at_inode` / `build_chain_stream64` / `write64` / `truncate`）+ inode 校验一处全部改走它。
- FD 层新增 `fd_file_max64()`（按卷取上限，未挂载时退回编译期常量）：不改这一层，v6 的 512 MiB 会在系统调用处被挡回 8 MiB。
- `g_newblk[]`（写侧回滚表）按"单文件上限 + 1/64 间接块余量"开表 ≈ 4.03 MiB **.bss**（不占内核映像 15 MiB 预算）。
- 回收/截断新增三层：`free_tind_tree64` / `free_t2_subtree64` / `free_t3_block64` / `shrink_tind64` / `shrink_t2_64`，
  与既有"先断指针后放块"的顺序一致。

### 2.2 实测（QEMU，`tests/bigfile64_test.py`）

```
[VFS64] format ok blocks=64 version=6 inode=128 root=2 …
[VFS64] mount ok blocks=64 inodes=16 free=58 version=6 inode=128B perm=on
[VFS64] bigfile ok bytes=1572864 blocks=3097 ind=1 dind=1 free_delta=3097 unlink_back_to_base=1 crc=0xA2EC1872
[VFS64] recycle ok rounds=2 free_before=4030 free_after=4030 delta=0
[VFS64] limit ok max=536870912 over_rejected=2 rewrite_shrink=1 truncate_free=1   ← 512 MiB
[VFS64] selftest PASS
[BIG64] write path=/big1.bin bytes=1048576 blocks=2065 rc=0 crc32=0xA3A93CF1
[BIG64] write path=/big8.bin bytes=8388096 blocks=16512 rc=0 crc32=0x674DEF20
```
`bigfile64_test`：**62 条断言 62 PASS**（含"旧 8 MiB 墙已消失（limit ok max=536870912）"、8 MiB 读写 CRC 内核/宿主一致、
二级间接块 16512 块记账、冷启动第二遍复跑）。

### 2.3 诚实边界

- **没有**在实机上写满 512 MiB。IDE PIO 单扇区 ≈13 ms，写 512 MiB ≈ 3 小时；
  内核 `bigtest` 的边界探针因此取 `min(卷上限, 16 MiB)`，日志会打出这次用的是哪个上限。
  "512 MiB 可达"是**结构结论**（映射能力 2,113,668 块 > 1,048,576 块，且 8 MiB 处实测通过）。
- 宿主造卷器 `tools/make_shellvol.py` 只建到**二级间接**（8 MiB），所以它仍拒绝 >8 MiB 的文件（如实拦住，不造坏链）。
  构建出来的系统卷已是 **v6**（`build64/sysdisk.img` LBA 32584：`magic VIMTUFS2 version 6 inodes 2048`），
  所以"在系统里创建 >8 MiB 文件"这条路径是通的；"把 >8 MiB 文件打进镜像"还需要给造卷器补 t_ind 构造。

---

## 3. 第一优先级-3：进程/任务表 16 → 128

| 位置 | 改动 |
|---|---|
| `kernel/proc64.h:72` | `PROC64_MAX = 128` |
| `kernel/task64.h:36` | `TASK64_MAX = 128`（注释写明必须 == PROC64_MAX） |
| `kernel/proc64.cpp` | 自检硬拦 `>64` / `>16` 改成"两表必须相等"；新增一行 `[PROC64] cap proc=128 task=128 fd_tables=136` |
| `kernel/sig64.cpp:495` | 裸 `16` → `PROC64_MAX`（否则 17..128 号进程收不到组信号） |
| `kernel/fd64.h` | `FD64_TABLE_MAX = PROC64_MAX + 8u`（=136，派生而不是硬写 20） |
| `kernel/usermode64.cpp` | `U64_CTX_MAX = TASK64_MAX`；`in_ring3` 位图 1×u32 → **4×u32**（128 槽）；越界不再静默归 0（打日志） |
| `kernel/task64.cpp:1192` | `Task64 tbl[TASK64_MAX]` 栈上 88 KiB → `static`（否则压穿 32 KiB 内核栈） |
| `kernel/wl64.cpp` | 焦点表 16 → `PROC64_MAX`，并改成**按 pid 精确匹配**（原来 `pid % 16`，pid≥16 就互抢焦点） |
| `kernel/taskmgr64.cpp` | `TM_MAX_ROWS` 40 → 160（128 进程 + 128 任务不再截断） |

实测：`[PROC64] cap proc=128 task=128 fd_tables=136`；整机正常启动到桌面（bigfile 夹具全程通过）。
.bss 增量 ≈ +577 KiB（另 128×32 KiB 内核栈 = 4 MiB **内核堆**，只在真建满 128 任务时才吃）。

---

## 4. 验证矩阵

| 项 | 结果 | 证据 |
|---|---|---|
| README 文档债务 | **PASS（14 处）** | 版本/内核大小/脚本数/inode/ext4 全部换成实测值 |
| 审计报告存档 | **PASS** | `docs/审计报告_v0.12.11.md` 48,563 B 原样 |
| VimtuFS2 v6 格式 | **PASS** | `format ok … version=6`、`mount ok … version=6` |
| 单文件上限 512 MiB | **PASS** | `[VFS64] limit ok max=536870912` |
| 8 MiB 读写（跨二级间接） | **PASS** | `bigtest 8mb` 8,388,096 B、CRC 内核=宿主 |
| 旧 8 MiB 墙消失 | **PASS** | `bigfile64_test` 第 "旧 8 MiB 单文件墙已消失" 条 |
| v4→v6 迁移自洽 | **PASS** | `[VFS64] selftest PASS`（bit22 曾红，已修 `g_lay` 与超级块版本不一致） |
| 进程/任务表 128 | **PASS（容量）** | `[PROC64] cap proc=128 task=128 fd_tables=136`；未做 128 并发压测 |
| `bigfile64_test` | **PASS 62/62** | 含冷启动第二遍 |
| `version64_test` | **PASS 8/8** | 0.12.15 三处一致、无 PANIC |
| 512 MiB 实际写满 | **未验** | IDE 单扇区 13 ms → 需 3 小时；探针上限 16 MiB（见 §2.3） |

---

## 5. 下一轮（严格按用户给的优先级，不越级）

1. **第二优先级-1：`clone` 支持 `CLONE_VM|CLONE_THREAD`**（真线程）。前置：`proc64` 的地址空间与任务解耦
   （现在 1 进程 1 任务）、`futex` 从 1 ms 轮询换成等待队列（否则线程库自旋）。
2. **第二优先级-2：fork 的 COW**。前置：页表项只读位 + 写保护 #PF 处理 + 引用计数（内核已有 SMAP 引用计数设施可复用）。
3. **补 `make_shellvol.py` 的 t_ind 构造**（把 >8 MiB 文件打进 ISO 的前提），
   并把 `TASK64_STACK_BYTES`（32 KiB）与 128 并发一起重新算（否则 128 任务吃 4 MiB 内核堆）。
4. GUI 侧上限仍紧：`MAX_WINS=16`、`WL64_MAX_SURFACES64=8`、`FD64_OPEN_MAX=64`（全局打开文件对象池）、
   `R3DRV64_MAX=8` —— 128 进程真跑起来之前必须过一遍。

---

## 6. 踩坑（本轮）

- **`[VFS64] selftest FAIL mask=4194304`**：bit22 = v4 兼容/迁移。根因是 `migrate` 只改了超级块版本号，
  布局表还指向 v5。教训：**版本号与布局表是两个真源，必须同改**。
- **夹具字符串写死旧上限**（`"limit ok max=8388608"`）→ 报"上限边界被拒"假红。判据里出现魔数就要同步。
- **`Terminal64` 的 bigtest 用编译期常量算 BIG/MAXB**：上限变按卷之后，不改这里会去写 512 MiB（QEMU 里等于挂死）。
- **PowerShell 内联 `py -3 -c` 带引号/换行必挂**（本轮又中三次）→ 一律写 `.py` 文件再跑。
