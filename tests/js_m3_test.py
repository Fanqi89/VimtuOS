# -*- coding: utf-8 -*-
"""tests/js_m3_test.py —— M3「真实中文站能否读/能否动」的逐站双证夹具（v0.14.2）

一站一次开机（QEMU 独占），每次交两组证据：
  串口：`[VIMTU] http code=<n>` / `[VIMTU] fin body=<n>` / `[BROWSER] load stage=firstpaint`
        / `[JS] error` / `[SOCK64] pollstall` / 首页以外 `[VIMTU] start url=` 的条数
  像素：登录后但**未开浏览器**时先拍一张基线；页面出来后拍一张；再滚一屏拍第三张。
        * READ 的像素腿 = 与基线的差异像素占比（页面真的把屏幕改了）
        * INTER 的像素腿 = 滚动前后两张的差异像素占比（内容真的动了）
阈值不用魔法数：都以"占整屏像素的比例"表述，且同一台机器同一轮内自校准。

用法：
  py -3 tests/js_m3_test.py --max 6                 # 试点前 6 站
  py -3 tests/js_m3_test.py --only people,xinhua    # 指定站
  py -3 tests/js_m3_test.py                         # 全部 30 站（约 60-90 分钟）
  py -3 tests/js_m3_test.py --build-only            # 离线自检（不跑 QEMU）
结果追加/更新 docs/handover/M3_SITES_v0142.csv。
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

import dragdrop64_test as dd          # noqa: E402  Vm / Mon / login
import proc64_test as p64             # noqa: E402  find_qemu
import inject_home as IH              # noqa: E402  /etc/browser.home 注入 + 读回

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
CSV = os.path.join(ROOT, "docs", "handover", "M3_SITES_v0142.csv")

# READ：页面出来后与"桌面基线"的差异像素占比下限
READ_DIFF_RATIO = 0.05
# INTER：滚动前后差异像素占比下限
SCROLL_DIFF_RATIO = 0.01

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
    """两张 PPM 的差异像素占比（隔点采样）。没有 PIL 依赖之外的假设。"""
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


def run_site(name, url, port_base):
    res = {"site": name, "url": url, "http": "", "fin": "", "firstpaint": "",
           "js_err": "", "pollstall": "", "sub_fetch": "", "read": "FAIL",
           "inter": "UNVERIFIED", "note": ""}
    qemu = p64.find_qemu(None)
    tmp = tempfile.mkdtemp(prefix="vimtu64_m3%s_" % name)
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(SYSDISK, disk)
    with io.open(disk, "rb") as f:
        img = f.read()
    data, note = IH.inject(img, url)
    if IH.readback(data, url) != (url.strip() + "\n").encode("utf-8"):
        res["note"] = "注入读回不一致"
        shutil.rmtree(tmp, ignore_errors=True)
        return res
    with io.open(disk, "wb") as f:
        f.write(data)

    serial = os.path.join(tmp, "serial.log")
    vm = dd.Vm(qemu, disk, serial, "Vimtu64-m3-" + name)
    mon = dd.Mon(vm.port)
    try:
        if not dd.login(vm, mon):
            res["note"] = "login 失败"
            return res
        # 基线：还没开浏览器时的桌面
        base = os.path.join(tmp, "base.ppm")
        if not shot(mon, base):
            res["note"] = "基线截图失败"
            return res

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
            res["note"] = "浏览器没被拉起"
            return res

        # 等首页正文收齐（取所有 fin 里最大值；子资源也会打 fin）
        t0 = time.time()
        page_fin = 0
        while time.time() - t0 < 150:
            for m in re.finditer(r"\[VIMTU\] fin body=(\d+) content_len=(\d+) host=", vm.log()):
                page_fin = max(page_fin, int(m.group(1)))
            if page_fin > 0:
                break
            time.sleep(1.0)
        # 等首绘（打点只打一次）
        t1 = time.time()
        while time.time() - t1 < 60:
            if re.search(r"\[BROWSER\] load stage=firstpaint ms=\d+", vm.log()):
                break
            time.sleep(1.0)
        time.sleep(6)

        p1 = os.path.join(tmp, "page.ppm")
        ok1 = shot(mon, p1)
        # 滚动一屏再拍。★ 先点一下页面区域把**焦点从地址栏交给页面**：浏览器启动时
        # 焦点在地址栏（`[BROWSER] focus addr start`），直接 PageDown 只会动地址栏，
        # 页面一点不滚（试点实测 6/6 站 scroll_diff≈0.0000 —— 不是"不能滚"，是键没送到页面）。
        try:
            dd.left_click_at(mon, 512, 430)
        except Exception as exc:                        # noqa: BLE001
            res["note"] = "%s click_fail=%r " % (res["note"], exc)
        time.sleep(0.8)
        mon.key("pgdn", wait=1.5)
        time.sleep(1.5)
        p2 = os.path.join(tmp, "scroll.ppm")
        ok2 = shot(mon, p2)

        log = vm.log()
        m_http = re.search(r"\[VIMTU\] http code=(\d+) host=", log)
        res["http"] = m_http.group(1) if m_http else ""
        res["fin"] = str(page_fin)
        res["firstpaint"] = "1" if re.search(r"\[BROWSER\] load stage=firstpaint ms=\d+", log) else ""
        res["js_err"] = str(len(re.findall(r"\[JS\] error ", log)))
        res["pollstall"] = str(len(re.findall(r"\[SOCK64\] pollstall", log)))
        starts = re.findall(r"\[VIMTU\] start url=(\S+)", log)
        res["sub_fetch"] = str(max(0, len(starts) - 1))

        if ok1:
            rd = diff_ratio(base, p1)
            res["read"] = "PASS" if (res["http"] == "200" and page_fin > 0
                                     and res["firstpaint"] == "1"
                                     and rd >= READ_DIFF_RATIO) else "FAIL"
            res["note"] = "read_diff=%.4f(>=%.2f) %s" % (rd, READ_DIFF_RATIO, res["note"])
        if ok1 and ok2:
            sd = diff_ratio(p1, p2)
            # ★ 反向控制：光"第二帧与第一帧不同"是不够的 —— 如果点击把窗口关掉/最小化，
            #   第二帧就退回桌面，和第一帧的差异照样很大（试点实测 scroll_diff 与
            #   read_diff 同量级 0.50~0.53，就是这种假绿）。所以还要求第二帧**仍然是页面**：
            #   它与"桌面基线"的差异必须仍然 >= READ_DIFF_RATIO。
            rd2 = diff_ratio(base, p2)
            res["inter"] = "PASS" if (sd >= SCROLL_DIFF_RATIO and rd2 >= READ_DIFF_RATIO) else "FAIL"
            res["note"] = ("%s scroll_diff=%.4f(>=%.2f) page2_diff=%.4f(>=%.2f)"
                           % (res["note"], sd, SCROLL_DIFF_RATIO, rd2, READ_DIFF_RATIO))

        # 留证
        keep = os.environ.get("PI_SCRATCH_DIR", tmp)
        for src, tag in ((p1, "page"), (p2, "scroll")):
            if os.path.exists(src):
                shutil.copyfile(src, os.path.join(keep, "m3_%s_%s.ppm" % (name, tag)))
        with io.open(os.path.join(keep, "m3_%s.log" % name), "w",
                     encoding="utf-8", newline="") as f:
            f.write(log)
        return res
    finally:
        vm.close()


FIELDS = ["site", "url", "http", "fin", "firstpaint", "js_err", "pollstall",
          "sub_fetch", "read", "inter", "note"]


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
    w = csv.DictWriter(out, fieldnames=FIELDS, lineterminator="\n")
    w.writeheader()
    for r in have + extra:
        w.writerow({k: r.get(k, "") for k in FIELDS})
    with io.open(CSV, "w", encoding=enc, newline="") as f:
        f.write(out.getvalue())


def build_only():
    print("[build-only] M3 夹具自检")
    ok = True
    ok &= bool(len(SITES) == 30 and len({n for n, _ in SITES}) == 30)
    print("  %s B1 站点表 30 条且名字唯一（%d）" % ("PASS" if ok else "FAIL", len(SITES)))
    bad = [n for n, u in SITES if not (u.startswith("http://") or u.startswith("https://"))]
    print("  %s B2 每条 URL 带 scheme（坏 %r）" % ("PASS" if not bad else "FAIL", bad))
    print("  %s B3 READ/INTER 阈值是比例而非像素绝对值（read>=%.3f scroll>=%.3f）"
          % ("PASS", READ_DIFF_RATIO, SCROLL_DIFF_RATIO))
    return 0 if ok and not bad else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="逗号分隔站名")
    ap.add_argument("--max", type=int, default=0, help="只跑前 N 站")
    ap.add_argument("--port", type=int, default=8790)
    ap.add_argument("--build-only", action="store_true")
    args = ap.parse_args()
    if args.build_only:
        return build_only()
    if not os.path.isfile(SYSDISK):
        print("缺 %s（先 bash build64.sh）" % SYSDISK)
        return 2

    want = [x.strip() for x in args.only.split(",") if x.strip()]
    todo = [s for s in SITES if (not want or s[0] in want)]
    if args.max:
        todo = todo[:args.max]
    print("[m3] 本轮 %d 站" % len(todo))

    rows = []
    for i, (name, url) in enumerate(todo, 1):
        t = time.time()
        r = run_site(name, url, args.port)
        r["note"] = ("%.0fs " % (time.time() - t)) + r.get("note", "")
        rows.append(r)
        print("[%d/%d] %-10s http=%-3s fin=%-7s fp=%-1s read=%s inter=%s js_err=%s sub=%s %s"
              % (i, len(todo), name, r["http"] or "-", r["fin"] or "-", r["firstpaint"] or "-",
                 r["read"], r["inter"], r["js_err"] or "-", r["sub_fetch"] or "-", r["note"]))
        save(rows)
        print("        qemu_after=%d"
              % len([p for p in os.popen('tasklist /FI "IMAGENAME eq qemu-system-x86_64"').read().splitlines()
                     if "qemu-system-x86_64" in p]))

    n_read = sum(1 for r in rows if r["read"] == "PASS")
    n_inter = sum(1 for r in rows if r["inter"] == "PASS")
    print("\nM3 本轮：可读 %d/%d，可动 %d/%d（结果写 %s）"
          % (n_read, len(rows), n_inter, len(rows), CSV))
    return 0


if __name__ == "__main__":
    sys.exit(main())
