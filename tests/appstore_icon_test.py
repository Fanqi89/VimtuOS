#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/appstore_icon_test.py - **任务 1（真图标）的实机验收**：GUI 应用商店 /bin/store

任务书：《docs/方案_v0141_icon_resize_browser.md》§A（A1..A5）
本文件只验"图标链路"，判据逐条对着方案里的打点写，缺一条都不算完成：

  a. **三张不同真图标**（A4 + A5）
     * 三条 `[STORE] icon decode ok name=<pkg> path=<path> w=64 h=64 bytes=<n> sha256=<16hex>`，
       三个 `path` 互不相同、三个 `sha256` 互不相同，且**每个 sha256 前 16 位 == 夹具 PNG 的
       sha256 前 16 位**（= 解出来的字节真的是我们造的那张图，不是色块/占位）。
     * `[STORE] img arena bytes=524288 ok=1` 出现一次（A1 的 512 KiB 小区 arena）。
     * **像素证据**（QEMU screendump，宿主侧 PPM；本脚本复用 tests/screen64_probe.py 的
       `read_ppm()` —— 仓库里既有的像素探针，不另造一套）：
         ① 三张卡片图标区**不是单色块**（改前 st_ui.c:302 是 `st_round(...40,40...icon_col())`
            = 一块纯色，distinct==1）；
         ② 三张卡片图标区的调色板覆盖率 >= 0.5（颜色集合来自夹具 PNG 自己，三张两两不相交，
            所以这一条同时证明"是这张图，而不是另一张/一处杂色"）；
         ③ 三张 40x40 区域两两不同（sha1 不同 + 平均通道差 > 8）。
         统计逐张打印：窗口偏移、distinct 色数、覆盖率、sha1。
         ★ 历史实测（v0.14.1，同一夹具）：三张的覆盖率 0.922 / 两两通道差 137.47 / 114.64 /
           88.04；阈值仍是"覆盖 >= 0.5、通道差 > 8"（不写死实测值，避免把噪声当契约）。

  a'. **系统图标名真的解码内置图标包**（v0.14.2；判据编号 s1..s8）
     `manifest.icon` 不以 '/' 开头（夹具里 = "terminal"）时，实现会按名字查表、读
     `/etc/iconpack.bin`、取 kind=66/size=48 的 PNG 解码上色。判据分两半且互不依赖：
       · 串口侧：`[STORE] iconpack open path=/etc/iconpack.bin bytes=38401 entries=96 ok=1`
         恰好 1 次；该包 `icon decode ok … path=pack:apps/terminal@48.png w=48 h=48 … kind=sysname`；
         且**没有**该包的 fallback 行（旧期望 sysname/not-abs 作废）。
       · 宿主侧（**与被测实现解耦**）：用纯 struct/zlib 自己解析 build/iconpack.bin，取
         kind=66 且 size=48 的唯一条目，断言该 blob 的 sha256 前 16 位**逐字等于**串口
         decode ok 行里的 `sha256=`（同时 crc32/bytes 与条目表对得上）。这是"解的就是包里
         那段字节"的硬证据 —— 同名文件 / 色块 / 别的档位都过不了。
       · 像素：该卡片 40×40 覆盖度 > 0.05（不是纯色块、不是空白），且与三张真图标两两不同。
         调色板来自宿主侧按实现公式算出的"期望图"（品牌色 + alpha 掩膜 + 最近邻 + 混底色）。

  b. **缓存生效**（A5）
     `[STORE] icon decode count=<n> frame=<n>` 的 (frame, count) 序列：count 不随帧数增长
     （给出帧号与 count），且出现 `[STORE] icon cache hit name=`。

  c. **刷新阶段零包体/零图标 GET**（§A3 铁律）
     `tools/vpm_serve.py` 的 req.jsonl 里，被测方的请求**全部**是 `/<src>/Packages`：
     没有 `.vpm`、没有 `.png`、没有 `/repo/`；且 HTTP 源真的被走过（至少 1 条 Packages）。
     ★ 本夹具的包体放在**本地 file:// 仓库**（/opt/vpm/repo），所以连"用户点安装"那几步
       也不该出现任何包体 GET —— 判据取的是更强的那一版。

  d. **四种失败回退**（A4）+ **系统图标名正向**（a'）
     badpng（截断 PNG）/ dotdot（`..` 越权）/ gone（装好后 `vpm remove` 把图标文件删掉）/
     none（manifest.icon = "no-such-icon"，名字不在名字表里）：
     每种都出现 `[STORE] icon fallback name=<pkg> icon=<原文> reason=<…>`，且该包**没有**
     `icon decode ok`；不 PANIC、不 `[STORE] FAILED`、不白屏（仍画出卡片并走到 done）。
     ★ 例外且**有据**：`gone` 的判据是"文件删掉之后的结论是回退"（最后一次 fallback 晚于
       最后一次 decode ok）。因为商店在每条 install/remove 之后都会作废图标缓存并重绘一次
       （实测 `[STORE] icon cache evict=all reason=clear-install`），所以"文件还在时解码成功、
       删掉后 open 失败"这两段**都是正确行为**；把它判成"从来不许 decode ok"是判据写错。

  e. **v1 库兼容**（A2.3）
     把一份**手造的 v1 库**（200 B 记录、ver=1）塞进夹具盘，商店照常起：
     `[STORE] db open … ver=1 rec=200`、`icon fallback … reason=old-index`，
     **不**出现 `bad-rec-size`、不崩。

为什么用任务文件而不是敲命令：与 tests/appstore64_test.py / vpm64_test.py 同一条纪律 ——
1 fps 界面下长命令会丢字符。这里整条链路写在 /etc/store/task（`--store-task` 装进去），
键盘只敲一次 `run /bin/store`。

夹具（全部现场造，不入库）
    tools/mk_icon_fixture.py --negatives --build
        -> 3 张真 PNG（红白条纹 / 同心绿环 / 蓝底黄十字，64x64，互不相同）
        -> 8 个包（3 真图标 + 1 系统图标名正向 terminal + 4 失败回退）、repo/*.vpm + repo/Packages
           （Manifest-Icon 已透传）
        宿主 HTTP 源（10.0.2.2:<port>/native）：只有 Packages（4 条**不可安装**的假包），
        作用 = 让"刷新会真的发 HTTP 请求"这件事发生，从而 req.jsonl 的负向判据有意义。

用法（Windows 原生 Python；不要用 MSYS2 的 python）
    py -3 tests/appstore_icon_test.py                 # 真跑（两轮 QEMU，串行）
    py -3 tests/appstore_icon_test.py --build-only    # 只造夹具 + 自检判据代码（不启动 QEMU）
    py -3 tests/appstore_icon_test.py --keep          # 保留夹具盘 / 串口日志 / 截图
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺构建产物 / 缺 QEMU / 夹具构建失败）。
"""
import hashlib
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
BUILD = os.path.join(REPO, "build64")
FONTSRC = os.path.join(REPO, "build")
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh          # free_port / Monitor / wait_desktop / read_log / wait_mark
import idxdb_parse as IDX      # 手造 v1 库（只按 vp_idx.h 的字节布局写）

# ★ 控制台编码硬化（chcp 936 / gbk）：范式同 tests/status_report.py:23-26（只改输出编码）。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:                                              # noqa: BLE001
    pass

BUILD_ONLY = "--build-only" in sys.argv
KEEP = "--keep" in sys.argv
PORT = 8776
TIMEOUT = 900
for i, a in enumerate(sys.argv):
    if a == "--port" and i + 1 < len(sys.argv):
        PORT = int(sys.argv[i + 1])
    if a == "--timeout" and i + 1 < len(sys.argv):
        TIMEOUT = int(sys.argv[i + 1])

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

# 夹具卷扇区数：13000 x 512 = 6,656,000 B。
#   预算：四份子集字库 1,165,352 + wm 44,720 + vpm 148,736 + store 127,976
#         + 8 个 .vpm ~7 KB + Packages ~3.2 KB + lists/索引/首屏 shm 余量。
FIXTURE_SECTORS = 13000

FONT_FILES = [
    ("font_bahnschrift.ttf", "/Fonts/NotoSans-Regular.ttf",            "0644"),
    ("font_simhei.ttf",      "/Fonts-open/NotoSansSC-Regular.ttf",     "0644"),
    ("font_mono.ttf",        "/Fonts-open/SarasaMonoSC-Regular.ttf",   "0644"),
    ("font_fallback.ttf",    "/Fonts-open/unifont-14.0.01.ttf",        "0644"),
]

# 每种**回退**允许的 reason 集合（方案 §A4 的取值词表）。
# ★ v0.14.2：非绝对路径的图标名（sysname 形态）不再回退 —— 名字形态现在真的去解内置图标包
#   （正判据 = judge_round_a 的 s1..s8）；只有"名字不在名字表里"（kind=none）才是回退，
#   且必须带 why=not-in-table（见 d1b）。这里把旧的 sysname/not-abs 两说删掉，不是放宽：
#   那两说对应的是**旧行为**，现在这个形态有更强的判据（宿主侧 sha256 逐字对）。
NEG_REASONS = {
    "badpng":  ("decode", "open"),
    "dotdot":  ("dotdot",),
    "gone":    ("open",),
    "none":    ("name-missing",),
}
V1_REASONS = ("old-index",)

FORBIDDEN = ["PANIC", "TRIPLE FAULT", "[STORE] FAILED"]

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-58s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-58s %s" % (name, detail))
    return bool(cond)


def q(p):
    return p.replace("\\", "/")


def find_qemu():
    explicit = os.environ.get("QEMU")
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for c in QEMU_CANDIDATES:
        if os.path.sep in c or "/" in c:
            if os.path.exists(c):
                return c
        else:
            f = shutil.which(c)
            if f:
                return f
    return None


QEMU = find_qemu() or "qemu-system-x86_64"


# ---------------------------------------------------------------- 日志小工具
def tok(line, key):
    """行里是否有 `key` 这个完整字段（键值对语义：前后是空白或行首/行尾）。"""
    return re.search(r"(?:^|\s)%s(?:\s|$)" % re.escape(key), line) is not None


def num_field(line, key, default=-1):
    m = re.search(r"(?:^|\s)%s(-?\d+)(?:\s|$)" % re.escape(key), line)
    return int(m.group(1)) if m else default


def field(line, key):
    """取 `key=value` 的 value（value 不含空白）；没有返回 ""。"""
    m = re.search(r"(?:^|\s)%s([^\s]*)" % re.escape(key), line)
    return m.group(1) if m else ""


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1] if hits else "（未出现）"


def load_mod(name, fname, path=None):
    spec = importlib.util.spec_from_file_location(name, path or os.path.join(TOOLS, fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


PROBE = None


def probe():
    """tests/screen64_probe.py 的 PPM 解析（仓库里**既有**的像素探针，不另造一套）。"""
    global PROBE
    if PROBE is None:
        PROBE = load_mod("screen64_probe", None, os.path.join(HERE, "screen64_probe.py"))
    return PROBE


# ---------------------------------------------------------------- 商店几何（取自 st.h）
GEOM_DEF = {"ST_W": 900, "ST_H": 560, "ST_TOP_H": 52, "ST_SIDE_W": 176,
            "ST_CARD_W": 200, "ST_CARD_H": 112, "ST_GAP": 12, "ST_PAD": 12,
            "ST_CARD_ICON": 40}


def store_geometry():
    """从 user/store/st.h 现读网格常量（**只读**，不改实现）。

    为什么不写死：卡片位置判据必须跟实现的常量走；写死一份就等于把"改了常量忘了改测试"
    的坑埋进去。读不到就退回方案 §B8 的契约值，并把这件事打印出来。
    """
    geom = dict(GEOM_DEF)
    path = os.path.join(REPO, "user", "store", "st.h")
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        print("[geom] 读不到 %s，用方案契约值" % path)
        return geom
    for k in geom:
        m = re.search(r"^#define\s+%s\s+(\d+)" % k, text, re.M)
        if m:
            geom[k] = int(m.group(1))
    print("[geom] 取自 user/store/st.h：%s"
          % ", ".join("%s=%d" % (k, geom[k]) for k in sorted(geom)))
    return geom


def card_icon_xy(geom, idx, cols, scroll_y=0):
    """第 idx 张卡片的**图标区左上角**（surface 坐标）。

    st.h 的公式：x(i) = ST_LIST_X + ST_PAD + (i%cols)*(CARD_W+GAP)
                 y(i) = ST_LIST_Y + ST_PAD + (i/cols)*row_h - scroll_y
    图标块在卡片内偏移 (ST_PAD, ST_PAD)（st_ui.c:302 的 `x+12, y+12`）。
    """
    row_h = geom["ST_CARD_H"] + geom["ST_GAP"]
    lx = geom["ST_SIDE_W"]          # ST_LIST_X == ST_SIDE_W
    ly = geom["ST_TOP_H"]           # ST_LIST_Y == ST_TOP_H
    cx = lx + geom["ST_PAD"] + (idx % cols) * (geom["ST_CARD_W"] + geom["ST_GAP"])
    cy = ly + geom["ST_PAD"] + (idx // cols) * row_h - scroll_y
    return cx + geom["ST_PAD"], cy + geom["ST_PAD"]


# ---------------------------------------------------------------- 像素（PPM）
def crop(px, w, h, x0, y0, cw, ch):
    """PPM 里抠一块 -> [(r,g,b)]（越界返回 None）。"""
    if x0 < 0 or y0 < 0 or x0 + cw > w or y0 + ch > h:
        return None
    out = []
    for y in range(y0, y0 + ch):
        base = (y * w + x0) * 3
        for x in range(cw):
            o = base + x * 3
            out.append((px[o], px[o + 1], px[o + 2]))
    return out


def distinct_colors(pxs):
    return len(set(pxs))


def coverage(pxs, palette, tol=10):
    """像素里落在**该图标调色板**里的比例（任一调色板颜色在 tol 内即算命中）。

    三张图的调色板两两不相交（红白 / 两档绿 / 蓝黄），所以覆盖率同时回答
    "这块是不是**这张**图" —— 只判"不是纯色"是弱判据（杂色也能过）。
    """
    if not pxs:
        return 0.0
    n = 0
    for c in pxs:
        for p in palette:
            if (abs(c[0] - p[0]) <= tol and abs(c[1] - p[1]) <= tol
                    and abs(c[2] - p[2]) <= tol):
                n += 1
                break
    return n / float(len(pxs))


def crop_sha1(pxs):
    b = bytearray()
    for c in pxs:
        b += bytes(c)
    return hashlib.sha1(bytes(b)).hexdigest()


def mean_abs_diff(a, b):
    if not a or not b or len(a) != len(b):
        return -1.0
    s = 0
    for i in range(len(a)):
        s += abs(a[i][0] - b[i][0]) + abs(a[i][1] - b[i][1]) + abs(a[i][2] - b[i][2])
    return s / float(len(a) * 3)


def best_window(px, w, h, x0, y0, span, size, palette, step=4):
    """在卡片图标区的邻域里找"调色板覆盖率最高"的 size×size 窗口。

    为什么不写死偏移：图标块的**位置**是实现的几何细节（st.h 的 ST_PAD/ST_CARD_ICON），
    判据关心的是"这张卡片的图标区里有没有这张图"。邻域搜索到 ±span 就够，
    同时把找出来的偏移打进报告（偏移本身就是一条信息）。
    """
    best = {"cov": -1.0, "dx": 0, "dy": 0, "pxs": None}
    for dy in range(0, span + 1, step):
        for dx in range(0, span + 1, step):
            pxs = crop(px, w, h, x0 + dx, y0 + dy, size, size)
            if pxs is None:
                continue
            cov = coverage(pxs, palette)
            if cov > best["cov"]:
                best = {"cov": cov, "dx": dx, "dy": dy, "pxs": pxs}
    return best

# ---------------------------------------------------------------- 内置图标包（宿主侧独立解析）
# ★ 判据必须与被测实现**解耦**：下面这段只用标准库（struct/zlib），按格式文档自己解析
#   build/iconpack.bin（tools/make_iconpack.py 写出的同一份字节；build64.sh 用它 dd 进系统镜像，
#   卷内同一份 = /etc/iconpack.bin），**不 import** user/ 下任何代码、也不复用商店的解码逻辑。
#   格式（小端）：0 magic[8]="VIMTUI01" | 8 ver(u32=1) | 12 entries(u32) | 16 total_bytes(u32) |
#   20 reserved | 24 起 entries×32 B：kind@0 size@4 off@8 len@12 crc32@16 flags@20 w@24 h@28
#   （off 相对包起点；blob 是 PNG 字节）。
PACK_HOST = os.path.join(FONTSRC, "iconpack.bin")     # build/iconpack.bin
PACK_VFS = "/etc/iconpack.bin"
PACK_BYTES = 38401                                     # 实测整包字节数
PACK_ENTRIES = 96                                      # 实测条目数
SYSNAME_PKG = "icon-z-sysnm"                           # 夹具里 manifest.icon = "terminal" 的那个包
SYSNAME_NAME = "terminal"                              # 名字表：terminal -> kind 66（user/lib/iconpack64.h:87）
SYSNAME_KIND = 66
SYSNAME_SIZE = 48                                      # 卡片要 40 -> 选档规则取"不小于 40 的最小档" = 48
SYSNAME_PATH = "pack:apps/terminal@48.png"             # 串口 decode ok 的 path=（st_img.c 里拼的缓存 key）
# 卡片底色 CO_CARD（st.h 的调色板）；终端图标品牌色由 read_app_color() 现读 iconpack64.h。
CO_CARD = (0x1E, 0x22, 0x2B)
TERMINAL_TINT = (0x9C, 0xE3, 0x8A)
SYSNAME_EXPECT = {}

def read_app_color(kind=SYSNAME_KIND):
    """从 user/lib/iconpack64.h 现读应用图标品牌色（只读，不改实现）；读不到用契约值。"""
    path = os.path.join(REPO, "user", "lib", "iconpack64.h")
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        return TERMINAL_TINT, "契约值（读不到 iconpack64.h）"
    m = re.search(r"case\s+ICONPK_A_TERMINAL\s*:\s*return\s+0x([0-9A-Fa-f]{6})u?\s*;", text)
    if not m:
        return TERMINAL_TINT, "契约值（iconpack64.h 里没找到 ICONPK_A_TERMINAL）"
    v = int(m.group(1), 16)
    return ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF), "iconpack64.h"

def parse_iconpack(path):
    """纯标准库解析图标包 -> dict（path/bytes/ver/entries/total/data/recs）。"""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 24 or data[:8] != b"VIMTUI01":
        raise ValueError("magic 不是 VIMTUI01（%r，len=%d）" % (data[:8], len(data)))
    ver, entries, total, _res = struct.unpack_from("<IIII", data, 8)
    recs = []
    for i in range(entries):
        kind, size, off, ln, crc, flags, w, h = struct.unpack_from("<8I", data, 24 + 32 * i)
        recs.append({"kind": kind, "size": size, "off": off, "len": ln, "crc": crc,
                     "flags": flags, "w": w, "h": h})
    return {"path": path, "bytes": len(data), "ver": ver, "entries": entries,
            "total": total, "data": data, "recs": recs}

def decode_png_rgba(blob):
    """最小 PNG 解码（8 bit、非交错、color type 2/6、filter 0..4）-> (w, h, [[(r,g,b,a)]])。

    为什么要自己写：内置图标包里的 PNG 是 tools/svg2png.py 用 PIL 写的 RGBA（color type 6，
    逐行自适应 filter 0..4），而 tools/mk_icon_fixture.py 的 _decode_png 只认 color type 2 +
    filter 0 —— 直接拿来用会把包里的图解错（或直接抛异常）。这里仍然只用标准库。
    """
    if blob[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("不是 PNG（%r）" % blob[:8])
    i = 8
    w = h = bd = ct = inter = None
    idat = b""
    while i + 8 <= len(blob):
        n = struct.unpack_from(">I", blob, i)[0]
        typ = blob[i + 4:i + 8]
        data = blob[i + 8:i + 8 + n]
        if typ == b"IHDR":
            w, h, bd, ct, _comp, _filt, inter = struct.unpack(">IIBBBBB", data)
            if bd != 8 or inter != 0 or ct not in (2, 6):
                raise ValueError("只认 8 bit / 非交错 / color type 2|6（bd=%s ct=%s inter=%s）"
                                 % (bd, ct, inter))
        elif typ == b"IDAT":
            idat += data
        elif typ == b"IEND":
            break
        i += 12 + n
    if not w or not h or ct is None:
        raise ValueError("缺 IHDR/IDAT")
    raw = zlib.decompress(idat)
    bpp = 4 if ct == 6 else 3
    stride = w * bpp
    rows = []
    prev = bytearray(stride)
    pos = 0
    for _y in range(h):
        ft = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if len(line) != stride:
            raise ValueError("IDAT 短了（行 %d）" % _y)
        if ft == 1:                                    # Sub
            for k in range(bpp, stride):
                line[k] = (line[k] + line[k - bpp]) & 0xFF
        elif ft == 2:                                  # Up
            for k in range(stride):
                line[k] = (line[k] + prev[k]) & 0xFF
        elif ft == 3:                                  # Average
            for k in range(stride):
                a = line[k - bpp] if k >= bpp else 0
                line[k] = (line[k] + ((a + prev[k]) >> 1)) & 0xFF
        elif ft == 4:                                  # Paeth
            for k in range(stride):
                a = line[k - bpp] if k >= bpp else 0
                b = prev[k]
                c = prev[k - bpp] if k >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[k] = (line[k] + pr) & 0xFF
        elif ft != 0:
            raise ValueError("未知 filter type %d（行 %d）" % (ft, _y))
        rows.append([(line[x * bpp], line[x * bpp + 1], line[x * bpp + 2],
                      line[x * bpp + 3] if bpp == 4 else 255) for x in range(w)])
        prev = line
    return w, h, rows

def sysname_expected(entry_size=SYSNAME_SIZE, card=40):
    """宿主侧算出"卡片上那张 terminal 图标应该长什么样"（**不调**被测代码）。

    模型逐条对实现里的公式（便于复核；行号会随实现变动，语义不变）：
      ① 包里 kind=66 且 size=48 的 blob = PNG（白形 + alpha 掩膜，flags bit0=0）；
      ② 解码 -> RGBA；上色：RGB 全换成品牌色、alpha 保留（st_img.c 的 tint 段）；
      ③ 最近邻缩到 40×40：sx = x*48/40、sy = y*48/40（st_draw.c 的 st_scale_nn_rgba，整数除法）；
      ④ source-over 混卡片底色：(s*a + d*(255-a) + 127)/255（st_draw.c 的 st_blit_fit）。
    返回 dict：palette = "墨迹"（a>=32）颜色按 16 级量化后的去重代表值（给 coverage 用；
    tol=10 吸收 ≤8 的量化误差）；ink = 墨迹像素占比。
    为什么不做整图逐像素比：贴图偏移 ±1 px 就会全红 —— 那是几何噪声，不是缺陷；而
    "墨迹覆盖率 + 与三张真图两两不同"已经能把"画的是包里的掩膜图标"和"色块/空白/别的图"分开。
    """
    if SYSNAME_EXPECT:
        return SYSNAME_EXPECT
    pack = parse_iconpack(PACK_HOST)
    hits = [r for r in pack["recs"] if r["kind"] == SYSNAME_KIND and r["size"] == entry_size]
    if len(hits) != 1:
        raise ValueError("包里 kind=%d size=%d 的条目有 %d 条（应为 1）"
                         % (SYSNAME_KIND, entry_size, len(hits)))
    ent = hits[0]
    blob = pack["data"][ent["off"]:ent["off"] + ent["len"]]
    pw, ph, rows = decode_png_rgba(blob)
    tint, tint_src = read_app_color(SYSNAME_KIND)
    tinted = not (ent["flags"] & 1)          # flags bit0=1 = 颜色已烘焙，不再上色
    # ★ 调色板按 16 级量化（每通道取高 4 位、代表值再 +8）：coverage 的 tol=10 能把
    #   "量化代表值 vs 屏幕真值"的 ≤8 偏差吃掉，而颜色数从几百降到十几个 ——
    #   best_window 是 O(窗口 × 像素 × 调色板)，不量化会让这一条慢到几十秒（纯 Python）。
    cnt = {}
    ink = 0
    for y in range(card):
        sy = y * ph // card
        for x in range(card):
            sx = x * pw // card
            r, g, b, a = rows[sy][sx]
            if tinted:
                r, g, b = tint
            if a <= 0:
                continue                        # 全透明：屏幕上是卡片底色，不算墨迹
            if a >= 255:
                col = (r, g, b)
            else:
                col = ((r * a + CO_CARD[0] * (255 - a) + 127) // 255,
                       (g * a + CO_CARD[1] * (255 - a) + 127) // 255,
                       (b * a + CO_CARD[2] * (255 - a) + 127) // 255)
            if a >= 32:
                ink += 1
                key = (col[0] >> 4, col[1] >> 4, col[2] >> 4)
                cnt[key] = cnt.get(key, 0) + 1
    palette = [((k[0] << 4) + 8, (k[1] << 4) + 8, (k[2] << 4) + 8)
               for k, _v in sorted(cnt.items(), key=lambda kv: -kv[1])]
    SYSNAME_EXPECT.update({
        "w": pw, "h": ph, "bytes": len(blob),
        "sha256": hashlib.sha256(blob).hexdigest(),
        "crc": zlib.crc32(blob) & 0xFFFFFFFF,
        "entry": ent, "tint": tint, "tint_src": tint_src,
        "palette": palette, "ink": ink / float(card * card),
    })
    return SYSNAME_EXPECT


# ---------------------------------------------------------------- QEMU / 夹具
def start_vm(disk, serial, mon_port, tag="Vimtu64-icon"):
    args = [QEMU, "-name", tag,
            "-drive", "format=raw,file=%s" % q(disk),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none",
            "-serial", "file:%s" % q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % mon_port,
            "-no-reboot",
            "-netdev", "user,id=n0", "-device", "e1000,netdev=n0"]
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    return p, qh.Monitor(mon_port)


def print_procs():
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-Command",
                            "Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | "
                            "Select-Object Id,ProcessName | Format-Table -AutoSize | Out-String"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "replace").strip()
        print("[qemu] Get-Process：%s"
              % (out if out else "（无 qemu-system-x86_64 进程 = 已清理）"))
    except Exception as e:                                     # noqa: BLE001
        print("[qemu] Get-Process 失败（忽略）：%s" % e)


def stop_vm(proc, mon):
    try:
        if mon:
            mon.send("quit", wait=1.2)
    except Exception:                                          # noqa: BLE001
        pass
    if proc:
        try:
            proc.wait(timeout=12)
        except Exception:                                      # noqa: BLE001
            try:
                proc.kill()
            except Exception:                                  # noqa: BLE001
                pass
    print_procs()


def screendump(mon, path, timeout=10.0):
    """QEMU monitor screendump -> P6 PPM（等文件落盘稳定）。"""
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % q(path), wait=0.2)
    t0 = time.time()
    while time.time() - t0 < timeout:
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            n = os.path.getsize(path)
            time.sleep(0.2)
            if os.path.getsize(path) == n:
                return True
        time.sleep(0.1)
    return False


def font_host(name):
    for d in (FONTSRC, BUILD):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return None


def write_sources_list(path):
    """两条源：本地 file:// 真仓库（8 个可安装包）+ 一条 HTTP（4 条假包，只为让刷新真的走 HTTP）。

    字段语义见 user/vpm/vp_src.c（type/name/url/enabled，name 唯一，url 只认 file:/// 与 http://）。
    ★ name=local 是**故意**的：/var/lib/vpm/lists/<name>.Packages 就是按源名落盘的，
      夹具要预置一份 `local.Packages`，让"商店一上来就能 install"（不依赖先 update）。
    """
    lines = [
        "# 验收夹具（tests/appstore_icon_test.py 生成）：本地真仓库 + 一条 HTTP 假源",
        "type=native  name=local             url=file:///opt/vpm/repo              enabled=1",
        "type=linux   name=gallery-icon      url=http://10.0.2.2:%d/native enabled=1" % PORT,
    ]
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return path


def write_http_packages(serve_root, n=4):
    """HTTP 源上的 Packages：n 条**不可安装**的假包（只有 stanza，没有 .vpm 文件）。

    作用：① 让 `vpm update` 真的发 HTTP 请求，req.jsonl 的负向判据才有意义；
          ② 把索引撑到 4 行，`scroll 1` 才能真的滚（否则 max_top=0，帧数不会变）。
    """
    d = os.path.join(serve_root, "native")
    os.makedirs(d, exist_ok=True)
    stanzas = []
    names = []
    for i in range(n):
        name = "zz-gallery-%c" % (ord("a") + i)
        names.append(name)
        stanzas.append("\n".join([
            "Package: %s" % name,
            "Version: 9.0.%d" % i,
            "Architecture: vimtu64",
            "Type: linux",
            "Section: misc",
            "Summary: HTTP 假源（只为让刷新真的发请求，不可安装）",
            "Description: 图标验收夹具：这条 stanza 没有对应 .vpm，装不了，也不该被装。",
            "Filename: %s_9.0.%d_vimtu64.vpm" % (name, i),
            "Size: 1",
            "SHA256: " + "0" * 64,
        ]))
    path = os.path.join(d, "Packages")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n\n".join(stanzas) + "\n\n")
    return path, names


def build_fixture(img, repo, sources, store_task, extra_srcs=()):
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--repo", repo,
           "--writable-roots",
           "--store", os.path.join(BUILD, "store", "store.elf"),
           "--sources", sources,
           "--store-task", store_task,
           "--src", "%s:/lib/wm.elf:0755" % os.path.join(BUILD, "wm.elf")]
    missing = []
    for fn, vol, mode in FONT_FILES:
        host = font_host(fn)
        if not host:
            missing.append(fn)
            continue
        cmd += ["--src", "%s:%s:%s" % (host, vol, mode)]
    if missing:
        sys.stderr.write("缺字库（build/ 与 build64/ 都没有）：%s\n" % ", ".join(missing))
        return False
    for spec in extra_srcs:
        cmd += ["--src", spec]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 任务文件
def store_task_a(neg, good):
    """轮 A 的任务文件（一次跑完整个证据链）。★ 顺序是关键，理由逐条写在这里。

    1) 先 `install icon-z-gone` 再 `remove` 它 —— 这是任务书要的"安装后手动删"：
       文件真的落过盘（`[VPM] install file path=…/icon.png`），随后被 vpm remove 删掉，
       商店解码时那次 `open` 必然失败 -> reason=open。
    2) 这些 install/remove 全部发生在**第一次 refresh 之前**：索引还不存在时，
       商店没有卡片可画、不会尝试解码，所以"文件还在的那一瞬间"不会被记成 decode ok。
       （install 走 /var/lib/vpm/lists/local.Packages —— 夹具预置了它，不依赖先 update。）
    3) 所有包装齐后**唯一一次** `refresh`（= vpm update，写 v2 索引）：首帧就拿到全部证据。
    4) 之后用 search/clear 与 scroll 制造**多帧**，验"解码次数不随帧数增长 + cache hit"。
    """
    lines = ["# 轮 A（tests/appstore_icon_test.py 生成）：图标链路证据链",
             "# 顺序：先装后删 -> 装齐 -> refresh -> 多帧滚动",
             "wait 1500",
             "# (1) 先装 icon-z-gone，让它真的落盘，再 remove 把图标文件删掉"]
    lines += ["install %s" % neg["gone"], "wait 7000", "remove %s" % neg["gone"], "wait 5000"]
    # ★ 8 个包：3 张真图标 + 1 个系统图标名（terminal，v0.14.2 起会真的解包）+ 4 个回退
    #   （badpng / dotdot / gone / none）。gone 上一段已经装过又删了，这里不再装。
    for name in good + [neg["badpng"], neg["dotdot"], neg["sysname"], neg["none"]]:
        lines += ["install %s" % name, "wait 6000"]
    lines += ["# (3) 唯一一次 refresh：建 v2 索引 + 首帧（decode ok / fallback 都在这一帧之后）",
              "refresh",
              "# cats 是给宿主截图用的**同步标记**：它出现在 refresh 之后（图标已经画过一轮），",
              "# 后面 30 s 的 wait 就是截图窗口期。之后才做 search/scroll 的多帧证据。",
              "cats", "wait 30000",
              "# (4) 多帧：search/clear 重排列表，scroll 上下滚 —— 每次都会重绘卡片（缓存命中）",
              "search icon", "wait 1500", "clear", "wait 1500",
              "scroll 1", "wait 1500", "scroll -1", "wait 1500",
              "scroll 1", "wait 900", "scroll -1", "wait 900",
              "cats", "wait 1500",
              "done"]
    return "\n".join(lines) + "\n"


def store_task_b():
    """轮 B 的任务文件：只等页面画出来（v1 库 -> old-index 回退），然后收尾。

    ★ 绝不能写 `refresh`：那会把预置的 v1 库重建成 v2，判据就没了。
    """
    return "\n".join([
        "# 轮 B（tests/appstore_icon_test.py 生成）：v1 库兼容",
        "# 只有 wait —— 绝不 refresh（否则 v1 库被重建，判据消失）",
        "wait 12000",
        "cats",
        "wait 6000",
        "done",
    ]) + "\n"


# ---------------------------------------------------------------- 串口解析
def decode_ok_lines(lines):
    """`[STORE] icon decode ok name=<pkg> path=<path> w=<w> h=<h> bytes=<n> sha256=<16hex>`"""
    out = []
    for i, l in enumerate(lines):
        if "[STORE] icon decode ok" in l:
            out.append({"i": i, "line": l, "name": field(l, "name="),
                        "path": field(l, "path="), "w": num_field(l, "w="),
                        "h": num_field(l, "h="), "bytes": num_field(l, "bytes="),
                        "sha256": field(l, "sha256=")})
    return out


def fallback_lines(lines):
    """`[STORE] icon fallback name=<pkg> icon=<原文> reason=<…>`"""
    out = []
    for i, l in enumerate(lines):
        if "[STORE] icon fallback" in l:
            out.append({"i": i, "line": l, "name": field(l, "name="),
                        "icon": field(l, "icon="), "reason": field(l, "reason=")})
    return out


def count_series(lines):
    """`[STORE] icon decode count=<n> frame=<n>` -> [(frame, count)]（按出现顺序）。"""
    out = []
    for l in lines:
        if "[STORE] icon decode count=" in l:
            out.append((num_field(l, "frame="), num_field(l, "count=")))
    return out


def frame_no(line):
    """`[STORE] frame f=<n> …` 的帧号（真实打点见 user/store/st_ui.c:577）。

    兼容两种写法：`f=`（当前实现）与 `n=`（早期草稿），都没有返回 -1。
    """
    v = num_field(line, "f=")
    return v if v >= 0 else num_field(line, "n=")


def frame_count(lines):
    """`[STORE] frame …` 的条数与最大帧号（每帧一条，是"真的渲染了多帧"的见证）。"""
    n = 0
    mx = -1
    for l in lines:
        if "[STORE] frame " in l:
            n += 1
            f = frame_no(l)
            if f > mx:
                mx = f
    return n, mx


# ---------------------------------------------------------------- 判据（纯函数，可 --build-only 自检）
def judge_cache(n_samples, counts, frames_after_last_change):
    """"解码次数不随帧数增长"的可判定形式（不依赖实现是"每帧打一条"还是"只在变化时打"）。

    返回 (ok, 说明)。两条路任一成立即算过，两条都建立在**不增长**这个事实上：
      A. 连续 >=3 个样本 count 相同（`[STORE] icon decode count=` 是每帧打的那种实现）；
      B. 最后一次 count 变化之后，还至少画了 3 帧（`[STORE] frame`）而 count 没再涨
         （只在变化时打点的实现）。
    """
    if n_samples < 2:
        return False, "样本不足（%d 条）" % n_samples
    run = 1
    best_run = 1
    for i in range(1, len(counts)):
        if counts[i] == counts[i - 1]:
            run += 1
            best_run = max(best_run, run)
        else:
            run = 1
    if best_run >= 3:
        return True, "连续 %d 个样本 count 不变" % best_run
    if frames_after_last_change >= 3:
        return True, "最后一次变化后又画了 %d 帧、count 未再涨" % frames_after_last_change
    return False, "连续相同样本 %d、变化后帧数 %d（都不够）" % (best_run, frames_after_last_change)


def judge_pkg_req_paths(paths):
    """负向判据：被测方请求**只能**是 `/<src>/Packages`。返回违反项 list。"""
    bad = []
    for p in paths:
        low = p.lower()
        if not p.endswith("/Packages") or ".vpm" in low or ".png" in low or "/repo/" in low:
            bad.append(p)
    return bad


# ---------------------------------------------------------------- 轮 A
def run_round_a(work, fx, geom):
    """轮 A：图标链路（真图标 / 缓存 / 刷新零包体 / 四种回退）。"""
    print("\n===== 轮 A：真图标 / 缓存 / 刷新零包体 GET / 四种失败回退 =====")
    img = os.path.join(work, "iconfixA.img")
    serial = os.path.join(work, "serialA.log")
    reqlog = os.path.join(work, "req.jsonl")
    serve_root = os.path.join(work, "http")
    task = os.path.join(work, "store_task_A.txt")
    with open(task, "w", encoding="utf-8", newline="\n") as f:
        f.write(store_task_a(fx["neg_by_kind"], fx["good_names"]))
    sources = write_sources_list(os.path.join(work, "sources.list"))
    fake_names = write_http_packages(serve_root, n=4)[1]

    # 预置 lists/local.Packages：让商店**在第一次 update 之前**就能 install（任务文件第 (1) 步）
    lists_local = os.path.join(work, "lists_local.Packages")
    shutil.copy2(os.path.join(fx["repo"], "Packages"), lists_local)

    if not build_fixture(img, fx["repo"], sources, task,
                         extra_srcs=["%s:/var/lib/vpm/lists/local.Packages:0644" % lists_local]):
        check("A0 夹具盘构建", False, "vpm_pack_win 失败")
        return

    exp_total = len(fx["good_names"]) + len(fx["neg_by_kind"]) + len(fake_names)
    print("[A0] 夹具就绪：真仓库 %d 包 + HTTP 假源 %d 条 = 索引 %d 条（%d 列 x %d 行卡片）"
          % (len(fx["good_names"]) + len(fx["neg_by_kind"]), len(fake_names), exp_total,
             3, (exp_total + 2) // 3))
    check("A0 夹具盘已生成", os.path.isfile(img) and os.path.getsize(img) > 0,
          "%d B" % (os.path.getsize(img) if os.path.isfile(img) else -1))

    srv = subprocess.Popen([PY, os.path.join(TOOLS, "vpm_serve.py"),
                            "--root", serve_root, "--port", str(PORT), "--log", reqlog],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    proc = mon = None
    shots = []
    try:
        time.sleep(1.0)
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port, "Vimtu64-iconA")
        print("[A1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("A1 启动并进入桌面", ok, "登录界面/桌面"):
            return
        print("[A2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/store（唯一一条手敲命令）")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/store":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        # ---- 等"界面settled"再截图（为什么不是等到第一个 decode ok 就拍）----
        #   实测（第一版）：任务文件里每一条 install/remove 都会让商店 `evict=all
        #   reason=clear-install|clear-remove` 并重绘一次，于是在"刚出现 3 个 decode ok"的
        #   那一瞬间抓帧，抓到的是**中间态**（有一张卡片的图标还没进缓存）—— 那是抓帧时机错，
        #   不是实现错。所以改成等任务文件里最后那条 `cats`（它之后的 `wait 12000` 就是给
        #   截图用的窗口期）再连拍 3 张。cats 没出现就退回"等 3 个 decode ok"（保守兜底）。
        good = fx["good_names"]
        t0 = time.time()
        settled = False
        while time.time() - t0 < 600:
            data = qh.read_log(serial)
            if "[STORE] cats " in data:
                settled = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.5)
        if not settled:
            while time.time() - t0 < 600:
                data = qh.read_log(serial)
                got = {d["name"] for d in decode_ok_lines(data.splitlines())
                       if d["name"] in good}
                if len(got) == len(good):
                    break
                if proc.poll() is not None:
                    break
                time.sleep(0.5)
        print("[A3] 界面 settled=%s（等到第一条 [STORE] cats），开始连拍 5 帧" % settled)
        for k in range(5):
            path = os.path.join(work, "shotA_%d.ppm" % k)
            if screendump(mon, path):
                shots.append(path)
            time.sleep(1.2)
        check("A3 抓到 screendump（像素证据）", bool(shots),
              "%d 张：%s（settled=%s）"
              % (len(shots), [os.path.basename(s) for s in shots], settled))
        ok_done = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] done", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()
        check("A4 任务跑完（[STORE] done）", ok_done, pick(lines, "[STORE] done"))
        check("A4b [STORE] ver=1 pid=（商店起来了）", "[STORE] ver=1 pid=" in data,
              pick(lines, "[STORE] ver=1"))
        grids = [l for l in lines if "[STORE] grid " in l]
        check("A4c [STORE] grid … total=%d（索引条数与夹具一致）" % exp_total,
              any(num_field(l, "total=") == exp_total for l in grids),
              grids[-1] if grids else "（未出现 grid 行）")

        judge_round_a(lines, fx, geom, shots, reqlog)
    finally:
        stop_vm(proc, mon)
        try:
            srv.terminate()
            srv.wait(timeout=5)
        except Exception:                                      # noqa: BLE001
            try:
                srv.kill()
            except Exception:                                  # noqa: BLE001
                pass


def judge_round_a(lines, fx, geom, shots, reqlog):
    good = fx["good_names"]
    dec = decode_ok_lines(lines)
    fb = fallback_lines(lines)

    # ---------------- a. 三张不同真图标 ----------------
    print("\n---- a. 三张不同真图标（串口 + 像素）----")
    check("a1 [STORE] img arena bytes=524288 ok=1（A1 的 512 KiB 小区 arena）",
          any("[STORE] img arena" in l and tok(l, "bytes=524288") and tok(l, "ok=1")
              for l in lines),
          pick(lines, "[STORE] img arena"))
    ok_good = [d for d in dec if d["name"] in good]
    check("a2 三个好包各有一条 icon decode ok（3/3）",
          len({d["name"] for d in ok_good}) == 3,
          "命中：%s；全部 decode ok 行 %d 条"
          % (sorted({d["name"] for d in ok_good}), len(dec)))
    check("a3 decode ok 的 w=h=64（真 PNG 的尺寸，不是占位图）",
          bool(ok_good) and all(d["w"] == 64 and d["h"] == 64 for d in ok_good),
          str([(d["name"], d["w"], d["h"]) for d in ok_good][:3]))
    paths = [d["path"] for d in ok_good]
    check("a4 三个 path 互不相同且等于 /usr/share/<name>/icon.png",
          len(set(paths)) == 3 and all(p == "/usr/share/%s/icon.png" % d["name"]
                                       for p, d in zip(paths, ok_good)),
          str(sorted(set(paths))))
    shas = [d["sha256"] for d in ok_good]
    check("a5 三个 sha256 互不相同（16hex）",
          len(set(shas)) == 3 and all(len(s) == 16 for s in shas),
          str(sorted(set(shas))))
    want = {p["name"]: p["sha256"][:16] for p in fx["good"]}
    # 注意：同一张图可能被解码多次（实现每次 install/remove 会 clear 整个图标缓存），
    # 所以这里判"**每条** decode ok 的 sha256 都对得上夹具 PNG"，而不是"恰好 3 条"。
    check("a6 每个 decode ok 的 sha256 前 16 位 == 夹具 PNG 的 sha256 前 16 位（解的是我们造的字节）",
          bool(ok_good) and all(want.get(d["name"]) == d["sha256"] for d in ok_good),
          "%d 条 decode ok；%s" % (len(ok_good),
                                   str({d["name"]: (d["sha256"], want.get(d["name"]))
                                        for d in ok_good})))

    # ---------------- ★ 系统图标名（v0.14.2：真的去解内置图标包）----------------
    # 历史：manifest.icon 不以 '/' 开头（例如 "terminal"）以前只打 reason=sysname 就回退；
    # 现在按"名字 -> kind -> 包内 (kind,size) 条目 -> PNG 字节 -> 解码 -> 上色 -> 40x40"出真图。
    # 判据分两半，且**互不依赖**：
    #   ① 串口侧（s1..s3）：包打开打点 + decode ok 行的 path/w/h/kind + 不再有该包的回退行；
    #   ② 宿主侧（s4..s6）：用纯标准库（struct/zlib）**自己**解析 build/iconpack.bin，取
    #      kind=66/size=48 的 blob，它的 sha256 前 16 位必须与串口行**逐字**相同 —— 这是
    #      "解的就是包里那段字节"的硬证据（同名文件 / 色块 / 别的档位都过不了这一条）。
    # 像素判据（s7/s8）在下面的截图段里，用的是宿主侧自己算出来的期望调色板。
    print("\n---- ★ 系统图标名：内置图标包解码（v0.14.2）----")
    packs = [l for l in lines if "[STORE] iconpack open path=" in l]
    check("s1 [STORE] iconpack open path=%s bytes=%d entries=%d ok=1 恰好 1 次"
          % (PACK_VFS, PACK_BYTES, PACK_ENTRIES),
          len(packs) == 1
          and field(packs[0], "path=") == PACK_VFS
          and num_field(packs[0], "bytes=") == PACK_BYTES
          and num_field(packs[0], "entries=") == PACK_ENTRIES
          and tok(packs[0], "ok=1"),
          packs[0].strip() if packs else pick(lines, "[STORE] iconpack"))
    sys_dec = [d for d in dec if d["name"] == SYSNAME_PKG]
    check("s2 %s：系统图标名 `%s` 解出了真图（path=%s w=h=%d kind=sysname）"
          % (SYSNAME_PKG, SYSNAME_NAME, SYSNAME_PATH, SYSNAME_SIZE),
          bool(sys_dec) and all(d["path"] == SYSNAME_PATH and d["w"] == SYSNAME_SIZE
                                and d["h"] == SYSNAME_SIZE and d["bytes"] > 0
                                and tok(d["line"], "kind=sysname") for d in sys_dec),
          ("%d 条：%s" % (len(sys_dec), sys_dec[-1]["line"].strip()[:160])) if sys_dec
          else "（没有该包的 decode ok 行）")
    sys_fb = [f for f in fb if f["name"] == SYSNAME_PKG]
    check("s3 %s：**不再**回退（旧期望 sysname/not-abs 作废：名字形态现在真的解码）" % SYSNAME_PKG,
          not sys_fb, str([f["line"].strip()[:140] for f in sys_fb][:2]))
    host = None
    try:
        host = parse_iconpack(PACK_HOST)
    except (OSError, ValueError, struct.error, zlib.error) as e:
        print("    [图标包] 宿主侧解析失败：%s" % e)
    hits = ([r for r in host["recs"]
             if r["kind"] == SYSNAME_KIND and r["size"] == SYSNAME_SIZE] if host else [])
    check("s4 宿主侧独立解析 %s：ver=1 entries=%d bytes=%d（与串口行一致），kind=%d/size=%d 条目唯一"
          % (q(PACK_HOST), PACK_ENTRIES, PACK_BYTES, SYSNAME_KIND, SYSNAME_SIZE),
          host is not None and host["ver"] == 1 and host["entries"] == PACK_ENTRIES
          and host["bytes"] == PACK_BYTES and host["total"] == host["bytes"] and len(hits) == 1,
          "ver=%s entries=%s bytes=%s total=%s；kind/size 命中 %d 条"
          % (host["ver"] if host else "-", host["entries"] if host else "-",
             host["bytes"] if host else "-", host["total"] if host else "-", len(hits)))
    host_entry = hits[0] if (host is not None and len(hits) == 1) else None
    host_sha = ""
    if host_entry is not None:
        blob = host["data"][host_entry["off"]:host_entry["off"] + host_entry["len"]]
        host_sha = hashlib.sha256(blob).hexdigest()[:16]
    check("s5 blob 的 sha256 前 16 位 == 串口 decode ok 的 sha256=（解的就是包里那段字节）",
          bool(sys_dec) and bool(host_sha) and all(d["sha256"] == host_sha for d in sys_dec),
          "宿主 sha256[:16]=%s；串口=%s"
          % (host_sha or "-", sorted({d["sha256"] for d in sys_dec}) or "-"))
    exp = None
    try:
        exp = sysname_expected()
    except (OSError, ValueError, struct.error, zlib.error) as e:
        print("    [图标包] 宿主侧期望图构建失败：%s" % e)
    check("s6 包的 PNG 真能解（纯 zlib）：尺寸 48×48、crc32 == 条目表、bytes 与串口一致",
          exp is not None and host_entry is not None
          and (exp["w"], exp["h"]) == (SYSNAME_SIZE, SYSNAME_SIZE)
          and exp["crc"] == host_entry["crc"]
          and bool(sys_dec) and all(d["bytes"] == exp["bytes"] for d in sys_dec),
          "w=%s h=%s bytes=%s crc=0x%08x（条目表 %s）；串口 bytes=%s"
          % (exp["w"] if exp else "-", exp["h"] if exp else "-",
             exp["bytes"] if exp else "-", exp["crc"] if exp else 0,
             "0x%08x" % host_entry["crc"] if host_entry else "-",
             sorted({d["bytes"] for d in sys_dec}) or "-"))
    if exp is not None:
        print("    [图标包] terminal@48：品牌色 %s（%s）期望墨迹占比 %.3f 调色板 %d 色"
              % (exp["tint"], exp["tint_src"], exp["ink"], len(exp["palette"])))

    # ---- 像素：三张卡片图标区 ----
    cols = 3
    for l in lines:
        if "[STORE] grid " in l:
            cols = num_field(l, "cols=") or 3
            break
    rect = None
    for l in lines:
        if "[WM] surf id=" in l and " pid=" in l:
            m = re.search(r"rect=(-?\d+),(-?\d+),(\d+),(\d+)", l)
            if m:
                rect = tuple(int(v) for v in m.groups())
    check("a7 合成器给出商店窗口的屏上矩形（[WM] surf … rect=x,y,w,h）", rect is not None,
          "[WM] surf %s" % (rect,))
    crops = {}
    if shots and rect:
        order = sorted(fx["all_names"])
        cards = []
        for p in fx["good"]:
            idx = order.index(p["name"])
            sx, sy = card_icon_xy(geom, idx, cols)
            cards.append((p, idx, rect[0] + sx, rect[1] + sy,
                          [(c[0], c[1], c[2]) for c in p["palette"]]))
        # **所有**截图的逐张统计（粗步长）：报告里能看出"哪一帧画的是真图、哪一帧退成了色块"。
        print("    [像素] 逐帧统计（覆盖/颜色数，粗步长 8）：")
        for sp in shots:
            w, h, px = probe().read_ppm(sp)
            parts = []
            for p, idx, x0, y0, pal in cards:
                b = best_window(px, w, h, x0, y0, span=16, size=geom["ST_CARD_ICON"],
                                palette=pal, step=8)
                parts.append("%s=%.2f/%s" % (p["name"].replace("icon-a-", ""),
                                             b["cov"],
                                             distinct_colors(b["pxs"]) if b["pxs"] else "-"))
            print("      %-12s %s" % (os.path.basename(sp), "  ".join(parts)))
        # 判据用**最后一张**（界面 settled 之后）——不用"哪张好看挑哪张"。
        shot = shots[-1]
        w, h, px = probe().read_ppm(shot)
        print("    [像素] 判定用 %s：screendump %dx%d；商店窗口 rect=%s；cols=%d"
              % (os.path.basename(shot), w, h, rect, cols))
        for p, idx, x0, y0, pal in cards:
            sx, sy = card_icon_xy(geom, idx, cols)
            best = best_window(px, w, h, x0, y0, span=16, size=geom["ST_CARD_ICON"],
                               palette=pal)
            if best["pxs"] is None:
                print("    [像素] %s：窗口越界（surface %d,%d -> screen %d,%d）"
                      % (p["name"], sx, sy, x0, y0))
                continue
            crops[p["name"]] = best
            print("    [像素] %-14s 卡片#%d 图标区 surface=(%d,%d) screen=(%d,%d) "
                  "最佳偏移=(%d,%d) distinct=%d 覆盖=%.3f sha1=%s"
                  % (p["name"], idx, sx, sy, x0 + best["dx"], y0 + best["dy"],
                     best["dx"], best["dy"], distinct_colors(best["pxs"]), best["cov"],
                     crop_sha1(best["pxs"])[:12]))
        # ★ 三张真图"同页共存不串图"的数值见证：首行三张卡片的 screen 坐标与 v0.14.1 完全相同
        #   （新增的第 8 个包 icon-z-sysnm 排在第 3 行，不在首行），所以这里的覆盖率与两两
        #   通道差应当与历史实测同量级（覆盖 0.922；通道差 137.47 / 114.64 / 88.04）。
        #   阈值仍是"覆盖 >= 0.5、通道差 > 8"；若实测值变了，先按实测更新数值并在提交说明里
        #   写清原因（例如换了图标素材），**不许**为了让判据过而把阈值往下调。
        for p in fx["good"]:
            b = crops.get(p["name"])
            check("a8 %s：卡片图标区**不是单色块**（改前 st_ui.c:302 是纯色块）" % p["name"],
                  b is not None and distinct_colors(b["pxs"]) >= 2,
                  "distinct=%s（纯色块 = 1）"
                  % (distinct_colors(b["pxs"]) if b else "越界"))
            check("a9 %s：图标区调色板覆盖 >= 0.5（这块真的是这张图）" % p["name"],
                  b is not None and b["cov"] >= 0.5,
                  "覆盖=%.3f（偏移 %d,%d）"
                  % ((b["cov"] if b else -1), b["dx"] if b else -1, b["dy"] if b else -1))
        names = [p["name"] for p in fx["good"]]
        pairs = [(a, b) for i, a in enumerate(names) for b in names[i + 1:]]
        for a, b in pairs:
            ca, cb = crops.get(a), crops.get(b)
            same_sha = (ca is not None and cb is not None
                        and crop_sha1(ca["pxs"]) == crop_sha1(cb["pxs"]))
            diff = mean_abs_diff(ca["pxs"], cb["pxs"]) if (ca and cb) else -1.0
            check("a10 %s 与 %s 的图标区像素彼此不同" % (a, b),
                  ca is not None and cb is not None and not same_sha and diff > 8.0,
                  "平均通道差=%.2f sha1相同=%s" % (diff, same_sha))
        # ---- s7/s8：系统图标名那张卡片（内置图标包里的 terminal@48）----
        # 调色板来自**宿主侧自己算的期望图**（见 sysname_expected），不是从截图里抄颜色：
        #   品牌色 + alpha 掩膜 + 最近邻缩放 + 混卡片底色的模型，逐条对 st_img.c:411-418 /
        #   st_draw.c:171-188 / st_draw.c:194-219 的公式。
        # 阈值 0.05 是"肯定画了东西"的下界（掩膜图标的墨迹占比远高于它），而不是"这 40x40
        # 与期望图逐像素相同"—— 后者会被 ±1 px 的贴图偏移判成红（那是几何噪声，不是缺陷）。
        syscrop = None
        sysinfo = "宿主侧期望图没建起来（见 s6 的失败原因）"
        if exp is not None and SYSNAME_PKG in order:
            sidx = order.index(SYSNAME_PKG)
            ssx, ssy = card_icon_xy(geom, sidx, cols)
            sbest = best_window(px, w, h, rect[0] + ssx, rect[1] + ssy, span=16,
                                size=geom["ST_CARD_ICON"], palette=exp["palette"], step=2)
            syscrop = sbest["pxs"]
            sysinfo = ("卡片#%d 图标区 surface=(%d,%d) 最佳偏移=(%d,%d) 覆盖=%.3f "
                       "distinct=%s 期望墨迹=%.3f"
                       % (sidx, ssx, ssy, sbest["dx"], sbest["dy"], sbest["cov"],
                          distinct_colors(syscrop) if syscrop else "越界", exp["ink"]))
            print("    [像素] %-14s %s" % (SYSNAME_PKG, sysinfo))
        check("s7 %s：卡片图标区覆盖度 > 0.05（不是纯色块、不是空白）" % SYSNAME_PKG,
              syscrop is not None and exp is not None and sbest["cov"] > 0.05, sysinfo)
        for p in fx["good"]:
            c = crops.get(p["name"])
            same_sha = (c is not None and syscrop is not None
                        and crop_sha1(c["pxs"]) == crop_sha1(syscrop))
            diff = mean_abs_diff(c["pxs"], syscrop) if (c is not None and syscrop is not None) else -1.0
            check("s8 %s（系统图标名）与 %s 的图标区像素彼此不同" % (SYSNAME_PKG, p["name"]),
                  c is not None and syscrop is not None and not same_sha and diff > 8.0,
                  "平均通道差=%.2f sha1相同=%s" % (diff, same_sha))
    else:
        check("a8..a10 像素判据（需要 screendump + 窗口矩形）", False,
              "shots=%d rect=%s" % (len(shots), rect))
    # a11 ★ arena 预算（方案 §A1：512 KiB mmap，单张 64×64 解码峰值 ~16 KiB）。
    #   实测意义：一旦出现 `evict=all reason=arena`，说明**解码把 arena 吃光了**；
    #   而清缓存之后那几张卡片会静默退成色块（负缓存把 reason 吞了，看起来像"图没了"）。
    #   所以这条与像素判据是同一件事的两个角度：arena 被吃光 -> 卡片回退色块。
    arena_evict = [l for l in lines if "evict=all" in l and "reason=arena" in l]
    check("a11 arena 没被解码吃光（不出现 `icon cache evict=all reason=arena`）",
          not arena_evict, "%d 条；%s" % (len(arena_evict), [l.strip() for l in arena_evict[:2]]))

    # ---------------- b. 缓存 ----------------
    print("\n---- b. 缓存：解码次数不随帧数增长 + cache hit ----")
    ser = count_series(lines)
    nframe, maxframe = frame_count(lines)
    counts = [c for _f, c in ser]
    print("    [缓存] (frame,count) 序列（前 20 条）：%s；共 %d 条；[STORE] frame 行 %d 条"
          "（最大帧号 %d）" % (ser[:20], len(ser), nframe, maxframe))
    check("b1 出现 [STORE] icon decode count=… frame=… 打点", len(ser) >= 2,
          "%d 条" % len(ser))
    last_change_frame = -1
    for i in range(1, len(ser)):
        if ser[i][1] != ser[i - 1][1]:
            last_change_frame = ser[i][0]
    frames_after = 0
    for l in lines:
        if "[STORE] frame " in l and frame_no(l) > last_change_frame:
            frames_after += 1
    ok_cache, why = judge_cache(len(ser), counts, frames_after)
    check("b2 解码次数不随帧数增长（count 序列见上）", ok_cache, why)
    # b3：真正要防的是"**每帧**都解码"。实现允许在 install/remove/refresh 之后作废缓存
    #   （`[STORE] icon evict=all reason=clear-install`），所以不能拿"总解码次数 <= 图标数"
    #   当判据 —— 那样会把正常的缓存作废判成红。这里改判"**发生解码的帧数**占总帧数的比例"：
    #   每帧解码的实现该比例≈1，只在命令后解码的实现远小于 1/3。
    dec_frames = sorted({f for f, c in ser})
    check("b3 解码只发生在少数帧（不是每帧解码）：decode 帧数 <= max(3, 总帧数/3)",
          bool(counts) and len(dec_frames) <= max(3, nframe // 3),
          "decode 帧=%s（%d 个）/ [STORE] frame %d 条"
          % (dec_frames[:12], len(dec_frames), nframe))
    evicts = [l for l in lines if "[STORE] icon cache evict" in l]
    print("    [缓存] 缓存作废打点 %d 条：%s" % (len(evicts), [l.strip()[:80] for l in evicts[:4]]))
    hits = [l for l in lines if "[STORE] icon cache hit" in l]
    check("b4 出现 [STORE] icon cache hit name=（复用的是缓存，不是每帧重解码）",
          len(hits) >= 1, "%d 条；%s" % (len(hits), hits[0] if hits else ""))
    check("b5 多帧真的画了（[STORE] frame 行 >= 3）", nframe >= 3, "%d 条" % nframe)

    # ---------------- c. 刷新阶段零包体/零图标 GET ----------------
    print("\n---- c. 刷新阶段零包体/零图标 GET（req.jsonl）----")
    recs = []
    try:
        with open(reqlog, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line:
                    recs.append(json.loads(line))
    except OSError:
        pass
    ctl = [r for r in recs if str(r.get("path", "")).startswith("/__")]
    mine = [r for r in recs if not str(r.get("path", "")).startswith("/__")]
    paths_req = [str(r.get("path", "")) for r in mine]
    bad = judge_pkg_req_paths(paths_req)
    check("c1 req.jsonl 有记录（服务真的被走过）", bool(recs),
          "%d 条（控制面 %d / 被测方 %d）：%s"
          % (len(recs), len(ctl), len(mine), sorted(set(paths_req))[:6]))
    check("c2 被测方的请求**全部**是 /<src>/Packages（没有 .vpm / .png / /repo/）",
          bool(mine) and not bad, "违反：%s" % bad[:5])
    check("c3 至少一条 HTTP 源的 Packages GET（负向判据不是空转）",
          any(p.endswith("/native/Packages") for p in paths_req),
          str(sorted(set(p for p in paths_req if p.endswith("/Packages")))))
    check("c4 一条 .png 请求都没有（图标绝不走网络）",
          not [p for p in paths_req if ".png" in p.lower()],
          str([p for p in paths_req if ".png" in p.lower()][:3]))

    # ---------------- d. 失败回退（四种：badpng / dotdot / gone / none）----------------
    # ★ v0.14.2：sysname 形态**不再是回退** —— 名字形态现在真的解内置图标包（判据 = 上面的
    #   s1..s8）；只有"名字不在名字表里"（icon-z-none）才是回退，且必须给 why=not-in-table。
    print("\n---- d. 失败回退（badpng / dotdot / gone / none）----")
    fb_kinds = {k: v for k, v in fx["neg_by_kind"].items() if k in NEG_REASONS}
    for kind, pkg in sorted(fb_kinds.items()):
        mine_fb = [f for f in fb if f["name"] == pkg]
        allowed = NEG_REASONS[kind]
        hit = [f for f in mine_fb if f["reason"] in allowed]
        check("d1 %s（%s）：出现 icon fallback 且 reason∈%s" % (pkg, kind, list(allowed)),
              bool(hit), (mine_fb[-1] if mine_fb else "（没有该包的 fallback 行）"))
        if kind == "none":
            # "名字不在表里"必须给 why=not-in-table（不是 no-pack / no-entry / bad-entry）：
            # 三个 why 指向三种不同缺陷（包没装到卷里 / 表里没这档 / 名字打错），混了就诊断不出来。
            check("d1b %s（名字不在名字表里）：回退行带 why=not-in-table" % pkg,
                  any(tok(f["line"], "why=not-in-table") for f in hit),
                  hit[-1]["line"].strip()[:140] if hit else "（没有该包的 fallback 行）")
        mine_dec = [d for d in dec if d["name"] == pkg]
        if kind == "gone":
            # ★ "装好后手动删"这一条**必然是两段式**：文件在盘上时解码成功（正确行为），
            #   `vpm remove` 之后 open 失败（也是正确行为）。所以对它的判据是
            #   "**最后一次**结论是回退"（且回退晚于最后一次 decode ok），而不是"从来没有 decode ok"。
            #   实测依据：商店在每条 install/remove 后都会 clear 缓存并重绘一次。
            last_fb = max([f["i"] for f in hit] or [-1])
            last_dec = max([d["i"] for d in mine_dec] or [-1])
            check("d2 %s：文件删掉之后的结论是 fallback（最后一次回退晚于最后一次 decode ok）" % pkg,
                  last_fb > last_dec, "last fallback@%d / last decode ok@%d" % (last_fb, last_dec))
        else:
            check("d2 %s：**没有** icon decode ok（失败就是失败，不许假成功）" % pkg,
                  not mine_dec, str([d["line"] for d in mine_dec][:2]))
    # d3 只看夹具自己的 4 个**回退**负向包（sysname 已转正向判据；zz-gallery 那些**本来就没有**
    #   Manifest-Icon，它们的 fallback 是 `reason=no-path icon=` —— icon 字段空是正确语义，不是缺陷）。
    neg_names = set(fb_kinds.values())
    neg_fb = [f for f in fb if f["name"] in neg_names]
    check("d3 四个回退负向包的 fallback 行里都带着 icon=<原文>（可诊断：越权路径/图标名原样打出来）",
          len(neg_fb) >= len(neg_names) and all(f["icon"] for f in neg_fb),
          str([(f["name"], f["icon"]) for f in neg_fb][:5]))
    for f in FORBIDDEN:
        check("d4 不得出现 %s" % f, f not in "\n".join(lines), "")
    check("d5 不出现 [STORE] db ERR reason=bad-rec-size（v2 索引自己写的，读回不许报错）",
          not [l for l in lines if "db ERR" in l and "bad-rec-size" in l],
          pick(lines, "[STORE] db ERR"))
    check("d6 [STORE] db open … ver=2 rec=328（写侧只写 v2）",
          any("[STORE] db open" in l and tok(l, "ver=2") and tok(l, "rec=328") for l in lines),
          pick(lines, "[STORE] db open"))


# ---------------------------------------------------------------- 轮 B（v1 库）
def run_round_b(work, fx):
    """轮 B：把**手造的 v1 库**塞进夹具盘，商店要能照常起（old-index 回退，不崩）。"""
    print("\n===== 轮 B：v1 库（200 B 记录 / ver=1）兼容 =====")
    img = os.path.join(work, "iconfixB.img")
    serial = os.path.join(work, "serialB.log")
    recs = [{"name": n, "ver": "1.0.0", "type": "native",
             "summary": "v1 库夹具 %s" % n, "size": 1024, "state": 0, "src": 0, "flags": 1}
            for n in fx["good_names"][:3]]
    recs.sort(key=lambda r: r["name"].encode("utf-8"))
    v1db = IDX.build_db(recs, ver=IDX.VPIDX_VER_1)          # ★ 手造 v1：200 B 记录、ver=1
    v1path = os.path.join(work, "vpm_v1_inject.db")
    with open(v1path, "wb") as f:
        f.write(v1db)
    h = IDX.read_header(v1path)
    print("[B0] 手造 v1 库：%d B，ver=%d rec_size=%d rec_count=%d"
          "（由 tests/idxdb_parse.py 按字节布局写）" % (len(v1db), h.ver, h.rec_size, h.rec_count))
    check("B0 手造的确实是 v1 库（ver=1 rec_size=200，无 icon）",
          h.ver == 1 and h.rec_size == 200 and IDX.scan(v1path)["with_icon"] == [],
          "bytes=%d" % len(v1db))

    task = os.path.join(work, "store_task_B.txt")
    with open(task, "w", encoding="utf-8", newline="\n") as f:
        f.write(store_task_b())
    sources = write_sources_list(os.path.join(work, "sources_B.list"))
    if not build_fixture(img, fx["repo"], sources, task,
                         extra_srcs=["%s:/var/lib/vpm/index/vpm.db:0644" % v1path]):
        check("B1 夹具盘构建（含预置 v1 库）", False, "vpm_pack_win 失败")
        return
    check("B1 夹具盘构建（含预置 v1 库）", os.path.isfile(img) and os.path.getsize(img) > 0,
          "%d B" % (os.path.getsize(img) if os.path.isfile(img) else -1))

    proc = mon = None
    try:
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port, "Vimtu64-iconB")
        print("[B2] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("B2 启动并进入桌面", ok, "登录界面/桌面"):
            return
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/store":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)
        ok_done = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] done", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()
        check("B3 任务跑完（[STORE] done —— 读 v1 库没有把商店弄崩）", ok_done,
              pick(lines, "[STORE] done"))
        check("B4 [STORE] db open … ver=1 rec=200（v1 头被接受）",
              any("[STORE] db open" in l and tok(l, "ver=1") and tok(l, "rec=200")
                  for l in lines), pick(lines, "[STORE] db open"))
        check("B5 **不出现** db ERR reason=bad-rec-size（v1 不被当坏库拒掉）",
              not [l for l in lines if "db ERR" in l and "bad-rec-size" in l],
              str([l for l in lines if "db ERR" in l][:2]))
        fb = fallback_lines(lines)
        old = [f for f in fb if f["reason"] in V1_REASONS]
        check("B6 出现 icon fallback … reason=old-index（v1 的 icon 视为空 -> 回退色块）",
              bool(old), (old[-1] if old else (fb[-1] if fb else "（没有 fallback 行）")))
        check("B7 v1 库的记录照旧画出来了（[STORE] grid … total=%d）" % len(recs),
              any("[STORE] grid " in l and num_field(l, "total=") == len(recs) for l in lines),
              pick(lines, "[STORE] grid"))
        for f in FORBIDDEN:
            check("B8 不得出现 %s" % f, f not in data, "")
    finally:
        stop_vm(proc, mon)


# ---------------------------------------------------------------- 自检（--build-only）
def self_check(fx, geom):
    """不启动 QEMU 的自检：验"判据代码"本身（用合成日志 / 合成像素）。"""
    print("\n[自检] 判据函数（合成数据；不启动 QEMU）")
    synth = [
        "[STORE] img arena bytes=524288 ok=1",
        "[STORE] icon decode ok name=icon-a-blue path=/usr/share/icon-a-blue/icon.png"
        " w=64 h=64 bytes=156 sha256=6393ec05bd5a63ee",
        "[STORE] icon fallback name=icon-z-dotdot"
        " icon=/usr/share/icon-z-dotdot/../../../etc/passwd reason=dotdot",
        "[STORE] icon decode count=7 frame=9",
        "[STORE] icon decode count=7 frame=10",
        "[STORE] icon decode count=7 frame=11",
        "[STORE] icon cache hit name=icon-a-blue",
    ]
    d = decode_ok_lines(synth)
    fb = fallback_lines(synth)
    ser = count_series(synth)
    check("自检 ① decode ok 行解析（name/path/w/h/sha256）",
          len(d) == 1 and d[0]["w"] == 64 and d[0]["sha256"] == "6393ec05bd5a63ee"
          and d[0]["path"] == "/usr/share/icon-a-blue/icon.png", str(d[:1]))
    check("自检 ② fallback 行解析（reason=dotdot 且 icon 原文带 ..）",
          len(fb) == 1 and fb[0]["reason"] == "dotdot" and ".." in fb[0]["icon"], str(fb[:1]))
    ok, why = judge_cache(len(ser), [c for _f, c in ser], 0)
    check("自检 ③ judge_cache 认得出'连续 3 帧 count 不变'", ok, why)
    ok2, why2 = judge_cache(4, [7, 8, 9, 10], 0)
    check("自检 ④ judge_cache 抓得出'每帧都在涨'", not ok2, why2)
    check("自检 ⑤ 负向路径判据：.png/.vpm/非 Packages 都被抓出来",
          judge_pkg_req_paths(["/native/Packages"]) == []
          and judge_pkg_req_paths(["/native/icon-a-red_1.0.0_vimtu64.vpm"])
          and judge_pkg_req_paths(["/native/x.png"])
          and judge_pkg_req_paths(["/native/index"]))
    # 像素判据（用夹具 PNG 自己当"屏幕"：合成一块 100x100，把 40x40 图标最近邻贴进去）
    mod = load_mod("mk_icon_fixture_selfcheck", None, os.path.join(TOOLS, "mk_icon_fixture.py"))
    for p in fx["good"]:
        pal = [(c[0], c[1], c[2]) for c in p["palette"]]
        with open(p["png"], "rb") as f:
            w64, h64, rows = mod._decode_png(f.read())
        flat = []
        for y in range(100):
            for x in range(100):
                if x < 40 and y < 40:
                    flat.append(rows[min(63, y * 64 // 40)][min(63, x * 64 // 40)])
                else:
                    flat.append((32, 32, 32) if ((x // 10 + y // 10) % 2) else (48, 48, 48))
        px = bytearray()
        for c in flat:
            px += bytes(c)
        best = best_window(bytes(px), 100, 100, 0, 0, span=8, size=40, palette=pal)
        check("自检 ⑥ %s：覆盖率判据认得自己的图（cov=%.3f distinct=%d）"
              % (p["name"], best["cov"], distinct_colors(best["pxs"])),
              best["cov"] >= 0.5 and distinct_colors(best["pxs"]) >= 2)
    flat40 = [(200, 40, 40)] * 1600
    check("自检 ⑦ 纯色块（改前形态）覆盖率=0、distinct=1 —— 判据不会假绿",
          coverage(flat40, [(24, 64, 200), (250, 220, 0)]) == 0.0
          and distinct_colors(flat40) == 1)
    sx, sy = card_icon_xy(geom, 0, 3)
    check("自检 ⑧ 第 0 张 / 3 列的图标区 = (ST_LIST_X+2*PAD, ST_LIST_Y+2*PAD)",
          (sx, sy) == (geom["ST_SIDE_W"] + 2 * geom["ST_PAD"],
                       geom["ST_TOP_H"] + 2 * geom["ST_PAD"]), "(%d,%d)" % (sx, sy))
    sx2, sy2 = card_icon_xy(geom, 4, 3)
    check("自检 ⑨ 第 4 张（0 基）= 第 1 行第 1 列：x 加一个步进、y 加一个行高",
          (sx2, sy2) == (sx + geom["ST_CARD_W"] + geom["ST_GAP"],
                         sy + geom["ST_CARD_H"] + geom["ST_GAP"]), "(%d,%d)" % (sx2, sy2))

    # ---- 内置图标包（宿主侧独立解析）与系统图标名判据自证 ----
    # ⑩ 手工编码一张 4x4 真彩 PNG，四行分别用 filter 0/1/2/3（None/Sub/Up/Average）：
    #    decode_png_rgba 必须逐像素还原。为什么值得单测：内置图标包的 PNG 是 PIL 写的
    #    （tools/svg2png.py:481 的 img.save），逐行自适应 filter 0..4 —— 只认 filter 0
    #    的解码器会在这里安静地解错，而错调色板会让下面的覆盖度判据变成噪声。
    def synth_png(rows, ftypes):
        sw = len(rows[0])
        prev = bytes(sw * 3)
        raw = bytearray()
        for y, row in enumerate(rows):
            cur = bytes(v for px in row for v in px)
            ft = ftypes[y]
            line = bytearray(len(cur))
            for k in range(len(cur)):
                a = cur[k - 3] if k >= 3 else 0
                b = prev[k]
                c = prev[k - 3] if k >= 3 else 0
                if ft == 0:
                    p = 0
                elif ft == 1:
                    p = a
                elif ft == 2:
                    p = b
                elif ft == 3:
                    p = (a + b) >> 1
                else:
                    pp = a + b - c
                    pa, pb, pc = abs(pp - a), abs(pp - b), abs(pp - c)
                    p = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[k] = (cur[k] - p) & 0xFF
            raw += bytes([ft]) + bytes(line)
            prev = cur
        return (b"\x89PNG\r\n\x1a\n"
                + mod._png_chunk(b"IHDR", struct.pack(">IIBBBBB", sw, len(rows), 8, 2, 0, 0, 0))
                + mod._png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
                + mod._png_chunk(b"IEND", b""))

    rows4 = [[((x * 40 + y) & 0xFF, (y * 30 + x * 3) & 0xFF, (x * 7 + y * 11) & 0xFF)
              for x in range(4)] for y in range(4)]
    dx, dyy, dpx = decode_png_rgba(synth_png(rows4, [0, 1, 2, 3]))
    check("自检 ⑩ decode_png_rgba 认得 filter 0..4（手工编码 4x4 -> 逐像素还原）",
          (dx, dyy) == (4, 4)
          and [[p[:3] for p in r] for r in dpx] == rows4
          and all(p[3] == 255 for r in dpx for p in r),
          "%dx%d 首行首像素 %s" % (dx, dyy, dpx[0][0] if dpx else "-"))
    # ⑪/⑫ 真包（build/iconpack.bin）的宿主侧解析 + terminal@48 的期望图
    try:
        hostp = parse_iconpack(PACK_HOST)
        hitp = [r for r in hostp["recs"]
                if r["kind"] == SYSNAME_KIND and r["size"] == SYSNAME_SIZE]
        expp = sysname_expected()
        check("自检 ⑪ 宿主侧解析 build/iconpack.bin：ver=1 entries=%d bytes=%d、kind=66/size=48 唯一"
              % (PACK_ENTRIES, PACK_BYTES),
              hostp["ver"] == 1 and hostp["entries"] == PACK_ENTRIES
              and hostp["bytes"] == PACK_BYTES and len(hitp) == 1,
              "ver=%d entries=%d bytes=%d 命中 %d 条"
              % (hostp["ver"], hostp["entries"], hostp["bytes"], len(hitp)))
        check("自检 ⑫ terminal@48 的期望图（宿主侧自己上色+缩放+混底）：48x48、墨迹占比 > 0.05",
              (expp["w"], expp["h"]) == (SYSNAME_SIZE, SYSNAME_SIZE)
              and expp["ink"] > 0.05 and len(expp["palette"]) >= 2,
              "墨迹=%.3f 调色板=%d 色 品牌色=%s（%s）"
              % (expp["ink"], len(expp["palette"]), expp["tint"], expp["tint_src"]))
    except (OSError, ValueError, struct.error, zlib.error) as e:
        check("自检 ⑪..⑫ 宿主侧解析 build/iconpack.bin", False, str(e))


# ---------------------------------------------------------------- main
def main():
    print("appstore_icon_test: 任务 1（真图标）的实机验收 —— QEMU + 本地 file:// 仓库 + 任务文件")
    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("vpm/vpm.elf", os.path.join(BUILD, "vpm", "vpm.elf")),
            ("store/store.elf", os.path.join(BUILD, "store", "store.elf")),
            ("wm.elf", os.path.join(BUILD, "wm.elf")),
            # ★ v0.14.2：系统图标名的判据要在**宿主侧独立解析**这份包（build64.sh 用它 dd 进
            #   系统镜像；卷内同一份 = /etc/iconpack.bin）。缺它就不是"环境没准备好"，
            #   s4/s5/s6 无从下手 -> 直接退 2，而不是让判据假红。
            ("build/iconpack.bin", PACK_HOST)]
    bad = [rel for rel, p in need if not os.path.isfile(p)]
    for fn, _vol, _mode in FONT_FILES:
        if not font_host(fn):
            bad.append("font_%s（build/ 或 build64/）" % fn)
    if bad:
        sys.stderr.write("缺构建产物：%s\n"
                         "  先跑 bash build64.sh（store.elf 由 user/store/build_store.sh 产出）\n"
                         % ", ".join(bad))
        return 2
    if not BUILD_ONLY and not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="appstore_icon_")
    geom = store_geometry()
    print("[0] 造夹具：tools/mk_icon_fixture.py --negatives --build")
    mkfx = load_mod("mk_icon_fixture", None, os.path.join(TOOLS, "mk_icon_fixture.py"))
    man = mkfx.write_fixture(os.path.join(tmp, "iconfix"), negatives=True, build=True)
    fx = {
        "repo": man["repo"],
        "packages_index": man["packages_index"],
        "good": man["packages"],
        "good_names": [p["name"] for p in man["packages"]],
        "neg": man["negatives"],
        "neg_by_kind": {n["kind"]: n["name"] for n in man["negatives"]},
        "all_names": ([p["name"] for p in man["packages"]]
                      + [n["name"] for n in man["negatives"]]),
    }
    print("[0] 三个真图标：")
    for p in fx["good"]:
        print("    %-14s %-24s sha256=%s bytes=%d 调色板 %d 色"
              % (p["name"], os.path.basename(p["png"]), p["sha256"], p["bytes"],
                 len(p["palette"])))
    print("[0] 五个负向/系统名夹具：%s"
          % ", ".join("%s(%s)" % (n["name"], n["kind"]) for n in fx["neg"]))
    check("0 夹具：3 张真 PNG 互不相同（sha256 两两不同）",
          len({p["sha256"] for p in fx["good"]}) == 3,
          str([p["sha256"][:12] for p in fx["good"]]))
    with open(fx["packages_index"], "r", encoding="utf-8") as f:
        pkg_text = f.read()
    want_icons = ([p["icon"] for p in fx["good"]] + [n["icon"] for n in fx["neg"]])
    check("0b 夹具：Packages 里 8 条都带 Manifest-Icon（vpm_build.py 透传；含系统图标名 terminal）",
          all(("Manifest-Icon: %s" % ic) in pkg_text for ic in want_icons),
          fx["packages_index"])

    if BUILD_ONLY:
        self_check(fx, geom)
        print("\nappstore_icon_test --build-only：夹具与判据代码自检完成（未启动 QEMU）")
        if KEEP:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        total = PASS + FAIL
        print("\nappstore_icon_test: %d/%d PASS" % (PASS, total))
        if FAIL:
            print("失败项： " + ", ".join(FAILED))
            return 1
        return 0

    try:
        run_round_a(tmp, fx, geom)
        run_round_b(tmp, fx)
    finally:
        if KEEP:
            print("（临时目录保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    total = PASS + FAIL
    print("\nappstore_icon_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
