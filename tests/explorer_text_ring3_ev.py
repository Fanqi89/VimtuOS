#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/explorer_text_ring3_ev.py - 「资源管理器双击文本文件 → ring-3 记事本（argv 递路径）」端到端证据

第二十四批的唯一验收对象。两种模式（同一个文件）：

    py -3 tests/explorer_text_ring3_ev.py --expect ring3     # 出厂镜像：EXP_TEXT_RING3=1
    py -3 tests/explorer_text_ring3_ev.py --expect builtin   # 单变量反向对照：EXP_TEXT_RING3=0

单变量开关在 kernel/explorer64.cpp（`#define EXP_TEXT_RING3 1|0`），切换脚本：
    py -3 <scratch>/text_line.py ring3|builtin   → 整构建 → 再跑本夹具。
**不退回老镜像**：两种模式都是"改这一行 + 重建"出来的镜像。

===================== 驱动路径（两种模式完全相同）=====================
登录桌面 -> meta_l + '2' 打开文件管理器([APP] mypc opened) -> 点 C: 卡片回车进盘根 ->
点 Pictures 回车进 /Pictures -> 点 notes.txt 图标格回车"打开"。
（鼠标走 tests/viewer64_test.py 的 Pad：光标顶到 (0,0) 再用内核累加器模型精确位移，
  每次点击读回 `[UI] explorer click … hit=…` 当**真值**纠偏，最多 5 轮。）

===================== 现场事实（本轮实测，不是猜）=====================
  * `/Pictures/notes.txt` 在出厂卷里是 **19 B**，属主 **root 0:0，mode 0644**；
    登录身份是 **uid=1000 gid=1000 (vimtu)**。
  * 所以对它的 `O_WRONLY|O_CREAT|O_TRUNC` 会被 v4 权限模型**如实拒绝**：
    `[PERM64] deny op=access path=/Pictures/notes.txt … need=w` +
    `[FD64] open FAILED path=/Pictures/notes.txt rc=13 (EACCES: permission denied) need=2`。
    **这是权限模型正确工作，不是缺陷** —— 记事本没有、也不该有绕过它的特权。
  * 于是「能编辑存盘」用**用户可写**的目标来证明：Ctrl+N 新建 -> 输入 -> Ctrl+S 落到
    `/home/vimtu/Documents/untitled.txt`（`/home/vimtu/Documents` 属主 1000、0755），
    再由**宿主机独立解析器**逐字节读回。

===================== --expect ring3 的判据（E1..E14，全中才 PASS）=====================
  E1  `[UI] explorer route name=notes.txt ext=txt route=text`（扩展名路由没退化）
  E2  `[UI] explorer route spawn app=/bin/notepad.elf pid=<p> arg=/Pictures/notes.txt`
      —— 真进程 + **路径真的作为 argv[1] 递进去了**
  E3  既有打点**照旧**在，且带 ring-3 标记：
      `[UI] explorer preview name=notes.txt bytes=19 by=ring3 exec=/bin/notepad.elf`
      （bytes 是**目录项**字节数，不是应用读到的；应用读到多少看 E4）
  E4  `[NPAD] open path=/Pictures/notes.txt bytes=19 ok=1 reason=none`
      —— 应用自己按自有 ABI（open 6 / read 7 / close 8）把文件读进来了
  E5  `[NPAD] ver=1 pid=<p2> …` 且 **p2 == E2 的 pid**（不是另开了一个）；
      E5b 同一行 `lh=20`（ring-3 拿不到内核 g_em_px 的已知限制，原样保留）
  E6  `[WL64] surface create id=<id> w=620 h=420 … pid=<p2> … pos=<x>,<y>`
  E7  `[DOCK64] ext-add surf=<E6 的 id>`；E7b 同行 `title=notes.txt - 记事本`
      —— 标题栏带文件名 = 「路径真的到了应用」的第二条独立证据
  E8  像素：整屏 `new_dark_ink >= 300`（连拍 3 帧取最大；基线 = 双击前同一屏）
  E9  像素：窗内文本区暗像素 `>= 60`，区域 x ∈ [pos.x+10, pos.x+300]，y ∈ [pos.y+31, pos.y+75]
  E10 点进文本区定位 caret（`[NPAD] click … pos=<n>`）
  E11 对 root 属主的文件 Ctrl+S **被如实拒绝**：`[NPAD] save path=/Pictures/notes.txt
      bytes=0 ok=0 reason=io`，且内核侧同时留下 EACCES 两行（[PERM64] deny + [FD64] … rc=13）
  E12 Ctrl+N 新建（`[NPAD] key code=0xe mods=0x2`）-> 敲 5 个字符（最后一次
      `[NPAD] edit key=ins … len=5`）-> Ctrl+S 写入用户可写路径：
      `[NPAD] save path=/home/vimtu/Documents/untitled.txt bytes=5 ok=1 reason=none`
  E13 关窗真的走关闭分支（`[NPAD] exit reason=close`；消息框会吃掉第一次点击，最多点 3 次）
  E14 **宿主机独立解析器**（tools/vpm_pack_win.py 的 vol_read，不经内核）：
      `/home/vimtu/Documents/untitled.txt` 逐字节 == `b"abcde"`；
      且 `/Pictures/notes.txt` 仍是 **19 B**（那次被拒的 O_TRUNC 没破坏它）
  全程不得出现 `PANIC` / `TRIPLE FAULT`。

===================== --expect builtin 的判据（R1..R5）=====================
  R1  `[UI] explorer preview name=notes.txt bytes=19` 出现，且**不带** ` by=ring3`
  R2  `[NOTEPAD] open path=/Pictures/notes.txt bytes=19 lines=<n> ok=1`（内核记事本开的）
  R3  **没有** `[NPAD] ver=1`，**没有** `[UI] explorer route spawn app=/bin/notepad.elf`
  R4  回车之后**新增**的 `[WL64] surface create` 计数 == 0（没有 ring-3 窗口）
  R5  像素：`new_dark_ink >= 300`（内核记事本确实上屏了）

===================== 纪律 =====================
  * 期望串照代码原样抄，一个字符都不改。
  * 日志一律 `vm.wait_re(...)` 轮询，不用固定 sleep 猜；settle 只用于截图前等安静。
  * 仓库里的 build64/sysdisk.img **只读**：先 copy 到临时目录再启动 QEMU。
  * 结束（含异常）一定杀掉 QEMU；杀之前先把串口日志抓下来（否则 PANIC 判据会假绿）。
  * 判据可诊断：每条 check 打印命中的原始日志行 / 像素数字。

复用：tests/qemuhelp.py（login_desktop）、tests/viewer64_test.py（Vm / Monitor / Pad /
park / card_center / icon_cell / point_over）。new_dark_ink 口径与 tests/js_m3_test.py:130 同源。

退出码：0 = PASS；1 = FAIL；2 = 环境问题。
最末打印 JSON 汇总 + 一行 `RESULT=PASS` / `RESULT=FAIL`。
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
ORIG_BYTES = 19                          # 实测（root 0:0 0644）
TYPE_CHARS = "abcde"                     # Ctrl+N 之后敲进空文档的 5 个字符
NP_UNTITLED = "/home/vimtu/Documents/untitled.txt"    # user/apps/notepad.c 的 NP_UNTITLED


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
    ap.add_argument("--expect", choices=("ring3", "builtin"), required=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=5631)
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

    tmp = tempfile.mkdtemp(prefix="vimtu64_exptext_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(DISK_SRC, disk)
    print("[explorer_text] 夹具盘：%s（从 build64/sysdisk.img 复制，%d B）"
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
    info = {"mode": args.expect}
    final_log = ""
    try:
        vm = v64.Vm(qemu, disk, args.port, os.path.join(tmp, "serial.log"),
                    "vimtu-exptext", args.timeout)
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
        pad.x, pad.y = 0, 0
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
            check("进入 /Pictures", nav_pics is not None,
                  nav_pics.group(0) if nav_pics else "")
            if nav_pics:
                for m in re.finditer(r"\[UI\] explorer item idx=(\d+) name=(\S+) type=(\S+)",
                                     vm.log()[n_pre_pics:]):
                    items[m.group(2)] = int(m.group(1))
        check("%s 在 /Pictures 里" % TARGET, TARGET in items, str(sorted(items.keys())))

        # ============ 2) 基线像素（资源管理器已开、记事本未开）============
        base_ppm = os.path.join(tmp, "base.ppm")
        mon.shot(base_ppm)
        time.sleep(0.3)
        mon.shot(base_ppm)

        # ============ 3) 双击（点选 + 回车）打开文本文件 ============
        if TARGET not in items:
            raise RuntimeError("找不到 %s，无法继续" % TARGET)
        tgt = v64.icon_cell(items[TARGET])
        check("光标走到 %s 图标格" % TARGET, pad.to(tgt[0], tgt[1], want_hit="item:"),
              "target=%s" % (tgt,))
        n_open = vm.n()
        mon.key("ret", wait=2.5)

        mroute = vm.wait_re(r"\[UI\] explorer route name=%s ext=txt route=text" % re.escape(TARGET),
                            20, since=n_open)
        check("E1 扩展名路由没退化（route=text）", mroute is not None,
              mroute.group(0) if mroute else "")

        if args.expect == "ring3":
            mspawn = vm.wait_re(r"\[UI\] explorer route spawn app=/bin/notepad\.elf pid=(\d+) "
                                r"arg=%s" % re.escape(TARGET_PATH), 25, since=n_open)
            check("E2 真进程拉起 /bin/notepad.elf 且 argv[1]=%s" % TARGET_PATH,
                  mspawn is not None, mspawn.group(0) if mspawn else "")
            pid = int(mspawn.group(1)) if mspawn else -1
            info["pid"] = pid

            mprev = vm.wait_re(r"\[UI\] explorer preview name=%s bytes=(\d+) "
                               r"by=ring3 exec=/bin/notepad\.elf" % re.escape(TARGET),
                               20, since=n_open)
            check("E3 既有 preview 打点照旧 + by=ring3 标记（bytes=%d）" % ORIG_BYTES,
                  mprev is not None and int(mprev.group(1)) == ORIG_BYTES,
                  mprev.group(0) if mprev else "")

            mopen = vm.wait_re(r"\[NPAD\] open path=%s bytes=(\d+) ok=(\d+) reason=(\S+)"
                               % re.escape(TARGET_PATH), 30, since=n_open)
            check("E4 应用自己读进来（[NPAD] open bytes=%d ok=1 reason=none）" % ORIG_BYTES,
                  mopen is not None and int(mopen.group(1)) == ORIG_BYTES
                  and mopen.group(2) == "1" and mopen.group(3) == "none",
                  mopen.group(0) if mopen else "")

            mver = vm.wait_re(r"\[NPAD\] ver=1 pid=(\d+) cap=(\d+) adv=(\d+) lh=(\d+) "
                              r"cpl=(\d+) rows=(\d+)", 25, since=n_open)
            check("E5 [NPAD] ver=1 的 pid 与 E2 一致（pid=%d）" % pid,
                  mver is not None and int(mver.group(1)) == pid,
                  mver.group(0) if mver else "")
            check("E5b 行高仍是 20（ring-3 拿不到 g_em_px，已知限制原样）",
                  mver is not None and int(mver.group(4)) == 20,
                  mver.group(0) if mver else "")

            msurf = vm.wait_re(r"\[WL64\] surface create id=(\d+) w=(\d+) h=(\d+) shm=\d+ "
                               r"pid=%d px=\d+ fmt=\d+ slot=\d+ pos=(-?\d+),(-?\d+)" % pid,
                               25, since=n_open)
            check("E6 窗口进内核 surface 表（w=620 h=420）",
                  msurf is not None and int(msurf.group(2)) == 620 and int(msurf.group(3)) == 420,
                  msurf.group(0) if msurf else "")
            if not msurf:
                raise RuntimeError("拿不到 surface create，后面像素/编辑判据无从谈起")
            surf_id = int(msurf.group(1))
            pos = (int(msurf.group(4)), int(msurf.group(5)))
            info["surf"] = surf_id
            info["pos"] = pos

            mdock = vm.wait_re(r"\[DOCK64\] ext-add surf=%d\b" % surf_id, 15, since=n_open)
            check("E7 Dock 登记这条 surface（surf=%d）" % surf_id, mdock is not None,
                  mdock.group(0) if mdock else "")
            mtit = vm.wait_re(r"\[DOCK64\] ext-add surf=%d\b[^\n]*title=([^\n]*?) icon="
                              % surf_id, 6, since=n_open)
            title = mtit.group(1).strip() if mtit else ""
            check("E7b 标题带文件名（title=%s - 记事本）" % TARGET,
                  title.startswith(TARGET) and "记事本" in title, mtit.group(0) if mtit else "")

            # ---- E8 整屏新增暗像素（连拍 3 帧取最大）----
            best = -1
            for k in range(3):
                time.sleep(0.9)
                p = os.path.join(tmp, "e8_%d.ppm" % k)
                mon.shot(p)
                best = max(best, new_dark_ink(base_ppm, p, tol=30, dark=200))
            info["new_dark_ink"] = best
            check("E8 整屏 new_dark_ink=%d >= 300" % best, best >= 300)

            # ---- E9 窗内文本区暗像素 ----
            try:
                from PIL import Image
                img = Image.open(os.path.join(tmp, "e8_2.ppm")).convert("RGB")
                px = img.load()
                x0, y0 = pos[0] + 10, pos[1] + 31
                dark = 0
                for yy in range(y0, min(y0 + 44, img.size[1])):
                    for xx in range(x0, min(x0 + 290, img.size[0])):
                        r, g, b = px[xx, yy]
                        if max(r, g, b) < 200:
                            dark += 1
                info["area_dark"] = dark
                check("E9 文本区暗像素=%d >= 60" % dark, dark >= 60)
            except Exception as e:                             # noqa: BLE001
                check("E9 文本区暗像素（PIL 不可用：%s）" % e, False)

            # ---- E10 点进文本区定位 caret ----
            v64.point_over(mon, pos[0] + 40, pos[1] + 45)
            mclick = vm.wait_re(r"\[NPAD\] click sx=(\d+) sy=(\d+) pos=(\d+)", 12, since=n_open)
            check("E10 点进文本区定位 caret（[NPAD] click）", mclick is not None,
                  mclick.group(0) if mclick else "")

            # ---- E11 对 root 属主的文件 Ctrl+S：必须被**如实拒绝** ----
            n_save1 = vm.n()
            mon.key("ctrl-s", wait=1.5)
            msave1 = vm.wait_re(r"\[NPAD\] save path=%s bytes=(\d+) ok=(\d+) reason=(\S+)"
                                % re.escape(TARGET_PATH), 30, since=n_save1)
            seg_deny = vm.log()[n_save1:]
            mperm = re.search(r"\[PERM64\] deny op=access path=%s\b[^\n]*need=w"
                              % re.escape(TARGET_PATH), seg_deny)
            mfd = re.search(r"\[FD64\] open FAILED path=%s rc=13 \(EACCES" % re.escape(TARGET_PATH),
                            seg_deny)
            check("E11 root 属主文件 Ctrl+S 被如实拒绝（save ok=0 reason=io）",
                  msave1 is not None and msave1.group(2) == "0" and msave1.group(3) == "io",
                  msave1.group(0) if msave1 else "")
            check("E11b 内核侧留下权限证据（[PERM64] deny need=w + [FD64] rc=13 EACCES）",
                  mperm is not None and mfd is not None,
                  (mperm.group(0) if mperm else "缺 PERM64") + " | "
                  + (mfd.group(0) if mfd else "缺 FD64"))

            # ---- E12 Ctrl+N 新建 -> 输入 -> Ctrl+S 落到用户可写路径 ----
            # ★ 关键一步（本轮实测踩出来的）：上一条"保存失败"消息框还开着时，
            #   np_key 顶部的 `if (g_msg_kind) { np_msg_close(); return; }` 会把 Ctrl+N **整个吃掉**
            #   ——串口里只看到 `[NPAD] key code=0xe mods=0x2`，文档没新建，后面的字符全插进旧缓冲
            #   （实测 ins len 从 20 一路涨到 24）。所以先点一下文本区把消息框关掉。
            v64.point_over(mon, pos[0] + 40, pos[1] + 45)          # 关掉「保存失败」消息框
            time.sleep(0.4)
            n_new = vm.n()
            mon.key("ctrl-n", wait=1.2)
            mnew = vm.wait_re(r"\[NPAD\] key code=0xe mods=0x2", 12, since=n_new)
            check("E12a Ctrl+N 的键码口径（code=0xe mods=0x2）", mnew is not None,
                  mnew.group(0) if mnew else "")
            for ch in TYPE_CHARS:
                mon.key(ch, wait=0.40)
            ins = re.findall(r"\[NPAD\] edit key=ins pos=\d+ len=(\d+)", vm.log()[n_new:])
            # ★ 新文档的证据不是"len==5"，而是**从 1 数到 5**（第一次 ins len 必须是 1）：
            #   若 Ctrl+N 没生效，第一次 ins 会是 20（旧缓冲 19 + 1），一眼能看出是假绿。
            check("E12b 新建文档后敲 %d 个字符（ins len 应从 1 到 %d）"
                  % (len(TYPE_CHARS), len(TYPE_CHARS)),
                  len(ins) >= len(TYPE_CHARS)
                  and [int(x) for x in ins[:len(TYPE_CHARS)]] == list(range(1, len(TYPE_CHARS) + 1)),
                  "ins=%s" % (ins[:8] if ins else "[]"))
            n_save2 = vm.n()
            mon.key("ctrl-s", wait=1.8)
            msave2 = vm.wait_re(r"\[NPAD\] save path=%s bytes=(\d+) ok=(\d+) reason=(\S+)"
                                % re.escape(NP_UNTITLED), 30, since=n_save2)
            check("E12c 存盘到用户可写路径（%s，%d B，ok=1 reason=none）"
                  % (NP_UNTITLED, len(TYPE_CHARS)),
                  msave2 is not None and int(msave2.group(1)) == len(TYPE_CHARS)
                  and msave2.group(2) == "1" and msave2.group(3) == "none",
                  msave2.group(0) if msave2 else "")

            # ---- E13 关窗（消息框会吃掉第一次点击，最多点 3 次）----
            mexit = None
            for _ in range(3):
                v64.point_over(mon, pos[0] + 620 - 16, pos[1] + 12)   # 关闭按钮（右起 30px 那格）
                mexit = vm.wait_re(r"\[NPAD\] exit reason=(\S+) frames=(\d+) keys=(\d+) "
                                   r"presses=(\d+) dirty=(\d+)", 8, since=n_save2)
                if mexit:
                    break
            check("E13 关窗真的进了关闭分支（reason=close）",
                  mexit is not None and mexit.group(1) == "close",
                  mexit.group(0) if mexit else "")
            # E13b：Dock 也从运行列表里摘掉（合成器侧真的走了 ext-del，不是只把窗口隐藏）
            mdel = re.search(r"\[DOCK64\] ext-del surf=%d\b" % surf_id, vm.log()[n_save2:])
            check("E13b Dock 摘掉这条 surface（[DOCK64] ext-del surf=%d）" % surf_id,
                  mdel is not None, mdel.group(0) if mdel else "")


            # ---- E14 宿主机独立解析器回读（杀 QEMU 之前先抓日志）----
            final_log = vm.log()
            vm.stop()
            vm = None
            newf = host_read_vol(disk, NP_UNTITLED)
            oldf = host_read_vol(disk, TARGET_PATH)
            info["host_new"] = (len(newf) if newf is not None else -1)
            info["host_old"] = (len(oldf) if oldf is not None else -1)
            check("E14a 宿主机读回 %s 逐字节 == %r" % (NP_UNTITLED, TYPE_CHARS),
                  newf == TYPE_CHARS.encode(),
                  ("len=%d %r" % (len(newf), newf)) if newf is not None else "读不到")
            check("E14b 被拒的那次 O_TRUNC 没破坏原文件（%s 仍 %d B）"
                  % (TARGET_PATH, ORIG_BYTES),
                  oldf is not None and len(oldf) == ORIG_BYTES,
                  ("len=%d" % len(oldf)) if oldf is not None else "读不到")
        else:
            # ==================== 反向对照（builtin）====================
            mprev = vm.wait_re(r"\[UI\] explorer preview name=%s bytes=(\d+)"
                               % re.escape(TARGET), 20, since=n_open)
            check("R1 既有 preview 打点照旧且**不带** by=ring3（bytes=%d）" % ORIG_BYTES,
                  mprev is not None and int(mprev.group(1)) == ORIG_BYTES
                  and "by=ring3" not in mprev.group(0),
                  mprev.group(0) if mprev else "")
            mkn = vm.wait_re(r"\[NOTEPAD\] open path=%s bytes=(\d+) lines=(\d+) ok=1"
                             % re.escape(TARGET_PATH), 20, since=n_open)
            check("R2 内核记事本真的开了这个文件（[NOTEPAD] open bytes=%d）" % ORIG_BYTES,
                  mkn is not None and int(mkn.group(1)) == ORIG_BYTES,
                  mkn.group(0) if mkn else "")
            seg = vm.log()[n_open:]
            has_npad = re.search(r"\[NPAD\] ver=1", seg) is not None
            has_spawn = re.search(r"\[UI\] explorer route spawn app=/bin/notepad\.elf", seg) is not None
            check("R3 没有 ring-3 记事本（无 [NPAD] ver=1、无 notepad.elf spawn）",
                  (not has_npad) and (not has_spawn),
                  "npad=%s spawn=%s" % (has_npad, has_spawn))
            n_after = len(re.findall(r"\[WL64\] surface create", seg))
            check("R4 回车之后新增 surface 数 == 0（没有 ring-3 窗口）", n_after == 0,
                  "n=%d" % n_after)
            best = -1
            for k in range(3):
                time.sleep(0.9)
                p = os.path.join(tmp, "r5_%d.ppm" % k)
                mon.shot(p)
                best = max(best, new_dark_ink(base_ppm, p, tol=30, dark=200))
            info["new_dark_ink"] = best
            check("R5 内核记事本上屏（new_dark_ink=%d >= 300）" % best, best >= 300)
            final_log = vm.log()

        check("全程无 PANIC / TRIPLE FAULT",
              ("PANIC" not in final_log) and ("TRIPLE FAULT" not in final_log))
    except Exception as e:                                  # noqa: BLE001
        import traceback
        traceback.print_exc()
        check("夹具自身异常：%s" % e, False)
    finally:
        if vm is not None:
            try:
                if not final_log:
                    final_log = vm.log()
            except Exception:                               # noqa: BLE001
                pass
            try:
                vm.stop()
            except Exception:                               # noqa: BLE001
                pass
        if args.keep:
            print("[explorer_text] --keep：保留夹具目录 %s" % tmp)
        if qemu_leftover():
            print("[explorer_text] 警告：仍有 qemu-system-x86_64 进程存活")

    passed = state["ok"]
    npass = sum(1 for _, c in checks if c)
    print("\n==== %s：%d/%d PASS ====" % (args.expect, npass, len(checks)))
    print(json.dumps(info, ensure_ascii=False))
    print("RESULT=%s" % ("PASS" if passed else "FAIL"))
    return 0 if passed else 1


def host_read_vol(img, path):
    """宿主机用**独立解析器**把卷内文件读回（tools/vpm_pack_win.py 的 vol_read）。

    为什么不用内核自己的日志当"盘上证据"：那是自己验证自己。这里直接解析 sysdisk.img 的
    主分区，按 VIMTUFS2 的块链把文件字节读出来 —— 只有它变了才算真落盘。
    """
    try:
        import importlib.util
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                              # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "vpw", os.path.join(ROOT, "tools", "vpm_pack_win.py"))
        vpw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(vpw)
        disk = open(img, "rb").read()
        vol = disk[MS.PART_MAIN_LBA * MS.SECTOR:]
        return vpw.vol_read(vol, path)
    except Exception as e:                                      # noqa: BLE001
        print("[explorer_text] 宿主机回读失败：%s" % e)
        return None


def qemu_leftover():
    try:
        import subprocess
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq qemu-system-x86_64.exe"],
            capture_output=True, text=True, errors="replace").stdout
        return "qemu-system-x86_64.exe" in out
    except Exception:                                           # noqa: BLE001
        return False


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "--host-read":
        _b = host_read_vol(sys.argv[2], sys.argv[3])
        print("len=%s %r" % (("?" if _b is None else len(_b)), (_b or b"")[:64]))
        raise SystemExit(0)
    raise SystemExit(main())
