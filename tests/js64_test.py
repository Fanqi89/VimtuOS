#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/js64_test.py —— M0「引擎活着」的**零键盘**验收（v0.14.2）

口径（写死，防止把"编进去了"当成"跑起来了"）
--------------------------------------------
M0 只要求一件事：**页面里的 <script> 真的被执行**，并且执行结果真的走到了像素上。
所以每一条判据都必须同时满足「串口有机制字段」+「屏幕有像素差」，且必须配**反向对照**。

夹具（宿主自己发，纯 HTTP + slirp，不依赖公网）
--------------------------------------------
  /        doms ：<script> 里 `if (1+2===3) { …追加 14 行 <p>… }`
                   → 追加走 document.getElementById + createElement + appendChild + createTextNode
                   → 把「Duktape 算术 1+2==3」「libdom 绑定」「DOM 突变后重排」三件事绑在同一条像素证据上
  /ctrl    nojs ：**逐字相同但整段 <script> 删掉** —— 反向对照。它的墨迹必须明显少
  /hang    hang ：<script>while(true){}</script> + 之后一段正文 → 要求"脚本死循环不冻整机"
  /throw   throw：<script>throw new Error('boom')</script> + 之后一段正文 → 要求"异常只留在本页"

判据
----
  J0  [串口] `[BROWSER] js option enable_javascript=1`（运行期选项真的开了；
            上游 desktop/options.h 默认 false，dukky.c 里那句 set true 是被注释掉的）
  J1  [串口] 页面正文收齐（fin body == 夹具字节数），说明确实渲染了
  J2  [像素] doms 页墨迹 > 门限（真的多出十几行文字）
  J3  [像素·反向对照] doms 墨迹 - ctrl 墨迹 > 门限（**没有这条，J2 可能只是页面底色差**）
  J4  [串口+像素] hang 页：脚本死循环后，机器仍在出日志且仍能截图取证 → 不冻整机
  J5  [串口+像素] throw 页：脚本抛异常后，正文照样渲染 → 异常没有炸掉浏览器

已消解（本批 M0 收口，判据见 J1b / J4d）：
  * `document.title='x'` 让标题真的到窗口装饰 —— 不再靠 OCR：夹具在脚本里把 title 改成
    唯一串 `vimtu-title-probe-64`，断言串口里出现 `[WL64] decor … title="vimtu-title-probe-64"`
    （内核 wl64.cpp:1585-1595 只在标题变化时打这一行）。
  * 10 s JS 执行超时真触发 —— /hang 是 while(true)，断言 `[JS] timeout ms=10000`
    （dukky.c:891/911-918，阈值 10000 ms）。

仍登记为 UNVERIFIED（本脚本不假装拿到）：
  * 10 个 Tab 各跑 1 MiB 数组不 OOM（前端没有"开第 N 个 Tab"的无键盘入口；
    `tests/browsertab64_test.py` 只开到 2 个 Tab）
    → 消解动作：`/etc/browser.home` 支持多行 = 多 Tab，前端逐行开窗口。

用法：py -3 tests/js64_test.py [--port 8771] [--only J2,J3]
退出码：0 = 全绿；1 = 有红线；2 = 环境问题（sysdisk / qemu 缺）
"""
import argparse
import http.server
import io
import os
import re
import shutil
import socketserver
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

import dragdrop64_test as dd        # noqa: E402
import proc64_test as p64           # noqa: E402
import inject_home as IH            # noqa: E402

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
RESULTS = []

# 追加行数：14 行 × 约 19 px ≈ 270 px，在 960x540 的内容区里**不用滚动就能看见**
NLINES = 14
# 每行 60 字符：整屏墨迹差要明显大过"窗口装饰/工具栏"这类固定噪声（实测 ctrl 侧 ~950）
LINE = "JS-M0-LINE-0123456789-ABCDEFGHIJ-KLMNOPQRST-UVWXYZ-0123456789"

# 墨迹门限（由 --build-only 的合成图标定，见 build_only() 里 B6/B7 的实取数）
INK_MIN = 1500          # 页面里真有文字时的整屏暗像素下限
INK_RATIO = 1.30        # doms / ctrl 的下限比
INK_DELTA = 1500        # 绝对差下限


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    if not ok:
        print("  UNVERIFIED %s（判据红了，本条不算通过）" % name)
    return bool(ok)


# ---------------------------------------------------------------------------
# 夹具页面
# ---------------------------------------------------------------------------
SCRIPT_DOMS = """<script type="text/javascript">
/* 三件事绑在一条像素证据上：
   ① Duktape 算术：1+2 必须等于 3，否则一行都不追加
   ② libdom 绑定：getElementById / createElement / appendChild / createTextNode
   ③ DOM 突变后的重排：追加完必须真的排到屏幕上（不然"脚本跑完页面不动"） */
var ok = (1 + 2 === 3) && (0.1 + 0.2 > 0.3);
if (ok) {
  var host = document.getElementById("big");
  for (var i = 0; i < %d; i++) {
    var p = document.createElement("p");
    p.appendChild(document.createTextNode("%s " + i));
    host.appendChild(p);
  }
}
/* ④ M0-1：document.title 必须真的传到窗口装饰（内核 wl64 在标题变化时打
 *   `[WL64] decor … title="…"`）。改成一个唯一串，串口里应当出现第二条 decor 行。 */
try { document.title = "vimtu-title-probe-64"; } catch (e) { }
</script>""" % (NLINES, LINE)

HEAD = ('<!doctype html><html><head><meta charset="utf-8">'
        '<title>js-m0-fixture</title></head><body>'
        '<h1 id="top">JS M0 fixture</h1>'
        '<p>static line before script</p>'
        '<div id="big"></div>')

TAIL = "</body></html>"

PAGES = {
    "/": (HEAD + SCRIPT_DOMS + "<p>static line after script</p>" + TAIL).encode("utf-8"),
    # 反向对照：逐字相同，只把 <script> 整段删掉
    "/ctrl": (HEAD + "<p>static line after script</p>" + TAIL).encode("utf-8"),
    "/hang": (HEAD + '<script type="text/javascript">while (true) { }</script>'
              "<p>after-hang line 0123456789</p>" + TAIL).encode("utf-8"),
    "/throw": (HEAD + '<script type="text/javascript">throw new Error("boom");</script>'
               "<p>after-throw line 0123456789</p>" + TAIL).encode("utf-8"),
}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):                                   # noqa: N802
        path = self.path.split("?")[0]
        body = PAGES.get(path if path != "" else "/")
        if body is None:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)


def serve(port):
    socketserver.TCPServer.allow_reuse_address = True
    srv = socketserver.ThreadingTCPServer(("127.0.0.1", port), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


# ---------------------------------------------------------------------------
# 一次开机 = 一个夹具页
# ---------------------------------------------------------------------------
def ink(path, thresh=120):
    """整屏"墨迹"计数：max(r,g,b) < thresh 的像素。返回 (计数, 宽, 高)。"""
    from PIL import Image
    im = Image.open(path).convert("RGB")
    w, h = im.size
    px = im.load()
    n = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = px[x, y]
            if r < thresh and g < thresh and b < thresh:
                n += 1
    return n, w, h


def run_page(url, tag, want_shot=True, settle=0, probe_growth=0):
    """起 QEMU -> 登录 -> 启动浏览器 -> 等正文 -> 截图。返回 dict。"""
    out = {"log": "", "ink": 0, "shot": None, "ok_boot": False}
    qemu = p64.find_qemu(None)
    tmp = tempfile.mkdtemp(prefix="vimtu64_js%s_" % tag)
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(SYSDISK, disk)

    with io.open(disk, "rb") as f:
        img = f.read()
    data, note = IH.inject(img, url)
    got = IH.readback(data, url)
    if got != (url.strip() + "\n").encode("utf-8"):
        print("  FAIL 注入读回不一致：%r" % (got,))
        return out
    with io.open(disk, "wb") as f:
        f.write(data)

    serial = os.path.join(tmp, "serial.log")
    vm = dd.Vm(qemu, disk, serial, "Vimtu64-js" + tag)
    mon = dd.Mon(vm.port)
    try:
        if not dd.login(vm, mon):
            print("  FAIL login（%s）" % tag)
            return out
        launched = False
        for _ in range(3):
            mon.key("meta_l", wait=1.2)
            time.sleep(0.4)
            mon.key("b", wait=1.0)
            mon.key("ret", wait=2.0)
            if re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()):
                launched = True
                break
        if not launched:
            print("  FAIL 浏览器没被拉起（%s）" % tag)
            return out
        out["ok_boot"] = True

        want_len = len(PAGES[url_path(url)])
        t0 = time.time()
        while time.time() - t0 < 180:
            if re.search(r"\[VIMTU\] fin body=%d content_len=%d host=" % (want_len, want_len), vm.log()):
                break
            time.sleep(1.0)
        if settle:
            time.sleep(settle)
        if want_shot:
            p = os.path.join(tmp, "shot.ppm")
            if shot(mon, p):
                out["ink"], w, h = ink(p)
                out["shot"] = p
                keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", tmp), "js64_%s.ppm" % tag)
                shutil.copyfile(p, keep)
                print("  [shot] %s ink=%d" % (keep, out["ink"]))
        if probe_growth:
            # ★ "内核没被脚本拖死"必须**在机器还活着的时候**测：等 N 秒再看串口是否还在涨。
            l0 = serial_len(serial)
            time.sleep(probe_growth)
            out["growth"] = serial_len(serial) - l0
            print("  [probe] 串口 %.0f s 增长 %d B" % (probe_growth, out["growth"]))
        out["log"] = vm.log()
        out["serial"] = serial
        keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", tmp), "js64_%s.log" % tag)
        with io.open(keep, "w", encoding="utf-8", newline="") as f:
            f.write(out["log"])
        print("  [log] %s" % keep)
        return out
    finally:
        vm.close()


def shot(mon, path, wait=2.5):
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % path.replace("\\", "/"), wait=wait)
    for _ in range(30):
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            return True
        time.sleep(0.2)
    return False


def serial_len(path):
    """重新读串口文件的当前字节数 —— 判"内核还在跑"用的就是这个。"""
    try:
        return os.path.getsize(path)
    except OSError:
        return 0


def url_path(u):
    tail = u.split("://", 1)[-1]
    i = tail.find("/")
    return tail[i:] if i >= 0 else "/"


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8771)
    ap.add_argument("--only", default="", help="只跑指定判据，逗号分隔（J2,J3）")
    ap.add_argument("--build-only", action="store_true", help="离线自检：只验夹具与判据算法，不跑 QEMU")
    args = ap.parse_args()

    if args.build_only:
        return build_only()

    if not os.path.isfile(SYSDISK):
        print("缺 %s（先 bash build64.sh）" % SYSDISK)
        return 2
    only = set(x.strip().upper() for x in args.only.split(",") if x.strip())

    def want(k):
        return (not only) or (k in only)

    srv = serve(args.port)
    base = "http://10.0.2.2:%d" % args.port
    print("[fixture] %s  pages=%s" % (base, sorted(PAGES)))

    try:
        res = {}
        # ---- doms 页（J0/J1/J2）----
        if want("J1") or want("J2") or want("J3") or want("J0"):
            print("\n[case] doms  %s/" % base)
            r = run_page(base + "/", "doms", settle=10)
            res["doms"] = r
            if not r["ok_boot"]:
                return 2
            m0 = re.search(r"\[BROWSER\] js option enable_javascript=(\d)", r["log"])
            check("J0 运行期 JS 选项真的开了",
                  m0 is not None and m0.group(1) == "1",
                  m0.group(0) if m0 else "没有 js option 行（前端没打点/没编进去）")
            fin = re.search(r"\[VIMTU\] fin body=(\d+) content_len=(\d+) host=", r["log"])
            check("J1 doms 页正文收齐",
                  fin is not None and int(fin.group(1)) == len(PAGES["/"]),
                  "fin body=%s 期望 %d" % (fin.group(1) if fin else "无", len(PAGES["/"])))
            # M0-1：document.title 必须真的传到窗口装饰。
            #   内核 wl64 只在标题**变化**时打 `[WL64] decor … title="…"`（wl64.cpp:1585-1595），
            #   夹具在脚本里把 title 改成唯一串，所以"第二条 decor 行"就是证据。
            m_t = re.search(r'\[WL64\] decor [^\r\n]*title="vimtu-title-probe-64"', r["log"])
            n_right = len(re.findall(r'\[WL64\] decor [^\r\n]*title="vimtu-title-probe-64"', r["log"]))
            check("J1b document.title 传到窗口装饰（[WL64] decor … title=\"vimtu-title-probe-64\"）",
                  m_t is not None,
                  (m_t.group(0)[:120] if m_t else
                   "没有该标题的 decor 行（title 只进了 document，没到 wl64？）右标题行 %d 条" % n_right))

        # ---- ctrl 页（J3 反向对照）----
        if want("J3"):
            print("\n[case] ctrl  %s/ctrl" % base)
            c = run_page(base + "/ctrl", "ctrl", settle=10)
            res["ctrl"] = c
            if not c["ok_boot"]:
                return 2

        if want("J2"):
            # 门限由 --build-only 的合成图标定（同尺寸白底 + 三行静态文字）：
            # 只要页面里真的排上了文字，整屏暗像素就不是几百这个量级。
            check("J2 doms 页墨迹 > 门限（脚本真的把文字排上屏）",
                  res.get("doms", {}).get("ink", 0) > INK_MIN,
                  "ink=%d 门限=%d" % (res.get("doms", {}).get("ink", 0), INK_MIN))
        if want("J3"):
            a = res.get("doms", {}).get("ink", 0)
            c = res.get("ctrl", {}).get("ink", 0)
            ratio = (float(a) / c) if c else 0.0
            check("J3 反向对照：doms 比 ctrl 明显更黑（差值来源只能是那 14 行）",
                  ratio >= INK_RATIO and (a - c) > INK_DELTA,
                  "doms=%d ctrl=%d 差=%d 比=%.2f 门限=比≥%.2f 且 差>%d"
                  % (a, c, a - c, ratio, INK_RATIO, INK_DELTA))

        # ---- hang 页（J4）----
        if want("J4"):
            print("\n[case] hang  %s/hang" % base)
            h = run_page(base + "/hang", "hang", settle=15, probe_growth=12)
            res["hang"] = h
            if not h["ok_boot"]:
                return 2
            n_fin = len(re.findall(r"\[VIMTU\] fin body=%d content_len=" % len(PAGES["/hang"]), h["log"]))
            check("J4a hang 页正文仍收齐（死循环没掐断取页）", n_fin >= 1,
                  "fin 行 %d 条（期望 %d B）" % (n_fin, len(PAGES["/hang"])))
            # "不冻整机"必须**测**出来，不能只看"截图里有像素"（任何截图都有像素）：
            #   ① 同一台机器在还活着的时候等 12 s，串口必须还在涨（调度器/时钟/心跳还在跑）
            #   ② 截图必须成功且非空（显示链没死）
            check("J4b 死循环 12 s 后串口仍在增长（内核没被脚本拖死）", h.get("growth", 0) > 0,
                  "增长 %d B" % h.get("growth", 0))
            check("J4c 死循环后仍能截图（显示链没死）", h["ink"] > 0, "ink=%d" % h["ink"])
            # M0-3：10 s 超时真的触发。打点在第三方 duktape 壳层
            #   （dukky.c:891 JS_EXEC_TIMEOUT_MS=10000，:911-918 判定并 write(1)），
            #   /hang 是 while(true)，跑到 10 s 客时间就该打一条 `[JS] timeout ms=10000`。
            m_to = re.search(r"\[JS\] timeout ms=(\d+)", h["log"])
            check("J4d 死循环触发 JS 执行超时（[JS] timeout ms=10000）",
                  m_to is not None and int(m_to.group(1)) == 10000,
                  (m_to.group(0) if m_to else "没有 [JS] timeout 行（超时没触发 / 打点没到串口）"))

        # ---- throw 页（J5）----
        if want("J5"):
            print("\n[case] throw  %s/throw" % base)
            t = run_page(base + "/throw", "throw", settle=10)
            res["throw"] = t
            if not t["ok_boot"]:
                return 2
            n_fin = len(re.findall(r"\[VIMTU\] fin body=%d content_len=" % len(PAGES["/throw"]), t["log"]))
            check("J5a throw 页正文仍收齐（异常没炸浏览器）", n_fin >= 1,
                  "fin 行 %d 条（期望 %d B）" % (n_fin, len(PAGES["/throw"])))
            # 浏览器进程还活着 = 抛异常之后串口里仍然后续打点（[VIMTU]/[PLOT]/[WL64] 之类）
            after = t["log"][t["log"].find("fin body=%d" % len(PAGES["/throw"])):]
            check("J5b throw 之后串口仍有后续打点（进程没死）",
                  len(after) > 200, "fin 之后 %d B" % len(after))
            # J5c：dukky 的报错打点必须**真的到串口**。
            #   为什么单独立一条：M1/M2 的全部诊断都建立在这条通道上。此前
            #   tools/netsurf_patch_js.py 用 fprintf(stderr, ...) 写这条日志，
            #   实测**一个字都到不了串口**（同一次运行里 write(1) 的 [BROWSER] 行有、
            #   紧邻的 fprintf 行无），于是"引擎活着但页面不动"完全不可观测。
            #   判据只认 write(1) 打出来的行：name=Error + line=<数字> + msg 含 boom。
            # 注意 file= 可能是 `?inline script?`（含空格），不能用 \S+ 收
            m_err = re.search(r"\[JS\] error name=(\S+) line=(\d+) file=(.*?) msg=(.*)",
                              t["log"])
            check("J5c throw 页打出 '[JS] error' 打点（write(1) 通道通）",
                  m_err is not None and m_err.group(1) == "Error"
                  and m_err.group(2).isdigit() and "boom" in m_err.group(4),
                  (m_err.group(0)[:120] if m_err
                   else "无 '[JS] error' 行（打点没到串口：又用了 fprintf(stderr)？）"))
            if "doms" in res:
                # J5d 反向对照：不抛异常的页面**不该**有 [JS] error 行（判据会红）
                n_err_ok = len(re.findall(r"\[JS\] error ", res["doms"]["log"]))
                check("J5d 反向对照：doms 页（无异常）0 条 '[JS] error'",
                      n_err_ok == 0, "%d 条" % n_err_ok)

        npass = sum(1 for _, ok, _ in RESULTS if ok)
        print("\njs64_test: %d/%d PASS" % (npass, len(RESULTS)))
        print("UNVERIFIED（本脚本不假装拿到）：10 Tab × 1 MiB 数组"
              "（前端无开第 N 个 Tab 的无键盘入口，见文件头）")
        return 0 if npass == len(RESULTS) else 1
    finally:
        srv.shutdown()


# ---------------------------------------------------------------------------
def build_only():
    """离线自检：夹具与判据算法（无 QEMU）。

    ★ 必须每次扫描前重取像素快照 —— 只拍一次再扫，判据会"恒绿/恒红"（HANDOVER §6 第 1 条）。
    """
    print("[build-only] 夹具自检")
    ok = True
    ok &= check("B1 doms 页含 <script> 且含 1+2===3", b"<script" in PAGES["/"] and b"1 + 2 === 3" in PAGES["/"])
    ok &= check("B2 ctrl 页**不含** <script>（反向对照结构成立）", b"<script" not in PAGES["/ctrl"])
    ok &= check("B3 ctrl 页 == doms 页**逐字节删掉** <script> 段（反向对照只差脚本）",
                PAGES["/ctrl"] == PAGES["/"].replace(SCRIPT_DOMS.encode("utf-8"), b""))
    ok &= check("B4 hang 页是死循环", b"while (true)" in PAGES["/hang"])
    ok &= check("B5 throw 页会抛异常", b"throw new Error" in PAGES["/throw"])

    # ---- 判据算法自检 + 门限标定：按**真实屏幕尺寸**造两张图 ----
    # 为什么要 1024x768：QEMU 的 screendump 就是这个量级；在小图上标定出来的门限
    # 搬到整屏会失真（我第一版就是拿 320x240 猜 12000，直接被 B6 打红）。
    from PIL import Image, ImageDraw, ImageFont
    tmp = tempfile.mkdtemp(prefix="js64_offline_")
    W, H = 1024, 768
    try:
        font = ImageFont.truetype("C:/Windows/Fonts/consola.ttf", 15)
    except Exception:                                   # noqa: BLE001
        font = ImageFont.load_default()

    def synth(n_static, n_dyn, name):
        im = Image.new("RGB", (W, H), (255, 255, 255))
        d = ImageDraw.Draw(im)
        y = 90
        for i in range(n_static):
            d.text((80, y), "static line before script  %d" % i, fill=(0, 0, 0), font=font)
            y += 22
        for i in range(n_dyn):
            d.text((80, y), LINE + " %d" % i, fill=(0, 0, 0), font=font)
            y += 22
        p = os.path.join(tmp, name)
        im.save(p)
        return p

    n_ctrl, _, _ = ink(synth(3, 0, "ctrl.ppm"))          # 反向对照：3 行静态文字
    n_doms, _, _ = ink(synth(3, NLINES, "doms.ppm"))     # 脚本追加 14 行之后
    print("  [calib] ctrl=%d doms=%d 差=%d 比=%.2f"
          % (n_ctrl, n_doms, n_doms - n_ctrl, float(n_doms) / max(n_ctrl, 1)))
    ok &= check("B6 标定：14 行文字必须让墨迹比 ≥ %.2f 且绝对差 > %d"
                % (INK_RATIO, INK_DELTA),
                (float(n_doms) / max(n_ctrl, 1)) >= INK_RATIO and (n_doms - n_ctrl) > INK_DELTA,
                "比=%.2f 差=%d" % (float(n_doms) / max(n_ctrl, 1), n_doms - n_ctrl))
    ok &= check("B6b 门限必须**卡在**两侧实测值之间（只有静态文字→红，多了 14 行→绿）",
                n_ctrl < INK_MIN < n_doms,
                "ctrl=%d INK_MIN=%d doms=%d" % (n_ctrl, INK_MIN, n_doms))

    # 反向：同一套判据用在"全白"图上必须掉到门限之下（证明判据会红）
    blank = os.path.join(tmp, "blank.ppm")
    Image.new("RGB", (W, H), (255, 255, 255)).save(blank)
    n_blank, _, _ = ink(blank)
    ok &= check("B7 判据会红：全白图墨迹必须远低于 J2 门限", n_blank < INK_MIN,
                "blank=%d 门限=%d" % (n_blank, INK_MIN))
    npass = sum(1 for _, k, _ in RESULTS if k)
    print("\njs64_test --build-only: %d/%d PASS" % (npass, len(RESULTS)))
    return 0 if npass == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
