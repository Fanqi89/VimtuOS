#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/termwin_ev.py - 第五十二批「terminal64 本体切片 4/4 第一切片：窗口表面 + 键盘回调 + 自持 shell 会话」验收

被验对象（本批不切默认终端；探针不进系统卷、不进内核）：
  user/term/termwin.c  ring-3 终端窗口探针（-> build64/termwin，<= 64 KiB 老装载区上限）：
    1) 窗口表面：wl surface 720×420 + decor「终端 - vimtu64」+ set_app "terminal"
    2) 键盘回调：wl_display_dispatch 收 seat 事件（V64_EV_KEY_DOWN，code = ASCII/控制码）
    3) 自持会话：pipe×2 + fork + dup2(p2c[0],0)/dup2(c2p[1],1) + execve("/bin/shell.bin")；父：非阻塞读
       shell stdout -> 3/4 引擎 te_putc -> 整窗重画 + write(1, ob, r) 镜像串口；键入字节写回 shell stdin（\\r 折 \\n）
    4) 渲染 = 第五十一批的 user/term/termeng.{h,c} 引擎 + user/lib/utk（ABI 34 text_raster，face2 em16）
  单变量反向对照开关 = user/term/termwin64.h 的 TERM_WIN_64（1 出厂 / 0 只撤本批这一处；纯用户态，只影响
  build64/termwin；内核 / shell / sysdisk 都不看它）。

夹具注入方式（探针不进系统卷、不进内核）：
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/termwin", data, mode=0o755)（经 vol_alias 落到卷内
  /usr/bin/termwin）。启动 = 桌面终端敲 `elfrun bg /bin/termwin`（敲完立刻按一次 ctrl-shift-w：探针先睡
  6000 tick-ms，内核终端在这窗口内最小化 -> 探针窗口可见）。

探针时序（窗口 720×420，decor 25；客户区从 surface y=25 起；屏幕坐标 = geom + surface 坐标）：
  排版算式（与引擎同源）：cols = (720-4)/8 = 89；rows = ((420-25)-4)/20 = 19；usable_w = 720-4 = 716
  [TWN] ver=1 pid=<n>（立刻）
  vimtu64_sleep_ms(6000)   <- 测试在这 6 s 内按 Ctrl+Shift+W 把内核终端最小化（探针窗口随后可见）
  -> 建窗（wl_seat_get / wl_surface_create / shm_create / shm_map / utk_canvas / set_decor / set_app "terminal"）
  -> [TWN] geom q=0 x=<n> y=<n> w=720 h=420
  -> [TWN] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716
  -> 首帧 te_draw + te_submit -> sh_start() -> [TWN] sh spawn pid=<shell pid>
  -> 主循环 12000 × wl_display_dispatch(16 ms)：
       * KEY_DOWN code=ASCII/控制码：ESC(0x1B) 退出循环；Ctrl+C(0x03) kill 子壳；其它字节写 shell stdin；
         [TWN] key code=0x<hex> 最多打 24 条
       * shell stdout 非阻塞读 -> te_putc 进引擎 -> 整窗重画；[TWN] sh out n=<n> total=<n> 最多 24 条；
         write(1, ob, r) 把 shell 原文镜像到串口（banner / 提示符 / 回显 / 命令输出都能 grep）
       * wait4(WNOHANG) 发现子壳退出 -> [TWN] sh exit status=0x<hex>
  -> Esc 退出 -> sh_stop -> wl_surface_destroy -> [TWN] done=0 -> [PROC64] exit pid=<探针 pid> code=0
  -> [ELF64] run cmd path=/bin/termwin rc=0 via=proc pid=<n> code=0

===================== --expect on 的判据 =====================
  夹具/build：build64/termwin <= 65536 B；注入临时盘副本的 /bin/termwin（mode 0755；落点 /usr/bin/termwin）；
        boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）；C: = 系统卷；[DESK64] item 我的电脑/回收站/终端 在默认位
        (24,24)/(24,108)/(24,192)；打开终端（[APP] term opened）。
  启动：`[ELF64] load path=/bin/termwin … via=execve` + `[TWN] ver=1 pid=<n>` + ctrl-shift-w 热键打点。
  geom：`[TWN] geom q=0 x=<n> y=<n> w=720 h=420`（w/h = 720/420；x/y 由 wm 摆放 > 0）。
  引擎几何（on）：`[TWN] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716`
        （逐值 = te_layout_cols(720)=89 / te_layout_rows(395)=19 / TE_STRIDE / TE_SB_LINES / TE_CELL_H / TE_HALF_W / 716）。
  会话（on）：`[TWN] sh spawn pid=<n>`（pipe×2 + fork + execve /bin/shell.bin 真起来）；串口原文见 banner
    第 1 行 `VimtuOS ring3 shell (sh64) - /bin/shell.bin, built-ins only, no fork for these` 与提示符 `sh64:/$ `
    （g_cwd="/"）；`[TWN] sh out n=` 至少 1 条。截图 twn_banner.ppm（行 r 文字起点 y = 25+4+20r = 29+20r；
    光标块绿 TE_CUR=0xFF00C000、背景 0xFF000000）：
      * core(0)/core(1)/core(2) 各有墨 >= 60；below(4)（行 4 起）无墨（maxv <= 24）；
      * 行 2 绿（光标块在 core(2) 里的 8×16 像素 = 128 点）>= 100；
      * 光标块 = cur_rect(2, 8*8) = surface (68,69,8,20) 是绿（提示符 "sh64:/$ " = 5+1+2 = 8 字符 -> cur_c=8）；
      * 行 2 最右有墨列落在 44..72（7 个可见字符 × 8px = 56 -> 文本末列约 52..55；光标块右缘相对 71）。
  help（on）：敲 `help` 回车 -> 串口 `VimtuOS ring3 shell (sh64) - built-in commands:`；键码
    `[TWN] key code=0x68/0x65/0x6c/0x70`（h/e/l/p）都出现（read_line 逐字回显）；twn_help.ppm 与 twn_banner.ppm
    在文本区 (4, row_ty(0), 712, 19*20) 的取样差 >= 100；行 0 仍有墨。
  echo（on）：敲 `echo twn-ok` 回车 -> 去掉 [TWN] 诊断行后的 shell 原文流里 `twn-ok` 出现 >= 2 次（回显一次 +
    echo 输出一次）；twn_echo.ppm 与 twn_help.ppm 同区帧差 >= 100（输出后整窗上滚一行 + 新内容）。
  exit（on）：敲 `exit` 回车 -> `[TWN] sh exit status=0x0`（exit 内置 -> sh_exit_group(0)，wait4 的 status=0）。
  Esc（on）：按 esc -> `[TWN] done=0`；`[PROC64] exit pid=<探针 pid> code=0`；
    `[ELF64] run cmd path=/bin/termwin rc=0 via=proc pid=<n> code=0`；
    forbid（PANIC / TRIPLE FAULT / `[SYSCALL] enosys nr=34` / `[TWN] FAILED`）。

===================== --expect off 的判据（TERM_WIN_64 0）=====================
  探针照常注入 / 经 `elfrun bg` 装载，但**只撤本批这一处**：不建窗、不 fork、不读键 —— 直接退场：
    * `[TWN] ver=1 pid=<n>` -> `[TWN] win=0`（off 态唯一一行 + done）-> `[TWN] done=0`；
    * 真退场与装载见证照旧（[PROC64] exit / [ELF64] run cmd）；
    * 反向（整份日志全为「没有」）：`[TWN] geom`、`[TWN] engine=1`（也**没有** engine=0 —— off 分支根本不打
      engine）、`[TWN] sh spawn`、`[TWN] key code=`、`[TWN] sh out`、`[TWN] sh exit`、`sh64:/$ `、
      `built-in commands:`（**不断言**没有 `[ELF64] load`：off 探针仍走 elfrun/proc 装载路径）；
    * 不按 ctrl-shift-w、不敲 help / exit / Esc；收尾与 forbid 同 on。

边界（如实，4/4 第二切片的事，判据不替它背书）：
  - 不是 tty：无 termios / 无作业控制 / 无 Ctrl+C→前台进程组信号（Ctrl+C 在这里只是 kill 子壳）；
  - 默认 exec 未切：kernel/app64.cpp 仍是 builtin:term（kernel/terminal64.cpp 一字未动），既有
    [APP] term opened / [TERM] cmd / [SH64] 契约照旧由内核终端提供；
  - 无输入法：内核 EV64 键码只有单字节 ASCII/控制码（user/lib/vimtu64.h）；
  - 光标 / 字体度量走 ABI 34（user/lib/utk：ASCII 8px、汉字 16px、行高 20）；引擎物理步长 TE_STRIDE=96、
    行上限 24、历史环 64（内核是 256/72/128）——ring-3 探针要落在 64 KiB 老装载窗口里。

用法：py -3 tests/termwin_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/termwin）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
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
import ghost_drag_ev as gd             # noqa: E402  shot / diff_files / read_ppm / sample / dist / goto_abs
import proc64_test as p64              # noqa: E402  find_qemu

SECTOR = 512
PART_MAIN_LBA = ep.PART_MAIN_LBA
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
TERMWIN = os.path.join(ROOT, "build64", "termwin")
PROBE_GUEST_PATH = "/bin/termwin"
PROBE_MAX_BYTES = 65536

# ---- 版面（与 user/term/termwin.c + user/term/termeng.h 逐值一致：surface 坐标；屏幕 = geom + surface）----
TE_W, TE_H, TE_DECO = 720, 420, 25
TE_PAD_X, TE_PAD_Y = 4, 4
TE_CELL_H, TE_HALF_W = 20, 8
COLS, ROWS, USABLE = 89, 19, 716
TE_STRIDE, TE_SB_LINES = 96, 64
TE_CUR_G = 192                          # TE_CUR = 0xFF00C000 -> (0, 192, 0)
PROMPT_CHARS = 8                        # "sh64:/$ " = "sh64:"(5) + g_cwd "/"(1) + "$ "(2) -> cur_c=8
PROMPT_PX = PROMPT_CHARS * TE_HALF_W    # 8 × 8 = 64px -> 光标块 surface x = TE_PAD_X + 64 = 68

FORBIDDEN = ("PANIC", "TRIPLE FAULT", "[SYSCALL] enosys nr=34", "[TWN] FAILED")

RX_VER = re.compile(r"\[TWN\] ver=1 pid=(\d+)")
RX_GEOM = re.compile(r"\[TWN\] geom q=(-?\d+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+)")
RX_ENG = re.compile(r"\[TWN\] engine=(\d+) cols=(\d+) rows=(\d+) stride=(\d+) sb_lines=(\d+)"
                    r" cell_h=(\d+) half=(\d+) usable=(\d+)")
RX_SPAWN = re.compile(r"\[TWN\] sh spawn pid=(\d+)")
RX_SH_OUT = re.compile(r"\[TWN\] sh out n=(\d+) total=(\d+)")
RX_BANNER = r"VimtuOS ring3 shell \(sh64\) - /bin/shell\.bin"
RX_PROMPT = r"sh64:/\$ "
RX_HELP = r"VimtuOS ring3 shell \(sh64\) - built-in commands:"
RX_DONE = r"\[TWN\] done=0\b"
HOTKEY_LINE = r"\[UI\] hotkey ctrl\+shift\+w minimize"
RX_DIAG = re.compile(r"\[[A-Z][A-Z0-9]*\][^\r\n]*\r?\n")   # 内核/探针诊断行（去掉后 = write(1,ob,r) 的 shell 原文流）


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
    """把 build64/termwin 注入**临时盘副本**的主分区卷内 /bin/termwin（mode 0755）。"""
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        TP = ep.load_mod("tccpack_p2", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[twn] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(TERMWIN, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[twn] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[twn] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/termwin，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[twn] 注入失败：%s" % e)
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

def wait_count(vm, needle, want, timeout, since=0, poll=0.1):
    """轮询等「去掉内核/探针诊断行后的 shell 原文流」里 needle 出现 >= want 次（QEMU 退了立刻结束）。
    ★ 探针 printf 与 write(1, ob, r) 共用 fd 1 串口：逐键回显字节会被 [TWN] 诊断行隔开，直接对原始
      串口 count 会漏掉回显；RX_DIAG 去掉诊断行后才是真正的 shell 原文流。返回实际次数。"""
    dl = time.time() + timeout
    while True:
        n = RX_DIAG.sub("", vm.log()[since:]).count(needle)
        if n >= want:
            return n
        if vm.proc.poll() is not None or time.time() > dl:
            return n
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
      green  = g >= 80 且 g >= r+40 且 g >= b+40（光标块 TE_CUR = 0xFF00C000 -> (0,192,0)）
      red    = r >= 80 且 r >= g+40 且 r >= b+40
      blue   = b >= 100 且 b >= r+40 且 b >= g+40
      yellow = r,g >= 110 且 r,g >= b+50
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
    """关键画面打点/输出后等 settle 秒再截（连拍第二张更稳：重绘/合成有延迟时第一张可能是上一帧）。"""
    time.sleep(settle)
    gd.shot(mon, path + ".a.ppm")
    time.sleep(0.35)
    return gd.shot(mon, path)

# ================================================================ main
def main():
    ap = argparse.ArgumentParser(
        description="第五十二批：terminal64 本体切片 4/4 第一切片（窗口表面 + 键盘回调 + 自持 shell 会话）验收")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 窗口探针打开（user/term/termwin64.h 的 TERM_WIN_64 1）；"
                         "off = 单变量反向对照（TERM_WIN_64 0：只撤本批这一处，探针不建窗/不 fork/不读键）")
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
    print("=== termwin_ev：第五十二批「terminal64 本体切片 4/4 第一切片：窗口表面 + 键盘回调 + 自持 shell 会话」"
          "验收（--expect %s）===" % args.expect)
    print("[twn] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % ep.host_load_pct())

    if not os.path.isfile(TERMWIN):
        print("[twn] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/term/termwin.c -> build64/termwin；"
              "不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）" % (TERMWIN, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[twn] 探针：%s（%d B）；系统盘：%s" % (TERMWIN, os.path.getsize(TERMWIN), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_twn_")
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
        # ==================== 阶段 0：夹具（一块临时盘副本 + 注入 termwin）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 termwin）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)
        print("[twn] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        sz = os.path.getsize(TERMWIN)
        check("夹具：build64/termwin <= %d B（64 KiB 老装载区上限；%d B）" % (PROBE_MAX_BYTES, sz),
              sz <= PROBE_MAX_BYTES)
        inj_ok = inject_probe(disk0)
        check("夹具：build64/termwin 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/termwin）" % PROBE_GUEST_PATH,
              inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = ep.boot_vm(qemu, [disk0], serial, "Vimtu64-termwin", args.timeout)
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
        print("[twn] 指针已挪到 (5,5)")

        since = len(vm.log())

        if exp_on:
            # ==================== on：窗口表面 + 键盘回调 + 自持 shell 会话 ====================
            print("=== 阶段 3（on）：终端敲 `elfrun bg /bin/termwin` 后立刻按一次 ctrl-shift-w ===")
            ep.type_cmd(mon, "elfrun bg /bin/termwin")
            m_ver = wait_re(vm, RX_VER, 20, since, poll=0.08)
            mon.key("ctrl-shift-w", wait=0.9)
            m_hot = wait_re(vm, HOTKEY_LINE, 3, since, poll=0.08)
            m_ld = wait_re(vm, r"\[ELF64\] load path=/bin/termwin [^\r\n]*via=execve", 5, since, poll=0.08)
            check("on：探针经 `elfrun bg` 装载（[ELF64] load path=/bin/termwin … via=execve）", m_ld is not None, m_ld.group(0) if m_ld else "（缺 [ELF64] load 行）")
            check("on：探针启动（[TWN] ver=1 pid=<n>）", m_ver is not None,
                  m_ver.group(0) if m_ver else "（缺 [TWN] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
            check("on：按 ctrl-shift-w 最小化终端（[UI] hotkey ctrl+shift+w minimize）",
                  m_hot is not None, m_hot.group(0) if m_hot else "（缺热键打点）")
            if m_ver is None:
                raise RuntimeError("探针没起来（[TWN] ver=1 没出现）")
            probe_pid = int(m_ver.group(1))
            print("[twn] 探针 pid=%d" % probe_pid)

            # ---------- 窗口几何（6 s 睡眠后建窗）----------
            print("=== 阶段 3b（on）：窗口几何（[TWN] geom q=0 x= y= w=720 h=420）===")
            m_geom = wait_re(vm, RX_GEOM, 60, since)
            geom = None
            if m_geom is not None:
                geom = (int(m_geom.group(2)), int(m_geom.group(3)),
                        int(m_geom.group(4)), int(m_geom.group(5)))
            check("on：probe 窗口几何 [TWN] geom q=0 w=720 h=420（x/y 由 wm 摆放）",
                  m_geom is not None and m_geom.group(1) == "0" and geom[2] == TE_W and geom[3] == TE_H
                  and geom[0] > 0 and geom[1] > 0, m_geom.group(0) if m_geom else "（缺 [TWN] geom 行）")
            if geom is None:
                raise RuntimeError("没有窗口几何，后面像素判据不成立")

            # ---------- 引擎几何 ----------
            print("=== 阶段 3c（on）：引擎几何（[TWN] engine=1 cols=89 rows=19 …）===")
            m_eng = wait_re(vm, RX_ENG, 60, since)
            want_eng = ("1", "89", "19", str(TE_STRIDE), str(TE_SB_LINES),
                        str(TE_CELL_H), str(TE_HALF_W), str(USABLE))
            check("on：[TWN] engine=1 cols=89 rows=19 stride=96 sb_lines=64 cell_h=20 half=8 usable=716"
                  "（排版算式实测值）", m_eng is not None and m_eng.groups() == want_eng,
                  m_eng.group(0) if m_eng else "（缺 [TWN] engine 行）")

            # ---------- 自持 shell 会话 ----------
            print("=== 阶段 3d（on）：自持 shell 会话（[TWN] sh spawn pid=<n>）===")
            m_sp = wait_re(vm, RX_SPAWN, 30, since)
            check("on：子壳真起来（[TWN] sh spawn pid=<n>；pipe×2 + fork + execve /bin/shell.bin）", m_sp is not None, m_sp.group(0) if m_sp else "（缺 [TWN] sh spawn 行）")
            if m_sp is not None:
                print("[twn] 子壳 pid=%d" % int(m_sp.group(1)))

            # ---------- 串口：banner / 提示符 / sh out ----------
            print("=== 阶段 4（on）：串口见 shell banner / 提示符 / [TWN] sh out ===")
            m_ban = wait_re(vm, RX_BANNER, 20, since)
            m_pro = wait_re(vm, RX_PROMPT, 20, since)
            n_out = len(RX_SH_OUT.findall(vm.log()[since:]))
            check("on：串口见 shell banner 第 1 行（VimtuOS ring3 shell (sh64) - /bin/shell.bin）", m_ban is not None, m_ban.group(0) if m_ban else "（缺 banner 第 1 行）")
            check("on：串口见提示符 sh64:/$（g_cwd=\"/\"）", m_pro is not None, m_pro.group(0) if m_pro else "（缺 sh64:/$ 提示符）")
            check("on：串口见 [TWN] sh out n= 至少 1 条（shell stdout 经 pipe 读走并镜像到串口）", n_out >= 1, "count=%d" % n_out)

            # ---------- 截图 1：banner + 提示符 + 光标块 ----------
            print("=== 阶段 4b（on）：banner 截图（行 0/1 = banner，行 2 = 提示符 + 光标块）===")
            p_ban = shot_phase(mon, os.path.join(tmp, "twn_banner.ppm"))
            check("on：banner 截图（screendump -> P6 PPM）", p_ban is not None)
            if p_ban is None:
                raise RuntimeError("banner 截图失败")
            f_ban = load_frame(p_ban)
            b_inks = [scan(f_ban, s2a(geom, core(r)))["ink"] for r in range(3)]
            check("on：banner 行 0/1/2 各有墨（%s；最小 %d >= 60）" % (b_inks, min(b_inks)), min(b_inks) >= 60, "inks=%s" % b_inks)
            q = scan(f_ban, s2a(geom, below(4)))
            check("on：banner 行 4 起无墨（maxv %d <= 24；越限 %d 点）" % (q["maxv"], q["ink"]), q["maxv"] <= 24, "maxv=%d ink=%d" % (q["maxv"], q["ink"]))
            c2 = scan(f_ban, s2a(geom, core(2)))
            check("on：banner 行 2 绿（光标块在 core(2) 的 8×16 像素 = 128 点）%d >= 100" % c2["green"], c2["green"] >= 100, "green=%d" % c2["green"])
            cur_pt = s2p(geom, *cur_rect(2, PROMPT_PX)[:2])
            cr = rgb_at(f_ban, cur_pt[0] + 4, cur_pt[1] + 10)
            check("on：banner 光标块 (68,69,8,20) 是绿 TE_CUR（点 %s rgb=%s；提示符 8 字符 -> cur_c=8）"
                  % (cur_pt, cr), cr[1] >= 150 and cr[0] <= 40 and cr[2] <= 40, "rgb=%s" % (cr,))
            n2, _f2, l2 = ink_cols(f_ban, s2a(geom, core(2)))
            check("on：banner 行 2 最右有墨列 %d 落在 44..72（7 个可见字符 56px + 光标块右缘相对 71）" % l2, 44 <= l2 <= 72, "last=%d n=%d" % (l2, n2))

            # ---------- 键盘：help ----------
            print("=== 阶段 5（on）：键盘敲 `help`（wl seat -> 子壳 stdin -> 回显 + 内置 help）===")
            ep.type_cmd(mon, "help")
            m_help = wait_re(vm, RX_HELP, 20, since)
            check("on：help 输出到串口（VimtuOS ring3 shell (sh64) - built-in commands:）", m_help is not None, m_help.group(0) if m_help else "（缺 help 首行）")
            m_key = wait_re(vm, r"\[TWN\] key code=0x68\b", 20, since)
            if m_key is None:
                print("[twn] 没等到 [TWN] key code=0x68；seg=%d B" % (len(vm.log()) - since))
            seg = vm.log()[since:]
            for ch, hx in (("h", "68"), ("e", "65"), ("l", "6c"), ("p", "70")):
                nc = len(re.findall(r"\[TWN\] key code=0x%s\b" % hx, seg))
                check("on：help 键入键码 '%s' -> [TWN] key code=0x%s（count=%d >= 1）" % (ch, hx, nc),
                      nc >= 1, "count=%d" % nc)
            p_help = shot_phase(mon, os.path.join(tmp, "twn_help.ppm"))
            check("on：help 截图（screendump -> P6 PPM）", p_help is not None)
            if p_help is None:
                raise RuntimeError("help 截图失败")
            f_help = load_frame(p_help)
            n_bh, _fbh, _lbh = gd.diff_files(p_help, p_ban,
                                             s2a(geom, (4, row_ty(0), 712, ROWS * TE_CELL_H)))[:3]
            check("on：help 帧 vs banner 帧 diff %d >= 100（help 输出把文本区改了）" % n_bh, n_bh >= 100, "n=%d" % n_bh)
            h0 = scan(f_help, s2a(geom, core(0)))
            check("on：help 帧行 0 仍有墨（%d >= 60；banner 第 1 行还在顶行）" % h0["ink"], h0["ink"] >= 60, "ink=%d" % h0["ink"])

            # ---------- 键盘：echo twn-ok ----------
            print("=== 阶段 5b（on）：键盘敲 `echo twn-ok`（回显 + 输出 + 滚动一行）===")
            ep.type_cmd(mon, "echo twn-ok")
            n_ok = wait_count(vm, "twn-ok", 2, 20, since)
            check("on：串口 twn-ok 出现 %d >= 2 次（回显一次 + echo 输出一次；去 [TWN] 诊断行后的 shell 原文流）" % n_ok, n_ok >= 2, "count=%d" % n_ok)
            p_echo = shot_phase(mon, os.path.join(tmp, "twn_echo.ppm"))
            check("on：echo 截图（screendump -> P6 PPM）", p_echo is not None)
            if p_echo is None:
                raise RuntimeError("echo 截图失败")
            n_he, _fhe, _lhe = gd.diff_files(p_echo, p_help,
                                             s2a(geom, (4, row_ty(0), 712, ROWS * TE_CELL_H)))[:3]
            check("on：echo 帧 vs help 帧 diff %d >= 100（输出后整窗上滚一行 + 新内容）" % n_he, n_he >= 100, "n=%d" % n_he)

            # ---------- 键盘：exit ----------
            print("=== 阶段 6a（on）：键盘敲 `exit`（子壳退出 -> [TWN] sh exit status=0x0）===")
            ep.type_cmd(mon, "exit")
            m_sx = wait_re(vm, r"\[TWN\] sh exit status=0x0\b", 20, since)
            check("on：子壳退出 [TWN] sh exit status=0x0（exit 内置 -> sh_exit_group(0)）", m_sx is not None, m_sx.group(0) if m_sx else "（缺 [TWN] sh exit status=0x0 行）")

            # ---------- Esc：退出主循环 ----------
            print("=== 阶段 6b（on）：按 esc（V64_KEY_ESC 退出主循环 -> [TWN] done=0）===")
            mon.key("esc")
            m_done = wait_re(vm, RX_DONE, 30, since)
            check("on：探针收尾 [TWN] done=0", m_done is not None, m_done.group(0) if m_done else "（缺 [TWN] done=0 行）")

        else:
            # ==================== off：单变量反向对照（TERM_WIN_64=0）====================
            print("=== 阶段 3（off）：elfrun bg /bin/termwin（不按热键、不敲 help/exit/Esc）===")
            ep.type_cmd(mon, "elfrun bg /bin/termwin")
            m_ver = wait_re(vm, RX_VER, 20, since, poll=0.08)
            check("off：探针启动（[TWN] ver=1 pid=<n>）", m_ver is not None,
                  m_ver.group(0) if m_ver else "（缺 [TWN] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
            if m_ver is None:
                raise RuntimeError("探针没起来（[TWN] ver=1 没出现）")
            probe_pid = int(m_ver.group(1))
            print("[twn] 探针 pid=%d" % probe_pid)
            m_win = wait_re(vm, r"\[TWN\] win=0\b", 20, since)
            check("off：探针到 off 分支 [TWN] win=0（不建窗、不 fork、不读键）", m_win is not None,
                  m_win.group(0) if m_win else "（缺 [TWN] win=0 行）")
            m_done = wait_re(vm, RX_DONE, 60, since)
            check("off：探针收尾 [TWN] done=0", m_done is not None,
                  m_done.group(0) if m_done else "（缺 [TWN] done=0 行）")

        # ==================== 阶段 6c：真退场见证（on/off 共用）====================
        m_exit = wait_re(vm, r"\[PROC64\] exit pid=%d code=0[^\r\n]*" % probe_pid, 30, since)
        check("%s：探针真退场 [PROC64] exit pid=%d code=0（elfrun bg 装载即返回，退出看这条）"
              % (args.expect, probe_pid), m_exit is not None,
              m_exit.group(0) if m_exit else "（缺 pid=%d 的 [PROC64] exit 行）" % probe_pid)
        m_term = wait_re(vm, r"\[ELF64\] run cmd path=/bin/termwin rc=0 via=proc pid=\d+ code=0[^\r\n]*",
                         40, since)
        check("%s：elfrun bg 装载见证 [ELF64] run cmd path=/bin/termwin rc=0 via=proc pid=<n> code=0"
              % args.expect, m_term is not None,
              m_term.group(0) if m_term else "（缺 [ELF64] run cmd 行）")

        if not exp_on:
            # ==================== off 反向判据：整份日志全为「没有」====================
            print("=== 阶段 6d（off）：反向判据（整份日志不得出现窗口/引擎/会话/键盘任何打点）===")
            log = vm.log()
            check("off：整份日志没有 [TWN] geom 行（不建窗）", "[TWN] geom" not in log,
                  "count=%d" % log.count("[TWN] geom"))
            check("off：整份日志没有 [TWN] engine=1 / engine=0 行（off 分支根本不打 engine）",
                  "[TWN] engine=1" not in log and "[TWN] engine=0" not in log,
                  "engine=1 count=%d engine=0 count=%d" % (log.count("[TWN] engine=1"),
                                                           log.count("[TWN] engine=0")))
            check("off：整份日志没有 [TWN] sh spawn 行（不 fork 子壳）", "[TWN] sh spawn" not in log,
                  "count=%d" % log.count("[TWN] sh spawn"))
            check("off：整份日志没有 [TWN] key code= 行（不读键）", "[TWN] key code=" not in log,
                  "count=%d" % log.count("[TWN] key code="))
            check("off：整份日志没有 [TWN] sh out 行（没有会话 pipe）", "[TWN] sh out" not in log,
                  "count=%d" % log.count("[TWN] sh out"))
            check("off：整份日志没有 [TWN] sh exit 行（没有子壳可退）", "[TWN] sh exit" not in log,
                  "count=%d" % log.count("[TWN] sh exit"))
            check("off：整份日志没有 sh64:/$ 提示符（没有自持 shell 会话）", "sh64:/$ " not in log,
                  "count=%d" % log.count("sh64:/$ "))
            check("off：整份日志没有 built-in commands:（没有 help 输出）",
                  "built-in commands:" not in log, "count=%d" % log.count("built-in commands:"))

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
            for rx in (r"\[TWN\][^\r\n]*", r"\[ELF64\][^\r\n]*", r"\[WM\][^\r\n]*",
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
            print("[twn] --keep：保留临时目录 %s" % tmp)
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
