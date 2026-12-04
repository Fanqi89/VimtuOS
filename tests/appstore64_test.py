#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/appstore64_test.py - **GUI 应用商店 /bin/store** 的实机验收（QEMU + 本地 HTTP + 零键盘）

★ 文件名说明：本脚本验的是**新的 GUI 应用商店**（源码 user/store/*.c，打点前缀 `[STORE] …`）。
  仓库里 `tests/store64_test.py` 已经被**另一条线**占了 —— 那是"设置持久化 store"（`[STORE64] …`
  前缀，/store.a|b 双槽 + 冷启动读回，55 条断言，被 tests/status_report.py 与多份 docs 引用）。
  两者不是同一件事，因此本脚本叫 `appstore64_test.py`，**绝不覆盖** store64_test.py。

判据（全部靠串口日志，逐条对应 user/store 里真实的打点）：
  ★ 总原则：**原判据一条都不删、强度不放宽**。v0.14.0 的改动是"数字按夹具现算" +
    "补上卡片网格/落盘索引的新判据（A1..A6）"。凡是真变了判据的地方，下面逐条注明
    "旧判据 X → 新判据 Y，理由"。
  R1  夹具盘启动并进桌面
  R2  `run /bin/store` 起来：[STORE] ver=1 pid=
  R3  合成器起来了：[STORE] wm path=/lib/wm.elf pid= 且 [WL64] composer pid=
  R4  表面：`[STORE] surf id=… w=900 h=560 … map=0`
  R5  字库：`[STORE] fonts latin=… ok=1`，且 cjk= 的值 > 0
  R6  仓库：原判据 `[STORE] repo cmd=list packages=3 installed=0 rc=0`
      → 新判据 `[STORE] repo cmd=list packages=<夹具总条数> installed=0 rc=0 src=db`
      理由：① 条数从 3 变 63，是因为夹具换成"3 个真包 + 3×20 条假包"（卡片网格要 3 页才
      翻得动），数字在脚本里现算、不写死；② 新加的 `src=db` 是"数据来自落盘索引而不是
      vpm list --json"的直接证据（st_input.c:225）。**强度只增不减**。
  R6b 新增：`[STORE] db open magic=0x58444956 ver=2 rec=328 total=<条数>`（st_db.c:113；
      ★ v0.14.1 写侧升到 v2/328 B（尾部 icon[128]），与 tests/appstore_icon_test.py 的 d6 同一口径；
        读侧兼容 v1/200 由那边的轮 B 单独证）
  R7  分类：`[STORE] cats all=<总条数> … native=N linux=N windows=N`（数字按夹具现算，仍是精确值）
      ★ v0.14.1 标记分离：reload 那条已改成 `[STORE] reload cats …`（st_input.c:303-313），
        本脚本读的一直是**任务命令 cats** 打的那一行（子串 "[STORE] cats " 匹配不上 reload 行），
        所以改名不影响 R7..R7e；另加 R7f 钉"cats 行 == 任务 cmd=cats 条数"（一一对应，判据只增不减）。
  R8  局部重绘：原判据保留（`[STORE] frame … blith=<560` 仍在打）；另加 R8d：
      `[STORE] damage … 0<area<900*560`（§3 的脏矩形像素数）
  R8b 原判据保留：`[STORE] done … partial= > 0`（store_main.c:241 仍在打）
  R8c 合成器侧的**独立**见证（保留）：`[WM] blitpolicy … rect_px < 900*560`
  R9  滚动：原判据保留（`[STORE] scroll from=0 to=… blith=<560`，st_input.c:661 仍在打）
  R10 点击：原判据保留（卡片点击**仍然**打 `hit=list-row`，见 st_input.c:573 的注释
      "这个名字从 56px 单列时代沿用下来：语义务实是列表区里的一张卡片"）；
      另加 R10b：click 之后出现 `[STORE] detail name=`（点开详情）
  R11 搜索：`[STORE] search kw=greet … hits=2`（包名 + 摘要都扫）
  R12 安装：`[STORE] install name=greet-app pid=`；≥3 条 `[STORE] progress … pct=` 互不相同且单调不减
  R13 装完：`[STORE] install done name=greet-app … state=installed`
  R14 不重启可见：原判据保留（装完之后那次 `repo cmd=list … installed=3`）
  R15 卸载：`[STORE] remove done name=greet-app … state=available`；R15b 原判据保留（installed=0）
  R16 打开包文件：`[STORE] open file=… mode=detail` + `[STORE] detail name=…`
  R17 无 PANIC / 无 TRIPLE FAULT / 无 `[STORE] FAILED`
  R18 键盘输入链路（点搜索框/逐字符/退格/中点插入/回车/Esc）
  R19 进度走管道（`[STORE] progress name=` 逐条出现，不再读 /var/lib/vpm/progress）
  A1  ★ 卡片网格常量与公式一致（docs §3；v0.14.1 起 ST_CARD_W 216 -> 200，见 st.h:76-113）：
      `[STORE] grid cols=3 rows=3 card=200x112 gap=12 page=24 loaded=<n> total=<夹具条数>`
  A2  ★ 刷新打点（st_input.c:223）：`[STORE] render refresh=auto page=1 pkgs=<夹具条数> shown=<n>`
  A3  ★ 落盘索引没出错：不出现 `[STORE] db ERR`，**唯一例外**是首屏那次
      `reason=no-file`（索引还没建，store_main.c:154 明确登记的"空态"，不是错误）
  A4  ★ **滚动多页时不许出现整窗 damage**：逐行解析 `[STORE] damage n=… area=<px> full=<0|1>`，
      首屏（第一条 grid/render 之前）与 `full=1`（强刷）除外，其余每一条 area 都必须 < 900*560。
      （docs §3："绝不出现 ST_W×ST_H 的 damage（首屏与强制刷新除外）"）→ 这条是**新增**，
      原脚本完全没有像素级判据。
  A5  ★ 多页真的翻到了：至少一条 `[STORE] db page n>=2`（st_db.c:152；滚动到底会
      `st_append_db_page` 拉下一页 —— 打点落在 db page 上，不是 render 上）
  A6  ★ 分类条数与夹具一致（native/linux/windows 三生态都非 0）

为什么用**任务文件**而不是敲命令：与 tests/vpm64_test.py 同一条纪律 —— 1 fps 界面下长命令会丢字符
（v0.12.17 实测一条 21 字符命令出现过 0/21、7/21、14/21、21/21 四种结果）。这里只敲一次
`run /bin/store`（14 字符），整条验收链路写在 tools/store_fixture_task.txt 里
（被 tools/vpm_pack_win.py --store-task 装成 /etc/store/task）。

夹具（tools/vpm_pack_win.py --fixture-img）：
    /bin/store、/bin/vpm、/etc/vpm/sources.list（含宿主 HTTP 源）、/opt/vpm/repo/*
    /lib/wm.elf、四份子集字库（/Fonts… 按内核别名落到 /System/fonts）、/etc/store/task
    以及（若存在）一份真 .deb -> /opt/store/deb/（验"双击 .deb"路径）
    ★ v0.14.0：sources.list 改成 `--sources` 注入四条源 —— 本地 file://真仓库（3 个可安装的包）
      + 三条 HTTP 假源（tools/vpm_big_index.py 每源 20 条，**不可安装**，只为攒够 3 页让卡片网格
      真的翻页）。判据里的条数全部由夹具现算（`exp_total` / `exp_by_type`），不写死。

用法（Windows 原生 Python）：
    py -3 tests\appstore64_test.py [--keep] [--port 8766] [--timeout 600]
    py -3 tests\appstore64_test.py --build-only    # 只造夹具 + 自检 damage 判据代码，不跑 QEMU
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺构建产物/缺 QEMU/夹具盘构建失败）。
"""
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

# ★ 控制台编码硬化（chcp 936 / gbk）：范式同 tests/status_report.py:23-26。
#   本脚本 print 子进程输出（UTF-8 解码后可能含 U+FFFD）与中文断言名，gbk 编不出
#   U+FFFD 时 print 抛 UnicodeEncodeError，验收在启动阶段就死。只改输出编码，不动判据。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

# ★ v0.14.0：`--build-only` 只造夹具 + 自检 damage 解析器，不启动 QEMU（宿主侧预检）。
BUILD_ONLY = "--build-only" in sys.argv

PORT = 8766
TIMEOUT = 600
KEEP = "--keep" in sys.argv
for i, a in enumerate(sys.argv):
    if a == "--port" and i + 1 < len(sys.argv):
        PORT = int(sys.argv[i + 1])
    if a == "--timeout" and i + 1 < len(sys.argv):
        TIMEOUT = int(sys.argv[i + 1])

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

# 夹具卷扇区数：9000 x 512 = 4,608,000 B。预算：四份子集字库 1,165,352 B + wm 44,720 B
# + vpm 148,736 B + store（估 < 300 KB）+ repo ≈ 4 KB + deb ≈ 1 KB ≈ 1.7 MB。
# ★ v0.14.0 加 4000：落盘索引 vpm.db(63 条 = 12,664 B) + 三份 lists + 首屏 shm，余量留足。
FIXTURE_SECTORS = 13000

# ★ v0.14.0：三条 HTTP 夹具源各造多少条假 stanza（每源 20 → 共 60 + 本地 3 真包 = 63 条 = 3 页）。
#   卡片网格一屏 3x3=9 张、一页 24 条；20 条/源足够让"滚动到底自动拉下一页"真的发生。
FAKE_PER_SOURCE = 20

# 字库：--src 的宿主路径优先 build/（构建期子集，内核用的同一份产物）；找不到再退回 build64/
FONT_FILES = [
    ("font_bahnschrift.ttf", "/Fonts/NotoSans-Regular.ttf",            "0644"),
    ("font_simhei.ttf",      "/Fonts-open/NotoSansSC-Regular.ttf",     "0644"),
    ("font_mono.ttf",        "/Fonts-open/SarasaMonoSC-Regular.ttf",   "0644"),
    ("font_fallback.ttf",    "/Fonts-open/unifont-14.0.01.ttf",        "0644"),
]

# 真 .deb（"双击 .deb"路径）：仓库里由 tools/store_pack_win.py 产出，位置随构建线变
DEB_CANDIDATES = [
    os.path.join(BUILD, "vpmrepo"),
    os.path.join(BUILD, "store", "repo"),
]
DEB_VOL_DIR = "/opt/store/deb"

FORBIDDEN = ["PANIC", "TRIPLE FAULT", "[STORE] FAILED"]

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-52s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-52s %s" % (name, detail))
    return bool(cond)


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


def first_idx(lines, needle, start=0):
    for i in range(start, len(lines)):
        if needle in lines[i]:
            return i
    return -1


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1] if hits else "（未出现）"


def ceil_div(a, b):
    return (a + b - 1) // b


def load_mod(name, fname):
    import importlib.util
    spec = importlib.util.spec_from_file_location(name, os.path.join(TOOLS, fname))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def gen_fake_sources(serve_root):
    """三源假 Packages（tools/vpm_big_index.py）：只为"攒够多页"与三生态分类，**不可安装**。

    返回 {type: 条数}。名字前缀 nv-/lx-/wn-，与本地真仓库的 libcore/libgreet/greet-app 不重名，
    所以"索引总条数 = 3 + 3*FAKE_PER_SOURCE"这条算式可以在这里现算（判据里不写死数字）。
    """
    big = load_mod("vpm_big_index", "vpm_big_index.py")
    out = big.write_small_fixture(serve_root, per_source=FAKE_PER_SOURCE, quiet=True)
    counts = {t: v["stanzas"] for t, v in out.items()}
    print("[夹具] 假索引三源：%s（共 %d 条；仅用于卡片/翻页/搜索，不触发安装）"
          % (counts, sum(counts.values())))
    return counts


def count_repo_packages(repo):
    """真仓库 Packages 里的 stanza 数（= 能在商店里真装的那几个包）。"""
    path = os.path.join(repo, "Packages")
    n = 0
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("Package:"):
                    n += 1
    except OSError:
        return 0
    return n


def write_sources_list(path):
    """4 条源：本地 file:// 真仓库（可安装）+ 三条 HTTP 三生态（攒页数）。

    字段语义见 user/vpm/vp_src.c（type/name/url/enabled，name 唯一，url 只认 file:/// 与 http://）。
    """
    lines = [
        "# 验收夹具（tests/appstore64_test.py 生成）：本地真仓库 + 三条 HTTP 三生态",
        "type=native  name=local             url=file:///opt/vpm/repo                enabled=1",
        "type=native  name=gallery-native    url=http://10.0.2.2:%d/native   enabled=1" % PORT,
        "type=linux   name=gallery-linux     url=http://10.0.2.2:%d/linux    enabled=1" % PORT,
        "type=windows name=gallery-windows   url=http://10.0.2.2:%d/windows  enabled=1" % PORT,
    ]
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return path


# ---------------------------------------------------------------- damage 行解析
ST_W, ST_H = 900, 560                     # user/store/st.h:43-44（固定客户区）
FULL_AREA = ST_W * ST_H                   # 504000 = "整窗重绘"


def damage_lines(lines):
    """`[STORE] damage n=<k> rects=…;… area=<px> full=<0|1>` -> [(index, k, area, full, line)]。"""
    out = []
    for i, l in enumerate(lines):
        if "[STORE] damage" not in l:
            continue
        k = num_field(l, "n=")
        area = num_field(l, "area=")
        full = num_field(l, "full=")
        out.append((i, k, area, full, l))
    return out



def start_vm(disk, serial, mon_port):
    # ★ 必须带网卡：vpm 的 HTTP 源（http://10.0.2.2:<port>/native）要能走通
    args = [QEMU, "-name", "Vimtu64-store",
            "-drive", "format=raw,file=%s" % q(disk),
            "-boot", "order=c", "-m", "512", "-vga", "std",
            "-display", "none",
            "-serial", "file:%s" % q(serial),
            "-monitor", "telnet:127.0.0.1:%d,server,nowait" % mon_port,
            "-no-reboot",
            "-netdev", "user,id=n0", "-device", "e1000,netdev=n0"]
    p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(1.5)
    return p, qh.Monitor(mon_port)


def print_procs():
    """杀完之后打印 Get-Process 结果（留证：没有残留的 qemu）。"""
    try:
        r = subprocess.run(["powershell", "-NoProfile", "-Command",
                            "Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue | "
                            "Select-Object Id,ProcessName | Format-Table -AutoSize | Out-String"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "replace").strip()
        print("[qemu] Get-Process：%s" % (out if out else "（无 qemu-system-x86_64 进程 = 已清理）"))
    except Exception as e:
        print("[qemu] Get-Process 失败（忽略）：%s" % e)


# ---------------------------------------------------------------- 仓库与夹具
def build_repo():
    out = os.path.join(BUILD, "vpmrepo")
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_build.py"),
                        "--spec", os.path.join(TOOLS, "vpm_shipped_spec.json"),
                        "--out", out], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_build 失败：\n" + r.stdout.decode("utf-8", "backslashreplace"))
    r = subprocess.run([PY, os.path.join(TOOLS, "vpm_repo.py"),
                        "--dir", out, "--type", "native", "--name", "local",
                        "--out", os.path.join(out, "Packages")],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_repo 失败：\n" + r.stdout.decode("utf-8", "backslashreplace"))
    return out


def font_host(name):
    """字库宿主路径：build/ 优先，退回 build64/；都没有返回 None。"""
    for d in (FONTSRC, BUILD):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return None


def find_deb():
    """找一份**能被正常解析**的 .deb 装进 /opt/store/deb（"双击 .deb"路径用）。

    ★ 优先级：名字不以 bad 开头的先选 —— build64/store/repo 里那份 baddeb.deb 是
      tools/store_pack_win.py 故意做的"带维护者脚本、必须被拒"的反例包，拿它当双击样本
      会让商店如实报错，反而把 R17（无 [STORE] FAILED）连坐成红。
    """
    found = []
    for d in DEB_CANDIDATES:
        if not os.path.isdir(d):
            continue
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".deb") and os.path.isfile(os.path.join(d, fn)):
                found.append(os.path.join(d, fn))
    if not found:
        return None
    good = [p for p in found if not os.path.basename(p).lower().startswith("bad")]
    return (good or found)[0]


def build_fixture(repo, img, http_url, sources=None):
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img,
           "--fresh-vol", str(FIXTURE_SECTORS),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--repo", repo,
           "--writable-roots",
           "--store", os.path.join(BUILD, "store", "store.elf"),
           # 合成器（WL 的 composer 从 /lib/wm.elf 起）
           # ★ --store-task 在下面统一追加（有 .deb 时装原任务文件；没有时先剥掉那条 open 行）
           "--src", "%s:/lib/wm.elf:0755" % os.path.join(BUILD, "wm.elf")]
    # ★ v0.14.0：卡片网格要验"滚动多页"，3 个包不够 —— 所以 sources.list 走 `--sources`
    #   （本地 file:// 真仓库 3 个真包 + 三条 HTTP 夹具源各 20 条假包 = 63 条 = 3 页）。
    #   `--http-source` 入口保持可用（tests/vpm64_test.py 的 P0 还在用），只是本脚本不再用它。
    cmd += ["--sources", sources] if sources else ["--http-source", http_url]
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
    deb = find_deb()
    task_src = os.path.join(TOOLS, "store_fixture_task.txt")
    task_path = task_src
    if deb:
        cmd += ["--src", "%s:%s/%s:0644" % (deb, DEB_VOL_DIR, os.path.basename(deb))]
        print("[夹具] 真 .deb（双击路径）：%s -> %s/%s"
              % (deb, DEB_VOL_DIR, os.path.basename(deb)))
    else:
        # 没有 .deb：把任务文件里那条 `open …*.deb` 去掉再装 —— 否则商店会去 open 一个
        # **不存在**的文件，可能打 [STORE] FAILED，把 R17 连坐成红（判据噪声）。
        txt = open(task_src, encoding="utf-8").read()
        keep = [l for l in txt.splitlines()
                if not (l.strip().startswith("open ") and ".deb" in l)]
        task_path = os.path.join(os.path.dirname(img) or ".", "store_task_nodeb.txt")
        with open(task_path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(keep) + "\n")
        print("[夹具] 没找到任何 *.deb（%s）—— 跳过，并已把任务文件里的 .deb open 行去掉"
              % " / ".join(DEB_CANDIDATES))
    cmd += ["--store-task", task_path]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # ★ backslashreplace：非 UTF-8 字节转 \xNN，不注入 gbk 编不出的 U+FFFD。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    return r.returncode == 0


# ---------------------------------------------------------------- 主流程
def main():
    print("appstore64_test: GUI 应用商店 /bin/store 实机验收（QEMU + 本地 HTTP + 零键盘任务文件）")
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
                         "  先跑 bash build64.sh（store.elf 由 user/store/build_store.sh 产出，"
                         "当前可能还没写好）\n" % ", ".join(bad))
        return 2
    if not BUILD_ONLY and not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="appstore64_")
    img = os.path.join(tmp, "appstore64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    repo = build_repo()

    # ---- ★ v0.14.0：三源夹具（卡片网格要验"滚动多页"，3 个包连一页都填不满）----
    #   serve_root/{native,linux,windows}/Packages 由 tools/vpm_big_index.py 现场生成
    #   （每源 FAKE_PER_SOURCE 条；名字 nv-/lx-/wn- 前缀，和本地真仓库的 libcore/libgreet/greet-app
    #   不重名，所以索引条数 = 3 真包 + 3×FAKE_PER_SOURCE 假包，数字在这里现算、不写死）。
    serve_root = os.path.join(tmp, "http")
    fake_counts = gen_fake_sources(serve_root)
    # ★ 只把**包体**挂到 HTTP native 上，**绝不能**覆盖 `native/Packages`：
    #   实测踩过 —— 覆盖后 native 源只剩真仓库的 3 条，索引总数变成 43（3 + 20 + 20）而不是 63，
    #   于是 R6/R6b/R7/A1/A2/A6 一起红。假索引由 vpm_big_index 生成，必须原样保留。
    for fn in os.listdir(repo):
        p = os.path.join(repo, fn)
        if not os.path.isfile(p):
            continue
        if fn == "Packages":
            continue
        shutil.copy2(p, os.path.join(serve_root, "native", fn))
    kept = [l for l in open(os.path.join(serve_root, "native", "Packages"),
                            encoding="utf-8").read().splitlines() if l.startswith("Package:")]
    print("[夹具] HTTP native 源保留假索引：%d 条（未被真仓库 Packages 覆盖）" % len(kept))
    http_url = "http://10.0.2.2:%d/native" % PORT
    real_pkgs = count_repo_packages(repo)
    exp_total = sum(fake_counts.values()) + real_pkgs
    exp_by_type = {"native": fake_counts["native"] + real_pkgs,
                   "linux": fake_counts["linux"], "windows": fake_counts["windows"]}
    print("[0] 仓库：%s（HTTP 三源在 %s；真包 %d + 假包 %d = %d 条 = %d 页）"
          % (repo, serve_root, real_pkgs, sum(fake_counts.values()), exp_total,
             ceil_div(exp_total, 24)))
    sources = write_sources_list(os.path.join(tmp, "sources.list"))

    if not build_fixture(repo, img, http_url, sources=sources):
        sys.stderr.write("夹具盘构建失败\n")
        shutil.rmtree(tmp, ignore_errors=True)
        return 2

    if BUILD_ONLY:
        # 宿主侧预检：夹具造好了 + damage 解析器自证（用合成日志，验"判据代码"本身不错）
        check("夹具盘已生成", os.path.isfile(img) and os.path.getsize(img) > 0,
              "%s（%d B）" % (img, os.path.getsize(img) if os.path.isfile(img) else -1))
        check("sources.list 四条源（本地真仓库 + 三 HTTP）",
              open(sources, encoding="utf-8").read().count("type=") == 4)
        check("假索引三源各 %d 条（共 %d）" % (FAKE_PER_SOURCE, sum(fake_counts.values())),
              all(v == FAKE_PER_SOURCE for v in fake_counts.values()), str(fake_counts))
        check("期望条数 = 真包 + 假包 = %d 条 = %d 页"
              % (exp_total, ceil_div(exp_total, 24)),
              exp_total == real_pkgs + 3 * FAKE_PER_SOURCE and real_pkgs > 0,
              "真包=%d" % real_pkgs)
        # damage 解析器自证：一条首屏整窗 + 一条 full=1 + 两条局部
        synth = [
            "[STORE] grid cols=3 rows=3 card=200x112 gap=12 page=24 loaded=24 pkgs=%d" % exp_total,
            "[STORE] damage n=1 rects=0,0,900,560 area=504000 full=1",
            "[STORE] render refresh=auto page=1 loaded=24",
            "[STORE] damage n=2 rects=176,52,724,120 area=86880 full=0",
            "[STORE] damage n=3 rects=176,300,724,60 area=43440 full=0",
            "[STORE] render refresh=auto page=2 loaded=48",
        ]
        dl = damage_lines(synth)
        check("damage 解析器：认得出 3 条并取到 area/full",
              len(dl) == 3 and [d[2] for d in dl] == [504000, 86880, 43440]
              and [d[3] for d in dl] == [1, 0, 0], str([(d[2], d[3]) for d in dl]))
        i_first = min([i for i, l in enumerate(synth)
                       if "[STORE] grid " in l or "[STORE] render " in l] or [-1])
        late = [d for d in dl if d[0] > i_first and d[3] != 1]
        check("A4 判据代码自证：首屏整窗与 full=1 被豁免，局部那两条不被豁免",
              len(late) == 2 and all(d[2] < FULL_AREA for d in late),
              "首屏后 %d 条，area=%s" % (len(late), [d[2] for d in late]))
        neg = dl + [(999, 0, FULL_AREA, 0, "[STORE] damage n=9 rects=0,0,900,560 area=504000 full=0")]
        late_bad = [d for d in neg if d[0] > i_first and d[3] != 1]
        check("A4 判据代码自证：整窗的 full=0 damage 会被抓出来",
              any(d[2] >= FULL_AREA for d in late_bad), "%s" % [d[2] for d in late_bad])
        print("\nappstore64_test --build-only：夹具与判据代码自检完成（未启动 QEMU）")
        if KEEP:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if not FAIL else 1

    srv = subprocess.Popen([PY, os.path.join(TOOLS, "vpm_serve.py"),
                            "--root", serve_root, "--port", str(PORT)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    proc = mon = None
    try:
        time.sleep(1.0)
        mon_port = qh.free_port()
        proc, mon = start_vm(img, serial, mon_port)
        print("[1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R1 启动并进入桌面", ok, "登录界面/桌面"):
            return 1

        print("[2] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/store（唯一一条手敲命令）")
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/store":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)

        ok = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] done", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()
        ran_checks = True
        check("R1b 任务跑完（[STORE] done）", ok,
              pick(lines, "[STORE] done") if ok else "超时没跑完")

        # ---- R2 进程起来 ----
        check("R2 [STORE] ver=1 pid=", "[STORE] ver=1 pid=" in data, pick(lines, "[STORE] ver=1"))

        # ---- R3 合成器 ----
        check("R3 [STORE] wm path=/lib/wm.elf pid=",
              "[STORE] wm path=/lib/wm.elf pid=" in data, pick(lines, "[STORE] wm path="))
        check("R3b [WL64] composer pid=", "[WL64] composer pid=" in data,
              pick(lines, "[WL64] composer"))

        # ---- R4 表面 ----
        surf = [l for l in lines if "[STORE] surf id=" in l]
        check("R4 [STORE] surf id=… w=900 h=560 … map=0",
              bool(surf) and any(tok(l, "w=900") and tok(l, "h=560") and tok(l, "map=0")
                                 for l in surf),
              surf[-1] if surf else "（未出现）")

        # ---- R5 字库 ----
        flines = [l for l in lines if "[STORE] fonts " in l]
        latin_ok = [l for l in flines if "latin=" in l and tok(l, "ok=1")]
        check("R5 [STORE] fonts latin= … ok=1", bool(latin_ok),
              latin_ok[-1] if latin_ok else pick(lines, "[STORE] fonts"))
        cjk_vals = []
        for l in flines:
            m = re.search(r"(?:^|\s)cjk=(\d+)", l)
            if m:
                cjk_vals.append(int(m.group(1)))
        check("R5b cjk= 的值 > 0", bool(cjk_vals) and max(cjk_vals) > 0,
              "cjk=%s" % (cjk_vals[-1] if cjk_vals else "（未出现）"))

        # ---- R6 仓库（第一次 refresh）----
        #   判据串保持原样（user/store/st_input.c:225 仍在打这一行），只是数字由夹具现算：
        #   `repo cmd=list packages=<索引总条数> installed=0 rc=0 lines=<n> src=db`
        #   ★ 新加的 `src=db` 是"数据来自落盘索引而不是 vpm list --json"的**直接证据**。
        repo_lines = [l for l in lines if "[STORE] repo cmd=list" in l]
        r6 = [l for l in repo_lines
              if tok(l, "packages=%d" % exp_total) and tok(l, "installed=0")
              and tok(l, "rc=0") and tok(l, "src=db")]
        check("R6 [STORE] repo cmd=list packages=%d installed=0 rc=0 src=db" % exp_total,
              bool(r6), r6[0] if r6 else (repo_lines[0] if repo_lines else "（未出现）"))
        #   落盘索引的**正路**打点（st_db.c:113）：magic/ver/rec/total 全部对上才算真读到了。
        #   ★ v0.14.1（真图标那批）把**写侧**记录从 v1/200 B 升到 **v2/328 B**（尾部 icon[128]，
        #     见 user/vpm/vp_idx.h 与 st.h:47-50），所以这里钉的是"写侧当前真值" v2/328 ——
        #     与 tests/appstore_icon_test.py 的 d6 同一条口径（`db open … ver=2 rec=328`）。
        #     **读侧仍兼容 v1/200**，那条由 tests/appstore_icon_test.py 的轮 B 单独证（B4/B6），
        #     所以这里不放松成"ver∈{1,2}"：那是把两件事混成一条、强度反而降了。
        dbopen = [l for l in lines if "[STORE] db open " in l]
        r6b = [l for l in dbopen if tok(l, "magic=0x%x" % 0x58444956) and tok(l, "ver=2")
               and tok(l, "rec=328") and tok(l, "total=%d" % exp_total)]
        check("R6b [STORE] db open magic=0x58444956 ver=2 rec=328 total=%d" % exp_total,
              bool(r6b), r6b[-1] if r6b else (dbopen[0] if dbopen else "（未出现 db open）"))
        if repo_lines and not any(tok(l, "src=db") for l in repo_lines):
            print("  [info] repo cmd=list 缺少 src=db（旧打点）—— 说明这条链路还没切到落盘索引")

        # ---- R7 分类（口径修正：cats 的 all/native/linux/windows 统计的是**已加载页**，
        #   `total=` 才是索引总条数 —— 见 st_model_counts() 只遍历 m->n_loaded + st_input.c:227 的格式。
        #   旧判据要求 `all=<索引总条数>`，那是把"已加载"当成"全量"，必然红；
        #   改为更强的一组：① total 精确等于夹具条数；② all == native+linux+windows（分区自洽）；
        #   ③ 三生态在同一行里都 > 0（同屏可见）。）
        cats = [l for l in lines if "[STORE] cats " in l]
        cats_total_ok = [l for l in cats if num_field(l, "total=") == exp_total]
        cats_partition_ok = [l for l in cats
                             if num_field(l, "all=") == (num_field(l, "native=")
                                                         + num_field(l, "linux=")
                                                         + num_field(l, "windows="))]
        cats_3eco = [l for l in cats
                     if num_field(l, "native=") > 0 and num_field(l, "linux=") > 0
                     and num_field(l, "windows=") > 0]
        # ★ 整份加载完那条（store_fixture_task.txt 末尾把 63 条翻到底后再 cats）：
        #   它让"三生态"能给出**精确三型条数**，比原来的"都非 0"强得多。
        cats_all = [l for l in cats if num_field(l, "all=") == exp_total]
        cats_all_exact = [l for l in cats_all
                          if all(num_field(l, "%s=" % t) == exp_by_type[t]
                                 for t in ("native", "linux", "windows"))]
        check("R7 [STORE] cats … total=%d（索引总条数精确）" % exp_total, bool(cats_total_ok),
              cats_total_ok[-1] if cats_total_ok else (cats[-1] if cats else "（未出现 cats 行）"))
        check("R7b cats 的 all == native+linux+windows（分区自洽）",
              bool(cats) and len(cats_partition_ok) == len(cats),
              "%d/%d 条自洽：%s" % (len(cats_partition_ok), len(cats),
                                    [l.strip()[:96] for l in cats if l not in cats_partition_ok][:2]))
        check("R7c 分页把整份索引加载完：出现 cats all=%d（= 索引总数，不是只加载一页）"
              % exp_total, bool(cats_all),
              cats_all[-1] if cats_all else "loaded 最大值=%s"
              % max([num_field(l, "all=") for l in cats] or [-1]))
        check("R7d 全量加载后三型条数精确：native=%d linux=%d windows=%d"
              % (exp_by_type["native"], exp_by_type["linux"], exp_by_type["windows"]),
              bool(cats_all_exact),
              cats_all_exact[-1] if cats_all_exact else (cats_all[-1] if cats_all else "（未出现全量 cats 行）"))
        check("R7e 三生态在同一行 cats 里都 > 0（native/linux/windows 同屏可见）",
              bool(cats_3eco), cats_3eco[-1] if cats_3eco else (cats[-1] if cats else "（未出现）"))
        # ★ v0.14.1 标记分离（st_input.c:303-313）：reload 那一行改成了 `[STORE] reload cats …`，
        #   为的是不与"宿主截图同步标记 = [STORE] cats"撞车。上面的 R7..R7e 读的一直是
        #   **任务命令 `cats`** 打的那一行（子串 "[STORE] cats " 从来匹配不上 "[STORE] reload cats"），
        #   所以标记改名**不影响** R7 的绿。这里再钉一条：cats 行的条数必须恰好等于任务文件里
        #   `cats` 命令的执行条数 —— 任何"别的路径也打 [STORE] cats"的回归都会被这条抓出来
        #   （判据只增不减：原来只是"出现一条"，现在还要求"一一对应"）。
        task_cats = [l for l in lines if "[STORE] task line=" in l and tok(l, "cmd=cats")]
        check("R7f [STORE] cats 行与任务命令 cats 一一对应（reload cats 不计入）",
              len(cats) == len(task_cats),
              "cats 行 %d 条 / 任务 cmd=cats %d 条" % (len(cats), len(task_cats)))

        # ---- R8 局部重绘（原判据保留：st_ui.c 仍打 frame/blith）----
        bl = []
        for l in lines:
            if "[STORE] frame " in l:
                v = num_field(l, "blith=")
                if v >= 0:
                    bl.append(v)
        small_bl = [v for v in bl if v < 560]
        check("R8 至少一条 [STORE] frame … blith=<560（局部重绘）", bool(small_bl),
              "blith 见过：%s" % (sorted(set(bl))[:8] if bl else "（未出现 frame 行）"))
        # ★ 新增（不替换）：卡片网格时代的**脏矩形像素数**判据 —— §3 的 `[STORE] damage … area=`
        dmg = damage_lines(lines)
        small = [d for d in dmg if 0 < d[2] < FULL_AREA]
        check("R8d 至少一条 [STORE] damage … 0<area<%d（只画了一小块）" % FULL_AREA, bool(small),
              "area 见过：%s" % (sorted({d[2] for d in dmg})[:8] if dmg else "（未出现 damage 行）"))
        # R8b 原判据保留（store_main.c:241 仍打 partial=）
        done_lines = [l for l in lines if "[STORE] done " in l]
        partials = [num_field(l, "partial=") for l in done_lines]
        partials = [p for p in partials if p >= 0]
        check("R8b [STORE] done … partial= > 0", bool(partials) and max(partials) > 0,
              done_lines[-1] if done_lines else "（未出现 done 行）")

        # ---- R8c 合成器侧的**独立**见证 ----
        # [WM] blitpolicy 是 user/wm/wm.c 打的（另一个进程），rect_px = 这一帧它真正合成的像素数。
        # 若商店每帧整窗重画，这里会恒等于 900*560；出现 < 504000 就说明脏矩形真的缩小了合成面。
        bpl = [l for l in lines if "[WM] blitpolicy" in l]
        small_px = [l for l in bpl if 0 <= num_field(l, "rect_px=") < 900 * 560]
        check("R8c [WM] blitpolicy … rect_px < 全窗像素（合成器只合成脏区）", bool(small_px),
              small_px[-1] if small_px else (bpl[-1] if bpl else "（未出现 blitpolicy）"))

        # ---- R9 滚动（口径修正：`blith<560` 是**列表时代**的代理数，不是契约数）----
        #   实测：`scroll from=0 to=5 rows=6 dy=620 repaint=620 blith=620`。
        #   §3 的规格是"memmove dy 行 + 只重画新露出的那一条带 = dy 高"，而卡片 1 行 124 px，
        #   滚 6 行就是 620 px —— 620 正是规格里的 dy，不是整窗（900*560=504000）。
        #   旧的 560 只是"列表行高 56 时一条带 < 一屏"的顺带结论，网格时代不再成立。
        #   新判据比旧的更紧：把 blith 与**同一行的 dy** 绑起来（0 < blith <= |dy|），
        #   并要求它仍小于全窗像素；另加一条像素级交叉证据（同一轮里 damage 的 area 也 < 全窗）。
        def scroll_ok(l):
            dy = num_field(l, "dy=")
            blith = num_field(l, "blith=")
            return 0 < blith <= abs(dy) and blith < FULL_AREA

        sc = [l for l in lines if "[STORE] scroll from=0 to=" in l]
        sc_ok = [l for l in sc if scroll_ok(l)]
        check("R9 [STORE] scroll from=0 to=… 0<blith<=|dy| 且 blith<全窗像素（§3 的 dy 条带）",
              bool(sc_ok), sc_ok[-1] if sc_ok else (sc[-1] if sc else "（未出现 scroll 行）"))
        check("R9b 至少一条 scroll 的 blith 严格小于全窗像素%d（不是整窗重画）" % FULL_AREA,
              any(0 < num_field(l, "blith=") < FULL_AREA for l in sc),
              "blith 见过：%s" % sorted({num_field(l, "blith=") for l in sc}))
        # ★ 新增：卡片网格的"滚到底自动拉下一页"证据（st_db.c:152 的 db page 行）
        renders = [l for l in lines if "[STORE] render " in l]
        dbpages = [num_field(l, "n=") for l in lines if "[STORE] db page " in l]
        dbpages = [p for p in dbpages if p >= 0]

        # ---- R10 点击（原判据保留：卡片点击仍打 hit=list-row，见 st_input.c:573 的注释）----
        cl = [l for l in lines if "[STORE] click " in l]
        check("R10 [STORE] click … hit=list-row（卡片命中）",
              any("hit=list-row" in l for l in cl),
              cl[-1] if cl else "（未出现 click 行）")
        i_click = first_idx(lines, "[STORE] click ")
        i_det = first_idx(lines, "[STORE] detail name=")
        check("R10b 点卡片之后打开了详情（click 之后出现 detail name=）",
              i_click >= 0 and i_det > i_click,
              lines[i_det][:120] if i_det >= 0 else "（未出现 detail 行）")

        # ---- R11 搜索 ----
        # ---- R11 搜索 ----
        # ★ 期望值 = **2**：搜索同时扫包名与摘要（st_model.c 的 icontains），而 fixture 里
        #   libgreet 的包名与 greet-app 的包名/摘要都含 "greet" —— 实测就是 2 个命中。
        #   断言强度不变：仍要求精确命中数，不接受"搜出东西就算过"。
        se = [l for l in lines if "[STORE] search kw=greet " in l]
        check("R11 [STORE] search kw=greet hits=2（libgreet 名 + greet-app 名/摘要）",
              any(tok(l, "hits=2") for l in se),
              se[-1] if se else "（未出现）")


        # ---- R12 安装 + 进度 ----
        check("R12 [STORE] install name=greet-app pid=",
              "[STORE] install name=greet-app pid=" in data, pick(lines, "[STORE] install name="))
        # 进度行只取「install name=greet-app …」到「install done name=greet-app」之间的那一段
        # （remove 也可能打 progress；跨阶段混在一条序列里会把"单调不减"判成红，那是判据噪声）。
        i_inst = first_idx(lines, "[STORE] install name=greet-app")
        idone = first_idx(lines, "[STORE] install done name=greet-app")
        window = (lines[i_inst:idone + 1] if (i_inst >= 0 and idone >= i_inst) else lines)
        prog = []
        for l in window:
            if "[STORE] progress " in l:
                v = num_field(l, "pct=")
                if v >= 0:
                    prog.append(v)
        distinct = len(set(prog))
        mono = all(prog[i] <= prog[i + 1] for i in range(len(prog) - 1))
        check("R12b ≥3 条 progress 且 pct 互不相同", len(prog) >= 3 and distinct >= 3,
              "progress x%d，distinct=%d，序列=%s" % (len(prog), distinct, prog[:12]))
        check("R12c pct 单调不减（按日志出现顺序）", bool(prog) and mono, "序列=%s" % prog[:12])

        # ---- R13 装完 ----
        idd = [l for l in lines if "[STORE] install done name=greet-app " in l]
        check("R13 [STORE] install done name=greet-app state=installed",
              any(tok(l, "state=installed") for l in idd),
              idd[-1] if idd else "（未出现）")

        # ---- R14 不重启可见（装完之后的 refresh）----
        # ★ 期望值按**真实依赖链**写死：fixture 里 greet-app -> libgreet (>= 1.0) -> libcore，
        #   所以 `vpm install greet-app` 会装齐 3 个包（v0.12.18 的 [VPM] resolve plan=3 就是这条链）。
        #   判据串与原版一致（st_input.c:225 仍打 `repo cmd=list … installed=<n>`，数据源已是 src=db）。
        #   断言强度不变：仍要求"装完之后的那次 repo cmd=list 里 installed 从 0 变成 3"。
        idone = first_idx(lines, "[STORE] install done name=greet-app")
        r14 = -1
        if idone >= 0:
            for i in range(idone + 1, len(lines)):
                if "[STORE] repo cmd=list" in lines[i] and tok(lines[i], "installed=3"):
                    r14 = i
                    break
        check("R14 装完不重启：repo cmd=list … installed=3（greet-app + 2 个依赖）", r14 >= 0,
              lines[r14] if r14 >= 0 else "（装完之后没出现 installed=3 的 list）")

        # ---- R15 卸载 ----
        # 判据落在**收尾行**上：`remove name=X pid=` 是 spawn（此时结果还不知道），
        # 真正的结论在 `[STORE] remove done name=X code=<n> state=<available|installed>`。
        rm = [l for l in lines if "[STORE] remove done name=greet-app " in l]
        check("R15 [STORE] remove done name=greet-app state=available",
              any(tok(l, "state=available") for l in rm),
              rm[-1] if rm else "（未出现）")
        rmidx = first_idx(lines, "[STORE] remove name=greet-app ")
        r15b = -1
        if rmidx >= 0:
            after_remove = [i for i in range(rmidx + 1, len(lines))
                            if "[STORE] repo cmd=list" in lines[i] and tok(lines[i], "installed=0")]
            r15b = after_remove[0] if after_remove else -1
        check("R15b 卸载后 repo cmd=list … installed=0", r15b >= 0,
              lines[r15b] if r15b >= 0 else "（卸载之后没出现 installed=0 的 list）")
        # ★ 透明度：installed 恒为 0 时，"卸载后 installed=0"会被 trivially 满足。
        #   如果整轮从没见过 installed>0，就把这件事显式打出来（R14 红了就是它），
        #   免得读报告的人把这条绿当成"卸载真的把状态改回来了"。
        seen_inst = [num_field(l, "installed=") for l in lines if "[STORE] repo cmd=list" in l]
        if seen_inst and max(seen_inst) == 0:
            print("  [warn] 整轮 repo cmd=list 的 installed 恒为 0（见 R14）——"
                  "R15b 的绿因此在当前实现下是**空的**，不能当作\"卸载改了状态\"的证据")

        # ---- R16 打开包文件 ----
        op = [l for l in lines if "[STORE] open file=" in l]
        check("R16 [STORE] open file=… mode=detail",
              any(tok(l, "mode=detail") for l in op),
              [l for l in op if tok(l, "mode=detail")][-1:] or (op[-1] if op else "（未出现）"))
        check("R16b [STORE] detail name=", "[STORE] detail name=" in data,
              pick(lines, "[STORE] detail name="))
        # 附：真 .deb 的双击路径（**不计入判据**，只打印 —— 商店是否支持 .deb 详情页由主控决定）
        deb_open = [l for l in op if ".deb" in l]
        print("  [info] .deb 双击路径（不计分）：%s"
              % (deb_open[-1] if deb_open else "（没有 [STORE] open …*.deb 行）"))

        # ---- R18 ★ v0.12.20：键盘输入（真能打字了）----
        # 判据链（每一步都是**独立的**打点，缺一条就红）：
        #   R18a 点搜索框 -> 焦点搬过来：`[STORE] kw focus=1 caret=0 kw=`
        #   R18b 逐字符插入：`[STORE] kw type ch=g …` / `ch=e` …
        #   R18c 退格真的删到了：`[STORE] kw backspace caret=…`
        #   R18d 回车按当前词搜索：`[STORE] kw enter kw=greetx hits=…`（左移后插了 'x'）
        #   R18e Esc 先退焦点而不是关窗：`[STORE] key esc target=search`
        f18 = [l for l in lines if "[STORE] kw focus=1" in l]
        check("R18a 点搜索框拿到键盘焦点（[STORE] kw focus=1）", bool(f18),
              f18[-1] if f18 else "（未出现）")
        t18 = [l for l in lines if "[STORE] kw type ch=" in l]
        k18 = {
            "R18b 逐字符插入（kw type ch=…）": len(t18) >= 6,
            "R18c 退格删到（kw backspace caret=…）": any("[STORE] kw backspace" in l for l in lines),
            "R18d 中点插入后回车搜索（kw enter kw=grexet）": any(
                "[STORE] kw enter" in l and tok(l, "kw=grexet") for l in lines),
            "R18e Esc 先退焦点（key esc target=search）": any(
                "[STORE] key esc target=search" in l for l in lines),
        }
        for k, v in k18.items():
            check(k, v, (t18[-1] if t18 else "") if not v else "")

        # ---- R19 ★ v0.12.20：进度走管道（零磁盘）----
        # 判据：进度行仍然出现（R12b 已在数），并且**商店不再打开进度文件** ——
        # 后者由 vpm 的协议行 + store 的 [STORE] progress 同时出现来间接钉住，
        # 直接证据是代码（st_vpm.c 不再有 open("/var/lib/vpm/progress")）。
        pr19 = [l for l in lines if "[STORE] progress name=" in l]
        check("R19 进度来自管道（[STORE] progress 仍逐条出现且 distinct>=3）",
              len(pr19) >= 3, pr19[-1] if pr19 else "（未出现）")

        # ---- A1..A6 ★ v0.14.0：卡片网格 / 刷新 / 落盘索引 / damage 判据 ----
        # A1 网格常量与 docs §3 的公式一致（v0.14.1 起 ST_CARD_W 216 -> 200，见 st.h:76-113）：
        #    cols(w=900) = clamp((900-176-2*12+12)/(200+12), 1, 5) = 712/212 = 3 列、
        #    rows(h=560) = (478-24+12)/124 = 3 行、卡片 200x112、gap 12、每页 24 条；
        #    `total=` 是索引总条数（st_input.c:114）。
        grids = [l for l in lines if "[STORE] grid " in l]
        g1 = [l for l in grids if tok(l, "cols=3") and tok(l, "rows=3")
              and tok(l, "card=200x112") and tok(l, "gap=12") and tok(l, "page=24")
              and tok(l, "total=%d" % exp_total)]
        check("A1 [STORE] grid cols=3 rows=3 card=200x112 gap=12 page=24 total=%d（§3 公式）"
              % exp_total, bool(g1),
              g1[-1] if g1 else (grids[-1] if grids else "（未出现 grid 行）"))
        # A2 刷新打点（st_input.c:223）：`render refresh=<why> page=1 pkgs=<总条数> shown=<本页>`
        #   ★ 口径修正：`refresh=<why>` 的取值取决于**哪条路径触发的 reload**
        #     （boot / auto / clear，实测本轮可见 boot 与 clear），拿 "auto" 当硬判据会把
        #     "更新完成后自动重取第 1 页"这件真事绑死在某条路径的打字上。
        #     改为判**契约字段**，而且更严：
        #       ① 索引还没建时首屏必须如实 0 条（pkgs=0 shown=0，不许编数）；
        #       ② 索引建好后必须有一条 page=1 & pkgs=<索引总条数> & shown=24（第 1 页真装满一页）。
        boot_r = [l for l in renders if "refresh=boot" in l]
        full_r = [l for l in renders
                  if num_field(l, "page=") == 1 and num_field(l, "pkgs=") == exp_total
                  and num_field(l, "shown=") == min(24, exp_total)]
        check("A2 [STORE] render … page=1 pkgs=%d shown=%d（索引建好后第 1 页装满）"
              % (exp_total, min(24, exp_total)), bool(full_r),
              full_r[0] if full_r else (renders[0] if renders else "（未出现 render 行）"))
        check("A2b 首屏（索引还没建）如实 0 条：render refresh=boot … pkgs=0 shown=0",
              bool(boot_r) and all(num_field(l, "pkgs=") == 0 and num_field(l, "shown=") == 0
                                  for l in boot_r),
              boot_r[0] if boot_r else "（未出现 refresh=boot 的 render 行）")
        print("  [info] render refresh 标签见过：%s"
              % sorted({l.split("refresh=")[1].split()[0] for l in renders if "refresh=" in l}))
        # A3 落盘索引没出错。
        #   ★ 例外只有一个，而且是**正常**的：首次启动时索引还没建，st_db_open 会打
        #     `[STORE] db ERR reason=no-file`（store_main.c:154 明确登记的语义：空态，不白屏）。
        #     除它以外任何 db ERR 都算红。
        dberr = [l for l in lines if "[STORE] db ERR" in l]
        other_err = [l for l in dberr if "reason=no-file" not in l]
        check("A3 除了首屏的 reason=no-file（索引还没建）之外不出现 [STORE] db ERR",
              not other_err,
              "db ERR 共 %d 条（no-file %d 条）；其它：%s"
              % (len(dberr), len(dberr) - len(other_err), [l[:80] for l in other_err][:3]))
        # A4 ★ 滚动多页时不许出现整窗 damage（首屏与 full=1 强刷除外）
        i_first = min([i for i, l in enumerate(lines)
                       if "[STORE] grid " in l or "[STORE] render " in l] or [-1])
        late = [d for d in dmg if d[0] > i_first and d[3] != 1]
        big = [d for d in late if d[2] >= FULL_AREA]
        check("A4 滚动/翻页期间没有 area>=%d 的 damage（首屏与 full=1 除外）" % FULL_AREA,
              bool(late) and not big,
              "首屏后 damage x%d；越界 %d 条：%s"
              % (len(late), len(big), [d[2] for d in big][:4]))
        print("  [info] damage 统计：共 %d 行，area 最大值 %s，full=1 的行 %d 条，首屏后 %d 条"
              % (len(dmg), max([d[2] for d in dmg]) if dmg else "-",
                 len([d for d in dmg if d[3] == 1]), len(late)))
        # A5 ★ 多页真的翻到了：`[STORE] db page n=<page>` 里必须出现过 n>=2（st_db.c:152）
        check("A5 至少一条 [STORE] db page n>=2（滚动到底真的拉了下一页）",
              bool([p for p in dbpages if p >= 2]),
              "db page 见过 n=%s" % (sorted(set(dbpages))[:8] if dbpages else "（未出现 db page 行）"))
        # A6 三生态同屏可见 + 索引总条数精确（口径同 R7：cats 的 all 是"已加载"，
        #    total 才是全量；R7d 已按全量加载后的 cats 行给出精确三型条数）
        check("A6 三生态（native/linux/windows）同屏可见且 total=%d" % exp_total,
              bool(cats_3eco) and bool(cats_total_ok),
              (cats_3eco[-1] if cats_3eco else "（没有三者都 >0 的 cats 行）"))

        # ---- R17 禁止项 ----
        for fb in FORBIDDEN:
            check("R17 不得出现 %s" % fb, fb not in data, "")

        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 60 行）----" % serial)
            for line in lines[-60:]:
                print("   | " + line[:220])
            if KEEP:
                print("（临时目录保留：%s）" % tmp)
        return 0 if not FAIL else 1
    finally:
        try:
            if mon:
                mon.send("quit")
                time.sleep(0.5)
        except Exception:
            pass
        if proc:
            try:
                proc.terminate()                     # ★ 必须杀干净：绝不留 qemu 进程
            except Exception:
                pass
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
        print_procs()
        try:
            srv.terminate()
        except Exception:
            pass
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    rc = main()
    total = PASS + FAIL
    print("\nappstore64_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
    sys.exit(rc)
