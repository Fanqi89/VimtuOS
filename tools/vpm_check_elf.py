#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_check_elf.py - ring3 产物的构建期硬断言（vpm / 商店 GUI 共用）

为什么单独成文件：断言必须能在构建脚本里"一条命令跑、失败就停"，而且**判据要写死在这儿**，
不许散落在 bash 的 heredoc 里（写进 heredoc 的断言改一次要动两个更易错的地方）。

判据（全部来自内核实现，不是自选）：
  1. ELF64 小端、ET_EXEC、machine=x86_64、无 PT_DYNAMIC/PT_INTERP（静态）；
  2. 每个 PT_LOAD 完整落在**大映像窗口**里：
     lo = USER64_MMAP_VA64     = 0x1_0009_0000（4GiB+576KiB，kernel/usermode64.h:68）
     hi = USER64_LOADER_BIG_TOP_VA64 = 4GiB + USER64_WINDOW_BYTES64(1008 MiB)（usermode64.h:56/87）
  3. 入口地址在某个 PT_LOAD 内；
  4. **没有任何 4 KiB 页同时 W 与 X**（内核按页取权限并集，kernel/elf64.cpp）；
  5. 整个文件 <= 1 MiB（本项目自选的安全余量）。
     ★ 不要被 user/store/build_store.sh:144 的 "96 KiB" 误导：那条断言是**旧装载器**时代的产物。
     现在的内核按段、按 16 KiB 分块从文件偏移直接读进已映射的映像页（kernel/elf64.cpp:79-84），
     .bss 里没有任何整文件缓冲，所以大小上限 = 文件系统上限 VFS64_MAX_FILE_BYTES = **8 MiB**
     （kernel/elf64.h:71-90；拒绝点在 kernel/elf64.cpp:1040）。这里取 1 MiB 是留 7 倍余量的工程选择。

用法： py -3 tools/vpm_check_elf.py build64/vpm/vpm.elf [更多产物...]
退出码：0 = 全过；1 = 有产物不合规；2 = 参数/读文件问题。
"""
import os
import struct
import sys

BIGLO = 0x100090000
BIGHI = 0x100000000 + 1008 * 1024 * 1024      # = USER64_LOADER_BIG_TOP_VA64
SIZE_CAP = 1024 * 1024                        # 1 MiB（见上：内核真实上限是 8 MiB）
PAGE = 4096


def check(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x7fELF" or d[4] != 2 or d[5] != 1:
        raise AssertionError("不是 ELF64 小端")
    etype, machine = struct.unpack_from("<HH", d, 16)
    if etype != 2:
        raise AssertionError("不是 ET_EXEC（本内核只跑静态 ET_EXEC）")
    if machine != 0x3E:
        raise AssertionError("machine 不是 x86_64（0x%x）" % machine)
    phoff = struct.unpack_from("<Q", d, 32)[0]
    phes = struct.unpack_from("<H", d, 54)[0]
    phn = struct.unpack_from("<H", d, 56)[0]
    segs = []
    for i in range(phn):
        o = phoff + i * phes
        ptype, pflags = struct.unpack_from("<II", d, o)
        va = struct.unpack_from("<Q", d, o + 16)[0]
        memsz = struct.unpack_from("<Q", d, o + 40)[0]
        if ptype in (2, 3):
            raise AssertionError("出现 PT_DYNAMIC/PT_INTERP（静态程序不许有）")
        if ptype != 1:
            continue
        if not (BIGLO <= va and va + memsz <= BIGHI):
            raise AssertionError("PT_LOAD 越出大映像窗口 va=%#x memsz=%#x（窗口 %#x..%#x）"
                                 % (va, memsz, BIGLO, BIGHI))
        segs.append((va, memsz, pflags))
    if not segs:
        raise AssertionError("没有 PT_LOAD 段")
    entry = struct.unpack_from("<Q", d, 24)[0]
    if not any(va <= entry < va + m for va, m, _ in segs):
        raise AssertionError("入口 %#x 不在任何 PT_LOAD 内" % entry)
    wpages, xpages = set(), set()
    for va, m, fl in segs:
        for pg in range(va // PAGE, (va + m - 1) // PAGE + 1):
            if fl & 2:
                wpages.add(pg)
            if fl & 1:
                xpages.add(pg)
    both = sorted(wpages & xpages)
    if both:
        raise AssertionError("有 %d 个页同时 W 与 X，第一个 page=%#x" % (len(both), both[0] * PAGE))
    if len(d) > SIZE_CAP:
        raise AssertionError("文件 %d B 超过内核读盘缓冲 %d B" % (len(d), SIZE_CAP))
    memsz = sum(s[1] for s in segs)
    print("    %-40s %7d B  PT_LOAD=%d memsz=%d B  窗口=大映像  余量=%d B"
          % (os.path.basename(path), len(d), len(segs), memsz, SIZE_CAP - len(d)))
    return len(d)


def main(argv):
    if len(argv) < 2:
        sys.stderr.write("usage: py -3 tools/vpm_check_elf.py <elf> [elf...]\n")
        return 2
    bad = 0
    for p in argv[1:]:
        if not os.path.isfile(p):
            sys.stderr.write("vpm_check_elf: 缺少 %s\n" % p)
            bad += 1
            continue
        try:
            check(p)
        except AssertionError as e:
            sys.stderr.write("vpm_check_elf: FAIL %s -> %s\n" % (p, e))
            bad += 1
    if bad:
        sys.stderr.write("vpm_check_elf: %d 个产物不合规\n" % bad)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
