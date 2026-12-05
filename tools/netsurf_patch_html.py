#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/netsurf_patch_html.py —— 让「JS 改了 DOM」真的能上屏（重排请求 + 打点）。

为什么必须有它
--------------
M1-2 的实测现场（v0.14.2 第二轮）：

    [JS] timer add ms=300 handle=0
    [JS] timer fire handle=0 repeating=0        ← 定时器回调**确实执行了**
    （屏幕上那块色块仍然是 0 px，且串口没有任何 [JS] error）

也就是说，"定时器不触发"是错的诊断。真正的断点在**重排**：

* libdom 的属性变更路径（src/core/element.c）派发的是 **DOMAttrModified**；
  `DOMSubtreeModified` 只在子节点增删时派发（src/events/dispatch.c）。
* NetSurf 侧 `content/handlers/html/dom_event.c` 的
  `html_dom_event_fetcher()` 只订阅了 `DOMNodeInserted` 与 `DOMSubtreeModified`，
  而且 `dom_default_action_DOMSubtreeModified_cb()` 里除了 `<style>` / `<input>` /
  `<textarea>` / `<title>`，其它元素类型在 `default:` 分支里**什么都不做**。
* 全仓 `browser_window_schedule_reformat()` 的调用者只有缩放与前端窗口 resize，
  `user/browser/` 里是 0 处。

于是 `element.className = 'ok'` 这种"最普通的 DOM 编程"在这套浏览器上永远不上屏：
DOM 变了，没人请求重排，屏幕一动不动。这跟"定时器坏了"在像素上完全一样。

补丁内容（3 个 hunk，共 3 处替换）
----------------------------------
hunk 1  dom_event.c：补 include —— `<unistd.h>`（write 打点）、`<stdio.h>`（snprintf）、
        `"netsurf/browser_window.h"`（browser_window_schedule_reformat 的原型）。
hunk 2  dom_event.c：`html_dom_event_fetcher()` 增加订阅 `DOMAttrModified`，
        复用同一个回调（属性变更与子树变更对重排是同一件事）。
hunk 3  dom_event.c：`dom_default_action_DOMSubtreeModified_cb()` 的 `default:` 分支
        里补 ① 一行 `[HTML] mut reformat tag=<n>` 串口打点（write(1)，
        与 vimtu_log/jslog 同一条路）② `browser_window_schedule_reformat(htmlc->bw)`。
        为什么放在 `default:` 而不是函数入口：`<style>` 走 html_css_update_style、
        `<input>/<textarea>` 走 html_texty_element_update，它们自己会触发相应更新；
        放 default 就是"其它所有元素类型"，不会重复调度。

用法
----
    py -3 tools/netsurf_patch_html.py            # 打补丁（幂等；已打过报 SKIP）
    py -3 tools/netsurf_patch_html.py --check    # 只检查，不写盘
    py -3 tools/netsurf_patch_html.py --revert   # 回到上游原样
    py -3 tools/netsurf_patch_html.py --file <path>

退出码：0 = 已打过/刚打完；1 = 打不上（打印哪一段不匹配 + 期望文本）；2 = 文件缺失。
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT_FILE = os.path.join(ROOT, "third_party", "netsurf", "content", "handlers",
                           "html", "dom_event.c")
HTML_FILE = os.path.join(ROOT, "third_party", "netsurf", "content", "handlers",
                         "html", "html.c")
BOX_FILE = os.path.join(ROOT, "third_party", "netsurf", "content", "handlers",
                        "html", "box_construct.c")
SELECT_C_FILE = os.path.join(ROOT, "third_party", "netsurf", "content",
                            "handlers", "css", "select.c")
SELECT_H_FILE = os.path.join(ROOT, "third_party", "netsurf", "content",
                            "handlers", "css", "select.h")

# ---------------------------------------------------------------------------
# hunk 1 · include（锚点跨两行，保证 after 不包含 before）
# ---------------------------------------------------------------------------
H1_BEFORE = (
    "#include \"html/dom_event.h\"\n"
    "\n"
    "\n"
    "/**\n"
    " * process a base element being inserted into the DOM\n"
)

H1_AFTER = (
    "#include \"html/dom_event.h\"\n"
    "/* vimtu-patch: 重排补丁要用的三样：write(1) 打点、snprintf、schedule_reformat 原型。 */\n"
    "#include <unistd.h>\n"
    "#include <stdio.h>\n"
    "#include \"netsurf/browser_window.h\"\n"
    "\n"
    "\n"
    "/**\n"
    " * process a base element being inserted into the DOM\n"
)

# ---------------------------------------------------------------------------
# hunk 2 · 订阅 DOMAttrModified（className / style / src 这类变更走的是它）
# ---------------------------------------------------------------------------
H2_BEFORE = (
    "\t\t} else if (dom_string_isequal(type, corestring_dom_DOMSubtreeModified)) {\n"
    "\t\t\treturn dom_default_action_DOMSubtreeModified_cb;\n"
    "\t\t}\n"
)

H2_AFTER = (
    "\t\t/* vimtu-patch: 属性变更（className/style/src…）在 libdom 里只派发\n"
    "\t\t * DOMAttrModified；上游没订阅它，于是 JS 改属性永远不触发重排。\n"
    "\t\t * 这里把它并进同一条分支（对重排来说\"节点变了\"是同一件事）。 */\n"
    "\t\t} else if (dom_string_isequal(type, corestring_dom_DOMSubtreeModified) ||\n"
    "\t\t\t   dom_string_isequal(type, corestring_dom_DOMAttrModified)) {\n"
    "\t\t\treturn dom_default_action_DOMSubtreeModified_cb;\n"
    "\t\t}\n"
)

# ---------------------------------------------------------------------------
# hunk 3 · default 分支补重排请求 + 打点
# ---------------------------------------------------------------------------
H3_BEFORE = (
    "\t\t\tdefault:\n"
    "\t\t\t\tbreak;\n"
    "\t\t\t}\n"
)

H3_AFTER = (
    "\t\t\tdefault:\n"
    "\t\t\t\t/* vimtu-patch: 其余元素类型（div/p/span/a/table/…）原先在这里\n"
    "\t\t\t\t * 什么都不做 —— 于是 JS 改完 DOM 屏幕不变。这里补一个重排请求，\n"
    "\t\t\t\t * 并留一行串口证据（判据要能看见\"事件真的到了\"）。\n"
    "\t\t\t\t * 打点放在 if 外面：\"bw 为空\"也必须看得见，否则又变成\n"
    "\t\t\t\t * \"没输出 = 没调用\"与\"没输出 = 调用了但条件不满足\"分不清。 */\n"
    "\t\t\t\t{\n"
    "\t\t\t\t\tchar vtb[96];\n"
    "\t\t\t\t\tint vtn;\n"
    "\n"
    "\t\t\t\t\tvtn = snprintf(vtb, sizeof(vtb),\n"
    "\t\t\t\t\t\t       \"[HTML] mut tag=%d bw=%d\\n\",\n"
    "\t\t\t\t\t\t       (int) tag_type,\n"
    "\t\t\t\t\t\t       (htmlc->bw != NULL) ? 1 : 0);\n"
    "\t\t\t\t\tif (vtn > 0) {\n"
    "\t\t\t\t\t\t(void) write(1, vtb,\n"
    "\t\t\t\t\t\t\t     (size_t) ((vtn < (int) sizeof(vtb)) ?\n"
    "\t\t\t\t\t\t\t\t       vtn : (int) sizeof(vtb) - 1));\n"
    "\t\t\t\t\t}\n"
    "\t\t\t\t\t/* 不再在这里直接 schedule_reformat：重建期间 htmlc->layout 会被清成 NULL，\n"
    "\t\t\t\t\t * 那一刻重排就是拿野指针做几何（勘察结论）。重排统一由重建完成回调发起。 */\n"
    "\t\t\t\t\t/* ★ 只请求重排**不够**：box->style 是建树时算好的（css_select 全仓只有一个\n"
    "\t\t\t\t\t * 调用点 box_construct.c），html_reformat 只做几何。要让 JS 改 class 上屏\n"
    "\t\t\t\t\t * 必须重建盒树 —— 但「释放旧树 + 原地重建」在本平台不可行（见下）：\n"
    "\t\t\t\t\t *   v1：解析期就 free layout + 重启 dom_to_box → 第二次转换的 done 永不到\n"
    "\t\t\t\t\t *       （html_free_layout 只 talloc_free(bctx)、不置 NULL，第二次 dom_to_box\n"
    "\t\t\t\t\t *        复用已释放的 talloc 上下文）。\n"
    "\t\t\t\t\t *   v2：补 htmlc->bctx = NULL / layout = NULL + 有界重试（等首次转换完成）→\n"
    "\t\t\t\t\t *       rebuild 真的起来了（wait n=1..3 → rebuild），但 [BROWSER] tick 归零、\n"
    "\t\t\t\t\t *       只剩 talloc 的 4K mmap/munmap 系统调用，rebuild done 依旧不到。\n"
    "\t\t\t\t\t * ⇒ 下一轮应改成「影子 content：新 bctx 建好再交换 layout/bctx，失败保留旧树」，\n"
    "\t\t\t\t\t *   不再原地释放。hunk 6 常量保留在 netsurf_patch_html.py，注释写清原因。 */\n"
    "\t\t\t\t}\n"
    "\t\t\t\tbreak;\n"
    "\t\t\t}\n"
)

# ---------------------------------------------------------------------------
# hunk 4 · 回调入口打点（区分"事件根本没来"与"来了但分支没动作"）
# ---------------------------------------------------------------------------
H4_BEFORE = (
    "dom_default_action_DOMSubtreeModified_cb(struct dom_event *evt, void *pw)\n"
    "{\n"
    "\tdom_event_target *node;\n"
    "\tdom_node_type type;\n"
    "\tdom_exception exc;\n"
    "\thtml_content *htmlc = pw;\n"
    "\n"
    "\texc = dom_event_get_target(evt, &node);\n"
)

H4_AFTER = (
    "dom_default_action_DOMSubtreeModified_cb(struct dom_event *evt, void *pw)\n"
    "{\n"
    "\tdom_event_target *node;\n"
    "\tdom_node_type type;\n"
    "\tdom_exception exc;\n"
    "\thtml_content *htmlc = pw;\n"
    "\n"
    "\t/* vimtu-patch: 事件到达打点。为什么要在入口打：\n"
    "\t * \"没有 [HTML] mut 行\" 既可能是 libdom 没派发、也可能是派发了但\n"
    "\t * 下面的 switch 不走 default —— 两种情况的修法完全不同。 */\n"
    "\t{\n"
    "\t\tstatic const char vtb[] = \"[HTML] mut evt\\n\";\n"
    "\t\t(void) write(1, vtb, sizeof(vtb) - 1);\n"
    "\t}\n"
    "\n"
    "\texc = dom_event_get_target(evt, &node);\n"
)


# ---------------------------------------------------------------------------
# hunk 6 · html.c：DOM 变更后**重建盒树**（重跑 CSS 级联）—— 唯一能让
#           "JS 改 class" 真的上屏的路径（详见函数注释里的现场）。
# ---------------------------------------------------------------------------
H6_BEFORE = (
    "\t/* free layout */\n"
    "\thtml_free_layout(html);\n"
    "}\n"
    "\n"
    "\n"
    "static nserror html_clone(const struct content *old, struct content **newc)\n"
)

H6_AFTER = (
    "\t/* free layout */\n"
    "\thtml_free_layout(html);\n"
    "}\n"
    "\n"
    "\n"
    "/* vimtu-patch: 动态文档 —— DOM 变更后**重建盒树**（重跑 CSS 级联）。\n"
    " *\n"
    " * 为什么必须重建而不是\"重排\"：CSS 级联在本仓库只有一个调用点\n"
    " * （box_construct.c 的 box_get_style → nscss_get_style），结果冻结在\n"
    " * box->style 上；html_reformat() 只做几何（layout_document），不重选样式。\n"
    " * 于是 JS 改 className 之后屏幕永远不变（M1-2 的 0 px 就是这个）。\n"
    " * 现场证据：m12 el=ok before=sw after=sw ok2（DOM 真改了）但像素 0。\n"
    " *\n"
    " * 为什么要自己的 done 回调：html_box_convert_done() 会\n"
    " * dom_hubbub_parser_destroy(c->parser)，而第二次转换时 parser 已是 NULL\n"
    " * （第一次转换完成时被销毁，见 html.c 里 \"Destroy the parser binding\"），\n"
    " * 那个函数不判空 → 直接崩。\n"
    " */\n"
    "static html_content *vimtu_rebuild_pending = NULL;\n"
    "static html_content *vimtu_rebuild_inflight = NULL;\n"
    "static int vimtu_rebuild_retries = 0;\n"
    "#define VIMTU_REBUILD_RETRY_MAX 40   /* 40 x 50ms = 2s 上限，防止无限自旋 */\n"
    "\n"
    "static void vimtu_box_convert_done(html_content *c, bool success)\n"
    "{\n"
    "\tchar vtb[80];\n"
    "\tint vtn;\n"
    "\n"
    "\tc->box_conversion_context = NULL;\n"
    "\tvimtu_rebuild_inflight = NULL;\n"
    "\tvtn = snprintf(vtb, sizeof(vtb), \"[HTML] rebuild done ok=%d\\n\",\n"
    "\t\t       success ? 1 : 0);\n"
    "\tif (vtn > 0) {\n"
    "\t\t(void) write(1, vtb, (size_t) vtn);\n"
    "\t}\n"
    "\tif (success && (c->bw != NULL)) {\n"
    "\t\t(void) browser_window_schedule_reformat(c->bw);\n"
    "\t}\n"
    "}\n"
    "\n"
    "static void vimtu_rebuild_cb(void *p)\n"
    "{\n"
    "\thtml_content *htmlc = (html_content *) p;\n"
    "\tdom_node *html = NULL;\n"
    "\tdom_exception exc;\n"
    "\tstatic const char vtb[] = \"[HTML] rebuild\\n\";\n"
    "\n"
    "\tif (vimtu_rebuild_pending != htmlc) {\n"
    "\t\treturn;                     /* 已被后来的请求取代 */\n"
    "\t}\n"
    "\tvimtu_rebuild_pending = NULL;\n"
    "\tif (htmlc == NULL || htmlc->aborted || htmlc->document == NULL) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\t/* ★ v2 闸门（v1 的失败教训）：首次盒树转换还没完成、或上一次重建还在飞时\n"
    "\t * 一律跳过。v1 是在解析期那 59 条变更里就 free layout 并重启 dom_to_box，\n"
    "\t * 结果第二次转换的 done 回调再也没来、整页被清空\n"
    "\t * （[HTML] rebuild 有 1 次、[HTML] rebuild done 0 次，M1-1 从 1081 px 掉到 0）。 */\n"
    "\tif (htmlc->layout == NULL || htmlc->box_conversion_context != NULL) {\n"
    "\t\t/* 首次盒树转换还没完成 / 上一次转换还在跑：**等待重试**而不是丢弃。\n"
    "\t\t * 实测：M1-2 的变更正好落在首次转换中途（[HTML] open 还在它之后），\n"
    "\t\t * 直接丢会永远不重建；而退一步等转换完成再重建就能拿到新样式。 */\n"
    "\t\tif (++vimtu_rebuild_retries <= VIMTU_REBUILD_RETRY_MAX) {\n"
    "\t\t\tchar wsk[80];\n"
    "\t\t\tint wsn = snprintf(wsk, sizeof(wsk),\n"
    "\t\t\t\t\t   \"[HTML] rebuild wait n=%d\\n\", vimtu_rebuild_retries);\n"
    "\t\t\tif (wsn > 0) {\n"
    "\t\t\t\t(void) write(1, wsk, (size_t) wsn);\n"
    "\t\t\t}\n"
    "\t\t\t/* ★ 重试前必须把 pending 重新指回自己：上面已经把它清成 NULL，\n"
    "\t\t\t * 否则下一次进来第一道 `pending != htmlc` 就直接 return（踩过这个坑：\n"
    "\t\t\t * 实机只看到 wait n=1 就再无动静）。 */\n"
    "\t\t\tvimtu_rebuild_pending = htmlc;\n"
    "\t\t\t(void) guit->misc->schedule(50, vimtu_rebuild_cb, htmlc);\n"
    "\t\t\treturn;\n"
    "\t\t}\n"
    "\t\tvimtu_rebuild_pending = NULL;\n"
    "\t\tvimtu_rebuild_retries = 0;\n"
    "\t\t{\n"
    "\t\t\tstatic const char vgd[] = \"[HTML] rebuild giveup\\n\";\n"
    "\t\t\t(void) write(1, vgd, sizeof(vgd) - 1);\n"
    "\t\t}\n"
    "\t\treturn;\n"
    "\t}\n"
    "\tvimtu_rebuild_retries = 0;\n"
    "\tif (vimtu_rebuild_inflight == htmlc) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\t(void) write(1, vtb, sizeof(vtb) - 1);\n"
    "\n"
    "\t/* 旧盒树 + 旧选择上下文都必须释放，否则 html_finish_conversion() 里那条\n"
    "\t * \"NS layout is static\" 的闸门会让新样式永远用不上。 */\n"
    "\thtml_free_layout(htmlc);\n"
    "\t/* ★ 关键（v1 崩因）：html_free_layout() 只 talloc_free(htmlc->bctx)，\n"
    "\t * 既不清 bctx 也不清 layout。不复位的话第二次 dom_to_box() 会走\n"
    "\t * \"if (c->bctx == NULL) 新建\" 的**反面**，复用已释放的 talloc 上下文，\n"
    "\t * box_construct 往野指针里 talloc_strdup → 进程死，done 回调永远不来\n"
    "\t * （实机现象：rebuild 1 次、rebuild done 0 次、整页空白）。 */\n"
    "\thtmlc->bctx = NULL;\n"
    "\thtmlc->layout = NULL;\n"
    "\tif (htmlc->select_ctx != NULL) {\n"
    "\t\tcss_select_ctx_destroy(htmlc->select_ctx);\n"
    "\t\thtmlc->select_ctx = NULL;\n"
    "\t}\n"
    "\tif (htmlc->box_conversion_context != NULL) {\n"
    "\t\t(void) cancel_dom_to_box(htmlc->box_conversion_context);\n"
    "\t\thtmlc->box_conversion_context = NULL;\n"
    "\t}\n"
    "\n"
    "\texc = dom_document_get_document_element(htmlc->document, (void *) &html);\n"
    "\tif ((exc != DOM_NO_ERR) || (html == NULL)) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\t(void) html_css_new_selection_context(htmlc, &htmlc->select_ctx);\n"
    "\t/* 跟首次转换同一套准备：重填 media / unit_len_ctx（不依赖 layout 指针）。 */\n"
    "\thtml_get_dimensions(htmlc);\n"
    "\tvimtu_rebuild_inflight = htmlc;\n"
    "\t(void) dom_to_box(html, htmlc, vimtu_box_convert_done,\n"
    "\t\t\t  &htmlc->box_conversion_context);\n"
    "\tdom_node_unref(html);\n"
    "}\n"
    "\n"
    "/* dom_event.c 调用：DOM 变更后请求一次重建（0ms 排期，连续变更自动合并）。 */\n"
    "void html_document_mutated(html_content *htmlc)\n"
    "{\n"
    "\tif (htmlc == NULL || htmlc->aborted) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\tvimtu_rebuild_pending = htmlc;\n"
    "\t(void) guit->misc->schedule(0, vimtu_rebuild_cb, htmlc);\n"
    "}\n"
    "\n"
    "\n"
    "static nserror html_clone(const struct content *old, struct content **newc)\n"
)


# ---------------------------------------------------------------------------
# hunk 7 · box_construct.c：[BOX] 打点（start/step/yield/done）+ ctx 生命周期
# ---------------------------------------------------------------------------
# ★ 本段常量由 <scratch>/gen_box_patch.py **自动生成**，来源是
#   netsurf 170d89462442 的 content/handlers/html/box_construct.c，
#   目标是工作树（[BOX] 打点 + hunk 7e/7f）。生成时已断言：
#     · 每个 before 在上游原文里恰好出现 1 次
#     · 每个 after  在工作树快照里恰好出现 1 次
#     · 依次 replay 后与工作树快照**逐字节相等**
#   ⇒ third_party/ 被 .gitignore 忽略、重拉会丢，但 `--which box`（已接进 both）
#     能把这三段原样重放回来。别再手工改 box_construct.c：改完请重跑生成器。
# 为什么要有这段打点：定位"第二趟 dom_to_box 进了函数却不回调"停在哪一步。
H7_NOTE_DONE = (
    "[BOX] done run=<n> ok=<0|1> ctx=<p>   —— 这一趟真的收尾了（失败也算 done）"
)
H7_NOTE_RETIRE = (
    "[BOX] retire keep=<0|1> ctx=<p> n=<u> —— ctx 是否被环形保留（默认 0 = 上游 free）"
)

# ==== 自动生成（tools/gen_box_patch.py），勿手改 ====
# 来源: netsurf 170d89462442 的 content/handlers/html/box_construct.c
#        -> 工作树（[BOX] 打点 + hunk 7e/7f）
# 自检: 每个 before 在 pristine 唯一、每个 after 在 snapshot 唯一、
#       依次 replay 后与工作树快照逐字节相等。

# boxregion 1 (pristine L1224..L1281)
BOXP_BEFORE_1 = (
    "\t}\n"
    "\n"
    "\treturn true;\n"
    "}\n"
    "\n"
    "\n"
    "/**\n"
    " * Convert an ELEMENT node to a box tree fragment,\n"
    " * then schedule conversion of the next ELEMENT node\n"
    " */\n"
    "static void convert_xml_to_box(struct box_construct_ctx *ctx)\n"
    "{\n"
    "\tdom_node *next;\n"
    "\tbool convert_children;\n"
    "\tuint32_t num_processed = 0;\n"
    "\tconst uint32_t max_processed_before_yield = 10;\n"
    "\n"
    "\tdo {\n"
    "\t\tconvert_children = true;\n"
    "\n"
    "\t\tassert(ctx->n != NULL);\n"
    "\n"
    "\t\tif (box_construct_element(ctx, &convert_children) == false) {\n"
    "\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\tdom_node_unref(ctx->n);\n"
    "\t\t\tfree(ctx);\n"
    "\t\t\treturn;\n"
    "\t\t}\n"
    "\n"
    "\t\t/* Find next element to process, converting text nodes as we go */\n"
    "\t\tnext = next_node(ctx->n, ctx->content, convert_children);\n"
    "\t\twhile (next != NULL) {\n"
    "\t\t\tdom_node_type type;\n"
    "\t\t\tdom_exception err;\n"
    "\n"
    "\t\t\terr = dom_node_get_node_type(next, &type);\n"
    "\t\t\tif (err != DOM_NO_ERR) {\n"
    "\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t\tdom_node_unref(next);\n"
    "\t\t\t\tfree(ctx);\n"
    "\t\t\t\treturn;\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tif (type == DOM_ELEMENT_NODE)\n"
    "\t\t\t\tbreak;\n"
    "\n"
    "\t\t\tif (type == DOM_TEXT_NODE) {\n"
    "\t\t\t\tctx->n = next;\n"
    "\t\t\t\tif (box_construct_text(ctx) == false) {\n"
    "\t\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t\t\tdom_node_unref(ctx->n);\n"
    "\t\t\t\t\tfree(ctx);\n"
    "\t\t\t\t\treturn;\n"
    "\t\t\t\t}\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tnext = next_node(next, ctx->content, true);\n"
    "\t\t}\n"
)

BOXP_AFTER_1 = (
    "\t}\n"
    "\n"
    "\treturn true;\n"
    "}\n"
    "\n"
    "\n"
    "/* vimtu-patch（纯诊断）：先声明，定义在文件后部（dom_to_box 之前）。\n"
    " * 只为把\"[BOX] start/step/yield\"打到串口，不改任何行为。 */\n"
    "static int vimtu_box_run;\n"
    "static int vimtu_box_cur;\n"
    "static void *vimtu_box_ctx;\n"
    "static void vimtu_box_log(const char *tag, int i, int ret);\n"
    "/* vimtu-patch hunk 7e/7f（诊断 + 一个生命周期改动）：转换完成打点、ctx 环形退役。\n"
    " * 定义在文件后部（vimtu_box_log 定义之后），这里先声明给 convert_xml_to_box 用。 */\n"
    "static void vimtu_box_done_log(int ok);\n"
    "static void vimtu_ctx_retire(struct box_construct_ctx *ctx);\n"
    "\n"
    "\n"
    "/**\n"
    " * Convert an ELEMENT node to a box tree fragment,\n"
    " * then schedule conversion of the next ELEMENT node\n"
    " */\n"
    "static void convert_xml_to_box(struct box_construct_ctx *ctx)\n"
    "{\n"
    "\tdom_node *next;\n"
    "\tbool convert_children;\n"
    "\tuint32_t num_processed = 0;\n"
    "\tconst uint32_t max_processed_before_yield = 10;\n"
    "\n"
    "\tvimtu_box_log(\"step\", (int) num_processed, -1);\n"
    "\n"
    "\tdo {\n"
    "\t\tconvert_children = true;\n"
    "\n"
    "\t\tassert(ctx->n != NULL);\n"
    "\n"
    "\t\tif (box_construct_element(ctx, &convert_children) == false) {\n"
    "\t\t\tvimtu_box_done_log(0);\n"
    "\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\tdom_node_unref(ctx->n);\n"
    "\t\t\tvimtu_ctx_retire(ctx);\n"
    "\t\t\treturn;\n"
    "\t\t}\n"
    "\n"
    "\t\t/* Find next element to process, converting text nodes as we go */\n"
    "\t\tnext = next_node(ctx->n, ctx->content, convert_children);\n"
    "\t\twhile (next != NULL) {\n"
    "\t\t\tdom_node_type type;\n"
    "\t\t\tdom_exception err;\n"
    "\n"
    "\t\t\terr = dom_node_get_node_type(next, &type);\n"
    "\t\t\tif (err != DOM_NO_ERR) {\n"
    "\t\t\t\tvimtu_box_done_log(0);\n"
    "\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t\tdom_node_unref(next);\n"
    "\t\t\t\tvimtu_ctx_retire(ctx);\n"
    "\t\t\t\treturn;\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tif (type == DOM_ELEMENT_NODE)\n"
    "\t\t\t\tbreak;\n"
    "\n"
    "\t\t\tif (type == DOM_TEXT_NODE) {\n"
    "\t\t\t\tctx->n = next;\n"
    "\t\t\t\tif (box_construct_text(ctx) == false) {\n"
    "\t\t\t\t\tvimtu_box_done_log(0);\n"
    "\t\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t\t\tdom_node_unref(ctx->n);\n"
    "\t\t\t\t\tvimtu_ctx_retire(ctx);\n"
    "\t\t\t\t\treturn;\n"
    "\t\t\t\t}\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tnext = next_node(next, ctx->content, true);\n"
    "\t\t}\n"
)

# boxregion 2 (pristine L1292..L1320)
BOXP_BEFORE_2 = (
    "\t\t\troot.children = root.last = ctx->root_box;\n"
    "\t\t\troot.children->parent = &root;\n"
    "\n"
    "\t\t\t/** \\todo Remove box_normalise_block */\n"
    "\t\t\tif (box_normalise_block(&root, ctx->root_box,\n"
    "\t\t\t\t\tctx->content) == false) {\n"
    "\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tctx->content->layout = root.children;\n"
    "\t\t\t\tctx->content->layout->parent = NULL;\n"
    "\n"
    "\t\t\t\tctx->cb(ctx->content, true);\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tassert(ctx->n == NULL);\n"
    "\n"
    "\t\t\tfree(ctx);\n"
    "\t\t\treturn;\n"
    "\t\t}\n"
    "\t} while (++num_processed < max_processed_before_yield);\n"
    "\n"
    "\t/* More work to do: schedule a continuation */\n"
    "\tguit->misc->schedule(0, (void *)convert_xml_to_box, ctx);\n"
    "}\n"
    "\n"
    "\n"
    "/* exported function documented in html/box_construct.h */\n"
    "nserror\n"
    "dom_to_box(dom_node *n,\n"
)

BOXP_AFTER_2 = (
    "\t\t\troot.children = root.last = ctx->root_box;\n"
    "\t\t\troot.children->parent = &root;\n"
    "\n"
    "\t\t\t/** \\todo Remove box_normalise_block */\n"
    "\t\t\tif (box_normalise_block(&root, ctx->root_box,\n"
    "\t\t\t\t\tctx->content) == false) {\n"
    "\t\t\t\tvimtu_box_done_log(0);\n"
    "\t\t\t\tctx->cb(ctx->content, false);\n"
    "\t\t\t} else {\n"
    "\t\t\t\tctx->content->layout = root.children;\n"
    "\t\t\t\tctx->content->layout->parent = NULL;\n"
    "\n"
    "\t\t\t\tvimtu_box_done_log(1);\n"
    "\t\t\t\tctx->cb(ctx->content, true);\n"
    "\t\t\t}\n"
    "\n"
    "\t\t\tassert(ctx->n == NULL);\n"
    "\n"
    "\t\t\tvimtu_ctx_retire(ctx);\n"
    "\t\t\treturn;\n"
    "\t\t}\n"
    "\t} while (++num_processed < max_processed_before_yield);\n"
    "\n"
    "\t/* More work to do: schedule a continuation */\n"
    "\t{\n"
    "\t\t/* vimtu-patch（纯诊断）：每次让出都打点 —— i 不增说明在原地打转；\n"
    "\t\t * ctx=%p 用来抓\"两趟转换共用一个 malloc 地址\"（调度器按 (cb,p) 去重）。 */\n"
    "\t\tnserror vret;\n"
    "\t\tvimtu_box_ctx = (void *) ctx;\n"
    "\t\tvret = guit->misc->schedule(0, (void *)convert_xml_to_box, ctx);\n"
    "\t\tvimtu_box_log(\"yield\", (int) num_processed, (int) vret);\n"
    "\t}\n"
    "}\n"
    "\n"
    "\n"
    "/* vimtu-patch（纯诊断）：盒树转换的阶段打点，不改任何行为。 */\n"
    "#include <unistd.h>\n"
    "#include <stdio.h>\n"
    "static int vimtu_box_run = 0;\n"
    "static int vimtu_box_cur = 0;\n"
    "static void vimtu_box_log(const char *tag, int i, int ret)\n"
    "{\n"
    "\tchar vtb[112];\n"
    "\tint vn = snprintf(vtb, sizeof(vtb),\n"
    "\t\t\t  \"[BOX] %s run=%d i=%d ret=%d ctx=%p\\n\",\n"
    "\t\t\t  tag, vimtu_box_cur, i, ret, vimtu_box_ctx);\n"
    "\tif (vn > 0) {\n"
    "\t\t(void) write(1, vtb,\n"
    "\t\t\t     (size_t) ((vn < (int) sizeof(vtb)) ? vn : (int) sizeof(vtb) - 1));\n"
    "\t}\n"
    "}\n"
    "\n"
    "\n"
    "/* vimtu-patch hunk 7e：转换收尾打点。判据①只认这一行 ——\n"
    " * 有 done = 这一趟真的跑完了（失败也是 done，ok=0）。 */\n"
    "static void vimtu_box_done_log(int ok)\n"
    "{\n"
    "\tchar vtb[112];\n"
    "\tint vn = snprintf(vtb, sizeof(vtb),\n"
    "\t\t\t  \"[BOX] done run=%d ok=%d ctx=%p\\n\",\n"
    "\t\t\t  vimtu_box_cur, ok, vimtu_box_ctx);\n"
    "\tif (vn > 0) {\n"
    "\t\t(void) write(1, vtb,\n"
    "\t\t\t     (size_t) ((vn < (int) sizeof(vtb)) ? vn : (int) sizeof(vtb) - 1));\n"
    "\t}\n"
    "}\n"
    "\n"
    "\n"
    "/* vimtu-patch hunk 7f：ctx 生命周期（默认 = 上游语义：立即 free）。\n"
    " *\n"
    " * 曾经的假设（交接单 §2.3）：dom_to_box 的续跑定时器以 (convert_xml_to_box, ctx)\n"
    " * 为键；前端 vimtu_misc_schedule() 按 (cb,p) 去重、入队前先 timer_remove() 同一个键；\n"
    " * 第一趟转换完成即 free(ctx) 之后第二趟 malloc 可能拿到同一个地址 ⇒ 第二趟起跑\n"
    " * 那一次 schedule 会把「还挂着的续跑项」静默摘掉，于是停在「每批 ≤10 个节点」。\n"
    " *\n"
    " * ★ 该假设已在 v0.14.2 第七轮**被实机证据排除**（两次开机，retire=1 / retire=0）：\n"
    " *     retire=1: [BOX] start run=1 ctx=0x100694e70 → retire keep=1 →\n"
    " *               [BOX] start run=2 ctx=0x100697cf0    （地址根本不同）\n"
    " *     retire=0: [BOX] start run=1 ctx=0x10068de70 → retire keep=0 →\n"
    " *               [BOX] start run=2 ctx=0x10068dea0    （地址根本不同）\n"
    " *     两次都**没有**任何 [SCHED] dedup 命中 convert_xml_to_box 的键；\n"
    " *     run=2 都停在同一处：css/select.c:1747 `assert(old_node_data == NULL)`。\n"
    " * ⇒ 环形退役默认**关闭**，保持上游 free(ctx) 语义，不做未证实的改动。\n"
    " *   下一轮若要复跑这个 A/B，URL 带 retire=1 即可打开（仅诊断用）。\n"
    " */\n"
    "static void vimtu_ctx_retire(struct box_construct_ctx *ctx)\n"
    "{\n"
    "\tstatic void *vring[64];\n"
    "\tstatic unsigned vidx;\n"
    "\tconst char *url = NULL;\n"
    "\tint vkeep = 0;                   /* 0 = 上游语义（free），1 = 环形保留 */\n"
    "\tchar vtb[128];\n"
    "\tint vn;\n"
    "\n"
    "\tif (ctx->content->base_url != NULL) {\n"
    "\t\turl = nsurl_access(ctx->content->base_url);\n"
    "\t}\n"
    "\tif ((url != NULL) && (strstr(url, \"retire=1\") != NULL)) {\n"
    "\t\tvkeep = 1;               /* 诊断开关（A/B 复跑用） */\n"
    "\t}\n"
    "\n"
    "\tif (vkeep != 0) {\n"
    "\t\tvring[vidx++ & 63u] = ctx;\n"
    "\t} else {\n"
    "\t\tfree(ctx);\n"
    "\t}\n"
    "\n"
    "\tvn = snprintf(vtb, sizeof(vtb), \"[BOX] retire keep=%d ctx=%p n=%u\\n\",\n"
    "\t\t      vkeep, (void *) ctx, vidx);\n"
    "\tif (vn > 0) {\n"
    "\t\t(void) write(1, vtb,\n"
    "\t\t\t     (size_t) ((vn < (int) sizeof(vtb)) ? vn : (int) sizeof(vtb) - 1));\n"
    "\t}\n"
    "}\n"
    "\n"
    "\n"
    "/* exported function documented in html/box_construct.h */\n"
    "nserror\n"
    "dom_to_box(dom_node *n,\n"
)

# boxregion 3 (pristine L1344..L1356)
BOXP_BEFORE_3 = (
    "\tctx->root_box = NULL;\n"
    "\tctx->cb = cb;\n"
    "\tctx->bctx = c->bctx;\n"
    "\n"
    "\t*box_conversion_context = ctx;\n"
    "\n"
    "\treturn guit->misc->schedule(0, (void *)convert_xml_to_box, ctx);\n"
    "}\n"
    "\n"
    "\n"
    "/* exported function documented in html/box_construct.h */\n"
    "nserror cancel_dom_to_box(void *box_conversion_context)\n"
    "{\n"
)

BOXP_AFTER_3 = (
    "\tctx->root_box = NULL;\n"
    "\tctx->cb = cb;\n"
    "\tctx->bctx = c->bctx;\n"
    "\n"
    "\t*box_conversion_context = ctx;\n"
    "\n"
    "\t{\n"
    "\t\t/* vimtu-patch（纯诊断）：把 schedule 的返回码与 ctx 地址打出来\n"
    "\t\t * （首次 vs 第二次；调度器按 (cb,p) 去重，地址复用会误删续跑）。 */\n"
    "\t\tnserror vret;\n"
    "\t\tvimtu_box_cur = ++vimtu_box_run;\n"
    "\t\tvimtu_box_ctx = (void *) ctx;\n"
    "\t\tvret = guit->misc->schedule(0, (void *)convert_xml_to_box, ctx);\n"
    "\t\tvimtu_box_log(\"start\", 0, (int) vret);\n"
    "\t\treturn vret;\n"
    "\t}\n"
    "}\n"
    "\n"
    "\n"
    "/* exported function documented in html/box_construct.h */\n"
    "nserror cancel_dom_to_box(void *box_conversion_context)\n"
    "{\n"
)

BOXPATCH = [
    ("hunk 7a boxregion 1 (pristine L1224..L1281)", BOXP_BEFORE_1, BOXP_AFTER_1),
    ("hunk 7b boxregion 2 (pristine L1292..L1320)", BOXP_BEFORE_2, BOXP_AFTER_2),
    ("hunk 7c boxregion 3 (pristine L1344..L1356)", BOXP_BEFORE_3, BOXP_AFTER_3),
]



# ---------------------------------------------------------------------------
# hunk 9 / 10 · css/select.c + select.h：重建盒树前清掉 libcss node data
# ---------------------------------------------------------------------------
# 第二趟 dom_to_box 的 abort 点就是 select.c 里 set_libcss_node_data() 的
# assert(old_node_data == NULL)：libcss 把每节点选择缓存存成 libdom user data，
# 上游从不二次选样式，所以第二次写就会撞上已有缓存。
# ★ 常量由 <scratch>/gen_css_patch.py 自动生成（锚点唯一性 + 幂等不变式已断言）。
# ★ 注意：hunk 9 是"拆行插入"而不是纯 append —— 纯 append 会让
#   before 成为 after 的子串，本脚本的幂等自检（after 里不许再有 before）永远 FAIL。
# ==== 自动生成（<scratch>/gen_css_patch.py），勿手改 ====
# 来源: netsurf 170d89462442 的 content/handlers/css/select.{c,h}
# 目的: 二次选样式前清掉 libcss node data（select.c 里 set_libcss_node_data
#       的 assert(old_node_data == NULL) 是第二趟 dom_to_box 的 abort 点）

CSS_BEFORE = (
    "css_error get_libcss_node_data(void *pw, void *node, void **libcss_node_data)\n"
    "{\n"
    "\tdom_node *n = node;\n"
)

CSS_AFTER = (
    "/* vimtu-patch hunk 9：重建盒树前，清掉整份文档上的 libcss node data。\n"
    " *\n"
    " * 为什么必须清：libcss 把「每节点选择缓存」存成 libdom 的 user data\n"
    " * （键 __ns_key_libcss_node_data），set_libcss_node_data() 写完会\n"
    " * assert(old_node_data == NULL)（本文件 :1747）。上游从不二次选样式 ——\n"
    " * html_finish_conversion() 见到 htmlc->select_ctx 非空就直接 return\n"
    " * （注释原文 \"NetSurf has no concept of dynamically changing documents\"）。\n"
    " * 所以一旦我们自己再跑一次 dom_to_box，第二趟刚进第一个元素就 abort\n"
    " * （实测 sig=6 → #GP → sig=11 code=139，整个浏览器任务死掉）。\n"
    " *\n"
    " * ★ libdom 的坑（libdom/src/core/node.c:1782-1838，已逐行核对）：\n"
    " *   dom_node_set_user_data(n, key, NULL, h, &old) 在「已有旧项」时**不会**派发\n"
    " *   handler，只摘链、free 掉那层壳、把旧 data 经 *result 交回来。\n"
    " *   所以旧 data 必须我们自己交给 css_libcss_node_data_handler(CSS_NODE_DELETED)\n"
    " *   释放，否则每重建一次就泄漏一份 computed style。\n"
    " *   另外 key 不存在时传 data=NULL 会插入一个空壳（node.c:1811-1827），\n"
    " *   所以先 get 确认真有 data 再 set。\n"
    " *\n"
    " * 为什么 #include 放在这里而不是文件头：整个补丁是一段自包含的插入，\n"
    " * 动文件头会让锚点变脆；文件尾的 include 对 C 完全合法。\n"
    " */\n"
    "#include <dom/walk.h>\n"
    "\n"
    "static void nscss_forget_node_data(dom_node *n)\n"
    "{\n"
    "\tvoid *old = NULL;\n"
    "\tvoid *got = NULL;\n"
    "\n"
    "\tif (dom_node_get_user_data(n,\n"
    "\t\t\tcorestring_dom___ns_key_libcss_node_data,\n"
    "\t\t\t&old) != DOM_NO_ERR) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\tif (old == NULL) {\n"
    "\t\treturn;\t\t\t/* 没缓存：别去 set，否则会插一个空壳 */\n"
    "\t}\n"
    "\tif (dom_node_set_user_data(n,\n"
    "\t\t\tcorestring_dom___ns_key_libcss_node_data,\n"
    "\t\t\tNULL, NULL, &got) != DOM_NO_ERR) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\tif (got != NULL) {\n"
    "\t\t(void) css_libcss_node_data_handler(&selection_handler,\n"
    "\t\t\t\tCSS_NODE_DELETED, NULL, n, NULL, got);\n"
    "\t}\n"
    "}\n"
    "\n"
    "static enum dom_walk_cmd nscss_forget_cb(enum dom_walk_stage stage,\n"
    "\t\tdom_node_type type, dom_node *node, void *pw)\n"
    "{\n"
    "\t(void) type;\n"
    "\t(void) pw;\n"
    "\n"
    "\tif (stage == DOM_WALK_STAGE_ENTER) {\n"
    "\t\tnscss_forget_node_data(node);\n"
    "\t}\n"
    "\n"
    "\treturn DOM_WALK_CMD_CONTINUE;\n"
    "}\n"
    "\n"
    "/* 文档根也要清（libdom_treewalk 只回调 root 之下的节点）。 */\n"
    "void nscss_clear_libcss_node_data(dom_node *root)\n"
    "{\n"
    "\tif (root == NULL) {\n"
    "\t\treturn;\n"
    "\t}\n"
    "\n"
    "\tnscss_forget_node_data(root);\n"
    "\t(void) libdom_treewalk(DOM_WALK_ENABLE_ENTER,\n"
    "\t\t\tnscss_forget_cb, root, NULL);\n"
    "}\n"
    "\n"
    "css_error get_libcss_node_data(void *pw, void *node, void **libcss_node_data)\n"
    "{\n"
    "\t/* vimtu-patch hunk 9 标记行：让 before 在 after 里不再出现（幂等自检要求） */\n"
    "\tdom_node *n = node;\n"
)

CSSH_BEFORE = (
    "css_error node_is_visited(void *pw, void *node, bool *match);\n"
    "\n"
    "#endif\n"
)

CSSH_AFTER = (
    "css_error node_is_visited(void *pw, void *node, bool *match);\n"
    "\n"
    "/* vimtu-patch hunk 10：重建盒树前清掉整份文档上的 libcss node data。\n"
    " * 实现与「为什么必须清」见 select.c 的 hunk 9 注释。 */\n"
    "void nscss_clear_libcss_node_data(dom_node *root);\n"
    "\n"
    "#endif\n"
)


def build_patches(path, which="dom"):
    """按目标文件分两组：dom = dom_event.c（1–4），html = html.c（5a/5b）。"""
    if which == "box":
        return [{"id": hid, "path": path, "before": before, "after": after}
                for (hid, before, after) in BOXPATCH]
    if which == "css":
        return [
            {"id": "hunk 9 select.c 二次选样式前清 libcss node data",
             "path": path, "before": CSS_BEFORE, "after": CSS_AFTER},
        ]
    if which == "cssh":
        return [
            {"id": "hunk 10 select.h 导出 nscss_clear_libcss_node_data",
             "path": path, "before": CSSH_BEFORE, "after": CSSH_AFTER},
        ]
    if which == "html":
        return [
            {"id": "hunk 5i html.c 补 include（stdio/unistd）", "path": path,
             "before": H5I_BEFORE, "after": H5I_AFTER},
            {"id": "hunk 5a html.c html_open 打点", "path": path,
             "before": H5A_BEFORE, "after": H5A_AFTER},
            {"id": "hunk 5b html.c html_close 打点", "path": path,
             "before": H5B_BEFORE, "after": H5B_AFTER},
            {"id": "hunk 8 html.c 第二趟盒树转换机制（诊断，URL 门控）", "path": path,
             "before": H8A_BEFORE, "after": H8A_AFTER},
            {"id": "hunk 8b html.c 第一趟转换收尾挂诊断重建", "path": path,
             "before": H8B_BEFORE, "after": H8B_AFTER},
            # hunk 6（重建盒树 v1/v2/v3）三次实机全失败，按纪律停用：
            #   v1（原地释放+重建）：解析期就重建 → done 永不到、整页空白。
            #   v2（bctx/layout 复位 + 有界重试）：rebuild 起来了，done 依旧不到。
            #   v3（影子 content：新 bctx 建好再交换）：done 依旧不到。
            #   ⇒ 机制改由 hunk 8（新 bctx + 旧树留活 + 失败回滚）+ 前端 [SCHED]
            #     记账接管；影子副本的常量本身未入库（third_party 被 .gitignore
            #     忽略，源码随回退丢失），本轮不重造影子。
        ]
    return [
        {"id": "hunk 1 dom_event.c 补 include", "path": path,
         "before": H1_BEFORE, "after": H1_AFTER},
        {"id": "hunk 2 dom_event.c 订阅 DOMAttrModified", "path": path,
         "before": H2_BEFORE, "after": H2_AFTER},
        {"id": "hunk 3 dom_event.c default 分支补重排 + 打点", "path": path,
         "before": H3_BEFORE, "after": H3_AFTER},
        {"id": "hunk 4 dom_event.c 回调入口打点", "path": path,
         "before": H4_BEFORE, "after": H4_AFTER},
    ]


# ---------------------------------------------------------------------------
# hunk 5 · html.c：open/close 打点（谁把 bw 设上、谁又把它清成 NULL）
# ---------------------------------------------------------------------------
# 现场：59 条 [HTML] mut 全是 bw=0，连 setTimeout 之后（页面早已 firstpaint）也是 0。
# 两种可能完全不同：(a) content_open() → html_open() 根本没被调用；
# (b) 调用了但随后 content_close() → html_close() 把 bw 清空了。
# 这一对打点就是用来分开 (a) 与 (b) 的。
H5I_BEFORE = (
    "#include <stdlib.h>\n"
    "#include <nsutils/time.h>\n"
)

H5I_AFTER = (
    "#include <stdlib.h>\n"
    "/* vimtu-patch: open/close 打点要 write(1) 与 snprintf（html.c 本来一个都没有）。 */\n"
    "#include <stdio.h>\n"
    "#include <unistd.h>\n"
    "#include <nsutils/time.h>\n"
)

H5A_BEFORE = (
    "\thtml_content *html = (html_content *) c;\n"
    "\n"
    "\thtml->bw = bw;\n"
)

H5A_AFTER = (
    "\thtml_content *html = (html_content *) c;\n"
    "\n"
    "\t/* vimtu-patch: content_open() 到底有没有走到 html_open()。 */\n"
    "\t{\n"
    "\t\tchar vtb[64];\n"
    "\t\tint vtn = snprintf(vtb, sizeof(vtb), \"[HTML] open bw=%d\\n\",\n"
    "\t\t\t\t   (bw != NULL) ? 1 : 0);\n"
    "\t\tif (vtn > 0) {\n"
    "\t\t\t(void) write(1, vtb, (size_t) vtn);\n"
    "\t\t}\n"
    "\t}\n"
    "\n"
    "\thtml->bw = bw;\n"
)

H5B_BEFORE = (
    "\t/* clear the html content reference to the browser window */\n"
    "\thtmlc->bw = NULL;\n"
)

H5B_AFTER = (
    "\t/* clear the html content reference to the browser window */\n"
    "\t/* vimtu-patch: html_close() 会把 bw 清空 —— 打一条，免得\"bw 丢了\"无从追。 */\n"
    "\t{\n"
    "\t\tstatic const char vtb[] = \"[HTML] close\\n\";\n"
    "\t\t(void) write(1, vtb, sizeof(vtb) - 1);\n"
    "\t}\n"
    "\thtmlc->bw = NULL;\n"
)

# ---------------------------------------------------------------------------
# hunk 8 · html.c：第二趟盒树转换（诊断，URL 门控）
# ---------------------------------------------------------------------------
# 现场（v0.14.2 第六轮）：JS 改完 DOM 之后 box->style 是建树时算好的、永不重算，
# html_reformat() 只做几何 ⇒ 屏幕上永远不变（M1-2 = 0 px）。
# 前三次尝试（v1 原地释放+重建 / v2 bctx 复位+有界重试 / v3 影子 content）全部
# 「done 永不到」。交接单钉死的头号嫌疑：dom_to_box 的续跑定时器以
# (convert_xml_to_box, ctx) 为键，而前端 vimtu_misc_schedule() 按 (cb,p) 去重、
# 入队前先 timer_remove() 同键项 —— ctx 地址一旦被复用，第二趟的起跑就会把
# 第一趟还挂着的续跑静默摘掉，于是它停在「每批 ≤10 个节点」、done 永不到。
# 于是本轮把三件事分开做：
#   ① box_construct.c 的 ctx 环形退役（hunk 7f，**默认关**，retire=1 才开）——
#      实机两次开机已排除该假设，保留开关只为下一轮复跑 A/B；
#   ② 本 hunk：一趟可观察、可回滚的第二趟转换（每跳一行串口）；
#   ③ 前端 [SCHED] 记账（user/browser/vimtu_table.c，URL sched=1 才打）。
# 门控：?box2=once[&box2ms=<ms>][&box2f=1]；不带 box2= ⇒ 一条都不装。
H8A_BEFORE = (
    "static void html_box_convert_done(html_content *c, bool success)\n"
    "{\n"
    "\tnserror err;\n"
)

H8A_AFTER = "\n".join([
    "/* ===== vimtu-patch hunk 8：第二趟盒树转换（诊断，URL 门控） =====",
    " * 背景：NetSurf 的布局是静态的（html_finish_conversion 开头显式拒绝动态文档），",
    " * 于是 JS 改完 DOM 屏上永远不变（M1-2）。这里打通「重建盒树 → 重排 → 上屏」，",
    " * 并把每一跳打到串口；判据只认这几行：",
    " *   [HTML] box2 armed ms=<n> forcefail=<0|1>",
    " *   [HTML] box2 start n=<k> ret=<r> old_bctx=<p> new_bctx=<p>",
    " *   [HTML] box2 done ok=<0|1> n=<k> layout=<p>",
    " *   [HTML] box2 rollback layout=<p> new_bctx_kept=<p>",
    " *   [HTML] box2 reformat via=bw|local",
    " *   [HTML] box2 giveup …",
    " * 门控：?box2=once[&box2ms=<ms>][&box2f=1][&retire=1]",
    " *   不带 box2= ⇒ 一条都不装（产品行为与上游逐字节一致）。",
    " *   box2f=1  ⇒ 强制失败，做「失败必须回滚、页面不许白」的反向对照。",
    " *   retire=1 ⇒ 打开 box_construct.c 的 ctx 环形退役（默认关；该假设已被实机排除，",
    " *              开关留着只为下一轮复跑 A/B：见 box_construct.c hunk 7f 的证据块）。",
    " */",
    "#include <stdarg.h>",
    "#include \"utils/nsurl.h\"",
    "#include \"css/select.h\"",
    "",
    "static void html_reformat(struct content *c, int width, int height);",
    "",
    "static unsigned vimtu_box2_n;",
    "static bool vimtu_box2_armed;",
    "static bool vimtu_box2_forcefail;",
    "static struct box *vimtu_box2_old_layout;",
    "static int *vimtu_box2_old_bctx;",
    "",
    "static void vimtu_box2_log(const char *fmt, ...)",
    "{",
    "\tchar vtb[192];",
    "\tva_list ap;",
    "\tint vn;",
    "",
    "\tva_start(ap, fmt);",
    "\tvn = vsnprintf(vtb, sizeof(vtb), fmt, ap);",
    "\tva_end(ap);",
    "\tif (vn > 0) {",
    "\t\t(void) write(1, vtb,",
    "\t\t\t(size_t) ((vn < (int) sizeof(vtb)) ? vn : (int) sizeof(vtb) - 1));",
    "\t}",
    "}",
    "",
    "static const char *vimtu_box2_url(html_content *c)",
    "{",
    "\tif (c->base_url == NULL)",
    "\t\treturn NULL;",
    "\treturn nsurl_access(c->base_url);",
    "}",
    "",
    "static bool vimtu_box2_wanted(html_content *c)",
    "{",
    "\tconst char *u = vimtu_box2_url(c);",
    "",
    "\treturn (u != NULL) && (strstr(u, \"box2=\") != NULL);",
    "}",
    "",
    "static unsigned vimtu_box2_delay(html_content *c)",
    "{",
    "\tconst char *u = vimtu_box2_url(c);",
    "\tconst char *p;",
    "\tint ms = 0;",
    "",
    "\tif (u == NULL)",
    "\t\treturn 1200u;",
    "\tp = strstr(u, \"box2ms=\");",
    "\tif (p == NULL)",
    "\t\treturn 1200u;",
    "\tp += 7;",
    "\twhile ((*p >= '0') && (*p <= '9')) {",
    "\t\tms = ms * 10 + (int) (*p - '0');",
    "\t\tif (ms > 30000)",
    "\t\t\treturn 30000u;",
    "\t\tp++;",
    "\t}",
    "\treturn (ms > 0) ? (unsigned) ms : 1200u;",
    "}",
    "",
    "/* 默认清；?clear=0 是反向对照（故意不清，判据必须红） */",
    "static bool vimtu_box2_clear_on(html_content *c)",
    "{",
    "\tconst char *u = vimtu_box2_url(c);",
    "",
    "\treturn !((u != NULL) && (strstr(u, \"clear=0\") != NULL));",
    "}",
    "",
    "static void vimtu_box2_done(html_content *c, bool success);",
    "static void vimtu_box2_go(void *p);",
    "",
    "/* 第一趟转换完成时由 html_box_convert_done() 调用（门控不过就什么都不做） */",
    "static void vimtu_box2_arm(html_content *c)",
    "{",
    "\tconst char *u;",
    "\tunsigned ms;",
    "",
    "\tif (vimtu_box2_armed || (vimtu_box2_wanted(c) == false))",
    "\t\treturn;",
    "",
    "\tvimtu_box2_armed = true;",
    "\tu = vimtu_box2_url(c);",
    "\tif ((u != NULL) && (strstr(u, \"box2f=1\") != NULL))",
    "\t\tvimtu_box2_forcefail = true;",
    "",
    "\tms = vimtu_box2_delay(c);",
    "\tvimtu_box2_log(\"[HTML] box2 armed ms=%u forcefail=%d\\n\",",
    "\t\t       ms, vimtu_box2_forcefail ? 1 : 0);",
    "\t(void) guit->misc->schedule((int) ms, vimtu_box2_go, c);",
    "}",
    "",
    "static void vimtu_box2_go(void *p)",
    "{",
    "\thtml_content *c = p;",
    "\tdom_node *html = NULL;",
    "\tdom_exception exc;",
    "\tnserror err;",
    "\tint *newbctx;",
    "",
    "\tif ((c->aborted) || (c->document == NULL) || (c->layout == NULL)) {",
    "\t\tvimtu_box2_log(\"[HTML] box2 giveup aborted=%d dom=%d layout=%d\\n\",",
    "\t\t\t       c->aborted ? 1 : 0,",
    "\t\t\t       (c->document != NULL) ? 1 : 0,",
    "\t\t\t       (c->layout != NULL) ? 1 : 0);",
    "\t\treturn;",
    "\t}",
    "",
    "\texc = dom_document_get_document_element(c->document, (void *) &html);",
    "\tif ((exc != DOM_NO_ERR) || (html == NULL)) {",
    "\t\tvimtu_box2_log(\"[HTML] box2 giveup dom exc=%d\\n\", (int) exc);",
    "\t\treturn;",
    "\t}",
    "",
    "\t/* 新 bctx：旧树的内存留在旧 bctx 里（既不复用也不释放），",
    "\t * 失败时把 layout/bctx 一起换回去 ⇒ 回滚无损。",
    "\t * ★ 直接复用旧 bctx 是 v1 的崩因（talloc 上下文先被 free 又被用）。 */",
    "\tnewbctx = talloc_zero(0, int);",
    "\tif (newbctx == NULL) {",
    "\t\tvimtu_box2_log(\"[HTML] box2 giveup nomem\\n\");",
    "\t\tdom_node_unref(html);",
    "\t\treturn;",
    "\t}",
    "\tvimtu_box2_old_bctx = c->bctx;",
    "\tvimtu_box2_old_layout = c->layout;",
    "\tc->bctx = newbctx;",
    "",
    "\tvimtu_box2_n++;",
    "\t/* hunk 8c：二次选样式前清掉 libcss node data。不清 ⇒ 第二趟刚进第一个元素",
    "\t * 就 assert(old_node_data == NULL) abort（css/select.c:1747）。 */",
    "\tif (vimtu_box2_clear_on(c)) {",
    "\t\tnscss_clear_libcss_node_data(html);",
    "\t\tvimtu_box2_log(\"[HTML] box2 clear=1\\n\");",
    "\t} else {",
    "\t\tvimtu_box2_log(\"[HTML] box2 clear=0 reverse-control\\n\");",
    "\t}",
    "",
    "\terr = dom_to_box(html, c, vimtu_box2_done, &c->box_conversion_context);",
    "\tvimtu_box2_log(\"[HTML] box2 start n=%u ret=%d old_bctx=%p new_bctx=%p\\n\",",
    "\t\t       vimtu_box2_n, (int) err,",
    "\t\t       (void *) vimtu_box2_old_bctx, (void *) newbctx);",
    "\tif (err != NSERROR_OK) {",
    "\t\tc->bctx = vimtu_box2_old_bctx;",
    "\t\tvimtu_box2_old_bctx = NULL;",
    "\t\tvimtu_box2_old_layout = NULL;",
    "\t}",
    "\tdom_node_unref(html);",
    "}",
    "",
    "static void vimtu_box2_done(html_content *c, bool success)",
    "{",
    "\tint *newbctx = c->bctx;",
    "",
    "\tc->box_conversion_context = NULL;",
    "",
    "\tif (success && vimtu_box2_forcefail) {",
    "\t\tvimtu_box2_log(\"[HTML] box2 forcefail\\n\");",
    "\t\tsuccess = false;",
    "\t}",
    "",
    "\tvimtu_box2_log(\"[HTML] box2 done ok=%d n=%u layout=%p\\n\",",
    "\t\t       success ? 1 : 0, vimtu_box2_n, (void *) c->layout);",
    "",
    "\tif (success == false) {",
    "\t\t/* 回滚：旧树与旧 bctx 都还在 → 页面按原样继续画（不许白） */",
    "\t\tif (vimtu_box2_old_layout != NULL)",
    "\t\t\tc->layout = vimtu_box2_old_layout;",
    "\t\tif (vimtu_box2_old_bctx != NULL)",
    "\t\t\tc->bctx = vimtu_box2_old_bctx;",
    "\t\tvimtu_box2_log(\"[HTML] box2 rollback layout=%p new_bctx_kept=%p\\n\",",
    "\t\t\t       (void *) c->layout, (void *) newbctx);",
    "\t\tvimtu_box2_old_layout = NULL;",
    "\t\tvimtu_box2_old_bctx = NULL;",
    "\t\treturn;",
    "\t}",
    "",
    "\tvimtu_box2_old_layout = NULL;",
    "\tvimtu_box2_old_bctx = NULL;",
    "",
    "\t/* 重建之后必须重排一次：box_construct 只建树，几何是 layout_document 算的。",
    "\t * 走 browser_window_schedule_reformat() 才拿得到浏览器真实视口尺寸。 */",
    "\tif ((c->bw != NULL) &&",
    "\t    (browser_window_schedule_reformat(c->bw) == NSERROR_OK)) {",
    "\t\tvimtu_box2_log(\"[HTML] box2 reformat via=bw\\n\");",
    "\t} else {",
    "\t\thtml_reformat(&c->base, c->base.width, c->base.height);",
    "\t\tvimtu_box2_log(\"[HTML] box2 reformat via=local w=%d h=%d\\n\",",
    "\t\t\t       c->base.width, c->base.height);",
    "\t}",
    "}",
    "",
    "static void html_box_convert_done(html_content *c, bool success)",
    "{",
    "\t/* vimtu-patch hunk 8 标记行：让 before 在 after 里不再出现（幂等自检要求） */",
    "\tnserror err;",
]) + "\n"

# 8b：第一趟转换收尾处挂上诊断重建（只有 URL 带 box2= 才会真的挂）
H8B_BEFORE = (
    "\tcontent_set_ready(&c->base);\n"
    "\n"
    "\thtml_proceed_to_done(c);\n"
    "\n"
    "\tdom_node_unref(html);\n"
)

H8B_AFTER = (
    "\tcontent_set_ready(&c->base);\n"
    "\n"
    "\thtml_proceed_to_done(c);\n"
    "\n"
    "\t/* vimtu-patch hunk 8：第一趟转换完成 ⇒ 若 URL 门控开着，挂一趟诊断重建 */\n"
    "\tvimtu_box2_arm(c);\n"
    "\n"
    "\tdom_node_unref(html);\n"
)


def rel(path):
    try:
        return os.path.relpath(path, ROOT).replace("\\", "/")
    except ValueError:
        return path


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


def write_bytes(path, data):
    with open(path, "wb") as f:
        f.write(data)


def encode(text, crlf):
    blob = text.encode("utf-8")
    if crlf:
        blob = blob.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    return blob


def show(blob):
    text = blob.decode("utf-8", "backslashreplace")
    return "\n".join("      | " + ln for ln in text.splitlines())


def main():
    ap = argparse.ArgumentParser(
        description="给 NetSurf dom_event.c 打「JS 改 DOM 要重排」的幂等补丁")
    ap.add_argument("--check", action="store_true", help="只检查，不写盘")
    ap.add_argument("--revert", action="store_true", help="回到上游原样")
    ap.add_argument("--file", default=None,
                    help="目标文件（缺省按 --which 选 dom_event.c / html.c）")
    ap.add_argument("--which", default="dom", choices=("dom", "html", "box", "css", "cssh", "both"),
                    help="dom = dom_event.c 的 4 个 hunk；html = html.c 的 open/close 打点；"
                         "both = 先 dom 再 html（流水线用这个）")
    args = ap.parse_args()

    # both：先把 dom_event.c 干完，再递归处理 html.c（保持"一步只动一个文件"的实现不变）
    if args.which == "both":
        rc = 0
        # 五组全进 both：上游重拉后一次重放就能把［BOX］打点/清缓存全部恢复。
        for w, default in (("dom", DEFAULT_FILE), ("html", HTML_FILE),
                           ("box", BOX_FILE), ("css", SELECT_C_FILE),
                           ("cssh", SELECT_H_FILE)):
            sub = [sys.executable, os.path.abspath(__file__), "--which", w,
                   "--file", args.file if (args.file and w == "dom") else default]
            if args.check:
                sub.append("--check")
            if args.revert:
                sub.append("--revert")
            r = __import__("subprocess").call(sub)
            rc = rc or r
        return rc

    if args.file is None:
        if args.which == "dom":
            args.file = DEFAULT_FILE
        elif args.which == "box":
            args.file = BOX_FILE
        elif args.which == "css":
            args.file = SELECT_C_FILE
        elif args.which == "cssh":
            args.file = SELECT_H_FILE
        else:
            args.file = HTML_FILE

    if not os.path.isfile(args.file):
        print("ERROR 找不到 %s（先跑 py -3 tools/fetch_port_sources.py）" % args.file)
        return 2

    patches = build_patches(args.file, args.which)
    text = read_bytes(args.file)
    crlf = b"\r\n" in text

    state = []
    problems = []
    for p in patches:
        before = encode(p["before"], crlf)
        after = encode(p["after"], crlf)
        n_before = text.count(before)
        n_after = text.count(after)
        if n_after == 1 and n_before == 0:
            st = "patched"
        elif n_before == 1 and n_after == 0:
            st = "pristine"
        else:
            st = "broken"
            problems.append((p, n_before, n_after))
        state.append({"patch": p, "state": st})

    if problems:
        for p, n_before, n_after in problems:
            print("FAIL  %s：%s 与预期不符（上游改版或文件被手工改过？）"
                  % (p["id"], rel(p["path"])))
            print("      出现次数：上游原文 %d 次，补丁后文本 %d 次" % (n_before, n_after))
            print("      期望逐字节包含（TAB 即对齐用制表符）：")
            print(show(encode(p["before"], crlf)))
            print("      **本次未写入任何文件**")
        return 1

    if args.revert:
        todo = [s["patch"] for s in state if s["state"] == "patched"]
        verb = "REVERTED"
        want_present, want_absent = "before", "after"
        if not todo:
            print("SKIP  已是上游原样（%s）" % rel(args.file))
            return 0
    else:
        todo = [s["patch"] for s in state if s["state"] == "pristine"]
        verb = "PATCHED"
        want_present, want_absent = "after", "before"
        if not todo:
            print("SKIP  补丁已全部在位（%s）" % rel(args.file))
            return 0

    for p in todo:
        before = encode(p["before"], crlf)
        after = encode(p["after"], crlf)
        if args.revert:
            text = text.replace(after, before, 1)
        else:
            text = text.replace(before, after, 1)

    if args.check:
        for p in todo:
            print("WOULD-%s  %s（%s）"
                  % ("REVERT" if args.revert else "PATCH", p["id"], rel(p["path"])))
        return 0

    write_bytes(args.file, text)

    back = read_bytes(args.file)
    for p in todo:
        present = encode(p[want_present], crlf)
        absent = encode(p[want_absent], crlf)
        if present not in back or absent in back:
            print("FAIL  写盘后自检不通过（%s · %s）" % (rel(args.file), p["id"]))
            return 1

    for p in todo:
        print("%s  %s（%s）" % (verb, p["id"], rel(p["path"])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
