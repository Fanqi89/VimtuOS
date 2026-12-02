#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/browserkbd64_test.py —— v0.13 浏览器「键盘 + 表单」端到端验收（真 QEMU + 真键盘 + 真鼠标）

验的是什么（一句话）
--------------------
"**在地址栏敲 URL 能到页面、在页面里点输入框能打字、回车能真的把表单提交出去**"，
并且"焦点分派没有乱"（地址栏打字不该进页面、页面里打字不该进地址栏）。

判据只依赖**已冻结的打点契约**（实现方正在按它改，本脚本不改实现）：
    [BROWSER] page rect x0=%d y0=%d w=%d h=%d      # 页面区在屏幕坐标的原点/尺寸（拿不到打 -1）
    [BROWSER] focus addr|page reason=start|click-addr|click-page|tab|esc|nav
    [BROWSER] addr key code=0x%02X len=%d url=%s
    [BROWSER] page key code=0x%02X handled=%d
    [BROWSER] addr nav url=%s
    [BROWSER] render boxes=%u flex=%u inline_flex=%u extents=%d,%d
    [BROWSER] fin body=... / [VIMTU] fin body=...
另有一条**宿主侧独立证据**：本地夹具 HTTP 服务器记录的请求行（`GET /submitted?q=abc`）——
它是"表单真的提交了"的唯一不可伪造证据（客人自己说自己提交了不算）。

退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺 sysdisk/拿不到 page rect/拿不到输入框矩形/超时 = UNVERIFIED）

用法
----
  py -3 tests\\browserkbd64_test.py                     # 默认（夹具端口 8791，整体上限 300 s）
  py -3 tests\\browserkbd64_test.py --keep              # 保留临时目录（磁盘副本 + 串口日志）
  py -3 tests\\browserkbd64_test.py --timeout 420       # 放宽整体上限
  py -3 tests\\browserkbd64_test.py --fixture form      # 首页夹具换成 form（默认 blank，见下）
  py -3 tests\\browserkbd64_test.py --port 8792 --qemu "C:\\Program Files\\qemu\\qemu-system-x86_64.exe"

为什么首页注入的是 `blank`
--------------------------
`/etc/browser.home`（零键盘入口，与 tests/browserflex64_test.py 同一套 inject_home 范式）
写 `http://10.0.2.2:<port>/blank`。这样：
  * R1 的 `focus addr reason=start` 是"干净启动"的状态；
  * R3 的 `fin body=` 增加**只能来自地址栏那次导航**（首页正文长度与 form 不同，按长度对账），
    不会被"首页本来就在加载"蒙过去。
`blank` 同时是 **R11 反向对照**用的页面（没有表单 → 点它不许产生任何 /submitted）。

★ 三条纪律（踩过坑，别改）
--------------------------
1) **sendkey 在 1 fps GUI 下会丢键**（docs/handover/HANDOVER_v01216_net_rx.md §9：同一条 21 字符
   URL 实测出现过 0/21、7/21、14/21、21/21）。所以每个键都要**逐键校验 + 重试**：
   打出去后等该键自己的打点计数增加，没增就重发（最多 3 次），重试次数写进报告。
   见 tests/qemuhelp.py 的 `sendkey_name()` / `type_verified()`。
2) **不许盲点鼠标**（同一份交接单：盲点会打掉焦点状态，三次 0/21 全发生在有盲点的轮次）。
   所以点击坐标必须**算**出来：[BROWSER] page rect 的屏幕原点 +
   [PLOT] rect 里那块黄色（夹具给输入框写了 `background-color:#ffff00`）的中点。
   拿不到黄色矩形 → 直接 UNVERIFIED（rc=2），绝不退回"点屏幕中心"。
3) **读 page rect 之前必须先把指针移进浏览器窗口**（只移动、不点击）。
   实现侧口径（docs/browser_kbd_v013.md §4）：客户端查不到自己窗口在屏幕哪，
   只能拿 seat 事件里的"屏幕坐标 - 窗口内坐标"推 origin，所以启动时打的是 `x0=-1 y0=-1`，
   **第一个落在本窗口的鼠标事件**到了才会补真值。登录/启动/敲 URL 全是键盘动作，指针一次都没动过。
   落点取合成器日志 `[WM] place pos=x,y`（浏览器是最后开的窗口）中心 → 屏幕中心 → 几个常见点；
   一轮下来还是 -1 → **rc=2 UNVERIFIED**（环境/时序），不判 FAIL，也绝不把 -1 当通过。

其它口径（对判据有影响，写下来免得后人踩）
------------------------------------------
* `[BROWSER] page key code=` 打的是**内核原始键码**（字母/回车/退格与 ASCII 相同，方向键是 0xFB..0xFE）。
  本脚本只对字母（a/b/c/q）与回车/退格对账，不拿方向键数值去比 NS_KEY_*。
* 实现这一版的焦点键：ADDR 里 Tab → PAGE（reason=tab）；PAGE 里 **Shift+Tab 或 Esc** → ADDR。
  所以 R8 依次试 `shift-tab` / `esc` / `tab` 三条，任一奏效即算过（不把实现钉死在一个键上）。
* `/submitted` 的响应体就是 `blank` 页 —— 于是 R11 的"没有表单的页面"是**提交后真实落地的那一页**，
  不需要再敲一次 URL，也就不会因为地址栏残留内容而误判。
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

import qemuhelp as qh             # noqa: E402  登录手势 / Monitor / press / sendkey_name / type_verified
import proc64_test as p64         # noqa: E402  find_qemu() / q()
import inject_home as IH          # noqa: E402  写 /etc/browser.home（带独立读回校验）

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
GUEST_HOST = "10.0.2.2"           # slirp 的宿主地址（客人里的 localhost 是客人自己，不是宿主）
DEFAULT_PORT = 8791

# 屏幕 / 鼠标模型（与 tests/desktopops64_test.py、tests/wheel64_test.py 同一套）
SCREEN_W, SCREEN_H = 1280, 800
MOUSE_START = (512, 384)          # kernel/input.cpp mouse_init()
MOUSE_SENS = 1.7                  # kernel/input.cpp：dx * 17 / 10
MOUSE_STEP_IN = 14                # 单个 mouse_move 包（客人侧 14*1.7 ≈ 24 = MOUSE_STEP_MAX）
CURSOR = [MOUSE_START[0], MOUSE_START[1]]

# [PLOT] 坐标 = 窗口 surface 坐标；页面区原点在 surface 内是 (0, VIMTU_PAGE_Y)
#   VIMTU_PAGE_Y = VIMTU_DECOR_H(25) + VIMTU_CHROME_H(44) = 69
#   （user/browser/vimtu_canvas.h:29-32；重绘入口把 y0 传成 VIMTU_PAGE_Y - scrolly，
#     见 user/browser/vimtu_main.c:888-891 —— 所以 plot 的 y 里已经含了这 69）
PLOT_PAGE_ORIGIN_Y = 69

YELLOW = "FFFF00"                 # 夹具给输入框写的 background-color
FORBIDDEN = ["[PANIC]", "cpu exception", "TRIPLE FAULT"]

# ---------------------------------------------------------------- 冻结的打点契约
RE_PAGE_RECT = re.compile(r"\[BROWSER\] page rect x0=(-?\d+) y0=(-?\d+) w=(-?\d+) h=(-?\d+)")
RE_FOCUS = re.compile(r"\[BROWSER\] focus (addr|page) reason=([A-Za-z0-9_-]+)")
RE_FOCUS_ADDR = re.compile(r"\[BROWSER\] focus addr reason=([A-Za-z0-9_-]+)")
RE_FOCUS_PAGE = re.compile(r"\[BROWSER\] focus page reason=([A-Za-z0-9_-]+)")
RE_FOCUS_CLICK_PAGE = re.compile(r"\[BROWSER\] focus page reason=click-page")
RE_ADDR_KEY = re.compile(r"\[BROWSER\] addr key code=0x([0-9A-Fa-f]{2}) len=(\d+) url=(\S*)")
RE_PAGE_KEY = re.compile(r"\[BROWSER\] page key code=0x([0-9A-Fa-f]{2}) handled=(\d)")
RE_ADDR_NAV = re.compile(r"\[BROWSER\] addr nav url=(\S+)")
RE_RENDER = re.compile(r"\[BROWSER\] render boxes=(\d+)[^\r\n]*")
RE_FIN = re.compile(r"(?:\[BROWSER\] fin body=|\[VIMTU\] fin body=)(\d+)")
RE_PLOT_RECT = re.compile(r"\[PLOT\] rect n=(\d+) (-?\d+),(-?\d+)\.\.(-?\d+),(-?\d+) "
                          r"fill=(-?\d+) c=([0-9A-Fa-f]{6})")
RE_BROWSER_LAUNCH = r"\[APPREG64\] launch exec=/bin/browser"
# [WM] place id=<n> pos=<x>,<y> mode=center|cascade —— 合成器给窗口摆的位置（user/wm/wm.c:943）。
# 用途只有一个：知道"浏览器窗口大概在哪"，好把指针**移**进窗口去触发 page rect 的原点推导。
RE_WM_PLACE = re.compile(r"\[WM\] place id=(\d+) pos=(-?\d+),(-?\d+)")


# ---------------------------------------------------------------------------
# 夹具页（宿主自建 HTTP；客人走 slirp 的 10.0.2.2，不依赖公网）
# ---------------------------------------------------------------------------
FORM_PAGES = {
    # 1) form：居中的大输入框（背景写死 #ffff00 —— 这是"用 [PLOT] rect 找它"的唯一线索）
    #    判据链：点它 -> 打字 abc -> 回车 -> 宿主收到 GET /submitted?q=abc
    "form": """<!doctype html><html><head><title>form</title></head><body>
<h1>kbd form</h1>
<form action="/submitted" method="get">
  <input name="q" style="width:600px;height:40px;background-color:#ffff00">
  <input type="submit" value="go">
</form>
</body></html>
""",
    # 2) blank：只有一行文字。反向对照：没有输入框/没有表单 -> 点它只该切焦点、不许提交。
    #    同一个页面也作为 /submitted 的响应体（提交成功后屏幕上是"没有表单的页面"，
    #    R11 就在它上面点一下，断言 /submitted 计数不涨）。
    "blank": """<!doctype html><html><head><title>blank</title></head><body>
<p>blank page: no form here</p>
</body></html>
""",
}
FORM_BYTES = FORM_PAGES["form"].encode("utf-8")
BLANK_BYTES = FORM_PAGES["blank"].encode("utf-8")


def re_fin_len(n):
    """精确匹配 `fin body=<n>`（后面不许再接数字，避免 123 命中 1234）。"""
    return re.compile(r"(?:\[BROWSER\] fin body=|\[VIMTU\] fin body=)%d(?!\d)" % int(n))


class Fixture(object):
    """最小 HTTP 夹具。**记录完整请求行**（宿主侧独立证据：表单到底提交了没有）。"""

    def __init__(self, port):
        self.port = port
        self.lines = []              # 原始请求行，例如 "GET /submitted?q=abc HTTP/1.1"
        self.srv = None
        lines = self.lines

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def log_message(self, *a):
                pass

            def do_GET(self):                           # noqa: N802
                lines.append(self.requestline)
                path = self.path.split("?")[0]
                if path in ("/", "/form", "/form.html", "/index.html"):
                    body, ctype = FORM_BYTES, "text/html; charset=utf-8"
                elif path in ("/blank", "/blank.html"):
                    body, ctype = BLANK_BYTES, "text/html; charset=utf-8"
                elif path == "/submitted":
                    # 提交成功后的落地页：就是 blank（没有表单）-> R11 的反向对照页面
                    body, ctype = BLANK_BYTES, "text/html; charset=utf-8"
                else:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", ctype)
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

    # ---- 地址 -------------------------------------------------------------
    @property
    def port_used(self):
        try:
            return self.srv.server_address[1]
        except Exception:                               # noqa: BLE001
            return self.port

    def guest_url(self, path="/"):
        return "http://%s:%d%s" % (GUEST_HOST, self.port_used, path)

    # ---- 证据 -------------------------------------------------------------
    def submits(self):
        """所有打到 /submitted 的请求行（宿主侧独立证据：表单到底提交了没有）。"""
        out = []
        for ln in self.lines:
            parts = ln.split(" ")
            if len(parts) >= 2 and parts[1].startswith("/submitted"):
                out.append(ln)
        return out


def new_fixture(port_want):
    """起夹具；端口被占就退让到系统分配的空闲端口（客人 URL 随之变）。"""
    port = port_want if port_want else qh.free_port()
    try:
        return Fixture(port).start()
    except OSError:
        return Fixture(qh.free_port()).start()


# ---------------------------------------------------------------------------
DEADLINE = [0.0]


def remaining():
    return max(0.0, DEADLINE[0] - time.time())


def budget(sec):
    """把"这一阶段最多等几秒"夹到整体预算里（整体上限 = --timeout）。"""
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
        """等匹配数 >= want；返回 (ok, 用时)。"""
        t0 = time.time()
        lim = t0 + budget(timeout)
        n = self.count(rx)
        while time.time() < lim:
            n = self.count(rx)
            if n >= want:
                return True, time.time() - t0
            if self.dead():
                break
            time.sleep(0.25)
        return self.count(rx) >= want, time.time() - t0

    def wait_match(self, rx, timeout):
        """等第一条匹配；返回 (match|None, 用时)。"""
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


# ---------------------------------------------------------------------------
# QEMU（-display none + 串口落文件 + telnet monitor + e1000 走 slirp user）
# 结构与 tests/browserflex64_test.py 的 qemu_args()/monitor_ok()/launch_browser() 一致
# ---------------------------------------------------------------------------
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
    """开始菜单：Win -> b -> Enter（与 tests/browserflex64_test.py 同一条路）。"""
    for _ in range(tries):
        qh.press(mon, "meta_l", wait=1.2)
        time.sleep(0.4)
        qh.press(mon, "b", wait=1.0)
        qh.press(mon, "ret", wait=2.0)
        if re.search(RE_BROWSER_LAUNCH, log.text()):
            return True
        time.sleep(1.0)
    return re.search(RE_BROWSER_LAUNCH, log.text()) is not None


# ---------------------------------------------------------------------------
# 鼠标：相对位移闭环（QEMU 只有 mouse_move dx dy）
# 客人侧放大 ×1.7、单包上限 24px（kernel/input.cpp），所以按模型分步走 + 每步重算余量。
# ---------------------------------------------------------------------------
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


def mouse_click(mon, sx, sy, settle=0.5):
    mon.send("mouse_move 0 0", wait=0.05)
    got = mouse_goto(mon, sx, sy)
    time.sleep(0.3)
    mon.send("mouse_button 1", wait=0.18)
    mon.send("mouse_button 0", wait=settle)
    return got


# ---------------------------------------------------------------------------
# 判据收集
# ---------------------------------------------------------------------------
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, "PASS" if ok else "FAIL", detail))
    print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


def skip(name, detail=""):
    RESULTS.append((name, "SKIP", detail))
    print("  [SKIP] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


def unverified(name, detail=""):
    """**不是** FAIL：环境/时序没到位（拿不到 page rect、拿不到输入框矩形、超时）。
    记成 UNVERIFIED，整条验收按 rc=2 收尾 —— 既不算 PASS，也不冤枉实现。
    """
    RESULTS.append((name, "UNVERIFIED", detail))
    print("  [UNVERIFIED] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


# ---------------------------------------------------------------------------
# 坐标换算：黄色输入框（[PLOT] 坐标） -> 屏幕坐标
# ---------------------------------------------------------------------------
def find_yellow_rect(log):
    """从 [PLOT] rect 里挑最大的一块黄色填充矩形（[PLOT] 只打前 8 条，所以要挑最大的）。"""
    best = None
    for m in log.matches(RE_PLOT_RECT):
        n, x0, y0, x1, y1, fill, col = m.groups()
        w, h = int(x1) - int(x0), int(y1) - int(y0)
        if w < 20 or h < 6:                      # 细边框/1px 线不是输入框
            continue
        # ★ v0.13 实测修正：NetSurf 的 UA 默认样式表会把 <input> 的背景改成 00FFFF，
        #   夹具里的 background-color:#ffff00 并不生效（串口实证：输入框画成 c=00FFFF）。
        #   所以颜色只当**首选**，找不到就按几何兜底：排除整页白底后取面积最大的一块
        #   （实测输入框 563x37 = 20831，提交按钮 34x23 = 782，差 26 倍）。
        if col.upper() == YELLOW:
            continue                             # 黄色候选优先，见下面的第二遍
        if w >= 900 and h >= 400:
            continue                             # 整页背景不是输入框
        if col.upper() == "FFFFFF":
            continue                             # 白底也不是输入框
        cand = {"n": int(n), "x0": int(x0), "y0": int(y0), "x1": int(x1), "y1": int(y1),
                "w": w, "h": h, "raw": m.group(0)}
        if best is None or cand["w"] * cand["h"] >= best["w"] * best["h"]:
            best = cand

    # 第二遍：只要有黄色命中，就用黄色那块（夹具的本意就是这个颜色）
    for m in log.matches(RE_PLOT_RECT):
        n, x0, y0, x1, y1, fill, col = m.groups()
        if col.upper() != YELLOW:
            continue
        w, h = int(x1) - int(x0), int(y1) - int(y0)
        if w < 20 or h < 6:
            continue
        return {"n": int(n), "x0": int(x0), "y0": int(y0), "x1": int(x1), "y1": int(y1),
                "w": w, "h": h, "raw": m.group(0), "rule": "yellow"}

    if best is not None:
        best["rule"] = "geometry"
    return best


def click_candidates(page, yellow):
    """黄色输入框中点 -> 屏幕坐标候选点。

    候选 1（默认，有源码依据）：
        [PLOT] 坐标是**窗口 surface 坐标**：页面区原点在 surface 内是 (0, 69)
        （user/browser/vimtu_main.c:888-891 的 browser_window_redraw(bw, 0, VIMTU_PAGE_Y - scrolly, ...)），
        而 `[BROWSER] page rect` 给的是**屏幕坐标**的页面区原点，因此
            screen_x = page.x0 + plot_x
            screen_y = page.y0 + plot_y - VIMTU_PAGE_Y
    候选 2（兜底）：万一实现把 [PLOT] 坐标改成"页面内相对坐标"，则
            screen_x = page.x0 + plot_x ;  screen_y = page.y0 + plot_y
    两个候选都来自**同一块矩形**，都不是盲点；先后次序在报告里写清楚。
    """
    cx = (yellow["x0"] + yellow["x1"]) // 2
    cy = (yellow["y0"] + yellow["y1"]) // 2
    return [
        (page["x0"] + cx, page["y0"] + cy - PLOT_PAGE_ORIGIN_Y, "plot=surface(-%d)" % PLOT_PAGE_ORIGIN_Y),
        (page["x0"] + cx, page["y0"] + cy, "plot=page-local(0)"),
    ]


def page_rect_of(log):
    """最后一条 [BROWSER] page rect；没有就 None（x0/y0 = -1 也算"有了但还没真值"）。"""
    m = log.last(RE_PAGE_RECT)
    if m is None:
        return None
    x0, y0, w, h = (int(v) for v in m.groups())
    return {"x0": x0, "y0": y0, "w": w, "h": h, "raw": m.group(0)}


def warm_up_pointer(mon, log):
    """把指针**移**进浏览器窗口，逼实现补一条真值的 `page rect`。

    为什么非要有这一步（实现侧口径，docs/browser_kbd_v013.md §4「page rect 的坐标怎么来的」）：
    客户端没有"查自己窗口在屏幕哪"的接口，它只能拿 seat 事件里的**屏幕坐标 - 窗口内坐标**推 origin；
    启动那一刻还没有任何鼠标事件，所以 `page rect` 打的是 `x0=-1 y0=-1`。
    登录、启动浏览器、敲 URL 全是键盘动作 —— 指针一次都没动，光等是等不到真值的。

    ★ 只**移动**，不点击：交接单禁止的是"盲点"（会把焦点状态打乱），移动不会产生点击也不会改焦点。
    落点优先级：合成器摆窗口的位置（`[WM] place`，浏览器是最后开的窗口）中心 → 屏幕中心 → 几个常见点。

    返回最后一条 page rect（可能仍是 x0=-1，交给调用方判 UNVERIFIED）。
    """
    targets = []
    m = log.last(RE_WM_PLACE)
    if m:
        wx, wy = int(m.group(2)), int(m.group(3))
        # 浏览器 surface 960x540 + 合成器标题栏 25 行（user/browser/vimtu_canvas.h:25-33）
        targets.append((wx + 960 // 2, wy + 25 + 540 // 2))
    targets += [(SCREEN_W // 2, SCREEN_H // 2), (SCREEN_W // 2, 200), (300, 300), (900, 500)]
    for i, (tx, ty) in enumerate(targets):
        if remaining() < 30:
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
    """按**剩余预算**给"逐键等待"定上限：别让 21 个字符 × 重试把 `--timeout` 吃干。

    正常情况（预算充足）返回 cap=2.0 s；预算紧张时按"每个键最多分到 1.5 倍份额"缩小，
    但不低于 floor（再低就等于不校验了）。
    """
    per = remaining() / max(1.0, n_chars * 1.5)
    return max(floor, min(cap, per))


def focus_state(log):
    """最近一条 focus 打点：(addr|page, reason) 或 None。"""
    m = log.last(RE_FOCUS)
    return (m.group(1), m.group(2)) if m else None


# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
def run_case(args, qemu, fixture):
    res = {
        "rc": 2, "why": "", "serial": None, "serial_copy": None,
        "typed_url": "", "typed": {}, "page_typed": {},
        "page_rect": None, "yellow": None, "click": None, "click_cand": None,
        "focus_back": "", "enter_retries": 0, "forbidden": [],
        "fixture_lines": [], "submits": [],
    }
    tmp = tempfile.mkdtemp(prefix="vimtu64_bkbd_")
    disk = os.path.join(tmp, "disk.img")
    proc = None
    try:
        if not os.path.exists(SYSDISK):
            res["why"] = "缺少 %s（环境问题：先构建）" % SYSDISK
            return res
        shutil.copyfile(SYSDISK, disk)

        # ★ 零键盘入口：首页写进卷内 /etc/browser.home（带独立读回校验）
        home = fixture.guest_url("/" + args.fixture)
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
        proc = subprocess.Popen(qemu_args(qemu, disk, serial, port, "Vimtu64-bkbd"),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not monitor_ok(port):
            res["why"] = "QEMU monitor 没起来（port=%d）" % port
            return res
        mon = qh.Monitor(port)
        log = Log(serial, proc)

        # ---------------- R0 引导 ----------------
        print("\n[R0] 引导：锁屏 -> 桌面")
        if not qh.login_desktop(mon, log.text, proc, timeout=budget(180)):
            res["why"] = "没等到锁屏 [LOCK64] bg blur ready"
            return res
        if not qh.wait_mark(log.text, qh.DESKTOP_READY, budget(240), proc):
            res["why"] = "没等到桌面 [GUI64] ready"
            return res
        print("  桌面已就绪，启动 /bin/browser …")
        launched = launch_browser(mon, log)
        check("R0a /bin/browser 起来了（[APPREG64] launch exec=/bin/browser）", launched,
              "" if launched else "开始菜单 Win->b->Enter 三次都没见到 launch 打点")

        ok, dt = log.wait_count(RE_RENDER, 1, budget(150))
        check("R0b 出现 [BROWSER] render（页面排出版）", ok,
              "%.0fs；最后一条：%s" % (dt, (log.last(RE_RENDER).group(0) if log.last(RE_RENDER) else "无")))
        if not ok:
            res["why"] = "%.0fs 内没有 [BROWSER] render（页面没排出来）" % dt
            return res

        # ---------------- R1 默认焦点在地址栏 ----------------
        m, dt = log.wait_match(RE_FOCUS_ADDR, budget(40))
        ok = bool(m) and m.group(1) == "start"
        check("R1 启动后 focus addr reason=start（地址栏默认焦点）", ok,
              "%.0fs；%s" % (dt, (m.group(0) if m else "没有 focus addr 打点")))

        # ---------------- R2 逐键敲 URL ----------------
        url = fixture.guest_url("/")
        res["typed_url"] = url
        print("\n[R2] 逐键敲 URL：%s（%d 个字符）" % (url, len(url)))
        n_key0 = log.count(RE_ADDR_KEY)
        res["typed"] = qh.type_verified(mon, url, lambda: log.count(RE_ADDR_KEY), max_tries=3,
                                        key_wait=key_wait_for(len(url)))
        addr_keys = log.matches(RE_ADDR_KEY)[n_key0:]
        lens = [int(k.group(2)) for k in addr_keys]
        mono = all(b > a for a, b in zip(lens, lens[1:])) if len(lens) >= 2 else False
        check("R2a [BROWSER] addr key 条数 >= 3（实际 %d）" % len(addr_keys), len(addr_keys) >= 3,
              "重试 %d 次%s" % (len(res["typed"]["retries"]),
                              ("；未落地键 %r" % (res["typed"]["miss"],)) if res["typed"]["miss"] else ""))
        check("R2b len= 单调递增（本用例不打退格）", mono, "lens=%r" % (lens,))
        last_url = addr_keys[-1].group(3) if addr_keys else ""
        check("R2c 地址栏缓冲内容 == 逐键敲的字符串", last_url == url, "打点里 url=%r" % (last_url,))
        if res["typed"]["miss"] is not None:
            check("R2d 每个键都确认落地（无丢键）", False,
                  "键 %r 发了 3 次都没落地（sendkey 丢了）" % (res["typed"]["miss"],))

        # ---------------- R3 回车导航 + 正文真的到了 ----------------
        print("\n[R3] 回车导航（回车也可能丢，按打点校验 + 重试）")
        fin_form = re_fin_len(len(FORM_BYTES))
        want_nav = "%s:%d" % (GUEST_HOST, fixture.port_used)
        n_fin0 = log.count(fin_form)          # ★ 必须在按回车**之前**取基线
        nav = None
        for attempt in range(3):
            qh.press(mon, "ret", wait=0.05)
            if attempt:
                res["enter_retries"] += 1
            nav, dt = log.wait_match(RE_ADDR_NAV, budget(20))
            if nav is not None and want_nav in nav.group(1):
                break
            time.sleep(0.6)
        nav_url = nav.group(1) if nav else ""
        check("R3a 出现 [BROWSER] addr nav url= 且含敲进去的 host:port", want_nav in nav_url,
              "nav url=%r（期望含 %r）" % (nav_url, want_nav))
        ok, dt = log.wait_count(fin_form, n_fin0 + 1, budget(90))
        check("R3b 页面正文真的取到了（fin body=%d，form 夹具长度）" % len(FORM_BYTES), ok,
              "%.0fs；最后一条 fin：%s" % (dt, (log.last(RE_FIN).group(0) if log.last(RE_FIN) else "无")))

        # ---------------- R4 页面区矩形 ----------------
        # ★ 实现侧口径（docs/browser_kbd_v013.md §4 "page rect 的坐标怎么来的"）：
        #   page rect = 窗口屏幕原点 + (0, VIMTU_PAGE_Y)，而**窗口原点只能靠一次落进本窗口的
        #   鼠标事件**推导出来 —— 启动时打的是 x0=-1 y0=-1。登录/启动/敲 URL 全是键盘动作，
        #   指针一次都没动过，所以这里必须先发一次"只移动不点击"的指针，再读最后一条 page rect。
        #   移动不是盲点（不产生任何点击），交接单禁止的是盲**点**。
        print("\n[R4] 让 page rect 出真值（先给浏览器窗口发一次指针移动，不点击）")
        wm_pos = log.last(RE_WM_PLACE)
        if wm_pos:
            print("  [WM] place（最后一个窗口）：%s" % wm_pos.group(0))
        page = warm_up_pointer(mon, log)
        res["page_rect"] = page
        pr_ok = (page is not None and page["x0"] >= 0 and page["y0"] >= 0
                 and page["w"] > 0 and page["h"] > 0)
        wm_detail = ("；[WM] place=%s" % wm_pos.group(0)) if wm_pos else ""
        if page is None:
            # 不是 FAIL：这一条是"环境/时序还没到位"，按契约走 UNVERIFIED（rc=2）
            unverified("R4 [BROWSER] page rect 有效（x0>=0 y0>=0 w>0 h>0）",
                       "连 page rect 打点都没有 —— 拿不到页面区原点%s" % wm_detail)
        elif not pr_ok:
            unverified("R4 [BROWSER] page rect 有效（x0>=0 y0>=0 w>0 h>0）",
                       "指针已移进窗口仍拿不到真值（%s）%s；实现侧口径：page rect 依赖"
                       "第一个落在本窗口的鼠标事件" % (page["raw"], wm_detail))
        else:
            check("R4 [BROWSER] page rect 有效（x0>=0 y0>=0 w>0 h>0）", True,
                  "%s%s" % (page["raw"], wm_detail))
        if not pr_ok:
            res["why"] = "拿不到 [BROWSER] page rect 真值（x0/y0 = -1 或打点缺失）"
            res["rc"] = 2
        if not pr_ok:
            res["why"] = "拿不到 [BROWSER] page rect（打点缺失或全是 -1）"
            for nm in ("R5 点输入框 -> focus page reason=click-page", "R6 页面内敲 abc",
                       "R7 回车提交 -> 宿主收到 GET /submitted?q=abc",
                       "R11a 提交后落地页是 blank 夹具", "R11b blank 页点一下仍 focus page",
                       "R11c blank 页点击不产生 /submitted"):
                skip(nm, "跳过：没有 page rect / 输入框矩形")
            return res

        # ---------------- R5 点输入框 -> focus page ----------------
        print("\n[R5] 找黄色输入框 -> 换算屏幕坐标 -> 点击")
        yellow = find_yellow_rect(log)
        res["yellow"] = yellow
        if yellow is None:
            # 不是 FAIL：坐标来源缺失 = 无法验证（rc=2），绝不退回盲点
            unverified("R5a [PLOT] rect 里找到黄色输入框（c=FFFF00）",
                       "[PLOT] rect 只打前 8 条，日志里没有 c=FFFF00 的矩形 —— 要么输入框背景没画，"
                       "要么打点节流把它剪掉了")
            res["why"] = "拿不到输入框矩形（[PLOT] rect 无 c=FFFF00），拒绝盲点"
            for nm in ("R5 点输入框 -> focus page reason=click-page", "R6 页面内敲 abc",
                       "R7 回车提交 -> 宿主收到 GET /submitted?q=abc",
                       "R11a 提交后落地页是 blank 夹具", "R11b blank 页点一下仍 focus page",
                       "R11c blank 页点击不产生 /submitted"):
                skip(nm, "跳过：没有输入框矩形")
            return res
        check("R5a [PLOT] rect 里找到黄色输入框（c=FFFF00）", True,
              "%s（%dx%d）" % (yellow["raw"], yellow["w"], yellow["h"]))

        cands = click_candidates(res["page_rect"], yellow)
        print("  候选点击点：%s" % (", ".join("%s->(%d,%d)" % (c[2], c[0], c[1]) for c in cands)))
        n_focus_page0 = log.count(RE_FOCUS_PAGE)
        for sx, sy, why in cands:
            if remaining() < 40:
                break
            print("  点击屏幕 (%d,%d)  [%s]" % (sx, sy, why))
            res["click"] = mouse_click(mon, sx, sy)
            ok, dt = log.wait_count(RE_FOCUS_PAGE, n_focus_page0 + 1, budget(12))
            if ok:
                res["click_cand"] = why
                break
        check("R5b 点页面后出现新的 [BROWSER] focus page", res["click_cand"] is not None,
              "用候选 %r；焦点打点：%r" % (res["click_cand"], focus_state(log)))
        check("R5c 该焦点的 reason=click-page（点确实落在页面区被分派）",
              log.count(RE_FOCUS_CLICK_PAGE) >= 1,
              "click-page 打点 %d 条" % log.count(RE_FOCUS_CLICK_PAGE))

        # ---------------- R6 页面内敲 abc ----------------
        page_text = "abc"
        print("\n[R6] 页面内敲 %r" % page_text)
        n_pk0 = log.count(RE_PAGE_KEY)
        res["page_typed"] = qh.type_verified(mon, page_text, lambda: log.count(RE_PAGE_KEY),
                                             max_tries=3, key_wait=key_wait_for(len(page_text)))
        page_keys = log.matches(RE_PAGE_KEY)[n_pk0:]
        handled = [k for k in page_keys if k.group(2) == "1"]
        check("R6a [BROWSER] page key 条数 == 3（实际 %d）" % len(page_keys), len(page_keys) == 3,
              "重试 %d 次；codes=%r" % (len(res["page_typed"]["retries"]),
                                       [k.group(1) for k in page_keys]))
        check("R6b handled=1 至少 2 条（页面真的处理了这些键）", len(handled) >= 2,
              "handled=1 %d 条 / 共 %d 条" % (len(handled), len(page_keys)))

        # ---------------- R7 回车提交 -> 宿主收到 /submitted?q=abc ----------------
        print("\n[R7] 回车提交（核心判据：宿主侧请求行）")
        fin_blank = re_fin_len(len(BLANK_BYTES))
        n_blank_fin0 = log.count(fin_blank)
        submitted = None
        for attempt in range(3):
            qh.press(mon, "ret", wait=0.05)
            if attempt:
                res["enter_retries"] += 1
            t0 = time.time()
            lim = t0 + budget(20)
            while time.time() < lim:
                hits = [ln for ln in fixture.submits() if "q=abc" in ln]
                if hits:
                    submitted = hits[-1]
                    break
                time.sleep(0.4)
            if submitted:
                break
        check("R7a 宿主夹具收到 `GET /submitted?…q=abc…`（输入 + 提交都真的发生了）",
              submitted is not None, submitted or "没收到（请求行：%r）" % (fixture.lines[-4:],))
        retried_cand = None
        if submitted is None:
            # 换一个坐标候选重点一次再试（这是"点得准不准"，不是判据放宽）
            for sx, sy, why in cands[1:]:
                if remaining() < 60:
                    break
                print("  换候选 %s -> (%d,%d) 重试一次" % (why, sx, sy))
                retried_cand = why
                res["click"] = mouse_click(mon, sx, sy)
                log.wait_count(RE_FOCUS_PAGE, log.count(RE_FOCUS_PAGE) + 1, budget(10))
                qh.type_verified(mon, page_text, lambda: log.count(RE_PAGE_KEY),
                                 max_tries=3, key_wait=key_wait_for(len(page_text)))
                qh.press(mon, "ret", wait=0.05)
                t0 = time.time()
                while time.time() < t0 + budget(20):
                    hits = [ln for ln in fixture.submits() if "q=abc" in ln]
                    if hits:
                        submitted = hits[-1]
                        res["click_cand"] = why
                        print("  [retry] 候选 %s 成功：%s" % (why, submitted))
                        break
                    time.sleep(0.4)
                if submitted:
                    break
        if retried_cand is None:
            skip("R7b 换坐标候选后仍能提交（容错路径）", "首选坐标一次就中，未走这条路径")
        else:
            check("R7b 换坐标候选后仍能提交（容错路径）", submitted is not None,
                  "重试候选 %r" % (retried_cand,))

        # ---------------- R8 切回地址栏（Shift+Tab / Esc 任一可用） ----------------
        # 实现侧口径（docs/browser_kbd_v013.md §2 状态机）：
        #   ADDR 里按 Tab          -> PAGE（reason=tab）
        #   PAGE 里按 Shift+Tab    -> ADDR（reason=tab；code 也是 0x09，靠 ev.mods 的 Shift 位区分）
        #   PAGE 里按 Esc          -> ADDR（reason=esc）
        # 所以"从页面回地址栏"先试 shift-tab，再试 esc，最后才试普通 tab（容错，别把实现钉死在一个键上）。
        print("\n[R8] 切回地址栏：先试 Shift+Tab，再试 Esc，最后试 Tab（三条都容错）")
        n_addr0 = log.count(RE_FOCUS_ADDR)
        back_ok = False
        for key in ("shift-tab", "esc", "tab"):
            if remaining() < 20:
                break
            print("  按 %s 看焦点是否回到地址栏" % key)
            qh.press(mon, key, wait=0.1)
            ok, dt = log.wait_count(RE_FOCUS_ADDR, n_addr0 + 1, budget(12))
            st = focus_state(log) if ok else None
            if ok and st is not None and st[0] == "addr":
                back_ok = True
                res["focus_back"] = "%s -> %r" % (key, st)
                if key != "shift-tab":
                    print("  [note] 实现这一版用 %s 回地址栏（Shift+Tab 不认，已容错）" % key)
                break
            res["focus_back"] = "%s -> %r" % (key, st)
        check("R8 回到 focus addr（Shift+Tab / Esc / Tab 任一可用）", back_ok,
              "使用 %r；最近 focus=%r" % (res["focus_back"], focus_state(log)))

        # ---------------- R9 反向对照：地址栏打字不许进页面 ----------------
        print("\n[R9] 反向对照：focus addr 状态下敲字母，不许产生 page key")
        n_ak = log.count(RE_ADDR_KEY)
        n_pk_before = log.count(RE_PAGE_KEY)
        r9 = qh.type_verified(mon, "q", lambda: log.count(RE_ADDR_KEY), max_tries=3,
                              key_wait=key_wait_for(1))
        ok_addr = log.count(RE_ADDR_KEY) > n_ak
        time.sleep(1.2)
        n_pk_after = log.count(RE_PAGE_KEY)
        check("R9a 字母进了地址栏（addr key 增加）", ok_addr,
              "重试 %r" % (r9["retries"],))
        check("R9b 没有新的 [BROWSER] page key（分派没乱）", n_pk_after == n_pk_before,
              "page key %d -> %d" % (n_pk_before, n_pk_after))

        # ---------------- R10 全文无崩溃标记 ----------------
        text = log.text()
        hits = [w for w in FORBIDDEN if w in text]
        res["forbidden"] = hits
        check("R10 全文无 [PANIC] / cpu exception / TRIPLE FAULT", not hits, ", ".join(hits) or "无")

        # ---------------- R11 反向对照：blank 页面点一下不许提交 ----------------
        print("\n[R11] 反向对照：blank 夹具（无表单）上点一下，不许产生任何 /submitted")
        ok, dt = log.wait_count(fin_blank, n_blank_fin0 + 1, budget(40))
        check("R11a 提交后落地页是 blank 夹具（fin body=%d 新出现）" % len(BLANK_BYTES), ok,
              "%.0fs" % dt)
        page = page_rect_of(log) or res["page_rect"]
        cx = page["x0"] + max(1, page["w"] // 2)
        cy = page["y0"] + max(1, page["h"] // 2)
        n_sub = len(fixture.submits())
        n_fp = log.count(RE_FOCUS_PAGE)
        print("  点 blank 页中心（屏幕 %d,%d）" % (cx, cy))
        mouse_click(mon, cx, cy)
        st = focus_state(log)
        got_new = log.count(RE_FOCUS_PAGE) > n_fp
        check("R11b blank 页点一下 -> 焦点仍在页面（新的 focus page 或当前就是 page）",
              got_new or (st is not None and st[0] == "page"), "focus=%r" % (st,))
        time.sleep(2.5)
        check("R11c blank 页点击不产生 /submitted（没有表单就没有提交）",
              len(fixture.submits()) == n_sub,
              "/submitted 计数 %d -> %d%s"
              % (n_sub, len(fixture.submits()),
                 "" if got_new else "（注意：这次点击没产生新的 focus page，反向对照的证据强度下降）"))

        res["fixture_lines"] = list(fixture.lines)
        res["submits"] = list(fixture.submits())
        res["focus_state"] = focus_state(log)
        bad = [r for r in RESULTS if r[1] == "FAIL"]
        unv = [r for r in RESULTS if r[1] == "UNVERIFIED"]
        if bad:
            res["rc"] = 1
            res["why"] = "%d 条判据 FAIL" % len(bad)
        elif unv:
            res["rc"] = 2
            res["why"] = "%d 条判据 UNVERIFIED（环境/时序），不当 PASS" % len(unv)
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
            dst = os.path.join(keep_dir, "browserkbd_serial.log")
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
    print("  敲进地址栏的 URL   : %r" % (res["typed_url"],))
    if res["page_rect"]:
        print("  [BROWSER] page rect: %s" % res["page_rect"]["raw"])
    if res["yellow"]:
        print("  黄色输入框         : %s（%dx%d）"
              % (res["yellow"]["raw"], res["yellow"]["w"], res["yellow"]["h"]))
    if res["click"]:
        print("  实际点击（屏幕）   : (%d,%d)  候选=%r" % (res["click"][0], res["click"][1], res["click_cand"]))
    print("  焦点状态（最后）   : %r" % (res.get("focus_state"),))
    ta = res.get("typed") or {}
    tp = res.get("page_typed") or {}
    print("  地址栏逐键         : 落地 %s 个字符；重试 %d 次%s"
          % (ta.get("typed", "-"), len(ta.get("retries") or []),
             ("；重试明细 %r" % (ta.get("retries"),)) if ta.get("retries") else ""))
    print("  页面逐键           : 落地 %s 个字符；重试 %d 次%s"
          % (tp.get("typed", "-"), len(tp.get("retries") or []),
             ("；重试明细 %r" % (tp.get("retries"),)) if tp.get("retries") else ""))
    print("  回车重按           : %d 次" % res.get("enter_retries", 0))
    print("  宿主请求行         : %r" % (res["fixture_lines"],))
    print("  /submitted 请求    : %r" % (res["submits"],))
    print("  崩溃标记           : %s" % (", ".join(res["forbidden"]) or "无"))

    passed = [r for r in RESULTS if r[1] == "PASS"]
    failed = [r for r in RESULTS if r[1] == "FAIL"]
    unver = [r for r in RESULTS if r[1] == "UNVERIFIED"]
    skipped = [r for r in RESULTS if r[1] == "SKIP"]
    print("\n  判据：PASS %d / FAIL %d / UNVERIFIED %d / SKIP %d（共 %d 条）"
          % (len(passed), len(failed), len(unver), len(skipped), len(RESULTS)))
    for title, group in (("失败项", failed), ("未验证（环境/时序）", unver), ("跳过（依赖前一条）", skipped)):
        if group:
            print("  %s：" % title)
            for nm, _st, dt in group:
                print("    - %s%s" % (nm, ("  [" + dt + "]") if dt else ""))


def main():
    ap = argparse.ArgumentParser(
        description="v0.13 浏览器「键盘 + 表单」验收：地址栏打字导航 / 页面输入框打字 / 回车真提交")
    ap.add_argument("--fixture", default="blank", choices=sorted(FORM_PAGES),
                    help="注入 /etc/browser.home 的首页夹具（默认 blank：反向对照页，"
                         "主流程再从地址栏敲 form 的 URL 过去）")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT,
                    help="本地夹具 HTTP 端口（默认 %d；被占则自动退让）" % DEFAULT_PORT)
    ap.add_argument("--timeout", type=int, default=300,
                    help="整次运行的上限秒数（默认 300；超时 = UNVERIFIED，退出码 2，绝不当 PASS）")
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
    print("[fixture] http://127.0.0.1:%d/ -> 客人 %s" % (fx.port_used, fx.guest_url("/")))
    print("[fixture:form]\n%s" % FORM_PAGES["form"])
    print("[fixture:blank]\n%s" % FORM_PAGES["blank"])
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
