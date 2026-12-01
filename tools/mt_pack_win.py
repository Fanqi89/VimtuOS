#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/mt_pack_win.py - 把 **多线程验收探针** 装进 VimtuFS2 夹具卷

与仓库其它 `*_pack_win.py`（vpm / store / tcc …）同一条纪律：只加、只读、只验，不碰内核；
产物只落 build64/（或调用方给的路径），卷内文件**逐字节回读自检**，失败即退出码 1，
绝不"大概写进去了"。

装什么（卷内绝对路径）：
    /bin/mtprobe      ring3 静态 ELF64（0755）= build64/mt/mtprobe.elf 的字节
    /etc/mt/task      任务文件（0644）= tools/mt_fixture_task.txt 的字节
                      （mtprobe 无参数启动时逐行执行 -> 整条验收只需要敲一次 run）

为什么要走任务文件而不是键盘（与 tools/vpm_fixture_task.txt / tests/flock64_test.py 同一条）：
  1 fps 的界面下同一条命令实测出现过 0/21、7/21、14/21、21/21 四种结果。链路写进文件、
  可见、可复查，验收脚本就只剩"一次 run + 读串口日志"。

用法（夹具，tests/mt64_test.py 用的就是这一条）：
    py -3 tools/mt_pack_win.py --fixture-img build64/mttest.img \
          --fresh-vol 8192 --system build64/system.img
装进已有卷（构建期卷链，与 --vol-in/--vol-out 同风格）：
    py -3 tools/mt_pack_win.py --vol-in in.img --vol-out out.img

参数（都可省，省了就用默认产物路径）：
    --mtprobe <elf>     默认 build64/mt/mtprobe.elf
    --task <file>       默认 tools/mt_fixture_task.txt
    --src <宿主>:<卷内>:<模式>   额外再装文件，可重复（本工具预留，方便临时塞探针变体）

退出码：0 = 成功（含回读自检）；1 = 自检失败；2 = 参数/输入问题。
"""
import argparse
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SECTOR = 512
PART_MAIN_LBA = 32584

MTPROBE_VOL = "/bin/mtprobe"
TASK_VOL = "/etc/mt/task"
# 卷内要确保存在的目录（0755：探针只读它们，不需要写权限）
DIRS = ["/bin", "/etc", "/etc/mt"]

DEFAULT_MTPROBE = os.path.join(ROOT, "build64", "mt", "mtprobe.elf")
DEFAULT_TASK = os.path.join(HERE, "mt_fixture_task.txt")


def load_mod(name, fname):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TP = load_mod("tcc_pack_win", "tcc_pack_win.py")        # VolumeEdit / verify / alias_vol_path
SV = TP.SV                                              # make_shellvol（build_disk 在这里）


def vol_read(vol_bytes, path):
    """**独立**解析器把卷内文件读回（直接块 -> ind -> dind）。

    为什么不用 VolumeEdit 自己的读入口：那等于"自己验证自己写的字节" —— 一个写偏移写错的
    bug 会被同一个错误偏移的读路径掩盖掉。与 tools/vpm_pack_win.py / store_pack_win.py 的
    vol_read 逐行同源（TP._entries / TP._read_file 是卷格式的唯一解析真源）。"""
    if vol_bytes[0:8] != b"VIMTUFS2":
        return None
    total = struct.unpack_from("<I", vol_bytes, 20)[0]
    inodes = struct.unpack_from("<I", vol_bytes, 40)[0]
    path = TP.alias_vol_path(path)
    parts = [p for p in path.split("/") if p]
    cur = 0
    for k, part in enumerate(parts):
        hit = None
        for i, nm, rec in TP._entries(vol_bytes, cur, inodes):
            if nm == part:
                hit = (i, rec)
                break
        if not hit:
            return None
        ino, rec = hit
        if k == len(parts) - 1:
            return TP._read_file(vol_bytes, rec, total)
        cur = ino
    return None


def verify_vol(vol_bytes, files):
    """逐字节回读自检（与 vpm/store 的同名函数同一口径）。"""
    for path in sorted(files):
        got = vol_read(vol_bytes, path)
        if got is None or got != files[path][0]:
            sys.stderr.write("卷内读回不一致：%s（%s vs %s）\n"
                             % (path, len(got) if got is not None else -1, len(files[path][0])))
            return False
    return True


def collect_files(args):
    """返回 {卷内路径: (字节, 模式)}。"""
    out = {}
    if not args.mtprobe or not os.path.isfile(args.mtprobe):
        sys.stderr.write("缺少 --mtprobe（先跑 bash user/mt/build_mt.sh）：%s\n" % args.mtprobe)
        return None
    elf = open(args.mtprobe, "rb").read()
    if elf[:4] != b"\x7fELF" or elf[4] != 2 or elf[5] != 1:
        sys.stderr.write("--mtprobe 不是 ELF64 小端：%s\n" % args.mtprobe)
        return None
    out[MTPROBE_VOL] = (elf, 0o755)
    print("    %-18s = %7d B（ring3 静态 ELF64，0755）" % (MTPROBE_VOL, len(elf)))

    if not args.task or not os.path.isfile(args.task):
        sys.stderr.write("缺少 --task（任务文件）：%s\n" % args.task)
        return None
    tb = open(args.task, "rb").read()
    nlines = len([l for l in tb.decode("utf-8", "replace").splitlines()
                  if l.strip() and not l.strip().startswith("#")])
    out[TASK_VOL] = (tb, 0o644)
    print("    %-18s = %7d B（%d 条指令；无参数启动时逐行执行）" % (TASK_VOL, len(tb), nlines))

    for spec in (args.src or []):
        parts = spec.rsplit(":", 2)
        if len(parts) != 3:
            sys.stderr.write("--src 格式应为 hostpath:volpath:mode：%s\n" % spec)
            return None
        host, volpath, mode_s = parts
        if not volpath.startswith("/"):
            sys.stderr.write("--src 的卷内路径必须以 / 开头：%s\n" % spec)
            return None
        try:
            mode = int(mode_s, 8)
        except ValueError:
            sys.stderr.write("--src 的 mode 必须是八进制串（如 0755/0644）：%s\n" % spec)
            return None
        if not os.path.isfile(host):
            sys.stderr.write("--src 的宿主文件不存在：%s\n" % host)
            return None
        data = open(host, "rb").read()
        out[volpath] = (data, mode)
        print("    %-18s = %7d B（--src %s，mode %04o）" % (volpath, len(data), host, mode))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vol-in", default=None, help="输入卷（构建期卷链上一步）")
    ap.add_argument("--vol-out", default=None, help="输出卷")
    ap.add_argument("--mtprobe", default=DEFAULT_MTPROBE,
                    help="build64/mt/mtprobe.elf（默认就是它）")
    ap.add_argument("--task", default=DEFAULT_TASK,
                    help="任务文件（默认 tools/mt_fixture_task.txt）")
    ap.add_argument("--src", action="append", default=[], metavar="HOST:VOL:MODE",
                    help="夹具：额外装一个文件 hostpath:volpath:mode，可重复")
    ap.add_argument("--system", default=None, help="system.img（拼盘用）")
    ap.add_argument("--disk", default=None, help="拼成可引导盘的目标路径")
    ap.add_argument("--target-sectors", type=int, default=0, help="拼盘目标扇区数")
    ap.add_argument("--fixture-img", default=None, help="夹具盘输出（与 --fresh-vol + --system 一起用）")
    ap.add_argument("--fresh-vol", type=int, default=0, help="从零格式化 N 扇区的卷")
    args = ap.parse_args()

    files = collect_files(args)
    if files is None:
        return 2

    # ---- 卷：装进已有卷（构建期）或从零格式化（夹具）----
    if args.fresh_vol > 0 and args.fixture_img:
        vol = TP.VolumeEdit(args.fresh_vol)
        print("    卷：从零格式化 %d 扇区（%.2f MiB）" % (args.fresh_vol, args.fresh_vol * SECTOR / 1048576.0))
    elif args.vol_in:
        img = open(args.vol_in, "rb").read()
        if img[0:8] != b"VIMTUFS2":
            sys.stderr.write("输入不是 VimtuFS2 卷：%s\n" % args.vol_in)
            return 2
        total = int.from_bytes(img[20:24], "little")
        vol = TP.VolumeEdit(total)
        vol.load(img)
        print("    卷：继承 %s（%d 扇区）" % (args.vol_in, total))
    else:
        sys.stderr.write("要么 --vol-in/--vol-out，要么 --fixture-img + --fresh-vol\n")
        return 2

    for d in DIRS:
        vol.mkdirs(d, mode=0o755)
    for path in sorted(files):
        vol.put(path, files[path][0], mode=files[path][1])
    out = vol.finish()
    if not verify_vol(out, files):
        return 1
    print("    卷自检 OK：%d 个文件逐字节回读一致（%s / %s）"
          % (len(files), MTPROBE_VOL, TASK_VOL))

    if args.fixture_img:
        if not args.system:
            sys.stderr.write("--fixture-img 必须同时给 --system\n")
            return 2
        system_bytes = open(args.system, "rb").read()
        target = (args.fresh_vol + PART_MAIN_LBA) if args.fresh_vol > 0 else args.target_sectors
        disk = SV.build_disk(system_bytes, out, target)
        with open(args.fixture_img, "wb") as f:
            f.write(disk)
        print("    夹具盘：%s（%d B = 扇区 %d 起的主分区 + system.img 引导区；主分区 LBA %d）"
              % (args.fixture_img, len(disk), target, PART_MAIN_LBA))
        return 0

    if not args.vol_out:
        sys.stderr.write("给了 --vol-in 就要 --vol-out\n")
        return 2
    with open(args.vol_out, "wb") as f:
        f.write(out)
    print("    mt 卷：%s（%d B）" % (args.vol_out, len(out)))
    if args.disk:
        if not args.system:
            sys.stderr.write("--disk 必须同时给 --system\n")
            return 2
        system_bytes = open(args.system, "rb").read()
        disk = SV.build_disk(system_bytes, out, args.target_sectors)
        with open(args.disk, "wb") as f:
            f.write(disk)
        print("    系统盘：%s（%d B = %d 扇区）" % (args.disk, len(disk), args.target_sectors))
    return 0


if __name__ == "__main__":
    sys.exit(main())
