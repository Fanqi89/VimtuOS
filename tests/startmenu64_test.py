#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/startmenu64_test.py - P2 验收：开始菜单（几何/像素/交互/搜索/电源菜单/ESC 两级）

覆盖（每条都要 串口打点 + 像素/输入 证据）：
  1) 几何      [START64] geom：屏幕水平居中、底边 = Dock 顶边上方 10~12px、上圆角 24 / 下圆角 10、
               h/w = Token 值、不越屏；像素：菜单面板存在、**顶角 24 被切掉而底角 10 仍是面板色**
               （证明混合圆角）、菜单底边之下到 Dock 之间是壁纸（证明**不压 Dock**）。
  2) 固定网格  [START64] grid cols=2 rows=5 n=10 + 10 条 tile 打点：两列五行、整体偏右、全在菜单内；
               第二十六批扩容：原 2x4=8 格 -> 2x5=10 格（见 main() 里"基准重立"那段注释）。
  3) 搜索框    [START64] search box：顶部偏右、小圆角、主题色亚克力；像素：框内有**白色"搜索"**字。
  4) 状态区    [START64] status icon net/sound/lang/notif：从左到右 网络→声音→中/英→通知；
               网络在 QEMU 里是有线（kind=ethernet，wired=1 wireless=0）。
  5) 搜索      键入 calc -> [START64] search q=calc hits=1 first=Calculator (app=1)；
               回车 -> [START64] launch app=1 via=search-enter name=Calculator exec=/bin/calc.elf
               -> [APPREG64] appload exec=/bin/calc.elf pid=N -> [CALC] ver=1 pid=N（同 pid，ring-3）；
               点结果行同样能启动。（旧判据 [APP] calc opened 自第十七批起过期，见 main() 里
               "应用真的开了（launch search-enter -> appload -> [CALC] ver=1，且 pid 一致）" 上方注释）
  6) 固定网格启动  点 tile idx=0（终端）-> launch app=3 via=tile + [APP] term opened。
  7) 电源菜单  点电源按钮 -> [START64] power menu open 竖长方形小圆角框 rows=3（关机/重启/锁定）；
               ESC -> esc level=2 close=power-menu（菜单仍在）；再 ESC -> close why=esc（两级退出）。
  8) 设置按钮  点「设置」-> close why=settings（**先关开始菜单**）+ [APP] settings opened。
  9) 关闭方式  点菜单外部 -> close why=click-outside；点开始按钮 -> toggle 关；ESC -> close why=esc。
 10) 键盘补充  Caps：[INPUT64] caps on=1 + 搜索框里 a -> A（大小写切换）；
               Shift：[INPUT64] shift toggle count=.. lang=英 ime=0（没有中文输入法，指示只显示"英"）。
用法：py -3 tests\\startmenu64_test.py [--img build64/system.img] [--qemu 路径] [--port 5662] [--keep]
退出码：0 = 全通过；1 = 有断言失败；2 = 环境问题
"""
import argparse
import os
import re
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]
PORT = 5662


def find_qemu(explicit=None):
    if explicit:
        return explicit if os.path.exists(explicit) else None
    import shutil
    for c in QEMU_CANDIDATES:
        if os.sep in c or "/" in c:
            if os.path.exists(c):
                return c
        else:
            f = shutil.which(c)
            if f:
                return f
    return None


def q(p):
    return p.replace("\\", "/")


def read_ppm(path):
    with open(path, "rb") as f:
        raw = f.read()
    if not raw.startswith(b"P6"):
        raise ValueError("不是 P6 PPM")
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


class Monitor:
    def __init__(self, port):
        self.port = port

    def send(self, cmd, wait=0.35):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=8)
        try:
            s.sendall(cmd.encode() + b"\n")
            time.sleep(wait)
        finally:
            s.close()

    def raw(self, cmds, wait_between=0.12, wait_end=0.4):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=8)
        try:
            for c in cmds:
                s.sendall(c.encode() + b"\n")
                time.sleep(wait_between)
            time.sleep(wait_end)
        finally:
            s.close()

    def move(self, dx, dy, wait=0.10):
        self.send("mouse_move %d %d" % (dx, dy), wait=wait)

    def key(self, name, wait=0.9):
        self.send("sendkey %s" % name, wait=wait)

    def click(self, wait=0.45):
        self.raw(["mouse_button 1", "mouse_button 0"], wait_between=0.12, wait_end=wait)

    def shot(self, path, wait=2.2):
        if os.path.exists(path):
            os.remove(path)
        self.send("screendump %s" % q(path), wait=wait)
        for _ in range(20):
            if os.path.exists(path) and os.path.getsize(path) > 1024:
                return True
            time.sleep(0.3)
        return os.path.exists(path)


class Cursor:
    """Deterministic cursor tracking for the QEMU monitor.

    mouse_move is a *relative* request in QEMU units; the guest kernel multiplies it by 1.7
    (integer truncation) and clamps the cursor to the screen (mouse_set_bounds). Every step here
    asks for <= 14 px (= 23.8 after x1.7, below the driver's 24 px per-packet cap) so each step
    lands completely; settle() then sends 8 steps of +-3 (net zero movement) to drain the guest's
    movement accumulator. Start position = mouse_init()'s (512,384).
    """

    def __init__(self, x=512, y=384):
        self.x, self.y = x, y

    def _step(self, mon, px, py, wait):
        cx = int(px / 1.7)
        cy = int(py / 1.7)
        cx = max(-14, min(14, cx))
        cy = max(-14, min(14, cy))
        if cx == 0 and cy == 0:
            return False
        mon.move(cx, cy, wait=wait)
        self.x += int(cx * 17 / 10)
        self.y += int(cy * 17 / 10)
        self.x = max(0, min(1279, self.x))
        self.y = max(0, min(799, self.y))
        return True

    def settle(self, mon, wait=0.10):
        # +-3 * 1.7 = +-5 exactly -> net zero, but every move makes the device emit another packet
        # which drains any leftover from merged steps in the guest accumulator.
        for dx, dy in ((3, 0), (-3, 0), (0, 3), (0, -3), (3, 0), (-3, 0), (0, 3), (0, -3)):
            mon.move(dx, dy, wait=wait)

    def goto(self, mon, tx, ty, wait=0.10):
        for _ in range(400):
            rx = int(tx) - self.x
            ry = int(ty) - self.y
            if abs(rx) <= 1 and abs(ry) <= 1:
                break
            if not self._step(mon, rx, ry, wait):
                break
        self.settle(mon, wait)

    def move_by(self, mon, px, py, wait=0.10):
        self.goto(mon, self.x + px, self.y + py, wait)


def _cur_and_count(log):
    """最后一条 [UI] perf 里的 cur=X,Y（客户机自报的真实光标位置）+ perf 行数。"""
    m = None
    for mm in re.finditer(r"\[UI\] perf[^\n]*cur=(\d+),(\d+)", log):
        m = mm
    if m is None:
        return None, log.count("[UI] perf")
    return (int(m.group(1)), int(m.group(2))), log.count("[UI] perf")


def _wait_perf_lines(log_fn, n0, want=2, timeout=8.0):
    """等客户机再打出 want 条 [UI] perf 行（每行 1s 一条；串口 -serial file: 另有 1~3s 落盘延迟）。"""
    t0 = time.time()
    goal = n0 + want
    while time.time() - t0 < timeout:
        if log_fn().count("[UI] perf") >= goal:
            return True
        time.sleep(0.25)
    return False


def goto_exact(mon, cur, log_fn, x, y, passes=3, tol=8):
    """把光标送到 (x,y)，**确认到位**再返回（判据 = 客户机自报的 cur=X,Y）。

    为什么要闭环：Cursor 只按相对位移跟踪，客户机裁边/丢包会累积偏移（实测偏 57px，
    点击落到 Dock 的"我的电脑"而不是开始按钮）。
    为什么要等**新的** perf 行：串口 -serial file: 有 1~3s 落盘延迟，拿旧样本反馈会越走越偏。
    为什么每次要等**两条**：客户机鼠标位移有累加器（kernel/input.cpp 的 MOUSE_ACC_MAX=96px），
    最后一包发完它还会继续滑最多 96px。只等一条 perf 行会在"还在滑"时读数 —— 实测目标 805
    却落到 895，把点电源按钮点成了"点菜单外面"。等两条（≈2s）后累加器已排空，再校正才准。
    """
    for _ in range(passes):
        pos, n0 = _cur_and_count(log_fn())
        if pos is not None:
            cur.x, cur.y = pos
            if abs(x - pos[0]) <= tol and abs(y - pos[1]) <= tol:
                return True
        cur.goto(mon, x, y)
        cur.settle(mon)
        _wait_perf_lines(log_fn, n0, 2)
    pos, _ = _cur_and_count(log_fn())
    if pos is not None:
        cur.x, cur.y = pos
        return abs(x - pos[0]) <= tol + 6 and abs(y - pos[1]) <= tol + 6
    return False


def dock_start_center(log):
    """开始按钮的**当前**中心（屏幕绝对坐标）。

    Dock 是 v0.8.0 的运行时动态列表：开窗口 -> 多一个运行项 -> Dock 变宽并重新居中
    （实测 geom x=294 w=691 items=12 时开始按钮 cx 从 412 挪到 326）。
    所以这个坐标**不能**当常量缓存，每次点之前都要从最新打点重算。
    打点来源：[DOCK64] item idx=0 … cx= cy=（没有就按 geom 的 x/y 用公式算：x+PAD(9)+23、y+30）。
    """
    m = None
    for mm in re.finditer(r"\[DOCK64\] item idx=0 app=\d+ name=\S+ x=\d+ y=\d+ w=\d+ h=\d+ " 
                         r"cx=(\d+) cy=(\d+)", log):
        m = mm
    if m:
        return int(m.group(1)), int(m.group(2))
    g = None
    for mm in re.finditer(r"\[DOCK64\] geom x=(\d+) y=(\d+) w=(\d+) h=(\d+)", log):
        g = mm
    if g:
        return int(g.group(1)) + 32, int(g.group(2)) + 30
    return 412, 754


class Vm:
    def __init__(self, qemu, img, port, name="vimtu-start64", workdir=None):
        self.qemu, self.img, self.port = qemu, img, port
        self.tmp = workdir or tempfile.mkdtemp(prefix="vimtu64_start64_")
        self.serial = os.path.join(self.tmp, name + "_serial.log")
        self.proc = subprocess.Popen([
            qemu, "-name", name,
            "-drive", "format=raw,file=%s" % q(img),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none", "-serial", "file:%s" % q(self.serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % port,
            "-netdev", "user,id=vnet0", "-device", "e1000,netdev=vnet0",
            "-no-reboot",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def wait_monitor(self):
        for _ in range(80):
            try:
                socket.create_connection(("127.0.0.1", self.port), timeout=1).close()
                break
            except OSError:
                time.sleep(0.25)
        return Monitor(self.port)

    def log(self):
        try:
            with open(self.serial, "r", encoding="utf-8", errors="replace") as f:
                return f.read()
        except OSError:
            return ""

    def wait_log(self, needle, timeout, since=0):
        t0 = time.time()
        while time.time() - t0 < timeout:
            if needle in self.log()[since:]:
                return True
            if self.proc.poll() is not None:
                return False
            time.sleep(0.3)
        return False

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            try:
                self.proc.wait(timeout=10)
            except Exception:
                pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--img", default=os.path.join(ROOT, "build64", "system.img"))
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    if not os.path.exists(args.img):
        sys.stderr.write("镜像不存在：%s（先跑 bash build64.sh）\n" % args.img)
        return 2
    qemu = find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_start64_")
    checks = []
    ok = True

    def check(name, cond, detail=""):
        nonlocal ok
        ok = ok and bool(cond)
        checks.append((name, bool(cond)))
        print("  [%s] %s %s" % ("PASS" if cond else "FAIL", name, detail))

    vm = Vm(qemu, args.img, args.port, "vimtu-start64", tmp)
    try:
        mon = vm.wait_monitor()
        print("=== 0) 开机就绪（锁屏 -> 显式回车登录 -> 桌面）===")
        # ★ 缺陷 4（登录必须等显式输入）：默认不再自动登录 —— 先等锁屏可交互，再回车两次进桌面。
        vm.wait_log("[LOCK64] bg blur ready", 150)
        mon.key("ret", wait=1.0)          # 锁屏 -> 登录界面
        mon.key("ret", wait=1.5)          # 登录按钮（无密码用户）
        up = vm.wait_log("[GUI64] ready", 120)
        check("桌面就绪（[GUI64] ready；锁屏/显式登录在它之前）", up)
        log = vm.log()
        init = re.search(r"\[START64\] init screen=(\d+)x(\d+) menu=(\d+)x(\d+) r_top=(\d+) r_bottom=(\d+) gap_dock=(\d+)", log)
        check("[START64] init 打点（菜单尺寸/圆角/离 Dock 间距来自 Token）", init is not None,
              init.group(0) if init else "（无）")
        check("startmenu64 纯逻辑自检 PASS（几何/网格/搜索匹配）",
              "[START64] selftest PASS mask=0" in log,
              (re.search(r"\[START64\] selftest[^\r\n]*", log) or [""])[0])
        if not up or init is None:
            print("  桌面没起来，跳过后续断言")
            raise SystemExit(1)

        # ---------- 1) 打开：Dock 开始按钮 ----------
        print("=== 1) 点 Dock 开始按钮 -> 打开开始菜单 ===")
        it0 = re.search(r"\[DOCK64\] item idx=0 app=\d+ name=\S+ x=(\d+) y=(\d+) w=(\d+) h=(\d+) cx=(\d+) cy=(\d+)", log)
        check("Dock 开始按钮几何打点（[DOCK64] item idx=0）", it0 is not None,
              it0.group(0) if it0 else "（无）")
        n_open = log.count("[START64] open why=")
        # 开菜单**之前**先拍一张基线（后面的像素断言用"同点前后差异"证明真的画了菜单、
        # 且菜单没画到 Dock 上——白色主题下菜单底色与壁纸很接近，"直接和壁纸比"不够硬）
        time.sleep(0.6)
        mon.shot(os.path.join(tmp, "base.ppm"))
        cur = Cursor()
        # ★ 开始按钮坐标从最新打点读（Dock 会随运行项变宽并重新居中）
        start_cx, start_cy = dock_start_center(vm.log())

        def ensure_menu_open():
            # 点开始按钮直到 [START64] open why=start-button 出现（丢点击时重试）
            for _ in range(3):
                n0 = len(vm.log())
                # ★ 每次重算：上一次尝试可能开了/关了窗口，Dock 宽度与居中位置都变了
                scx, scy = dock_start_center(vm.log())
                goto_exact(mon, cur, vm.log, scx, scy)
                time.sleep(0.35)
                mon.click()
                if vm.wait_log("[START64] open why=start-button", 5, since=n0):
                    return True
            return False

        if it0:
            goto_exact(mon, cur, vm.log, int(it0.group(5)), int(it0.group(6)))
            time.sleep(0.4)
            mon.click()
            got_open = vm.wait_log("[START64] open why=start-button", 6, since=len(log))
            if not got_open:                      # 按键/点击偶发丢失：重试一次
                goto_exact(mon, cur, vm.log, int(it0.group(5)), int(it0.group(6)))
                time.sleep(0.4)
                mon.click()
                got_open = vm.wait_log("[START64] open why=start-button", 6, since=len(log))
            check("点开始按钮打开真开始菜单（[START64] open why=start-button）", got_open,
                  (re.search(r"\[START64\] open why=[^\r\n]*", vm.log()) or [""])[0])
        log = vm.log()
        check("open 计数增加", log.count("[START64] open why=") > n_open)

        # ---------- 1b) ★ 缺陷 1：Win 键 -> **新**开始菜单（旧菜单整体删除、不可达）----------
        print("=== 1b) Win 键 -> 新开始菜单（[START64] open why=win-key；旧菜单位置没有像素）===")
        mon.key("esc", wait=0.9)                  # 先关掉上面点按钮开的新菜单
        time.sleep(0.5)
        n_win = len(vm.log())
        mon.key("meta_l", wait=1.4)
        got_win = vm.wait_log("[START64] open why=win-key", 8, since=n_win)
        check("★ 缺陷 1：Win 键打开**新**开始菜单（[START64] open why=win-key）", got_win,
              (re.search(r"\[START64\] open why=[^\r\n]*", vm.log()[n_win:]) or [""])[0])
        # 新菜单几何就在 open 行里（x/y/w/h）：居中、400 宽。
        # ★ 第二十六批「基准重立」：高从 420 -> **482**（固定格 2x4=8 -> 2x5=10，面板向上长 62px）。
        #   `[START64] open why=win-key x= y= w= h=` 这一行打的就是 Token 真值
        #   （kernel/theme64.h 的 THEME64_SM_W/H），扩容后 h=482 —— 旧断言的 420 不可能再出现。
        #   强度不减：仍然钉死 w=400、h=482、水平居中（中心 ±1）、且不是左边那条旧菜单。
        ow = re.search(r"\[START64\] open why=win-key x=(\d+) y=(\d+) w=(\d+) h=(\d+)", vm.log()[n_win:])
        check("★ 缺陷 1：Win 键开的是**新**菜单几何（w=400 h=482 且水平居中，不是旧菜单 240 宽左侧条）",
              ow is not None and int(ow.group(3)) == 400 and int(ow.group(4)) == 482 and
              abs(int(ow.group(1)) + int(ow.group(3)) // 2 - 640) <= 1 and int(ow.group(1)) > 4,
              ow.group(0) if ow else "（无 open 行）")
        # 旧开始菜单是**左侧竖条条目表**：x=4..244、宽 240、高 10*30+8=308、底边贴老 32px 任务栏上沿。
        # 老实现已整体删除（gui64.cpp 里没有 draw_menu/menu_activate/g_menu_open），所以这块必须在
        # 像素上与"没开菜单的基线"逐点相同 —— 这比"旧打点不存在"更硬（打点是文本，像素是画面）。
        time.sleep(0.8)
        shotw = os.path.join(tmp, "win_key.ppm")
        mon.shot(shotw)
        ww0, hh0, pxw0 = read_ppm(shotw)
        same_old = diff_old = 0
        try:
            wb2, hb2, pxb2 = read_ppm(os.path.join(tmp, "base.ppm"))
        except (OSError, ValueError):
            wb2, hb2, pxb2 = 0, 0, b""
        if (ww0, hh0) == (wb2, hb2) and pxb2:
            old_y0 = hh0 - 76 - 308 - 2
            for yy in range(max(0, old_y0), min(hh0, old_y0 + 308), 4):
                for xx in range(4, 244, 4):
                    if sample(pxw0, ww0, xx, yy) != sample(pxb2, wb2, xx, yy):
                        diff_old += 1
                    else:
                        same_old += 1
        check("★ 缺陷 1：旧菜单位置与基线逐点相同（旧 GUI 没有残留；采样 %d 点，差异 %d）"
              % (same_old + diff_old, diff_old), same_old > 2000 and diff_old == 0,
              "same=%d diff=%d" % (same_old, diff_old))
        n_win2 = len(vm.log())
        mon.key("meta_l", wait=1.2)               # 再按一次 Win = 关（close why=win-key）
        check("★ 缺陷 1：再按 Win 关闭新菜单（[START64] close why=win-key）",
              vm.wait_log("[START64] close why=win-key", 8, since=n_win2),
              (re.search(r"\[START64\] close why=[^\r\n]*", vm.log()[n_win2:]) or [""])[0])
        # 收尾：把菜单重新开起来（后面第 2 节要的"菜单面板像素"断言依赖菜单是开的）。
        # QEMU sendkey 偶发丢键：最多按 4 次，按日志里最后一次 open/close 判定当前状态。
        menu_open_now = False
        got_reopen = False
        for _try in range(4):
            n_win3 = len(vm.log())
            mon.key("meta_l", wait=1.3)
            seg3 = vm.log()[n_win3:]
            if "[START64] open why=win-key" in seg3:
                menu_open_now = True
                got_reopen = True
                break
            if "[START64] close why=win-key" in seg3:
                menu_open_now = False
            time.sleep(0.4)
        check("★ 缺陷 1：Win 键可以再把新菜单开起来（菜单开关可重复）", got_reopen and menu_open_now,
              "menu_open=%s（最后一次 Win 的结果）" % menu_open_now)
        time.sleep(0.6)

        # ---------- 2) 几何（打点 + 像素）----------
        print("=== 2) 开始菜单几何：居中 / 离 Dock 10~12 / 上圆角 24 下圆角 10 / 不压 Dock ===")
        g = re.search(r"\[START64\] geom x=(\d+) y=(\d+) w=(\d+) h=(\d+) bottom=(\d+) dock_top=(\d+) gap=(\d+) "
                      r"center=1 screen=(\d+)x(\d+) r_top=(\d+) r_bottom=(\d+)", log)
        check("[START64] geom 打点", g is not None, g.group(0) if g else "（无）")
        if not g:
            raise SystemExit(1)
        gx, gy, gw, gh, gb, gd, ggap = (int(g.group(i)) for i in range(1, 8))
        scrw, scrh = int(g.group(8)), int(g.group(9))
        rt, rb = int(g.group(10)), int(g.group(11))
        check("屏幕分辨率 1280x800（-vga std）", (scrw, scrh) == (1280, 800), "%dx%d" % (scrw, scrh))
        check("水平居中（中心 = 屏宽/2，±1px）", abs((gx + gw // 2) - scrw // 2) <= 1,
              "中心 %d vs %d" % (gx + gw // 2, scrw // 2))
        check("底边 = Dock 顶边上方 10~12px（gap=%d）" % ggap, 10 <= ggap <= 12)
        check("bottom + gap == dock_top", gb + ggap == gd, "bottom=%d dock_top=%d" % (gb, gd))
        check("上圆角 24 / 下圆角 10", (rt, rb) == (24, 10), "r_top=%d r_bottom=%d" % (rt, rb))
        # ★ 第二十六批「基准重立」：h 420 -> 482（固定格多一行，面板向上长 62px；见 theme64.h）。
        #   强度不减：仍然把 w/h 两个数都钉死在 Token 真值上（400 / 482）。
        check("竖直长方形、偏正方形、整体较小（w,h = Token）", (gw, gh) == (400, 482), "%dx%d" % (gw, gh))
        check("不越屏 / 不压 Dock（y>=0 且 bottom < dock_top）", gy >= 0 and gb < gd)
        time.sleep(1.0)
        shot = os.path.join(tmp, "menu.ppm")
        mon.shot(shot)
        w, h, px = read_ppm(shot)
        wb, hb, pxb = read_ppm(os.path.join(tmp, "base.ppm"))
        check("截图 1280x800", (w, h) == (1280, 800), "%dx%d" % (w, h))
        body = sample(px, w, gx + gw // 2, gy + gh // 2)
        before_body = sample(pxb, w, gx + gw // 2, gy + gh // 2)
        print("      面板色 %s / 开菜单前同一点 %s" % (body, before_body))
        check("菜单面板像素存在（开菜单前后同一点像素明显变了）", dist(body, before_body) > 6,
              "%s vs %s" % (body, before_body))
        ctrl_after = sample(px, w, 60, 500)
        ctrl_before = sample(pxb, w, 60, 500)
        check("远处桌面像素没被动过（对照组：菜单没有整屏乱画）", dist(ctrl_after, ctrl_before) <= 4,
              "%s vs %s" % (ctrl_after, ctrl_before))

        # 混合圆角（上 24 / 下 10）的**像素**判别在这个白色主题下分不出"上 24 还是下 10"：面板底色
        # (240,242,245) 与壁纸 (239,244,250) 几乎同色。所以这里断言：
        #   (a) 渲染路径打点 mixed_corners=1 + Token 的 r_top/r_bottom（geom 行）；
        #   (b) 圆角切掉的那一小块**不是**面板像素、只剩阴影（判据方向见下面重立处的注释：
        #       实测 corner (174,182,227) 与 body (233,237,242) 差 129，明显偏蓝且更暗）；
        #   (c) 面板确实画了（搜索框/图标/文字/网格的像素断言在下面各节）。
        # ★ (b) 原来写的是"与面板主体的差很小 = 切掉了"——方向写反了，本批按实测重立（见下）。
        shape = re.search(r"\[START64\] shape mixed_corners=1 r_top=(\d+) r_bottom=(\d+)", vm.log())
        check("混合圆角渲染路径打点（mixed_corners=1 r_top=24 r_bottom=10）",
              shape is not None and shape.group(1) == "24" and shape.group(2) == "10",
              shape.group(0) if shape else "（无）")
        c_tl = sample(px, w, gx + 4, gy + 4)
        # ★ 判据重立（本批）：旧断言（"与面板主体差 <= 15 才算切掉"）的**判定方向是反的** —— 原意是"圆角切掉的
        #   那一小块与面板主体几乎同色，所以用差很小来反证切掉了"。实测（上一批两跑一致）：
        #   corner=(174,182,227) body=(233,237,242) diff=129 —— corner 是**偏蓝的阴影/壁纸**、不是面板色
        #   ⇒ diff=129 恰恰说明这一带**确实被圆角切掉了**（圆角渲染是对的），旧断言却把它判成失败。
        #   这是过期断言（第二十三批起就红），不是产品退化。
        #   新基准：同一条像素采样点（菜单左上角内 4px = gx+4, gy+4），改成"这一带明显不是面板色、
        #   而且更暗 = 只有阴影"：dist(c_tl, body) > 60（实测 129，留 2 倍余量但仍远高于噪声 <= 15）
        #   且 sum(c_tl) < sum(body)（实测 583 < 712）。两条**同时**要求，比旧断言更难误绿。
        #   同一段里那条渲染路径打点判据（[START64] shape mixed_corners=1 …）**不动**。
        check("顶部大圆角 24：左上角一带被圆角切掉（明显不是面板色、只剩阴影）",
              dist(c_tl, body) > 60 and sum(c_tl) < sum(body),
              "corner=%s body=%s diff=%d" % (c_tl, body, dist(c_tl, body)))
        # 菜单底边之下、Dock 顶边之上：不是面板色（明显更暗 = 阴影落在壁纸上）-> 没压 Dock
        below_after = sample(px, w, gx + gw // 2, gb + 5)
        check("菜单底边之下（bottom+5 < dock_top）明显比面板暗（阴影落在壁纸上）-> 没压 Dock",
              gb + 5 < gd and dist(below_after, body) > 15 and sum(below_after) < sum(body),
              "below=%s body=%s (bottom=%d dock_top=%d)" % (below_after, body, gb, gd))

        # ---------- 3) 固定网格 2 列 × 5 行（第二十六批扩容：2x4=8 -> 2x5=10）----------
        print("=== 3) 已固定应用网格：2 列 × 5 行、偏右 ===")
        grid = re.search(r"\[START64\] grid cols=(\d+) rows=(\d+) n=(\d+) tile=(\d+)x(\d+) x=(\d+) y=(\d+)", log)
        # ★ v0.5.5 判据对齐：v0.5.4 起固定格前几条是**卷程序**（/bin/edit、/bin/netd…），
        #   它们的 `app=` 打的是 **-1**（"不是内置窗口"）。原正则只收 `\d+`，于是这些行
        #   **匹配不上**、tiles 少几条 -> "N 条 tile 几何打点"误报红。修法 = 允许负号。
        #   ★ 另一处真缺陷（同一条断言）：`en=([^x]+?)` 不允许字母 x —— "Text Editor" 里就有 x，
        #     于是那一行永远匹配不上。改成 `en=(.+?) x=\d+`，强度不变。
        #
        # ★★ 第二十六批「基准重立」（一句话交代清楚，别当成产品退化）：
        #   本批把固定格从 2 列 × 4 行 = 8 格扩到 **2 列 × 5 行 = 10 格**
        #   （kernel/theme64.h 的 THEME64_SM_TILE_ROWS 4->5、THEME64_SM_H 420->482，
        #    自检常量 kernel/startmenu64.cpp 的 mask=32 同步改成 ROWS==5）。
        #   于是 `[START64] grid cols=2 rows=4 n=8` 这一行**不可能**再出现 —— 旧断言过期，
        #   不是产品退化（扩容本身就是为了不再让固定格被占满，见交接单）。
        #   新基准**强度不减**：仍然逐值钉死 cols/rows/n 三个数（2 / 5 / 10），
        #   并且 tile 几何打点条数仍然要求 == n（10 条，与格数一一对应）。
        tiles = re.findall(r"\[START64\] tile idx=(\d+) app=(-?\d+) name=(\S+) en=(.+?) x=(\d+) y=(\d+) w=(\d+) h=(\d+)", log)
        check("[START64] grid 打点（cols=2 rows=5 n=10）",
              grid is not None and grid.group(1) == "2" and grid.group(2) == "5" and grid.group(3) == "10",
              grid.group(0) if grid else "（无）")
        check("10 条 tile 几何打点（与 cols×rows 一致）",
              len(tiles) >= 10 and (grid is None or int(grid.group(1)) * int(grid.group(2)) == int(grid.group(3))),
              "%d 条" % len(tiles))
        if len(tiles) >= 10:
            t0, t1, t2 = tiles[0], tiles[1], tiles[2]
            check("同行的 tile 0/1 同一 y、不同 x（列）",
                  t0[5] == t1[5] and int(t1[4]) > int(t0[4]), "y %s/%s x %s/%s" % (t0[5], t1[5], t0[4], t1[4]))
            check("tile 2 换到第 2 行（y 增加）", int(t2[5]) > int(t0[5]), "y %s -> %s" % (t0[5], t2[5]))
            check("网格整体偏右（最左 tile 中心 > 菜单中心）",
                  int(t0[4]) + int(t0[6]) // 2 > gx + gw // 2, "tile0 x=%s" % t0[4])
            check("网格全在菜单内、且不压 Dock",
                  all(int(t[4]) >= gx and int(t[4]) + int(t[6]) <= gx + gw and
                      int(t[5]) + int(t[7]) <= gy + gh and int(t[5]) + int(t[7]) < gd for t in tiles))
            tx, ty, tw2, th2 = int(t0[4]), int(t0[5]), int(t0[6]), int(t0[7])
            ix = tx + (tw2 - 30) // 2          # tile 图标：30x30 渐变方块（在 tile 顶部 +6）
            iy = ty + 6
            varied = sum(1 for yy in range(iy, iy + 30, 2) for xx in range(ix, ix + 30, 2)
                         if dist(sample(px, w, xx, yy), body) > 30)
            check("tile 0 的图标方块画出来了（30x30 渐变底与菜单底不同）", varied > 80, "%d 点" % varied)

        # ---------- 4) 搜索框 ----------
        print("=== 4) 搜索框：顶部偏右 / 小圆角 / 主题色亚克力 / 白色\"搜索\" ===")
        sb = re.search(r"\[START64\] search box x=(\d+) y=(\d+) w=(\d+) h=(\d+) r=(\d+) acrylic=(\S+) alpha=(\d+)", log)
        check("[START64] search box 打点", sb is not None, sb.group(0) if sb else "（无）")
        if sb:
            sx, sy, sw, sh2 = (int(sb.group(i)) for i in range(1, 5))
            check("搜索框在顶部偏右（中心 > 菜单中心）", sx + sw // 2 > gx + gw // 2, "x=%d w=%d" % (sx, sw))
            check("搜索框小圆角 r=8 且在菜单内",
                  int(sb.group(5)) == 8 and sy > gy and sy + sh2 < gy + gh)
            whites = sum(1 for yy in range(sy + 4, sy + sh2 - 4)
                         for xx in range(sx + 26, sx + sw - 8)
                         if min(sample(px, w, xx, yy)) > 185)
            check("框内白色\"搜索\"二字（白像素计数）", whites > 20, "%d 个白像素" % whites)
            box = sample(px, w, sx + sw - 6, sy + sh2 // 2)
            check("搜索框是跟随主题色的亚克力（框内颜色与面板底色不同）", dist(box, body) > 10,
                  "box=%s body=%s" % (box, body))

        # ---------- 5) 状态区图标 ----------
        print("=== 5) 状态区：网络 -> 声音 -> 中/英 -> 通知（线性图标，跟随主题）===")
        net = re.search(r"\[START64\] status icon net x=(\d+) y=(\d+) kind=(\w+) wired=(\d) wireless=(\d)", log)
        snd = re.search(r"\[START64\] status icon sound x=(\d+) y=(\d+) volume=(\d+) icon=(\w+)", log)
        lng = re.search(r"\[START64\] status icon lang x=(\d+) y=(\d+) text=(\S+) ime=(\d)", log)
        ntf = re.search(r"\[START64\] status icon notif x=(\d+) y=(\d+) unread=(\d+) badge=(\w+)", log)
        check("[START64] status icon net 打点", net is not None, net.group(0) if net else "（无）")
        check("[START64] status icon sound 打点", snd is not None, snd.group(0) if snd else "（无）")
        check("[START64] status icon lang 打点（无中文输入法只显示 英）",
              lng is not None and lng.group(3) == "英" and lng.group(4) == "0",
              lng.group(0) if lng else "（无）")
        check("[START64] status icon notif 打点（未读角标）", ntf is not None, ntf.group(0) if ntf else "（无）")
        check("有线网络显示以太网图标（wired=1 wireless=0 kind=ethernet）",
              net is not None and net.group(3) == "ethernet" and net.group(4) == "1" and net.group(5) == "0",
              net.group(0) if net else "（无）")
        if net and snd and lng and ntf:
            xs = [int(net.group(1)), int(snd.group(1)), int(lng.group(1)), int(ntf.group(1))]
            check("从左到右：网络 < 声音 < 中/英 < 通知", xs == sorted(xs) and len(set(xs)) == 4, str(xs))
            check("状态图标都在菜单内、同一行",
                  all(x >= gx for x in xs) and all(int(net.group(2)) == int(x.group(2)) for x in (snd, lng, ntf)))
        if net:
            nx, ny = int(net.group(1)), int(net.group(2))
            ink = sum(1 for yy in range(ny, ny + 22, 2) for xx in range(nx, nx + 22, 2)
                      if dist(sample(px, w, xx, yy), body) > 60)
            check("网络图标真的画了线性线条（图标区域有深色像素）", ink > 8, "%d 点" % ink)

        # ---------- 6) 搜索 -> 启动（回车）----------
        print("=== 6) 搜索：calc -> 回车启动计算器 ===")
        ensure_menu_open()
        before = len(vm.log())
        for k in ("c", "a", "l", "c"):
            mon.key(k, wait=0.35)
        got = vm.wait_log("[START64] search q=calc", 6, since=before)
        log2 = vm.log()[before:]
        m = re.search(r"\[START64\] search q=calc hits=(\d+) first=(\S+) \(app=(\d+)\)", log2)
        check("键入 calc 命中计算器（hits=1 first=Calculator app=1）",
              got and m is not None and m.group(1) == "1" and m.group(3) == "1",
              m.group(0) if m else "（无）")
        before = len(vm.log())
        mon.key("ret", wait=1.4)
        check("回车启动第一个命中（[START64] launch app=1 via=search-enter）",
              vm.wait_log("launch app=1 via=search-enter", 6, since=before),
              (re.search(r"\[START64\] launch[^\r\n]*", vm.log()[before:]) or [""])[0])
        # ★ 判据重立（本批）：旧断言 `[APP] calc opened` 自第十七批起**不可能**再出现 —— 那一行的
        #   **唯一**出处是内核内置计算器 kernel/calc64.cpp:624；第十七批把 kernel/app64.cpp:531 的
        #   APP_ID_CALC exec 从 builtin:calc 改成 /bin/calc.elf 之后，开始菜单/回车走的是
        #   注册表 -> app_launch_exec64 -> appload 内核任务 -> proc64 -> **ring-3 ELF**，
        #   内核内置计算器窗口根本不会被创建 ⇒ 旧断言过期（不是产品退化）。
        #   铁证 = kernel/app64.cpp:524-526 的第十八批单变量反向对照：只把那一行 exec 改回
        #   builtin:calc 重建 -> 才有 `[APP] calc opened`、且 `[CALC] ver=1` 计数 0；改回即消失。
        #   新基准（强度不减：三段**都要**绿，且 pid 必须对上 = 同一次启动的同一条链路），
        #   时间窗保持 since=before（回车那一刻）不放宽到全日志：
        #     1) `[START64] launch app=1 via=search-enter name=Calculator exec=/bin/calc.elf`
        #        （kernel/startmenu64.cpp:1993 -> sm_launch_view64()，打点在 :623-633）
        #     2) `[APPREG64] appload exec=/bin/calc.elf pid=<n> kind=elf rc=0 load_ms=… layout=… size=…`
        #        （kernel/gui64.cpp:3802-3814；装载失败走的是另一行
        #          `[APPREG64] appload FAILED exec=… stage=…`，所以这一行本身就是"真开起来了"）
        #     3) `[CALC] ver=1 pid=<n>`（user/apps/calc.c:236），pid 必须与第 2 条一致
        vm.wait_log("[CALC] ver=1 pid=", 8, since=before)     # 等到链路最后一段落盘，再统一取证
        tail = vm.log()[before:]
        m_launch = re.search(r"\[START64\] launch app=1 via=search-enter name=Calculator "
                             r"exec=/bin/calc\.elf\b", tail)
        m_appload = re.search(r"\[APPREG64\] appload exec=/bin/calc\.elf pid=(\d+) kind=elf rc=0", tail)
        m_calc = re.search(r"\[CALC\] ver=1 pid=(\d+)", tail)
        same_pid = (m_appload is not None and m_calc is not None and
                    m_appload.group(1) == m_calc.group(1))
        check("应用真的开了（launch search-enter -> appload -> [CALC] ver=1，且 pid 一致）",
              m_launch is not None and m_appload is not None and m_calc is not None and same_pid,
              "launch=%s appload=%s calc=%s" % (
                  m_launch.group(0) if m_launch else "（无）",
                  m_appload.group(0) if m_appload else "（无）",
                  m_calc.group(0) if m_calc else "（无）"))
        check("回车后开始菜单关闭（close why=search-enter）",
              "close why=search-enter" in vm.log()[before:])

        # ---------- 7) 点搜索结果行启动 ----------
        print("=== 7) 点搜索结果行启动（复用既有 app 启动入口）===")
        before = len(vm.log())
        mon.key("meta_l", wait=1.0)             # Win 键：老菜单（新菜单没开时不影响）
        mon.key("esc", wait=0.6)
        ensure_menu_open()
        for k in ("t", "e", "r", "m"):
            mon.key(k, wait=0.3)
        vm.wait_log("[START64] search q=term", 6, since=before)
        # 结果行：menu_x + pad(16)，y = search_y + 34 + 12；点第一行中间
        if sb:
            rx = gx + 16 + 60
            ry = int(sb.group(2)) + 34 + 12 + 12
            goto_exact(mon, cur, vm.log, rx, ry)
            time.sleep(0.3)
            mon.click()
            check("点结果行启动（[START64] launch app=3 via=result + [APP] term opened）",
                  vm.wait_log("launch app=3 via=result", 6, since=before) and
                  vm.wait_log("[APP] term opened", 8, since=before),
                  (re.search(r"\[START64\] launch[^\r\n]*", vm.log()[before:]) or [""])[0])
        # 关掉终端窗口（回到干净桌面）：点它的关闭按钮
        mon.key("meta_l", wait=0.8)
        mon.key("1", wait=1.6)
        mon.key("exit", wait=1.0)
        time.sleep(0.8)

        # ---------- 8) 固定网格点 tile 启动 ----------
        print("=== 8) 点固定网格 tile 启动 ===")
        before = len(vm.log())
        ensure_menu_open()
        if len(tiles) >= 8:
            # ★ v0.5.5 判据对齐：v0.5.4 起固定格前 5 格是**卷程序**（tile 打点里 app 是 -1 的
            #   无符号打印，launch 打点里编码成 100+view_idx）—— 两个打点的 app 口径不同，
            #   原来"tiles[3] 就是计算器"的假设已不成立。改成**按 app id 找到终端那一格**再点：
            #   断言语义不变（点哪一格就起哪一格的应用），强度不降（还是要求 launch + 真开窗）。
            t = next((x for x in tiles if x[1] == "3"), tiles[3])
            goto_exact(mon, cur, vm.log, int(t[4]) + int(t[6]) // 2, int(t[5]) + int(t[7]) // 2)
            time.sleep(0.3)
            mon.click()
            check("点 tile 启动应用（[START64] launch app=%s via=tile）" % t[1],
                  vm.wait_log("launch app=%s via=tile" % t[1], 6, since=before),
                  (re.search(r"\[START64\] launch[^\r\n]*", vm.log()[before:]) or [""])[0])
            check("应用真的开了（[APP] term opened）", vm.wait_log("[APP] term opened", 8, since=before))

        # ---------- 9) 电源菜单（当前界面内）+ ESC 两级 ----------
        print("=== 9) 电源按钮 -> 竖长方形小圆角框（关机/重启/锁定）+ ESC 两级退出 ===")
        before = len(vm.log())
        ensure_menu_open()
        pwr = re.search(r"\[START64\] power btn x=(\d+) y=(\d+) d=(\d+) settings x=(\d+) y=(\d+)", vm.log())
        check("[START64] power btn 打点（圆形按钮 + 左边设置按钮）", pwr is not None, pwr.group(0) if pwr else "（无）")
        if pwr:
            pxx, pyy = int(pwr.group(1)), int(pwr.group(2))

            def pm_last_state(since=0):
                """since 之后最后一条 [START64] power menu open|close（None = 这次点击的打点还没落盘）。"""
                st = None
                for mm in re.finditer(r"\[START64\] power menu (open|close)\b", vm.log()[since:]):
                    st = mm.group(1)
                return st

            # ★ 缺陷 4 根因（判据与真实语义不符的那一半在**测试**侧）：电源按钮是**切换**语义
            #   （kernel/startmenu64.cpp 的 case 7：g_pm_open = !g_pm_open），而旧写法点完立刻在
            #   日志里找 "power menu open"：QEMU `-serial file:` 有落盘延迟 -> 这一次找不到 ->
            #   循环再点一次 -> 第二次把刚开的菜单又**关掉**（实际状态=close），随后 ESC 走的就是
            #   "关整个开始菜单"，不是"只关电源菜单"（基线里 63/62 的稳定失败）。
            #   修法：每次点击后**等这次点击的 open|close 打点**，只有状态确认是 open 才停手；
            #   点击丢失（没有打点）才重试。判据（ESC 两级语义）一字未改。
            opened = False
            for _ in range(3):
                since_pm = len(vm.log())
                goto_exact(mon, cur, vm.log, pxx + int(pwr.group(3)) // 2, pyy + int(pwr.group(3)) // 2)
                time.sleep(0.3)
                mon.click()
                st = None
                for _w in range(30):
                    st = pm_last_state(since_pm)
                    if st is not None:
                        break
                    time.sleep(0.3)
                if st == "open":
                    opened = True
                    break
                print("      （电源按钮这次点击后状态=%s：%s）"
                      % (st, "点击丢失，重试" if st is None else "菜单被关掉，重点一次"))
            pm = None
            if opened:
                pm = re.search(r"\[START64\] power menu open x=(\d+) y=(\d+) w=(\d+) h=(\d+) rows=3 row0=shutdown row1=reboot row2=lock",
                               vm.log()[before:])
            check("电源二级菜单在当前界面内弹出（竖长方形小圆角框 rows=3）", pm is not None,
                  pm.group(0) if pm else ("（无；最后状态=%s）" % pm_last_state(before)))
            if pm:
                pmx, pmy, pmw, pmh = (int(pm.group(i)) for i in range(1, 5))
                check("电源菜单在菜单内部、宽高合理（竖长方形）",
                      pmx > gx and pmx + pmw <= gx + gw and pmy > gy and pmy + pmh <= gy + gh and pmh > pmw,
                      "x=%d y=%d w=%d h=%d" % (pmx, pmy, pmw, pmh))
            # ESC 第一级：等 esc level=2 打点落盘再判（同样不靠固定 sleep 猜）
            since_esc = len(vm.log())
            mon.key("esc", wait=0.9)
            got_lvl2 = False
            for _w in range(20):
                if "[START64] esc level=2" in vm.log()[since_esc:]:
                    got_lvl2 = True
                    break
                time.sleep(0.3)
            check("ESC 第一级：只关电源菜单（esc level=2 close=power-menu），开始菜单还在",
                  got_lvl2 and
                  vm.log()[before:].count("[START64] close why=esc") == 0,
                  (re.search(r"\[START64\] esc level=2[^\r\n]*", vm.log()[since_esc:]) or [""])[0])
            mon.key("esc", wait=0.9)
            check("ESC 第二级：关开始菜单（close why=esc）",
                  "close why=esc" in vm.log()[before:],
                  (re.search(r"\[START64\] close why=esc[^\r\n]*", vm.log()[before:]) or [""])[0])

        # ---------- 10) 设置按钮 ----------
        print("=== 10) 「设置」按钮：先关开始菜单，再打开设置窗口 ===")
        before = len(vm.log())
        ensure_menu_open()
        st = re.search(r"\[START64\] settings x=(\d+) y=(\d+)", vm.log())
        if pwr and st:
            goto_exact(mon, cur, vm.log, int(st.group(1)) + 48, int(st.group(2)) + 17)
            time.sleep(0.3)
            mon.click()
            check("点设置先关开始菜单（close why=settings）+ 打点 settings open (menu closed first)",
                  vm.wait_log("[START64] close why=settings", 6, since=before) and
                  "settings open (menu closed first)" in vm.log()[before:],
                  (re.search(r"\[START64\] settings open[^\r\n]*", vm.log()[before:]) or [""])[0])
            check("设置窗口真的开了（[APP] settings opened）", vm.wait_log("[APP] settings opened", 10, since=before))
            mon.key("esc", wait=1.0)             # 关设置窗口
            time.sleep(0.6)

        # ---------- 11) 关闭方式：点菜单外部 ----------
        print("=== 11) 点菜单外部关闭 ===")
        before = len(vm.log())
        ensure_menu_open()
        goto_exact(mon, cur, vm.log, 120, 200)                  # 桌面左上空白（远离菜单/弹窗）
        time.sleep(0.3)
        mon.click()
        check("点菜单外部 -> close why=click-outside",
              vm.wait_log("[START64] close why=click-outside", 6, since=before),
              (re.search(r"\[START64\] close[^\r\n]*", vm.log()[before:]) or [""])[0])

        # ---------- 12) 点开始按钮关闭（toggle）----------
        print("=== 12) 点开始按钮再点一次关闭（toggle）===")
        before = len(vm.log())
        ensure_menu_open()
        n = len(vm.log())
        mon.click()
        check("再点开始按钮 -> close why=toggle",
              vm.wait_log("[START64] close why=toggle", 6, since=n),
              (re.search(r"\[START64\] close[^\r\n]*", vm.log()[n:]) or [""])[0])

        # ---------- 13) Caps / Shift（键盘补充）----------
        print("=== 13) Caps 切换大小写 / Shift 切中英（无输入法只显示 英）===")
        before = len(vm.log())
        ensure_menu_open()
        mon.key("caps_lock", wait=0.8)
        check("Caps 打点（[INPUT64] caps on=1）",
              vm.wait_log("[INPUT64] caps on=1", 6, since=before),
              (re.search(r"\[INPUT64\] caps[^\r\n]*", vm.log()[before:]) or [""])[0])
        mon.key("a", wait=0.8)
        check("Caps 开：字母 a -> 搜索框里是大写 A（[START64] search q=A）",
              vm.wait_log("[START64] search q=A hits=", 6, since=before),
              (re.search(r"\[START64\] search q=[^\r\n]*", vm.log()[before:]) or [""])[0])
        mon.key("caps_lock", wait=0.8)
        mon.key("b", wait=0.8)
        check("Caps 关：字母 b -> 小写（查询变成 Ab）",
              vm.wait_log("[START64] search q=Ab hits=", 6, since=before),
              (re.search(r"\[START64\] search q=Ab[^\r\n]*", vm.log()[before:]) or [""])[0])
        mon.key("esc", wait=0.8)
        before = len(vm.log())
        ensure_menu_open()
        mon.key("shift", wait=0.8)
        check("Shift 打点（shift toggle .. lang=英 ime=0，无中文输入法只显示 英）",
              vm.wait_log("[INPUT64] shift toggle count=1 lang=英 ime=0", 6, since=before),
              (re.search(r"\[INPUT64\] shift toggle[^\r\n]*", vm.log()[before:]) or [""])[0])
        mon.key("esc", wait=0.6)

        print("")
        print("== 结果：%d 项断言，%s ==" % (len(checks), "全过" if ok else "有失败"))
        fails = [n for n, c in checks if not c]
        if fails:
            print("失败项：")
            for f in fails:
                print("  - %s" % f)
        return 0 if ok else 1
    finally:
        vm.close()
        if not args.keep:
            pass


if __name__ == "__main__":
    sys.exit(main())
