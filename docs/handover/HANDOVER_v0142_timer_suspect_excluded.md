# HANDOVER_v0142_timer_suspect_excluded —— «定时器去重误删续跑» **已排除**，真阻断在 libcss 断言

> **口径**：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 前序：[HANDOVER_v0141_timer_callback_conflict.md](HANDOVER_v0141_timer_callback_conflict.md)（§2 假设 / §5 手术方案）。
> **本文的核心是推翻那份交接单的头号嫌疑**，并给出实机证据链。

---

## §1 现场快照

| 项 | 值 |
|---|---|
| 分支 / HEAD | 本轮提交见 `git log -1`（父 = `1c1d38b4`） |
| 镜像 | `build64/sysdisk.img` = **可用**：`js_m1_test --case m1a`（不带任何参数）→ `M1-1 = 1081 px`、`page_rect=(160,199,960,471)`、`qemu=0`，与封存基线逐项一致 |
| `vimtu64-64.img` | 49,751,552 B |
| `vimtu64-64.iso` | 100,526,080 B（49,085 个 2048 B 扇区） |
| 三方源码手工改动 | `box_construct.c` 的 `[BOX]` 打点 + hunk 7e/7f（本该由 py 重放，见 §7 风险） |

---

## §2 结论一：头号嫌疑 **排除**（有实机对拍，两个方向都红不了）

交接单 §2.3 的机制是：`dom_to_box` 的续跑以 `(convert_xml_to_box, ctx)` 为键 → 前端
`vimtu_misc_schedule()` 按 `(cb,p)` 去重、入队前先 `timer_remove()` → 第二趟若拿到
**同一个 ctx 地址**，就会把第一趟还挂着的续跑静默摘掉 → 停在「每批 ≤10 个节点」。

**实测：地址没被复用，去重没命中，续跑不是被摘掉的。**

在 `user/browser/vimtu_table.c` 加了 `[SCHED]` 记账（URL `sched=1` 才打），并在
`box_construct.c` 加了 `[BOX] done` / `[BOX] retire`。两次开机（同一镜像，只差 `retire=`）：

| 轮次 | run=1 ctx | 退役动作 | run=2 ctx | 地址复用？ | `[SCHED] dedup` 命中转换键？ |
|---|---|---|---|---|---|
| A `retire=0`（上游语义：立即 free） | `0x10068de70` | `[BOX] retire keep=0 ctx=0x10068de70 n=0` | `0x10068dea0` | **否** | **0 次** |
| B `retire=1`（环形保留，预想的"修复"） | `0x100694e70` | `[BOX] retire keep=1 ctx=0x100694e70 n=1` | `0x100697cf0` | **否** | **0 次** |

原样串口（A 轮）：

```
[BOX] start run=1 i=0 ret=0 ctx=0x10068de70
[BOX] step  run=1 i=0 ret=-1 ctx=0x10068de70
[BOX] done  run=1 ok=1 ctx=0x10068de70          <- 第一趟正常跑完
[HTML] box2 armed ms=800 forcefail=0
[BOX] retire keep=0 ctx=0x10068de70 n=0
[SCHED] add ms=0 cb=0x100186400 p=0x10068dea0 hit=0   <- 第二趟起跑，去重没命中
[BOX] start run=2 i=0 ret=0 ctx=0x10068dea0
[HTML] box2 start n=1 ret=0 old_bctx=0x1006c2960 new_bctx=0x1006c04b0
[BOX] step  run=2 i=0 ret=-1 ctx=0x10068dea0
Assertion failed: old_node_data == NULL (…/content/handlers/css/select.c: set_libcss_node_data: 1747)
```

判读：

1. `run=1` 与 `run=2` 的 `ctx` **不同**（`…de70` vs `…dea0`，相差 0x30 = 48 B ≈ `sizeof(struct box_construct_ctx)`），
   所以"地址复用"这个前提在本现场不成立；
2. 第二趟起跑那次 `[SCHED] add` 的 `hit=0` —— **`timer_remove()` 什么也没摘到**；
3. 整份日志里 `cb=convert_xml_to_box`（= `0x100186400`）的 `dedup` 命中数 = **0**；
4. 第二趟根本没走到 `yield`（一次 `step` 之后直接崩），所以"续跑被摘掉"这个事件
   **没有发生的余地**。
5. `retire=1` 与 `retire=0` **表现完全一样**（同一处断言、同样没有 done）⇒ 环形退役对本
   现象零影响。

⇒ **交接单 §5 的方案 A（ctx 环形退役）与方案 B（去重键加代次）都不该上。**
本轮的代码里环形退役默认**关闭**（`retire=1` 才打开，留作下一轮复跑 A/B 的开关）。

### 2.1 顺手钉死的一条真事实（但不是本轮阻断）

`[SCHED] cancel ms=-1 cb=0x10015a950 p=0x1004f0830 hit=0`（第 3401 行，**早于**崩溃）。
⇒ `schedule(-1)` 在"什么都没摘到"时也返回 `NSERROR_OK` 这个语义缺口**是真实存在的**
（交接单 §2.3 的第二条补充成立），`cancel_dom_to_box()` 的"取消成功"确实是假象。
但它命中的不是盒树转换的键，**与 M1-2 无关**，本轮不动它。

---

## §3 结论二：真阻断是 **libcss 不允许同一份 DOM 被二次选样式**

第二趟 `dom_to_box` 进 `convert_xml_to_box` 后，在**第一个元素**上就 abort：

```
Assertion failed: old_node_data == NULL
  (third_party/netsurf/content/handlers/css/select.c: set_libcss_node_data: 1747)
→ [SIG64] action pid=26 sig=6 handler=0 → default action → #GP cr2=0x100800000
→ [SIG64] exit pid=26 sig=11 code=139 by_signal=1
→ [PROC64] exit pid=26 code=139 … [WL64] surface destroy id=1 pid=26 …(浏览器任务整个死掉)
```

机制（代码位置）：

- `css/select.c:1732 set_libcss_node_data()`：把 libcss 的每节点选择缓存写进 libdom 的
  user data（键 `__ns_key_libcss_node_data`），写完 `assert(old_node_data == NULL)`。
- `css/select.c:1752 get_libcss_node_data()`：libcss 通过它取回已存在的缓存。
- 第一趟转换给**每个元素**都塞了缓存；第二趟再跑 `nscss_get_style`
  （`box_construct.c:290` 是全仓唯一调用点）时 libcss 再次 `set`，`old_node_data != NULL`
  ⇒ 断言炸。
- 上游从**不**二次选样式：`html_finish_conversion()`（`html.c:368`）看到
  `htmlc->select_ctx != NULL` 就直接 return，注释写着 "NetSurf has no concept of
  dynamically changing documents, so this would break badly."
- ⇒ v1 / v2 / v3 三轮"进了函数、有 `step`、没有 `done`"是**同一个原因**：进程被
  SIGABRT 打死，回调当然永不到。之前把 tick 掉到 4、只剩 talloc 4K mmap/munmap 当成
  "还活着但卡住"，也是误判 —— 那是进程正在 abort 收尾。

清理通道已经现成：`css/select.c:195 nscss_dom_user_data_handler()` 收到
`DOM_NODE_DELETED` 时会走 `css_libcss_node_data_handler(CSS_NODE_DELETED, …)` 正确释放。
也就是说**把 user data 置 NULL 就能干净地清掉一个节点的缓存**（并有对应的释放回调）。

---

## §4 本轮新增的打点契约与开关（都不影响不带参数的产品路径）

```
[SCHED] add    ms=<t> cb=<p> p=<p> hit=0     入队
[SCHED] dedup  ms=<t> cb=<p> p=<p> hit=1     入队前摘掉了同键的已有项
[SCHED] cancel ms=-1  cb=<p> p=<p> hit=<0|1> hit=0 = "取消成功"是假象
[SCHED] fire   ms=0   cb=<p> p=<p> hit=0     到期取出执行
[BOX] done run=<n> ok=<0|1> ctx=<p>          这一趟转换真的收尾了（成功/失败都到）
[BOX] retire keep=<0|1> ctx=<p> n=<u>        ctx 是否被环形保留
[HTML] box2 armed  ms=<n> forcefail=<0|1>
[HTML] box2 start  n=<k> ret=<r> old_bctx=<p> new_bctx=<p>
[HTML] box2 done   ok=<0|1> n=<k> layout=<p>
[HTML] box2 rollback layout=<p> new_bctx_kept=<p>
[HTML] box2 reformat via=bw|local
[HTML] box2 giveup …
```

| 开关 | 作用 | 默认 |
|---|---|---|
| `?sched=1` | 打 `[SCHED]` 记账（上限 320 条） | 关（静音） |
| `?box2=once` | 第一趟转换完成后**再来一趟** `dom_to_box`（诊断重建） | 关 |
| `?box2ms=<ms>` | 上面那趟的延时，默认 1200，上限 30000 | 1200 |
| `?box2f=1` | 强制失败，验证"失败必须回滚、页面不许白" | 关 |
| `?retire=1` | 打开 `box_construct.c` 的 ctx 环形退役 | **关**（= 上游 `free(ctx)`） |

不带任何参数 ⇒ 产品行为与上游逐字节一致（下面 §5 判据三已经实机验证）。

---

## §5 判据结果（逐条，只认实机串口 + 像素）

| # | 判据 | 结果 | 证据 |
|---|---|---|---|
| ① | 第二趟 `dom_to_box` 跑过第 10 个节点、有 `done` | **未达成（FAIL）** | 第二趟只有 1 条 `[BOX] step`，随即 `assert(old_node_data == NULL)` → `sig=11 code=139`；没有 `[BOX] done run=2` |
| ② | M1-2 变更真的重排上屏（像素 > 400） | **未达成（FAIL）** | 两次 box2 开机 `[ink] {'M1-1': 0, 'M1-2': 0, …}`（浏览器已死，截图是桌面） |
| ③ | 旧路径不退化、不白屏、`qemu=0` | **PASS** | `--case m1a`（无参数）→ `M1-1 = 1081`、`page_rect=(160,199,960,471)`、`[log]` 正常收尾、`qemu-after = 0`；与封存基线 1081 逐项一致 |
| — | 嫌疑是否成立 | **排除** | §2 的两轮对拍 |

**没有"部分绿"冒充当绿**：① 和 ② 都是红的，原因是进程 abort，不是"跑得慢"。

### 5.1 判据③ 的回归明细（全在最终产物上、串行、每套后 `qemu=0`）

| 套 | 结果 | 备注 |
|---|---|---|
| `js_m1_test --case m1a`（无参数） | **M1-1 = 1081 px**，`page_rect=(160,199,960,471)` | 与封存基线逐项一致 |
| `js_m1_test --case m1a --extra-q "sched=1&box2=once&box2ms=800"` | 反向对照：`assert(old_node_data)` **1 次**、`[BOX] done run=2` **0 次**；`dedup` 命中的 `cb` 只有 `0x10014c320/0x10014ea30`（**从不是** `convert_xml_to_box` = `0x100186400`） | 判据能红 |
| `js64_test` | **11/11 PASS**（J0/J1/J2/J3/J4a-c/J5a-d） | 首次跑在 `throw` 页 `FAIL login`（偶发），复跑全绿 |
| `browsertab64_test` | **19/19，`[RESULT] OK（全绿）`** | 首次跑 `UNVERIFIED / ENV（没等到锁屏 [LOCK64] bg blur ready）`，复跑全绿 |
| `viewer64_test` | **137/137 PASS** | 前两次跑 `121/131`（`redblue.jpg` 起的 explorer route 全挂），**空闲机复跑回到 137/137** ⇒ 属本项目既有「宿主高负载下 viewer flake」一类，不是本轮 diff 引入（本轮 diff 只落在 `user/browser/*` 与 `third_party/netsurf` 的 html/box 层，不进内核/资源管理器/查看器的链接集合） |

---

## §6 下一轮最高指令：只动「二次选样式」这一处

**唯一该改的地方**：让第二趟 `nscss_get_style` 之前，把整份文档上的 libcss node data 清空。

建议做法（最小、可判据化）：

1. 在 `content/handlers/css/select.c` 或 `.h` 里加一个小导出函数，例如
   `nscss_clear_libcss_node_data(dom_node *root)`：对 root 及其全部后代
   `dom_node_set_user_data(n, corestring_dom___ns_key_libcss_node_data, NULL,
   nscss_dom_user_data_handler, &old)`（`old` 由回调链释放，见 §3）。
   —— 不要直接 `memset` 或绕过回调，否则缓存泄漏且 libcss 侧状态不一致。
2. 在 `html.c` 的 `vimtu_box2_go()`（hunk 8）里，`dom_to_box()` 之前调用它。
3. 判据（必须先红后绿）：
   - 反向对照：把第 2 步注释掉，必须仍然 `assert(old_node_data == NULL)`（= 判据会红）；
   - 打上之后：`[BOX] done run=2 ok=1` 必须出现，`[HTML] box2 done ok=1` 必须出现；
   - 再往下才是判据②（`[HTML] box2 reformat via=bw` + `M1-2` 像素 > 400）。
4. **不要**同时改：调度器去重键、`cancel_dom_to_box` 返回值、`content_set_ready` 次序。
5. 若清空 node data 之后 `done ok=1` 但仍不上屏：下一处看
   `html_reformat()`（`html.c:1056`，全仓唯一 `layout_document` 入口）与
   `browser_window_schedule_reformat()`（`browser_window.c:4239`）是否真的被调到、
   `c->width/height` 是否被刷新。

已知风险（接手请先读）：

- `convert_xml_to_box` 在收尾时直接写 `ctx->content->layout`，所以**在 `done` 之前
  `c->layout` 就已经被换成新树**；本轮的 hunk 8 用"旧 bctx 留活 + 失败回滚"兜住了它
  （`[HTML] box2 rollback`），但**这不是原子交换**，下一轮若要更干净应改成"先建到临时
  content，成功再整体换上"（= 交接单里的影子 content，但**不要在没解决 §3 之前重造**）。
- `vimtu_box2_armed` 是**全局一次性**的，多标签页只有第一个 content 会挂上重建。

---

## §7 本轮改动清单（便于回滚/接手）

```
tools/netsurf_patch_html.py           + hunk 8 / 8b（html.c 第二趟转换机制，URL 门控）
                                      + hunk 6 停用注释重写；v1/v2 的 H6_* 常量**原样保留**（见 §7.1）
user/browser/vimtu_table.c            + [SCHED] 记账（add/dedup/cancel/fire）+ vimtu_sched_set_verbose()
user/browser/vimtu_app.h              + 上面那条的原型
user/browser/vimtu_main.c             + vimtu_sched_set_verbose(start_url)（bridge 初始化之后）
third_party/.../box_construct.c       手工落盘（third_party 被 .gitignore 忽略，重拉会丢）：
                                      [BOX] done（5 处 cb 调用前）+ retire 环形（默认关）
                                      + 4 处 free(ctx) → vimtu_ctx_retire(ctx)
third_party/.../html.c                由 hunk 8/8b 重放得到
docs/handover/HANDOVER_v0142_timer_suspect_excluded.md   本文
```

**风险**：`box_construct.c` 的打点与退役是本轮**手工**改的，`netsurf_patch_html.py` 里
虽然有等价常量（hunk 7a–7d），但 `--which box` **没有**接进 `both`，所以
`fetch_port_sources.py` 重拉 third_party 会把它们**静默丢掉**（打点全没了，判据会假红）。
下一轮第一件事：把 hunk 7e/7f 补成 py 常量并接进 `both`。

### 7.1 hunk 6 三版的可恢复性（勘察结论，免得下一轮再找）

- **v1**（`6ea1b797`：原地释放 + 立即重建，无闸门，打点 `[HTML] rebuild` / `rebuild done`）与
  **v2**（`997468a8`：闸门 + `VIMTU_REBUILD_RETRY_MAX 40` × `schedule(50,…)` 有界重试，
  打点 `rebuild wait n=` / `rebuild giveup`，并 `htmlc->bctx = NULL; htmlc->layout = NULL;`）
  的 `H6_BEFORE` / `H6_AFTER` **原样还在 `tools/netsurf_patch_html.py` 第 189 / 198 行起**，
  只是 apply 条目被我改成了停用注释（全文件 **0 处引用** ⇒ 不会被误用）。要复用直接看这两段。
- **v3「影子 content」从未入库**：第 4 轮（`b422d95a`）只改了 `docs/…round2.md` 与
  `tests/js_m1_test.py`，补丁打在 `.gitignore` 掉的 `third_party/` 上、回退时没提交。
  已把仓库全部 23,716 个对象（含 33 个 dangling commit / 2 tree / 1 blob）扫过：
  `shadow start|swapped|forcefail` 只出现在**交接单 `.md`** 里，任何 `.py` blob 中命中 **0**。
  ⇒ v3 **只能重写、不能恢复**；它的机制只剩
  [HANDOVER_v0142_browser_m1m2_round2.md](HANDOVER_v0142_browser_m1m2_round2.md) §9 的散文描述
  （浅拷贝 html_content → 独立 bctx/select_ctx 上重建 → 成功才交换、失败整份丢弃；`?htmlfail` 强制失败）。

---

## §8 一句话给下一轮

**不是定时器把续跑删了（实测 ctx 地址根本没复用、`dedup` 命中 0 次、`retire` 开不开一模一样），
是 libcss 不许同一份 DOM 被二次选样式 —— 第二趟刚进第一个元素就在
`select.c:1747 assert(old_node_data == NULL)` 把浏览器进程 abort 了；
先把 `__ns_key_libcss_node_data` 干净清掉，再谈影子内容和上屏。**
