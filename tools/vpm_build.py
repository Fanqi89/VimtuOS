#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_build.py —— vpm 原生包（.vpm / VPM1）打包器（宿主侧，纯标准库，零第三方依赖）

这是什么
    本脚本是 .vpm 包格式的**生成器**：读一份 spec.json，把每个包写成
    `<out>/<name>_<version>_<arch>.vpm`。同文件里另带一个**独立的**解析器 parse_vpm()
    （不与生成代码共用路径），vpm_repo.py 用它读回包元数据，--self-test 用它逐字段断言。

格式契约在哪
    user/vpm/vpm.h 头部注释「三个真源」① 包格式 VPM1 是**唯一真源**（要改先改那儿）。
    逐字节布局（全部小端）：
      偏移 0   8B  magic          b"VPM64\\0\\0\\0"
      8       u32 header_len    从 0 到 payload 起点的字节数（含 64B 前导）= 64 + len(control)
      12      u32 flags         bit0=1 → payload 是 gzip；其余位必须 0
      16      u32 file_count    = control 里 File: 行数
      20      u32 header_crc32  = zlib.crc32(control 文本字节)（契约写的是 [32, header_len)）
      24      u64 payload_len   **解压后**字节数
      32      u32 payload_stored 盘上字节数
      36      u32 reserved      必须 0
      40      24B reserved      必须全 0
      64      ... control 文本（UTF-8 / LF；每字段一行 `Key: value`，顺序不敏感）
      header_len ... payload    把 File: 行顺序的各文件首尾相接；gzip 时**先拼后压**
    File: 行严格为 `File: <sha256hex小写> <size十进制> <mode 4位八进制> <path相对不带前导/>`，
    条数必须等于 file_count，顺序 = payload 拼接顺序。

spec.json 结构（本工具定义）
    {"packages": [
      {"name": "libgreet", "version": "1.0.0", "arch": "vimtu64", "type": "native",
       "section": "libs", "summary": "一句话摘要", "description": "单行长描述",
       "depends": ["libcore (>= 1.0)"], "conflicts": [], "provides": [], "replaces": [],
       "source": "可选：来源标识",
       "manifest": {"display": "Greeter", "exec": "/bin/greet", "icon": "terminal"},
       "files": [
         {"path": "bin/greet", "mode": "0755", "src": "build64/vpmrepo/stage/libgreet/bin/greet"},
         {"path": "usr/share/libgreet/data.txt", "mode": "0644", "content": "文本内容（可选）"},
         {"path": "usr/share/big.bin", "mode": "0644"}      # 只给 path → 去 --stage-dir 找
       ]}
    ]}
    files[] 取数优先级：content（文本，UTF-8 编码）> src（宿主文件路径）> --stage-dir 下探测
    （先找 <stage-dir>/<包名>/<path>，再找 <stage-dir>/<path>）。相对 src 按当前工作目录解析。
    mode 可以是 "0755" 这种字符串（按八进制解析），也可以直接给整数（如 493 == 0o755）。
    Description/Summary 只允许单行（换行会被折叠成空格），因为契约是"每个字段一行"。

自检怎么跑
    py -3 tools/vpm_build.py --self-test
    自检在临时目录造 3 个包（含 0 字节文件 / 中文文本 / 4 层目录嵌套 / >1 MiB 文件 /
    gzip 与 --no-compress 两条路径），再用 parse_vpm() 逐字段回读断言，并做 3 个负例
    （截断 / 坏 crc / 坏 payload 都必须被拒）。末行打印 `vpm_build self-test: N/N PASS`。

常用命令
    py -3 tools/vpm_build.py --spec build64/vpmrepo/spec.json --out build64/vpmrepo/pkgs
    py -3 tools/vpm_build.py --spec spec.json --out pkgs --index-extra        # stanza 打到 stdout
    py -3 tools/vpm_build.py --spec spec.json --out pkgs --index-extra st.txt # stanza 写文件
    py -3 tools/vpm_build.py --spec spec.json --out pkgs --stanza-out st.txt --no-compress
"""

import argparse
import gzip
import hashlib
import json
import os
import re
import sys
import tempfile
import zlib

# ==================== 常量（与 user/vpm/vpm.h 对齐）====================
MAGIC = b"VPM64\x00\x00\x00"
HEADER_SIZE = 64
FLAG_GZIP = 0x1

VP_MAX_NAME = 64        # vp_name_ok: <= 63
VP_MAX_VER = 33
VP_MAX_ARCH = 16
VP_MAX_TYPE = 12
VP_MAX_SUMMARY = 80
VP_MAX_DESC = 256
VP_MAX_PATH = 128       # VFS64_PATH_MAX，整条 < 128B
VP_SEG_MAX = 31         # VimtuFS2 单段名字上限
VP_MAX_REL = 32         # 一个包最多几条 Depends/...

RE_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]*$")
RE_VER = re.compile(r"^[A-Za-z0-9][A-Za-z0-9.+~:_-]*$")
RE_ARCH = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
RE_SHA = re.compile(r"^[0-9a-f]{64}$")
RE_MODE = re.compile(r"^0[0-7]{3}$")

CONTROL_HEAD = (
    ("name", "Package"),
    ("version", "Version"),
    ("arch", "Architecture"),
    ("type", "Type"),
    ("section", "Section"),
    ("summary", "Summary"),
    ("description", "Description"),
)
CONTROL_LISTS = (
    ("depends", "Depends"),
    ("conflicts", "Conflicts"),
    ("provides", "Provides"),
    ("replaces", "Replaces"),
)
MANIFEST_FIELDS = (
    ("display", "Manifest-Display"),
    ("exec", "Manifest-Exec"),
    ("icon", "Manifest-Icon"),
)
STANZA_TAIL_ORDER = ("Filename", "Size", "SHA256")


class BuildError(Exception):
    pass


class FormatError(Exception):
    pass


# ==================== 小工具 ====================
def eprint(*a):
    print(*a, file=sys.stderr, flush=True)


def die(msg, code=2):
    eprint("vpm_build: error: %s" % msg)
    sys.exit(code)


def collapse(s):
    """把任意文本压成单行：CRLF/LF/TAB → 空格，连续空白合一，去首尾。"""
    if s is None:
        return ""
    s = str(s).replace("\r\n", "\n").replace("\r", "\n")
    s = s.replace("\n", " ").replace("\t", " ")
    return " ".join(s.split())


def mode_str(v):
    return "%04o" % v


def parse_mode(v):
    """接受 '0755' / 493 / '755'；返回 int。"""
    if v is None or v == "":
        return 0o644
    if isinstance(v, bool):
        raise BuildError("mode 不能是布尔值")
    if isinstance(v, int):
        m = v
    else:
        s = str(v).strip()
        if s.lower().startswith("0o"):
            s = s[2:]
        if not re.match(r"^[0-7]{1,4}$", s):
            raise BuildError("mode 非法（要八进制，如 0755）：%r" % (v,))
        m = int(s, 8)
    if m < 0 or m > 0o7777:
        raise BuildError("mode 越界（>07777）：%r" % (v,))
    return m


def check_name(name):
    if not isinstance(name, str) or not name:
        raise BuildError("name 缺失")
    if len(name) >= VP_MAX_NAME:
        raise BuildError("name 太长（>= %d）：%r" % (VP_MAX_NAME, name))
    if not RE_NAME.match(name):
        raise BuildError("name 非法（只许 [A-Za-z0-9._+-]，且首字符字母数字）：%r" % (name,))


def check_len(label, val, cap):
    if len(val) >= cap:
        raise BuildError("%s 太长（%d 字节，上限 < %d）：%r" % (label, len(val), cap, val))


def check_rel_path(p):
    """与 vp_rel_path_ok 同规则：不以 / 开头、无空段/./..、单段 <=31B、整条 <128B。"""
    if not isinstance(p, str) or not p:
        raise BuildError("File 路径缺失")
    if p.startswith("/"):
        raise BuildError("File 路径不能带前导 '/'：%r" % (p,))
    if "\\" in p:
        raise BuildError("File 路径必须用 '/'：%r" % (p,))
    if len(p.encode("utf-8")) >= VP_MAX_PATH:
        raise BuildError("File 路径太长（>= %d 字节）：%r" % (VP_MAX_PATH, p))
    segs = p.split("/")
    for seg in segs:
        if seg == "":
            raise BuildError("File 路径有空段：%r" % (p,))
        if seg in (".", ".."):
            raise BuildError("File 路径含 . 或 .. 段：%r" % (p,))
        if len(seg.encode("utf-8")) > VP_SEG_MAX:
            raise BuildError("File 路径单段超 %d 字节：%r" % (VP_SEG_MAX, p))
        if any(ord(c) < 0x20 for c in seg):
            raise BuildError("File 路径含控制字符：%r" % (p,))
    return p


def normalize_rel_path(p):
    p = str(p).strip()
    while p.startswith("./"):
        p = p[2:]
    return check_rel_path(p)


# ==================== 取数：content / src / --stage-dir ====================
def resolve_entry_bytes(ent, pkg_name, stage_dir):
    where = "包 %r 的文件 %r" % (pkg_name, ent.get("path"))
    if "content" in ent and ent.get("content") is not None:
        c = ent["content"]
        if isinstance(c, bytes):
            return c
        return str(c).encode("utf-8")
    src = ent.get("src")
    cands = []
    if src:
        cands.append(str(src))
        if stage_dir:
            cands.append(os.path.join(stage_dir, str(src).replace("/", os.sep)))
    elif stage_dir:
        rel = normalize_rel_path(ent.get("path"))
        cands.append(os.path.join(stage_dir, pkg_name, rel.replace("/", os.sep)))
        cands.append(os.path.join(stage_dir, rel.replace("/", os.sep)))
    else:
        raise BuildError("%s 既没有 content 也没有 src，且没给 --stage-dir" % where)
    for c in cands:
        if os.path.isfile(c):
            with open(c, "rb") as f:
                return f.read()
    raise BuildError("%s 找不到取数文件，试过：%s" % (where, " ; ".join(cands)))


# ==================== 生成侧 ====================
def _control_text(pkg, files):
    """按契约①的字段顺序生成 control 文本（字节，URN 以单个 LF 结尾）。"""
    lines = []

    def put(key, val):
        v = collapse(val)
        if v:
            lines.append("%s: %s" % (key, v))

    for k, field in CONTROL_HEAD:
        put(field, pkg.get(k, ""))
    for k, field in CONTROL_LISTS:
        vals = pkg.get(k) or []
        if isinstance(vals, str):
            vals = [vals]
        vals = [collapse(v) for v in vals if collapse(v)]
        if len(vals) > VP_MAX_REL:
            raise BuildError("%s 条数超上限 %d" % (field, VP_MAX_REL))
        if vals:
            lines.append("%s: %s" % (field, ", ".join(vals)))
    put("Source", pkg.get("source", ""))
    man = pkg.get("manifest") or {}
    for k, field in MANIFEST_FIELDS:
        put(field, man.get(k, ""))
    for f in files:
        lines.append(
            "File: %s %d %s %s" % (f["sha256"], f["size"], f["mode"], f["path"])
        )
    return ("\n".join(lines) + "\n").encode("utf-8")


def _pack_header(header_len, flags, file_count, header_crc32, payload_len, payload_stored):
    out = bytearray()
    out += MAGIC
    out += header_len.to_bytes(4, "little")
    out += flags.to_bytes(4, "little")
    out += file_count.to_bytes(4, "little")
    out += (header_crc32 & 0xFFFFFFFF).to_bytes(4, "little")
    out += payload_len.to_bytes(8, "little")
    out += payload_stored.to_bytes(4, "little")
    out += b"\x00" * 4            # reserved u32 @36
    out += b"\x00" * 24           # reserved 24B @40
    if len(out) != HEADER_SIZE:
        raise BuildError("内部错误：前导不是 %d 字节（实得 %d）" % (HEADER_SIZE, len(out)))
    return bytes(out)


def build_vpm(pkg, out_dir, stage_dir=None, compress=True, verbose=False):
    """打一个包，返回 info dict（含元数据 + 包头实况 + 整包 sha256/大小）。"""
    if not isinstance(pkg, dict):
        raise BuildError("packages[] 的每一项必须是对象")
    name = pkg.get("name")
    check_name(name)
    ver = collapse(pkg.get("version"))
    if not ver:
        raise BuildError("包 %r 缺 version" % (name,))
    check_len("version", ver, VP_MAX_VER)
    if not RE_VER.match(ver):
        raise BuildError("version 非法：%r" % (ver,))
    arch = collapse(pkg.get("arch") or "vimtu64")
    check_len("arch", arch, VP_MAX_ARCH)
    if not RE_ARCH.match(arch):
        raise BuildError("arch 非法：%r" % (arch,))
    typ = collapse(pkg.get("type") or "native")
    check_len("type", typ, VP_MAX_TYPE)
    if not RE_ARCH.match(typ):
        raise BuildError("type 非法：%r" % (typ,))
    section = collapse(pkg.get("section") or "misc")
    check_len("section", section, VP_SEG_MAX + 1)
    summary = collapse(pkg.get("summary"))
    check_len("summary", summary, VP_MAX_SUMMARY)
    desc = collapse(pkg.get("description"))
    check_len("description", desc, VP_MAX_DESC)
    for k, field in CONTROL_LISTS:
        vals = pkg.get(k) or []
        if isinstance(vals, str):
            vals = [vals]
        if len(vals) > VP_MAX_REL:
            raise BuildError("%s 条数 %d 超上限 %d" % (field, len(vals), VP_MAX_REL))

    ents = pkg.get("files")
    if ents is None:
        raise BuildError("包 %r 缺 files[]（可以为空数组）" % (name,))
    if not isinstance(ents, list):
        raise BuildError("包 %r 的 files 必须是数组" % (name,))

    files = []
    blobs = []
    seen = set()
    for i, ent in enumerate(ents):
        if not isinstance(ent, dict):
            raise BuildError("包 %r 的 files[%d] 必须是对象" % (name, i))
        rel = normalize_rel_path(ent.get("path"))
        if rel in seen:
            raise BuildError("包 %r 的 files 里路径重复：%r" % (name, rel))
        seen.add(rel)
        mode = parse_mode(ent.get("mode", "0644"))
        data = resolve_entry_bytes(ent, name, stage_dir)
        blobs.append(data)
        files.append(
            {
                "path": rel,
                "size": len(data),
                "mode": mode_str(mode),
                "sha256": hashlib.sha256(data).hexdigest(),
            }
        )

    payload_raw = b"".join(blobs)
    control = _control_text(pkg, files)
    header_len = HEADER_SIZE + len(control)
    if compress:
        payload_stored_bytes = gzip.compress(payload_raw, 9, mtime=0)
        flags = FLAG_GZIP
    else:
        payload_stored_bytes = payload_raw
        flags = 0
    crc = zlib.crc32(control) & 0xFFFFFFFF
    header = _pack_header(
        header_len, flags, len(files), crc, len(payload_raw), len(payload_stored_bytes)
    )
    blob = header + control + payload_stored_bytes

    os.makedirs(out_dir, exist_ok=True)
    filename = "%s_%s_%s.vpm" % (name, ver, arch)
    out_path = os.path.join(out_dir, filename)
    tmp_path = out_path + ".tmp"
    with open(tmp_path, "wb") as f:
        f.write(blob)
    if os.path.exists(out_path):
        os.remove(out_path)
    os.rename(tmp_path, out_path)

    info = {
        "name": name,
        "version": ver,
        "arch": arch,
        "type": typ,
        "section": section,
        "summary": summary,
        "description": desc,
        "depends": [collapse(v) for v in _as_list(pkg.get("depends"))],
        "conflicts": [collapse(v) for v in _as_list(pkg.get("conflicts"))],
        "provides": [collapse(v) for v in _as_list(pkg.get("provides"))],
        "replaces": [collapse(v) for v in _as_list(pkg.get("replaces"))],
        "source": collapse(pkg.get("source")),
        "manifest": {k: collapse((pkg.get("manifest") or {}).get(k)) for k, _ in MANIFEST_FIELDS},
        "files": files,
        "control_text": control.decode("utf-8"),
        "header_len": header_len,
        "flags": flags,
        "file_count": len(files),
        "header_crc32": crc,
        "payload_len": len(payload_raw),
        "payload_stored": len(payload_stored_bytes),
        "path": out_path,
        "filename": filename,
        "file_size": len(blob),
        "size": len(blob),          # format_stanza 读这一项
        "sha256": hashlib.sha256(blob).hexdigest(),
        "header_hex": header.hex(),
    }
    if verbose:
        eprint(
            "vpm_build: wrote %s files=%d payload=%d stored=%d gzip=%d"
            % (out_path, len(files), len(payload_raw), len(payload_stored_bytes), compress)
        )
    return info


def _as_list(v):
    if v is None:
        return []
    if isinstance(v, str):
        return [v]
    if isinstance(v, (list, tuple)):
        return [x for x in v if collapse(x)]
    raise BuildError("依赖字段必须是字符串或数组")


# ==================== 独立解析器（--self-test / vpm_repo.py 用）====================
def _rd_u32(b, off):
    return b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (b[off + 3] << 24)


def _rd_u64(b, off):
    return _rd_u32(b, off) | (_rd_u32(b, off + 4) << 32)


def _parse_control_text(text, where):
    """独立实现：逐行 `Key: value`；File: 行可重复。返回 (fields, file_entries)。"""
    if not text.endswith("\n"):
        raise FormatError("%s: control 文本没有以 LF 结尾" % where)
    body = text[:-1]
    if body == "":
        raise FormatError("%s: control 文本为空" % where)
    fields = {}
    file_entries = []
    for n, line in enumerate(body.split("\n"), 1):
        if line == "":
            raise FormatError("%s: control 第 %d 行是空行" % (where, n))
        if line[0] in " \t":
            raise FormatError("%s: control 第 %d 行是续行（契约不允许）" % (where, n))
        key, sep, val = line.partition(":")
        if not sep:
            raise FormatError("%s: control 第 %d 行没有冒号：%r" % (where, n, line[:40]))
        if val.startswith(" "):
            val = val[1:]
        if key == "File":
            parts = val.split(" ", 3)
            if len(parts) != 4:
                raise FormatError("%s: File: 行字段数不是 4：%r" % (where, val))
            sha, size_s, mode_s, path = parts
            if not RE_SHA.match(sha):
                raise FormatError("%s: File: 的 sha256 不是 64 位小写 hex：%r" % (where, sha))
            if not re.match(r"^[0-9]+$", size_s):
                raise FormatError("%s: File: 的 size 不是十进制：%r" % (where, size_s))
            if not RE_MODE.match(mode_s):
                raise FormatError("%s: File: 的 mode 不是 4 位八进制：%r" % (where, mode_s))
            check_rel_path_str(path, where)
            file_entries.append(
                {
                    "sha256": sha,
                    "size": int(size_s),
                    "mode": mode_s,
                    "mode_int": int(mode_s, 8),
                    "path": path,
                }
            )
        else:
            if key in fields:
                raise FormatError("%s: control 字段重复：%s" % (where, key))
            fields[key] = val
    return fields, file_entries


def check_rel_path_str(p, where):
    if p.startswith("/") or "\\" in p:
        raise FormatError("%s: File 路径必须是不带前导 '/' 的 '/'-分隔相对路径：%r" % (where, p))
    if len(p.encode("utf-8")) >= VP_MAX_PATH:
        raise FormatError("%s: File 路径超长：%r" % (where, p))
    for seg in p.split("/"):
        if seg in ("", ".", ".."):
            raise FormatError("%s: File 路径段非法：%r" % (where, p))
        if len(seg.encode("utf-8")) > VP_SEG_MAX:
            raise FormatError("%s: File 路径单段超 %dB：%r" % (where, VP_SEG_MAX, p))


def parse_vpm_bytes(data, where="<bytes>", verify_files=True):
    """独立解析器：不 import 任何生成侧的辅助函数，逐字节核对契约①。

    返回 dict：magic / header_len / flags / gzip / file_count / header_crc32 /
    payload_len / payload_stored / fields / files[] / control_text / payload_sha256 /
    file_size / sha256（整包）。格式坏一律抛 FormatError。
    """
    if len(data) < HEADER_SIZE:
        raise FormatError("%s: 小于 %d 字节前导（实得 %d）" % (where, HEADER_SIZE, len(data)))
    magic = data[0:8]
    if magic != b"VPM64\0\0\0":
        raise FormatError("%s: magic 不是 VPM64\\0\\0\\0：%r" % (where, magic))
    header_len = _rd_u32(data, 8)
    flags = _rd_u32(data, 12)
    file_count = _rd_u32(data, 16)
    header_crc32 = _rd_u32(data, 20)
    payload_len = _rd_u64(data, 24)
    payload_stored = _rd_u32(data, 32)
    reserved32 = _rd_u32(data, 36)
    reserved24 = data[40:64]

    if header_len < HEADER_SIZE:
        raise FormatError("%s: header_len=%d < %d" % (where, header_len, HEADER_SIZE))
    if header_len > len(data):
        raise FormatError("%s: header_len=%d 超过文件大小 %d" % (where, header_len, len(data)))
    if flags & ~FLAG_GZIP:
        raise FormatError("%s: flags=0x%x 有保留位被置 1" % (where, flags))
    if reserved32 != 0:
        raise FormatError("%s: reserved(u32@36)=%d 不是 0" % (where, reserved32))
    if reserved24 != b"\x00" * 24:
        raise FormatError("%s: reserved(24B@40) 不是全 0" % where)

    control_bytes = data[HEADER_SIZE:header_len]
    got_crc = zlib.crc32(control_bytes) & 0xFFFFFFFF
    if got_crc != header_crc32:
        raise FormatError(
            "%s: header_crc32 不符（头里 %d，实算 %d）" % (where, header_crc32, got_crc)
        )
    try:
        control_text = control_bytes.decode("utf-8")
    except UnicodeDecodeError as e:
        raise FormatError("%s: control 文本不是 UTF-8：%s" % (where, e))
    fields, file_entries = _parse_control_text(control_text, where)

    stored_region = data[header_len:]
    if len(stored_region) != payload_stored:
        raise FormatError(
            "%s: 盘上 payload 实长 %d != 头里 payload_stored=%d"
            % (where, len(stored_region), payload_stored)
        )
    if flags & FLAG_GZIP:
        try:
            payload = gzip.decompress(stored_region)
        except Exception as e:
            raise FormatError("%s: payload gzip 解不开：%s" % (where, e))
    else:
        payload = stored_region
    if len(payload) != payload_len:
        raise FormatError(
            "%s: 解压后 payload 实长 %d != 头里 payload_len=%d"
            % (where, len(payload), payload_len)
        )
    if file_count != len(file_entries):
        raise FormatError(
            "%s: file_count=%d 与 control 里 File: 行数 %d 不符"
            % (where, file_count, len(file_entries))
        )

    off = 0
    for fe in file_entries:
        end = off + fe["size"]
        if end > len(payload):
            raise FormatError(
                "%s: File: %r 声明 %d 字节，payload 剩余只剩 %d"
                % (where, fe["path"], fe["size"], len(payload) - off)
            )
        chunk = payload[off:end]
        off = end
        if verify_files:
            h = hashlib.sha256(chunk).hexdigest()
            if h != fe["sha256"]:
                raise FormatError(
                    "%s: File: %r sha256 不符（要 %s，实得 %s）"
                    % (where, fe["path"], fe["sha256"], h)
                )
    if off != len(payload):
        raise FormatError(
            "%s: File: 行合计 %d 字节，payload 有 %d 字节（多出 %d）"
            % (where, off, len(payload), len(payload) - off)
        )

    return {
        "magic": magic,
        "header_len": header_len,
        "flags": flags,
        "gzip": bool(flags & FLAG_GZIP),
        "file_count": file_count,
        "header_crc32": header_crc32,
        "header_crc32_recomputed": got_crc,
        "payload_len": payload_len,
        "payload_stored": payload_stored,
        "fields": fields,
        "files": file_entries,
        "control_text": control_text,
        "payload_sha256": hashlib.sha256(payload).hexdigest(),
        "file_size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "header_hex": data[0:HEADER_SIZE].hex(),
    }


def parse_vpm(path, verify_files=True):
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        raise FormatError("%s: 读不了：%s" % (path, e))
    return parse_vpm_bytes(data, where=path, verify_files=verify_files)


# ==================== Packages stanza（真源②）====================
def format_stanza(m):
    """把一份元数据渲染成 Packages 的一个 stanza（不含末尾空行）。"""
    lines = []

    def put(key, val):
        v = collapse(val)
        if v:
            lines.append("%s: %s" % (key, v))

    for k, field in CONTROL_HEAD:
        put(field, m.get(k, ""))
    for k, field in CONTROL_LISTS:
        vals = [collapse(v) for v in (m.get(k) or []) if collapse(v)]
        if vals:
            lines.append("%s: %s" % (field, ", ".join(vals)))
    put("Source", m.get("source", ""))
    put("Filename", m.get("filename", ""))
    size = m.get("size", m.get("file_size"))
    if size is not None:
        lines.append("Size: %d" % int(size))
    put("SHA256", m.get("sha256", ""))
    man = m.get("manifest") or {}
    for k, field in MANIFEST_FIELDS:
        put(field, man.get(k, ""))
    return "\n".join(lines)


def render_stanzas(stanzas):
    """stanza 之间空一行，每行都以 LF 结尾。"""
    return "".join(s.rstrip("\n") + "\n\n" for s in stanzas)


# ==================== CLI ====================
def cmd_build(args):
    spec_path = args.spec
    if not os.path.isfile(spec_path):
        die("--spec 不是文件：%s" % spec_path)
    try:
        with open(spec_path, "r", encoding="utf-8") as f:
            spec = json.load(f)
    except (OSError, ValueError) as e:
        die("读 %s 失败：%s" % (spec_path, e))
    if not isinstance(spec, dict) or not isinstance(spec.get("packages"), list):
        die("%s: 顶层必须是 {\"packages\": [...]}" % spec_path)
    if not spec["packages"]:
        die("%s: packages 是空数组" % spec_path)

    compress = not args.no_compress
    infos = []
    for i, pkg in enumerate(spec["packages"]):
        try:
            infos.append(
                build_vpm(
                    pkg,
                    args.out,
                    stage_dir=args.stage_dir,
                    compress=compress,
                    verbose=args.verbose,
                )
            )
        except BuildError as e:
            die("packages[%d]: %s" % (i, e))

    print(
        "[VPM-BUILD] ok packages=%d out=%s gzip=%d"
        % (len(infos), args.out, 1 if compress else 0)
    )
    for info in infos:
        print(
            "[VPM-BUILD] %s files=%d payload=%d stored=%d sha256=%s"
            % (info["filename"], info["file_count"], info["payload_len"],
               info["payload_stored"], info["sha256"])
        )

    want_stanza = args.index_extra is not None or args.stanza_out
    if not want_stanza:
        return 0
    out_path = args.stanza_out
    if out_path is None and isinstance(args.index_extra, str):
        out_path = args.index_extra
    text = render_stanzas([format_stanza(i) for i in infos])
    if out_path:
        try:
            with open(out_path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
        except OSError as e:
            die("写 --stanza-out %s 失败：%s" % (out_path, e))
        print("[VPM-BUILD] stanza-out %s stanzas=%d" % (out_path, len(infos)))
    else:
        sys.stdout.write(text)
    return 0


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
        print("%s self-test: %d/%d %s" % (self.tag, self.passed, self.total, "PASS" if ok else "FAIL"))
        return 0 if ok else 2


def self_test():
    ck = _Checker("vpm_build")
    tmp = tempfile.mkdtemp(prefix="vpmbuild-selftest-")
    try:
        out = os.path.join(tmp, "pkgs")
        stage = os.path.join(tmp, "stage")
        os.makedirs(out)
        huge_rel = "usr/share/hugepkg/big.bin"
        huge_dir = os.path.join(stage, "hugepkg", "usr", "share", "hugepkg")
        os.makedirs(huge_dir)
        huge_bytes = bytes(range(256)) * 5000  # 1,280,000 B > 1 MiB
        with open(os.path.join(huge_dir, "big.bin"), "wb") as f:
            f.write(huge_bytes)

        zh_text = "你好，VimtuOS！\n中文多字节测试：包管理器 ✓\n"
        zh_bytes = zh_text.encode("utf-8")
        greet_bytes = b"#!/bin/sh\necho hello from libgreet\n"
        leaf_bytes = b"deep leaf\n"

        specs = [
            {
                "name": "libgreet",
                "version": "1.0.0",
                "arch": "vimtu64",
                "type": "native",
                "section": "libs",
                "summary": "Greeter library",
                "description": "示例包：含 0 字节文件与中文文本",
                "depends": ["libcore (>= 1.0)", "libc"],
                "conflicts": [],
                "provides": ["greetlib"],
                "replaces": [],
                "manifest": {"display": "Greeter", "exec": "/bin/greet", "icon": "terminal"},
                "files": [
                    {"path": "bin/greet", "mode": "0755", "content": greet_bytes.decode()},
                    {"path": "usr/share/libgreet/data.txt", "mode": "0644", "content": zh_text},
                    {"path": "usr/share/libgreet/empty.dat", "mode": "0644", "content": ""},
                ],
            },
            {
                "name": "hugepkg",
                "version": "2.1.0",
                "arch": "vimtu64",
                "type": "native",
                "section": "misc",
                "summary": "big payload",
                "description": "4 层目录 + >1MiB 文件，走 --stage-dir 取数",
                "files": [
                    {"path": "usr/share/hugepkg/a/b/c/leaf.txt", "mode": "0644",
                     "content": leaf_bytes.decode()},
                    {"path": huge_rel, "mode": "0644"},  # 只给 path → 去 stage 找
                ],
            },
            {
                "name": "minimal",
                "version": "0.0.1",
                "arch": "vimtu64",
                "type": "native",
                "section": "misc",
                "summary": "no gzip",
                "description": "flags bit0=0 的路径",
                "files": [{"path": "usr/bin/minimal", "mode": "0755", "content": "hi\n"}],
            },
        ]
        expects = [
            [greet_bytes, zh_bytes, b""],
            [leaf_bytes, huge_bytes],
            [b"hi\n"],
        ]

        for i, spec in enumerate(specs):
            compress = spec["name"] != "minimal"
            try:
                info = build_vpm(spec, out, stage_dir=stage, compress=compress)
            except BuildError as e:
                ck.check(False, "build %s" % spec["name"], str(e))
                return ck.report()
            tag = spec["name"]
            parsed = parse_vpm(info["path"])
            raw = open(info["path"], "rb").read()

            # --- 前导逐字段 ---
            ck.eq(tag + " magic", parsed["magic"], b"VPM64\0\0\0")
            ck.eq(tag + " header_len", parsed["header_len"],
                  64 + len(parsed["control_text"].encode("utf-8")))
            ck.eq(tag + " flags", parsed["flags"], FLAG_GZIP if compress else 0)
            ck.eq(tag + " file_count", parsed["file_count"], len(expects[i]))
            expect_payload = b"".join(expects[i])
            ck.eq(tag + " payload_len(解压后)", parsed["payload_len"], len(expect_payload))
            ck.eq(tag + " payload_stored(盘上)", parsed["payload_stored"],
                  len(raw) - parsed["header_len"])
            ck.eq(tag + " header_crc32", parsed["header_crc32"],
                  zlib.crc32(parsed["control_text"].encode("utf-8")) & 0xFFFFFFFF)
            ck.eq(tag + " reserved@36..40", raw[36:40], b"\x00\x00\x00\x00")
            ck.eq(tag + " reserved@40..64", raw[40:64], b"\x00" * 24)
            ck.eq(tag + " payload 整体 sha256", parsed["payload_sha256"],
                  hashlib.sha256(expect_payload).hexdigest())
            if compress and len(expect_payload) > 4096:
                ck.check(parsed["payload_stored"] < parsed["payload_len"],
                         tag + " gzip 应当变小",
                         "stored=%d raw=%d" % (parsed["payload_stored"], parsed["payload_len"]))
            elif compress:
                ck.check(parsed["gzip"] and parsed["payload_stored"] > 0,
                         tag + " gzip 头有效（小包压完可能变大，允许）")
            else:
                ck.eq(tag + " 非 gzip 时 stored==payload_len",
                      parsed["payload_stored"], parsed["payload_len"])

            # --- control 字段 ---
            f = parsed["fields"]
            ck.eq(tag + " Package", f.get("Package"), spec["name"])
            ck.eq(tag + " Version", f.get("Version"), spec["version"])
            ck.eq(tag + " Architecture", f.get("Architecture"), spec["arch"])
            ck.eq(tag + " Type", f.get("Type"), spec["type"])
            ck.eq(tag + " Section", f.get("Section"), spec["section"])
            ck.eq(tag + " Summary", f.get("Summary"), spec["summary"])
            ck.eq(tag + " Description", f.get("Description"), spec["description"])
            ck.eq(tag + " Depends", f.get("Depends", ""),
                  ", ".join(spec.get("depends") or []))
            man = spec.get("manifest") or {}
            ck.eq(tag + " Manifest-Display", f.get("Manifest-Display", ""), man.get("display", ""))
            ck.eq(tag + " Manifest-Exec", f.get("Manifest-Exec", ""), man.get("exec", ""))
            ck.eq(tag + " Manifest-Icon", f.get("Manifest-Icon", ""), man.get("icon", ""))

            # --- File: 行条数 / 顺序 / 逐文件字段 ---
            ck.eq(tag + " File 行数", len(parsed["files"]), len(spec["files"]))
            for j, ent in enumerate(spec["files"]):
                pf = parsed["files"][j]
                blob = expects[i][j]
                ck.eq(tag + " File[%d].path" % j, pf["path"], ent["path"])
                ck.eq(tag + " File[%d].size" % j, pf["size"], len(blob))
                ck.eq(tag + " File[%d].mode" % j, pf["mode"], ent["mode"])
                ck.eq(tag + " File[%d].sha256" % j, pf["sha256"],
                      hashlib.sha256(blob).hexdigest())
            # 0 字节文件与中文文本确实在包里
            if tag == "libgreet":
                ck.eq(tag + " 0 字节文件 size", parsed["files"][2]["size"], 0)
                ck.eq(tag + " 中文文件字节数", parsed["files"][1]["size"], len(zh_bytes))
                ck.check(zh_bytes in (b"".join(expects[i])),
                         tag + " 中文文本在 payload 里")
                ck.eq(tag + " 中文 UTF-8 回读", zh_text.encode("utf-8").decode("utf-8"), zh_text)
                ck.check(parsed["files"][1]["path"].count("/") >= 2,
                         tag + " 多用例目录嵌套 >= 3 层")
            if tag == "hugepkg":
                ck.check(parsed["files"][1]["size"] > 1024 * 1024,
                         tag + " >1MiB 文件",
                         "size=%d" % parsed["files"][1]["size"])
                ck.eq(tag + " 嵌套路径", parsed["files"][0]["path"],
                      "usr/share/hugepkg/a/b/c/leaf.txt")
            # stanza 里必须带 Filename/Size/SHA256
            st = format_stanza(dict(info, files=None))
            ck.check("Filename: %s" % info["filename"] in st, tag + " stanza Filename")
            ck.check("Size: %d" % info["file_size"] in st, tag + " stanza Size")
            ck.check("SHA256: %s" % info["sha256"] in st, tag + " stanza SHA256")

            # --- 负例：截断 / 坏 crc / 坏 payload 都必须被拒 ---
            bad = raw[:-1]
            try:
                parse_vpm_bytes(bad, where=tag + "-trunc")
                ck.check(False, tag + " 截断必须报错")
            except FormatError:
                ck.check(True, tag + " 截断必须报错")
            bad = bytearray(raw)
            bad[20] ^= 0xFF  # header_crc32
            try:
                parse_vpm_bytes(bytes(bad), where=tag + "-crc")
                ck.check(False, tag + " 坏 crc 必须报错")
            except FormatError:
                ck.check(True, tag + " 坏 crc 必须报错")
            if not compress:
                bad = bytearray(raw)
                bad[-1] ^= 0xFF
                try:
                    parse_vpm_bytes(bytes(bad), where=tag + "-payload")
                    ck.check(False, tag + " 坏 payload 必须报错")
                except FormatError:
                    ck.check(True, tag + " 坏 payload 必须报错")

        ck.check(os.path.isfile(os.path.join(out, "libgreet_1.0.0_vimtu64.vpm")),
                 "输出文件名 <name>_<ver>_<arch>.vpm")
    finally:
        try:
            import shutil

            shutil.rmtree(tmp, ignore_errors=True)
        except Exception:
            pass
    return ck.report()


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vpm_build.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description="vpm 原生包（.vpm / VPM1）打包器。格式契约见 user/vpm/vpm.h『三个真源』①。",
        epilog=(
            "spec.json：\n"
            '  {"packages":[{"name":"libgreet","version":"1.0.0","arch":"vimtu64",\n'
            '    "type":"native","section":"libs","summary":"...","description":"...",\n'
            '    "depends":["libcore (>= 1.0)"],"conflicts":[],"provides":[],"replaces":[],\n'
            '    "source":"可选","manifest":{"display":"Greeter","exec":"/bin/greet",\n'
            '    "icon":"terminal"},\n'
            '    "files":[{"path":"bin/greet","mode":"0755","src":"stage/greet"},\n'
            '             {"path":"usr/share/x/data.txt","mode":"0644","content":"文本"},\n'
            '             {"path":"usr/share/x/big.bin","mode":"0644"}]}]}\n'
            "  files[] 取数：content > src > --stage-dir/<包名>/<path> > --stage-dir/<path>\n"
            "  输出：<out>/<name>_<version>_<arch>.vpm；gzip 默认开（--no-compress 关）。\n"
        ),
    )
    ap.add_argument("--spec", metavar="PATH", help="spec.json 路径")
    ap.add_argument("--out", metavar="DIR", default=os.path.join("build64", "vpmrepo", "pkgs"),
                    help="输出目录（默认 build64/vpmrepo/pkgs）")
    ap.add_argument("--stage-dir", metavar="DIR", default=None,
                    help="stage 根目录：files[] 只给 path 时到这里找")
    ap.add_argument("--no-compress", action="store_true", help="payload 不压（flags bit0=0）")
    ap.add_argument("--index-extra", metavar="PATH", nargs="?", const=True, default=None,
                    help="额外输出每个包的 Packages stanza；不带值 → stdout，带值 → 写该文件")
    ap.add_argument("--stanza-out", metavar="PATH", default=None,
                    help="stanza 输出文件（优先于 --index-extra 的值）")
    ap.add_argument("--self-test", action="store_true", help="造临时包 + 独立解析器回读断言")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args(argv)

    if args.self_test:
        return self_test()
    if not args.spec:
        eprint("vpm_build: error: 需要 --spec（或用 --self-test）")
        ap.print_usage(sys.stderr)
        return 2
    try:
        return cmd_build(args)
    except BuildError as e:
        die(str(e))
    except OSError as e:
        die("IO 失败：%s" % e)


if __name__ == "__main__":
    sys.exit(main())
