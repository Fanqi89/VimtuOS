# HANDOVER_v0141_timer_callback_conflict —— «定时器去重误删盒树续跑» 根因交接

> **口径**：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 本文记录 v0.14.2 未发版批次里**最后一次排查的案发现场**，以及下一轮唯一该动的手术部位。
> 前序：[HANDOVER_v0142_browser_m1m2.md](HANDOVER_v0142_browser_m1m2.md)、
> [HANDOVER_v0142_browser_m1m2_round2.md](HANDOVER_v0142_browser_m1m2_round2.md)（§9/§10 已含本轮前半）。

---

## §1 现场快照

| 项 | 值 |
|---|---|
| HEAD | `d8bbff28`（本轮封存提交见 `git log -1`） |
| 镜像状态 | `build64/sysdisk.img` = **可用**版本：`js_m1_test --case m1a` → `M1-1 = 1081 px`、`[BROWSER] tick` 12 条、`qemu=0` |
| hunk 6（重建盒树） | **停用**（v1/v2/v3 全部实机失败，常量与原因在 `tools/netsurf_patch_html.py` 的 html 分支注释里） |
| box 插桩 | **在树**（`third_party/.../box_construct.c`，人工落盘；`cc ok=37 fail=0`），带 `ctx=%p` |
| 判据 | `js64_test --build-only` 8/8、`js_m1_test --build-only` 8/8、`js_m2_test --build-only` 5/5 |

---

## §2 核心根因：定时器 (cb,p) 去重 与 `dom_to_box` 的 ctx 指针复用冲突

### 2.1 NetSurf 侧：盒树转换是"分批 + 自续跑"

`third_party/netsurf/content/handlers/html/box_construct.c`：

- `dom_to_box()`（约 1339）每次 `malloc(sizeof(struct box_construct_ctx))` 新建 ctx，
  填 `ctx->content/ctx->n/ctx->cb/ctx->bctx`，`*box_conversion_context = ctx`，
  然后 `guit->misc->schedule(0, convert_xml_to_box, ctx)` 起跑。
- `convert_xml_to_box()`（约 1241）是**分批**的：`do{...}while (++num_processed < 10)`，
  每批最多 10 个节点；还有活就 `guit->misc->schedule(0, convert_xml_to_box, ctx)` **续跑**（约 1324），
  跑完（或失败）才 `ctx->cb(ctx->content, true/false)` 并 `free(ctx)`（1249/1263/1275/1308）。
- ⇒ **续跑的唯一凭据就是 (回调函数, ctx 指针)** 这一对，且 ctx 会在完成时 `free` ——
  下一次转换极可能拿到**同一个地址**。

### 2.2 前端侧：去重键就是 (cb,p)，且"取消"不保证真摘到

`user/browser/vimtu_table.c`：

- `vimtu_misc_schedule(t, cb, p)`（122-152）：
  ```c
  (void)timer_remove(callback, p);          /* :133 先摘同 (cb,p) —— 等价于"重置到期时间" */
  if (t < 0) return NSERROR_OK;             /* :135-137 负值 = 取消 */
  nt->due_ms = mono_ms() + t; nt->next = g_timers; g_timers = nt;   /* :145-150 头插 */
  ```
- `timer_remove()`（106-120）：按 `t->callback == callback && t->p == p` 找**第一个**匹配项，命中即 `free` 并 return true。
- `vimtu_schedule_run()`（155-207）：先把到期项整体摘到本地 `run` 链，再逐个执行、执行后 `free(run)`；
  回调内部再 `schedule` 只会往 `g_timers` 里加，不会踩遍历。

### 2.3 冲突链（这就是"第二次转换停在 ≤10 个节点、done 永不到"的机制）

1. 第一趟转换 A 在 `g_timers` 里挂着一个续跑项 `(convert_xml_to_box, ctxA)`；
2. 触发第二趟转换 B（影子 content / 重建）：`dom_to_box` 里 `malloc` 出的 `ctxB`
   **地址恰等于 ctxA**（A 完成时已 `free`，或 A 仍在跑但地址已被回收复用）；
3. B 起跑时 `schedule(0, convert_xml_to_box, ctxB)` → `timer_remove(cb, ctxB)` 命中的是
   **A 的续跑项**（键相同），把它静默摘掉并 `free`；
4. A 或 B 里有一趟从此再也没有续跑定时器 → 它永远停在"本批 ≤10 个节点"，
   `ctx->cb` 永不执行 ⇒ 上层看到的就是**"进了函数、`[BOX] step` 有、`done` 没有"**。

补充两条同源隐患（同一处代码，别单独修）：

- `schedule(-1, cb, p)` 在"摘不到"时**也返回 NSERROR_OK**（:135-137），
  所以 `cancel_dom_to_box()`（box_construct.c:1355-1369）的"取消成功"是假象；
  若在 cb 自身栈帧上取消，回调返回后又 `schedule(0,…)` 重新入队 → `free(ctx)` 后的 **UAF 窗口**。
- 去重键不含"代次"，因此两个**不同**的转换在调度器眼里是**同一个定时器**，
  这是接口层的语义缺口，不是实现 bug。

### 2.4 已排除的其它解释（避免下一轮重复排查）

| 解释 | 为何排除 |
|---|---|
| 前端调度器有回调预算/上限把 B 掐了 | `vimtu_schedule_run` 无计数跳出，`g_sched_runs` 只做诊断；唯一"10"是 NetSurf 的**每批节点数** |
| B 被自己的 schedule 踩坏链表 | run 链是独立快照，回调内 schedule 只进 `g_timers` |
| 转换路径调了 `content_*` 把副本弄坏 | 静态确认：`convert_xml_to_box`/`box_construct_element`/`box_special.c`/`box_normalise.c` **0 处** `content_*`，也不读 `base.active/status/locked` |
| 副本字段缺失 | 转换路径只读 `encoding/base_url/quirks/select_ctx/universal/media/unit_len_ctx/bctx`（+`forms/frameset/iframe`），memcpy 副本这些字段都可用；只有 `html_fetch_object` 的**异步回调**才碰 `c->bw` |

### 2.5 还差最后一步取证（插桩已就位，未跑）

`box_construct.c` 里已加（纯诊断、`cc ok=37 fail=0`）：

```
[BOX] start run=<n> i=0 ret=<schedule 返回码> ctx=<p>
[BOX] step  run=<n> i=<num_processed> ret=-1 ctx=<p>
[BOX] yield run=<n> i=<num_processed> ret=<schedule 返回码> ctx=<p>
```

判读口径：**run=1 与 run=2 的 `ctx=` 若相同 ⇒ §2.3 成立**（地址复用 + 去重误删）；
若 `yield` 的 `i` 不增 ⇒ 另有原地打转的循环（次要分支）。

---

## §3 被推翻的结论：`[BROWSER] tick` 归零 ≠ 浏览器死亡

- `user/browser/vimtu_main.c:1545`：`if (ticks < 12u && now_ms() >= next_tick)`，
  每次 `ticks++` 且打印 `t=ticks*2` ⇒ **总共只有 12 条**（t=2..24ms），打完就永久不再打印。
- 所以 v1/v2/v3 那三轮里"tick 归零 ⇒ 浏览器任务死了"的判定**作废**。
  有效证据只有：**完成回调缺失**、**页面空白 / `M1-1` 掉到 0**、**出现 talloc 的 4K `mmap/munmap` 系统调用**。
- **教训（写进纪律）**：任何"存活信号"必须**无条件周期打印**（不能带条数上限），
  否则"日志停了"会被当成"进程死了"。下一轮要么加一个不限条的 `[BROWSER] beat`，
  要么判据只认"业务完成打点"。

---

## §4 已经钉死的其它事实（下一轮不必重查）

1. **M1-2 的真因在"样式冻结"，不在定时器**：
   `[JS] timer add ms=300 handle=0` → `[JS] timer fire handle=0` →
   页内直调 `__vimtu_log`：`m12 el=ok before=sw after=sw ok2`（**DOM 真的改了**）而像素 0。
2. **CSS 级联全仓只有一个调用点**：`box_construct.c:290` 的 `box_get_style()` → `nscss_get_style()`；
   结果冻结在 `box->style`；`html_reformat()` 只做几何（`layout_document`）。
   上游在 `html_finish_conversion()` 开头明确拒绝"动态文档"（"NS layout is static"）。
3. **`getElementById` 是纯 DOM 全树 DFS**；`classList.add` 走
   `dom_tokenlist_add → reify → dom_element_set_attribute → 派发 DOMAttrModified`（libdom）。
   NetSurf 原先只订阅 `DOMNodeInserted/DOMSubtreeModified` 且 `default:` 分支空转 —— 已补（hunk 2/3）。
4. **`[HTML] open bw=1` 只出现一次，且页面的所有 DOM 变更都早于它**（59 条 mut 全部 `bw=0`）。
5. `Document::write` **已实现**（走 `htmlc->parser`），但转换完成即 `dom_hubbub_parser_destroy`；
   `querySelector(All)` 是**空桩**（`return 0;`，来自 WebIDL `ParentNode`）。
6. `html_free_layout()` 只 `talloc_free(htmlc->bctx)`，**不置 NULL**（v1 的崩因）。
7. `html_box_convert_done()` 会 `dom_hubbub_parser_destroy(c->parser)`（不判空）+
   `content_set_ready()`（内含 `assert(c->locked)`）⇒ 第二次转换**绝不能复用**它。

---

## §5 下一轮最高指令：只动「ctx 地址复用」这一处

### 方案 A（**首选**）：阻断 ctx 地址复用 —— 零语义改动

`box_construct.c` 里 4 处 `free(ctx)`（1249 / 1263 / 1275 / 1308）改为不真正释放：

```c
/* vimtu: 退役而不释放 —— dom_to_box 的续跑以 (cb,ctx) 为键，
 * ctx 地址一旦被复用，前一趟的续跑定时器会被 timer_remove 静默摘掉。 */
static void *vimtu_ctx_retire(void *p)
{
	static void *ring[64];
	static unsigned idx;
	ring[idx++ & 63] = p;   /* 保留最近 64 个地址，阻止立即复用 */
	return p;
}
```

- 代价：每次转换泄漏 ~100 B（一个 ctx），有界（环形数组 64 槽）。
- 好处：**不碰前端调度器契约、不碰 NetSurf 语义**，去重误删从物理上不可能发生。
- 判据：装回影子 content 后一次开机，`[BOX]` 应出现 `run=2` 且 `ctx=` 与 `run=1` 不同、
  `yield i` 单调增、最终 `[HTML] shadow done ok=1` + `shadow swapped` + `M1-2` 像素 > 400。

### 方案 B（备选，动契约）：给前端定时器加"代次"

- `vimtu_table.c` 的 `timer_remove` 改为**只摘未在执行的项**，并且 `schedule(-1)` 只有在
  **真的摘到**时才返回 `NSERROR_OK`（恢复上游 `html.c:1214` 依赖的语义）；
- `g_timers` 每项加 `uint32_t seq`，`vimtu_misc_schedule` 用 `(cb,p,seq)` 记账，
  但**去重仍按 (cb,p)**（否则破坏"重置到期时间"契约），只把"摘到了哪个代次"打点出来。
- 只在方案 A 被证伪（`ctx` 对拍显示两趟相同但仍有 done 缺失以外的问题）时才上。

### 明确**不要**做的事

- 不要再试第四版"原地释放旧树 + 重建"（v1/v2/v3 已三次失败，机制已清楚）。
- 不要动 `content_set_ready` / `html_box_convert_done` 的调用次序。
- 不要开 M3（llcache 磁盘缓存 / WebP / Grid / 30 站扫描）。

---

## §6 下一轮的执行顺序（每步一开机，不整跑刷次数）

1. 带着**现有插桩**装回影子 content（hunk 6 v3），**只加方案 A 的 retire**；
   一次整跑 → 读 `[BOX] start/step/yield` 的 `ctx=` 与 `i` 序列。**这一步就能定案**。
2. 若 `run=2` 走到 `[HTML] shadow done ok=1` + `shadow swapped`：看 `M1-2` 像素（判据 2），
   再看 `M1-1` 是否仍 1081（判据 1 已单独验证过"故意失败可回退"：`htmlfail` 开关）。
3. 判据 3 回归：`js64`（M0）、`browsertab64`、`viewer64`、`js_m1 m1a`，每套后 `qemu=0`。
4. 全绿后按纪律：`build64.sh:106` → `0.14.2` + 同步 `tests/version64_test.py` + 重跑 version64
   + 双向核对旧 Release 附件未动，然后才谈 tag/Release。

---

## §7 本轮改动清单（便于回滚/接手）

```
tools/netsurf_patch_html.py          幂等补丁：dom_event.c(1-4) + html.c(5i/5a/5b) + box_construct.c(7a-7d，both 未启用)
                                     ★ hunk 6 v1/v2/v3 常量与失败原因保留在 html 分支注释（当前停用）
third_party/netsurf/.../box_construct.c   人工落盘的 [BOX] 插桩（start/step/yield + ctx=%p）；
                                     第三方位被 .gitignore 忽略 → 重拉源码会丢，等价的 hunk 7 常量已在 py 里
tests/js_m1_test.py                  +--glue（运行期胶水段掩码）+--extra-q（判据1 的 htmlfail 开关）
tests/js_m2_test.py                  +--case glue --glue a,b（G1–G6 分段判据）
tests/js64_test.py                   +J5c/J5d（[JS] error 打点通道）
tools/netsurf_patch_js.py            hunk1/2 改 write(1)；hunk4 Window.bnd 定时器打点
user/browser/vimtu_js_bridge.c       胶水段掩码搬到运行期（?glue=a,b）
docs/handover/HANDOVER_v0142_browser_m1m2.md / _round2.md / 本文
```

**打点契约（新增，判据按它计数）**

```
[JS] timer add ms=<n> handle=<h>        [JS] timer fire handle=<h> repeating=<0|1>
[JS] glue segs=<csv>                    [JS] glue ready origin=… installed=…
[HTML] mut evt / [HTML] mut tag=<n> bw=<0|1>   [HTML] open bw=<0|1> / [HTML] close
[BOX] start|step|yield run=<n> i=<k> ret=<r> ctx=<p>
（已停用）[HTML] rebuild / rebuild done / shadow start|wait|forcefail|done|dropped|swapped
```

---

## §8 一句话给下一轮

**第二趟盒树转换不是"跑不起来"，而是它的续跑定时器被 `(cb,p)` 去重的 `timer_remove`
当成另一趟的同名项删掉了；先让 ctx 地址不复用（环形 retire），再谈影子 content 的成败。**
