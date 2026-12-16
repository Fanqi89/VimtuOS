<!-- 本交接单 = docs/handover/HANDOVER_v0142_recycle_port.md（docs/handover/ 里最新那份） -->

# HANDOVER v0.14.2 —— 当前状态（第三十二批「explorer 前置接口批」已收）〔② 进行中 7/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；未打 tag、未发 Release；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十一批后裁决书，第三十二批的唯一需求源）。

---

## 1. 当前状态

* **HEAD `4c69469c` = `origin/main`**（第三十二批「explorer 前置接口批」已推；`git push` 被挡 → 走 Git Data API 兜底，三处 sha MATCH 才 PATCH，本轮 RESULT=OK）。
* 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；**`qemu-system-x86_64` = 0**；已发布附件与软件库仓库未动。
* 工作区只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）。
* 四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，7/24）** → ③ 地址空间 → ④ 页面滚轮。
* **② 7/24**：calc · mines · notepad · taskmgr · monitor · about · recycle（本批没搬任何应用）。
* **③④ 只登记未启动**；**页表只在 ③ 动一次**。
* **第三十二批「explorer 前置接口批」刚收（`4c69469c`）** —— 只开接口、**不搬 explorer、不扩任何表**：
  1. **ABI 55 加 `op=3 info(sel, out_va)`**：盘符表一条的 **48 B 定长**数值记录（letter/fskind/skip/flags/slot/fatvol/vol/
     disk/part/start_lba/sectors/total_kb/free_kb）；sel = 表下标 0..23 或盘符字母 `'A'..'Z'/'a'..'z'`；**按 64 位比不截断**；
     `-2/-22/-14/-38`；同号加 op、**op 0/1/2 逐字节不变**；打点 `[VOL64] info idx=<i> sel=… letter=… fskind=… skip=… total_kb=… free_kb=…`（≤96 行）。
  2. **ABI 56 `dir_page(path, out, cap, cursor)`**（getdents **续读通道**）：按游标转发既有
     `fs64_list64(-1=当前卷, path, &one, 1, &cursor)`（0 行 FS 代码）；16 B 页头 `{total,got,next,bytes}` +
     与 ABI 51 逐字节同构的记录区；>0=字节数 / 0=EOF（不写任何字节）/ -errno；**不扩 `FD64_DIR_CACHE=64` / `FD64_DIRC_MAX`**；
     **ABI 50/51/52 一行不动**（旧 64 条封顶照旧）；打点 `[DIR64P] page path=… rc=… total=… got=… cursor=in->out`。
  3. **`fd64_norm_path64` 接受 UTF-8 多字节(≥0x80) 与空格(0x20)**（仍拒控制字符 <0x20/0x7F；只有 `\t \r \n` 仍是空白终止符；
     与 vfs64 的 `name_utf8_ok64` 同一口径）。★ **已核：独立于 `FD64_PATH_MAX 64→128`**（cap 由调用方给、只改「哪些字节算名字」、
     净长上限仍 62 B）；**`FD64_PATH_MAX` 未动（属扩表不批）**。
  4. **单变量反向对照开关 = `kernel/fd64.h` 的 `#define EXPLORER_PREP64_CHANNEL 1`**（`scratch/expif_line.py on|off` 只改这一行）：
     `0` = **只撤本批三个面**（op=3 → deny 55 + -38；case 56 → deny 56 + -38；norm_path 回 `#else` 旧字节白名单）；
     `VOL64_CHANNEL` / `RVIRT64_CHANNEL` / ABI 50/51/52 不受影响。
  5. 新文件：`user/apps/expprobe.c`（探针，**不进系统卷/内核**；build64.sh 只产 `build64/expprobe` 12,368 B）·
     `tests/explorer_prep_ev.py`（验收，`--expect on|off --keep`）；build64.sh 探针块（与 volprobe 块同构）；
     `docs/应用层与系统调用说明.md` 追加「explorer 前置接口批」一节。
* **证据**（scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`）：
  * 整构建 4 次全 EXIT=0：`build33_1_on.log` · `build33_2_off.log` · `build33_3_off_final.log` · `build33_4_on_restore.log`（**复原出厂 on**）。
  * 探针单独重编 2 次（`rebuild_expprobe.sh` = 从 build64.sh 原样抽出 expprobe 块，同一组 clang/ld/自检；内核/镜像不动）：
    ① mkdir(83) 走 `__v64_syscall(83)`（Linux 号段；int 0x80 无 case 83 → -1）；② EOF 哨兵 `untouched` 与 rc 无关。
  * 验收：**on 47/47**（`exp33_on_final2.log`，build #4 复原 on，133 s）· **off 50/50**（`exp33_off3.log`，build #3 off + 重编探针，137 s）。
    中间过程如实留：`exp33_on.log` 41/44 → `exp33_on2.log` 44/44 · `exp33_off.log` 46/46 · `exp33_off2.log` 48/50 → `exp33_off3.log` 50/50。
  * on 关键数：`/bin`（→`/usr/bin`）**103** 条、`/tcc/include`（→`/usr/lib/tcc/include`）**95** 条 —— 与**宿主独立解析**
    （`tools/tcc_pack_win.py` 的 `_entries`）一致；`parsed==103/95`；**old64 仍 64**（两处 items=64）；`EP56 rec … name=shell.bin`（∈ 宿主目录表）·
    `EP56 eof … rc=0 untouched=1` · `EP56 info span rc=0 tail=1` · idx0=ESP(skip=1) · idx1=C:(fskind=1 flags=37 total_kb=28376 free_kb=2030
    slot=0 vol=0) · idx2=D:(fskind=2 flags=3B fatvol=0 vol=4) · n=3 · 越界 idx=3 deny nr=55 arg=…0003 + rc=-2 · `badsel`(99='c') 按字母收 rc=0 ·
    `wide` -22 · `absent` -2 · `badptr` -14 · `EP56 cjk mkdir rc=0` → `diropen rc=3 items=0` → `write rc=7 readback rc=7 data=cjk-ok` ·
    `ctl rc=-22` · FAT32 LFN：`diropen rc=<fd> items=1 first=IN.TXT` · `marker rc=3 bytes=12` · `done=0` ·
    `[FD64] selftest PASS`（PASS=2 FAIL=0）· 像素 row-0 矩形 442×24 暗像素 **321**（≥40）·
    宿主 `/Recycle/ep_mark.txt`=`expprobe-56\n`（12 B）· `/tmp/ep新建/f.txt`=`cjk-ok\n`（7 B）。
  * off（只撤三个面）：op=3 全 -38（`deny nr=55 arg=0000000000000003` 共 **8 条**）· 56 全 -38（`deny nr=56` 共 **11 条**）·
    **无 `[VOL64] info`、无 `[DIR64P] page`** · op 0/1/2 照旧（cur=67、switch D/C rc=0）· ABI 50/51/52 照旧（old64=64）·
    UTF-8 `diropen -22`、写入 rc=-1、宿主 `/tmp/ep新建/f.txt`=None · FAT 空格 `diropen -2`（旧尺子截成 "/NEW"）· `ctl -22` ·
    `mkdir rc=0` · `[FD64] selftest PASS`（`#else` 旧规则）· 像素 321≥40。
  * 复核（`reg33_summary.log`，LOAD_BEFORE=39）：`vol_switch_ev` **36/36** · `recycle_virt_ev` **66/66** · `ghost_drag_ev` **35/35** ·
    `recycle_ev ring3` 首跑 122/123（唯一红 P3-b 像素）→ `--keep` 复跑 **123/123**（795 s）。
  * **五套回归**：version64 **8/8** · store_min **38/38** · appstore_icon **79/79** · appstore **50/50** · viewer64 **137/137**；
    **`QEMU_LEFT=0`**；**M3 站点判据未跑**、**`startmenu64_test` 单列未跑**（如实留）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **`FD64_PATH_MAX 64→128` 属扩表不批**（本批未动）；**`FD64_DIR_CACHE=64` 未扩**（`/bin` 103、`/tcc/include` 95 是靠
   ABI 56 的不透明游标翻页解的，**不是**把缓存加大）—— 带条件 · 下一批。
2. **`explorer64.cpp` 4815 行 / ≈48 符号无等价物 / 5 类跨窗口机制**（跨窗口残影 · 拖放落点 · 鼠标捕获 · 桌面落点 ·
   USB 热插拔推送）须单列 —— 原样留（带条件 · 下一批）。★ **接口齐了不等于 explorer 可搬**（不搬半个）。
3. **`vol_switch_ev --expect on` 首跑 35/36 红点未定性**（本批复核 36/36；**别默认 flake、别改判据**）；
   **`recycle_ev --expect ring3` 本批复核首跑 122/123**：唯一红 `P3-b 像素：行文字带暗像素 < 40`（实测 220；同帧 P3-a=483）→
   同镜像 `--keep` 复跑 **123/123**（P3-b band=0、P3-a=326）→ 只登记（**判据一字未改**；带条件 · 下一批）。
4. **`fs64.cpp:441` 把 vfs 的 -13 折成 -1（VimtuFS2 目录缺 `r` 给 -5 EIO、FAT/ISO 才 -13）＝ ABI 56 如实边界**
   （`syscall64.h` / docs 已标；与 ABI 50 dir_open 的 -13 口径不同；判据不碰这条）—— 带条件 · 下一批。
   另：`dir_page` 每次调用都从 0 重数 `total`（O(N²) 量级）；记录区逐字段语义（mtime 值 / kind 三态 / size 与盘上逐条一致）
   **未逐条比对**；`[DIR64P] page … rc=-` 不打 errno 数字 —— 带条件 · 下一批。
5. **`sc64_volume64` op=1/2 的 `(int)a2`/`(uint32_t)a3` 忽略高 32 位截断**仍在（本批 op=3 与 56 按 64 位比，**未复制该缺陷**）；
   **sigdemo 偶发内核 PANIC（1/5，同镜像复跑即过）**（`sig64_copy_to_user64` 只校验用户窗口范围、不查页可写 → 内核态 #PF；桌面之前，
   与通道无关）；**两条未定因**（字体墙钟 `_subset_fonts.py:217` / `stop_vm` kill 未 reap）；**② 剩 17 项挡点原样留**
   （终端 `sh64_serve64` 替代 / 我的电脑 explorer 待机制裁决 / 设置 202 KB / dockmenu 弹层无窗口 / hwui 非窗口·进安装内核 /
   附录 A 壳级件 startmenu64·panels64·desktopops64·gui64·locklogin64）—— 只登记不修 / 带条件 · 下一批。
6. **已收的别倒退**：ABI 54 off 反向 **44/44**（`fe986455`）· **kind=0 拖进回收站已由 ghost drag 修好，现为主判据（不许再写成未修）** ·
   **回收站 ring3 反向 125/125** · `recycle_ev ring3` **123/123** · `rvirt` **66/66** · `ghost` **35/35** · `vol` **36/36**；
   **本批新增已收**：ABI 55 op=3 · ABI 56 `dir_page` · 路径 UTF-8/空格（on 47/47）、本批反向对照 off 50/50（单变量只撤三个面）。
7. **原样留（真值，不再改口径）**：表位 **6/12/16** 与**第 7 个回落槽 0**；注册表真值（`kBuiltinApps64` **12** / 出厂 **15** /
   `[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk` / **10 格满** /「余量 2」是 8→10 扩容增量 / **搬 `APP_ID` 行不改 bucket 不占格**）；
   `/proc` 四条事实、taskmgr 只读第一版限制、notepad 行高 20、VA 余量表（**wl 窗 24 MiB 已用满** / **到 KPTI 余 904 MiB**）；
   qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` /
   10 Tab×1 MiB / sina 302、**4 个应用无各自反向对照（UNVERIFIED）**、`calc` 循环上限 6000、数字快捷键 1..8→10 另立一批、
   terminal/settings 未动、「双击的文件能存回去」受权限语义约束未做（不许提权）、**「Dock 图标 / 点了不弹窗」不抵扣**、
   **根索引 `HANDOVER.md` 只登记不修**。

---

## 3. 唯一待执行入口（恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（7/24）** → ③ 地址空间 → ④ 页面滚轮。

**下一刀 = explorer 5 类跨窗口机制逐条裁决（不是搬 explorer）**：交**影响面** + **最小接口面** + **哪些可复用 recycle 同款接线**
（对象 = 跨窗口残影 · 拖放落点 · 鼠标捕获 · 桌面落点 · USB 热插拔推送，以及 session 恢复 / taskmgr 窗口列表 / Dock 运行项 /
`gui64` 的 `APP_ID_MYPC` 特例 / `tests/status_report.py:1549` 契约 / `[UI] explorer *` 165 处打点契约 / 5 个内核调用者 / 死导出 4 个）。
★ **不硬啃 4815 行、不搬半个、不扩表**，**需新接口就登记下一批**；**顺手给 vol 35/36 红点补定性**（别默认 flake、别改判据）。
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
  **`expif_line.py on|off`（`kernel/fd64.h` 的 `#define EXPLORER_PREP64_CHANNEL`）**。
* ring-3 三条硬约束：① 0..24 行标题栏、内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 commit + `wl_display_dispatch` 不上屏；
  产物 **≤64 KiB**（大映像 ELF 走 `kernel/elf64.cpp` mode 1/2，先例 viewer）。
* 终端的 `run` 有两条路：**带参数/带重定向** 走 `term_run_redir64`（退出后打 `[TERM] run redir path=… out=… rc=…`）；
  **不带参数** 走 `app64_run_any64`（只打 `[TERM] cmd run ok`）—— 探针验收统一 `run <path> <哑参数>` 拿收尾见证。
* `mkdir(83)` 是 **Linux 号段**（`__v64_syscall(83, …)`，syscall 指令），**int 0x80 没有 case 83**（落到 default 返回 -1）。
* `CRLF` 文件清单（用 `scratch/edlines.py` 保行尾）：`kernel/app64.cpp` · `kernel/syscall64.cpp` · `kernel/usermode64.h` ·
  `tests/deskfolder64_test.py` · `tests/desktopops64_test.py`；其余 edited 文件为 LF。
* 附的 **GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚与 api-docs 链接都是解析失败或过期快照，只作背景、不作现状**。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
