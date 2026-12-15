#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/ghost_drag_ev.py - 第三十批验收：桌面图标「残影拖动」(kernel/desktopops64.h 的 GHOST64_DRAG)

被验对象（kernel/desktopops64.h / .cpp + kernel/gui64.cpp 的拖动段）：
  GHOST64_DRAG 1（出厂）：拖动中**本体留在原位不动**、另画一个半透明残影跟着光标走，
                          松手才提交（drag_group64 + drag_commit64）。
  GHOST64_DRAG 0（单变量反向对照）：旧行为 —— 拖动中 drag_group64 每帧把本体搬到光标下，无残影；
                          于是 kind=0 我的电脑（g_items 下标 0 < 回收站 1）松手时 desktopops64_hit64
                          先命中它自己 -> is_recycle_hit64 返回 -1 -> drag_commit 回弹（snap to=24,24）。

串口打点（本批新增，只在 GHOST64_DRAG 1 里打）：
  [DESK64] ghost begin idx=<i> x=<x0> y=<y0> body=moved=0     拖动越过 5px 阈值那一瞬（本体原位）
  [DESK64] ghost end idx=<i> dx=<有符号> dy=<有符号> commit=<0|1>   左键释放（commit=0 进回收站 / 1 走提交）
  既有行（不变，本脚本按原样 grep）：
  [UI] desktop icon select kind=<k> · [UI] icon drag idx=<i> x=<x> y=<y>
  [DESK64] drag to recycle idx=<i> kind=<k> target=<j>
  [RECYCLE64] add kind=<k> name=<中文名> n=<..> desktop=<..> persisted=1
  [DESK64] snap idx=<i> to=<x>,<y> grid=88x84 origin=24,24 avoid=<0|1> group=1
  [CONF64] icon <k> moved to <x>,<y> (persisted via config64/store64)
  [RECYCLE64] files why=open n=0 virt=<0|1> · count n=<..> desktop=<..> · row idx=0 x= y= w= h=

判据（--expect on；拖动中途截屏 = 鼠标左键按住不放时 QEMU screendump）：
  A. 基线 P0：先单击选中我的电脑、把光标停到 (600,400) 再截屏（选中态，光标不在图标格里）。
  B. 在 (48,48) 按下 -> 分轴移到 (600,400)（按住不放）-> 截屏 M：
     P-mid 本体：diff(P0, M, 原格 24,24 48x48) == 0   （本体仍画在原位，与按下后的选中态逐像素相同）
     P-mid 残影：diff(P0, M, 光标处 48x48) >= 200     （残影确实画在光标处）
     串口（松手前这一段）：[UI] icon drag idx=0 x=24 y=24 · [DESK64] ghost begin idx=0 x=24 y=24 body=moved=0
                           且**没有** [DESK64] snap / [DESK64] drag to recycle / [RECYCLE64] add（松手才提交）
  C. 移到回收站中心 (48,132) 松手：
     [DESK64] ghost end idx=0 dx=<dx> dy=<dy> commit=0 + [DESK64] drag to recycle idx=0 kind=0 target=1
     + [RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1
  D. 第二次拖 终端(kind=2) 到空白 (600,400)、原地松手：拖动中 diff(P0b, Mb, 原格 24,192) == 0、
     diff(P0b, Mb, 光标处) >= 200；松手 -> ghost end … commit=1 + snap … to=552,360 avoid=0
     + [CONF64] icon 2 moved to 552,360
  E. 双击回收站：files why=open n=0 virt=1 + count n=1 desktop=2 + row idx=0 -> P1 像素（暗像素 >= 40）
  F. 宿主独立解析（vpm_pack_win.vol_read 读临时盘 /store.a|b 最新有效槽）：
     cfg.ui.desktop.icons == "1,2|0"、cfg.icon.x2 == "552"、cfg.icon.y2 == "360"
  两次启动都不得出现：PANIC / TRIPLE FAULT

判据（--expect off；只把 kernel/desktopops64.h 的 GHOST64_DRAG 1->0，整构建）：
  a. 整份日志**没有** `[DESK64] ghost` 行（残影打点只在 1 里打）
  b. 拖动中途：diff(P0, M, 原格) >= 200（本体跟着光标走了，原格只剩壁纸）；diff(P0, M, 光标处) >= 200
  c. 松手在回收站上：**没有** [DESK64] drag to recycle / 没有 [RECYCLE64] add；有
     [DESK64] snap idx=0 to=24,24 grid=88x84 origin=24,24 avoid=1 group=1 + [CONF64] icon 0 moved to 24,24
     （= hit64 先命中自己 -> 回弹）
  d. 第二次拖 终端：拖动中 diff(P0b, Mb, 原格 24,192) >= 200（本体不在原位）；松手 snap to=552,360 照旧
  e. 双击回收站：files why=open n=0 virt=0 + count n=0 desktop=3 + 没有 row idx= 行（我的电脑 没进回收站）
 f. 宿主：cfg.ui.desktop.icons == "0,1,2|"（**缺键 = 默认**：config64 只落被改过的键，OFF 下集合没变过）、
    cfg.icon.x2 == "552"、cfg.icon.y2 == "360"

像素口径（与 tests/desktopops64_test.py:107 region_diff 同一条）：
  region_diff(p1, p2, w, rect=(x,y,w,h), step=2, thr=6) = 隔点取样里三通道|差|之和 > 6 的取样点数。
  图标格 = 48x48（DOPS_ICON_W）；残影尺寸相同（半透明底板 alpha 150 + 亮描边 200 + 不透明字形）。
  为什么要 diff==0 这么硬：GHOST64_DRAG 1 下拖动中**不碰** g_items，原格在 P0（选中态）与 M 之间
  没有任何重绘差异 —— 差一个像素都说明"本体动了/被重画了"。

用法：py -3 tests/ghost_drag_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
"""
import argparse
import importlib.util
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
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemuhelp as qh              # noqa: E402  登录手势 / Monitor / read_log
import proc64_test as p64          # noqa: E402  find_qemu / q
import explorer64_test as ex       # noqa: E402  鼠标注入（累加器模型）
import dragdrop64_test as dd       # noqa: E402  Mon（telnet 有界重连）/ wait_re
import monitor_ev as mev           # noqa: E402  Vm / settle_quiet / shoot / screendump / dark_pixels

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")

STORE_SLOT_BYTES = 16384
STORE_MAGIC = b"VSTORE64"
STORE_KEY = "cfg.ui.desktop.icons"

FORBIDDEN = ("PANIC", "TRIPLE FAULT")

# 桌面图标几何（kernel/desktopops64.cpp:30-51）：ICON_W=48 / X0=24 / Y0=24 / DY=84
ICON_W = 48
ICON_X0 = 24
ICON_Y0 = 24
ICON_DY = 84

# 拖动中途的去处（空白桌面，无窗口）：光标停这里 -> 残影落在 (600-24, 400-24) 附近
EMPTY1 = (600, 400)

# 像素门限：光标处"有东西"（残影或本体）至少 200 个取样点变化（= 48x48 图标格 576 个取样点里的 >=1/3）
GHOST_MIN_DIFF = 200
# 反向对照里"本体离开原格"的同一条门限（壁纸 vs 图标：整格 48x48 = 576 个取样点）
BODY_GONE_MIN_DIFF = 200

# 合成鼠标（PS/2 累加器模型，tests/explorer64_test.py:364-388）落点有 ±1~2 px 抖动（move_px 末尾要清残余），
# 所以「[DESK64] ghost end dx/dy」按 目标位移 ±6 px 判 —— 落点判定本身的命中带是 ±4..+52 px，
# 真正的判据是它后面那三条（drag to recycle / add / 像素）。
CURSOR_TOL = 6


# ================================================================ 宿主机独立解析（/store.a|b）
def host_read_vol(img, path):
    """宿主机用**独立解析器**读卷内文件（tools/vpm_pack_win.py 的 vol_read，不经内核）。"""
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "vpw", os.path.join(ROOT, "tools", "vpm_pack_win.py"))
        vpw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(vpw)
        with open(img, "rb") as f:
            disk = f.read()
        vol = disk[MS.PART_MAIN_LBA * MS.SECTOR:]
        return vpw.vol_read(vol, path)
    except Exception as e:                                          # noqa: BLE001
        print("[ghost] 宿主机回读失败（%s）：%s" % (path, e))
        return None


def _crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def parse_store_slot(b):
    """解析一个 VSTORE64 槽（口径照 tests/store64_test.py:262，与 kernel/store64.cpp 一一对应）。"""
    if b is None:
        return {"ok": False, "why": "文件不存在"}
    if len(b) != STORE_SLOT_BYTES:
        return {"ok": False, "why": "size=%d" % len(b)}
    magic = b[0:8]
    ver = struct.unpack_from("<I", b, 8)[0]
    gen = struct.unpack_from("<Q", b, 16)[0]
    plen = struct.unpack_from("<I", b, 24)[0]
    pcrc = struct.unpack_from("<I", b, 28)[0]
    hcrc = struct.unpack_from("<I", b, 32)[0]
    count = struct.unpack_from("<I", b, 36)[0]
    header_ok = (hcrc == _crc32(b[0:32]))
    payload_ok = (plen <= STORE_SLOT_BYTES - 64) and (pcrc == _crc32(b[64:64 + plen]))
    kv = {}
    off, end = 64, 64 + plen
    while off + 2 <= end:
        kl, vl = b[off], b[off + 1]
        off += 2
        k = b[off:off + kl].decode("ascii", "replace")
        off += kl
        v = b[off:off + vl].decode("utf-8", "replace")
        off += vl
        kv[k] = v
    return {"ok": (magic == STORE_MAGIC and ver == 1 and header_ok and payload_ok
                   and count == len(kv)),
            "magic": magic, "ver": ver, "gen": gen, "plen": plen, "count": count,
            "header_ok": header_ok, "payload_ok": payload_ok, "kv": kv}


def read_store_latest(img):
    """读 /store.a 与 /store.b，取**有效且世代号最大**的那个槽。返回 (best|None, {path: 字节数|None})。"""
    sizes, cands = {}, []
    for name in ("/store.a", "/store.b"):
        blob = host_read_vol(img, name)
        sizes[name] = None if blob is None else len(blob)
        s = parse_store_slot(blob)
        s["path"] = name
        if s.get("ok"):
            cands.append(s)
    if not cands:
        return None, sizes
    return max(cands, key=lambda s: s["gen"]), sizes


# ================================================================ 像素（照 desktopops64_test.py:105-119）
def read_ppm(path):
    with open(path, "rb") as f:
        raw = f.read()
    if not raw.startswith(b"P6"):
        raise ValueError("不是 P6 PPM：%r" % raw[:16])
    idx = 2
    fields = []
    while len(fields) < 3:
        while idx < len(raw) and raw[idx:idx + 1].isspace():
            idx += 1
        if raw[idx:idx + 1] == b"#":
            while idx < len(raw) and raw[idx:idx + 1] != b"\n":
                idx += 1
            continue
        start = idx
        while idx < len(raw) and not raw[idx:idx + 1].isspace():
            idx += 1
        fields.append(int(raw[start:idx]))
    idx += 1
    w, h, _ = fields
    return w, h, raw[idx:]


def sample(px, w, x, y):
    o = (y * w + x) * 3
    return px[o], px[o + 1], px[o + 2]


def dist(a, b):
    return sum(abs(a[i] - b[i]) for i in range(3))


def region_diff(p1, p2, w, rect, step=2, thr=6):
    """两块 PPM 在 rect=(x,y,w,h) 内有多少取样点差异 > thr；返回 (数量, 最大差)。"""
    x, y, rw, rh = rect
    n = 0
    mx = 0
    for yy in range(max(0, y), min(y + rh, 800), step):
        for xx in range(max(0, x), min(x + rw, 1280), step):
            d = dist(sample(p1, w, xx, yy), sample(p2, w, xx, yy))
            if d > thr:
                n += 1
            if d > mx:
                mx = d
    return n, mx


def shot(mon, path, tries=2):
    """QEMU screendump -> PPM（文件落盘稳定）；返回路径或 None。"""
    for _ in range(tries):
        if mev.screendump(mon, path):
            return path
        time.sleep(0.4)
    return None


def diff_files(a, b, rect, step=2, thr=6):
    """两个 PPM 文件的 region_diff；返回 (n, maxdiff, err)。"""
    if not a or not b:
        return -1, -1, "缺截图（a=%s b=%s）" % (a, b)
    try:
        wa, _, pa = read_ppm(a)
        wb, _, pb = read_ppm(b)
    except Exception as e:                                          # noqa: BLE001
        return -1, -1, "读 PPM 失败：%s" % e
    if wa != wb:
        return -1, -1, "两帧宽度不同 %d vs %d" % (wa, wb)
    n, mx = region_diff(pa, pb, wa, rect, step=step, thr=thr)
    return n, mx, ""


# ================================================================ 桌面 / 鼠标
def desk_items(vm):
    """串口里最后一次已知的桌面项表：name -> (idx, kind, x, y, glyph)。"""
    out = {}
    for m in re.finditer(r"\[DESK64\] item idx=(\d+) kind=(\d+) name=(\S+) x=(\d+) y=(\d+) "
                         r"w=\d+ h=\d+(?: glyph=(\d+))?", vm.log()):
        out[m.group(3)] = (int(m.group(1)), int(m.group(2)), int(m.group(4)), int(m.group(5)),
                           int(m.group(6)) if m.group(6) else -1)
    return out


def goto_abs(mon, x, y):
    """绝对定位（先归零再走过去）—— 照 deskfolder64_test.goto_abs（park 90 次，> 屏宽 1280）。"""
    ex.park_cursor(mon, times=90)
    if x > 0:
        ex.move_px(mon, 0, +1, x)
    if y > 0:
        ex.move_px(mon, 1, +1, y)


def move_to(mon, src, dst):
    """从 src=(x,y) 分轴精确移到 dst=(x,y)（move_px 的累加器模型，残余清零）。"""
    dx, dy = dst[0] - src[0], dst[1] - src[1]
    if dx:
        ex.move_px(mon, 0, 1 if dx > 0 else -1, abs(dx))
    if dy:
        ex.move_px(mon, 1, 1 if dy > 0 else -1, abs(dy))


def click_select(vm, mon, item, tries=6):
    """单击选中 item（闭环：看 [UI] desktop icon select kind= 回执）；返回 True = 选中了。"""
    bx, by = item[2] + 24, item[3] + 24
    for i in range(tries):
        ox, oy = (0, -9, 9, -18, 18, 0)[i % 6], (0, 5, -5, 0, 0, -9)[i % 6]
        goto_abs(mon, bx + ox, by + oy)
        n = len(vm.log())
        ex.single_click_at(mon)
        sel = re.findall(r"\[UI\] desktop icon select kind=(\d+)", vm.log()[n:])
        if sel and int(sel[-1]) == item[1]:
            return True
    return False


def press_on_icon(vm, mon, item, tries=6):
    """在 item 上按下左键并**保持按下**（闭环确认 [UI] desktop icon select kind=）；
    返回实际按下位置 (x,y) 或 None。"""
    bx, by = item[2] + 24, item[3] + 24
    for i in range(tries):
        ox, oy = (0, -9, 9, -18, 18, 0)[i % 6], (0, 5, -5, 0, 0, -9)[i % 6]
        goto_abs(mon, bx + ox, by + oy)
        n = len(vm.log())
        mon.send("mouse_button 1", wait=0.5)
        time.sleep(0.4)
        sel = re.findall(r"\[UI\] desktop icon select kind=(\d+)", vm.log()[n:])
        if sel and int(sel[-1]) == item[1]:
            return (bx + ox, by + oy)
        mon.send("mouse_button 0", wait=0.5)
        time.sleep(0.3)
    return None


def double_click_icon(vm, mon, item, tries=6):
    """双击桌面图标（先闭环选中再 double_click）；返回 True = 选中过。"""
    if not click_select(vm, mon, item, tries):
        return False
    ex.double_click(mon)
    time.sleep(0.5)
    return True


def pixel_dark(vm, mon, tmp, tag, rect, count=3, gap=1.0):
    """settle（有界）-> 连拍 count 帧 -> 返回 (最佳暗像素数, 该帧路径, [(帧名, 值), ...])。
    统计口径 = monitor_ev.dark_pixels（max(r,g,b) < 200，逐点，矩形自动夹进屏内）。"""
    if rect is None:
        return -1, "", []
    mev.settle_quiet(vm, quiet=1.2, timeout=6.0, extra=0.8)
    shots = mev.shoot(vm, mon, tmp, tag, count=count, gap=gap)
    vals = []
    for p in shots:
        vals.append((os.path.basename(p),
                     mev.dark_pixels(p, rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3])))
    if not vals:
        return -1, "", []
    best_i = max(range(len(vals)), key=lambda i: vals[i][1])
    return vals[best_i][1], shots[best_i], vals


def host_load_pct():
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "(Get-CimInstance Win32_Processor | Measure-Object -Property LoadPercentage -Average).Average"],
            capture_output=True, text=True, timeout=20)
        lines = [l.strip() for l in (out.stdout or "").splitlines() if l.strip()]
        return lines[-1] if lines else "?"
    except Exception:                                               # noqa: BLE001
        return "?"


def boot_vm(qemu, disk, serial, name, timeout):
    """起 QEMU（临时盘副本）+ 登录手势 + 等桌面。返回 (vm, mon, 登录手势, ready)。"""
    vm = mev.Vm(qemu, disk, serial, name)
    try:
        mon = dd.Mon(vm.port)
        login_ok = qh.login_desktop(mon, vm.log, vm.proc, timeout=min(timeout, 240))
        ready = vm.wait_log("[GUI64] ready", timeout)
    except Exception:
        vm.close()
        raise
    return vm, mon, login_ok, ready


def minimize_all(vm, mon, tries=4):
    """Ctrl+Shift+W 清场（保底：桌面项在屏幕左侧，不能被任何窗口盖住）。返回命中的热键打点数。"""
    since = len(vm.log())
    for _ in range(tries):
        mon.key("ctrl-shift-w", wait=0.9)
        time.sleep(0.4)
    return len(re.findall(r"\[UI\] hotkey ctrl\+shift\+w minimize", vm.log()[since:]))


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(description="桌面图标「残影拖动」(GHOST64_DRAG) 验收")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 残影拖动在（kernel/desktopops64.h 的 GHOST64_DRAG 1）；"
                         "off = 单变量反向对照（GHOST64_DRAG 0）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="每次启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    exp_on = (args.expect == "on")
    print("=== ghost_drag_ev：桌面图标「残影拖动」验收（--expect %s）===" % args.expect)
    print("[ghost] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % host_load_pct())

    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[ghost] 系统盘：%s（%d B，只读产物，本脚本只写临时副本）" % (SYSDISK, os.path.getsize(SYSDISK)))
    tmp = tempfile.mkdtemp(prefix="vimtu64_ghost_")
    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        ok = bool(cond)
        state["ok"] = state["ok"] and ok
        checks.append((name, ok))
        print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  " + str(detail)) if detail else ""))
        return ok

    def forbid(tag, log):
        for bad in FORBIDDEN:
            check("%s：不得出现 %s" % (tag, bad), bad not in log)

    vm = None
    try:
        disk = os.path.join(tmp, "disk.img")
        shutil.copyfile(SYSDISK, disk)              # ★ 副本：绝不写脏共享产物
        s1 = os.path.join(tmp, "serial1.log")

        print("=== 阶段 1：boot（临时盘副本）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = boot_vm(qemu, disk, s1, "Vimtu64-ghost-1", args.timeout)
        check("boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, s1))
        if not ready:
            raise RuntimeError("boot 没进桌面（serial=%s）" % s1)
        m_init = dd.wait_re(vm, r"\[DESK64\] init items=(\d+) set=(\S+) recycle=(\d+)", 20)
        check("boot：默认桌面集合（[DESK64] init items=3 set=0,1,2| recycle=0）",
              m_init is not None and m_init.group(1) == "3" and m_init.group(2) == "0,1,2|"
              and m_init.group(3) == "0",
              m_init.group(0) if m_init else "（缺行）")
        vm.wait_log("[DESK64] item idx=2 ", 15)
        it = desk_items(vm)
        kinds = sorted(v[1] for v in it.values())
        check("boot：桌面 kinds = {0,1,2}（我的电脑/回收站/终端）", kinds == [0, 1, 2],
              "items=%s" % {k: v[1] for k, v in it.items()})

        myc = it.get("我的电脑")
        rec = it.get("回收站")
        term = it.get("终端")
        check("boot：我的电脑(24,24) / 回收站(24,108) / 终端(24,192) 三项坐标",
              myc is not None and myc[1] == 0 and (myc[2], myc[3]) == (24, 24)
              and rec is not None and (rec[2], rec[3]) == (24, 108)
              and term is not None and (term[2], term[3]) == (24, 192),
              "我的电脑=%s 回收站=%s 终端=%s" % (myc, rec, term))

        # ==================== 阶段 2：拖 kind=0（我的电脑）—— 按住不放的中途取证 ====================
        n_hot0 = minimize_all(vm, mon)                   # 保底清场（桌面图标在屏幕左侧，不能被窗口盖住）
        print("[ghost] 清场热键命中 %d 次" % n_hot0)
        print("=== 阶段 2：拖 我的电脑(kind=0) 到空白 (600,400) —— 拖动中途截屏 ===")
        sel_ok = click_select(vm, mon, myc)
        check("boot：单击选中 我的电脑（[UI] desktop icon select kind=0）", sel_ok)
        # 基线 P0：选中态，光标停在空白处（不落在任何图标格里）
        goto_abs(mon, EMPTY1[0], EMPTY1[1])
        time.sleep(1.0)
        p0_path = shot(mon, os.path.join(tmp, "p0_selected.ppm"))
        check("P0 基线截图（选中 我的电脑、光标在空白 (600,400)）", p0_path is not None,
              os.path.basename(p0_path) if p0_path else "（screendump 失败）")

        press_xy = press_on_icon(vm, mon, myc)
        check("boot：在 我的电脑 上按下左键（保持按下；[UI] desktop icon select kind=0）",
              press_xy is not None, "按下位置=%s" % (press_xy,))
        if press_xy is None:
            raise RuntimeError("按不到 我的电脑 图标（光标定位失败）")
        n_mid = len(vm.log())
        move_to(mon, press_xy, EMPTY1)             # 按住 -> 分轴移到空白
        time.sleep(1.0)
        mid_path = shot(mon, os.path.join(tmp, "mid_drag1.ppm"))
        seg_mid = vm.log()[n_mid:]

        # 原格 / 光标处（残影位置）两块矩形
        orect1 = (myc[2], myc[3], ICON_W, ICON_W)                        # (24,24,48,48)
        gx1 = myc[2] + (EMPTY1[0] - press_xy[0])
        gy1 = myc[3] + (EMPTY1[1] - press_xy[1])
        grect1 = (gx1, gy1, ICON_W, ICON_W)

        check("拖动中串口：[UI] icon drag idx=0 x=24 y=24（越过 5px 阈值）",
              "[UI] icon drag idx=0 x=24 y=24" in seg_mid,
              (re.search(r"\[UI\] icon drag[^\r\n]*", seg_mid) or [""])[0])
        check("拖动中串口：没有 [DESK64] snap / [DESK64] drag to recycle / [RECYCLE64] add（松手才提交）",
              ("[DESK64] snap" not in seg_mid and "[DESK64] drag to recycle" not in seg_mid
               and "[RECYCLE64] add" not in seg_mid),
              "snap=%s drag=%s add=%s"
              % ("[DESK64] snap" in seg_mid, "[DESK64] drag to recycle" in seg_mid,
                 "[RECYCLE64] add" in seg_mid))

        if exp_on:
            check("拖动中串口：[DESK64] ghost begin idx=0 x=24 y=24 body=moved=0（残影态）",
                  "[DESK64] ghost begin idx=0 x=24 y=24 body=moved=0" in seg_mid,
                  (re.search(r"\[DESK64\] ghost begin[^\r\n]*", seg_mid) or [""])[0])
            n_body, mx_body, err_body = diff_files(p0_path, mid_path, orect1)
            check("P-mid 本体像素：原格 %s 与按下后的选中态 diff == 0（本体留在原位）"
                  % (orect1,),
                  err_body == "" and n_body == 0,
                  "取样点差=%d 最大差=%d %s" % (n_body, mx_body, err_body))
            n_gh, mx_gh, err_gh = diff_files(p0_path, mid_path, grect1)
            check("P-mid 残影像素：光标处 %s 与基线 diff >= %d（残影画在光标处）"
                  % (grect1, GHOST_MIN_DIFF),
                  err_gh == "" and n_gh >= GHOST_MIN_DIFF,
                  "取样点差=%d 最大差=%d %s" % (n_gh, mx_gh, err_gh))
        else:
            check("拖动中串口：整份日志没有 [DESK64] ghost 行（GHOST64_DRAG 0 不打残影点）",
                  "[DESK64] ghost" not in vm.log(),
                  (re.search(r"\[DESK64\] ghost[^\r\n]*", vm.log()) or ["（没有该行）"])[0])
            n_body, mx_body, err_body = diff_files(p0_path, mid_path, orect1)
            check("P-mid 本体像素：原格 %s 与按下后的选中态 diff >= %d（本体跟着光标走了）"
                  % (orect1, BODY_GONE_MIN_DIFF),
                  err_body == "" and n_body >= BODY_GONE_MIN_DIFF,
                  "取样点差=%d 最大差=%d %s" % (n_body, mx_body, err_body))
            n_gh, mx_gh, err_gh = diff_files(p0_path, mid_path, grect1)
            check("P-mid 光标像素：光标处 %s 与基线 diff >= %d（本体画在光标处）"
                  % (grect1, GHOST_MIN_DIFF),
                  err_gh == "" and n_gh >= GHOST_MIN_DIFF,
                  "取样点差=%d 最大差=%d %s" % (n_gh, mx_gh, err_gh))

        # ---- 松手在回收站图标中心 (48,132) ----
        n_rel = len(vm.log())
        recc = (rec[2] + 24, rec[3] + 24)                 # (48,132)
        move_to(mon, EMPTY1, recc)
        time.sleep(0.6)
        mon.send("mouse_button 0", wait=1.0)
        time.sleep(0.5)
        seg_rel = vm.log()[n_rel:]
        exp_dx = recc[0] - press_xy[0]
        exp_dy = recc[1] - press_xy[1]
        m_end = dd.wait_re(vm, r"\[DESK64\] ghost end idx=0 dx=(-?\d+) dy=(-?\d+) commit=(\d+)", 12, n_rel)
        m_dr = dd.wait_re(vm, r"\[DESK64\] drag to recycle idx=(\d+) kind=(\d+) target=(\d+)", 12, n_rel)
        m_add = dd.wait_re(vm, r"\[RECYCLE64\] add kind=(\d+) name=(\S+) n=(\d+) desktop=(\d+) persisted=1",
                           12, n_rel)

        if exp_on:
            check("松手串口：[DESK64] ghost end idx=0 dx≈%d dy≈%d（±%d）commit=0" % (exp_dx, exp_dy, CURSOR_TOL),
                  m_end is not None and abs(int(m_end.group(1)) - exp_dx) <= CURSOR_TOL
                  and abs(int(m_end.group(2)) - exp_dy) <= CURSOR_TOL and m_end.group(3) == "0",
                  m_end.group(0) if m_end else "（缺行）")
            check("松手串口：[DESK64] drag to recycle idx=0 kind=0 target=1",
                  m_dr is not None and m_dr.group(1) == "0" and m_dr.group(2) == "0"
                  and m_dr.group(3) == "1",
                  m_dr.group(0) if m_dr else "（缺行）")
            check("松手串口：[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1",
                  m_add is not None and m_add.group(1) == "0" and m_add.group(2) == "我的电脑"
                  and m_add.group(3) == "1" and m_add.group(4) == "2",
                  m_add.group(0) if m_add else "（缺行）")
        else:
            check("松手串口：整份日志没有 [DESK64] ghost end 行（GHOST64_DRAG 0 不打）",
                  "[DESK64] ghost" not in vm.log(),
                  (re.search(r"\[DESK64\] ghost[^\r\n]*", vm.log()) or ["（没有该行）"])[0])
            check("松手串口：没有 [DESK64] drag to recycle / [RECYCLE64] add（kind=0 拖不进回收站）",
                  "[DESK64] drag to recycle" not in vm.log() and "[RECYCLE64] add" not in vm.log(),
                  "drag=%s add=%s" % ("[DESK64] drag to recycle" in vm.log(),
                                      "[RECYCLE64] add" in vm.log()))
            m_snap = dd.wait_re(vm, r"\[DESK64\] snap idx=0 to=24,24 grid=88x84 origin=24,24 avoid=1 group=1",
                                12, n_rel)
            check("松手串口：[DESK64] snap idx=0 to=24,24 grid=88x84 origin=24,24 avoid=1 group=1（回弹）",
                  m_snap is not None, m_snap.group(0) if m_snap else "（缺行）")
            m_cf = dd.wait_re(vm, r"\[CONF64\] icon 0 moved to 24,24", 12, n_rel)
            check("松手串口：[CONF64] icon 0 moved to 24,24（持久化位置没变）",
                  m_cf is not None, m_cf.group(0) if m_cf else "（缺行）")

        # ==================== 阶段 3：第二次拖 终端(kind=2) 到空白、原地松手（松手才提交） ====================
        print("=== 阶段 3：拖 终端(kind=2) 到空白 (600,400)（原地松手 -> snap + 持久化）===")
        it2 = desk_items(vm)
        term2 = it2.get("终端")
        check("boot：终端 仍在桌面 (24,192)", term2 is not None and term2[1] == 2
              and (term2[2], term2[3]) == (24, 192), "终端=%s" % (term2,))
        sel2 = click_select(vm, mon, term2)
        check("boot：单击选中 终端（[UI] desktop icon select kind=2）", sel2)
        goto_abs(mon, EMPTY1[0], EMPTY1[1])
        time.sleep(1.0)
        p0b_path = shot(mon, os.path.join(tmp, "p0b_selected.ppm"))
        check("P0b 基线截图（选中 终端、光标在空白 (600,400)）", p0b_path is not None,
              os.path.basename(p0b_path) if p0b_path else "（screendump 失败）")
        press2 = press_on_icon(vm, mon, term2)
        check("boot：在 终端 上按下左键（保持按下）", press2 is not None, "按下位置=%s" % (press2,))
        if press2 is None:
            raise RuntimeError("按不到 终端 图标")
        n_mid2 = len(vm.log())
        move_to(mon, press2, EMPTY1)
        time.sleep(1.0)
        mid2_path = shot(mon, os.path.join(tmp, "mid_drag2.ppm"))
        seg_mid2 = vm.log()[n_mid2:]
        orect2 = (term2[2], term2[3], ICON_W, ICON_W)                 # (24,192,48,48)
        gx2 = term2[2] + (EMPTY1[0] - press2[0])
        gy2 = term2[3] + (EMPTY1[1] - press2[1])
        grect2 = (gx2, gy2, ICON_W, ICON_W)

        if exp_on:
            n_b2, mx_b2, err_b2 = diff_files(p0b_path, mid2_path, orect2)
            check("P-mid2 本体像素：原格 %s 与按下后的选中态 diff == 0（本体留在原位）" % (orect2,),
                  err_b2 == "" and n_b2 == 0, "取样点差=%d 最大差=%d %s" % (n_b2, mx_b2, err_b2))
            n_g2, mx_g2, err_g2 = diff_files(p0b_path, mid2_path, grect2)
            check("P-mid2 残影像素：光标处 %s 与基线 diff >= %d（残影画在光标处）"
                  % (grect2, GHOST_MIN_DIFF),
                  err_g2 == "" and n_g2 >= GHOST_MIN_DIFF,
                  "取样点差=%d 最大差=%d %s" % (n_g2, mx_g2, err_g2))
        else:
            n_b2, mx_b2, err_b2 = diff_files(p0b_path, mid2_path, orect2)
            check("P-mid2 本体像素：原格 %s 与按下后的选中态 diff >= %d（本体跟着光标走了）"
                  % (orect2, BODY_GONE_MIN_DIFF),
                  err_b2 == "" and n_b2 >= BODY_GONE_MIN_DIFF,
                  "取样点差=%d 最大差=%d %s" % (n_b2, mx_b2, err_b2))
            check("拖动中串口：整份日志仍没有 [DESK64] ghost 行",
                  "[DESK64] ghost" not in vm.log(),
                  (re.search(r"\[DESK64\] ghost[^\r\n]*", vm.log()) or ["（没有该行）"])[0])

        n_rel2 = len(vm.log())
        time.sleep(0.6)
        mon.send("mouse_button 0", wait=1.0)              # 原地松手（光标在 (600,400)）
        time.sleep(0.5)
        exp_dx2 = EMPTY1[0] - press2[0]
        exp_dy2 = EMPTY1[1] - press2[1]
        m_snap2 = dd.wait_re(vm, r"\[DESK64\] snap idx=\d+ to=552,360 grid=88x84 origin=24,24 "
                                 r"avoid=0 group=1", 12, n_rel2)
        m_cf2 = dd.wait_re(vm, r"\[CONF64\] icon 2 moved to 552,360", 12, n_rel2)
        if exp_on:
            m_end2 = dd.wait_re(vm, r"\[DESK64\] ghost end idx=\d+ dx=(-?\d+) dy=(-?\d+) commit=1",
                                12, n_rel2)
            check("松手串口（普通落下）：[DESK64] ghost end idx=… dx≈%d dy≈%d（±%d）commit=1"
                  % (exp_dx2, exp_dy2, CURSOR_TOL),
                  m_end2 is not None and abs(int(m_end2.group(1)) - exp_dx2) <= CURSOR_TOL
                  and abs(int(m_end2.group(2)) - exp_dy2) <= CURSOR_TOL,
                  m_end2.group(0) if m_end2 else "（缺行）")
        check("松手串口（普通落下）：[DESK64] snap idx=… to=552,360 grid=88x84 origin=24,24 avoid=0 group=1",
              m_snap2 is not None, m_snap2.group(0) if m_snap2 else "（缺行）")
        check("松手串口（普通落下）：[CONF64] icon 2 moved to 552,360（松手才提交位置）",
              m_cf2 is not None, m_cf2.group(0) if m_cf2 else "（缺行）")

        # ==================== 阶段 4：双击回收站 -> 窗口 + P1 像素 ====================
        print("=== 阶段 4：双击回收站图标 -> 内核窗口（kind=0 虚拟项是否在窗口里）===")
        it3 = desk_items(vm)
        rec3 = it3.get("回收站")
        since = len(vm.log())
        opened = False
        if rec3 is not None and click_select(vm, mon, rec3):
            ex.double_click(mon)
            opened = vm.wait_log("[APP] recycle opened", 15, since)
        check("boot：双击回收站图标 -> 窗口打开（[APP] recycle opened）", opened)
        if exp_on:
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=1(?: vol=\d+)?", 20, since)
            check("boot[on]：窗口行来自虚拟项（[RECYCLE64] files why=open n=0 virt=1）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
            m_c = dd.wait_re(vm, r"\[RECYCLE64\] count n=1 desktop=2", 15, since)
            check("boot[on]：回收站计数（[RECYCLE64] count n=1 desktop=2）",
                  m_c is not None, m_c.group(0) if m_c else "（缺行）")
            m_r = dd.wait_re(vm, r"\[RECYCLE64\] row idx=0 x=(\d+) y=(\d+) w=(\d+) h=(\d+)", 15, since)
            check("boot[on]：虚拟行几何打点（[RECYCLE64] row idx=0 x= y= w= h=）",
                  m_r is not None, m_r.group(0) if m_r else "（缺行）")
            row_rect = tuple(int(m_r.group(i)) for i in (1, 2, 3, 4)) if m_r else None
            if row_rect is not None:
                p1, p1_path, p1_vals = pixel_dark(vm, mon, tmp, "p1", row_rect)
                check("P1 像素判据：row-0 矩形内暗像素 >= 40（kind=0 虚拟行真的画上屏）", p1 >= 40,
                      "行矩形=%s；暗像素=%d（帧 %s：%s）"
                      % (row_rect, p1, os.path.basename(p1_path) if p1_path else "-", p1_vals))
            else:
                check("P1 像素判据：row-0 矩形内暗像素 >= 40（kind=0 虚拟行真的画上屏）", False,
                      "（没有 [RECYCLE64] row idx=0 行，量不了）")
        else:
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=0(?: vol=\d+)?", 20, since)
            check("boot[off]：回收站没有虚拟项（[RECYCLE64] files why=open n=0 virt=0）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
            m_c = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=3", 15, since)
            check("boot[off]：回收站计数（[RECYCLE64] count n=0 desktop=3，桌面仍是 3 项）",
                  m_c is not None, m_c.group(0) if m_c else "（缺行）")
            n_rows = len(re.findall(r"\[RECYCLE64\] row idx=", vm.log()[since:]))
            check("boot[off]：没有 [RECYCLE64] row idx= 行（窗口里 0 行）", n_rows == 0,
                  "row 行数=%d" % n_rows)

        # ==================== 阶段 5：配置落盘 + 宿主独立解析 ====================
        print("=== 阶段 5：配置自动落盘 + 宿主独立解析 /store.a //store.b ===")
        check("boot：配置自动落盘（[CONF64] autosave ok keys= …，改动后 3 s 延迟）",
              vm.wait_log("[CONF64] autosave ok keys=", 45),
              "log=%d" % len(vm.log()))
        time.sleep(1.0)
        log1 = vm.log()
        vm.close()
        vm = None
        forbid("boot", log1)

        best, sizes = read_store_latest(disk)
        check("宿主：/store.a //store.b 至少一个 VSTORE64 槽有效（文件存在 + 头/载荷 CRC32 + kv 计数）",
              best is not None, "文件大小=%s" % sizes)
        kv = best["kv"] if best else {}
        want_set = "1,2|0" if exp_on else "0,1,2|"
        got_set = kv.get(STORE_KEY)
        # config64 只落**被改过**的键：OFF 模式下 ui.desktop.icons 一次都没被改（拖拽没进回收站、集合没变），
        # 槽里就**没有这个键** —— 缺键 = kernel/config64.cpp:137 的默认 "0,1,2|"（键在时仍必须等于默认）。
        ok_set = (got_set == want_set) if exp_on else (got_set is None or got_set == want_set)
        check("宿主：最新有效槽的 cfg.ui.desktop.icons == %r（按世代号取最新；OFF 缺键=默认）" % want_set,
              ok_set,
              "got=%r slot=%s gen=%s count=%s keys=%d"
              % (got_set, best["path"] if best else "-", best["gen"] if best else "-",
                 best["count"] if best else -1, len(kv)))
        check("宿主：松手才提交的位置落盘 cfg.icon.x2 == '552' 且 cfg.icon.y2 == '360'",
              kv.get("cfg.icon.x2") == "552" and kv.get("cfg.icon.y2") == "360",
              "cfg.icon.x2=%r cfg.icon.y2=%r" % (kv.get("cfg.icon.x2"), kv.get("cfg.icon.y2")))

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[ghost] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    npass = sum(1 for _, ok in checks if ok)
    total = len(checks)
    passed = bool(state["ok"]) and total > 0 and npass == total
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if passed else "FAIL", total, npass, total - npass))
    for nm, ok in checks:
        if not ok:
            print("  FAIL: %s" % nm)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
