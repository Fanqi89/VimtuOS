#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_pack_win.py - 把 **vpm（原生包管理器）** 装进 VimtuFS2 系统卷

与仓库其它 `*_pack_win.py` 完全同一条纪律：只加、只读、只验，不碰内核；
产物只落 build64/，卷内文件逐字节回读自检（失败即退出码 1，绝不"大概写进去了"）。

装什么（卷内绝对路径）：
    /bin/vpm                        ring3 静态 ELF64（07 55）
    /etc/vpm/sources.list           多源表（0666：普通会话改得动，改完立刻生效）
    /opt/vpm/repo/Packages          本地源索引
    /opt/vpm/repo/*.vpm             包本体
    /var/lib/vpm/                   状态库/日志/列表/缓存/备份 的父目录（0777，见下）
    /var/lib/vpm/{lists,backup,cache}/        （0777）

为什么 /var/lib/vpm 与它的子目录要 0777：
  本仓库的桌面会话跑在 uid=1000 下，而 VimtuFS2 的目录默认 root:0755。
  vpm 要写状态库与事务日志，非 root 会话就必须有这些目录的写权限。
  **真实发行版应当用 root 装包**；0777 是为了让"非 root 也能跑通验收"这条链路成立，
  与 tools/store_pack_win.py 的 --writable-roots 同一个理由。

用法（构建期，接在浏览器装卷之后）：
    py -3 tools/vpm_pack_win.py --vol-in build64/browservol.img \\
          --vol-out build64/vpmvol.img --vpm build64/vpm/vpm.elf --repo build64/vpmrepo

夹具（验收脚本用；顺带把 sources.list 指向本地 HTTP 服务器）：
    py -3 tools/vpm_pack_win.py --vol-in ... --fixture-img build64/vpmtest.img \\
          --fresh-vol N --vpm ... --repo ... --system build64/system.img \\
          --http-source http://10.0.2.2:8765/native --writable-roots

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

VPM_VOL = "/bin/vpm"
SOURCES_VOL = "/etc/vpm/sources.list"
REPO_VOL = "/opt/vpm/repo"
STATE_DIRS = ["/var/lib/vpm", "/var/lib/vpm/lists", "/var/lib/vpm/backup", "/var/lib/vpm/cache"]

SOURCES_DEFAULT = (
    "# vpm sources.list - 每行一个源；# 开头是注释\n"
    "# 字段：type=<native|linux|windows>  name=<源标识>  url=<文件或 HTTP 目录>\n"
    "#   type=native  -> 自研 .vpm 包（本发行版的自家生态）\n"
    "#   type=linux   -> Debian .deb（ar + control.tar + data.tar，gz 或无压缩）\n"
    "#   type=windows -> 带 PE 载荷的包（安装后由 /bin/peload 运行）\n"
    "#\n"
    "# 自家生态源（占位，暂空；发布时把官方源填在这里）\n"
    "# type=native  name=vimtu-official  url=https://packages.vimtuos.org/native\n"
    "\n"
    "# 本地仓库（构建期由 tools/vpm_pack_win.py 写入 /opt/vpm/repo）\n"
    "type=native  name=local  url=file:///opt/vpm/repo\n"
)


def load_mod(name, fname):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TP = load_mod("tcc_pack_win", "tcc_pack_win.py")        # VolumeEdit / verify / build_disk
SV = TP.SV                                          # make_shellvol（build_disk 在这里）


def vol_read(vol_bytes, path):
    """**独立**解析器把卷内文件读回（直接块 -> ind -> dind）。

    为什么不用 VolumeEdit 自己的读入口：那等于"自己验证自己写的字节" —— 一个写偏移写错的
    bug 会被同一个错误偏移的读路径掩盖掉。与 tools/store_pack_win.py 的 vol_read 逐行同源
    （TP._entries / TP._read_file 是 vol 格式的唯一解析真源）。"""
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


def collect_repo_files(repo_dir):
    """仓库目录 -> {卷内路径: (bytes, mode)}（只要 Packages / *.vpm / *.deb）"""
    out = {}
    if not os.path.isdir(repo_dir):
        sys.stderr.write("仓库目录不存在：%s\n" % repo_dir)
        return None
    names = sorted(os.listdir(repo_dir))
    pkgs = 0
    for fn in names:
        p = os.path.join(repo_dir, fn)
        if not os.path.isfile(p):
            continue
        if not (fn == "Packages" or fn.endswith(".vpm") or fn.endswith(".deb")):
            continue
        out[REPO_VOL + "/" + fn] = (open(p, "rb").read(), 0o644)
        if fn.endswith(".vpm") or fn.endswith(".deb"):
            pkgs += 1
    if REPO_VOL + "/Packages" not in out:
        sys.stderr.write("仓库目录里没有 Packages 索引：%s\n" % repo_dir)
        return None
    print("    仓库：%d 个包 + Packages(%d B)"
          % (pkgs, len(out[REPO_VOL + "/Packages"][0])))
    return out


def verify_vol(vol_bytes, files):
    for path in sorted(files):
        got = vol_read(vol_bytes, path)
        if got is None or got != files[path][0]:
            sys.stderr.write("卷内读回不一致：%s（%s vs %s）\n"
                             % (path, len(got) if got is not None else -1, len(files[path][0])))
            return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vol-in", default=None, help="输入卷（构建期卷链上一步）")
    ap.add_argument("--vol-out", default=None, help="输出卷")
    ap.add_argument("--vpm", default=None, help="build64/vpm/vpm.elf")
    ap.add_argument("--repo", default=None, help="仓库目录（含 Packages 与 *.vpm）")
    ap.add_argument("--sources", default=None, help="自备 sources.list（默认内置一份）")
    ap.add_argument("--http-source", default=None,
                    help="夹具：把这条 HTTP 源写进 sources.list（例 http://10.0.2.2:8765/native）")
    ap.add_argument("--writable-roots", action="store_true",
                    help="夹具：/bin /usr/share /etc 等预建成 0777（非 root 会话可装包）")
    ap.add_argument("--system", default=None, help="system.img（拼盘用）")
    ap.add_argument("--disk", default=None, help="拼成可引导盘的目标路径")
    ap.add_argument("--target-sectors", type=int, default=0, help="拼盘目标扇区数")
    ap.add_argument("--fixture-img", default=None, help="夹具盘输出（与 --fresh-vol + --system 一起用）")
    ap.add_argument("--fresh-vol", type=int, default=0, help="从零格式化 N 扇区的卷")
    ap.add_argument("--task", default=None,
                    help="夹具：把这份文件装成 /etc/vpm/task（vpm 无参数时逐行执行 = 零键盘验收）")
    args = ap.parse_args()

    files = {}
    if not args.vpm or not os.path.isfile(args.vpm):
        sys.stderr.write("缺少 --vpm（先跑 bash user/vpm/build_vpm.sh）\n")
        return 2
    elf = open(args.vpm, "rb").read()
    if elf[:4] != b"\x7fELF":
        sys.stderr.write("--vpm 不是 ELF：%s\n" % args.vpm)
        return 2
    files[VPM_VOL] = (elf, 0o755)
    print("    %-24s = %d B（ring3 静态 ELF64）" % (VPM_VOL, len(elf)))

    if not args.repo:
        sys.stderr.write("缺少 --repo（仓库目录）\n")
        return 2
    repo = collect_repo_files(args.repo)
    if repo is None:
        return 2
    files.update(repo)

    if args.sources:
        sl = open(args.sources, "rb").read()
        print("    %-24s = %d B（--sources）" % (SOURCES_VOL, len(sl)))
    elif args.http_source:
        sl = ("# 夹具：本地 HTTP 源（tools/vpm_serve.py）\n"
              "type=native  name=local  url=file:///opt/vpm/repo\n"
              "type=native  name=remote  url=%s\n" % args.http_source).encode("utf-8")
        print("    %-24s = %d B（夹具：含 HTTP 源 %s）" % (SOURCES_VOL, len(sl), args.http_source))
    else:
        sl = SOURCES_DEFAULT.encode("utf-8")
        print("    %-24s = %d B（发行版默认）" % (SOURCES_VOL, len(sl)))
    files[SOURCES_VOL] = (sl, 0o666)

    if args.task:
        if not os.path.isfile(args.task):
            sys.stderr.write("--task 文件不存在：%s\n" % args.task)
            return 2
        tb = open(args.task, "rb").read()
        files["/etc/vpm/task"] = (tb, 0o644)
        print("    %-24s = %d B（夹具：无参数时逐行执行）" % ("/etc/vpm/task", len(tb)))
    # ---- 卷：装进已有卷（构建期）或从零格式化（夹具）----
    if args.fresh_vol > 0 and args.fixture_img:
        vol = TP.VolumeEdit(args.fresh_vol)
    elif args.vol_in:
        img = open(args.vol_in, "rb").read()
        if img[0:8] != b"VIMTUFS2":
            sys.stderr.write("输入不是 VimtuFS2 卷：%s\n" % args.vol_in)
            return 2
        total = int.from_bytes(img[20:24], "little")
        vol = TP.VolumeEdit(total)
        vol.load(img)
    else:
        sys.stderr.write("要么 --vol-in/--vol-out，要么 --fixture-img + --fresh-vol\n")
        return 2

    for d in STATE_DIRS:
        vol.mkdirs(d, mode=0o777)
    if args.writable_roots:
        for d in ("/bin", "/usr", "/usr/share", "/etc", "/opt", REPO_VOL, "/var",
                  "/var/lib"):
            vol.mkdirs(d, mode=0o777)
        print("    夹具：/bin /usr/share /etc /var… 预建成 0777（非 root 会话可装包）")
        # ★ /etc/apps.json：内核启动时若文件**不存在**会自己种一份（属主 root、0644），
        #   之后 uid=1000 的会话**追加不进去**（P4 权限真拦截）——实测正是这条把
        #   `vpm install libgreet` 卡死在注册表写入：
        #     txn rollback step=fail tag=BAK path=etc/apps.json … rc=-13
        #   所以夹具预建一份**0 字节 0666**：内核写的是已存在的 inode（属主/模式不变），
        #   普通会话就能走完"装包 -> 写注册表 -> 开始菜单看得见"这条真链路。
        #   0 字节很关键：有内容时内核只解析文件、不再 seed 内置表。
        #   （与 tools/store_pack_win.py 的 --writable-roots 注释同一条，那里已经踩过。）
        vol.put("/etc/apps.json", b"", mode=0o666)
        print("    夹具：/etc/apps.json 预建成 0 字节 0666（非 root 会话可写注册表）")

    for path in sorted(files):
        vol.put(path, files[path][0], mode=files[path][1])
    out = vol.finish()
    if not verify_vol(out, files):
        return 1
    print("    卷自检 OK：%d 个文件逐字节回读一致" % len(files))

    if args.fixture_img:
        if not args.system:
            sys.stderr.write("--fixture-img 必须同时给 --system\n")
            return 2
        system_bytes = open(args.system, "rb").read()
        target = (args.fresh_vol + PART_MAIN_LBA) if args.fresh_vol > 0 else args.target_sectors
        disk = SV.build_disk(system_bytes, out, target)
        with open(args.fixture_img, "wb") as f:
            f.write(disk)
        print("    夹具盘：%s（%d B = %d 扇区；主分区 LBA %d 起）"
              % (args.fixture_img, len(disk), target, PART_MAIN_LBA))
        return 0

    if not args.vol_out:
        sys.stderr.write("给了 --vol-in 就要 --vol-out\n")
        return 2
    with open(args.vol_out, "wb") as f:
        f.write(out)
    print("    vpm 卷：%s（%d B）" % (args.vol_out, len(out)))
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
