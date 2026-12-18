#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/p2_toolkit_ev.py - 第三十七批「P2 用户态 GUI 工具箱/重写样板批」验收

被验对象（本批不搬应用；探针不进系统卷、不进内核）：
  user/lib/utk.{h,c} 用户态 GUI 工具箱（ring-3，对内核 /lib/wm.elf 合成器画 0xFFRRGGBB 像素）：
    1) 主题令牌 utk_theme()（与 kernel/theme64.h 的 Theme64Tokens 同序同值；默认 id 0 = white）
    2) 圆角/描边/阴影 utk_fill_round / utk_stroke_round / utk_shadow
         （kernel/gfx64.cpp:79-186 / 189-229 / 231-436 语义：4x4 亚像素 cov 表、1px=外cov-内cov、
           双层半分辨率盒式模糊 near a=20 / far a=31）
    3) 弹层与线性图元 utk_popup / utk_fill_mixed / utk_stroke_mixed / utk_line / utk_ring / utk_fill_circle
         （kernel/startmenu64.cpp:133-329 语义：mixed_cov 单点中心距 AA、a*cov/255 与 a*cov/256、
           弹层 = 阴影(只用 rt) + 亚克力底 + 白描边 a=90 + dark 顶高光 a=38）
    4) 图标几何 utk_icon(kind,...)（kernel/startmenu64.cpp:344-503 的回落矢量几何，kind = icons64 号 1..19 + 21）
    5) 双语串表 utk_tr(en,zh)（kernel/gui64.cpp:820 gui64_tr 同式：全局 bool 选字面量，无翻译表）
    6) 文字 utk_text / utk_text_w / utk_line_h（ABI 34 wl_text_raster：face2 em16 行高 20，ASCII 8px / CJK 16px）
  单变量反向对照开关 = user/lib/p2_64.h 的 `EXPLORER_P2_CHANNEL`（scratch/p2_line.py on|off 只改这一行）。

探针（user/apps/p2probe.c -> build64/p2probe；不进系统卷、不进内核，文件 <= 64 KiB）：
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/p2probe", data, mode=0o755)
  （经 vol_alias 落到卷内 /usr/bin/p2probe）。启动 = 桌面终端敲 `elfrun bg /bin/p2probe`
  （不阻塞 gui64 线程、不带 argv）；敲完**立刻**按一次 ctrl-shift-w（探针先睡 6000 tick-ms，
  终端在这窗口内最小化 -> 探针窗口可见）。

探针相位机（窗口 520x380，decor "P2 工具箱样板"；客户区从 y=25 起；屏幕坐标 = geom + surface 坐标）：
  sleep 6000 -> [P2] geom q= x= y= w=520 h=380 -> [P2] tr lang=<0|1> s0=[..] s1=[..]
  -> [P2] phase=base  : 整面 client_bg（0xF0F0F0）平铺                     -> sleep 8000（测试截 base 帧）
  -> [P2] phase=panel : 卡片 (40,56,180,104) r=12：utk_shadow + utk_fill_round(sel_bg)
                        + utk_stroke_round(sel_border)                     -> sleep 8000（截 panel 帧）
  -> [P2] phase=popup : 弹层 (70,196,220,100) rt=14 rb=10：utk_popup(tint=sel_bg, a=232)
                        + utk_text(白色) + utk_fill_circle(圆点) + utk_line   -> sleep 8000（截 popup 帧）
  -> [P2] phase=icons : 8 个图标几何（kind 1 GLOBE / 3 WIFI / 7 SEARCH / 10 GEAR / 13 CHEV_L /
                        14 CHEV_R / 15 PLUS / 19 CHECK；x=40+i*52, y=64, size=32, rgb(48,52,60)）
                        + utk_text(40,300, utk_tr("Properties","属性"), text)  -> sleep 8000（截 icons 帧）
  -> [P2] done=0 退出（随后 [PROC64] exit pid=<n> code=0）。

===================== --expect on 的判据 =====================
  夹具：p2probe 注入成功（<= 64 KiB）；boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）；C: = 系统卷；
        [DESK64] item 我的电脑/回收站/终端 在默认位 (24,24)/(24,108)/(24,192)；打开终端（[APP] term opened）。
  启动：`[ELF64] load path=/bin/p2probe … via=execve` + `[P2] ver=1 pid=<n>` + ctrl-shift-w 热键打点。
  geom：`[P2] geom q=0 x=<n> y=<n> w=520 h=380`（w/h 必须等于 520/380）。
  tr（on）：`[P2] tr lang=1 s0=[回收站] s1=[属性]`（utk_tr 走中文）。
  panel（on）：
    * 卡片内点 (130,108) != base（dist >= 100，蓝色填充真上屏）；
    * 圆角角点 (40,56)：**!= 卡片填色**（dist(角点, 内点) >= 100 —— 圆角把角切掉了，角点只剩阴影/底色），
      且**不是白描边**（dist(角点, 白) >= 30 —— gfx64 的 1px stroke 在角点 co=0 不落笔）；
    * 阴影带 (40,162,180,30) vs base：差异取样点 >= 80（utk_shadow 的双层模糊真落墨）；
    * 对照矩形 (100,650,40,40) vs base：<= 20（窗口外的桌面没变）。
  popup（on）：
    * 内点 (180,246) != base（dist >= 100，弹层真上屏）；
    * 圆角角点 (70,196)：dist(角点, 内点) >= 100（上圆角 rt=14 把角切掉）；
    * 描边弧点 (83,196)（i=rt-1,j=0 的角弧）：dist(弧点, 内点) >= 30（1px 白描边 a=90 只在角弧上 ——
      kernel/startmenu64.cpp:218-231 的 mixed 描边语义：直边 inner 恒 255 -> edge=0，只有四角弧有边）；
    * 阴影带 (70,298,220,24) vs base：>= 60；
    * 对照矩形 <= 20。
  icons（on）：
    * 首图标（GLOBE）bbox 角点 (40,64) == base（dist <= 6：矢量几何不碰 bbox 角）；
    * 图标行 (36,60,420,40) 暗像素（max(r,g,b) < 200）：200 <= n <= 4000（线宽 2 的几何笔画）；
    * 文本带：左段 (40,300,32,24) 暗像素 >= 15；整带 (40,300,120,24) 的**最右有墨列** <= 40+45
      （中文 "属性" = 2 个 CJK 字形 x 16px = 32px -> 到 x=72 为止）；
    * 对照矩形 <= 20。
  收尾：`[P2] done=0`；`[PROC64] exit pid=<探针 pid> code=0`；
        `[ELF64] run cmd path=/bin/p2probe rc=0 via=proc pid=<n> code=0`；
        forbid（PANIC / TRIPLE FAULT / `[SYSCALL] enosys nr=34`）。

===================== --expect off 的判据（EXPLORER_P2_CHANNEL 0）=====================
  探针照常起、相位机照常走（本开关只撤工具箱的绘制面，不撤探针本身）；串口差：
    tr（off）：`[P2] tr lang=0 s0=[Recycle Bin] s1=[Properties]`（utk_tr 永远 en）。
  panel（off）：圆角→直角、描边→直框、阴影→无：
    * 内点 != base（平填照样有）；角点 == 白描边 (255,255,255)（dist <= 6 —— 直框把角像素画满）；
    * 阴影带 vs base 差异取样点 == 0。
  popup（off）：弹层→平填（无圆角/无描边/无阴影）：
    * 内点 != base；角点 == 内点（dist <= 6）；描边弧点 == 内点（dist <= 6）；
    * 阴影带 vs base == 0。
  icons（off）：图标→实心方块占位、utk_tr→英文 "Properties"（10 ASCII x 8px = 80px -> 到 x=120）：
    * 首图标角点 != base（dist >= 100，方块占位填满 bbox）；
    * 图标行暗像素 >= 5000（8 个 32x32 实心方块 = 8192）；
    * 文本带最右有墨列 >= 40+60（英文串比中文串长一截）。
  收尾与 forbid 同 on。

用法：py -3 tests/p2_toolkit_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/p2probe）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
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
import monitor_ev as mev               # noqa: E402  dark_pixels
import proc64_test as p64              # noqa: E402  find_qemu

SECTOR = 512
PART_MAIN_LBA = ep.PART_MAIN_LBA
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
P2PROBE = os.path.join(ROOT, "build64", "p2probe")
PROBE_GUEST_PATH = "/bin/p2probe"
PROBE_MAX_BYTES = 65536

# ---- 版面（与 user/apps/p2probe.c 逐值一致：surface 坐标；屏幕 = geom + surface）----
P2_W, P2_H = 520, 380
CARD = (40, 56, 180, 104)              # x, y, w, h
POP = (70, 196, 220, 100)
ICON_X0, ICON_Y, ICON_SZ, ICON_STEP, ICON_N = 40, 64, 32, 52, 8
TEXT_X, TEXT_Y = 40, 300
TEXT_BAND = (40, 300, 120, 24)         # UTK 文字带（整条）
TEXT_LEFT = (40, 300, 32, 24)          # "属性" 的前两个 CJK 字形所在段
ICON_ROW = (36, 60, 420, 40)           # 8 个图标 bbox 的整行
CARD_SHADOW_BAND = (40, 162, 180, 30)  # 卡片下缘外侧的阴影带
POP_SHADOW_BAND = (70, 298, 220, 24)   # 弹层下缘外侧的阴影带
FAR_RECT = (100, 650, 40, 40)          # 窗口外桌面空白（屏幕绝对）

FORBIDDEN = ("PANIC", "TRIPLE FAULT", "[SYSCALL] enosys nr=34")

RX_VER = re.compile(r"\[P2\] ver=1 pid=(\d+)")
RX_GEOM = re.compile(r"\[P2\] geom q=(-?\d+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+)")
RX_TR = re.compile(r"\[P2\] tr lang=([01]) s0=\[([^\]]*)\] s1=\[([^\]]*)\]")
HOTKEY_LINE = r"\[UI\] hotkey ctrl\+shift\+w minimize"


def inject_probe(disk_path):
    """把 build64/p2probe 注入**临时盘副本**的主分区卷内 /bin/p2probe（mode 0755）。"""
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        TP = ep.load_mod("tccpack_p2", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[p2] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(P2PROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[p2] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[p2] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/p2probe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[p2] 注入失败：%s" % e)
        return False


def wait_re(vm, rx, timeout, since=0, poll=0.12):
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


def s2a(geom, rect):
    """surface 矩形 -> 屏幕绝对矩形（屏幕坐标 = geom + surface 坐标）。"""
    return (geom[0] + rect[0], geom[1] + rect[1], rect[2], rect[3])


def s2p(geom, sx, sy):
    """surface 点 -> 屏幕绝对点。"""
    return (geom[0] + sx, geom[1] + sy)


def load_frame(path):
    w, h, px = gd.read_ppm(path)
    return (w, h, px)


def rgb_at(frame, x, y):
    return gd.sample(frame[2], frame[0], x, y)


def dist3(a, b):
    return gd.dist(a, b)


def ink_bbox_cols(frame, rect, dark=200):
    """rect=(x,y,w,h) 内「有暗像素（max(r,g,b) < dark）」的列范围（相对 rect 左缘的 min/max 列）与墨迹点数。
    返回 (n_ink, first_col, last_col)；没有墨迹时 first/last = -1。"""
    w, h, px = frame
    x0, y0, rw, rh = rect
    n = 0
    first = -1
    last = -1
    for yy in range(max(0, y0), min(y0 + rh, h)):
        for xx in range(max(0, x0), min(x0 + rw, w)):
            o = (yy * w + xx) * 3
            r, g, b = px[o], px[o + 1], px[o + 2]
            if max(r, g, b) < dark:
                n += 1
                c = xx - x0
                if first < 0 or c < first:
                    first = c
                if c > last:
                    last = c
    return n, first, last


def shot_phase(mon, path, settle=1.0):
    """相位打点后等 settle 秒再截（连拍第二张更稳：重绘/合成有延迟时第一张可能是上一帧）。"""
    time.sleep(settle)
    gd.shot(mon, path + ".a.ppm")
    time.sleep(0.45)
    return gd.shot(mon, path)


def main():
    ap = argparse.ArgumentParser(description="P2 用户态 GUI 工具箱/重写样板批验收（utk：主题令牌/圆角·描边·阴影/弹层/图标几何/双语串表）")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 工具箱打开（user/lib/p2_64.h 的 EXPLORER_P2_CHANNEL 1）；"
                         "off = 单变量反向对照（EXPLORER_P2_CHANNEL 0：只撤本批工具箱的绘制面）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    print("=== p2_toolkit_ev：第三十七批「P2 用户态 GUI 工具箱/重写样板批」验收（--expect %s）===" % args.expect)
    print("[p2] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % ep.host_load_pct())

    if not os.path.isfile(P2PROBE):
        print("[p2] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/apps/p2probe.c + user/lib/utk.c -> build64/p2probe；"
              "不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）" % (P2PROBE, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[p2] 探针：%s（%d B）；系统盘：%s" % (P2PROBE, os.path.getsize(P2PROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_p2_")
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
    exp_on = (args.expect == "on")
    try:
        # ==================== 阶段 0：夹具（一块临时盘副本 + 注入 p2probe）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 p2probe）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)
        print("[p2] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        sz = os.path.getsize(P2PROBE)
        check("夹具：build64/p2probe <= %d B（64 KiB 老装载区上限；%d B）" % (PROBE_MAX_BYTES, sz),
              sz <= PROBE_MAX_BYTES)
        inj_ok = inject_probe(disk0)
        check("夹具：build64/p2probe 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/p2probe）" % PROBE_GUEST_PATH,
              inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = ep.boot_vm(qemu, [disk0], serial, "Vimtu64-p2", args.timeout)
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

        # ★ 把鼠标指针挪到屏幕左上角 (5,5)：合成器把指针画进帧缓冲，上一跑实测指针正停在屏幕 (512,384)
        #   （1280x800 的偏左位置；探针窗口 380..900 x 210..590 内 surface (132,174)）—— off 态 base 帧带指针、
        #   panel 帧不带，阴影带凭空多出 30 个差异点。wm 不跟鼠标焦点（wm.c:516 只调 27/35 号），挪指针不影响敲键盘。
        gd.goto_abs(mon, 5, 5)
        print("[p2] 指针已挪到 (5,5)（离开探针窗口 380..900 x 210..590 与对照矩形 (100,650)）")

        # ==================== 阶段 3：起探针（elfrun bg）+ 立刻 Ctrl+Shift+W ====================
        print("=== 阶段 3：终端敲 `elfrun bg /bin/p2probe` 后立刻按一次 ctrl-shift-w ===")
        since = len(vm.log())
        ep.type_cmd(mon, "elfrun bg /bin/p2probe")
        m_ver = wait_re(vm, RX_VER, 20, since, poll=0.08)
        mon.key("ctrl-shift-w", wait=0.9)
        m_hot = wait_re(vm, HOTKEY_LINE, 3, since, poll=0.08)
        m_ld = wait_re(vm, r"\[ELF64\] load path=/bin/p2probe [^\r\n]*via=execve", 5, since, poll=0.08)
        check("%s：探针经 `elfrun bg` 装载（[ELF64] load path=/bin/p2probe … via=execve）" % args.expect,
              m_ld is not None, m_ld.group(0) if m_ld else "（缺 [ELF64] load 行）")
        check("%s：探针启动（[P2] ver=1 pid=<n>）" % args.expect, m_ver is not None,
              m_ver.group(0) if m_ver else "（缺 [P2] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
        check("%s：按 ctrl-shift-w 最小化终端（[UI] hotkey ctrl+shift+w minimize）" % args.expect,
              m_hot is not None, m_hot.group(0) if m_hot else "（缺热键打点）")
        if m_ver is None:
            raise RuntimeError("探针没起来（[P2] ver=1 没出现）")
        probe_pid = int(m_ver.group(1))
        print("[p2] 探针 pid=%d" % probe_pid)

        # ==================== 阶段 3b：geom（36 号 wl_surface_geom 读回装饰框）====================
        print("=== 阶段 3b：窗口几何（[P2] geom q=0 x= y= w=520 h=380）===")
        m_geom = wait_re(vm, RX_GEOM, 60, since)
        geom = None
        if m_geom is not None:
            geom = (int(m_geom.group(2)), int(m_geom.group(3)), int(m_geom.group(4)), int(m_geom.group(5)))
        check("%s：probe 窗口几何 [P2] geom q=0 w=520 h=380（x/y 由 wm 摆放）" % args.expect,
              m_geom is not None and m_geom.group(1) == "0" and geom[2] == P2_W and geom[3] == P2_H
              and geom[0] > 0 and geom[1] > 0,
              m_geom.group(0) if m_geom else "（缺 [P2] geom 行）")
        if geom is None:
            raise RuntimeError("没有窗口几何，后面像素判据不成立")

        # ==================== 阶段 3c：双语串表（utk_tr）====================
        print("=== 阶段 3c：双语串表（[P2] tr lang= s0= s1=；on=中文 / off=英文）===")
        m_tr = wait_re(vm, RX_TR, 30, since)
        if exp_on:
            check("on：utk_tr 走中文（[P2] tr lang=1 s0=[回收站] s1=[属性]）",
                  m_tr is not None and m_tr.groups() == ("1", "回收站", "属性"),
                  m_tr.group(0) if m_tr else "（缺 [P2] tr 行）")
        else:
            check("off：utk_tr 永远 en（[P2] tr lang=0 s0=[Recycle Bin] s1=[Properties]）",
                  m_tr is not None and m_tr.groups() == ("0", "Recycle Bin", "Properties"),
                  m_tr.group(0) if m_tr else "（缺 [P2] tr 行）")

        # ==================== 阶段 4：四相位截图 ====================
        print("=== 阶段 4：四相位（[P2] phase=base|panel|popup|icons -> screendump 各一帧）===")
        frames = {}
        for ph in ("base", "panel", "popup", "icons"):
            m_ph = wait_re(vm, r"\[P2\] phase=%s\b" % ph, 60, since)
            check("%s：探针到相位 [P2] phase=%s" % (args.expect, ph), m_ph is not None)
            p = shot_phase(mon, os.path.join(tmp, "p2_%s.ppm" % ph))
            check("%s：相位 %s 截图（screendump -> P6 PPM）" % (args.expect, ph), p is not None)
            if p is None:
                raise RuntimeError("相位 %s 截图失败" % ph)
            frames[ph] = load_frame(p)

        # ==================== 阶段 5：像素判据 ====================
        print("=== 阶段 5：像素判据（屏幕坐标 = geom + surface 坐标）===")
        base = frames["base"]
        panel = frames["panel"]
        popup = frames["popup"]
        icons = frames["icons"]
        gx, gy = geom[0], geom[1]

        # ---- 5a) panel 相位 ----
        card_in = s2p(geom, CARD[0] + CARD[2] // 2, CARD[1] + CARD[3] // 2)          # (130,108)
        card_corner = s2p(geom, CARD[0], CARD[1])                                     # (40,56)
        d_in = dist3(rgb_at(panel, card_in[0], card_in[1]), rgb_at(base, card_in[0], card_in[1]))
        d_cc = dist3(rgb_at(panel, card_corner[0], card_corner[1]), rgb_at(panel, card_in[0], card_in[1]))
        d_cw = dist3(rgb_at(panel, card_corner[0], card_corner[1]), (255, 255, 255))   # 角点 vs 白描边
        n_sh, _, _ = gd.diff_files(os.path.join(tmp, "p2_panel.ppm"),
                                   os.path.join(tmp, "p2_base.ppm"), s2a(geom, CARD_SHADOW_BAND))
        check("%s：panel 卡片内点 %s != base（dist %d >= 100；主题 sel_bg 填色真上屏）" % (args.expect, card_in, d_in),
              d_in >= 100, "dist=%d" % d_in)
        if exp_on:
            check("on：panel 圆角角点 %s != 卡片填色（dist(角点, 内点) %d >= 100；圆角把角切掉）"
                  % (card_corner, d_cc), d_cc >= 100, "dist=%d" % d_cc)
            check("on：panel 圆角角点 %s 不是白描边（dist(角点, 白) %d >= 30；gfx64 stroke 只在弧上留边）"
                  % (card_corner, d_cw), d_cw >= 30, "dist=%d" % d_cw)
            check("on：panel 阴影带 %s vs base 差异取样点 %d >= 80（utk_shadow 双层模糊落墨）"
                  % (s2a(geom, CARD_SHADOW_BAND), n_sh), n_sh >= 80, "n=%d" % n_sh)
        else:
            check("off：panel 圆角→直角 + 描边→直框，角点 == 白描边 (255,255,255)（dist %d <= 6）" % d_cw,
                  d_cw <= 6, "dist=%d" % d_cw)
            check("off：panel 阴影→无，阴影带 %s vs base 差异取样点 %d == 0" % (s2a(geom, CARD_SHADOW_BAND), n_sh),
                  n_sh == 0, "n=%d" % n_sh)

        # ---- 5b) popup 相位 ----
        pop_in = s2p(geom, POP[0] + 110, POP[1] + 50)                                 # (180,246)
        pop_corner = s2p(geom, POP[0], POP[1])                                        # (70,196)
        pop_arc = s2p(geom, POP[0] + 13, POP[1])                                      # (83,196) = (rt-1, 0)
        d_pin = dist3(rgb_at(popup, pop_in[0], pop_in[1]), rgb_at(base, pop_in[0], pop_in[1]))
        d_pc = dist3(rgb_at(popup, pop_corner[0], pop_corner[1]), rgb_at(popup, pop_in[0], pop_in[1]))
        d_pa = dist3(rgb_at(popup, pop_arc[0], pop_arc[1]), rgb_at(popup, pop_in[0], pop_in[1]))
        n_psh, _, _ = gd.diff_files(os.path.join(tmp, "p2_popup.ppm"),
                                    os.path.join(tmp, "p2_base.ppm"), s2a(geom, POP_SHADOW_BAND))
        check("%s：popup 内点 %s != base（dist %d >= 100；弹层真上屏）" % (args.expect, pop_in, d_pin),
              d_pin >= 100, "dist=%d" % d_pin)
        if exp_on:
            check("on：popup 上圆角角点 %s != 内点（dist %d >= 100；rt=14 把角切掉）" % (pop_corner, d_pc),
                  d_pc >= 100, "dist=%d" % d_pc)
            check("on：popup 角弧描边点 %s != 内点（dist %d >= 30；mixed 描边只在四角弧有边）" % (pop_arc, d_pa),
                  d_pa >= 30, "dist=%d" % d_pa)
            check("on：popup 阴影带 %s vs base 差异取样点 %d >= 60" % (s2a(geom, POP_SHADOW_BAND), n_psh),
                  n_psh >= 60, "n=%d" % n_psh)
        else:
            check("off：popup 圆角→直角，角点 == 内点（dist %d <= 6）" % d_pc, d_pc <= 6, "dist=%d" % d_pc)
            check("off：popup 描边→无，角弧点 == 内点（dist %d <= 6）" % d_pa, d_pa <= 6, "dist=%d" % d_pa)
            check("off：popup 阴影→无，阴影带 vs base 差异取样点 %d == 0" % n_psh, n_psh == 0, "n=%d" % n_psh)

        # ---- 5c) icons 相位 ----
        ic_corner = s2p(geom, ICON_X0, ICON_Y)                                        # (40,64)
        d_ic = dist3(rgb_at(icons, ic_corner[0], ic_corner[1]), rgb_at(base, ic_corner[0], ic_corner[1]))
        row_abs = s2a(geom, ICON_ROW)
        n_ink = mev.dark_pixels(os.path.join(tmp, "p2_icons.ppm"),
                                row_abs[0], row_abs[1], row_abs[0] + row_abs[2], row_abs[1] + row_abs[3])
        tband_abs = s2a(geom, TEXT_BAND)
        n_txt, c_first, c_last = ink_bbox_cols(icons, tband_abs)
        tleft_abs = s2a(geom, TEXT_LEFT)
        n_left, _, _ = ink_bbox_cols(icons, tleft_abs)
        if exp_on:
            check("on：icons 首图标（GLOBE）bbox 角点 %s == base（dist %d <= 6；矢量几何不碰 bbox 角）"
                  % (ic_corner, d_ic), d_ic <= 6, "dist=%d" % d_ic)
            check("on：icons 图标行 %s 暗像素 %d in [200, 4000]（线宽 2 的几何笔画）" % (row_abs, n_ink),
                  200 <= n_ink <= 4000, "n=%d" % n_ink)
            check("on：icons 文本左段 %s 暗像素 %d >= 15（中文 属性 两个 CJK 字形有墨）" % (tleft_abs, n_left),
                  n_left >= 15, "n=%d" % n_left)
            check("on：icons 文本带最右有墨列 %d <= 45（中文 属性 = 2x16px -> 到 x=32 为止）" % c_last,
                  0 <= c_last <= 45, "first=%d last=%d n=%d" % (c_first, c_last, n_txt))
        else:
            check("off：icons 图标→实心方块占位，首图标角点 %s != base（dist %d >= 100）" % (ic_corner, d_ic),
                  d_ic >= 100, "dist=%d" % d_ic)
            check("off：icons 图标行 %s 暗像素 %d >= 5000（8 个 32x32 实心方块 = 8192）" % (row_abs, n_ink),
                  n_ink >= 5000, "n=%d" % n_ink)
            check("off：icons 文本带最右有墨列 %d >= 60（英文 Properties = 10 ASCII x 8px -> 到 x=80）" % c_last,
                  c_last >= 60, "first=%d last=%d n=%d" % (c_first, c_last, n_txt))

        # ---- 5d) 对照矩形（窗口外桌面；三帧都不该变）----
        far_max = 0
        for ph in ("panel", "popup", "icons"):
            n_far, mx_far, _ = gd.diff_files(os.path.join(tmp, "p2_%s.ppm" % ph),
                                             os.path.join(tmp, "p2_base.ppm"), FAR_RECT)
            far_max = max(far_max, n_far)
        check("%s：像素对照矩形 %s（窗口外桌面）三帧 vs base 差异取样点最大 %d <= 20" % (args.expect, FAR_RECT, far_max),
              far_max <= 20, "n=%d" % far_max)

        # ==================== 阶段 6：收尾 ====================
        print("=== 阶段 6：收尾（[P2] done=0 / [PROC64] exit / [ELF64] run cmd）===")
        m_done = wait_re(vm, r"\[P2\] done=0\b", 60, since)
        check("%s：探针收尾 [P2] done=0" % args.expect, m_done is not None,
              m_done.group(0) if m_done else "（缺 [P2] done=0 行）")
        m_exit = wait_re(vm, r"\[PROC64\] exit pid=%d code=0[^\r\n]*" % probe_pid, 30, since)
        check("%s：探针真退场 [PROC64] exit pid=%d code=0（elfrun bg 装载即返回，退出看这条）"
              % (args.expect, probe_pid), m_exit is not None,
              m_exit.group(0) if m_exit else "（缺 pid=%d 的 [PROC64] exit 行）" % probe_pid)
        m_term = wait_re(vm, r"\[ELF64\] run cmd path=/bin/p2probe rc=0 via=proc pid=\d+ code=0[^\r\n]*", 40, since)
        check("%s：elfrun bg 装载见证 [ELF64] run cmd path=/bin/p2probe rc=0 via=proc pid=<n> code=0" % args.expect,
              m_term is not None, m_term.group(0) if m_term else "（缺 [ELF64] run cmd 行）")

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
            for rx in (r"\[P2\][^\r\n]*", r"\[ELF64\][^\r\n]*", r"\[WM\][^\r\n]*",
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
            print("[p2] --keep：保留临时目录 %s" % tmp)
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
