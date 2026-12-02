# -*- coding: utf-8 -*-
"""tools/browser_res_css.py —— 把 NetSurf 的内建样式表编成 C 字符串数组。

为什么需要它：NetSurf 的核心每载入一页都会通过 `guit->fetch->get_resource_data()`
读 `resource:default.css` / `quirks.css` / `internal.css` / `user.css` 四张内建样式表。
前端如果交回空占位（v0.12.21 之前就是这样），UA 基础样式全丢 —— `div` 退回 inline、
`width/height` 对 inline 盒无效、整页文字挤成一列（bing 实测 extents h=32689）。
上游把这些文件用 xxd 编进二进制；本仓库没有那套工具链，所以用这个脚本生成等价的
`user/browser/vimtu_res_css.h`。

用法（由 tools/browser_build_win.sh 调用）：
    py -3 tools/browser_res_css.py --ns <third_party/netsurf> --out user/browser/vimtu_res_css.h
"""
import argparse
import os
import sys

# resource: 路径 -> (仓库内相对 netsurf 根的文件, C 符号后缀)
TABLE = [
    ("default.css", "resources/default.css", "DEFAULT_CSS"),
    ("quirks.css", "resources/quirks.css", "QUIRKS_CSS"),
    ("internal.css", "resources/internal.css", "INTERNAL_CSS"),
]
# 上游没有 user.css（用户自定义样式表），resource 列表里有它 → 交空的合法 CSS。
EMPTY = ("user.css", "USER_CSS")


def c_literal(data):
    """把字节串变成若干行 C 字符串字面量（每行 ≤ 120 字符，便于阅读 diff）。"""
    out = []
    line = []
    for b in data:
        ch = chr(b)
        if ch == "\\":
            line.append("\\\\")
        elif ch == '"':
            line.append('\\"')
        elif ch == "\n":
            line.append("\\n")
        elif ch == "\t":
            line.append("\\t")
        elif ch == "\r":
            line.append("\\r")
        elif 32 <= b < 127:
            line.append(ch)
        else:
            line.append("\\%03o" % b)
        if sum(len(x) for x in line) >= 100:
            out.append("".join(line))
            line = []
    if line:
        out.append("".join(line))
    return "\n".join('    "%s"' % s for s in out) if out else '    ""'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ns", required=True, help="NetSurf 源码根（third_party/netsurf）")
    ap.add_argument("--out", required=True, help="输出头文件路径")
    args = ap.parse_args()

    lines = [
        "/* 自动生成 —— 不要手改。生成器：tools/browser_res_css.py",
        " *",
        " * 内容 = NetSurf 的内建样式表（UA 基础样式）。没有它们，div/p/h1 全是 inline，",
        " * width/height 对 inline 盒无效，整页会挤成一列（v0.12.21 及之前就是这个状态）。",
        " */",
        "#ifndef VIMTU_RES_CSS_H",
        "#define VIMTU_RES_CSS_H",
        "",
    ]
    missing = []
    for name, rel, sym in TABLE:
        path = os.path.join(args.ns, rel.replace("/", os.sep))
        if not os.path.isfile(path):
            missing.append(path)
            continue
        data = open(path, "rb").read()
        lines.append("/* %s —— %d B（%s） */" % (name, len(data), rel))
        lines.append("static const char VIMTU_RES_%s[] =" % sym)
        lines.append(c_literal(data) + ";")
        lines.append("")
        print("[res_css] %-12s %7d B  <- %s" % (name, len(data), rel))

    if missing:
        sys.stderr.write("[res_css] ERROR 缺文件：%s\n" % ", ".join(missing))
        return 2

    name, sym = EMPTY
    lines.append("/* %s —— 上游无此文件，交空的合法 CSS（不是失败） */" % name)
    lines.append("static const char VIMTU_RES_%s[] = \"\";" % sym)
    lines.append("")
    lines.append("#endif /* VIMTU_RES_CSS_H */")
    lines.append("")

    out = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print("[res_css] wrote %s (%d bytes)" % (out, os.path.getsize(out)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
