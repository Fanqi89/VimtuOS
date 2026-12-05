# HANDOVER_v0142_css_ok2_and_late —— 判据① 绿（.ok2 本来就生效，是我判据测错了帧）+ 判据③ 绿（重建→重排→重绘，像素级）

> **口径**：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 前序：[HANDOVER_v0142_css_nodedata_clear.md](HANDOVER_v0142_css_nodedata_clear.md)（本篇推翻它 §5.2 的结论）。

---

## §1 结论一：`.ok2` **一直是生效的**，上一份交接单的判定是"测量错帧"

前一份交接单 §5.2 写「`.ok2{...}` 对零 JS 静态 `class="sw ok2"` 都不生效」。**这是错的。**
证据（绘制器自己打的点，精确、不受合成影响）：

```
/m1css  （规则在）: n=3 9,78..103,124  c=DDDDDD     ← C1 class="sw"
                    n=4 9,134..103,180 c=0000FF     ← C2 class="sw ok1"
                    n=5 9,190..103,236 c=00CC00     ← C3 class="sw ok2"  ★ 就是 #00CC00
/m1css0 （.ok* 规则删掉，反向对照）: 三块全 DDDDDD
```

上一轮为什么判成 0：那一帧 `[BROWSER] page rect x0=-1 y0=-1`（没先把指针移进窗口 ⇒ page rect
没算出来），而且**截图比首绘还早**（`[BROWSER] load stage=firstpaint ms=6712`，首绘在进程启动
6.7 s 之后），量到的是桌面/白屏。同一份日志里 `[BROWSER] paint frame=7 ink=2.8%` 早就说明
画布里有块，只是没进我那张截图。

### 1.1 判据工具修的两处（`tests/js_m1_test.py`，都是判据 bug，不动产品）

1. **`last_page_rect(vm)`**：取**整份日志里最后一条合法**的 `[BROWSER] page rect`。
   原来的 `page_rect()` 是"从调用时刻往后找"，而合法行常常在调用之前就打过了。
2. **`wait_painted(vm)`**：轮询日志直到出现**非白** `[PLOT] rect`（上限 45 s）再截图，
   不再用固定 sleep。
3. 新增 `/m1css`（3 块静态 class：`sw` / `sw ok1` / `sw ok2`）与反向对照页 `/m1css0`
   （用正则把 `.ok\d{...}` 规则整条删掉，三块必须全灰）。

### 1.2 判据① 实机结果：**4/4 PASS**

```
PASS css 静态页 C1(sw) 是灰 DDDDDD
PASS css 静态页 C3(sw ok2) **上色 00CC00**      ← 像素实测 '00CC00'，plot 也是 '00CC00'
PASS css 反向对照：C3(sw ok2) 规则删掉后**必须还灰**
PASS css 反向对照：三块都灰
js_m1_test: 4/4 PASS
```

---

## §2 顺手钉死的**两个真缺陷**（下一轮的手术部位，本轮按单没动）

### D1 `classList.add` 之后 libcss 侧的类名不刷新

`/m1a` 的绘制器点（三块 100×50，doc top:10 / 70 / 130）：

```
n=3 9,78..103,124  DDDDDD   ← #s1  class="sw" + classList.add('ok1')   ✗ 该红
n=4 9,134..103,180 DDDDDD   ← #s2  class="sw" + 定时器里 add('ok2')     ✗ 该绿
n=8 9,190..103,236 FF0000   ← document.write 插入的 div class="sw ok3"  ← 静态类**匹配上了**
```

- **静态写在 HTML 上的类能匹配**（doc.write 那块匹配到了 `.ok3`；`/m1css` 三块也对）；
- **`classList.add` 加上去的类匹配不上**（s1、s2 都停在 `.sw` 的灰）。
- 与 libdom `_dom_element_get_classes`（`libdom/src/core/element.c:92-148`，只在属性链表节点
  创建时建一次）的"一次成型"假设吻合 —— 待下一轮实机证实。

### D2 填充色 **R/B 通道互换**

| 元素 | CSS 声明 | 实测 `[PLOT] c=` |
|---|---|---|
| `sw ok1` | `#ff0000` | **`0000FF`** |
| `sw ok5` | `#ff8000` | **`0080FF`** |
| `sw ok2` | `#00cc00` | `00CC00`（G 对称，看不出互换） |

⇒ **历史结论"`M1-1` classList.add 生效（红块 1081 px）"要重读**：那块红是
`document.write` 的 `.ok3`（#0000ff）被互换后的红；`#s1` 自己一直是灰的。
同理 `M1-3`（`document.write` → 蓝）判 0 也可能只是因为我们按 `#0000ff` 去数、而它被画成了红。
**这两条要先修 D1/D2 才能重测。**

---

## §3 结论二：判据③（重建 → 重排 → 重绘）**像素级绿**

### 3.1 先修掉"判据错位"这个根因

`/m1a` 的 `setTimeout(300ms)` 实测**早于**第一趟盒树转换；用 `[UI] perf sec=` 做时间刻度：

```
timer_add     sec=35     [BOX] start run=1  sec=37
late_body     sec=37     [BOX] done  run=1  sec=38
```

⇒ 变更一开始就在第一棵树里，重建对它必然是空操作。所以另建 `/m1late`：
**4000 ms 才改 DOM**（改成写内联 `style`，绕开 D1），配 `?box2=once&box2ms=5000`。

### 3.2 判据③ 实机结果：**2/2 PASS**

```
[seq] done_run1 → late_mut → box2_start → done_run2 → reformat        ← 时序，逐条比对日志次序
PASS M1-LATE-A 时序：DOM 变更晚于第一趟转换，且重建在其后
PASS M1-LATE-B 重建后 L2 那块真的变成 00CC00（像素）  [L2 主色=(0,204,0) 整屏00CC00=1081 门限=400]
js_m1_test: 2/2 PASS
```

同一页**不带 `box2`** 的反向对照：`[ink] 整屏00CC00=0  L2-block=(221,221,221)` → **PASS**
（灰）。所以那 1081 px 绿只可能来自重建。

### 3.3 证据链（为什么这一条成立）

1. **首帧**绘制器日志：`L1/L2 都是 DDDDDD`（`[PLOT] rect n=3/n=4`）；
2. 串口：`[BOX] done run=2 ok=1` → `[HTML] box2 done ok=1` → `[HTML] box2 reformat via=bw`；
3. 之后 `[WL64] blit … / composite` 继续出帧（重绘发生了）；
4. **最终帧像素**：`L2 = (0,204,0)`，整屏 `#00CC00` = **1081 px**。

> 注意 `[PLOT]` 打点是有闸门的（`vimtu_plot.c:62` `g_plot_log_this_frame = g_plot_arm`，
> 只记 armed 帧），所以**重建之后不会再有 `[PLOT]` 行** —— 别把"没有新 PLOT 行"当成没重绘。

---

## §4 回归（全在最终产物上，串行，每套后 `qemu=0`）

| 套 | 结果 |
|---|---|
| `js_m1_test --case css` | **4/4 PASS**（见 §1.2） |
| `js_m1_test --case late --extra-q "sched=1&box2=once&box2ms=5000"` | **2/2 PASS**（判据③） |
| `js_m1_test --case late --extra-q "sched=1"`（反向对照） | **1/1 PASS**（L2 仍灰、绿=0） |
| `js_m1_test --case m1a`（旧路径） | `M1-1 = 1081`（与基线一致）、`M1-2/3/4 = 0`（已知 D1/D2 + 空桩，不算本轮回归） |

**本轮没有重建镜像**（只改 `tests/js_m1_test.py`），所以 `build64/sysdisk.img` 与上一轮
逐字节相同；`browser.elf` 未被触碰。

---

## §5 下一轮（按嫌疑排序）

1. **D2（填充色 R/B 互换）** —— 最可能是 `vimtu_plot.c` 或画布像素打包里 RGBA↔BGRA 弄反
   （`[PLOT] rect … c=RRGGBB` 里已经是错的，说明错在 `fill_colour` 取值或 `plot` 传参之前）。
   判据现成：`/m1css` 的 C2(`sw ok1`) 必须画成 `FF0000`（现在 `0000FF`）。
2. **D1（`classList.add` 不刷新类名缓存）** —— 判据现成：`/m1a` 的 `#s1` 那一块必须变成红
   （现在灰）。修好之后 M1-1/M1-2 的真值才能量。
3. 之后才是 M1-3（`document.write`，很可能一直是好的、只是被 D2 判错）与 M1-4（`querySelectorAll` 空桩）。

**别再做**：不要再拿 `/m1a` 判"重建能否重绘"（时序上不可能）；不要用固定 sleep 截图（首绘在 6.7 s 后）；
不要把"`[PLOT]` 没有新行"当成没重绘。

## §6 一句话

**`.ok2` 一直是好的（`[PLOT] c=00CC00`），上一轮那个"不上色"是我在首绘之前截的、且 page rect 取成了 -1；
判据③ 也已经在 `/m1late`（4000 ms 改内联 style + `box2ms=5000`）上像素级变绿（L2 = 00CC00、1081 px，反向对照灰）；
真正还挡着 M1-1/M1-2 的是两个独立缺陷：`classList.add` 不刷新类名缓存、以及填充色 R/B 互换。**
