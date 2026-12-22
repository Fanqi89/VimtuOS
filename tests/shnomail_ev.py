#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/shnomail_ev.py - ★ 第四十三批（终端前置接口第五刀 / 收束刀）：ABI 态下 shell 不再依赖私有邮箱页

被验收的事（一句话）：前四刀之后 shell 的 ls/stdin/stdout 都已走通用面（ABI 50/51/52、fd 0、fd 1、fd0 直取
内核会话 FIFO），但壳启动时仍做 `mb_probe()`（read fd 3 探邮箱页）与 `mb_init()`（整页清零 + 写 magic/pad[0]）。
本批加开关 `#define SH64NOMAIL_64 1`（派生 `SH64NOMAIL_USE_64 = SH64NOMAIL_64 && SH64IN_USE_FIFO_64 && SH64OUT_USE_FD1_64`）：
置位后 `main()` **跳过 `mb_probe()` 与 `mb_init()`**（不发 fd 3 探针、不写 magic/pad，`g_mb` 保持空、`mb_in_get`
空守卫）；内核把「shell 会话已登记（`g_sh_pid64`）但 `m->magic != SH64_MAGIC64`」认作**无邮箱态**：
`term64_stdin_read64` 的 shell 分支直取 `g_sh_pend64` FIFO、`term64_shell_out64` 去掉 must-have-magic 门槛
（仍只认 pid == g_sh_pid64）；`sh64_drain64`/`sh64_poll64` 对 magic==0 本来即 no-op（两环零流量）。

**0 新 ABI、不扩表、不动 `FD64_PATH_MAX`**；39/40/41/42 批的开关与见证（`[SH64] stdin fd0`、`stdin fifo`、
`stdout fd1`、`write(1)` 的 `[SYSCALL] insn nr=1` trace 0 行有意判据）一律不动。

单变量反向对照开关 = `user/shell/sh64.h` 的 `#define SH64NOMAIL_64 1|0`
（`scratch/shnomail_line.py nomail|mail` 只改这一行；改完 `bash user/shell/build_shell.sh` —— 纯用户态，不必重建内核）。
  --expect nomail ：串口见证 `[SH64] nomail pid=<p>` 必须出现 + 退出 `[SH64] nomail total=<N>` 且 N >= 敲的 34 字节
  --expect mail   ：`[SH64] nomail` **一条都不许出现**（那条见证只属于本批）；敲键/回显/ls 仍逐字节正确 + 像素差异

两侧都查：`echo`/`pwd`/`ls /bin` 逐字节 + `[DIR64] open path=/bin` 恰好 +1 + 像素差异 + `[SH64] stdin fd0` /
`[SH64] stdin fifo` / `[SH64] stdout fd1` 三条既有见证仍在（前三刀 + 第四刀不受影响）。

用法：py -3 tests\\shnomail_ev.py --expect nomail|mail [--keep] [--qemu PATH] [--timeout 200]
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

# 本测试会敲的字节（nomail 模式的 total 见证必须 >= 它）
TYPED = "echo shnomail-ok" + "\n" + "pwd" + "\n" + "ls /bin" + "\n" + "exit" + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect", required=True, choices=["nomail", "mail"])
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

    print("=== 第四十三批：ABI 态下 shell 不再依赖私有邮箱页（第五刀 / 收束刀；expect=%s）===" % args.expect)

    if not os.path.exists(S.SHELL_BIN) or not os.path.exists(S.SYSTEM_IMG):
        sys.stderr.write("缺少 build64/shell.bin 或 build64/system.img（先跑 bash build64.sh）\n")
        return 2
    fx = S.prepare_fixture()
    if not fx:
        sys.stderr.write("造夹具盘失败（prepare_fixture）\n")
        return 2
    img, shell_bytes = fx
    shell_sz = len(shell_bytes)
    print("[shnomail] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_shnomail_")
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
        check("shell banner 经 fd 1 前端口到串口（无邮箱态也不依赖 magic）", wait_mark("VimtuOS ring3 shell (sh64)", 30), "")
        check("等 shell 提示符（sh64:/$ ）出现（之后才敲键：键盘属 shell）", wait_stream("sh64:/$ ", 30), "")

        geom = None
        for mm in GEOM_RE.finditer(slog()):
            geom = tuple(int(g) for g in mm.groups())
        check("拿到终端窗口几何（[UI] win geom … app=3，像素判据的裁剪区）", geom is not None,
              ("x=%d y=%d w=%d h=%d" % geom[:4]) if geom else "（无打点）")

        before_ppm = os.path.join(tmp, "in_before.ppm")
        shot_b = gd.shot(mon, before_ppm)
        check("截图敲键之前（screendump -> P6 PPM）", shot_b is not None, before_ppm)

        # ① 键盘 -> 内核会话 FIFO -> fd 0 -> shell -> 命令执行 -> 输出回窗口（无邮箱态的端到端）
        n_open_bin0 = slog().count("[DIR64] open path=/bin")
        S.type_line(mon, "echo shnomail-ok")
        want_echo = "sh64:/$ echo shnomail-ok\nshnomail-ok\n"
        check("★ 敲 `echo shnomail-ok` -> 回显 + 输出逐字节（%r）" % want_echo,
              wait_stream(want_echo, 30), "")

        S.type_line(mon, "pwd")
        pwd_region = wait_listing("sh64:/$ pwd\n", 30)
        check("★ 敲 `pwd` -> 输出逐字节（区域 == '/\\n'）", pwd_region == "/\n", "got %r" % (pwd_region,))

        S.type_line(mon, "ls /bin")
        bin_list = wait_listing("sh64:/$ ls /bin\n/bin:\n", 30)
        want_bin = "  shell.bin  %d bytes\n" % shell_sz
        check("★ 敲 `ls /bin` -> 列表整段等值（%d B；39 批 ls 路仍走 ABI 50/51/52）" % shell_sz,
              bin_list == want_bin, "got %r want %r" % (bin_list, want_bin))
        n_open_bin1 = slog().count("[DIR64] open path=/bin")
        check("39 批不受影响：内核 ABI 50 `[DIR64] open path=/bin` 恰好 +1",
              n_open_bin1 - n_open_bin0 == 1, "path=/bin: %d -> %d" % (n_open_bin0, n_open_bin1))

        # ② 像素：敲键前后两帧在**终端窗口矩形内**的差异（键入的字节真的画上屏了）
        after_ppm = os.path.join(tmp, "in_after.ppm")
        shot_a = gd.shot(mon, after_ppm)
        check("截图敲键之后（screendump -> P6 PPM）", shot_a is not None, after_ppm)
        if geom and shot_b and shot_a:
            rect = (geom[0], geom[1], geom[2], geom[3])
            n_diff, mx_diff, err = gd.diff_files(before_ppm, after_ppm, rect, step=2, thr=6)
            check("★ 像素：终端窗内敲键前后差异像素 > 300（step=2, thr=6）", n_diff > 300,
                  "n=%s max=%s %s rect=%s" % (n_diff, mx_diff, err, rect))
        else:
            check("★ 像素：终端窗内敲键前后差异像素 > 300（step=2, thr=6）", False, "缺几何或截图")

        # ③ 串口见证（单变量反向对照就在这几条上翻）
        has_fd0_hdr = "[SH64] stdin fd0 pid=" in slog()
        has_fifo_hdr = "[SH64] stdin fifo pid=" in slog()
        has_fd1_hdr = "[SH64] stdout fd1 pid=" in slog()
        has_nomail_hdr = "[SH64] nomail pid=" in slog()
        has_nomail_total = "[SH64] nomail total=" in slog()
        check("★ 40 批见证仍在：`[SH64] stdin fd0 pid=<p> bytes=<n>` 出现", has_fd0_hdr, "命中=%s" % has_fd0_hdr)
        check("★ 42 批见证仍在：`[SH64] stdin fifo pid=<p> bytes=<n>` 出现（直取会话 FIFO）", has_fifo_hdr, "命中=%s" % has_fifo_hdr)
        check("★ 41 批见证仍在：`[SH64] stdout fd1 pid=<p> bytes=<n>` 出现（fd 1 直通）", has_fd1_hdr, "命中=%s" % has_fd1_hdr)
        if args.expect == "nomail":
            check("★ 串口见证：`[SH64] nomail pid=<p>` 出现（内核认出无邮箱态 shell 会话）",
                  has_nomail_hdr, "命中=%s" % has_nomail_hdr)
        else:
            check("★ 反向：`[SH64] nomail` 一条都不许出现（那条见证只属于本批）",
                  (not has_nomail_hdr) and (not has_nomail_total), "hdr=%s total=%s" % (has_nomail_hdr, has_nomail_total))

        # ④ 退出：nomail 态有会话总量见证（>= 本次敲进去的字节数）；mail 态不许有
        S.type_line(mon, "exit")
        check("`exit` 结束 shell（[SH64] exit pid=<p> code=0）", wait_mark("[SH64] exit pid=", 30), "")
        if args.expect == "nomail":
            wait_mark("[SH64] nomail total=", 15)
            mt = re.search(r"\[SH64\] nomail total=(\d+)", slog())
            check("★ 串口见证：退出时 `[SH64] nomail total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
                  mt is not None and int(mt.group(1)) >= len(TYPED),
                  (mt.group(0) if mt else "（缺）"))
        else:
            time.sleep(1.0)
            mt = re.search(r"\[SH64\] nomail total=(\d+)", slog())
            check("★ 反向：退出时也不许有 `[SH64] nomail total=`", mt is None,
                  (mt.group(0) if mt else "（无）"))
        wait_mark("[SH64] stdin fd0 total=", 15)
        mf = re.search(r"\[SH64\] stdin fd0 total=(\d+)", slog())
        check("★ 40 批见证仍在：退出时 `[SH64] stdin fd0 total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              mf is not None and int(mf.group(1)) >= len(TYPED), (mf.group(0) if mf else "（缺）"))
        ms = re.search(r"\[SH64\] stdin fifo total=(\d+)", slog())
        check("★ 42 批见证仍在：退出时 `[SH64] stdin fifo total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              ms is not None and int(ms.group(1)) >= len(TYPED), (ms.group(0) if ms else "（缺）"))

        # ⑤ 日志卫生
        log_all = slog()
        for needle in FORBIDDEN:
            check("全程不得出现 %s" % needle, needle not in log_all, "")
        check("系统还活着（qemu 进程还在，不是 PANIC 后复位）", proc.poll() is None,
              "qemu rc=%s" % proc.poll())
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
            print("[shnomail] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
