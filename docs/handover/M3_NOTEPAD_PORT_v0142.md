# M3 · 记事本搬 ring-3（第二十一批）证据 —— /bin/notepad.elf

> 版本仍 **0.14.1**；未打 tag、未发 Release、不动已发布附件与软件库仓库。
> 交接单：[HANDOVER_v0142_notepad_port.md](HANDOVER_v0142_notepad_port.md)
> 前序：[M3_MINES_PORT_v0142.md](M3_MINES_PORT_v0142.md)（第二十批：扫雷搬 ring-3）

## 1. 做了什么

`kernel/notepad64.cpp`（875 行，内核内 GUI 记事本）→ `user/apps/notepad.c`（约 730 行）→ `/bin/notepad.elf` **27,904 B**
（≤ 64 KiB 用户装载区硬门禁；**卷交付、内核零字节**）。

搬走的：文本编辑模型（256 KiB 单缓冲 / UTF-8 字符边界 / 视觉行折行 / caret 跟随滚动）、整窗自绘
（正文、caret、状态栏、消息框）、键盘（含 Ctrl 组合键）、鼠标点定位 caret、滚轮/翻页、Ctrl+S 真实写盘。

留在内核的：surface 表 / shm / seat 事件路由 / 合成上屏（`wl64` 那一层）+ **字形光栅化**（34 号 `wl_text_raster`）。

## 2. 与内核版四处**有意**差异（写在这里，不藏）

1. **装饰区**：缓冲区第 0..24 行属标题栏（合成器盖住、点击也不路由进来），所以画布 620×420 里
   25 行是装饰区，客户区从 `NP_DECO=25` 起画；文本起点 `(10, 31)`，状态栏 `y=400`。
2. **颜色** 一律 `0xFFRRGGBB`（`/bin/wm` 把 bit31..24 当 alpha，`0x00` = 全透明跳过）。
3. **文本不走裸 framebuffer**：向内核要 **8-bit 覆盖率**（34 号），自己在 shm 里按 alpha 合成颜色。
   - 好处：与内核正文同一条字体查询链 ⇒ 汉字真有字形；不烤字模。
   - **代价（如实登记）**：行高只能是常量 `NP_LH=20`（内核 `font_line_height() = g_em_px + 4`，默认 em=16 ⇒ 20）。
     **用户在设置里改字号时，本程序行高不跟随。** 覆盖率盒取高 24，字号 ≤24 不会被切顶。
   - 列宽不猜：启动时把 `"MMMMMMMMMM"` 光栅化一次量出真实 advance（与内核 `np_adv()` 同一口径），
     本次实测 `adv=8`、`cpl=75`。
4. **存盘路径**：ring-3 没有 `fs64_*`，改走 `open(O_WRONLY|O_CREAT|O_TRUNC)` + `write` + `close`；
   未命名文档落 `/home/vimtu/Documents/untitled.txt`（该目录在出厂卷里已存在，卷内实测见 §4 N8）。
   没有"另存为"、没有"未保存提示"（与内核版一致：关窗只打点）。

## 3. 三处接线（缺一不可，全在本次提交里）

| # | 位置 | 内容 |
|---|---|---|
| 1 | `build64.sh`（mines 块之后） | `user/apps/notepad.c` → clang 编译（`$EVSHM_UCFLAGS`）→ `$LD -T user/apps/evshm_demo.ld` 链接 `$FONTDEMO_OBJS` → 内联 `PYNPAD` ELF 自检（ELF64 小端 / 无 PT_INTERP / 无 PT_DYNAMIC / PT_LOAD 落在 4GiB..4GiB+64KiB / 入口在段内 / ≤64 KiB）→ `echo /bin/notepad.elf = … B` |
| 2 | `tools/fontdemo_pack_win.py` | `collect()` 加 `("/bin/notepad.elf", args.notepad)`；`add_argument("--notepad", …)`；`build64.sh` 的装卷调用加 `--notepad "$BUILD/notepad.elf"` |
| 3 | `kernel/app64.cpp`（记事本那一行） | `"builtin:notepad"` → `"/bin/notepad.elf"`（**唯一开关**；反向对照就改这一行） |

构建日志实证：
```
==> ★ 第二十一批：/bin/notepad.elf（内核记事本搬用户态；**不内嵌**内核）
    notepad.elf 自检 OK：entry=0x100000200 phnum=8 segs=5 size=27904 B
    /bin/notepad.elf = 27904 B（**不内嵌**：随 fontvol 装进系统卷）
    /bin/notepad.elf       =  27904 B（静态 ELF64；sha256=50b8398303ae27b0）
    回读 /bin/notepad.elf                         27904 B  … sha256=50b8398303ae  一致
```

## 4. 端到端判据（出厂镜像首跑即 PASS，7/7 + 1 信息项）

判据文件：`npad_ev.py`（会话 scratch）。**门限一次没动过**（N4=300 沿用扫雷那套 `tol=30/dark=200` 隔点 2px；
N5=60 是新面的新判据，首跑前就写定）。

| 判据 | 内容 | 实测 |
|---|---|---|
| N1 | `[NPAD] ver=1` 出现 | `[APPREG64] appload exec=/bin/notepad.elf pid=26 kind=elf rc=0 load_ms=464 layout=1 size=27904` → `[NPAD] ver=1 pid=26 cap=262144 adv=8 lh=20 cpl=75 rows=1` |
| N2 | 内核给了落点 | `[WL64] surface create id=1 w=620 h=420 shm=0 pid=26 px=260400 fmt=0 slot=0 pos=330,190` |
| N3 | 输入真的进了程序 | 点文本区 `[NPAD] click sx=10 sy=38 pos=0` → 敲 38 个可打印键，`edit key=ins` 38 次，最后一次 `len=41`（= 预期字节数） |
| N4 | 像素上屏（整屏新暗像素） | `new_dark_ink = 1313`（门限 300） |
| N5 | 文本区真的落墨 | 窗内首两行区域 `max(channel)<200` 的像素 = **250**（门限 60） |
| N6 | Ctrl 组合键 + 真写盘 | 键盘层实测 `[NPAD] key code=0x13 mods=0x2`（**内核把 Ctrl+S 折成 0x13 且 mods 仍带 CTRL**，两条分支都收）→ `[NPAD] save path=/home/vimtu/Documents/untitled.txt bytes=41 ok=1 reason=none` |
| N7 | Dock 登记 | `[DOCK64] ext-add surf=1 win=10001 title=记事本 icon=0` |
| N8（信息项） | 盘上真读回 | 卷内 `/home/vimtu/Documents/untitled.txt` = `abc\nvimtu\nhello world\nthe quick brown fox`（41 B，**与敲进去的逐字节一致**） |

键码实测（重要，下一批不用再猜）：
```
[NPAD] key code=0x61 mods=0x0     ← 'a'
[NPAD] key code=0xa  mods=0x0     ← Enter（是 0x0A，不是 0x0D）
[NPAD] key code=0x13 mods=0x2     ← Ctrl+S（折叠版控制码 + mods=CTRL 同时给）
```

## 5. 单变量反向对照（见 §6 实测）

只把 `kernel/app64.cpp` 记事本那行的 exec 改回 `builtin:notepad` 重建：点开记事本必须回到**内核内置窗口**，
且没有 ring-3 进程 / 没有新 surface。判据 `npad_rev.py`（R1 `[NOTEPAD] new cap=` / R2 无 `[NPAD] ver=1` /
R3 新 surface 计数 = 0 / R4 ink ≥ 300）。验完复原并重建出厂镜像再复核一次 `npad_ev.py`。

## 6. 反向对照与复原实测

（见交接单 §1 表格的「反向对照」「复原复核」两行；数字以那里的为准，本文件不二次抄写以免两处不一致。）

## 7. 已知限制（不许写成已收）

* 行高固定 20：设置里改字号后 ring-3 记事本的行高不跟随（见 §2 第 3 条）。
* **没有"从资源管理器双击文本文件用 ring-3 记事本打开"**：`explorer64.cpp:2722` 仍调内核 `notepad64_open64`；
  ring-3 版目前只从开始菜单/Dock 起，起的是空文档（ELF 装载不传 argv 路径）。这是下一批的前置项，不是已收。
* 没有另存为 / 未保存提示 / 选中 / 剪贴板 / 撤销（与内核版一致的最小集）。
* 滚轮方向按"拖右侧滑块的方向"那条总规（④）统一，本批**不启动** ④，只照抄内核版语义（dz>0 上滚）。
