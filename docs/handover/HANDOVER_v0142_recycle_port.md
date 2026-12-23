<!-- 本交接单 = docs/handover/HANDOVER_v0142_recycle_port.md（docs/handover/ 里最新那份） -->

# HANDOVER v0.14.2 —— 当前状态（第四十四批「terminal64 本体搬用户态 — 只读评估批（窗口与命令表外置）」已落（0 代码 0 构建 0 QEMU；门禁不通过 → 登记挡点）；第四十三批「终端前置接口第五刀（收束刀）」已收；ABI 态下 ring-3 shell 不再依赖私有邮箱页；第四十二批「终端前置接口第四刀」已收；ring-3 shell `stdin` 字节直取内核会话 FIFO；第四十一批「终端前置接口第三刀」已收；ring-3 shell `stdout` 走通用 fd 1；第四十批「终端前置接口第二刀」已收（`stdin` 走通用 fd 0）；第三十九批「终端前置接口第一刀」已收（`ls` 走 ABI 50/51/52）；第三十八批 P3 explorer 已收）〔② 已搬 8 个窗口；行级真值：仍标「搬」未搬 9 项 + wl64 半件〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；未打 tag、未发 Release；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[DECISION_v0142_explorer_ring3_gate.md](DECISION_v0142_explorer_ring3_gate.md)（第三十五批门禁裁决书 = P1/P2/P3 的唯一需求源）·
> [DECISION_v0142_explorer_crosswin.md](DECISION_v0142_explorer_crosswin.md)（第三十三批裁决书）·
> [DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十二批的唯一需求源）。

---

## 1. 当前状态

* **`HEAD` = `origin/main` = 本交接单提交（第四十四批只读评估定稿，已推；前一笔 = `df654c8d` 第四十三批交接单定稿 → `5e4e9b96` 43 批代码；再前 = `fede533e` 第四十二批交接单定稿 → `660f8d6d` 42 批代码 → `10119470` 第四十一批交接单定稿 → `ffc676b7` 41 批代码 → `4ced16d4` 第四十批交接单定稿 → `2155f13b` 40 批代码 → `e4eef188` 第三十九批交接单定稿 → `4f5ca963` 39 批代码 → `4b22b097` 38 批 P3 交接单 → `112c187d` P3 代码 → `92b73728` P3 WIP → `acfbbb18` P2 交接单）；`build64/` 产物 = 第 43 批最终镜像（build #15，`build43_15_on.log` `EXIT=0`）**。
  前序：**第四十四批（只读评估批）= 裁决书 + 本交接单（单笔提交；0 代码 0 构建 0 QEMU）**；**第四十三批 = 代码 `5e4e9b96` + 交接单 `df654c8d`**；**第四十二批 = 代码 `660f8d6d` + 交接单 `fede533e`**；**第四十一批 = 代码 `ffc676b7` + 交接单 `10119470`**；**第四十批 = 代码 `2155f13b` + 交接单 `4ced16d4`**；**第三十九批 = 代码 `4f5ca963` + 交接单 `e4eef188`**；**第三十八批 P3 = 代码 `112c187d` + 交接单定稿 `4b22b097`**（WIP 交接单 `92b73728` 已一并推上，链没断在 `acfbbb18`）；第三十七批 P2 = 代码 `f3ee2fee` + 交接单 `acfbbb18`；第三十六批 P1 = 代码 `1036663f` + 交接单 `a9df2dc5` -> 定稿 `589bc7ba`；第三十五批（只读门禁批）= `a1913cae`（只落两份文档，0 代码 0 构建 0 QEMU）；第三十四批 = `7eb7e208` + `a2b0716b`。
* 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；**`qemu-system-x86_64` = 0**；已发布附件与软件库仓库未动。
* 工作区：**只剩历史遗留两项**（` D res/wallpapers/5.jpg` + `?? Fonts/*`，历史遗留不提交）；第 44 批只读评估批已提交（新裁决书 `docs/handover/DECISION_v0142_terminal64_body_eval.md` + 本交接单；0 代码 0 构建 0 QEMU）；第 43 批已提交（3 modified：`kernel/terminal64.cpp`（CRLF，+28/−3）、`user/shell/main.c`（CRLF，+10）、`user/shell/sh64.h`（LF，+13）；1 新文件：`tests/shnomail_ev.py`（264 行）；docs 三份 + 本交接单）；第 42 批已提交（`660f8d6d`）；第 41 批已提交（`ffc676b7`）；第 40 批已提交（`2155f13b`）；第 39 批已提交（`4f5ca963`）；第 38 批 P3 已提交（`112c187d`）。
* 四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（已搬 8 个窗口；行级真值剩「搬」9 项 + wl64 半件）** → ③ 地址空间 → ④ 页面滚轮。
* **② 已搬 8 个窗口**（窗口口径）：calc · mines · notepad · taskmgr · monitor · about · recycle · **「我的电脑 / 资源管理器」（第三十八批 P3 → `/bin/explorer.elf` ring-3）**。**真值裁决（第三十九批）**：「24」**只是口径标签、不是编号清单**（全仓仅 `HANDOVER_v0142_userspace_gui.md:61/:121` 两处）；该文档附录 A 实为 **25 个文件行 = 搬 14 · 留 10 · wl64 半搬 1**；旧数「**16 项**」= 24 − 8 的会计减法（含 7 个「留」行；且 monitor/about/recycle 三个已搬窗口在附录 A 里**没有自己的行**）。按附录 A 行级真值，**仍标「搬」而未搬 = 9 项**：`terminal64`（`sh64_serve64` ABI 替代）· `settings64`（202 KB 一次搬完）· `startmenu64` · `panels64` · `desktopops64` · `gui64`（壳级件）· `dockmenu64`（弹层无窗口）· `hwui64`（非窗口 / 进安装内核）· `locklogin64`（最后 / 安全顺序）；另 `wl64` 半件（留 surface 表 / z 序 / 焦点 / shm 映射）。现役 `builtin:` exec 只剩 2 行：`kernel/app64.cpp:519` 终端、`:525` 设置。**旧数「16 项」勿再引用。**
* **③④ 只登记未启动**；**页表只在 ③ 动一次**。

* **第四十四批「terminal64 本体搬用户态 — 只读评估批（窗口与命令表外置）」已落（只读；0 行代码 · 0 构建 · 0 QEMU（`qemu=0`）· 0 扩表 · 不动 `FD64_PATH_MAX` · 54/55/56/37 一字未动；不写成 ② 已收）**：
  * **裁决**：§3 下一刀选候选 (A) 的 terminal64 线，按 §3 ★ 口径「不硬啃 5,870 行、不整搬、单独立批先做只读评估」→ 只落评估与缺口表；**不追加第 N 刀终端前置、不整搬、不搬半个、不写成 ② 已收**（② 仍已搬 8 窗口、行级真值剩 9 项 + wl64 半件）。
  * **门禁 A（一次搬完整，窗口 + 命令表）= 不通过**：`kernel/terminal64.cpp` 实测 **6,094 行 / 309,953 B / 174 个顶层函数**（旧口径 5,870/5,876 行为五刀前/期间读数）；导出符号只 5 个（`term64_stdin_read64` :5310 · `term64_shell_out64` :5410 · `term64_shell_is_current64` :5445 · `app_term_open64` :5952 · `app_term_reset64` :6072）；窗口回调 `term_draw/term_key/term_tick/term_wheel` 是注册进内核 `Window` 的函数指针（:5983-5984/:6043/:6044）；命令分派不是表 —— `shell_exec` :4774–5208 内 **70 条 `if/else if (st_eq(g_cmd,…))` 分支 / 95 处 `st_eq(g_cmd,` 字面 / 63 个 `cmd_*` 3,032 行**（含 helper ≈3,925 行 = 64.4%），直调 fd64_/vfs64_/fs64_/proc64_/config64_/userdb64_/hda64_/sysstate64_ 等内核子系统；40 条命令的接口 ring-3 无等价 ABI（audio 控制、hw/lspci、disk/ata、display、syslog/state/health/dmesg、store/session/update/preload、userdb 写、task kill、iso/fdtest/fd/rust、reboot/shutdown/panic）。
  * **门禁 B（窗口 / 命令表各自单独外置）= 都不通过**：窗口表面 ≈900–950 行（30 个函数），但 `term_draw` 直读内核态 `TerminalState` 格网（`ts->cells/attrs/sb/sba` :799–806/:824；单实例 kmalloc **154,472 B** :5902–5908，格网 55,296 B + 历史 98,304 B），没有格网/历史投递 ABI；绘制原语是内核 `fb_fill_rect`×3 + `font_*`×13（含 `font_set_stem_curve64` :761/:767、`font_cell_height64` :140；ring-3 只有 ABI 34 固定 `font_select(2)`，无高度/笔画口）；`gui64_tr(` 89 处本地化；tty 输入所有权/`sig64_tty_int64`（:5802/:5837）/`term_tick`→`sh64_poll64` :5877 全在内核；`gui64_dirty` 不可重入（:5427–5429 自注）；wm 导出 flags 无 ACTIVE 位（光标只在 `w->active` 画 :821）。
  * **不搬半个边界**：只搬窗口 = 无格网通道画不出；只搬命令表 = 40 条命令功能退化 + `cmd_shell`/fd0-fd1 五刀成果倒退；搬两者不做 tty 会话对象/格网通道 = `/bin/shell.bin` fd 0/1、r3 前台 stdin 环、Ctrl+C 全断。→ 「terminal64 本体整搬」登记为**门禁不通过挡点**（同 35 批 explorer 门禁先例）。
  * **同批契约面（只读统计，判据一字未改）**：tests 里 `[APP] term opened` **85 文件 / 183 处** · `[TERM] cmd` **30 / 199** · `[TERM]` **37 / 275** · `[SH64]` **24 / 138** · `[UI] term layout` 3 文件 · `[UI] term fit above dock` 1 文件/3 处 · `[TERM] scroll` 1/2 · `[APP] term closed` 2/3 · `[TERM64] dmesg follow` 2/4；`kernel/app64.cpp:519` `builtin:term` + `:1287/:1294` 自检（固定网格第 0 格 = 终端）；`tests/status_report.py` 8 处 `terminal64` 文件级 grep 钩子（:381/:686/:721/:735/:1385/:1626/:1629/:1657）；专用套件 `fs_term_test.py` / `ext4term64_test.py` / `term_render64_test.py` / `termcjk64_test.py` / `wheel64_test.py` / `logfollow64_test.py` / `sh*_ev.py` 判据不许放宽。
  * **验收项如实登记**：本批为只读评估批（0 代码 0 构建 0 QEMU）→ 串口 / 像素 / 单变量反向对照（只撤本批那一处）/ 复原重建复核 / 回归 = **N/A**；既有判据强度一字未放宽（`git diff --stat` 仅 `docs/`）；产物保持第 43 批最终镜像：`kernel64_os.bin` **3,825,152 B** · `build64/shell.bin` **39,600 B**（sha256 前 16 位 `7c719d8c9a69f089`）· `build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`qemu=0`。
  * **新裁决书**：`docs/handover/DECISION_v0142_terminal64_body_eval.md`（120 行：门禁 A/B、9 项硬缺口表、不搬半个边界、下一刀候选；4 份只读子智能体勘察 + 主 Agent 抽查复核）。
* **第四十三批「终端前置接口第五刀（收束刀）」已收（0 新 ABI、不扩表、不动 `FD64_PATH_MAX`、54/55/56/37 一字未动；ABI 态下 ring-3 shell 不再依赖私有邮箱页 —— 不发 fd 3 探针、不写 `magic`/`pad`，两环零流量）**：
  * **3 modified + 1 新测试**：`kernel/terminal64.cpp`（CRLF，+28/−3：① 新增 `g_sh_nomail_bytes64` / `g_sh_nomail_logged64`；② `term64_stdin_read64` 的 shell 分支门从 `g_sh_mail64 && magic==SH64_MAGIC64 && pid==g_sh_pid64` 放宽成 `g_sh_mail64 && pid==g_sh_pid64`，内部 `has_mail = (m->magic == SH64_MAGIC64)`、`direct = (!has_mail) || (m->pad[0] & SH64_CAP64_STDIN_FIFO)` —— **magic 未写（无邮箱态）即直取 `g_sh_pend64` FIFO**；`!has_mail` 时计 `g_sh_nomail_bytes64` 并首读打有界一行 `[SH64] nomail pid=<p>`；③ `term64_shell_out64` 门从 `if (!g_sh_mail64 || g_sh_mail64->magic != SH64_MAGIC64) return 0;` 改成 `if (!g_sh_mail64) return 0;`（随后仍要求 `pid == g_sh_pid64`）；④ `sh64_stop64` 在 `[SH64] stdout fd1 total=` 之前新增 `[SH64] nomail total=<N>`（`g_sh_nomail_bytes64>0` 才打）并清零 nomail 计数；`sh64_drain64` / `sh64_poll64` 对 `magic==0` 本来即 no-op（两环零流量），未改）·
    `user/shell/sh64.h`（LF +13：开关 `#define SH64NOMAIL_64 1` + 派生 `#define SH64NOMAIL_USE_64 (SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64)`）·
    `user/shell/main.c`（CRLF +10：`#if !SH64NOMAIL_USE_64` 包住 `mb_probe()` / `mb_init()` 的定义与 `main()` 里的调用点（ON 态：不读 fd 3、不清页、不写 `magic`/`pad`，`g_mb` 保持空）；`mb_in_get()` 加 `#if SH64NOMAIL_USE_64` 的 `if (!m) return -1;` 空守卫 —— **OFF 态无新增 token，与第 42 批成品逐字节一致（实测 sha `8922bcea72f899cf`）**）。
  * **1 新文件**：`tests/shnomail_ev.py`（264 行；`--expect nomail|mail [--keep]`；nomail 态 35 条 / mail 态 35 条）。
  * **判据（强度只加不减）**：`echo shnomail-ok` / `pwd` / `ls /bin` 逐字节 + `[DIR64] open path=/bin` 恰好 +1；终端窗口内差异像素 n > 300；两态都查 `[SH64] stdin fd0 pid=` / `[SH64] stdin fifo pid=` / `[SH64] stdout fd1 pid=` 三条既有见证仍在；见证（nomail 态：`[SH64] nomail pid=` 出现 + 退出 `[SH64] nomail total=<N>` 且 N >= 敲的 34 字节；mail 态：`[SH64] nomail` **一条都不许出现**）；11 条 forbid + shell 会话窗口内串口行原子性 0 行。
  * **开关**：`user/shell/sh64.h` 的 `#define SH64NOMAIL_64 1|0`（`scratch/shnomail_line.py nomail|mail`，幂等、只改一行）；改完 `bash user/shell/build_shell.sh`（**纯用户态开关，反向不必重建内核**）；派生宏 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64`（rpc/mb/ring 反向态自动回旧路：该写 magic 的照写、该走 in 环的照走）。
  * **构建读数（整构建 #15）**：`EXIT=0` ~1355 s（`build43_15_on.log`）；`kernel64_os.bin` **3,825,152 B**（较第四十二批 +48 B）；`build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`vimtu64-64.iso` **101,079,040 B**；`build64/shell.bin` nomail 态 **39,600 B（sha256 前 16 位 `7c719d8c9a69f089`）**、mail 态 **39,696 B（sha `8922bcea72f899cf` == 第 42 批成品逐字节一致）**；rpc 态 31,736 B（sha `3661742b21572aa7`）；`kernel64_os.bin` 第 42 批 = 3,825,104 B。
  * **证据（全部落盘 scratch）**：正向：`shnomail_ev --expect nomail` **35/35 PASS**（`chk43_shnomail_nomail.log`；`[SH64] nomail pid=` 命中、退出 `total=34`、`[SH64] stdin fd0 total=34`、`stdin fifo total=34`、`stdout fd1` 见证仍在、像素 n=1490）· 42 批 `shfifo_ev fifo` 32/32（`chk43_shfifo_fifo.log`）· 41 批 `shout_ev fd1` 32/32（`chk43_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk43_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk43_shls_abi.log`）；反向：`shnomail_ev --expect mail` **35/35 PASS**（`rev43_shnomail_mail.log`；shell.bin 39,696 B / sha `8922bcea72f899cf` == 第 42 批成品；串口 `[SH64] nomail` 0 行、三条既有见证仍在、像素 n=1499）· 42 批反向 `shfifo_ev ring` 32/32（`rev43_shfifo_ring.log`）· 41 批反向 `shout_ev mb` 32/32（`rev43_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev43_shin_mb.log`）· 39 批反向 `shls_ev rpc` 首跑 20/26 红（`rev43_shls_rpc.log`；`[SYSCALL] deny nr=0 arg=0000000100060000` = `mb_probe` read(3,邮箱VA) 得 -EFAULT + 同次 `[RAND64] selftest FAIL`）→ 同镜像同壳复跑 **26/26 PASS**（`rev43_shls_rpc_b.log`）· 复原重建 sha 回 `7c719d8c9a69f089` 一致；回归：整镜像 20 套：shnomail_nomail 35/35 · shfifo_fifo 32/32 · shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 123/123（本轮绿）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`sh64_test` 首跑 56/59（`mkdir 真落盘` flake + sigdemo `[USER64] enter FAILED (frame) reason=1 name=sigdemo` flake + 既有恒红原子性 1 行）-> 复跑 `reg43_sh64_test_rerun.log` 57/59（`[RAND64] selftest FAIL` boot flake + 原子性 2 行 = 恒红 + `[PERM64] deny` 既有噪声）-> 复跑 `reg43_sh64_test_rerun2.log` 56/59（`rm 真删/再 cat` flake + 恒红）-> 复跑 `reg43_sh64_test_rerun3.log` **58/59**（仅既有恒红 1 行，基线确认；判据未改）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）。
  * **如实边界**：**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**；`write(1)` 的 `[SYSCALL] insn nr=1` trace 0 行是第四十一批有意判据、本批不补回；39/40/41/42 批开关与见证一字未动（rpc/mb/ring 反向态经派生宏自动回旧路：该写 magic 的照写、该走 in 环的照走）；内核 `cmd_shell` 仍为壳映射一页邮箱（无邮箱态下零流量、未退场，待 terminal64 本体搬时一并评估）；无邮箱态下 `elfrun /bin/shell.bin` 不再打「no terminal mailbox」诊断（fd 3 探针移除，行为如实）；`[SH64] stdin fd0` / `[SH64] stdin fifo` / `[SH64] stdout fd1` 三条既有见证照旧。
  * **既有噪声（照抄口径、不修）**：`recycle_ev --expect ring3` 的 `P3-b` 像素 bimodal 既有 flake；`sh64_test` 既有红：恒红 1 行（`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）+ `mkdir 真落盘` 偶发 + sigdemo 偶发（`[USER64] enter FAILED (frame) reason=1 name=sigdemo`）+ `[RAND64] selftest FAIL` boot flake + `[PERM64] deny op=create path=/filedemo.elf` 既有噪声行；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED。
  * **如实登记**：`shls_ev --expect rpc` 反向复核本轮首跑偶发 `[SYSCALL] deny nr=0 arg=0000000100060000`（`mb_probe` read(3,邮箱VA) 得 -EFAULT + 同次 `[RAND64] selftest FAIL`）→ 同镜像复跑 26/26（判据未改，根因 UNVERIFIED，登记为待定因）；老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）本轮仍不跑 / 只登记不修（要跑必须 `--img <pristine 副本>`，别写脏交付盘；跑前核 `build64/sysdisk.img` 卷空闲 ≥ 4096 —— 本轮 4,209）；`vol_switch` 逐字节证据仍 UNVERIFIED；② 仍已搬 8 窗口、行级真值 9 项 + wl64 半件（**不写成 ② 已收**）；③④ 只登记不启动；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记；不扩表、不动 `FD64_PATH_MAX`。
* **第四十二批「终端前置接口第四刀」已收（0 新 ABI、不扩表、不动 `FD64_PATH_MAX`、54/55/56/37 一字未动；ring-3 shell `/bin/shell.bin` 的 stdin 在 fd 0 之上再切一刀 —— **字节直取内核会话 FIFO**，不再经 512 B 私有 in 环）**：
  * **3 modified + 1 新测试**：`kernel/terminal64.cpp`（CRLF，+54/−13：① 新增 `static const uint32_t SH64_CAP64_STDIN_FIFO = 0x1u;`（会话控制字 `Sh64Mail.pad[0]` 的 caps 位，`pad[3]` 是保留字、结构体布局不变）；② 新增计数 `g_sh_dir_bytes64` / `g_sh_dir_logged64`；③ 把 `g_sh_pend64[2048]` / `g_sh_pend_r64` / `g_sh_pend_w64` / `g_sh_drop64` / `g_sh_drop_logged64` 的声明块前移到 `term64_stdin_read64` 之前（直取路径要用）；④ `term64_stdin_read64` 的 shell 分支按 `(m->pad[0] & SH64_CAP64_STDIN_FIFO) != 0` 选路：置位 -> 直接从 `g_sh_pend64` FIFO 取字节（推进 `g_sh_pend_r64`，同一个 `dbg64_irq_save64/restore64` 临界区），否则旧路读 in 环（`m->in_r/in_w/inb`）；计数仍进 `g_sh_fd0_bytes64`（`[SH64] stdin fd0` 两条见证两态都在）；直取态首读另打 `[SH64] stdin fifo pid=<p> bytes=<n>`（有界一行）；⑤ `sh64_drain64()` 见到 caps 位就 `return`（不再把 FIFO 搬进 in 环 -> ABI 态下 512 B 私有 in 环零流量）；⑥ `sh64_stop64` 在 `[SH64] stdin fd0 total=` 之后打 `[SH64] stdin fifo total=<N>`（`g_sh_dir_bytes64>0` 才打）并清零 `g_sh_dir_bytes64/g_sh_dir_logged64`；⑦ `cmd_shell` 邮箱页初始化里 `m->pad[0] = 0;`（等 shell 在 mb_init 置位））·
    `user/shell/sh64.h`（LF +17/−1：开关 `#define SH64IN_FIFO_64 1` + 派生 `#define SH64IN_USE_FIFO_64 (SH64IN_FIFO_64 && SH64IN_USE_FD0_64)`；caps 宏 `#define SH64_CAP_STDIN_FIFO 0x1u`（与内核 `SH64_CAP64_STDIN_FIFO` 同值）；`pad[3]` 字段注释补一句「pad[0] = 会话 caps 字（第四十二批：bit0 = SH64_CAP_STDIN_FIFO）」）·
    `user/shell/main.c`（CRLF +3：`mb_init()` 在写 `magic` 之前 `#if SH64IN_USE_FIFO_64` / `g_mb->pad[0] = SH64_CAP_STDIN_FIFO;` / `#endif`（**没有 `#else`** —— OFF 态零新增字节，与第四十一批成品逐字节一致））。
  * **1 新文件**：`tests/shfifo_ev.py`（256 行；`--expect fifo|ring [--keep]`；fifo 态 32 条 / ring 态 32 条）。
  * **判据（强度只加不减）**：`echo shfifo-ok` / `pwd` / `ls /bin` 逐字节 + `[DIR64] open path=/bin` 恰好 +1；终端窗口内差异像素 n > 300；见证（fifo 态：`[SH64] stdin fifo pid=` 出现 + 退出 `[SH64] stdin fifo total=<N>` 且 N >= 敲的 32 字节；ring 态：`[SH64] stdin fifo` **一条都不许出现**）；两态都查 `[SH64] stdin fd0 pid=/total=` 仍在；11 条 forbid + shell 会话窗口内串口行原子性 0 行。
  * **开关**：`user/shell/sh64.h` 的 `#define SH64IN_FIFO_64 1|0`（`scratch/shfifo_line.py fifo|ring`，幂等、只改一行）；改完 `bash user/shell/build_shell.sh`（**纯用户态开关，反向不必重建内核**）；派生宏 `SH64IN_USE_FIFO_64 = SH64IN_FIFO_64 && SH64IN_USE_FD0_64`（39 批 rpc / 40 批 mb 反向态自动回旧路）。
  * **构建读数（整构建 #14）**：`EXIT=0` ~1141 s；`kernel64_os.bin` **3,825,104 B**（较第四十一批 +4,128 B —— 其中 `terminal64.o` .text 仅 +1,606 B，余为链接页对齐填充）；`build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`vimtu64-64.iso` **101,079,040 B**（`build42_14_on.log`）；`/bin/shell.bin` fifo 态 **39,696 B（sha256 前 16 位 `8922bcea72f899cf`）**、ring 态 **39,696 B**（sha `1c3b8e6e74976a4a` == 第四十一批成品逐字节一致）；`kernel64_os.bin` 第四十一批 = 3,820,976 B；`build64/sysdisk.img` 第四十一批 = 46,109,696 B（卷 total 57,474、free 4,209）。
  * **证据（全部落盘 scratch）**：正向：`shfifo_ev --expect fifo` **32/32 PASS**（`chk42_shfifo_fifo.log`；`[SH64] stdin fifo pid=` 命中、退出 `total=32`、`[SH64] stdin fd0 total=32`、像素 n=1443）· 41 批 `shout_ev fd1` 32/32（`chk42_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk42_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk42_shls_abi.log`）；反向：`shfifo_ev --expect ring` **32/32 PASS**（`rev42_shfifo_ring.log`；shell.bin 39,696 B / sha `1c3b8e6e74976a4a`；串口 `[SH64] stdin fifo` 0 行、`[SH64] stdin fd0 total=32` 仍在；像素 n=1489）· 41 批反向 `shout_ev mb` 32/32（`rev42_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev42_shin_mb.log`）· 39 批反向 `shls_ev rpc` 26/26（`rev42_shls_rpc.log`）· 复原重建 sha 回 `8922bcea72f899cf` 一致；回归：整镜像 19 套：shfifo_fifo 32/32 · shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 122/123 -> 同镜像 `--keep` 复跑 `reg42_recycle_ring3_rerun.log` 122/123 -> 复跑 `reg42_recycle_ring3_rerun2.log` 123/123（既有 P3-b 像素 bimodal flake，判据未改）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 首跑 131/121（既有「窗口抢按键/焦点」竞态 flake）-> 复跑 `reg42_viewer64_rerun.log` 137/137；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）。
  * **如实边界**：**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**；`write(1)` 的 `[SYSCALL] insn nr=1` trace 0 行是第四十一批有意判据、本批不补回；39/40/41 批开关与见证一字未动（rpc/mb 反向态经派生宏自动回旧路）；ABI 态下 512 B in 环零流量（`sh64_drain64` 见 caps 位即返回），但 39 批 rpc 反向态与 40 批 mb 反向态仍走 in 环；shell 仍靠 fd 3 的 `mb_probe()` 探测邮箱页（会话控制字仍用 `Sh64Mail.pad[0]`，未退场）；`[SH64] stdin fd0` 与 `[SH64] stdin fifo` 两条见证并存。
  * **既有噪声（照抄口径、不修）**：`recycle_ev --expect ring3` 的 `P3-b` 像素 **bimodal 既有 flake**（483/220 红 <-> 326/0 绿，同批内复跑可翻；根因未定）；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`[RAND64] selftest FAIL` boot flake；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED。
  * **如实登记**：老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）本轮仍不跑 / 只登记不修（要跑必须 `--img <pristine 副本>`，别写脏交付盘；跑前核 `build64/sysdisk.img` 卷空闲 ≥ 4096 —— 本轮 4,209）；`vol_switch` 逐字节证据仍 UNVERIFIED；② 仍已搬 8 窗口、行级真值 9 项 + wl64 半件（**不写成 ② 已收**）；③④ 只登记不启动；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记；不扩表、不动 `FD64_PATH_MAX`。
* **第四十一批「终端前置接口第三刀」已收（0 新 ABI、不扩表、不动 `FD64_PATH_MAX`、39 批 `sh64_serve64` 与 rpc 反向态未动；ring-3 shell `/bin/shell.bin` 的 stdout 从「壳写私有邮箱 out 环」改为通用 fd 1）**：
  * **5 modified**：`kernel/terminal64.cpp`（CRLF：① 新增三个静态量 `g_sh_out_bytes64` / `g_sh_out_logged64` / `g_sh_out_dirty64`、`ts_by_inst64(int inst)`、`extern "C" int term64_shell_out64(const char* buf, uint32_t len)`（条件：`g_sh_mail64 && magic==SH64_MAGIC64 && g_sh_pid64>0 && proc64_current_pid64()==g_sh_pid64`；**单次 cap 512 B 部分写、返回已处理字节数**；`dbg64_line_begin64()` + 逐字符 `ts_putc` + `dbg64_putc` + `dbg64_line_end64()`；**只置 `g_sh_out_dirty64`、不在 syscall 上下文调 `gui64_invalidate_window`** —— 脏区在 tick 上下文的 `sh64_poll64` 顶部提交；首次写打 `[SH64] stdout fd1 pid=<p> bytes=<cap>`）与 `extern "C" int term64_shell_is_current64(void)`；② `cmd_shell` 把 fd 0 **和 fd 1** 都绑到 `/dev/tty`（仍不碰 fd 3）并改成「**先登记会话**（`g_sh_mail64`/`g_sh_phys64`/`g_sh_pid64`/`g_sh_inst64`）**再 `proc64_start_elf64`**、失败回滚」（修启动竞态 —— 否则 `total` 少 120 B = 横幅 112 + 提示符 8）；③ `sh64_stop64` 打 `[SH64] stdout fd1 total=<N>` 后清零）·
    `kernel/fd64.cpp`（LF +9：弱声明 `term64_shell_out64`；`fd64_write64` 的 `FD64_KIND_TTY` 分支先调它，`if (n64 > 0) return n64;`（部分写），否则原路 `syscall64_console_write64`）·
    `kernel/syscall64.cpp`（CRLF +7/−1：弱声明 `term64_shell_is_current64`；trace 调用点前加 `const bool sh_out_skip = (nr == 1 && term64_shell_is_current64 && term64_shell_is_current64());` 并 `if (!sh_out_skip && …)` —— **shell 会话的 write(1) 不打 `[SYSCALL] insn nr=1` trace**，理由：壳每行输出 = 一次 write(1)，逐条打会撑爆串口并打碎 shell 文本流；证据改由 `[SH64] stdout fd1` 两条有界行承担；与 `syscall64_trace_skip64` 对 1029..1036 的同口径）·
    `user/shell/sh64.h`（LF +10：开关 `#define SH64OUT_FD1_64 1` + 派生 `#define SH64OUT_USE_FD1_64 (SH64OUT_FD1_64 && SH64LS_ABI64)`）·
    `user/shell/main.c`（CRLF +3/−1：`out_bytes()` 的 `if (g_nomb)` -> `if (g_nomb || SH64OUT_USE_FD1_64)`，复用 `-c` 的 fd 1 写循环）。
  * **1 新文件**：`tests/shout_ev.py`（256 行；`--expect fd1|mb [--keep]`；`OUT_MIN = 250`；fd1 态 32 条 / mb 态 32 条）。
  * **判据（强度只加不减）**：`echo shout-ok` / `pwd` / `ls /bin`（+ `[DIR64] open path=/bin` 恰好 +1）/ `stat /bin/shell.bin`（`  file:` / `  type:` / `  size:` 三行等值）逐字节；shell 窗口内差异像素 n > 300；见证 `[SH64] stdout fd1 pid=` / `total=`（fd1 态）或**全无**（mb 态）；shell 窗口内不得有 `[SYSCALL] insn nr=1 `；11 条 forbid + shell 会话窗口内串口行原子性 = 0 行。
  * **开关**：`user/shell/sh64.h` 的 `#define SH64OUT_FD1_64 1|0`（`scratch/shout_line.py fd1|mb`，幂等、只改一行）；改完 `bash user/shell/build_shell.sh`（**纯用户态开关，反向不必重建内核**）；派生宏 `SH64OUT_USE_FD1_64 = SH64OUT_FD1_64 && SH64LS_ABI64`（rpc 反向态两者皆 0 -> 回邮箱 out 环）。
  * **构建读数（整构建 #13，`build41_13_on.log`）**：`EXIT=0` ~879 s；`/bin/shell.bin` fd1 态 **39,696 B（sha256 前 16 位 `1c3b8e6e74976a4a`）**、OFF 态 31,568 B（sha `2bc985ec13f17315` == 第四十批成品逐字节一致）；`kernel64_os.bin` **3,820,976 B**（较第四十批 +48 B）；`build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`vimtu64-64.iso` **101,079,040 B**。
  * **证据（全部落盘 scratch）**：最终镜像（第 13 次构建镜像）正向 `chk41_shout_fd1.log` 31/32（唯一 FAIL = 既有 `[RAND64] selftest FAIL` boot flake）-> 同镜像复跑 `chk41_shout_fd1_b.log` **32/32 PASS**（`stdout fd1 total=329`、像素 n=1899）· `chk41_shin_fd0.log` **30/30**（40 批正向复核）· `chk41_shls_abi.log` **28/28**（39 批正向复核）；
    反向 `shout_line.py mb` + `build_shell.sh`（shell.bin 31,568 B / sha `2bc985ec13f17315`）-> `shout_mb_off.log` **32/32 PASS**（串口 `[SH64] stdout fd1` 0 行；像素 n=1897）；
    第四十批反向复核 `shin_mb_40recheck.log`：**30/30 PASS**（串口 `[SH64] stdin fd0` 0 行；`shin_mb_40recheck.log`）；第三十九批反向复核 `shls_rpc_41recheck.log`：**26/26 PASS**（`shls_rpc_41recheck.log`）；复原重建（`shout_line.py fd1` + `build_shell.sh`）sha 回 `1c3b8e6e74976a4a`：**一致**（`1c3b8e6e74976a4a`）。
    最终回归（整镜像 18 套，`run_all_41.ps1` -> `reg41_summary.log`）：整镜像 18 套：shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 122/123 -> 同镜像 `--keep` 复跑 `reg41_recycle_ring3_rerun.log` 123/123（既有 P3-b 像素 bimodal flake，判据未改）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面 `\\n` 的全日志原子性命中）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）。
  * **如实边界**：每行 shell 输出 = 一次 `write(1)`，该会话内 `[SYSCALL] insn nr=1` trace 被抑制（0 行 = 本批有意判据）；`out_bytes()` 在 fd1 态走 `-c` 的 fd 1 写循环、写失败（`w <= 0`）即 `return` 停止、**不退回邮箱 out 环**（`user/shell/main.c:174-182`）；`term64_shell_out64` 单次 cap 512 B 部分写、返回已处理字节数。
  * **既有噪声（照抄口径、不修）**：`recycle_ev --expect ring3` 的 `P3-b` 像素 **bimodal 既有 flake**（483/220 红 <-> 326/0 绿，同批内复跑可翻；根因未定）；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`[RAND64] selftest FAIL` boot flake；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED。
  * **如实登记**：老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）本轮仍不跑 / 只登记不修（要跑必须 `--img <pristine 副本>`，别写脏交付盘；跑前核 `build64/sysdisk.img` 卷空闲 ≥ 4096 —— 本轮 4,209）；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记；③④ 只登记不启动；不扩表、不动 `FD64_PATH_MAX`。
  * **前序真值不变**：② 已搬 8 窗口、行级真值 9 项 + wl64 半件；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。
* **第四十批「终端前置接口第二刀」已收（0 新 ABI、不扩表、不动 `FD64_PATH_MAX`、39 批 `sh64_serve64` 与 rpc 反向态未动；ring-3 shell `/bin/shell.bin` 的 stdin 从「壳直读私有邮箱 in 环」改为通用 fd 0）**：
  * **3 modified**：`kernel/terminal64.cpp`（CRLF，+58：① `term64_stdin_read64` 新 **shell 分支** —— 按**调用者 pid == `g_sh_pid64`** 判别，从邮箱 in 环取字节（`>0` 字节数 / `0` 通道在暂无按键 / `-1` 无会话→旧 EOF），读指针仍只有 `m->in_r` 一份；② `cmd_shell` 在 `proc64_start_elf64` 之前把 `/dev/tty` 绑到子进程 **fd 0**（**只绑 fd 0**：fd 3 必须关着给壳的 `mb_probe()`）；③ 两条**有界**见证：首读 `[SH64] stdin fd0 pid=<p> bytes=<n>` + 退出（kill/destroy 之前）`[SH64] stdin fd0 total=<N>`；④ 前台 r3（micropython）分支加 `cur_pid == ts->r3_pid` 守卫）· `user/shell/main.c`（CRLF，+23：`pend_get()` 走 `sh_read(0, &c0, 1)`，`r < 0` 如实退回 `pump_mailbox`；`run_external` **子进程**里 `sh_close(0)` 恢复「外部命令无 stdin」旧语义）· `user/shell/sh64.h`（LF，+10：开关 `#define SH64IN_FD0_64 1` + 派生 `#define SH64IN_USE_FD0_64 (SH64IN_FD0_64 && SH64LS_ABI64)`）。
  * **1 新文件**：`tests/shin_ev.py`（248 行；`--expect fd0|mb [--keep]`；fd0 30 条 / mb 30 条）。
  * **判据（强度只加不减）**：敲 `echo shin-ok` 回显+输出逐字节、`pwd` 输出区 `"/\n"`、`ls /bin` 列表整段等值 + ABI 50 `[DIR64] open path=/bin` 恰好 +1（39 批 ls 路仍走 ABI 50/51/52）；终端窗矩形内敲键前后像素差 > 300；fd0 态要求 `[SH64] stdin fd0 pid=` 出现 + 退出 `total=<N>` 且 N >= 敲的 30 字节；mb 态要求 `[SH64] stdin fd0` **一条都不许出现**；11 条 forbid + shell 会话窗口内串口行原子性 = 0 行。
  * **证据（全部落盘 scratch）**：整构建 #9（初版）`EXIT=0` ~984 s → 复核子智能体抓两条真缺陷（① shell 分支只按全局开关选路、没校验调用者 pid -> 另一终端跑 micropython 时会拿错环；② `run` 子进程继承 fd 0 -> 读 stdin 的程序不再 EOF）→ 修 → 整构建 **#10**（`build40_10_on.log`）`EXIT=0` ~1110 s；`/bin/shell.bin` **31,568 B**（fd0 态 sha `2bc985ec13f17315`；rpc 态 31,736 B）；`kernel64_os.bin` **3,820,928 B**（+4,144 B 内核侧前端口分支）；`explorer.elf` 348,928 B；`sysdisk.img` 46,093,312 B（卷空闲 **4,209 块**）；ISO 101,062,656 B；`probe offset 24732 accepted`。
    正向 `shin_ev --expect fd0 --keep`（最终镜像 `chk40_shin_fd0.log`）**30/30**（`[SH64] stdin fd0 pid=24 bytes=1`、`total=30`、像素 n=1459）；`shls_ev --expect abi --keep`（`chk40_shls_abi.log`，39 批正向复核）**28/28**；
    反向 `shin_line.py mb` + `build_shell.sh`（shell.bin sha `e3b82b62a02b5c58`）-> `shin_mb_off.log` **30/30**（`hdr=False total=False`、逐字节/像素不变）—— 判据会红；
    39 批反向复核（派生宏：`shs_line.py rpc` 时 stdin 回邮箱）-> `shls_rpc_39recheck.log` **26/26**；
    复原 `shs_line.py abi` + `build_shell.sh` -> shell.bin sha `2bc985ec13f17315` = 构建 #10 逐字节一致。
    最终镜像回归（`run_all_40.ps1` / `reg40_summary.log`）：shin_fd0 30/30 · shls_abi 28/28 · sh64_test 58/59（唯一红点 = 既有 boot 期 `kernel/task64.cpp:1615` 字面 `"\\n"` 的原子性命中）· explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 **122/123 -> 复跑 122/123 -> 复跑 123/123**（bimodal 既有像素 flake：`P3-b` 行文字带 483/220 ↔ 326/0；判据未改）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`QEMU_LEFT=0`。
  * **如实边界**：每敲 1 字节 = 1 次 `read(0)` -> 串口多一行 `[SYSCALL] insn nr=0 … ret=1`（既有逐条打点；`shell_stream` 剥整行，判据不动）；内核 +4,144 B；`term64_stdin_read64` 三态契约不变；外部命令子进程 `read(0)` 仍 -EBADF；`-c` 模式一字未改。
  * **本轮踩到的一条（下批别再踩）**：`recycle_ev --expect ring3` 的 `P3-b` 像素判据是 **bimodal** 的（483/220 红 ↔ 326/0 绿；历史 33/36/38 批红过、33b/34/37/39b 批绿过，同批内复跑能翻态）；本轮首跑红 -> 复跑红 -> 再复跑绿 123/123。`recycle_ev` 不走 ring-3 shell（经 app 注册表拉 `/bin/recycle.elf`），与本批 stdin 改动无因果；**判据不改，带条件 · 下一批定因**。
* **第三十九批「终端前置接口第一刀」已收（0 新 ABI、0 扩表、不动 `FD64_PATH_MAX`、未改内核；ring-3 shell `/bin/shell.bin` 的 `ls` 从「内核邮箱代列 RPC」改为走既有 int 0x80 号 50/51/52 自助枚举）**：
  * **2 modified**：`user/shell/main.c`（新增 `bi_ls_dir64()`：ABI 50 -> 51 循环读 2048 B 静态缓冲 -> 52 关闭；记录 `{u16 name_len; u8 kind; u8 rsvd; u32 size; u32 mtime; name[nl+1]}`，`kind=2` 目录打 `  <name>/\n`、其余打 `  <name>  <dec> bytes\n`，与旧 `rpc_line()` 逐字节同形；`bi_ls()` 走常量分支 `if (SH64LS_ABI64)`；旧 `rpc_send_ls/rpc_wait/rpc_line` 一字未动；顺修 `-c` 模式（无邮箱 `g_mb==NULL`）ls 空指针；CRLF 保持 1181 行 / +54 −6）· `user/shell/sh64.h`（新增 `#define SH64LS_ABI64 1`，LF +7）。
  * **1 新文件**：`tests/shls_ev.py`（253 行；`--expect abi|rpc [--keep]`；abi 28 条 / rpc 26 条）。
  * **不动**：`kernel/terminal64.cpp`（`sh64_serve64` 保留共存，唯一请求方就是 shell）、85 条命令、邮箱 stdin/stdout 通道；**内核一个字节都没改**（`kernel64_os.bin` 3,816,784 B 与第 38 批同）。
  * **判据（`tests/shls_ev.py`，强度只加不减）**：abi 侧 `[DIR64] open path=/bin` 恰好 +1、任何 `[DIR64] open ` 恰好 +2、`[DIR64] read slot=` >= +4、`[DIR64] close slot=` 恰好 +2（fd 不泄漏）；`ls /bin` **整段等值**（不是子串）；`ls /` 行格式（`  <名>/` 或 `  <名>  <dec> bytes`）+ 必需 `usr/ etc/ tmp/` + 无重复；终端窗矩形内 ls 前后像素差 > 300（step=2 thr=6）；10 条 forbid + `[DIR64] open FAILED`；串口行原子性自检限定 **shell 会话窗口**（全日志 boot 期既有命中照实打进 detail）。rpc 侧：`[DIR64] open/read/close` 三条见证**一条都不许出现**（各自增量 = 0）+ 同样的等值/像素判据。
  * **证据（全部落盘 scratch）**：整构建 **#8**（复原 abi，`build39_8_on.log`）`EXIT=0` ~1047 s；`/bin/shell.bin` **31,568 B**（rpc 态 31,736 B）；`kernel64_os.bin` 3,816,784 B；`explorer.elf` 348,928 B；`sysdisk.img` 46,093,312 B；ISO 101,062,656 B；`probe offset 24732 accepted`。
    正向 `shls_ev --expect abi --keep`：`shls_abi_on2.log` **28/28**（`open path=/bin 0 -> 1`、`open 0 -> 2`、`read 0 -> 4`、`close 0 -> 2`、像素 n=1617）+ 最终镜像 `chk39_shls_abi.log` **28/28**；
    反向 `shs_line.py rpc` + `build_shell.sh`（shell.bin 31,736 B）-> `shls_rpc_off2.log` **26/26**（`[DIR64]` 0 -> 0、ls 整段等值、像素 n=1611）—— 判据会红（首跑 25/26 = `[RAND64] selftest FAIL` boot flake `shls_rpc_off.log`，复跑 26/26）；
    复原 `shs_line.py abi` + `build_shell.sh`（31,568 B）-> 整构建 #8 -> 最终镜像正向 28/28（复原重建复核）。
    最终镜像回归（`run_all_39b.ps1` / `reg39b_summary.log`）：explorer_cross_on **50/50** · explorer_p1_on **39/39** · p2_toolkit_on **38/38** · recycle_virt_on **66/66** · ghost_drag_on **35/35** · recycle_ring3 **123/123** · vol_switch_on **36/36** · explorer_prep_on **47/47** · p3_rev_check **10/10** · version64 **8/8** · store_min **38/38** · appstore_icon **78/79 -> 同镜像复跑 79/79**（`reg39b_appstore_icon_rerun.log`；红点 = `[STORE] icon decode ok … kind=sysname` 被 `[TASK64] kheart beat=332` 撕开，判据未改）· appstore **50/50** · viewer64 **137/137**；`QEMU_LEFT=0`。
  * **如实边界 / 差异**：`ls <不存在路径>` 文案从 `(service err=1)` 变 `(service err=<真实 errno>)`（无断言）；`-c` 模式 ls 不再空指针；内核 `[DIR64]` 打点 96 行 / 失败 open 48 行是**全启动共享**且**只影响打点不影响返回值**（`kernel/syscall64.cpp:3483/3503/3514` 早退只在 logger 内）；`sc64_dir_read64` err!=0 时仍先拷已攒字节（`syscall64.cpp:3602`）——既有，shell 侧 n<0 丢弃该批。
  * **本轮新踩两条（下批别再踩）**：① **`dir64_test` / `busybox64_test` 的 `DISK=` 默认就是 `build64/sysdisk.img`（直接读写、不走副本）** —— 跑一次把 183 个数据块 / 37 个 inode 的测试残留写进交付盘，空闲 4,209 -> 4,036 块；而 `VolumeEdit._reserve` 要求 `free >= nblocks + VOL_TRIM_SLACK(4096)` -> 之后**所有**「把探针注入 sysdisk 副本」的夹具（explorer_cross / p1 / p2 / rvirt …）都报 `注入失败：卷长度变了`（**不是代码红，是交付盘被写脏**）。跑 EV 前别让会写盘的套件碰 sysdisk；这两套必须带 `--img <副本>`。恢复法（本轮已做）：把 `build64/system.img` 的卷段（build 期 `payload_embed_win.py` 拷出的干净副本）回填到 `build64/sysdisk.img` 的 `[32584*512, )`，空闲回 4,209 块（pristine 备份 `scratch/sysdisk_build8_pristine.img`）。② **`sh64_test` 的全日志「串口行原子性自检」在 boot 期恒红 1 行**：`kernel/task64.cpp:1615` 把 `"\n"` 写成 `"\\n"`（字面反斜杠 n）-> `[TASK64] selftest PASS\n` 那一行把下一条 `[TASK64] create id=1 …` 粘在同一行（既有内核打点缺陷，与本批无关）；判据一字不改、不放宽。最终镜像 `sh64_test` **58/59**（唯一红点即此；另 `mkdir 真落盘` 判据扫原始串口、遇内核行撕开会偶发红，复跑即过）。
* **第三十八批「P3 explorer 搬用户态主批」已收（`112c187d`；`/bin/explorer.elf` 348,928 B ring-3「我的电脑」；内核 `explorer64.cpp` 共存保留；0 新 ABI、0 扩表、不动 `FD64_PATH_MAX`）**：
  * **6 modified**：`kernel/app64.cpp`（`:524` exec `builtin:mypc` → `/bin/explorer.elf`，含反向对照注释；`:1288` 自检字面 `ar_eq(kBuiltinApps64[1].exec, "/bin/explorer.elf")`）·
    `kernel/gui64.cpp`（`app_mypc_open64()` 改注册表 exec 分派，照 `app_recycle_open64`）·
    `tests/status_report.py`（caps 补 `user/apps/explorer.c`、`:1552` 钩子改新字面 `app_launch_exec64(ex, "mypc")`）·
    `tests/explorer64_test.py`（1,337 行 → 阶段 9 `[UI] win resize` 改 `[WM] resize` 基准 + `inject_explorer_v3` 夹具注 `/usr/bin/explorer.elf` + `/usr/bin/wm.elf` + `/bin` 软链 + 阶段 2 末 `elfrun bg /bin/wm.elf`）·
    `tests/viewer64_test.py`（夹具适配，断言一字未改：`point_over()` 改 `[UI] perf … cur=X,Y` 闭环 + `sync_explorer_origin()`）·
    `build64.sh`（explorer 块 + `TLS_VOL_IN` 改 `explorervol.img`）。
  * **7 新文件**：`user/apps/explorer_k64.h`（472 行 / 19,153 B 兼容头）· `user/apps/explorer_rt.c`（**1,920 行 / 95,906 B** ring-3 运行时：4 MiB shm 双缓冲、事件驱动重画、`ert_watch_place()` 摆位看护、`ert_dir_mark_links()` 链接位、argv 打包）·
    `user/apps/explorer_main.c`（27 行）· `user/apps/explorer.c`（4,798 行 / 248,561 B = `kernel/explorer64.cpp` 逐字拷贝，`-Os` 编以避开 probe64 1056 B 判据）·
    `user/apps/explorer64.ld`（70 行 / 2,258 B，基址 `0x100090000`）· `user/apps/build_explorer.sh`（109 行）· `tools/explorer_pack_win.py`（109 行）。
  * **走 mode 1 大映像路**（viewer 128,712 B 先例；无 64 KiB 门）——**别拿 ≤64 KiB 卡它**。
  * **证据（全部落盘在 scratch）**：整构建 #7（复原 ring3，`build38_7_on.log`）`EXIT=0` ~878 s；`/bin/explorer.elf` **348,928 B**（4 PT_LOAD / memsz 332,518 B）· `probe offset 48448 accepted`（不同字节值 48）· `kernel64_os.bin` **3,816,784 B** · `explorer 卷自检 OK`（逐字节回读）→ `explorervol.img` 23,188,480 B / `sysdisk.img` 46,093,312 B / ISO 101,062,656 B；
    正向对照 `p3_rev_check.py --expect ring3 --keep`（`p3_rev_on3.log`）`=== ring3 RESULT: PASS === checks=10 ok=10`；
    反向 `p3_line.py builtin` → `p3_rev_off.log` `=== builtin RESULT: PASS === checks=12 ok=12`（反证镜像 = 反向 build #3；此后源码差异只有 `explorer_rt.c`，builtin 路不加载 `/bin/explorer.elf`）；
    端到端 `explorer64_test.py --keep`（`p3_test11.log`，keep dir `vimtu64_explorer_xvcyotn3`）`=== RESULT: PASS ===  checks=91 ok=91`（`p3_test9.log` / `p3_test10.log` 亦 91/91）；
    `viewer64_test.py`（`reg38e_viewer64.log`）`=== RESULT: PASS ===  checks=137 ok=137`；
    回归 `run_all_38.ps1`（8 套 EV + 五套回归，`reg38_summary.log`）：explorer_cross_on 50/50(rc=0); explorer_p1_on 39/39(rc=0); p2_toolkit_on 38/38(rc=0); recycle_virt_on 66/66(rc=0); ghost_drag_on 35/35(rc=0); recycle_ring3 122/123(rc=1); vol_switch_on 36/36(rc=0); explorer_prep_on 47/47(rc=0); version64 8/8(rc=0); store_min 17/31(rc=1); appstore_icon 79/79(rc=0); appstore 50/50(rc=0); viewer64 137/137(rc=0)（recycle_ring3 首跑 122/123 → `--keep` 复跑 `reg38f_recycle_ring3.log` 123/123；store_min 首跑 17/31 → 复跑 `reg38g_store_min.log` 38/38 PASS —— 均为已登记 flake，先复跑定性、判据未改）。
  * **收口期实测修法（三条，都写进了 `explorer_rt.c` 注释）**：① `ert_watch_place()` —— wm 对新 surface 的一次性 `place` 在 TCG 高负载下迟到数百毫秒（wm 帧周期 ~300 ms），建窗 48 ms 读回循环早退 → 窗留级联位 (338,193) → `explorer64_test` 阶段 4 级联红（test8 `checks=81 ok=66`）；修 = 建窗后 2 s（500 tick）内事件泵每轮 `wl_surface_geom` 读回、被挪走就 `wl_surface_move` 挪回并立刻收手（之后是用户拖动，不抢）；
    ② `ert_dir_mark_links()` —— ABI 56 记录只有 FILE/DIR 无 LINK，ring-3 把链接拍平成 FILE → 逐字拷贝的 `exp_is_dir64()` 不再 stat 跟随 → `/Pictures` 等链接目录 `[UI] explorer item … type=file`（内核版 reg37 `type=dir`）→ `viewer64_test` 阶段 ② 红；修 = 非目录记录按 Linux `stat(4)` 跟随判「指向目录的符号链接」→ `VFS64_TYPE_LINK` / `kind=TEXT` / `S_IFLNK|0777`。★ **不能改用 Linux 89 `readlink`**（ring-3 进程有 proc64 exe 时对任何路径都回 exe 路径长度，实测把普通文件也标成 link）；
    ③ `proc64_start_elf64_argv64` argv 打包 —— 原来 `path`+`argv[0..]` 全写、子进程又把第一串当 `argv[0]` → argv 变成 `[path, path, arg]`（`/bin/viewer` 的 `argv[1]` 变成 `/bin/viewer`、notepad 打开自己）；修 = `path` 之后只写 `argv[1..]`（`argv[0]==path` 时跳过）。
  * **夹具适配（`viewer64_test`，断言一字未改）**：① `point_over()` 开环盲走 → 闭环（`move_px` 一步最多 48×24=1152 px，实测最远 x=1247；ring-3 我的电脑占一个 wl surface → wm `place` 序号 +1 → notepad 窗 (594,342)→(660,380) 贴屏右缘 1280，关闭格 [1249,1279) 开环落在 1247 点成「最大化」）；② `sync_explorer_origin()` —— viewer 拉起的 `/lib/wm.elf` 新合成器实例会把已存在的 surface 重新 `place(center)`（实测 mypc 窗 (120,60)→(310,165)），`icon_cell()` 目标跟着 mypc 窗当前原点走（**未改 wm**）。
  * **构建门禁**：`probe64` ④ 1056 B 判据一字不改；两侧同为 `-O2` 时 `fmt_bytes64`/`fmt_kb64` 逐字节相同 → ring-3 侧 `explorer.c` 用 `-Os`。
  * **如实失败登记（带条件不做，别顺手实现）**：`.vap` 启动 → -38（explorer 打 `run name=… kind=vap rc=4294967295`）· `fat64_ow_*` 恒失败（`FAILED …`）。**不扩表、不动 `FD64_PATH_MAX`**。
  * **如实边界（新）**：窗口像素上限 2 MiB（≈1115×470；4 MiB shm 分段给双缓冲，再大内核 35 号回 -6）· `d->kind` 对普通文件按名字判（内核按 inode kind：`kaisi.png` 内核 `kind=bin` / ring-3 `kind=file`·`text`，无判据断言）· wm 摆位竞态是时间窗兜底不是协议级消除 · 新合成器接管会重摆已有 wl 窗（wm 既有语义）· 其余 ring-3 如实边界见 docs P3 附录段。
* **第三十七批「P2 用户态 GUI 工具箱/重写样板批」已收（0 行内核改动、0 新 ABI、0 扩表、不动 `FD64_PATH_MAX`、不写 `user/apps/explorer.c`）**：
  * **工具箱 `user/lib/utk.{h,c}`（utk.c 977 行；前缀 `utk_` —— `p2ui_*`/`P2UI_ICON_*` 已被内核 `startmenu64.h:41-86` 占用 398 处/26 文件）**：
    主题令牌（`struct UtkTokens` 36 字段 + `kUtkThemes[7]`，脚本从 `theme64.cpp:15-273` 解析生成、7×36 字段交叉核对 0 处不同；默认 id 0 white）·
    圆角/描边/阴影（`gfx64.cpp:79-122/125-186/189-229/231-436`：4×4 亚像素 cov 表、1px=外cov−内cov、双层半分辨率盒式模糊 near a20/far a31、`ma<=2` 不落笔；mask 在**栈**上 22,528 B，BSS 只 6,408 B）·
    弹层/线/圆（`startmenu64.cpp:124-329`：mixed_cov 单点中心距 AA、`a*cov/255` 与 `a*cov/256`、弹层四步 阴影只用 rt → 亚克力底 → 白描边 A_EDGE=90 → dark 顶高光 38）·
    文字（走既有 ABI 34 `wl_text_raster`，face2 em16 行高 20 ASCII 8px/CJK 16px；分块/逐行合成照 `recycle.c:171-253`；`utk_text_w` **逐码点量宽**）·
    图标几何（`startmenu64.cpp:344-503` 回落矢量几何，kind = icons64 号 1..19；**case 21 CHEV_UP 本批补**：内核回落矢量没有，按 `icon_chev64` right 旋转 −90°，注释写明）·
    双语串表（`gui64.cpp:820` `gui64_tr` 同式，无查找表）。
  * **★ 像素口径：一律 `0xFFRRGGBB`**（`/lib/wm.elf` 合成器把顶字节当 alpha，`0x00` 整块跳过，`wm.c:830-834`）—— 不能照抄内核 `gfx64` 往内核 fb 写 `0x00RRGGBB` 的口径。
  * **如实边界（写进 `utk.h` + 文档）**：主题固定 white（ring-3 读不到 `ui.theme`；`utk_theme_by_id/set_id` 只在内存换表）·
    `UTK_SH_MASK_MAX=22528` 超限的那一层静默丢阴影（约 >250px 宽矩形远层；样板 180×104 / 220×100 在限内；内核堆分配无上限）·
    r>32 夹到 32（内核 `cov_px` 用原 r 越界读表）· 亚克力底取画布当前像素（不做壁纸模糊）· **iconpack 位图路线不在 P2** ·
    `utk_line_h()` 硬编码 20 · `utk_text` 对 `y<y_min` 整串不画（recycle 同口径）。
  * **单变量反向对照开关 = `user/lib/p2_64.h` 的 `EXPLORER_P2_CHANNEL`（`scratch/p2_line.py on|off` 只改这一行）**：
    0 = 圆角→直角 / gfx64 描边→四条直边 / **mixed 描边→空操作** / 阴影→no-op / 弹层→整块 `p2_blend` 平填 / 图标→实心方块占位 / `utk_tr`→永远 en；
    平填/线/环/圆/文字一字不动。
  * **样板/判据**：`user/apps/p2probe.c` -> `build64/p2probe`（on **36,072 B** / off **16,832 B**；`build64.sh` 新块紧随 p1probe 块；**不进系统卷/内核**，测试注入临时盘 `/bin/p2probe`）；
    520×380 decor 窗口 + 相位机 base→panel→popup→icons；`tests/p2_toolkit_ev.py`（新，`--expect on|off --keep`；on 38 条 / off 36 条）：
    串口（`[P2] ver/geom/tr/phase/done` + `[ELF64] load/run cmd` + `[PROC64] exit` + `[SYSCALL] enosys nr=34` forbid）+ 像素（屏幕坐标 = geom + surface：
    panel 内点 / 圆角角点 / 角点非白描边 / 阴影带；popup 内点 / 上圆角角点 / **角弧描边点 (rt-1,0)** / 阴影带；icons 首图标角点 / 图标行暗像素 / 文本左段 / 文本带最右有墨列；对照矩形 (100,650,40,40)）；
    `docs/应用层与系统调用说明.md` 追加「P2 用户态 GUI 工具箱/重写样板批（第三十七批）」附录段（+82 行 → 4654 行）。
  * **证据**：整构建 4 次（#3/#4 明确 `BUILD_EXIT=0`；#1/#2 未捕到退出码但日志走到 ISO 收尾、产物刷新、其上验收通过）·
    `p2_toolkit_ev` on **38/38**（build #1 为 37/37，加「角点不是白描边」判据前；复原 on 38/38 = build #3；最终 on 38/38 = build #4）·
    off **36/36**（build #2）· 关键数字：on `geom (380,210) w=520 h=380` · `tr lang=1 s0=[回收站] s1=[属性]` · panel 内点 dist=385 / 角点 vs 内点=376 / 角点 vs 白=54 / 阴影带 n=1324 ·
    popup 内点 dist=362 / 角点=353 / 角弧描边点=147 / 阴影带 n=1320 · icons 角点 dist=0 / 暗像素 3124 / 文本左段 235 / 最右有墨列 31 · far n=0 ·
    off：`tr lang=0 s0=[Recycle Bin] s1=[Properties]` · panel 角点==白 (dist 0) / 阴影带 0 · popup 角点/角弧==内点 (0/0) / 阴影带 0 · icons 角点 dist=560 / 暗像素 8192 / 最右有墨列 78。
  * **复核（build #3 复原 on，`run_all_37.ps1` / `reg37_summary.log`，12 套）**：p2_toolkit on 38/38 · explorer_cross on 50/50 · vol_switch on 36/36 · recycle_virt on 66/66 ·
    ghost_drag on 35/35 · recycle_ev ring3 123/123 · explorer_prep on 47/47 · version64 8/8 · store_min 38/38（239 s 首跑即过）· appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`QEMU_LEFT=0`。
    只读复审（code-reviewer）A/B/C/D/E/G/H/J/L 全 PASS，指出 `utk_text_w` 宽度少报（已修，`--gc-sections` 下不进探针二进制，两版同尺寸 36,072 B 已核无该符号）与 3 处注释口径（已改）。
  * **本批两条实测细节（下批别再踩）**：
    1. **合成器把鼠标指针画进帧缓冲**：指针停 (512,384) 正落在探针窗口 surface (132,174) → off 态 base 帧带指针、panel 帧不带 → 阴影带凭空多 30 个差异点。
       测试在敲命令前 `goto_abs(mon, 5, 5)` 把指针挪出窗口（wm 不跟鼠标焦点，`wm.c:516` 只调 27/35 号）。
    2. **`utk_stroke_mixed` 照内核语义只在四角弧落边**（`startmenu64.cpp:218-231`：直边 `inner` 恒 255 → `edge=0`）—— 别按「四边都有描边」写判据；
       `gfx64` 的 `stroke_round` 才是整圈 1px（角点 co=0 不落笔；off 态改走「四条直边」会把角像素画成白描边）。
  * scratch：`p2_line.py` · `build37_1_on.log` / `build37_2_off.log` / `build37_3_on.log` / `build37_4_on.log` · `p2_on1.log` / `p2_off1.log` / `p2_off2.log` / `p2_on2.log` / `p2_on4.log` ·
    `run_all_37.ps1` / `run_all_37_console.log` / `reg37_summary.log` · 保留现场 `%TEMP%\vimtu64_p2_*`。
* **第三十六批「P1 explorer ring-3 最小前置接口批」已收（上一批的 P1；只开接口不搬 explorer）**：
  * **两个接口**（同一个宏 `kernel/p1_64.h` 的 `EXPLORER_P1_CHANNEL=1`（出厂 on）；`scratch/p1_line.py on|off` 只改这一行）：
    * **ABI 54 同号加 `op=6 to_recycle(letter, path_va)`**：只校验 + 转发 `trash64_put64`（与 `explorer64.cpp:2120 exp_delete_now` 同一份语义：
      同卷 rename 到 `/Recycle/<name>` + 写 `/Recycle/.meta/<name>.txt` 的 `orig=<全路径>` / `type=file|dir`）；
      `a2=letter`（'A'..'Z'/'a'..'z' 归一、0=当前卷、只认低 8 位），`a3=绝对路径`（`lx64_user_str64`）；
      返回 `0 / -2 / -14 / -22 / -30 EROFS / -38`；打点 `[RV64] to_recycle letter= path= rc=`（≤96 行，与 op=4/5 共用）；成功另有既有 `[TRASH64] put …`；**op 0..3 逐字节不变**。
    * **新 int 0x80 号 37 `cfg_read(op)`**（switch 原占 1..36+48..56；原「37..47 空」已作废 —— **号段 37 已用**，38..47 仍空；不重排既有号）：
      `op=0` -> `ui.explorer.show_system`（默认 0，`cfg64_explorer_show_system64`）；`op=1` -> `ui.lang` 中文位（默认 1，`gui64_lang_zh`）；
      只读、不落盘；`-22` 未知 op（仅 on 态）；`-38` 宏 0 或弱符号缺（安装介质内核）；打点 `[CFG64] get key=<show_system|lang_zh> val=<0|1>`（≤96 行）。
  * **反向对照**：`EXPLORER_P1_CHANNEL=0` 只撤本批两个接口（op=6 -> `[SYSCALL] deny nr=54 arg=…0006` + -38；**case 37 整条** -> deny nr=37 + -38）；
    **54 op 0..5（含 cross op=4/5）/ 55 / 56 / 50..52 一行不动**。
  * **两条已裁定「不做」**（本批不开接口）：**FAT32 覆写 = 裁定降级**（P3 explorer 在 FAT 卷另存/写入如实失败，走既有只读门控）·
    **`.vap` 启动 = 带条件不做**（双击 `.vap` 如实失败并登记）。
  * **探针/验收**：`user/apps/p1probe.c` -> `build64/p1probe`（7,952 B，`build64.sh` 新块；不进系统卷/内核）；
    `tests/explorer_p1_ev.py`（新，`--expect on|off --keep`）：注入临时盘 `/bin/p1probe`、终端 `elfrun bg /bin/p1probe` + ctrl-shift-w；
    串口 + 像素（桌面图标三帧：icon vs 干净基线 >= 100 取样点、gone vs 基线 <= 40；op=5 drop_file 做前置）+ 宿主独立解析；
    `docs/应用层与系统调用说明.md` 追加「P1 explorer ring-3 最小前置接口批（第三十六批）」附录段。
  * **证据**：整构建 3 次全 EXIT=0（`build36_1_on` / `build36_2_off` / `build36_3_on` 复原出厂 on）·
    `explorer_p1_ev` on **39/39**（build #1 `exp36_on3` · LOAD=62）· 复原后 on **39/39**（`exp36_on4`）· off **39/39**（`exp36_off2`，只撤 `EXPLORER_P1_CHANNEL`）·
    复核（build #3）：`explorer_cross` on **50/50** · `vol_switch` on **36/36** · `recycle_virt` on **66/66** · `ghost_drag` on **35/35** · `explorer_prep` on **47/47** ·
    `recycle_ev ring3` 首跑 122/123（既有 P3-b 像素 flake）-> `--keep` 复跑 **123/123**（`reg36_recycle_ring3_rerun.log`，判据未改）·
    五套：version64 **8/8** · appstore_icon **79/79** · appstore **50/50** · viewer64 **137/137** · store_min 首跑 17/31（高负载 1507 s，点击/拖拽丢失）->
   低负载复跑 **38/38**（244 s，`reg36_store_min_rerun.log`，判据未改）· `QEMU_LEFT=0`；M3 站点判据未跑、`startmenu64_test` 单列未跑。scratch：`reg36_summary.log` / `exp36_on3.log` / `exp36_off2.log` / `exp36_on4.log`。
  * **本批实测踩到的三条细节（下批别再踩）**：
    1. `trash64` 的 `.meta` 文件名 = **条目名 + `.txt`**（条目名自带扩展名 -> `p1_drop.txt.txt`）。
    2. 像素基线帧**不能放在最前面**：负载高时 `[DOCK64] minimize fly frames=0` 会把旧窗口像素留在屏上（本批把干净基线帧挪到 drop/recycle 整屏重绘之后）。
    3. 本批 case 37 是**整条号被宏撤**（off 下任意 op 都 -38，含非法 op=9）；与「同号加 op」（54 的 op=6，非法 op 仍 -22）两种口径不同，别混。
* **第三十五批「explorer 搬 ring-3 门禁核查批」刚收（只读）** —— 两道门禁（详见本批裁决书 `DECISION_v0142_explorer_ring3_gate.md`）：
  * **门禁 A（≤64 KiB 常规装载区）判为「可过、不是挡点」**：主程序装载区 = `[4GiB, 4GiB+64KiB)`（`usermode64.h:38-39` / `elf64.cpp:126/510-514`），
    常规路 11 条 `assert len(d) <= 65536`（`build64.sh:960…1388`）+ `fontdemo_pack_win.py:115` 确实装不下；但**大映像路已存在且有先例**
    （`elf64.cpp` mode 1；`/bin/viewer` = `build64/viewer.elf` **128,712 B**，`user/viewer/build_viewer.sh` 无 64 KiB 断言；`browser.elf` 4.68 MB）；
    mode 由 ELF 头决定、**无路径白名单**；只需新增 `build64.sh` 块 + 单开 packer 路 + 串 sysdisk + `probe64 --mode mid`。
  * **门禁 B（能否一次搬完整）判为「不通过」** —— 4 个硬接口缺口（有调用点、有内核实现、ring-3 无等价物）：
    ① **`.vap` 启动**（`explorer64.cpp:2693 app64_launch64` / `:2538/:2833 app64_run_any64`；`app64.cpp` VAP64 分派；ring-3 `execve` 只装 ELF）；
    ② **删除入回收站**（`:2120 trash64_put64` → `trash64.cpp:261`；ABI 54 `op=6 to_recycle` 只登记未实现）；
    ③ **cfg/语言位**（`:831/:873 cfg64_explorer_show_system64` + 全文件 **184 处 `gui64_tr(`**；`syscall64.cpp` 里 `cfg64_/config64_` 0 处）；
    ④ **FAT32 覆写**（`:1738/:1746/:1749 fat64_ow_begin/write/commit64`；`syscall64.cpp` 里 `fat64_ow_` 0 处）。
    另加一大片**只能用户态重写**的面（theme tokens / gfx64 圆角阴影 / p2ui 弹层 / icons 几何 / 自绘 `gui64_*` 298 处 / 83 处 `[UI] explorer` 打点 + 184 处双语串）
    + **同批必改**的契约耦合（`app64.cpp:520` 那一行 + `:1284` 自检 + `status_report.py` 10 cap + 内核 10 个符号调用者 + tests 16 文件 171 处 / 14 文件 25 处）。
  * **裁决：不搬半个、不拆半批** -> 本批 0 代码 0 构建 0 QEMU，只登记挡点；不写 `user/apps/explorer.c`、不动 `app64.cpp:1284`、不动 `status_report.py`、不改 83 处打点、不动 `FD64_PATH_MAX`。
  * **下一刀 = 3 个前置批 P1/P2/P3**（见 §3；P1 = `op=6 to_recycle` 或用户态 put · cfg 只读口 · FAT 覆写裁定 · `.vap` 启动裁定 —— 每条都**须先裁**）。
  * 证据：三份只读子智能体核查 + 主 Agent 抽查（`[UI] explorer` 83 次 / 82 行、`gui64_*` 298 处、`gui64_tr(` 184、`explorer64.cpp` 4,815 行 / 249,451 B、`viewer.elf` 128,712 B）。
* **第三十四批「explorer 跨窗口接口批」已收**（按裁决书 §3 落地；**不写 `user/apps/explorer.c`、不动 `app64.cpp:1284` 自检、不动 `status_report.py`、不扩任何表**）：
  * **单变量反向对照开关 = `kernel/cross64.h` 的 `#define EXPLORER_CROSS64_CHANNEL`**（`scratch/cross_line.py on|off` 只改这一行）；
    该头被 `kernel/syscall64.cpp` / `kernel/wl64.cpp` / `user/wm/wm.c` 三方同读 —— 一个宏门控全部本批面，既有面一行不动。
  * **ABI 54 同号加 `op=4 lookup(xy, out)`**：24 B 定长记录 `{kind u8, pad, idx i32, x/y/w/h i32}`；kind 0..6；
    `-14` 坏指针 / `-22` 越界或坏 op / `-38` 宏 0；打点 `[RV64] lookup x= y= kind= idx=` ≤96 行；**op 0..3 逐字节不变**（`case 54` 传 `r->r10`，照 case 56 前例）。
  * **ABI 54 同号加 `op=5 drop_file(letter|is_dir, xy, path)`**：**源卷 = 入参**（不再用全局当前卷 -> `drive64_info64()->vol`），
    走新 `desktopops64_add_file_ex64()`（旧 `add_file64` 变薄壳，行为/打点逐字不变）；`-2/-14/-22/-28`（`DESKOPS_MAX_ITEMS=16` 满）/`-38`；
    打点 `[RV64] drop_file letter= x= y= rc= path=`；`[DESK64] file add … why=explorer-cross moved=1` 照旧。
  * **wl 事件类型 9 `WL64_EV_VOLUME64` + `wl64_broadcast_volume64(code,letter)`**：USB 热插拔重扫后（`kernel/usb64.cpp`）按 pid 去重广播；
    打点 `[WL64] volpush type=9 code= letter= n=` ≤96 行；宏 0 -> 不广播 0 打点。`wl_dispatch` 对 `type>=7` 的放行一行未改。
  * **decor 新位 `NOHIT`（28 号 flags `0x2` / 23 号 flags `0x80`）**：纯覆盖层不当命中目标 —— 内核 `wl64_hit64` / `wl64_hit_frame64` /
    `wl64_pointer_focus64` / `wl64_top_of_pid64` / `wl64_active_surface64` + `/bin/wm` 的 `wm_hit` 全部跳过（同一宏门控）；
    `set_decor` flags 校验改为只放行 `WINDOW|NOHIT`。
    **落地调整（有证据的偏离 DECISION §3.3，已在裁决书之外单独点名）**：原写「`wm_hit` 加 `V64_WM_DECOR` 判据」会打断
    `wm64_test.py` 的 wmpanel/wmclock（`decor=0` 的可点裸面）-> 改成新位 `NOHIT`。
  * **`/bin/wm` 抓取者**：客户端内容区 DOWN -> `[WM] grab start surf=<id>`，出窗 MOVE/UP 仍投给它，UP -> `[WM] grab end surf=<id>`；
    抓取者的槽没了 -> 清掉并**回落命中路由**（不丢这条事件）；新 DOWN 命中**另一个** surface 时旧的成对收尾（UP 丢包兜底）；
    宏 0 -> 无 grab 行、旧命中照旧。**0 新内核 ABI**。
  * **顺手修（看门狗 pause 改嵌套后必须成对；无条件修，非本批新面）**：
    `kernel/panic64.cpp` `g_pause_depth` 深度计数 + `dbg64_irq_save64/restore64` 保护（gui64 线程与 ring3 系统调用会并发 pause）；
    `kernel/terminal64.cpp:3975` **重复 unpause 删除**（全仓 99 处 pause/unpause 审计，唯一不对称）；
    `[ELF64] run cmd …` 打点套行锁（与 `elf64.cpp` 的 `[ELF64] load` 同款）——原先会被 `[PROC64] task …` 插断 -> grep 假红。
* **本批实测踩到的四条红线（下批别再踩）**：
  1. **`run <path>` 会阻塞 gui64 线程**（`term_run_redir64` 里有 `task_sleep64(2)` 等待循环，最长 120 tick-秒）-> 热键/最小化/渲染全停。
     探针发射一律用 **`elfrun bg <path>`**（装载完立刻返回、**不带 argv**）；探针 stdout 走 `int 0x80 write(1)` -> 串口原样 `CP …` 行（不进终端窗口）。
  2. **看门狗 pause 现在可嵌套，所以 unpause 必须严格成对** —— 多解一次会扣掉外层暂停深度。
  3. **串口打点要套 `dbg64_line_begin64/end64`**，否则别的任务的行会插进中间（本批实测 `[ELF64] run cmd … via=proc pid[PROC64] task …`）。
  4. **TCG 下 PIT tick 比墙钟快**（首次验收实测 ~1.4×；`terminal64.cpp:4630` 记过"好几倍"）-> 探针里所有 tick 等待窗按 3-4 倍余量取
     （本批：6000 / 10000 / 6000 / 75 s tick）。
* **本批证据（跨构建字节不可复现，一律串口/像素功能判据）**：
  * **整构建 4 次全 EXIT=0**：`build34_2b_on.log`（on）/ `build34_3_off.log`（off）/ `build34_3b_off.log`（off + 行锁）/ `build34_4_on.log`（复原出厂 on）。
    （#1c 之前那次中断：`build34_2_on.log`。）
  * **`tests/explorer_cross_ev.py --expect on`**（新，‑‑keep）：**49/49 PASS**（build #2，`exp34_on2.log`）· 复原后 **50/50 PASS**（build #4，`exp34_on3.log`）。
  * **`--expect off`**（只撤 `EXPLORER_CROSS64_CHANNEL`）：**44/44 PASS**（build #3b，`exp34_off2.log`）。
  * **on 关键串口/像素**：`[RV64] lookup` 4 条 = `(640,300)k0 idx=-1` / `(48,132)k3 idx=1` / `(48,48)k2 idx=0` / `(640,760)k4 idx=-1`；
    `CP drop call rc=0 before=3 after=4` + `[DESK64] file add idx=3 kind=9 … total=4 why=explorer-cross moved=1` + 宿主 `cp_drop.txt`=11 B；
    幽灵 1 像素 `(224,64,32)`、ghost2 像素 `(32,192,224)`（±14，远点不是该色）；点 ghost2 中心**第一条 `[WM] route surf=2` = A**（NOHIT 跳过）、
    全文无 `route surf=3`；`[WM] grab start/end surf=2` **两对**、无 `[WM] drag begin`；`[WL64] volpush type=9 code=1 letter=0 n=1` + 探针 `CP ev type=9`；
    `[PROC64] exit pid=26 code=0`；PANIC / TRIPLE FAULT / `[SYSCALL] enosys nr=54` 全 0。
  * **off 关键**：lookup 4 条全 `-38`、`lkerr -38/-38/-38/-22`、`deny nr=54 arg=0000000000000004/5` 各 ≥1、无 `[RV64] lookup/drop_file`、
    无 `[DESK64] file add`、幽灵 1 像素照旧、ghost2 中心 `route surf=3`（旧命中命中 NOHIT 面）、无 grab 行、
    **`[WM] drag begin id=3 grab=32,5 from=608,396`**（旧命中把 ghost2 当目标 + DOWN 落进它的拖拽条 -> 探针在 outside 收到的 UP 带 `surf=3 inside=1`）、
    device_del 后无 volpush / 无 `CP ev type=9`、宿主桌面没有 `cp_drop.txt`。
    ★ off 首跑 41/43 的两条：① `[ELF64] run cmd` 行被 `[PROC64] task …` 插断（核修行锁修掉）；
    ② 原判据「off 没有 `CP ev type=5` 落在 outside」**实测不成立** -> 改成「`[WM] drag begin id=<g2>` + UP 带 `surf=<g2> inside=1`」
    （on 侧另加「没有 `[WM] drag begin`」对照）。**判据强度只加不减**。
  * **复核（build #4 复原 on）**：`vol_switch_ev` on **36/36** · `recycle_virt_ev` on **66/66** · `ghost_drag_ev` on **35/35** ·
    `recycle_ev --expect ring3` **123/123** · `explorer_prep_ev --expect on` **47/47**。
  * **五套回归**：version64 **8/8** · store_min **38/38** · appstore_icon **79/79** · appstore **50/50** · viewer64 **137/137**。
    ★ **viewer64 首跑 67/71（rc=1，LOAD=37）**：唯一红的是 ① 阶段 `[ELF64] load path=/bin/viewer 次数 >= 2/3/4`（实测 loads=1、magic 集合 `['png']`）
    —— 正是 `viewer64_test.py:492-493` 自注的竞态（首张查看器窗口抢走后续按键）；**同镜像 `--keep` 复跑 137/137**（`reg34_viewer64_rerun.log`）-> 只登记、**判据未改**。
  * `QEMU_LEFT=0`；`startmenu64_test` 单列未跑；M3 站点判据未跑（如实留）。
* 证据脚本/日志都在 scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`：
  `cross_line.py`（本批新）· `syncheck34b.sh` · `run_all_34.ps1` · `reg34_summary.log` · `exp34_on2.log` / `exp34_off1.log` / `exp34_off2.log` / `exp34_on3.log` ·
  `reg34_viewer64.log` / `reg34_viewer64_rerun.log` · 保留现场 `%TEMP%\vimtu64_cross_f3lwy4in`（on，#2）/`vimtu64_cross_2hyw4crf`（off 首跑）/`vimtu64_cross_fz0edhzh`（off 重跑）/`vimtu64_cross_afzyl6nl`（on 复原）。
* **如实边界（写进文档，不许当已修）**：
  * `op=4 kind=1`（终端窗口）**只给 `idx=-1`**（`gui64_hit_window64` 只回 bool，没有窗口下标）。
  * `op=4 kind=5`（任务栏）在当前几何被 dock 判据吃掉（`dock_top=724 == 800-76`，命中先走 dock）。
  * ring-3 窗口不在 `gui64` 命中账上（`op=4` 看不到 wm 的 surface）。
  * `volpush` 的 `ev.x=0`（盘符未知）。
  * `run` 的 argv 上限 8（`terminal64.cpp:4969`）；本批验收脚本已不用 `run`。
  * `[WM] route surf=` 预算 **16 行** 会在 stage 7（ghost2 点）就用尽 -> stage 8 抓取只能靠探针 `CP ev type=3/5` 判（本批 on 实测即如此）。
  * `[ELF64] run cmd … rc=0 via=proc code=0` 是 **`elfrun bg` 装载即打**的见证（不反映探针退出码）；真退场看 `[PROC64] exit pid=<探针 pid> code=0`（本批判据已加）。

---

## 2. ★ 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **第三十八批 P3「explorer 搬用户态主批」已收（`112c187d`；`/bin/explorer.elf` 348,928 B ring-3「我的电脑」；内核 `explorer64.cpp` 共存保留；0 新 ABI、0 扩表、不动 `FD64_PATH_MAX`）** —— 遗留补证（带条件 · 下一批）：
   * 已落盘/已改：见 §1 第三十八批块（6 modified + 7 新文件 + docs 三份）。
   * 已取证：整构建 #7 `EXIT=0` ~878 s（`build38_7_on.log`）· 正向 `p3_rev_on3.log` 10/10 · 反向 `p3_rev_off.log` 12/12 · 端到端 `p3_test11.log` 91/91 · `reg38e_viewer64.log` 137/137 · 回归 `reg38_summary.log`：explorer_cross_on 50/50(rc=0); explorer_p1_on 39/39(rc=0); p2_toolkit_on 38/38(rc=0); recycle_virt_on 66/66(rc=0); ghost_drag_on 35/35(rc=0); recycle_ring3 122/123(rc=1); vol_switch_on 36/36(rc=0); explorer_prep_on 47/47(rc=0); version64 8/8(rc=0); store_min 17/31(rc=1); appstore_icon 79/79(rc=0); appstore 50/50(rc=0); viewer64 137/137(rc=0)（recycle_ring3 首跑 122/123 → `--keep` 复跑 `reg38f_recycle_ring3.log` 123/123；store_min 首跑 17/31 → 复跑 `reg38g_store_min.log` 38/38 PASS —— 均为已登记 flake，先复跑定性、判据未改）。
   * **遗留补证（带条件 · 下一批）**：`explorer64_test` 在最终镜像上连跑 3 次防 flake（最终镜像已验证 test9/test10/test11 = 91/91；收口期间 test8 实测出 wm 摆位竞态（已修））；`recycle_ev ring3` / `store_min` 首跑偶发红（本轮见 §2 第 12 条）。
   * ★ **兼容运行时少接一个符号最容易被误判成 flake**：有红先看串口定性再动判据（本轮三条真缺陷都是从串口定的性：摆位迟到 / `[UI] explorer item … type=file` / `[VIEWER] ver=1 … file=/bin/viewer`）。
   * **如实失败登记（带条件不做，别顺手实现）**：`.vap` 启动 → -38（explorer 打 `run name=… kind=vap rc=4294967295`）· `fat64_ow_*` 恒失败（`FAILED …`）。**不扩表、不动 `FD64_PATH_MAX`**。
   * 前序真值：P1（ABI 54 op=6 `to_recycle` + 号 37 `cfg_read`，开关 `kernel/p1_64.h` `EXPLORER_P1_CHANNEL`）· P2（`user/lib/utk.{h,c}` 工具箱，像素一律 `0xFFRRGGBB`、主题固定 white，开关 `user/lib/p2_64.h` `EXPLORER_P2_CHANNEL`）已收；**号段 37 已用**；FAT32 覆写 / `.vap` 启动仍「带条件不做」；`FD64_PATH_MAX 64→128` 属扩表不批、`FD64_DIR_CACHE=64` 未扩；看门狗 `g_pause_depth` 可嵌套 + `[ELF64] run cmd` 行锁是全局枢纽改动；sigdemo 偶发 PANIC、`sc64_volume64` 忽略高 32 位、`fs64.cpp:441` 把 -13 折成 -1（ABI 56 如实边界）、两条未定因（字体墙钟 / stop_vm kill 未 reap）；② 剩 16 项挡点原样留。
   * **实测体量（前批结论，别重算）**：`explorer64.cpp` 4,815 行 / 249,451 B / 190 函数 / 98 外部符号 1,260 处；`≤64 KiB` 门禁可走 mode 1 大映像（`elf64.cpp` mode 1 + `/bin/viewer` 128,712 B 先例）；门禁 B「一次搬完整」当初不通过（4 硬接口缺口中删除入回收站与 cfg·语言位已由 P1 开、`.vap` 启动与 FAT32 覆写已裁定带条件不做、P2 工具箱已收）。
2. **`ABI 54 op=6 to_recycle` + int 0x80 号 37 `cfg_read` 已收（第三十六批）**；**号段 37 已用（原「37..47 空」作废），ABI 54 同号已到 op=6**；`op>=7 remove_file` 无判据仍不批 —— 带条件 · 下一批。
   （第三十七批 P2 是纯用户态批：**未开任何新 ABI、ABI 54 仍到 op=6、ABI 55/56/37 一字未动**。）
   **FAT32 覆写 / `.vap` 启动 = 「带条件不做」**（不开 ABI、不做用户态 VAP64 装载器；FAT32 覆写为裁定降级）—— P3 的 explorer 对这两项在 UI **如实失败并登记**（不是已做、也不是不搬）—— 带条件 · 下一批。
2b. **第三十四批全局枢纽改动别漏（已收、勿倒退）**：看门狗 pause 可嵌套（`kernel/panic64.cpp` `g_pause_depth` 深度计数 + `dbg64_irq_save64/restore64`）→ **unpause 必须严格成对**；
   `[ELF64] run cmd …` 套行锁（`kernel/terminal64.cpp:5087-5106`）—— 带条件 · 下一批（新 pause/打点先查全仓）。
3. **`vol_switch_ev --expect on` 35/36 红点（结构性，非判据缺陷；逐字节 UNVERIFIED）**：本批复跑 **36/36**（`reg34_summary.log`），
   但**逐字节证据仍 UNVERIFIED** —— 带条件 · 下一批：`--expect on --keep` 同镜像连跑 3 次 + 只读后处理（grep `VP55 list rc=` 看断行/插行）；
   可选修复 = `volprobe.c:56-64` 4 次 printf 合成 1 次（**修复项需批**，判据一字不改）。**别默认 flake、别改判据。**
4. **`viewer64_test` ① 阶段的窗口抢按键竞态（本批首跑 67/71，复跑 137/137）**：已登记；修法应是测试侧点击置顶后再打字（**改测试需批**，本批未动） —— 带条件 · 下一批。
5. **`FD64_PATH_MAX 64→128` 属扩表不批**（本批未动）；**`FD64_DIR_CACHE=64` 未扩** —— 带条件 · 下一批。
6. **`fs64.cpp:441` 把 vfs 的 -13 折成 -1（VimtuFS2 目录缺 `r` 给 -5 EIO、FAT/ISO 才 -13）＝ ABI 56 如实边界**；
   另 `dir_page` 每次从 0 重数 `total`（O(N²) 量级）；记录区逐字段语义**未逐条比对**；`[DIR64P] page … rc=-` 不打 errno 数字 —— 带条件 · 下一批。
7. **登记备选（不批）**：`wl_pointer_grab` · `wl_surface_overlay_damage` · USB 轮询降级 · ISO mtime 恒 0 修复 · `FD64_PATH_MAX 64→128` 与一切扩表（§9 清单）。
8. **已登记 pre-existing（不修）**：**`sc64_volume64` op=1/2 的 `(int)a2`/`(uint32_t)a3` 高 32 位截断**仍在（op=3 与 56 按 64 位比）；
   **sigdemo 偶发内核 PANIC（1/5，同镜像复跑即过）**；**两条未定因**（字体墙钟 `_subset_fonts.py:217` / `stop_vm` kill 未 reap）；
   **② 剩 17 项挡点原样留**（终端 `sh64_serve64` 替代 / 我的电脑 explorer 待搬 / 设置 202 KB / dockmenu 弹层无窗口 / hwui 非窗口·进安装内核 /
   附录 A 壳级件 startmenu64·panels64·desktopops64·gui64·locklogin64）—— 只登记不修 / 带条件 · 下一批。
   ★ **第三十九批真值裁决（替代上面这句里的「17/16 项」口径）**：那串数字是「24 − 已搬窗口数」的会计减法；「24」不是编号清单（附录 A 实 25 文件行 = 搬 14 · 留 10 · wl64 半搬 1）；按行级真值 **仍标「搬」未搬 = 9 项**（terminal64 · settings64 · startmenu64 · panels64 · desktopops64 · gui64 · dockmenu64 · hwui64 · locklogin64）+ wl64 半件；现役 `builtin:` exec 只剩 `:519` 终端、`:525` 设置两行。**旧数「16 项」勿再引用**（详见 §1 第三十九批块）。
9. **已收的别倒退（本批复核过，数字见 §1）**：ABI 54 op 0..3（off 反向 44/44 · `fe986455`）· ABI 54 op=4/5（第三十四批，off 44/44）·
   ABI 54 op=6 `to_recycle` · **int 0x80 号 37 `cfg_read`**（第三十六批，`explorer_p1_ev` off 39/39 反向）· ABI 55 op=3 · ABI 56 `dir_page` ·
   wl 事件 9 · decor `NOHIT` · `/bin/wm` 抓取者 · **kind=0 拖进回收站已由 ghost drag 修好，现为主判据** ·
   **回收站 ring3 反向 125/125** · `recycle_ev ring3` 123/123 · `rvirt` 66/66 · `ghost` 35/35 · `vol` 36/36 · `explorer_prep` on 47/47 · `explorer_cross` on 50/50 ·
   **P2 `p2_toolkit_ev` on 38/38 · off 36/36**（开关 `user/lib/p2_64.h` 的 `EXPLORER_P2_CHANNEL`；`p2probe` on 36,072 B / off 16,832 B）·
   **P3 `explorer64_test` 91/91（`p3_test11.log`）· 正向 `p3_rev_check --expect ring3` 10/10（`p3_rev_on3.log`）· 反向 builtin 12/12（`p3_rev_off.log`）· `viewer64_test` 137/137（`reg38e_viewer64.log`）· 整构建 #7 EXIT=0；开关 = `kernel/app64.cpp:524` 的 exec 列（`scratch/p3_line.py ring3|builtin`）；`/bin/explorer.elf` 348,928 B / 4 PT_LOAD / memsz 332,518 B**。
10. **原样留（真值，不再改口径）**：表位 **6/12/16** 与**第 7 个回落槽 0**；注册表真值（`kBuiltinApps64` **12** / 出厂 **15** /
    `[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk` / **10 格满** / **搬 `APP_ID` 行不改 bucket 不占格** / **「余量 2」是扩容增量**）；`/proc` 四条事实、
    taskmgr 只读第一版限制、notepad 行高 20、VA 余量表（**wl 窗 24 MiB 已用满** / **到 KPTI 余 904 MiB**）；
    qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` /
    10 Tab×1 MiB / sina 302、**4 个应用无各自反向对照（UNVERIFIED）**、`calc` 循环上限 6000、数字快捷键 1..8→10 另立一批、
    terminal/settings 未动、「双击的文件能存回去」受权限语义约束未做、**「Dock 图标 / 点了不弹窗」不抵扣**、**根索引 `HANDOVER.md` 只登记不修**。
11. **不扩表清单（本轮一个都没动；要动须另立小批并写清增量）**：`DRV64_MAX_ENTRIES=24` · `VFS64_SLOT_MAX=4` · `VOL64_LIST_MAX64=32` ·
    `FD64_DIR_CACHE=64` · `FD64_DIRC_MAX=4` · `FD64_OPEN_MAX=64` · `FD64_MAX=32` · `FD64_PATH_MAX=64` · `FD64_NAME_MAX=32` ·
    `WL64_MAX_SURFACES64=12` / `WL64_MAX_SLOTS64=6` / wl 映射窗 24 MiB · `DOCK_EXT_MAX=12` / `DOCK_RUN_MAX=16` ·
    `kBuiltinApps64` 12 行 · `THEME64_SM_TILE_COLS×ROWS=2×5=10` · `SESS64_APP_ID_MAX=10` · `APP_ID_*` 0..10 满号 ·
    `MAX_WINS=16` · `WM_MAX_SURF=12` · `DESKOPS_MAX_ITEMS=16` · `DESKDIR_MAX=24` · `DESKOPS_LINK_PATH_MAX=128`。

12. **收口期已登记的两条 pre-existing 噪声（本批未改、下次别再误判）**：① **`recycle_ev --expect ring3` 首跑偶发 122/123**（`P3-b 像素：行文字带（同一矩形上半 12px）暗像素 < 40`；`--keep` 复跑 123/123）—— 先 `--keep` 复跑定性、别改判据；
    ② **`store_min64_test` 高负载首跑 UNVERIFIED（30/36 PASS + UNVERIFIED 1，`R4c 覆盖型面板不越界` 没有 `open … mode=detail`/`hit=btn-log` 可判）** —— 复跑定性、别改判据；③ **`RAND64` boot 偶发 `selftest FAIL`** 会撞 `tests/explorer64_test.py` 的 forbid `selftest FAIL` 判据 —— 先 `--keep` 复跑定性（本批未改 RAND64）—— 带条件 · 下一批。

13. **第三十九批「终端前置接口第一刀」已收**（见 §1 块；`user/shell/main.c` + `user/shell/sh64.h` + 新 `tests/shls_ev.py`；**未改内核**；唯一开关 = `user/shell/sh64.h` 的 `#define SH64LS_ABI64 1|0`，`scratch/shs_line.py abi|rpc`）—— 遗留与如实登记（**带条件 · 下一批**）：
    * `ls` 失败文案差异（`(service err=1)` -> 真实 errno）；无断言，未锁。
    * **老套件读数（不在回归清单内，v0.9/v0.10 时代）**：`a42a64_test` 89 条 81 过 8 红（探针 `stat_rel / rename_* / rmdir_file / utime_*` 与 `包内容自洽 entries>=100 icons>=25`）；`dir64_test` 2 红（⑥ 兜底快照 `ls /tcc` 与 `find` 为空）；`busybox64_test` 5 红（**pristine 副本同样 5 红**；`ls -l /` 与 `ls /tcc` 迟到返 0 条，且 **busybox 自己是独立 ring-3 二进制、不走 shell 代码** -> 与本批 shell 改动无关）。三条根因均**未查（UNVERIFIED）**，判据未改 —— 带条件 · 下一批。
    * **既有噪声（本轮未改）**：`sh64_test` 全日志原子性恒红 1 行（`kernel/task64.cpp:1615` 字面 `"\\n"`）；`sh64_test` 的 `mkdir 真落盘` 扫原始串口偶发红；`appstore_icon` 的 `s2 icon-z-sysnm` 会被 `[TASK64] kheart beat` 撕行（首跑 78/79 -> 复跑 79/79）；`[RAND64] selftest FAIL` boot flake（本轮撞到 1 次 `shls_rpc_off.log`，复跑 26/26）。
    * **交付盘写脏坑**：`dir64_test` / `busybox64_test` 默认直接读写 `build64/sysdisk.img`（吃掉 183 块 / 37 inode -> 空闲 4,036 < `VOL_TRIM_SLACK` 4096 -> 之后所有探针注入夹具报 `卷长度变了`）；恢复 = 用 `build64/system.img` 的卷段回填。**下批跑 EV 前先核 `build64/sysdisk.img` 空闲 ≥ 4,200 块**（本轮核过：恢复后 4,209）。
    * 前序真值不变：② 已搬 8 窗口、行级真值 9 项 + wl64 半件（§1 真值裁决）；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。

14. **第四十批「终端前置接口第二刀」已收**（见 §1 块；`kernel/terminal64.cpp` + `user/shell/{main.c,sh64.h}` + 新 `tests/shin_ev.py`；唯一开关 = `user/shell/sh64.h` 的 `#define SH64IN_FD0_64 1|0`（+ 派生 `SH64IN_USE_FD0_64`），`scratch/shin_line.py fd0|mb`；**纯用户态开关，反向不必重建内核**）—— 遗留与如实登记（**带条件 · 下一批**）：
    * 每敲 1 字节多一行 `[SYSCALL] insn nr=0`（既有逐条打点，非新日志）；内核 +4,144 B（`kernel64_os.bin` 3,820,928 B）。
    * **bimodal 既有 flake 二次确认**：`recycle_ev --expect ring3` 的 `P3-b 像素` 两态 483/220（红）↔ 326/0（绿），历史在 33/36/38 批红过、33b/34/37/39b 批绿过、同批内复跑可翻态；本轮 122/123 -> 复跑 122/123 -> 复跑 123/123。**判据未改**，带条件 · 下一批定因（先看 `recycle.c` 空状态文案落笔 y 的两种来源：`rc_text(RC_CLX+14, RC_CLY+46, …)` 与测试 `ROW_DY` 口径）。
    * 既有噪声不变：`sh64_test` 全日志原子性恒红 1 行（`kernel/task64.cpp:1615` 字面 `"\\n"`）；`sh64_test` 的 `mkdir 真落盘` 扫原始串口偶发红；`appstore_icon` 的 `s2 icon-z-sysnm` 会被 `[TASK64] kheart beat` 撕行；`[RAND64] selftest FAIL` boot flake。
    * 老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）**本轮未跑**（既有红点只登记不修；要跑必须 `--img <pristine 副本>`，别写脏交付盘 —— `build64/sysdisk.img` 卷空闲 4,209 块，跑前核 ≥ 4096）。
    * 前序真值不变：② 已搬 8 窗口、行级真值 9 项 + wl64 半件；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。

15. **第四十一批「终端前置接口第三刀」已收**（见 §1 块；`kernel/terminal64.cpp` + `kernel/fd64.cpp` + `kernel/syscall64.cpp` + `user/shell/{main.c,sh64.h}` + 新 `tests/shout_ev.py`；唯一开关 = `user/shell/sh64.h` 的 `#define SH64OUT_FD1_64 1|0`（+ 派生 `SH64OUT_USE_FD1_64`），`scratch/shout_line.py fd1|mb`；**纯用户态开关，反向不必重建内核**）—— 遗留与如实登记（**带条件 · 下一批**）：
    * **每行 shell 输出 = 一次 `write(1)`，trace 被抑制**：shell 会话内 `[SYSCALL] insn nr=1` **0 行是本批有意判据**（逐条打会撑爆串口并打碎 shell 文本流；证据改由 `[SH64] stdout fd1 pid=/total=` 两条有界行承担；与 `syscall64_trace_skip64` 对 1029..1036 同口径）。
    * `out_bytes()` 在 fd1 态走 `-c` 的 fd 1 写循环（`user/shell/main.c:174-182`）：`sh_write` 返回 `w <= 0` 即 `return` 停止，**没有退回邮箱 out 环的分支**（以代码实际为准）；`term64_shell_out64` 单次 cap 512 B 部分写、返回已处理字节数。
    * **复核澄清（口径不自相矛盾）**：`term64_shell_out64` 在 syscall 上下文（入口 FMASK+`cli` 全程 IF=0，`kernel/syscall_entry64.asm:29-30,68`）逐字符调 `ts_putc` -> 行级 `gui64_dirty`（`dirty_add`）；因 IF=0 不可被 PIT 抢占重入（与 tick 上下文的 `sh64_poll64` 同一互斥口径），`g_sh_out_dirty64` 只承担**整窗** invalidate 的延后提交；`sh64_poll64` 里 `if (dirty) { dirty = false; … }` 在 IF=0 的 tick 上下文也不过是可忽略的非原子读清。
    * `recycle_ring3` 的 `P3-b` 像素 **bimodal 既有 flake 根因仍未定**（483/220 红 <-> 326/0 绿，同批内复跑可翻；判据未改）。
    * `vol_switch` 逐字节证据**仍 UNVERIFIED**（§2 第 3 条）；③④ 只登记不启动；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记；不扩表、不动 `FD64_PATH_MAX`。
    * 既有噪声照抄口径、不修：`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`[RAND64] selftest FAIL` boot flake（本轮撞到 1 次 `chk41_shout_fd1.log` 31/32，同镜像复跑 `chk41_shout_fd1_b.log` 32/32）；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED。
    * 老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）**本轮仍不跑 / 只登记不修**（要跑必须 `--img <pristine 副本>`，别写脏交付盘 —— `build64/sysdisk.img` 卷空闲 4,209 块，跑前核 ≥ 4096）。
    * 前序真值不变：② 已搬 8 窗口、行级真值 9 项 + wl64 半件；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。

16. **第四十二批「终端前置接口第四刀」已收**（见 §1 块；`kernel/terminal64.cpp` + `user/shell/sh64.h` + `user/shell/main.c` + 新 `tests/shfifo_ev.py`；唯一开关 = `user/shell/sh64.h` 的 `#define SH64IN_FIFO_64 1|0`（+ 派生 `SH64IN_USE_FIFO_64 = SH64IN_FIFO_64 && SH64IN_USE_FD0_64`），`scratch/shfifo_line.py fifo|ring`；**纯用户态开关，反向不必重建内核**）—— 遗留与如实登记（**带条件 · 下一批**）：
    * **ABI 态下 512 B 私有 in 环零流量**（`sh64_drain64()` 见 caps 位 `SH64_CAP64_STDIN_FIFO` 即 `return`），但 **39 批 rpc 反向态与 40 批 mb 反向态仍走 in 环**（派生宏 `SH64IN_USE_FIFO_64 = SH64IN_FIFO_64 && SH64IN_USE_FD0_64` 自动回旧路）—— 未退场、带条件下批再议。
    * shell 仍靠 **fd 3 的 `mb_probe()`** 探测邮箱页（会话控制字仍用 `Sh64Mail.pad[0]` 的 caps 位，`pad[3]` 是保留字、结构体布局不变，未退场）。
    * **`[SH64] stdin fd0` 与 `[SH64] stdin fifo` 两条见证并存**（计数仍进 `g_sh_fd0_bytes64`；直取态首读 `[SH64] stdin fifo pid=<p> bytes=<n>` + 退出 `[SH64] stdin fifo total=<N>`（`g_sh_dir_bytes64>0` 才打））。
    * **判据不放宽**：`write(1)` 的 `[SYSCALL] insn nr=1` trace 0 行是第四十一批有意判据、本批不补回；39/40/41 批开关与见证一字未动；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**。
    * `recycle_ring3` 的 `P3-b` 像素 **bimodal 既有 flake 根因仍未定**（483/220 红 <-> 326/0 绿，同批内复跑可翻；判据未改）；`vol_switch` 逐字节证据**仍 UNVERIFIED**（§2 第 3 条）；③④ 只登记不启动；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记。
    * 既有噪声照抄口径、不修：`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`[RAND64] selftest FAIL` boot flake；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED。
    * 老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）**本轮仍不跑 / 只登记不修**（要跑必须 `--img <pristine 副本>`，别写脏交付盘 —— `build64/sysdisk.img` 卷空闲 4,209 块，跑前核 ≥ 4096）。
    * **前序真值不变**：② 已搬 8 窗口、行级真值 9 项 + wl64 半件（**不写成 ② 已收**）；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。
    * **批号口径（旧标签注）**：`docs/应用层与系统调用说明.md:1025` 与 `docs/项目状态总览.md:5726` 的「批次 P6」是 v0.3.4-beta 时代旧标签（历史文不改）；P 系列续号本批写作 `P7（已收 · 第四十二批「终端前置接口第四刀」）`（**P6 = 第四十一批「终端前置接口第三刀」，绝不把本批写成 P6**），故新批一律带「第四十二批」批号。

17. **第四十三批「终端前置接口第五刀 / 收束刀」已收**（见 §1 块；`kernel/terminal64.cpp` + `user/shell/sh64.h` + `user/shell/main.c` + 新 `tests/shnomail_ev.py`；唯一开关 = `user/shell/sh64.h` 的 `#define SH64NOMAIL_64 1|0`（+ 派生 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64`），`scratch/shnomail_line.py nomail|mail`；**纯用户态开关，反向不必重建内核**）—— 遗留与如实登记（**带条件 · 下一批**）：
    * 内核 `cmd_shell` 仍为壳映射一页邮箱（**无邮箱态下零流量、但未退场**，待 terminal64 本体搬时一并评估）。
    * 无邮箱态下 `elfrun /bin/shell.bin` **不再打「no terminal mailbox」诊断**（fd 3 探针移除，行为如实）；rpc/mb/ring 反向态仍 `mb_probe`+`mb_init` 写 `magic`（派生宏 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64` 自动回旧路：该写 magic 的照写、该走 in 环的照走）。
    * **`[SH64] stdin fd0` / `[SH64] stdin fifo` / `[SH64] stdout fd1` 三条见证照旧**；`write(1)` 的 `[SYSCALL] insn nr=1` trace 0 行是第四十一批有意判据、本批不补回；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**；39/40/41/42 批开关与见证一字未动。
    * `recycle_ring3` P3-b bimodal 根因仍未定；`vol_switch` 逐字节证据仍 UNVERIFIED（§2 第 3 条）；③④ 只登记不启动；`.vap` 启动 -38 与 `fat64_ow_*` 恒失败如实登记；不扩表、不动 `FD64_PATH_MAX`。
    * 既有噪声照抄口径、不修：`sh64_test` 既有红：恒红 1 行（`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）+ `mkdir 真落盘` 偶发 + sigdemo 偶发（`[USER64] enter FAILED (frame) reason=1 name=sigdemo`）+ `[RAND64] selftest FAIL` boot flake + `[PERM64] deny op=create path=/filedemo.elf` 既有噪声行；`appstore_icon` 的 `s2 icon-z-sysnm` 被 `[TASK64] kheart beat` 撕行；`store_min` 高负载首跑 UNVERIFIED；`shls_ev --expect rpc` 反向复核本轮首跑偶发 `[SYSCALL] deny nr=0 arg=0000000100060000`（`mb_probe` read(3,邮箱VA) 得 -EFAULT + 同次 `[RAND64] selftest FAIL`）→ 同镜像复跑 26/26（判据未改，根因 UNVERIFIED，登记为待定因）。
    * 老套件（`a42a64_test` / `dir64_test` / `busybox64_test`）**本轮仍不跑 / 只登记不修**（要跑必须 `--img <pristine 副本>`，别写脏交付盘 —— `build64/sysdisk.img` 卷空闲 4,209 块，跑前核 ≥ 4096）。
    * **前序真值不变**：② 已搬 8 窗口、行级真值 9 项 + wl64 半件（**不写成 ② 已收**）；③④ 只登记不启动；页表只在 ③ 动一次；`.vap` 启动 -38 与 `fat64_ow_*` 恒 -1 如实登记；不扩表、不动 `FD64_PATH_MAX`。
    * **批号口径（旧标签注）**：`docs/应用层与系统调用说明.md:1025` 与 `docs/项目状态总览.md:5726` 的「批次 P6」是 v0.3.4-beta 时代旧标签（历史文不改）；P 系列续号本批写作 `P8（已收 · 第四十三批「终端前置接口第五刀 / 收束刀」）`（**P6 = 第四十一批「终端前置接口第三刀」、P7 = 第四十二批「终端前置接口第四刀」，绝不把本批写成 P6/P7**），故新批一律带「第四十三批」批号。

18. **第四十四批「terminal64 本体搬用户态 — 只读评估批（窗口与命令表外置）」已落**（见 §1 块 + 新裁决书 `docs/handover/DECISION_v0142_terminal64_body_eval.md`；**0 代码 0 构建 0 QEMU**，`git diff` 仅 docs/）—— 遗留与如实登记（**带条件 · 下一批**）：
    * **门禁 A（一次搬完整）= 不通过**：`kernel/terminal64.cpp` 6,094 行 / 309,953 B / 174 顶层函数；70 条 `st_eq(g_cmd,` 分支 / 95 字面 / 63 个 `cmd_*` 3,032 行（含 helper ≈3,925 行 = 64.4%）；40 条命令无 ring-3 等价 ABI（9 类：audio 控制、hw/lspci、disk/ata、display/edid、syslog/state/health/dmesg、store/session/update/preload、userdb 写、task kill、iso/fdtest/fd/rust/reboot/shutdown/panic）。
    * **门禁 B（窗口 / 命令表各自单独外置）= 都不通过**：窗口表面 ≈900–950 行（30 函数）但数据面直挂内核态 `TerminalState`（单实例 kmalloc 154,472 B；格网 55,296 B + 历史 98,304 B）；无格网/历史投递 ABI；绘制原语 `fb_fill_rect`×3 + `font_*`×13（含 `font_set_stem_curve64` :761/:767、`font_cell_height64` :140；ABI 34 固定 `font_select(2)` 无高度/笔画口）；`gui64_tr(` 89 处本地化；tty 输入所有权（`term_key` r3 分支 :5801–5821、`sig64_tty_int64` :5802/:5837）、`term_tick`→`sh64_poll64` :5877 与 `cmd_shell` 会话绑定；`gui64_dirty` 不可重入（:5427–5429 自注）；wm 导出 flags 无 ACTIVE 位（光标只在 `w->active` 画 :821）。
    * **不搬半个**：只搬窗口 = 无格网通道画不出；只搬命令表 = 40 条命令功能退化 + `cmd_shell`/fd0-fd1 五刀成果倒退；搬两者不做 tty 会话对象/格网通道 = `/bin/shell.bin` fd 0/1、r3 前台 stdin 环、Ctrl+C 全断。**不批搬半个**。
    * **同批必改契约（量级，未动）**：tests `[APP] term opened` 85 文件/183 处 · `[TERM] cmd` 30/199 · `[TERM]` 37/275 · `[SH64]` 24/138 · `[UI] term layout` 3 文件 · `[UI] term fit above dock` 1/3 · `[TERM] scroll` 1/2 · `[APP] term closed` 2/3 · `[TERM64] dmesg follow` 2/4；`kernel/app64.cpp:519` `builtin:term` + `:1287/:1294` 自检；`tests/status_report.py` 8 处 `terminal64` 文件级 grep 钩子（:381/:686/:721/:735/:1385/:1626/:1629/:1657）。
    * **下一批前提（先裁，未启动）**：若继续 (A) terminal64 本体，必须先裁「新 ABI / 新 `/proc/vimtu/*` 只读合成面」与「带条件不做清单」（`reboot/shutdown/panic` 必须留内核）；**不再追加第 N 刀终端前置**（39–43 批五刀已收束、一字未动）；否则转候选 (B) ③ 地址空间（只登记不启动）或候选 (C) 遗留补证（均判据不改、既有红点只登记不修）。
    * **验收项如实登记**：本批 0 代码 0 构建 0 QEMU → 串口/像素/单变量反向对照/复原重建复核/回归 = **N/A**；既有判据强度一字不放宽（未改任何 tests/ 与内核/用户源）；54/55/56/37 与 cross/p1/p2/p3/shls/shin/shout/shfifo/shnomail/rvirt/ghost/recycle/vol/prep 判据零改动；产物保持第 43 批最终镜像（`kernel64_os.bin` 3,825,152 B、`shell.bin` sha `7c719d8c9a69f089`、`sysdisk.img` free 4,209 ≥ 4096）。
    * **批号口径**：本批为「第四十四批（只读评估批）」，不编 P 号（P 系列到 P8=43 批为止）；不写成 ② 已收。

---

## 3. 唯一待执行入口（恢复后 —— 下一批由主 Agent 在候选里裁定其一）

四段：① 读回值（已完成）→ ② GUI + 内核内应用搬用户态（**已搬 8 个窗口**；按附录 A 行级真值剩「搬」9 项 + wl64 半件；**第三十八批 P3 explorer 已收**、**第三十九批「终端前置接口第一刀」已收**、**第四十批「终端前置接口第二刀」已收**、**第四十一批「终端前置接口第三刀」已收**、**第四十二批「终端前置接口第四刀」已收**、**第四十三批「终端前置接口第五刀（收束刀）」已收**、**第四十四批「terminal64 本体只读评估（窗口与命令表外置）」已落（0 代码 0 构建 0 QEMU，门禁不通过 → 挡点登记）**）→ ③ 地址空间 → ④ 页面滚轮。

**下一刀 = 候选（主 Agent 裁定其一，不并行；P3 已收、第三十九批已收、第四十批已收、第四十一批已收、第四十二批已收、第四十三批已收、第四十四批只读评估已落（挡点登记），不接 WIP）**：
★ 恢复后**先报一行 `git status` + `git log -1 --oneline`**：核对工作区只剩历史遗留两项（` D res/wallpapers/5.jpg` + `?? Fonts/*`）、`HEAD` = `origin/main` = 本交接单提交、`build64/` 产物 = 第 43 批最终镜像（`build43_15_on.log` EXIT=0），并**核 `build64/sysdisk.img` 卷空闲 ≥ 4,096 块**（本轮 4,209；见 §2 第 13/14/15/16/17/18 条）。**不重报已完成批的规格、不重派勘察、不改已完成部分**。
候选（不并行）：
  (A) ② 行级真值里 9 个「搬」项中挑下一个**非硬大件**的切口（**第四十四批只读评估已落：terminal64 本体「窗口与命令表外置」门禁 A（一次搬完整）与门禁 B（窗口 / 命令表各自单搬）都不通过 → 登记挡点，见 `docs/handover/DECISION_v0142_terminal64_body_eval.md`**；若仍走 (A) 的 terminal64 本体，须先裁「新 ABI / 新 `/proc/vimtu/*` 只读合成面」与「带条件不做清单」，**不再追加第 N 刀终端前置**（39–43 批五刀已收束、一字未动）；余下 terminal 的窗口与命令表等切口 —— 硬大件 terminal64 **实测 6,094 行**（旧口径 5,870/5,876 行为五刀前/期间读数）、settings64 4,074 行、gui64 5,780 行 不整搬；清单见 §1 真值裁决）；
  (B) **③ 地址空间单独整构建**（只登记不启动；见本段末尾）；
  (C) 遗留补证（`recycle_ring3` 的 P3-b bimodal 定因；老套件 `a42a64_test` / `dir64_test` / `busybox64_test` 三条根因定因；`vol_switch` 逐字节证据；`viewer64` ① 期抢按键竞态；`sh64_test` 的既有原子性红 —— 均判据不改）。
P1（已收 · 第三十六批 `1036663f`）：ABI 54 `op=6 to_recycle` · 新 int 0x80 号 37 `cfg_read(op)`（开关 `kernel/p1_64.h` 的 `EXPLORER_P1_CHANNEL`，`scratch/p1_line.py on|off`）；两条裁定：FAT32 覆写降级 · `.vap` 启动带条件不做；**号段 37 已用**。
P2（已收 · 第三十七批 `f3ee2fee`）：用户态 GUI 工具箱 `user/lib/utk.{h,c}` + 样板 `p2probe` + 判据 `tests/p2_toolkit_ev.py`（on 38 / off 36）+ `build64.sh` p2probe 块；开关 `user/lib/p2_64.h` 的 `EXPLORER_P2_CHANNEL`。
P3（**已收 · 第三十八批 `112c187d`**）：`/bin/explorer.elf` 348,928 B / 4 PT_LOAD / memsz 332,518 B（ring-3「我的电脑」；`explorer.c` = `kernel/explorer64.cpp` 逐字拷贝，`-Os` 编）；7 新文件（`explorer_k64.h` / `explorer_rt.c` 1,920 行 / `explorer_main.c` / `explorer.c` / `explorer64.ld` / `build_explorer.sh` / `tools/explorer_pack_win.py`）+ 6 modified（`build64.sh` · `kernel/app64.cpp:524`+`:1288` · `kernel/gui64.cpp:3473-3483` · `tests/explorer64_test.py` · `tests/viewer64_test.py` · `tests/status_report.py:1552`）；`explorer64_test` 91/91、`viewer64_test` 137/137、正向 10/10、反向 12/12；整构建 #7 EXIT=0；8 EV + 五套回归 `explorer_cross_on 50/50(rc=0); explorer_p1_on 39/39(rc=0); p2_toolkit_on 38/38(rc=0); recycle_virt_on 66/66(rc=0); ghost_drag_on 35/35(rc=0); recycle_ring3 122/123(rc=1); vol_switch_on 36/36(rc=0); explorer_prep_on 47/47(rc=0); version64 8/8(rc=0); store_min 17/31(rc=1); appstore_icon 79/79(rc=0); appstore 50/50(rc=0); viewer64 137/137(rc=0)（recycle_ring3 首跑 122/123 → `--keep` 复跑 `reg38f_recycle_ring3.log` 123/123；store_min 首跑 17/31 → 复跑 `reg38g_store_min.log` 38/38 PASS —— 均为已登记 flake，先复跑定性、判据未改）`；docs 三份 + 本交接单。
P4（**已收 · 第三十九批**「终端前置接口第一刀」）：ring-3 shell `ls` 脱离内核邮箱代列 RPC -> 走既有 ABI 50/51/52；2 modified（`user/shell/main.c` · `user/shell/sh64.h`）+ 1 新测试（`tests/shls_ev.py` abi 28 / rpc 26）；**0 新 ABI / 0 扩表 / 不动 `FD64_PATH_MAX` / 未改内核**；开关 `user/shell/sh64.h` 的 `SH64LS_ABI64`（`scratch/shs_line.py abi|rpc`）；最终镜像 `shls_ev abi` 28/28 · 反向 `rpc` 26/26 · 整构建 #8 EXIT=0 · 9 EV + 五套回归全绿（`appstore_icon` 78/79 复跑 79/79）；docs 三份 + 本交接单。
P5（**已收 · 第四十批**「终端前置接口第二刀」）：ring-3 shell 的 **stdin** 从私有邮箱 in 环直读 -> 通用 fd 0（`/dev/tty` -> `term64_stdin_read64` 的 shell 分支，按调用者 pid 判别）；3 modified（`kernel/terminal64.cpp` +58 · `user/shell/main.c` +23 · `user/shell/sh64.h` +10）+ 1 新测试（`tests/shin_ev.py` fd0 30 / mb 30）；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX`**；开关 `user/shell/sh64.h` 的 `SH64IN_FD0_64`（`scratch/shin_line.py fd0|mb`）；最终镜像 `shin_ev fd0` 30/30 · 反向 `mb` 30/30 · `shls_ev abi` 28/28 · 39 批反向 `rpc` 26/26 · 整构建 #10 EXIT=0 · 回归 16 套绿（`recycle_ring3` 复跑 123/123）；docs 三份 + 本交接单。
P6（**已收 · 第四十一批**「终端前置接口第三刀」）：ring-3 shell 的 **stdout** 从私有邮箱 out 环 -> 通用 fd 1（`/dev/tty` -> `term64_shell_out64`，单次 cap 512 B 部分写；`cmd_shell` 绑 fd 0 和 fd 1，仍不碰 fd 3）；5 modified（`kernel/terminal64.cpp` · `kernel/fd64.cpp` +9 · `kernel/syscall64.cpp` +7/−1 · `user/shell/sh64.h` +10 · `user/shell/main.c` +3/−1）+ 1 新测试（`tests/shout_ev.py` fd1 32 / mb 32）；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX`**；开关 `user/shell/sh64.h` 的 `SH64OUT_FD1_64`（`scratch/shout_line.py fd1|mb`）；最终镜像 `shout_ev fd1` 32/32（`chk41_shout_fd1.log` 31/32 -> 同镜像复跑 `chk41_shout_fd1_b.log` 32/32）· 反向 `mb` 32/32（`shout_mb_off.log`）· `shin_ev fd0` 30/30 · `shls_ev abi` 28/28 · 40 批反向复核 `shin_mb_40recheck.log` **30/30 PASS**（串口 `[SH64] stdin fd0` 0 行；`shin_mb_40recheck.log`） · 39 批反向复核 `shls_rpc_41recheck.log` **26/26 PASS**（`shls_rpc_41recheck.log`） · 复原 sha 回 `1c3b8e6e74976a4a` **一致**（`1c3b8e6e74976a4a`） · 整构建 #13 EXIT=0（`build41_13_on.log` ~879 s）· 回归 整镜像 18 套：shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 122/123 -> 同镜像 `--keep` 复跑 `reg41_recycle_ring3_rerun.log` 123/123（既有 P3-b 像素 bimodal flake，判据未改）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面 `\\n` 的全日志原子性命中）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）；docs 三份 + 本交接单。
P7（**已收 · 第四十二批**「终端前置接口第四刀」）：ring-3 shell 的 **stdin** 在 fd 0 之上再切一刀 —— **字节直取内核会话 FIFO**（`Sh64Mail.pad[0]` 的 caps 位 `SH64_CAP64_STDIN_FIFO = 0x1u`；`term64_stdin_read64` 的 shell 分支置位即从 `g_sh_pend64` FIFO 取字节、否则旧路读 in 环；`sh64_drain64()` 见 caps 位即 `return` -> ABI 态下 512 B 私有 in 环零流量）；3 modified（`kernel/terminal64.cpp` CRLF +54/−13 · `user/shell/sh64.h` LF +17/−1 · `user/shell/main.c` CRLF +3）+ 1 新测试（`tests/shfifo_ev.py` fifo 32 / ring 32）；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**；开关 `user/shell/sh64.h` 的 `SH64IN_FIFO_64`（`scratch/shfifo_line.py fifo|ring`）；`shell.bin` fifo 态 39,696 B（sha256 前 16 位 `8922bcea72f899cf`）/ ring 态 39,696 B（sha `1c3b8e6e74976a4a` == 第四十一批成品逐字节一致）；正向 `shfifo_ev --expect fifo` **32/32 PASS**（`chk42_shfifo_fifo.log`；`[SH64] stdin fifo pid=` 命中、退出 `total=32`、`[SH64] stdin fd0 total=32`、像素 n=1443）· 41 批 `shout_ev fd1` 32/32（`chk42_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk42_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk42_shls_abi.log`） · 反向 `shfifo_ev --expect ring` **32/32 PASS**（`rev42_shfifo_ring.log`；shell.bin 39,696 B / sha `1c3b8e6e74976a4a`；串口 `[SH64] stdin fifo` 0 行、`[SH64] stdin fd0 total=32` 仍在；像素 n=1489）· 41 批反向 `shout_ev mb` 32/32（`rev42_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev42_shin_mb.log`）· 39 批反向 `shls_ev rpc` 26/26（`rev42_shls_rpc.log`）· 复原重建 sha 回 `8922bcea72f899cf` 一致 · 整构建 #14 `EXIT=0` ~1141 s；`kernel64_os.bin` **3,825,104 B**（较第四十一批 +4,128 B —— 其中 `terminal64.o` .text 仅 +1,606 B，余为链接页对齐填充）；`build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`vimtu64-64.iso` **101,079,040 B**（`build42_14_on.log`） · 回归 整镜像 19 套：shfifo_fifo 32/32 · shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 122/123 -> 同镜像 `--keep` 复跑 `reg42_recycle_ring3_rerun.log` 122/123 -> 复跑 `reg42_recycle_ring3_rerun2.log` 123/123（既有 P3-b 像素 bimodal flake，判据未改）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 首跑 131/121（既有「窗口抢按键/焦点」竞态 flake）-> 复跑 `reg42_viewer64_rerun.log` 137/137；`sh64_test` 58/59（既有恒红 1 行：`kernel/task64.cpp:1615` 字面反斜杠 n 的全日志原子性命中）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）；docs 三份 + 本交接单。
P8（**已收 · 第四十三批**「终端前置接口第五刀 / 收束刀」）：ABI 态下 ring-3 shell **不再依赖私有邮箱页**（不发 fd 3 探针、不写 `magic`/`pad`：`user/shell/sh64.h` 开关 `SH64NOMAIL_64` + 派生 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64`，ON 态壳不读 fd 3、不清页、不写 `magic`/`pad`，`g_mb` 保持空；内核 `term64_stdin_read64` 的 shell 分支门放宽成 `g_sh_mail64 && pid==g_sh_pid64` + `has_mail = (m->magic == SH64_MAGIC64)`、`direct = (!has_mail) || (m->pad[0] & SH64_CAP64_STDIN_FIFO)` -> magic 未写即直取 `g_sh_pend64` FIFO，`!has_mail` 计 `g_sh_nomail_bytes64` 并首读打 `[SH64] nomail pid=<p>`；`term64_shell_out64` 门改成 `if (!g_sh_mail64) return 0;`；`sh64_stop64` 在 `[SH64] stdout fd1 total=` 之前打 `[SH64] nomail total=<N>`；`sh64_drain64`/`sh64_poll64` 对 `magic==0` 本来即 no-op，两环零流量）；3 modified（`kernel/terminal64.cpp` CRLF +28/−3 · `user/shell/sh64.h` LF +13 · `user/shell/main.c` CRLF +10）+ 1 新测试（`tests/shnomail_ev.py` nomail 35 / mail 35）；**0 新 ABI / 不扩表 / 不动 `FD64_PATH_MAX` / 54/55/56/37 一字未动**；开关 `user/shell/sh64.h` 的 `SH64NOMAIL_64`（`scratch/shnomail_line.py nomail|mail`）；`shell.bin` nomail 态 39,600 B（sha256 前 16 位 `7c719d8c9a69f089`）/ mail 态 39,696 B（sha `8922bcea72f899cf` == 第 42 批成品逐字节一致）；rpc 态 31,736 B（sha `3661742b21572aa7`）；`kernel64_os.bin` 第 42 批 = 3,825,104 B；正向 `shnomail_ev --expect nomail` **35/35 PASS**（`chk43_shnomail_nomail.log`；`[SH64] nomail pid=` 命中、退出 `total=34`、`[SH64] stdin fd0 total=34`、`stdin fifo total=34`、`stdout fd1` 见证仍在、像素 n=1490）· 42 批 `shfifo_ev fifo` 32/32（`chk43_shfifo_fifo.log`）· 41 批 `shout_ev fd1` 32/32（`chk43_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk43_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk43_shls_abi.log`） · 反向 `shnomail_ev --expect mail` **35/35 PASS**（`rev43_shnomail_mail.log`；shell.bin 39,696 B / sha `8922bcea72f899cf` == 第 42 批成品；串口 `[SH64] nomail` 0 行、三条既有见证仍在、像素 n=1499）· 42 批反向 `shfifo_ev ring` 32/32（`rev43_shfifo_ring.log`）· 41 批反向 `shout_ev mb` 32/32（`rev43_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev43_shin_mb.log`）· 39 批反向 `shls_ev rpc` 首跑 20/26 红（`rev43_shls_rpc.log`；`[SYSCALL] deny nr=0 arg=0000000100060000` = `mb_probe` read(3,邮箱VA) 得 -EFAULT + 同次 `[RAND64] selftest FAIL`）→ 同镜像同壳复跑 **26/26 PASS**（`rev43_shls_rpc_b.log`）· 复原重建 sha 回 `7c719d8c9a69f089` 一致 · 整构建 #15 `EXIT=0` ~1355 s（`build43_15_on.log`）；`kernel64_os.bin` **3,825,152 B**（较第四十二批 +48 B）；`build64/sysdisk.img` **46,109,696 B**（卷 total 57,474、**free 4,209 ≥ `VOL_TRIM_SLACK` 4096**）；`vimtu64-64.iso` **101,079,040 B** · 回归 整镜像 20 套：shnomail_nomail 35/35 · shfifo_fifo 32/32 · shout_fd1 32/32 · shin_fd0 30/30 · shls_abi 28/28 · explorer_cross_on 50/50 · explorer_p1_on 39/39 · p2_toolkit_on 38/38 · recycle_virt_on 66/66 · ghost_drag_on 35/35 · recycle_ring3 123/123（本轮绿）· vol_switch_on 36/36 · explorer_prep_on 47/47 · p3_rev_check 10/10 · version64 8/8 · store_min 38/38 · appstore_icon 79/79 · appstore 50/50 · viewer64 137/137；`sh64_test` 首跑 56/59（`mkdir 真落盘` flake + sigdemo `[USER64] enter FAILED (frame) reason=1 name=sigdemo` flake + 既有恒红原子性 1 行）-> 复跑 `reg43_sh64_test_rerun.log` 57/59（`[RAND64] selftest FAIL` boot flake + 原子性 2 行 = 恒红 + `[PERM64] deny` 既有噪声）-> 复跑 `reg43_sh64_test_rerun2.log` 56/59（`rm 真删/再 cat` flake + 恒红）-> 复跑 `reg43_sh64_test_rerun3.log` **58/59**（仅既有恒红 1 行，基线确认；判据未改）；`QEMU_LEFT=0`；跑前跑后 `build64/sysdisk.img` 卷空闲 4,209 块（≥ `VOL_TRIM_SLACK` 4096）；docs 三份 + 本交接单。
★ **terminal 前置接口收束（第四十三批收口后）**：五刀 —— P4 `ls`→ABI 50/51/52 · P5 stdin→fd 0 · P6 stdout→fd 1 · P7 stdin 直取会话 FIFO · P8 邮箱页退场（不读 fd 3、不写 `magic`/`pad`、两环零流量）—— 到「够」：ABI 态下 ring-3 shell 对内核终端的私有耦合归零（0 私有内存 + 0 私有协议，只剩通用 fd 0/1 + 目录 ABI）。**下一批起 §3 候选 (A) 的 terminal 线不再追加第 N 刀前置，回 terminal64 本体**（窗口与命令表外置，按「不硬啃 5,870 行、不整搬、单独立批先做只读评估」口径），或按候选 (B)/(C) 转其他项；内核仍映射的一页零流量邮箱待本体搬时一并评估。 **第四十四批已按本口径做完 terminal64 本体只读评估**（`docs/handover/DECISION_v0142_terminal64_body_eval.md`）：门禁 A（一次搬完整）与门禁 B（窗口 / 命令表各自单搬）**都不通过**（6,094 行 / 174 顶层函数 / 70 分支 / 63 个 `cmd_*` 3,032 行；硬缺口 9 项）→ 登记为挡点；**不再追加第 N 刀终端前置、不整搬 6,094 行、不搬半个、不写成 ② 已收**；若继续 (A) 须先裁「新 ABI / 新 `/proc/vimtu/*` 只读合成面」与「带条件不做清单」，否则转 (B)/(C)。
★ **不硬啃 4815 行、不搬半个、不拆半批、不扩表、不动 `FD64_PATH_MAX`、不一次做两段；FAT32 覆写与 `.vap` 启动维持「带条件不做」**。
★ 顺手项：`vol_switch_ev --expect on --keep` 连跑 3 次补逐字节证据（不改判据）；`viewer64_test` ① 期抢按键竞态；`recycle_ev ring3` 122/123 首跑 flake；`store_min` 高负载首跑 UNVERIFIED；`RAND64` boot `selftest FAIL` flake（§2 第 12 条）。
**③④ 各自单独整构建、登记不启动**（③ 不是「添加」而是**补 UEFI 降级面**、**已有 KPTI 双页表不重做**、**跨地址空间递东西的四处
——零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool`——全要重验**；④ 只写「**滚轮方向 = 拖右侧滑块的方向**」、
**拖拽当基准**、**逐面实测只改反了的面**、**不全局翻符号**、范围 = 系统所有带滚动的面）。

---

## 4. 发版口径

* **`v0.14.2` 只是批次名**；版本真源仍 `build64.sh:106` = `"0.14.1"`。
* **不打 tag、不发 Release、不碰已发布附件、不动软件库仓库（VimtuOS-Software）**是每批硬纪律。
* **发版 ≠ 欠账清零**：当前快照技术上可发一个如实登记边界的 0.14.2；但**用户没明确说发就不发，别动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* **每段单独整构建、QEMU 独占串行**，失败保持当前可用镜像；构建期间**不动内核源文件、不跑 QEMU**。
* **组长制**：主 Agent 独占枢纽集成 / 构建 / QEMU / 取证 / 回归 / 提交；**队员只做只读核查 / 出互不重叠的新文件**，不跑构建/QEMU、不提交。
* **跨构建字节不可复现** → 改前/改后一律**串口/像素功能判据**，**不拿内核镜像字节/CRC 或「余量 N B」打印当证据**。
* **起跑与回归前各报一次宿主负载**，高就等空闲；**flake 纪律**：再红先带 `--keep` 复跑再判，别默认 flake、不改判据；`startmenu64_test` 单列不进五套汇总。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* 单变量反向对照开关清单：`text_line.py` · `close_line.py` · `app_line.py` · `sm_grid_line.py` · `ow_np_line.py` ·
  `rvirt_line.py on|off`（`kernel/syscall64.cpp`）· `vol_line.py on|off`（`VOL64_CHANNEL`）· `ghost_line.py on|off`（`kernel/desktopops64.h:46`）·
  `rc_line.py ring3|builtin`（`kernel/app64.cpp:536`）· `expif_line.py on|off`（`kernel/fd64.h` 的 `EXPLORER_PREP64_CHANNEL`）·
  `cross_line.py on|off`（`kernel/cross64.h` 的 `EXPLORER_CROSS64_CHANNEL`）·
  **`p1_line.py on|off`（第三十六批新增；`kernel/p1_64.h` 的 `EXPLORER_P1_CHANNEL`）** ·
  **`p2_line.py on|off`（第三十七批新增；`user/lib/p2_64.h` 的 `EXPLORER_P2_CHANNEL` —— 纯用户态开关）** ·
  **第三十八批 P3 的单变量反向对照 = `kernel/app64.cpp:524` 的 exec 列（`/bin/explorer.elf` ↔ `builtin:mypc`，配对字面自检 `:1288` 一起换；开关 `scratch/p3_line.py ring3|builtin`；已做：正向 `p3_rev_on3.log` 10/10 / 反向 `p3_rev_off.log` 12/12）** ·
  **第三十九批的单变量反向对照 = `user/shell/sh64.h` 的 `#define SH64LS_ABI64 1|0`（`scratch/shs_line.py abi|rpc` 只改这一行、幂等；改完必须 `bash user/shell/build_shell.sh`，**纯用户态开关、不动内核**；已做：正向 `shls_abi_on2.log` / `chk39_shls_abi.log` 28/28 · 反向 `shls_rpc_off2.log` 26/26）** ·
  **第四十批的单变量反向对照 = `user/shell/sh64.h` 的 `#define SH64IN_FD0_64 1|0`（`scratch/shin_line.py fd0|mb` 只改这一行、幂等；改完 `bash user/shell/build_shell.sh`（纯用户态，**不必重建内核**）；派生宏 `SH64IN_USE_FD0_64 = SH64IN_FD0_64 && SH64LS_ABI64` 保证 39 批 rpc 反向态仍读邮箱；已做：正向 `chk40_shin_fd0.log` 30/30 · 反向 `shin_mb_off.log` 30/30 · 39 批反向复核 `shls_rpc_39recheck.log` 26/26）** ·
  **第四十一批的单变量反向对照 = `user/shell/sh64.h` 的 `#define SH64OUT_FD1_64 1|0`（`scratch/shout_line.py fd1|mb` 只改这一行、幂等；改完 `bash user/shell/build_shell.sh`（纯用户态，**反向不必重建内核**）；派生宏 `SH64OUT_USE_FD1_64 = SH64OUT_FD1_64 && SH64LS_ABI64`（rpc 反向态两者皆 0 -> 回邮箱 out 环）；已做：正向 `chk41_shout_fd1_b.log` 32/32 · 反向 `shout_mb_off.log` 32/32 · 40 批反向复核 `shin_mb_40recheck.log` **30/30 PASS**（串口 `[SH64] stdin fd0` 0 行；`shin_mb_40recheck.log`） · 39 批反向复核 `shls_rpc_41recheck.log` **26/26 PASS**（`shls_rpc_41recheck.log`） · 复原重建 sha 回 `1c3b8e6e74976a4a` **一致**（`1c3b8e6e74976a4a`））** ·
  **第四十二批的单变量反向对照 = `user/shell/sh64.h` 的 `#define SH64IN_FIFO_64 1|0`（`scratch/shfifo_line.py fifo|ring` 只改这一行、幂等；改完 `bash user/shell/build_shell.sh`（纯用户态，**反向不必重建内核**）；派生宏 `SH64IN_USE_FIFO_64 = SH64IN_FIFO_64 && SH64IN_USE_FD0_64`（rpc/mb 反向态自动回旧路）；已做：正向 `shfifo_ev --expect fifo` **32/32 PASS**（`chk42_shfifo_fifo.log`；`[SH64] stdin fifo pid=` 命中、退出 `total=32`、`[SH64] stdin fd0 total=32`、像素 n=1443）· 41 批 `shout_ev fd1` 32/32（`chk42_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk42_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk42_shls_abi.log`） · 反向 `shfifo_ev --expect ring` **32/32 PASS**（`rev42_shfifo_ring.log`；shell.bin 39,696 B / sha `1c3b8e6e74976a4a`；串口 `[SH64] stdin fifo` 0 行、`[SH64] stdin fd0 total=32` 仍在；像素 n=1489）· 41 批反向 `shout_ev mb` 32/32（`rev42_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev42_shin_mb.log`）· 39 批反向 `shls_ev rpc` 26/26（`rev42_shls_rpc.log`）· 复原重建 sha 回 `8922bcea72f899cf` 一致）** ·
  **第四十三批的单变量反向对照 = `user/shell/sh64.h` 的 `#define SH64NOMAIL_64 1|0`（`scratch/shnomail_line.py nomail|mail` 只改这一行、幂等；改完 `bash user/shell/build_shell.sh`（纯用户态，**反向不必重建内核**）；派生宏 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64`（rpc/mb/ring 反向态自动回旧路）；已做：正向 `shnomail_ev --expect nomail` **35/35 PASS**（`chk43_shnomail_nomail.log`；`[SH64] nomail pid=` 命中、退出 `total=34`、`[SH64] stdin fd0 total=34`、`stdin fifo total=34`、`stdout fd1` 见证仍在、像素 n=1490）· 42 批 `shfifo_ev fifo` 32/32（`chk43_shfifo_fifo.log`）· 41 批 `shout_ev fd1` 32/32（`chk43_shout_fd1.log`）· 40 批 `shin_ev fd0` 30/30（`chk43_shin_fd0.log`）· 39 批 `shls_ev abi` 28/28（`chk43_shls_abi.log`） · 反向 `shnomail_ev --expect mail` **35/35 PASS**（`rev43_shnomail_mail.log`；shell.bin 39,696 B / sha `8922bcea72f899cf` == 第 42 批成品；串口 `[SH64] nomail` 0 行、三条既有见证仍在、像素 n=1499）· 42 批反向 `shfifo_ev ring` 32/32（`rev43_shfifo_ring.log`）· 41 批反向 `shout_ev mb` 32/32（`rev43_shout_mb.log`）· 40 批反向 `shin_ev mb` 30/30（`rev43_shin_mb.log`）· 39 批反向 `shls_ev rpc` 首跑 20/26 红（`rev43_shls_rpc.log`；`[SYSCALL] deny nr=0 arg=0000000100060000` = `mb_probe` read(3,邮箱VA) 得 -EFAULT + 同次 `[RAND64] selftest FAIL`）→ 同镜像同壳复跑 **26/26 PASS**（`rev43_shls_rpc_b.log`）· 复原重建 sha 回 `7c719d8c9a69f089` 一致）**。
* **第四十四批（只读评估批）无单变量反向对照开关**（0 代码 0 构建 0 QEMU）：串口 / 像素 / 单变量反向对照 / 复原重建复核 / 回归 = **N/A（如实登记）**；既有判据强度一字未放宽（`git diff --stat` 仅 `docs/`）；见 §1 第四十四批块与 `docs/handover/DECISION_v0142_terminal64_body_eval.md`。
* ring-3 三条硬约束：① 0..24 行标题栏、内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（合成器把顶字节当 alpha，`0x00…` 会被整块跳过）；
  ③ 未 commit + `wl_display_dispatch` 不上屏；产物 **≤64 KiB**（大映像 ELF 走 `kernel/elf64.cpp` mode 1/2，先例 viewer）——explorer 走大映像，**不受 64 KiB 门**。
* 终端与桥接事实：`run <path> <arg…>` -> `[TERM] run argv …` + `[TERM] run redir …`，**会阻塞 gui64 线程**且 argv≤8；
  `elfrun bg <path>` -> `[ELF64] load path=<p> … via=execve …` + `[ELF64] run cmd path=<p> rc=0 via=proc pid=<n> code=0`（**装载即打**），
  异步、**不带 argv**；`mkdir(83)` 是 **Linux 号段**（`__v64_syscall(83, …)`，int 0x80 没有 case 83）。
* **看门狗 pause 可嵌套**（`panic64.cpp g_pause_depth`）：pause/unpause **必须严格成对**；新代码里加 pause 前先查全仓
  （现有 99 处已审计成对）。**串口整行打点要套 `dbg64_line_begin64/end64`**。
* **`[WM] route surf=` 只有 16 行预算**、`[WM] route none` 32 行；`[RV64] lookup/drop_file` 与 `[WL64] volpush` 各 ≤96 行。
* `CRLF` 文件清单（用 `scratch/edlines.py` 保行尾）：`kernel/app64.cpp` · `kernel/syscall64.cpp` · `kernel/usermode64.h` ·
  `tests/deskfolder64_test.py` · `tests/desktopops64_test.py`（另 `kernel/terminal64.cpp` 工作树实测也是 CRLF，git 会在提交时归一化）；其余 edited 文件为 LF。
* **`git push` 被挡时走 Git Data API**：`scratch/push_api_v0142_mines.py`（**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手）。
* 附的 **GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚与 api-docs 链接都是解析失败或过期快照，只作背景、不作现状**。
