# -*- coding: utf-8 -*-
"""tools/gen_vol_alias.py —— 由唯一真源 tools/vol_alias.py 生成内核别名表（v0.13.1 B2）

用法：
    py -3 tools/gen_vol_alias.py            # 生成/覆盖 kernel/vol_alias_gen.h
    py -3 tools/gen_vol_alias.py --check    # 只校验头文件是否与真源一致，不一致 exit 1（不写盘）

为什么要有这个生成器：
  这套路径兼容映射原来**手抄两份**（内核 kernel/vfs64.cpp 的 kPathAlias[] 与宿主
  tools/tcc_pack_win.py 的 VOL_ALIAS），已经脱节过（宿主有 /Wallpapers/ /Avatars/，内核没有）。
  现在内核侧由本脚本从真源生成、宿主侧直接 `from vol_alias import ALIAS`，两边都不再可能漂移。

纪律：
  * 生成前先跑 vol_alias.verify()，**不通过就抛异常、绝不写盘**（宁可不构建，也别生成错的表）；
  * 换行固定 LF（io.open(..., newline="\\n")），与仓库其它生成物一致；
  * 生成物 kernel/vol_alias_gen.h **必须被 git 跟踪**（新克隆的仓库不跑生成器也要能编译）。
"""

import io
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import vol_alias  # noqa: E402  （真源；本脚本只读它，绝不改它）

HEADER_PATH = os.path.join(_ROOT, "kernel", "vol_alias_gen.h")

_HEAD = [
    "// ★ 自动生成，请勿手改 —— 真源是 tools/vol_alias.py",
    "//   生成：py -3 tools/gen_vol_alias.py",
    "//   为什么要有这层：这套映射原来手抄两份（内核 kPathAlias + 宿主 VOL_ALIAS），",
    "//   已经脱节过（宿主有 /Wallpapers/ /Avatars/，内核没有）。现在两边都由真源生成/导入。",
]

_TAIL = "#define K_ALIAS_N ((uint32_t)(sizeof(kPathAlias) / sizeof(kPathAlias[0])))"


def _head_line():
    return "// ALIAS n=%d" % len(vol_alias.ALIAS)


def render():
    """把真源渲染成头文件全文（纯函数：同样的真源永远得到同样的字节）。"""
    n = vol_alias.verify()          # ★ 先自检；不通过直接抛 AssertionError，绝不写盘
    assert n == len(vol_alias.ALIAS), "verify() 返回的项数与 ALIAS 不一致"
    out = list(_HEAD)
    out.append(_head_line())
    out.append("static const struct { const char* from; const char* to; } kPathAlias[] = {")
    for frm, to in vol_alias.ALIAS:
        out.append('    { "%s", "%s" },' % (frm, to))
    out.append("};")
    out.append(_TAIL)
    return "\n".join(out) + "\n"


def _read(path):
    with io.open(path, "r", encoding="utf-8", newline="") as f:
        return f.read()


def _write(path, text):
    d = os.path.dirname(path)
    if d and not os.path.isdir(d):
        os.makedirs(d)
    with io.open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def _entries(text):
    """从头文件里抠出 { "from", "to" } 项（注释不在花括号里，不会误抓）。"""
    import re
    return [(m.group(1), m.group(2)) for m in
            re.finditer(r'\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\}', text)]


def report_diff(expected_text, actual_text):
    """打印**具体**差异（多一项/少一项/顺序不同/内容不同），而不是只说"不一致"。"""
    import difflib
    n_exp = len(vol_alias.ALIAS)
    exp = list(vol_alias.ALIAS)
    act = _entries(actual_text)
    print("[gen_vol_alias] 头文件与真源不一致（真源 %d 项，头文件 %d 项）" % (n_exp, len(act)))

    sm = difflib.SequenceMatcher(a=exp, b=act, autojunk=False)
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        if tag == "delete":
            for k in range(i1, i2):
                print("  少一项：真源[%d] = %r -> %r" % (k, exp[k][0], exp[k][1]))
        elif tag == "insert":
            for k in range(j1, j2):
                print("  多一项：头文件[%d] = %r -> %r（真源里没有）" % (k, act[k][0], act[k][1]))
        else:  # replace
            for k in range(i1, i2):
                j = j1 + (k - i1)
                if j < j2:
                    e, a = exp[k], act[j]
                    if e[0] != a[0]:
                        print("  顺序/内容不同：真源[%d] = %r -> %r，头文件[%d] = %r -> %r"
                              % (k, e[0], e[1], j, a[0], a[1]))
                    else:
                        print("  内容不同：%r 的落点，真源 = %r，头文件 = %r"
                              % (e[0], e[1], a[1]))
                else:
                    print("  少一项：真源[%d] = %r -> %r" % (k, exp[k][0], exp[k][1]))
            for k in range(j1 + max(0, i2 - i1), j2):
                print("  多一项：头文件[%d] = %r -> %r（真源里没有）" % (k, act[k][0], act[k][1]))

    if act == exp:
        # 表体一致，差异只在文件头批注（例如 // ALIAS n=xx 被手改）
        print("  表体 %d 项完全一致，差异在文件头批注/格式（应为 %r）" % (n_exp, _head_line()))

    dl_exp = expected_text.splitlines()
    dl_act = actual_text.splitlines()
    print("--- 统一差异（真源应生成 vs 磁盘上的头文件）---")
    for line in difflib.unified_diff(dl_act, dl_exp, fromfile="kernel/vol_alias_gen.h",
                                     tofile="(gen_vol_alias 应生成)", lineterm="", n=2):
        print(line)


def check():
    text = render()                 # 顺带跑 verify()：真源坏了这里就抛
    if not os.path.isfile(HEADER_PATH):
        print("[gen_vol_alias] 缺少 %s（跑 py -3 tools/gen_vol_alias.py 生成）"
              % os.path.relpath(HEADER_PATH, _ROOT))
        return 1
    actual = _read(HEADER_PATH)
    if actual == text:
        print("[gen_vol_alias] ok：%s 与真源一致（n=%d）"
              % (os.path.relpath(HEADER_PATH, _ROOT).replace(os.sep, "/"),
                 len(vol_alias.ALIAS)))
        return 0
    report_diff(text, actual)
    return 1


def main(argv):
    if "--check" in argv[1:]:
        return check()
    text = render()
    _write(HEADER_PATH, text)
    print("[gen_vol_alias] 已生成 %s：n=%d（精确 %d + 前缀 %d）"
          % (os.path.relpath(HEADER_PATH, _ROOT).replace(os.sep, "/"),
             len(vol_alias.ALIAS), len(vol_alias._EXACT), len(vol_alias._PREFIX)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
