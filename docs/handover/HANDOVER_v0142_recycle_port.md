<!-- 本交接单 = docs/handover/HANDOVER_v0142_recycle_port.md（docs/handover/ 里最新那份） -->

# HANDOVER v0.14.2 —— 当前状态（第三十六批「P1 explorer ring-3 最小前置接口批」已收）〔② 进行中 7/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；未打 tag、未发 Release；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[DECISION_v0142_explorer_ring3_gate.md](DECISION_v0142_explorer_ring3_gate.md)（第三十五批门禁裁决书 = P1/P2/P3 的唯一需求源）·
> [DECISION_v0142_explorer_crosswin.md](DECISION_v0142_explorer_crosswin.md)（第三十三批裁决书）·
> [DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十二批的唯一需求源）。

---

## 1. 当前状态

* **代码提交 = `1036663f`（本批 P1）+ 交接单提交 = `a9df2dc5`；写单时 `HEAD` = `origin/main` = `a9df2dc5`（已推 `a1913cae..a9df2dc5`；本次交接单更新单独提交在其后）。
  第三十五批（只读门禁批）提交 = `a1913cae`（只落两份文档，0 代码 0 构建 0 QEMU）。
* 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；**`qemu-system-x86_64` = 0**；已发布附件与软件库仓库未动。
* 工作区只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）。
* 四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，7/24）** → ③ 地址空间 → ④ 页面滚轮。
* **② 7/24**：calc · mines · notepad · taskmgr · monitor · about · recycle（本批没搬任何应用）。
* **③④ 只登记未启动**；**页表只在 ③ 动一次**。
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

1. **`user/apps/explorer.c` 仍未写（P1 接口已收；P2/P3 未做）—— P1→P2→P3 顺位：P2 为下一刀，P3 才轮 `user/apps/explorer.c`**（还须同批对齐 `app64.cpp:520` / `:1284` 自检、`status_report.py` 10 cap / 52 处（含 `:1549` 字面钩子）、83 处 `[UI] explorer` 打点（82 行））：
   第三十六批落了 P1 的两个前置接口（ABI 54 op=6 / 号 37 cfg_read）与两条裁定；
   还剩 **P2「用户态 GUI 工具箱/重写样板」**（theme tokens / gfx 圆角阴影 / p2ui 弹层 / icons 几何 / 双语串表）与
   **P3「explorer 搬用户态主批」**（`explorer.c` + 大映像构建块 + 同批必改契约：`app64.cpp:520` 与 `:1284` 自检、`status_report.py` 10 cap / 52 处（含 `:1549` 字面钩子）、
   内核 10 符号调用者 + 4 死导出、83 处 `[UI] explorer`（82 行）+ `[UI] exp layout`×2 + `[APP] mypc opened/closed/reset`×3 + `[EXPL] selftest`×2 逐字保留、
   tests `[UI] explorer` 16 文件 171 处 / `[APP] mypc` 14 文件 25 处、docs 三份同步）—— **不搬半个、不拆半批** —— 带条件 · 下一批（P2 → P3，见 §3）。
   **实测体量：`explorer64.cpp` 4,815 行 / 249,451 B / ≈48 个内部符号无等价物**；`≤64 KiB` 门禁可走 **mode 1 大映像**（`elf64.cpp` mode 1 + `/bin/viewer` 128,712 B 先例），
   但**第三十五批门禁判定「一次搬完整」不通过（当时 4 硬接口缺口：`.vap` 启动 / 删除入回收站 / cfg·语言位 / FAT32 覆写；其中删除入回收站与 cfg·语言位已由 P1 开接口，`.vap` 启动与 FAT32 覆写已裁定带条件不做）** —— 带条件 · 下一批。
2. **`ABI 54 op=6 to_recycle` + int 0x80 号 37 `cfg_read` 已收（第三十六批）**；**号段 37 已用（原「37..47 空」作废），ABI 54 同号已到 op=6**；`op>=7 remove_file` 无判据仍不批 —— 带条件 · 下一批。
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
9. **已收的别倒退（本批复核过，数字见 §1）**：ABI 54 op 0..3（off 反向 44/44 · `fe986455`）· ABI 54 op=4/5（第三十四批，off 44/44）·
   ABI 54 op=6 `to_recycle` · **int 0x80 号 37 `cfg_read`**（第三十六批，`explorer_p1_ev` off 39/39 反向）· ABI 55 op=3 · ABI 56 `dir_page` ·
   wl 事件 9 · decor `NOHIT` · `/bin/wm` 抓取者 · **kind=0 拖进回收站已由 ghost drag 修好，现为主判据** ·
   **回收站 ring3 反向 125/125** · `recycle_ev ring3` 123/123 · `rvirt` 66/66 · `ghost` 35/35 · `vol` 36/36 · `explorer_prep` on 47/47 · `explorer_cross` on 50/50。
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

---

## 3. 唯一待执行入口（恢复后从 ② 继续）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（7/24）** → ③ 地址空间 → ④ 页面滚轮。

**下一刀 = 先立「P2 用户态 GUI 工具箱/重写样板」批（P3 explorer 主搬批的前置；P1 已在 `1036663f` 收口）—— 先报 P2 规格与影响面、再落地**：
P1（已收 · 第三十六批 `1036663f`）：ABI 54 `op=6 to_recycle` · 新 int 0x80 号 37 `cfg_read(op)`（开关 `kernel/p1_64.h` 的 `EXPLORER_P1_CHANNEL`，
  `scratch/p1_line.py on|off`）；两条裁定：FAT32 覆写降级 · `.vap` 启动带条件不做；**号段 37 已用（原「37..47 空」作废）**。
P2「用户态 GUI 工具箱/重写样板」：theme tokens（`theme64.cpp:366`）+ gfx 圆角/阴影（`gfx64.cpp:181/189/430`）+ p2ui 弹层（`startmenu64.cpp:238/293/331/333`）
  + icons 几何（`icons64.cpp:796`）+ 双语串表 —— 样板要能过像素判据。
  验收：整构建 → 端到端串口 + 像素 → **单变量反向对照（只撤本批接口）** → 复原重建复核；
  **54（op 0..6）/ 55 / 56 / 37 与 cross / p1 / rvirt / ghost / recycle / vol / prep 既有判据强度一字不放宽**。
P3「explorer 搬用户态主批」：`user/apps/explorer.c` + 大映像构建块（`build64.sh` 新块 + 单开 packer + `probe64 --mode mid`）+ **同批必改**：
  `kernel/app64.cpp:520`（exec -> `/bin/explorer.elf`，**单变量反向对照 = 只把这一行改回 `builtin:mypc`**）· `kernel/app64.cpp:1284` 自检字面断言 ·
  `tests/status_report.py` 10 个 cap / 52 处扫描面（`:1549` 字面钩子、`:1550` kernel64 自检）· 内核 10 符号调用者 + 4 死导出 ·
  83 处 `[UI] explorer`（82 行）+ `[UI] exp layout`×2 + `[APP] mypc opened/closed/reset`×3 + `[EXPL] selftest`×2 逐字保留 ·
  tests `[UI] explorer` 16 文件 171 处 / `[APP] mypc` 14 文件 25 处 · docs 三份同步。
  验收（到时候照做）：整构建 → 端到端串口+像素 → **单变量反向对照（只撤 `app64.cpp:520` 回 `builtin:mypc`）** → 复原重建 → 五套回归 + 五套取证复核；
  反向对照口径先钉在裁决书 §5（正向有 `[APPREG64] launch exec=/bin/explorer.elf` + `[ELF64] load … layout=1` + 新 surface；反向无这些且 `[APPREG64] selftest` 仍 PASS）。
★ **不跳 P3、不一次做两段、不硬啃 4815 行、不搬半个、不写 `user/apps/explorer.c`（P2 期间）、不拆半批、不扩表、不动 `FD64_PATH_MAX`**。
★ 顺手项：`vol_switch_ev --expect on --keep` 连跑 3 次补逐字节证据（不改判据）；`viewer64_test` ① 期抢按键竞态（改测试需批）。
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
  **`p1_line.py on|off`（第三十六批新增；`kernel/p1_64.h` 的 `EXPLORER_P1_CHANNEL`）**。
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
