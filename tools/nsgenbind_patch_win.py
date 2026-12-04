#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/nsgenbind_patch_win.py —— 把 nsgenbind 在 Windows 上的"静默不出产物"修好。

为什么必须有它
--------------
`third_party/nsgenbind/` 与 `third_party/netsurf/` 一样由
`tools/fetch_port_sources.py` 从上游 tarball 拉下来、**被 .gitignore 忽略** ——
重跑一次拉取，这里的修复会**静默消失**。所以补丁必须存在仓库里、幂等重放。

真因（不是猜，是插桩定到的）
--------------------------
`src/utils.c` 的 `genb_fpath_tmp()`：

    fpathl = strlen(options->outdirname) + strlen(fname) + 3;
    snprintf(fpath, fpathl, "%s/%s.%d", options->outdirname, fname, getpid());

printf 实需字节数 = strlen(dir) + 1('/') + strlen(fname) + 1('.') + 数字个数 + 1('\0')，
即至少 strlen(dir) + strlen(fname) + 4 + 数字个数。分配只给了 `+ 3`，
于是 snprintf **截断**：`<dir>/binding.c.` —— 小数点后的 pid 一位都不剩（恰好只留那个 '.'）。

Windows 会**剥掉路径尾部的点**（`open("x.c.")` 实际创建 `x.c`），实测确认。
所以临时文件与目标文件塌成同一个名字，`genb_fclose_tmp()` 里
"内容相同就删掉临时文件" 这一支 `remove(tpath)` **把刚生成的产物自己删了**，
函数仍返回成功 → nsgenbind **退出码 0、一个产物都不留**（只有 -D 的调试 dump 在，
因为那条路径用的是 `genb_fopen()` 而不是 `genb_fopen_tmp()`）。

反证：不补丁时连续三次运行 → outdir 里只有 12 个调试文件、`binding.c` / `Makefile` 一个都没有；
补丁后同一命令 → 260+ 个 `.c` + `binding.h` / `private.h` / `prototype.h` / `Makefile`。

补丁内容（1 处）
----------------
缓冲区改成够放下 pid（+32），并把 pid 显式转 long 走 `%ld`，避免 64 位 pid_t 文案不一致。

用法
----
    py -3 tools/nsgenbind_patch_win.py                # 打补丁（幂等；已打过报 SKIP）
    py -3 tools/nsgenbind_patch_win.py --check        # 只检查
    py -3 tools/nsgenbind_patch_win.py --revert       # 回到上游原样
    py -3 tools/nsgenbind_patch_win.py --file <path>  # 指定目标（默认 third_party/nsgenbind/src/utils.c）

退出码：0 = 已打过/刚打完；1 = 打不上（打印哪一段不匹配）；2 = 文件缺失。
"""
import argparse
import io
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEFAULT_TARGET = os.path.join(ROOT, "third_party", "nsgenbind", "src", "utils.c")

# 上游原样（逐字节；注意是 8 空格缩进）
BEFORE = (
    "        fpathl = strlen(options->outdirname) + strlen(fname) + 3;\n"
    "        fpath = malloc(fpathl);\n"
    "        snprintf(fpath, fpathl, \"%s/%s.%d\", options->outdirname, fname, getpid());\n"
)

AFTER = (
    "        /* vimtu-patch: 原分配 strlen(dir)+strlen(fname)+3 装不下 \"/<fname>.<pid>\"，\n"
    "         * snprintf 截断成 \"<dir>/<fname>.\"；Windows 剥掉尾部点后临时名与目标名重合，\n"
    "         * genb_fclose_tmp() 的\"内容相同就删临时文件\"会把产物自己删掉（退出码仍 0）。*/\n"
    "        fpathl = strlen(options->outdirname) + strlen(fname) + 32;\n"
    "        fpath = malloc(fpathl);\n"
    "        snprintf(fpath, fpathl, \"%s/%s.%ld\", options->outdirname, fname, (long)getpid());\n"
)


def read_text(path):
    with io.open(path, "r", encoding="utf-8", newline="") as f:
        return f.read()


def write_text(path, text):
    with io.open(path, "w", encoding="utf-8", newline="") as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--file", default=DEFAULT_TARGET)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--revert", action="store_true")
    args = ap.parse_args()

    if not os.path.isfile(args.file):
        print("ERROR 找不到 %s（先跑 py -3 tools/fetch_port_sources.py）" % args.file)
        return 2

    text = read_text(args.file)
    has_before = BEFORE in text
    has_after = AFTER in text

    if args.revert:
        if not has_after:
            print("SKIP  已是上游原样")
            return 0
        text = text.replace(AFTER, BEFORE)
        if args.check:
            print("WOULD-REVERT %s" % args.file)
            return 0
        write_text(args.file, text)
        print("REVERTED %s" % args.file)
        return 0

    if has_after:
        print("SKIP  nsgenbind 临时文件名截断补丁已在（%s）" % args.file)
        return 0

    if not has_before:
        print("FAIL  src/utils.c 的 genb_fpath_tmp() 与预期不符（上游改版？）")
        print("      期望逐字包含：%r" % BEFORE)
        return 1

    text = text.replace(BEFORE, AFTER, 1)
    if args.check:
        print("WOULD-PATCH %s" % args.file)
        return 0
    write_text(args.file, text)

    # 打完立即自检：只出现一次、且 AFTER 在盘上
    back = read_text(args.file)
    if AFTER not in back or BEFORE in back:
        print("FAIL  写盘后自检不通过（%s）" % args.file)
        return 1
    print("PATCHED %s（+32 字节缓冲，pid 走 %%ld）" % args.file)
    return 0


if __name__ == "__main__":
    sys.exit(main())
