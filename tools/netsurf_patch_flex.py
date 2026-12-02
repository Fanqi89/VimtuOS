#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/netsurf_patch_flex.py —— 把我们对 NetSurf `layout_flex.c` 的修复重新打上去。

为什么必须有它
--------------
`third_party/netsurf/` 是 `tools/fetch_port_sources.py` 从上游 tarball 拉下来的，
**并且被 `.gitignore:82` 忽略** —— 也就是说：重跑一次拉取脚本，我们对
`content/handlers/html/layout_flex.c` 的 6 处修复会**静默消失**（v0.12.22 的排版修复就是这么丢的）。

这个脚本把补丁存在**仓库里**（`tools/netsurf_patches/layout_flex.patch`），
在拉取之后 / 构建之前自动重放，并且**幂等**（已打过就跳过，不会重复打）。

补丁内容（12 个 hunk，全部按 CSS Flexbox 规范）
----------------------------------------------
1. `layout_flex_item` 的 `default: assert(0)` + `return false` → 按块布局降级。
   ★ 本构建**没有 NDEBUG**，这条断言是真 abort —— 任何含匿名行盒 / BOX_INLINE_* 子项的
   flex 容器都能把浏览器打崩。同时补 `BOX_INLINE_BLOCK` / `BOX_INLINE_FLEX` 两个 case。
2. `flex-basis` 显式给值时 `base_size` 不再被 `available_width` 截断（§9.2 step 3 / §9.7）。
3. `content_min_width` 不再强行抬高 `base_size`，改为落在"假设主尺寸"上（§4.5）。
4. `flex-direction:column` 写回 `target_main_size` 并重排（§9.7 末步）。
5. `line->cross_size<=0` 时按 §9.4 取子项外框 cross 最大值兜底（旧代码留 0 → 行重叠）。
6. `available_width` 夹到容器宽（排除 `AUTO` / `UNKNOWN_WIDTH`）。
另加 `[flex]` 诊断打点（INFO 级，需要 VIMTU_VERBOSE_LOG=1 才会落串口）。

用法
----
    py -3 tools/netsurf_patch_flex.py                # 打补丁（幂等；已打过就报 SKIP）
    py -3 tools/netsurf_patch_flex.py --check        # 只检查，不写盘
    py -3 tools/netsurf_patch_flex.py --revert       # 撤销（回到上游原样）
    py -3 tools/netsurf_patch_flex.py --file <path>  # 指定目标文件（默认 third_party 下那一个）

退出码：0 = 已打过 / 刚打完；1 = 打不上（会打印哪一行不匹配）；2 = 文件或补丁缺失。
"""
import argparse
import io
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT_PATCH = os.path.join(HERE, "netsurf_patches", "layout_flex.patch")
DEFAULT_TARGET = os.path.join(ROOT, "third_party", "netsurf", "content", "handlers", "html", "layout_flex.c")


def read_text(path):
    with io.open(path, "r", encoding="utf-8", newline="") as f:
        return f.read()


def split_lines(text):
    """保留行尾，便于原样写回。"""
    return text.splitlines(keepends=True)


def bare(line):
    return line.rstrip("\r\n")


def parse_patch(text):
    """返回 [{'pre': [...], 'post': [...]}, ...]。"""
    hunks = []
    cur = None
    for raw in text.splitlines():
        if raw.startswith("@@"):
            if cur is not None:
                hunks.append(cur)
            cur = {"pre": [], "post": []}
            continue
        if cur is None:
            continue                      # 跳过 ---/+++ 文件头
        if raw.startswith("---") or raw.startswith("+++"):
            continue
        if raw.startswith("-"):
            cur["pre"].append(raw[1:])
        elif raw.startswith("+"):
            cur["post"].append(raw[1:])
        else:
            body = raw[1:] if raw[:1] == " " else raw
            cur["pre"].append(body)
            cur["post"].append(body)
    if cur is not None:
        hunks.append(cur)
    return [h for h in hunks if h["pre"] or h["post"]]


def find_block(lines, block, start):
    """在 lines[start:] 里找与 block 完全相同的连续行，返回下标或 -1。"""
    if not block:
        return start
    n = len(block)
    limit = len(lines) - n
    for i in range(start, limit + 1):
        ok = True
        for k in range(n):
            if bare(lines[i + k]) != block[k]:
                ok = False
                break
        if ok:
            return i
    return -1


def apply_hunks(lines, hunks, reverse=False):
    """原地改 lines；返回 (ok, applied, skipped, detail)。"""
    search_from = 0
    applied = 0
    skipped = 0
    for idx, h in enumerate(hunks, 1):
        pre = h["post"] if reverse else h["pre"]
        post = h["pre"] if reverse else h["post"]
        pos = find_block(lines, pre, search_from)
        if pos < 0:
            # 已经打过了？(post 已在文件里 → 幂等跳过)
            if find_block(lines, post, 0) >= 0:
                skipped += 1
                continue
            detail = "hunk #%d 找不到锚点（%d 行）。首个期望行：%r" % (
                idx, len(pre), (pre[0] if pre else "<empty>"))
            return False, applied, skipped, detail
        lines[pos:pos + len(pre)] = [p + "\n" for p in post]
        search_from = pos + len(post)
        applied += 1
    return True, applied, skipped, ""


def main():
    ap = argparse.ArgumentParser(description="重放我们对 NetSurf layout_flex.c 的修复（幂等）")
    ap.add_argument("--patch", default=DEFAULT_PATCH)
    ap.add_argument("--file", default=DEFAULT_TARGET)
    ap.add_argument("--check", action="store_true", help="只检查，不写盘")
    ap.add_argument("--revert", action="store_true", help="撤销补丁（回到上游原样）")
    args = ap.parse_args()

    if not os.path.isfile(args.patch):
        sys.stderr.write("[flex-patch] ERROR 补丁缺失：%s\n" % args.patch)
        return 2
    if not os.path.isfile(args.file):
        sys.stderr.write("[flex-patch] ERROR 目标文件缺失：%s\n" % args.file
                         + "（先跑 tools/fetch_port_sources.py 或 tools/netsurf_core_build_win.sh）\n")
        return 2

    hunks = parse_patch(read_text(args.patch))
    text = read_text(args.file)
    nl = "\r\n" if "\r\n" in text else "\n"
    lines = split_lines(text)
    had_crlf = nl == "\r\n"

    ok, applied, skipped, detail = apply_hunks(lines, hunks, reverse=args.revert)
    if not ok:
        sys.stderr.write("[flex-patch] FAIL %s\n" % detail)
        sys.stderr.write("[flex-patch] 目标文件的版本可能变了（上游升级？）。"
                         "请重新生成补丁：见 docs/flex_surgery_v01222.md。\n")
        return 1

    out = "".join(l if l.endswith(("\n", "\r")) else l + "\n" for l in lines)
    if had_crlf:
        out = out.replace("\r\n", "\n").replace("\n", "\r\n")

    if args.check:
        print("[flex-patch] CHECK hunks=%d 待打=%d 已打过=%d" % (len(hunks), applied, skipped))
        return 0

    if applied == 0 and skipped == len(hunks):
        print("[flex-patch] SKIP 补丁已全部就位（hunks=%d），不写盘" % len(hunks))
        return 0

    with io.open(args.file, "w", encoding="utf-8", newline="") as f:
        f.write(out)
    verb = "REVERT" if args.revert else "APPLY"
    print("[flex-patch] %s hunks=%d 本次改动=%d 已存在=%d -> %s"
          % (verb, len(hunks), applied, skipped, args.file))
    return 0


if __name__ == "__main__":
    sys.exit(main())
