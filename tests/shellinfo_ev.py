#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/shellinfo_ev.py - ★ 第四十九批（terminal64 本体切片 1/4：命令表 · 只读系统信息组外置到 ring-3 shell）

被验收的事（一句话）：`terminal64 本体` 按切片推进的第一刀 —— 把内核终端命令表里 **12 条只读系统信息命令**
（15 个名字：`hw`/`hwinfo` · `disp`/`display` · `lspci`/`pci` · `audio` · `state` · `session` · `update` ·
`store` · `preload` · `users` · `syslog` · `dmesg`）在 **ring-3 shell `/bin/shell.bin`** 这一侧落地：
数据源 = 第四十五~四十八批封版的 `/proc/vimtu/*` 只读合成面（Linux `open(2)`/`read(0)`/`close(3)` ->
`lx64_proc_open64` 合成层；零新 ABI、零新表、零写路径），输出 = 合成文件整行原样（与 `cat /proc/vimtu/<name>`
逐字节一致）；`lspci`/`pci` 逐行族走 `pci0..pciN`（越界行 0 字节 = 结束，同 `proc<i>` 空槽语义）。
ring-3 侧分派用**数据表**（对照内核 `terminal64 shell_exec` 的 if/else 串）。

**单变量反向对照开关** = `user/shell/sh64.h` 的 `#define SH64INFO_64 1|0`
（`scratch/shinfo_line.py on|off` 只改这一行、幂等；**纯用户态开关**，改完 `bash user/shell/build_shell.sh`，
不必重建内核）：
  --expect on  ：15 个名字都是 ring-3 shell 内置命令 —— 输出整行形状逐字段（单行：hw/display/audio/state/
                 session/update/store/preload/users/dmesg；syslog 因行内含 [SYS64] 标签片段从裸串口取整行；
                 lspci/pci = 6 行 pci i=0..5 逐字段）；裸串口有 `[LX64] proc open /proc/vimtu/... fd=<n> bytes=<n>`；
                 `/proc/vimtu/hw` 的 `[LX64] proc open` 计数 = 3（hw + hwinfo + 复核 cat）；
  --expect off ：只撤 `SH64INFO_64` —— 15 个名字都不是内置命令：shell 输出
                 `run: no such program: /<name>` 逐字节 + 裸串口无对应 `[LX64] proc open`；
                 `/proc/vimtu/hw` 的 `[LX64] proc open` 计数 = 1（只剩复核 `cat /proc/vimtu/hw`；
                 证明只撤了本批那一处、只读合成面一字未动）。

两侧都查（判据强度不因反向态放宽）：`[GUI64] ready` / 开终端 `[APP] term opened` / `[SH64] launch
path=/bin/shell.bin size=<shell_sz>` / banner / `sh64:/$ ` 提示符 / 终端窗几何 app=3 / 像素差 > 300 /
复核 `cat /proc/vimtu/hw` 两态都在（`hw magic=1 `）/ `[SH64] stdin fd0` · `stdin fifo` · `stdout fd1` ·
`nomail` 四条既有见证仍在 / `exit` 后三条 total >= 本次敲的字节数 / 11 条 FORBIDDEN / shell 会话窗口内
`[SYSCALL] insn nr=1 ` 0 行（41 批有意判据，不补回）/ 串口行原子性 0 行。

用法：py -3 tests\\shellinfo_ev.py --expect on|off [--keep] [--qemu PATH] [--timeout 200]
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

# 12 条只读信息命令（主名）+ 3 个别名
CMDS = ["hw", "display", "lspci", "audio", "state", "session", "update", "store", "preload",
        "users", "syslog", "dmesg"]
ALIASES = [("hwinfo", "hw"), ("disp", "display"), ("pci", "lspci")]

# 本测试会敲的字节（退出时 total 见证必须 >= 它）
TYPED = ("".join(c + NL for c in CMDS)
         + "".join(a + NL for a, _p in ALIASES)
         + "cat /proc/vimtu/hw" + NL + "exit" + NL)

RE_SHAPES = {
    "hw": re.compile(r"^hw magic=1 vendor=\S+ brand=.+ cores=\d+ hv=\S+ pci=\d+ scanned=\d+ "
                     r"ide=\d+ storage=\d+ net=\d+(?: [a-z]+=\S+)* ?$"),
    "display": re.compile(r"^display w=\d+ h=\d+ bpp=\d+ mode_num=\d+ modes=\d+ refresh=[\d.]+ "
                          r"src=\S+ edid=\d+ match=\d+ init=\d+ fb=\d+$"),
    "audio": re.compile(r"^audio found=(0|1 .+)$"),
    "state": re.compile(r"^state=[A-Z?]+ gen=\d+ modules=\d+ failed=\d+ health=(UP|DEGRADED|DOWN)$"),
    "session": re.compile(r"^session policy=\S+ apps=\d+ open=\d+ resets=\d+ last=\S+$"),
    "update": re.compile(r"^update version=\S+ applied=\S+ carrier=\S+ slot=\S+ store_gen=\d+ "
                         r"pending=\S+ done=\S+$"),
    "store": re.compile(r"^store keys=\d+ slot=\S+ carrier=\S+ gen=\d+ max=\d+$"),
    "preload": re.compile(r"^preload (ready=0|runs=\d+ .+)$"),
    "users": re.compile(r"^users count=\d+ normal=\d+ session=\S+ euid=\d+ gui=\S+ last=\S+$"),
    "dmesg": re.compile(r"^dmesg lines=\d+ ring=\d+ text_max=\d+ buffered=\d+ head=\d+ "
                        r"dropped=\d+ trunc=\d+ init=\d+$"),
}
RE_SYSLOG_RAW = re.compile(r"^syslog lines=\d+ ring=\d+ last=\[SYS64\][^\n]*$")
RE_PCI = re.compile(r"^pci i=(\d+) bus=\d+ dev=\d+ fn=\d+ vendor=0x[0-9a-f]+ device=0x[0-9a-f]+ "
                    r"class=\d+ subclass=\d+ rev=\d+$")


def shape_ok(name, region):
    """on 态：region（回显与下一个提示符之间的字节）整段形状逐字段。"""
    if name == "lspci":
        if not region or not region.endswith(NL):
            return False
        lines = region[:-1].split(NL)
        if len(lines) != 6:
            return False
        for k, ln in enumerate(lines):
            m = RE_PCI.match(ln)
            if not m or int(m.group(1)) != k:
                return False
        return lines[0].startswith("pci i=0 bus=0 dev=0 fn=0 vendor=0x8086 device=0x1237 ")
    if name == "syslog":
        return False                                  # syslog 走裸串口（行内含 [SYS64] 标签片段）
    rx = RE_SHAPES.get(name)
    if rx is None or not region or not region.endswith(NL) or region.count(NL) != 1:
        return False
    return rx.match(region[:-1]) is not None


def raw_syslog(txt):
    m = re.search(r"(?:^|\n)(syslog lines=\d+ ring=\d+ last=\[SYS64\][^\n]*)\n", txt)
    return m.group(1) if m else None


def err_line(name):
    return "run: no such program: /" + name + NL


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

    print("=== 第四十九批：terminal64 本体切片 1/4（命令表 · 只读系统信息组外置到 ring-3 shell，expect=%s）==="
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
    print("[shellinfo] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64" + NL)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_shellinfo_")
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

        # ① 12 条只读信息命令（主名）
        regions = {}
        for name in CMDS:
            S.type_line(mon, name)
            region = wait_listing("sh64:/$ " + name + NL, 30)
            regions[name] = region
            check("敲 `%s` -> 有回显 + 输出区（不含下一个提示符）" % name, region is not None,
                  "got %r" % ((region or "")[:140],))
            if args.expect == "on":
                if name == "syslog":
                    row = raw_syslog(slog())
                    check("★ on：`syslog` 输出整行形状正确（裸串口取整行：syslog lines=… ring=… last=[SYS64]…）",
                          row is not None and RE_SYSLOG_RAW.match(row) is not None,
                          "got %r" % ((row or "（缺）")[:210],))
                elif name == "lspci":
                    check("★ on：`lspci` 输出 6 行 `pci i=<0..5> bus=… vendor=0x… device=0x… class=…` 逐字段",
                          shape_ok("lspci", region), "got %r" % ((region or "")[:210],))
                else:
                    check("★ on：`%s` 输出整行形状正确（/proc/vimtu 合成面整行原样）" % name,
                          shape_ok(name, region), "got %r" % ((region or "")[:210],))
            else:
                check("★ off：`%s` 不是内置命令 -> `run: no such program: /%s` 逐字节" % (name, name),
                      region == err_line(name), "got %r" % (region,))

        # ② 3 个别名：输出与主名逐字节一致（on）/ 同样如实失败（off）
        for al, pri in ALIASES:
            S.type_line(mon, al)
            region = wait_listing("sh64:/$ " + al + NL, 30)
            check("敲 `%s` -> 有回显 + 输出区（别名 -> %s）" % (al, pri), region is not None,
                  "got %r" % ((region or "")[:140],))
            if args.expect == "on":
                if pri == "lspci":
                    check("★ on：`%s`（别名 lspci）输出 6 行 pci<i> 逐字段" % al,
                          shape_ok("lspci", region), "got %r" % ((region or "")[:210],))
                else:
                    check("★ on：`%s`（别名 %s）输出与主名逐字节一致" % (al, pri),
                          region is not None and region == regions.get(pri),
                          "got %r" % ((region or "")[:160],))
            else:
                check("★ off：`%s` 不是内置命令 -> `run: no such program: /%s` 逐字节" % (al, al),
                      region == err_line(al), "got %r" % (region,))

        # ③ 单变量复核：只读合成面一字未动 —— `cat /proc/vimtu/hw` 两态都在
        S.type_line(mon, "cat /proc/vimtu/hw")
        rcat = wait_listing("sh64:/$ cat /proc/vimtu/hw" + NL, 30)
        check("前批复核：`cat /proc/vimtu/hw` 仍以 `hw magic=1 ` 开头（on/off 两态都在）",
              rcat is not None and rcat.startswith("hw magic=1 "), "got %r" % ((rcat or "")[:120],))
        n_open_hw = len(re.findall(r"\[LX64\] proc open /proc/vimtu/hw fd=\d+ bytes=\d+", slog()))
        if args.expect == "on":
            check("★ on：裸串口 `[LX64] proc open /proc/vimtu/hw` 计数 = 3（hw + hwinfo + 复核 cat）",
                  n_open_hw == 3, "count=%d" % n_open_hw)
        else:
            check("★ off：裸串口 `[LX64] proc open /proc/vimtu/hw` 计数 = 1（只剩复核 cat；只撤本批那一处）",
                  n_open_hw == 1, "count=%d" % n_open_hw)
        if args.expect == "off":
            check("★ off：裸串口无 `[LX64] proc open /proc/vimtu/pci`（lspci/pci 内置被撤后没人开逐行族）",
                  ("[LX64] proc open /proc/vimtu/pci" not in slog()), "")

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
            print("[shellinfo] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
