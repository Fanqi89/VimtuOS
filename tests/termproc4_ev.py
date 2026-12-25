#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/termproc4_ev.py - ★ 第四十八批（/proc/vimtu/* 只读合成面第四刀 / 收束刀：逐行族二 syslog<i> / dmesg<i>）

被验收的事（一句话）：/proc/vimtu/* 只读合成面补齐最后 2 个动态环日志逐行族（按 i 索引，同 proc<i> 先例；
零新 ABI 号、零新表、零写路径、无分配、无新增日志、单文件 <= 512 B）：
  /proc/vimtu/syslog<i>  sysstate ring log 第 i 行（i=0 最新；i=0..sys64_log_count64()-1，<=64）：
                         syslog i=<n> lines=<cnt> text=<第 i 行，ASCII 净化>
  /proc/vimtu/dmesg<i>   启动控制台 dmesg 第 i 行（i=0 最旧；i=0..con64_dmesg_count64()-1，动态 <=~979）：
                         dmesg i=<n> text=<con64_dmesg_text64 行（含时间戳），ASCII 净化>
由 kernel/syscall64.cpp 的 lx64_proc_open64() + lx64_proc_fam_index64() 合成、kernel/vimtufiles64.cpp 的
vimtu_syslogline64 / vimtu_dmesgline64 渲染；ring-3 的 shell `cat`（Linux open(2)/read(0)/close(3)
-> lx64 proc 合成层）能逐字节读回。越界下标（解析有效但表里没有，如 syslog64 / dmesg999）返回 0 字节空文件（同 proc<i> 空槽语义）。

**单变量反向对照开关** = `kernel/termproc4.h` 的 `#define TERM_PROC64_CHANNEL4 1|0`
（`scratch/termproc4_line.py on|off` 只改这一行、幂等；**内核开关，改完需重建内核** `bash build64.sh`）：
  --expect on  ：syslog0/syslog63/dmesg0/dmesg10 都能被 ring-3 打开（裸串口
                 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`，1 <= bytes <= 512）+
                 shell 输出整行形状逐字段（含 i=<文件名下标>；因行内含 [SYS64]/[TASK64]/[LM64] 等内核标签片段，
                 该行从裸串口取完整输出校验，shell_stream() 会把方括号标签片段当内核行剥掉）+
                 无 `[FD64] open FAILED path=/proc/vimtu/<name>`；
                 syslog64 / dmesg999 越界行 -> `[LX64] proc open ... bytes=0` 且 shell 输出为空。
  --expect off ：只撤本批 2 个前缀族 -> -9999 -> VFS -2 ENOENT：
                 shell 输出 `cat: cannot open /proc/vimtu/<name>` 逐字节 + 裸串口无
                 `[LX64] proc open /proc/vimtu/<name>` + 有 `[FD64] open FAILED path=/proc/vimtu/<name> rc=2`；
                 同时复核 45 批 `/proc/vimtu/display`、46 批 `/proc/vimtu/users`、47 批 `/proc/vimtu/disp0` 仍在且能读
                 （精确名 `syslog`/`dmesg` 单行摘要亦不在本开关里，一字不动）。

两侧都查（判据强度不因反向态放宽）：`[GUI64] ready` / 开终端 `[APP] term opened` / `[SH64] launch
path=/bin/shell.bin size=<shell_sz>` / banner / `sh64:/$ ` 提示符 / 终端窗几何 app=3 / 像素差 > 300 /
45/46/47 批复核 / `[SH64] stdin fd0` · `stdin fifo` · `stdout fd1` · `nomail` 四条既有见证仍在 /
`exit` 后三条 total >= 敲的字节数 / 11 条 FORBIDDEN / shell 会话窗口内 `[SYSCALL] insn nr=1 ` 0 行（41 批有意判据，不补回）/
串口行原子性 0 行。

用法：py -3 tests\\termproc4_ev.py --expect on|off [--keep] [--qemu PATH] [--timeout 200]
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

import sh64_test as S                # noqa: E402
import ghost_drag_ev as gd           # noqa: E402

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

GEOM_RE = re.compile(r"\[UI\] win geom tag=\S+ title=.*? app=3 x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) "
                     r"client=(\d+)x(\d+)")

# 本批 2 个逐行族的有效行（QEMU 夹具下：syslog ring 满 64 -> syslog0..syslog63；dmesg lines ~160 -> dmesg0..dmesg10 均在）
FILES = ["syslog0", "syslog63", "dmesg0", "dmesg10"]

# 越界行探针（解析有效但表里没有 -> 0 字节空文件；同 proc<i> 空槽语义）
PROBES = ["syslog64", "dmesg999"]

# 45 / 46 / 47 批复核（只撤本批 2 个前缀族）
RECHECKS = {"display": "display w=", "users": "users count=", "disp0": "disp i=0 "}

TYPED = ("".join("cat /proc/vimtu/%s" % f + NL for f in FILES)
         + "".join("cat /proc/vimtu/%s" % f + NL for f in PROBES)
         + "".join("cat /proc/vimtu/%s" % f + NL for f in RECHECKS)
         + "exit" + NL)


def one_line(t):
    return bool(t) and t.count(NL) == 1 and t.endswith(NL)


def shape_ok(name, t):
    if not one_line(t):
        return False
    if name.startswith("syslog"):
        i = int(name[6:])
        return re.match(r"^syslog i=%d lines=\d+ text=[ -~]+$" % i, t[:-1]) is not None
    if name.startswith("dmesg"):
        i = int(name[5:])
        return re.match(r"^dmesg i=%d text=[ -~]+$" % i, t[:-1]) is not None
    return False


def raw_row(slog_text, name):
    """syslog<i>/dmesg<i> 输出行内含 [TAG] 片段（shell_stream 会剥掉）-> 从裸串口整行取。"""
    if name.startswith("syslog"):
        i = int(name[6:])
        m = re.search(r"(?:^|\n)(syslog i=%d lines=\d+ text=[^\n]+)\n" % i, slog_text)
    elif name.startswith("dmesg"):
        i = int(name[5:])
        m = re.search(r"(?:^|\n)(dmesg i=%d text=[^\n]+)\n" % i, slog_text)
    else:
        return None
    return m.group(1) if m else None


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

    print("=== 第四十八批：/proc/vimtu/{syslog<i>,dmesg<i>} 只读合成面第四刀 / 收束刀（逐行族二，expect=%s）==="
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
    print("[termproc4] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64" + NL)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_termproc4_")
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

        # ① 2 个逐行族的 4 个有效行
        for name in FILES:
            p = "/proc/vimtu/" + name
            S.type_line(mon, "cat " + p)
            region = wait_listing("sh64:/$ cat " + p + NL, 30)
            check("敲 `cat %s` -> 有回显 + 输出区（不含下一个提示符）" % p, region is not None,
                  "got %r" % ((region or "")[:120],))
            if args.expect == "on":
                row = raw_row(slog(), name)
                check("★ on：`%s` 输出整行形状正确（%s，含 i 与文件名下标一致）" % (p, name),
                      row is not None and shape_ok(name, row + NL),
                      "got %r" % ((row or "（缺）")[:210],))
                lm = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p), slog())
                check("★ on：裸串口有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p,
                      lm is not None and 1 <= int(lm.group(2)) <= 512,
                      (lm.group(0) if lm else "（缺）"))
                check("on：无 `[FD64] open FAILED path=%s`" % p,
                      ("[FD64] open FAILED path=%s " % p) not in slog(), "")
            else:
                check("★ off：`%s` 走回 VFS -> `cat: cannot open %s` 逐字节" % (p, p),
                      region == ("cat: cannot open " + p + NL), "got %r" % (region,))
                check("★ off：裸串口无 `[LX64] proc open %s`（本批 2 个前缀族被撤）" % p,
                      ("[LX64] proc open %s " % p) not in slog(), "")
                check("off：落到 VFS 并如实失败 `[FD64] open FAILED path=%s rc=2`" % p,
                      ("[FD64] open FAILED path=" + p + " rc=2") in slog(), "")

        # ② 越界行探针：syslog64（ring 满 64 -> 0..63）/ dmesg999（count ~160 < 999）
        for name in PROBES:
            p = "/proc/vimtu/" + name
            S.type_line(mon, "cat " + p)
            region = wait_listing("sh64:/$ cat " + p + NL, 30)
            check("敲 `cat %s` -> 有回显 + 输出区（不含下一个提示符）" % p, region is not None,
                  "got %r" % ((region or "")[:120],))
            if args.expect == "on":
                check("★ on：越界行 `%s` shell 输出为空（0 字节文件）" % p, region == "",
                      "got %r" % (region,))
                lm = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p), slog())
                check("★ on：裸串口 `[LX64] proc open %s fd=<n> bytes=0`（空槽语义）" % p,
                      lm is not None and int(lm.group(2)) == 0, (lm.group(0) if lm else "（缺）"))
                check("on：无 `[FD64] open FAILED path=%s`" % p,
                      ("[FD64] open FAILED path=%s " % p) not in slog(), "")
            else:
                check("★ off：`%s` 走回 VFS -> `cat: cannot open %s` 逐字节" % (p, p),
                      region == ("cat: cannot open " + p + NL), "got %r" % (region,))
                check("★ off：裸串口无 `[LX64] proc open %s`（本批 2 个前缀族被撤）" % p,
                      ("[LX64] proc open %s " % p) not in slog(), "")
                check("off：落到 VFS 并如实失败 `[FD64] open FAILED path=%s rc=2`" % p,
                      ("[FD64] open FAILED path=" + p + " rc=2") in slog(), "")

        # ③ 单变量复核：45 批 display / 46 批 users / 47 批 disp0 两态都必须在
        for name, expected in RECHECKS.items():
            p = "/proc/vimtu/" + name
            S.type_line(mon, "cat " + p)
            r = wait_listing("sh64:/$ cat " + p + NL, 30)
            check("前批复核：`cat %s` 仍以 `%s` 开头（on/off 两态都在）" % (p, expected),
                  r is not None and r.startswith(expected), "got %r" % ((r or "")[:110],))
            lm = re.search(r"\[LX64\] proc open %s fd=(\d+) bytes=(\d+)" % re.escape(p), slog())
            check("前批复核：裸串口仍有 `[LX64] proc open %s fd=<n> bytes=<n>` 且 1 <= bytes <= 512" % p,
                  lm is not None and 1 <= int(lm.group(2)) <= 512, (lm.group(0) if lm else "（缺）"))

        # ④ 像素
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

        # ⑥ 退出：既有总量见证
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
            print("[termproc4] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
