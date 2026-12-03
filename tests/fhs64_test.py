"""tests/fhs64_test.py —— ★ v0.13.1（B1 + B2 + B2d/B3）FHS 软链接 / 标准目录树 / 私有目录迁移的验收

被测目标：系统卷**根目录**里 `/bin` `/sbin` `/lib` `/lib64` 四条 **type=3 软链接**，
以及内核 `path_resolve_raw` 新增的**中间段**链接展开能力。

★ 判据纪律一：**读方与写方解耦**。本文件里的解析器是**自己写的**
（不 import `make_shellvol` / `tcc_pack_win` / `fhs_links_win` 任何一个写方），
按 `kernel/vfs64.cpp:79-110` 的盘上偏移逐字节解析 inode —— 写方有 bug 时这里能抓住，而不是陪着一起错。

★ 判据纪律二：**按 (parent, name) 定位，不按裸名**。踩坑记录：第一版按裸名分组，
于是 `/var/lib`、`/usr/lib` 这些同名目录被误判成"重名 inode"（2 条假 FAIL）。
卷没有 dirent 表、目录就是"parent 相同的 inode 线性扫描"，所以唯一性的正确口径是 **(parent, name)**。

三条独立证据链：
  ① **宿主侧卷解析**：`build64/sysdisk.img` 与 `build64/system.img` 的**根目录**下真有 4 条 type=3，
     且 target 逐字节是 `/usr/bin` `/usr/sbin` `/usr/lib` `/usr/lib`，mode 的 S_IFMT 是 0120000；
  ② **客户机串口**：`[FHS] selftest link=/lib64 target=/usr/lib readlink=1 midstat=1 aliasstat=1 ok=1`
     + `[VFS64] link follow seg=lib64 depth=1 target=/usr/lib ok=1`
     （`/lib64` **不在** kPathAlias 里，所以 `midstat=1` 只能靠中间段展开拿到 —— 这是新能力的唯一运行时证据）；
     同时 `aliasstat=1` 反向确认别名层（三层兜底第 1 层）没被 link 能力破坏；
  ③ **反向控制**（默认开，`--no-negative` 关掉）：把副本卷里 `/lib64` 的 inode 类型改成 0（等于删掉那条链接）
     后再跑一次 QEMU，**自检必须变成 ok=0** —— 否则说明判据恒真，那这条判据就是假的。
     反向控制跑同一份 QEMU 参数、同一套判据，只改一个字节。

用法：
  py -3 tests/fhs64_test.py                 # 全套（含反向控制，2 次启动，约 5 分钟）
  py -3 tests/fhs64_test.py --no-negative   # 只跑正向（1 次启动）
  py -3 tests/fhs64_test.py --keep          # 保留临时盘与串口日志（排错用）
退出码：0 = 全过；1 = 有断言失败；2 = 环境问题
"""
import argparse
import os
import re
import shutil
import struct
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import qemuhelp as qh                                            # noqa: E402
import deco64_test as D                                          # noqa: E402

SECTOR = 512
VFS_MAGIC = b"VIMTUFS2"

# 权威偏移（kernel/vfs64.cpp:49-110 + vfs64.h:296-299）
SB_VERSION, SB_TOTAL, SB_ROOT = 8, 20, 24
SB_INODE, SB_INODEN, SB_INOSZ = 36, 40, 44
I_TYPE, I_NAMELEN, I_SIZE, I_D0 = 0, 1, 4, 8
I_PARENT, I_NAME, I_MODE = 28, 40, 79

TYPE_FILE, TYPE_DIR, TYPE_LINK = 1, 2, 3
LINK_MAX = 511

# inode 里存的是**裸名**（`bin`），不是路径（`/bin`）
WANT = {"/bin": "/usr/bin", "/sbin": "/usr/sbin",
        "/lib": "/usr/lib", "/lib64": "/usr/lib"}

ok = True
checks = []


def check(name, cond, detail=""):
    global ok
    ok = ok and bool(cond)
    checks.append((name, bool(cond)))
    print("  [%s] %s %s" % ("PASS" if cond else "FAIL", name, detail), flush=True)


# ---------------------------------------------------------------------------
# 独立解析器：自己在字节里找 VimtuFS2 卷，按盘上格式读 inode 表
# ---------------------------------------------------------------------------
def find_volumes(blob):
    """返回 [(vol_off, sb_dict)]。只认 512 对齐、magic 正确、superblock 自洽的位置。"""
    out = []
    pos = 0
    while True:
        i = blob.find(VFS_MAGIC, pos)
        if i < 0:
            break
        pos = i + 1
        if i % SECTOR != 0 or i + SECTOR > len(blob):
            continue
        sb = dict(ver=struct.unpack_from("<I", blob, i + SB_VERSION)[0],
                  total=struct.unpack_from("<I", blob, i + SB_TOTAL)[0],
                  root=struct.unpack_from("<I", blob, i + SB_ROOT)[0],
                  inode=struct.unpack_from("<I", blob, i + SB_INODE)[0],
                  inoden=struct.unpack_from("<I", blob, i + SB_INODEN)[0],
                  inosz=struct.unpack_from("<I", blob, i + SB_INOSZ)[0])
        if 3 <= sb["ver"] <= 6 and sb["inosz"] in (64, 128) and sb["total"] > 0:
            if sb["inode"] * SECTOR < len(blob) - i:
                out.append((i, sb))
    return out


def scan_inodes(blob, vol_off, sb):
    """独立遍历 inode 表 -> {ino: (type, name, target_or_None, size, mode, parent)}。"""
    base = vol_off + sb["inode"] * SECTOR
    ents = {}
    for ino in range(sb["inoden"]):
        off = base + ino * sb["inosz"]
        if off + sb["inosz"] > len(blob):
            break
        rec = blob[off:off + sb["inosz"]]
        t = rec[I_TYPE]
        if t not in (TYPE_FILE, TYPE_DIR, TYPE_LINK):
            continue
        nl = rec[I_NAMELEN]
        if nl == 0 or nl > 31 or I_NAME + nl > len(rec):
            continue
        try:
            nm = rec[I_NAME:I_NAME + nl].decode("ascii")
        except UnicodeDecodeError:
            continue
        size = struct.unpack_from("<I", rec, I_SIZE)[0]
        mode = struct.unpack_from("<H", rec, I_MODE)[0]
        parent = struct.unpack_from("<I", rec, I_PARENT)[0]
        tgt = None
        if t == TYPE_LINK:
            b0 = struct.unpack_from("<I", rec, I_D0)[0]
            if 0 < size <= LINK_MAX and b0:
                boff = vol_off + b0 * SECTOR
                if boff + size <= len(blob):
                    tgt = blob[boff:boff + size].decode("utf-8", "replace")
        ents[ino] = (t, nm, tgt, size, mode, parent)
    return ents


def volumes_of(path):
    with open(path, "rb") as f:
        blob = f.read()
    return [(off, sb, scan_inodes(blob, off, sb)) for off, sb in find_volumes(blob)]


def root_links(ents, root_ino):
    """{(parent, name): (target, size, mode, ino)} —— 只看**根目录下**的 type=3。"""
    out = {}
    for ino, (t, nm, tgt, size, mode, parent) in ents.items():
        if t == TYPE_LINK and parent == root_ino:
            out[(parent, nm)] = (tgt, size, mode, ino)
    return out


def check_vol_links(tag, path):
    if not os.path.exists(path):
        check("%s 存在（%s）" % (tag, os.path.basename(path)), False, "缺文件")
        return
    vols = volumes_of(path)
    check("%s 里能找到 VimtuFS2 卷" % tag, bool(vols), "找到 %d 个" % len(vols))
    if not vols:
        return
    # 取"根目录 link 最多"的那个卷（system.img 里可能同时有卷与载荷副本）
    off, sb, ents = max(vols, key=lambda v: len(root_links(v[2], v[1]["root"])))
    rl = root_links(ents, sb["root"])
    print("      %s: vol@LBA %d ver=%d root_ino=%d inodes=%d, 根目录 type=3 共 %d 条 -> %s"
          % (tag, off // SECTOR, sb["ver"], sb["root"], sb["inoden"], len(rl),
             ", ".join("%s=%s" % (k[1], (v[0] or "?")) for k, v in sorted(rl.items()))))
    for path_name, want in WANT.items():
        bare = path_name.lstrip("/")
        got = rl.get((sb["root"], bare))
        check("%s 根目录里 %s 是 type=3 且 target=%s" % (tag, path_name, want),
              got is not None and got[0] == want,
              "实际=%r" % (got[0] if got else None))
        if got:
            check("%s %s 的 size==len(target) 且 mode 的 S_IFMT==0120000" % (tag, path_name),
                  got[1] == len(want) and (got[2] & 0o170000) == 0o120000,
                  "size=%d mode=0o%o" % (got[1], got[2]))
    # 唯一性按 (parent, name)：卷没有 dirent 表，重名会让命中顺序取决于扫描顺序
    seen = {}
    for ino, (t, nm, tgt, size, mode, parent) in ents.items():
        want_bare = {k.lstrip("/") for k in WANT}          # ★ 裸名集合（写成内联，避免再犯"路径比裸名"的错）
        if t in (TYPE_FILE, TYPE_DIR, TYPE_LINK) and parent == sb["root"] and nm in want_bare:
            seen.setdefault(nm, []).append(t)
    dup = {k: v for k, v in seen.items() if len(v) > 1}
    check("%s 根目录里 4 个链接名字都没有重名 inode" % tag, not dup, repr(dup))


# ---------------------------------------------------------------------------
# ② v0.13.1 B2：标准目录 + 私有目录迁移落点
#    同样只吃卷字节（独立解析器），不 import 任何写方。
#    ★ 口径提醒：inode 里的名字是**裸名**，路径要靠 parent 链逐段走（B1 踩过"裸名比路径"的坑）。
# ---------------------------------------------------------------------------
B2_DIRS = {
    "/usr/sbin":        0o755,
    "/usr/local":       0o755,
    "/usr/local/bin":   0o755,
    "/usr/local/lib":   0o755,
    "/usr/local/share": 0o755,
    "/var/log":         0o755,
    "/var/cache":       0o755,
    "/var/tmp":         0o777,      # 与 Linux 1777 的已知差异：我们没有 sticky 位
    "/opt":             0o755,      # /opt/vpm 迁走后 /opt 会成为空目录，必须显式建
}
B2_MIGRATE_LINKS = {
    "/mpy":       "/usr/share/vimtu/mpy",
    "/pexcorpus": "/usr/share/vimtu/pexcorpus",
    "/Pictures":  "/usr/share/vimtu/samples",
    "/opt/vpm":   "/var/lib/vpm",
}
# 迁移后**内容必须真的在新位置**（各 packer 经 alias_vol_path 写过去）
B2_CONTENT = [
    "/usr/share/vimtu/mpy/snake.py",          # tools/micropython_pack_win.py 写的 /mpy/snake.py
    "/usr/share/vimtu/samples/redblue.png",    # tools/viewer_pack_win.py 写的 /Pictures/redblue.png
    "/usr/share/vimtu/pexcorpus/tiny.exe",     # tools/peinfo_pack_win.py 写的 /pexcorpus/tiny.exe
    "/var/lib/vpm/repo/Packages",              # tools/vpm_pack_win.py 写的 /opt/vpm/repo/Packages
]

# ★ v0.13.1 B2d + B3：/System 与 /apps 纳入 FHS 标准树
#   与 B2 同一套纪律：老名字 -> 新落点（**整棵子树**），判据按 (parent, name) 沿 parent 链逐段走。
B2D_MIGRATE_LINKS = {"/System": "/usr/share/vimtu", "/apps": "/usr/share/applications"}
# 迁移后**内容必须真的在新位置**：(路径, 期望类型)。前两个与 .lnk 是 type=1，fonts 是 type=2。
B2D_CONTENT = [
    ("/usr/share/vimtu/icons/iconpack.bin",      TYPE_FILE),   # 原 /System/icons/iconpack.bin（图标包）
    ("/usr/share/vimtu/icons/icon_mypc.bin",     TYPE_FILE),   # assets_pack 写的 /etc/icon_mypc.bin（经精确项）
    ("/usr/share/vimtu/fonts",                   TYPE_DIR),    # 字体目录（原 /System/fonts）
    # ★ 实测修正：`/usr/share/applications/` 与里面的 4 个 .lnk **在所有构建产物里都不存在** ——
    #   它们是 app64.cpp 在**开机时**建的（`vfs64_mkdir64("/apps")` 经别名 -> 真的建出
    #   /usr/share/applications，再播种 image-viewer/browser/micropython/text-editor 四个 .lnk）。
    #   构建期跑的是 packer，不执行内核代码。：
    #     * 原来把 `/usr/share/applications/image-viewer.lnk` 放进本表 -> 断言恒假（实测红）；
    #     * 换成 `/usr/share/applications` 目录**同样恒假**（目标目录本身也是开机才建）。
    #   它由 startmenu/appstore 那条链覆盖（`[APP] /apps dir ok` 与 `[APP] reg load n=` 打点）。
    #   ★ 连带事实：构建产物里 `/apps -> /usr/share/applications` 这条软链接的目标**暂时不存在**
    #     （悬空），开机第一次 mkdir 就被填补。与 B1 时 `/sbin -> /usr/sbin` 完全同类，
    #     区别是这个链接有别名层（`/apps/`）兜底，所以运行期不受影响。
]
# 跟着搬过去的目录：壁纸目录必须在 FHS 落点上是真目录
B2D_DIRS = {"/usr/share/vimtu/themes/wallpapers": TYPE_DIR}
# 只在**运行时**才出现的路径（app64 开机播种）：构建期的安装介质镜像里没有 -> 只提示、不判失败
B2D_RUNTIME_ONLY = frozenset(["/usr/share/applications/image-viewer.lnk"])


def find_by_path(ents, root_ino, path):
    """沿 parent 链逐段找（卷没有 dirent 表，只能这样走）。返回 ino 或 None。"""
    cur = root_ino
    for nm in [p for p in path.split("/") if p]:
        hit = None
        for ino, (t, n, tgt, size, mode, parent) in ents.items():
            if parent == cur and n == nm:
                hit = ino
                break
        if hit is None:
            return None
        cur = hit
    return cur


def check_b2_layout(tag, path):
    if not os.path.exists(path):
        check("%s（B2）文件存在" % tag, False, "缺文件")
        return
    vols = volumes_of(path)
    if not vols:
        check("%s（B2）能解析出卷" % tag, False, "")
        return
    off, sb, ents = max(vols, key=lambda v: len(root_links(v[2], v[1]["root"])))
    root = sb["root"]

    # ---- 9 个 FHS 标准目录 ----
    for d, want_mode in sorted(B2_DIRS.items()):
        ino = find_by_path(ents, root, d)
        if ino is None:
            check("%s 目录 %s 存在" % (tag, d), False, "缺")
            continue
        t, nm, tgt, size, mode, parent = ents[ino]
        check("%s 目录 %s 是 type=2 且权限 %04o" % (tag, d, want_mode),
              t == TYPE_DIR and (mode & 0o7777) == want_mode,
              "type=%d mode=0o%o" % (t, mode))

    # ---- 4 条迁移软链接（旧路径 -> 新位置）----
    for old, new in sorted(B2_MIGRATE_LINKS.items()):
        ino = find_by_path(ents, root, old)
        if ino is None:
            check("%s 迁移链接 %s 存在" % (tag, old), False, "缺")
            continue
        t, nm, tgt, size, mode, parent = ents[ino]
        check("%s %s 是 type=3 且 target=%s" % (tag, old, new),
              t == TYPE_LINK and tgt == new, "type=%d target=%r" % (t, tgt))

    # ---- 内容真的在新位置 ----
    for p in B2_CONTENT:
        ino = find_by_path(ents, root, p)
        ok_here = ino is not None and ents[ino][0] == TYPE_FILE
        check("%s 迁移后内容在 %s" % (tag, p), ok_here,
              ("type=%d" % ents[ino][0]) if ino is not None else "没这个路径")

    # ---- 旧路径**不再是真目录**（否则说明 packer 还在往老位置写）----
    for old in sorted(B2_MIGRATE_LINKS):
        ino = find_by_path(ents, root, old)
        if ino is None:
            continue
        check("%s 旧路径 %s 已不是真目录（迁移彻底）" % (tag, old),
              ents[ino][0] != TYPE_DIR, "type=%d" % ents[ino][0])


# ---------------------------------------------------------------------------
# ★ v0.13.1 B2d + B3：/System 与 /apps 纳入 FHS 标准树
#   与 B2 同一套纪律：老名字 -> 新落点（整棵子树），判据一律按 (parent, name) 沿 parent 链
#   逐段走（find_by_path），**不按裸名比较** —— 卷没有 dirent 表，裸名会串（B1 栽过）。
# ---------------------------------------------------------------------------
def check_b2d_layout(tag, path, runtime_only=frozenset()):
    """2 条新迁移链接 + 内容真的在新落点 + 旧路径不再是真目录 + 壁纸目录跟着搬。"""
    if not os.path.exists(path):
        check("%s（B2d）文件存在" % tag, False, "缺文件")
        return
    vols = volumes_of(path)
    if not vols:
        check("%s（B2d）能解析出卷" % tag, False, "")
        return
    off, sb, ents = max(vols, key=lambda v: len(root_links(v[2], v[1]["root"])))
    root = sb["root"]

    # ---- 2 条新迁移软链接：type=3 且 target 逐字节正确（size == len(target)）----
    for old, new in sorted(B2D_MIGRATE_LINKS.items()):
        ino = find_by_path(ents, root, old)
        if ino is None:
            check("%s 迁移链接 %s 存在" % (tag, old), False, "缺")
            continue
        t, nm, tgt, size, mode, parent = ents[ino]
        check("%s %s 是 type=3 且 target=%s" % (tag, old, new),
              t == TYPE_LINK and tgt == new and size == len(new),
              "type=%d target=%r size=%d" % (t, tgt, size))

    # ---- 4 条内容真的落在 FHS 新路径（类型也要对：文件 vs 目录）----
    for p, want_t in B2D_CONTENT:
        ino = find_by_path(ents, root, p)
        if ino is None:
            if p in runtime_only:
                print("  [SKIP] %s 内容在 %s（运行时才播种，构建期镜像里没有）" % (tag, p), flush=True)
                continue
            check("%s 迁移后内容在 %s" % (tag, p), False, "没这个路径")
            continue
        t = ents[ino][0]
        kind = "type=1(文件)" if want_t == TYPE_FILE else ("type=2(目录)" if want_t == TYPE_DIR else "type=%d" % want_t)
        check("%s 迁移后内容在 %s（%s）" % (tag, p, kind), t == want_t, "type=%d" % t)

    # ---- 跟着搬过去的目录（壁纸目录必须是 type=2）----
    for p, want_t in sorted(B2D_DIRS.items()):
        ino = find_by_path(ents, root, p)
        check("%s 目录 %s 是 type=%d" % (tag, p, want_t),
              ino is not None and ents[ino][0] == want_t,
              ("type=%d" % ents[ino][0]) if ino is not None else "没这个路径")

    # ---- 旧路径**不再是真目录**（否则说明 packer 还在往老位置写）----
    for old in sorted(B2D_MIGRATE_LINKS):
        ino = find_by_path(ents, root, old)
        if ino is None:
            continue
        t = ents[ino][0]
        check("%s 旧路径 %s 已不是真目录（迁移彻底）" % (tag, old), t != TYPE_DIR, "type=%d" % t)


# ---------------------------------------------------------------------------
# 反向控制：把副本卷根目录里某条 link 的 type 改成 0（= 删掉）
# ---------------------------------------------------------------------------
def kill_link(img_path, bare_name):
    with open(img_path, "r+b") as f:
        blob = bytearray(f.read())
        vol_off, sb = None, None
        for o, s in find_volumes(bytes(blob)):
            vol_off, sb = o, s
        if vol_off is None:
            return False
        base = vol_off + sb["inode"] * SECTOR
        for ino in range(sb["inoden"]):
            off = base + ino * sb["inosz"]
            if off + sb["inosz"] > len(blob):
                break
            if blob[off + I_TYPE] != TYPE_LINK:
                continue
            if struct.unpack_from("<I", blob, off + I_PARENT)[0] != sb["root"]:
                continue
            nl = blob[off + I_NAMELEN]
            nm = bytes(blob[off + I_NAME:off + I_NAME + nl]).decode("ascii", "replace")
            if nm == bare_name:                      # ★ 裸名，且必须挂在根目录下
                blob[off + I_TYPE] = 0               # 等于删掉：内核按空槽跳过
                f.seek(0)
                f.write(bytes(blob))
                return True
    return False


def run_vm(qemu, disk_src, tag, work):
    """起一次 QEMU，返回串口全文（None = 启动失败）。"""
    img = os.path.join(work, "disk_%s.img" % tag)
    serial = os.path.join(work, "run_%s.log" % tag)
    shutil.copyfile(disk_src, img)
    if tag == "negative":
        moved = kill_link(img, "lib64")
        print("    反向控制：把 /lib64 的 inode type 改成 0 -> %s" % ("成功" if moved else "★失败"))
        if not moved:
            return None
    proc = None
    try:
        port = qh.free_port()
        proc, mon = D.start(qemu, img, serial, port)
        log_fn = lambda: D.log_of(serial)                          # noqa: E731
        t0 = time.time()
        while time.time() - t0 < 300:
            seg = log_fn()
            if "[FHS] selftest" in seg or "[PANIC64] stop=" in seg:
                break
            if proc.poll() is not None:
                break
            time.sleep(0.5)
        # 再等一会儿，让 [VFS64] link follow 打点与后续启动输出都落盘
        t1 = time.time()
        while time.time() - t1 < 20:
            time.sleep(0.5)
        return log_fn()
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except Exception:
                proc.kill()


RE_SELF = (r"\[FHS\] selftest link=(\S+) target=(\S+) readlink=(\d+) "
           r"midstat=(\d+) aliasstat=(\d+) ok=(\d+)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--no-negative", action="store_true", help="跳过反向控制（省一次启动）")
    args = ap.parse_args()

    sysdisk = os.path.join(ROOT, "build64", "sysdisk.img")
    system = os.path.join(ROOT, "build64", "system.img")
    qemu = D.find_qemu(args.qemu)

    print("=== v0.13.1 B1：FHS 基础软链接（/bin /sbin /lib /lib64）===")
    print("    sysdisk=%s system=%s qemu=%r"
          % (os.path.exists(sysdisk), os.path.exists(system), qemu))

    # ---------- ① 宿主侧卷解析（自写独立解析器）----------
    print("\n--- ① 宿主侧：根目录真有 4 条 type=3 软链接 ---")
    check_vol_links("sysdisk", sysdisk)
    check_vol_links("system", system)

    # ---------- ② v0.13.1 B2：标准目录 + 私有目录迁移落点 ----------
    print("\n--- ② 宿主侧：9 个 FHS 目录 + 4 条迁移链接 + 内容已在新位置 ---")
    check_b2_layout("sysdisk", sysdisk)
    check_b2_layout("system", system)

    # ---------- ②b ★ v0.13.1 B2d + B3：/System 与 /apps 纳入 FHS 标准树 ----------
    print("\n--- ②b 宿主侧：/System -> /usr/share/vimtu、/apps -> /usr/share/applications ---")
    check_b2d_layout("sysdisk", sysdisk)
    # 安装介质那一份**没有运行时播种的 .lnk**（/apps/*.lnk 由 app64 开机写进系统卷），故只提示不判失败
    check_b2d_layout("system", system, runtime_only=B2D_RUNTIME_ONLY)

    if not qemu or not os.path.exists(sysdisk):
        print("\n环境问题：qemu=%r sysdisk=%r -> 跳过 QEMU 部分"
              % (qemu, os.path.exists(sysdisk)))
        npass = sum(1 for _, c in checks if c)
        print("\n=== RESULT: %s === checks=%d ok=%d fail=%d"
              % ("PASS" if ok else "FAIL", len(checks), npass, len(checks) - npass))
        return 2

    work = tempfile.mkdtemp(prefix="vimtu64_fhs_")
    try:
        # ---------- ② 客户机串口 ----------
        print("\n--- ② 客户机：运行时自检（中间段展开 + readlink + 别名未被破坏）---")
        seg = run_vm(qemu, sysdisk, "positive", work)
        if seg is None:
            check("② 起 VM（正向）", False, "启动失败")
        else:
            m = re.search(RE_SELF, seg)
            check("② 串口出现 `[FHS] selftest`（开机自检真的跑了）", m is not None,
                  (m.group(0)[:110] if m else "没等到该行（卷未挂载？）"))
            if m:
                check("② readlink(/lib64) 返回了目标（盘上真有 type=3）",
                      m.group(3) == "1", "readlink=%s target=%s" % (m.group(3), m.group(2)))
                check("② target == /usr/lib", m.group(2) == "/usr/lib", m.group(2))
                check("② stat(/lib64/wm.elf) 成功 —— 中间段链接被展开（B1 新能力）",
                      m.group(4) == "1", "midstat=%s" % m.group(4))
                check("② stat(/bin/vpm) 成功 —— 别名层（第 1 层兜底）没被破坏",
                      m.group(5) == "1", "aliasstat=%s" % m.group(5))
                check("② 自检总判定 ok=1", m.group(6) == "1", "ok=%s" % m.group(6))
            f = re.search(r"\[VFS64\] link follow seg=(\S+) depth=(\d+) target=(\S+) ok=1", seg)
            check("② 串口出现 `[VFS64] link follow`（展开打点，可断言的运行时证据）",
                  f is not None, (f.group(0) if f else "没等到该行"))
            if f:
                check("② 被展开的中间段是 lib64（别名表里没有它 -> 只能走 link）",
                      f.group(1).strip("/") == "lib64", f.group(1))
                check("② 展开目标 /usr/lib", f.group(3) == "/usr/lib", f.group(3))
            check("② 全程无 PANIC", "[PANIC64] stop=" not in seg)
            check("② 没有触发 ELOOP（没造出环形链接）", "[VFS64] eloop" not in seg)

        # ---------- ③ 反向控制 ----------
        if not args.no_negative:
            print("\n--- ③ 反向控制：删掉 /lib64 后，同一条判据必须变成 ok=0 ---")
            seg2 = run_vm(qemu, sysdisk, "negative", work)
            if seg2 is None:
                check("③ 起 VM（反向）", False, "启动失败")
            else:
                m2 = re.search(RE_SELF, seg2)
                check("③ 反向控制里自检仍打印（不是直接崩了）", m2 is not None,
                      (m2.group(0)[:110] if m2 else "没等到该行"))
                if m2:
                    check("③ 删掉 /lib64 后 readlink=0（判据能区分有没有链接）",
                          m2.group(3) == "0", "readlink=%s" % m2.group(3))
                    check("③ 删掉 /lib64 后 ok=0（判据不是恒真）",
                          m2.group(6) == "0", "ok=%s" % m2.group(6))
                    check("③ 但 /bin 的别名路径仍可用（aliasstat=1，删除只影响那一条）",
                          m2.group(5) == "1", "aliasstat=%s" % m2.group(5))
                check("③ 反向控制全程无 PANIC", "[PANIC64] stop=" not in seg2)
    finally:
        if args.keep:
            print("\n（--keep）临时目录保留：%s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)

    npass = sum(1 for _, c in checks if c)
    print("\n=== RESULT: %s === checks=%d ok=%d fail=%d"
          % ("PASS" if ok else "FAIL", len(checks), npass, len(checks) - npass))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
