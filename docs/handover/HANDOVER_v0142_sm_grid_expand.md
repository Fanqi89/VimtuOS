# HANDOVER v0.14.2 —— 第二十六批（收尾版）：② 开始菜单固定格扩容 8 → 10（6/24 未变）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_ring3_close.md](HANDOVER_v0142_ring3_close.md)（第二十五批）。
> 证据：[M3_SM_GRID_EXPAND_v0142.md](M3_SM_GRID_EXPAND_v0142.md)（影响面表 + 11/11 + 反向 10/11 + startmenu 4 处重立 + 回归 + 镜像）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README 都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`dec44e45`**（代码+夹具+证据文档）+ 本交接单（紧随其后的一个 docs 提交），两者都在 `origin/main` |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（每个 QEMU 步骤后都核过，`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`kernel64_os.bin` **3,795,712 B** |

**② 进度仍是 6/24**（calc · mines · notepad · taskmgr · monitor · about）—— 本批**没有搬新应用**，
只做了"再搬新应用之前"的硬前置：固定格扩容。

**本批三件事**：
1. **扩容**：`2 列 × 4 行 = 8 格` → **`2 列 × 5 行 = 10 格`**，面板高 `420 → 482`（向上长一行，
   底边仍钉在 Dock 上方 11px，网格底到"用户/电源行"的余量保持 64px 不变）。
   **只改 3 处**：`THEME64_SM_TILE_ROWS`、`THEME64_SM_H`、自检 `mask=32`；其余全是派生（见证据文档 §2）。
2. **端到端**：新夹具 `tests/sm_grid_expand_ev.py --expect-cells 10` **11/11 PASS**，
   主判据 G4 = 「用户装的 `/bin/store`」与「已搬的 `/bin/calc.elf`」**同框**。
3. **反向对照**（只撤扩容 + 重建）**10/11**，唯一红的是 G4：8 格时掉出的是
   `builtin:settings` 与 `/bin/calc.elf` ⇒ **"撤扩容 ⇒ 已搬卷程序进不了固定格"确实复现**。

**回归（最终镜像、串行、每步后 `qemu=0`）**：`version64` **8/8** · `store_min` **38/38** ·
`appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
出厂镜像复原复核 `--expect-cells 10` **11/11**。**M3 站点判据本轮未跑**（没动浏览器），如实留。

**`startmenu64_test`（单列，不进五套汇总）**：**63/63 全绿**。
第 1 跑 5 红 = 2 条把旧尺寸写死的过期断言（`h=420` ×2）+ 3 条"点电源按钮没点中"的老 flake 链
（电源二级菜单 → 两级 ESC）；重立那 2 条后 `--keep` 复跑 **63 PASS / 0 FAIL**，flake 未复现、判据一字未改。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **Ctrl+O 面板缺「记事本」= 下一批的独立批次**（本批**没修**，也没设成 PASS 判据）。
   * 面板清单来自 `kernel/session64.cpp` 的 `kApps[]`（9 条），而 `SESS64_APPS_MAX = 9`
     （`kernel/session64.h:30`）< `APP_ID_NOTEPAD = 10`（`kernel/gui64.h:41`）⇒ 表里放不下第 10 个。
   * 功能不受影响（`exp_openwith_commit` 的文本分支按文件 kind 走、不看 app id，
     `kernel/explorer64.cpp:2554-2575`），缺的只是"用户在面板里能挑到记事本"。
   * **属枢纽**（会话应用表 + gui64 的 app id 段）⇒ 必须**单独一批、单独整构建、交反向对照**。
2. **★ 新事实：固定格 10 格，但注册表 **16 条**（`[START64] grid apps=16 cells=10`）** —— 带条件 · 下一批。**
   * 格内只放前 10 条，**第 11..16 条仍只在"全部应用"列表里滚动找**。
   * 也就是说：本批把"再搬应用"的余量从 **0** 提到 **2**（8 格时第 9/10 位就掉；10 格时第 11 位才掉），
     **不是无限**。再往格子里塞 2 条以上就会重新溢出 ⇒ 下次要搬应用时先数 `apps=` 与 `cells=`。
   * 出货顺序实测（10 格）：`/bin/edit | /bin/netd | /bin/store | /bin/viewer | /bin/browser |
     /bin/mp | builtin:term | builtin:mypc | builtin:settings | /bin/calc.elf`（第 11..16 未入格）。
3. **数字快捷键仍然是 1..8**（`startmenu64.cpp` 的 `kDigitApp[8]`，本批**不动**）—— 带条件 · 不排期。
   它是"固定 8 个内置窗口"的兼容键位，**不是**"网格第 N 格"；第 9/10 格没有数字键。
   扩它 = 改用户可见键位，另立一批；已在代码里加注释留痕。
4. **其它 4 个应用没有各自做反向对照** —— 带条件 · 不排期（如实标 **UNVERIFIED**，第二十五批遗留）。
   只有 `monitor` 做过 CLOSE 的单变量反向；`calc/mines/taskmgr/about` 与它同一处同一修法。
5. **`calc` 的循环上限是 6000**（`user/apps/calc.c:264`；其余四个是 200000）—— 如实留。
6. **归属裁决（为什么还是没搬新应用）**：`terminal64`(295 KB) 被 §2 明文卡住
   （"shell 服务协议 `sh64_serve64` 的代列目录在外置前必须先有 ABI 替代"）；
   `settings64`(202 KB)/`explorer64`(244 KB) 一次搬不完 ——「搬半个就是拿部分绿冒充全绿」。
7. **「改回 argv 指定的那个文件」仍未做** —— 带条件 · 不排期（如实留）。
   `/Pictures/notes.txt` 是 root 0:0 0644、登录身份 uid=1000 ⇒ `O_TRUNC` 被 v4 权限模型**如实拒绝**；
   这是权限模型正确工作，**不许让记事本偷偷提权**。
8. **原样留痕（一个字不许删）**：
   * 表位如实报：窗口 **6** / surface **12** / SHM **16**；**第 7 个常驻窗口回落槽 0 = 已知上限**；
     **页表只在 ③ 动一次，本批没碰。**
   * `/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` / 单文件
     `LX64_PROC_MAX = 512 B` ⇒ 逐槽一文件）+ "自有 ABI 6/7/8 号也接 `/proc`"；
     `meminfo` 首行 ` ram=<MiB>` 是第二十三批纯追加（301→309 B）。
   * **taskmgr 只读第一版限制**（无结束进程按钮 / `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）。
   * **notepad 行高固定 20**；`[UI] explorer preview … bytes=` 是**目录项**字节数。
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

9. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` /
   csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   「Dock 图标 / 点了不弹窗」那笔账**不拿本批抵扣**。

---

## 3. 唯一待执行入口（四段顺序钉死，恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做 ②，③④ 登记不启动。**

1. **下一批：Ctrl+O 面板补「记事本」**（§2 第 1 条）—— 用户已定"下一批独立批次"。
   `SESS64_APPS_MAX` 与 `kApps[]` 一起改，**单独整构建 + 交反向对照**
   （反向 = 撤表项，必须复现"面板里又没有记事本"）。夹具 `tests/ctrl_o_text_ev.py` 里
   `[已知缺口]` 那一行打印改为断言（缺陷修好后它才允许变成 PASS 判据）。
2. **再之后才谈搬应用**（terminal / settings / explorer，见 §2 第 6 条）；
   搬之前先看 §2 第 2 条：**格内只剩 2 个余量**（apps=16 vs cells=10），再塞就要重新扩格。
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
* **发版 ≠ 欠账清零**：当前 `dec44e45` 是回归全绿、可回读 sha256 的快照。
  第二十四批那个真缺陷（5 个应用关不掉窗）已在第二十五批修完并验过；本批把"格数"这个前置也做完了。
  剩下的是功能欠账（缺一项/缺一页/缺一格余量）。技术上现在就能发一个如实登记边界的 0.14.2；
  **但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  一直压着那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.*` / `session64.*` / `theme64.h` / `startmenu64.cpp` / 两个显式链接清单 /
  `app64.cpp` 的 `APP_ID_TMGR` 行（不是 monitor 行））、整构建、QEMU、取证、回归、提交；
  **队员只写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照只能**改这一个开关 + 重建**，不退回老镜像。现有开关：
  `text_line.py ring3|builtin`、`close_line.py <app> fixed|buggy`、`app_line.py <app> ring3|builtin`、
  **`sm_grid_line.py expand|shrink`**（本批，三处常量一起切）。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 本批新增的坑**：
  1. **扩容是三个常量同尺子**：`THEME64_SM_TILE_ROWS` + `THEME64_SM_H` + 自检 `mask=32`。
     漏改自检 ⇒ 开机 `[START64] selftest FAIL mask=32`；漏改 H ⇒ 网格压到"用户/电源行"。
  2. **面板底边钉在 Dock 上方 11px ⇒ 格数↑ 必须 H↑**（本批 +62 = 一格 `TILE_H`），
     这样"网格底到用户行"的余量才不会变（仍是 64px）。
  3. **数字快捷键不跟随格数**（`kDigitApp[8]`），别以为扩容了 1..0 就能覆盖 10 格。
  4. **出厂镜像里没有 `/apps/store.lnk`**（它是 store_min 的夹具产物）。夹具若要"用户装的应用"，
     必须自己注入临时副本（`VolumeEdit`，见 `tests/sm_grid_expand_ev.py:inject_store_lnk`）。
  5. **`Edit` 的 `PUT <N:` 是"插在第 N 行之前"**：N 若落在多行调用中间，会把语句劈开
     （本批踩过：`inject_store_lnk` 被插进 `main()` 的 G6 循环里，`py_compile` 报 IndentationError）。
     **插函数一律插在 `if __name__` 之前，插完立刻 `py_compile`。**
  6. **PowerShell 不支持 heredoc**（`<<'PY'` 直接语法错）⇒ 一律 `Write` 成 `.py` 再跑。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；`kernel/app64.cpp` 是 CRLF 而属主 `eol=lf`
  ⇒ 提交走**普通 `git add`**；PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM；
  `Select-Object -First N` 会提前关管道杀掉子进程；字符串里套 `$(...)` 会报
  `IncompleteDollarSubexpressionReference`。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
