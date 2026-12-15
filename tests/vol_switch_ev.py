#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/vol_switch_ev.py - 卷切换通道（自有 int 0x80 号 55 vol）验收

被验对象（kernel/syscall64.cpp 的 case 55 / sc64_volume64 + kernel/syscall64.h 的「卷切换 ABI（55）」段）：
  "卷切换通道" = 第二十九批（无切卷 syscall）的公共前置：让 ring-3（回收站应用 / explorer）能读到当前卷、
  切当前卷、列出可浏览卷 —— 不必再靠内核终端 `vol D:` 才能换盘。
       int 0x80: rax=55, rdi=op, rsi=a2, rdx=a3
       op=0 current()         -> 当前卷的盘符字母 as int（67 = 'C'）；没有可浏览卷 -> 0
       op=1 switch(letter)    -> 0 成功；-2 ENOENT（没这个盘符 / 不可浏览 / 激活失败）；-22 EINVAL（不是字母）
       op=2 list(out_va, cap) -> >= 0 = 可浏览卷**总数** n；写 min(n,cap) 个盘符字母字节（cap ∈ 1..32）；
                                 -22 EINVAL cap==0 或 >32；-14 EFAULT 指针不合法
       其它 op                -> -22 EINVAL
  内核打点（格式冻结，本脚本按它 grep）：
       [VOL64] current letter=<C|-> code=<n>
       [VOL64] switch letter=<L> rc=<0|-2>
       [VOL64] list n=<n> cap=<cap> letters=<C,D|->
       [DRV64] activate letter=D: fatvol=0 disk=1 lba=… ok        （drive64 既有打点：切卷成功）
       [DRV64] activate letter=<L>: … FAILED reason=…             （切卷失败）
       [SYSCALL] deny nr=55 arg=<16 位大写零补 hex>                （参数非法 **或** 通道被关）
  通道被关（反向对照镜像 `#define VOL64_CHANNEL 0`）：case 55 直接 -38（-ENOSYS），**只**打
  `[SYSCALL] deny nr=55 arg=<op>` —— 整份日志**没有**任何 `[VOL64]` 行。
  ★ 55 号**不是** enosys 号：两种模式下都不许出现 `[SYSCALL] enosys nr=55`。

探针（不在出厂镜像里，**由本脚本注入临时盘副本**）：
  user/apps/volprobe.c -> build64/volprobe（build64.sh 只产产物，不进系统卷、不进内核）。
  注入方式 = tests/recycle_virt_ev.py:179-218 的同一条路：tools/tcc_pack_win.py 的 VolumeEdit，
  只改**临时盘副本**的主分区（PART_MAIN_LBA=32584，make_shellvol.SECTOR=512）：
  put("/bin/volprobe", data, mode=0o755) —— 卷内落点经 vol_alias 映射到 /usr/bin/volprobe。
  启动：桌面 -> 开始菜单 1 = 终端（[APP] term opened）-> 敲 `run /bin/volprobe [L1 [L2]]`
        （内核终端 cmd=run 带 argv -> term_run_redir64 -> proc64_start_elf64_argv64；
         子进程 printf 走 write(1) -> 内核控制台 -> 串口按行原子，原样出现 `VP55 …` 行）。
  探针串口输出（格式冻结）：
       VP55 cur rc=<rc> letter=<C|->          rc = op=0 的原始返回值（67='C', 68='D'；-38 = 通道被撤）
       VP55 list rc=<n> letters=<CD|->        rc = op=2（cap=8）的原始返回值；rc<=0 时字母列打 "-"
       VP55 recy rc=<rc>                      rc = dir_open("/Recycle") 的返回值（>=0 = 在当前卷上打开了）
       VP55 switch letter=<L> rc=<rc>         rc = op=1 的原始返回值
       VP55 marker rc=<fd> bytes=<n>          仅当**最后一次** /Recycle 打开成功：写 /Recycle/vp_mark.txt
                                              （12 B "volprobe-55\n"）
       VP55 done=0
  探针步骤顺序：(1) cur -> (1b) list cap=8 -> (2) 当前卷上的 /Recycle -> (3) 每个参数字母：switch(L) ->
  cur -> /Recycle -> (4) 最后一次 /Recycle 打得开就写标记文件 -> (5) done=0。

===================== ★ 为什么第二块盘（D:）必须是 FAT32 而不是 VimtuFS2 =====================
  这是本脚本的**关键夹具约束**（"当前卷 ≠ 系统卷"这件事的成立方式）：
   * 本机 `run /bin/volprobe` 是把 ELF 从**当前 vfs64 槽**读出来的（elf64 走 vfs64_read_at64 读当前槽）。
   * 如果 D: 是 VimtuFS2，`vol D:` / op=1 switch(D) 会走 vfs64_activate_slot64 把**当前 vfs 槽**切到 D: ，
     于是 C: 的 /bin/volprobe 就再也读不到了 —— `run` 直接装不上，整条链路没法验。
   * FAT32 卷是**可浏览**的（照常拿到盘符 D:，也进 op=0/op=2 的结果），但 fs64_activate64 对它
     **不碰 vfs64 的当前槽**（kernel/fs64.cpp：g_cur 指向 FAT 卷，fs64_current_vol64 直接返回 g_cur）——
     所以"当前卷 = D:"的同时 `run` 照样能从 C: 的 vfs 槽装 ELF。
   * 结论：第二块盘**必须**是宿主侧 Python 造的 MBR + 48MB FAT32（tests/fatread64_test.py 的 Fat32Builder，
     PART_LBA=2048 / PART_SECTORS=98304 / SPC=1 -> 簇数 96734 >= 65525 = 真 FAT32）。
     **不要把第二块盘换成 VimtuFS2**（那会让 --expect off 的 `run /bin/volprobe C` 根本跑不起来）。

===================== 两块盘（这是本测试的要点：当前卷 ≠ 系统卷）=====================
  disk0 = build64/sysdisk.img 的**临时副本** + 注入 /bin/volprobe（VolumeEdit，只改副本）
  disk1 = 宿主侧造的 MBR + FAT32（MBR 分区项 type=0x0C、start=PART_LBA、sectors=PART_SECTORS；
          整盘 = (PART_LBA+PART_SECTORS)*512 = 100352 扇区 ≈ 49 MB）
  QEMU 用 tests/fs_tree_test.qemu_args(qemu, [disk0, disk1], serial, port, name)（支持盘列表 -> index 0/1）。
  启动期断言（两种模式都有）：
      [DRV64] letter=C: disk=0 part=2 fs=VimtuFS2
      [DRV64] letter=D: disk=1 part=1 fs=FAT32
      登录 -> 桌面（[GUI64] ready）

===================== --expect on（VOL64_CHANNEL 1，boot 1 一次跑完，不重启）=====================
  A0  夹具：注入 /bin/volprobe 成功；disk1 造好
  A1  boot -> 登录 -> 桌面 + 两张盘符行（C: = disk0 part2 VimtuFS2；D: = disk1 part1 FAT32）
  A2  打开终端（开始菜单 1 = 终端 -> [APP] term opened）
  A3  敲 `run /bin/volprobe D C` -> 收尾见证 [TERM] run redir path=/bin/volprobe
      -> **按真实串口顺序**逐步核对（位置游标只往前走，内核行在探针行之前 —— 内核在 syscall 里先打点，
         探针 printf 返回后落盘）：
          [VOL64] current letter=C code=67      -> VP55 cur rc=67 letter=C
          [VOL64] list n=2 cap=8 letters=C,D    -> VP55 list rc=2 letters=CD
          VP55 recy rc=<>=0>                    （当前卷 C: 上 /Recycle 打得开）
          [DRV64] activate letter=D: … ok       -> [VOL64] switch letter=D rc=0 -> VP55 switch letter=D rc=0
          [VOL64] current letter=D code=68      -> VP55 cur rc=68 letter=D
          VP55 recy rc=-2                       （当前卷是 D: -> /Recycle 打不开：ring-3 路径只落当前卷）
          [DRV64] activate letter=C: … ok       -> [VOL64] switch letter=C rc=0 -> VP55 switch letter=C rc=0
          [VOL64] current letter=C code=67      -> VP55 cur rc=67 letter=C
          VP55 recy rc=<>=0>                    （切回 C: 后 /Recycle 又打得开）
          VP55 marker rc=<>=0> bytes=12 -> VP55 done=0
  A4  终端 `vol` 交叉核对（内核既有命令）：[VOL] list n=2 current=C:
  A5  minimize_all -> 双击桌面回收站图标 -> [APP] recycle opened
      -> [RECYCLE64] files why=open n=1 virt=0（ring-3 写的 vp_mark.txt 真成了 /Recycle 的一条）
      -> [RECYCLE64] row idx=0 x= y= w= h=
      -> **P1 像素判据**：截图（settle + 连拍 3 帧取最大），row-0 矩形内暗像素
         （max(r,g,b) < 200，monitor_ev.dark_pixels 口径）>= 40；实测数字打进 detail
  A6  杀 VM -> **宿主机独立解析**（不经内核、不启 QEMU）：临时 disk0 主分区按 VIMTUFS2 读
      /Recycle/vp_mark.txt，断言字节 == b"volprobe-55\n"
  全程禁止：PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=55

===================== --expect off（单变量反向对照：只 #define VOL64_CHANNEL 0）=====================
  O1  同一对盘启动 -> 登录 -> 桌面 -> 打开终端
  O2  终端 `vol D:`（内核既有命令，通道关掉也照常工作）-> [VOL] switch letter=D: + [DRV64] activate letter=D: … ok
      再 `vol` -> [VOL] list n=2 current=D:
  O3  `run /bin/volprobe C`（想用被撤掉的通道切回 C:）-> 收尾 [TERM] run redir path=/bin/volprobe
      顺序核对：deny arg=…0 -> VP55 cur rc=-38 letter=- ；deny arg=…2 -> VP55 list rc=-38 letters=- ；
                VP55 recy rc=-2 ；deny arg=…1 -> VP55 switch letter=C rc=-38 ；deny arg=…0 ->
                VP55 cur rc=-38 letter=- ；VP55 recy rc=-2 ；VP55 done=0
     整份日志：**没有** `VP55 marker`（没能写标记文件）；**没有** `[VOL64]`（通道关掉 -> 不打内核通道日志）
  O4  终端 `vol` 仍报 [VOL] list n=2 current=D:（切卷从未发生）
  O5  minimize_all -> 双击回收站 -> [APP] recycle opened -> [RECYCLE64] files why=open n=0 virt=0
      （文件从未创建）且 open 之后**没有** [RECYCLE64] row idx= 行
  O6  杀 VM -> 宿主机独立解析：临时 disk0 上 /Recycle/vp_mark.txt **不存在**（vol_read 返回 None）
  全程禁止：PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=55

===================== 纪律（下一个接手的 agent 别改这些）=====================
  * 期望串照任务书/内核与探针代码原样抄，一个字符都不改（大小写 / 空格 / `-` / `,`）。
  * 日志一律 wait_log / wait_re 轮询，不用固定 sleep 去猜；settle_quiet 只用于截图前等日志安静（有界）。
  * 仓库里的 build64/sysdisk.img **只读**：先 copy 到临时目录、注入只打临时副本（绝不改共享产物）。
  * 结束（含异常）一定把 QEMU 杀掉（Vm.close -> fs_tree_test.kill）。
  * 判据可诊断：每条 check 把命中的原始日志行 / 像素数字打出来。

复用（不另造一套）：
  tests/qemuhelp.py         : login_desktop / Monitor / read_log
  tests/fs_tree_test.py     : qemu_args（支持盘列表）/ free_port / kill
  tests/proc64_test.py      : find_qemu / q
  tests/explorer64_test.py  : park_cursor / move_px / single_click_at / double_click（鼠标累加器模型）
  tests/dragdrop64_test.py  : Mon（telnet 有界重连）/ wait_re
  tests/monitor_ev.py       : settle_quiet / shoot / dark_pixels（max(r,g,b) < 200 逐点口径）
                              Vm 的多盘版本照它的 Vm 抄进本文件（它只接单块盘）
  tests/fatread64_test.py   : Fat32Builder（宿主侧造第二块盘）
  tests/recycle_virt_ev.py  : inject_probe / host_read_vol / type_cmd / open_terminal / minimize_all /
                              desk_items / goto_abs / desk_icon_hit / pixel_dark / boot_vm / host_load_pct
                              （逐行抄进来，保持本文件自足可读）
  tools/tcc_pack_win.py     : VolumeEdit（注入探针，与 sm_grid_expand_ev / recycle_virt_ev 同一条路）
  tools/vpm_pack_win.py     : vol_read（宿主机**独立**解析卷内文件）

用法：py -3 tests/vol_switch_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/volprobe 这种"跑不了"）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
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

import qemuhelp as qh              # noqa: E402  登录手势 / read_log
import proc64_test as p64          # noqa: E402  find_qemu / q
import explorer64_test as ex       # noqa: E402  鼠标注入（累加器模型）
import dragdrop64_test as dd       # noqa: E402  Mon（telnet 有界重连）/ wait_re
import monitor_ev as mev           # noqa: E402  settle_quiet / shoot / dark_pixels
import fs_tree_test as fst         # noqa: E402  qemu_args / free_port / kill
import fatread64_test as fat       # noqa: E402  Fat32Builder（宿主侧造 FAT32 第二块盘）

SECTOR = 512
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
VOLPROBE = os.path.join(ROOT, "build64", "volprobe")
PROBE_GUEST_PATH = "/bin/volprobe"

MARK_PATH = "/Recycle/vp_mark.txt"
MARK_TEXT = b"volprobe-55\n"

FORBIDDEN = ("PANIC", "TRIPLE FAULT")

# ---- on 模式的**串口顺序**表：(名字, 正则, 谓词|None) -----------------------------------
# 顺序为什么是「内核行在前、探针行在后」：内核在 syscall 里先打 [VOL64]/[DRV64] 行（dbg64 同步写串口），
# 探针的 printf 是 syscall 返回之后才 write(1) 落盘的（user/lib/stdio.c：printf 返回前 flush）。
ON_SEQ = [
    ("内核打点 [VOL64] current letter=C code=67（第 1 次 cur）",
     r"\[VOL64\] current letter=C code=67\b", None),
    ("探针 VP55 cur rc=67 letter=C",
     r"VP55 cur rc=67 letter=C\b", None),
    ("内核打点 [VOL64] list n=2 cap=8 letters=C,D",
     r"\[VOL64\] list n=2 cap=8 letters=C,D\b", None),
    ("探针 VP55 list rc=2 letters=CD",
     r"VP55 list rc=2 letters=CD\b", None),
    ("当前卷 C: 上 /Recycle 打得开（VP55 recy rc>=0）",
     r"VP55 recy rc=(\d+)", lambda m: int(m.group(1)) >= 0),
    ("切到 D:：drive64 既有打点 [DRV64] activate letter=D: … ok",
     r"\[DRV64\] activate letter=D: .*\bok\b", None),
    ("内核打点 [VOL64] switch letter=D rc=0",
     r"\[VOL64\] switch letter=D rc=0\b", None),
    ("探针 VP55 switch letter=D rc=0",
     r"VP55 switch letter=D rc=0\b", None),
    ("内核打点 [VOL64] current letter=D code=68",
     r"\[VOL64\] current letter=D code=68\b", None),
    ("探针 VP55 cur rc=68 letter=D",
     r"VP55 cur rc=68 letter=D\b", None),
    ("当前卷是 D: -> /Recycle 打不开（VP55 recy rc=-2）",
     r"VP55 recy rc=-2\b", None),
    ("切回 C:：drive64 既有打点 [DRV64] activate letter=C: … ok",
     r"\[DRV64\] activate letter=C: .*\bok\b", None),
    ("内核打点 [VOL64] switch letter=C rc=0",
     r"\[VOL64\] switch letter=C rc=0\b", None),
    ("探针 VP55 switch letter=C rc=0",
     r"VP55 switch letter=C rc=0\b", None),
    ("内核打点 [VOL64] current letter=C code=67（第 2 次 cur）",
     r"\[VOL64\] current letter=C code=67\b", None),
    ("探针 VP55 cur rc=67 letter=C（第 2 次）",
     r"VP55 cur rc=67 letter=C\b", None),
    ("切回 C: 后 /Recycle 又打得开（VP55 recy rc>=0，第 2 次）",
     r"VP55 recy rc=(\d+)", lambda m: int(m.group(1)) >= 0),
    ("标记文件写成功（VP55 marker rc>=0 bytes=12）",
     r"VP55 marker rc=(\d+) bytes=(\d+)",
     lambda m: int(m.group(1)) >= 0 and int(m.group(2)) == 12),
    ("探针收尾 VP55 done=0",
     r"VP55 done=0\b", None),
]

# ---- off 模式的**串口顺序**表（通道被撤：每次 55 号调用都是 deny(arg=op) + -38 ENOSYS）----
OFF_SEQ = [
    ("op=0 被拒：[SYSCALL] deny nr=55 arg=0000000000000000",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000000\b", None),
    ("探针 VP55 cur rc=-38 letter=-（通道被撤 -> -ENOSYS）",
     r"VP55 cur rc=-38 letter=-(?=\r|\n|$)", None),
    ("op=2 被拒：[SYSCALL] deny nr=55 arg=0000000000000002",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000002\b", None),
    ("探针 VP55 list rc=-38 letters=-（rc<=0 时字母列打 '-'）",
     r"VP55 list rc=-38 letters=-(?=\r|\n|$)", None),
    ("当前卷是 FAT 的 D: -> /Recycle 打不开（VP55 recy rc=-2）",
     r"VP55 recy rc=-2\b", None),
    ("op=1 被拒：[SYSCALL] deny nr=55 arg=0000000000000001",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000001\b", None),
    ("探针 VP55 switch letter=C rc=-38（切卷从未发生）",
     r"VP55 switch letter=C rc=-38\b", None),
    ("op=0 再次被拒：[SYSCALL] deny nr=55 arg=0000000000000000",
     r"\[SYSCALL\] deny nr=55 arg=0000000000000000\b", None),
    ("探针 VP55 cur rc=-38 letter=-（第 2 次）",
     r"VP55 cur rc=-38 letter=-(?=\r|\n|$)", None),
    ("/Recycle 还是打不开（VP55 recy rc=-2，第 2 次）",
     r"VP55 recy rc=-2\b", None),
    ("探针收尾 VP55 done=0",
     r"VP55 done=0\b", None),
]


# ================================================================ 夹具：探针注入 / 宿主机回读
def inject_probe(disk_path):
    """把 build64/volprobe 注入**临时盘副本**的主分区卷内 /bin/volprobe（mode 0755）。

    与 tests/recycle_virt_ev.py:179 的 inject_probe 同一条路：tools/tcc_pack_win.py 的 VolumeEdit，
    只改主分区那一段字节（PART_MAIN_LBA=32584，make_shellvol.SECTOR=512）。
    卷内落点经 tools/vol_alias.py 映射：/bin/volprobe -> /usr/bin/volprobe（内核 kPathAlias 认）。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "tccpack", os.path.join(ROOT, "tools", "tcc_pack_win.py"))
        TP = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(TP)

        base = MS.PART_MAIN_LBA * MS.SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[vol55] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(VOLPROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[vol55] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[vol55] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/volprobe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[vol55] 注入失败：%s" % e)
        return False


def make_fat32_disk(path):
    """宿主侧造第二块盘（**D:**）：MBR + 48MB 真 FAT32 —— 照 tests/fatread64_test.py:222-320 的 make_lfn_disk。

    ★ 为什么是 FAT32 不是 VimtuFS2：见文件头「为什么第二块盘（D:）必须是 FAT32」。一句话：
      VimtuFS2 的 D: 会切走 vfs64 的当前槽 -> `run /bin/volprobe` 再也装不上 C: 的 ELF；
      FAT32 卷可浏览（拿到 D:）但 fs64_activate64 不碰 vfs 槽 -> run 照样能用。
    几何：PART_LBA=2048 / PART_SECTORS=98304（48MB）/ SPC=1 -> clusters=96734 >= 65525（真 FAT32）。
    整盘 = (PART_LBA + PART_SECTORS) * 512 = 100352 扇区 ≈ 49MB（末尾就到分区尾，够用又不浪费）。
    """
    dev = fat.Fat32Builder(fat.PART_LBA, fat.PART_SECTORS, fat.SPC)
    root = dev.alloc(1)                         # 簇 2 = 根目录
    payload = b"volswitch-ev: FAT32 D: data\n"
    c = dev.alloc(1)
    dev.write_cluster(c, payload)
    dev.write_cluster(root, dev.dir_entry("VOLDSK.TXT", b"VOLDSK  TXT", 0x20, c, len(payload)))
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


def host_read_vol(img, path):
    """宿主机用**独立解析器**把卷内文件读回（tools/vpm_pack_win.py 的 vol_read）。

    为什么不用内核日志当"盘上证据"：那是自己验证自己。这里直接解析镜像主分区（PART_MAIN_LBA=32584），
    按 VIMTUFS2 的块链把文件字节读出来 —— 只有它变了才算真落盘。照 tests/recycle_virt_ev.py:221-240。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "vpw", os.path.join(ROOT, "tools", "vpm_pack_win.py"))
        vpw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(vpw)
        with open(img, "rb") as f:
            disk = f.read()
        vol = disk[MS.PART_MAIN_LBA * MS.SECTOR:]
        return vpw.vol_read(vol, path)
    except Exception as e:                                          # noqa: BLE001
        print("[vol55] 宿主机回读失败（%s）：%s" % (path, e))
        return None


# ================================================================ 小工具：日志
def pick_line(text, rx):
    """日志里第一条命中 rx 的原始行（没有就返回一句说明）—— 给 check 的 detail 用。"""
    m = re.search(rx, text)
    return m.group(0) if m else "（没找到 /%s/）" % rx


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


# ================================================================ 桌面 / 鼠标 / 键盘（照 recycle_virt_ev）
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


def probe_run(vm, mon, args, timeout=60, per_key=0.12):
    """在终端里敲 `run /bin/volprobe <args>`，等命令收尾后返回本段日志。

    收尾标志 = `[TERM] run redir path=/bin/volprobe`（term_run_redir64 在子进程退出后打的那一行，
    kernel/terminal64.cpp:4651 —— 它出现 = 终端又空闲了，可以敲下一条）。
    """
    since = len(vm.log())
    type_cmd(mon, "run /bin/volprobe " + args, per_key=per_key)
    finished = vm.wait_log("[TERM] run redir path=/bin/volprobe", timeout, since)
    seg = vm.log()[since:]
    ma = re.search(r"\[TERM\] run argv path=/bin/volprobe[^\r\n]*", seg)
    return {"argv": ma.group(0) if ma else "", "finished": finished, "seg": seg, "since": since}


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
    ap = argparse.ArgumentParser(description="卷切换通道（自有 ABI 55 vol）验收")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 通道在（kernel/syscall64.cpp 的 VOL64_CHANNEL 1）；"
                         "off = 单变量反向对照（VOL64_CHANNEL 0）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    print("=== vol_switch_ev：卷切换通道（自有 ABI 55 vol）验收（--expect %s）===" % args.expect)
    print("[vol55] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % host_load_pct())

    # ★ 缺探针 = 跑不了：清清楚说一句 + FAIL，绝不抛 traceback
    if not os.path.isfile(VOLPROBE):
        print("[vol55] 缺少探针产物：%s" % VOLPROBE)
        print("[vol55] 它由 `bash build64.sh` 产出（user/apps/volprobe.c -> build64/volprobe），"
              "不随出厂镜像交付 —— 本脚本会把它注入临时盘副本的 %s" % PROBE_GUEST_PATH)
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[vol55] 探针：%s（%d B）；系统盘：%s" % (VOLPROBE, os.path.getsize(VOLPROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_vol55_")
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
        check("%s：不得出现 [SYSCALL] enosys nr=55（55 号不是 enosys 号）" % tag,
              "[SYSCALL] enosys nr=55" not in log)

    vm = None
    try:
        # ==================== 阶段 0：夹具（两块临时盘副本）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 volprobe；disk1 = 宿主侧造的 MBR+FAT32）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)             # ★ 副本：绝不写脏共享产物
        print("[vol55] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        inj_ok = inject_probe(disk0)
        check("夹具：build64/volprobe 注入临时盘副本的 %s（mode 0755）" % PROBE_GUEST_PATH, inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        disk1 = os.path.join(tmp, "disk1.img")
        fi = make_fat32_disk(disk1)
        ok_fat = os.path.isfile(disk1) and fi["clusters"] >= 65525
        check("夹具：disk1 = MBR + 48MB FAT32（%d B；clusters=%d >= 65525；spc=%d；不是 VimtuFS2 —— "
              "FAT32 不碰 vfs 槽，run 才能在当前卷=D: 时照常装 C: 的 ELF）"
              % (fi["bytes"], fi["clusters"], fi["spc"]), ok_fat)
        if not ok_fat:
            raise RuntimeError("disk1 造盘失败（clusters=%d）" % fi["clusters"])

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0 + disk1）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = boot_vm(qemu, [disk0, disk1], serial, "Vimtu64-vol55", args.timeout)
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
            # ==================== on：run /bin/volprobe D C ====================
            print("=== 阶段 3[on]：终端敲 `run /bin/volprobe D C`（切 D: -> 回 C:）===")
            r = probe_run(vm, mon, "D C", timeout=60)
            check("on：探针跑完（[TERM] run redir path=/bin/volprobe）", r["finished"],
                  "argv=%s；seg=%d B" % (r["argv"] if r["argv"] else "（没有 [TERM] run argv 行）",
                                         len(r["seg"])))
            seq_scan(check, "on", r["seg"], ON_SEQ)

            # ---------- `vol` 交叉核对（内核既有命令；n=2 = 两张可浏览卷 C: + D:） ----------
            print("=== 阶段 4[on]：终端 `vol` 交叉核对 ===")
            since = len(vm.log())
            type_cmd(mon, "vol")
            m_vol = dd.wait_re(vm, r"\[VOL\] list n=2 current=C:", 20, since)
            check("on：终端 `vol` -> [VOL] list n=2 current=C:（内核既有 vol 命令交叉核对）",
                  m_vol is not None, m_vol.group(0) if m_vol else "（缺行；本段 %d B）"
                  % (len(vm.log()) - since))

            # ---------- 回收站窗口（ring-3 写的 vp_mark.txt 成了真条目）+ P1 像素 ----------
            print("=== 阶段 5[on]：minimize_all -> 双击桌面回收站图标 -> 窗口 + P1 像素判据 ===")
            opened, since, rec, n_hot = open_recycle_window(vm, mon)
            check("on：最小化全部窗口（[UI] hotkey ctrl+shift+w minimize 命中 %d 次）" % n_hot,
                  n_hot >= 1)
            check("on：双击桌面回收站图标 -> 回收站窗口打开（[APP] recycle opened）", opened,
                  "回收站桌面项=%s" % (rec,))
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=1 virt=0", 20, since) \
                if opened else None
            check("on：回收站看见 ring-3 写的真文件（[RECYCLE64] files why=open n=1 virt=0）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
            m_r = dd.wait_re(vm, r"\[RECYCLE64\] row idx=0 x=(\d+) y=(\d+) w=(\d+) h=(\d+)", 15, since) \
                if opened else None
            check("on：回收站第 0 行几何（[RECYCLE64] row idx=0 x= y= w= h=）",
                  m_r is not None, m_r.group(0) if m_r else "（缺行）")
            if m_r is not None:
                row_rect = tuple(int(m_r.group(i)) for i in (1, 2, 3, 4))
                p1, p1_path, vals = pixel_dark(vm, mon, tmp, "p1", row_rect)
                check("on：P1 像素判据：row-0 矩形内暗像素 >= 40（那一行真的画上屏）", p1 >= 40,
                      "行矩形 x=%d y=%d w=%d h=%d；暗像素=%d（帧 %s：%s）"
                      % (row_rect + (p1, os.path.basename(p1_path) if p1_path else "-", vals)))
            else:
                check("on：P1 像素判据：row-0 矩形内暗像素 >= 40（那一行真的画上屏）", False,
                      "（没有 [RECYCLE64] row idx=0 行，量不了）")

        else:
            # ==================== off：vol D: -> run /bin/volprobe C ====================
            print("=== 阶段 3[off]：终端 `vol D:`（内核既有命令，通道撤掉也照常工作）===")
            since = len(vm.log())
            type_cmd(mon, "vol D:")
            m_sw = dd.wait_re(vm, r"\[VOL\] switch letter=D:", 20, since)
            check("off：终端 `vol D:` 切到 D:（[VOL] switch letter=D:）",
                  m_sw is not None, m_sw.group(0) if m_sw else "（缺行）")
            m_ac = dd.wait_re(vm, r"\[DRV64\] activate letter=D: .*\bok\b", 10, since)
            check("off：切卷走 drive64 既有路径（[DRV64] activate letter=D: … ok）",
                  m_ac is not None, m_ac.group(0) if m_ac else "（缺行）")
            since = len(vm.log())
            type_cmd(mon, "vol")
            m_ls = dd.wait_re(vm, r"\[VOL\] list n=2 current=D:", 20, since)
            check("off：终端 `vol` -> [VOL] list n=2 current=D:（当前卷已是 FAT32 的 D:）",
                  m_ls is not None, m_ls.group(0) if m_ls else "（缺行；本段 %d B）"
                  % (len(vm.log()) - since))

            print("=== 阶段 4[off]：终端敲 `run /bin/volprobe C`（通道被撤 -> -38 ENOSYS）===")
            r = probe_run(vm, mon, "C", timeout=60)
            check("off：探针跑完（[TERM] run redir path=/bin/volprobe）", r["finished"],
                  "argv=%s；seg=%d B" % (r["argv"] if r["argv"] else "（没有 [TERM] run argv 行）",
                                         len(r["seg"])))
            seq_scan(check, "off", r["seg"], OFF_SEQ)

            print("=== 阶段 5[off]：终端 `vol`（当前卷必须还是 D:）===")
            since = len(vm.log())
            type_cmd(mon, "vol")
            m_ls2 = dd.wait_re(vm, r"\[VOL\] list n=2 current=D:", 20, since)
            check("off：终端 `vol` 仍报 [VOL] list n=2 current=D:（切卷从未发生）",
                  m_ls2 is not None, m_ls2.group(0) if m_ls2 else "（缺行；本段 %d B）"
                  % (len(vm.log()) - since))

            print("=== 阶段 6[off]：minimize_all -> 双击桌面回收站图标（窗口里必须 0 行）===")
            opened, since, rec, n_hot = open_recycle_window(vm, mon)
            check("off：最小化全部窗口（[UI] hotkey ctrl+shift+w minimize 命中 %d 次）" % n_hot,
                  n_hot >= 1)
            check("off：双击桌面回收站图标 -> 回收站窗口打开（[APP] recycle opened）", opened,
                  "回收站桌面项=%s" % (rec,))
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=0", 20, since) \
                if opened else None
            check("off：回收站为空（[RECYCLE64] files why=open n=0 virt=0；文件从未创建）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
            n_rows = len(re.findall(r"\[RECYCLE64\] row idx=", vm.log()[since:]))
            check("off：open 之后没有 [RECYCLE64] row idx= 行（窗口里 0 行）", n_rows == 0,
                  "row 行数=%d" % n_rows)

        # ==================== 收尾：杀 VM + 禁止项 + 宿主机独立解析 ====================
        log = vm.log()
        vm.close()
        vm = None
        forbid("boot", log)
        if args.expect == "off":
            check("off：整份日志没有 VP55 marker 行（没能写标记文件）",
                  "VP55 marker" not in log,
                  "count=%d" % log.count("VP55 marker"))
            check("off：整份日志没有任何 [VOL64] 行（通道关掉 -> 不打内核通道日志）",
                  "[VOL64]" not in log,
                  "count=%d" % log.count("[VOL64]"))

        print("=== 阶段 7：宿主机独立解析临时 disk0（不经内核、不启 QEMU）===")
        blob = host_read_vol(disk0, MARK_PATH)
        if args.expect == "on":
            check("宿主：%s 存在且字节 == %r（ring-3 真落盘在系统卷 /Recycle 里）"
                  % (MARK_PATH, MARK_TEXT), blob == MARK_TEXT,
                  "got=%r（%s B）" % (blob, "None" if blob is None else len(blob)))
        else:
            check("宿主：%s 不存在（vol_read 返回 None —— ring-3 的写从未发生）" % MARK_PATH,
                  blob is None, "got=%r" % (blob,))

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
            print("[vol55] --keep：保留临时目录 %s" % tmp)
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
