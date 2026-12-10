# -*- coding: utf-8 -*-
"""tests/js_m3_test.py —— M3「真实中文站能否读/能否动」的逐站双证夹具（v0.14.2）

★ 教训（第一版是假绿，别重犯）：
  第一版拿"整屏与桌面基线的差异占比"当 READ，结果 6 站全 PASS，可它们的串口里
  `[BROWSER] paint … ink=0.0%`、`[PLOT]` 一条都没有 —— **页面一帧内容都没画**，
  "差异"只是"浏览器窗口的白底 vs 桌面壁纸"。真因是我没等页面转换完成就截图
  （example.com 这种 1963 B 的页，实测也要 26 s 才 `render boxes=8`）。

现行判据（三证齐全才算"可读"）：
  ① 串口 `[BROWSER] render boxes=N`（N>0：排版真的出了盒树）
  ② 串口 `[BROWSER] paint … ink=x.y%` 里最大 ink > 0（客户端自报页面区墨量）
  ③ 串口 `[PLOT] rect|text|bitmap` 至少 1 笔（绘制器真被调用）
  ④ 像素：截图里"相对桌面基线**新出现的暗像素**"≥ PAGE_INK_MIN（真的把字画上屏）
反向对照（不许撤）：滚动第二帧必须**仍是页面**（新暗像素仍 ≥ PAGE_INK_MIN），
  只比"两帧不同"会被"点击把窗口弄没了"骗过。

可动（INTER）判据：`[BROWSER] page scroll key … handled=1` 且 scrolly 变化
  + 两帧差异 ≥ SCROLL_DIFF_RATIO + 第二帧仍是页面。

用法：
  py -3 tests/js_m3_test.py --max 6              # 试点
  py -3 tests/js_m3_test.py --only people,xinhua # 指定站
  py -3 tests/js_m3_test.py                      # 全部 30 站
  py -3 tests/js_m3_test.py --url <url>          # 临时单站（不写 CSV）
  py -3 tests/js_m3_test.py --build-only         # 离线自检
结果写 docs/handover/M3_SITES_v0142.csv。
"""
import argparse
import csv
import io
import os
import re
import shutil
import sys
import tempfile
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

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
CSV = os.path.join(ROOT, "docs", "handover", "M3_SITES_v0142.csv")

RENDER_WAIT_S = 600        # 等 render boxes>0 的上限。实测：example.com(1963 B) 26 s 排出；
                           # people.com.cn(133 KB) 一次 300 s 排出、另一次 240 s 内没排出来 ——
                           # 本机读盘 ≈160 KB/s 且无 DMA，真实站转换是分钟级，240 s 会误判超时。
SETTLE_S = 8               # 排版完成后给"[PLOT] + 上屏"的余量
PAGE_INK_MIN = 300         # 截图里"新出现的暗像素"下限（隔点采样，≈117k 个采样点）
SCROLL_DIFF_RATIO = 0.01   # 滚动前后差异占比下限

SITES = [
    ("people",     "http://www.people.com.cn/"),
    ("xinhua",     "http://www.xinhuanet.com/"),
    ("sina_news",  "http://news.sina.com.cn/"),
    ("thepaper",   "https://www.thepaper.cn/"),
    ("cnblogs",    "https://www.cnblogs.com/"),
    ("csdn",       "https://www.csdn.net/"),
    ("oschina",    "https://www.oschina.net/"),
    ("ruanyf",     "https://www.ruanyifeng.com/blog/"),
    ("gov",        "http://www.gov.cn/"),
    ("moe",        "http://www.moe.gov.cn/"),
    ("tsinghua",   "https://www.tsinghua.edu.cn/"),
    ("pku",        "https://www.pku.edu.cn/"),
    ("zju",        "https://www.zju.edu.cn/"),
    ("zhihu",      "https://www.zhihu.com/"),
    ("v2ex",       "https://www.v2ex.com/"),
    ("36kr",       "https://36kr.com/"),
    ("jd",         "https://www.jd.com/"),
    ("dangdang",   "http://www.dangdang.com/"),
    ("163",        "https://www.163.com/"),
    ("qq",         "https://www.qq.com/"),
    ("ifeng",      "https://www.ifeng.com/"),
    ("baidu",      "https://www.baidu.com/"),
    ("so",         "https://www.so.com/"),
    ("chinanews",  "http://www.chinanews.com.cn/"),
    ("cnbeta",     "https://www.cnbeta.com/"),
    ("solidot",    "https://www.solidot.org/"),
    ("sspai",      "https://sspai.com/"),
    ("ithome",     "https://www.ithome.com/"),
    ("hupu",       "https://bbs.hupu.com/"),
    ("douban",     "https://www.douban.com/"),
]


def shot(mon, path, wait=2.5):
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % path.replace("\\", "/"), wait=wait)
    for _ in range(30):
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            return True
        time.sleep(0.2)
    return False


def diff_ratio(p1, p2, tol=30):
    """两帧差异像素占比（隔点采样）。"""
    from PIL import Image
    a = Image.open(p1).convert("RGB")
    b = Image.open(p2).convert("RGB")
    if a.size != b.size:
        return 1.0
    w, h = a.size
    pa, pb = a.load(), b.load()
    n = 0
    tot = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            tot += 1
            r1, g1, b1 = pa[x, y]
            r2, g2, b2 = pb[x, y]
            if abs(r1 - r2) > tol or abs(g1 - g2) > tol or abs(b1 - b2) > tol:
                n += 1
    return float(n) / float(tot or 1)


def new_dark_ink(base, page, tol=30, dark=200):
    """相对桌面基线**新出现的暗像素**个数（= 页面真的把字/线画上屏）。"""
    from PIL import Image
    a = Image.open(base).convert("RGB")
    b = Image.open(page).convert("RGB")
    if a.size != b.size:
        return 0
    w, h = a.size
    pa, pb = a.load(), b.load()
    n = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r1, g1, b1 = pa[x, y]
            r2, g2, b2 = pb[x, y]
            if (abs(r1 - r2) > tol or abs(g1 - g2) > tol or abs(b1 - b2) > tol) \
                    and max(r2, g2, b2) < dark:
                n += 1
    return n


def max_paint_ink(log):
    """`[BROWSER] paint frame=N ink=x.y%` 里最大的 ink（千分比 -> 百分比浮点）。"""
    vals = [float("%s.%s" % (a, b)) for a, b in
            re.findall(r"\[BROWSER\] paint frame=\d+ ink=(\d+)\.(\d)%", log)]
    return max(vals) if vals else -1.0


def browser_crash(log):
    """返回**浏览器进程**的崩溃签名（没崩就返回空串）。

    ★ 为什么要按 pid 取：日志里另有一条 `[SIG64] fault pid=21 … err=0x6 cr2=0x100800000
      rip=0x100001981`（30 站全有、且在浏览器启动之前）—— 那是内核 `sigdemo` 自检
      （故意用坏指针验 SIGSEGV）。拿"日志里第一个 fault"当崩溃，就会把 13 个 PASS 站也判成崩。
    """
    m = re.search(r"\[APPREG64\] appload exec=/bin/browser pid=(\d+)", log)
    if not m:
        return ""
    pid = m.group(1)
    f = re.search(r"\[SIG64\] fault pid=%s no=(\d+) #(\w+) err=0x([0-9A-F]+) "
                  r"cr2=0x([0-9A-F]+) rip=0x([0-9A-F]+) -> sig=(\d+)" % pid, log)
    if f:
        return "#%s err=0x%s cr2=0x%s rip=0x%s sig=%s" % (
            f.group(2), f.group(3), f.group(4), f.group(5), f.group(6))
    e = re.search(r"\[PROC64\] exit pid=%s code=(\d+)" % pid, log)
    if e:
        return "exit code=%s（本日志无对应 fault 行）" % e.group(1)
    return ""


def run_site(name, url, want_csv=True):
    res = {"site": name, "url": url, "http": "", "fin": "", "boxes": "",
           "max_ink": "", "plot": "", "page_ink": "", "scroll_key": "",
           "scrolly": "", "read": "FAIL", "inter": "UNVERIFIED", "note": "",
           "crash": "no", "crash_sig": ""}
    tmp = tempfile.mkdtemp(prefix="vimtu64_m3_%s_" % name)
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(SYSDISK, disk)
    with io.open(disk, "rb") as f:
        img = f.read()
    data, _n = IH.inject(img, url)
    if IH.readback(data, url) != (url.strip() + "\n").encode("utf-8"):
        res["note"] = "注入读回不一致"
        return res
    with io.open(disk, "wb") as f:
        f.write(data)

    serial = os.path.join(tmp, "serial.log")
    vm = dd.Vm(p64.find_qemu(None), disk, serial, "Vimtu64-m3-" + name)
    mon = dd.Mon(vm.port)
    try:
        if not dd.login(vm, mon):
            res["note"] = "login 失败"
            return res
        base = os.path.join(tmp, "base.ppm")
        if not shot(mon, base):
            res["note"] = "基线截图失败"
            return res

        for _ in range(3):
            mon.key("meta_l", wait=1.2)
            time.sleep(0.4)
            mon.key("b", wait=1.0)
            mon.key("ret", wait=2.0)
            if re.search(r"\[APPREG64\] launch exec=/bin/browser", vm.log()):
                break
        else:
            res["note"] = "浏览器没被拉起"
            return res

        # ① 等"排版真的完成"：render boxes=N>0（非 HTML 内容会打 boxes=0 type=…）
        #   ★ v0.14.2 第十五批：浏览器进程崩了就**立即收表**，不再干等。
        #     这是修"在等一个已经死掉的进程"这个**测错了**的地方，**门限一字不动**
        #     （没出 boxes 仍然是 read=FAIL，RENDER_WAIT_S 仍是 600）。
        t0 = time.time()
        boxes = -1
        crash = ""
        while time.time() - t0 < RENDER_WAIT_S:
            log = vm.log()
            m = re.findall(r"\[BROWSER\] render boxes=(\d+)", log)
            if m:
                boxes = max(int(x) for x in m)
                if boxes > 0:
                    break
            crash = browser_crash(log)
            if crash:
                break
            time.sleep(2.0)
        waited = time.time() - t0
        res["boxes"] = str(boxes)
        res["crash"] = "yes" if crash else "no"
        res["crash_sig"] = crash
        if crash:
            res["note"] = ((res["note"] + " | ") if res["note"] else "") + "浏览器崩溃：" + crash
            print("        [crash] %s；等了 %.0fs 就收表（原来会等满 %d s）"
                  % (crash, waited, RENDER_WAIT_S))
        time.sleep(SETTLE_S)

        p1 = os.path.join(tmp, "page.ppm")
        ok1 = shot(mon, p1)
        log = vm.log()
        res["http"] = ",".join(sorted(set(re.findall(r"\[VIMTU\] http code=(\d+)", log))))
        fins = [int(x) for x in re.findall(r"\[VIMTU\] fin body=(\d+)", log)]
        res["fin"] = str(max(fins) if fins else 0)
        res["max_ink"] = "%.1f" % max_paint_ink(log)
        n_plot = (len(re.findall(r"\[PLOT\] rect ", log))
                  + len(re.findall(r"\[PLOT\] text ", log))
                  + len(re.findall(r"\[PLOT\] bitmap ", log)))
        res["plot"] = str(n_plot)

        ink_page = new_dark_ink(base, p1) if ok1 else 0
        res["page_ink"] = str(ink_page)

        # READ 三证：① 有盒树 ② 绘制器真被调用 ③ 屏幕上真有新出现的暗像素。
        #   `paint … ink=` **只作参考不参与判定**：它只在前 10 帧与每 30 帧才打印
        #   （vimtu_table.c:1280），转换完成后的帧常常抽不到，用它会把"有内容"判成 0.0%
        #   —— people 实测就有这种假红（boxes=3413 / plot=19 / page_ink=14501，ink 采样却是 0.0%）。
        read_ok = (boxes > 0 and n_plot > 0 and ink_page >= PAGE_INK_MIN)
        res["read"] = "PASS" if read_ok else "FAIL"
        res["note"] = ("boxes=%d plot=%d page_ink=%d(>=%d) [paint ink 采样=%s%%，仅参考]"
                       % (boxes, n_plot, ink_page, PAGE_INK_MIN, res["max_ink"]))

        # ② 交互：点页面拿焦点 -> PageDown 一屏 -> 第二帧
        try:
            dd.left_click_at(mon, 512, 430)
        except Exception as exc:                        # noqa: BLE001
            res["note"] += " click_fail=%r" % (exc,)
        time.sleep(0.8)
        mon.key("pgdn", wait=1.5)
        time.sleep(2.0)
        p2 = os.path.join(tmp, "scroll.ppm")
        ok2 = shot(mon, p2)
        log2 = vm.log()
        m_sc = re.findall(r"\[BROWSER\] page scroll key code=0x([0-9A-F]{2}) "
                          r"scrolly=(\d+)/(\d+) handled=(\d)", log2)
        if m_sc:
            code, sy, my, hd = m_sc[-1]
            res["scroll_key"] = "code=0x%s handled=%s" % (code, hd)
            res["scrolly"] = "%s/%s" % (sy, my)
        if ok1 and ok2:
            sd = diff_ratio(p1, p2)
            ink2 = new_dark_ink(base, p2)          # 反向对照：第二帧仍须是页面
            scrolled = any(x[3] == "1" and x[1] != "0" for x in m_sc)
            no_rng = bool(re.search(r"page scroll key code=0x[0-9A-F]{2} scrolly=\d+/0 "
                                    r"handled=0 reason=no-scroll-range", log2))
            if no_rng:
                # 内容不比页面高：这页没有可滚的区间 —— 如实记 UNVERIFIED，不当 FAIL
                res["inter"] = "UNVERIFIED"
                res["note"] += " | 无可滚区间（scrolly=0/0 reason=no-scroll-range）"
            else:
                res["inter"] = "PASS" if (scrolled and sd >= SCROLL_DIFF_RATIO
                                          and ink2 >= PAGE_INK_MIN) else "FAIL"
                res["note"] += (" | scroll_diff=%.4f(>=%.2f) page2_ink=%d(>=%d)"
                                % (sd, SCROLL_DIFF_RATIO, ink2, PAGE_INK_MIN))

        keep = os.environ.get("PI_SCRATCH_DIR", tmp)
        for src, tag in ((base, "base"), (p1, "page"), (p2, "scroll")):
            if os.path.exists(src):
                shutil.copyfile(src, os.path.join(keep, "m3_%s_%s.ppm" % (name, tag)))
        with io.open(os.path.join(keep, "m3_%s.log" % name), "w",
                     encoding="utf-8", newline="") as f:
            f.write(log2)
        return res
    finally:
        vm.close()


FIELDS = ["site", "url", "http", "fin", "boxes", "max_ink", "plot", "page_ink",
          "scroll_key", "scrolly", "read", "inter", "note", "crash", "crash_sig"]


def save(rows):
    enc = "utf-8-sig"
    old = {}
    if os.path.isfile(CSV):
        with io.open(CSV, "r", encoding=enc, newline="") as f:
            for r in csv.DictReader(f):
                if r.get("site"):
                    old[r["site"]] = r
    for r in rows:
        old[r["site"]] = r
    order = [n for n, _u in SITES]
    have = [old[n] for n in order if n in old]
    extra = [old[k] for k in old if k not in order]
    out = io.StringIO()
    w = csv.DictWriter(out, fieldnames=FIELDS, lineterminator="\n", extrasaction="ignore")
    w.writeheader()
    for r in have + extra:
        w.writerow({k: r.get(k, "") for k in FIELDS})
    with io.open(CSV, "w", encoding=enc, newline="") as f:
        f.write(out.getvalue())


def build_only():
    print("[build-only] M3 夹具自检")
    ok = True
    b1 = len(SITES) == 30 and len({n for n, _ in SITES}) == 30
    print("  %s B1 站点表 30 条且名字唯一（%d）" % ("PASS" if b1 else "FAIL", len(SITES)))
    bad = [n for n, u in SITES if not (u.startswith("http://") or u.startswith("https://"))]
    print("  %s B2 每条 URL 带 scheme（坏 %r）" % ("PASS" if not bad else "FAIL", bad))
    # B3：judge 会红吗 —— 用"只有白底"的合成两帧：new_dark_ink 必须为 0
    from PIL import Image
    tmp = tempfile.mkdtemp(prefix="m3_offline_")
    p1 = os.path.join(tmp, "a.ppm")
    p2 = os.path.join(tmp, "b.ppm")
    Image.new("RGB", (1024, 768), (255, 255, 255)).save(p1)
    Image.new("RGB", (1024, 768), (255, 255, 255)).save(p2)
    n_white = new_dark_ink(p1, p2)
    print("  %s B3 判据会红：两张纯白图的新暗像素必须为 0（实测 %d）"
          % ("PASS" if n_white == 0 else "FAIL", n_white))
    # B4：判据会绿吗 —— 在一帧上画 200 段黑条（模拟文字），必须 >= 门限
    from PIL import ImageDraw
    im = Image.new("RGB", (1024, 768), (255, 255, 255))
    d = ImageDraw.Draw(im)
    for i in range(60):
        d.rectangle([80, 90 + i * 10, 900, 90 + i * 10 + 4], fill=(0, 0, 0))
    p3 = os.path.join(tmp, "c.ppm")
    im.save(p3)
    n_ink = new_dark_ink(p1, p3)
    print("  %s B4 判据会绿：合成 60 行黑条必须是新暗像素 >= 门限（实测 %d >= %d）"
          % ("PASS" if n_ink >= PAGE_INK_MIN else "FAIL", n_ink, PAGE_INK_MIN))
    # B5：「崩溃即停」的检测器必须能红能绿，而且**不许被内核 sigdemo 骗到**
    sig_sig = ("[SIG64] fault pid=21 no=14 #PF err=0x0000000000000006 "
               "cr2=0x0000000100800000 rip=0x0000000100001981 -> sig=11\n"
               "[APPREG64] appload exec=/bin/browser pid=26 kind=elf rc=0\n")
    b5a = browser_crash(sig_sig) == ""          # 只有 sigdemo -> 不许当成浏览器崩
    print("  %s B5a 不误停：只有内核 sigdemo 的 fault（pid=21）不许算浏览器崩溃（实测 %r）"
          % ("PASS" if b5a else "FAIL", browser_crash(sig_sig)))
    real = sig_sig + ("[SIG64] fault pid=26 no=14 #PF err=0x0000000000000006 "
                      "cr2=0x000000010000FFF8 rip=0x000000010027BD31 -> sig=11\n")
    got = browser_crash(real)
    b5b = "pid" not in got and "cr2=0x000000010000FFF8" in got and "rip=0x000000010027BD31" in got
    print("  %s B5b 会红：浏览器 pid 真崩时必须取到签名（实测 %r）" % ("PASS" if b5b else "FAIL", got))
    b5c = browser_crash(sig_sig) == ""
    print("  %s B5c 反向对照：同一段日志去掉 pid=26 的 fault 就必须回到空串" % ("PASS" if b5c else "FAIL"))
    ok = b1 and not bad and n_white == 0 and n_ink >= PAGE_INK_MIN and b5a and b5b and b5c
    print("\njs_m3_test --build-only: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="逗号分隔站名")
    ap.add_argument("--max", type=int, default=0, help="只跑前 N 站")
    ap.add_argument("--url", default="", help="临时单站（不写 CSV）")
    ap.add_argument("--build-only", action="store_true")
    args = ap.parse_args()
    if args.build_only:
        return build_only()
    if not os.path.isfile(SYSDISK):
        print("缺 %s（先 bash build64.sh）" % SYSDISK)
        return 2

    if args.url:
        r = run_site("adhoc", args.url.strip(), want_csv=False)
        print("[adhoc] %s" % ({k: r[k] for k in FIELDS if k != "url"},))
        return 0 if r["read"] == "PASS" else 1

    want = [x.strip() for x in args.only.split(",") if x.strip()]
    todo = [s for s in SITES if (not want or s[0] in want)]
    if args.max:
        todo = todo[:args.max]
    print("[m3] 本轮 %d 站（render 等待上限 %d s / 结算 %d s）"
          % (len(todo), RENDER_WAIT_S, SETTLE_S))

    rows = []
    for i, (name, url) in enumerate(todo, 1):
        t = time.time()
        r = run_site(name, url)
        rows.append(r)
        print("[%d/%d] %-10s %5.0fs read=%-4s inter=%-10s http=%-14s %s"
              % (i, len(todo), name, time.time() - t, r["read"], r["inter"],
                 r["http"] or "-", r["note"]))
        save(rows)
        n_q = len([p for p in os.popen('tasklist /FI "IMAGENAME eq qemu-system-x86_64"')
                  .read().splitlines() if "qemu-system-x86_64" in p])
        print("        qemu_after=%d" % n_q)

    n_read = sum(1 for r in rows if r["read"] == "PASS")
    n_inter = sum(1 for r in rows if r["inter"] == "PASS")
    print("\nM3 本轮：可读 %d/%d，可动 %d/%d（写 %s）"
          % (n_read, len(rows), n_inter, len(rows), CSV))
    return 0


if __name__ == "__main__":
    sys.exit(main())
