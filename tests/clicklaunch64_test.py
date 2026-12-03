# -*- coding: utf-8 -*-
"""tests/clicklaunch64_test.py —— **点开始菜单里的应用真的能弹出窗口**（用户报的问题）。

真缺陷（本测试要守的）：
  ① v0.5.7：`app_launch_exec64` 原来在 **GUI 帧线程里同步**装载 ELF。点 /bin/browser 时实测
     `[PROC64] create` 到 `[ELF64] load` 之间停了 **5.2 秒**，GUI 帧画不出来、喂不了狗 ->
     `[WD64] watchdog fire stale=5200ms timeout=5000ms` -> `[PANIC64] stop=WATCHDOG_TIMEOUT`
     -> 蓝屏，之后所有点击全无反应 —— 用户看到的就是"没有 UI、点了不弹窗"。
     （shell 里的 `run` 没这问题：shell 是另一个任务，GUI 帧在并行跑并喂狗。）
  ② v0.14.0：开始菜单这条入口**只有 exec、没有 argv**，而资源管理器双击走
     `exp_spawn64 -> proc64_start_elf64_argv64(pid, path, av, 2)`（argv[1] = 文件绝对路径）。
     /bin/viewer 拿不到 argv[1] 就一个窗口都不开（老代码直接 `done frames=0 reason=error`），
     于是"从开始菜单点图片查看器没反应、从资源管理器双击却能开"。本测试同时守这一条。

判据（每个应用都过一遍，逐条可证伪）：
  ① 点击命中该格：`[START64] launch app=… via=tile name=… exec=/bin/xxx`
  ② 交给 appload 任务（GUI 帧不阻塞）：`[APPREG64] launch exec=/bin/xxx … isolate=1 … queued=1`
  ③ 真进程装载成功：`[APPREG64] appload exec=/bin/xxx pid=N kind=elf rc=0 load_ms=… layout=… size=…`
     ★ 判据变更（v0.14.0，**不是放宽**）：
        旧判据 = `[APPREG64] launch exec=/bin/xxx … kind=elf pid=N rc=0 load_ms=… lookup_hits=…`
        新判据 = `[APPREG64] appload exec=/bin/xxx pid=N kind=elf rc=0 load_ms=… layout=… size=…`
        理由：v0.14.0 把"受理（launch）"与"装载结果（appload）"拆成两行 —— 一行混着写时，
        这行没出现根本分不出是 create 失败 / isolate 失败还是 ELF 装载失败。判据强度不降：
        仍然要求真 pid + kind=elf + rc=0 + load_ms 是数字；`lookup_hits` 换成 `layout`（隔离
        布局是否生效）与 `size`（卷上真实字节数）两个更有诊断价值的真实字段。
  ④ 该 pid 真的建了窗口：`[WL64] surface create id=… pid=N` 或该 pid 拿到输入焦点
     `[EV64] focus pid=N`（need_win=True 的必须建窗口；edit 是可直接画的后台型窗口，允许只到 ⑤）
  ⑤ 图片查看器专项（v0.14.0）：`[VIEWER] ver=1 pid=N file=-`（无文件参数启动）**且**
     `[VIEWER] browse dir=/Pictures n=… idx=…` 或 `[VIEWER] empty dir=/Pictures`
     —— 证明"从开始菜单点开"真的进了浏览模式，而不是起来了立刻退出。
  ⑥ **全程没有 PANIC64**（这一条就是用户报的"点了没反应"的直接反证）
  ⑦ 失败时必须能读到 `[APPREG64] appload FAILED exec=… stage=<create|isolate|load> rc=… need=…`
     —— 本脚本把它打进 FAIL 详情（实机取证：一眼看出卡在哪一步）。

用法：py -3 tests/clicklaunch64_test.py
退出码：0 全过 / 1 有断言失败 / 2 环境问题（qemu / 镜像）。
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import textstress64_test as T                                     # noqa: E402
import startmenu64_test as SM                                    # noqa: E402

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMG = os.path.join(ROOT, "build64", "sysdisk.img")
PORT = 5694
# (开始菜单里的名字, 卷内路径, 必须建窗口?)
TARGETS = [
    ("图片查看器", "/bin/viewer", True),
    ("浏览器", "/bin/browser", True),
    ("文本编辑器", "/bin/edit", False),
]

checks = []


def check(name, cond, detail=""):
    checks.append((name, bool(cond)))
    print("  [%s] %s%s" % ("PASS" if cond else "FAIL", name,
                           ("  -- " + detail) if detail else ""), flush=True)


def open_menu_and_find(vm, mon, name, tries=4):
    for _ in range(tries):
        mon.key("meta_l", 1.6)
        time.sleep(1.2)
        log = vm.log()
        for mm in re.finditer(r"\[START64\] tile idx=(\d+) app=(-?\d+) name=(\S+) en=(.+?) "
                              r"x=(\d+) y=(\d+) w=(\d+) h=(\d+)", log):
            if mm.group(3) == name:
                return mm
        mon.key("esc", 0.8)
        time.sleep(1.2)
    return None


def main():
    qemu = T.find_qemu(None)
    if not qemu or not os.path.exists(IMG):
        print("跳过：qemu 或镜像不可用（%s）" % IMG)
        return 2

    print("=== clicklaunch64_test：点开始菜单 -> 应用真弹窗（且系统不被打挂） ===")
    vm = T.Vm(qemu, IMG, PORT, "clicklaunch")
    mon = SM.Monitor(PORT)
    cur = SM.Cursor()
    try:
        if not vm.wait_log(T.LOCK_INTERACTIVE, 240):
            check("等到锁屏", False)
            return 2
        mon.key("ret", 1.4)
        mon.key("ret", 1.4)
        if not vm.wait_log(T.DESKTOP_READY, 180):
            check("进桌面", False)
            return 2
        time.sleep(2.0)

        for name, path, need_win in TARGETS:
            n0 = len(vm.log())
            m = open_menu_and_find(vm, mon, name)
            check("%s：开始菜单固定格里有它（tile 打点）" % name, m is not None)
            if not m:
                continue
            cx = int(m.group(5)) + int(m.group(7)) // 2
            cy = int(m.group(6)) + int(m.group(8)) // 2
            cur.goto(mon, cx, cy)
            cur.settle(mon)
            time.sleep(0.3)
            mon.click()
            # 装载实测 1.0~2.0 s，首帧渲染更久；给 30 s 窗口（并同时看有没有 PANIC）
            deadline = time.time() + 30
            pid = None
            while time.time() < deadline:
                seg = vm.log()
                # ★ v0.14.0：装载结果在 **appload** 行（launch 行只报 isolate/queued/rc）
                mm = re.search(r"\[APPREG64\] appload exec=%s pid=(\d+) kind=elf rc=0"
                               % re.escape(path), seg)
                if mm:
                    pid = mm.group(1)
                    break
                if re.search(r"\[APPREG64\] appload FAILED exec=%s " % re.escape(path), seg):
                    break
                if "PANIC64] stop" in seg:
                    break
                time.sleep(0.5)
            # ★ 判据一律读**完整串口**并用 pid 配对：`-serial file:` 有 1~3 秒落盘延迟，
            #   按 n0 切片会把"刚刚打出来但还没落盘"的行漏掉（本批实测：office 明明建了窗口
            #   却被判成"缺"，同一份完整日志里 matcher 是 True）。pid 是唯一的，不会串轮次。
            seg = vm.log()
            # 窗口在装载**之后**才建（字体 + 首帧合成更久）：装载成功后**再等**该 pid 建窗。
            # ★ v0.14.0 判据修正（旧 -> 新）：旧条件是"surface create **或** focus 任一条出现就跳出"，
            #   而 v0.14.0 起焦点是在 **appload 装载成功时** 就给的（`reason=appload`，见
            #   kernel/gui64.cpp 的 appload_task），于是 focus 行一定早于窗口出现 ——
            #   旧条件会**立刻跳出**，然后拿"窗口还没建的快照"去断言 surface create，必然假红
            #   （实测：本版第一次跑 21/24，三条 FAIL 全是 viewer/browser 的 surface create）。
            #   新条件：需要窗口的目标必须**等到 surface create 真的出现**；不需要窗口的（need_win=False）
            #   仍然"任一条即可"。这比旧判据更严（旧判据只是被 focus 行骗过去了）。
            if pid:
                de2 = time.time() + 30
                while time.time() < de2:
                    seg = vm.log()
                    got_win = re.search(r"\[WL64\] surface create id=\d+ [^\r\n]*pid=%s " % pid, seg)
                    got_foc = re.search(r"\[EV64\] focus pid=%s " % pid, seg)
                    if (got_win if need_win else (got_win or got_foc)):
                        break
                    if "PANIC64] stop" in seg:
                        break
                    time.sleep(0.5)
                seg = vm.log()
            # ★ 正则用 name=(.+?) exec= 而不是 name=\S+：卷程序在开始菜单里的英文名可能是
            #   "Text Editor"（带空格），\S+ 会漏 —— 这条坑本批踩过两次。
            m_launch = re.search(r"\[START64\] launch app=\d+ via=tile name=(.+?) exec=%s"
                                 % re.escape(path), seg)
            check("%s：点击命中该格（[START64] launch … exec=%s）" % (name, path),
                  m_launch is not None, m_launch.group(0) if m_launch else "（缺）")
            # ★ v0.14.0：launch 行 = 受理回执。isolate=1（真进程布局）+ queued=1（真交给
            #   appload 任务）必须同时成立；任何一个为 0 都说明走的是同步/共享模式兜底路。
            m_q = re.search(r"\[APPREG64\] launch exec=%s .*?isolate=1 .*?queued=1"
                            % re.escape(path), seg)
            check("%s：交给 appload 任务（isolate=1 queued=1，GUI 帧不阻塞）" % name,
                  m_q is not None, m_q.group(0)[-110:] if m_q else "（缺）")
            # ★ 判据变更（旧 -> 新，理由见文件头 ③）：装载结果读 appload 行。
            m_ok = re.search(r"\[APPREG64\] appload exec=%s pid=(\d+) kind=elf rc=0 "
                             r"load_ms=(\d+) layout=(-?\d+) size=(\d+)"
                             % re.escape(path), seg)
            m_bad = re.search(r"\[APPREG64\] appload FAILED exec=%s stage=(\w+) rc=(\d+) "
                              r"need=(\d+)" % re.escape(path), seg)
            check("%s：真进程装载成功（[APPREG64] appload … pid + kind=elf + rc=0 + load_ms）" % name,
                  m_ok is not None,
                  m_ok.group(0)[-96:] if m_ok
                  else (("装载失败：" + m_bad.group(0)) if m_bad else "（缺）"))
            if not m_ok:
                check("%s：启动过程中系统没有被打挂（无 PANIC64）" % name,
                      "PANIC64] stop" not in seg)
                mon.key("esc", 0.6)
                time.sleep(0.8)
                continue
            pid = m_ok.group(1)
            if need_win:
                m_sw = re.search(r"\[WL64\] surface create id=\d+ w=\d+ h=\d+ [^\r\n]*pid=%s " % pid, seg)
                check("%s：该进程真的建了窗口（[WL64] surface create … pid=%s）" % (name, pid),
                      m_sw is not None, m_sw.group(0)[:110] if m_sw else "（缺）")
            m_foc = re.search(r"\[EV64\] focus pid=%s " % pid, seg)
            check("%s：该进程拿到输入焦点（[EV64] focus pid=%s）" % (name, pid),
                  (m_foc is not None) or (not need_win), m_foc.group(0) if m_foc else "（无 focus）")
            # ★ v0.14.0：图片查看器专项 —— 无参数启动后必须进浏览模式（老缺陷：argc=1 直接
            #   `done frames=0 reason=error` 退出，窗口都不开）。
            if path == "/bin/viewer":
                m_vw = re.search(r"\[VIEWER\] ver=1 pid=%s file=-" % pid, seg)
                check("图片查看器：无文件参数启动（[VIEWER] ver=1 pid=%s file=-）" % pid,
                      m_vw is not None, m_vw.group(0) if m_vw else "（缺）")
                m_br = re.search(r"\[VIEWER\] (browse dir=/Pictures n=(\d+) idx=(\d+)"
                                 r"|empty dir=/Pictures)", seg)
                check("图片查看器：进了浏览模式（[VIEWER] browse dir=/Pictures … 或 empty）",
                      m_br is not None, m_br.group(0) if m_br else "（缺）")
            check("%s：启动过程中系统没有被打挂（无 PANIC64）" % name,
                  "PANIC64] stop" not in seg)
            mon.key("esc", 0.6)
            time.sleep(0.8)

        check("全程无 PANIC64", "PANIC64] stop" not in vm.log())
        check("全程无 TRIPLE FAULT", "TRIPLE FAULT" not in vm.log())
    finally:
        try:
            vm.close()
        except Exception:
            pass

    bad = [n for n, ok in checks if not ok]
    print("\n=== RESULT: %s ===  checks=%d ok=%d"
          % ("FAIL" if bad else "PASS", len(checks), len(checks) - len(bad)))
    for n in bad:
        print("  FAIL:", n)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
