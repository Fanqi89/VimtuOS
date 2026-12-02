#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/tcc_pack_win.py - ★ A4-2b：把 TinyCC 与它的头/库装进 **VimtuFS2 系统卷**

本脚本是 tools/make_shellvol.py 的"扩展版离线造卷器"，只做两件事：
  1) 在 A4-1 那份"带 /bin/shell.bin 的系统卷"基础上，**再加一棵 /tcc 树**（tcc 本体、
     系统头、libtcc1.a、极小 libc/crt）与 /bin/tcc（装载驱动）、/hello（演示产物）；
  2) 写完之后**独立回读校验**：逐文件按 inode 的直接块 / 一级间接 / **二级间接**解析回来，
     与写进去的字节逐字节比对。

为什么要单开一个脚本（不改 make_shellvol.py）：
  * make_shellvol.py 的离线写入器只实现了"直接块 + 一级间接"（**单文件 ≤ 132 块 = 67584 B**），
    而 tcc.bin 是 568 块（282 KB）—— 卷格式（kernel/vfs64.h/.cpp）本来就有二级间接（dind），
    v4 inode 的 dind 在**偏移 71**（参见 kernel/vfs64.cpp:70 的注释），本脚本把这一层补上；
  * 卷的其它内容（/bin/shell.bin、/etc/sh64hello.txt、/tmp）与 A4-1 完全一致，且**复用**
    make_shellvol.py 的 Volume 类（直接 import 它的源码文件，避免格式定义散成两份）。

用法（与 make_shellvol.py 同口径，多两个 --tcc 相关参数）：
    py -3 tools/tcc_pack_win.py --shell build64/shell.bin --bin-tcc build64/tcc \\
          --tcc build64/tcc.bin --stage build64/tcc_stage --hello build64/tcc_demo_hello \\
          --demo-dir user/apps/tcc --vol build64/tccvol.img
    py -3 tools/tcc_pack_win.py ... --system build64/system.img --disk build64/sysdisk.img

退出码：0 = 成功（含回读自检）；2 = 参数/输入问题；1 = 自检失败。
"""
import argparse
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SECTOR = 512
VFS_DIRECT_BLOCKS = 4
VFS_INDIRECT_PTRS = 128
VFS_L2_FIRST_BLOCK = VFS_DIRECT_BLOCKS + VFS_INDIRECT_PTRS          # 132
VFS_DIND_CHILDREN = 128
VFS_INODE_BYTES = 128
VFS_I_DIND = 71                                                    # v4：二级间接块指针
VFS_I_PARENT = 28
VFS_I_SIZE = 4
S_IFDIR = 0o040000
KIND_DIR = 2
KIND_ELF = 4
S_IFREG = 0o100000
KIND_TEXT = 5

# ★ 收口修（B5 测试暴露）：**解析器必须扛得住"被删除 inode 的残留槽"**。
#   实测根因（不是本工具的锅，但本工具是唯一崩的地方）：内核 kernel/vfs64.cpp:2552 的
#     `uint8_t empty[VFS64_INODE_BYTES_MAX]; ... inode_store(idx, empty)`
#   没有先 zero_bytes 就把 **128 字节未清零的内核栈**写进被删 inode 的槽位。
#   于是 `make clean` 删掉 main.o/util.o/hello 之后，这三个槽里是随机字节：
#   实测 rec[0]=0xC8(200)、rec[1]=0x34(52)、名字字段非 ASCII（\xbd&/\x80...）；
#   老代码 `rec[40:40+rec[1]].decode("ascii")` 直接 UnicodeDecodeError（宿主侧测试崩）。
#   健壮口径（与内核 inode_ok() 的校验同向）：type ∉ {1=文件,2=目录} -> 不是有效项；
#   名字长度 0 或 > 31（VFS64_NAME_MAX）-> 越界；名字非 ASCII -> 残渣。三种都**安全跳过**。
VFS_I_TYPE = 0
VFS_I_NAMELEN = 1
VFS_I_NAME = 40
VFS_NAME_MAX = 31                     # kernel/vfs64.h 的 VFS64_NAME_MAX（v3/v4）
VFS_I_D0 = 8                          # 直接块 0（软链接的目标块就挂在这里）
VFS64_TYPE_FILE = 1                   # kernel/vfs64.cpp 的 VFS64_TYPE_FILE
VFS64_TYPE_DIR = 2                    # VFS64_TYPE_DIR
VFS64_TYPE_LINK = 3                   # ★ v0.13.1：VFS64_TYPE_LINK（软链接，v0.7.0 起内核已实现）
VFS64_LINK_MAX = 511                  # 软链接目标上限 = 单个数据块 512 B - 1（同 vfs64_symlink64）


def _load_shellvol():
    """把 tools/make_shellvol.py 当模块加载（复用它的 Volume 类与 build_disk）。"""
    path = os.path.join(HERE, "make_shellvol.py")
    spec = importlib.util.spec_from_file_location("make_shellvol", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


SV = _load_shellvol()


class Volume2(SV.Volume):
    """在 make_shellvol.Volume 上加一层：单文件支持二级间接（dind），上限 = 内核的 8 MiB。"""

    def write_file(self, name, data, parent=0, uid=0, gid=0, mode=0o644, kind=None):
        nblk = (len(data) + SECTOR - 1) // SECTOR
        if nblk <= VFS_L2_FIRST_BLOCK:
            return SV.Volume.write_file(self, name, data, parent, uid, gid, mode, kind)
        if nblk > VFS_L2_FIRST_BLOCK + VFS_DIND_CHILDREN * VFS_INDIRECT_PTRS:
            raise ValueError("文件超过 VimtuFS2 单文件上限（%d 块）" % nblk)
        self._reserve_for_file(nblk)      # ★ v0.10.9：一次预留，避免写一半被重排打乱块号

        blocks = []
        for i in range(nblk):
            blk = self._alloc_blk()
            blocks.append(blk)
            chunk = data[i * SECTOR:(i + 1) * SECTOR]
            off = self._blk_off(blk)
            self.buf[off:off + len(chunk)] = chunk

        direct = blocks[:VFS_DIRECT_BLOCKS]
        rest = blocks[VFS_DIRECT_BLOCKS:]
        ind = 0
        if rest:
            ind = self._alloc_blk()
            head = rest[:VFS_INDIRECT_PTRS]
            for i in range(VFS_INDIRECT_PTRS):
                self._wr32(ind, 4 * i, head[i] if i < len(head) else 0)
            rest = rest[VFS_INDIRECT_PTRS:]

        dind = 0
        if rest:
            dind = self._alloc_blk()
            for c in range(VFS_DIND_CHILDREN):
                part = rest[c * VFS_INDIRECT_PTRS:(c + 1) * VFS_INDIRECT_PTRS]
                if not part:
                    self._wr32(dind, 4 * c, 0)
                    continue
                child = self._alloc_blk()
                self._wr32(dind, 4 * c, child)
                for i in range(VFS_INDIRECT_PTRS):
                    self._wr32(child, 4 * i, part[i] if i < len(part) else 0)

        if kind is None:
            kind = KIND_ELF if data[:4] == b"\x7fELF" else KIND_TEXT
        ino = self.next_ino
        self.next_ino += 1
        self._mk_inode(ino, 1, len(data),
                       {"direct": direct, "ind": ind, "dind": dind},
                       parent, uid, gid, S_IFREG | mode, kind, name)
        return ino


# ---------------------------------------------------------------------------
# ★ A4-4：VolumeEdit —— "在一块**已存在**的 VimtuFS2 v4 卷镜像上继续写文件" 的离线编辑器
#
# 为什么需要它：本批的交付是"多个工具各自把自己的文件装进**同一块**系统卷"（tcc 的脚本先造出
# 基础卷 -> lua 的脚本加上 /bin/lua + /lib/lua.bin + /tcc/demo/*.lua -> gzip 的脚本再加上
# /bin/gzip、/bin/gunzip 与 1 MiB 试验文件）—— 谁都不该重写别人那棵树。
# v4 卷的几何（位图/inode 表/数据区起点）由**总扇区数**唯一决定（与 make_shellvol.Volume 完全
# 同一套公式，本类继承 Volume2 就是为了共用），所以这里把装进来的字节覆盖回去、从位图重建
# "已用块"集合、再按空闲 inode 槽继续分配 —— 不需要动格式里的任何一个字段定义。
# ---------------------------------------------------------------------------
# ==================== ★ v0.6.0：系统卷目录重排的落点映射 ====================
# 与 kernel/vfs64.cpp 的 kPathAlias 一一对应。所有 pack 脚本都通过 VolumeEdit 写卷，
# 所以这里做一次映射，20 多个 tools/*_pack_win.py 的字面落点**一行都不用改**。
VOL_ALIAS = [
    # ---- 精确项：根目录那 13 个散落演示文件 -> /usr/share/demo（与 kernel/vfs64.cpp 表一致）----
    ("/musl_hello.elf", "/usr/share/demo/musl_hello.elf"),
    ("/dynhello.elf",   "/usr/share/demo/dynhello.elf"),
    ("/filedemo.elf",   "/usr/share/demo/filedemo.elf"),
    ("/proc64.elf",     "/usr/share/demo/proc64.elf"),
    ("/pipe64.elf",     "/usr/share/demo/pipe64.elf"),
    ("/xmmsse.elf",     "/usr/share/demo/xmmsse.elf"),
    ("/evshm.elf",      "/usr/share/demo/evshm.elf"),
    ("/sig64.elf",      "/usr/share/demo/sig64.elf"),
    ("/epipe.elf",      "/usr/share/demo/epipe.elf"),
    ("/hello.vap",      "/usr/share/demo/hello.vap"),
    ("/hello.elf",      "/usr/share/demo/hello.elf"),
    ("/spin.elf",       "/usr/share/demo/spin.elf"),
    ("/hello",          "/usr/share/demo/hello"),
    ("/etc/iconpack.bin",     "/System/icons/iconpack.bin"),
    ("/etc/icon_mypc.bin",    "/System/icons/icon_mypc.bin"),
    ("/etc/icon_term.bin",    "/System/icons/icon_term.bin"),
    ("/etc/icon_start.bin",   "/System/icons/icon_start.bin"),
    ("/etc/icon_recycle.bin", "/System/icons/icon_recycle.bin"),
    ("/etc/logo.bin",         "/System/icons/logo.bin"),
    ("/Fonts-open/",          "/System/fonts/"),
    ("/make-demo/",           "/usr/share/demo/make-demo/"),
    ("/opt/vpkg/",            "/var/vpkg/"),
    ("/Wallpapers/",          "/System/themes/wallpapers/"),
    ("/Avatars/",             "/System/themes/avatars/"),
    ("/Fonts/",               "/System/fonts/"),
    ("/icons/",               "/System/icons/"),
    ("/www/",                 "/usr/share/www/"),
    ("/tcc/",                 "/usr/lib/tcc/"),
    ("/bin/",                 "/usr/bin/"),
    ("/lib/",                 "/usr/lib/"),
]


def alias_vol_path(path):
    """旧落点 -> 新落点；不命中原样返回。"""
    if not path or not path.startswith("/"):
        return path
    for frm, to in VOL_ALIAS:
        cn = len(frm.rstrip("/"))
        if path[:cn] != frm[:cn]:
            continue
        if len(path) > cn and path[cn] != "/":
            continue
        rest = path[cn:]
        if not rest:
            return to.rstrip("/")
        return to + rest.lstrip("/") if to.endswith("/") else to + rest
    return path


class VolumeEdit(Volume2):
    def load(self, img):
        """把一块已存在的卷镜像装进来（几何/超级块原样保留；只重建分配器状态）。"""
        want = self.total * SECTOR
        self.buf[:] = b"\0" * want
        self.buf[:min(len(img), want)] = img[:want]
        self.used = set()
        for m in range(self.bmn):
            off = (self.bitmap_start + m) * SECTOR
            blk = self.buf[off:off + SECTOR]
            for k in range(SV.VFS_BITMAP_BLK_BITS):
                if (blk[k >> 3] >> (k & 7)) & 1:
                    b = m * SV.VFS_BITMAP_BLK_BITS + k
                    if b < self.total:          # ★ v0.10.9：夹掉"分区外"的位（同 make_shellvol）
                        self.used.add(b)

    def inode_rec(self, i):
        off = self.inode_start * SECTOR + i * VFS_INODE_BYTES
        return self.buf[off:off + VFS_INODE_BYTES]

    def _free_inode(self):
        for i in range(1, self.inodes):          # inode 0 = 根目录，永不分配
            if self.inode_rec(i)[0] == 0:
                return i
        raise ValueError("inode 用完（%d 个）" % self.inodes)

    def find_dir(self, path):
        """按路径找目录 inode（\"/\" 也认）；找不到返回 None。"""
        path = alias_vol_path(path)      # ★ v0.6.0 落点映射
        cur = 0
        for part in [p for p in path.split("/") if p]:
            hit = None
            for i in range(self.inodes):
                rec = self.inode_rec(i)
                if rec[0] != 2:
                    continue
                if struct.unpack_from("<I", rec, VFS_I_PARENT)[0] != cur:
                    continue
                if _rec_name(rec) == part:                 # 残留槽 -> None != part，安全跳过
                    hit = i
                    break
            if hit is None:
                return None
            cur = hit
        return cur

    def find_child_any(self, parent, name):
        """在 parent 下找**任何类型**（1/2/3）的同名项：返回 (inode 号, inode 记录) 或 None。

        ★ v0.13.1 撞名保护的基础：真正的 dirent 表不存在（目录 = parent 相同的 inode 线性扫描），
          所以"同名"除了真目录/真文件，还可能是 type=3 软链接 —— 而 find_dir()/mkdirs() 只认
          type==2，会把 link 当成"目录不存在"。
        """
        for i in range(self.inodes):
            rec = self.inode_rec(i)
            if rec[0] not in (VFS64_TYPE_FILE, VFS64_TYPE_DIR, VFS64_TYPE_LINK):
                continue                       # 空槽/残留槽（_rec_name 会返回 None，这里先省一次解码）
            if struct.unpack_from("<I", rec, VFS_I_PARENT)[0] != parent:
                continue
            if _rec_name(rec) == name:
                return i, rec
        return None

    def _collision_msg(self, path, cur, part, ino, rec):
        """撞名时的报错文案（带 path / 名字 / 撞的类型 / link 指向哪里）。

        为什么宁可构建失败也不静默造重名：卷没有 dirent 表，find_child 命中谁取决于 inode 顺序，
        "静默新建一个同名目录"只会把同名项藏起来 —— 运行时 `ls /bin` 看到哪个都是碰运气。
        """
        typ = rec[VFS_I_TYPE]
        tname = {VFS64_TYPE_FILE: "type=1(文件)", VFS64_TYPE_DIR: "type=2(目录)",
                 VFS64_TYPE_LINK: "type=3(软链接)"}.get(typ, "type=%d" % typ)
        extra = ""
        if typ == VFS64_TYPE_LINK:
            tgt = rec_link_target(bytes(self.buf), rec)
            extra = "（该软链接指向 %r）" % tgt
        return ("卷内撞名，拒绝继续：path=%s 在目录 inode %d 下已有同名项 %r（inode %d，%s）%s；"
                "本工具不会新建同名目录把它遮住"
                % (path, cur, part, ino, tname, extra))

    def mkdirs(self, path, mode=0o755):
        """逐级建目录（已存在就复用）；返回最后一级目录的 inode。

        ★ v0.13.1：**撞名保护**。"要新建这一级"之前先扫一遍"parent == cur 且同名"的槽：
          命中的是 type=3（软链接）或 type=1（文件）时抛 RuntimeError —— 因为那不是目录，
          而新建一个同名目录会让两者并存（找不到 / 找错，取决于 inode 顺序）。
        """
        path = alias_vol_path(path)      # ★ v0.6.0 落点映射
        cur = self.find_dir("/")
        if cur is None:
            raise ValueError("卷里没有根目录（img 不是 VimtuFS2 卷？）")
        for part in [p for p in path.split("/") if p]:
            nxt = None
            for i in range(self.inodes):
                rec = self.inode_rec(i)
                if rec[0] != 2:
                    continue
                if struct.unpack_from("<I", rec, VFS_I_PARENT)[0] != cur:
                    continue
                if _rec_name(rec) == part:
                    nxt = i
                    break
            if nxt is None:
                # ★ 撞名保护：先看有没有**非目录**的同名项（link / 文件）
                hit = self.find_child_any(cur, part)
                if hit is not None:
                    raise RuntimeError(self._collision_msg(path, cur, part, hit[0], hit[1]))
                ino = self._free_inode()
                self.next_ino = ino
                self.mkdir(part, parent=cur, mode=mode)
                nxt = ino
            cur = nxt
        return cur

    def put(self, path, data, mode=0o644, kind=None):
        """把 data 写到卷里 path（父目录自动建）；返回写入的 inode 号。"""
        path = alias_vol_path(path)      # ★ v0.6.0 落点映射
        parts = [p for p in path.split("/") if p]
        if not parts:
            raise ValueError("put 的路径不能是根：%r" % path)
        d = self.mkdirs("/".join(parts[:-1]))
        # 同名文件先删掉（卷不覆盖重名项）——直接清 inode 记录（块不回收：离线卷一次成型，够用）
        for i in range(self.inodes):
            rec = self.inode_rec(i)
            if rec[0] == 1 and struct.unpack_from("<I", rec, VFS_I_PARENT)[0] == d and \
               _rec_name(rec) == parts[-1]:                # 残留槽 != 任何名字，安全跳过
                self.buf[self.inode_start * SECTOR + i * VFS_INODE_BYTES:
                         self.inode_start * SECTOR + (i + 1) * VFS_INODE_BYTES] = b"\0" * VFS_INODE_BYTES
        ino = self._free_inode()
        self.next_ino = ino
        self.write_file(parts[-1], data, parent=d, mode=mode, kind=kind)
        return ino

    # ==================== ★ v0.13.1：软链接（type=3）====================
    def symlink(self, path, target, mode=0o777, no_alias=False):
        """在**已存在的卷**里建软链接 path -> target（type=3）；返回新 inode 号。

        磁盘表示见 kernel/vfs64.cpp:5328-5394（vfs64_symlink64）：type=3、size=目标字节数、
        目标字节在 direct[0] 那一块的**前 size 字节**、mode = S_IFLNK | 0777。
        ★ `mode` 形参目前**不生效**（只为将来收窄权限留口子）：内核的 vfs64_symlink64 恒写
          S_IFLNK | 0777（再 & ~umask），宿主侧照抄同一口径才不会出现"两边写出来的卷不一样"。

        语义（与内核一致）：path 必须**不存在**（EEXIST 口径）；父目录必须存在（或可建）。
        ★ v0.13.1 撞名保护：同名项是 type=1/2/3 时一律 RuntimeError —— 真文件/真目录绝不能被
          链接遮住，已有的链接也绝不静默改写目标（要改必须先删）。
        ★ `no_alias=True`：**不做** v0.6.0 的落点映射，按字面路径建链接。为什么需要它：
          VOL_ALIAS 里有前缀项 ("/bin/", "/usr/bin/")，而 alias_vol_path("/bin") 会返回
          "/usr/bin"（末尾 '/' 被 rstrip）—— 于是"在 /bin 建链接"变成了"在已有的 /usr/bin
          目录上建链接"，撞名保护会如实报错。FHS 链接（/bin、/lib …）要的就是**字面**路径。
        """
        if not no_alias:
            path = alias_vol_path(path)      # ★ v0.6.0 落点映射（/lib -> /usr/lib 等）
        parts = [p for p in path.split("/") if p]
        if not parts:
            raise ValueError("symlink 的路径不能是根：%r" % path)
        d = self.mkdirs("/".join(parts[:-1]))     # 父目录不存在 -> 建（撞名 -> RuntimeError）
        hit = self.find_child_any(d, parts[-1])
        if hit is not None:
            raise RuntimeError(self._collision_msg(path, d, parts[-1], hit[0], hit[1]))
        ino = self._free_inode()
        self.next_ino = ino
        super().symlink(parts[-1], target, parent=d)
        return ino


# ---------------------------------------------------------------------------
# 回读自检：**独立**按卷格式把文件读回来（直接块 -> ind -> dind 三级都走一遍）
# ---------------------------------------------------------------------------
def _inode_rec(vol, ino):
    ino_start = struct.unpack_from("<I", vol, 36)[0]
    off = ino_start * SECTOR + ino * VFS_INODE_BYTES
    return vol[off:off + VFS_INODE_BYTES]


def _rec_name(rec):
    """从一条 inode 记录里安全取名字：不是有效项就返回 None（调用方跳过）。
    三条过滤（顺序 = 从便宜到贵，也正好覆盖实测到的三种残留形态）：
      * `type ∉ {1,2,3}`：空槽/垃圾槽 —— 实测被删槽里是 0xC8（未清零的内核栈）；
        3 = 软链接（v0.13.1 起放行，此前被当垃圾槽丢弃）；
      * `namelen` 0 或 > 31：越界/垃圾 —— 实测 0x34 = 52；
      * 名字含非 ASCII 字节：残渣 —— 实测 `\\xbd&/\\x80...`（老代码就在这行崩）。"""
    if rec[VFS_I_TYPE] not in (VFS64_TYPE_FILE, VFS64_TYPE_DIR, VFS64_TYPE_LINK):
        return None
    n = rec[VFS_I_NAMELEN]
    if n == 0 or n > VFS_NAME_MAX or VFS_I_NAME + n > len(rec):
        return None
    try:
        return rec[VFS_I_NAME:VFS_I_NAME + n].decode("ascii")
    except UnicodeDecodeError:
        return None


def used_blocks(vol):
    """从卷位图重建"已用块"集合（与 VolumeEdit.load() 同一口径：位图起点/块数取自超级块）。
    用途见 `entry_live()`：识别**幽灵 inode**（记录还在、块已被释放）。"""
    bitmap_start = struct.unpack_from("<I", vol, 28)[0]
    bmn = struct.unpack_from("<I", vol, 32)[0]
    used = set()
    total_blocks = struct.unpack_from("<I", vol, 20)[0]
    for m in range(bmn):
        off = (bitmap_start + m) * SECTOR
        blk = vol[off:off + SECTOR]
        for k in range(SV.VFS_BITMAP_BLK_BITS):
            if (blk[k >> 3] >> (k & 7)) & 1:
                b = m * SV.VFS_BITMAP_BLK_BITS + k
                if b < total_blocks:        # ★ v0.10.9：夹掉"分区外"的位
                    used.add(b)
    return used


def entry_live(rec, used):
    """活项判定（**第二种**残留形态的兜底）：记录指向的元数据块（直接 4 + ind + dind）
    必须都还在位图里。`unlink`/`rmdir` 会先 `free_file_blocks()` 再清 inode 槽；内核那个
    "没清零就写回"的 bug 若把**本文件 inode 的旧字节**留进槽里，槽看起来完全合法（type/名字/
    长度/CRC 都对），只有"块已经不在位图里"能把它认出来 —— 不认出来的话宿主会把一个已被
    删除的文件"读回来"（而且读出的是已被其它文件复用的块）。"""
    for b in _rec_meta_blocks(rec):
        if b and b not in used:
            return False
    return True


def _rec_meta_blocks(rec):
    """记录里的元数据块号（直接块 + 一级间接 + 二级间接；间接块里的数据块由 _read_file 展开）。"""
    out = [struct.unpack_from("<I", rec, 8 + 4 * d)[0] for d in range(VFS_DIRECT_BLOCKS)]
    out.append(struct.unpack_from("<I", rec, 24)[0])
    out.append(struct.unpack_from("<I", rec, VFS_I_DIND)[0])
    return out


def _entries(vol, parent, inodes, used=None):
    out = []
    for i in range(inodes):
        rec = _inode_rec(vol, i)
        if rec[0] == 0:
            continue
        if struct.unpack_from("<I", rec, VFS_I_PARENT)[0] != parent:
            continue
        nm = _rec_name(rec)
        if nm is None:
            continue                                   # 残留/垃圾槽：跳过（不是崩）
        if used is not None and not entry_live(rec, used):
            continue                                   # 幽灵 inode（块已释放）：不是活文件
        out.append((i, nm, rec))
    return out


def _read_file(vol, rec, total):
    size = struct.unpack_from("<I", rec, VFS_I_SIZE)[0]
    blocks = [struct.unpack_from("<I", rec, 8 + 4 * d)[0] for d in range(VFS_DIRECT_BLOCKS)]
    ind = struct.unpack_from("<I", rec, 24)[0]
    if ind:
        for k in range(VFS_INDIRECT_PTRS):
            blocks.append(struct.unpack_from("<I", vol, ind * SECTOR + 4 * k)[0])
    dind = struct.unpack_from("<I", rec, VFS_I_DIND)[0]
    if dind:
        for c in range(VFS_DIND_CHILDREN):
            child = struct.unpack_from("<I", vol, dind * SECTOR + 4 * c)[0]
            if not child:
                continue
            for k in range(VFS_INDIRECT_PTRS):
                blocks.append(struct.unpack_from("<I", vol, child * SECTOR + 4 * k)[0])
    data = bytearray()
    for b in blocks:
        if len(data) >= size:
            break
        if b == 0:
            continue
        if b >= total:
            raise ValueError("块号越界：%d" % b)
        data += vol[b * SECTOR:(b + 1) * SECTOR]
    return bytes(data[:size])


# ==================== ★ v0.13.1：软链接（type=3）的独立回读 ====================
def rec_link_target(vol, rec):
    """从一条 inode 记录里取**软链接目标**（不跟随、不解引用）；不是合法 link 返回 None。

    格式的权威定义在 kernel/vfs64.cpp:5328-5394（vfs64_symlink64）与 :5397（vfs64_readlink64）：
      type = VFS64_TYPE_LINK(3)；size = 目标字符串**字节数**（1..511）；
      目标字节在 **direct[0] 指向的那一个数据块**的**前 size 字节**里（其余为 0）。
    vol 是**整卷字节**（与 _inode_rec/_read_file 同一口径）；块范围校验照 _read_file：
    `b >= total` 非法。这里再收一条 `b < data_start`（指向位图/inode 表的块号必然不是数据块）。
    """
    if not rec or len(rec) < VFS_INODE_BYTES:
        return None
    if rec[VFS_I_TYPE] != VFS64_TYPE_LINK:
        return None
    size = struct.unpack_from("<I", rec, VFS_I_SIZE)[0]
    if size == 0 or size > VFS64_LINK_MAX:
        return None
    blk = struct.unpack_from("<I", rec, VFS_I_D0)[0]
    total = struct.unpack_from("<I", vol, 20)[0]
    data_start = struct.unpack_from("<I", vol, 48)[0]
    if blk < data_start or blk >= total:
        return None
    raw = vol[blk * SECTOR:blk * SECTOR + size]
    if len(raw) < size:
        return None
    return raw.decode("utf-8", "replace")


def _verify_one(vol, path, want, total, inodes):
    """按**卷里的字面路径**走一遍：逐级找名字，最后逐字节比对。返回 None = 通过。"""
    parts = [p for p in path.split("/") if p]
    cur = 0
    for k, part in enumerate(parts):
        hit = None
        for i, nm, rec in _entries(vol, cur, inodes):
            if nm == part:
                hit = (i, rec)
                break
        if not hit:
            return "卷里找不到 /" + "/".join(parts[:k + 1])
        ino, rec = hit
        if k == len(parts) - 1:
            got = _read_file(vol, rec, total)
            if got != want:
                return "%s 读回的字节不一致（%d vs %d B）" % (path, len(got), len(want))
        else:
            if rec[0] != 2:
                return "/%s 不是目录" % "/".join(parts[:k + 1])
            cur = ino
    return None


def verify(vol, expect_files):
    """expect_files: {路径: 字节}；逐级走名字，最后逐字节比对。

    ★ v0.9.5（真缺陷修复，不是放宽断言）：路径解析按**内核同一套规则**——先试新落点
      （alias_vol_path），找不到再**回退旧路径**。kernel/vfs64.cpp 的 kPathAlias 注释原文：
      "新路径优先，失败回退原路径：夹具卷（自建、没有 /usr/bin）继续按旧布局工作"。
      先前这里只做映射、不回退，于是"卷里只有 /bin/…"的自建夹具被误报成
      `卷里找不到 /usr` —— 实测 lua64/make64/tcc64/tar64 四个脚本在**夹具阶段**就整体失败
      （一条真正的被测能力都没跑到）。字节比对强度没变：两个落点都要求逐字节一致。
    """
    if vol[0:8] != b"VIMTUFS2":
        return "超级块 magic 不对"
    total = struct.unpack_from("<I", vol, 20)[0]
    inodes = struct.unpack_from("<I", vol, 40)[0]
    for path, want in expect_files.items():
        newp = alias_vol_path(path)
        err = _verify_one(vol, newp, want, total, inodes)
        if err is None:
            continue
        if newp != path:                                  # 新落点没有 -> 回退旧路径（与内核一致）
            err2 = _verify_one(vol, path, want, total, inodes)
            if err2 is None:
                continue
            return err2
        return err
    return None


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shell", required=True, help="build64/shell.bin（A4-1 的 ring3 shell）")
    ap.add_argument("--bin-tcc", required=True, help="build64/tcc（装载驱动）-> 卷里 /bin/tcc")
    ap.add_argument("--tcc", required=True, help="build64/tcc.bin（tcc 本体）-> 卷里 /lib/tcc.bin")
    ap.add_argument("--stage", required=True, help="build64/tcc_stage（/tcc 那棵树的离线镜像）")
    ap.add_argument("--hello", default=None, help="build64/tcc_demo_hello -> 卷里 /hello（可选）")
    ap.add_argument("--demo-dir", default=os.path.join(ROOT, "user", "apps", "tcc"),
                    help="演示源码目录 -> 卷里 /tcc/demo/（默认 user/apps/tcc）")
    ap.add_argument("--vol", default=None, help="输出卷镜像")
    ap.add_argument("--system", default=None, help="build64/system.img（做演示盘时用）")
    ap.add_argument("--disk", default=None, help="输出完整演示盘（system.img + MBR + 主分区卷）")
    ap.add_argument("--vol-sectors", type=int,
                    default=SV.DEFAULT_TARGET_SECTORS - SV.PART_MAIN_LBA)
    ap.add_argument("--target-sectors", type=int, default=SV.DEFAULT_TARGET_SECTORS)
    ap.add_argument("--hello-text", default="VimtuOS A4-1 ring3 shell: /etc/sh64hello.txt byte test\n")
    args = ap.parse_args()

    for p, what in ((args.shell, "shell.bin"), (args.bin_tcc, "/bin/tcc 驱动"),
                    (args.tcc, "tcc.bin"), (args.stage, "tcc_stage")):
        if not os.path.exists(p):
            sys.stderr.write("找不到 %s：%s\n" % (what, p))
            return 2
    shell_bytes = open(args.shell, "rb").read()
    bin_tcc = open(args.bin_tcc, "rb").read()
    tcc_bytes = open(args.tcc, "rb").read()
    for nm, b in (("/bin/shell.bin", shell_bytes), ("/bin/tcc", bin_tcc), ("/lib/tcc.bin", tcc_bytes)):
        if b[:4] != b"\x7fELF":
            sys.stderr.write("%s 不是 ELF：%d B\n" % (nm, len(b)))
            return 2
    if args.disk and not args.system:
        sys.stderr.write("--disk 必须同时给 --system（system.img）\n")
        return 2

    vol_sectors = args.vol_sectors if not args.disk else (args.target_sectors - SV.PART_MAIN_LBA)
    vol = Volume2(vol_sectors)

    # ---- A4-1 原有的那棵树（与 make_shellvol.py 的 build_volume 逐条一致）----
    # ★ v0.6.0：/bin -> /usr/bin、/lib -> /usr/lib、/tcc -> /usr/lib/tcc（用户要求像 Linux 那样分类）
    usr_ino = vol.mkdir("usr", parent=0, mode=0o755)
    bin_ino = vol.mkdir("bin", parent=usr_ino, mode=0o755)
    etc_ino = vol.mkdir("etc", parent=0, mode=0o755)
    vol.mkdir("tmp", parent=0, mode=0o777)
    hello_text = args.hello_text.replace("\\n", "\n").encode("utf-8")
    expect = {}
    vol.write_file("shell.bin", shell_bytes, parent=bin_ino, mode=0o755)
    expect["/bin/shell.bin"] = shell_bytes
    vol.write_file("sh64hello.txt", hello_text, parent=etc_ino, mode=0o644)
    expect["/etc/sh64hello.txt"] = hello_text

    # ---- A4-2b：/bin/tcc（装载驱动）+ /lib/tcc.bin（tcc 本体）----
    vol.write_file("tcc", bin_tcc, parent=bin_ino, mode=0o755)
    expect["/bin/tcc"] = bin_tcc
    lib_ino = vol.mkdir("lib", parent=usr_ino, mode=0o755)
    vol.write_file("tcc.bin", tcc_bytes, parent=lib_ino, mode=0o755)
    expect["/lib/tcc.bin"] = tcc_bytes

    # ---- A4-2b：/tcc（libtcc1.a + 系统头 + crt/libc）----
    tcc_ino = vol.mkdir("tcc", parent=lib_ino, mode=0o755)      # /usr/lib/tcc
    tcc_lib_ino = vol.mkdir("lib", parent=tcc_ino, mode=0o755)
    tcc_inc_ino = vol.mkdir("include", parent=tcc_ino, mode=0o755)
    tcc_demo_ino = vol.mkdir("demo", parent=tcc_ino, mode=0o755)

    for rel in ("libtcc1.a",):
        p = os.path.join(args.stage, rel)
        b = open(p, "rb").read()
        vol.write_file(rel, b, parent=tcc_ino, mode=0o644)
        expect["/tcc/" + rel] = b

    for rel in ("libc.a", "crt1.o", "crti.o", "crtn.o"):
        p = os.path.join(args.stage, "lib", rel)
        if not os.path.exists(p):
            sys.stderr.write("缺 %s\n" % p)
            return 2
        b = open(p, "rb").read()
        vol.write_file(rel, b, parent=tcc_lib_ino, mode=0o644)
        expect["/tcc/lib/" + rel] = b

    inc_root = os.path.join(args.stage, "include")
    inc_map = {}                                         # 目录相对路径 -> 卷内 inode（walk 时填）
    n_inc = 0
    for dirpath, dirnames, filenames in os.walk(inc_root):
        rel = os.path.relpath(dirpath, inc_root)
        cur_ino = tcc_inc_ino if rel == "." else inc_map[rel]
        for d in sorted(dirnames):
            child_rel = d if rel == "." else os.path.join(rel, d)
            inc_map[child_rel] = vol.mkdir(d, parent=cur_ino, mode=0o755)
        for f in sorted(filenames):
            b = open(os.path.join(dirpath, f), "rb").read()
            vol.write_file(f, b, parent=cur_ino, mode=0o644)
            vpath = "/tcc/include/" + (f if rel == "." else rel.replace("\\", "/") + "/" + f)
            expect[vpath] = b
            n_inc += 1

    # ---- A4-2b：/tcc/demo（演示源码）+ /hello（宿主版 tcc 产出的可执行文件，可选）----
    demo_files = ("demo_tiny.c", "hello.c", "demo_headers.c")
    for f in demo_files:
        p = os.path.join(args.demo_dir, f)
        if not os.path.exists(p):
            continue
        b = open(p, "rb").read()
        vol.write_file(f, b, parent=tcc_demo_ino, mode=0o644)
        expect["/tcc/demo/" + f] = b
    if args.hello and os.path.exists(args.hello):
        b = open(args.hello, "rb").read()
        # ★ v0.6.0：根目录不再散落演示文件 -> /usr/share/demo/hello
        share_ino = vol.mkdir("share", parent=usr_ino, mode=0o755)
        demo_ino = vol.mkdir("demo", parent=share_ino, mode=0o755)
        vol.write_file("hello", b, parent=demo_ino, mode=0o755)
        expect["/usr/share/demo/hello"] = b

    vol_bytes = vol.finish()
    bad = verify(vol_bytes, expect)
    if bad:
        sys.stderr.write("卷自检失败：%s\n" % bad)
        return 1
    tot = sum(len(v) for v in expect.values())
    print("    卷自检 OK（%d 个文件、%d B 逐字节回读一致；含 tcc.bin 的二级间接解析）"
          % (len(expect), tot))
    print("    /bin/shell.bin=%d B  /bin/tcc=%d B  /lib/tcc.bin=%d B  /tcc/include=%d 个头  /tcc/libtcc1.a=%d B"
          % (len(shell_bytes), len(bin_tcc), len(tcc_bytes), n_inc,
             os.path.getsize(os.path.join(args.stage, "libtcc1.a"))))

    if args.vol:
        open(args.vol, "wb").write(vol_bytes)
        print("    卷镜像：%s（%d B）" % (args.vol, len(vol_bytes)))
    if args.disk:
        system_bytes = open(args.system, "rb").read()
        if len(system_bytes) > args.target_sectors * SECTOR:
            sys.stderr.write("system.img 比整块盘还大\n")
            return 2
        img = SV.build_disk(system_bytes, vol_bytes, args.target_sectors)
        open(args.disk, "wb").write(img)
        print("    演示盘：%s（%d B = %d 扇区；主分区 LBA %d 起）"
              % (args.disk, len(img), args.target_sectors, SV.PART_MAIN_LBA))
    return 0


if __name__ == "__main__":
    sys.exit(main())
