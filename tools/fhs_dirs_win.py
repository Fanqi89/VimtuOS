#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/fhs_dirs_win.py - ★ v0.13.1 B2：给系统卷补 FHS 标准**目录**（幂等，只加不减）

为什么要这个工具：
  B1（tools/fhs_links_win.py）把 /bin /sbin /lib /lib64 打成了软链接，但它们的落点
  （/usr/sbin、/usr/local/*、/var/log、/var/cache、/var/tmp）当时**故意没建**——那是 B2 的活。
  本工具只做一件事：这 8 个目录**缺了就建，已有就 SKIP**，一个现有权限都不动。

严格纪律（B2：只加不减、只建这些）：
  * 只建下面 DIRS 里那 8 条，**不顺手建父链**：父目录此刻不在卷里 -> 直接报错退出（不写盘）。
    （例外：父目录就是本批**前面**建出来的那一级 —— /usr/local/bin 的父 /usr/local 就在表里，
      按 DIRS 的先后顺序处理，所以 /usr/local 先建、/usr/local/bin 后建，天然成立。）
  * 同名项已存在且**不是目录**（type=1 文件 / type=3 软链接）-> 报错退出，绝不覆盖、不并存；
  * 已存在的目录：原样 SKIP，**权限一律不动**（哪怕和期望值不一样 —— 只打印出来，不静默 chmod）。

磁盘格式（权威 = kernel/vfs64.cpp + tools/make_shellvol.py）：
  目录 inode: type=2、size=0、无任何数据块（direct/ind/dind 全 0）、mode = S_IFDIR(0o40000)|perm
  （tools/make_shellvol.py:395 `struct.pack_into("<H", rec, 79, mode)` -> 权限位在 inode 偏移 79）。

做法（三件事，都可反复跑）：
  1) 卷定位/校验**完全复用** tools/fhs_links_win.py（read_vol_lba 走 MBR 分区表找 b"VIMTUFS2"，
     **不写死** 32584；见那边的注释）——本文件不另写一套；
  2) 逐条幂等建目录，卷字节只在内存里改，最后统一落盘（字节真变了才写）；
  3) **独立回读自证** verify_dirs()：从最终写回的**卷字节**重新解析（tcc_pack_win._inode_rec /
     fhs_links_win._find_entry 这套读路径，不复用写入时的对象），逐条打印 `ok=1`，任一不符退出码 1。

用法：
    py -3 tools/fhs_dirs_win.py                          # 默认 --disk build64/sysdisk.img
    py -3 tools/fhs_dirs_win.py --disk <副本>
    py -3 tools/fhs_dirs_win.py --vol-lba 32584          # 覆盖 MBR 自动探测
退出码：0 = 8 条目录全部就位；1 = 回读不符 / 撞名 / 父目录缺失；2 = 参数或输入问题。
"""
import argparse
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if HERE not in sys.path:
    sys.path.insert(0, HERE)

# ★ 卷定位与独立回读**复用 B1 的实现**（不写第二份 MBR 解析、不写死 LBA）
import fhs_links_win as FL                                   # noqa: E402

TP = FL.TP                                                   # tools/tcc_pack_win.py
SECTOR = FL.SECTOR
VFS_I_MODE = 79          # inode 记录里的 mode 字段（tools/make_shellvol.py:395 的 <H@79）

# 本批要的 8 个标准目录（顺序有意义：父在前、子在后）
DIRS = (
    ("/usr/sbin",        0o755),
    ("/usr/local",       0o755),
    ("/usr/local/bin",   0o755),
    ("/usr/local/lib",   0o755),
    ("/usr/local/share", 0o755),
    ("/var/log",         0o755),
    ("/var/cache",       0o755),
    # ★ 与 Linux 的**已知差异**：Linux 的 /var/tmp 是 1777（末尾 sticky 位，防止别人的文件被删）；
    #   VimtuFS2 的 mode 只有"类型 + 9 个权限位"这一套口径（内核 vfs64 的 chmod/umask 也只处理
    #   0o777 这 9 位，没有 sticky），所以这里照"没有任何 sticky 支持"的现实落 0777。
    #   将来真要 sticky，得先在内核里定义 VFS64_S_ISVTX 再回填这里 —— 现在写 1777 只会被内核
    #   当成无意义的高位（可能被 stat 原样吐出去），反而更糟。
    ("/var/tmp",         0o777),
    # ★ v0.13.1 B2 实测补的：`/opt` 是 FHS 标准目录，但它在旧布局里**唯一**的子项就是
    #   `/opt/vpm`（本地仓库）。那个仓库搬到 `/var/lib/vpm/repo` 之后，`/opt` 变成空目录，
    #   于是**没有任何 packer 会再去建它** —— 而 `fhs_links_win.py` 要在 `/opt` 下打
    #   `/opt/vpm -> /var/lib/vpm` 的链接，父目录不存在就 fail-fast 退出（第一次构建就是这么
    #   死在 `[FHS] /opt/vpm 的父目录 /opt 不存在，拒绝继续`）。所以 `/opt` 必须在这里建。
    ("/opt",             0o755),
)


# ===========================================================================
# 独立回读（只吃**卷字节**，不碰写入时的对象）
# ===========================================================================
def verify_dirs(vol, expect, inodes, created):
    """逐条打印 `[FHS] dir path=/usr/sbin mode=0755 ok=1`。

    判定口径：type 必须是 2（目录）；mode 的权限位必须是期望值 —— **除非**这一条本轮是 SKIP
    （本来就在卷里的目录，B2 纪律是"权限一律不动"），那种情况打印实际 mode 并标 `kept=1`，
    仍然算 ok（它不满足的只是"我们没按期望值改它"，而这正是本批要求的）。
    返回 (全部 ok?, ok 条数)。
    """
    all_ok = True
    n_ok = 0
    for path, want in expect:
        hit = FL._find_entry(vol, path, inodes)
        if hit is None:
            print("[FHS] dir path=%s mode=- ok=0 (missing)" % path)
            all_ok = False
            continue
        ino, rec = hit
        typ = rec[0]
        perm = struct.unpack_from("<H", rec, VFS_I_MODE)[0] & 0o777
        is_new = path in created
        ok = (typ == TP.VFS64_TYPE_DIR) and (perm == want or not is_new)
        extra = ""
        if ok and perm != want:
            extra = " kept=1（已存在的目录，权限未动；本批期望 0%03o）" % want
        elif not ok:
            extra = " (want=0%03o inode=%d type=%d)" % (want, ino, typ)
        print("[FHS] dir path=%s mode=0%03o ok=%d%s" % (path, perm, 1 if ok else 0, extra))
        if ok:
            n_ok += 1
        else:
            all_ok = False
    return all_ok, n_ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", default=os.path.join(ROOT, "build64", "sysdisk.img"),
                    help="完整盘镜像（MBR + 主分区 = VimtuFS2 卷）；默认 build64/sysdisk.img")
    ap.add_argument("--vol-lba", type=int, default=None,
                    help="覆盖 MBR 自动探测的主分区起始 LBA")
    args = ap.parse_args()

    if not os.path.exists(args.disk):
        sys.stderr.write("[FHS] 找不到盘镜像：%s\n" % args.disk)
        return 2

    data = open(args.disk, "rb").read()
    try:
        if args.vol_lba is not None:
            lba, secs, ent = args.vol_lba, 0, -1
            FL.check_vol_magic(data, lba)
        else:
            lba, secs, ent = FL.read_vol_lba(data)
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
    print("[FHS] vol sha256=%s (before)" % hashlib.sha256(raw[:total * SECTOR]).hexdigest())

    vol = TP.VolumeEdit(total)
    vol.load(raw)
    used_before = FL.inode_usage(bytes(vol.buf), inodes)[0]

    # ---- 逐条：SKIP / 撞名报错 / 父目录缺失报错 / 真建（任何一条失败都**不写盘**）----
    n_skip = 0
    created = set()
    for path, want in DIRS:
        hit = FL._find_entry(bytes(vol.buf), path, inodes)
        if hit is not None:
            ino, rec = hit
            typ = rec[0]
            if typ != TP.VFS64_TYPE_DIR:
                sys.stderr.write("[FHS] 拒绝覆盖：%s 已存在但不是目录（type=%d inode=%d）；"
                                 "本工具不新建同名项把它遮住\n" % (path, typ, ino))
                return 1
            perm = struct.unpack_from("<H", rec, VFS_I_MODE)[0] & 0o777
            print("[FHS] SKIP %s mode=0%03o (已存在，inode %d%s)"
                  % (path, perm, ino, "" if perm == want else "，权限保持不动"))
            n_skip += 1
            continue

        parts = [p for p in path.split("/") if p]
        parent_path = "/" + "/".join(parts[:-1]) if len(parts) > 1 else "/"
        phit = FL._find_entry(bytes(vol.buf), parent_path, inodes)
        if phit is None:
            sys.stderr.write("[FHS] %s 的父目录 %s 不存在；本工具**只建这 8 个目录**，"
                             "不顺手建父链（B2 纪律：只加不减、只建这些）\n" % (path, parent_path))
            return 1
        if phit[1][0] != TP.VFS64_TYPE_DIR:
            sys.stderr.write("[FHS] %s 的父目录 %s 不是目录（type=%d inode=%d），拒绝继续\n"
                             % (path, parent_path, phit[1][0], phit[0]))
            return 1
        pino = phit[0]
        vol.next_ino = vol._free_inode()
        ino = vol.mkdir(parts[-1], parent=pino, mode=want)
        print("[FHS] NEW  %s mode=0%03o (inode %d, parent %s inode %d)"
              % (path, want, ino, parent_path, pino))
        created.add(path)

    out = vol.finish()

    # ---- 写回：只有字节真的变了才落盘（幂等时盘镜像逐字节不变）----
    disk = bytearray(data)
    need = base + len(out)
    if need > len(disk):
        disk.extend(b"\0" * (need - len(disk)))
    vol_secs = (len(out) + SECTOR - 1) // SECTOR
    if vol_secs > secs:
        # 卷长出去时才更新 MBR 的分区长度（卷不会在这里变短：trim 不归本工具）
        struct.pack_into("<I", disk, FL.PART_ENTRY_OFF + FL.PART_ENTRY_BYTES * (ent if ent >= 0 else 0) + 12,
                         vol_secs)
    disk[base:base + len(out)] = out
    changed = bytes(disk) != data
    if changed:
        open(args.disk, "wb").write(bytes(disk))
        print("[FHS] wrote %s（%+d B；NEW %d / SKIP %d）"
              % (args.disk, len(bytes(disk)) - len(data), len(created), n_skip))
    else:
        print("[FHS] unchanged %s（NEW 0 / SKIP %d；盘镜像逐字节未动）" % (args.disk, n_skip))

    # ---- 独立回读自证（吃的是**最终写回的字节**，不复用写入时的对象）----
    fraw = bytes(disk)[base:base + len(out)]
    print("[FHS] vol sha256=%s (after)" % hashlib.sha256(fraw[:total * SECTOR]).hexdigest())
    plan = DIRS
    ok_all, n_ok = verify_dirs(fraw, plan, inodes, created)
    used_after = FL.inode_usage(fraw, inodes)[0]
    print("[FHS] dirs n=%d ok=%d" % (len(plan), n_ok))
    print("[FHS] inodes used=%d/%d (before %d, delta %+d)"
          % (used_after, inodes, used_before, used_after - used_before))
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
