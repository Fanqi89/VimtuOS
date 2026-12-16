#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/recycle_virt_ev.py - 回收站「虚拟桌面项」的 ring-3 通道（自有 int 0x80 号 54 recycle_virt）验收

被验对象（kernel/syscall64.cpp 的 case 54 + kernel/syscall64.h 的「回收站虚拟项 ABI（54）」段）：
  桌面图标里 kind 0..7 的内置项（我的电脑/回收站/终端/新建文件夹）被拖进回收站后进的是**虚拟项**集合
  g_recycle[]（kernel/desktopops64.cpp），持久化在 config 键 `ui.desktop.icons` 的 "|" 之后那半串。
  本批把这张表通过自有 ABI 54 暴露给 ring-3：
      op=0 list(out_va, cap)  -> >=0 = 总条数 n（写 min(n,cap) 个字节，每字节 = kind 0..7，回收站行序）
      op=1 restore(kind)      -> 0 / -ENOENT(-2) / -EINVAL(-22)
      op=2 delete(kind)       -> 0 / -ENOENT(-2) / -EINVAL(-22)
      其它 op                 -> -EINVAL(-22)
  打点（格式冻结，本脚本按它 grep）：
      [RV64] list n=<n> cap=<cap> kinds=<k0,k1,...|->
      [RV64] restore kind=<k> rc=<0|-2>
      [RV64] delete kind=<k> rc=<0|-2>
      [SYSCALL] deny nr=54 arg=<hex16>            （syscall64_deny64 走 dbg64_hex64：16 位大写、前导 0 补齐）
  成功路径还会带上 desktopops64 既有的内核窗口打点（一字不改）：
      [RECYCLE64] restore kind=<k> name=<中文名> n=<g_rec_n> desktop=<g_n>
      [RECYCLE64] delete done kind=<k> name=<中文名> n=<g_rec_n> permanent=1

探针（不在出厂镜像里，**由本脚本注入临时盘副本**）：
  user/apps/rvirtprobe.c -> build64/rvirtprobe（build64.sh 只产产物，不进系统卷、不进内核）。
  注入方式 = tests/sm_grid_expand_ev.py:508 的 VolumeEdit（tools/tcc_pack_win.py），只改临时盘副本的
  主分区（PART_MAIN_LBA=32584）：put("/bin/rvirtprobe", mode=0o755) —— 卷内落点由 vol_alias 映射到
  /usr/bin/rvirtprobe，内核 kPathAlias 记 /bin/x -> /usr/bin/x（新路径优先、失败回退旧路径）。
  启动路径：桌面 -> 开始菜单 1 = 终端（[APP] term opened）-> 敲 `run /bin/rvirtprobe <op> [kind]`
  （内核终端 cmd=run：带 argv -> term_run_redir64 -> proc64_start_elf64_argv64；探针 printf 走 write(1)
   -> 内核控制台 -> 串口按行原子，原样出现 `RV54 …` 行）。

===================== 拖的是「我的电脑(kind=0)」—— 第三十批（残影拖动）之后才拖得进 =====================
  历史（第二十八批留痕）：落点判定在 kernel/gui64.cpp 的 `desktopops64_is_recycle_hit64(mx, my)`，而命中扫描
  `desktopops64_hit64()` 按 g_items[] 下标从小到大；旧行为下拖动过程中 desktopops64_drag_group64
  **把被拖项搬到光标下**，于是松手时先命中的往往是被拖项自己（g_items 默认 [0 我的电脑, 1 回收站, 2 终端]：
  下标 0 < 1 的「我的电脑」先命中自己 -> is_recycle_hit64 返回 -1 -> drag_commit 回弹 snap to=24,24）。
  ★ 第三十批（残影拖动 GHOST64_DRAG = kernel/desktopops64.h 的 `#define GHOST64_DRAG 1`）：
    拖动中**本体留在原位不动**、残影跟光标、松手才提交 —— 松手时光标下是回收站图标（本体不在光标下），
    hit64 正常命中它 -> **kind=0 也能拖进回收站**。
  本脚本因此**重立拖拽段：拖 kind=0（我的电脑）**（第二十八批时拖的是 kind=2 终端）；
  通道判据（ABI 54 的 list/restore/delete + deny + 落盘 + 像素）**一条不删、门槛不动**，
  只把「被拖 kind」的期望值 2 -> 0（连带 我的电脑/终端 的中文名与集合串）。
  ★ 注意：GHOST64_DRAG 0（反向对照）时 kind=0 拖不进回收站 —— 本脚本的 --expect off（RVIRT64_CHANNEL 0）
    必须在 GHOST64_DRAG 1 的构建上跑（两批各自的反向对照互不叠加）。

===================== --expect on（RVIRT64_CHANNEL 1）的判据 ===================
  夹具  build64/rvirtprobe 注入临时盘副本的 /bin/rvirtprobe（mode 0755）
  B1-1  锁屏 -> 登录 -> 桌面（[GUI64] ready）；桌面 kinds = {0,1,2}（[DESK64] init items=3 set=0,1,2| recycle=0）
  B1-2  拖 kind=0（我的电脑）到回收站图标（(24,24) -> 回收站中心 (48,132)）：
          [DESK64] drag to recycle idx=<i> kind=0 target=<j>
          [RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1
  B1-3  双击回收站图标 -> 窗口（★ 第三十一批起窗口在 ring-3：/bin/recycle.elf；[RECYCLE64] 行格式与内核窗口
          逐字相同，另有 [APPREG64] appload exec=/bin/recycle.elf + [WL64] surface create … pos= + [DOCK64] ext-add）：
          [APP] recycle opened + [RECYCLE64] files why=open n=0 virt=1 vol=67
          [RECYCLE64] geom x= y= w= h= client=WxH row_h=26
          [RECYCLE64] row idx=0 x= y= w= h=
          [RECYCLE64] count n=1 desktop=2
  B1-4  **P1 像素判据**：recycle 窗口截图（settle + 连拍 3 帧取最大），在 row idx=0 矩形内
          数暗像素（monitor_ev.dark_pixels：max(r,g,b) < 200，逐点，夹进屏内）>= 40
  B1-5  终端：`run /bin/rvirtprobe list`
          RV54 list rc=1 n=1 kinds=0 + [RV64] list n=1 cap=8 kinds=0
  B1-6  `run /bin/rvirtprobe restore 0`
          RV54 restore kind=0 rc=0 + [RV64] restore kind=0 rc=0
          + [RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=3
          + 还原后桌面 kinds 必须回到 {0,1,2}（我的电脑 又回到桌面；重新解析 desk_items）
  B1-7  `run /bin/rvirtprobe list` -> RV54 list rc=0 n=0 kinds=- + [RV64] list n=0 cap=8 kinds=-
  B1-8  **P2 像素判据**（关掉并重开回收站窗口 -> 行没了）：
          ★ 第三十一批：窗口在 ring-3 —— Ctrl+Shift+W 只最小化内核 Window（gui64.cpp top_visible_win64），
          对 ring-3 surface 无效；每次双击桌面图标 = 新进程新窗口（不再「唤回旧窗」）。流程改为：
          点当前窗口标题栏关闭按钮 X（中心 = (x+w-16, y+12)；装饰框 X 点击带 [y+2, y+24)，与内核窗口同带）
          -> 串口 [DOCK64] run-del win= **且** [WL64] ctl id= … action=close … destroyed=1 证明窗口真被销毁
          -> 再双击桌面回收站图标 -> 新进程/新窗口：[RECYCLE64] files why=open n=0 virt=0、
             [RECYCLE64] geom（新进程可能换槽位；几何变了就按新 geom 重算行矩形）、
             [RECYCLE64] count n=0 desktop=3（还原后桌面回 3 项）、且**没有** row idx= 行
          -> 截图，按 P2-a / P2-b 两条判（口径见下面「P2 像素口径」）
  B1-9  `run /bin/rvirtprobe badop`   -> RV54 badop rc=-22   + [SYSCALL] deny nr=54 arg=…7  （op=7 -> -EINVAL）
  B1-10 `run /bin/rvirtprobe badkind` -> RV54 badkind rc=-22 + [SYSCALL] deny nr=54 arg=…C8（kind=200 -> -EINVAL）
  B1-11 第二次拖 kind=0（我的电脑）到回收站 -> [RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1
          （还原后 我的电脑 回到默认位置 24,24；desk_items 里没有更新的 item 行时，init 那次的位置就是对的）
  B1-12 终端：`list` -> RV54 list rc=1 n=1 kinds=0 + [RV64] list n=1 cap=8 kinds=0
          `delete 0` -> RV54 delete kind=0 rc=0 + [RV64] delete kind=0 rc=0
                        + [RECYCLE64] delete done kind=0 name=我的电脑 n=0 permanent=1
          `list` -> RV54 list rc=0 n=0 kinds=- + [RV64] list n=0 cap=8 kinds=-
  B1-13 配置落盘：串口出现 [CONF64] autosave ok keys=（改动后 3 s 延迟，上限 40 s）
  B1-14 **宿主机独立解析**（不经内核、不启 QEMU）：临时盘副本的 /store.a 与 /store.b 各按 VSTORE64 槽
          解析（64B 头 + CRC32），取**有效且世代号最大**的那个槽，断言
          cfg.ui.desktop.icons == "1,2|"
          （轨迹：拖 0 -> "1,2|0"；restore 0 追加回桌面 -> "1,2,0|"；再拖 0 -> "1,2|0"；delete 0 -> "1,2|"）
  B2-1  boot #2（同一块盘副本，新 QEMU / 新串口 / 新 monitor 端口）：
          [DESK64] init items=2 set=1,2| recycle=0；桌面 kinds 恰好 {1,2}，整份日志没有 kind=0 的桌面项
  B2-2  双击回收站：files why=open n=0 virt=0 + count n=0 desktop=2
  B2-3  终端 `run /bin/rvirtprobe list` -> RV54 list rc=0 n=0 kinds=- + [RV64] list n=0 cap=8 kinds=-
  两次开机都不得出现：PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=54（54 号不是 enosys 号）

===================== --expect off（单变量反向对照：RVIRT64_CHANNEL 0）=====================
  只改 syscall64.cpp 那一行开关（scratch/rvirt_line.py off）：case 54 直接 -ENOSYS(-38) + [SYSCALL] deny。
  （必须在 GHOST64_DRAG 1 的构建上跑：闸门是 RVIRT64_CHANNEL，不是残影拖动。）
  ★ 第三十一批：回收站窗口搬到 ring-3 后，**窗口读虚拟项也走 ABI 54** —— 通道被撤时 ring-3 窗口拿不到
    虚拟项（照实画「空」：virt=0、没有 row 行）。旧口径（内核窗口「照旧看得到虚拟行 + P1 像素 >= 40」）
    是内核窗口时代的语义；ring-3 现实下改成同一枚闸门的镜像判据（ABI 判据一条不删、门槛不动）：
    O1  boot #1 拖 kind=0（我的电脑）进回收站（[RECYCLE64] add … persisted=1 仍由内核打）+ 开回收站窗口：
          ring-3 窗口读不到虚拟项 -> files why=open n=0 virt=0、count n=0 desktop=0、**没有** row idx= 行；
          （★ 为什么 desktop=0 不是 2：`[RECYCLE64] count n=<virt> desktop=<g_n>` 是 ring-3 应用打的，
            desktop= 来自 ABI 54 op=3 desktop() —— 同一枚 RVIRT64_CHANNEL 闸门；通道撤掉时 g_n 拿不到，
            应用如实打 0、不假装 2。内核侧「桌面 2 项 / 虚拟项 1 条」由 O1 的 [RECYCLE64] add … desktop=2 persisted=1
            与 O7 的 [DESK64] init items=2 set=1,2|0 recycle=1 两条独立钉住；判据条数不变、门槛不动。）
          P1off 像素（负对照）：按 geom 算 row-0 矩形，行文字带（上半 12px）暗像素 < 40（没有行被画上屏）
    O2  `list`    -> RV54 list rc=-38 n=-38 kinds=- + [SYSCALL] deny nr=54 arg=…0；整份日志没有 [RV64] 行
    O3  `restore 0` -> RV54 restore kind=0 rc=-38 + deny arg=…1；且**没有** [RECYCLE64] restore kind=0 行
    O4  `badop`   -> RV54 badop rc=-38（通道关闭先于任何 op 校验）+ deny arg=…7
    O5  虚拟项仍在内核里、窗口没被关：没有 [RECYCLE64] row idx= 行、没有 [DOCK64] run-del win= 行
    O6  落盘：cfg.ui.desktop.icons == "1,2|0"（ring-3 的写从未发生；我的电脑 仍留在回收站里）
    O7  boot #2：init set=1,2|0 recycle=1（虚拟项跨重启存活的内核侧证据）；桌面 kinds 恰好 {1,2}；
          回收站窗口仍 files why=open n=0 virt=0 + count n=0 desktop=0（通道门控：跨重启仍不可见；见下「desktop=0」）
          `list` -> rc=-38；没有 [RV64] 行
    两次开机都不得出现：PANIC / TRIPLE FAULT / [SYSCALL] enosys nr=54

===================== P2 像素口径（如实写在这里，免得读脚本的人以为放水）=====================
  任务书要求 P2「同一 row-0 矩形里暗像素 < P1/3」。但重开后的**空**回收站会在同一块窗口里画空状态
  提示「回收站是空的。」（kernel/desktopops64.cpp:1812，起笔 y = client_y+46 = row.y+12，颜色
  text_dim(84,88,96) -> max(channel)=96 < 200，按 dark_pixels 的口径**也算暗像素**），它的墨迹与
  旧行矩形（y = client_y+34 .. +58）的下半截重叠 —— 「整块矩形 < P1/3」这条门会把「行确实没了」
  判红（残留的是空状态文字，不是那一行）。
  所以判据拆两条，四个数字全打出来：
    P2-a  行文字带 = 同一行矩形的**上半 12px**（y ∈ [row.y, row.y+12)）：行文字 name/tag 就画在这一带
          （row.y+2 起笔），空状态文字从 row.y+12 起笔 —— 要求 暗像素 < P1 同带 / 3（实测应为 0）；
    P2-b  同一行矩形**全高**暗像素 < P1 全高（少掉的正是那一行的墨迹，余下的是空状态提示）。
  P1 的 >= 40 门不变（on / off 两种模式同一口径）；行矩形 / 带矩形都在 check 的 detail 里打出来。

===================== 纪律（下一个接手的 agent 别改这些）=====================
  * 期望串照任务书/代码原样抄，一个字符都不改（中文名 / 大小写 / 空格）。
  * 日志一律 wait_log / wait_re 轮询，不用固定 sleep 去猜；settle_quiet 只用于截图前等日志安静（有界）。
  * 仓库里的 build64/sysdisk.img **只读**：先 copy 到临时目录、注入只打临时副本（绝不改共享产物）。
  * 结束（含异常）一定把 QEMU 杀掉（monitor_ev.Vm.close -> fs_tree_test.kill）。
  * 判据可诊断：每条 check 把命中的原始日志行 / 像素数字打出来。

复用（不另造一套）：
  tests/qemuhelp.py      : login_desktop / Monitor / read_log / wait_mark
  tests/monitor_ev.py    : Vm（临时盘副本 + monitor 端口重试 + wait_log + close->kill）/ settle_quiet /
                           shoot / dark_pixels（max(r,g,b) < 200 逐点口径）
  tests/explorer64_test.py: park_cursor / move_px / single_click_at / double_click（鼠标累加器模型）
  tests/dragdrop64_test.py: Mon（telnet 有界重连）/ wait_re
  tests/proc64_test.py   : find_qemu / q
  tests/deskfolder64_test.py: desk_items / goto_abs / desk_icon_hit / desk_drag_to / type_cmd / open_terminal
                           （逐行抄进来，保持本文件自足可读）
  tests/store64_test.py:262: parse_store_slot 的 64B 头解析口径（只抄解析逻辑，不调它的夹具读取）
  tools/tcc_pack_win.py  : VolumeEdit（注入探针，与 sm_grid_expand_ev 的注入同一条路）
  tools/vpm_pack_win.py  : vol_read（宿主机**独立**解析卷内 /store.a //store.b）

用法：py -3 tests/recycle_virt_ev.py [--expect on|off] [--keep] [--timeout SEC] [--qemu PATH]
退出码：0 = PASS；1 = FAIL（含缺 build64/rvirtprobe 这种"跑不了"）；2 = 环境问题（缺 QEMU / 缺 sysdisk.img）
"""
import argparse
import importlib.util
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import qemuhelp as qh              # noqa: E402  登录手势 / Monitor / read_log
import proc64_test as p64          # noqa: E402  find_qemu / q
import explorer64_test as ex       # noqa: E402  鼠标注入（累加器模型）
import dragdrop64_test as dd       # noqa: E402  Mon（telnet 有界重连）/ wait_re
import monitor_ev as mev           # noqa: E402  Vm / settle_quiet / shoot / dark_pixels

SYSDISK = os.path.join(ROOT, "build64", "sysdisk.img")
RVPROBE = os.path.join(ROOT, "build64", "rvirtprobe")
PROBE_GUEST_PATH = "/bin/rvirtprobe"

STORE_SLOT_BYTES = 16384
STORE_MAGIC = b"VSTORE64"
STORE_KEY = "cfg.ui.desktop.icons"

FORBIDDEN = ("PANIC", "TRIPLE FAULT")

# 行文字带的高度：rec_row_rect 的 y = client_y+34、空状态文字起笔 client_y+46 -> 上半 12px 干净
ROW_TEXT_BAND_H = 12


# ================================================================ 夹具：探针注入 / 宿主机回读
def inject_probe(disk_path):
    """把 build64/rvirtprobe 注入**临时盘副本**的主分区卷内 /bin/rvirtprobe（mode 0755）。

    与 tests/sm_grid_expand_ev.py:508 的 inject_store_lnk 同一条路：构建期同一个卷编辑器
    tools/tcc_pack_win.py 的 VolumeEdit，只改主分区那一段字节（PART_MAIN_LBA=32584）。
    卷内落点经 tools/vol_alias.py 映射：/bin/rvirtprobe -> /usr/bin/rvirtprobe（内核 kPathAlias 认）。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "tccpack", os.path.join(ROOT, "tools", "tcc_pack_win.py"))
        TP = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(TP)

        base = MS.PART_MAIN_LBA * MS.SECTOR
        with open(disk_path, "rb") as f:
            disk = f.read()
        vol = disk[base:]
        if vol[0:8] != b"VIMTUFS2":
            print("[rvirt] 注入失败：主分区不是 VIMTUFS2（magic=%r）" % vol[0:8])
            return False
        total = int.from_bytes(vol[20:24], "little")
        ed = TP.VolumeEdit(total)
        ed.load(vol)
        with open(RVPROBE, "rb") as f:
            data = f.read()
        ed.put(PROBE_GUEST_PATH, data, mode=0o755)
        out = ed.finish()
        if len(out) != len(vol):
            print("[rvirt] 注入失败：卷长度变了 %d -> %d" % (len(vol), len(out)))
            return False
        with open(disk_path, "wb") as f:
            f.write(disk[:base] + bytes(out) + disk[base + len(vol):])
        print("[rvirt] 已注入 %s（%d B，mode=0o755；落点 /usr/bin/rvirtprobe，只改临时盘副本）"
              % (PROBE_GUEST_PATH, len(data)))
        return True
    except Exception as e:                                          # noqa: BLE001
        print("[rvirt] 注入失败：%s" % e)
        return False


def host_read_vol(img, path):
    """宿主机用**独立解析器**把卷内文件读回（tools/vpm_pack_win.py 的 vol_read）。

    为什么不用内核日志当"盘上证据"：那是自己验证自己。这里直接解析镜像主分区，按 VIMTUFS2 的块链
    把文件字节读出来 —— 只有它变了才算真落盘。照 tests/explorer_text_ring3_ev.py:477。
    """
    try:
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import make_shellvol as MS                                   # noqa: E402
        spec = importlib.util.spec_from_file_location(
            "vpw", os.path.join(ROOT, "tools", "vpm_pack_win.py"))
        vpw = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(vpw)
        with open(img, "rb") as f:
            disk = f.read()
        vol = disk[MS.PART_MAIN_LBA * MS.SECTOR:]
        return vpw.vol_read(vol, path)
    except Exception as e:                                          # noqa: BLE001
        print("[rvirt] 宿主机回读失败（%s）：%s" % (path, e))
        return None


def _crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def parse_store_slot(b):
    """解析一个 VSTORE64 槽镜像（偏移口径照 tests/store64_test.py:262，与 kernel/store64.cpp 一一对应）。

    头 64B：[0,8) magic "VSTORE64"、+8 u32 ver、+12 u32 flags、+16 u64 generation、
    +24 u32 payload_len、+28 u32 payload_crc（crc32 of [64, 64+plen)）、+32 u32 header_crc
    （crc32 of [0,32)）、+36 u32 kv count；记录从 +64：u8 klen、u8 vlen、key、value。
    """
    if b is None:
        return {"ok": False, "why": "文件不存在"}
    if len(b) != STORE_SLOT_BYTES:
        return {"ok": False, "why": "size=%d" % len(b)}
    magic = b[0:8]
    ver = struct.unpack_from("<I", b, 8)[0]
    gen = struct.unpack_from("<Q", b, 16)[0]
    plen = struct.unpack_from("<I", b, 24)[0]
    pcrc = struct.unpack_from("<I", b, 28)[0]
    hcrc = struct.unpack_from("<I", b, 32)[0]
    count = struct.unpack_from("<I", b, 36)[0]
    header_ok = (hcrc == _crc32(b[0:32]))
    payload_ok = (plen <= STORE_SLOT_BYTES - 64) and (pcrc == _crc32(b[64:64 + plen]))
    kv = {}
    off, end = 64, 64 + plen
    while off + 2 <= end:
        kl, vl = b[off], b[off + 1]
        off += 2
        k = b[off:off + kl].decode("ascii", "replace")
        off += kl
        v = b[off:off + vl].decode("utf-8", "replace")
        off += vl
        kv[k] = v
    return {"ok": (magic == STORE_MAGIC and ver == 1 and header_ok and payload_ok
                   and count == len(kv)),
            "magic": magic, "ver": ver, "gen": gen, "plen": plen, "count": count,
            "header_ok": header_ok, "payload_ok": payload_ok, "kv": kv}


def read_store_latest(img):
    """读 /store.a 与 /store.b，取**有效且世代号最大**的那个槽。返回 (best|None, {path: 字节数|None})。"""
    sizes, cands = {}, []
    for name in ("/store.a", "/store.b"):
        blob = host_read_vol(img, name)
        sizes[name] = None if blob is None else len(blob)
        s = parse_store_slot(blob)
        s["path"] = name
        if s.get("ok"):
            cands.append(s)
    if not cands:
        return None, sizes
    return max(cands, key=lambda s: s["gen"]), sizes


# ================================================================ 桌面 / 鼠标 / 键盘（照 tests/deskfolder64_test.py）
def desk_items(vm):
    """串口里最后一次已知的桌面项表：name -> (idx, kind, x, y, glyph)。"""
    out = {}
    for m in re.finditer(r"\[DESK64\] item idx=(\d+) kind=(\d+) name=(\S+) x=(\d+) y=(\d+) "
                         r"w=\d+ h=\d+(?: glyph=(\d+))?", vm.log()):
        out[m.group(3)] = (int(m.group(1)), int(m.group(2)), int(m.group(4)), int(m.group(5)),
                           int(m.group(6)) if m.group(6) else -1)
    return out


def goto_abs(mon, x, y):
    """绝对定位（先归零再走过去）—— 照 deskfolder64_test.goto_abs（park 90 次，> 屏宽 1280）。"""
    ex.park_cursor(mon, times=90)
    if x > 0:
        ex.move_px(mon, 0, +1, x)
    if y > 0:
        ex.move_px(mon, 1, +1, y)


def desk_icon_hit(vm, mon, item, tries=6):
    """把光标锁到某个桌面图标上（闭环：看 [UI] desktop icon select kind= 回执）。
    item = (idx, kind, x, y, glyph)；返回 True = 光标此刻确实压在那一项上。"""
    bx, by = item[2] + 24, item[3] + 24
    for i in range(tries):
        ox, oy = (0, -9, 9, -18, 18, 0)[i % 6], (0, 5, -5, 0, 0, -9)[i % 6]
        goto_abs(mon, bx + ox, by + oy)
        n = len(vm.log())
        ex.single_click_at(mon)
        sel = re.findall(r"\[UI\] desktop icon select kind=(\d+)", vm.log()[n:])
        if sel and int(sel[-1]) == item[1]:
            return True
    return False


def desk_drag_to(vm, mon, item, dst, tries=6):
    """把桌面图标 item 拖到 dst=(x,y)（先闭环锁定图标，再按 -> 分轴移动 -> 松）。"""
    if not desk_icon_hit(vm, mon, item, tries):
        return False
    n = len(vm.log())
    mon.send("mouse_button 1", wait=0.45)                 # 按下（此时光标就在图标上）
    dx = dst[0] - (item[2] + 24)
    dy = dst[1] - (item[3] + 24)
    if dx:
        ex.move_px(mon, 0, 1 if dx > 0 else -1, abs(dx))
    if dy:
        ex.move_px(mon, 1, 1 if dy > 0 else -1, abs(dy))
    time.sleep(0.6)
    mon.send("mouse_button 0", wait=1.0)                  # 松手
    return True


def type_cmd(mon, text, per_key=0.12):
    """把一行命令敲进终端窗口 + 回车（只支持本脚本用到的字符：小写字母/数字/空格/斜杠/点/横线）。

    ★ 坑（照 deskfolder64_test）：QEMU 的 `sendkey D` 不认大写 -> 大写必须显式映射成 `shift-<小写>`。
    """
    names = {" ": "spc", "/": "slash", ".": "dot", "-": "minus", "_": "shift-minus",
             ">": "shift-dot", "<": "shift-comma", "=": "equal", ":": "shift-semicolon"}
    for ch in text:
        if ch in names:
            mon.key(names[ch], wait=per_key)
        elif ch.isdigit():
            mon.key(ch, wait=per_key)
        elif ch.isalpha():
            mon.key(ch if ch.islower() else ("shift-" + ch.lower()), wait=per_key)
        else:
            raise ValueError("sendkey 不支持该字符：%r" % ch)
    mon.key("ret", wait=per_key + 0.25)


def open_terminal(vm, mon, timeout=25):
    """开始菜单数字快捷键 1 = 终端（startmenu64 的 kDigitApp[0] = APP_ID_TERM），带 3 次重试。"""
    for _ in range(3):
        since = len(vm.log())
        mon.key("meta_l", wait=1.0)
        mon.key("1", wait=2.5)
        if vm.wait_log("[APP] term opened", max(6, timeout // 3), since) \
                or vm.wait_log("[TERM] ready", 2, since):
            return True
    return False


def minimize_all(vm, mon, tries=6):
    """Ctrl+Shift+W 循环最小化（与 deskfolder64_test 阶段 4 同一写法：按 6 次，数热键打点）。

    注意：gui64 的 Ctrl+Shift+W 无论有没有可见窗口都会打 `[UI] hotkey ctrl+shift+w minimize`
    （gui64.cpp:4619），所以这里的循环只在"这个键被丢了"时提前退出，按满 6 次是无害的。
    返回本段里 `[UI] hotkey ctrl+shift+w minimize` 的条数（>=1 说明键真的落地了）。
    """
    since = len(vm.log())
    for _ in range(tries):
        mon.key("ctrl-shift-w", wait=0.9)
        time.sleep(0.5)
        if not re.search(r"\[UI\] hotkey ctrl\+shift\+w minimize", vm.log()[since:]):
            break
    return len(re.findall(r"\[UI\] hotkey ctrl\+shift\+w minimize", vm.log()[since:]))


# ================================================================ 回收站窗口 / 像素 / 探针
def row_band(rect):
    """行文字带 = 行矩形的上半 ROW_TEXT_BAND_H 像素（行文字画在这里，空状态提示从 row.y+12 起笔）。"""
    return (rect[0], rect[1], rect[2], max(1, min(ROW_TEXT_BAND_H, rect[3])))


def row0_rect_from_geom(geom):
    """从窗口几何算第 0 行矩形（屏幕绝对坐标）—— 两边同一把尺子：
    kernel/desktopops64.cpp rec_row_rect = (client_x+8, client_y+34, client_w-16, 24)，client=(x+1, y+25, w-2, h-26)；
    user/apps/recycle.c rc_row_rect 逐式相同（client (1,25) + surface 原点 = [WL64] surface create 的 pos）。"""
    gx, gy, gw, gh = geom
    return (gx + 9, gy + 59, gw - 18, 24)


def pixel_dark(vm, mon, tmp, tag, rect, count=3, gap=1.0):
    """settle（有界）-> 连拍 count 帧 -> 返回 (最佳暗像素数, 该帧路径, [(帧名, 值), ...])。

    统计口径 = monitor_ev.dark_pixels（max(r,g,b) < 200，逐点，矩形自动夹进屏内）。
    连拍取最大：界面 1 fps 下抓到"重绘中间帧"是常态（monitor_ev.shoot 同一口径）。
    """
    if rect is None:
        return -1, "", []
    mev.settle_quiet(vm, quiet=1.2, timeout=6.0, extra=0.8)
    shots = mev.shoot(vm, mon, tmp, tag, count=count, gap=gap)
    vals = []
    for p in shots:
        vals.append((os.path.basename(p),
                     mev.dark_pixels(p, rect[0], rect[1], rect[0] + rect[2], rect[1] + rect[3])))
    if not vals:
        return -1, "", []
    best_i = max(range(len(vals)), key=lambda i: vals[i][1])
    return vals[best_i][1], shots[best_i], vals


def close_recycle_by_x(vm, mon, geom, tries=2, wl_ctl=False):
    """点回收站窗口标题栏的关闭按钮（X）把它真的销毁。

    几何（gui64.cpp: BORDER=1、BTN_W=30、TITLE_H=24；**ring-3 surface 的装饰框用同一把尺子**：
        标题栏按钮点击带 [y+2, y+24)、bx = x + w - 1 - 90、b=(mx-bx)/30、b==2 关窗）：
        -> 关闭按钮中心 = (x + w - 16, y + 12)（y+13 也在带内；ring-3 合成器画/判的装饰框同带）
    成功判据：
      * 内核窗口（builtin:recycle）：`[DOCK64] run-del win=`（gui64_destroy_window -> dock64_on_window_close64）；
      * ring-3 窗口（/bin/recycle.elf，第三十一批）：**同时**有 `[DOCK64] run-del win=` 与
        `[WL64] ctl id=… action=close … destroyed=1`（wl64_surface_ctl64 + dock ext-del）；
        wl_ctl=True 时等后者也出现（第二段判据由调用方再断言）。
    """
    gx, gy, gw, gh = geom
    cx, cy = gx + gw - 16, gy + 12
    for _ in range(tries):
        since = len(vm.log())
        goto_abs(mon, cx, cy)
        ex.single_click_at(mon)
        if vm.wait_log("[DOCK64] run-del win=", 4, since):
            if wl_ctl:
                vm.wait_log("[WL64] ctl id=", 4, since)
            return True
        time.sleep(0.6)
    return False


def probe_run(vm, mon, args, rx, timeout=30, per_key=0.12):
    """在终端里敲 `run /bin/rvirtprobe <args>`，等命令收尾后在本段日志里找 rx。

    收尾标志 = `[TERM] run redir path=/bin/rvirtprobe`（term_run_redir64 在子进程退出后打的那一行，
    见 kernel/terminal64.cpp:4651 —— 它出现 = 终端又空闲了，可以敲下一条）。
    返回 dict：m（rx 的 Match 或 None）/ argv（[TERM] run argv 原始行，诊断"键被吞掉"）/
              done（本段有没有 RV54 done=0）/ finished（等到收尾行了吗）/ seg / since（敲之前的位置）。
    """
    since = len(vm.log())
    type_cmd(mon, "run /bin/rvirtprobe " + args, per_key=per_key)
    finished = vm.wait_log("[TERM] run redir path=/bin/rvirtprobe", timeout, since)
    seg = vm.log()[since:]
    m = re.search(rx, seg)
    ma = re.search(r"\[TERM\] run argv path=/bin/rvirtprobe[^\r\n]*", seg)
    return {"m": m, "argv": ma.group(0) if ma else "", "done": ("RV54 done=0" in seg),
            "finished": finished, "seg": seg, "since": since}


def probe_detail(r):
    """一条探针 check 的诊断串：命中行 / argv 打点 / 是否收尾。"""
    hit = r["m"].group(0) if r["m"] is not None else "（没找到期望行）"
    return "命中=%s；%s；完成行=%s；RV54 done=0=%s" % (
        hit, r["argv"] if r["argv"] else "（没有 [TERM] run argv 行）", r["finished"], r["done"])


def last_deny(seg):
    hits = re.findall(r"\[SYSCALL\] deny nr=54[^\r\n]*", seg)
    return hits[-1] if hits else "（没有 [SYSCALL] deny nr=54 行）"


def boot_vm(qemu, disk, serial, name, timeout):
    """起 QEMU（临时盘副本）+ 登录手势 + 等桌面。返回 (vm, mon, 登录手势, ready)。"""
    vm = mev.Vm(qemu, disk, serial, name)
    try:
        mon = dd.Mon(vm.port)
        login_ok = qh.login_desktop(mon, vm.log, vm.proc, timeout=min(timeout, 240))
        ready = vm.wait_log("[GUI64] ready", timeout)
    except Exception:
        vm.close()
        raise
    return vm, mon, login_ok, ready


def host_load_pct():
    """宿主机 CPU 负载百分比（仅报告，不参与任何判据）。拿不到就回 '?'。"""
    try:
        out = subprocess.run(
            ["powershell", "-NoProfile", "-Command",
             "(Get-CimInstance Win32_Processor | Measure-Object -Property LoadPercentage -Average).Average"],
            capture_output=True, text=True, timeout=20)
        lines = [l.strip() for l in (out.stdout or "").splitlines() if l.strip()]
        return lines[-1] if lines else "?"
    except Exception:                                               # noqa: BLE001
        return "?"


# ================================================================ main
def main():
    ap = argparse.ArgumentParser(description="回收站虚拟项的 ring-3 通道（自有 ABI 54 recycle_virt）验收")
    ap.add_argument("--expect", choices=("on", "off"), default="on",
                    help="on = 通道在（kernel/syscall64.cpp 的 RVIRT64_CHANNEL 1）；"
                         "off = 单变量反向对照（RVIRT64_CHANNEL 0）")
    ap.add_argument("--keep", action="store_true", help="保留临时目录（磁盘副本 + 串口日志 + 截图）")
    ap.add_argument("--timeout", type=int, default=300, help="每次启动等桌面就绪的上限（秒，默认 300）")
    ap.add_argument("--qemu", default=None, help="qemu-system-x86_64 路径（默认自动找）")
    args = ap.parse_args()
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:                                           # noqa: BLE001
            pass

    print("=== recycle_virt_ev：回收站虚拟项（ui.desktop.icons）的 ring-3 通道验收（--expect %s）==="
          % args.expect)
    print("[rvirt] 宿主机 LoadPercentage = %s（仅信息，不参与判据）" % host_load_pct())

    # ★ 缺探针 = 跑不了：清清楚说一句 + FAIL，绝不抛 traceback
    if not os.path.isfile(RVPROBE):
        print("[rvirt] 缺少探针产物：%s" % RVPROBE)
        print("[rvirt] 它由 `bash build64.sh` 产出（user/apps/rvirtprobe.c -> build64/rvirtprobe），"
              "不随出厂镜像交付 —— 本脚本会把它注入临时盘副本的 %s" % PROBE_GUEST_PATH)
        print("\n=== RESULT: FAIL ===  checks=0 ok=0 failed=0")
        return 1
    qemu = p64.find_qemu(args.qemu)
    if not qemu:
        sys.stderr.write("找不到 qemu-system-x86_64（用 --qemu 或环境变量 QEMU 指定）\n")
        return 2
    if not os.path.isfile(SYSDISK):
        sys.stderr.write("缺少构建产物：%s（先跑 bash build64.sh）\n" % SYSDISK)
        return 2

    print("[rvirt] 探针：%s（%d B）；系统盘：%s" % (RVPROBE, os.path.getsize(RVPROBE), SYSDISK))
    tmp = tempfile.mkdtemp(prefix="vimtu64_rvirt_")
    checks = []
    state = {"ok": True}

    def check(name, cond, detail=""):
        ok = bool(cond)
        state["ok"] = state["ok"] and ok
        checks.append((name, ok))
        print("  [%s] %s%s" % ("PASS" if ok else "FAIL", name, ("  " + str(detail)) if detail else ""))
        return ok

    def forbid(tag, log):
        for bad in FORBIDDEN:
            check("%s：不得出现 %s" % (tag, bad), bad not in log)
        check("%s：不得出现 [SYSCALL] enosys nr=54（54 号不是 enosys 号）" % tag,
              "[SYSCALL] enosys nr=54" not in log)

    vm = None
    try:
        disk = os.path.join(tmp, "disk.img")
        shutil.copyfile(SYSDISK, disk)              # ★ 副本：绝不写脏共享产物
        print("[rvirt] 系统盘副本：%s（%d B，从 %s 复制，只读产物不动）"
              % (disk, os.path.getsize(disk), SYSDISK))
        inj_ok = inject_probe(disk)
        check("夹具：build64/rvirtprobe 注入临时盘副本的 %s（mode 0755）" % PROBE_GUEST_PATH, inj_ok)
        if not inj_ok:
            raise RuntimeError("探针注入失败，后面所有判据都不成立")

        s1 = os.path.join(tmp, "serial1.log")
        s2 = os.path.join(tmp, "serial2.log")

        # ==================== 阶段 1：boot #1 -> 桌面 ====================
        print("=== 阶段 1：boot #1（临时盘副本）-> 锁屏 -> 登录 -> 桌面 ===")
        vm, mon, login_ok, ready = boot_vm(qemu, disk, s1, "Vimtu64-rvirt-1", args.timeout)
        check("boot1：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready,
              "登录手势=%s serial=%s" % (login_ok, s1))
        if not ready:
            raise RuntimeError("boot1 没进桌面（serial=%s）" % s1)
        m_init1 = dd.wait_re(vm, r"\[DESK64\] init items=(\d+) set=(\S+) recycle=(\d+)", 20)
        check("boot1：默认桌面集合（[DESK64] init items=3 set=0,1,2| recycle=0）",
              m_init1 is not None and m_init1.group(1) == "3" and m_init1.group(2) == "0,1,2|"
              and m_init1.group(3) == "0",
              m_init1.group(0) if m_init1 else "（缺行）")
        vm.wait_log("[DESK64] item idx=2 ", 15)                  # 默认 3 项的 item 行（idx 0..2）
        it = desk_items(vm)
        kinds1 = sorted(v[1] for v in it.values())
        check("boot1：桌面 kinds = {0,1,2}（我的电脑/回收站/终端）", kinds1 == [0, 1, 2],
              "items=%s" % {k: v[1] for k, v in it.items()})

        # ==================== 阶段 2：拖 kind=0（我的电脑）到回收站 ====================
        # ★ 第三十批（残影拖动 GHOST64_DRAG 1）起：拖动中本体留在原位 -> 松手时光标下是回收站图标，
        #   desktopops64_hit64 正常命中它 -> kind=0 也能拖进回收站（第二十八批时这里拖的是 kind=2 终端）。
        print("=== 阶段 2：拖桌面图标 kind=0（我的电脑）到回收站图标（kind=1）===")
        n_hot0 = minimize_all(vm, mon)                           # 保底清场（桌面项在屏幕左侧，不能被窗口盖住）
        it = desk_items(vm)
        rec = it.get("回收站")
        src2 = it.get("我的电脑")
        check("boot1：桌面有 我的电脑(kind=0) 与 回收站(kind=1)（终端(kind=2) 留在桌面不动）",
              src2 is not None and src2[1] == 0 and rec is not None and rec[1] == 1 and "终端" in it,
              "我的电脑=%s 回收站=%s（清场热键 %d 次）" % (src2, rec, n_hot0))
        mark_drag = len(vm.log())
        since = len(vm.log())
        dragged = False
        if src2 is not None and rec is not None:
            dragged = desk_drag_to(vm, mon, src2, (rec[2] + 24, rec[3] + 24))
        m_dr = dd.wait_re(vm, r"\[DESK64\] drag to recycle idx=\d+ kind=(\d+) target=\d+", 15, since) \
            if dragged else None
        check("boot1：拖拽命中回收站（[DESK64] drag to recycle … kind=0）",
              m_dr is not None and m_dr.group(1) == "0",
              m_dr.group(0) if m_dr else "（缺行；dragged=%s）" % dragged)
        m_add = dd.wait_re(vm, r"\[RECYCLE64\] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1", 15, since)
        check("boot1：我的电脑进回收站虚拟项（[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1）",
              m_add is not None, m_add.group(0) if m_add else "（缺行）")
        if m_dr is None or m_add is None:
            raise RuntimeError("阶段 2 失败：我的电脑没进回收站（serial=%s）" % s1)

        # ==================== 阶段 3：双击回收站 -> 窗口 + P1 像素 ====================
        print("=== 阶段 3：双击回收站图标 -> ring-3 窗口显示虚拟行（+ P1 像素判据）===")
        since = len(vm.log())
        opened_rec = False
        if rec is not None and desk_icon_hit(vm, mon, rec):
            ex.double_click(mon)
            opened_rec = vm.wait_log("[APP] recycle opened", 15, since)
        check("boot1：双击桌面回收站图标 -> 回收站窗口打开（[APP] recycle opened）", opened_rec)
        m_ap = dd.wait_re(vm, r"\[APPREG64\] appload exec=/bin/recycle\.elf pid=(\d+) kind=elf rc=0", 10, since)
        check("boot1：窗口由 ring-3 进程 /bin/recycle.elf 打开（[APPREG64] appload exec=/bin/recycle.elf … kind=elf rc=0）",
              m_ap is not None, m_ap.group(0) if m_ap else "（缺行）")
        if args.expect == "on":
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=1(?: vol=\d+)?", 20, since)
            check("boot1：窗口行来自虚拟项（[RECYCLE64] files why=open n=0 virt=1）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
        else:
            # ★ 第三十一批：ring-3 窗口读虚拟项走 ABI 54；通道被撤（RVIRT64_CHANNEL 0）时读不到 -> virt=0
            m_f = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=0(?: vol=\d+)?", 20, since)
            check("boot1[off]：ring-3 窗口读不到虚拟项（ABI 54 通道被撤 -> [RECYCLE64] files why=open n=0 virt=0）",
                  m_f is not None, m_f.group(0) if m_f else "（缺行）")
        m_g = dd.wait_re(vm, r"\[RECYCLE64\] geom x=(\d+) y=(\d+) w=(\d+) h=(\d+) client=\d+x\d+ row_h=\d+",
                         15, since)
        check("boot1：回收站窗口几何打点（[RECYCLE64] geom … row_h=）",
              m_g is not None, m_g.group(0) if m_g else "（缺行）")
        if args.expect == "on":
            m_r = dd.wait_re(vm, r"\[RECYCLE64\] row idx=0 x=(\d+) y=(\d+) w=(\d+) h=(\d+)", 15, since)
            check("boot1：虚拟行几何打点（[RECYCLE64] row idx=0 x= y= w= h=）",
                  m_r is not None, m_r.group(0) if m_r else "（缺行）")
            m_c = dd.wait_re(vm, r"\[RECYCLE64\] count n=1 desktop=2", 15, since)
            check("boot1：回收站计数（[RECYCLE64] count n=1 desktop=2）",
                  m_c is not None, m_c.group(0) if m_c else "（缺行）")
        else:
            m_r = None
            n_rows0 = len(re.findall(r"\[RECYCLE64\] row idx=", vm.log()[since:]))
            check("boot1[off]：通道关闭 -> 窗口里没有 [RECYCLE64] row idx= 行（虚拟项读不到、不假装有行）",
                  n_rows0 == 0, "row 行数=%d" % n_rows0)
            m_c = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=0", 15, since)
            check("boot1[off]：窗口计数 [RECYCLE64] count n=0 desktop=0（virt=0 读不到；g_n 走 ABI 54 op=3 也拿不到 -> 如实 0，不假装 2）",
                  m_c is not None, m_c.group(0) if m_c else "（缺行）")
        geom1 = tuple(int(m_g.group(i)) for i in (1, 2, 3, 4)) if m_g else None
        row_rect = tuple(int(m_r.group(i)) for i in (1, 2, 3, 4)) if m_r else None
        p1_full, p1_band, p1_path = -1, -1, ""
        if args.expect == "on":
            if row_rect is not None:
                band1 = row_band(row_rect)
                p1_full, p1_path, vals = pixel_dark(vm, mon, tmp, "p1", row_rect)
                p1_band = mev.dark_pixels(p1_path, band1[0], band1[1],
                                          band1[0] + band1[2], band1[1] + band1[3]) if p1_path else -1
                check("P1 像素判据：row-0 矩形内暗像素 >= 40（虚拟行真的画上屏）", p1_full >= 40,
                      "行矩形 x=%d y=%d w=%d h=%d；暗像素=%d（帧 %s：%s）；行文字带(上半 %dpx)=%d"
                      % (row_rect + (p1_full, os.path.basename(p1_path) if p1_path else "-", vals,
                                     ROW_TEXT_BAND_H, p1_band)))
            else:
                check("P1 像素判据：row-0 矩形内暗像素 >= 40（虚拟行真的画上屏）", False,
                      "（没有 [RECYCLE64] row idx=0 行，量不了）")
        else:
            # off（反向对照的像素负判据）：ring-3 窗口没有虚拟行 -> 按 geom 算 row-0 矩形，
            # 行文字带（上半 12px）必须没有字（暗像素 < 40）；空状态提示从 row.y+12 起笔，不落在这条带里。
            rect_off = row0_rect_from_geom(geom1) if geom1 else None
            vals = []
            if rect_off is not None:
                band_off = row_band(rect_off)
                p1_full, p1_path, vals = pixel_dark(vm, mon, tmp, "p1off", rect_off)
                p1_band = mev.dark_pixels(p1_path, band_off[0], band_off[1],
                                          band_off[0] + band_off[2], band_off[1] + band_off[3]) if p1_path else -1
            check("P1off 像素判据（负对照）：行文字带（上半 %dpx）暗像素 < 40 —— 窗口里没有虚拟行" % ROW_TEXT_BAND_H,
                  rect_off is not None and 0 <= p1_band < 40,
                  "行矩形=%s；带暗像素=%d；全高暗像素=%d（帧 %s：%s）"
                  % (rect_off, p1_band, p1_full, os.path.basename(p1_path) if p1_path else "-", vals))

        # ==================== 阶段 4/5：终端 + 探针 ====================
        print("=== 阶段 4：打开终端（开始菜单 1 = 终端）-> 敲 `run /bin/rvirtprobe …` ===")
        term_ok = open_terminal(vm, mon)
        check("boot1：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_ok)

        if args.expect == "on":
            # ---------- 4a. list：看到虚拟项 ----------
            if term_ok:
                r = probe_run(vm, mon, "list", r"RV54 list rc=1 n=1 kinds=0\b")
                check("boot1[on]：probe list -> RV54 list rc=1 n=1 kinds=0", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] list n=1 cap=8 kinds=0",
                      "[RV64] list n=1 cap=8 kinds=0" in r["seg"],
                      probe_detail(r))
                # ---------- 4b. restore 0（被拖进回收站的是 我的电脑 kind=0） ----------
                r = probe_run(vm, mon, "restore 0", r"RV54 restore kind=0 rc=0\b")
                check("boot1[on]：probe restore 0 -> RV54 restore kind=0 rc=0", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] restore kind=0 rc=0",
                      "[RV64] restore kind=0 rc=0" in r["seg"], probe_detail(r))
                check("boot1[on]：内核窗口打点 [RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=3",
                      "[RECYCLE64] restore kind=0 name=我的电脑 n=0 desktop=3" in r["seg"],
                      probe_detail(r))
                # 还原后桌面必须回到 {0,1,2}：我的电脑 回来了（重新解析桌面项表）
                it_r = desk_items(vm)
                kinds_r = sorted(v[1] for v in it_r.values())
                check("boot1[on]：还原后桌面 kinds 回到 {0,1,2}（我的电脑 又回到桌面）",
                      kinds_r == [0, 1, 2] and "我的电脑" in it_r,
                      "items=%s" % {k: v[1] for k, v in it_r.items()})
                # ---------- 4c. list：还原后为空 ----------
                r = probe_run(vm, mon, "list", r"RV54 list rc=0 n=0 kinds=-")
                check("boot1[on]：还原后 probe list -> RV54 list rc=0 n=0 kinds=-", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] list n=0 cap=8 kinds=-",
                      "[RV64] list n=0 cap=8 kinds=-" in r["seg"], probe_detail(r))

                # ---------- 4d. P2 像素判据：关掉并重开回收站窗口 ----------
                print("=== 阶段 5：P2 像素判据（关掉并重开回收站窗口 -> 虚拟行没了）===")
                n_hot = minimize_all(vm, mon)
                check("boot1[on]：最小化热键仍工作（[UI] hotkey ctrl+shift+w minimize 命中 %d 次）" % n_hot,
                      n_hot >= 1)
                time.sleep(0.5)
                rec = desk_items(vm).get("回收站")
                bg = len(vm.log())
                if rec is not None and geom1 is not None and row_rect is not None:
                    # ★ 第三十一批：窗口在 ring-3（/bin/recycle.elf）—— Ctrl+Shift+W 只最小化内核 Window
                    #   （gui64.cpp 的 top_visible_win64），对 ring-3 surface 无效；且每次双击桌面图标 =
                    #   新进程新窗口（不再 gui64_set_active 唤回旧窗）。所以：先按 geom1 点**当前那个窗口**
                    #   的标题栏 X 真销毁 -> 再双击桌面图标 -> 新进程/新窗口 -> 新的 files why=open n=0 virt=0。
                    #   销毁的独立见证两条都要： [DOCK64] run-del win=（dock 侧）+
                    #   [WL64] ctl id=… action=close … destroyed=1（wl64 侧）。
                    closed = close_recycle_by_x(vm, mon, geom1, wl_ctl=True)
                    wlctl = "[WL64] ctl id=" in vm.log()[bg:]
                    check("boot1[on]：点标题栏 X 关掉回收站窗口（[DOCK64] run-del win= + [WL64] ctl … destroyed=1）",
                          closed and wlctl,
                          "closed=%s wlctl=%s" % (closed, wlctl))
                    bg2 = len(vm.log())
                    reopen_ok = False
                    if closed and desk_icon_hit(vm, mon, rec):
                        ex.double_click(mon)
                        reopen_ok = vm.wait_log("[RECYCLE64] files why=open n=0 virt=0", 20, bg2)
                    check("boot1[on]：重开回收站窗口 -> 新的 [RECYCLE64] files why=open n=0 virt=0",
                          reopen_ok)
                    m_g2 = dd.wait_re(
                        vm, r"\[RECYCLE64\] geom x=(\d+) y=(\d+) w=(\d+) h=(\d+) client=\d+x\d+ row_h=\d+",
                        15, bg2)
                    geom2 = tuple(int(m_g2.group(i)) for i in (1, 2, 3, 4)) if m_g2 else None
                    check("boot1[on]：重开后的窗口几何（[RECYCLE64] geom …）", m_g2 is not None,
                          m_g2.group(0) if m_g2 else "（缺行）")
                    m_c2 = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=3", 15, bg2)
                    check("boot1[on]：重开后计数 [RECYCLE64] count n=0 desktop=3（还原后桌面回 3 项）",
                          m_c2 is not None, m_c2.group(0) if m_c2 else "（缺行）")
                    n_rows = len(re.findall(r"\[RECYCLE64\] row idx=", vm.log()[bg2:]))
                    check("boot1[on]：重开后没有 [RECYCLE64] row idx= 行（窗口里 0 行）",
                          n_rows == 0, "row 行数=%d" % n_rows)
                    # 量像素的矩形：优先沿用 P1 的 row-0 矩形；重开几何若变了就按新 geom 重算
                    # （rec_row_rect = client_x+8, client_y+34, client_w-16, 24；client=(x+1, y+25, w-2, h-26)）
                    rect2 = row_rect
                    rect_note = "沿用 P1 的 [RECYCLE64] row idx=0 矩形"
                    if geom1 is not None and geom2 is not None and geom2 != geom1:
                        gx, gy, gw, gh_ = geom2
                        rect2 = (gx + 1 + 8, gy + 25 + 34, (gw - 2) - 16, 24)
                        rect_note = "窗口几何变了 -> 按新 [RECYCLE64] geom 重算第 0 行矩形"
                    band2 = row_band(rect2)
                    p2_full, p2_path, vals2 = pixel_dark(vm, mon, tmp, "p2", rect2)
                    p2_band = mev.dark_pixels(p2_path, band2[0], band2[1],
                                              band2[0] + band2[2], band2[1] + band2[3]) if p2_path else -1
                    print("      P2 像素：%s；矩形 x=%d y=%d w=%d h=%d；全高暗像素=%d（帧 %s：%s）；行文字带=%d"
                          % ((rect_note,) + rect2 + (p2_full, os.path.basename(p2_path) if p2_path else "-",
                                                      vals2, p2_band)))
                    check("P2 像素判据：行文字带（同一行矩形上半 %dpx）暗像素 < P1 同带 / 3（行文字没了）"
                          % ROW_TEXT_BAND_H,
                          p1_band >= 40 and p2_band >= 0 and p2_band < p1_band / 3.0,
                          "P1带=%d P2带=%d（阈值 P1/3=%.1f）；P1全高=%d P2全高=%d；%s"
                          % (p1_band, p2_band, p1_band / 3.0, p1_full, p2_full, rect_note))
                    check("P2 像素判据：同一行矩形全高暗像素 < P1 全高（少掉的就是那一行；"
                          "余下墨迹是空状态提示「回收站是空的。」，从 row.y+%d 起笔）" % ROW_TEXT_BAND_H,
                          p1_full > 0 and 0 <= p2_full < p1_full,
                          "P1全高=%d P2全高=%d" % (p1_full, p2_full))
                else:
                    check("P2 像素判据：P1 的 geom/row 矩形可用", False,
                          "rec=%s geom1=%s row_rect=%s" % (rec, geom1, row_rect))

                # ---------- 4e. badop / badkind（参数校验） ----------
                # ★ P2 之后最上面的窗口是刚重开的回收站窗口（键盘焦点在它那儿）—— 先最小化清场、
                #   再开一个终端窗口，否则 keystroke 进了回收站窗口，探针根本没跑（实测：没有 [TERM] run argv 行）。
                minimize_all(vm, mon)
                time.sleep(0.4)
                term_b_ok = open_terminal(vm, mon)
                check("boot1[on]：P2 后再开终端（开始菜单 1 = 终端 -> [APP] term opened）", term_b_ok)
                r = probe_run(vm, mon, "badop", r"RV54 badop rc=-22\b")
                check("boot1[on]：probe badop -> RV54 badop rc=-22（op=7 -> -EINVAL）",
                      r["m"] is not None, probe_detail(r))
                check("boot1[on]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…7（op=7）",
                      re.search(r"\[SYSCALL\] deny nr=54 arg=0*7\b", r["seg"]) is not None,
                      last_deny(r["seg"]))
                r = probe_run(vm, mon, "badkind", r"RV54 badkind rc=-22\b")
                check("boot1[on]：probe badkind -> RV54 badkind rc=-22（restore kind=200 -> -EINVAL）",
                      r["m"] is not None, probe_detail(r))
                check("boot1[on]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…C8（kind=200 = 0xC8）",
                      re.search(r"\[SYSCALL\] deny nr=54 arg=0*[Cc]8\b", r["seg"]) is not None,
                      last_deny(r["seg"]))

            # ---------- 4f. 第二次拖 kind=0（我的电脑）到回收站 ----------
            print("=== 阶段 6：第二次拖桌面图标 kind=0（我的电脑）到回收站 ===")
            minimize_all(vm, mon)                    # 新开的回收站窗口在最上面，先清场（桌面图标才可见）
            time.sleep(0.5)
            it = desk_items(vm)
            my_item = it.get("我的电脑")
            rec = it.get("回收站")
            check("boot1[on]：还原后桌面有 我的电脑(kind=0) 与 回收站(kind=1)（终端(kind=2) 仍在）",
                  my_item is not None and my_item[1] == 0 and rec is not None and rec[1] == 1
                  and "终端" in it, "items=%s" % {k: v[1] for k, v in it.items()})
            since = len(vm.log())
            dragged2 = False
            if my_item is not None and rec is not None:
                dragged2 = desk_drag_to(vm, mon, my_item, (rec[2] + 24, rec[3] + 24))
            m_dr2 = dd.wait_re(vm, r"\[DESK64\] drag to recycle idx=\d+ kind=0 target=\d+", 15, since) \
                if dragged2 else None
            check("boot1[on]：第二次拖拽命中回收站（[DESK64] drag to recycle … kind=0）", m_dr2 is not None,
                  m_dr2.group(0) if m_dr2 else "（缺行；dragged=%s）" % dragged2)
            m_add2 = dd.wait_re(vm, r"\[RECYCLE64\] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1",
                                15, since)
            check("boot1[on]：第二次 我的电脑 进回收站虚拟项（[RECYCLE64] add kind=0 name=我的电脑 n=1 desktop=2 persisted=1）",
                  m_add2 is not None, m_add2.group(0) if m_add2 else "（缺行）")

            # ---------- 4g. list / delete 0 / list ----------
            print("=== 阶段 7：终端里 list -> delete 0 -> list（ring-3 永久删除虚拟项）===")
            term2_ok = open_terminal(vm, mon)
            check("boot1[on]：再开终端（开始菜单 1 = 终端 -> [APP] term opened）", term2_ok)
            mark_auto = mark_drag
            if term2_ok:
                r = probe_run(vm, mon, "list", r"RV54 list rc=1 n=1 kinds=0\b")
                check("boot1[on]：probe list -> RV54 list rc=1 n=1 kinds=0", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] list n=1 cap=8 kinds=0",
                      "[RV64] list n=1 cap=8 kinds=0" in r["seg"], probe_detail(r))
                r = probe_run(vm, mon, "delete 0", r"RV54 delete kind=0 rc=0\b")
                check("boot1[on]：probe delete 0 -> RV54 delete kind=0 rc=0", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] delete kind=0 rc=0",
                      "[RV64] delete kind=0 rc=0" in r["seg"], probe_detail(r))
                check("boot1[on]：内核窗口打点 [RECYCLE64] delete done kind=0 name=我的电脑 n=0 permanent=1",
                      "[RECYCLE64] delete done kind=0 name=我的电脑 n=0 permanent=1" in r["seg"],
                      probe_detail(r))
                mark_auto = len(vm.log())      # delete 的配置改动在 3 s 后落盘 -> 这条 mark 之后才会有 autosave
                r = probe_run(vm, mon, "list", r"RV54 list rc=0 n=0 kinds=-")
                check("boot1[on]：删除后 probe list -> RV54 list rc=0 n=0 kinds=-", r["m"] is not None,
                      probe_detail(r))
                check("boot1[on]：内核打点 [RV64] list n=0 cap=8 kinds=-",
                      "[RV64] list n=0 cap=8 kinds=-" in r["seg"], probe_detail(r))
            check("boot1[on]：配置自动落盘（[CONF64] autosave ok keys= …，改动后 3 s 延迟）",
                  vm.wait_log("[CONF64] autosave ok keys=", 40, mark_auto),
                  "mark=%d log=%d" % (mark_auto, len(vm.log())))

        else:
            # ==================== --expect off：单变量反向对照（RVIRT64_CHANNEL 0）====================
            if term_ok:
                r = probe_run(vm, mon, "list", r"RV54 list rc=-38 n=-38 kinds=-")
                check("boot1[off]：probe list -> RV54 list rc=-38 n=-38 kinds=-（通道被撤掉）",
                      r["m"] is not None, probe_detail(r))
                check("boot1[off]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…0（op=0）",
                      re.search(r"\[SYSCALL\] deny nr=54 arg=0+\b", r["seg"]) is not None,
                      last_deny(r["seg"]))
                check("boot1[off]：整份日志没有任何 [RV64] 行（通道关掉 -> 不打内核通道日志）",
                      "[RV64] " not in vm.log())
                r = probe_run(vm, mon, "restore 0", r"RV54 restore kind=0 rc=-38\b")
                check("boot1[off]：probe restore 0 -> RV54 restore kind=0 rc=-38（看不到也还原不了）",
                      r["m"] is not None, probe_detail(r))
                check("boot1[off]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…1（op=1）",
                      re.search(r"\[SYSCALL\] deny nr=54 arg=0*1\b", r["seg"]) is not None,
                      last_deny(r["seg"]))
                check("boot1[off]：没有 [RECYCLE64] restore kind=0 行（还原从未发生）",
                      "[RECYCLE64] restore kind=0" not in vm.log())
                r = probe_run(vm, mon, "badop", r"RV54 badop rc=-38\b")
                check("boot1[off]：probe badop -> RV54 badop rc=-38（通道关闭先于任何 op 校验）",
                      r["m"] is not None, probe_detail(r))
                check("boot1[off]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…7（op=7）",
                      re.search(r"\[SYSCALL\] deny nr=54 arg=0*7\b", r["seg"]) is not None,
                      last_deny(r["seg"]))
            # ★ 第三十一批：回收站窗口已搬到 ring-3 —— 窗口读虚拟项走 ABI 54，通道被撤（RVIRT64_CHANNEL 0）
            #   时窗口拿不到虚拟项（照实画「空」：没有 row 行）。「虚拟项仍在内核里」的独立证据：
            #   ① 阶段 2 内核已打 [RECYCLE64] add … persisted=1；② 落盘 cfg.ui.desktop.icons == '1,2|0'；
            #   ③ boot #2 的 [DESK64] init items=2 set=1,2|0 recycle=1。
            #   像素判据已在阶段 3 用 P1off（行文字带暗像素 < 40，负对照）钉住。
            check("boot1[off]：窗口里没有虚拟行可点（整份日志没有 [RECYCLE64] row idx= 行）",
                  "[RECYCLE64] row idx=" not in vm.log())
            check("boot1[off]：回收站窗口没被关掉（没有 [DOCK64] run-del win= 行）",
                  "[DOCK64] run-del win=" not in vm.log())
            check("boot1[off]：配置自动落盘（[CONF64] autosave ok keys= …，拖动后 3 s 延迟）",
                  vm.wait_log("[CONF64] autosave ok keys=", 40, mark_drag),
                  "mark=%d log=%d" % (mark_drag, len(vm.log())))

        # ==================== 阶段 8：杀掉 boot #1 + 宿主机独立解析 ====================
        log1 = vm.log()
        vm.close()
        vm = None
        forbid("boot1", log1)
        print("=== 阶段 8：宿主机独立解析临时盘副本的 /store.a //store.b（不经内核、不启 QEMU）===")
        best, sizes = read_store_latest(disk)
        check("宿主：/store.a //store.b 至少一个 VSTORE64 槽有效（文件存在 + 头/载荷 CRC32 + kv 计数）",
              best is not None, "文件大小=%s" % sizes)
        want = "1,2|" if args.expect == "on" else "1,2|0"
        got = best["kv"].get(STORE_KEY) if best else None
        check("宿主：最新有效槽的 cfg.ui.desktop.icons == %r（按世代号取最新）" % want,
              got == want,
              "got=%r slot=%s gen=%s count=%s keys=%d"
              % (got, best["path"] if best else "-", best["gen"] if best else "-",
                 best["count"] if best else -1, len(best["kv"]) if best else 0))

        # ==================== 阶段 9：boot #2（同一块盘副本，全新会话）====================
        print("=== 阶段 9：boot #2（同一块临时盘副本，新 QEMU / 新串口 / 新 monitor 端口）===")
        vm, mon, login_ok2, ready2 = boot_vm(qemu, disk, s2, "Vimtu64-rvirt-2", args.timeout)
        check("boot2：锁屏 -> 登录 -> 桌面（[GUI64] ready）", ready2,
              "登录手势=%s serial=%s" % (login_ok2, s2))
        if not ready2:
            raise RuntimeError("boot2 没进桌面（serial=%s）" % s2)
        m_init2 = dd.wait_re(vm, r"\[DESK64\] init items=(\d+) set=(\S+) recycle=(\d+)", 20)
        want_set = "1,2|" if args.expect == "on" else "1,2|0"
        want_rec = "0" if args.expect == "on" else "1"
        check("boot2：桌面集合按落盘值恢复（[DESK64] init items=2 set=%s recycle=%s）"
              % (want_set, want_rec),
              m_init2 is not None and m_init2.group(1) == "2" and m_init2.group(2) == want_set
              and m_init2.group(3) == want_rec,
              m_init2.group(0) if m_init2 else "（缺行）")
        vm.wait_log("[DESK64] item idx=1 ", 15)
        it2 = desk_items(vm)
        kinds2 = sorted(v[1] for v in it2.values())
        if args.expect == "on":
            check("boot2：桌面 kinds 恰好 {1,2}（我的电脑 kind=0 已不在桌面）", kinds2 == [1, 2],
                  "items=%s" % {k: v[1] for k, v in it2.items()})
            m_k0 = re.search(r"\[DESK64\] item idx=\d+ kind=0\b", vm.log())
            check("boot2：整份日志没有 kind=0 的桌面项（[DESK64] item … kind=0）", m_k0 is None,
                  m_k0.group(0) if m_k0 else "（没有该行）")
        else:
            check("boot2：桌面 kinds 恰好 {1,2}（\"1,2|0\"：我的电脑 已被拖走并落盘、ring-3 写从未发生）",
                  kinds2 == [1, 2], "items=%s" % {k: v[1] for k, v in it2.items()})
        # 双击回收站图标 -> 窗口
        rec2 = it2.get("回收站")
        since = len(vm.log())
        opened2 = False
        if rec2 is not None and desk_icon_hit(vm, mon, rec2):
            ex.double_click(mon)
            opened2 = vm.wait_log("[APP] recycle opened", 15, since)
        check("boot2：双击回收站图标 -> 窗口打开（[APP] recycle opened）", opened2)
        if args.expect == "on":
            m_f2 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=0(?: vol=\d+)?", 20, since)
            check("boot2：回收站为空（[RECYCLE64] files why=open n=0 virt=0）", m_f2 is not None,
                  m_f2.group(0) if m_f2 else "（缺行）")
            m_c3 = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=2", 15, since)
            check("boot2：回收站计数（[RECYCLE64] count n=0 desktop=2）", m_c3 is not None,
                  m_c3.group(0) if m_c3 else "（缺行）")
        else:
            # ★ 第三十一批：ring-3 窗口读虚拟项走 ABI 54，通道被撤 -> 跨重启也看不见（virt=0 / count n=0）；
            #   「虚拟项跨重启存活」改由内核侧两条钉住（上面已断言）：[DESK64] init items=2 set=1,2|0 recycle=1
            #   与落盘 cfg.ui.desktop.icons == '1,2|0'。窗口侧是同一枚闸门的镜像判据（不降门槛）。
            m_f2 = dd.wait_re(vm, r"\[RECYCLE64\] files why=open n=0 virt=0(?: vol=\d+)?", 20, since)
            check("boot2[off]：通道被撤 -> ring-3 窗口仍看不到虚拟项（[RECYCLE64] files why=open n=0 virt=0）",
                  m_f2 is not None, m_f2.group(0) if m_f2 else "（缺行）")
            m_c3 = dd.wait_re(vm, r"\[RECYCLE64\] count n=0 desktop=0", 15, since)
            check("boot2[off]：窗口计数 [RECYCLE64] count n=0 desktop=0（与 boot1 同：通道门控，虚拟项不可见、g_n 也拿不到）",
                  m_c3 is not None, m_c3.group(0) if m_c3 else "（缺行）")
        # 终端 -> 探针 list
        check("boot2：打开终端（开始菜单 1 = 终端 -> [APP] term opened）", open_terminal(vm, mon))
        rx2 = r"RV54 list rc=0 n=0 kinds=-" if args.expect == "on" else r"RV54 list rc=-38 n=-38 kinds=-"
        r = probe_run(vm, mon, "list", rx2)
        if args.expect == "on":
            check("boot2[on]：probe list -> RV54 list rc=0 n=0 kinds=-", r["m"] is not None,
                  probe_detail(r))
            check("boot2[on]：内核打点 [RV64] list n=0 cap=8 kinds=-",
                  "[RV64] list n=0 cap=8 kinds=-" in r["seg"], probe_detail(r))
        else:
            check("boot2[off]：probe list -> RV54 list rc=-38 n=-38 kinds=-（通道仍被撤掉）",
                  r["m"] is not None, probe_detail(r))
            check("boot2[off]：内核拒绝打点 [SYSCALL] deny nr=54 arg=…0（op=0）",
                  re.search(r"\[SYSCALL\] deny nr=54 arg=0+\b", r["seg"]) is not None,
                  last_deny(r["seg"]))
            check("boot2[off]：整份日志仍没有任何 [RV64] 行", "[RV64] " not in vm.log())
        temp_log2 = vm.log()
        forbid("boot2", temp_log2)

    except Exception as e:      # 夹具/断言异常都要留下现场
        import traceback
        traceback.print_exc()
        state["ok"] = False
        print("  [FAIL] 运行异常：%r" % (e,))
    finally:
        if vm is not None:
            try:
                vm.close()          # ★ 任何路径都把 QEMU 杀干净
            except Exception:       # noqa: BLE001
                pass
        if args.keep:
            print("[rvirt] --keep：保留临时目录 %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    npass = sum(1 for _, ok in checks if ok)
    total = len(checks)
    passed = bool(state["ok"]) and total > 0 and npass == total
    print("\n=== RESULT: %s ===  checks=%d ok=%d failed=%d"
          % ("PASS" if passed else "FAIL", total, npass, total - npass))
    for nm, ok in checks:
        if not ok:
            print("  FAIL: %s" % nm)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
