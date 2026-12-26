#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/termeng_ev.py - 第五十一批「terminal64 本体切片 3/4：引擎 / 格网 / 回滚 / 排版」验收

被验对象（本批不切默认终端；探针不进系统卷、不进内核）：
  user/term/termeng.{h,c}  ring-3 终端文本引擎（逐式对齐 kernel/terminal64.cpp）：
    1) 格网 + SGR 16 色：te_cell_set / te_sgr_apply / te_attr_fg / kTermAnsi16（0xFFRRGGBB，逐值同内核）
    2) 行回绕 + 控制字符：te_putc 的「cur_c >= cols || row_px + adv > usable_w」回绕 / \\n / \\b / \\t(4 格)
    3) 滚动进历史环：te_scroll / te_newline（顶行 -> sb 环，TE_SB_LINES=64）
    4) 回滚视口：te_wheel（dz*TE_WHEEL_LINES=3，钳 [0, sb_count]）
    5) 排版 + reflow：te_layout_cols/rows、te_reflow（保留左上交集、其余清空、光标夹回界内）
    6) 行流绘制：te_line + te_draw 的「历史环 + 活网格」拼法 + 光标块（sb_off == 0 才画）
  单变量反向对照开关 = user/term/termeng64.h 的 TERM_ENGINE_64（scratch/termeng_line.py on|off；
  纯用户态开关，只影响 build64/termeng 探针 -> 改完只需重编探针；内核 / shell / sysdisk 都不看它）。

探针（user/term/termmain.c -> build64/termeng；不进系统卷、不进内核，<= 64 KiB）：
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/termeng", data, mode=0o755)
  （经 vol_alias 落到卷内 /usr/bin/termeng）。启动 = 桌面终端敲 `elfrun bg /bin/termeng`
  （敲完立刻按一次 ctrl-shift-w：探针先睡 6000 tick-ms，终端在这窗口内最小化 -> 探针窗口可见）。

探针相位机（窗口 720x420，decor "终端引擎 3/4"；客户区从 y=25 起；屏幕坐标 = geom + surface 坐标）：
  排版算式（与引擎同源）：cols = (720-4)/8 = 89；rows = ((420-25)-4)/20 = 19；usable_w = 716
  ★ 时序：每个相位的 [TENG] 行都在 te_draw + te_submit **之后**打印（看到行 = 画面已提交；te_draw
    是逐字符 ABI 34，19 行要 >1 s）；打完一律 vimtu64_sleep_ms(8000)（含 down）。
  sleep 6000 -> [TENG] geom q= x= y= w=720 h=420
  -> [TENG] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716
  -> [TENG] phase=grid cur=3,8 hist=0    : 4 行 + SGR 绿/红/亮蓝/加粗黄 + 光标块        -> sleep 8000
  -> [TENG] phase=wrap ascii=1,31 cjk=1,6 tab=0,5 bs=0,2 : W×95 + 汉×50 上屏          -> sleep 8000
  -> [TENG] phase=scroll hist=7 rows=19 cur=18,0 : L00..L24 共 25 行 -> 活网格 L07..L24（18 行）+ 历史 7 行 + 光标 row18 -> sleep 8000
  -> [TENG] phase=hist off=6 hist=7 rows=19 + scroll off=6 … dz=1 (up) : 回滚视口       -> sleep 8000
  -> [TENG] scroll off=0 hist=7 rows=19 dz=1 (down) : 回到底部（与 scroll 相位同画面）   -> sleep 8000
  -> [TENG] phase=reflow cols=56 rows=10 hist=7 : reflow（保留左上交集）                 -> sleep 8000
  -> [TENG] done=0 退出（随后 [PROC64] exit pid=<n> code=0）。

===================== --expect on 的判据 =====================
  夹具：build64/termeng <= 65536 B；注入临时盘副本的 /bin/termeng（mode 0755；落点 /usr/bin/termeng）；
        boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）；C: = 系统卷；
        [DESK64] item 我的电脑/回收站/终端 在默认位 (24,24)/(24,108)/(24,192)；打开终端（[APP] term opened）。
  启动：`[ELF64] load path=/bin/termeng … via=execve` + `[TENG] ver=1 pid=<n>` + ctrl-shift-w 热键打点。
  geom：`[TENG] geom q=0 x=<n> y=<n> w=720 h=420`（w/h 必须等于 720/420）。
  引擎几何（on）：`[TENG] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716`
        （= 排版算式 (720-4)/8=89 · ((420-25)-4)/20=19 · 720-4=716；逐值 = TE_STRIDE / TE_SB_LINES / TE_CELL_H / TE_HALF_W）
  grid（on）：串口 `phase=grid cur=3,8 hist=0`（4 行后光标在 row3 col8 = "cursor->" 8 字符之后）；
    * 行 0..3 行带各有墨；行 5 起（y >= 135 取样带）无墨（maxv <= 24）；
    * 行 0 的绿（SGR 32 "[ OK ]"）>= 30、行 2 的红（SGR 31 "red"）>= 15、
      亮蓝（SGR 94 "brightblue"）>= 40、加粗黄（SGR 1;33 -> idx 11 亮黄）>= 40；行 0..3 的白（默认前景）>= 200；
    * 光标块 (68, 89, 8, 20) 是绿（TE_CUR = 0xFF00C000）—— 像素证据「cur=3,8」。
  wrap（on）：串口 `phase=wrap ascii=1,31 cjk=1,6 tab=0,5 bs=0,2`（纯算数：120×'A' -> row1 col31；
        50×'汉' -> row1 col6；"a<TAB>b" -> col5；"XY<BS>Z" -> col2）；
    * 行 0 墨 >= 300 且最右有墨列 >= 700（89 × 'W' = 712px 铺满整行 = 像素宽 716 的回绕）；
      行 1 墨 >= 30 且最右有墨列 <= 60（只 6 × 'W'）；
    * 行 2 墨 >= 800（44 × '汉'）、行 3 墨 >= 60（6 × '汉'）；行 4 起（y >= 115 取样带）无墨；
    * 光标块 (100, 89, 8, 20) 是绿 —— 像素证据「cur=3,6」（6 × 16px = 96 -> x = 4+96 = 100）。
  scroll（on）：串口 `phase=scroll hist=7 rows=19 cur=18,0`（25 行 = 活网格 L07..L24 共 18 行 + 7 行滚进历史 + 光标 row18）；
    * 行 0 / 行 17 各有墨 >= 60；右侧空区 (200, 29, 516, 380) 无墨（每行 22 字符 = 176px -> 到 x=180 为止）；
    * 光标块 (4, 389, 8, 20) 是绿（sb_off=0 才画光标）。
  hist（on）：串口 `phase=hist off=6 hist=7 rows=19` + `scroll off=6 hist=7 rows=19 dz=1 (up)`；
    * 行 0..18 都各有墨 >= 60（off=6 -> 历史 L01..L06 + 活网格 L07..L19 共 19 行）；
      与 scroll 帧 diff（行 0..17 带）>= 100（视口上滚 6 行：L01.. 而非 L07..）；
    * 看历史时不画光标：整窗绿色像素 <= 5（sb_off != 0 -> te_draw 不画光标块）。
  down（on）：串口 `scroll off=0 hist=7 rows=19 dz=1 (down)`；
    * 行 0..17 各有墨 >= 60（L07..L24 共 18 行）；行 18 只有光标块（墨 <= 200 且绿 >= 100）；
    * 光标块 (4, 389, 8, 20) 又是绿；与 hist 帧 diff >= 100；与 scroll 帧 diff <= 20（同一画面）。
  reflow（on）：串口 `phase=reflow cols=56 rows=10 hist=7`；
    * 行 0..9 各 >= 60 墨；下半窗（y >= 235 取样带）无墨（rows 19 -> 10 真的裁掉了下半）；
    * 光标块 (4, 209, 8, 20) 是绿（cur_r 18 -> 9 的像素证据）。
  收尾：`[TENG] done=0`；`[PROC64] exit pid=<探针 pid> code=0`；
        `[ELF64] run cmd path=/bin/termeng rc=0 via=proc pid=<n> code=0`；
        forbid（PANIC / TRIPLE FAULT / `[SYSCALL] enosys nr=34` / `[TENG] FAILED`）。

===================== --expect off 的判据（TERM_ENGINE_64 0）=====================
  探针照常起（同样注入 / 装载 / 热键 / geom），但**只撤本批引擎**（整批回退）：
    * 串口 `[TENG] engine=0`（没有 cols= / rows= / stride= / sb_lines= / cell_h= / half= / usable= 字段）；
    * `[TENG] phase=off`，且**没有** phase=grid / phase=wrap / phase=scroll / phase=hist / phase=reflow / `scroll off=`；
    * 像素：一帧兜底文字（"TERM_ENGINE_64=0  (ring-3 terminal engine OFF)" 44 ASCII × 8px = 352px）：
      白墨 >= 200、饱和色（绿/红/蓝/黄）<= 5、下方（y >= 95 取样带）无墨；
    * 收尾与 forbid 同 on。

用法：py -3 tests/termeng_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/termeng）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
"""
import argparse
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
ROOT = os.path.dirname(HERE)
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

import explorer_prep_ev as ep          # noqa: E402  Vm / boot_vm / type_cmd / open_terminal / pick_line
import ghost_drag_ev as gd             # noqa: E402  shot / diff_files / read_ppm / sample / dist
import proc64_test as p64              # noqa: E402  find_qemu

SECTOR = 512
PART_MAIN_LBA = ep.PART_MAIN_LBA
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
TERMENG = os.path.join(ROOT, "build64", "termeng")
PROBE_GUEST_PATH = "/bin/termeng"
PROBE_MAX_BYTES = 65536

# ---- 版面（与 user/term/termeng.h + user/term/termmain.c 逐值一致：surface 坐标；屏幕 = geom + surface）----
TE_W, TE_H, TE_DECO = 720, 420, 25
TE_PAD_X, TE_PAD_Y = 4, 4
TE_CELL_H, TE_HALF_W = 20, 8
COLS, ROWS, USABLE = 89, 19, 716
TE_STRIDE, TE_SB_LINES = 96, 64
TE_CUR_G = 192                          # TE_CUR = 0xFF00C000 -> (0, 192, 0)

FORBIDDEN = ("PANIC", "TRIPLE FAULT", "[SYSCALL] enosys nr=34", "[TENG] FAILED")

RX_VER = re.compile(r"\[TENG\] ver=1 pid=(\d+)")
RX_GEOM = re.compile(r"\[TENG\] geom q=(-?\d+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+)")
RX_ENG = re.compile(r"\[TENG\] engine=(\d+)(?: cols=(\d+) rows=(\d+) stride=(\d+) sb_lines=(\d+)"
                    r" cell_h=(\d+) half=(\d+) usable=(\d+))?")
RX_GRID = re.compile(r"\[TENG\] phase=grid cur=(-?\d+),(-?\d+) hist=(\d+)")
RX_WRAP = re.compile(r"\[TENG\] phase=wrap ascii=(-?\d+),(-?\d+) cjk=(-?\d+),(-?\d+)"
                     r" tab=(-?\d+),(-?\d+) bs=(-?\d+),(-?\d+)")
RX_SCROLL = re.compile(r"\[TENG\] phase=scroll hist=(\d+) rows=(\d+) cur=(-?\d+),(-?\d+)")
RX_HIST = re.compile(r"\[TENG\] phase=hist off=(\d+) hist=(\d+) rows=(\d+)")
RX_UP = re.compile(r"\[TENG\] scroll off=(\d+) hist=(\d+) rows=(\d+) dz=(\d+) \(up\)")
RX_DOWN = re.compile(r"\[TENG\] scroll off=(\d+) hist=(\d+) rows=(\d+) dz=(\d+) \(down\)")
RX_REFLOW = re.compile(r"\[TENG\] phase=reflow cols=(\d+) rows=(\d+) hist=(\d+)")
HOTKEY_LINE = r"\[UI\] hotkey ctrl\+shift\+w minimize"


# ================================================================ 几何 / 取样（surface 坐标）
def row_ty(r):
    """行 r 的文字起点 y（surface 坐标）：TE_DECO + TE_PAD_Y + r*TE_CELL_H = 29 + 20*r。"""
    return TE_DECO + TE_PAD_Y + r * TE_CELL_H


def band(r, y_off=0, h=TE_CELL_H, x=TE_PAD_X, w=TE_W - TE_PAD_X - 4):
    """行 r 的行带（surface 坐标）：默认 = 该行 20px 行高 [ty, ty+20)，x 4..715。
    ★ 右缘只到 715：合成器在窗口边画 1px 亮线（surface x=719 / y=419 实测 rgb(85,87,90)），
      w=716 会把那条边框线算进「有墨」与「最右有墨列」。"""
    return (x, row_ty(r) + y_off, w, h)


def core(r):
    """行 r 的干净行带 (4, ty+4, 712, 16)：跳过上一行光栅的底部 4 px 余量（utk_text 光栅高 24、行高 20）。"""
    return band(r, y_off=4, h=TE_CELL_H - 4)


def below(r, x=8, w=700):
    """从行 r 的 y+6 起直到窗底（跳过上一行字形的底部余量，两侧各让 4px）-> 用于「下面无墨」。"""
    y0 = row_ty(r) + 6
    return (x, y0, w, TE_H - 8 - y0)


def cur_rect(r, c_px, adv=TE_HALF_W):
    """光标块矩形（surface 坐标）：x = TE_PAD_X + 该行前 c 个码点的像素宽（同 te_row_px 口径）。"""
    return (TE_PAD_X + c_px, row_ty(r), adv, TE_CELL_H)


def s2a(geom, rect):
    """surface 矩形 -> 屏幕绝对矩形（屏幕坐标 = geom + surface 坐标）。"""
    return (geom[0] + rect[0], geom[1] + rect[1], rect[2], rect[3])


def s2p(geom, sx, sy):
    """surface 点 -> 屏幕绝对点。"""
    return (geom[0] + sx, geom[1] + sy)


# ================================================================ 夹具：注入探针到临时盘副本
def inject_probe(disk_path):
    """把 build64/termeng 注入**临时盘副本**的主分区卷内 /bin/termeng（mode 0755）。"""
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        TP = ep.load_mod("tccpack_p2", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[teng] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(TERMENG, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[teng] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[teng] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/termeng，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[teng] 注入失败：%s" % e)
        return False


def wait_re(vm, rx, timeout, since=0, poll=0.1):
    """轮询等串口里出现正则 rx（QEMU 退了立刻结束）。返回 match 或 None。"""
    crx = re.compile(rx) if isinstance(rx, str) else rx
    dl = time.time() + timeout
    while True:
        m = crx.search(vm.log()[since:])
        if m is not None:
            return m
        if vm.proc.poll() is not None or time.time() > dl:
            return None
        time.sleep(poll)


# ================================================================ 像素
def load_frame(path):
    w, h, px = gd.read_ppm(path)
    return (w, h, px)


def rgb_at(frame, x, y):
    return gd.sample(frame[2], frame[0], x, y)


def dist3(a, b):
    return gd.dist(a, b)


def scan(frame, rect):
    """扫 rect（屏幕绝对坐标）：返回 dict ink/white/green/red/blue/yellow/sat/maxv。

    口径（黑底亮墨）：
      ink    = max(r,g,b) >= 60
      sat    = max-min >= 40（彩色像素）
      white  = min(r,g,b) >= 110
      green  = g >= 80 且 g >= r+40 且 g >= b+40（SGR 32 = 0xFF00AA00 / 光标 0xFF00C000）
      red    = r >= 80 且 r >= g+40 且 r >= b+40（SGR 31 = 0xFFAA0000）
      blue   = b >= 100 且 b >= r+40 且 b >= g+40（SGR 94 -> idx 12 = 0xFF5555FF）
      yellow = r,g >= 110 且 r,g >= b+50（SGR 1;33 -> bold+idx3 = idx 11 = 0xFFFFFF55）
    """
    w, h, px = frame
    x0, y0, rw, rh = rect
    x0 = max(0, x0)
    y0 = max(0, y0)
    x1 = min(w, x0 + rw)
    y1 = min(h, y0 + rh)
    n_ink = n_white = n_green = n_red = n_blue = n_yellow = n_sat = 0
    maxv = 0
    for yy in range(y0, y1):
        row = yy * w
        for xx in range(x0, x1):
            o = (row + xx) * 3
            r = px[o]
            g = px[o + 1]
            b = px[o + 2]
            mx = r if r > g else g
            if b > mx:
                mx = b
            if mx > maxv:
                maxv = mx
            mn = r if r < g else g
            if b < mn:
                mn = b
            if mx >= 60:
                n_ink += 1
            if mx - mn >= 40:
                n_sat += 1
                if g >= 80 and g >= r + 40 and g >= b + 40:
                    n_green += 1
                elif r >= 80 and r >= g + 40 and r >= b + 40:
                    n_red += 1
                elif b >= 100 and b >= r + 40 and b >= g + 40:
                    n_blue += 1
                elif r >= 110 and g >= 110 and r >= b + 50 and g >= b + 50:
                    n_yellow += 1
            if mn >= 110:
                n_white += 1
    return {"ink": n_ink, "white": n_white, "green": n_green, "red": n_red,
            "blue": n_blue, "yellow": n_yellow, "sat": n_sat, "maxv": maxv}


def ink_cols(frame, rect, thr=60):
    """rect 内「有墨」的最左/最右列（相对 rect 左缘）与墨点数；没有墨时 first/last = -1。"""
    w, h, px = frame
    x0, y0, rw, rh = rect
    x0 = max(0, x0)
    y0 = max(0, y0)
    x1 = min(w, x0 + rw)
    y1 = min(h, y0 + rh)
    n = 0
    first = -1
    last = -1
    for yy in range(y0, y1):
        row = yy * w
        for xx in range(x0, x1):
            o = (row + xx) * 3
            if px[o] >= thr or px[o + 1] >= thr or px[o + 2] >= thr:
                n += 1
                c = xx - x0
                if first < 0 or c < first:
                    first = c
                if c > last:
                    last = c
    return n, first, last


def shot_phase(mon, path, settle=0.9):
    """相位打点后等 settle 秒再截（连拍第二张更稳：重绘/合成有延迟时第一张可能是上一帧）。"""
    time.sleep(settle)
    gd.shot(mon, path + ".a.ppm")
    time.sleep(0.35)
    return gd.shot(mon, path)


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(
        description="第五十一批：terminal64 本体切片 3/4（ring-3 终端文本引擎：引擎/格网/回滚/排版）验收")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 引擎打开（user/term/termeng64.h 的 TERM_ENGINE_64 1）；"
                         "off = 单变量反向对照（TERM_ENGINE_64 0：只撤本批引擎）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    exp_on = (args.expect == "on")
    print("=== termeng_ev：第五十一批「terminal64 本体切片 3/4：引擎 / 格网 / 回滚 / 排版」验收（--expect %s）==="
          % args.expect)
    print("[teng] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % ep.host_load_pct())

    if not os.path.isfile(TERMENG):
        print("[teng] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/term/termeng.c + user/term/termmain.c "
              "-> build64/termeng；不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）"
              % (TERMENG, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[teng] 探针：%s（%d B）；系统盘：%s" % (TERMENG, os.path.getsize(TERMENG), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_teng_")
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
            check("%s：不得出现 %s" % (tag, bad), bad not in log, "count=%d" % log.count(bad))

    vm = None
    try:
        # ==================== 阶段 0：夹具（一块临时盘副本 + 注入 termeng）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 termeng）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)
        print("[teng] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        sz = os.path.getsize(TERMENG)
        check("夹具：build64/termeng <= %d B（64 KiB 老装载区上限；%d B）" % (PROBE_MAX_BYTES, sz),
              sz <= PROBE_MAX_BYTES)
        inj_ok = inject_probe(disk0)
        check("夹具：build64/termeng 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/termeng）" % PROBE_GUEST_PATH,
              inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = ep.boot_vm(qemu, [disk0], serial, "Vimtu64-termeng", args.timeout)
        check("boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, serial))
        if not ready:
            raise RuntimeError("boot 没进桌面（serial=%s）" % serial)
        log0 = vm.log()
        rx_c = r"\[DRV64\] letter=C: disk=0 part=2 fs=VimtuFS2"
        check("boot：C: = 系统卷（[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2）",
              re.search(rx_c, log0) is not None, ep.pick_line(log0, rx_c))
        vm.wait_log("[DESK64] init", 20)
        items = {}
        t_end = time.time() + 12
        while time.time() < t_end:
            items = ep.desk_items(vm)
            kinds = set(v[1] for v in items.values())
            if 0 in kinds and 1 in kinds:
                break
            time.sleep(0.3)
        ok_items = (items.get("我的电脑", (0, -1, 0, 0))[1] == 0 and items.get("回收站", (0, -1, 0, 0))[1] == 1
                    and items.get("终端", (0, -1, 0, 0))[1] == 2
                    and items["我的电脑"][2:4] == (24, 24) and items["回收站"][2:4] == (24, 108)
                    and items["终端"][2:4] == (24, 192))
        check("boot：[DESK64] item 三项在默认位 我的电脑(24,24)/回收站(24,108)/终端(24,192)",
              ok_items, "items=%s" % {k: (v[1], v[2], v[3]) for k, v in items.items()})

        # ==================== 阶段 2：打开终端 ====================
        print("=== 阶段 2：打开终端（开始菜单 1 = 终端）===")
        term_ok = ep.open_terminal(vm, mon)
        check("boot：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_ok)
        if not term_ok:
            raise RuntimeError("终端没打开")

        # 把鼠标指针挪到屏幕左上角 (5,5)：合成器把指针画进帧缓冲（离开探针窗口区域）
        gd.goto_abs(mon, 5, 5)
        print("[teng] 指针已挪到 (5,5)")

        # ==================== 阶段 3：起探针（elfrun bg）+ 立刻 Ctrl+Shift+W ====================
        print("=== 阶段 3：终端敲 `elfrun bg /bin/termeng` 后立刻按一次 ctrl-shift-w ===")
        since = len(vm.log())
        ep.type_cmd(mon, "elfrun bg /bin/termeng")
        m_ver = wait_re(vm, RX_VER, 20, since, poll=0.08)
        mon.key("ctrl-shift-w", wait=0.9)
        m_hot = wait_re(vm, HOTKEY_LINE, 3, since, poll=0.08)
        m_ld = wait_re(vm, r"\[ELF64\] load path=/bin/termeng [^\r\n]*via=execve", 5, since, poll=0.08)
        check("%s：探针经 `elfrun bg` 装载（[ELF64] load path=/bin/termeng … via=execve）" % args.expect,
              m_ld is not None, m_ld.group(0) if m_ld else "（缺 [ELF64] load 行）")
        check("%s：探针启动（[TENG] ver=1 pid=<n>）" % args.expect, m_ver is not None,
              m_ver.group(0) if m_ver else "（缺 [TENG] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
        check("%s：按 ctrl-shift-w 最小化终端（[UI] hotkey ctrl+shift+w minimize）" % args.expect,
              m_hot is not None, m_hot.group(0) if m_hot else "（缺热键打点）")
        if m_ver is None:
            raise RuntimeError("探针没起来（[TENG] ver=1 没出现）")
        probe_pid = int(m_ver.group(1))
        print("[teng] 探针 pid=%d" % probe_pid)

        # ==================== 阶段 3b：geom（36 号 wl_surface_geom 读回装饰框）====================
        print("=== 阶段 3b：窗口几何（[TENG] geom q=0 x= y= w=720 h=420）===")
        m_geom = wait_re(vm, RX_GEOM, 60, since)
        geom = None
        if m_geom is not None:
            geom = (int(m_geom.group(2)), int(m_geom.group(3)), int(m_geom.group(4)), int(m_geom.group(5)))
        check("%s：probe 窗口几何 [TENG] geom q=0 w=720 h=420（x/y 由 wm 摆放）" % args.expect,
              m_geom is not None and m_geom.group(1) == "0" and geom[2] == TE_W and geom[3] == TE_H
              and geom[0] > 0 and geom[1] > 0,
              m_geom.group(0) if m_geom else "（缺 [TENG] geom 行）")
        if geom is None:
            raise RuntimeError("没有窗口几何，后面像素判据不成立")

        # ==================== 阶段 3c：引擎几何行（engine=1 + 7 个字段 / engine=0）====================
        print("=== 阶段 3c：引擎几何（[TENG] engine= …；on=1 cols=89 rows=19 … / off=0）===")
        m_eng = wait_re(vm, RX_ENG, 60, since)
        if exp_on:
            want = ("89", "19", str(TE_STRIDE), str(TE_SB_LINES), str(TE_CELL_H), str(TE_HALF_W), str(USABLE))
            check("on：[TENG] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716"
                  "（排版算式实测值）",
                  m_eng is not None and m_eng.group(1) == "1" and m_eng.groups()[1:] == want,
                  m_eng.group(0) if m_eng else "（缺 [TENG] engine 行）")
        else:
            check("off：[TENG] engine=0（没有 cols= / rows= / stride= / sb_lines= / cell_h= / half= / usable= 字段）",
                  m_eng is not None and m_eng.group(1) == "0" and all(g is None for g in m_eng.groups()[1:]),
                  m_eng.group(0) if m_eng else "（缺 [TENG] engine 行）")

        if exp_on:
            # ---------- 相位 1：grid ----------
            print("=== 阶段 4a：相位 grid（SGR 16 色 + 光标块）===")
            m_grid = wait_re(vm, RX_GRID, 60, since)
            check("on：相位 grid 串口 [TENG] phase=grid cur=3,8 hist=0",
                  m_grid is not None and m_grid.groups() == ("3", "8", "0"),
                  m_grid.group(0) if m_grid else "（缺 phase=grid 行）")
            p_grid = shot_phase(mon, os.path.join(tmp, "teng_grid.ppm"))
            check("on：相位 grid 截图（screendump -> P6 PPM）", p_grid is not None)
            if p_grid is None:
                raise RuntimeError("相位 grid 截图失败")
            f_grid = load_frame(p_grid)
            inks = [scan(f_grid, s2a(geom, band(r)))["ink"] for r in range(4)]
            check("on：grid 行 0..3 行带各有墨（%s 点）" % inks, min(inks) >= 20, "inks=%s" % inks)
            q = scan(f_grid, s2a(geom, below(5)))
            check("on：grid 行 5 起无墨（maxv %d <= 24；越限 %d 点）" % (q["maxv"], q["ink"]),
                  q["maxv"] <= 24, "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            c0 = scan(f_grid, s2a(geom, band(0)))
            c2 = scan(f_grid, s2a(geom, band(2)))
            c03 = scan(f_grid, s2a(geom, band(0, y_off=0, h=4 * TE_CELL_H)))
            check("on：grid 行 0 绿（SGR 32 \"[ OK ]\"）%d >= 30" % c0["green"],
                  c0["green"] >= 30, "green=%d sat=%d" % (c0["green"], c0["sat"]))
            check("on：grid 行 2 红（SGR 31 \"red\"）%d >= 15" % c2["red"], c2["red"] >= 15,
                  "red=%d" % c2["red"])
            check("on：grid 行 2 亮蓝（SGR 94 \"brightblue\" -> idx 12）%d >= 40" % c2["blue"],
                  c2["blue"] >= 40, "blue=%d" % c2["blue"])
            check("on：grid 行 2 加粗黄（SGR 1;33 -> bold+idx 3 = idx 11 亮黄）%d >= 40" % c2["yellow"],
                  c2["yellow"] >= 40, "yellow=%d" % c2["yellow"])
            check("on：grid 行 0..3 白（默认前景）%d >= 200" % c03["white"], c03["white"] >= 200,
                  "white=%d" % c03["white"])
            cur_pt = s2p(geom, *cur_rect(3, 8 * TE_HALF_W)[:2])
            cr = rgb_at(f_grid, cur_pt[0] + 4, cur_pt[1] + 10)
            check("on：grid 光标块 (68,89,8,20) 是绿 TE_CUR（点 %s rgb=%s；像素证据 cur=3,8）" % (cur_pt, cr),
                  cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))

            # ---------- 相位 2：wrap ----------
            print("=== 阶段 4b：相位 wrap（120×'A' / 50×'汉' / 制表 / 回退）===")
            m_wrap = wait_re(vm, RX_WRAP, 60, since)
            check("on：相位 wrap 串口 [TENG] phase=wrap ascii=1,31 cjk=1,6 tab=0,5 bs=0,2",
                  m_wrap is not None and m_wrap.groups() == ("1", "31", "1", "6", "0", "5", "0", "2"),
                  m_wrap.group(0) if m_wrap else "（缺 phase=wrap 行）")
            p_wrap = shot_phase(mon, os.path.join(tmp, "teng_wrap.ppm"))
            check("on：相位 wrap 截图（screendump -> P6 PPM）", p_wrap is not None)
            if p_wrap is None:
                raise RuntimeError("相位 wrap 截图失败")
            f_wrap = load_frame(p_wrap)
            w0 = scan(f_wrap, s2a(geom, core(0)))
            w1 = scan(f_wrap, s2a(geom, core(1)))
            w2 = scan(f_wrap, s2a(geom, core(2)))
            w3 = scan(f_wrap, s2a(geom, core(3)))
            check("on：wrap 行 0 墨 %d >= 300（89 × 'W' 铺满整行）" % w0["ink"], w0["ink"] >= 300,
                  "ink=%d" % w0["ink"])
            n0, _f0, l0 = ink_cols(f_wrap, s2a(geom, core(0)))
            check("on：wrap 行 0 最右有墨列 %d >= 700（行宽 716px -> 89 × 8px = 712）" % l0,
                  l0 >= 700, "last=%d n=%d" % (l0, n0))
            check("on：wrap 行 1 墨 %d >= 30（回绕后只 6 × 'W'）" % w1["ink"], w1["ink"] >= 30,
                  "ink=%d" % w1["ink"])
            n1, _f1, l1 = ink_cols(f_wrap, s2a(geom, core(1)))
            check("on：wrap 行 1 最右有墨列 %d <= 60（6 × 8px = 48 -> 到 x=52）" % l1,
                  0 <= l1 <= 60, "last=%d n=%d" % (l1, n1))
            check("on：wrap 行 2 墨 %d >= 800（44 × '汉' 宽字）" % w2["ink"], w2["ink"] >= 800,
                  "ink=%d" % w2["ink"])
            check("on：wrap 行 3 墨 %d >= 60（6 × '汉'）" % w3["ink"], w3["ink"] >= 60,
                  "ink=%d" % w3["ink"])
            q = scan(f_wrap, s2a(geom, below(4)))
            check("on：wrap 行 4 起无墨（maxv %d <= 24；越限 %d 点）" % (q["maxv"], q["ink"]),
                  q["maxv"] <= 24, "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            cur_pt = s2p(geom, *cur_rect(3, 6 * 16)[:2])
            cr = rgb_at(f_wrap, cur_pt[0] + 4, cur_pt[1] + 10)
            check("on：wrap 光标块 (100,89,8,20) 是绿 TE_CUR（点 %s rgb=%s；像素证据 cur=3,6）"
                  % (cur_pt, cr), cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))

            # ---------- 相位 3：scroll ----------
            print("=== 阶段 4c：相位 scroll（25 行 -> 7 行进历史环 + 18 行活网格）===")
            m_sc = wait_re(vm, RX_SCROLL, 60, since)
            check("on：相位 scroll 串口 [TENG] phase=scroll hist=7 rows=19 cur=18,0",
                  m_sc is not None and m_sc.groups() == ("7", "19", "18", "0"),
                  m_sc.group(0) if m_sc else "（缺 phase=scroll 行）")
            p_sc = shot_phase(mon, os.path.join(tmp, "teng_scroll.ppm"))
            check("on：相位 scroll 截图（screendump -> P6 PPM）", p_sc is not None)
            if p_sc is None:
                raise RuntimeError("相位 scroll 截图失败")
            f_sc = load_frame(p_sc)
            s0 = scan(f_sc, s2a(geom, core(0)))
            s17 = scan(f_sc, s2a(geom, core(17)))
            check("on：scroll 行 0 墨 %d >= 60 且行 17 墨 %d >= 60（18 行活网格铺到 row17）"
                  % (s0["ink"], s17["ink"]), s0["ink"] >= 60 and s17["ink"] >= 60,
                  "row0=%d row17=%d" % (s0["ink"], s17["ink"]))
            q = scan(f_sc, s2a(geom, (200, row_ty(0), 516, 380)))
            check("on：scroll 右侧空区 x>=200 无墨（maxv %d <= 24；每行 22 字符只到 x=180）" % q["maxv"],
                  q["maxv"] <= 24, "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            cur_pt = s2p(geom, *cur_rect(18, 0)[:2])
            cr = rgb_at(f_sc, cur_pt[0] + 4, cur_pt[1] + 10)
            check("on：scroll 光标块 (4,389,8,20) 是绿 TE_CUR（点 %s rgb=%s；像素证据 cur=18,0）"
                  % (cur_pt, cr), cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))

            # ---------- 相位 4：hist / scroll up ----------
            print("=== 阶段 4d：相位 hist（滚轮 +1 两格 -> off=6：看历史不画光标）===")
            m_hist = wait_re(vm, RX_HIST, 60, since)
            check("on：相位 hist 串口 [TENG] phase=hist off=6 hist=7 rows=19",
                  m_hist is not None and m_hist.groups() == ("6", "7", "19"),
                  m_hist.group(0) if m_hist else "（缺 phase=hist 行）")
            m_up = wait_re(vm, RX_UP, 20, since)
            check("on：滚轮上行串口 [TENG] scroll off=6 hist=7 rows=19 dz=1 (up)",
                  m_up is not None and m_up.groups() == ("6", "7", "19", "1"),
                  m_up.group(0) if m_up else "（缺 scroll (up) 行）")
            p_hist = shot_phase(mon, os.path.join(tmp, "teng_hist.ppm"))
            check("on：相位 hist 截图（screendump -> P6 PPM）", p_hist is not None)
            if p_hist is None:
                raise RuntimeError("相位 hist 截图失败")
            f_hist = load_frame(p_hist)
            h_inks = [scan(f_hist, s2a(geom, core(r)))["ink"] for r in range(19)]
            check("on：hist 行 0..18 都各有墨（最小 %d >= 60；off=6 -> 历史 L01..L06 + 活网格 L07..L19 共 19 行）"
                  % min(h_inks), min(h_inks) >= 60, "min=%d inks=%s" % (min(h_inks), h_inks))
            n_d, _fd, _ld = gd.diff_files(p_hist, p_sc, s2a(geom, (4, row_ty(0), 300, 18 * TE_CELL_H)))[:3]
            check("on：hist 帧 vs scroll 帧 diff %d >= 100（上滚 6 行换的是内容：L01.. 而非 L07..）" % n_d,
                  n_d >= 100, "n=%d" % n_d)
            hq = scan(f_hist, s2a(geom, (8, row_ty(0), 700, TE_H - 8 - row_ty(0))))
            check("on：hist 帧整窗无绿（绿像素 %d <= 5；sb_off != 0 看历史不画光标）" % hq["green"],
                  hq["green"] <= 5, "green=%d" % hq["green"])

            # ---------- 相位 4b：scroll down（off=0：视口回底部）----------
            print("=== 阶段 4e：滚轮 -1 两格 -> off=0（视口回底部）===")
            m_dn = wait_re(vm, RX_DOWN, 20, since)
            check("on：滚轮下行串口 [TENG] scroll off=0 hist=7 rows=19 dz=1 (down)",
                  m_dn is not None and m_dn.groups() == ("0", "7", "19", "1"),
                  m_dn.group(0) if m_dn else "（缺 scroll (down) 行）")
            p_down = shot_phase(mon, os.path.join(tmp, "teng_down.ppm"))
            check("on：相位 down 截图（screendump -> P6 PPM）", p_down is not None)

            # ---------- 相位 5：reflow ----------
            print("=== 阶段 4f：相位 reflow（cols 89->56、rows 19->10）===")
            m_rf = wait_re(vm, RX_REFLOW, 20, since)
            check("on：相位 reflow 串口 [TENG] phase=reflow cols=56 rows=10 hist=7",
                  m_rf is not None and m_rf.groups() == ("56", "10", "7"),
                  m_rf.group(0) if m_rf else "（缺 phase=reflow 行）")
            p_rf = shot_phase(mon, os.path.join(tmp, "teng_reflow.ppm"))
            check("on：相位 reflow 截图（screendump -> P6 PPM）", p_rf is not None)
            if p_rf is None:
                raise RuntimeError("相位 reflow 截图失败")
            f_rf = load_frame(p_rf)

            # down 的像素判据（off=0：与 scroll 相位同一画面 = L07..L24 共 18 行 + 光标 row18）
            if p_down is not None:
                f_down = load_frame(p_down)
                d_inks = [scan(f_down, s2a(geom, core(r)))["ink"] for r in range(18)]
                check("on：down 行 0..17 各有墨（最小 %d >= 60；off=0 视口回底部：L07..L24 共 18 行）"
                      % min(d_inks), min(d_inks) >= 60, "min=%d" % min(d_inks))
                d18 = scan(f_down, s2a(geom, core(18)))
                check("on：down 行 18 只有光标块（墨 %d <= 200 且绿 %d >= 100：第 19 行没有文字）"
                      % (d18["ink"], d18["green"]),
                      d18["ink"] <= 200 and d18["green"] >= 100,
                      "ink=%d green=%d" % (d18["ink"], d18["green"]))
                cur_pt = s2p(geom, *cur_rect(18, 0)[:2])
                cr = rgb_at(f_down, cur_pt[0] + 4, cur_pt[1] + 10)
                check("on：down 光标块 (4,389,8,20) 又是绿 TE_CUR（点 %s rgb=%s）" % (cur_pt, cr),
                      cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))
                n_hd, _fh, _lh = gd.diff_files(p_down, p_hist,
                                              s2a(geom, (4, row_ty(0), 300, 18 * TE_CELL_H)))[:3]
                check("on：down 帧 vs hist 帧 diff %d >= 100（视口回底部）" % n_hd, n_hd >= 100,
                      "n=%d" % n_hd)
                n_ds, _fds, _lds = gd.diff_files(p_down, p_sc,
                                                s2a(geom, (4, row_ty(0), 712, 19 * TE_CELL_H)))[:3]
                check("on：down 帧 == scroll 帧（diff %d <= 20；off=0 回到底部是同一画面）" % n_ds,
                      n_ds <= 20, "n=%d" % n_ds)
            else:
                check("on：down 像素判据（缺截图）", False, "p_down=None")

            rf_inks = [scan(f_rf, s2a(geom, core(r)))["ink"] for r in range(10)]
            check("on：reflow 行 0..9 各有墨（最小 %d >= 60）" % min(rf_inks), min(rf_inks) >= 60,
                  "inks=%s" % rf_inks)
            q = scan(f_rf, s2a(geom, below(10)))
            check("on：reflow 下半窗无墨（maxv %d <= 24；rows 19->10 真裁掉）" % q["maxv"],
                  q["maxv"] <= 24, "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            cur_pt = s2p(geom, *cur_rect(9, 0)[:2])
            cr = rgb_at(f_rf, cur_pt[0] + 4, cur_pt[1] + 10)
            check("on：reflow 光标块 (4,209,8,20) 是绿 TE_CUR（点 %s rgb=%s；像素证据 cur_r 18->9）"
                  % (cur_pt, cr), cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))

            # ---------- 收尾 ----------
            print("=== 阶段 6：收尾（[TENG] done=0 / [PROC64] exit / [ELF64] run cmd）===")
            m_done = wait_re(vm, r"\[TENG\] done=0\b", 60, since)
            check("on：探针收尾 [TENG] done=0", m_done is not None,
                  m_done.group(0) if m_done else "（缺 [TENG] done=0 行）")

        else:
            # ==================== off：单变量反向对照 ====================
            print("=== 阶段 4（off）：只撤本批引擎 —— [TENG] phase=off 一帧兜底文字 ===")
            m_off = wait_re(vm, r"\[TENG\] phase=off\b", 60, since)
            check("off：探针到相位 [TENG] phase=off", m_off is not None,
                  m_off.group(0) if m_off else "（缺 phase=off 行）")
            p_off = shot_phase(mon, os.path.join(tmp, "teng_off.ppm"))
            check("off：相位 off 截图（screendump -> P6 PPM）", p_off is not None)
            if p_off is None:
                raise RuntimeError("相位 off 截图失败")
            f_off = load_frame(p_off)
            oq = scan(f_off, s2a(geom, band(0, y_off=0, h=TE_H - TE_DECO - TE_PAD_Y - 10)))
            check("off：兜底文字白墨 %d >= 200（\"TERM_ENGINE_64=0  (ring-3 terminal engine OFF)\" 44 ASCII）"
                  % oq["white"], oq["white"] >= 200, "white=%d" % oq["white"])
            check("off：整窗饱和色（绿/红/蓝/黄）%d <= 5（没有引擎的 SGR 着色与光标块）"
                  % (oq["green"] + oq["red"] + oq["blue"] + oq["yellow"]),
                  (oq["green"] + oq["red"] + oq["blue"] + oq["yellow"]) <= 5,
                  "green=%d red=%d blue=%d yellow=%d"
                  % (oq["green"], oq["red"], oq["blue"], oq["yellow"]))
            q = scan(f_off, s2a(geom, below(3)))
            check("off：下方（y >= 95 取样带）无墨（maxv %d <= 24）" % q["maxv"], q["maxv"] <= 24,
                  "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            lg = vm.log()[since:]
            check("off：没有引擎相位行（phase=grid / phase=wrap / phase=scroll / phase=hist / phase=reflow）",
                  all(x not in lg for x in ("[TENG] phase=grid", "[TENG] phase=wrap", "[TENG] phase=scroll",
                                            "[TENG] phase=hist", "[TENG] phase=reflow")),
                  "hits=%s" % [x for x in ("phase=grid", "phase=wrap", "phase=scroll", "phase=hist",
                                           "phase=reflow") if ("[TENG] " + x) in lg])
            check("off：没有 [TENG] scroll off= 行（回滚走引擎，被整批撤掉）",
                  "[TENG] scroll off=" not in lg, "count=%d" % lg.count("[TENG] scroll off="))
            check("off：整份日志没有 [TENG] engine=1 行", "[TENG] engine=1" not in vm.log())
            m_done = wait_re(vm, r"\[TENG\] done=0\b", 60, since)
            check("off：探针收尾 [TENG] done=0", m_done is not None,
                  m_done.group(0) if m_done else "（缺 [TENG] done=0 行）")

        # ==================== 阶段 6b：真退场见证 ====================
        m_exit = wait_re(vm, r"\[PROC64\] exit pid=%d code=0[^\r\n]*" % probe_pid, 30, since)
        check("%s：探针真退场 [PROC64] exit pid=%d code=0（elfrun bg 装载即返回，退出看这条）"
              % (args.expect, probe_pid), m_exit is not None,
              m_exit.group(0) if m_exit else "（缺 pid=%d 的 [PROC64] exit 行）" % probe_pid)
        m_term = wait_re(vm, r"\[ELF64\] run cmd path=/bin/termeng rc=0 via=proc pid=\d+ code=0[^\r\n]*",
                         40, since)
        check("%s：elfrun bg 装载见证 [ELF64] run cmd path=/bin/termeng rc=0 via=proc pid=<n> code=0"
              % args.expect, m_term is not None,
              m_term.group(0) if m_term else "（缺 [ELF64] run cmd 行）")

        # ==================== 阶段 7：杀 VM + 禁止项 ====================
        log = vm.log()
        vm.close()
        vm = None
        forbid(args.expect, log)

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
        try:
            lg = vm.log() if vm is not None else ""
            for rx in (r"\[TENG\][^\r\n]*", r"\[ELF64\][^\r\n]*", r"\[WM\][^\r\n]*",
                       r"\[SYSCALL\] (?:deny|enosys)[^\r\n]*"):
                hits = re.findall(rx, lg)
                if hits:
                    print("  [诊断] /%s/ 最后 3 条：%s" % (rx, hits[-3:]))
        except Exception:                                           # noqa: BLE001
            pass
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[teng] --keep：保留临时目录 %s" % tmp)
        else:
            try:
                shutil.rmtree(tmp, ignore_errors=True)
            except Exception:       # noqa: BLE001
                pass

    ok_n = sum(1 for _, o in checks if o)
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if (state["ok"] and checks) else "FAIL", len(checks), ok_n, len(checks) - ok_n))
    for name, ok in checks:
        if not ok:
            print("  FAIL: %s" % name)
    return 0 if (state["ok"] and checks) else 1


if __name__ == "__main__":
    sys.exit(main())
