# HANDOVER v0.14.2 —— 第二十七批（收尾版）：② Ctrl+O 打开方式面板补上「记事本」（6/24 未变）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_sm_grid_expand.md](HANDOVER_v0142_sm_grid_expand.md)（第二十六批）。
> 证据：[M3_OW_PANEL_NOTEPAD_v0142.md](M3_OW_PANEL_NOTEPAD_v0142.md)（影响面表 + 19/19 + 22/22 + 反向 17/19 & 21/22 + 回归 + viewer64 四跑取证 + 镜像）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README 都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`608cefc1`**（代码+夹具+证据文档）+ 本交接单（紧随其后的一个 docs 提交），两者都在 `origin/main` |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（每步后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`kernel64_os.bin` **3,795,760 B** |

**② 进度仍是 6/24**（calc · mines · notepad · taskmgr · monitor · about）—— 本批**没搬应用**，
修的是第二十五批发现、登记为"枢纽 · 下一批独立批次"的缺口：**Ctrl+O 面板里挑不到记事本**。

**本批四件事**：
1. **补 panel 项**：`session64` 的 `kApps[]` 加 `notepad`（10 条），两个容量宏**拆开**并 +1，
   面板数组 `EXP_OW_LIST_MAX` 也 +1 —— **4 处改动，全是常量/表项，无逻辑分支改动**。
2. **面板清单 19/19 PASS**（新夹具 `tests/ow_panel_list_ev.py`：10 项、`idx=9 id=10 name=notepad`、
   与 `[SESS64] app=10` 对账一致）。
3. **Ctrl+O 全链路 22/22 PASS**：**真从面板选中记事本**（`app=10 appname=notepad`）→
   `route spawn /bin/notepad.elf pid=26 arg=/Pictures/notes.txt` → `[NPAD] open bytes=19 ok=1` → 像素。
   **H1b 从"打印"升级成判据**（不许无条件 PASS、不许借 H2..H5 抵扣）。
4. **反向对照**（只撤 `kApps` 那一条 + 重建）：面板 **17/19**（P4/P5 红）、全链路 **21/22**
   （**H1b 红、H2..H6 仍绿**）⇒ 正是"面板挑不到记事本、但文本分支照样走通"；复原后回到 19/19 与 22/22。

**回归**：`version64` **8/8** · `store_min` **38/38** · `appstore_icon` **79/79** · `appstore` **50/50** ·
`viewer64` **137/137**（第 4 跑），`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。`startmenu64_test` 单列（本轮未改它，未跑）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **★ `viewer64` 本轮稳定性 1/4** —— 带条件 · 下一批**第一件事复核**。
   4 次跑：121/131（explorer 路由类）· 132/137（`big.png` 5 条像素：`band=66<300`、`red=16<200`、
   `icon=0`、`red=0`、`blue=1972<3000`）· 52/81（连 `[APP] mypc opened` 都超时）· **137/137（421 s，回到基线）**。
   * 判为**宿主负载**导致：当时 `LoadPercentage=67%`（`MsMpEng` 等），我这边 `qemu=0 python=0` 无残留；
     红点**分布在不同相位**；第 3 跑连与本批完全无关的步骤都超时。
   * 本批**没碰** viewer / 渲染：`build64/viewer.elf` 仍 **128,712 B**（与第二十六批同值）。
   * **判据一个字没改**、超时没改、**没写成产品退化**。若下一批在空闲机器上仍复现 → 那时才是真回归。
2. **★ 同源两次整构建 `kernel64_os.bin` 差 16 B，未定因** —— 带条件 · 不排期（如实留）。
   第① 次 3,795,744 B / 第③ 次 3,795,760 B（两次 `git diff --stat` 完全相同）；`build64.sh` 里没找到
   时间戳/随机量。**未据此下任何结论**，两次镜像都各自过了实机夹具。
3. **★ 新事实（第二十六批登记，本批未动）：注册表 16 条 vs 固定格 10 条 ⇒ 余量只有 2。**
   再搬 2 个以上应用就会重新溢出；**搬前先数 `[START64] grid apps=` 与 `cells=`**，别默默吃光。
4. **数字快捷键仍是 1..8**（`kDigitApp[8]`，本批**不动**）—— 改用户可见键位，另立一批。
5. **其它 4 个应用没有各自做反向对照** —— 带条件 · 不排期（**UNVERIFIED**）。
   只有 `monitor` 做过 CLOSE 的单变量反向；`calc/mines/taskmgr/about` 与它同一处同一修法。
6. **`calc` 的循环上限是 6000**（`user/apps/calc.c:264`；其余四个是 200000）—— 如实留。
7. **归属裁决（为什么还是没搬新应用）**：`terminal64`(295 KB) 被 §2 明文卡住
   （"shell 服务协议 `sh64_serve64` 的代列目录在外置前必须先有 ABI 替代"）；
   `settings64`(202 KB)/`explorer64`(244 KB) 一次搬不完 ——「搬半个就是拿部分绿冒充全绿」。
8. **「改回 argv 指定的那个文件」仍未做** —— 带条件 · 不排期（如实留）。
   `/Pictures/notes.txt` 是 root 0:0 0644、登录身份 uid=1000 ⇒ `O_TRUNC` 被 v4 权限模型**如实拒绝**；
   这是权限模型正确工作，**不许让记事本偷偷提权**。
9. **原样留痕（一个字不许删）**：
   * 表位如实报：窗口 **6** / surface **12** / SHM **16**；**第 7 个常驻窗口回落槽 0 = 已知上限**；
     **页表只在 ③ 动一次，本批没碰。**
   * `/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` / 单文件
     `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ "自有 ABI 6/7/8 号也接 `/proc`"；
     `meminfo` 首行 ` ram=<MiB>` 是第二十三批纯追加（301→309 B）。
   * **taskmgr 只读第一版限制**（无结束进程按钮 / `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）。
   * **notepad 行高固定 20**；`[UI] explorer preview … bytes=` 是**目录项**字节数。
   * **两张表不混**：`session64` 的 `kApps[]`（打开方式面板清单，现 10 条）≠ 开始菜单注册表
     （`app64.cpp` 16 条 + `/apps/*.lnk`）。本批只动前者。
   * 给 ③ 的 VA 余量表（照抄，未变）：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

10. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` /
    csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
    「Dock 图标 / 点了不弹窗」那笔账**不拿本批抵扣**。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做 ②，③④ 登记不启动。**

1. **下一批第一件事：在空闲宿主上复核 `viewer64`**（§2 第 1 条）。空闲机器上仍复现 ⇒ 才是真回归，再定因；
   仍红先带 `--keep` 复跑、**不改判据/不改超时**。
2. **之后按用户点单在 ② 里选一件**（本批用户没指定下一件，以下按前置关系排）：
   * 若继续搬应用：**先数余量**（§2 第 3 条，`apps=16` vs `cells=10`，只够再进 2 条）；
     否则要先再做一次固定格扩容（单独一批、单独整构建、交反向对照）。
   * `terminal64` 仍被 shell 服务协议卡住；`settings64`/`explorer64` 一次搬不完 —— 见 §2 第 7 条。
3. **回归五套不退化、每套后 `qemu=0`**；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
   `startmenu64_test` **单列**、**不混进五套汇总**；M3 站点判据没跑就如实写没跑。

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 UEFI 固件页表下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件、不动软件库仓库」是**每批硬纪律**。
* **发版 ≠ 欠账清零**：当前 `608cefc1` 是回归全绿（`viewer64` 第 4 跑）、可回读 sha256 的快照。
  挡发版的真缺陷（5 个应用关不掉窗）第二十五批已修完；第二十六/二十七批把两个"缺一格/缺一项"的前置也补齐。
  技术上现在就能发一个如实登记边界的 0.14.2；**但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.*` / `session64.*` / `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` / 两个显式链接清单 /
  `app64.cpp` 的 `APP_ID_TMGR` 行（不是 monitor 行））、整构建、QEMU、取证、回归、提交；
  **队员只写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照只能**改这一个开关 + 重建**，不退回老镜像。现有开关：
  `text_line.py ring3|builtin`、`close_line.py <app> fixed|buggy`、`app_line.py <app> ring3|builtin`、
  `sm_grid_line.py expand|shrink`、**`ow_np_line.py add|remove`**（本批，只切 kApps 那一行）。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 本批新增的坑**：
  1. **`SESS64_APPS_MAX` 曾是"双语义宏"**（数组上界 + 应用 id 上界），现在拆成
     `SESS64_APPS_MAX`（数组/表项数）与 `SESS64_APP_ID_MAX`（id 上界）。**加应用时两个都要看**。
  2. **面板容量 `EXP_OW_LIST_MAX`（explorer64.cpp）必须 ≥ 表项数**，否则第 N 项被
     `g_ow_n < EXP_OW_LIST_MAX` **静默截断**（本批若不改 9→10，记事本恰好是第 10 项 → 直接被吃掉）。
  3. **面板表项的 `open/reset` 可以是 `nullptr`**（`reset_one`/`restore64` 都判空）——
     ring-3 应用（内核没有 `app_*_open64`）只能"只登记"，别再给它硬造一个开窗函数。
  4. **夹具的 detail 参数别写 `hit[0] and (…)`**：`hit` 为空时 Python 会**先求值 `hit[0]`**
     → `IndexError`（本批 `ow_panel_list_ev` 就这样炸过一次，红变成了"夹具自身异常"）。
     写成 `(…) if hit else "…"`。
  5. **判定"是不是回归"要先看红点分布**：同一次改动若连续多跑红在不同相位（含与本批无关的步骤），
     且宿主 `LoadPercentage` 高，那多半是环境时序（本批 viewer64 1/4）。审慎做法：多跑、看耗时是否回到基线、
     核与自己改动无关的产物（本批核了 `viewer.elf` 仍是 128,712 B）。
  6. 同源两次构建的 `kernel64_os.bin` 出现过 **16 B 差**（未定因）——**别把 bin 大小当"是否复原成功"的唯一判据**，
     看 `git diff --stat` 是否一致。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）——本批又把 `kApps[]` 表劈开过一次
  （一度删掉 `recycle` 行、多出 `};`），**改表结构要用"先 Read 整块 → 一次 PUT 整块 → `git diff` 逐行核"**；
  `kernel/app64.cpp` 是 CRLF 而属主 `eol=lf` ⇒ 提交走**普通 `git add`**；
  PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM；
  `Select-Object -First N` 会提前关管道杀掉子进程；PowerShell 不支持 heredoc（`<<'PY'`）；
  字符串里套 `$(...)` 会报 `IncompleteDollarSubexpressionReference`。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
