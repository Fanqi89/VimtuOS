# HANDOVER_v0142_browser_m0 —— 浏览器现代化：P-1 闸门 + M0「引擎活着」收口

> **口径提醒（先读）**：本文件描述的是**未发版批次 v0.14.2**。
> `build64.sh:106` 的版本真源仍是 `"0.14.1"`；本批次**没打 tag、没发 Release**，已发布的
> `v0.14.1`（Release `468685240`）与 `v0.13.1`（Release `467312772`）的附件**一字未动**。
> 本轮执行依据：`C:\Users\fanqi\Desktop\VimtuOS浏览器现代化清单.md` / `…清单.csv` / `…给Agent的执行指令.md`。
> 55 条逐条回填见同目录 [BROWSER_MODERNIZATION_STATUS_v0142.csv](BROWSER_MODERNIZATION_STATUS_v0142.csv)。

---

## §1 三十秒核对现场（开工前必做）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
git rev-parse HEAD                 # 本轮起点 f60ac53e（HANDOVER_v0141_ready 那次提交）
git log --oneline -3
git status --short                 # 期望只剩： D res/wallpapers/5.jpg  +  ?? Fonts/*
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count   # 期望 0
Select-String -Path build64.sh -Pattern '^VIMTUOS_VERSION='            # 唯一一处，第 106 行，仍是 0.14.1
py -3 tests/js64_test.py --build-only        # 离线自检 8/8（不跑 QEMU）
```

**本轮产物（本地构建，不是发布件）**

| 对象 | 值 |
|---|---|
| `build64/netsurf/lib/libnetsurfcore.a` | 6,473,112 B / 345 个 .o / 1824 个符号 |
| `build64/browser.elf` | **4,603,424 B** sha256 `6C3F6146DAC906D9…`（上限 8,388,608，占 54.9%） |
| `build64/sysdisk.img` | 45,483,520 B |
| `vimtu64-64.iso` | 100,452,352 B |
| `vimtu64-64.img` | 49,678,336 B |
| `build64/nsgenbind/nsgenbind.exe` | 228,608 B（宿主工具，两次构建 sha256 **不同**，见 §7.3） |
| 生成物 `build64/netsurf/gen/duktape/` | 223 个 `.c` + `binding.h`/`private.h`/`prototype.h`/`Makefile` + 2 个 `.inc`，整体 `sha256=723ec977c84e8a98`（**两次运行完全一致**） |

---

## §2 第 0 步：基线复核回执

任务书原文给的基线是 **v0.13.1 时代**的快照，本轮逐条实测后**全部更新**（不更新就会拿错参照物）：

| # | 任务书说法 | 本轮实测 | 结论 |
|---|---|---|---|
| 1 | `main = 77b235eb…`、`build64.sh:88 = 0.13.1` | HEAD `f60ac53e`（→ 本轮改动未提交时的工作区）；版本真源在 **`build64.sh:106`** = `"0.14.1"`，全仓唯一一处 | **过时**，以实测为准 |
| 2 | NetSurf pinned `170d89462442`（`fetch_port_sources.py:19`），不进 git（`.gitignore:82`） | 同上，pin 未变；`.gitignore:82` 确为 `third_party/netsurf/` | 一致 |
| 3 | `/bin/browser` = `2,877,384 B` | 本轮开工前 `build64/browser.elf` = **2,891,648 B**；本轮后 = **4,603,424 B** | 过时（v0.13.1 之后已涨） |
| 4 | JS 现状：`vimtu_jscript_stub.c` include 上游 `none/none.c`；`vimtu_core_stub.c` 的 `fetch_javascript_register()` 是空桩；`netsurf_core_build_win.sh:121-122` 的 handlers 组只编 css/html/image/text | 三条**全部属实**（`:121-122` 原文「javascript/ 要 duktape，不编」） | 一致 → 本轮已改 |
| 5 | `vimtu.c` 的 `build_request()` 只有 GET、`Accept-Encoding: identity`；TLS 1.3 / SNI / CA 已接 | 属实 | 一致 → 本轮**未动** |
| 6 | 复核清单第 8 节 8 条纠错 | 见 §7（**其中第 4 条被本轮实测部分推翻**） | 有修正 |
| 7 | 复核全部 `❓` 项 | 见 §2.1 | 逐条给消解动作 |
| 8 | touched 文件清单 + 证据索引 | 见 §11 / §12 | - |

### §2.1 清单里 `❓` 项的消解动作（逐条，不许写"应该没问题"）

| `❓` 项 | 本轮结论 | 消解动作（下一步谁来做、用什么判据） |
|---|---|---|
| gzip 是否已在 llcache 解 | 未取证 | 改 `vimtu.c` 请求头为 `Accept-Encoding: gzip` 后，夹具返回必 gzip 的 URL，断言 `[VIMTU] fin body=` 字节数 = **解压后**长度且页面文字可读 |
| viewport / 媒体查询 / DPR | 未取证 | 造 `<meta name=viewport content="width=320">` 夹具，断言断行位置（用 js64 的墨迹法量左右边距） |
| 1 MiB 大突发接收 | 未取证 | 夹具发 1 MiB JSON，断言 `[VIMTU] fin body=1048576 content_len=1048576` 且 sha256 与服务端一致 |
| nsgenbind 在 msys2 的可复现性 | **已消解** | `tools/netsurf_gen_bindings.sh --verify`：两次生成物 `sha256=723ec977c84e8a98` 相等（文本产物可复现）；**二进制本身不可逐字节复现**（§7.3） |
| `dukky` 的 POSIX 假设 | **已消解** | 走 `DUK_F_LINUX` 分支，需要 `gettimeofday/strptime/strftime/gmtime_r/setjmp`；`nm third_party/musl/lib/libc.a` 实测**全部有定义**；`libm.a` 是 8 字节空归档但 `floor/pow/fmod/…` 都在 `libc.a` → **不需要 libm、不需要 pthread** |
| QuickJS 体积口径（210 vs 367 KiB） | 不在本轮范围 | 路线 C 不启动；真要启动时以**实编**的 `size browser.elf` 差值为准，不用上游口径 |
| llcache 磁盘缓存接线 | 未取证 | 接 `disc_cache_age` 后断言"重启后同一 URL 的第二次访问不产生 `[VIMTU] fin body` 的网络行" |
| `fetcher.c` 与 XHR 的复用程度 | **已消解** | 生成物里**没有** `xml_http_request.c` / `xhr.c` / `fetch.c` → XHR 必须手搓（复用点只是底层 `vimtu.c` 的取页函数） |
| A/B/C 真实 `size` | **A 已实测** | A = 4,603,424 B（含 duktape + 223 个绑定）；B/C 待做 |
| 100 GiB 真盘扩容 | 仍 UNVERIFIED | 不在本轮范围；按 `HANDOVER_v0131_fhs_sha512.md` §8 第 8 条如实登记 |

---

## §3 P-1 闸门（R1 最高风险）：nsgenbind 跑通了，但先踩到一个**上游静默 bug**

### 3.1 做了什么

1. 拉 `netsurf-browser/nsgenbind` 并 pin：**`bfd1f0ed6c27`**（`2026-11-16T20:29:27Z`，nsgenbind 0.9）。
   已写进 `tools/fetch_port_sources.py` 的 `TARGETS`（第 21 行附近），落 `third_party/nsgenbind/`，
   并把 `third_party/nsgenbind/` 加进 `.gitignore`（与 netsurf 同等对待）。
2. `tools/nsgenbind_build_win.sh`：用 **flex 2.6.4 + bison 3.8.2 + clang(mingw64)** 手工链编出宿主工具
   （不引 `netsurf-buildsystem`，因为它只为了提供 3 步 make 规则）。
   判据行：`[nsgenbind] cc ok=15 fail=0 bin=…bytes=228608 sha256=…`，并**逼它打 usage** 自证能跑。
3. `tools/netsurf_gen_bindings.sh`：`nsgenbind -I content/handlers/javascript/WebIDL netsurf.bnd <out>`
   → **223 个 `.c`**（`binding.c` 30,150 B）+ `binding.h`/`private.h`/`prototype.h`/`Makefile`
   + `generics.js.inc`(19,386 B) / `polyfill.js.inc`(20,368 B)（`tools/mk_js_inc.py` 复刻上游 `xxd -i`+`sed`）。
4. `tools/netsurf_core_build_win.sh` 新增 **`javascript` 组**（227 个源）→ 编进 `libnetsurfcore.a`。

### 3.2 真因（插桩定到的，不是猜）

**现象**：`nsgenbind` 退出码 **0**，输出目录里只有 `-D` 的调试 dump（`binding-ast` / `ir.dot` / `webidl-*.idl-trace`），
`binding.c` / `Makefile` **一个都没有**。跑了三次都一样；`-v` 输出停在 `Mapping 24 dictionaries` 之后（正常终止）。

**根因**：`src/utils.c` 的 `genb_fpath_tmp()`

```c
fpathl = strlen(options->outdirname) + strlen(fname) + 3;      /* ← 不够 */
snprintf(fpath, fpathl, "%s/%s.%d", options->outdirname, fname, getpid());
```

实需 = `strlen(dir) + 1('/') + strlen(fname) + 1('.') + pid 位数 + 1('\0')`，
分配只给 `+3` → snprintf **截断**，临时名变成 `<dir>/binding.c.`（小数点后 pid 一位都不剩）。

**Windows 会剥掉路径尾部的点**（实测：`open("x.c.")` 创建出来的文件叫 `x.c`）。
于是临时文件与目标文件**塌成同一个名字**；`genb_fclose_tmp()` 里"内容相同就删掉临时文件"那一支
`remove(tpath)` 把**刚生成的产物自己删了**，函数仍返回成功 → 退出码 0、零产物。
（`-D` 的 dump 走的是 `genb_fopen()`，不经这条路径，所以只有它们活下来。）

**反证链**：不补丁 → 3 次运行、12 个调试文件、0 个 `.c`；补丁后同一命令 → 223 个 `.c`。

**固化方式**：`tools/nsgenbind_patch_win.py`（幂等，带 `--check` / `--revert`），
并在 `tools/nsgenbind_build_win.sh` 与 `tools/fetch_port_sources.py`（拉取后）各重放一次
—— 与 `netsurf_patch_flex.py` 同一套纪律：**上游手改必须能重放，否则重拉就静默丢失**。

### 3.3 顺带修掉的潜伏 bug（与本次闸门无关，但同一条链上）

`tools/fetch_port_sources.py` 原来一律拼 `/tar.gz/refs/heads/<ref>`。实测：

```
/netsurf-browser/netsurf/tar.gz/refs/heads/170d89462442   -> 404
/netsurf-browser/netsurf/tar.gz/refs/tags/170d89462442    -> 404
/netsurf-browser/netsurf/tar.gz/170d89462442              -> 200 (4,434,444 B)
```

而表里 15 个 pin **全是短 SHA** → 只要 `third_party/` 被删一次，重拉会整排 404。
新增 `url_candidates()`：SHA 形态先试裸 ref，版本串（`v*`/`R_*`）先试 `refs/tags`，并把命中的形态打进 `via=` 字段。

### 3.4 P-1 判据（三条全绿）

| 判据 | 实测 |
|---|---|
| `clean build` 可复现 | 生成物整体 `sha256=723ec977c84e8a98`，**连续两次完全相同**（`tools/netsurf_gen_bindings.sh --verify` 可重复） |
| 生成物落点 | `build64/netsurf/gen/duktape/`（223 个 `.c`，`binding_c=30150`，`Makefile` 里有 `NSGENBIND_SOURCES:=`） |
| `nm` 里出现真实 `js_*` | `libnetsurfcore.a`：`js_T=11`（`js_initialise/js_exec/js_newheap/js_newthread/js_fire_event/js_finalise/js_event_cleanup/js_destroyheap/js_destroythread/js_closethread/js_handle_new_element`）、`duk_T=278`（`duk_eval_string/duk_create_heap/duk_safe_call/…`）、`fetch_javascript_register` 来自上游 `fetcher.c`、`javascript_init` 已定义；`js_initialise` 全库**唯一 1 处定义**（证明 `none/none.c` 没被一起编进去） |

**结论：R1 闸门通过**，不需要"保留日志回报并停工"。

---

## §4 M0 接线（12 条最小改动，逐条落点）

| # | 文件:行 | 改动 |
|---|---|---|
| 1 | `tools/netsurf_core_build_win.sh`（新 `javascript` case） | `SRC_DIRS="content/handlers/javascript"`、`EXTRA=…/dukky.c …/duktape.c`、`GROUP_DEFS=-DDUK_OPT_HAVE_CUSTOM_H`、`EXCLUDE=…/none/none.c` |
| 2 | 同上 `core_cfg()` | 新增 `GROUP_DEFS=""` 复位；编译行改成 `$DEFS $GROUP_DEFS` |
| 3 | 同上 `INC_FLAGS` | 补 `-I…/javascript -I…/javascript/duktape -I$JSGEN`（`binding.h`/`*.js.inc` 是生成物） |
| 4 | 同上 `ORDER` | 加 `javascript`（放在 `handlers` 之后、`desktop` 之前） |
| 5 | 同上（`EXCLUDE` 过滤之后） | javascript 组按目录 glob 收 `$JSGEN/*.c`；**缺生成源直接报错停下**（不给"编过但没接上 JS"的机会） |
| 6 | `user/browser/vimtu_jscript_stub.c` | **删除**（`git rm`）。它 `#include` 上游 `none/none.c`，与 dukky 的 `js_*` 会重复定义 |
| 7 | `user/browser/vimtu_core_stub.c` | **删掉** `fetch_javascript_register()`（现由上游 `fetcher.c` 提供），注释改成"已移除"并留痕 |
| 8 | `user/browser/vimtu_main.c:1384` 后 | `nsoption_set_bool(enable_javascript, true);` + `[BROWSER] js option enable_javascript=%d` 打点 |
| 9 | `build64.sh:1813` 后 | 在 core 构建**之前**跑 `nsgenbind_build_win.sh` + `netsurf_gen_bindings.sh` |
| 10 | `.gitignore:83` | `third_party/nsgenbind/` |
| 11 | `tools/fetch_port_sources.py` | 新增 TARGETS 条目 + `url_candidates()` + 拉取后重放 nsgenbind 补丁 |
| 12 | 新增 4 个工具 + 1 个测试 | `tools/nsgenbind_patch_win.py`、`tools/nsgenbind_build_win.sh`、`tools/netsurf_gen_bindings.sh`、`tools/mk_js_inc.py`、`tests/js64_test.py` |

**最容易漏、漏了就白干的一行是 #8**：`desktop/options.h:127` 的 `NSOPTION_BOOL(enable_javascript, false)` 默认是 **false**，
而 `dukky.c:583` 里那句 `nsoption_set_bool(enable_javascript, true)` 是**被注释掉的**；
`html.c:503` 的 `c->enable_scripting = nsoption_bool(enable_javascript)` 决定 `box_construct` / `dom_event` 走不走脚本路径。
只做编译期接线不做 #8 → 引擎在内存里但**一条脚本都不跑**（这正是"编进去了 ≠ 跑起来了"）。

**没有动**（按任务书边界）：`kernel/**`、`user/wm/**`、`user/vpm/**`、`user/store/**`、任何已发布 tag/Release。

---

## §5 M0 判据（`tests/js64_test.py`：离线 8/8、实机 **9/9**）

### 5.1 夹具（宿主自己发，纯 HTTP + slirp，零键盘）

| 路径 | 内容 | 作用 |
|---|---|---|
| `/` | `<script>` 里 `if (1+2===3 && 0.1+0.2>0.3) { …getElementById→createElement→appendChild→createTextNode… 追加 14 行 }` | 把「Duktape 算术」「libdom 绑定」「DOM 突变后重排」绑在**同一条像素证据**上 |
| `/ctrl` | **逐字节相同、整段 `<script>` 删掉** | 反向对照（`--build-only` 的 B3 就是逐字节比对这两页） |
| `/hang` | `<script>while(true){}</script>` + 正文 | 死循环不冻整机 |
| `/throw` | `<script>throw new Error("boom")</script>` + 正文 | 异常不炸进程 |

### 5.2 实测结果（第二次运行，夹具行宽 60 字符）

| 判据 | 结果 | 实测数字 |
|---|---|---|
| J0 运行期 JS 选项 | PASS | `[BROWSER] js option enable_javascript=1` |
| J1 正文收齐 | PASS | `fin body=886 content_len=886`（与夹具字节数逐字节相等） |
| J2 doms 页墨迹 > 门限 | PASS | ink=**3856**（门限 1500） |
| J3 **反向对照** | PASS | doms=3856 ctrl=**942**，差=**2914**，比=**4.09**（门限 比≥1.30 且 差>1500） |
| J4a hang 页正文仍收齐 | PASS | 1 条 `fin body=276` |
| J4b 死循环 12 s 后内核还活着 | PASS | 串口 12 s **增长 12,479 B** |
| J4c 死循环后仍能截图 | PASS | ink=967 |
| J5a throw 页正文仍收齐 | PASS | 1 条 `fin body=285` |
| J5b throw 之后进程没死 | PASS | `fin` 之后仍有 **53,087 B** 后续打点 |

**判据的门限不是拍脑袋**：`--build-only` 用 1024×768 合成图标定（ctrl=259 / doms=5308），
并断言 `ctrl < INK_MIN < doms`（B6b）——只有静态文字会红、多 14 行会绿；
另加 B7 反向（全白图必须跌到门限下），证明"判据会红"。

### 5.3 本轮**没有**拿到的（不许写成已修）

| 项 | 状态 | 消解动作 |
|---|---|---|
| `document.title='x'` 让**标题栏文字**变 | **UNVERIFIED** | 内核没有把窗口标题变化打成串口行。给 `wl64_surface_set_decor64`（`kernel/wl64.cpp:1543`）加一行"标题变化时打 `[WL64] title id=<id> "<title>"`"（约 4 行、只在变化时打），再断言该行 —— 这是唯一低成本、非 OCR 的路 |
| 10 个 Tab 各跑 1 MiB 数组不 OOM | **UNVERIFIED** | 前端没有"开第 N 个 Tab"的无键盘入口。让 `/etc/browser.home` 支持多行 = 多 Tab（`user/browser` 里逐行开窗口），再断言 `[TAB] n=10` 与无 `OOM` |
| `while(true)` 的 **10 s 超时定时器真的触发** | **部分**：只证明"不冻整机"（J4b），没证明"dukky 超时把脚本掐掉" | 串口里没有 dukky 的超时行。要么把 `netsurf` 类 NSLOG 提级落到串口，要么在 `js_exec` 返回处加一行 `[BROWSER] js exec rc=<n> timed_out=<0/1>` |
| `setTimeout` / `Promise` / 动态 `<script src>` / `querySelectorAll` / 事件冒泡 | 已编入、未取证 | 各自一页夹具，判据沿用 js64 的"串口 + 墨迹 + 反向对照"三件套 |

---

## §6 回归（串行，每套跑完 `qemu-system-x86_64`=0）

> 见 §6.1 的"本轮实跑表"（跑完即时回填；未跑的不许写绿）。

### 6.1 本轮实跑

| 套件 | 结果 |
|---|---|
| `tests/js64_test.py --build-only` | **8/8 PASS**（离线、无 QEMU） |
| `tests/js64_test.py` | **9/9 PASS**（两次运行都是全绿；第一次夹具 29 字符行宽，第二次 60 字符） |
| `tests/version64_test.py` | **8/8 PASS**（`checks=8 ok=8 fail=0`，版本串仍 `VimtuOS 0.14.1`） |
| `tests/browsernet64_test.py` | **8/8 PASS**（3 张 PNG 收齐 + 三色上屏 + 无 pollstall） |
| `tests/browsertab64_test.py` | **19 PASS / 0 FAIL / 0 UNVERIFIED / 0 SKIP** |
| `tests/browserkbd64_test.py` | **全绿**（`[RESULT] OK`） |
| `tests/viewer64_test.py` | **137/137 PASS** |

### 6.2 实跑回执（`regress_v0142_m0.log`，串行、每套跑完 `qemu-system-x86_64`=0）

```
---- version64    (qemu_before=0) ----  RESULT: PASS  checks=8 ok=8 fail=0        qemu_after=0
---- browsernet64 (qemu_before=0) ----  browsernet64_test: 8/8 PASS              qemu_after=0
---- browsertab64 (qemu_before=0) ----  PASS 19 / FAIL 0 / UNVERIFIED 0 / SKIP 0  qemu_after=0
---- browserkbd64 (qemu_before=0) ----  [RESULT] OK（全绿）                       qemu_after=0
---- viewer64     (qemu_before=0) ----  RESULT: PASS  checks=137 ok=137            qemu_after=0
==== DONE 2026-12-04T21:09:48+08:00 ====
```

**判读**：JS 引擎上线后，现有浏览器四套（网络/多 Tab/键盘/图片查看器）与版本、查看器套件**一个都没红**，
说明"删除 `vimtu_jscript_stub.c` + 启用 duktape"没有破坏既有链路。唯一可见变化是 §6.3 的**启动耗时 +3.9 s**。

### 6.3 已知的性能代价（如实登记，不是缺陷但必须写）

同一份 `[BROWSER] load stage` 打点，开机到浏览器首绘：

| 阶段 | v0.14.1（无 JS，历史日志 `browsertab_serial.log`） | 本轮（有 JS） | 差 |
|---|---|---|---|
| `table` | 100 ms 量级 | 100 ms | ~0 |
| `netsurf` | — | 640 ms | — |
| `url` | — | 688 ms | — |
| **`window`** | **1,140 ms** | **5,076 ms** | **+3.9 s** |
| **`firstpaint`** | **2,224 ms** | **6,108 ms** | **+3.9 s** |

判读：`url → window` 之间正是 `browser_window_create()` → `js_newheap()` → `duk_create_heap()` →
`dukky_init()`（注入 `generics.js` + `polyfill.js` + 建 **226 个接口的原型**）。
即 **+3.9 s 是引擎初始化的真实代价**，不是排版/网络问题。
下一批的优化方向（按性价比）：① 原型改惰性创建（首次访问某接口才建）；② 跨窗口复用 heap；
③ 把 `duk_create_heap` 的一次性分配池化。**优化前不要写"浏览器变快了"**。

另：`[WL64] wm TIMEOUT pid=25 still_running=1` 在**本轮之前的历史日志里就存在**
（`browserkbd_serial.log` / `browsertab_serial.log` / `flex_*.log` 全有），**不是本次引入**。

---

## §7 对清单的三处事实纠正（本轮实测）

### 7.1 「67 个 `.bnd` 里没有 XHR/Storage/History/WebSocket/Observer → 全部手搓」——**要分两半看**

nsgenbind 生成的不是"67 个 .bnd 文件对应的 67 个 .c"，而是**WebIDL 里被引用到的全部接口**。
实测 223 个 `.c` 里**确实存在**：

```
history.c 9672 B · storage.c 9013 B · storage_event.c 6518 B · web_socket.c 15266 B
mutation_observer.c 5877 B · mutation_record.c 8935 B · mutation_event.c 9695 B
url.c 17389 B · url_search_params.c 9806 B · xml_serializer.c 3842 B · data_transfer.c 12107 B
canvas_rendering_context2d.c 106190 B · css_style_declaration.c 17072 B · range.c 31981 B
```

**确实没有**：`xml_http_request.c` / `xhr.c` / `fetch.c` / `intersection_observer.c`。

所以正确口径是：**Storage / History / WebSocket / MutationObserver / URL / URLSearchParams / Canvas 的"JS 侧绑定"已经有了，
缺的是它们的 C 实现（方法体）**；XHR / fetch / IntersectionObserver 连绑定都没有，**必须手搓**。
规划 P1/P2 时按这个分，能省掉一大块"重复手搓绑定"的工。

### 7.2 未实现方法清单（`nsgenbind -Wunimplemented` 实跑，1539 条）

`-Wunimplemented` 会逐条打出**没有 C 实现**的方法/属性。总 **1539** 条，按接口取前 18：

```
Document 87 · CanvasRenderingContext2D 82 · HTMLInputElement 70 · HTMLMediaElement 51
MediaController 48 · HTMLTextAreaElement 40 · Window 40 · Element 37 · HTMLElement 32
HTMLAreaElement 31 · HTMLMarqueeElement 30 · HTMLAnchorElement 29 · Range 27
HTMLSelectElement 26 · URL 25 · HTMLButtonElement 24 · WorkerGlobalScope 20 · DrawingStyle 20
```

关心的几个：`EventTarget = 0`（**addEventListener 全绑定**）、`Storage = 6`、`History = 8`、
`MutationObserver = 3`、`URLSearchParams = 6`、`WebSocket = 17`、`URL = 25`。

这张表就是 **M1/M2 的工单**：先补"网页最常见且未实现条数少"的（Storage 6 / History 8 / MutationObserver 3），
再动 Document 87 / Element 37 这种大头。

### 7.3 nsgenbind 的**文本产物可复现、二进制不可复现**

- 223 个 `.c` + 4 个头 + Makefile + 2 个 `.inc` 的内容哈希两次相同 → **生成链可复现**（这是真正要保证的）。
- `nsgenbind.exe` 本体两次构建 sha256 不同（`54c43e8e5471e0a1` vs `b26872a9a1391d95`）
  —— mingw 链接会带时间戳/路径。**不修**（它只是构建期工具，不进镜像），但要写清楚，避免别人拿二进制哈希当可复现证据。

---

## §8 不许回退的修复（回归闸门）

- `javascript` 组**必须在** `ORDER` 里，且缺生成源时**报错停下**（不许静默跳过 → 那会回到"编进 99 个文件但没有 JS"）。
- `EXCLUDE=content/handlers/javascript/none/none.c`：`none.c` 与 duktape **互斥**，一起编就是 `js_*` 重复定义。
- `vimtu_core_stub.c` 里**不许**再加回 `fetch_javascript_register`（重复定义）。
- `nsoption_set_bool(enable_javascript, true)` + `[BROWSER] js option enable_javascript=` 打点（D 判据 J0 依赖它）。
- `tools/nsgenbind_patch_win.py` 必须在**每次** `nsgenbind_build_win.sh` 与 `fetch_port_sources.py` 之后重放。
- js64 的 J3 反向对照（`ctrl` 页必须逐字节 = doms 页删掉 `<script>`），不许为了变绿放宽。
- `INK_MIN` 必须卡在合成图标定的 `ctrl` 与 `doms` 之间（B6b），不许"看数字不对就调门限"。
- 8 MiB 单文件上限：`browser.elf` 4,603,424 B。**再涨 3.7 MiB 就会撞墙**，B 路线（XHR/存储/重排）前先算体积账。

---

## §9 本轮新踩的坑（下轮别重复）

1. **`Select-Object -First N` 会提前关管道把子进程杀掉**。我用 `nsgenbind … | Select-Object -First 40` 时，
   进程在写到第 40 行输出时被终止，表现成"退出码 0 但产物不全"——和真正的 bug 长得一模一样。
   查工具输出一律 `Start-Process -RedirectStandardOutput` 落文件，或 `> file 2>&1` 之后再 `Select-Object`。
2. **不要拿"退出码 0"当成功**。nsgenbind 那个 bug 全程退出码 0、`-v` 正常结束、stderr 干净。
   只有"产物清单 + 内容哈希"才是判据。
3. **判据几何/门限必须来自测量**。我第一版 J2 门限是拍的（12000，拿 320×240 合成图猜的），
   被自己的 `--build-only` B6 当场打红；改成 1024×768 合成图标定 + "门限必须卡在两侧实测值之间"才站得住。
4. **"不冻整机"不能只看"截图里有像素"**（任何截图都有像素）。要在**机器还活着的时候**等 N 秒看串口是否还在涨（J4b）。
5. **`detail` 文案不能写死**。第一版 `J4a` 的 detail 恒为"无 fin body 行"，红灯/绿灯都打印这句 → 报告会自己骗自己。
6. Windows 会**剥掉文件名尾部的点**（`x.c.` → `x.c`）。任何"用 pid/时间戳做临时文件名"的代码在 Windows 上都要复核缓冲区长度。
7. `third_party/` 里的上游手改**必须**固化成 `tools/*_patch*.py` 并能 `--revert`；本轮 nsgenbind 补丁就是这么救回来的。

---

## §10 未完成项与下一批（明确：以下都没开工）

**M1（DOM 可编程）—— 下一步主线，按 §7.2 的工单排序**

1. 补 `Storage`（6 条）、`History`（8 条）、`MutationObserver`（3 条）的 C 实现 —— 数量最少、网页最常用。
2. `vimtu_js_runtime.c`（独立栈 / 超时 / 异常隔离 / 与帧循环分时）+ `vimtu_relayout.c`（DOM 突变 → relayout + 脏矩形）。
   注意：`appendChild` 路径的重排**已经生效**（js64 J3 的 2914 墨迹差就是证据），但 `style`/`classList`/`remove` 未验。
3. 7 项自动断言（计数器点击 20 次 / 折叠菜单 / `setTimeout` 300 ms 插元素 / 动态 `<script src>` /
   `document.write` / `querySelector(All)` / 200 KB JSON 渲染表格）→ 全部并入 `tests/js64_test.py`，一条一个 `check()`。
4. 反向对照必须登记：百度首页（227 B JS 占位页）仍空白、所有 SPA 仍打不开、登录态仍不可用。

**M2（能拿数据）**：先补 `vimtu.c` 的 POST / 请求体 / `Content-Length` 与 gzip，再手搓 `vimtu_xhr.c` / `vimtu_cors.c`。

**P0/P1 遗留（与浏览器并行的那条线，本轮没动）**：读盘 DMA（PATA PIO 每扇区 DRQ 握手 ≈280 KB/s）、
`store_min64_test` 实机拖拽、`frameprobe allow=1` 复现 —— 详见 `HANDOVER_v0141_ready.md` §7。

**发版轮**：`build64.sh:106` → `0.14.2` + 同步 `tests/version64_test.py` 期望串 + 重跑 version64；
附件事后**双向核对**旧 Release 未动。

---

## §11 touched 文件清单（逐路径）

**新增（4 个工具 + 1 个测试 + 1 个 CSV）**
```
tools/nsgenbind_patch_win.py                      幂等补丁（--check/--revert）
tools/nsgenbind_build_win.sh                      宿主工具构建（flex/bison/clang）
tools/netsurf_gen_bindings.sh                     绑定生成（--verify 可复现比对）
tools/mk_js_inc.py                                generics.js/polyfill.js -> .inc（等价 xxd -i）
tests/js64_test.py                                M0 判据（离线 8/8 + 实机 J0–J5）
docs/handover/BROWSER_MODERNIZATION_STATUS_v0142.csv   清单 55 条逐条回填
```

**修改**
```
.gitignore                          +third_party/nsgenbind/
build64.sh:1813                     在 core 构建前跑 nsgenbind + 绑定生成
tools/netsurf_core_build_win.sh     新增 javascript 组 + INC_FLAGS/ORDER/GROUP_DEFS/生成源 glob
tools/fetch_port_sources.py         +nsgenbind TARGETS、url_candidates()（修 SHA pin 404）、拉取后重放补丁
user/browser/vimtu_main.c:1384      +nsoption_set_bool(enable_javascript, true) + 打点
user/browser/vimtu_core_stub.c      删 fetch_javascript_register()（改注释留痕）
```

**删除**
```
user/browser/vimtu_jscript_stub.c   （git rm；它 include 上游 none/none.c）
```

**scratch 落点（不提交）**：`$PI_SCRATCH_DIR` 下 `build_m0.log`、`js64_run1.log`、`js64_run2.log`、
`js64_{doms,ctrl,hang,throw}.{log,ppm}`、`unimpl.err`（1539 条未实现）、`regress_v0142_m0.log`、
`ng_build.log`、`p1_evidence.log`、`probe_codeload.py`、`build_nsgenbind.sh`、`nm_js.sh`。

---

## §12 证据索引（结论 → 出处）

| 结论 | 证据 |
|---|---|
| nsgenbind 在 msys2 能编、能跑 | `[nsgenbind] cc ok=15 fail=0 bin=…228608` + `--vimtu-selftest` 打出 usage |
| 绑定生成 223 个源且可复现 | `[jsgen] genbind ok files=223 binding_c=30150 makefile=1`；`[jsgen] sources=223 sha256=723ec977c84e8a98`（两次相同） |
| JS 真编进 core | `[core:javascript] cc ok=227 fail=0 archive=4283796 symbols=623`；`nm js_T=11 / duk_T=278` |
| 引擎在内存里但**没跑**是另一个坑 | `desktop/options.h:127` 默认 false + `dukky.c:583` 那句被注释 + `html.c:503` 的门控；修法见 §4 #8 |
| 页面脚本真执行且结果上屏 | `[BROWSER] js option enable_javascript=1`；js64 J2/J3：ink 3856 vs 942（比 4.09、差 2914） |
| 死循环不冻整机 | js64 J4b：12 s 串口 **+12,479 B** |
| 异常不炸进程 | js64 J5b：`fin` 之后仍有 **53,087 B** 打点 |
| 体积没撞 8 MiB 墙 | `browser.elf` 4,603,424 B / 8,388,608 B = 54.9% |
| 引擎初始化的真实代价 | `load stage=window` 1,140 → 5,076 ms；`firstpaint` 2,224 → 6,108 ms |
| Storage/History/WebSocket 绑定**存在** | 生成物 `storage.c 9013` / `history.c 9672` / `web_socket.c 15266` / `mutation_observer.c 5877` |
| 未实现方法总数 | `nsgenbind -Wunimplemented` → **1539** 条（`Document 87`、`EventTarget 0`、`Storage 6`、`History 8`） |
| SHA pin 的下载 URL 曾是坏的 | `probe_codeload.py`：`refs/heads/<sha>` 404、裸 `<sha>` 200 |

---

## §13 收尾口径

- 版本串仍 `0.14.1`；**未打 tag、未发 Release**；`v0.14.1` / `v0.13.1` 的附件一字未动。
- 收尾必须同时满足：`qemu-system-x86_64` = 0、`git status --short` 只剩 ` D res/wallpapers/5.jpg` + `Fonts/*`
  → 那时只能说"**零未提交的代码改动**"，不能说"工作区干净"。
- 本轮**没有**做的事，一条都不许在下一次报告里写成"已修"：M1 的 7 项断言、XHR/CORS/fetch、gzip/POST、
  CSS Grid、WebP、woff2、`document.title` 文字判据、10 Tab OOM、10 s 超时定时器触发。
