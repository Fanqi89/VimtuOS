"""tests/flock64_test.py - ★ v0.12.20：文件锁（flock(73) + fcntl 记录锁）的**跨进程**验收

判据来源（两条独立证据，缺一条不许说"绿"）：
  ① 内核侧：`[FLOCK64] selftest PASS`（只验**记账**：找锁 / 冲突判定 / 槽满边界）
  ② ring3 侧：`vpm lockprobe` 的 6 条跨进程证据（fork 出来的子进程真的被挡住、
              父进程放锁后子进程才拿到、子进程带锁退出后父进程立刻能拿到、
              fcntl 的 F_SETLK/F_GETLK 报出对方的 pid）

为什么不用 QEMU sendkey 反复敲命令：1 fps 界面下同一条命令实测出现过 0/21、7/21、14/21、
21/21 四种结果（v0.12.17 的教训）。所以链路写成文件：卷里的 `/etc/vpm/task` 只有一行
`lockprobe`，`run /bin/vpm`（13 个字符）就能把整条链路跑完。

用法：
  py -3 tests\\flock64_test.py [--keep] [--timeout 600]
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺产物/缺 QEMU/夹具失败）。
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build64")
TOOLS = os.path.join(ROOT, "tools")
TESTS = os.path.join(ROOT, "tests")

sys.path.insert(0, TESTS)
import qemuhelp as qh          # noqa: E402  free_port / Monitor / wait_desktop / read_log / wait_mark

# ★ 控制台编码硬化（chcp 936 / gbk）：见 tests/status_report.py:23-26 的同一范式。
#   本脚本 print 子进程输出（UTF-8 解码后可能含 U+FFFD）与中文断言名，gbk 编不出
#   U+FFFD 时 print 抛 UnicodeEncodeError，验收在启动阶段就死。只改输出编码，不动判据。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

PY = sys.executable or "py"
KEEP = "--keep" in sys.argv
TIMEOUT = 600
for _i, _a in enumerate(sys.argv):
    if _a == "--timeout" and _i + 1 < len(sys.argv):
        try:
            TIMEOUT = int(sys.argv[_i + 1])
        except ValueError:
            pass

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

FAIL = []
TOTAL = [0]


def check(name, ok, evidence=""):
    TOTAL[0] += 1
    print(("PASS " if ok else "FAIL ") + name + ("   " + evidence if evidence else ""))
    if not ok:
        FAIL.append(name)
    return ok


def find_qemu():
    explicit = os.environ.get("QEMU")
    if explicit and os.path.isfile(explicit):
        return explicit
    for c in QEMU_CANDIDATES:
        if os.path.isfile(c):
            return c
        if os.sep not in c:
            w = shutil.which(c)
            if w:
                return w
    return None


QEMU = find_qemu() or "qemu-system-x86_64"


def q(p):
    return '"%s"' % p if " " in p else p


def start_vm(disk, serial, mon_port):
    args = [QEMU, "-name", "Vimtu64-flock",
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


def tok(line, t):
    return (" " + t) in (" " + line.replace("\t", " "))


def pick(lines, needle):
    for l in lines:
        if needle in l:
            return l
    return ""


def first_idx(lines, needle):
    for i, l in enumerate(lines):
        if needle in l:
            return i
    return -1


# ---------------------------------------------------------------- 夹具
FIXTURE_SECTORS = 8192


def build_repo():
    """造一份最小 vpm 仓库（vpm_pack_win.py 要 --repo；这一轮不装包，只用它满足参数）。"""
    out = os.path.join(BUILD, "vpmrepo")
    if os.path.isdir(out) and os.path.isfile(os.path.join(out, "Packages")):
        return out                                   # build64.sh 已经造过：直接用
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_build.py"),
                        "--spec", os.path.join(TOOLS, "vpm_shipped_spec.json"),
                        "--out", out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_build 失败：\n" + r.stdout.decode("utf-8", "replace"))
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_repo.py"),
                        "--dir", out, "--type", "native", "--name", "local",
                        "--out", os.path.join(out, "Packages")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_repo 失败：\n" + r.stdout.decode("utf-8", "replace"))
    return out


def build_fixture(img):
    """造一份最小夹具卷：系统卷 + /bin/vpm + /etc/vpm/task（只有一行 lockprobe）。"""
    task = os.path.join(os.path.dirname(img) or ".", "flock_task.txt")
    with open(task, "w", encoding="utf-8", newline="\n") as f:
        f.write("lockprobe\n")
    repo = build_repo()
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--repo", repo,
           "--task", task]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # ★ backslashreplace：非 UTF-8 字节转 \xNN，不注入 gbk 编不出的 U+FFFD。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 主流程
def main():
    print("flock64_test: 文件锁（flock 73 / fcntl 记录锁）的跨进程验收 —— QEMU + 任务文件")
    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("vpm/vpm.elf", os.path.join(BUILD, "vpm", "vpm.elf"))]
    missing = [n for n, p in need if not os.path.isfile(p)]
    if missing:
        sys.stderr.write("缺构建产物：%s\n（先跑 bash build64.sh）\n" % ", ".join(missing))
        return 2
    if not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="flock64_")
    img = os.path.join(tmp, "flock64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    if not build_fixture(img):
        sys.stderr.write("夹具盘构建失败\n")
        shutil.rmtree(tmp, ignore_errors=True)
        return 2

    proc = mon = None
    try:
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port)
        print("[1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R0 启动并进入桌面", ok, "登录界面/桌面"):
            return 1

        # ★ 唯一一条手敲命令（13 个字符）：终端 -> run /bin/vpm
        print("[2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/vpm")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/vpm":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        ok = qh.wait_mark(lambda: qh.read_log(serial), "[LOCKPROBE] done", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()
        check("R1 lockprobe 跑完（[LOCKPROBE] done）", ok,
              pick(lines, "[LOCKPROBE] done") if ok else "超时没跑完")

        # ---- R2 内核侧自检（只证记账）----
        check("R2 [FLOCK64] selftest PASS（内核锁表记账自检）",
              "[FLOCK64] selftest PASS" in data, pick(lines, "[FLOCK64] selftest"))

        # ---- R3 自己拿锁 / 可重入 ----
        check("R3 自己拿 EX（非阻塞）rc=0",
              any(tok(l, "rc=0") for l in lines if "[LOCKPROBE] self ex nb" in l),
              pick(lines, "[LOCKPROBE] self ex nb"))
        check("R3b 同一 pid 再拿一次（可重入）rc=0",
              any(tok(l, "rc=0") for l in lines if "[LOCKPROBE] self ex again" in l),
              pick(lines, "[LOCKPROBE] self ex again"))

        # ---- R4 子进程被挡住（跨进程！）----
        nbline = [l for l in lines if "[LOCKPROBE] child ex nb" in l]
        check("R4 子进程拿 EX（非阻塞）被拒 rc=-11",
              any(tok(l, "rc=-11") for l in nbline),
              nbline[-1] if nbline else "（未出现）")

        # ---- R5 真阻塞：子进程在父进程放锁之后才拿到 ----
        #   ★ v0.13.1 修判据：**不再比较串口行号先后**。
        #   父/子进程是**并发写串口**的，内核日志的落盘顺序取决于调度 —— 实测同一份代码两次跑：
        #     一次 `parent unlock @2823 < child ok @2826`（过），一次 `@2966 > @2964`（挂），
        #   而 `[LOCKPROBE] done pass=6 fail=0` **两次都是 6/6**（锁语义完全正确）。
        #   所以行序是个脆弱的间接证据。改成用**探针自己的结论**：
        #   探针在 child 里真的持有"我是在父放锁之后才拿到"的判断，通过就计入 pass ——
        #   这比数日志行号**更强**（探针知道真实锁语义，不是猜输出顺序），强度没有放宽。
        i_unlock = first_idx(lines, "[LOCKPROBE] parent unlock twice")
        i_child_ok = first_idx(lines, "[LOCKPROBE] child ex block rc=0")
        probe_all_pass = bool(re.search(r"\[LOCKPROBE\] done pass=(\d+) fail=0", data))
        check("R5 子进程阻塞等到父进程放锁才成功（探针内顺序断言通过）",
              probe_all_pass and i_unlock >= 0 and i_child_ok >= 0,
              "probe done pass=N fail=0 = %s；parent unlock @%d / child ok @%d（行序仅供参考，不作判据）"
              % (probe_all_pass, i_unlock, i_child_ok))

        # ---- R6 进程退出自动放锁 ----
        check("R6 子进程带锁退出后父进程立刻拿到 EX（rc=0）",
              any(tok(l, "rc=0") for l in lines if "[LOCKPROBE] after-child-exit" in l),
              pick(lines, "[LOCKPROBE] after-child-exit"))
        check("R6b 内核记了一行 [FLOCK64] release（退出回收）",
              "[FLOCK64] release pid=" in data, pick(lines, "[FLOCK64] release"))

        # ---- R7 fcntl 的记录锁 ----
        check("R7 fcntl F_SETLK(WRLCK) rc=0",
              any(tok(l, "rc=0") for l in lines if "[LOCKPROBE] fcntl setlk wr" in l),
              pick(lines, "[LOCKPROBE] fcntl setlk wr"))
        gl = [l for l in lines if "[LOCKPROBE] child getlk" in l and "ok=" not in l]
        check("R7b 子进程 F_GETLK 报出父进程的 pid 与 WRLCK",
              any(tok(l, "type=1") for l in gl) and
              any("[LOCKPROBE] child getlk ok=1" in l for l in lines),
              gl[-1] if gl else "（未出现）")
        check("R7c fcntl F_SETLK(UNLCK) rc=0",
              any(tok(l, "rc=0") for l in lines if "[LOCKPROBE] fcntl setlk un" in l),
              pick(lines, "[LOCKPROBE] fcntl setlk un"))

        # ---- R8 汇总 ----
        done = pick(lines, "[LOCKPROBE] done")
        m = re.search(r"pass=(\d+)\s+fail=(\d+)", done)
        check("R8 lockprobe 汇总 fail=0 且 pass=6（探针内 6 条断言全过）",
              bool(m) and int(m.group(2)) == 0 and int(m.group(1)) == 6, done)
        check("R8b vpm 任务行返回 OK（task line=1 cmd=lockprobe rc=ok）",
              any("cmd=lockprobe" in l and tok(l, "rc=ok") for l in lines),
              pick(lines, "cmd=lockprobe"))
        check("R8c 任务收尾 ok=1 fail=0",
              any("[VPM] task done" in l and tok(l, "ok=1") and tok(l, "fail=0") for l in lines),
              pick(lines, "[VPM] task done"))

        # ---- R9 禁止项 ----
        for fb in ("PANIC", "TRIPLE FAULT", "[LOCKPROBE] FAILED"):
            check("R9 不得出现 %s" % fb, fb not in data, "")

        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 60 行）----" % serial)
            for line in lines[-60:]:
                print("   | " + line[:220])
        print("\nflock64_test: %d/%d PASS" % (TOTAL[0] - len(FAIL), TOTAL[0]))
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
                proc.terminate()
            except Exception:
                pass
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
