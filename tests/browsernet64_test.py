#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/browsernet64_test.py —— v0.12.17：浏览器"能上网看图"的**零键盘**验收

为什么不用地址栏输入（v0.12.17 决定）
------------------------------------
验收发现 QEMU `sendkey` 在 1 fps 的 GUI 下**不可靠**：同一条 21 字符的 URL 在实机上出现过
0/21、7/21、14/21、21/21 四种结果。拿键盘当验收入口，时间全烧在夹具上。
所以浏览器改成"无参数启动时读 `/etc/browser.home`"，夹具只要**往系统卷里写一个文件**：
  `tools/inject_home.py` 走 VimtuFS2 的 inode/块链，写入后自带独立读回校验。

夹具内容（宿主自己发，不依赖公网）
----------------------------------
`http://10.0.2.2:<port>/` = 3 张 200×120 纯色 PNG 并排 + 一段正文，走 slirp，纯 HTTP（免 TLS 干扰）。

判据
----
  R1 浏览器起来了
  R1b 首页来自**配置文件**（`[BROWSER] home=file url=…`）
  R2 页面正文收齐（取所有 `[VIMTU] fin` 的最大 body，避开 favicon 404）
  R3 三张图片各自收齐（按 PNG 实际长度匹配 `fin body=<len> content_len=<len>`）
  R4 **`[PLOT] bitmap` 被调用过**（图片真的进了绘制链）
  R5 截图里出现三种纯色（真的解码 + 画到窗口上，不是纯黑块）
  R6 没有 `[SOCK64] pollstall`

用法：py -3 tests/browsernet64_test.py [--port 8765] [--url URL]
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
sys.path.insert(0, os.path.join(ROOT, "tools"))

for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except Exception:                                   # noqa: BLE001
        pass

import dragdrop64_test as dd      # noqa: E402
import proc64_test as p64         # noqa: E402
import inject_home as IH          # noqa: E402

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


# ---------------------------------------------------------------------------
# 纯手写 PNG（只依赖 zlib）
# ---------------------------------------------------------------------------
def make_png(w, h, rgb):
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))
    raw = b""
    for _y in range(h):
        raw += b"\x00" + bytes(rgb) * w
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


COLORS = {
    "img_red.png": (220, 30, 30),
    "img_green.png": (30, 200, 60),
    "img_blue.png": (40, 70, 220),
}


def build_page():
    """3 张 200x120 纯色 PNG（同一行、首屏可见）+ 一段正文。"""
    imgs = {name: make_png(200, 120, c) for name, c in COLORS.items()}
    filler = ("<p>" + "VimtuOS-net-fixture " * 8 + "</p>\n") * 40
    html = ["<!doctype html><html><head><title>net fixture</title></head><body>",
            "<h1>fixture</h1>",
            "<p>" + "".join('<img src="/%s" width="200" height="120">' % n for n in imgs) + "</p>"]
    html.append(filler)
    html.append("</body></html>")
    return "\n".join(html).encode("utf-8"), imgs


class Handler(http.server.BaseHTTPRequestHandler):
    imgs = {}
    page = b""

    def log_message(self, *a):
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
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def shot(mon, path, wait=2.5):
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % path.replace("\\", "/"), wait=wait)
    for _ in range(30):
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            return True
        time.sleep(0.2)
    return False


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
    ap.add_argument("--url", default=None, help="不给就用本地夹具；给 www.bing.com 之类则走公网")
    args = ap.parse_args()

    srv = None
    if args.url is None:
        srv = serve(args.port)
        url = "http://10.0.2.2:%d/" % args.port
        print("[fixture] %s（3 张 PNG + 正文，宿主自建）" % url)
    else:
        url = args.url if "://" in args.url else "https://" + args.url
        print("[fixture] 公网目标 %s" % url)

    qemu = p64.find_qemu(None)
    tmp = tempfile.mkdtemp(prefix="vimtu64_home_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(SYSDISK, disk)

    # ★ 零键盘的关键一步：把首页写进系统卷
    with io.open(disk, "rb") as f:
        img = f.read()
    out, note = IH.inject(img, url)
    got = IH.readback(out, url)
    if got != (url.strip() + "\n").encode("utf-8"):
        print("FAIL 注入读回不一致：%r" % (got,))
        return 2
    with io.open(disk, "wb") as f:
        f.write(out)
    print("[inject] %s；独立读回 PASS" % note)

    serial = os.path.join(tmp, "serial.log")
    vm = dd.Vm(qemu, disk, serial, "Vimtu64-home")
    mon = dd.Mon(vm.port)
    try:
        if not dd.login(vm, mon):
            print("login failed")
            return 2

        # 只剩"开会话 + 启动浏览器"这几个键（登录 2 次回车 + Win/b/Enter）
        for _ in range(3):
            mon.key("meta_l", wait=1.2)
            time.sleep(0.4)
            mon.key("b", wait=1.0)
            mon.key("ret", wait=2.0)
            if re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()):
                break
        check("R1 浏览器已启动", re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()) is not None)

        home = wait_re(vm, r"\[BROWSER\] home=file url=(\S+)", 120)
        check("R1b 首页来自 /etc/browser.home（零键盘入口）",
              home is not None and home.group(1) == url.strip(),
              home.group(0) if home else "(没有 home=file 行)")

        page_len = 0
        t_page = time.time()
        while time.time() - t_page < 150:
            for m in re.finditer(r"\[VIMTU\] fin body=(\d+) content_len=(\d+) host=", vm.log()):
                page_len = max(page_len, int(m.group(1)))
            if page_len > 4000:
                break
            time.sleep(1.0)
        check("R2 页面正文收齐（取所有 fin 最大值）", page_len > 4000, "body=%d" % page_len)

        got_imgs = set()
        t_img = time.time()
        while time.time() - t_img < 120:
            log = vm.log()
            for name in COLORS:
                plen = len(Handler.imgs.get(name, b""))
                if plen and re.search(r"\[VIMTU\] fin body=%d content_len=%d host=" % (plen, plen), log):
                    got_imgs.add(name)
            if len(got_imgs) == len(COLORS):
                break
            time.sleep(1.0)
        check("R3 三张图片都收齐（每张 > 1 MSS）", len(got_imgs) == len(COLORS),
              "收齐 %d/%d：%r" % (len(got_imgs), len(COLORS), sorted(got_imgs)))

        time.sleep(8)
        log = vm.log()
        nbmp = len(re.findall(r"\[PLOT\] bitmap ", log))
        check("R4 [PLOT] bitmap 被调用过（图片进了绘制链）", nbmp > 0, "调用 %d 次" % nbmp)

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
            check("R5b 截图里出现三种纯色（真的画出来了）",
                  all(v > 200 for v in hits.values()), repr(hits))
            os.makedirs(os.path.join(ROOT, "docs", "images"), exist_ok=True)
            tag = re.sub(r"[^a-z0-9]+", "_", url.lower()).strip("_")[:28]
            dst = os.path.join(ROOT, "docs", "images", "v01217_%s.png" % tag)
            im.save(dst)
            print("[shot] %s" % dst)

        stalls = re.findall(r"\[SOCK64\] pollstall .*", vm.log())
        check("R6 没有连接卡住（无 pollstall）", len(stalls) == 0,
              "; ".join(stalls[:2]) if stalls else "clean")

        keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", tmp), "s1217_home.log")
        with io.open(keep, "w", encoding="utf-8", newline="") as f:
            f.write(vm.log())
        print("[log] %s" % keep)

        npass = sum(1 for _, ok, _ in RESULTS if ok)
        print("\nbrowsernet64_test: %d/%d PASS" % (npass, len(RESULTS)))
        return 0 if npass == len(RESULTS) else 1
    finally:
        vm.close()
        if srv is not None:
            srv.shutdown()


if __name__ == "__main__":
    sys.exit(main())
