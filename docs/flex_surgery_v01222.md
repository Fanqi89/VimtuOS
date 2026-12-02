# Flex 尺寸计算手术记录（v0.12.22）

**改动文件**（只这三个）：
1. `third_party/netsurf/content/handlers/html/layout_flex.c`（手术主体，1117 → 1270 行）
2. `tests/browserflex64_test.py`（**只加**两个夹具 + `--fixture` 帮助文本，判据一个字没改）
3. 本文件

**没动**：`layout.c`（本轮不需要）、`kernel/**`、`user/**`、`build64.sh`、其它测试。
**没跑**：`bash build64.sh`、QEMU。

---

## 0 一句话结论

`120px → 9px` 这条链路**在本仓库现有的夹具上无法复现**：文档 §2.3 引用的
`--fixture inline-box`（`width:120px;height:60px` 那两个色块）**在当前 `tests/browserflex64_test.py`
里不存在**（`FLEX_PAGES` 只有 `inline` / `style` / `link`，`--fixture inline-box` 会被 argparse 直接拒掉），
而 `[PLOT] rect n=5 0,89..9,109` 这组数字与**现存 `inline` 夹具的正确排版**完全吻合：

| 观测 | 与 `inline` 夹具（`<h1>flex inline</h1>` + `<div>A</div>`）对照 |
|---|---|
| rect y0 = 89 | body 内容顶 69 + h1 的一行 20 = **89** |
| rect 宽 9 | `<div>A</div>` 的 max-content 宽就是 **9**（单个字形） |
| rect 高 20 | 一行行高就是 **20** |

也就是说：**9×20 很可能本来就是对的**，它被当成了"作者写 120 却画成 9"的证据。
本轮补齐了那条真正能判定的夹具 + 一条**能真的打出来**的 INFO 级打点，
一次 QEMU 运行就能把"到底哪个变量变成了 9"钉死（见 §5）。

---

## 1 病因（按证据强度排序）

### 1.1 证据链上的三个硬事实（都可复核）

1. **夹具不存在**：`tests/browserflex64_test.py:89` 起的 `FLEX_PAGES` 只有
   `inline`(:91) / `style`(:102) / `link`(:117) 三支；`--fixture` 的 choices 是
   `sorted(FLEX_PAGES)`(:453-455)。所以 `py -3 tests/browserflex64_test.py --fixture inline-box --shot`
   现在会 **argparse 报错退出**（旧文档 §6 run C 用的正是这一条）。该夹具是**在被删掉的 `--shot` 改造里一起消失的**
   （`docs/flex_evidence_v01221.md:181` 自己写了"相关代码已从脚本移除"）。
2. **现有打点是死代码**：`layout_flex.c` 里所有内部打点都是 `NSLOG(flex, DEEPDEBUG, …)`
   （旧 :270/:330/:364/:428/:491/:542/:567/:606/:722/:760/:836 等）。本构建
   `tools/netsurf_core_build_win.sh:42-43` 只有 `-O2 -w`，**没有 `-DWITH_NSLOG`、没有 `NETSURF_LOG_LEVEL`**；
   `utils/log.h:69` 默认 `NETSURF_LOG_LEVEL INFO`，`utils/log.h:116-121` 的宏在
   `level < INFO` 时**整个 `nslog_log(...)` 调用被编译掉**（我核过目标文件：
   `build64/netsurf/obj_core/handlers/content_handlers_html_layout_flex.o` 里根本没有任何 `DEEPDEBUG` 格式串）。
   → 上一轮"打开 verbose 开关就能看到 layout_flex 内部值"（旧文档 §3.3-① / §5-①）**不成立**。
   唯一能落串口的是 `ERROR`/`WARNING`/`INFO` 级（旧 `layout_flex.c:246` 的 `layout failed` 就是 ERROR）。
3. **`inline` 夹具的子项本来就没有尺寸**：`<div>A</div>` 的 `width/height` 都是 `auto`，
   所以它的 min-content == max-content == 9px。**"被压成 min-content"和"正确排版"在这支夹具上无法区分**，
   这支夹具不能用来证明尺寸算错。

### 1.2 变量级推演（严格按代码走，容器 960 宽）

对 `<div style="display:flex"><div style="width:120px;height:60px;…">A</div>…</div>`：

| 步骤 | 位置（**改动前**行号） | 值 |
|---|---|---|
| 子项 `b->width/b->height` 写入 | `populate_item_data` :355-361 → `layout_find_dimensions`（`layout_internal.h:449-457` / :459-546） | **120 / 60**（CSS 里 `width:120px;height:60px` 确实落到了 box 上） |
| 子项 `b->min_width/b->max_width` | `layout_minmax_block`（`layout.c:909-911` 置 `NEED_MIN`，:1033 对 flex item **跳过** "fixed width takes priority"） | **9 / 9**（内容 min/max，不是 120） |
| 基尺寸 | `base_and_main_sizes` :302-303（`basis==AUTO` → `base_size = b->width`） | 120 |
| available 截断 | :330-333 `min(base, available_width)` / `max(base, content_min_width)` | `min(120,960)=120`，`max(120,9)=120` → **仍是 120** |
| 行内求解 | `resolve_line` :732-737（`grow==0` → 冻结在 `main_size`） | 120 |
| 摆位写回 | `place_line_items_main` :843-849 | `b->width = 120` |

**所以按这份代码，`width:120px` 的子项在 960 宽容器里应该画成 120×60 —— 我不能声称
"某个变量在某个函数里从 120 变成了 9"，因为唯一的原始证据（那条 rect）出自一支已经不存在的夹具，
而它的数字与"正确排版"同样吻合。** 这就是本轮不猜着改、只改**能证明是错的**几处的原因。

### 1.3 三处**可证明**的尺寸缺陷（本轮真正修的东西）

| # | 位置（改动前） | 错在哪 | 症状 |
|---|---|---|---|
| A | `base_and_main_sizes` :330-333 | **把 flex base size 夹到 `available_width`**，还把它抬到 `content_min_width` | 作者写 `width:120px` / `flex-basis:120px`，容器只有 100 宽（或换行后的行宽不够）时，base 直接变成 100 甚至 min-content。规范里 base size 是**初始**主尺寸，往回拿空间只由 §9.7 `flex-shrink` 负责 |
| B | 同上 | `max(base_size, content_min_width)` 把 §4.5 的"content-based 自动最小尺寸"加在 **base size** 上 | 显式尺寸被抬到 min-content；`scaled shrink factor = shrink × base_size`（§9.7 step 5）也被污染 |
| C | `place_line_items_main` :843-850 | **只有横向写了 main size 回去**；`flex-direction: column` 时 `b->height` 从不被赋成 `target_main_size`，也不重新布局 | 列方向容器里 `flex-grow`/`flex-shrink` **完全无效**（用的是子项自己的高度），下一行 `box_size_main` 也拿错值 |
| D | `layout_flex_item` :239-242 | `default: assert(0)` + `success=false` | 本构建**没有 `NDEBUG`**（`tools/netsurf_core_build_win.sh:42-43` 只有 `-O2 -w`），所以这不是"静默失败"而是**直接 abort 整个浏览器**；而 `box_construct`/`box_normalise` 能塞进 flex 容器的类型不止 `BOX_BLOCK/BOX_TABLE/BOX_FLEX` |
| E | `place_line_items_main` :883-885 / `collect_items_into_lines` :926 | 行的 cross size 只在对**非 absolute** 子项的循环里累加；某行取不到值就留 0 | `place_lines` 里 `line_pos += 0` → **下一行与本行完全重叠** |
| F | `layout_flex` :1068 | `available_width = min(available_width, flex->width)`，没排除 `AUTO`(=`INT_MIN`)/`UNKNOWN_WIDTH`(`INT_MAX`) | `AUTO` 时 `available_main` 变 `INT_MIN` → 每个子项主尺寸为负 |

---

## 2 补丁清单（新文件行号 = 改完后的 `layout_flex.c`）

### P1+P2 `base_and_main_sizes`：base size 不再被 available / content-min 夹

`layout_flex.c:286`（新增标志）、`:291-313`（判定"显式主尺寸"）、`:335-375`（两条夹取）

```c
/* before（旧 :285-289, :313-316, :321-328） */
} else if (item->basis == CSS_FLEX_BASIS_AUTO) {
        item->base_size = ctx->horizontal ? b->width : b->height;
} else { item->base_size = AUTO; }
...
if (ctx->horizontal) {
        item->base_size = min(item->base_size, available_width);
        item->base_size = max(item->base_size, content_min_width);   /* ← 抬到 min-content */
}
item->target_main_size = item->base_size;
item->main_size = item->base_size;
if (item->max_main > 0 && item->main_size > item->max_main + delta_outer_main) ...
if (item->main_size < item->min_main + delta_outer_main) ...

/* after（新 :302, :310, :337-375） */
explicit_main_size = true;                                   /* flex-basis 显式给值 */
explicit_main_size = (item->base_size != AUTO);              /* 或 width/height 显式给值 */
...
if (ctx->horizontal && explicit_main_size == false) {        /* 只有"内容推导"的才夹 */
        item->base_size = min(item->base_size, available_width);   /* 防 INT_MAX 溢出 */
}
item->target_main_size = item->base_size;
item->main_size     = item->base_size;
if (item->max_main > 0 && item->main_size > item->max_main + delta_outer_main) ...
if (item->main_size < item->min_main + delta_outer_main) ...
/* §4.5：min-width:auto → content-based 最小尺寸，落在 **假设主尺寸** 上 */
if (ctx->horizontal && item->min_main <= 0 &&
    item->main_size < content_min_width + delta_outer_main) {
        item->main_size = content_min_width + delta_outer_main;
}
```

**依据**
* CSS Flexbox §9.2 step 3「Determine the flex base size」：base size 由 `flex-basis` / preferred size 决定，
  **不参考容器剩余空间**；§9.7 才用 `flex-shrink` 把溢出的空间收回去。
* §9.2.3 B：`flex-basis: auto` 时"preferred size property"（row 的 `width`、column 的 `height`）
  **就是** 显式 base size。
* §4.5 automatic minimum size：`min-width: auto` 在 flex item 上解析为 content-based minimum，
  它是**假设主尺寸的下界**，不是 base size 的修饰。原来的 `max(base, content_min)` 放错了位置。
* 保留 `min(base, available)` 只给"内容推导"的 base，是为了挡住 `b->max_width == UNKNOWN_MAX_WIDTH (INT_MAX)`：
  没有这一夹，`INT_MAX + delta` 会溢出成负数。

### P3 `place_line_items_main`：列方向写回 main size

`layout_flex.c:926-944`

```c
/* after */
} else {
        /* 列方向：target main size 就是子项的 used height（§9.7 最后一步） */
        b->height = item->target_main_size - lh__delta_outer_height(b);
        if (!layout_flex_item(ctx, item,
                        (b->width == AUTO) ? ctx->available_cross : b->width)) {
                return false;
        }
}
```

**依据**：§9.7 最后一步「Set the item's main size to its target main size」。改动前横向有这一句
（`b->width = target - delta` + 重新布局），纵向**啥也没有**，于是 `flex-grow`/`flex-shrink`
在 `flex-direction: column` 容器里没有效果，且紧接着的 `box_size_main = b->height` 拿的是子项自己的高度。

### P4 `layout_flex_item`：不再 assert / 不再整页失败

`layout_flex.c:225-260`

```c
/* before（旧 :225-243） */
switch (b->type) {
case BOX_BLOCK:  layout_block_context(b, -1, ctx->content); break;
case BOX_TABLE:  … break;
case BOX_FLEX:   … break;
default: assert(0 && "Bad flex item back type"); success = false; break;
}

/* after */
case BOX_BLOCK:        /* + */ case BOX_INLINE_BLOCK:   layout_block_context(b, -1, …);
case BOX_TABLE: …
case BOX_FLEX:         /* + */ case BOX_INLINE_FLEX:    layout_flex(b, available_width, …);
default:
        NSLOG(flex, WARNING, "box %p: unexpected flex item type %d, left as-is", …);
        success = true;            /* 保留盒子现状，别把整页 layout 作废 */
```

**依据**：§4「Flex Items」（flex 容器的子项被 **blockified**：inline-level → block-level）说明
inline 级别子项按块布局是**规范要求**；而"上游假设的子项类型集合比实际窄"是事实错误 ——
`box_normalise_flex`（`box_normalise.c:861-912`）会给匿名行盒插一个 `BOX_BLOCK` 包装，
但 `BOX_INLINE_BLOCK` / `BOX_INLINE_FLEX` / 表格部件也能出现在容器的子项位置上，
而本构建的 `assert()` 是活的（无 `NDEBUG`）→ **一个怪孩子就能 abort 掉浏览器**。

### P5 `place_line_items_main`：行 cross size 兜底

`layout_flex.c:991-1016` —— 循环结束后若 `line->cross_size <= 0`，再对**非 absolute** 子项取
`lh__box_size_cross + lh__delta_outer_cross` 的最大值。

**依据**：§9.4「Calculate the cross size of each flex line」= 行内子项外框 cross 尺寸的最大值。
改动前只有"主方向摆位循环里顺手更新"一条路，取不到就留 0，`place_lines` 里 `line_pos += 0` → 行重叠。

### P6 `layout_flex`：`available_width` 不被 `AUTO/UNKNOWN_WIDTH` 污染

`layout_flex.c:1204-1213`

```c
/* before */ available_width = min(available_width, flex->width);
/* after  */ if (flex->width != AUTO && flex->width != UNKNOWN_WIDTH) {
                  available_width = min(available_width, flex->width);
          }
```

**依据**：`AUTO` 在 `layout_internal.h:27` 是 `INT_MIN`，`UNKNOWN_WIDTH` 是 `INT_MAX`（`box.h:45`）。
`min(x, INT_MIN) == INT_MIN` → `available_main` 变 `INT_MIN` → 每个子项的 base/target 都是负数。
容器的宽度由外部保证是解出来的；这里只是**不许把哨兵值当尺寸用**。

### P7 打点：把"真值"放到**不会被编译掉**的级别

新增 7 条 `NSLOG(flex, INFO, …)`（`INFO >= NETSURF_LOG_LEVEL(INFO)` → 真的进代码）：

| 行 | 内容 |
|---|---|
| `:1196` | `container %p type %d horiz %d wrap %d: avail_w %d own_w %d own_h %d` |
| `:1227` | `container %p: available_main %d available_cross %d` |
| `:1265` | `container %p: %s main_size %d cross_size %d -> w %d h %d` |
| `:385` | `item %p type %d horiz %d basis %d explicit %d css_w %d css_h %d cmin %d cmax %d delta %d base %d main %d target %d avail %d` |
| `:430` | `box %p type %d: layout_find_dimensions -> w %d h %d min_w %d max_w %d marg %d,%d,%d,%d` |
| `:984` | `place %p: target_main %d main_pos %d x %d y %d w %d h %d line_cross %d` |
| `:1014` | `line %zu: cross_size floor -> %d` |

外加：`populate_item_data` 里 `base_and_main_sizes` 的返回值**不再被丢掉**（失败时 `NSLOG(flex, ERROR, …)`）。

> 这些行只在 NetSurf 的 `verbose_log` 为真时才真正 `fprintf`（`utils/log.c:157-170`），
> 也就是**默认零输出**，不会污染正常串口日志；打开方式见 §5。

---

## 3 编译结果（本地实测，非完整构建）

```
[bash tools/netsurf_core_build_win.sh]
[core:utils]    cc ok=20 fail=0 archive=339002  symbols=481
[core:nsurl]    cc ok=2  fail=0 archive=40308   symbols=24
[core:content]  cc ok=10 fail=0 archive=270386  symbols=156
[core:fetchers] cc ok=20 fail=0 archive=144712  symbols=36
[core:handlers] cc ok=37 fail=0 archive=873962  symbols=198
[core:desktop]  cc ok=29 fail=0 archive=521744  symbols=306
[NSCORE] libnetsurfcore.a archive=2189450 symbols=1201 objects=118
[NSCORE] ALL OK                                   → rc=0

[bash tools/browser_build_win.sh]
[BROWSER] cc ok=21 fail=0
[BROWSER] link ok elf=2864984 PT_LOAD=5 span=2887720 base=0x100090000
[BROWSER] done elf=2864984 -> build64/browser.elf      → rc=0
```

| 产物 | 改前 | 改后 | 差 |
|---|---|---|---|
| `build64/netsurf/lib/libnetsurfcore.a` | 2 185 242 | **2 189 450** | +4 208（全是新增的 INFO 格式串/代码） |
| `build64/browser.elf` | 2 860 888 | **2 864 984** | +4 096 |

`error:` 0 条、`warning:` 0 条（两个构建日志都 grep 过；构建脚本本身 `-w` 关告警，
我另外用 `-Wall -Wextra` **单编**过 `layout_flex.c`：0 告警）。

---

## 4 补丁对**现有**三支夹具的行为影响（静态核对）

| 用例 | 改前 | 改后 |
|---|---|---|
| `inline` / `style` / `link` 的 `<div>A</div>`（`width:auto`） | base = max-content 9 → `min(9,960)=9` → `max(9,9)=9` | `explicit=false` → base = max-content 9 → `min(9,960)=9`；§4.5 下限 9 → **9，不变** |
| 匿名行盒包出来的 implied flex item（空白文本，0 宽） | base = 0 | base = 0，**不变** |
| 新 `inline-box`（120×60，容器 960） | 120×60（按代码推演） | **120×60**（P1 不影响：120 < 960） |
| 新 `inline-box-narrow`（120×60，容器 200） | base 被夹到 200 → shrink → 100/100 | base 仍 120 → shrink（§9.7）→ 100/100，**结果同**，但 base 与 shrink factor 现在是规范值 |
| `flex-direction: column` | grow/shrink 无效 | 生效（P3） |
| 容器里出现怪类型子项 | `assert(0)` abort | 打 WARNING，跳过该子项（P4） |

---

## 5 还需要哪一步实机验证（**我没有跑 QEMU**，请主 agent 跑）

### 5.1 先打开 NetSurf 的 verbose 通道（**这一步在我可写范围之外**）

`user/browser/vimtu_main.c:673`：`#define VIMTU_VERBOSE_LOG 0` → **改成 `1`**，重跑
`bash tools/browser_build_win.sh`（这会把 `-v` 传给 `nslog_init`，`verbose_log` 才为真，
`INFO` 级的 `[flex]` 行才会落串口）。这文件不在我的写权限内，故留给你改。

### 5.2 三条命令（按顺序，判据都写死）

```powershell
# ① 带作者尺寸的横排色块：这一条是"120 到底有没有变成 9"的唯一判据
py -3 tests/browserflex64_test.py --fixture inline-box --keep

# ② 窄容器：显式 basis 不被 available 截断，但 flex-shrink 要正常收缩
py -3 tests/browserflex64_test.py --fixture inline-box-narrow --keep

# ③ 反向对照（必须仍然 flex=1），确认手术没把 flex 布局弄坏
py -3 tests/browserflex64_test.py --fixture inline --keep
```

### 5.3 期望看到什么（判据）

**① `inline-box`**

```text
[PLOT] rect n=5 0,69..120,129   fill=1 c=0000FF     ← 第一个子项 120×60，#ff0000
[PLOT] rect n=6 120,69..240,129 fill=1 c=00FF00     ← 第二个子项 120×60，#00ff00
[BROWSER] render boxes=<n> flex=1 inline_flex=0     ← boxes 的数值不作判据，只看 flex=1
```

通过条件（三条全中）：
* 两个色块 **`y0` 相同**（同一行）、`x0` 相差 **120**；
* 两个 rect 的尺寸都是 **120×60**（`x1-x0 == 120`、`y1-y0 == 60`）；
* 现代码里对应的 `[flex]` INFO 行应打印
  `item … css_w 120 css_h 60 cmin 9 cmax 9 delta 0 base 120 main 120 target 120 avail <容器宽>`
  和 `place … target_main 120 … w 120 h 60`。

若 `css_w` 已经是 120 但 `place … w` 不是 120 → 病灶在 `resolve_line`/`place_line_items_main`；
若 `css_w` 本身是 -2147483648（`AUTO`）→ 病灶在 `layout_find_dimensions`（样式没进 cascade 或 box 上不是这个 style）；
若 `[flex] WARNING … unexpected flex item type` 出现 → 容器子项类型不是 `BOX_BLOCK`（P4 的降级路径生效了，要看 `type` 数字）。

**② `inline-box-narrow`**：两个色块尺寸 **≈100×60**、`y0` 相同、`x0` 相差 ≈100；
`[flex]` 里 `base 120`（**不是 200**），`target ≈100`。

**③ `inline`**：`[BROWSER] render boxes=22 flex=1 inline_flex=0`（与 v0.12.21 完全一致），
串口无 `[flex] ERROR … layout failed`、无 `[flex] WARNING`。

**④ 真页复跑**（可选，判据只是"不退化"）：

```powershell
py -3 tests/browserflex64_test.py --suite --keep
```
期望 `bing` 仍 `flex>=1`、`example.com` 仍 `flex=0`、本地 `flex=1`；并且串口里
`[flex] ERROR … layout failed` 的出现次数为 **0**。

---

## 6 纪律声明

* **未运行 `bash build64.sh`**（只跑了 `tools/netsurf_core_build_win.sh` 与 `tools/browser_build_win.sh`，这是本轮授权的 core 级编译）。
* **未启动 QEMU**（0 次）。`tests/browserflex64_test.py` 只跑过 `--help`（不启 QEMU、不注入）。
* **未改 `kernel/**`、`user/**`、`build64.sh`、`README.md`、`tests/status_report.py`**；
  `layout.c` 一行未改。
* 可写范围内只动了：`layout_flex.c`、`tests/browserflex64_test.py`（只加夹具）、本文件。
* ⚠ **`third_party/netsurf/` 是 `.gitignore:82` 忽略的**（由 `tools/fetch_port_sources.py` 拉取），
  所以本轮 `layout_flex.c` 的改动**不在 `git status` 里**。任何人重跑 `tools/fetch_port_sources.py`
  都会把这台手术**覆盖掉** —— 需要长期保活的话，得把 diff 收进 `tools/netsurf_patch_fetch.py` 那一类补丁流程（本轮未做，不在授权写范围内）。
