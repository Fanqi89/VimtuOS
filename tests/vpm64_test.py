#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/vpm64_test.py - vpm 的**实机**验收（QEMU + 本地 HTTP 服务器 + 零键盘）

判据（全部靠串口日志，逐条对应 user/vpm 里真实的打点）：
  R1  夹具盘启动并进桌面
  R2  `run /bin/vpm` 起来（[VPM] task start path=/etc/vpm/task）
  R3  两个源都拉到索引（本地 file:// + 宿主 HTTP）：[VPM] update ok sources=2
  R4  HTTP 源真的被走了：http get url=http://10.0.2.2:<port>/native/Packages code=200
  R5  依赖闭包 + 拓扑序：[VPM] resolve plan=3 order=libcore,libgreet,greet-app
  R6  三个包按序装齐：install ok ×3 + install all ok plan=3
  R7  落盘逐文件打点 + verify done files=6 bad=0
  R8  反向依赖被拒：remove FAILED name=libcore reason=reverse-deps
  R9  逆序卸载全清：remove ok ×3 + 最后 list installed=0
  R10 任务收尾：task done … fail=0
  R11 无 PANIC / 无 TRIPLE FAULT

为什么用**任务文件**而不是敲命令：v0.12.17 的教训 —— 1 fps 界面下同一条 21 字符命令实测
  出现过 0/21、7/21、14/21、21/21 四种结果。这里只敲一次 `run /bin/vpm`（12 字符），
  整条链路写在 tools/vpm_fixture_task.txt 里。

用法：
    py -3 tests/vpm64_test.py [--keep] [--port 8765] [--timeout 420]
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺夹具/缺 QEMU）。
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

# ★ 控制台编码硬化（中文 Windows = chcp 936 / gbk）：本脚本会把子进程输出（UTF-8 解码后可能
#   含 U+FFFD）和中文断言名打到 stdout。gbk 编不出 U+FFFD/⇒/⑪ 这类字符时 print 会抛
#   UnicodeEncodeError，整条验收在**启动阶段**就死，一条断言都跑不到。范式同
#   tests/status_report.py:23-26 —— 只改输出编码，不动任何判据。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
BUILD = os.path.join(REPO, "build64")
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh          # free_port / Monitor / wait_desktop / read_log

PORT = 8765
TIMEOUT = 420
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

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-48s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-48s %s" % (name, detail))
    return cond


def q(p):
    return p.replace("\\", "/")


def start_vm(disk, serial, mon_port):
    args = [QEMU, "-name", "Vimtu64-vpm",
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


def build_fixture(repo, img, http_url):
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_pack_win.py"),
                        "--fixture-img", img,
                        "--fresh-vol", "3200",
                        "--system", os.path.join(BUILD, "system.img"),
                        "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
                        "--repo", repo,
                        "--http-source", http_url,
                        "--task", os.path.join(TOOLS, "vpm_fixture_task.txt"),
                        "--writable-roots"],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # ★ errors="backslashreplace"（不是 "replace"）：子进程输出里的非 UTF-8 字节被转成
    #   \xNN 转义，不再注入 U+FFFD —— 从源头保证 stdout 里不会出现 gbk 编不出的字符。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


def main():
    print("vpm64_test: 实机验收（QEMU + 本地 HTTP + 零键盘任务文件）")
    for need in ("system.img", os.path.join("vpm", "vpm.elf")):
        if not os.path.isfile(os.path.join(BUILD, need)):
            sys.stderr.write("缺 build64/%s —— 先跑 bash build64.sh\n" % need)
            return 2
    if not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="vpm64_")
    img = os.path.join(tmp, "vpm64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    repo = build_repo()

    serve_root = os.path.join(tmp, "http")
    os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
    for fn in os.listdir(repo):
        p = os.path.join(repo, fn)
        if os.path.isfile(p):
            shutil.copy2(p, os.path.join(serve_root, "native", fn))
    http_url = "http://10.0.2.2:%d/native" % PORT

    if not build_fixture(repo, img, http_url):
        sys.stderr.write("夹具盘构建失败\n")
        return 2

    srv = subprocess.Popen([PY, os.path.join(TOOLS, "vpm_serve.py"),
                            "--root", serve_root, "--port", str(PORT)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    proc = mon = None
    try:
        time.sleep(1.0)
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port)
        print("[1] 启动夹具盘 …")
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R1 启动并进入桌面", ok, "登录界面/桌面"):
            return 1

        print("[2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/vpm")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/vpm":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        ok = qh.wait_mark(lambda: qh.read_log(serial), "[VPM] task done", TIMEOUT, proc)
        data = qh.read_log(serial)
        check("R2 任务跑完（task done）", ok,
              [l for l in data.splitlines() if "task done" in l][-1:] if ok else "超时没跑完")
        check("R2b task start 出现", "[VPM] task start path=/etc/vpm/task" in data, "")
        check("R3 两个源都拉到索引", "[VPM] update ok sources=2" in data,
              [l for l in data.splitlines() if "update ok" in l][-1:])
        check("R4 HTTP 源真的被走",
              ("http get url=%s/Packages" % http_url) in data and "code=200" in data,
              [l for l in data.splitlines() if "http get" in l][-1:])
        check("R5 依赖闭包与拓扑序",
              "[VPM] resolve plan=3 order=libcore,libgreet,greet-app" in data,
              [l for l in data.splitlines() if "resolve plan=" in l][-1:])
        check("R6 三个包装齐",
              data.count("[VPM] install ok name=") >= 3 and "install all ok plan=3" in data,
              "install ok x%d" % data.count("[VPM] install ok name="))
        check("R7 落盘逐文件打点", "install file path=/bin/greet-app" in data, "")
        check("R7b verify 全绿", "verify done files=6 bad=0" in data,
              [l for l in data.splitlines() if "verify done" in l][-1:])
        check("R8 反向依赖被拒", "remove FAILED name=libcore reason=reverse-deps" in data,
              [l for l in data.splitlines() if "reverse-deps" in l][-1:])
        check("R9 逆序卸载全清", data.count("[VPM] remove ok name=") >= 3,
              "remove ok x%d" % data.count("[VPM] remove ok name="))
        check("R9b 最后 installed=0", "list ok available=3 installed=0" in data,
              [l for l in data.splitlines() if "list ok" in l][-1:])
        done = [l for l in data.splitlines() if "task done" in l]
        check("R10 任务零失败（且恰好 1 条预期失败）",
              bool(done) and "fail=0" in done[-1] and "expect_fail=1" in done[-1],
              done[-1:] if done else "没有 task done 行")
        check("R11 无 PANIC", "PANIC" not in data and "TRIPLE FAULT" not in data, "")
    finally:
        try:
            if mon:
                mon.send("quit")
                time.sleep(0.5)
        except Exception:
            pass
        if proc:
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
        srv.terminate()
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
        if KEEP:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    total = PASS + FAIL
    print("\nvpm64_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
