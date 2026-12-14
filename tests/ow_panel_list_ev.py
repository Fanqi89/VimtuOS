#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/ow_panel_list_ev.py - 资源管理器 Ctrl+O（用其它程序打开）面板的**应用清单**独立取证

============================ 这个夹具只证一件事 ============================
「Ctrl+O 面板里的应用清单」到底有几项、都有谁、顺序如何、**有没有「记事本」**。

为什么单开一个夹具（不复用 tests/ctrl_o_text_ev.py）：
  那份夹具证的是"选中某一项 -> 提交 -> 文本真的被记事本打开"整条链路，
  「面板缺项」这个缺陷在那条链路上只能**顺便**看到，而且会被后面的绿判据稀释。
  第二十七批给 session64 应用表补了记事本（`APP_ID_NOTEPAD = 10`），
  于是"面板里有没有记事本"必须有一条**只看清单**、不依赖"选中后能不能打开"的观察面。
  本夹具**不按回车**、不提交、不打开任何文件 —— 只读 `[UI] explorer openwith app …` 这几行。

=============================== 驱动路径 ===============================
登录桌面([GUI64] ready) -> meta_l + '2' 开文件管理器([APP] mypc opened) ->
Pad 点 C: 卡片 + 回车进盘根([UI] explorer nav path=/) ->
点 `Pictures` 图标格 + 回车进 /Pictures ->
**点一下 `notes.txt` 图标格只选中（绝不回车、不双击）** -> 记 n0 ->
`mon.key("ctrl-o")` -> 等面板打开 -> 只读面板清单。

（鼠标走 tests/viewer64_test.py 的 Pad：光标先顶到 (0,0)，再按内核累加器模型精确位移，
  每次点击读回 `[UI] explorer click … hit=item:N` 当**真值**纠偏，最多 5 轮。）

===================== 现场事实（读 kernel 源码确认）=====================
  1. Ctrl+O = 控制字符 **0x0F**：kernel/explorer64.cpp:4020 `case 0x0F:` ->
     kernel/explorer64.cpp:4022 `exp_openwith_begin(g_sel)`。
  2. 面板头行（kernel/explorer64.cpp:2470-2479，逐段 dbg64_str 拼出来）：
        `[UI] explorer openwith name=<n> kind=<k> apps=<N> (cannot be opened directly: choose an application)`
     每项一行（kernel/explorer64.cpp:2480-2490）：
        `[UI] explorer openwith app idx=<i> id=<id> name=<label>`
     idx 是**清单下标 0..N-1**（`for (int i = 0; i < g_ow_n; i++)`），id 是 gui64.h 的 APP_ID_*。
  3. 清单的来源 = **session64 的应用表**：kernel/explorer64.cpp:2460
        `for (int id = 1; id <= SESS64_APP_ID_MAX && g_ow_n < EXP_OW_LIST_MAX; id++)`
     配 kernel/explorer64.cpp:2461-2464（`session64_app_ok64` / `session64_app_name64`）。
     遍历上界是 **id 上界** `SESS64_APP_ID_MAX`（第二十七批从混用的 `SESS64_APPS_MAX` 里拆出来）。
  4. 名字取自 kernel/session64.cpp 的 `kApps[]`（表头 21 行；22-30 = 原有 9 项）：
        calculator / minesweeper / terminal / taskmgr / settings / monitor / mypc / about / recycle
        第 39 行 = 第二十七批新增的 `{ APP_ID_NOTEPAD, "notepad", nullptr, nullptr }`（只登记）
     ⇒ 面板里期望看到的 label 是 **ASCII 短名 `notepad`**（不是中文「记事本」），
        所以判据 P4 用 `notepad`（大小写不敏感）匹配，同时兼容中文写法。
  5. 三个上界（第二十七批统一到 10）：
        kernel/session64.h:34 `#define SESS64_APPS_MAX   10`（数组上界 = 表项数上限）
        kernel/session64.h:36 `#define SESS64_APP_ID_MAX 10`（应用 id 上界）
        kernel/explorer64.cpp:2410 `#define EXP_OW_LIST_MAX 10`（面板 g_ow_ids/g_ow_lab 大小）
     ⇒ 期望：面板 `apps=10`、10 行、记事本落在 `idx=9 id=10 name=notepad`。
  6. ★ **截断信号**（P8 就是为它立的）：`EXP_OW_LIST_MAX` 同时是闸门
     （`g_ow_n < EXP_OW_LIST_MAX`，explorer64.cpp:2460）。它若小于登记数（比如还是 9），
     id 最大的那一项（记事本）会被**静默截掉** ⇒ 面板 `apps=9` 而 `[SESS64] policy=… apps=10`，
     P2/P4/P5/P8 一起红。本夹具不猜、不补偿：面板给几项就核几项。
  7. `[SESS64] policy=` 行（kernel/session64.cpp:84-98，`session64_init64()` **开机打一次**）：
        `[SESS64] policy=<PERSIST|VOLATILE> apps=<SESS64_APP_N> keep=<n> restore=<...>`
     它的 `apps=` 是**登记数**（kApps[] 表项数），与面板的 `apps=` 应当是同一个数。
     （行号以本文件写入时为准：第二十七批正在改这几处，符号名才是稳定的锚。）

===================== 判据（P1..P8）=====================
  P1 面板打开：`[UI] explorer openwith name=notes.txt kind=text apps=(\\d+)` 且 apps >= 1
  P2 清单行数 == apps 值（每个 `openwith app idx=<i>` 都要有）
  P3 idx 连续 0..apps-1，无缺无重
  P4 **清单里有「记事本」**：存在一项 label（name= 字段）忽略大小写包含 `notepad`
     （或等于「记事本」）；打印成 `idx=<i> id=<id> name=<label>`。**找不到 = FAIL**（主判据，
     不许无条件 PASS、不许靠别的判据抵扣）
  P5 该记事本项的 id == `--expect-id`（默认 10 = APP_ID_NOTEPAD）；取不到就 FAIL，不跳过
  P6 清单里原有项的代表还在（至少 calculator / monitor / recycle，忽略大小写包含匹配）
     —— 防止"补了一项把别人顶掉"
  P7 全程不得出现 `PANIC` / `TRIPLE FAULT`
  P8 `[SESS64] policy=… apps=<A>` 的 A 与面板 `apps=<B>` 一致；
     任一侧取不到 -> UNVERIFIED（**不算 PASS**，整体 RESULT 仍是 FAIL）

另打印（不进 PASS）：`[SESS64] policy=…` 原文、面板清单原文（最多 10 行）、
`apps=` 数值、驱动用的 Pad 最终目标坐标 + 闭环纠偏量 + 最后一次点击读回的真值坐标。

===================== 纪律 =====================
  * 期望串照 kernel 源码原样抄，一个字符都不改。
  * 日志一律 `vm.wait_re(…)` / 轮询 `vm.log()`，不用固定 sleep 猜结论
    （settle 只用于等串口把连打的几行写完）。
  * `build64/sysdisk.img` **只读**：先 copy 到临时目录再启动 QEMU。
  * 结束（含异常）一定杀掉 QEMU；**杀之前**先把串口日志抓下来（否则 PANIC 判据会假绿）。
  * 拿不到就红；没有"没等到"的 PASS，没有编造的数字。本夹具**没有**跑过（见交接说明）。

退出码：0 = PASS；1 = FAIL；2 = 环境问题。
最末打印 `==== owpanel: N/M PASS ====` + JSON 汇总 + 一行 `RESULT=PASS` / `RESULT=FAIL`。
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
import viewer64_test as v64               # noqa: E402  Vm / Monitor / Pad / park / card_center / icon_cell

DISK_SRC = os.path.join(ROOT, "build64", "sysdisk.img")
TARGET = "notes.txt"                      # /Pictures/notes.txt：kind=text，Ctrl+O 面板的前置条件够用

# 面板清单行的**唯一**来源（kernel/explorer64.cpp:2473-2483）
OW_ITEM_RE = r"\[UI\] explorer openwith app idx=(\d+) id=(\d+) name=(\S+)"
# 「记事本」这一项的 label 匹配：session64 的短名是 ASCII `notepad`，中文写法一并认。
# 这条**不放宽**：找不到就是 P4/P5 红，不猜 idx。
NP_LABEL_RE = re.compile(r"记事本|notepad", re.IGNORECASE)
# P6 的代表项（原有 9 项里挑三个，覆盖表头/表中/表尾，忽略大小写包含匹配）
KEEP_LABELS = ("calculator", "monitor", "recycle")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect-id", type=int, default=10,
                    help="P5：记事本那一项的 id 期望值（默认 10 = kernel/gui64.h:41 APP_ID_NOTEPAD）")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--port", type=int, default=5644)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="replace")
        except Exception:                                   # noqa: BLE001
            pass

    qemu = v64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2
    if not os.path.exists(DISK_SRC):
        sys.stderr.write("缺少 %s（先跑 bash build64.sh）\n" % DISK_SRC)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_owpanel_")
    disk = os.path.join(tmp, "disk.img")
    shutil.copyfile(DISK_SRC, disk)
    print("[ow_panel_list] 夹具盘：%s（从 build64/sysdisk.img 复制，%d B）"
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
                    "vimtu-ow-panel-list", args.timeout)
        mon = v64.Monitor(args.port)
        qh.login_desktop(mon, vm.log, vm.proc, timeout=min(args.timeout, 200))
        check("D1 桌面就绪 [GUI64] ready", vm.wait_re(r"\[GUI64\] ready", args.timeout) is not None)

        # ============ 1) 打开文件管理器 ============
        opened = False
        for _ in range(3):
            mon.key("meta_l", wait=1.0)
            mon.key("2", wait=2.5)
            if vm.wait_re(r"\[APP\] mypc opened", 20):
                opened = True
                break
        check("D2 文件管理器打开（[APP] mypc opened）", opened)
        mp = vm.wait_re(r"\[UI\] explorer card idx=(\d+) letter=C: kind=browsable", 20)
        check("D2b 此电脑页列出 C:（card idx 可定位）", mp is not None, mp.group(0) if mp else "")

        pad = v64.Pad(vm, mon)
        v64.park(mon)
        if mp:
            tgt = v64.card_center(int(mp.group(1)))
            check("D2c 光标走到 C: 卡片", pad.to(tgt[0], tgt[1], want_hit="card:"), "target=%s" % (tgt,))

        # ★ 偏移必须在**回车之前**取：exp_refresh 先逐条打 item、最后才打 nav
        n_pre_root = vm.n()
        mon.key("ret", wait=2.2)
        nav_root = vm.wait_re(r"\[UI\] explorer nav path=/ items=(\d+)", 15, since=n_pre_root)
        check("D3 进入盘根（[UI] explorer nav path=/）", nav_root is not None,
              nav_root.group(0) if nav_root else "")

        mpic = None
        if nav_root:
            mpic = re.search(r"\[UI\] explorer item idx=(\d+) name=Pictures type=dir",
                             vm.log()[n_pre_root:])
        check("D3b 盘根里找到 Pictures 目录", mpic is not None, mpic.group(0) if mpic else "")

        items = {}
        if mpic:
            tgt = v64.icon_cell(int(mpic.group(1)))
            check("D3c 光标走到 Pictures 图标格", pad.to(tgt[0], tgt[1], want_hit="item:"),
                  "target=%s" % (tgt,))
            n_pre_pics = vm.n()
            mon.key("ret", wait=2.2)
            nav_pics = vm.wait_re(r"\[UI\] explorer nav path=/Pictures items=(\d+)", 15,
                                  since=n_pre_pics)
            check("D3d 进入 /Pictures（[UI] explorer nav path=/Pictures）", nav_pics is not None,
                  nav_pics.group(0) if nav_pics else "")
            if nav_pics:
                for m in re.finditer(r"\[UI\] explorer item idx=(\d+) name=(\S+) type=(\S+)",
                                     vm.log()[n_pre_pics:]):
                    items[m.group(2)] = int(m.group(1))
        check("D3e %s 在 /Pictures 里" % TARGET, TARGET in items, str(sorted(items.keys())))
        if TARGET not in items:
            raise RuntimeError("找不到 %s，无法进入 Ctrl+O 面板（前置条件不成立）" % TARGET)

        # ============ 2) 点选 notes.txt（只选中；不回车、不双击）============
        n_click = vm.n()
        tgt = v64.icon_cell(items[TARGET])
        pad_ok = pad.to(tgt[0], tgt[1], want_hit="item:")
        check("D4 光标走到 %s 图标格（只选中、不打开）" % TARGET, pad_ok, "target=%s" % (tgt,))
        # Pad 最终坐标 + 闭环纠偏量 + 最后一次点击读回的真值（全部只打印）
        last = None
        for last in v64.CLICK_RE.finditer(vm.log()[n_click:]):
            pass
        info["pad"] = {
            "target": [tgt[0], tgt[1]],
            "correction": [pad.dxe, pad.dye],
            "click_truth": (None if last is None else
                            {"x": int(last.group(1)), "y": int(last.group(2)),
                             "sx": int(last.group(3)), "sy": int(last.group(4)),
                             "hit": last.group(5)}),
        }
        print("  [info] Pad：目标=(%d,%d) 纠偏量=(%d,%d) 点击真值=%s"
              % (tgt[0], tgt[1], pad.dxe, pad.dye,
                 "无" if last is None else
                 "sx=%s sy=%s hit=%s" % (last.group(3), last.group(4), last.group(5))))
        # 只选中、不打开：这一段里不许有"打开"证据（否则面板的 name= 就不是我们想核的那个）
        seg_click = vm.log()[n_click:]
        mdbl = re.search(r"\[UI\] explorer dbl src=\S+", seg_click)
        mroute = re.search(r"\[UI\] explorer route name=%s" % re.escape(TARGET), seg_click)
        check("D4b 点选那一下没有误触打开（无 explorer dbl / 无 route 打点）",
              mdbl is None and mroute is None,
              (mdbl.group(0) if mdbl else "") + (" | " + mroute.group(0) if mroute else ""))

        # ---- [SESS64] policy= 行：**开机打一次**，所以在 n0 之前；从整份日志里取 ----
        pol = None
        for pol in re.finditer(r"\[SESS64\] policy=(\S+) apps=(\d+)", vm.log()):
            break                                    # 第一次（session64_init64）那一行
        pol_line = ""
        mpol_line = re.search(r"\[SESS64\] policy=[^\r\n]*", vm.log())
        if mpol_line:
            pol_line = mpol_line.group(0)
        info["policy"] = None if pol is None else {"mode": pol.group(1),
                                                  "apps": int(pol.group(2)),
                                                  "raw": pol_line}
        print("  [info] [SESS64] policy= 原文：%s" % (pol_line or "（没等到）"))

        # ============ 3) Ctrl+O 打开面板（**不提交**）============
        n0 = vm.n()
        mon.key("ctrl-o", wait=2.0)

        ow_head = vm.wait_re(r"\[UI\] explorer openwith name=%s kind=text apps=(\d+)"
                             % re.escape(TARGET), 25, since=n0)
        apps_n = int(ow_head.group(1)) if ow_head else -1
        info["apps"] = apps_n
        check("P1 面板打开且 apps>=1：%s" % (ow_head.group(0) if ow_head else "（没等到头行）"),
              ow_head is not None and apps_n >= 1)

        def parse_ow(txt):
            """从串口日志片段里抠出面板清单（idx / id / label 三元组）。"""
            return [(int(m.group(1)), int(m.group(2)), m.group(3))
                    for m in re.finditer(OW_ITEM_RE, txt)]

        ow_seg = vm.log()[n0:]
        ow_list = parse_ow(ow_seg)
        # 清单行紧跟在头行后面连打；串口写入有毫秒级延迟 —— 按条数轮询到齐（最多 5s）。
        # 注意：**只等"行数凑够 apps"**，凑不够就是凑不够（P2 红），绝不拿 sleep 当结论。
        t_list = time.time()
        while ow_head is not None and len(ow_list) < apps_n and time.time() - t_list < 5.0:
            time.sleep(0.2)
            ow_seg = vm.log()[n0:]
            ow_list = parse_ow(ow_seg)

        raw_lines = re.findall(r"\[UI\] explorer openwith app idx=\d+ id=\d+ name=\S+", ow_seg)
        print("  [info] 面板清单原文（%d 行%s）："
              % (len(raw_lines), "" if raw_lines else "，没等到"))
        for line in raw_lines[:10]:
            print("         " + line)
        if len(raw_lines) > 10:
            print("         ……（还有 %d 行未打印）" % (len(raw_lines) - 10))
        print("  [info] 面板 apps=%d，实测清单行数=%d，labels=%s"
              % (apps_n, len(ow_list), [t[2] for t in ow_list]))
        info["labels"] = [t[2] for t in ow_list]
        info["lines"] = len(ow_list)

        # ---- P2 清单行数 == apps ----
        check("P2 清单行数 == apps=%d（lines=%d）" % (apps_n, len(ow_list)),
              ow_head is not None and len(ow_list) == apps_n)

        # ---- P3 idx 连续 0..apps-1，无缺无重 ----
        idxs = [t[0] for t in ow_list]
        want_idx = list(range(apps_n)) if apps_n > 0 else []
        check("P3 idx 连续 0..apps-1 无缺无重（实测 %s）" % (idxs or "无"),
              bool(want_idx) and sorted(idxs) == want_idx)

        # ---- P4 清单里有「记事本」（本批主判据）----
        hit = [t for t in ow_list if NP_LABEL_RE.search(t[2])]
        info["notepad"] = None
        if hit:
            npad = hit[0]
            info["notepad"] = {"idx": npad[0], "id": npad[1], "label": npad[2]}
            print("  [info] 清单里的「记事本」项：idx=%d id=%d name=%s"
                  % (npad[0], npad[1], npad[2]))
        else:
            print("  [info] 清单里没有「记事本」项（labels=%s）" % [t[2] for t in ow_list])
        check("P4 清单里有「记事本」（label 含 notepad / 记事本）",
              bool(hit), ("idx=%d id=%d name=%s" % hit[0]) if hit else "（清单里没有记事本项）")

        # ---- P5 记事本项的 id == --expect-id（取不到就 FAIL，不跳过）----
        np_id = hit[0][1] if hit else None
        check("P5 记事本项 id == %d（实测 %s）" % (args.expect_id, "取不到" if np_id is None else np_id),
              np_id is not None and np_id == args.expect_id)

        # ---- P6 原有 9 项的代表还在（防"补了一项把别人顶掉"）----
        low = [t[2].lower() for t in ow_list]
        missing = [k for k in KEEP_LABELS if not any(k in x for x in low)]
        check("P6 原有项代表仍在（%s）" % "/".join(KEEP_LABELS),
              not missing and bool(low), "缺少=%s labels=%s" % (missing, low))

        # ---- P8 policy apps == 面板 apps ----
        pol_apps = None if pol is None else int(pol.group(2))
        if pol_apps is None or apps_n < 0:
            # 任一侧取不到 = 无法对账 = UNVERIFIED，**不算 PASS**（state 保持红）
            check("P8 [SESS64] policy apps 与面板 apps 一致：UNVERIFIED（policy_apps=%s 面板 apps=%s）"
                  % ("取不到" if pol_apps is None else pol_apps,
                     "取不到" if apps_n < 0 else apps_n), False,
                  "两侧至少一侧拿不到 —— 不判绿")
        else:
            check("P8 [SESS64] policy apps=%d == 面板 apps=%d" % (pol_apps, apps_n),
                  pol_apps == apps_n,
                  "" if pol_apps == apps_n else
                  "不一致（差异多半来自 kernel/explorer64.cpp:2410 EXP_OW_LIST_MAX 的上限截断）")

        # 收尾：把面板关掉（按 ESC = explorer64.cpp:3977 的取消分支），只为让后面的日志安静；
        # 这一步**不产生判据**，等不到也不影响结论。
        mon.key("esc", wait=1.0)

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
            print("[ow_panel_list] --keep：保留夹具目录 %s" % tmp)
        else:
            try:
                shutil.rmtree(tmp, ignore_errors=True)
            except Exception:                               # noqa: BLE001
                pass
        if qemu_leftover():
            print("[ow_panel_list] 警告：仍有 qemu-system-x86_64 进程存活")

    # ---- P7 全程 PANIC：放在最后，用的是"杀之前抓下来的"那份日志 ----
    if not any(n.startswith("P7 ") for n, _ in checks):
        check("P7 全程无 PANIC / TRIPLE FAULT",
              bool(final_log) and ("PANIC" not in final_log)
              and ("TRIPLE FAULT" not in final_log),
              "" if final_log else "串口日志为空 —— 拿不到就不判绿")

    passed = state["ok"]
    npass = sum(1 for _, c in checks if c)
    print("\n==== owpanel: %d/%d PASS ====" % (npass, len(checks)))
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
