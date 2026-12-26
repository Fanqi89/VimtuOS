#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/shelltext_ev.py - ★ 第五十批（terminal64 本体切片 2/4：命令表 · 纯用户态文件/文本组 + 内核侧同名分支退役）

被验收的事（一句话）：`terminal64 本体` 切片 2/4 —— 把内核终端命令表里「纯用户态文件/文本组」这一组
在 **ring-3 shell `/bin/shell.bin`** 这一侧落地（9 个名字），同批把内核侧的**同名分支**退役：

  ring-3 shell（on 态，9 名字）：`ver`/`uname` · `about` · `tree` · `lang`（只读）· `chmod` ·
                                 `chown`/`chgrp` · `umask`
    数据面只用**既有 ABI**（零新 ABI、零新表、零写路径）：
      Linux uname(63) / chmod(90) / chown(92) / umask(95) / stat(4)；int 0x80 37 cfg_read(op=1 lang_zh)；
      ABI 50/51/52（dir_open/dir_read/dir_close，`tree` 逐层枚举）；sh_ticks()（自有 ABI 4，`ver` 的 tick 行）。
  kernel/terminal64.cpp（on 态，同名分支退役 4 条）：`ver`/`uname` · `echo` · `about` · `tree`
    内核终端敲这 4 个 -> `未找到命令：<name>` + 裸串口 `[TERM] cmd <name> fail`（原来是 `[TERM] cmd <name> ok`）。
    ★ 只撤这 4 条 if/else 分支（函数本体保留：共存期兜底）；被既有判据锁住的 chmod/chown/chgrp/umask
      内核分支不动（perm64_test 的 `[TERM] cmd chmod/chown/umask`）；clear/cls 与 lang 写留内核
      （ring-3 无清屏口 / 配置写 = 缺口 #6）；内核 HELP 文本与 ring-3 bi_help 文本一字未改。

**单变量反向对照开关** = `kernel/termcmd2.h` 的 `#define TERM_CMD2_64 1|0`
（`scratch/termcmd2_line.py on|off` 只改这一行、幂等；**内核与 ring-3 shell 共用同一宏** ——
改完要同时重建 shell（`bash user/shell/build_shell.sh`）与内核（`bash build64.sh`））：
  --expect on  ：Stage A 内核终端 4 个名字都是 `[TERM] cmd <name> fail`（分支退役）；
                 Stage B ring-3 shell 9 个名字逐条形状：ver/uname = 3 行（uname 63 字段原样 + arch + tick）；
                 about = 7 行；lang = `lang=zh (gui64_lang_zh=1)` / `lang=en (gui64_lang_zh=0)` + 裸串口
                 `[CFG64] get key=lang_zh val=` 计数 +1；tree = `/:` 起、`tree: entries=N` 收、正文 N 行
                 （目录 `<name>/` / 文件 `<n> bytes`）＋ euid=1000 撞 `/root` 如实 `tree: cannot open /root`
                 （对应内核恰好 1 行 `[DIR64] open FAILED path=/root err=13`）；
                 `echo sh50-file > /tmp/s50.txt` + `cat` 逐字节 `sh50-file\n`；
                 `chmod 640 /tmp/s50.txt` -> `chmod: ok /tmp/s50.txt` + 裸串口
                 `[VFS64] chmod ok path=/tmp/s50.txt mode=0640`；`stat` 报 regular / size=10 / uid=1000 /
                 mode=01a0（`gid:` 那行是 49 批 bi_stat 的既有取位口径，本批范围外、不查）；
                 `chown 1000:1000` / `chgrp 1000` 非 root -> `err=1` + 裸串口
                 `[PERM64] deny op=chown path=/tmp/s50.txt uid=1000 (only root can chown)`；
                 `umask` = `0022` -> `umask 077` 回 `0022 -> 0077` -> 再读 `0077` -> `umask 022` 回 `0077 -> 0022`。
 --expect off ：只撤 `TERM_CMD2_64`（整批回退）—— Stage A 内核 4 个名字原样回来（`[TERM] cmd <name> ok`；
                 ★ `tree` 敲 `tree /tmp`：内核 cmd_tree 的 fd64_norm_path64("/") 本来就拒根目录，裸 `tree` 两态都是
                 fail，带路径才分得出 on/off；off 态 `[VFS64] tree ` 行数变多 = 老树真跑）；
                 Stage B ring-3 shell 9 个名字都不是内置命令：逐字节 `run: no such program: /<name>`；
                 裸串口无新增 `[CFG64] get key=lang_zh`、无 `[VFS64] chmod ok path=/tmp/s50.txt`、
                 无 `[PERM64] deny op=chown`、无 `[DIR64] open FAILED`；`[VFS64] tree ` 只在 shell 窗口外。

两侧都查（判据强度不因反向态放宽）：`[GUI64] ready` / 开终端 `[APP] term opened` / `[SH64] launch
path=/bin/shell.bin size=<shell_sz>` / banner / `sh64:/$ ` 提示符 / 终端窗几何 app=3 / 像素差 > 300 /
`[SH64] stdin fd0` · `stdin fifo` · `stdout fd1` · `nomail` 四条既有见证仍在 / `exit` 后三条 total >= 本次敲的字节数 /
10 条 FORBIDDEN ＋专项 `[DIR64] open FAILED`（on = 恰好 1 行 `path=/root err=13`；off = 0 行）/
shell 会话窗口内 `[SYSCALL] insn nr=1 ` 0 行（41 批有意判据，不补回）/ 串口行原子性 0 行。

用法：py -3 tests\\shelltext_ev.py --expect on|off [--keep] [--qemu PATH] [--timeout 200]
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
    # ★ 第五十批备注：`[DIR64] open FAILED` 不进这张通用表 —— on 态 `tree` 以 euid=1000 递归撞
    #   `/root`（0700 root）时**如实**得到 EACCES：内核 ABI 50 层会打恰好 1 行
    #   `[DIR64] open FAILED path=/root err=13`（下面有专门断言：只许这 1 行、路径与 errno 都锁死）。
]

GEOM_RE = re.compile(r"\[UI\] win geom tag=\S+ title=.*? app=3 x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) "
                     r"client=(\d+)x(\d+)")

# Stage A：内核终端里敲的 4 个名字（on = 同名分支退役；off = 旧分支回来）
# ★ `tree` 必须带路径：内核 cmd_tree 走 fd64_norm_path64("/") 本来就返回 -EINVAL
#   （"只有 '/' = 根目录：本层不给文件句柄"）-> 裸 `tree` 在 off 态也是 `[TERM] cmd tree fail`，
#   分不出 on/off。带 `/tmp`（夹具卷里 0777）才是老树真跑（`[TERM] cmd tree ok` + 新 `[VFS64] tree ` 行）。
KERNEL_PROBE = [("ver", "ver"), ("echo", "echo"), ("about", "about"), ("tree /tmp", "tree")]

# Stage B：ring-3 shell 的 9 个名字（off 态逐个 `run: no such program: /<name>`）
NAMES = ["ver", "uname", "about", "tree", "lang", "chmod", "chown", "chgrp", "umask"]

# on 态 ring-3 shell 会敲的整串命令（顺序即执行顺序）
ON_SEQ = [
    "ver",
    "uname",
    "about",
    "lang",
    "tree",
    "echo sh50-file > /tmp/s50.txt",
    "cat /tmp/s50.txt",
    "chmod 640 /tmp/s50.txt",
    "stat /tmp/s50.txt",
    "chown 1000:1000 /tmp/s50.txt",
    "chgrp 1000 /tmp/s50.txt",
    "umask",
    "umask 077",
    "umask",
    "umask 022",
]

# ver/uname：Linux uname(63) 的 6x65 字段 + arch 行 + tick 行（ticks/uptime 是动态值，只收形状）
RE_VER = re.compile(
    r"^VimtuOS 0\.14\.1 x86_64 \(VimtuOS 64-bit\)\n"
    r"  arch: x86_64 long mode, 4-level paging, page size 4096 bytes\n"
    r"  tick: 250 Hz PIT, ticks=(\d+), uptime=(\d+) sec\n$")

RE_ABOUT = re.compile(
    r"^VimtuOS 0\.14\.1 \(VimtuOS 64-bit\) - ring-3 shell about\n"
    r"  - 64-bit x86 kernel, long mode, hand-written GDT/IDT/PIC/PIT/RTC\n"
    r"  - 4-level paging \(4KB pages\), kernel heap \+ physical page pool\n"
    r"  - drivers: PS/2 keyboard \+ mouse, VBE LFB framebuffer, TrueType fonts\n"
    r"  - desktop shell: windows, apps, taskbar, dirty-rect flips\n"
    r"  - files: VimtuFS2 \(vfs64\) \+ kernel/fd64\.cpp; settings in /store\.a\|/store\.b\n"
    r"  - terminal64 body slice 2/4: this `about` is the ring-3 shell copy\n$")

RE_LANG = re.compile(r"^lang=(?P<word>zh|en) \(gui64_lang_zh=(?P<bit>[01])\)\n$")


def tree_shape(region):
    """on 态 `tree`：首行 `/:`、末行 `tree: entries=N`；正文 = N 行条目（目录 `<name>/` / 文件 `<n> bytes`）
    + 至多若干 `tree: cannot open <path>` 行（euid=1000 撞 0700 目录时如实报，不计入 entries）。"""
    if not region or not region.endswith(NL):
        return False, "region 空 / 不以换行收尾"
    lines = region[:-1].split(NL)
    if not lines or lines[0] != "/:":
        return False, "首行 != `/:`：%r" % ((lines[0] if lines else ""),)
    m = re.match(r"^tree: entries=(\d+)$", lines[-1])
    if not m:
        return False, "末行不是 `tree: entries=N`：%r" % (lines[-1],)
    n = int(m.group(1))
    body = lines[1:-1]
    if n < 5:
        return False, "entries=%d（夹具卷里已知 >= 5 个条目）" % n
    dirs = [l for l in body if l.rstrip().endswith("/")]
    files = [l for l in body if l.rstrip().endswith(" bytes")]
    errs = [l for l in body if l.startswith("tree: cannot open ")]
    if not dirs or not files:
        return False, "目录行 %d / 文件行 %d（两类都应出现）" % (len(dirs), len(files))
    if len(dirs) + len(files) != n:
        return False, "目录行 %d + 文件行 %d != entries=%d" % (len(dirs), len(files), n)
    if len(dirs) + len(files) + len(errs) != len(body):
        return False, "有 %d 行既不是目录行也不是文件行、也不是 `tree: cannot open ` 行" % (
            len(body) - len(dirs) - len(files) - len(errs))
    return True, "entries=%d dirs=%d files=%d cannot_open=%d" % (n, len(dirs), len(files), len(errs))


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

    print("=== 第五十批：terminal64 本体切片 2/4（命令表 · 纯用户态文件/文本组 + 内核侧同名分支退役，expect=%s）==="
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
    print("[shelltext] 夹具盘 = %s（/bin/shell.bin = build64/shell.bin，%d B）" % (img, shell_sz))

    qemu = S.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64" + NL)
        return 2

    tmp = tempfile.mkdtemp(prefix="vimtu64_shelltext_")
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

        # ---------------- Stage A：内核终端（敲 `shell` 之前）的 4 条同名分支 ----------------
        # ★ `[VFS64] tree ` 在**开机**时就会打一批（kernel64.cpp 启动期 vfs64_tree_dump64("/",64,4)）——
        #   所以这里用「敲 tree 之前/之后的计数差」判，而不是"全日志有没有"。
        n_tree0 = slog().count("[VFS64] tree ")
        for typed, nm in KERNEL_PROBE:
            S.type_line(mon, typed, per_key=0.14)
            if args.expect == "on":
                got = wait_mark("[TERM] cmd %s fail" % nm, 30)
                check("★ on：内核终端敲 `%s` -> 同名分支已退役 -> `[TERM] cmd %s fail`" % (nm, nm), got, "")
                check("★ on：内核终端不得再出现 `[TERM] cmd %s ok`（只撤这一处分支）" % nm,
                      ("[TERM] cmd %s ok" % nm) not in slog(), "")
            else:
                got = wait_mark("[TERM] cmd %s ok" % nm, 60)
                check("★ off：内核终端敲 `%s` -> 旧分支回来 -> `[TERM] cmd %s ok`" % (nm, nm), got, "")
                check("★ off：内核终端不得出现 `[TERM] cmd %s fail`" % nm,
                      ("[TERM] cmd %s fail" % nm) not in slog(), "")
        n_tree1 = slog().count("[VFS64] tree ")
        if args.expect == "on":
            check("★ on：内核 tree 退役后 `[VFS64] tree ` 行数不变（敲 tree 前后 %d -> %d；内核树没跑）"
                  % (n_tree0, n_tree1), n_tree1 == n_tree0, "before=%d after=%d" % (n_tree0, n_tree1))
        else:
            check("★ off：内核 tree 真跑了 -> `[VFS64] tree ` 行数变多（%d -> %d；老的串口树回来）"
                  % (n_tree0, n_tree1), n_tree1 > n_tree0, "before=%d after=%d" % (n_tree0, n_tree1))

        # ---------------- 进 ring-3 shell ----------------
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

        sh_at = slog().find("[SH64] launch path=/bin/shell.bin")

        # 取段必须**从游标往后找**：`umask` 会敲两次（同名前缀），从流头 find 会取到第一次的旧段。
        cursor = [0]

        def do(cmd, timeout=30):
            S.type_line(mon, cmd)
            prefix = "sh64:/$ " + cmd + NL
            deadline = time.time() + timeout
            while time.time() < deadline:
                s = S.shell_stream(slog())
                i = s.find(prefix, cursor[0])
                if i >= 0:
                    j = s.find("sh64:", i + len(prefix))
                    if j >= 0:
                        cursor[0] = j
                        return s[i + len(prefix):j]
                time.sleep(0.3)
            return None

        if args.expect == "on":
            # ① ver / uname
            r = do("ver")
            check("敲 `ver` -> 有回显 + 输出区", r is not None, "got %r" % ((r or "")[:160],))
            check("★ on：`ver` 输出 3 行（uname 63 字段：sysname/release/machine + arch + tick/uptime）",
                  r is not None and RE_VER.match(r) is not None, "got %r" % ((r or "")[:200],))
            r2 = do("uname")
            check("敲 `uname` -> 有回显 + 输出区", r2 is not None, "got %r" % ((r2 or "")[:160],))
            check("★ on：`uname` 与 `ver` 同形（同一份 uname(63) 数据面）",
                  r2 is not None and RE_VER.match(r2) is not None, "got %r" % ((r2 or "")[:200],))

            # ② about
            r = do("about")
            check("敲 `about` -> 有回显 + 输出区", r is not None, "got %r" % ((r or "")[:160],))
            check("★ on：`about` 输出 7 行逐字节（ring-3 shell 的 about 副本）",
                  r is not None and RE_ABOUT.match(r) is not None, "got %r" % ((r or "")[:300],))

            # ③ lang（只读：int 0x80 37 cfg_read(op=1)）
            n_cfg0 = slog().count("[CFG64] get key=lang_zh")
            r = do("lang")
            n_cfg1 = slog().count("[CFG64] get key=lang_zh")
            check("敲 `lang` -> 有回显 + 输出区", r is not None, "got %r" % ((r or "")[:160],))
            ml = RE_LANG.match(r) if r is not None else None
            check("★ on：`lang` 输出逐字节 `lang=zh (gui64_lang_zh=1)` 或 `lang=en (gui64_lang_zh=0)`",
                  ml is not None and ((ml.group("word") == "zh") == (ml.group("bit") == "1")),
                  "got %r" % ((r or "")[:120],))
            check("★ on：裸串口 `[CFG64] get key=lang_zh val=` 计数 +1（cfg_read(37,1) 真读了一次）",
                  n_cfg1 - n_cfg0 == 1, "before=%d after=%d" % (n_cfg0, n_cfg1))

            # ④ tree（ABI 50/51/52 逐层枚举）
            r = do("tree", 60)
            check("敲 `tree` -> 有回显 + 输出区", r is not None, "got %r" % ((r or "")[:160],))
            tok, tdet = tree_shape(r)
            check("★ on：`tree` = `/:` 起 + `tree: entries=N` 收 + 正文 N 行（目录 `<name>/` / 文件 `<n> bytes`）",
                  tok, tdet)
            check("★ on：`tree` 以 euid=1000 递归撞 /root（0700 root）如实报 `tree: cannot open /root`（权限边界不糊）",
                  r is not None and ("tree: cannot open /root" + NL) in r, "got %r" % ((r or "")[:240],))

            # ⑤ echo 重定向 + cat 读回（纯用户态文件组）
            r = do("echo sh50-file > /tmp/s50.txt")
            check("★ on：`echo sh50-file > /tmp/s50.txt` 无回显输出（重定向到文件，输出区为空）",
                  r == "", "got %r" % ((r or "")[:120],))
            r = do("cat /tmp/s50.txt")
            check("★ on：`cat /tmp/s50.txt` 逐字节 = `sh50-file\\n`（重定向真落盘）",
                  r == "sh50-file" + NL, "got %r" % ((r or "")[:120],))

            # ⑥ chmod 640（Linux 90 -> 内核 chmod64）
            r = do("chmod 640 /tmp/s50.txt")
            check("★ on：`chmod 640 /tmp/s50.txt` 输出 `chmod: ok /tmp/s50.txt`",
                  r == "chmod: ok /tmp/s50.txt" + NL, "got %r" % ((r or "")[:160],))
            check("★ on：裸串口 `[VFS64] chmod ok path=/tmp/s50.txt mode=0640`（内核真改了 inode 模式）",
                  "[VFS64] chmod ok path=/tmp/s50.txt mode=0640" in slog(), "")

            # ⑦ stat（Linux 4）：type/size/uid/mode 与上面落盘一致
            # ★ 注：ring-3 `bi_stat` 的 `gid:` 取的是 st.v[3]>>48（st_uid 的高 16 位；st_gid 其实在 +32 = st.v[4]）
            #   —— 这是本批之前就有的 ring-3 显示取位口径（49 批 bi_stat 原样），**不在本批范围、不修**；
            #   所以这里只锁内核真值字段：type / size / uid / mode（chmod 640 = 0o640 = 0x1a0 -> `mode: 01a0`）。
            r = do("stat /tmp/s50.txt")
            check("敲 `stat /tmp/s50.txt` -> 有回显 + 输出区", r is not None, "got %r" % ((r or "")[:160],))
            check("★ on：`stat` 报 regular / size=10 / uid=1000 / mode=01a0（chmod 640 生效，euid=1000）",
                  r is not None and ("  type: regular" + NL) in r and ("  size: 10" + NL) in r
                  and ("  uid: 1000" + NL) in r and ("  mode: 01a0" + NL) in r,
                  "got %r" % ((r or "")[:240],))

            # ⑧ chown / chgrp（Linux 92）：非 root 被内核如实回 EPERM，与 kernel cmd_chown 同权限口径
            # ★ 注：内核 `[PERM64] deny ... (only root can chown)\n` 自带一个换行、后面还有 dbg64_nl()
            #   -> 裸串口是双换行；shell_stream 的单换行剥离会留一个前导 \n。这里锁"只许多一个前导换行"：
            #   lstrip("\n") 之后必须逐字节等于 shell 的输出（多/少任何别的字节都算红）。
            r = do("chown 1000:1000 /tmp/s50.txt")
            check("★ on：`chown 1000:1000` 非 root -> `chown: failed /tmp/s50.txt (err=1)`",
                  (r or "").lstrip(NL) == "chown: failed /tmp/s50.txt (err=1)" + NL, "got %r" % ((r or "")[:160],))
            check("★ on：裸串口 `[PERM64] deny op=chown path=/tmp/s50.txt uid=1000 (only root can chown)`",
                  "[PERM64] deny op=chown path=/tmp/s50.txt uid=1000 (only root can chown)" in slog(), "")
            r = do("chgrp 1000 /tmp/s50.txt")
            check("★ on：`chgrp 1000` 同权限口径 -> `chgrp: failed /tmp/s50.txt (err=1)`",
                  (r or "").lstrip(NL) == "chgrp: failed /tmp/s50.txt (err=1)" + NL, "got %r" % ((r or "")[:160],))

            # ⑨ umask（Linux 95）：读当前值 / 设置回旧值 / 复原
            r = do("umask")
            check("★ on：`umask`（无参数）读当前值 -> `umask: current = 0022`（VFS64_UMASK_DEFAULT）",
                  r == "umask: current = 0022" + NL, "got %r" % ((r or "")[:120],))
            r = do("umask 077")
            check("★ on：`umask 077` -> `umask: 0022 -> 0077`（Linux 语义：返回旧值）",
                  r == "umask: 0022 -> 0077" + NL, "got %r" % ((r or "")[:120],))
            r = do("umask")
            check("★ on：再读 = `umask: current = 0077`（内核 umask 真被改了）",
                  r == "umask: current = 0077" + NL, "got %r" % ((r or "")[:120],))
            r = do("umask 022")
            check("★ on：`umask 022` 复原 -> `umask: 0077 -> 0022`（全局 umask 还给后续用例）",
                  r == "umask: 0077 -> 0022" + NL, "got %r" % ((r or "")[:120],))
        else:
            for nm in NAMES:
                r = do(nm)
                check("敲 `%s` -> 有回显 + 输出区" % nm, r is not None, "got %r" % ((r or "")[:140],))
                check("★ off：`%s` 不是内置命令 -> `run: no such program: /%s` 逐字节" % (nm, nm),
                      r == err_line(nm), "got %r" % (r,))

        # ---------------- 单变量复核（off 态：本批那 4 处一处都没生效）----------------
        win = slog()[sh_at:] if sh_at >= 0 else ""
        if args.expect == "on":
            check("★ on：shell 会话窗口内 `[CFG64] get key=lang_zh` 恰好 1 行（只有 `lang` 读一次）",
                  win.count("[CFG64] get key=lang_zh") == 1,
                  "count=%d" % win.count("[CFG64] get key=lang_zh"))
            check("★ on：shell 会话窗口内 `[VFS64] chmod ok path=/tmp/s50.txt` 恰好 1 行",
                  win.count("[VFS64] chmod ok path=/tmp/s50.txt") == 1,
                  "count=%d" % win.count("[VFS64] chmod ok path=/tmp/s50.txt"))
        else:
            check("★ off：shell 会话窗口内无 `[CFG64] get key=lang_zh`（cfg_read 没被 shell 调）",
                  "[CFG64] get key=lang_zh" not in win, "")
            check("★ off：shell 会话窗口内无 `[VFS64] chmod ok path=/tmp/s50.txt`（chmod 没落盘）",
                  "[VFS64] chmod ok path=/tmp/s50.txt" not in win, "")
            check("★ off：shell 会话窗口内无 `[PERM64] deny op=chown`（chown 没被 shell 调）",
                  "[PERM64] deny op=chown" not in win, "")
            check("★ off：shell 会话窗口内无 `[VFS64] tree `（树枚举没被 shell 调；内核 tree 在窗口外）",
                  "[VFS64] tree " not in win, "")

        # ---------------- 第五十批：tree 撞 /root 的权限边界（EACCES 如实报，不是故障）----------------
        if args.expect == "on":
            check("★ on：`tree` 以 euid=1000 递归撞 /root（0700 root）-> 只允许 1 行"
                  " `[DIR64] open FAILED path=/root err=13`（其余 `[DIR64] open FAILED` 0 行）",
                  slog().count("[DIR64] open FAILED path=/root err=13") == 1
                  and slog().count("[DIR64] open FAILED") == 1,
                  "root_eacces=%d all=%d" % (slog().count("[DIR64] open FAILED path=/root err=13"),
                                              slog().count("[DIR64] open FAILED")))
        else:
            check("★ off：全日志无 `[DIR64] open FAILED`（内核 cmd_tree 直调 vfs64，不过 ABI 50 层）",
                  "[DIR64] open FAILED" not in slog(), "")

        # ---------------- 像素 ----------------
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

        # ---------------- 既有见证（39–43 批五刀，一字不动）----------------
        check("40 批见证仍在：`[SH64] stdin fd0 pid=<p> bytes=<n>` 出现",
              "[SH64] stdin fd0 pid=" in slog(), "")
        check("42 批见证仍在：`[SH64] stdin fifo pid=<p> bytes=<n>` 出现（直取会话 FIFO）",
              "[SH64] stdin fifo pid=" in slog(), "")
        check("41 批见证仍在：`[SH64] stdout fd1 pid=<p> bytes=<n>` 出现（fd 1 直通）",
              "[SH64] stdout fd1 pid=" in slog(), "")
        check("43 批见证仍在：`[SH64] nomail pid=<p>` 出现（无邮箱态 shell 会话）",
              "[SH64] nomail pid=" in slog(), "")

        # ---------------- 退出：既有总量见证 ----------------
        TYPED = "".join(c + NL for c in (ON_SEQ if args.expect == "on" else NAMES)) + "exit" + NL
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

        # ---------------- 日志卫生 ----------------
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
            print("[shelltext] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    ok_n = sum(1 for _, c in checks if c)
    print("=== RESULT: %s ===  checks=%d ok=%d" %
          ("PASS" if ok else "FAIL", len(checks), ok_n))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
