#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/monitor_ev.py - 内核「系统监视器」从内核搬到 ring-3 `/bin/monitor.elf` 之后的端到端证据

两种模式（同一个文件，命令行参数选）：

    py -3 tests/monitor_ev.py --expect ring3      # 出厂镜像：注册表这一行的 exec 指向 /bin/monitor.elf
    py -3 tests/monitor_ev.py --expect builtin    # 单变量反向对照镜像：exec 改回 builtin:monitor 后重建再跑

启动路径（两种模式完全相同，只敲键盘、不碰鼠标）：
  开始菜单 mon.key("meta_l") -> 依次敲 m,o,n,i,t,o,r -> 等 `[START64] search q=monitor` -> ret 回车。
（注册表里那一行是「系统监视器 / System Monitor」；组长把这行的 exec 从 `builtin:monitor` 改成
 `/bin/monitor.elf`，反向对照镜像只改回这一行 —— 单变量。）

===================== --expect ring3 的判据（M1..M7，全中才 PASS）=====================
  M1  出现 `[MON] ver=1 pid=`                             ring-3 进程真的起来了
  M2  出现 `[WL64] surface create id=<n> w=<w> h=<h> shm=<..> pid=<p> px=<..> fmt=<..>
       slot=<s> pos=<x>,<y>`，解析出 id / slot / pos，且 **w=420 h=340**（与内核窗口同尺寸）
  M3  两组 /proc 合成文件都被真读到：
        `[MON] src name=vimtu/sysinfo bytes=<b> ok=1`（b>0）
        `[MON] src name=vimtu/meminfo bytes=<b> ok=1`（b>0）
  M4  `[MON] sys cpu=<n> pct fps=<f> wins=<w>` 与
      `[MON] mem ram=<n> total=<..> free=<..> heap=<..> hypertotal=<..>` 都能解析，且 **ram>0**
  M5  像素：整屏 `new_dark_ink >= 300`
      口径照 tests/js_m3_test.py:130 的 `new_dark_ink(base, page, tol=30, dark=200)`：
      与桌面基线逐点比对（x/y 隔点采样），"变了且新帧 max(channel) < dark" 才算 ink。
      连拍 3 帧取最大（1 fps 界面下抓到重绘中间帧是常态）。
  M6  像素：窗口内文本区暗像素（`max(channel) < 200`）`>= 60`，
      区域 = x = pos.x+12 .. pos.x+400，y = pos.y+31 .. pos.y+95
      （pos 从 M2 的 `pos=x,y` 推，不另算几何；左边距 12 是程序自己的内容左边距）
  M7  Dock 登记：`[DOCK64] ext-add surf=<M2 的 id>`
  附加（**不进 PASS**，只打印）：`[MON] refresh n=` 条数、frames、rows、owner 条数。
  另外两条判据：全程 **不得出现** `PANIC` / `TRIPLE FAULT`。

===================== --expect builtin 的判据（R1..R4）=====================
  R1  出现内核打点 `[APP] monitor opened`（kernel/gui64.cpp 的内置监视器开窗日志）
  R2  **没有** `[MON] ver=1`（没有 ring-3 进程）
  R3  按回车之后**新增**的 `[WL64] surface create` 计数 == 0
      （回车前用日志长度打 mark，回车后只数 mark 之后的片段 —— 不做字符串下标硬切）
  R4  像素：`new_dark_ink >= 300`（内置窗口真的上屏了）

===================== 纪律（下一个接手的 agent 别改这些）=====================
  * 所有期望串都**照任务书原样**抄，一个字符都不改（`bytes=` / `ok=` / 大小写）。
  * 日志一律 `vm.wait_log(needle, timeout)` 轮询，**不用固定 sleep 去猜**（settle 只用于"截图前
    等日志安静下来"，且是有界的）。
  * 仓库里的系统盘**只读**：先 copy 到临时目录再启动 QEMU（绝不改 build64/sysdisk.img）。
  * 结束（含异常）时一定 `fst.kill()` 杀掉 QEMU（临时盘，杀进程最干脆）。
  * 判据代码可读、可诊断：每条 check 都把命中的原始日志行/像素数字打出来。

复用的既有工具（不另造一套）：
  tests/qemuhelp.py      : Monitor（telnet sendkey）、login_desktop、read_log、wait_mark、type_verified
  tests/fs_tree_test.py  : qemu_args / free_port / kill（与 tests/dragdrop64_test.py 的 Vm 同一套）
  tests/proc64_test.py   : find_qemu
  tests/js_m3_test.py    : new_dark_ink 的口径（tol=30 / dark=200 / x,y 隔点采样）

退出码：0 = PASS；1 = FAIL；2 = 环境问题（缺 QEMU / 缺 build64/sysdisk.img / QEMU 起不来）。
最末打印一份 JSON 汇总 + 一行 `RESULT=PASS` / `RESULT=FAIL`。
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemuhelp as qh           # noqa: E402  Monitor / login_desktop / read_log / wait_mark / type_verified
import fs_tree_test as fst      # noqa: E402  qemu_args / free_port / kill
import proc64_test as p64       # noqa: E402  find_qemu / q

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")

# ---------------------------------------------------------------- 期望串（只从任务书抄）
SEARCH_WORD = "monitor"
NEEDLE_SEARCH = "[START64] search q=monitor"          # 搜索框里落到 monitor
NEEDLE_MENU_OPEN = "[START64] open why=win-key"       # Win 键打开开始菜单
NEEDLE_DESKTOP = "[GUI64] ready"
NEEDLE_MON_VER = "[MON] ver=1 pid="
NEEDLE_MON_VER_ANY = "[MON] ver=1"                    # R2 用它判"有没有 ring-3 进程"
NEEDLE_SRC_SYSINFO = "[MON] src name=vimtu/sysinfo bytes="
NEEDLE_SRC_MEMINFO = "[MON] src name=vimtu/meminfo bytes="
NEEDLE_SYS = "[MON] sys cpu="
NEEDLE_MEM = "[MON] mem ram="
NEEDLE_SURF = "[WL64] surface create"
NEEDLE_DOCK_EXT_ADD = "[DOCK64] ext-add surf="
NEEDLE_APP_MON_OPENED = "[APP] monitor opened"        # R1（内核内置监视器的既有日志串）
SRC_NAMES = ("vimtu/sysinfo", "vimtu/meminfo")

# M2：与 kernel/wl64.cpp 的打点格式逐字对应
RE_SURF = re.compile(r"\[WL64\] surface create id=(\d+) w=(\d+) h=(\d+) shm=(\d+) "
                     r"pid=(-?\d+) px=(\d+) fmt=(\d+) slot=(\d+) pos=(-?\d+),(-?\d+)")
RE_MON_VER = re.compile(r"\[MON\] ver=1 pid=(-?\d+)")
RE_SYS = re.compile(r"\[MON\] sys cpu=(\d+) pct fps=(\d+) wins=(\d+)")
RE_MEM = re.compile(r"\[MON\] mem ram=(\d+) total=(\d+) free=(\d+) heap=(\d+) hypertotal=(\d+)")
RE_OWNER = re.compile(r"\[MON\] owner i=(\d+) name=(\S+) kb=(\d+)")
RE_DOCK_EXT_ADD = re.compile(r"\[DOCK64\] ext-add surf=(\d+)")
RE_SEARCH = re.compile(r"\[START64\] search q=monitor hits=(\d+) first=(\S+) \(app=(-?\d+)\)")

FORBIDDEN = ("PANIC", "TRIPLE FAULT")

# 判据表（打印 + JSON 两处共用）
CHECKS = []
EVIDENCE = {}


def check(name, cond, detail=""):
    ok = bool(cond)
    CHECKS.append({"name": name, "pass": ok, "detail": str(detail)})
    print("  %s %-72s %s" % ("PASS" if ok else "FAIL", name, detail))
    return ok


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1].strip() if hits else "（未出现）"


def last_int(lines, rx):
    """在一组日志行里取 `rx` 最后一次命中的整数（没有返回 None）。"""
    v = None
    for l in lines:
        m = re.search(rx, l)
        if m:
            v = int(m.group(1))
    return v


def count_re(vm, rx):
    """整份日志里 `rx` 的命中条数（= R3 的"计数差"口径，不做下标切片）。"""
    return len(re.findall(rx, vm.log()))


# ================================================================ QEMU / Vm
class Vm:
    """启动 QEMU（**系统盘副本**）+ 串口日志轮询。

    qemu 参数 / 端口 / 杀进程全部复用 tests/fs_tree_test.py（与 tests/dragdrop64_test.py 的 Vm
    同一套）：起不来或 monitor 端口被同机别的 QEMU 抢走就换端口重试（上限 3 次）。
    """

    def __init__(self, qemu, disk, serial, name, tries=3):
        self.serial = serial
        self.out = serial + ".qemu.txt"
        self.proc = None
        self.port = 0
        last = "（没尝试）"
        for _ in range(tries):
            port = fst.free_port()
            try:
                os.remove(serial)
            except OSError:
                pass
            out = open(self.out, "wb")
            proc = subprocess.Popen(fst.qemu_args(qemu, [disk], serial, port, name),
                                    stdout=out, stderr=subprocess.STDOUT)
            out.close()
            time.sleep(1.5)
            if proc.poll() is None and self._monitor_ok(port):
                self.proc, self.port = proc, port
                return
            last = "pid=%s rc=%s port=%d" % (proc.pid, proc.poll(), port)
            try:
                fst.kill(proc)
            except Exception:                                  # noqa: BLE001
                pass
        raise RuntimeError("QEMU %d 次都没起来（%s；stdout 见 %s）" % (tries, last, self.out))

    @staticmethod
    def _monitor_ok(port, tries=3):
        """端口上真的有人在听 monitor 吗（TCP 能连上就算；连上立刻关掉，不发命令）。"""
        import socket
        for _ in range(tries):
            try:
                s = socket.create_connection(("127.0.0.1", port), timeout=2)
                s.close()
                return True
            except OSError:
                time.sleep(0.3)
        return False

    def log(self):
        return qh.read_log(self.serial)

    def n(self):
        return len(self.log())

    def wait_log(self, needle, timeout, since=0):
        """轮询等串口里出现 needle（QEMU 退了就立刻结束，不白等）。"""
        t0 = time.time()
        while True:
            if needle in self.log()[since:]:
                return True
            if self.proc.poll() is not None:
                return False
            if time.time() - t0 > timeout:
                return False
            time.sleep(0.3)

    def close(self):
        """★ 无条件杀干净（临时盘副本，杀进程最干脆；异常路径也走这里）。"""
        if self.proc is not None and self.proc.poll() is None:
            try:
                fst.kill(self.proc)
            except Exception:                                  # noqa: BLE001
                pass


# ================================================================ 像素（PPM -> PIL）
def screendump(mon, path, timeout=12.0):
    """QEMU monitor screendump -> P6 PPM（等文件落盘稳定；写法照 tests/appstore_icon_test.py）。"""
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % p64.q(path), wait=0.2)
    t0 = time.time()
    while time.time() - t0 < timeout:
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            n = os.path.getsize(path)
            time.sleep(0.2)
            if os.path.getsize(path) == n:
                return True
        time.sleep(0.1)
    return False


def settle_quiet(vm, quiet=1.5, timeout=15.0, extra=1.0):
    """截图前等"日志安静下来"（连续 quiet 秒没有新打点）+ 再等一帧（~1 fps）。

    为什么不是固定 sleep：界面在 1 fps 下重绘，"睡了 N 秒"不等于"这一帧画完了"。
    这里用**可观测的**判据（串口不再增长）收敛，且整段有上界（timeout 秒）。
    """
    t0 = time.time()
    last, last_change = vm.n(), time.time()
    while time.time() - t0 < timeout:
        time.sleep(0.25)
        n = vm.n()
        if n != last:
            last, last_change = n, time.time()
        elif time.time() - last_change >= quiet:
            break
    time.sleep(extra)


def new_dark_ink(base, page, tol=30, dark=200):
    """相对桌面基线**新出现的暗像素**个数（x/y 隔点采样）。

    口径照 tests/js_m3_test.py:130：两帧同一像素任一通道差 > tol，且**新**那一帧
    max(channel) < dark，才算"页面/窗口真的把深色内容画上屏"。
    PIL 不可用 / 截图坏了返回 -1（调用方按 FAIL 处理并打印原因）。
    """
    try:
        from PIL import Image
        a = Image.open(base).convert("RGB")
        b = Image.open(page).convert("RGB")
    except ImportError:
        return -1
    except (OSError, ValueError):
        return -1
    if a.size != b.size:
        return -1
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


def dark_pixels(path, x0, y0, x1, y1, dark=200):
    """区域内 `max(channel) < dark` 的像素个数（**逐点**，不采样）—— M6 的窗口文本区口径。"""
    try:
        from PIL import Image
        img = Image.open(path).convert("RGB")
    except ImportError:
        return -1
    except (OSError, ValueError):
        return -1
    w, h = img.size
    x0, x1 = max(0, int(x0)), min(int(x1), w)
    y0, y1 = max(0, int(y0)), min(int(y1), h)
    if x1 <= x0 or y1 <= y0:
        return -1
    px = img.load()
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            r, g, b = px[x, y]
            if max(r, g, b) < dark:
                n += 1
    return n


def shoot(vm, mon, tmp, tag, count=3, gap=1.2):
    """连拍 count 帧（1 fps 界面下"抓到重绘中间帧"是常态；判据取最好的那一帧并打印全部）。"""
    shots = []
    for k in range(count):
        p = os.path.join(tmp, "shot_%s_%d.ppm" % (tag, k))
        if screendump(mon, p):
            shots.append(p)
        time.sleep(gap)
    return shots


# ================================================================ 启动路径：开始菜单 + 搜索
def open_app_via_search(vm, mon, word=SEARCH_WORD):
    """开始菜单 -> 逐键敲 word -> 等 `[START64] search q=<word>` -> 回车。

    逐键**校验**：每按一个键之后 `[START64] search q=` 的打点条数必须 +1（1 fps 下 sendkey 会
    丢键，盲发等于赌），计数器不涨就重发同一个键（tests/qemuhelp.py 的 type_verified）。

    返回 dict：
      ok       菜单打开了 + 搜索词落地 + 回车已注入
      pre      回车**之前**的计数快照（loglen / surf / app_opened / mon_ver）—— R1/R3 的"新增"口径
      search   `[START64] search q=monitor hits=… first=… (app=…)` 的匹配（过程证据）
      typed    type_verified 的返回（retries / miss）
    """
    counter = lambda: len(re.findall(r"\[START64\] search q=", vm.log()))    # noqa: E731
    opened = False
    for _ in range(3):                                          # Win 键偶尔丢：有界重试
        n0 = vm.n()
        mon.key("meta_l", wait=1.4)
        if vm.wait_log(NEEDLE_MENU_OPEN, 8, since=n0):
            opened = True
            break
    typed = {"typed": 0, "retries": [], "miss": ("-", "菜单没打开")}
    searched = False
    if opened:
        typed = qh.type_verified(mon, word, counter, max_tries=3, key_wait=2.5)
        searched = vm.wait_log(NEEDLE_SEARCH, 20)
    log = vm.log()
    pre = {"loglen": len(log),
           "surf": len(re.findall(RE_SURF, log)),
           "app_opened": log.count(NEEDLE_APP_MON_OPENED),
           "mon_ver": log.count(NEEDLE_MON_VER_ANY)}
    mon.key("ret", wait=1.6)                                    # 启动第一个命中
    return {"ok": bool(opened and searched and typed["miss"] is None),
            "pre": pre,
            "search": RE_SEARCH.search(log),
            "typed": typed,
            "menu": opened,
            "searched": searched}


def find_surface(vm, pid=None, since=0):
    """找本次启动创建的那个 wl surface。

    优先取 `pid == [MON] ver=1 的 pid` 的行（那是这个 ring-3 进程自己的窗口）；
    没有就退回"启动之后最后一条 surface create"（并如实打印用的是哪一种）。
    返回 (match, 说明)。
    """
    hits = list(RE_SURF.finditer(vm.log()[since:]))
    if not hits:
        return None, "（没有 [WL64] surface create 行）"
    if pid is not None:
        same = [m for m in hits if int(m.group(5)) == pid]
        if same:
            return same[-1], "pid=%d 匹配（%d 条候选里取最后一条）" % (pid, len(same))
    return hits[-1], ("最后一条（没有 pid=%s 的 surface create）" % pid)


# ================================================================ --expect ring3
def judge_ring3(vm, mon, tmp, base, launch, wait_app):
    log = vm.log()

    # ---------------- M1：ring-3 进程真的起来了 ----------------
    ok1 = vm.wait_log(NEEDLE_MON_VER, wait_app)
    log = vm.log()
    m1 = RE_MON_VER.search(log)
    check("M1 出现 [MON] ver=1 pid=（ring-3 进程真的起来了）",
          ok1 and m1 is not None,
          m1.group(0) if m1 else pick(log.splitlines(), NEEDLE_MON_VER))
    mon_pid = int(m1.group(1)) if m1 else None
    EVIDENCE["mon_pid"] = mon_pid

    # ---------------- M2：kernel/wl64.cpp 的 surface create（解析 id/slot/pos，w=420 h=340）----------------
    vm.wait_log(NEEDLE_SURF, wait_app)
    m2, how = find_surface(vm, mon_pid, launch["pre"]["loglen"])
    surf = {}
    if m2 is not None:
        surf = {"id": int(m2.group(1)), "w": int(m2.group(2)), "h": int(m2.group(3)),
                "shm": int(m2.group(4)), "pid": int(m2.group(5)), "px": int(m2.group(6)),
                "fmt": int(m2.group(7)), "slot": int(m2.group(8)),
                "x": int(m2.group(9)), "y": int(m2.group(10))}
    EVIDENCE["surface"] = surf
    m2_ok = bool(surf) and surf["w"] == 420 and surf["h"] == 340
    check("M2 出现 [WL64] surface create …（解析 id/slot/pos，且 w=420 h=340）", m2_ok,
          ("id=%d slot=%d pos=%d,%d w=%d h=%d pid=%d px=%d fmt=%d；%s"
           % (surf["id"], surf["slot"], surf["x"], surf["y"], surf["w"], surf["h"],
              surf["pid"], surf["px"], surf["fmt"], how))
          if surf else how)

    # ---------------- M3：两组 /proc 合成文件的读取打点 ----------------
    vm.wait_log(NEEDLE_SRC_SYSINFO, wait_app)
    vm.wait_log(NEEDLE_SRC_MEMINFO, wait_app)
    log = vm.log()
    src_ok = {}
    for nm in SRC_NAMES:
        rx = re.compile(r"\[MON\] src name=%s bytes=(\d+) ok=(\d+)" % re.escape(nm))
        hits = rx.findall(log)
        good = [(b, f) for b, f in hits if int(b) > 0 and f == "1"]
        ok = bool(good)                                  # 至少一条 bytes>0 且 ok=1
        src_ok[nm] = ok
        check("M3 [MON] src name=%s bytes=<b> ok=1（b>0）" % nm, ok,
              ("%d 条；其中 bytes>0 且 ok=1 的 %d 条；末条 bytes=%s ok=%s"
               % (len(hits), len(good), hits[-1][0], hits[-1][1]))
              if hits else "（没有该行的 src 打点）")
    EVIDENCE["src"] = src_ok

    # ---------------- M4：sys / mem 汇总打点可解析，且 ram>0 ----------------
    vm.wait_log(NEEDLE_SYS, wait_app)
    vm.wait_log(NEEDLE_MEM, wait_app)
    log = vm.log()
    ms = list(RE_SYS.finditer(log))
    mm = list(RE_MEM.finditer(log))
    ms, mm = (ms[-1] if ms else None), (mm[-1] if mm else None)
    sys_v = {"cpu": int(ms.group(1)), "fps": int(ms.group(2)), "wins": int(ms.group(3))} if ms else {}
    mem_v = ({"ram": int(mm.group(1)), "total": int(mm.group(2)), "free": int(mm.group(3)),
              "heap": int(mm.group(4)), "hypertotal": int(mm.group(5))} if mm else {})
    EVIDENCE["sys"] = sys_v
    EVIDENCE["mem"] = mem_v
    m4_ok = bool(sys_v) and bool(mem_v) and int(mem_v["ram"]) > 0
    check("M4 [MON] sys cpu=<n> pct … 与 [MON] mem ram=<n> … 都能解析且 ram>0", m4_ok,
          ("sys=%s；mem=%s；原始：%s | %s"
           % (sys_v, mem_v,
              ms.group(0) if ms else "（没有 [MON] sys 行）",
              mm.group(0) if mm else "（没有 [MON] mem 行）")))

    # ---------------- M7：Dock 登记（用 M2 的 id）----------------
    vm.wait_log(NEEDLE_DOCK_EXT_ADD, wait_app)
    log = vm.log()
    dock_ids = [int(m.group(1)) for m in RE_DOCK_EXT_ADD.finditer(log)]
    ok7 = bool(surf) and surf.get("id") in dock_ids
    check("M7 出现 [DOCK64] ext-add surf=<M2 的 id>（Dock 登记）", ok7,
          "M2 id=%s；[DOCK64] ext-add surf=%s" % (surf.get("id") if surf else "-", dock_ids[-6:]))

    # ---------------- M5 / M6：像素 ----------------
    shots = shoot(vm, mon, tmp, "ring3")
    inks = [(p, new_dark_ink(base, p)) for p in shots]
    print("    [像素] 连拍 %d 帧 new_dark_ink（相对桌面基线，tol=30 dark=200 隔点）：%s"
          % (len(inks), [os.path.basename(p) + "=" + str(v) for p, v in inks]))
    best = max(inks, key=lambda t: t[1]) if inks else (None, -1)
    EVIDENCE["pixels"] = {"shots": [(os.path.basename(p), v) for p, v in inks]}
    check("M5 像素：整屏 new_dark_ink >= 300", best[1] >= 300,
          "best=%s（%s）；阈值 300" % (best[1], os.path.basename(best[0]) if best[0] else "-"))

    region = None
    dark = -1
    if surf and best[0]:
        region = (surf["x"] + 12, surf["y"] + 31, surf["x"] + 400, surf["y"] + 95)
        dark = dark_pixels(best[0], *region)
    EVIDENCE["pixels"]["m6_region"] = region
    EVIDENCE["pixels"]["m6_dark"] = dark
    for mo in re.finditer(r"\[WM\] surf id=\d+ pid=-?\d+ rect=(-?\d+),(-?\d+),(\d+),(\d+)", log):
        print("    [提示] 日志里有 ring-3 合成器矩形 [WM] surf … rect=%s；"
              "M6 仍按任务书口径用 M2 的 pos 取区" % (mo.group(1, 2, 3, 4),))
    check("M6 像素：窗口 content 区暗像素（max(channel) < 200）>= 60", dark >= 60,
          "区域 x=%s..%s y=%s..%s（pos=%s）；暗像素=%s；阈值 60"
          % (region[0], region[2], region[1], region[3],
             ("%d,%d" % (surf["x"], surf["y"])) if surf else "-", dark) if region
          else "（没有 M2 的 pos 或截图）")

    # ---------------- 附加（不进 PASS，只打印）----------------
    log = vm.log()
    mon_lines = [l for l in log.splitlines() if "[MON]" in l]
    extras = {"refresh_lines": len([l for l in mon_lines if "[MON] refresh n=" in l]),
              "frames": last_int(mon_lines, r"frames=(\d+)"),
              "rows": last_int(mon_lines, r"rows=(\d+)"),
              "owners": len(RE_OWNER.findall(log))}
    EVIDENCE["extras"] = extras
    print("    [附加·不进 PASS] [MON] refresh n= 条数=%s；frames=%s；rows=%s；owner 条数=%s"
          % (extras["refresh_lines"], extras["frames"], extras["rows"], extras["owners"]))
    if extras["refresh_lines"]:
        print("    [附加] 末条 refresh：%s"
              % pick(log.splitlines(), "[MON] refresh n=")[:150])
    if extras["owners"]:
        print("    [附加] 末条 owner：%s" % pick(log.splitlines(), "[MON] owner i=")[:150])

    for bad in FORBIDDEN:
        check("全程不得出现 %s" % bad, bad not in log)


# ================================================================ --expect builtin
def judge_builtin(vm, mon, tmp, base, launch, wait_app):
    pre = launch["pre"]
    # R1 内核内置监视器开窗（既有日志串）
    opened = vm.wait_log(NEEDLE_APP_MON_OPENED, wait_app)
    log = vm.log()
    post_opened = log.count(NEEDLE_APP_MON_OPENED)
    check("R1 出现内核打点 [APP] monitor opened（内核内置监视器的既有日志串）",
          opened and post_opened > 0,
          "[APP] monitor opened 条数 %d -> %d（点开后新增 %d）；末条：%s"
          % (pre["app_opened"], post_opened, post_opened - pre["app_opened"],
             pick(log.splitlines(), NEEDLE_APP_MON_OPENED)[:120]))

    # R2 没有 ring-3 进程
    n_ver = log.count(NEEDLE_MON_VER_ANY)
    check("R2 没有 [MON] ver=1（没有 ring-3 进程）", n_ver == 0,
          "整份日志 %d 条；%s" % (n_ver, pick(log.splitlines(), NEEDLE_MON_VER_ANY)))

    # R3 回车之后新增的 surface create 计数 == 0（回车前的日志长度 mark）
    mark = pre["loglen"]
    added = len(RE_SURF.findall(vm.log()[mark:]))
    post_surf = count_re(vm, RE_SURF)
    check("R3 回车之后新增的 [WL64] surface create 计数 == 0", added == 0,
          "mark(回车前日志长度)=%d；mark 之后新增 %d 条；整份日志 surface create 共 %d 条"
          % (mark, added, post_surf))

    # R4 像素：内置窗口真的上屏
    shots = shoot(vm, mon, tmp, "builtin")
    inks = [(p, new_dark_ink(base, p)) for p in shots]
    print("    [像素] 连拍 %d 帧 new_dark_ink（相对桌面基线，tol=30 dark=200 隔点）：%s"
          % (len(inks), [os.path.basename(p) + "=" + str(v) for p, v in inks]))
    best = max(inks, key=lambda t: t[1]) if inks else (None, -1)
    EVIDENCE["pixels"] = {"shots": [(os.path.basename(p), v) for p, v in inks]}
    check("R4 像素：new_dark_ink >= 300（内置窗口真的上屏了）", best[1] >= 300,
          "best=%s（%s）；阈值 300" % (best[1], os.path.basename(best[0]) if best[0] else "-"))

    for bad in FORBIDDEN:
        check("全程不得出现 %s" % bad, bad not in log)


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(description="内核系统监视器搬到 ring-3 /bin/monitor.elf 的端到端证据")
    ap.add_argument("--expect", required=True, choices=["ring3", "builtin"],
                    help="ring3 = 出厂镜像（注册表指向 ELF）；builtin = 单变量反向对照镜像")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（失败时不删，便于排查）")
    ap.add_argument("--timeout", type=int, default=900, help="整体超时（秒，默认 900）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                       # noqa: BLE001
            pass

    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("monitor_ev: 模式 --expect %s（QEMU=%s）" % (args.expect, qemu))
    tmp = tempfile.mkdtemp(prefix="vimtu64_monitor_")
    vm = None
    try:
        # ★ 绝不直接启动构建产物：先复制一份（系统盘只读）
        disk = os.path.join(tmp, "disk.img")
        shutil.copyfile(SYSDISK, disk)
        print("[0] 系统盘副本：%s（%d B，从 %s 复制）"
              % (disk, os.path.getsize(disk), SYSDISK))
        if args.expect == "ring3":
            elf = os.path.join(ROOT, "build64", "monitor.elf")
            if not os.path.isfile(elf):
                print("[0] 提示：%s 不存在 —— 判据只看串口与像素，不因此退 2" % elf)
        try:
            vm = Vm(qemu, disk, os.path.join(tmp, "serial.log"),
                    "Vimtu64-monitor-" + args.expect)
        except RuntimeError as e:
            sys.stderr.write("[qemu] %s\n" % e)
            return 2
        mon = qh.Monitor(vm.port)

        # ---------------- L0：登录 -> 桌面 ----------------
        login_ok = qh.login_desktop(mon, vm.log, vm.proc, timeout=min(args.timeout, 240))
        ready = vm.wait_log(NEEDLE_DESKTOP, args.timeout)
        if not check("L0 启动并进入桌面（%s）" % NEEDLE_DESKTOP, ready,
                     "登录手势=%s；%s" % (login_ok, pick(vm.log().splitlines(), NEEDLE_DESKTOP))):
            print("[0] 没进桌面：后面所有判据都不成立，提前收尾")
        else:
            settle_quiet(vm)                          # 等桌面这一帧画完（有界）
            base = os.path.join(tmp, "base.ppm")
            base_ok = False
            for _ in range(3):
                if screendump(mon, base):
                    base_ok = True
                    break
                time.sleep(0.5)
            check("L1 桌面基线截图（M5/R4 的对照帧）", base_ok, base)

            # ---------------- L2：开始菜单 -> 搜索 monitor -> 回车 ----------------
            launch = open_app_via_search(vm, mon)
            m = launch["search"]
            check("L2 开始菜单搜索 monitor -> 回车（%s）" % NEEDLE_SEARCH, launch["ok"],
                  "菜单打开=%s 搜索落地=%s 逐键=%s 重试=%s；hits/first/app=%s"
                  % (launch["menu"], launch["searched"], launch["typed"]["typed"],
                     launch["typed"]["retries"],
                     ("%s/%s/%s" % (m.group(1), m.group(2), m.group(3))) if m else "（无 search 行）"))

            wait_app = min(args.timeout, 180)
            if args.expect == "ring3":
                judge_ring3(vm, mon, tmp, base, launch, wait_app)
            else:
                judge_builtin(vm, mon, tmp, base, launch, wait_app)
    finally:
        if vm is not None:
            vm.close()                                # ★ 任何路径都把 QEMU 杀干净
        if args.keep:
            print("[tmp] 临时目录保留：%s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    # ---------------- 汇总 ----------------
    total = len(CHECKS)
    passed = sum(1 for c in CHECKS if c["pass"])
    result = "PASS" if (total and passed == total) else "FAIL"
    summary = {"mode": args.expect,
               "result": result,
               "pass": passed,
               "total": total,
               "failed": [c["name"] for c in CHECKS if not c["pass"]],
               "evidence": EVIDENCE,
               "checks": CHECKS}
    print("\n===== JSON 汇总 =====")
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    print("monitor_ev: %d/%d PASS（--expect %s）" % (passed, total, args.expect))
    if result != "PASS":
        print("失败项： " + ", ".join(summary["failed"]))
    print("RESULT=%s" % result)
    return 0 if result == "PASS" else 1


if __name__ == "__main__":
    sys.exit(main())
