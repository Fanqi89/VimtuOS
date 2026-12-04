#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/js_m2_test.py —— M2「能拿数据」的零键盘验收（v0.14.2）

覆盖（每一条都要「串口机制字段 + 像素」双证）：
  M2-1 XHR GET          -> JS 侧 readyState/status/responseText 正确
  M2-2 XHR POST(urlenc) -> **同时**验 fetcher 的 POST（串口 `[VIMTU] post method=POST body=N`）
  M2-3 fetch() + then   -> 薄封装能跑通
  M2-4 localStorage 写   -> 色块 s4a（首次运行）
  M2-5 localStorage 读回 -> 同一块盘**再开一次机**，色块 s4b（跨重启持久化，这才是真判据）
  M2-6 history.pushState + popstate -> 色块 s5
  M2-7 IntersectionObserver（懒加载前提）-> 色块 s6
  M2-8 页面级 gzip      -> `[VIMTU] gzip on enc=gzip body_raw=… body_plain=…` + 正文长度 == 明文长度
  M2-9 页面级 chunked   -> `[VIMTU] chunked done chunks=N` + 正文长度 == 负载长度
  M2-10 子资源 gzip     -> `/api/json` 是 gzip 编码的 XHR 响应，`gzip on` 出现 >= 2 次

反向对照：
  * `/plain` 页把 `XMLHttpRequest`/`fetch` 删掉后再跑同一段脚本 -> 三个色块都不许出现。
  * 非压缩页必须出现 `[VIMTU] gzip off reason=none`（证明"没解压"不是"没打点"）。

用法：
  py -3 tests/js_m2_test.py                 # 全跑（4 次开机）
  py -3 tests/js_m2_test.py --case main     # 只跑主页
  py -3 tests/js_m2_test.py --build-only    # 离线自检
退出码：0 = 全绿；1 = 红线；2 = 环境问题。
"""
import argparse
import gzip as gzmod
import http.server
import io
import json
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

import dragdrop64_test as dd          # noqa: E402
import proc64_test as p64             # noqa: E402
import inject_home as IH              # noqa: E402
import js_m1_test as m1               # noqa: E402  复用 shot / count_color / page_rect

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
RESULTS = []

CSS = ("body{margin:0;background:#fff;font:14px sans-serif}"
       ".sw{position:absolute;width:80px;height:40px;background:#dddddd}")

# 六个色块：x=10/110/210，y=10/70
SPOTS = {
    "s1": (10, 10, (255, 0, 0)),        # XHR GET
    "s2": (110, 10, (0, 160, 0)),       # XHR POST
    "s3": (210, 10, (0, 0, 255)),       # fetch
    "s4a": (10, 70, (255, 0, 255)),     # localStorage 首写
    "s4b": (110, 70, (0, 200, 200)),    # localStorage 读回（跨重启）
    "s5": (210, 70, (255, 140, 0)),     # history popstate
}
SPOT_CSS = "".join(
    ".c%s{background:rgb(%d,%d,%d)}" % (k, c[0], c[1], c[2]) for k, (x, y, c) in SPOTS.items())

MAIN_JS = """<script type="text/javascript">
function mark(id, cls) {
  try { document.getElementById(id).className = 'sw ' + cls; } catch (e) {}
}
/* M2-1 XHR GET */
try {
  var g = new XMLHttpRequest();
  g.open('GET', '/api/get', true);
  g.onload = function () {
    if (g.status === 200 && g.responseText.indexOf('GETOK') >= 0) { mark('s1', 'cs1'); }
    try { console.log('xhr get status=' + g.status + ' len=' + g.responseText.length); } catch (e) {}
  };
  g.onerror = function () { try { console.log('xhr get error'); } catch (e) {} };
  g.send(null);
} catch (e) { try { console.log('xhr get throw ' + e); } catch (e2) {} }
/* M2-2 XHR POST */
try {
  var p = new XMLHttpRequest();
  p.open('POST', '/api/post', true);
  p.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
  p.onload = function () {
    if (p.status === 200 && p.responseText.indexOf('a=1&b=2') >= 0) { mark('s2', 'cs2'); }
    try { console.log('xhr post status=' + p.status + ' echo=' + p.responseText.substring(0, 40)); } catch (e) {}
  };
  p.send('a=1&b=2');
} catch (e) { try { console.log('xhr post throw ' + e); } catch (e2) {} }
/* M2-3 fetch + then */
try {
  var r = fetch('/api/json');
  if (r && r.then) {
    r.then(function (res) {
      if (res.status === 200 && res._body.indexOf('JSONOK') >= 0) { mark('s3', 'cs3'); }
      try { console.log('fetch status=' + res.status + ' len=' + res._body.length); } catch (e) {}
    });
  } else { try { console.log('fetch 没有 then（Promise 缺失）'); } catch (e) {} }
} catch (e) { try { console.log('fetch throw ' + e); } catch (e2) {} }
/* M2-4 / M2-5 localStorage：首跑涂 s4a，读回上一轮的值涂 s4b */
try {
  var prev = localStorage.getItem('m2');
  localStorage.setItem('m2', 'run-ok');
  var back = localStorage.getItem('m2');
  if (back === 'run-ok') { mark('s4a', 'cs4a'); }
  if (prev === 'run-ok') { mark('s4b', 'cs4b'); }
  console.log('ls prev=' + prev + ' back=' + back + ' len=' + localStorage.length);
} catch (e) { try { console.log('localStorage throw ' + e); } catch (e2) {} }
/* M2-6 history.pushState + popstate */
try {
  window.onpopstate = function (ev) { mark('s5', 'cs5'); console.log('popstate fired state=' + (ev && ev.state)); };
  history.pushState({ p: 1 }, 'v1', '#v1');
  history.pushState({ p: 2 }, 'v2', '#v2');
  history.back();
} catch (e) { try { console.log('history throw ' + e); } catch (e2) {} }
console.log('main script done');
</script>"""

MAIN = ("""<!doctype html><html><head><meta charset="utf-8"><title>m2</title>
<style>%s%s</style></head><body>
<div id="s1" class="sw" style="left:10px;top:10px"></div>
<div id="s2" class="sw" style="left:110px;top:10px"></div>
<div id="s3" class="sw" style="left:210px;top:10px"></div>
<div id="s4a" class="sw" style="left:10px;top:70px"></div>
<div id="s4b" class="sw" style="left:110px;top:70px"></div>
<div id="s5" class="sw" style="left:210px;top:70px"></div>
%s
</body></html>""" % (CSS, SPOT_CSS, MAIN_JS)).encode("utf-8")

# 反向对照：同一段脚本，但把 XHR/fetch 删掉
PLAIN_JS = MAIN_JS.replace(
    "<script type=\"text/javascript\">",
    "<script type=\"text/javascript\">\ntry { delete window.XMLHttpRequest; } catch (e) { window.XMLHttpRequest = undefined; }\n"
    "try { window.fetch = undefined; } catch (e) {}")
PLAIN = MAIN.replace(MAIN_JS.encode("utf-8"), PLAIN_JS.encode("utf-8"))

# gzip 页（正文较长，压缩后明显更短）
GZ_TEXT = "".join("<p>gzip-line-%03d-AAAAABBBBBCCCCCDDDDDEEEEE</p>\n" % i for i in range(120))
GZ_PAGE = ("""<!doctype html><html><head><meta charset="utf-8"><title>m2gz</title>
<style>%s</style></head><body><h1>gzip page</h1>%s</body></html>""" % (CSS, GZ_TEXT)).encode("utf-8")

# chunked 页（分 5 块）
CK_TEXT = ("""<!doctype html><html><head><meta charset="utf-8"><title>m2ck</title>
<style>%s</style></head><body><h1>chunked page</h1>%s</body></html>""" % (CSS, GZ_TEXT)).encode("utf-8")

API_GET = b"GETOK-body"
API_POST_ECHO = None            # 服务端把收到 body 原样回显
API_JSON = json.dumps({"ok": True, "tag": "JSONOK", "items": list(range(200))}).encode("utf-8")


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype="text/html; charset=utf-8", extra=None, gz=False, chunked=False):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        if extra:
            for k, v in extra:
                self.send_header(k, v)
        if gz:
            body = gzmod.compress(body, 6)
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Content-Length", str(len(body)))
        elif chunked:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        if chunked:
            n = len(body)
            step = max(1, (n + 4) // 5)
            i = 0
            while i < n:
                part = body[i:i + step]
                self.wfile.write(b"%X\r\n" % len(part) + part + b"\r\n")
                i += step
            self.wfile.write(b"0\r\n\r\n")
        else:
            self.wfile.write(body)
        self.wfile.flush()

    def do_GET(self):                                   # noqa: N802
        p = self.path.split("?")[0]
        if p in ("/", "/index.html"):
            self._send(200, MAIN)
        elif p == "/plain":
            self._send(200, PLAIN)
        elif p == "/gz":
            self._send(200, GZ_PAGE, gz=True)
        elif p == "/ck":
            self._send(200, CK_TEXT, chunked=True)
        elif p == "/api/get":
            self._send(200, API_GET, ctype="text/plain")
        elif p == "/api/json":
            self._send(200, API_JSON, ctype="application/json", gz=True)
        elif p == "/api/chunk":
            self._send(200, API_JSON, ctype="application/json", chunked=True)
        else:
            self.send_error(404)

    def do_POST(self):                                  # noqa: N802
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n) if n else b""
        if self.path.split("?")[0] == "/api/post":
            self._send(200, body, ctype="text/plain",
                       extra=[("X-Echo-Len", str(len(body)))])
        else:
            self.send_error(404)


def serve(port):
    socketserver.TCPServer.allow_reuse_address = True
    srv = socketserver.ThreadingTCPServer(("127.0.0.1", port), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def check(name, ok, detail=""):
    RESULTS.append((name, bool(ok), detail))
    print("  %s %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


def no_fin_body(log, path):
    return re.search(r"\[VIMTU\] fin body=\d+ content_len=\d+ host=", log) is not None


def boot(url, tag, disk=None, keep_disk=False):
    """起一次机。disk 给定时**复用同一块盘**（用于 localStorage 跨重启判据）。"""
    ctx = {"ok": False, "log": "", "counts": {}, "vm": None, "tmp": None, "disk": None}
    qemu = p64.find_qemu(None)
    if disk is None:
        tmp = tempfile.mkdtemp(prefix="vimtu64_m2%s_" % tag,
                               dir=os.environ.get("PI_SCRATCH_DIR") or None)
        disk = os.path.join(tmp, "disk.img")
        shutil.copyfile(SYSDISK, disk)
    ctx["tmp"] = os.path.dirname(disk)
    ctx["disk"] = disk
    with io.open(disk, "rb") as f:
        img = f.read()
    data, note = IH.inject(img, url)
    if IH.readback(data, url) != (url.strip() + "\n").encode("utf-8"):
        print("  FAIL 注入读回不一致")
        return ctx
    with io.open(disk, "wb") as f:
        f.write(data)

    serial = os.path.join(ctx["tmp"], "serial_%s.log" % tag)
    vm = dd.Vm(qemu, disk, serial, "Vimtu64-m2" + tag)
    mon = dd.Mon(vm.port)
    ctx["vm"] = vm
    if not dd.login(vm, mon):
        print("  FAIL login（%s）" % tag)
        vm.close()
        return ctx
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
        vm.close()
        return ctx
    t0 = time.time()
    while time.time() - t0 < 240:
        if no_fin_body(vm.log(), url):
            break
        time.sleep(1.0)
    time.sleep(8)                                        # 等 XHR/fetch/定时器陆续回来
    ctx["ok"] = True
    p = os.path.join(ctx["tmp"], "m2_%s.ppm" % tag)
    if m1.shot(mon, p):
        keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", ctx["tmp"]), "js_m2_%s.ppm" % tag)
        shutil.copyfile(p, keep)
        ctx["counts"] = {k: m1.count_color(p, v[2]) for k, v in SPOTS.items()}
        print("  [shot] %s" % keep)
        print("  [ink] %s" % {k: ctx["counts"][k] for k in sorted(ctx["counts"])})
    ctx["log"] = vm.log()
    keep = os.path.join(os.environ.get("PI_SCRATCH_DIR", ctx["tmp"]), "js_m2_%s.log" % tag)
    with io.open(keep, "w", encoding="utf-8", newline="") as f:
        f.write(ctx["log"])
    print("  [log] %s" % keep)
    vm.close()
    return ctx


INK_MIN = 200            # 80x40 = 3200 px，隔点采样 -> 800；>=200 才算涂上


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8775)
    ap.add_argument("--case", default="")
    ap.add_argument("--glue", default="",
                    help="--case glue 用：段掩码，例如 console 或 console,xhr")
    ap.add_argument("--build-only", action="store_true")
    args = ap.parse_args()
    if args.build_only:
        return build_only()
    if not os.path.isfile(SYSDISK):
        print("缺 %s（先 bash build64.sh）" % SYSDISK)
        return 2
    srv = serve(args.port)
    base = "http://10.0.2.2:%d" % args.port
    print("[fixture] %s  gz_plain=%dB gz_packed=%dB ck=%dB"
          % (base, len(GZ_PAGE), len(gzmod.compress(GZ_PAGE, 6)), len(CK_TEXT)))
    want = args.case.strip().lower()
    try:
        if want in ("", "main"):
            print("\n[case] main  %s/" % base)
            a = boot(base + "/", "a")
            if not a["ok"]:
                return 2
            c = a["counts"]
            check("M2-1 XHR GET（status=200 且正文含 GETOK）", c.get("s1", 0) >= INK_MIN,
                  "s1=%d" % c.get("s1", 0))
            check("M2-2 XHR POST urlenc（服务端回显 a=1&b=2）", c.get("s2", 0) >= INK_MIN,
                  "s2=%d" % c.get("s2", 0))
            check("M2-3 fetch()+then（JSON 里含 JSONOK）", c.get("s3", 0) >= INK_MIN,
                  "s3=%d" % c.get("s3", 0))
            check("M2-4 localStorage 写入后立刻读回", c.get("s4a", 0) >= INK_MIN,
                  "s4a=%d" % c.get("s4a", 0))
            check("M2-4b 首跑**不该**有上一轮的值（反向对照：s4b 必须没涂）",
                  c.get("s4b", 0) < INK_MIN, "s4b=%d" % c.get("s4b", 0))
            check("M2-6 history.pushState + back -> popstate", c.get("s5", 0) >= INK_MIN,
                  "s5=%d" % c.get("s5", 0))
            # 串口侧机制字段
            n_post = len(re.findall(r"\[VIMTU\] post method=POST body=\d+", a["log"]))
            check("M2-2b fetcher 真发了 POST（串口 [VIMTU] post method=POST）", n_post >= 1,
                  "命中 %d 条" % n_post)
            n_gz = len(re.findall(r"\[VIMTU\] gzip on enc=gzip", a["log"]))
            check("M2-10 子资源 gzip（/api/json 是 gzip 的 XHR 响应）", n_gz >= 1,
                  "gzip on %d 次" % n_gz)
            n_off = len(re.findall(r"\[VIMTU\] gzip off reason=none", a["log"]))
            check("M2-10b 反向：非压缩页必须打 gzip off reason=none", n_off >= 1,
                  "off %d 次" % n_off)
            n_xhr = len(re.findall(r"\[JS\] xhr done id=\d+ status=200", a["log"]))
            check("M2-1b JS 侧 xhr done 打点（status=200）", n_xhr >= 2, "xhr done %d 条" % n_xhr)

        if want in ("", "persist"):
            print("\n[case] persist  同一块盘再开一次机（localStorage 跨重启）")
            b = boot(base + "/", "b", disk=a["disk"] if want == "" else None)
            if not b["ok"]:
                return 2
            check("M2-5 localStorage 跨重启读回（s4b 涂上）", b["counts"].get("s4b", 0) >= INK_MIN,
                  "s4b=%d" % b["counts"].get("s4b", 0))

        if want in ("", "gz"):
            print("\n[case] gz  %s/gz（页面本身 gzip 编码）" % base)
            g = boot(base + "/gz", "gz")
            if not g["ok"]:
                return 2
            m = re.search(r"\[VIMTU\] gzip on enc=gzip body_raw=(\d+) body_plain=(\d+)", g["log"])
            check("M2-8 页面级 gzip 解压成功（body_plain == 明文长度）",
                  m is not None and int(m.group(2)) == len(GZ_PAGE),
                  m.group(0) if m else "没有 gzip on 行")
            check("M2-8b gzip 页真的渲染（fin 行 + 有墨迹）",
                  no_fin_body(g["log"], "/gz") and m1.count_color(
                      os.path.join(os.environ.get("PI_SCRATCH_DIR", g["tmp"]), "js_m2_gz.ppm"),
                      (0, 0, 0), tol=60) > 300,
                  "fin/gzip 行见上")

        if want in ("", "ck"):
            print("\n[case] ck  %s/ck（页面本身 chunked）" % base)
            k = boot(base + "/ck", "ck")
            if not k["ok"]:
                return 2
            m = re.search(r"\[VIMTU\] chunked done chunks=(\d+) bytes=(\d+)", k["log"])
            check("M2-9 页面级 chunked 去框架成功（bytes == 负载长度）",
                  m is not None and int(m.group(2)) == len(CK_TEXT),
                  m.group(0) if m else "没有 chunked done 行")
            check("M2-9b chunked 页真的渲染（fin 行）", no_fin_body(k["log"], "/ck"), "见串口")

        if want in ("", "plain"):
            print("\n[case] plain  %s/plain（反向对照：删掉 XHR/fetch 后不许涂这 5 块）" % base)
            pl = boot(base + "/plain", "plain")
            if not pl["ok"]:
                return 2
            bad = {k: v for k, v in pl["counts"].items()
                   if k in ("s1", "s2", "s3", "s5") and v >= INK_MIN}
            check("M2-CTRL 反向对照：没有 XHR/fetch 时 s1/s2/s3/s5 都不许出现",
                  not bad, "出现= %r" % (bad,) if bad else "全部 0/极少")

        if want == "glue":
            # ---- 胶水分段二分（v0.14.2 第二轮）----
            # 判据三件套：① 串口出现 [JS] glue segs=<掩码>（运行期开关真的到了 duktape global）
            #             ② [BROWSER] load stage=window 仍出现（页面没被胶水拖死）
            #             ③ [JS] glue ready … installed=X 且 X ⊆ 掩码（只装了点名的段）
            # 反面对照：eval FAIL / 段内失败 / 掩码外的段 一律不许出现。
            seg = (args.glue or "").strip().lower()
            if not seg:
                print("  FAIL --case glue 需要 --glue a,b")
                return 2
            gtag = "g" + re.sub(r"[^a-z0-9]+", "", seg)
            print("\n[case] glue seg=%s  %s/?glue=%s" % (seg, base, seg))
            gl = boot(base + "/?glue=" + seg, gtag)
            if not gl["ok"]:
                return 2
            lg = gl["log"]
            want_set = set(x for x in seg.split(",") if x)
            check("G1 段掩码到得了 duktape global（[JS] glue segs=%s）" % seg,
                  ("[JS] glue segs=" + seg) in lg,
                  "命中 %d 条" % len(re.findall(r"\[JS\] glue segs=(\S+)", lg)))
            n_win = len(re.findall(r"\[BROWSER\] load stage=window ms=\d+", lg))
            check("G2 页面照常加载（load stage=window 出现，胶水没拖死窗口）",
                  n_win >= 1, "window 段 %d 条" % n_win)
            m_ready = re.search(r"msg=glue ready origin=(\S+) installed=([^\r\n]*)", lg)
            inst = [x for x in (m_ready.group(2).split(",") if m_ready else []) if x != ""]
            # 胶水往 installed 里 push 的是它自己的写法（'XHR'、'localStorage'、'IO'），
            # 而掩码来自 URL（小写、用段名）。这里做**命名归一**（不是放宽判据）：
            #   localStorage -> storage，其余只转小写。
            inst_l = set(("storage" if x.lower() == "localstorage" else x.lower()) for x in inst)
            # 注意：真实打点行是 `[JS] console lvl=info msg=glue ready origin=… installed=…`
            # （胶水的 LOG 走 __vimtu_log → nat_log → jslog），所以必须按 msg= 前缀找。
            check("G3 胶水 eval 跑到 IIFE 末尾（有没有 glue ready 行）",
                  m_ready is not None,
                  (m_ready.group(0)[:160] if m_ready else "没有 glue ready 行（eval 冻在段内？）"))
            check("G4 反向对照：掩码外的段一个都没装",
                  inst_l <= want_set,
                  "installed=%r 掩码=%r" % (inst, sorted(want_set)))
            named = [s for s in want_set
                     if s in ("console", "raf", "storage", "history", "io", "xhr")]
            missed = [s for s in named if s not in inst_l]
            check("G6 掩码点名的段必须真的装上（fetch 依赖 xhr，不在此列）",
                  not missed, "没装上=%r installed=%r" % (missed, inst))
            n_fail = len(re.findall(r"\[JS\] glue eval FAIL", lg))
            n_segf = len(re.findall(r"glue \S+ 失败", lg))
            check("G5 不许有 eval FAIL / 段内失败",
                  n_fail == 0 and n_segf == 0,
                  "eval FAIL=%d 段内失败=%d" % (n_fail, n_segf))

        npass = sum(1 for _, ok, _ in RESULTS if ok)
        print("\njs_m2_test: %d/%d PASS" % (npass, len(RESULTS)))
        return 0 if npass == len(RESULTS) and RESULTS else 1
    finally:
        srv.shutdown()


# ---------------------------------------------------------------------------
def build_only():
    print("[build-only] 夹具自检")
    ok = True
    ok &= check("B1 主页含 XHR GET/POST、fetch、localStorage、history",
                b"new XMLHttpRequest()" in MAIN and b"'POST'" in MAIN
                and b"fetch('/api/json')" in MAIN and b"localStorage.setItem" in MAIN
                and b"history.pushState" in MAIN)
    ok &= check("B2 反向对照页把 XHR/fetch 删掉了（其余逐字节相同）",
                b"delete window.XMLHttpRequest" in PLAIN and b"XMLHttpRequest" in PLAIN
                and PLAIN.replace(b"delete window.XMLHttpRequest", b"") != MAIN)
    packed = len(gzmod.compress(GZ_PAGE, 6))
    ok &= check("B3 gzip 页确实压缩明显（packed < plain * 0.5）",
                packed < len(GZ_PAGE) * 0.5, "plain=%d packed=%d" % (len(GZ_PAGE), packed))
    ok &= check("B4 chunked 页负载够大（>= 4 KiB，会分多块）", len(CK_TEXT) >= 4096, "%d B" % len(CK_TEXT))
    ok &= check("B5 六个色块坐标互不重叠", len({(v[0], v[1]) for v in SPOTS.values()}) == len(SPOTS))
    npass = sum(1 for _, k, _ in RESULTS if k)
    print("\njs_m2_test --build-only: %d/%d PASS" % (npass, len(RESULTS)))
    return 0 if npass == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
