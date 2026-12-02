# 浏览器多标签页（v0.14 · 文件名沿用 v013 文档序列）

> 面向：接手改 `user/browser/` 的人。
> 一句话：**一块画布 + N 扇窗，只有激活者被绘制/被喂输入；切换=整块重绘一次。**
> 验收脚本：`tests/browsertab64_test.py`（真 QEMU + 真鼠标）。

---

## 1. 为什么要改（v0.13 的现场）

v0.13 的前端只有"一扇窗"这个假设，写在三处硬编码里：

1. `g_app`（`user/browser/vimtu_app.h`）里塞了 **URL / 标题 / 状态 / 焦点 / 插入点 /
   滚动量 / extent / caret** —— 全部只有一份；
2. `vimtu_window_create()` 只给"第一扇窗"分配 `canvas`/`primary`，第二扇窗
   `canvas = NULL` 并打 `window create secondary detached UNVERIFIED`；
3. `vimtu_window_paint()` 只画 `g_app.win`。

于是核心自己在 `target=_blank` / Ctrl+点击 时调起的第二次
`browser_window_create(BW_CREATE_TAB|BW_CREATE_FOREGROUND, …, bw, &new_bw)`
（`third_party/netsurf/desktop/browser_window.c:4368-4410`）**什么也显示不出来**。

---

## 2. 核心侧为什么**零改造**

| 需要的东西 | 核心已经给了 | 证据 |
| --- | --- | --- |
| 每窗口的渲染上下文 | `browser_window_create()` 自己 `calloc` 一个 `struct browser_window` | `browser_window.c:3103` |
| 每窗口的 JS 堆 | `js_newheap(..., &bw->jsheap)` | `browser_window.c:3184` |
| 每窗口的历史 | `browser_window_history_create(bw)` | `browser_window.c:3198` |
| 窗口身份 | `gui_window *` 指针本身就是身份，回调原样回传 | `guit->window->create(ret, existing ? existing->window : NULL, gw_flags)` `:3139-3141` |
| 销毁通知 | `guit->window->destroy(bw->window)` 在 `browser_window_destroy_internal()` 里 | `browser_window.c:1872-1875` |

所以**前端不需要任何"窗口链表"去和核心对账**：核心不会来问"你还有几扇窗"。

`vimtu_tab_new()` 用的 flags 与核心自己那条路径**完全一致**（`BW_CREATE_HISTORY |
BW_CREATE_TAB | BW_CREATE_FOREGROUND`）。注意 `BW_CREATE_HISTORY` **必须带**：
`browser_window_create()` 在既没有 `HISTORY` 也没有 `CLONE` 时会
`assert(0 && "Failed: Must have existing for history")` 并返回 `BAD_PARAMETER`
（`browser_window.c:3096-3101`）。

---

## 3. 状态分层（这是本次改动的核心）

### 3.1 `struct gui_window`（每窗口一份，定义搬到了 `vimtu_app.h`）

从 `g_app` **下沉**的字段（一个不留）：

| 字段 | 语义 | 行（`user/browser/vimtu_app.h`） |
| --- | --- | --- |
| `title[128]` | Tab 栏显示用的标题 | `:69` |
| `url[512]` | 本窗口的地址栏文本 | `:70` |
| `status[256]` | 悬停链接状态（暂未画） | `:71` |
| `scrollx/scrolly/extent_w/extent_h` | 本窗口的滚动与内容尺寸 | `:73-76` |
| `caret_x/caret_y/caret_h/caret` | 页面内文本框光标 | `:78-81` |
| `drag_status` | core_window 的拖拽状态 | `:83` |
| `focus` / `url_editing` / `url_fresh` / `addr_dirty` / `addr_caret` | 二态焦点与地址栏编辑态 | `:85-89` |
| `can_back/can_forward/can_reload/throbber` | Chrome 三个按钮的"真值" | `:92-95` |
| `sb_drag` | 正在拖竖直滚动条 | `:96` |

新增的**多标签专用**字段：

| 字段 | 作用 | 行 |
| --- | --- | --- |
| `bw` | 核心侧浏览上下文（唯一的真源） | `:54` |
| `canvas` | 恒等于 `&g_app.canvas`（共用一块画布） | `:55` |
| `last_content` | 本窗口上一次看到的 content（`render` 打点去重） | `:56` |
| `primary` | 绘制语义，恒等于 `(gw == g_app.active)` | `:57` |
| `suspended` | 非激活：不收输入、不参与重绘 | `:58` |
| `dirty` | **挂起期间**核心报过脏（切回时整块重绘一次就消化掉） | `:59` |
| `paints` | 这扇窗被画过多少帧（自证"非激活一次都没画"） | `:60` |
| `index` | Tab 序号（0 = 最左） | `:62` |
| `tab_x0/tab_x1`、`close_x0/close_x1` | Tab 主体 / `×` 的矩形（`vimtu_shell_layout()` 算） | `:65-66` |

### 3.2 `struct vimtu_app`（进程一份）

只剩：`canvas` / `canvas_ok` / `tabs[VIMTU_MAX_TABS]` / `count` / `active` /
Tab 栏几何（`tabbar_*`、`tab_new_*`、`tab_more_*`）/ `frame` / `need_paint` / `quit`。

**`g_app.bw` 和 `g_app.win` 已经彻底删除**（`grep -n "g_app\.bw" user/browser/*.c`
只剩一条注释）。需要"当前 bw"的地方统一走访问器：

```c
struct browser_window *vimtu_active_bw(void);   /* = g_app.active ? g_app.active->bw : NULL */
struct gui_window    *vimtu_active(void);
int                   vimtu_tab_index(const struct gui_window *gw);  /* 不在表里 = -1 */
```

### 3.3 为什么"每窗口"必须独立（不能共享）

* `set_url()` 会按 `url_editing && addr_dirty` 决定"要不要改写地址栏"——
  两扇窗共用一个 `url[512]` 就会互相把对方的地址栏顶掉；
* `set_title()` 会往合成器的窗口标题栏写字 —— 只有**激活者**可以写，
  否则后台 Tab 的标题会把用户正看着的那扇窗改掉；
* `can_back/forward/reload` 来自**本窗口**的 history，共用就会闪错。

---

## 4. 画布只有一块（硬约束，别再试）

* 内核单 surface 像素上限 `WL64_MAX_PIXELS64 = 524288`（2 MiB / 4 B），
  960×540 = 518400 已经贴顶；再大就 `[WL64] surface create FAILED … cap_px=524288`；
* shm 句柄只有 `SHM64_HANDLES64 = 4` 个。

所以 **每个 Tab 共享 `g_app.canvas`，切换时整块重绘**（现在的 paint 本来就是
"刷白 + 全量 redraw + 整面 flush"，代价与"内容变化"一样）。

> 顺带：这也让"内容串台"变成**可判**的事 —— 画布上永远只可能是激活 Tab 的内容。

---

## 5. Chrome 几何（Tab 栏在哪）

客户内容从 `y = VIMTU_CONTENT_Y = 25` 起（上面 25 行归合成器，画了也不上屏）：

```
 y 25 ┌──────────────────────────────────────────────────────────────┐
      │  Tab 栏（22 px）： [Tab0] [Tab1] …                    [+]    │   ← v0.14 新增
 y 47 ├──────────────────────────────────────────────────────────────┤
      │ 工具条（22 px）： ← → ↻  [ 地址栏 ………………………………… ]   ⋯   │
 y 69 ├──────────────────────────────────────────────────────────────┤
      │ 页面区（471 px，VIMTU_PAGE_Y = 69，未变）                     │
 y540 └──────────────────────────────────────────────────────────────┘
```

* `VIMTU_PAGE_Y = 69` **没有改** —— 页面区起点是已冻结的口径
  （`tests/browserkbd64_test.py` 的 `PLOT_PAGE_ORIGIN_Y = 69`），动它等于推翻键盘验收；
* 工具条那 22 px 装得下原来的图标：`icon_reload` 的纵向跨度是 `cy±9 = 18 px`，
  `cy = 47 + 22/2 = 58` → 49..66，全在 [47,69) 里；
* 地址栏矩形：`x ∈ [140, 908)`、`y ∈ [49, 67)`（高 18 px，白底 + 1 px 边 + 光标竖线）。

### 5.1 Tab 栏布局算法（唯一真源：`vimtu_shell_layout()`）

```
TAB_PAD_X=4  TAB_GAP=4  TAB_MIN_W=80  TAB_MAX_W=200  TAB_NEW_W=24  TAB_MORE_W=24  TAB_CLOSE_W=14
region_x1 = 960 - 4 - 24 - 4 = 928            # "+" 固定在右端
avail     = region_x1 - TAB_PAD_X = 924
n_vis     = count
tab_w     = clamp(avail/n_vis - TAB_GAP, 80, 200)
tab[i]    = x0 = 4 + i*(tab_w+4), x1 = x0 + tab_w
close     = [x1-18, x1-4)（宽 14，y 方向在 Tab 里居中，高 14）
```

* 连 `TAB_MIN_W` 都放不下时**少画一个**，末尾留 24 px 画 `…`，并打
  `[BROWSER] tab overflow shown=N hidden=M`（**被省略的 Tab 的 `tab_x0` 置 -1**，
  绘制与命中都跳过它）；
* 现在 `VIMTU_MAX_TABS = 16`，而 924 px 最多塞 11 个 80 px 的 Tab ——
  **12 个以上就会真的触发省略**，这条路径不是死代码。

### 5.2 打点（验收算点击坐标就靠这两条，**不许盲点**）

```
[BROWSER] tab bar x0=%d y0=%d w=%d h=%d plus_x0=%d plus_y0=%d plus_w=%d plus_h=%d
[BROWSER] tab rect idx=%d x0=%d y0=%d w=%d h=%d close_x0=%d close_y0=%d close_w=%d close_h=%d
```

* 坐标都是**画布坐标**；本 surface 的 seat 事件坐标（`se->sx/sy`，已含合成器 25 行偏移）
  与画布坐标同一口径，所以点击可以直接用；
* 屏幕坐标换算：`screen_x = page.x0 + canvas_x`，
  `screen_y = (page.y0 − 69) + canvas_y`（`page rect` 是页面区在屏幕上的原点）；
* 打印时机：启动、`tab new`、`tab close`、`tab switch` 之后各一次
  （`vimtu_shell_log_tabs()`，实现见 `vimtu_shell.c`，调用点在 `vimtu_table.c`）。

### 5.3 命中顺序（`vimtu_shell_click()`）

```
y < chrome_top(25)                     -> 不吃（标题栏归合成器）
y < TAB_ROW_Y0(47)：                   ① Tab 栏
    a. "+" 矩形                           -> vimtu_tab_new(NULL)                [BROWSER] chrome tab-new click
    b. 逐个可见 Tab（左->右）：
         × 矩形（先判，它压在右上角）      -> vimtu_tab_close(gw)                [BROWSER] chrome tab-close click idx=
         Tab 主体且不是 active             -> vimtu_tab_select(gw)               [BROWSER] chrome tab-switch click idx=
         Tab 主体且是 active               -> 吃掉，无动作
    c. 其它                             -> 吃掉，打 chrome tabbar click … no-hit
y ∈ [47,69)：                          ② 工具条
    后退 / 前进 / 刷新（x 分三段，各 44 px）  -> vimtu_window_{back,forward,reload}
    x >= 960-44（"⋯"）                       -> UNVERIFIED（菜单没做）
    地址栏矩形                                -> vimtu_focus_set(ADDR,"click-addr")
```

---

## 6. 打点契约（逐条）

| 打点 | 何时打 | 实现位置 |
| --- | --- | --- |
| `[BROWSER] tab bar x0=.. y0=.. w=.. h=.. plus_x0=.. plus_y0=.. plus_w=.. plus_h=..` | 启动 / new / close / switch | `vimtu_shell.c` `vimtu_shell_log_tabs()` |
| `[BROWSER] tab rect idx=.. x0=.. y0=.. w=.. h=.. close_x0=.. close_y0=.. close_w=.. close_h=..` | 同上（每个可见 Tab 一条） | 同上 |
| `[BROWSER] tab overflow shown=%d hidden=%d` | 只有真的省略了才打 | 同上 |
| `[BROWSER] tab new n=%d active=%d` | 每次 `gui_window->create` 入表后（`n` = 表里总数，`active` = 新窗的 index） | `vimtu_table.c` `vimtu_window_create()` |
| `[BROWSER] tab close n=%d idx=%d` | `gui_window->destroy` 摘表后（`n` = **剩余**数，`idx` = 被关的序号，摘之前算） | `vimtu_table.c` `vimtu_window_destroy()` |
| `[BROWSER] tab close last n=%d idx=%d -> new blank tab` | 关掉最后一个 Tab 时（见 §7.3） | `vimtu_table.c` `vimtu_tab_close()` |
| `[BROWSER] tab switch from=%d to=%d n=%d` | 每次真的换激活者（`from` 在启动那一扇为 -1） | `vimtu_table.c` `vimtu_tab_select()` |
| `[BROWSER] tab suspend idx=%d reason=switch` | 旧激活者被挂起（用户切换 / 新 Tab 前台） | 同上 |
| `[BROWSER] tab suspend idx=%d reason=background` | 新 Tab 以**后台**身份创建（不带 FOREGROUND） | `vimtu_table.c` `vimtu_window_create()` |
| `[BROWSER] tab resume idx=%d` | 新激活者开始接收输入/绘制 | `vimtu_tab_select()` / `vimtu_window_destroy()` |
| `[BROWSER] paint idx=%d active=%d` | 前 12 帧，每帧一条（`idx` 恒等于 `active`） | `vimtu_table.c` `vimtu_window_paint()` |
| `[BROWSER] paint counts idx=%d paints=%u` | 切换 / 关闭时（自证非激活 Tab 的计数不涨） | `vimtu_tab_select()` / `vimtu_window_destroy()` |
| `[BROWSER] render boxes=%u flex=%u inline_flex=%u extents=%d,%d tab=%d` | 某个 Tab 的 content 变了（每 Tab 各自去重）/ 切回来强制重打 | `vimtu_main.c` `check_render()` |
| `[BROWSER] focus addr\|page reason=…` | 焦点迁移；Tab 切回来时多一个 `reason=switch`（**只打点，不改状态**） | `vimtu_main.c` `vimtu_focus_set()` / `vimtu_focus_log()` |

**`render` 的格式只追加、没改前缀**：`tests/browserkbd64_test.py` 的
`RE_RENDER = \[BROWSER\] render boxes=(\d+)[^\r\n]*` 照样匹配，`tab=` 是新增字段。

---

## 7. 悬挂 / 切换 / 重绘

### 7.1 规则

| 行为 | 激活 Tab | 非激活 Tab |
| --- | --- | --- |
| 鼠标事件 | 全部转给核心 | **收不到**（只有一扇 surface，事件只投给命中窗口；语义上 active） |
| 键盘事件 | `focus` 决定进地址栏还是页面 | **一次都不调** `browser_window_key_press` |
| `invalidate` / `set_scroll` / `set_title` / `set_status` / `place_caret` / `event` | `g_app.need_paint = true` | `gw->dirty = true`（**不画**） |
| 绘制 | 唯一的绘制对象 | **零帧** |

### 7.2 "非激活一次 redraw 都不调"的自证

三个独立证据，任何一个都能单独判案：

1. `vimtu_window_paint()` 开头就是 `gw = g_app.active`，并且对
   `suspended || !primary` 直接 `paint skip` 返回；
2. 每帧打 `[BROWSER] paint idx=%d active=%d`（前 12 帧）→ 验收断言 **不存在**
   `idx != active` 的行；
3. 切换/关闭时打每个 Tab 的 `[BROWSER] paint counts idx=%d paints=%u` →
   非激活 Tab 的 `paints` 在两次切换之间**不许增长**。

### 7.3 切换与关闭的语义

* `vimtu_tab_select(gw)`：旧 active → `suspended=1, primary=0`（打 suspend + counts），
  新 active → `suspended=0, primary=1, dirty=0`，打 switch/resume/focus(switch)/counts，
  然后 `need_paint=1`。**只在下一帧画一次**（不做"为了看起来流畅每帧画所有 Tab"）。
* `vimtu_tab_close(gw)`：走 `browser_window_destroy(gw->bw)`，真正的摘表在
  `vimtu_window_destroy()` 回调里；若关的是 active，激活权交给"同一位置上还活着的那扇"
  （没有就留空，主循环与 paint 都保证 `active == NULL` 安全）。
* **关掉最后一个 Tab**（实现选择，验收按它断言）：**浏览器不退出**，而是
  **先新建一张空白 Tab、再关掉这一扇**（顺序不能反：在 `destroy` 回调里创窗口会重入
  core 的销毁路径 `browser_window.c:1872-1875`）。打点：
  `[BROWSER] tab close last n=%d idx=%d -> new blank tab` 之后再出现 `tab new`。
* Tab 表满（`VIMTU_MAX_TABS = 16`）：仍然返回一个**合法的** `gui_window`
  （核心要求非 NULL，否则 `BAD_PARAMETER` 会把新页丢掉），但它不进 Tab 栏、
  永远不会被激活/绘制，打 `[BROWSER] tab full n=%d window detached UNVERIFIED`。

---

## 8. 已知限制（不假装做了）

1. **一个 surface**：所有 Tab 共用 960×540 画布，切换靠整块重绘；没有跨 Tab 的滚动动画。
2. **Tab 栏没有悬停高亮、没有拖拽重排、没有"⋯"菜单**（`…`/`⋯` 打 UNVERIFIED）。
3. **省略的 Tab 点不到**（只在 Tab 栏不可见；它能通过切换/关闭别人重新露出来）。
   `tab overflow` 打点会明说 `shown/hidden`。
4. **地址栏那一行被压到 22 px**，地址栏内框 18 px 高；超长 URL 仍然只做右侧截断
   （已知简化，与 v0.13 相同）。
5. **没有"新建 Tab 直接用 /etc/browser.home"**：`+` 建的是真正的空白页（`url = NULL`），
   用户直接打字即可。
6. `paints` 计数是 `unsigned`，永不重置（长跑溢出要 ~40 亿帧，不影响判据）。
7. JS `window.open()` / 弹窗：核心会给 `BW_CREATE_TAB`（或 UNVERIFIABLE），
   走同一条 `vimtu_window_create`，于是与 `target=_blank` 表现一致（会成为新 Tab）。

---

## 9. 验收映射（`tests/browsertab64_test.py`）

| 判据 | 依赖的打点 | 未实现时的行为 |
| --- | --- | --- |
| T0a 首页排出 | `render` | 环境问题 → rc=2 |
| T1a 启动 1 个 Tab | `tab new n=1 active=0` | UNVERIFIED（rc=2） |
| T1b tab 栏几何有效 | `tab bar` / `tab rect` | UNVERIFIED（rc=2） |
| T1c page rect 真值 | `page rect` | UNVERIFIED（rc=2） |
| T2a 点 `+` → 第 2 个 Tab | `tab new n=2 active=1` | **FAIL**（点得准、打点也在，还是没建 → 真 bug） |
| T2b 旧 Tab 被挂起 | `tab suspend … reason=switch` | FAIL |
| T3a 第二个 Tab 有自己的 render | `render … tab=1` | UNVERIFIED |
| T3b 两个 Tab extents 不同 | 同上 | UNVERIFIED |
| T4a 切回 Tab0 | `tab switch from=1 to=0 n=2` | UNVERIFIED |
| T4b 切回后重打 Tab0 的 render | `render … tab=0` | FAIL（切换发生了但没有内容事实） |
| T5 只画激活 Tab | `paint idx=/active=` | UNVERIFIED / FAIL（有 `idx≠active` 就是真 bug） |
| T6a 点 `×` 关一个 | `tab close n=1 idx=…` | UNVERIFIED |
| T6b/T9 无 PANIC | 全文 grep | FAIL |
| T7a 关最后一个不退出 | `tab close last` + `tab new` | UNVERIFIED |
| T7b 之后仍出帧 | `paint frame=` | FAIL |
| T8a 非激活 Tab 不接收键盘 | `addr key` / `page key` | UNVERIFIED（前提拿不到时） |
| T10 无 surface 耗尽 | `[WL64] surface create FAILED` / `surfmap FAILED` | FAIL |

**纪律**：拿不到坐标 / 新打点缺失 → 该条 UNVERIFIED（整脚本 rc=2），
既不算 PASS，也不据此判 FAIL。
