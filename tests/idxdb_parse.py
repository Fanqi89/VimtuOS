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
      * 唯一真源就是 vp_idx.h 那段「磁盘格式」注释（64 B 头 + 定长 200 B 记录）。

字节布局（= user/vpm/vp_idx.h，逐字段抄，别在这里自创）
    头 64 B（全部小端、无对齐填充）：
      0  u32 magic=0x58444956("VIDX") | 4  u16 ver=1 | 6  u16 rec_size=200
      8  u32 rec_count                 | 12 u32 raw_count
      16 u32 flags(bit0=1 本次全量)     | 20 u32 build_ms
      24 u64 built_unix                | 32 32B sha256(**记录区**)
    记录 200 B，第 i 条在 64 + i*200：
      0  char name[64] | 64 char ver[24] | 88 char type[8] | 96 char summary[96]
      192 u32 size | 196 u16 state | 198 u8 src | 199 u8 flags(bit0=给了 SHA256)

用法（既当库用，也能单独跑）
    import idxdb_parse as IDX
    h = IDX.read_header("/path/vpm.db")
    recs, total = IDX.read_page("/path/vpm.db", 1, 24)
    r = IDX.find_by_name("/path/vpm.db", "qq-music")
    st = IDX.scan("/path/vpm.db")               # 全量扫描统计（含 sha 校验/排序/重复检测）
    ok, problems = IDX.verify("/path/vpm.db")   # 一票否决式的结构体检

    py -3 tests/idxdb_parse.py --self-test      # 造合成文件 + 逐条验（末行 N/N PASS）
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
VPIDX_VER = 1
VPIDX_HDR = 64
VPIDX_REC = 200
VPIDX_NAME = 64
VPIDX_VER_S = 24
VPIDX_TYPE = 8
VPIDX_SUM = 96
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
    """一条 200 B 记录（`*_raw` 是未经解码的定长字节，判「有没有被劈开」要看它）。"""
    __slots__ = ("name", "ver", "type", "summary", "size", "state", "src", "flags",
                 "name_raw", "ver_raw", "type_raw", "summary_raw", "offset")

    def __init__(self, **kw):
        for k in self.__slots__:
            setattr(self, k, kw.get(k))

    @property
    def has_sha(self):
        return bool(self.flags & VPIDX_F_SHA)

    @property
    def state_name(self):
        return STATE_NAMES.get(self.state, "?%d" % self.state)

    def dict(self):
        return {"name": self.name, "ver": self.ver, "type": self.type,
                "summary": self.summary, "size": self.size, "state": self.state,
                "src": self.src, "flags": self.flags, "offset": self.offset}

    def __repr__(self):
        return "<Rec %s %s %s size=%d src=%d>" % (self.name, self.ver, self.type,
                                                  self.size, self.src)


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
    blob = _load(src)
    if len(blob) < VPIDX_HDR:
        raise IdbError("short-read", "文件短于 64 B 头", got=len(blob), want=VPIDX_HDR)
    magic, ver, rec_size, rec_count, raw_count, flags, build_ms, built_unix = \
        struct.unpack_from("<IHHIIIIQ", blob, 0)
    if magic != VPIDX_MAGIC:
        raise IdbError("bad-magic", "0x%08x (期望 0x%08x \"VIDX\")" % (magic, VPIDX_MAGIC),
                       got="0x%08x" % magic, want="0x%08x" % VPIDX_MAGIC)
    if ver != VPIDX_VER:
        raise IdbError("bad-ver", "ver=%d" % ver, got=ver, want=VPIDX_VER)
    if rec_size != VPIDX_REC:
        raise IdbError("bad-rec-size", "rec_size=%d" % rec_size, got=rec_size, want=VPIDX_REC)
    want_bytes = VPIDX_HDR + rec_count * VPIDX_REC
    if len(blob) < want_bytes:
        raise IdbError("truncated", "rec_count=%d 需要 %d B" % (rec_count, want_bytes),
                       got=len(blob), want=want_bytes)
    if len(blob) > want_bytes:
        raise IdbError("truncated", "文件比 rec_count 算出来的多（%d B 多余）"
                       % (len(blob) - want_bytes), got=len(blob), want=want_bytes)
    return Header(magic=magic, ver=ver, rec_size=rec_size, rec_count=rec_count,
                  raw_count=raw_count, flags=flags, build_ms=build_ms,
                  built_unix=built_unix, sha256=blob[32:64], file_bytes=len(blob))


def _rec_at(blob, i):
    off = VPIDX_HDR + i * VPIDX_REC
    name_raw = blob[off:off + VPIDX_NAME]
    ver_raw = blob[off + 64:off + 64 + VPIDX_VER_S]
    type_raw = blob[off + 88:off + 88 + VPIDX_TYPE]
    sum_raw = blob[off + 96:off + 96 + VPIDX_SUM]
    size, state, src, flags = struct.unpack_from("<IHBB", blob, off + 192)
    name, _ = _cstr(name_raw)
    ver, _ = _cstr(ver_raw)
    typ, _ = _cstr(type_raw)
    summ, _ = _cstr(sum_raw)
    return Rec(name=name, ver=ver, type=typ, summary=summ, size=size, state=state,
               src=src, flags=flags, name_raw=name_raw, ver_raw=ver_raw,
               type_raw=type_raw, summary_raw=sum_raw, offset=off)


def read_records(src):
    """整份记录的 list（O(N) 一次读完；分页判据请用 read_page，它才模拟读侧 O(page)）。"""
    blob = _load(src)
    h = read_header(blob)
    return [_rec_at(blob, i) for i in range(h.rec_count)]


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
    return [_rec_at(blob, i) for i in range(start, end)], h.rec_count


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
        r = _rec_at(blob, mid)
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
      rec_count/raw_count/flags/full/build_ms/built_unix/file_bytes
      reg_sha256        记录区（64 B 之后）的 sha256（十六进制）
      header_sha256     头里写的 sha256
      sha_match         两者是否一致（★「sha256(记录区) 与头一致」这条判据）
      sorted_strict     name 严格升序（无相等、无倒序）
      duplicates        重复 name 的 list（应为空）
      nul_missing       字段写满没有 NUL 的记录名 list（应为空）
      bad_utf8          summary 或 name 不是合法 UTF-8 的记录名 list（中文被劈开就会进这里）
      bad_type          type 不在 native/linux/windows 的记录名 list
      by_type           {type: 条数}
      by_src            {src: 条数}
      states            {state: 条数}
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
    kw_hits = []
    kwl = kw.lower() if kw else None
    for i in range(h.rec_count):
        off = VPIDX_HDR + i * VPIDX_REC
        chunk = blob[off:off + VPIDX_REC]
        name_raw = chunk[0:VPIDX_NAME]
        sum_raw = chunk[96:96 + VPIDX_SUM]
        typ_raw = chunk[88:88 + VPIDX_TYPE]
        for raw in (name_raw, chunk[64:88], typ_raw, sum_raw):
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
    if st["file_bytes"] != VPIDX_HDR + st["rec_count"] * VPIDX_REC:
        problems.append("文件字节数 != 64 + rec_count*200")
    return (not problems), problems


def load(src):
    """一次读进内存的便捷入口：返回 (Header, [Rec])。"""
    blob = _load(src)
    h = read_header(blob)
    return h, [_rec_at(blob, i) for i in range(h.rec_count)]


# ==================== 自检（造一份合成文件，再只用读路径验）====================
def _demo_db(records):
    """[dict] -> vpm.db 字节。**只给自检用**（测试的断言只走读路径，绝不用它来造被测物）。"""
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
    sha = hashlib.sha256(bytes(body)).digest()
    hdr = struct.pack("<IHHIIIIQ", VPIDX_MAGIC, VPIDX_VER, VPIDX_REC, len(records),
                      len(records), 1, 42, 1700000000) + sha
    assert len(hdr) == VPIDX_HDR
    return bytes(hdr + body)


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
        db = _demo_db(recs)
        path = os.path.join(tmp, "vpm.db")
        with open(path, "wb") as f:
            f.write(db)

        h = read_header(path)
        ck("头 magic/ver/rec_size 正确",
           h.magic == VPIDX_MAGIC and h.ver == 1 and h.rec_size == 200)
        ck("头 rec_count=53 raw_count=53 flags full", 
           (h.rec_count, h.raw_count, h.full) == (53, 53, True),
           "rec_count=%d raw=%d full=%d" % (h.rec_count, h.raw_count, h.full))
        ck("文件长度 = 64 + 53*200", h.file_bytes == 64 + 53 * 200, "%d B" % h.file_bytes)
        ck("头 sha256 == 记录区 sha256",
           h.sha_hex == hashlib.sha256(db[64:]).hexdigest())

        recs_out = read_records(path)
        ck("读回 53 条且 name 有序", len(recs_out) == 53 and
           [r.name for r in recs_out] == sorted(r.name for r in recs_out))
        ck("200 B 记录字段全部落位（抽 qq-music）",
           [r for r in recs_out if r.name == "qq-music"][0].summary == "QQ 音乐" and
           [r for r in recs_out if r.name == "qq-music"][0].size == 4096 and
           [r for r in recs_out if r.name == "qq-music"][0].has_sha)

        p1, total = read_page(path, 1, 24)
        p3, _ = read_page(path, 3, 24)
        ck("首页 24 条 / 末页 5 条 / total=53",
           len(p1) == 24 and len(p3) == 5 and total == 53,
           "%d / %d / %d" % (len(p1), len(p3), total))
        ck("page_count(53,24)=3", page_count(53, 24) == 3)
        ck("末页最后一条就是最大名", p3[-1].name == "zz-b", p3[-1].name)
        want_err("第 4 页越界 -> page-oob", lambda: read_page(path, 4, 24), "page-oob")
        want_err("page=0 -> usage", lambda: read_page(path, 0, 24), "usage")
        want_err("page_size=129 -> usage", lambda: read_page(path, 1, 129), "usage")
        ck("page_size=128 合法", len(read_page(path, 1, 128)[0]) == 53)

        ck("二分查找命中 qq-music",
           (find_by_name(path, "qq-music") or Rec(name="")).name == "qq-music")
        ck("二分查找命中最大名 zz-b", (find_by_name(path, "zz-b") or Rec(name="")).name == "zz-b")
        ck("二分查找命中第一个 pkg-000", 
           (find_by_name(path, "pkg-000") or Rec(name="")).name == "pkg-000")
        ck("二分查找未命中返回 None", find_by_name(path, "no-such-pkg") is None)

        st = scan(path)
        ck("scan: sha_match / sorted_strict / 无重名",
           st["sha_match"] and st["sorted_strict"] and not st["duplicates"])
        ck("scan: bad_utf8 为空（中文没被劈开）", not st["bad_utf8"], str(st["bad_utf8"]))
        ck("scan: by_type 计数正确",
           st["by_type"].get("native") == 51 and st["by_type"].get("linux") == 1
           and st["by_type"].get("windows") == 1, str(st["by_type"]))
        stq = scan(path, kw="音乐")
        ck("scan kw=音乐 命中 qq-music", stq["kw_hits"] == ["qq-music"], str(stq["kw_hits"]))
        stq = scan(path, kw="QQ-MUSIC")
        ck("scan kw 大小写折叠", stq["kw_hits"] == ["qq-music"], str(stq["kw_hits"]))
        ok, probs = verify(path)
        ck("verify 全绿", ok, "; ".join(probs))

        # ---- 反向对照：每一种坏法都必须给出**可分辨**的 reason ----
        bad_magic = bytearray(db)
        bad_magic[0] ^= 0xFF
        p2 = os.path.join(tmp, "bad_magic.db")
        open(p2, "wb").write(bytes(bad_magic))
        want_err("magic 坏 -> bad-magic", lambda: read_header(p2), "bad-magic")

        bad_ver = bytearray(db)
        struct.pack_into("<H", bad_ver, 4, 2)
        p3f = os.path.join(tmp, "bad_ver.db")
        open(p3f, "wb").write(bytes(bad_ver))
        want_err("ver 坏 -> bad-ver", lambda: read_header(p3f), "bad-ver")

        bad_rec = bytearray(db)
        struct.pack_into("<H", bad_rec, 6, 198)
        p4 = os.path.join(tmp, "bad_rec.db")
        open(p4, "wb").write(bytes(bad_rec))
        want_err("rec_size 坏 -> bad-rec-size", lambda: read_header(p4), "bad-rec-size")

        p5 = os.path.join(tmp, "short.db")
        open(p5, "wb").write(db[:40])
        want_err("短于 64 B -> short-read", lambda: read_header(p5), "short-read")

        p6 = os.path.join(tmp, "trunc.db")
        open(p6, "wb").write(db[:-10])
        want_err("记录区被截断 -> truncated", lambda: read_header(p6), "truncated")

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

        unsorted = _demo_db([{"name": "b"}, {"name": "a"}])
        p9 = os.path.join(tmp, "unsorted.db")
        open(p9, "wb").write(unsorted)
        ok, probs = verify(p9)
        ck("倒序记录 -> verify 不绿且说「不是严格升序」",
           (not ok) and any("升序" in p for p in probs), "; ".join(probs))

        dup = _demo_db([{"name": "a"}, {"name": "a"}])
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
