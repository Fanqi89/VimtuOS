"""tests/mt64_test.py - ★ 多线程 + futex 的**用户态**验收（QEMU + 任务文件）

判据来源（两条独立证据，缺一条不许说"绿"）：
  ① 内核侧自检：`[MT] selftest PASS`（线程表/栈/clear_child_tid 记账）与 `[FUTEX] selftest PASS`
  ② ring3 侧：`/bin/mtprobe` 按 `/etc/mt/task` 逐行跑出来的六组证据
       order/tick     判据①  两个不同 tid 的行在串口里**交替**出现
       futex          判据②  WAIT/WAKE 往返 3 轮，wait 条数 == wake 的 woke= 之和
       join           判据③  clear_child_tid 清零（wake=1）把主线程唤醒
       group          判据④  exit_group 打死整组 + 之后内核 reap、进程不再有输出
       eagain/limit   判据⑤  -EAGAIN 反向对照 + 线程数上限
       exit           判据⑥  exit(60) **只退自己**（孤儿线程随后还在打 tick）

为什么不用 QEMU sendkey 反复敲命令：1 fps 界面下同一条命令实测出现过 0/21、7/21、14/21、
21/21 四种结果（v0.12.17 的教训）。链路写进卷里的 `/etc/mt/task`，验收只需要敲一次
`run /bin/mtprobe`（14 个字符），剩下的全交给串口日志断言。

用法：
  py -3 tests\\mt64_test.py [--keep] [--timeout 600]
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺产物/缺 QEMU/夹具失败）。
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

# ★ v0.12.21：中文 Windows 的控制台代码页是 936（GBK），GBK 编不出 U+FFFD —— 而下面
#   `print(r.stdout.decode("utf-8", ...))` 这类调用会把替换字符带进 stdout，于是
#   `UnicodeEncodeError` 直接崩在**启动阶段**、一条断言都不跑（tests/vpm64_test.py 踩过同样的坑）。
#   守卫放在这里 = 谁调用都不用记得设 PYTHONIOENCODING。范式照抄 tests/status_report.py。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build64")
TOOLS = os.path.join(ROOT, "tools")
TESTS = os.path.join(ROOT, "tests")

sys.path.insert(0, TESTS)
import qemuhelp as qh          # noqa: E402  free_port / Monitor / wait_desktop / read_log / wait_mark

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

# 探针自己的输出标记（用于判据④的"group 之后该进程不再有输出"）：
# ★ 只列**用户态**打点。内核在 exit_group 之后还会打 `[MT] thread exit` / `[MT] group exit` /
#   `[MT] clear_child_tid`，那些是回收过程，不算"进程还在跑"。
PROBE_MARKS = (
    "[MT] tick", "[MT] orphan tick", "[MT] probe", "[MT] futex ack", "[MT] futex go",
    "[MT] futex round", "[MT] order done", "[MT] join", "[MT] eagain ok", "[MT] limit",
    "[MT] exit self", "[MT] group req", "[MT] task ",
)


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
    """QEMU 参数与 tests/flock64_test.py 逐项一致（只换 -name）。"""
    args = [QEMU, "-name", "Vimtu64-mt",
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


def ints_in(line, key):
    """从一行里取 `key=<整数>`（一次，取第一个）。取不到返回 None。"""
    m = re.search(re.escape(key) + r"=(-?\d+)", line)
    return int(m.group(1)) if m else None


# ---------------------------------------------------------------- 夹具
FIXTURE_SECTORS = 8192


def build_fixture(img):
    """造一份最小夹具卷：system.img 的引导区 + 主分区卷（/bin/mtprobe + /etc/mt/task）。"""
    cmd = [PY, os.path.join(TOOLS, "mt_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img")]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # backslashreplace：子进程（vpm_pack_win.py）按 gbk 输出、这里按 utf-8 解码，必然出现
    # 无法解码的字节；用 replace 会造出 U+FFFD，再 print 到 gbk 控制台就崩（见顶部守卫注释）。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 主流程
def main():
    print("mt64_test: 多线程（clone 56 / futex 202）的用户态验收 —— QEMU + 任务文件")
    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("mt/mtprobe.elf", os.path.join(BUILD, "mt", "mtprobe.elf"))]
    missing = [n for n, p in need if not os.path.isfile(p)]
    if missing:
        sys.stderr.write("缺构建产物：%s\n（先跑 bash build64.sh；探针单独编：bash user/mt/build_mt.sh）\n"
                         % ", ".join(missing))
        return 2
    if not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="mt64_")
    img = os.path.join(tmp, "mt64_fixture.img")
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

        # ★ 唯一一条手敲命令（14 个字符）：终端 -> run /bin/mtprobe
        print("[2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/mtprobe")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/mtprobe":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        # 最后一条指令是 group（exit_group 打掉整组）；等到内核那行 group exit 再多给 2 s
        ok = qh.wait_mark(lambda: qh.read_log(serial), "[MT] group exit pid=", TIMEOUT, proc)
        time.sleep(2.0)
        data = qh.read_log(serial)
        lines = data.splitlines()
        check("R1 探针真的起来了（[MT] probe start tid=… pid=…）",
              "[MT] probe start tid=" in data and "[MT] probe start" in data and
              "pid=" in pick(lines, "[MT] probe start"), pick(lines, "[MT] probe start"))
        if not ok:
            print("（等不到 [MT] group exit pid= —— 任务链没跑完，下面逐条判证据）")

        # ---- 内核侧自检 ----
        check("R2 [MT] selftest PASS（内核线程表自检）",
              "[MT] selftest PASS" in data, pick(lines, "[MT] selftest"))
        check("R3 [FUTEX] selftest PASS（内核 futex 自检）",
              "[FUTEX] selftest PASS" in data, pick(lines, "[FUTEX] selftest"))

        # ---- 任务文件第一行（selftest 指令）----
        check("R4 任务文件模式生效（[MT] probe selftest ok）",
              "[MT] probe selftest ok" in data, pick(lines, "[MT] probe selftest"))

        # ---- 判据①：两个不同 tid 交替执行 ----
        ticks = []
        for l in lines:
            if "[MT] tick " in l:
                t = ints_in(l, "tid")
                if t is not None:
                    ticks.append(t)
        distinct = sorted(set(ticks))
        check("R5 判据①-a order：至少两个**不同 tid** 的 [MT] tick",
              len(distinct) >= 2, "tids=%s ticks=%d" % (distinct[:6], len(ticks)))
        alt = sum(1 for i in range(1, len(ticks)) if ticks[i] != ticks[i - 1])
        check("R6 判据①-b order：相邻两条 tick 的 tid 不同 ≥4 次（真交替）",
              alt >= 4, "交替=%d 序列=%s" % (alt, ticks[:12]))

        # ---- 判据②：futex WAIT/WAKE 往返 ----
        waits = [l for l in lines if "[FUTEX] wait " in l]
        wakes = [l for l in lines if "[FUTEX] wake " in l]
        check("R7 判据②-a futex WAIT 至少 3 条（[FUTEX] wait …）",
              len(waits) >= 3, "wait=%d" % len(waits))
        sum_woke = 0
        for l in wakes:
            v = ints_in(l, "woke")
            if v:
                sum_woke += v
        check("R8 判据②-b 两次数量对得上：wait 条数 == wake 的 woke= 之和",
              len(wakes) >= 3 and sum_woke == len(waits),
              "wait=%d wake=%d sum(woke)=%d" % (len(waits), len(wakes), sum_woke))
        fr = pick(lines, "[MT] futex round done")
        check("R9 判据②-c 探针侧收尾（n=3 sleepers=0）",
              bool(fr) and ints_in(fr, "n") == 3 and ints_in(fr, "sleepers") == 0, fr)

        # ---- 判据③：clear_child_tid 唤醒 join ----
        cc = [l for l in lines if "[MT] clear_child_tid " in l]
        check("R10 判据③-a 内核打点了 clear_child_tid 且 wake=1",
              any(ints_in(l, "wake") == 1 for l in cc),
              (cc[0] if cc else "（未出现）"))
        jl = pick(lines, "[MT] join tid=")
        check("R11 判据③-b 主线程在 ctid 上被唤醒（[MT] join tid=… rc=0 woke_by=ctid）",
              bool(jl) and ints_in(jl, "rc") == 0 and "woke_by=ctid" in jl, jl)

        # ---- 判据⑤：-EAGAIN 反向对照 + 线程数上限 ----
        check("R12 判据⑤-a 值已变 -> 内核打 [FUTEX] eagain（反向对照）",
              "[FUTEX] eagain" in data, pick(lines, "[FUTEX] eagain"))
        el = pick(lines, "[MT] eagain ok")
        check("R13 判据⑤-a' 探针侧看到负 errno（-EAGAIN = -11）",
              bool(el) and ints_in(el, "rc") == -11, el)
        dl = pick(lines, "[MT] clone deny why=limit")
        hl = pick(lines, "[MT] limit hit")
        hit_rc = ints_in(hl, "rc") if hl else None
        check("R14 判据⑤-b 撞到线程数上限：clone deny why=limit + [MT] limit hit rc=<负>",
              bool(dl) and hit_rc is not None and hit_rc < 0,
              "%s | %s" % (dl, hl))

        # ---- 判据⑥：exit 只退自己（组还活着）----
        i_exit = first_idx(lines, "[MT] exit self")
        i_orphan = first_idx(lines, "[MT] orphan tick")
        orphans = len([l for l in lines if "[MT] orphan tick" in l])
        check("R15 判据⑥ [MT] exit self 之后仍有 [MT] orphan tick（exit 没退全组）",
              i_exit >= 0 and i_orphan > i_exit and orphans >= 1,
              "exit@%d orphan@%d orphan=%d" % (i_exit, i_orphan, orphans))

        # ---- 判据④：exit_group 打掉整组 + 内核回收 ----
        ge = pick(lines, "[MT] group exit pid=")
        ge_pid = ints_in(ge, "pid") if ge else None
        ge_killed = ints_in(ge, "killed") if ge else None
        greq = pick(lines, "[MT] group req")
        check("R16 判据④-a 探针请求 exit_group（[MT] group req）",
              bool(greq), greq)
        check("R17 判据④-b 内核打点 group exit 且 killed>=1",
              ge_pid is not None and ge_killed is not None and ge_killed >= 1,
              "%s | req=%s" % (ge, greq))
        i_group = first_idx(lines, "[MT] group exit pid=")
        # ★ v0.12.21 判据修正：探针是 app64 拉起的（`[PROC64] create … ppid=0`），**没有父进程
        #   在 wait4**，而 `[PROC64] reap pid=` 只由父进程 wait4 收尸时打印。所以这条进程永远
        #   不会出现 reap 行 —— 旧判据（要 reap）等于要求一件结构上不会发生的事。
        #   更强的证据是内核自己的进程收尾行：它证明「最后一个线程退出 → 地址空间真的释放」，
        #   比 reap（只是把僵尸槽抹掉）离"全组退干净"更近：
        #     [PROC64] exit pid=<pid> code=0 cr3_released=1 pages_freed=<n>
        #   另外**必须**核「栈没有泄漏」：每个线程退出（[TASK64] exit name=thr）或被杀
        #   （[TASK64] kill id=… name=thr）最终都要有一次 [TASK64] reap name=thr。
        #   ★ 但回收**时点**跟调度器 drain 走，可能落在 group 行之前也可能之后（实测两次跑
        #     一次 2/2、一次 1/2 —— 这不是泄漏，是竞态）。所以统计窗口取**整个探针段**，
        #     不取「group 之后」：`reap 数 == exit 数 + kill 数` 才是与调度时机无关的不变量。
        pexit = ""
        if i_group >= 0:
            for l in lines[i_group + 1:]:
                if "[PROC64] exit pid=" in l and (ge_pid is None or ints_in(l, "pid") == ge_pid):
                    pexit = l
                    break
        i_p = first_idx(lines, "[MT] probe start")     # 探针段起点（R20 里另有一份，各算各的）
        win = lines[i_p:] if i_p >= 0 else lines
        n_treap = sum(1 for l in win if "[TASK64] reap name=thr" in l)
        n_texit = sum(1 for l in win if "[TASK64] exit name=thr" in l)
        n_tkill = sum(1 for l in win if "[TASK64] kill id=" in l and "name=thr" in l)
        check("R18 判据④-c group 之后整组退干净（[PROC64] exit pid=<pid> + cr3_released=1）"
              " 且线程栈无泄漏（[TASK64] reap == exit + kill）",
              bool(pexit) and "cr3_released=1" in pexit
              and n_texit > 0 and n_treap == n_texit + n_tkill,
              "%s | reap=%d exit=%d kill=%d killed=%s"
              % (pexit or pick(lines, "[PROC64] exit"), n_treap, n_texit, n_tkill, ge_killed))
        late = []
        if i_group >= 0:
            for l in lines[i_group + 1:]:
                if any(m in l for m in PROBE_MARKS):
                    late.append(l)
        check("R19 判据④-d group 之后该进程不再有任何 [MT] 输出",
              i_group >= 0 and not late,
              ("残留 %d 条：%s" % (len(late), late[0])) if late else "0 条")

        # ---- 负向：探针跑起来之后不得出现 ----
        # ★ v0.12.21 判据修正：`[TASK64] kill denied reason=critical` 是 **boot 自检的故意行**
        #   （kernel/task64.cpp 的自检会把一个关键任务杀掉并期望 -2），它出现在探针启动之前，
        #   与多线程无关。旧判据扫全文必红（实测就是这么炸的）。现在只扫 `[MT] probe start`
        #   之后的那段 —— 强度没降（探针期间真出现 kill denied 依然判红），只是把
        #   boot 自检那条**本来就该出现**的行摘出去。
        i_probe = first_idx(lines, "[MT] probe start")
        tail = "\n".join(lines[i_probe:]) if i_probe >= 0 else ""
        for fb in ("[PANIC]", "cpu exception", "[TASK64] kill denied"):
            check("R20 探针启动后不得出现 %s" % fb, tail != "" and fb not in tail, "")
        # ★ 内核的 FUTEX_WAIT 有 60 秒安全上限（kernel/futex64.h 的 FUTEX64_SAFETY_SEC）：
        #   正常跑完这一轮不可能出现 timeout —— 出现就说明某次 WAKE 丢了，是被安全超时"救"醒的。
        check("R21 不得出现 [FUTEX] timeout（没有一次 WAIT 是靠 60 秒安全超时醒的）",
              "[FUTEX] timeout" not in data, pick(lines, "[FUTEX] timeout"))

        print("\n串口行数=%d（tick=%d wait=%d wake=%d clear_child_tid=%d）"
              % (len(lines), len(ticks), len(waits), len(wakes), len(cc)))
        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 80 行）----" % serial)
            for line in lines[-80:]:
                print("   | " + line[:220])
        print("\n=== RESULT: %s === checks=%d ok=%d fail=%d"
              % ("PASS" if not FAIL else "FAIL", TOTAL[0], TOTAL[0] - len(FAIL), len(FAIL)))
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
