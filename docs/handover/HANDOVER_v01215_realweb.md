# HANDOVER v0.12.15 · 真实网页测试（默认首页 bing / 地址栏 / 滚动条 / 图像解码）

- 日期：2026-11-30
- 版本串：`0.12.15`（`build64.sh` 唯一真源）
- 本单性质：**真实网页测试第一轮**。默认首页换成真实中文 HTTPS 站（bing）；
  真实页面的取页/排版/中文/滚动条全部拿到一手证据；**结论是"半通"**：
  取页通、中文通、滚动条通，但 **bing 页本身渲染不出可读内容**，两条真因已定位（详见 §3/§4）。
- 关联单：`HANDOVER_v01214_ready.md`（浏览器中文 ABI 34 / 拖拽=移动 / IDE PIO）
- 关联需求：用户本轮三条 —— ① 默认首页换真实中文 HTTPS 站 ② 排查真实网页排版与渲染 ③ 滚动条与鼠标交互打磨

---

## 0. 【必读】这一轮的三条经验

1. **"页面一片黑"不是渲染坏了，是"样式生效了一半"。**
   `[PLOT] text` 明确打出 `x=0 y=84 len=106 fg=000000`（黑字、位置正常），
   而页面背景是 `#222222` —— 黑字画在 #222 上等于看不见。
   **判据必须是"颜色对比"而不是"有没有画"**：本轮先看墨量（ink=37.4% 一直不变），
   再看主色直方图才认出 #222 底 + 白块；`l>246` 这种"把白底也算墨"的判据会给出 bands=1 的假红。
2. **`gui_window->set_url` 会覆盖地址栏，而且是在页面解析完的那一瞬。**
   `vimtu_table.c` 的 `vimtu_window_set_url()` 无条件 `strncpy(g_app.url, …)`；
   首页 `data:` 页解析完时把 511 字节 URL 塞满地址栏缓冲，之后每个按键都因
   `n+1 >= sizeof(url)` 被静默丢弃 —— 现场表现是"地址栏只吃进 2 个字符，回车却回到内建页"。
3. **"图片不显示"有一半是取页没取完，不是解码。**
   `[VIMTU] start` / `[VIMTU] body` 两条打点（本轮新加）直接指出：图片（`ts1.tc.mm.bing.net`）
   拿到 200、正文 `got=4096` 之后**再无进展**，而同一次会话里主 HTML 能收到 199,866 B。
   → 先看"收完了没有"，再讨论解码器。**NetSurf 的 NSLOG 在本前端不落串口**（`vimtu:` 计数 = 0），
   所以一切判据必须 `write(1, …)` 直写。

---

## 1. 本轮交付（代码）

| 文件 | 改动 |
|---|---|
| `user/browser/vimtu_main.c` | ① `DEFAULT_URL = "https://www.bing.com/"`，无 argv 时首页=该站（watchdog 仍兜底到内建页）；② 地址栏缓冲区满时打 `address key drop full len=`；③ 新增 `sb_drag_to()` + 滚动条按下/拖动/松开三条事件分支；④ 滚轮打 `[BROWSER] wheel dy=… scrolly=…/…`；⑤ `max_fetchers=4` / `max_fetchers_per_host=2`（压并发，见 §4）；⑥ `nsstb_init()` 注册图像处理器并打 `[BROWSER] image handlers … rc=` |
| `user/browser/vimtu_table.c` | ① `vimtu_window_set_url()` **在地址栏编辑态下不再覆盖**（真因修复）；② 竖直滚动条唯一几何源 `sb_thumb_h64()` / `sb_draw64()` / `vimtu_sb_scroll_from_mouse64()` 并在 paint 里绘制；③ 诊断：`[BROWSER] pagefill ink=`（刷白后墨量必须 0）、`[BROWSER] extents w= h= scroll=` |
| `user/browser/vimtu_plot.c` | 诊断：`[PLOT] text/bitmap/rect` 各打头 8 笔（坐标/长度/颜色/位图尺寸） |
| `user/browser/vimtu_canvas.h` / `vimtu_app.h` | `VIMTU_SB_W=10`、`g_app.sb_drag`、`vimtu_sb_scroll_from_mouse64()` 声明 |
| `user/browser/stbimg.c`（新） | **stb_image 的 NetSurf 内容处理器**：PNG/JPEG/GIF 解码（`STBI_NO_SIMD`，因为本工具链没有 `emmintrin.h`），`data_complete` 解码 → `bitmap_format_to_client(R8G8B8A8)` → `content_set_ready/done`；`[IMG64]` 行直写串口 |
| `user/browser/fetchers/vimtu.c` | 诊断：`[VIMTU] start url=` / `[VIMTU] body host=… got=… last=` / `[VIMTU] TIMEOUT host=… body=… state=` |
| `tools/netsurf_core_build_win.sh` | handlers 组 `EXTRA="$ROOT/user/browser/stbimg.c"` |

构建物：`build64/browser.elf` **2,860,768 B**（+81,648 B，stb 解码器）；
`libnetsurfcore.a` 2,184,194 B / 118 对象；内核未改，`kernel64_os.bin` 3,649,120 B 不变。
ISO 98,260,992 B / IMG 47,487,488 B。

---

## 2. 取证（本机实测，QEMU IDE + slirp）

### 2.1 默认首页 = bing（真实中文 HTTPS）
```
[BROWSER] home=default url=https://www.bing.com/
[VIMTU] start url=https://www.bing.com/
[VIMTU] tls ok TLSv1.2 TLS-ECDHE-RSA-WITH-AES-256-GCM-SHA384 host=www.bing.com
[VIMTU] http code=302 host=www.bing.com
[VIMTU] tls ok TLSv1.2 TLS-ECDHE-RSA-WITH-AES-256-GCM-SHA384 host=cn.bing.com
[VIMTU] http code=200 host=cn.bing.com
[VIMTU] fin body=199866 content_len=18446744073709551615 host=cn.bing.com
[BROWSER] render boxes=2052
[BROWSER] extents w=960 h=32689 scroll=0,0
```
**真实页面正文 199,866 B 全收到了**（与宿主侧 `Invoke-WebRequest` 拿到的 199,611 B 同一份页面），
box 树 2052 个 —— 取页 + HTML 解析 + 布局这条链是通的。

### 2.2 中文真字形（v0.12.14 的 ABI 34 在真实页面上生效）
```
[BROWSER] cjk cp=0x4E2D len=3 w=16      ← 中
[TEXT64] raster n=1 bytes=3 w=16 ink=81 cp=0x0000000000004E2D geom=24x24
```
真实页面（`cn.bing.com`）里中文走的是内核字形（`cjk cp=` 逐码点），不是短横替代块。

### 2.3 滚动条 / 滚轮（本轮新实现，实测通过）
```
[BROWSER] wheel dy=-1 scrolly=48/32218      ← 滚轮 1 格 = 48 px，上限 32218
[BROWSER] wheel dy=-1 scrolly=96/32218
[BROWSER] wheel dy=-1 scrolly=144/32218
[BROWSER] wheel dy=-1 scrolly=192/32218
[BROWSER] scrollbar press x=953 y=109       ← 右缘 10 px 内按下
[BROWSER] scrollbar release
```
- 屏幕判据：滚轮后与滚轮前**差异采样点 41,013**；拖滚动条后**差异采样点 77,422**（每 2×2 取样一次）。
- 滚动条几何：`extents h=32689` → thumb = 471×471/32689 ≈ 24 px（下限钳 24），轨道 `#F2F2F2`、thumb `#9A9A9A`。
- 位置换算与方向：滚轮 `scrolly` 增、`thumb` 下移，两处共用 `sb_thumb_h64()` 一把尺子。

### 2.4 回归：简单真实页面（example.com）仍然正确
```
[BROWSER] render boxes=23
文字带 4 条：y=202..219(h=18) / 229..242(h=14) / 252..265(h=14) / 275..288(h=14)
```
与 v0.12.14 逐行一致（`docs/images/v01215_example.png`）→ 引擎基础（布局 + 字形 + 绘制）没坏。

---

## 3. 【未达成】bing 页渲染不出可读内容 —— 两条真因

### 3.1 现象（宿主侧像素判据，不靠眼睛）
- 页面区（窗口 (160,130) + 标题栏 25 + chrome 44 → 屏上 (160,199) 起 960×471）：
  **`#222222` 占 36.2%，纯白块 750×376 占 63.5%，中间灰 0.2%**；`ink=100.0%`。
- 纯白块 750×376 **居中**（左右各 105 px 边），块内**一个非白像素都没有**。
- 滚动 192 px 后白块整体上移（`y=293` → `y=199`）→ 它是页面内容，不是窗口/缓冲残影。
- `[PLOT] text … fg=000000` 明确画了黑字（x=0，y=84/104/124…，每行 106 字符）——
  **黑字画在 `#222` 上，对比度 ≈ 0**，所以"看不见"。

### 3.2 真因 A：图片一张都没解出来 → bing 自己切到"无图 + 遮罩"模式
- `[VIMTU] start url=https://ts1.tc.mm.bing.net/th?…` → `http code=200` → **`body got=4096` 之后再无任何字节**，
  90 s 后同会话继续发起别的 fetch（`example.com`）都正常 → 是那一条连接停住，不是全局断网。
- 宿主侧同一份页面里 `background-image` 全是 JPEG/`data:image/svg+xml`，而
  **PNG/JPEG/SVG 解码器此前根本没编**（`EXCLUDE` 里）；bing 在"无图"分支会叠
  `.dimmer` 半透明遮罩（`rgba(0,0,0,.86)` 叠在白底上正好 ≈ `#222`）—— 这解释了 `#222`。
- 本轮已接 `stbimg.c`（`[BROWSER] image handlers png/jpeg/gif rc=0`），
  但**卡在取页**（上一条），所以 `[IMG64] ok` 与 `[PLOT] bitmap` 计数都是 0。
  （注：`[IMG64]` 这个前缀与内核图标加载器撞名，读日志时按 `decode begin` / `ok WxH comp=` 区分。）

### 3.3 真因 B：CSS 布局基本没生效（NetSurf 3.12 不支持 flex/grid）
- `[BROWSER] extents w=960 h=32689` —— 一个首页排成 **32,689 px 高**，
  说明所有块级元素在纵向堆叠（bing 首页是 flex/grid 布局）。
- 因此"深底 + 居中白块 + 一堆黑字"是**当前引擎能力下 bing.com 的真实输出**，
  不是崩溃、不是渲染管线 bug。对照：example.com（纯 HTML）4 条文字带，完全正确。

### 3.4 其余两个真实中文站的实测（都不是我们能救的）
- `www.baidu.com`：正文只有 **227 B**（纯 JS 驱动的占位页，本引擎 JS 是 stub）→ 无内容可排。
- `www.people.com.cn` / `www.sogou.com`：同一次会话里页面没换（取页未完成）。
- `zh.wikipedia.org`：**一次 `[VIMTU]` 行都没有** → `getaddrinfo` 卡住（宿主网络对该域名的解析，
  不是引擎问题）；此后键盘事件也进不来，说明**DNS/连接阻塞会把事件循环一起拖住**（见 §5-②）。

---

## 4. 本轮改动的取舍（为什么这么做）

1. **默认首页 = bing**（用户点名）。真取不到内容时 watchdog 仍切内建页，判据
   `[BROWSER] watchdog: …`；离线/断网不会开天窗。
2. **地址栏编辑态优先于 `set_url`**：`set_url` 是"当前页面 URL"，编辑态下它只是背景信息。
   顺带把"缓冲区满"从静默改成一条日志 —— 静默丢键是最难查的一类现场。
3. **滚动条单一几何源**：`sb_thumb_h64()` 同时供绘制与拖动换算，
   避免 v0.12.13 那类"画的地方"和"点的地方"两把尺子。
4. **图像解码走 stb_image 而不是引 libpng/libjpeg**：仓库里没有这两个库，而
   `third_party/stb/stb_image.h` 是单头文件、PNG/JPEG/GIF/BMP 全覆盖。
   `STBI_NO_SIMD` 是硬要求（freestanding 工具链没有 `emmintrin.h`）。
5. **并发压到 4 / 单主机 2**：现场证据是"多路连接里只有一路在推进"，
   压并发能把"能不能显示"从"看运气"变成"可判"。**没解决问题**（见 §5-①）。

---

## 5. 下一轮必须解决的两件事（按优先级）

### ① 图片/子资源"收不完"—— 自研 TCP 对大突发响应的接收路径（内核）
证据链：`[VIMTU] body host=ts1.tc.mm.bing.net got=4096 last=4096` 之后 90 s 无字节；
同会话主 HTML 收到 199,866 B；`pss.bdstatic.com` 的 CSS 报 `[VIMTU] err 正文不完整（连接提前关闭）`。
排查顺序（已排好）：
1. `kernel/sock64.cpp` 的接收缓冲与窗口通告：一次突发（多段）是否只入队第一段、其余是否被丢而无 ACK；
   判据 = 每个 socket 的 `rxlen` 与丢包计数。
2. `kernel/net64.cpp` 的 `net64_poll64()` 一次处理几包 / 是否只服务队首 socket。
3. `user/browser/fetchers/vimtu.c` 的 `recv` 在 `POLLIN` 已就绪后是否仍可能睡进内核
   （`sock64` 默认最多 3000 ms）—— 这正是 §3.4 里"DNS 卡住后键盘也进不来"的同一机制。

### ② 真实站点要可读，需要"降级排版"能力（引擎）
- NetSurf 3.12 没有 flex/grid；对 bing/百度这类站点，只能靠：
  ① 用户可选的"收藏夹/简单站点"首页（`example.com`、纯 HTML 站点）；
  ② 或接 CSS grid/flex 的布局（工程量远大于本轮）。
- 结论：**默认首页保留 bing 是"照用户要求"，但可读性要等 ①② 解决**；
  一行改回简单站点：`user/browser/vimtu_main.c` 的 `DEFAULT_URL`。

---

## 6. 验证矩阵

| 项 | 结果 | 证据 |
|---|---|---|
| 默认首页 = bing（真实 HTTPS） | **PASS** | `[BROWSER] home=default url=https://www.bing.com/` |
| 取页（TLS + 302→200 + 正文 199,866 B） | **PASS** | `[VIMTU] tls ok` / `http code=` / `fin body=199866` |
| 真实页面中文走内核字形 | **PASS** | `[BROWSER] cjk cp=0x4E2D` + `[TEXT64] raster … ink=81` |
| HTML 解析 + 布局 | **PASS** | `[BROWSER] render boxes=2052`（example.com 23 条 box / 4 条文字带） |
| 竖直滚动条（绘制 + 拖动） | **PASS** | `scrollbar press/release`，画面差异 77,422 采样点 |
| 滚轮滚动 | **PASS** | `wheel dy=-1 scrolly=48→192/32218`，画面差异 41,013 采样点 |
| 地址栏可输入（不再被 set_url 覆盖） | **PASS** | 12 个键全部落地（v0.12.14 只有 2 个） |
| 图像处理器注册 | **PASS** | `[BROWSER] image handlers png/jpeg/gif rc=0` |
| 图像真正解码（真实页面） | **未达成** | `[PLOT] bitmap` = 0；图片正文停在 `got=4096`（§5-①） |
| bing 页可读 | **未达成** | `#222` 底 36.2% + 黑字（`fg=000000`）；页面高 32,689 px（§3） |
| 拖拽残影（浏览器内） | **未验** | 本轮未做专项用例（用户第三条的次要项） |

截图：`docs/images/v01215_bing_home.png`（默认首页）、`v01215_bing_scrolled.png`（滚轮后）、
`v01215_bing_scrollbar.png`（拖动滚动条后）、`v01215_example.png`（回归对照）。

---

## 7. 探针（scratch，可复用）

| 脚本 | 作用 |
|---|---|
| `v1215_bing.py` | 第 1 版：打字进地址栏跑 bing（暴露出 set_url 抢地址栏） |
| `v1215_bing2.py` | 第 2 版：等首页排完再打字（7/8，首次拿到 200 KB 真实页面） |
| `v1215_multi.py` | 一次开机连跑 example.com / zh.wikipedia.org / bing.com（分辨"引擎坏了"与"站点特有"） |
| `v1215_final.py` | 本轮主验收：F1..F9（首页/TLS/图像注册/排版/滚轮/滚动条/回归） |
| `v1215_cn2.py` | 中文站对照（百度/人民网）+ 修正后的"只算暗墨"判据 |
| `an_bing5.py` / `an_runs.py` | 宿主侧色带扫描（认出 `#222` 底 + 居中白块 + 滚动条轨道） |

---

## 8. 踩坑（本轮新增）

- **`l>246` 当"墨"会把白底算成内容**：bands 永远是 1，看起来像"页面没渲染"。
  深色页面要么按"暗墨"，要么按"与背景色差"，不能拿绝对亮度当墨。
- **NetSurf 的 `NSLOG` 在本前端不落串口**（实测 `vimtu:` 前缀 = 0 行）：
  新判据一律 `write(1, …)`（照抄 `fetchers/vimtu.c` 的 `vimtu_say`）。
- **`[IMG64]` 前缀和内核图标加载器撞名**：浏览器侧的图像日志要用独立前缀（`decode begin` / `ok WxH comp=`）。
- **`STBI_NO_SIMD` 必须开**：`stb_image.h` 走 SSE2 路径时要 `emmintrin.h`，freestanding 工具链没有。
- **`data:` 页的 URL 有 1200+ 字节**：任何"把当前 URL 塞进 512 字节地址栏"的代码都必须带截断日志。
