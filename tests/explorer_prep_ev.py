#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/explorer_prep_ev.py - 「explorer 前置接口批」验收（ABI 55 op=3 info · ABI 56 dir_page · 路径 UTF-8/空格）

被验对象（内核既有事实；本脚本**不改内核、不搬应用**）：
  1) ABI 55 op=3 info(sel, out_va) —— 盘符表一条的 48 B 定长数值记录（同号加 op、不扩表）；
     sel = 表下标 0..23 或盘符字母（'A'..'Z'/'a'..'z'，按 64 位比、不截断高 32 位）。
     打点 [VOL64] info idx=<i> sel=<下标|字母> letter=<L|-> fskind=<n> skip=<n> total_kb=<n> free_kb=<n>
  2) ABI 56 dir_page(path, out, cap, cursor) —— dir64 续读通道（按游标转发既有 fs64_list64；
     不扩任何表；ABI 50/51/52 一行不动，旧 64 条封顶语义照旧）。
     打点 [DIR64P] page path=<p> rc=<bytes|-> total=<n> got=<n> cursor=<in>-><out>
  3) fd64_norm_path64 接受 UTF-8 / 空格（与 vfs64 名字尺子同口径；与 FD64_PATH_MAX 无关）。
  单变量反向对照开关 = kernel/fd64.h 的 `#define EXPLORER_PREP64_CHANNEL 1`（0 = 只撤本批这三个面；
  VOL64_CHANNEL / RVIRT64_CHANNEL 不受影响 -> op=0/1/2 与 ABI 50/51/52 照旧）。

探针（不在出厂镜像里，由本脚本注入**临时盘副本**）：
  user/apps/expprobe.c -> build64/expprobe（build64.sh 只产产物，不进系统卷、不进内核）。
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/expprobe", data, mode=0o755)
  （经 vol_alias 落到卷内 /usr/bin/expprobe）。启动：桌面终端 `run /bin/expprobe`；
  收尾见证 = [TERM] run redir path=/bin/expprobe。

夹具（两块临时盘副本）：
  disk0 = build64/sysdisk.img 的临时副本 + 注入 expprobe
          （mbr：part1=ESP(0xEF) lba=65 sectors=32519；part2=VimtuFS2 lba=32584 -> C:）
  disk1 = 宿主侧造的 MBR + 48MB FAT32（PART_LBA=2048 / PART_SECTORS=98304 / SPC=1），
          根目录有 LFN 目录 `NEW FOLDER`（short NEWFOL~1   ，attr 0x10）内含 `IN.TXT`（b"fat-space\\n"）。
  boot 断言（两模式）：[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2 / [DRV64] letter=D: disk=1 part=1 fs=FAT32。

宿主侧独立真值（不经内核）：
  * tools/tcc_pack_win.py 的解析器（TP._entries）数 disk0 的 /usr/bin（探针 /bin 的真值）与
    /usr/lib/tcc/include（探针 /tcc/include 的真值）—— 按实际数出来，不写死 103/95。
  * tools/vpm_pack_win.py 的 vol_read 读 /Recycle/ep_mark.txt == b"expprobe-56\\n"。
  * /tmp/ep新建/f.txt 用本文件里的 host_read_vol_utf8（同 inode 布局/块链，只把名字解码换成 UTF-8）：
    tools/tcc_pack_win.py:344-359 的 _rec_name 只解 ASCII（非 ASCII 名字一律当残渣跳过），所以
    vol_read 对 UTF-8 目录段 `ep新建` 必然返回 None（即使文件真在盘上）。

★ 与任务书字面不符、按内核源码/探针实际行为落判据的三处（交付报告里已点名）：
  a) op=3 的 "badsel" 传 sel=99：99 是 ASCII 小写 'c'（合法盘符字母）-> kernel/syscall64.cpp:3892-3906
     转大写 'C' 命中 idx=1 并返回 0（不是 -22 EINVAL）。判据照实：内核 [VOL64] info idx=1 sel=C ...
     在探针 EP56 info badsel rc=0 之前（同时这也是"sel 收小写字母"的正面证据）。
  b) 反向对照里 FAT 空格路径：旧 fd64_norm_path64（kernel/fd64.cpp:387-414）把空格当"这一段到此为止"
     -> "/NEW FOLDER" 变成 "/NEW"（不是 -22；-22 只给 <0x21 / >0x7E 的字节）-> ENOENT(-2)。
     判据照实：EP56 fat space diropen rc=-2 items=-1 first=-。
  c) ABI 56 的前置校验失败（空路径 / cap / 游标 / 指针 / 不存在 / 非目录）在 kernel/syscall64.cpp:3627-3656
     直接 return（dirpage_log64 只在循环中途失败 / EOF / 成功时打）-> 这些错误**没有** `[DIR64P] page ... rc=-`
     行，只有 [SYSCALL] deny nr=56 arg=<hex>；判据照实 grep deny + 探针 rc。

用法：py -3 tests/explorer_prep_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/expprobe 这种"跑不了"）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）

复用（不另造一套；照 tests/vol_switch_ev.py 逐行抄进来，保持本文件自足可读）：
  tests/qemuhelp.py : login_desktop / Monitor / read_log
  tests/fs_tree_test.py : qemu_args（支持盘列表）/ free_port / kill
  tests/proc64_test.py : find_qemu / q
  tests/explorer64_test.py : park_cursor / move_px / single_click_at / double_click
  tests/dragdrop64_test.py : Mon / wait_re
  tests/monitor_ev.py : settle_quiet / shoot / dark_pixels（max(r,g,b) < 200 逐点口径）
  tests/fatread64_test.py : Fat32Builder（宿主侧造第二块盘）
  tools/tcc_pack_win.py : VolumeEdit（注入探针）/ _entries（宿主侧数条数）
  tools/vpm_pack_win.py : vol_read（宿主侧独立回读）
"""
import argparse
import importlib.util
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import qemuhelp as qh              # noqa: E402  登录手势 / read_log
import proc64_test as p64          # noqa: E402  find_qemu / q
import explorer64_test as ex       # noqa: E402  鼠标注入（累加器模型）
import dragdrop64_test as dd       # noqa: E402  Mon（telnet 有界重连）/ wait_re
import monitor_ev as mev           # noqa: E402  settle_quiet / shoot / dark_pixels
import fs_tree_test as fst         # noqa: E402  qemu_args / free_port / kill
import fatread64_test as fat       # noqa: E402  Fat32Builder（宿主侧造 FAT32 第二块盘）

SECTOR = 512
PART_MAIN_LBA = 32584               # 系统卷主分区起点（tools/make_shellvol.py 的 PART_MAIN_LBA）
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
EXPPROBE = os.path.join(ROOT, "build64", "expprobe")
PROBE_GUEST_PATH = "/bin/expprobe"  # 卷内落点经 vol_alias -> /usr/bin/expprobe（mode 0755）

MARK_PATH = "/Recycle/ep_mark.txt"
MARK_TEXT = b"expprobe-56\n"
CJK_DIR = "/tmp/ep新建"
CJK_FILE = "/tmp/ep新建/f.txt"
CJK_TEXT = b"cjk-ok\n"

# 宿主侧真值要数的两个卷内真实目录（探针看到的是别名 /bin 与 /tcc/include）
RUN_BIN_PARTS = ["usr", "bin"]
RUN_INC_PARTS = ["usr", "lib", "tcc", "include"]

FORBIDDEN = ("PANIC", "TRIPLE FAULT")

# ABI 55 op=3 的 48 B 记录（探针按字段逐个打印；见 user/apps/expprobe.c:147-152）
RX_INFO_REC = re.compile(
    r"EP56 info idx=(\d+) rc=0 letter=(.) fskind=(\d+) skip=(\d+) flags=([0-9A-F]{2}) "
    r"disk=(\d+) part=(\d+) start=(\d+) sectors=(\d+) total_kb=(\d+) free_kb=(\d+) "
    r"slot=(\d+) fatvol=(\d+) vol=(-?\d+)")

# ---- on 模式的**串口顺序**表：(名字, 正则, 谓词|None) -----------------------------------
# 顺序 = 内核行在前、探针 printf 在后：内核在 syscall 里先打点（dbg64 同步写串口），
# 探针的 printf 是 syscall 返回之后才 write(1) 落盘的。
ON_SEQ = [
    ("内核 [VOL64] current letter=C code=67（op=0 没被本批开关动过）",
     r"\[VOL64\] current letter=C code=67\b", None),
    ("探针 EP56 cur rc=67 letter=C",
     r"EP56 cur rc=67 letter=C\b", None),
    ("内核 [VOL64] info idx=0 sel=0 letter=- skip=1（盘符表第 0 条 = disk0 part1 的 ESP）",
     r"\[VOL64\] info idx=0 sel=0 letter=- fskind=\d+ skip=1 total_kb=\d+ free_kb=\d+\b", None),
    ("探针 EP56 info idx=0 rc=0（记录：disk=0 part=1 start=65 sectors=32519 slot=255 fatvol=255 vol=-1）",
     r"EP56 info idx=0 rc=0 letter=- fskind=\d+ skip=1 flags=[0-9A-F]{2} disk=0 part=1 start=65 sectors=32519 "
     r"total_kb=\d+ free_kb=\d+ slot=255 fatvol=255 vol=-1\b", None),
    ("内核 [VOL64] info idx=1 sel=1 letter=C fskind=1（系统卷）",
     r"\[VOL64\] info idx=1 sel=1 letter=C fskind=1 skip=0 total_kb=\d+ free_kb=\d+\b", None),
    ("探针 EP56 info idx=1 rc=0 letter=C（记录：disk=0 part=2 start=32584 slot=0 fatvol=255 vol=0）",
     r"EP56 info idx=1 rc=0 letter=C fskind=1 skip=0 flags=[0-9A-F]{2} disk=0 part=2 start=32584 sectors=\d+ "
     r"total_kb=\d+ free_kb=\d+ slot=0 fatvol=255 vol=0\b", None),
    ("内核 [VOL64] info idx=2 sel=2 letter=D fskind=2（第二块盘 = FAT32）",
     r"\[VOL64\] info idx=2 sel=2 letter=D fskind=2 skip=0 total_kb=\d+ free_kb=\d+\b", None),
    ("探针 EP56 info idx=2 rc=0 letter=D（记录：disk=1 part=1 start=2048 sectors=98304 slot=255 fatvol=0 vol=4）",
     r"EP56 info idx=2 rc=0 letter=D fskind=2 skip=0 flags=[0-9A-F]{2} disk=1 part=1 start=2048 sectors=98304 "
     r"total_kb=\d+ free_kb=\d+ slot=255 fatvol=0 vol=4\b", None),
    ("盘符表遍历到 idx=3 越界：内核 [SYSCALL] deny nr=55 arg=0000000000000003（arg = 表下标）",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000003\b", None),
    ("探针 EP56 info idx=3 rc=-2（-ENOENT：表下标越界，循环到此为止）",
     r"EP56 info idx=3 rc=-2\b", None),
    ("探针 EP56 info n=3（present 条数 = 盘符表 3 条：ESP + C: + D:）",
     r"EP56 info n=3\b", None),
    ("按字母选 C：内核 [VOL64] info idx=1 sel=C letter=C fskind=1（sel 解析回表下标 1）",
     r"\[VOL64\] info idx=1 sel=C letter=C fskind=1 skip=0 total_kb=\d+ free_kb=\d+\b", None),
    ("探针 EP56 infol sel=C rc=0 letter=C fskind=1",
     r"EP56 infol sel=C rc=0 letter=C fskind=1 skip=0 flags=[0-9A-F]{2} total_kb=\d+ free_kb=\d+\b", None),
    ("按字母选 D：内核 [VOL64] info idx=2 sel=D letter=D fskind=2（sel 解析回表下标 2）",
     r"\[VOL64\] info idx=2 sel=D letter=D fskind=2 skip=0 total_kb=\d+ free_kb=\d+\b", None),
    ("探针 EP56 infol sel=D rc=0 letter=D fskind=2",
     r"EP56 infol sel=D rc=0 letter=D fskind=2 skip=0 flags=[0-9A-F]{2} total_kb=\d+ free_kb=\d+\b", None),
]

# ---- off 模式的**串口顺序**表（EXPLORER_PREP64_CHANNEL 0：op=3 / 56 撤掉 -> deny + -38 ENOSYS）----
OFF_SEQ = [
    ("内核 [VOL64] current letter=C code=67（op=0 没被本批开关动过）",
     r"\[VOL64\] current letter=C code=67\b", None),
    ("探针 EP56 cur rc=67 letter=C",
     r"EP56 cur rc=67 letter=C\b", None),
    ("op=3 被拒：内核 [SYSCALL] deny nr=55 arg=0000000000000003（arg = op）",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000003\b", None),
    ("探针 EP56 info idx=0 rc=-38（-ENOSYS：op=3 撤掉，循环到第 0 条就停）",
     r"EP56 info idx=0 rc=-38\b", None),
    ("探针 EP56 info n=0（一条都取不到）",
     r"EP56 info n=0\b", None),
    ("探针 EP56 info span rc=-38 tail=1（48 B 定长：越界字节哨兵原样；通道撤掉 -> -38）",
     r"EP56 info span rc=-38 tail=1\b", None),
    ("探针 EP56 infol sel=C rc=-38（按字母也一样）",
     r"EP56 infol sel=C rc=-38 letter=- fskind=0 skip=0 flags=00 total_kb=0 free_kb=0\b", None),
    ("探针 EP56 infol sel=D rc=-38",
     r"EP56 infol sel=D rc=-38 letter=- fskind=0 skip=0 flags=00 total_kb=0 free_kb=0\b", None),
    ("ABI 56 被拒：探针 EP56 page path=/bin call=0 rc=-38",
     r"EP56 page path=/bin call=0 rc=-38\b", None),
    ("探针 EP56 page /bin 之后 EOF 哨兵：EP56 eof path=/bin rc=-38 untouched=1（被拒 -> 缓冲一字节不写）",
     r"EP56 eof path=/bin rc=-38 untouched=1\b", None),
    ("探针 EP56 dir path=/bin items=0 calls=0 total=0 parsed=0（记录区一条都没解析出来）",
     r"EP56 dir path=/bin items=0 calls=0 total=0 parsed=0\b", None),
    ("探针 EP56 page path=/tcc/include call=0 rc=-38",
     r"EP56 page path=/tcc/include call=0 rc=-38\b", None),
    ("探针 EP56 eof path=/tcc/include rc=-38 untouched=1",
     r"EP56 eof path=/tcc/include rc=-38 untouched=1\b", None),
    ("探针 EP56 dir path=/tcc/include items=0 calls=0 total=0 parsed=0",
     r"EP56 dir path=/tcc/include items=0 calls=0 total=0 parsed=0\b", None),
    ("旧 ABI 50/51/52 照旧（64 条封顶）：探针 EP56 old64 path=/bin items=64",
     r"EP56 old64 path=/bin items=64\b", None),
    ("旧 ABI 50/51/52 照旧：探针 EP56 old64 path=/tcc/include items=64",
     r"EP56 old64 path=/tcc/include items=64\b", None),
    ("切到 D:：drive64 既有打点 [DRV64] activate letter=D: … ok",
     r"\[DRV64\] activate letter=D: .*\bok\b", None),
    ("内核 [VOL64] switch letter=D rc=0（op=1 没被撤）",
     r"\[VOL64\] switch letter=D rc=0\b", None),
    ("探针 EP56 switch D rc=0",
     r"EP56 switch D rc=0\b", None),
    ("切回 C:：drive64 既有打点 [DRV64] activate letter=C: … ok",
     r"\[DRV64\] activate letter=C: .*\bok\b", None),
    ("内核 [VOL64] switch letter=C rc=0",
     r"\[VOL64\] switch letter=C rc=0\b", None),
    ("探针 EP56 switch C rc=0",
     r"EP56 switch C rc=0\b", None),
    ("探针写标记文件：EP56 marker rc=<fd>=0..> bytes=12",
     r"EP56 marker rc=(\d+) bytes=(\d+)",
     lambda m: int(m.group(1)) >= 0 and int(m.group(2)) == 12),
    ("探针收尾 EP56 done=0",
     r"EP56 done=0\b", None),
]


# ================================================================ 夹具：探针注入 / 宿主机回读
def load_mod(name, fname):
    spec = importlib.util.spec_from_file_location(name, os.path.join(ROOT, "tools", fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def inject_probe(disk_path):
    """把 build64/expprobe 注入**临时盘副本**的主分区卷内 /bin/expprobe（mode 0755）。

    与 tests/vol_switch_ev.py:239-278 的 inject_probe 同一条路：tools/tcc_pack_win.py 的 VolumeEdit，
    只改主分区那一段字节（PART_MAIN_LBA=32584，SECTOR=512）。
    卷内落点经 tools/vol_alias.py 映射：/bin/expprobe -> /usr/bin/expprobe（内核 kPathAlias 认）。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        TP = load_mod("tccpack_exp", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[ep56] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(EXPPROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[ep56] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[ep56] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/expprobe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[ep56] 注入失败：%s" % e)
        return False


def make_fat32_disk(path):
    """宿主侧造第二块盘（**D:**）：MBR + 48MB 真 FAT32，根目录有带空格的 LFN 子目录 `NEW FOLDER`。

    照 tests/vol_switch_ev.py:281-311 的 make_fat32_disk（fat.Fat32Builder）+ tests/fatread64_test.py:247-291
    的 make_lfn_disk 造目录项：
      * 根目录：只有一项 `NEW FOLDER`（LFN；short NEWFOL~1   ，attr 0x10，指向子目录簇）
      * 子目录：`.` / `..` / `IN.TXT`（short IN      TXT，attr 0x20，内容 b"fat-space\\n"）
    几何：PART_LBA=2048 / PART_SECTORS=98304（48MB）/ SPC=1 -> clusters >= 65525（真 FAT32）。
    整盘 = (PART_LBA + PART_SECTORS) * 512 ≈ 49MB；MBR 分区项 type=0x0C、start=PART_LBA、sectors=PART_SECTORS。
    """
    dev = fat.Fat32Builder(fat.PART_LBA, fat.PART_SECTORS, fat.SPC)
    root = dev.alloc(1)                         # 簇 2 = 根目录
    payload = b"fat-space\n"
    nf = dev.alloc(1)                           # 子目录 NEW FOLDER 的目录簇
    inc = dev.alloc(1)                          # IN.TXT 的内容簇
    dev.write_cluster(inc, payload)
    dz = bytearray()
    dz += dev.short_entry(b".          ", 0x10, nf, 0)
    dz += dev.short_entry(b"..         ", 0x10, 0, 0)
    dz += dev.dir_entry("IN.TXT", b"IN      TXT", 0x20, inc, len(payload))
    dev.write_cluster(nf, bytes(dz))
    dev.write_cluster(root, dev.dir_entry("NEW FOLDER", b"NEWFOL~1   ", 0x10, nf, 0))
    img1 = dev.finish()

    total = (fat.PART_LBA + fat.PART_SECTORS) * SECTOR
    full = bytearray(total)
    mbr = bytearray(SECTOR)
    e = bytearray(16)
    e[4] = 0x0C                                 # FAT32 LBA
    struct.pack_into("<II", e, 8, fat.PART_LBA, fat.PART_SECTORS)
    mbr[446:462] = e
    mbr[510], mbr[511] = 0x55, 0xAA
    full[0:SECTOR] = mbr
    off = fat.PART_LBA * SECTOR
    full[off:off + len(img1)] = img1
    with open(path, "wb") as f:
        f.write(bytes(full))
    return {"bytes": total, "clusters": dev.clusters, "spc": dev.spc, "fatsz": dev.fatsz}


def host_dir_children(disk_path, parts):
    """宿主侧**独立解析**卷内目录（tools/tcc_pack_win.py 的 _entries，不经内核）：返回子项名列表 / None。

    与 tests/busybox64_test.py:105-152 的 load_mod/_walk 同一口径：
      vol = disk[PART_MAIN_LBA * 512:]，inodes = struct.unpack_from("<I", vol, 40)[0]，
      逐级 TP._entries(vol, cur, inodes) 找目录段，最后数该目录的全部子项。
    用途：给探针看到的 /bin（-> /usr/bin）与 /tcc/include（-> /usr/lib/tcc/include）条数提供真值。
    """
    try:
        TP = load_mod("tccpack_exp", "tcc_pack_win.py")
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[PART_MAIN_LBA * SECTOR:]
        if vol[0:8] != b"VIMTUFS2":
            print("[ep56] 宿主侧解析失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return None
        inodes = struct.unpack_from("<I", vol, 40)[0]
        cur = 0
        for part in parts:
            hit = None
            for i, nm, _rec in TP._entries(vol, cur, inodes):
                if nm == part:
                    hit = i
                    break
            if hit is None:
                print("[ep56] 宿主侧解析失败：卷内找不到目录段 %r（路径 /%s）" % (part, "/".join(parts)))
                return None
            cur = hit
        return [nm for _i, nm, _rec in TP._entries(vol, cur, inodes)]
    except Exception as e:                                          # noqa: BLE001
        print("[ep56] 宿主侧目录解析失败（/%s）：%s" % ("/".join(parts), e))
        return None


def host_read_vol(img, path):
    """宿主机用**独立解析器**把卷内文件读回（tools/vpm_pack_win.py 的 vol_read）。

    为什么不用内核日志当"盘上证据"：那是自己验证自己。这里直接解析镜像主分区（PART_MAIN_LBA=32584），
    按 VIMTUFS2 的块链把文件字节读出来 —— 只有它变了才算真落盘。照 tests/vol_switch_ev.py:314-333。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        vpw = load_mod("vpw_exp", "vpm_pack_win.py")
        with open(img, "rb") as f:
            disk = f.read()
        vol = disk[PART_MAIN_LBA * SECTOR:]
        return vpw.vol_read(vol, path)
    except Exception as e:                                          # noqa: BLE001
        print("[ep56] 宿主机回读失败（%s）：%s" % (path, e))
        return None


def entries_utf8(TP, vol, parent, inodes):
    """与 TP._entries(vol, parent, inodes) 同口径（inode 布局/过滤照 TP），只把名字解码换成 UTF-8。

    为什么需要它：tools/tcc_pack_win.py:344-359 的 _rec_name 只解 ASCII（非 ASCII 名字一律当残渣返回
    None）-> vpm_pack_win.vol_read 对 `/tmp/ep新建/f.txt` 的 UTF-8 目录段 `ep新建` 必然返回 None
    （那不是"文件不存在"的证据）。这里只换解码，块链仍走 TP._read_file（同一份卷格式真源）。
    """
    out = []
    for i in range(inodes):
        rec = TP._inode_rec(vol, i)
        if rec[TP.VFS_I_TYPE] not in (TP.VFS64_TYPE_FILE, TP.VFS64_TYPE_DIR, TP.VFS64_TYPE_LINK):
            continue
        if struct.unpack_from("<I", rec, TP.VFS_I_PARENT)[0] != parent:
            continue
        n = rec[TP.VFS_I_NAMELEN]
        if n == 0 or n > TP.VFS_NAME_MAX or TP.VFS_I_NAME + n > len(rec):
            continue
        try:
            nm = rec[TP.VFS_I_NAME:TP.VFS_I_NAME + n].decode("utf-8")
        except UnicodeDecodeError:
            continue
        out.append((i, nm, rec))
    return out


def host_read_vol_utf8(img, path):
    """宿主侧**独立解析**（不经内核）读卷内文件：路径段支持 UTF-8 名字（见 entries_utf8）。

    返回文件字节；路径/文件不存在（或不是普通文件）返回 None。路径别名与块链口径同 vpm_pack_win.vol_read。
    """
    try:
        TP = load_mod("tccpack_exp", "tcc_pack_win.py")
        with open(img, "rb") as f:
            disk = f.read()
        vol = disk[PART_MAIN_LBA * SECTOR:]
        if vol[0:8] != b"VIMTUFS2":
            return None
        total = struct.unpack_from("<I", vol, 20)[0]
        inodes = struct.unpack_from("<I", vol, 40)[0]
        path = TP.alias_vol_path(path)
        parts = [p for p in path.split("/") if p]
        cur = 0
        for k, part in enumerate(parts):
            hit = None
            for i, nm, rec in entries_utf8(TP, vol, cur, inodes):
                if nm == part:
                    hit = (i, rec)
                    break
            if hit is None:
                return None
            ino, rec = hit
            if k == len(parts) - 1:
                if rec[TP.VFS_I_TYPE] != TP.VFS64_TYPE_FILE:
                    return None
                return TP._read_file(vol, rec, total)
            cur = ino
        return None
    except Exception as e:                                          # noqa: BLE001
        print("[ep56] 宿主侧 UTF-8 路径回读失败（%s）：%s" % (path, e))
        return None


# ================================================================ 小工具：日志 / 有序断言
def pick_line(text, rx):
    """日志里第一条命中 rx 的原始行（没有就返回一句说明）—— 给 check 的 detail 用。"""
    m = re.search(rx, text)
    return m.group(0) if m else "（没找到 /%s/）" % rx


def ordered_matches(text, patterns):
    """按顺序找一串正则（游标只往前走，同一个匹配不会被数两次）。返回 (ok, [(rx, match|None), ...])。"""
    pos = 0
    out = []
    ok = True
    for rx in patterns:
        m = re.search(rx, text[pos:])
        if m is None:
            out.append((rx, None))
            ok = False
            continue
        pos += m.end()
        out.append((rx, m))
    return ok, out


def kernel_before_probe(seg, rx_k, rx_p):
    """内核行必须在探针行之前（内核在 syscall 里先打点，探针 printf 返回后才落盘）。

    返回 (ok, 命中的内核行|None, 命中的探针行|None)；找不到时另一侧也照实返回（诊断用）。
    """
    mk = re.search(rx_k, seg)
    if mk is None:
        mp = re.search(rx_p, seg)
        return False, None, (mp.group(0) if mp else None)
    mp = re.search(rx_p, seg[mk.end():])
    if mp is None:
        return False, mk.group(0), None
    return True, mk.group(0), mp.group(0)


def seq_scan(check, tag, seg, steps):
    """按**真实串口顺序**逐条断言：steps = [(名字, 正则, 谓词|None), ...]。

    位置游标只往前走：第 k 条必须出现在第 k-1 条**之后**（同一个匹配不可能被一条 check 数两次）。
    找不到时**不推进游标**（后面的步骤还能如实报自己有没有出现）；谓词为 None = 恒真。
    """
    pos = 0
    for name, rx, pred in steps:
        m = re.search(rx, seg[pos:])
        if m is None:
            check("%s：%s" % (tag, name), False,
                  "（本段日志 pos=%d 之后找不到 /%s/；seg=%d B）" % (pos, rx, len(seg)))
            continue
        pos += m.end()
        ok = True if pred is None else bool(pred(m))
        check("%s：%s" % (tag, name), ok, "命中=%s" % m.group(0))


def check_dir_abi56(check, tag, seg, path, n_truth):
    """ABI 56 取全一个目录：探针页链/汇总 与 内核 [DIR64P] 打点交叉核对（真值 = 宿主侧数出来的 n_truth）。

    断言：EP56 dir items == total == n_truth；calls >= 2（>64 条目录必须分页）；
    每个数据页 total == n_truth、bytes == rc、1 <= got <= 32、call 从 0 连续；各页 got 之和 == n_truth；
    恰有一条 EOF 行（call == calls，rc=0，total == n_truth）；内核 [DIR64P] 行数 == 探针页数（数据页 + EOF），
    每行 total == n_truth，数据页的 rc/got/cursor_out 与探针的 rc/got/next 一致，游标首尾相接
    （首页 cursor_in=0；后一页 cursor_in == 前一页 cursor_out），最后一条 rc=0 got=0。
    """
    esc = re.escape(path)
    rx_data = re.compile(r"EP56 page path=%s call=(\d+) rc=(\d+) total=(\d+) got=(\d+) next=(\d+) bytes=(\d+)\b" % esc)
    rx_eof = re.compile(r"EP56 page path=%s call=(\d+) rc=0 total=(\d+) got=0\b" % esc)
    rx_dir = re.compile(r"EP56 dir path=%s items=(\d+) calls=(\d+) total=(\d+) parsed=(\d+)\b" % esc)
    rx_eofu = re.compile(r"EP56 eof path=%s rc=0 untouched=1\b" % esc)
    rx_k = re.compile(r"\[DIR64P\] page path=%s rc=(\d+) total=(\d+) got=(\d+) cursor=(\d+)->(\d+)\b" % esc)
    data = [tuple(int(x) for x in t) for t in rx_data.findall(seg)]
    eofs = [tuple(int(x) for x in t) for t in rx_eof.findall(seg)]
    md = rx_dir.search(seg)
    ks = [tuple(int(x) for x in t) for t in rx_k.findall(seg)]
    problems = []
    items = calls = total = parsed = -1
    if md is None:
        problems.append("缺 EP56 dir path=%s 汇总行" % path)
    else:
        items, calls, total, parsed = (int(md.group(1)), int(md.group(2)), int(md.group(3)),
                                       int(md.group(4)))
        if items != n_truth:
            problems.append("items=%d != 宿主真值 %d" % (items, n_truth))
        if total != n_truth:
            problems.append("total=%d != 宿主真值 %d" % (total, n_truth))
        if parsed != n_truth:
            problems.append("parsed=%d != 宿主真值 %d（记录区按 ABI 51 格式逐条解析不出全部记录）"
                            % (parsed, n_truth))
        if calls < 2:
            problems.append("calls=%d < 2（>64 条目录必须分页取）" % calls)
    if len(data) != calls:
        problems.append("数据页行数=%d != calls=%d" % (len(data), calls))
    for i, (call, rc, tot, got, nxt, byt) in enumerate(data):
        if call != i:
            problems.append("数据页 call=%d（期望 %d）" % (call, i))
        if tot != n_truth:
            problems.append("页 %d total=%d != %d" % (i, tot, n_truth))
        if byt != rc:
            problems.append("页 %d bytes=%d != rc=%d" % (i, byt, rc))
        if not (1 <= got <= 32):
            problems.append("页 %d got=%d 越界（1..32）" % (i, got))
    if data and sum(d[3] for d in data) != n_truth:
        problems.append("各页 got 之和=%d != %d" % (sum(d[3] for d in data), n_truth))
    if len(eofs) != 1:
        problems.append("EOF 行数=%d（期望 1）" % len(eofs))
    else:
        if eofs[0][0] != calls:
            problems.append("EOF call=%d != calls=%d" % (eofs[0][0], calls))
        if eofs[0][1] != n_truth:
            problems.append("EOF total=%d != %d" % (eofs[0][1], n_truth))
    if len(rx_eofu.findall(seg)) != 1:
        problems.append("EP56 eof path=%s rc=0 untouched=1 行数=%d（期望 1：EOF 调用不写任何字节）"
                        % (path, len(rx_eofu.findall(seg))))
    # ★ 探针在页链之后还发 1 次 EOF 哨兵调用（`EP56 eof … untouched=1`）—— 内核每次都打 [DIR64P]，所以
    #   [DIR64P] 行数 = 数据页 + 页链的 EOF 行 + 哨兵那 1 次（也是 rc=0 got=0；游标不动）。
    want_k = len(data) + len(eofs) + 1
    if len(ks) != want_k:
        problems.append("内核 [DIR64P] 行数=%d != 探针调用数=%d（数据页 %d + EOF %d + 哨兵 1）"
                        % (len(ks), want_k, len(data), len(eofs)))
    for i, (rc, tot, got, cin, cout) in enumerate(ks):
        if tot != n_truth:
            problems.append("内核页 %d total=%d != %d" % (i, tot, n_truth))
        if i < len(data):
            if rc != data[i][1]:
                problems.append("内核页 %d rc=%d != 探针 rc=%d" % (i, rc, data[i][1]))
            if got != data[i][3]:
                problems.append("内核页 %d got=%d != 探针 got=%d" % (i, got, data[i][3]))
            if cout != data[i][4]:
                problems.append("内核页 %d cursor_out=%d != 探针 next=%d" % (i, cout, data[i][4]))
        else:
            if rc != 0 or got != 0:
                problems.append("内核 EOF 行 rc=%d got=%d（期望 0/0）" % (rc, got))
        if i == 0 and cin != 0:
            problems.append("内核首页 cursor_in=%d（期望 0）" % cin)
        if i > 0 and cin != ks[i - 1][4]:
            problems.append("内核页 %d cursor_in=%d != 上页 cursor_out=%d" % (i, cin, ks[i - 1][4]))
    detail = ("宿主真值=%d；探针 items/calls/total/parsed=%d/%d/%d/%d；内核 [DIR64P] 行=%d；%s"
              % (n_truth, items, calls, total, parsed, len(ks),
                 "OK" if not problems else "；".join(problems)))
    return check("%s：ABI 56 取全 %s（探针页链 + 记录区逐条解析 + 内核 [DIR64P] 交叉核对；"
                 "items==parsed==total==宿主真值 %d）" % (tag, path, n_truth), not problems, detail)


# ================================================================ 桌面 / 鼠标 / 键盘（照 vol_switch_ev）
def desk_items(vm):
    """串口里最后一次已知的桌面项表：name -> (idx, kind, x, y, glyph)。"""
    out = {}
    for m in re.finditer(r"\[DESK64\] item idx=(\d+) kind=(\d+) name=(\S+) x=(\d+) y=(\d+) "
                         r"w=\d+ h=\d+(?: glyph=(\d+))?", vm.log()):
        out[m.group(3)] = (int(m.group(1)), int(m.group(2)), int(m.group(4)), int(m.group(5)),
                           int(m.group(6)) if m.group(6) else -1)
    return out


def goto_abs(mon, x, y):
    """绝对定位（先归零再走过去）—— 照 deskfolder64_test.goto_abs（park 90 次，> 屏宽 1280）。"""
    ex.park_cursor(mon, times=90)
    if x > 0:
        ex.move_px(mon, 0, +1, x)
    if y > 0:
        ex.move_px(mon, 1, +1, y)


def desk_icon_hit(vm, mon, item, tries=6):
    """把光标锁到某个桌面图标上（闭环：看 [UI] desktop icon select kind= 回执）。
    item = (idx, kind, x, y, glyph)；返回 True = 光标此刻确实压在那一项上。"""
    bx, by = item[2] + 24, item[3] + 24
    for i in range(tries):
        ox, oy = (0, -9, 9, -18, 18, 0)[i % 6], (0, 5, -5, 0, 0, -9)[i % 6]
        goto_abs(mon, bx + ox, by + oy)
        n = len(vm.log())
        ex.single_click_at(mon)
        sel = re.findall(r"\[UI\] desktop icon select kind=(\d+)", vm.log()[n:])
        if sel and int(sel[-1]) == item[1]:
            return True
    return False


def type_cmd(mon, text, per_key=0.12):
    """把一行命令敲进终端窗口 + 回车（小写/大写字母、数字、空格、斜杠、点、横线、冒号）。

    ★ 坑（照 deskfolder64_test）：QEMU 的 `sendkey D` 不认大写 -> 大写必须显式映射成 `shift-<小写>`；
      `vol D:` 需要的冒号 = `shift-semicolon`。
    """
    names = {" ": "spc", "/": "slash", ".": "dot", "-": "minus", "_": "shift-minus",
             ">": "shift-dot", "<": "shift-comma", "=": "equal", ":": "shift-semicolon"}
    for ch in text:
        if ch in names:
            mon.key(names[ch], wait=per_key)
        elif ch.isdigit():
            mon.key(ch, wait=per_key)
        elif ch.isalpha():
            mon.key(ch if ch.islower() else ("shift-" + ch.lower()), wait=per_key)
        else:
            raise ValueError("sendkey 不支持该字符：%r" % ch)
    mon.key("ret", wait=per_key + 0.25)


def open_terminal(vm, mon, timeout=25):
    """开始菜单数字快捷键 1 = 终端（startmenu64 的 kDigitApp[0] = APP_ID_TERM），带 3 次重试。"""
    for _ in range(3):
        since = len(vm.log())
        mon.key("meta_l", wait=1.0)
        mon.key("1", wait=2.5)
        if vm.wait_log("[APP] term opened", max(6, timeout // 3), since) \
                or vm.wait_log("[TERM] ready", 2, since):
            return True
    return False


def minimize_all(vm, mon, tries=6):
    """Ctrl+Shift+W 循环最小化（gui64.cpp:4619：无论有没有可见窗口都会打 hotkey 行）。

    返回本段里 `[UI] hotkey ctrl+shift+w minimize` 的条数（>=1 说明键真的落地了）。
    """
    since = len(vm.log())
    for _ in range(tries):
        mon.key("ctrl-shift-w", wait=0.9)
        time.sleep(0.5)
        if not re.search(r"\[UI\] hotkey ctrl\+shift\+w minimize", vm.log()[since:]):
            break
    return len(re.findall(r"\[UI\] hotkey ctrl\+shift\+w minimize", vm.log()[since:]))


# ================================================================ 回收站窗口 / 像素 / 探针
def pixel_dark(vm, mon, tmp, tag, rect, count=3, gap=1.0):
    """settle（有界）-> 连拍 count 帧 -> 返回 (最佳暗像素数, 该帧路径, [(帧名, 值), ...])。

    统计口径 = monitor_ev.dark_pixels（max(r,g,b) < 200，逐点，矩形自动夹进屏内）。
    连拍取最大：界面 1 fps 下抓到"重绘中间帧"是常态。
    """
    if rect is None:
        return -1, "", []
    mev.settle_quiet(vm, quiet=1.2, timeout=6.0, extra=0.8)
    shots = mev.shoot(vm, mon, tmp, tag, count=count, gap=gap)
    vals = []
    for p in shots:
        vals.append((os.path.basename(p),
                     mev.dark_pixels(p, rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3])))
    if not vals:
        return -1, "", []
    best_i = max(range(len(vals)), key=lambda i: vals[i][1])
    return vals[best_i][1], shots[best_i], vals


def open_recycle_window(vm, mon):
    """minimize_all -> 双击桌面回收站图标 -> 等 [APP] recycle opened。

    返回 (opened, since, rec, n_hot)：since = 双击前的日志长度（后面只在这段里找打点）。
    """
    n_hot = minimize_all(vm, mon)
    time.sleep(0.5)
    rec = desk_items(vm).get("回收站")
    since = len(vm.log())
    opened = False
    if rec is not None and desk_icon_hit(vm, mon, rec):
        ex.double_click(mon)
        opened = vm.wait_log("[APP] recycle opened", 15, since)
    return opened, since, rec, n_hot


def probe_run(vm, mon, timeout=150, per_key=0.12):
    """在终端里敲 `run /bin/expprobe ep`，等命令收尾后返回本段日志。

    ★ 为什么要带一个哑参数 `ep`：终端的 `run` 有两条路 —— **带参数 / 带重定向** 走
      `term_run_redir64()`（它退出后打 `[TERM] run redir path=<p> out=… append=… in=… pid=… code=… rc=<n>`，
      kernel/terminal64.cpp:4652），**不带参数** 走 `app64_run_any64()`（只打 `[TERM] cmd run ok`）。
      探针不用 argv（`main` 里 (void)argc/argv），带一个哑参数只为拿到「子进程已退出」的收尾见证行
      （与 tests/vol_switch_ev.py 的 `run /bin/volprobe D C` 同一条路）。
    """
    since = len(vm.log())
    type_cmd(mon, "run /bin/expprobe ep", per_key=per_key)
    finished = vm.wait_log("[TERM] run redir path=/bin/expprobe", timeout, since)
    seg = vm.log()[since:]
    ma = re.search(r"\[TERM\] run argv path=/bin/expprobe[^\r\n]*", seg)
    mr = re.search(r"\[TERM\] run redir path=/bin/expprobe[^\r\n]*", seg)
    return {"argv": ma.group(0) if ma else "", "redir": mr.group(0) if mr else "",
            "finished": finished, "seg": seg, "since": since}


def host_load_pct():
    """宿主机 CPU 负载百分比（仅报告，不参与任何判据）。拿不到就回 '?'。"""
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "(Get-CimInstance Win32_Processor | Measure-Object -Property LoadPercentage -Average).Average"],
            capture_output=True, text=True, timeout=20)
        lines = [l.strip() for l in (out.stdout or "").splitlines() if l.strip()]
        return lines[-1] if lines else "?"
    except Exception:                                               # noqa: BLE001
        return "?"


# ================================================================ QEMU（两块盘）
class Vm:
    """启动 QEMU（**临时盘副本**，可多块盘）+ 串口日志轮询。

    照 tests/monitor_ev.py:140 的 Vm（qemu 参数 / 端口 / 杀进程全部走 tests/fs_tree_test.py），
    只多一处：它只接一块盘（qemu_args(qemu, [disk], …)），本测试要 [disk0, disk1] 两块 -> 这里收一个列表。
    起不来或 monitor 端口被同机别的 QEMU 抢走就换端口重试（上限 tries 次）。
    """

    def __init__(self, qemu, disks, serial, name, tries=3):
        self.serial = serial
        self.out = serial + ".qemu.txt"
        self.proc = None
        self.port = 0
        last = "（没尝试）"
        for _ in range(tries):
            port = fst.free_port()
            try:
                os.remove(serial)
            except OSError:
                pass
            out = open(self.out, "wb")
            proc = subprocess.Popen(fst.qemu_args(qemu, disks, serial, port, name),
                                    stdout=out, stderr=subprocess.STDOUT)
            out.close()
            time.sleep(1.5)
            if proc.poll() is None and self._monitor_ok(port):
                self.proc, self.port = proc, port
                return
            last = "pid=%s rc=%s port=%d" % (proc.pid, proc.poll(), port)
            try:
                fst.kill(proc)
            except Exception:                                      # noqa: BLE001
                pass
        raise RuntimeError("QEMU %d 次都没起来（%s；stdout 见 %s）" % (tries, last, self.out))

    @staticmethod
    def _monitor_ok(port, tries=3):
        """端口上真的有人在听 monitor 吗（TCP 能连上就算；连上立刻关掉，不发命令）。"""
        import socket
        for _ in range(tries):
            try:
                s = socket.create_connection(("127.0.0.1", port), timeout=2)
                s.close()
                return True
            except OSError:
                time.sleep(0.3)
        return False

    def log(self):
        return qh.read_log(self.serial)

    def n(self):
        return len(self.log())

    def wait_log(self, needle, timeout, since=0):
        """轮询等串口里出现 needle（QEMU 退了就立刻结束，不白等）。"""
        t0 = time.time()
        while True:
            if needle in self.log()[since:]:
                return True
            if self.proc.poll() is not None:
                return False
            if time.time() - t0 > timeout:
                return False
            time.sleep(0.3)

    def close(self):
        """★ 无条件杀干净（临时盘副本，杀进程最干脆；异常路径也走这里）。"""
        if self.proc is not None and self.proc.poll() is None:
            try:
                fst.kill(self.proc)
            except Exception:                                      # noqa: BLE001
                pass


def boot_vm(qemu, disks, serial, name, timeout):
    """起 QEMU（两块临时盘副本）+ 登录手势 + 等桌面。返回 (vm, mon, 登录手势, ready)。"""
    vm = Vm(qemu, disks, serial, name)
    try:
        mon = dd.Mon(vm.port)
        login_ok = qh.login_desktop(mon, vm.log, vm.proc, timeout=min(timeout, 240))
        ready = vm.wait_log("[GUI64] ready", timeout)
    except Exception:
        vm.close()
        raise
    return vm, mon, login_ok, ready


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(description="explorer 前置接口批验收（ABI 55 op=3 info · ABI 56 dir_page · 路径 UTF-8/空格）")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 通道在（kernel/fd64.h 的 EXPLORER_PREP64_CHANNEL 1）；"
                         "off = 单变量反向对照（EXPLORER_PREP64_CHANNEL 0：只撤本批三个面）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    print("=== explorer_prep_ev：explorer 前置接口批（ABI 55 op=3 info · ABI 56 dir_page · 路径 UTF-8/空格）验收（--expect %s）==="
          % args.expect)
    print("[ep56] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % host_load_pct())

    # ★ 缺探针 = 跑不了：清清楚说一行 + FAIL，绝不抛 traceback
    if not os.path.isfile(EXPPROBE):
        print("[ep56] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/apps/expprobe.c -> build64/expprobe；"
              "不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）" % (EXPPROBE, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[ep56] 探针：%s（%d B）；系统盘：%s" % (EXPPROBE, os.path.getsize(EXPPROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_expprep_")
    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        ok = bool(cond)
        state["ok"] = state["ok"] and ok
        checks.append((name, ok))
        print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  " + str(detail)) if detail else ""))
        return ok

    def forbid(tag, log):
        for bad in FORBIDDEN:
            check("%s：不得出现 %s" % (tag, bad), bad not in log)
        check("%s：不得出现 [SYSCALL] enosys nr=55 / nr=56（55/56 号都不是 enosys 号）" % tag,
              "[SYSCALL] enosys nr=55" not in log and "[SYSCALL] enosys nr=56" not in log,
              "nr55=%d nr56=%d" % (log.count("[SYSCALL] enosys nr=55"), log.count("[SYSCALL] enosys nr=56")))

    vm = None
    try:
        # ==================== 阶段 0：夹具（两块临时盘副本）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 expprobe；disk1 = 宿主侧造的 MBR+FAT32）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)             # ★ 副本：绝不写脏共享产物
        print("[ep56] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        inj_ok = inject_probe(disk0)
        check("夹具：build64/expprobe 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/expprobe）" % PROBE_GUEST_PATH,
              inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        names_bin = host_dir_children(disk0, RUN_BIN_PARTS)
        names_inc = host_dir_children(disk0, RUN_INC_PARTS)
        n_bin = len(names_bin) if names_bin is not None else -1
        n_inc = len(names_inc) if names_inc is not None else -1
        check("宿主真值：disk0 的 /usr/bin 子项数 = %d（探针 /bin 的真值；>64；含刚注入的 expprobe）" % n_bin,
              names_bin is not None and n_bin > 64 and "expprobe" in names_bin,
              "解析器=tools/tcc_pack_win.py 的 _entries（不经内核）；名字含 expprobe=%s"
              % (names_bin is not None and "expprobe" in names_bin))
        check("宿主真值：disk0 的 /usr/lib/tcc/include 子项数 = %d（探针 /tcc/include 的真值；>64）" % n_inc,
              names_inc is not None and n_inc > 64,
              "解析器=tools/tcc_pack_win.py 的 _entries（不经内核）")

        disk1 = os.path.join(tmp, "disk1.img")
        fi = make_fat32_disk(disk1)
        ok_fat = os.path.isfile(disk1) and fi["clusters"] >= 65525 and fi["spc"] == 1
        check("夹具：disk1 = MBR + 48MB FAT32（%d B；clusters=%d >= 65525；spc=%d；根目录 LFN 目录 NEW FOLDER"
              "（NEWFOL~1   ）内含 IN.TXT）" % (fi["bytes"], fi["clusters"], fi["spc"]), ok_fat)
        if not ok_fat:
            raise RuntimeError("disk1 造盘失败（clusters=%d）" % fi["clusters"])

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0 + disk1）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = boot_vm(qemu, [disk0, disk1], serial, "Vimtu64-expprep", args.timeout)
        check("boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, serial))
        if not ready:
            raise RuntimeError("boot 没进桌面（serial=%s）" % serial)
        log0 = vm.log()
        rx_c = r"\[DRV64\] letter=C: disk=0 part=2 fs=VimtuFS2"
        rx_d = r"\[DRV64\] letter=D: disk=1 part=1 fs=FAT32"
        check("boot：C: = 系统卷（[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2）",
              re.search(rx_c, log0) is not None, pick_line(log0, rx_c))
        check("boot：D: = 第二块盘（[DRV64] letter=D: disk=1 part=1 fs=FAT32）",
              re.search(rx_d, log0) is not None, pick_line(log0, rx_d))
        vm.wait_log("[DESK64] init", 20)                # 桌面项表（后面双击回收站图标要用）

        print("=== 阶段 2：打开终端（开始菜单 1 = 终端）===")
        term_ok = open_terminal(vm, mon)
        check("boot：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_ok)

        if args.expect == "on":
            # ==================== on：run /bin/expprobe ====================
            print("=== 阶段 3[on]：终端敲 `run /bin/expprobe`（ABI 55 op=3 / ABI 56 / 路径 UTF-8·空格）===")
            r = probe_run(vm, mon, timeout=150)
            check("on：探针跑完（[TERM] run redir path=/bin/expprobe）", r["finished"],
                  "argv=%s；seg=%d B" % (r["argv"] if r["argv"] else "（没有 [TERM] run argv 行）",
                                         len(r["seg"])))
            seg = r["seg"]
            seq_scan(check, "on", seg, ON_SEQ)

            # ---------- ABI 55 op=3 记录逐字段（idx=0/1/2；infol 与 idx 取到同一份数值）----------
            recs = {}
            for m in RX_INFO_REC.finditer(seg):
                recs[int(m.group(1))] = m.groups()
            probs = []
            r0, r1, r2 = recs.get(0), recs.get(1), recs.get(2)
            if r0 is None or r1 is None or r2 is None:
                probs.append("缺 EP56 info idx= 记录行（实际有 idx：%s）" % sorted(recs))
            else:
                f0 = int(r0[4], 16)
                if not (r0[1] == "-" and r0[3] == "1" and (f0 & 0x01) and not (f0 & 0x02)
                        and (r0[5], r0[6], r0[7], r0[8]) == ("0", "1", "65", "32519")
                        and (r0[11], r0[12], r0[13]) == ("255", "255", "-1")):
                    probs.append("idx=0（ESP）：letter=%s fskind=%s skip=%s flags=%02X disk=%s part=%s "
                                 "start=%s sectors=%s slot=%s fatvol=%s vol=%s"
                                 % (r0[1], r0[2], r0[3], f0, r0[5], r0[6], r0[7], r0[8], r0[11], r0[12], r0[13]))
                f1 = int(r1[4], 16)
                if not (r1[1] == "C" and r1[2] == "1" and r1[3] == "0" and f1 == 0x37
                        and (r1[5], r1[6], r1[7]) == ("0", "2", "32584")
                        and int(r1[8]) > 0 and int(r1[9]) > 0 and 0 < int(r1[10]) <= int(r1[9])
                        and (r1[11], r1[12], r1[13]) == ("0", "255", "0")):
                    probs.append("idx=1（C:）：letter=%s fskind=%s skip=%s flags=%02X disk=%s part=%s start=%s "
                                 "sectors=%s total_kb=%s free_kb=%s slot=%s fatvol=%s vol=%s"
                                 % (r1[1], r1[2], r1[3], f1, r1[5], r1[6], r1[7], r1[8], r1[9], r1[10],
                                    r1[11], r1[12], r1[13]))
                f2 = int(r2[4], 16)
                if not (r2[1] == "D" and r2[2] == "2" and r2[3] == "0" and (f2 & 0x0B) == 0x0B
                        and (r2[5], r2[6], r2[7], r2[8]) == ("1", "1", "2048", "98304")
                        and int(r2[9]) > 0
                        and (r2[11], r2[12], r2[13]) == ("255", "0", "4")):
                    probs.append("idx=2（D:）：letter=%s fskind=%s skip=%s flags=%02X disk=%s part=%s start=%s "
                                 "sectors=%s total_kb=%s slot=%s fatvol=%s vol=%s"
                                 % (r2[1], r2[2], r2[3], f2, r2[5], r2[6], r2[7], r2[8], r2[9],
                                    r2[11], r2[12], r2[13]))
                m_ic = re.search(r"EP56 infol sel=C rc=0 letter=C fskind=1 skip=0 flags=([0-9A-F]{2}) "
                                 r"total_kb=(\d+) free_kb=(\d+)\b", seg)
                m_id = re.search(r"EP56 infol sel=D rc=0 letter=D fskind=2 skip=0 flags=([0-9A-F]{2}) "
                                 r"total_kb=(\d+) free_kb=(\d+)\b", seg)
                if m_ic is None or (m_ic.group(1), m_ic.group(2), m_ic.group(3)) != (r1[4], r1[9], r1[10]):
                    probs.append("infol sel=C 与 idx=1 记录不一致：%s（idx=1 flags/total_kb/free_kb=%s/%s/%s）"
                                 % (m_ic.group(0) if m_ic else "（缺 EP56 infol sel=C 行）", r1[4], r1[9], r1[10]))
                if m_id is None or (m_id.group(1), m_id.group(2), m_id.group(3)) != (r2[4], r2[9], r2[10]):
                    probs.append("infol sel=D 与 idx=2 记录不一致：%s（idx=2 flags/total_kb/free_kb=%s/%s/%s）"
                                 % (m_id.group(0) if m_id else "（缺 EP56 infol sel=D 行）", r2[4], r2[9], r2[10]))
            check("on：ABI 55 op=3 记录逐字段（idx=0 ESP skip=1 / idx=1 C: flags=37 且 total_kb/free_kb>0 / "
                  "idx=2 D: flags 含 present|browsable|readonly、slot=255 fatvol=0 vol=4；infol 与 idx 数值一致）",
                  not probs, "；".join(probs) if probs else "idx=0/1/2 三条 48 B 记录逐字段核对一致")

            # ---------- ABI 55 op=3 错误面（absent / wide / badptr）----------
            pair_list = [
                ("absent", r"\[SYSCALL\] deny nr=55 arg=0000000000000014\b", r"EP56 info absent rc=-2\b"),
                ("wide", r"\[SYSCALL\] deny nr=55 arg=0000000100000003\b", r"EP56 info wide rc=-22\b"),
                ("badptr", r"\[SYSCALL\] deny nr=55 arg=0000000000000010\b", r"EP56 info badptr rc=-14\b"),
            ]
            ok_p = True
            det_p = []
            for nm, rk, rp in pair_list:
                o, k, p = kernel_before_probe(seg, rk, rp)
                ok_p = ok_p and o
                det_p.append("%s=%s" % (nm, ("OK（%s -> %s）" % (k, p)) if o else
                                        "FAIL（内核=%s；探针=%s）" % (k if k else "（没找到 deny 行）",
                                                                    p if p else pick_line(seg, rp))))
            check("on：ABI 55 op=3 错误面（absent deny 0x14 -> -2 / wide deny 0x100000003 -> -22（超宽 sel 没被截断）"
                  " / badptr deny 0x10 -> -14；内核行在探针行之前）", ok_p, "；".join(det_p))

            # ---------- ABI 55 op=3 的 "badsel"（★ 照内核实际行为：sel=99 = 小写 'c' 是合法盘符字母）----------
            # 探针把 sel=99 叫 badsel，但 99 是 ASCII 'c'；kernel/syscall64.cpp:3892-3906 把 'a'..'z' 转大写
            # 再查 drive64_by_letter64 -> 命中 idx=1（C:），返回 0（契约 syscall64.h:408 收 'A'..'Z'/'a'..'z'）。
            m_d = re.search(r"EP56 infol sel=D rc=0 [^\r\n]*", seg)
            tail = seg[m_d.end():] if m_d else seg
            m_k = re.search(r"\[VOL64\] info idx=1 sel=C letter=C fskind=1 skip=0 total_kb=\d+ free_kb=\d+\b", tail)
            m_p = re.search(r"EP56 info badsel rc=0\b", tail[m_k.end():]) if m_k else None
            check("on：ABI 55 op=3 sel=99（小写 'c'）按字母收：内核 [VOL64] info idx=1 sel=C … -> 探针 EP56 info badsel rc=0",
                  m_k is not None and m_p is not None,
                  ("内核=%s；探针=%s" % (m_k.group(0), m_p.group(0))) if (m_k and m_p) else
                  ("内核=%s；探针=%s" % (m_k.group(0) if m_k else "（infol sel=D 之后没找到新的 [VOL64] info idx=1 sel=C 行）",
                                         pick_line(tail, r"EP56 info badsel[^\r\n]*"))))

            # ---------- ABI 56 dir_page：/bin 与 /tcc/include 取全（真值 = 宿主侧独立数出来的条数）----------
            check_dir_abi56(check, "on", seg, "/bin", n_bin)
            check_dir_abi56(check, "on", seg, "/tcc/include", n_inc)
            # ---------- 记录区逐字节同构（ABI 51 的记录格式）+ 48 B 哨兵 ----------
            m_rb = re.search(r"EP56 rec path=/bin kind=(\d+) size=(\d+) name=(\S+)(?=\r|\n|$)", seg)
            m_ri = re.search(r"EP56 rec path=/tcc/include kind=(\d+) size=(\d+) name=(\S+)(?=\r|\n|$)", seg)
            ok_rec = (m_rb is not None and m_rb.group(1) in ("1", "2")
                      and m_rb.group(3) in (names_bin or [])
                      and m_ri is not None and m_ri.group(1) in ("1", "2")
                      and m_ri.group(3) in (names_inc or []))
            check("on：ABI 56 记录区按 ABI 51 的格式可解析（第 0 页第 0 条的名字 ∈ 宿主目录表；"
                  "parsed==宿主真值见上两条）", ok_rec,
                  "%s；%s" % (m_rb.group(0) if m_rb else "（缺 rec /bin 行）",
                              m_ri.group(0) if m_ri else "（缺 rec /tcc/include 行）"))
            m_sp = re.search(r"EP56 info span rc=0 tail=1\b", seg)
            check("on：ABI 55 op=3 只写 48 B（srec[48] 哨兵原样）：EP56 info span rc=0 tail=1",
                  m_sp is not None, m_sp.group(0) if m_sp else "（缺 info span 行）")
            full_log = vm.log()
            ok_fdself = ("[FD64] selftest PASS" in full_log) and ("[FD64] selftest FAIL" not in full_log)
            check("on：[FD64] selftest PASS（本批 on 分支的 norm_path 自检断言：空格/UTF-8 放行、\\t 仍终止、"
                  "控制字符仍拒）", ok_fdself,
                  "PASS=%d FAIL=%d" % (full_log.count("[FD64] selftest PASS"),
                                       full_log.count("[FD64] selftest FAIL")))

            # ---------- ABI 56 错误面（★ 前置校验在 dirpage_log64 之前 return -> 只有 deny + 探针 rc 行）----------
            steps56 = [
                r"\[SYSCALL\] deny nr=56 arg=000000000000003C\b",   # tinycap：cap=60
                r"EP56 page tinycap rc=-22\b",
                r"\[SYSCALL\] deny nr=56 arg=0000000000000800\b",   # bigcap：cap=2048
                r"EP56 page bigcap rc=-22\b",
                r"\[SYSCALL\] deny nr=56 arg=0000000000000010\b",   # badptr：out=0x10
                r"EP56 page badptr rc=-14\b",
                r"\[SYSCALL\] deny nr=56 arg=[0-9A-F]{16}\b",       # nopath（arg = 路径指针）
                r"EP56 page nopath rc=-2\b",
                r"\[SYSCALL\] deny nr=56 arg=[0-9A-F]{16}\b",       # isfile（/bin/expprobe 是文件 -> ENOTDIR）
                r"EP56 page isfile rc=-20\b",
                r"\[SYSCALL\] deny nr=56 arg=0000000100000000\b",   # widecur：cur=0x100000000（不截断）
                r"EP56 page widecur rc=-22\b",
                r"\[SYSCALL\] deny nr=56 arg=[0-9A-F]{16}\b",       # emptypath（空串 -> EINVAL）
                r"EP56 page emptypath rc=-22\b",
            ]
            ok56, res56 = ordered_matches(seg, steps56)
            n56 = len(re.findall(r"\[SYSCALL\] deny nr=56 ", seg))
            miss56 = [rx for rx, m in res56 if m is None]
            check("on：ABI 56 错误面（tinycap -22 / bigcap -22 / badptr -14 / nopath -2 / isfile -20 / widecur -22 / "
                  "emptypath -22；每条 deny nr=56 在前，共 7 条）", ok56 and n56 == 7,
                  "deny nr=56 条数=%d；%s" % (n56, "14 步全部命中" if ok56 else "缺/不符=%s" % miss56))

            # ---------- 旧 ABI 50/51/52 照旧：64 条封顶（不是宿主真值）----------
            m_ob = re.search(r"EP56 old64 path=/bin items=(\d+)\b", seg)
            m_oi = re.search(r"EP56 old64 path=/tcc/include items=(\d+)\b", seg)
            ok_old = (m_ob is not None and m_ob.group(1) == "64"
                      and m_oi is not None and m_oi.group(1) == "64")
            check("on：旧 ABI 50/51/52 照旧（64 条封顶，不是宿主真值 %d/%d）：EP56 old64 path=/bin items=64、"
                  "path=/tcc/include items=64" % (n_bin, n_inc), ok_old,
                  "%s；%s" % (m_ob.group(0) if m_ob else "（缺 old64 /bin 行）",
                              m_oi.group(0) if m_oi else "（缺 old64 /tcc/include 行）"))

            # ---------- 路径：UTF-8 目录名可建可开可写（与 FD64_PATH_MAX 无关）；控制字符仍拒 ----------
            steps_cjk = [
                r"EP56 cjk mkdir rc=0\b",
                r"EP56 cjk diropen rc=(\d+) items=0\b",
                r"EP56 cjk write rc=7 readback rc=7 data=cjk-ok(?=\r|\n|$)",
                r"EP56 ctl rc=-22\b",
            ]
            ok_cjk, res_cjk = ordered_matches(seg, steps_cjk)
            m_fd = res_cjk[1][1]
            ok_cjk = ok_cjk and m_fd is not None and int(m_fd.group(1)) >= 0
            check("on：路径接受 UTF-8：EP56 cjk mkdir rc=0 -> diropen rc=<fd>=0..> items=0 -> "
                  "write rc=7 readback rc=7 data=cjk-ok -> ctl 仍 -22", ok_cjk,
                  "；".join((m.group(0) if m else "（缺 /%s/）" % rx) for rx, m in res_cjk))

            # ---------- 路径：空格名（FAT32 的 LFN 目录 NEW FOLDER 可开可列）；switch D -> switch C ----------
            steps_fat = [
                r"\[DRV64\] activate letter=D: .*\bok\b",
                r"\[VOL64\] switch letter=D rc=0\b",
                r"EP56 switch D rc=0\b",
                r"EP56 fat space diropen rc=(\d+) items=1 first=IN\.TXT\b",
                r"\[DRV64\] activate letter=C: .*\bok\b",
                r"\[VOL64\] switch letter=C rc=0\b",
                r"EP56 switch C rc=0\b",
            ]
            ok_fat, res_fat = ordered_matches(seg, steps_fat)
            m_fd2 = res_fat[3][1]
            ok_fat = ok_fat and m_fd2 is not None and int(m_fd2.group(1)) >= 0
            check("on：路径接受空格（FAT32 LFN）：switch D rc=0 -> EP56 fat space diropen rc=<fd>=0..> items=1 "
                  "first=IN.TXT -> switch C rc=0", ok_fat,
                  "；".join((m.group(0) if m else "（缺 /%s/）" % rx) for rx, m in res_fat))

            # ---------- 探针写标记文件 + 收尾 ----------
            m_mk = re.search(r"EP56 marker rc=(\d+) bytes=(\d+)", seg)
            m_dn = re.search(r"EP56 done=0\b", seg)
            ok_mk = (m_mk is not None and int(m_mk.group(1)) >= 0 and int(m_mk.group(2)) == 12
                     and m_dn is not None and m_mk.start() < m_dn.start())
            check("on：探针写 /Recycle/ep_mark.txt（EP56 marker rc=<fd>=0..> bytes=12）且收尾 EP56 done=0",
                  ok_mk, "%s；%s" % (m_mk.group(0) if m_mk else "（缺 marker 行）",
                                     m_dn.group(0) if m_dn else "（缺 done 行）"))

        else:
            # ==================== off：EXPLORER_PREP64_CHANNEL 0 反向对照 ====================
            print("=== 阶段 3[off]：终端敲 `run /bin/expprobe`（EXPLORER_PREP64_CHANNEL 0：op=3 与 56 全部 -38 ENOSYS）===")
            r = probe_run(vm, mon, timeout=150)
            check("off：探针跑完（[TERM] run redir path=/bin/expprobe）", r["finished"],
                  "argv=%s；seg=%d B" % (r["argv"] if r["argv"] else "（没有 [TERM] run argv 行）",
                                         len(r["seg"])))
            seg = r["seg"]
            seq_scan(check, "off", seg, OFF_SEQ)

            # ---------- ABI 55 op=3 错误面：全部 -38；deny nr=55 arg=0000000000000003 共 7 条 ----------
            steps_off55 = [
                r"EP56 info badsel rc=-38\b",
                r"EP56 info absent rc=-38\b",
                r"EP56 info wide rc=-38\b",
                r"EP56 info badptr rc=-38\b",
            ]
            ok55, res55 = ordered_matches(seg, steps_off55)
            n55 = len(re.findall(r"\[SYSCALL\] deny nr=55 arg=0000000000000003\b", seg))
            check("off：ABI 55 op=3 全部 -38（idx 循环 1 + span 1 + infol×2 + badsel/absent/wide/badptr×4）；"
                  "[SYSCALL] deny nr=55 arg=0000000000000003 共 8 条", ok55 and n55 == 8,
                  "deny nr=55 arg=3 条数=%d；%s" % (n55, "；".join((m.group(0) if m else "（缺 /%s/）" % rx)
                                                               for rx, m in res55)))

            # ---------- ABI 56 全部 -38（/bin、/tcc/include 的页调用 + 7 条错误面 = 9 次 deny）----------
            steps_off56 = [
                r"EP56 page tinycap rc=-38\b",
                r"EP56 page bigcap rc=-38\b",
                r"EP56 page badptr rc=-38\b",
                r"EP56 page nopath rc=-38\b",
                r"EP56 page isfile rc=-38\b",
                r"EP56 page widecur rc=-38\b",
                r"EP56 page emptypath rc=-38\b",
            ]
            ok56o, res56o = ordered_matches(seg, steps_off56)
            n56o = len(re.findall(r"\[SYSCALL\] deny nr=56 ", seg))
            check("off：ABI 56 全部 -38（page /bin、/tcc/include 各 1 + eof 各 1 + 7 条错误面）；"
                  "[SYSCALL] deny nr=56 共 11 条", ok56o and n56o == 11,
                  "deny nr=56 条数=%d；%s" % (n56o, "；".join((m.group(0) if m else "（缺 /%s/）" % rx)
                                                             for rx, m in res56o)))

            # ---------- 路径反向对照：mkdir(83) 不经 fd64 -> rc=0；fd64 旧尺子拒 UTF-8 -> -22 ----------
            steps_offcjk = [
                r"EP56 cjk mkdir rc=0\b",
                r"EP56 cjk diropen rc=-22 items=-1\b",
                r"EP56 cjk write rc=-1 readback rc=-1 data=-(?=\r|\n|$)",
                r"EP56 ctl rc=-22\b",
            ]
            ok_ocjk, res_ocjk = ordered_matches(seg, steps_offcjk)
            check("off：路径反向对照（旧 fd64_norm_path64）：mkdir(83) 不经 fd64 -> rc=0；UTF-8 diropen -22 items=-1；"
                  "write/readback rc=-1 data=-；ctl 仍 -22", ok_ocjk,
                  "；".join((m.group(0) if m else "（缺 /%s/）" % rx) for rx, m in res_ocjk))
            full_log = vm.log()
            ok_fdself2 = ("[FD64] selftest PASS" in full_log) and ("[FD64] selftest FAIL" not in full_log)
            check("off：[FD64] selftest PASS（本批 off 分支走 #else 旧规则：\"/bad name\" -> \"/bad\"）",
                  ok_fdself2,
                  "PASS=%d FAIL=%d" % (full_log.count("[FD64] selftest PASS"),
                                       full_log.count("[FD64] selftest FAIL")))

            # ---------- FAT 空格路径反向对照（★ 旧尺子在空格处截断成 "/NEW" -> ENOENT -2，不是 -22）----------
            m_fs = re.search(r"EP56 fat space diropen rc=(-?\d+) items=(-?\d+) first=(.*?)(?=\r|\n|$)", seg)
            ok_ofs = (m_fs is not None and m_fs.group(1) == "-2" and m_fs.group(2) == "-1"
                      and m_fs.group(3) == "-")
            check("off：FAT 空格路径反向对照：EP56 fat space diropen rc=-2 items=-1 first=-"
                  "（旧尺子把 \"/NEW FOLDER\" 截成 \"/NEW\" -> ENOENT，NEW FOLDER 打不开）", ok_ofs,
                  m_fs.group(0) if m_fs else pick_line(seg, r"EP56 fat space diropen[^\r\n]*"))

        # ==================== 阶段 4：回收站窗口 + 像素判据（两模式都写了 ep_mark.txt）====================
        print("=== 阶段 4：minimize_all -> 双击桌面回收站图标 -> 窗口 + 像素判据 ===")
        opened, since, rec, n_hot = open_recycle_window(vm, mon)
        check("%s：最小化全部窗口（[UI] hotkey ctrl+shift+w minimize 命中 %d 次）" % (args.expect, n_hot),
              n_hot >= 1)
        check("%s：双击桌面回收站图标 -> 回收站窗口打开（[APP] recycle opened）" % args.expect, opened,
              "回收站桌面项=%s" % (rec,))
        m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=1 virt=0", 20, since) if opened else None
        check("%s：回收站看见探针写的真文件（[RECYCLE64] files why=open n=1 virt=0）" % args.expect,
              m_f is not None, m_f.group(0) if m_f else "（缺行）")
        m_r = dd.wait_re(vm, r"\[RECYCLE64\] row idx=0 x=(\d+) y=(\d+) w=(\d+) h=(\d+)", 15, since) if opened else None
        check("%s：回收站第 0 行几何（[RECYCLE64] row idx=0 x= y= w= h=）" % args.expect,
              m_r is not None, m_r.group(0) if m_r else "（缺行）")
        if m_r is not None:
            row_rect = tuple(int(m_r.group(i)) for i in (1, 2, 3, 4))
            p1, p1_path, vals = pixel_dark(vm, mon, tmp, "p1", row_rect)
            check("%s：P1 像素判据：row-0 矩形内暗像素 >= 40（那一行真的画上屏）" % args.expect, p1 >= 40,
                  "行矩形 x=%d y=%d w=%d h=%d；暗像素=%d（帧 %s：%s）"
                  % (row_rect + (p1, os.path.basename(p1_path) if p1_path else "-", vals)))
        else:
            check("%s：P1 像素判据：row-0 矩形内暗像素 >= 40（那一行真的画上屏）" % args.expect, False,
                  "（没有 [RECYCLE64] row idx=0 行，量不了）")

        # ==================== 收尾：杀 VM + 禁止项 + 宿主机独立解析 ====================
        log = vm.log()
        vm.close()
        vm = None
        forbid(args.expect, log)
        if args.expect == "off":
            check("off：整份日志没有任何 [VOL64] info 行（op=3 通道关掉 -> 不打内核 info 打点）",
                  "[VOL64] info" not in log, "count=%d" % log.count("[VOL64] info"))
            check("off：整份日志没有任何 [DIR64P] page 行（56 号通道关掉 -> 不打内核页打点）",
                  "[DIR64P] page" not in log, "count=%d" % log.count("[DIR64P] page"))

        print("=== 阶段 5：宿主机独立解析临时 disk0（不经内核、不启 QEMU）===")
        blob = host_read_vol(disk0, MARK_PATH)
        check("宿主：%s 存在且字节 == %r（ring-3 真落盘在系统卷 /Recycle 里）" % (MARK_PATH, MARK_TEXT),
              blob == MARK_TEXT, "got=%r（%s B）" % (blob, "None" if blob is None else len(blob)))
        blob2 = host_read_vol_utf8(disk0, CJK_FILE)
        if args.expect == "on":
            check("宿主：%s 存在且字节 == %r（UTF-8 路径真落盘；UTF-8 名字段走 entries_utf8，"
                  "vol_read 的同路径结果仅作对照）" % (CJK_FILE, CJK_TEXT), blob2 == CJK_TEXT,
                  "got=%r（%s B）；vol_read(同路径)=%r（TP._rec_name 只解 ASCII -> 看不到 ep新建 这一段）"
                  % (blob2, "None" if blob2 is None else len(blob2), host_read_vol(disk0, CJK_FILE)))
        else:
            check("宿主：%s 不存在（utf-8 路径回读返回 None —— 反向对照里 fd64 写从未发生）" % CJK_FILE,
                  blob2 is None, "got=%r" % (blob2,))

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[ep56] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    npass = sum(1 for _, ok in checks if ok)
    total = len(checks)
    passed = bool(state["ok"]) and total > 0 and npass == total
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if passed else "FAIL", total, npass, total - npass))
    for nm, ok in checks:
        if not ok:
            print("  FAIL: %s" % nm)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
