#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/ctrl_o_text_ev.py - 资源管理器 Ctrl+O（用其它程序打开）**文本分支走同一条 ring-3 记事本通道**

============================ 为什么单开一个夹具 ============================
第二十四批把「Ctrl+O 面板里选一个应用 -> 文本文件」这条分支也改成了
    exp_route_spawn64("text-openwith", "/bin/notepad.elf", g_ow_path)      # explorer64.cpp:2560
但当时**只验了双击入口**（tests/explorer_text_ring3_ev.py），这一段标了 UNVERIFIED。
本夹具只补这一段：**独立端到端取证**，并且**不许**拿双击入口（`route=text`）的打点抵扣 ——
判据 H7 就是为了这条诚实性立的。

一个额外产出（读源码看出、本夹具把它变成会红的判据）：
Ctrl+O 面板的应用清单**取不到「记事本」这一项**，见下面「现场事实」第 4 条与判据 H1b。
本夹具不会替内核掩盖这件事：找不到就红，不猜 idx。

=============================== 驱动路径 ===============================
登录桌面([GUI64] ready) -> meta_l + '2' 开文件管理器([APP] mypc opened) ->
点 C: 卡片回车进盘根([UI] explorer nav path=/) -> 点 Pictures 回车进 /Pictures ->
点 notes.txt 图标格**只选中、不回车**（Pad 的一次点击 = 选中 + 置顶；绝不触发双击） ->
记 n0 -> **Ctrl+O** 开面板 -> NAV_DOWN 按 idx 次 -> 回车提交。

（鼠标走 tests/viewer64_test.py 的 Pad：光标先顶到 (0,0)，再按内核累加器模型精确位移，
  每次点击读回 `[UI] explorer click … hit=item:N` 当**真值**纠偏，最多 5 轮。）

===================== 现场事实（读 kernel 源码确认，本轮未跑）=====================
  1. Ctrl+O = 控制字符 **0x0F**：explorer64.cpp:4013 `case 0x0F:` -> `exp_openwith_begin(g_sel)`
     （前置条件 explorer64.cpp:4014：`g_mode == 1 && g_sel >= 0 && g_sel < g_items`，
      也就是必须已经在某个卷的目录视图里、且有一个条目被选中 —— 本夹具正是这么驱动的）。
  2. 面板默认选中项 **第 0 项**：`g_ow_sel = 0`（explorer64.cpp:2459）。
     NAV_DOWN 的处理：explorer64.cpp:3973 `if (uc == 0xFE) g_ow_sel = (g_ow_sel + 1) % g_ow_n;`
     所以"选中 idx=k"= 按 k 次 NAV_DOWN。
  3. NAV_DOWN 的键名/键码：kernel/input.cpp:113 `#define NAV_DOWN 0xFE`；
     kernel/input.cpp:219 `else if (sc == 0x50) kbd_push(NAV_DOWN);   // 下方向`
     （E0 50 = 下方向键的扫描码集 1 码）。**QEMU 侧对应 `sendkey down`**，
     本夹具走 `mon.key("down")`（仓库里所有方向键驱动都是这个口径，见 tests/dock64_test.py:338 等）。
  4. ★ 面板清单的来源是 **session64 的应用表**（explorer64.cpp 的 `exp_openwith_begin`，
     `for id = 1 … SESS64_APP_ID_MAX`），名字取自 session64.cpp 的 `kApps[]`。
     **第二十七批已修**（第二十五批时这里是缺口）：`kApps[]` 补了 `notepad` 一条（共 10 条），
     `SESS64_APPS_MAX` / `SESS64_APP_ID_MAX` = 10（session64.h:30），
     面板数组 `EXP_OW_LIST_MAX` = 10（explorer64.cpp:2406）。
     ⇒ 现在面板里**能**挑到「记事本」（label = `notepad`，id = 10）。
     选它之后仍走"按文件 kind"的文本分支（见下面第 5 条），所以 H2..H6 的判据不受影响。
     **反向对照**（只撤 `kApps[]` 那一条 + 重建）：预期 **H1b 红、H2..H6 仍绿** ——
     即"面板挑不到记事本，但文本分支照样走得通"。
  5. 提交后的文本分支（explorer64.cpp:2554-2575）**按文件 kind 分支、不看选中的应用 id**：
     `g_ow_kind == VFS64_KIND_TEXT` 就 spawn /bin/notepad.elf，然后打
     `[UI] explorer openwith run … rc=0 (ring3: /bin/notepad.elf)` + `openwith close why=notepad`。

===================== 判据（H1..H7，全中才 PASS）=====================
  H1  `[UI] explorer openwith name=notes.txt kind=text apps=<N>`，N > 0
      （app 清单的条数 H1b 另起一条核；H1c 还会核"列表行数 == apps=N"）
  H1b 面板里能选到「记事本」（label 含"记事本"或"Notepad"）—— 找不到就 = FAIL，**不猜 idx**
  H1c `[UI] explorer openwith app idx=… id=… name=…` 的行数 == apps=N
      （idx -> label 的映射可信，H3 的 app/appname 才有意义）
  H2  **走同一条启动通道**：
      `[UI] explorer route spawn app=/bin/notepad.elf pid=<p> arg=/Pictures/notes.txt`
  H3  `[UI] explorer openwith run name=notes.txt app=<id> appname=<label> rc=0 (ring3: /bin/notepad.elf)`
      且 <id>/<label> == 面板里被选中那一项（不是随便哪个 app）
  H4  `[NPAD] open path=/Pictures/notes.txt bytes=19 ok=1 reason=none`
      —— 应用自己按自有 ABI（open 6 / read 7 / close 8）把文件读进来了
  H5  `[WL64] surface create … w=620 h=420 … pid=<H2 的 pid> … pos=<x>,<y>`
  H6  像素：整屏 `new_dark_ink >= 300`（连拍 3 帧取最大；基线 = 按 Ctrl+O **之前**那一屏）；
      窗内文本区暗像素 `>= 60`，区域 x ∈ [pos.x+10, pos.x+300]、y ∈ [pos.y+31, pos.y+75]
      （实际取 x 宽 290 / y 高 44 的**子集**，与 tests/explorer_text_ring3_ev.py 的 E9 同口径 —— 只严不松）
  H7  **不许借双击入口的证据**：从 n0 起**不得**出现
      `[UI] explorer route name=notes.txt ext=txt route=text`（双击入口独有的打点）。
      H7b 再收紧一层：点 notes.txt 那一下的片段里也不许出现 `[UI] explorer dbl src=item …`
      与 `[UI] explorer route name=notes.txt`（防止 Pad 的多轮点击误触双击）
  全程不得出现 `PANIC` / `TRIPLE FAULT`。

===================== 另打印（不进 PASS）=====================
  * `[NPAD] ver=1 …` 原文；`[NPAD] frame f=<n>` 的行数与最大 f；Ctrl+O 面板那条 `openwith app` 列表原文。

===================== 纪律 =====================
  * 期望串照代码原样抄，一个字符都不改。
  * 日志一律 `vm.wait_re(…)` 轮询，不用固定 sleep 猜；settle 只用于截图前等安静。
  * 仓库里的 build64/sysdisk.img **只读**：先 copy 到临时目录再启动 QEMU。
  * 结束（含异常）一定杀掉 QEMU；杀之前先把串口日志抓下来（否则 PANIC 判据会假绿）。
  * 拿不到就红；没有"没等到"的 PASS，没有编造的数字。

复用：tests/qemuhelp.py（login_desktop）、tests/viewer64_test.py（Vm / Monitor / Pad /
park / card_center / icon_cell / point_over）。new_dark_ink 口径与 tests/js_m3_test.py:130 同源
（tol=30 / dark=200 / x-y 隔点采样），本文件自带一份实现、不 import js_m3_test。

退出码：0 = PASS；1 = FAIL；2 = 环境问题。
最末打印 `==== ctrl-o: N/M PASS ====` + JSON 汇总 + 一行 `RESULT=PASS` / `RESULT=FAIL`。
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
import viewer64_test as v64               # noqa: E402  Vm / Monitor / Pad / 几何常量

DISK_SRC = os.path.join(ROOT, "build64", "sysdisk.img")
TARGET = "notes.txt"
TARGET_PATH = "/Pictures/notes.txt"
ORIG_BYTES = 19                          # 实测（出厂卷里 /Pictures/notes.txt = 19 B，root 0:0 0644）

# 面板里"记事本"这一项的 label 匹配（session64 的应用名是英文标识，见文件头「现场事实」第 4 条 ——
# 这条正则**不**放宽：找不到就是 H1b 红）
NP_LABEL_RE = re.compile(r"记事本|notepad", re.IGNORECASE)


def new_dark_ink(base, page, tol=30, dark=200):
    """相对基线**新出现的暗像素**个数（x/y 隔点采样）。

    口径与 tests/js_m3_test.py:130 / tests/monitor_ev.py:249 **逐行同源**（tol=30 / dark=200）：
    两帧同一像素任一通道差 > tol，且**新**那一帧 max(channel) < dark 才计入。
    这里独立实现而不 import js_m3_test：那条 import 会连带拉起 dragdrop64_test /
    inject_home 一整串，夹具要的是"简单可诊断"，不是"链式依赖"。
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=5642)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="replace")
        except Exception:                                  # noqa: BLE001
            pass

    qemu = v64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2
    if not os.path.exists(DISK_SRC):
        sys.stderr.write("缺少 %s（先跑 bash build64.sh）\n" % DISK_SRC)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_ctrlo_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(DISK_SRC, disk)
    print("[ctrl_o_text] 夹具盘：%s（从 build64/sysdisk.img 复制，%d B）"
          % (disk, os.path.getsize(disk)))

    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        cond = bool(cond)
        state["ok"] = state["ok"] and cond
        checks.append((name, cond))
        print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name, ("  " + detail) if detail else ""))
        return cond

    vm = None
    mon = None
    info = {}
    final_log = ""
    try:
        vm = v64.Vm(qemu, disk, args.port, os.path.join(tmp, "serial.log"),
                    "vimtu-ctrl-o-text", args.timeout)
        mon = v64.Monitor(args.port)
        qh.login_desktop(mon, vm.log, vm.proc, timeout=min(args.timeout, 200))
        check("桌面就绪 [GUI64] ready", vm.wait_re(r"\[GUI64\] ready", args.timeout) is not None)

        # ============ 1) 打开文件管理器 ============
        opened = False
        for _ in range(3):
            mon.key("meta_l", wait=1.0)
            mon.key("2", wait=2.5)
            if vm.wait_re(r"\[APP\] mypc opened", 20):
                opened = True
                break
        check("文件管理器打开（[APP] mypc opened）", opened)
        mp = vm.wait_re(r"\[UI\] explorer card idx=(\d+) letter=C: kind=browsable", 20)
        check("此电脑页列出 C:（card idx 可定位）", mp is not None, mp.group(0) if mp else "")

        pad = v64.Pad(vm, mon)
        v64.park(mon)
        if mp:
            tgt = v64.card_center(int(mp.group(1)))
            check("光标走到 C: 卡片", pad.to(tgt[0], tgt[1], want_hit="card:"), "target=%s" % (tgt,))

        n_pre_root = vm.n()
        mon.key("ret", wait=2.2)
        nav_root = vm.wait_re(r"\[UI\] explorer nav path=/ items=(\d+)", 15, since=n_pre_root)
        check("进入盘根（[UI] explorer nav path=/）", nav_root is not None,
              nav_root.group(0) if nav_root else "")

        mpic = None
        if nav_root:
            mpic = re.search(r"\[UI\] explorer item idx=(\d+) name=Pictures type=dir",
                             vm.log()[n_pre_root:])
        check("盘根里找到 Pictures 目录", mpic is not None, mpic.group(0) if mpic else "")

        items = {}
        nav_pics = None
        if mpic:
            tgt = v64.icon_cell(int(mpic.group(1)))
            check("光标走到 Pictures 图标格", pad.to(tgt[0], tgt[1], want_hit="item:"),
                  "target=%s" % (tgt,))
            n_pre_pics = vm.n()
            mon.key("ret", wait=2.2)
            nav_pics = vm.wait_re(r"\[UI\] explorer nav path=/Pictures items=(\d+)", 15,
                                  since=n_pre_pics)
            check("进入 /Pictures（[UI] explorer nav path=/Pictures）", nav_pics is not None,
                  nav_pics.group(0) if nav_pics else "")
            if nav_pics:
                for m in re.finditer(r"\[UI\] explorer item idx=(\d+) name=(\S+) type=(\S+)",
                                     vm.log()[n_pre_pics:]):
                    items[m.group(2)] = int(m.group(1))
        check("%s 在 /Pictures 里" % TARGET, TARGET in items, str(sorted(items.keys())))

        # ============ 2) 点选 notes.txt（只选中，绝不回车）============
        if TARGET not in items:
            raise RuntimeError("找不到 %s，无法继续" % TARGET)
        n_click = vm.n()
        tgt = v64.icon_cell(items[TARGET])
        check("光标走到 %s 图标格（只选中、不打开）" % TARGET,
              pad.to(tgt[0], tgt[1], want_hit="item:"), "target=%s" % (tgt,))

        # ---- 基线像素：按 Ctrl+O **之前**那一屏（含资源管理器 + notes.txt 的选中高亮）----
        base_ppm = os.path.join(tmp, "base.ppm")
        mon.shot(base_ppm)
        time.sleep(0.3)
        mon.shot(base_ppm)

        # ============ 3) Ctrl+O 打开「用其它程序打开」面板 ============
        n0 = vm.n()
        mon.key("ctrl-o", wait=2.0)

        ow_head = vm.wait_re(r"\[UI\] explorer openwith name=%s kind=text apps=(\d+)"
                             % re.escape(TARGET), 25, since=n0)
        apps_n = int(ow_head.group(1)) if ow_head else -1
        info["apps"] = apps_n
        check("H1 [UI] explorer openwith name=%s kind=text apps=%d（N>0）" % (TARGET, apps_n),
              ow_head is not None and apps_n > 0, ow_head.group(0) if ow_head else "")

        def parse_ow(txt):
            """从一段串口日志里抠出 Ctrl+O 面板的应用清单（idx / id / label 三元组）。"""
            return [(int(m.group(1)), int(m.group(2)), m.group(3))
                    for m in re.finditer(
                        r"\[UI\] explorer openwith app idx=(\d+) id=(\d+) name=(\S+)", txt)]

        ow_seg = vm.log()[n0:]
        ow_list = parse_ow(ow_seg)
        # 清单行紧跟在头行后面连打；串口写入有毫秒级延迟，所以**按条数轮询到齐**
        # （最多 5s），不拿"刚看到头行就数完"当结论 —— 否则 H1c 会假红。
        t_list = time.time()
        while ow_head is not None and len(ow_list) < apps_n and time.time() - t_list < 5.0:
            time.sleep(0.2)
            ow_seg = vm.log()[n0:]
            ow_list = parse_ow(ow_seg)

        print("  [info] Ctrl+O 面板应用清单原文%s：" % ("" if ow_list else "（没等到）"))
        for line in re.findall(r"\[UI\] explorer openwith app idx=\d+ id=\d+ name=\S+", ow_seg):
            print("         " + line)

        check("H1c 面板列表行数 == apps=%d（idx -> label 映射可信）" % apps_n,
              ow_head is not None and len(ow_list) == apps_n,
              "lines=%d" % len(ow_list))

        # ★★ 第二十七批：**这条从"已知缺口打印"升级成真判据**。
        #   第二十五批现场核实过：面板清单来自 session64 的 kApps[]（9 条），而
        #   `SESS64_APPS_MAX = 9`（session64.h:30）< `APP_ID_NOTEPAD = 10`（gui64.h:41），
        #   所以面板里**根本不会出现「记事本」**、用户挑不到。那一批只如实打印、不设 PASS 判据
        #   （不许把缺陷烤成绿）。第二十七批已修：kApps[] 补了 `notepad` 一条、
        #   `SESS64_APPS_MAX`/`SESS64_APP_ID_MAX` 都是 10、面板数组 `EXP_OW_LIST_MAX` 也 10。
        #   现在这条**必须自己成立**：
        #     · 找不到 = 红（**不是**无条件 PASS）；
        #     · **不许**借 H2..H5（"真把文件打开了"）抵扣 —— 那几条即使面板缺项也会绿，
        #       因为它们走的是"按文件 kind"的文本分支，不看 app id。
        #   反向对照（撤 kApps 那一条重建）预期就是**这一条红、H2..H5 仍绿**。
        hit = [t for t in ow_list if NP_LABEL_RE.search(t[2])]
        info["panel_has_notepad"] = bool(hit)
        check("H1b 面板里能选到「记事本」（label 含 记事本 / Notepad）", bool(hit),
              ("idx=%d id=%d name=%s" % hit[0]) if hit
              else ("面板里没有记事本条目（labels=%s；若本机是撤掉 kApps 那条的对照镜像，"
                    "这条本来就该红）" % [t[2] for t in ow_list]))

        if hit:
            sel = hit[0]
            sel_source = "panel-label"
        else:
            # 不猜 idx：退到内核**文档化的默认选中项** g_ow_sel = 0（explorer64.cpp:2459）。
            # 这一步只决定"按几次 down"，不影响 H2..H7 的强度。
            sel = ow_list[0] if ow_list else (0, -1, "-")
            sel_source = "kernel-default(g_ow_sel=0, explorer64.cpp:2459)"
        info["sel"] = {"idx": sel[0], "id": sel[1], "label": sel[2], "source": sel_source}
        print("  [info] 驱动用的选中项：idx=%d id=%d name=%s（来源 %s，默认项 = 第 0 项）"
              % (sel[0], sel[1], sel[2], sel_source))

        # ============ 4) NAV_DOWN 按 idx 次 -> 回车提交 ============
        n_drive = vm.n()
        for _ in range(max(0, sel[0])):
            mon.key("down", wait=0.45)                  # sendkey down = E0 50 -> NAV_DOWN 0xFE
        mon.key("ret", wait=2.5)                        # '\n' -> exp_openwith_commit()

        mspawn = vm.wait_re(r"\[UI\] explorer route spawn app=/bin/notepad\.elf pid=(\d+) "
                            r"arg=%s" % re.escape(TARGET_PATH), 25, since=n_drive)
        check("H2 走同一条启动通道（route spawn app=/bin/notepad.elf arg=%s）" % TARGET_PATH,
              mspawn is not None, mspawn.group(0) if mspawn else "")
        pid = int(mspawn.group(1)) if mspawn else -1
        info["pid"] = pid

        mrun = vm.wait_re(r"\[UI\] explorer openwith run name=%s app=(\d+) appname=(\S+) "
                          r"rc=0 \(ring3: /bin/notepad\.elf\)" % re.escape(TARGET),
                          20, since=n_drive)
        check("H3 openwith run 带 ring3 标记，且 app/appname == 面板选中项（app=%d appname=%s）"
              % (sel[1], sel[2]),
              mrun is not None and int(mrun.group(1)) == sel[1] and mrun.group(2) == sel[2],
              mrun.group(0) if mrun else "")

        mopen = vm.wait_re(r"\[NPAD\] open path=%s bytes=(\d+) ok=(\d+) reason=(\S+)"
                           % re.escape(TARGET_PATH), 30, since=n_drive)
        check("H4 记事本自己读进来（[NPAD] open bytes=%d ok=1 reason=none）" % ORIG_BYTES,
              mopen is not None and int(mopen.group(1)) == ORIG_BYTES
              and mopen.group(2) == "1" and mopen.group(3) == "none",
              mopen.group(0) if mopen else "")

        msurf = vm.wait_re(r"\[WL64\] surface create id=(\d+) w=(\d+) h=(\d+) shm=\d+ "
                           r"pid=%d px=\d+ fmt=\d+ slot=\d+ pos=(-?\d+),(-?\d+)" % pid,
                           25, since=n_drive)
        check("H5 窗口进内核 surface 表（w=620 h=420，pid=%d）" % pid,
              msurf is not None and int(msurf.group(2)) == 620 and int(msurf.group(3)) == 420,
              msurf.group(0) if msurf else "")
        if not msurf:
            raise RuntimeError("拿不到 surface create，后面的像素判据无从谈起")
        surf_id = int(msurf.group(1))
        pos = (int(msurf.group(4)), int(msurf.group(5)))
        info["surf"] = surf_id
        info["pos"] = pos

        # ---- H6a 整屏新增暗像素（连拍 3 帧取最大）----
        best = -1
        for k in range(3):
            time.sleep(0.9)
            p = os.path.join(tmp, "h6_%d.ppm" % k)
            mon.shot(p)
            best = max(best, new_dark_ink(base_ppm, p, tol=30, dark=200))
        info["new_dark_ink"] = best
        check("H6a 整屏 new_dark_ink=%d >= 300" % best, best >= 300)

        # ---- H6b 窗内文本区暗像素（x∈[pos.x+10, pos.x+300]、y∈[pos.y+31, pos.y+75] 的子集）----
        try:
            from PIL import Image
            img = Image.open(os.path.join(tmp, "h6_2.ppm")).convert("RGB")
            px = img.load()
            x0, y0 = pos[0] + 10, pos[1] + 31
            dark = 0
            for yy in range(y0, min(y0 + 44, img.size[1])):
                for xx in range(x0, min(x0 + 290, img.size[0])):
                    r, g, b = px[xx, yy]
                    if max(r, g, b) < 200:
                        dark += 1
            info["area_dark"] = dark
            check("H6b 窗内文本区暗像素=%d >= 60（x∈[%d,%d] y∈[%d,%d]）"
                  % (dark, x0, pos[0] + 300, y0, pos[1] + 75), dark >= 60)
        except Exception as e:                             # noqa: BLE001
            check("H6b 窗内文本区暗像素（PIL 不可用：%s）" % e, False)

        # ---- H7 诚实性核心：不许出现双击入口独有的 route=text 打点 ----
        seg = vm.log()[n0:]
        mroute = re.search(r"\[UI\] explorer route name=%s ext=txt route=text" % re.escape(TARGET),
                           seg)
        check("H7 从 Ctrl+O 起没有双击入口的打点（无 route name=%s ext=txt route=text）" % TARGET,
              mroute is None, mroute.group(0) if mroute else "无（符合预期）")
        # H7b：点 notes.txt 那一下的片段里也不许有"双击成立"或路由打点（Pad 多轮点击不许误触双击）
        seg_click = vm.log()[n_click:n0]
        mdbl = re.search(r"\[UI\] explorer dbl src=\S+", seg_click)
        mroute2 = re.search(r"\[UI\] explorer route name=%s" % re.escape(TARGET), seg_click)
        check("H7b 点选那一下没有误触双击（无 explorer dbl / 无 route 打点）",
              mdbl is None and mroute2 is None,
              (mdbl.group(0) if mdbl else "") + (" | " + mroute2.group(0) if mroute2 else ""))

        # ============ 5) 另打印（不进 PASS）============
        mver = re.search(r"\[NPAD\] ver=1[^\n]*", vm.log()[n0:])
        print("  [info] [NPAD] ver=1 原文：%s" % (mver.group(0) if mver else "（没等到）"))
        frames = [int(x) for x in re.findall(r"\[NPAD\] frame f=(\d+) rc=", vm.log()[n0:])]
        info["npad_frame_lines"] = len(frames)
        info["npad_frame_max"] = max(frames) if frames else -1
        print("  [info] frames：lines=%d max_f=%s"
              % (len(frames), (max(frames) if frames else "无")))
        surf_n = len(re.findall(r"\[WL64\] surface create", vm.log()[n0:]))
        print("  [info] Ctrl+O 之后新增 [WL64] surface create 计数 = %d" % surf_n)

        final_log = vm.log()
    except Exception as e:                                  # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("夹具自身异常：%s" % e, False)
    finally:
        if vm is not None:
            try:
                if not final_log:
                    final_log = vm.log()               # ★ 先抓串口日志
            except Exception:                               # noqa: BLE001
                pass
            try:
                vm.stop()                               # ★ 再杀 QEMU
            except Exception:                               # noqa: BLE001
                pass
        if args.keep:
            print("[ctrl_o_text] --keep：保留夹具目录 %s" % tmp)
        if qemu_leftover():
            print("[ctrl_o_text] 警告：仍有 qemu-system-x86_64 进程存活")

    # 全程 PANIC 判据放在最后：即使中途异常，也用的是"杀之前抓下来的"那份日志
    if not any(n.startswith("全程无 PANIC") for n, _ in checks):
        check("全程无 PANIC / TRIPLE FAULT",
              bool(final_log) and ("PANIC" not in final_log)
              and ("TRIPLE FAULT" not in final_log),
              "" if final_log else "串口日志为空 —— 拿不到就不判绿")

    passed = state["ok"]
    npass = sum(1 for _, c in checks if c)
    print("\n==== ctrl-o: %d/%d PASS ====" % (npass, len(checks)))
    print(json.dumps(info, ensure_ascii=False))
    print("RESULT=%s" % ("PASS" if passed else "FAIL"))
    return 0 if passed else 1


def qemu_leftover():
    """有没有残留的 qemu 进程（Windows tasklist；拿不到就保守返回 False）。"""
    try:
        import subprocess
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq qemu-system-x86_64.exe"],
            capture_output=True, text=True, errors="replace").stdout
        return "qemu-system-x86_64.exe" in out
    except Exception:                                       # noqa: BLE001
        return False


if __name__ == "__main__":
    raise SystemExit(main())
