# 第三十二批后 · 裁决书：我的电脑 / explorer 搬 ring-3 的「5 类跨窗口机制 + 接线契约」逐条裁决

> 口径：**只读裁决批**（0 行代码改动、0 次构建、0 次 QEMU、**qemu=0**、**0 扩表**；版本仍 `0.14.1`，未打 tag / 未发 Release / 未动软件库仓库）。
> 前序：[HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md)（第三十二批已收）· [DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十一批后裁决书 = 第三十二批的唯一需求源）。
> 方法：4 个**只读**子智能体并行审计 + 组长复核关键行号（复核项见 §6）。
> 原始报告（scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`）：
> `delegations/call_00_5i42U5PCrE813t4uwbLP9607/report.md`（5 类机制实现细节）·
> `delegations/call_01_CLKWHZjKnqfzMVKjebLB4286/report.md`（接线/契约 + recycle 复用）·
> 子智能体 `3ef82cde`（vol 35/36 定性，回执在会话）· `2d714a1e`（号段与原语，回执在会话）。

---

## 0. 一句话裁决

| # | 机制 | 裁决 | 新接口 | 归哪批 | 扩表? |
|---|---|---|---|---|---|
| 1 | 跨窗口残影（拖拽幽灵） | **0 新 ABI**：幽灵 = 第二张**裸** wl surface（`15 create` + `28 set_decor(0)` + `17 damage` + `18 commit` + `27 move`）；占 1 个 `WL64_MAX_SURFACES64` 槽 | 无（**硬前提**：`/bin/wm` 的命中测试排除裸面） | 与 #3 同批（`/bin/wm` 小批） | 否 |
| 2 | 拖放落点 | **需新接口**：ABI **54 同号加 `op=4 lookup` + `op=5 drop_file`**（同号加 op、不扩表） | ABI 54 op 4/5（+ `op=6 to_recycle` **带条件**） | 下一批「explorer 跨窗口接口批」 | 否 |
| 3 | 鼠标捕获 | **0 新内核 ABI**：洞在 `/bin/wm`（`wm.c:716-728` 纯命中路由） | 无（wm 加「抓取者」状态 + 命中排除裸面） | 下一批 `/bin/wm` 小批 | 否 |
| 4 | 桌面落点 / deskfolder | **与 #2 同一块缺口**（同一对 op 解掉） | 同 #2 | 同 #2 | 否 |
| 5 | USB 热插拔推送 | **0 新 ABI 号**：新 wl 控制事件类型 **9** `WL64_EV_VOLUME64`（`type>=7` 已被 dispatch 放行） | `kernel/wl64.h` 类型 9 + `wl64_broadcast_volume64`（投递 `ev64_push64`） | 下一批 | 否 |

★ **结论不变：不直接开搬 explorer。** 下一刀 = 批「explorer 跨窗口接口批」（完整规格 = §3）+ `/bin/wm` 抓取/命中排除小批；接口批收口后才轮到 `user/apps/explorer.c`。
★ 5 类**都不扩表**；任何「加大表」方案（§4 清单）**一律不批**。

---

## 1. 影响面（实测事实）

### 1.1 旧数更正（本轮实测；旧口径作废，新口径写入交接单）

| 旧说 | 本轮实测（file:line / 命令可复现） |
|---|---|
| `[UI] explorer` **165 处** | **83 处**（82 行、36 个 subcmd），`kernel/explorer64.cpp`；`[UI]` 全文件 85；`git show 0e7baafd:kernel/explorer64.cpp` 同为 83 → 165 无法复现。另：`[UI] exp layout` ×2（`status_report.py:2794` 钉）、`[EXPL] selftest` ×2、`[APP] mypc opened/closed/reset` ×3（`:4623` / `:4513` / `:4640`）。tests/*.py：**16 个文件 171 处** grep `[UI] explorer`；**14 个文件 25 处** grep `[APP] mypc`。 |
| 内核调用者 **5 个** | **8 个内核文件 / 10 个导出符号**（下表）+ 死导出 4 个 |
| `explorer64.cpp` 4815 行 / 249,451 B | ✅ 确认（4815 / 249,451） |
| （新）`tests/status_report.py` 引用 | **52 处 / 10 个 cap**：`cap_explorer_ui`（`:1549` 字面钩子）· `cap_fileops_ui` · `cap_explorer_adaptive` · `cap_ext4_gui` · `cap_ext4_term` · `cap_fat_readonly` · `cap_fs_bigfile` · `cap_multivol` · `cap_realfix64` · `cap_usb_storage` |

**内核调用者（10 符号）**：`explorer64_open64`（gui64.cpp:3473）· `explorer64_open_path64`（desktopops64.cpp:154、gui64.cpp:4474、dockmenu64.cpp:223；`explorer64.h:106` 声明 1 参 / 实现 `:4537` 2 参，老 bug 仍登记）· `explorer64_copy_file64`（deskdir64.cpp:346、terminal64.cpp:2029）· `explorer64_fmt_bytes64`（terminal64.cpp:2071-2072）· `explorer64_show_system64`/`_set_show_system64`（settings64.cpp:2547 / `:3591`）· `explorer64_rescan64`（usb64.cpp:1636）· `explorer64_window64`（gui64.cpp:5617）· `explorer64_drag_paint64`（gui64.cpp:3171）· `explorer64_selftest64`（kernel64.cpp:1314 / `:1483`）。
**死导出 4 个**（0 外部调用者，核实）：`explorer64_open_trash64`（def `:4521`）· `explorer64_reset64`（def `:4628`，`session64.cpp:28` 的 reset 钩子就是 `nullptr`）· `explorer64_drag_active64`（def `:4389`）· `explorer64_drag_rect64`（def `:4390`）。

### 1.2 5 类机制的实现面（explorer64.cpp 行号 + 内核依赖 + ring-3 缺口）

**#1 跨窗口残影（拖拽幽灵）**
- `exp_drag_ghost_rect` `:4088-4101`（偏移读单一真源 `gui64.h:65-66` `GUI64_DRAG_OFF_X/Y`，钳边）· `exp_drag_dirty` `:4102-4106`（→ `gui64_dirty(x-2,y-2,w+4,h+4)`）· `explorer64_drag_paint64` `:4364-4388`（半透明圆角底板 + 图标 + 名字）· `:4389-4390`。
- 挂点：**gui64.cpp:3171** `render()` 里 `wl64_replay_dirty64`（`:3147`）之后、`draw_cursor()`（`:3172`）之前 → 幽灵压过窗口/Dock/面板、不压指针。
- 状态：`g_drag_arm/g_drag_active/g_drag_x/g_drag_y/g_drag_drop/g_drag_ent`（explorer64.cpp:318-323，单例）；桌面图标残影是另一份 `g_ghost_*`（desktopops64.cpp:1202-1218）。
- ring-3 缺口：ring3 surface 只能画进自己 frame（`wl64.cpp:958` 按 frame 求交裁剪）→ 内核无「屏幕级覆盖层」op、`gui64_dirty` 无 ABI 号。现成可用号 15/17/18/27/28 + 36；z 序 = **surface id 升序**（`wl64.h:60-63`）。

**#2 拖放落点**
- `exp_desktop_target` `:4109-4117`（`:4111 gui64_hit_window64`、`:4112-4113 gui64_dock_top64`、`:4114 gui64_taskbar_h`、`:4115 startmenu64_is_open64`）· `exp_drop_dir64` `:4138-4149` · `exp_drag_finish` `:4190-4361`（`:4257 fs64_rename_to64`、`:4333 desktopops64_add_file64`）· 跟踪 `:4397-4410`。
- 内核依赖：`gui64_hit_window64`（gui64.cpp:3977）· `gui64_dock_top64`（`:756`）· `gui64_taskbar_h`（`:752`）· `startmenu64_is_open64`（startmenu64.cpp:805）· `desktopops64_add_file64`（desktopops64.cpp:868）。
- 缺口：无「落点查询」ABI、无「放到桌面」ABI。
- ★ **语义缺口（本轮实测）**：`explorer64.cpp` 全文件 **0 处** `recycle_hit|recycle_add` 引用 → 拖到回收站图标上在 explorer 眼里是「桌面空白」→ 走 `desktopops64_add_file64` 把文件**搬到桌面**（不是进回收站）。回收站落点只在 `gui64.cpp:4409 / 4440`（桌面图标路径）接的 → 搬 ring-3 前必须裁决这条语义。

**#3 鼠标捕获**
- `exp_drag_begin` `:4157-4185`（**:4164** `gui64_capture_mouse64(g_win,"explorer-drag")`）· `exp_drag_finish` `:4192` 释放（幂等）· 滚动条 thumb `:3875-3888`（**`:3878`** 申请）· 事件钩子 `:4414-4431` · 关窗收场 `:4502-4507`。
- 内核：`gui64.cpp:3994-3995` 全局单捕获者 `g_mouse_cap`；`:3999-4020` 申请 / `:4022-4031` 释放；`:4045-4052` 按下旁路；`:4250-4261` motion/up 直投 + mouse-up 自动释放。
- ring-3 已有：ABI **12** `input_poll` 的 `EV64_FLAG_CAPTURE64/RELEASE64`（`input64.h:79-81`，进程级）；`20 wl_seat_get` 申请焦点，**有注册合成器时只给焦点不给捕获**（`wl64.cpp:1260-1262`）；`21 wl_display_dispatch` 指针离开自己 surface 时仍投但 `surf=0/inside=0/sx=sy=-1`（`wl64.cpp:1395-1404`）。
- 真正的洞：注册合成器后捕获**归 wm**；`wm.c:1407` 路由 = `wm_hit(slots,x,y)`（`wm.c:716-728`，只滤 `V64_WM_CONTENT`，取 id 最大）→ 指针出窗/移到别窗 = 事件投别的 pid 或 `[WM] route none` 丢弃 → **拖拽必断**。

**#4 桌面落点（deskfolder）**
- `exp_drag_finish` drop 支 `:4312-4344`；`exp_ensure_volume` `:1048-1060` / 调用点 `:4323`。
- 内核链：`desktopops64_add_file64`（desktopops64.cpp:868-935；**`:869 (void)letter;`、`:874 源卷 = fs64_current_vol64()`** → 跨窗口全局卷 = 串卷缺陷；**新接口必须把源卷改成入参**）→ `deskdir64_move_in64`（deskdir64.cpp:276）→ `desk_sync64` / `desktopops64_drop64`（`:910`）/ `links_save64`（`:913`）/ `gui64_invalidate`（`:933`）；返回 1 成功 / 0 失败（`[DESK64] file add reject reason=bad-path|move-failed|not-in-listing`）。
- 桌面命中/回收站命中：`desktopops64.cpp:1229-1239`；`desktopops64_recycle_add64`（`:1471`，只被 `gui64.cpp:4409/4440` 调）；`desktopops64_tick64` 靠 `vfs64_mut_gen64()`（vfs64.cpp:42-44，未上 ABI）。
- ABI 54 `op=3 desktop()` 现只给桌面项**总数**（`syscall64.cpp:3783-3793`，打点 `[RV64] desktop n=`）→ 名字/坐标/kind 全没有。

**#5 USB 热插拔推送**
- 内核源：`usb64.cpp:1639-1745 usb_hotplug_poll` → `:1626-1637 usb_hotplug_rescan` → **`:1636 explorer64_rescan64("usb-hotplug")`**。
- `explorer64_rescan64` `:899-926`（→ `exp_scan_drives` `:830-871`，`drive64_scan64()`；正在浏览的盘被拔 → 回此电脑 + 提示；否则 `exp_refresh_dir`）。
- 推送面现状：`ev64` 队列（ABI 12，`Ev64Event` 40 B）+ wl dispatch（ABI 21）**能投控制事件**：`wl64.cpp:1369-1374` 对 `e->type >= WL64_EV_CLOSE64(7)` **不做命中测试、不碰焦点**，原样 `surf=0/inside=0/sx=sy=-1` 交还；投任意 pid 的现成路 = `26 wl_seat_post`（`wl64.cpp:1650-1665`，仅注册 wm 可调，pid 取自 target surface）+ `ev64_push64`。**没有 USB/卷事件源**；`poll(7)` 只覆盖 fd 表（pipe/tty/sock），**全仓无 eventfd** → 不能挂内核对象。

### 1.3 号段 / 上限（下一批设计用；本轮一个都没动）

- int 0x80 `switch`（`syscall64.cpp:4543` 起；case 54=`:4827`、55=`:4836`、56=`:4844`）实占 **1..36、48..56** → **空号 37..47（11 个）**、≥57 空 → **下一个空闲号 = 37**。Linux `syscall` 表最大 **1038**（`:4423`）→ 私有下一个 = 1039。
- wl op 与 int 0x80 **同一号空间**：15..36 连续占满 → **下一个空闲 = 37**。事件 type：1..6 输入（`input64.h:69-76`）· 7=CLOSE · 8=RESIZE（`wl64.h:279-280`）→ **下一个空闲 type = 9**。
- 上限（**未扩，清单不变**）：`DRV64_MAX_ENTRIES=24`（drive64.h:55）· `VFS64_SLOT_MAX=4`（vfs64.h:216）· `VOL64_LIST_MAX64=32`（syscall64.h:427）· `FD64_DIR_CACHE=64`（fd64.cpp:81）· `FD64_DIRC_MAX=4`（:82）· `FD64_OPEN_MAX=64`（fd64.h:77）· `FD64_MAX=32`（fd64.h:71）· `FD64_PATH_MAX=64`（fd64.h:87）· `FD64_NAME_MAX=32`（:88）· `WL64_MAX_SURFACES64=12`（wl64.h:107）· `WL64_MAX_SLOTS64=6`（:108）· wl 映射窗 24 MiB（6×4 MiB，wl64.h:335-338）· `DOCK_EXT_MAX=12`（gui64.cpp:1908）· `DOCK_RUN_MAX=16`（gui64.cpp:1494）· `kBuiltinApps64` 12 行（app64.cpp:518-546）· `THEME64_SM_TILE_COLS×ROWS=2×5=10`（theme64.h:183-184）· `SESS64_APP_ID_MAX=10`（session64.h:36）· `APP_ID_*` 0..10 满号（gui64.h:31-41）· `MAX_WINS=16`（gui64.cpp:123）· `WM_MAX_SURF=12`（wm.c:65）· `DESKOPS_MAX_ITEMS=16`（desktopops64.h:65）· `DESKDIR_MAX=24`（deskdir64.h:34）· `DESKOPS_LINK_PATH_MAX=128`（desktopops64.h:68）。

---

## 2. 逐条裁决

### 2.1 #1 跨窗口残影 —— **不新开内核 ABI**（幽灵 = 第二张裸 surface）
- 方案：explorer 额外 `15 create(EXP_DRAG_GW × EXP_DRAG_GH)` + `28 set_decor(surf, 0)` + `17 damage` + `18 commit` + `27 move(x,y)`。z 序 = id 升序 → 后建的幽灵在上面；`set_decor(0)` 时 `wl64.cpp:1756-1763` 走 `dock64_ext_del64` 分支 → **裸面不登记 Dock 运行项**（已核）。
- **硬前提（必须与 #3 同批）**：`wm.c:716-728` 的 `wm_hit` 只过滤 `V64_WM_CONTENT`；`V64_WM_CONTENT` 由 `s->content` 决定（`wl64.cpp:1543`），**裸面也有**；且 wm 的槽表（`wm.c:1030-1058`）对 12 个槽全部 `wl_surface_export(i)`，裸面同样进 slots → **不改 wm_hit，幽灵会吃点击**。
- 代价：每个 explorer 实例占 1 个 `WL64_MAX_SURFACES64=12` 槽（**不扩**，多开受既有槽上限约束）。
- **不批**：新 wl op `wl_surface_overlay_damage`（登记为备选：若 wm 方案实测吃点击就退回它，另立批）。

### 2.2 #2 拖放落点 + #4 桌面落点 —— **同一块缺口：ABI 54 同号加 `op=4 lookup` + `op=5 drop_file`**
- 为什么同号 54：`54` 已经承载 `op=3 desktop()`（同号加 op 是既定范式，`RVIRT64_CHANNEL` 门控整号，`[RV64]` 打点前缀）。
- **反向对照开关必须是新宏**（只撤本批面）：`op=4/5(/6)` 用新 `#define EXPLORER_CROSS64_CHANNEL 1`（建议放 `kernel/desktopops64.h`，与 `GHOST64_DRAG` 同处）门控；`off` → `op>=4` 走 `syscall64_deny64(54, op)` + `-38`，**op 0..3 / ABI 55 / 56 / 12 / 21 一行不动**（`recycle_ev` / `recycle_virt_ev` 66 / `vol_switch_ev` / `explorer_prep_ev` 不受影响）。scratch 开关脚本 `cross_line.py on|off` 照 `expif_line.py` 写。
- **不扩表**：`DESKOPS_MAX_ITEMS=16` / `DESKDIR_MAX=24` / `DESKOPS_LINK_PATH_MAX=128` / `DRV64_MAX_ENTRIES=24` 一律不动（桌面项满 16 就放不下 → 如实 `-28`，不偷偷扩表）。
- **不采用**：① 让 ring-3 自己做命中测试（拿不到 z 序/Dock/任务栏/开始菜单几何）；② 新 `/proc` 文本节点；③ 扩任何表。
- 语义修正（一并裁决）：`op=5 drop_file` **源卷必须走参数**（现在 `desktopops64.cpp:869 (void)letter; :874 fs64_current_vol64()` 是跨窗口串卷缺陷）；同时 `lookup` 的 `kind=3`（回收站图标）为「拖到回收站 = 进回收站」留口，但动作 `op=6 to_recycle` **带条件 · 下一批**（见 §3.1）。

### 2.3 #3 鼠标捕获 —— **0 新内核 ABI；洞在 `/bin/wm`**
- 内核已有：`ABI 12` 进程级 CAPTURE/RELEASE（`input64.h:79-81`）、`26 wl_seat_post` 能投给任意 pid（`wl64.cpp:1650-1665`）、`21 dispatch` 放行 `surf=0` 事件（`wl64.cpp:1369-1374`）。**要「新内核 ABI」是把范围搞错了。**
- 裁决：在 `/bin/wm`（`user/wm/wm.c`）加「抓取者」状态 = `grab_pid / grab_surf / grab_btn`：左键 DOWN 落在 `wm_hit` 命中的客户端 surface → 记录；之后 MOVE / UP **无条件投给该 pid**（`se.surf=抓取者 surface`、`se.inside`/`se.sx/sy` 按实测算），UP 清；投递用既有 `wl_seat_post`。打点 `[WM] grab start|end surf=… pid=…`（限行）。源码开关 `#define WM_GRAB64 1`（off = 逐字节回到现状）。
- **不批**：新 wl op `wl_pointer_grab`（登记备选；会与 wm 命中路由形成两套规则，不推荐）。
- 与 #1 合并成「`/bin/wm` 小批」：抓取者 + `wm_hit` 排除裸面（`!(info.flags & V64_WM_DECOR)` 不当窗口命中）。

### 2.4 #5 USB 热插拔推送 —— **0 新 ABI 号：新 wl 控制事件类型 9**
- 裁决：`kernel/wl64.h` 事件类型段加 `WL64_EV_VOLUME64 = 9u`（`user/lib/wl.h` 同步 `V64_WL_EV_VOLUME`）；投递复用 `ev64_push64`，`wl_display_dispatch` 的 `type>=7` 分支**自动**给 `surf=0/inside=0/sx=sy=-1`、不做命中、不碰焦点（**0 行改 dispatch**）；现有 ring-3 应用对未知 type 一律 `continue`（`recycle.c:823-843` 已核，notepad/monitor/about/taskmgr 同口径）。
- 发送点：`usb64.cpp:1636` 那次 rescan 之后调新函数 `wl64_broadcast_volume64(int code, int letter)`（wl64.cpp 内实现；遍历 surface 表 ≤12、按 pid 去重、`proc64_evq_of64(pid)` + `ev64_push64`；没注册过 wl 的进程收不到，如实边界）。
- **降级备选（0 新接口，登记）**：ring-3 轮询 ABI 55 `op=2 list`（可浏览盘符字节）+ `op=0 current` 在 dispatch 循环里 diff → 只能看见**可浏览**卷；「不可浏览灰卡片」要靠低频 `op=3 info` 扫（每次最多 24 条、op=3 会刷实时容量，**不建议高频**）。
- **不批**：扩 `DRV64_MAX_ENTRIES 24`；改 `op=2 list` 语义（`VP55 list rc=2 letters=CD` 判据钉死）。

---

## 3. 完整接口面（下一批「explorer 跨窗口接口批」的规格；本批只写不做）

### 3.1 ABI 54（recycle_virt）同号加 op（helper 签名 3 参 → 4 参：`sc64_recycle_virt64(op,a2,a3,a4)`，`case 54` 传 `r->r10`，照 case 56 先例；op 0..3 忽略 a4 → **逐字节不变**）

**`op=4 lookup`** —— 落点查询（一次解掉 #2 的 (i)(ii) 与 #4 的「桌面上有什么/在哪」）
- 入参：`a2` = 打包坐标 `(uint64_t)(uint32_t)x | ((uint64_t)(uint32_t)y << 32)`（i32 有符号）；`a3` = `out_va`。
- 出参：**24 B 定长 LE**：`+0 u8 kind`（0=none/桌面空白 · 1=窗口 · 2=桌面图标 · 3=回收站图标 · 4=Dock · 5=任务栏 · 6=开始菜单）· `+1 u8 rsvd` · `+2 u16 rsvd` · `+4 i32 idx`（kind=2/3 = 桌面项下标；kind=1 = 内核窗口 id 或 0；其余 -1）· `+8 i32 x` · `+12 i32 y` · `+16 i32 w` · `+20 i32 h`（命中矩形；kind=0 全 0）。
- 语义 = 把 `exp_desktop_target`（explorer64.cpp:4109-4117）+ `desktopops64_hit64`（desktopops64.cpp:1229-1239）+ `is_recycle_hit64`（`:1236-1239`）合成一次只读查询；实现只转发既有函数，**0 行新策略**。
- errno：`0` / `-22 EINVAL`（坐标越界或 kind 组装失败）/ `-14 EFAULT`（`out_va` 未过 `user64_range_ok64`）/ `-38 ENOSYS`（通道关；安装介质内核弱符号为 0 → 同 op 0..3 的 deny+ENOSYS 口径）。
- 打点：`[RV64] lookup x=<n> y=<n> kind=<n> idx=<n>`，**≤96 行**（`g_rv64_log_lookup64`，照 32 批 `g_vol64_log_info64` / `VOL64_LOG_INFO_MAX64=96` 阈值限行）。

**`op=5 drop_file`** —— 「放到桌面」（转发 `desktopops64_add_file64` 的变体，**源卷 = 入参**）
- 入参：`a2` = `letter | (is_dir << 8)`（letter：`'A'..'Z'/'a'..'z'`，`0` = 当前卷）；`a3` = 打包坐标（同 op=4）；`a4` = `path_va`（绝对路径，NUL 结尾）。
- 语义：按入参源卷调 `deskdir64_move_in64` + `desktopops64_drop64(idx,sx,sy)` + `links_save64` + `gui64_invalidate`（= `desktopops64_add_file64` 去掉 `(void)letter` 与全局卷那两行；其余 `[DESK64] file add …` 打点原样）。
- 返回：`0` 成功 / `-2 ENOENT`（`reason=move-failed`：源不存在、只读、跨卷拒、任何 move 失败——**不假装细分**，细分理由看 `[DESK64] file add reject reason=…`）/ `-28 ENOSPC`（桌面项满 `DESKOPS_MAX_ITEMS=16` / `not-in-listing`）/ `-14 EFAULT`（path 或坐标指针非法）/ `-22 EINVAL`（path 非绝对 / letter 非法）/ `-38 ENOSYS`（通道关）。
- 打点：`[RV64] drop_file letter=<L> x=<n> y=<n> rc=<0|-> path=<p>` ≤96 行。

**`op=6 to_recycle`**（**带条件 · 下一批**，规格先登记）—— 「拖到回收站图标 = 进回收站」（补 explorer 现状缺失的语义，见 §1.2 #2）
- 入参：`a2` = letter，`a3` = `path_va`；转发 `trash64_put64(vol, path, nullptr, 0)`（`trash64.h` 已有；跨卷/只读由它自己如实返回）。
- 返回：`0` / `-2 ENOENT` / `-13 EACCES`（只读卷，= `FS64_EROFS` 映射）/ `-14` / `-22` / `-38`。打点 `[RV64] to_recycle letter=… path=… rc=…`。
- **带条件**：只在 explorer 真的把「回收站图标落点」做成判据时启用；不做就不批实现（不要把接口做出来放着）。

### 3.2 wl 事件类型 9 `WL64_EV_VOLUME64`（USB 热插拔推送）
- `kernel/wl64.h`：`static const uint32_t WL64_EV_VOLUME64 = 9u;`（`user/lib/wl.h` 同步 `V64_WL_EV_VOLUME = 9`）。
- 事件字段：`ev.type=9`；`ev.code` = `0=attach / 1=detach`（或 1/2，实现时定死一头）；`ev.x` = 盘符 ASCII（`'C'..`）；其余 0；`se.surf=0/inside=0/sx=sy=-1`（dispatch 自动）。
- 投递：`kernel/wl64.cpp` 新增 `void wl64_broadcast_volume64(int code, int letter)`：遍历 surface 表（`WL64_MAX_SURFACES64=12`），按 `s->pid` 去重，`proc64_evq_of64(pid)` + `ev64_push64`；队列满走既有「丢最旧」语义（`input64.h` / `input64.cpp:95`）。调用点 = `usb64.cpp:1636` rescan 之后（或 `usb_hotplug_rescan` 内），由新宏 `EXPLORER_CROSS64_CHANNEL` 一并门控（off：不广播、0 打点）。
- 打点：`[WL64] volpush type=9 code=<n> letter=<L> n=<pid 数>`（≤96 行）；`[USBST] storage <why> -> rescan …` 行照旧。
- 不改：`wl64_dispatch64` 的 `type>=7` 分支、`ev64` 队列结构、`WL64_MAX_SURFACES64`。

### 3.3 `/bin/wm` 小批（user-space，0 新内核 ABI）
- `wm_hit`（`wm.c:716-728`）：命中条件加 `s->info.flags & V64_WM_DECOR`（裸面不当窗口命中，**#1 的硬前提**）；`[WM] route` 打点照旧。
- 抓取者：`g_grab_pid/g_grab_surf/g_grab_btn`（DOWN 命中 → 记；MOVE/UP 无条件投该 pid，`se.inside/sx/sy` 实测；UP 清）；`[WM] grab start|end surf=… pid=…`。
- 开关：`#define WM_GRAB64 1`（off = 逐字节回现状；wm 是用户态二进制，与内核开关独立，同批验证）。
- 验收面：下一批的端到端用例（wm 是串口可观测的：`[WM] route` / 新 `[WM] grab`）。

### 3.4 幽灵 = 第二张裸 surface（复用 15/28/17/18/27；0 新号）
- 创建尺寸 = `EXP_DRAG_GW × EXP_DRAG_GH`（与 `exp_drag_ghost_rect` 同一组常量）；`set_decor(0)` → 裸面、不进 Dock；`move` 跟随指针右下偏移 `GUI64_DRAG_OFF_X/Y`；只在该 surface 里画半透明圆角底板 + 图标 + 名字（`explorer64_drag_paint64` 的绘制代码照抄进 `user/apps/explorer.c`）。
- 前提 = §3.3 的 `wm_hit` 排除裸面；若实测吃点击 → 退回 §2.1 登记的 `wl_surface_overlay_damage` 备选（另立批）。

### 3.5 复用 recycle 同款接线（机械步骤；照抄 vs explorer 特有）
| 接线件 | 处置 |
|---|---|
| 注册表 exec 行单变量开关（`kernel/app64.cpp:520` `builtin:mypc` → `/bin/explorer.elf`） | **照抄**（`scratch/` 新脚本 `explorer_line.py` 照 `rc_line.py`）；⚠ **必须同批改 `kernel/app64.cpp:1284` 的自检字面断言** `if (!ar_eq(kBuiltinApps64[1].exec, "builtin:mypc")) fail |= 4;` → 否则 `[APPREG64] selftest FAIL mask=4`（recycle 行没有这种断言，照抄会踩） |
| `app_mypc_open64()` 注册表分派 + 回落内置（`gui64.cpp:3473` 现在 = `explorer64_open64()`） | **照抄模板** `app_recycle_open64`（`gui64.cpp:3523-3533`）：`exec[0]=='/'` → 启动；否则回落内置窗口；mypc 要**带 argv** 版 `app_launch_exec_argv64`（`:3903-3968` → `appload_push:3852` → `proc64_start_elf64_argv64:3797`；argv 先例 `user/apps/notepad.c:718-730`） |
| ABI 54/55/56/50-52、wl 15..36、Linux 82/83/84/87、ABI 12/21/26 | **照抄（已齐，0 新 ABI）** |
| ABI 54 同号加 op 的四种范式（`#define` 开关 · deny+`-38` · 弱符号缺 → `-ENOSYS` · `[RV64]` 打点 · `panic64_watchdog_pause/unpause` 包裹） | **照抄**（`syscall64.cpp:3725-3802` = 现成样板；新增 `EXPLORER_CROSS64_CHANNEL` 只门控 `op>=4`） |
| `build64.sh` 编译块 | **不能照抄 64 KiB 小映像**（`build64.sh:1170-1213` 的 `recycle.c` 块带 `len(d) <= 65536` 断言）：explorer 走**大映像**先例 `build64/viewer.elf` 128,712 B（`user/viewer/build_viewer.sh` + `viewer64.ld`，加载器 `kernel/elf64.cpp:496-506` mode 1/2）；换 linker script + 去掉 64 KiB 断言，其余自检脚本照抄 |
| 装卷注入（`tools/fontdemo_pack_win.py:103-118` collect 列表 + `:115-117` 64 KiB 门 + `:155` `--recycle`；`build64.sh:2029` 传参） | **加一行 + 加一个参数**；大映像要给 64 KiB 门开例外 |
| 验收骨架（`tests/recycle_ev.py`：`--expect ring3\|builtin`、`:324-327`、`:337`、docstring `:56-85` 差异表、`tools/tcc_pack_win.py` VolumeEdit 夹具 `:160`） | **照抄骨架**，判据全改 explorer 自己的 |
| 会话恢复 / Dock 运行项 / taskmgr | **照抄现状**：`session64.cpp:28` mypc 的 reset=nullptr → ring-3 窗口不入 session（与 recycle 同）；ring-3 窗口经 `wl64.cpp:1757` → `dock64_ext_add64` → `dock_run_add64(DOCK_EXT_WIN_BASE+surf, APP_ID_NONE, …)`（`gui64.cpp:1929`，app=0，不与固定项合并）；taskmgr **已无逐窗列表**（`taskmgr64.cpp:23-33`：窗口只用于状态栏计数；ring-3 `user/apps/taskmgr.c` 只看 `/proc`）→ 搬后 `wins=` 少 1，**不动任何判据** |
| **explorer 特有（必须单列/同批改，不是照抄）** | ① 5 类跨窗口机制（本裁决书）② `gui64.cpp:4843-4846` 地址栏 I 形光标带（`point_in_text_zone64`）要删/迁 ③ `gui64.cpp:5617` 每秒 `explorer64_window64()` invalidate = 死代码要删 ④ `gui64.cpp:4596` `cfg64_set_win64("mypc",…)` 写侧无害（`cfg64_win_w64` 全仓 0 读者）⑤ 83 处 `[UI] explorer` + `[UI] exp layout` ×2 + `[EXPL] selftest` + `[APP] mypc` ×3 打点要由 ring-3 应用**逐字照原格式** printf（丢内核 `dbg64_line_begin64` 行锁；串口半行可被插行的先例见 §5）⑥ `gui64_tr` 184 处双语串 ring-3 无等价 → 自带字符串表 ⑦ `status_report.py` 10 个 cap 的 `kernel/explorer64.cpp` 扫描面（52 处引用）+ `:1549` 字面钩子 → 同批改「断言新分派 / 新源码面」，**不是删或放宽** ⑧ 5 类内核调用者（`copy_file64`/`fmt_bytes64`/`selftest64`/`rescan64`/`show_system64`）要留内核侧实现或另立替代 ⑨ 多开：每次启动 = 新进程新窗（`DECISION:123` 已裁接受多开），受 `WL64_MAX_SURFACES64=12` / `DOCK_EXT_MAX=12` 约束 |

---

## 4. 不批 / 登记（本轮一个都没动）

- **扩表一律不批**：`FD64_PATH_MAX 64→128`（+4 KB）· `FD64_DIR_CACHE 64` · `FD64_DIRC_MAX 4` · `WL64_MAX_SURFACES64 12` · wl 映射窗 24 MiB · `DRV64_MAX_ENTRIES 24` · `DESKOPS_MAX_ITEMS 16` · `DESKDIR_MAX 24` · `DOCK_EXT_MAX 12` / `DOCK_RUN_MAX 16` · `kBuiltinApps64` 12 行 · `THEME64_SM_TILE 10` · `SESS64_APP_ID_MAX 10` · `APP_ID_*` 枚举 · `FD64_NAME_MAX 32`。
- **登记备选（不批）**：`wl_pointer_grab`（#3 备选）· `wl_surface_overlay_damage`（#1 备选）· `op=6 to_recycle`（带条件）· `op>=7 remove_file`（登记；当前无判据）· USB 轮询降级路径（0 新接口）· ISO mtime 恒 0 修复（另立）。
- **不顺手做**：ISO mtime、`.vap` 启动（`app64_launch64` 无 ABI）、打开方式应用列表（`session64_app_*` 无 ABI）、回收站视图（已在 recycle.c 用户态重写）。

---

## 5. vol_switch_ev 35/36 红点定性（顺手；别默认 flake、别改判据）

- **红的是哪条**：on 路径 `ON_SEQ` 第 4 条 = 第 11 条判据 **`on：探针 VP55 list rc=2 letters=CD`**（`tests/vol_switch_ev.py:176-177`，正则 `VP55 list rc=2 letters=CD\b`）。
- **两次观测**：失败轮 `scratch\rc31_vol_on_3.log:20` `[FAIL] …（本段日志 pos=3280 之后找不到 /VP55 list rc=2 letters=CD\b/；seg=5596 B）`，同一份日志 `:19` 内核打点 `[VOL64] list n=2 cap=8 letters=C,D` **命中**、`:21` `VP55 recy rc=3` 命中、`:50` `checks=36 ok=35 failed=1`；该轮 `LoadPercentage=20`（`:2`）。复跑 `rc31_vol_on_3b.log:20` **命中**、`:51` `checks=36 ok=36`；该轮 `LoadPercentage=0`（带 `--keep`）。
- **期望值从未改过**：`git log --follow -- tests/vol_switch_ev.py` 只有 `29c437f3`（新建），之后 0 改动。
- **定性（有强证据、结构性的）**：这条探针行是全 ON_SEQ 里**唯一由多次 `printf`（= 多次 `write(1)`）拼出来的行**——`user/apps/volprobe.c:56-64` 共 4 次 printf（前缀 / 每字母一次 / `\n`），`user/lib/stdio.c:154-159` 每个 printf 返回前 flush → 4 次 write；内核 TTY 写串口走 `syscall64_serial_linewise64`（`kernel/syscall64.cpp:846-868`）**按 chunk 成行**（无 `\n` 的 chunk 单独成段、锁随 chunk 释放）→ 回 ring-3、IF=1、PIT 250 Hz（`fd64.cpp:1624` `PIT_HZ_64 250`）可抢占，别的任务整行插进来（`[TASK64] kheart` / `[UI] perf|rseg|clock` / `[WD64]` 实测每秒约 8-11 行）→ `C` 与 `D` 一旦被插行隔开，正则就不匹配。**其余 18 条 ON_SEQ 串全是单次 printf（整行原子）**，物理上不可能被插；同类前科明文写在 `kernel/debug64.h:67-77`（前导 `[` 被相邻行吞）。→ 红点位置与「唯一多 write 行」完全重合。
- **不是判据缺陷、不是像素/焦点/首帧类**（该判据只吃串口文本）；同镜像 on 轮 6 次完整跑 **1 红 5 绿**（`vol29_on` / `vol29_on_final2` / `chk31_vol30` / `rc31_vol_on_3` / `rc31_vol_on_3b` / `chk33_vol_switch_on`；另 1 次 boot panic 未到判据）。负载 20 vs 0 只是 1 样本对 1 样本 = **假设，不作结论**。
- **UNVERIFIED**：失败轮串口原字节（插了哪条行 / 是否丢字节）——失败轮没 `--keep`，`%TEMP%\vimtu64_vol55_on04g_6n` 已被 `tests/vol_switch_ev.py:815-818` 的 `shutil.rmtree` 删掉；`seg=5596 vs 5471 B`（+125 B）只当弱旁证。
- **下一批最小取证动作（不改判据、不改期望串）**：① `py -3 tests/vol_switch_ev.py --expect on --keep` 连跑 3 次，对保留 `%TEMP%\vimtu64_vol55_*\serial.log` 只读后处理（grep `VP55 list rc=` 看断行/插行；统计 `VP55` 行不匹配 `^VP55 .*\r?$` 的条数；基线 1/6，需 ≥6 次才有区分力）；② 想正面证实而不改判据：把 `volprobe.c:56-64` 的 4 次 printf 合成 1 次（先拼缓冲再 `printf("%s\n", buf)`）→ 整行 1 次 write，按机制就不该再红（**修复项，需批**，off 反向 32/32 不受影响）；③ 记录 `host_load_pct()` 与命中率相关性。
- 口径：**只登记为已定性（结构性）；判据一字未改**，`recycle_ev ring3` 首跑 122/123（P3-b 像素红 → `--keep` 123/123）同样只登记。

---

## 6. 本轮做了什么 / 没做什么

- 做：4 只只读子智能体（5 类机制实现 / 接线契约 + recycle 复用 / vol 红点定性 / 号段与原语）+ 组长复核关键行号（`explorer64.cpp` 4815 行与 83 处 `[UI] explorer`、`:4088/4109/4111/4115/4138/4164/4192/4257/4333/4364/4389/4521/4628`；`gui64.cpp:3171/3473/3994/4045/5617`、`gui64.cpp:3523-3533` 模板；`app64.cpp:520/536/1284`；`usb64.cpp:1636`；`desktopops64.cpp:869/874`；`wl64.h:107` 与事件 7/8；`wl64.cpp:1369-1374/1395-1404/1756-1763/1650-1665`；`wm.c:65/716-728/1407`；`input64.h:79-81`；`desktopops64.h:94/131`；`syscall64.cpp:4827-4847` 与 int 0x80 占用 1..36+48..56；`status_report.py:1549` 与 52 处/10 cap；tests 16 文件 171 处 / 14 文件 25 处）→ 本裁决书 + 更新 [HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md)。
- 没做：**0 行代码改动**（只有文档）· **0 次构建** · **0 次 QEMU（qemu=0）** · **未扩任何表** · 未改版本号 / 未打 tag / 未发 Release / 未动软件库仓库。
- 证据口径：本轮无新串口/像素日志（无 QEMU）；所有事实为源文件 **file:line** 引用 + 4 份只读子智能体报告。实现时以头文件布局为准（如 `op=4` 24 B 记录、事件 9 字段）。
