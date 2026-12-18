#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/explorer_pack_win.py - ★ 第三十八批 P3：把 ring-3「我的电脑 / 资源管理器」装进系统卷

落点：
    /bin/explorer.elf          build64/explorer.elf（静态 ELF64 大映像，~385 KB；
                               `run /bin/explorer.elf` 直接跑）
    注意：explorer.elf **没有 64 KiB 门**——它的 PT_LOAD 全部落在 kernel/elf64.cpp 的
    "大映像"窗口 [USER64_MMAP_VA64=4GiB+576KiB, USER64_LOADER_BIG_TOP_VA64)（见
    user/apps/explorer64.ld），所以别在这里加任何 64 KiB 尺寸断言。

为什么插在卷链的这个位置：
    卷链是"卷进卷出"（... -> drvvol -> payload_embed -> system.img；
    viewer_pack_win.py 读 peinfovol.img 写 viewervol.img）。
    本步接在 viewer 之后：输入 --vol-in build64/viewervol.img
                            -> 输出 build64/explorervol.img
                            -> 再重拼一次 sysdisk.img（--system build64/system.img
                               --disk build64/sysdisk.img），于是**后面所有步骤都不用改**；
    下一环（tls_pack_win.py）的 TLS_VOL_IN 改用 build64/explorervol.img 即可。
    这是这条链上最不容易出错的插入点——与 tools/viewer_pack_win.py 的做法完全一致。

用法：
    py -3 tools/explorer_pack_win.py --vol-in build64/viewervol.img --vol-out build64/explorervol.img \\
          --explorer build64/explorer.elf \\
          [--system build64/system.img --disk build64/sysdisk.img]
退出码：0 = 成功（含逐字节回读自检）；1 = 自检失败；2 = 参数/输入问题。
"""
import argparse
import importlib.util
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SECTOR = 512

EXPLORER_VOL = "/bin/explorer.elf"


def _load_tcc_pack():
    path = os.path.join(HERE, "tcc_pack_win.py")
    spec = importlib.util.spec_from_file_location("tcc_pack_win", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TP = _load_tcc_pack()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vol-in", required=True, help="输入卷镜像（viewer_pack_win.py 的 viewervol.img）")
    ap.add_argument("--vol-out", required=True, help="输出卷镜像")
    ap.add_argument("--explorer", required=True, help="build64/explorer.elf -> /bin/explorer.elf")
    ap.add_argument("--system", default=None, help="build64/system.img（重拼演示盘时给）")
    ap.add_argument("--disk", default=None, help="输出完整演示盘")
    ap.add_argument("--target-sectors", type=int, default=TP.SV.DEFAULT_TARGET_SECTORS)
    args = ap.parse_args()

    if not os.path.exists(args.explorer):
        sys.stderr.write("找不到 %s（先跑 bash user/apps/build_explorer.sh）\n" % args.explorer)
        return 2
    ex = open(args.explorer, "rb").read()
    if ex[:4] != b"\x7fELF":
        sys.stderr.write("/bin/explorer.elf 不是 ELF：%d B\n" % len(ex))
        return 2

    if not os.path.exists(args.vol_in):
        sys.stderr.write("找不到输入卷 %s\n" % args.vol_in)
        return 2
    img = open(args.vol_in, "rb").read()
    if img[0:8] != b"VIMTUFS2":
        sys.stderr.write("输入不是 VimtuFS2 卷：%s\n" % args.vol_in)
        return 2
    total = int.from_bytes(img[20:24], "little")
    vol = TP.VolumeEdit(total)
    vol.load(img)

    expect = {}
    vol.put(EXPLORER_VOL, ex, mode=0o755)
    expect[EXPLORER_VOL] = ex

    out = vol.finish()
    bad = TP.verify(out, expect)
    if bad:
        sys.stderr.write("卷自检失败：%s\n" % bad)
        return 1
    open(args.vol_out, "wb").write(out)
    print("    explorer 卷自检 OK：%d 个文件、%d B 逐字节回读一致（/bin/explorer.elf = %d B）-> %s"
          % (len(expect), sum(len(v) for v in expect.values()), len(ex), args.vol_out))

    if args.disk:
        if not args.system:
            sys.stderr.write("--disk 必须同时给 --system（system.img）\n")
            return 2
        system_bytes = open(args.system, "rb").read()
        if len(system_bytes) > args.target_sectors * SECTOR:
            sys.stderr.write("system.img 比整块盘还大\n")
            return 2
        disk = TP.SV.build_disk(system_bytes, out, args.target_sectors)
        open(args.disk, "wb").write(disk)
        print("    演示盘：%s（%d B = %d 扇区；主分区 LBA %d 起）"
              % (args.disk, len(disk), args.target_sectors, TP.SV.PART_MAIN_LBA))
    return 0


if __name__ == "__main__":
    sys.exit(main())
