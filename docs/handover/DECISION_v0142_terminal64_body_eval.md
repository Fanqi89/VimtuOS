<!-- 本裁决书 = docs/handover/DECISION_v0142_terminal64_body_eval.md（第四十四批 · terminal64 本体只读评估） -->

# DECISION v0.14.2 —— 第四十四批：terminal64 本体搬用户态的只读评估（「窗口与命令表外置」门禁核查）

> 需求源：[HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md) §3「下一批起 terminal 线不再追加第 N 刀前置，回 terminal64 本体（窗口与命令表外置，按『不硬啃 5,870 行、不整搬、单独立批先做只读评估』口径）」。
> 前置（已收五刀，一字未动）：第三十九批 `ls`→ABI 50/51/52 · 第四十批 stdin→fd 0 · 第四十一批 stdout→fd 1 · 第四十二批 stdin 直取会话 FIFO · 第四十三批邮箱页退场（`SH64NOMAIL_64`）。
> **本批 = 只读评估批：0 行代码改动、0 次构建、0 次 QEMU（`qemu=0`）、0 扩表、不动 `FD64_PATH_MAX`、54/55/56/37 一字未动、不改既有判据、不写成 ② 已收。**

---

## 0. 结论（门禁 + 裁决）

| 门禁 | 判定 | 一句话 |
|---|---|---|
| **A. 「terminal64 本体」能否一次搬完整（窗口 + 命令表）** | **不通过** | `kernel/terminal64.cpp` **6,094 行 / 309,953 B / 174 个顶层函数**：窗口回调是注册进内核 `Window` 的**函数指针**（`term_draw` / `term_key` / `term_tick` / `term_wheel`）；命令分派**不是表**——`shell_exec` 内 **70 条 `if/else if (st_eq(g_cmd, …))` 分支 / 95 处 `st_eq(g_cmd,` 字面 / 63 个 `cmd_*` 函数 3,032 行**，直调 fd64 / vfs64 / fs64 / proc64 / config64 / userdb64 / hda64 / sysstate64 等内核子系统，其中 40 条命令的接口 ring-3 没有等价 ABI。 |
| **B. 「窗口」与「命令表」能否各自单独外置** | **都不通过** | 没有可外置的「命令表」数据结构（if/else 串）；窗口表面只 ≈900–950 行，但格网/历史/属性数据面直挂内核态 `TerminalState`，且回调模型、`Window` 字段、`fb_*`/`font_*` 绘制原语、`gui64_dirty` 不可重入、`gui64_tr` 89 处本地化、tty 输入所有权、tick 与 sh64 会话/进程收割全在内核。 |

**本批裁决：按 §3 口径「不硬啃、不整搬、单独立批先做只读评估」——只落评估与缺口表，0 代码 0 构建 0 QEMU；不搬半个；不写成 ② 已收（② 仍已搬 8 窗口、行级真值剩 9 项 + wl64 半件）。**

---

## 1. 实测体量（`kernel/terminal64.cpp`，HEAD `df654c8d`）

* 文件 **6,094 行 / 309,953 B（CRLF）**；顶层带函数体的定义 **174 个**（去注释/字符串后按花括号归属统计；另 4 个非函数定义：ANSI16 色表、`struct TerminalState`、`PsApp`+`g_ps_apps`、`struct Sh64Mail`）。旧口径 5,870 / 5,876 行为五刀前/期间读数，以本批实测 **6,094 行**为准。
* **导出符号只 5 个**（其余全 `static`）：`term64_stdin_read64` :5310（`kernel/fd64.cpp:783/957-958` 弱引用）· `term64_shell_out64` :5410（`fd64.cpp:785/1060-1061`）· `term64_shell_is_current64` :5445（`syscall64.cpp:176/4793`）· `app_term_open64` :5952 · `app_term_reset64` :6072。
* 打点：`dbg64_*` **841 次 / 813 行**（85 对 `dbg64_line_begin64/end64`）；`[TERM]` 49 处（代码串 42 行）· `[UI] term` 3 条代码串（`:572` layout、`:6016` fit above dock）· `[SH64]` 19 处 · `[TUI]` 0 处。

### 1.1 分块（行区间 / 行数 / 内容）

| 块 | 行区间 | 行数 | 说明 |
|---|---|---|---|
| 宏 / 常量 / `TerminalState` / 全局 | 1–252 | 252 | 几何宏（`TERM_MAX_INST=4` :116、`TERM_COLS_MAX=256`、`TERM_ROWS_MAX=72`、`TERM_DEF_COLS=120`、`TERM_DEF_ROWS=40`、`TERM_SB_LINES=128`、`TERM_STDIN_BYTES=512`）、ANSI16 色表、实例注册表 `g_inst[4]/g_win[4]`、待释放队列 `g_pend[8]` |
| 工具 / 格式化 / 命令日志 | 253–361 | 109 | `st_*` / `grab_token` / `fmt_u64` / `utf8_next` / `term_log_cmd` :353 |
| 实例注册表 / 生命周期 | 362–458 | 97 | `ts_of` / `ts_prune` / `ts_referenced` / `ts_reap_pending` / `ts_detach` |
| 单元格 / 终端模拟 / 回滚 / 排版 / 输出 | 459–740 | 282 | `ts_putc` :658–704、`ts_sync_layout` :565、`ts_scroll` :586、`term_sgr_apply` :467 |
| 绘制 + 滚轮 | 741–860 | 120 | `term_draw_cell` :747–768、`term_draw` :770–831、`term_wheel` :837–859 |
| 提示符 / 横幅 / HELP 文本 | 861–1056 | 196 | `shell_prompt` :863、`shell_banner` :879、`HELP_EN` :891–972、`HELP_ZH` :973–1051 |
| 命令实现 + 分派 | 1057–5209 | 4,153 | 63 个 `cmd_*`（3,032 行）+ 命令专用 helper（≈458 行）+ `shell_exec` 分派 :4774–5208（435 行） |
| shell 会话 / 邮箱 / fd0-fd1 前端口 | 5210–5763 | 554 | `Sh64Mail` :5235–5244（2,592 B）、`term64_stdin_read64` :5310、`term64_shell_out64` :5410、`sh64_serve64` :5516、`sh64_stop64` :5545、`sh64_poll64` :5624、`cmd_shell` :5680 |
| 窗口回调 / key / tick / open / reset | 5764–6094 | 331 | `term_key` :5786–5867、`term_tick` :5870–5895、`ts_new` :5898–5937、`app_term_open64` :5952–6069、`app_term_reset64` :6072–6094 |

### 1.2 命令分派（不是「表」，是 if/else 串）

* `shell_exec` **:4774–5208**（435 行）：**70 条** `if / else if (st_eq(g_cmd, …))` 分支、**95 处** `st_eq(g_cmd,` 字面（含别名）、**63 个 `cmd_*` 函数 3,032 行** + 9 条内联分支（≈255 行）+ 命令专用 helper（≈458 行）= **≈3,925 行（64.4%）**；统一打点 `term_log_cmd` :353–360（`[TERM] cmd <name> ok|fail`），调用点 `:4885/:4891/:4898/:5196/:5207`。
* 命令分三类：纯用户态可做 **17** 条（help / ver / echo / clear / about / lang 读 / rust / ls / cat / write / touch / rm / mkdir / tree / chmod / chown / umask）· 需内核特权或现成 ABI **40** 条（VFS 直调、设备、系统信息、进程、身份、重启）· 已是 ring-3 shell 会话通道 **3** 类（`shell`→`cmd_shell` :5680、邮箱 RPC :5516、fd0/fd1 前端口 :5310/:5410）。
* 命令路径直调的内核接口（distinct 符号 / 涉及行）：`fd64_` 12/58 · `vfs64_` 13/20 · `fs64_` 9/24 · `drive64_` 9/18 · `userdb64_` 15/39 · `proc64_` 13/36 · `config64_` 12/21 · `sysstate64_` 12/15 · `session64_` 10/10 · `hda64_` 11/19 · `store64_` 9/19 · `task64` 8/16 · `display64_` 6/11 · `con64_` 9/9 · `update64_` 5/6 · `preload64_` 2/2 · `iso64_` 4/4 · `net64_` 2/2 · `ata64_` 1/1 · `panic64_` 3/25 · `gui64_` 12/105。

### 1.3 窗口 / 渲染 / 输入块（真「窗口表面」）

* 直接碰窗口/像素的约 30 个函数、**≈900–950 行**（含回调与 open 的日志）：`term_cell_h_init` :134 · `term_adv` :625 · `term_unit` :632 · `ts_dirty_client` :499 · `ts_dirty_row` :506 · `ts_fit` :514 · `ts_layout` :524 · `ts_sync_layout` :565 · `ts_usable_w` :639 · `ts_row_px` :646 · `term_draw_cell` :747 · `term_draw` :770 · `term_wheel` :837 · `term_key` :5786 · `term_tick` :5870 · `term_release_state` :5765 · `app_term_open64` :5952 · `app_term_reset64` :6072。
* 真正的绘制调用极窄：`fb_fill_rect` 3 处（`:748/:777/:827`）+ `font_*` 13 处（`font_select(FONT_FACE_MONO)` :135/:626/:633/:758、`font_glyph_advance(_cp)` :627–628/:634/:136、`font_cell_height64` :140、`font_draw_glyph(_cp)` :763/:765、`font_set_stem_curve64` :761/:767）+ `gui64_*` 的窗口建/毁/激活/标脏（~30 处）；`gfx64_*` / `theme64_*` / `icons64_*` / `wl64_*` **0 处**。
* 但**数据面直耦合**：`term_draw` 直读 `ts->cells/attrs/sb/sba`（`:799–806/:824`），`ts_putc` 直写格网并标脏（`:687–703`），全部命令经 `ts_puts/ts_putc` 直接改 `TerminalState`（894 次调用）；`term_draw / term_key / term_tick / term_wheel` 是传进 `gui64_create_window(… term_draw, term_key …)` :5983–5984 的**内核函数指针**（`gui64_set_tick` :6043、`gui64_set_wheel` :6044；外壳调用点 `kernel/gui64.cpp:2941` `w->draw(w)`、`:574` 存 `on_key`、`:4291` `on_wheel`）。
* 直穿 `Window` 字段：`w->client_x/y/w/h` :772–773、`w->anim_kind` :780、`w->active` :821、`w->closing` :5873、`w->userdata` :365–366/:5771/:6038、`w->app_id` :365/:381、`win->x/y/w/h` :5990–6021。

### 1.4 状态与内存

| 项 | 位置 | 量 |
|---|---|---|
| `struct TerminalState` | :199–225 | ~872 B |
| 活网格 `cells` 2B + `attrs` 1B | :152/:5902–5915 | `TERM_BUF_MAX=256×72=18,432` 格 → 55,296 B |
| 历史环 `sb` 2B + `sba` 1B | :169/:5902–5915 | `128×256×3` → 98,304 B |
| 单实例 kmalloc | :5902–5908 | **154,472 B ≈ 150.9 KiB** |
| `TERM_MAX_INST=4` 上限 | :116 | **617,888 B ≈ 603 KiB**（`MEM_OWNER_TERMINAL_64`） |
| `Sh64Mail`（一页邮箱） | :5235–5244/:5255 | 2,592 B（`SH64_MAIL_VA64=0x100060000`；第四十三批后 ABI 态零流量、仍映射） |
| `g_sh_pend64[2048]`（会话 FIFO） | :5294 | 2,048 B |
| `g_big64_buf[65536]` | :1897 | 65,536 B（bigtest 专用） |

---

## 2. 门禁 B：不能一次搬完整 —— 硬缺口表

| # | 缺口 | terminal64 调用点 / 证据 | 内核实现 / ring-3 现状 | 为什么 ring-3 现在做不到 | 最小前置 |
|---|---|---|---|---|---|
| 1 | **窗口回调模型不是服务接口** | `terminal64.cpp:5983-5984` `gui64_create_window(… term_draw, term_key, nullptr, APP_ID_TERM)` · `:6043` `gui64_set_tick(win, term_tick)` · `:6044` `gui64_set_wheel(win, term_wheel)` | 外壳直调函数指针：`kernel/gui64.cpp:2941` `w->draw(w)`、`:574` 存 `on_key`、`:705-706` 存 on_tick/on_wheel、`:4291` `ww->on_wheel(ww, dz)` | ring-3 只有 wl surface + seat 事件（wl 15–21 / 27 / 28 / 35 / 36；事件 7/8/9），没有内核 `Window*`/回调注册口 | 需整套窗口过程重写（wl surface + shm + 事件循环），属重写不是搬移 |
| 2 | **直穿内核 `Window` 结构体字段** | `:772-773`（client_x/y/w/h）· `:780`（anim_kind）· `:821`（active）· `:5873`（closing）· `:365-366/:5771/:6038`（userdata）· `:365/:381`（app_id）· `:5990-6021`（win->x/y/w/h） | `kernel/gui64.h:73/97/106` 的 `Window` 在内核地址空间 | ring-3 拿不到 `Window*`，需全部改成协议字段 | 同 #1 |
| 3 | **绘制原语是内核 fb/font 驱动** | `fb_fill_rect` :748/:777/:827 · `font_select(FONT_FACE_MONO)` :135/:626/:633/:758 · `font_set_stem_curve64` **:761/:767（终端专属笔画曲线）** · `font_cell_height64` :140 · `font_draw_glyph(_cp)` :763/:765 | `kernel/fb.h` / `kernel/font.h:9`（`FONT_FACE_MONO`）；`font.cpp:1258`（stem）/`:1330`（cell_h）/`:1126`（advance） | ring-3 只有 **ABI 34** `text_raster64`（`syscall64.h:539-558`：固定 `font_select(2)`、in≤191 B、out_h≤48、单格一次）与 `utk_text`（行高写死 20，`utk.c:749`）；**无 `font_cell_height64` / `font_set_stem_curve64` 口**；60×40 整屏重画 = 2400 次 syscall（性能待测） | 需新 ABI 或改判据（终端等宽/行高/灰阶 8 档判据见 §2.1 专用套件） |
| 4 | **格网 / 历史数据面投递通道不存在** | `TerminalState` 一次 kmalloc :5902–5908（154,472 B）；`term_draw` 直读 `ts->cells/attrs/sb/sba` :799–806/:824；唯一「文本出口」是 shell 会话 fd1 字节流 `term64_shell_out64` :5410（`kernel/fd64.cpp:1059-1062`） | 无任何 ABI 把内核态格网/属性/历史行/光标拷给 ring-3；ABI 13/14 只是 shm 分配+映射 | 没有格网投递口，ring-3 窗口「画什么、谁算出来的」无解；也没有「请求重排/滚历史」反向口 | 二选一：① 新 ABI（格网只读口 / 只读 shm 网格）；② 把终端引擎也搬 ring-3（= 连同 63 个 `cmd_*` 一起搬，见 #5） |
| 5 | **命令分派不是数据表；40 条命令无等价 ABI** | `shell_exec` :4774–5208（70 分支 / 95 字面）；63 个 `cmd_*` 3,032 行；无替代的 9 类：`audio info/vol/mute/outputs/select_output`（`hda64_` 11 符号）· `lspci/hw`（`hw_info64`/`hwinfo64_`）· `disk/ata`（`ata64_identify` :3240）· `disp/display`（`display64_`/`edid64_`）· `syslog/state/health/dmesg`（`sysstate64_`/`con64_`）· `store/session/update/preload`（`store64_`/`session64_`/`update64_`/`preload64_`）· `useradd/userdel/passwd/users/su/sudo/loginctl`（`userdb64_` 15 符号）· `kill` 的 task 路（`task_kill64` :4913）· `iso/fdtest/fd/rust` 与 `reboot/shutdown/bsod/panic`（`sys_reboot64` :4895 / `sys_shutdown64` :4902 / `panic64_controlled64` :3680） | `kernel/syscall64.cpp`：`hda64_*` 0 处、`hw_info64`/`hwinfo64_` 0 处、`ata64_` 0 处、`display64_`/`edid64_` 0 处、`sysstate64_`/`con64_` 0 处、`store64_`/`session64_`/`update64_`/`preload64_` 0 处、`userdb64_` 0 处、`task_kill64` 无 ABI；`syscall64.h:442` 号段 1..36 + 48..56（37 已用，只读 2 op） | 剪掉 = 功能退化（这 40 条命令消失或如实失败）；`reboot/shutdown/panic` 必须留内核；ring-3 已有替代只覆盖：`ls`→50/51/52/56、`cat/write/touch/rm/mkdir/tree/chmod/chown/umask`→Linux 0/1/2/87/83/84/90/92/95、`df`→statfs(137)、`date/time`→228/96、`mem/perf/irq/uptime`→`/proc/vimtu/*`+ticks(4)、`vol`→ABI 55、`ping`→socket(41)/ABI 53、`audio playtone`→ABI 49 | 先裁：新 `/proc/vimtu/*` 只读合成面或新 ABI 号；并裁「带条件不做」清单 |
| 6 | **配置写（语言 / 字号 / 主题）** | `cmd_lang` :2610–2629（写 `gui64_set_lang_zh` + `ui.lang` `config64.cpp:86`）· `cmd_set` :2631–2648 · `cmd_cfg` :3350–3463 · `cmd_boot` :3538–3583 | ABI 37 **只读 2 个 op**（`syscall64.h:452-454`：`show_system` / `lang_zh`）；`ui.font.size`（`config64.cpp:124`）、`ui.theme`（`:107`）连读都没有；`explorer_rt.c:1502-1503` 已登记同一处边界 | `lang` 写、`set`、`cfg` 落盘、字号/主题读全无口 | 同 explorer P1 口径：扩 37 的 op（只读）或裁「ring-3 终端不跟随字号/主题、`lang/set/cfg` 带条件不做」并如实登记 |
| 7 | **前台 ring-3 进程的 stdin/Ctrl+C 钩子挂在「内核终端会话」上** | `term_key` 的 `ts->r3_pid>0` 分支写 `ts->sinb[512]` :5801–5821；`term64_stdin_read64` :5310 · `term64_shell_out64` :5410 · `term64_shell_is_current64` :5445；`sig64_tty_int64` :5802/:5837；`term_tick`→`sh64_poll64` :5877（抽干 shell 输出/收割进程） | 弱符号引用：`kernel/fd64.cpp:783/957-958`、`:785/1060-1061`、`kernel/syscall64.cpp:176/4793`；会话表 `g_inst[]`/`g_r3_ts64` :4686 | 窗口搬到 ring-3 后无人收键、无人叫 `sh64_poll64`；`/bin/shell.bin` 的 fd 0/1 通路（39–43 批五刀成果）会断；`wl64` seat 只做 surface 命中路由，不等于 tty 语义 | 先裁：ring-3 终端是否继续给 ring-3 子进程当 TTY；若是，需把「终端会话」剥离成内核对象（或新 ABI 登记会话窗口 + 事件） |
| 8 | **「活跃 / 失活」不可见** | 光标只在 `w->active` 时画（`:821`）；`gui64_set_active` :5960 | wm 导出 flags 仅 PENDING/CONTENT/HASBUF/DECOR/COLLAPSED/MAXED/MINIMIZED/NOHIT（`user/wm/wmabi.h:60-69`、`wl64.cpp:1548-1556`） | ring-3 无 ACTIVE 位、无 activate 事件，窗口收不到「我失活了」 | 小：23 号 flags 加 ACTIVE 位或新 wl 事件；或裁「总是画光标」并登记 |
| 9 | **`gui64_dirty` 不可重入 + 本地化耦合** | `ts_dirty_client` / `ts_dirty_row` 直调 `gui64_dirty`（:502/:510）；`:5427–5429` 自注「不在 syscall 上下文调 `gui64_invalidate_window`——`dirty_add`/`dirty_coalesce64` 不可重入」；`gui64_tr(` **89 处**、`gui64_lang_zh` 5 处 | `gui64.h:130/128`；语言位只在 `gui64.cpp:159/802` | 窗口搬 r3 后每帧跨特权级标脏会撞该竞态；89 处本地化串表无 ring-3 权威源（`utk_lang_zh` 不读 config64） | 随 #1/#4 一起重写；本地化读走 ABI 37 op=1（写无口，见 #6） |

### 2.1 非技术缺口但同批必改的契约面（量级，本批一字未动）

* **tests（`tests/*.py` 只读统计）**：`[APP] term opened` **85 文件 / 183 处** · `[TERM] cmd` **30 / 199** · `[TERM]` **37 / 275** · `[SH64]` **24 / 138** · `[UI] term layout` 3 文件 · `[UI] term fit above dock` 1 文件 / 3 处（`logfollow64_test.py`）· `[TERM] scroll` 1 / 2（`wheel64_test.py`）· `[APP] term closed` 2 / 3 · `[TERM64] dmesg follow` 2 / 4。
* **专用套件（锁终端渲染/行为，判据不许放宽）**：`fs_term_test.py` · `ext4term64_test.py` · `term_render64_test.py`（纯黑 #000000 >55% / 纯白 #FFFFFF >200 / 灰阶 ≥8 档且纯灰阶 / 灰像素 >500 / 行距 16..20）· `termcjk64_test.py`（`[FONT64] mono ascii=8 cjk=16 ratio=2`）· `wheel64_test.py`（`[TERM] scroll off= hist= rows= dz=` + 像素差 >2000）· `logfollow64_test.py`（`[TERM64] dmesg follow` + `[UI] term layout` + `[UI] term fit above dock`）· `sh64_test.py` / `shls_ev` / `shin_ev` / `shout_ev` / `shfifo_ev` / `shnomail_ev`（`[SH64]` 五刀见证）· 以及 85 个 tests 文件把 `[APP] term opened` 当「开终端」标准步的夹具。
* **内核注册与自检**：`kernel/app64.cpp:519` 原文 `{ "终端", "Terminal", "builtin:term", "terminal", "term shell console", APP_ID_TERM, 1, 0, 0, 0 },`（现役 builtin 仅剩 :519 终端 / :525 设置两行）；`:1287` `if (kBuiltinApps64[0].id != APP_ID_TERM) fail |= 2;`（固定网格第 0 格 = 终端）· `:1294` `name` 非空自检。
* **入口 / 生命周期调用点**：`gui64.h:208-209` 导出 `app_term_open64()/app_term_reset64()`；调用点 `gui64.cpp:2337/3926/4492/5543`、`startmenu64.cpp:1026`、`desktopops64.cpp:157/2300`、`explorer64.cpp:3752`、`session64.cpp:24`（会话表）。
* **`tests/status_report.py` 8 处 `terminal64` 文件级 grep 钩子**：`:381`（cap_kernel_apps 行数出证）· `:686`（cap_bigfile need）· `:721`（cap_multivol need）· `:735`（`cmd_vol|df_print_volumes` grep，移出该文件即 PARTIAL）· `:1385`（`fd64_demo64|fdtest`）· `:1626`（dmesg/boot 数据源双文件）· `:1629`（`boot.verbose`）· `:1657`（`useradd|passwd|whoami|sudo`）。
* **多开 × surface 容量**：`TERM_MAX_INST=4` × 默认客户区 964×644（620,816 px，2.37 MiB shm）· `WL64_MAX_SURFACES64=12`（`wl64.h:107`）· `WM_MAX_SURF=12`（`wm.c:66`）· `MAX_PIXELS=1,048,576`（`wl64.h:138`）· `MAX_FRAMES=1024`（4 MiB shm）——不扩表前提下 4 实例双缓冲会超限。

---

## 3. 「不搬半个」的边界（为什么不能先剪一版）

* **只搬窗口（保留内核命令/会话）**：没有格网/历史投递通道（缺口 #4），ring-3 窗口无数据可画；把 `term_draw_cell/term_draw/term_wheel`（:747–859，120 行）单独抽成「绘制后端抽象」也不等于窗口外置（仍留内核，且只是 #3 的一层）。
* **只搬命令表**：63 个 `cmd_*` 里 40 条依赖无 ABI 的内核接口（缺口 #5）；剪掉它们 = audio/display/hw/lspci/disk/ata/syslog/state/health/dmesg/cfg/set/store/session/update/preload/useradd/passwd/su/sudo/loginctl/reboot/panic 等命令消失或退化；剪掉 `cmd_shell`/fd0-fd1 前端口 = 39–43 批五刀成果倒退（shell 无法当 TTY）。
* **同时搬窗口 + 命令表但不做 tty 会话对象/格网通道**：`/bin/shell.bin` 的 fd 0/1、`term_key` 的 r3 前台 stdin 环（:5801–5821）、Ctrl+C→`sig64_tty_int64`（:5802/:5837）全断（缺口 #4/#7）。
* 任一切法都是「重画一遍窗口但功能倒退」= 搬半个 → **不批**；**不写成 ② 已收**（② 仍已搬 8 窗口、行级真值 9 项 + wl64 半件）。

---

## 4. 下一刀（候选；本批不启动、不写代码，须先裁）

* **不再追加第 N 刀终端前置**：39–43 批五刀（`ls`→ABI 50/51/52 · stdin→fd 0 · stdout→fd 1 · stdin 直取会话 FIFO · 邮箱页退场）已收束，一字不动。
* 若继续候选 **(A) terminal64 本体**，必须先裁两件事（本批只把问题摆出来，不动代码）：
  1. **证据面**：是否允许新 ABI 号 / 新 `/proc/vimtu/*` 只读合成文件（按最小成本排序：`/proc` 只读合成 > 新 ABI 号；`reboot`/`shutdown`/`panic` 必须留内核）；号段 1..36 + 48..56 中 37 已用（只读 2 op），其余空号须先裁。
  2. **降级面**：哪些命令「带条件不做」（如实失败并登记，照 explorer 的 `.vap`/FAT32 先例），哪些必须等价搬（`cmd_shell`/fd0-fd1 五刀见证、`ls/cat/df/vol` 等既有判据）。
* 或转候选 **(B) ③ 地址空间**（只登记不启动；单独整构建）或候选 **(C) 遗留补证**（`vol_switch` 逐字节证据 3 连跑 · `recycle_ring3` P3-b bimodal 定因 · 老套件 `a42a64_test`/`dir64_test`/`busybox64_test` 三条根因 · `viewer64` ① 期抢按键竞态 · `sh64_test` 既有原子性红 —— 均判据不改、既有红点只登记不修）。
* 本批落盘：把「terminal64 本体整搬」登记为**门禁不通过挡点**（同 35 批 explorer 门禁先例）；主 Agent 在下一批按上列候选再裁其一，不并行。

---

## 5. 本批做了什么

* **只读**：4 份只读子智能体勘察（结构 / 命令表 / ring-3 缺口 / 契约影响面）+ 主 Agent 抽查复核：6,094 行 / 309,953 B · 顶层函数 174 · `shell_exec` 70 分支 / 95 处 `st_eq(g_cmd,` / 63 个 `cmd_*` · `gui64_tr(` 89 · 导出符号 5 · `kernel/app64.cpp:519/:1287/:1294` · ABI 37 两 op（`syscall64.h:452-454`）· ABI 34（`:539-558`）· tests 命中数（§2.1）。
* **两份文档**：本裁决书 + `HANDOVER_v0142_recycle_port.md`（§1/§2/§3/§5 更新），单独一个提交。
* **0 行代码、0 构建、0 QEMU（`qemu=0`）、0 扩表**；不动 `kernel/terminal64.cpp`、不动 `kernel/app64.cpp`、不动 `tests/`、不改任何判据、不动 `FD64_PATH_MAX`、不动 `build64/` 产物（保持第 43 批最终镜像：`kernel64_os.bin` 3,825,152 B · `build64/shell.bin` 39,600 B / sha256 前 16 位 `7c719d8c9a69f089` · `build64/sysdisk.img` 46,109,696 B，卷 total 57,474、free **4,209 ≥ `VOL_TRIM_SLACK` 4096**）。
* **验收项如实登记**：本批为只读评估批 → 串口 / 像素 / 单变量反向对照（只撤本批那一处）/ 复原重建复核 / 回归 = **N/A（0 代码 0 构建 0 QEMU）**；既有判据强度一字未放宽（`git diff --stat` 仅 `docs/`）。
