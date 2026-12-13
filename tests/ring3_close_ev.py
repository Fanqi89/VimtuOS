#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/ring3_close_ev.py - 「点标题栏关闭按钮 ⇒ ring-3 应用真的退出」5 应用端到端证据

第二十五批的唯一验收对象。**修复本身由别人做**（把应用里那行
`if (e->ev.type == V64_WL_EV_CLOSE && e->surf == (uint32_t)g_surf)` 改成
`if (e->ev.type == V64_WL_EV_CLOSE)`），本文件只交"点关闭 ⇒ 真退出"的夹具。

    py -3 tests/ring3_close_ev.py                    # 5 个应用全跑
    py -3 tests/ring3_close_ev.py --app calc,about   # 只跑其中几个（单应用复跑用）

覆盖的 5 个应用（英文名 / 搜索词取自 kernel/app64.cpp:531-535 的注册表）：

    计算器       /bin/calc.elf      [CALC]  ver=1   搜索词 calc     en=Calculator
    扫雷         /bin/mines.elf     [MINE]  ver=1   搜索词 mines    en=Minesweeper
    任务管理器   /bin/taskmgr.elf   [TMGR]  ver=1   搜索词 tmgr     en=Task Manager
    系统监视器   /bin/monitor.elf   [MON]   ver=1   搜索词 monitor  en=System Monitor
    关于         /bin/about.elf     [ABOUT] ver=1   搜索词 about    en=About VimtuOS

===================== 驱动路径（每个应用完全一样）=====================
1) meta_l 打开开始菜单 —— 打点 `[START64] open why=win-key`
2) 逐键打入搜索词（每键 ~0.35 s）—— 打点 `[START64] search q=<词> hits=<n> first=<en>`
3) ret 启动 —— 打点 `[START64] launch app=<id> via=search-enter name=<en> exec=<path>`
   与 `[<APP>] ver=1 pid=<p>`
4) 等 `[WL64] surface create id=<id> w=<w> h=<h> shm=0 pid=<p> … slot=<s> pos=<x>,<y>`，
   解析出 surface id / 宽 / 落点。
5) 点标题栏关闭按钮：屏幕坐标 `(x + w - 16, y + 12)`。
   几何依据 kernel/wl64.cpp:1294-1305 的 wl64_btn_hit64 —— 格子是
   `[fx+fw-1-90+60, fx+fw-1)`，即右起第 1..30 px 那一格 = 关闭（0=最小化 1=最大化 2=关闭）；
   竖直方向要求 `y ∈ [fy+1, fy+24)`（WL64_DECOR_H64 = 25）。
   （pos 是**装饰框**左上角：wl64_frame64 在非折叠/非最大化时就是 (x,y,w,h)。）

===================== 每个应用的判据（A..F，全中才算这个应用绿）=====================
  A 应用侧：`[<APP>] exit reason=close`
  B 内核侧：`[PROC64] exit pid=<同一 pid> code=0`（"进程真退出"；
    实测整行形如 `[PROC64] exit pid=26 code=0 cr3_released=1 pages_freed=394`）
  C 回收：  `[PROC64] reap pid=<同一 pid>`（僵尸被内核孤儿扫描收掉）
  D 合成器侧：`[WL64] ctl id=<surface id> pid=<同一 pid> action=close … destroyed=1`
  E Dock：  `[DOCK64] ext-del surf=<surface id>`
  F 反证：  **不得**出现 `[<APP>] exit reason=loop`
    （那是 dispatch 循环跑满次数才走的分支 —— 出现它就说明"点关闭"根本没被处理，
      窗口摘掉了但进程还活着）
  另外每个应用还记进场证据：开始菜单 open / search / launch / `<APP> ver=1 pid` /
  `surface create`（pid 必须与 ver 行一致，否则后面的 A..E 全部按红算）。
  全局：全程不得出现 `PANIC` / `TRIPLE FAULT`。

时间窗：点下去之后每次等 A 用 8 s（`--close-win` 可调，规格 8~20 s），最多点 3 次
（第一次点击可能落在装饰框边缘 / 被别的东西吃掉，补点一次不算放宽判据 —— 判据始终是
"真的出现 reason=close"）。B..E 各自 20 s 轮询（`vm.wait_re`，绝不固定 sleep 猜）。

===================== 纪律 =====================
  * 期望串照代码原样抄，一个字符都不改。
  * 仓库里的 build64/sysdisk.img **只读**：先 copy 到临时目录再启动 QEMU。
  * 结束（含异常）一定杀掉 QEMU；**杀之前先抓串口日志**（否则 "无 PANIC" 会假绿）。
  * 不许放宽判据、不许把"没等到"写成 PASS：拿不到就红。

复用：tests/qemuhelp.py（login_desktop）、tests/viewer64_test.py（Vm / Monitor / Pad /
park / point_over / find_qemu）—— 不复制它们的实现。

退出码：0 = PASS；1 = FAIL；2 = 环境问题。
最末打印 `==== close: N/M PASS ====`、一行 JSON 汇总、一行 `RESULT=PASS` / `RESULT=FAIL`。
"""
import argparse
import json
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemuhelp as qh                     # noqa: E402  公共登录手势
import viewer64_test as v64               # noqa: E402  Vm / Monitor / Pad / point_over

DISK_SRC = os.path.join(ROOT, "build64", "sysdisk.img")

# 关闭按钮落点相对装饰框左上角的偏移（kernel/wl64.cpp:1294-1305 的 wl64_btn_hit64）
CLOSE_DX = -16          # 右起 30px 那一格（关闭）的中心偏左一点：x+w-16
CLOSE_DY = 12           # 标题带 [fy+1, fy+24) 的正中
CLICK_TRIES = 3         # 最多点 3 次（每次等 close_win 秒）
VER_WIN = 40            # 启动 -> `[<APP>] ver=1 pid=`
SURF_WIN = 30           # ver -> `[WL64] surface create`
CHK_WIN = 20            # A..E 各自的轮询上界（规格 8~20 s）

# 应用表：key / 中文名 / 英文名（注册表 en）/ exec / 日志 tag / 搜索词
# （kernel/app64.cpp:531-535 —— 搜索匹配的是 zh / en / alias 三个字段，
#   "calc" 命中 alias，"mines" 命中 en+alias，"tmgr" 只命中 alias，
#   "monitor" 命中 en 里的 Monitor + alias monitor-app，"about" 命中 en+alias）
APPS = [
    {"key": "calc", "zh": "计算器", "en": "Calculator", "exe": "/bin/calc.elf",
     "tag": "CALC", "word": "calc"},
    {"key": "mines", "zh": "扫雷", "en": "Minesweeper", "exe": "/bin/mines.elf",
     "tag": "MINE", "word": "mines"},
    {"key": "tmgr", "zh": "任务管理器", "en": "Task Manager", "exe": "/bin/taskmgr.elf",
     "tag": "TMGR", "word": "tmgr"},
    {"key": "monitor", "zh": "系统监视器", "en": "System Monitor", "exe": "/bin/monitor.elf",
     "tag": "MON", "word": "monitor"},
    {"key": "about", "zh": "关于", "en": "About VimtuOS", "exe": "/bin/about.elf",
     "tag": "ABOUT", "word": "about"},
]


def run_app(vm, mon, app, check, close_win):
    """跑一个应用：搜索 -> 启动 -> 等窗口 -> 点关闭 -> 判 A..F。

    返回 dict（写进 JSON 汇总用）；所有断言都进 check()，本函数不抛异常。
    """
    key, tag, word = app["key"], app["tag"], app["word"]
    info = {"app": key, "zh": app["zh"], "exe": app["exe"], "pid": -1,
            "surf": -1, "w": -1, "pos": None, "clicks": 0}

    # ---------- 1) 开始菜单（meta_l）----------
    n_open = vm.n()
    mopen = None
    for _ in range(3):
        mon.key("meta_l", wait=1.0)
        mopen = vm.wait_re(r"\[START64\] open why=win-key", 10, since=n_open)
        if mopen:
            break
    check("%s/开始菜单打开（[START64] open why=win-key）" % key, mopen is not None,
          mopen.group(0) if mopen else "3 次 meta_l 都没打开")
    if not mopen:
        return info                     # 菜单都打不开，后面每一步都无从谈起

    # ---------- 2) 逐键打入搜索词 ----------
    n_search = vm.n()
    msearch = None
    for attempt in range(3):
        if attempt:
            # 丢键（QEMU sendkey 在低帧率下会丢）会让 q= 变成别的串；清空重打，
            # 判据仍然是"必须看到 q=<完整词> 且 hits>=1"，不降标准。
            for _ in range(len(word) + 2):
                mon.key("backspace", wait=0.25)
        for ch in word:
            mon.key(ch, wait=0.35)
        msearch = vm.wait_re(r"\[START64\] search q=%s hits=(\d+)" % re.escape(word),
                             12, since=n_search)
        if msearch:
            break
    hits = int(msearch.group(1)) if msearch else -1
    info["search_hits"] = hits
    check("%s/搜索 q=%s 且 hits>=1" % (key, word),
          msearch is not None and hits >= 1,
          msearch.group(0) if msearch else "没等到 search 打点")
    if not msearch or hits < 1:
        # 搜索无命中 -> 回车什么都不会启动；先关掉菜单再交回（不让它吃掉下一个应用）
        mon.key("esc", wait=0.8)
        return info

    # ---------- 3) ret 启动 ----------
    n_launch = vm.n()
    mon.key("ret", wait=1.0)
    mlaunch = vm.wait_re(r"\[START64\] launch app=\d+ via=\S+ name=%s exec=%s"
                         % (re.escape(app["en"]), re.escape(app["exe"])),
                         15, since=n_launch)
    check("%s/开始菜单启动 %s（name=%s exec=%s）" % (key, app["zh"], app["en"], app["exe"]),
          mlaunch is not None, mlaunch.group(0) if mlaunch else "")

    mver = vm.wait_re(r"\[%s\] ver=1 pid=(\d+)" % tag, VER_WIN, since=n_launch)
    pid = int(mver.group(1)) if mver else -1
    info["pid"] = pid
    check("%s/应用进场 [%s] ver=1 pid=<n>" % (key, tag), mver is not None,
          mver.group(0) if mver else "")

    # ---------- 4) 窗口进内核 surface 表 ----------
    msurf = vm.wait_re(r"\[WL64\] surface create id=(\d+) w=(\d+) h=(\d+) shm=\d+ "
                       r"pid=%d px=\d+ fmt=\d+ slot=\d+ pos=(-?\d+),(-?\d+)" % pid,
                       SURF_WIN, since=n_launch)
    sid, w = (-1, -1)
    pos = None
    if msurf:
        sid, w = int(msurf.group(1)), int(msurf.group(2))
        pos = (int(msurf.group(4)), int(msurf.group(5)))
    info["surf"], info["w"], info["pos"] = sid, w, pos
    check("%s/窗口进 surface 表且 pid 与 ver 行一致（id=%d w=%d pos=%s）" % (key, sid, w, pos),
          msurf is not None and pid > 0,
          msurf.group(0) if msurf else "没等到 surface create（pid=%d）" % pid)
    if not msurf:
        return info                     # 没有窗口就没有"点关闭"这件事

    # ---------- 5) 点标题栏关闭按钮（最多 3 次，每次等 close_win 秒）----------
    n_close = vm.n()
    mexit = None
    for _ in range(CLICK_TRIES):
        v64.point_over(mon, pos[0] + w + CLOSE_DX, pos[1] + CLOSE_DY)
        info["clicks"] += 1
        mexit = vm.wait_re(r"\[%s\] exit reason=close" % tag, close_win, since=n_close)
        if mexit:
            break
    check("%s/A 应用侧退出 [%s] exit reason=close（点了 %d 次）"
          % (key, tag, info["clicks"]), mexit is not None,
          mexit.group(0) if mexit else "没等到 reason=close")

    # ---------- 6) B..E：内核侧三条 + 合成器侧两条 ----------
    mpexit = vm.wait_re(r"\[PROC64\] exit pid=%d code=0" % pid, CHK_WIN, since=n_close)
    check("%s/B 内核侧进程真退出（[PROC64] exit pid=%d code=0）" % (key, pid),
          mpexit is not None, mpexit.group(0) if mpexit else "")

    mreap = vm.wait_re(r"\[PROC64\] reap pid=%d\b" % pid, CHK_WIN, since=n_close)
    check("%s/C 槽位回收（[PROC64] reap pid=%d）" % (key, pid),
          mreap is not None, mreap.group(0) if mreap else "")

    mctl = vm.wait_re(r"\[WL64\] ctl id=%d pid=%d action=close\b[^\n]*destroyed=1"
                      % (sid, pid), CHK_WIN, since=n_close)
    check("%s/D 合成器侧摘窗（[WL64] ctl id=%d pid=%d action=close … destroyed=1）"
          % (key, sid, pid), mctl is not None, mctl.group(0) if mctl else "")

    mdel = vm.wait_re(r"\[DOCK64\] ext-del surf=%d\b" % sid, CHK_WIN, since=n_close)
    check("%s/E Dock 摘掉运行项（[DOCK64] ext-del surf=%d）" % (key, sid),
          mdel is not None, mdel.group(0) if mdel else "")

    # F 是反证：`reason=loop` 与 `reason=close` 是两个 return 分支，互斥。
    # 等一下再读一遍，避免"刚好还没刷出来"的误判绿。
    time.sleep(1.5)
    mloop = re.search(r"\[%s\] exit reason=loop" % tag, vm.log()[n_launch:])
    check("%s/F 反证：没有 [%s] exit reason=loop（否则就是窗口摘了进程没退）" % (key, tag),
          mloop is None, mloop.group(0) if mloop else "")

    # ---------- 7) 等这个窗口真的没了，再进下一个应用 ----------
    vm.wait_re(r"\[WL64\] surface destroy id=%d\b" % sid, 15, since=n_close)
    v64.park(mon)                       # 光标回车屏幕左上，别落在下一个窗口上
    time.sleep(1.0)
    return info


def qemu_leftover():
    """结束前看一眼有没有残留的 QEMU 进程（有就如实打一行警告，不改判定）。"""
    try:
        import subprocess
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq qemu-system-x86_64.exe"],
            capture_output=True, text=True, errors="replace").stdout
        return "qemu-system-x86_64.exe" in out
    except Exception:                                           # noqa: BLE001
        return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=5641)
    ap.add_argument("--timeout", type=int, default=1800)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--app", default=None,
                    help="只跑这几个（逗号分隔）：calc,mines,tmgr,monitor,about")
    ap.add_argument("--close-win", type=int, default=8,
                    help="每次点关闭之后等 reason=close 的秒数（规格 8~20）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="replace")
        except Exception:                                  # noqa: BLE001
            pass

    # ---- 选应用（--app 过滤；名字不认识就如实报环境错）----
    apps = APPS
    if args.app:
        want = [x.strip() for x in args.app.split(",") if x.strip()]
        by_key = {}
        for a in APPS:
            by_key[a["key"]] = a
            by_key[a["tag"].lower()] = a
        picked, bad = [], []
        for x in want:
            a = by_key.get(x.lower())
            (picked if a else bad).append(a if a else x)
        if bad:
            sys.stderr.write("不认识的 --app：%s（可选：%s）\n"
                             % (",".join(map(str, bad)), ",".join(a["key"] for a in APPS)))
            return 2
        seen, apps = set(), []
        for a in picked:
            if a["key"] in seen:
                continue
            seen.add(a["key"])
            apps.append(a)
        if not apps:
            sys.stderr.write("--app 过滤之后没有要跑的应用\n")
            return 2

    qemu = v64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2
    if not os.path.exists(DISK_SRC):
        sys.stderr.write("缺少 %s（先跑 bash build64.sh）\n" % DISK_SRC)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_close_")
    disk = os.path.join(tmp, "disk.img")
    # ★ 绝不直接启动构建产物（它会被写回）：先复制一份再启动 QEMU
    shutil.copyfile(DISK_SRC, disk)
    print("[close] 夹具盘：%s（从 build64/sysdisk.img 复制，%d B）"
          % (disk, os.path.getsize(disk)))

    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        cond = bool(cond)
        state["ok"] = state["ok"] and cond
        checks.append({"name": name, "ok": cond})
        print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                               ("  " + detail) if detail else ""))
        return cond

    vm = None
    mon = None
    final_log = ""
    report = {"apps": [], "disk": disk}
    try:
        vm = v64.Vm(qemu, disk, args.port, os.path.join(tmp, "serial.log"),
                    "vimtu-close", args.timeout)
        mon = v64.Monitor(args.port)
        qh.login_desktop(mon, vm.log, vm.proc, timeout=min(args.timeout, 200))
        check("桌面就绪 [GUI64] ready",
              vm.wait_re(r"\[GUI64\] ready", min(args.timeout, 240)) is not None)

        for app in apps:
            print("[close] ---- %s（%s，搜索词 %s）----" % (app["zh"], app["exe"], app["word"]))
            report["apps"].append(run_app(vm, mon, app, check, max(8, args.close_win)))

        # ★ PANIC 判据必须在**杀 QEMU 之前**抓日志（finally 里也行，但这里先抓一次更直观）
        final_log = vm.log()
        check("全程无 PANIC / TRIPLE FAULT",
              ("PANIC" not in final_log) and ("TRIPLE FAULT" not in final_log))
    except Exception as e:                                  # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("夹具自身异常：%s" % e, False)
    finally:
        # ★ 杀之前先把串口日志抓下来（否则"无 PANIC"会假绿）
        if vm is not None:
            try:
                if not final_log:
                    final_log = vm.log()
                with open(os.path.join(tmp, "serial_final.log"), "w",
                          encoding="utf-8", errors="replace") as f:
                    f.write(final_log)
            except Exception:                               # noqa: BLE001
                pass
            try:
                vm.stop()
            except Exception:                               # noqa: BLE001
                pass
        if args.keep:
            print("[close] --keep：保留夹具目录 %s" % tmp)
        if qemu_leftover():
            print("[close] 警告：仍有 qemu-system-x86_64 进程存活")

    passed = state["ok"]
    npass = sum(1 for c in checks if c["ok"])
    print("\n==== close: %d/%d PASS ====" % (npass, len(checks)))
    report["pass"], report["total"] = npass, len(checks)
    report["checks"] = checks
    print(json.dumps(report, ensure_ascii=False))
    print("RESULT=%s" % ("PASS" if passed else "FAIL"))
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
