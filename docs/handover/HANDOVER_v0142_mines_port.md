# HANDOVER v0.14.2 —— 第二十批收尾：② 小批搬应用（实搬 2/24：calc + mines）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_table_expand.md](HANDOVER_v0142_table_expand.md)（第十九批：扩表批收口）。
> 证据：[M3_MINES_PORT_v0142.md](M3_MINES_PORT_v0142.md)（扫雷搬 ring-3）、[M3_TABLE_EXPAND_v0142.md](M3_TABLE_EXPAND_v0142.md)（扩表）、
> [M3_REPLAY_FIX_v0142.md](M3_REPLAY_FIX_v0142.md) + [M3_B_REVERSE_CONTROL_v0142.md](M3_B_REVERSE_CONTROL_v0142.md)（calc 的两个缺口）。
> 附的 GitHub 首页（停在 `eee9a36`）/ 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`3b431637` = `origin/main`**（git 挡两次后走 API 兜底：tree/commit/main **三处 sha 逐位 MATCH**；本地 tracking 已对齐，`ahead=0`） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）；★ 本交接单本身是收尾时写的、**尚未提交**，下一步随手提交即可 |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（搬入 ring3 → 反向 builtin → 复原 ring3）；`sysdisk.img` **45,615,104 B**、`mines.elf` **31,072 B**、ISO 100,583,424 B |

**② 进行中，实搬 2/24**：

* `calc`（第一刀，第十七批）：`/bin/calc.elf` 16,384 B；**两个缺口都已收口** ——
  A「ring-3 窗口在桌面期没上屏」已修（`new_dark_ink` 113 → 23,479、窗内占比 0.19 % → 99.42 %），
  B「真反向对照」已做（只改注册表一行重建 ⇒ 回内置窗口）。
* `mines`（本批）：`user/apps/mines.c` 470 行 → `/bin/mines.elf` 31,072 B（≤64 KiB 门禁、卷交付、内核零字节）。
  三处接线：`build64.sh` 编译/链接/ELF 自检块 → `tools/fontdemo_pack_win.py --mines` 装卷 → `kernel/app64.cpp` 扫雷那行 exec。

**mines 端到端六判据 + 单变量反向对照 + 出厂镜像复核 均 PASS**：

| 判据 | 实测 |
|---|---|
| M1 ring-3 进程 | `[APPREG64] appload exec=/bin/mines.elf pid=26 load_ms=292` → `[MINE] ver=1 pid=26` |
| M2 内核给落点 | `[WL64] surface create id=1 w=300 h=420 … slot=0 pos=490,190` |
| M3 输入进程序 | 点 (520,297) → `[MINE] click btn=left sx=28 sy=105 col=0 row=0 state=1 opened=48`（首跑）/`opened=1`（复跑） |
| M4 像素上屏 | `new_dark_ink` **7,303**（首跑）/ **11,126**（出厂镜像复跑），门限 300 |
| M5 被点格子真变 | 中心像素 `(174,189,232)` 壁纸 → `(224,224,224)` = `CO_OPEN` |
| M6 Dock 登记 | `[DOCK64] ext-add surf=1 win=10001 title=扫雷` |
| 帧 | `[MINE] frame f=…` 共 113 帧 |
| **反向对照** | 只把 app64 那行改回 `builtin:mines` 重建 ⇒ `[APP] mines opened diff=0`、**无** `[MINE] ver=1`、**无**新 `surface create`、`new_dark_ink=25,139` ⇒ PASS；验完复原重建出厂镜像并复核 PASS |

**回归（出厂镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** · `appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器、没动 `tests/js_m3_test.py`），如实留。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **本批实搬 1 个（mines），不是 2–3 个** —— 带条件 · 下一批。
   顺序偏差（先 mines 而非 notepad）已如实登记：理由是 mines 无字库/无磁盘依赖、端到端可判；
   **差额没写成已收**。
2. **`notepad64` 可搬但本批预算不够** —— 带条件 · 下一批第一件事。
   ≈700 行：`mmap` 文本缓冲（user/lib 堆只有 4 KiB，256 KiB 文本必须走 mmap）+
   UTF-8 caret/视觉行（照 `np_row_step/np_cpl`）+ `wl_text_raster`(34) 画中文 +
   Ctrl+S/N 要按 `Wl64SeatEvent.mods` 重判（内核版收的是折好的 `0x13/0x0E`）。
3. **`taskmgr64` 结论是「需前置」，不是已搬、也不是不搬** —— 带条件 · 下一批先裁决。
   ring-3 侧 `/proc` 合成层只认 11 个固定名字（`version`、`self/status|cmdline|exe`、`mounts`、
   `self/mounts`、`vimtu/features|journal|snapshots|quota|drivers`），**无 `/proc/<pid>`、无 `cpuinfo`**，
   且单文件 `LX64_PROC_MAX = 512 B` 硬上限。
   前置 = **4 组只读** `vimtu/tasks|proc<i>|meminfo|sysinfo` + **裁决「结束内核任务」出口**
   （进程可走既有 `kill(62)`；`task_kill64` 在 ring-3 无出口 ⇒ 要么放弃该列、要么新增专用调用）。
4. **扩表批已收口，但新表位如实报** —— 不重叠常驻窗口 **6**、surface 表 **12**、SHM 对象 **16**；
   每槽 VA 4 MiB、映射窗 24 MiB。**第 7 个窗口回落槽 0 是已知上限，别默默吃光。**
5. **给 ③ 的 VA 余量**（第十九批抬过 `USER64_FB_BYTES64`）：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

   ⇒ wl 窗 24 MiB 已用满、到 KPTI 还余 **904 MiB**、**第 7 槽每加 4 MiB**（只抬 `USER64_FB_BYTES64`，
   副作用是 `syscall64.cpp:614` 的 `fb_map` 页上限一起放宽）。**页表只在 ③ 动一次。**
6. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
   moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   **「Dock 图标 / 点了不弹窗」那笔账不拿本批抵扣。**

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，2/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **只搬 `notepad64`**，施工串行、不许多路并行落盘。点名核四处依赖：
   `mmap` 文本缓冲 / UTF-8 caret / `wl_text_raster` 中文 / **Ctrl 按 `mods` 重判**。
   端到端：启动 → 开窗 → 焦点 → 输入 → 像素上屏 → Dock/开始菜单登记，**串口 + 像素**，
   落点从串口读、级联落点仍不重叠（本批 mines 落 `slot=0 pos=490,190`，与 4 窗口实测同一套公式）。
   ★ 单变量反向对照：**只撤 notepad 这一个开关**（`app64.cpp` 那行 exec 改回 `builtin:notepad`）重建，
   实机证明回内置窗口；验完复原重建出厂镜像并复核。
   接线三处缺一不可：`build64.sh` 编译/链接/ELF 自检（≤64 KiB）→ `fontdemo_pack_win.py --notepad` 装卷 →
   `kernel/app64.cpp` 一行 exec。
2. **`taskmgr` 前置本轮只裁决、不实现**。写清「影响面 + 最小接口面」：
   * 影响面：只增**只读**合成文件，不动 VFS 写路径（`lx64_proc_open64()` 现在对 `O_WRONLY/O_TRUNC`
     直接拒绝），不动进程/任务表结构，不动 KPTI/页表；单文件 512 B 上限决定**必须逐槽一个文件**。
   * 最小接口面（4 组，全部 `vimtu/` 前缀、只读）：
     - `vimtu/tasks`：计数与版本，`tasks n=… procs=…`；
     - `vimtu/proc<i>`（i = 0..127，逐槽一行 ≤128 B）：
       `pid ppid state task_id thr cpu‰ ticks sw cr3 pages name`，
       数据源 `proc64_info64` / `task_info64` / `task64_proc_threads64` / `task64_proc_cpu_permille64`；
     - `vimtu/meminfo`：`page_total/page_free/heap_used/heap_total/ram_top/pool_base/pool_end` + 归属条目
       （`mem_owner_name_64` / `mem_owner_bytes_64`）；
     - `vimtu/sysinfo`：`gui64_cpu_busy_pct/gui64_fps/gui64_window_count/ticks64/g_irq_total64/PIT_HZ_64`。
   * 「结束内核任务」出口必须先裁决：放弃该列（只保留进程 `kill(62)`）**或**新增专用调用（如 36 `r3_task_kill(id)`）。
   **不许顺手开 ③，也不许把「需前置」写成「已搬」或「不搬」。** `/proc` 那三条事实（11 个固定名字、
   无 `/proc/<pid>`、512 B）**留痕别删**。
3. 新表位与 VA 余量表原样保留（见 §2 第 4、5 条）；**页表只在 ③ 动一次，本批不碰**。
4. 回归五套不退化、每套后 `qemu=0`；`appstore_icon` 上上批有 **78/79 flake**，
   再红**先带 `--keep` 复跑再判**，别默认 flake、**不许改判据**（本批首跑即 79/79，未触发）。
   **M3 站点判据本轮未跑如实留。**

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 **UEFI 固件页表**下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（当前窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。（本批 mines 无滚轮，与内核版一致，不是遗漏。）

两段各自单独整构建。

---

## 4. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口 / 像素 / PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**，
  覆盖旧版四方对账/三档自评契约。
* 单变量反向对照只能**改这一个应用的注册表行 + 重建**（`mines_line.py ring3|builtin` 这类幂等切换脚本），
  **不退回老镜像**（那会把别的变量一起变掉）。
* ring-3 三条硬约束（新搬应用都要守）：① 缓冲区第 0..24 行是标题栏，内容从 `y=25` 起画；
  ② 颜色用 `0xFFRRGGBB`（`/bin/wm` 把 bit31..24 当 alpha，`0x00` 会被当全透明跳过）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏；改尺寸只能 `wl_surface_resize`(35) 且不得超过已 attach 的 shm。
* 程序产物 **≤64 KiB**（用户装载区 4 GiB..4 GiB+64 KiB 硬门禁，`build64.sh` 里已有断言）。
* **`Edit` 会把 C 字符串里的 `"` 转义坏**（本批又踩到）⇒ 含双引号的块一律"块文件 + `splice.py` 定点替换"，
  落地后 `py -3 -m py_compile` / `clang -fsyntax-only`，再用 `fixbq.py` 扫（**不能全局替换**：仓库本来就有既有的 `\"` 用法）。
* `git push` 被挡时走 Git Data API（blob → tree → commit → PATCH ref，token 只从 `git credential fill` 取）：
  **三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手；推完 `git update-ref refs/remotes/origin/main <sha>`。
