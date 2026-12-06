#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/libdom_patch_classes.py - v0.14.2 D1：libdom 的 class 类名缓存补丁

用法：
    py -3 tools/libdom_patch_classes.py             # 打补丁（幂等，已打就 SKIP）
    py -3 tools/libdom_patch_classes.py --check     # 只报状态，不改文件
    py -3 tools/libdom_patch_classes.py --revert     # 撤回到上游原文（做对照/排查用）

为什么需要（缺陷 D1，实机症状：JS 改了 class、页面永远灰）：
    libdom 只在**新建** class 属性节点时建一份"预解析类名缓存"
    （src/core/element.c: _dom_element_attr_list_node_create -> _dom_element_create_classes，
    调用点在 346 行）；而"属性已存在、只改它的值"走 _dom_element_set_attr 的**替换分支**：
    派发完 DOMAttrModified / DOMSubtreeModified 就只调 dom_attr_set_value，**从不重建缓存**。
    classList.add()/remove() 恰好是后者（tokenlist.c: _dom_tokenlist_reify ->
    dom_element_set_attribute）。于是属性文本变了，而 libcss 通过
    content/handlers/css/select.c 的 node_classes -> dom_element_get_classes 读到的
    还是旧类名 ⇒ `.ok1{...}` 这类类选择器永远不命中。

补丁三件事：
    1) 加 #include <unistd.h>（诊断走 write(1)，本仓纪律：stderr 在本系统上不通）；
    2) 加两个开关 + 一个 dump：
         vimtu_dom_classes_fix  1=重建缓存（产品默认）/ 0=故意不重建（反向对照）
         vimtu_dom_d1_dbg       1=只在 class 属性被替换时打 [D1] 行（产品默认 0）
       两个变量由浏览器按启动 URL 的 clsfix=0 / clsdbg=1 设置（见 user/browser/vimtu_main.c）；
    3) 在替换分支里补一次 _dom_element_create_classes（它自己先释放旧缓存）。

纪律：third_party/ 被 .gitignore 忽略，重拉源码会丢掉这个补丁 ⇒
      tools/netsurf_lib_build_win.sh 每次构建前重放，tools/fetch_port_sources.py 拉完也重放。
"""

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = os.path.join(ROOT, "third_party", "netsurf", "libdom", "src", "core", "element.c")

# ---------------------------------------------------------------- hunk 1：include
INC_BEFORE = (
    "#include <assert.h>\n"
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
)

INC_AFTER = (
    "#include <assert.h>\n"
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
    "#include <unistd.h>\t/* vimtu-patch D1：诊断走 write(1) */\n"
)

# ------------------------------------------------- hunk 2：开关 + dump（插在表函数后）
BLOCK_A = (
    "/* vimtu-patch D1 (v0.14.2): class 类名缓存的两个开关 + 诊断。\n"
    " * 上游缺口：元素**已有** class 属性时，改它的值只走 dom_attr_set_value，\n"
    " * 不重建 ele->classes 预解析缓存（只有\"新建属性\"那条路会建，见\n"
    " * _dom_element_attr_list_node_create）。classList.add()/remove() 正是前者\n"
    " * （tokenlist.c: _dom_tokenlist_reify -> dom_element_set_attribute），于是属性文本\n"
    " * 变了、而 libcss 经 dom_element_get_classes 读到的还是旧类名。\n"
    " *   vimtu_dom_classes_fix  1=重建缓存（产品默认）；0=故意不重建（反向对照）\n"
    " *   vimtu_dom_d1_dbg       1=只在 class 属性被替换时打 [D1] 行（产品默认 0）\n"
    " * 两个变量由浏览器按启动 URL 的 clsfix=0 / clsdbg=1 设置，见 vimtu_main.c。 */\n"
    "int vimtu_dom_classes_fix = 1;\n"
    "int vimtu_dom_d1_dbg = 0;\n"
    "\n"
    "static void vimtu_d1_dump(const char *tag, struct dom_element *ele,\n"
    "\t\tdom_string *name, dom_string *value)\n"
    "{\n"
    "\tchar buf[512];\n"
    "\tint k;\n"
    "\tunsigned int i;\n"
    "\n"
    "\tif (vimtu_dom_d1_dbg == 0)\n"
    "\t\treturn;\n"
    "\n"
    "\tk = snprintf(buf, sizeof(buf), \"[D1] %s attr=%s val=%s ncls=%u cls=\",\n"
    "\t\t\ttag,\n"
    "\t\t\t(name != NULL) ? dom_string_data(name) : \"?\",\n"
    "\t\t\t(value != NULL) ? dom_string_data(value) : \"?\",\n"
    "\t\t\t(ele != NULL) ? ele->n_classes : 0u);\n"
    "\tif (k < 0)\n"
    "\t\treturn;\n"
    "\tfor (i = 0; (ele != NULL) && i < ele->n_classes &&\n"
    "\t\t\tk < (int) sizeof(buf) - 32; i++) {\n"
    "\t\tint m = snprintf(buf + k, sizeof(buf) - (size_t) k, \"%s%s\",\n"
    "\t\t\t\t(i > 0) ? \",\" : \"\",\n"
    "\t\t\t\t(ele->classes[i] != NULL) ?\n"
    "\t\t\t\t\tlwc_string_data(ele->classes[i]) : \"?\");\n"
    "\t\tif (m < 0)\n"
    "\t\t\tbreak;\n"
    "\t\tk += m;\n"
    "\t}\n"
    "\tif (k < (int) sizeof(buf) - 1)\n"
    "\t\tbuf[k++] = '\\n';\n"
    "\t(void) write(1, buf, (size_t) k);\n"
    "}\n"
    "\n"
)

TOP_BEFORE = (
    "\treturn DOM_NO_MEM_ERR;\n"
    "}\n"
    "\n"
    "/* Attribute linked list releated functions */"
)

TOP_AFTER = (
    "\treturn DOM_NO_MEM_ERR;\n"
    "}\n"
    "\n"
    + BLOCK_A
    + "/* Attribute linked list releated functions */"
)

# --------------------------------------- hunk 3：替换分支里补一次类名缓存重建
SET_BEFORE = (
    "\t\terr = dom_attr_set_value(match->attr, value);\n"
    "\t\tif (err != DOM_NO_ERR)\n"
    "\t\t\treturn err;\n"
    "\n"
    "\t\tsuccess = true;\n"
)

SET_AFTER = (
    "\t\terr = dom_attr_set_value(match->attr, value);\n"
    "\t\tif (err != DOM_NO_ERR)\n"
    "\t\t\treturn err;\n"
    "\n"
    "\t\t/* vimtu-patch D1 (v0.14.2): 属性值已经换掉了，但 ele->classes 还是旧的。\n"
    "\t\t * libcss 的选择器就是读这份缓存（content/handlers/css/select.c:\n"
    "\t\t * node_classes / node_has_class -> dom_element_get_classes / _has_class），\n"
    "\t\t * 不在这里重建 => classList.add('ok1') 之后 .ok1 规则永不命中，页面永远灰。\n"
    "\t\t * _dom_element_create_classes 自己会先释放旧缓存（见它的第 100 行），\n"
    "\t\t * 所以重复调用是安全的。 */\n"
    "\t\tif (namespace == NULL && doc != NULL &&\n"
    "\t\t\t\tdom_string_isequal(name, doc->class_string)) {\n"
    "\t\t\tif (vimtu_dom_d1_dbg)\n"
    "\t\t\t\tvimtu_d1_dump(\"setattr-before\", element, name, value);\n"
    "\t\t\tif (vimtu_dom_classes_fix) {\n"
    "\t\t\t\tif (DOM_NO_ERR != _dom_element_create_classes(element,\n"
    "\t\t\t\t\t\tdom_string_data(value)))\n"
    "\t\t\t\t\treturn DOM_NO_MEM_ERR;\n"
    "\t\t\t\tif (vimtu_dom_d1_dbg)\n"
    "\t\t\t\t\tvimtu_d1_dump(\"setattr-after\", element, name, value);\n"
    "\t\t\t}\n"
    "\t\t}\n"
    "\n"
    "\t\tsuccess = true;\n"
)

HUNKS = (
    ("hunk1 include unistd.h", INC_BEFORE, INC_AFTER),
    ("hunk2 开关+dump", TOP_BEFORE, TOP_AFTER),
    ("hunk3 重建类名缓存", SET_BEFORE, SET_AFTER),
)


def read_text(path):
    with open(path, "rb") as f:
        raw = f.read()
    if raw.startswith(b"\xef\xbb\xbf"):
        raise SystemExit("FAIL %s 带 UTF-8 BOM，先去掉（不然字符串匹配会漂）" % path)
    return raw.decode("utf-8")


def write_text(path, text):
    with open(path, "wb") as f:
        f.write(text.encode("utf-8"))


def state(text):
    """返回 [(hunk 名, 'APPLIED'|'MISSING', 计数)]。"""
    out = []
    for name, before, after in HUNKS:
        if text.count(after) >= 1:
            out.append((name, "APPLIED", text.count(after)))
        elif text.count(before) >= 1:
            out.append((name, "MISSING", text.count(before)))
        else:
            out.append((name, "UNKNOWN", 0))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="只报状态，不改文件")
    ap.add_argument("--revert", action="store_true", help="撤回到上游原文")
    args = ap.parse_args()

    if not os.path.isfile(TARGET):
        print("缺 %s（先跑 py -3 tools/fetch_port_sources.py）" % TARGET)
        return 2

    text = read_text(TARGET)
    st = state(text)
    for name, s, n in st:
        print("  [%-13s] %-18s x%d" % (name, s, n))

    if args.check:
        return 0 if all(s == "APPLIED" for _n, s, _c in st) else 1

    if args.revert:
        for name, before, after in HUNKS:
            if text.count(after) >= 1:
                text = text.replace(after, before)
                print("  撤回 %s" % name)
        write_text(TARGET, text)
        bad = [n for n, s, _c in state(read_text(TARGET)) if s != "MISSING"]
        print("REVERT_%s" % ("OK" if not bad else "INCOMPLETE %s" % bad))
        return 0 if not bad else 1

    # 打补丁
    changed = 0
    for name, before, after in HUNKS:
        if text.count(after) >= 1:
            print("  SKIP %s（已打）" % name)
            continue
        cnt = text.count(before)
        if cnt != 1:
            print("FAIL %s：上游锚点命中 %d 次（应为 1）—— 源码版本不对，先把上游"
                  "（third_party/netsurf/libdom @ e4150b65e4e7）复原再打" % (name, cnt))
            return 1
        text = text.replace(before, after)
        print("  PATCH %s" % name)
        changed += 1

    if changed:
        write_text(TARGET, text)
    bad = [n for n, s, _c in state(read_text(TARGET)) if s != "APPLIED"]
    print("LIBDOM_D1_PATCH_%s（改 %d 处）" % ("OK" if not bad else "INCOMPLETE %s" % bad,
                                              changed))
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
