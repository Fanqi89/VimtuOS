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
    /home/vimtu/{Desktop,Documents,Downloads,Music,Pictures,Videos,Public,Templates} + /home
                                （XDG 八件套；uid=1000 gid=1000 0755，**幂等**；见 HOME_PRESET_DIRS）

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

GUI 应用商店（/bin/store）的三参数（只加不改，与 --vpm/--task 同构；都进 files 表走逐字节回读自检）：
    --store <elf>              装成 /bin/store（0755）
    --store-task <file>        装成 /etc/store/task（0644；商店无参数时逐行执行）
    --src <host:vol:mode>      一般化装文件，**可重复**（mode 为八进制串）
       例：--src build64/wm.elf:/lib/wm.elf:0755
           --src build/font_simhei.ttf:/Fonts-open/NotoSansSC-Regular.ttf:0644
           --src build64/store/repo/vpkg-debdemo.deb:/opt/store/deb/vpkg-debdemo.deb:0644
       ★ 卷内路径仍按 tcc_pack_win.alias_vol_path 落位（/lib/ -> /usr/lib/、/Fonts/ ->
         /System/fonts/ …，与内核 vfs64 的别名表一致），打印里给的是**调用方写的路径**。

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
STORE_VOL = "/bin/store"
STORE_TASK_VOL = "/etc/store/task"
STATE_DIRS = ["/var/lib/vpm", "/var/lib/vpm/lists", "/var/lib/vpm/backup", "/var/lib/vpm/cache",
              # ★ v0.14.0：落盘索引目录也要在**构建期**建好（= user/vpm/vp_idx.h 的 VP_DIR_INDEX）。
              #   两个理由：
              #   ① 验收夹具（tests/vpm64_test.py 的 P2）要把**上一轮 vpm 自己写的** vpm.db 预置进卷；
              #      put() 会顺手把 /var/lib/vpm/index 建成 root:0755，于是 uid=1000 的会话写不了
              #      vpm.db.tmp（EPERM，而不是我们要验的"坏源"）。
              #   ② 与本列表其余项同一条纪律：0777 让非 root 会话也能写状态（真实发行版应 root 装包）。
              "/var/lib/vpm/index"]

# ★ v0.14.0（任务书【第五铁律 §1】）：**一个离线兜底 + 三条 HTTP 源**，覆盖三种生态。
#   字段与解析语义**一个字都没动**（真源是 user/vpm/vp_src.c）：行内 key=value 空格分隔、
#   type 只认 native|linux|windows、enabled 只认 0/1、name 重名必须报错、order=行号。
#   只是"默认内容"变成了三源 + 兜底 —— 这样「5000 条索引 / 分页 / 搜索 / 逐源报错」这些
#   验收路径在一个**未改过的**发行版 sources.list 上就能走通，不需要测试再偷偷塞配置。
#
#   ★ 下面三条 http://10.0.2.2:8765/<dir> 是**开发期夹具地址**（QEMU slirp 的宿主回环别名，
#     由 tools/vpm_serve.py 托管 <root>/{native,linux,windows}）。发布时**必须**替换成真实源 URL。
#   ★ 服务不可达时 UI 必须**逐源报错**（[VPM] update source=<name> … mode=failed 一条一条列出来），
#     **不许拿旧缓存装绿**：索引里"上次成功"的条目照旧可分页，但顶栏/列表必须明示该源失败，
#     不许把失败算成"已是最新"（判据见 docs/商店重构方案_v0140.md §5 与 tests/vpm64_test.py 的 P2）。
SOURCES_DEFAULT = (
    "# vpm sources.list - 每行一个源；# 开头是注释\n"
    "# 字段：type=<native|linux|windows>  name=<源标识>  url=<文件或 HTTP 目录>  [enabled=<0|1>]\n"
    "#   type=native  -> 自研 .vpm 包（本发行版的自家生态）\n"
    "#   type=linux   -> Debian .deb（ar + control.tar + data.tar，gz 或无压缩）\n"
    "#   type=windows -> 带 PE 载荷的包（安装后由 /bin/peload 运行）\n"
    "# 语义（真源 user/vpm/vp_src.c，勿在此处另立规矩）：\n"
    "#   * name 必须唯一（重名报错，因为 /var/lib/vpm/lists/<name>.Packages 按名字落盘）；\n"
    "#   * enabled 只认 0/1；缺省 = 1；\n"
    "#   * url 只认 file:///绝对路径 与 http://；https:// 目前如实报 VP_E_UNSUP；\n"
    "#   * 源顺序 = 行号（order），索引按 name 去重、按 name 升序落盘。\n"
    "\n"
    "# ---- 离线兜底：本地仓库（构建期由 tools/vpm_pack_win.py 写入 /opt/vpm/repo）----\n"
    "type=native  name=local  url=file:///opt/vpm/repo  enabled=1\n"
    "\n"
    "# ---- 开发期夹具地址（tools/vpm_serve.py；发布时替换成真实源 URL）----\n"
    "#   三条覆盖三种生态：native / linux / windows，name 各不重复。\n"
    "#   ★ 夹具起法：py -3 tools/vpm_serve.py --root build64/bigrepo --port 8765\n"
    "#   ★ 服务不可达时 UI 必须逐源报错（mode=failed 一条一条列），不许拿旧缓存装绿。\n"
    "type=native   name=vimtu-dev-native   url=http://10.0.2.2:8765/native   enabled=1\n"
    "type=linux    name=vimtu-dev-linux    url=http://10.0.2.2:8765/linux    enabled=1\n"
    "type=windows  name=vimtu-dev-windows  url=http://10.0.2.2:8765/windows  enabled=1\n"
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


# ==================== ★ v0.13：预置 /home/vimtu + XDG 八件套（桌面程序落盘的**前置条件**）====================
# 为什么必须在这里建（实机证据 + 宿主侧读卷取证，别删这段注释）：
#   * 浏览器/桌面程序以 uid=1000 跑，而 /home 是 root:0755 —— 它自己 mkdir("/home/vimtu") 必然 EPERM。
#     串口实测（v0.13 第一轮）：
#       [DL] dir mkdir=/home/vimtu rc=-1
#       [DL] dir mkdir=/home/vimtu/Downloads rc=-1
#       [DL] open FAILED path=/home/vimtu/Downloads/dl.bin rc=-28   ← 父目录不在，被 fd64 报成 ENOSPC
#   * 用 tests/volreloc64_test.py 的 Vol 读 build64/sysdisk.img（主分区 LBA 32584）的实测结果：
#     "/" 在（ino=0 root:0755），而 /home、/home/vimtu、/home/vimtu/Desktop、/root、
#     /root/Desktop **全部 MISSING** —— 这些目录只在**开机时**由 kernel/userdb64.cpp 的
#     ensure_dir64("/home") 现建，首启时序上根本不能依赖（浏览器先跑就必然撞 EPERM）。
#   ★ 同一条纪律也适用于 XDG 八件套（Desktop/Documents/Downloads/Music/Pictures/Videos/Public/Templates）：
#     /home 是开机时内核以 root:0755 建的，**用户态 uid=1000 建不了它下面的目录**（B1 时踩过：
#     浏览器下载目录就是这么失败的）。所以八件套也必须在**构建期**就在卷里建好 ——
#     内核开机时只是"已存在就跳过"（kernel/userdb64.cpp 的 ensure_user_dirs64），不会替你补建权限。
# 所以按本仓库既有的"给系统卷预置目录"口径（本文件 STATE_DIRS、tools/store_pack_win.py 的
# --writable-roots 同一条纪律）在**建卷时**就把这些目录建好，属主 = 桌面会话身份（不是 0777）。
HOME_UID = 1000                     # kernel/userdb64.cpp 的 vimtu 用户
HOME_GID = 1000
# (卷内路径, uid, gid, mode) —— 顺序必须从根往下（每一项的父目录必须先存在）
HOME_PRESET_DIRS = [
    ("/home",                   0,        0,        0o755),   # 与内核 userdb64.cpp 的 init 同口径
    ("/home/vimtu",             HOME_UID, HOME_GID, 0o755),   # 下载要能往里写：给属主，不给 0777
    # ★ XDG 八件套（顺序与 kernel/userdb64.cpp 的 kXdgDirs64 一致，便于两侧逐条对照）
    ("/home/vimtu/Desktop",     HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Documents",   HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Downloads",   HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Music",       HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Pictures",    HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Videos",      HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Public",      HOME_UID, HOME_GID, 0o755),
    ("/home/vimtu/Templates",   HOME_UID, HOME_GID, 0o755),
]


def preset_home_dirs(vol, quiet=False):
    """幂等预置 HOME_PRESET_DIRS：**已存在就跳过**（不改别人已经定下的属主/模式）。

    ★ 幂等是硬要求：本工具在 build64.sh 的卷链里跑两次（vpm 装卷 + 商店装卷），
      第二次必须一个字节都不改（卷链上每一步都会把整块卷重写一遍）。
    """
    made, kept = [], []
    for path, uid, gid, mode in HOME_PRESET_DIRS:
        if vol.find_dir(path) is not None:
            kept.append(path)
            continue
        parent_path = path.rsplit("/", 1)[0] or "/"
        parent = vol.find_dir(parent_path)
        if parent is None:
            raise RuntimeError("预置 %s 的父目录 %s 不存在（HOME_PRESET_DIRS 的顺序必须从根往下）"
                               % (path, parent_path))
        ino = vol._free_inode()          # 与 VolumeEdit.mkdirs 同一套取号方式
        vol.next_ino = ino
        vol.mkdir(path.rsplit("/", 1)[-1], parent=parent, uid=uid, gid=gid, mode=mode)
        made.append(path)
    if not quiet:
        print("    [home] 预置目录：新建 %s；已存在跳过 %s"
              % (", ".join(made) or "无", ", ".join(kept) or "无"))
    return made


def vol_dir_attr(vol_bytes, path):
    """**独立解析器**（TP._entries，不经过 VolumeEdit）把目录的 (uid, gid, mode) 读回来。

    返回 None = 路径不在或不是目录。uid/gid/mode 的偏移与 make_shellvol._mk_inode 一致
    （75/77/79），mode 掩成 0o7777（卷里存的是 S_IFDIR|mode）。"""
    inodes = struct.unpack_from("<I", vol_bytes, 40)[0]
    cur = 0
    rec = None
    for part in [p for p in TP.alias_vol_path(path).split("/") if p]:
        hit = None
        for i, nm, r in TP._entries(vol_bytes, cur, inodes):
            if nm == part:
                hit = (i, r)
                break
        if hit is None:
            return None
        cur, rec = hit[0], hit[1]
    if rec is None or rec[0] != 2:
        return None
    return (struct.unpack_from("<H", rec, 75)[0],
            struct.unpack_from("<H", rec, 77)[0],
            struct.unpack_from("<H", rec, 79)[0] & 0o7777)


def verify_home_dirs(vol_bytes):
    """回读自证：预置的每一级都必须存在，且 uid/gid/mode 与请求的一致。"""
    bad = []
    for path, uid, gid, mode in HOME_PRESET_DIRS:
        got = vol_dir_attr(vol_bytes, path)
        if got is None:
            bad.append("%s 不存在（或不是目录）" % path)
        elif (got[0], got[1], got[2]) != (uid, gid, mode):
            bad.append("%s 是 uid=%d gid=%d mode=%04o（期望 uid=%d gid=%d mode=%04o）"
                       % (path, got[0], got[1], got[2], uid, gid, mode))
    return bad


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
    ap.add_argument("--no-compact", action="store_true",
                    help="夹具：拼盘时**不**按内容收口卷（保留 --fresh-vol 的容量）。"
                         "给『运行时往卷里写大量状态』的验收用"
                         "（5000 条索引 ≈ 1 MB vpm.db + 3×410 KB lists，收口只留 2 MiB 空闲会撞 ENOSPC）")
    ap.add_argument("--task", default=None,
                    help="夹具：把这份文件装成 /etc/vpm/task（vpm 无参数时逐行执行 = 零键盘验收）")
    # ---- ★ GUI 应用商店 /bin/store（与 --vpm 完全同构的夹具入口）----
    ap.add_argument("--store", default=None,
                    help="GUI 应用商店 ELF（装成 /bin/store，0755；user/store/*.c 的产物）")
    ap.add_argument("--store-task", default=None,
                    help="夹具：把这份文件装成 /etc/store/task（商店无参数时逐行执行 = 零键盘验收）")
    ap.add_argument("--src", action="append", default=[], metavar="HOST:VOL:MODE",
                    help="夹具：额外装一个文件 hostpath:volpath:mode，可重复；"
                         "mode 是八进制串（如 0755/0644）—— 用于 /lib/wm.elf、字库、测试用 .deb 等")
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

    # ---- ★ GUI 应用商店：/bin/store /etc/store/task（与 --vpm / --task 完全同构）----
    if args.store:
        if not os.path.isfile(args.store):
            sys.stderr.write("--store 文件不存在：%s\n" % args.store)
            return 2
        sb = open(args.store, "rb").read()
        if sb[:4] != b"\x7fELF":
            sys.stderr.write("--store 不是 ELF：%s\n" % args.store)
            return 2
        files[STORE_VOL] = (sb, 0o755)
        print("    %-24s = %d B（GUI 应用商店，ring3 静态 ELF64 0755）" % (STORE_VOL, len(sb)))

    if args.store_task:
        if not os.path.isfile(args.store_task):
            sys.stderr.write("--store-task 文件不存在：%s\n" % args.store_task)
            return 2
        stb = open(args.store_task, "rb").read()
        files[STORE_TASK_VOL] = (stb, 0o644)
        print("    %-24s = %d B（夹具：商店无参数时逐行执行）" % (STORE_TASK_VOL, len(stb)))

    # ---- ★ --src：一般化装文件（hostpath:volpath:mode，可重复）----
    #   mode 是八进制串；卷内路径必须以 / 开头（这里不做任何"猜"：格式不对就退出码 2）。
    #   ★ 卷内路径仍会走 tcc_pack_win 的 alias_vol_path（/lib/ -> /usr/lib/、/Fonts/ ->
    #     /System/fonts/、/bin/ -> /usr/bin/ ...），与内核 vfs64 的别名表逐项一致 ——
    #     所以装 "/lib/wm.elf" 在盘上是 /usr/lib/wm.elf，而内核/用户态按 /lib/wm.elf 照样打得开。
    #     verify_vol 用的是同一个别名规则，逐字节回读自检因此仍然对得上。
    for spec in args.src:
        parts = spec.rsplit(":", 2)
        if len(parts) != 3:
            sys.stderr.write("--src 格式应为 hostpath:volpath:mode：%s\n" % spec)
            return 2
        host, volpath, mode_s = parts
        if not volpath.startswith("/"):
            sys.stderr.write("--src 的卷内路径必须以 / 开头：%s\n" % spec)
            return 2
        try:
            mode = int(mode_s, 8)
        except ValueError:
            sys.stderr.write("--src 的 mode 必须是八进制串（如 0755/0644）：%s\n" % spec)
            return 2
        if not os.path.isfile(host):
            sys.stderr.write("--src 的宿主文件不存在：%s\n" % host)
            return 2
        data = open(host, "rb").read()
        files[volpath] = (data, mode)
        print("    %-24s = %d B（--src %s，mode %04o）" % (volpath, len(data), host, mode))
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
    # ★ v0.13：预置 /home + /home/vimtu + XDG 八件套（uid 1000 gid 1000 0755，/home 是 root:0755）。
    #   幂等：卷里已经有的目录原样保留（本工具在卷链里跑两次）。见 HOME_PRESET_DIRS 的注释。
    preset_home_dirs(vol)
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
    # ★ v0.13：目录预置也必须**回读自证**（独立解析器，不看写入时的中间状态）
    bad = verify_home_dirs(out)
    if bad:
        sys.stderr.write("目录预置自检失败：%s\n" % "；".join(bad))
        return 1
    # ★ 打印口径也从 HOME_PRESET_DIRS 生成：以后加目录不会忘记同步这句谎话。
    print("    [home] 目录自检 OK：%d 项（%s）"
          % (len(HOME_PRESET_DIRS), "、".join("%s(%d:%d %04o)" % (p, u, g, m)
                                              for p, u, g, m in HOME_PRESET_DIRS)))

    if args.fixture_img:
        if not args.system:
            sys.stderr.write("--fixture-img 必须同时给 --system\n")
            return 2
        system_bytes = open(args.system, "rb").read()
        target = (args.fresh_vol + PART_MAIN_LBA) if args.fresh_vol > 0 else args.target_sectors
        disk = SV.build_disk(system_bytes, out, target, compact=not args.no_compact)
        with open(args.fixture_img, "wb") as f:
            f.write(disk)
        print("    夹具盘：%s（%d B = %d 扇区；主分区 LBA %d 起%s）"
              % (args.fixture_img, len(disk), target, PART_MAIN_LBA,
                 "；--no-compact 保留容量" if args.no_compact else ""))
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
