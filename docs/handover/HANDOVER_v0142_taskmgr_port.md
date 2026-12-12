# HANDOVER v0.14.2 —— 第二十二批：② 任务管理器搬 ring-3（4/24）+ /proc 4 组只读前置

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_notepad_port.md](HANDOVER_v0142_notepad_port.md)（第二十一批：记事本搬 ring-3）。
> 证据：[M3_TASKMGR_PORT_v0142.md](M3_TASKMGR_PORT_v0142.md)（15/15 + 反向 9/9 + 三个坑）、
> 前置设计：[TASKMGR_PROC_FILES_v0142.md](TASKMGR_PROC_FILES_v0142.md)（4 组文件的字段契约与数据源）。
> 附的 GitHub 首页 / 旧 Release 页都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 代码态 HEAD | 本批两个提交（代码+证据 → 本交接单）；`git log -1` 为准 |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（搬入 ring3 → 反向 builtin → 复原 ring3；其中**第一次**因漏链接红在 `ld.lld: undefined symbol` 后修好）；`sysdisk.img` **45,667,840 B**、`taskmgr.elf` **23,424 B**、ISO **100,636,672 B**、`kernel64_os.bin` **3,795,472 B** |

**② 进行中，实搬 4/24**：`calc`（17 批，16,384 B）、`mines`（20 批，31,072 B）、`notepad`（21 批，27,904 B）、
**`taskmgr`（本批，23,424 B）**。四个都：卷交付、内核零字节、端到端判据 + 单变量反向对照。

**本批两刀**：
1. **/proc 4 组只读合成文件**（`vimtu/tasks` · `vimtu/proc<i>` 逐槽一文件 · `vimtu/meminfo` · `vimtu/sysinfo`）——
   渲染器在新文件 `kernel/vimtufiles64.cpp`（326 行），**只读、无分配、无日志、零副作用**；
   实测字节 32 / ≤128 / 301 / 55，全在单文件 512 B 上限内。
2. **`/bin/taskmgr.elf`**（`user/apps/taskmgr.c`，489 行）——640×420，每秒重读 4 组 /proc 后重绘；
   文字走 34 号 `wl_text_raster`。

**端到端 15/15 PASS**（`tests/taskmgr_ev.py --expect ring3`，出厂镜像首跑即中，门限一次没动）：

| 判据 | 实测 |
|---|---|
| T1 ring-3 进程 | `[APPREG64] appload exec=/bin/taskmgr.elf pid=26 kind=elf rc=0 load_ms=336 layout=1 size=23424` → `[TMGR] ver=1 pid=26 w=640 h=420` |
| T2 内核给落点 | `[WL64] surface create id=1 w=640 h=420 shm=0 pid=26 px=268800 fmt=0 slot=0 pos=320,190` |
| T3a 三组小文件真读到 | `src name=vimtu/tasks bytes=32 ok=1` · `sysinfo bytes=55 ok=1` · `meminfo bytes=301 ok=1` |
| T3b 计数自洽 | `[TMGR] tasks n=7 procs=1 max=128` |
| T4 逐槽文件真读到 | `[TMGR] slot i=0 pid=26 kind=proc cpu=0 pages=335 name=app`（且 `0<=i<n`） |
| T5 像素上屏 | `new_dark_ink` **1324**（首跑）/ **1224**（复核），门限 300 |
| T6 文本真落墨 | 窗内 content 区首 3 行暗像素 **2540** / **2579**，门限 60 |
| T7 Dock 登记 | `[DOCK64] ext-add surf=1 win=10001 title=任务管理器 icon=0` |
| **反向对照** | 只把 app64 的 **TMGR 那一行** 改回 `builtin:tmgr` 重建 ⇒ R1 `[UI] tmgr` **0→387**、R2 无 `[TMGR] ver=1`、R3 新 surface **0**、R4 ink **5363** ⇒ **9/9 PASS** |
| **复原复核** | 改回 `/bin/taskmgr.elf` 重建出厂镜像 → `--expect ring3` 再 **15/15 PASS** |

**回归（出厂镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 2. 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **本批实搬 1 个（taskmgr），② 累计 4/24** —— 带条件 · 下一批。剩 **20 个**仍在内核里；
   「Dock 新程序没图标 / 点了不弹窗」那笔账**本批未抵扣**。
2. **taskmgr 只是"只读第一版"**（如实登记，不是已收）：
   * **没有"结束进程"按钮** —— 上批裁决放弃的是「结束**内核任务**」；**进程侧 `kill(62)` 本版也没接**，
     所以整列都还没有交互。下一批要接的话：进程行可走 `kill(62)`，内核任务行保持 `n/a`（灰掉）。
   * 没有滚动（最多 15 行）、每秒整体重绘一次、`cpu=99` 是渲染期瞬时值不是平均值。
   * `Proc64Info.name` 只有 16 B，`[TMGR] slot … name=app` 这类短名不做美化。
   * 行高固定 20（与 notepad 同一条：ring-3 拿不到 `g_em_px`）。
3. **`app64.cpp` 里有两行长得像"监视器"，别混**（本批一度改错、已还原）：
   * **`builtin:tmgr` / `APP_ID_TMGR`（「任务管理器」）= 内核 `taskmgr64.cpp` 那个窗口**，打 `[UI] tmgr`
     —— **本批搬走的就是它**，唯一开关在 `kernel/app64.cpp` 的 `APP_ID_TMGR` 行。
   * `builtin:monitor` / `APP_ID_MONITOR`（「系统监视器」）= **另一套简版窗口**（只打 `[APP] monitor opened`），
     **本批没动它**，仍是 `builtin:monitor`。
4. **`/proc` 事实（原样留痕、一个字没改）**：合成层只认固定名字、**无 `/proc/<pid>`、无 `cpuinfo`**、
   单文件 **`LX64_PROC_MAX = 512 B`** ⇒ 逐槽一文件。本批**新增**的 4 个名字：
   `vimtu/tasks`、`vimtu/proc<i>`、`vimtu/meminfo`、`vimtu/sysinfo`（前缀匹配实现在
   `syscall64.cpp` 的 `lx64_proc_slot_index64()`）。
   **外加一条新事实（下一批别再踩）**：ring-3 的 `open()/read()/close()` 在只读路径上走**自有 ABI 6/7/8 号**，
   到不了 LX 2/0/3 号 —— 本批把 `/proc` 的钩子同时接进了 6/7/8，否则 ring-3 开了也读回 -1。
5. **新表位如实报（本批未动）**：不重叠常驻窗口 **6**（第 7 个回落槽 0 = **已知上限**）、surface **12**、
   SHM **16**；每槽 VA 4 MiB、映射窗 24 MiB。本批 taskmgr 640×420 落 `slot=0 pos=320,190`。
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
7. **explorer 双击文本 → ring-3 记事本**：argv 通路仍未做，`crt0` 是否把 argv 转成 `argc/argv`
   仍 **UNVERIFIED**（本批明令不碰，也没碰）。
8. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
   moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，4/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **下一批继续搬 1 个**（顺序按 `docs/内核边界与架构规则.md` §2：内置应用先于 GUI 专用；
   剩下 20 个里优先挑**无字库/无磁盘依赖、端到端可判**的），照本批这套走：
   * 新文件只能新增，不许改枢纽；组长独占 `build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` / 生成镜像；
   * 三处接线 + **一处链接清单**（见 §4 第 2 条，最容易漏）；
   * 端到端：启动 → 开窗 → 落点（串口 pos）→ 输入/数据 → 像素 → Dock 登记；
   * **单变量反向对照只撤这一个开关**重建，验完复原重建出厂镜像并复核。
2. **taskmgr 第二版（可选，不占主线）**：接「结束进程」（进程行 `kill(62)`，内核任务行灰掉标 `n/a`）
   + 滚动（列表 > 15 行）。做之前先把判据写死，别先改 UI 再补判据。
3. **回归五套不退化、每套后 `qemu=0`**；`appstore_icon` 有过 78/79 flake，再红**先带 `--keep` 复跑再判**，
   别默认 flake、**不许改判据**。**M3 站点判据本轮未跑如实留。**

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 **UEFI 固件页表**下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（当前窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

---

## 4. 硬纪律

* **本批起的「组长制」**：主 Agent = 组长，**独占**枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` /
  `syscall64.cpp`）、整构建、QEMU、串口+像素取证、五套回归、提交；队员**只写互不重叠的新文件**，
  不碰枢纽、不跑构建、不跑 QEMU、不提交、**不改测试期望值**。每个队员交"新文件 + 依赖面摘要"。
* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
  「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**大任务，不混进来。
* **禁止编造串口 / 像素 / PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* 单变量反向对照只能**改这一个应用的注册表行 + 重建**（`taskmgr_line.py` / `fix_tmgr_row.py` 这类幂等切换脚本），
  **不退回老镜像**（那会把别的变量一起变掉）。
* ring-3 三条硬约束（新搬应用都要守）：① 缓冲区第 0..24 行是标题栏，内容从 `y=25` 起画；
  ② 颜色用 `0xFFRRGGBB`（bit31..24 是 alpha，`0x00` 会被当全透明跳过）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏；改尺寸只能 `wl_surface_resize`(35) 且不得超过已 attach 的 shm。
* 程序产物 **≤64 KiB**（用户装载区 4 GiB..4 GiB+64 KiB 硬门禁，`build64.sh` 里已有断言）。
* **本批新踩的三个坑（别重踩）**：
  1. **`open()` 的路径分流**：`user/lib` 的 `open()` 在"只读且不带 CREAT/TRUNC"时走**自有 6 号**，
     `/proc` 的钩子只挂在 LX 2/0/3 上 —— 不把 6/7/8 一起接上，ring-3 读 /proc 一律 -1。
  2. **内核是"逐对象显式链接"**：新增 .cpp 只加 `SRCS_DESKTOP` 不够，会把
     `ld.lld: undefined symbol: vimtu_tasks64` 留到链接期；要加**两个**链接清单
     （`kernel64_os.elf` 与可选的 `kernel64_os_cr3exp.elf`）。
  3. **`app64.cpp` 里 `builtin:tmgr` 与 `builtin:monitor` 是两套东西**（见 §2 第 3 条），改错行会让
     反向对照拿不到内核侧签名。
* 老坑（继续守）：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，Put 完立刻 grep 复核）；
  `kernel/app64.cpp` 是 CRLF 而 `.gitattributes` 是 `eol=lf` ⇒ **提交走普通 `git add`**，看到
  `warning: CRLF will be replaced by LF` 是对的；PowerShell 里**不要**给 bash 脚本套管道
  （`bash.exe xx.sh 2>&1 | tail` 会被 PowerShell 抢去解释）。
* `git push` 被挡时走 Git Data API（blob → tree → commit → PATCH ref，token 只从 `git credential fill` 取）：
  **三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手；推完 `git update-ref refs/remotes/origin/main <sha>`。
