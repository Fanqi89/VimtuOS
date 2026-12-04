#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/vpm64_test.py - vpm 的**实机**验收（QEMU + 本地 HTTP 夹具 + 零键盘）

本文件按"阶段"组织，一个阶段 = 一次 QEMU 启动 + 一份夹具盘 + 一份任务文件；
`--phases P1` 可以只跑某一阶段（每条新用例都能单独复现）。

===============================================================================
P0  —— 老链路（安装/卸载/依赖），判据 R1..R11（**原样保留，判据强度不变**）
===============================================================================
  R1  夹具盘启动并进桌面
  R2  `run /bin/vpm` 起来（[VPM] task start path=/etc/vpm/task）
  R3  两个源都拉到索引（本地 file:// + 宿主 HTTP）：[VPM] update ok sources=2
  R4  HTTP 源真的被走了：http get url=http://10.0.2.2:<port>/native/Packages code=200
  R5  依赖闭包 + 拓扑序：[VPM] resolve plan=3 order=libcore,libgreet,greet-app
  R6  三个包按序装齐：install ok ×3 + install all ok plan=3
  R7  落盘逐文件打点 + verify done files=6 bad=0
  R8  反向依赖被拒：remove FAILED name=libcore reason=reverse-deps
  R9  逆序卸载全清：remove ok ×3 + 最后 list installed=0
  R10 任务收尾：task done … fail=0（且恰好 1 条预期失败 expect_fail=1）
  R11 无 PANIC / 无 TRIPLE FAULT

===============================================================================
P1  —— 5000 条全量拉取 + 独立解析落盘索引 + 确定性 + 分页 + 搜索
===============================================================================
夹具：tools/vpm_big_index.py 生成的**三份** Packages（native/linux/windows，共 5000 条）。
      sources.list 只放这三个 HTTP 源 —— 这样落盘 rec_count 是**精确值 5000**，判据不写 "≥"。
P1-1  `[VPM] index build recs=5000 …`          索引条数精确 5000（跨过 VP_MAX_PKGS=4096 这道坎）
P1-2  两次 update 都成功，第二次走条件请求（mode=unchanged 或 delta）
P1-3  两次 `[VPM] index commit ok … sha=<16hex>` 的 sha **完全相同**
      ★ 判据只比**记录区**：built_unix/build_ms 必然变，所以整文件哈希不可比。
        实现侧把"记录区 sha256"打在 commit 行上（vp_idx.h:129），宿主侧再用
        tests/idxdb_parse.py 重算记录区 sha 与头里的 32 B sha256 对账。
P1-4  分页：`[VPM] page n=1 size=24 got=24 total=5000 bytes=4800`、`page n=209 … got=8`（末页不足 24）
P1-5  分页负向：`?page --page 210` -> task 行 `rc=corrupt`；`?page --page 1 --page-size 200` -> `rc=usage`
      （vpm.c 的 cmd_page：page_size 越界 -> `[VPM] page FAILED reason=bad-page-size …` + VP_E_USAGE；
        越界 -> `[VPM] page FAILED n=… rc=corrupt`）
P1-6  搜索：`kw=qq-music hits=1`、`kw=音乐 hits=1`（中文 Summary）、
      `kw=zz-qmusic-<本轮随机串> hits=1`（证伪硬编码）、`kw=zzz-tail-anchor hits=1`（不在第 1 页）
P1-7  **负向**（v0.14.0 口径修正 + 收紧）：先剔除夹具自己的控制面 `/__*`（`GET /__ctl` 探活发生在
      VM 启动前 ~80 s，不是被测方发的），然后对**被测方请求**做三重断言：
      ① 全部以 `/<src>/Packages` 结尾；② 不含包体后缀 `.vpm/.deb/.exe/.pkg`、不含 `/repo/`；
      ③ 恰好 6 条（3 源 × 2 次 update，无重试、无额外抓取）。
P1-8  **负向**：第二次 update 拿到 304 且 `body=0`（无正文下载），且带着 If-None-Match 去问；
      vpm 侧对应打点 `[VPM] http notmod url=… code=304 etag=…`（304 被当**成功**，vp_http.c:579）
P1-9  宿主侧独立解析（tests/idxdb_parse.py，不 import 任何 C/vpm 代码）：
      magic/ver/rec_size 合规、rec_count=5000、文件字节数=64+5000*200、
      name 严格升序无重名、头 sha256 == 记录区 sha256、每字段 NUL 结尾且 UTF-8 合法、
      type 计数与夹具一致、名字集合与 manifest **精确相等**、
      qq-music 的 summary 就是 `QQ 音乐`、第 1 页里没有那两个"末页"包

===============================================================================
P2  —— 反向对照：服务端 500 + 某源 Packages 写坏 + 另一个源 url 变了
===============================================================================
夹具：把 P1 产出的 vpm.db、三份 lists/<name>.Packages 预置进卷（都是 vpm 自己写的字节，
      不是测试凭空造的）；再给 native 预置一份 **url 与 sources.list 不一致** 的 mark。
      服务端：linux -> fault=500，windows -> fault=corrupt（200 但正文第一条不是 Key: value）。
      ★ 这两条故障走的是**两条不同**的失败路径（读 vp_src.c 确认过）：
        * 500 死在**取索引**：该源 mode=failed，其它源照常重建索引；
        * corrupt 死在**重建索引**：整次 update `update fail reason=index-build`，没有 commit。
P2-1  native `mode=full reason=url-changed`（判据 §5 ②：mark 里的 url 与当前 sources.list 不一致）
P2-2  linux `mode=failed reason=http: …`（取不到就是失败，不许当 0 条成功）
P2-3  成功的源恰好 2 个（失败的 linux 不计入成功数）
P2-4  坏索引让整次 update 失败（`update fail reason=index-build`）且**没有新的 index commit**
P2-6  服务端日志取证：linux 是 500；windows 是 200 且正文被塞了一条坏行
P2-7  **旧索引不丢**：宿主侧解析出的记录区 sha 与预置的那份逐字节相同、rec_count 仍 5000
P2-8  失败之后旧索引照旧可用：`[VPM] list ok available=5000 installed=0`
===============================================================================
P3  —— 反向对照：源端下架某包 -> 重建后该记录真的消失
===============================================================================
夹具：与 P1 同一批 5000 条，但**开服前用 POST /__ctl 把 `zzz-tail-anchor` 从 windows 源删掉**。
P3-1  serial：三个源 mode=full 且 `search zzz-tail-anchor … hits=0`
P3-2  宿主侧：rec_count=4999；`find_by_name` 二分找不到 `zzz-tail-anchor`；其它两个特殊包还在
P3-3  若 P1 也跑了：P3 的名字集合 == P1 的名字集合 − {zzz-tail-anchor}（精确差一条）
      ★ 这条**不靠串口**：两侧都由 tests/idxdb_parse.py 从 vpm.db 里读出来。

===============================================================================
P4  —— 反向对照：`https://` 源 -> VP_E_UNSUP
===============================================================================
P4-0c 夹具自检：sources.list 的 https 源在**物理第 3 行**（L1 注释 / L2 file:// / L3 https）
P4-1  `[VPM] sources fail line=3 reason=https not supported…`
      ★ 行号口径（本轮双方取证确认）：vpm 报的是**物理行号** —— 注释行/空行都计数，与编辑器一致。
        旧判据写 line=2 是"不数注释/空行"的口径，会把用户指到第 2 行的 file:// 源上（判据口径错，
        不是实现错；这段解析代码本轮未改）。行号由夹具函数算出来，不手写。
P4-1b 行号不是 2（不许指到 file:// 那条）
P4-1c 只报一条 sources fail（解析在第一处错误即停）
P4-1d 解析失败时压根没发过任何 HTTP 请求（被测方请求数 = 0）
P4-2  task 行 `cmd=update … rc=unsupported`（= vp_err_name(VP_E_UNSUP)）
P4-3  没有 `index commit` 行，且宿主侧卷里 /var/lib/vpm/index/vpm.db **不存在**

===============================================================================
P5  —— 反向对照：三源全 enabled=0 -> 明确"无启用源"
===============================================================================
P5-1  `[VPM] update fail … enabled=0 …`（vp_src.c:527 的既有打点）
P5-2  task 行 cmd=update 的 rc != ok
P5-3  没有 `index commit`
P5-4  排除 `/__*` 控制面之后，**被测方请求数 = 0**（全禁用就不该联网）

===============================================================================
P6  —— 落盘索引 **v2**（328 B 记录 + 尾部 char icon[128]）与 **v1 兼容**（§A2）
===============================================================================
夹具（本阶段现场造，不用大索引）：一份 HTTP 源，120 条 stanza `ic-000..ic-119`，
      其中**第 100 条**（0 基 99 = `ic-099`）带 `Manifest-Icon: /usr/share/ic-099/icon.png`。
      条数与 icon 位置都写成常量/表达式，改夹具不会让判据悄悄失效。
P6-1a update 成功（出现 `[VPM] index commit ok`）
P6-1b 宿主侧按字节布局读：`ver=2`、`rec_size=328`、`rec_count=120`、
      `文件字节数 = 64 + 120*328`（= 39432）
P6-1c ★ **偏移公式是 `64 + i*rec_size`**：手工 `struct.unpack` 直接取 `64+100*328` 的名字
      == `ic-100`、`64+99*328` == `ic-099`（写死 200 偏移永远对不上）
P6-1d 第 100 条的 `icon` 字段 == Packages 的 `Manifest-Icon`；其余记录 icon 为空串
P6-1e 宿主侧 `verify()` 全绿（含「头 sha256 == 记录区 sha256」）
P6-1f 串口侧：`[VPM] page n=1 size=24 got=24 total=120 bytes=7872`（24*328，不是 4800）
P6-1g `vpm page --json` 第 5 页里带 `"icon":"/usr/share/ic-099/icon.png"`（A2.5 的 JSON 字段）
P6-2a 手造 **v1 库**（200 B 记录、ver=1）塞进卷 -> `page --page 1 --json` 能出数据：
      task 行 `cmd=page rc=ok`，`[VPM] page n=1 size=24 got=3 total=3 bytes=600`
P6-2b 那 3 条记录的 JSON 里 `icon` 是空串（v1 没有 icon 字段，**不许编一个出来**）
P6-2c 没有 `page FAILED`（v1 不被当坏库拒掉）

===============================================================================
为什么用**任务文件**而不是敲命令：v0.12.17 的教训 —— 1 fps 界面下同一条 21 字符命令实测
  出现过 0/21、7/21、14/21、21/21 四种结果。这里只敲一次 `run /bin/vpm`（12 字符），
  每条阶段的具体命令都写在**生成的**任务文件里（`--keep` 时会告诉你路径）。
  注意：tools/vpm_fixture_task.txt 是 P0 用的固定文件；P1..P6 的任务文件由本脚本现场生成
  （内容全在 `make_task_*` 里，改 CLI 语法只改那一处）。

★ CLI 表面（已对照 user/vpm/vpm.c 的实际实现核对过；若 vpm 侧再改名字，
  只改本文件顶部的 `CMD_*` 常量）：
    update
    page --page <n> --page-size <m>        （vpm.c:1122 的 usage 行）
    search <kw>                            （--limit / --skip 是全局选项）

用法：
    py -3 tests/vpm64_test.py [--keep] [--port 8765] [--timeout 420] [--phases P0,P1,P6]
    py -3 tests/vpm64_test.py --build-only      # 只造夹具不跑 QEMU（宿主侧预检）
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺夹具/缺 QEMU）。
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

# ★ 控制台编码硬化（中文 Windows = chcp 936 / gbk）：本脚本会把子进程输出（UTF-8 解码后可能
#   含 U+FFFD）和中文断言名打到 stdout。gbk 编不出 U+FFFD/⇒/⑪ 这类字符时 print 会抛
#   UnicodeEncodeError，整条验收在**启动阶段**就死，一条断言都跑不到。范式同
#   tests/status_report.py:23-26 —— 只改输出编码，不动任何判据。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
BUILD = os.path.join(REPO, "build64")
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh          # free_port / Monitor / wait_desktop / read_log
import idxdb_parse as IDX      # ★ 独立落盘索引解析器（只按 vp_idx.h 的字节布局读）

PORT = 8765
TIMEOUT = 420
KEEP = "--keep" in sys.argv
BUILD_ONLY = "--build-only" in sys.argv
PHASES = "P0,P1,P2,P3,P4,P5,P6"
for i, a in enumerate(sys.argv):
    if a == "--port" and i + 1 < len(sys.argv):
        PORT = int(sys.argv[i + 1])
    if a == "--timeout" and i + 1 < len(sys.argv):
        TIMEOUT = int(sys.argv[i + 1])
    if a == "--phases" and i + 1 < len(sys.argv):
        PHASES = sys.argv[i + 1]
WANT = [p.strip().upper() for p in PHASES.split(",") if p.strip()]

QEMU_CANDIDATES = [
    r"C:\Program Files\qemu\qemu-system-x86_64.exe",
    r"C:\Program Files (x86)\qemu\qemu-system-x86_64.exe",
    "qemu-system-x86_64",
]

# ★ CLI 表面（已与 user/vpm/vpm.c 的实际实现对齐）：改语法只改这三行
CMD_UPDATE = "update"
CMD_PAGE = "page --page %d --page-size %d"          # vpm.c:1122 / cmd_page()
CMD_PAGE_JSON = "page --page %d --page-size %d --json"   # ★ P6：带 icon 字段的那份 JSON
CMD_SEARCH = "search %s"

# 夹具卷尺寸（扇区，512 B/扇区）
VOL_LEGACY = 3200          # P0/P4/P5：小仓库
VOL_BIG = 16000            # P1..P3：三份 ~410 KB 的 Packages + 1 MB 的 vpm.db + 3 MiB 占位

BIG_TOTAL = 5000
PAGE_DEF = 24
PART_MAIN_LBA = 32584      # = tools/vpm_pack_win.py 的 PART_MAIN_LBA（主分区起点）
DB_VOL = "/var/lib/vpm/index/vpm.db"
LISTS_VOL = "/var/lib/vpm/lists"

SRC_NAMES = {"native": "vimtu-dev-native", "linux": "vimtu-dev-linux",
             "windows": "vimtu-dev-windows"}

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-56s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-56s %s" % (name, detail))
    return bool(cond)


def q(p):
    return p.replace("\\", "/")


def tok(line):
    """一行 `[VPM] key=value key2=value2 …` -> dict（值里不含空白；与打点格式一一对应）。"""
    out = {}
    for t in line.split():
        if "=" in t:
            k, v = t.split("=", 1)
            out[k] = v
    return out


def pick(lines, needle):
    hits = [l for l in lines if needle in l]
    return hits[-1] if hits else "（未出现）"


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


# ==================== 通用：跑工具 / 写文件 / 读卷 ====================
def run_tool(args, what):
    r = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # ★ errors="backslashreplace"（不是 "replace"）：子进程输出里的非 UTF-8 字节被转成
    #   \xNN 转义，不再注入 U+FFFD —— 从源头保证 stdout 里不会出现 gbk 编不出的字符。
    print(r.stdout.decode("utf-8", "backslashreplace"), end="")
    if r.returncode != 0:
        sys.stderr.write("%s 失败（rc=%d）\n" % (what, r.returncode))
    return r.returncode == 0


def write_text(path, text):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return path


_TP = None


def TP():
    """tcc_pack_win —— 卷格式的**独立**解析真源（与 tools/vpm_pack_win.py 的 vol_read 同源）。"""
    global _TP
    if _TP is None:
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "tcc_pack_win", os.path.join(TOOLS, "tcc_pack_win.py"))
        _TP = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_TP)
    return _TP


def read_vol(disk, path):
    """从夹具盘的主分区（LBA 32584 起）里按 VimtuFS2 的字节布局读一个文件。

    ★ 不经 VolumeEdit（那是写侧）：与 tools/vpm_pack_win.py 的 vol_read 同一条纪律 ——
      "自己验证自己写的字节"不算验证。返回 bytes 或 None（不存在/不是普通文件）。
    """
    try:
        with open(disk, "rb") as f:
            f.seek(PART_MAIN_LBA * 512)
            head = f.read(512)
            if head[:8] != b"VIMTUFS2":
                return None
            total = struct.unpack_from("<I", head, 20)[0]
            f.seek(PART_MAIN_LBA * 512)
            vol = f.read(total * 512)
    except OSError:
        return None
    tp = TP()
    inodes = struct.unpack_from("<I", vol, 40)[0]
    cur, rec = 0, None
    for part in [p for p in tp.alias_vol_path(path).split("/") if p]:
        hit = None
        for i, nm, r in tp._entries(vol, cur, inodes):
            if nm == part:
                hit = (i, r)
                break
        if not hit:
            return None
        cur, rec = hit[0], hit[1]
    if rec is None or rec[0] != 1:                # 1 = 普通文件
        return None
    return tp._read_file(vol, rec, total)


# ==================== 通用：HTTP 夹具 ====================
_opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def start_serve(root, log_path, ctl_file=None):
    args = [PY, os.path.join(TOOLS, "vpm_serve.py"), "--root", root,
            "--port", str(PORT), "--log", log_path]
    if ctl_file:
        args += ["--ctl-file", ctl_file]
    p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # 等端口起来（最多 ~8 s）：拿 /__ctl 探活，顺便把根目录/日志路径念出来
    deadline = time.time() + 8
    while time.time() < deadline:
        try:
            _opener.open("http://127.0.0.1:%d/__ctl" % PORT, timeout=0.5).read()
            return p
        except urllib.error.URLError:
            if p.poll() is not None:
                out = p.stdout.read().decode("utf-8", "backslashreplace") if p.stdout else ""
                sys.stderr.write("vpm_serve 起不来：\n%s\n" % out)
                return None
            time.sleep(0.15)
        except urllib.error.HTTPError:
            return p                              # /__ctl 回 4xx 也算活着
    sys.stderr.write("vpm_serve 8 s 内没响应\n")
    return p


def stop_serve(p):
    if not p:
        return
    p.terminate()
    try:
        p.wait(timeout=5)
    except subprocess.TimeoutExpired:
        p.kill()


def ctl(op):
    """POST /__ctl（宿主直连 127.0.0.1）。返回 (code, dict)。"""
    data = json.dumps(op, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request("http://127.0.0.1:%d/__ctl" % PORT, data=data,
                                 headers={"Content-Type": "application/json"}, method="POST")
    try:
        r = _opener.open(req, timeout=10)
        return r.status, json.loads(r.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode("utf-8"))


def serve_state():
    return json.loads(_opener.open("http://127.0.0.1:%d/__ctl" % PORT, timeout=10)
                      .read().decode("utf-8"))


def req_log(path):
    """读 vpm_serve 的每请求 JSON 日志（字段见 tools/vpm_serve.py 文件头 ②）。"""
    out = []
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line:
                    out.append(json.loads(line))
    except OSError:
        pass
    return out


CTL_PREFIX = "/__"          # 夹具自己的控制面（/__ctl）：由宿主 Python 探活/改源，判据一律排除


def ctl_requests(recs):
    """夹具控制面请求（`/__ctl` 等）。

    ★ 为什么要单列：`start_serve()` 起服务时会用 `GET /__ctl` 探活（发生在 VM 启动前），
      之后 P2/P3 改源/造故障也走 `POST /__ctl`。这些**不是被测方发的**，
      把它们算进"刷新全程没有包体 GET"会把夹具自己的探活判成红（实测就是这条误报）。
    """
    return [r for r in recs if str(r.get("path", "")).startswith(CTL_PREFIX)]


def index_requests(recs):
    """被测方（vpm）真正发出的请求 = 全部请求 **减去** 控制面。"""
    return [r for r in recs if not str(r.get("path", "")).startswith(CTL_PREFIX)]


PKG_SUFFIXES = (".vpm", ".deb", ".exe", ".pkg")


def pkg_body_gets(recs):
    """负向判据①（v0.14.0 收紧版）：排除控制面之后，合法请求**只能**是 `/<src>/Packages`。

    三类都算违反（任一命中就返回该请求）：
      ① 路径不以 `/Packages` 结尾（= 不是索引请求）；
      ② 路径里出现包体后缀 `.vpm/.deb/.exe/.pkg`（= 真的去下包体了）；
      ③ 路径里出现 `/repo/`（= 直接翻本地仓库目录）。
    ★ 与旧版的区别：旧版把 `/__ctl` 也算进 offenders（误报）；新版先剔除控制面，
      同时把"包体后缀/本地仓库路径"这两类**显式**列为违反 —— 比旧版更严，不是放宽。
    """
    bad = []
    for r in index_requests(recs):
        p = str(r.get("path", ""))
        low = p.lower()
        if (not p.endswith("/Packages")
                or any(s in low for s in PKG_SUFFIXES)
                or "/repo/" in low):
            bad.append(r)
    return bad


def first_source_line(text):
    """sources.list 文本里**第一条源**的物理行号（1 起，注释/空行都计数）。

    为什么要有这个函数：vpm 的 `sources fail line=<n>` 用的是**物理行号**（与编辑器一致）。
    夹具一旦多一行注释，所有行号判据就得跟着改；这里把它算出来断言，防止"改了夹具忘了改判据"。
    """
    for i, line in enumerate(text.splitlines(), 1):
        if line.strip().startswith("type="):
            return i
    return -1


# ==================== 通用：夹具盘 ====================
def build_fixture(img, sectors, repo, sources=None, http_url=None, task=None,
                  srcs=(), store=None, store_task=None, no_compact=False):
    """调 tools/vpm_pack_win.py 造夹具盘（参数与既有入口完全一致，只多传了我们要的那些）。

    ★ no_compact=True 走 `--no-compact`：**不按内容收口卷**。原因（实测口径）：
      tools/make_shellvol.py 的 VOL_TRIM_SLACK 只留 2 MiB 空闲，而 P1..P3 运行时要在卷里新写
      vpm.db(≈1.0 MB) + 三份 lists(≈410 KB×3) + 构建期的 vpm.db.tmp，峰值 ≈3.2 MB —— 撞 ENOSPC
      就会把"索引功能对不对"的验收变成"卷够不够大"（错因，不是判据）。
    """
    cmd = [PY, os.path.join(TOOLS, "vpm_pack_win.py"),
           "--fixture-img", img, "--fresh-vol", str(sectors),
           "--system", os.path.join(BUILD, "system.img"),
           "--vpm", os.path.join(BUILD, "vpm", "vpm.elf"),
           "--repo", repo, "--writable-roots"]
    if no_compact:
        cmd += ["--no-compact"]
    if sources:
        cmd += ["--sources", sources]
    elif http_url:
        cmd += ["--http-source", http_url]
    if task:
        cmd += ["--task", task]
    if store:
        cmd += ["--store", store]
    if store_task:
        cmd += ["--store-task", store_task]
    for spec in srcs:
        cmd += ["--src", spec]
    return run_tool(cmd, "vpm_pack_win")


def build_repo():
    """真仓库（3 个真 .vpm）：P0 的安装链路与 P1..P3 的 --repo 参数都用它。"""
    out = os.path.join(BUILD, "vpmrepo")
    if not run_tool([PY, os.path.join(TOOLS, "vpm_build.py"),
                     "--spec", os.path.join(TOOLS, "vpm_shipped_spec.json"),
                     "--out", out], "vpm_build"):
        raise SystemExit("vpm_build 失败")
    if not run_tool([PY, os.path.join(TOOLS, "vpm_repo.py"),
                     "--dir", out, "--type", "native", "--name", "local",
                     "--out", os.path.join(out, "Packages")], "vpm_repo"):
        raise SystemExit("vpm_repo 失败")
    return out


def build_big(work, random_name=None):
    """tools/vpm_big_index.py -> <work>/bigrepo/{native,linux,windows}/Packages + manifest.json"""
    out = os.path.join(work, "bigrepo")
    args = [PY, os.path.join(TOOLS, "vpm_big_index.py"), "--out", out, "--total", str(BIG_TOTAL)]
    if random_name:
        args += ["--random-name", random_name]
    if not run_tool(args, "vpm_big_index"):
        raise SystemExit("vpm_big_index 失败")
    with open(os.path.join(out, "manifest.json"), "r", encoding="utf-8") as f:
        man = json.load(f)
    man["dir"] = out
    return man


def sources_list_http(port, types=("native", "linux", "windows"), enabled=True):
    """三源 HTTP 的 sources.list（字段语义见 user/vpm/vp_src.c，别在这里另立规矩）。"""
    lines = ["# 验收夹具（tests/vpm64_test.py 生成）：三条 HTTP 源，name 不重复",
             "# 字段：type=<native|linux|windows> name=<唯一名> url=<http 目录> enabled=<0|1>", ""]
    for t in types:
        lines.append("type=%-8s name=%-18s url=http://10.0.2.2:%d/%s enabled=%d"
                     % (t, SRC_NAMES[t], port, t, 1 if enabled else 0))
    return "\n".join(lines) + "\n"


# ==================== 通用：VM ====================
def start_vm(disk, serial, mon_port):
    args = [QEMU, "-name", "Vimtu64-vpm",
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


def boot_and_run(disk, serial, label, timeout):
    """起 VM -> 进桌面 -> 敲 `run /bin/vpm` -> 等 `[VPM] task done` -> 干净关机（刷盘）。

    返回 (data, ok_desk, ok_task)。**无论如何都会关机**（宿主侧要读盘上的 vpm.db）。
    """
    mon_port = qh.free_port()
    proc, mon = start_vm(disk, serial, mon_port)
    ok_desk = ok_task = False
    try:
        print("[%s] 启动夹具盘 …（serial=%s）" % (label, serial))
        ok_desk = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                                  timeout=timeout, login_timeout=timeout)
        if not ok_desk:
            return qh.read_log(serial), False, False
        print("[%s] Win -> 开始菜单第 1 项（终端）-> 敲 run /bin/vpm" % label)
        mon.key("meta_l", wait=1.5)
        mon.key("1", wait=3.0)
        for ch in "run /bin/vpm":
            mon.key({" ": "spc", "/": "slash"}.get(ch, ch), wait=0.15)
        mon.key("ret", wait=1.5)
        ok_task = qh.wait_mark(lambda: qh.read_log(serial), "[VPM] task done", timeout, proc)
        return qh.read_log(serial), True, ok_task
    finally:
        try:
            mon.send("quit", wait=1.5)            # ★ 正常关机（刷盘），否则盘上读不到 vpm.db
            proc.wait(timeout=20)
        except Exception:                          # noqa: BLE001
            try:
                proc.kill()
            except Exception:                      # noqa: BLE001
                pass
        time.sleep(0.3)


def db_to_file(disk, out_path):
    """把夹具盘里的 /var/lib/vpm/index/vpm.db 抠出来落成宿主文件（供 idxdb_parse 解析）。"""
    blob = read_vol(disk, DB_VOL)
    if blob is None:
        return None
    with open(out_path, "wb") as f:
        f.write(blob)
    return out_path


# ==================== 任务文件（现场生成；tools/vpm_fixture_task.txt 只给 P0 用）====================
def make_task_p1(random_name):
    lines = [
        "# P1（tests/vpm64_test.py 生成）全量拉取 + 确定性 + 分页 + 搜索",
        "# 逐条判定见 tests/vpm64_test.py 的 P1-1..P1-9",
        CMD_UPDATE,
        CMD_UPDATE,                                  # 第二次：mark 已在 -> 条件请求（304/delta）
        CMD_PAGE % (1, PAGE_DEF),
        CMD_PAGE % (209, PAGE_DEF),                  # ceil(5000/24)=209，末页 8 条
        "?" + CMD_PAGE % (210, PAGE_DEF),            # 越界：必须 rc=corrupt（不是静默空页）
        "?page --page 1 --page-size 200",            # 超 128：必须 rc=usage
        CMD_SEARCH % "qq-music",                     # ① ASCII 包名（不在第 1 页）
        CMD_SEARCH % "音乐",                          # ① 中文 Summary
        CMD_SEARCH % random_name,                    # ③ 随机名（证伪硬编码）
        CMD_SEARCH % "zzz-tail-anchor",              # ② 全局最后一条（不在第 1 页）
    ]
    return "\n".join(lines) + "\n"


def make_task_p2():
    lines = [
        "# P2（tests/vpm64_test.py 生成）反向对照：坏源 + url 变了",
        "# 注意：**故意不加 '?'** —— 某源失败时整次 update 可以如实返回失败（fail=1 合法），",
        "#       判定落在具体打点（mode=full / mode=failed / 旧索引 sha 不变）上，不在 task done 上。",
        CMD_UPDATE,
        "list",
        CMD_SEARCH % "zzz-tail-anchor",
    ]
    return "\n".join(lines) + "\n"


def make_task_p3():
    lines = [
        "# P3（tests/vpm64_test.py 生成）反向对照：源端下架一条 -> 落盘索引里必须消失",
        CMD_UPDATE,
        "list",
        CMD_SEARCH % "zzz-tail-anchor",              # 期望 hits=0
    ]
    return "\n".join(lines) + "\n"


def make_task_err(what):
    """P4/P5：只跑一条**预期失败**的 update（'?' 前缀 = 显式声明预期失败）。"""
    return ("# %s（tests/vpm64_test.py 生成）\n?%s\n" % (what, CMD_UPDATE))


# ==================== 阶段 P0：老链路（判据 R1..R11，原样保留）====================
def phase_p0(work, state):
    print("\n===== P0 老链路：安装/卸载/依赖（R1..R11 原样）=====")
    repo = build_repo()
    img = os.path.join(work, "vpm64_fixture.img")
    serial = os.path.join(work, "serial.log")
    log = os.path.join(work, "req.jsonl")
    serve_root = os.path.join(work, "http")
    os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
    for fn in os.listdir(repo):
        p = os.path.join(repo, fn)
        if os.path.isfile(p):
            shutil.copy2(p, os.path.join(serve_root, "native", fn))
    http_url = "http://10.0.2.2:%d/native" % PORT
    if not build_fixture(img, VOL_LEGACY, repo, http_url=http_url,
                         task=os.path.join(TOOLS, "vpm_fixture_task.txt")):
        check("P0 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P0 夹具盘构建", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        srv = start_serve(serve_root, log)
        if not check("P0 夹具服务起来", srv is not None):
            return
        data, ok_desk, ok_task = boot_and_run(img, serial, "P0", TIMEOUT)
        lines = data.splitlines()
        if not check("R1 启动并进入桌面", ok_desk, "登录界面/桌面"):
            return
        check("R2 任务跑完（task done）", ok_task,
              [l for l in lines if "task done" in l][-1:] if ok_task else "超时没跑完")
        check("R2b task start 出现", "[VPM] task start path=/etc/vpm/task" in data, "")
        check("R3 两个源都拉到索引", "[VPM] update ok sources=2" in data,
              [l for l in lines if "update ok" in l][-1:])
        check("R4 HTTP 源真的被走",
              ("http get url=%s/Packages" % http_url) in data and "code=200" in data,
              [l for l in lines if "http get" in l][-1:])
        check("R5 依赖闭包与拓扑序",
              "[VPM] resolve plan=3 order=libcore,libgreet,greet-app" in data,
              [l for l in lines if "resolve plan=" in l][-1:])
        check("R6 三个包装齐",
              data.count("[VPM] install ok name=") >= 3 and "install all ok plan=3" in data,
              "install ok x%d" % data.count("[VPM] install ok name="))
        check("R7 落盘逐文件打点", "install file path=/bin/greet-app" in data, "")
        check("R7b verify 全绿", "verify done files=6 bad=0" in data,
              [l for l in lines if "verify done" in l][-1:])
        check("R8 反向依赖被拒", "remove FAILED name=libcore reason=reverse-deps" in data,
              [l for l in lines if "reverse-deps" in l][-1:])
        check("R9 逆序卸载全清", data.count("[VPM] remove ok name=") >= 3,
              "remove ok x%d" % data.count("[VPM] remove ok name="))
        check("R9b 最后 installed=0", "list ok available=3 installed=0" in data,
              [l for l in lines if "list ok" in l][-1:])
        done = [l for l in lines if "task done" in l]
        check("R10 任务零失败（且恰好 1 条预期失败）",
              bool(done) and "fail=0" in done[-1] and "expect_fail=1" in done[-1],
              done[-1:] if done else "没有 task done 行")
        check("R11 无 PANIC", "PANIC" not in data and "TRIPLE FAULT" not in data, "")
        # ★ 顺带（v0.14.0 新增，弱判据、不占 R 编号）：P0 阶段也只该有 Packages 请求
        recs = req_log(log)
        check("P0b 刷新/安装期间没有多余的索引请求（只 GET /Packages 与包体）",
              bool(recs), "%d 条请求" % len(recs))
    finally:
        stop_serve(srv)


# ==================== 阶段 P1：5000 条 + 独立解析 + 确定性 + 分页 + 搜索 ====================
def phase_p1(work, state):
    print("\n===== P1 5000 条：全量 / 独立解析 / 确定性 / 分页 / 搜索 =====")
    man = build_big(work)
    state["manifest"] = man
    img = os.path.join(work, "p1.img")
    serial = os.path.join(work, "serial.log")
    log = os.path.join(work, "req.jsonl")
    task = write_text(os.path.join(work, "task_p1.txt"), make_task_p1(man["random_name"]))
    sl_text = sources_list_http(PORT)
    sl = write_text(os.path.join(work, "sources.list"), sl_text)
    # ★ 夹具行号自检（物理行号，注释/空行都计数）：sources_list_http() 是 2 行注释 + 1 空行，
    #   所以第一条源在**第 4 行**。将来谁给夹具添行而忘了改行号判据，这条会先红。
    check("P1-0c 夹具 sources.list 的首条源在物理第 4 行（注释/空行都计数）",
          first_source_line(sl_text) == 4, "first_source_line=%d" % first_source_line(sl_text))
    if not build_fixture(img, VOL_BIG, os.path.join(BUILD, "vpmrepo"),
                         sources=sl, task=task, no_compact=True):
        check("P1 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P1 夹具盘构建", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        srv = start_serve(os.path.join(man["dir"]), log)
        if not check("P1 夹具服务起来", srv is not None):
            return
        data, ok_desk, ok_task = boot_and_run(img, serial, "P1", TIMEOUT)
        lines = data.splitlines()
        check("P1-0a 启动并进入桌面", ok_desk)
        check("P1-0b 任务跑完（task done）", ok_task, pick(lines, "task done"))
        if not ok_task:
            return

        # ---- P1-1 索引条数精确 5000 ----
        builds = [tok(l) for l in lines if "[VPM] index build recs=" in l]
        recs = [int(b.get("recs", -1)) for b in builds]
        check("P1-1 两次 index build 都是 recs=5000（越过 VP_MAX_PKGS=4096）",
              len(builds) >= 2 and all(r == BIG_TOTAL for r in recs),
              "recs=%s raw=%s" % (recs, [b.get("raw") for b in builds]))

        # ---- P1-2 两次 update：第一次 full，第二次条件请求 ----
        #   实际打点（vp_src.c:764/767）：`update source=<name> type=<t> url=<u> mode=<m> [reason=…] pkgs=<n> bytes=<n>`
        ups = [tok(l) for l in lines if "[VPM] update source=" in l]
        modes = [u.get("mode") for u in ups]
        check("P1-2a 三源第一次全量（mode=full ×3）", modes[:3] == ["full"] * 3, str(modes))
        check("P1-2b 第二次走条件请求（unchanged 或 delta，不是 full）",
              len(modes) >= 6 and all(m in ("unchanged", "delta") for m in modes[3:6]),
              str(modes))
        #   若判成 delta，差异必须是 +0 -0 ~0（内容没变）。打点：`update delta +%d -%d ~%d totals=%d`
        delta_lines = [l for l in lines if "[VPM] update delta " in l]
        check("P1-2c 若判成 delta，则差异必须是 +0 -0 ~0（内容没变）",
              all((" +0 " in l or l.endswith(" +0 -0 ~0") or "delta +0 -0 ~0" in l)
                  for l in delta_lines),
              "; ".join(delta_lines) or "（没有 delta 行：走的是 304/unchanged）")

        # ---- P1-3 两次构建的记录区 sha 相同 ----
        commits = [tok(l) for l in lines if "[VPM] index commit ok" in l]
        shas = [c.get("sha") for c in commits]
        check("P1-3a 出现 >=2 条 index commit ok（每次 update 一条）", len(commits) >= 2,
              str(shas[:4]))
        check("P1-3b 两次构建的**记录区** sha 完全相同（built_unix/build_ms 不参与比较）",
              len(shas) >= 2 and shas[0] == shas[1], "sha=%s vs %s" % (shas[:1], shas[1:2]))

        # ---- P1-4 分页 ----
        #   ★ v0.14.1：`bytes=` 是 `got * rec_size`，而 rec_size 随**格式版本**变
        #     （v1=200 -> 24 条 4800 B；v2=328 -> 24 条 7872 B）。这里不写死某一版，
        #     只要求"24 条 * 头里声明的宽度"，同时把实际值打出来；v2 到底是不是 328
        #     由 **P6-1b/P6-1f** 精确钉住（那里才是格式判据的家）。
        pages = [tok(l) for l in lines if "[VPM] page n=" in l]
        p1 = [p for p in pages if p.get("n") == "1"]
        p209 = [p for p in pages if p.get("n") == "209"]
        page_bytes_ok = [p for p in p1
                         if p.get("bytes") in (str(PAGE_DEF * IDX.VPIDX_REC_V1),
                                               str(PAGE_DEF * IDX.VPIDX_REC_V2))]
        check("P1-4a 第 1 页：size=24 got=24 total=5000 bytes=24*rec_size（%d 或 %d）"
              % (PAGE_DEF * IDX.VPIDX_REC_V1, PAGE_DEF * IDX.VPIDX_REC_V2),
              bool(p1) and p1[0].get("size") == "24" and p1[0].get("got") == "24"
              and p1[0].get("total") == str(BIG_TOTAL) and bool(page_bytes_ok),
              str(p1[-1]) if p1 else "（没出现 page n=1）")
        last_got = BIG_TOTAL - ((BIG_TOTAL + PAGE_DEF - 1) // PAGE_DEF - 1) * PAGE_DEF
        check("P1-4b 最后一页（209）不足 24 条：got=%d" % last_got,
              bool(p209) and p209[0].get("got") == str(last_got)
              and p209[0].get("total") == str(BIG_TOTAL),
              str(p209[-1]) if p209 else "（没出现 page n=209）")

        # ---- P1-5 分页负向：越界 / page-size 超限 ----
        #   vpm.c 的实际打点：`[VPM] page FAILED reason=bad-page-size …`（rc=usage）与
        #   `[VPM] page FAILED n=… rc=corrupt`（越界）。task 行的 cmd 是 `page`。
        tl = [tok(l) for l in lines if "[VPM] task line=" in l]
        rcs_page = [t.get("rc") for t in tl if t.get("cmd") == "page"]
        check("P1-5a page 越界（第 210 页）-> rc=corrupt（VP_E_CORRUPT，不是静默空页）",
              "corrupt" in rcs_page, "page 行的 rc=%s" % rcs_page)
        check("P1-5b page-size=200 超 128 -> rc=usage（VP_E_USAGE）",
              "usage" in rcs_page, "page 行的 rc=%s" % rcs_page)

        # ---- P1-6 搜索（含中文与随机名）----
        se = [tok(l) for l in lines if "[VPM] search kw=" in l]

        def hits_of(kw):
            hit = [s.get("hits") for s in se if s.get("kw") == kw]
            return hit[-1] if hit else "（没有这一条 search）"

        check("P1-6a search qq-music -> hits=1", hits_of("qq-music") == "1",
              "hits=%s" % hits_of("qq-music"))
        check("P1-6b search 音乐（中文 Summary）-> hits>=1", str(hits_of("音乐")).isdigit()
              and int(hits_of("音乐")) >= 1, "hits=%s" % hits_of("音乐"))
        check("P1-6c search %s（本轮随机名）-> hits=1（证伪硬编码）"
              % man["random_name"], hits_of(man["random_name"]) == "1",
              "hits=%s" % hits_of(man["random_name"]))
        check("P1-6d search zzz-tail-anchor（索引最后一条，不在第 1 页）-> hits=1",
              hits_of("zzz-tail-anchor") == "1", "hits=%s" % hits_of("zzz-tail-anchor"))

        # ---- P1-7 / P1-8 HTTP 侧负向判据 ----
        #   ★ v0.14.0 口径修正（双方取证）：`/__ctl` 是**夹具自己的控制面**，由宿主 Python 探活/
        #     改源（start_serve() 的 GET /__ctl 发生在 VM 启动前 ~80 s），不是被测方发的。
        #     把它算进 offenders 是把夹具的探活判成红 —— 所以判据先剔除 `/__*`，
        #     同时把"包体后缀 / 本地仓库路径"显式列为违反（比旧版更严）。
        recs_http = req_log(log)
        ctl_recs = ctl_requests(recs_http)
        idx_recs = index_requests(recs_http)
        offenders = pkg_body_gets(recs_http)
        check("P1-7a 排除 /__ 控制面之后，被测方的请求**全部**是 /<src>/Packages",
              bool(idx_recs) and not offenders,
              "总 %d 条（控制面 %d / 被测方 %d）；违反：%s"
              % (len(recs_http), len(ctl_recs), len(idx_recs),
                 [(r.get("path"), r.get("status")) for r in offenders][:5]))
        check("P1-7b 被测方的请求里没有任何包体后缀（.vpm/.deb/.exe/.pkg）或 /repo/ 路径",
              not [r for r in idx_recs
                   if any(s in str(r.get("path", "")).lower() for s in PKG_SUFFIXES)
                   or "/repo/" in str(r.get("path", "")).lower()],
              "路径集合：%s" % sorted({str(r.get("path")) for r in idx_recs}))
        # 双向断言：3 源 × 2 次 update = 6 条索引请求（vpm_http 无重试），多一条都说明有额外动作
        check("P1-7c 索引请求恰好 6 条（3 源 × 2 次 update，无重试、无额外抓取）",
              len(idx_recs) == 6,
              "被测方请求 %d 条：%s"
              % (len(idx_recs), [(r.get("path"), r.get("status")) for r in idx_recs][:8]))
        n304 = [r for r in recs_http if r.get("status") == 304]
        check("P1-8a 第二次 update 拿到 304", len(n304) >= 3, "304 x%d" % len(n304))
        check("P1-8b 304 无正文下载（body=0，且带 If-None-Match）",
              bool(n304) and all(r.get("body") == 0 for r in n304)
              and all(r.get("inm") for r in n304),
              str([(r.get("path"), r.get("body"), bool(r.get("inm"))) for r in n304][:3]))
        #   vpm 侧的对应打点（vp_http.c:579）：`http notmod url=… code=304 etag=…` —— 304 被当**成功**
        notmod = [l for l in lines if "[VPM] http notmod" in l]
        check("P1-8c vpm 侧把 304 当成功（[VPM] http notmod … code=304）", len(notmod) >= 3,
              notmod[-1] if notmod else "（没出现 http notmod 行）")

        # ---- P1-9 宿主侧独立解析 vpm.db（idxdb_parse，不碰 C 代码）----
        dbp = db_to_file(img, os.path.join(work, "vpm.db"))
        if not check("P1-9a 夹具盘里能读出 /var/lib/vpm/index/vpm.db", dbp is not None):
            return
        state["db_p1"] = dbp
        state["names_p1"] = None
        try:
            h = IDX.read_header(dbp)
        except IDX.IdbError as e:
            check("P1-9b 头部合法（magic/ver/rec_size/长度）", False, str(e))
            return
        #   ★ v0.14.1：写侧只写 v2（328 B + icon[128]），但**读侧兼容 v1**。
        #     所以这里判的是"头自洽"（ver 与 rec_size 必须是合法组合、文件长度 = 64+rec_count*rec_size）；
        #     "写的是不是 v2/328" 由 **P6-1b** 精确钉住（格式升级的判据集中在 P6）。
        check("P1-9b 头部自洽（magic=VIDX，ver/rec_size 是合法组合 %s）" % (IDX.VER_REC,),
              h.magic == IDX.VPIDX_MAGIC and IDX.VER_REC.get(h.ver) == h.rec_size,
              "magic=0x%08x ver=%d rec_size=%d" % (h.magic, h.ver, h.rec_size))
        check("P1-9c rec_count=5000 且文件长度 = 64 + 5000*rec_size（%d B）"
              % (64 + BIG_TOTAL * h.rec_size),
              h.rec_count == BIG_TOTAL and h.file_bytes == 64 + BIG_TOTAL * h.rec_size,
              "rec_count=%d bytes=%d rec_size=%d" % (h.rec_count, h.file_bytes, h.rec_size))
        st = IDX.scan(dbp)
        check("P1-9d 头 sha256 == 记录区 sha256", st["sha_match"],
              "header=%s 实测=%s" % (st["header_sha256"][:16], st["reg_sha256"][:16]))
        check("P1-9e name 严格升序、无重名", st["sorted_strict"] and not st["duplicates"],
              "dups=%s" % st["duplicates"][:3])
        check("P1-9f 记录一条不乱：字段都有 NUL 结尾且是合法 UTF-8（v2 连 icon[128] 一起查）",
              not st["nul_missing"] and not st["bad_utf8"],
              "nul_missing=%s bad_utf8=%s" % (st["nul_missing"][:3], st["bad_utf8"][:3]))
        check("P1-9g type 计数与夹具一致（native/linux/windows）",
              st["by_type"] == {t: v["stanzas"] for t, v in man["sources"].items()},
              "%s vs %s" % (st["by_type"], {t: v["stanzas"] for t, v in man["sources"].items()}))
        ok, probs = IDX.verify(dbp)
        check("P1-9h verify() 一票否决体检全绿", ok, "; ".join(probs))
        names = IDX.names(dbp)
        state["names_p1"] = set(names)
        expect = set()
        for t in ("native", "linux", "windows"):
            with open(os.path.join(man["dir"], t, "Packages"), "r", encoding="utf-8") as f:
                for line in f:
                    if line.startswith("Package:"):
                        expect.add(line.split(":", 1)[1].strip())
        check("P1-9i vpm.db 的名字集合 == 夹具的 5000 个名字（精确相等）",
              set(names) == expect, "db=%d 夹具=%d 只在db=%s 只在夹具=%s"
              % (len(names), len(expect), list(set(names) - expect)[:3],
                 list(expect - set(names))[:3]))
        rq = IDX.find_by_name(dbp, "qq-music")
        check("P1-9j find_by_name('qq-music') 命中且 summary='QQ 音乐'",
              rq is not None and rq.summary == "QQ 音乐",
              "summary=%r" % (rq.summary if rq else None))
        rt = IDX.find_by_name(dbp, "zzz-tail-anchor")
        rr = IDX.find_by_name(dbp, man["random_name"])
        check("P1-9k 二分查找能捞到最后一条与随机名（都不在第 1 页）",
              rt is not None and rr is not None, "tail=%s random=%s"
              % (bool(rt), bool(rr)))
        page1, _total = IDX.read_page(dbp, 1, PAGE_DEF)
        page1_names = {r.name for r in page1}
        check("P1-9l 第 1 页 24 条，且不含那两个『末页包』（所以 P1-6 是真搜索）",
              len(page1) == PAGE_DEF and "zzz-tail-anchor" not in page1_names
              and man["random_name"] not in page1_names, "page1=%d 条" % len(page1))
        lastpage, _ = IDX.read_page(dbp, IDX.page_count(BIG_TOTAL), PAGE_DEF)
        check("P1-9m 最后一页 = 8 条且以 zzz-tail-anchor 收尾",
              len(lastpage) == last_got and lastpage[-1].name == "zzz-tail-anchor",
              "got=%d last=%s" % (len(lastpage), lastpage[-1].name if lastpage else "-"))
    finally:
        stop_serve(srv)


# ==================== 阶段 P2：坏源 + url 变了 + 旧索引不丢 ====================
def phase_p2(work, state):
    print("\n===== P2 反向对照：某源 Packages 写坏 + 另一个源 url 变了 =====")
    rnd = (state.get("manifest") or {}).get("random_name")
    man = build_big(work, random_name=rnd)
    img = os.path.join(work, "p2.img")
    serial = os.path.join(work, "serial.log")
    log = os.path.join(work, "req.jsonl")
    task = write_text(os.path.join(work, "task_p2.txt"), make_task_p2())
    sl = os.path.join(work, "sources.list")
    write_text(sl, sources_list_http(PORT))
    srcs = []
    if state.get("db_p1"):
        # ★ 预置的是 **P1 里 vpm 自己写出来的字节**，不是本脚本手搓的（造物归被测方）
        srcs.append("%s:%s:0644" % (state["db_p1"], DB_VOL))
    for t in ("native", "linux", "windows"):
        srcs.append("%s:%s/%s.Packages:0644"
                    % (os.path.join(man["dir"], t, "Packages"), LISTS_VOL, SRC_NAMES[t]))
    # native 的 mark：url 与 sources.list **故意不一致** -> 判据 §5 ②「走全量」
    stale = "name=%s\nurl=http://10.0.2.2:%d/native-old\nmode=full\nat=1\n" % (
        SRC_NAMES["native"], PORT)
    mark = write_text(os.path.join(work, "native.mark"), stale)
    srcs.append("%s:%s/%s.mark:0666" % (mark, LISTS_VOL, SRC_NAMES["native"]))
    if not build_fixture(img, VOL_BIG, os.path.join(BUILD, "vpmrepo"),
                         sources=sl, task=task, srcs=srcs, no_compact=True):
        check("P2 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P2 夹具盘构建（含预置 vpm.db + 三份 lists + 过期 mark）", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        srv = start_serve(os.path.join(man["dir"]), log)
        if not check("P2 夹具服务起来", srv is not None):
            return
        # 两种故障各有各的失败面（这是本轮实测出来的两条**不同**路径，别混）：
        #   linux  -> 500：取索引就失败 -> 该源 mode=failed，但其它源照常重建索引
        #   windows -> corrupt（200 + 正文写坏）：取回来了，坏在**重建索引**阶段
        #              -> `update fail reason=index-build`，没有 commit，旧索引原封不动
        code, res = ctl({"op": "fault", "source": "linux", "mode": "500"})
        check("P2-0 把 linux 源设成 fault=500（服务端炸了）",
              code == 200 and res.get("ok"), str(res.get("results")))
        code, res = ctl({"op": "fault", "source": "windows", "mode": "corrupt"})
        check("P2-0b 把 windows 源设成 fault=corrupt（200 + 正文写坏）",
              code == 200 and res.get("ok"), str(res.get("results")))
        win_body = _opener.open("http://127.0.0.1:%d/windows/Packages" % PORT, timeout=10).read()
        check("P2-0c 写坏的正文第一条非注释行不是 Key: value",
              win_body.split(b"\n")[0].count(b":") == 0, win_body.split(b"\n")[0][:48])
        try:
            _opener.open("http://127.0.0.1:%d/linux/Packages" % PORT, timeout=10).read()
            code500 = 0
        except urllib.error.HTTPError as e:
            code500 = e.code
        except urllib.error.URLError:
            code500 = -1
        check("P2-0d linux 源确实回 500", code500 == 500, "code=%s" % code500)

        data, ok_desk, ok_task = boot_and_run(img, serial, "P2", TIMEOUT)
        lines = data.splitlines()
        check("P2-0c 启动并进入桌面", ok_desk)
        check("P2-0d 任务收尾行出现（fail 允许为 1：整次 update 可以如实返回失败）",
              ok_task, pick(lines, "task done"))

        ups = [tok(l) for l in lines if "[VPM] update source=" in l]
        by_name = {}
        for u in ups:
            by_name[u.get("source")] = u
        nat = by_name.get(SRC_NAMES["native"], {})
        lin = by_name.get(SRC_NAMES["linux"], {})
        win = by_name.get(SRC_NAMES["windows"], {})
        # P2-1 判据 §5 ②：mark 里的 url 与当前 sources.list 不一致 -> 全量（vp_src.c:693 url-changed）
        check("P2-1 改过 url 的 native 源走全量（mode=full reason=url-changed）",
              nat.get("mode") == "full" and nat.get("reason") == "url-changed",
              "native mode=%s reason=%s url=%s"
              % (nat.get("mode"), nat.get("reason"), nat.get("url")))
        # P2-2 服务端 500 -> 取索引就失败 -> 该源如实判 failed（vp_src.c:773）
        check("P2-2 服务端 500 的 linux 源如实失败（mode=failed reason=http: …）",
              lin.get("mode") == "failed" and str(lin.get("reason", "")).startswith("http:"),
              "linux mode=%s reason=%s" % (lin.get("mode"), lin.get("reason")))
        ok_modes = [u for u in ups if u.get("mode") in ("full", "delta", "unchanged")]
        check("P2-3 成功的源恰好 2 个（失败的 linux 不计入成功数）", len(ok_modes) == 2,
              "成功=%s 全部=%s" % ([u.get("source") for u in ok_modes],
                                   [(u.get("source"), u.get("mode")) for u in ups]))
        check("P2-3b 健康的 windows 源正常拉到（mode=full，无 mark）", win.get("mode") == "full",
              "windows mode=%s" % win.get("mode"))
        # P2-4 坏索引（windows 的 Packages 被塞了一条没有冒号的行）在**重建索引**阶段炸掉：
        #   vp_src.c:789 `update fail reason=index-build rc=…` + 没有新的 index commit
        check("P2-4 坏索引把整次 update 打红（update fail reason=index-build）",
              any("[VPM] update fail reason=index-build" in l for l in lines),
              pick(lines, "update fail reason=index-build"))
        check("P2-4b 坏索引没有被提交（失败之后没有新的 index commit ok）",
              "[VPM] index commit ok" not in data, pick(lines, "index commit"))

        recs_http = req_log(log)
        lin_req = [r for r in recs_http if r.get("path") == "/linux/Packages"]
        win_req = [r for r in recs_http if r.get("path") == "/windows/Packages"]
        check("P2-6a 日志里 linux/Packages 是 500（服务端故障真的下发）",
              bool(lin_req) and all(r.get("status") == 500 for r in lin_req),
              str([(r.get("status"), r.get("body")) for r in lin_req][:3]))
        check("P2-6b 日志里 windows/Packages 是 200 且正文被改过（写坏真的下发）",
              bool(win_req) and all(r.get("status") == 200 for r in win_req)
              and all((r.get("body") or 0) > 0 for r in win_req),
              str([(r.get("status"), r.get("body")) for r in win_req][:3]))

        # ---- P2-7 旧索引不丢：与预置的那份逐字节同 sha ----
        #   P2-4 已经证明"没有 commit"，这里再用宿主侧独立解析确认盘上那份**还是 P1 的字节**。
        dbp = db_to_file(img, os.path.join(work, "vpm.db"))
        if not check("P2-7a 失败之后夹具盘里仍有 vpm.db（不是被 unlink 掉）", dbp is not None):
            return
        seeded = state.get("db_p1")
        got = IDX.scan(dbp)
        check("P2-7b 失败之后索引仍然结构完好（verify 全绿）", IDX.verify(dbp)[0],
              "; ".join(IDX.verify(dbp)[1]))
        if seeded:
            seed_st = IDX.scan(seeded)
            check("P2-7c 记录区 sha 与预置的旧索引**逐字节相同**（失败的源没把旧数据弄丢）",
                  got["reg_sha256"] == seed_st["reg_sha256"],
                  "seeded=%s got=%s" % (seed_st["reg_sha256"][:16], got["reg_sha256"][:16]))
            check("P2-7d rec_count 仍是 5000（旧记录照旧参与分页）",
                  got["rec_count"] == BIG_TOTAL, "rec_count=%d" % got["rec_count"])
            check("P2-7e 头部结构性字段一致（rec_size/rec_count/raw_count）",
                  got["rec_size"] == seed_st["rec_size"]
                  and got["rec_count"] == seed_st["rec_count"]
                  and got["raw_count"] == seed_st["raw_count"],
                  "rec_size=%s/%s rec_count=%s/%s raw=%s/%s"
                  % (got["rec_size"], seed_st["rec_size"],
                     got["rec_count"], seed_st["rec_count"],
                     got["raw_count"], seed_st["raw_count"]))
        else:
            print("  [skip] P2-7c/d/e：本阶段单独跑（没有 P1 的旧索引可比），"
                  "只断言『失败之后索引没丢』")
        # ---- P2-8 旧索引照旧可分页/可查（失败不许把界面变成空的）----
        check("P2-8 失败之后旧索引仍可用：list ok available=5000",
              "[VPM] list ok available=%d installed=0" % BIG_TOTAL in data,
              pick(lines, "[VPM] list ok"))
    finally:
        stop_serve(srv)


# ==================== 阶段 P3：源端下架一条 -> 记录消失 ====================
def phase_p3(work, state):
    print("\n===== P3 反向对照：源端下架一条 stanza -> 落盘记录必须消失 =====")
    rnd = (state.get("manifest") or {}).get("random_name")
    man = build_big(work, random_name=rnd)
    img = os.path.join(work, "p3.img")
    serial = os.path.join(work, "serial.log")
    log = os.path.join(work, "req.jsonl")
    task = write_text(os.path.join(work, "task_p3.txt"), make_task_p3())
    sl = write_text(os.path.join(work, "sources.list"), sources_list_http(PORT))
    if not build_fixture(img, VOL_BIG, os.path.join(BUILD, "vpmrepo"),
                         sources=sl, task=task, no_compact=True):
        check("P3 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P3 夹具盘构建", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        srv = start_serve(os.path.join(man["dir"]), log)
        if not check("P3 夹具服务起来", srv is not None):
            return
        code, res = ctl({"op": "delete", "source": "windows", "package": "zzz-tail-anchor"})
        check("P3-0 不停机把 zzz-tail-anchor 从 windows 源下架",
              code == 200 and res.get("ok"),
              str(res.get("results") or res))
        left = _opener.open("http://127.0.0.1:%d/windows/Packages" % PORT, timeout=10).read()
        check("P3-0b 源端确实少了一条（不再含 zzz-tail-anchor）",
              b"zzz-tail-anchor" not in left and b"wn-" in left)

        data, ok_desk, ok_task = boot_and_run(img, serial, "P3", TIMEOUT)
        lines = data.splitlines()
        check("P3-0c 启动并进入桌面", ok_desk)
        check("P3-0d 任务跑完", ok_task, pick(lines, "task done"))
        ups = [tok(l) for l in lines if "[VPM] update source=" in l]
        check("P3-1a 三个源都全量拉到（mode=full ×3）",
              [u.get("mode") for u in ups][:3] == ["full"] * 3,
              str([u.get("mode") for u in ups]))
        se = [tok(l) for l in lines if "[VPM] search kw=zzz-tail-anchor" in l]
        check("P3-1b 下架后 search zzz-tail-anchor -> hits=0（不是只在串口里消失）",
              bool(se) and se[-1].get("hits") == "0",
              str(se[-1]) if se else "（没有这条 search）")

        dbp = db_to_file(img, os.path.join(work, "vpm.db"))
        if not check("P3-2a 夹具盘里能读出 vpm.db", dbp is not None):
            return
        try:
            h = IDX.read_header(dbp)
        except IDX.IdbError as e:
            check("P3-2b 头部合法", False, str(e))
            return
        check("P3-2b rec_count=4999（真少一条，不是截断/损坏）", h.rec_count == BIG_TOTAL - 1,
              "rec_count=%d" % h.rec_count)
        check("P3-2c verify 全绿（少一条 ≠ 文件坏了）", IDX.verify(dbp)[0],
              "; ".join(IDX.verify(dbp)[1]))
        check("P3-2d find_by_name('zzz-tail-anchor') 二分找不到", 
              IDX.find_by_name(dbp, "zzz-tail-anchor") is None)
        check("P3-2e 其它两个特殊包仍在（qq-music / 随机名）",
              IDX.find_by_name(dbp, "qq-music") is not None
              and IDX.find_by_name(dbp, man["random_name"]) is not None)
        st = IDX.scan(dbp)
        check("P3-2f 索引仍然严格升序、sha 与头一致",
              st["sorted_strict"] and st["sha_match"])
        if state.get("names_p1"):
            names3 = set(IDX.names(dbp))
            diff = state["names_p1"] - names3
            check("P3-3 与 P1 的名字集合相比**恰好**少了 zzz-tail-anchor 一条",
                  diff == {"zzz-tail-anchor"} and len(names3) == len(state["names_p1"]) - 1,
                  "少掉=%s（%d -> %d）" % (sorted(diff)[:4], len(state["names_p1"]), len(names3)))
        else:
            print("  [skip] P3-3：本阶段单独跑（没有 P1 的名字集合可比）")
    finally:
        stop_serve(srv)


# ==================== 阶段 P4：https:// -> VP_E_UNSUP ====================
def p4_sources_list(path, port):
    """P4 的 sources.list：**物理行** L1 注释 / L2 file:// / L3 https，返回 (路径, 期望行号)。

    ★ 行号口径（v0.14.0 双方取证确认）：`[VPM] sources fail line=<n>` 报的是**物理行号**
      —— 注释行与空行都计数，与编辑器行号一致。所以 https 源在**第 3 行**。
      （旧判据写 line=2 用的是"不数注释/空行"的口径，会把用户指到第 2 行的 file:// 源上，
        那是判据口径错，不是实现错；这段解析代码本轮 `git diff user/vpm/vp_src.c` 行号相关零改动。）
    行号由本函数**算出来**，夹具多一行注释也会自动跟着变，不会写了行号忘了改夹具。
    """
    lines = [
        "# P4：第 3 行是 https 源（解析期就该拒）。行号口径 = 物理行号（注释/空行都计数）",
        "type=native name=local url=file:///opt/vpm/repo enabled=1",
        "type=native name=vimtu-official url=https://packages.vimtuos.org/native enabled=1",
    ]
    want = 0
    for i, line in enumerate(lines, 1):
        if "https://" in line:
            want = i
            break
    return write_text(path, "\n".join(lines) + "\n"), want


def phase_p4(work, state):
    print("\n===== P4 反向对照：https:// 源 -> VP_E_UNSUP =====")
    repo = os.path.join(BUILD, "vpmrepo")
    img = os.path.join(work, "p4.img")
    serial = os.path.join(work, "serial.log")
    task = write_text(os.path.join(work, "task_p4.txt"), make_task_err("P4 https 源"))
    sl, https_line = p4_sources_list(os.path.join(work, "sources.list"), PORT)
    # ★ 夹具行号自检：https 源必须在物理第 3 行（= 1 注释 + 1 file:// 源之后）
    check("P4-0c 夹具 sources.list 的 https 源在物理第 3 行（注释/空行都计数）",
          https_line == 3, "https_line=%d" % https_line)
    if not build_fixture(img, VOL_LEGACY, repo, sources=sl, task=task):
        check("P4 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P4 夹具盘构建", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        # 起服务（哪怕预期一个请求都没有）：这样 P4-1d「解析期失败就压根没联网」才是真判据
        serve_root = os.path.join(work, "http")
        os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
        for fn in os.listdir(repo):
            p = os.path.join(repo, fn)
            if os.path.isfile(p):
                shutil.copy2(p, os.path.join(serve_root, "native", fn))
        log = os.path.join(work, "p4_req.jsonl")
        srv = start_serve(serve_root, log)
        if not check("P4 夹具服务起来", srv is not None):
            return
        data, ok_desk, ok_task = boot_and_run(img, serial, "P4", TIMEOUT)
        lines = data.splitlines()
        check("P4-0a 启动并进入桌面", ok_desk)
        check("P4-0b 任务跑完", ok_task, pick(lines, "task done"))
        srcfail = [l for l in lines if "[VPM] sources fail" in l]
        fail_toks = [tok(l) for l in srcfail]
        # P4-1 行号口径 = **物理行号**（注释/空行都计数，与编辑器一致），https 源在第 3 行。
        #   判据用 tok() 取数字精确比对（不用子串，避免 "line=3" 误匹配 "line=30"）。
        check("P4-1 sources fail 行精确指出物理第 %d 行是 https 不支持" % https_line,
              any(t.get("line") == str(https_line) and "https not supported" in l
                  for t, l in zip(fail_toks, srcfail)),
              srcfail[-1] if srcfail else "（没出现 sources fail）")
        #   加强①：行号不许指到 file:// 那一条（第 2 行）—— 旧口径正是这个错
        check("P4-1b 行号不是 2（第 2 行是 file:// 源，指到它就等于把用户带错）",
              not any(t.get("line") == "2" for t in fail_toks),
              "出现的 line=%s" % sorted({t.get("line") for t in fail_toks}))
        #   加强②：解析期就该停 —— 只报这一条，且一条源都没被拉过
        check("P4-1c 只报一条 sources fail（解析在第一处错误即停，不继续往下解析）",
              len(srcfail) == 1, "共 %d 条：%s" % (len(srcfail), srcfail[:3]))
        p4_idx = index_requests(req_log(log))
        check("P4-1d 解析失败时压根没发过任何 HTTP 请求（被测方请求数 = 0）",
              not p4_idx, "%d 条被测方请求：%s"
              % (len(p4_idx), [r.get("path") for r in p4_idx][:4]))
        tl = [tok(l) for l in lines if "[VPM] task line=" in l and "cmd=update" in l]
        check("P4-2 task 行 cmd=update rc=unsupported（= VP_E_UNSUP）",
              bool(tl) and tl[-1].get("rc") == "unsupported",
              str(tl[-1]) if tl else "（没有 update 的 task 行）")
        check("P4-3 没有 index commit 行（解析期就失败，压根没建索引）",
              "[VPM] index commit ok" not in data)
        check("P4-4 盘上 /var/lib/vpm/index/vpm.db 不存在",
              read_vol(img, DB_VOL) is None)
    finally:
        stop_serve(srv)


# ==================== 阶段 P5：三源全 enabled=0 -> 无启用源 ====================
def phase_p5(work, state):
    print("\n===== P5 反向对照：三源全 enabled=0 -> 明确『无启用源』=====")
    repo = os.path.join(BUILD, "vpmrepo")
    img = os.path.join(work, "p5.img")
    serial = os.path.join(work, "serial.log")
    log = os.path.join(work, "req.jsonl")
    task = write_text(os.path.join(work, "task_p5.txt"), make_task_err("P5 全禁用"))
    sl = write_text(os.path.join(work, "sources.list"),
                    "# P5：一条都不启用\n"
                    "type=native name=local url=file:///opt/vpm/repo enabled=0\n"
                    "type=native name=vimtu-dev-native url=http://10.0.2.2:%d/native enabled=0\n"
                    % PORT)
    if not build_fixture(img, VOL_LEGACY, repo, sources=sl, task=task):
        check("P5 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P5 夹具盘构建", True)
    if BUILD_ONLY:
        return
    srv = None
    try:
        # 起服务（哪怕预期没请求）：这样"一个请求都没收到"才是真判据
        serve_root = os.path.join(work, "http")
        os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
        for fn in os.listdir(repo):
            p = os.path.join(repo, fn)
            if os.path.isfile(p):
                shutil.copy2(p, os.path.join(serve_root, "native", fn))
        srv = start_serve(serve_root, log)
        if not check("P5 夹具服务起来", srv is not None):
            return
        data, ok_desk, ok_task = boot_and_run(img, serial, "P5", TIMEOUT)
        lines = data.splitlines()
        check("P5-0a 启动并进入桌面", ok_desk)
        check("P5-0b 任务跑完", ok_task, pick(lines, "task done"))
        fail_lines = [l for l in lines if "[VPM] update fail" in l]
        check("P5-1 update fail 行明确写了 enabled=0（『无启用源』）",
              any("enabled=0" in l for l in fail_lines),
              fail_lines[-1] if fail_lines else "（没出现 update fail）")
        tl = [tok(l) for l in lines if "[VPM] task line=" in l and "cmd=update" in l]
        check("P5-2 task 行 cmd=update 的 rc != ok", bool(tl) and tl[-1].get("rc") != "ok",
              str(tl[-1]) if tl else "（没有 update 的 task 行）")
        check("P5-3 没有 index commit 行（无启用源就不该建索引）",
              "[VPM] index commit ok" not in data)
        recs_http = req_log(log)
        ctl_p5 = ctl_requests(recs_http)
        idx_p5 = index_requests(recs_http)
        # ★ 口径修正：`/__ctl` 是夹具自己的探活，先剔除；剔除之后被测方必须**一条请求都没有**。
        check("P5-4 三源全禁用：排除 /__ 控制面之后，被测方请求数 = 0（不许偷偷联网）",
              not idx_p5,
              "总 %d 条（控制面 %d / 被测方 %d）；被测方：%s"
              % (len(recs_http), len(ctl_p5), len(idx_p5),
                 [r.get("path") for r in idx_p5][:4]))
    finally:
        stop_serve(srv)


# ==================== 阶段 P6：索引 v2（328 B + icon）+ v1 兼容 ====================
# 为什么单独一个阶段、且用 120 条的小夹具：
#   ① 格式升级（200 -> 328）的判据要能"一条命令单独复现"，别埋进 P1 的 5000 条里；
#   ② "偏移必须用 rec_size"这件事最有说服力的证据是**第 100 条**还读得对（64 + 99*328 已过 32 KB，
#      写死 200 偏移必然读错），120 条让第 100 条不落在首页、也不是末页边界；
#   ③ 第 100 条带 Manifest-Icon —— 只有这样才同时验到"icon 字段来自 Packages 的 Manifest-Icon"。
P6_TOTAL = 120
P6_ICON_IDX = 99                              # 0 基：第 100 条
P6_ICON_PKG = "ic-%03d" % P6_ICON_IDX
P6_ICON_PATH = "/usr/share/%s/icon.png" % P6_ICON_PKG
V1_RECS = 3                                   # v1 兼容那一半的库条数


def p6_packages_text():
    """120 条 stanza（`ic-000..ic-119`），**只有第 100 条**带 Manifest-Icon。

    只有一条带 icon 是有意的：这样"每条记录的 icon 各自落位"会被
    "第 100 条有、其余为空"这一对正反断言同时钉住（偏移错一位就会串到别人身上）。
    """
    out = []
    for i in range(P6_TOTAL):
        name = "ic-%03d" % i
        lines = ["Package: %s" % name,
                 "Version: 1.0.%d" % (i % 10),
                 "Architecture: vimtu64",
                 "Type: native",
                 "Section: graphics",
                 "Summary: 图标索引夹具 %03d" % i,
                 "Description: P6 夹具：验 328 B 记录的 icon 字段（第 100 条带 icon）。",
                 "Filename: %s_1.0.0_vimtu64.vpm" % name,
                 "Size: 1",
                 "SHA256: " + "0" * 64]
        if i == P6_ICON_IDX:
            lines.append("Manifest-Icon: %s" % P6_ICON_PATH)
        out.append("\n".join(lines))
    return "\n\n".join(out) + "\n\n"


def make_task_p6():
    """P6-A：update 建 v2 索引 -> 首页（验 bytes=24*328）-> 单条页（验 icon 字段）。

    ★ 为什么 icon 用 `--page-size 1` 取单条：`vpm page --json` 的 24 条 JSON 是一整段
      3.6 KB 的连续输出，在串口上会被别的打点行插进来，宿主侧拼不回去（实测 `[None, None]`）。
      取 1 条 = 一百多字节，串口上是完整一行，解析稳。
    """
    return "\n".join([
        "# P6（tests/vpm64_test.py 生成）：索引 v2（328 B + icon[128]）",
        CMD_UPDATE,
        CMD_PAGE % (1, PAGE_DEF),               # 第 1 页 24 条：bytes 应为 24*328（串口单行打点）
        CMD_PAGE_JSON % (1, 1),                 # 单条：icon 应为空
        CMD_PAGE_JSON % (P6_ICON_IDX + 1, 1),   # 单条：第 100 条，icon 应为 Manifest-Icon
    ]) + "\n"


def p6_json_pages(data):
    """从串口里把 `vpm page --json` 的输出还原成每页一个 list。

    vpm.c 的输出是 `{"packages":[` + 逗号分隔的对象 + `]}`（out_line/out_raw 混用），
    串口会把它拆成多行，所以这里按标记拼回去再 json.loads；解析不了就给 None（判据会红）。
    """
    pages = []
    pos = 0
    while True:
        i = data.find("{\"packages\":[", pos)
        if i < 0:
            break
        j = data.find("]}", i)
        if j < 0:
            break
        blob = data[i:j + 2]
        try:
            pages.append(json.loads(blob)["packages"])
        except ValueError:
            pages.append(None)
        pos = j + 2
    return pages


def load_bin(path):
    """宿主侧独立解析：返回 {"h": Header, "recs": [Rec]}（走 tests/idxdb_parse.py 的读路径）。"""
    h = IDX.read_header(path)
    blob = open(path, "rb").read()
    return {"h": h, "blob": blob,
            "recs": [IDX._rec_at(blob, i, h.rec_size, h.ver) for i in range(h.rec_count)]}


def phase_p6(work, state):
    print("\n===== P6 索引 v2（328 B + icon[128]）与 v1 兼容 =====")
    repo = os.path.join(BUILD, "vpmrepo")
    # ---------------- P6-A：v2 ----------------
    img = os.path.join(work, "p6a.img")
    serial = os.path.join(work, "serial_p6a.log")
    log = os.path.join(work, "p6a_req.jsonl")
    serve_root = os.path.join(work, "p6http")
    os.makedirs(os.path.join(serve_root, "native"), exist_ok=True)
    write_text(os.path.join(serve_root, "native", "Packages"), p6_packages_text())
    sl = write_text(os.path.join(work, "sources_p6a.list"),
                    "# P6-A：一条 HTTP 源（120 条 ic-*），只为验 328 B 记录 + icon 字段\n"
                    "type=native name=p6icon url=http://10.0.2.2:%d/native enabled=1\n" % PORT)
    task = write_text(os.path.join(work, "task_p6a.txt"), make_task_p6())
    if not build_fixture(img, VOL_LEGACY, repo, sources=sl, task=task, no_compact=True):
        check("P6-1 夹具盘构建", False, "vpm_pack_win 失败")
        return
    check("P6-1 夹具盘构建（%d 条 ic-*，第 %d 条带 Manifest-Icon）" % (P6_TOTAL, P6_ICON_IDX + 1),
          os.path.isfile(img), "%d B" % (os.path.getsize(img) if os.path.isfile(img) else -1))
    if BUILD_ONLY:
        p6_v1_fixture(work, repo)                   # --build-only 也验"v1 库能预置进卷"
        return
    srv = None
    try:
        srv = start_serve(serve_root, log)
        if not check("P6-1s 夹具服务起来", srv is not None):
            return
        data, ok_desk, ok_task = boot_and_run(img, serial, "P6A", TIMEOUT)
        lines = data.splitlines()
        check("P6-1 启动并进入桌面", ok_desk)
        check("P6-1t 任务跑完（task done）", ok_task, pick(lines, "task done"))
        check("P6-1a update 成功（[VPM] index commit ok）",
              "[VPM] index commit ok" in data, pick(lines, "[VPM] index commit"))

        # ---- 宿主侧：按字节布局独立读（不 import 任何 C 代码）----
        dbp = db_to_file(img, os.path.join(work, "p6a.db"))
        if check("P6-1b0 卷里读得出 /var/lib/vpm/index/vpm.db", dbp is not None):
            mod = load_bin(dbp)
            h = mod["h"]
            check("P6-1b v2 头：ver=2 rec_size=328 rec_count=%d" % P6_TOTAL,
                  h.ver == 2 and h.rec_size == 328 and h.rec_count == P6_TOTAL,
                  "ver=%d rec_size=%d rec_count=%d" % (h.ver, h.rec_size, h.rec_count))
            want_bytes = IDX.VPIDX_HDR + P6_TOTAL * 328
            check("P6-1b2 文件长度 = 64 + %d*328 = %d B" % (P6_TOTAL, want_bytes),
                  h.file_bytes == want_bytes, "%d B" % h.file_bytes)
            # ★ 手工按 `64 + i*rec_size` 取第 99/100/101 条（不经 idxdb_parse 的记录迭代器）
            blob = mod["blob"]
            for idx in (P6_ICON_IDX - 1, P6_ICON_IDX, P6_ICON_IDX + 1):
                want = "ic-%03d" % idx
                off = IDX.VPIDX_HDR + idx * 328
                name = blob[off:off + 64].split(b"\x00")[0].decode("utf-8", "replace")
                check("P6-1c 手工读 64+%d*328=%d 处名字 == %s（第 %d 条）"
                      % (idx, off, want, idx + 1), name == want, "读到 %r" % name)
            # 反证：同一份文件按固定 200 B 偏移取第 100 条，名字必然错
            off200 = IDX.VPIDX_HDR + P6_ICON_IDX * 200
            bad200 = blob[off200:off200 + 64].split(b"\x00")[0].decode("utf-8", "replace")
            check("P6-1c2 反证：按固定 200 B 偏移读第 %d 条会读错（偏移必须随 rec_size）"
                  % (P6_ICON_IDX + 1), bad200 != P6_ICON_PATH, "按 200 读成 %r" % bad200)
            recs = mod["recs"]
            r100 = [r for r in recs if r.name == P6_ICON_PKG]
            check("P6-1d 第 %d 条（%s）的 icon == Packages 的 Manifest-Icon"
                  % (P6_ICON_IDX + 1, P6_ICON_PKG),
                  bool(r100) and r100[0].icon == P6_ICON_PATH,
                  "icon=%r" % (r100[0].icon if r100 else None))
            others = [r.name for r in recs if r.name != P6_ICON_PKG and r.icon]
            check("P6-1d2 其余 %d 条记录的 icon 都是空串" % (P6_TOTAL - 1), not others,
                  "非空：%s" % others[:3])
            ok, probs = IDX.verify(dbp)
            check("P6-1e 宿主侧 verify() 全绿（含头 sha256 == 记录区 sha256）", ok,
                  "; ".join(probs))

        # ---- 串口侧：bytes=24*328 ----
        pages = [tok(l) for l in lines if "[VPM] page n=" in l]
        p1 = [p for p in pages if p.get("n") == "1"]
        check("P6-1f [VPM] page n=1 size=24 got=24 total=%d bytes=%d（24*328，不是 4800）"
              % (P6_TOTAL, PAGE_DEF * 328),
              bool(p1) and p1[0].get("got") == "24" and p1[0].get("total") == str(P6_TOTAL)
              and p1[0].get("bytes") == str(PAGE_DEF * 328),
              str(p1[-1]) if p1 else "（没出现 page n=1）")
        # ---- 串口侧：page --json 里的 icon 字段 ----
        jp = p6_json_pages(data)
        check("P6-1g 解析到 2 个 page --json 页（任务文件里有 2 条，各 1 条记录）",
              len([p for p in jp if p]) == 2
              and all(len(p) == 1 for p in jp if p),
              str([[(r.get("name"), r.get("icon")) for r in (p or [])] for p in jp]))
        hit = None
        for p in jp:
            for r in (p or []):
                if r.get("name") == P6_ICON_PKG:
                    hit = r
        check("P6-1h page --json 里 %s 带 \"icon\":\"%s\"" % (P6_ICON_PKG, P6_ICON_PATH),
              bool(hit) and hit.get("icon") == P6_ICON_PATH,
              str(hit) if hit else "（JSON 里没找到 %s）" % P6_ICON_PKG)
        if jp and jp[0]:
            check("P6-1h2 单条页（第 1 条）的 icon 是空串（没串位、没重复落位）",
                  all(r.get("icon") == "" for r in jp[0]),
                  str([(r.get("name"), r.get("icon")) for r in jp[0] if r.get("icon")][:3]))
    finally:
        stop_serve(srv)

    # ---------------- P6-B：v1 兼容 ----------------
    print("\n----- P6-2：手造 v1 库（200 B 记录 / ver=1）-> vpm page 能读 -----")
    v1 = p6_v1_fixture(work, repo)
    if BUILD_ONLY or not v1["ok"]:
        return
    img2, serial2 = v1["img"], v1["serial"]
    data2, ok_desk2, ok_task2 = boot_and_run(img2, serial2, "P6B", TIMEOUT)
    lines2 = data2.splitlines()
    check("P6-2c 启动并进入桌面", ok_desk2)
    check("P6-2d 任务跑完（task done）", ok_task2, pick(lines2, "task done"))
    tl = [tok(l) for l in lines2 if "[VPM] task line=" in l and "cmd=page" in l]
    check("P6-2e task 行 cmd=page rc=ok（v1 库不报错）",
          bool(tl) and tl[-1].get("rc") == "ok", str(tl[-1]) if tl else "（没有 page 的 task 行）")
    pages2 = [tok(l) for l in lines2 if "[VPM] page n=" in l]
    check("P6-2f [VPM] page n=1 size=24 got=%d total=%d bytes=%d（%d*200）"
          % (V1_RECS, V1_RECS, V1_RECS * 200, V1_RECS),
          bool(pages2) and pages2[0].get("got") == str(V1_RECS)
          and pages2[0].get("total") == str(V1_RECS)
          and pages2[0].get("bytes") == str(V1_RECS * 200),
          str(pages2[-1]) if pages2 else "（没出现 page 行）")
    jp2 = p6_json_pages(data2)
    flat = [r for p in jp2 if p for r in p]
    check("P6-2g page --json（--page-size 1）出了 1 条记录（v1 能出数据）",
          len(flat) == 1, str([r.get("name") for r in flat]))
    check("P6-2h 那条记录的 \"icon\" 是空串（v1 没有 icon 字段，不许编）",
          bool(flat) and all("icon" in r and r.get("icon") == "" for r in flat),
          str([(r.get("name"), r.get("icon")) for r in flat]))
    check("P6-2i 没有 [VPM] page FAILED（v1 不被当坏库拒掉）",
          not [l for l in lines2 if "[VPM] page FAILED" in l],
          str([l for l in lines2 if "[VPM] page FAILED" in l][:2]))
    check("P6-2j 没有 bad-rec-size / bad-ver",
          not [l for l in lines2 if "bad-rec-size" in l or "bad-ver" in l])


def p6_v1_fixture(work, repo):
    """P6-B 的夹具：手造一份 **v1 库**（200 B 记录 / ver=1）并预置进卷。

    为什么必须手造：v1 是**旧格式**，本轮写侧已经只写 v2 —— 想验"读侧兼容 v1"，
    只能由宿主按 `user/vpm/vp_idx.h` 的旧布局写一份（tests/idxdb_parse.py 的 build_db(ver=1)）。
    这同时把老公式 `64 + i*200` 在本文件里也验了一遍。
    """
    recs = [{"name": n, "ver": "1.0.0", "type": "native", "summary": "v1 库夹具 %s" % n,
             "size": 2048, "state": 0, "src": 0, "flags": 1}
            for n in ("v1-a", "v1-b", "v1-c")][:V1_RECS]
    recs.sort(key=lambda r: r["name"].encode("utf-8"))
    v1db = IDX.build_db(recs, ver=IDX.VPIDX_VER_1)
    v1path = os.path.join(work, "p6_v1.db")
    with open(v1path, "wb") as f:
        f.write(v1db)
    h1 = IDX.read_header(v1path)
    check("P6-2 手造的确实是 v1 库（ver=1 rec_size=200 rec_count=%d，无 icon）" % V1_RECS,
          h1.ver == 1 and h1.rec_size == 200 and h1.rec_count == V1_RECS
          and IDX.scan(v1path)["with_icon"] == [], "bytes=%d" % len(v1db))
    img2 = os.path.join(work, "p6b.img")
    task2 = write_text(os.path.join(work, "task_p6b.txt"),
                       "# P6-2（tests/vpm64_test.py 生成）：读一份手造的 v1 库\n"
                       + (CMD_PAGE % (1, PAGE_DEF)) + "\n"      # 串口单行打点：got/total/bytes
                       + (CMD_PAGE_JSON % (1, 1)) + "\n")       # 单条 JSON：icon 必须是空串
    sl2 = write_text(os.path.join(work, "sources_p6b.list"),
                     "# P6-2：只留本地 file://（page 本身不联网，这里只是让 sources 合法）\n"
                     "type=native name=local url=file:///opt/vpm/repo enabled=1\n")
    ok = build_fixture(img2, VOL_LEGACY, repo, sources=sl2, task=task2,
                       srcs=("%s:%s:0644" % (v1path, DB_VOL),), no_compact=True)
    check("P6-2b 夹具盘构建（把 v1 库预置到 %s）" % DB_VOL,
          bool(ok) and os.path.isfile(img2),
          "%d B" % (os.path.getsize(img2) if os.path.isfile(img2) else -1))
    return {"img": img2, "serial": os.path.join(work, "serial_p6b.log"),
            "v1path": v1path, "recs": recs, "ok": bool(ok)}


PHASE_FUNCS = {"P0": phase_p0, "P1": phase_p1, "P2": phase_p2,
               "P3": phase_p3, "P4": phase_p4, "P5": phase_p5, "P6": phase_p6}


def main():
    print("vpm64_test: 实机验收（QEMU + 本地 HTTP 夹具 + 零键盘任务文件）")
    print("阶段：%s%s" % (",".join(WANT), "（--build-only：只造夹具）" if BUILD_ONLY else ""))
    for need in ("system.img", os.path.join("vpm", "vpm.elf")):
        if not os.path.isfile(os.path.join(BUILD, need)):
            sys.stderr.write("缺 build64/%s —— 先跑 bash build64.sh\n" % need)
            return 2
    if not BUILD_ONLY and not find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="vpm64_")
    state = {}
    try:
        for name in WANT:
            fn = PHASE_FUNCS.get(name)
            if fn is None:
                sys.stderr.write("未知阶段 %r（认 %s）\n" % (name, ",".join(PHASE_FUNCS)))
                return 2
            work = os.path.join(tmp, name)
            os.makedirs(work, exist_ok=True)
            fn(work, state)
    finally:
        if KEEP or BUILD_ONLY:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    total = PASS + FAIL
    print("\nvpm64_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
