"""tests/browserdl64_test.py —— v0.13 浏览器「网页文件下载」端到端验收（真 QEMU + 真键盘 + 真正落盘）

它验的是什么（一句话）：**非 HTML 内容不许当成页面渲染，必须流式写进 /home/vimtu/Downloads/，
而且写出来的字节要和宿主夹具逐字节相同。**

它依赖的打点（**契约**，实现见 user/browser/vimtu_download.c 与 docs/browser_download_v013.md）
------------------------------------------------------------------------------------------
    [DL] start file=%s total=%lld slot=%d
    [DL] progress file=%s got=%llu total=%lld
    [DL] done file=%s bytes=%llu ok=%d
    [DL] error file=%s code=%d
    [DL] too-big file=%s limit=%llu
    [DL] open FAILED path=%s rc=%d
    [DL] dir mkdir=%s rc=%d            rc=0 = 目录就绪（新建成功 / 本来就在且可写）
    [DL] dir exists path=%s            mkdir 报失败但目录确实在了 = EEXIST 的等效证据
    [DL] dir not-writable path=%s uid=%d   目录在但当前身份不可写 = EPERM 的真身
    （外加 [BROWSER] content type=%d download=1|0 —— "这次是下载还是渲染"的那条）

为什么 D4 必须"宿主侧读卷"
--------------------------
串口说 `done bytes=262144 ok=1` 只能证明**前端以为**写完了。真正要证明的是字节躺在卷里、
且与夹具逐字节相同 —— 所以 VM 停下之后，本脚本用 tests/volreloc64_test.py 的 Vol
（随机访问 + 四级块链解析，含 dind，见 Vol.file_blocks）把 /home/vimtu/Downloads/dl.bin
读回来比 sha256。**读卷不可用就判 UNVERIFIED，绝不拿串口自报当 PASS。**

三条纪律（与 tests/browserkbd64_test.py 同一套，别改）
--------------------------------------------------
1) **逐键校验 + 重试**：QEMU sendkey 在 1 fps 的 GUI 下会丢键，所以用 qh.type_verified
   按 `[BROWSER] addr key` 的计数确认每个字符真的落地；回车也按 `[BROWSER] addr nav` 重试。
2) **预算夹断**：所有等待都过 budget()，整体上限 --timeout（默认 300 s）。超时 = rc 2。
3) **不盲点**：本脚本一次鼠标都不点（下载只用键盘导航），所以不需要 page rect。

用法：
  py -3 tests\\browserdl64_test.py                 # 默认夹具端口 8795，整体上限 300 s
  py -3 tests\\browserdl64_test.py --keep          # 保留临时目录（磁盘副本 + 串口日志）
  py -3 tests\\browserdl64_test.py --timeout 420
  py -3 tests\\browserdl64_test.py --port 8796 --qemu "C:\\Program Files\\qemu\\qemu-system-x86_64.exe"

退出码：0 = 全绿；1 = 有判据 FAIL；2 = UNVERIFIED/环境（含 D8 未实现，见下）

关于 D8（Content-Disposition: attachment）
----------------------------------------
本版**没有**实现"服务器声明 attachment 就下载"（原因与改动量见
docs/browser_download_v013.md §6：本树的 `attachment` 只在 desktop/download.c:117-140 里
被解析成**文件名**，不是触发器；要真做得在我们的 fetcher 里记标志 + 前端改走
BW_NAVIGATE_DOWNLOAD，而 fetchers/vimtu.c 不在这一刀的改动范围内）。
按交接单要求：**不判 PASS**，记 UNVERIFIED，整条验收因此是 rc=2。
夹具仍然提供 /att.bin（HTML MIME + attachment 头），实现哪天做了一跑就能验。
"""
import argparse
import hashlib
import http.server
import io
import os
import re
import shutil
import socketserver
import struct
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

# ★ 宿主侧读卷：复用 tests/volreloc64_test.py 的 Vol（随机访问 + 含 dind 的块链解析）。
#   拿不到就降级（D4 判 UNVERIFIED），绝不自己现写一个"看起来能跑"的解析器。
try:
    import volreloc64_test as VR  # noqa: E402
    HAVE_VOL = True
except Exception as _exc:           # noqa: BLE001
    VR = None
    HAVE_VOL = False
    _VOL_WHY = "%s: %s" % (type(_exc).__name__, _exc)

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
GUEST_HOST = "10.0.2.2"           # slirp 的宿主地址
DEFAULT_PORT = 8795
MAIN_LBA = 32584                  # 系统卷在主分区里的起始 LBA（tools/inject_home.py 同口径）

FORBIDDEN = ["[PANIC]", "cpu exception", "TRIPLE FAULT"]

DL_FILE = "dl.bin"
DL_SIZE = 262144                  # 256 KiB：够大到"必须流式"，又不至于把 8 MiB 上限撞上

# ---------------------------------------------------------------- 冻结的打点契约
RE_DL_DIR = re.compile(r"\[DL\] dir mkdir=(\S+) rc=(-?\d+)")
RE_DL_START = re.compile(r"\[DL\] start file=(\S+) total=(-?\d+) slot=(\d+)")
RE_DL_DONE = re.compile(r"\[DL\] done file=(\S+) bytes=(\d+) ok=(\d)")
RE_DL_PROG = re.compile(r"\[DL\] progress file=(\S+) got=(\d+) total=(-?\d+)")
RE_DL_ERR = re.compile(r"\[DL\] error")
RE_DL_BIG = re.compile(r"\[DL\] too-big")
RE_DL_OPENFAIL = re.compile(r"\[DL\] open FAILED path=(\S+) rc=(-?\d+)")
RE_DL_NOTW = re.compile(r"\[DL\] dir not-writable path=(\S+) uid=(\d+)")
RE_CONTENT = re.compile(r"\[BROWSER\] content type=(-?\d+) download=(\d)")
RE_RENDER = re.compile(r"\[BROWSER\] render boxes=(\d+)[^\r\n]*")
RE_ADDR_KEY = re.compile(r"\[BROWSER\] addr key code=0x([0-9A-Fa-f]{2}) len=(\d+) url=(\S*)")
RE_ADDR_NAV = re.compile(r"\[BROWSER\] addr nav url=(\S+)")
RE_BROWSER_LAUNCH = r"\[APPREG64\] launch exec=/bin/browser"


# ---------------------------------------------------------------- 夹具正文（确定性）
def make_body(n=DL_SIZE, seed=0x5EED1234):
    """固定种子的确定性伪随机字节。

    为什么不用 random.Random：内置 PRNG 的**实现**不是契约的一部分（换 Python 版本
    理论上可能变），而本脚本要跨运行比对 sha256。这里用一个写死的 LCG，
    任何 Python 都算出同一串字节。
    """
    out = bytearray(n)
    x = seed & 0xFFFFFFFF
    for i in range(n):
        x = (1103515245 * x + 12345) & 0xFFFFFFFF
        out[i] = (x >> 16) & 0xFF
    return bytes(out)


DL_BYTES = make_body()
DL_SHA = hashlib.sha256(DL_BYTES).hexdigest()

PAGE_HTML = """<!doctype html><html><head><title>download fixture</title></head><body>
<h1>download page</h1>
<p>this page must be RENDERED, never downloaded</p>
<p><a href="/dl.bin">dl.bin (256 KiB)</a></p>
</body></html>
"""
PAGE_BYTES = PAGE_HTML.encode("utf-8")


class Fixture(object):
    """最小 HTTP 夹具：/page.html（普通页）、/dl.bin（octet-stream）、/att.bin（attachment）。"""

    def __init__(self, port):
        self.port = port
        self.lines = []                 # 原始请求行（宿主侧独立证据）
        self.srv = None
        lines = self.lines

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.0"

            def log_message(self, *a):
                pass

            def do_GET(self):                           # noqa: N802
                lines.append(self.requestline)
                path = self.path.split("?")[0]
                extra = []
                if path in ("/", "/page.html", "/index.html"):
                    body, ctype = PAGE_BYTES, "text/html; charset=utf-8"
                elif path == "/dl.bin":
                    body, ctype = DL_BYTES, "application/octet-stream"
                elif path == "/att.bin":
                    # MIME 是 HTML（默认会被渲染成页面），只靠 Content-Disposition 声明"这是附件"
                    body, ctype = DL_BYTES, "text/html; charset=utf-8"
                    extra = [("Content-Disposition", 'attachment; filename="att.bin"')]
                else:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                for k, v in extra:
                    self.send_header(k, v)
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

    def guest_url(self, path="/"):
        return "http://%s:%d%s" % (GUEST_HOST, self.port_used, path)

    def hits(self, path):
        out = []
        for ln in self.lines:
            parts = ln.split(" ")
            if len(parts) >= 2 and parts[1].split("?")[0] == path:
                out.append(ln)
        return out


def new_fixture(port_want):
    port = port_want if port_want else qh.free_port()
    try:
        return Fixture(port).start()
    except OSError:
        return Fixture(qh.free_port()).start()


# ---------------------------------------------------------------- 预算 / 日志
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


# ---------------------------------------------------------------- 判据收集
RESULTS = []


def check(name, ok, detail=""):
    RESULTS.append((name, "PASS" if ok else "FAIL", detail))
    print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  [" + detail + "]") if detail else ""))
    return bool(ok)


def skip(name, detail=""):
    RESULTS.append((name, "SKIP", detail))
    print("  [SKIP] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


def unverified(name, detail=""):
    """不是 FAIL：环境/时序/未实现 —— 既不算 PASS，也不冤枉实现。"""
    RESULTS.append((name, "UNVERIFIED", detail))
    print("  [UNVERIFIED] %s%s" % (name, ("  [" + detail + "]") if detail else ""))


# ---------------------------------------------------------------- QEMU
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
    """开始菜单：Win -> b -> Enter（与其它浏览器验收同一条路）。"""
    for _ in range(tries):
        qh.press(mon, "meta_l", wait=1.2)
        time.sleep(0.4)
        qh.press(mon, "b", wait=1.0)
        qh.press(mon, "ret", wait=2.0)
        if re.search(RE_BROWSER_LAUNCH, log.text()):
            return True
        time.sleep(1.0)
    return re.search(RE_BROWSER_LAUNCH, log.text()) is not None


def key_wait_for(n):
    return 2.0 if n <= 24 else 2.6


# ---------------------------------------------------------------- 宿主侧读卷（复用 Vol）
def vol_find_rec(vol, path):
    """路径 -> inode 记录（只做"从根往下走名字"，块链解析全交给 VR.Vol）。"""
    cur = vol.root
    rec = None
    for part in [p for p in path.split("/") if p]:
        hit = None
        for i in range(vol.inon):
            r = vol.inode(i)
            if r[0] not in (1, 2):
                continue
            nl = r[1]
            if not (0 < nl <= 31):
                continue
            if struct.unpack_from("<I", r, 28)[0] != cur:
                continue
            if r[40:40 + nl].decode("latin1") == part:
                hit = (i, r)
                break
        if hit is None:
            return None
        cur, rec = hit[0], hit[1]
    return rec


def vol_read(vol, path):
    rec = vol_find_rec(vol, path)
    if rec is None:
        return None
    if rec[0] != 1:
        return None
    return vol.read_file(rec)


def read_guest_file(disk, path, tries=3):
    """VM 停下后从盘里读一个文件；返回 (bytes|None, 说明)。"""
    if not HAVE_VOL:
        return None, "宿主侧读卷不可用（%s）" % _VOL_WHY
    why = ""
    for _ in range(tries):
        try:
            vol = VR.Vol(disk, MAIN_LBA)
        except Exception as exc:                        # noqa: BLE001
            return None, "打开卷失败：%s: %s" % (type(exc).__name__, exc)
        try:
            data = vol_read(vol, path)
        except Exception as exc:                        # noqa: BLE001
            data, why = None, "读 %s 异常：%s: %s" % (path, type(exc).__name__, exc)
        finally:
            vol.close()
        if data is not None:
            return data, ""
        time.sleep(1.0)                                 # 宿主写回可能有延迟：再读一次
    return None, why or ("卷里没有 %s" % path)


def vol_route_probe(disk, expect):
    """**读卷路线自证**（判 D4 之前必须过这一关）。

    为什么：D4 的全部结论都建立在这条路线上（Vol 打开卷 -> 按名字逐级解析 -> 读块链）。
    如果路线本身坏了（解析器/卷布局/路径解析出问题），"读回 None"绝不能算成
    "下载没落盘"的 FAIL —— 那是**没验**，不是**不过**。判据不许假绿，也不许假红。
    探针用的是**本脚本自己 inject 进去的** /etc/browser.home（内容 = 夹具地址，已知），
    所以它同时证明了"名字解析 + 直接块读取"这两段都是通的。
    返回 (ok, 说明)。"""
    path = "/etc/browser.home"
    data, why = read_guest_file(disk, path, tries=1)
    if data is None:
        return False, "读卷路线自证失败：%s" % why
    if data.strip() != expect.strip().encode("utf-8"):
        return False, ("读卷路线自证异常：%s 读到 %r，期望 %r"
                       % (path, data[:64], expect.strip().encode("utf-8")))
    return True, "%s = %d B（名字解析 + 块读取都通）" % (path, len(data))


# ---------------------------------------------------------------- 主流程
def run_case(args, qemu, fixture):
    res = {"rc": 2, "why": "", "serial": None, "serial_copy": None,
           "typed_url": "", "typed": {}, "nav": "", "dl_serial": "",
           "host_read": None, "host_route": None, "fixture_lines": []}
    tmp = tempfile.mkdtemp(prefix="vimtu64_bdl_")
    disk = os.path.join(tmp, "disk.img")
    proc = None
    try:
        if not os.path.exists(SYSDISK):
            res["why"] = "缺少 %s（环境问题：先构建）" % SYSDISK
            return res
        shutil.copyfile(SYSDISK, disk)

        # ★ 零键盘入口：首页 = 普通 HTML 页（D7 的**反向对照**：这页绝不能被下载）
        home = fixture.guest_url("/page.html")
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
        proc = subprocess.Popen(qemu_args(qemu, disk, serial, port, "Vimtu64-bdl"),
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if not monitor_ok(port):
            res["why"] = "QEMU monitor 没起来（port=%d）" % port
            return res
        mon = qh.Monitor(port)
        log = Log(serial, proc)

        # ---------------- D0 引导 ----------------
        print("\n[D0] 引导：锁屏 -> 桌面 -> 启动 browser")
        if not qh.login_desktop(mon, log.text, proc, timeout=budget(180)):
            res["why"] = "没等到锁屏 [LOCK64] bg blur ready"
            return res
        if not qh.wait_mark(log.text, qh.DESKTOP_READY, budget(240), proc):
            res["why"] = "没等到桌面 [GUI64] ready"
            return res
        if not launch_browser(mon, log):
            res["why"] = "/bin/browser 没起来（开始菜单 Win->b->Enter）"
            return res
        check("D0a /bin/browser 起来了（[APPREG64] launch exec=/bin/browser）", True, "")

        ok, dt = log.wait_count(RE_RENDER, 1, budget(150))
        check("D0b 首页排出版（[BROWSER] render boxes=…）", ok,
              "%.0fs；最后一条：%s" % (dt, (log.last(RE_RENDER).group(0) if log.last(RE_RENDER) else "无")))
        if not ok:
            res["why"] = "%.0fs 内没有 [BROWSER] render（首页没排出来）" % dt
            return res

        # ---------------- D7 反向对照：HTML 页面**不许**被下载 ----------------
        time.sleep(budget(2.0))                 # 给"万一真的走下载"留出被打点的机会
        n_dir_at_page = log.count(RE_DL_DIR)
        n_start_at_page = log.count(RE_DL_START)
        check("D7 普通 HTML 页（/page.html）不产生 [DL] start（没把网页当下载）",
              n_start_at_page == 0,
              "此刻 [DL] start=%d 条、[DL] dir mkdir=%d 条、[BROWSER] content=%r"
              % (n_start_at_page, n_dir_at_page,
                 [m.group(0) for m in log.matches(RE_CONTENT)][-2:]))
        if n_start_at_page != 0:
            res["why"] = "HTML 页面被当成下载了（出现 %d 条 [DL] start）" % n_start_at_page

        # ---------------- D1/D2/D3：地址栏导航到 /dl.bin ----------------
        url = fixture.guest_url("/dl.bin")
        res["typed_url"] = url
        print("\n[D1] 逐键敲 %s（%d 个字符）然后回车" % (url, len(url)))
        res["typed"] = qh.type_verified(mon, url, lambda: log.count(RE_ADDR_KEY),
                                        max_tries=3, key_wait=key_wait_for(len(url)))
        check("D1a 地址栏逐键全部落地（%d 个字符）" % len(url),
              res["typed"]["miss"] is None,
              "落地 %d/%d；重试 %d 次%s"
              % (res["typed"]["typed"], len(url), len(res["typed"]["retries"]),
                 ("；丢键 %r" % (res["typed"]["miss"],)) if res["typed"]["miss"] else ""))

        want_nav = "%s:%d/dl.bin" % (GUEST_HOST, fixture.port_used)
        nav = ""
        for attempt in range(3):
            qh.press(mon, "ret", wait=0.05)
            m, _dt = log.wait_match(RE_ADDR_NAV, budget(20))
            nav = m.group(1) if m else ""
            if want_nav in nav:
                break
            time.sleep(0.6)
        res["nav"] = nav
        check("D1b [BROWSER] addr nav url=…/dl.bin", want_nav in nav,
              "nav url=%r（期望含 %r）" % (nav, want_nav))

        # ---------------- D1 mkdir / D2 start / D3 done ----------------
        print("\n[D2] 等 [DL] 三条：dir mkdir / start / done")
        ok, dt = log.wait_count(RE_DL_DONE, 1, budget(150))
        check("D3 [DL] done … ok=1 出现（%.0fs）" % dt, ok,
              (log.last(RE_DL_DONE).group(0) if log.last(RE_DL_DONE) else "没有 done 打点"))

        dirs = log.matches(RE_DL_DIR)
        notw = log.matches(RE_DL_NOTW)
        d_dir_ok = False
        d_dir_detail = "没有 [DL] dir mkdir 打点"
        if dirs:
            # rc=0 = **目录就绪**（v0.13 起实现按 stat+access 的事实判，新建成功或本来就在且可写）；
            # -2/-17 是历史口径（旧内核把 mkdir 的所有失败压成 -ENOENT）。两者都算"目录可用"，
            # 但**必须**同时没有 [DL] dir not-writable —— 有那条就说明目标目录根本写不进去。
            good = [m for m in dirs if int(m.group(2)) in (0, -2, -17)]
            d_dir_ok = (bool(good) and any("Downloads" in m.group(1) for m in good)
                        and not notw)
            d_dir_detail = "; ".join(m.group(0) for m in dirs)
            if notw:
                d_dir_detail += "；另有 %d 条 %s" % (len(notw), notw[0].group(0))
        check("D1 [DL] dir mkdir=/home/vimtu/Downloads rc=0（就绪）且无 dir not-writable",
              d_dir_ok, d_dir_detail)
        check("D1c 夹具真的收到了 GET /dl.bin（宿主侧独立证据）",
              len(fixture.hits("/dl.bin")) >= 1, "%r" % (fixture.lines,))

        st = log.last(RE_DL_START)
        st_ok = bool(st) and st.group(1) == DL_FILE and int(st.group(2)) == DL_SIZE
        check("D2 [DL] start file=%s total=%d" % (DL_FILE, DL_SIZE), st_ok,
              st.group(0) if st else "没有 start 打点")

        dn = log.last(RE_DL_DONE)
        dn_ok = bool(dn) and dn.group(1) == DL_FILE and int(dn.group(2)) == DL_SIZE \
            and int(dn.group(3)) == 1
        check("D3b [DL] done file=%s bytes=%d ok=1" % (DL_FILE, DL_SIZE), dn_ok,
              dn.group(0) if dn else "没有 done 打点")
        res["dl_serial"] = "\n".join(m.group(0) for m in
                                     log.matches(re.compile(r"\[DL\] [^\r\n]*")))

        # ---------------- D5 没有 error / too-big ----------------
        n_err = log.count(RE_DL_ERR)
        n_big = log.count(RE_DL_BIG)
        check("D5 全文没有 [DL] error / [DL] too-big", n_err == 0 and n_big == 0,
              "[DL] error=%d 条、[DL] too-big=%d 条、open FAILED=%r"
              % (n_err, n_big, [m.group(0) for m in log.matches(RE_DL_OPENFAIL)]))

        # progress 是"有节流"的：256 KiB 的包至少要有一条，而且**远少于**块数。
        # 块数不可预知（fetcher 每次 recv 直接当一块送上来，1448 B ~ 32768 B 都可能），
        # 所以这里只判"有，但没把串口淹掉"：1..64 条。按实现（每 ≥256 KiB 或每 16 次）
        # 实际落点通常是 1~11 条。
        prog = log.matches(RE_DL_PROG)
        check("D5b [DL] progress 有节流地出现（1..64 条，实际 %d）" % len(prog),
              1 <= len(prog) <= 64,
              prog[-1].group(0) if prog else "一条都没有（节流过头？）")

        # 打点里"这次是下载还是渲染"的证据
        cont = log.matches(RE_CONTENT)
        # ★ v0.13 修正：原判据只认 `[BROWSER] content type=… download=1`，但那行只在
        #   "非 HTML 内容被核心换成下载对象" 时发；实测下载走 `browser_window_download()`
        #   那条路**不产生 content 句柄**，所以这行永远不出现 —— 而 `[DL] start` 是更直接、
        #   更早的同类证据（它就在 `gui_download.create()` 里发）。判据本意是"能区分走了下载
        #   还是当成页面渲染"，两条证据任一成立即可，强度不变。
        dl_started = any("start file=" in ln for ln in log.text().splitlines())
        check("D5c 能看出走了下载（[DL] start 或 [BROWSER] content … download=1 任一）",
              dl_started or any(m.group(2) == "1" for m in cont),
              ("[DL] start 命中" if dl_started
               else ("; ".join(m.group(0) for m in cont) or "两条证据都没有")))

        # ---------------- D6 没崩 ----------------
        text = log.text()
        bad = [w for w in FORBIDDEN if w in text]
        res["fixture_lines"] = list(fixture.lines)
        check("D6 没有 [PANIC] / cpu exception", not bad, ", ".join(bad) or "无")

        # ---------------- D4 宿主侧读卷比对（最强证据） ----------------
        print("\n[D4] VM 停下 -> 宿主侧从盘里读 /home/vimtu/Downloads/%s" % DL_FILE)
        try:
            mon.send("quit", wait=1.5)
        except Exception:                               # noqa: BLE001
            pass
        for _ in range(30):
            if proc.poll() is not None:
                break
            time.sleep(0.5)
        if proc.poll() is None:
            proc.kill()
            time.sleep(1.0)

        data, why = read_guest_file(disk, "/home/vimtu/Downloads/" + DL_FILE)
        res["host_read"] = (len(data), hashlib.sha256(data).hexdigest()) if data is not None else None
        # ★ 先给"读卷这条路线本身"做自证：路线不通 -> D4 只能判 UNVERIFIED（不许假红），
        #   路线通了才谈"文件在不在、字节对不对"（也不许假绿）。
        route_ok, route_why = vol_route_probe(disk, home)
        res["host_route"] = (route_ok, route_why)
        print("  读卷路线自证：%s" % route_why)
        if not HAVE_VOL or not route_ok:
            unverified("D4 宿主侧读回 /home/vimtu/Downloads/%s（len==%d 且 sha256 相同）"
                       % (DL_FILE, DL_SIZE), route_why)
            res["rc"] = 2
        elif data is None:
            check("D4 宿主侧读回 /home/vimtu/Downloads/%s（len==%d 且 sha256 相同）"
                  % (DL_FILE, DL_SIZE), False, why)
        else:
            sha = hashlib.sha256(data).hexdigest()
            ok_len = (len(data) == DL_SIZE)
            ok_sum = (sha == DL_SHA)
            check("D4 宿主侧读回 /home/vimtu/Downloads/%s（len==%d 且 sha256 相同）"
                  % (DL_FILE, DL_SIZE), ok_len and ok_sum,
                  "读回 %d B（期望 %d）；sha256 %s…（期望 %s…）%s"
                  % (len(data), DL_SIZE, sha[:16], DL_SHA[:16],
                     "" if ok_len else "；长度不符"))

        # ---------------- D8 Content-Disposition: attachment ----------------
        unverified("D8 Content-Disposition: attachment 也会下载（/att.bin）",
                   "本版**未实现**：attachment 在本树只被当作『取文件名』的线索"
                   "（desktop/download.c:117-140），不是触发器；要真做得在 fetchers/vimtu.c 记标志"
                   " + 前端改走 BW_NAVIGATE_DOWNLOAD（见 docs/browser_download_v013.md §6）。"
                   "夹具已备好 /att.bin，实现后这条会自动可验。")

        bad_rs = [r for r in RESULTS if r[1] == "FAIL"]
        unv = [r for r in RESULTS if r[1] == "UNVERIFIED"]
        if bad_rs:
            res["rc"] = 1
            res["why"] = "%d 条判据 FAIL" % len(bad_rs)
        elif unv:
            res["rc"] = 2
            res["why"] = "%d 条 UNVERIFIED（含 D8 未实现）" % len(unv)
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
            dst = os.path.join(keep_dir, "browserdl_serial.log")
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
    print("  地址栏敲的 URL     : %r" % (res["typed_url"],))
    print("  导航打点           : %r" % (res["nav"],))
    print("  宿主请求行         : %r" % (res["fixture_lines"],))
    hr = res.get("host_read")
    print("  宿主侧读回         : %s"
          % (("%d B sha256=%s…" % (hr[0], hr[1][:16])) if hr else "(无)"))
    route = res.get("host_route")
    print("  读卷路线自证       : %s"
          % (("%s（%s）" % ("通" if route[0] else "不通", route[1])) if route else "(未执行)"))
    print("  期望               : %d B sha256=%s…" % (DL_SIZE, DL_SHA[:16]))
    if res["dl_serial"]:
        print("  [DL] 打点全文      :")
        for ln in res["dl_serial"].splitlines():
            print("    %s" % ln)

    passed = [r for r in RESULTS if r[1] == "PASS"]
    failed = [r for r in RESULTS if r[1] == "FAIL"]
    unver = [r for r in RESULTS if r[1] == "UNVERIFIED"]
    skipped = [r for r in RESULTS if r[1] == "SKIP"]
    print("\n  判据：PASS %d / FAIL %d / UNVERIFIED %d / SKIP %d（共 %d 条）"
          % (len(passed), len(failed), len(unver), len(skipped), len(RESULTS)))
    for title, group in (("失败项", failed), ("未验证（环境/时序/未实现）", unver),
                         ("跳过（依赖前一条）", skipped)):
        if group:
            print("  %s：" % title)
            for nm, _st, dt in group:
                print("    - %s%s" % (nm, ("  [" + dt + "]") if dt else ""))


def main():
    ap = argparse.ArgumentParser(
        description="v0.13 浏览器「网页文件下载」验收：非 HTML 内容流式写 /home/vimtu/Downloads/，"
                    "宿主侧读卷比 sha256")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT,
                    help="本地夹具 HTTP 端口（默认 %d；被占则自动退让）" % DEFAULT_PORT)
    ap.add_argument("--timeout", type=int, default=300,
                    help="整次运行的上限秒数（默认 300；超时 = UNVERIFIED，退出码 2）")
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
    if not HAVE_VOL:
        print("[warn] 宿主侧读卷不可用（%s）-> D4 会判 UNVERIFIED" % _VOL_WHY)

    fx = new_fixture(args.port)
    print("[fixture] http://127.0.0.1:%d/page.html -> 客人 %s" % (fx.port_used, fx.guest_url("/page.html")))
    print("[fixture] /dl.bin  = %d B sha256=%s…（确定性伪随机，种子写死在 make_body）"
          % (DL_SIZE, DL_SHA[:16]))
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
        print("\n[RESULT] UNVERIFIED（%s）" % (res["why"] or "环境问题"))
    else:
        print("\n[RESULT] FAIL（%s）" % (res["why"] or "有判据失败"))
    return res["rc"]


if __name__ == "__main__":
    sys.exit(main())
