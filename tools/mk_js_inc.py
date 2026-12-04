#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/mk_js_inc.py —— 把 dukky.c 需要的两个 JS 资源编成 C include。

上游 `content/handlers/javascript/duktape/Makefile` 是这么干的：

    $(TOOLROOT)/xxd -i $< $@.tmp
    sed -e 's/content_handlers_javascript_duktape_generics_js/generics_js/' $@.tmp > $@

也就是 `xxd -i` 的输出 + 把变量名前缀改成 `generics_js` / `polyfill_js`。
msys2 里 xxd 不一定有，而这一步是纯确定性转换 —— 自己写更省依赖，输出逐字节等价。

用法：
    py -3 tools/mk_js_inc.py <in.js> <out.inc> <basename>
例：
    py -3 tools/mk_js_inc.py .../generics.js build64/netsurf/gen/duktape/generics.js.inc generics_js

输出格式（与 xxd -i 一致）：
    unsigned char generics_js[] = {
      0x2f, 0x2a, ...
    };
    unsigned int generics_js_len = 3132;
"""
import io
import sys


def main(argv):
    if len(argv) != 4:
        print("usage: mk_js_inc.py <in.js> <out.inc> <basename>")
        return 2
    src, dst, base = argv[1], argv[2], argv[3]
    with io.open(src, "rb") as f:
        data = f.read()
    lines = ["unsigned char %s[] = {" % base]
    row = []
    for i, b in enumerate(data):
        row.append("0x%02x" % b)
        if len(row) == 12:
            lines.append("  " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("  " + ", ".join(row) + ",")
    lines.append("};")
    lines.append("unsigned int %s_len = %d;" % (base, len(data)))
    with io.open(dst, "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("[jsinc] %s -> %s bytes=%d sym=%s_len" % (src, dst, len(data), base))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
