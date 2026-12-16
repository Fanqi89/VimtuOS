<!-- 本交接单 = docs/handover/HANDOVER_v0142_recycle_port.md（docs/handover/ 里最新那份） -->

# HANDOVER v0.14.2 —— 当前状态（第三十二批「explorer 前置接口批」之后）〔② 进行中 7/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；未打 tag、未发 Release；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十一批后裁决书，本批的唯一需求源）。

---

## 1. 当前状态

* **本批 = 第三十二批「explorer 前置接口批」**：父提交 `0e7baafd`（裁决批 = 原 origin/main）；本批提交后 HEAD = origin/main
  （`git push` 被挡时走 Git Data API 兜底：三处 sha MATCH 才 PATCH）。
* 版本真源仍 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；**`qemu-system-x86_64` = 0**；
  镜像：`sysdisk.img` 45,740,544 B · ISO 100,710,400 B · `kernel64_os.bin` 3,812,480 B（出厂 on）。
* 工作区只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）。
* 四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，7/24）** → ③ 地址空间 → ④ 页面滚轮。
* **② 7/24**：calc · mines · notepad · taskmgr · monitor · about · recycle（**本批没搬任何应用**）。
* **③④ 只登记未启动**；**页表只在 ③ 动一次**。
* **本批做了什么**（按 [DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md) 逐条落地；
  **只开接口、不搬 explorer、不扩任何表**）：
  1. **ABI 55 加 `op=3 info(sel, out_va)`**（盘符表一条的 **48 B 定长数值记录**；sel = 表下标 0..23 或盘符字母
     `'A'..'Z'/'a'..'z'`；**按 64 位比不截断**；`-2/-22/-14/-38`；同号加 op、**op 0/1/2 逐字节不变**；
     打点 `[VOL64] info idx=<i> sel=<下标|字母> letter=<L|-> fskind=<n> skip=<n> total_kb=<n> free_kb=<n>` ≤96 行）。
     `kernel/syscall64.h` 55 号段 + `kernel/syscall64.cpp` 的 `sc64_volume64` 新分支。
  2. **ABI 56 `dir_page(path, out, cap, cursor)`**（getdents **续读通道**：按游标转发既有
     `fs64_list64(-1=当前卷, path, &one, 1, &cursor)`，**0 行 FS 代码**；**不扩 `FD64_DIR_CACHE=64` / `FD64_DIRC_MAX`**；
     **ABI 50/51/52 一行不动**（旧 64 条封顶语义照旧）；16 B 页头 `{total,got,next,bytes}` + 与 ABI 51 逐字节同构的记录区；
     返回字节数 / 0=EOF（不写任何字节）/ -errno；打点 `[DIR64P] page path=<p> rc=<bytes|-> total=<n> got=<n> cursor=<in>-><out>`）。
  3. **`fd64_norm_path64` 接受 UTF-8 多字节(≥0x80) 与空格(0x20)**（仍拒控制字符 <0x20/0x7F；只有 `\t \r \n` 仍是空白终止符；
     与 vfs64 的 `name_utf8_ok64` 同一口径，不重复实现 UTF-8 状态机）。
     ★ **已核：与 `FD64_PATH_MAX 64→128` 无关** —— `cap` 由调用方给（`FD64_PATH_MAX` / `sizeof(g_pathbuf)`），
     只改「哪些字节算名字」，净长上限仍 cap-2 = **62 B**；**`FD64_PATH_MAX` 未动（属扩表不批）**。
  4. **单变量反向对照开关 = `kernel/fd64.h` 的 `#define EXPLORER_PREP64_CHANNEL 1`**（`scratch/expif_line.py on|off` 只改这一行）：
     `0` = **只撤本批三个面**（op=3 → deny 55 + -38；case 56 → deny 56 + -38；norm_path 回 `#else` 旧字节白名单）；
     `VOL64_CHANNEL` / `RVIRT64_CHANNEL` / ABI 50/51/52 不受影响。
  5. 新文件：`user/apps/expprobe.c`（探针，**不进系统卷/内核**；build64.sh 只产 `build64/expprobe` 12,368 B）·
     `tests/explorer_prep_ev.py`（验收，`--expect on|off --keep`）；build64.sh 探针构建块；
     `docs/应用层与系统调用说明.md` 追加「explorer 前置接口批」一节。
* **证据**（scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`）：
  * **整构建 4 次全 EXIT=0**：`build33_1_on.log`（on，初版探针）· `build33_2_off.log`（off，初版探针）·
    `build33_3_off_final.log`（off，终版探针源码）· `build33_4_on_restore.log`（**复原出厂 on**，终版）。
  * 探针**单独重编 2 次**（`rebuild_expprobe.sh` = 从 build64.sh 原样抽出 expprobe 块，同一组 clang/ld/自检；
    内核/镜像不动）：① build #1 之后改 1 行（mkdir(83) 是 Linux 号段 `__v64_syscall(83)`，int 0x80 无 case 83 → -1）；
    ② build #3 之后改 1 行（EOF 哨兵 `untouched` 与 rc 无关）。
  * 验收：`exp33_on_final2.log` **on 47/47 PASS**（build #4 复原 on，133 s）· `exp33_off3.log` **off 50/50 PASS**
    （build #3 off + 重编探针，137 s）。中间过程如实留：`exp33_on.log` 41/44（探针 mkdir 号段 + `run` 不带参数只打
    `[TERM] cmd run ok` → 探针改带哑参数 `ep`）→ `exp33_on2.log` 44/44 · `exp33_off.log` 46/46 ·
    `exp33_off2.log` 48/50（探针 untouched 判据写错）→ 修 → `exp33_off3.log` 50/50。
  * **on 关键数**：`/bin`（→`/usr/bin`）**103** 条（探针 items/parsed/total=103/103/103，4 数据页 + EOF）·
    `/tcc/include`（→`/usr/lib/tcc/include`）**95**（95/95/95，3 页 + EOF）—— 两条都与**宿主独立解析**
    （`tools/tcc_pack_win.py` 的 `_entries`，不经内核）一致；**旧 ABI 50/51/52 仍 64 封顶**
    （`EP56 old64 path=/bin items=64`、`path=/tcc/include items=64`）；记录区逐条解析 `parsed==103/95`，
    第 0 页第 0 条 `EP56 rec path=/bin kind=1 size=31736 name=shell.bin`（名字 ∈ 宿主表）·
    `EP56 eof path=/bin rc=0 untouched=1`（EOF 不写）· `EP56 info span rc=0 tail=1`（op=3 只写 48 B）·
    `EP56 info`：idx0=ESP(skip=1 flags=01 vol=-1) · idx1=C:(fskind=1 flags=37 disk=0 part=2 start=32584 slot=0 vol=0
    total_kb=28376 free_kb=2030) · idx2=D:(fskind=2 flags=3B disk=1 part=1 start=2048 sectors=98304 fatvol=0 vol=4) · n=3 ·
    idx=3 越界 deny nr=55 arg=…0003 + rc=-2 · `infol sel=C/D` 与 idx 记录数值一致 · `badsel`(sel=99=小写 'c') 按字母收
    （idx=1 rc=0）· `wide`(0x100000003) -22（不截断）· `absent`(20) -2 · `badptr` -14 ·
    **路径**：`EP56 cjk mkdir rc=0` → `diropen rc=3 items=0` → `write rc=7 readback rc=7 data=cjk-ok` · `ctl rc=-22` ·
    FAT32 LFN：`switch D rc=0` → `EP56 fat space diropen rc=<fd>=0..> items=1 first=IN.TXT` → `switch C rc=0` ·
    `EP56 marker rc=3 bytes=12` · `EP56 done=0` · `[FD64] selftest PASS`（PASS=2 FAIL=0）·
    像素：row-0 矩形 442×24 暗像素 **321**（≥40 阈值）· 宿主：`/Recycle/ep_mark.txt` = `expprobe-56\n`（12 B）·
    `/tmp/ep新建/f.txt` = `cjk-ok\n`（7 B，UTF-8 名字段用 `entries_utf8` 读；`vol_read` 只解 ASCII → None 仅作对照）。
  * **off 反向对照（只撤这三个面）**：`EP56 info idx=0 rc=-38` / `n=0` / `span rc=-38 tail=1` · infol C/D -38 ·
    badsel/absent/wide/badptr 全 -38（`deny nr=55 arg=0000000000000003` **8 条**）· `page /bin call=0 rc=-38` /
    `eof … rc=-38 untouched=1` / `dir … items=0 calls=0 total=0 parsed=0`（/tcc/include 同；`deny nr=56` **11 条**）·
    整份日志**无 `[VOL64] info`、无 `[DIR64P] page`** · op=0/1/2 照旧（`cur rc=67`、switch D/C rc=0）·
    ABI 50/51/52 照旧（old64=64）· UTF-8 `diropen -22 items=-1`、write/readback -1、宿主 `/tmp/ep新建/f.txt` = None ·
    FAT 空格 `diropen rc=-2 items=-1 first=-`（★ 旧尺子在空格处截断 → "/NEW" → ENOENT，不是 -22）· `ctl rc=-22` ·
    `mkdir rc=0`（mkdir(83) 不经 fd64）· `[FD64] selftest PASS`（off 分支走 `#else`：`/bad name`→`/bad`）· 像素 321≥40。
  * **复核串**（`reg33_summary.log`，LOAD_BEFORE=39）：`chk33_vol_switch_on.log` **36/36** ·
    `chk33_recycle_virt_on.log` **66/66** · `chk33_ghost_drag_on.log` **35/35** ·
    `chk33_recycle_ring3.log` 122/123（唯一红 = P3-b 像素）→ `chk33_recycle_ring3_b.log` **123/123**（`--keep` 复跑，795 s）。
  * **五套回归（口径不变）**：version64 **8/8**（103 s）· store_min **38/38**（238 s）· appstore_icon **79/79**（318 s）·
    appstore **50/50**（145 s）· viewer64 **137/137**（405 s）；**`QEMU_LEFT=0`**；`startmenu64_test` 单列未跑；
    **M3 站点判据未跑**（如实留）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **裁决四档（`DECISION_v0142_explorer_min_interface.md`）—— 本批落地 3 条，余下照旧**：
   * **mtime 不挡（0 新接口）**：已确认，无需动作。
   * **无 ring-3 入口不挡**：`APP_ID_MYPC=7` + `kernel/app64.cpp:520` 注册表行 + `app_launch_exec_argv64` 的 argv 通道已齐，
     按 recycle 同款接线、0 扩表 —— **本批没动**（不搬 explorer）。
   * **盘符表 `op=3 info`** —— ✅ 本批已收（见 §1；op 0/1/2 由 `vol_switch_ev` 36/36 复核）。
   * **getdents 续读通道** —— ✅ 本批已收（ABI 56；不扩 `FD64_DIR_CACHE=64`）。
   * **路径规范化接受 UTF-8/空格** —— ✅ 本批已收（只改校验；与 `FD64_PATH_MAX` 无关）。
   * **`FD64_PATH_MAX 64→128` 属扩表不批，本批未动** —— 带条件 · 下一批（要就单列写清 +4 KB .bss）。
   * **`explorer64.cpp` 4815 行 / ≈48 符号无等价物 / 5 类跨窗口机制（跨窗口残影 · 拖放落点 · 鼠标捕获 · 桌面落点 ·
     USB 热插拔推送）须单列** —— 原样留（带条件 · 下一批）。★ **接口补齐只让 explorer「可完整搬」，不等于搬成；
     裁决没直接开搬**。
2. **ABI 56 自己的如实边界（带条件 · 下一批，本批不修）**：
   * VimtuFS2 分支目录缺 `r` 时 `fs64_list64` 把 -13 折成 -1（`fs64.cpp:441`）→ 这里给 **-5 EIO**（不是 -13）；
     只有 FAT/ISO 分支透传 -13。已在 `syscall64.h` / docs 标注；与 ABI 50 dir_open 的 -13 口径不同。
     判据不碰这条（两模式盲过）。
   * `dir_page` 每次调用都从 0 数一遍 `total`（与 cursor 无关，VimtuFS2 是逐 inode 扫）→ 大目录 O(N²) 量级，/bin 4 页实测 OK。
   * 记录区只核了「按 ABI 51 格式可解析 + parsed==宿主真值 + 首条名字 ∈ 宿主目录表」；**逐字段语义**
     （mtime 值 / kind 三态 / size 与盘上逐条一致）**未逐条比对**（mtime 宿主侧无真值）。
   * `[DIR64P] page … rc=-` 只打 `-` 不打 errno 数字；`dirpage_log64` 不记 errno。
3. **`vol_switch_ev` / `recycle_ev` 侧的未定性红点**：
   * `vol_switch_ev --expect on` 上一批首跑 35/36 那处红点 **仍未定性**（本批复核 36/36；**别默认 flake、别改判据**）。
   * **`recycle_ev --expect ring3` 本批复核首跑 122/123**：唯一红 `P3-b 像素：行文字带暗像素 < 40`（实测 220；
     同帧 P3-a=483）→ 同镜像 `--keep` 复跑 **123/123**（P3-b band=0、P3-a=326）→ 判为「截图抢在清空重绘落地之前」；
     **判据一字未改**；只登记（带条件 · 下一批；不改阈值）。
4. **sigdemo 偶发内核 PANIC**（1/5 boot，同镜像复跑即过）：`sig64_copy_to_user64` 只校验用户窗口范围、不查页可写 → 内核态 #PF；
   在桌面之前，与通道无关。—— 只登记不修。
5. **`sc64_volume64` op=1/2 的 `(int)a2`/`(uint32_t)a3` 忽略高 32 位截断** —— 仍在；本批新增的 op=3 与 56 号**按 64 位比、
   没有复制该缺陷**（`wide`/`widecur` 判据覆盖）；op=1/2 本身只登记（带条件 · 下一批）。
6. **两条未定因只登记不修**：字体墙钟（`_subset_fonts.py:217` → blob 长度抖 → 16 B 填充翻转）、`stop_vm` kill 未 reap。
7. **② 剩 17 项挡点原样留**：终端（`sh64_serve64` 替代）/ 我的电脑（explorer，**前置接口已齐**，待机制裁决批）/ 设置（202 KB）/
   dockmenu（弹层无窗口）/ hwui（非窗口 / 进安装内核）/ 附录 A 壳级件（startmenu64 / panels64 / desktopops64 / gui64 / locklogin64）
   —— 带条件 · 下一批。
8. **③ 不是「添加」而是补 UEFI 降级面**（BIOS/UEFI 双路径同一组判据）；已有 **KPTI 双页表不重做**；
   零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` 全要重验；动前先核 wl 窗 24 MiB 与 KPTI 不冲突。—— 登记不启动。
9. **④ 只写「滚轮方向 = 拖右侧滑块的方向」**；拖拽当基准；**逐面实测、只改反了的面、不全局翻符号**；**范围 = 系统所有带滚动的面**。
   —— 登记不启动；③④ 两段各自单独整构建。
10. **原样留（真值，不再改口径）**：表位 **6/12/16** 与**第 7 个回落槽 0**；注册表真值（`kBuiltinApps64` **12** / 出厂 **15** /
    `[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk` / **10 格满** /「余量 2」是 8→10 扩容增量 /
    **搬 `APP_ID` 行不改 bucket 不占格**）；`/proc` 四条事实；taskmgr 只读第一版限制；notepad 行高 20；
    VA 余量表（**wl 窗 24 MiB 已用满** / **到 KPTI 余 904 MiB**）。
11. **已收的别倒退**：ABI 54 off 反向 **44/44**（`fe986455`）· `recycle_ev ring3` **123/123** · `rvirt` **66/66** · `ghost` **35/35** ·
    `vol` **36/36**；**kind=0 拖不进回收站已由 ghost drag 修好，现为主判据，不许再写成未修**。
    **本批新增已收**：ABI 55 op=3（on）· ABI 56 dir_page（on 47/47）· 路径 UTF-8/空格（on）· 本批反向对照 off 50/50（只撤三个面）。
12. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 /
    xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；4 个应用无各自反向对照（UNVERIFIED）；`calc` 循环上限 6000；
    数字快捷键 1..8 扩到 10 另立一批；terminal/settings 未动；「双击的文件能存回去」受权限语义约束未做（不许提权）；
    「Dock 图标 / 点了不弹窗」不抵扣。**根索引 `HANDOVER.md` 只登记不修**。

---

## 3. 唯一待执行入口（恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（7/24）** → ③ 地址空间 → ④ 页面滚轮。

**前置接口批（本批）已收。下一刀 = 按裁决书 §4(3)：「搬 explorer」前的机制裁决批（先裁决、0 代码、0 构建、0 QEMU）** ——
逐项裁决 `DECISION_v0142_explorer_min_interface.md` §1.2 的 5 类跨窗口/内核回调机制
（**跨窗口残影 · 拖放落点 · 鼠标捕获 · 桌面落点 · USB 热插拔推送**）与
**session 恢复 / taskmgr 窗口列表 / Dock 运行项 / `gui64` 的 `APP_ID_MYPC` 特例（窗口尺寸 cfg / 地址栏光标区 /
每秒 invalidate / `explorer64_window64`）/ `tests/status_report.py:1549` 契约 / `[UI] explorer *` 165 处打点契约 / 5 个内核调用者 /
死导出 4 个**；裁决通过后才动 `user/apps/explorer.c`（大映像 ELF 先例 `build64/viewer.elf` 128,712 B，**不需改加载器**）。
★ 不顺手扩表（`FD64_PATH_MAX` / `FD64_DIR_CACHE` / `DRV64_MAX_ENTRIES` / `WL64_MAX_SURFACES64` … 一个都不动）；③④ 登记不启动。
接线照旧：`build64.sh` → `kernel/app64.cpp` 注册表行 → `tools/fontdemo_pack_win.py`；整构建 → 端到端 → 单变量反向对照 → 复原出厂镜像。

---

## 4. 发版口径

* **`v0.14.2` 只是批次名**；版本真源仍 `build64.sh:106` = `"0.14.1"`。
* **不打 tag、不发 Release、不碰已发布附件、不动软件库仓库（VimtuOS-Software）**是每批硬纪律。
* **发版 ≠ 欠账清零**：当前快照技术上可发一个如实登记边界的 0.14.2；但**用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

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
  **`expif_line.py on|off`（本批新增：`kernel/fd64.h` 的 `#define EXPLORER_PREP64_CHANNEL`）**。
* ring-3 三条硬约束：① 0..24 行标题栏、内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 commit + `wl_display_dispatch` 不上屏；
  产物 **≤64 KiB**（大映像 ELF 走 `kernel/elf64.cpp` mode 1/2，先例 viewer）。
* 终端的 `run` 有两条路：**带参数/带重定向** 走 `term_run_redir64`（退出后打 `[TERM] run redir path=… out=… rc=…`）；
  **不带参数** 走 `app64_run_any64`（只打 `[TERM] cmd run ok`）—— 探针验收统一 `run <path> <哑参数>` 拿收尾见证。
* `mkdir(83)` 是 **Linux 号段**（`__v64_syscall(83, …)`，syscall 指令），**int 0x80 没有 case 83**（落到 default 返回 -1）。
* `CRLF` 文件清单（用 `scratch/edlines.py` 保行尾）：`kernel/app64.cpp` · `kernel/syscall64.cpp` · `kernel/usermode64.h` ·
  `tests/deskfolder64_test.py` · `tests/desktopops64_test.py`；其余 edited 文件为 LF。
* 附的 **GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚与 api-docs 链接都是解析失败或过期快照，只作背景、不作现状**。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
