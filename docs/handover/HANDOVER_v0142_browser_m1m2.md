# HANDOVER_v0142_browser_m1m2 —— 浏览器现代化 M1/M2/M3 实况（**部分完成，不许当成已完成**）

> **口径（先读，否则会误判）**
> * 本文件描述**未发版批次 v0.14.2**；`build64.sh:106` 仍是 `"0.14.1"`，**没打 tag、没发 Release**。
> * 本轮在 [HANDOVER_v0142_browser_m0.md](HANDOVER_v0142_browser_m0.md)（P-1 + M0 已收）之上继续做 **M1/M2/M3**。
> * **结论先说**：M1 = 1/7 项取证通过（其余是上游绑定的真缺口）；M2 = 代码写完但**实机未通过**，
>   JS 胶水已默认关闭以免浏览器不可用；M3 = 未开工。**一条都不许写成"已修"**，逐条见 §2/§3/§4。

---

## §1 三十秒核对现场

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
git log --oneline -3
Select-String -Path build64.sh -Pattern '^VIMTUOS_VERSION='        # 仍是 0.14.1（唯一一处，:106）
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count
py -3 tests/js64_test.py  --build-only     # 8/8
py -3 tests/js_m1_test.py --build-only     # 8/8
py -3 tests/js_m2_test.py --build-only     # 5/5
```

| 对象 | 值 |
|---|---|
| `build64/browser.elf` | 4,667,272 B（含桥接；8 MiB 上限的 55.6%） |
| `build64/netsurf/lib/libnetsurfcore.a` | 6,473,112 B / 345 个 .o / 1824 符号（含 dukky 观测性补丁后 1824） |
| `jsglue` | `user/browser/vimtu_js_bridge.c` 内嵌 289 行 JS（**默认不 eval**，见 §3.4 的 `VIMTU_JS_GLUE_ENABLE`） |

---

## §2 M1「DOM 可编程」——**实测 1/7**

判据：`tests/js_m1_test.py`（离线 8/8）。三个页面：
`/m1a`（classList / setTimeout / document.write / querySelectorAll+forEach）、
`/m1b`（动态 `<script src>` / 真实鼠标点 20 次 / 200 KB JSON 建表）、
`/m1ctrl`（`/m1a` **逐字节删掉 `<script>`** 的反向对照）。
每个特性把一块 100×50 色块从灰改成自己的饱和色（`className`+CSS，不依赖 `style.*`）。

### 2.1 实跑结果（`js_m1_a.ppm`，色块像素计数）

| 判据 | 结果 | 实测 |
|---|---|---|
| M1-1 `classList.add()` 生效 | **PASS** | 红块 **1081 px**（门限 400） |
| M1-2 `setTimeout(300ms)` 回调 | **FAIL** | 绿块 **0 px** |
| M1-3 `document.write()` | **FAIL** | 蓝块 **0 px** |
| M1-4 `querySelectorAll('.q')+forEach` | **FAIL** | 洋红块 **0 px** |

### 2.2 这些红的**性质**（静态证据，不是猜）

`nsgenbind -Wunimplemented` 实跑 1539 条的清单里逐条对过：

| API | 未实现条数 | 含义 |
|---|---|---|
| `Document::write` | **2** | 绑定存在但**方法体没有** → 调了就是 NOT_IMPLEMENTED → M1-3 必红 |
| `Document::querySelector` | **2** | 同上 → M1-4 必红 |
| `Document::querySelectorAll` | **1** | 同上 |
| `Window::setTimeout` / `clearTimeout` | **0** | 上游有实现 → M1-2 的红**不是**缺绑定，需要下一轮定位（见 §5 P1） |
| `Document::getElementById` / `createElement` / `Element::appendChild` | **0** | 已可用（M0 的 J3 已证） |
| `DOMTokenList::add` | 1（别的重载） | `classList.add` 走通 → M1-1 绿 |

**所以在 M1 上，"补三样东西"的顺序是**：
1. `Document.write` 的 C 实现（上游 `content/handlers/html/` 里有 `document_write` 的旧路径可参考；
   注意 NetSurf 11 起只在解析期支持）；
2. `querySelector(All)` 的 C 实现（可以先用 libdom 的 `dom_document_get_elements_by_*` 拼一个最小子集：
   `#id` / `.class` / `tag` / `tag.class` / 后代 `a b`；CSS3 全量选择器不必一次到位）；
3. `setTimeout` 为什么没回调 —— **需要新镜像的 `[JS]` 通道**（本轮已把 dukky 的报错/超时打到串口，但
   `setTimeout` 自身不打点）：下一步在 `Window.bnd` 的实现处补一行 `[JS] timer fired ms=<n>`，
   或者在胶水里把 `setTimeout` 换成走 `__vimtu_now` 的自旋版本（不推荐）。

> **不许**把 M1-1 绿写成"M1 完成"：7 项里 6 项没绿。

---

## §3 M2「能拿数据」——代码齐了，**实机没通过**

### 3.1 本轮真正落地的三件事（都在代码里，都有构建证据）

1. **fetcher 侧补全（`user/browser/fetchers/vimtu.c`，1071 → 1734 行）**
   - **POST / 请求体**：`build_request()` 现在按 `fetch_postdata` 的 `urlenc` / `multipart` 生成
     `POST` + `Content-Type` + `Content-Length`，头与 body 拼进同一块 `c->req`；multipart 的 boundary
     每次唯一（`now_ms|pid|time|seq` 四个 %08x），文件 part 读 `rawfile`。
   - **gzip / deflate**：`Accept-Encoding: gzip, identity`；收到 `Content-Encoding` 时
     `inflateInit2(32+MAX_WBITS)`（裸 deflate 用 `-MAX_WBITS` 重试一次），`emit_headers` **跳过**
     `Content-Encoding` / `Content-Length`（上到 llcache 之后没人消费，留着会让 handler 误判长度）。
   - **chunked 去框架**：状态机 `<hex>[;ext]\r\n` → 载荷 → `0\r\n` → trailer → 空行。
     ★ 这是**真 bug 修复**：此前全文件只有 `c->chunked = true`，`chunked/chunk_left/chunk_end_pending`
     是死字段，chunk 长度行被当正文喂给上层 —— 真实站点（nginx 默认 chunked）拿到的必然是脏数据。
   - 新打点（逐字，供判据用）：`[VIMTU] post method=%s body=%zu host=%s`、
     `[VIMTU] gzip on enc=%s body_raw=%zu body_plain=%zu`、`[VIMTU] gzip off reason=none`、
     `[VIMTU] gzip FAIL url=%s reason=%s`、`[VIMTU] chunked on`、
     `[VIMTU] chunked done chunks=%u bytes=%zu`、`[VIMTU] chunked FAIL url=%s reason=%s`。
2. **JS 观测性（`tools/netsurf_patch_js.py`，幂等 + `--revert` 已实测逐字节回 pristine）**
   - `dukky_dump_error` 之后补 `[JS] error name=… line=… file=… msg=…`；
   - `dukky_check_timeout` 超时时补 `[JS] timeout ms=10000`（每 thread 每次 exec 最多一条）；
   - `js.h` + `dukky.c` 增加**宿主全局注入钩子** `js_set_host_global_hook()`，在 `js_newthread()`
     里、polyfill 求值**之前**调一次（global 此时已是 Window 对象）。
   - `--revert` 实跑：`dukky.c` 与 `js.h` 的 sha256 与上游**完全相等**（`FF382D23…` / `3F5F4F58…`）。
3. **宿主桥（`user/browser/vimtu_js_bridge.c`，约 1000 行）**
   - C 原生：`__vimtu_ls_get/set/del/keys/clear`（`/var/lib/browser/ls.dat`，percent 转义行式 KV，
     **原子写 tmp → 独立读回校验长度 → rename**，64 键 × 1 KiB 上限）、`__vimtu_log`、`__vimtu_now`、
     `__vimtu_xhr_start/abort`（走 NetSurf `fetch_start()`，因此 **https / cookie / 302 全部复用上游**；
     异步，2 MiB 响应上限，超限直接 onerror 不截断）。
   - JS 胶水（289 行，内嵌为 C 字符串，由 `splice_glue.py` 从 `vimtu_glue.js` 生成）：
     `console` / `localStorage` / `sessionStorage` / `history.pushState&popstate` /
     `IntersectionObserver`（立即视为可见 → 打开懒加载）/ `XMLHttpRequest` / `fetch` / `rAF`。

### 3.2 实机结果：**1/10 → 0**（三次运行，逐条如实记）

| 轮次 | 现象 | 串口证据 |
|---|---|---|
| ① glue v1 | 6 个色块全 0 | `[BROWSER] js bridge init rc=0`；**无** `[JS]` 行（当时用 `fprintf(stderr)`，实测**到不了串口**） |
| ② glue v1 + `write(1)` | 6 个色块仍全 0 | `[JS] probe fd1 ok` / `[JS] probe fd2 ok` / `[JS] bridge hook installed`，**然后**：<br>`[JS] glue eval FAIL msg=TypeError: cannot write property 'pushState' of undefined` |
| ③ glue v2（defineProperty + 分段 try） | **更差**：页面再也没加载 | 停在 `[BROWSER] load stage=url ms=836`，`load stage=window` **永不出现**；`[VIMTU]` 行 **0 条** |

### 3.3 三个根因（都已定位到机制，不是猜）

1. **`fprintf(stderr, …)` 在这套环境里到不了串口**：`[BROWSER] js bridge init rc=0`（走
   `vimtu_log` → `write(1, …)`）能出，同一函数里紧邻的 `fprintf(stderr, "bridge hook installed")`
   一个字都没有。改成 `write(1, …)` 立刻可见 → 判据从此只信 `write(1)`。
   **推论**：`tools/netsurf_patch_js.py` 里那两条 `[JS] error` / `[JS] timeout` 也走 `fprintf(stderr)`，
   **所以它们现在也是隐形的** —— 必须同样改成 `write(1, …)`（下一轮第一件事，见 §5）。
2. **Window 上的 `history` / `localStorage` 是原型访问器**：`window.history = {}` **静默失败**，
   紧接着 `window.history.pushState = fn` 抛 TypeError，把整个 IIFE 炸掉 →
   "桥装好了（rc=0）但 XHR/存储/console 一个都没有"。
3. **glue v2 让 `browser_window_create()` 挂死**：连 `glue eval FAIL` 都不打，说明 `duk_peval_lstring`
   没返回。已把胶水用 `VIMTU_JS_GLUE_ENABLE`（默认 **0**）关掉，**浏览器回到可用状态**
   （原生函数仍挂着，DOM/渲染不受影响）。二分顺序写死：console → XHR → localStorage → rAF → IO → history。

### 3.4 当前状态（必须按这个说法对外）

* `VIMTU_JS_GLUE_ENABLE = 0` → **XHR / fetch / localStorage / console / history / IO 一个都没有**，
  `tests/js_m2_test.py --case main` **必然红**（实测 1/10：只有"首跑不该有上一轮值"那条反向对照是绿的）。
* 但 fetcher 的三件事（POST / gzip / chunked）**已进镜像**：`[VIMTU] gzip off reason=none` 在
  第 ② 轮实跑里出现过 **2 次**，证明新 fetcher 在跑、打点在跑。**这只是"路径存在"，不是"语义取证"**。

---

## §4 M3「日常可用」——**未开工**

| 项 | 状态 |
|---|---|
| `vimtu_js_console.c`（报错行号 / devtools 数据面） | 只做到"dukky 报错能出一条 `[JS] error` 行"，且**当前是隐形的**（§3.3 第 1 条） |
| 崩溃恢复 / 单 Tab 隔离 | 未做 |
| llcache 磁盘缓存接线 | 未做。**勘察结论**：`disc_cache_age` 在核心里**根本没被读**，真正生效的是 `disc_cache_path`（`options.h:96`，默认 NULL）+ `disc_cache_size`（`desktop/netsurf.c:167/173-176`），所以在 `vimtu_main.c` 里 `nsoption_set_charptr(disc_cache_path, "/var/cache/browser")` 就能接 —— 但没验证过 |
| WebP（libwebp） | 未做（core 里 `image/webp.c` 仍被 EXCLUDE） |
| WebFont woff2 + Brotli | 未做（仓内无） |
| CSS Grid | 未做（`content/handlers/css/utils.h:39-43` 仍降级成 block） |
| 图片懒加载 | 只做了 `IntersectionObserver` 胶水（当前关着），**站点的 `loading=lazy` 不生效** |
| 30 个中文常用站 ≥18 可用 | **未跑**（一次站点扫描 ~30 分钟，且要先让 M2 的 XHR 通过） |

---

## §5 下一轮必须按这个顺序做（每步都有判据）

1. **把两条 JS 打点从 `fprintf(stderr)` 改成 `write(1, …)`**（`tools/netsurf_patch_js.py` 的 hunk1/hunk2）。
   判据：故意写一页 `throw new Error('boom')`，串口出现 `[JS] error name=Error line=…`。
   **这是后面所有诊断的前提** —— 没有它，`setTimeout` 为什么没回调、glue 为什么挂死都只能靠猜。
2. **glue 二分**（每轮只开一段，`VIMTU_JS_GLUE_ENABLE=1` + 段内开关，一次构建 14 min）：
   console → XHR（先只 GET）→ localStorage → rAF → IO → history。
   每轮判据：`[JS] glue ready … installed=<段名>` 且 `[BROWSER] load stage=window` 仍出现（页面能加载）。
3. **M1-2（setTimeout）定位**：在 `Window.bnd` 的 `setTimeout` 实现处补 `[JS] timer add ms=<n>` 与
   `[JS] timer fire ms=<n>`，再跑 `/m1a`。若只 add 不 fire，问题在 `schedule` 泵/`schedule_run` 调用频率。
4. **M1-3 / M1-4**：补 `Document.write` 与 `querySelector(All)` 的 C 实现（上游 `none` 也有 NOT_IMPLEMENTED
   路径），落 `tools/netsurf_patch_html.py` 幂等补丁；判据沿用 js_m1 的色块法。
5. **M2 收口**：胶水通了之后 `js_m2_test.py`（main / persist / gz / ck / plain 五次开机）必须全绿，
   特别是 `persist`（同一块盘再开机读回 localStorage）。
6. **M3**：先接 llcache 磁盘缓存（改 2 行 option），再 WebP/woff2/Grid（各自是新第三方 + 构建接线），
   最后才谈 30 站扫描。

---

## §6 本轮新增/改动的文件（逐路径）

**新增**
```
user/browser/vimtu_js_bridge.c        宿主桥（原生 + 内嵌 JS 胶水，胶水默认关）
tools/netsurf_patch_js.py             dukky 观测性 + 宿主全局钩子的**幂等**补丁（--check/--revert）
tests/js_m1_test.py                   M1 判据（离线 8/8；实机 1/7）
tests/js_m2_test.py                   M2 判据（离线 5/5；实机 1/10）
```
**修改**
```
user/browser/fetchers/vimtu.c         POST + gzip/deflate + chunked 去框架 + 8 条新打点（+663 行）
user/browser/vimtu_main.c             + vimtu_js_bridge_init() 调用 + [BROWSER] js bridge init 打点
tools/netsurf_core_build_win.sh       每次编 core 前重放 netsurf_patch_js.py
tools/fetch_port_sources.py           拉取后重放 netsurf_patch_js.py
tools/browser_build_win.sh            + -I…/javascript/duktape（桥要 duktape.h）
```
**scratch（不提交）**：`vimtu_glue.js`（胶水唯一真源）、`splice_glue.py`（JS→C 字符串拼接器）、
`chk_bridge.sh` / `chk_vimtu.sh`（语法预检）、`js_m1_a.{log,ppm}`、`js_m2_*.log`、
`build_m2{,b,c,d}.log`、`js_m2_main{,2,3}.log`。

---

## §7 证据索引（结论 → 出处）

| 结论 | 证据 |
|---|---|
| classList 真的能改 DOM 且上屏 | `js_m1_a.ppm` 红块 1081 px（`--build-only` 已证判据会红/不串色：白底 0、橙块不算红） |
| document.write / querySelector 是上游真缺口 | `nsgenbind -Wunimplemented`：`Document::write` 2 条、`querySelector` 2 条、`querySelectorAll` 1 条 |
| setTimeout 有绑定但没回调 | 同上 `Window::setTimeout` = 0 条未实现，而 M1-2 实测 0 px |
| `fprintf(stderr)` 到不了串口 | 同一次运行里 `[BROWSER] js bridge init rc=0`（write(1)）有、`[JS] bridge hook installed`（fprintf）无；改 write(1) 后立刻出现 |
| `history` 是原型访问器 | `[JS] glue eval FAIL msg=TypeError: cannot write property 'pushState' of undefined` |
| glue v2 让窗口创建挂死 | 串口停在 `load stage=url ms=836`，无 `load stage=window`，`[VIMTU]` 0 行 |
| fetcher 的 gzip/chunked 路径在跑 | `[VIMTU] gzip off reason=none` ×2（第 ② 轮） |
| 补丁可回退到 pristine | `--revert` 后 `dukky.c` sha256 `FF382D23B665062A` / `js.h` `3F5F4F5803CD6E67` 与上游相等 |
| 生成链仍可复现 | `[jsgen] sources=223 sha256=723ec977c84e8a98`（本轮 4 次构建都相同） |

---

## §8 本轮新踩的坑

1. **`Select-Object -First N` 会杀掉管道里的子进程**（M0 轮已记）→ 工具输出一律落文件。
2. **`fprintf(stderr, …)` 在浏览器进程里到不了串口**，只有 `write(1, …)` 通（`vimtu_log` 的路）。
   任何新增诊断打点先按这条写，别再浪费一轮构建去发现。
3. **同一个 `Edit` 多 op 的行号会漂**：本轮又把 `vimtu_js_bridge.c` 的 `duk_pop` 写重复过一次，
   靠 `chk_bridge.sh` 抓到。改完必跑语法预检（桥：`chk_bridge.sh`；fetcher：`chk_vimtu.sh`）。
4. **JS 胶水必须"逐段独立 try/catch + 逐段打点"**：一个 `TypeError` 会让整个 IIFE 静默全灭，
   而"全灭"和"没接上"在像素上完全一样。
5. **不要在 `browser_window_create()` 里 eval 大段 JS**：一旦它不返回，整页取不到，症状是
   "窗口都不出现"，比"某个 API 不可用"难查得多。二分时每次只开一段。
6. **判据的 detail 不能写死**（同上轮）：`js_m2` 的 `M2-10b` 一度因为打点被吃掉而"绿"，其实是 0 命中。

---

## §9 收尾口径

* 版本串仍 `0.14.1`；**未打 tag、未发 Release**；旧 Release 附件未动。
* 本轮**已完成**：M0 保持、fetcher 三件事（POST/gzip/chunked）、JS 观测性补丁 + 宿主钩子、
  两个新判据套件、两条 M1/M2 的实测结论（1/7、1/10）。
* 本轮**未完成**（不许写成已修）：M1-2/3/4/5/6/7、M2 全部（胶水关着）、M3 全部、
  30 站扫描、10 Tab × 1 MiB、`document.title` 文字判据。
