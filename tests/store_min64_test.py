#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/store_min64_test.py - **任务 4：应用商店缩到 wm 允许的最小尺寸后的像素级验收**

任务书：《docs/方案_v0141_icon_resize_browser.md》§B6/§B7（窗口尺寸运行时可变）+
本轮的"下限尺寸"验收：把商店拖到 `user/wm/wm.c:88-89` 的 `WM_MIN_W 320 / WM_MIN_H 240`
（**窗口外框**，含装饰），然后在那个尺寸下取证 6 件事：
  ① 不越界：商店画布没有画到窗口外（截图里窗口矩形之外不该出现商店的卡片/文字颜色）；
  ② 不重叠：界面控件矩形两两不重叠（顶栏/搜索框/两个按钮/列表区/详情面板/状态栏/日志面板）；
  ③ 文字不溢出：状态栏/卡片标题/按钮文字的绘制矩形不超出各自控件的右边界；
  ④ 卡片仍可点：点一次卡片 -> `[STORE] click … hit=list-row idx=` 且 idx 合理；
  ⑤ 搜索框可输入：`kwfocus` + `type <word>` 之后出现 `[STORE] search … kw=`；
  ⑥ 反向对照：再把窗口往小拉（wm 会拒绝 -> `[WM] resize reject`），且没有越界绘制 / 没有 PANIC。

★ 判据编号与本文件的关系（任务书的 ①..⑥ -> 这里的 R 编号）：
    ①=R3  ②=R4  ③=R5  ④=R6  ⑤=R7  ⑥=R8
  R1/R2 是"能开始判"的前置（桌面+零键盘打开商店、真的缩到了 wm 下限且三方尺寸一致），
  R9 是运行时常量同步（st.h 的网格常量在下限尺寸下仍然自洽），R10 是**附加观察**（不在任务书的
  7 个控件清单里，但同一条"不越界"判据的自然延伸：侧栏分类条目 / 详情面板正文）。

---------------- 复用（本文件不另造一套驱动）----------------
整套骨架**直接 import** `tests/store_resize64_test.py`（同一目录的既有验收脚本），复用它已经
解决的全链路（起桌面 -> 开始菜单 tile 打开商店（零键盘）-> QEMU monitor 拖右下角 -> screendump
-> 串口断言）。复用的具体条目（来源 file:line）：
  * `store_resize64_test.py:129-197`  check/unverified/q/tok/num_field/field/pick/load_mod（工具）
  * `store_resize64_test.py:204-217`  probe()（= tests/screen64_probe.py 的 PPM 解析）
                                     sm()（= tests/startmenu64_test.py 的 Monitor/Cursor/goto_exact）
  * `store_resize64_test.py:226-263`  store_geometry()/st_cols()/rows_vis()（st.h 的公式）
  * `store_resize64_test.py:267-405`  夹具：write_repo_dir / fake_packages_text / write_sources_list /
        write_store_lnk / font_host / build_fixture（`vpm_pack_win.py --store-task` 装 /etc/store/task）
  * `store_resize64_test.py:409-508`  串口解析：resize_lines / task_lines / resize_rejects /
        damage_lines / wl64_resize_lines / wm_lines / focus_lines / damage_after
  * `store_resize64_test.py:512-569`  像素：CO_BG / CARD_COLORS / _is_card / card_runs /
        expected_card_x / judge_card_runs
  * `store_resize64_test.py:573-629`  start_vm / print_procs / stop_vm / screendump
  * `store_resize64_test.py:633-756`  log_lines / move_to / open_store_by_startmenu /
        open_store_by_terminal（兜底，会打 [warn]）
  * `store_resize64_test.py:846-864`  window_rect（x,y 用它）、`:246-252` current_size（当前 w,h）
  * `store_resize64_test.py:769-843`  **drag_corner —— 宽度拖拽直接调用它**（原样复用，不复制）
**本文件自己写的只有**：最小尺寸这一套判据（几何表 / 重叠 / 文字矩形 / 像素环带）、
`drag_to_min()`（宽度=调 R.drag_corner；高度=R 里没有纵向版本，改用 R 自己已跑通的
"按下 -> Cursor.goto -> 松开"范式并故意过冲，见 :493-579）、`overlay_shown()`（按打点判
详情/日志哪个覆盖面板真的显示过，见 :488-513）、以及任务文件内容（`write_task_file`，
与它那份不同：本用例把"输入搜索词"排在**缩到下限之后**，见 R7d）。

--------------- 目标尺寸的推导（320x240 外框 -> 客户区）---------------
  user/wm/wm.c:88-89   WM_MIN_W 320 / WM_MIN_H 240  —— 缩放**下限**（外框，含装饰）
  user/wm/wm.c:562-568 wm_resize_step 把 nw/nh 夹到 WM_MIN_W/H 之后才调 35 号
                       wl_surface_resize(nw, nh) -> 内核 [WL64] surface resize to=WxH 与
                       商店收到的 V64_WL_EV_RESIZE（ev.x/ev.y）**都是外框尺寸**。
  user/wm/wm.c:754-755（与 kernel/wl64.cpp:555-556 逐式相同）客户区 = 外框 - 装饰：
      cw = fw - 2                （左右各 1px 玻璃边框）           -> 320 - 2      = 318
      ch = fh - WM_DECO_HDR - 1  （标题带 24 + 上边框 1 + 下边框 1）-> 240 - 26     = 214
  ★ 任务书与 `user/store/st.h:358` 的注释都写"客户区约 318×213"；按上面两条实现里的式子逐值算
    是 **318×214**（差的 1 px 出在"下边框那 1 行算不算客户区"）。判据落在外框 320×240 上
    （那是 wm / 内核 / 商店三方**都能打点**的量），客户区只作常量登记，不拿它当判据锚点。
  ★ 还有一条必须写清的事实：商店自己的画布尺寸 a->cv.w/h = 内核对 surface 设的 w/h
    （store_main.c:230-234 把 V64_WL_EV_RESIZE 的 x/y 原样交给 st_action_resize），也就是
    **外框尺寸 320×240**，而合成器只把 canvas 的第 25 行起、第 1..w-2 列贴到屏上
    （user/wm/wm.c:805-817：screen = (fx + canvas_x, fy + canvas_y)，第 0..24 行被标题带盖住）。
    所以"画布坐标 -> 屏幕坐标"是**平移 (fx, fy)**，可见行从 25 开始 —— 像素判据的扫描线
    全部按这个映射算，并在每处注明。

用法（Windows 原生 Python；不要用 MSYS2 的 python）：
    py -3 tests\\\\store_min64_test.py               # 真跑（一次 QEMU，约 3~5 分钟）
    py -3 tests\\\\store_min64_test.py --build-only  # 只造夹具 + 自检判据代码（不启动 QEMU）
    py -3 tests\\\\store_min64_test.py --keep        # 保留夹具盘 / 串口日志 / 三张截图
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（缺构建产物 / 缺 QEMU / 夹具盘构建失败）。
"""
import importlib.util
import os
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
PY = sys.executable
sys.path.insert(0, HERE)
import qemuhelp as qh                                    # noqa: E402  free_port/Monitor/wait_desktop/read_log/wait_mark


# ★ 控制台编码硬化（chcp 936 / gbk）：范式同 tests/store_resize64_test.py:85-90（只改输出编码）。
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:                                        # noqa: BLE001
    pass


def _load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# ★ 复用既有验收脚本（见文件头"复用"清单）。import 它只定义函数/常量，不启动任何东西。
R = _load("store_min64_ref", os.path.join(HERE, "store_resize64_test.py"))

BUILD = R.BUILD
TOOLS = R.TOOLS
KEEP = R.KEEP                       # --keep 由两个脚本共用同一份 argv 解析
TIMEOUT = R.TIMEOUT                 # --timeout 同上
BUILD_ONLY = "--build-only" in sys.argv

# 搜索词：夹具的包名是 grid-demo-01..24（tests/store_resize64_test.py:285-306），所以它对每条都命中。
KEYWORD = "grid"

PASS = 0
FAIL = 0
UNVERIFIED_N = 0
FAILED = []
UNVERIFIED = []


def check(name, cond, detail=""):
    """与既有测试同一个输出风格（tests/store_resize64_test.py:129-138）。

    ★ 为什么计数器是本文件自己的、不复用 R.check：R 的那份把 PASS/FAIL 记在它自己的模块全局里，
      两个脚本的收尾统计会串在一起（我要的是"本用例 N/N PASS"这行只算本用例的判据）。
    """
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-64s %s" % (name, detail))
    else:
        FAIL += 1
        FAILED.append(name)
        print("  FAIL %-64s %s" % (name, detail))
    return bool(cond)


def unverified(name, detail=""):
    """如实登记"这一条本轮拿不到证据"（既不算 PASS 也不算 FAIL），结尾单独列出来。"""
    global UNVERIFIED_N
    UNVERIFIED_N += 1
    UNVERIFIED.append("%s（%s）" % (name, detail))
    print("  UNVERIFIED %-60s %s" % (name, detail))
    return False


pick = R.pick
num_field = R.num_field


# ================================================================ 常量：st.h + wm.c（只读）
CONST_KEYS = ["ST_W", "ST_H", "ST_TOP_H", "ST_SIDE_W", "ST_STATUS_H", "ST_CARD_W", "ST_CARD_H",
              "ST_GAP", "ST_PAD", "ST_COLS_MAX", "ST_CAP_PX", "ST_CARD_ICON",
              "ST_DET_INSET", "ST_DET_H_MAX", "ST_LOGP_H_MAX",
              "ST_SEARCH_X", "ST_SEARCH_Y", "ST_SEARCH_W_MAX", "ST_SEARCH_H",
              "ST_BTN_LOG_W", "ST_BTN_REF_W", "ST_BTN_Y", "ST_BTN_H",
              "ST_NAV_X", "ST_NAV_H", "ST_NAV_STEP"]

# 商店调色板：**st.h 里定义的全部 15 个 CO_* 色都要读进来**（st.h:199-214）。
#   ★ 上一版只读了 13 个（把 CO_WHITE/CO_BLACK 漏掉当成"故意排除"），结果 R5 用
#     c["CO_WHITE"] 时抛 KeyError —— "把色读全" 与 "环带判定用哪几个色" 是两件事，不许混。
CO_KEYS_ALL = ["CO_BG", "CO_PANEL", "CO_PANEL2", "CO_CARD", "CO_CARD_HOT", "CO_LINE",
               "CO_TEXT", "CO_MUTED", "CO_ACCENT", "CO_ACCENT_D", "CO_OK", "CO_WARN",
               "CO_SEL", "CO_WHITE", "CO_BLACK"]
# 环带判定（"窗口矩形之外有没有商店色"）只用**非黑非白**的那 13 个：
#   合成器自己画的鼠标指针就是 0x000000 / 0xFFFFFF（user/wm/wm.c:691-707），16 行高；
#   拖角收尾时光标正压在窗口右下角、会伸到窗口**外** —— 把白/黑算进来就是把光标当溢出（假红）。
RING_CO_KEYS = [k for k in CO_KEYS_ALL if k not in ("CO_WHITE", "CO_BLACK")]


def consts():
    """从 user/store/st.h 与 user/wm/wm.c 现读常量（**只读**；读法同 store_resize64_test.py:226-246）。

    为什么不写死：控件矩形/调色板/缩放下限必须跟实现走；写死一份就是把"改了常量忘了改测试"
    埋回脚本里。读不到就报出来（返回 None），不猜。
    """
    c = {}
    st_path = os.path.join(REPO, "user", "store", "st.h")
    try:
        with open(st_path, "r", encoding="utf-8", errors="replace") as f:
            text = f.read()
    except OSError:
        print("[const] 读不到 %s" % st_path)
        return None
    miss_int = [k for k in CONST_KEYS
                if not re.search(r"^#define\s+%s\s+(\d+)" % k, text, re.M)]
    miss_col = [k for k in CO_KEYS_ALL
                if not re.search(r"^#define\s+%s\s+0x([0-9A-Fa-f]{8})" % k, text, re.M)]
    if miss_int or miss_col:
        print("[const] %s 里缺：整数常量 %s ｜ 调色板 %s（键名或写法对不上，先修读法，别让它到后面 KeyError）"
              % (st_path, miss_int or "无", miss_col or "无"))
        return None
    for k in CONST_KEYS:
        c[k] = int(re.search(r"^#define\s+%s\s+(\d+)" % k, text, re.M).group(1))
    for k in CO_KEYS_ALL:
        v = int(re.search(r"^#define\s+%s\s+0x([0-9A-Fa-f]{8})" % k, text, re.M).group(1), 16)
        c[k] = ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)
    # 派生量：照抄 st.h 的定义式（:72-73 / :182-186 / :192-193），不另造口径
    c["ST_LIST_X"] = c["ST_SIDE_W"]                       # st.h:72
    c["ST_LIST_Y"] = c["ST_TOP_H"]                        # st.h:73
    c["ST_NAV_Y"] = c["ST_TOP_H"] + 26                     # st.h:182
    c["ST_NAV_W"] = c["ST_SIDE_W"] - 16                    # st.h:186
    c["ST_DET_Y"] = c["ST_LIST_Y"] + 22                    # st.h:192
    c["ST_CATS"] = 6                                       # st.h:236 ST_CATS

    wm_path = os.path.join(REPO, "user", "wm", "wm.c")
    try:
        with open(wm_path, "r", encoding="utf-8", errors="replace") as f:
            wmtext = f.read()
    except OSError:
        print("[const] 读不到 %s" % wm_path)
        return None
    for k in ("WM_MIN_W", "WM_MIN_H", "WM_DECO_HDR", "WM_RESIZE_GRIP"):
        m = re.search(r"^#define\s+%s\s+(\d+)" % k, wmtext, re.M)
        if not m:
            print("[const] wm.c 里没有 `#define %s <整数>`" % k)
            return None
        c[k] = int(m.group(1))
    # 客户区（user/wm/wm.c:754-755 的式子，逐字照抄）
    c["CLIENT_W"] = c["WM_MIN_W"] - 2
    c["CLIENT_H"] = c["WM_MIN_H"] - c["WM_DECO_HDR"] - 1
    print("[const] 取自 user/store/st.h + user/wm/wm.c：最小外框 %dx%d、客户区 %dx%d、装饰高 %d、"
          "卡片 %dx%d gap=%d pad=%d 侧栏 %d 顶栏 %d 状态栏 %d cap=%d"
          % (c["WM_MIN_W"], c["WM_MIN_H"], c["CLIENT_W"], c["CLIENT_H"], c["WM_DECO_HDR"],
             c["ST_CARD_W"], c["ST_CARD_H"], c["ST_GAP"], c["ST_PAD"], c["ST_SIDE_W"],
             c["ST_TOP_H"], c["ST_STATUS_H"], c["ST_CAP_PX"]))
    return c


# ================================================================ 几何（纯函数；照抄 st.h 的公式）
def st_search_w(win_w, c):
    """st.h:378-382 的 st_search_w（唯一真源）：上限 496，下限 120。"""
    w = win_w - (16 + 88 + 8 + 72) - 16 - 8
    if w > c["ST_SEARCH_W_MAX"]:
        w = c["ST_SEARCH_W_MAX"]
    return 120 if w < 120 else w


def panel_h(cap_h, list_h):
    """st.h:128-131 的 st_panel_h：min(设计高度, 列表区高)，夹 >= 40。"""
    h = list_h if list_h < cap_h else cap_h
    return 40 if h < 40 else h


# ★ v0.14.2 项2：小窗口下的**运行时夹取**，与 user/store/st.h 的 st_card_w / st_nav_step /
#   st_nav_h / st_det_h / st_det_btn_x **逐式对应**（产品侧改一次，这里必须同改 —— 判据自己算
#   期望值、不读日志）。900×560 下这些式子逐值等于原常量，所以既有像素判据零差。
def card_w(w, c):
    v = w - c["ST_SIDE_W"] - 2 * c["ST_PAD"]
    return max(min(v, c["ST_CARD_W"]), c.get("ST_CARD_W_MIN", 96))


def nav_step(h, c):
    avail = (h - c["ST_TOP_H"] - c["ST_STATUS_H"]) - (c["ST_NAV_Y"] - c["ST_LIST_Y"])
    return max(min(avail // c["ST_CATS"], c["ST_NAV_STEP"]), 8)


def nav_h(h, c):
    return max(min(nav_step(h, c) - 4, c["ST_NAV_H"]), 6)


def det_h_of(c, lh, h):
    v = panel_h(c["ST_DET_H_MAX"], lh)
    maxh = h - c["ST_STATUS_H"] - c["ST_DET_Y"]
    if maxh >= 40 and v > maxh:
        v = maxh
    return max(v, 40)


def det_btn_x(w, detx):
    return min(detx + 166, w - 4 - 104)

def det_act_w(dw):
    """st.h 的 st_det_act_w(a)：面板可用宽 = dw - 44，夹 [26, 132]。900×560 下 dw=652 -> 132。"""
    return max(min(dw - 44, 132), 26)

def layout(w, h, c):
    """按 st.h 的**运行时几何**段（:356-382）算出画布 w×h 里的全部控件矩形。

    返回 {名字: (x, y, w, h)}（画布坐标，y 向下）。全部是 st.h 的式子，不掺假设：
      top / side / list / status     -> st.h:69-73 + ST_LIST_W/H(a)
      search / btn_log / btn_ref     -> st.h:172-179 + ST_BTN_LOG_X(a)/ST_BTN_REF_X(a)/ST_SEARCH_W(a)
      detail / logp                  -> st.h:191-196 + ST_DET_X/W/H(a) / ST_LOGP_Y/H(a)
      card0                          -> st.h:93-95 的第 0 张卡片（vis=0，scroll=0）
      progress                       -> st_ui.c:416（状态栏进度槽 x = w-236, y+11, 220x8）
    """
    lw = w - c["ST_SIDE_W"]
    lh = h - c["ST_TOP_H"] - c["ST_STATUS_H"]
    dh = det_h_of(c, lh, h)
    ph = panel_h(c["ST_LOGP_H_MAX"], lh)
    out = {
        "top":      (0, 0, w, c["ST_TOP_H"]),
        "search":   (c["ST_SEARCH_X"], c["ST_SEARCH_Y"], st_search_w(w, c), c["ST_SEARCH_H"]),
        "btn_log":  (w - 16 - 88 - 8 - 72, c["ST_BTN_Y"], c["ST_BTN_LOG_W"], c["ST_BTN_H"]),
        "btn_ref":  (w - 16 - 88, c["ST_BTN_Y"], c["ST_BTN_REF_W"], c["ST_BTN_H"]),
        "side":     (0, c["ST_TOP_H"], c["ST_SIDE_W"], lh),
        "list":     (c["ST_LIST_X"], c["ST_LIST_Y"], lw, lh),
        "status":   (0, h - c["ST_STATUS_H"], w, c["ST_STATUS_H"]),
        "detail":   (c["ST_LIST_X"] + c["ST_DET_INSET"], c["ST_DET_Y"], lw - 2 * c["ST_DET_INSET"], dh),
        "logp":     (c["ST_LIST_X"], c["ST_LIST_Y"] + lh - ph, lw, ph),
        # ★ v0.14.2：卡片宽按列表区夹取（318×214 下 120，900×560 下仍是 200）
        "card0":    (c["ST_LIST_X"] + c["ST_PAD"], c["ST_LIST_Y"] + c["ST_PAD"],
                     card_w(w, c), c["ST_CARD_H"]),
        "progress": (w - 236, h - c["ST_STATUS_H"] + 11, 220, 8),
    }
    return out


def ov(a, b):
    """两块矩形是否**正面积**重叠（边贴边不算 —— 最小宽度下搜索框右缘 136 与日志按钮左缘 136
    是"刚好贴住"，那是允许的，不是重叠）。"""
    ax, ay, aw, ah = a
    bx, by, bw, bh = b
    ix = min(ax + aw, bx + bw) - max(ax, bx)
    iy = min(ay + ah, by + bh) - max(ay, by)
    return ix > 0 and iy > 0


def overlap_pairs(items):
    """items = [(名字, 矩形)] -> [(a, b, 重叠宽, 重叠高)]，只报正面积重叠。"""
    out = []
    for i in range(len(items)):
        for j in range(i + 1, len(items)):
            na, ra = items[i]
            nb, rb = items[j]
            if not ov(ra, rb):
                continue
            ix = min(ra[0] + ra[2], rb[0] + rb[2]) - max(ra[0], rb[0])
            iy = min(ra[1] + ra[3], rb[1] + rb[3]) - max(ra[1], rb[1])
            out.append((na, nb, ix, iy))
    return out


def visible(r, w, h):
    """矩形裁到画布 (w,h) 之后的**可见**部分（宽/高可能是 0 = 完全在窗口外）。"""
    x0 = max(0, r[0])
    y0 = max(0, r[1])
    x1 = min(w, r[0] + r[2])
    y1 = min(h, r[1] + r[3])
    return (x0, y0, max(0, x1 - x0), max(0, y1 - y0))


def rect_str(r):
    return "%d,%d,%dx%d" % (r[0], r[1], r[2], r[3])


# ================================================================ 像素（截图）工具
def read_ppm(path):
    """PPM 解析**复用既有的 px 探针**（tests/screen64_probe.py 的 read_ppm，经 store_resize64_test.py:204-209）。"""
    return R.probe().read_ppm(path)


def mk_exact(colors):
    """精确色判定（桶式集合：**商店自己画的像素就是精确值**，填充全是 alpha=0xFF 的整色）。"""
    s = set(tuple(x) for x in colors)

    def cl(p):
        return p in s
    return cl


def mk_near(colors, tol=6):
    """容差判定（抗锯齿的字形核心仍落在 ±tol 内；不同控件之间的颜色差远大于 tol）。"""
    cols = [tuple(x) for x in colors]

    def cl(p):
        for q in cols:
            if (abs(p[0] - q[0]) <= tol and abs(p[1] - q[1]) <= tol
                    and abs(p[2] - q[2]) <= tol):
                return True
        return False
    return cl


def mk_bright(thr=0x50):
    """亮度判定：任一通道 > thr。

    用途：顶栏渐变是 0xFF232A36 -> 0xFF1A1F28（st_ui.c:195），任何通道最大 0x36；
    thr=0x50 把它全部挡在门外，而文字（CO_TEXT 0xE8ECF2 / CO_MUTED 0x8A93A5）一定过线。
    """
    def cl(p):
        return p[0] > thr or p[1] > thr or p[2] > thr
    return cl


def scan_rect(px, sw, sh, x0, y0, x1, y1, cl):
    """在**半开区间** [x0,x1) × [y0,y1) 里逐像素判 cl，返回 (命中数, 最长水平连续段, 样本坐标)。

    索引 / stride（与 tests/screen64_probe.py:73-98 的 read_ppm、:101-103 的 sample **逐字相同**）：
      · px 是 P6 PPM 的 **RGB 三元组平面**：**3 字节/像素**，**行距 = sw*3 字节**，没有 padding；
      · 像素 (x,y) 的偏移 o = (y*sw + x) * 3，颜色 = (px[o], px[o+1], px[o+2]) = (R,G,B)；
      · 一行 y 的字节范围 = [y*sw*3, (y+1)*sw*3)，恰好 sw 个像素 —— 不按 4 字节走、不按 RGBA 走。
    端点约定：**x1/y1 是开端点**（不含）。所以"8 px 宽"写 (x0, x0+8)，"从 186 起 6 px"写 (186, 192)。
    越界处理：四个端点先夹到屏幕内（x ∈ [0,sw)、y ∈ [0,sh)）；区间为空时返回 (0, 0, [])，绝不越界读。
    连续段：按**这一行**从左到右数（每行重新起算），跨行不合并 —— ring_scan 的"最长连续段"取所有行的最大值。
    """
    x0 = max(0, int(x0))
    y0 = max(0, int(y0))
    x1 = min(int(sw), int(x1))
    y1 = min(int(sh), int(y1))
    hits = 0
    best = 0
    samples = []
    for y in range(y0, y1):
        run = 0
        base = y * sw
        for x in range(x0, x1):
            o = (base + x) * 3
            if cl((px[o], px[o + 1], px[o + 2])):
                hits += 1
                run += 1
                if run > best:
                    best = run
                if len(samples) < 6:
                    samples.append((x, y))
            else:
                run = 0
    return hits, best, samples


def ring_scan(px, sw, sh, fx, fy, fw, fh, band, cl):
    """窗口矩形**之外** band 像素的环带：返回 (命中数, 最长水平连续命中, 样本)。

    几何（每个端点的含义都写死在这里，别处不再重算）：
      X0 = fx - band, Y0 = fy - band, X1 = fx + fw + band, Y1 = fy + fh + band
      窗口矩形本身 = [fx, fx+fw) × [fy, fy+fh)（**半开**，与 st.h / wm 的 rect 同口径）
    分段规则（每行 y ∈ [max(0,Y0), min(sh,Y1))）：
      · y < fy 或 y >= fy+fh（窗口**上/下**方的行）：一条整段 [X0, X1)；
      · 否则（窗口**中间**的行）：左右两条竖段 [X0, fx) 与 [fx+fw, X1)。
      每段的端点一律**半开**（右端不含），整段交给 scan_rect（它再夹到屏幕内）。
      ⇒ "落在环带里"的判据是：x ∈ [X0, fx) ∪ [fx+fw, X1)（上方/下方的行则是 x ∈ [X0, X1)），
        y ∈ [Y0, Y1)。所以涂测试像素时 x 起点必须 >= X0 = fx-band，否则**根本没进扫描区**。
    ★ 为什么既看"命中数"又看"最长连续段"：真实溢出一定是一块**连续**的填充/字形（run 会很
      长）；而壁纸是带 ±4 细颗粒的渐变（kernel/gfx64.cpp:835-838），撞色只可能是散点。
    ★ 阈值不在这里：判红/判绿一律走 ring_verdict()（R3 / R8e / 自检⑨⑩ 共用同一份 RING_* 常量）。
    """
    X0 = fx - band
    Y0 = fy - band
    X1 = fx + fw + band
    Y1 = fy + fh + band
    hits = 0
    best = 0
    samples = []
    for y in range(max(0, Y0), min(sh, Y1)):
        if y < fy or y >= fy + fh:
            segs = [(X0, X1)]
        else:
            segs = [(X0, fx), (fx + fw, X1)]
        for (sx0, sx1) in segs:
            h, run, smp = scan_rect(px, sw, sh, sx0, y, sx1, y + 1, cl)
            hits += h
            if run > best:
                best = run
            for s in smp:
                if len(samples) < 6:
                    samples.append(s)
    return hits, best, samples

# ---- 环带判据的**唯一**阈值与**唯一**判定入口（R3 / R8e / 自检⑩ 共用这一份）----
#   ★ 为什么必须只有一份：阈值写两处，就会出现"自检说 run>=3 判红、R3 却按别的数判"的分裂。
RING_BAND = 4           # 窗口矩形之外扫多少像素。取 4：紧贴窗口但不碰 1px 玻璃边框与 14px 圆角
RING_MAX_HITS = 6       # 散点容忍：壁纸是带 ±4 细颗粒的渐变（kernel/gfx64.cpp:835-838），
                        # 个别像素可能精确撞上某个调色板色 —— 那不是"画到窗口外"
RING_MAX_RUN = 2        # 最长**水平连续**命中段容忍：真实溢出必然是成块的填充/字形，
                        # 一定产生 >= 3 px 的连续段（这条是判红的硬条件）
RING_MIN_INSIDE = 2000  # 非空对照：窗口**内**同一套调色板至少要命中这么多像素


def ring_verdict(hits, run, inside=None):
    """环带判定的**唯一**入口：返回 (ok, why)。R3 / R8e / 自检⑨⑩ 都调它，不另写阈值。

    判红条件（按顺序判，先命中的那条写进 why）：
      ⓪ inside 给定时：inside <= RING_MIN_INSIDE -> 判红。**这条堵的是假绿**：
         调色板/stride 一旦取错，环带恒为 0 命中，"窗口外很干净"就会白给 ——
         所以要求同一套调色板在窗口**内**必须命中足够多像素。
      ① run  > RING_MAX_RUN  -> 出现 >= 3 px 连续商店色 = 真的画到窗口外了
      ② hits > RING_MAX_HITS -> 散点太多，"颗粒撞色"解释不了
    """
    if inside is not None and inside <= RING_MIN_INSIDE:
        return False, ("非空对照失败：窗口内只命中 %d px <= %d（调色板/stride 取错？）"
                       % (inside, RING_MIN_INSIDE))
    if run > RING_MAX_RUN:
        return False, "连续段 run=%d > %d（成块的商店色画到窗口外）" % (run, RING_MAX_RUN)
    if hits > RING_MAX_HITS:
        return False, "散点 hits=%d > %d" % (hits, RING_MAX_HITS)
    return True, "hits=%d<=%d 且 run=%d<=%d" % (hits, RING_MAX_HITS, run, RING_MAX_RUN)


# ================================================================ 窗口矩形（外框，含装饰）
def frame_rect(lines, sid):
    """商店窗口的**当前**矩形（外框）。

    x,y 取 `[WM] place id=` / `[WM] drag end id=`（本用例只缩不挪，所以位置不变）；
    w,h 取**最后一条** `[WM] resize end id=… size=WxH`，没有才退回 `[WM] surf id=… rect=`。
    ★ 为什么不直接用 tests/store_resize64_test.py:846-864 的 window_rect：那把 w/h 钉在
      `[WM] surf` 那一行，而它只在 surface 第一次映射时打一次（user/wm/wm.c:1105-1110），
      尺寸变了之后就不再更新 —— 用它做"最小尺寸下的像素定位"必然错位。
    """
    x = y = None
    for l in lines:
        m = re.search(r"\[WM\] place id=%d pos=(-?\d+),(-?\d+)" % sid, l)
        if m:
            x, y = int(m.group(1)), int(m.group(2))
    for l in lines:
        m = re.search(r"\[WM\] drag end id=%d pos=(-?\d+),(-?\d+)" % sid, l)
        if m:
            x, y = int(m.group(1)), int(m.group(2))
    w = h = None
    for l in lines:
        # ★ v0.14.2 项2：**正则必须容忍多空格**。wm.c:1337 打的是
        #   `[WM] resize end   id=1 size=320x240 steps=18`（end 与 id 之间三个空格对齐），
        #   原来写成 `end id=` 单空格 ⇒ 永远匹配不到 ⇒ frame_rect 退回 `[WM] surf` 的开机
        #   尺寸 900x560 ⇒ R2c/R2d/R3e/R5a/R5b/R6d/R8e/R9a/R10b 九条一起连坐变红。
        #   这不是放宽判据（期望值一个没动），是判据与日志事实对齐。
        m = re.search(r"\[WM\] resize end\s+id=%d size=(\d+)x(\d+)" % sid, l)
        if m:
            w, h = int(m.group(1)), int(m.group(2))
    if w is None:
        for l in lines:
            m = re.search(r"\[WM\] surf id=%d\b.*rect=(-?\d+),(-?\d+),(\d+),(\d+)" % sid, l)
            if m:
                x = int(m.group(1)) if x is None else x
                y = int(m.group(2)) if y is None else y
                w, h = int(m.group(3)), int(m.group(4))
    if None in (x, y, w, h):
        return None
    return (x, y, w, h)


def overlay_shown(lines):
    """返回 (detail_ever, log_ever)：本轮**真的显示过**的覆盖型面板（详情 / 日志）。

    为什么必须区分（实测踩到）：详情面板与日志面板是**两个互斥的覆盖层**（都盖在列表区上，
    st_ui.c:548-549 也是先 log 后 detail 逐层画），把它们当"同时可见的两个控件"去判重叠，
    在 900x560 下就误报过 `('detail','logp',652,116)` —— 那不是布局缺陷，是判据把两个
    **不同状态**的面板摆到了一起。判据只能落在"当前/曾经可见的那一个"上。
    证据全部来自既有打点：
      · 详情打开：`[STORE] open file=… mode=detail`（st_input.c:631-632 置 a->detail=1）
      · 详情关闭：`[STORE] click … hit=detail-close`（st_input.c:723-727）/ 任务命令 close
      · 日志面板：`[STORE] click … hit=btn-log`（st_input.c:740-742）或任务命令 log
        （st_task.c:173-174）—— 两者都是**翻转** a->logopen，所以按出现次数判奇偶。
    """
    detail_seen = False      # ★ **曾经**显示过（latch：一旦 True 就不再被关掉）
    detail_open = False      # 当前是否仍开着（只用于说明，不参与判定）
    log_flips = 0
    for l in lines:
        if "[STORE] open file=" in l and "mode=detail" in l:
            detail_seen = True
            detail_open = True
        elif "hit=detail-close" in l or ("[STORE] task close" in l and "detail=0" in l):
            detail_open = False
        if "hit=btn-log" in l or ("[STORE] task line=" in l and " cmd=log " in l):
            log_flips += 1
    return detail_seen, (log_flips % 2) == 1



def park_pointer(mon, cur, serial, x, y):
    """把光标挪到 (x,y) 并**确认到位**（判据 = 客户机自报的 `[UI] perf cur=X,Y`）。

    为什么要挪：合成器自己画的指针是 0x000000 / 0xFFFFFF（user/wm/wm.c:691-707），16 行高；
    拖角收尾时光标正压在窗口右下角，那 16 行会伸到窗口**外** —— 不挪开就会污染
    "窗口矩形之外没有商店色"的环带扫描（它会把白色指针当成 CO_WHITE）。
    """
    return R.move_to(mon, cur, serial, x, y, tol=3, passes=4)


# ================================================================ 拖角：缩到 wm 下限（**复用 R 已跑通的驱动**）
def drag_to_min(mon, cur, serial, sid, c, target_w, target_h, overshoot=64):
    """把窗口缩到 (target_w, target_h) = wm 的缩放下限（**外框**，user/wm/wm.c:88-89）。

    ★ 本函数**不自造拖拽闭环**。上一版自己写的那份实测**没让窗口动起来**（跑完窗口还停在
      900x560，`[WM] resize end` 一条都没有），所以这里改成复用既有驱动：
      · **宽度**：直接调 `tests/store_resize64_test.py:769-843` 的
        `drag_corner(mon, cur, serial, rect, cur_w, cur_h, target_w, geom)` —— 那个闭环在本仓库
        已实跑通过（同文件 :1137-1142 的八次拖拽全用它）。它的反馈是**内核侧**
        `[WL64] surface resize id=… to=WxH`，每步只发一个位移包并等 `[WL64]` 与 `[STORE] resize`
        两行都 +1 才走下一步；抓边点在**当前**右下角 (rect[0]+cur_w-4, rect[1]+cur_h-4)。
      · **高度**：R 里没有纵向版本（drag_corner 内部写死 `mon.move(dx, 0)`），所以这里**不另写闭环**，
        改用 R 自己已跑通的"按下 -> `cur.goto()` -> 松开"范式（同文件 :744-748 的
        drag_window_to_left 就是这么挪窗口的：`Cursor.goto` 会一小步一小步把指针搬到目标点，
        每包 <= 14 QEMU 单位），并且**故意多推 overshoot 像素**：超过下限的部分由 wm 夹住，
        同时打出 `[WM] resize reject … reason=min` —— 那正是 R8a（反向对照）要的证据。
      · rect / cur_w / cur_h 的取法与 R:1137-1141 完全一致：x,y 用 `window_rect()`，
        w,h 用 `current_size()`（**当前值**，不是 `[WM] surf` 那一行的开机值）。
    返回 dict(ok_w, ok_h, begin, w0, h0, w1, h1, why_w, why_h, why)。
    """
    q = {"ok_w": False, "ok_h": False, "begin": False, "w0": -1, "h0": -1, "w1": -1, "h1": -1,
         "why_w": "", "why_h": "", "why": ""}
    lines = qh.read_log(serial).splitlines()
    rect = R.window_rect(lines, sid)
    if rect is None:
        q["why"] = "拿不到窗口矩形（[WM] place / [WM] surf 都没有）"
        return q
    cw0, ch0 = R.current_size(lines, c, (c["ST_W"], c["ST_H"]))
    q["w0"], q["h0"] = cw0, ch0
    q["w1"], q["h1"] = cw0, ch0
    print("[拖角] 起始 %dx%d（rect=%s），目标 %dx%d（wm 的下限）"
          % (cw0, ch0, rect, target_w, target_h))

    # ---- 阶段① 宽度：**原样调用 R.drag_corner**（不复制、不改写）----
    if cw0 > target_w:
        ok_w, why_w = R.drag_corner(mon, cur, serial, rect, cw0, ch0, target_w, c)
        q["ok_w"], q["why_w"] = bool(ok_w), why_w
    else:
        q["ok_w"], q["why_w"] = True, "宽度已经不大于下限（%d <= %d）" % (cw0, target_w)
    print("[拖角] 宽度：%s" % q["why_w"])

    # ---- 阶段② 高度：按下右下角 -> cur.goto 上移（R:744-748 的同一范式）-> 松开 ----
    lines = qh.read_log(serial).splitlines()
    rect2 = R.window_rect(lines, sid) or rect
    cw1, ch1 = R.current_size(lines, c, (cw0, ch0))
    if ch1 > target_h:
        grip = 4                       # 抓边带 = WM_RESIZE_GRIP(6) px（user/wm/wm.c:87）
        # ★ v0.14.2 项2：抓点坐标口径**实测**钉死（不是改期望值）。
        #   串口实测：`[WM] place id=1 pos=190,120` 与 `[WM] surf id=1 rect=190,120,900,560`
        #   的 (x,y) 完全相同 ⇒ window_rect 给的 rect2[0/1] 与 surface 是同一套原点，
        #   而 cw1/ch1（[STORE] resize w= h=）就是 surface 的宽高。
        #   所以抓点 = 原点 + 尺寸 - grip，**不要再加 DECO_HDR**（曾按"客户区≠外框"加过
        #   26 px，结果落到了外框外 ⇒ 三次都按不出 [WM] resize begin，纵向永远缩不动）。
        px, py = rect2[0] + cw1 - grip, rect2[1] + ch1 - grip
        for attempt in range(3):
            if not R.move_to(mon, cur, serial, px, py, tol=2, passes=5):
                print("[拖角] 第 %d 次：光标没走到右下角 (%d,%d)" % (attempt + 1, px, py))
                continue
            before = len(qh.read_log(serial).splitlines())
            mon.send("mouse_button 1", wait=0.5)
            lns = qh.read_log(serial).splitlines()
            if [l for l in lns[before:] if "[WM] resize begin" in l]:
                q["begin"] = True
                break
            mon.send("mouse_button 0", wait=0.4)
            print("[拖角] 第 %d 次：没有 [WM] resize begin（抓边带没命中，收 1 px 再试）"
                  % (attempt + 1))
            px += 1
            py += 1
        if q["begin"]:
            cur.goto(mon, px, py - (ch1 - target_h) - overshoot)   # Cursor.goto 自己分段搬指针
            time.sleep(0.6)
            mon.send("mouse_button 0", wait=1.0)
        else:
            q["why_h"] = "三次都没命中抓边带（没有 [WM] resize begin）"
    else:
        q["why_h"] = "高度已经不大于下限（%d <= %d）" % (ch1, target_h)

    # ---- 收尾：以**内核侧**最后一个尺寸为准（与 R:837-843 同口径）----
    lines = qh.read_log(serial).splitlines()
    cand = R.wl64_resize_lines(lines)
    if cand:
        q["w1"], q["h1"] = cand[-1]["w"], cand[-1]["h"]
    q["ok_w"] = q["w1"] <= target_w + 2
    q["ok_h"] = q["h1"] <= target_h + 2
    ends = [l for l in lines if "[WM] resize end" in l]
    if not q["why_h"]:
        q["why_h"] = ("高度拖拽已发（过冲 %d px：wm 夹到 %d 并打 reject reason=min）"
                      % (overshoot, target_h))
    q["why"] = "%s ｜ %s ｜ 内核最终 %dx%d ｜ %s" % (
        q["why_w"], q["why_h"], q["w1"], q["h1"],
        ends[-1].strip()[:90] if ends else "（没有 [WM] resize end）")
    if not (q["ok_w"] and q["ok_h"]):
        # 拖拽没到目标：把最后几条相关打点直接摊开（下一轮不用再猜是哪一步卡住）
        diag = [l.strip()[:110] for l in lines
                if ("[WM] resize" in l or "[WL64] surface resize" in l)]
        print("[拖角] **没到下限**（ok_w=%s ok_h=%s）：最后 6 条 resize 打点 ——"
              % (q["ok_w"], q["ok_h"]))
        for dl in diag[-6:]:
            print("        | " + dl)
        if not diag:
            print("        | （一条 [WM] resize / [WL64] surface resize 都没有 = 按下没落在抓边带上）")
    return q


# ================================================================ 夹具：任务文件（本用例自己的）
def write_task_file(path):
    """任务文件（/etc/store/task，由 `vpm_pack_win.py --store-task` 装进卷里）。

    ★ 为什么是这个顺序（关键，别改成"先搜索再拖"）：
      · 拖角是**宿主动作**（鼠标），任务文件只能"让路"；而任务文件是**开机一次性读进内存**的
        （user/store/st_task.c:81-99 的 st_task_load），**中途改文件无效** —— 所以取证顺序只能由
        `wait` 排出来：cats(同步点#1) -> 等宿主把窗口拖到下限 + 点卡片 + 截图 -> kwfocus/type/key
        -> cats(同步点#2) -> 让路到最后。
      · R7d 会**反过来校验**这个顺序（`[STORE] task … cmd=kwfocus` 的行号必须晚于"缩到下限"那条
        `[STORE] resize w=320 h=240`）；万一宿主慢到超窗，那条判据会红并直接指出该调大哪个 wait，
        不会静默通过。
      · `cats` 是**纯打印**的分类计数（user/store/st_task.c:132-135），`[STORE] reload cats …`
        （st_input.c:311）是另一个标记 —— 宿主的同步点只认 `[STORE] cats `，不会与 reload 混。
      · 240000 ms 是留给宿主的预算：宽度调 R.drag_corner（逐步闭环，最多 160 步 ≈ 30~90 s）
        + 高度过冲 + 点卡片 + 三张截图，留一倍余量；R7d 会用行号顺序反查是否真的够用。
    """
    text = "\n".join([
        "# 验收夹具（tests/store_min64_test.py 生成）：同步点 + 下限尺寸下的搜索取证",
        "wait 25000",
        "cats",
        "# ↑ 同步点#1：宿主看到 [STORE] cats 之后把窗口拖到 wm 下限（320x240 外框）并点卡片",
        "wait 240000",
        "# ↓ 这一段必须在**缩到下限之后**执行（R7d 用行号顺序校验）",
        "kwfocus",
        "type " + KEYWORD,
        "key enter",
        "wait 12000",
        "cats",
        "# ↑ 同步点#2：搜索已收尾（[STORE] search kw=… 已经在它之前打过）",
        "wait 600000",
        "done",
        "",
    ])
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return path


# ================================================================ 自检（--build-only；不启动 QEMU）
def self_check_pure(c):
    """判据函数自证（**合成数据**：不启动 QEMU、不需要构建产物）。"""
    print("\n[自检] 判据函数（合成数据；不启动 QEMU）")
    ok = (c["ST_SIDE_W"] == 176 and c["ST_PAD"] == 12 and c["ST_GAP"] == 12
          and c["ST_CARD_W"] == 200 and c["ST_CARD_H"] == 112 and c["ST_TOP_H"] == 52
          and c["ST_STATUS_H"] == 30 and c["ST_CAP_PX"] == 1048576)
    check("自检① st.h 的常量与方案契约值一致（SIDE_W=176 PAD/GAP=12 CARD=200x112 TOP=52 STATUS=30）",
          ok, "SIDE_W=%d PAD=%d GAP=%d CARD=%dx%d" % (c["ST_SIDE_W"], c["ST_PAD"], c["ST_GAP"],
                                                      c["ST_CARD_W"], c["ST_CARD_H"]))
    check("自检② wm 的下限与装饰：WM_MIN_W/H=320x240、WM_DECO_HDR=25 -> 客户区 318x214",
          (c["WM_MIN_W"] == 320 and c["WM_MIN_H"] == 240 and c["WM_DECO_HDR"] == 25
           and c["CLIENT_W"] == 318 and c["CLIENT_H"] == 214),
          "外框 %dx%d 客户区 %dx%d（st.h:358 注释写「约 318x213」）"
          % (c["WM_MIN_W"], c["WM_MIN_H"], c["CLIENT_W"], c["CLIENT_H"]))

    geom = {"ST_SIDE_W": c["ST_SIDE_W"], "ST_PAD": c["ST_PAD"], "ST_GAP": c["ST_GAP"],
            "ST_CARD_W": c["ST_CARD_W"], "ST_COLS_MAX": c["ST_COLS_MAX"],
            "ST_TOP_H": c["ST_TOP_H"], "ST_STATUS_H": c["ST_STATUS_H"],
            "ST_CAP_PX": c["ST_CAP_PX"], "ST_CARD_H": c["ST_CARD_H"]}
    check("自检③ 320x240 下 cols=st_cols(320)=1、rows=st_rows_vis(158)=1（绝不 0 列 0 行）",
          R.st_cols(c["WM_MIN_W"], geom) == 1 and R.rows_vis(c["WM_MIN_H"], geom) == 1,
          "cols=%d rows=%d" % (R.st_cols(c["WM_MIN_W"], geom), R.rows_vis(c["WM_MIN_H"], geom)))

    # ---- 320x240 的控件矩形逐项对表（这张表是本文件与报告的同一份数字）----
    lay = layout(c["WM_MIN_W"], c["WM_MIN_H"], c)
    want = {"top": (0, 0, 320, 52), "search": (16, 11, 120, 30), "btn_log": (136, 11, 72, 30),
            "btn_ref": (216, 11, 88, 30), "side": (0, 52, 176, 158), "list": (176, 52, 144, 158),
            "status": (0, 210, 320, 30), "detail": (212, 74, 72, 136),
            "logp": (176, 52, 144, 158), "card0": (188, 64, 120, 112),
            "progress": (84, 221, 220, 8)}
    bad = [(k, lay[k], want[k]) for k in want if lay[k] != want[k]]
    check("自检④ 320x240 的 11 条控件矩形逐项对表（搜索框收成 120、两个按钮右锚、详情面板 72 宽）",
          not bad, "不符：%s" % (bad,) if bad else "11/11 一致")

    top_items = [("search", lay["search"]), ("btn_log", lay["btn_log"]), ("btn_ref", lay["btn_ref"])]
    p1 = overlap_pairs(top_items)
    check("自检⑤ 顶栏 3 个控件两两不重叠（搜索框右缘 136 与日志按钮左缘 136 只是贴住）",
          not p1 and lay["search"][0] + lay["search"][2] == lay["btn_log"][0],
          "重叠：%s" % (p1,) if p1 else "0 处重叠，贴边 1 处")

    zones = [("top", lay["top"]), ("side", lay["side"]), ("list", lay["list"]), ("status", lay["status"])]
    p2 = overlap_pairs(zones)
    area = sum(z[1][2] * z[1][3] for z in zones)
    check("自检⑥ 四大分区（顶栏/侧栏/列表区/状态栏）两两不重叠且恰好铺满 320x240=%d px" % (320 * 240),
          not p2 and area == 320 * 240, "重叠：%s；面积和=%d" % (p2, area))

    # ---- 负例：判据必须抓得住真实的越界/重叠 ----
    p3 = overlap_pairs([("detail", lay["detail"]), ("status", lay["status"])])
    # ★ v0.14.2：这两条是**负例自证**（证明检测器抓得住越界/重叠），原来直接拿 layout() 的真实矩形
    #   当负例；那些缺陷修好之后真实矩形不再越界，负例就用**合成**的越界矩形（检测器照样被证明有效）。
    p3 = overlap_pairs([("detail", (212, 74, 72, 158)), ("status", (0, 210, 320, 30))])
    check("自检⑦ 重叠检测器抓得住「详情面板盖住状态栏」（合成负例 74+158=232 > 210）",
          bool(p3), "%s" % (p3,) if p3 else "（没抓到 —— 判据假绿）")
    card = lay["card0"]
    big = (card[0], card[1], 200, card[3])          # 合成：宽 200 的旧卡片
    check("自检⑧ 「卡片矩形超出列表区/画布」被算得出来（合成负例 188+200=388 > 320）",
          big[0] + big[2] > lay["list"][0] + lay["list"][2],
          "合成卡片右缘 %d / 列表区右缘 %d；真实卡片宽 %d（已夹到列表区内）"
          % (big[0] + big[2], lay["list"][0] + lay["list"][2], card[2]))

    # ---- 像素判据自证：合成一张 1280x800 的"屏幕" ----
    #   ★ stride 约定（与 read_ppm 的返回**同型**，见 tests/screen64_probe.py:73-98 + :101-103）：
    #     px 是 **P6 PPM 的 RGB 三元组平面**：3 字节/像素、行距 = W*3、
    #     像素 (x,y) 的字节偏移 o = (y*W + x)*3，取 px[o],px[o+1],px[o+2]（R,G,B）。
    #     下面的 put() 与本文件所有 scan_rect/ring_scan 用**同一个**式子（无 4 字节/RGBA 路径）。
    W, H = 1280, 800
    FX, FY, FW, FH = 190, 120, 320, 240
    wall = (0x30, 0x34, 0x3C)                            # 壁纸色（不在调色板里 -> 环带应 0 命中）
    buf = bytearray(bytes(wall) * (W * H))
    pal = [c[k] for k in RING_CO_KEYS]
    cl_pal = mk_exact(pal)

    def put(x, y, col):
        """把合成屏幕的像素 (x,y) 置成 col（RGB 三元组；3 字节/像素，行距 W*3）。"""
        if 0 <= x < W and 0 <= y < H:
            o = (y * W + x) * 3
            buf[o:o + 3] = bytes(col)

    def snap():
        """把可变的 buf 拍成**不可变**快照再交给 scan_rect/ring_scan（与 read_ppm 返回的 bytes 同型）。

        ★ 必须**每次扫描前重拍**：buf 会被 put() 改，而 bytes(buf) 是**当场拷贝**。
          只拍一次（上一版的写法）的话，之后 put() 涂上去的溢出像素永远扫不到 ——
          自检⑩/⑪ 就是这样假红的：hits=0 run=0，连刚涂的那条 6 px 连续带都量不到。
        ★ 顺手把长度钉死：W*H 像素 * 3 字节。stride 一旦被改成 4 字节，这里立刻 assert 出来。
        """
        b = bytes(buf)
        assert len(b) == W * H * 3, "合成屏幕长度错：%d != %d（stride 约定被破坏）" % (len(b), W * H * 3)
        return b

    for y in range(FY, FY + FH):
        for x in range(FX, FX + FW):
            put(x, y, c["CO_BG"])                        # 整窗画布底
    for y in range(FY + 64, FY + 64 + 112):              # 第 0 张卡片：x = FX+188（st.h:93-95）
        for x in range(FX + 188, min(FX + 320, FX + 388)):
            put(x, y, c["CO_CARD"])

    # ---- ⑨ 干净画面：环带 0 命中；窗口内必须有大量命中（非空对照，堵"调色板取错也全绿"）----
    hits, run, smp = ring_scan(snap(), W, H, FX, FY, FW, FH, RING_BAND, cl_pal)
    inside = scan_rect(snap(), W, H, FX, FY + 64, FX + 320, FY + 176, cl_pal)[0]
    ok9, why9 = ring_verdict(hits, run, inside)
    check("自检⑨ 合成屏幕：窗口**外**的环带 0 命中商店色（窗口内 %d px 命中作非空对照）" % inside,
          ok9 and hits == 0 and run == 0, "环带 hits=%d run=%d；%s" % (hits, run, why9))

    # ---- ⑩ 判据不会假绿：1 px 散点**不判红**、6 px 连续带**必判红**（两者都走 ring_verdict）----
    #   ① 散点：落在窗口**右侧**环带段里。该段 x ∈ [FX+FW, FX+FW+RING_BAND) = [510, 514)，
    #      所以取 FX+FW+2 = 512；y = FY+30 落在窗口中间的行（左右两段都会扫）。
    put(FX + FW + 2, FY + 30, c["CO_CARD"])
    hits1, run1, _ = ring_scan(snap(), W, H, FX, FY, FW, FH, RING_BAND, cl_pal)
    v1, why1 = ring_verdict(hits1, run1)
    #   ② 6 px 连续带：**整条**必须落在环带里，否则 run 永远到不了 3。
    #      左段 x ∈ [FX-RING_BAND, FX) = [186, 190)，上方行 y ∈ [FY-RING_BAND, FY) = [116, 120)；
    #      这两段在窗口上方的行里是**连成一条整段** [X0, X1)（见 ring_scan 的分段规则），
    #      所以从 x = FX-RING_BAND 起画 6 px = 186..191 全部落在带内。上一版从 FX-8 = 182 起画，
    #      只有 186/187 两个像素落在带内 -> run 恒为 2，不可能 >= 3。
    for i in range(6):
        put(FX - RING_BAND + i, FY - 2, c["CO_CARD"])
    hits2, run2, smp2 = ring_scan(snap(), W, H, FX, FY, FW, FH, RING_BAND, cl_pal)
    v2, why2 = ring_verdict(hits2, run2)
    check("自检⑩ 1 px 散点不判红、6 px 连续带必判红（判红阈值 run>%d 来自同一个 ring_verdict）"
          % RING_MAX_RUN,
          hits1 == 1 and run1 == 1 and v1 and (not v2) and run2 >= RING_MAX_RUN + 1 and hits2 > hits1,
          "散点 hits=%d run=%d -> %s ｜ 加 6 px 带后 hits=%d run=%d 样本=%s -> %s"
          % (hits1, run1, why1, hits2, run2, smp2[:3], why2))

    # ---- ⑪ 亮像素判据（mk_bright = 任一通道 > 0x50）：渐变底不算文字、CO_MUTED 一定算文字 ----
    #   顶栏渐变是 0xFF232A36 -> 0xFF1A1F28（st_ui.c:195）：三个端点的**最大通道 = 0x36 < 0x50**；
    #   文字色 CO_MUTED 从 st.h:206 现读（0x8A/0x93/0xA5，任一路都 > 0x50）。
    br = mk_bright()
    gx0, gy0 = FX + 1, FY + 26                # 窗口内、且落在可见行（canvas row >= 25）的一小块
    for i, col in enumerate([(0x23, 0x2A, 0x36), (0x20, 0x26, 0x30), (0x1A, 0x1F, 0x28)]):
        for x in range(gx0, gx0 + 60):
            put(x, gy0 + i, col)              # 三行渐变（端点 + 中间色），铺满扫描区的 y 范围
    hits_g, run_g, _ = scan_rect(snap(), W, H, gx0, gy0, gx0 + 60, gy0 + 3, br)
    #   文字带：**正好铺满**扫描区 x ∈ [FX+208, FX+216)（8 px），y = gy0 那一行 -> 期望 8/8 命中。
    #   ★ 上一版把 10 px 画在 210..219，而扫描区是 [208,216)，最多只有 6 px 落在里面（判据本身就不可满足）。
    tx0 = FX + 208
    for i in range(8):
        put(tx0 + i, gy0, c["CO_MUTED"])
    hits_t, run_t, smp_t = scan_rect(snap(), W, H, tx0, gy0, tx0 + 8, gy0 + 1, br)
    check("自检⑪ 亮像素判据：顶栏渐变（<=0x36）0 命中、CO_MUTED(0x%02X%02X%02X) 8/8 命中"
          % (c["CO_MUTED"][0], c["CO_MUTED"][1], c["CO_MUTED"][2]),
          hits_g == 0 and hits_t == 8 and run_t == 8,
          "渐变行 %d 行扫描命中 %d / 文字带 %d 命中 run=%d（阈值任一通道 > 0x50；样本 %s）"
          % (3, hits_g, hits_t, run_t, smp_t[:3]))

    synth = ["[WM] place id=7 pos=190,120 mode=center",
             "[WM] surf id=7 pid=31 rect=190,120,900,560 pix=504000 flags=0x3",
             "[WM] resize end id=7 size=320x240 steps=37"]
    check("自检⑫ frame_rect 用 [WM] resize end 的尺寸覆盖 [WM] surf 的开机尺寸",
          frame_rect(synth, 7) == (190, 120, 320, 240), "%s" % (frame_rect(synth, 7),))


def self_check_fixture(img, task, lnk, pkgs, sources):
    """夹具侧自检（需要构建产物已经造出来）。"""
    print("\n[自检] 夹具（合成数据；不启动 QEMU）")
    check("夹具盘已生成", os.path.isfile(img) and os.path.getsize(img) > 0,
          "%d B" % (os.path.getsize(img) if os.path.isfile(img) else -1))
    pk = open(pkgs, encoding="utf-8").read()
    check("Packages 里有 %d 条 stanza（下限尺寸下只要 1 张卡片可见，24 条足够有余）" % R.PKG_COUNT,
          pk.count("Package:") == R.PKG_COUNT, "%d 条" % pk.count("Package:"))
    check("sources.list 一条 file:// 源", open(sources, encoding="utf-8").read().count("type=") == 1)
    lk = open(lnk, encoding="utf-8").read()
    check("store.lnk 带 exec=/bin/store（开始菜单能扫到 = 零键盘打开）", "exec=/bin/store" in lk,
          lk.replace("\n", " "))
    tk = open(task, encoding="utf-8").read()
    ok = (tk.count("\ncats") == 2 and "kwfocus" in tk and ("type %s" % KEYWORD) in tk
          and "key enter" in tk and "wait 240000" in tk and "wait 600000" in tk)
    check("任务文件：2 个 cats 同步点 + 宿主让路 wait + kwfocus/type/key（无 sendkey 敲命令）",
          ok, tk.replace("\n", " | ")[:170])


# ================================================================ 主流程
def main():
    c = consts()
    if c is None:
        sys.stderr.write("读不到 user/store/st.h 或 user/wm/wm.c 的常量，无法判\n")
        return 2
    TW, TH = c["WM_MIN_W"], c["WM_MIN_H"]
    print("store_min64_test: 应用商店缩到 wm 下限（%dx%d 外框 / 客户区 %dx%d）的像素级验收 —— "
          "QEMU + 开始菜单（零键盘）+ 鼠标拖角"
          % (TW, TH, c["CLIENT_W"], c["CLIENT_H"]))

    need = [("system.img", os.path.join(BUILD, "system.img")),
            ("vpm/vpm.elf", os.path.join(BUILD, "vpm", "vpm.elf")),
            ("store/store.elf", os.path.join(BUILD, "store", "store.elf")),
            ("wm.elf", os.path.join(BUILD, "wm.elf"))]
    bad = [rel for rel, p in need if not os.path.isfile(p)]
    for fn, _vol, _mode in R.FONT_FILES:
        if not R.font_host(fn):
            bad.append("font_%s（build/ 或 build64/）" % fn)
    if bad:
        sys.stderr.write("缺构建产物：%s\n"
                         "  先跑 bash build64.sh（store.elf 由 user/store/build_store.sh 产出）\n"
                         % ", ".join(bad))
        return 2
    if not BUILD_ONLY and not R.find_qemu():
        sys.stderr.write("找不到 qemu-system-x86_64（试过 %s）\n" % ", ".join(R.QEMU_CANDIDATES))
        return 2

    tmp = tempfile.mkdtemp(prefix="store_min64_")
    img = os.path.join(tmp, "min64_fixture.img")
    serial = os.path.join(tmp, "serial.log")
    sources = os.path.join(tmp, "sources.list")
    task = os.path.join(tmp, "store_task.txt")
    lnk = os.path.join(tmp, "store.lnk")
    repo, pkgs = R.write_repo_dir(os.path.join(tmp, "repo"))
    R.write_sources_list(sources)
    write_task_file(task)
    R.write_store_lnk(lnk)
    print("[0] 夹具：仓库目录 %s（只有 Packages、0 个包体）+ /apps/store.lnk + 任务文件" % repo)
    if not R.build_fixture(img, repo, sources, task, lnk):
        sys.stderr.write("夹具盘构建失败\n")
        shutil.rmtree(tmp, ignore_errors=True)
        return 2

    if BUILD_ONLY:
        self_check_fixture(img, task, lnk, pkgs, sources)
        self_check_pure(c)
        print("\nstore_min64_test --build-only：夹具与判据代码自检完成（未启动 QEMU）")
        total = PASS + FAIL
        print("store_min64_test: %d/%d PASS%s"
              % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
        if FAIL:
            print("失败项： " + ", ".join(FAILED))
        if UNVERIFIED:
            print("UNVERIFIED 列表： " + "；".join(UNVERIFIED))
        print("txt: %d/%d PASS%s" % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
        if KEEP:
            print("（夹具保留：%s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
        return 0 if not FAIL else 1

    proc = mon = None
    cur = None
    shot = {"s0": None, "s1": None, "s2": None}
    drag = {"ok_w": False, "ok_h": False, "begin": False, "w0": -1, "h0": -1, "w1": -1, "h1": -1,
            "why_w": "", "why_h": "", "why": ""}
    ptr_known = False
    click_ok = False
    detail_closed = False
    ok_cats1 = ok_search = ok_cats2 = False
    rect0 = None
    try:
        mon_port = qh.free_port()
        proc, mon = R.start_vm(img, serial, mon_port)
        cur = R.sm().Cursor()
        print("[1] 启动夹具盘 …（serial=%s）" % serial)
        ok = qh.wait_desktop(mon, lambda: qh.read_log(serial), proc,
                             timeout=TIMEOUT, login_timeout=TIMEOUT)
        if not check("R1a 启动并进入桌面（[GUI64] ready）", ok, "登录界面/桌面"):
            return 1

        # ---- 零键盘打开商店（开始菜单 tile；skeleton 同 store_resize64_test.py:1064-1073）----
        print("[2] 开始菜单 -> 点「应用商店」tile（鼠标；零键盘）")
        if not R.open_store_by_startmenu(mon, cur, serial, TIMEOUT):
            R.open_store_by_terminal(mon)
        qh.wait_mark(lambda: qh.read_log(serial), "[STORE] surf id=", 300, proc)
        ok_cats1 = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] cats ", TIMEOUT, proc)
        data = qh.read_log(serial)
        lines = data.splitlines()

        sid = -1
        surf = [l for l in lines if "[STORE] surf id=" in l]
        if surf:
            m = re.search(r"\[STORE\] surf id=(-?\d+)", surf[0])
            sid = int(m.group(1)) if m else -1
        rect0 = frame_rect(lines, sid) if sid > 0 else None
        print("[2b] 商店 surface id=%d 窗口矩形（开机）=%s" % (sid, rect0))
        if not ok_cats1:
            print("  [warn] 没等到任务文件的 cats 同步点#1，仍继续（拖角不依赖它）")
        if rect0 is None:
            check("R2 缩到 wm 下限（需要窗口矩形）", False, "拿不到 [WM] place/surf 的矩形")
            return 1

        # ---- 拖右下角：两轴缩到 wm 下限 + 反向对照（再往小拉）----
        print("[3] 拖右下角缩到 %dx%d（wm 下限：宽度调 R.drag_corner，高度用 R 的 press+goto 过冲）"
              % (TW, TH))
        drag = drag_to_min(mon, cur, serial, sid, c, TW, TH)
        print("[3b] %s" % drag["why"])
        lines = qh.read_log(serial).splitlines()
        rect1 = frame_rect(lines, sid) or rect0
        print("[3c] 窗口矩形（拖角后）=%s" % (rect1,))

        fx, fy, fw, fh = rect1
        # 光标挪开（见 park_pointer 的注释）：拖角收尾时光标正压在窗口右下角、16 行高会伸到窗口**外**，
        # 白/黑指针像素会污染"窗口外无商店色"的环带。★ 整轮只挪这一次：之后三次定位
        #（点卡片 fx+218 / 点面板外 fx+10 / 任务文件敲键盘不动鼠标）都让指针 12x16 落在窗口**内部**，
        # 不会跨在窗口边界上 —— 这样也给任务文件的 150 s 窗口省下 20~40 s 的挪光标时间。
        ptr_known = park_pointer(mon, cur, serial, 900, 600)

        # ---- S0：最小尺寸 + 列表态（详情面板关闭）----
        p0 = os.path.join(tmp, "shot_min_list.ppm")
        ok_s0 = R.screendump(mon, p0)
        shot["s0"] = p0 if ok_s0 else None
        print("  [像素] 截图 S0（最小尺寸 / 列表态）：%s" % ("ok" if ok_s0 else "失败"))

        # ---- 点一次卡片（真鼠标，与用户操作同一条路）----
        lay = layout(fw, fh, c)
        card = lay["card0"]
        cx, cy = fx + card[0] + 30, fy + card[1] + card[3] // 2
        print("[4] 点第 0 张卡片：画布 (%d,%d) -> 屏幕 (%d,%d)（卡片矩形 %s）"
              % (card[0] + 30, card[1] + card[3] // 2, cx, cy, rect_str(card)))
        if R.move_to(mon, cur, serial, cx, cy, tol=3, passes=4):
            before = len(qh.read_log(serial).splitlines())
            mon.send("mouse_button 1", wait=0.5)
            mon.send("mouse_button 0", wait=1.2)
            click_ok = True
            print("[4b] 点击已发（日志行 %d 之后）" % before)
        else:
            ptr_known = False       # 光标位置不确定 -> 后面两张截图的环带扫描如实登记 UNVERIFIED（不猜）
            print("[4b] 光标没走到卡片上（点击未发；后续环带扫描降级为 UNVERIFIED）")

        # ---- S1：详情面板打开（最小尺寸下的面板/文字取证；指针此时在卡片上 = 窗口内，不用再挪）----
        p1 = os.path.join(tmp, "shot_min_detail.ppm")
        ok_s1 = R.screendump(mon, p1)
        shot["s1"] = p1 if ok_s1 else None
        print("  [像素] 截图 S1（最小尺寸 / 详情面板打开）：%s" % ("ok" if ok_s1 else "失败"))

        # ---- 关详情面板：点面板**之外**（st_input.c:723-729：点在面板外 = detail-close）----
        #   ★ 为什么不用"关闭按钮"：那个按钮在最小尺寸下整块跑到了画布外（dx+166=378 > 320），
        #     点不到 —— 这本身就是 R4d/R10c 要报的事实。
        dx_, dy_ = fx + 10, fy + 100
        if R.move_to(mon, cur, serial, dx_, dy_, tol=3, passes=3):
            mon.send("mouse_button 1", wait=0.4)
            mon.send("mouse_button 0", wait=0.8)
            detail_closed = True
        p0b = os.path.join(tmp, "shot_min_list2.ppm")
        R.screendump(mon, p0b)

        # ---- 等任务文件：kwfocus + type + enter（在最小尺寸下）----
        print("[5] 等任务文件在**最小尺寸**下执行 kwfocus / type %s / key enter（最多 330 s）" % KEYWORD)
        ok_search = qh.wait_mark(lambda: qh.read_log(serial),
                                 "[STORE] search kw=%s " % KEYWORD, 330, proc)
        ok_cats2 = qh.wait_mark(lambda: qh.read_log(serial), "[STORE] cats ", 40, proc) or ok_search
        # （任务文件的 kwfocus/type 走键盘，不动鼠标：指针仍在窗口内，环带扫描不受影响）

        # ---- S2：搜索之后（最小尺寸）----
        p2 = os.path.join(tmp, "shot_min_search.ppm")
        ok_s2 = R.screendump(mon, p2)
        shot["s2"] = p2 if ok_s2 else None
        print("  [像素] 截图 S2（最小尺寸 / 搜索态）：%s" % ("ok" if ok_s2 else "失败"))
        time.sleep(0.5)

        # ================================================================ 判据
        data = qh.read_log(serial)
        lines = data.splitlines()
        rs = R.resize_lines(lines)
        wl = R.wl64_resize_lines(lines)
        dmg = R.damage_lines(lines)
        tl = R.task_lines(lines)
        rej_st = R.resize_rejects(lines)
        rej_wm = [{"i": i, "line": l} for i, l in enumerate(lines) if "[WM] resize reject" in l]
        rect = frame_rect(lines, sid) or rect1
        fx, fy, fw, fh = rect
        lay = layout(fw, fh, c)
        lw = fw - c["ST_SIDE_W"]
        lh = fh - c["ST_TOP_H"] - c["ST_STATUS_H"]
        print("\n---- 日志概览 ----")
        print("  [STORE] resize %d 条 / [WL64] surface resize %d 条 / damage %d 条 / "
              "[WM] resize reject %d 条 / [STORE] resize reject %d 条 / task 行 %d 条"
              % (len(rs), len(wl), len(dmg), len(rej_wm), len(rej_st), len(tl)))
        print("  窗口矩形（判据用）=%s  画布=外框  cols=%d rows=%d 列表区 %dx%d"
              % (rect_str(rect), R.st_cols(fw, c), R.rows_vis(fh, c), lw, lh))

        # ---------------------------------------------------------------- R1 起得来（三方证据）
        check("R1b 商店起来了（[STORE] ver=1 pid=）且是开始菜单 tile 路径（[START64] launch … via=tile）",
              "[STORE] ver=1 pid=" in data
              and any("[START64] launch" in l and "via=tile" in l for l in lines),
              "%s ｜ %s" % (pick(lines, "[STORE] ver=1"), pick(lines, "[START64] launch")))
        surf = [l for l in lines if "[STORE] surf id=" in l]
        check("R1c 开机表面 = 900x560（ST_W/ST_H，st.h:61-62）且合成器给出窗口矩形",
              bool(surf) and ("w=%d" % c["ST_W"]) in surf[0] and ("h=%d" % c["ST_H"]) in surf[0]
              and sid > 0 and rect0 is not None,
              (surf[0][:110] if surf else "（未出现）") + " ｜ 开机矩形=%s" % (rect0,))

        # ---------------------------------------------------------------- R2 真的缩到了 wm 下限
        min_idx = -1
        for r in rs:
            if r["w"] <= TW + 2 and r["h"] <= TH + 2:
                min_idx = r["i"]
                break
        last = rs[-1] if rs else None
        rows_now = R.rows_vis(fh, c)
        check("R2a 收尾 [STORE] resize w=%d h=%d cols=%d cards=cols*rows(%d) px=w*h"
              % (TW, TH, R.st_cols(TW, c), rows_now),
              last is not None and abs(last["w"] - TW) <= 2 and abs(last["h"] - TH) <= 2
              and last["cols"] == R.st_cols(last["w"], c)
              and last["cols"] == R.st_cols(TW, c)
              and last["cards"] == last["cols"] * R.rows_vis(last["h"], c)
              and last["px"] == last["w"] * last["h"],
              last["line"] if last else "（一条 resize 行都没有）")
        wl_min = [w for w in wl if w["w"] <= TW + 2 and w["h"] <= TH + 2]
        check("R2b 内核侧见证 [WL64] surface resize … to=%dx%d px=%d cap=%d（px<=cap）"
              % (TW, TH, TW * TH, c["ST_CAP_PX"]),
              bool(wl_min) and wl_min[-1]["px"] == wl_min[-1]["w"] * wl_min[-1]["h"]
              and wl_min[-1]["cap"] == c["ST_CAP_PX"]
              and wl_min[-1]["px"] <= wl_min[-1]["cap"]
              and wl_min[-1]["w"] == TW and wl_min[-1]["h"] == TH,
              wl_min[-1]["line"][:130] if wl_min else "（没有到达下限的内核 resize 行）")
        ends = [l for l in lines if re.search(r"\[WM\] resize end\s+id=%d\b" % sid, l)]
        check("R2c 合成器收尾 [WM] resize end size=%dx%d（= 下限；steps>=1）" % (TW, TH),
              bool(ends) and ("size=%dx%d" % (TW, TH)) in ends[-1]
              and num_field(ends[-1], "steps=") >= 1,
              ends[-1].strip()[:120] if ends
              else "（没有 [WM] resize end —— 拖角根本没生效，先看 [3b] 那行）")
        # 客户区：外框 - 装饰（user/wm/wm.c:754-755）。画布 = 外框（store 的 cv.w/h 就是 surface 的 w/h）
        check("R2d 客户区推导 = 外框(%dx%d) - (2, DECO_HDR+1 = %d) = %dx%d（st.h:358 注释写「约 318x213」）"
              % (fw, fh, c["WM_DECO_HDR"] + 1, fw - 2, fh - c["WM_DECO_HDR"] - 1),
              (fw - 2, fh - c["WM_DECO_HDR"] - 1) == (c["CLIENT_W"], c["CLIENT_H"]),
              "实测客户区 %dx%d / 常量 %dx%d（差 1 px 的出处：下边框那 1 行算不算客户区）"
              % (fw - 2, fh - c["WM_DECO_HDR"] - 1, c["CLIENT_W"], c["CLIENT_H"]))

        # ---------------------------------------------------------------- R3 不越界（像素 + 串口）
        pal = [c[k] for k in RING_CO_KEYS]
        cl_pal = mk_exact(pal)
        for tag, key, name in (("s0", "S0", "列表态"), ("s1", "S1", "详情面板打开"), ("s2", "S2", "搜索态")):
            path = shot[tag]
            if not path or not os.path.isfile(path):
                check("R3 截图 %s（%s）窗口矩形之外没有商店色像素" % (name, key), False, "没有截图")
                continue
            if not ptr_known:
                unverified("R3 %s 窗口外无商店色（环带）" % name,
                           "光标没能挪到窗口外确认位置：白/黑指针像素会污染环带（不猜）")
                continue
            sw, sh_, pxs = read_ppm(path)
            hits, run, smp = ring_scan(pxs, sw, sh_, fx, fy, fw, fh, RING_BAND, cl_pal)
            inside, irun, _ = scan_rect(pxs, sw, sh_, fx, fy, fx + fw, fy + fh, cl_pal)
            ok3, why3 = ring_verdict(hits, run, inside)
            check("R3 %s（%s）窗口矩形外 %d px 环带没有商店色（同一个 ring_verdict：run<=%d 且 hits<=%d；"
                  "窗口内 %d px 命中作非空对照）"
                  % (key, name, RING_BAND, RING_MAX_RUN, RING_MAX_HITS, inside), ok3,
                  "%s；环带样本=%s（截图 %s x %s，窗口 %s）"
                  % (why3, smp[:4], sw, sh_, rect_str(rect)))
        if min_idx < 0:
            check("R3e 缩到下限之后每条 [STORE] damage 都落在画布内", False, "没有到达下限的 resize 行")
        else:
            bad_d = []
            # ★ v0.14.2 定因（实测，见交接单 §3）：这条原来拿**固定** TW x TH(320x240) 去卡
            #   "到达下限之后的全部 damage"，于是把中间态一起判成越界 —— 实测两条
            #   （serial :5270 / :5303）是 **325x240** 下发的（wm 只 reject 高度、宽度 320->325
            #   是允许的增长，随后又夹回 320x240），当时完全合法：
            #   0<=0<325<=325、0<=0<240<=240、78000==325*240 全成立。
            #   92 条 damage 按"各自当时的画布"逐条算，越界 0 条 => 这是**判据口径错**，不是产品缺陷。
            #   现在改成"每条 damage 比它之前最近一条 [STORE] resize 的 w/h"（没有则用开机尺寸），
            #   判据强度不变（仍要求 x0/y0>=0、x1<=w、y1<=h、area==(x1-x0)*(y1-y0)）。
            for d in dmg:
                if d["i"] < min_idx:
                    continue
                cw_, ch_ = TW, TH
                for r in rs:
                    if r["i"] < d["i"]:
                        cw_, ch_ = r["w"], r["h"]
                okd = (d["x0"] >= 0 and d["y0"] >= 0 and d["x1"] <= cw_ and d["y1"] <= ch_
                       and d["area"] == (d["x1"] - d["x0"]) * (d["y1"] - d["y0"]))
                if not okd:
                    bad_d.append("%s（当时画布 %dx%d）" % (d["line"].strip()[:80], cw_, ch_))
            n_d = len([d for d in dmg if d["i"] >= min_idx])
            check("R3e 缩到下限之后 %d 条 [STORE] damage 都落在**各自当时**的画布内"
                  "（0<=x0、0<=y0、x1<=w、y1<=h、area=w*h；不再拿固定 %dx%d 一刀切）"
                  % (n_d, TW, TH), n_d > 0 and not bad_d,
                  "%d 条越界：%s" % (len(bad_d), bad_d[:3]))

        # ---------------------------------------------------------------- R4 不重叠（几何）
        items = [(k, lay[k]) for k in ("search", "btn_log", "btn_ref")]
        p_top = overlap_pairs(items)
        check("R4a 顶栏内 3 个控件两两不重叠（搜索框 %s ｜ 日志按钮 %s ｜ 刷新按钮 %s）"
              % (rect_str(lay["search"]), rect_str(lay["btn_log"]), rect_str(lay["btn_ref"])),
              not p_top, "重叠：%s" % (p_top,) if p_top else "0 处（搜索框右缘 %d = 日志按钮左缘 %d，贴住不算重叠）"
              % (lay["search"][0] + lay["search"][2], lay["btn_log"][0]))
        zones = [(k, lay[k]) for k in ("top", "side", "list", "status")]
        p_z = overlap_pairs(zones)
        area_z = sum(z[1][2] * z[1][3] for z in zones)
        check("R4b 四大分区（顶栏/侧栏/列表区/状态栏）两两不重叠且恰好铺满 %dx%d" % (fw, fh),
              not p_z and area_z == fw * fh,
              "重叠：%s；面积和=%d（期望 %d）" % (p_z, area_z, fw * fh))
        # ★ 覆盖型面板（详情/日志）按设计**盖住列表区**（st_ui.c:433 压暗 + :434 面板），
        #   所以"两两不重叠"只能落在"不越过列表区去盖顶栏/侧栏/状态栏"这一条上；
        #   而**两个覆盖面板之间不互判**：它们是互斥的覆盖层（见 overlay_shown 的注释）。
        #   上一版把 detail 与 logp 当作同时可见去判，900x560 下误报 ('detail','logp',652,116)。
        det_ever, log_ever = overlay_shown(lines)
        shell3 = [("top", lay["top"]), ("side", lay["side"]), ("status", lay["status"])]
        shown = []
        if det_ever:
            shown.append(("detail", lay["detail"]))
        if log_ever:
            shown.append(("logp", lay["logp"]))
        p_panel = []
        for nm, rr in shown:
            p_panel += overlap_pairs([(nm, rr)] + shell3)      # 只跟顶栏/侧栏/状态栏比
        skipped = [nm for nm, f in (("detail", det_ever), ("logp", log_ever)) if not f]
        if not shown:
            unverified("R4c 覆盖型面板不越界（详情/日志这一轮都没显示过）",
                       "日志里没有 open … mode=detail，也没有 hit=btn-log —— 没有面板可判")
        else:
            check("R4c 显示过的覆盖型面板（%s）不盖顶栏/侧栏/状态栏（未显示跳过：%s）"
                  % ("/".join(nm for nm, _ in shown), "、".join(skipped) or "无"),
                  not p_panel,
                  "越界重叠：%s ｜ 详情面板 %s 下缘 %d vs 列表区下缘 %d / 状态栏上缘 %d ｜ "
                  "两个面板不互判：详情与日志是互斥覆盖层（overlay_shown 按打点判）"
                  % (p_panel, rect_str(lay["detail"]),
                     lay["detail"][1] + lay["detail"][3], c["ST_LIST_Y"] + lh, lay["status"][1]))
        # ★ 像素腿（本轮补）：S1 就是"详情面板打开"的那一帧（点开卡片之后、点面板外关闭之前拍）。
        #   面板矩形内取面板底色 CO_PANEL 的占比，>= 20% 才算"真的画出来了" ——
        #   只靠日志文字（mode=detail）不足以证明上屏。
        if det_ever and shot.get("s1") and os.path.isfile(shot["s1"]):
            sw1, sh1, px1 = read_ppm(shot["s1"])
            # ★ consts() 把颜色解析成 (R,G,B) 三元组；也兼容整数写法（防御两种）。
            pv = c.get("CO_PANEL", (0x1B, 0x1F, 0x27))
            if isinstance(pv, tuple):
                want_hex = "%02X%02X%02X" % (pv[0] & 0xFF, pv[1] & 0xFF, pv[2] & 0xFF)
            else:
                want_hex = "%06X" % (int(pv) & 0xFFFFFF)
            n_all = n_hit = 0
            for yy in range(lay["detail"][1] + 2, lay["detail"][1] + lay["detail"][3] - 2, 2):
                for xx in range(lay["detail"][0] + 2, lay["detail"][0] + lay["detail"][2] - 2, 2):
                    sx, sy = fx + xx, fy + yy
                    if 0 <= sx < sw1 and 0 <= sy < sh1:
                        o = (sy * sw1 + sx) * 3
                        n_all += 1
                        if "%02X%02X%02X" % (px1[o], px1[o + 1], px1[o + 2]) == want_hex:
                            n_hit += 1
            pct = (100.0 * n_hit / n_all) if n_all else 0.0
            check("R4c 像素腿：S1（详情态）面板矩形内 %s 占比 %.1f%%（>= 20%%；采样 %d px）"
                  % (want_hex, pct, n_all), n_all > 0 and pct >= 20.0,
                  "面板 %s 在屏上是否真被画出来（不是只有日志文字）"
                  % rect_str(lay["detail"]))
        det = lay["detail"]
        by = det[1] + det[3] - 58                                    # st_ui.c:482
        btn_inst = (det[0] + 22, by, det_act_w(det[2]), 38)          # st.h 的 st_det_act_w(a)
        btn_close = (det_btn_x(fw, det[0]), by, 104, 38)             # st.h 的 st_det_btn_x(a)
        names = [("search", lay["search"]), ("btn_log", lay["btn_log"]), ("btn_ref", lay["btn_ref"]),
                 ("side", lay["side"]), ("list", lay["list"]), ("status", lay["status"]),
                 ("detail", lay["detail"]), ("logp", lay["logp"]),
                 ("detail_btn_inst", btn_inst), ("detail_btn_close", btn_close)]
        zero = [(n, rect_str(r)) for (n, r) in names if visible(r, fw, fh)[2] <= 0 or visible(r, fw, fh)[3] <= 0]
        check("R4d 每个控件矩形在画布内都有**可见部分**（没有被挤到窗口外）", not zero,
              "完全不可见：%s；详情面板 x=%d w=%d -> 关闭按钮 x=%d..%d（画布宽 %d）"
              % (zero, det[0], det[2], btn_close[0], btn_close[0] + btn_close[2], fw))
        card = lay["card0"]
        check("R4e 第 0 张卡片矩形 %s 落在列表区 %s 内（x+w <= %d）"
              % (rect_str(card), rect_str(lay["list"]), lay["list"][0] + lay["list"][2]),
              card[0] + card[2] <= lay["list"][0] + lay["list"][2]
              and card[1] + card[3] <= lay["list"][1] + lay["list"][3],
              "卡片右缘 %d vs 列表区右缘 %d（超出 %d px；ST_CARD_W=%d > 列表区宽 %d —— 卡片按画布裁剪，"
              "可点区 %d..%d 仍在窗口内）"
              % (card[0] + card[2], lay["list"][0] + lay["list"][2],
                 card[0] + card[2] - (lay["list"][0] + lay["list"][2]),
                 c["ST_CARD_W"], lw, card[0], min(fw - 1, card[0] + card[2] - 1)))

        # ★ v0.14.2 本轮补的判据（交接单 §3.1「未做」第 2 条）：「安装/卸载」按钮在窄窗口下的坐标。
        #   实测定因：按钮宽写死 132、x=dx+22 => 320 宽下 x=234..366 > 320（右缘被画布切掉 46 px，
        #   文字也偏出按钮）；900×560 下 dw=652 仍是 132、像素零差。修法 = st.h 的 st_det_act_w(a)。
        check("R4f 详情面板「安装/卸载」按钮 %s 不越画布右缘/面板右缘（x+w=%d <= %d）"
              % (rect_str(btn_inst), btn_inst[0] + btn_inst[2], fw),
              btn_inst[0] + btn_inst[2] <= fw
              and btn_inst[1] + btn_inst[3] <= fh
              and btn_inst[0] + btn_inst[2] <= det[0] + det[2],
              "按钮 x=%d..%d / 面板右缘 %d / 画布宽 %d（宽 = st_det_act_w(dw=%d) = %d；"
              "900×560 下仍是 132）"
              % (btn_inst[0], btn_inst[0] + btn_inst[2], det[0] + det[2], fw,
                 det[2], btn_inst[2]))

        # ---------------------------------------------------------------- R5 文字不溢出（像素 + 几何）
        cl_text = mk_near([c["CO_MUTED"], c["CO_TEXT"], c["CO_WHITE"]], 6)
        if shot["s0"] and os.path.isfile(shot["s0"]):
            sw, sh_, pxs = read_ppm(shot["s0"])
            sy0 = fy + lay["status"][1] + 1
            sy1 = fy + lay["status"][1] + lay["status"][3] - 1
            # 状态栏文字：只许在进度槽左边（st_ui.c:412 的 maxw = w-300；进度槽 x = w-236）
            h_slot, r_slot, sm_slot = scan_rect(pxs, sw, sh_, fx + lay["progress"][0], sy0,
                                               fx + lay["progress"][0] + lay["progress"][2], sy1, cl_text)
            h_lbl, _, _ = scan_rect(pxs, sw, sh_, fx, sy0, fx + lay["progress"][0], sy1, cl_text)
            check("R5a 状态栏：进度槽 [%d..%d) 内没有文字像素，且槽左侧确实有文字（非空对照）"
                  % (lay["progress"][0], lay["progress"][0] + lay["progress"][2]),
                  h_slot == 0 and h_lbl > 0,
                  "槽内 %d 命中 / 槽左 %d 命中（截图 S0，扫描行 y=%d..%d）" % (h_slot, h_lbl, sy0, sy1))
            # 两个按钮的右边界之外：日志按钮右缘(208) 到刷新按钮左缘(216) 的 8 px 间隙 + 刷新按钮右缘(304) 之后
            by0 = fy + c["ST_SEARCH_Y"] + 15
            by1 = fy + c["ST_SEARCH_Y"] + c["ST_SEARCH_H"] - 3
            g0 = lay["btn_log"][0] + lay["btn_log"][2]
            g1 = lay["btn_ref"][0]
            h_gap, r_gap, sm_gap = scan_rect(pxs, sw, sh_, fx + g0, by0, fx + g1, by1, cl_text)
            t0x = lay["btn_ref"][0] + lay["btn_ref"][2]
            h_out, r_out, sm_out = scan_rect(pxs, sw, sh_, fx + t0x, by0, fx + fw - 3, by1, cl_text)
            check("R5b 顶栏：日志按钮右缘 %d 与刷新按钮左缘 %d 之间、以及刷新按钮右缘 %d 之外没有文字像素"
                  % (g0, g1, t0x), h_gap == 0 and h_out == 0,
                  "间隙 %d 命中 %s / 右外侧 %d 命中 %s（间隙里的命中来自**搜索框占位文字**："
                  "st_ui.c:211-213 用 st_text（无 maxw 裁剪）画在 %d..，而两个按钮的填充在它之后"
                  "（:231-236）只盖住了按钮矩形本身）"
                  % (h_gap, sm_gap[:3], h_out, sm_out[:3], c["ST_SEARCH_X"] + 34))
            # 卡片标题：几何 + 像素非空（标题矩形在卡片的可见部分里确实有字）
            tx = card[0] + 60
            tw_ = card[2] - 72
            h_card, _, _ = scan_rect(pxs, sw, sh_, fx + tx, fy + card[1] + 15,
                                     fx + min(fw - 2, tx + tw_), fy + card[1] + 31, cl_text)
            check("R5c 卡片标题：绘制矩形 (x+60, y+14, w-72=%d) 右缘 %d <= 卡片右缘 %d（几何），且可见部分有文字 %d px"
                  % (tw_, tx + tw_, card[0] + card[2], h_card),
                  tx + tw_ <= card[0] + card[2] and h_card > 0,
                  "文字像素 %d（扫描画布 x=%d..%d, y=%d..%d）"
                  % (h_card, tx, min(fw - 2, tx + tw_), card[1] + 15, card[1] + 31))
        else:
            check("R5a/R5b/R5c 最小尺寸下的文字像素判据（需要 S0 截图）", False, "没有截图")

        # ---------------------------------------------------------------- R6 卡片仍可点
        hovers = [l for l in lines if "[STORE] hover idx=" in l and "hit=list-row" in l]
        clicks = re.findall(r"\[STORE\] click x=(-?\d+) y=(-?\d+) hit=list-row idx=(\d+)", data)
        check("R6a 光标真的落在卡片上（[STORE] hover … hit=list-row top=0）", bool(hovers),
              hovers[-1].strip()[:110] if hovers else pick(lines, "[STORE] hover"))
        want_x, want_y = card[0] + 30, card[1] + card[3] // 2
        ok_click = False
        detail_txt = ""
        if clicks:
            cx_, cy_, ci_ = int(clicks[-1][0]), int(clicks[-1][1]), int(clicks[-1][2])
            nview_max = last["cols"] * rows_now if last else 1
            ok_click = (abs(cx_ - want_x) <= 8 and abs(cy_ - want_y) <= 8
                        and 0 <= ci_ < max(1, nview_max))
            detail_txt = "点 (%d,%d) idx=%d（期望 (%d,%d) idx=0；一屏 %d 个卡片槽）" % (
                cx_, cy_, ci_, want_x, want_y, max(1, nview_max))
        check("R6b 点一次卡片 -> [STORE] click … hit=list-row idx=0 且 idx 在 0..cols*rows-1 内",
              ok_click and click_ok, detail_txt if clicks else "（没有 hit=list-row 的 click 行）")
        opens = [l for l in lines if "[STORE] open file=" in l and "mode=detail" in l]
        check("R6c 选中即开详情（[STORE] open … mode=detail + [STORE] detail name=grid-demo-01）",
              bool(opens) and any("[STORE] detail name=" in l for l in lines),
              (opens[-1].strip()[:100] if opens else "（没有 open 行）") + " ｜ "
              + pick(lines, "[STORE] detail name="))
        if detail_closed:
            # ★ v0.14.2：这条原来是"反证"——断言关闭按钮**在画布外**（dx+166=378 > 320）。
            #   R4d 修好之后按钮已夹进画布内，反证随之改成正向判据（缺陷已修的证明）。
            #   如实说明：关闭这次仍走"点面板外"那条分支（st_input.c 的
            #   `!inside(dx,dy,dw,dh)`），所以本条证明的是"按钮位置在画布内 + 关闭路径可命中"，
            #   **不**声称"点按钮本身能关"（那条由下一轮补）。
            bx = det_btn_x(fw, det[0])
            check("R6d 修复后：最小尺寸下详情面板「关闭」按钮已在画布内（x=%d..%d <= %d）且关闭命中"
                  % (bx, bx + 104, fw),
                  any("[STORE] click" in l and "hit=detail-close" in l for l in lines)
                  and bx + 104 <= fw,
                  pick(lines, "hit=detail-close"))
        else:
            unverified("R6d 详情面板关闭路径", "宿主没能点掉详情面板（后续截图的列表态可能是面板态）")

        # ---------------------------------------------------------------- R7 搜索框可输入（任务文件）
        t_kw = [t for t in tl if t["cmd"] == "kwfocus"]
        t_type = [t for t in tl if t["cmd"] == "type"]
        t_key = [t for t in tl if t["cmd"] == "key"]
        focus_lines_ = [l for l in lines if "[STORE] kw focus=1" in l]
        check("R7a 任务文件 kwfocus -> [STORE] task line=%s cmd=kwfocus + [STORE] kw focus=1"
              % (t_kw[-1]["n"] if t_kw else "-"),
              bool(t_kw) and bool(focus_lines_),
              (t_kw[-1]["line"].strip()[:80] if t_kw else "（没有 kwfocus 任务行）") + " ｜ "
              + (focus_lines_[-1].strip()[:60] if focus_lines_ else "（没有 kw focus=1）"))
        ttype = [l for l in lines if "[STORE] task type " in l]
        ok_type = any(("kw=%s" % KEYWORD) in l and "chars=%d" % len(KEYWORD) in l for l in ttype)
        check("R7b type %s -> [STORE] task type chars=%d ok=%d kw=%s caret=%d"
              % (KEYWORD, len(KEYWORD), len(KEYWORD), KEYWORD, len(KEYWORD)),
              bool(t_type) and ok_type, ttype[-1].strip()[:120] if ttype else "（没有 task type 行）")
        srh = [l for l in lines if "[STORE] search kw=%s " % KEYWORD in l]
        ok_srh = False
        hh = -1
        if srh:
            m = re.search(r"hits=(\d+)", srh[-1])
            hh = int(m.group(1)) if m else -1
            ok_srh = ("skip=0" in srh[-1] and hh >= 1)
        check("R7c [STORE] search kw=%s hits>=1 shown=… skip=0（搜索真的跑到 vpm 并回填）" % KEYWORD,
              ok_srh and ok_search, srh[-1].strip()[:130] if srh else "（没有 [STORE] search 行）")
        if min_idx < 0:
            check("R7d 搜索取证发生在**缩到下限之后**（行号顺序）", False, "没有到达下限的 resize 行")
        else:
            after = [t for t in tl if t["cmd"] in ("kwfocus", "type") and t["i"] > min_idx]
            check("R7d 搜索取证在下限尺寸之后：task line=%s(kwfocus) 的行号 %s > 缩到下限那条 resize 的行号 %d"
                  % (t_kw[-1]["n"] if t_kw else "-", (t_kw[-1]["i"] if t_kw else "-"), min_idx),
                  bool(t_kw) and bool(after),
                  "kwfocus@%s / 最小 resize@%d / type@%s（若为 FAIL：把 write_task_file 的 wait 240000 调大）"
                  % ((t_kw[-1]["i"] if t_kw else "-"), min_idx, (t_type[-1]["i"] if t_type else "-")))

        # ---------------------------------------------------------------- R8 反向对照（再往小拉）
        rej_min = [r for r in rej_wm if "reason=min" in r["line"]]
        check("R8a 再往小拉 -> [WM] resize reject … reason=min（wm 的下限真的挡住了）", bool(rej_min),
              rej_min[-1]["line"].strip()[:120] if rej_min else
              (rej_wm[-1]["line"].strip()[:120] if rej_wm else "（一条 [WM] resize reject 都没有）"))
        under_st = [r for r in rs if r["w"] < TW - 2 or r["h"] < TH - 2]
        check("R8b 商店侧：没有任何 [STORE] resize 缩过下限（w<%d 或 h<%d）" % (TW, TH),
              not under_st, "%d 条：%s" % (len(under_st), [r["line"].strip()[:80] for r in under_st[:3]]))
        under_wl = [w for w in wl if w["w"] < TW or w["h"] < TH]
        check("R8c 内核侧：没有任何 [WL64] surface resize to= 低于 %dx%d（wm 先夹再调 35 号）" % (TW, TH),
              bool(wl) and not under_wl,
              "%d 条：%s" % (len(under_wl), [w["line"].strip()[:90] for w in under_wl[:2]]))
        bans = [fb for fb in R.FORBIDDEN if fb in data]
        check("R8d 反向对照里不得出现 %s（无 PANIC / TRIPLE FAULT / [STORE] FAILED）" % "/".join(R.FORBIDDEN),
              not bans, "命中：%s" % (bans,) if bans else "0 命中（%d 行日志）" % len(lines))
        if shot["s2"] and os.path.isfile(shot["s2"]) and ptr_known:
            sw, sh_, pxs = read_ppm(shot["s2"])
            hits, run, smp = ring_scan(pxs, sw, sh_, fx, fy, fw, fh, RING_BAND, cl_pal)
            ok8, why8 = ring_verdict(hits, run)
            check("R8e 反向对照之后仍然没有越界绘制（S2 环带走同一个 ring_verdict），窗口仍是 %dx%d"
                  % (fw, fh), ok8 and (fw, fh) == (TW, TH),
                  "%s；样本=%s；窗口 %s" % (why8, smp[:3], rect_str(rect)))
        else:
            unverified("R8e 反向对照后的像素复检（S2 环带）", "没有 S2 截图或光标位置不确定")

        # ---------------------------------------------------------------- R9 运行时常量同步
        grids = [l for l in lines if "[STORE] grid " in l]
        g_after = [(i, l) for i, l in enumerate(lines)
                   if "[STORE] grid " in l and (min_idx < 0 or i > min_idx)]
        ok_g = False
        if g_after:
            g = g_after[-1][1]
            ok_g = ("cols=%d" % R.st_cols(fw, c)) in g and ("rows=%d" % rows_now) in g \
                and ("card=%dx%d" % (c["ST_CARD_W"], c["ST_CARD_H"])) in g \
                and ("gap=%d" % c["ST_GAP"]) in g
        check("R9a 下限尺寸后重打的 [STORE] grid 与运行时几何一致（cols=%d rows=%d card=%dx%d gap=%d）"
              % (R.st_cols(fw, c), rows_now, c["ST_CARD_W"], c["ST_CARD_H"], c["ST_GAP"]),
              ok_g, g_after[-1][1].strip()[:130] if g_after
              else (grids[-1].strip()[:130] if grids else "（没有 grid 行）"))
        bad_rs = []
        for r in rs:
            exp_cols = R.st_cols(r["w"], c)
            exp_rows = R.rows_vis(r["h"], c)
            if (r["cols"] != exp_cols or r["cards"] != exp_cols * exp_rows
                    or not (0 < r["px"] <= c["ST_CAP_PX"]) or r["px"] != r["w"] * r["h"]):
                bad_rs.append(r["line"].strip()[:90])
        check("R9b 每条 [STORE] resize：cols==st_cols(w)、cards==cols*rows、0<px==w*h<=%d" % c["ST_CAP_PX"],
              bool(rs) and not bad_rs, "%d 条不合规：%s" % (len(bad_rs), bad_rs[:3]))

        # ---------------------------------------------------------------- R10 附加观察（不在任务书 7 控件清单里）
        # ★ v0.14.2：条目步距/高度按侧栏可用高夹取（318×214 -> 22/18；900×560 -> 仍 40/36）
        navs = [("nav%d" % i, (c["ST_NAV_X"], c["ST_NAV_Y"] + i * nav_step(fh, c),
                               c["ST_NAV_W"], nav_h(fh, c))) for i in range(c["ST_CATS"])]
        nav_out = [(n, rect_str(r)) for (n, r) in navs
                   if r[1] + r[3] > lay["side"][1] + lay["side"][3]]
        check("R10a 侧栏 %d 个分类条目都落在侧栏内（侧栏 %s）" % (c["ST_CATS"], rect_str(lay["side"])),
              not nav_out, "越出侧栏下缘 %d 的条目：%s（st.h:182-186 的 ST_NAV_Y/STEP 是常量，"
              "窗口矮到 240 时 6 条放不下）" % (lay["side"][1] + lay["side"][3], nav_out))
        if shot["s1"] and os.path.isfile(shot["s1"]):
            sw, sh_, pxs = read_ppm(shot["s1"])
            x0 = fx + det[0] + det[2] + 1
            h_det, r_det, sm_det = scan_rect(pxs, sw, sh_, x0, fy + det[1] + 70,
                                             fx + fw - 2, fy + det[1] + 86, cl_text)
            check("R10b 详情面板正文不越出面板右缘（面板 %s；扫描 x=%d..%d, y=%d..%d）"
                  % (rect_str(det), det[0] + det[2] + 1, fw - 2, det[1] + 70, det[1] + 86),
                  h_det == 0, "面板右缘之外命中 %d px（样本 %s；st_ui.c:459 用 st_text（无 maxw 裁剪）"
                  "画在 dx+84=%d）" % (h_det, sm_det[:3], det[0] + 84))
        else:
            unverified("R10b 详情面板正文越界（像素）", "没有 S1 截图")

        # ---------------------------------------------------------------- 收尾
        if FAIL:
            print("\n---- 失败：串口日志 %s（最后 60 行）----" % serial)
            for line in lines[-60:]:
                print("   | " + line[:220])
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        return 0 if not FAIL else 1
    finally:
        R.stop_vm(proc, mon)
        if KEEP:
            print("（临时目录保留：%s；串口日志：%s）" % (tmp, serial))
        else:
            shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    rc = main()
    total = PASS + FAIL
    print("\nstore_min64_test: %d/%d PASS%s"
          % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
    if UNVERIFIED:
        print("UNVERIFIED（没拿到证据，既不算 PASS 也不算 FAIL）：")
        for u in UNVERIFIED:
            print("  - " + u)
    print("txt: %d/%d PASS%s"
          % (PASS, total, ("，UNVERIFIED %d" % UNVERIFIED_N) if UNVERIFIED_N else ""))
    sys.exit(rc)
