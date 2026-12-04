#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/netsurf_patch_js.py —— 让 NetSurf 的 duktape 引擎在 VimtuOS 上「可观测」，
并给宿主留一个挂原生函数的钩子。

为什么必须有它
--------------
`third_party/netsurf/` 由 `tools/fetch_port_sources.py` 从上游 tarball 拉下来、
**被 .gitignore 忽略** —— 重跑一次拉取，这里的修复会**静默消失**。
所以补丁必须存在仓库里、幂等重放。

真因（不是猜）
--------------
`content/handlers/javascript/duktape/dukky.c` 里 JS 报错唯一出口是
`dukky_dump_error()`：

    NSLOG(jserrors, WARNING, "Uncaught error in JS: %s",
          duk_safe_to_stacktrace(ctx, -1));

本构建**没有** `-DWITH_NSLOG`（见 tools/netsurf_core_build_win.sh 的 CFLAGS），
并且 nslog 的 `verbose_log` 默认 0（前端只有 `VIMTU_VERBOSE_LOG=1` 才打开）
→ 这句话在真实设备上**一个字都不会输出**。
于是「页面里 JS 抛异常 → 引擎还活着但页面不动」这种故障在串口日志上完全无迹可寻。
同理 `dukky_check_timeout()` 撞到 10s 上限时也是内部静默返回，只能看到
「页面卡住」，没有「超时」这条证据 —— 无法区分「超时」与「死锁/死循环在别处」。

前端已把 fd 2 重定向到串口（`user/browser/vimtu_main.c` 的 `dup2(1, 2)`），
所以在核心里 `fprintf(stderr, ...)` 会直接落到串口日志。
`dukky.c` 已经 `#include "utils/log.h"`，而那个头里 `#include <stdio.h>`，
因此本补丁**不需要**额外加 include。

补丁内容（3 个 hunk，共 5 处替换）
----------------------------------
hunk 1  dukky.c：新增 static `vimtu_js_log_error()`，把错误摘成一行打到 stderr：
        `[JS] error name=<n> line=<l> file=<f> msg=<m>`（取不到打 `?`，
        `msg` 换行压平、超 160 字节截断）。原 NSLOG 原样保留，不改返回值/控制流。
hunk 2  dukky.c：dukky_check_timeout() 判定超时时打一行 `[JS] timeout ms=10000`，
        同一 thread 同一次 exec 最多打一次（static 记住上次已报的 exec_start_time）。
hunk 3  宿主全局注入钩子：
        3a) js.h       新增 `js_host_global_hook_fn` typedef + `js_set_host_global_hook()`；
                        **不引入任何 duktape 头依赖**（参数用 void *）。
        3b) dukky.c    新增 `static js_host_global_hook_fn host_global_hook` 与 setter。
        3c) dukky.c    在 `duk_put_global_string(CTX, EVENT_MAGIC);` 之后、加载 polyfill
                        之前调用钩子（global 此时已是 Window 对象，node/event 映射表已就位，
                        generics.js 还没跑，不会被它删掉我们的成员）。

用法
----
    py -3 tools/netsurf_patch_js.py                # 打补丁（幂等；已打过报 SKIP）
    py -3 tools/netsurf_patch_js.py --check        # 只检查，不写盘
    py -3 tools/netsurf_patch_js.py --revert       # 回到上游原样
    py -3 tools/netsurf_patch_js.py --dukky <path> --js-h <path>   # 指定目标（调试用）

退出码：0 = 已打过/刚打完；1 = 打不上（打印哪一段不匹配 + 期望文本）；2 = 文件缺失。
"""
import argparse
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

NS_JS = os.path.join(ROOT, "third_party", "netsurf", "content", "handlers",
                     "javascript")
DEFAULT_DUKKY = os.path.join(NS_JS, "duktape", "dukky.c")
DEFAULT_JS_H = os.path.join(NS_JS, "js.h")

# ---------------------------------------------------------------------------
# hunk 1 · dukky_dump_error() 之后补一条永远可见的错误日志
# 上游原样（逐字节；缩进是 TAB）
# ---------------------------------------------------------------------------
H1_BEFORE = (
    "static void dukky_dump_error(duk_context *ctx)\n"
    "{\n"
    "\t/* stack is ..., errobj */\n"
    "\tduk_dup_top(ctx);\n"
    "\t/* ..., errobj, errobj */\n"
    "\tNSLOG(jserrors, WARNING, \"Uncaught error in JS: %s\", duk_safe_to_stacktrace(ctx, -1));\n"
    "\t/* ..., errobj, errobj.stackstring */\n"
    "\tduk_pop(ctx);\n"
    "\t/* ..., errobj */\n"
    "}\n"
)

H1_AFTER = (
    "/* vimtu-patch: 本构建没有 -DWITH_NSLOG，且 nslog 的 verbose_log 默认 0，\n"
    " * 所以 dukky_dump_error() 里那句 NSLOG 在真实设备上等于不存在 —— JS 报错\n"
    " * 完全不可观测，\"引擎活着但页面不动\" 就无从定位。前端已把 fd 2 重定向到\n"
    " * 串口（user/browser/vimtu_main.c 的 dup2(1, 2)），所以这里直接写 stderr\n"
    " * 就等价于写进串口日志。格式写死成一行，方便 grep '[JS] error'。\n"
    " * 要求调用时栈顶是错误值，返回时栈不变（调用方还要接着 duk_pop）。\n"
    " */\n"
    "#define VIMTU_JS_MSG_MAX 160\n"
    "static void vimtu_js_log_error(duk_context *ctx)\n"
    "{\n"
    "\tchar msgline[VIMTU_JS_MSG_MAX + 1];\n"
    "\tconst char *name = \"?\";\n"
    "\tconst char *message = \"?\";\n"
    "\tconst char *file = \"?\";\n"
    "\tconst char *line = \"?\";\n"
    "\tbool pushed = false;\n"
    "\tsize_t in;\n"
    "\tsize_t out = 0;\n"
    "\n"
    "\tif (!duk_is_object(ctx, -1)) {\n"
    "\t\t/* throw \"boom\" / throw 42 之类：非对象没有 name/lineNumber 可取，\n"
    "\t\t * 就把栈顶值本身当 message（duk_safe_to_lstring 不会抛）。*/\n"
    "\t\tmessage = duk_safe_to_lstring(ctx, -1, NULL);\n"
    "\t} else {\n"
    "\t\t/* ..., errobj */\n"
    "\t\tduk_get_prop_string(ctx, -1, \"name\");\n"
    "\t\tduk_get_prop_string(ctx, -2, \"message\");\n"
    "\t\tduk_get_prop_string(ctx, -3, \"fileName\");\n"
    "\t\tduk_get_prop_string(ctx, -4, \"lineNumber\");\n"
    "\t\t/* ..., errobj name message fileName lineNumber */\n"
    "\t\tpushed = true;\n"
    "\t\t/* 属性不存在（undefined/null）就保持 \"?\"，别打出 name=undefined */\n"
    "\t\tif (!duk_is_undefined(ctx, -4) && !duk_is_null(ctx, -4)) {\n"
    "\t\t\tname = duk_safe_to_lstring(ctx, -4, NULL);\n"
    "\t\t}\n"
    "\t\tif (!duk_is_undefined(ctx, -3) && !duk_is_null(ctx, -3)) {\n"
    "\t\t\tmessage = duk_safe_to_lstring(ctx, -3, NULL);\n"
    "\t\t}\n"
    "\t\tif (!duk_is_undefined(ctx, -2) && !duk_is_null(ctx, -2)) {\n"
    "\t\t\tfile = duk_safe_to_lstring(ctx, -2, NULL);\n"
    "\t\t}\n"
    "\t\tif (!duk_is_undefined(ctx, -1) && !duk_is_null(ctx, -1)) {\n"
    "\t\t\tline = duk_safe_to_lstring(ctx, -1, NULL);\n"
    "\t\t}\n"
    "\t}\n"
    "\n"
    "\t/* 压平成一行并截到 160 字节：串口日志里多行会把后续输出冲散，过长的\n"
    "\t * message（比如被打包进异常里的整段 HTML）会把日志撑爆。截断时往回退\n"
    "\t * 到 UTF-8 字符边界，免得切出半个汉字。*/\n"
    "\tfor (in = 0; message[in] != '\\0' && out < VIMTU_JS_MSG_MAX; in++) {\n"
    "\t\tchar c = message[in];\n"
    "\t\tif (c == '\\n' || c == '\\r') {\n"
    "\t\t\tc = ' ';\n"
    "\t\t}\n"
    "\t\tmsgline[out++] = c;\n"
    "\t}\n"
    "\tif (message[in] != '\\0') {\n"
    "\t\twhile (out > 0 && (msgline[out - 1] & 0xC0) == 0x80) {\n"
    "\t\t\tout--;\n"
    "\t\t}\n"
    "\t\tif (out > 0 && (msgline[out - 1] & 0xC0) == 0xC0) {\n"
    "\t\t\tout--;\n"
    "\t\t}\n"
    "\t}\n"
    "\tmsgline[out] = '\\0';\n"
    "\n"
    "\tfprintf(stderr, \"[JS] error name=%s line=%s file=%s msg=%s\\n\",\n"
    "\t\tname, line, file, msgline);\n"
    "\n"
    "\tif (pushed) {\n"
    "\t\tduk_pop_n(ctx, 4);\n"
    "\t}\n"
    "\t/* ..., errobj */\n"
    "}\n"
    "\n"
    "static void dukky_dump_error(duk_context *ctx)\n"
    "{\n"
    "\t/* stack is ..., errobj */\n"
    "\tduk_dup_top(ctx);\n"
    "\t/* ..., errobj, errobj */\n"
    "\tNSLOG(jserrors, WARNING, \"Uncaught error in JS: %s\", duk_safe_to_stacktrace(ctx, -1));\n"
    "\t/* ..., errobj, errobj.stackstring */\n"
    "\tduk_pop(ctx);\n"
    "\t/* ..., errobj */\n"
    "\tvimtu_js_log_error(ctx); /* vimtu: NSLOG 被编译掉，这里补一条永远可见的 */\n"
    "}\n"
)

# ---------------------------------------------------------------------------
# hunk 2 · dukky_check_timeout() 超时打点（每次 exec 最多一条）
# ---------------------------------------------------------------------------
H2_BEFORE = (
    "duk_bool_t dukky_check_timeout(void *udata)\n"
    "{\n"
    "#define JS_EXEC_TIMEOUT_MS 10000 /* 10 seconds */\n"
    "\tjsheap *heap = (jsheap *) udata;\n"
    "\tuint64_t now;\n"
    "\n"
    "\t(void) nsu_getmonotonic_ms(&now);\n"
    "\n"
    "\t/* This function may be called during duk heap construction,\n"
    "\t * so only test for execution timeout if we've recorded a\n"
    "\t * start time.\n"
    "\t */\n"
    "\treturn heap->exec_start_time != 0 &&\n"
    "\t\t\tnow > (heap->exec_start_time + JS_EXEC_TIMEOUT_MS);\n"
    "}\n"
)

H2_AFTER = (
    "duk_bool_t dukky_check_timeout(void *udata)\n"
    "{\n"
    "#define JS_EXEC_TIMEOUT_MS 10000 /* 10 seconds */\n"
    "\tjsheap *heap = (jsheap *) udata;\n"
    "\tuint64_t now;\n"
    "\t/* vimtu-patch: 同一次 exec 里 duktape 会反复调用本回调，不去重的话一次\n"
    "\t * 超时能刷出成百上千行。这里用文件级 static 记住\"上次已报过的\n"
    "\t * exec_start_time\"，而不是给 struct jsthread 加标志位，理由：\n"
    "\t *   1) 改动最小：只有本文件一个 static，不碰结构体布局与初始化路径；\n"
    "\t *   2) 本函数只拿到 void *udata（jsheap），拿不到 jsthread；\n"
    "\t *   3) exec_start_time 由 dukky_reset_start_time() 在每次 exec 前重新写成\n"
    "\t *      一个新的单调毫秒值，所以\"值相同\"等价于\"还是同一次 exec\"。\n"
    "\t * 代价：两个 heap 恰好同一毫秒开始 exec 时会少报一条（无害）。*/\n"
    "\tstatic uint64_t vimtu_timeout_reported = 0;\n"
    "\tduk_bool_t timed_out;\n"
    "\n"
    "\t(void) nsu_getmonotonic_ms(&now);\n"
    "\n"
    "\t/* This function may be called during duk heap construction,\n"
    "\t * so only test for execution timeout if we've recorded a\n"
    "\t * start time.\n"
    "\t */\n"
    "\ttimed_out = heap->exec_start_time != 0 &&\n"
    "\t\t\tnow > (heap->exec_start_time + JS_EXEC_TIMEOUT_MS);\n"
    "\n"
    "\tif (timed_out && vimtu_timeout_reported != heap->exec_start_time) {\n"
    "\t\tvimtu_timeout_reported = heap->exec_start_time;\n"
    "\t\tfprintf(stderr, \"[JS] timeout ms=%d\\n\", JS_EXEC_TIMEOUT_MS);\n"
    "\t}\n"
    "\n"
    "\treturn timed_out;\n"
    "}\n"
)

# ---------------------------------------------------------------------------
# hunk 3a · js.h：宿主扩展钩子声明（不引入 duktape 头依赖）
# ---------------------------------------------------------------------------
H3A_BEFORE = (
    "void js_event_cleanup(jsthread *thread, struct dom_event *evt);\n"
    "\n"
    "#endif /* NETSURF_JAVASCRIPT_JS_H_ */\n"
)

H3A_AFTER = (
    "void js_event_cleanup(jsthread *thread, struct dom_event *evt);\n"
    "\n"
    "/** 宿主扩展钩子：每个 JS 线程（每个 browsing context）在 polyfill 求值之前被调用一次。\n"
    " *  实现方可以在 duk_context 的 global（= Window 对象）上挂自己的原生函数。 */\n"
    "typedef void (*js_host_global_hook_fn)(void *duk_ctx);\n"
    "void js_set_host_global_hook(js_host_global_hook_fn fn);\n"
    "\n"
    "#endif /* NETSURF_JAVASCRIPT_JS_H_ */\n"
)

# ---------------------------------------------------------------------------
# hunk 3b · dukky.c：钩子变量 + setter
# ---------------------------------------------------------------------------
H3B_BEFORE = (
    "#define THREAD_MAP MAGIC(THREAD_MAP)\n"
    "\n"
    "/**\n"
    " * dukky javascript heap\n"
    " */\n"
)

H3B_AFTER = (
    "#define THREAD_MAP MAGIC(THREAD_MAP)\n"
    "\n"
    "/* vimtu-patch: 宿主扩展钩子（给 M2 的 XHR/存储用）。这里用 void * 而不是\n"
    " * duk_context *，是因为 js.h 不能引入 duktape 头（前端只有 -I$NS 与\n"
    " * -I$NS/content/handlers，拿不到 duktape 的 include 路径）；真正的强转在\n"
    " * js_newthread() 里的调用处做。\n"
    " */\n"
    "static js_host_global_hook_fn host_global_hook = NULL;\n"
    "\n"
    "/* exported interface documented in js.h */\n"
    "void js_set_host_global_hook(js_host_global_hook_fn fn)\n"
    "{\n"
    "\thost_global_hook = fn;\n"
    "}\n"
    "\n"
    "/**\n"
    " * dukky javascript heap\n"
    " */\n"
)

# ---------------------------------------------------------------------------
# hunk 3c · dukky.c：js_newthread() 里的调用点
# ---------------------------------------------------------------------------
H3C_BEFORE = (
    "\t/* And now the event mapping table */\n"
    "\tduk_push_object(CTX);\n"
    "\tduk_put_global_string(CTX, EVENT_MAGIC);\n"
    "\n"
    "\t/* Now load the polyfills */\n"
)

H3C_AFTER = (
    "\t/* And now the event mapping table */\n"
    "\tduk_push_object(CTX);\n"
    "\tduk_put_global_string(CTX, EVENT_MAGIC);\n"
    "\n"
    "\t/* vimtu-patch: 宿主扩展钩子。此刻 global 已经是 Window 对象（上面的\n"
    "\t * duk_set_global_object），node/event 映射表也已就位，而 polyfill.js /\n"
    "\t * generics.js 都还没求值 —— 宿主挂上去的原生函数不会被 generics.js 末尾那句\n"
    "\t * duk_del_prop_string(CTX, -1, \"NetSurf\") 波及。每个 JS 线程（= 每个\n"
    "\t * browsing context）只走一次这里。js.h 声明的是 void *，这里强转回\n"
    "\t * duk_context *。\n"
    "\t */\n"
    "\tif (host_global_hook != NULL) {\n"
    "\t\thost_global_hook((void *)CTX);\n"
    "\t}\n"
    "\n"
    "\t/* Now load the polyfills */\n"
)


def build_patches(dukky_path, js_h_path):
    """三组 hunk 展开成 5 处独立替换。"""
    return [
        {
            "id": "hunk 1  JS 报错落串口（vimtu_js_log_error）",
            "path": dukky_path,
            "before": H1_BEFORE,
            "after": H1_AFTER,
        },
        {
            "id": "hunk 2  超时打点（dukky_check_timeout）",
            "path": dukky_path,
            "before": H2_BEFORE,
            "after": H2_AFTER,
        },
        {
            "id": "hunk 3a js.h 钩子声明",
            "path": js_h_path,
            "before": H3A_BEFORE,
            "after": H3A_AFTER,
        },
        {
            "id": "hunk 3b dukky.c 钩子变量 + setter",
            "path": dukky_path,
            "before": H3B_BEFORE,
            "after": H3B_AFTER,
        },
        {
            "id": "hunk 3c dukky.c js_newthread() 调用点",
            "path": dukky_path,
            "before": H3C_BEFORE,
            "after": H3C_AFTER,
        },
    ]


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
    """把脚本里的模板变成文件里真正的字节序列（跟随目标文件的换行风格）。"""
    blob = text.encode("utf-8")
    if crlf:
        blob = blob.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
    return blob


def show(blob):
    """把期望文本按行打印出来（TAB 保持可见对齐）。"""
    text = blob.decode("utf-8", "backslashreplace")
    return "\n".join("      | " + ln for ln in text.splitlines())


def main():
    ap = argparse.ArgumentParser(
        description="给 NetSurf duktape 打 VimtuOS 的可观测性补丁（幂等）")
    ap.add_argument("--check", action="store_true",
                    help="只检查，不写盘")
    ap.add_argument("--revert", action="store_true",
                    help="回到上游原样")
    ap.add_argument("--dukky", default=DEFAULT_DUKKY,
                    help="dukky.c 路径（默认 third_party/netsurf/.../dukky.c）")
    ap.add_argument("--js-h", dest="js_h", default=DEFAULT_JS_H,
                    help="js.h 路径（默认 third_party/netsurf/.../javascript/js.h）")
    args = ap.parse_args()

    patches = build_patches(args.dukky, args.js_h)

    # 1) 先确认两个文件都在
    missing = []
    seen = []
    for p in patches:
        if p["path"] in seen:
            continue
        seen.append(p["path"])
        if not os.path.isfile(p["path"]):
            missing.append(p["path"])
    if missing:
        for path in missing:
            print("ERROR 找不到 %s（先跑 py -3 tools/fetch_port_sources.py）" % path)
        return 2

    texts = {path: read_bytes(path) for path in seen}
    crlf = {path: (b"\r\n" in texts[path]) for path in seen}

    # 2) 逐一判定：已打 / 待打 / 匹配不上（先全部判定完，任何一处不匹配就整体放弃）
    state = []
    problems = []
    for p in patches:
        t = texts[p["path"]]
        before = encode(p["before"], crlf[p["path"]])
        after = encode(p["after"], crlf[p["path"]])
        n_before = t.count(before)
        n_after = t.count(after)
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
            print("      文中出现次数：上游原文 %d 次，补丁后文本 %d 次"
                  "（正常情况下两者应各有 0/1 次，且不共存）"
                  % (n_before, n_after))
            print("      期望逐字节包含（TAB 即对齐用制表符）：")
            print(show(encode(p["before"], crlf[p["path"]])))
            print("      若文件被手工改过，请先 svn/git 还原或 py -3 %s --revert 再重试。"
                  % rel(os.path.abspath(__file__)))
            print("      **本次未写入任何文件**")
        return 1

    # 3) 该动哪些
    if args.revert:
        todo = [s["patch"] for s in state if s["state"] == "patched"]
        verb = "REVERTED"
        want_present, want_absent = "before", "after"
        if not todo:
            print("SKIP  已是上游原样（%s / %s）"
                  % (rel(args.dukky), rel(args.js_h)))
            return 0
    else:
        todo = [s["patch"] for s in state if s["state"] == "pristine"]
        verb = "PATCHED"
        want_present, want_absent = "after", "before"
        if not todo:
            print("SKIP  补丁已全部在位（%s / %s）"
                  % (rel(args.dukky), rel(args.js_h)))
            return 0

    # 4) 在内存里全部替换完（--check 就到此为止，绝不半途写盘）
    for p in todo:
        path = p["path"]
        before = encode(p["before"], crlf[path])
        after = encode(p["after"], crlf[path])
        if args.revert:
            texts[path] = texts[path].replace(after, before, 1)
        else:
            texts[path] = texts[path].replace(before, after, 1)

    if args.check:
        for p in todo:
            print("WOULD-%s  %s（%s）"
                  % ("REVERT" if args.revert else "PATCH", p["id"], rel(p["path"])))
        return 0

    touched = []
    for p in todo:
        if p["path"] not in touched:
            touched.append(p["path"])
    for path in touched:
        write_bytes(path, texts[path])

    # 5) 写盘后自检：重新读回，断言目标文本在、原文本不在
    back = {path: read_bytes(path) for path in touched}
    for p in todo:
        path = p["path"]
        present = encode(p[want_present], crlf[path])
        absent = encode(p[want_absent], crlf[path])
        if present not in back[path] or absent in back[path]:
            print("FAIL  写盘后自检不通过（%s · %s）" % (rel(path), p["id"]))
            return 1

    for p in todo:
        print("%s  %s（%s）" % (verb, p["id"], rel(p["path"])))
    if not args.revert:
        print("      说明：JS 报错/超时现在直接写 stderr → 前端 dup2 到了串口，"
              "串口日志里 grep '[JS] '")
    return 0


if __name__ == "__main__":
    sys.exit(main())
