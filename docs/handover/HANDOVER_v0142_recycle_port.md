<!-- 本交接单 = docs/handover/HANDOVER_v0142_recycle_port.md（docs/handover/ 里最新那份） -->

# HANDOVER v0.14.2 —— 当前状态（第三十三批「explorer 跨窗口机制裁决批」已收）〔② 进行中 7/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；未打 tag、未发 Release；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[DECISION_v0142_explorer_crosswin.md](DECISION_v0142_explorer_crosswin.md)（本批裁决书，影响面 + 完整接口面 + recycle 复用 + vol 定性）·
> [DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十一批后裁决书，第三十二批的唯一需求源）。

---

## 1. 当前状态

* **HEAD `4b2676e2` = `origin/main`**（写单时点；第三十二批「explorer 前置接口批」已推，交接单单独提交 `4b2676e2`）。
  **本批（第三十三批）= 只读裁决批：0 行代码改动、0 次构建、0 次 QEMU（`qemu=0`）、0 扩表**，只落两份文档（本交接单 + 新裁决书），单独提交。
* 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；**`qemu-system-x86_64` = 0**；已发布附件与软件库仓库未动。
* 工作区只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）。
* 四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，7/24）** → ③ 地址空间 → ④ 页面滚轮。
* **② 7/24**：calc · mines · notepad · taskmgr · monitor · about · recycle（本批没搬任何应用）。
* **③④ 只登记未启动**；**页表只在 ③ 动一次**。
* **第三十三批「explorer 跨窗口机制裁决批」刚收（只读，0 代码）** —— 5 类跨窗口机制逐条裁决（详见裁决书）：
  1. **跨窗口残影（拖拽幽灵）= 0 新 ABI**：幽灵做成**第二张裸 wl surface**（`15 create` + `28 set_decor(0)` + `17 damage` + `18 commit` + `27 move`；z 序 = surface id 升序；`set_decor(0)` → `wl64.cpp:1756-1763` 走 `dock64_ext_del64` = **不进 Dock 运行项** 已核）；
     **硬前提**：`/bin/wm` 的 `wm_hit`（`wm.c:716-728`）只滤 `V64_WM_CONTENT`（`wl64.cpp:1543` 裸面也有）、槽表 `wm.c:1030-1058` 收全部 12 槽 → **不改 wm_hit，幽灵会吃点击**；占 1 个 `WL64_MAX_SURFACES64=12` 槽（不扩）。
  2. **拖放落点 + 4. 桌面落点 = 同一块缺口 → 需新接口：ABI 54 同号加 `op=4 lookup` + `op=5 drop_file`**（+ `op=6 to_recycle` 带条件）；helper 3 参 → 4 参（`case 54` 传 `r->r10`，照 case 56 前例；op 0..3 忽略 a4 → 逐字节不变）；
     **新单变量开关 `EXPLORER_CROSS64_CHANNEL`**（建议 `desktopops64.h`，只门控 `op>=4`；off → `deny 54+op` + `-38`；`RVIRT64_CHANNEL`/op 0..3/55/56/12/21 不动）；**源卷改入参**（现 `desktopops64.cpp:869 (void)letter;` + `:874 fs64_current_vol64()` = 串卷缺陷）；**不扩表**（`DESKOPS_MAX_ITEMS=16` 满 → 如实 `-28`）。
     ★ 实测语义缺口：`explorer64.cpp` 全文件 **0 处** `recycle_hit|recycle_add` → 拖到回收站图标上在 explorer 眼里 = 桌面空白 → 搬 `add_file64` 把文件**搬到桌面**（不是进回收站）；回收站落点只在 `gui64.cpp:4409/4440` 接的 → `op=6 to_recycle` 带条件登记。
  3. **鼠标捕获 = 0 新内核 ABI；洞在 `/bin/wm`**：内核已有 ABI 12 的 CAPTURE/RELEASE、`26 wl_seat_post` 投任意 pid、`21 dispatch` 放行 `surf=0`；`wm.c:1407` 纯命中路由（`wm_hit` `wm.c:716-728`）→ 出窗即丢 → 在 `wm.c` 加「抓取者」状态（`g_grab_*`，DOWN 命中记、MOVE/UP 无条件投该 pid、UP 清；打点 `[WM] grab`；源码开关 `WM_GRAB64`）。
  4. （= #2）
  5. **USB 热插拔推送 = 0 新 ABI 号**：新 wl 控制事件类型 **9** `WL64_EV_VOLUME64`（type 1..6 输入 / 7 CLOSE / 8 RESIZE → 9 空；`wl64.cpp:1369-1374` 对 `type>=7` 已放行：不命中、不碰焦点、`surf=0`）；发送点 = `usb64.cpp:1636` rescan 之后调新 `wl64_broadcast_volume64(code,letter)`（遍历 surface 表 ≤12、按 pid 去重、`proc64_evq_of64` + `ev64_push64`）；现有 ring-3 应用对未知 type 一律 continue（`recycle.c:823-843` 已核）；降级备选 = 轮询 ABI 55 op=2/op=3（0 新接口，只能看见可浏览卷，登记）。
  * **完整接口面（下一批「explorer 跨窗口接口批」规格）= 裁决书 §3**（op=4 24 B 记录 / op=5 入参与 errno 面 / op=6 带条件 / 事件 9 字段 / 广播函数 / wm 抓取 + 命中排除 / 幽灵第二 surface）。
  * **接线/契约影响面（实测，旧数更正）**：`[UI] explorer` **83 处**（82 行、36 subcmd；**旧说 165 作废**；`[UI]` 全文件 85）· 另 `[UI] exp layout` ×2 · `[EXPL] selftest` ×2 · `[APP] mypc opened/closed/reset` ×3（`:4623/:4513/:4640`）· 内核调用者 **8 文件 / 10 符号**（旧说 5 个）+ 死导出 4 个 · `tests/status_report.py` **52 处 / 10 个 cap**（含 `:1549` 字面钩子 `app_mypc_open64() { explorer64_open64`）· tests 16 文件 171 处 grep `[UI] explorer` / 14 文件 25 处 grep `[APP] mypc` · `taskmgr` 已无逐窗列表只剩计数（`taskmgr64.cpp:23-33`）· Dock 走 ext 项（`wl64.cpp:1757` → `gui64.cpp:1929`，app=0）· session 不存 ring-3 窗。
  * **空号**：int 0x80 switch 实占 1..36 + 48..56 → **下一个空闲号 37**（37..47 共 11 个）；wl op 同号空间 → 下一个 37；Linux 表最大 1038 → 私有下一个 1039；事件 type 下一个 9。
* **`vol_switch_ev --expect on` 35/36 红点本批已定性**（详见裁决书 §5）：红的是第 11 条判据 `on：探针 VP55 list rc=2 letters=CD`（`tests/vol_switch_ev.py:176-177`）；
  失败轮 `scratch\rc31_vol_on_3.log:20`（同日志 `:19` `[VOL64] list n=2 cap=8 letters=C,D` 命中、`:21` `VP55 recy rc=3` 命中、`:50` `checks=36 ok=35 failed=1`、`:2` LoadPercentage=20）；复跑 `rc31_vol_on_3b.log:20` 命中、`36/36`（LoadPercentage=0）。
  **定性（有强证据、结构性）**：这条探针行是全 ON_SEQ 里**唯一由 4 次 printf=4 次 write 拼出来的行**（`volprobe.c:56-64` + `stdio.c:154-159` 每 printf 前 flush）→ 内核 TTY 串口 `syscall64_serial_linewise64`（`syscall64.cpp:846-868`）**按 chunk 成行**、锁随 chunk 释放 → PIT 250 Hz 可抢占、别的任务整行插进来 → `C`/`D` 被隔开正则即不匹配；其余 18 条 ON_SEQ 串全是单次 printf（整行原子）。**不是判据缺陷、不是像素/焦点/首帧类**；期望值从未改过（`git log --follow tests/vol_switch_ev.py` 只有 `29c437f3` 新建）。
  **UNVERIFIED**：失败轮串口原字节（插了哪行 / 是否丢字节）——失败轮无 `--keep`，`%TEMP%\vimtu64_vol55_on04g_6n` 已被 `shutil.rmtree`（`vol_switch_ev.py:815-818`）删掉；`seg=5596 vs 5471 B` 只当弱旁证。**判据一字未改**。
* **证据**（本批无新串口/像素日志 = 0 QEMU；全部 file:line + 4 份只读子智能体报告）：
  scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`：
  `delegations/call_00_5i42U5PCrE813t4uwbLP9607/report.md`（5 类机制实现）· `delegations/call_01_CLKWHZjKnqfzMVKjebLB4286/report.md`（接线契约 + recycle 复用）·
  子智能体 `3ef82cde`（vol 红点定性，回执在会话）· `2d714a1e`（号段与原语，回执在会话）。
* 第三十二批（上一批，已收）证据留档不变：整构建 4 次 EXIT=0（`build33_1_on.log` … `build33_4_on_restore.log`）· 验收 **on 47/47**（`exp33_on_final2.log`）· **off 50/50**（`exp33_off3.log`）· 复核 `vol_switch 36/36` · `recycle_virt 66/66` · `ghost_drag 35/35` · `recycle_ev ring3` 首跑 122/123（P3-b 像素红）→ `--keep` 123/123 · 五套 8/38/79/50/137 · `QEMU_LEFT=0` · M3 站点判据未跑、`startmenu64_test` 单列未跑（如实留）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **`FD64_PATH_MAX 64→128` 属扩表不批**（本批未动）；**`FD64_DIR_CACHE=64` 未扩**（`/bin` 103、`/tcc/include` 95 是靠
   ABI 56 的不透明游标翻页解的，**不是**把缓存加大）—— 带条件 · 下一批。
2. **`explorer64.cpp` 4815 行 / ≈48 符号 / 5 类跨窗口机制 —— 本批已逐条裁决（只读，接口未实现）**：
   下一批 = 「explorer 跨窗口接口批」（裁决书 §3 完整规格：ABI 54 op=4/5(+6 带条件) · 事件 type 9 + `wl64_broadcast_volume64` · 幽灵第二 surface 用法）
   + 「`/bin/wm` 小批」（抓取者 + `wm_hit` 排除裸面）；**接口批收口后**才轮到 `user/apps/explorer.c`，且须同批改
   `app64.cpp:1284` 自检字面断言（`builtin:mypc` → `fail|=4`）+ `status_report.py` 10 个 cap 的扫描面口径 + 83 处 `[UI] explorer` 等打点逐字保留。
   ★ **接口齐了不等于 explorer 可搬**（不搬半个）—— 带条件 · 下一批。
3. **`vol_switch_ev --expect on` 35/36 红点 = 本批已定性（结构性，非判据缺陷；逐字节 UNVERIFIED）** —— 带条件 · 下一批：
   `--expect on --keep` 同镜像连跑 3 次 + 只读后处理（grep `VP55 list rc=` 看断行/插行）；可选修复 = `volprobe.c:56-64` 4 次 printf 合成 1 次（**修复项需批**，判据一字不改、off 32/32 不受影响）。
   **别默认 flake、别改判据**。
   **`recycle_ev --expect ring3` 首跑 122/123**（唯一红 `P3-b 像素：行文字带暗像素 < 40`，实测 220；同帧 P3-a=483）→ 同镜像 `--keep` 复跑 **123/123** → 只登记（**判据一字未改**；带条件 · 下一批）。
4. **`fs64.cpp:441` 把 vfs 的 -13 折成 -1（VimtuFS2 目录缺 `r` 给 -5 EIO、FAT/ISO 才 -13）＝ ABI 56 如实边界**
   （`syscall64.h` / docs 已标；与 ABI 50 dir_open 的 -13 口径不同；判据不碰这条）—— 带条件 · 下一批。
   另：`dir_page` 每次调用都从 0 重数 `total`（O(N²) 量级）；记录区逐字段语义（mtime 值 / kind 三态 / size 与盘上逐条一致）
   **未逐条比对**；`[DIR64P] page … rc=-` 不打 errno 数字 —— 带条件 · 下一批。
5. **登记备选（本批裁决：不批）**：`wl_pointer_grab`（#3 备选）· `wl_surface_overlay_damage`（#1 备选）· ABI 54 `op=6 to_recycle`（带条件）·
   `op>=7 remove_file`（无判据）· USB 轮询降级（0 新接口）· ISO mtime 恒 0 修复（另立）· `FD64_PATH_MAX 64→128` 与一切扩表（§5 清单）。
6. **已登记 pre-existing（不修）**：**`sc64_volume64` op=1/2 的 `(int)a2`/`(uint32_t)a3` 忽略高 32 位截断**仍在（op=3 与 56 按 64 位比，**未复制该缺陷**）；
   **sigdemo 偶发内核 PANIC（1/5，同镜像复跑即过）**（`sig64_copy_to_user64` 只校验用户窗口范围、不查页可写 → 内核态 #PF；桌面之前，与通道无关）；
   **两条未定因**（字体墙钟 `_subset_fonts.py:217` / `stop_vm` kill 未 reap）；**② 剩 17 项挡点原样留**
   （终端 `sh64_serve64` 替代 / 我的电脑 explorer 待接口批 / 设置 202 KB / dockmenu 弹层无窗口 / hwui 非窗口·进安装内核 /
   附录 A 壳级件 startmenu64·panels64·desktopops64·gui64·locklogin64）—— 只登记不修 / 带条件 · 下一批。
7. **已收的别倒退**：ABI 54 off 反向 **44/44**（`fe986455`）· **kind=0 拖进回收站已由 ghost drag 修好，现为主判据（不许再写成未修）** ·
   **回收站 ring3 反向 125/125** · `recycle_ev ring3` **123/123** · `rvirt` **66/66** · `ghost` **35/35** · `vol` **36/36**；
   **第三十二批已收**：ABI 55 op=3 · ABI 56 `dir_page` · 路径 UTF-8/空格（on 47/47）、反向对照 off 50/50（单变量只撤三个面，`kernel/fd64.h:96 EXPLORER_PREP64_CHANNEL`）。
8. **原样留（真值，不再改口径）**：表位 **6/12/16** 与**第 7 个回落槽 0**；注册表真值（`kBuiltinApps64` **12** / 出厂 **15** /
   `[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk` / **10 格满** /「余量 2」是 8→10 扩容增量 / **搬 `APP_ID` 行不改 bucket 不占格**）；
   `/proc` 四条事实、taskmgr 只读第一版限制、notepad 行高 20、VA 余量表（**wl 窗 24 MiB 已用满** / **到 KPTI 余 904 MiB**）；
   qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` /
   10 Tab×1 MiB / sina 302、**4 个应用无各自反向对照（UNVERIFIED）**、`calc` 循环上限 6000、数字快捷键 1..8→10 另立一批、
   terminal/settings 未动、「双击的文件能存回去」受权限语义约束未做（不许提权）、**「Dock 图标 / 点了不弹窗」不抵扣**、
   **根索引 `HANDOVER.md` 只登记不修**。
9. **不扩表清单（本轮一个都没动；要动须另立小批并写清增量）**：`DRV64_MAX_ENTRIES=24` · `VFS64_SLOT_MAX=4` · `VOL64_LIST_MAX64=32` ·
   `FD64_DIR_CACHE=64` · `FD64_DIRC_MAX=4` · `FD64_OPEN_MAX=64` · `FD64_MAX=32` · `FD64_PATH_MAX=64` · `FD64_NAME_MAX=32` ·
   `WL64_MAX_SURFACES64=12` / `WL64_MAX_SLOTS64=6` / wl 映射窗 24 MiB · `DOCK_EXT_MAX=12` / `DOCK_RUN_MAX=16` ·
   `kBuiltinApps64` 12 行 · `THEME64_SM_TILE_COLS×ROWS=2×5=10` · `SESS64_APP_ID_MAX=10` · `APP_ID_*` 0..10 满号 ·
   `MAX_WINS=16` · `WM_MAX_SURF=12` · `DESKOPS_MAX_ITEMS=16` · `DESKDIR_MAX=24` · `DESKOPS_LINK_PATH_MAX=128`。

---

## 3. 唯一待执行入口（恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（7/24）** → ③ 地址空间 → ④ 页面滚轮。

**下一刀 = 立「explorer 跨窗口接口批」（按裁决书 §3 完整规格，整构建 + 单变量反向对照 + 端到端 + 复原 + 五套回归）**：
1. ABI 54 同号加 `op=4 lookup`（24 B 记录 kind/idx/x/y/w/h）+ `op=5 drop_file(letter|is_dir, xy, path)`（源卷=入参）+ 新 `EXPLORER_CROSS64_CHANNEL` 开关（`cross_line.py on|off`）+ `[RV64] lookup|drop_file` 打点 ≤96 行；`op=0..3` 逐字节不变；`op=6 to_recycle` 带条件（有判据才做）。
2. wl 事件类型 9 `WL64_EV_VOLUME64` + `wl64_broadcast_volume64`（`usb64.cpp:1636` 之后发；`wl_dispatch` 0 行改）。
3. `/bin/wm` 小批：`wm_hit` 加 `V64_WM_DECOR` 判据（裸面不命中）+ 抓取者状态 + `WM_GRAB64` 开关（user-space，自测/串口打点 `[WM] grab`）。
4. 端到端取证（探针或新 ev 用例）+ 反向对照（各开关 off 只撤本批面）+ 复原出厂态 + 五套回归。
★ **不硬啃 4815 行、不搬半个、不扩表**；**接口批收口后**才轮到 `user/apps/explorer.c`（还须同批改 `app64.cpp:1284` 自检断言 + `status_report.py` 10 cap 口径 + 83 处 `[UI] explorer` 等打点）。
★ 顺手项：`vol_switch_ev --expect on --keep` 连跑 3 次补逐字节证据（不改判据；可选 `volprobe.c` 4 printf 合 1 需批）。
**③④ 各自单独整构建、登记不启动**（③ 不是「添加」而是**补 UEFI 降级面**、**已有 KPTI 双页表不重做**、**跨地址空间递东西的四处
——零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool`——全要重验**；④ 只写「**滚轮方向 = 拖右侧滑块的方向**」、
**拖拽当基准**、**逐面实测只改反了的面**、**不全局翻符号**、范围 = 系统所有带滚动的面）。
接线照旧：`build64.sh` → `kernel/app64.cpp` 注册表行 → `tools/fontdemo_pack_win.py`；整构建 → 端到端 → 单变量反向对照 → 复原出厂镜像。

---

## 4. 发版口径

* **`v0.14.2` 只是批次名**；版本真源仍 `build64.sh:106` = `"0.14.1"`。
* **不打 tag、不发 Release、不碰已发布附件、不动软件库仓库（VimtuOS-Software）**是每批硬纪律。
* **发版 ≠ 欠账清零**：当前快照技术上可发一个如实登记边界的 0.14.2；但**用户没明确说发就不发，别动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* **每段单独整构建、QEMU 独占串行**，失败保持当前可用镜像。
* **组长制**：主 Agent 独占枢纽集成 / 构建 / QEMU / 取证 / 回归 / 提交；**队员只做只读核查 / 出互不重叠的新文件**，不跑构建/QEMU、不提交。
* **跨构建字节不可复现** → 改前/改后一律**串口/像素功能判据**，**不拿内核镜像字节/CRC 或「余量 N B」打印当证据**。
* **起跑与回归前各报一次宿主负载**，高就等空闲；**flake 纪律**：再红先带 `--keep` 复跑再判，别默认 flake、不改判据；`startmenu64_test` 单列不进五套汇总。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* 单变量反向对照开关清单：`text_line.py` · `close_line.py` · `app_line.py` · `sm_grid_line.py` · `ow_np_line.py` ·
  `rvirt_line.py on|off`（`kernel/syscall64.cpp:3724`）· `vol_line.py on|off`（`syscall64.cpp:3804` 的 `VOL64_CHANNEL`）·
  `ghost_line.py on|off`（`kernel/desktopops64.h:46`）· `rc_line.py ring3|builtin`（`kernel/app64.cpp:536`）·
  `expif_line.py on|off`（`kernel/fd64.h` 的 `#define EXPLORER_PREP64_CHANNEL`）。
  （下一批计划新增：`EXPLORER_CROSS64_CHANNEL` / `cross_line.py`、wm 的 `WM_GRAB64`、`explorer_line.py` —— **尚未存在，别当成已有**。）
* ring-3 三条硬约束：① 0..24 行标题栏、内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 commit + `wl_display_dispatch` 不上屏；
  产物 **≤64 KiB**（大映像 ELF 走 `kernel/elf64.cpp` mode 1/2，先例 viewer）——explorer 走大映像，**不受 64 KiB 门**。
* 终端的 `run` 有两条路：**带参数/带重定向** 走 `term_run_redir64`（退出后打 `[TERM] run redir path=… out=… rc=…`）；
  **不带参数** 走 `app64_run_any64`（只打 `[TERM] cmd run ok`）—— 探针验收统一 `run <path> <哑参数>` 拿收尾见证。
* `mkdir(83)` 是 **Linux 号段**（`__v64_syscall(83, …)`，syscall 指令），**int 0x80 没有 case 83**（落到 default 返回 -1）。
* `CRLF` 文件清单（用 `scratch/edlines.py` 保行尾）：`kernel/app64.cpp` · `kernel/syscall64.cpp` · `kernel/usermode64.h` ·
  `tests/deskfolder64_test.py` · `tests/desktopops64_test.py`；其余 edited 文件为 LF。
* 附的 **GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚与 api-docs 链接都是解析失败或过期快照，只作背景、不作现状**。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
