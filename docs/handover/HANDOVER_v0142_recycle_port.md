# HANDOVER v0.14.2 —— 第三十一批：回收站窗口搬 ring-3（/bin/recycle.elf）〔② 7/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_ghost_drag.md](HANDOVER_v0142_ghost_drag.md)（第三十批）。
> 本批证据（scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`）：
> `build31_1_ring3.log`（构建 #1 EXIT=0）·`smoke31.log`（冒烟）·`rc31_ev_ring3.log`（首跑 116/123）·**`rc31_ev_ring3_2.log`（--expect ring3 123/123）**·
> `rc31_virt_on.log`（recycle_virt_ev --expect on 66/66）·`chk31_vol30.log`（vol_switch_ev --expect on 36/36）·`chk31_ghost30.log`（ghost_drag_ev --expect on 35/35）·
> `build31_2_builtin.log`·`rc31_ev_builtin.log`·`build31_3_ring3.log`·`rc31_ev_ring3_3.log`·`reg31_summary.log`。
> 补遗：`build32_1_rvirt_off.log`（ABI 54 off 反向整构建 EXIT=0）·**`rc32_virt_off.log`（recycle_virt_ev --expect off 44/44）**·
> `build32_2_ring3_restore.log`·`rc32_virt_on.log`·`reg32_summary.log`（复原出厂镜像复核）。
> 第三十二批判前裁决（只裁决、0 代码 0 构建 0 QEMU）：`docs/handover/DECISION_v0142_explorer_min_interface.md`。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 构建 | 本批 **5 次整构建全 `EXIT=0`**（31 批 3 次：ring3 → builtin 反向 → ring3 复原；补遗 2 次：ABI 54 off 反向 → ring3 复原） |
| 镜像 | build #5（补遗复原出厂，与 build #3 同大小）：`sysdisk.img` **45,740,544 B**、ISO **100,710,400 B**（`build64/recycle.elf` 27,744 B；五次构建 `sysdisk.img` 同大小） |

**② 7/24**：本批把「回收站窗口」从内核（`kernel/desktopops64.cpp` 的 `rec_*`）搬到 ring-3 **`/bin/recycle.elf`**（第 7 个搬走的应用：
calc / mines / taskmgr / monitor / about / notepad / **recycle**）。连续三批 0 搬运（28/29/30）到此终止。

### 本批交付：回收站窗口 ring-3 化（**0 条新 ABI 号**；wl 只加 36 号、ABI 54 只加 op=3）

* **新文件 `user/apps/recycle.c`**（846 行；`build64/recycle.o` 35,536 B，`build64/recycle.elf` **27,744 B**（≤64 KiB 装载区），sha256=aca49b3664d6a791）：
  * surface **460×300**；客户区 (1,25) **458×274**；行高 26 / 行矩形高 24；三按钮（恢复/永久删除/清空，PAD14 / GAP8 / H30，右对齐）；
    确认框 320×130、按钮 110×30 —— **与内核窗口同一把尺子**（既有测试用串口日志里的屏幕绝对坐标点击/量像素）。
  * 屏幕坐标 = 装饰框 (x,y)（**新 wl 36 号 `wl_surface_geom`** 读回，`[RECYCLE64] geom_q`）+ surface 坐标。
  * ring-3 三条硬约束：内容从 y=25 起画、颜色 0xFFRRGGBB、未 commit+dispatch 不上屏。
  * 事件循环：只判 `e->ev.type`（CLOSE/RESIZE/MOUSE_DOWN）+ `e->surf`/`e->inside`/左键 + `e->sx/sy`（surface 局部坐标，与行/按钮命中矩形同一坐标系）。
* **内核侧（无新 ABI 号）**：
  * `kernel/wl64.h|.cpp`：`WL64_ABI_SURFACE_GEOM64 = 36` + `wl64_surface_geom64(surf, out_uptr)`（写 4×int32 装饰框 `wl64_frame64`；`user64_range_ok64(out,16)`；0 / -1 EPERM / -2 EFAULT / -3 ENOENT；只读不打点）。
  * `user/lib/wl.h|.c`：`V64_NR_WL_SURFACE_GEOM 36` + `wl_surface_geom(int surf, int* out_xywh)`。
  * `kernel/syscall64.h|.cpp`：ABI **54 op=3 `desktop()`**（`RVIRT64_OP_DESKTOP64 = 3`，返回 `desktopops64_count64()` = `g_n`，打 `[RV64] desktop n=<n>`；weak 缺失 -38；受 `RVIRT64_CHANNEL` 门控）；**ABI 55 原样**（ring-3 用它 `current()` 拿当前卷盘符码打进 `files … vol=`）。
  * `kernel/gui64.cpp`：`app_recycle_open64()` 改为**查注册表 `APP_ID_RECYCLE` 的 exec**：以 `/` 开头 → `app_launch_exec64(ex,"recycle")`；否则（`builtin:recycle`）→ 原内核窗口 `desktopops64_recycle_open64()`。桌面双击 / 右键打开 / Dock / 开始菜单 / 会话恢复 / builtin 分派全走这里（唯一分派点）。
  * `kernel/app64.cpp:536`：`APP_ID_RECYCLE` 行 exec `"builtin:recycle"` → **`"/bin/recycle.elf"`**（**单变量反向对照开关 = 这一行的 exec token**；脚本 `scratch/rc_line.py ring3|builtin`，CRLF 保留）。
  * `build64.sh`：新增 `/bin/recycle.elf` 构建块（仿 about 块，`PYRECYCLE` 自检、≤64 KiB）+ `--recycle` 传给 `tools/fontdemo_pack_win.py`（`/bin/recycle.elf` 映射）。
* **语义对齐（§2 2.A 清单，逐条）**：
  * **list**：dir64（50/51/52）枚举 `/Recycle`，**跳过 `.meta`**；每条读 `/Recycle/.meta/<name>.txt` 的 `orig=` 行（缺/坏 → `orig="?"`、不假装）；上限 **64**（= `TRASH64_LIST_MAX`）。
    行序 = **虚拟项在前（ABI 54 op=0）**、真实条目在后。
  * **restore 真实条目**：检查顺序与 `trash64_restore64` 一致 —— `nometa`（无 meta）→ `noparent`（原父目录不在）→ `exists`（**目标已存在，绝不覆盖**）→ `rename`（82 跨目录 rename）→ 成功后 `unlink` meta。
  * **restore 虚拟项**：ABI 54 op=1（与内核窗口行点击**同一份** `rec_virt_restore_index`，日志由内核打）。
  * **purge 真实条目**：**有界递归**（深度 ≤4、节点 ≤96、单目录孩子 ≤16；超界 `why=budget` 并保留未删部分，与 `trash64.cpp` 的 `tr_rm_tree64` 同界）→ unlink(87) / rmdir(84) → 删 meta。虚拟项走 ABI 54 op=2。
  * **empty**：虚拟项逐个 ABI 54 op=2；真实条目循环 list+purge 直到没有进展（`fail` 如实计数）。
  * **常量**：`RC_MAX=64` / `"/Recycle"` / `"/Recycle/.meta"` / `".txt"` / `".meta"` / `TRASH64_MAX_DEPTH=4` / `TRASH64_MAX_NODES=96` / 孩子 16 —— 与 `kernel/trash64.h:40-47`、`trash64.cpp:430` 逐字相同。
  * **`.meta` 命名**：`<name>.txt`（`foo.txt` → `/Recycle/.meta/foo.txt.txt`）与 `tr_meta_path` 相同；内容 `orig=<全路径>\ntype=file|dir\n`。

### 如实写下的差异（ring-3 窗口 vs 内核窗口；不假装逐字相同，判据按模式分别断言）
1. 真实行 `kind=`：ring-3 文件 **9** / 目录 **3**；内核 `rec_row_kind` 因 `type ? FOLDER : FILE`（`VFS64_TYPE_FILE=1`/`DIR=2` 都真）**恒为 3**。
2. restore 真实条目 `to=`：无 meta 时内核 `to=?`、ring-3 `to=-`；成功 `why=`：内核**空串**（`why= real=1`）、ring-3 `why=-`；`delete done` 成功 `why=` 同理。
3. ring-3 restore 没有 `gone`/`readonly`/`noname` 三种 why（§2 2.A 只要求 nometa/noparent/exists；ring-3 用 rename 失败兜底 `why=rename`）。
4. ring-3 **不发** `[TRASH64] *` 行（那是内核 trash64 的打点）；`[RECYCLE64] *` 行由 ring-3 应用自己按**同一格式**打。
5. restore 真实条目的 `desktop=`：内核先打 `g_n` 再 `desk_sync`（desktop=3）；ring-3 轮询 `g_n` 变化后打（desktop=4）。
6. `files … vol=`：ring-3 打 ABI 55 `current()` 的盘符码（**67**='C'）；内核打 `deskdir64_vol64()` 的 VFS 槽号（**0**）。
7. 关窗：ring-3 = `[DOCK64] run-del win=` + `[WL64] ctl id=… action=close by=… notify=… destroyed=1` + `[RECYCLE64] exit reason=close frames=` + `[PROC64] exit pid=… code=0`；内核窗口只有 `[DOCK64] run-del win=`。
   每次双击图标 = **新进程新窗口**（不再单例 `gui64_set_active` 唤回）；`Ctrl+Shift+W` 只最小化内核 `Window`，对 ring-3 surface **无效**；新窗口按槽位铺开（`slot k` → `(410+82k, 250+50k)`）。
8. ring-3 restore 真实条目后的桌面同步是 `[DESKDIR] scan why=fs … added=1`（rename 抬 mut_gen → tick）；内核窗口是 `why=restore`。
9. ring-3 empty 删虚拟项由内核打 `[RV64] delete kind=…` + `[RECYCLE64] delete done kind=… n=… permanent=1`；内核 `rec_empty` 静默把 `g_rec_n=0`。
10. 内核仍有的 `[APP] recycle closed`（`desktopops64_recycle_reset64`）在生产路径没有调用者（两模式都不打）。

### 实机取证 —— ring3（出厂镜像 build #1；串口 + **像素** + 宿主侧独立解析）
`tests/recycle_ev.py`（新，1169 行）`--expect ring3 --keep` → **123/123 PASS（799 s，rc=0，qemu=0）**（`rc31_ev_ring3_2.log`）：
* **首跑如实记录** `rc31_ev_ring3.log` = **116/123**，7 条红全是**期望值/记号**（不是放宽）：
  ① 还原的 `rnote.txt` 留在桌面（kind=9）→ 拖走后 `desktop=3`（不是 2）；② 重开计数 `count n=1 desktop=3`；
  ③ 虚拟项还原 `desktop=4`（不是 3）；④ 虚拟项还原后桌面顺序变成 `[回收站(0), 终端(1), rnote.txt(2), 我的电脑(3)]` → 拖 终端 `target=0`（不是 1）；
  ⑤ `add kind=2 … desktop=3`；⑥ 第 3 个窗口 `count n=1 desktop=3`；⑦ autosave 记号打在 P3 像素之后 → 漏过 3 s 延迟那行（改为在点「确认」之前记号）。
* **boot#1**（临时盘副本 + VolumeEdit 注入 4 条真实条目 + `.meta`）：
  `[TRASH64] init vol=0 dir=/Recycle exists=1 created=0 items=4` · `[DESK64] init items=3 set=0,1,2| recycle=0`。
* **开窗**：`[APPREG64] appload exec=/bin/recycle.elf pid=26 kind=elf rc=0 load_ms=292 layout=1 size=27744` ·
  `[RECYCLE64] ver=1 pid=26 w=460 h=300` · `[WL64] surface create id=1 w=460 h=300 shm=0 pid=26 px=138000 fmt=0 slot=0 pos=410,250` ·
  `[DOCK64] ext-add surf=1 win=10001 title=回收站 icon=0` · `[RECYCLE64] geom_q rc=0 x=410 y=250 w=460 h=300` ·
  `[RECYCLE64] files why=open n=4 virt=0 vol=67`（**`.meta` 不被列出**）· `[APP] recycle opened` · `count n=0 desktop=3` ·
  `geom x=410 y=250 w=460 h=300 client=458x274 row_h=26` · `btn idx=0/1/2` · `row idx=0..3`（无 idx=4）。
* **像素**：P1-a row-0 暗像素 **806**（门限 ≥40）· P1-b 窗口矩形 **3690**（≥300）· P2 虚拟行 **666**（≥40）·
  P3-a 空态全高 **326**（>0）· P3-b 行文字带 **0**（<40）。
* **restore-real**：`select idx=0 kind=9 name=rnote.txt real=1` · `restore kind=9 name=rnote.txt to=/home/vimtu/Desktop/rnote.txt rc=0 why=- real=1 n=0 desktop=4` ·
  `files why=restore n=3 virt=0 vol=67` · `[DESKDIR] scan why=fs … added=1 … names=rnote.txt changed=1` · `[DESK64] item idx=3 kind=9 name=rnote.txt`。
* **restore 失败**：`nometa` → `restore kind=9 name=nometa.txt to=- rc=-1 why=nometa real=1 n=0 desktop=4`；
  `exists` → `restore kind=9 name=ex.txt to=/Recycle/rdir rc=-1 why=exists real=1 n=0 desktop=4`；两段均无 `added=1`、无 `rc=0`。
* **两步确认删 rdir（有界递归）**：`delete ask kind=3 name=rdir confirm=1 real=1` ·
  `confirm dialog which=1 confirm_btn=558,433-110x30 cancel_btn=676,433-110x30 two_step=1 (nothing deleted before confirm)` ·
  取消 → `delete ask cancel idx=0 n=0`（前后都无 `delete done` / `[TRASH64] purge`）·
  确认 → `delete done kind=3 name=rdir files=2 dirs=2 rc=0 why=- n=0 permanent=1 real=1` + `files why=purge n=2 virt=0 vol=67`。
* **关窗**：`[DOCK64] run-del win=10001 app=0 running=0` · `[WL64] ctl id=1 pid=26 action=close by=owner notify=1 destroyed=1` ·
  `[RECYCLE64] exit reason=close frames=12` · `[PROC64] exit pid=26 code=0`。
* **虚拟项（ABI 54）**：拖 我的电脑 → `[DESK64] drag to recycle idx=0 kind=0 target=1` + `[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=3 persisted=1`；
  重开 → `files why=open n=2 virt=1 vol=67` + `count n=1 desktop=3`；`select idx=0 kind=0 name=我的电脑 real=0`；
  还原 → `[RV64] restore kind=0 rc=0` + `[RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=4` + `files why=restore n=2 virt=0 vol=67`；
  拖 终端 → `drag to recycle idx=1 kind=2 target=0` + `add kind=2 name=终端 n=1 desktop=3 persisted=1`；重开 → `files why=open n=2 virt=1 vol=67`、`count n=1 desktop=3`。
* **清空（两步确认）**：`delete ask empty-all confirm=1` + `confirm dialog which=2 confirm_btn=722,533-110x30 cancel_btn=840,533-110x30 two_step=1 …`（确认前无 `delete done`）→
  `[RV64] delete kind=2 rc=0` · `delete done kind=2 name=终端 n=0 permanent=1` · `delete done empty-all permanent=1 n=0 virt=1 files=0 fail=0` ·
  `files why=empty n=0 virt=0 vol=67` · `empty (recycle bin is empty)`。
* **宿主侧独立解析**（`tools/vpm_pack_win.py` `vol_read` / `read_store_latest`）：`/home/vimtu/Desktop/rnote.txt == b'hello-recycle\n'`；
  `/Recycle/{rnote.txt,.meta/rnote.txt.txt,rdir,.meta/rdir.txt,nometa.txt,ex.txt,.meta/ex.txt.txt}` 全部 **None**；
  最新有效 store 槽 `cfg.ui.desktop.icons == '1,0|'`（`/store.a` gen=5；轨迹 0,1,2| → 1,2|0 → 1,2,0| → 1,0|2 → 1,0|）。
* **boot#2**（新盘副本 + `deep` 深树夹具）：`[TRASH64] init … items=2`；`files why=open n=2 virt=0 vol=67`、`count n=0 desktop=3`；
  删 `deep`（深度 5 > 4）→ `delete done kind=3 name=deep files=0 dirs=0 rc=-1 why=budget n=0 permanent=1 real=1` + `files why=purge n=2 virt=0 vol=67`；
  删 `other.txt` → `delete done kind=9 name=other.txt files=1 dirs=0 rc=0 why=- n=0 permanent=1 real=1` + `files why=purge n=1 virt=0 vol=67`；
  宿主：`/Recycle/deep/x1/y1/z1/w1/v1/f.txt == b'deep-leaf\n'`（**预算保住了树**）、`/Recycle/deep` 仍在、`other.txt` 与 `.meta` 已删。
* **forbid**：两次开机无 `PANIC` / `TRIPLE FAULT` / `[SYSCALL] enosys nr=54|55` / `[APPREG64] appload FAILED`。

### 既有三套（ring-3 窗口下通过，判据强度不放宽）
| 套 | 结果 | 改动 |
|---|---|---|
| `tests/ghost_drag_ev.py --expect on` | **35/35 PASS（226 s）**（`chk31_ghost30.log`） | **未改一行** |
| `tests/vol_switch_ev.py --expect on` | **36/36 PASS（146 s）**（`chk31_vol30.log`） | **未改一行** |
| `tests/recycle_virt_ev.py --expect on` | **66/66 PASS（367 s）**（`rc31_virt_on.log`） | 65 → 66 条（见下） |
* `recycle_virt_ev` 改动（ring-3 现实，**不是放宽**）：阶段 3 **+1 条**「窗口由 ring-3 进程 `/bin/recycle.elf` 打开（`[APPREG64] appload … kind=elf rc=0`）」；
  P2 改为「按当前 geom 点 X → `[DOCK64] run-del win=` **且** `[WL64] ctl … destroyed=1`（两条销毁见证）→ 再双击 = 新进程/新窗口（几何变了按新 geom 重算行矩形）」；
  `--expect off` 段改为**同一枚闸门的镜像判据**：ring-3 窗口读虚拟项走 ABI 54，通道撤掉 → `files why=open n=0 virt=0` / `count n=0 desktop=0` / **无** `row idx=`；
  新增 **P1off 像素负对照**「行文字带（上半 12 px）暗像素 < 40」；虚拟项存活由内核侧三条钉住（`[RECYCLE64] add … persisted=1`、落盘 `'1,2|0'`、boot2 `[DESK64] init items=2 set=1,2|0 recycle=1`）；boot2 off 同口径。
  ABI 54 判据（list/restore/delete/badop/badkind + deny arg + 无 `[RV64]` 行）**一条不删、门槛不动**。
* **★ 补遗（第三十一批补遗）：`recycle_virt_ev --expect off` 已取证（ABI 54 单变量反向对照）** ——
  `scratch/rvirt_line.py off`（只改 `kernel/syscall64.cpp:3611` `#define RVIRT64_CHANNEL 1→0`；`git diff kernel/syscall64.cpp` 仅这一行）→ 整构建 #4 **EXIT=0**（`build32_1_rvirt_off.log`）→
  `tests/recycle_virt_ev.py --expect off --keep` → **44/44 PASS（302 s，rc=0，qemu=0）**（`rc32_virt_off.log`；现场保留 `%TEMP%\vimtu64_rvirt_x06wmria\serial1.log|serial2.log`）。
  * 反向串口（boot#1）：`[DESK64] init items=3 set=0,1,2| recycle=0` · `[DESK64] drag to recycle idx=0 kind=0 target=1` ·
    `[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1`（内核侧照旧入回收站）· `[APPREG64] appload exec=/bin/recycle.elf pid=26 kind=elf rc=0 … size=27744` ·
    `[SYSCALL] deny nr=54 arg=0000000000000000`（`rc_sync` op=0）· `[RECYCLE64] files why=open n=0 virt=0 vol=67` · `[APP] recycle opened` ·
    `[SYSCALL] deny nr=54 arg=0000000000000003`（`rc_desktop` op=3）· **`[RECYCLE64] count n=0 desktop=0`** · `geom x=410 y=250 w=460 h=300 client=458x274 row_h=26` · `btn idx=0/1/2` ·
    `[RECYCLE64] empty (recycle bin is empty)` · **没有** `[RECYCLE64] row idx=` 行 · **没有** `[RV64]` 行（整份日志）· **没有** `[DOCK64] run-del win=`。
  * 探针（终端 `run /bin/rvirtprobe …`）：`RV54 list rc=-38 n=-38 kinds=-`（+ `[SYSCALL] deny nr=54 arg=0000000000000000`）·
    `RV54 restore kind=0 rc=-38`（+ deny `…0001`；**没有** `[RECYCLE64] restore kind=0` 行）· `RV54 badop rc=-38`（+ deny `…0007`；通道关闭先于 op 校验）· `RV54 done=0`。
  * 像素负对照 P1off：row-0 矩形 (419,309,442,24)，行文字带（上半 12px）**暗像素 0**（<40，没有虚拟行被画上屏）；全高 326（空态提示「回收站是空的。」仍在，从 row.y+12 起笔）。
  * **宿主侧独立解析**（临时盘副本 `/store.a|b`，`read_store_latest`）：`cfg.ui.desktop.icons == '1,2|0'`（`/store.b` gen=2 count=2 keys=2）——
    虚拟项 我的电脑 确实留在回收站里（ring-3 的写从未发生）。
  * boot#2：`[DESK64] init items=2 set=1,2|0 recycle=1`（虚拟项跨重启存活的内核侧证据；桌面 kinds 恰好 {1,2}）· 窗口 `files why=open n=0 virt=0 vol=67` ·
    `count n=0 desktop=0` · **没有** `row idx=` 行 · 探针 `RV54 list rc=-38`（+ deny `…0000`）· **没有** `[RV64]` 行。
  * **唯一改动的期望值（不是放宽）**：off 模式 `count n=0 desktop=2` → **`count n=0 desktop=0`**（boot1/boot2 各一处）。
    理由：`[RECYCLE64] count n=<virt> desktop=<g_n>` 是 ring-3 应用打的，`desktop=` 来自 ABI 54 **op=3 `desktop()`**（同一枚 RVIRT64_CHANNEL 闸门）；
    通道撤掉时 `rc_desktop()`（`user/apps/recycle.c:325-328`）拿不到 g_n、返回 0，应用如实打 0、不假装 2。
    内核侧真值「桌面 2 项 / 虚拟 1 条」仍由三条独立判据钉住：`[RECYCLE64] add … desktop=2 persisted=1`、宿主 `cfg.ui.desktop.icons == '1,2|0'`、
    boot2 `[DESK64] init items=2 set=1,2|0 recycle=1`。判据条数 **44**、门槛（P1off band < 40 等）一字未动；
    code-reviewer 复核结论 **YES（强度完整）**；评审建议的可选加固「断言开窗时 `[SYSCALL] deny nr=54 arg=…3`」本轮**未加**（加了须重跑 off 整构建；如实留作可选加固）。
  * **复原出厂镜像复核（补遗）**：`scratch/rvirt_line.py on` 复原（`git diff kernel/syscall64.cpp` 为空）→ 整构建 #5 **EXIT=0**（`build32_2_ring3_restore.log`）→
    `tests/recycle_virt_ev.py --expect on --keep` → **66/66 PASS（366 s，rc=0，qemu=0）**（`rc32_virt_on.log`）·
    `tests/recycle_ev.py --expect ring3 --keep` → **123/123 PASS（793 s）**（`rc32_ev_ring3.log`）·
    五套回归（`run_all_32.ps1`，`reg32_summary.log`，`LOAD_BEFORE=2`，每套后 `qemu=0`，`QEMU_LEFT=0`）：
    `version64` **8/8**（104 s）· `store_min` **38/38**（238 s）· `appstore_icon` **79/79**（324 s）· `appstore` **50/50**（146 s）· `viewer64` **137/137**（401 s）。
    补遗两次整构建起跑负载 24 / 76；补遗验收链前 36、回归前 7。

### 单变量反向对照（build #2：只把 `kernel/app64.cpp:536` 的 exec token 改回 `builtin:recycle`）
`scratch/rc_line.py builtin`（只改那一行的一个 token；`git diff` 仅注释差异）→ 整构建 #2 **EXIT=0** → `tests/recycle_ev.py --expect builtin --keep`：
`tests/recycle_ev.py --expect builtin --keep` → **125/125 PASS（787 s，rc=0，qemu=0）**（`rc31_ev_builtin.log`；builtin 模式多 2 条「没有 appload / 没有 [WL64]」断言）：
* **单变量**：构建 #2 与构建 #1 的源码只差 `kernel/app64.cpp:536` 的一个 exec token（`/bin/recycle.elf` → `builtin:recycle`）；
  `rc_line.py` 保 CRLF、遇非预期直接 abort；构建 #2 仍照常产出 `build64/recycle.elf` 27,744 B（只是不被注册表指向）。
* **同一套夹具、同一套点击/像素操作全通过**，串口/像素与 ring3 双向对照：
  * 开窗：`[RECYCLE64] files why=open n=4 virt=0 vol=0`（`vol=0` = VFS 槽号；ring3 是 67）· `count n=0 desktop=3` ·
    `geom x=410 y=230 w=460 h=300 client=458x274 row_h=26`（内核窗口 y=230；ring3 槽位 0 是 250）· `row idx=0..3`；
    **没有** `[APPREG64] appload exec=/bin/recycle.elf` / `[WL64] surface create` / `[RECYCLE64] ver=1` / `geom_q` / `[DOCK64] ext-add`（内核直接建窗口）。
  * 像素（同判据同门限）：P1-a **990**（≥40）· P1-b **5610**（≥300）· P2 **747**（≥40）· P3-a 全高 **373**（>0）· P3-b 行文字带 **0**（<40）
    （ring3 对应 806 / 3690 / 666 / 326 / 0 —— 两模式都过门，不是互相抵账）。
  * restore-real：`[RECYCLE64] restore kind=3 name=rnote.txt to=/home/vimtu/Desktop/rnote.txt rc=0 why= real=1 n=0 desktop=3`（**kind=3** = 内核老口径；`why=` 空；`desktop=3` 先打 g_n 再 desk_sync）
    + `[TRASH64] restore name=rnote.txt to=/home/vimtu/Desktop/rnote.txt rc=0 why=-` + `[RECYCLE64] files why=restore n=3 virt=0 vol=0` + `[DESKDIR] scan why=restore … added=1 … names=rnote.txt`（ring3 是 `why=fs`）。
  * restore 失败：`nometa` → `restore kind=3 name=nometa.txt to=? rc=-1 why=nometa real=1 n=0 desktop=4` + `[TRASH64] restore name=nometa.txt to=- rc=1 why=nometa`；
    `exists` → `restore kind=3 name=ex.txt to=/Recycle/rdir rc=-1 why=exists … desktop=4` + `[TRASH64] restore … rc=1 why=exists`。
  * 两步确认删 rdir：`[TRASH64] purge name=rdir type=dir files=2 dirs=2 rc=0 why=-` + `[RECYCLE64] delete done kind=3 name=rdir files=2 dirs=2 rc=0 why= n=0 permanent=1 real=1` + `files why=purge n=2 virt=0 vol=0`。
  * 关窗：只有 `[DOCK64] run-del win=…`；**没有** `[WL64] ctl`、**没有** `[RECYCLE64] exit reason=close`；整份日志无 `[RV64]`、无 `[SYSCALL] enosys nr=54|55`。
  * 虚拟项：拖 我的电脑 / 终端、选行、还原（`[RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=4`，**无** `[RV64]`、无额外 `files why=restore`）、清空（`[TRASH64] empty n=2 files=2 dirs=0 rc=0 why=-`，**无** `[RECYCLE64] delete done kind=2`）全部同判据通过。
  * boot2（deep 深树）：`[TRASH64] purge name=deep type=dir files=0 dirs=0 rc=1 why=budget` + `delete done … why=budget`；other.txt → `[TRASH64] purge name=other.txt type=file files=1 dirs=0 rc=0 why=-`；
    宿主三条同值（deep-leaf 保住 / `/Recycle/deep` 仍在 / other.txt 与 .meta 已删）；`cfg.ui.desktop.icons == '1,0|'` 同值。

### 复原出厂镜像（build #3：`rc_line.py ring3` 复原）与回归
`rc_line.py ring3` 复原（第 536 行回到 `/bin/recycle.elf`，与构建 #1 源码逐字相同）→ 整构建 #3 **EXIT=0**（`build31_3_ring3.log`）→ 出厂镜像复核：
* `tests/recycle_ev.py --expect ring3 --keep` → **123/123 PASS（845 s，rc=0，qemu=0）**（`rc31_ev_ring3_3.log`）。
* `tests/recycle_virt_ev.py --expect on --keep` → **66/66 PASS（435 s）**（`rc31_virt_on_3.log`）。
* `tests/ghost_drag_ev.py --expect on` → **35/35 PASS（246 s）**（`rc31_ghost_on_3.log`）。
* `tests/vol_switch_ev.py --expect on` → 首跑 **35/36**（`rc31_vol_on_3.log`；唯一红 = 探针 `VP55 list rc=2 letters=CD` 在段内找不到，其余 35 条全过：cur/recy/switch/marker/done + 像素 + 宿主解析）→
  按 flake 纪律带 `--keep` 复跑 → **36/36 PASS（131 s）**（`rc31_vol_on_3b.log`）→ **判一次偶发（未定因：首跑没保留串口；判据/脚本一字未改，`git diff tests/vol_switch_ev.py` 为空）**。
  构建 #1 上同一脚本 **36/36**（`chk31_vol30.log`，146 s）。
* 五套回归（出厂镜像 build #3，串行，每套后 `qemu=0`；`QEMU_LEFT=0`；`reg31_summary.log`，`LOAD_BEFORE=4`）：

  | 套 | 结果 | 耗时 |
  |---|---|---|
  | `version64` | **8/8 PASS** | 107 s |
  | `store_min` | **38/38 PASS** | 238 s |
  | `appstore_icon` | **79/79 PASS** | 318 s |
  | `appstore` | **50/50 PASS** | 147 s |
  | `viewer64` | **137/137 PASS** | 409 s |

  `startmenu64_test` 单列不进五套汇总（本轮未改未跑）；**M3 站点判据本轮未跑**（没动浏览器），如实留。
* 起跑/回归前各自报负载（构建 #2 前 22、构建 #3 前 16、builtin 验收前 41、build #3 复核链前 57；回归前 6 → `LOAD_BEFORE=4`）。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **② 7/24** —— 本批搬走**回收站**（第 7 个）。剩：终端（`sh64_serve64` ABI 替代）、我的电脑=explorer64（244 KB + 缺通道）、
   设置（202 KB）、dockmenu（弹层无窗口）、hwui（非窗口 / 进安装内核）、附录 A 壳级件（startmenu64 / panels64 / desktopops64 / gui64 / locklogin64）—— 带条件 · 下一批。
   （第三十二批判前裁决重核了 explorer 的剩余挡点：不是「244 KB + 缺通道」两句话能概括——见 `docs/handover/DECISION_v0142_explorer_min_interface.md`。）
2. **两块挡点的「影响面 + 最小接口面」**：
   * **A) trash64 语义在 ring-3 重写** —— **本批已交付**（`user/apps/recycle.c`，0 条新 ABI 号；wl 36 号只是读装饰框矩形、ABI 54 op=3 只是 `desktop()`）。
     与内核窗口的日志/行为差异见 §1 的 10 条（逐条有据，不许当成「逐字相同」）。
   * **B) 卷身份边界** —— ABI 55 已交付（第 29 批）：`current() / switch(letter) / list(out,cap)`；当前卷**全局**。
     （第三十二批判前裁决：盘符表仍缺 fs 串/容量/只读/不可浏览卡片 → 最小接口 = ABI 55 加 `op=3 info`（同号加 op、不扩表）；见 `docs/handover/DECISION_v0142_explorer_min_interface.md` §2.A。）
3. **老 GUI 测试未适配 ring-3（只登记、不顺手改；都不在五套回归里）**：
   * `tests/deskfolder64_test.py` 阶段 6 仍断言 `[DESKDIR] scan why=restore … added=1`（ring-3 现实是 `why=fs`）与「Ctrl+Shift+W 最小化 → 双击唤回旧窗口」；
   * `tests/desktopops64_test.py` 默认 `--img build64/system.img`（自 v0.12.9 未跑）；两套要跑必须先按 ring-3 现实改写（**不许放宽**，照 recycle_virt_ev 的办法）。
4. ~~**`recycle_virt_ev --expect off` 未取证**~~ → **已在第三十一批补遗收口**：`RVIRT64_CHANNEL 0` 整构建 #4 → `recycle_virt_ev --expect off` **44/44 PASS（302 s）**（见 §1「补遗」）。
5. **已登记 pre-existing（不修）**：开机自检 `sigdemo` 偶发内核 PANIC（`sig64_copy_to_user64` 写 RX 用户页 → `[PANIC] cpu exception 14 …`；
   第 29 批 1/5 boot 发现；**本批全部验收 + 回归（3 次构建 + 冒烟 + 三套/新验收 + 五套回归，20+ 次 boot；各测试 forbid 判据全过）未复现**）；两条未定因（字体墙钟 / `stop_vm` kill 未 reap）；根索引 `HANDOVER.md` 停在第二十三批。
6. **真值留痕（原样，不再改口径）**：注册表 `kBuiltinApps64` **12 条**；出厂 15 条；`[START64] grid apps=16` = 15 + 夹具 `/apps/store.lnk`；
   `cells=10`、`sm_pinned_n64()=min(16,10)=10` ⇒ 10/10 满；**搬 `APP_ID_*` 行不改 bucket ⇒ 不占格**；表位 **6/12/16**、**第 7 个回落槽 0**；
   **页表只在 ③ 动一次，本批没碰**；`/proc` 四条事实；taskmgr 只读第一版限制；notepad 行高 20；
   「双击的文件能存回去」受权限语义约束未做（不许提权）。给 ③ 的 VA 余量表：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

7. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 /
   xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；4 个应用无各自反向对照（`calc`/`mines`/`taskmgr`/`about`，UNVERIFIED）；
   `calc` 循环上限 6000；数字快捷键 1..8 扩到 10 另立一批；terminal/settings/explorer 未动。

---

## 3. 唯一待执行入口（四段顺序钉死）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，7/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只搬「回收站窗口」到 ring-3（+ 单变量反向对照 + 复原出厂镜像复核）；③④ 登记不启动。**

1. **下一步（回 ②）**：继续搬下一个应用（终端 `sh64_serve64` 替代 / 我的电脑=explorer64 / 设置 —— 三选一，各是整批）；
   每批最多 2 个应用；搬前先数 `[START64] grid apps=` 与 `cells=`（**别拿「数格子」当门槛**）。
   （ABI 54 反向对照已在第三十一批补遗取证：`scratch/rvirt_line.py off` 整构建 → `recycle_virt_ev --expect off` 44/44 → 复原；见 §1「补遗」。）
   ★ **第三十二批判前裁决（只裁决 · 0 代码 0 构建 0 QEMU）**：`docs/handover/DECISION_v0142_explorer_min_interface.md` ——
   我的电脑/explorer **不能直接开搬**：mtime 不挡（0 新接口）· 无 ring-3 入口不挡（`APP_ID_MYPC=7` + 注册表行 + argv 通道已齐，按 recycle 同款单变量接线，0 扩表）；
   **要 1 个新 op（ABI 55 `op=3 info` 盘符表）+ 1 条 dir64 续读通道（>64 条静默截断：/bin 77、/tcc/include 95 —— 据 fd64.cpp 注释，实盘计数未验证；/System/icons/system 干净构建 63 在限内；不扩 `FD64_DIR_CACHE=64`）+ 路径接受 UTF-8/空格**
   （`FD64_PATH_MAX 64→128` 属扩表 → 单列、本轮不批）；另 ≈48 个内核符号无等价物 + 5 类跨窗口机制（残影/落点/捕获/桌面/热插拔）要单列裁决。
   **若获批：先做「explorer 公共前置接口批」，再做「搬 explorer」批；直接搬 = 搬半个（本裁决不同意）。**
2. 接线照旧：`build64.sh`（编译块 + 装卷参数）→ `kernel/app64.cpp` 注册表 exec 行 → `tools/fontdemo_pack_win.py`；
   整构建 → 端到端 → 单变量反向对照 → 复原出厂镜像。
3. 回归五套不退化、每套后 `qemu=0`；flake 纪律：再红先带 `--keep` 复跑再判，别默认 flake、不改判据；`startmenu64_test` 单列；M3 站点判据未跑如实留。

**③ 地址空间（不是「添加」）**：补 UEFI 固件页表下**如实降级面**，BIOS/UEFI 双路径**同一组判据**；KPTI 双页表**不重做**；
零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` 全要重验；动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**。

**④ 滚轮**：只写「**滚轮方向 = 拖右侧滑块的方向**」；拖拽滑块当基准，滚轮 / PageDown / 方向键向它对齐；
**逐面实测、只改反了的面，不全局翻符号**。**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件」是**每批硬纪律**（同样不动软件库仓库）。
* **发版 ≠ 欠账清零**：当前 HEAD 已是回归全绿、可回读 sha256 的快照，技术上随时能发一个如实登记边界的 0.14.2；
  **但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **构建时间戳渗进内核 → 跨构建字节不可复现**：改前/改后对照一律串口/像素功能判据，
  **不许拿内核镜像字节/CRC 或「余量 N B」打印当证据**。
* **组长制**：主 Agent = 组长独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` / `vimtufiles64.*` / `session64.*` /
  `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` / 两个显式链接清单）、整构建、QEMU、取证、回归、提交；
  **队员只做只读核查 / 写互不重叠的新文件**，不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照开关清单：`text_line.py`、`close_line.py`、`app_line.py`、`sm_grid_line.py`、`ow_np_line.py`、
  `rvirt_line.py on|off`（第二十八批）、`vol_line.py on|off`（第二十九批）、`ghost_line.py on|off`（第三十批，`kernel/desktopops64.h:46`）、
  **`rc_line.py ring3|builtin`（第三十一批，`kernel/app64.cpp:536` 的 `APP_ID_RECYCLE` exec token）**。
* ring-3 三条硬约束：① 0..24 行标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 `commit` + `wl_display_dispatch` 不上屏；产物 **≤64 KiB**。
* **★ 本批踩过的坑**：
  1. **注入夹具的目录必须 `0777`**：`VolumeEdit.put()` 自动建的父目录是 0755（uid 0）→ ring-3（uid 1000）unlink/rmdir 子项失败 →
     `delete done … rc=-1 why=io`（冒烟首跑实测 `rdir` 删不掉）。显式 `ed.mkdirs(path, mode=0o777)` 每一级目录。
  2. **还原的桌面真实文件会改变 `g_n` 与 `g_items` 顺序**：`rnote.txt` 还原到 Desktop 后桌面多出 kind=9 项：
     后续 `[RECYCLE64] add/count/restore` 的 `desktop=` 是 4/3 不是 3/2；虚拟项还原是**追加到末尾** ⇒ 回收站图标的 `g_items` 下标会变成 0
     （`[DESK64] drag to recycle idx=1 kind=2 target=0`）。期望值照真实现场改，不是放宽。
  3. **`Ctrl+Shift+W` 只最小化内核 `Window`**（`gui64.cpp` 的 `top_visible_win64`）；ring-3 surface 不响应；每次双击桌面图标 = **新进程新窗口**（槽位 `(410+82k, 250+50k)`）；
     关窗 = `[DOCK64] run-del win=` + `[WL64] ctl … destroyed=1` 两条见证；X 中心 `(x+w-16, y+12)` 在两种窗口的标题按钮带 `[y+2, y+24)` 内都命中。
  4. **`config64` autosave 3 s 延迟**：记号要在触发改动**之前**打（等 P3 像素量完再记号会漏过那行 —— 首跑第 7 条红就是这样）。
  5. **ring-3 窗口的列表不自动刷新**（不是内核窗口，没有 tick 重画）；改数据后要关窗重开才能看到新行。
  6. 老坑：`syscall64.cpp` / `app64.cpp` 是 CRLF；`dbg64_dec` 无符号；Python 重定向加 `PYTHONIOENCODING=utf-8`；
     `Select-Object -First N` 会提前关管道；`Edit` 的 `PUT <N:` 是插在第 N 行之前。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
