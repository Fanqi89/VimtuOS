# HANDOVER v0.13.0（进行中）：浏览器现代能力三件套 —— 多标签页 / 网页下载 / 键盘死角

> 版本：`VIMTUOS_VERSION="0.12.22"`（**本批未升号**，发版动作留给 v0.13.0）
> 上游：[HANDOVER_v01222_layout_ok.md](HANDOVER_v01222_layout_ok.md)（UA 样式表 + flex 手术）
> 本单是**进行中单**：§6 是 v0.13.0 发版前的清单。

---

## §0 三分钟核对

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'     # 仍是 0.12.22（未升号）
git log --oneline -3                                     # 4cd7036e = 本批
py -3 tests\browserkbd64_test.py                          # 29 PASS / 0 FAIL / 0 UNVERIFIED / 1 SKIP（30）
py -3 tests\browsertab64_test.py                          # 19/19
py -3 tests\browserdl64_test.py                           # 15 PASS / 0 FAIL / 1 UNVERIFIED（D8 未实现，rc=2）
py -3 tools\netsurf_patch_flex.py --check                 # hunks=12 待打=0（已就位）
```

★ 五个浏览器/包管理器测试前**不必**再设 `PYTHONIOENCODING`（v0.12.22 已从脚本内部修掉 GBK 崩溃）。

---

## §1 本批做成了什么

### 1.1 阶段一：键盘死角

**内核补 Home/End**（此前**完全没事件**）：
* `kernel/input.h`：`KBD_KEY_END 0xF5u` / `KBD_KEY_HOME 0xF6u`。
  ⚠ 0xF0–0xF4 被 `kernel/explorer64.cpp:395`（UTF-8 首字节判断）与 `kernel/theme64.cpp:553-557` 当字符用，
  0xF7–0xFA 已占满 —— **这是唯一的两个空位，别再挪**。
* `kernel/input.cpp` E0 分支：`0x47→KBD_KEY_HOME`、`0x4F→KBD_KEY_END`（必须在 `return` 之前）。
  Insert(0x52) **故意不送**（没有空码位），注释已写明。
* `user/lib/vimtu64.h`：`V64_KEY_HOME/END`（SDK 口径）。
* 方向键（0xFB..0xFE）/ PageUp/Down（0xF8/0xF7）/ Delete（0xFA）**本来就有**，没动。

**地址栏 caret 语义**（原来只能末尾追加/末尾退格）：
* `vimtu_app.h`：`size_t addr_caret`（0..strlen）。
* `vimtu_main.c addr_key()`：可打印字符**插入到 caret 处**；退格删 caret-1；Delete 删 caret；
  左右移 caret；Home/End 跳 0/末尾；**任何移动/删除键都把 `url_fresh` 置 false**
  （否则 Home 之后第一个字符会把整个 URL 清空 —— 这是最容易漏的一条）。
* `vimtu_shell.c`：光标竖线按 `min(caret, 画出来的长度)` 算前缀宽（`text_prefix_w`，抗锯齿字库不能等宽硬算）。

**Tab 进网页首个输入框**（纯前端，不动 third_party）：
* `page_key` 先照旧把 TAB 交给核心（已在字段里时核心自己跳下一个字段）；
  返回 false（= 文档焦点）→ `html_get_box_tree` + `box_coords()` 找第一个 TEXTBOX/PASSWORD/TEXTAREA 盒子 →
  合成 **`PRESS_1` + `CLICK_1`**。★ 必须 `PRESS_1`：caret 只在 `textarea_mouse_action` 的 PRESS_1 分支里放，
  才会 `TEXTAREA_MSG_CARET_UPDATE → html_set_focus`；只发 CLICK_1 是"空点"。
* 打点 `[BROWSER] tab focus field type=%d x=%d y=%d` / `… none`。
* **Shift+Tab**：先送 `NS_KEY_SHIFT_TAB`，返回 false 才降级"回地址栏"（`browserkbd64` 的 R8 依赖这条）。

**`user/wm/wm.c` 重复路由收口**：删掉"键盘投给 id 最大 content surface"那一支
（它会经 `wl_seat_post` 绕过内核焦点）。现在只剩一条规则：**键盘归属 = 内核 `g_ev64_focus64`**。

**密码框 / textarea**：实测 U+2022 掩码在 `font_mono.ttf` 里**有字形**（cmap `0x2022`，1 条轮廓），
内核能栅格化 → **不是缺字块，未改 `third_party/textarea.c`**。`<textarea>` 多行核心原生支持。

### 1.2 阶段二：多标签页（核心侧零改造）

**可行性的硬依据**：`browser_window_create()` 就是 `calloc` 一个 `struct browser_window`
+ 每窗口 `jsheap`（`browser_window.c:3184`）/ `history`（:3198）+ `guit->window->create()`（:3139）；
`browser_window.c` 里**没有任何文件作用域可变全局**（没有窗口链表、没有 `bw_*` 单例），
`gui_window*` 指针本身就是身份、每个回调原样回传。

**内存管理（这是本阶段的核心设计）**：
* **只有一块画布**。内核 `WL64_MAX_PIXELS64 = 524288`，而 960×540 = 518400 —— **已经贴顶**，
  开不了第二块；`SHM64_HANDLES64 = 4` 也不够每个 Tab 一块。
  → 方案：**共用一块 canvas，只有激活 Tab 绘制**。非激活 Tab 一律 `paint skip`，
  `invalidate/place_caret/set_scroll/set_title` 只置 `gw->dirty`；切回时整块重绘一次。
* 每 Tab 的常驻内存 = 一份 DOM/CSS/layout/jsheap（核心自己管）+ `struct gui_window`（几百 B）。
  上限 `VIMTU_MAX_TABS = 16`（Tab 栏放不下就只画前 N 个并显示 `…`）。
* 自证"非激活一次 redraw 都没调"的三条：① `paint skip` 分支；② 前 12 帧打
  `[BROWSER] paint idx=%d active=%d`（断言不存在 `idx≠active`）；③ `paint counts idx=.. paints=..`
  在切换/关闭时打印，非激活计数不涨。

**状态下沉**：`struct gui_window` 成为每窗口状态**唯一真源**
（`title/url/status/scroll/extent/caret/focus/url_editing/url_fresh/addr_dirty/addr_caret/
bw/canvas/last_content/suspended/dirty/paints/index/tab_x0..close_x1`）。
`g_app.bw` 与 `g_app.win` **已删除**；`g_app` 只剩
`canvas/tabs[16]/count/active/tabbar 几何/frame/need_paint/quit`。访问器：`vimtu_active()` / `vimtu_active_bw()`。

**UI**：Chrome 区（`VIMTU_PAGE_Y=69`）切成「22 px Tab 栏 + 22 px 工具条 + 地址栏」；
Tab 栏支持 `+`（新建空白页）/ `×`（关闭）/ 省略号；`vimtu_shell_layout()` 是几何唯一真源。

### 1.3 阶段三：网页下载

**为什么能"零核心改造"**：`desktop/download.c` 本来就在 `libnetsurfcore.a` 里
（`build64/netsurf/obj_core/desktop/desktop_download.o`）；缺的只是 `gui_download_table` 的
**四个必需回调**。此前 `table.download = NULL` → 默认表 `create` 直接返回 NULL →
`download.c` 返回 NOMEM → `llcache_handle_abort` → **静默失败**（"点了没反应"）。

**触发路径**（两条）：
1. **不可渲染 MIME**（`.zip/.pdf/.deb` → `content_factory.c` 查不到 handler → `CONTENT_NONE`）
   → `hlcache.c:376-392`（`HLCACHE_RETRIEVE_MAY_DOWNLOAD` + `force_stream`）→ `CONTENT_MSG_DOWNLOAD`
   → `browser_window.c:1470-1473` → `convert_to_download()`。我们的地址栏导航本来就带 MAY_DOWNLOAD。
2. `BW_NAVIGATE_DOWNLOAD` 显式下载（`browser_window.c:3386-3397`）。

**流式写（防 OOM 的关键）**：落点在 **`data(ctx, data, size)` 回调里**
（`download.c:211-213`，在 llcache 的 `HAD_DATA` 回调栈里**同步**调用）→ 直接 `write()`。
本模块缓冲 **0 B**；我们的 fetcher 每块 ≤ `VIMTU_RX_CHUNK = 32768`，llcache 流式模式每块清零源缓冲
→ **峰值 ≈96 KiB/对象，与文件大小无关**。
⚠ `LX64_WRITE_MAX = 4096`（`kernel/syscall64.cpp:293`）：单次 `write()` > 4 KiB 内核直接 `-EINVAL`，
所以写循环必须自己切 4 KiB。

**落盘**：`/home/vimtu/Downloads/`，文件名取 `download_context_get_filename()` 并做路径清理
（拒 `/`、`..`、控制字符；非法就回落 `download-<n>.bin`）。**8 MiB 是前端策略上限**
（v6 卷能力其实是 512 MiB），超限在 `create()` 就拒绝、连空文件都不建。
进度 UI：地址栏右端 `DL <file> 12%`（无 `total` 时显示已收字节）+ 地址栏底部 1 px 真比例进度条。

**★ 环境级根因（修掉后才通）**：卷里**根本没有 `/home`** —— 它只在开机时由
`kernel/userdb64.cpp:511-513` 现建、属主 `root:root 0755`，而浏览器以 **uid=1000** 运行
→ `mkdir /home/vimtu` 被拒（EPERM）、`open` 又被内核改写成 ENOSPC(-28)。
修法：**建卷时预置** `/home/vimtu` 与 `/home/vimtu/Downloads`（uid=1000 gid=1000 0755、幂等、
`tools/vpm_pack_win.py` 的 `preset_home_dirs()` + `verify_home_dirs()` 独立回读自证）。

---

## §2 验收（实机，串口 + 宿主侧证据）

| 测试 | 结果 |
|---|---|
| `tests/browserkbd64_test.py` | **29 PASS / 0 FAIL / 0 UNVERIFIED / 1 SKIP（30 条）**<br>含 R12 密码框打字+提交、R13 textarea 多行不提交、R14 Tab 进首个字段 |
| `tests/browsertab64_test.py`（新，19 条） | **19/19 PASS** |
| `tests/browserdl64_test.py`（新，16 条） | **15 PASS / 0 FAIL / 1 UNVERIFIED**（D8 `Content-Disposition` 未实现，rc=2）<br>★ **D4：VM 停下后宿主侧从卷里读回 `dl.bin` 262144 B，sha256 与夹具逐字节相同** |
| `tests/browserflex64_test.py --url bing` | `render boxes=148 flex=2 inline_flex=1 extents=967,478`（排版未回退） |

回归（mt64 / store / flock / vpm / host / version / viewer / tab / kbd）：见 §5。

---

## §3 已知边界（如实）

* **`Content-Disposition: attachment` 未实现**：本树里它只被 `download.c:117-140` 当作"取文件名"的线索，
  不是触发器。要做得在 `user/browser/fetchers/vimtu.c` 的 `emit_headers()` 记标志，
  再让前端改走 `BW_NAVIGATE_DOWNLOAD`（约 40–60 行）。夹具 `/att.bin` 已备好，实现后 D8 自动可验。
* **地址栏无横向滚动**：URL 长于框宽时只做右侧截断，中间 caret 会贴右边界。
* **`[PLOT]` 打点只打"排版完成后的那一帧"的前 8 笔**（`vimtu_plot_log_next_frame()` 开窗）；
  更早的帧不打印 —— 这是为了能看见真正的内容元素（背景每帧吃一个名额，旧实现 8 帧后就全被白底占了）。
* **窄的非 ASCII 字形会被读成底部短横**（未修）：`vimtu_canvas.c:272` 用 `g->w`（推进宽）当 8-bit 缓冲行距，
  而内核按 `stride = 24` 写。影响 U+2022 这类窄字形（密码掩码"有墨但不是圆点"）。
  修法：canvas 对 CJK 路径固定用 `VIMTU_CJK_W` 当行距。
* 下载：无断点续传、无"另存为"对话框、并发上限 4、无取消按钮。
* 多 Tab：上限 16；切换是整块重绘（没有增量脏矩形）；`WM` 侧没有"Tab 栏独立窗口"。
* 本批**未升版本号**，`VIMTUOS_VERSION` 仍是 `0.12.22`。

---

## §4 踩坑清单

1. **"合法但错误"的空实现比报错更危险**：`get_resource_data` 交空 CSS、`table.download = NULL`
   都是"不报错、功能静默缺失"。凡是留空的地方都要写清代价 + 配一个能观测的打点。
2. **`[PLOT]` 计数器跨帧不复位**：8 个名额会被"每帧一次的页面白底"吃光。判据别挂在"前 N 条"上，
   要么每帧复位，要么由排版完成来开窗。
3. **`LX64_WRITE_MAX = 4096`**：大块 `write()` 会 `-EINVAL`，流式写必须自己切块。
4. **卷里没有 `/home`**：`/home` 是**开机时**由内核建的（root:0755），用户态程序（uid=1000）
   建不了它下面的目录。要在 `/home/vimtu` 下放东西，**必须建卷时预置**并给 uid 1000。
5. **`mkdir` 的 errno 分辨不出 EEXIST/EPERM**：`kernel/syscall64.cpp:2175` 把非 0 压成 `-ENOENT(-2)`；
   `open(O_CREAT)` 的失败又被 `kernel/fd64.cpp:431-434` 改写成 `-ENOSPC(-28)`。
   → 前端**别靠 rc 判断**，用 `stat()` + `access()` 拿事实（`vimtu_download.c` 就是这么改的）。
6. **`vimtu_font.c` 的推进宽 ≠ 内核写的 stride**：窄字形会错位（见 §3）。
7. **发版脚本换代时 `TAGMSG` 替换要带 `TAGMSG = ` 前缀**（v0.12.21 踩过 → `NameError`）。

---

## §5 收尾状态

**未发版**。本批提交：`4cd7036e`（第 2 批，三件套）；`17a01631`（第 1 批，键盘+表单）；
`d2339fe5`（flex 补丁固化）；`76a28912` / `eac0c2e7`（v0.12.22 本体与文档）。
远端 main 已同步。

产物：`browser.elf` **2,891,528 B**、`kernel64_os.bin` **3,720,640 B**、`mtprobe.elf` 11,848 B。

---

## §6 v0.13.0 发版前清单

1. ✅ 多标签页 / 下载 / 键盘死角（本单）
2. ⬜ **全量回归**（mt64 24 / store 34 / flock 18 / vpm 14 / host 79 / version 8 / viewer 137 /
   browser 三套 65）—— 本批已跑，结论见提交说明；下一轮开工**再跑一遍**确认没有环境漂移。
3. ⬜ 版本号 `0.12.22 → 0.13.0`（`build64.sh:88`，唯一真源）+ 重编 + `version64_test` 8/8。
4. ⬜ 交接单补 §5 的 tag/Release/sha256（发版轮填）。
5. ⬜ 可选加分项：`Content-Disposition: attachment`（D8）；`vimtu_canvas` 的 stride 修复；
   地址栏横向滚动；Tab 栏拖动排序。
