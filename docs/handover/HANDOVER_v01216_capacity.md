# HANDOVER v0.12.16 · capacity（封存单：清债 + 512 MiB 单文件 + 128 进程）

- 日期：2026-11-30
- 文件名按用户指定（`v01216` = 下一版号）；**当前版本串仍是 `0.12.15`**（`build64.sh` 唯一真源，本轮未 bump —— 没有发版就不改版本号）。
- 本单性质：**封存单**。用户已明确"停止多线程代码编写"，先把现场钉死再压缩上下文。
- 关联：`docs/handover/HANDOVER_v01215_realweb.md`（浏览器真实网页测试）、
  `docs/handover/HANDOVER_v01215_debt_vfs6_proc128.md`（本轮实现细节）、
  `docs/审计报告_v0.12.11.md`（第三方 509 条审计，原样存档）

---

## 0. 现场三分钟核对（照这个顺序，不用翻别处）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
git log --oneline -1                # 期望：本单封存提交
git status --short                  # 期望：只剩 D res/wallpapers/5.jpg + Fonts/*.ttf（用户资源改动）
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count   # 期望：0
Get-ChildItem build64\kernel64_os.bin | % Length                        # 期望：3653840
```

产物尺寸（本轮最后一次构建）：
| 产物 | 字节 |
|---|---|
| `build64/kernel64_os.bin` | **3,653,840**（15 MiB 闸门内 23.2%） |
| `vimtu64-64.iso` | **98,260,992** |
| `vimtu64-64.img` | **47,487,488** |
| `build64/sysdisk.img` | **43,292,672**（卷 LBA 32584 起：`VIMTUFS2` / **version 6**） |

---

## 1. 文档债务已清理（14 处，全部按实测值）

审计报告点名的四处硬伤 + 连带数字，全部改完（细节见 `HANDOVER_v01215_debt_vfs6_proc128.md` §1）：

| 项 | 旧值 | 现在的值 | 依据 |
|---|---|---|---|
| 版本串 | `0.12.1` | **`0.12.15`** | `build64.sh`（审计对的是 0.12.11，之后已前进 4 版） |
| 内核映像 | 3,575,808 B | **3,653,840 B** | 产物实测 |
| 验收脚本 | 160 / 151 / 101 | **163 / 154 / 106** | `tests/*.py` 实测计数 |
| 测试代码量 | 78,224 行（非空 70,131） | **79,405 行（非空 71,165）** | 逐文件统计 |
| inode 上限 | README 写 512 | **2048** | `kernel/vfs64.h:198` `VFS64_MAX_INODES` |
| ext4 | README 写"读 + 写" | **只读**（`FS64_KIND_EXT4R`，写入口 `-EROFS`） | 卷类型名 + 审计 §11 |

- 审计报告本身已**原样**存进 `docs/审计报告_v0.12.11.md`（48,563 B，逐字节复制，一个字未改），并挂进 README 文档矩阵与 `HANDOVER.md` 索引。
- 收尾时又自查出一处自己的笔误：上一份交接单/README 里写的 3,649,744 B 是"migrate 修复之前"的那次构建，**已改成最终实测 3,653,840 B**。

---

## 2. VimtuFS2 已升 **v6**：单文件上限 8 MiB → **512 MiB**

### 2.1 盘上格式（唯一改动点）
inode 偏移 **89** 取 4 字节做 `u32 t_ind`（v5 的 `[89,124)` 本来就要求全 0，**没挤占任何既有字节**）：

```
0..3        inode d0..d3                      4 块
4..131      ind   -> 128 个数据块              128 块
132..16515  dind  -> 128 × 128 个数据块        16,384 块
16516..     t_ind -> 128 × 128 × 128 个数据块  2,097,152 块
映射能力 2,113,668 块；对外上限 1,048,576 块 = 512 MiB
```

- 版本号 5 → **6**；`VFS_LAY_V5` 原样保留 → **v3/v4/v5 旧卷照旧挂载**（上限仍是 8 MiB / 67584 B）。
- 上限判定收敛到 `vfs64_max_file_bytes64()`（v6 = 512 MiB / v3-v5 = 8 MiB / v2 = 67584）；
  写入 4 处（`write_at_inode` / `build_chain_stream64` / `write64` / `truncate`）+ inode 校验 1 处全部改走它；
  FD 层新增 `fd_file_max64()`（按卷取上限，未挂载退回编译期常量）——**不改这层，512 MiB 会在系统调用处被挡回 8 MiB**。
- 第四层链补齐了**写镜像 / 读游标 / 回收 / 截断 / 预检块数**：
  `ctx_t1/t2/t3_*`、`free_tind_tree64` / `free_t2_subtree64` / `free_t3_block64`、`shrink_tind64` / `shrink_t2_64`；
  顺序一律"先数据、后指针"，"先断指针、后放块"。
- `g_newblk[]`（写侧回滚表）按"单文件上限 + 1/64 间接块余量" ≈ 4.03 MiB **.bss**（不进 15 MiB 内核映像预算）。
- `vfs64_migrate64()` 同时改**超级块版本号与布局表**（`VFS_LAY_V6`）——只改超级块会被自检 bit22 抓到。

### 2.2 实测
```
[VFS64] format ok blocks=64 version=6 inode=128 root=2 …
[VFS64] mount ok blocks=64 inodes=16 free=58 version=6 inode=128B perm=on
[VFS64] bigfile ok bytes=1572864 blocks=3097 ind=1 dind=1 free_delta=3097 unlink_back_to_base=1 crc=0xA2EC1872
[VFS64] recycle ok rounds=2 free_before=4030 free_after=4030 delta=0
[VFS64] limit ok max=536870912 over_rejected=2 rewrite_shrink=1 truncate_free=1
[VFS64] selftest PASS
[BIG64] write path=/big1.bin bytes=1048576 blocks=2065 rc=0 crc32=0xA3A93CF1
[BIG64] write path=/big8.bin bytes=8388096 blocks=16512 rc=0 crc32=0x674DEF20
```
`tests/bigfile64_test.py`：**62 条断言 62 PASS**（含"旧 8 MiB 墙已消失（limit ok max=536870912）"、
8 MiB 读写 CRC 内核与宿主独立重算一致、二级间接块 16512 块记账、冷启动第二遍复跑）。

### 2.3 ★ 缺口：宿主打包器 `tools/make_shellvol.py` 的多级间接块逻辑还没补全
- 现状：`VFS_VERSION` 已改 **6**（新造的卷是 v6，内核按 512 MiB 上限工作），
  但 `VFS_MAX_FILE_BLOCKS` 仍 **16384（8 MiB）**，且 `_mk_inode` / `write_file` **只建到二级间接（dind）**，
  **没有 `t_ind` 构造**。所以它对 >8 MiB 的文件会**如实拒绝**（`raise ValueError`），不会造出坏链。
- 这意味着：
  * ✅ 系统卷已是 v6 → **在系统里创建 >8 MiB 文件这条路是通的**（`bigtest` 已实测 8 MiB 通过）；
  * ❌ **把 >8 MiB 的文件打进 ISO/系统卷还不行**（造卷器塞不进去）。
- 补法（下一轮第一件事之一，工作量小）：照内核的层级在 `write_file()` 里加第三层（`t_ind -> 128 t2 -> 128 t3 -> 128 数据块`），
  并把 `VFS_MAX_FILE_BLOCKS` 提到 1,048,576；`tests/multivol64_test.py` 的宿主侧解析函数 `vfs3_inode`/`vfs3_inode_raw`
  也要能读 `t_ind`（偏移 89）才能校验。
- 判据：造一个 12 MiB 文件进卷 → 宿主侧沿链读回 CRC 一致 + 内核 `[VFS64] bigfile` 复算一致。

---

## 3. 进程 / 任务表已扩到 **128**

| 位置 | 改动 |
|---|---|
| `kernel/proc64.h:72` | `PROC64_MAX = 128` |
| `kernel/task64.h:36` | `TASK64_MAX = 128`（注释写明必须 == PROC64_MAX） |
| `kernel/proc64.cpp` | 自检硬拦 `>64`/`>16` → "两表必须相等"；新增 `[PROC64] cap proc=128 task=128 fd_tables=136` |
| `kernel/fd64.h` | `FD64_TABLE_MAX = PROC64_MAX + 8u`（=136，派生而非硬写 20） |
| `kernel/usermode64.cpp` | `U64_CTX_MAX = TASK64_MAX`；`in_ring3` 位图 **1×u32 → 4×u32**（128 槽）；越界不再静默归 0 |
| `kernel/task64.cpp:1192` | `Task64 tbl[TASK64_MAX]` 栈上 88 KiB → `static`（否则压穿 32 KiB 内核栈） |
| `kernel/sig64.cpp:495` | 裸 `16` → `PROC64_MAX`（否则 17..128 号进程收不到组信号） |
| `kernel/wl64.cpp` | 焦点表 16 → `PROC64_MAX`，并从 `pid % 16` 改成**按 pid 精确匹配**（pid≥16 本来就互抢焦点） |
| `kernel/taskmgr64.cpp:105` | `TM_MAX_ROWS` 40 → 160（进程行 + 任务行不再截断） |

实测：`[PROC64] cap proc=128 task=128 fd_tables=136`，整机启动到桌面正常（bigfile 夹具全程跑通）。
内存账：`.bss` ≈ **+577 KiB**；另 128 × 32 KiB 内核栈 = **4 MiB 内核堆**（只在真建满 128 任务时才吃满）。

---

## 4. 下一步最高优先级（用户已定，按序不越级）

### ① `clone(CLONE_VM | CLONE_THREAD)` —— 真线程（最硬核）
现状：`clone` 只认 flags=0 或 SIGCHLD(17)，`CLONE_VM|CLONE_THREAD` → `-ENOSYS`；模型是**1 进程 1 任务**。
必须先做的前置（否则写完就崩）：
1. **地址空间与任务解耦**：现在 `Proc64` 同时持有 `pml4_phys/pdpt_phys/brk*/mmap_next` 与用户现场，
   而 `Task64` 只是调度单位。要么"进程持有地址空间 + 任务持有现场"（POSIX 模型），
   要么给线程加"共享地址空间的任务"标记 —— 推荐前者，改 `proc64` 的 `fork/execve/exit` 三处入口。
2. **`exit_group` vs `exit`**：一个线程 `exit(0)` 不能拆掉整个地址空间；最后一个线程退出才释放页表（`p64_build_as64` 的回收路径要按引用计数）。
3. **`tgkill` / 信号投递按线程**：`sig64` 现在按进程表扫（`for i < PROC64_MAX`），线程化后要按 tid 投递并区分"进程级信号"。
4. **`TASK64_STACK_BYTES` 重新算**：128 任务 × 32 KiB = 4 MiB 内核堆，线程化后任务数会成倍上涨。

### ② `futex` 等待队列（线程库的地基）
现状：只有 1 ms **轮询式** WAIT/WAKE（`FUTEX_WAIT`/`WAKE` 语义靠定时重查）。
必须换成真队列，否则 `pthread_mutex` 会退化成自旋：`futex_wait` 挂到内核等待队列 + 按 `(uaddr, 值)` 匹配唤醒，
并处理"值已变 → 立刻返回 EAGAIN"的经典竞态。判据：`[FUTEX] wait ptr=… val=… sleepers=n` 与唤醒计数。

### ③ `fork` 的 COW（写时复制）
现状：整页物理复制（`PROC64_FORK_MAX_PAGES` 上限，512 MB 机器上够 256 页 × 16 进程）。
做法：父页表项清零 RW 位做共享 + 每页引用计数 + 写保护 #PF 时按"引用计数>1 就复制、=1 就恢复 RW"；
`kpti64` 的双 PML4（用户/内核各一份）要同步改两份；`SMAP` 引用计数开窗逻辑可复用。
判据：`[COW] fault va=… refs=n copied=1` + 父/子各写各的之后内容互不干扰 + 页池净增 = 实际被写的页数。

### ④ 其余排队（不清债也会挡路）
- `tools/make_shellvol.py` 的 `t_ind` 构造（§2.3）；
- GUI 侧仍有硬上限：`MAX_WINS=16`、`WL64_MAX_SURFACES64=8`、`FD64_OPEN_MAX=64`（**全局**打开文件对象池，128 进程最紧的一环）、`R3DRV64_MAX=8`；
- 第三方移植（NTFS/exFAT 只读、MuPDF、FFmpeg、QuickJS/Duktape、Rime）—— 用户划为第三优先级，**尚未开工**。

---

## 5. 验证矩阵（本轮）

| 项 | 结果 | 证据 |
|---|---|---|
| README 文档债务 | **PASS 14 处** | 全部换成实测值 |
| 审计报告存档 | **PASS** | `docs/审计报告_v0.12.11.md` 48,563 B 原样 |
| VimtuFS2 v6 格式/挂载 | **PASS** | `format ok … version=6` / `mount ok … version=6` |
| 单文件上限 512 MiB | **PASS** | `[VFS64] limit ok max=536870912` |
| 8 MiB 读写（跨二级间接） | **PASS** | `[BIG64] write /big8.bin bytes=8388096 rc=0`，CRC 内核=宿主 |
| 旧 8 MiB 墙消失 | **PASS** | `bigfile64_test` 对应断言 |
| v4→v6 迁移自洽 | **PASS** | `[VFS64] selftest PASS`（bit22 曾红，已修） |
| 进程/任务表 128 | **PASS（容量）** | `[PROC64] cap proc=128 task=128 fd_tables=136` |
| `bigfile64_test` | **PASS 62/62** | 含冷启动第二遍 |
| `version64_test` | **PASS 8/8** | 0.12.15 三处一致、全程无 PANIC |
| 512 MiB 实写满 | **未验** | IDE 单扇区 ≈13 ms → 约 3 小时；`bigtest` 探针钳在 `min(卷上限,16 MiB)` |
| 多线程 / futex / COW | **未开工** | 用户本轮已叫停，按 §4 排期 |
| 128 进程并发压测 | **未做** | 只证明了容量与启动正常 |

---

## 6. 本轮踩坑（写进交接单省得再踩）

1. **"改常量"≠"解除限制"**：把 `VFS64_MAX_FILE_BLOCKS` 改成 1,048,576 只会让检查放行；
   真写 9 MiB 时 `map_get` 会算出 `child = (i-132)/128 ≥ 128` → 越界写坏相邻全局变量。**必须同时补第四层链**。
2. **`[VFS64] selftest FAIL mask=4194304`**（bit22 = v4 兼容/迁移）：`migrate` 进了超级块版本号却
   把 `g_lay` 还指向 `VFS_LAY_V5`。**版本号与布局表是两个真源，必须同改。**
3. **夹具魔数**：`bigfile64_test` 里写死的 `"limit ok max=8388608"` 会变成假红；
   而且要分清"这条数字来自哪块卷"—— 夹具 C: 是宿主造的 **v3**（8 MiB），`limit ok` 来自内核自检的 **v6 假盘**（512 MiB）。
4. **`terminal64` 的 `bigtest` 用编译期常量算 BIG/MAXB**：上限改按卷之后，不改这里它会去写 512 MiB（QEMU 里等于挂死）。
5. **PowerShell 内联 `py -3 -c` 带引号/换行必挂**（本轮中了四次）→ 一律写 `.py` 文件再跑。
6. **`fd64.cpp` 看不到 `vfs64.h`**：`FD64_FILE_MAX` 是经 `fs64.h` 间接可见的，新加的 `fd_file_max64()`
   必须放在 `#include "fs64.h"` 之后（或显式 `#include "vfs64.h"`）。
