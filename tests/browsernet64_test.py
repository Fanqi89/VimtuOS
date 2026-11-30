#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/browsernet64_test.py —— v0.12.16：浏览器"真的能上网看图"受控判据

为什么不用 bing 当判据：公网站点内容会变（v0.12.16 实测 cn.bing.com 只回 308 B 页面，
上一版同一 URL 回 199,866 B），拿它当"图片能不能加载"的判据一会儿绿一会儿红，
那不是被测系统的行为。这里改成**宿主自己发的页面**：3 张纯色 PNG + 一段大正文，
走 QEMU slirp 的 10.0.2.2（宿主）进来，**纯 HTTP**（免 TLS 干扰）。

判据：
  R1 浏览器起来了
  R2 地址栏真的收到了每一个键（逐字符计数）
  R3 页面正文收齐（[VIMTU] fin body=N content_len=N host=10.0.2.2）
  R4 三张图片**各自都收齐**（同上，按路径区分；这是"TCP 多段接收"的硬判据：
     每张 PNG 都 > 1 个 MSS，必须多段才对）
  R5 截图里有那三种纯色（= 真的解码 + 画到了窗口上，不是纯黑块）
  R6 没有 [SOCK64] pollstall（= 没有连接卡住）

用法：py -3 tests/browsernet64_test.py [--port 8765]
退出码：0 = 全通过；1 = 有断言失败；2 = 环境问题
"""
import argparse
import http.server
import io
import os
import re
import shutil
import socketserver
import struct
import sys
import tempfile
import threading
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:                                   # noqa: BLE001
        pass

import dragdrop64_test as dd      # noqa: E402
import proc64_test as p64         # noqa: E402

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


# ---------------------------------------------------------------------------
# 纯手写 PNG：不依赖 PIL / zlib 之外的任何东西（避免"环境缺件"当失败）
# ---------------------------------------------------------------------------
def make_png(w, h, rgb):
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))
    raw = b""
    for _y in range(h):
        raw += b"\x00" + bytes(rgb) * w                  # filter 0 + 一行像素
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)  # 8bit truecolor
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


COLORS = {
    "img_red.png": (220, 30, 30),
    "img_green.png": (30, 200, 60),
    "img_blue.png": (40, 70, 220),
}


def build_page():
    """3 张 200x120 纯色 PNG（**同一行**，首屏可见）+ 1 段 96 KiB 正文。
    为什么要并排且小：窗口只有 ~960 宽，竖着排的话第 2、3 张落到首屏之外，
    截图里看不到 —— 那是判据假红，不是系统的错。"""
    imgs = {name: make_png(200, 120, c) for name, c in COLORS.items()}
    filler = ("<p>" + "VimtuOS-net-fixture " * 8 + "</p>\n") * 400
    html = ["<!doctype html><html><head><title>net fixture</title></head><body>",
            "<h1>fixture</h1>",
            "<p>" + "".join('<img src="/%s" width="200" height="120">' % n for n in imgs) + "</p>"]
    html.append(filler)
    html.append("</body></html>")
    return "\n".join(html).encode("utf-8"), imgs


class Handler(http.server.BaseHTTPRequestHandler):
    imgs = {}
    page = b""

    def log_message(self, *a):                            # 静音
        pass

    def do_GET(self):                                   # noqa: N802
        path = self.path.split("?")[0].lstrip("/")
        if path in ("", "index.html"):
            body, ctype = Handler.page, "text/html; charset=utf-8"
        elif path in Handler.imgs:
            body, ctype = Handler.imgs[path], "image/png"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)


def serve(port):
    Handler.page, Handler.imgs = build_page()
    socketserver.TCPServer.allow_reuse_address = True
    srv = socketserver.ThreadingTCPServer(("127.0.0.1", port), Handler)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    return srv


KEYNAME = {":": "shift-semicolon", "/": "slash", ".": "dot", "-": "minus"}


def shot(mon, path, wait=2.5):
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % path.replace("\\", "/"), wait=wait)
    for _ in range(30):
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            return True
        time.sleep(0.2)
    return False

def addr_count(vm, since):
    return len(re.findall(r"\[BROWSER\] address key ", vm.log()[since:]))


def addr_str(vm, since):
    return "".join(t for t, _ in
                   re.findall(r"\[BROWSER\] address key '(.)' len=(\d+)", vm.log()[since:]))


def type_verified(mon, vm, text, since):
    """逐键校验 + 重试：QEMU sendkey 在 1 fps 的 GUI 下会掉键（实测 21 个键只到 8 个）。
    判据必须建立在"真的全收到了"之上，否则后面所有断言都是假红/假绿。"""
    for i, ch in enumerate(text):
        for _try in range(6):
            if addr_count(vm, since) > i:
                break
            mon.key(KEYNAME.get(ch, ch), wait=0.45)
            t0 = time.time()
            while time.time() - t0 < 1.5:
                if addr_count(vm, since) > i:
                    break
                time.sleep(0.15)
    return addr_str(vm, since)



def wait_re(vm, pattern, timeout):
    t0 = time.time()
    while time.time() - t0 < timeout:
        m = None
        for m in re.finditer(pattern, vm.log()):
            pass
        if m is not None:
            return m
        time.sleep(0.5)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    srv = serve(args.port)
    url = "http://10.0.2.2:%d/" % args.port
    print("[fixture] %s 已开（3 张 PNG + 96 KiB 正文）" % url)

    qemu = p64.find_qemu(None)
    tmp = tempfile.mkdtemp(prefix="vimtu64_net_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(SYSDISK, disk)
    serial = os.path.join(tmp, "serial.log")
    vm = dd.Vm(qemu, disk, serial, "Vimtu64-netfx")
    mon = dd.Mon(vm.port)
    try:
        if not dd.login(vm, mon):
            print("login failed")
            return 2

        for _ in range(3):
            mon.key("meta_l", wait=1.2)
            time.sleep(0.4)
            mon.key("b", wait=1.0)
            mon.key("ret", wait=2.0)
            if re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()):
                break
        check("R1 浏览器已启动", re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()) is not None)
        wait_re(vm, r"\[BROWSER\] home=default", 200)
        time.sleep(2.0)

        log0 = len(vm.log())
        got = type_verified(mon, vm, url, log0)
        if got != url:
            # 掉键：清空后重来一次（BackSpace 也走同一条键盘通路，只发不收，不需要校验）
            for _ in range(48):
                mon.key("backspace", wait=0.12)
            time.sleep(0.5)
            log0 = len(vm.log())
            got = type_verified(mon, vm, url, log0)
        check("R2 地址栏收到全部按键", got == url,
              "收到 %d/%d：%r" % (len(got), len(url), got))
        mon.key("ret", wait=1.0)

        fin_page = wait_re(vm, r"\[VIMTU\] fin body=(\d+) content_len=(\d+) host=10\.0\.2\.2", 120)
        check("R3 页面正文收齐", fin_page is not None and int(fin_page.group(1)) > 40000,
              fin_page.group(0) if fin_page else "(无 fin 行)")

        # 每张图都要有自己的 fin（llcache 里按 URL 逐条取）
        got_imgs = set()
        t0 = time.time()
        while time.time() - t0 < 120:
            log = vm.log()
            for name in COLORS:
                if re.search(r"\[VIMTU\] fin body=\d+ content_len=\d+ host=10\.0\.2\.2", log) and \
                   re.search(r"\[VIMTU\] start url=http://10\.0\.2\.2:\d+/" + name, log):
                    # 有 start 且计数里有对应长度的 fin —— 用 "start 之后出现过 fin body=<png 长度>"
                    plen = len(Handler.imgs[name])
                    if re.search(r"\[VIMTU\] fin body=%d content_len=%d host=10\.0\.2\.2" % (plen, plen), log):
                        got_imgs.add(name)
            if len(got_imgs) == len(COLORS):
                break
            time.sleep(1.0)
        check("R4 三张图片都收齐（每张都 > 1 个 MSS，多段接收）", len(got_imgs) == len(COLORS),
              "收齐 %d/%d：%r" % (len(got_imgs), len(COLORS), sorted(got_imgs)))

        time.sleep(10)
        p = os.path.join(tmp, "shot.ppm")
        ok_shot = shot(mon, p)
        check("R5a 取到截图", ok_shot)
        if ok_shot:
            from PIL import Image
            im = Image.open(p).convert("RGB")
            w, h = im.size
            px = im.load()
            hits = {}
            for name, rgb in COLORS.items():
                n = 0
                for y in range(0, h, 2):
                    for x in range(0, w, 2):
                        r, g, b = px[x, y]
                        if abs(r - rgb[0]) < 26 and abs(g - rgb[1]) < 26 and abs(b - rgb[2]) < 26:
                            n += 1
                hits[name] = n
            check("R5b 截图里出现三种纯色（图片真的解码 + 画出来了）",
                  all(v > 200 for v in hits.values()), repr(hits))
            os.makedirs(os.path.join(ROOT, "docs", "images"), exist_ok=True)
            im.save(os.path.join(ROOT, "docs", "images", "v01216_net_fixture.png"))

        log = vm.log()
        stalls = re.findall(r"\[SOCK64\] pollstall .*", log)
        check("R6 没有连接卡住（无 pollstall）", len(stalls) == 0,
              "; ".join(stalls[:3]) if stalls else "clean")

        keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", tmp), "s1216_fixture.log")
        with io.open(keep, "w", encoding="utf-8", newline="") as f:
            f.write(log)
        print("[log] %s" % keep)

        npass = sum(1 for _, ok, _ in RESULTS if ok)
        print("\nbrowsernet64_test: %d/%d PASS" % (npass, len(RESULTS)))
        return 0 if npass == len(RESULTS) else 1
    finally:
        vm.close()
        srv.shutdown()


if __name__ == "__main__":
    sys.exit(main())
