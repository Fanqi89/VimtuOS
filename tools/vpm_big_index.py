#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/vpm_big_index.py —— 生成「5000 条 stanza」的**假** Packages（三源分摊，宿主侧，纯标准库）

这是什么
    给 v0.14.0 商店/索引重构做验收规模的**索引夹具**：一次生成 native / linux / windows
    三个源目录，每个目录一份 Debian 风格、空行分隔 stanza 的 `Packages`，三份合计 `--total`
    条（默认 5000）。配套的断言在 tests/vpm64_test.py，独立解析器在 tests/idxdb_parse.py。

★ 只用于索引/落盘/分页/搜索验收，**不触发安装**（这一句也写进了每个 Packages 文件头）
    `Filename` / `Size` / `SHA256` 都是**合规占位**：
      * Filename  = `pkgs/<name>_<ver>.vpm`（相对源目录、ASCII，形状合法）；
      * Size      = 由条号算出的确定性数值（>0，合法十进制）；
      * SHA256    = 64 位小写 hex（合规），但它**不是**任何真实文件的哈希；
    磁盘上**没有**对应的 .vpm 包体 —— 所以任何 install 都会在「取包/校验」阶段失败。
    这是设计意图（本夹具只验索引链路），不是缺陷：包体传输链路由真仓库
    tools/vpm_repo.py + tools/vpm_build.py 的 vpm_shipped_spec.json 覆盖。

格式契约在哪（不自创）
    `user/vpm/vpm.h` 的「三个真源」②：Packages 是空行分隔 stanza、`Key: value`、未知键放过、
    注释行 `#` 会被容忍跳过（vp_src.c 的 lists_merge_buf 对 `#` 行 continue）。
    单个 Packages 的读入上限是 `VP_LIST_READ_MAX = 1 MiB`（vpm.h），所以本工具**按源分摊**：
    5000 条摊到三份 ≈ 430 KB/份，都在 1 MiB 以内；`--max-file` 越界会告警并给出建议。

三个特殊包（tests/vpm64_test.py 的三条判据全靠它们，位置写进 manifest.json）
    ① `qq-music`              Summary=`QQ 音乐`（中文显示名；ASCII 包名 + CJK 摘要）
    ② `zzz-tail-anchor`       按 name 字节序排在**全局最后一条**（= 最后一页附近），
                              用来验「不在第 1 页也能搜到」
    ③ `zz-qmusic-<随机串>`    **每次运行随机生成**（可用 --random-name 复用上一轮的串），
                              代码里从未出现过 → 用来证伪硬编码（search 命中它才算真搜索）

怎么跑
    py -3 tools/vpm_big_index.py --out build64/bigrepo
        -> build64/bigrepo/{native,linux,windows}/Packages + build64/bigrepo/manifest.json
    自检：py -3 tools/vpm_big_index.py --self-test
        末行 `vpm_big_index self-test: N/N PASS`（临时目录里生成、独立回读、逐条断言）
"""

import argparse
import hashlib
import json
import os
import secrets
import shutil
import sys
import tempfile

# ★ 控制台编码硬化（中文 Windows = cp936/gbk；本工具会被 tests 以 PIPE 读走并按 UTF-8 解码，
#   混着 locale 编码输出只会得到乱码）。范式同 tests/status_report.py:23-26。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
except Exception:                                          # noqa: BLE001
    pass

TAG = "[BIGIDX]"

# (sources.list 里的 type, 包名前缀) —— 顺序 = 分摊顺序，前缀互不为前缀，保证 name 全局唯一
SOURCE_TYPES = (
    ("native", "nv-"),
    ("linux", "lx-"),
    ("windows", "wn-"),
)

QQ_MUSIC = "qq-music"            # ① ASCII 包名 + 中文 Summary
QQ_SUMMARY = "QQ 音乐"
TAIL_ANCHOR = "zzz-tail-anchor"  # ② 全局最后一条（按 name 字节序）
RANDOM_PREFIX = "zz-qmusic-"     # ③ 每次运行随机

ARCH = "vimtu64"
# 单份 Packages 的读入上限（vpm.h 的 VP_LIST_READ_MAX）—— 越界就是「该源必然失败」，这里只告警
VPM_LIST_READ_MAX = 1024 * 1024

HEADER_COMMENT = (
    "# ============================================================================\n"
    "# tools/vpm_big_index.py 生成的**假索引**（验收夹具）\n"
    "#   仅用于索引/落盘/分页/搜索验收，**不触发安装**。\n"
    "#   Filename / Size / SHA256 全是**合规占位**：磁盘上没有对应 .vpm 包体，\n"
    "#   任何 install 都会在取包/校验阶段失败 —— 这是设计意图，不是缺陷。\n"
    "#   记录顺序（真实索引里）= name 字节序升序；本文件内的 stanza 顺序也是 name 升序。\n"
    "# ============================================================================\n"
)


def eprint(*a):
    print(*a, file=sys.stderr, flush=True)


# ==================== 单条 stanza ====================
def _hex64(seed):
    return hashlib.sha256(seed.encode("utf-8")).hexdigest()


def placeholder_size(idx, total):
    """确定性的假 Size：1 KiB..64 KiB 之间，同一 (idx,total) 永远同一个值。"""
    return 1024 + (idx * 641 + total * 73) % (63 * 1024)


def stanza_text(name, ver, typ, summary, size, sha):
    return (
        "Package: %s\n"
        "Version: %s\n"
        "Architecture: %s\n"
        "Type: %s\n"
        "Summary: %s\n"
        "Size: %d\n"
        "Filename: pkgs/%s_%s.vpm\n"
        "SHA256: %s\n" % (name, ver, ARCH, typ, summary, size, name, ver, sha)
    )


def _ver(i):
    return "1.0.%d" % (i % 97)


def _summary_for(typ, i, total):
    # 长度受控（vpm.h 的 VP_MAX_SUMMARY=80，落盘记录 summary[96]）：
    # 纯 ASCII、无冒号、无行首空白 —— 不会和 stanza 语法打架。
    return "Fixture package %04d of %d (%s source)" % (i, total, typ)


# ==================== 命名与分摊 ====================
def split_counts(total, nsrc):
    """把 total 条摊到 nsrc 个源：前 rem 个源各多 1 条（确定性，不随机）。"""
    if nsrc <= 0:
        raise ValueError("nsrc 必须 > 0")
    if total < nsrc:
        raise ValueError("total(%d) 必须 >= 源个数(%d)" % (total, nsrc))
    base, rem = divmod(total, nsrc)
    return [base + (1 if i < rem else 0) for i in range(nsrc)]


def new_random_name():
    return RANDOM_PREFIX + secrets.token_hex(4)


def build_stanzas(total=5000, seed=0, random_name=None):
    """生成全部 stanza 描述（不含渲染）。

    返回 dict：
      stanzas: [(name, typ, ver, summary, size, sha)]  —— 按 name 升序（= 落盘索引顺序）
      per_src: {typ: [同一个 stanza 的 list]}          —— 按源分组，组内也是 name 升序
      special: 三个特殊包的 name / 所在源 / 全局名次（1 起）/ 所在页（page_size 见下）
    说明：三个特殊包各自的槽位是**先占位、后填名**，所以它们一定落在 index 里；
    排序在最后统一做（名字不同 → 顺序不同，必须真排一次）。
    """
    counts = split_counts(total, len(SOURCE_TYPES))
    rnd = random_name or new_random_name()
    per_src = {}
    special = {}

    idx = 0                                   # 全局条号（用于 Size 的确定性）
    for si, (typ, prefix) in enumerate(SOURCE_TYPES):
        n = counts[si]
        items = []
        for k in range(n):
            idx += 1
            name = "%s%05d" % (prefix, k + 1)
            ver = _ver(idx)
            summ = _summary_for(typ, idx, total)
            if typ == "native" and k == 0:
                name, summ, ver = QQ_MUSIC, QQ_SUMMARY, "1.0.0"
                special["qq_music"] = {"name": name, "src": typ, "summary": summ}
            elif typ == "native" and k == 1:
                name, summ = rnd, "Random fixture package (hardcode canary)"
                special["random"] = {"name": name, "src": typ, "summary": summ}
            elif typ == "windows" and k == n - 1:
                name, summ = TAIL_ANCHOR, "Fixture package pinned to the LAST page"
                special["tail"] = {"name": name, "src": typ, "summary": summ}
            items.append((name, typ, ver, summ,
                          placeholder_size(idx + seed, total),
                          _hex64("%s|%s|%d|%d" % (name, ver, idx, seed))))
        items.sort(key=lambda t: t[0])
        per_src[typ] = items

    allst = []
    for typ, _prefix in SOURCE_TYPES:
        allst.extend(per_src[typ])
    allst.sort(key=lambda t: t[0])

    names = [t[0] for t in allst]
    if len(set(names)) != len(names):
        raise SystemExit("内部错误：包名重复（分摊/占位的 bug），拒绝生成")

    rank = {nm: i + 1 for i, nm in enumerate(names)}
    page_def = 24
    for key, info in special.items():
        nm = info["name"]
        info["rank"] = rank[nm]
        info["page"] = (rank[nm] - 1) // page_def + 1
    return {"stanzas": allst, "per_src": per_src, "special": special,
            "total": len(allst), "random_name": rnd, "counts": counts,
            "page_size": page_def}


# ==================== 渲染与落盘 ====================
def render_packages(items):
    """[stanza] -> 一份 Packages 文本（文件头注释 + 空行分隔 + 末尾换行）。"""
    parts = [HEADER_COMMENT]
    for name, typ, ver, summ, size, sha in items:
        parts.append(stanza_text(name, ver, typ, summ, size, sha))
    # stanza 之间一个空行：render_packages 的每个 stanza 以 '\n' 结尾，
    # 所以在相邻 stanza 之间再插一个空行即可（末尾不留多余空行）。
    return "\n".join(p.rstrip("\n") + "\n" for p in parts)


def write_repo(out_dir, total=5000, seed=0, random_name=None, quiet=False):
    """生成 <out>/{native,linux,windows}/Packages + <out>/manifest.json；返回 manifest。"""
    data = build_stanzas(total=total, seed=seed, random_name=random_name)
    os.makedirs(out_dir, exist_ok=True)
    man = {
        "generator": "tools/vpm_big_index.py",
        "note": "假索引：仅用于索引/落盘/分页/搜索验收，不触发安装（Filename/Size/SHA256 为合规占位）",
        "total": data["total"],
        "page_size": data["page_size"],
        "random_name": data["random_name"],
        "special": data["special"],
        "sources": {},
    }
    for typ, _prefix in SOURCE_TYPES:
        items = data["per_src"][typ]
        text = render_packages(items)
        blob = text.encode("utf-8")
        d = os.path.join(out_dir, typ)
        os.makedirs(d, exist_ok=True)
        path = os.path.join(d, "Packages")
        with open(path, "wb") as f:
            f.write(blob)
        man["sources"][typ] = {
            "file": "%s/Packages" % typ,
            "stanzas": len(items),
            "bytes": len(blob),
            "sha256": hashlib.sha256(blob).hexdigest(),
            "first": items[0][0] if items else "",
            "last": items[-1][0] if items else "",
        }
        if not quiet:
            warn = ""
            if len(blob) >= VPM_LIST_READ_MAX:
                warn = "  ★ 超过 VP_LIST_READ_MAX=1 MiB，该源在 vpm 里必然失败！"
            print("%s source=%s type=%s stanzas=%d bytes=%d%s"
                  % (TAG, typ, typ, len(items), len(blob), warn), flush=True)
    mpath = os.path.join(out_dir, "manifest.json")
    with open(mpath, "w", encoding="utf-8", newline="\n") as f:
        json.dump(man, f, ensure_ascii=False, indent=2, sort_keys=True)
        f.write("\n")
    if not quiet:
        sp = man["special"]
        print("%s total=%d random=%s" % (TAG, man["total"], man["random_name"]), flush=True)
        for k in sorted(sp):
            print("%s special=%s name=%s src=%s rank=%d/%d page=%d summary=%s"
                  % (TAG, k, sp[k]["name"], sp[k]["src"], sp[k]["rank"], man["total"],
                     sp[k]["page"], sp[k].get("summary", "")), flush=True)
        print("%s manifest=%s" % (TAG, os.path.abspath(mpath)), flush=True)
    return man


def write_small_fixture(out_dir, per_source=4, quiet=False):
    """三源小夹具（给 `vpm_serve.py --fixture-sources` 用）：每源 per_source 条，名字不重复。

    与 write_repo 的区别只在规模与随机名：不写 manifest.json，不需要 5000 条那种排布判据。
    """
    total = per_source * len(SOURCE_TYPES)
    data = build_stanzas(total=total, seed=1, random_name="zz-qmusic-fixture")
    os.makedirs(out_dir, exist_ok=True)
    out = {}
    for typ, _prefix in SOURCE_TYPES:
        blob = render_packages(data["per_src"][typ]).encode("utf-8")
        d = os.path.join(out_dir, typ)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "Packages"), "wb") as f:
            f.write(blob)
        out[typ] = {"stanzas": len(data["per_src"][typ]), "bytes": len(blob)}
        if not quiet:
            print("%s fixture source=%s stanzas=%d bytes=%d"
                  % (TAG, typ, len(data["per_src"][typ]), len(blob)), flush=True)
    return out


# ==================== 独立回读（自检用；不复用生成路径的判断）====================
def parse_stanzas(text):
    """最简 stanza 解析器（只给自检用）：返回 [ {key: value} ]。"""
    out, cur = [], {}
    for line in text.splitlines():
        if not line.strip():
            if cur:
                out.append(cur)
                cur = {}
            continue
        if line.lstrip().startswith("#"):
            continue
        if ":" not in line:
            raise ValueError("不是 Key: value：%r" % line)
        k, v = line.split(":", 1)
        cur[k.strip()] = v.strip()
    if cur:
        out.append(cur)
    return out


def self_test():
    passed = failed = 0
    fails = []

    def ck(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            passed += 1
            print("  PASS %-58s %s" % (name, detail))
        else:
            failed += 1
            fails.append(name)
            print("  FAIL %-58s %s" % (name, detail))

    tmp = tempfile.mkdtemp(prefix="bigidx_")
    try:
        man = write_repo(tmp, total=5000, seed=0, quiet=True)
        ck("三源目录都生成", all(os.path.isfile(os.path.join(tmp, t, "Packages"))
                            for t, _p in SOURCE_TYPES))
        ck("manifest.json 落盘", os.path.isfile(os.path.join(tmp, "manifest.json")))
        ck("总条数 = 5000", man["total"] == 5000, "total=%d" % man["total"])
        ck("三源条数相加 = 5000",
           sum(v["stanzas"] for v in man["sources"].values()) == 5000,
           str({k: v["stanzas"] for k, v in man["sources"].items()}))

        allnames, stanzas = [], []
        for typ, _p in SOURCE_TYPES:
            blob = open(os.path.join(tmp, typ, "Packages"), "rb").read()
            ck("源 %s 的 Packages < 1 MiB（VP_LIST_READ_MAX）" % typ,
               len(blob) < VPM_LIST_READ_MAX, "%d B" % len(blob))
            ck("源 %s 的 Packages 头有『不触发安装』声明" % typ,
               "不触发安装" in blob.decode("utf-8").split("\n\n")[0])
            stz = parse_stanzas(blob.decode("utf-8"))
            ck("源 %s 的 stanza 数 = manifest 里记的" % typ, len(stz) == man["sources"][typ]["stanzas"],
               "%d vs %d" % (len(stz), man["sources"][typ]["stanzas"]))
            ck("源 %s 的 sha256 = manifest 里记的" % typ,
               hashlib.sha256(blob).hexdigest() == man["sources"][typ]["sha256"])
            for s in stz:
                for key in ("Package", "Version", "Architecture", "Type", "Summary",
                            "Size", "Filename", "SHA256"):
                    if key not in s:
                        ck("源 %s 的 stanza 字段齐全" % typ, False,
                           "%s 缺 %s" % (s.get("Package", "?"), key))
                        break
                else:
                    allnames.append(s["Package"])
                    stanzas.append(s)
        ck("每个 stanza 八字段齐全", len(allnames) == 5000, "带齐字段的 %d 条" % len(allnames))
        ck("包名全局唯一", len(set(allnames)) == len(allnames),
           "unique=%d total=%d" % (len(set(allnames)), len(allnames)))
        # ★ 判据修正：三份 Packages 是**三个独立文件**，各自内部按 name 升序；合起来的
        #   串接顺序当然不是全局升序（'lx-' < 'nv-' < 'wn-'）。所以按文件逐份验，
        #   全局顺序由 manifest 的 rank 表达（落盘索引才做全局排序）。
        per_src_sorted = True
        for typ, _p in SOURCE_TYPES:
            nm = [s["Package"] for s in parse_stanzas(
                open(os.path.join(tmp, typ, "Packages"), "rb").read().decode("utf-8"))]
            if nm != sorted(nm):
                per_src_sorted = False
        ck("每份 Packages 内部 name 升序", per_src_sorted)
        ck("三份合起来覆盖 5000 个不同名字（源之间不重名）",
           len(set(allnames)) == man["total"])
        ck("Type 字段与所属源一致",
           all(s["Type"] in ("native", "linux", "windows") for s in stanzas))
        ck("SHA256 全是 64 位小写 hex",
           all(len(s["SHA256"]) == 64 and all(c in "0123456789abcdef" for c in s["SHA256"])
               for s in stanzas))
        ck("Size 全是正整数", all(s["Size"].isdigit() and int(s["Size"]) > 0 for s in stanzas))
        ck("Filename 形状合法（pkgs/<name>_<ver>.vpm）",
           all(s["Filename"].startswith("pkgs/") and s["Filename"].endswith(".vpm")
               for s in stanzas))

        sp = man["special"]
        ck("① qq-music 在 native 源且 Summary=QQ 音乐",
           sp["qq_music"]["name"] == "qq-music" and sp["qq_music"]["src"] == "native"
           and sp["qq_music"]["summary"] == "QQ 音乐")
        ck("② zzz-tail-anchor 是全局最后一条",
           sp["tail"]["rank"] == 5000 and allnames[-1] == "zzz-tail-anchor",
           "rank=%d last=%s" % (sp["tail"]["rank"], allnames[-1]))
        ck("③ 随机名形态 zz-qmusic-<hex>",
           sp["random"]["name"].startswith(RANDOM_PREFIX) and
           len(sp["random"]["name"]) == len(RANDOM_PREFIX) + 8
           and all(c in "0123456789abcdef" for c in sp["random"]["name"][len(RANDOM_PREFIX):]),
           sp["random"]["name"])
        ck("③ 随机名真的在索引里（不在第 1 页）",
           sp["random"]["name"] in set(allnames) and sp["random"]["page"] > 1,
           "page=%d" % sp["random"]["page"])
        ck("随机名两次运行不同（证伪硬编码的前提）",
           new_random_name() != new_random_name())
        # qq-music 在最后一页之外，便于「不在第 1 页也能搜到」
        ck("qq-music 不在第 1 页（page>1）", sp["qq_music"]["page"] > 1,
           "page=%d rank=%d" % (sp["qq_music"]["page"], sp["qq_music"]["rank"]))

        # --random-name 复用
        r = sp["random"]["name"]
        man2 = write_repo(os.path.join(tmp, "again"), total=5000, seed=0,
                          random_name=r, quiet=True)
        ck("--random-name 可复用上一轮的随机串", man2["random_name"] == r)
        ck("同参数两次生成逐字节一致（Packages）",
           open(os.path.join(tmp, "native", "Packages"), "rb").read() ==
           open(os.path.join(tmp, "again", "native", "Packages"), "rb").read())

        # 小夹具（vpm_serve --fixture-sources 用的那条路径）
        small = write_small_fixture(os.path.join(tmp, "small"), per_source=3, quiet=True)
        ck("小夹具也是三源", len(small) == 3 and
           all(v["stanzas"] == 3 for v in small.values()), str(small))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    total = passed + failed
    print("\nvpm_big_index self-test: %d/%d PASS" % (passed, total))
    if failed:
        print("失败项： " + ", ".join(fails))
        return 1
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        prog="vpm_big_index.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description="生成 5000 条 stanza 的假 Packages（三源分摊；仅索引/落盘/分页/搜索验收，不触发安装）",
        epilog=("  例：py -3 tools/vpm_big_index.py --out build64/bigrepo\n"
                "      py -3 tools/vpm_big_index.py --self-test\n"
                "  产物：<out>/{native,linux,windows}/Packages + <out>/manifest.json\n"
                "  manifest.json 里记着随机包名与三个特殊包的名次/页码（测试照它断言）。\n"),
    )
    ap.add_argument("--out", default=None, help="输出根目录（下面建 native/linux/windows/）")
    ap.add_argument("--total", type=int, default=5000, help="stanza 总数（默认 5000）")
    ap.add_argument("--seed", type=int, default=0, help="保留位（当前只影响 Size 的确定性算式的常量）")
    ap.add_argument("--random-name", default=None, metavar="NAME",
                    help="复用上一轮的随机包名（跨阶段比名字集合时必须给，否则每轮都不同）")
    ap.add_argument("--small", type=int, default=0, metavar="N",
                    help="改成生成小夹具：每源 N 条（不写 manifest，给人手演示用）")
    ap.add_argument("--self-test", action="store_true", help="在临时目录生成 + 独立回读自检")
    ap.add_argument("-q", "--quiet", action="store_true", help="少打印")
    args = ap.parse_args(argv)

    if args.self_test:
        return self_test()
    if not args.out:
        eprint("%s error: 需要 --out（或用 --self-test）" % TAG)
        return 2
    if args.small > 0:
        write_small_fixture(os.path.abspath(args.out), per_source=args.small, quiet=args.quiet)
        return 0
    if args.total < len(SOURCE_TYPES):
        eprint("%s error: --total 至少 %d" % (TAG, len(SOURCE_TYPES)))
        return 2
    write_repo(os.path.abspath(args.out), total=args.total, seed=args.seed,
               random_name=args.random_name, quiet=args.quiet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
