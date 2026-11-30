#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/shellvol_v6_tind_test.py —— VimtuFS2 v6 三级间接块（t_ind）离线打包判据

背景（docs/handover/HANDOVER_v01216_capacity.md §2.3 的缺口）：
  内核已经从 v6 卷读得出 512 MiB 单文件（`[VFS64] limit ok max=536870912`），但**离线打包器**
  `tools/make_shellvol.py` 只构造到 dind（二级间接），于是 >8 MiB 的文件根本进不了系统卷：
  v0.12.16 之前 `VFS_MAX_FILE_BLOCKS = 16384` 直接把 9 MiB 的文件判为"超过上限"。

这一项验的就是"打包器能不能把大文件真的按 v6 链写进卷"，而且是**宿主侧独立解析**——
不调用 make_shellvol 自己的 verify()（那是同源读数），另写一份按字节偏移走链的读回器，两边对 CRC32。

判据：
  ① 超级块 version == 6
  ② 12 MiB 文件写进卷：inode 偏移 71(dind) 与 89(t_ind) 都必须非 0（真的跨过了两级）
  ③ 独立读回器沿 direct -> ind -> dind -> t_ind 走，**逐字节 CRC32 与源一致**
  ④ 分界点：三级区的第一个 fs 块 = 16516（4 直接 + 128 一级 + 128*128 二级）
       16516 块（= 8,456,192 B）不需要 t_ind；16517 块必须有 t_ind
  ⑤ **反向对照**：把 t_ind -> t2 -> t3 里第 0 个数据块号 +1 -> 独立读回必须对不上。
     没有这一条，"读回一致"可能只是判据永远绿（v0.12.16 第一版判据就栽在这儿：
     字节生成式周期 256、块 512 B 是它的整数倍 -> 每块内容相同 -> 换块号也看不出差别）。

用法：py -3 tests/shellvol_v6_tind_test.py
退出码：0 = 全通过；1 = 有断言失败；2 = 环境问题
"""
import argparse
import os
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:                                   # noqa: BLE001
        pass

import make_shellvol as MS                              # noqa: E402

SECTOR = 512
PTRS = 128
DIRECT = 4
L3_FIRST = DIRECT + PTRS + PTRS * PTRS                  # 16516

RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return ok


def crc(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def sb_field(img, off):
    return int.from_bytes(img[off:off + 4], "little")


# ---------------------------------------------------------------------------
# 独立读回器：只按文档里的字节偏移走，不看 make_shellvol 的任何代码路径
# ---------------------------------------------------------------------------
def indep_read(img, want_name):
    assert img[0:8] == b"VIMTUFS2", "超级块 magic 不对：%r" % (img[0:8],)
    version = sb_field(img, 8)
    total = sb_field(img, 20)
    inode_start = sb_field(img, 36)
    inodes = sb_field(img, 40)
    inode_bytes = sb_field(img, 44)
    assert inode_bytes == 128, "inode 记录大小 %d != 128" % inode_bytes

    def blk(n):
        o = n * SECTOR
        return img[o:o + SECTOR]

    target = None
    for i in range(inodes):
        o = inode_start * SECTOR + i * inode_bytes
        r = img[o:o + inode_bytes]
        if r[0] != 1:                                   # 1 = 普通文件
            continue
        nl = r[1]
        if nl == 0:
            continue
        if r[40:40 + nl].decode("utf-8", "replace") == want_name:
            target = r
            break
    assert target is not None, "卷里找不到文件 %s" % want_name

    size = int.from_bytes(target[4:8], "little")
    dind = int.from_bytes(target[71:75], "little")
    tind = int.from_bytes(target[89:93], "little")

    chain = [int.from_bytes(target[8 + 4 * d:12 + 4 * d], "little") for d in range(DIRECT)]
    ind = int.from_bytes(target[24:28], "little")
    if ind:
        b = blk(ind)
        chain += [int.from_bytes(b[4 * k:4 * k + 4], "little") for k in range(PTRS)]
    if dind:
        b = blk(dind)
        for c in range(PTRS):
            ch = int.from_bytes(b[4 * c:4 * c + 4], "little")
            if not ch:
                continue
            cb = blk(ch)
            chain += [int.from_bytes(cb[4 * k:4 * k + 4], "little") for k in range(PTRS)]
    if tind:
        t1 = blk(tind)
        for a in range(PTRS):
            t2n = int.from_bytes(t1[4 * a:4 * a + 4], "little")
            if not t2n:
                continue
            t2 = blk(t2n)
            for b2 in range(PTRS):
                t3n = int.from_bytes(t2[4 * b2:4 * b2 + 4], "little")
                if not t3n:
                    continue
                t3 = blk(t3n)
                chain += [int.from_bytes(t3[4 * k:4 * k + 4], "little") for k in range(PTRS)]

    out = bytearray()
    for n in chain:
        if len(out) >= size:
            break
        assert 0 < n < total, "块号越界：%d（total=%d）" % (n, total)
        out += blk(n)
    info = {"version": version, "size": size, "dind": dind, "tind": tind,
            "chain_blocks": len(chain), "used_blocks": sum(1 for n in chain if n),
            "total": total}
    return bytes(out[:size]), info


def build(nbytes, seed):
    """把 nbytes 的确定性数据写进一块新卷，返回 (卷字节, 源数据)。"""
    nblk = (nbytes + SECTOR - 1) // SECTOR
    total = MS.plan_total_sectors(nblk + 8)
    vol = MS.Volume(total)
    # ★ 字节生成式必须**块间也不同**：块 = 512 B，而 (i*37+seed)&0xFF 的周期是 256（512 的因子），
    #   只用它的话每个块内容逐字节相同，"换块号"根本看不出来 —— 反向对照会假绿（实测踩过）。
    data = bytes((i * 37 + (i // SECTOR) * 13 + seed) & 0xFF for i in range(nbytes))
    vol.write_file("big.bin", data, 0, 0, 0, 0o644)
    vol.finish()
    return bytes(vol.buf), data


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true")
    ap.parse_args()

    print("[1] 12 MiB 文件（24576 块）走三级间接")
    t0 = time.time()
    img, src = build(12 * 1024 * 1024, 7)
    el = time.time() - t0
    check("1a 打包耗时可接受（< 120 s，O(n) 游标生效）", el < 120.0, "%.1f s" % el)
    got, info = indep_read(img, "big.bin")
    check("1b 超级块 version == 6", info["version"] == 6, "version=%d" % info["version"])
    check("1c inode 偏移 71(dind) 非 0（真的用到了二级间接）", info["dind"] != 0, "dind=%d" % info["dind"])
    check("1d inode 偏移 89(t_ind) 非 0（v0.12.16 新增的三级间接）", info["tind"] != 0, "tind=%d" % info["tind"])
    check("1e 独立读回长度一致", len(got) == len(src), "%d / %d" % (len(got), len(src)))
    check("1f 独立读回 CRC32 与源一致", crc(got) == crc(src),
          "0x%08X / 0x%08X" % (crc(got), crc(src)))
    check("1g 用掉的块数 == 24576（恰好等于文件块数，无空洞无重复）",
          info["used_blocks"] == 24576, "used=%d" % info["used_blocks"])

    print("[2] 分界点：三级区第一个 fs 块 = 16516（= 4 直接 + 128 一级 + 128*128 二级）")
    img8, src8 = build(L3_FIRST * SECTOR, 11)
    got8, info8 = indep_read(img8, "big.bin")
    check("2a 16516 块（dind 刚好用满）不需要 t_ind", info8["tind"] == 0,
          "tind=%d chain=%d" % (info8["tind"], info8["chain_blocks"]))
    check("2b 16516 块内容一致", crc(got8) == crc(src8), "0x%08X" % crc(got8))
    img9, src9 = build((L3_FIRST + 1) * SECTOR, 13)
    got9, info9 = indep_read(img9, "big.bin")
    check("2c 16517 块必须有 t_ind（分界 = 16516）", info9["tind"] != 0, "tind=%d" % info9["tind"])
    check("2d 16517 块内容一致（三级区只放 1 个数据块）", crc(got9) == crc(src9), "0x%08X" % crc(got9))
    check("2e 用掉的块数 == 16517（第 16516 块确实走了三级链）",
          info9["used_blocks"] == L3_FIRST + 1,
          "used=%d 期望=%d" % (info9["used_blocks"], L3_FIRST + 1))

    print("[3] 反向对照：破坏 t_ind 链 -> 独立读回必须对不上")
    bad = bytearray(img)
    inode_start = sb_field(img, 36)
    inodes = sb_field(img, 40)
    total = sb_field(img, 20)
    tind_off = None
    for i in range(inodes):
        o = inode_start * SECTOR + i * 128
        if bad[o] == 1 and bad[o + 1] == 7 and bytes(bad[o + 40:o + 47]) == b"big.bin":
            tind_off = o + 89
            break
    check("3a 找到 12 MiB 文件的 inode.t_ind 字节位置", tind_off is not None)
    if tind_off is not None:
        tind_blk = int.from_bytes(bad[tind_off:tind_off + 4], "little")
        t2_blk = int.from_bytes(bad[tind_blk * SECTOR:tind_blk * SECTOR + 4], "little")
        t3_blk = int.from_bytes(bad[t2_blk * SECTOR:t2_blk * SECTOR + 4], "little")
        ok3 = (0 < t2_blk < total) and (0 < t3_blk < total)
        check("3a2 t_ind -> t2 -> t3 三层块号都合法（0 < n < total）", ok3,
              "tind=%d t2=%d t3=%d total=%d" % (tind_blk, t2_blk, t3_blk, total))
        if ok3:
            p = t3_blk * SECTOR
            v = int.from_bytes(bad[p:p + 4], "little")
            bad[p:p + 4] = (v + 1).to_bytes(4, "little")
            got_bad, _ = indep_read(bytes(bad), "big.bin")
            check("3b 破坏后 CRC32 必须不同（判据不是永远绿）", crc(got_bad) != crc(src),
                  "改 %d -> %d，CRC 0x%08X vs 0x%08X" % (v, v + 1, crc(got_bad), crc(src)))

    print("")
    npass = sum(1 for r in RESULTS if r[1])
    print("shellvol_v6_tind_test: %d/%d PASS" % (npass, len(RESULTS)))
    if npass != len(RESULTS):
        for name, ok, detail in RESULTS:
            if not ok:
                print("  FAIL %s  [%s]" % (name, detail))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
