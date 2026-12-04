#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/idxdb_parse.py —— vpm 落盘索引 `/var/lib/vpm/index/vpm.db` 的**纯 Python 独立解析器**

为什么要有它（这是本轮验收方法论的关键）
    「落盘索引真多一条 / 真删一条 / 分页正确 / 记录没损坏」这类断言，如果改用被测实现自己的
    读接口来验，就等于「自己验证自己写的字节」—— 一个写偏移写错的 bug 会被同一个错误偏移的
    读路径掩盖掉（同一个理由见 tools/vpm_pack_win.py 的 vol_read 注释）。
    所以本文件**只按 `user/vpm/vp_idx.h` 的字节布局**读：
      * 不 import 任何 C 代码、不调用 vpm 二进制、不读 vpm 的日志；
      * 不 import 仓库里的任何模块（纯标准库 + 手算偏移）；
      * 唯一真源就是 vp_idx.h 那段「磁盘格式」注释（64 B 头 + 定长记录）。

字节布局（= user/vpm/vp_idx.h，逐字段抄，别在这里自创）
    头 64 B（全部小端、无对齐填充）：
      0  u32 magic=0x58444956("VIDX") | 4  u16 ver | 6  u16 rec_size
      8  u32 rec_count                 | 12 u32 raw_count
      16 u32 flags(bit0=1 本次全量)     | 20 u32 build_ms
      24 u64 built_unix                | 32 32B sha256(**记录区**)

    ★ v0.14.1（docs/方案_v0141_icon_resize_browser.md §A2）**两种记录宽度都要能读**：
      ver=1 rec_size=200：0 name[64] | 64 ver[24] | 88 type[8] | 96 summary[96]
                          192 u32 size | 196 u16 state | 198 u8 src | 199 u8 flags
      ver=2 rec_size=328：上面 200 B **原样**，尾部追加 200 char icon[128]（卷内绝对路径或空串）
    第 i 条恒在 `64 + i*rec_size`（★ 偏移**只用头里声明的 rec_size**，不是写死的 200/328）。
    读侧兼容表：ver∈{1,2}，且 rec_size 必须等于该 ver 的宽度；v1 的 icon 一律视为 ""。
    其它组合（ver 未知 / rec_size 与 ver 不匹配）-> bad-ver / bad-rec-size。

用法（既当库用，也能单独跑）
    import idxdb_parse as IDX
    h = IDX.read_header("/path/vpm.db")        # h.ver ∈ {1,2}，h.rec_size ∈ {200,328}
    recs, total = IDX.read_page("/path/vpm.db", 1, 24)
    r = IDX.find_by_name("/path/vpm.db", "qq-music")
    st = IDX.scan("/path/vpm.db")               # 全量扫描统计（含 sha 校验/排序/重复检测/icon 统计）
    ok, problems = IDX.verify("/path/vpm.db")   # 一票否决式的结构体检

    py -3 tests/idxdb_parse.py --self-test      # 造 **v1 + v2** 两份合成库 + 逐条验（末行 N/N PASS）
    py -3 tests/idxdb_parse.py --file X.vpm.db  # 打印头部 + 前几页 + 统计

返回的字符串字段做 UTF-8 解码（errors="replace"），同时保留原始字节（`Rec.field_raw`），
因为「中文显示名没被劈开」这类判据要看**字节**（见 scan() 的 bad_utf8 计数）。
"""

import argparse
import hashlib
import json
import os
import struct
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
except Exception:                                          # noqa: BLE001
    pass

# ==================== 格式常量（逐条对应 vp_idx.h）====================
VPIDX_MAGIC = 0x58444956          # "VIDX" 小端
VPIDX_HDR = 64

# ★ v0.14.1 §A2：记录从 200 B（v1）扩到 328 B（v2，尾部加 char icon[128]）。
#   **写侧只写 v2；读侧必须兼容 v1**（v1 的 icon 视为空串）。
VPIDX_VER_1, VPIDX_VER_2 = 1, 2
VPIDX_REC_V1, VPIDX_REC_V2 = 200, 328
VER_REC = {VPIDX_VER_1: VPIDX_REC_V1, VPIDX_VER_2: VPIDX_REC_V2}
VPIDX_VERS = (VPIDX_VER_1, VPIDX_VER_2)

VPIDX_VER = VPIDX_VER_2           # 写侧当前版本（只给自检/夹具造库用，读侧不假定它）
VPIDX_REC = VPIDX_REC_V2          # 写侧当前记录宽度（同上）
VPIDX_NAME = 64
VPIDX_VER_S = 24
VPIDX_TYPE = 8
VPIDX_SUM = 96
VPIDX_ICON = 128                  # v2：记录尾部 char icon[128]
VPIDX_ICON_OFF = 200              # v2：icon 在记录内的偏移（200 + 128 == VPIDX_REC_V2）
VPIDX_PAGE_DEF = 24
VPIDX_PAGE_MAX = 128
VPIDX_ST_AVAIL, VPIDX_ST_INST, VPIDX_ST_UPG = 0, 1, 2
VPIDX_F_SHA = 0x01

STATE_NAMES = {VPIDX_ST_AVAIL: "avail", VPIDX_ST_INST: "installed", VPIDX_ST_UPG: "upgradable"}
TYPES = ("native", "linux", "windows")


class IdbError(Exception):
    """读失败：`reason` 用 vp_idx.h 同一套词（bad-magic/bad-ver/bad-rec-size/truncated/short-read/
    page-oob/usage/no-file），测试把它原样打进 FAIL 明细。"""

    def __init__(self, reason, detail="", got=None, want=None):
        self.reason = reason
        self.detail = detail
        self.got = got
        self.want = want
        Exception.__init__(self, "%s: %s" % (reason, detail) if detail else reason)

    def __str__(self):
        bits = ["reason=%s" % self.reason]
        if self.detail:
            bits.append("detail=%s" % self.detail)
        if self.got is not None:
            bits.append("got=%s" % (self.got,))
        if self.want is not None:
            bits.append("want=%s" % (self.want,))
        return " ".join(bits)


class Header(object):
    __slots__ = ("magic", "ver", "rec_size", "rec_count", "raw_count", "flags",
                 "build_ms", "built_unix", "sha256", "file_bytes")

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))

    @property
    def full(self):
        return bool(self.flags & 1)

    @property
    def sha_hex(self):
        return self.sha256.hex()

    def dict(self):
        return {"magic": self.magic, "ver": self.ver, "rec_size": self.rec_size,
                "rec_count": self.rec_count, "raw_count": self.raw_count,
                "flags": self.flags, "full": self.full, "build_ms": self.build_ms,
                "built_unix": self.built_unix, "sha256": self.sha_hex,
                "file_bytes": self.file_bytes}


class Rec(object):
    """一条定长记录（v1 = 200 B / v2 = 328 B；`*_raw` 是未解码的定长字节）。

    `icon` 只有 v2 有；v1 库的 icon 一律是空串（= 商店回退色块 + reason=old-index）。
    """
    __slots__ = ("name", "ver", "type", "summary", "size", "state", "src", "flags",
                 "icon", "name_raw", "ver_raw", "type_raw", "summary_raw", "icon_raw",
                 "offset", "rec_size")

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))
        if self.icon is None:
            self.icon = ""
        if self.icon_raw is None:
            self.icon_raw = b""

    @property
    def has_sha(self):
        return bool(self.flags & VPIDX_F_SHA)

    @property
    def state_name(self):
        return STATE_NAMES.get(self.state, "?%d" % self.state)

    def dict(self):
        return {"name": self.name, "ver": self.ver, "type": self.type,
                "summary": self.summary, "size": self.size, "state": self.state,
                "src": self.src, "flags": self.flags, "icon": self.icon,
                "offset": self.offset, "rec_size": self.rec_size}

    def __repr__(self):
        return "<Rec %s %s %s size=%d src=%d icon=%r>" % (self.name, self.ver, self.type,
                                                          self.size, self.src, self.icon)


# ==================== 读字节 ====================
def _load(src):
    """src = 路径（str/PathLike）或 bytes；返回整个文件字节。"""
    if isinstance(src, (bytes, bytearray)):
        return bytes(src)
    try:
        with open(src, "rb") as f:
            return f.read()
    except OSError as e:
        raise IdbError("no-file", "%s: %s" % (src, e))


def _cstr(raw):
    """定长字段 -> (str, 是否有 NUL 结尾)。没有 NUL 说明字段被写满（可能是截断 bug）。"""
    z = raw.find(b"\x00")
    body = raw if z < 0 else raw[:z]
    return body.decode("utf-8", "replace"), z >= 0


def read_header(src):
    """读 64 B 头，**按头自己声明的 ver/rec_size** 校验（v1=200 / v2=328 都接受）。"""
    blob = _load(src)
    if len(blob) < VPIDX_HDR:
        raise IdbError("short-read", "文件短于 64 B 头", got=len(blob), want=VPIDX_HDR)
    magic, ver, rec_size, rec_count, raw_count, flags, build_ms, built_unix = \
        struct.unpack_from("<IHHIIIIQ", blob, 0)
    if magic != VPIDX_MAGIC:
        raise IdbError("bad-magic", "0x%08x (期望 0x%08x \"VIDX\")" % (magic, VPIDX_MAGIC),
                       got="0x%08x" % magic, want="0x%08x" % VPIDX_MAGIC)
    if ver not in VER_REC:
        raise IdbError("bad-ver", "ver=%d（读侧只认 %s）" % (ver, list(VPIDX_VERS)),
                       got=ver, want=list(VPIDX_VERS))
    want_rec = VER_REC[ver]
    if rec_size != want_rec:
        # ★ 与 vp_idx.h 的读侧兼容表逐字一致：rec_size 必须等于该 ver 的宽度，
        #   rec_size 与 ver 不匹配就是 bad-rec-size（绝不按"哪个像就用哪个"猜）。
        raise IdbError("bad-rec-size", "ver=%d 要求 rec_size=%d，头里写的是 %d"
                       % (ver, want_rec, rec_size), got=rec_size, want=want_rec)
    want_bytes = VPIDX_HDR + rec_count * rec_size
    if len(blob) < want_bytes:
        raise IdbError("truncated", "rec_count=%d * rec_size=%d 需要 %d B"
                       % (rec_count, rec_size, want_bytes),
                       got=len(blob), want=want_bytes)
    if len(blob) > want_bytes:
        raise IdbError("truncated", "文件比 rec_count 算出来的多（%d B 多余）"
                       % (len(blob) - want_bytes), got=len(blob), want=want_bytes)
    return Header(magic=magic, ver=ver, rec_size=rec_size, rec_count=rec_count,
                  raw_count=raw_count, flags=flags, build_ms=build_ms,
                  built_unix=built_unix, sha256=blob[32:64], file_bytes=len(blob))


def _rec_at(blob, i, rec_size=None, ver=None):
    """第 i 条记录。**偏移只用 rec_size 算**（`64 + i*rec_size`），v1/v2 共用一套。"""
    if rec_size is None or ver is None:
        h = read_header(blob)
        rec_size, ver = h.rec_size, h.ver
    off = VPIDX_HDR + i * rec_size
    name_raw = blob[off:off + VPIDX_NAME]
    ver_raw = blob[off + 64:off + 64 + VPIDX_VER_S]
    type_raw = blob[off + 88:off + 88 + VPIDX_TYPE]
    sum_raw = blob[off + 96:off + 96 + VPIDX_SUM]
    size, state, src, flags = struct.unpack_from("<IHBB", blob, off + 192)
    name, _ = _cstr(name_raw)
    ver_s, _ = _cstr(ver_raw)
    typ, _ = _cstr(type_raw)
    summ, _ = _cstr(sum_raw)
    icon_raw = b""
    icon = ""
    if ver >= VPIDX_VER_2 and rec_size >= VPIDX_REC_V2:
        icon_raw = blob[off + VPIDX_ICON_OFF:off + VPIDX_ICON_OFF + VPIDX_ICON]
        icon, _ = _cstr(icon_raw)          # v1 库根本没有这 128 B -> 上面两个 if 保证是 ""
    return Rec(name=name, ver=ver_s, type=typ, summary=summ, size=size, state=state,
               src=src, flags=flags, icon=icon, name_raw=name_raw, ver_raw=ver_raw,
               type_raw=type_raw, summary_raw=sum_raw, icon_raw=icon_raw,
               offset=off, rec_size=rec_size)


def read_records(src):
    """整份记录的 list（O(N) 一次读完；分页判据请用 read_page，它才模拟读侧 O(page)）。"""
    blob = _load(src)
    h = read_header(blob)
    return [_rec_at(blob, i, h.rec_size, h.ver) for i in range(h.rec_count)]


def read_page(src, page, page_size=VPIDX_PAGE_DEF):
    """按页取记录，返回 (recs, total)。语义与 docs §2.3 / vp_idx_read_page 对齐：

    * `page` 从 **1** 起；`page_size` 1..VPIDX_PAGE_MAX(128)；
    * 最后一页不足 page_size 是**正常**；
    * page 起点 ≥ 总条数 -> IdbError("page-oob")（= VP_E_CORRUPT）；
    * page<1 / page_size 越界 -> IdbError("usage")（= VP_E_USAGE）。
    """
    if not isinstance(page, int) or page < 1:
        raise IdbError("usage", "page 必须 >= 1", got=page, want=">=1")
    if not isinstance(page_size, int) or page_size < 1 or page_size > VPIDX_PAGE_MAX:
        raise IdbError("usage", "page_size 必须 1..%d" % VPIDX_PAGE_MAX,
                       got=page_size, want="1..%d" % VPIDX_PAGE_MAX)
    blob = _load(src)
    h = read_header(blob)
    start = (page - 1) * page_size
    if start >= h.rec_count:
        raise IdbError("page-oob", "page=%d page_size=%d 起点=%d >= rec_count=%d"
                       % (page, page_size, start, h.rec_count),
                       got=start, want="<%d" % h.rec_count)
    end = min(start + page_size, h.rec_count)
    return [_rec_at(blob, i, h.rec_size, h.ver) for i in range(start, end)], h.rec_count


def page_count(total, page_size=VPIDX_PAGE_DEF):
    if total <= 0:
        return 0
    return (total + page_size - 1) // page_size


def names(src):
    return [r.name for r in read_records(src)]


def find_by_name(src, name):
    """按 name **二分查找**（索引按 name 字节序升序，所以这里可以真二分）。

    返回 Rec 或 None。名字比较一律走 UTF-8 字节序（与 C 侧 strcmp 口径一致）。
    """
    blob = _load(src)
    h = read_header(blob)
    want = name.encode("utf-8") if isinstance(name, str) else bytes(name)
    lo, hi = 0, h.rec_count - 1
    while lo <= hi:
        mid = (lo + hi) // 2
        r = _rec_at(blob, mid, h.rec_size, h.ver)
        got = r.name.encode("utf-8")
        if got == want:
            return r
        if got < want:
            lo = mid + 1
        else:
            hi = mid - 1
    return None
def scan(src, kw=None):
    """全量扫描统计（O(N)，给「记录没损坏 / 排序 / 去重 / 关键字命中」这类判据用）。

    返回 dict：
      ver/rec_size/rec_count/raw_count/flags/full/build_ms/built_unix/file_bytes
      reg_sha256        记录区（64 B 之后）的 sha256（十六进制）
      header_sha256     头里写的 sha256
      sha_match         两者是否一致（★「sha256(记录区) 与头一致」这条判据）
      sorted_strict     name 严格升序（无相等、无倒序）
      duplicates        重复 name 的 list（应为空）
      nul_missing       字段写满没有 NUL 的记录名 list（应为空；v2 连 icon[128] 一起查）
      bad_utf8          summary 或 name 不是合法 UTF-8 的记录名 list（中文被劈开就会进这里）
      bad_type          type 不在 native/linux/windows 的记录名 list
      by_type           {type: 条数}
      by_src            {src: 条数}
      states            {state: 条数}
      with_icon         带非空 icon 的记录名 list（v2 才有；v1 恒为空）
      icons             {name: icon}（只收非空那条，给「icon 与 Packages 的 Manifest-Icon 一致」用）
      kw / kw_hits      kw 非空时：name 或 summary 里含该子串（ASCII 大小写折叠）的记录名 list
    """
    blob = _load(src)
    h = read_header(blob)
    out = h.dict()
    reg = blob[VPIDX_HDR:]
    out["reg_sha256"] = hashlib.sha256(reg).hexdigest()
    out["header_sha256"] = h.sha_hex
    out["sha_match"] = (out["reg_sha256"] == out["header_sha256"])
    prev, sorted_strict, dups = None, True, []
    nul_missing, bad_utf8, bad_type = [], [], []
    by_type, by_src, states = {}, {}, {}
    with_icon, icons = [], {}
    kw_hits = []
    kwl = kw.lower() if kw else None
    for i in range(h.rec_count):
        # ★ 偏移只用头里声明的 rec_size（v1=200 / v2=328），不再写死 200。
        off = VPIDX_HDR + i * h.rec_size
        chunk = blob[off:off + h.rec_size]
        name_raw = chunk[0:VPIDX_NAME]
        sum_raw = chunk[96:96 + VPIDX_SUM]
        typ_raw = chunk[88:88 + VPIDX_TYPE]
        fields = [name_raw, chunk[64:88], typ_raw, sum_raw]
        if h.ver >= VPIDX_VER_2:
            fields.append(chunk[VPIDX_ICON_OFF:VPIDX_ICON_OFF + VPIDX_ICON])
        for raw in fields:
            if raw.find(b"\x00") < 0:
                nul_missing.append(_cstr(name_raw)[0] or "#%d" % i)
                break
        try:
            name_s = name_raw.split(b"\x00")[0].decode("utf-8")
            sum_s = sum_raw.split(b"\x00")[0].decode("utf-8")
        except UnicodeDecodeError:
            bad_utf8.append(_cstr(name_raw)[0] or "#%d" % i)
            name_s, sum_s = _cstr(name_raw)[0], _cstr(sum_raw)[0]
        typ_s = _cstr(typ_raw)[0]
        if typ_s not in TYPES:
            bad_type.append(name_s)
        by_type[typ_s] = by_type.get(typ_s, 0) + 1
        src = chunk[198]
        by_src[src] = by_src.get(src, 0) + 1
        st = struct.unpack_from("<H", chunk, 196)[0]
        states[st] = states.get(st, 0) + 1
        if h.ver >= VPIDX_VER_2:
            icon_s = _cstr(chunk[VPIDX_ICON_OFF:VPIDX_ICON_OFF + VPIDX_ICON])[0]
            if icon_s:
                with_icon.append(name_s)
                icons[name_s] = icon_s
        if prev is not None:
            if name_s == prev:
                dups.append(name_s)
            elif name_s < prev:
                sorted_strict = False
        prev = name_s
        if kwl is not None and (kwl in name_s.lower() or kwl in sum_s.lower()):
            kw_hits.append(name_s)
    out["sorted_strict"] = sorted_strict
    out["duplicates"] = dups
    out["nul_missing"] = nul_missing
    out["bad_utf8"] = bad_utf8
    out["bad_type"] = bad_type
    out["by_type"] = by_type
    out["by_src"] = by_src
    out["states"] = states
    out["with_icon"] = with_icon
    out["icons"] = icons
    if kwl is not None:
        out["kw"] = kw
        out["kw_hits"] = kw_hits
    return out


def verify(src):
    """一票否决式结构体检：返回 (ok, problems)。problems 每条都是**人能直接看的原因**。"""
    problems = []
    try:
        st = scan(src)
    except IdbError as e:
        return False, [str(e)]
    if not st["sha_match"]:
        problems.append("头部 sha256 与记录区不一致：header=%s 实测=%s"
                        % (st["header_sha256"][:16], st["reg_sha256"][:16]))
    if not st["sorted_strict"]:
        problems.append("记录区不是 name 严格升序")
    if st["duplicates"]:
        problems.append("有重名记录：%s" % (", ".join(st["duplicates"][:4])))
    if st["nul_missing"]:
        problems.append("字段写满没有 NUL 结尾：%s" % (", ".join(st["nul_missing"][:4])))
    if st["bad_utf8"]:
        problems.append("字符串不是合法 UTF-8（中文被劈开？）：%s" % (", ".join(st["bad_utf8"][:4])))
    if st["bad_type"]:
        problems.append("type 不在 native/linux/windows：%s" % (", ".join(st["bad_type"][:4])))
    if st["file_bytes"] != VPIDX_HDR + st["rec_count"] * st["rec_size"]:
        problems.append("文件字节数 != 64 + rec_count*%d（头声明的 rec_size）" % st["rec_size"])
    return (not problems), problems


def load(src):
    """一次读进内存的便捷入口：返回 (Header, [Rec])。"""
    blob = _load(src)
    h = read_header(blob)
    return h, [_rec_at(blob, i, h.rec_size, h.ver) for i in range(h.rec_count)]


# ==================== 自检（造一份合成文件，再只用读路径验）====================
def build_db(records, ver=None):
    """[dict] -> vpm.db 字节。**只给自检 / 夹具造真库用**（正常判据只走读路径）。

    ver=1 -> 200 B 记录（没有 icon 那 128 B，写了也丢）；ver=2 -> 328 B 记录（含 char icon[128]）。
    默认 ver=VPIDX_VER（写侧当前版本 = 2）。

    为什么这个"造库"函数留在解析器里：`--self-test` 要同时验 v1/v2 两条读路径，
    vpm64_test / appstore_icon_test 又要手造一份 **v1 库**塞进夹具盘验"读侧兼容 v1"。
    两者都只需要"按格式写字节"，不需要被测实现参与。
    """
    ver = VPIDX_VER if ver is None else int(ver)
    if ver not in VER_REC:
        raise ValueError("ver 只支持 %s，给的是 %r" % (list(VPIDX_VERS), ver))
    rec_size = VER_REC[ver]
    body = bytearray()
    for r in records:
        def field(s, n):
            b = s.encode("utf-8") if isinstance(s, str) else bytes(s)
            if len(b) >= n:
                raise ValueError("字段超长：%r (%d >= %d)" % (s, len(b), n))
            return b + b"\x00" * (n - len(b))
        body += field(r["name"], VPIDX_NAME)
        body += field(r.get("ver", "1.0.0"), VPIDX_VER_S)
        body += field(r.get("type", "native"), VPIDX_TYPE)
        body += field(r.get("summary", ""), VPIDX_SUM)
        body += struct.pack("<IHBB", int(r.get("size", 0)), int(r.get("state", 0)),
                            int(r.get("src", 0)), int(r.get("flags", VPIDX_F_SHA)))
        if ver >= VPIDX_VER_2:
            body += field(r.get("icon", ""), VPIDX_ICON)      # char icon[128]
    assert len(body) == len(records) * rec_size, (len(body), len(records) * rec_size)
    sha = hashlib.sha256(bytes(body)).digest()
    hdr = struct.pack("<IHHIIIIQ", VPIDX_MAGIC, ver, rec_size, len(records),
                      len(records), 1, 42, 1700000000) + sha
    assert len(hdr) == VPIDX_HDR
    return bytes(hdr + body)


def _demo_db(records, ver=None):
    """老名字的别名（v0.14.0 的自检与外部调用都用过它）。"""
    return build_db(records, ver=ver)


def self_test():
    import tempfile
    import shutil

    passed = failed = 0
    fails = []

    def ck(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print("  PASS %-56s %s" % (name, detail))
        else:
            failed += 1
            fails.append(name)
            print("  FAIL %-56s %s" % (name, detail))

    def want_err(name, fn, reason):
        try:
            fn()
        except IdbError as e:
            ck(name, e.reason == reason, "reason=%s" % e.reason)
        else:
            ck(name, False, "没报错")

    tmp = tempfile.mkdtemp(prefix="idxdb_")
    try:
        # 53 条：排序后 3 页（24 + 24 + 5）
        recs = [{"name": "pkg-%03d" % i, "ver": "1.0.%d" % (i % 7), "type": "native",
                 "summary": "fixture %03d" % i, "size": 1024 + i, "state": 0,
                 "src": i % 3, "flags": 1} for i in range(50)]
        recs.append({"name": "qq-music", "ver": "1.0.0", "type": "native",
                     "summary": "QQ 音乐", "size": 4096, "src": 0, "flags": 1})
        recs.append({"name": "zz-a", "ver": "2.0", "type": "linux", "summary": "", "size": 1})
        recs.append({"name": "zz-b", "ver": "2.0", "type": "windows", "summary": "尾页"})
        recs.sort(key=lambda r: r["name"].encode("utf-8"))
        # ================= v1（ver=1 / 200 B 记录）：**老口径一条都不减** =================
        db = build_db(recs, ver=VPIDX_VER_1)
        path = os.path.join(tmp, "vpm_v1.db")
        with open(path, "wb") as f:
            f.write(db)

        h = read_header(path)
        ck("v1 头 magic/ver/rec_size 正确（ver=1 rec_size=200）",
           h.magic == VPIDX_MAGIC and h.ver == 1 and h.rec_size == 200,
           "ver=%d rec_size=%d" % (h.ver, h.rec_size))
        ck("v1 头 rec_count=53 raw_count=53 flags full",
           (h.rec_count, h.raw_count, h.full) == (53, 53, True),
           "rec_count=%d raw=%d full=%d" % (h.rec_count, h.raw_count, h.full))
        ck("v1 文件长度 = 64 + 53*200", h.file_bytes == 64 + 53 * 200, "%d B" % h.file_bytes)
        ck("v1 头 sha256 == 记录区 sha256",
           h.sha_hex == hashlib.sha256(db[64:]).hexdigest())

        recs_out = read_records(path)
        ck("v1 读回 53 条且 name 有序", len(recs_out) == 53 and
           [r.name for r in recs_out] == sorted(r.name for r in recs_out))
        ck("v1 200 B 记录字段全部落位（抽 qq-music）",
           [r for r in recs_out if r.name == "qq-music"][0].summary == "QQ 音乐" and
           [r for r in recs_out if r.name == "qq-music"][0].size == 4096 and
           [r for r in recs_out if r.name == "qq-music"][0].has_sha)
        ck("v1 记录的 icon 恒为空串（那 128 B 根本不存在）",
           all(r.icon == "" and r.icon_raw == b"" for r in recs_out),
           "非空条数=%d" % len([r for r in recs_out if r.icon]))

        p1, total = read_page(path, 1, 24)
        p3, _ = read_page(path, 3, 24)
        ck("v1 首页 24 条 / 末页 5 条 / total=53",
           len(p1) == 24 and len(p3) == 5 and total == 53,
           "%d / %d / %d" % (len(p1), len(p3), total))
        ck("v1 page_count(53,24)=3", page_count(53, 24) == 3)
        ck("v1 末页最后一条就是最大名", p3[-1].name == "zz-b", p3[-1].name)
        want_err("v1 第 4 页越界 -> page-oob", lambda: read_page(path, 4, 24), "page-oob")
        want_err("v1 page=0 -> usage", lambda: read_page(path, 0, 24), "usage")
        want_err("v1 page_size=129 -> usage", lambda: read_page(path, 1, 129), "usage")
        ck("v1 page_size=128 合法", len(read_page(path, 1, 128)[0]) == 53)

        ck("v1 二分查找命中 qq-music",
           (find_by_name(path, "qq-music") or Rec(name="")).name == "qq-music")
        ck("v1 二分查找命中最大名 zz-b", (find_by_name(path, "zz-b") or Rec(name="")).name == "zz-b")
        ck("v1 二分查找命中第一个 pkg-000",
           (find_by_name(path, "pkg-000") or Rec(name="")).name == "pkg-000")
        ck("v1 二分查找未命中返回 None", find_by_name(path, "no-such-pkg") is None)

        st = scan(path)
        ck("v1 scan: sha_match / sorted_strict / 无重名",
           st["sha_match"] and st["sorted_strict"] and not st["duplicates"])
        ck("v1 scan: bad_utf8 为空（中文没被劈开）", not st["bad_utf8"], str(st["bad_utf8"]))
        ck("v1 scan: by_type 计数正确",
           st["by_type"].get("native") == 51 and st["by_type"].get("linux") == 1
           and st["by_type"].get("windows") == 1, str(st["by_type"]))
        ck("v1 scan: with_icon 为空（v1 没有 icon 字段）", st["with_icon"] == [],
           str(st["with_icon"]))
        stq = scan(path, kw="音乐")
        ck("v1 scan kw=音乐 命中 qq-music", stq["kw_hits"] == ["qq-music"], str(stq["kw_hits"]))
        stq = scan(path, kw="QQ-MUSIC")
        ck("v1 scan kw 大小写折叠", stq["kw_hits"] == ["qq-music"], str(stq["kw_hits"]))
        ok, probs = verify(path)
        ck("v1 verify 全绿", ok, "; ".join(probs))

        # ================= v2（ver=2 / 328 B 记录，尾部 char icon[128]）=================
        recs2 = [dict(r) for r in recs]
        for r in recs2:
            if r["name"] == "qq-music":
                r["icon"] = "/usr/share/qq-music/icon.png"
        db2 = build_db(recs2, ver=VPIDX_VER_2)
        path2 = os.path.join(tmp, "vpm_v2.db")
        with open(path2, "wb") as f:
            f.write(db2)

        h2 = read_header(path2)
        ck("v2 头 magic/ver/rec_size 正确（ver=2 rec_size=328）",
           h2.magic == VPIDX_MAGIC and h2.ver == 2 and h2.rec_size == 328,
           "ver=%d rec_size=%d" % (h2.ver, h2.rec_size))
        ck("v2 文件长度 = 64 + 53*328", h2.file_bytes == 64 + 53 * 328, "%d B" % h2.file_bytes)
        ck("v2 头 sha256 == 记录区 sha256（整段 53*328 B）",
           h2.sha_hex == hashlib.sha256(db2[64:]).hexdigest())

        r2 = read_records(path2)
        ck("v2 读回 53 条且 name 有序", len(r2) == 53 and
           [r.name for r in r2] == sorted(r.name for r in r2))
        ck("v2 偏移 = 64 + i*rec_size（末条 offset=64+52*328 且 name=zz-b）",
           r2[-1].offset == VPIDX_HDR + 52 * VPIDX_REC_V2 and r2[-1].name == "zz-b",
           "offset=%d name=%s" % (r2[-1].offset, r2[-1].name))
        ck("v2 每条的 rec_size 都是 328（读侧用的是头里那份）",
           all(r.rec_size == VPIDX_REC_V2 for r in r2))
        qm = [r for r in r2 if r.name == "qq-music"][0]
        ck("v2 icon 字段落位（qq-music -> /usr/share/qq-music/icon.png）",
           qm.icon == "/usr/share/qq-music/icon.png", repr(qm.icon))
        ck("v2 其余记录的 icon 是空串（`char icon[128]` 全 NUL）",
           all(r.icon == "" for r in r2 if r.name != "qq-music"),
           str([r.name for r in r2 if r.name != "qq-music" and r.icon][:3]))
        ck("v2 前 200 B 老字段不受影响（qq-music summary/size/has_sha）",
           qm.summary == "QQ 音乐" and qm.size == 4096 and qm.has_sha,
           "%r size=%d" % (qm.summary, qm.size))
        # ★ 负向：**固定的 200 B 偏移**在 v2 库上必然读错 —— 这就是"偏移必须跟 rec_size"的硬证据
        wrong = _rec_at(db2, 1, VPIDX_REC_V1, VPIDX_VER_1)
        ck("负向：把 v2 库按固定 200 B 偏移读，第 1 条名字读错（偏移必须随 rec_size）",
           wrong.name != "pkg-001", "按 200 读成 %r" % wrong.name)

        p1v2, totalv2 = read_page(path2, 1, 24)
        p3v2, _ = read_page(path2, 3, 24)
        ck("v2 分页：首页 24 条 / 末页 5 条 / total=53",
           len(p1v2) == 24 and len(p3v2) == 5 and totalv2 == 53,
           "%d / %d / %d" % (len(p1v2), len(p3v2), totalv2))
        want_err("v2 第 4 页越界 -> page-oob", lambda: read_page(path2, 4, 24), "page-oob")
        ck("v2 二分查找命中 qq-music 且带回 icon",
           (find_by_name(path2, "qq-music") or Rec(name="")).icon == "/usr/share/qq-music/icon.png")
        st2 = scan(path2)
        ck("v2 scan: sha_match / sorted_strict / 无重名 / 无 nul_missing",
           st2["sha_match"] and st2["sorted_strict"] and not st2["duplicates"]
           and not st2["nul_missing"],
           "nul_missing=%s" % st2["nul_missing"][:3])
        ck("v2 scan: with_icon 恰好 [qq-music] 且值正确",
           st2["with_icon"] == ["qq-music"]
           and st2["icons"].get("qq-music") == "/usr/share/qq-music/icon.png",
           str(st2["icons"]))
        ok2, probs2 = verify(path2)
        ck("v2 verify 全绿", ok2, "; ".join(probs2))

        # ---- 反向对照：每一种坏法都必须给出**可分辨**的 reason ----
        bad_magic = bytearray(db)
        bad_magic[0] ^= 0xFF
        p2 = os.path.join(tmp, "bad_magic.db")
        open(p2, "wb").write(bytes(bad_magic))
        want_err("magic 坏 -> bad-magic", lambda: read_header(p2), "bad-magic")

        bad_ver = bytearray(db)
        struct.pack_into("<H", bad_ver, 4, 3)          # ★ 只有 1/2 合法；3 = 未知版本
        p3f = os.path.join(tmp, "bad_ver.db")
        open(p3f, "wb").write(bytes(bad_ver))
        want_err("ver 未知（3）-> bad-ver", lambda: read_header(p3f), "bad-ver")

        bad_rec = bytearray(db)
        struct.pack_into("<H", bad_rec, 6, 198)
        p4 = os.path.join(tmp, "bad_rec.db")
        open(p4, "wb").write(bytes(bad_rec))
        want_err("v1 头里 rec_size=198 坏 -> bad-rec-size", lambda: read_header(p4), "bad-rec-size")

        # ★ v0.14.1：rec_size 与 ver **不匹配**也是 bad-rec-size（四条组合里只有两条合法）
        v1_as_v2 = bytearray(db)
        struct.pack_into("<H", v1_as_v2, 6, VPIDX_REC_V2)
        p4b = os.path.join(tmp, "v1_as_328.db")
        open(p4b, "wb").write(bytes(v1_as_v2))
        want_err("ver=1 但 rec_size=328 -> bad-rec-size",
                 lambda: read_header(p4b), "bad-rec-size")
        v2_as_v1 = bytearray(db2)
        struct.pack_into("<H", v2_as_v1, 6, VPIDX_REC_V1)
        p4c = os.path.join(tmp, "v2_as_200.db")
        open(p4c, "wb").write(bytes(v2_as_v1))
        want_err("ver=2 但 rec_size=200 -> bad-rec-size",
                 lambda: read_header(p4c), "bad-rec-size")

        p5 = os.path.join(tmp, "short.db")
        open(p5, "wb").write(db[:40])
        want_err("短于 64 B -> short-read", lambda: read_header(p5), "short-read")

        p6 = os.path.join(tmp, "trunc.db")
        open(p6, "wb").write(db[:-10])
        want_err("v1 记录区被截断 -> truncated", lambda: read_header(p6), "truncated")

        p6b = os.path.join(tmp, "trunc_v2.db")
        open(p6b, "wb").write(db2[:-10])
        want_err("v2 记录区被截断 -> truncated", lambda: read_header(p6b), "truncated")

        p7 = os.path.join(tmp, "grow.db")
        open(p7, "wb").write(db + b"\x00" * 8)
        want_err("文件多出字节 -> truncated（不静默放过）", lambda: read_header(p7), "truncated")

        bad_sha = bytearray(db)
        bad_sha[40] ^= 0xFF
        p8 = os.path.join(tmp, "bad_sha.db")
        open(p8, "wb").write(bytes(bad_sha))
        ok, probs = verify(p8)
        ck("头 sha 被改 -> verify 不绿且说清原因", (not ok) and any("sha256" in p for p in probs),
           "; ".join(probs))

        unsorted = build_db([{"name": "b"}, {"name": "a"}])
        p9 = os.path.join(tmp, "unsorted.db")
        open(p9, "wb").write(unsorted)
        ok, probs = verify(p9)
        ck("倒序记录 -> verify 不绿且说「不是严格升序」",
           (not ok) and any("升序" in p for p in probs), "; ".join(probs))

        dup = build_db([{"name": "a"}, {"name": "a"}])
        p10 = os.path.join(tmp, "dup.db")
        open(p10, "wb").write(dup)
        ok, probs = verify(p10)
        ck("重名记录 -> verify 不绿", (not ok) and any("重名" in p for p in probs), "; ".join(probs))

        want_err("不存在的文件 -> no-file", lambda: read_header(os.path.join(tmp, "nope.db")),
                 "no-file")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + failed
    print("\nidxdb_parse self-test: %d/%d PASS" % (passed, total))
    if failed:
        print("失败项： " + ", ".join(fails))
        return 1
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="idxdb_parse.py",
        description="纯 Python 独立解析 /var/lib/vpm/index/vpm.db（只按 user/vpm/vp_idx.h 的字节布局）",
        epilog=("  例：py -3 tests/idxdb_parse.py --file build64/vpm.db --page 1\n"
                "      py -3 tests/idxdb_parse.py --file build64/vpm.db --find qq-music\n"
                "      py -3 tests/idxdb_parse.py --self-test\n"),
    )
    ap.add_argument("--file", default=None, help="vpm.db 路径")
    ap.add_argument("--page", type=int, default=0, help="打印第 N 页（从 1 起；0 = 不打印）")
    ap.add_argument("--page-size", type=int, default=VPIDX_PAGE_DEF, help="每页条数（1..128）")
    ap.add_argument("--find", default=None, help="按名字二分查找")
    ap.add_argument("--kw", default=None, help="全量扫描时统计关键字命中")
    ap.add_argument("--json", action="store_true", help="输出 JSON（给别的脚本吃）")
    ap.add_argument("--self-test", action="store_true", help="造合成文件 + 逐条自检")
    args = ap.parse_args(argv)

    if args.self_test or not args.file:
        return self_test()
    out = {"file": args.file}
    try:
        h = read_header(args.file)
        out["header"] = h.dict()
        out["verify"] = dict(zip(("ok", "problems"), verify(args.file)))
        out["scan"] = scan(args.file, kw=args.kw)
        if args.page:
            recs, total = read_page(args.file, args.page, args.page_size)
            out["page"] = {"n": args.page, "size": args.page_size, "got": len(recs),
                           "total": total, "recs": [r.dict() for r in recs]}
        if args.find:
            r = find_by_name(args.file, args.find)
            out["find"] = {"name": args.find, "hit": r is not None,
                           "rec": r.dict() if r else None}
    except IdbError as e:
        out["error"] = str(e)
        if args.json:
            print(json.dumps(out, ensure_ascii=False, indent=2))
        else:
            print("错误：%s" % e)
        return 1
    if args.json:
        print(json.dumps(out, ensure_ascii=False, indent=2))
    else:
        print("文件：%s（%d B）" % (args.file, out["header"]["file_bytes"]))
        print("头：rec_count=%d raw_count=%d flags=0x%x full=%s sha=%s…" %
              (out["header"]["rec_count"], out["header"]["raw_count"], out["header"]["flags"],
               out["header"]["full"], out["header"]["sha256"][:16]))
        print("体检：%s%s" % ("OK" if out["verify"]["ok"] else "FAIL",
                            "" if out["verify"]["ok"] else "；" + "；".join(out["verify"]["problems"])))
        st = out["scan"]
        print("统计：by_type=%s by_src=%s 严格升序=%s 重名=%d"
              % (st["by_type"], st["by_src"], st["sorted_strict"], len(st["duplicates"])))
        if "kw" in st:
            print("搜索 kw=%s 命中 %d 条：%s" % (st["kw"], len(st["kw_hits"]), st["kw_hits"][:8]))
        if args.page:
            pg = out["page"]
            print("第 %d 页（page_size=%d）：got=%d total=%d"
                  % (pg["n"], pg["size"], pg["got"], pg["total"]))
            for r in pg["recs"]:
                print("  %-24s %-10s %-8s size=%-8d state=%s summary=%s"
                      % (r["name"], r["ver"], r["type"], r["size"],
                         STATE_NAMES.get(r["state"], r["state"]), r["summary"][:40]))
        if args.find:
            print("查找 %s：%s" % (args.find, out["find"]["rec"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
