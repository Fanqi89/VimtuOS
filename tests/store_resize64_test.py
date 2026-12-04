#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/store_resize64_test.py - **任务 2（窗口自适应网格）的实机验收**：GUI 应用商店 /bin/store

任务书：《docs/方案_v0141_icon_resize_browser.md》§B6/§B7/§B8（窗口尺寸运行时可变 + 列数随宽变）
本文件只验"拖右下角把窗口拉宽 -> 列数 3/4/5 跟着变、脏区仍然局部"，判据逐条对着实现里的打点写。

★ 打开商店用**开始菜单**（鼠标点 tile，零键盘）：夹具额外装一个 `/apps/store.lnk`
  （`name=应用商店` / `exec=/bin/store`，见 write_store_lnk 的注释）—— 内核 app64.cpp:754 的
  kScDirs64 会扫 /apps，于是开始菜单多一项（bucket 1 = 用户程序），tile 的**下标从
  `[START64] grid apps=… | exec…` 这一行现读**（不写死），再按 `[START64] tile idx=<i> x= y= w= h=`
  的矩形点中心。为什么不用"终端里敲 run /bin/store"：本任务书禁止 sendkey 敲命令；那条路只在
  **兜底**里保留（并在报告里显式打印 `[warn] fallback`，不静默替换）。
  商店起来之后的全部动作仍然走**任务文件**（/etc/store/task；与真实点击同一条 st_input.c 的路）。

判据（每条都注明证据来自哪一行 / 哪个像素统计；阈值全部按 user/store/st.h 的公式现算）：
  R1  夹具盘启动并进桌面（`[GUI64] ready`）
  R2  开始菜单把商店拉起来：`[START64] launch app=… via=tile` + `[STORE] ver=1 pid=`
  R3  表面与合成器：`[STORE] surf id=… w=900 h=560 … map=0`、`[STORE] wm path=/lib/wm.elf pid=`、
      `[WM] surf id=<商店 id> … rect=<x>,<y>,<w>,<h>`（窗口矩形，像素证据的坐标原点）
  R4  `[STORE] grid cols=3 rows=3 card=200x112 gap=12 page=24 …`（开机态 = 3 列，常量同步）
  R5  ★ 四态：拖右下角依次到 900(3 列) / 1100(4 列) / 1255(5 列) / 900(3 列)。每态
      · 该次拖拽里**恰好**有一次 `[STORE] resize … changed=1`（列数变化那一步），cols 依次 3/4/5/3；
      · 拖拽**收尾**那条 `[STORE] resize w= h= cols= cards= px= changed=` 的 w 落在目标 ±4、
        cols == 目标、`px == w*h`、`cards == cols*rows`（rows 由 h 现算，不写死）。
  R6  ★ 每次列数变化跟随**恰好一次**整窗 damage：对每一条 changed=1 的 resize，紧随其后的
      `[STORE] damage n= x0= y0= x1= y1= area= full=` 必须
      `x0=0 y0=0 x1=w y1=h area=w*h full=1` 且 `n<=2`（= 只有那一次 st_dirty_add 整窗矩形）。
      证据出处：st_input.c:397（changed=1 只调一次 st_dirty_add(0,0,w,h)）+ st_draw.c:35-40（n 是
      st_dirty_add 的调用次数）+ st_ui.c:590-592（full 的判据与打点）。
  R7  ★ 列数不变的加宽（900 -> 1000）`changed=0`，并且**不许**出现整窗 st_dirty_add：
      该 resize 之后的 damage 行 `n >= 3`（changed=0 只标顶栏 52 + 状态栏 30 + 右侧新露出的带，
      见 st_input.c:406-409/423）。★ 这里的 `full=1 / area=w*h` **不算 FAIL**：右锚控件真的挪了，
      bbox 合并后必然覆盖整窗 —— st.h:341-345 与 st_ui.c 的注释把这件事写死了，判据只能落在
      "几条矩形"（n）与"哪一分支"（changed）上。
  R8  ★ 反向对照 ①：缩到 700（cols=2）与 560（cols=1）各一次；每条的 cols 都必须 ==
      clamp((w-188)/212, 1, 5)（按 st.h 的公式现算），且不溢出（px <= 1048576）。
  R9  ★ 反向对照 ②（v0.14.2 起**真判据**，不再 UNVERIFIED）：任务文件里那两条伪造尺寸
      （`resize 0 560` / `resize 4000 4000`，st_task.c 把两个参数**原样**下传 st_action_resize ——
      与内核 V64_WL_EV_RESIZE 同一个入口）必须：
      · 两条 `[STORE] task line=<n> cmd=resize arg=0 560 / arg=4000 4000`（两个参数都到分发层，
        且后一条的行号 = 前一条 + 1）；
      · `[STORE] resize reject reason=invalid want=0x560 px=0 cap=1048576`；
      · `[STORE] resize reject reason=overflow want=4000x4000 px=16000000 cap=1048576`；
      · 负向：**没有** `[STORE] resize w=0 ` / `[STORE] resize w=4000 `（画布一个像素都没动），
        两条 reject 之间**没有** `[WL64] surface resize`（没走内核、没动画布）。
  R10 ★ px 预算：**所有** resize 行 `0 < px <= 1048576`；除 R9 那条**故意**造的 overflow 之外
      不出现 `[STORE] resize reject reason=overflow`（R10b 按 R9 锚点的行号区间收窄 —— 判据既不删
      也不放宽：区间之外的任何 overflow reject 仍然 FAIL）；不出现 `[WL64] surface resize FAILED`；
      内核侧见证 `[WL64] surface resize id=… from=WxH to=WxH px=… cap=1048576` 至少一条/次拖拽。
  R11 ★ 之后只有局部 damage：最后一次拖拽之后（host 做"悬停 + 滚轮"），**每一条** damage 都必须
      `full=0` 且 `area < 900*560`（= 504000，开机整窗面积；不是当前窗口面积 —— 那是放宽）。
  R12 ★ 焦点不被抢：第一条 `[STORE] resize` 之后**不许**再出现 `[EV64] focus`（拉起商店那一条除外）。
  R13 ★ 像素证据：四态各存一张 screendump（PPM；复用 tests/screen64_probe.py 的 read_ppm），
      统计"列表第一行卡片的**左边缘 x 坐标序列**"：在 screen y = 窗口 y + ST_LIST_Y + ST_PAD + 4 这条
      扫描线上数"卡片色连续段"，要求**段数 == cols** 且每段起点 ==
      `win_x + ST_SIDE_W + ST_PAD + col*(ST_CARD_W+ST_GAP)` ±6。这就是"真的从 3 列变成 4/5 列，
      而不是整幅被缩放"的判定 —— 缩放不会改变卡片左边缘的**绝对 x 序列**，只有列数会。
  R14 禁止项：无 PANIC / TRIPLE FAULT / `[STORE] FAILED`（沿用既有脚本的同一张词表）。

用法（Windows 原生 Python；不要用 MSYS2 的 python）：
    py -3 tests\\store_resize64_test.py               # 真跑（一次 QEMU）
    py -3 tests\\store_resize64_test.py --build-only  # 只造夹具 + 自检判据代码（不启动 QEMU）
    py -3 tests\\store_resize64_test.py --keep        # 保留夹具盘 / 串口日志 / 四张截图
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺构建产物 / 缺 QEMU / 夹具盘构建失败）。
"""
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
BUILD = os.path.join(REPO, "build64")
FONTSRC = os.path.join(REPO, "build")
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh          # free_port / Monitor / wait_desktop / read_log / wait_mark

# ★ 控制台编码硬化（chcp 936 / gbk）：范式同 tests/status_report.py:23-26（只改输出编码）。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:                                              # noqa: BLE001
    pass

BUILD_ONLY = "--build-only" in sys.argv
KEEP = "--keep" in sys.argv
TIMEOUT = 1200
for i, a in enumerate(sys.argv):
    if a == "--timeout" and i + 1 < len(sys.argv):
        TIMEOUT = int(sys.argv[i + 1])

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

# 夹具卷扇区数：13000 x 512 = 6,656,000 B（与 tests/appstore64_test.py 同口径）。
#   预算：四份子集字库 1,165,352 + wm 44,720 + vpm ~150 KB + store ~230 KB
#         + Packages(24 条) ~4 KB + store.lnk ~60 B + 索引/lists/首屏 shm 余量。
FIXTURE_SECTORS = 13000

# ★ 卡片的条数：一行 5 列要"第一行真的有 5 张"，并且 4/3 列态也要有富余 ->
#   24 条 = 一整页（ST_PAGE=24，见 st.h:162），5 列 x 3 行 = 15 张一屏，够用且不触发分页噪声。
PKG_COUNT = 24

FONT_FILES = [
    ("font_bahnschrift.ttf", "/Fonts/NotoSans-Regular.ttf",            "0644"),
    ("font_simhei.ttf",      "/Fonts-open/NotoSansSC-Regular.ttf",     "0644"),
    ("font_mono.ttf",        "/Fonts-open/SarasaMonoSC-Regular.ttf",   "0644"),
    ("font_fallback.ttf",    "/Fonts-open/unifont-14.0.01.ttf",        "0644"),
]

FORBIDDEN = ["PANIC", "TRIPLE FAULT", "[STORE] FAILED"]

PASS = 0
FAIL = 0
UNVERIFIED_N = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-58s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-58s %s" % (name, detail))
    return bool(cond)


def unverified(name, detail=""):
    """如实登记"这一条本轮拿不到证据"（既不算 PASS 也不算 FAIL）。"""
    global UNVERIFIED_N
    UNVERIFIED_N += 1
    print("  UNVERIFIED %-54s %s" % (name, detail))
    return False


def q(p):
    return p.replace("\\", "/")


def find_qemu():
    explicit = os.environ.get("QEMU")
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for c in QEMU_CANDIDATES:
        if os.path.sep in c or "/" in c:
            if os.path.exists(c):
                return c
        else:
            f = shutil.which(c)
            if f:
                return f
    return None


QEMU = find_qemu() or "qemu-system-x86_64"


# ---------------------------------------------------------------- 日志小工具
def tok(line, key):
    """行里是否有 `key` 这个完整字段（键值对语义：前后是空白或行首/行尾）。"""
    return re.search(r"(?:^|\s)%s(?:\s|$)" % re.escape(key), line) is not None


def num_field(line, key, default=-1):
    m = re.search(r"(?:^|\s)%s(-?\d+)(?:\s|$)" % re.escape(key), line)
    return int(m.group(1)) if m else default


def field(line, key):
    """取 `key=value` 的 value（value 不含空白）；没有返回 ""。"""
    m = re.search(r"(?:^|\s)%s([^\s]*)" % re.escape(key), line)
    return m.group(1) if m else ""


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1] if hits else "（未出现）"


def load_mod(name, fname, path=None):
    spec = importlib.util.spec_from_file_location(name, path or os.path.join(TOOLS, fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


PROBE = None
SM = None


def probe():
    """tests/screen64_probe.py 的 PPM 解析（仓库里**既有**的像素探针，不另造一套）。"""
    global PROBE
    if PROBE is None:
        PROBE = load_mod("screen64_probe", None, os.path.join(HERE, "screen64_probe.py"))
    return PROBE


def sm():
    """tests/startmenu64_test.py 的 Monitor / Cursor / goto_exact（既有鼠标壳，不另造一套）。"""
    global SM
    if SM is None:
        SM = load_mod("sm64_for_resize", None, os.path.join(HERE, "startmenu64_test.py"))
    return SM


# ---------------------------------------------------------------- 商店几何（取自 st.h）
GEOM_DEF = {"ST_W": 900, "ST_H": 560, "ST_TOP_H": 52, "ST_SIDE_W": 176, "ST_STATUS_H": 30,
            "ST_CARD_W": 200, "ST_CARD_H": 112, "ST_GAP": 12, "ST_PAD": 12,
            "ST_COLS_MAX": 5, "ST_CAP_PX": 1048576}


def store_geometry():
    """从 user/store/st.h 现读几何常量（**只读**，不改实现）。

    为什么不写死：列数/卡片位置判据必须跟实现的常量走；写死一份就是把"改了常量忘了改测试"的坑
    埋回脚本里。读不到就退回契约值（方案 §B7/B8），并把这件事打印出来。
    """
    geom = dict(GEOM_DEF)
    path = os.path.join(REPO, "user", "store", "st.h")
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        print("[geom] 读不到 %s，用方案契约值" % path)
        return geom
    for k in geom:
        m = re.search(r"^#define\s+%s\s+(\d+)" % k, text, re.M)
        if m:
            geom[k] = int(m.group(1))
    print("[geom] 取自 user/store/st.h：%s"
          % ", ".join("%s=%d" % (k, geom[k]) for k in sorted(geom)))
    return geom


def st_cols(w, geom):
    """st.h:79-85 / st_input.c:51 的**唯一列数公式**：clamp((w-SIDE_W-2*PAD+GAP)/(CARD_W+GAP), 1, MAX)。

    900 -> 3、1000 -> 3、1100 -> 4、1248 -> 5、1280 -> 5、612 -> 2、320 -> 1。
    """
    n = (int(w) - geom["ST_SIDE_W"] - 2 * geom["ST_PAD"] + geom["ST_GAP"]) // \
        (geom["ST_CARD_W"] + geom["ST_GAP"])
    return max(1, min(geom["ST_COLS_MAX"], n))


def rows_vis(h, geom):
    """st.h:122（st_rows_vis）：(list_h - 2*PAD + GAP)/row_h，夹 >= 1。"""
    list_h = int(h) - geom["ST_TOP_H"] - geom["ST_STATUS_H"]
    n = (list_h - 2 * geom["ST_PAD"] + geom["ST_GAP"]) // (geom["ST_CARD_H"] + geom["ST_GAP"])
    return max(1, n)


# ---------------------------------------------------------------- 夹具
def write_repo_dir(dirpath):
    """造一个**只有 Packages、没有任何 .vpm/.deb** 的仓库目录，返回 (目录, Packages 路径)。

    ★ 为什么要一个"真目录"：`tools/vpm_pack_win.py --repo` 是**必填**的（vpm_pack_win.py:322），
      语义是"仓库目录（含 Packages 与 *.vpm）"——`collect_repo_files()`（:146-168）只搬
      `Packages` / `*.vpm` / `*.deb` 到卷内 `/opt/vpm/repo/`，并要求目录里**必须有** `Packages`。
      本用例只需要"索引里有 24 条"，**一条都不许装**，所以这里给它的目录里只放 `Packages`：
      打印出来是 `仓库：0 个包 + Packages(N B)` —— 0 个包体正是想要的事实（不是缺夹具）。
      （不再另用 `--src ...:/opt/vpm/repo/Packages`：`--repo` 已经把同一份字节放到同一路径，
        两条路写同一个卷内路径属于自找歧义。）
    """
    os.makedirs(dirpath, exist_ok=True)
    pkgs = os.path.join(dirpath, "Packages")
    with open(pkgs, "w", encoding="utf-8", newline="\n") as f:
        f.write(fake_packages_text(PKG_COUNT))
    return dirpath, pkgs


def fake_packages_text(n):
    """n 条**不可安装**的 stanza（只为把卡片网格撑到 5 列 x 3 行；报告里如实登记）。

    为什么可以"不可安装"：`vpm update` 只解析 Packages 建索引（vp_src.c:668-712 的 file:// 分支
    只 read+sha256，**不 stat Filename**），缺包体只会在 install 时如实报
    `package file missing`。本脚本一次 install 都不做。
    """
    out = []
    for i in range(n):
        out.append("\n".join([
            "Package: grid-demo-%02d" % (i + 1),
            "Version: 1.0.%d" % i,
            "Architecture: vimtu64",
            "Type: native",
            "Section: misc",
            "Summary: 网格缩放夹具第 %d 条（只为卡片列数，不安装）" % (i + 1),
            "Description: tests/store_resize64_test.py 生成的夹具 stanza：没有对应包体，装不了。",
            "Filename: grid-demo-%02d_1.0.%d_vimtu64.vpm" % (i + 1, i),
            "Size: 1",
            "SHA256: " + "0" * 64,
        ]))
    return "\n\n".join(out) + "\n\n"


def write_sources_list(path):
    """单条源：本地 file:// 仓库（**不需要** HTTP 服务 —— 本脚本验的是窗口尺寸，不是网络）。"""
    lines = [
        "# 验收夹具（tests/store_resize64_test.py 生成）：本地 file:// 仓库（24 条网格夹具）",
        "type=native  name=local  url=file:///opt/vpm/repo  enabled=1",
    ]
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return path


def write_store_lnk(path):
    """★ 开始菜单的一项（`name=/en=/exec=/icon=`，格式见 kernel/app64.cpp:746-753）。

    为什么要它：本任务书要求"打开商店"走**任务文件或开始菜单**（禁止 sendkey 敲命令）。
    /apps 是 kScDirs64 的第一个扫描目录，丢一个 .lnk 进去 -> 注册表多一条（builtin=0 ->
    开始菜单 bucket 1）-> 固定网格里出现"应用商店"tile -> 鼠标点它即可（零键盘）。
    这是**夹具数据文件**，不是内核入口，也不是实现代码。
    """
    text = "name=应用商店\nen=App Store\nexec=/bin/store\nicon=files\n"
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return path


def write_task_file(path):
    """任务文件："等界面画好 + 同步标记 cats + 两条伪造尺寸（R9）"，之后长时间静默等宿主拖拽。

    为什么这样写：
      · 商店**开机自己就会**跑一次 vpm update（store_main.c:174）并在 ##ST-DONE 后重载第 1 页，
        所以这里**不需要**再 `refresh`（多刷一次只会多一大块 damage，给 R11 添噪声）。
      · ★ R9（v0.14.2）：`resize <w> <h>` 是 st_task.c 的**既有**命令，它把两个参数原样下传
        st_action_resize（与内核 V64_WL_EV_RESIZE 同一个入口），由校验层拒并打
        `[STORE] resize reject reason=invalid|overflow …`。所以"伪造非法尺寸"不需要自造内核入口：
          resize 0 560       -> reason=invalid  want=0x560      px=0
          resize 4000 4000   -> reason=overflow want=4000x4000  px=16000000
        ★ 这两条必须排在 `cats` **之后**、`wait 600000` 之前：cats 是宿主截图/判定的同步点，
          放它前面会让"首屏画好了"这件事被两次拒绝打点淹没；放 wait 之后则永远跑不到。
          注释行不占任务行号（st_task.c 的 task_next_line 跳过 # 与空行），所以 R9 判
          "后一条 task line = 前一条 + 1" 是确定的。
      · 拖拽是宿主动作（鼠标），任务文件只能"让路"：`wait 600000`（10 分钟）足够整轮拖拽 + 4 张
        截图；宿主跑完直接杀 VM，不依赖 done（`[STORE] done` 若出现只作 info 打印）。
    """
    text = "\n".join([
        "# 验收夹具（tests/store_resize64_test.py 生成）：同步标记 + R9 的两条伪造尺寸",
        "wait 25000",
        "cats",
        "# R9：非法尺寸（0 宽 / 超大）原样下传 st_action_resize -> 由校验层拒绝并打点",
        "resize 0 560",
        "resize 4000 4000",
        "wait 600000",
        "done",
        "",
    ])
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return path


def font_host(name):
    for d in (FONTSRC, BUILD):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return None


def build_fixture(img, repo_dir, sources, task, lnk):
    """造夹具盘。`--repo` 是必填项（vpm_pack_win.py:322），这里给的是"只有 Packages"的仓库目录。"""
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--store", os.path.join(BUILD, "store", "store.elf"),
           "--writable-roots",
           "--repo", repo_dir,
           "--sources", sources,
           "--store-task", task,
           "--src", "%s:/lib/wm.elf:0755" % os.path.join(BUILD, "wm.elf"),
           "--src", "%s:/apps/store.lnk:0644" % lnk]
    missing = []
    for fn, vol, mode in FONT_FILES:
        host = font_host(fn)
        if not host:
            missing.append(fn)
            continue
        cmd += ["--src", "%s:%s:%s" % (host, vol, mode)]
    if missing:
        sys.stderr.write("缺字库（build/ 与 build64/ 都没有）：%s\n" % ", ".join(missing))
        return False
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 串口解析
def resize_lines(lines):
    """`[STORE] resize w=<w> h=<h> cols=<c> cards=<n> px=<p> changed=<0|1>`"""
    out = []
    for i, l in enumerate(lines):
        if "[STORE] resize w=" not in l:
            continue
        out.append({"i": i, "line": l, "w": num_field(l, "w="), "h": num_field(l, "h="),
                    "cols": num_field(l, "cols="), "cards": num_field(l, "cards="),
                    "px": num_field(l, "px="), "changed": num_field(l, "changed=")})
    return out

def task_lines(lines):
    """`[STORE] task line=<n> cmd=<cmd> arg=<原文>`（st_task.c 每执行一条任务命令打一行）。

    ★ `arg` 是这条命令**除 cmd 之外的全部原文**（st_task.c:121-125），所以 `resize 0 560`
      的 arg 逐字是 "0 560" —— 这正是 R9 要的"两个参数都到了分发层"的证据。
      注释行/空行不占行号（st_task.c:70 的 continue），所以 resize 那两行的 n 必然相邻。
    """
    out = []
    for i, l in enumerate(lines):
        m = re.search(r"\[STORE\] task line=(\d+) cmd=(\S+) arg=(.*)$", l)
        if m:
            out.append({"i": i, "line": l, "n": int(m.group(1)),
                        "cmd": m.group(2), "arg": m.group(3).strip()})
    return out


def resize_rejects(lines):
    """`[STORE] resize reject reason=<invalid|overflow|enospc> want=<w>x<h> px=<n> cap=<n>`

    打点见 user/store/st_input.c（st_action_resize 的三道闸门）。want= 是**原文的 w x h**，
    所以 `resize 0 560` 打出来是 want=0x560（不是 0x0、也不是被夹过的值）。
    """
    out = []
    for i, l in enumerate(lines):
        if "[STORE] resize reject" not in l:
            continue
        m = re.search(r"reject reason=(\S+) want=(\d+)x(\d+) px=(-?\d+) cap=(\d+)", l)
        if not m:
            out.append({"i": i, "line": l, "reason": "", "want": "", "w": -1, "h": -1,
                        "px": -1, "cap": -1})
            continue
        out.append({"i": i, "line": l, "reason": m.group(1),
                    "want": "%sx%s" % (m.group(2), m.group(3)),
                    "w": int(m.group(2)), "h": int(m.group(3)),
                    "px": int(m.group(4)), "cap": int(m.group(5))})
    return out


def damage_lines(lines):
    """`[STORE] damage n=<k> x0= y0= x1= y1= area=<px> full=<0|1>`（st_ui.c:591）。"""
    out = []
    for i, l in enumerate(lines):
        if "[STORE] damage n=" not in l:
            continue
        out.append({"i": i, "line": l, "n": num_field(l, "n="),
                    "x0": num_field(l, "x0="), "y0": num_field(l, "y0="),
                    "x1": num_field(l, "x1="), "y1": num_field(l, "y1="),
                    "area": num_field(l, "area="), "full": num_field(l, "full=")})
    return out


def wl64_resize_lines(lines):
    """内核侧见证（kernel/wl64.cpp:1802）：`[WL64] surface resize id=.. pid=.. from=WxH to=WxH px= cap= shm= notify=`"""
    out = []
    for i, l in enumerate(lines):
        if "[WL64] surface resize id=" not in l:
            continue
        m = re.search(r"to=(\d+)x(\d+) px=(\d+) cap=(\d+)", l)
        m2 = re.search(r"from=(\d+)x(\d+)", l)
        if not m:
            continue
        out.append({"i": i, "line": l, "w": int(m.group(1)), "h": int(m.group(2)),
                    "px": int(m.group(3)), "cap": int(m.group(4)),
                    "fw": int(m2.group(1)) if m2 else -1, "fh": int(m2.group(2)) if m2 else -1})
    return out


def wm_lines(lines, kind):
    """`[WM] resize begin/move/end/reject …`（user/wm/wm.c:44-47 的打点契约）。"""
    key = "[WM] resize %s" % kind
    return [{"i": i, "line": l} for i, l in enumerate(lines) if key in l]


def focus_lines(lines):
    """`[EV64] focus pid=<n> prev=<n> reason=<...>`（kernel/input64.h:44）。"""
    return [{"i": i, "line": l} for i, l in enumerate(lines) if "[EV64] focus" in l]


def damage_after(resizes, dmg):
    """每条 resize -> 紧随其后的第一条 damage（没有就 None）。"""
    out = []
    for r in resizes:
        nxt = None
        for d in dmg:
            if d["i"] > r["i"]:
                nxt = d
                break
        out.append((r, nxt))
    return out


# ---------------------------------------------------------------- 像素：卡片左边缘
# 卡片色板（st.h:195-207）。扫一条线时"卡片色"= 这三档中任一档（±tol）；背景 = CO_BG。
CO_BG = (0x14, 0x16, 0x1B)
CARD_COLORS = [(0x1E, 0x22, 0x2B),      # CO_CARD
               (0x2A, 0x30, 0x40),      # CO_CARD_HOT
               (0x2A, 0x3A, 0x57),      # CO_SEL
               (0x2C, 0x32, 0x40)]      # CO_LINE（卡片描边）


def _is_card(c, tol=4):
    for cc in CARD_COLORS:
        if (abs(c[0] - cc[0]) <= tol and abs(c[1] - cc[1]) <= tol
                and abs(c[2] - cc[2]) <= tol):
            return True
    return False


def card_runs(px, sw, sh, y, x0, x1, min_run=60, tol=4):
    """在 screen y 这条水平线上数"卡片色的连续段"，返回 [(x_start, x_end)]（含两端）。

    为什么用**左边缘序列**而不是"卡片数量"：缩放（wm_blit_scaled）只会改变像素的疏密，
    不会改变卡片左边缘在屏幕上的**绝对 x**；只有 cols 变了才会挪 x。所以"段数 + 起点序列"
    同时钉住"列数真的变了"和"没有被整幅缩放糊弄过去"。
    """
    runs = []
    start = -1
    if y < 0 or y >= sh:
        return runs
    x0 = max(0, int(x0))
    x1 = min(int(sw), int(x1))
    for x in range(x0, x1):
        o = (y * sw + x) * 3
        c = (px[o], px[o + 1], px[o + 2])
        if _is_card(c, tol):
            if start < 0:
                start = x
        elif start >= 0:
            if x - start >= min_run:
                runs.append((start, x - 1))
            start = -1
    if start >= 0 and x1 - start >= min_run:
        runs.append((start, x1 - 1))
    return runs


def expected_card_x(win_x, cols, geom):
    """st.h:94 的 x(i) 公式（第 0 行：i = 0..cols-1，scroll_y = 0）。"""
    return [win_x + geom["ST_SIDE_W"] + geom["ST_PAD"]
            + c * (geom["ST_CARD_W"] + geom["ST_GAP"]) for c in range(cols)]


def judge_card_runs(runs, win_x, cols, geom, tol=6):
    """返回 (ok, 说明)：段数 == cols 且每个起点对得上公式（±tol）。"""
    exp = expected_card_x(win_x, cols, geom)
    got = [r[0] for r in runs]
    ok_n = (len(got) == cols)
    ok_x = ok_n and all(abs(got[k] - exp[k]) <= tol for k in range(cols))
    return (ok_n and ok_x), "段数=%d 期望=%d；左边缘序列=%s 期望=%s（±%d）" % (
        len(got), cols, got, exp, tol)


# ---------------------------------------------------------------- QEMU
def start_vm(disk, serial, mon_port):
    args = [QEMU, "-name", "Vimtu64-resize",
            "-drive", "format=raw,file=%s" % q(disk),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none",
            "-serial", "file:%s" % q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % mon_port,
            "-no-reboot"]
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    return p, sm().Monitor(mon_port)


def print_procs():
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-Command",
                            "Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | "
                            "Select-Object Id,ProcessName | Format-Table -AutoSize | Out-String"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "replace").strip()
        print("[qemu] Get-Process：%s"
              % (out if out else "（无 qemu-system-x86_64 进程 = 已清理）"))
    except Exception as e:                                     # noqa: BLE001
        print("[qemu] Get-Process 失败（忽略）：%s" % e)


def stop_vm(proc, mon):
    try:
        if mon:
            mon.send("quit", wait=1.2)
    except Exception:                                          # noqa: BLE001
        pass
    if proc:
        try:
            proc.wait(timeout=12)
        except Exception:                                      # noqa: BLE001
            try:
                proc.kill()
            except Exception:                                  # noqa: BLE001
                pass
    print_procs()


def screendump(mon, path, timeout=12.0):
    """QEMU monitor screendump -> P6 PPM（等文件落盘稳定）。"""
    if os.path.exists(path):
        os.remove(path)
    mon.send("screendump %s" % q(path), wait=0.2)
    t0 = time.time()
    while time.time() - t0 < timeout:
        if os.path.exists(path) and os.path.getsize(path) > 1024:
            n = os.path.getsize(path)
            time.sleep(0.25)
            if os.path.getsize(path) == n:
                return True
        time.sleep(0.1)
    return False


# ---------------------------------------------------------------- 鼠标：开商店 / 拖窗口 / 拖角
def log_lines(serial):
    return qh.read_log(serial).splitlines()


def move_to(mon, cur, serial, tx, ty, tol=2, passes=4):
    """把光标送到 (tx,ty) 并**确认到位**（判据 = 客户机自报的 [UI] perf cur=X,Y）。

    复用 tests/startmenu64_test.py 的 goto_exact / Cursor（相对位移 + 逐包 1.7 灵敏度模型），
    但把 tol 收到 2 px —— 缩放抓边带只有 6 px（user/wm/wm.c:87 的 WM_RESIZE_GRIP），
    默认的 8 px 容差会漏进标题栏/边缘。
    """
    return sm().goto_exact(mon, cur, lambda: qh.read_log(serial), tx, ty,
                           passes=passes, tol=tol)


def open_store_by_startmenu(mon, cur, serial, timeout):
    """开始菜单 -> 点"应用商店" tile。返回 True = 点过（是否真起来由调用方判）。

    打点格式（kernel/startmenu64.cpp:572-585 / 1182-1205，**实测口径**）：
      `[START64] open why=win-key x= y= w= h=`      —— **每次打开都打**
      `[START64] grid apps=<n> cells=<k> <exec0> | <exec1> | …`  —— **只在 gen 变了时打一次**（开机）
      `[START64] tile idx=<i> app=<id> name=<zh> en=<en> x= y= w= h=` —— 也是**每次开机一整套**
          （`g_logged_gen` 那道闸，startmenu64.cpp:523/1058；实测第二次 open 只有 open/close 两行，
           没有 tile 行）
    ★ 所以（两次实测踩出来的口径，别改回去）：
      · "菜单是不是真的开了" 只看 **t0 之后**有没有 `[START64] open why=`（这行每次打开都有）；
      · 固定网格的 exec 顺序 + 每个 tile 的矩形都取**整份日志**（开机那一套就是真值；
        菜单每次都在同一个居中位置打开，矩形不随时间变）。
      下标由 exec 顺序现读，不写死"第 3 格"—— 夹具/注册表一变，写死的下标就会点到别的应用。
    """
    t0 = len(qh.read_log(serial))
    mon.key("meta_l", wait=2.0)
    opened = False
    deadline = time.time() + min(60, max(20, int(timeout)))
    while time.time() < deadline:
        if "[START64] open why=" in qh.read_log(serial)[t0:]:
            opened = True
            break
        time.sleep(0.4)
    if not opened:
        print("[open] 开始菜单没有打开（t0 之后没有 [START64] open why=）")
        return False
    full = qh.read_log(serial)
    tiles = {}
    for l in full.splitlines():
        m = re.search(r"\[START64\] tile idx=(\d+)\b.*\bx=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+)", l)
        if m:
            tiles[int(m.group(1))] = (int(m.group(2)), int(m.group(3)),
                                      int(m.group(4)), int(m.group(5)))
    grid = ""
    for l in full.splitlines():
        if "[START64] grid apps=" in l:
            grid = l
    if not grid or not tiles:
        print("[open] 日志里缺固定网格打点（grid=%s tile 数=%d）"
              % ("有" if grid else "无", len(tiles)))
        mon.key("esc", wait=0.8)
        return False
    # `[START64] grid apps=<n> cells=<k>` 之后才是 exec 列表（第一个前面没有 '|'）
    g = re.search(r"\[START64\] grid apps=(\d+) cells=(\d+)(.*)$", grid)
    cells = [c.strip() for c in g.group(3).split("|")] if (g and g.group(3).strip()) else []
    print("[open] 开始菜单固定网格（apps=%s cells=%s）：%s"
          % (g.group(1) if g else "?", g.group(2) if g else "?", cells[:8]))
    idx = -1
    for k, c in enumerate(cells[:8]):
        if c == "/bin/store":
            idx = k
            break
    if idx < 0 or idx not in tiles:
        print("[open] 固定网格里没有 /bin/store（idx=%d，tiles=%s）" % (idx, sorted(tiles)))
        mon.key("esc", wait=0.8)
        return False
    x, y, w, h = tiles[idx]
    cx, cy = x + w // 2, y + h // 2
    print("[open] 点 tile idx=%d（/bin/store）中心 (%d,%d)（tile 矩形 %d,%d,%d,%d）"
          % (idx, cx, cy, x, y, w, h))
    if not move_to(mon, cur, serial, cx, cy, tol=4, passes=4):
        print("[open] 光标没走到 tile 中心")
        mon.key("esc", wait=0.5)
        return False
    mon.click(wait=1.2)
    return True


def open_store_by_terminal(mon):
    """**兜底**（会打 [warn]）：Win -> 数字 1（终端）-> 敲 run /bin/store。

    只在开始菜单那条路失败时用；本任务书要求零键盘，所以这条路一旦被用到，报告里必须写清楚。
    """
    print("  [warn] 落到兜底路径：终端里敲 `run /bin/store`（本应走开始菜单 tile 点击）")
    mon.key("meta_l", wait=1.5)
    mon.key("esc", wait=0.6)
    mon.key("meta_l", wait=1.5)
    mon.key("1", wait=3.0)
    for ch in "run /bin/store":
        mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.18)
    mon.key("ret", wait=1.5)


def drag_window_to_left(mon, cur, serial, rect, want_x=0):
    """按标题栏把窗口挪到 want_x（拖拽；松手后以 `[WM] drag end pos=` 为准）。

    为什么必须先挪：5 列要 w>=1248，而抓边带在**窗口右下角**、光标最远只能到 x=1279
    （内核 mouse_set_bounds）。窗口居中在 x=190 时，右下角最多只能拖到 w=1090（4 列）——
    那是几何事实，不是判据错。所以先按标题栏把窗口贴到左边。
    """
    fx, fy = rect[0], rect[1]
    px, py = fx + 120, fy + 12          # y-fy = 12：> 6（避开上边缩放带）、< 22（拖动带）
    if not move_to(mon, cur, serial, px, py, tol=2, passes=4):
        print("[drag] 光标没走到标题栏 (%d,%d)" % (px, py))
        return False
    before = len(qh.read_log(serial))
    mon.send("mouse_button 1", wait=0.4)
    cur.goto(mon, px - (fx - want_x), py)      # 位移 = -(fx-want_x)
    time.sleep(0.5)
    mon.send("mouse_button 0", wait=0.8)
    txt = qh.read_log(serial)[before:]
    pos = None
    for l in txt.splitlines():
        m = re.search(r"\[WM\] drag end id=\d+ pos=(-?\d+),(-?\d+) moved=(\d+)", l)
        if m:
            pos = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
    print("[drag] 标题栏拖动 -> %s" % (str(pos) if pos else "（没看到 [WM] drag end）"))
    return (pos is not None) and (pos[2] >= 1)


def current_size(lines, geom, default=None):
    """窗口的**当前**客户区尺寸：取最后一条 `[STORE] resize w= h=`；没有就退回开机尺寸。"""
    rs = resize_lines(lines)
    if rs:
        return rs[-1]["w"], rs[-1]["h"]
    if default:
        return default
    return geom["ST_W"], geom["ST_H"]


def drag_corner(mon, cur, serial, rect, cur_w, cur_h, target_w, geom):
    """按住窗口**右下角**抓边带 -> 只做水平位移（保 h），直到内核报的 surface w 到 target_w。

    反馈用**内核侧**的 `[WL64] surface resize id=… to=WxH`（kernel/wl64.cpp:1802）：
    每一成功步都打一行、没有节流（wm 的 `resize move` 行按 4 px 节流，会滞后），
    所以这个闭环用它是无歧义的。步长 <= 10 px（guest 每包 1.7 倍、累加器上限 96 px）。
    ★ 抓边点必须按**当前**尺寸算（rect[2]/rect[3] 是 `[WM] surf` 那行 = 开机 900x560，
      拖过之后就不再是当前值了 —— 用错就会按到窗口中间，`[WM] resize begin` 永远不出现）。
    返回 (ok, 说明)。
    """
    grip = 4                                    # 离右下角 4 px（抓边带 6 px）=> 稳落在带内
    px, py = rect[0] + cur_w - grip, rect[1] + cur_h - grip
    moved = False
    for attempt in range(3):
        if not move_to(mon, cur, serial, px, py, tol=2, passes=5):
            print("[resize] 第 %d 次：光标没走到右下角 (%d,%d)" % (attempt + 1, px, py))
            continue
        before = len(qh.read_log(serial).splitlines())      # ★ 行号（不是字符数）
        mon.send("mouse_button 1", wait=0.5)
        lns = qh.read_log(serial).splitlines()
        begins = [l for l in lns[before:] if "[WM] resize begin" in l]
        if not begins:
            mon.send("mouse_button 0", wait=0.4)
            print("[resize] 第 %d 次：没有 [WM] resize begin（抓边带没命中，收 1 px 再试）"
                  % (attempt + 1))
            px += 1
            py += 1
            continue
        print("[resize] %s" % begins[0].strip()[:120])
        moved = True
        break
    if not moved:
        return False, "三次都没命中抓边带（没有 [WM] resize begin）"

    ok_steps = 0
    # cur_w/cur_h 由调用方按日志里的**当前**尺寸传进来（见 current_size），这里不重新猜。
    i0 = len(qh.read_log(serial).splitlines())
    # ★ 每步只发一次位移，并且**等商店自己把这一帧的 resize 处理完**（`[STORE] resize` 行数 +1）
    #   才发下一步。为什么必须这样等：R6 要求"每次列数变化跟随恰好一次整窗 damage"，而
    #   store_main.c:213 的 wl_display_dispatch(16, evs, 32) 一帧最多吃 16 个事件 —— 两步挤进同一帧
    #   时只有一次 st_flush，前后两条 resize 行会共用同一条 damage（判据变成"两列变化只有一片 damage"）。
    #   逐步同步之后 resize 行与 damage 行严格 1:1，判据才无歧义。
    for _step in range(160):
        lns = qh.read_log(serial).splitlines()
        cand = [r for r in wl64_resize_lines(lns) if r["i"] >= i0]
        if cand:
            cur_w = cand[-1]["w"]
        delta = int(target_w) - cur_w
        if abs(delta) <= 1:
            break
        step_px = max(-10, min(10, delta))
        dx = int(round(step_px / 1.7))
        if dx == 0:
            dx = 1 if step_px > 0 else -1
        n_wl = len([r for r in wl64_resize_lines(lns) if r["i"] >= i0])
        n_st = len([r for r in resize_lines(lns) if r["i"] >= i0])
        mon.move(dx, 0, wait=0.15)
        cur.x = max(0, min(1279, cur.x + int(dx * 1.7)))
        t0 = time.time()
        while time.time() - t0 < 6.0:          # 等这一次落到商店那一帧（内核行 + 商店行都 +1）
            lns2 = qh.read_log(serial).splitlines()
            more_wl = len([r for r in wl64_resize_lines(lns2) if r["i"] >= i0]) > n_wl
            more_st = len([r for r in resize_lines(lns2) if r["i"] >= i0]) > n_st
            if more_wl and more_st:
                ok_steps += 1
                break
            time.sleep(0.12)
    mon.send("mouse_button 0", wait=0.7)
    lns = qh.read_log(serial).splitlines()
    cand = [r for r in wl64_resize_lines(lns) if r["i"] >= i0]
    final = cand[-1]["w"] if cand else -1
    ends = [l for l in lns[i0:] if "[WM] resize end" in l]
    return (abs(int(target_w) - final) <= 3), \
        "target_w=%d 内核最终 w=%d 成功步数=%d %s" % (
            target_w, final, ok_steps, ends[-1].strip()[:90] if ends else "（没有 resize end）")


def window_rect(lines, surf_id):
    """商店窗口的屏上矩形：x,y 取 `[WM] place pos=`（或 `[WM] drag end pos=`），w,h 取最近的状态。"""
    x = y = None
    for l in lines:
        m = re.search(r"\[WM\] place id=%d pos=(-?\d+),(-?\d+)" % surf_id, l)
        if m:
            x, y = int(m.group(1)), int(m.group(2))
    for l in lines:
        m = re.search(r"\[WM\] drag end id=%d pos=(-?\d+),(-?\d+)" % surf_id, l)
        if m:
            x, y = int(m.group(1)), int(m.group(2))
    w = h = None
    for l in lines:
        m = re.search(r"\[WM\] surf id=%d\b.*rect=(-?\d+),(-?\d+),(\d+),(\d+)" % surf_id, l)
        if m:
            x = int(m.group(1)) if x is None else x
            y = int(m.group(2)) if y is None else y
            w, h = int(m.group(3)), int(m.group(4))
    return None if None in (x, y, w, h) else (x, y, w, h)


# ---------------------------------------------------------------- --build-only 自检
def self_check_fixture(img, task, lnk, pkgs, sources):
    """夹具侧自检（需要构建产物已经造出来）。pkgs = <repo>/Packages。"""
    print("\n[自检] 夹具（合成数据；不启动 QEMU）")
    check("夹具盘已生成", os.path.isfile(img) and os.path.getsize(img) > 0,
          "%d B" % (os.path.getsize(img) if os.path.isfile(img) else -1))
    pk = open(pkgs, encoding="utf-8").read()
    check("Packages 里有 %d 条 stanza（一行 5 列要够）" % PKG_COUNT,
          pk.count("Package:") == PKG_COUNT, "%d 条" % pk.count("Package:"))
    bodies = [fn for fn in os.listdir(os.path.dirname(pkgs))
              if fn.endswith(".vpm") or fn.endswith(".deb")]
    check("仓库目录里 0 个包体（24 条只能索引、一个都装不了 —— 本用例不许装）",
          not bodies, "包体：%s" % (bodies[:3] if bodies else "无"))
    check("sources.list 一条 file:// 源",
          open(sources, encoding="utf-8").read().count("type=") == 1)
    lk = open(lnk, encoding="utf-8").read()
    check("store.lnk 带 exec=/bin/store（开始菜单能扫到）", "exec=/bin/store" in lk,
          lk.replace("\n", " "))
    tk = open(task, encoding="utf-8").read()
    check("任务文件：一个 cats 同步标记 + 足够长的拖拽窗口 + R9 的两条伪造尺寸",
          tk.count("\ncats") == 1 and "wait 600000" in tk
          and "resize 0 560" in tk and "resize 4000 4000" in tk,
          tk.replace("\n", " | ")[:150])


def self_check_pure(geom):
    """判据函数自证（**不需要**任何构建产物 —— 合成日志 + 合成像素）。"""
    print("\n[自检] 判据函数（合成数据；不启动 QEMU）")
    # ---- 列数/行数公式（st.h:79-85 / st.h:122 的契约表）----
    table = {900: 3, 1000: 3, 1100: 4, 1248: 5, 1280: 5, 612: 2, 611: 1, 320: 1}
    bad = [(w, st_cols(w, geom), c) for w, c in table.items() if st_cols(w, geom) != c]
    check("st_cols(w) 逐值对表（900→3 1000→3 1100→4 1248→5 1280→5 612→2 611→1 320→1）",
          not bad, "不符：%s" % bad if bad else "8/8 一致")
    check("rows_vis(h)：560→3 / 555→3 / 590→4（高度不变时行数不变）",
          rows_vis(560, geom) == 3 and rows_vis(555, geom) == 3 and rows_vis(590, geom) == 4,
          "%d/%d/%d" % (rows_vis(560, geom), rows_vis(555, geom), rows_vis(590, geom)))

    # ---- 解析器自证 ----
    synth = [
        "[STORE] resize w=900 h=560 cols=3 cards=9 px=504000 changed=1",   # 0
        "[STORE] damage n=1 x0=0 y0=0 x1=900 y1=560 area=504000 full=1",   # 1
        "[STORE] resize w=1000 h=560 cols=3 cards=9 px=560000 changed=0",  # 2
        "[STORE] damage n=3 x0=0 y0=0 x1=1000 y1=560 area=560000 full=1",  # 3
        "[WL64] surface resize id=7 pid=31 from=900x560 to=1000x560 px=560000 cap=1048576 shm=4194304 notify=1",
        "[WM] resize begin id=7 dir=br from=900x560",
    ]
    rl = resize_lines(synth)
    dm = damage_lines(synth)
    wl = wl64_resize_lines(synth)
    check("自检 ① resize 行解析（w/h/cols/cards/px/changed）",
          len(rl) == 2 and rl[0]["px"] == 504000 and rl[1]["changed"] == 0 and rl[1]["cols"] == 3,
          str([(r["w"], r["cols"], r["changed"]) for r in rl]))
    check("自检 ② damage 行解析（n/矩形/area/full）",
          len(dm) == 2 and dm[1]["n"] == 3 and dm[1]["x1"] == 1000 and dm[1]["full"] == 1,
          str([(d["n"], d["area"], d["full"]) for d in dm]))
    check("自检 ③ 内核侧 resize 行解析（to=/px=/cap=）",
          len(wl) == 1 and wl[0]["w"] == 1000 and wl[0]["cap"] == 1048576, str(wl))
    pairs = damage_after(rl, dm)
    ok1 = pairs[0][1] is not None and pairs[0][1]["n"] <= 2 and pairs[0][1]["full"] == 1
    ok0 = pairs[1][1] is not None and pairs[1][1]["n"] >= 3
    check("自检 ④ changed=1 -> n<=2 整窗 damage；changed=0 -> n>=3（离散矩形）",
          ok1 and ok0, "changed=1: n=%s；changed=0: n=%s"
          % (pairs[0][1]["n"] if pairs[0][1] else "-", pairs[1][1]["n"] if pairs[1][1] else "-"))
    # 负例：changed=1 却走了 changed=0 那条路（n=3）-> 判据必须抓出来
    neg = [("[STORE] resize w=1100 h=560 cols=4 cards=12 px=616000 changed=1", None),
           ("[STORE] damage n=3 x0=0 y0=0 x1=1100 y1=560 area=616000 full=1", None)]
    rl2 = resize_lines([x[0] for x in neg])
    dm2 = damage_lines([x[0] for x in neg])
    p2 = damage_after(rl2, dm2)
    check("自检 ⑤ changed=1 却 n=3（走了 unchanged 分支）会被抓出来",
          p2[0][1] is not None and p2[0][1]["n"] > 2, "n=%s" % (p2[0][1]["n"] if p2[0][1] else "-"))

    # ---- 像素判据自证：合成一张 1280x200 的"屏幕"，按公式贴卡片 ----
    def synth_screen(cols, w=1280, h=200, card_h=112):
        buf = bytearray()
        row = bytes(CO_BG) * w
        for _y in range(h):
            buf += row
        xs = expected_card_x(0, cols, geom)
        for y in range(0, card_h):
            for x0 in xs:
                for x in range(x0, x0 + geom["ST_CARD_W"]):
                    if 0 <= x < w:
                        o = (y * w + x) * 3
                        buf[o:o + 3] = bytes((0x1E, 0x22, 0x2B))
        return bytes(buf), w, h

    def runs_of(cols):
        buf, sw, shh = synth_screen(cols)
        return card_runs(buf, sw, shh, 68, geom["ST_SIDE_W"] + 1, sw - 1)

    for cols in (3, 4, 5):
        ok, why = judge_card_runs(runs_of(cols), 0, cols, geom)
        check("自检 ⑥ 合成 %d 列的屏幕 -> 段数/左边缘序列对得上公式" % cols, ok, why)
    ok3 = judge_card_runs(runs_of(3), 0, 5, geom)
    ok4 = judge_card_runs(runs_of(4), 0, 5, geom)
    ok5 = judge_card_runs(runs_of(5), 0, 5, geom)
    check("自检 ⑦ 3 列 / 4 列的屏幕按 5 列判 -> 必须判 FAIL（判据不会假绿）",
          (not ok3[0]) and (not ok4[0]), "3 列：%s｜4 列：%s" % (ok3[1], ok4[1]))
    check("自检 ⑧ 5 列的屏幕按 5 列判 -> 通过", ok5[0], ok5[1])

    # ---- R9 解析器自证（合成日志；这些函数是 R9/R10b 的唯一入口）----
    r9synth = [
        "[STORE] task line=2 cmd=cats arg=-",
        "[STORE] task line=3 cmd=resize arg=0 560",
        "[STORE] resize reject reason=invalid want=0x560 px=0 cap=1048576",
        "[STORE] task line=4 cmd=resize arg=4000 4000",
        "[STORE] resize reject reason=overflow want=4000x4000 px=16000000 cap=1048576",
        "[STORE] task line=5 cmd=wait arg=600000",
    ]
    tl9 = task_lines(r9synth)
    rj9 = resize_rejects(r9synth)
    tz9 = [t for t in tl9 if t["cmd"] == "resize" and t["arg"] == "0 560"]
    th9 = [t for t in tl9 if t["cmd"] == "resize" and t["arg"] == "4000 4000"]
    check("自检 ⑨ task 行解析：resize 的两个参数逐字取到、两条 resize 的行号相邻",
          len(tl9) == 4 and bool(tz9) and bool(th9) and th9[0]["n"] == tz9[0]["n"] + 1,
          str([(t["n"], t["cmd"], t["arg"]) for t in tl9]))
    check("自检 ⑩ reject 行解析：invalid want=0x560 px=0 / overflow want=4000x4000 px=16000000",
          len(rj9) == 2 and rj9[0]["reason"] == "invalid" and rj9[0]["want"] == "0x560"
          and rj9[0]["px"] == 0 and rj9[1]["reason"] == "overflow"
          and rj9[1]["want"] == "4000x4000" and rj9[1]["px"] == 16000000
          and rj9[1]["cap"] == 1048576,
          str([(r["reason"], r["want"], r["px"], r["cap"]) for r in rj9]))
    check("自检 ⑪ 负例：正常 resize 行不会被当成 reject（reject 解析器不制造假阳）",
          resize_rejects(["[STORE] resize w=900 h=560 cols=3 cards=9 px=504000 changed=1"]) == []
          and task_lines(["[STORE] task end lines=7"]) == [],
          "正常行/收尾行都解析成空")


# ---------------------------------------------------------------- 主流程
def main():
    print("store_resize64_test: 窗口自适应网格（3/4/5 列）的实机验收 —— "
          "QEMU + 开始菜单启动 + 任务文件 + 鼠标拖角")
    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("vpm/vpm.elf", os.path.join(BUILD, "vpm", "vpm.elf")),
            ("store/store.elf", os.path.join(BUILD, "store", "store.elf")),
            ("wm.elf", os.path.join(BUILD, "wm.elf"))]
    bad = [rel for rel, p in need if not os.path.isfile(p)]
    for fn, _vol, _mode in FONT_FILES:
        if not font_host(fn):
            bad.append("font_%s（build/ 或 build64/）" % fn)
    if bad:
        sys.stderr.write("缺构建产物：%s\n"
                         "  先跑 bash build64.sh（store.elf 由 user/store/build_store.sh 产出）\n"
                         % ", ".join(bad))
        return 2
    if not BUILD_ONLY and not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    geom = store_geometry()
    tmp = tempfile.mkdtemp(prefix="store_resize64_")
    img = os.path.join(tmp, "resize64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    pkgs = None                     # 由 write_repo_dir 填（= <tmp>/repo/Packages）
    sources = os.path.join(tmp, "sources.list")
    task = os.path.join(tmp, "store_task.txt")
    lnk = os.path.join(tmp, "store.lnk")
    repo, pkgs = write_repo_dir(os.path.join(tmp, "repo"))
    write_sources_list(sources)
    write_task_file(task)
    write_store_lnk(lnk)
    print("[0] 夹具：仓库目录 %s（只有 Packages、0 个包体）+ /apps/store.lnk + 任务文件" % repo)

    if not build_fixture(img, repo, sources, task, lnk):
        sys.stderr.write("夹具盘构建失败\n")
        shutil.rmtree(tmp, ignore_errors=True)
        return 2

    if BUILD_ONLY:
        self_check_fixture(img, task, lnk, pkgs, sources)
        self_check_pure(geom)
        print("\nstore_resize64_test --build-only：夹具与判据代码自检完成（未启动 QEMU）")
        total = PASS + FAIL
        print("store_resize64_test: %d/%d PASS%s"
              % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
        if FAIL:
            print("失败项： " + ", ".join(FAILED))
        if KEEP:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if not FAIL else 1

    proc = mon = None
    cur = None
    states = []
    try:
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port)
        cur = sm().Cursor()
        print("[1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                            timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R1 启动并进入桌面（[GUI64] ready）", ok, "登录界面/桌面"):
            return 1

        # ---- R2 用开始菜单拉起商店（零键盘）----
        print("[2] 开始菜单 -> 点「应用商店」tile（鼠标；零键盘）")
        clicked = open_store_by_startmenu(mon, cur, serial, TIMEOUT)
        if not clicked:
            open_store_by_terminal(mon)
        ok = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] surf id=", 300, proc)
        # ★ 先等任务文件的 cats 同步标记（= 首屏已经画过一帧、合成器也已把 [WM] surf 行打出来），
        #   再一次性判定 R2/R3/R4 —— 否则 [WM] surf 那行可能比 [STORE] surf 晚一帧，R3c 会假红。
        ok_cats = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] cats ", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()

        # ---- R2 商店真的起来了 ----
        check("R2 商店起来了（[STORE] ver=1 pid=）", "[STORE] ver=1 pid=" in data,
              pick(lines, "[STORE] ver=1"))
        check("R2b 开始菜单 tile 路径有打点（[START64] launch … via=tile）",
              any("[START64] launch" in l and "via=tile" in l for l in lines),
              pick(lines, "[START64] launch"))

        # ---- R3 表面 / 合成器 / 窗口矩形 ----
        surf = [l for l in lines if "[STORE] surf id=" in l]
        sid = -1
        if surf:
            m = re.search(r"\[STORE\] surf id=(-?\d+)", surf[0])
            sid = int(m.group(1)) if m else -1
        check("R3 [STORE] surf id=… w=900 h=560 … map=0（开机尺寸）",
              bool(surf) and any(tok(l, "w=900") and tok(l, "h=560") and tok(l, "map=0")
                                 for l in surf),
              surf[0] if surf else "（未出现）")
        check("R3b [STORE] wm path=/lib/wm.elf pid=",
              "[STORE] wm path=/lib/wm.elf pid=" in data, pick(lines, "[STORE] wm path="))
        rect = window_rect(lines, sid) if sid > 0 else None
        check("R3c 合成器给出窗口矩形（[WM] surf id=%d rect=x,y,w,h）" % sid, rect is not None,
              "[WM] surf %s" % (rect,))
        if rect is None:
            print("  [info] 拿不到窗口矩形：像素判据无法定位卡片（后续像素项会判 FAIL）")

        # ---- R4 开机态网格（常量同步：card=200x112；数据与 R2/R3 同一次读取）----
        grids = [l for l in lines if "[STORE] grid " in l]
        g0 = [l for l in grids if tok(l, "cols=3") and tok(l, "rows=3")
              and tok(l, "card=200x112") and tok(l, "gap=12") and tok(l, "page=24")]
        check("R4 [STORE] grid cols=3 rows=3 card=200x112 gap=12 page=24（开机态 + 常量同步）",
              bool(g0), g0[-1] if g0 else (grids[-1] if grids else "（未出现 grid 行）"))
        check("R4b 任务文件的同步标记：任务命令 cats 打了一行（界面已画过一帧）",
              ok_cats and "[STORE] cats " in data, pick(lines, "[STORE] cats "))
        if not ok_cats:
            print("  [warn] 没等到 cats 同步标记，仍继续（下面的拖拽判据不依赖它）")
        if rect is None:
            check("R5..R13 拖右下角（需要窗口矩形）", False,
                  "拿不到 [WM] surf rect，拖角与像素判据都无从下手")
            return 1

        # ---- 把窗口贴到左边（5 列需要 w>=1248，见 drag_window_to_left 的注释）----
        if rect:
            drag_window_to_left(mon, cur, serial, rect)
            lines = qh.read_log(serial).splitlines()
            r2 = window_rect(lines, sid)
            if r2:
                rect = r2
            print("[3] 窗口矩形（拖动后）：%s" % (rect,))

        # ---- 拖右下角：六态 + 反向对照 ----
        # 每次 drag 的期望：(名字, 目标 w, 期望 cols, 该次拖拽里 changed=1 的 cols 序列, 是否截图)
        plan = [
            ("D1 缩到 700（2 列）",      700,  2, [2],    False),
            ("D2 放到 900（3 列）",      900,  3, [3],    True),
            ("D3 放到 1100（4 列）",     1100, 4, [4],    True),
            ("D4 放到 1255（5 列）",     1255, 5, [5],    True),
            ("D5 缩回 900（3 列）",      900,  3, [4, 3], True),
            ("D6 加宽到 1000（列数不变）", 1000, 3, [],     False),
            ("D7 缩到 560（1 列）",      560,  1, [2, 1], False),
            ("D8 放到 700（2 列，回补）",  700,  2, [2],    False),
        ]
        for (name, want_w, want_cols, changes, shot) in plan:
            lines = qh.read_log(serial).splitlines()
            r = window_rect(lines, sid) or rect
            cw0, ch0 = current_size(lines, geom, (rect[2], rect[3]))
            i0 = len(lines)
            ok, why = drag_corner(mon, cur, serial, r, cw0, ch0, want_w, geom)
            print("[4] %s（当前 %dx%d）：%s" % (name, cw0, ch0, why))
            # 等这条 resize 的 damage 落下来（同一帧/下一帧），再记 i1
            deadline = time.time() + 12
            i1 = i0
            while time.time() < deadline:
                lns = qh.read_log(serial).splitlines()
                rs = [x for x in resize_lines(lns) if x["i"] >= i0]
                dm = [x for x in damage_lines(lns) if x["i"] >= i0]
                if rs and dm and dm[-1]["i"] > rs[-1]["i"]:
                    i1 = dm[-1]["i"]
                    break
                time.sleep(0.4)
            st = {"name": name, "i0": i0, "i1": i1, "want_w": want_w,
                  "want_cols": want_cols, "changes": changes, "shot": None, "drag_ok": ok}
            if shot:
                path = os.path.join(tmp, "shot_%d_%d.ppm" % (want_cols, len(states)))
                if screendump(mon, path):
                    st["shot"] = path
                print("  [像素] 截图 %s（%s）"
                      % (os.path.basename(path), "ok" if st["shot"] else "失败"))
                time.sleep(1.0)
            states.append(st)

        # ---- 最后一次拖拽之后：悬停 + 滚轮（只该有局部 damage）----
        lines = qh.read_log(serial).splitlines()
        rect = window_rect(lines, sid) or rect
        i_after_drags = len(lines)
        if rect:
            cx = rect[0] + geom["ST_SIDE_W"] + geom["ST_PAD"] + 20
            cy = rect[1] + geom["ST_TOP_H"] + geom["ST_PAD"] + 40
            move_to(mon, cur, serial, cx, cy, tol=4, passes=4)
            move_to(mon, cur, serial, cx + geom["ST_CARD_W"] + 40, cy, tol=4, passes=4)
            mon.send("mouse_move 0 0 -1", wait=0.4)     # 滚轮：QEMU HMP 的第三参数 = dz
            mon.send("mouse_move 0 0 -1", wait=1.2)
        time.sleep(1.0)

        # ================= 判据 =================
        data = qh.read_log(serial)
        lines = data.splitlines()
        rs_all = resize_lines(lines)
        dmg_all = damage_lines(lines)
        wl_all = wl64_resize_lines(lines)
        pairs = damage_after(rs_all, dmg_all)
        print("\n---- 日志概览 ----")
        print("  [STORE] resize 行 %d 条；changed=1 的 %d 条；damage 行 %d 条；"
              "[WL64] surface resize %d 条"
              % (len(rs_all), len([r for r in rs_all if r["changed"] == 1]),
                 len(dmg_all), len(wl_all)))

        # ---- R5 四态 ----
        # 四态 = D2(900/3) D3(1100/4) D4(1255/5) D5(缩回 900/3)
        four = [s for s in states if s["name"][:2] in ("D2", "D3", "D4", "D5")]
        seq = []
        for st in four:
            in_phase = [r for r in rs_all if st["i0"] <= r["i"] <= st["i1"]]
            chg = [r for r in in_phase if r["changed"] == 1]
            last = in_phase[-1] if in_phase else None
            exp_rows = rows_vis(last["h"], geom) if last else -1
            ok_state = (last is not None and last["cols"] == st["want_cols"]
                        and abs(last["w"] - st["want_w"]) <= 4
                        and last["px"] == last["w"] * last["h"]
                        and last["cards"] == last["cols"] * exp_rows)
            check("R5 %s：收尾 resize w=%d±4 cols=%d cards=%d*%d px=w*h"
                  % (st["name"], st["want_w"], st["want_cols"], st["want_cols"], exp_rows),
                  ok_state, last["line"] if last else "（该次拖拽没有 resize 行）")
            chg_cols = [r["cols"] for r in chg]
            check("R5b %s：changed=1 的 cols 序列 == %s" % (st["name"], st["changes"]),
                  chg_cols == st["changes"],
                  "实际 %s（%s）" % (chg_cols, [(r["w"], r["cols"]) for r in chg][:6]))
            chg_last = [r for r in chg if r["cols"] == st["want_cols"]]
            seq.append(chg_last[-1]["cols"] if chg_last else None)
        check("R5c 四态的 changed=1 cols 依次 = 3 / 4 / 5 / 3", seq == [3, 4, 5, 3], str(seq))
        # ★ R5d（覆盖全部 8 次拖拽，含 2 列/1 列/列数不变三条反向路径）：
        #   每次拖拽里 changed=1 的 cols 序列必须**恰好**等于该拖拽跨过的列数边界序列。
        bad_seq = []
        for st in states:
            in_phase = [r for r in rs_all if st["i0"] <= r["i"] <= st["i1"]]
            got = [r["cols"] for r in in_phase if r["changed"] == 1]
            if got != st["changes"]:
                bad_seq.append((st["name"], got, st["changes"]))
        check("R5d 8 次拖拽的 changed=1 cols 序列都对得上拖拽路径",
              bool(states) and not bad_seq, "%d 次不符：%s" % (len(bad_seq), bad_seq[:3]))

        # ---- R6 每次列数变化 -> 恰好一次整窗 damage ----
        viol = []
        for r, d in pairs:
            if r["changed"] != 1:
                continue
            if d is None:
                viol.append((r["line"].strip()[:70], "后面没有 damage 行"))
                continue
            if not (d["x0"] == 0 and d["y0"] == 0 and d["x1"] == r["w"] and d["y1"] == r["h"]
                    and d["area"] == r["w"] * r["h"] and d["full"] == 1 and d["n"] <= 2):
                viol.append((r["line"].strip()[:70], d["line"].strip()[:90]))
        check("R6 每条 changed=1 之后恰好一条整窗 damage（x0/y0=0 x1=w y1=h area=w*h full=1 n<=2）",
              not viol, "%d 条不合规：%s" % (len(viol), viol[:3]))

        # ---- R7 列数不变的加宽：changed=0 且没有整窗 st_dirty_add（n>=3）----
        st6 = [s for s in states if s["name"][:2] == "D6"]
        ok7 = False
        detail7 = "（没有 D6 阶段）"
        if st6:
            ph = [r for r in rs_all if st6[0]["i0"] <= r["i"] <= st6[0]["i1"]]
            chg = [r for r in ph if r["changed"] == 1]
            last = ph[-1] if ph else None
            dd = None
            if last:
                for d in dmg_all:
                    if d["i"] > last["i"]:
                        dd = d
                        break
            ok7 = (bool(ph) and not chg and last["cols"] == 3
                   and abs(last["w"] - 1000) <= 4 and dd is not None and dd["n"] >= 3)
            detail7 = ("changed=1 出现 %d 条；收尾 %s；其后 damage %s"
                       % (len(chg), last["line"].strip()[:80] if last else "-",
                          dd["line"].strip()[:90] if dd else "（没有）"))
        check("R7 900->1000 列数不变：changed=0 且其后 damage 的 n>=3（无整窗 st_dirty_add）",
              ok7, detail7)

        # ---- R8 反向对照 ①：2 列 / 1 列 ----
        for tag, want_w, want_cols in (("D1", 700, 2), ("D7", 560, 1)):
            ph_st = [s for s in states if s["name"][:2] == tag]
            ph = [r for r in rs_all if ph_st and ph_st[0]["i0"] <= r["i"] <= ph_st[0]["i1"]]
            last = ph[-1] if ph else None
            okc = (last is not None and last["cols"] == st_cols(last["w"], geom)
                   and last["cols"] == want_cols and abs(last["w"] - want_w) <= 4
                   and 0 < last["px"] <= geom["ST_CAP_PX"])
            check("R8 %s 反向对照：w=%d -> cols=%d（== st_cols(w)），px 不溢出"
                  % (tag, want_w, want_cols), okc,
                  last["line"] if last else "（没有 resize 行）")

        # ---- R9 反向对照 ②：任务文件伪造非法尺寸（v0.14.2 的取证通道；不再是 UNVERIFIED）----
        # 依据：st_task.c 的 `resize <w> <h>` 把两个参数**原样**下传 st_action_resize（与内核
        #   V64_WL_EV_RESIZE 同一个入口），由它拒并打
        #   `[STORE] resize reject reason=<invalid|overflow> want=WxH px=N cap=1048576`。
        # 判据三件事：① 两个参数都到了分发层（task 行的 arg 原文 + 行号相邻）；
        #   ② 校验层如实拒绝（两条 reject 行的每个字段）；③ 拒绝时**没走内核、没动画布**
        #   （没有 `[STORE] resize w=0 / w=4000` 这种"成功"行，两条 reject 之间没有
        #   `[WL64] surface resize`）。
        tl = task_lines(lines)
        rz = [t for t in tl if t["cmd"] == "resize"]
        t_zero = [t for t in rz if t["arg"] == "0 560"]
        t_huge = [t for t in rz if t["arg"] == "4000 4000"]
        check("R9 任务文件把两个参数都下到分发层（task line=<n> cmd=resize arg=0 560 / arg=4000 4000）",
              bool(t_zero) and bool(t_huge)
              and t_huge[0]["n"] == t_zero[0]["n"] + 1
              and t_huge[0]["i"] > t_zero[0]["i"],
              "全部 resize 任务行 %s"
              % [(t["n"], t["arg"], t["line"].strip()[:60]) for t in rz][:4])
        rej = resize_rejects(lines)
        inv = [r for r in rej if r["reason"] == "invalid" and r["want"] == "0x560"
               and r["px"] == 0 and r["cap"] == geom["ST_CAP_PX"]]
        ovf = [r for r in rej if r["reason"] == "overflow" and r["want"] == "4000x4000"
               and r["px"] == 16000000 and r["cap"] == geom["ST_CAP_PX"]]
        check("R9b 非法尺寸 0x560 -> resize reject reason=invalid want=0x560 px=0 cap=%d"
              % geom["ST_CAP_PX"], len(inv) == 1,
              inv[0]["line"].strip()[:140] if inv
              else (str([r["line"].strip()[:110] for r in rej][:3]) if rej else "（没有 reject 行）"))
        check("R9c 溢出 4000x4000 -> resize reject reason=overflow want=4000x4000 px=16000000 cap=%d"
              % geom["ST_CAP_PX"], len(ovf) == 1,
              ovf[0]["line"].strip()[:140] if ovf
              else (str([r["line"].strip()[:110] for r in rej][:3]) if rej else "（没有 reject 行）"))
        bad_w0 = [l for l in lines if "[STORE] resize w=0 " in l]
        bad_w4k = [l for l in lines if "[STORE] resize w=4000 " in l]
        check("R9d 负向：没有 `[STORE] resize w=0 ` / `[STORE] resize w=4000 `（拒绝 = 画布一个像素都没动）",
              not bad_w0 and not bad_w4k,
              "w=0 命中 %d 条 / w=4000 命中 %d 条：%s"
              % (len(bad_w0), len(bad_w4k), [l.strip()[:90] for l in (bad_w0 + bad_w4k)[:2]]))
        if inv and ovf:
            r9i = sorted([inv[0]["i"], ovf[0]["i"]])
            wl_inside = [w["line"].strip()[:120] for w in wl_all if r9i[0] < w["i"] < r9i[1]]
        else:
            wl_inside = []
        check("R9e 两条 reject 之间没有 [WL64] surface resize（没走内核、没动画布）",
              bool(inv) and bool(ovf) and not wl_inside,
              "区间 [%s]；命中 %d 条：%s"
              % ("%d..%d" % (r9i[0], r9i[1]) if (inv and ovf) else "无锚点",
                 len(wl_inside), wl_inside[:2]))

        # ---- R10 px 预算 / 内核见证 / 无 overflow / 无 FAILED ----
        px_bad = [r["line"].strip()[:70] for r in rs_all
                  if not (0 < r["px"] <= geom["ST_CAP_PX"])]
        check("R10 所有 resize 行 0 < px <= %d（ST_CAP_PX）" % geom["ST_CAP_PX"],
              bool(rs_all) and not px_bad, "%d 条越界：%s" % (len(px_bad), px_bad[:3]))
        # ★ R10b（v0.14.2 收窄，**不删也不放宽**）：R9 用任务文件**故意**造了一条 overflow
        #   reject（4000x4000），所以这里只把「R9 锚点所在的区间」排除掉 —— 锚点 = 那两条
        #   reject 行（reason=invalid want=0x560 / reason=overflow want=4000x4000）的行号区间。
        #   区间**之外**任何一条 overflow reject 仍然判 FAIL（没有放宽成"只要不崩就行"）；
        #   锚点缺失（R9 已经红了）时区间为空，这条退回原来的全量严格判据。
        r9_lo = r9_hi = -1
        if inv and ovf and t_zero and t_huge:
            r9_lo = min(inv[0]["i"], ovf[0]["i"])
            r9_hi = max(inv[0]["i"], ovf[0]["i"])
        rej_ovf = [r for r in rej
                   if r["reason"] == "overflow" and not (r9_lo <= r["i"] <= r9_hi)]
        check("R10b R9 锚点（行 %d..%d）之外不出现 [STORE] resize reject reason=overflow"
              % (r9_lo, r9_hi), not rej_ovf,
              "%d 条越界：%s" % (len(rej_ovf), [r["line"].strip()[:120] for r in rej_ovf[:2]]))
        wl_bad = [w for w in wl_all if w["px"] > w["cap"] or w["cap"] != geom["ST_CAP_PX"]]
        check("R10c 内核侧见证：至少一条 [WL64] surface resize … cap=1048576 且 px<=cap",
              bool(wl_all) and not wl_bad,
              "%d 条；首条：%s" % (len(wl_all), wl_all[0]["line"].strip()[:110] if wl_all else "-"))
        check("R10d 不出现 [WL64] surface resize FAILED",
              not [l for l in lines if "[WL64] surface resize FAILED" in l],
              pick(lines, "[WL64] surface resize FAILED"))
        check("R10e [WM] resize begin/end 成对（dir=br 的拖角，steps>=1）",
              len(wm_lines(lines, "begin")) >= 4 and len(wm_lines(lines, "end")) >= 4,
              "begin %d 条 / end %d 条；首条 begin：%s"
              % (len(wm_lines(lines, "begin")), len(wm_lines(lines, "end")),
                 wm_lines(lines, "begin")[0]["line"].strip()[:90]
                 if wm_lines(lines, "begin") else "-"))

        # ---- R11 之后只有局部 damage ----
        after = [d for d in dmg_all if d["i"] > i_after_drags]
        boot_area = geom["ST_W"] * geom["ST_H"]
        bad11 = [d["line"].strip()[:90] for d in after
                 if d["full"] != 0 or d["area"] >= boot_area]
        check("R11 最后一次拖拽之后（悬停 + 滚轮）每条 damage 都 full=0 且 area < %d" % boot_area,
              bool(after) and not bad11,
              "之后 %d 条 damage；越界 %d 条：%s" % (len(after), len(bad11), bad11[:3]))

        # ---- R12 焦点不被抢 ----
        fl = focus_lines(lines)
        i_first_resize = rs_all[0]["i"] if rs_all else -1
        focus_during = [f for f in fl if f["i"] > i_first_resize]
        check("R12 第一条 resize 之后不再出现 [EV64] focus（拉起商店那条除外）",
              not focus_during,
              "全程 focus %d 条；resize 之后 %d 条：%s"
              % (len(fl), len(focus_during), [f["line"].strip()[:70] for f in focus_during][:2]))

        # ---- R13 像素证据：四态卡片左边缘序列 ----
        print("\n---- R13 像素证据（卡片第一行的左边缘 x 序列）----")
        for st in four:
            lns = qh.read_log(serial).splitlines()
            if not st["shot"] or not os.path.isfile(st["shot"]):
                check("R13 %s 截图 + 列数像素判定" % st["name"], False, "没有截图")
                continue
            ph = [r for r in rs_all if st["i0"] <= r["i"] <= st["i1"]]
            last = ph[-1] if ph else None
            sw, sh_, px = probe().read_ppm(st["shot"])
            win_x = rect[0] if rect else 0
            dy = 4
            y = (rect[1] if rect else 0) + geom["ST_TOP_H"] + geom["ST_PAD"] + dy
            x0 = win_x + geom["ST_SIDE_W"] + 1
            x1 = (win_x + (last["w"] if last else 900))
            runs = card_runs(px, sw, sh_, y, x0, x1)
            ok, why = judge_card_runs(runs, win_x, st["want_cols"], geom)
            check("R13 %s 截图 %s：第一行卡片段数 == cols(%d) 且左边缘序列对公式"
                  % (st["name"], os.path.basename(st["shot"]), st["want_cols"]), ok, why)
            print("      [像素] 扫描线 screen_y=%d，窗口 x=%d，w=%s；段=%s"
                  % (y, win_x, (last["w"] if last else "-"), runs))

        # ---- R14 禁止项 ----
        for fb in FORBIDDEN:
            check("R14 不得出现 %s" % fb, fb not in data, "")

        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 60 行）----" % serial)
            for line in lines[-60:]:
                print("   | " + line[:220])
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        return 0 if not FAIL else 1
    finally:
        stop_vm(proc, mon)
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    rc = main()
    total = PASS + FAIL
    print("\nstore_resize64_test: %d/%d PASS%s"
          % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
    sys.exit(rc)
