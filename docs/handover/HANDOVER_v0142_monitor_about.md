# HANDOVER v0.14.2 —— 第二十三批（收尾版）：② 窗口应用两连搬（6/24）+ crt0 argv 只读勘察

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_taskmgr_port.md](HANDOVER_v0142_taskmgr_port.md)（第二十二批）。
> 证据：[M3_MONITOR_ABOUT_v0142.md](M3_MONITOR_ABOUT_v0142.md)（两个应用的判据实测 + 反向对照 + argv 勘察）。
> 附的 GitHub 首页（停在 `eee9a36`）/ 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`e73f597e` = `origin/main`**（`ahead=0`） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **5 次整构建全 `EXIT=0`**；`sysdisk.img` **45,707,264 B**、`monitor.elf` **23,376 B**、`about.elf` **14,808 B**、ISO **100,675,584 B**、`kernel64_os.bin` **3,795,472 B** |

★ 本交接单是**收尾时重写**的：上面这组现场数字取自 `e73f597e`。写完这一份之后工作区会多出**这一份未提交的 .md**
（`git status` 里会看到 ` M docs/handover/HANDOVER_v0142_monitor_about.md`）——下一批开头随手提交即可，**代码态没变**。

**② 进行中，实搬 6/24**：`calc`(17 批) · `mines`(20 批) · `notepad`(21 批) · `taskmgr`(22 批) ·
**`monitor`(本批 23,376 B)** · **`about`(本批 14,808 B)**。六个都：卷交付、内核零字节、端到端判据 + 单变量反向对照。

**本批两刀**（都在 gui64 桶里，各自一次搬完）：
1. **系统监视器** → `/bin/monitor.elf`（`user/apps/monitor.c` 520 行，420×340，1:1 对齐
   `kernel/gui64.cpp:3371-3443` 的 `mon_draw`；每秒重读 `/proc/vimtu/sysinfo` + `meminfo`）。
2. **关于 VimtuOS** → `/bin/about.elf`（`user/apps/about.c` 377 行，400×260；版本行**从 `/proc/version` 读真值**，
   RAM 读 `meminfo` 的 `ram=`）。

**端到端（出厂镜像，门限一次没动）**：
| 应用 | 判据 | 实测要点 |
|---|---|---|
| monitor | `tests/monitor_ev.py --expect ring3` **13/13 PASS** | `appload pid=26 size=23376` → `[MON] ver=1` → `surface create 420×340 slot=0 pos=430,230` → `src sysinfo 55 / meminfo 309 ok=1` → `sys cpu=99 pct fps=3` / `mem ram=510` → `new_dark_ink` **1533**、窗内暗像素 **2027** → `[DOCK64] ext-add surf=1` |
| about | `tests/about_ev.py --expect ring3` **12/12 PASS** | `appload pid=26 size=14808` → `[ABOUT] ver=1` → `surface create 400×260 slot=0 pos=440,270` → `src version 58 ok=1` → `verline text=VimtuOS 0.14.1 …` + `ram mb=510` → `new_dark_ink` **1713**、窗内暗像素 **1617** → dock ext-add |

**单变量反向对照（逐个撤、逐个复原）**：monitor→`builtin:monitor` 重建 **9/9 PASS**（`[APP] monitor opened`、
无 `[MON] ver=1`、新 surface **0**、ink 1706）；about→`builtin:about` 重建 **9/9 PASS**（ink 1836）；
复原重建再跑 **13/13 / 12/12** 全 PASS。

**回归（最终镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** · `appstore_icon` **79/79** ·
`appstore` **50/50**（曾 1 次 R15b flake，复跑 50/50，判据未改）· `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

**组长制**：3 队员并行出文件（只写互不重叠的新文件，不碰枢纽、不跑构建/QEMU、不提交、不改期望值），
组长独占集成 / 整构建 / QEMU / 串口+像素取证 / 五套回归。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **crt0 argv 通路：本批只核、未实现** —— 带条件 · 下一批第一件事。
   结论：**通路存在且标准，不用补栈、不用改 crt0**。
   * 已有一整条：`kernel/elf64.cpp:757` `e64_build_stack_argv64()`（788-791 写 argc/argv[]/0/0，792-805 写 auxv）
     → `:1362` exec 路径用它；入口 GPR 全 0（参数只走栈）；
     `user/lib/crt0.S:26-34` 把 `argc→rdi`、`argv→rsi`、`envp→rdx` 后 `call main`；
     `/bin/viewer`（`user/viewer/viewer.c:449-450`）、`busybox/bbstart.c:14-17`、`drivers/r3drv_start.S:14-15` 已在用。
   * **缺的只有两处业务**：`user/apps/notepad.c:651` 是 `int main(void)`；`kernel/explorer64.cpp:2722` 仍调内核
     `notepad64_open64(full)`。
   * **影响面裁决**：下一批只动 **「3 处 + 1 个开关」**（① notepad 改 `main(int,char**)` 并在 `argc>=2` 打开 `argv[1]`；
     ② explorer 文本双击分支改调 ring-3 并递进路径；③ 走既有 argv 启动通道；开关 = 那个分支的唯一开关）。
     **第三处与开关现场核、别猜。**
   * 约束事实（实测，不是猜）：`PROC64_PATH_MAX = 32`（`kernel/proc64.h:75`，进程路径字段）与
     `elf64.cpp:767` 的 **128 B 单参截断**。
   * **死代码三条留痕**（不顺手清理无关那条）：
     `kernel/gui64.cpp:3774-3781` 的 argv 启动分支 + `app_launch_exec_argv64`（`:3880`，唯一调用点 `:3950` 传 `nullptr`）；
     `kernel/wl64.cpp:2441-2446` 的 `av_full[1]="--full"`（`user/apps/wlclient.c:133` 是 `main(void)`）。
2. **★ 真回归已修，但前置留在下一批** —— 带条件 · 下一批（**扩容没绿之前不再搬新应用**）。
   * 现象：`store_min` **38/38 → 37/38**（R1b），日志 `[open] 固定网格里没有 /bin/store（idx=-1）` + 兜底 `via=digit`。
   * 根因：`kernel/startmenu64.cpp` 的 `sm_sync_apps64()` 用 `exec[0]=='/'` 判"卷程序"（第一档），
     本批把 monitor/about 搬成 `/bin/*.elf` 后第一档 **6→8 条 = 正好占满 2×4 固定格**，
     用户装的 `/apps/store.lnk`（第二档）一格都没有。
   * 修法（语义真值，**未改判据**）：真卷应用 = `exec[0]=='/' && app64_reg_id64(i) < 0`（即 `/bin/edit`、`/bin/netd`）；
     `APP_ID_*` 是内置窗口、只是恰好卷上有 ELF，仍归第三档。兜底方向安全（id 判定失效 ⇒ 第一档空 ⇒
     用户应用排最前 ⇒ store 仍在网格）。修后 **38/38**。
   * **未收口**：**固定格仍 8 格、没扩容**；再搬应用还会挤。扩容必须**单独一批、单独整构建**，
     牵动 `THEME64_SM_TILE_*` 与 `startmenu64.cpp:2066` 的自检常量，并**交反向对照**。
3. **`startmenu64_test` 63 项 3 失败** —— 全是**本批之前就过期**的断言，未修、未改期望值 —— 带条件 · 下一批。
   走「**基准重立**」，逐条交「旧断言为何失效 + 新基准证据」，**不许默默改期望值、不判成产品退化**；
   本轮可以只交裁决不改脚本。已知 3 条：① 「应用真的开了（`[APP] calc opened`）」——calc 早在 17 批就搬成
   `/bin/calc.elf`，这条从那时起不可能绿；② 「顶部大圆角 24」像素判据；③ 「ESC 二级 `close why=esc`」。
   **不混进五套汇总。**
4. **归属裁决：为什么本批搬的是这两个** —— 带条件 · 下一批。
   `terminal64` 被 §2 明文卡住（"shell 服务协议（`sh64_serve64` 的代列目录）在外置前必须先有 ABI 替代"）；
   `settings64`(202 KB，6+ 页控件)/`explorer64`(244 KB) **一次搬不完** ——「搬半个就是拿部分绿冒充全绿」，不硬啃。
   本批两个窗口属 **gui64 这一桶**、各自是完整单元，数据面已由 `/proc` 合成文件覆盖 ⇒ 能一次搬完并端到端证明。
5. **表位如实报（本批未动）**：窗口 **6** / surface **12** / SHM **16**（本批同时常驻 ≤2，不需扩表；
   **第 7 个常驻窗口回落槽 0 = 已知上限**）。**页表只在 ③ 动一次，本批不碰。**
6. **原样留痕（一个字不许删）**：`/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` /
   单文件 `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ 第二十二批新增的"自有 ABI 6/7/8 号也接 `/proc`"那条；
   `meminfo` 首行 **` ram=<MiB>`** 是第二十三批**纯追加**（301→309 B）；
   **taskmgr 只读第一版限制**（无结束进程按钮 / 进程侧 `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）；
   **notepad 行高固定 20**（ring-3 拿不到 `g_em_px`）。
   **给 ③ 的 VA 余量表**：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

7. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
   moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   「Dock 图标 / 点了不弹窗」那笔账**不拿本批抵扣**。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **下一轮只实现上批"只核未实现"的 argv 通路**，按 §2 第 1 条的影响面裁决「**3 处 + 1 个开关**」执行：
   至少含 `user/apps/notepad.c:651` 的 `main(void)` 改成带参、`kernel/explorer64.cpp:2722` 改调 ring-3 并递进路径；
   **第三处与开关现场核、别猜**。现场复核 `PROC64_PATH_MAX=32` 与 argv 单参 **128 B** 截断。
   * 验收：explorer 双击文本文件进 `/bin/notepad.elf` 且**能编辑存盘**，交**像素 + 串口**。
   * **单变量反向对照（只撤这一个开关）必须回内核 `notepad64`**；验完复原重建出厂镜像并复核。
   * 三条死代码留痕，**不顺手清理无关那条**。
2. **开始菜单固定格扩容：本轮不做，也不许在搬应用时顺手做** —— 登记为「**再搬应用之前的单独一批、单独整构建**」，
   须牵动 `THEME64_SM_TILE_*` 与自检常量并**交反向对照**。
   **★ 扩容没绿之前不再搬新应用。**
3. **`startmenu64_test` 那 3 条过期断言走「基准重立」**：逐条交「旧断言为何失效 + 新基准证据」，
   不许默默改期望值、不判成产品退化；本轮可以只交裁决不改脚本。
4. **表位如实报 6/12/16、第 7 个回落槽 0；页表只在 ③ 动一次，本批不碰。**
5. **回归五套不退化、每套后 `qemu=0`**；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
   `startmenu64_test` 那 3 条**按第 3 步单独说明、不混进五套汇总**；**M3 站点判据本轮未跑如实留**。

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 **UEFI 固件页表**下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（当前窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件」是**每批硬纪律**。
* **发版 ≠ 欠账清零**：当前 `e73f597e` 已是回归全绿、可回读 sha256 的快照，技术上随时能发一个
  **如实登记边界**的 0.14.2；但按叙事建议 **② 收口再发**，用户没明确说发就不发，
  **别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**
  （覆盖旧版四方对账/三档自评契约）。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.cpp/.h` / 两个显式链接清单 / `app64.cpp` 的 **`APP_ID_TMGR`** 行（不是 monitor 行））、
  整构建、QEMU、取证、回归、提交；队员只写互不重叠的新文件。
* 单变量反向对照只能**改这一个开关 + 重建**（`app_line.py <app> ring3|builtin` 这类幂等脚本），不退回老镜像。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；`kernel/app64.cpp` 是 CRLF 而属主 `eol=lf`
  ⇒ 提交走**普通 `git add`**；PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM
  （commit message 会带 `﻿`，要用 Write/无 BOM 方式）。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
