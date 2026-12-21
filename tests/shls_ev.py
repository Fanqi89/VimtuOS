#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/shls_ev.py - ★ 第三十九批（终端前置接口第一刀）：ring-3 shell 的 `ls` 脱离内核邮箱代列 RPC

被验收的事（一句话）：`/bin/shell.bin` 的 `ls` 不再向内核邮箱发 `LS <path>` 请求（以前靠
kernel/terminal64.cpp:5369 `sh64_serve64` 代列，唯一请求方就是 shell），改成自己走**已有的**
自有 ABI int 0x80 号 50/51/52（dir_open / dir_read / dir_close —— 契约见 kernel/syscall64.h）。
**0 新 ABI、0 扩表、不动 FD64_PATH_MAX、不动 terminal64 的 shell 命令与邮箱 stdin/stdout 通道**；
内核侧 sh64_serve64 保留共存期（反向对照 0 态还走它）。

单变量反向对照开关 = `user/shell/sh64.h` 的 `#define SH64LS_ABI64 1|0`
（`scratch/shs_line.py abi|rpc` 只改这一行；改完 `bash user/shell/build_shell.sh`）。
  --expect abi ：[DIR64] open path=/bin 恰好 +1、open 共 +2、read >= +4、close 恰好 +2（内核 ABI 50/51/52 见证 = shell 自己发起的目录枚举）
                 + ls 输出整段等值（不是子串）+ 终端窗矩形像素差异 > 300
  --expect rpc ：[DIR64] open/read/close 都不许出现（那条见证只属于本批）+ ls 输出仍整段等值 + 像素差异（旧路照旧能用）

用法：py -3 tests\\shls_ev.py --expect abi|rpc [--keep] [--qemu PATH] [--timeout 200]
退出码：0 = 全过；1 = 有断言失败；2 = 环境问题。
"""
import argparse
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import sh64_test as S                # noqa: E402  （夹具 / boot / 登录手势 / 打字 / 剥内核行）
import ghost_drag_ev as gd           # noqa: E402  （shot / diff_files：QEMU screendump -> P6 PPM）

FORBIDDEN = [
    "PANIC",
    "TRIPLE FAULT",
    "[SYSCALL] deny",
    "[SYSCALL] enosys",
    "[SH64] launch FAILED",
    "[SH64] req unknown",
    "[PROC64] start FAILED",
    "[USER64] enter FAILED",
    "selftest FAIL",
    "FAILED mask=",
    "[DIR64] open FAILED",
]

# 终端窗口（内核 gui64 的窗口，APP_ID_TERM = 3）几何打点 —— 像素判据用它裁区域
GEOM_RE = re.compile(r"\[UI\] win geom tag=\S+ title=.*? app=3 x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) "
                     r"client=(\d+)x(\d+)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect", required=True, choices=["abi", "rpc"])
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--timeout", type=int, default=200, help="等 [GUI64] ready 的最长秒数")
    ap.add_argument("--keep", action="store_true", help="保留临时目录并打印出来")
    args = ap.parse_args()

    checks = []
    ok = True

    def check(name, cond, detail=""):
        nonlocal ok
        ok = ok and bool(cond)
        checks.append((name, bool(cond)))
        print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name, ("  " + str(detail)) if detail else ""))

    print("=== 第三十九批：ring-3 shell `ls` 脱离内核邮箱代列 RPC（expect=%s）===" % args.expect)

    if not os.path.exists(S.SHELL_BIN) or not os.path.exists(S.SYSTEM_IMG):
        sys.stderr.write("缺少 build64/shell.bin 或 build64/system.img（先跑 bash build64.sh）\n")
        return 2
    fx = S.prepare_fixture()
    if not fx:
        sys.stderr.write("造夹具盘失败（prepare_fixture）\n")
        return 2
    img, shell_bytes = fx
    shell_sz = len(shell_bytes)
    print("[shls] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_shls_")
    proc = None
    try:
        proc, mon, slog, serial = S.boot(qemu, img, "boot1", tmp, args.timeout)

        def wait_mark(needle, timeout=30):
            deadline = time.time() + timeout
            while time.time() < deadline:
                if needle in slog():
                    return True
                time.sleep(0.3)
            return False

        def wait_stream(needle, timeout=25):
            deadline = time.time() + timeout
            while time.time() < deadline:
                if needle in S.shell_stream(slog()):
                    return True
                time.sleep(0.3)
            return False

        def wait_listing(prefix, timeout=30):
            """等 prefix（提示符+回显+目录头）之后出现下一个提示符，返回两者之间的字节（= 这次 ls 的列表区）。"""
            deadline = time.time() + timeout
            while time.time() < deadline:
                s = S.shell_stream(slog())
                i = s.find(prefix)
                if i >= 0:
                    j = s.find("sh64:", i + len(prefix))
                    if j >= 0:
                        return s[i + len(prefix):j]
                time.sleep(0.3)
            return None

        log = slog()
        check("系统起来并进了桌面（[GUI64] ready）", "[GUI64] ready" in log, serial)

        opened = S.desktop_check(mon, slog)
        check("桌面之后打开终端（开始菜单 -> 终端：[APP] term opened）", opened, "")

        S.type_line(mon, "shell", per_key=0.2)
        check("内核装载并启动 /bin/shell.bin（[SH64] launch path=/bin/shell.bin size=n pid=p）",
              wait_mark("[SH64] launch path=/bin/shell.bin size=", 45), "")
        m = re.search(r"\[SH64\] launch path=/bin/shell\.bin size=(\d+) pid=(\d+)", slog())
        check("装载的字节数 = 夹具卷里那个 shell.bin 的大小（%d B）" % shell_sz,
              m is not None and int(m.group(1)) == shell_sz, (m.group(0) if m else "（缺）"))
        check("shell banner 经邮箱抽回到串口", wait_mark("VimtuOS ring3 shell (sh64)", 30), "")

        geom = None
        for mm in GEOM_RE.finditer(slog()):
            geom = tuple(int(g) for g in mm.groups())
        check("拿到终端窗口几何（[UI] win geom … app=3，像素判据的裁剪区）", geom is not None,
              ("x=%d y=%d w=%d h=%d" % geom[:4]) if geom else "（无打点）")

        # ① 先建一个子目录（给"目录行"判据），再截 before 帧
        S.type_line(mon, "mkdir /tmp/shls_d")
        check("mkdir /tmp/shls_d 真落盘（shell 内置 mkdir）", wait_stream("mkdir: ok /tmp/shls_d", 25), "")

        before_ppm = os.path.join(tmp, "ls_before.ppm")
        shot_b = gd.shot(mon, before_ppm)
        check("截图 ls 之前（screendump -> P6 PPM）", shot_b is not None, before_ppm)

        # ② 关键动作：`ls /bin`（内核 ABI 50 见证）+ `ls /`（目录行格式）
        n_open_bin0 = slog().count("[DIR64] open path=/bin")
        n_open_any0 = slog().count("[DIR64] open ")
        n_read0 = slog().count("[DIR64] read slot=")
        n_close0 = slog().count("[DIR64] close slot=")

        S.type_line(mon, "ls /bin")
        want_bin_prefix = "sh64:/$ ls /bin\n/bin:\n"
        want_bin = "  shell.bin  %d bytes\n" % shell_sz
        bin_list = wait_listing(want_bin_prefix, 30)
        check("ls /bin 输出逐字节正确（/bin 头 + shell.bin 行，%d B；整段等值，不是子串）" % shell_sz,
              bin_list == want_bin, "got %r want %r" % (bin_list, want_bin))

        S.type_line(mon, "ls /")
        want_root = "sh64:/$ ls /\n/:\n"
        root_list = wait_listing(want_root, 30)
        want_root_entries = ["  usr/", "  etc/", "  tmp/"]
        root_lines = root_list.splitlines() if root_list is not None else []
        ROOT_LINE_RE = re.compile(r"^  (?:\S+/|\S+  \d+ bytes)$")
        bad_lines = [x for x in root_lines if not ROOT_LINE_RE.match(x)]
        check("ls / 的目录行（/: 头 + 必需 usr/ etc/ tmp/ + 每行都是 '  <名>/' 或 '  <名>  <dec> bytes' + 无重复）",
              root_list is not None and all(e in root_lines for e in want_root_entries)
              and not bad_lines and len(root_lines) == len(set(root_lines)),
              "want %r in %r; bad=%r" % (want_root_entries, root_list, bad_lines))

        # ③ 串口见证：内核 ABI 50/51/52 的 [DIR64] open/read/close（单变量反向对照就在这几条上翻）
        #    两次 ls 共 2 次 open（/bin、/），每次至少 1 条 read + 1 条 EOF read，共 2 次 close（fd 不泄漏）。
        n_open_bin1 = slog().count("[DIR64] open path=/bin")
        n_open_any1 = slog().count("[DIR64] open ")
        n_read1 = slog().count("[DIR64] read slot=")
        n_close1 = slog().count("[DIR64] close slot=")
        if args.expect == "abi":
            check("★ 串口见证：内核 ABI 50 `[DIR64] open path=/bin` 恰好 +1（shell 自己发起的 dir_open）",
                  n_open_bin1 - n_open_bin0 == 1,
                  "path=/bin: %d -> %d；任何 [DIR64] open: %d -> %d"
                  % (n_open_bin0, n_open_bin1, n_open_any0, n_open_any1))
            check("★ 串口见证：内核 ABI 50 两次 ls 共 2 次 open（/bin + /），不多不少",
                  n_open_any1 - n_open_any0 == 2,
                  "任何 [DIR64] open: %d -> %d" % (n_open_any0, n_open_any1))
            check("★ 串口见证：内核 ABI 51/52 `[DIR64] read slot=` >= +4 且 `[DIR64] close slot=` 恰好 +2（fd 不泄漏）",
                  n_read1 - n_read0 >= 4 and n_close1 - n_close0 == 2,
                  "read %d -> %d；close %d -> %d" % (n_read0, n_read1, n_close0, n_close1))
        else:
            check("★ 反向：`[DIR64] open/read/close` 见证一条都不许出现（那条路只属于本批）",
                  n_open_bin1 == n_open_bin0 and n_open_any1 == n_open_any0
                  and n_read1 == n_read0 and n_close1 == n_close0,
                  "path=/bin %d -> %d；任何 open %d -> %d；read %d -> %d；close %d -> %d"
                  % (n_open_bin0, n_open_bin1, n_open_any0, n_open_any1, n_read0, n_read1, n_close0, n_close1))

        # ④ 像素：ls 前后两帧在**终端窗口矩形内**的差异（输出真的画上屏了）
        after_ppm = os.path.join(tmp, "ls_after.ppm")
        shot_a = gd.shot(mon, after_ppm)
        check("截图 ls 之后（screendump -> P6 PPM）", shot_a is not None, after_ppm)
        if geom and shot_b and shot_a:
            rect = (geom[0], geom[1], geom[2], geom[3])
            n_diff, mx_diff, err = gd.diff_files(before_ppm, after_ppm, rect, step=2, thr=6)
            check("★ 像素：终端窗内 ls 前后差异像素 > 300（step=2, thr=6）", n_diff > 300,
                  "n=%s max=%s %s rect=%s" % (n_diff, mx_diff, err, rect))
        else:
            check("★ 像素：终端窗内 ls 前后差异像素 > 300（step=2, thr=6）", False, "缺几何或截图")

        # ⑤ 日志卫生
        log_all = slog()
        for needle in FORBIDDEN:
            check("全程不得出现 %s" % needle, needle not in log_all, "")
        check("系统还活着（qemu 进程还在，不是 PANIC 后复位）", proc.poll() is None,
              "qemu rc=%s" % proc.poll())
        # 串口行原子性自检：只算 **shell 会话窗口**（从 [SH64] launch 起）——本批的判据在这段里。
        #   全日志里 boot 期的既有命中（不属本批、也不在本测试裁定范围）照实打进 detail，不藏：
        #   ① kernel/task64.cpp:1615 把 "\n" 写成 "\\n"（字面反斜杠 n）→ 那一行会把下一条 [TASK64] 粘在同一行；
        #   ② [GUI64] selftest PASS 那行与 [TASK64] kheart beat 交叉（行锁嵌套，既有）。
        _sh_at = log_all.find("[SH64] launch path=/bin/shell.bin")
        _win = log_all[_sh_at:] if _sh_at >= 0 else ""
        _hits_win = S.serial_line_atomicity_hits(_win)
        _hits_all = S.serial_line_atomicity_hits(log_all)
        check("串口行原子性自检（shell 会话窗口内命中 = 0 行）", bool(_win) and not _hits_win,
              "窗口命中 %d 行 %s；全日志 %d 行（boot 期既有：%s）"
              % (len(_hits_win), _hits_win[:2], len(_hits_all), [h[1][:60] for h in _hits_all[:2]]))
    finally:
        if proc is not None and proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=8)
            except Exception:                                      # noqa: BLE001
                try:
                    proc.kill()
                except Exception:                                  # noqa: BLE001
                    pass
        if args.keep:
            print("[shls] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
