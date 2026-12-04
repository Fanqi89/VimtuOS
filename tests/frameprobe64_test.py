#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/frameprobe64_test.py —— `[TASK64] frameprobe FAIL` 的**冷启动统计器**（任务书 §C10 末条）

为什么要有它
------------
v0.14.0 的验收里出现过 2 次偶发：
    [TASK64] frameprobe FAIL code=7 where=sched slot=3 name=init … -> halt
（判据见 kernel/task64.cpp:334-357：code=7 = 帧里的 cs=0x08（内核帧）但
 rip < 0xFFFFFFFF80000000；打印/停机见 :360-408）。**复跑即绿 ≠ 修好** ——
偶发只有"次数"才是证据，所以这个脚本的唯一职责是：连跑 N 次冷启动，一次一次地记账。

它判什么（每条都写进 JSON）
--------------------------
  1) 本次启动的串口里**有没有** `[TASK64] frameprobe FAIL`（命中就保留整份串口）；
  2) 命中的那一段报告行（code/where/slot/name/state/sees/frame/base/top/cur/tick/raw…）
     原样打印 —— 后续定性全靠它，尤其是 raw 行里的 `rip`：
       * rip ∈ [0x180000000, 0x180004000) → KPTI 共享入口区（kernel/kpti.h 的
         KPTI64_BASE = 6 GiB，见 kernel/kpti_blob64.asm:2）—— 内核**合法地在低地址
         执行**，说明 `task_frame_probe64` 的 "内核帧 rip 必须在高半区" 这条规则
         把 KPTI 共享区漏掉了（脚本会打 `[HINT]`）；
       * 其它低地址 → 帧内容确实被踩过，说明另有路径。
  3) 本次启动是否真到桌面（`[LOCK64] bg blur ready` -> 两次回车 -> `[GUI64] ready`）；
     命中 frameprobe 的启动**必然到不了桌面**（内核 cli;hlt），所以"未到桌面"本身
     也是一条要记账的失败。
  4) 每次启动之间核对**没有残留 qemu 进程**（列全局 qemu-system-x86_64* 的 PID）。

用法
----
    py -3 tests/frameprobe64_test.py                  # 默认 --runs 3
    py -3 tests/frameprobe64_test.py --runs 20        # 正式统计（≈ 20 次冷启动）
    py -3 tests/frameprobe64_test.py --runs 2 --keep  # 自测：连串口一起留着
    py -3 tests/frameprobe64_test.py --runs 2         # 自测（干净的那几次不留串口）

参数
----
    --runs N        冷启动次数（默认 3）
    --keep          成功的启动也保留串口与磁盘副本（默认只保留"命中 / 未到桌面"的）
    --qemu PATH     显式指定 qemu-system-x86_64.exe
    --timeout S     桌面预算（默认 300 s，与 tests/version64_test.py 的 400 同量级）
    --login-timeout S  锁屏预算（默认 300 s）
    --scratch DIR   覆盖 $PI_SCRATCH_DIR（串口/JSON 的落点）

产物
----
    $PI_SCRATCH_DIR/frameprobe/logs/run_NN.log      命中的串口（完整、不截断）
    $PI_SCRATCH_DIR/frameprobe_summary.json         每次启动一行 + 汇总（每轮都重写）

退出码
------
    0 = 统计跑完（**不看** fails 是否为 0 —— 这是统计器不是门禁）
    2 = 环境问题（缺 qemu / 缺盘 / 目录不可写）

★ 纪律：本脚本不构建、不改盘、不 commit。每次冷启动都用 build64/sysdisk.img 的
  临时副本（与 tests/version64_test.py 同一纪律），所以跑 N 次不会污染母盘。
"""
import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
import qemuhelp as qh                                            # noqa: E402

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files\qemu\qemu-system-x86_64w.exe",
]
DISK = os.path.join(ROOT, "build64", "sysdisk.img")

FAIL_MARK = "[TASK64] frameprobe FAIL"
HALT_MARK = "frameprobe FAIL -> halt"
PANIC_MARK = "[PANIC64] stop="
# ★ v0.14.3 任务 3：KPTI 白名单命中标记（判据"救过一次"的唯一证据）。
#   注意这段文本里没有多余空格：task64.cpp 打的是
#   `[TASK64] frameprobe allow=1 reason=kpti-shared-area rip=0x… area=0x…`
ALLOW_MARK = "[TASK64] frameprobe allow=1"
#   ★ 为什么要单独一个标记（任务 3 的教训）：脚本原先只认 FAIL/HALT，所以就算内核真的走了白名单
#     打了那一行，统计器也**看不见** —— 那会把"已确证"与"未复现"混成同一个结论。
#     现在它是"一等公民"：出现即记账 + 保留整份串口 + 写进 summary 的 allows[]。
ICCOUNT = 0          # -icount shift（0 = 不加，见 start_vm 里的说明）

# KPTI 共享入口区（kernel/kpti.h: KPTI64_BASE = 6 GiB；kernel/kpti_blob64.asm 是 4 页 = 0x4000）
KPTI_BASE = 0x0000000180000000
KPTI_SPAN = 0x00004000

HEX = re.compile(r"0x[0-9a-fA-F]+")
KV = re.compile(r"\b([a-z_]+)=(0x[0-9a-fA-F]+|\d+|[A-Za-z0-9_.\-]+)")


# ---------------------------------------------------------------- 小工具
def q(p):
    return p.replace("\\", "/")


def find_qemu(cli):
    for c in ([cli] if cli else []) + QEMU_CANDIDATES:
        if c and os.path.exists(c):
            return c
    return None


def scratch_root(cli):
    d = cli or os.environ.get("PI_SCRATCH_DIR") or tempfile.gettempdir()
    return os.path.abspath(d)


def qemu_procs():
    """全局 qemu-system-x86_64* 的 (pid, name) 列表（每次启动之间核对"零残留"）。"""
    try:
        if os.name == "nt":
            r = subprocess.run(
                ["powershell", "-NoProfile", "-Command",
                 "Get-Process -Name qemu-system-x86_64,qemu-system-x86_64w "
                 "-ErrorAction SilentlyContinue | ForEach-Object { "
                 "\"$($_.Id) $($_.ProcessName)\" }"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
            out = r.stdout.decode("utf-8", "replace")
        else:
            r = subprocess.run(["pgrep", "-af", "qemu-system-x86"],
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
            out = r.stdout.decode("utf-8", "replace")
    except Exception:
        return []
    got = []
    for line in out.splitlines():
        line = line.strip()
        if not line:
            continue
        parts = line.split(None, 1)
        if parts and parts[0].isdigit():
            got.append((int(parts[0]), parts[1] if len(parts) > 1 else "qemu-system-x86_64"))
    return got


def parse_fail(text):
    """从串口全文里抽一条 frameprobe 报告（第一条命中的那一段）。

    返回 None（没命中）或 dict：
        fields  : {code, where, slot, name, state, sees, frame, base, top, cur_slot, cur,
                   tick, cs, ss, rip, rflags, int_no}（缺的键不出现）
        lines   : 命中的那 1~8 行原文（原样，便于贴进报告）
        rip_hex : rip 的字符串形式（没有 raw 行时是 None）
        rip_in_kpti : True/False/None（rip 落在共享入口区 = 关键线索）
    """
    idx = text.find(FAIL_MARK)
    if idx < 0:
        return None
    seg = text[max(0, idx - 160):idx + 900]
    lines = [l for l in seg.splitlines() if FAIL_MARK in l]
    fields = {}
    for line in lines:
        # 跳过 "FAIL code=7" 里的 FAIL 本身：KV 只认 key=value
        for k, v in KV.findall(line):
            if k == "frameprobe":
                continue
            if k not in fields:
                fields[k] = v
    rip = fields.get("rip")
    in_kpti = None
    if rip:
        try:
            rv = int(rip, 16)
            in_kpti = KPTI_BASE <= rv < KPTI_BASE + KPTI_SPAN
        except ValueError:
            in_kpti = None
    return {"fields": fields, "lines": lines, "rip_hex": rip, "rip_in_kpti": in_kpti}


# ---------------------------------------------------------------- 一次冷启动
def start_vm(qemu, img, serial, port):
    if os.path.exists(serial):
        os.remove(serial)
    args = [qemu, "-name", "vimtu64-frameprobe",
            "-drive", "format=raw,file=%s" % q(img),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none",
            "-serial", "file:%s" % q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % port,
            "-no-reboot"]
    # ★ v0.14.3 任务 3：可选的 `-icount shift=N,align=on,sleep=off`。
    #   为什么要它：KPTI 白名单那条路径要求"内核帧 rip 落在共享区里"，而共享区里只有
    #   syscall 出口窗口（kpti_blob64.asm 的 sti…cli 之间）IF=1，被 PIT 打断才可能采样到。
    #   真实时间下每 tick 覆盖 ~40 万条指令，打中 ~30–60 ns 的窗口 ≈ 1e-5/次；
    #   icount 把"每条指令 = 2^shift ns"之后，每 tick 覆盖的指令数按 2^shift 减少，命中率同比上升。
    #   sleep=off 才不会让虚拟时钟被宿主 realtime 拖回去；align=on 保证每 TB 边界可比。
    # ★ v0.14.3 任务 3：可选的 `-icount shift=N,align=on`。
    #   为什么要它：KPTI 白名单那条路径要求"内核帧 rip 落在共享区里"，而共享区里只有
    #   syscall 出口窗口（kpti_blob64.asm 的 sti…cli 之间）IF=1，被 PIT 打断才可能采样到。
    #   真实时间下每 tick 覆盖 ~40 万条指令，打中 ~30–60 ns 的窗口 ≈ 1e-5/次；
    #   icount 把"每条指令 = 2^shift ns"之后，每 tick 覆盖的指令数按 2^shift 减少，命中率同比上升。
    #   ★ 踩坑：`align=on` 与 `sleep=off` 在 QEMU 里是**互斥**的
    #     （`-icount shift=5,align=on,sleep=off` → "align=on and sleep=off are incompatible"，QEMU 直接退出），
    #     第一版就是被这个组合害得"1 秒就退出、desktop=0"。用 align=on（确定性投递边界）。
    #   默认 0 = 不加（与历史统计口径逐字一致，不改变既有结论）。
    if ICCOUNT > 0:
        args += ["-icount", "shift=%d,align=on" % ICCOUNT]
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(240):
        if proc.poll() is not None:
            break
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            break
        except OSError:
            time.sleep(0.25)
    return proc, qh.Monitor(port)


def kill_vm(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=15)
        except Exception:
            try:
                proc.kill()
                proc.wait(timeout=10)
            except Exception:
                pass


def run_once(idx, qemu, args, logdir, workdir):
    """一次冷启动 -> dict（本轮的记账行）。"""
    serial = os.path.join(logdir, "run_%02d.log" % idx)
    img = os.path.join(workdir, "disk_%02d.img" % idx)
    shutil.copyfile(DISK, img)
    log_fn = lambda: qh.read_log(serial)                          # noqa: E731
    rec = {"run": idx, "serial": serial, "disk": img,
           "fail": False, "ready": False, "login": False, "panic": False,
           "halted": False, "kpti_on": None, "note": "", "fail_detail": None,
           "allow": False, "allow_lines": [], "secs": 0.0}
    proc = None
    t0 = time.time()
    try:
        proc, mon = start_vm(qemu, img, serial, qh.free_port())
        # 1) 等锁屏可交互
        deadline = time.time() + args.login_timeout
        while time.time() < deadline:
            lg = log_fn()
            if FAIL_MARK in lg or PANIC_MARK in lg:
                break
            if qh.LOCK_INTERACTIVE in lg:
                rec["login"] = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.4)
        # 2) 登录手势 + 等桌面（命中 FAIL 的启动到不了这里，会一直停在锁屏超时）
        if rec["login"]:
            qh.login_desktop(mon, log_fn, proc=proc, timeout=15)
            deadline = time.time() + args.timeout
            while time.time() < deadline:
                lg = log_fn()
                if FAIL_MARK in lg or PANIC_MARK in lg:
                    break
                if qh.DESKTOP_READY in lg:
                    rec["ready"] = True
                    break
                if proc.poll() is not None:
                    break
                time.sleep(0.4)
        # 3) 判据（读全份串口，不做增量：报告可能落在被 kill 的最后一瞬间）
        lg = log_fn()
        rec["kpti_on"] = ("kpti=1" in lg) or ("[KPTI64] init ok" in lg)
        rec["panic"] = PANIC_MARK in lg
        rec["halted"] = HALT_MARK in lg
        # ★ v0.14.3 任务 3：允许路径命中（判据"救过一次"的唯一证据）——与 FAIL 平权记账
        rec["allow"] = ALLOW_MARK in lg
        if rec["allow"]:
            rec["allow_lines"] = [l.strip() for l in lg.splitlines() if ALLOW_MARK in l]
        det = parse_fail(lg)
        if det:
            rec["fail"] = True
            rec["fail_detail"] = det
    finally:
        kill_vm(proc)
        rec["secs"] = round(time.time() - t0, 1)

    if not rec["fail"] and not rec["halted"] and rec["ready"]:
        rec["note"] = "clean"
    elif rec["fail"]:
        rec["note"] = "frameprobe FAIL -> halt"
    elif not rec["ready"]:
        rec["note"] = "never reached desktop (no frameprobe FAIL in serial)"
    else:
        rec["note"] = "frameprobe FAIL text without halt marker"
    # ★ 允许路径命中优先记账（它不是失败，但也绝不是"clean"——这正是本轮的教训）
    if rec["allow"]:
        rec["note"] = rec["note"] + " + ALLOW"
    return rec


# ---------------------------------------------------------------- 报告
def report(rec):
    d = rec["fail_detail"]
    print("--- run %02d: %s  %s  %s  （%.0f s）"
          % (rec["run"],
             "FAIL" if rec["fail"] else "ok",
             "desktop=1" if rec["ready"] else "desktop=0",
             rec["note"], rec["secs"]), flush=True)
    if rec["kpti_on"] is not None:
        print("    kpti=%d" % (1 if rec["kpti_on"] else 0), flush=True)
    # ★ v0.14.3 任务 3：允许路径命中就把它整行打出来（这是"判据救过一次"的唯一证据）
    if rec.get("allow"):
        print("    ALLOW=1（KPTI 白名单命中，判据救过一次）:", flush=True)
        for line in rec.get("allow_lines", []):
            print("      " + line, flush=True)
        print("    serial: %s" % rec["serial"], flush=True)
    if not d:
        return
    for line in d["lines"]:
        print("    " + line, flush=True)
    print("    serial: %s" % rec["serial"], flush=True)
    f = d["fields"]
    print("    摘要: code=%s where=%s slot=%s name=%s state=%s sees=%s"
          % (f.get("code"), f.get("where"), f.get("slot"), f.get("name"),
             f.get("state"), f.get("sees")), flush=True)
    print("          frame=%s base=%s top=%s cur_slot=%s cur=%s tick=%s"
          % (f.get("frame"), f.get("base"), f.get("top"), f.get("cur_slot"),
             f.get("cur"), f.get("tick")), flush=True)
    if d["rip_hex"]:
        print("          raw cs=%s ss=%s rip=%s rflags=%s int_no=%s"
              % (f.get("cs"), f.get("ss"), f.get("rip"), f.get("rflags"), f.get("int_no")),
              flush=True)
    if d["rip_in_kpti"]:
        print("    [HINT] rip=%s 落在 KPTI 共享入口区 [0x%x, 0x%x) —— "
              "内核在 ring0 **合法地**位于低地址（kernel/kpti_blob64.asm），"
              "code=7 是判据没覆盖共享区，不是帧被踩。"
              % (d["rip_hex"], KPTI_BASE, KPTI_BASE + KPTI_SPAN), flush=True)
    elif d["rip_hex"]:
        print("    [HINT] rip=%s **不在** KPTI 共享入口区 —— 帧内容另有来源（见报告 UNCERTAIN）。"
              % d["rip_hex"], flush=True)


def write_json(path, summary, runs):
    doc = dict(summary)
    doc["runs_detail"] = []
    for r in runs:
        row = {k: r[k] for k in ("run", "fail", "ready", "login", "panic", "halted",
                                 "kpti_on", "note", "secs", "allow")}
        if r.get("allow"):
            row["allow_lines"] = r.get("allow_lines", [])
        row["serial"] = r["serial"] if os.path.exists(r["serial"]) else None   # --keep 时也记账
        if r["fail_detail"]:
            row["fail_fields"] = r["fail_detail"]["fields"]
            row["fail_rip_in_kpti"] = r["fail_detail"]["rip_in_kpti"]
            row["fail_lines"] = r["fail_detail"]["lines"]
        doc["runs_detail"].append(row)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(doc, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(description="[TASK64] frameprobe FAIL 的冷启动统计器")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--timeout", type=int, default=300)
    ap.add_argument("--login-timeout", type=int, default=300)
    ap.add_argument("--scratch", default=None)
    # ★ v0.14.3 任务 3：`--icount N` 给 QEMU 加 `-icount shift=N,align=on,sleep=off`。
    #   理由见 start_vm 的注释：把"每 tick 覆盖的指令数"按 2^N 缩小，放大命中 KPTI 共享区
    #   出口窗口的概率。默认 0 = 不加（与历史统计口径完全一致）。
    ap.add_argument("--icount", type=int, default=0)
    args = ap.parse_args()
    global ICCOUNT
    ICCOUNT = max(0, args.icount)          # ★ v0.14.3：start_vm 读它决定要不要加 -icount
    if args.runs < 1:
        sys.stderr.write("--runs 必须 >= 1\n")
        return 2

    qemu = find_qemu(args.qemu)
    if not qemu or not os.path.exists(DISK):
        sys.stderr.write("环境问题：qemu=%r disk=%r\n" % (qemu, os.path.exists(DISK)))
        return 2
    root = scratch_root(args.scratch)
    logdir = os.path.join(root, "frameprobe", "logs")
    workdir = os.path.join(root, "frameprobe", "work")
    jsonpath = os.path.join(root, "frameprobe_summary.json")
    try:
        os.makedirs(logdir, exist_ok=True)
        os.makedirs(workdir, exist_ok=True)
    except OSError as e:
        sys.stderr.write("环境问题：无法创建 %s（%s）\n" % (root, e))
        return 2

    print("=== [TASK64] frameprobe FAIL 冷启动统计 === runs=%d qemu=%s" % (args.runs, qemu))
    print("    盘=%s（每次冷启动用临时副本）  串口落点=%s" % (DISK, logdir))

    base_procs = qemu_procs()
    if base_procs:
        print("    [WARN] 起跑前已有 %d 个 qemu 进程（多半是别的战线在跑）：%s —— "
              "本轮统计可能被干扰，如实记账。"
              % (len(base_procs), ", ".join("%d:%s" % p for p in base_procs)), flush=True)

    runs = []
    summary = {"script": "tests/frameprobe64_test.py",
               "disk": DISK, "qemu": qemu,
               "started": time.strftime("%Y-%m-%d %H:%M:%S"),
               "runs_planned": args.runs,
               "icount_shift": ICCOUNT,
               "baseline_qemu_procs": base_procs}
    for i in range(1, args.runs + 1):
        left = qemu_procs()
        if len(left) > len(base_procs):
            print("  [WARN] 启动前仍有残留 qemu：%s（等 5 s 再核）"
                  % ", ".join("%d:%s" % p for p in left), flush=True)
            time.sleep(5)
            left = qemu_procs()
            print("  [%s] 复核残留 qemu 数=%d（基线 %d）"
                  % ("PASS" if len(left) <= len(base_procs) else "FAIL", len(left), len(base_procs)),
                  flush=True)
        rec = run_once(i, qemu, args, logdir, workdir)
        runs.append(rec)
        report(rec)
        # 不留的证据就地删掉（命中 / 未到桌面的一律保留）
        if not args.keep and rec["ready"] and not rec["fail"] and not rec["halted"]:
            for p in (rec["serial"], rec["disk"]):
                try:
                    if os.path.exists(p):
                        os.remove(p)
                except OSError:
                    pass
        elif os.path.exists(rec["disk"]):
            try:
                os.remove(rec["disk"])       # 盘副本总是删（43 MB × N 太占地）
            except OSError:
                pass
        fails = sum(1 for r in runs if r["fail"])
        summary.update({"runs_done": len(runs), "fails": fails,
                        "rate": (float(fails) / len(runs)) if runs else 0.0,
                        "desktop_fail": sum(1 for r in runs if not r["ready"]),
                        "hits": [r["run"] for r in runs if r["fail"]],
                        # ★ v0.14.3 任务 3：允许路径命中的 run 号与整行（空 = 未复现）
                        "allows": [r["run"] for r in runs if r.get("allow")],
                        "allow_lines": [l for r in runs for l in r.get("allow_lines", [])],
                        "updated": time.strftime("%Y-%m-%d %H:%M:%S")})
        write_json(jsonpath, summary, runs)

    fails = sum(1 for r in runs if r["fail"])
    ready = sum(1 for r in runs if r["ready"])
    rate = (float(fails) / len(runs)) if runs else 0.0
    kpti = [r for r in runs if r["fail"] and r["fail_detail"] and r["fail_detail"]["rip_in_kpti"]]
    nallow = sum(1 for r in runs if r.get("allow"))
    print("\n[FRAMEPROBE] runs=%d fails=%d rate=%.3f desktop=%d desktop_fail=%d icount=%d allow_hits=%d"
          % (len(runs), fails, rate, ready, len(runs) - ready, ICCOUNT, nallow))
    if nallow:
        print("[FRAMEPROBE] ★ KPTI 白名单命中 %d 次（判据救过一次已确证）：" % nallow)
        for r in runs:
            if r.get("allow"):
                for line in r.get("allow_lines", []):
                    print("    run#%02d  %s" % (r["run"], line))
    else:
        print("[FRAMEPROBE] KPTI 白名单 allow=1 **未命中**（本轮未复现允许路径，风险保留）")
    if fails:
        print("[FRAMEPROBE] 命中的 run：%s"
              % ", ".join("#%02d(code=%s where=%s rip=%s)"
                          % (r["run"], r["fail_detail"]["fields"].get("code"),
                             r["fail_detail"]["fields"].get("where"),
                             r["fail_detail"]["rip_hex"])
                          for r in runs if r["fail"]))
        print("[FRAMEPROBE] rip 落在 KPTI 共享入口区：%d/%d 次命中" % (len(kpti), fails))
    print("[FRAMEPROBE] JSON：%s" % jsonpath)
    try:
        left = qemu_procs()
        print("[FRAMEPROBE] 结束时残留 qemu=%d（基线 %d）%s"
              % (len(left), len(base_procs), "" if len(left) <= len(base_procs) else " ★"))
    except Exception:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
