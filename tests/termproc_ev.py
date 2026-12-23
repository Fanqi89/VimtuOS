#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/termproc_ev.py - ★ 第四十五批（/proc/vimtu/* 只读合成面第一刀：hw / display / audio / state）

被验收的事（一句话）：/proc/vimtu/* 只读合成面新增 4 个文件（零新 ABI 号、零新表、零写路径）——
`/proc/vimtu/hw`、`/proc/vimtu/display`、`/proc/vimtu/audio`、`/proc/vimtu/state`——
由 kernel/syscall64.cpp 的 lx64_proc_open64() 合成、kernel/vimtufiles64.cpp 的
vimtu_hw64 / vimtu_display64 / vimtu_audio64 / vimtu_state64 渲染；ring-3 的 shell `cat`
（Linux open(2)/read(0)/close(3) -> lx64 proc 合成层）能逐字节读回。

**单变量反向对照开关** = `kernel/termproc64.h` 的 `#define TERM_PROC64_CHANNEL 1|0`
（`scratch/termproc_line.py on|off` 只改这一行、幂等；**内核开关，改完需重建内核** `bash build64.sh`）：
  --expect on  ：四个文件都能被 ring-3 打开（裸串口 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`，
                 1 <= bytes <= 512）+ shell 输出整行内容形状正确 + 无 `[FD64] open FAILED path=/proc/vimtu/<name>`。
  --expect off ：只撤本批 4 个名字 -> -9999 -> VFS -2 ENOENT：
                 shell 输出 `cat: cannot open /proc/vimtu/<name>` 逐字节 + 裸串口无
                 `[LX64] proc open /proc/vimtu/<name>` + 有 `[FD64] open FAILED path=/proc/vimtu/<name> rc=2`。

两侧都查（判据强度不因反向态放宽）：`[GUI64] ready` / 开终端 `[APP] term opened` / `[SH64] launch
path=/bin/shell.bin size=<shell_sz>` / banner / `sh64:/$ ` 提示符 / 终端窗几何 app=3 / 像素差 > 300 /
`[SH64] stdin fd0` · `stdin fifo` · `stdout fd1` · `nomail` 四条既有见证仍在 / `exit` 后 total 见证 >= 敲的字节数 /
11 条 FORBIDDEN / shell 会话窗口内 `[SYSCALL] insn nr=1 ` 0 行（41 批有意判据，不补回）/ 串口行原子性 0 行。

用法：py -3 tests\\termproc_ev.py --expect on|off [--keep] [--qemu PATH] [--timeout 200]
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

# 本批 4 个只读合成文件（顺序 = 敲 cat 的顺序）
FILES = ["hw", "display", "audio", "state"]

# 本测试会敲进 shell 的字节（total 见证必须 >= 它）
TYPED = "".join("cat /proc/vimtu/%s\n" % f for f in FILES) + "exit\n"


def is_hw(t):
    if not t or not t.startswith("hw magic=1 ") or t.count("\n") != 1 or not t.endswith("\n"):
        return False
    for k in (" vendor=", " brand=", " cores=", " hv=", " pci=", " scanned=",
              " ide=", " storage=", " net=", " vga=", " disks="):
        if k not in t:
            return False
    return True


def is_display(t):
    if not t or not t.startswith("display w=") or t.count("\n") != 1 or not t.endswith("\n"):
        return False
    for k in (" h=", " bpp=", " mode_num=", " modes=", " refresh=", " src=",
              " edid=", " match=", " init=", " fb="):
        if k not in t:
            return False
    return True


def is_audio(t):
    # QEMU 默认机无 HDA 控制器 -> found=0；有控制器时必须是完整的 found=1 行形状
    if t == "audio found=0\n":
        return True
    if not t.startswith("audio found=1 ") or t.count("\n") != 1 or not t.endswith("\n"):
        return False
    for k in (" ready=", " codecs=", " loc=", " vol=", " mute=", " outs=", " sel=",
              " runs=", " bytes="):
        if k not in t:
            return False
    return True


def is_state(t):
    return re.match(r"^state=[A-Z?]+ gen=\d+ modules=\d+ failed=\d+ health=(UP|DEGRADED|DOWN)\n$",
                    t or "") is not None


SHAPE = {
    "hw": is_hw,
    "display": is_display,
    "audio": is_audio,
    "state": is_state,
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--expect", required=True, choices=["on", "off"])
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

    print("=== 第四十五批：/proc/vimtu/{hw,display,audio,state} 只读合成面第一刀（expect=%s）===" % args.expect)

    if not os.path.exists(S.SHELL_BIN) or not os.path.exists(S.SYSTEM_IMG):
        sys.stderr.write("缺少 build64/shell.bin 或 build64/system.img（先跑 bash build64.sh）\n")
        return 2
    fx = S.prepare_fixture()
    if not fx:
        sys.stderr.write("造夹具盘失败（prepare_fixture）\n")
        return 2
    img, shell_bytes = fx
    shell_sz = len(shell_bytes)
    print("[termproc] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64\n")
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_termproc_")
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
            """等 prefix（提示符+回显+命令头）之后出现下一个提示符，返回两者之间的字节（= 这次命令的输出区）。"""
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
        check("shell banner 经 fd 1 前端口到串口", wait_mark("VimtuOS ring3 shell (sh64)", 30), "")
        check("等 shell 提示符（sh64:/$ ）出现（之后才敲键：键盘属 shell）", wait_stream("sh64:/$ ", 30), "")

        geom = None
        for mm in GEOM_RE.finditer(slog()):
            geom = tuple(int(g) for g in mm.groups())
        check("拿到终端窗口几何（[UI] win geom … app=3，像素判据的裁剪区）", geom is not None,
              ("x=%d y=%d w=%d h=%d" % geom[:4]) if geom else "（无打点）")

        before_ppm = os.path.join(tmp, "in_before.ppm")
        shot_b = gd.shot(mon, before_ppm)
        check("截图敲键之前（screendump -> P6 PPM）", shot_b is not None, before_ppm)

        # ① 4 个 /proc/vimtu/* 只读合成文件：ring-3 shell `cat` 逐字节 + 裸串口 [LX64] proc open / [FD64] open FAILED
        for name in FILES:
            p = "/proc/vimtu/" + name
            S.type_line(mon, "cat " + p)
            region = wait_listing("sh64:/$ cat " + p + "\n", 30)
            check("敲 `cat %s` -> 有回显 + 输出区（不含下一个提示符）" % p, region is not None,
                  "got %r" % ((region or "")[:120],))
            if args.expect == "on":
                check("★ on：`%s` 输出整行形状正确（%s）" % (p, name), SHAPE[name](region),
                      "got %r" % ((region or "")[:160],))
                lm = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p), slog())
                check("★ on：裸串口有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p,
                      lm is not None and 1 <= int(lm.group(2)) <= 512, (lm.group(0) if lm else "（缺）"))
                check("on：无 `[FD64] open FAILED path=%s`" % p,
                      ("[FD64] open FAILED path=%s " % p) not in slog(), "")
            else:
                check("★ off：`%s` 走回 VFS -> `cat: cannot open %s` 逐字节" % (p, p),
                      region == ("cat: cannot open " + p + "\n"), "got %r" % (region,))
                check("★ off：裸串口无 `[LX64] proc open %s`（本批 4 个名字被撤）" % p,
                      ("[LX64] proc open %s " % p) not in slog(), "")
                check("off：落到 VFS 并如实失败 `[FD64] open FAILED path=%s rc=2`" % p,
                      ("[FD64] open FAILED path=" + p + " rc=2") in slog(), "")
            if name == "state" and args.expect == "on":
                check("★ on：`/proc/vimtu/state` 里状态为 RUNNING（桌面就绪后）",
                      isinstance(region, str) and "state=RUNNING" in region, "got %r" % ((region or "")[:80],))

        # ② 像素：敲键前后两帧在**终端窗口矩形内**的差异（输出真的画上屏了）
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

        # ③ 既有见证（39–43 批五刀，一字不动）
        check("40 批见证仍在：`[SH64] stdin fd0 pid=<p> bytes=<n>` 出现",
              "[SH64] stdin fd0 pid=" in slog(), "")
        check("42 批见证仍在：`[SH64] stdin fifo pid=<p> bytes=<n>` 出现（直取会话 FIFO）",
              "[SH64] stdin fifo pid=" in slog(), "")
        check("41 批见证仍在：`[SH64] stdout fd1 pid=<p> bytes=<n>` 出现（fd 1 直通）",
              "[SH64] stdout fd1 pid=" in slog(), "")
        check("43 批见证仍在：`[SH64] nomail pid=<p>` 出现（无邮箱态 shell 会话）",
              "[SH64] nomail pid=" in slog(), "")

        # ④ 退出：既有总量见证（>= 本次敲进去的字节数）
        S.type_line(mon, "exit")
        check("`exit` 结束 shell（[SH64] exit pid=<p> code=0）", wait_mark("[SH64] exit pid=", 30), "")
        wait_mark("[SH64] stdin fd0 total=", 15)
        mf = re.search(r"\[SH64\] stdin fd0 total=(\d+)", slog())
        check("40 批见证仍在：退出时 `[SH64] stdin fd0 total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              mf is not None and int(mf.group(1)) >= len(TYPED), (mf.group(0) if mf else "（缺）"))
        ms = re.search(r"\[SH64\] stdin fifo total=(\d+)", slog())
        check("42 批见证仍在：退出时 `[SH64] stdin fifo total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              ms is not None and int(ms.group(1)) >= len(TYPED), (ms.group(0) if ms else "（缺）"))
        mn = re.search(r"\[SH64\] nomail total=(\d+)", slog())
        check("43 批见证仍在：退出时 `[SH64] nomail total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              mn is not None and int(mn.group(1)) >= len(TYPED), (mn.group(0) if mn else "（缺）"))

        # ⑤ 日志卫生
        log_all = slog()
        for needle in FORBIDDEN:
            check("全程不得出现 %s" % needle, needle not in log_all, "")
        check("系统还活着（qemu 进程还在，不是 PANIC 后复位）", proc.poll() is None,
              "qemu rc=%s" % proc.poll())
        _sh_at = log_all.find("[SH64] launch path=/bin/shell.bin")
        _win = log_all[_sh_at:] if _sh_at >= 0 else ""
        check("shell 会话窗口内不得出现 `[SYSCALL] insn nr=1 `（41 批有意判据：write(1) trace 0 行，不补回）",
              bool(_win) and ("[SYSCALL] insn nr=1 " not in _win), "")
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
            print("[termproc] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
