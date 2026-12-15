#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/recycle_ev.py - 第三十一批验收：回收站窗口搬到 ring-3（/bin/recycle.elf）的端到端（串口 + 像素）取证

被验对象（**唯一开关** = kernel/app64.cpp:536 的 APP_ID_RECYCLE 注册表行）：
  出厂（--expect ring3）:
      { "回收站", "Recycle Bin", "/bin/recycle.elf", "recycle", ..., APP_ID_RECYCLE, ... }
      -> kernel/gui64.cpp 的 app_recycle_open64() 看到 exec 以 '/' 开头 ->
         app_launch_exec64("/bin/recycle.elf", "recycle") -> appload -> proc64 -> 真 ring-3 进程；
         **全部 `[RECYCLE64]` 行由应用自己打**（user/apps/recycle.c）。
  单变量反向对照（--expect builtin）:
      只把那一行改回 "builtin:recycle"（其余一行不动）-> app_recycle_open64() 走
      desktopops64_recycle_open64() = 原内核窗口（kernel/desktopops64.cpp）。
  本脚本对**两种模式**跑同一套流程，只把「该看到哪一份打点」按模式分派；判据不重叠、不放宽。

===================== 验什么（一个流程覆盖全部功能点）=====================
  列表      [RECYCLE64] files why=open n=<真实条数> virt=<虚拟条数> vol=<..> / count / geom / btn / row
            （/Recycle 下的 .meta 目录**不列**：boot#1 有 4 条真实夹具 -> 恰好 n=4 / row idx=0..3；
              idx=4 必须不存在 = 多列或漏列都会被这一条抓住）
  .meta     /Recycle/.meta/<name>.txt 的 orig= 行决定还原目标；缺失 -> orig="?" / restore why=nometa
  还原      真实条目三条路：成功（搬回原路径 + 删 .meta + 桌面重新扫描出图标）/
            nometa（没有元数据）/ exists（目标已存在 -> 绝不覆盖）
  永久删除  真实目录树（rdir = a.txt + sub/b.txt -> files=2 dirs=2 rc=0）**必须两步确认**：
            ask -> confirm dialog -> 取消（一个字节都不删、cancel 打点）/ 再 ask -> 确认才删
  有界递归  boot#2: deep/x1/y1/z1/w1/v1/f.txt（深度 5 > 上限 4）-> rc=-1 why=budget，整棵树原样保留；
            同窗口另一条 other.txt 照常删得掉（files=1 dirs=0 rc=0）—— 「超界如实失败」不是「都不能删」
  清空      虚拟项（终端 kind=2）+ 真实条目一步清空（同样先二次确认）-> files why=empty n=0 virt=0 + 空状态
  虚拟行    把桌面 我的电脑(kind=0) 拖进回收站 -> 窗口里多出一行虚拟项（ring3 走 ABI 54 list）；
            再拖 终端(kind=2) 进去；还原虚拟行 -> 回桌面、窗口计数回到 n=0 virt=1
  像素      P1：row-0 矩形内暗像素 >= 40（真实行 rnote.txt 真的画上屏）+ 窗口几何矩形 >= 300
            P2：重开窗口后**虚拟行**（我的电脑）在 row-0 矩形内暗像素 >= 40
            P3：清空后同一 row-0 矩形：空状态提示「回收站是空的。」暗像素 > 0，而**行文字带**
                （上半 12px，rv.row_band）< 40 —— 行真的没了、只是空提示还在
  关窗      点标题栏 X（(x+w-16, y+12) 在两种窗口的标题按钮带里）：两种模式都 [DOCK64] run-del win=；
            ring3 另有 [WL64] ctl … action=close … destroyed=1 + [RECYCLE64] exit reason=close +
            [PROC64] exit pid=<n> code=0；builtin 这几条**不得**出现
  落盘      宿主机独立解析临时盘副本（不经内核、不启 QEMU）：
              /home/vimtu/Desktop/rnote.txt 字节 == b"hello-recycle\n"（还原真的搬回去了）
              被删/被搬走的每一条在盘上真的没了（vol_read 返回 None）
              超界的深层叶子 f.txt 字节仍在（预算真的没删东西）
              /store.a|b 最新有效槽的 cfg.ui.desktop.icons == "1,0|"
                （轨迹：0,1,2| -> 拖 0 -> 1,2|0 -> 还原 0 -> 1,2,0| -> 拖 2 -> 1,0|2 -> 清空 -> 1,0|）
  ★ 两次开机都不得出现：PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=54|55；
     ring3 还不得出现 [APPREG64] appload FAILED。

===================== 为什么夹具目录必须是 0777 =====================
  内核的 /Recycle 与 /Recycle/.meta 在 trash64_init64 里 chmod 成 0777（kernel/trash64.cpp:134）——
  因为回收站要由 **uid=1000 的会话进程**搬进搬出（unlink/rmdir 的权限检查看**父目录** w+x，见
  vfs64_unlink64 的 P4 权限检查）。
  夹具是宿主侧 VolumeEdit 直接往卷里写，而 put() 自动建的父目录是 0755
  （tools/tcc_pack_win.py:250 的 mkdirs 默认 mode=0o755）—— 于是 /Recycle/rdir、/Recycle/.meta 就会变成
  root:0755，ring-3（uid 1000）的 unlink/rmdir 会被内核拒掉（rc=-1 why=io），所有「删得掉」的判据假红。
  所以本脚本对**每一个**夹具目录显式传 mode=0o777（mkdirs 对每一级都写这个 mode）。

===================== 两种模式的打点差异表（其余逐字相同）=====================
  打点 / 证据                      ring3（/bin/recycle.elf）                builtin（内核窗口）
  -------------------------------  ---------------------------------------  ------------------------------------
  打开                             [APPREG64] appload exec=/bin/recycle.elf 没有（不是进程）
                                   [RECYCLE64] ver=1 pid=<p> w=460 h=300
                                   [WL64] surface create id=<s> w=460 h=300 pid=<p> pos=(x,y)
                                   [DOCK64] ext-add surf=<s> win=… title=回收站
                                   [RECYCLE64] geom_q rc=0 x=<x> y=<y>（== pos）
  files … vol=<n>                  vol=67（当前盘符字母 'C'）                vol=0（vfs 槽号）
  真实行的 kind=（select/ask）     文件 = 9、目录 = 3                       恒为 3（kernel rec_row_kind 的
                                                                            `type ? FOLDER : FILE` 只看 0/非 0）
  还原成功 rnote.txt                kind=9 … why=- real=1 … desktop=4        kind=3 … why= real=1 … desktop=3
                                   [DESKDIR] scan why=fs … added=1          （先打 g_n 再 desk_sync）
                                   没有 [TRASH64] 行                        [TRASH64] restore … rc=0 why=-
                                                                            [DESKDIR] scan why=restore … added=1
  还原 nometa.txt                  to=- … why=nometa                        to=? … why=nometa
                                                                             + [TRASH64] restore … why=nometa
  还原 ex.txt (exists)             to=/Recycle/rdir … why=exists            + [TRASH64] restore … why=exists
  删除成功 rdir / other.txt        why=- + files why=purge n=<..>           why=（空）+ [TRASH64] purge name=… type=…
                                                                            + files why=purge n=<..>
  深度超界 deep                    delete done … rc=-1 why=budget           + [TRASH64] purge name=deep … rc=1 why=budget
  虚拟项还原                       另加 [RV64] restore kind=0 rc=0          整份日志没有 [RV64]；
                                   + files why=restore n=2 virt=0           本段没有额外的 [RECYCLE64] files 行
  虚拟项清空（empty-all）           [RV64] delete kind=2 rc=0               整份日志没有 [RV64]；
                                   + delete done kind=2 name=终端           没有 [RECYCLE64] delete done kind=2；
                                   + [TRASH64] empty n=2 files=2 dirs=0     真实条目由内核 trash64_empty64 清
                                     rc=0 why=-
  关窗                             另加 [WL64] ctl … action=close …          没有 [WL64] ctl / 没有
                                     destroyed=1 + [RECYCLE64] exit            [RECYCLE64] exit reason=close
                                     reason=close frames=<n> + [PROC64] exit

===================== 夹具（宿主侧注入**临时盘副本**，绝不改 build64/sysdisk.img）=====================
  boot#1（deep=False）  /Recycle: rnote.txt(orig=/home/vimtu/Desktop/rnote.txt)
                                  rdir/(a.txt + sub/b.txt)  (orig=/home/vimtu/rdir)
                                  nometa.txt（没有 .meta -> orig="?"）
                                  ex.txt (orig=/Recycle/rdir —— 目标已存在)
                        行序 = inode 序 = idx0 rnote.txt / idx1 rdir / idx2 nometa.txt / idx3 ex.txt
  boot#2（deep=True）   /Recycle: deep/x1/y1/z1/w1/v1/f.txt (orig=/home/vimtu/deep)
                                  other.txt (orig=/home/vimtu/Desktop/other.txt)
                        行序 = idx0 deep / idx1 other.txt

===================== 纪律 =====================
  * 期望串照 kernel/desktopops64.cpp、user/apps/recycle.c、kernel/trash64.cpp 与 smoke run 原样抄。
  * 日志一律 wait_log / wait_re 轮询（不用固定 sleep 去猜）；「本段没有 X」= 期望的正向行等到之后
    再切片 `vm.log()[since:]` 断言。
  * 仓库 build64/sysdisk.img **只读**：每次开机用一份新的临时盘副本（先 copy，再注入夹具）。
  * 结束（含异常）一定把 QEMU 杀掉；杀之前先抓串口日志（否则「无 PANIC」会假绿）。
  * 判据可诊断：每条 check 把命中的原始日志行 / 像素数字打出来。

复用（不另造一套）：
  tests/recycle_virt_ev.py : boot_vm / desk_items / desk_icon_hit / desk_drag_to / minimize_all / goto_abs /
                             pixel_dark / row_band / host_read_vol / read_store_latest / host_load_pct
  tests/explorer64_test.py : single_click_at / double_click（鼠标累加器模型）
  tests/dragdrop64_test.py : Mon（telnet 有界重连）/ wait_re
  tests/monitor_ev.py      : dark_pixels（max(r,g,b) < 200 逐点口径）
  tests/qemuhelp.py        : login_desktop / read_log
  tests/proc64_test.py     : find_qemu / q
  tools/tcc_pack_win.py    : VolumeEdit（夹具注入，与 recycle_virt_ev.inject_probe 同一条路）
  tools/vpm_pack_win.py    : vol_read（宿主机**独立**解析卷内文件）

用法：py -3 tests/recycle_ev.py [--expect ring3|builtin] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
"""
import argparse
import importlib.util
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemuhelp as qh              # noqa: E402  登录手势 / read_log
import proc64_test as p64          # noqa: E402  find_qemu
import explorer64_test as ex       # noqa: E402  single_click_at / double_click
import dragdrop64_test as dd       # noqa: E402  Mon / wait_re
import monitor_ev as mev           # noqa: E402  dark_pixels
import recycle_virt_ev as rv       # noqa: E402  复用：boot_vm / desk_* / pixel_dark / 宿主回读

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
FORBIDDEN = ("PANIC", "TRIPLE FAULT")
STORE_KEY = rv.STORE_KEY                        # cfg.ui.desktop.icons

# ---- 回收站窗口几何常量（kernel/desktopops64.cpp:1785-1841 与 user/apps/recycle.c:60-71 同一把尺子）----
ROW_H = 26                                      # 行高
ROW_DX = 9                                      # row.x = geom.x + 1(client) + 8
ROW_DY = 59                                     # row.y = geom.y + 25(client) + 34 + i*26
ROW_BH = 24                                     # row.h = ROW_H - 2

# ---- 正则（两模式共用的那几行）----
RE_GEOM = r"\[RECYCLE64\] geom x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) client=\d+x\d+ row_h=\d+"
RE_GEOM_Q = r"\[RECYCLE64\] geom_q rc=0 x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+)"
RE_CONFIRM = (r"\[RECYCLE64\] confirm dialog which=(\d+) confirm_btn=(\d+),(\d+)-(\d+)x(\d+) "
              r"cancel_btn=(\d+),(\d+)-(\d+)x(\d+) two_step=1 \(nothing deleted before confirm\)")
RE_ROW = r"\[RECYCLE64\] row idx=%d x=(\d+) y=(\d+) w=(\d+) h=(\d+)"
RE_BTN = r"\[RECYCLE64\] btn idx=%d name=%s x=\d+ y=\d+ w=\d+ h=\d+"
RE_WL_CTL_CLOSE = r"\[WL64\] ctl id=\d+ pid=\d+ action=close by=\w+ notify=\d destroyed=1"
RE_ENOSYS_5455 = r"\[SYSCALL\] enosys nr=5[45]\b"


# ================================================================ 夹具注入（宿主侧，只改临时盘副本）
def inject_fixture(disk_path, deep=False):
    """把回收站夹具写进**临时盘副本**的主分区卷（VIMTUFS2）。

    与 tests/recycle_virt_ev.py:179-218 的 inject_probe 同一条路：tools/tcc_pack_win.py 的 VolumeEdit，
    只改主分区那一段字节（PART_MAIN_LBA=32584，SECTOR=512）。
    ★ 目录必须显式 mode=0o777（原因见模块 docstring「为什么夹具目录必须是 0777」）。
    deep=False -> boot#1 的 4 条真实条目；deep=True -> boot#2 的 2 条（其中 deep 是深度 5 的树）。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "tccpack", os.path.join(ROOT, "tools", "tcc_pack_win.py"))
        TP = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(TP)

        base = MS.PART_MAIN_LBA * MS.SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[recycle] 夹具注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)

        # ★ 目录 0777：ring-3（uid 1000）要能在这两个目录里 unlink / rmdir
        ed.mkdirs("/Recycle", mode=0o777)
        ed.mkdirs("/Recycle/.meta", mode=0o777)
        if not deep:
            ed.put("/Recycle/rnote.txt", b"hello-recycle\n", mode=0o644)
            ed.put("/Recycle/.meta/rnote.txt.txt",
                   b"orig=/home/vimtu/Desktop/rnote.txt\ntype=file\n", mode=0o644)
            ed.mkdirs("/Recycle/rdir/sub", mode=0o777)
            ed.put("/Recycle/rdir/a.txt", b"aaa\n", mode=0o644)
            ed.put("/Recycle/rdir/sub/b.txt", b"bbb\n", mode=0o644)
            ed.put("/Recycle/.meta/rdir.txt", b"orig=/home/vimtu/rdir\ntype=dir\n", mode=0o644)
            ed.put("/Recycle/nometa.txt", b"nm\n", mode=0o644)          # 没有 .meta -> orig="?"
            ed.put("/Recycle/ex.txt", b"ex\n", mode=0o644)
            ed.put("/Recycle/.meta/ex.txt.txt", b"orig=/Recycle/rdir\ntype=file\n", mode=0o644)
        else:
            ed.mkdirs("/Recycle/deep/x1/y1/z1/w1/v1", mode=0o777)
            ed.put("/Recycle/deep/x1/y1/z1/w1/v1/f.txt", b"deep-leaf\n", mode=0o644)
            ed.put("/Recycle/.meta/deep.txt", b"orig=/home/vimtu/deep\ntype=dir\n", mode=0o644)
            ed.put("/Recycle/other.txt", b"other\n", mode=0o644)
            ed.put("/Recycle/.meta/other.txt.txt",
                   b"orig=/home/vimtu/Desktop/other.txt\ntype=file\n", mode=0o644)

        out = ed.finish()
        if len(out) != len(vol):
            print("[recycle] 夹具注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[recycle] 已注入回收站夹具（deep=%s）到临时盘副本（%s）" % (deep, disk_path))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[recycle] 夹具注入失败：%s" % e)
        return False


# ================================================================ 日志小工具（解析最新一条 + 点击）
def latest_re(log, pattern):
    """整份日志里 pattern 的**最后一处**匹配（没有则 None）。"""
    last = None
    for m in re.finditer(pattern, log):
        last = m
    return last


def latest_geom(log):
    """最新 [RECYCLE64] geom 行 -> (x, y, w, h)（窗口外框，屏幕绝对坐标）。"""
    m = latest_re(log, RE_GEOM)
    return tuple(int(m.group(i)) for i in (1, 2, 3, 4)) if m else None


def latest_row_rect(log, idx):
    """第 idx 行矩形（绝对屏幕坐标）。

    优先用最新的 `[RECYCLE64] row idx=<i> x= y= w= h=` 行（两种实现都按同一公式打绝对坐标，
    行槽不随窗口重开换位置）；日志里没有就按最新 geom 用同一公式算：(gx+9, gy+59+i*26, gw-18, 24)。
    """
    m = latest_re(log, RE_ROW % idx)
    if m is not None:
        return tuple(int(m.group(i)) for i in (1, 2, 3, 4))
    g = latest_geom(log)
    if g is None:
        return None
    gx, gy, gw, gh = g
    return (gx + ROW_DX, gy + ROW_DY + idx * ROW_H, gw - 18, ROW_BH)


def latest_btn_rect(log, idx):
    """最新 [RECYCLE64] btn idx=<i> 的矩形 (x, y, w, h)（绝对屏幕坐标；没有则 None）。"""
    m = latest_re(log, r"\[RECYCLE64\] btn idx=%d name=\w+ x=(\d+) y=(\d+) w=(\d+) h=(\d+)" % idx)
    if m is None:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)), int(m.group(4)))


def confirm_centers(m):
    """confirm dialog 的 Match -> (确认按钮中心, 取消按钮中心)；m 为 None 时返回 (None, None)。"""
    if m is None:
        return None, None
    cx = int(m.group(2)) + int(m.group(4)) // 2
    cy = int(m.group(3)) + int(m.group(5)) // 2
    kx = int(m.group(6)) + int(m.group(8)) // 2
    ky = int(m.group(7)) + int(m.group(9)) // 2
    return (cx, cy), (kx, ky)


def click_at(mon, x, y):
    """绝对定位 + 单击（照 deskfolder64_test.click_at；点完等 0.8 s 让界面落定）。"""
    rv.goto_abs(mon, x, y)
    ex.single_click_at(mon)
    time.sleep(0.8)


def click_rect(mon, rect):
    """点矩形中心；rect=None 直接返回 False（调用方的断言会红，不会抛异常）。"""
    if rect is None:
        return False
    x, y, w, h = rect
    click_at(mon, x + w // 2, y + h // 2)
    return True


def open_recycle(vm, mon, timeout=25):
    """双击桌面「回收站」图标打开回收站窗口。返回 (opened, since)；since = 动手之前的位置。"""
    since = len(vm.log())
    rec = rv.desk_items(vm).get("回收站")
    if rec is None or not rv.desk_icon_hit(vm, mon, rec):
        return False, since
    ex.double_click(mon)
    return vm.wait_log("[APP] recycle opened", timeout, since), since


def close_by_x(vm, mon, geom, tries=3):
    """点回收站窗口标题栏的关闭按钮 X（几何依据两种实现各自的标题按钮带：[y+2, y+24)）。

    ring-3 侧：kernel/wl64.cpp:1294-1305 的 wl64_btn_hit64 —— x ∈ [fx+fw-31, fx+fw-1)、y ∈ [fy+1, fy+24)；
    内核窗口：kernel/gui64.cpp:4099-4103 —— bx = x+w-91、b = (mx-bx)/30 == 2、my ∈ [y+2, y+24)。
    两者在 (x + w - 16, y + 12) 上都命中（y+12 就在带内）。
    成功判据 = 串口出现 `[DOCK64] run-del win=`。返回 (ok, since)：since = 成功那一下点击之前的位置。
    """
    since = len(vm.log())
    if geom is None:
        return False, since
    gx, gy, gw, gh = geom
    cx, cy = gx + gw - 16, gy + 12
    for _ in range(tries):
        since = len(vm.log())
        click_at(mon, cx, cy)
        if vm.wait_log("[DOCK64] run-del win=", 8, since):
            return True, since
        time.sleep(0.5)
    return False, since


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(
        description="回收站窗口搬到 ring-3（/bin/recycle.elf）的端到端串口 + 像素验收")
    ap.add_argument("--expect", choices=("ring3", "builtin"), default="ring3",
                    help="ring3 = 出厂镜像（kernel/app64.cpp 的 APP_ID_RECYCLE 行是 /bin/recycle.elf）；"
                         "builtin = 单变量反向对照（只把那一行改回 builtin:recycle）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="每次启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    RING3 = (args.expect == "ring3")
    WANT_VOL = 67 if RING3 else 0                 # ring3 = 盘符码 'C'；builtin = vfs 槽号 0
    FILE_KIND = 9 if RING3 else 3                 # 真实文件行的 kind=（kernel quirk：恒 3）

    print("=== recycle_ev：回收站窗口端到端验收（--expect %s）===" % args.expect)
    print("[recycle] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % rv.host_load_pct())

    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2
    print("[recycle] 系统盘：%s（%d B，只读产物，本脚本只写临时副本）" % (SYSDISK, os.path.getsize(SYSDISK)))

    tmp = tempfile.mkdtemp(prefix="vimtu64_recycle_ev_")
    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        ok = bool(cond)
        state["ok"] = state["ok"] and ok
        checks.append((name, ok))
        print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  " + str(detail)) if detail else ""))
        return ok

    def forbid(tag, log):
        """全局禁止项：PANIC / TRIPLE FAULT / 54、55 号不得落进 ENOSYS 兜底。"""
        for bad in FORBIDDEN:
            check("%s：不得出现 %s" % (tag, bad), bad not in log)
        m = re.search(RE_ENOSYS_5455, log)
        check("%s：不得出现 [SYSCALL] enosys nr=54/55（54/55 号不是 enosys 号）" % tag,
              m is None, m.group(0) if m else "（没有该行）")

    vm = None
    log1 = ""
    log2 = ""
    mark_auto = 0
    try:
        # ================================================================ boot #1（deep=False）
        disk1 = os.path.join(tmp, "disk1.img")
        shutil.copyfile(SYSDISK, disk1)             # ★ 副本：绝不写脏共享产物
        print("[recycle] boot#1 系统盘副本：%s（%d B，从 %s 复制）"
              % (disk1, os.path.getsize(disk1), SYSDISK))
        inj1 = inject_fixture(disk1, deep=False)
        check("boot1：夹具注入临时盘副本（/Recycle + .meta 目录 0777；4 条真实条目 + .meta 元数据）", inj1)
        if not inj1:
            raise RuntimeError("boot#1 夹具注入失败，后面所有判据都不成立")

        s1 = os.path.join(tmp, "serial1.log")
        print("=== 阶段 1：boot #1（临时盘副本）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = rv.boot_vm(qemu, disk1, s1, "Vimtu64-recycle-1", args.timeout)
        check("boot1：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, s1))
        if not ready:
            raise RuntimeError("boot1 没进桌面（serial=%s）" % s1)
        m_init1 = dd.wait_re(vm, r"\[DESK64\] init items=(\d+) set=(\S+) recycle=(\d+)", 20)
        check("boot1：默认桌面集合（[DESK64] init items=3 set=0,1,2| recycle=0）",
              m_init1 is not None and m_init1.group(1) == "3" and m_init1.group(2) == "0,1,2|"
              and m_init1.group(3) == "0",
              m_init1.group(0) if m_init1 else "（缺行）")
        m_tr1 = dd.wait_re(vm, r"\[TRASH64\] init vol=0 dir=/Recycle exists=1 created=0 items=4", 20)
        check("boot1：回收站开机初始化（[TRASH64] init vol=0 dir=/Recycle exists=1 created=0 items=4）",
              m_tr1 is not None, m_tr1.group(0) if m_tr1 else "（缺行）")
        vm.wait_log("[DESK64] item idx=2 ", 15)
        it1 = rv.desk_items(vm)
        kinds1 = sorted(v[1] for v in it1.values())
        check("boot1：桌面 kinds = {0,1,2}（我的电脑/回收站/终端）", kinds1 == [0, 1, 2],
              "items=%s" % {k: v[1] for k, v in it1.items()})

        # ================================================================ 阶段 2：打开回收站窗口
        print("=== 阶段 2：双击回收站图标 -> 回收站窗口（%s）==="
              % ("ring-3 /bin/recycle.elf" if RING3 else "内核窗口 builtin:recycle"))
        ok_open1, since_o1 = open_recycle(vm, mon)
        check("boot1：双击桌面回收站图标 -> 窗口打开（[APP] recycle opened）", ok_open1,
              "since=%d log=%d" % (since_o1, len(vm.log())))
        time.sleep(2.0)
        if RING3:
            m_app = dd.wait_re(vm, r"\[APPREG64\] appload exec=/bin/recycle\.elf pid=(\d+) kind=elf rc=0",
                               25, since_o1)
            pid1 = int(m_app.group(1)) if m_app else -1
            m_ver = dd.wait_re(vm, r"\[RECYCLE64\] ver=1 pid=(\d+) w=460 h=300", 15, since_o1)
            check("boot1[ring3]：应用进场（[APPREG64] appload exec=/bin/recycle.elf pid=<n> kind=elf rc=0）"
                  "且 [RECYCLE64] ver=1 pid=<同一 pid> w=460 h=300",
                  m_app is not None and m_ver is not None and pid1 > 0
                  and int(m_ver.group(1)) == pid1,
                  "appload=%s；ver=%s" % (m_app.group(0) if m_app else "（缺行）",
                                          m_ver.group(0) if m_ver else "（缺行）"))
            m_surf = dd.wait_re(
                vm, r"\[WL64\] surface create id=(\d+) w=(460) h=(300) shm=0 pid=%d px=\d+ fmt=0 "
                    r"slot=\d+ pos=(-?\d+),(-?\d+)" % pid1, 15, since_o1) if pid1 > 0 else None
            sid1 = int(m_surf.group(1)) if m_surf else -1
            pos1 = (int(m_surf.group(4)), int(m_surf.group(5))) if m_surf else None
            check("boot1[ring3]：合成器建 surface（[WL64] surface create id=<s> w=460 h=300 pid=<同一 pid> "
                  "pos=<x>,<y>）", m_surf is not None,
                  m_surf.group(0) if m_surf else "（缺行；pid=%d）" % pid1)
            m_dock = dd.wait_re(vm, r"\[DOCK64\] ext-add surf=%d win=\d+ title=回收站" % sid1,
                                15, since_o1) if sid1 > 0 else None
            check("boot1[ring3]：Dock 登记运行项（[DOCK64] ext-add surf=<id> win=… title=回收站）",
                  m_dock is not None, m_dock.group(0) if m_dock else "（缺行；sid=%d）" % sid1)
            m_gq = dd.wait_re(vm, RE_GEOM_Q, 15, since_o1)
            check("boot1[ring3]：窗口几何查询（[RECYCLE64] geom_q rc=0 x=<px> y=<py> w=460 h=300；"
                  "x,y == surface pos）",
                  m_gq is not None and pos1 is not None
                  and (int(m_gq.group(1)), int(m_gq.group(2))) == pos1,
                  "geom_q=%s；pos=%s" % (m_gq.group(0) if m_gq else "（缺行）", pos1))
            m_g1 = dd.wait_re(vm, RE_GEOM, 15, since_o1)
            check("boot1[ring3]：窗口几何打点（[RECYCLE64] geom x=<px> y=<py> w=460 h=300 "
                  "client=458x274 row_h=26；x,y == pos）",
                  m_g1 is not None and pos1 is not None and int(m_g1.group(3)) == 460
                  and int(m_g1.group(4)) == 300
                  and (int(m_g1.group(1)), int(m_g1.group(2))) == pos1,
                  "geom=%s；pos=%s" % (m_g1.group(0) if m_g1 else "（缺行）", pos1))
        else:
            log_o1 = vm.log()
            for pat, label in (
                    (r"\[APPREG64\] appload exec=/bin/recycle\.elf",
                     "[APPREG64] appload exec=/bin/recycle.elf（不是 ring-3 进程）"),
                    (r"\[WL64\] surface create", "[WL64] surface create（不是合成器 surface）"),
                    (r"\[RECYCLE64\] ver=1", "[RECYCLE64] ver=1（内核窗口不打 ring-3 进场行）"),
                    (r"\[RECYCLE64\] geom_q", "[RECYCLE64] geom_q（内核窗口不打几何查询行）"),
                    (r"\[DOCK64\] ext-add", "[DOCK64] ext-add（内核窗口走 run-add 不走 ext-add）")):
                m = re.search(pat, log_o1)
                check("boot1[builtin]：整份日志没有 %s" % label, m is None,
                      m.group(0) if m else "（没有该行）")

        m_f1 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=4 virt=0 vol=%d" % WANT_VOL, 20, since_o1)
        check("boot1：窗口列出 4 条真实条目、.meta 不被列出（[RECYCLE64] files why=open n=4 virt=0 vol=%d）"
              % WANT_VOL, m_f1 is not None, m_f1.group(0) if m_f1 else "（缺行）")
        m_c1 = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=3", 15, since_o1)
        check("boot1：回收站计数（[RECYCLE64] count n=0 desktop=3）", m_c1 is not None,
              m_c1.group(0) if m_c1 else "（缺行）")

        seg_o1 = vm.log()[since_o1:]
        btn_ok, btn_det = True, []
        for i, nm in ((0, "restore"), (1, "delete"), (2, "empty")):
            mb = latest_re(seg_o1, RE_BTN % (i, nm))
            btn_ok = btn_ok and (mb is not None)
            btn_det.append(mb.group(0) if mb else "（缺 btn idx=%d name=%s）" % (i, nm))
        check("boot1：三个按钮几何打点齐全（[RECYCLE64] btn idx=0/1/2 name=restore|delete|empty x= y= w= h=）",
              btn_ok, "；".join(btn_det))

        rows_ok = all(re.search(RE_ROW % i, seg_o1) is not None for i in range(4))
        m_row0 = re.search(RE_ROW % 0, seg_o1)
        m_row3 = re.search(RE_ROW % 3, seg_o1)
        m_row4 = re.search(r"\[RECYCLE64\] row idx=4 ", seg_o1)
        check("boot1：行几何打点 row idx=0..3 齐全、idx=4 不存在（窗口里正好 4 行）",
              rows_ok and m_row4 is None,
              "row0=%s；row3=%s；row4=%s" % (m_row0.group(0) if m_row0 else "（缺 row idx=0）",
                                              m_row3.group(0) if m_row3 else "（缺 row idx=3）",
                                              m_row4.group(0) if m_row4 else "（没有 idx=4）"))

        g1 = latest_geom(vm.log())
        r1_0 = latest_row_rect(vm.log(), 0)
        p1a, p1a_path, p1a_vals = rv.pixel_dark(vm, mon, tmp, "p1row", r1_0)
        check("P1-a 像素：row-0 矩形内暗像素 >= 40（真实行 rnote.txt 真的画上屏）", p1a >= 40,
              "行矩形=%s；暗像素=%d（帧 %s：%s）"
              % (r1_0, p1a, os.path.basename(p1a_path) if p1a_path else "-", p1a_vals))
        p1b, p1b_path, p1b_vals = rv.pixel_dark(vm, mon, tmp, "p1win", g1)
        check("P1-b 像素：窗口几何矩形内暗像素 >= 300（窗口真的把内容画上屏）", p1b >= 300,
              "窗口矩形=%s；暗像素=%d（帧 %s：%s）"
              % (g1, p1b, os.path.basename(p1b_path) if p1b_path else "-", p1b_vals))

        # ================================================================ 阶段 3：还原 rnote.txt
        print("=== 阶段 3：还原 rnote.txt（行 0 -> 「恢复」）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 0))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=0 kind=(\d+) name=rnote\.txt real=1", 10, since)
        check("boot1：点第 0 行 -> 选中 rnote.txt（[RECYCLE64] select idx=0 kind=%d name=rnote.txt real=1）"
              % FILE_KIND,
              m_sel is not None and int(m_sel.group(1)) == FILE_KIND,
              m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 0))
        if RING3:
            m_rs = dd.wait_re(
                vm, r"\[RECYCLE64\] restore kind=9 name=rnote\.txt to=/home/vimtu/Desktop/rnote\.txt "
                    r"rc=0 why=- real=1 n=0 desktop=4", 15, since)
            check("boot1[ring3]：恢复真实条目（[RECYCLE64] restore kind=9 name=rnote.txt "
                  "to=/home/vimtu/Desktop/rnote.txt rc=0 why=- real=1 n=0 desktop=4）",
                  m_rs is not None, m_rs.group(0) if m_rs else "（缺行）")
        else:
            m_rs = dd.wait_re(
                vm, r"\[RECYCLE64\] restore kind=3 name=rnote\.txt to=/home/vimtu/Desktop/rnote\.txt "
                    r"rc=0 why= real=1 n=0 desktop=3", 15, since)
            check("boot1[builtin]：恢复真实条目（[RECYCLE64] restore kind=3 name=rnote.txt "
                  "to=/home/vimtu/Desktop/rnote.txt rc=0 why= real=1 n=0 desktop=3 —— 先打 g_n 再 desk_sync）",
                  m_rs is not None, m_rs.group(0) if m_rs else "（缺行）")
            m_trr = dd.wait_re(
                vm, r"\[TRASH64\] restore name=rnote\.txt to=/home/vimtu/Desktop/rnote\.txt "
                    r"rc=0 why=-", 10, since)
            check("boot1[builtin]：内核 trash64 搬回原路径（[TRASH64] restore name=rnote.txt "
                  "to=/home/vimtu/Desktop/rnote.txt rc=0 why=-）",
                  m_trr is not None, m_trr.group(0) if m_trr else "（缺行）")
        m_fl = dd.wait_re(vm, r"\[RECYCLE64\] files why=restore n=3 virt=0 vol=%d" % WANT_VOL, 10, since)
        check("boot1：恢复后重列（[RECYCLE64] files why=restore n=3 virt=0 vol=%d）" % WANT_VOL,
              m_fl is not None, m_fl.group(0) if m_fl else "（缺行）")
        if RING3:
            m_ds = dd.wait_re(vm, r"\[DESKDIR\] scan why=fs [^\n]*added=1[^\n]*names=rnote\.txt", 20, since)
            check("boot1[ring3]：桌面目录重新扫描（[DESKDIR] scan why=fs … added=1 … names=rnote.txt）",
                  m_ds is not None, m_ds.group(0)[:160] if m_ds else "（缺行）")
        else:
            m_ds = dd.wait_re(vm, r"\[DESKDIR\] scan why=restore [^\n]*added=1[^\n]*names=rnote\.txt",
                              20, since)
            check("boot1[builtin]：桌面目录重新扫描（[DESKDIR] scan why=restore … added=1 … names=rnote.txt）",
                  m_ds is not None, m_ds.group(0)[:160] if m_ds else "（缺行）")
        m_item = dd.wait_re(vm, r"\[DESK64\] item idx=3 kind=9 name=rnote\.txt\b", 20, since)
        check("boot1：还原后桌面出现 rnote.txt 图标（[DESK64] item idx=3 kind=9 name=rnote.txt）",
              m_item is not None, m_item.group(0) if m_item else "（缺行）")

        # ================================================================ 阶段 4：还原 nometa.txt（行 1）
        print("=== 阶段 4：还原 nometa.txt（行 1 -> 没有 .meta -> 如实失败）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 1))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=1 kind=(\d+) name=nometa\.txt real=1", 10, since)
        check("boot1：点第 1 行 -> 选中 nometa.txt（[RECYCLE64] select idx=1 kind=%d name=nometa.txt real=1）"
              % FILE_KIND,
              m_sel is not None and int(m_sel.group(1)) == FILE_KIND,
              m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 0))
        if RING3:
            m_rs = dd.wait_re(vm, r"\[RECYCLE64\] restore kind=9 name=nometa\.txt to=- rc=-1 why=nometa "
                                  r"real=1 n=0 desktop=4", 15, since)
            check("boot1[ring3]：没有 .meta 的条目还原失败（[RECYCLE64] restore kind=9 name=nometa.txt "
                  "to=- rc=-1 why=nometa real=1 n=0 desktop=4）", m_rs is not None,
                  m_rs.group(0) if m_rs else "（缺行）")
        else:
            m_rs = dd.wait_re(vm, r"\[RECYCLE64\] restore kind=3 name=nometa\.txt to=\? rc=-1 "
                                  r"why=nometa real=1 n=0 desktop=4", 15, since)
            check("boot1[builtin]：没有 .meta 的条目还原失败（[RECYCLE64] restore kind=3 name=nometa.txt "
                  "to=? rc=-1 why=nometa real=1 n=0 desktop=4）", m_rs is not None,
                  m_rs.group(0) if m_rs else "（缺行）")
            m_trr = dd.wait_re(vm, r"\[TRASH64\] restore name=nometa\.txt to=- rc=1 why=nometa", 10, since)
            check("boot1[builtin]：内核 trash64 如实拒绝（[TRASH64] restore name=nometa.txt to=- rc=1 "
                  "why=nometa）", m_trr is not None, m_trr.group(0) if m_trr else "（缺行）")
        seg = vm.log()[since:]
        m_add = re.search(r"\[DESKDIR\] scan [^\n]*added=1", seg)
        check("boot1：nometa 还原失败后桌面没有新条目（本段没有 [DESKDIR] scan … added=1）",
              m_add is None, m_add.group(0)[:120] if m_add else "（没有该行）")

        # ================================================================ 阶段 5：还原 ex.txt（行 2，exists）
        print("=== 阶段 5：还原 ex.txt（行 2 -> 目标 /Recycle/rdir 已存在 -> 绝不覆盖）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 2))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=2 kind=(\d+) name=ex\.txt real=1", 10, since)
        check("boot1：点第 2 行 -> 选中 ex.txt（[RECYCLE64] select idx=2 kind=%d name=ex.txt real=1）"
              % FILE_KIND,
              m_sel is not None and int(m_sel.group(1)) == FILE_KIND,
              m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 0))
        if RING3:
            m_rs = dd.wait_re(vm, r"\[RECYCLE64\] restore kind=9 name=ex\.txt to=/Recycle/rdir rc=-1 "
                                  r"why=exists real=1 n=0 desktop=4", 15, since)
            check("boot1[ring3]：目标已存在 -> 绝不覆盖（[RECYCLE64] restore kind=9 name=ex.txt "
                  "to=/Recycle/rdir rc=-1 why=exists real=1 n=0 desktop=4）", m_rs is not None,
                  m_rs.group(0) if m_rs else "（缺行）")
        else:
            m_rs = dd.wait_re(vm, r"\[RECYCLE64\] restore kind=3 name=ex\.txt to=/Recycle/rdir rc=-1 "
                                  r"why=exists real=1 n=0 desktop=4", 15, since)
            check("boot1[builtin]：目标已存在 -> 绝不覆盖（[RECYCLE64] restore kind=3 name=ex.txt "
                  "to=/Recycle/rdir rc=-1 why=exists real=1 n=0 desktop=4）", m_rs is not None,
                  m_rs.group(0) if m_rs else "（缺行）")
            m_trr = dd.wait_re(vm, r"\[TRASH64\] restore name=ex\.txt to=/Recycle/rdir rc=1 why=exists",
                               10, since)
            check("boot1[builtin]：内核 trash64 如实拒绝（[TRASH64] restore name=ex.txt "
                  "to=/Recycle/rdir rc=1 why=exists）", m_trr is not None,
                  m_trr.group(0) if m_trr else "（缺行）")
        seg = vm.log()[since:]
        m_add = re.search(r"\[DESKDIR\] scan [^\n]*added=1", seg)
        check("boot1：exists 还原失败后桌面没有新条目（本段没有 [DESKDIR] scan … added=1）",
              m_add is None, m_add.group(0)[:120] if m_add else "（没有该行）")
        m_ok = re.search(r"\[RECYCLE64\] restore kind=\d+ name=ex\.txt [^\n]*rc=0\b", seg)
        check("boot1：ex.txt 没有 rc=0 的还原行（目标已存在 -> 一个字节都不搬）", m_ok is None,
              m_ok.group(0) if m_ok else "（没有 rc=0 行）")

        # ================================================================ 阶段 6：两步确认删 rdir
        print("=== 阶段 6：永久删除 rdir（行 0 -> 「永久删除」-> 取消 / 再确认）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 0))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=0 kind=3 name=rdir real=1", 10, since)
        check("boot1：点第 0 行 -> 选中 rdir（[RECYCLE64] select idx=0 kind=3 name=rdir real=1）",
              m_sel is not None, m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 1))
        m_ask = dd.wait_re(vm, r"\[RECYCLE64\] delete ask kind=3 name=rdir confirm=1 real=1", 10, since)
        check("boot1：点「永久删除」-> 二次确认请求（[RECYCLE64] delete ask kind=3 name=rdir "
              "confirm=1 real=1）", m_ask is not None, m_ask.group(0) if m_ask else "（缺行）")
        m_cf1 = dd.wait_re(vm, RE_CONFIRM, 10, since)
        check("boot1：确认框几何打点（[RECYCLE64] confirm dialog which=1 confirm_btn=x,y-110x30 "
              "cancel_btn=x,y-110x30 two_step=1 (nothing deleted before confirm)）",
              m_cf1 is not None and m_cf1.group(1) == "1",
              m_cf1.group(0) if m_cf1 else "（缺行）")
        seg_ask = vm.log()[since:]
        check("boot1：确认前什么都没删（本段没有 [RECYCLE64] delete done / 没有 [TRASH64] purge name=rdir）",
              ("[RECYCLE64] delete done" not in seg_ask) and ("[TRASH64] purge name=rdir" not in seg_ask),
              "delete_done=%s trash_purge=%s"
              % ("[RECYCLE64] delete done" in seg_ask, "[TRASH64] purge name=rdir" in seg_ask))

        # ---- 取消：一个字节都不删 ----
        cf_xy, cc_xy = confirm_centers(m_cf1)
        since = len(vm.log())
        if cc_xy is not None:
            click_at(mon, cc_xy[0], cc_xy[1])
        m_can = dd.wait_re(vm, r"\[RECYCLE64\] delete ask cancel idx=0 n=0", 10, since)
        check("boot1：点「取消」-> 放弃删除（[RECYCLE64] delete ask cancel idx=0 n=0）",
              m_can is not None, m_can.group(0) if m_can else "（缺行）")
        seg = vm.log()[since:]
        check("boot1：取消之后仍然什么都没删（本段没有 [RECYCLE64] delete done / 没有 [TRASH64] purge name=rdir）",
              ("[RECYCLE64] delete done" not in seg) and ("[TRASH64] purge name=rdir" not in seg),
              "delete_done=%s trash_purge=%s"
              % ("[RECYCLE64] delete done" in seg, "[TRASH64] purge name=rdir" in seg))

        # ---- 再点一次「永久删除」-> 这次确认 ----
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 1))
        m_ask2 = dd.wait_re(vm, r"\[RECYCLE64\] delete ask kind=3 name=rdir confirm=1 real=1", 10, since)
        m_cf2 = dd.wait_re(vm, RE_CONFIRM, 10, since)
        check("boot1：再点「永久删除」-> 确认框再次出现（which=1 … two_step=1）",
              m_ask2 is not None and m_cf2 is not None and m_cf2.group(1) == "1",
              m_cf2.group(0) if m_cf2 else "（缺行）")
        cf_xy2, cc_xy2 = confirm_centers(m_cf2)
        since = len(vm.log())
        if cf_xy2 is not None:
            click_at(mon, cf_xy2[0], cf_xy2[1])
        if RING3:
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=3 name=rdir files=2 dirs=2 rc=0 why=- "
                                  r"n=0 permanent=1 real=1", 20, since)
            check("boot1[ring3]：确有界递归删掉整棵树（[RECYCLE64] delete done kind=3 name=rdir "
                  "files=2 dirs=2 rc=0 why=- n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        else:
            m_tp = dd.wait_re(vm, r"\[TRASH64\] purge name=rdir type=dir files=2 dirs=2 rc=0 why=-", 20, since)
            check("boot1[builtin]：内核 trash64 删掉整棵树（[TRASH64] purge name=rdir type=dir "
                  "files=2 dirs=2 rc=0 why=-）", m_tp is not None, m_tp.group(0) if m_tp else "（缺行）")
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=3 name=rdir files=2 dirs=2 rc=0 "
                                  r"why= n=0 permanent=1 real=1", 10, since)
            check("boot1[builtin]：窗口侧删除结果（[RECYCLE64] delete done kind=3 name=rdir files=2 "
                  "dirs=2 rc=0 why= n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        m_fl = dd.wait_re(vm, r"\[RECYCLE64\] files why=purge n=2 virt=0 vol=%d" % WANT_VOL, 10, since)
        check("boot1：删除后重列（[RECYCLE64] files why=purge n=2 virt=0 vol=%d）" % WANT_VOL,
              m_fl is not None, m_fl.group(0) if m_fl else "（缺行）")

        # ================================================================ 阶段 7：关窗（X）
        print("=== 阶段 7：点标题栏 X 关掉第 1 个回收站窗口 ===")
        ok_close, since_c = close_by_x(vm, mon, latest_geom(vm.log()))
        seg = vm.log()[since_c:]
        m_rd = re.search(r"\[DOCK64\] run-del win=\d+[^\n]*", seg)
        check("boot1：点标题栏 X 关窗（[DOCK64] run-del win=…）", ok_close and m_rd is not None,
              m_rd.group(0) if m_rd else "（缺 [DOCK64] run-del 行）")
        if RING3:
            m_ctl = dd.wait_re(vm, RE_WL_CTL_CLOSE, 10, since_c)
            check("boot1[ring3]：合成器摘窗并通知客户端（[WL64] ctl … action=close by=… notify=… "
                  "destroyed=1）", m_ctl is not None, m_ctl.group(0) if m_ctl else "（缺行）")
            m_exit = dd.wait_re(vm, r"\[RECYCLE64\] exit reason=close frames=\d+", 15, since_c)
            check("boot1[ring3]：应用侧收到 CLOSE 并退出（[RECYCLE64] exit reason=close frames=<n>）",
                  m_exit is not None, m_exit.group(0) if m_exit else "（缺行）")
            m_pex = dd.wait_re(vm, r"\[PROC64\] exit pid=\d+ code=0", 15, since_c)
            check("boot1[ring3]：内核进程真退出（[PROC64] exit pid=<n> code=0）",
                  m_pex is not None, m_pex.group(0) if m_pex else "（缺行）")
        else:
            log_c = vm.log()
            m_ctl = re.search(r"\[WL64\] ctl", log_c)
            check("boot1[builtin]：整份日志没有 [WL64] ctl（内核窗口不是合成器 surface）",
                  m_ctl is None, m_ctl.group(0) if m_ctl else "（没有该行）")
            m_exit = re.search(r"\[RECYCLE64\] exit reason=close", log_c)
            check("boot1[builtin]：整份日志没有 [RECYCLE64] exit reason=close（内核窗口没有进程退出）",
                  m_exit is None, m_exit.group(0) if m_exit else "（没有该行）")

        # ================================================================ 阶段 8：拖 我的电脑 进回收站
        print("=== 阶段 8：把桌面 我的电脑(kind=0) 拖进回收站图标（虚拟项）===")
        n_hot = rv.minimize_all(vm, mon, tries=2)                 # 保底清场（窗口已关；热键打点仅作诊断）
        time.sleep(0.5)
        it = rv.desk_items(vm)
        myc = it.get("我的电脑")
        rec = it.get("回收站")
        check("boot1：拖拽前桌面有 我的电脑(kind=0) 与 回收站(kind=1)",
              myc is not None and myc[1] == 0 and rec is not None and rec[1] == 1,
              "我的电脑=%s 回收站=%s（清场热键 %d 次）" % (myc, rec, n_hot))
        since = len(vm.log())
        dragged = False
        if myc is not None and rec is not None:
            dragged = rv.desk_drag_to(vm, mon, myc, (rec[2] + 24, rec[3] + 24))
        m_dr = dd.wait_re(vm, r"\[DESK64\] drag to recycle idx=\d+ kind=0 target=1", 15, since) \
            if dragged else None
        check("boot1：拖拽命中回收站（[DESK64] drag to recycle … kind=0 target=1）",
              m_dr is not None, m_dr.group(0) if m_dr else "（缺行；dragged=%s）" % dragged)
        m_add = dd.wait_re(vm, r"\[RECYCLE64\] add kind=0 name=我的电脑 n=1 desktop=3 persisted=1", 15, since)
        check("boot1：我的电脑进回收站虚拟项（[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=3 "
              "persisted=1；rnote.txt 已还原到桌面 -> 拖走前 4 项、拖走后 3 项）",
              m_add is not None, m_add.group(0) if m_add else "（缺行）")

        # ================================================================ 阶段 9：重开窗口（虚拟行）
        print("=== 阶段 9：重新双击回收站 -> 窗口（1 虚拟行 我的电脑 + 2 条真实行）+ P2 像素 ===")
        ok_open2, since_o2 = open_recycle(vm, mon)
        check("boot1：关闭后重新双击回收站 -> 窗口打开（[APP] recycle opened）", ok_open2,
              "since=%d log=%d" % (since_o2, len(vm.log())))
        time.sleep(2.0)
        m_f2 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=2 virt=1 vol=%d" % WANT_VOL, 20, since_o2)
        check("boot1：重开窗口（[RECYCLE64] files why=open n=2 virt=1 vol=%d）" % WANT_VOL,
              m_f2 is not None, m_f2.group(0) if m_f2 else "（缺行）")
        m_c2 = dd.wait_re(vm, r"\[RECYCLE64\] count n=1 desktop=3", 15, since_o2)
        check("boot1：重开后的计数（[RECYCLE64] count n=1 desktop=3；还原的 rnote.txt 占 1 项）", m_c2 is not None,
              m_c2.group(0) if m_c2 else "（缺行）")
        seg_o2 = vm.log()[since_o2:]
        rows2 = [re.search(RE_ROW % i, seg_o2) for i in range(3)]
        m_row3a = re.search(r"\[RECYCLE64\] row idx=3 ", seg_o2)
        check("boot1：重开窗口的行几何 row idx=0..2 齐全、idx=3 不存在（3 行 = 1 虚拟 + 2 真实）",
              all(rows2) and m_row3a is None,
              "row行数=%d；row3=%s" % (len(re.findall(r"\[RECYCLE64\] row idx=", seg_o2)),
                                       m_row3a.group(0) if m_row3a else "（没有 idx=3）"))
        r2_0 = latest_row_rect(vm.log(), 0)
        p2p, p2p_path, p2p_vals = rv.pixel_dark(vm, mon, tmp, "p2row", r2_0)
        check("P2 像素：row-0 矩形内暗像素 >= 40（虚拟行 我的电脑 真的画上屏）", p2p >= 40,
              "行矩形=%s；暗像素=%d（帧 %s：%s）"
              % (r2_0, p2p, os.path.basename(p2p_path) if p2p_path else "-", p2p_vals))
        since = len(vm.log())
        click_rect(mon, r2_0)
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=0 kind=0 name=我的电脑 real=0", 10, since)
        check("boot1：点第 0 行 -> 选中虚拟项 我的电脑（[RECYCLE64] select idx=0 kind=0 name=我的电脑 "
              "real=0）", m_sel is not None, m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 0))
        m_rv = dd.wait_re(vm, r"\[RECYCLE64\] restore kind=0 name=我的电脑 n=0 desktop=4", 15, since)
        check("boot1：虚拟项还原回桌面（[RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=4；rnote.txt 已在桌面 -> 4 项）",
              m_rv is not None, m_rv.group(0) if m_rv else "（缺行）")
        if RING3:
            m_rvc = dd.wait_re(vm, r"\[RV64\] restore kind=0 rc=0", 10, since)
            check("boot1[ring3]：虚拟项还原走自有 ABI 54（[RV64] restore kind=0 rc=0）",
                  m_rvc is not None, m_rvc.group(0) if m_rvc else "（缺行）")
            m_fl3 = dd.wait_re(vm, r"\[RECYCLE64\] files why=restore n=2 virt=0 vol=67", 10, since)
            check("boot1[ring3]：虚拟项还原后重列（[RECYCLE64] files why=restore n=2 virt=0 vol=67）",
                  m_fl3 is not None, m_fl3.group(0) if m_fl3 else "（缺行）")
        else:
            log_v = vm.log()
            check("boot1[builtin]：整份日志没有 [RV64]（反向对照不走 ABI 54 的 ring-3 通道）",
                  "[RV64]" not in log_v, "命中的行=%s"
                  % (re.search(r"\[RV64\][^\n]*", log_v).group(0) if "[RV64]" in log_v else "（没有）"))
            seg = vm.log()[since:]
            check("boot1[builtin]：虚拟项还原没有额外的 [RECYCLE64] files why=restore 行（内核窗口不重列）",
                  "[RECYCLE64] files why=restore" not in seg,
                  "(%s)" % (re.search(r"\[RECYCLE64\] files why=restore[^\n]*", seg).group(0)
                            if "[RECYCLE64] files why=restore" in seg else "没有该行"))

        # ================================================================ 阶段 10：拖 终端 进回收站
        print("=== 阶段 10：把桌面 终端(kind=2) 拖进回收站图标 ===")
        it = rv.desk_items(vm)
        term = it.get("终端")
        rec = it.get("回收站")
        check("boot1：拖拽前桌面有 终端(kind=2) 与 回收站(kind=1)",
              term is not None and term[1] == 2 and rec is not None and rec[1] == 1,
              "终端=%s 回收站=%s" % (term, rec))
        since = len(vm.log())
        dragged = False
        if term is not None and rec is not None:
            dragged = rv.desk_drag_to(vm, mon, term, (rec[2] + 24, rec[3] + 24))
        # ★ 虚拟项 我的电脑 还原后被追加到 g_items 末尾，桌面顺序变成 [回收站(0), 终端(1), rnote.txt(2), 我的电脑(3)]
        #   -> 回收站图标此刻的 g_items 下标是 0（首跑实测：[DESK64] drag to recycle idx=1 kind=2 target=0）。
        m_dr = dd.wait_re(vm, r"\[DESK64\] drag to recycle idx=\d+ kind=2 target=0", 15, since) \
            if dragged else None
        check("boot1：终端 拖拽命中回收站（[DESK64] drag to recycle … kind=2 target=0）",
              m_dr is not None, m_dr.group(0) if m_dr else "（缺行；dragged=%s）" % dragged)
        m_add = dd.wait_re(vm, r"\[RECYCLE64\] add kind=2 name=终端 n=1 desktop=3 persisted=1", 15, since)
        check("boot1：终端进回收站虚拟项（[RECYCLE64] add kind=2 name=终端 n=1 desktop=3 persisted=1）",
              m_add is not None, m_add.group(0) if m_add else "（缺行）")

        # ================================================================ 阶段 11：关窗（第 2 个窗口）
        print("=== 阶段 11：点标题栏 X 关掉第 2 个回收站窗口（几何 = 日志里最新的 [RECYCLE64] geom）===")
        ok_close, since_c = close_by_x(vm, mon, latest_geom(vm.log()))
        seg = vm.log()[since_c:]
        m_rd = re.search(r"\[DOCK64\] run-del win=\d+[^\n]*", seg)
        check("boot1：点标题栏 X 关窗（[DOCK64] run-del win=…）", ok_close and m_rd is not None,
              m_rd.group(0) if m_rd else "（缺 [DOCK64] run-del 行）")
        if RING3:
            m_ctl = dd.wait_re(vm, RE_WL_CTL_CLOSE, 10, since_c)
            m_exit = dd.wait_re(vm, r"\[RECYCLE64\] exit reason=close frames=\d+", 15, since_c)
            check("boot1[ring3]：合成器摘窗 + 应用退出（[WL64] ctl … destroyed=1 与 "
                  "[RECYCLE64] exit reason=close frames=<n>）",
                  m_ctl is not None and m_exit is not None,
                  "%s；%s" % (m_ctl.group(0) if m_ctl else "（缺 [WL64] ctl）",
                              m_exit.group(0) if m_exit else "（缺 exit 行）"))

        # ================================================================ 阶段 12：再重开窗口
        print("=== 阶段 12：再次双击回收站 -> 第 3 个窗口（1 虚拟行 终端 + 2 条真实行）===")
        ok_open3, since_o3 = open_recycle(vm, mon)
        check("boot1：再次双击回收站 -> 窗口打开（[APP] recycle opened）", ok_open3,
              "since=%d log=%d" % (since_o3, len(vm.log())))
        time.sleep(2.0)
        m_f3 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=2 virt=1 vol=%d" % WANT_VOL, 20, since_o3)
        check("boot1：第 3 个窗口（[RECYCLE64] files why=open n=2 virt=1 vol=%d）" % WANT_VOL,
              m_f3 is not None, m_f3.group(0) if m_f3 else "（缺行）")
        m_c3 = dd.wait_re(vm, r"\[RECYCLE64\] count n=1 desktop=3", 15, since_o3)
        check("boot1：第 3 个窗口计数（[RECYCLE64] count n=1 desktop=3；rnote.txt 已还原到桌面占 1 项）",
              m_c3 is not None, m_c3.group(0) if m_c3 else "（缺行）")
        seg_o3 = vm.log()[since_o3:]
        rows3 = [re.search(RE_ROW % i, seg_o3) for i in range(3)]
        check("boot1：第 3 个窗口的行几何 row idx=0..2 齐全（1 虚拟 终端 + 2 真实）", all(rows3),
              "row行数=%d" % len(re.findall(r"\[RECYCLE64\] row idx=", seg_o3)))

        # ================================================================ 阶段 13：清空（两次确认）
        print("=== 阶段 13：清空回收站（点「清空」-> 二次确认 -> 确认）===")
        b2 = latest_btn_rect(vm.log(), 2)
        since = len(vm.log())
        click_rect(mon, b2)
        m_ask = dd.wait_re(vm, r"\[RECYCLE64\] delete ask empty-all confirm=1", 10, since)
        check("boot1：点「清空」-> 二次确认请求（[RECYCLE64] delete ask empty-all confirm=1）",
              m_ask is not None, m_ask.group(0) if m_ask else "（缺行；btn2=%s）" % (b2,))
        m_cf = dd.wait_re(vm, RE_CONFIRM, 10, since)
        check("boot1：清空的确认框几何打点（[RECYCLE64] confirm dialog which=2 … two_step=1 "
              "(nothing deleted before confirm)）",
              m_cf is not None and m_cf.group(1) == "2",
              m_cf.group(0) if m_cf else "（缺行）")
        seg_ask = vm.log()[since:]
        check("boot1：清空确认前什么都没删（本段没有 [RECYCLE64] delete done）",
              "[RECYCLE64] delete done" not in seg_ask,
              "delete_done=%s" % ("[RECYCLE64] delete done" in seg_ask))
        cf_xy, cc_xy = confirm_centers(m_cf)
        since = len(vm.log())
        mark_auto = since      # ★ 在点清空确认之前记号：清空删除虚拟项 -> set_cache_sync -> 3 s 后 [CONF64] autosave
        if cf_xy is not None:
            click_at(mon, cf_xy[0], cf_xy[1])
        if RING3:
            m_rvd = dd.wait_re(vm, r"\[RV64\] delete kind=2 rc=0", 15, since)
            check("boot1[ring3]：清空先永久删除虚拟项（[RV64] delete kind=2 rc=0）",
                  m_rvd is not None, m_rvd.group(0) if m_rvd else "（缺行）")
            m_vd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=2 name=终端 n=0 permanent=1", 15, since)
            check("boot1[ring3]：虚拟项删除打点（[RECYCLE64] delete done kind=2 name=终端 n=0 permanent=1）",
                  m_vd is not None, m_vd.group(0) if m_vd else "（缺行）")
        else:
            m_te = dd.wait_re(vm, r"\[TRASH64\] empty n=2 files=2 dirs=0 rc=0 why=-", 20, since)
            check("boot1[builtin]：内核 trash64 清空真实条目（[TRASH64] empty n=2 files=2 dirs=0 "
                  "rc=0 why=-）", m_te is not None, m_te.group(0) if m_te else "（缺行）")
        m_ea = dd.wait_re(vm, r"\[RECYCLE64\] delete done empty-all permanent=1 n=0 virt=1 files=0 fail=0",
                          15, since)
        check("boot1：清空完成（[RECYCLE64] delete done empty-all permanent=1 n=0 virt=1 files=0 fail=0）",
              m_ea is not None, m_ea.group(0) if m_ea else "（缺行）")
        m_fl4 = dd.wait_re(vm, r"\[RECYCLE64\] files why=empty n=0 virt=0 vol=%d" % WANT_VOL, 10, since)
        check("boot1：清空后重列（[RECYCLE64] files why=empty n=0 virt=0 vol=%d）" % WANT_VOL,
              m_fl4 is not None, m_fl4.group(0) if m_fl4 else "（缺行）")
        m_emp = dd.wait_re(vm, r"\[RECYCLE64\] empty \(recycle bin is empty\)", 15, since)
        check("boot1：空状态打点（[RECYCLE64] empty (recycle bin is empty)）", m_emp is not None,
              m_emp.group(0) if m_emp else "（缺行）")
        if not RING3:
            log_e = vm.log()
            m_vd = re.search(r"\[RECYCLE64\] delete done kind=2\b", log_e)
            check("boot1[builtin]：整份日志没有 [RECYCLE64] delete done kind=2（内核窗口不走 ABI 54）",
                  m_vd is None, m_vd.group(0) if m_vd else "（没有该行）")
            check("boot1[builtin]：整份日志没有 [RV64]（反向对照不走 ring-3 通道）",
                  "[RV64]" not in log_e, "命中的行=%s"
                  % (re.search(r"\[RV64\][^\n]*", log_e).group(0) if "[RV64]" in log_e else "（没有）"))
        # ★ mark_auto 已在阶段 13 点「确认」之前记下（清空 -> 虚拟项删除 -> set_cache_sync -> 3 s 后 [CONF64] autosave；
        #   P3 像素测量要花十几秒，等测完再记号会漏过 autosave 那行 —— 首跑实测就是因此红的）

        # ================================================================ 阶段 14：P3 像素（空状态）
        print("=== 阶段 14：P3 像素判据（清空后：空状态提示还在，行文字没了）===")
        g4 = latest_geom(vm.log())
        r4_0 = None if g4 is None else (g4[0] + ROW_DX, g4[1] + ROW_DY, g4[2] - 18, ROW_BH)
        p3, p3_path, p3_vals = rv.pixel_dark(vm, mon, tmp, "p3", r4_0)
        band = rv.row_band(r4_0) if r4_0 is not None else None
        p3_band = mev.dark_pixels(p3_path, band[0], band[1], band[0] + band[2], band[1] + band[3]) \
            if (p3_path and band is not None) else -1
        check("P3-a 像素：空状态提示仍在 row-0 矩形内（暗像素 > 0 —— 「回收站是空的。」从 row.y+12 起笔）",
              p3 > 0, "行矩形=%s；全高暗像素=%d（帧 %s：%s）；行文字带=%d"
              % (r4_0, p3, os.path.basename(p3_path) if p3_path else "-", p3_vals, p3_band))
        check("P3-b 像素：行文字带（同一矩形上半 %dpx）暗像素 < 40（那一行真的没了）"
              % rv.ROW_TEXT_BAND_H,
              0 <= p3_band < 40, "带矩形=%s；暗像素=%d（阈值 40）；全高=%d" % (band, p3_band, p3))

        # ================================================================ 阶段 15：关窗（第 3 个窗口）
        print("=== 阶段 15：点标题栏 X 关掉第 3 个回收站窗口 ===")
        ok_close, since_c = close_by_x(vm, mon, latest_geom(vm.log()))
        seg = vm.log()[since_c:]
        m_rd = re.search(r"\[DOCK64\] run-del win=\d+[^\n]*", seg)
        check("boot1：点标题栏 X 关窗（[DOCK64] run-del win=…）", ok_close and m_rd is not None,
              m_rd.group(0) if m_rd else "（缺 [DOCK64] run-del 行）")
        if RING3:
            m_ctl = dd.wait_re(vm, RE_WL_CTL_CLOSE, 10, since_c)
            check("boot1[ring3]：合成器摘窗（[WL64] ctl … action=close … destroyed=1）",
                  m_ctl is not None, m_ctl.group(0) if m_ctl else "（缺行）")
            m_exit = dd.wait_re(vm, r"\[RECYCLE64\] exit reason=close frames=\d+", 15, since_c)
            check("boot1[ring3]：应用侧退出（[RECYCLE64] exit reason=close frames=<n>）",
                  m_exit is not None, m_exit.group(0) if m_exit else "（缺行）")
            m_pex = dd.wait_re(vm, r"\[PROC64\] exit pid=\d+ code=0", 15, since_c)
            check("boot1[ring3]：内核进程真退出（[PROC64] exit pid=<n> code=0）",
                  m_pex is not None, m_pex.group(0) if m_pex else "（缺行）")
        else:
            seg_c = vm.log()[since_c:]
            check("boot1[builtin]：关窗段没有 [WL64] ctl（内核窗口没有合成器摘窗）",
                  "[WL64] ctl" not in seg_c,
                  (re.search(r"\[WL64\] ctl[^\n]*", seg_c).group(0) if "[WL64] ctl" in seg_c else "（没有）"))
            check("boot1[builtin]：关窗段没有 [RECYCLE64] exit reason=close（内核窗口没有进程退出）",
                  "[RECYCLE64] exit reason=close" not in seg_c,
                  (re.search(r"\[RECYCLE64\] exit[^\n]*", seg_c).group(0)
                   if "[RECYCLE64] exit" in seg_c else "（没有）"))

        # ================================================================ 阶段 16：落盘 + 杀 VM + forbid
        print("=== 阶段 16：配置自动落盘（[CONF64] autosave ok keys=）+ 杀 VM + 禁止项 ===")
        ok_auto = vm.wait_log("[CONF64] autosave ok keys=", 45, mark_auto)
        check("boot1：清空改动自动落盘（[CONF64] autosave ok keys= …，改动后 3 s 延迟）", ok_auto,
              "mark=%d log=%d" % (mark_auto, len(vm.log())))
        log1 = vm.log()                              # ★ 杀之前先抓日志（否则「无 PANIC」会假绿）
        vm.close()
        vm = None
        forbid("boot1", log1)
        if RING3:
            check("boot1[ring3]：没有 [APPREG64] appload FAILED（ring-3 应用装载成功）",
                  "[APPREG64] appload FAILED" not in log1,
                  (re.search(r"\[APPREG64\] appload FAILED[^\n]*", log1).group(0)
                   if "[APPREG64] appload FAILED" in log1 else "（没有该行）"))

        # ================================================================ 阶段 17：宿主独立解析 disk1
        print("=== 阶段 17：宿主机独立解析临时盘副本（Desktop 还原成果 + /Recycle 真删 + /store.a|b）===")
        got = rv.host_read_vol(disk1, "/home/vimtu/Desktop/rnote.txt")
        check("宿主：还原后的 /home/vimtu/Desktop/rnote.txt 字节 == b'hello-recycle\\n'",
              got == b"hello-recycle\n", "got=%r" % (got,))
        for path in ("/Recycle/rnote.txt", "/Recycle/.meta/rnote.txt.txt",
                     "/Recycle/rdir", "/Recycle/.meta/rdir.txt",
                     "/Recycle/nometa.txt", "/Recycle/ex.txt", "/Recycle/.meta/ex.txt.txt"):
            got = rv.host_read_vol(disk1, path)
            check("宿主：%s 已不在卷上（宿主机独立解析 = None）" % path, got is None,
                  "got=%r" % (got if got is None else got[:48],))
        best, sizes = rv.read_store_latest(disk1)
        check("宿主：/store.a //store.b 至少一个 VSTORE64 槽有效（文件存在 + 头/载荷 CRC32 + kv 计数）",
              best is not None, "文件大小=%s" % sizes)
        got_key = best["kv"].get(STORE_KEY) if best else None
        check("宿主：最新有效槽的 %s == '1,0|'（轨迹 0,1,2| -> 1,2|0 -> 1,2,0| -> 1,0|2 -> 1,0|）" % STORE_KEY,
              got_key == "1,0|",
              "got=%r slot=%s gen=%s count=%s keys=%d"
              % (got_key, best["path"] if best else "-", best["gen"] if best else "-",
                 best["count"] if best else -1, len(best["kv"]) if best else 0))

        # ================================================================ boot #2（deep=True）
        print("=== 阶段 18：boot #2（另一份临时盘副本 + 夹具 deep=True）-> 锁屏 -> 登录 -> 桌面 ===")
        disk2 = os.path.join(tmp, "disk2.img")
        shutil.copyfile(SYSDISK, disk2)
        print("[recycle] boot#2 系统盘副本：%s（%d B，从 %s 复制）"
              % (disk2, os.path.getsize(disk2), SYSDISK))
        inj2 = inject_fixture(disk2, deep=True)
        check("boot2：夹具注入临时盘副本（/Recycle/deep 深度 5 的树 0777 + other.txt）", inj2)
        if not inj2:
            raise RuntimeError("boot#2 夹具注入失败，后面所有判据都不成立")
        s2 = os.path.join(tmp, "serial2.log")
        vm, mon, login_ok2, ready2 = rv.boot_vm(qemu, disk2, s2, "Vimtu64-recycle-2", args.timeout)
        check("boot2：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready2,
              "登录手势=%s serial=%s" % (login_ok2, s2))
        if not ready2:
            raise RuntimeError("boot2 没进桌面（serial=%s）" % s2)
        m_init2 = dd.wait_re(vm, r"\[DESK64\] init items=(\d+) set=(\S+) recycle=(\d+)", 20)
        check("boot2：默认桌面集合（[DESK64] init items=3 set=0,1,2| recycle=0）",
              m_init2 is not None and m_init2.group(1) == "3" and m_init2.group(2) == "0,1,2|"
              and m_init2.group(3) == "0",
              m_init2.group(0) if m_init2 else "（缺行）")
        m_tr2 = dd.wait_re(vm, r"\[TRASH64\] init vol=0 dir=/Recycle exists=1 created=0 items=2", 20)
        check("boot2：回收站开机初始化（[TRASH64] init vol=0 dir=/Recycle exists=1 created=0 items=2）",
              m_tr2 is not None, m_tr2.group(0) if m_tr2 else "（缺行）")

        # ---------------- 阶段 19：打开窗口 ----------------
        print("=== 阶段 19：双击回收站 -> 窗口（2 条真实行：deep + other.txt）===")
        ok_open4, since_o4 = open_recycle(vm, mon)
        check("boot2：双击回收站图标 -> 窗口打开（[APP] recycle opened）", ok_open4,
              "since=%d log=%d" % (since_o4, len(vm.log())))
        time.sleep(2.0)
        m_f5 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=2 virt=0 vol=%d" % WANT_VOL, 20, since_o4)
        check("boot2：窗口列出 2 条真实条目（[RECYCLE64] files why=open n=2 virt=0 vol=%d）" % WANT_VOL,
              m_f5 is not None, m_f5.group(0) if m_f5 else "（缺行）")
        m_c5 = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=3", 15, since_o4)
        check("boot2：回收站计数（[RECYCLE64] count n=0 desktop=3）", m_c5 is not None,
              m_c5.group(0) if m_c5 else "（缺行）")
        seg_o4 = vm.log()[since_o4:]
        rows4 = [re.search(RE_ROW % i, seg_o4) for i in (0, 1)]
        m_row2a = re.search(r"\[RECYCLE64\] row idx=2 ", seg_o4)
        check("boot2：行几何 row idx=0..1 齐全、idx=2 不存在（2 行 = deep + other.txt）",
              all(rows4) and m_row2a is None,
              "row行数=%d；row2=%s" % (len(re.findall(r"\[RECYCLE64\] row idx=", seg_o4)),
                                       m_row2a.group(0) if m_row2a else "（没有 idx=2）"))

        # ---------------- 阶段 20：删 deep（深度超界 -> budget）----------------
        print("=== 阶段 20：永久删除 deep（深度 5 > 上限 4 -> rc=-1 why=budget）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 0))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=0 kind=3 name=deep real=1", 10, since)
        check("boot2：点第 0 行 -> 选中 deep（[RECYCLE64] select idx=0 kind=3 name=deep real=1）",
              m_sel is not None, m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 1))
        m_ask = dd.wait_re(vm, r"\[RECYCLE64\] delete ask kind=3 name=deep confirm=1 real=1", 10, since)
        check("boot2：点「永久删除」-> 二次确认请求（[RECYCLE64] delete ask kind=3 name=deep "
              "confirm=1 real=1）", m_ask is not None, m_ask.group(0) if m_ask else "（缺行）")
        m_cf = dd.wait_re(vm, RE_CONFIRM, 10, since)
        check("boot2：确认框几何打点（[RECYCLE64] confirm dialog which=1 … two_step=1）",
              m_cf is not None and m_cf.group(1) == "1", m_cf.group(0) if m_cf else "（缺行）")
        seg_ask = vm.log()[since:]
        check("boot2：确认前什么都没删（本段没有 [RECYCLE64] delete done）",
              "[RECYCLE64] delete done" not in seg_ask,
              "delete_done=%s" % ("[RECYCLE64] delete done" in seg_ask))
        cf_xy, cc_xy = confirm_centers(m_cf)
        since = len(vm.log())
        if cf_xy is not None:
            click_at(mon, cf_xy[0], cf_xy[1])
        if RING3:
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=3 name=deep files=0 dirs=0 rc=-1 "
                                  r"why=budget n=0 permanent=1 real=1", 20, since)
            check("boot2[ring3]：深度超界如实失败（[RECYCLE64] delete done kind=3 name=deep files=0 "
                  "dirs=0 rc=-1 why=budget n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        else:
            m_tp = dd.wait_re(vm, r"\[TRASH64\] purge name=deep type=dir files=0 dirs=0 rc=1 why=budget",
                              20, since)
            check("boot2[builtin]：内核 trash64 深度超界（[TRASH64] purge name=deep type=dir files=0 "
                  "dirs=0 rc=1 why=budget）", m_tp is not None, m_tp.group(0) if m_tp else "（缺行）")
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=3 name=deep files=0 dirs=0 rc=-1 "
                                  r"why=budget n=0 permanent=1 real=1", 10, since)
            check("boot2[builtin]：窗口侧删除结果（[RECYCLE64] delete done kind=3 name=deep files=0 "
                  "dirs=0 rc=-1 why=budget n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        m_fl5 = dd.wait_re(vm, r"\[RECYCLE64\] files why=purge n=2 virt=0 vol=%d" % WANT_VOL, 10, since)
        check("boot2：超界失败后重列（[RECYCLE64] files why=purge n=2 virt=0 vol=%d —— 两条都还在）"
              % WANT_VOL, m_fl5 is not None, m_fl5.group(0) if m_fl5 else "（缺行）")

        # ---------------- 阶段 21：删 other.txt（照常删得掉）----------------
        print("=== 阶段 21：永久删除 other.txt（预算没被超界那条拖死 -> files=1 dirs=0 rc=0）===")
        since = len(vm.log())
        click_rect(mon, latest_row_rect(vm.log(), 1))
        m_sel = dd.wait_re(vm, r"\[RECYCLE64\] select idx=1 kind=(\d+) name=other\.txt real=1", 10, since)
        check("boot2：点第 1 行 -> 选中 other.txt（[RECYCLE64] select idx=1 kind=%d name=other.txt "
              "real=1）" % FILE_KIND,
              m_sel is not None and int(m_sel.group(1)) == FILE_KIND,
              m_sel.group(0) if m_sel else "（缺行）")
        since = len(vm.log())
        click_rect(mon, latest_btn_rect(vm.log(), 1))
        m_ask = dd.wait_re(vm, r"\[RECYCLE64\] delete ask kind=(\d+) name=other\.txt confirm=1 real=1",
                           10, since)
        check("boot2：点「永久删除」-> 二次确认请求（[RECYCLE64] delete ask kind=%d name=other.txt "
              "confirm=1 real=1）" % FILE_KIND,
              m_ask is not None and int(m_ask.group(1)) == FILE_KIND,
              m_ask.group(0) if m_ask else "（缺行）")
        m_cf = dd.wait_re(vm, RE_CONFIRM, 10, since)
        check("boot2：确认框几何打点（[RECYCLE64] confirm dialog which=1 … two_step=1）",
              m_cf is not None and m_cf.group(1) == "1", m_cf.group(0) if m_cf else "（缺行）")
        cf_xy, cc_xy = confirm_centers(m_cf)
        since = len(vm.log())
        if cf_xy is not None:
            click_at(mon, cf_xy[0], cf_xy[1])
        if RING3:
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=9 name=other\.txt files=1 dirs=0 "
                                  r"rc=0 why=- n=0 permanent=1 real=1", 20, since)
            check("boot2[ring3]：other.txt 照常删掉（[RECYCLE64] delete done kind=9 name=other.txt "
                  "files=1 dirs=0 rc=0 why=- n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        else:
            m_tp = dd.wait_re(vm, r"\[TRASH64\] purge name=other\.txt type=file files=1 dirs=0 "
                                  r"rc=0 why=-", 20, since)
            check("boot2[builtin]：内核 trash64 删掉 other.txt（[TRASH64] purge name=other.txt "
                  "type=file files=1 dirs=0 rc=0 why=-）", m_tp is not None,
                  m_tp.group(0) if m_tp else "（缺行）")
            m_dd = dd.wait_re(vm, r"\[RECYCLE64\] delete done kind=3 name=other\.txt files=1 dirs=0 "
                                  r"rc=0 why= n=0 permanent=1 real=1", 10, since)
            check("boot2[builtin]：窗口侧删除结果（[RECYCLE64] delete done kind=3 name=other.txt "
                  "files=1 dirs=0 rc=0 why= n=0 permanent=1 real=1）", m_dd is not None,
                  m_dd.group(0) if m_dd else "（缺行）")
        m_fl6 = dd.wait_re(vm, r"\[RECYCLE64\] files why=purge n=1 virt=0 vol=%d" % WANT_VOL, 10, since)
        check("boot2：删除后重列（[RECYCLE64] files why=purge n=1 virt=0 vol=%d —— 只剩 deep）" % WANT_VOL,
              m_fl6 is not None, m_fl6.group(0) if m_fl6 else "（缺行）")

        # ---------------- 阶段 22：关窗 ----------------
        print("=== 阶段 22：点标题栏 X 关掉 boot#2 的回收站窗口 ===")
        ok_close, since_c = close_by_x(vm, mon, latest_geom(vm.log()))
        seg = vm.log()[since_c:]
        m_rd = re.search(r"\[DOCK64\] run-del win=\d+[^\n]*", seg)
        check("boot2：点标题栏 X 关窗（[DOCK64] run-del win=…）", ok_close and m_rd is not None,
              m_rd.group(0) if m_rd else "（缺 [DOCK64] run-del 行）")

        # ---------------- 阶段 23：杀 VM + forbid + 宿主解析 ----------------
        print("=== 阶段 23：杀 VM + 禁止项 + 宿主机独立解析 disk2（预算保住的树）===")
        log2 = vm.log()
        vm.close()
        vm = None
        forbid("boot2", log2)
        got = rv.host_read_vol(disk2, "/Recycle/deep/x1/y1/z1/w1/v1/f.txt")
        check("宿主：预算保住了深层子树（/Recycle/deep/x1/y1/z1/w1/v1/f.txt == b'deep-leaf\\n'）",
              got == b"deep-leaf\n", "got=%r" % (got,))
        got = rv.host_read_vol(disk2, "/Recycle/deep")
        check("宿主：/Recycle/deep 目录仍在卷上（宿主机独立解析 != None）", got is not None,
              "got=%r" % (got,))
        got = rv.host_read_vol(disk2, "/Recycle/other.txt")
        check("宿主：/Recycle/other.txt 已被永久删除（宿主机独立解析 = None）", got is None,
              "got=%r" % (got,))
        got = rv.host_read_vol(disk2, "/Recycle/.meta/other.txt.txt")
        check("宿主：/Recycle/.meta/other.txt.txt 已被永久删除（宿主机独立解析 = None）", got is None,
              "got=%r" % (got,))

        # ================================================================ 全局检查
        print("=== 全局检查（两次开机的日志一起过）===")
        both = log1 + "\n" + log2
        for bad in FORBIDDEN:
            check("全局：两次开机都不得出现 %s" % bad, bad not in both)
        m_en = re.search(RE_ENOSYS_5455, both)
        check("全局：两次开机都不得出现 [SYSCALL] enosys nr=54/55（54/55 号不是 enosys 号）",
              m_en is None, m_en.group(0) if m_en else "（没有该行）")
        if RING3:
            check("全局[ring3]：两次开机都不得出现 [APPREG64] appload FAILED",
                  "[APPREG64] appload FAILED" not in both,
                  (re.search(r"\[APPREG64\] appload FAILED[^\n]*", both).group(0)
                   if "[APPREG64] appload FAILED" in both else "（没有该行）"))

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[recycle] --keep：保留临时目录 %s" % tmp)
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
