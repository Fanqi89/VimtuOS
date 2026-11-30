#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/inject_home.py —— 往 sysdisk.img 里注入 /etc/browser.home（零键盘验收入口）

为什么需要它（v0.12.17）：
  验收发现 QEMU `sendkey` 在 1 fps 的 GUI 下**不可靠** —— 同一条 21 字符的 URL 在实机上出现过
  0/21、7/21、14/21、21/21 四种结果。拿键盘当验收入口，时间全烧在夹具上。
  浏览器（v0.12.17）改成"无参数启动时读 /etc/browser.home 当首页"，于是验收只需要**写一个文件**。

用法：
  py -3 tools/inject_home.py <disk.img> <url>
  py -3 tools/inject_home.py build64/sysdisk.img http://10.0.2.2:8765/
  py -3 tools/inject_home.py --self-test            # 只跑离线自检（造卷 -> 注入 -> 独立读回）

约定：
  * 磁盘镜像 = MBR + 主分区（VimtuFS2 卷，起始 LBA = make_shellvol.PART_MAIN_LBA）；
  * 卷几何（bmn / inode 区起点 / 数据区起点）以**超级块为准**，注入前会与 make_shellvol 的
    Volume(total) 算出来的几何逐个比对，不一致就报错退出（绝不猜着写）；
  * 文件已存在时：长度不增就**原地覆盖**（不新建 inode，幂等）；否则报错（宁可失败也不做
    "悄悄换 inode 让旧文件变成垃圾块"这种事）。
"""
import argparse
import io
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import make_shellvol as MS                              # noqa: E402

SECTOR = MS.SECTOR
NAME = "browser.home"
PARENT = None                                           # /etc 的 inode 号，运行时再找


def sb_u32(img, off):
    return struct.unpack_from("<I", img, off)[0]


def vol_geometry(img):
    """从卷镜像的超级块读几何（只读 [0,64) 那一段）。"""
    if img[0:8] != b"VIMTUFS2":
        raise SystemExit("不是 VimtuFS2 卷（magic=%r）" % (img[0:8],))
    return {
        "version": sb_u32(img, MS.VFS_O_VERSION if hasattr(MS, "VFS_O_VERSION") else 8),
        "total": sb_u32(img, 20),
        "root": sb_u32(img, 24),
        "bitmap": sb_u32(img, 28),
        "bmn": sb_u32(img, 32),
        "inode_start": sb_u32(img, 36),
        "inodes": sb_u32(img, 40),
        "inode_bytes": sb_u32(img, 44),
        "data_start": sb_u32(img, 48),
        "data_blocks": sb_u32(img, 52),
    }


def check_geometry(vol, g):
    """Volume(total) 算出来的布局必须与超级块完全一致，否则拒绝写（避免写坏别人的卷）。"""
    bad = []
    if vol.bmn != g["bmn"]:
        bad.append("bmn %d != %d" % (vol.bmn, g["bmn"]))
    if vol.inode_start != g["inode_start"]:
        bad.append("inode_start %d != %d" % (vol.inode_start, g["inode_start"]))
    if vol.inodes != g["inodes"]:
        bad.append("inodes %d != %d" % (vol.inodes, g["inodes"]))
    if vol.data_start != g["data_start"]:
        bad.append("data_start %d != %d" % (vol.data_start, g["data_start"]))
    if bad:
        raise SystemExit("卷几何与超级块不一致，拒绝写入：%s" % "; ".join(bad))


def find_dir(vol, name, parent_ino):
    """在目录 parent_ino 下找子目录 name，返回 inode 号或 None。"""
    for i in range(vol.inodes):
        o = vol.inode_start * SECTOR + i * MS.VFS_INODE_BYTES
        if vol.buf[o] != 2:                             # 2 = 目录
            continue
        nl = vol.buf[o + 1]
        if nl == 0:
            continue
        if struct.unpack_from("<I", vol.buf, o + 28)[0] != parent_ino:
            continue
        if bytes(vol.buf[o + 40:o + 40 + nl]).decode("utf-8", "replace") == name:
            return i
    return None


def find_file_inode(vol, name, parent_ino):
    for i in range(vol.inodes):
        o = vol.inode_start * SECTOR + i * MS.VFS_INODE_BYTES
        if vol.buf[o] != 1:                             # 1 = 普通文件
            continue
        nl = vol.buf[o + 1]
        if nl == 0:
            continue
        if struct.unpack_from("<I", vol.buf, o + 28)[0] != parent_ino:
            continue
        if bytes(vol.buf[o + 40:o + 40 + nl]).decode("utf-8", "replace") == name:
            return i
    return None


def inject(disk_bytes, url):
    """把 /etc/browser.home 写进**磁盘镜像的卷部分**，返回 (新镜像字节, 说明)。"""
    part = MS.PART_MAIN_LBA * SECTOR
    if len(disk_bytes) <= part:
        raise SystemExit("镜像太短，找不到主分区（len=%d, part@%d）" % (len(disk_bytes), part))
    vol_bytes = disk_bytes[part:]
    g = vol_geometry(vol_bytes)
    vol = MS.Volume(g["total"])
    check_geometry(vol, g)
    vol.load(vol_bytes)

    etc = find_dir(vol, "etc", g["root"])
    if etc is None:
        raise SystemExit("卷里没有 /etc（根目录下找不到）")

    data = (url.strip() + "\n").encode("utf-8")
    ino = find_file_inode(vol, NAME, etc)
    if ino is not None:
        # 原地覆盖：长度不增才允许，且必须逐块写回（不新建 inode / 不挪块）
        o = vol.inode_start * SECTOR + ino * MS.VFS_INODE_BYTES
        old_size = struct.unpack_from("<I", vol.buf, o + 4)[0]
        if len(data) > old_size:
            raise SystemExit("/etc/%s 已存在且更长（%d > %d）：拒绝原地扩写，请先删掉再注入"
                             % (NAME, len(data), old_size))
        chain = []
        for k in range(4):
            chain.append(struct.unpack_from("<I", vol.buf, o + 8 + 4 * k)[0])
        ind = struct.unpack_from("<I", vol.buf, o + 24)[0]
        if ind:
            for k in range(MS.VFS_INDIRECT_PTRS):
                chain.append(struct.unpack_from("<I", vol.buf, ind * SECTOR + 4 * k)[0])
        written = 0
        for blk in chain:
            if written >= len(data):
                break
            n = min(SECTOR, len(data) - written)
            vol.buf[blk * SECTOR:blk * SECTOR + n] = data[written:written + n]
            if n < SECTOR:
                vol.buf[blk * SECTOR + n:blk * SECTOR + SECTOR] = b"\x00" * (SECTOR - n)
            written += n
        if written < len(data):
            raise SystemExit("块链不够写（只有 %d 字节可写）" % written)
        struct.pack_into("<I", vol.buf, o + 4, len(data))
        struct.pack_into("<I", vol.buf, o + 124, MS._crc32(bytes(vol.buf[o:o + 124])))
        note = "覆盖 /etc/%s（原地，%d B）" % (NAME, len(data))
    else:
        vol.write_file(NAME, data, etc, 0, 0, 0o644)
        note = "新建 /etc/%s（%d B）" % (NAME, len(data))

    vol.finish()
    out = bytearray(disk_bytes)
    out[part:part + len(vol.buf)] = vol.buf
    return bytes(out), note


def readback(disk_bytes, url):
    """独立读回：不信任写入端，重新解析一遍文件内容。"""
    part = MS.PART_MAIN_LBA * SECTOR
    img = disk_bytes[part:]
    g = vol_geometry(img)
    vol = MS.Volume(g["total"])
    check_geometry(vol, g)
    vol.load(img)
    etc = find_dir(vol, "etc", g["root"])
    ino = find_file_inode(vol, NAME, etc) if etc is not None else None
    if ino is None:
        return None
    o = vol.inode_start * SECTOR + ino * MS.VFS_INODE_BYTES
    size = struct.unpack_from("<I", vol.buf, o + 4)[0]
    chain = [struct.unpack_from("<I", vol.buf, o + 8 + 4 * k)[0] for k in range(4)]
    ind = struct.unpack_from("<I", vol.buf, o + 24)[0]
    if ind:
        chain += [struct.unpack_from("<I", vol.buf, ind * SECTOR + 4 * k)[0]
                  for k in range(MS.VFS_INDIRECT_PTRS)]
    out = bytearray()
    for blk in chain:
        if len(out) >= size or blk == 0:
            break
        out += vol.buf[blk * SECTOR:blk * SECTOR + SECTOR]
    return bytes(out[:size])


def self_test():
    """离线自检：造一块带 /etc 的卷 -> 注入 -> 原地再注入一次（幂等） -> 独立读回比对。"""
    print("[self-test] 造卷 ...")
    total = MS.plan_total_sectors(64)
    vol = MS.Volume(total)
    etc = vol.mkdir("etc", 0, 0, 0, 0o755)
    vol.finish()
    # 自检用的是**磁盘镜像**（MBR + 主分区），不是裸卷：前面填零到 PART_MAIN_LBA
    img = b"\x00" * (MS.PART_MAIN_LBA * SECTOR) + bytes(vol.buf)

    url = "http://10.0.2.2:8765/"
    out, note1 = inject(img, url)
    print("  %s" % note1)
    got = readback(out, url)
    ok1 = got == (url + "\n").encode()
    print("  [%s] 独立读回内容一致：%r" % ("PASS" if ok1 else "FAIL", got))

    out2, note2 = inject(out, url)                      # 幂等：第二次必须原地覆盖且内容不变
    print("  %s" % note2)
    got2 = readback(out2, url)
    ok2 = got2 == (url + "\n").encode()
    print("  [%s] 二次注入后内容仍一致：%r" % ("PASS" if ok2 else "FAIL", got2))

    ok3 = readback(out2, url) != (url + "X\n").encode()
    print("  [%s] 反向对照：内容不等于一个近似串" % ("PASS" if ok3 else "FAIL"))
    return 0 if (ok1 and ok2 and ok3) else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("disk", nargs="?")
    ap.add_argument("url", nargs="?")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.disk or not args.url:
        ap.error("需要 <disk.img> <url>（或 --self-test）")
    with io.open(args.disk, "rb") as f:
        disk = f.read()
    out, note = inject(disk, args.url)
    got = readback(out, args.url)
    want = (args.url.strip() + "\n").encode()
    if got != want:
        print("FAIL 读回不一致：%r != %r" % (got, want))
        return 1
    with io.open(args.disk, "wb") as f:
        f.write(out)
    print("%s；独立读回 PASS（%d B）-> %s" % (note, len(out), args.disk))
    return 0


if __name__ == "__main__":
    sys.exit(main())
