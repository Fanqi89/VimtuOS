# HANDOVER v0.14.2 —— 第三十批：桌面图标「残影拖动」（GHOST64_DRAG）〔② 仍 6/24；连续三批 0 搬运〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_vol_switch.md](HANDOVER_v0142_vol_switch.md)（第二十九批）。
> 本批证据（scratch）：`ghost30_on.log`（--expect on **35/35**）·`ghost30_off.log`（--expect off 首跑 33/34，1 条红=宿主缺键口径）·
> `ghost30_off2.log`（--expect off **34/34**）·`ghost30_on_final.log`（复原镜像复跑 **35/35**）·`rv30_on.log`（recycle_virt_ev 重立拖拽段后 **65/65**）·`reg30_summary.log`。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（ON → OFF 反向对照 → ON 复原）；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B** |

**② 仍 6/24 —— 连续三批（第 28/29/30）0 搬运是实情**，不许包装成「已收口」。
本批不是搬应用，是修「桌面图标拖动」这条交互缺陷（残影拖动），并**把上一批登记的 pre-existing 缺陷
「我的电脑 kind=0 拖不进回收站」自然修好**（本体不在光标下 → 松手时 `desktopops64_hit64` 命中回收站而不是自己）。

### 本批交付：桌面图标「残影拖动」—— 残影跟光标、本体留原位、松手才提交

* **语义（`kernel/desktopops64.h` 的 `#define GHOST64_DRAG 1`，第 46 行）**：
  * 拖动越过 5px 阈值（`gui64.cpp` 原有 `dx²+dy²>25`）→ `desktopops64_drag_begin64()` 记起点 +
    **`desktopops64_ghost_begin64()` 进残影态**；拖动过程中**不动 `g_items[i].x/y`**（本体画在原位），
    只在 `desktopops64_draw_icons64` 末尾**另画一个跟光标的半透明残影**（位置 = 起点 + ghost 位移，钳法与
    `desktopops64_drag_group64` 逐字一致）。
  * **松手才提交**：左键释放 → 先 `desktopops64_ghost_clear64()`、擦旧残影块、`desktopops64_drag_group64(dx,dy)`
    把本体搬到松手位置，再走原有 `desktopops64_drag_commit64()`（网格吸附 + 占用避让 + 持久化 + `[DESK64] snap` 打点）。
  * 松手落在回收站图标上（单选组）→ 原有分支：`[DESK64] drag to recycle` + `desktopops64_recycle_add64(i)`；
    **此时本体不在光标下**，`desktopops64_hit64` 命中回收站那一项（kind=1）⇒ **kind=0 我的电脑 也能拖进回收站**。
* **新 API（`desktopops64.h` 末尾，实现在 `desktopops64.cpp`）**：
  `desktopops64_ghost_begin64()` · `desktopops64_ghost_move64(dx,dy)`（1 = 位移有变化）·
  `desktopops64_ghost_active64()` · `desktopops64_ghost_clear64()` · `desktopops64_ghost_dx64()` · `desktopops64_ghost_dy64()`。
  状态 = `g_ghost_active / g_ghost_dx / g_ghost_dy`（`desktopops64.cpp` 的 static，与 `g_drag_base_x/y` 同源）。
* **绘制**：把「画一项」从 `desktopops64_draw_icons64` 循环体抽成 `static void dops_draw_item64(int i,int x,int y,int ghost)`；
  **ghost=0 的 alpha 全是 255**（`blend_c64` 对 a≥255 直写）⇒ 正常路径像素与抽出前一致；
  ghost=1：底板 `grad alpha 150` · 描边 `255,255,255 alpha 200`（正常是 `THEME64_A_EDGE=90`）· 标签底板 `alpha 110`（正常 150）
  · 字形/位图不透明。残影分支整段在 `#if GHOST64_DRAG` 里。
* **外壳（`kernel/gui64.cpp`）**：拖动段 `#if GHOST64_DRAG` 新路径 / `#else` 旧路径（拖动中每帧 `drag_group64`，无残影）逐字保留；
  释放段：回收站分支只 `ghost_clear`（`recycle_add` 内 `gui64_invalidate` 整屏重画）、提交分支先 ghost_clear + 擦残影 + `drag_group64` + `drag_commit64`；
  按下图标 / 释放收尾 / `gui64_run` 初始化三处 `ghost_clear` 兜底。
* **单变量反向对照开关**：`#define GHOST64_DRAG 1|0`（`kernel/desktopops64.h:46`，只切这一行；脚本 `scratch/ghost_line.py on|off`）。
  **0 时**：gui64 拖动走旧路径（本体跟光标）、`draw_icons64` 不画残影、`[DESK64] ghost` 行不打
  ⇒ 复现「残影没了、本体跟着光标走、kind=0 拖不进回收站（snap 回弹）」。
* **打点契约（新，只在 GHOST64_DRAG 1 里打）**：
  `[DESK64] ghost begin idx=<i> x=<x0> y=<y0> body=moved=0`（越过 5px 阈值那一瞬，x0/y0=图标原位）·
  `[DESK64] ghost end idx=<i> dx=<有符号> dy=<有符号> commit=<0|1>`（左键释放；commit=0=进回收站 / 1=走提交；
  dx/dy 用 `gui64.cpp` 新增的 `dbg64_sdec64()` 打带符号十进制）。
  既有行一字不改：`[UI] icon drag idx= x= y=` · `[DESK64] drag to recycle idx= kind= target=` ·
  `[RECYCLE64] add kind= name= n= desktop= persisted=1` · `[DESK64] snap idx= to= grid=88x84 origin=24,24 avoid= group=1` ·
  `[CONF64] icon <k> moved to x,y`。
* 交付面：`kernel/desktopops64.h`（+17 行）、`kernel/desktopops64.cpp`（112 行改动）、`kernel/gui64.cpp`（+90 行）、
  `tests/ghost_drag_ev.py`（新 727 行）、`tests/recycle_virt_ev.py`（拖拽段重立，201 行改动）、本交接单。

### 实机取证（出厂镜像；串口 + **拖动中途截屏**像素 + 宿主侧独立解析）

`tests/ghost_drag_ev.py --expect on --keep`（构建 #1）→ **35/35 PASS（229 s，rc=0，qemu=0）**：
* 夹具：临时盘副本（无探针注入；本批不动 ABI）。boot：`[DESK64] init items=3 set=0,1,2| recycle=0`；
  三项坐标 我的电脑(24,24) / 回收站(24,108) / 终端(24,192)；`minimize_all` 清场（热键命中 4 次）。
* 基线 P0：单击选中 我的电脑（`[UI] desktop icon select kind=0`）→ 光标停空白 (600,400) → 截屏。
* **拖动中途（左键按住不放）** `screendump`：光标 (600,400) → 残影目标格 (576,376,48,48)：
  * **P-mid 本体**：原格 (24,24,48,48) 与 P0 选中态 `diff == 0`（**取样点差=0 最大差=0**）⇒ 本体留在原位；
  * **P-mid 残影**：光标处 (576,376,48,48) 与 P0 `diff = 541`（最大差 765，门限 ≥200）⇒ 残影真画上屏；
  * 串口（松手前那一段）：`[UI] icon drag idx=0 x=24 y=24` · `[DESK64] ghost begin idx=0 x=24 y=24 body=moved=0` ·
    **没有** `[DESK64] snap` / `[DESK64] drag to recycle` / `[RECYCLE64] add`（松手才提交）。
* 移到回收站中心 (48,132) 松手：`[DESK64] ghost end idx=0 dx=0 dy=84 commit=0` ·
  `[DESK64] drag to recycle idx=0 kind=0 target=1` · `[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1`。
  （`dx/dy` 判据 = 目标位移 ±6 px：合成鼠标 PS/2 累加器落点有 ±1~2px 抖动，真正判据是后面三条。）
* 第二次拖 **终端(kind=2)** 到空白 (600,400)、原地松手：拖动中 原格 (24,192) `diff == 0`、残影处 `diff = 546`；
  松手 `[DESK64] ghost end idx=1 dx=551 dy=182 commit=1` · `[DESK64] snap idx=1 to=552,360 grid=88x84 origin=24,24 avoid=0 group=1` ·
  `[CONF64] icon 2 moved to 552,360`。
* 双击回收站窗口：`[RECYCLE64] files why=open n=0 virt=1 vol=0` · `count n=1 desktop=2` ·
  `row idx=0 x=419 y=289 w=442 h=24` → **P1 像素：行矩形暗像素 = 747**（3 帧同值 747/747/747，门限 ≥40）。
* **宿主侧独立解析**（`vpm_pack_win.vol_read` 读临时盘 `/store.a|b`，取有效且世代号最大的槽）：
  `cfg.ui.desktop.icons == '1,2|0'`（slot=/store.a gen=3 count=4）· `cfg.icon.x2 == '552'` · `cfg.icon.y2 == '360'`。
* 整份日志无 `PANIC` / `TRIPLE FAULT`。

### 单变量反向对照（只改 `#define GHOST64_DRAG 1→0`，整构建 #2，EXIT=0）

`tests/ghost_drag_ev.py --expect off --keep` → **34/34 PASS**（`ghost30_off2.log`）：
* 串口：整份日志**没有** `[DESK64] ghost` 行（begin/end 都不打）；`[UI] icon drag idx=0 x=24 y=24` 照旧。
* 拖动中途像素：原格 (24,24,48,48) 与 P0 `diff = 576`（最大差 315）⇒ **本体跟着光标走了**；
  光标处 (576,376,48,48) `diff = 573`（最大差 602）⇒ 本体画在光标处。
* 松手在回收站中心：**没有** `[DESK64] drag to recycle`、**没有** `[RECYCLE64] add`；
  有 `[DESK64] snap idx=0 to=24,24 grid=88x84 origin=24,24 avoid=1 group=1` + `[CONF64] icon 0 moved to 24,24`
  ⇒ 复现「hit64 先命中自己 → 回弹」。
* 第二次拖 终端：拖动中原格 (24,192) `diff = 576`（最大差 251，本体不在原位）；松手 `snap idx=2 to=552,360 … avoid=0` 照旧。
* 回收站窗口：`files why=open n=0 virt=0 vol=0` · `count n=0 desktop=3` · **没有** `[RECYCLE64] row idx=` 行（我的电脑 没进回收站）。
* 宿主：`cfg.ui.desktop.icons` **缺键**（= config64 默认 `'0,1,2|'`：集合从未被改过，config64 只落被改的键）·
  `cfg.icon.x2 == '552'` · `cfg.icon.y2 == '360'`。
* **如实记录首跑 1 条红**：`ghost30_off.log` 33/34，唯一红 = 宿主那条期望 `'0,1,2|'` 但槽里**没有这个键**（got=None）。
  判据改为「键在就必须等于默认；缺键 = 编译期默认」（`kernel/config64.cpp:137`），不是放宽（ON 仍要求键在且等于 `1,2|0`）。
* 之后 `ghost_line.py on` 复原 → 整构建 #3（EXIT=0）→ `ghost30_on_final.log` **35/35 PASS（226 s）**。

### 重立 `tests/recycle_virt_ev.py` 拖拽段（同步要求：拖 kind=0；通道判据强度不放宽）

* 第二十八批时该脚本"两种模式都拖 kind=2 终端"（kind=0 有命中顺序缺陷）；本批**重立为拖 kind=0 我的电脑**。
* **通道判据一条不删、门槛不动**：检查条数仍 **65**（`rv30_on.log` → **65/65 PASS，376 s**，rc=0）：
  `[DESK64] drag to recycle idx=0 kind=0 target=1` · `[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1` ·
  P1 像素 ≥40 · `RV54 list rc=1 n=1 kinds=0` + `[RV64] list n=1 cap=8 kinds=0` ·
  `RV54 restore kind=0 rc=0` + `[RV64] restore kind=0 rc=0` + `[RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=3` ·
  P2 像素两判 · badop/badkind（-22 + deny …7 / …C8）· 第二次拖 kind=0 · `delete 0` + `permanent=1` ·
  落盘 `cfg.ui.desktop.icons == '1,2|'`（轨迹 拖0 → `1,2|0`；restore → `1,2,0|`；再拖 → `1,2|0`；delete → `1,2|`）·
  boot#2 `init items=2 set=1,2| recycle=0`、桌面 kinds `{1,2}`、无 kind=0 桌面项、`files why=open n=0 virt=0`、`list rc=0`。
* 只改了被拖 kind 的期望值（2→0）与随之而来的中文名/集合串；`--expect off`（RVIRT64_CHANNEL 0）的判据原样保留，
  但**必须在 GHOST64_DRAG 1 的构建上跑**（写进脚本 docstring：两批各自的反向对照互不叠加）。

### 五套回归（最终出厂镜像 = build #3，串行，每套后 `qemu=0`；`QEMU_LEFT=0`）
| 套 | 结果 | 耗时 |
|---|---|---|
| `version64` | **8/8 PASS** | 103 s |
| `store_min` | **38/38 PASS** | 238 s |
| `appstore_icon` | **79/79 PASS** | 318 s |
| `appstore` | **50/50 PASS** | 146 s |
| `viewer64` | **137/137 PASS** | 404 s |

起跑/回归前各自报负载（构建前 31/27/25、验收前 9/35/34、回归前 27 → `LOAD_BEFORE=25`）。
`startmenu64_test` 单列不进五套汇总（本轮未改未跑）；**M3 站点判据本轮未跑**（没动浏览器），如实留。
---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **② 仍 6/24，连续三批 0 搬运** —— 带条件 · 下一批。剩：终端（`sh64_serve64` ABI 替代）、我的电脑=explorer64（244 KB + 缺通道）、
   设置（202 KB）、回收站（ABI 54+55 已绿，仍差 trash64 语义 ring-3 重写）、dockmenu（弹层无窗口）、hwui（非窗口/进安装内核）、
   附录 A 壳级件（startmenu64/panels64/desktopops64/gui64/locklogin64）。
2. **两块挡点的「影响面 + 最小接口面」（第 29 批留的真值，原样）**：
   * **A) trash64 语义在 ring-3 重写** —— **0 条新内核 ABI**；要逐条对齐 list（跳过 `.meta`，按 name 读 `/Recycle/.meta/<name>.txt` 的 `orig=`/`type=`）/
     restore（跨目录 rename；目标已存在拒绝 why=exists；原父目录没了 why=noparent）/ purge（有界递归 深度≤4、节点≤96）/
     empty；常量 `TRASH64_LIST_MAX=64`、`TRASH64_DIR="/Recycle"`、`TRASH64_META_DIR="/Recycle/.meta"`、`TRASH64_META_EXT=".txt"`；
     `/Recycle` 只在系统卷 boot-ensure 0777（ring-3 uid 1000 不要试图 mkdir）；ring-3 dir64 枚举 >64 条会截断。工作量 ≈ 400–600 行 C。
   * **B) 卷身份边界** —— ABI 55 已交付（第 29 批）：`current()/switch(letter)/list(out,cap)`；当前卷**全局**（非 per-process）、
     explorer `exp_sync_volume()` 会拉回、无路径前缀、`VFS64_SLOT_MAX=4`、FAT32 只读。
3. **★ 本批修掉的 pre-existing 缺陷（从「只登记不修」清单划掉）**：`我的电脑 kind=0 拖进回收站不生效`
   （drag_group64 让 hit64 先命中自身 → snap）—— 残影拖动后**本体不在光标下**，松手时回收站先被命中 ⇒ 现在能拖进。
   `tests/recycle_virt_ev.py` 的 docstring 已把「不要把被拖项改回 kind=0」改成历史留痕 + 拖 kind=0。
4. **新登记（本批发现，pre-existing，未修）**：**开机自检 `sigdemo` 偶发内核 PANIC**（第 29 批发现，1/5 boot）——
   `sig64_copy_to_user64` 往存在但只读（RX）的用户代码页写 → 内核态 #PF → `[PANIC] cpu exception 14 … rip=sig64_sys_rt_sigprocmask64 cr2=0x10000020A`；
   本批验收跑的 **6 次 boot**（ghost on ×2、ghost off ×2、rvirt on ×2）全部进到桌面；**本批未复现**，仍按未修留登记。
5. **两条未定因：只登记、不修、不据此下结论** —— 带条件 · 不排期（字体墙钟 → 16 B 漂移；`stop_vm` kill 未 reap）。
6. **根索引 `HANDOVER.md` 停在第二十三批** —— 只登记、不顺手修。
7. **真值留痕（原样，不再改口径）**：注册表 `kBuiltinApps64` **12 条**；出厂 15 条；`[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk`；
   `cells=10`、`sm_pinned_n64()=min(16,10)=10` ⇒ 10/10 满；「余量 2」是 8→10 扩容增量；**搬 `APP_ID_*` 行不改 bucket ⇒ 不占格**；
   表位 **6/12/16**、**第 7 个回落槽 0**；**页表只在 ③ 动一次，本批没碰**；`/proc` 四条事实；taskmgr 只读第一版限制；notepad 行高 20；
   「双击的文件能存回去」受权限语义约束未做（不许提权）；给 ③ 的 VA 余量表：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

8. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 /
   xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；4 个应用无各自反向对照（`calc`/`mines`/`taskmgr`/`about`，UNVERIFIED）；
   `calc` 循环上限 6000；数字快捷键 1..8 扩到 10 另立一批；terminal/settings/explorer 未动；
   「Dock 图标 / 点了不弹窗」不拿本批抵扣。

---

## 3. 唯一待执行入口（四段顺序钉死）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做桌面图标残影拖动（交互缺陷 + 收掉 kind=0 拖拽缺陷 + 重立 recycle_virt_ev 拖拽段）；③④ 登记不启动。**

1. **下一步（回 ②）**：搬「回收站」窗口到 ring-3（前置 ABI 54 + 55 已绿；按第 2 节 2.A 的语义清单一次搬完，`/Recycle` 只读目录 + 有界递归，
   用 55 号切到系统卷）。每批最多 2 个应用；搬前先数 `[START64] grid apps=` 与 `cells=`（**别拿「数格子」当门槛**）。
2. 接线照旧：`build64.sh`（编译块 + 装卷参数）→ `kernel/app64.cpp` 注册表 exec 行 → `tools/fontdemo_pack_win.py`；
   整构建 → 端到端 → 单变量反向对照。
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
  **不许拿内核镜像字节/CRC 或「余量 N B」打印当证据**（本批 3 次构建 `kernel64_os.bin` 3,808,272 / 3,804,080 / 3,808,272 各自漂，不当证据）。
* **组长制**：主 Agent = 组长独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` / `vimtufiles64.*` / `session64.*` /
  `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` / 两个显式链接清单 / `app64.cpp` 的 `APP_ID_TMGR` 行）、整构建、QEMU、取证、回归、提交；
  **队员只做只读核查 / 写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照开关清单：`text_line.py`、`close_line.py`、`app_line.py`、`sm_grid_line.py`、`ow_np_line.py`、
  `rvirt_line.py on|off`（第二十八批）、`vol_line.py on|off`（第二十九批）、**`ghost_line.py on|off`（第三十批，只切 `kernel/desktopops64.h:46` 的 `#define GHOST64_DRAG` 那一行）**。
* ring-3 三条硬约束：① 0..24 行标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 `commit` + `wl_display_dispatch` 不上屏；产物 **≤64 KiB**。
* **★ 本批踩过的坑**：
  1. **合成鼠标的落点不是命令值**：PS/2 累加器模型（`tests/explorer64_test.py:364-388`）`move_px(N)` 落点 ≈ N−1 px（末尾要清残余），
     `[DESK64] ghost end dx/dy` 之类的"位移"判据要留 ±6 px 容差；能当判据的是命中结果（drag to recycle / add / snap to=）。
  2. **`config64` 只落被改过的键**：反向对照里集合没变 → 宿主槽里**没有** `cfg.ui.desktop.icons` 这个键（缺键 = `config64.cpp:137` 默认 `0,1,2|`），
     别断言成"必须存在且等于默认"。
  3. **拖动中途截屏**：QEMU HMP `screendump` 在左键按住时可用（`mev.screendump(mon, path)`）；基线帧要在"选中后、光标移开图标格"时截，
     否则光标箭头本身落进原格 → diff 不为 0。
  4. **`Edit` 的 `PUT <N:` 是插在第 N 行之前**，`PUT N.=M` 才是替换；行号会随每次编辑漂 —— 改大块前先 Read，改完立刻 `py_compile` / grep。
  5. 老坑：`syscall64.cpp` 是 CRLF；`dbg64_dec` 是无符号的（负位移要另写 `dbg64_sdec64`）；
     Python 重定向到文件时加 `PYTHONIOENCODING=utf-8`；`Select-Object -First N` 会提前关管道。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
