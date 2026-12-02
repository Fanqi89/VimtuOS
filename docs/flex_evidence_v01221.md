# Flex 真页取证（v0.12.21）

**范围**：只做取证与定位 —— 在**真 QEMU** 里跑真网页，抓 `[BROWSER] render boxes=… flex=… inline_flex=…`，
用 `flex=` 判断断点落在「CSS 层 / 前端接缝」还是「`layout_flex.c` 内部」。
**本文件不含任何代码改动**：`third_party/netsurf/**` 一个字节没动（见 §7）。

- 取证脚本（新）：`tests/browserflex64_test.py`
- 打点来源（上一轮已有，未改）：`user/browser/vimtu_main.c:962-987`（`count_boxes_type()` 在 :498）
- 串口原始日志（本次留档，在 `$PI_SCRATCH_DIR`）：
  `flex_bing.log` / `flex_example.log` / `flex_local_inline.log` / `flex_local_inline_box.log`

---

## 1 取证表（全部来自真 QEMU 串口）

| # | URL / 夹具 | 是否拿到页面 | `render boxes=` | `flex=` | `inline_flex=` | 原始串口行 |
|---|---|---|---|---|---|---|
| 1 | `https://www.bing.com/` | **是**（`fin body=199230`，另 `1194`/`14708` 两条子资源） | **2050** | **2** | **1** | `[BROWSER] render boxes=2050 flex=2 inline_flex=1` |
| 2 | `https://example.com/` | **是**（`fin body=589`） | 23 | 0 | 0 | `[BROWSER] render boxes=23 flex=0 inline_flex=0` |
| 3 | **本地 flex 夹具**（`--fixture inline`，`http://10.0.2.2:8791/`） | **是**（`fin body=177`） | 22 | **1** | 0 | `[BROWSER] render boxes=22 flex=1 inline_flex=0` |
| 3b | 本地夹具变体（`--fixture inline-box`，带色块与 `width/height`，见 §2.3） | **是**（`fin body=267`） | 19 | **1** | 0 | `[BROWSER] render boxes=19 flex=1 inline_flex=0` |

**三处全部拿到 render 行，且没有 `[PANIC]` / `cpu exception` / `TRIPLE FAULT`。**
公网是通的（`[VIMTU] fin body=199230 content_len=… host=cn.bing.com` 就是 bing 首页正文），
所以**不存在"网络不可用"这条环境限制**。

`flex=` 全部满足"`>0`"（bing 甚至同时出现 1 个 `inline_flex`），
example.com 为 0 是**应该的** —— 它的 HTML 里没有任何 `display:flex`（纯静态文档，盒子 23 个），
所以它是**反向对照**：`flex=0` 只在页面真的没有 flex 时才出现，说明这条打点不是恒 0 也不是恒假。

---

## 2 本地 flex 夹具（正向对照）

### 2.1 `--fixture inline`（内联 `style=` 属性）

```html
<!doctype html>
<html><head><title>flex inline fixture</title></head>
<body>
<h1>flex inline</h1>
<div style="display:flex">
  <div>A</div>
  <div>B</div>
</div>
</body></html>
```

结果：`[BROWSER] render boxes=22 flex=1 inline_flex=0`（跑了 **2 次**，两次数值完全一致：
见 §6 的 run A 与 run D）。宿主夹具命中 `['/', '/favicon.ico']` —— 客人确实来取了这一页。

→ **`display:flex` 通过内联 `style=` 进了 cascade，`box_construct` 也真的建出了 1 个 `BOX_FLEX`。**
（`flex` 属性为什么没有在 example.com 上虚假出现，见 §1 的反向对照。）

### 2.2 `--fixture style`（`<style>` 块）与 `--fixture link`（外部样式表）

**本轮没有跑**，理由：脚本的取证式升级规则是"**本地 `inline` 变体 `flex=0` 才继续试 `style`/`link`**"
（`tests/browserflex64_test.py` 的 `--suite` 分支），而 `inline` 拿到了 `flex=1`，
说明样式**已**进 cascade；再跑 `style`/`link` 只能重复同一个结论，不产生新信息。
这一条在 §5 的"下一步"里保留，等 `flex=1` 但版面确实不对时再补。

### 2.3 `--fixture inline-box`（带纯色背景 + 固定尺寸，用来看几何）

```html
<!doctype html>
<html><head><title>flex box fixture</title></head>
<body>
<div style="display:flex">
  <div style="width:120px;height:60px;background-color:#ff0000">A</div>
  <div style="width:120px;height:60px;background-color:#00ff00">B</div>
</div>
</body></html>
```

这个夹具就是为了回答"`flex>0` **但版面是不是仍然堆叠**"，证据来自 `[PLOT] rect`（`user/browser/vimtu_plot.c:188-192`）：

```
[PLOT] rect n=1 0,69..960,540 fill=1 c=FFFFFF      ← 页面背景
[PLOT] rect n=4 0,69..960,540 fill=1 c=FFFFFF
[PLOT] rect n=5 0,89..9,109    fill=1 c=0000FF     ← ★ 第一个 flex 子项的背景块
[BROWSER] render boxes=19 flex=1 inline_flex=0
```

**读法（BGR 约定：`c=0000FF` 是 #ff0000 红）：**

1. flex 子项**进了绘制链**（有 rect），位置在页面左上 `x 0..9, y 89..109`；
2. 但它的尺寸是 **9×20 px**，而作者写的是 **120×60 px** —— 也就是说
   **flex item 的 `width`/`height` 没有被采用，盒子塌到了"内容最小尺寸 × 行高"**。
3. 因为 `vimtu_plot.c` 只打印前 8 个 rect（`g_plot_rect_n <= 8u`），第二个子项（绿）没进串口日志，
   所以我**没有**从串口上直接读到"两个子项 y 相同、x 错开"这一条；见 §3 的诚实边界。

---

## 3 定位结论

### 3.1 落在哪一支：**`layout_flex` 内部**（不是 CSS 层，也不是前端接缝）

判据是 `flex=` 本身，且两个方向都验过：

| 判据 | 值 | 说明 |
|---|---|---|
| 本地 flex 夹具 `flex=` | **1** | `display:flex` 进了 cascade（元素级样式可用） |
| bing `flex=` / `inline_flex=` | **2 / 1** | 真公网页面的作者 CSS 也能把盒子建成 `BOX_FLEX`/`BOX_INLINE_FLEX` |
| example.com `flex=` | 0 | 页面本就没有 flex → 打点不假阳性 |

静态链（上一轮已证，本轮不重复）：`box_construct.c:92-114 box_map` 把 `CSS_DISPLAY_FLEX(0x11)`
映射成 `BOX_FLEX`；`content/handlers/css/utils.h:33-73` 的 `ns_computed_display*`
**只**把 `grid` 降级成 block，**flex 是原样透传的**（这是本轮新读到的关键一条：
`utils.h:38-47` 的 switch 里只有 `CSS_DISPLAY_GRID`/`CSS_DISPLAY_INLINE_GRID` 两个 case）。

所以：**CSS 层与前端接缝都正常**，"样式没带进 cascade"这条假设被否掉。
剩下的是 `layout_flex.c`（1117 行裁剪版）自身。

### 3.2 已观测到的内部症状：flex item 的尺寸被压成 min-content

`inline-box` 夹具的 `[PLOT] rect n=5 0,89..9,109` 就是证据：作者给的是 120×60，画出来是 9×20。
把这条症状对回代码，最可能是这两处（按可能性排序）：

| 优先级 | 位置（行号） | 推理 | 风险 |
|---|---|---|---|
| **① 最可能** | `place_line_items_main` **:843-849** | 横向时它**用 `item->target_main_size` 覆盖 `b->width`**（:844-845），再拿这个宽度去 `layout_flex_item()`。`target_main_size` 来自 `resolve_line`(:732-737) 冻结的 `item->main_size`，而 `main_size` 又来自 `base_and_main_sizes`(:285-289：`basis==AUTO` 时 `base_size = b->width`，再 :313-316 `min(base_size, available_width)` / `max(…, content_min_width)`)。作者写的 `width:120px` 要么在 `populate_item_data`(:355 `layout_find_dimensions`) 里没落到 `b->width`，要么在 :314 的 `min()` 里被 `available_width` 截掉 —— 两条路都指向"item 宽度变成 min-content"。**高度同理会丢**（cross 侧 `place_line_items_cross` :958-971 只在 `size_cross_is_auto` 时才用 `cross_free_space`）。 | **中**（要改上游 `layout_flex.c`） |
| ② 结构性隐患 | `layout_flex_ctx__create` **:140-175** + `layout_flex_item` **:217-250** | `ctx->item.count = box_count_children(flex)`(:152)，而 `layout_flex_item` 的 switch 只认 `BOX_BLOCK`/`BOX_TABLE`/`BOX_FLEX`，**其它类型走 `default: assert(0 …)`**（:239-242，NDEBUG 下就是静默 `success=false`）。含裸文本/`<span>` 的 flex 容器会得到匿名 `BOX_INLINE_CONTAINER` 子项（`box_construct.c:600-613` 的 blockification 只把 `BOX_INLINE_BLOCK`/`BOX_INLINE_FLEX` 升级，匿名行盒不在其中）→ 整条 `layout_flex` 返回 false（:1087 → `layout.c:3769 return false`）。**本轮的夹具没触发**（两个 `<div>` 都被 blockify 成 `BOX_BLOCK`），但这是最容易被真页踩到的静默退化点。 | **中**（要改上游） |
| ③ 次可能 | `collect_items_into_lines` **:898-933** | `ctx->cross_size += line->cross_size`(:926)，而 `line->cross_size` 只在 `place_line_items_main` :883-885 里**非 absolute** 且循环走到时才填。一旦某行一个 item 都没走到那里，`line->cross_size` 留在 0 → 下一行与本行**完全重叠**（看起来就是"堆叠/挤在一起"）。本轮只有单行，取不到这条证据。 | **中**（要改上游） |

### 3.3 诚实边界：还缺哪一条打点

我**没有**直接读到"两个子项在同一行（y 相同、x 错开）"。原因是硬件旁证受限：

- `[PLOT] rect` 只打前 8 个 rect（`vimtu_plot.c:187-192`），页面背景每帧先占一个，第二/第三个子项的背景块打不出来；
- 截图（`screendump`）走不通：1280×800 的 dump 里，页面区是**窗口客户区**的偏移副本
  （窗口在整屏的 (≈168,≈190)，客户区坐标 x0=0/y0=69），而且只靠颜色阈值分不清"窗口装饰的红色按钮"与"夹具的红块"。
  → 像素通道**本轮不可用**，不再当作证据源（`analyze_shot.py` 那条老路也一样不可靠）。

要把它钉死，需要**一条 layout 层的打点**。按"改动风险从低到高"排序：

1. **（低风险，改我们自己的文件）** `user/browser/vimtu_main.c:670-694` 已经有一个
   **串口 verbose 开关**（`vimtu_nslog_stream` + `nslog_init`，默认关）。把它打开，
   `layout_flex.c:246` 的 `NSLOG(flex, ERROR, "box %p: layout failed")` 会直接落到串口 ——
   这一行就能判定"是不是 `layout_flex_item` 的 `default` 分支在静默 false"。
2. **（中风险，改装好的打点）** `user/browser/vimtu_plot.c:187-192` 把 `g_plot_rect_n <= 8u` 抬到（例如）`<= 24u`，
   或在内容变化后的那一帧重置计数 —— 这样 `inline-box` 夹具的两个色块 rect 都能进串口，
   "y 相同 / x 错开" 直接可读。**这两个文件都是我们自己的**，但仍属前端接缝，动手前要先报告。
3. **（高风险，禁改）** `third_party/netsurf/content/handlers/html/layout_flex.c`：
   在 `place_line_items_main:852-853` 后补一行 `NSLOG(flex, ERROR, "item %p x=%d w=%d target=%d", b, b->x, b->width, item->target_main_size);`
   —— 这是唯一能直接把"宽度为什么变成 9"钉住的打点。**本轮不动上游**，只为下一轮留位置。

---

## 4 复现方式

```powershell
py -3 tests/browserflex64_test.py --fixture inline        # 正向对照（本地 flex 夹具）
py -3 tests/browserflex64_test.py --suite                 # bing / example.com / 本地夹具，出汇总表
py -3 tests/browserflex64_test.py --url https://example.com/   # 单个真 URL
py -3 tests/browserflex64_test.py --suite --keep --timeout 240 # 保临时目录 + 放宽等待
```

退出码：`0` = 取证成功（拿到 render 行且无崩溃）/ `1` = 没拿到数据 / `2` = 环境问题（无 QEMU、无 `build64/sysdisk.img`、注入失败）。
**`flex=` 的数值不进 PASS 判据**——这一轮是取证，不是门禁。

---

## 5 下一步（按风险排序）

| # | 改哪里 | 做什么 | 风险 |
|---|---|---|---|
| 1 | `user/browser/vimtu_main.c:670-694` | 打开已有串口 verbose 开关，先看 `layout_flex.c:246` 的 `layout failed` 会不会出现 | **低** |
| 2 | `user/browser/vimtu_plot.c:187-192` | rect 打印窗口从 8 抬到 24（或每帧重置），让 `inline-box` 夹具两个色块都进串口 → 直接读出"横排/竖排" | **低-中** |
| 3 | `third_party/netsurf/.../layout_flex.c:844-849` | 核对 `target_main_size` 与作者 `width` 的关系（§3.2 ①）；先加 NSLOG 再谈改 | **中-高**（上游，需单独评审） |
| 4 | `third_party/netsurf/.../layout_flex.c:239-242` | `default: assert(0)` 换成"按 block 处理"或 `return true`，避免整页 layout 因一个匿名行盒失败 | **中-高**（上游） |
| 5 | `tests/browserflex64_test.py --fixture style/link` | 若后续出现"本地 `inline` 为 0"再补跑，用来区分"元素级样式可用/样式表不可用" | **低** |

---

## 6 本次运行记录（可复核）

| run | 命令 | 结果 |
|---|---|---|
| A | `--fixture inline` | `boxes=22 flex=1 inline_flex=0`，rc=0 |
| B | `--suite`（bing → example.com → 本地 inline） | `2050/2/1`、`23/0/0`、`22/1/0`，3/3 拿到 render 行，rc=0 |
| C | `--fixture inline-box --shot` | `boxes=19 flex=1 inline_flex=0`，rc=0（`--shot` 通道结果显示不可用，相关代码已从脚本移除，只留本文件的结论） |
| D | `--fixture inline`（脚本重构后再跑一次，验证交付版本） | `boxes=22 flex=1 inline_flex=0`，rc=0（与 run A 完全一致） |

共 **4 次** `tests/browserflex64_test.py` 调用 / **6 次** QEMU 开机。

---

## 7 纪律声明

- **未运行 `bash build64.sh`**（构建由主 agent 统一跑）。
- **未改 `third_party/netsurf/**`**：本轮对上游只做**阅读**（`box_construct.c`、`box_special.c`、
  `layout.c`、`layout_flex.c`、`layout_internal.h`、`css/utils.h`、`libcss/*`），一行未改。
- 本轮改动的文件只有：`tests/browserflex64_test.py`（新建）、`docs/flex_evidence_v01221.md`（新建）。
  `user/browser/vimtu_main.c` 的 `[BROWSER] render …` 打点是**上一轮已有的**，本轮未改。
- 运行了 `tests/browserflex64_test.py`（4 次，共 6 次开机），QEMU 全部 `-display none`、串口落文件、`-monitor telnet:`。
