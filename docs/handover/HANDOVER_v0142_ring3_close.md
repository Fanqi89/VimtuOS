# HANDOVER v0.14.2 —— 第二十五批（收尾版）：② ring-3 关窗五个全修 + Ctrl+O 独立取证（6/24 未变）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_text_argv.md](HANDOVER_v0142_text_argv.md)（第二十四批）。
> 证据：[M3_RING3_CLOSE_v0142.md](M3_RING3_CLOSE_v0142.md)（关窗 57/57 + 反向 10/13→13/13 + Ctrl+O 21/21 + startmenu 重立 + 回归 + 镜像）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README 都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`b78f9a40`**（代码+夹具+证据文档）+ 本交接单（紧随其后的一个 docs 提交），两者都在 `origin/main` |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（每个 QEMU 步骤后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`kernel64_os.bin` **3,795,728 B**（本批没改内核） |

**② 进度仍是 6/24**（calc · mines · notepad · taskmgr · monitor · about）—— 本批**没有搬新应用**，
而是把上一批发现的那个真缺陷在**其余 5 个已搬应用**上全部修掉，并补上 Ctrl+O 的独立取证。

**本批四件事**：
1. **5 个同源 CLOSE 缺陷全修**（`calc` / `mines` / `taskmgr` / `monitor` / `about`，每个一行条件 + 契约注释，
   **不碰内核**）⇒ 关窗端到端 **57/57 PASS**，五个应用都是 `clicks=1`（一次点击就关掉）。
2. **单变量反向对照**（代表 `monitor`）：撤修复重建 ⇒ **10/13**，红的就是 A/B/C
   （无 `[MON] exit reason=close`、无 `[PROC64] exit`、无 `reap`），而 `ctl action=close destroyed=1`
   与 `ext-del` 仍然 PASS ⇒ **残留循环确实复现**；复原重建后 **13/13 PASS**。
3. **Ctrl+O 文本分支独立端到端**（上一批 UNVERIFIED）⇒ **21/21 PASS**，
   且 H7 证明**没有**出现双击入口的 `[UI] explorer route name=… route=text` ⇒ 没借双击的证据。
4. **`startmenu64_test` 2 条过期断言按裁决重立** ⇒ 实跑 **63 项全绿**（单列，不进五套汇总）。

**回归（最终镜像、串行、每步后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

**脚本名与条数（上一批口误在此更正）**：仓里**没有** `statusmenu64_test.py`；
只有 `tests/startmenu64_test.py`（735 行，实跑 **63** 项，`check(` 出现 65 次、2 处在条件分支/辅助函数里不执行）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **★ 新缺口：Ctrl+O 面板里没有「记事本」** —— 带条件 · 下一批（**属枢纽，本批按用户口径没顺手扩**）。
   * 面板清单来自 `kernel/session64.cpp` 的 `kApps[]`（9 条：calculator/minesweeper/terminal/taskmgr/
     settings/monitor/mypc/about/recycle），而 `SESS64_APPS_MAX = 9`（`kernel/session64.h:30`）
     < `APP_ID_NOTEPAD = 10`（`kernel/gui64.h:41`）⇒ 表里放不下第 10 个。
   * **功能不受影响**：`exp_openwith_commit` 的文本分支按文件 kind 走、不看 app id
     （`kernel/explorer64.cpp:2554-2575`），选任何一项都会真的拉起 `/bin/notepad.elf`（H2..H5 已证）。
   * 缺的只是"用户在面板里能挑到记事本"。修法方向：`SESS64_APPS_MAX` 9→10 以上并把记事本登记进
     `kApps[]`（**牵动会话应用表与 gui64 的 app id 段，属枢纽**）⇒ 必须**单独一批、单独整构建、交反向对照**。
   * 夹具 `tests/ctrl_o_text_ev.py` 里**没有**把它设成 PASS 判据（不许把缺陷烤成绿），只打印
     `[已知缺口] Ctrl+O 面板 apps=9 里没有「记事本」…`。
2. **其余 4 个应用的"撤修复会红"没有各自做反向对照** —— 带条件 · 不排期（如实标 **UNVERIFIED**）。
   只有 `monitor` 做了单变量反向（§1 第 2 条）。另外 4 个（calc/mines/taskmgr/about）与它是
   **同一处、同一行、同一修法**，只在同一份镜像上跑了正向。不许把"同一修法"说成"都验过"。
3. **`calc` 的循环上限是 6000，不是 200000**（`user/apps/calc.c:264`；其余四个才是 200000）。
   ⇒ 夹具里"F 反证"（不得出现 `exit reason=loop`）对 calc 的意义是"20 s 窗口内缺席即绿"，
   而不是"它跑不完"。**这是判据本身的语义，不是放宽**；但下一批若给 calc 单独的关窗反向对照，
   时间窗要按 6000 轮估（约 5 分钟量级）。
4. **开始菜单固定格仍 8 格未扩容** —— 带条件 · **扩容没绿之前不再搬新应用**。
   扩容必须**单独一批、单独整构建**，牵动 `THEME64_SM_TILE_*` 与 `startmenu64.cpp:2066` 的自检常量，并**交反向对照**。
5. **归属裁决（为什么本批还是没搬新应用）**：`terminal64`(295 KB) 被 §2 明文卡住
   （"shell 服务协议 `sh64_serve64` 的代列目录在外置前必须先有 ABI 替代"）；
   `settings64`(202 KB，6+ 页控件)/`explorer64`(244 KB) 一次搬不完 ——「搬半个就是拿部分绿冒充全绿」。
6. **「改回 argv 指定的那个文件」仍未做** —— 带条件 · 不排期（如实留）。
   `/Pictures/notes.txt` 是 root 0:0 0644、登录身份 uid=1000 ⇒ 对它 `O_TRUNC` 被 v4 权限模型
   **如实拒绝**（`[PERM64] deny … need=w` + `[FD64] … rc=13 EACCES`）。这是权限模型正确工作；
   要"双击的文件能存回去"，要么换用户可写目标，要么先有 chown/chmod 的正当入口 —— **别让记事本提权**。
7. **原样留痕（一个字不许删）**：
   * 表位如实报：窗口 **6** / surface **12** / SHM **16**；**第 7 个常驻窗口回落槽 0 = 已知上限**；
     **页表只在 ③ 动一次，本批没碰。**（本批关窗测试时 5 个应用是**串行**开的，同一时刻最多 1 个窗口。）
   * `/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` / 单文件
     `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ "自有 ABI 6/7/8 号也接 `/proc`"；
     `meminfo` 首行 ` ram=<MiB>` 是第二十三批纯追加（301→309 B）。
   * **taskmgr 只读第一版限制**（无结束进程按钮 / 进程侧 `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）。
   * **notepad 行高固定 20**（ring-3 拿不到 `g_em_px`）；`[UI] explorer preview name=… bytes=…` 的
     **bytes 是目录项字节数**，不是应用读到的。
   * 给 ③ 的 VA 余量表（照抄第二十三批，未变）：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

8. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` /
   csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   「Dock 图标 / 点了不弹窗」那笔账**不拿本批抵扣**。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做 ②，③④ 登记不启动。**

用户本轮**没有指定下一批做哪一件**，以下是按前置关系排的建议（**等用户点单再动**）：

1. **建议 A：开始菜单固定格扩容（单独一批）** —— 它是"再搬新应用"的**硬前置**（§2 第 4 条）。
   单独整构建，牵动 `THEME64_SM_TILE_*` + `startmenu64.cpp:2066` 自检常量，**交反向对照**
   （把 `N_DOCK_APPS`/格数改回 8 必须能复现"第 9 个应用没格子"）。
2. **建议 B：Ctrl+O 面板补上「记事本」（单独一批）** —— §2 第 1 条，`SESS64_APPS_MAX` 与 `kApps[]`。
   与"扩容"同属表结构改动，但**判据完全不同**，不要合批；两批各自交反向对照。
3. 之后才谈继续搬应用（terminal / settings / explorer，见 §2 第 5 条的归属裁决）。
4. **回归五套不退化、每套后 `qemu=0`**；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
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
* **发版 ≠ 欠账清零**：当前 `b78f9a40` 是回归全绿、可回读 sha256 的快照。
  与第二十四批相比，**唯一会挡发版的那个真缺陷（5 个应用关不掉窗）已经修完并验过**；
  剩下的都是"缺一格 / 缺一项 / 缺一页"的功能欠账（§2）。
  技术上现在就能发一个如实登记边界的 0.14.2；**但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.cpp/.h` / `session64.*` / 两个显式链接清单 / `app64.cpp` 的 `APP_ID_TMGR` 行（不是 monitor 行））、
  整构建、QEMU、取证、回归、提交；**队员按文件所有权各认领一个 `user/apps/*.c` 或一个 `tests/*.py`，互不重叠**，
  不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照只能**改这一个开关 + 重建**，不退回老镜像。本批新增/沿用的开关：
  `text_line.py ring3|builtin`（第二十四批）、**`close_line.py <app> fixed|buggy`**（本批）、
  `app_line.py <app> ring3|builtin`。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 本批新增/强化的坑**：
  1. **控制类事件的 `se.surf` 恒为 0**（CLOSE/RESIZE）。判 CLOSE **只能判 `ev.type`** ——
     这一条现在 6 个应用全改了，**别再写出 `e->surf == g_surf` 的 CLOSE 判定**。
  2. **消息框会吞键**（`np_key` 顶部 `if (g_msg_kind) { np_msg_close(); return; }`）：
     上一条消息还开着时 `Ctrl+N` 只关消息、不新建文档。夹具要先点一下关掉消息框，
     再用"ins len 从 1 数到 N"当新建文档的证据。
  3. **夹具要按真实属主/权限选目标文件**（root 0644 被 uid=1000 写一定被拒，那不是缺陷）；
     "能存盘"要用用户可写路径 + **宿主机独立解析器**回读（`tools/vpm_pack_win.py` 的 `vol_read`）。
  4. **开始菜单搜索会按 `first=` 启动第一个命中**：卷里已安装的 `/apps/*.lnk` 若别名含搜索词，
     `ret` 会先启动它 ⇒ 夹具要断言 `exec=`，不能只断言 `launch app=`。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；`kernel/app64.cpp` 是 CRLF 而属主 `eol=lf`
  ⇒ 提交走**普通 `git add`**；PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM
  （commit message 会带 `﻿`，要用 Write/无 BOM 方式）；`Select-Object -First N` 会提前关管道杀掉子进程；
  PowerShell 里 `$(...)` 套在字符串里报 `IncompleteDollarSubexpressionReference` ⇒ 先赋值再拼。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
