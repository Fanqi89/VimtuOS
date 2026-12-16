#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/explorer_cross_ev.py - 第三十四批「explorer 跨窗口接口批」验收

被验对象（本脚本不改内核、不搬应用；探针只注入**临时盘副本**）：
  1) ABI 54 op=4 lookup(xy, out)     —— 落点查询（24 B 定长记录；kind 0..6）
     on 打点 `[RV64] lookup x=<n> y=<n> kind=<k> idx=<n>`（每次成功一条）
  2) ABI 54 op=5 drop_file(letter|is_dir, xy, path) —— 放到桌面（源卷 = 入参）
     打点 `[RV64] drop_file letter=<L|-> x=<n> y=<n> rc=<0|-2|-28> path=<p>`
     + 既有 `[DESK64] file add idx=.. kind=9 dir=.. vol=.. path=.. x=.. y=.. total=.. why=explorer-cross moved=1`
  3) wl 事件类型 9 WL64_EV_VOLUME64 —— USB 热插拔重扫后的广播
     打点 `[WL64] volpush type=9 code=<n> letter=<n> n=<pid 数>`
  4) decor 新位 NOHIT（28 号 flags=0x2）—— 幽灵/纯覆盖层不当 wm 命中目标
     打点 `[WL64] decor id=<id> pid=<pid> flags=<n> mode=bare|window`
  5) /bin/wm 的「抓取者」—— 客户端内容区按下后，出窗 MOVE/UP 仍投给它
     打点 `[WM] grab start surf=<id>` / `[WM] grab end surf=<id>`
  单变量反向对照开关 = kernel/cross64.h 的 `EXPLORER_CROSS64_CHANNEL`（0 = 只撤本批面）。

探针（user/apps/crossprobe.c -> build64/crossprobe；不进系统卷、不进内核）：
  注入 = tools/tcc_pack_win.py 的 VolumeEdit：put("/bin/crossprobe", data, mode=0o755)
  （经 vol_alias 落到卷内 /usr/bin/crossprobe）。启动 = 桌面终端敲
  `elfrun bg /bin/crossprobe`（★ 不带 argv：`run <path> <arg...>` 会阻塞 gui64 线程在
  term_run_redir64 的等待循环里 -> 热键/最小化/渲染全停，见 ★a）；敲完**立刻**按一次
  ctrl-shift-w（探针先睡 6000 tick-ms，终端在这窗口内最小化 -> 桌面可见，lookup 才看得到图标/空白）。
  启动见证 = `[ELF64] load path=/bin/crossprobe … via=execve …`；
  收尾见证 = `[ELF64] run cmd path=/bin/crossprobe rc=0 via=proc pid=<n> code=0`。

探针时序（测试按它对表；★ 所有等待都是 tick 基准，TCG 下 tick 比墙钟快——首次验收实测 ~1.4×，
  kernel/terminal64.cpp:4630 记过"好几倍"——所以窗口一律按 3-4 倍余量取）：
  sleep 6000 -> phase lookup（4 次 lookup + lkerr）-> phase drop
  -> phase ghost：建 360x64 裸面（flags=0x2 NOHIT）纯色 0xFFE04020 -> move 到 (320,200)
     -> commit+dispatch x4 -> `CP ghost ... ready=1` -> **sleep 10000（tick-ms；测试在这窗内截图）**
     -> destroy -> `CP ghost down=1`
  -> phase wm：fork+exec /lib/wm.elf -> sleep 6000 -> 建 320x200 窗口面 A（decor=window）
     -> `CP wm surf=<A> ... ready=1` -> 建第二张 NOHIT 裸面 ghost2（120x64，0xFF20C0E0，由 wm 摆位）
     -> `CP ghost2 surf=<g2> w=120 h=64 ready=1` -> **事件循环 75 s tick（墙钟 50-75 s）**（打印所有非键盘事件）
     -> destroy -> `CP done=0` 退出（随后 `[PROC64] exit pid=<探针 pid> code=0`）。

QEMU 夹具（两块“外设”）：disk0 = build64/sysdisk.img 的临时副本 + 注入 crossprobe；
  stick = tests/ehci64_test.py 的 make_stick 造的 MBR + 真 FAT32 U 盘（失败兜底 4 MiB 全零）；
  QEMU 参数照 tests/ehci64_test.py:292-318 的 vm_args：`-drive ... index=0` + `-device usb-ehci,id=ehci`
  + `-blockdev node-name=stick,...` + `-device usb-storage,id=stickdev,drive=stick,bus=ehci.0`。
  热插拔 = monitor `device_del stickdev`（只拔不插）。

===================== --expect on 的判据 =====================
  夹具：crossprobe 注入成功；stick 造盘成功。
  boot：[GUI64] ready；[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2；[DESK64] item 找到 kind=1(回收站)/kind=0(我的电脑)；
        两者在默认位 我的电脑(24,24) / 回收站(24,108)（= 探针缺省中心 (48,48) / (48,132)）。
  启动：探针经 `elfrun bg`：`[ELF64] load path=/bin/crossprobe … via=execve …`。
  lookup：blank rc=0 kind=0 idx=-1；recycle rc=0 kind=3 idx=<回收站 idx> rx=x-4 ry=y-4 rw=56 rh=70；
          icon rc=0 kind=2 idx=<我的电脑 idx> rx/ry/rw/rh；dock rc=0 kind=4 idx=-1 rx=0 rw=1280；
          内核 [RV64] lookup 至少 4 条且四条坐标/kind/idx 都对得上。
  lkerr：badptr=-14 far=-22 neg=-22 op9=-22。
  drop：CP drop mk rc=<fd>=0..> bytes=11；CP drop call rc=0 before=3 after=4；
        内核 [RV64] drop_file letter=C ... rc=0 path=/tmp/cp_drop.txt；
        [DESK64] file add ... kind=9 dir=0 vol=<n> path=/home/vimtu/Desktop/cp_drop.txt ... total=4 why=explorer-cross moved=1；
        CP drop err e1=-2 e2=-22 e3=-14 e4=-22 e5=-22 e6=-2。
  ghost1：CP ghost surf=<gid> deco=0 move=0 x=320 y=200 w=360 h=64 ready=1；
        [WL64] decor id=<gid> pid=<探针 pid> flags=2 mode=bare；
        像素（10 s tick 窗内截图，P6 PPM）：(330,210) 与 (620,240) ≈ (0xE0,0x40,0x20) ±14，远离点 (100,650) 不是该色；
        没有 [DOCK64] ext-add surf=<gid>；CP ghost down=1。
  wm：CP wm spawn pid>0；[WM] composer seat=.. gpu=.. region=..（探针启动之后）；
        CP wm surf=<A> w=320 h=200 ready=1；[WM] surf id=<A> pid=.. rect=x,y,w,h（w=320 h=200）；
        CP ghost2 surf=<g2> w=120 h=64 ready=1；[WM] surf id=<g2> ... rect=g2x,g2y,120,64；
        ghost2 中心像素 ≈ (0x20,0xC0,0xE0) ±14（wm 合成器贴所有有缓冲的裸面）。
  ghost2 点击（在抓取之前）：在中心单击，找点击段里第一条
        `[WM] route surf=(\\d+) pid=\\d+ type=\\d+ x=(\\d+) y=(\\d+) sx=.. sy=..`（|x-cx|<=9 && |y-cy|<=9）
        -> **on 必须是 A**（wm_hit 跳过 NOHIT，命中下层 A）；且全文没有 `[WM] route surf=<g2>`。
  grab：[WM] grab start surf=<A> + [WM] grab end surf=<A>；
        探针收到出窗 MOVE（CP ev type=3 x≈outside.x y≈outside.y，|差|<=9）至少 1 条；
        探针收到出窗 UP（CP ev type=5 x≈outside.x y≈outside.y）至少 1 条 = 抓取生效；
        全文没有 `[WM] drag begin` 行（NOHIT 面被 wm_hit 跳过 -> 点击不会落到 ghost2 的拖拽条上）。
  volume：device_del stickdev -> [USBST] storage detached on EHCI -> rescan drive letters；
        [WL64] volpush type=9 code=1 letter=0 n>=1；探针 CP ev type=9 code=0x1 x=0 y=0。
  收尾：CP done=0；`[ELF64] run cmd path=/bin/crossprobe rc=0 via=proc pid=<n> code=0`；
        forbid（PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=54）。
  宿主真值：从临时盘副本独立解析 /home/vimtu/Desktop/cp_drop.txt == b"cross-drop\\n"。

===================== --expect off 的判据（EXPLORER_CROSS64_CHANNEL 0）=====================
  [CP] ver=1；lookup 4 条全部 rc=-38 kind=-1；CP lkerr badptr=-38 far=-38 neg=-38 op9=-22；
  [SYSCALL] deny nr=54 arg=0000000000000004 出现（>=1）；没有 [RV64] lookup 行。
  CP drop call rc=-38 before=3 after=3；CP drop err e1..e6 全 -38；
  [SYSCALL] deny nr=54 arg=0000000000000005 出现（>=1）；没有 [RV64] drop_file；没有 [DESK64] file add。
  ghost1 照旧：CP ghost ... ready=1 + 像素 ≈ (0xE0,0x40,0x20) + CP ghost down=1（既有 wl 面不受开关影响）。
  wm：CP wm surf / [WM] composer / ghost2 像素都在；ghost2 中心点第一条 route surf == <g2>（旧命中命中 NOHIT 面）；
  抓取步骤照做后：没有 [WM] grab start / [WM] grab end；旧命中把 NOHIT 裸面 ghost2 当目标 ->
  `[WM] drag begin id=<g2> grab=32,5 from=608,396`（ghost2 被 wm 拖走），探针在 outside 收到的
  CP ev type=5 带 surf=<g2> inside=1（同一条 type=3 的 x/y 一路跟着指针 —— 拖走的不是抓取）。
  device_del 后：[USBST] storage detached on EHCI 出现，但没有 [WL64] volpush、没有 CP ev type=9。
  CP done=0；forbid（PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=54）；宿主：桌面没有 cp_drop.txt。

★ 与任务书字面不符、按内核源码实际行为落判据的三处（交付报告里点名）：
  a) 发射方式：**不用 `run /bin/crossprobe <11 个整数>`** —— `run` 走 term_run_redir64
     （kernel/terminal64.cpp:4551）在 gui64 线程里 `task_sleep64(2)` 同步等探针退出（最长 120 tick-秒），
     期间热键/最小化/渲染全停（首次验收实测：ctrl-shift-w 不生效、终端窗口一直压着桌面、lookup
     blank/recycle/icon 全 kind=1；内层 panic64_watchdog_pause/unpause 还把外层 pause 清掉 ->
     20 s 看门狗 PANIC）。改用 `elfrun bg /bin/crossprobe`（terminal64.cpp:5048 装载完立刻返回；
     探针 printf 走 int 0x80 write(1) -> 串口原样 `CP ...` 行，不进终端窗口）：**不带 argv** ->
     探针一律走缺省 `A[11] = {640,300,48,132,48,48,320,200,600,420,760}`，即桌面项默认位
     我的电脑(24,24)->中心(48,48)、回收站(24,108)->中心(48,132)，drop=(600,420)。
     测试另有「boot：桌面项在默认位」判据把缺省坐标钉死；探针的 argv 解析保留（兼容 `run`），
     但本脚本不再用 `run`，`run` 的 argv 上限 8 项（terminal64.cpp:4969）因此不再触及。
     `[RV64] drop_file` 的 x/y 按内核实际打的 600,420 核对（不写死 700）。
  b) ghost2 在 wm 阶段会被摆在屏幕中心附近、**与窗口 A 重叠**（wm_place center+cascade：
     A 约 (480,300,320,200)、ghost2 约 (608,396,120,64)）。所以点 ghost2 中心：
     * on：wm_hit 跳过 NOHIT -> 命中下层 A -> `[WM] route surf=<A> ... x≈cx y≈cy`（不是 route none）。
       **不能**用探针 CP ev 的 surf 判 NOHIT：探针看到的 se.surf 是内核 wl64_dispatch 用
       wl64_hit64 按坐标重算的（kernel/wl64.cpp:330 也跳过 NOHIT -> 探针一侧同样看到 A）；
       「wm 有没有把 ghost2 当命中目标」只能看 `[WM] route surf=` 行。
     * off：wm_hit 命中 ghost2（id 更大）-> `[WM] route surf=<g2> ...`。
     判据 = 点击段里第一条落在中心的 `[WM] route surf` 的 id：on==A / off==g2。
  c) 鼠标**不 park**：kernel/input.cpp:663-664 mouse_init() 把光标置 (512,384)，之后到本测试动手前
     没有任何鼠标事件（键盘只走 sendkey）。探针 wm 阶段的事件循环是 75 s tick（墙钟 50-75 s），而
     park 90 次 + 走到窗口中心 ≈ 15 s/次 —— 两次手势（ghost2 点 + 抓取拖拽）用 goto_abs 绝对放不下。
     所以按“已知起点 (512,384) + ex.move_px 精确步进”走（move_px 收尾残差清零），并用
     `[WM] route`（ghost2 点落点）/ 探针 `CP ev type=3 inside=0`（拖拽落点）做有界闭环校正。

最可能不稳的判据（实测时先看这几条）：
  * 幽灵 1 的像素窗是 10 s tick（探针 vimtu64_sleep_ms(10000)；tick 比墙钟快 ~1.4×）：本脚本在 `CP ghost ... ready=1`
    出现后**立刻**连拍 3 张 P6 PPM（每张 ~0.5 s）取第一张满足的；若 PIT tick 比墙钟快，
    窗口会更短。失败时 detail 里会打印每张的采样值。
  * ghost2 与抓取都在探针 75 s tick 事件循环之内：脚本把 device_del 提前到 ghost2 采样之后、
    ghost2 点击之前（卷事件与抓取互不依赖），给 detach/rescan/volpush 留 ~15 s 余量。
  * [WM] route surf= 只有 16 行预算（user/wm/wm.c:131）：ghost2 点必须在抓取之前（先吃完就没了）。
  * PS/2 包偶发丢包：拖拽落点有闭环校正（探针 CP ev type=3 inside=0 的实际坐标），
    ghost2 点落点也有一次基于 [WM] route 坐标的纠正。

用法：py -3 tests/explorer_cross_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/crossprobe 这种“跑不了”）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）

复用（不另造一套）：
  tests/explorer_prep_ev.py : Vm（端口重试/日志/杀进程）/ type_cmd / open_terminal / desk_items /
                              host_read_vol / host_read_vol_utf8 / host_load_pct / load_mod / pick_line
  tests/ghost_drag_ev.py    : shot（screendump -> P6 PPM）/ read_ppm / sample / dist
  tests/ehci64_test.py      : make_stick（MBR + 真 FAT32 U 盘；模块只有常量/函数，main 有 guard）
  tests/explorer64_test.py  : move_px（PS/2 累加器模型的精确位移）
  tests/dragdrop64_test.py  : Mon（telnet 有界重连）/ wait_re
  tests/qemuhelp.py         : login_desktop / read_log
  tests/fs_tree_test.py     : free_port / kill
  tests/proc64_test.py      : find_qemu / q
"""
import argparse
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
sys.path.insert(0, os.path.join(ROOT, "tools"))

import qemuhelp as qh              # noqa: E402  登录手势 / read_log
import proc64_test as p64          # noqa: E402  find_qemu / q
import explorer64_test as ex       # noqa: E402  move_px（累加器模型精确位移）
import dragdrop64_test as dd       # noqa: E402  Mon（telnet 有界重连）/ wait_re
import monitor_ev as mev           # noqa: E402  screendump（被 gd.shot 用）
import fs_tree_test as fst         # noqa: E402  free_port / kill
import explorer_prep_ev as ep      # noqa: E402  主模板：Vm / type_cmd / open_terminal / desk_items / host_read_vol ...
import ghost_drag_ev as gd         # noqa: E402  shot / read_ppm / sample / dist
import ehci64_test as ehci         # noqa: E402  make_stick（宿主侧造 U 盘镜像）

SECTOR = 512
PART_MAIN_LBA = ep.PART_MAIN_LBA               # 系统卷主分区起点（tools/make_shellvol.py 的 PART_MAIN_LBA）
SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
CROSSPROBE = os.path.join(ROOT, "build64", "crossprobe")
PROBE_GUEST_PATH = "/bin/crossprobe"           # 卷内落点经 vol_alias -> /usr/bin/crossprobe（mode 0755）

# ---- 夹具坐标（与探针缺省 A[11] 一致：elfrun bg 不带 argv，探针一律走缺省；见文件头 ★a）----
BLANK_X, BLANK_Y = 640, 300
GHOST_X, GHOST_Y = 320, 200
GHOST_W, GHOST_H = 360, 64
DROP_X, DROP_Y = 600, 420                      # 探针缺省 drop 落点（判据按内核日志实际打的 x/y 核对）
DOCK_Y = 760
GHOST_RGB = (0xE0, 0x40, 0x20)                 # 0xFFE04020（不透明）
G2_RGB = (0x20, 0xC0, 0xE0)                    # 0xFF20C0E0（不透明）
PIX_TOL = 14                                   # 每通道 ±14
FAR_PT = (100, 650)                            # 远离幽灵 1 的对照点（空白桌面）
FAR_MIN_DIST = 60                              # 对照点与幽灵色三通道 |差| 之和 > 60 才算“不是该色”
CURSOR_HOME = (512, 384)                       # kernel/input.cpp:663-664 mouse_init() 的初始光标位置

DESKTOP_DROP = "/home/vimtu/Desktop/cp_drop.txt"
DROP_TEXT = b"cross-drop\n"
FORBIDDEN = ("PANIC", "TRIPLE FAULT", "[SYSCALL] enosys nr=54")

HOTKEY_LINE = r"\[UI\] hotkey ctrl\+shift\+w minimize"

# ---- 串口打点正则（全部照 kernel/探针的实际 printf 格式）----
RX_CP_VER = re.compile(r"\[CP\] ver=1 pid=(\d+) argc=(\d+)")
RX_LOOKUP = re.compile(
    r"CP lookup tag=(\w+) x=(-?\d+) y=(-?\d+) rc=(-?\d+) kind=(-?\d+) idx=(-?\d+) "
    r"rx=(-?\d+) ry=(-?\d+) rw=(-?\d+) rh=(-?\d+)")
RX_LKERR = re.compile(r"CP lkerr badptr=(-?\d+) far=(-?\d+) neg=(-?\d+) op9=(-?\d+)")
RX_DROP_MK = re.compile(r"CP drop mk rc=(-?\d+) bytes=(-?\d+)")
RX_DROP_CALL = re.compile(r"CP drop call rc=(-?\d+) before=(-?\d+) after=(-?\d+)")
RX_DROP_ERR = re.compile(r"CP drop err e1=(-?\d+) e2=(-?\d+) e3=(-?\d+) e4=(-?\d+) e5=(-?\d+) e6=(-?\d+)")
RX_GHOST1 = re.compile(
    r"CP ghost surf=(\d+) deco=(-?\d+) move=(-?\d+) x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) ready=1")
RX_GHOST1_DOWN = re.compile(r"CP ghost down=1\b")
RX_DECOR = re.compile(r"\[WL64\] decor id=(\d+) pid=(-?\d+) flags=(\d+) mode=(\w+)\b")
RX_WM_SPAWN = re.compile(r"CP wm spawn pid=(-?\d+)")
RX_WM_COMPOSER = re.compile(r"\[WM\] composer seat=\d+ gpu=\d+ region=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
RX_WM_SURF_CP = re.compile(r"CP wm surf=(\d+) w=(\d+) h=(\d+) ready=1")
RX_GHOST2 = re.compile(r"CP ghost2 surf=(\d+) w=(\d+) h=(\d+) ready=1")
RX_WM_SURF = re.compile(
    r"\[WM\] surf id=(\d+) pid=(-?\d+) rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+) pix=(-?\d+) flags=0x([0-9A-Fa-f]+)")
RX_ROUTE_SURF = re.compile(
    r"\[WM\] route surf=(\d+) pid=(-?\d+) type=(\d+) x=(-?\d+) y=(-?\d+) sx=(-?\d+) sy=(-?\d+)")
RX_ROUTE_NONE = re.compile(r"\[WM\] route none type=(\d+) x=(-?\d+) y=(-?\d+)")
RX_EV = re.compile(
    r"CP ev type=(\d+) code=0x([0-9A-Fa-f]+) x=(-?\d+) y=(-?\d+) buttons=0x([0-9A-Fa-f]+) "
    r"surf=(\d+) inside=(\d+) sx=(-?\d+) sy=(-?\d+)")
RX_VOLPUSH = re.compile(r"\[WL64\] volpush type=9 code=(\d+) letter=(\d+) n=(\d+)")
RX_USB_DET = re.compile(r"\[USBST\] storage detached on EHCI -> rescan drive letters \(usb drives=\d+\)")


# ================================================================ 夹具：探针注入 / U 盘 / QEMU 参数
def inject_probe(disk_path):
    """把 build64/crossprobe 注入**临时盘副本**的主分区卷内 /bin/crossprobe（mode 0755）。

    与 tests/explorer_prep_ev.py 的 inject_probe 同一条路（tools/tcc_pack_win.py 的 VolumeEdit，
    只改主分区那一段字节，PART_MAIN_LBA=32584，SECTOR=512）：卷内落点 /bin/crossprobe 经
    tools/vol_alias 映射到 /usr/bin/crossprobe（内核 kPathAlias 认）。
    """
    try:
        TP = ep.load_mod("tccpack_cross", "tcc_pack_win.py")
        base = PART_MAIN_LBA * SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[cp34] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(CROSSPROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[cp34] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[cp34] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/crossprobe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[cp34] 注入失败：%s" % e)
        return False


def make_stick_image(path):
    """宿主侧造 U 盘镜像：优先复用 tests/ehci64_test.py 的 make_stick（MBR + 真 FAT32，36 MB）；
    失败就兜底写 4 MiB 全零（只要 EHCI 能枚举到 usb-storage，device_del 就有 detach 可打）。"""
    try:
        info = ehci.make_stick(path)
        n = os.path.getsize(path) if os.path.isfile(path) else -1
        if n > 0:
            return {"ok": True,
                    "detail": "tests/ehci64_test.make_stick：%d B（MBR + FAT32；clusters=%s spc=%s）"
                              % (n, info.get("clusters", "?"), info.get("spc", "?"))}
    except Exception as e:                                          # noqa: BLE001
        print("[cp34] ehci64_test.make_stick 失败（改用 4 MiB 全零兜底）：%r" % (e,))
    try:
        with open(path, "wb") as f:
            f.write(b"\x00" * (4 * 1024 * 1024))
        return {"ok": True, "detail": "兜底：4 MiB 全零 U 盘镜像（无 FAT32，只保证 usb-storage 在场）"}
    except Exception as e:                                          # noqa: BLE001
        return {"ok": False, "detail": "造盘失败：%r" % (e,)}


def cross_qemu_args(qemu, disk, stick, serial, port, name):
    """QEMU 参数（照 tests/ehci64_test.py:292-318 的 vm_args，只把系统盘换成临时副本、去掉 mode）。"""
    return [qemu, "-name", name,
            "-drive", "format=raw,file=%s,index=0,media=disk" % p64.q(disk),
            "-device", "usb-ehci,id=ehci",
            "-blockdev", "node-name=stick,driver=file,filename=%s" % p64.q(stick),
            "-device", "usb-storage,id=stickdev,drive=stick,bus=ehci.0",
            "-boot", "order=c", "-m", "512", "-vga", "std", "-display", "none",
            "-serial", "file:%s" % p64.q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % port,
            "-no-reboot"]


class Vm(ep.Vm):
    """QEMU（临时盘副本 + EHCI U 盘）+ 串口日志轮询。

    端口重试 / 读日志 / wait_log / close 全部继承 tests/explorer_prep_ev.py 的 Vm
    （qemu 参数 / 端口 / 杀进程仍走 tests/fs_tree_test.py）；只把 -drive / -device 换成
    本批的两块盘 + EHCI U 盘组合。
    """

    def __init__(self, qemu, disk, stick, serial, name, tries=3):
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
            proc = subprocess.Popen(cross_qemu_args(qemu, disk, stick, serial, port, name),
                                    stdout=out, stderr=subprocess.STDOUT)
            out.close()
            time.sleep(1.5)
            if proc.poll() is None and self._monitor_ok(port):
                self.proc, self.port = proc, port
                return
            last = "pid=%s rc=%s port=%d" % (proc.pid, proc.poll(), port)
            try:
                fst.kill(proc)
            except Exception:                                      # noqa: BLE001
                pass
        raise RuntimeError("QEMU %d 次都没起来（%s；stdout 见 %s）" % (tries, last, self.out))


def boot_vm(qemu, disk, stick, serial, name, timeout):
    """起 QEMU + 登录手势 + 等桌面。返回 (vm, mon, 登录手势, ready)。"""
    vm = Vm(qemu, disk, stick, serial, name)
    try:
        mon = dd.Mon(vm.port)
        login_ok = qh.login_desktop(mon, vm.log, vm.proc, timeout=min(timeout, 240))
        ready = vm.wait_log("[GUI64] ready", timeout)
    except Exception:
        vm.close()
        raise
    return vm, mon, login_ok, ready


# ================================================================ 小工具：日志等待 / 鼠标 / 像素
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


def wait_any_re(vm, rxs, timeout, since=0, poll=0.12):
    """等一组正则（名字 -> 正则串）全部命中或超时；返回 {name: match|None}。"""
    pats = {k: re.compile(v) for k, v in rxs.items()}
    res = {k: None for k in rxs}
    dl = time.time() + timeout
    while True:
        seg = vm.log()[since:]
        for k, crx in pats.items():
            if res[k] is None:
                m = crx.search(seg)
                if m is not None:
                    res[k] = m
        if all(v is not None for v in res.values()):
            return res
        if vm.proc.poll() is not None or time.time() > dl:
            return res
        time.sleep(poll)


def move_cursor(mon, cur, dst):
    """从 cur 精确移到 dst（ex.move_px：PS/2 累加器模型，每轴最多 48 步 × 24px + 刹车 + 残差）。
    返回新的“已知光标位置”（目标点；实际落点误差 ±1~4 px，大偏差由调用方的闭环纠正兜）。"""
    dx, dy = int(dst[0]) - int(cur[0]), int(dst[1]) - int(cur[1])
    if dx != 0:
        ex.move_px(mon, 0, 1 if dx > 0 else -1, abs(dx))
    if dy != 0:
        ex.move_px(mon, 1, 1 if dy > 0 else -1, abs(dy))
    return (int(dst[0]), int(dst[1]))


def left_click(mon):
    """单击（左键按下 ~0.12s 再松开；同 ex.single_click_at 口径，短等待）。"""
    mon.raw(["mouse_button 1", "mouse_button 0"], wait_between=0.12, wait_end=0.40)
    time.sleep(0.25)


def probe_evs(seg, typ=None):
    """解析探针的 `CP ev ...` 行；返回 dict 列表（可按类型过滤）。"""
    out = []
    for m in RX_EV.finditer(seg):
        e = {"type": int(m.group(1)), "code": int(m.group(2), 16),
             "x": int(m.group(3)), "y": int(m.group(4)), "buttons": int(m.group(5), 16),
             "surf": int(m.group(6)), "inside": int(m.group(7)),
             "sx": int(m.group(8)), "sy": int(m.group(9)), "raw": m.group(0)}
        if typ is None or e["type"] == typ:
            out.append(e)
    return out


def first_route_near(seg, cx, cy, tol=9):
    """点击段里第一条落在 (cx,cy) ±tol 的 `[WM] route surf=<id> ...`（coordinator 口径的正则）。"""
    for m in RX_ROUTE_SURF.finditer(seg):
        if abs(int(m.group(4)) - cx) <= tol and abs(int(m.group(5)) - cy) <= tol:
            return m
    return None


def last_any_route(seg):
    """段里最后一条 route（surf 或 none）的屏幕坐标 —— 给 ghost2 点击做闭环纠正用。"""
    last = None
    for m in RX_ROUTE_SURF.finditer(seg):
        last = (int(m.group(4)), int(m.group(5)))
    for m in RX_ROUTE_NONE.finditer(seg):
        last = (int(m.group(2)), int(m.group(3)))
    return last


def pick_outside(rect):
    """抓取拖拽的“窗外出点”：优先 (120,640)（任务书口径），若与窗口矩形重叠就顺延。"""
    x, y, w, h = rect
    for (cx, cy) in ((120, 640), (100, 650), (80, 600), (160, 700), (60, 680)):
        if not (x - 24 <= cx < x + w + 24 and y - 24 <= cy < y + h + 24):
            return (cx, cy)
    return (120, 640)


def px_at(w, h, px, pt):
    """取一个像素 (r,g,b)；越界返回 None。"""
    if px is None or pt[0] < 0 or pt[1] < 0 or pt[0] >= w or pt[1] >= h:
        return None
    try:
        return gd.sample(px, w, pt[0], pt[1])
    except Exception:                                               # noqa: BLE001
        return None


def rgb_close(a, b, tol=PIX_TOL):
    return a is not None and all(abs(int(a[i]) - int(b[i])) <= tol for i in range(3))


def ghost_shots(mon, tmp, tag, pts, want, far_pt=None, max_shots=3, stop_line=None, vm=None, since=0):
    """连拍 P6 PPM（gd.shot）+ 采样：pts 全部 ≈ want（±PIX_TOL）；far_pt 给了就要求它不 ≈ want。
    返回 (ok, detail)。第 1 张满足就停；`stop_line` 给了且日志里已出现就当窗关了，不再重拍。"""
    notes = []
    ok = False
    for k in range(max_shots):
        path = gd.shot(mon, os.path.join(tmp, "%s_%d.ppm" % (tag, k)), tries=1)
        if path is None:
            notes.append("shot%d=screendump失败" % k)
        else:
            try:
                w, h, px = gd.read_ppm(path)
                vals = [px_at(w, h, px, p) for p in pts]
                far = px_at(w, h, px, far_pt) if far_pt is not None else None
                good = all(rgb_close(v, want) for v in vals)
                if far_pt is not None:
                    good = good and (far is not None and gd.dist(far, want) > FAR_MIN_DIST)
                s = "%s %dx%d" % (os.path.basename(path), w, h)
                for p, v in zip(pts, vals):
                    s += " @%s=%s" % (p, v)
                if far_pt is not None:
                    s += " far%s=%s" % (far_pt, far)
                notes.append(s)
                if good:
                    ok = True
                    break
            except Exception as e:                                  # noqa: BLE001
                notes.append("shot%d 读 PPM 失败：%r" % (k, e))
        if stop_line is not None and vm is not None and stop_line in vm.log()[since:]:
            notes.append("（日志已出现 %s，停止重拍）" % stop_line)
            break
    return ok, "；".join(notes)


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(
        description="第三十四批「explorer 跨窗口接口批」验收（ABI 54 op=4/op=5 · wl 事件 9 · NOHIT · wm 抓取者）")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 通道在（kernel/cross64.h 的 EXPLORER_CROSS64_CHANNEL 1）；"
                         "off = 单变量反向对照（EXPLORER_CROSS64_CHANNEL 0：只撤本批面）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    exp_on = (args.expect == "on")
    print("=== explorer_cross_ev：第三十四批「explorer 跨窗口接口批」验收（--expect %s）===" % args.expect)
    print("[cp34] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % ep.host_load_pct())

    # ★ 缺探针 = 跑不了：清清楚说一行 + FAIL，绝不抛 traceback
    if not os.path.isfile(CROSSPROBE):
        print("[cp34] 缺少探针产物：%s（由 `bash build64.sh` 产出 user/apps/crossprobe.c -> build64/crossprobe；"
              "不随出厂镜像交付，本脚本只把它注入临时盘副本的 %s）" % (CROSSPROBE, PROBE_GUEST_PATH))
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[cp34] 探针：%s（%d B）；系统盘：%s" % (CROSSPROBE, os.path.getsize(CROSSPROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_cross_")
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
            check("%s：不得出现 %s" % (tag, bad), bad not in log,
                  "count=%d" % log.count(bad))

    vm = None
    try:
        # ==================== 阶段 0：夹具（盘副本 + 注入 + U 盘）====================
        print("=== 阶段 0：夹具（disk0 = sysdisk 副本 + 注入 crossprobe；stick = MBR+FAT32 U 盘）===")
        disk0 = os.path.join(tmp, "disk0.img")
        shutil.copyfile(SYSDISK, disk0)             # ★ 副本：绝不写脏共享产物
        print("[cp34] disk0（系统盘副本）：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk0, os.path.getsize(disk0), SYSDISK))
        inj_ok = inject_probe(disk0)
        check("夹具：build64/crossprobe 注入临时盘副本的 %s（mode 0755；落点 /usr/bin/crossprobe）"
              % PROBE_GUEST_PATH, inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        stick = os.path.join(tmp, "stick.img")
        si = make_stick_image(stick)
        check("夹具：stick = U 盘镜像（%s）" % si["detail"], si["ok"])
        if not si["ok"]:
            raise RuntimeError("U 盘镜像造盘失败")
        serial = os.path.join(tmp, "serial.log")

        # ==================== 阶段 1：boot -> 登录 -> 桌面 ====================
        print("=== 阶段 1：boot（disk0 + EHCI stick）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = boot_vm(qemu, disk0, stick, serial, "Vimtu64-cross", args.timeout)
        check("boot：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, serial))
        if not ready:
            raise RuntimeError("boot 没进桌面（serial=%s）" % serial)
        log0 = vm.log()
        rx_c = r"\[DRV64\] letter=C: disk=0 part=2 fs=VimtuFS2"
        check("boot：C: = 系统卷（[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2）",
              re.search(rx_c, log0) is not None, ep.pick_line(log0, rx_c))
        m_stick = re.search(r"\[DRV64\] letter=\w: disk=24 part=\d+ fs=FAT32[^\r\n]*", log0)
        print("[cp34] boot 时 U 盘盘符：%s" % (m_stick.group(0) if m_stick else "（没找到 disk=24 的 FAT32 条目）"))

        vm.wait_log("[DESK64] init", 20)
        items = {}
        t_end = time.time() + 12
        while time.time() < t_end:
            items = ep.desk_items(vm)
            kinds = set(v[1] for v in items.values())
            if 0 in kinds and 1 in kinds:
                break
            time.sleep(0.3)
        rec = icon = None
        rec_nm = icon_nm = ""
        for nm, v in items.items():
            if v[1] == 1 and rec is None:
                rec, rec_nm = v, nm
            elif v[1] == 0 and icon is None:
                icon, icon_nm = v, nm
        check("boot：[DESK64] item 解析：回收站(kind=1) 与 我的电脑(kind=0)",
              rec is not None and icon is not None and rec_nm == "回收站" and icon_nm == "我的电脑",
              "items=%s" % {nm: (v[0], v[1], v[2], v[3]) for nm, v in items.items()})
        if rec is None or icon is None:
            raise RuntimeError("桌面项解析失败（找不到 回收站/我的电脑）")
        rcx, rcy = rec[2] + 24, rec[3] + 24          # 图标中心（与 desktopops64_hit64 同一格）
        icx, icy = icon[2] + 24, icon[3] + 24
        check("boot：桌面项在默认位 我的电脑(%d,%d) / 回收站(%d,%d) = 探针缺省中心 (%d,%d)/(%d,%d)"
              % (icon[2], icon[3], rec[2], rec[3], icx, icy, rcx, rcy),
              (icon[2], icon[3]) == (24, 24) and (rec[2], rec[3]) == (24, 108),
              "icon=%s rec=%s" % ((icon[2], icon[3]), (rec[2], rec[3])))

        # ==================== 阶段 2：打开终端 ====================
        print("=== 阶段 2：打开终端（开始菜单 1 = 终端）===")
        term_ok = ep.open_terminal(vm, mon)
        check("boot：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_ok)
        if not term_ok:
            raise RuntimeError("终端没打开")

        # ==================== 阶段 3：起探针（elfrun bg）+ 立刻 Ctrl+Shift+W ====================
        print("=== 阶段 3：终端敲 `elfrun bg /bin/crossprobe`（不阻塞 GUI、不带 argv）后立刻按一次 ctrl-shift-w ===")
        since = len(vm.log())
        cmd = "elfrun bg /bin/crossprobe"
        print("[cp34] 命令：%s（探针走缺省坐标 blank=(%d,%d) ghost=(%d,%d) drop=(%d,%d) dock_y=%d；"
              "桌面项实测中心 rcx/rcy=%d,%d icx/icy=%d,%d）"
              % (cmd, BLANK_X, BLANK_Y, GHOST_X, GHOST_Y, DROP_X, DROP_Y, DOCK_Y, rcx, rcy, icx, icy))
        ep.type_cmd(mon, cmd)
        m_ver = wait_re(vm, RX_CP_VER, 20, since, poll=0.08)
        mon.key("ctrl-shift-w", wait=0.9)            # 立刻：探针还在 2600 ms 睡眠里（GUI 线程空闲 -> 热键生效）
        m_hot = wait_re(vm, HOTKEY_LINE, 3, since, poll=0.08)
        m_ld = wait_re(vm, r"\[ELF64\] load path=/bin/crossprobe [^\r\n]*via=execve", 5, since, poll=0.08)
        check("%s：探针经 `elfrun bg` 装载（[ELF64] load path=/bin/crossprobe … via=execve）" % args.expect,
              m_ld is not None, m_ld.group(0) if m_ld else "（缺 [ELF64] load 行）")
        check("%s：探针启动（[CP] ver=1 pid=<n> argc=<n>）" % args.expect, m_ver is not None,
              m_ver.group(0) if m_ver else "（缺氧 [CP] ver=1 行；seg=%d B）" % (len(vm.log()) - since))
        check("%s：按 ctrl-shift-w 最小化终端（[UI] hotkey ctrl+shift+w minimize）" % args.expect,
              m_hot is not None, m_hot.group(0) if m_hot else "（缺热键打点）")
        if m_ver is None:
            raise RuntimeError("探针没起来（[CP] ver=1 没出现）")
        probe_pid = int(m_ver.group(1))
        print("[cp34] 探针 pid=%d argc=%s（elfrun bg 不带 argv -> argc=1，坐标全走探针缺省）"
              % (probe_pid, m_ver.group(2)))

        # ==================== 阶段 4：幽灵 1（内核合成路：360x64 裸面 NOHIT，4.2 s 像素窗）====================
        print("=== 阶段 4：幽灵 1 —— 等 `CP ghost ... ready=1` 后立刻截图（探针 4.2 s 窗）===")
        m_g1 = wait_re(vm, RX_GHOST1, 45, since, poll=0.10)
        check("%s：幽灵 1 建面（CP ghost surf=<gid> deco=0 move=0 x=%d y=%d w=%d h=%d ready=1）"
              % (args.expect, GHOST_X, GHOST_Y, GHOST_W, GHOST_H),
              m_g1 is not None
              and int(m_g1.group(2)) == 0 and int(m_g1.group(3)) == 0
              and int(m_g1.group(4)) == GHOST_X and int(m_g1.group(5)) == GHOST_Y
              and int(m_g1.group(6)) == GHOST_W and int(m_g1.group(7)) == GHOST_H,
              m_g1.group(0) if m_g1 else "（缺 CP ghost 行）")
        if m_g1 is None:
            raise RuntimeError("幽灵 1 没建起来（CP ghost ... ready=1 缺失）")
        gid = int(m_g1.group(1))
        gx, gy, gw, gh = (int(m_g1.group(4)), int(m_g1.group(5)),
                          int(m_g1.group(6)), int(m_g1.group(7)))
        pts1 = [(gx + 10, gy + 10), (gx + gw - 60, gy + gh - 24)]     # (330,210) 与 (620,240)
        g1_ok, g1_det = ghost_shots(mon, tmp, "ghost1", pts1, GHOST_RGB, far_pt=FAR_PT,
                                    max_shots=3, stop_line="CP ghost down=1", vm=vm, since=since)
        check("%s：幽灵 1 像素（%s ≈ %s ±%d；far%s 不是该色）"
              % (args.expect, pts1, GHOST_RGB, PIX_TOL, FAR_PT), g1_ok, g1_det)
        m_g1down = wait_re(vm, RX_GHOST1_DOWN, 50, since)
        check("%s：幽灵 1 销毁（CP ghost down=1）" % args.expect, m_g1down is not None,
              m_g1down.group(0) if m_g1down else "（缺行）")
        if exp_on:
            seg_dec = vm.log()[since:]
            hits = [m for m in RX_DECOR.finditer(seg_dec) if int(m.group(1)) == gid]
            ok_dec = (bool(hits) and int(hits[0].group(2)) == probe_pid
                      and hits[0].group(3) == "2" and hits[0].group(4) == "bare")
            check("on：幽灵 1 装饰位（[WL64] decor id=%d pid=%d flags=2 mode=bare）" % (gid, probe_pid),
                  ok_dec, hits[0].group(0) if hits else "（没找到 id=%d 的 [WL64] decor 行）" % gid)
            check("on：幽灵 1 不登记 Dock（没有 [DOCK64] ext-add surf=%d）" % gid,
                  re.search(r"\[DOCK64\] ext-add surf=%d\b" % gid, seg_dec) is None,
                  ep.pick_line(seg_dec, r"\[DOCK64\] ext-add[^\r\n]*"))

        # ==================== 阶段 5：wm 阶段（窗口 A + ghost2 NOHIT 裸面）====================
        print("=== 阶段 5：wm 阶段（/lib/wm.elf 合成器 -> 窗口 A 320x200 + NOHIT ghost2 120x64）===")
        w = wait_any_re(vm, {
            "spawn": RX_WM_SPAWN.pattern,
            "composer": RX_WM_COMPOSER.pattern,
            "wmsurf": RX_WM_SURF_CP.pattern,
            "ghost2": RX_GHOST2.pattern,
        }, 45, since)
        check("%s：探针 fork+exec /lib/wm.elf（CP wm spawn pid=<n> >0）" % args.expect,
              w["spawn"] is not None and int(w["spawn"].group(1)) > 0,
              w["spawn"].group(0) if w["spawn"] else "（缺 CP wm spawn 行）")
        check("%s：合成器注册（[WM] composer seat=<n> gpu=<n> region=<x>,<y>,<w>,<h>，探针启动之后）"
              % args.expect, w["composer"] is not None,
              w["composer"].group(0) if w["composer"] else "（缺 [WM] composer 行）")
        check("%s：探针窗口 A 建面（CP wm surf=<A> w=320 h=200 ready=1）" % args.expect,
              w["wmsurf"] is not None and w["wmsurf"].group(2) == "320" and w["wmsurf"].group(3) == "200",
              w["wmsurf"].group(0) if w["wmsurf"] else "（缺 CP wm surf 行）")
        check("%s：ghost2 建面（CP ghost2 surf=<g2> w=120 h=64 ready=1）" % args.expect,
              w["ghost2"] is not None and w["ghost2"].group(2) == "120" and w["ghost2"].group(3) == "64",
              w["ghost2"].group(0) if w["ghost2"] else "（缺 CP ghost2 行）")
        if w["wmsurf"] is None or w["ghost2"] is None:
            raise RuntimeError("wm 阶段的面没建起来（CP wm surf / CP ghost2 缺失）")
        a_id = int(w["wmsurf"].group(1))
        g2_id = int(w["ghost2"].group(1))
        w2 = wait_any_re(vm, {
            "surfA": r"\[WM\] surf id=%d pid=\d+ rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+)" % a_id,
            "surfG2": r"\[WM\] surf id=%d pid=\d+ rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+)" % g2_id,
        }, 30, since)
        a_rect = None
        if w2["surfA"] is not None:
            a_rect = tuple(int(w2["surfA"].group(i)) for i in (1, 2, 3, 4))
        g2_rect = None
        if w2["surfG2"] is not None:
            g2_rect = tuple(int(w2["surfG2"].group(i)) for i in (1, 2, 3, 4))
        check("%s：[WM] surf id=%d … rect=<x>,<y>,320,200（wm 给 A 摆位并取回矩形）" % (args.expect, a_id),
              a_rect is not None and a_rect[2] == 320 and a_rect[3] == 200,
              w2["surfA"].group(0) if w2["surfA"] else "（缺 id=%d 的 [WM] surf 行）" % a_id)
        check("%s：[WM] surf id=%d … rect=<g2x>,<g2y>,120,64（wm 给 ghost2 摆位并取回矩形）" % (args.expect, g2_id),
              g2_rect is not None and g2_rect[2] == 120 and g2_rect[3] == 64,
              w2["surfG2"].group(0) if w2["surfG2"] else "（缺 id=%d 的 [WM] surf 行）" % g2_id)
        if a_rect is None or g2_rect is None:
            raise RuntimeError("拿不到 A / ghost2 的 [WM] surf 矩形")

        # ---- ghost2 中心像素（wm 合成器贴所有有缓冲的裸面；采样必须在动鼠标之前，免得 wm 的指针箭头压住）----
        g2cx, g2cy = g2_rect[0] + g2_rect[2] // 2, g2_rect[1] + g2_rect[3] // 2
        time.sleep(0.9)
        g2_ok, g2_det = ghost_shots(mon, tmp, "ghost2", [(g2cx, g2cy)], G2_RGB,
                                    far_pt=None, max_shots=2)
        check("%s：ghost2 中心像素 (%d,%d) ≈ %s ±%d（wm 合成器把 NOHIT 裸面也贴上屏）"
              % (args.expect, g2cx, g2cy, G2_RGB, PIX_TOL), g2_ok, g2_det)

        # ---- 卷事件：提前到 ghost2 点击之前发 device_del（与抓取互不依赖，给 rescan/volpush 留大余量）----
        print("=== 阶段 6：USB 热插拔（monitor device_del stickdev）-> 卷事件广播 ===")
        mark_usb = len(vm.log())
        mon.send("device_del stickdev", wait=1.5)

        # ---- ghost2 中心点击（在抓取之前：[WM] route surf= 只有 16 行预算）----
        print("=== 阶段 7：点 ghost2 中心（on: NOHIT 跳过 -> 命中下层 A；off: 命中 ghost2）===")
        mark_click = len(vm.log())
        cur = CURSOR_HOME
        cur = move_cursor(mon, cur, (g2cx, g2cy))
        left_click(mon)
        time.sleep(0.35)
        seg_click = vm.log()[mark_click:]
        m_route = first_route_near(seg_click, g2cx, g2cy, 9)
        if m_route is None:
            # 闭环纠正一次：用段里最后一条 route 的实际坐标改道（预算耗尽/落点偏大时才走这里）
            last = last_any_route(seg_click)
            if last is not None and abs(last[0] - g2cx) <= 200 and abs(last[1] - g2cy) <= 200:
                cur = move_cursor(mon, last, (g2cx, g2cy))
                left_click(mon)
                time.sleep(0.35)
                seg_click = vm.log()[mark_click:]
                m_route = first_route_near(seg_click, g2cx, g2cy, 9)
        if exp_on:
            check("on：点 ghost2 中心的第一条 [WM] route surf = A（id=%d；NOHIT 被 wm_hit 跳过，命中下层 A）" % a_id,
                  m_route is not None and int(m_route.group(1)) == a_id,
                  m_route.group(0) if m_route else
                  "（中心 (%d,%d) 没有 route surf 行；本段 route 行=%d）"
                  % (g2cx, g2cy, len(RX_ROUTE_SURF.findall(seg_click))))
            seg_all = vm.log()[since:]
            check("on：全文没有 [WM] route surf=%d（NOHIT 面不当命中目标）" % g2_id,
                  re.search(r"\[WM\] route surf=%d\b" % g2_id, seg_all) is None,
                  ep.pick_line(seg_all, r"\[WM\] route surf=%d\b[^\r\n]*" % g2_id))
        else:
            check("off：点 ghost2 中心的第一条 [WM] route surf = ghost2（id=%d；旧命中命中 NOHIT 面）" % g2_id,
                  m_route is not None and int(m_route.group(1)) == g2_id,
                  m_route.group(0) if m_route else
                  "（中心 (%d,%d) 没有 route surf 行；本段 route 行=%d）"
                  % (g2cx, g2cy, len(RX_ROUTE_SURF.findall(seg_click))))

        # ==================== 阶段 8：抓取者（窗口内容区按下 -> 出窗 MOVE/UP 仍投给探针）====================
        print("=== 阶段 8：抓取 —— 窗口内容区按下 -> 按住移到窗外 -> 松开 ===")
        rx, ry, rw, rh = a_rect
        inside = (rx + rw // 2, ry + rh // 2)
        outside = pick_outside(a_rect)
        print("[cp34] 窗口 A rect=(%d,%d,%d,%d)；inside=%s；outside=%s" % (a_rect + (inside, outside)))
        mark_grab = len(vm.log())
        cur = move_cursor(mon, cur, inside)
        time.sleep(0.15)
        mon.send("mouse_button 1", wait=0.5)
        cur = move_cursor(mon, cur, outside)
        if exp_on:
            # 闭环：用探针收到的“窗外 MOVE”（CP ev type=3 且 inside=0）的实际坐标核对落点，必要时修正。
            # ★ 排掉 x 轴段的陈旧行（那时 y 还停在 inside[1]）：只信 y 已经开始走的那几行（探针事件可能滞后半拍）。
            for _ in range(4):
                time.sleep(0.30)
                evs_out = [e for e in probe_evs(vm.log()[mark_grab:], 3) if e["inside"] == 0]
                if abs(outside[1] - inside[1]) > 12:
                    evs_out = [e for e in evs_out if abs(e["y"] - inside[1]) > 6]
                if not evs_out:
                    continue
                ax, ay = evs_out[-1]["x"], evs_out[-1]["y"]
                if abs(ax - outside[0]) <= 9 and abs(ay - outside[1]) <= 9:
                    break
                cur = move_cursor(mon, (ax, ay), outside)
        mon.send("mouse_button 0", wait=0.5)
        time.sleep(1.0)
        seg_grab = vm.log()[mark_grab:]
        log_now = vm.log()
        if exp_on:
            m_gs = re.search(r"\[WM\] grab start surf=(\d+)", seg_grab)
            m_ge = re.search(r"\[WM\] grab end surf=(\d+)", seg_grab)
            check("on：窗口内容区按下 -> [WM] grab start surf=%d" % a_id,
                  m_gs is not None and int(m_gs.group(1)) == a_id,
                  m_gs.group(0) if m_gs else "（缺 [WM] grab start 行）")
            check("on：左键松开 -> [WM] grab end surf=%d" % a_id,
                  m_ge is not None and int(m_ge.group(1)) == a_id,
                  m_ge.group(0) if m_ge else "（缺 [WM] grab end 行）")
            ev3 = [e for e in probe_evs(seg_grab, 3)
                   if abs(e["x"] - outside[0]) <= 9 and abs(e["y"] - outside[1]) <= 9]
            ev5 = [e for e in probe_evs(seg_grab, 5)
                   if abs(e["x"] - outside[0]) <= 9 and abs(e["y"] - outside[1]) <= 9]
            check("on：探针收到出窗 MOVE（CP ev type=3 x≈%d y≈%d，|差|<=9）" % outside,
                  len(ev3) >= 1, "命中 %d 条；%s" % (len(ev3), ev3[-1]["raw"] if ev3 else "（无）"))
            check("on：探针收到出窗 UP（CP ev type=5 x≈%d y≈%d，|差|<=9）= 抓取生效" % outside,
                  len(ev5) >= 1, "命中 %d 条；%s" % (len(ev5), ev5[-1]["raw"] if ev5 else "（无）"))
            n_drag = len(re.findall(r"\[WM\] drag begin", log_now[since:]))
            check("on：没有 [WM] drag begin 行（NOHIT 面被 wm_hit 跳过 -> 点击不会落到它的拖拽条上）",
                  n_drag == 0, "count=%d；%s" % (
                      n_drag, ep.pick_line(log_now[since:], r"\[WM\] drag begin[^\r\n]*")))
        else:
            n_gs = len(re.findall(r"\[WM\] grab start", log_now))
            n_ge = len(re.findall(r"\[WM\] grab end", log_now))
            check("off：没有 [WM] grab start / [WM] grab end 行（抓取被 EXPLORER_CROSS64_CHANNEL 0 撤掉）",
                  n_gs == 0 and n_ge == 0, "grab start=%d grab end=%d" % (n_gs, n_ge))
            m_dg = re.search(r"\[WM\] drag begin id=(\d+) grab=(-?\d+),(-?\d+) from=(-?\d+),(-?\d+)",
                             log_now[since:])
            check("off：旧命中把 NOHIT 裸面当目标 -> [WM] drag begin id=%d（ghost2 被 wm 拖走）" % g2_id,
                  m_dg is not None and int(m_dg.group(1)) == g2_id,
                  m_dg.group(0) if m_dg else ep.pick_line(log_now[since:], r"\[WM\] drag begin[^\r\n]*"))
            ev5 = [e for e in probe_evs(log_now[since:], 5)
                   if abs(e["x"] - outside[0]) <= 9 and abs(e["y"] - outside[1]) <= 9]
            check("off：outside %s 的 UP 来自“ghost2 被拖走”旧路（CP ev type=5 surf=%d inside=1），不是抓取路由"
                  % (outside, g2_id),
                  len(ev5) >= 1 and ev5[-1]["surf"] == g2_id and ev5[-1]["inside"] == 1,
                  "命中 %d 条；%s" % (len(ev5), ev5[-1]["raw"] if ev5 else "（无）"))

        # ==================== 阶段 9：卷事件判据（detach / volpush / 探针 type=9）====================
        print("=== 阶段 9：卷事件判据（[USBST] detached -> [WL64] volpush -> 探针 CP ev type=9）===")
        m_det = wait_re(vm, RX_USB_DET, 40, mark_usb)
        check("%s：USB 拔出后重扫盘符（[USBST] storage detached on EHCI -> rescan drive letters (usb drives=N)）"
              % args.expect, m_det is not None,
              m_det.group(0) if m_det else ep.pick_line(vm.log()[mark_usb:], r"\[USBST\][^\r\n]*"))
        if exp_on:
            m_vp = wait_re(vm, RX_VOLPUSH, 20, mark_usb)
            ok_vp = (m_vp is not None and m_vp.group(1) == "1" and m_vp.group(2) == "0"
                     and int(m_vp.group(3)) >= 1)
            check("on：盘符表变了 -> 广播 [WL64] volpush type=9 code=1 letter=0 n>=1", ok_vp,
                  m_vp.group(0) if m_vp else ep.pick_line(vm.log()[mark_usb:], r"\[WL64\] volpush[^\r\n]*"))
            m_ce9 = wait_re(vm, r"CP ev type=9 code=0x1 x=0 y=0 ", 20, mark_usb)
            check("on：探针收到 wl 事件类型 9（CP ev type=9 code=0x1 x=0 y=0）", m_ce9 is not None,
                  m_ce9.group(0) if m_ce9 else "（缺 CP ev type=9 行）")
        else:
            lg = vm.log()
            check("off：没有 [WL64] volpush 行（广播被开关撤掉）", "[WL64] volpush" not in lg,
                  "count=%d" % lg.count("[WL64] volpush"))
            check("off：探针没有收到 CP ev type=9", "CP ev type=9" not in lg,
                  "count=%d" % lg.count("CP ev type=9"))

        # ---- 探针自己的台面判据（lookup / lkerr / drop）----
        print("=== 阶段 10：探针 ABI 判据（lookup / lkerr / drop）===")
        seg = vm.log()[since:]
        lk = {}
        for m in RX_LOOKUP.finditer(seg):
            lk[m.group(1)] = tuple(m.groups())
        n_lk = len([m for m in RX_LOOKUP.finditer(seg)])
        if exp_on:
            eb = lk.get("blank")
            check("on：lookup blank(%d,%d) -> rc=0 kind=0 idx=-1 rx=0 ry=0 rw=0 rh=0" % (BLANK_X, BLANK_Y),
                  eb is not None and eb[0] == "blank" and eb[1] == str(BLANK_X) and eb[2] == str(BLANK_Y)
                  and eb[3] == "0" and eb[4] == "0" and eb[5] == "-1"
                  and (eb[6], eb[7], eb[8], eb[9]) == ("0", "0", "0", "0"),
                  "CP lookup tag=%s ..." % ("blank",) if eb is None else
                  "CP lookup tag=%s x=%s y=%s rc=%s kind=%s idx=%s rx=%s ry=%s rw=%s rh=%s" % eb)
            er = lk.get("recycle")
            want_r = (str(rcx), str(rcy), "0", "3", str(rec[0]),
                      str(rec[2] - 4), str(rec[3] - 4), "56", "70")
            check("on：lookup recycle(%d,%d) -> rc=0 kind=3 idx=%d rx=%d ry=%d rw=56 rh=70"
                  % ((rcx, rcy, rec[0], rec[2] - 4, rec[3] - 4)),
                  er is not None and er[1:] == want_r,
                  "CP lookup tag=%s x=%s y=%s rc=%s kind=%s idx=%s rx=%s ry=%s rw=%s rh=%s" % er
                  if er is not None else "（缺 recycle 的 CP lookup 行）")
            ei = lk.get("icon")
            want_i = (str(icx), str(icy), "0", "2", str(icon[0]),
                      str(icon[2] - 4), str(icon[3] - 4), "56", "70")
            check("on：lookup icon(%d,%d) -> rc=0 kind=2 idx=%d rx=%d ry=%d rw=56 rh=70"
                  % ((icx, icy, icon[0], icon[2] - 4, icon[3] - 4)),
                  ei is not None and ei[1:] == want_i,
                  "CP lookup tag=%s x=%s y=%s rc=%s kind=%s idx=%s rx=%s ry=%s rw=%s rh=%s" % ei
                  if ei is not None else "（缺 icon 的 CP lookup 行）")
            ed_ = lk.get("dock")
            check("on：lookup dock(640,%d) -> rc=0 kind=4 idx=-1 rx=0 rw=1280（ry>0 rh>0）" % DOCK_Y,
                  ed_ is not None and ed_[1] == "640" and ed_[2] == str(DOCK_Y)
                  and ed_[3] == "0" and ed_[4] == "4" and ed_[5] == "-1"
                  and ed_[6] == "0" and int(ed_[8]) == 1280 and int(ed_[7]) > 0 and int(ed_[9]) > 0,
                  "CP lookup tag=%s x=%s y=%s rc=%s kind=%s idx=%s rx=%s ry=%s rw=%s rh=%s" % ed_
                  if ed_ is not None else "（缺 dock 的 CP lookup 行）")
            # 内核侧交叉核对：4 条 [RV64] lookup，坐标/kind/idx 与探针看到的对得上
            kls = re.findall(r"\[RV64\] lookup x=(\d+) y=(\d+) kind=(\d+) idx=(-?\d+)\b", seg)
            want_k = [("640", "300", "0", "-1"),
                      (str(rcx), str(rcy), "3", str(rec[0])),
                      (str(icx), str(icy), "2", str(icon[0])),
                      ("640", str(DOCK_Y), "4", "-1")]
            miss = [w for w in want_k if w not in kls]
            check("on：内核 [RV64] lookup 至少 4 条且含 blank/recycle/icon/dock 四条（kind=0/3/2/4）",
                  len(kls) >= 4 and not miss,
                  "count=%d；缺=%s；实际=%s" % (len(kls), miss, kls))
            m_err = re.search(r"CP lkerr badptr=(-?\d+) far=(-?\d+) neg=(-?\d+) op9=(-?\d+)", seg)
            check("on：lkerr badptr=-14 far=-22 neg=-22 op9=-22", m_err is not None
                  and m_err.groups() == ("-14", "-22", "-22", "-22"),
                  m_err.group(0) if m_err else "（缺 CP lkerr 行）")
            m_mk = RX_DROP_MK.search(seg)
            check("on：CP drop mk rc=<fd>=0..> bytes=11（/tmp/cp_drop.txt 写 11 B）",
                  m_mk is not None and int(m_mk.group(1)) >= 0 and m_mk.group(2) == "11",
                  m_mk.group(0) if m_mk else "（缺 CP drop mk 行）")
            m_dc = RX_DROP_CALL.search(seg)
            check("on：CP drop call rc=0 before=3 after=4（桌面项 +1）",
                  m_dc is not None and m_dc.groups() == ("0", "3", "4"),
                  m_dc.group(0) if m_dc else "（缺 CP drop call 行）")
            m_kd = re.search(r"\[RV64\] drop_file letter=C x=(\d+) y=(\d+) rc=0 path=/tmp/cp_drop\.txt\b", seg)
            check("on：内核 [RV64] drop_file letter=C ... rc=0 path=/tmp/cp_drop.txt",
                  m_kd is not None,
                  m_kd.group(0) if m_kd else ep.pick_line(seg, r"\[RV64\] drop_file[^\r\n]*"))
            m_fa = re.search(r"\[DESK64\] file add idx=(\d+) kind=9 dir=0 vol=(\d+) "
                             r"path=/home/vimtu/Desktop/cp_drop\.txt x=(\d+) y=(\d+) total=(\d+) "
                             r"why=explorer-cross moved=1\b", seg)
            check("on：[DESK64] file add kind=9 dir=0 path=/home/vimtu/Desktop/cp_drop.txt total=4 "
                  "why=explorer-cross moved=1", m_fa is not None and m_fa.group(5) == "4",
                  m_fa.group(0) if m_fa else ep.pick_line(seg, r"\[DESK64\] file add[^\r\n]*"))
            m_de = RX_DROP_ERR.search(seg)
            check("on：CP drop err e1=-2 e2=-22 e3=-14 e4=-22 e5=-22 e6=-2",
                  m_de is not None and m_de.groups() == ("-2", "-22", "-14", "-22", "-22", "-2"),
                  m_de.group(0) if m_de else "（缺 CP drop err 行）")
        else:
            four = ["blank", "recycle", "icon", "dock"]
            ok4 = all(lk.get(t) is not None and lk[t][3] == "-38" and lk[t][4] == "-1" for t in four)
            check("off：lookup 4 条全部 rc=-38 kind=-1（op=4 被开关撤掉 -> -ENOSYS）", ok4 and n_lk >= 4,
                  "n=%d；%s" % (n_lk, "；".join(
                      "tag=%s rc=%s kind=%s" % (t, lk[t][3], lk[t][4]) if t in lk else "tag=%s 缺" % t
                      for t in four)))
            m_err = re.search(r"CP lkerr badptr=(-?\d+) far=(-?\d+) neg=(-?\d+) op9=(-?\d+)", seg)
            check("off：lkerr badptr=-38 far=-38 neg=-38 op9=-22（op=9 仍走兜底 -EINVAL）",
                  m_err is not None and m_err.groups() == ("-38", "-38", "-38", "-22"),
                  m_err.group(0) if m_err else "（缺 CP lkerr 行）")
            n_d4 = len(re.findall(r"\[SYSCALL\] deny nr=54 arg=0000000000000004\b", seg))
            check("off：[SYSCALL] deny nr=54 arg=0000000000000004 出现（>=1，arg = op=4）", n_d4 >= 1,
                  "count=%d" % n_d4)
            check("off：没有 [RV64] lookup 行（op=4 被撤 -> 内核不打点）", "[RV64] lookup" not in seg,
                  "count=%d" % seg.count("[RV64] lookup"))
            m_mk = RX_DROP_MK.search(seg)
            check("off：CP drop mk rc=<fd>=0..> bytes=11（/tmp/cp_drop.txt 照写）",
                  m_mk is not None and int(m_mk.group(1)) >= 0 and m_mk.group(2) == "11",
                  m_mk.group(0) if m_mk else "（缺 CP drop mk 行）")
            m_dc = RX_DROP_CALL.search(seg)
            check("off：CP drop call rc=-38 before=3 after=3（桌面项没变）",
                  m_dc is not None and m_dc.groups() == ("-38", "3", "3"),
                  m_dc.group(0) if m_dc else "（缺 CP drop call 行）")
            m_de = RX_DROP_ERR.search(seg)
            check("off：CP drop err e1..e6 全 -38",
                  m_de is not None and all(g == "-38" for g in m_de.groups()),
                  m_de.group(0) if m_de else "（缺 CP drop err 行）")
            n_d5 = len(re.findall(r"\[SYSCALL\] deny nr=54 arg=0000000000000005\b", seg))
            check("off：[SYSCALL] deny nr=54 arg=0000000000000005 出现（>=1，arg = op=5）", n_d5 >= 1,
                  "count=%d" % n_d5)
            check("off：没有 [RV64] drop_file 行", "[RV64] drop_file" not in seg,
                  "count=%d" % seg.count("[RV64] drop_file"))
            check("off：没有 [DESK64] file add 行（根本没搬文件）", "[DESK64] file add" not in seg,
                  "count=%d" % seg.count("[DESK64] file add"))

        # ==================== 阶段 11：收尾（CP done=0 / [ELF64] run cmd via=proc）====================
        print("=== 阶段 11：收尾（等 CP done=0 与 [ELF64] run cmd path=/bin/crossprobe）===")
        m_done = wait_re(vm, r"CP done=0\b", 180, since)
        check("%s：探针收尾 CP done=0" % args.expect, m_done is not None,
              m_done.group(0) if m_done else "（缺 CP done=0 行）")
        m_exit = wait_re(vm, r"\[PROC64\] exit pid=%d code=0[^\r\n]*" % probe_pid, 30, since)
        check("%s：探针真退场 [PROC64] exit pid=%d code=0（elfrun bg 装载即返回，退出看这条）"
              % (args.expect, probe_pid), m_exit is not None,
              m_exit.group(0) if m_exit else "（缺 pid=%d 的 [PROC64] exit 行）" % probe_pid)
        m_term = wait_re(vm, r"\[ELF64\] run cmd path=/bin/crossprobe rc=0 via=proc pid=\d+ code=0[^\r\n]*",
                         40, since)
        check("%s：elfrun bg 装载见证 [ELF64] run cmd path=/bin/crossprobe rc=0 via=proc pid=<n> code=0"
              % args.expect, m_term is not None,
              m_term.group(0) if m_term else "（缺 [ELF64] run cmd 行）")

        # ==================== 阶段 12：杀 VM + 禁止项 + 宿主机独立解析 ====================
        log = vm.log()
        vm.close()
        vm = None
        forbid(args.expect, log)
        print("=== 阶段 12：宿主机独立解析临时 disk0（不经内核、不启 QEMU）===")
        blob = ep.host_read_vol(disk0, DESKTOP_DROP)
        if blob is None:
            blob = ep.host_read_vol_utf8(disk0, DESKTOP_DROP)
        if exp_on:
            check("宿主：%s 存在且字节 == %r（真落盘在系统卷桌面上）" % (DESKTOP_DROP, DROP_TEXT),
                  blob == DROP_TEXT, "got=%r（%s B）" % (blob, "None" if blob is None else len(blob)))
        else:
            check("宿主：桌面没有 %s（host_read_vol 反读 None 或空）" % DESKTOP_DROP,
                  not blob, "got=%r" % (blob,))

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
        try:                    # 诊断摘录（有界：最多几行）
            lg = vm.log() if vm is not None else ""
            for rx in (r"\[CP\][^\r\n]*", r"CP [^\r\n]*", r"\[WM\] (?:composer|surf|route|grab)[^\r\n]*",
                       r"\[RV64\][^\r\n]*", r"\[WL64\] (?:decor|volpush)[^\r\n]*",
                       r"\[SYSCALL\] (?:deny|enosys)[^\r\n]*", r"\[USBST\] storage[^\r\n]*"):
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
            print("[cp34] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    npass = sum(1 for _, ok in checks if ok)
    total = len(checks)
    passed = bool(state["ok"]) and total > 0 and npass == total
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if passed else "FAIL", total, npass, total - npass))
    for nm, ok in checks:
        if not ok:
            print("  FAIL: %s" % nm)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
