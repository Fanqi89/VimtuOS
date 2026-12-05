# HANDOVER v0.14.2 第二轮（浏览器 M1/M2）—— 打点通道 / 胶水二分 / 定时器定因

> 版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**。
> 上一份：[HANDOVER_v0142_browser_m1m2.md](HANDOVER_v0142_browser_m1m2.md)（M1/M2 第一轮，含三根因）。

---

## §1 本轮结论（一句话版）

| 交接单 §5 步骤 | 状态 | 判据 |
|---|---|---|
| 1. 两条 JS 打点改 `write(1)` | **绿** | `js64_test` J5c/J5d，实机 `[JS] error name=Error line=1 file=?inline script? msg=boom` |
| 2. Glue 二分（6 段） | **绿** | `js_m2_test --case glue --glue a,b` 的 G1–G6，9 次开机全 6/6 |
| 3. M1-2（setTimeout）定位 | **未绿**，但机制已定死 | 见 §3 |
| 4. M1-3/M1-4 C 实现 | 未开工 | §5 给了新证据（三条结论与第一轮判断不同） |
| 5. M2 收口 / 6. M3 | 未开工 | 需先把 §4 的"重建盒树"修好 |

---

## §2 第 1 步：打点通道 + 一条事实纠正

- `tools/netsurf_patch_js.py` hunk1/hunk2：`fprintf(stderr,…)` → `write(1,…)`
  （`#ifndef` 守卫的 `vimtu_js_emit()`，短写循环写满；`<unistd.h>`）。
- 新判据 `tests/js64_test.py` **J5c**（throw 页必须打出该行）+ **J5d**（无异常页 0 条）。
- **纠正第一轮 §3.3 第 1 条**：旧镜像串口里本来就有 `[JS] error …`。
  当时判红的原因是判据正则 `file=(\S+)` 被 `?inline script?` 里的空格打断，
  **不是** fprintf 到不了串口。打点仍统一到 `write(1)`（少一个变量），但别再复述旧结论。

---

## §3 M1-2：定时器没坏，坏在"样式冻结"

### 3.1 打点（`tools/netsurf_patch_js.py` hunk4，`Window.bnd`）

```
[JS] timer add ms=300 handle=0
[JS] timer fire handle=0 repeating=0      ← 回调被执行
[JS] console lvl=log msg=m12 body ran     ← 页内 __vimtu_log 直接打点：函数体跑了
[JS] console lvl=log msg=m12 el=ok before=sw after=sw ok2   ← DOM 真的改了
（像素：M1-2 = 0）
```

⇒ 元素取到了（`getElementById` 是纯 DOM 全树 DFS）、`classList.add` 生效了
（`sw` → `sw ok2`，走 `dom_tokenlist_add` → `set_attribute` → 派发 `DOMAttrModified`）、
回调也跑了 —— **缺的是"改了 DOM 之后重算样式并重建盒树"**。

### 3.2 机制（勘察 + 代码）

- CSS 级联全仓**只有一个调用点**：`box_construct.c` 的 `box_get_style()` → `nscss_get_style()`，
  结果冻结在 `box->style` 上。
- `html_reformat()` 只做几何（`layout_document`），**不会重选样式**。
- 盒树在解析完成时异步建好（`html_finish_conversion` → `dom_to_box` → 0ms 排期），
  早于 300 ms 定时器。
- 上游在 `html_finish_conversion()` 开头明确拒绝"动态文档"（"NS layout is static"）。

### 3.3 第一版修法为什么被回退（必须记住）

`tools/netsurf_patch_html.py` **hunk 6**（已回退，常量与注释保留）：DOM 变更后
`html_free_layout()` + 销毁 `select_ctx` + 重新 `dom_to_box()`（自带 done 回调，
因为上游 `html_box_convert_done()` 会 `dom_hubbub_parser_destroy(NULL)` 直接崩）。

实机结果：`[HTML] rebuild` 出现 **1 次**、`[HTML] rebuild done` **0 次**，
整页被清空（M1-1 从 1081 px 掉到 0）。

下一轮的正确顺序（建议）：
1. 只在**首次转换已完成**时重建：先判 `htmlc->layout != NULL && htmlc->box_conversion_context == NULL`；
2. 重建期间禁止再次进入（除 `vimtu_rebuild_pending` 外再加一个 in-flight 标志）；
3. 失败要能回退：done 回调 `success == false` 时打点并保留旧盒树（即先建新树成功再换）；
4. 判据仍是 js_m1 色块法，并且每次都要同时看 `M1-1` 有没有掉（这就是本轮抓到的回归）。

---

## §4 第 4 步的新证据（与第一轮判断不同，勿再照抄旧结论）

| 项 | 第一轮说法 | 本轮证据（生成物逐字读） |
|---|---|---|
| `Document::write` | "方法体没有" | **已实现**：`build64/netsurf/gen/duktape/document.c:861-905`，`#line 27 "Document.bnd"`，走 `htmlc->parser` + `dom_hubbub_parser_insert_chunk`。转换完成后 parser 被销毁 → 只剩 `no parser` 静默返回。 |
| `document.write` 为何 0 px | 绑定缺 | `HTML` 转换完成即 `dom_hubbub_parser_destroy`；`insert_chunk` 的返回码在 libdom hubbub 绑定里被丢弃（`parser.c:982-989`）。真因在 **hubbub 的 insert_chunk 路径**，不在 NetSurf 绑定。 |
| `querySelector(All)` | "未实现" | **空桩**：`document.c:1434-1463` / `1465-1494`，函数体只有 `return 0;`，连 `#line` 都没有（来自 WebIDL `ParentNode`，`Document.bnd` 里根本没有这两个方法）。 |
| `classList.add` | — | `dom_tokenlist_add` → `reify` → `set_attribute` → 派发 `DOMAttrModified`（`tokenlist.c:490-513` / `221-266`） |

推论（下一轮选型）：
- `querySelector(All)` 最省的实现是**在 JS 胶水里补**（`getElementsByTagName` + class/id 过滤），
  不必改 nsgenbind 再重生成 223 个文件；胶水已有运行期段掩码，可加一个 `selector` 段。
- `document.write` 要么放弃（上游语义只在解析期），要么在解析期路径上补 —— 不建议现在碰。

---

## §5 本轮新增/改动文件

```
tools/netsurf_patch_js.py        +hunk4（Window.bnd 定时器打点）、hunk1/2 改 write(1)
tools/netsurf_patch_html.py      新：dom_event.c（订阅 DOMAttrModified + 重排/打点）+ html.c（open/close 打点）
                                 ★ hunk6（重建盒树）已回退，常量保留并按注释说明
tools/netsurf_gen_bindings.sh    生成之前先打 .bnd 补丁（顺序陷阱）
tools/netsurf_core_build_win.sh  每次编 core 前重放 netsurf_patch_html.py --which both
tools/fetch_port_sources.py      拉取后重放上面两个补丁
user/browser/vimtu_js_bridge.c   胶水段掩码搬到运行期（URL ?glue=a,b）
user/browser/vimtu_main.c        vimtu_js_bridge_init(start_url)
tests/js64_test.py               +J5c/J5d
tests/js_m2_test.py              +--case glue --glue a,b（G1–G6）
tests/js_m1_test.py              m1a 定时器回调改成可观测（__vimtu_log）、+--glue
```

## §6 打点契约（新增部分，判据按它计数）

```
[JS] timer add ms=<n> handle=<h>              排期（Window.bnd）
[JS] timer fire handle=<h> repeating=<0|1>    回调被泵到（Window.bnd）
[JS] glue segs=<csv>                          段掩码到得了 duktape global（桥）
[HTML] mut evt                                变更事件到达回调（dom_event.c 入口）
[HTML] mut tag=<n> bw=<0|1>                   走到 default 分支（含 bw 是否为空）
[HTML] open bw=<0|1> / [HTML] close           content_open / html_close
[HTML] rebuild / [HTML] rebuild done ok=<0|1> （hunk6，当前未启用）
```

## §7 收尾口径

- 版本串仍 `0.14.1`；未打 tag、未发 Release；旧 Release 附件未动。
- 本轮**已完成**：打点通道 + 判据、胶水 6 段/7 段全集全绿、M1-2 定因（含"DOM 真改了"的实证）。
- 本轮**未完成**（不许写成已修）：M1-2（0 px）、M1-3、M1-4、M2 收口、M3、30 站扫描。
- 镜像状态：`build64/sysdisk.img` 为**可用**镜像（M1-1 = 1081 px），hunk6 已回退。

---

## §8 附：hunk 6 v2（带闸门的原地重建）实机结果 —— 仍失败，已停用

在 §3.3 的"下一轮正确顺序"之上做了 v2：

1. 闸门：只有 `htmlc->layout != NULL && htmlc->box_conversion_context == NULL` 才重建；
2. `html_free_layout()` 之后 **`htmlc->bctx = NULL; htmlc->layout = NULL;`**
   （真因：该函数只 `talloc_free(bctx)`、不置 NULL，第二次 `dom_to_box` 会复用已释放的
   talloc 上下文）；
3. 忙时**有界重试**（50 ms × 40 = 2 s 上限），而不是直接丢弃；
4. 重建完成回调里 `browser_window_schedule_reformat(c->bw)`；dom_event.c 不再自己发起重排
   （重建窗口期 `layout == NULL`，那一刻重排就是野指针）。

实机（`js_m1_a.log`）：

```
[JS] timer fire handle=0 repeating=0
[JS] console lvl=log msg=m12 el=ok before=sw after=sw ok2
[HTML] rebuild wait n=1
[HTML] rebuild wait n=2
[HTML] rebuild wait n=3
[HTML] open bw=1
[HTML] rebuild            ← 重建真的起来了
（此后 [BROWSER] tick 归零，只剩 nr=11/nr=9 的 4K munmap/mmap —— talloc 在释放/分配）
[HTML] rebuild done       ← 始终没有
```

⇒ 结论：**"释放旧树 → 原地重建"这条路在本平台的 talloc/4K-mmap 分配器上不可行**，
第二次转换再也回不来。已按纪律停用（常量与两版原因写在 `tools/netsurf_patch_html.py`
的 html 分支注释里），并重建镜像复跑确认 `M1-1 = 1081 px`、`tick` 正常、`qemu=0`。

下一轮的正确方向是**影子 content**：`html_content` 浅拷贝一份（独立的
`bctx`/`layout`/`select_ctx`），在副本上跑 `dom_to_box`；成功后只交换这三个字段，
失败则整份丢弃、旧树原封不动（勘察已确认 `box_construct` 只从 `htmlc` 取
`select_ctx`/`media`/`unit_len_ctx`，所以副本可行）。

## §9 影子 content（hunk 6 v3）实机三步判据结果

实现：`html_content` 浅拷贝 → 副本上 `dom_to_box`（独立 bctx/select_ctx，parser/jsthread 置 NULL）
→ 成功才交换 `bctx`/`layout`/`select_ctx` 并发 reformat；失败 `talloc_free` + `css_select_ctx_destroy`
+ `free`，本体一个字节不动。故意失败开关：URL 带 `htmlfail`（`js_m1 --extra-q htmlfail=1`）。

| 判据 | 结果 | 实机证据 |
|---|---|---|
| 1 故意失败 | **PASS** | `shadow wait n=1..3` → `shadow forcefail` → `shadow done ok=0` → `shadow dropped`；M1-1 = **1081 px**、`[BROWSER] tick` 12 条、页面不白、无残留 |
| 2 成功路径 | **FAIL** | `shadow start` 之后 **没有** `shadow done`，`[BROWSER] tick` 掉到 4 —— 副本上的 `dom_to_box` 依然不回 |
| 3 回归 | 未执行 | 判据 2 未绿，按序停 |

结论：影子方案解决了"失败可回退"（判据 1 达成，这是 v1/v2 都没有的能力），但
**副本上的第二次盒树转换在实机上仍然不收敛**，和 v2 同一症状。下一步应抓
`box_construct.c` 的续跑（它每 10 个元素 `guit->misc->schedule(0, convert_xml_to_box, ctx)`
一次，返回值被丢弃）——很可能第二次转换所需的某个 `content` 侧状态在副本上是空的。
镜像已回退到 hunk6 停用状态并复跑确认 M1-1 = 1081 px。

## §10 插桩第二轮：两条判据被推翻 + 头号嫌疑换成调度器去重

1. **[BROWSER] tick 有 12 条硬上限**（imtu_main.c:1545 	icks < 12u，t=2..24ms）：
   所以此前"tick 归零 = 浏览器死了"的判定**不成立**；真正证据只有"done 缺失 + 页面空白"。
2. **调度器去重键是 (cb,p) 且不含代次**（imtu_table.c:112/133），而 dom_to_box 的 ctx 是
   malloc 的、ree 后地址可复用 ⇒ 第二趟转换的续跑定时器可能被 	imer_remove 静默删掉，
   表现为"停在 10 个节点处再也不动"。头号嫌疑换成这一条。
   插桩已加 ctx=%p（[BOX] start/yield 带 ctx），cc ok=37 fail=0，待带影子代码的那次开机读。
3. 静态确认：convert_xml_to_box/ox_construct_element/ox_special.c/ox_normalise.c
   **一次都没有** content_* 调用，也不读 ase.active/status/locked；转换路径只读
   encoding/base_url/quirks/select_ctx/universal/media/unit_len_ctx/bctx 与 orms/frameset/iframe。
   ⇒ 副本 memcpy 在这些字段上是可用的；真正会碰 c->bw 的只有 html_fetch_object 的**异步回调**。
