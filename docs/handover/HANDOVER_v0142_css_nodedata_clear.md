# HANDOVER_v0142_css_nodedata_clear —— py 重放固化 + 清 libcss node data（判据 1/2 绿，判据 3 被新缺陷挡住）

> **口径**：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 前序：[HANDOVER_v0142_timer_suspect_excluded.md](HANDOVER_v0142_timer_suspect_excluded.md)（§3 真阻断 = libcss 断言，§6 下一轮指令）。

---

## §1 本轮按单做的一件事（两部分）

| # | 任务 | 结果 |
|---|---|---|
| A | 把 `[BOX]`/retire 打点**固化进 `tools/` 的 py 常量并接进 `both`**（防 `third_party/` 重拉丢） | **完成**（§2，双向逐字节验证） |
| B | 二次选样式前**干净清掉 `__ns_key_libcss_node_data`** | **完成**（§3，判据 1/2 绿） |

判据：① 反向对照仍红 **PASS**；② 清掉后 `done ok=1`、不再 abort **PASS**；③ M1-2 真上屏 **FAIL（被一个新缺陷挡住，见 §5）**；旧路径不退化 **PASS**。

---

## §2 A：py 重放固化（`--which box` 原来一直在读错文件）

### 2.1 先修的两个真问题

1. **`--which box` 根本没在读 `box_construct.c`**：`main()` 里
   `args.file = DEFAULT_FILE if args.which == "dom" else HTML_FILE` —— 只有 `dom` 走
   `DEFAULT_FILE`，其余全落到 `html.c`。所以 `--which box --check` 一直在 html.c 里找
   `box_construct.c` 的锚点，当然 0 命中、永远 `FAIL`（交接单说的"状态自检有歧义"就是它）。
   现在改成按组映射：`dom→dom_event.c`、`box→box_construct.c`、`css→select.c`、
   `cssh→select.h`、其余 `html→html.c`。
2. **旧的 7A–7D 常量与**工作树**已经不是同一份东西**（工作树后来手工加了 done 打点与 retire），
   直接接进 `both` 会立刻 `FAIL`。所以旧常量整段换掉。

### 2.2 常量**机器生成**，不手抄

`<scratch>/gen_box_patch.py`：读「上游原文」与「工作树快照」，用 `difflib` 求 opcodes，
按上游侧未改动间隔（≤6 行）合并成 3 个区域，每区加 6 行上下文，并在输出前**逐个断言**：

- 每个 `before` 在上游原文里出现**恰好 1 次**；
- 每个 `after` 在工作树快照里出现**恰好 1 次**；
- **依次 replay 全部 hunk 后与工作树快照逐字节相等**。

上游原文取自 `codeload` 的固定 ref `170d89462442`（与 `fetch_port_sources.py` 同一个 ref），
只解出需要的 4 个文件到 scratch，**没有动工作树**。

产物：3 个区域（pristine L1224..1281 / L1292..1320 / L1344..1356 → 58/29/13 行，
变 75/119/22 行），全部由生成器写成 `BOXP_BEFORE_n` / `BOXP_AFTER_n` + `BOXPATCH`。

### 2.3 验证（两条都是逐字节）

| 方向 | 命令 | 结果 |
|---|---|---|
| 上游 → 工作树 | 把 3 个 hunk 用到上游副本 | **`REPLAY_IDENTICAL=YES`**（sha256 双方都是 `4CEF3145…A170F`） |
| 工作树 → 上游 | `--which box --file <副本> --revert` | **`REVERT_IDENTICAL=YES`** |
| 幂等 | 真实工作树 `--which box --check` | `SKIP 补丁已全部在位` |

### 2.4 接进 `both`

`--which` 的 choices 与 `both` 的循环都扩到**五组**：`dom + html + box + css + cssh`。
`fetch_port_sources.py` 本来调的就是 `--which both`，所以**重拉后一次重放就能把
`[BOX]` 打点、retire、html hunk 8、select 的清缓存全部恢复**。
实测 `py -3 tools/netsurf_patch_html.py --which both` → 五个 `SKIP`（幂等）。

> ★ 纪律：**别再手工改 `box_construct.c`**。要改先改生成器的输入，再重跑
> `gen_box_patch.py` 生成常量——否则重放会把手改覆盖掉。

---

## §3 B：清 libcss node data（判据 1/2 的实机证据）

### 3.1 落点与实现

- `content/handlers/css/select.c`（**hunk 9**）：新增
  `nscss_forget_node_data()` / `nscss_forget_cb()` / `nscss_clear_libcss_node_data(root)`。
- `content/handlers/css/select.h`（**hunk 10**）：导出原型。
- `content/handlers/html/html.c`（**hunk 8c**，在 `vimtu_box2_go()` 里 `dom_to_box()` 之前）：
  `if (vimtu_box2_clear_on(c)) nscss_clear_libcss_node_data(html);`
  —— URL **`?clear=0` 是反向对照开关**（故意不清）。

### 3.2 三个必须写进代码注释里的 libdom 事实（已逐行核对 `libdom/src/core/node.c`）

1. `dom_node_set_user_data(n, key, NULL, h, &old)` 在"已有旧项"时**不派发 handler**，
   只摘链、`free` 掉那层壳、把旧 data 经 `*result` 交回来（`node.c:1792-1808`）。
   ⇒ 旧 data 必须**我们自己**交给 `css_libcss_node_data_handler(&selection_handler,
   CSS_NODE_DELETED, NULL, n, NULL, old)` 释放（libcss 侧 `case CSS_NODE_DELETED:
   css__destroy_node_data()`），否则每重建一次泄漏一份 computed style。
2. key **不存在**时传 `data=NULL` 会**插入一个空壳**（`node.c:1811-1827`）⇒ 必须先
   `dom_node_get_user_data` 确有 data 再 `set`。
3. `libdom_treewalk()` 只回调 **root 之下**的节点 ⇒ 文档根要单独清一次。

### 3.3 一个必须记住的 py 不变式（本轮踩过）

`netsurf_patch_html.py` 判定"已打/未打"用的是 `before` 与 `after` 的**互斥**
（`n_after==1 && n_before==0` → patched）。所以**纯 append 型 hunk 永远打不上**
（`before` 必然是 `after` 的子串）。hunk 9 因此改成**拆行插入**：锚在
`get_libcss_node_data` 的"签名+左花括号+第一行"，在左花括号后插一行标记注释，
于是 `before` 不再是 `after` 的子串。

---

## §4 判据（逐条，只认实机串口 + 像素）

| # | 判据 | 结果 | 证据 |
|---|---|---|---|
| ① | 反向对照：故意不清 → 断言仍红 | **PASS** | `?…&clear=0` → `[HTML] box2 clear=0 reverse-control`、`[BOX] start run=2`、**没有** `[BOX] done run=2`、`Assertion failed: old_node_data == NULL` 仍在 |
| ② | 清掉后 → 第二趟有 `done ok=1`、不再 exit 139 | **PASS** | `[HTML] box2 clear=1` → `[BOX] start run=2 … ctx=0x1006985f0` → **`[BOX] done run=2 ok=1`** → `[HTML] box2 done ok=1 n=1 layout=0x10073b820` → `[HTML] box2 reformat via=bw`；`Assertion failed` 计数 **0**，浏览器进程存活 |
| ③ | M1-2 变更真的重排上屏（像素 > 400） | **FAIL（被新缺陷挡住，见 §5）** | 三次开机 `M1-2` 都是 0 |
| ③b | 旧路径不退化、不白屏、`qemu=0` | **PASS** | `--case m1a`（无参数）→ `M1-1 = 1081 px`、`page_rect=(160,199,960,471)`、`qemu-after = 0`；与封存基线逐项一致 |

> ⚠ **别被日志里的 `code=139` 误导**：本轮所有串口里都有 8 条 `sig=11 code=139`，
> 那是内核**启动自检** `sigdemo` 故意用坏指针验证 SIGSEGV（`sig64: child bad-pointer
> (expect SIGSEGV/139)`），**不是**浏览器崩溃。判定要看 `Assertion failed` 与
> `[BOX] done run=2`。

---

## §5 判据 3 为什么红：不是重建的问题，是 `.ok2` 这个类**根本不上色**

### 5.1 两条被钉死的时序事实

`/m1a` 的 `setTimeout(300ms)` 改 className **早于**第一趟盒树转换：

```
L3900 [JS] timer add ms=300 handle=0
L3996 [JS] timer fire handle=0 repeating=0
L4007 [JS] console lvl=log msg=m12 el=ok before=sw after=sw ok2   ← DOM 真的变了（"sw ok2"）
L4096 [BOX] start run=1 …                                        ← 第一趟转换才开始
```

⇒ 变更一开始就在**第一棵树**里，重建只是"同一份 DOM 再建一遍"，像素不可能有差别。
**拿 `/m1a` 判"重建能不能重绘"是判据错位。**为此新增了 `/m1late`（1500 ms 才改 DOM）
与 `/m1css`（**零 JS 静态 class**）两个纯诊断页。

### 5.2 新缺陷（本轮最值钱的结论）：`.ok2` / `.ok5` 规则本身不生效

`/m1css` 零 JS、类直接写死在 HTML 上：

```html
<div id="C1" class="sw"        …></div>
<div id="C2" class="sw ok2"    …></div>
<div id="C3" class="sw ok5"    …></div>
```

实测 `--case css`：**`ok1红=0 ok2绿=0 ok5橙=0 灰=15957`**
—— 三块**全是灰的**（`.sw` 生效），`ok2`/`ok5` 一个像素都没有。
而同一份 CSS 里 `.ok1{background:#ff0000}` 是生效的（`M1-1 = 1081` 红块）。

CSS 原文（`tests/js_m1_test.py` 的 `CSS`）把 `.ok1/.ok2/.ok3` 写在**同一行**：

```
.sw{position:absolute;width:100px;height:50px;background:#dddddd}
.ok1{background:#ff0000}.ok2{background:#00cc00}.ok3{background:#0000ff}
.ok4{background:#ff00ff}.ok5{background:#ff8000}.ok6{background:#00ffff}
```

⇒ 现状：**独立规则（`.sw` 单独一行）生效，`.ok1`（行首）生效，`.ok2` 及其后不生效。**
这是"CSS 解析/匹配"层面的缺陷，与 JS、与重建、与 libcss node data **都无关**。
M1-2 的前提（那个类能被样式化）本身不成立 ⇒ 判据③ 现在**不可能绿**。

> 反向对照同样干净：`/m1late` 不带 `box2` 时 `M1-LATE=0`、`M1-LATE-GREY=18148`。

---

## §6 下一轮最高指令：先修 `.ok2` 上色，再回来量判据③

1. **先只查一件事**：为什么 `.ok2{background:#00cc00}` 不生效，而 `.ok1{background:#ff0000}` 生效。
   判据现成：`py -3 tests/js_m1_test.py --case css` → `ok2绿` 必须 > 400（现在是 0）。
   - 建议从这三处下手（按嫌疑排序）：① `nscss_create_inline_style()` 给 libcss 的数据长度/字符串
     是否被截断（同一行多规则最先被丢，很像"长度少算了"）；② libcss 规则表是否只保留了首条
     （`@media`/UA 表合并路径）；③ `box_get_style()` 的 `inline_style` 参数是否遮蔽了类规则。
   - **反向对照必须成立**：修之前 `--case css` 红、修之后绿；不许靠改门限。
2. 修好之后，用 `/m1late` + `?box2=once&box2ms=2500` 量判据③
   （`M1-LATE ≥ 400`；不带 `box2` 时必须 0）。注意 `/m1late` 的 1500 ms 目前也早于第一趟转换
   （实测），所以**要么把延时加到 3000 ms，要么先把转换时机提前**——否则又变成"变更在树里"。
3. 判据③ 绿了再谈 `.ok2` 以外的（M1-3 `document.write`、M1-4 `querySelectorAll` 空桩）。

---

## §7 本轮改动清单

```
tools/netsurf_patch_html.py           旧 7A-7D → 机器生成的 3 个 box 区域（BOXPATCH）
                                      + hunk 9/10（css 组）
                                      + --which 的 choices/both 扩到五组
                                      + 修 "--which box 读错文件" 的真 bug
                                      + hunk 8c（html.c 里调 nscss_clear_libcss_node_data，?clear=0 反向对照）
tools/fetch_port_sources.py           注释：--which both 现在覆盖五组（调用本来就是 both）
tests/js_m1_test.py                   + /m1late（1500ms 改 DOM）+ case late（判据在 M1-LATE）
                                      + /m1css（零 JS 静态 class）+ case css（纯诊断打印）
third_party/.../box_construct.c       由 --which box 重放得到（不再手工落盘）
third_party/.../html.c                hunk 5i/5a/5b/8/8b/8c 重放
third_party/.../select.c              hunk 9 重放
third_party/.../select.h              hunk 10 重放
docs/handover/HANDOVER_v0142_css_nodedata_clear.md   本文
```

**边界**：本轮没开 M3、没恢复影子 content（v3）、没动调度器去重语义、没碰已发布附件。

## §8 一句话给下一轮

**清 node data 这一步成了（第二趟 `done ok=1`、断言 0 次），但 M1-2 依旧不上屏，
原因是 `.ok2{...}` 这条 CSS 规则对一个零 JS 的静态 `class="sw ok2"` 都不生效
（`--case css` 量到绿=0/橙=0/灰=15957，而 `.sw`/`.ok1` 都生效）——
先修这个 CSS 上色缺陷，再回来量"重建能不能重绘"。**
