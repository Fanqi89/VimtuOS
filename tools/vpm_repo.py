#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_repo.py —— vpm 仓库索引（Packages）生成器（宿主侧，纯标准库，零第三方依赖）

这是什么
    扫描一个目录里的所有 `*.vpm` 与 `*.deb`，读它们的元数据，生成一份 Debian 风格、
    **空行分隔的 stanza** 索引 `Packages`。ring3 的 vpm 直接读这份文本（本项目 96 KiB
    二进制硬上限不允许再塞一个 JSON 解析器）。.vpm 走 tools/vpm_build.py 的
    parse_vpm()（独立解析器）；.deb 用 tarfile + 手工 ar 解析，**不起子进程**。

格式契约在哪
    user/vpm/vpm.h 头部注释「三个真源」② 索引格式 Packages 是唯一真源：
      - 空行分隔的 stanza；
      - 字段同 ①（Package/Version/Architecture/Type/Section/Summary/Description/
        Depends/Conflicts/Provides/Replaces/Source/Manifest-*）；
      - 另加 Filename（相对源目录的文件名）/ Size（包文件字节数）/ SHA256（整包 sha256）。
    本工具**不打任何时间戳**，输出顺序固定为（Package 升序，Version 降序，Filename 升序），
    所以同一批输入两次跑必然逐字节一致。

自检怎么跑
    py -3 tools/vpm_repo.py --self-test
    在临时目录造 3 个 .vpm（含同名两版本，用来验"Package 升序 + Version 降序"）
    + 1 个手工拼的 .deb（ar + control.tar.gz），生成索引后用**独立的 stanza 解析器**
    回读，逐字段断言 Size/SHA256/顺序/确定性。末行打印 `vpm_repo self-test: N/N PASS`。

常用命令
    py -3 tools/vpm_repo.py --dir build64/vpmrepo/pkgs --type native --name local \
        --out build64/vpmrepo/native/Packages
"""

import argparse
import functools
import gzip
import hashlib
import io
import os
import sys
import tarfile
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from vpm_build import (  # noqa: E402  （同目录导入，宿主侧工具链内部共用）
    FormatError,
    collapse,
    format_stanza,
    parse_vpm,
    render_stanzas,
)


class RepoError(Exception):
    pass


def eprint(*a):
    print(*a, file=sys.stderr, flush=True)


# ==================== Debian 版本比较（契约里的 vp_vercmp）====================
def _split_ver(v):
    v = collapse(v) or "0"
    epoch = 0
    if ":" in v:
        e, _, rest = v.partition(":")
        if e.isdigit():
            epoch = int(e)
            v = rest
    if "-" in v:
        up, _, rev = v.rpartition("-")
    else:
        up, rev = v, ""
    return epoch, up, rev


def _order(ch):
    if ch == "~":
        return -1
    if ch.isdigit():
        return 0
    if ch.isalpha():
        return ord(ch)
    return ord(ch) + 256


def _verrevcmp(a, b):
    i = j = 0
    la, lb = len(a), len(b)
    while i < la or j < lb:
        while (i < la and not a[i].isdigit()) or (j < lb and not b[j].isdigit()):
            ac = _order(a[i]) if (i < la and not a[i].isdigit()) else 0
            bc = _order(b[j]) if (j < lb and not b[j].isdigit()) else 0
            if ac != bc:
                return -1 if ac < bc else 1
            i += 1
            j += 1
        while i < la and a[i] == "0":
            i += 1
        while j < lb and b[j] == "0":
            j += 1
        si, sj = i, j
        while i < la and a[i].isdigit():
            i += 1
        while j < lb and b[j].isdigit():
            j += 1
        na, nb = a[si:i], b[sj:j]
        if len(na) != len(nb):
            return 1 if len(na) > len(nb) else -1
        if na != nb:
            return 1 if na > nb else -1
    return 0


def vercmp(a, b):
    """>0 / 0 / <0。空串视为 "0"。语义与 vpm.h 的 vp_vercmp 一致。"""
    ea, ua, ra = _split_ver(a)
    eb, ub, rb = _split_ver(b)
    if ea != eb:
        return -1 if ea < eb else 1
    c = _verrevcmp(ua, ub)
    if c:
        return c
    return _verrevcmp(ra, rb)


# ==================== ar / .deb 解析（手工，不起子进程）====================
AR_MAGIC = b"!<arch>\n"
CONTROL_PREF = ("control.tar.gz", "control.tar.xz", "control.tar.bz2", "control.tar")


def ar_members(data, where):
    """返回 [(name, body)]。只支持普通成员 + GNU 长名表('//') + BSD '#1/N'。"""
    if data[:8] != AR_MAGIC:
        raise RepoError("%s: 不是 ar 归档（magic != !<arch>\\n）" % where)
    off = 8
    longnames = b""
    out = []
    while off < len(data):
        if off + 60 > len(data):
            raise RepoError("%s: ar 成员头被截断（偏移 %d）" % (where, off))
        hdr = data[off:off + 60]
        if hdr[58:60] != b"`\n":
            raise RepoError("%s: ar 成员头 magic 不是 `\\n（偏移 %d）" % (where, off))
        rawname = hdr[0:16].rstrip(b" ")
        size_field = hdr[48:58].decode("ascii", "replace").strip()
        try:
            size = int(size_field)
        except ValueError:
            raise RepoError("%s: ar 成员 size 不是十进制：%r" % (where, size_field))
        body_off = off + 60
        end = body_off + size
        if end > len(data):
            raise RepoError("%s: ar 成员体越界（%d > %d）" % (where, end, len(data)))
        body = data[body_off:end]
        off = end + (size & 1)
        if rawname in (b"/", b"/SYM64/"):
            continue
        if rawname == b"//":
            longnames = body
            continue
        if rawname.startswith(b"#1/"):
            try:
                n = int(rawname[3:])
            except ValueError:
                raise RepoError("%s: BSD 长名成员名非法：%r" % (where, rawname))
            name = body[:n].decode("utf-8", "replace").rstrip("\x00")
            body = body[n:]
        elif rawname.startswith(b"/"):
            try:
                idx = int(rawname[1:] or b"0")
            except ValueError:
                raise RepoError("%s: GNU 长名索引非法：%r" % (where, rawname))
            seg = longnames[idx:]
            nl = seg.find(b"\n")
            if nl < 0:
                raise RepoError("%s: GNU 长名表里找不到结尾 \\n" % where)
            name = seg[:nl].decode("utf-8", "replace").rstrip("/")
        else:
            name = rawname.decode("utf-8", "replace").split("/")[0]
        out.append((name, body))
    return out


def parse_deb_control_text(text, where):
    """Debian control：`Key: value` + 续行（以空格开头）。续行折叠成同一行。"""
    fields = {}
    cur = None
    for n, line in enumerate(text.replace("\r\n", "\n").split("\n"), 1):
        if not line.strip():
            cur = None
            continue
        if line[0] in " \t":
            if cur is None:
                raise RepoError("%s: control 第 %d 行是孤立续行" % (where, n))
            fields[cur] = (fields[cur] + " " + line.strip()).strip()
            continue
        key, sep, val = line.partition(":")
        if not sep:
            raise RepoError("%s: control 第 %d 行没有冒号：%r" % (where, n, line[:40]))
        cur = key.strip()
        v = val.strip()
        if cur in fields:
            fields[cur] = (fields[cur] + " " + v).strip()
        else:
            fields[cur] = v
    return fields


def read_deb(path, default_type=None):
    """读 .deb 元数据，返回 (fields, control_text)。"""
    where = os.path.basename(path)
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        raise RepoError("%s: 读不了：%s" % (where, e))
    members = ar_members(data, where)
    names = dict(members)
    pick = None
    for pref in CONTROL_PREF:
        if pref in names:
            pick = pref
            break
    if pick is None:
        if "control.tar.zst" in names:
            raise RepoError("%s: control.tar.zst（zstd）不支持（对应 VP_E_UNSUP）" % where)
        raise RepoError("%s: ar 里没有 control.tar*（有：%s）"
                        % (where, ", ".join(n for n, _ in members)))
    try:
        tf = tarfile.open(fileobj=io.BytesIO(names[pick]), mode="r:*")
    except Exception as e:
        raise RepoError("%s: %s 打不开：%s" % (where, pick, e))
    member = None
    with tf:
        for m in tf.getmembers():
            if m.name in ("control", "./control"):
                member = m
                break
        if member is None:
            raise RepoError("%s: %s 里没有 control 文件" % (where, pick))
        fo = tf.extractfile(member)
        raw = fo.read() if fo else b""
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        text = raw.decode("utf-8", "replace")
    fields = parse_deb_control_text(text, where)
    if not fields.get("Package"):
        raise RepoError("%s: control 里没有 Package" % where)
    return fields, text


# ==================== 元数据归一化 ====================
def _split_list(v):
    if not v:
        return []
    return [collapse(x) for x in str(v).split(",") if collapse(x)]


def _manifest_list(v):
    return [collapse(x) for x in collapse(v).split(",") if collapse(x)]


def _summary_of(desc, given=""):
    s = collapse(given)
    if s:
        return s
    d = collapse(desc)
    if not d:
        return ""
    return d.split(". ")[0][:79]


def _wrap_manifest(display, exes, icons):
    return {
        "display": collapse(display),
        "exec": ", ".join(_manifest_list(exes)),
        "icon": collapse(icons),
    }


def meta_from_vpm(path, filename, default_type=None):
    try:
        p = parse_vpm(path)
    except FormatError as e:
        raise RepoError(str(e))
    f = p["fields"]
    name = collapse(f.get("Package"))
    if not name:
        raise RepoError("%s: control 里没有 Package" % filename)
    return {
        "name": name,
        "version": collapse(f.get("Version")) or "0",
        "arch": collapse(f.get("Architecture")) or "any",
        "type": collapse(f.get("Type")) or collapse(default_type) or "native",
        "section": collapse(f.get("Section")) or "misc",
        "summary": _summary_of(f.get("Description"), f.get("Summary")),
        "description": collapse(f.get("Description")),
        "depends": _split_list(f.get("Depends")),
        "conflicts": _split_list(f.get("Conflicts")),
        "provides": _split_list(f.get("Provides")),
        "replaces": _split_list(f.get("Replaces")),
        "source": collapse(f.get("Source")),
        "manifest": _wrap_manifest(f.get("Manifest-Display", ""),
                                   f.get("Manifest-Exec", ""),
                                   f.get("Manifest-Icon", "")),
        "filename": filename,
        "size": p["file_size"],
        "sha256": p["sha256"],
    }


def meta_from_deb(path, filename, default_type=None):
    f, _text = read_deb(path, default_type)
    name = collapse(f.get("Package"))
    if not name:
        raise RepoError("%s: control 里没有 Package" % filename)
    try:
        size = os.path.getsize(path)
    except OSError as e:
        raise RepoError("%s: stat 失败：%s" % (filename, e))
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return {
        "name": name,
        "version": collapse(f.get("Version")) or "0",
        "arch": collapse(f.get("Architecture")) or "any",
        "type": collapse(f.get("Type")) or collapse(default_type) or "linux",
        "section": collapse(f.get("Section")) or "misc",
        "summary": _summary_of(f.get("Description"), f.get("Summary")),
        "description": collapse(f.get("Description")),
        "depends": _split_list(f.get("Depends")),
        "conflicts": _split_list(f.get("Conflicts")),
        "provides": _split_list(f.get("Provides")),
        "replaces": _split_list(f.get("Replaces")),
        "source": collapse(f.get("Source")),
        "manifest": _wrap_manifest(f.get("Manifest-Display", ""),
                                   f.get("Manifest-Exec", ""),
                                   f.get("Manifest-Icon", "")),
        "filename": filename,
        "size": size,
        "sha256": h.hexdigest(),
    }


def scan(dirpath, default_type=None, verbose=False):
    if not os.path.isdir(dirpath):
        raise RepoError("--dir 不是目录：%s" % dirpath)
    entries = []
    for nm in sorted(os.listdir(dirpath)):
        full = os.path.join(dirpath, nm)
        if not os.path.isfile(full):
            continue
        low = nm.lower()
        if low.endswith(".vpm"):
            entries.append(meta_from_vpm(full, nm, default_type))
        elif low.endswith(".deb"):
            entries.append(meta_from_deb(full, nm, default_type))
    if verbose:
        eprint("[VPM-REPO] scanned %d package file(s) in %s" % (len(entries), dirpath))
    return entries


def sort_entries(entries):
    """确定性顺序：Package 升序 → Version 降序 → Filename 升序。"""

    def cmpf(x, y):
        if x["name"] != y["name"]:
            return -1 if x["name"] < y["name"] else 1
        c = vercmp(x["version"], y["version"])
        if c:
            return -c
        if x["filename"] != y["filename"]:
            return -1 if x["filename"] < y["filename"] else 1
        return 0

    return sorted(entries, key=functools.cmp_to_key(cmpf))


def render_index(entries):
    ordered = sort_entries(entries)
    return render_stanzas([format_stanza(e) for e in ordered])


# ==================== 独立 stanza 解析器（只给 --self-test 用）====================
def parse_index_text(text, where="Packages"):
    if not text.endswith("\n"):
        raise RepoError("%s: 索引没有以 LF 结尾" % where)
    if "\r" in text:
        raise RepoError("%s: 索引里有 CR" % where)
    if not text.endswith("\n\n"):
        raise RepoError("%s: 索引没有以空行（stanza 之间的分隔）结尾" % where)
    blocks = text[:-2].split("\n\n")
    stanzas = []
    for bi, block in enumerate(blocks, 1):
        if block.strip() == "":
            raise RepoError("%s: 第 %d 个 stanza 是空的" % (where, bi))
        d = {}
        for line in block.split("\n"):
            key, sep, val = line.partition(": ")
            if not sep:
                raise RepoError("%s: stanza %d 行非法：%r" % (where, bi, line[:50]))
            if key in d:
                raise RepoError("%s: stanza %d 字段重复：%s" % (where, bi, key))
            d[key] = val
        for req in ("Package", "Version", "Architecture", "Filename", "Size", "SHA256"):
            if req not in d:
                raise RepoError("%s: stanza %d 缺 %s" % (where, bi, req))
        stanzas.append(d)
    return stanzas


# ==================== self-test ====================
class _Checker:
    def __init__(self, tag):
        self.tag = tag
        self.total = 0
        self.passed = 0
        self.fails = []

    def check(self, cond, label, detail=""):
        self.total += 1
        if cond:
            self.passed += 1
            return True
        self.fails.append(label + ((" :: " + detail) if detail else ""))
        return False

    def eq(self, label, got, want):
        return self.check(got == want, label, "got=%r want=%r" % (got, want))

    def report(self):
        for f in self.fails:
            eprint("  FAIL %s" % f)
        ok = self.passed == self.total
        print("%s self-test: %d/%d %s"
              % (self.tag, self.passed, self.total, "PASS" if ok else "FAIL"))
        return 0 if ok else 2


def make_fake_deb(path, control_text, with_data=True):
    """手工拼一个 .deb（ar + control.tar.gz [+ data.tar.gz]），零第三方依赖。"""
    tar = io.BytesIO()
    payload = control_text.encode("utf-8")
    with tarfile.open(fileobj=tar, mode="w:gz") as tf:
        ti = tarfile.TarInfo("control")
        ti.size = len(payload)
        ti.mtime = 0
        tf.addfile(ti, io.BytesIO(payload))
    members = [("debian-binary", b"2.0\n"), ("control.tar.gz", tar.getvalue())]
    if with_data:
        dtar = io.BytesIO()
        body = b"hello\n"
        with tarfile.open(fileobj=dtar, mode="w:gz") as tf:
            ti = tarfile.TarInfo("./usr/share/fakedeb/hello.txt")
            ti.size = len(body)
            ti.mtime = 0
            tf.addfile(ti, io.BytesIO(body))
        members.append(("data.tar.gz", dtar.getvalue()))
    out = bytearray(AR_MAGIC)
    for name, body in members:
        nm = (name + "/").encode("ascii")
        if len(nm) > 16:
            raise RepoError("self-test: ar 成员名太长：%s" % name)
        out += nm.ljust(16, b" ")
        out += b"%-12d" % 0          # mtime
        out += b"%-6d" % 0           # uid
        out += b"%-6d" % 0           # gid
        out += b"%-8s" % b"100644"   # mode
        out += b"%-10d" % len(body)  # size
        out += b"`\n"
        out += body
        if len(body) & 1:
            out += b"\n"
    with open(path, "wb") as f:
        f.write(bytes(out))
    return bytes(out)


def self_test():
    from vpm_build import build_vpm

    ck = _Checker("vpm_repo")
    tmp = tempfile.mkdtemp(prefix="vpmrepo-selftest-")
    try:
        pkgs = os.path.join(tmp, "pkgs")
        os.makedirs(pkgs)
        base = {
            "arch": "vimtu64",
            "type": "native",
            "section": "libs",
            "summary": "greeter",
            "description": "示例包：版本降序排序用",
            "depends": ["libcore (>= 1.0)", "libc"],
            "provides": ["greetlib"],
            "manifest": {"display": "Greeter", "exec": "/bin/greet", "icon": "terminal"},
        }
        built = []
        for ver in ("1.10.0", "1.9.0", "1.9.1"):  # 字符串序 != 版本序，用来验真版本比较
            spec = dict(base, name="libgreet", version=ver,
                        files=[{"path": "bin/greet", "mode": "0755",
                                "content": "#!/bin/sh\necho %s\n" % ver}])
            built.append(build_vpm(spec, pkgs))
        spec = {
            "name": "aaa-core", "version": "0.1.0", "arch": "vimtu64", "type": "native",
            "section": "base", "summary": "core", "description": "排序用：名字最小",
            "conflicts": ["oldcore"], "replaces": ["oldcore"],
            "files": [{"path": "usr/bin/core", "mode": "0755", "content": "core\n"}],
        }
        built.append(build_vpm(spec, pkgs))
        deb_control = (
            "Package: zzlinux\n"
            "Version: 2.0-1\n"
            "Architecture: amd64\n"
            "Section: misc\n"
            "Depends: libc6 (>= 2.31), zlib1g\n"
            "Conflicts: zzlinux-old\n"
            "Provides: libzz\n"
            "Replaces: zzlinux-old\n"
            "Description: 一个假的 .deb\n"
            " 续行描述，应该被折叠进 Description 同一行。\n"
        )
        deb_path = os.path.join(pkgs, "zzlinux_2.0-1_amd64.deb")
        make_fake_deb(deb_path, deb_control)

        entries = scan(pkgs)
        ck.eq("扫描到的包数", len(entries), 5)
        text = render_index(entries)
        stanzas = parse_index_text(text)

        # --- 顺序：Package 升序，Version 降序 ---
        order = [(s["Package"], s["Version"]) for s in stanzas]
        ck.eq("stanza 数", len(stanzas), 5)
        ck.eq("首个 stanza 是 Package 最小的", order[0][0], "aaa-core")
        ck.eq("Package 顺序", [o[0] for o in order],
              ["aaa-core", "libgreet", "libgreet", "libgreet", "zzlinux"])
        ck.eq("Version 降序（版本比较不是字符串比较）",
              [o[1] for o in order if o[0] == "libgreet"],
              ["1.10.0", "1.9.1", "1.9.0"])
        ck.check(vercmp("1.10.0", "1.9.0") > 0, "vercmp 1.10.0 > 1.9.0")
        ck.check(vercmp("2.0-1", "2.0-2") < 0, "vercmp 2.0-1 < 2.0-2")
        ck.check(vercmp("1.0~rc1", "1.0") < 0, "vercmp 1.0~rc1 < 1.0")

        # --- 字段与 Size/SHA256 独立核对 ---
        by_name = {}
        for s in stanzas:
            fn = s["Filename"]
            full = os.path.join(pkgs, fn)
            ck.check(os.path.isfile(full), "Filename 指向真实文件 %s" % fn)
            ck.eq("Size 与盘上一致 %s" % fn, int(s["Size"]), os.path.getsize(full))
            with open(full, "rb") as f:
                ck.eq("SHA256 与盘上一致 %s" % fn, s["SHA256"],
                      hashlib.sha256(f.read()).hexdigest())
            for req in ("Package", "Version", "Architecture", "Type", "Section",
                        "Summary", "Description", "Filename", "Size", "SHA256"):
                ck.check(req in s, "stanza %s 有 %s" % (fn, req))
            by_name.setdefault(s["Package"], []).append(s)

        s0 = by_name["libgreet"][0]
        ck.eq("libgreet Type", s0["Type"], "native")
        ck.eq("libgreet Architecture", s0["Architecture"], "vimtu64")
        ck.eq("libgreet Depends", s0["Depends"], "libcore (>= 1.0), libc")
        ck.eq("libgreet Provides", s0["Provides"], "greetlib")
        ck.eq("libgreet Manifest-Display", s0["Manifest-Display"], "Greeter")
        ck.eq("libgreet Manifest-Exec", s0["Manifest-Exec"], "/bin/greet")
        ck.eq("libgreet Manifest-Icon", s0["Manifest-Icon"], "terminal")
        ck.eq("libgreet Section", s0["Section"], "libs")

        sr = by_name["aaa-core"][0]
        ck.eq("Replaces 透传", sr["Replaces"], "oldcore")
        ck.eq("Conflicts 透传", sr["Conflicts"], "oldcore")

        sd = by_name["zzlinux"][0]
        ck.eq(".deb Type 默认 linux", sd["Type"], "linux")
        ck.eq(".deb Architecture", sd["Architecture"], "amd64")
        ck.eq(".deb Version", sd["Version"], "2.0-1")
        ck.eq(".deb Depends", sd["Depends"], "libc6 (>= 2.31), zlib1g")
        ck.eq(".deb Replaces", sd["Replaces"], "zzlinux-old")
        ck.eq(".deb Provides", sd["Provides"], "libzz")
        ck.check("续行描述" in sd["Description"], ".deb Description 续行被折叠",
                 sd["Description"])
        ck.eq(".deb Summary 取 Description 首句", sd["Summary"],
              "一个假的 .deb 续行描述，应该被折叠进 Description 同一行。"
              .split(". ")[0])

        # --- 确定性：打乱输入顺序 + 两次渲染逐字节一致 ---
        rev = list(reversed(entries))
        ck.eq("打乱输入顺序后输出仍逐字节一致", render_index(rev), text)
        ck.eq("两次渲染逐字节一致", render_index(scan(pkgs)), text)

        out = os.path.join(tmp, "native", "Packages")
        write_index(out, entries)
        with open(out, "rb") as f:
            raw1 = f.read()
        write_index(out, scan(pkgs))
        with open(out, "rb") as f:
            raw2 = f.read()
        ck.eq("两次落盘逐字节一致", raw1, raw2)
        ck.check(raw1.endswith(b"\n\n"), "索引以 stanza 结束 + 空行结尾")
        ck.check(b"\r" not in raw1, "索引里没有 CR")
        ck.eq("落盘内容 == render_index", raw1, text.encode("utf-8"))
    finally:
        try:
            import shutil

            shutil.rmtree(tmp, ignore_errors=True)
        except Exception:
            pass
    return ck.report()


def write_index(out_path, entries):
    text = render_index(entries)
    d = os.path.dirname(os.path.abspath(out_path))
    os.makedirs(d, exist_ok=True)
    tmp = out_path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    if os.path.exists(out_path):
        os.remove(out_path)
    os.rename(tmp, out_path)
    return text


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vpm_repo.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description=("vpm 仓库索引（Packages）生成器。格式契约见 user/vpm/vpm.h"
                     "『三个真源』②。输出确定性：Package 升序 / Version 降序 / Filename 升序。"),
        epilog=(
            "  --type 是**缺省值**：包自己 control 里有 Type 就以包为准；.deb 没有 Type 时\n"
            "  缺省按 linux。Filename 是相对 --dir 的文件名，Size/SHA256 是整包。\n"
        ),
    )
    ap.add_argument("--dir", metavar="DIR", help="扫描目录（*.vpm / *.deb）")
    ap.add_argument("--out", metavar="PATH", help="输出 Packages 文件路径")
    ap.add_argument("--type", metavar="TYPE", default=None,
                    help="缺省 Type（native/linux/windows），包自己声明了就用包的")
    ap.add_argument("--name", metavar="NAME", default=None, help="源标识（只进日志）")
    ap.add_argument("--self-test", action="store_true", help="造临时包 + 独立回读断言")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args(argv)

    if args.self_test:
        return self_test()
    if not args.dir or not args.out:
        eprint("vpm_repo: error: 需要 --dir 与 --out（或用 --self-test）")
        ap.print_usage(sys.stderr)
        return 2
    try:
        entries = scan(args.dir, args.type, args.verbose)
        if not entries:
            eprint("vpm_repo: error: %s 里没有 *.vpm / *.deb" % args.dir)
            return 2
        text = write_index(args.out, entries)
    except RepoError as e:
        eprint("vpm_repo: error: %s" % e)
        return 2
    except OSError as e:
        eprint("vpm_repo: error: IO 失败：%s" % e)
        return 2
    eprint("[VPM-REPO] wrote %s name=%s type=%s pkgs=%d bytes=%d"
           % (args.out, args.name or "-", args.type or "-", len(entries),
              len(text.encode("utf-8"))))
    for e in sort_entries(entries):
        print("[VPM-REPO] %s %s %s size=%d" % (e["name"], e["version"], e["filename"], e["size"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
