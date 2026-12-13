# HANDOVER v0.14.2 —— 第二十四批（收尾版）：② 文本双击接上 argv（6/24）+ 修 ring-3 CLOSE 判定真缺陷

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_monitor_about.md](HANDOVER_v0142_monitor_about.md)（第二十三批）。
> 证据：[M3_EXPLORER_TEXT_ARGV_v0142.md](M3_EXPLORER_TEXT_ARGV_v0142.md)（端到端 32/32 + 反向 17/17 + 复原 32/32 + 缺陷前后现场 + startmenu 裁决）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README 都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`142c06cf` = `origin/main`**（`ahead=0`） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后、以及本批每次 QEMU 取证后都核过） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **4 次整构建全 `EXIT=0`**；`notepad.elf` **32,024 B**、`sysdisk.img` **45,711,360 B**、ISO **100,679,680 B**、`kernel64_os.bin` **3,795,728 B** |

**② 进度仍是 6/24**：`calc`(17 批) · `mines`(20 批) · `notepad`(21 批) · `taskmgr`(22 批) ·
`monitor`(23 批) · `about`(23 批)。**本批没有再搬新应用** —— 它把"文本文件双击"这条**入口**
接到了已经搬走的 `/bin/notepad.elf` 上，并把上一批"只核未实现"的 argv 通路真正用起来。

**本批三件事**：
1. **argv 通路落地**（上一批只核过）：三处 + 一个开关，见 §2 第 1 条与证据文档 §3。
2. **修掉一个真缺陷**：ring-3 应用对 **CLOSE 控制类事件**的判定与内核契约不符 ⇒ 点关闭按钮
   只摘窗口、进程永远留在 `wl_display_dispatch` 循环里（窗口与进程双泄漏）。notepad 已修并有证据。
3. **两处判据诚实化**：`tests/viewer64_test.py` ④ 基准重立（有反向对照）；`tests/startmenu64_test.py`
   稳定下来的 2 条过期断言给出裁决（本轮**只交裁决不改脚本**）。

**端到端（出厂镜像，门限一次没动）**：`tests/explorer_text_ring3_ev.py --expect ring3` **32/32 PASS**
（`appload pid=26 arg=/Pictures/notes.txt` → `[NPAD] open bytes=19 ok=1` → surface `620x420 pos=330,190` →
`[NPAD] exit reason=close` → 存盘 `bytes=5 ok=1` → 宿主机独立解析器回读 **`b"abcde"`**）。
**单变量反向对照**（只把开关撤成 0 + 重建）：**17/17 PASS**（`[NOTEPAD] open … ok=1`、无 `[NPAD]`、新增 surface=0）。
**复原重建**（开关回 1）再跑：**32/32 PASS**。

**回归（最终镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **★ 真缺陷：另外 5 个已搬应用有同一个 CLOSE 判定错误 —— 带条件 · 下一批第一件事。**
   * 契约：`kernel/wl64.cpp:1369`（v0.14.1「B6」）把 CLOSE/RESIZE 归为**控制类事件**，投给客户端时
     **`se.surf` 恒为 0**（`x/y` 才是几何量），`:1807` 只填 `ev.type/x/y`。
   * 错在哪（notepad 本批已修，作为样板）：`if (e->ev.type == V64_WL_EV_CLOSE && e->surf == (uint32_t)g_surf)`
     —— 永远不成立（0 != 1）。**修法只需一个条件**：`if (e->ev.type == V64_WL_EV_CLOSE)`。
   * 未修的 5 处：`user/apps/calc.c:270`、`mines.c:402`、`taskmgr.c:467`、`monitor.c:498`、`about.c:358`。
   * 下一批要求：**逐个改、逐个交端到端关窗证据**（`[<APP>] exit reason=close` + `[DOCK64] ext-del surf=N`
     + 关窗后 `[UI] perf … rn=` 回落）。**不许一次改完只交一个应用的证据。**
2. **argv 通路的「改回 argv 指定的那个文件」没做** —— 带条件 · 不排期（如实留）。
   `/Pictures/notes.txt` 是 **root 0:0 0644**，登录身份 **uid=1000** ⇒ 对它 `O_TRUNC` 被 v4 权限模型
   **如实拒绝**（`[PERM64] deny op=access … need=w` + `[FD64] open FAILED … rc=13 (EACCES)`）。
   这是权限模型**正确工作**，不是缺陷；"能编辑存盘"用用户可写路径
   `/home/vimtu/Documents/untitled.txt` 证明（宿主机独立解析器逐字节回读 `b"abcde"`）。
   **想让"双击的文件能存回去"，要么换用户可写目标，要么先有 chown/chmod 的正当入口 —— 别让记事本提权。**
3. **Ctrl+O（`exp_openwith_commit`）的文本分支：代码同源、无独立端到端** —— 带条件 · 下一批可顺手补。
   它与双击共用同一个开关 `EXP_TEXT_RING3` 和同一条 `exp_route_spawn64`，端到端只覆盖了双击入口。
   **本批只声称"双击"那一条有证据；Ctrl+O 这条写 UNVERIFIED。**
4. **开始菜单固定格仍 8 格未扩容** —— 带条件 · **扩容没绿之前不再搬新应用**（第二十三批 37/38 的教训）。
   扩容必须**单独一批、单独整构建**，牵动 `THEME64_SM_TILE_*` 与 `startmenu64.cpp:2066` 的自检常量，并**交反向对照**。
5. **`startmenu64_test` 稳定 2 条过期断言，走「基准重立」** —— 带条件 · 下一批。
   本轮两跑：第 1 跑 5 红，其中 3 条是同一条链（点电源按钮没点中 ⇒ 电源二级菜单红 ⇒ 两级 ESC 连带红）；
   `--keep` 复跑 **63 项 2 红**，电源菜单与两级 ESC **全绿**（⇒ 那 3 条是 flake，判据未改）。
   稳定下来的 2 条与裁决（详见证据文档 §8.1）：
   * `[APP] calc opened`：唯一出处是内核内置计算器 `kernel/calc64.cpp:624`；第十七批把
     `kernel/app64.cpp:531` 的 exec 改成 `/bin/calc.elf` 后，内核内置窗口根本不会创建 ⇒ **从第十七批起不可能绿**。
     新基准 = `[START64] launch … exec=/bin/calc.elf` + `[APPREG64] appload exec=/bin/calc.elf pid=N`
     + `[CALC] ver=1 pid=N` + `[WL64] surface create … pid=N`。
   * 顶部大圆角 24 的像素判据：实测 `corner=(174,182,227) body=(233,237,242) diff=129`，
     断言却要求 `dist <= 15` —— **方向写反了**（"这一带不是面板色"恰恰说明圆角切掉了）。
     新基准 = 保留已 PASS 的 `[START64] shape mixed_corners=1 r_top=24 r_bottom=10`，
     像素侧改成 `dist > 60` 且 `sum(corner) < sum(body)`。
   **改脚本时必须同时交「旧断言为何失效 + 新基准证据」；不许默默改期望值、不许算进五套汇总。**
6. **归属裁决（为什么本批没搬新应用）**：`terminal64`(295 KB) 被 §2 明文卡住
   （"shell 服务协议 `sh64_serve64` 的代列目录在外置前必须先有 ABI 替代"）；
   `settings64`(202 KB，6+ 页控件)/`explorer64`(244 KB) **一次搬不完** ——
   「搬半个就是拿部分绿冒充全绿」，不硬啃。本批把已搬的 notepad 的**入口**接通，比再搬半个更有价值。
7. **原样留痕（一个字不许删）**：
   * 表位如实报：窗口 **6** / surface **12** / SHM **16**；**第 7 个常驻窗口回落槽 0 = 已知上限**；
     **页表只在 ③ 动一次，本批没碰。**
   * `/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` / 单文件
     `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ 第二十二批"自有 ABI 6/7/8 号也接 `/proc`"；
     `meminfo` 首行 ` ram=<MiB>` 是第二十三批纯追加（301→309 B）。
   * **taskmgr 只读第一版限制**（无结束进程按钮 / 进程侧 `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）。
   * **notepad 行高固定 20**（ring-3 拿不到 `g_em_px`）；`[UI] explorer preview name=… bytes=…` 的
     **bytes 是目录项字节数**，不是应用读到的（应用读到多少看它自己的 `[NPAD] open bytes=`）。
   * 给 ③ 的 VA 余量表（照抄第二十三批）：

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
**本轮只做 ②，③④ 登记不启动。**

1. **下一轮第一件事：修 §2 第 1 条那 5 个同源 CLOSE 缺陷**（`calc` / `mines` / `taskmgr` / `monitor` / `about`）。
   每处只改一个条件，**逐个整构建 + 逐个交端到端关窗证据**（本轮 notepad 的样板见证据文档 §6）。
   * 验收：点关闭按钮 ⇒ `[<APP>] exit reason=close` + `[DOCK64] ext-del surf=N` + `[UI] perf … rn=` 回落。
   * **反向对照**：对其中一个应用先把条件改回旧写法，确认"窗口摘掉但进程不退出"能复现（证明判据会红），再改回。
2. **扩容单独一批**（见 §2 第 4 条），**扩容没绿之前不搬新应用**。
3. **`startmenu64_test` 的 2 条过期断言**按 §2 第 5 条的新基准改，并交"为何失效 + 新基准证据"；
   不许算进五套汇总；那条电源按钮 flake 复跑即绿，**判据一个字不改**。
4. **表位如实报 6/12/16、第 7 个回落槽 0；页表只在 ③ 动一次，本批不碰。**
5. **回归五套不退化、每套后 `qemu=0`**；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
   `startmenu64_test` 按 §2 第 5 条单独说明、**不混进五套汇总**；M3 站点判据没跑就如实写没跑。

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
* **发版 ≠ 欠账清零**：当前 `142c06cf` 是回归全绿、可回读 sha256 的快照，技术上随时能发一个
  **如实登记边界**的 0.14.2；但 §2 第 1 条是**真缺陷**（另外 5 个应用关不掉窗），
  建议**先把它修完再发**。用户没明确说发就不发，**别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.cpp/.h` / 两个显式链接清单 / `app64.cpp` 的 `APP_ID_TMGR` 行（不是 monitor 行））、
  整构建、QEMU、取证、回归、提交；队员只写互不重叠的新文件。
* 单变量反向对照只能**改这一个开关 + 重建**（`app_line.py <app> ring3|builtin`、本批新增
  **`text_line.py ring3|builtin`**），不退回老镜像。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 本批新增的三条坑（下一批直接用，别再踩）**：
  1. **控制类事件的 `se.surf` 恒为 0**（CLOSE/RESIZE）。应用判 CLOSE **只能判 `ev.type`**，
     任何"拿 se.surf 比对自家 surface id"的写法都是死判据。
  2. **消息框会吞键**：`user/apps/notepad.c` 的 `np_key` 顶部有 `if (g_msg_kind) { np_msg_close(); return; }`
     —— 上一条"保存失败"消息还开着时，`Ctrl+N` 只关消息、**不新建文档**（实测 `ins len` 从 20 涨到 24）。
     夹具必须先点一下把消息框关掉，再用"ins len 从 1 数到 N"当新建文档的证据。
  3. **夹具要按真实属主/权限选目标文件**：root 0:0 0644 的文件被 uid=1000 写**一定**被拒，
     那不是缺陷；要证"能存盘"就换用户可写路径（`/home/vimtu/Documents`，属主 1000、0755），
     并用**宿主机独立解析器**（`tools/vpm_pack_win.py` 的 `vol_read`）回读，别拿内核日志自证。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；`kernel/app64.cpp` 是 CRLF 而属主 `eol=lf`
  ⇒ 提交走**普通 `git add`**；PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM
  （commit message 会带 `﻿`，要用 Write/无 BOM 方式）；`Select-Object -First N` 会提前关管道杀掉子进程。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
