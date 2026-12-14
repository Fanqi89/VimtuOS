# 第二十六批证据：开始菜单固定格扩容 2×4=8 → 2×5=10

> 版本真源 `build64.sh:106` = **`"0.14.1"`**（未 bump、未打 tag、未发 Release）。
> 交接单：[HANDOVER_v0142_sm_grid_expand.md](HANDOVER_v0142_sm_grid_expand.md)。
> 前序：[M3_RING3_CLOSE_v0142.md](M3_RING3_CLOSE_v0142.md)（第二十五批）。

---

## 1. 一句话

固定格从 **2 列 × 4 行 = 8 格** 扩到 **2 列 × 5 行 = 10 格**（面板高 420 → 482，向上长一行）。
端到端 **11/11 PASS**（`/bin/store` 与已搬的 `/bin/calc.elf` 同框）；单变量反向对照（只撤扩容重建）
**10/11**，红的正是"已搬卷程序被挤掉"那条；`startmenu64_test` **63/63**；五套回归全绿。

---

## 2. 先列影响面（改前现场核过的全部派生点）

| 位置 | 是不是派生点 | 本批怎么处理 |
|---|---|---|
| `kernel/theme64.h:181` `THEME64_SM_TILE_ROWS` | **格数唯一来源**（`COLS*ROWS`） | 4 → **5** |
| `kernel/theme64.h:168` `THEME64_SM_H` | 面板高。网格在面板内自上而下排，底边钉在 Dock 上方 11px ⇒ **多一行就得把面板加高一行** | 420 → **482**（+62 = 一格 `TILE_H`；网格底到"用户/电源行"的余量仍是原来那 64px） |
| `startmenu64.cpp:528` `sm_pinned_n64()` | 用 `COLS*ROWS` 乘积 | 自动跟随，无需改 |
| `startmenu64.cpp:687-692` `grid_x/grid_y/tile_x/tile_y` | 列宽 108 不变 ⇒ x 不变；行数变 ⇒ 网格原点随面板上移 62 | 自动跟随 |
| `startmenu64.cpp:768` tile 矩形上界 / `:1588` 画 / `:1688` hover / `:1734` 命中 / `:1885` item 判定 | 全部走 `sm_pinned_n64()` | 自动跟随 |
| `startmenu64.cpp:1175-1183` `[START64] grid cols= rows= n= tile=` / `:1190-1210` `[START64] tile` 循环 | 走常量与 `sm_pinned_n64()` | 自动跟随（实测打出 cols=2 rows=5 n=10 与 10 条 tile） |
| `startmenu64.cpp:2074` **自检 mask=32** | 把 cols/rows 与代码钉成同一把尺子 | **必须同步改**：`ROWS != 4` → `!= 5`（否则开机自检直接红） |
| `startmenu64.cpp:2005` 数字快捷键 `1..8` + `kDigitApp[8]` | **不跟随**（是固定 8 个内置窗口的兼容键位，不是"网格第 N 格"） | **不动**，加注释留痕（第 9/10 格没有数字键） |
| `tests/startmenu64_test.py` | 把 `cols=2 rows=4 n=8`、`8 条 tile`、`[START64] open … h=420`、`(gw,gh)==(400,420)` 写死 | 4 处按新基准重立（见 §5） |
| `tests/store_resize64_test.py` / `store_min64_test.py` | 按 `[START64] grid apps=…` 现读 exec 顺序、按 `tile idx` 现读坐标，**不写死格数** | 不受影响（实测 store_min 38/38） |
| `tests/shortcut64_test.py:106` | 只断言 `grid apps>=13` | 不受影响 |

**结论：真正要手改的只有 3 处**（`THEME64_SM_TILE_ROWS`、`THEME64_SM_H`、自检 mask=32），其余全是派生。

---

## 3. 端到端（出厂镜像，`tests/sm_grid_expand_ev.py --expect-cells 10`）**11/11 PASS**

```
[START64] init   screen=1280x800 menu=400x482 r_top=24 r_bottom=10 gap_dock=11 …
[START64] geom   x=440 y=231 w=400 h=482 bottom=713 dock_top=724 gap=11 center=1 screen=1280x800
[START64] grid   cols=2 rows=5 n=10 tile=108x62 x=608 y=341
[START64] grid   apps=16 cells=10 /bin/edit | /bin/netd | /bin/store | /bin/viewer | /bin/browser
                 | /bin/mp | builtin:term | builtin:mypc | builtin:settings | /bin/calc.elf
```

| 判据 | 实测 |
|---|---|
| 夹具数据 `/apps/store.lnk` 注入临时盘 | `inject_store_lnk()=True`（58 B） |
| G1 格数 | `cells=10` |
| G2 tile 条数 == min(apps,cells) 且 idx 连续 | 10 条，idx=[0..9] |
| G3 真卷应用在格内 | `/bin/edit=True`、`/bin/netd=True` |
| **G4 共存（本批主判据）** | 用户安装项 `['/bin/store']` + 已搬 ELF `['/bin/calc.elf']` **同框** |
| G5 格子几何自洽 | `x/y = grid + (i%cols)*TILE_W / (i/cols)*TILE_H`，10 格零偏差；`w=100=TILE_W-8`、`h=56=TILE_H-6` |
| G6 全在菜单内、不压 Dock | 违规：无（`bottom=713 < dock_top=724`） |
| G7 菜单真的上屏 | `new_dark_ink=2485`（门限 300，连拍 3 帧取最大） |
| G8 | 无 `PANIC` / `TRIPLE FAULT` |

### ★ 一处必须讲清楚的事实（否则"store 在不在格子里"会被误读）

**出厂 `build64/sysdisk.img` 里没有 `/apps/store.lnk`** —— 那条 .lnk 一直是
`store_min64_test` 的**夹具产物**（`store_resize64_test.write_store_lnk`：
`name=应用商店 / en=App Store / exec=/bin/store / icon=files`）。
所以本夹具把**同一份** .lnk 注入自己的**临时副本**（`inject_store_lnk()`，走构建期同一个卷编辑器
`tools/tcc_pack_win.py` 的 `VolumeEdit`，与 `fontdemo_pack_win.py` 装 `/bin/*.elf` 是同一个东西），
否则 G4 会因为"镜像里本来就没有它"而红 —— 那是夹具缺数据，不是产品缺功能。
仓库里的镜像与产品代码都没有被这个注入动过（先 `copyfile` 到 temp 再改）。

---

## 4. 单变量反向对照：只撤扩容（`sm_grid_line.py shrink` + 重建）**10/11**

| 判据 | 8 格镜像 |
|---|---|
| G1 格数 | **PASS**（`cells=8`，按 `--expect-cells 8` 判） |
| G2/G3/G5/G6/G7/G8 | **PASS** |
| **G4 共存** | **FAIL**：`用户安装项=['/bin/store']`、**已搬 ELF 命中=无** |

8 格实测：`[START64] grid apps=16 cells=8 /bin/edit | /bin/netd | /bin/store | /bin/viewer |
/bin/browser | /bin/mp | builtin:term | builtin:mypc` —— 对比 10 格那份，**掉出去的是第 9、10 位**：
`builtin:settings` 与 **`/bin/calc.elf`**（一个已搬的 ring-3 应用）。

⇒ **"扩容撤掉 ⇒ 已搬卷程序被挤进不了固定格"确实复现**，判据不是空转。

### ★ 但"挤掉用户装的 `/bin/store`"**没有**复现 —— 如实说明原因

用户预期是"第一档占满、用户装的程序被挤掉"。现状**不是**那样，原因在第二十三批：

* 第一档 = 真卷应用，判据是 `builtin && exec[0]=='/' && app64_reg_id64(i) < 0`
  （`kernel/startmenu64.cpp:560-561`）。当前只有 `/bin/edit`、`/bin/netd` **两条**。
* `/bin/store` 来自用户装的 `.lnk`（`builtin=0`）⇒ 落**第二档**，排序上是第 **3** 位。
* 所以 8 格（甚至只要 ≥3 格）里它**永远在**；要让它掉出去，得让 `第一档 + 第二档` 合计 ≥ 格数。

被挤掉的永远是**排在最后的那些**：8 格时是第 9/10 位（`builtin:settings` + `/bin/calc.elf`），
其中 `/bin/calc.elf` 正是"已搬到 ring-3 的应用"——**本批扩容要解决的就是这个**。
这条**不写成"复现了用户预期的现象"**，只写"复现了同类现象（后排应用被挤掉），被挤掉的具体是哪两条见上"。

---

## 5. `tests/startmenu64_test.py` 的 4 处「基准重立」（单列，不进五套汇总）

脚本与条数：**`tests/startmenu64_test.py`**（848 行），实跑 **63** 项；
**仓里没有 `statusmenu64_test.py`**（上一批已更正过这个口误）。

第 1 跑（10 格镜像、未重立前）：63 项 **5 红**。其中 2 条是把旧尺寸写死的过期断言，3 条是
"点电源按钮没点中"的老 flake 链（电源二级菜单 → 两级 ESC）。重立 2 条后 `--keep` 第 2 跑：
**63 PASS / 0 FAIL**（flake 未复现，判据一字未改）。

### ① 固定网格三数（`[START64] grid cols= rows= n=`）

* 旧断言：`cols=2 rows=4 n=8` + `8 条 tile`。
* 为何失效：固定格就是 `COLS*ROWS`，本批改成 2×5 ⇒ `rows=4 / n=8` 不可能再出现。
* 新基准（**强度不减**）：`cols=2 rows=5 n=10`，且 tile 条数 `>=10` **并额外要求
  `cols*rows == n`**（这条是新增的自洽约束，比原来只钉死 N 更硬）。

### ② Win 键打开的新菜单几何（`[START64] open why=win-key … w= h=`）

* 旧断言：`w=400 h=420` 且水平居中。
* 为何失效：这一行打的是 Token 真值（`THEME64_SM_W/H`），扩容后面板高是 **482**（网格多一行）。
* 新基准：`w=400 h=482` 且中心 ±1 且 `x>4`（仍然排除旧菜单那条 240 宽左侧条）。

### ③ 面板尺寸 = Token 值（`[START64] geom … w= h=`）

* 旧断言：`(gw,gh) == (400,420)`。
* 为何失效：同上，`THEME64_SM_H` 变成 482。
* 新基准：`(400,482)`，两个数仍然都钉死。

### ④ 文档字符串里的条目说明（非判据）

第 9 行的 `grid cols=2 rows=4 n=8 + 8 条 tile` 改成新值，并注明扩容批次。

---

## 6. 五套回归（最终出厂镜像，串行，每步后核 `qemu=0`）

| 套 | 结果 | 耗时 |
|---|---|---|
| `version64` | **8/8 PASS** | 110 s |
| `store_min` | **38/38 PASS** | 244 s |
| `appstore_icon` | **79/79 PASS** | 332 s |
| `appstore` | **50/50 PASS** | 152 s |
| `viewer64` | **137/137 PASS** | 403 s |

`QEMU_LEFT=0`。另：出厂镜像复原复核 `sm_grid_expand_ev --expect-cells 10` **11/11 PASS**。
**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 7. 镜像与产物（本批 3 次整构建，全部 `EXIT=0`）

| 项 | 值 |
|---|---|
| `build64/sysdisk.img` | **45,711,872 B** |
| `vimtu64-64.iso` | **100,681,728 B** |
| `build64/kernel64_os.bin` | **3,795,712 B**（本批只改 theme64.h / startmenu64.cpp，都在内核里） |

3 次整构建 = ① 扩容（10 格）、② 反向对照（撤扩容回 8 格）、③ 复原（扩回 10 格）。
