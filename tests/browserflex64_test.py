#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/browserflex64_test.py —— ★ v0.12.21：Flex **真页取证**（不是门禁）

目的（只做一件事）
------------------
在**真 QEMU 里跑真网页**，把 `user/browser/vimtu_main.c` 打的那一行抓回来：

    [BROWSER] render boxes=<n> flex=<n> inline_flex=<n>

`flex=` 是分界线：
  * `flex=0`（**连本地 flex 夹具也 0**）-> display:flex 根本没进 cascade（CSS 层 / 前端接缝问题）；
  * `flex>0` 但版面仍堆叠            -> 断点在 `layout_flex.c` 内部（上游算法）。
所以本脚本**不把 flex 数值写成 PASS 判据**：这一轮是取证，数值只作为**报告输出**。
退出码 0 只代表"拿到了数据"（render 行），不代表"flex 布局正确"。

判据（取证式，不按预期）
------------------------
  E1 拿到了 render 行（`[BROWSER] render boxes=… flex=… inline_flex=…`，
     或降级形态 `[BROWSER] render boxes=0 type=<n>`）  —— 本脚本唯一的必需条件
  E2 串口里没有 `[PANIC]` / `cpu exception`（有的话数据不可信）
  E3 **只报告、不断言**：最后一次 render 行的 boxes= / flex= / inline_flex=、
     是否拿到页面（`[VIMTU] fin body=`）、`[BROWSER] home=file url=` 是否等于注入的 URL

三种入口（都走 `/etc/browser.home`，零键盘打 URL）
--------------------------------------------------
  --url URL               真公网页面（默认 https://www.bing.com/）
  --fixture inline|style|link
                          本地 flex 夹具（宿主自建 HTTP，走 slirp 10.0.2.2）：
                            inline = <div style="display:flex">（内联属性）
                            style  = <style>.row{display:flex}</style>（样式表块）
                            link   = <link rel=stylesheet href=/flex.css>（**外部样式表**，
                                     这一路能区分"样式表根本没被 fetch"）
  --suite                 依次跑公网 bing / example.com / 本地夹具，并按取证结果
                          决定要不要继续升级到 style/link 变体（见 docs/flex_evidence_v01221.md）

用法
----
  py -3 tests/browserflex64_test.py                      # 默认 https://www.bing.com/
  py -3 tests/browserflex64_test.py --url https://example.com/
  py -3 tests/browserflex64_test.py --fixture inline
  py -3 tests/browserflex64_test.py --suite --keep
  可选：--timeout 180（拿到 render 行的等待秒数）、--qemu <path>、--port 8791（本地夹具端口）

退出码：0 = 取证成功（拿到 render 行且无 PANIC）；1 = 没拿到数据；2 = 环境问题（找不到 QEMU / 磁盘 / 注入失败）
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

import qemuhelp as qh             # noqa: E402  公共登录手势 / Monitor / wait_mark
import proc64_test as p64         # noqa: E402  find_qemu / q()
import inject_home as IH          # noqa: E402  写 /etc/browser.home（带独立读回校验）

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
DEFAULT_URL = "https://www.bing.com/"

# 取证只看这两条：数据拿到了 + 没有崩溃
FORBIDDEN = ["[PANIC]", "cpu exception", "TRIPLE FAULT"]

RE_RENDER = re.compile(r"\[BROWSER\] render boxes=(\d+) flex=(\d+) inline_flex=(\d+)")
RE_RENDER_ANY = re.compile(r"\[BROWSER\] render boxes=\d+[^\r\n]*")
RE_FIN = re.compile(r"\[VIMTU\] fin body=(\d+) content_len=(\d+)")


# ---------------------------------------------------------------------------
# 本地 flex 夹具（宿主自建页面；客人通过 slirp 的 10.0.2.2 访问，不依赖公网）
# ---------------------------------------------------------------------------
FLEX_PAGES = {
    # 1) 内联 style 属性：验"元素级 CSS 有没有进 cascade"
    "inline": """<!doctype html>
<html><head><title>flex inline fixture</title></head>
<body>
<h1>flex inline</h1>
<div style="display:flex">
  <div>A</div>
  <div>B</div>
</div>
</body></html>
""",
    # 2) 样式表块 <style>：验"sheet 里的声明有没有进 cascade"
    "style": """<!doctype html>
<html><head><title>flex style fixture</title>
<style>
.row { display: flex; }
</style>
</head>
<body>
<h1>flex style</h1>
<div class="row">
  <div>A</div>
  <div>B</div>
</div>
</body></html>
""",
    # 3) 外部样式表：验"[BROWSER] 侧到底有没有拿到样式表"
    "link": """<!doctype html>
<html><head><title>flex link fixture</title>
<link rel="stylesheet" href="/flex.css">
</head>
<body>
<h1>flex link</h1>
<div class="row">
  <div>A</div>
  <div>B</div>
</div>
</body></html>
""",
    # 4) 带作者尺寸的色块（v0.12.22 新增，补回 v0.12.21 取证里已经不存在的那一支）：
    #    判据：**两个色块都必须画成 120x60**，y 相同，x 相差 120（横排一行）。
    #    这一支是唯一能区分"作者 width/height 被采用"与"被压成 min-content"的夹具：
    #    inline/style/link 三支的子项是 <div>A</div>（没有 width），
    #    它们的 min-content == max-content == 9px，压成 9x20 与正确排版无法区分。
    "inline-box": """<!doctype html>
<html><head><title>flex box fixture</title></head>
<body>
<div style="display:flex">
  <div style="width:120px;height:60px;background-color:#ff0000">A</div>
  <div style="width:120px;height:60px;background-color:#00ff00">B</div>
</div>
</body></html>
""",
    # 5) 同上但容器很窄（200px）：区分"显式 basis 不该被 available 截断"与
    #    "flex-shrink 正常收缩"。判据：两个 120 宽的子项在 200px 容器里
    #    各收缩到 100（120+120 -> 200），高度仍是 60，y 相同。
    "inline-box-narrow": """<!doctype html>
<html><head><title>flex narrow fixture</title></head>
<body>
<div style="display:flex;width:200px">
  <div style="width:120px;height:60px;background-color:#ff0000">A</div>
  <div style="width:120px;height:60px;background-color:#00ff00">B</div>
</div>
</body></html>
""",
    # 6) ★ v0.12.22 隔离实验（一次启动同时测三种路径，用来定位"作者 120 变成 9"的环节）：
    #    A 红：flex 里用**显式 flex-basis**（flex:0 0 120px）→ 走 basis==SET 那条路
    #    B 绿：flex 里只有 width:120px（basis==AUTO）→ 走下 b->width 那条路（= inline-box 的同款）
    #    C 蓝：**不在 flex 里**的普通块 width:120px → 只验 layout_find_dimensions 有没有落 120
    #    看 [PLOT] rect：谁画成 120 谁那条路是通的。
    "probe": """<!doctype html>
<html><head><title>flex probe fixture</title></head>
<body>
<div style="display:flex">
  <div style="flex:0 0 120px;height:60px;background-color:#ff0000">A</div>
</div>
<div style="display:flex">
  <div style="width:120px;height:60px;background-color:#00ff00">B</div>
</div>
<div style="width:120px;height:60px;background-color:#0000ff">C</div>
</body></html>
""",
}
FLEX_CSS = ".row { display: flex; }\n"


class Fixture(object):
    """最小 HTTP 夹具：GET / 与 /flex.css。记录命中路径（宿主侧独立证据）。"""

    def __init__(self, variant, port):
        self.variant = variant
        self.port = port
        self.hits = []
        self.srv = None
        page = FLEX_PAGES[variant].encode("utf-8")
        hits = self.hits

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def log_message(self, *a):
                pass

            def do_GET(self):                           # noqa: N802
                path = self.path.split("?")[0]
                hits.append(path)
                if path in ("/", "/index.html", "/flex.html"):
                    body, ctype = page, "text/html; charset=utf-8"
                elif path == "/flex.css":
                    body, ctype = FLEX_CSS.encode("utf-8"), "text/css; charset=utf-8"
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

    @property
    def url(self):
        return "http://10.0.2.2:%d/" % self.port


# ---------------------------------------------------------------------------
# QEMU（-display none + 串口落文件 + telnet monitor + e1000 走 slirp user）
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


def slog(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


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
    """开始菜单快捷键 Win -> b -> Enter（与 tests/browsernet64_test.py 同一条路）。"""
    for _ in range(tries):
        mon.key("meta_l", wait=1.2)
        time.sleep(0.4)
        mon.key("b", wait=1.0)
        mon.key("ret", wait=2.0)
        if re.search(r"\[APPREG64\] launch exec=/bin/browser", log()):
            return True
        time.sleep(1.0)
    return re.search(r"\[APPREG64\] launch exec=/bin/browser", log()) is not None


def wait_render(log, timeout):
    """等第一条 render 行（含降级形态）；返回 (ok, 秒数)。"""
    t0 = time.time()
    while time.time() - t0 < timeout:
        if RE_RENDER_ANY.search(log()):
            return True, time.time() - t0
        time.sleep(0.5)
    return False, time.time() - t0


# ---------------------------------------------------------------------------
# 一个取证用例
# ---------------------------------------------------------------------------
def run_case(qemu, name, home_url, args, fixture=None):
    """跑一次开机取证；返回 dict（结果 + 证据）。"""
    res = {
        "name": name,
        "url": home_url,
        "serial": None,
        "serial_copy": None,
        "rc": 1,
        "reason": "",
        "render_all": [],
        "last": None,                    # (boxes, flex, inline_flex)
        "last_raw": "",
        "home_line": "",
        "home_ok": False,
        "fin": 0,
        "net": [],
        "forbidden": [],
        "fixture_hits": [],
        "waited": 0.0,
    }
    tmp = tempfile.mkdtemp(prefix="vimtu64_flex_%s_" % (re.sub(r"\W+", "_", name)))
    disk = os.path.join(tmp, "disk.img")
    proc = None
    try:
        if not os.path.exists(SYSDISK):
            res["reason"] = "缺少 %s（先构建）" % SYSDISK
            res["rc"] = 2
            return res
        shutil.copyfile(SYSDISK, disk)

        # ★ 零键盘入口：首页写进卷内 /etc/browser.home（带独立读回校验）
        with io.open(disk, "rb") as f:
            img = f.read()
        out, note = IH.inject(img, home_url)
        got = IH.readback(out, home_url)
        want = (home_url.strip() + "\n").encode("utf-8")
        if got != want:
            res["reason"] = "inject 读回不一致：%r != %r" % (got, want)
            res["rc"] = 2
            return res
        with io.open(disk, "wb") as f:
            f.write(out)
        print("  [inject] %s；独立读回 PASS" % note)

        serial = os.path.join(tmp, "serial.log")
        res["serial"] = serial
        port = qh.free_port()
        proc = subprocess.Popen(qemu_args(qemu, disk, serial, port, "Vimtu64-flex-" + name),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not monitor_ok(port):
            res["reason"] = "QEMU monitor 没起来（port=%d）" % port
            res["rc"] = 2
            return res
        mon = qh.Monitor(port)

        def log():
            return slog(serial)

        if not qh.login_desktop(mon, log, proc, timeout=180):
            res["reason"] = "没等到锁屏 [LOCK64] bg blur ready"
            res["rc"] = 2
            return res
        if not qh.wait_mark(log, qh.DESKTOP_READY, 240, proc):
            res["reason"] = "没等到桌面 [GUI64] ready"
            res["rc"] = 2
            return res
        print("  [boot] 桌面已就绪，启动 /bin/browser …")

        launch_browser(mon, log)
        # 首页来自配置文件（零键盘入口成立）
        t0 = time.time()
        while time.time() - t0 < 120:
            m = re.search(r"\[BROWSER\] home=file url=(\S+)", log())
            if m:
                res["home_line"] = m.group(0)
                res["home_ok"] = (m.group(1) == home_url.strip())
                break
            time.sleep(0.5)

        ok, waited = wait_render(log, args.timeout)
        res["waited"] = waited
        # 再宽限几秒，让"换内容之后的第二、三条 render 行"也进来
        time.sleep(3.0)
        text = log()

        res["render_all"] = RE_RENDER_ANY.findall(text)
        for line in res["render_all"]:
            m = RE_RENDER.search(line)
            if m:
                res["last"] = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
                res["last_raw"] = line.strip()
        if res["render_all"] and not res["last_raw"]:
            res["last_raw"] = res["render_all"][-1].strip()
        res["fin"] = max([int(m.group(1)) for m in RE_FIN.finditer(text)] or [0])
        res["net"] = re.findall(r"\[BROWSER\] net [^\r\n]*", text)
        res["forbidden"] = [w for w in FORBIDDEN if w in text]
        if fixture is not None:
            res["fixture_hits"] = list(fixture.hits)
        if not ok:
            res["reason"] = "%.0fs 内没有 render 行（页面可能没到）" % waited
            res["rc"] = 1
            return res
        if res["forbidden"]:
            res["reason"] = "串口出现崩溃标记：%s" % ", ".join(res["forbidden"])
            res["rc"] = 1
            return res
        res["rc"] = 0
        return res
    finally:
        if proc is not None and proc.poll() is None:
            try:
                proc.kill()
                proc.wait(timeout=10)
            except Exception:                           # noqa: BLE001
                pass
        # 串口日志/截图留一份到 scratch（默认），--keep 再保留整个临时目录（含磁盘副本）
        keep_dir = os.environ.get("PI_SCRATCH_DIR") or tempfile.gettempdir()
        tag = re.sub(r"\W+", "_", name)
        if res["serial"] and os.path.exists(res["serial"]):
            dst = os.path.join(keep_dir, "flex_%s.log" % tag)
            try:
                shutil.copyfile(res["serial"], dst)
                res["serial_copy"] = dst
            except OSError:
                res["serial_copy"] = res["serial"]
        if args.keep:
            res["tmp"] = tmp
        else:
            shutil.rmtree(tmp, ignore_errors=True)


def report_case(res):
    """把一次取证的全部证据打到 stdout（报告里直接抄这里）。"""
    print("\n================ 取证：%s ================" % res["name"])
    print("  URL                : %s" % res["url"])
    print("  串口日志           : %s" % (res["serial_copy"] or res["serial"] or "(无)"))
    print("  首页来自 home=file : %s  [%s]"
          % ("是" if res["home_ok"] else "否/未见",
             res["home_line"] or "无 [BROWSER] home=file 行"))
    print("  拿到页面(fin body) : %s（最大 body=%d B）"
          % ("是" if res["fin"] > 0 else "**否（[VIMTU] fin body 未出现 = 没收到正文）**",
             res["fin"]))
    print("  render 行数         : %d" % len(res["render_all"]))
    for ln in res["render_all"]:
        print("    | %s" % ln.strip())
    if res["last"] is not None:
        print("  最后一行           : %s" % res["last_raw"])
        print("  → boxes=%d  flex=%d  inline_flex=%d"
              % (res["last"][0], res["last"][1], res["last"][2]))
    else:
        print("  最后一行           : (没有 render 行)")
    if res["net"]:
        print("  [BROWSER] net 打点  :")
        for ln in res["net"][:12]:
            print("    | %s" % ln.strip())
    if res["fixture_hits"]:
        print("  宿主夹具命中        : %r" % (res["fixture_hits"],))
    print("  崩溃标记           : %s"
          % (", ".join(res["forbidden"]) if res["forbidden"] else "无"))
    if res["reason"]:
        print("  备注              : %s" % res["reason"])
    print("  退出码             : %d" % res["rc"])


# ---------------------------------------------------------------------------
def new_fixture(variant, port_want):
    """起一个本地夹具；端口被占就退让到系统分配的端口。"""
    port = port_want if port_want else qh.free_port()
    try:
        return Fixture(variant, port).start()
    except OSError:
        return Fixture(variant, qh.free_port()).start()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=DEFAULT_URL, help="公网/真 URL（默认 %s）" % DEFAULT_URL)
    ap.add_argument("--fixture", default=None, choices=sorted(FLEX_PAGES),
                    help="跑本地 flex 夹具（%s；inline-box / inline-box-narrow 是 "
                         "v0.12.22 新增的\"带作者尺寸\"几何夹具）而不是公网 URL"
                         % "/".join(sorted(FLEX_PAGES)))
    ap.add_argument("--suite", action="store_true",
                    help="依次取证：bing / example.com / 本地夹具（并按结果升级 style/link 变体）")
    ap.add_argument("--port", type=int, default=8791, help="本地夹具 HTTP 端口（默认 8791）")
    ap.add_argument("--timeout", type=int, default=180, help="等 render 行的秒数（默认 180）")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志）")
    args = ap.parse_args()

    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（环境问题）\n")
        return 2
    if not os.path.exists(SYSDISK):
        sys.stderr.write("缺少系统盘 %s（环境问题：先构建）\n" % SYSDISK)
        return 2

    if not args.suite:
        if args.fixture:
            fx = new_fixture(args.fixture, args.port)
            print("[fixture:%s] %s（宿主自建，走 slirp 10.0.2.2）" % (args.fixture, fx.url))
            print("[fixture:html]\n%s" % FLEX_PAGES[args.fixture])
            try:
                res = run_case(qemu, "local_" + args.fixture, fx.url, args, fx)
            finally:
                fx.stop()
            report_case(res)
            print("\n[RESULT] %s"
                  % ("OK（取证成功）" if res["rc"] == 0
                     else ("ENV（环境问题）" if res["rc"] == 2 else "NO-DATA（没拿到数据）")))
            return res["rc"]
        res = run_case(qemu, "url", args.url, args)
        report_case(res)
        print("\n[RESULT] %s"
              % ("OK（取证成功）" if res["rc"] == 0
                 else ("ENV（环境问题）" if res["rc"] == 2 else "NO-DATA（没拿到数据）")))
        return res["rc"]

    # ---------------- suite：三处证据 + 按结果升级本地变体 ----------------
    cases = []

    for name, url in (("bing", "https://www.bing.com/"), ("example", "https://example.com/")):
        res = run_case(qemu, name, url, args)
        cases.append(res)
        report_case(res)
        if res["rc"] == 2:
            print("[suite] 环境问题（rc=2），跳过后续公网用例")
            break

    fx = new_fixture("inline", args.port)
    try:
        res = run_case(qemu, "local_inline", fx.url, args, fx)
    finally:
        fx.stop()
    cases.append(res)
    report_case(res)

    # ★ 取证式升级：本地 flex 夹具 flex=0 才继续试 style / link（数据决定下一步）
    if res["rc"] == 0 and res["last"] is not None and res["last"][1] == 0:
        for variant in ("style", "link"):
            fx2 = new_fixture(variant, args.port)
            try:
                r2 = run_case(qemu, "local_" + variant, fx2.url, args, fx2)
            finally:
                fx2.stop()
            cases.append(r2)
            report_case(r2)
            if r2["last"] is not None and r2["last"][1] > 0:
                break

    print("\n================ 汇总（取证表）================")
    print("| 用例 | 拿到页面 | render boxes= | flex= | inline_flex= | 原始串口行 |")
    print("|---|---|---|---|---|---|")
    for r in cases:
        if r["last"] is not None:
            bs, fs, is_ = (str(v) for v in r["last"])
        else:
            bs = fs = is_ = "-"
        print("| %s | %s | %s | %s | %s | `%s` |"
              % (r["name"], "是" if r["fin"] > 0 else "否", bs, fs, is_,
                 r["last_raw"] or "（无）"))
    got = [r for r in cases if r["rc"] == 0]
    print("\n拿到 render 行的用例：%d/%d（%s）"
          % (len(got), len(cases), ", ".join(r["name"] for r in got) or "无"))
    local = [r for r in cases if r["name"].startswith("local_") and r["rc"] == 0]
    ok = len(got) >= 2 and len(local) >= 1
    print("[RESULT] %s（判据：>=2 处拿到 render 行，且本地 flex 夹具那一路成功）"
          % ("OK" if ok else "NO-DATA"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
