#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/browsertab64_test.py —— v0.14「多标签页」端到端验收（真 QEMU + 真鼠标）

验的是什么（一句话）
--------------------
"**开第二个标签页、各自加载不同页、切回来内容还在、关掉不崩**" ——
并且"非激活 Tab 不接收输入、不参与重绘"（悬挂语义）。

它依赖的打点（**契约**，实现见 user/browser/vimtu_{table,shell,main}.c 与 docs/browser_tabs_v013.md）
--------------------------------------------------------------------------------------------
    [BROWSER] tab bar x0=%d y0=%d w=%d h=%d plus_x0=%d plus_y0=%d plus_w=%d plus_h=%d
    [BROWSER] tab rect idx=%d x0=%d y0=%d w=%d h=%d close_x0=%d close_y0=%d close_w=%d close_h=%d
    [BROWSER] tab overflow shown=%d hidden=%d            # 只有真的省略了才打
    [BROWSER] tab new n=%d active=%d
    [BROWSER] tab close n=%d idx=%d
    [BROWSER] tab switch from=%d to=%d n=%d
    [BROWSER] tab suspend idx=%d reason=switch|background
    [BROWSER] tab resume idx=%d
    [BROWSER] paint idx=%d active=%d                     # 前 12 帧
    [BROWSER] paint counts idx=%d paints=%u              # 切换/关闭时
    [BROWSER] render boxes=%u flex=%u inline_flex=%u extents=%d,%d tab=%d
    [BROWSER] focus addr|page reason=start|click-addr|click-page|tab|esc|nav|switch
    [BROWSER] addr key code=0x%02X len=%d url=%s
    [BROWSER] addr nav url=%s
    [BROWSER] page key code=0x%02X handled=%d
    [BROWSER] page rect x0=%d y0=%d w=%d h=%d            # 屏幕坐标；拿不到打 -1

三条纪律（与 tests/browserkbd64_test.py 同一套，别改）
----------------------------------------------------
1) **不许盲点**：所有点击坐标都由 `[BROWSER] page rect`（窗口屏幕原点）+ `[BROWSER] tab bar` /
   `[BROWSER] tab rect`（**画布坐标**）换算出来：
       screen_x = page.x0 + canvas_x
       screen_y = (page.y0 - VIMTU_PAGE_Y) + canvas_y      # 本 surface 从画布 (0,0) 起接事件
   拿不到页面原点或 Tab 栏几何 → 该判据 **UNVERIFIED（rc=2）**，绝不"点个大概"。
2) **依赖缺失不判 FAIL**：任何**新打点**（tab bar / tab rect / tab new / tab switch / paint idx=）
   没落地，对应的判据一律 UNVERIFIED（rc=2），不判 PASS、也不据此判 FAIL。
3) **读 page rect 之前必须先把指针移进浏览器窗口**（只移动、不点击）：客户端查不到自己窗口
   在屏幕哪，只能靠一次落进本窗口的鼠标事件推 origin（docs/browser_kbd_v013.md §4）。

退出码：0 = 全绿；1 = 有 FAIL；2 = 有 UNVERIFIED / 环境问题（缺 sysdisk、拿不到 page rect、超时）

用法
----
  py -3 tests\\browsertab64_test.py                    # 默认（夹具端口 8793，整体上限 420 s）
  py -3 tests\\browsertab64_test.py --keep             # 保留临时目录（磁盘副本 + 串口日志）
  py -3 tests\\browsertab64_test.py --timeout 600
  py -3 tests\\browsertab64_test.py --port 8794 --qemu "C:\\Program Files\\qemu\\qemu-system-x86_64.exe"

夹具
----
首页（/etc/browser.home）= `http://10.0.2.2:<port>/tall`（很高的页面，extents 大）；
第二个 Tab 用地址栏导航到 `/short`（很矮）。两页 extents 必然不同 —— T3 就靠这个判"状态隔离"。
两页都**没有链接**：点空白区域不会导航，T8 的"点页面拿焦点"是安全的。
"""
import argparse
import http.server
import io
import os
import re
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:                                   # noqa: BLE001
        pass

import qemuhelp as qh             # noqa: E402  登录手势 / Monitor / press / type_verified
import proc64_test as p64         # noqa: E402  find_qemu() / q()
import inject_home as IH          # noqa: E402  写 /etc/browser.home（带独立读回校验）

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
GUEST_HOST = "10.0.2.2"           # slirp 的宿主地址
DEFAULT_PORT = 8793

# 屏幕 / 鼠标模型（与 tests/browserkbd64_test.py 同一套；kernel/input.cpp mouse_init）
SCREEN_W, SCREEN_H = 1280, 800
MOUSE_START = (512, 384)
MOUSE_SENS = 1.7
MOUSE_STEP_IN = 14
CURSOR = [MOUSE_START[0], MOUSE_START[1]]

# VIMTU_PAGE_Y = VIMTU_DECOR_H(25) + VIMTU_CHROME_H(44) = 69（user/browser/vimtu_canvas.h）
# ★ v0.14 没有改它：Tab 栏是在那 44 px 里切出来的（[25,47)），页面区起点仍是 69。
PLOT_PAGE_ORIGIN_Y = 69

FORBIDDEN = ["[PANIC]", "cpu exception", "TRIPLE FAULT"]
# T10：内核 surface/像素预算耗尽的失败打点（kernel/wl64.cpp:899-920、:1401-1406）
WL64_FAILS = [
    re.compile(r"\[WL64\] surface create FAILED"),
    re.compile(r"\[WL64\] surfmap FAILED"),
    re.compile(r"canvas open failed"),
]

# ---------------------------------------------------------------- 冻结的打点契约
RE_TAB_BAR = re.compile(r"\[BROWSER\] tab bar x0=(-?\d+) y0=(-?\d+) w=(\d+) h=(\d+) "
                        r"plus_x0=(-?\d+) plus_y0=(-?\d+) plus_w=(\d+) plus_h=(\d+)")
RE_TAB_RECT = re.compile(r"\[BROWSER\] tab rect idx=(\d+) x0=(-?\d+) y0=(-?\d+) w=(\d+) h=(\d+) "
                         r"close_x0=(-?\d+) close_y0=(-?\d+) close_w=(\d+) close_h=(\d+)")
RE_TAB_OVERFLOW = re.compile(r"\[BROWSER\] tab overflow shown=(\d+) hidden=(\d+)")
RE_TAB_NEW = re.compile(r"\[BROWSER\] tab new n=(\d+) active=(\d+)")
RE_TAB_CLOSE = re.compile(r"\[BROWSER\] tab close n=(\d+) idx=(-?\d+)")
RE_TAB_CLOSE_LAST = re.compile(r"\[BROWSER\] tab close last n=(\d+) idx=(-?\d+)")
RE_TAB_SWITCH = re.compile(r"\[BROWSER\] tab switch from=(-?\d+) to=(\d+) n=(\d+)")
RE_TAB_SUSPEND = re.compile(r"\[BROWSER\] tab suspend idx=(-?\d+) reason=([A-Za-z0-9_-]+)")
RE_TAB_RESUME = re.compile(r"\[BROWSER\] tab resume idx=(\d+)")
RE_PAINT_IDX = re.compile(r"\[BROWSER\] paint idx=(\d+) active=(\d+)")
RE_PAINT_COUNTS = re.compile(r"\[BROWSER\] paint counts idx=(\d+) paints=(\d+)")
RE_PAINT_FRAME = re.compile(r"\[BROWSER\] paint frame=(\d+)")
RE_RENDER = re.compile(r"\[BROWSER\] render boxes=(\d+)[^\r\n]*extents=(-?\d+),(-?\d+)"
                       r"(?:[^\r\n]*tab=(\d+))?")
RE_PAGE_RECT = re.compile(r"\[BROWSER\] page rect x0=(-?\d+) y0=(-?\d+) w=(-?\d+) h=(-?\d+)")
RE_FOCUS = re.compile(r"\[BROWSER\] focus (addr|page) reason=([A-Za-z0-9_-]+)")
RE_FOCUS_PAGE = re.compile(r"\[BROWSER\] focus page reason=([A-Za-z0-9_-]+)")
RE_FOCUS_PAGE_SWITCH = re.compile(r"\[BROWSER\] focus page reason=switch")
RE_ADDR_KEY = re.compile(r"\[BROWSER\] addr key code=0x([0-9A-Fa-f]{2}) len=(\d+) url=(\S*)")
RE_PAGE_KEY = re.compile(r"\[BROWSER\] page key code=0x([0-9A-Fa-f]{2}) handled=(\d)")
RE_ADDR_NAV = re.compile(r"\[BROWSER\] addr nav url=(\S+)")
RE_BROWSER_LAUNCH = r"\[APPREG64\] launch exec=/bin/browser"
RE_WM_PLACE = re.compile(r"\[WM\] place id=(\d+) pos=(-?\d+),(-?\d+)")


# --------------------------------------------------------------------------- 夹具页
def _tall(n):
    """很高的页面（extents 大）：n 行 40 px 高的色块。没有链接 -> 点它不会导航。"""
    rows = "".join('<div style="height:40px;background-color:#%02x%02x%02x"></div>'
                   % ((i * 37) % 200 + 40, (i * 91) % 200 + 40, (i * 53) % 200 + 40)
                   for i in range(n))
    return ("<!doctype html><html><head><title>tall tab page</title></head><body>"
            "<h1>tab tall</h1>" + rows + "</body></html>")


PAGES = {
    "tall": _tall(40),                                  # 40 * 40 = 1600 px 高
    "short": "<!doctype html><html><head><title>short tab page</title></head><body>"
             "<p>short page: one line only</p></body></html>",
}
PAGE_BYTES = {k: v.encode("utf-8") for k, v in PAGES.items()}


class Fixture(object):
    """最小 HTTP 夹具（只发两页；记录请求行，宿主侧独立证据）。"""

    def __init__(self, port):
        self.port = port
        self.lines = []
        self.srv = None
        lines = self.lines

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def log_message(self, *a):
                pass

            def do_GET(self):                           # noqa: N802
                lines.append(self.requestline)
                path = self.path.split("?")[0]
                key = {"tall": "tall", "/tall": "tall", "short": "short", "/short": "short",
                       "/": "tall"}.get(path)
                if key is None:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                body = PAGE_BYTES[key]
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)

        self.handler = H

    def start(self):
        socketserver.TCPServer.allow_reuse_address = True
        self.srv = socketserver.ThreadingTCPServer(("127.0.0.1", self.port), self.handler)
        self.srv.daemon_threads = True
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        return self

    def stop(self):
        if self.srv is not None:
            try:
                self.srv.shutdown()
            except Exception:                           # noqa: BLE001
                pass

    @property
    def port_used(self):
        try:
            return self.srv.server_address[1]
        except Exception:                               # noqa: BLE001
            return self.port

    def guest_url(self, path="/tall"):
        return "http://%s:%d%s" % (GUEST_HOST, self.port_used, path)


def new_fixture(port_want):
    port = port_want if port_want else qh.free_port()
    try:
        return Fixture(port).start()
    except OSError:
        return Fixture(qh.free_port()).start()


# --------------------------------------------------------------------------- 预算/日志
DEADLINE = [0.0]


def remaining():
    return max(0.0, DEADLINE[0] - time.time())


def budget(sec):
    return max(0.5, min(float(sec), remaining()))


def slog(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


class Log(object):
    def __init__(self, path, proc=None):
        self.path = path
        self.proc = proc

    def text(self):
        return slog(self.path)

    def count(self, rx):
        return len(rx.findall(self.text()))

    def matches(self, rx):
        return list(rx.finditer(self.text()))

    def last(self, rx):
        ms = self.matches(rx)
        return ms[-1] if ms else None

    def dead(self):
        return self.proc is not None and self.proc.poll() is not None

    def wait_count(self, rx, want, timeout):
        t0 = time.time()
        lim = t0 + budget(timeout)
        while time.time() < lim:
            if self.count(rx) >= want:
                return True, time.time() - t0
            if self.dead():
                break
            time.sleep(0.25)
        return self.count(rx) >= want, time.time() - t0

    def wait_match(self, rx, timeout):
        t0 = time.time()
        lim = t0 + budget(timeout)
        m = self.last(rx)
        while time.time() < lim:
            m = self.last(rx)
            if m is not None:
                return m, time.time() - t0
            if self.dead():
                break
            time.sleep(0.25)
        return self.last(rx), time.time() - t0


# --------------------------------------------------------------------------- QEMU
def qemu_args(qemu, disk, serial, port, name):
    return [
        qemu, "-name", name,
        "-drive", "format=raw,file=%s,index=0,media=disk" % p64.q(disk),
        "-boot", "order=c", "-m", "512", "-vga", "std", "-display", "none",
        "-serial", "file:%s" % p64.q(serial),
        "-monitor", "telnet:127.0.0.1:%d,server,nowait" % port,
        "-netdev", "user,id=n0", "-device", "e1000,netdev=n0",
        "-no-reboot",
    ]


def monitor_ok(port, tries=40, gap=0.4):
    import socket
    for _ in range(tries):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=2).close()
            return True
        except OSError:
            time.sleep(gap)
    return False


def launch_browser(mon, log, tries=3):
    for _ in range(tries):
        qh.press(mon, "meta_l", wait=1.2)
        time.sleep(0.4)
        qh.press(mon, "b", wait=1.0)
        qh.press(mon, "ret", wait=2.0)
        if re.search(RE_BROWSER_LAUNCH, log.text()):
            return True
        time.sleep(1.0)
    return re.search(RE_BROWSER_LAUNCH, log.text()) is not None


# --------------------------------------------------------------------------- 鼠标
def mouse_goto(mon, tx, ty, max_steps=260):
    tx = max(0, min(SCREEN_W - 1, int(tx)))
    ty = max(0, min(SCREEN_H - 1, int(ty)))
    cur = CURSOR
    for _ in range(max_steps):
        rx, ry = tx - cur[0], ty - cur[1]
        if abs(rx) <= 1 and abs(ry) <= 1:
            break
        cx = max(-MOUSE_STEP_IN, min(MOUSE_STEP_IN, int(rx / MOUSE_SENS)))
        cy = max(-MOUSE_STEP_IN, min(MOUSE_STEP_IN, int(ry / MOUSE_SENS)))
        if cx == 0 and cy == 0:
            break
        mon.send("mouse_move %d %d" % (cx, cy), wait=0.08)
        cur[0] = max(0, min(SCREEN_W - 1, cur[0] + int(cx * MOUSE_SENS)))
        cur[1] = max(0, min(SCREEN_H - 1, cur[1] + int(cy * MOUSE_SENS)))
    for dx, dy in ((3, 0), (-3, 0), (0, 3), (0, -3)):
        mon.send("mouse_move %d %d" % (dx, dy), wait=0.08)
    return cur[0], cur[1]


def mouse_click(mon, sx, sy, settle=0.6):
    mon.send("mouse_move 0 0", wait=0.05)
    got = mouse_goto(mon, sx, sy)
    time.sleep(0.3)
    mon.send("mouse_button 1", wait=0.18)
    mon.send("mouse_button 0", wait=settle)
    return got


# --------------------------------------------------------------------------- 判据收集
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, "PASS" if ok else "FAIL", detail))
    print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


def unverified(name, detail=""):
    """**不是** FAIL：新打点没落地 / 拿不到坐标 / 超时。整条验收按 rc=2 收尾。"""
    RESULTS.append((name, "UNVERIFIED", detail))
    print("  [UNVERIFIED] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


def skip(name, detail=""):
    RESULTS.append((name, "SKIP", detail))
    print("  [SKIP] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


# --------------------------------------------------------------------------- 几何
def page_rect_of(log):
    m = log.last(RE_PAGE_RECT)
    if m is None:
        return None
    x0, y0, w, h = (int(v) for v in m.groups())
    return {"x0": x0, "y0": y0, "w": w, "h": h, "raw": m.group(0)}


def tabbar_of(log):
    """最后一条 `[BROWSER] tab bar`（画布坐标）。没有就是 None。"""
    m = log.last(RE_TAB_BAR)
    if m is None:
        return None
    g = [int(v) for v in m.groups()]
    return {"x0": g[0], "y0": g[1], "w": g[2], "h": g[3],
            "plus_x0": g[4], "plus_y0": g[5], "plus_w": g[6], "plus_h": g[7], "raw": m.group(0)}


def tab_rects(log):
    """每个 idx 的**最后一条** `[BROWSER] tab rect`（画布坐标）。"""
    out = {}
    for m in log.matches(RE_TAB_RECT):
        g = [int(v) for v in m.groups()]
        out[g[0]] = {"idx": g[0], "x0": g[1], "y0": g[2], "w": g[3], "h": g[4],
                     "close_x0": g[5], "close_y0": g[6], "close_w": g[7], "close_h": g[8],
                     "raw": m.group(0)}
    return out


def origin_of(page):
    """窗口在屏幕上的原点：page rect = 原点 + (0, VIMTU_PAGE_Y)。"""
    return page["x0"], page["y0"] - PLOT_PAGE_ORIGIN_Y


def canvas_to_screen(page, cx, cy):
    ox, oy = origin_of(page)
    return ox + int(cx), oy + int(cy)


def warm_up_pointer(mon, log):
    """把指针**移**进浏览器窗口，逼实现补一条真值的 `page rect`（只移动、不点击）。"""
    targets = []
    m = log.last(RE_WM_PLACE)
    if m:
        wx, wy = int(m.group(2)), int(m.group(3))
        targets.append((wx + 960 // 2, wy + 25 + 540 // 2))
    targets += [(SCREEN_W // 2, SCREEN_H // 2), (SCREEN_W // 2, 200), (300, 300), (900, 500)]
    for i, (tx, ty) in enumerate(targets):
        if remaining() < 40:
            break
        print("  [ptr] 移动指针到 (%d,%d)（第 %d 个落点，不点击）" % (tx, ty, i + 1))
        mouse_goto(mon, tx, ty)
        time.sleep(0.8)
        pr = page_rect_of(log)
        if pr is not None and pr["x0"] >= 0 and pr["y0"] >= 0 and pr["w"] > 0 and pr["h"] > 0:
            print("  [ptr] page rect 出真值：%s" % pr["raw"])
            return pr
    return page_rect_of(log)


def key_wait_for(n_chars, floor=0.6, cap=2.0):
    per = remaining() / max(1.0, n_chars * 1.5)
    return max(floor, min(cap, per))


def focus_state(log):
    m = log.last(RE_FOCUS)
    return (m.group(1), m.group(2)) if m else None


def nav_via_addr(mon, log, url, want_substr):
    """在**当前激活 Tab** 的地址栏里敲一条 URL 并回车（逐键校验 + 回车重试）。"""
    typed = qh.type_verified(mon, url, lambda: log.count(RE_ADDR_KEY), max_tries=3,
                             key_wait=key_wait_for(len(url)))
    n_nav0 = log.count(RE_ADDR_NAV)
    nav_ok = False
    for _ in range(3):
        qh.press(mon, "ret", wait=0.05)
        got, _dt = log.wait_count(RE_ADDR_NAV, n_nav0 + 1, budget(15))
        last = log.last(RE_ADDR_NAV)
        if got and last is not None and want_substr in last.group(1):
            nav_ok = True
            break
        n_nav0 = log.count(RE_ADDR_NAV)
        time.sleep(0.6)
    return {"ok": nav_ok, "typed": typed,
            "nav": (log.last(RE_ADDR_NAV).group(1) if log.last(RE_ADDR_NAV) else "")}


def click_canvas(mon, log, page, cx, cy, expect_rx=None, timeout=12):
    """点**画布坐标** (cx,cy)：屏幕坐标由 page rect 换算（绝不盲点）。
    expect_rx 给了就等它的匹配数 +1；返回 (ok, sx, sy)。"""
    if page is None or page["x0"] < 0 or page["y0"] < 0:
        return False, -1, -1
    sx, sy = canvas_to_screen(page, cx, cy)
    n0 = log.count(expect_rx) if expect_rx is not None else 0
    print("  点击画布(%d,%d) -> 屏幕(%d,%d)" % (cx, cy, sx, sy))
    mouse_click(mon, sx, sy)
    if expect_rx is None:
        time.sleep(1.0)
        return True, sx, sy
    ok, _dt = log.wait_count(expect_rx, n0 + 1, budget(timeout))
    return ok, sx, sy


def wait_tab_rect(log, idx, timeout=15):
    """等 idx 这个 Tab 的 `tab rect` 打点出现（**必须先有几何再点**，否则就是盲点）。

    为什么需要等：`[BROWSER] tab new` 与紧随其后的 `tab rect` 是两条串口写；
    只等 tab new 就点，可能拿到的是**上一轮**的几何（count 变了宽度也变了）。
    """
    rx = re.compile(r"\[BROWSER\] tab rect idx=%d " % int(idx))
    log.wait_count(rx, 1, timeout)
    return tab_rects(log).get(idx)


def click_plus(mon, log, page):
    bar = tabbar_of(log)
    if bar is None or page is None:
        return False
    return click_canvas(mon, log, page,
                        bar["plus_x0"] + bar["plus_w"] // 2,
                        bar["plus_y0"] + bar["plus_h"] // 2,
                        RE_TAB_NEW)[0]


def click_tab_body(mon, log, page, idx):
    r = wait_tab_rect(log, idx)
    if r is None or page is None:
        return False
    return click_canvas(mon, log, page, r["x0"] + r["w"] // 2, r["y0"] + r["h"] // 2,
                        RE_TAB_SWITCH)[0]


def click_tab_close(mon, log, page, idx, expect_rx):
    r = wait_tab_rect(log, idx)
    if r is None or page is None:
        return False
    return click_canvas(mon, log, page,
                        r["close_x0"] + r["close_w"] // 2,
                        r["close_y0"] + r["close_h"] // 2,
                        expect_rx)[0]


def render_infos(log):
    """[(boxes, ew, eh, tab_idx_or_None, raw)]，按出现顺序。"""
    out = []
    for m in log.matches(RE_RENDER):
        boxes, ew, eh, tab = m.groups()
        out.append((int(boxes), int(ew), int(eh), (int(tab) if tab is not None else None),
                    m.group(0)))
    return out


# --------------------------------------------------------------------------- 主流程
def run_case(args, qemu, fixture):
    res = {"rc": 2, "why": "", "serial": None, "serial_copy": None, "page_rect": None,
           "forbidden": [], "wl64": [], "tabbar": None, "rects": {},
           "typed_new_tab": "", "renders": [], "switch": None}
    tmp = tempfile.mkdtemp(prefix="vimtu64_tab_")
    disk = os.path.join(tmp, "disk.img")
    proc = None
    try:
        if not os.path.exists(SYSDISK):
            res["why"] = "缺少 %s（环境问题：先构建）" % SYSDISK
            return res
        shutil.copyfile(SYSDISK, disk)

        home = fixture.guest_url("/tall")
        with io.open(disk, "rb") as f:
            img = f.read()
        out, note = IH.inject(img, home)
        got = IH.readback(out, home)
        want = (home.strip() + "\n").encode("utf-8")
        if got != want:
            res["why"] = "inject 读回不一致：%r != %r" % (got, want)
            return res
        with io.open(disk, "wb") as f:
            f.write(out)
        print("  [inject] %s；独立读回 PASS（home=%s）" % (note, home))

        serial = os.path.join(tmp, "serial.log")
        res["serial"] = serial
        port = qh.free_port()
        proc = subprocess.Popen(qemu_args(qemu, disk, serial, port, "Vimtu64-tab"),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not monitor_ok(port):
            res["why"] = "QEMU monitor 没起来（port=%d）" % port
            return res
        mon = qh.Monitor(port)
        log = Log(serial, proc)

        # ---------------- T0 引导 ----------------
        print("\n[T0] 引导：锁屏 -> 桌面 -> 启动 browser")
        if not qh.login_desktop(mon, log.text, proc, timeout=budget(180)):
            res["why"] = "没等到锁屏 [LOCK64] bg blur ready"
            return res
        if not qh.wait_mark(log.text, qh.DESKTOP_READY, budget(240), proc):
            res["why"] = "没等到桌面 [GUI64] ready"
            return res
        if not launch_browser(mon, log):
            res["why"] = "/bin/browser 没起来（开始菜单 Win->b->Enter）"
            return res
        ok, dt = log.wait_count(RE_RENDER, 1, budget(150))
        if not ok:
            res["why"] = "%.0fs 内没有 [BROWSER] render（首页没排出来）" % dt
            return res
        check("T0a 浏览器起来了，首页排出版（[BROWSER] render）", True,
              "%s" % log.last(RE_RENDER).group(0))

        # ---------------- T1 启动后只有 1 个 Tab ----------------
        print("\n[T1] 启动后的 Tab 栏")
        m, dt = log.wait_match(RE_TAB_NEW, budget(20))
        res["tabbar"] = tabbar_of(log)
        if m is None:
            unverified("T1a 启动后出现 [BROWSER] tab new n=1（Tab 表打点）",
                       "没有 tab new 打点 —— 多标签页打点还没落地")
            unverified("T1b [BROWSER] tab bar 几何打点存在（没有它就无法点 +/×）",
                       "没有 tab bar 打点：点击坐标无从换算（禁止盲点）")
            res["why"] = "缺少 tab 栏打点（tab new / tab bar）"
            return res
        n1, a1 = int(m.group(1)), int(m.group(2))
        check("T1a 启动后 1 个 Tab（tab new n=1）", n1 == 1 and a1 == 0,
              "%s（%.0fs）" % (m.group(0), dt))
        bar = res["tabbar"]
        if bar is None:
            unverified("T1b [BROWSER] tab bar 几何打点存在（没有它就无法点 +/×）",
                       "没有 tab bar 打点：点击坐标无从换算（禁止盲点）")
            res["why"] = "缺少 tab bar 打点"
            return res
        rects = tab_rects(log)
        res["rects"] = rects
        okbar = (bar["plus_w"] > 0 and bar["plus_x0"] > 0 and bar["h"] > 0
                 and 0 in rects and rects[0]["w"] >= 80 and rects[0]["close_w"] > 0)
        check("T1b tab bar / tab rect 几何有效（plus_w>0，Tab0 w>=80，有 × 矩形）", okbar,
              "bar=%s；tab0=%s" % (bar["raw"], rects.get(0, {}).get("raw", "无")))

        # 页面区矩形（真实屏幕坐标）——所有点击都要靠它换算
        print("\n[T1c] 让 page rect 出真值（只移动指针，不点击）")
        page = warm_up_pointer(mon, log)
        res["page_rect"] = page
        pr_ok = (page is not None and page["x0"] >= 0 and page["y0"] >= 0
                 and page["w"] > 0 and page["h"] > 0)
        if not pr_ok:
            unverified("T1c [BROWSER] page rect 有真值（x0>=0 y0>=0）",
                       "拿不到页面区原点 —— 无法把画布坐标换算成屏幕坐标（禁止盲点）")
            res["why"] = "拿不到 page rect"
            return res
        check("T1c [BROWSER] page rect 有真值（x0>=0 y0>=0）", True, page["raw"])

        # ---------------- T2 点 + -> 第二个 Tab ----------------
        print("\n[T2] 点 Tab 栏的 + 新建标签页")
        n_new0 = log.count(RE_TAB_NEW)
        hit = click_plus(mon, log, page)
        got, dt = log.wait_count(RE_TAB_NEW, n_new0 + 1, budget(20))
        m2 = log.last(RE_TAB_NEW)
        res["rects"] = tab_rects(log)
        if not got:
            check("T2a 点 + 之后出现 tab new n=2 active=1", False,
                  "点了 %s，%.0fs 内没有新的 tab new（最后一次点击命中=%r）" % (
                      "(+ 按钮中点)", dt, hit))
            res["why"] = "点 + 没有新建标签页"
            return res
        n2, a2 = int(m2.group(1)), int(m2.group(2))
        check("T2a 点 + 之后 tab new n=2 active=1", n2 == 2 and a2 == 1,
              "%s" % m2.group(0))
        sus = log.last(RE_TAB_SUSPEND)
        check("T2b 新 Tab 前台时旧 Tab 被挂起（tab suspend reason=switch）",
              sus is not None and sus.group(2) == "switch",
              sus.group(0) if sus else "没有 tab suspend 打点")

        # ---------------- T3 两个 Tab 各自加载不同页 ----------------
        print("\n[T3] 在第二个 Tab 的地址栏导航到 /short（第一个 Tab 仍停在 /tall）")
        short_url = fixture.guest_url("/short")
        res["typed_new_tab"] = short_url
        nav0 = len(render_infos(log))
        r = nav_via_addr(mon, log, short_url, "%s:%d/short" % (GUEST_HOST, fixture.port_used))
        # 等排版完成（render 行）
        t0 = time.time()
        while time.time() < t0 + budget(45):
            infos = render_infos(log)[nav0:]
            if any(i[3] == 1 for i in infos):
                break
            time.sleep(0.5)
        infos = render_infos(log)
        res["renders"] = infos
        by_tab = {}
        for boxes, ew, eh, tab, raw in infos:
            if tab is None:
                continue
            by_tab.setdefault(tab, []).append((ew, eh))
        if not r["ok"]:
            unverified("T3a 第二个 Tab 有自己的 render 行（tab=1）",
                       "在第二个 Tab 里导航失败：nav=%r 逐键 miss=%r"
                       % (r["nav"], r["typed"].get("miss")))
            unverified("T3b 两个 Tab 的 extents 不同（状态隔离）", "同上：导航没成功")
        elif 1 not in by_tab:
            unverified("T3a 第二个 Tab 有自己的 render 行（tab=1）",
                       "render 打点里没有 tab=1（多标签 render 打点可能未落地）")
            unverified("T3b 两个 Tab 的 extents 不同（状态隔离）", "同上：没有 tab 归属")
        else:
            check("T3a 第二个 Tab 有自己的 render 行（tab=1）", True,
                  "tab1 extents=%r" % (by_tab.get(1),))
            e0 = by_tab.get(0, [])
            e1 = by_tab.get(1, [])
            distinct = bool(e0) and bool(e1) and (e0[-1] != e1[-1])
            check("T3b 两个 Tab 的 extents 不同（内容没有串台）", distinct,
                  "tab0=%r tab1=%r" % (e0[-1:] or None, e1[-1:] or None))

        # ---------------- T4 切回 Tab0 ----------------
        print("\n[T4] 点 Tab0 切回去（内容必须还是 /tall）")
        n_sw0 = log.count(RE_TAB_SWITCH)
        n_rend0 = len(render_infos(log))
        sw_ok = click_tab_body(mon, log, page, 0)
        got, dt = log.wait_count(RE_TAB_SWITCH, n_sw0 + 1, budget(20))
        sw = log.last(RE_TAB_SWITCH)
        res["switch"] = sw.group(0) if sw else None
        if not got or sw is None:
            unverified("T4a 切回 Tab0 出现 tab switch from=1 to=0",
                       "点 Tab0 主体后没有 tab switch 打点（命中=%r）" % sw_ok)
            unverified("T4b 切回后重新出现 Tab0 的 render（tab=0）", "同上：切换没发生")
        else:
            f, t = int(sw.group(1)), int(sw.group(2))
            check("T4a 切回 Tab0 出现 tab switch from=1 to=0 n=2", f == 1 and t == 0,
                  sw.group(0))
            # 切回来时会重打一条该 Tab 的 render（实现口径：check_render(force=true)）
            t1 = time.time()
            re_ok = False
            while time.time() < t1 + budget(25):
                new = render_infos(log)[n_rend0:]
                if any(i[3] == 0 for i in new):
                    re_ok = True
                    break
                time.sleep(0.5)
            check("T4b 切回后重新出现 Tab0 的 render（tab=0，内容没串台）", re_ok,
                  "切换后新 render=%r" % (render_infos(log)[n_rend0:],))

        # ---------------- T5 只重绘激活 Tab ----------------
        print("\n[T5] 自证：非激活 Tab 一次都没被画")
        paints = [(int(a.group(1)), int(a.group(2))) for a in log.matches(RE_PAINT_IDX)]
        if not paints:
            unverified("T5 所有 [BROWSER] paint idx= 都满足 idx==active（只画激活 Tab）",
                       "没有 paint idx= 打点（新打点未落地）")
        else:
            bad = [p for p in paints if p[0] != p[1]]
            check("T5 所有 [BROWSER] paint idx= 都满足 idx==active（只画激活 Tab）",
                  not bad, "%d 条 paint idx 打点，违反 %d 条（%r）" % (len(paints), len(bad), bad[:4]))

        # ---------------- T8 悬挂：非激活 Tab 不接收输入 ----------------
        print("\n[T8] 悬挂语义：Tab0 里点页面拿焦点，然后切到 Tab1 打字（不许进 Tab0）")
        # 确保在 Tab0（T4 已切回），先点页面区拿到 page 焦点
        n_fp0 = log.count(RE_FOCUS_PAGE)
        ok_click, _sx, _sy = click_canvas(mon, log, page,
                                          page["w"] // 2, PLOT_PAGE_ORIGIN_Y + page["h"] // 2,
                                          RE_FOCUS_PAGE)
        if not ok_click:
            unverified("T8a 切到 Tab1 后打字只进地址栏、不产生 page key",
                       "在 Tab0 页面里点击没有产生 focus page（前提不成立）")
            unverified("T8b 切回 Tab0 后焦点仍是它自己的 page（悬挂期间状态没丢）",
                       "同上：前提不成立")
        else:
            # 切到 Tab1
            n_sw1 = log.count(RE_TAB_SWITCH)
            click_tab_body(mon, log, page, 1)
            log.wait_count(RE_TAB_SWITCH, n_sw1 + 1, budget(20))
            n_pk0 = log.count(RE_PAGE_KEY)
            n_ak0 = log.count(RE_ADDR_KEY)
            typed = qh.type_verified(mon, "z", lambda: log.count(RE_ADDR_KEY), max_tries=3,
                                     key_wait=key_wait_for(1))
            time.sleep(1.5)
            pk_delta = log.count(RE_PAGE_KEY) - n_pk0
            ak_delta = log.count(RE_ADDR_KEY) - n_ak0
            check("T8a 切到 Tab1 后打字只进地址栏、不产生 page key",
                  ak_delta >= 1 and pk_delta == 0,
                  "addr key +%d / page key +%d（重试 %r）" % (ak_delta, pk_delta, typed["retries"]))
            # 切回 Tab0：它自己的 page 焦点必须还在（reason=switch 的 focus 行）
            n_fs0 = log.count(RE_FOCUS_PAGE_SWITCH)
            n_sw2 = log.count(RE_TAB_SWITCH)
            click_tab_body(mon, log, page, 0)
            log.wait_count(RE_TAB_SWITCH, n_sw2 + 1, budget(20))
            got_fs, _dt = log.wait_count(RE_FOCUS_PAGE_SWITCH, n_fs0 + 1, budget(15))
            st = focus_state(log)
            check("T8b 切回 Tab0 后焦点仍是它自己的 page（悬挂期间状态没丢）",
                  got_fs and st is not None and st[0] == "page",
                  "focus=%r；reason=switch 的 page 焦点行 %d 条" % (st, log.count(RE_FOCUS_PAGE_SWITCH)))

        # ---------------- T6 点 × 关闭一个 Tab ----------------
        print("\n[T6] 点 Tab1 右上角的 × 关掉它")
        res["rects"] = tab_rects(log)
        n_close0 = log.count(RE_TAB_CLOSE)
        if 1 not in res["rects"]:
            unverified("T6a 点 × 之后出现 tab close 且 n 减 1", "拿不到 Tab1 的 tab rect 打点")
            unverified("T6b 关闭后没有 PANIC / cpu exception", "同上")
        else:
            click_tab_close(mon, log, page, 1, RE_TAB_CLOSE)
            got, dt = log.wait_count(RE_TAB_CLOSE, n_close0 + 1, budget(20))
            cl = log.last(RE_TAB_CLOSE)
            if not got or cl is None:
                unverified("T6a 点 × 之后出现 tab close 且 n 减 1",
                           "点了 × 却没有 tab close 打点（× 命中/关闭路径可能未实现）")
            else:
                check("T6a 点 × 之后出现 tab close 且 n 减 1（剩 1 个 Tab）",
                      int(cl.group(1)) == 1,
                      "%s（%.0fs）" % (cl.group(0), dt))
            time.sleep(2.0)
            txt = log.text()
            hits = [w for w in FORBIDDEN if w in txt]
            check("T6b 关闭后没有 PANIC / cpu exception", not hits, ", ".join(hits) or "无")

        # ---------------- T7 关掉最后一个 Tab ----------------
        print("\n[T7] 点最后一个 Tab 的 ×（实现语义：不退出，先开一张空白 Tab）")
        res["rects"] = tab_rects(log)
        n_close_last0 = log.count(RE_TAB_CLOSE_LAST)
        n_new_last0 = log.count(RE_TAB_NEW)
        n_paint0 = log.count(RE_PAINT_FRAME)
        idx_left = sorted(res["rects"].keys())[0] if res["rects"] else None
        if idx_left is None:
            unverified("T7a 关最后一个 Tab 有明确行为（tab close last + 新空白 Tab）",
                       "拿不到最后一个 Tab 的 tab rect 打点")
            unverified("T7b 关最后一个 Tab 后浏览器仍然活着（继续出帧）", "同上")
        else:
            click_tab_close(mon, log, page, idx_left, RE_TAB_CLOSE)
            got_last, dt = log.wait_count(RE_TAB_CLOSE_LAST, n_close_last0 + 1, budget(20))
            got_new, _dt2 = log.wait_count(RE_TAB_NEW, n_new_last0 + 1, budget(20))
            if not got_last:
                unverified("T7a 关最后一个 Tab 有明确行为（tab close last + 新空白 Tab）",
                           "点了最后一个 Tab 的 × 之后没有 `tab close last` 打点")
                unverified("T7b 关最后一个 Tab 后浏览器仍然活着（继续出帧）", "同上")
            else:
                check("T7a 关最后一个 Tab：先开空白 Tab（tab new 出现），浏览器不退出",
                      got_new, "tab close last %.0fs；新 tab new=%r" % (
                          dt, (log.last(RE_TAB_NEW).group(0) if got_new else "无")))
                got_paint, _dt3 = log.wait_count(RE_PAINT_FRAME, n_paint0 + 1, budget(20))
                txt = log.text()
                check("T7b 关最后一个 Tab 后浏览器仍然活着（继续出帧、无 PANIC）",
                      got_paint and (not [w for w in FORBIDDEN if w in txt]),
                      "pain frame 新增=%r；崩溃标记=%r"
                      % (got_paint, [w for w in FORBIDDEN if w in txt]))

        # ---------------- T9 / T10 全文体检 ----------------
        print("\n[T9/T10] 串口全文体检")
        txt = log.text()
        res["forbidden"] = [w for w in FORBIDDEN if w in txt]
        check("T9 全文无 [PANIC] / cpu exception / TRIPLE FAULT",
              not res["forbidden"], ", ".join(res["forbidden"]) or "无")
        res["wl64"] = [rx.pattern for rx in WL64_FAILS if rx.search(txt)]
        check("T10 没有 surface / 像素预算耗尽的报错（WL64 失败打点）",
              not res["wl64"], ", ".join(res["wl64"]) or "无（只有一块画布，不按 Tab 开新 surface）")

        res["fixture_lines"] = list(fixture.lines)
        bad = [r for r in RESULTS if r[1] == "FAIL"]
        unv = [r for r in RESULTS if r[1] == "UNVERIFIED"]
        if bad:
            res["rc"] = 1
            res["why"] = "%d 条判据 FAIL" % len(bad)
        elif unv:
            res["rc"] = 2
            res["why"] = "%d 条判据 UNVERIFIED（新打点缺失/时序），不当 PASS" % len(unv)
        else:
            res["rc"] = 0
            res["why"] = ""
        return res
    except Exception as exc:                            # noqa: BLE001
        res["why"] = "脚本异常：%s: %s" % (type(exc).__name__, exc)
        res["rc"] = 2
        return res
    finally:
        if proc is not None and proc.poll() is None:
            try:
                proc.kill()
                proc.wait(timeout=10)
            except Exception:                           # noqa: BLE001
                pass
        keep_dir = os.environ.get("PI_SCRATCH_DIR") or tempfile.gettempdir()
        if res["serial"] and os.path.exists(res["serial"]):
            dst = os.path.join(keep_dir, "browsertab_serial.log")
            try:
                shutil.copyfile(res["serial"], dst)
                res["serial_copy"] = dst
            except OSError:
                res["serial_copy"] = res["serial"]
        if args.keep:
            print("\n[keep] 临时目录：%s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)





def report(res, elapsed):
    print("\n================ 报告 ================")
    print("  用时               : %.0fs（上限 %s s）" % (elapsed, res.get("timeout", "?")))
    print("  串口日志           : %s" % (res["serial_copy"] or res["serial"] or "(无)"))
    if res["tabbar"]:
        print("  tab bar 几何       : %s" % res["tabbar"]["raw"])
    if res["rects"]:
        for idx in sorted(res["rects"]):
            print("  tab rect idx=%d     : %s" % (idx, res["rects"][idx]["raw"]))
    if res["page_rect"]:
        print("  page rect          : %s" % res["page_rect"]["raw"])
    print("  第二个 Tab 的 URL  : %r" % (res["typed_new_tab"],))
    print("  最后一次 tab switch: %r" % (res["switch"],))
    print("  render 行（前 8 条）: %r" % (res["renders"][:8],))
    print("  宿主请求行         : %r" % (res.get("fixture_lines") or [],))
    print("  崩溃标记           : %s" % (", ".join(res["forbidden"]) or "无"))
    print("  WL64 失败打点      : %s" % (", ".join(res["wl64"]) or "无"))

    passed = [r for r in RESULTS if r[1] == "PASS"]
    failed = [r for r in RESULTS if r[1] == "FAIL"]
    unver = [r for r in RESULTS if r[1] == "UNVERIFIED"]
    skipped = [r for r in RESULTS if r[1] == "SKIP"]
    print("\n  判据：PASS %d / FAIL %d / UNVERIFIED %d / SKIP %d（共 %d 条）"
          % (len(passed), len(failed), len(unver), len(skipped), len(RESULTS)))
    for title, group in (("失败项", failed), ("未验证（环境/时序/新打点缺失）", unver),
                         ("跳过（依赖前一条）", skipped)):
        if group:
            print("  %s：" % title)
            for nm, _st, dt in group:
                print("    - %s%s" % (nm, ("  [" + dt + "]") if dt else ""))


def main():
    ap = argparse.ArgumentParser(
        description="v0.14 浏览器多标签页验收：开第二个 Tab / 各自加载 / 切回不串台 / 关闭不崩")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT,
                    help="本地夹具 HTTP 端口（默认 %d；被占则自动退让）" % DEFAULT_PORT)
    ap.add_argument("--timeout", type=int, default=420,
                    help="整次运行的上限秒数（默认 420；超时 = UNVERIFIED，退出码 2）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志）")
    args = ap.parse_args()

    DEADLINE[0] = time.time() + args.timeout

    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（环境问题）\n")
        return 2
    if not os.path.exists(SYSDISK):
        sys.stderr.write("缺少系统盘 %s（环境问题：先构建）\n" % SYSDISK)
        return 2

    fx = new_fixture(args.port)
    print("[fixture] http://127.0.0.1:%d/ -> 客人 %s" % (fx.port_used, fx.guest_url("/tall")))
    t0 = time.time()
    try:
        res = run_case(args, qemu, fx)
    finally:
        fx.stop()
    elapsed = time.time() - t0
    res["timeout"] = args.timeout
    report(res, elapsed)

    if remaining() <= 0 and res["rc"] != 1:
        print("\n[RESULT] UNVERIFIED（超出 --timeout %ds，不当 PASS）" % args.timeout)
        return 2
    if res["rc"] == 0:
        print("\n[RESULT] OK（全绿）")
    elif res["rc"] == 2:
        print("\n[RESULT] UNVERIFIED / ENV（%s）" % (res["why"] or "环境问题"))
    else:
        print("\n[RESULT] FAIL（%s）" % (res["why"] or "有判据失败"))
    return res["rc"]


if __name__ == "__main__":
    sys.exit(main())
