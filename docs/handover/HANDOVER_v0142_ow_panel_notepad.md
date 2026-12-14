# HANDOVER v0.14.2 —— 第二十七批（收尾版）：② Ctrl+O 面板清单补上「记事本」（6/24 未变）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_sm_grid_expand.md](HANDOVER_v0142_sm_grid_expand.md)（第二十六批）。
> 证据：[M3_OW_PANEL_NOTEPAD_v0142.md](M3_OW_PANEL_NOTEPAD_v0142.md)（影响面表 + 19/19 + 22/22 + 反向 17/19 & 21/22 + viewer64 四跑取证 + 镜像）。
> 附的 GitHub 首页（停在 `eee9a36`）/ 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`74052aee` = `origin/main`**（`ahead=0`） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0** |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`kernel64_os.bin` **3,795,760 B** |

**② 进行中，实搬 6/24**：`calc` · `mines` · `notepad` · `taskmgr` · `monitor` · `about`。

**第二十七批只补 Ctrl+O 面板清单，没搬应用**（没动注册表、没动固定格、没碰数字快捷键）：
* `SESS64_APPS_MAX` **9→10**，并**新增 `SESS64_APP_ID_MAX`**（=10）把两种语义拆开
  （原来一个宏既当数组/表项上界、又被面板遍历当成应用 id 上界）；
* `kApps[]` 加 `{ APP_ID_NOTEPAD, "notepad" }` —— **只登记**（open/reset 都给 `nullptr`：
  内核**没有** `app_notepad_open64`，`reset_one`/`restore64` 都判空）；
* `EXP_OW_LIST_MAX` **9→10**（面板数组大小 + 遍历闸门，不改会把第 10 项静默截断）；
* 面板遍历上界改走 `SESS64_APP_ID_MAX`。

**取证**（出厂镜像）：
* `tests/ow_panel_list_ev.py`（新）**19/19 PASS** —— 10 项、`idx=9 id=10 name=notepad`、
  与 `[SESS64] policy=… apps=10` 对账一致；
* `tests/ctrl_o_text_ev.py` **22/22 PASS** —— **H1b 从"打印"升级成判据**（不许无条件 PASS、
  不许借 H2..H5 抵扣）；驱动用的选中项就是 `idx=9 id=10 name=notepad`
  → `openwith run … app=10 appname=notepad` → `route spawn /bin/notepad.elf pid=26 arg=/Pictures/notes.txt`
  → `[NPAD] open bytes=19 ok=1` → surface `620x420` → 像素 `ink=689` / 窗内暗像素 `458`；
* **单变量反向对照（只撤 `kApps` 那一条 + 重建）**：面板 **17/19**（P4/P5 红）、
  全链路 **21/22**（**H1b 红而 H2..H6 全绿**、`app=1 appname=calculator`）⇒ 正是
  「面板挑不到记事本、文本分支照样走通」；**复原后 19/19 + 22/22**。

**五套回归（最终出厂镜像，串行）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**
（**第 4 跑**，421 s 回基线）。
**M3 站点判据本轮未跑**（没动浏览器），如实留。`startmenu64_test` 单列不进五套汇总（本轮未改未跑）。

**组长制**：队员并行出码（只写互不重叠的新文件、Bash 收回），组长独占集成 / 整构建 / QEMU / 取证 / 回归。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **★ `viewer64` 本轮稳定性 1/4 —— 带条件 · 下一批第一件事。**
   4 跑：**121/131 → 132/137 → 52/81 → 137/137**；前三次红点**分散在三个不同相位**
   （explorer 路由类 / `big.png` 5 条像素判据 `band=66<300`·`red=16<200`·`icon=0`·`red=0`·`blue=1972<3000` /
   驱动手势类），**第 3 跑连 `[APP] mypc opened` 都超时**。
   现场核过：wm 活着（`[WM] surf` 在通过轮里也有，不是它）；**`viewer.elf` 未改（128,712 B）**；
   宿主 **`LoadPercentage=67%`**（`MsMpEng` 等）；我方 **`qemu=0 python=0`** 无残留。
   ⇒ 判**宿主负载时序抖动**，**判据/超时一字未改、未写成产品退化**。
   **下一批第一件事＝空闲宿主复核 viewer64**（带 `--keep`、报负载与耗时）。
2. **两条未定因：只登记、不修、不据此下结论** —— 带条件 · 不排期。
   * 同源两次整构建 `kernel64_os.bin` 差 **16 B**（3,795,744 vs 3,795,760，两次 `git diff --stat` 完全相同；
     `build64.sh` 里没找到时间戳/随机量）；
   * `appstore_icon` 写汇总行那一瞬间 **`qemu=1`**，但测试自身 **79/79 PASS**、随后自行退出、末尾 `QEMU_LEFT=0`。
3. **注册表 16 条 vs 格内 10 条 ⇒「再搬应用」余量只有 2** —— 带条件 · 下一批。
   再塞 2 个以上就会重新溢出；**搬前先数 `[START64] grid apps=` 与 `cells=`，别默默吃光**。
4. **固定格扩容已绿（第二十六批，2×5=10），但数字快捷键仍 1..8、第 9/10 格无数字键** —— 带条件 · 不排期。
   扩用户可见键位**另立一批**（本轮不碰）。
5. **原样留痕（一个字不许删）**：
   * **4 个应用无各自反向对照**（`calc`/`mines`/`taskmgr`/`about`；只有 `monitor` 做过 CLOSE 单变量反向）
     ⇒ **UNVERIFIED**；
   * **`calc` 循环上限 6000**（`user/apps/calc.c:264`；其余四个是 200000）；
   * **`terminal`/`settings`/`explorer` 未动**：`terminal64`(295 KB) 被"shell 服务协议 `sh64_serve64`
     的代列目录在外置前必须先有 ABI 替代"卡住；`settings64` **202 KB** / `explorer64` **244 KB**
     一次搬完才不算「搬半个＝拿部分绿冒充全绿」；
   * **「双击的文件能存回去」受权限语义约束未做**（`/Pictures/notes.txt` 是 root 0:0 0644、
     登录身份 uid=1000 ⇒ `O_TRUNC` 被 v4 权限模型如实拒绝）——**不许偷偷提权**；
   * **`/proc` 四条事实**（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` /
     单文件 `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ "自有 ABI 6/7/8 号也接 `/proc`"；
     `meminfo` 首行 ` ram=<MiB>` 是第二十三批纯追加（301→309 B）；
   * **taskmgr 只读第一版限制**（无结束进程按钮 / `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）；
   * **notepad 行高 20**（ring-3 拿不到 `g_em_px`）；`[UI] explorer preview … bytes=` 是**目录项**字节数；
   * **表位 6/12/16**（窗口 6 / surface 12 / SHM 16），**第 7 个回落槽 0 = 已知上限**；
     **页表只在 ③ 动一次，本批没碰**；
   * **两张表不混**：`session64` 的 `kApps[]`（打开方式面板清单，现 10 条）≠ 开始菜单注册表
     （`app64.cpp` 16 条 + `/apps/*.lnk`）；
   * 给 ③ 的 VA 余量表：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

6. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` /
   csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   「Dock 图标 / 点了不弹窗」那笔账**不拿本批抵扣**。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **第一件事＝空闲宿主复核 `viewer64`**：先报宿主负载，**空闲才跑**，带 `--keep` 取证，
   交**耗时**与 **137/137**；**负载高就等，别在 67% 时跑第 5 次误判**；
   **判据/超时一字不动，不许写成产品退化**。
   顺带**只核**两条未定因（`kernel64_os.bin` 差 16 B、`appstore_icon` 汇总瞬间 `qemu=1`），
   交证据 + 影响面裁决，**只核不修、不据此下结论**。
2. **复核绿了才回 ② 搬应用，本轮最多 2 个**：搬前先数 `apps=` 与 `cells=`（**余量只有 2**）；
   队员各交 `user/apps/<name>.c` + `tests/<name>_ev.py` + 依赖面摘要，组长逐项 diff + 语法预检 →
   串行集成三处接线 → 整构建 → 端到端像素+串口 → 单变量反向对照（逐个撤、逐个复原重建出厂镜像复核）。
   **数字快捷键 1..8 扩到 10 另立一批、本轮不碰。**
3. **表位如实报 6/12/16、第 7 个回落槽 0；页表只在 ③ 动一次，本批不碰。**
4. **回归五套不退化、每套后 `qemu=0`**；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
   `startmenu64_test` 单列不进五套汇总；M3 站点判据本轮未跑如实留。

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 UEFI 固件页表下**如实降级面**，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——
下滚→滑块下→画面往上；上滚→滑块上→画面往下；
拖拽滑块当基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件」是**每批硬纪律**（同样不动软件库仓库）。
* **发版 ≠ 欠账清零**：当前 `74052aee` 已是回归全绿、可回读 sha256 的快照，
  技术上随时能发一个**如实登记边界**的 0.14.2；**但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，
  **每步只回一行现象**，覆盖旧版四方对账/三档自评契约。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.*` / `session64.*` / `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` /
  两个显式链接清单 / `app64.cpp` 的 **`APP_ID_TMGR`** 行（不是 monitor 行））、整构建、QEMU、取证、回归、提交；
  **队员只写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照只能**改这一个开关 + 重建**，不退回老镜像。现有开关：
  `text_line.py ring3|builtin`、`close_line.py <app> fixed|buggy`、`app_line.py <app> ring3|builtin`、
  `sm_grid_line.py expand|shrink`、`ow_np_line.py add|remove`（第二十七批，只切 `kApps[]` 那一行）。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 已踩过的坑（下一批直接用）**：
  1. **`SESS64_APPS_MAX` 原是"双语义宏"**（数组上界 + 应用 id 上界），现已拆成
     `SESS64_APPS_MAX`（数组/表项数）与 `SESS64_APP_ID_MAX`（id 上界）——**加应用时两个都要看**。
  2. **面板容量 `EXP_OW_LIST_MAX` 必须 ≥ 表项数**，否则第 N 项被 `g_ow_n < EXP_OW_LIST_MAX` **静默截断**。
  3. **面板表项 `open/reset` 可为 `nullptr`**（都判空）——ring-3 应用只能"只登记"，别硬造开窗函数。
  4. **夹具 detail 别写 `hit[0] and (…)`**：`hit` 为空时 Python 先求值 `hit[0]` → `IndexError`；
     写 `(…) if hit else "…"`。
  5. **判"是不是回归"先看红点分布**：多跑红在不同相位（含与本批无关的步骤）+ 宿主 `LoadPercentage` 高
     ⇒ 多半环境时序。核与自己改动无关的产物（本批核了 `viewer.elf` 仍 128,712 B）。
  6. **别把 `kernel64_os.bin` 大小当"复原成功"的唯一判据**（同源两次曾差 16 B）；看 `git diff --stat`。
  7. 扩容是**三个常量同尺子**（`THEME64_SM_TILE_ROWS` + `THEME64_SM_H` + 自检 `mask=32`）；
     面板底边钉在 Dock 上方 11px ⇒ **格数↑ 必须 H↑**；数字快捷键**不跟随**格数。
  8. **出厂镜像里没有 `/apps/store.lnk`**（是 store_min 的夹具产物）；夹具要"用户装的应用"得自己注入临时副本。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；**改表结构要"先 Read 整块 →
  一次 PUT 整块 → `git diff` 逐行核"**（第二十七批把 `kApps[]` 劈开过一次，已补回并 diff 确认无损）；
  `kernel/app64.cpp` 是 CRLF 而属主 `eol=lf` ⇒ 提交走**普通 `git add`**；
  PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM；
  `Select-Object -First N` 会提前关管道杀掉子进程；PowerShell 不支持 heredoc（`<<'PY'`）；
  字符串里套 `$(...)` 会报 `IncompleteDollarSubexpressionReference`。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
