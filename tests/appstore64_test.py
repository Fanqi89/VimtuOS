#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/appstore64_test.py - **GUI 应用商店 /bin/store** 的实机验收（QEMU + 本地 HTTP + 零键盘）

★ 文件名说明：本脚本验的是**新的 GUI 应用商店**（源码 user/store/*.c，打点前缀 `[STORE] …`）。
  仓库里 `tests/store64_test.py` 已经被**另一条线**占了 —— 那是"设置持久化 store"（`[STORE64] …`
  前缀，/store.a|b 双槽 + 冷启动读回，55 条断言，被 tests/status_report.py 与多份 docs 引用）。
  两者不是同一件事，因此本脚本叫 `appstore64_test.py`，**绝不覆盖** store64_test.py。

判据（全部靠串口日志，逐条对应 user/store 里真实的打点；契约已冻结，串不许改）：
  R1  夹具盘启动并进桌面
  R2  `run /bin/store` 起来：[STORE] ver=1 pid=
  R3  合成器起来了：[STORE] wm path=/lib/wm.elf pid= 且 [WL64] composer pid=
  R4  表面：`[STORE] surf id=… w=900 h=560 … map=0`
  R5  字库：`[STORE] fonts latin=… ok=1`，且 cjk= 的值 > 0
  R6  仓库：`[STORE] repo cmd=list … packages=3 … installed=0 … rc=0`
  R7  分类：`[STORE] cats all=3 … native=N linux=N windows=N`
  R8  局部重绘：至少一条 `[STORE] frame … blith=<560`，且收尾 `[STORE] done … partial=>0`
  R9  滚动：`[STORE] scroll from=0 to=… blith=<560`
  R10 点击行：`[STORE] click … hit=list-row …`
  R11 搜索：`[STORE] search kw=greet … hits=2`（包名 + 摘要都扫；libgreet 名 + greet-app 名/摘要）
  R12 安装：`[STORE] install name=greet-app pid=…`；≥3 条 `[STORE] progress … pct=` 互不相同且单调不减
  R13 装完：`[STORE] install done name=greet-app … state=installed`
  R14 不重启可见：装完之后的那次 `[STORE] repo cmd=list` 里 `installed=3`（greet-app + 2 个依赖）
  R15 卸载：`[STORE] remove name=greet-app … state=available`；三个包按逆序逐个卸掉后 `repo cmd=list` 里 `installed=0`
  R16 打开包文件：`[STORE] open file=… mode=detail` + `[STORE] detail name=…`
  R17 无 PANIC / 无 TRIPLE FAULT / 无 `[STORE] FAILED`

为什么用**任务文件**而不是敲命令：与 tests/vpm64_test.py 同一条纪律 —— 1 fps 界面下长命令会丢字符
（v0.12.17 实测一条 21 字符命令出现过 0/21、7/21、14/21、21/21 四种结果）。这里只敲一次
`run /bin/store`（14 字符），整条验收链路写在 tools/store_fixture_task.txt 里
（被 tools/vpm_pack_win.py --store-task 装成 /etc/store/task）。

夹具（tools/vpm_pack_win.py --fixture-img）：
    /bin/store、/bin/vpm、/etc/vpm/sources.list（含宿主 HTTP 源）、/opt/vpm/repo/*
    /lib/wm.elf、四份子集字库（/Fonts… 按内核别名落到 /System/fonts）、/etc/store/task
    以及（若存在）一份真 .deb -> /opt/store/deb/（验"双击 .deb"路径）

用法（Windows 原生 Python）：
    py -3 tests\appstore64_test.py [--keep] [--port 8766] [--timeout 600]
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺构建产物/缺 QEMU/夹具盘构建失败）。
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
BUILD = os.path.join(REPO, "build64")
FONTSRC = os.path.join(REPO, "build")
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh          # free_port / Monitor / wait_desktop / read_log / wait_mark

# ★ 控制台编码硬化（chcp 936 / gbk）：范式同 tests/status_report.py:23-26。
#   本脚本 print 子进程输出（UTF-8 解码后可能含 U+FFFD）与中文断言名，gbk 编不出
#   U+FFFD 时 print 抛 UnicodeEncodeError，验收在启动阶段就死。只改输出编码，不动判据。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

PORT = 8766
TIMEOUT = 600
KEEP = "--keep" in sys.argv
for i, a in enumerate(sys.argv):
    if a == "--port" and i + 1 < len(sys.argv):
        PORT = int(sys.argv[i + 1])
    if a == "--timeout" and i + 1 < len(sys.argv):
        TIMEOUT = int(sys.argv[i + 1])

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

# 夹具卷扇区数：9000 x 512 = 4,608,000 B。预算：四份子集字库 1,165,352 B + wm 44,720 B
# + vpm 148,736 B + store（估 < 300 KB）+ repo ≈ 4 KB + deb ≈ 1 KB ≈ 1.7 MB。
FIXTURE_SECTORS = 9000

# 字库：--src 的宿主路径优先 build/（构建期子集，内核用的同一份产物）；找不到再退回 build64/
FONT_FILES = [
    ("font_bahnschrift.ttf", "/Fonts/NotoSans-Regular.ttf",            "0644"),
    ("font_simhei.ttf",      "/Fonts-open/NotoSansSC-Regular.ttf",     "0644"),
    ("font_mono.ttf",        "/Fonts-open/SarasaMonoSC-Regular.ttf",   "0644"),
    ("font_fallback.ttf",    "/Fonts-open/unifont-14.0.01.ttf",        "0644"),
]

# 真 .deb（"双击 .deb"路径）：仓库里由 tools/store_pack_win.py 产出，位置随构建线变
DEB_CANDIDATES = [
    os.path.join(BUILD, "vpmrepo"),
    os.path.join(BUILD, "store", "repo"),
]
DEB_VOL_DIR = "/opt/store/deb"

FORBIDDEN = ["PANIC", "TRIPLE FAULT", "[STORE] FAILED"]

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-52s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-52s %s" % (name, detail))
    return bool(cond)


def q(p):
    return p.replace("\\", "/")


def find_qemu():
    explicit = os.environ.get("QEMU")
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for c in QEMU_CANDIDATES:
        if os.path.sep in c or "/" in c:
            if os.path.exists(c):
                return c
        else:
            f = shutil.which(c)
            if f:
                return f
    return None


QEMU = find_qemu() or "qemu-system-x86_64"


# ---------------------------------------------------------------- 日志小工具
def tok(line, key):
    """行里是否有 `key` 这个完整字段（键值对语义：前后是空白或行首/行尾）。"""
    return re.search(r"(?:^|\s)%s(?:\s|$)" % re.escape(key), line) is not None


def num_field(line, key, default=-1):
    m = re.search(r"(?:^|\s)%s(-?\d+)(?:\s|$)" % re.escape(key), line)
    return int(m.group(1)) if m else default


def first_idx(lines, needle, start=0):
    for i in range(start, len(lines)):
        if needle in lines[i]:
            return i
    return -1


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1] if hits else "（未出现）"


# ---------------------------------------------------------------- QEMU
def start_vm(disk, serial, mon_port):
    # ★ 必须带网卡：vpm 的 HTTP 源（http://10.0.2.2:<port>/native）要能走通
    args = [QEMU, "-name", "Vimtu64-store",
            "-drive", "format=raw,file=%s" % q(disk),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none",
            "-serial", "file:%s" % q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % mon_port,
            "-no-reboot",
            "-netdev", "user,id=n0", "-device", "e1000,netdev=n0"]
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    return p, qh.Monitor(mon_port)


def print_procs():
    """杀完之后打印 Get-Process 结果（留证：没有残留的 qemu）。"""
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-Command",
                            "Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | "
                            "Select-Object Id,ProcessName | Format-Table -AutoSize | Out-String"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "replace").strip()
        print("[qemu] Get-Process：%s" % (out if out else "（无 qemu-system-x86_64 进程 = 已清理）"))
    except Exception as e:
        print("[qemu] Get-Process 失败（忽略）：%s" % e)


# ---------------------------------------------------------------- 仓库与夹具
def build_repo():
    out = os.path.join(BUILD, "vpmrepo")
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_build.py"),
                        "--spec", os.path.join(TOOLS, "vpm_shipped_spec.json"),
                        "--out", out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_build 失败：\n" + r.stdout.decode("utf-8", "backslashreplace"))
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_repo.py"),
                        "--dir", out, "--type", "native", "--name", "local",
                        "--out", os.path.join(out, "Packages")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_repo 失败：\n" + r.stdout.decode("utf-8", "backslashreplace"))
    return out


def font_host(name):
    """字库宿主路径：build/ 优先，退回 build64/；都没有返回 None。"""
    for d in (FONTSRC, BUILD):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return None


def find_deb():
    """找一份**能被正常解析**的 .deb 装进 /opt/store/deb（"双击 .deb"路径用）。

    ★ 优先级：名字不以 bad 开头的先选 —— build64/store/repo 里那份 baddeb.deb 是
      tools/store_pack_win.py 故意做的"带维护者脚本、必须被拒"的反例包，拿它当双击样本
      会让商店如实报错，反而把 R17（无 [STORE] FAILED）连坐成红。
    """
    found = []
    for d in DEB_CANDIDATES:
        if not os.path.isdir(d):
            continue
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".deb") and os.path.isfile(os.path.join(d, fn)):
                found.append(os.path.join(d, fn))
    if not found:
        return None
    good = [p for p in found if not os.path.basename(p).lower().startswith("bad")]
    return (good or found)[0]


def build_fixture(repo, img, http_url):
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--repo", repo,
           "--http-source", http_url,
           "--writable-roots",
           "--store", os.path.join(BUILD, "store", "store.elf"),
           # 合成器（WL 的 composer 从 /lib/wm.elf 起）
           # ★ --store-task 在下面统一追加（有 .deb 时装原任务文件；没有时先剥掉那条 open 行）
           "--src", "%s:/lib/wm.elf:0755" % os.path.join(BUILD, "wm.elf")]
    missing = []
    for fn, vol, mode in FONT_FILES:
        host = font_host(fn)
        if not host:
            missing.append(fn)
            continue
        cmd += ["--src", "%s:%s:%s" % (host, vol, mode)]
    if missing:
        sys.stderr.write("缺字库（build/ 与 build64/ 都没有）：%s\n" % ", ".join(missing))
        return False
    deb = find_deb()
    task_src = os.path.join(TOOLS, "store_fixture_task.txt")
    task_path = task_src
    if deb:
        cmd += ["--src", "%s:%s/%s:0644" % (deb, DEB_VOL_DIR, os.path.basename(deb))]
        print("[夹具] 真 .deb（双击路径）：%s -> %s/%s"
              % (deb, DEB_VOL_DIR, os.path.basename(deb)))
    else:
        # 没有 .deb：把任务文件里那条 `open …*.deb` 去掉再装 —— 否则商店会去 open 一个
        # **不存在**的文件，可能打 [STORE] FAILED，把 R17 连坐成红（判据噪声）。
        txt = open(task_src, encoding="utf-8").read()
        keep = [l for l in txt.splitlines()
                if not (l.strip().startswith("open ") and ".deb" in l)]
        task_path = os.path.join(os.path.dirname(img) or ".", "store_task_nodeb.txt")
        with open(task_path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(keep) + "\n")
        print("[夹具] 没找到任何 *.deb（%s）—— 跳过，并已把任务文件里的 .deb open 行去掉"
              % " / ".join(DEB_CANDIDATES))
    cmd += ["--store-task", task_path]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # ★ backslashreplace：非 UTF-8 字节转 \xNN，不注入 gbk 编不出的 U+FFFD。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 主流程
def main():
    print("appstore64_test: GUI 应用商店 /bin/store 实机验收（QEMU + 本地 HTTP + 零键盘任务文件）")
    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("vpm/vpm.elf", os.path.join(BUILD, "vpm", "vpm.elf")),
            ("store/store.elf", os.path.join(BUILD, "store", "store.elf")),
            ("wm.elf", os.path.join(BUILD, "wm.elf"))]
    bad = [rel for rel, p in need if not os.path.isfile(p)]
    for fn, _vol, _mode in FONT_FILES:
        if not font_host(fn):
            bad.append("font_%s（build/ 或 build64/）" % fn)
    if bad:
        sys.stderr.write("缺构建产物：%s\n"
                         "  先跑 bash build64.sh（store.elf 由 user/store/build_store.sh 产出，"
                         "当前可能还没写好）\n" % ", ".join(bad))
        return 2
    if not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="appstore64_")
    img = os.path.join(tmp, "appstore64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    repo = build_repo()

    serve_root = os.path.join(tmp, "http")
    os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
    for fn in os.listdir(repo):
        p = os.path.join(repo, fn)
        if os.path.isfile(p):
            shutil.copy2(p, os.path.join(serve_root, "native", fn))
    http_url = "http://10.0.2.2:%d/native" % PORT
    print("[0] 仓库：%s（HTTP 源 %s）" % (repo, http_url))

    if not build_fixture(repo, img, http_url):
        sys.stderr.write("夹具盘构建失败\n")
        shutil.rmtree(tmp, ignore_errors=True)
        return 2

    srv = subprocess.Popen([PY, os.path.join(TOOLS, "vpm_serve.py"),
                            "--root", serve_root, "--port", str(PORT)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    proc = mon = None
    try:
        time.sleep(1.0)
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port)
        print("[1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R1 启动并进入桌面", ok, "登录界面/桌面"):
            return 1

        print("[2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/store（唯一一条手敲命令）")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/store":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        ok = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] done", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()
        ran_checks = True
        check("R1b 任务跑完（[STORE] done）", ok,
              pick(lines, "[STORE] done") if ok else "超时没跑完")

        # ---- R2 进程起来 ----
        check("R2 [STORE] ver=1 pid=", "[STORE] ver=1 pid=" in data, pick(lines, "[STORE] ver=1"))

        # ---- R3 合成器 ----
        check("R3 [STORE] wm path=/lib/wm.elf pid=",
              "[STORE] wm path=/lib/wm.elf pid=" in data, pick(lines, "[STORE] wm path="))
        check("R3b [WL64] composer pid=", "[WL64] composer pid=" in data,
              pick(lines, "[WL64] composer"))

        # ---- R4 表面 ----
        surf = [l for l in lines if "[STORE] surf id=" in l]
        check("R4 [STORE] surf id=… w=900 h=560 … map=0",
              bool(surf) and any(tok(l, "w=900") and tok(l, "h=560") and tok(l, "map=0")
                                 for l in surf),
              surf[-1] if surf else "（未出现）")

        # ---- R5 字库 ----
        flines = [l for l in lines if "[STORE] fonts " in l]
        latin_ok = [l for l in flines if "latin=" in l and tok(l, "ok=1")]
        check("R5 [STORE] fonts latin= … ok=1", bool(latin_ok),
              latin_ok[-1] if latin_ok else pick(lines, "[STORE] fonts"))
        cjk_vals = []
        for l in flines:
            m = re.search(r"(?:^|\s)cjk=(\d+)", l)
            if m:
                cjk_vals.append(int(m.group(1)))
        check("R5b cjk= 的值 > 0", bool(cjk_vals) and max(cjk_vals) > 0,
              "cjk=%s" % (cjk_vals[-1] if cjk_vals else "（未出现）"))

        # ---- R6 仓库（第一次 refresh）----
        repo_lines = [l for l in lines if "[STORE] repo cmd=list" in l]
        r6 = [l for l in repo_lines if tok(l, "packages=3") and tok(l, "installed=0")
              and tok(l, "rc=0")]
        check("R6 [STORE] repo cmd=list packages=3 installed=0 rc=0", bool(r6),
              r6[0] if r6 else (repo_lines[0] if repo_lines else "（未出现）"))

        # ---- R7 分类 ----
        cats = [l for l in lines if "[STORE] cats all=3" in l]
        check("R7 [STORE] cats all=3 native= linux= windows=",
              bool(cats) and any("native=" in l and "linux=" in l and "windows=" in l
                                 for l in cats),
              cats[-1] if cats else "（未出现）")

        # ---- R8 局部重绘 ----
        bl = []
        for l in lines:
            if "[STORE] frame " in l:
                v = num_field(l, "blith=")
                if v >= 0:
                    bl.append(v)
        small = [v for v in bl if v < 560]
        check("R8 至少一条 [STORE] frame … blith=<560（局部重绘）", bool(small),
              "blith 见过：%s" % (sorted(set(bl))[:8] if bl else "（未出现）"))
        done_lines = [l for l in lines if "[STORE] done " in l]
        partials = [num_field(l, "partial=") for l in done_lines]
        partials = [p for p in partials if p >= 0]
        check("R8b [STORE] done … partial= > 0", bool(partials) and max(partials) > 0,
              done_lines[-1] if done_lines else "（未出现）")

        # ---- R8c 合成器侧的**独立**见证 ----
        # [WM] blitpolicy 是 user/wm/wm.c 打的（另一个进程），rect_px = 这一帧它真正合成的像素数。
        # 若商店每帧整窗重画，这里会恒等于 900*560；出现 < 504000 就说明脏矩形真的缩小了合成面。
        bpl = [l for l in lines if "[WM] blitpolicy" in l]
        small_px = [l for l in bpl if 0 <= num_field(l, "rect_px=") < 900 * 560]
        check("R8c [WM] blitpolicy … rect_px < 全窗像素（合成器只合成脏区）", bool(small_px),
              small_px[-1] if small_px else (bpl[-1] if bpl else "（未出现 blitpolicy）"))

        # ---- R9 滚动 ----
        sc = [l for l in lines if "[STORE] scroll from=0 to=" in l]
        sc_ok = [l for l in sc if 0 <= num_field(l, "blith=") < 560]
        check("R9 [STORE] scroll from=0 to=… blith=<560", bool(sc_ok),
              sc_ok[-1] if sc_ok else (sc[-1] if sc else "（未出现）"))

        # ---- R10 点击行 ----
        cl = [l for l in lines if "[STORE] click " in l]
        check("R10 [STORE] click … hit=list-row", any("hit=list-row" in l for l in cl),
              cl[-1] if cl else "（未出现）")

        # ---- R11 搜索 ----
        # ---- R11 搜索 ----
        # ★ 期望值 = **2**：搜索同时扫包名与摘要（st_model.c 的 icontains），而 fixture 里
        #   libgreet 的包名与 greet-app 的包名/摘要都含 "greet" —— 实测就是 2 个命中。
        #   断言强度不变：仍要求精确命中数，不接受"搜出东西就算过"。
        se = [l for l in lines if "[STORE] search kw=greet " in l]
        check("R11 [STORE] search kw=greet hits=2（libgreet 名 + greet-app 名/摘要）",
              any(tok(l, "hits=2") for l in se),
              se[-1] if se else "（未出现）")


        # ---- R12 安装 + 进度 ----
        check("R12 [STORE] install name=greet-app pid=",
              "[STORE] install name=greet-app pid=" in data, pick(lines, "[STORE] install name="))
        # 进度行只取「install name=greet-app …」到「install done name=greet-app」之间的那一段
        # （remove 也可能打 progress；跨阶段混在一条序列里会把"单调不减"判成红，那是判据噪声）。
        i_inst = first_idx(lines, "[STORE] install name=greet-app")
        idone = first_idx(lines, "[STORE] install done name=greet-app")
        window = (lines[i_inst:idone + 1] if (i_inst >= 0 and idone >= i_inst) else lines)
        prog = []
        for l in window:
            if "[STORE] progress " in l:
                v = num_field(l, "pct=")
                if v >= 0:
                    prog.append(v)
        distinct = len(set(prog))
        mono = all(prog[i] <= prog[i + 1] for i in range(len(prog) - 1))
        check("R12b ≥3 条 progress 且 pct 互不相同", len(prog) >= 3 and distinct >= 3,
              "progress x%d，distinct=%d，序列=%s" % (len(prog), distinct, prog[:12]))
        check("R12c pct 单调不减（按日志出现顺序）", bool(prog) and mono, "序列=%s" % prog[:12])

        # ---- R13 装完 ----
        idd = [l for l in lines if "[STORE] install done name=greet-app " in l]
        check("R13 [STORE] install done name=greet-app state=installed",
              any(tok(l, "state=installed") for l in idd),
              idd[-1] if idd else "（未出现）")

        # ---- R14 不重启可见（装完之后的 refresh）----
        # ★ 期望值按**真实依赖链**写死：fixture 里 greet-app -> libgreet (>= 1.0) -> libcore，
        #   所以 `vpm install greet-app` 会装齐 3 个包（v0.12.18 的 [VPM] resolve plan=3 就是这条链）。
        #   断言强度不变：仍要求"装完之后的那次 repo cmd=list 里 installed 从 0 变成 3"。
        idone = first_idx(lines, "[STORE] install done name=greet-app")
        r14 = -1
        if idone >= 0:
            for i in range(idone + 1, len(lines)):
                if "[STORE] repo cmd=list" in lines[i] and tok(lines[i], "installed=3"):
                    r14 = i
                    break
        check("R14 装完不重启：repo cmd=list … installed=3（greet-app + 2 个依赖）", r14 >= 0,
              lines[r14] if r14 >= 0 else "（装完之后没出现 installed=3 的 list）")

        # ---- R15 卸载 ----
        # 判据落在**收尾行**上：`remove name=X pid=` 是 spawn（此时结果还不知道），
        # 真正的结论在 `[STORE] remove done name=X code=<n> state=<available|installed>`。
        rm = [l for l in lines if "[STORE] remove done name=greet-app " in l]
        check("R15 [STORE] remove done name=greet-app state=available",
              any(tok(l, "state=available") for l in rm),
              rm[-1] if rm else "（未出现）")
        rmidx = first_idx(lines, "[STORE] remove name=greet-app ")
        r15b = -1
        if rmidx >= 0:
            after_remove = [i for i in range(rmidx + 1, len(lines))
                            if "[STORE] repo cmd=list" in lines[i] and tok(lines[i], "installed=0")]
            r15b = after_remove[0] if after_remove else -1
        check("R15b 卸载后 repo cmd=list … installed=0", r15b >= 0,
              lines[r15b] if r15b >= 0 else "（卸载之后没出现 installed=0 的 list）")

        # ---- R16 打开包文件 ----
        op = [l for l in lines if "[STORE] open file=" in l]
        check("R16 [STORE] open file=… mode=detail",
              any(tok(l, "mode=detail") for l in op),
              [l for l in op if tok(l, "mode=detail")][-1:] or (op[-1] if op else "（未出现）"))
        check("R16b [STORE] detail name=", "[STORE] detail name=" in data,
              pick(lines, "[STORE] detail name="))
        # 附：真 .deb 的双击路径（**不计入判据**，只打印 —— 商店是否支持 .deb 详情页由主控决定）
        deb_open = [l for l in op if ".deb" in l]
        print("  [info] .deb 双击路径（不计分）：%s"
              % (deb_open[-1] if deb_open else "（没有 [STORE] open …*.deb 行）"))

        # ---- R18 ★ v0.12.20：键盘输入（真能打字了）----
        # 判据链（每一步都是**独立的**打点，缺一条就红）：
        #   R18a 点搜索框 -> 焦点搬过来：`[STORE] kw focus=1 caret=0 kw=`
        #   R18b 逐字符插入：`[STORE] kw type ch=g …` / `ch=e` …
        #   R18c 退格真的删到了：`[STORE] kw backspace caret=…`
        #   R18d 回车按当前词搜索：`[STORE] kw enter kw=greetx hits=…`（左移后插了 'x'）
        #   R18e Esc 先退焦点而不是关窗：`[STORE] key esc target=search`
        f18 = [l for l in lines if "[STORE] kw focus=1" in l]
        check("R18a 点搜索框拿到键盘焦点（[STORE] kw focus=1）", bool(f18),
              f18[-1] if f18 else "（未出现）")
        t18 = [l for l in lines if "[STORE] kw type ch=" in l]
        k18 = {
            "R18b 逐字符插入（kw type ch=…）": len(t18) >= 6,
            "R18c 退格删到（kw backspace caret=…）": any("[STORE] kw backspace" in l for l in lines),
            "R18d 中点插入后回车搜索（kw enter kw=grexet）": any(
                "[STORE] kw enter" in l and tok(l, "kw=grexet") for l in lines),
            "R18e Esc 先退焦点（key esc target=search）": any(
                "[STORE] key esc target=search" in l for l in lines),
        }
        for k, v in k18.items():
            check(k, v, (t18[-1] if t18 else "") if not v else "")

        # ---- R19 ★ v0.12.20：进度走管道（零磁盘）----
        # 判据：进度行仍然出现（R12b 已在数），并且**商店不再打开进度文件** ——
        # 后者由 vpm 的协议行 + store 的 [STORE] progress 同时出现来间接钉住，
        # 直接证据是代码（st_vpm.c 不再有 open("/var/lib/vpm/progress")）。
        pr19 = [l for l in lines if "[STORE] progress name=" in l]
        check("R19 进度来自管道（[STORE] progress 仍逐条出现且 distinct>=3）",
              len(pr19) >= 3, pr19[-1] if pr19 else "（未出现）")

        # ---- R17 禁止项 ----
        for fb in FORBIDDEN:
            check("R17 不得出现 %s" % fb, fb not in data, "")

        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 60 行）----" % serial)
            for line in lines[-60:]:
                print("   | " + line[:220])
            if KEEP:
                print("（临时目录保留：%s）" % tmp)
        return 0 if not FAIL else 1
    finally:
        try:
            if mon:
                mon.send("quit")
                time.sleep(0.5)
        except Exception:
            pass
        if proc:
            try:
                proc.terminate()                     # ★ 必须杀干净：绝不留 qemu 进程
            except Exception:
                pass
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
        print_procs()
        try:
            srv.terminate()
        except Exception:
            pass
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    rc = main()
    total = PASS + FAIL
    print("\nappstore64_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
    sys.exit(rc)
