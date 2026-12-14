#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/sm_grid_expand_ev.py - 「开始菜单固定格扩容 2x4=8 -> 2x5=10」端到端证据

本批（第二十六批）的验收对象 = kernel/theme64.h 里那两个 Token：
    THEME64_SM_TILE_COLS = 2   （kernel/theme64.h:183）
    THEME64_SM_TILE_ROWS = 4 -> 5   （kernel/theme64.h:184，★ 本批：固定格 2x4=8 -> 2x5=10）
    THEME64_SM_H         = 420 -> 482（kernel/theme64.h:168，+62 = 一格 TILE_H，给第 5 行腾地方）

同一个夹具要能跑**两种镜像**，所以格数由参数给、**不写死**：

    py -3 tests/sm_grid_expand_ev.py --expect-cells 10    # 扩容后镜像（本批要交的证据）
    py -3 tests/sm_grid_expand_ev.py --expect-cells 8     # 单变量反向对照：撤扩容回 2x4=8

反向对照的做法（不进本文件，组长手工）：把 kernel/theme64.h 的 THEME64_SM_TILE_ROWS 改回 4、
THEME64_SM_H 改回 420 -> 整构建 -> `--expect-cells 8` 再跑一遍；判据一条都不改。

===================== 打点格式（照源码抄，不是我编的）=====================
1) [START64] init —— kernel/startmenu64.cpp:858-879（log_init64，开机打一次）
   `[START64] init screen=<fw>x<fh> menu=<W>x<H> r_top=<n> r_bottom=<n> gap_dock=<n> icons=line width=<n> anchors=menu search=apps`
   → 屏幕尺寸与菜单尺寸的唯一真源（本夹具只打印它，几何主用 geom 行）。
2) [START64] grid apps=… cells=… —— kernel/startmenu64.cpp:580-593（sm_sync_apps64 尾部）
   `[START64] grid apps=<g_view_n> cells=<COLS*ROWS>` + 前 cells 格每格追加分隔符和 `<exec>`
   ★ 第一个分隔符是**一个空格**，其余是 ` | `（源码 `dbg64_str(i ? " | " : " ");`，见 :588），
     所以严格切法：先吃掉 `cells=<n>` 之后的第一个空格，再按 ` | ` 切。
   ★ 这条行**不需要开菜单**：sm_sync_apps64() 在开机初始化里就被调用（:963 / :990）。
3) [START64] grid cols=… —— kernel/startmenu64.cpp:1173-1189（首次开菜单时打一次）
   `[START64] grid cols=<COLS> rows=<ROWS> n=<sm_pinned_n64()> tile=<TILE_W>x<TILE_H> x=<grid_x> y=<grid_y>`
4) [START64] tile idx=… —— kernel/startmenu64.cpp:1190-1213（首次开菜单时，每个固定格一行）
   `[START64] tile idx=<i> app=<id 或 -1> name=<中文名> en=<英文名> x=<..> y=<..> w=<..> h=<..>`
   ★ en= 里有空格、有字母 x（"Text Editor"/"System Monitor"），必须用非贪婪
     `en=(.+?) x=([0-9]+)`（tests/startmenu64_test.py:531 那条教训）。
   ★ app= 可能打 **-1**（真卷应用 /bin/edit、/bin/netd 的 id<0，kernel/app64.cpp:541/:545），
     所以正则必须是 `(-?[0-9]+)`。
5) [START64] geom … —— kernel/startmenu64.cpp:1083-1111（首次开菜单时打一次）
   `[START64] geom x=<..> y=<..> w=<..> h=<..> bottom=<y+h> dock_top=<..> gap=<..> center=1 screen=<fw>x<fh> r_top=<n> r_bottom=<n>`
   → 菜单矩形 + Dock 顶边的真源（G6 用它，不自己算 Dock）。
6) [START64] open why=win-key x=… —— kernel/startmenu64.cpp:1065-1077（每次打开）
   → 驱动用的握手点。

格子的几何真源（kernel/startmenu64.cpp:686-692 / :767-774，G5 就按这个公式判）：
    grid_x64()      = sm_x() + sm_w() - THEME64_SM_PAD - TILE_W*COLS
    grid_y64()      = content_top64() = search_y + SEARCH_H + 12
    tile_x64(i)     = grid_x64() + (i % COLS) * TILE_W
    tile_y64(i)     = grid_y64() + (i / COLS) * TILE_H
    tile_rect 的 w  = TILE_W - 8，h = TILE_H - 6
    （w/h 恒等于 TILE_W-8 / TILE_H-6 —— 本夹具把这条当**附加信息**打印、不计入 PASS，
      免得内核哪天改了内缩量，把 G5 这条主判据（x/y 公式）搅浑。）

===================== 判据（G1..G8，全中才 PASS）=====================
  G1  格数：grid 行的 `cells == --expect-cells`（默认 10；撤扩容镜像用 8）
  G2  tile 行数 == min(apps, cells)，且 idx 连续 0..n-1 无缺
  G3  卷程序在格内：/bin/edit 与 /bin/netd 都出现在 grid 的 exec 列表里
      （kernel/app64.cpp:541 / :545 = builtin=1 且 id<0 的真卷应用）
  G4  ★本批主判据 共存：exec 列表里**同时**有
      ① 用户安装项（exec 串含 "/apps/store"，实际可能是 /apps/store.lnk）
      ② 至少一个已搬成 /bin/*.elf 的 APP_ID_* 卷 ELF
         （/bin/calc.elf、/bin/mines.elf、/bin/notepad.elf、/bin/taskmgr.elf、
           /bin/monitor.elf、/bin/about.elf —— kernel/app64.cpp:531-535, :544）
      命中不到就 FAIL，并把实际全部 exec 原文打出来给组长判；**不放宽**。
  G5  格子几何自洽：tile 的 x == grid_x + (i % cols) * TILE_W 且
      y == grid_y + (i / cols) * TILE_H（cols/TILE_W/TILE_H/grid_x/grid_y 取自
      `[START64] grid cols=…` 行）。取不到 -> 打印 UNVERIFIED 原因、**不当 PASS**。
  G6  所有 tile 都在菜单矩形内（x >= gx、x+w <= gx+gw、y >= gy、y+h <= gy+gh、y+h <= bottom）
      且不压 Dock（y+h < dock_top，dock_top 取自 geom 行）。取不到 -> UNVERIFIED。
  G7  像素：菜单真的画了 —— 整屏 new_dark_ink >= 300（口径与 tests/js_m3_test.py:130 同源：
      tol=30 / dark=200 / x、y 各隔 2 点采样；本文件自带一份实现，不 import 那个模块）。
  G8  全程不得出现 PANIC / TRIPLE FAULT。

只打印、不进 PASS：grid / init / geom / cols 行原文、全部 exec 条目（编号）、apps= 与 cells=
两个数、每条 tile 的 idx/app/name/坐标、以及 G5 的 w/h 附加信息。
（JSON 里 apps/cells = -1 表示"日志里没拿到这一行"，不是 0。）

===================== 纪律 =====================
  * 仓库里的 build64/sysdisk.img **只读**：先 shutil.copyfile 到临时目录，QEMU 只跑那份副本。
  * 结束（含异常）一定杀掉 QEMU，**杀之前先把串口日志抓下来**（否则 G8 会假绿）。
  * 不许把"没等到"写成 PASS：缺打点 = FAIL，或明确的 UNVERIFIED；两种都不计入 PASS，
    且 UNVERIFIED 一样把 RESULT 拉成 FAIL（"没验证"绝不等于"绿"）。
  * 驱动只做一件事：登录桌面后按 Win 键（meta_l）打开开始菜单 —— 不点鼠标，少一个变量。

退出码：0 = PASS；1 = FAIL（含 UNVERIFIED）；2 = 环境问题（缺 qemu / 缺镜像）。
最末打印 `==== smgrid: N/M PASS ====` + JSON 汇总 + `RESULT=PASS` / `RESULT=FAIL`。

复用 tests/explorer_text_ring3_ev.py 的骨架（argparse / 临时盘 / check 累加 / finally 先抓日志再
vm.stop()）、tests/viewer64_test.py 的 Vm / Monitor / find_qemu、tests/qemuhelp.py 的 login_desktop。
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

import qemuhelp as qh                     # noqa: E402
import viewer64_test as v64               # noqa: E402  Vm / Monitor / find_qemu

DISK_SRC = os.path.join(ROOT, "build64", "sysdisk.img")

# ---- 判据里用到的常量（全部来自源码，不是我挑的）----
VOL_APPS = ("/bin/edit", "/bin/netd")     # kernel/app64.cpp:541 / :545（builtin=1 且 id<0）
MOVED_ELF = (                             # 已搬到 /bin/*.elf 的 APP_ID_*（kernel/app64.cpp:531-535, :544）
    "/bin/calc.elf", "/bin/mines.elf", "/bin/notepad.elf",
    "/bin/taskmgr.elf", "/bin/monitor.elf", "/bin/about.elf",
)
# ★ 用户装进来的条目：/apps/store.lnk 里的 **exec** 是 `/bin/store`（不是 .lnk 的路径），
#   开始菜单 grid 行打的是 exec，所以这里要认 `/bin/store`。
#   （`/apps/store` 也一起认，兼容"exec 直接写 lnk 路径"的老写法）
USER_STORE_KEYS = ("/bin/store", "/apps/store")
USER_STORE = USER_STORE_KEYS[0]           # 仅用于日志文案

# ---- 打点正则（逐条对着 kernel/startmenu64.cpp 的行号抄的，见文件头）----
RE_INIT = (r"\[START64\] init screen=(\d+)x(\d+) menu=(\d+)x(\d+) r_top=(\d+) r_bottom=(\d+) "
           r"gap_dock=(\d+)")
RE_GRID_APPS = r"\[START64\] grid apps=(\d+) cells=(\d+)([^\r\n]*)"
RE_GRID_COLS = (r"\[START64\] grid cols=(\d+) rows=(\d+) n=(\d+) tile=(\d+)x(\d+) x=(\d+) y=(\d+)")
RE_TILE = (r"\[START64\] tile idx=(\d+) app=(-?\d+) name=(\S+) en=(.+?) "
           r"x=(\d+) y=(\d+) w=(\d+) h=(\d+)")
RE_GEOM = (r"\[START64\] geom x=(\d+) y=(\d+) w=(\d+) h=(\d+) bottom=(\d+) dock_top=(\d+) gap=(\d+) "
           r"center=1 screen=(\d+)x(\d+)")
RE_OPEN_KEY = r"\[START64\] (open|close) why=win-key"


def new_dark_ink(base, page, tol=30, dark=200):
    """相对基线**新出现的暗像素**个数（x/y 隔点采样）。

    口径与 tests/js_m3_test.py:130 / tests/explorer_text_ring3_ev.py:103 **逐行同源**
    （tol=30 / dark=200）：两帧同一像素任一通道差 > tol，且**新**那一帧 max(channel) < dark
    才计入。这里自带一份实现而不是 import js_m3_test —— 那条 import 会连带拉起
    dragdrop64_test / inject_home 一整串依赖。
    """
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


def open_start_menu(vm, mon, tries=4, wait_s=10.0):
    """按 Win 键直到**当前状态**是 open（QEMU sendkey 偶发丢键，而 Win 是 toggle 语义）。

    不靠 sleep 猜：每次按键后等**这次按键的** `[START64] open|close why=win-key` 打点落盘 ——
      * 出现 open  -> 成功返回；
      * 出现 close -> 这次把菜单关掉了（按之前它是开的），再按一次；
      * 什么都没出 -> 按键丢了，重试。
    返回 (ok, 最后一次看到的状态)。
    """
    last = None
    for _ in range(tries):
        n0 = vm.n()
        mon.key("meta_l", wait=1.5)
        t0 = time.time()
        seen = None
        while time.time() - t0 < wait_s:
            seg = vm.log()[n0:]
            m = None
            for mm in re.finditer(RE_OPEN_KEY, seg):
                m = mm
            if m is not None:
                seen = m.group(1)
                break
            time.sleep(0.25)
        last = seen
        if seen == "open":
            return True, last
    return (last == "open"), last


def qemu_leftover():
    try:
        import subprocess
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq qemu-system-x86_64.exe"],
            capture_output=True, text=True, errors="replace").stdout
        return "qemu-system-x86_64.exe" in out
    except Exception:                                          # noqa: BLE001
        return False


def last_match(rx, text):
    """取**最后一次**匹配（同一 boot 里重置 gen 后可能重打；最后一次 = 最终状态）。"""
    m = None
    for mm in re.finditer(rx, text):
        m = mm
    return m


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect-cells", type=int, default=10,
                    help="期望的固定格数（扩容后 10；撤扩容反向对照镜像用 8）")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=5643)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="replace")
        except Exception:                                      # noqa: BLE001
            pass

    qemu = v64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2
    if not os.path.exists(DISK_SRC):
        sys.stderr.write("缺少 %s（先跑 bash build64.sh）\n" % DISK_SRC)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_smgrid_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(DISK_SRC, disk)
    print("[smgrid] 夹具盘：%s（从 build64/sysdisk.img 复制，%d B）"
          % (disk, os.path.getsize(disk)))
    # ★ 现场事实（第二十六批实测）：**出厂镜像里没有 /apps/store.lnk** ——
    #   那个 .lnk 是 store_min64_test 的夹具产物（store_resize64_test.write_store_lnk）。
    #   而本批要证的正是"**用户装的应用** + 已搬卷程序能同时进固定格"，所以这里必须把
    #   同一份 .lnk 注入到**临时副本**里（不动仓库镜像、不动产品代码），否则 G4 会
    #   "因为镜像里本来就没有它"而红 —— 那是夹具缺数据，不是产品缺功能。
    lnk_ok = inject_store_lnk(disk)
    print("[smgrid] 期望固定格数 --expect-cells=%d" % args.expect_cells)

    checks = []
    state = {"ok": True, "unverified": []}

    def check(name, cond, detail="", unverified=False):
        cond = bool(cond) and not unverified
        state["ok"] = state["ok"] and cond
        checks.append((name, cond))
        if unverified:
            state["unverified"].append(name)
            tag = "UNVERIFIED"
        else:
            tag = "PASS" if cond else "FAIL"
        print("  [%s] %s%s" % (tag, name, ("  " + detail) if detail else ""))
        return cond

    vm = None
    mon = None
    info = {"expect_cells": args.expect_cells, "img": "build64/sysdisk.img（临时副本）"}
    final_log = ""
    try:
        # 夹具数据先核对（/apps/store.lnk 是否真的注进去了）—— 它决定 G4 是否有意义
        check("夹具数据：/apps/store.lnk 已注入临时盘（exec=/bin/store）", lnk_ok,
              "inject_store_lnk() 返回值=%s" % lnk_ok)
        vm = v64.Vm(qemu, disk, args.port, os.path.join(tmp, "serial.log"),
                    "vimtu-smgrid", args.timeout)
        mon = v64.Monitor(args.port)
        qh.login_desktop(mon, vm.log, vm.proc, timeout=min(args.timeout, 200))
        check("桌面就绪 [GUI64] ready", vm.wait_re(r"\[GUI64\] ready", args.timeout) is not None)

        # ---------- 基线像素（开始菜单**还没开**）----------
        time.sleep(1.2)
        base_ppm = os.path.join(tmp, "base.ppm")
        mon.shot(base_ppm)
        time.sleep(0.3)
        mon.shot(base_ppm)

        # ---------- 驱动：Win 键打开开始菜单 ----------
        opened, why = open_start_menu(vm, mon)
        check("Win 键打开开始菜单（[START64] open why=win-key）", opened,
              "最后一次按键的结果=%s" % why)

        # 首次打开时会打一批"一次性"行（geom / apps / list / grid cols / tile / search box…）。
        # 串口 -serial file: 有 1~3s 落盘延迟，所以先等关键行出现，再整体重读一遍。
        vm.wait_re(r"\[START64\] grid cols=", 25)
        vm.wait_re(r"\[START64\] tile idx=0\b", 25)
        time.sleep(1.2)
        log = vm.log()

        # ==================== 解析（格式见文件头，逐条对过源码行号）====================
        minit = last_match(RE_INIT, log)
        mgeom = last_match(RE_GEOM, log)
        mcols = last_match(RE_GRID_COLS, log)
        mgrid = last_match(RE_GRID_APPS, log)

        apps = int(mgrid.group(1)) if mgrid else -1
        cells = int(mgrid.group(2)) if mgrid else -1
        execs = []
        if mgrid:
            tail = mgrid.group(3).strip()
            # kernel/startmenu64.cpp:588 —— 第一个分隔符是单个空格，其余是 " | "
            if tail:
                execs = [e.strip() for e in tail.split(" | ") if e.strip()]

        # tile 行：同一 boot 内 gen 变了会重打，按 idx 去重（以最后一次为准）
        tile_map = {}
        for mm in re.finditer(RE_TILE, log):
            i = int(mm.group(1))
            tile_map[i] = {
                "idx": i,
                "app": int(mm.group(2)),
                "name": mm.group(3),
                "en": mm.group(4),
                "x": int(mm.group(5)), "y": int(mm.group(6)),
                "w": int(mm.group(7)), "h": int(mm.group(8)),
            }
        idxs = sorted(tile_map.keys())

        # ==================== 只打印、不进 PASS 的现场事实 ====================
        print("  ---- 现场事实（只打印，不参与 PASS 判定）----")
        print("      init 行原文：%s" % (minit.group(0).strip() if minit else "（无）"))
        print("      geom 行原文：%s" % (mgeom.group(0).strip() if mgeom else "（无）"))
        print("      cols 行原文：%s" % (mcols.group(0).strip() if mcols else "（无）"))
        print("      grid 行原文：%s" % (mgrid.group(0).strip() if mgrid else "（无）"))
        print("      apps=%s  cells=%s  （--expect-cells=%d）"
              % (apps if apps >= 0 else "?", cells if cells >= 0 else "?", args.expect_cells))
        if mcols:
            print("      cols=%s rows=%s n=%s tile=%sx%s grid=(%s,%s)"
                  % tuple(mcols.groups()))
        if execs:
            for k, e in enumerate(execs):
                print("        exec[%d] = %s" % (k, e))
        else:
            print("        exec 列表：空（拿不到 grid 行的 exec 部分）")
        if idxs:
            for i in idxs:
                t = tile_map[i]
                print("        tile idx=%d app=%d name=%s en=%s x=%d y=%d w=%d h=%d"
                      % (t["idx"], t["app"], t["name"], t["en"],
                         t["x"], t["y"], t["w"], t["h"]))
        else:
            print("        tile 行：一条都没有")

        info.update({
            "apps": apps, "cells": cells, "exec": execs,
            "tiles": len(idxs), "exec_n": len(execs),
            "screen": ([int(minit.group(1)), int(minit.group(2))] if minit else None),
        })

        # ==================== G1 格数 ====================
        print("  == G1..G8 ==")
        if mgrid is None:
            check("G1 格数 cells == %d" % args.expect_cells, False,
                  "缺 `[START64] grid apps=<n> cells=<cells> …` 一行"
                  "（kernel/startmenu64.cpp:580-593）-> 无法取证，判 FAIL 不判 PASS")
        else:
            check("G1 格数 cells == %d" % args.expect_cells, cells == args.expect_cells,
                  "原文：%s" % mgrid.group(0).strip())

        # ==================== G2 tile 行数 / idx 连续 ====================
        if mgrid is None:
            check("G2 tile 行数 == min(apps, cells) 且 idx 连续 0..n-1", False,
                  "缺 grid 行的 apps=/cells= -> 无法取证")
        else:
            n_expect = min(apps, cells)
            ok2 = (len(idxs) == n_expect) and (idxs == list(range(n_expect)))
            check("G2 tile 行数 == min(apps, cells) = %d，idx 连续 0..%d"
                  % (n_expect, n_expect - 1), ok2,
                  "实际 %d 条 tile，idx=%s" % (len(idxs), idxs))
            info["n_expect"] = n_expect

        # ==================== G3 卷程序在格内 ====================
        hit_edit = VOL_APPS[0] in execs
        hit_netd = VOL_APPS[1] in execs
        check("G3 卷程序在格内（%s 与 %s 都在 grid exec 列表里）" % VOL_APPS,
              hit_edit and hit_netd,
              "/bin/edit=%s  /bin/netd=%s（exec 共 %d 条，见上方编号列表）"
              % (hit_edit, hit_netd, len(execs)))

        # ==================== G4 ★共存（本批主判据）====================
        store_hits = [e for e in execs if any(k in e for k in USER_STORE_KEYS)]
        elf_hits = [e for e in execs if e in MOVED_ELF]
        if not execs:
            check("G4 共存：用户安装项（含 %s）+ 已搬 /bin/*.elf 同在固定格" % USER_STORE,
                  False, "拿不到 grid 行的 exec 列表 -> 无法取证")
        else:
            check("G4 共存：用户安装项（含 %s）+ 已搬 /bin/*.elf 同在固定格" % USER_STORE,
                  bool(store_hits) and bool(elf_hits),
                  "用户安装项命中=%s；已搬 ELF 命中=%s；**实际全列表见上方 exec[0..%d]**"
                  % (store_hits if store_hits else "无",
                     elf_hits if elf_hits else "无", len(execs) - 1))
        info["store_hits"] = store_hits
        info["elf_hits"] = elf_hits

        # ==================== G5 格子几何自洽 ====================
        if mcols is None or not tile_map:
            check("G5 格子几何自洽（x = grid_x + (i % cols)*TILE_W，y = grid_y + (i/cols)*TILE_H）",
                  False,
                  "UNVERIFIED：%s" % ("缺 `[START64] grid cols=…` 行"
                                      if mcols is None else "没有 tile 行"),
                  unverified=True)
        else:
            cols = int(mcols.group(1))
            tW, tH = int(mcols.group(4)), int(mcols.group(5))
            gx, gy = int(mcols.group(6)), int(mcols.group(7))
            info.update({"cols": cols, "rows": int(mcols.group(2)), "n": int(mcols.group(3)),
                         "tile_w": tW, "tile_h": tH, "grid_x": gx, "grid_y": gy})
            bad = []
            for i in idxs:
                t = tile_map[i]
                ex_x = gx + (i % cols) * tW
                ex_y = gy + (i // cols) * tH
                if t["x"] != ex_x or t["y"] != ex_y:
                    bad.append("idx=%d x=%d(期望 %d) y=%d(期望 %d)"
                               % (i, t["x"], ex_x, t["y"], ex_y))
            check("G5 格子几何自洽（x/y = grid 公式，kernel/startmenu64.cpp:686-692）",
                  not bad,
                  "cols=%d TILE=%dx%d grid=(%d,%d)；偏差：%s"
                  % (cols, tW, tH, gx, gy, bad if bad else "无"))
            # 附加信息（不计入 PASS）：w/h 恒等于 TILE_W-8 / TILE_H-6（kernel/startmenu64.cpp:771-772）
            wh_bad = [i for i in idxs
                      if tile_map[i]["w"] != tW - 8 or tile_map[i]["h"] != tH - 6]
            print("      （附加、不计入 PASS）w==TILE_W-8 且 h==TILE_H-6：%s"
                  % ("全部符合" if not wh_bad else "不符合的 idx=%s" % wh_bad))

        # ==================== G6 全在菜单内、不压 Dock ====================
        if mgeom is None or not tile_map:
            check("G6 所有 tile 在菜单矩形内且不压 Dock", False,
                  "UNVERIFIED：%s" % ("缺 `[START64] geom …` 行"
                                      if mgeom is None else "没有 tile 行"),
                  unverified=True)
        else:
            gx, gy, gw, gh = (int(mgeom.group(i)) for i in range(1, 5))
            gbottom, docktop = int(mgeom.group(5)), int(mgeom.group(6))
            info.update({"menu": [gx, gy, gw, gh], "menu_bottom": gbottom,
                         "dock_top": docktop})
            bad6 = []
            for i in idxs:
                t = tile_map[i]
                r, b = t["x"] + t["w"], t["y"] + t["h"]
                prob = []
                if t["x"] < gx or r > gx + gw:
                    prob.append("水平越界 x=%d..%d" % (t["x"], r))
                if t["y"] < gy or b > gy + gh:
                    prob.append("竖直越界 y=%d..%d" % (t["y"], b))
                if b > gbottom:

                    prob.append("越过菜单底边 %d>%d" % (b, gbottom))
                if b >= docktop:
                    prob.append("压 Dock %d>=dock_top %d" % (b, docktop))
                if prob:
                    bad6.append("idx=%d %s" % (i, "，".join(prob)))
            check("G6 所有 tile 在菜单内（bottom=%d）且不压 Dock（dock_top=%d）"
                  % (gbottom, docktop), not bad6,
                  "违规：%s" % (bad6 if bad6 else "无"))

        # ==================== G7 像素：菜单真的画出来了 ====================
        best = -1
        try:
            for k in range(3):
                time.sleep(0.9)
                p = os.path.join(tmp, "menu_%d.ppm" % k)
                mon.shot(p)
                best = max(best, new_dark_ink(base_ppm, p, tol=30, dark=200))
            info["new_dark_ink"] = best
            check("G7 菜单真的上屏（整屏 new_dark_ink=%d >= 300）" % best, best >= 300)
        except Exception as e:                                 # noqa: BLE001
            check("G7 菜单真的上屏（整屏 new_dark_ink >= 300）", False,
                  "像素口径不可用（PIL）：%s" % e)

        # ==================== G8 PANIC / TRIPLE FAULT ====================
        final_log = vm.log()
        mpanic = re.search(r"[^\r\n]*(PANIC|TRIPLE FAULT)[^\r\n]*", final_log)
        check("G8 全程无 PANIC / TRIPLE FAULT", mpanic is None,
              mpanic.group(0).strip() if mpanic else "日志里没有出现")
    except Exception as e:                                     # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("夹具自身异常：%s" % e, False)
    finally:
        # ★ 先抓串口再杀 QEMU：反过来的话后面读到的日志可能是空的（PANIC 判据会假绿）
        if vm is not None:
            try:
                if not final_log:
                    final_log = vm.log()
            except Exception:                                  # noqa: BLE001
                pass
            try:
                vm.stop()
            except Exception:                                  # noqa: BLE001
                pass
        if args.keep:
            print("[smgrid] --keep：保留夹具目录 %s" % tmp)
        if qemu_leftover():
            print("[smgrid] 警告：仍有 qemu-system-x86_64 进程存活")

    passed = state["ok"]
    npass = sum(1 for _, c in checks if c)
    info["unverified"] = state["unverified"]
    print("\n==== smgrid: %d/%d PASS ====" % (npass, len(checks)))
    if state["unverified"]:
        print("[smgrid] 未验证（按纪律不算 PASS，RESULT 判 FAIL）：%s"
              % "、".join(state["unverified"]))
    print(json.dumps(info, ensure_ascii=False))
    print("RESULT=%s" % ("PASS" if passed else "FAIL"))
    return 0 if passed else 1



def inject_store_lnk(disk_path):
    """把 store_min 用的那份 **/apps/store.lnk** 注入**临时盘副本**（不动仓库镜像、不动产品代码）。

    为什么需要它（第二十六批实测事实）：出厂 build64/sysdisk.img 里**没有**这条 .lnk ——
    它一直是 store_min64_test 的夹具产物（`store_resize64_test.write_store_lnk`，内容
    `name=应用商店 / en=App Store / exec=/bin/store / icon=files`）。本批要证"**用户装的应用**
    + 已搬卷程序能同时进固定格"，就必须先有这条"用户装的"数据，否则 G4 会因为镜像里本来
    就没有它而红 —— 那是夹具缺数据，不是产品缺功能。

    实现走的是构建期同一套卷编辑器（tools/tcc_pack_win.py 的 VolumeEdit，与
    tools/fontdemo_pack_win.py 装 /bin/*.elf 用的是同一个东西），只改主分区那一段字节。
    """
    try:
        import importlib.util
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "tccpack", os.path.join(ROOT, "tools", "tcc_pack_win.py"))
        TP = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(TP)

        base = MS.PART_MAIN_LBA * 512
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[smgrid] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        text = "name=应用商店\nen=App Store\nexec=/bin/store\nicon=files\n".encode("utf-8")
        ed.put("/apps/store.lnk", text, mode=0o644)
        out = ed.finish()
        if len(out) != len(vol):
            print("[smgrid] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[smgrid] 已注入 /apps/store.lnk（%d B，exec=/bin/store）" % len(text))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[smgrid] 注入失败：%s" % e)
        return False


if __name__ == "__main__":
    raise SystemExit(main())
