# HANDOVER v0.14.2 —— 第二十三批：② 窗口应用两连搬（6/24）+ crt0 argv 只读勘察 + 一处回归修正

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_taskmgr_port.md](HANDOVER_v0142_taskmgr_port.md)（第二十二批：任务管理器 + `/proc` 4 组前置）。
> 证据：[M3_MONITOR_ABOUT_v0142.md](M3_MONITOR_ABOUT_v0142.md)（两个应用的判据实测 + 反向对照 + argv 勘察）。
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
| 镜像 | 本批 **5 次整构建全 `EXIT=0`**；`sysdisk.img` **45,707,264 B**、`monitor.elf` **23,376 B**、`about.elf` **14,808 B**、ISO **100,675,584 B**、`kernel64_os.bin` **3,795,472 B** |

**② 进行中，实搬 6/24**：`calc`(17 批) · `mines`(20 批) · `notepad`(21 批) · `taskmgr`(22 批) ·
**`monitor`(本批, 23,376 B)** · **`about`(本批, 14,808 B)**。六个都：卷交付、内核零字节、端到端判据 + 单变量反向对照。

**本批两刀**（都在 gui64 这一桶里，各自一次搬完）：
1. **系统监视器** → `/bin/monitor.elf`（`user/apps/monitor.c` 520 行，420×340）：1:1 对齐
   `kernel/gui64.cpp:3371-3443` 的 `mon_draw`；每秒重读 `/proc/vimtu/sysinfo` + `meminfo`。
2. **关于 VimtuOS** → `/bin/about.elf`（`user/apps/about.c` 377 行，400×260）：版本行**从 `/proc/version` 读真值**
   （`verline text=VimtuOS 0.14.1 x86_64 (...)`），RAM 从 `meminfo` 的 `ram=` 读。

**端到端（出厂镜像，门限一次没动）**：
| 应用 | 判据 | 实测要点 |
|---|---|---|
| monitor | `tests/monitor_ev.py --expect ring3` **13/13 PASS** | `appload pid=26 size=23376` → `[MON] ver=1` → `surface create 420×340 slot=0 pos=430,230` → `src sysinfo 55 / meminfo 309 ok=1` → `sys cpu=99 pct fps=3` / `mem ram=510` → `new_dark_ink` **1533**、窗内暗像素 **2027** → `[DOCK64] ext-add surf=1` |
| about | `tests/about_ev.py --expect ring3` **12/12 PASS** | `appload pid=26 size=14808` → `[ABOUT] ver=1` → `surface create 400×260 slot=0 pos=440,270` → `src version 58 ok=1` → `verline text=VimtuOS 0.14.1 …` + `ram mb=510` → `new_dark_ink` **1713**、窗内暗像素 **1617** → `[DOCK64] ext-add surf=1` |

**单变量反向对照（逐个撤、逐个复原）**：
* monitor：只把 `APP_ID_MONITOR` 那行改回 `builtin:monitor` 重建 ⇒ `--expect builtin` **9/9 PASS**
  （`[APP] monitor opened` 出现、`[MON] ver=1` 0 条、新 surface 0、ink **1706**）。
* about：只把 `APP_ID_ABOUT` 那行改回 `builtin:about` 重建 ⇒ **9/9 PASS**（`[APP] about opened`、新 surface 0、ink **1836**）。
* **复原复核**：两行都改回 `/bin/*.elf` 再重建 ⇒ monitor **13/13**、about **12/12** 全 PASS。

**回归（最终镜像、串行、每套后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 2. 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **归属裁决：为什么本批搬的是这两个，不是 §2 顺位的 terminal64/settings64** —— 带条件 · 下一批。
   * `terminal64`(295 KB) 被 §2 明文卡住：「shell 服务协议（`sh64_serve64` 的代列目录）在外置前必须先有 ABI 替代」。
   * `settings64`(202 KB，6+ 页控件) 与 `explorer64`(244 KB) **一次搬不完**；搬半个就是"部分绿冒充全绿"。
   * 本批两个窗口属 **gui64 这一桶**（§3 第 3 顺位第 1 项 `gui64`），**各自是完整单元**，
     数据面已由上一批的 `/proc` 合成文件覆盖 ⇒ 能一次搬完并端到端证明。**不把"部分搬"写成"整桶搬完"。**
2. **本批抓到一个真回归并已修（这是本批最值钱的一段，留痕）** —— 修了，但**根因还在长**：
   * 现象：`store_min` 从 38/38 掉到 **37/38**（R1b），日志 `[open] 固定网格里没有 /bin/store（idx=-1）` +
     兜底 `[START64] launch app=3 via=digit`。
   * 根因：`kernel/startmenu64.cpp` 的 `sm_sync_apps64()` 用 **`exec[0]=='/'`** 判"卷程序"（第一档），
     而本批把 monitor/about 搬成 `/bin/*.elf` 后第一档从 6 条涨到 **8 条 = 正好占满 2×4 固定格**，
     用户安装的 `/apps/store.lnk`（第二档）一格都没有。
   * 修法（语义真值，不是凑数）：真卷应用 = `exec[0]=='/'` **且 `app64_reg_id64(i) < 0`**
     （即 `/bin/edit`、`/bin/netd`）；`APP_ID_*` 是**内置窗口**，只是恰好卷上有 ELF，仍归第三档。
     兜底方向安全：万一 id 判定失效 ⇒ 第一档为空 ⇒ 用户应用排最前 ⇒ store 仍在网格里。
   * 修后：`store_min` 回 **38/38**。
   * **带条件 · 下一批**：② 每搬一个应用都会往第一档塞 ELF，固定格只有 8 格 ——
     这个修正让它"回到搬之前的样子"，但**没扩容**。再搬 2–3 个（`settings64`/`explorer64` 那种）或者
     用户装第 2、3 个应用时，**固定格还会挤**。真正的解法是"固定格扩容或分页"（改 `THEME64_SM_TILE_*`
     会牵动 `startmenu64.cpp:2066` 的自检常量与面板几何），**必须单独一批、单独整构建、单独反向对照**。
3. **crt0 argv：本批只核、未实现**（明令）—— 结论见 §2 第 4 条，下一批可实现但**不在本批**。
4. **★ argv 通路裁决（本批交付物之一）**：
   * **通路存在且标准**：`kernel/elf64.cpp:757` `e64_build_stack_argv64()`（788-791 依次写 argc/argv[]/0/0 +
     792-805 写 auxv）→ `:1362` exec 路径使用它；入口 GPR 全 0（参数只走栈）；
     `user/lib/crt0.S:26-34` 把 `argc→rdi`、`argv→rsi`、`envp→rdx` 后 `call main`。
     已在用：`user/viewer/viewer.c:449-450`、`user/busybox/bbstart.c:14-17`、`user/drivers/r3drv_start.S:14-15`。
   * **缺的只有两处业务**：`user/apps/notepad.c:651` 是 `int main(void)`；`kernel/explorer64.cpp:2722` 仍调内核
     `notepad64_open64(full)`。
   * **两条既有死代码**：`kernel/gui64.cpp:3774-3781` 的 argv 启动分支 + `app_launch_exec_argv64`（`:3880`）
     **全仓无调用点**（唯一调用点 `:3950` 传 `nullptr`）；`kernel/wl64.cpp:2441-2446` 的 `av_full[1]="--full"`
     也无人读（`user/apps/wlclient.c:133` 是 `main(void)`）。
   * **影响面（下一批实现只动 3 处 + 1 个开关，不碰装载栈/crt0）**：① notepad.c 改
     `int main(int argc,char** argv)` 并在 `argc>=2` 时打开 `argv[1]`；② explorer64 文本双击加分支开关；
     ③ 走既有 `app_launch_exec_argv64`（或直接 `proc64_start_elf64_argv64`）。
     约束事实：`PROC64_PATH_MAX=32`（`kernel/proc64.h:75`，进程路径字段）与 `elf64.cpp:767` 的 **128 B 单参截断**。
5. **`/proc` 契约本批只加了**一个 token：`meminfo` 首行末尾 **` ram=<MiB>`**（`mem_total_ram_64()`，纯追加；
   实测 meminfo 301→309 B）。契约文档已同步。`/proc` 四条事实（11 个固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` /
   单文件 512 B）与"自有 ABI 6/7/8 号也接 /proc"那条新事实**原样留痕、一字未改**。
6. **taskmgr 只读第一版的限制原样留**：无结束进程按钮（进程侧 `kill(62)` 未接）、无滚动、最多 15 行、
   每秒全量重绘、行高固定 20。**本批未动。**
7. **`tests/startmenu64_test.py` 有 3 条过期断言（非本批引入，本批未修）** —— 如实登记：
   ① 「应用真的开了（`[APP] calc opened`）」—— calc 早在 17 批就搬成 `/bin/calc.elf`，这条从那时起就不可能绿；
   ② 「顶部大圆角 24」像素判据；③ 「ESC 第二级 close why=esc」。本轮顺手跑了一次：63 项断言、3 条失败，
   失败项与本批改动无关（本批只动了固定格的**分档**判定）。**不许拿它当已收，也不许改它的期望值来凑绿。**
8. **新表位如实报（本批未动）**：窗口 **6**（第 7 个回落槽 0 = 已知上限）/ surface **12** / SHM **16**。
   本批两个应用在测试里**各开一个**（monitor `slot=0 pos=430,230`、about `slot=0 pos=440,270`），
   同时常驻最多 2 ⇒ **不需要扩表**，无需"扩表单独一批"的前置；但**第 7 个窗口仍会回落槽 0**。
9. **给 ③ 的 VA 余量（本批未动，原样保留）**：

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
10. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
    moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
    「Dock 图标 / 点了不弹窗」本批未抵扣。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本轮只收 ②，③④ 登记不启动。**

1. **下一批继续搬**（顺序仍按 `docs/内核边界与架构规则.md` §2/§3）。可选两条，都在本交接单留了前置：
   * **argv 那一刀（小、收益立刻可见）**：notepad 接 `argv[1]` + explorer 双击分支（§2 第 4 条的 3 处 + 1 开关）。
   * **继续搬窗口应用**：从 gui64 桶里还能整搬的是「回收站」（`desktopops64` 里的窗口，需先看 FS 依赖）；
     `settings64`/`explorer64` 必须**先拆页**再搬，一次搬不完。
2. **每搬一个都要**：队员只交 `user/apps/<name>.c` + `tests/<name>_ev.py` + 依赖面摘要；
   组长独占三处接线 + **一处链接清单**（内核 .cpp 才需要）+ `app64.cpp` 那一行 exec（唯一开关）+ 整构建 +
   端到端 + **单变量反向对照逐个撤**。产物 ≤64 KiB。
3. **回归五套不退化、每套后 `qemu=0`**；`appstore_icon` 有过 78/79 flake，再红**先带 `--keep` 复跑再判**，
   别默认 flake、**不许改判据**。本批 `appstore` 也出现 **1 次 R15b flake**（卸载后 repo list 行竞态），
   复跑 **50/50**，判据未改、如实记录。**M3 站点判据本轮未跑如实留。**

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 **UEFI 固件页表**下的如实降级面，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（当前窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——下滚→滑块下→画面往上；上滚→滑块上→画面往下；
以**拖拽滑块**为基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；
范围是系统**所有**带滚动的面。

---

## 4. 硬纪律

* **组长制继续**：主 Agent = 组长，**独占**枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  **`vimtufiles64.cpp/.h`** / **两个显式链接清单** / **`app64.cpp` 的 `APP_ID_TMGR` 行（不是 monitor 行）**）、
  整构建、QEMU、串口+像素取证、五套回归、提交；队员**只写互不重叠的新文件**，不碰枢纽、不跑构建/QEMU、不提交、**不改期望值**。
* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
  「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**大任务，不混进来。
* **禁止编造串口 / 像素 / PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* 单变量反向对照只能**改这一个应用的注册表行 + 重建**（`app_line.py <app> ring3|builtin` 这类幂等脚本），
  **不退回老镜像**。
* ring-3 三条硬约束：① 缓冲区第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **本批新踩/新用到的三条**：
  1. **搬一个应用 = 往开始菜单第一档塞一个 ELF**，而固定格只有 2×4=8 格 ⇒ 用户装的应用会被挤出去
     （本批 `store_min` 就这么掉的）。改分档判定是"止血"，**扩容要单独一批**（牵动 `THEME64_SM_TILE_*` 与自检常量）。
  2. `/proc` 契约改动要么纯追加 key、要么单独立法；本批的 `ram=` 是纯追加，旧读者不受影响。
  3. 队员交的夹具一律**照抄在跑的** `tests/taskmgr_ev.py` 骨架（本批两个夹具都这么来的，首跑即 13/13、12/12）。
* 老坑（继续守）：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；
  `kernel/app64.cpp` 是 CRLF 而 `.gitattributes` 是 `eol=lf` ⇒ **提交走普通 `git add`**；
  PowerShell 里**不要**给 bash 脚本套管道。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
