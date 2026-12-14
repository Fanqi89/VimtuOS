# 第二十七批证据：Ctrl+O 打开方式面板补上「记事本」（session64 表）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**（未 bump、未打 tag、未发 Release）。
> 交接单：[HANDOVER_v0142_ow_panel_notepad.md](HANDOVER_v0142_ow_panel_notepad.md)。
> 前序：[M3_SM_GRID_EXPAND_v0142.md](M3_SM_GRID_EXPAND_v0142.md)（第二十六批）。

---

## 1. 一句话

第二十五批发现、登记为"枢纽、下一批独立批次"的缺口（**Ctrl+O 面板里挑不到记事本**）本批修掉：
`session64` 的 `kApps[]` 补一条 `notepad`，两个容量宏分开、面板数组跟上。
面板清单 **19/19 PASS**（10 项、`idx=9 id=10 name=notepad`、与 `[SESS64] apps=10` 对账一致）；
Ctrl+O 全链路 **22/22 PASS**（**真从面板选中记事本** `app=10 appname=notepad` → `route spawn /bin/notepad.elf`）；
反向对照（只撤 `kApps` 那一条）**面板 17/19（P4/P5 红）+ 全链路 21/22（H1b 红、H2..H6 仍绿）**。

---

## 2. 先列影响面（改前现场核过的全部派生点）

| 位置 | 是什么 | 本批怎么处理 |
|---|---|---|
| `kernel/session64.h:30` `SESS64_APPS_MAX 9` | **一个宏被两种语义混用**：`session64.cpp:36` 的 `g_pending_close[]` 与 `:71` 初始化循环按**表项序号**用；`explorer64.cpp:2453` 又拿它当**应用 id 上界** | **拆成两个**：`SESS64_APPS_MAX`=10（数组上界=表项数上限）、新增 `SESS64_APP_ID_MAX`=10（id 上界） |
| `kernel/session64.cpp:21-31` `kApps[]`（9 条） | 面板清单的**唯一数据源** | 追加 `{ APP_ID_NOTEPAD, "notepad", nullptr, nullptr }`（共 10 条） |
| `kernel/explorer64.cpp:2406` **`EXP_OW_LIST_MAX 9`** | 面板数组 `g_ow_ids/g_ow_lab` 的大小，**同时**是遍历闸门 `g_ow_n < EXP_OW_LIST_MAX` | 9 → **10**。不跟改 ⇒ 第 10 项（记事本，id 最大排在最后）被**静默截断** |
| `kernel/explorer64.cpp:2453` 循环 `id <= SESS64_APPS_MAX` | 遍历的是**应用 id** | 改走 `SESS64_APP_ID_MAX`（语义对齐） |
| `tests/ctrl_o_text_ev.py` 的 `[已知缺口]` 打印 | 第二十五批特意**不设成判据**（不许把缺陷烤成绿） | 改成真判据 **H1b**（见 §5） |

**不受影响（现场核过，不用改）**：
* `session64_app_ok64 / app_name64` 走 `app_of()` 线性查表 → 自动包含新项；
* `session64_app_opened64 / closed64` 用的是 **kApps 下标**（`:149`、`:159`）⇒ 数组 10 够；
* `reset_one`（`:165` 判空）、`restore64`（`:280` 判空）⇒ `open/reset` 给 `nullptr` 安全；
* `g_ow_lab[i][28]` 装得下 `notepad`；
* 没有任何测试断言 `[SESS64] … apps=9`。

**✱ 两张表不混**：这里是 **session64 面板清单**（`kApps[]`），不是**开始菜单注册表**
（`kernel/app64.cpp` 的 16 条 / `/apps/*.lnk`）。本批**没动**注册表、没动固定格（仍 10 格）。

### 为什么 `open/reset` 都给 `nullptr`

记事本第二十一批已搬到 ring-3 `/bin/notepad.elf`，内核里**没有** `app_notepad_open64`
（gui64 那套 `app_*_open64` 是内置窗口的开启函数），而 `notepad64_open64(path)` 要路径参数、
签名也不匹配 `void(*)()`。所以这条表项就是**只登记**：
* `open = nullptr` ⇒ 会话恢复(PERSIST)时不会替它开窗（开记事本走卷/注册表那条路）；
* `reset = nullptr` ⇒ 没有内核侧状态可清。
它在面板里的作用就是"**列出来、能被选中**"；真正启动仍由 `exp_openwith_commit` 按**文件 kind** 走
`exp_route_spawn64("text", "/bin/notepad.elf", …)`（不看 app id）。

---

## 3. 改动（4 处代码，全部是常量/表项，无逻辑分支改动）

```
kernel/session64.h   SESS64_APPS_MAX 9 -> 10，新增 SESS64_APP_ID_MAX 10（+ 注释写清两种语义）
kernel/session64.cpp kApps[] 追加 { APP_ID_NOTEPAD, "notepad", nullptr, nullptr },
kernel/explorer64.cpp EXP_OW_LIST_MAX 9 -> 10
kernel/explorer64.cpp 面板遍历上界 SESS64_APPS_MAX -> SESS64_APP_ID_MAX
```

git diff 规模：`explorer64.cpp +11/−2`、`session64.cpp +9`、`session64.h +10/−1`。
`session64.cpp` 的 diff **逐行看只有一条表项 + 8 行注释**（`recycle` 行与表尾 `};` 都是 context）。

> 如实记录一处过程失误：这轮改 `session64.cpp` 时 `Edit` 的 `PUT` 把表劈开过一次
> （一度删掉了 `recycle` 行、并多出一个 `};`）。已按原样补回并用 `git diff` 逐行确认无损；
> 之后改用"只加一行 + 单独补 `};`"的两步法。教训写进交接单 §5。

---

## 4. 端到端取证（出厂镜像）

### 4.1 面板清单夹具 `tests/ow_panel_list_ev.py`（**新**，只读清单、不打开文件）**19/19 PASS**

```
[SESS64] policy=VOLATILE apps=10 keep=0 restore=(none)
[UI] explorer openwith name=notes.txt kind=text apps=10
[UI] explorer openwith app idx=0 id=1 name=calculator      … idx=8 id=9 name=recycle
[UI] explorer openwith app idx=9 id=10 name=notepad        ← 新
```

| 判据 | 实测 |
|---|---|
| P1 面板打开 | `apps=10`（≥1） |
| P2 清单行数 == apps | `lines=10` |
| P3 idx 连续无缺无重 | `[0..9]` |
| **P4 清单里有记事本** | **`idx=9 id=10 name=notepad`** |
| **P5 该项 id == 10** | 实测 `10` |
| P6 原有项没被顶掉 | `calculator/monitor/recycle` 都在，缺项 `[]` |
| P8 `[SESS64] apps=` 与面板 `apps=` 一致 | `10 == 10` |
| P7 | 无 `PANIC` / `TRIPLE FAULT` |

### 4.2 Ctrl+O 全链路 `tests/ctrl_o_text_ev.py` **22/22 PASS**（比上一批多 1 项 = H1b 成了判据）

| 判据 | 实测原文 |
|---|---|
| H1 | `[UI] explorer openwith name=notes.txt kind=text apps=10` |
| H1c | `lines=10` |
| **H1b 面板里能选到「记事本」** | **`idx=9 id=10 name=notepad`** |
| 驱动用的选中项 | `idx=9 id=10 name=notepad，来源 panel-label`（**真从面板选中它**） |
| **H3 appname == 选中项** | `[UI] explorer openwith run name=notes.txt app=10 appname=notepad rc=0 (ring3: /bin/notepad.elf)` |
| **H2 走同一条启动通道** | `[UI] explorer route spawn app=/bin/notepad.elf pid=26 arg=/Pictures/notes.txt` |
| H4 应用读到文件 | `[NPAD] open path=/Pictures/notes.txt bytes=19 ok=1 reason=none` |
| H5 窗口进 surface 表 | `[WL64] surface create id=1 w=620 h=420 pid=26 pos=330,190` |
| H6a / H6b 像素 | `new_dark_ink=689` / 窗内暗像素 `458` |
| H7 不借双击证据 | 按下 Ctrl+O 起无 `[UI] explorer route name=… route=text` |
| 全局 | 无 `PANIC` / `TRIPLE FAULT` |

---

## 5. 单变量反向对照（**只撤 `kApps` 那一条** + 重建）—— 干净复现

`ow_np_line.py remove` 只删表里那一行（容量宏**不动**：容量留大不产生副作用；
没有表项时 `session64_app_ok64(10)` 恒假 ⇒ 面板遍历到 id=10 被过滤掉）。

| 夹具 | 结果 | 红的是 |
|---|---|---|
| `ow_panel_list_ev` | **17/19** | **P4**（清单没有记事本）、**P5**（取不到 id）；P1/P2/P3/P6/P8 仍绿（`apps=9` 两侧一致） |
| `ctrl_o_text_ev` | **21/22** | **H1b**（面板挑不到记事本）；**H2..H6 全绿** |

⇒ 正是用户要求的现象：**"面板挑不到记事本、但仍按文件 kind 走通文本分支"**
（`route spawn /bin/notepad.elf pid=26` + `[NPAD] open bytes=19` + `new_dark_ink=676`），
且 H3 此时是 `app=1 appname=calculator`（退回默认第 0 项）——说明选的确实不是记事本。

**复原（`ow_np_line.py add` + 重建）后两份夹具回到 19/19 与 22/22。**

### ★ 顺手修掉夹具自己的一个 bug（不是产品问题）

反向镜像第一次跑 `ow_panel_list_ev` 时报 `夹具自身异常：list index out of range` ——
P4 的 detail 参数写成 `hit[0] and (…)`，`hit` 为空时**先**求值 `hit[0]` 就炸了。
改成 `(…) if hit else "（清单里没有记事本项）"`（`tests/ow_panel_list_ev.py:313`），复跑即得 §5 表里的干净红。
**判据强度没动**（P4/P5 该红还是红）。

### ★ H1b 从"打印"升级成判据（第二十五批特意没这么写）

第二十五批把这件事写成 `[已知缺口]` 一行打印、**不设 PASS 判据**（不许把缺陷烤成绿）。
本批缺陷已修，所以它变成真判据：**找不到 = 红**，且**不许**借 H2..H5 抵扣 ——
§5 第二行就是证明（H2..H6 全绿而整体 FAIL）。

---

## 6. 五套回归（最终出厂镜像，串行，每步后核 `qemu=0`）

| 套 | 结果 | 耗时 |
|---|---|---|
| `version64` | **8/8 PASS** | 见 scratch `reg27_version64.log` |
| `store_min` | **38/38 PASS** | 同上 |
| `appstore_icon` | **79/79 PASS** | 同上 |
| `appstore` | **50/50 PASS** | 同上 |
| `viewer64` | **137/137 PASS** | 同上 |
## 6. 五套回归（最终出厂镜像，串行）

| 套 | 结果 |
|---|---|
| `version64` | **8/8 PASS**（121 s） |
| `store_min` | **38/38 PASS**（306 s） |
| `appstore_icon` | **79/79 PASS**（388 s） |
| `appstore` | **50/50 PASS**（189 s） |
| `viewer64` | **137/137 PASS**（第 4 跑，421 s） |

`QEMU_LEFT=0`。出厂镜像复原复核两份夹具（**19/19** + **22/22**）。
`startmenu64_test` **单列不进汇总**（本轮未改它）。**M3 站点判据本轮未跑**（没动浏览器），如实留。

### ★ `viewer64` 本轮跑了 4 次，前 3 次红、红点各不相同 —— 判为**宿主负载导致的时序抖动**，不是本批回归

| 跑次 | 结果 | 红在哪 | 耗时 |
|---|---|---|---|
| 第 1（五套串行里） | 121/131 | `③ redblue.jpg / redblue.bmp / app.exe / setup.deb` 的 route+spawn+ESC（**explorer 路由类**） | 690 s |
| 第 2（`--keep` 复跑） | 132/137 | `① big.png` 的 **5 条像素判据**（`band=66 < 300`、`red=16 < 200`、`icon=0`、`red=0`、`blue=1972 < 3000`） | 464 s |
| 第 3 | 52/81 | 连 `[APP] mypc opened`、`[UI] explorer nav path=/` 都没起来（**驱动手势类**） | 595 s |
| 第 4 | **137/137 PASS** | — | **421 s（回到基线 401~419 s）** |

判据（都是实测，不是猜）：
* 本批改动只有 `session64.{h,cpp}`（面板清单表 + 两个容量宏）与 `explorer64.cpp` 的**打开方式面板**
  （`EXP_OW_LIST_MAX` 与遍历上界）；`viewer64_test` 走的是 explorer 的**双击路由**，不经过 openwith 面板；
* `build64/viewer.elf` = **128,712 B**，与第二十六批同值（本批没碰 viewer / 渲染 / 光栅化）；
* 前 3 跑的红点**分布在不同相位**（路由 / 像素 / 驱动手势），第 3 跑连与本批完全无关的
  `[APP] mypc opened` 都超时 ⇒ 典型的机器慢；
* 当时宿主 `LoadPercentage` 平均值 **67%**（`MsMpEng` Windows Defender 与 GPU 串流在吃 CPU），
  且我这边没有残留 QEMU/python（`qemu=0 python=0`）；
* 第 4 跑耗时回到基线并**137/137 全绿**，判据一个字没改。

⇒ **结论**：`viewer64 137/137` 本轮**复现到 1 次**（第 4 跑），前 3 次判为环境抖动；
不据此改任何判据、不改超时、不写进"产品退化"。**如实标注：本轮 viewer64 的稳定性不佳（1/4），留待下一批复核。**

另记一条：`appstore_icon` 那步在写汇总行时 `qemu=1`（测试自身 **79/79 PASS**，进程随后自行退出，
末尾 `QEMU_LEFT=0`）—— 如实留痕，未当成"每套后 qemu=0"的通过。

---

## 7. 镜像与产物（本批 3 次整构建，全部 `EXIT=0`）

| 项 | 值 |
|---|---|
| `build64/sysdisk.img` | **45,711,872 B** |
| `vimtu64-64.iso` | **100,681,728 B** |
| `build64/kernel64_os.bin` | **3,795,760 B**（出厂/复原这一次） |
| `build64/viewer.elf` | **128,712 B**（与第二十六批同值 —— 本批没碰 viewer） |

3 次整构建 = ① 补记事本（出厂）、② 反向对照（撤 kApps 一条）、③ 复原（补回）。

> ★ 一条**未能定因**的观测，如实记：第 ①、③ 两次整构建的**源逐行一致**
> （`git diff --stat` 相同：`explorer64.cpp +11/−2`、`session64.cpp +9`、`session64.h +10/−1`），
> 但第 ① 次 `kernel64_os.bin` = **3,795,744 B**、第 ③ 次 = **3,795,760 B**（差 16 B）。
> `build64.sh` 里没找到时间戳/随机量（只 grep 到一条与构建产物无关的 `date` 用于备份文件名）。
> **未定因、未据此下任何结论**；两次构建的镜像都各自过了实机夹具。
