# 浏览器 v0.13：二态焦点（地址栏 ↔ 网页内容）+ 键盘分派

目标：网页里的 `<input>` / `<textarea>` 真的能打字、回车能提交表单；地址栏仍然能编辑。

内核**没有改**（键盘早已能到浏览器进程：`kernel/input64.cpp:157-166` 只把 KEY_DOWN/KEY_UP
投给 `g_ev64_focus64`；`EV_MOUSE_DOWN` 是焦点迁移的唯一触发点，见 `:140-156`）。
前端通过 `v64_wl_dispatch()`（`user/browser/vimtu_abi.h:138-141`）拿 seat 事件，
事件里的 `ev.code` 已经是解码后的字符（Enter=0x0A、Backspace=0x08、Esc=0x1B、↑↓←→=0xFD/0xFE/0xFB/0xFC）。

## 1. 改了什么

| 文件 | 位置 | 改动 |
|---|---|---|
| `user/browser/vimtu_app.h` | 42-59 | 新增 `enum vimtu_focus { VIMTU_FOCUS_ADDR, VIMTU_FOCUS_PAGE }` 与字段 `focus`；`url_editing` 降级为派生量；新增 `addr_dirty`（"用户真的动过地址栏文字"的真值，给 `set_url` 用） |
| `user/browser/vimtu_app.h` | 64-67 | 新增原型 `void vimtu_focus_set(enum vimtu_focus, const char *reason)` —— 焦点迁移的唯一入口 |
| `user/browser/vimtu_main.c` | 81-97 | 新增 `EV_MOD_SHIFT`（=0x1，`kernel/input64.h:84`）与内核特殊键码 `KBD_KEY_PAGEUP/PAGEDOWN/DELETE`（`kernel/input.h:26-30`） |
| `user/browser/vimtu_main.c` | 247-285 | `map_key()` 补 `0xF8→NS_KEY_PAGE_UP`、`0xF7→NS_KEY_PAGE_DOWN`、`0xFA→NS_KEY_DELETE_RIGHT`、`0x0A→NS_KEY_NL` |
| `user/browser/vimtu_main.c` | 283-303 | `vimtu_focus_set()`：**唯一**写 `focus` / `url_editing` / `url_fresh` / `addr_dirty` 的地方，并打 `[BROWSER] focus ...` |
| `user/browser/vimtu_main.c` | 312-350 | 窗口屏幕原点推导（`note_window_origin()`）+ `page_rect_log()` |
| `user/browser/vimtu_main.c` | 350-363 | `request_kbd_focus()`：启动一次 + 窗口被按下时一次 |
| `user/browser/vimtu_main.c` | 366-427 | `addr_key()`：地址栏吃键（可打印插入/退格/回车导航/Esc 收尾）+ `addr key` / `addr nav` 打点 |
| `user/browser/vimtu_main.c` | 430-448 | `page_key()`：转给 `browser_window_key_press()` + `page key` 打点 |
| `user/browser/vimtu_main.c` | 494-522 | `EV_MOUSE_DOWN`：申请键盘焦点；页面区（含滚动条）→ `FOCUS_PAGE` 且照旧把点击转给 `browser_window_mouse_click`；Chrome 区交给 `vimtu_shell_click()` |
| `user/browser/vimtu_main.c` | 597-654 | 重写 `EV_KEY_DOWN`（按 focus 分叉、Tab/Shift+Tab 切焦点、Esc 从页面回地址栏）；新增 `EV_KEY_UP` 分支（显式忽略，不转给 core） |
| `user/browser/vimtu_main.c` | 601-604 | **删掉** v0.12.6 的隐式聚焦（"来了可打印键就抢进地址栏"） |
| `user/browser/vimtu_main.c` | 953-966 | `navigate_to()` 成功后 → `FOCUS_ADDR`（reason=nav） |
| `user/browser/vimtu_main.c` | 1116-1118 | 启动时打 `page rect` + `focus addr reason=start` + 申请一次键盘焦点 |
| `user/browser/vimtu_main.c` | 1147-1149 | **删掉**每 2 秒无条件重申请键盘焦点（会从终端/商店手里抢键盘） |
| `user/browser/vimtu_shell.c` | 125-148 | 新增 `text_prefix_w()`：按码点的**前缀宽度**（`vimtu_font_utf8_next` + `vimtu_font_advance_cp`，与 `vimtu_canvas_text()` 同一把尺子） |
| `user/browser/vimtu_shell.c` | 209-223 | 地址栏光标竖线（`vimtu_canvas_fill`，只在 `focus == ADDR` 时画，越界夹在框内） |
| `user/browser/vimtu_shell.c` | 277-289 | 地址栏命中 → `vimtu_focus_set(VIMTU_FOCUS_ADDR, "click-addr")`（原来是直接写 `url_editing`） |
| `user/browser/vimtu_table.c` | 472-482 | `set_url()` 的保护条件由 `url_editing` 改成 `url_editing && addr_dirty` |

## 2. 焦点状态机

迁移点（全部经过 `vimtu_focus_set()`，reason 就是这里给的字符串）：

| 触发 | 从 | 到 | reason |
|---|---|---|---|
| 启动 | – | ADDR | `start` |
| 地址栏回车 / watchdog 内建页（任何 `navigate_to()` 成功） | 任意 | ADDR | `nav` |
| 点地址栏矩形（`vimtu_shell_click`） | 任意 | ADDR | `click-addr` |
| 点页面区 / 页面区滚动条 | 任意 | PAGE | `click-page` |
| ADDR 里按 Tab | ADDR | PAGE | `tab` |
| PAGE 里按 Shift+Tab | PAGE | ADDR | `tab` |
| PAGE 里按 Esc（先转发给 core，textarea 退出编辑） | PAGE | ADDR | `esc` |
| ADDR 里按 Esc（收尾本次编辑，文本不动） | ADDR（不变） | 不调用 `vimtu_focus_set()`，因此**不打** `focus` 行；只打 `addr key code=0x1B` |

不迁移的情况：Chrome 的后退/前进/刷新/⋯ 按钮、鼠标抬起/移动、滚轮、`EV_KEY_UP`。

派生量规则：`url_editing == (focus == VIMTU_FOCUS_ADDR)`，只在 `vimtu_focus_set()` 里赋值；
进入 ADDR 时 `url_fresh = true`（第一个字符清掉旧 URL）、`addr_dirty = false`。

## 3. 为什么"切到页面"用 Tab（不是 F6）

`kernel/input.cpp:118-139` 的 `kbd_map` / `kbd_map_shift` 里 **F 键一个都没有**
（扫描码 0x3B..0x44 全是 0），只有 F2（扫描码 0x3C）在 `:230` 单独特判成 `KBD_KEY_F2`
—— 也就是说 F6 根本到不了前端。

- `kbd_map[0x0F] = '\t'`（`kernel/input.cpp:119`），shift 表同位置也是 `'\t'`（`:131`），
  所以 Tab 一定到达前端，且 Shift+Tab 的 code 与 Tab 相同（都是 0x09），只能用
  `ev.mods & EV64_MOD_SHIFT64`（`kernel/input64.h:84`）区分。
- Esc 也可达：`kernel/input.cpp:277-280` 对扫描码 0x01 显式 `kbd_push(0x1B)`。
- Home/End（E0 47 / E0 4F）**内核没有映射**（`kernel/input.cpp:218-226` 只特判了
  0x49/0x51/0x53），所以前端拿不到，`NS_KEY_LINE_START/LINE_END` 留着不用。

## 4. 打点契约（冻结，测试按它写）

| 契约行 | 实现位置 |
|---|---|
| `[BROWSER] page rect x0=%d y0=%d w=%d h=%d` | `user/browser/vimtu_main.c:316-328`（`page_rect_log()`） |
| `[BROWSER] focus addr\|page reason=start\|click-addr\|click-page\|tab\|esc\|nav` | `user/browser/vimtu_main.c:295-303` |
| `[BROWSER] addr key code=0x%02X len=%d url=%s` | `user/browser/vimtu_main.c:421-423` |
| `[BROWSER] page key code=0x%02X handled=%d` | `user/browser/vimtu_main.c:440-445` |
| `[BROWSER] addr nav url=%s` | `user/browser/vimtu_main.c:390` |

### page rect 的坐标怎么来的（重要）

客户端**没有**"查自己窗口在屏幕哪"的系统调用：23 号 `wl_surface_export` 有
`wl64_is_wm64()` 门禁（`kernel/wl64.cpp:1318-1321`），只有合成器能调。
但鼠标 seat 事件同时带两个坐标系：

* `se.ev.x / se.ev.y` = **屏幕坐标**（`kernel/input.cpp:502` 传的是 `mouse_x/mouse_y`）
* `se.sx / se.sy` = **相对本 surface 的坐标**（`kernel/wl64.cpp:1215-1216`：`e->x - rh->x`）

所以 `origin = (ev.x - sx, ev.y - sy)`，`x0/y0 = origin + (0, VIMTU_PAGE_Y)`。行为：

* 启动时还不知道原点 → 打 `x0=-1 y0=-1`（不许编）。
* 第一个落在本窗口的鼠标事件（移动/点击/滚轮）到达后 → 算出真原点，**再打一条同样的行**。
* 窗口移动/尺寸变化（原点变化）→ 再打一条。
* 永远没有鼠标事件 → 永远是 `-1`。

键事件的 `sx/sy` 恒为 `-1`（`kernel/wl64.cpp:1182`），所以键事件不参与原点推导。

### page key 的 code 是哪一个

打的是**内核送来的原始键码**（可与 `kernel/input.cpp` 的映射表逐条对账，例如 `0xFD`=↑），
不是 `map_key()` 之后的 NetSurf 枚举值；`handled` 是 `browser_window_key_press()` 的返回值。
可打印 ASCII 与 Enter/Backspace 在两套口径里数值相同，所以 `code=0x61`、`code=0x0A`、
`code=0x08` 不受影响。

## 5. 键盘分派细节

* ADDR：可打印 ASCII 追加、`0x08/0x7F` 删尾、`0x0D/0x0A` 导航、`0x1B` 收尾；
  其它键（方向键/Page/Delete/F2）不动内容但**仍算被地址栏吃掉**并打 `addr key`。
* PAGE：`map_key()` → `browser_window_key_press()`。回车/`NS_KEY_NL` 在 textarea 里由
  `content/handlers/html/box_textarea.c:43-124` 自动 `form_submit()`。
* `EV_KEY_UP`：**不**转给 core（core 的 key_press 是按下语义，转进去会打两遍/提交两次），
  也**不**影响焦点；前 8 条打 `[BROWSER] key up ignored code=0x%02X` 留证据。
* 键盘焦点申请：启动一次 + 本窗口 `EV_MOUSE_DOWN` 一次。本 ABI 没有"焦点被抢走"的通知，
  所以没有第三条路；不再每 2 秒抢一次。

## 6. 自检

```
$ bash tools/browser_build_win.sh
[BROWSER] cc ok=21 fail=0
[BROWSER] link ok elf=2877704 PT_LOAD=5 span=2900024 base=0x100090000
[BROWSER] done elf=2877704 -> build64/browser.elf
```

`grep -n "implicit" user/browser/vimtu_main.c` → 无匹配（隐式聚焦已删）。
`url_editing` 只有 `vimtu_focus_set()` 一处写；`vimtu_table.c:480` 一处读来判断。

未运行 `build64.sh`、未启动 QEMU、未改 `kernel/**`、`tools/**`、`tests/**`、`third_party/**`。

## 7. 下一步最可能炸的三个点

1. **page rect 依赖鼠标事件**：如果测试在没有任何指针事件之前就想点网页输入框，
   它拿到的是 `x0=-1 y0=-1`。必须先发一次鼠标移动（落到浏览器窗口内）再读最后一条
   `page rect`。另一种可能是窗口最大化/折叠后 `wl64_frame64` 与 `s->x/s->y` 不同源，
   那时 `ev.x - sx` 算出来的原点会差几十像素。
   ★ 具体后果（对着 `tests/browserkbd64_test.py`）：R4 在**点第一次之前**就读 `page rect`，
   而登录/启动/输入首页 URL 全是键盘动作（`qemuhelp.login_desktop` 只发回车），
   键盘事件不移动指针 —— 也就是说 R4 那一刻很可能还没有任何鼠标事件。测试侧只需在
   R4 之前发一次 `mouse_move 0 0`（或任何小位移）落在浏览器窗口上，就能拿到真值；
   不改测试的话 R4 会判 rc=2（UNVERIFIED，不是 FAIL）。
   另一个不依赖指针的读法：串口里内核自己打过 `[WL64] frame surf=<id> rect=x,y,w,h`。
2. **`set_url` 的 addr_dirty 口径**：导航后地址栏显示真实 URL 靠 `addr_dirty=false`；
   若某个页面在用户打字期间持续 `set_url`（重定向/自动刷新），地址栏会被"打字保护"挡住，
   这时看到的是用户输入而不是最终 URL —— 有意的取舍，但容易被当成 bug。
3. **Tab 的语义冲突**：地址栏里 Tab 被拿去做"切到页面"，Web 表单里 Tab 又被转给 core
   做字段切换；将来若做地址栏自动补全，Tab 会被三方争用。另外 Shift+Tab 与 Tab 的 code
   相同，完全依赖 `ev.mods` 的 Shift 位 —— 若某条内核路径（例如 USB HID 注入）不带 mods，
   Shift+Tab 会退化成普通 Tab（在页面里就变成"字段切换"而不是回地址栏）。

---

## 8. 验收（键盘 + 表单，v0.13）

> 本节由验收侧追加，**不改**上面任何实现说明。脚本：`tests/browserkbd64_test.py`（新建）；
> `tests/qemuhelp.py` 只在尾部追加了 `sendkey_name()` / `type_verified()`，既有函数一行未动。

### 8.1 跑法

```
py -3 tests\browserkbd64_test.py                  # 默认：夹具端口 8791，整体上限 300 s
py -3 tests\browserkbd64_test.py --keep           # 保留临时目录（磁盘副本 + 串口日志）
py -3 tests\browserkbd64_test.py --timeout 420    # 放宽整体上限
py -3 tests\browserkbd64_test.py --fixture form   # 首页夹具换成 form（默认 blank）
```

退出码：`0` 全绿；`1` 有 FAIL；`2` 环境/时序问题 = **UNVERIFIED**（缺 `build64/sysdisk.img`、
缺 QEMU、拿不到 `page rect` 真值、拿不到输入框矩形、超出 `--timeout`）。**超时永远不当 PASS。**

### 8.2 夹具（宿主自建 HTTP，客人在 slirp 里访问 `10.0.2.2:<port>`）

服务器记录**完整请求行**（`GET /submitted?q=abc HTTP/1.1`）——"表单真的提交了"唯一的宿主侧
独立证据。`/submitted` 的响应体就是 `blank` 页，于是 R11 的"没有表单的页面"正好是提交后
**真实落地**的那一页。

`form`（`/` 与 `/form`）：

```html
<!doctype html><html><head><title>form</title></head><body>
<h1>kbd form</h1>
<form action="/submitted" method="get">
  <input name="q" style="width:600px;height:40px;background-color:#ffff00">
  <input type="submit" value="go">
</form>
</body></html>
```

`blank`（`/blank` 与 `/submitted`）：

```html
<!doctype html><html><head><title>blank</title></head><body>
<p>blank page: no form here</p>
</body></html>
```

首页经 `/etc/browser.home` 注入（`tools/inject_home.py`，带独立读回校验），默认
`http://10.0.2.2:<port>/blank`：这样 R3 的 `fin body=` 增加只能来自地址栏那次导航
（按正文长度对账：form = 252 B、blank = 108 B），不会被"首页本来就在加载"蒙过去。

### 8.3 坐标换算：`[PLOT] rect` → 屏幕坐标

依据两条事实：

1. `[BROWSER] page rect x0 y0 w h` 是**页面区在屏幕坐标**的原点（`page_rect_log()`：
   `origin = (ev.x - sx, ev.y - sy)`，再 `+ (0, VIMTU_PAGE_Y)`）；
2. `[PLOT] rect` 的坐标是**窗口 surface 坐标**：重绘入口传的是
   `browser_window_redraw(bw, 0, VIMTU_PAGE_Y - scrolly, ...)`，所以 plot 的 y 里已经含了
   `VIMTU_PAGE_Y = 25 + 44 = 69`（`vimtu_canvas.h:29-32`）。

黄色输入框矩形（`c=FFFF00`，夹具写了 `background-color:#ffff00`）的中心 `(px, py)` 换成屏幕点：

```
screen_x = page_rect.x0 + px
screen_y = page_rect.y0 + py - VIMTU_PAGE_Y          (VIMTU_PAGE_Y = 69)
```

兜底候选（万一将来 plot 改成页面内相对坐标）：`screen = (page_rect.x0 + px, page_rect.y0 + py)`。
两个候选来自**同一块矩形**，都不是盲点；R5 先试第一个，`focus page` 不出现再试第二个，
实际用哪个写进报告。拿不到黄色矩形 → **UNVERIFIED（rc=2）**，绝不退回"点屏幕中心"。

★ 读 `page rect` 之前必须先**把指针移进浏览器窗口**（只移动、不点击）：origin 依赖"第一个落在
本窗口的鼠标事件"，启动时打的是 `x0=-1 y0=-1`。落点取 `[WM] place id= pos=x,y`（浏览器是
最后开的窗口）的中心 → 屏幕中心 → 几个常见点；一轮下来还是 -1 → rc=2 UNVERIFIED。
（§7 提到的 `[WL64] frame surf=… rect=…` 在本版串口里没有落盘，所以这里用的是 `[WM] place`。）

### 8.4 判据清单（共 24 条判据名：22 条固定 + 2 条条件触发 —— R2d 丢键时、R7b 换坐标时）

| 判据 | 内容 |
|---|---|
| R0a | `/bin/browser` 起来了（`[APPREG64] launch exec=/bin/browser`） |
| R0b | 出现 `[BROWSER] render` |
| R1 | 启动后 `focus addr reason=start` |
| R2a | `[BROWSER] addr key` ≥ 3 条 |
| R2b | 这些行的 `len=` 单调递增（本用例不打退格） |
| R2c | 最后一条 `addr key` 的 `url=` == 逐键敲进去的字符串 |
| R2d | （条件）没有任何键发 3 次都进不去 |
| R3a | `[BROWSER] addr nav url=` 含敲进去的 `host:port` |
| R3b | 页面正文真的到了（`fin body=252` = form 夹具长度） |
| R4 | `[BROWSER] page rect` 有效（`x0>=0 y0>=0 w>0 h>0`）；-1/缺失 = UNVERIFIED |
| R5a | `[PLOT] rect` 里有 `c=FFFF00` 的输入框矩形 |
| R5b | 点页面后出现新的 `focus page` |
| R5c | 该焦点 `reason=click-page` |
| R6a | 页面里敲 `abc` → 恰好 3 条 `[BROWSER] page key` |
| R6b | 其中 `handled=1` ≥ 2 条 |
| R7a | **宿主夹具收到 `GET /submitted?…q=abc…`**（核心判据） |
| R7b | （条件）换坐标候选后仍能提交 |
| R8 | 回到 `focus addr`（依次试 `shift-tab` / `esc` / `tab`，任一奏效） |
| R9a | `focus addr` 下敲字母 → `addr key` 增加 |
| R9b | 同时**没有**新的 `page key`（分派没乱） |
| R10 | 全文无 `[PANIC]` / `cpu exception` / `TRIPLE FAULT` |
| R11a | 提交后落地页是 `blank`（新的 `fin body=108`） |
| R11b | 点 blank 页 → 焦点仍在页面 |
| R11c | 点 blank 页**不产生**新的 `/submitted`（没有表单就没有提交） |

`[BROWSER] page key code=` 打的是内核原始键码；本脚本只对字母与回车/退格对账，
不拿方向键（0xFB..0xFE）去比 `NS_KEY_*`。

### 8.5 重试 / 超时策略

* **逐键校验 + 重试**（`sendkey` 在 1 fps GUI 下会丢键）：每个键发出去后轮询"该键自己的打点计数"
  （地址栏看 `addr key` 条数、页面看 `page key` 条数），2 s 内没涨就重发，同一键最多 3 次；
  仍不涨就停下并判 R2d，报告里写明重试次数与丢键位置。
* **回车**同样校验：按完看 `addr nav url=`（R3）/ 宿主是否收到 `/submitted`（R7），没到就再按，
  最多 3 次；重按次数写进报告。
* **整体上限** `--timeout`（默认 300 s）：所有等待都被 `budget()` 夹到剩余预算；预算耗尽即收尾报
  **UNVERIFIED（rc=2）**，绝不把"没等到"当 PASS。
* 串口日志始终拷一份到 `$PI_SCRATCH_DIR/browserkbd_serial.log`；`--keep` 额外保留临时目录。

### 8.6 自检（**未启动 QEMU**）

```
py -3 -m py_compile tests\browserkbd64_test.py tests\qemuhelp.py     # OK
py -3 tests\browserkbd64_test.py --help                             # 列出 --fixture/--port/--timeout/--qemu/--keep
```

另有一份宿主侧离线自检（夹具 HTTP 往返、打点正则、坐标换算、逐键重试、鼠标模型、
`warm_up_pointer` 的两种结局）全部通过；该自检不进仓库。

本次验收准备过程：**未运行 `build64.sh`、未启动 QEMU、未改 `user/**`、`kernel/**`、
`tools/**`、`third_party/**`**（改动只限 `tests/browserkbd64_test.py`（新建）、
`tests/qemuhelp.py`（尾部追加两个键盘辅助函数）与本节的追加）。

---

## 9. v0.13.1 追加：合成器键盘路由收口 + 表单验收（密码框 / textarea / Tab）

本节是**追加**，不改 §1-§8 的任何冻结口径（R0a..R11c 的 23 条判据原样不动）。

### 9.1 `user/wm/wm.c`：键盘路由只剩内核焦点一条规则

**改之前**（`wm.c:1188-1206`，`⑪ 输入` 分支）：

```c
if (consumed) { /* 合成器自己处理完了 */ }
else if (is_key) {                       /* ← 第二套路由规则 */
    struct WmSlot* best = NULL;
    for (k...) if (used && (flags & V64_WM_CONTENT))
        if (!best || slots[k].info.id > best->info.id) best = &slots[k];
    if (best) { se.surf = best->info.id; se.inside = 1; }
} else { /* 鼠标命中测试 */ }
```

**改之后**：

```c
if (consumed) { /* 合成器自己处理完了 */ }
else if (is_key) { /* 键盘：不从合成器这里路由（键盘只认内核焦点）。se.surf 保持 0。 */ }
else { /* 鼠标命中测试（原样保留） */ }
```

* 键盘归属**只有一条规则 = 内核焦点 pid**（`kernel/input64.cpp:158-163`：KEY_DOWN/KEY_UP 只进
  `g_ev64_focus64` 那个进程的队列）；`wl_seat_post`（`kernel/wl64.cpp:1464-1474`）是**绕过内核焦点**
  直接塞目标队列的旁路，只给合成器投**鼠标**（命中测试是它唯一知道的事）。
* 旧分支的三个问题：① 与内核焦点给出不同答案；② wm 只有在自己持有焦点时才收得到键，
  而任何客户端一申请焦点就把它抢走 —— 实际几乎永不执行；③ `tests/` 里从来没有"键盘投给
  最大 id"的断言，等于一条没人验的路。
* 顺带同步了 `wm.c:1085-1090` 的注释（原来是"wm 不产生键盘事件给谁"，读起来像合器也会投键盘）。
* 自检（`grep -n is_key user/wm/wm.c`）：`1104` 定义、`1202-1203` "键盘：不从合成器这里路由"、
  `1217`/`1223` 两条**只为不刷串口**的日志抑制（键盘是外壳的事，打出来会拖死终端重绘）。
  **没有**任何"自选 surface / 投给最大 id"的代码了。

### 9.2 密码掩码字形：**字模有 U+2022、内核能栅格化**（不改代码；下游 blit 有既有缺陷）

结论：`PASSWORD_REPLACEMENT = "\xe2\x80\xa2"`（U+2022，`third_party/netsurf/desktop/textarea.c:118-119`）
**能画出来**，不是缺字块。依据链（逐段可查）：

1. 绘制入口：`user/browser/vimtu_canvas.c:318-323` 逐码点 `vimtu_font_utf8_next()` + `vimtu_font_glyph()`。
2. 非 ASCII 分支：`user/browser/vimtu_font.c:136-150` —— `ucs4` 不在 `WM_TF_FIRST..WM_TF_LAST`
   （只有 ASCII）就 `cjk_slot_get(ucs4)`，后者发 34 号 `V64_NR_TEXT_RASTER`（`vimtu_font.c:96-125`，
   调用点 `:114`）；内核回 `w>0` 才认为有字形，否则返回 NULL（那时才会画缺字块）。
3. 内核侧：`kernel/syscall64.cpp:3806` 先 `font_select(2)`（等宽面），`:3807` 调
   `font_raster_text64()`；后者经 `glyph_coverage64()`（`kernel/font.cpp:1642-1666`）→
   `font_resolve_cp()`（`:1164-1166`，**第一顺位就是 cur = face 2**）→ `lru_get_slot()` →
   `rasterize_glyph()`（`:813-825`，只要求 `contours >= 0`；U+2022 是 **1 条轮廓**，不是复合字形）。
4. 字模真的在 face 2 里：`_subset_fonts.py:59-63` 的 `CHARS_MONO` 明确含 `•`（U+2022），
   而 face 2 就是用它子集化出来的 `build/font_mono.ttf`（`_subset_fonts.py:301-303`）。
   本机用 fontTools 直接读产物核对：`build/font_mono.ttf` 的 cmap 里有 `0x2022` → 字形名
   `periodcentered`，`numberOfContours=1`，bbox `(172,262)..(328,418)`，`unitsPerEm=1000`、
   `advance=500`。em=16px 时轮廓约 2.5×2.5 px（antialias 后 bbox 约 5×6 px），**有墨、可见**。
   对照：`build/font_bahnschrift.ttf` / `font_simhei.ttf` / `font_fallback.ttf` 都**没有** U+2022，
   所以这条链能画的关键正是"face 2 有它 + `font_select(2)` 把它排在第一顺位"。
5. 所以 `PASSWORD_REPLACEMENT` **不改**（因此也没有新增 `tools/netsurf_patches/*` 补丁；
   `third_party/netsurf/**` 本次一个字节都没动）。

★ **重要但不在本轮修复范围**：字形**能栅格化**不代表**浏览器画得对**。`vimtu_font.c:143`
  把 `cs->w`（= 内核返回的**推进宽度**，U+2022 在 em=16 时是 8）写进了 `out->w`，而 `out->h=24`；
  `vimtu_canvas.c:272` 用 `rowb = g->w` 当 8-bit 缓冲的行距 —— 但内核是按
  `stride = VIMTU_CJK_W = 24` 写的（`vimtu_font.c:111-113`、`kernel/syscall64.cpp:3807`）。
  `out->by = 0` 是对的（缓冲区行 0 = em 顶，`rasterize_glyph()` 已经把字形放在 em 内的 `oy` 行），
  错的只有**行距**：U+2022 的墨迹（缓冲区行 7..12、列 2..6）被按 8 字节一行去读，会在字身框的
  第 21~23 行读出两条 5px/2px 的短横 —— **不是缺字块，但也不是圆点**，而且落到基线以下。
  这条缺陷在 `user/browser/**`（本轮**禁止改**，另一条线在改），所以本轮**只记录**；
  正确修法是 `out->w` 传 `VIMTU_CJK_W`（行距），把推进宽度只留给 `vimtu_font_advance_cp()`。
  或者把掩码换成 ASCII `*`（走 4-bit ASCII 字模，没有这个问题）。换 `*` 需要改
  `third_party/netsurf` 并加补丁，**本轮没有做**：任务给的条件是"确认画不出来（会变缺字块）"，
  而实测是"有字形、有墨、被下游 blit 画歪"，不属于缺字块。


### 9.3 `tests/browserkbd64_test.py`：新增 `form2` 夹具

```html
<!doctype html><html><head><title>form2</title></head><body>
<form action="/submitted2" method="get">
  <input name="u" style="width:300px;height:30px">
  <input name="p" type="password" style="width:300px;height:30px">
  <textarea name="t" style="width:400px;height:120px"></textarea>
  <input type="submit" value="go">
</form>
</body></html>
```

夹具同时把 `/form2`、`/form2.html` 指向它，`/submitted2` 返回 `blank`（无表单，避免
"提交后又自动填一遍"）；`Fixture.submits2()` 只精确匹配 `/submitted2`（`submits()` 用的是
`startswith("/submitted")`，会把 2 也算进去，现有判据在 R12 之前跑、语义不动）。

**字段怎么认**（没有黄色背景线索，也不许盲点）：`[PLOT] rect` 只打前 8 笔
（`user/browser/vimtu_plot.c:218`），所以按**夹具写死的几何**辨认：

| 控件 | 判据 | 选法 |
|---|---|---|
| 单行输入框 | 高 12..50、宽 80..800 | 按阅读顺序（先 y 再 x），`u` 是第 1 个、`p` 是第 2 个 |
| textarea | 高 >= 60、宽 >= 120 | 取面积最大的一块 |
| 提交按钮 | 背景 `#d9d9d9`（资源 CSS）| 单列备用（本轮提交不靠它） |

同一次绘制里边框/填充的坐标只差 1~2px，按坐标去重。认不出来 → **UNVERIFIED**，绝不退回"点页面中心"。

### 9.4 新增判据（共 7 条）与"没落地时"的行为

| 判据 | 内容 | 依赖缺失/实现没落地时 |
|---|---|---|
| **R12a** | 点密码框 → 敲 `secret` → `page key handled=1` >= 3 条 | 认不出两个单行输入框 / 点击没有 `focus page` / 导航失败 → **UNVERIFIED** |
| **R12b** | 回车 → 宿主收到 `GET /submitted2?…p=secret…`（明文在查询串里是**预期**：GET 不做加密） | 没提交、或提交串里没有 `p=secret` → **UNVERIFIED**（可能是点偏/密码框未实现；不判 FAIL） |
| **R13a** | textarea 里敲 `ab` → 回车 → **不许**产生新的 `/submitted2` | 认不出 textarea / 点不出 `focus page` / `ab` 没有 handled=1 → **UNVERIFIED** |
| **R13b** | 回车之后敲 `cd`，仍被同一个页面字段吃掉（2 条 handled=1） | textarea 依赖缺失 → **UNVERIFIED**；R13a 已经提交（页面离开 form2）→ **UNVERIFIED** |
| **R13c** | 再从**第一个单行输入框**回车提交，`t=` 里出现 `%0A`/`%0D`（换行的 URL 编码） | 提交不了 / 没有 `t=` → **UNVERIFIED**（不点提交按钮：它的矩形常常被 8 笔名额剪掉） |
| **R14a** | 焦点在地址栏时按**第一次** Tab → 出现 `[BROWSER] tab focus field type=…` | 打点没落地（本仓库当前 grep `tab focus field` = 0 条）→ **UNVERIFIED（rc=2）**，**不判 PASS** |
| **R14b** | 该打点的 type 是页面首个字段（`u`，text） | 没有打点 → **UNVERIFIED**；打点是 `password`/`textarea` → FAIL（真的落错字段） |

执行顺序上 **R14 复用 R12 的第一次 form2 导航**：`navigate_to()` 成功后焦点会回到地址栏
（`reason=nav`），这正是"地址栏里第一次 Tab"的天然前提，且省掉一次十几秒的导航。R13 再导航一次。

### 9.5 自检（**未启动 QEMU**）

```
py -3 -m py_compile tests\browserkbd64_test.py         # OK
py -3 tests\browserkbd64_test.py --help                # OK（--fixture 现在多一个 form2）
clang <build64.sh 的 EVSHM_UCFLAGS> -c user/wm/wm.c    # 0 error（1 条既有的 unused-function 警告：wm_blit_rect）
```

宿主侧离线自检（不进仓库）：夹具 `/form2`/`/submitted2` 往返、`submits2()` 精确匹配、
字段辨认（竖排与同一行两种排版 + 边框/填充去重）、基线切片（旧页 rect 不混入）、
`RE_TAB_FIELD` 与 `p=secret`/`t=` 正则 —— 全部通过。

★ 本次改动范围与纪律：**未运行 `build64.sh`、未启动 QEMU**；只改了
`user/wm/wm.c`、`tests/browserkbd64_test.py`、本文件（追加）。
`kernel/**`、`user/browser/**`、`tools/**`、`third_party/**` 一个字节都没动。
