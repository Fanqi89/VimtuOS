# HANDOVER_v0142_css_ok2_and_late —— 判据①/③ 双绿；本轮只动测试夹具

> **口径**：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 前序：[HANDOVER_v0142_css_nodedata_clear.md](HANDOVER_v0142_css_nodedata_clear.md)（**本篇推翻它 §5.2 的结论**）、
> [HANDOVER_v0142_timer_suspect_excluded.md](HANDOVER_v0142_timer_suspect_excluded.md)。

---

## §1 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`eee9a366`**（= 远端 `main`，unpushed 0） |
| 版本串 | `build64.sh:106` = **`0.14.1`**（未 bump） |
| tag / Release | **未打 tag、未发 Release**；已发布附件一字未动 |
| `qemu-system-x86_64` | **0** |
| 镜像 | **可用**（`sysdisk.img` 与上一轮**逐字节相同**） |
| 本轮改动范围 | 代码层**只改 `tests/js_m1_test.py`**；另加本交接单 + `HANDOVER.md` 索引行 |
| 产品/三方源码 | **零改动**（`third_party/`、`user/`、`kernel/` 都没动）⇒ **没有重建镜像**，`browser.elf` 未被触碰 |
| 工作区遗留 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，按纪律不提交） |

---

## §2 被推翻的旧结论（逐条留痕，压缩后别重走弯路）

### 2.1 `.ok2` **一直是生效的** —— 上一轮判它"不上色"是**判据测错了帧**

- 旧结论（`HANDOVER_v0142_css_nodedata_clear.md` §5.2）：`.ok2{background:#00cc00}` 对零 JS 静态
  `class="sw ok2"` 都不生效，所以 M1-2 的前提不成立。
- **现在的事实**（绘制器自己打的点，精确、不受合成影响）：

```
/m1css  （规则在）  : n=3 9,78..103,124  c=DDDDDD    ← class="sw"
                      n=4 9,134..103,180 c=0000FF    ← class="sw ok1"
                      n=5 9,190..103,236 c=00CC00    ← class="sw ok2"   ★ 就是 #00CC00
/m1css0 （.ok* 规则删掉，反向对照）: 三块全 DDDDDD
```

- 那一轮为什么判成 0：`[BROWSER] page rect x0=-1 y0=-1`（没先把指针移进窗口 ⇒ page rect 没算出来），
  而且**截图早于首绘**（`[BROWSER] load stage=firstpaint ms=6712`）。同一份日志里
  `[BROWSER] paint frame=7 ink=2.8%` 早就说明画布里有块。
- **别再怎么做**：不要用固定 `sleep` 之后截图；不要用 `page_rect()`（它从调用时刻往后找，
  合法行常常在调用之前就打过了）。用本轮加的两个工具：`wait_painted()`、`last_page_rect()`。

### 2.2 定时器 `(cb,p)` 去重误删续跑 —— **已排除**

- 旧结论（`HANDOVER_v0141_timer_callback_conflict.md` §2）：第二趟 `dom_to_box` 的续跑定时器
  被前端 `timer_remove()` 按 `(cb,p)` 同键摘掉，于是停在"每批 ≤10 个节点"。
- 现在的事实：`run=1`/`run=2` 的 `ctx` 地址**不同**、第二趟起跑那次 `[SCHED] add … hit=0`、
  整份日志里 `convert_xml_to_box` 的 `dedup` 命中数 **0**、第二趟连 `yield` 都没走到；
  环形退役开与不开**表现一模一样**。⇒ 调度器**一行没改**（只加了 `sched=1` 的门控记账），
  环形退役**默认关闭**。
- **别再怎么做**：不要动 `vimtu_misc_schedule` 的去重键、不要给调度器加代次。

### 2.3 真阻断是 **libcss 不许同一份 DOM 二次选样式** —— 已靠清 node data 解决

- 证据：第二趟一进第一个元素就 `Assertion failed: old_node_data == NULL`
  （`content/handlers/css/select.c: set_libcss_node_data: 1747`）→ `sig=6` → `#GP` → `sig=11 code=139`。
  这才是 v1/v2/v3 三轮"进了函数、有 `step`、没有 `done`"的共同原因。
- 解法（已落地、已验）：第二趟 `dom_to_box()` 之前调 `nscss_clear_libcss_node_data(html)`
  （`select.c` hunk 9 / `select.h` hunk 10 / `html.c` hunk 8c，`?clear=0` 是反向对照开关）。
  实测：`clear=0` → 断言仍在、无 `[BOX] done run=2`；`clear=1` → **`[BOX] done run=2 ok=1`**
  + `[HTML] box2 done ok=1` + `box2 reformat via=bw`、断言计数 **0**、进程存活。
- 三个 libdom 事实（已写进代码注释，别再踩）：`dom_node_set_user_data(…, NULL, …)` 在"已有旧项"时
  **不派发 handler**（只摘链、把旧 data 交回，必须自己交给 `css_libcss_node_data_handler(CSS_NODE_DELETED)` 释放）；
  key 不存在时传 `NULL` 会**插一个空壳**（先 `get` 再 `set`）；`libdom_treewalk` 只覆盖 root 之下（根单独清）。
- **别再怎么做**：不要重造"影子 content v3"（v3 从未入库，全对象扫描确认不可恢复）；不要改 `content_set_ready` 次序。

### 2.4 串口里的 `code=139` 是**内核启动自检**，不是浏览器崩

- `sig64: child bad-pointer (expect SIGSEGV/139)` → `sigdemo` 故意用坏指针验证 SIGSEGV。
- 判定要看 `Assertion failed: old_node_data` 与 `[BOX] done run=2`，**不要**数 `code=139`。

### 2.5 判据③（重建 → 重排 → 重绘）**已在 `/m1late` 上像素级绿**

- 先修掉判据错位：`/m1a` 的 `setTimeout(300ms)` 实测**早于**第一趟盒树转换。以 `[UI] perf sec=` 为刻度：
  `timer_add sec=35`、`[BOX] start run=1 sec=37`、`[BOX] done run=1 sec=38`
  ⇒ 变更一开始就在第一棵树里，重建对它必然是空操作。
- 新页 `/m1late`：**4000 ms** 才改 DOM（改成写内联 `style`），配 `?box2=once&box2ms=5000`。
- 实测 **2/2 PASS**：

```
[seq] done_run1 → late_mut → box2_start → done_run2 → reformat       ← 逐条比对日志出现次序
PASS M1-LATE-A 时序：DOM 变更晚于第一趟转换，且重建在其后
PASS M1-LATE-B 重建后 L2 那块真的变成 00CC00（像素） [L2=(0,204,0) 整屏00CC00=1081 门限=400]
反向对照（同页不带 box2）：L2=(221,221,221)、整屏绿 0 → PASS
```

- 证据链：首帧 `[PLOT]` 里 L1/L2 都是 `DDDDDD` → `[BOX] done run=2 ok=1` / `box2 reformat via=bw`
  → `[WL64] blit/composite` 继续出帧 → 最终帧像素 `L2=(0,204,0)`、整屏 1081 px。
- **别再做**：`[PLOT]` 打点有闸门（`vimtu_plot.c:62` `g_plot_log_this_frame = g_plot_arm`，只记 armed 帧），
  **重建之后不会再有 `[PLOT]` 行** —— 别把"没有新 PLOT 行"当成没重绘。

### 2.6 本轮按单**没动**的两个真缺陷（下一轮的手术部位）

**D1 `classList.add` 之后 libcss 侧类名不刷新**
`/m1a` 的绘制器点（三块 100×50，doc top 10/70/130）：

```
n=3 9,78..103,124  DDDDDD   ← #s1 class="sw" + classList.add('ok1')   ✗ 该红
n=4 9,134..103,180 DDDDDD   ← #s2 class="sw" + 定时器里 add('ok2')     ✗ 该绿
n=8 9,190..103,236 FF0000   ← document.write 的 div class="sw ok3"     ← 静态类**匹配上了**
```

⇒ 静态写在 HTML 上的类能匹配（`/m1css` 三块也对），**`classList.add` 加上去的类匹配不上**。
与 libdom `_dom_element_get_classes`（`libdom/src/core/element.c:92-148`，只在属性链表节点创建时建一次）
的"一次成型"假设吻合，**待下一轮实机证实**。

**D2 填充色 R/B 通道互换**

| 元素 | CSS 声明 | 实测 `[PLOT] c=` |
|---|---|---|
| `sw ok1` | `#ff0000` | **`0000FF`** |
| `sw ok5` | `#ff8000` | **`0080FF`** |
| `sw ok2` | `#00cc00` | `00CC00`（G 对称，看不出互换） |

⇒ **`M1-1 = 1081` 这个数字的身份要说清**：那块红是 `document.write` 的 `.ok3`（`#0000ff`）被互换后的红，
`#s1` 自己一直是灰的。同理 `M1-3`（`document.write`）判 0 也可能只是**因为我们按 `#0000ff` 去数、而它被画成了红**。

---

## §3 下一轮唯一入口（按序，没绿不往下走）

1. **先修 D2（填充色 R/B 互换）**
   - 判据现成：`py -3 tests/js_m1_test.py --case css` → `sw ok1` 那块必须画成 **`FF0000`**（现在是 `0000FF`）；
     `sw ok5` 必须 `FF8000`（现在 `0080FF`）。
   - **★ 基准色校正（重要）**：D2 修好之后，`.ok3` 的蓝会**正常画成蓝**，`/m1a` 里那块"1081 px 红"会
     **消失或变色**。也就是说 `M1-1 = 1081` 这个历史基线**不再是正确基准**，
     要么改成按 `.ok3` 的蓝去数、要么等 D1 修好后再立新基线。
     **这属于判据基准要跟着改，不要判成产品退化。**
2. **再修 D1（`classList.add` 不刷新类名缓存）**
   - 判据现成：`py -3 tests/js_m1_test.py --case m1a` → `#s1` 那块（doc top:10）必须变成 **红**（现在灰）。
3. **然后才重测 M1-1 / M1-2 / M1-3**（M1-4 是 `querySelectorAll` 空桩，另有其事）。

---

## §4 硬纪律

- **构建与 QEMU 独占串行**：构建期间不跑 QEMU；回归**不并行**；每套跑完确认 `qemu-system-x86_64` 进程数 = 0。
- **失败保持当前可用镜像**：改不动/失败就回退，不要留下半装状态；镜像必须始终"能开机 + 旧路径不退化"。
- **禁止编造证据**：像素数、串口行、PASS 数一律来自实机产物；做不到就写 `UNVERIFIED`。
- **每步只回一行现象**。
- 本仓库的具体坑（都踩过）：
  - 首绘在进程启动 **6.7 s** 之后（`firstpaint ms=6712`）⇒ 必须 `wait_painted()` 轮询，不能固定 sleep。
  - `page_rect()` 只从调用时刻往后找合法行 ⇒ 用 `last_page_rect()` 扫全日志。
  - `[PLOT] rect` 有 armed 闸门，只记首帧 ⇒ 重建后没有新行是正常的。
  - `code=139` 是内核 `sigdemo` 自检。
  - 不要拿 `/m1a` 判"重建能否重绘"（时序上不可能，见 §2.5）。

---

## §5 本轮判据与回归结果

| 项 | 结果 | 证据 |
|---|---|---|
| 判据① 零 JS 静态 `sw ok2` 上色 | **4/4 PASS** | `C3(sw ok2)` 像素与 `[PLOT]` 都是 `00CC00`；反向对照页 `/m1css0` 三块全 `DDDDDD` |
| 判据③ 重建后真的重绘（像素） | **2/2 PASS** | 见 §2.5 |
| 判据③ 反向对照（不带 `box2`） | **1/1 PASS** | `L2=(221,221,221)`、整屏绿 **0** |
| 旧路径不退化 | **PASS** | `--case m1a` → `[ink] {'M1-1': 1081, 'M1-2': 0, 'M1-3': 0, 'M1-4': 0}`（与上一轮一致；注意 §2.6 对 1081 身份的更正） |
| `qemu=0` | **PASS** | 每套跑完均为 0 |

本轮**新增/修改的判据工具**（都在 `tests/js_m1_test.py`）：

- `last_page_rect(vm)`：取整份日志里**最后一条合法**的 `[BROWSER] page rect`。
- `wait_painted(vm)`：轮询到出现**非白** `[PLOT] rect`（上限 45 s）再截图。
- `plot_colors(vm)`：读绘制器自己打的 `[PLOT] rect … c=RRGGBB`（比截图精确、不受合成影响）。
- `block_color(...)`：按 page_rect + 文档偏移量出某一块的主色。
- 页面：`/m1css`（3 块静态 class：`sw` / `sw ok1` / `sw ok2`）、`/m1css0`（正则删掉 `.ok\d{}` 规则的反向对照）、
  `/m1late`（4000 ms 改内联 style）。
- 命令：`--case css`（判据①）、`--case late`（判据③，配 `--extra-q "sched=1&box2=once&box2ms=5000"`；不带 `box2` 即反向对照）。

---

## §6 一句话

**判据① 和 ③ 都真的绿了（`.ok2` 一直生效、`/m1late` 上重建后 L2 实测 `00CC00`/1081 px，反向对照灰）；
还挡着 M1-1/M1-2 的是两个独立缺陷 —— D2 填充色 R/B 互换（先修，修完记得校正 `1081 px` 这个基准的身份）
和 D1 `classList.add` 不刷新类名缓存（后修，判据是 `/m1a` 的 `#s1` 变红）。**
