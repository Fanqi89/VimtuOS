# HANDOVER v0.14.2 —— 第二十一批：② 记事本搬 ring-3（3/24）+ taskmgr 前置裁决

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_mines_port.md](HANDOVER_v0142_mines_port.md)（第二十批：扫雷搬 ring-3）。
> 证据：[M3_NOTEPAD_PORT_v0142.md](M3_NOTEPAD_PORT_v0142.md)（记事本搬 ring-3，含 7 判据实测 + 键码实测）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README 都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 代码态 HEAD | **`a451e55a`**（本批代码 + 证据文档；本交接单是**第二个**提交，写在它之后） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（搬入 ring3 → 反向 builtin → 复原 ring3）；`sysdisk.img` **45,643,776 B**、`notepad.elf` **27,904 B**、ISO **100,612,096 B** |

**② 进行中，实搬 3/24**：`calc`（第十七批，16,384 B）、`mines`（第二十批，31,072 B）、
**`notepad`（本批，27,904 B）**。三个都：卷交付、内核零字节、端到端判据 + 单变量反向对照。

**本批端到端 7 判据 + 1 信息项全中**（出厂镜像首跑即 PASS，门限一次没动）：

| 判据 | 实测 |
|---|---|
| N1 ring-3 进程 | `[APPREG64] appload exec=/bin/notepad.elf pid=26 kind=elf rc=0 load_ms=464 layout=1 size=27904` → `[NPAD] ver=1 pid=26 cap=262144 adv=8 lh=20 cpl=75 rows=1` |
| N2 内核给落点 | `[WL64] surface create id=1 w=620 h=420 shm=0 pid=26 px=260400 fmt=0 slot=0 pos=330,190` |
| N3 输入进程序 | 点文本区 `[NPAD] click sx=10 sy=38 pos=0` → `edit key=ins` **38 次**、最后一次 `len=41` |
| N4 像素上屏 | `new_dark_ink` **1313**（门限 300） |
| N5 文本真落墨 | 窗内首两行区域 `max(channel)<200` = **250**（门限 60） |
| N6 Ctrl 组合键 + 写盘 | `[NPAD] key code=0x13 mods=0x2` → `[NPAD] save path=/home/vimtu/Documents/untitled.txt bytes=41 ok=1 reason=none` |
| N7 Dock 登记 | `[DOCK64] ext-add surf=1 win=10001 title=记事本 icon=0` |
| N8（信息项） | 盘上读回 = 敲进去的 `abc\nvimtu\nhello world\nthe quick brown fox`（41 B，逐字节一致） |
| **反向对照** | 只把 app64 记事本那行改回 `builtin:notepad` 重建 ⇒ R1 `[NOTEPAD] new cap=262144`、R2 无 `[NPAD] ver=1`、R3 新 surface **0**、R4 `new_dark_ink=782` ⇒ PASS |
| **复原复核** | 改回 `/bin/notepad.elf` 重建出厂镜像 → `npad_ev.py` 再跑 **PASS**（`new_dark_ink=1311`、save ok=1、盘上 41 B 一致） |

**键码实测（下一批不用再猜）**：`'a'` → `code=0x61 mods=0x0`；Enter → **`0x0A`**（不是 0x0D）；
Ctrl+S → **`code=0x13 mods=0x2`**（内核把 Ctrl+字母折成控制码，**同时**给 mods=CTRL —— 所以程序两条分支都收）。

**回归（出厂镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79**（上批 flake 未重现）· `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器、没动 `tests/js_m3_test.py`），如实留。

---

## 2. 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **本批实搬 1 个（notepad），② 累计 3/24** —— 带条件 · 下一批。
   剩下 21 个还在内核里；「Dock 新程序没图标 / 点了不弹窗」那笔账**本批未抵扣**。
2. **记事本自身两个缺口（如实登记，不是已收）**：
   * **行高固定 20**：ring-3 侧拿不到 `g_em_px`（内核没有暴露它的号），所以
     `NP_LH=20` = 默认 em 16 + 4；**用户在设置里改字号时本程序行高不跟随**（覆盖率盒取 24，字号 ≤24 不切顶）。
     真要跟随，得先加一个只读号（比如 36 号 `font_metrics()` 返回 em/lh），属下一批可选项。
   * **explorer 双击文本文件仍进内核 `notepad64_open64`**（`explorer64.cpp:2722`）：ring-3 版只从开始菜单/Dock 起，
     起的是空文档。前置 = ① 装载器把 argv 递到 ring-3 `main` 的通道（`app_launch_exec_argv64` 已有，
     ring-3 `crt0` 是否把它转成 `argc/argv` **UNVERIFIED**，下一批先核）；② `main(int,char**)` 支持打开路径；
     ③ explorer 分支加一个开关。**这条不许写成已收。**
3. **`taskmgr64`（2752 行）本批只裁决、未实现** —— 裁决结论与影响面见 §2 第 4 条（本节末）。
   `/proc` 那四条事实**留痕别删**：合成层只认 **11 个固定名字**（`version`、`self/status|cmdline|exe`、`mounts`、
   `self/mounts`、`vimtu/features|journal|snapshots|quota|drivers`）、**无 `/proc/<pid>`、无 `cpuinfo`**、
   单文件 **`LX64_PROC_MAX = 512 B`** 上限 ⇒ 必须逐槽一文件。
4. **★ taskmgr 前置裁决（本批交付物，只裁决、不实现）**
   * **影响面**：只增**只读**合成文件（`lx64_proc_open64()` 现在对 `O_WRONLY/O_CREAT/O_TRUNC` 直接回 `-13`
     EACCES）；**不动** VFS 写路径、**不动**进程/任务表结构、**不动** KPTI/页表。
     512 B 单文件上限决定**必须逐槽一个文件**（不能做成一张 tasks 大表）。
     需要改两处：名字匹配（新增 `vimtu/*` 与 `proc<i>` 的**前缀**匹配）+ 4 个渲染函数。
     内核侧预算 ≈ **150–200 行**，无新 syscall、无新全局表（逐槽一行直接读现有全局）。
   * **最小接口面（4 组，全部 `vimtu/` 前缀、只读）**：
     | 文件 | 一行格式（≤128 B/槽） | 数据源 |
     |---|---|---|
     | `vimtu/tasks` | `tasks n=<N> procs=<M> max=128 ver=1` | 进程表计数 |
     | `vimtu/proc<i>`（i=0..127） | `pid ppid st task thr cpu‰ ticks sw cr3 pages name` | `proc64_info64` / `task_info64` / `task64_proc_threads64` / `task64_proc_cpu_permille64` / `page_count_*` |
     | `vimtu/meminfo` | `page_total/free heap_used/total ram_top pool_base/end` + 归属条目 `name=bytes`（逐条一行，超限末行 `trunc=1`） | `mem_owner_name_64` / `mem_owner_bytes_64` / `page_count_*` |
     | `vimtu/sysinfo` | `cpu=%d pct fps=%d wins=%d ticks=%llu irq=%llu pit=%d hz` | `gui64_cpu_busy_pct` / `gui64_fps` / `gui64_window_count` / `ticks64` / `g_irq_total64` / `PIT_HZ_64` |
   * **「结束内核任务」出口裁决 = 放弃该列**。理由：(a) 内核任务没有进程上下文，ring-3 的 `kill(62)` 打不到；
     (b) 新增 36 号 `r3_task_kill(id)` 是**写**语义，要动调度器与返回路径，与"只增只读合成文件"的影响面纪律冲突；
     (c) 用户可感知的诉求（结束卡住的程序）在进程侧已由 `kill(62)` 覆盖。
     ⇒ taskmgr 的"结束"只对**进程行**生效；**内核任务行灰掉并标 `n/a`**。将来真要做，另开一批，不在本批预埋。
   * **下一批第一件事** = 实现这 4 组只读文件（内核 ~180 行）+ 自检 `tests/` 加判据；**然后**才动 taskmgr64。
     **不许顺手开 ③**，也不许把「需前置」写成「已搬」或「不搬」。
5. **新表位如实报（本批未动）**：不重叠常驻窗口 **6**（第 7 个回落槽 0 = **已知上限**）、surface **12**、SHM **16**；
   每槽 VA 4 MiB、映射窗 24 MiB。本批记事本 620×420 落 `slot=0 pos=330,190`（大窗口走"居中 + 按槽斜向铺开"那条路）。
6. **给 ③ 的 VA 余量（本批未动，原样保留）**：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

   ⇒ **页表只在 ③ 动一次，本批不碰。**
7. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
   moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，3/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **先实现 taskmgr 的 4 组只读前置**（§2 第 4 条的接口面，内核 ~180 行）：
   `vimtu/tasks` / `vimtu/proc<i>`（逐槽一行 ≤128 B）/ `vimtu/meminfo` / `vimtu/sysinfo`。
   验收：`cat` 这 4 个文件都读得出来、每个 ≤512 B、名字表里既有 11 个一个不坏（回归 `version64`/`store_min` 覆盖）。
   **「结束内核任务」列按裁决放弃**，不许偷偷加写接口。
2. **再搬 `taskmgr64` → `/bin/taskmgr.elf`**（2752 行，本轮不实现，仅登记前置）：
   三处接线照 calc/mines/notepad 那套；端到端要 启动 → 开窗 → 落点不重叠（串口读 pos）→
   文本/数字像素 → Dock 登记；**单变量反向对照只撤 taskmgr 这一个开关**重建，验完复原重建出厂镜像并复核。
   产物 **≤64 KiB**（超了就得先走 `⑨ blob 外置` 那条，不许硬塞）。
3. **可选小口（不占主线）**：explorer 双击文本 → ring-3 记事本（前置见 §2 第 2 条）；
   以及给内核加只读 `font_metrics()` 让 ring-3 行高跟随字号。两条都要**先取证、再改判据**。
4. **回归五套不退化、每套后 `qemu=0`**；`appstore_icon` 有过 78/79 flake，再红**先带 `--keep` 复跑再判**，
   别默认 flake、**不许改判据**。**M3 站点判据本轮未跑如实留。**

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 **UEFI 固件页表**下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（当前窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

---

## 4. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
  「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**大任务，不混进来。
* **禁止编造串口 / 像素 / PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* 单变量反向对照只能**改这一个应用的注册表行 + 重建**（`notepad_line.py ring3|builtin` 这类幂等切换脚本），
  **不退回老镜像**（那会把别的变量一起变掉）。
* ring-3 三条硬约束（新搬应用都要守）：① 缓冲区第 0..24 行是标题栏，内容从 `y=25` 起画；
  ② 颜色用 `0xFFRRGGBB`（`/bin/wm` 把 bit31..24 当 alpha，`0x00` 会被当全透明跳过）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏；改尺寸只能 `wl_surface_resize`(35) 且不得超过已 attach 的 shm。
* 程序产物 **≤64 KiB**（用户装载区 4 GiB..4 GiB+64 KiB 硬门禁，`build64.sh` 里已有断言）。
* **本批新踩的两个坑（别重踩）**：
  1. `Edit` 的 `PUT` 行号会漂（本批三次替换错行：把 `np_wheel` 的 `g_follow=0`、`np_key` 的 msg 分支、
     tab 分支的 `return` 换掉）⇒ 结构性改动**先 Read 目标区**，每次 PUT 后立刻 `grep` 复核落地行。
  2. **`kernel/app64.cpp` 是 CRLF，而 `.gitattributes` 是 `eol=lf` + `core.autocrlf=true`**：
     直接 `git add` 会按仓库口径规范化成 LF（**diff 只 1 行，正确**）；
     而 `git hash-object --no-filters` + `update-index --cacheinfo` 会**保留 CRLF** ⇒ 全文件 2618 行 diff（**错**）。
     ⇒ **就用普通 `git add`**，看到 `warning: CRLF will be replaced by LF` 是对的、别去"修"。
  3. 在 PowerShell 里 **不要**给 bash 脚本套管道：`bash.exe run_build.sh 2>&1 | tail -3` 会被 PowerShell 抢去解释
     （本批第一次构建因此没跑起来，白等）。构建日志一律由脚本自己写文件。
* `git push` 被挡时走 Git Data API（blob → tree → commit → PATCH ref，token 只从 `git credential fill` 取）：
  **三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手；推完 `git update-ref refs/remotes/origin/main <sha>`。
