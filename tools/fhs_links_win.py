#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/fhs_links_win.py - ★ v0.13.1：给系统卷补 FHS 标准软链接（VimtuFS2 **type=3**）

为什么要这个工具：
  卷里的二进制现在都在 /usr/bin、/usr/lib 下（v0.6.0 的目录重排），但用户/脚本/第三方
  Makefile 里写的仍是 /bin、/lib、/sbin —— 内核**早就支持**软链接（kernel/vfs64.cpp:5328 的
  vfs64_symlink64，v0.7.0 起），只是宿主侧打包器一直不会造 type=3 inode。于是：
    /bin -> /usr/bin     /sbin -> /usr/sbin    /lib -> /usr/lib    /lib64 -> /usr/lib
  这一批只造**链接**，不动任何现有目录（★ /usr/sbin 本批不建：那是 B 批的事，这里只打 WARN）。

磁盘上的表示（唯一权威 = kernel/vfs64.cpp 的 vfs64_symlink64 / vfs64_readlink64）：
  inode: type=3、size=目标字符串**字节数**（1..511）、direct[0]=存目标的那个数据块
  （块内前 size 字节，其余为 0）、ind/dind/tind 全 0、mode = S_IFLNK(0o120000) | 0o777。

做法（三件事，都可反复跑）：
  1) 从 **MBR 分区表**读主分区起始 LBA（不写死 32584）并校验该处是 VimtuFS2 卷；
  2) 逐条**幂等**地造链接：已存在同名 type=3 且目标相同 -> SKIP；目标不同 -> 报错（不静默改）；
     已存在同名 type=1/2 -> 报错（真文件/真目录绝不能被链接遮住）；
  3) **独立回读自证** verify_links()：从最终字节重新解析（_inode_rec/_rec_name/rec_link_target
     这套解析路径，不复用写入时的对象），逐条打印 ok=1，任一不符退出码 1。

用法：
    py -3 tools/fhs_links_win.py                       # 默认 --disk build64/sysdisk.img（4 个链接）
    py -3 tools/fhs_links_win.py --only /bin           # 只造 /bin -> /usr/bin
    py -3 tools/fhs_links_win.py --vol-lba 32584       # 覆盖 MBR 自动探测
退出码：0 = 全部就位（WARN 不算失败）；1 = 校验失败 / 撞名 / 卷不可用；2 = 参数或输入问题。
"""
import argparse
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SECTOR = 512
PART_ENTRY_OFF = 0x1BE          # MBR 第一个分区项（16 B/项）：lba@+8、sectors@+12
PART_ENTRY_BYTES = 16

# 默认的 4 条 FHS 链接（/usr/sbin 本批**不建** —— 只打 WARN，绝不改现有目录结构）
DEFAULT_LINKS = (
    ("/bin",   "/usr/bin"),
    ("/sbin",  "/usr/sbin"),
    ("/lib",   "/usr/lib"),
    ("/lib64", "/usr/lib"),
)


def _load_tcc_pack():
    """把 tools/tcc_pack_win.py 当模块加载（复用它的 VolumeEdit / 独立的 inode 回读助手）。"""
    path = os.path.join(HERE, "tcc_pack_win.py")
    spec = importlib.util.spec_from_file_location("tcc_pack_win", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TP = _load_tcc_pack()


# ===========================================================================
# 卷定位：MBR 分区表 -> 主分区起始 LBA（**不写死** 32584）
# ===========================================================================
def read_vol_lba(disk_bytes):
    """返回 (lba, sectors, entry_index)：MBR 分区表里**那个 VimtuFS2 卷**的起始 LBA 与长度。

    ★ 为什么不是"死读 0x1BE 那一个项"：本仓库的 sysdisk.img 的 MBR 有**两个**活动分区项
      （tools/make_shellvol.py 的 build_disk 写的）——
        项 0 @0x1BE：type=0xEF、LBA 65、32519 扇区 = **内核引导区**（不是 VimtuFS2 卷！）
        项 1 @0x1CE：type=0x07、LBA 32584        = **主分区 = VimtuFS2 卷**
      照"第一个分区项"去读会读到内核镜像（magic 不是 VIMTUFS2）。所以这里按**表内顺序**遍历
      4 个分区项，取**第一个起始处确实是 b"VIMTUFS2"** 的那一项；一个都没有 -> 抛 ValueError。
      这既不写死 32584，也保住了"必须校验 magic 才写盘"这条硬要求。
    """
    if len(disk_bytes) < SECTOR:
        raise ValueError("盘镜像连 1 个扇区都不到（%d B），读不到 MBR" % len(disk_bytes))
    seen = []
    for k in range(4):
        off = PART_ENTRY_OFF + PART_ENTRY_BYTES * k
        e = disk_bytes[off:off + PART_ENTRY_BYTES]
        lba = struct.unpack_from("<I", e, 8)[0]
        sectors = struct.unpack_from("<I", e, 12)[0]
        if lba == 0:
            seen.append("项%d: 空" % k)
            continue
        start = lba * SECTOR
        magic = bytes(disk_bytes[start:start + 8]) if start + 8 <= len(disk_bytes) else b""
        seen.append("项%d: lba=%d magic=%r" % (k, lba, magic))
        if magic == b"VIMTUFS2":
            return lba, sectors, k
    raise ValueError("MBR 的 4 个分区项里没有一处以 b\"VIMTUFS2\" 开头，拒绝写入（%s）"
                     % "; ".join(seen))


def check_vol_magic(disk_bytes, lba):
    off = lba * SECTOR
    if off + 8 > len(disk_bytes) or disk_bytes[off:off + 8] != b"VIMTUFS2":
        raise ValueError("--vol-lba %d 处不是 VimtuFS2 卷" % lba)


# ===========================================================================
# 独立回读（只吃**卷字节**，不碰写入时的对象）
# ===========================================================================
def _find_entry(vol, path, inodes):
    """按名字逐级走（**任何 type** 都算命中，包括 type=3）：返回 (inode 号, 记录) 或 None。"""
    cur = 0
    hit = (0, TP._inode_rec(vol, 0))
    for part in [p for p in path.split("/") if p]:
        nxt = None
        for i in range(inodes):
            rec = TP._inode_rec(vol, i)
            if rec[0] == 0:
                continue
            if struct.unpack_from("<I", rec, TP.VFS_I_PARENT)[0] != cur:
                continue
            if TP._rec_name(rec) == part:          # 残留槽 -> None != part，安全跳过
                nxt = (i, rec)
                break
        if nxt is None:
            return None
        cur = nxt[0]          # 下一级的父目录
        hit = nxt             # 这一跳的 (inode 号, 记录)
    return hit


def verify_links(vol, expect, inodes):
    """**独立回读自证**：逐条打印 `[FHS] link path=... target=... type=3 size=N ok=1`。

    返回 (全部 ok?, ok 条数)。判定口径与内核 readlink 完全一致：type 必须是 3、
    目标必须是 rec_link_target() 从 direct[0] 块前 size 字节里解出来的那个字符串。
    """
    all_ok = True
    n_ok = 0
    for path, want in expect:
        hit = _find_entry(vol, path, inodes)
        if hit is None:
            print("[FHS] link path=%s target=%s type=- size=- ok=0 (missing)" % (path, want))
            all_ok = False
            continue
        ino, rec = hit
        typ = rec[0]
        size = struct.unpack_from("<I", rec, TP.VFS_I_SIZE)[0]
        got = TP.rec_link_target(vol, rec)
        ok = (typ == TP.VFS64_TYPE_LINK and got == want)
        print("[FHS] link path=%s target=%s type=%d size=%d ok=%d%s"
              % (path, want, typ, size, 1 if ok else 0,
                 "" if ok else " (got=%r inode=%d)" % (got, ino)))
        if ok:
            n_ok += 1
        else:
            all_ok = False
    return all_ok, n_ok


def inode_usage(vol, inodes):
    """卷的 inode 用量（used = 槽里 type != 0 的个数）。"""
    used = 0
    for i in range(inodes):
        if TP._inode_rec(vol, i)[0] != 0:
            used += 1
    return used, inodes


# ===========================================================================
def pick_links(only):
    """按 --only 过滤出本批要造的链接；没命中任何一条 -> 返回空（调用方报错）。"""
    if not only:
        return list(DEFAULT_LINKS)
    out = []
    for path, target in DEFAULT_LINKS:
        for sel in only:
            s = (sel or "").rstrip("/")
            if s == "" or path == s or path.startswith(s + "/"):
                out.append((path, target))
                break
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", default=os.path.join(ROOT, "build64", "sysdisk.img"),
                    help="完整盘镜像（MBR + 主分区 = VimtuFS2 卷）；默认 build64/sysdisk.img")
    ap.add_argument("--only", action="append", default=None,
                    help="只处理指定链接（可重复；默认全部 4 条）")
    ap.add_argument("--vol-lba", type=int, default=None,
                    help="覆盖 MBR 自动探测的主分区起始 LBA")
    args = ap.parse_args()

    if not os.path.exists(args.disk):
        sys.stderr.write("[FHS] 找不到盘镜像：%s\n" % args.disk)
        return 2
    plan = pick_links(args.only)
    if not plan:
        sys.stderr.write("[FHS] --only %r 没有命中任何一条默认链接\n" % (args.only,))
        return 2

    data = open(args.disk, "rb").read()
    try:
        if args.vol_lba is not None:
            lba, secs, ent = args.vol_lba, 0, -1
            check_vol_magic(data, lba)
        else:
            lba, secs, ent = read_vol_lba(data)
    except ValueError as ex:
        sys.stderr.write("[FHS] %s\n" % ex)
        return 2
    base = lba * SECTOR
    raw = data[base:]
    if raw[0:8] != b"VIMTUFS2":
        sys.stderr.write("[FHS] LBA %d 处不是 VimtuFS2 卷\n" % lba)
        return 2
    total = struct.unpack_from("<I", raw, 20)[0]
    inodes = struct.unpack_from("<I", raw, 40)[0]
    print("[FHS] disk=%s vol-lba=%d (mbr entry %s) vol-sectors=%d inodes=%d"
          % (args.disk, lba, "override" if ent < 0 else str(ent), total, inodes))

    vol = TP.VolumeEdit(total)
    vol.load(raw)

    # ---- 父目录检查：这 4 条链接都指向 /usr/*，/usr 不在就说明卷布局不对 ----
    if _find_entry(bytes(vol.buf), "/usr", inodes) is None:
        sys.stderr.write("[FHS] 卷里没有 /usr（这些链接全指向 /usr/*），拒绝继续\n")
        return 1
    for path, target in plan:
        parent = "/".join([p for p in path.split("/") if p][:-1])
        if parent and _find_entry(bytes(vol.buf), "/" + parent, inodes) is None:
            sys.stderr.write("[FHS] %s 的父目录 /%s 不存在，拒绝继续\n" % (path, parent))
            return 1

    # ---- 逐条：SKIP / 撞名报错 / 真造（任何一条失败都**不写盘**）----
    n_skip = 0
    n_new = 0
    for path, target in plan:
        hit = _find_entry(bytes(vol.buf), path, inodes)
        if hit is not None:
            ino, rec = hit
            typ = rec[0]
            if typ == TP.VFS64_TYPE_LINK:
                cur_target = TP.rec_link_target(bytes(vol.buf), rec)
                if cur_target == target:
                    print("[FHS] SKIP %s -> %s (已存在，inode %d)" % (path, target, ino))
                    n_skip += 1
                    continue
                sys.stderr.write("[FHS] 拒绝改写：%s 已是软链接但目标是 %r（要 %r，inode %d）；"
                                 "本工具不静默改目标\n" % (path, cur_target, target, ino))
                return 1
            sys.stderr.write("[FHS] 拒绝覆盖：%s 已是 %s（inode %d），绝不把真文件/真目录用链接遮住\n"
                             % (path, "type=1(文件)" if typ == TP.VFS64_TYPE_FILE else
                                ("type=2(目录)" if typ == TP.VFS64_TYPE_DIR else "type=%d" % typ),
                                ino))
            return 1
        try:
            # no_alias=True：FHS 链接要的是**字面**路径（否则 /bin、/lib 会被 v0.6.0 的落点
            # 映射改写成 /usr/bin、/usr/lib，撞上真目录）
            ino = vol.symlink(path, target, no_alias=True)
        except (RuntimeError, ValueError) as ex:
            sys.stderr.write("[FHS] 建链接失败 %s -> %s：%s\n" % (path, target, ex))
            return 1
        print("[FHS] NEW  %s -> %s (inode %d)" % (path, target, ino))
        n_new += 1

    # ---- 写回：只有字节真的变了才落盘（幂等时盘镜像逐字节不变）----
    out = vol.finish()
    disk = bytearray(data)
    need = base + len(out)
    if need > len(disk):
        disk.extend(b"\0" * (need - len(disk)))
    vol_secs = (len(out) + SECTOR - 1) // SECTOR
    if vol_secs > secs:
        # 卷长出去时才更新 MBR 的分区长度（卷不会在这里变短：trim 不归本工具）
        struct.pack_into("<I", disk, PART_ENTRY_OFF + PART_ENTRY_BYTES * (ent if ent >= 0 else 0) + 12,
                         vol_secs)
    disk[base:base + len(out)] = out
    changed = bytes(disk) != data
    if changed:
        open(args.disk, "wb").write(bytes(disk))
        print("[FHS] wrote %s（%+d B；NEW %d / SKIP %d）"
              % (args.disk, len(bytes(disk)) - len(data), n_new, n_skip))
    else:
        print("[FHS] unchanged %s（NEW 0 / SKIP %d；盘镜像逐字节未动）" % (args.disk, n_skip))

    # ---- 独立回读自证（吃的是**最终写回的字节**，不复用写入时的对象）----
    fraw = bytes(disk)[base:base + len(out)]
    ok_all, n_ok = verify_links(fraw, plan, inodes)
    used, tot = inode_usage(fraw, inodes)
    print("[FHS] links n=%d ok=%d" % (len(plan), n_ok))
    print("[FHS] inodes used=%d/%d" % (used, tot))

    # ---- /usr/sbin 缺失只提示、不算失败（B 批才建它）----
    if any(t == "/usr/sbin" for _, t in plan):
        if _find_entry(fraw, "/usr/sbin", inodes) is None:
            print("[FHS] note /sbin -> /usr/sbin but /usr/sbin missing (B2 will create)")
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
