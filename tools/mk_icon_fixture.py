#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/mk_icon_fixture.py - 造 3 张**互不相同**的真 PNG 图标 + spec/files[] + 清单

为什么要有它（docs/方案_v0141_icon_resize_browser.md §A / C11）
    「商店能画软件自带的真图标」这件事，判据必须是**真 PNG**、**三张互相不同**、
    而且链路必须是契约里那一条：
        spec 的 manifest.icon = "/usr/share/<name>/icon.png"
          -> files[] 携带同一个相对路径 usr/share/<name>/icon.png
          -> vpm install 落盘（vp_fmt.c 的"包内相对路径加前导 '/'"）
          -> Packages 的 Manifest-Icon: /usr/share/<name>/icon.png
          -> 落盘索引记录 icon[128] -> 商店解码 -> 卡片位图
    所以夹具不能是"色块"或"1x1 PNG"，必须是**肉眼看得出图案差别**的位图，
    否则"三张卡片像素彼此不同"这条判据会被三个纯色块假通过。

纯标准库：zlib + struct 手写 PNG（color type 2 = truecolor RGB，8 bit，无交错）。
    **不依赖 PIL**（本仓的构建/验收环境里没有它，也不该为夹具加依赖）。

三张图案（都是 64×64，不透明、无 alpha）：
    red-stripes  对角红白条纹：((x+y)//8) 奇偶 -> 红 / 白
    green-rings  同心绿环：以中心为圆心的环带（半径每 6 px 翻转）-> 亮绿 / 深绿
    blue-cross   蓝底黄十字：中央 12 px 宽的横竖条 -> 黄，其余 -> 蓝
    ★ 三张的颜色集合两两不相交（红白 / 绿绿 / 蓝黄），所以"卡片区像素是不是**这张**图"
      可以用调色板覆盖率判，而不是只能判"不是纯色"。

包名（互不相同，且按字节序的**字典序**要心里有数：`icon-a-blue` < `icon-a-green` < `icon-a-red`，
    商店卡片按 name 升序排，所以第 0/1/2 张卡片依次是 blue/green/red；负向包 `icon-z-*`
    全排在它们后面，且 `icon-z-gone` < `icon-z-none` < `icon-z-sysnm`）。

负向/系统名夹具（--negatives；与三张真图**同一条 spec 通道**；manifest 里每条带 expect 字段）：
    icon-z-badpng   files[] 里放**截断的 PNG**（前 60 B）-> 解码失败 reason=decode
    icon-z-dotdot   manifest.icon 含 `..`                    -> reason=dotdot
    icon-z-gone     manifest.icon 指向的文件**在装完后被删**（`remove` 掉该包）-> reason=open
                    （fixture 侧只负责把文件打进去；"删"由任务文件的 remove 完成）
    icon-z-sysnm    ★ v0.14.2 起是**正向**：manifest.icon = "terminal"（非绝对路径 = 系统图标名），
                    实现会去解 /etc/iconpack.bin 的 kind=66/size=48 条目
                    -> `icon decode ok … path=pack:apps/terminal@48.png w=48 h=48 kind=sysname`
    icon-z-none     manifest.icon = "no-such-icon"（非路径，且不在名字表里）
                    -> `icon fallback … reason=name-missing why=not-in-table`
                    ★ 这条与 sysnm 是**成对**的判据：一个证明"名字能解出包里的字节"，
                      一个证明"表里没有的名字如实回退、绝不假装成功"。
    icon-z-swap     ★ **反向对照**（v0.14.2 补）：manifest.icon = "/usr/share/icon-z-swap/icon.png"，
                    files[] 里放的却是 **icon-a-red 那张红白条纹 PNG 的拷贝**（= 同一份字节、另一个
                    卷内路径）。期望 `icon decode ok name=icon-z-swap path=/usr/share/icon-z-swap/icon.png
                    … sha256=<与 icon-a-red 的 PNG 逐字相同>`。
                    它证两件事（分开写，别混）：
                      ① path= 与卷内落盘位置不同 => 解码**按路径**取文件，不是按包名/写死图；
                      ② 既然两边字节相同，两张卡片的 40×40 裁剪就应当**逐像素相同**，而与
                        green/blue 的裁剪必须明显不同 —— 这正是"卡片图标区 = 那个卡片位置上的图"
                        的正向对照（判据若按写死坐标取样、或把整窗口扫一遍挑最像的，就会失配）。
                    ★ sha256 在这里**不能**用来区分两包（内容同一份），能区分的是 path= 与裁剪的
                      屏幕位置；测试里 n1 判数据链、n2 判像素，逐条注明各自证什么。
    icon-z-url      manifest.icon = "http://example.com/i.png"（URL 形态）：
                    铁律是"图标只认卷内路径、绝不联网取图"。★ 实现的**分支顺序**决定实际 reason：
                    user/store/st_img.c:631 的 `icon[0] != '/'`（系统图标名分支）排在 st_img.c:637
                    的 `"://"` 之前，所以这里打的是 `reason=name-missing why=not-in-table`，
                    **不是** `reason=url`（url 分支只对"以 '/' 开头且含 '://'"的畸形路径可达）。
                    测试侧 d1 接受 {url, name-missing} 两个词，并把真正在乎的两件事单独判死：
                    该包不许 `decode ok`、req.jsonl 里不许出现任何 `.png` 请求（= 没联网取图）。

用法
    py -3 tools/mk_icon_fixture.py --out build64/iconfix
    py -3 tools/mk_icon_fixture.py --out <dir> --negatives --build     # 连 .vpm + Packages 一起出
    py -3 tools/mk_icon_fixture.py --self-test                        # 只验 PNG 编码与"三张不同"
产物（--out DIR）
    DIR/icon-red.png · DIR/icon-green.png · DIR/icon-blue.png
    DIR/spec/spec_icon-fixture-red.json      （一份 spec 一个包；fed 给 tools/vpm_build.py）
    DIR/spec_neg/spec_icon-neg-*.json        （--negatives 才有）
    DIR/manifest.json                        （每个 PNG 的 sha256 / 尺寸 / 调色板 + 包名 + icon 路径）
    DIR/repo/*.vpm + DIR/repo/Packages       （--build 才有）
退出码：0 = ok；1 = 失败。
"""
import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys
import zlib

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
except Exception:                                          # noqa: BLE001
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PY = sys.executable
TAG = "[ICON-FIXTURE]"

SIZE = 64                     # 三张都是 64x64（契约里说明 = 真图标，不是色块）

# 图案 -> (包名, 中文摘要, 中文显示名)
# ★ 包名长度受**卷格式**约束：VimtuFS2 的 NAME_MAX = 31（tools/make_shellvol.py:121），
#   而 .vpm 的文件名是 `<name>_1.0.0_vimtu64.vpm`（后缀 +17 字符）—— 所以 name 必须 <= 14。
#   实测 34 字符的 `icon-fixture-blue_1.0.0_vimtu64.vpm` 会被 make_shellvol 直接拒绝
#   （ValueError: 名字太长），因此这里用 `icon-a-*`（好包）与 `icon-z-*`（负向包）。
#   字典序 `icon-a-*` < `icon-z-*` < `zz-gallery-*`，所以三张真图标**正好占第一行**
#   （3 列网格的第 0/1/2 张卡片），像素判据不必先滚动。
PATTERNS = [
    ("red-stripes", "icon-a-red", "图标夹具·对角红白条纹", "红条纹"),
    ("green-rings", "icon-a-green", "图标夹具·同心绿环", "绿环"),
    ("blue-cross", "icon-a-blue", "图标夹具·蓝底黄十字", "蓝十字"),
]

# 负向夹具：name -> (kind, manifest.icon, files[] 计划)
#   ★ v0.14.2：sysname（manifest.icon 不以 '/' 开头）**不再是回退** —— 名字形态现在会真的
#     去解 /etc/iconpack.bin（名字表：terminal/settings/mypc/...），这一条现在是**正向**夹具：
#     期望 `[STORE] icon decode ok … path=pack:apps/terminal@48.png w=48 h=48 kind=sysname`。
#     "名字不在表里"才是回退，由 none（icon = "no-such-icon"）负责：
#     `[STORE] icon fallback … reason=name-missing why=not-in-table`。
#   每条负向条目在 manifest 里带 expect 字段（fallback / sysname-decode / decode-ok），测试侧按它分流。
#   ★ 第 6 条（icon-z-swap）是**反向对照**，不是回退：它必须 decode 成功，见文件头那段说明。
#   ★ 第 7 条（icon-z-url）是 URL 形态：实际 reason 由 st_img.c 的分支顺序决定（见文件头注释），
#     测试侧接受 {url, name-missing}。
NEGATIVES = [
    ("icon-z-badpng",  "badpng",  "/usr/share/icon-z-badpng/icon.png", "badpng"),
    ("icon-z-dotdot",  "dotdot",  "/usr/share/icon-z-dotdot/../../../etc/passwd", None),
    ("icon-z-sysnm",   "sysname", "terminal", None),
    ("icon-z-gone",    "gone",    "/usr/share/icon-z-gone/icon.png", "goodpng"),
    ("icon-z-none",    "none",    "no-such-icon", None),
    # ★ 反向对照：自己一个卷内路径，但 files[] 里放的是 icon-a-red 的 PNG 拷贝（同一份字节）。
    ("icon-z-swap",    "swap",    "/usr/share/icon-z-swap/icon.png", "swappng"),
    # ★ URL 形态：manifest.icon 是 http:// 起头。铁律是"图标只认卷内路径、绝不联网取图"。
    #   实测（静态复核）实现的**分支顺序**决定它落到哪里：user/store/st_img.c:631 的
    #   `icon[0] != '/'`（系统图标名分支）排在 st_img.c:637 的 `"://"`（url 分支）之前，所以
    #   `http://…` 打的是 reason=name-missing why=not-in-table，**不是** reason=url
    #   （reason=url 只对"以 '/' 开头且含 '://'"的畸形路径可达）。测试侧接受 {url, name-missing}
    #   这两个词，并把"不联网、不假成功"另外单独判（req.jsonl 里不许有 .png 请求 + 该包不许 decode ok）。
    ("icon-z-url",     "url",     "http://example.com/i.png", None),
]


# ==================== PNG（纯标准库）====================
def _png_chunk(typ, data):
    return (struct.pack(">I", len(data)) + typ + data
            + struct.pack(">I", zlib.crc32(typ + data) & 0xFFFFFFFF))


def encode_png(w, h, rows):
    """rows = [[(r,g,b), ...], ...]（长 w 高 h）-> PNG 字节（color type 2，8 bit，无交错）。"""
    raw = bytearray()
    for y in range(h):
        raw += b"\x00"                                  # 每行的 filter type = 0（None）
        row = rows[y]
        assert len(row) == w, (len(row), w)
        for px in row:
            raw += bytes((px[0] & 0xFF, px[1] & 0xFF, px[2] & 0xFF))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", ihdr)
            + _png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
            + _png_chunk(b"IEND", b""))


def pixels(kind, size=SIZE):
    """图案 -> 像素行（三张的两两颜色集合不相交，见文件头）。"""
    rows = []
    c = (size - 1) / 2.0
    for y in range(size):
        row = []
        for x in range(size):
            if kind == "red-stripes":
                # 对角条纹：8 px 宽 -> 40 px 的卡片位图上仍有清晰的斜条
                row.append((222, 32, 32) if (((x + y) // 8) & 1) == 0 else (250, 250, 250))
            elif kind == "green-rings":
                dx, dy = x - c, y - c
                r = (dx * dx + dy * dy) ** 0.5
                row.append((24, 168, 64) if (int(r) // 6 & 1) == 0 else (8, 40, 16))
            elif kind == "blue-cross":
                cross = (26 <= x <= 37) or (26 <= y <= 37)
                row.append((250, 220, 0) if cross else (24, 64, 200))
            else:
                raise ValueError("未知图案 %r（认 %s）" % (kind, [p[0] for p in PATTERNS]))
        rows.append(row)
    return rows


def palette(rows):
    """[(r,g,b,像素数)]，按像素数降序 —— 给"卡片区调色板覆盖率"判据用。"""
    cnt = {}
    for row in rows:
        for px in row:
            cnt[px] = cnt.get(px, 0) + 1
    return [[k[0], k[1], k[2], v] for k, v in sorted(cnt.items(), key=lambda kv: -kv[1])]


def make_png(kind, size=SIZE):
    return encode_png(size, size, pixels(kind, size))


# ==================== spec / files[] ====================
def _spec_one(name, summary, display, icon, files):
    return {"packages": [{
        "name": name,
        "version": "1.0.0",
        "arch": "vimtu64",
        "type": "native",
        "section": "graphics",
        "summary": summary,
        "description": "%s —— v0.14.1 图标链路的本地夹具包（真 PNG，不是色块）。" % summary,
        "depends": [], "conflicts": [], "provides": [], "replaces": [],
        "manifest": {"display": display, "exec": "", "icon": icon},
        "files": files,
    }]}


def _icon_file(name, host_png, vol_rel):
    return {"path": vol_rel, "mode": "0644", "src": os.path.abspath(host_png)}


def _readme_file(name):
    return {"path": "usr/share/%s/README" % name, "mode": "0644",
            "content": "%s 1.0.0 —— v0.14.1 图标夹具\n"
                       "本包的唯一用途：让 vpm install 把真 PNG 落到 /usr/share/%s/icon.png，\n"
                       "供 GUI 应用商店 /bin/store 的图标解码链路验收。\n" % (name, name)}


def write_fixture(out_dir, negatives=False, build=False, quiet=False):
    """造整套夹具，返回 manifest（dict）。**所有路径都是绝对路径**，方便测试直接引用。"""
    out_dir = os.path.abspath(out_dir)
    os.makedirs(out_dir, exist_ok=True)
    spec_dir = os.path.join(out_dir, "spec")
    os.makedirs(spec_dir, exist_ok=True)

    manifest = {"out": out_dir, "size": SIZE, "pngs": [], "packages": [],
                "negatives": [], "specs": [], "repo": None, "packages_index": None}

    good = {}
    for kind, name, summary, display in PATTERNS:
        png = make_png(kind)
        png_path = os.path.join(out_dir, "icon-%s.png" % kind.split("-")[0])
        with open(png_path, "wb") as f:
            f.write(png)
        rows = pixels(kind)
        pal = palette(rows)
        sha = hashlib.sha256(png).hexdigest()
        icon = "/usr/share/%s/icon.png" % name
        spec = _spec_one(name, summary, display, icon,
                         [_icon_file(name, png_path, "usr/share/%s/icon.png" % name),
                          _readme_file(name)])
        spec_path = os.path.join(spec_dir, "spec_%s.json" % name)
        _write_json(spec_path, spec)
        manifest["pngs"].append({"kind": kind, "file": png_path,
                                 "rel": os.path.basename(png_path),
                                 "sha256": sha, "bytes": len(png),
                                 "w": SIZE, "h": SIZE, "palette": pal})
        manifest["packages"].append({"name": name, "kind": "good", "pattern": kind,
                                     "png": png_path, "png_rel": os.path.basename(png_path),
                                     "sha256": sha, "bytes": len(png),
                                     "icon": icon, "spec": spec_path,
                                     "summary": summary, "display": display,
                                     "palette": pal})
        manifest["specs"].append(spec_path)
        good[name] = png_path
        if not quiet:
            print("%s pkg=%s png=%s w=%d h=%d bytes=%d sha256=%s pattern=%s icon=%s"
                  % (TAG, name, os.path.basename(png_path), SIZE, SIZE, len(png), sha,
                     kind, icon))

    if negatives:
        spec_neg = os.path.join(out_dir, "spec_neg")
        os.makedirs(spec_neg, exist_ok=True)
        # 截断 PNG：真 PNG 的前 60 B（IHDR 之后就没 IDAT 了 -> stb 必失败）
        src_png = good[PATTERNS[0][1]]
        with open(src_png, "rb") as f:
            head = f.read(60)
        bad_path = os.path.join(out_dir, "icon-bad-truncated.png")
        with open(bad_path, "wb") as f:
            f.write(head)
        manifest["bad_png"] = {"file": bad_path, "bytes": len(head),
                               "sha256": hashlib.sha256(head).hexdigest()}
        if not quiet:
            print("%s badpng=%s bytes=%d（真 PNG 前 60 B，故意截断）"
                  % (TAG, os.path.basename(bad_path), len(head)))
        # 「同一份字节、另一个卷内路径」用的源：icon-a-red 的 PNG（反向对照 icon-z-swap 用）
        red_png = good[PATTERNS[0][1]]
        with open(red_png, "rb") as f:
            red_sha = hashlib.sha256(f.read()).hexdigest()
        for name, kind, icon, file_kind in NEGATIVES:
            files = []
            if file_kind == "badpng":
                files.append(_icon_file(name, bad_path, "usr/share/%s/icon.png" % name))
            elif file_kind == "goodpng":
                files.append(_icon_file(name, src_png, "usr/share/%s/icon.png" % name))
            elif file_kind == "swappng":
                # ★ 反向对照：卷内路径是**这个包自己的**，字节却是 icon-a-red 的 PNG 拷贝。
                files.append(_icon_file(name, red_png, "usr/share/%s/icon.png" % name))
            files.append(_readme_file(name))
            summary = "图标夹具·负向 %s" % kind
            spec = _spec_one(name, summary, "负向 %s" % kind, icon, files)
            spec_path = os.path.join(spec_neg, "spec_%s.json" % name)
            _write_json(spec_path, spec)
            # ★ v0.14.2：sysname 形态不再是"回退" —— 名字形态现在会真的去解 /etc/iconpack.bin，
            #   所以 manifest 里显式登记本条夹具的**期望结论**，测试侧直接按它分流判据：
            #     expect="sysname-decode" -> 正向（decode ok + kind=sysname）
            #     expect="decode-ok"      -> 正向（decode ok；swap = 同字节异路径反向对照）
            #     expect="fallback"       -> 回退（icon fallback + 不许 decode ok）
            if kind == "sysname":
                expect = "sysname-decode"
            elif kind == "swap":
                expect = "decode-ok"
            else:
                expect = "fallback"
            ent = {"name": name, "kind": kind, "icon": icon,
                   "expect": expect, "spec": spec_path, "summary": summary}
            if kind == "swap":
                # 把"我到底塞了谁的字节"登记进来（测试侧会**独立**拿夹具 PNG 的 sha256 再核一次，
                # 不只信这个字段 —— 自证字段不能当证据）。
                ent["same_bytes_as"] = PATTERNS[0][1]
                ent["same_bytes_sha256"] = red_sha
                ent["vol_icon"] = "usr/share/%s/icon.png" % name
            manifest["negatives"].append(ent)
            manifest["specs"].append(spec_path)
            if not quiet:
                print("%s neg=%s kind=%s icon=%s expect=%s（回退/系统名/反向对照判据用）"
                      % (TAG, name, kind, icon, expect))

    man_path = os.path.join(out_dir, "manifest.json")
    _write_json(man_path, manifest)
    if not quiet:
        print("%s out=%s manifest=%s specs=%d"
              % (TAG, out_dir, os.path.basename(man_path), len(manifest["specs"])))

    if build:
        build_repo(manifest, quiet=quiet)
        _write_json(man_path, manifest)
    return manifest


def build_repo(manifest, quiet=False):
    """把 manifest 里的 spec 全部编成 .vpm，再用 vpm_repo.py 生成 Packages（真仓库）。"""
    repo_dir = os.path.join(manifest["out"], "repo")
    os.makedirs(repo_dir, exist_ok=True)
    for spec_path in manifest["specs"]:
        cmd = [PY, os.path.join(HERE, "vpm_build.py"), "--spec", spec_path, "--out", repo_dir]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "backslashreplace")
        if not quiet:
            print(out, end="")
        if r.returncode != 0:
            raise SystemExit("%s vpm_build 失败：%s" % (TAG, spec_path))
    pkgs = os.path.join(repo_dir, "Packages")
    cmd = [PY, os.path.join(HERE, "vpm_repo.py"), "--dir", repo_dir,
           "--type", "native", "--name", "local", "--out", pkgs]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = r.stdout.decode("utf-8", "backslashreplace")
    if not quiet:
        print(out, end="")
    if r.returncode != 0:
        raise SystemExit("%s vpm_repo 失败（写 %s）" % (TAG, pkgs))
    manifest["repo"] = repo_dir
    manifest["packages_index"] = pkgs
    if not quiet:
        print("%s repo=%s Packages=%s" % (TAG, repo_dir, pkgs))
    return repo_dir


def _write_json(path, obj):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
        f.write("\n")


# ==================== 自检 ====================
def _decode_png(blob):
    """最小 PNG 解码（只认本文件写出来的那种：color type 2 / 8 bit / filter 0），
    返回 (w, h, [rows])；用来在自检里证明"写出去的字节真的是那张图"。"""
    if blob[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("不是 PNG")
    i = 8
    w = h = None
    idat = b""
    while i < len(blob):
        n = struct.unpack_from(">I", blob, i)[0]
        typ = blob[i + 4:i + 8]
        data = blob[i + 8:i + 8 + n]
        crc = struct.unpack_from(">I", blob, i + 8 + n)[0]
        if zlib.crc32(typ + data) & 0xFFFFFFFF != crc:
            raise ValueError("crc 坏：%r" % typ)
        if typ == b"IHDR":
            w, h, bd, ct, comp, filt, inter = struct.unpack(">IIBBBBB", data)
            if (bd, ct, comp, filt, inter) != (8, 2, 0, 0, 0):
                raise ValueError("只认 8 bit truecolor 无交错")
        elif typ == b"IDAT":
            idat += data
        elif typ == b"IEND":
            break
        i += 12 + n
    raw = zlib.decompress(idat)
    stride = w * 3
    rows = []
    for y in range(h):
        base = y * (stride + 1)
        if raw[base] != 0:
            raise ValueError("filter type 不是 0")
        line = raw[base + 1:base + 1 + stride]
        rows.append([(line[k], line[k + 1], line[k + 2]) for k in range(0, stride, 3)])
    return w, h, rows


def self_test():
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

    print("%s 自检：PNG 编码 + 三张两两不同" % TAG)
    shas, pals, imgs = {}, {}, {}
    for kind, name, summary, display in PATTERNS:
        blob = make_png(kind)
        w, h, rows = _decode_png(blob)
        shas[name] = hashlib.sha256(blob).hexdigest()
        pals[name] = set((p[0], p[1], p[2]) for p in palette(rows))
        imgs[name] = rows
        ck("%s：PNG 合规（w=h=64, color type 2, CRC 全对）" % name,
           (w, h) == (SIZE, SIZE) and len(rows) == SIZE and len(rows[0]) == SIZE,
           "%dx%d bytes=%d" % (w, h, len(blob)))
        ck("%s：不是纯色块（>=2 种颜色）" % name, len(pals[name]) >= 2,
           "%d 种颜色" % len(pals[name]))
        ck("%s：summary 是中文（顺便验显示名）" % name,
           any("\u4e00" <= ch <= "\u9fff" for ch in summary), summary)

    names = [p[1] for p in PATTERNS]
    ck("三张 PNG 的 sha256 两两不同", len(set(shas.values())) == 3, str(shas))
    ck("三张 PNG 的像素两两不同",
       all(imgs[a] != imgs[b] for i, a in enumerate(names) for b in names[i + 1:]),
       "%s vs %s vs %s" % tuple(names[:1] + names[1:2] + names[2:3]))
    ck("三张的调色板两两不相交（卡片区能判『这是哪一张』）",
       all(not (pals[a] & pals[b]) for i, a in enumerate(names) for b in names[i + 1:]),
       "%s" % {n: len(pals[n]) for n in names})
    ck("包名互不相同", len(set(names)) == 3, str(names))

    import tempfile
    import shutil
    tmp = tempfile.mkdtemp(prefix="iconfix_selftest_")
    try:
        man = write_fixture(tmp, negatives=True, build=False, quiet=True)
        ck("manifest.json 落盘且 pngs=3", os.path.isfile(os.path.join(tmp, "manifest.json"))
           and len(man["pngs"]) == 3)
        ck("三份 spec 都带 manifest.icon=/usr/share/<name>/icon.png",
           all(json.load(open(p, encoding="utf-8"))["packages"][0]["manifest"]["icon"]
               == "/usr/share/%s/icon.png" % n
               for p, n in zip(man["specs"][:3], names)))
        ck("三份 files[] 都带 usr/share/<name>/icon.png（相对路径，无前导 /）",
           all(any(f["path"] == "usr/share/%s/icon.png" % n for f in
                   json.load(open(p, encoding="utf-8"))["packages"][0]["files"])
               for p, n in zip(man["specs"][:3], names)))
        ck("负向/系统名/反向对照夹具 7 个（badpng/dotdot/sysname/gone/none/swap/url）",
           [n["kind"] for n in man["negatives"]]
           == ["badpng", "dotdot", "sysname", "gone", "none", "swap", "url"],
           str([n["kind"] for n in man["negatives"]]))
        ck("dotdot 的 icon 真的含 `..`、sysname 的 icon 真的不是绝对路径（= 名字形态）",
           ".." in man["negatives"][1]["icon"] and not man["negatives"][2]["icon"].startswith("/"),
           "%s / %s" % (man["negatives"][1]["icon"], man["negatives"][2]["icon"]))
        ck("none 的 icon = no-such-icon（非路径、且不在名字表里 -> 回退 name-missing/not-in-table）",
           man["negatives"][4]["icon"] == "no-such-icon"
           and not man["negatives"][4]["icon"].startswith("/"),
           man["negatives"][4]["icon"])
        ck("expect 标记：sysname 与 swap 是正向解码（其余 5 个走回退）",
           [n["expect"] for n in man["negatives"]]
           == ["fallback", "fallback", "sysname-decode", "fallback", "fallback",
               "decode-ok", "fallback"],
           str([(n["name"], n["expect"]) for n in man["negatives"]]))
        ck("url：manifest.icon 是 http:// 起头（URL 形态；实际 reason 见文件头，测试侧接受 {url,name-missing}）",
           man["negatives"][6]["icon"].startswith("http://")
           and man["negatives"][6]["expect"] == "fallback",
           man["negatives"][6]["icon"])
        # ★ 反向对照（icon-z-swap）：卷内路径是自己的、字节是 icon-a-red 的
        swap = man["negatives"][5]
        sw_spec = json.load(open(swap["spec"], encoding="utf-8"))["packages"][0]
        sw_file = [f for f in sw_spec["files"] if f["path"].endswith("/icon.png")]
        ck("swap：manifest.icon 与 files[] 用的是**自己**的卷内路径（不是 icon-a-red 的）",
           swap["icon"] == "/usr/share/icon-z-swap/icon.png"
           and len(sw_file) == 1
           and sw_file[0]["path"] == "usr/share/icon-z-swap/icon.png"
           and sw_file[0]["path"] != "usr/share/icon-a-red/icon.png",
           "%s / %s" % (swap["icon"], [f["path"] for f in sw_file]))
        ck("swap：files[] 的 src 就是 icon-a-red 的 PNG（src 字节的 sha256 逐字等于那张图）",
           bool(sw_file) and hashlib.sha256(open(sw_file[0]["src"], "rb").read()).hexdigest()
           == man["pngs"][0]["sha256"] == swap["same_bytes_sha256"],
           "%s vs %s" % (swap["same_bytes_sha256"][:16], man["pngs"][0]["sha256"][:16]))
        ck("swap：same_bytes_as 指向 icon-a-red（自证字段，测试侧还会独立再核一次）",
           swap.get("same_bytes_as") == "icon-a-red", str(swap.get("same_bytes_as")))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + failed
    print("\nmk_icon_fixture self-test: %d/%d PASS" % (passed, total))
    if failed:
        print("失败项： " + ", ".join(fails))
        return 1
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="mk_icon_fixture.py",
                                description="造 3 张互不相同的真 PNG 图标 + spec + 清单（纯标准库）")
    ap.add_argument("--out", metavar="DIR", default=None, help="输出目录")
    ap.add_argument("--negatives", action="store_true",
                    help="连 7 个负向/系统名/反向对照夹具一起造（5 个回退 + 系统图标名正向 + 同字节异路径对照）")
    ap.add_argument("--build", action="store_true", help="连 .vpm + Packages 一起出（调 vpm_build/vpm_repo）")
    ap.add_argument("--size", type=int, default=64, help="PNG 边长（默认 64，契约值别改）")
    ap.add_argument("-q", "--quiet", action="store_true")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.out:
        ap.error("要么 --self-test，要么给 --out DIR")
    global SIZE
    SIZE = args.size
    write_fixture(args.out, negatives=args.negatives, build=args.build, quiet=args.quiet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
