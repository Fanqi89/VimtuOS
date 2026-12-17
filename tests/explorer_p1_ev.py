#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/explorer_p1_ev.py - 第三十六批「P1 explorer ring-3 最小前置接口批」验收

被验对象（本批不搬应用；探针只注入**临时盘副本**，不进系统卷、不进内核）：
  1) ABI 54 op=6 to_recycle(letter, path_va) —— 删除入回收站（转发 trash64_put64：同卷 rename +
     写 /Recycle/.meta/<name>.txt 的 orig=<全路径>；与 explorer64.cpp:2120 同一份语义）
     on  打点 `[RV64] to_recycle letter=<C|-> path=<p> rc=<0|-2|-30>`（≤96 行，与 op=4/5 共用）
     off -> `[SYSCALL] deny nr=54 arg=0000000000000006` + -38 ENOSYS
  2) int 0x80 号 37 cfg_read(op) —— 只读配置位（op=0 ui.explorer.show_system / op=1 ui.lang 中文位）
     on  打点 `[CFG64] get key=<show_system|lang_zh> val=<0|1>`（≤96 行）
     off -> `[SYSCALL] deny nr=37 arg=0000000000000000|…0001` + -38 ENOSYS
  单变量反向对照开关 = kernel/p1_64.h 的 `EXPLORER_P1_CHANNEL`（scratch/p1_line.py on|off 只改这一行）。
  两条已裁定「不做」的（本批不开接口，登记在交接单）：FAT32 覆写降级 · .vap 启动带条件不做。

探针（user/apps/p1probe.c -> build64/p1probe；不进系统卷、不进内核）：
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/p1probe", data, mode=0o755)
  （经 vol_alias 落到卷内 /usr/bin/p1probe）。启动 = 桌面终端敲 `elfrun bg /bin/p1probe`
  （不阻塞 gui64 线程、不带 argv）；敲完**立刻**按一次 ctrl-shift-w（探针先睡 6000 tick-ms，
  终端在这窗口内最小化 -> 桌面可见，像素判据才看得到图标）。

探针时序（测试按它对表；★ 所有等待都是 tick 基准，TCG 下 tick 比墙钟快 ~1.4× -> 窗口按 3-4 倍余量）：
  sleep 6000 -> `[P1] phase=cfg` + `P1 cfg c0= c1= op9=`（号 37 的 3 次调用）
  -> `[P1] phase=drop`：建 /tmp/p1_drop.txt（11 B）-> op=5 drop_file('C', (600,420)) -> op=3 desktop() 计数
     -> `P1 drop call rc= before= after= mk= bytes=`
  -> `[P1] phase=icon` -> sleep 8000（测试截「桌面有图标」）
  -> `[P1] phase=recycle`：op=6 to_recycle('C', /home/vimtu/Desktop/p1_drop.txt) -> `P1 recyc call rc= before=`
  -> `[P1] phase=gone` -> sleep 8000（测试截「图标消失」——桌面项按 vfs 世代实时刷新）
  -> `[P1] phase=base` -> sleep 6000（测试截「无图标干净基线」；★ 放最后：drop/recycle 的整屏重绘已把屏幕刷干净，
     最小化终端那一帧在负载高时可能还是旧像素 —— [DOCK64] minimize fly frames=0）
  -> `[P1] phase=err`：5 个错面 + op=9 -> `P1 err e1= e2= e3= e4= e5= op9=`
  -> `P1 recyc again rc=` -> `P1 done=0` 退出（随后 `[PROC64] exit pid=<n> code=0`）。

===================== --expect on 的判据 =====================
  夹具：p1probe 注入成功；boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）；C: = 系统卷；
        [DESK64] item 我的电脑/回收站/终端 在默认位 (24,24)/(24,108)/(24,192)；打开终端（[APP] term opened）。
  启动：`[ELF64] load path=/bin/p1probe … via=execve` + `[P1] ver=1 pid=<n>` + ctrl-shift-w 热键打点。
  cfg（on）：`P1 cfg c0=0 c1=1 op9=-22`；内核 `[CFG64] get key=show_system val=0`、`[CFG64] get key=lang_zh val=1`。
  cfg（off）：`P1 cfg c0=-38 c1=-38 op9=-38`（整条 case 37 被宏撤）；`[SYSCALL] deny nr=37 arg=0000000000000000`/`…0001` 各 ≥1；无 `[CFG64] get`。
  drop（on/off 相同，op=5 是第三十四批已收接口）：`P1 drop call rc=0 before=3 after=4 mk=<fd>=0..> bytes=11`；
        `[DESK64] file add idx=3 kind=9 dir=0 vol=0 path=/home/vimtu/Desktop/p1_drop.txt x=.. y=.. total=4
        why=explorer-cross moved=1`。
  icon（像素，on/off 相同）：rect R=(628,432,80,90) 内「icon 帧 vs base 帧」差异取样点数 >= 100；
        对照矩形 F=(100,650,40,40) 差异 <= 20（画面没整体变）。
  recyc（on）：`P1 recyc call rc=0 before=4`；`[RV64] to_recycle letter=C path=/home/vimtu/Desktop/p1_drop.txt rc=0`；
        `[TRASH64] put name=p1_drop.txt orig=/home/vimtu/Desktop/p1_drop.txt type=file vol=0 rc=0 why=- meta=1`。
  gone（像素，on）: rect R 内「gone 帧 vs base 帧」差异 <= 40（图标消失回到基线）；
        `[DESK64]` 桌面项数回到 3（不再有 p1_drop.txt 的 item 行之后更新——见详情）。
  err（on）：`P1 err e1=-2 e2=-22 e3=-14 e4=-22 e5=-22 op9=-22`；`P1 recyc again rc=-2`。
  收尾：`P1 done=0`；`[PROC64] exit pid=<探针 pid> code=0`；`[ELF64] run cmd path=/bin/p1probe rc=0 via=proc pid=<n> code=0`；
        forbid（PANIC / TRIPLE FAULT / `[SYSCALL] enosys nr=54` / `[SYSCALL] enosys nr=37`）。
  宿主真值（独立解析临时盘副本，不经内核）：/Recycle/p1_drop.txt == b"p1-recycle\\n"；
        /Recycle/.meta/p1_drop.txt.txt 含 orig=/home/vimtu/Desktop/p1_drop.txt 与 type=file；
        （★ trash64 的元数据文件名 = **条目名 + ".txt"**，条目名本身带扩展名 -> p1_drop.txt.txt）
        /home/vimtu/Desktop/p1_drop.txt 已不在。

===================== --expect off 的判据（EXPLORER_P1_CHANNEL 0）=====================
  cfg：c0=-38 c1=-38 op9=-38（整条 case 37 被宏撤）；deny nr=37 arg=0000000000000000/…0001 各 ≥1；无 [CFG64] get。
  drop / icon 像素：与 on 相同（ABI 54 op=5 属第三十四批 cross 面，本开关不动它）。
  recyc：`P1 recyc call rc=-38 before=4`；`[SYSCALL] deny nr=54 arg=0000000000000006` ≥1；
        无 `[RV64] to_recycle`、无 `[TRASH64] put`（文件没被搬）。
  gone（像素，off）：rect R 内「gone 帧 vs icon 帧」差异 <= 40（图标还在），且「gone vs base」>= 100。
  err（off）：e1..e5 全 -38、op9=-22；`P1 recyc again rc=-38`。
  收尾同上；宿主：/home/vimtu/Desktop/p1_drop.txt == b"p1-recycle\\n"（还在）；/Recycle/p1_drop.txt 不存在。

用法：py -3 tests/explorer_p1_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/p1probe）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
"""
import argparse
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
ROOT = os.path.dirname(HERE)
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

import explorer_prep_ev as ep          # noqa: E402  Vm / boot_vm / type_cmd / open_terminal / host_read_vol / pick_line
import ghost_drag_ev as gd             # noqa: E402  shot / diff_files
import proc64_test as p64              # noqa: E402  find_qemu

SECTOR = 512
PART_MAIN_LBA = ep.PART_MAIN_LBA
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
P1PROBE = os.path.join(ROOT, "build64", "p1probe")
PROBE_GUEST_PATH = "/bin/p1probe"

DESK_DROP = "/home/vimtu/Desktop/p1_drop.txt"
TRASH_DROP = "/Recycle/p1_drop.txt"
TRASH_META = "/Recycle/.meta/p1_drop.txt.txt"   # 条目名（p1_drop.txt）+ ".txt"（trash64.cpp tr_meta_write 口径）
DROP_TEXT = b"p1-recycle\n"

ICON_RECT = (628, 432, 80, 90)         # 图标格（drop 落点 (600,420) 吸附到 (640,444) 附近）
FAR_RECT = (100, 650, 40, 40)          # 对照矩形（空白桌面；三帧都不该变）
ICON_MIN = 100                          # icon vs base：至少这么多取样点变了（step=2 -> 1800 个取样点）
GONE_MAX = 40                           # gone vs base（on）/ gone vs icon（off）：几乎不变
FAR_MAX = 20                            # 对照矩形：不许变
FORBIDDEN = ("PANIC", "TRIPLE FAULT", "[SYSCALL] enosys nr=54", "[SYSCALL] enosys nr=37")

RX_VER = re.compile(r"\[P1\] ver=1 pid=(\d+)")
RX_CFG = re.compile(r"P1 cfg c0=(-?\d+) c1=(-?\d+) op9=(-?\d+)")
RX_DROP = re.compile(r"P1 drop call rc=(-?\d+) before=(-?\d+) after=(-?\d+) mk=(-?\d+) bytes=(-?\d+)")
RX_RECYC = re.compile(r"P1 recyc call rc=(-?\d+) before=(-?\d+)")
RX_ERR = re.compile(r"P1 err e1=(-?\d+) e2=(-?\d+) e3=(-?\d+) e4=(-?\d+) e5=(-?\d+) op9=(-?\d+)")
RX_AGAIN = re.compile(r"P1 recyc again rc=(-?\d+)")
HOTKEY_LINE = r"\[UI\] hotkey ctrl\+shift\+w minimize"


def inject_probe(disk_path):
    """把 build64/p1probe 注入**临时盘副本**的主分区卷内 /bin/p1probe（mode 0755）。"""
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        TP = ep.load_mod("tccpack_p1", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[p1] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(P1PROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[p1] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[p1] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/p1probe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[p1] 注入失败：%s" % e)
        return False


def wait_re(vm, rx, timeout, since=0, poll=0.12):
    """轮询等串口里出现正则 rx（QEMU 退了立刻结束）。返回 match 或 None。"""
    crx = re.compile(rx) if isinstance(rx, str) else rx
    dl = time.time() + timeout
    while True:
        m = crx.search(vm.log()[since:])
        if m is not None:
            return m
        if vm.proc.poll() is not None or time.time() > dl:
            return None
        time.sleep(poll)


def main():
    ap = argparse.ArgumentParser(description="P1 explorer ring-3 最小前置接口批验收（ABI 54 op=6 to_recycle · int 0x80 37 cfg_read）")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 本批接口在（kernel/p1_64.h 的 EXPLORER_P1_CHANNEL 1）；"
                         "off = 单变量反向对照（EXPLORER_P1_CHANNEL 0：只撤本批两个接口）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    print("=== explorer_p1_ev：第三十六批「P1 explorer ring-3 最小前置接口批」验收（--expect %s）===" % args.expect)
    print("[p1] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % ep.host_load_pct())

    if not os.path.isfile(P1PROBE):
        print("[p1] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/apps/p1probe.c -> build64/p1probe；"
              "不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）" % (P1PROBE, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[p1] 探针：%s（%d B）；系统盘：%s" % (P1PROBE, os.path.getsize(P1PROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_p1_")
    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        ok = bool(cond)
        state["ok"] = state["ok"] and ok
        checks.append((name, ok))
        print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  " + str(detail)) if detail else ""))
        return ok

    def forbid(tag, log):
        for bad in FORBIDDEN:
            check("%s：不得出现 %s" % (tag, bad), bad not in log, "count=%d" % log.count(bad))

    vm = None
    exp_on = (args.expect == "on")
    try:
        # ==================== 阶段 0：夹具（一块临时盘副本 + 注入 p1probe）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 p1probe）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)
        print("[p1] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        inj_ok = inject_probe(disk0)
        check("夹具：build64/p1probe 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/p1probe）" % PROBE_GUEST_PATH, inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")
        pre_desk = ep.host_read_vol(disk0, DESK_DROP)
        check("夹具：注入后的临时盘上 %s 还不存在（干净起点）" % DESK_DROP, not pre_desk, "got=%r" % (pre_desk,))

        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = ep.boot_vm(qemu, [disk0], serial, "Vimtu64-p1", args.timeout)
        check("boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, serial))
        if not ready:
            raise RuntimeError("boot 没进桌面（serial=%s）" % serial)
        log0 = vm.log()
        rx_c = r"\[DRV64\] letter=C: disk=0 part=2 fs=VimtuFS2"
        check("boot：C: = 系统卷（[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2）",
              re.search(rx_c, log0) is not None, ep.pick_line(log0, rx_c))
        vm.wait_log("[DESK64] init", 20)
        items = {}
        t_end = time.time() + 12
        while time.time() < t_end:
            items = ep.desk_items(vm)
            kinds = set(v[1] for v in items.values())
            if 0 in kinds and 1 in kinds:
                break
            time.sleep(0.3)
        ok_items = (items.get("我的电脑", (0, -1, 0, 0))[1] == 0 and items.get("回收站", (0, -1, 0, 0))[1] == 1
                    and items.get("终端", (0, -1, 0, 0))[1] == 2
                    and items["我的电脑"][2:4] == (24, 24) and items["回收站"][2:4] == (24, 108)
                    and items["终端"][2:4] == (24, 192))
        check("boot：[DESK64] item 三项在默认位 我的电脑(24,24)/回收站(24,108)/终端(24,192)",
              ok_items, "items=%s" % {k: (v[1], v[2], v[3]) for k, v in items.items()})

        # ==================== 阶段 2：打开终端 ====================
        print("=== 阶段 2：打开终端（开始菜单 1 = 终端）===")
        term_ok = ep.open_terminal(vm, mon)
        check("boot：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_ok)
        if not term_ok:
            raise RuntimeError("终端没打开")

        # ==================== 阶段 3：起探针（elfrun bg）+ 立刻 Ctrl+Shift+W ====================
        print("=== 阶段 3：终端敲 `elfrun bg /bin/p1probe` 后立刻按一次 ctrl-shift-w ===")
        since = len(vm.log())
        ep.type_cmd(mon, "elfrun bg /bin/p1probe")
        m_ver = wait_re(vm, RX_VER, 20, since, poll=0.08)
        mon.key("ctrl-shift-w", wait=0.9)
        m_hot = wait_re(vm, HOTKEY_LINE, 3, since, poll=0.08)
        m_ld = wait_re(vm, r"\[ELF64\] load path=/bin/p1probe [^\r\n]*via=execve", 5, since, poll=0.08)
        check("%s：探针经 `elfrun bg` 装载（[ELF64] load path=/bin/p1probe … via=execve）" % args.expect,
              m_ld is not None, m_ld.group(0) if m_ld else "（缺 [ELF64] load 行）")
        check("%s：探针启动（[P1] ver=1 pid=<n>）" % args.expect, m_ver is not None,
              m_ver.group(0) if m_ver else "（缺 [P1] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
        check("%s：按 ctrl-shift-w 最小化终端（[UI] hotkey ctrl+shift+w minimize）" % args.expect,
              m_hot is not None, m_hot.group(0) if m_hot else "（缺热键打点）")
        if m_ver is None:
            raise RuntimeError("探针没起来（[P1] ver=1 没出现）")
        probe_pid = int(m_ver.group(1))
        print("[p1] 探针 pid=%d" % probe_pid)

        # ==================== 阶段 4：cfg 只读口（int 0x80 号 37）====================
        print("=== 阶段 4：cfg 只读口（P1 cfg c0= c1= op9= + 内核 [CFG64] get / deny nr=37）===")
        m_cfg = wait_re(vm, RX_CFG, 30, since)
        if exp_on:
            check("on：cfg_read：c0=0（ui.explorer.show_system 默认 0）c1=1（ui.lang 中文）op9=-22",
                  m_cfg is not None and m_cfg.groups() == ("0", "1", "-22"),
                  m_cfg.group(0) if m_cfg else "（缺 P1 cfg 行）")
            seg = vm.log()[since:]
            m_s = re.search(r"\[CFG64\] get key=show_system val=0\b", seg)
            m_l = re.search(r"\[CFG64\] get key=lang_zh val=1\b", seg)
            check("on：内核 [CFG64] get key=show_system val=0", m_s is not None,
                  m_s.group(0) if m_s else ep.pick_line(seg, r"\[CFG64\][^\r\n]*"))
            check("on：内核 [CFG64] get key=lang_zh val=1", m_l is not None,
                  m_l.group(0) if m_l else ep.pick_line(seg, r"\[CFG64\][^\r\n]*"))
        else:
            check("off：cfg_read 全 -38（c0=-38 c1=-38 op9=-38：整条 case 37 被宏撤，与 case 56 同口径）",
                  m_cfg is not None and m_cfg.groups() == ("-38", "-38", "-38"),
                  m_cfg.group(0) if m_cfg else "（缺 P1 cfg 行）")
            seg = vm.log()[since:]
            n0 = len(re.findall(r"\[SYSCALL\] deny nr=37 arg=0000000000000000\b", seg))
            n1 = len(re.findall(r"\[SYSCALL\] deny nr=37 arg=0000000000000001\b", seg))
            check("off：[SYSCALL] deny nr=37 arg=0000000000000000 出现（>=1）", n0 >= 1, "count=%d" % n0)
            check("off：[SYSCALL] deny nr=37 arg=0000000000000001 出现（>=1）", n1 >= 1, "count=%d" % n1)
            check("off：没有 [CFG64] get 行（通道被撤 -> 内核不打点）", "[CFG64] get" not in seg,
                  "count=%d" % seg.count("[CFG64] get"))

        # ==================== 阶段 6：op=5 drop_file（第三十四批已收接口；op=6 的前置）====================
        print("=== 阶段 6：op=5 drop_file 放到桌面（P1 drop call + [DESK64] file add）===")
        m_drop = wait_re(vm, RX_DROP, 60, since)
        check("%s：drop_file：rc=0 before=3 after=4 mk=<fd>=0..> bytes=11（/tmp/p1_drop.txt 11 B）" % args.expect,
              m_drop is not None and m_drop.group(1) == "0" and m_drop.group(2) == "3"
              and m_drop.group(3) == "4" and int(m_drop.group(4)) >= 0 and m_drop.group(5) == "11",
              m_drop.group(0) if m_drop else "（缺 P1 drop call 行）")
        seg = vm.log()[since:]
        m_fa = re.search(r"\[DESK64\] file add idx=(\d+) kind=9 dir=0 vol=(\d+) "
                         r"path=/home/vimtu/Desktop/p1_drop\.txt x=(\d+) y=(\d+) total=(\d+) "
                         r"why=explorer-cross moved=1\b", seg)
        check("%s：[DESK64] file add kind=9 dir=0 path=/home/vimtu/Desktop/p1_drop.txt total=4 "
              "why=explorer-cross moved=1" % args.expect,
              m_fa is not None and m_fa.group(5) == "4",
              m_fa.group(0) if m_fa else ep.pick_line(seg, r"\[DESK64\] file add[^\r\n]*"))

        # ==================== 阶段 7：图标帧（桌面有图标）====================
        print("=== 阶段 7：图标帧（[P1] phase=icon 后截 icon.ppm；像素比较统一放到 9b 基线之后）===")
        m_icon = wait_re(vm, r"\[P1\] phase=icon\b", 60, since)
        check("%s：探针到图标窗（[P1] phase=icon）" % args.expect, m_icon is not None)
        time.sleep(0.9)
        icon_ppm = gd.shot(mon, os.path.join(tmp, "p1_icon.ppm"))
        check("%s：图标帧截图（screendump -> P6 PPM）" % args.expect, icon_ppm is not None)

        # ==================== 阶段 8：op=6 to_recycle ====================
        print("=== 阶段 8：op=6 to_recycle（P1 recyc call + [RV64] to_recycle / [TRASH64] put / deny）===")
        m_rec = wait_re(vm, RX_RECYC, 60, since)
        if exp_on:
            check("on：to_recycle：rc=0 before=4（桌面项在删之前还是 4）",
                  m_rec is not None and m_rec.groups() == ("0", "4"),
                  m_rec.group(0) if m_rec else "（缺 P1 recyc call 行）")
            seg = vm.log()[since:]
            m_rv = re.search(r"\[RV64\] to_recycle letter=C path=/home/vimtu/Desktop/p1_drop\.txt rc=0\b", seg)
            check("on：内核 [RV64] to_recycle letter=C … rc=0", m_rv is not None,
                  m_rv.group(0) if m_rv else ep.pick_line(seg, r"\[RV64\] to_recycle[^\r\n]*"))
            m_tp = re.search(r"\[TRASH64\] put name=p1_drop\.txt orig=/home/vimtu/Desktop/p1_drop\.txt "
                             r"type=file vol=0 rc=0 why=- meta=1\b", seg)
            check("on：[TRASH64] put name=p1_drop.txt orig=/home/vimtu/Desktop/p1_drop.txt type=file vol=0 "
                  "rc=0 why=- meta=1（同卷 rename + 写 .meta）", m_tp is not None,
                  m_tp.group(0) if m_tp else ep.pick_line(seg, r"\[TRASH64\] put[^\r\n]*"))
        else:
            check("off：to_recycle rc=-38 before=4（通道被撤 -> -ENOSYS）",
                  m_rec is not None and m_rec.groups() == ("-38", "4"),
                  m_rec.group(0) if m_rec else "（缺 P1 recyc call 行）")
            seg = vm.log()[since:]
            n6 = len(re.findall(r"\[SYSCALL\] deny nr=54 arg=0000000000000006\b", seg))
            check("off：[SYSCALL] deny nr=54 arg=0000000000000006 出现（>=1）", n6 >= 1, "count=%d" % n6)
            check("off：没有 [RV64] to_recycle 行（内核不打点）", "[RV64] to_recycle" not in seg,
                  "count=%d" % seg.count("[RV64] to_recycle"))
            check("off：没有 [TRASH64] put 行（文件没被搬）", "[TRASH64] put" not in seg,
                  ep.pick_line(seg, r"\[TRASH64\] put[^\r\n]*"))

        # ==================== 阶段 9：消失帧 ====================
        print("=== 阶段 9：消失帧（[P1] phase=gone 后截 gone.ppm）===")
        m_gone = wait_re(vm, r"\[P1\] phase=gone\b", 60, since)
        check("%s：探针到消失窗（[P1] phase=gone）" % args.expect, m_gone is not None)
        time.sleep(1.1)
        gone_ppm = gd.shot(mon, os.path.join(tmp, "p1_gone.ppm"))
        check("%s：消失帧截图（screendump -> P6 PPM）" % args.expect, gone_ppm is not None)

        # ==================== 阶段 9b：基线帧（★ 放最后：屏幕已被 drop/recycle 的整屏重绘刷干净）====================
        print("=== 阶段 9b：基线帧（[P1] phase=base 后截 base.ppm；此时桌面无 p1_drop 图标）===")
        m_base = wait_re(vm, r"\[P1\] phase=base\b", 60, since)
        check("%s：探针到基线窗（[P1] phase=base）" % args.expect, m_base is not None)
        time.sleep(0.8)
        base_ppm = gd.shot(mon, os.path.join(tmp, "p1_base.ppm"))
        check("%s：基线截图（screendump -> P6 PPM）" % args.expect, base_ppm is not None)

        # ---- 像素判据（统一用 9b 的干净基线；阈值与最初设计一致）----
        n_ib, mx_ib, err_ib = gd.diff_files(icon_ppm, base_ppm, ICON_RECT)
        n_if, mx_if, err_if = gd.diff_files(icon_ppm, base_ppm, FAR_RECT)
        if exp_on:
            check("on：像素 icon vs base：rect %s 内差异取样点 %d >= %d（图标真上屏）"
                  % (ICON_RECT, n_ib, ICON_MIN), n_ib >= ICON_MIN,
                  "n=%d max=%d %s" % (n_ib, mx_ib, err_ib))
            check("on：像素 icon vs base：对照矩形 %s 内差异 %d <= %d（画面没整体变）"
                  % (FAR_RECT, n_if, FAR_MAX), n_if <= FAR_MAX,
                  "n=%d max=%d %s" % (n_if, mx_if, err_if))
            n_gb, mx_gb, err_gb = gd.diff_files(gone_ppm, base_ppm, ICON_RECT)
            check("on：像素 gone vs base：rect %s 内差异 %d <= %d（图标消失回到基线）"
                  % (ICON_RECT, n_gb, GONE_MAX), n_gb <= GONE_MAX,
                  "n=%d max=%d %s" % (n_gb, mx_gb, err_gb))
            n_gi, mx_gi, err_gi = gd.diff_files(icon_ppm, gone_ppm, ICON_RECT)
            check("on：像素 icon vs gone：rect %s 内差异 %d >= %d（同一对帧的反向对照）"
                  % (ICON_RECT, n_gi, ICON_MIN), n_gi >= ICON_MIN,
                  "n=%d max=%d %s" % (n_gi, mx_gi, err_gi))
        else:
            check("off：像素 icon vs base：rect %s 内差异 %d <= %d（off 下 base 帧与 icon 帧一样都有图标）"
                  % (ICON_RECT, n_ib, GONE_MAX), n_ib <= GONE_MAX,
                  "n=%d max=%d %s" % (n_ib, mx_ib, err_ib))
            n_gi, mx_gi, err_gi = gd.diff_files(gone_ppm, icon_ppm, ICON_RECT)
            check("off：像素 gone vs icon：rect %s 内差异 %d <= %d（图标还在，没消失）"
                  % (ICON_RECT, n_gi, GONE_MAX), n_gi <= GONE_MAX,
                  "n=%d max=%d %s" % (n_gi, mx_gi, err_gi))
            check("off：像素 icon vs base：对照矩形 %s 内差异 %d <= %d（画面没整体变）"
                  % (FAR_RECT, n_if, FAR_MAX), n_if <= FAR_MAX,
                  "n=%d max=%d %s" % (n_if, mx_if, err_if))

        # ==================== 阶段 10：错面 + 重复删除 ====================
        print("=== 阶段 10：错面（P1 err …）+ 重复删除（P1 recyc again rc=）===")
        m_err = wait_re(vm, RX_ERR, 60, since)
        if exp_on:
            check("on：错面 e1=-2 e2=-22 e3=-14 e4=-22 e5=-22 op9=-22",
                  m_err is not None and m_err.groups() == ("-2", "-22", "-14", "-22", "-22", "-22"),
                  m_err.group(0) if m_err else "（缺 P1 err 行）")
        else:
            check("off：错面 e1..e5 全 -38（宏 0 先拒，不校验参数）而 op9=-22",
                  m_err is not None and m_err.groups() == ("-38", "-38", "-38", "-38", "-38", "-22"),
                  m_err.group(0) if m_err else "（缺 P1 err 行）")
        m_ag = wait_re(vm, RX_AGAIN, 30, since)
        check("%s：再试一次 to_recycle rc=%d（on: 已被搬走 -> -2；off: -38）"
              % (args.expect, -2 if exp_on else -38),
              m_ag is not None and m_ag.group(1) == ("-2" if exp_on else "-38"),
              m_ag.group(0) if m_ag else "（缺 P1 recyc again 行）")

        # ==================== 阶段 11：收尾 ====================
        print("=== 阶段 11：收尾（P1 done=0 / [PROC64] exit / [ELF64] run cmd）===")
        m_done = wait_re(vm, r"P1 done=0\b", 60, since)
        check("%s：探针收尾 P1 done=0" % args.expect, m_done is not None,
              m_done.group(0) if m_done else "（缺 P1 done=0 行）")
        m_exit = wait_re(vm, r"\[PROC64\] exit pid=%d code=0[^\r\n]*" % probe_pid, 30, since)
        check("%s：探针真退场 [PROC64] exit pid=%d code=0（elfrun bg 装载即返回，退出看这条）"
              % (args.expect, probe_pid), m_exit is not None,
              m_exit.group(0) if m_exit else "（缺 pid=%d 的 [PROC64] exit 行）" % probe_pid)
        m_term = wait_re(vm, r"\[ELF64\] run cmd path=/bin/p1probe rc=0 via=proc pid=\d+ code=0[^\r\n]*", 40, since)
        check("%s：elfrun bg 装载见证 [ELF64] run cmd path=/bin/p1probe rc=0 via=proc pid=<n> code=0" % args.expect,
              m_term is not None, m_term.group(0) if m_term else "（缺 [ELF64] run cmd 行）")

        # ==================== 阶段 12：杀 VM + 禁止项 + 宿主独立解析 ====================
        log = vm.log()
        vm.close()
        vm = None
        forbid(args.expect, log)
        print("=== 阶段 12：宿主机独立解析临时 disk0（不经内核、不启 QEMU）===")
        blob = ep.host_read_vol(disk0, TRASH_DROP)
        if blob is None:
            blob = ep.host_read_vol_utf8(disk0, TRASH_DROP)
        meta = ep.host_read_vol(disk0, TRASH_META)
        if meta is None:
            meta = ep.host_read_vol_utf8(disk0, TRASH_META)
        desk = ep.host_read_vol(disk0, DESK_DROP)
        if desk is None:
            desk = ep.host_read_vol_utf8(disk0, DESK_DROP)
        if exp_on:
            check("宿主：/Recycle/p1_drop.txt 存在且字节 == %r（真落盘进回收站）" % DROP_TEXT,
                  blob == DROP_TEXT, "got=%r（%s B）" % (blob, "None" if blob is None else len(blob)))
            ok_meta = (meta is not None and b"orig=/home/vimtu/Desktop/p1_drop.txt" in meta
                       and b"type=file" in meta)
            check("宿主：/Recycle/.meta/p1_drop.txt.txt 含 orig=/home/vimtu/Desktop/p1_drop.txt 与 type=file",
                  ok_meta, "got=%r" % (meta,))
            check("宿主：/home/vimtu/Desktop/p1_drop.txt 已不在（同卷改名搬走，不是复制）",
                  not desk, "got=%r" % (desk,))
        else:
            check("宿主：/home/vimtu/Desktop/p1_drop.txt 还在且字节 == %r（通道撤 -> 没搬）" % DROP_TEXT,
                  desk == DROP_TEXT, "got=%r（%s B）" % (desk, "None" if desk is None else len(desk)))
            check("宿主：/Recycle/p1_drop.txt 不存在（没有误搬）", not blob, "got=%r" % (blob,))

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
        try:
            lg = vm.log() if vm is not None else ""
            for rx in (r"\[P1\][^\r\n]*", r"P1 [^\r\n]*", r"\[RV64\][^\r\n]*", r"\[TRASH64\][^\r\n]*",
                       r"\[CFG64\][^\r\n]*", r"\[DESK64\] (?:file add|item)[^\r\n]*",
                       r"\[SYSCALL\] (?:deny|enosys)[^\r\n]*"):
                hits = re.findall(rx, lg)
                if hits:
                    print("  [诊断] /%s/ 最后 3 条：%s" % (rx, hits[-3:]))
        except Exception:                                           # noqa: BLE001
            pass
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[p1] --keep：保留临时目录 %s" % tmp)
        else:
            try:
                shutil.rmtree(tmp, ignore_errors=True)
            except Exception:       # noqa: BLE001
                pass

    ok_n = sum(1 for _, o in checks if o)
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if (state["ok"] and checks) else "FAIL", len(checks), ok_n, len(checks) - ok_n))
    for name, ok in checks:
        if not ok:
            print("  FAIL: %s" % name)
    return 0 if (state["ok"] and checks) else 1


if __name__ == "__main__":
    sys.exit(main())
