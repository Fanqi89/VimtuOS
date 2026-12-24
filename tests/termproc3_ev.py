#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/termproc3_ev.py - ★ 第四十七批（/proc/vimtu/* 只读合成面第三刀：逐行族一 disp<i> / pci<i> / mod<i>）

被验收的事（一句话）：/proc/vimtu/* 只读合成面新增 3 个**逐行族**（按 i 索引，同 proc<i> 先例；零新 ABI 号、
零新表、零写路径、无分配、无新增日志、单文件 <= 512 B）：
  /proc/vimtu/disp<i>  显示模式表第 i 行（i=0..mode_count-1，<=16）：disp i=<n> mode=0x<hex> w=<n> h=<n> bpp=<n>
  /proc/vimtu/pci<i>   PCI 设备表第 i 行（i=0..pci.count-1，<=32）：pci i=<n> bus=<n> dev=<n> fn=<n> vendor=0x<hex> device=0x<hex> class=<n> subclass=<n> rev=<n>
  /proc/vimtu/mod<i>   sysstate 模块表第 i 行（i=0..module_count-1）：mod i=<n> name=<name> state=<STATE> health=<UP|DEGRADED|unknown|DOWN>
由 kernel/syscall64.cpp 的 lx64_proc_open64() + lx64_proc_fam_index64() 合成、kernel/vimtufiles64.cpp 的
vimtu_disp64 / vimtu_pci64 / vimtu_mod64 渲染；ring-3 的 shell `cat`（Linux open(2)/read(0)/close(3)
-> lx64 proc 合成层）能逐字节读回。越界下标（解析有效但表里没有，如 disp16）返回 0 字节空文件（同 proc<i> 空槽语义）。

**单变量反向对照开关** = `kernel/termproc3.h` 的 `#define TERM_PROC64_CHANNEL3 1|0`
（`scratch/termproc3_line.py on|off` 只改这一行、幂等；**内核开关，改完需重建内核** `bash build64.sh`）：
  --expect on  ：disp0/disp15/pci0/pci5/mod0/mod20 都能被 ring-3 打开（裸串口
                 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`，1 <= bytes <= 512）+
                 shell 输出整行形状逐字段（含 i=<文件名下标>）+ 无 `[FD64] open FAILED path=/proc/vimtu/<name>`；
                 disp16 越界行 -> `[LX64] proc open /proc/vimtu/disp16 fd=<n> bytes=0` 且 shell 输出为空。
  --expect off ：只撤本批 3 个前缀族 -> -9999 -> VFS -2 ENOENT：
                 shell 输出 `cat: cannot open /proc/vimtu/<name>` 逐字节 + 裸串口无
                 `[LX64] proc open /proc/vimtu/<name>` + 有 `[FD64] open FAILED path=/proc/vimtu/<name> rc=2`；
                 同时复核第四十五批 `/proc/vimtu/display` 与第四十六批 `/proc/vimtu/users` 仍在且能读。

两侧都查（判据强度不因反向态放宽）：`[GUI64] ready` / 开终端 `[APP] term opened` / `[SH64] launch
path=/bin/shell.bin size=<shell_sz>` / banner / `sh64:/$ ` 提示符 / 终端窗几何 app=3 / 像素差 > 300 /
45 批 `display` + 46 批 `users` 复核 / `[SH64] stdin fd0` · `stdin fifo` · `stdout fd1` · `nomail` 四条既有见证仍在 /
`exit` 后三条 total >= 敲的字节数 / 11 条 FORBIDDEN / shell 会话窗口内 `[SYSCALL] insn nr=1 ` 0 行（41 批有意判据，不补回）/
串口行原子性 0 行。

用法：py -3 tests\\termproc3_ev.py --expect on|off [--keep] [--qemu PATH] [--timeout 200]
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

NL = chr(10)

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

# 本批 3 个逐行族的有效行（QEMU 夹具下：display modes=16 -> disp0..disp15；pci count=6 -> pci0..pci5；
# sysstate modules=21 -> mod0..mod20）
FILES = ["disp0", "disp15", "pci0", "pci5", "mod0", "mod20"]

# 越界行探针（解析有效但表里没有 -> 0 字节空文件；同 proc<i> 空槽语义）
PROBE = "disp16"

# 45 / 46 批复核（只撤本批 3 个前缀族，不牵连 45/46 的 11 个文件）
RECHECKS = ["display", "users"]

# 本测试会敲进 shell 的字节（total 见证必须 >= 它）
TYPED = ("".join("cat /proc/vimtu/%s" % f + NL for f in FILES)
         + "cat /proc/vimtu/%s" % PROBE + NL
         + "".join("cat /proc/vimtu/%s" % f + NL for f in RECHECKS)
         + "exit" + NL)


def one_line(t):
    return bool(t) and t.count(NL) == 1 and t.endswith(NL)


def is_disp(t, i):
    if not one_line(t):
        return False
    return re.match(r"^disp i=%d mode=0x[0-9a-f]+ w=\d+ h=\d+ bpp=\d+$" % i, t[:-1]) is not None


def is_pci(t, i):
    if not one_line(t):
        return False
    return re.match(r"^pci i=%d bus=\d+ dev=\d+ fn=\d+ vendor=0x[0-9a-f]+ device=0x[0-9a-f]+ "
                    r"class=\d+ subclass=\d+ rev=\d+$" % i, t[:-1]) is not None


def is_mod(t, i):
    if not one_line(t):
        return False
    return re.match(r"^mod i=%d name=\S+ state=[A-Z?]+ health=(UP|DEGRADED|unknown|DOWN)$" % i,
                    t[:-1]) is not None


def shape_ok(name, t):
    if name.startswith("disp"):
        return is_disp(t, int(name[4:]))
    if name.startswith("pci"):
        return is_pci(t, int(name[3:]))
    if name.startswith("mod"):
        return is_mod(t, int(name[3:]))
    return False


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

    print("=== 第四十七批：/proc/vimtu/{disp<i>,pci<i>,mod<i>} 只读合成面第三刀（逐行族一，expect=%s）==="
          % args.expect)

    if not os.path.exists(S.SHELL_BIN) or not os.path.exists(S.SYSTEM_IMG):
        sys.stderr.write("缺少 build64/shell.bin 或 build64/system.img（先跑 bash build64.sh）" + NL)
        return 2
    fx = S.prepare_fixture()
    if not fx:
        sys.stderr.write("造夹具盘失败（prepare_fixture）" + NL)
        return 2
    img, shell_bytes = fx
    shell_sz = len(shell_bytes)
    print("[termproc3] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64" + NL)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_termproc3_")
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

        # ① 3 个逐行族的 6 个有效行：ring-3 shell `cat` 逐字节 + 裸串口 [LX64] proc open / [FD64] open FAILED
        for name in FILES:
            p = "/proc/vimtu/" + name
            S.type_line(mon, "cat " + p)
            region = wait_listing("sh64:/$ cat " + p + NL, 30)
            check("敲 `cat %s` -> 有回显 + 输出区（不含下一个提示符）" % p, region is not None,
                  "got %r" % ((region or "")[:120],))
            if args.expect == "on":
                check("★ on：`%s` 输出整行形状正确（%s，含 i 与文件名下标一致）" % (p, name),
                      shape_ok(name, region), "got %r" % ((region or "")[:200],))
                lm = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p), slog())
                check("★ on：裸串口有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p,
                      lm is not None and 1 <= int(lm.group(2)) <= 512, (lm.group(0) if lm else "（缺）"))
                check("on：无 `[FD64] open FAILED path=%s`" % p,
                      ("[FD64] open FAILED path=%s " % p) not in slog(), "")
            else:
                check("★ off：`%s` 走回 VFS -> `cat: cannot open %s` 逐字节" % (p, p),
                      region == ("cat: cannot open " + p + NL), "got %r" % (region,))
                check("★ off：裸串口无 `[LX64] proc open %s`（本批 3 个前缀族被撤）" % p,
                      ("[LX64] proc open %s " % p) not in slog(), "")
                check("off：落到 VFS 并如实失败 `[FD64] open FAILED path=%s rc=2`" % p,
                      ("[FD64] open FAILED path=" + p + " rc=2") in slog(), "")

        # ② 越界行探针：disp16（表只有 16 行 0..15）-> on: 0 字节空文件（同 proc<i> 空槽语义）；off: ENOENT
        p_pr = "/proc/vimtu/" + PROBE
        S.type_line(mon, "cat " + p_pr)
        pr_region = wait_listing("sh64:/$ cat " + p_pr + NL, 30)
        check("敲 `cat %s` -> 有回显 + 输出区（不含下一个提示符）" % p_pr, pr_region is not None,
              "got %r" % ((pr_region or "")[:120],))
        if args.expect == "on":
            check("★ on：越界行 `%s` shell 输出为空（0 字节文件）" % p_pr, pr_region == "",
                  "got %r" % (pr_region,))
            lpr = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p_pr), slog())
            check("★ on：裸串口 `[LX64] proc open %s fd=<n> bytes=0`（空槽语义）" % p_pr,
                  lpr is not None and int(lpr.group(2)) == 0, (lpr.group(0) if lpr else "（缺）"))
            check("on：无 `[FD64] open FAILED path=%s`" % p_pr,
                  ("[FD64] open FAILED path=%s " % p_pr) not in slog(), "")
        else:
            check("★ off：`%s` 走回 VFS -> `cat: cannot open %s` 逐字节" % (p_pr, p_pr),
                  pr_region == ("cat: cannot open " + p_pr + NL), "got %r" % (pr_region,))
            check("★ off：裸串口无 `[LX64] proc open %s`（本批 3 个前缀族被撤）" % p_pr,
                  ("[LX64] proc open %s " % p_pr) not in slog(), "")
            check("off：落到 VFS 并如实失败 `[FD64] open FAILED path=%s rc=2`" % p_pr,
                  ("[FD64] open FAILED path=" + p_pr + " rc=2") in slog(), "")

        # ③ 单变量复核：45 批 /proc/vimtu/display 与 46 批 /proc/vimtu/users 两态都必须在
        #    （只撤本批 3 个前缀族，45/46 已落文件一字不动）
        p_d = "/proc/vimtu/display"
        S.type_line(mon, "cat " + p_d)
        r_d = wait_listing("sh64:/$ cat " + p_d + NL, 30)
        check("45 批复核：`cat %s` 仍以 `display w=` 开头（on/off 两态都在）" % p_d,
              r_d is not None and r_d.startswith("display w="),
              "got %r" % ((r_d or "")[:100],))
        l_d = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p_d), slog())
        check("45 批复核：裸串口仍有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p_d,
              l_d is not None and 1 <= int(l_d.group(2)) <= 512, (l_d.group(0) if l_d else "（缺）"))

        p_u = "/proc/vimtu/users"
        S.type_line(mon, "cat " + p_u)
        r_u = wait_listing("sh64:/$ cat " + p_u + NL, 30)
        check("46 批复核：`cat %s` 仍以 `users count=` 开头（on/off 两态都在）" % p_u,
              r_u is not None and r_u.startswith("users count="),
              "got %r" % ((r_u or "")[:100],))
        l_u = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p_u), slog())
        check("46 批复核：裸串口仍有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p_u,
              l_u is not None and 1 <= int(l_u.group(2)) <= 512, (l_u.group(0) if l_u else "（缺）"))

        # ④ 像素：敲键前后两帧在**终端窗口矩形内**的差异（输出真的画上屏了）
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

        # ⑤ 既有见证（39–43 批五刀，一字不动）
        check("40 批见证仍在：`[SH64] stdin fd0 pid=<p> bytes=<n>` 出现",
              "[SH64] stdin fd0 pid=" in slog(), "")
        check("42 批见证仍在：`[SH64] stdin fifo pid=<p> bytes=<n>` 出现（直取会话 FIFO）",
              "[SH64] stdin fifo pid=" in slog(), "")
        check("41 批见证仍在：`[SH64] stdout fd1 pid=<p> bytes=<n>` 出现（fd 1 直通）",
              "[SH64] stdout fd1 pid=" in slog(), "")
        check("43 批见证仍在：`[SH64] nomail pid=<p>` 出现（无邮箱态 shell 会话）",
              "[SH64] nomail pid=" in slog(), "")

        # ⑥ 退出：既有总量见证（>= 本次敲进去的字节数）
        S.type_line(mon, "exit")
        check("`exit` 结束 shell（[SH64] exit pid=<p> code=0）", wait_mark("[SH64] exit pid=", 30), "")
        wait_mark("[SH64] stdin fd0 total=", 15)
        wait_mark("[SH64] nomail total=", 15)
        mf = re.search(r"\[SH64\] stdin fd0 total=(\d+)", slog())
        check("40 批见证仍在：退出时 `[SH64] stdin fd0 total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              mf is not None and int(mf.group(1)) >= len(TYPED), (mf.group(0) if mf else "（缺）"))
        ms = re.search(r"\[SH64\] stdin fifo total=(\d+)", slog())
        check("42 批见证仍在：退出时 `[SH64] stdin fifo total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              ms is not None and int(ms.group(1)) >= len(TYPED), (ms.group(0) if ms else "（缺）"))
        mn = re.search(r"\[SH64\] nomail total=(\d+)", slog())
        check("43 批见证仍在：退出时 `[SH64] nomail total=<N>`，N >= 本次敲的 %d 字节" % len(TYPED),
              mn is not None and int(mn.group(1)) >= len(TYPED), (mn.group(0) if mn else "（缺）"))

        # ⑦ 日志卫生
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
            print("[termproc3] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
