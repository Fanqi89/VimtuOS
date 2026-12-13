# 第二十五批证据：ring-3 应用「关窗真退出」五个全修 + Ctrl+O 文本分支独立取证

> 版本真源 `build64.sh:106` = **`"0.14.1"`**（未 bump、未打 tag、未发 Release）。
> 交接单：[HANDOVER_v0142_ring3_close.md](HANDOVER_v0142_ring3_close.md)。
> 前序：[M3_EXPLORER_TEXT_ARGV_v0142.md](M3_EXPLORER_TEXT_ARGV_v0142.md)（第二十四批：argv 落地 + notepad 的 CLOSE 已修）。

---

## 1. 一句话

第二十四批只修了 `notepad` 的 CLOSE 判定；本批把**其余 5 个已搬应用**（calc / mines / taskmgr /
monitor / about）全部修掉，一次实机跑出 **57/57 PASS**（5 应用 × 6 条判据 + 进场 5 条 + 全局 1 条）；
`Ctrl+O`（用其它程序打开）的文本分支补上**独立**端到端 **21/21 PASS**（不借双击入口的证据）；
反向对照把 `monitor` 撤修复后**复现了残留循环**（10/13，红的就是 A/B/C 三条）。

---

## 2. 缺陷与修法（与 notepad 同一处）

**内核契约**：`kernel/wl64.cpp:1369`（v0.14.1「B6」）把 CLOSE/RESIZE 归为**控制类事件**，
投给客户端时 `se.surf` **恒为 0**（只有 `x/y` 是几何量：CLOSE = 窗口位置），`:1807` 只填 `ev.type/x.y`。

**应用侧旧写法**（5 个文件各一处）：
```c
if (e->ev.type == V64_WL_EV_CLOSE && e->surf == (uint32_t)g_surf) {   // 永远不成立（0 != 1）
```

**修法**（只改这一个条件 + 加契约注释，**一个 `if`、不碰内核**）：
```c
if (e->ev.type == V64_WL_EV_CLOSE) {
```

| 文件 | 改后行 |
|---|---|
| `user/apps/calc.c` | 276 |
| `user/apps/mines.c` | 408 |
| `user/apps/taskmgr.c` | 473 |
| `user/apps/monitor.c` | 504 |
| `user/apps/about.c` | 364 |

5 个文件各 `+7 −1`（6 行注释 + 1 行条件），无其它改动；`V64_WL_EV_CLOSE && e->surf` 全仓残留 **0**。

---

## 3. 五应用关窗端到端（`tests/ring3_close_ev.py`）**57/57 PASS**

驱动：开始菜单（`meta_l` → 逐键搜索 → 回车）拉起每个应用 → 解析 `[WL64] surface create` 的
`id/w/pos` → 点标题栏关闭格 `(x + w - 16, y + 12)`。每个应用 6 条判据：

| 判据 | 含义 | 实测（以 about 为例） |
|---|---|---|
| 进场 | 搜索词命中 | `[START64] search q=about hits=1` |
| 进场 | 注册表 exec 对 | `[START64] launch app=8 via=search-enter name=About VimtuOS exec=/bin/about.elf` |
| 进场 | 应用起来了 | `[ABOUT] ver=1 pid=30` |
| 进场 | 窗口进 surface 表且 pid 一致 | `[WL64] surface create id=5 w=400 h=260 shm=0 pid=30 … pos=792,486` |
| **A** | 应用侧退出分支 | `[ABOUT] exit reason=close` |
| **B** | **进程真退出** | `[PROC64] exit pid=30 code=0` |
| **C** | 槽位回收 | `[PROC64] reap pid=30` |
| **D** | 合成器摘窗 | `[WL64] ctl id=5 pid=30 action=close by=owner notify=1 destroyed=1` |
| **E** | Dock 摘掉 | `[DOCK64] ext-del surf=5` |
| **F** | 反证：没有走"跑到循环上限"那条 | 无 `[ABOUT] exit reason=loop` |

5 个应用实测汇总（`clicks=1` = **一次点击就关掉**）：

| 应用 | pid | surface | w | pos | A/B/C/D/E |
|---|---|---|---|---|---|
| 计算器 | 26 | 1 | 300 | 490,190 | 全中 |
| 扫雷 | 27 | 2 | 300 | 588,228 | 全中 |
| 任务管理器 | 28 | 3 | 640 | 448,266 | 全中 |
| 系统监视器 | 29 | 4 | 420 | 688,368 | 全中 |
| 关于 | 30 | 5 | 400 | 792,486 | 全中 |

全程无 `PANIC` / `TRIPLE FAULT`。

---

## 4. 单变量反向对照（代表 = `monitor`，`close_line.py monitor buggy` + 重建）

只把 `user/apps/monitor.c:504` 改回旧写法，重建后跑 `--app monitor`：**10/13**，
红的三条正是 **A / B / C**：

| 判据 | 结果 | 原文 |
|---|---|---|
| A 应用侧退出 | **FAIL** | 等了 3 次（`clicks=3`）都没有 `[MON] exit reason=close` |
| B 进程真退出 | **FAIL** | 无 `[PROC64] exit pid=26` |
| C 槽位回收 | **FAIL** | 无 `[PROC64] reap pid=26` |
| D 合成器摘窗 | PASS | `[WL64] ctl id=1 pid=26 action=close by=owner notify=1 destroyed=1` |
| E Dock 摘掉 | PASS | `[DOCK64] ext-del surf=1` |
| F 反证 | PASS | 无 `[MON] exit reason=loop` |

⇒ **窗口被摘掉、进程留在 dispatch 循环里**（窗口与进程双泄漏）**确实复现**，
所以第 3 节那 57 项绿不是"判据太松"。复原（`close_line.py monitor fixed` + 重建）后本批收尾镜像
就是修好的那一版。

**其余 4 个应用没有各自做反向对照** —— 它们与本代表是**同一处、同一行、同一修法**，
只在同一份镜像上跑了正向（§3）。按用户口径：**这 4 个的"撤修复会红"标 UNVERIFIED**，不假装验过。

---

## 5. Ctrl+O 文本分支独立端到端（`tests/ctrl_o_text_ev.py`）**21/21 PASS**

上一批把 `exp_openwith_commit` 的文本分支改成走 ring-3，但**没有**独立取证（标 UNVERIFIED）。本批补上。
驱动：资源管理器进 `/Pictures` → **只点选** `notes.txt`（不回车）→ `ctrl-o` → 等面板 → 按 `down`
到默认第 0 项 → `ret`。

| 判据 | 实测原文 |
|---|---|
| H1 面板打开（文本 kind，N>0） | `[UI] explorer openwith name=notes.txt kind=text apps=9` |
| H1c 列表行数 == apps | `lines=9` |
| **H2 走同一条启动通道** | `[UI] explorer route spawn app=/bin/notepad.elf pid=26 arg=/Pictures/notes.txt` |
| H3 openwith 侧打点 | `[UI] explorer openwith run name=notes.txt app=1 appname=calculator rc=0 (ring3: /bin/notepad.elf)` |
| H4 应用读到文件 | `[NPAD] open path=/Pictures/notes.txt bytes=19 ok=1 reason=none` |
| H5 窗口进 surface 表 | `[WL64] surface create id=1 w=620 h=420 shm=0 pid=26 … pos=330,190` |
| H6a 整屏新增暗像素 | `new_dark_ink=679`（门限 300，连拍 3 帧取最大） |
| H6b 窗内文本区暗像素 | `458`（门限 60，x∈[340,630] y∈[221,265]） |
| **H7 不借双击的证据** | 从按下 Ctrl+O 起**没有**出现 `[UI] explorer route name=notes.txt ext=txt route=text` |
| H7b 点选那一下没触发双击 | 无 `[UI] explorer dbl src=`、无 `route name=notes.txt` |
| 全局 | 无 `PANIC` / `TRIPLE FAULT` |

`[NPAD] ver=1 pid=26 cap=262144 adv=8 lh=20 cpl=75 rows=2`、`frames=1`。

### ★ 顺带查出一个**新缺口**（本批不修，登记）

`[UI] explorer openwith` 面板的清单来自 `kernel/session64.cpp` 的 `kApps[]`（9 条：
calculator / minesweeper / terminal / taskmgr / settings / monitor / mypc / about / recycle），
而 `SESS64_APPS_MAX = 9`（`kernel/session64.h:30`）< `APP_ID_NOTEPAD = 10`（`kernel/gui64.h:41`）
⇒ **面板里根本不会出现「记事本」**。

* 不影响功能：`exp_openwith_commit` 的文本分支**按文件 kind 走、不看 app id**
  （`kernel/explorer64.cpp:2554-2575`），所以选任何一项都会真的拉起 `/bin/notepad.elf`（H2..H5 已证）。
* 但用户确实挑不到记事本 ⇒ 这是缺口。**属枢纽（session64 表），本批按用户口径"不顺手扩"**，
  夹具里也**没有**把它设成 PASS 判据（不许把缺陷烤成绿），只打印
  `[已知缺口] Ctrl+O 面板 apps=9 里没有「记事本」…` 并写进交接单 §2。
---

## 6. `tests/startmenu64_test.py` 的 2 条基准重立（**单列，不进五套汇总**）

**先报清脚本与条数**（上一批我的口误在这里更正）：

| 脚本 | 存在？ | 条数 |
|---|---|---|
| `tests/startmenu64_test.py` | 是（735 行） | 实跑 **63** 项（`check(` 出现 65 次，2 处在条件分支/辅助函数里不执行） |
| `tests/statusmenu64_test.py` | **不存在**（仓里只有上面那一个 menu 夹具） | — |

重立后实跑：**63 项全绿**（`== 共 63 项判据，全部通过 ==`；`qemu=0`）。
上一批的"电源按钮点击 flake"本轮**没有复现**（两级 ESC 与电源菜单都绿），判据一字未改，留痕保留。

### ① 计算器启动链路（原来断言 `[APP] calc opened`）

* 旧断言为何失效：`[APP] calc opened` 的唯一出处是内核内置计算器 `kernel/calc64.cpp:624`；
  第十七批把 `kernel/app64.cpp:531` 的 `APP_ID_CALC` exec 从 `builtin:calc` 改成 `/bin/calc.elf` 之后，
  开始菜单/回车走的是 registry → appload → proc64 → **ring-3 ELF**，内核内置窗口根本不会被创建。
* 新基准（**三段都要绿 + pid 必须一致**，时间窗仍是 `since=before` 不放宽）：
  `[START64] launch app=1 via=search-enter name=Calculator exec=/bin/calc.elf`
  → `[APPREG64] appload exec=/bin/calc.elf pid=<n> kind=elf rc=0`
  → `[CALC] ver=1 pid=<n>`（同 pid）。
* 实测：**PASS**。

### ② 顶部大圆角 24 的像素判据（原来要 `dist(corner, body) <= 15`）

* 旧断言为何失效：**判定方向写反了**。原意是"圆角切掉那一小块与面板主体几乎同色，所以用差很小反证切掉了"；
  实测 `corner=(174,182,227) body=(233,237,242) diff=129` —— corner 是偏蓝的阴影/壁纸，
  `diff=129` 恰恰说明这一带**确实被切掉了**，旧断言却判成失败。
* 新基准（同一条采样点 `gx+4, gy+4`，两条**同时**要求，比旧写法更难误绿）：
  `dist(corner, body) > 60` **且** `sum(corner) < sum(body)`；
  同一段里 `[START64] shape mixed_corners=1 r_top=24 r_bottom=10` 的渲染路径判据不动。
* 实测：**PASS**。

两处的注释里都写清了「旧断言为何失效 + 新基准 + 依据（实测数字与代码行号）」，
**没有**默默改期望值、**没有**判成产品退化、**没有**写进五套汇总。

---

## 7. 五套回归（最终镜像，串行，每步后核 `qemu=0`）

| 套 | 结果 | 耗时 |
|---|---|---|
| `version64` | **8/8 PASS** | 111 s |
| `store_min` | **38/38 PASS** | 242 s |
| `appstore_icon` | **79/79 PASS** | 330 s |
| `appstore` | **50/50 PASS** | 149 s |
| `viewer64` | **137/137 PASS** | 401 s |

`QEMU_LEFT=0`。另：`ring3_close_ev --app monitor` 复原复核 **13/13 PASS**（`clicks=1`）。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 8. 镜像与产物（本批 3 次整构建，全部 `EXIT=0`）

| 项 | 值 |
|---|---|
| `build64/calc.elf` | 16,496 B |
| `build64/mines.elf` | 31,072 B |
| `build64/taskmgr.elf` | 23,424 B |
| `build64/monitor.elf` | 23,376 B |
| `build64/about.elf` | 14,808 B |
| `build64/notepad.elf` | 32,024 B（本批未动，第二十四批的值） |
| `build64/sysdisk.img` | **45,711,872 B** |
| `vimtu64-64.iso` | **100,681,728 B** |
| `build64/kernel64_os.bin` | **3,795,728 B**（本批没改内核，与第二十四批同值） |

3 次整构建 = ① 5 处修复 + 2 条基准重立 + 2 个新夹具、② 反向对照（monitor 撤修复）、③ 复原（monitor 改回）。
