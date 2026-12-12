# v0.14.2 第二十批 —— ② 小批搬应用（本批实搬 1 个：扫雷 → /bin/mines.elf）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库未动。
> 前序：[HANDOVER_v0142_table_expand.md](HANDOVER_v0142_table_expand.md)（第十九批：扩表）。
> 证据：[M3_MINES_PORT_v0142.md](M3_MINES_PORT_v0142.md)。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | `08e2313f` + 本批改动（见 §1.2） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（五套回归每套后都核过，`QEMU_LEFT=0`） |
| 镜像 | 本批 **3 次整构建，全部 `EXIT=0`**；`sysdisk.img` 45,615,104 B、`mines.elf` **31,072 B**（≤64 KiB 门禁） |

### 1.1 实搬结果：扫雷（1 个）

| 判据 | 实测（出厂镜像） |
|---|---|
| M1 ring-3 进程起来 | `[MINE] ver=1 pid=26` |
| M2 内核给落点 | `[WL64] surface create id=1 w=300 h=420 … slot=0 pos=490,190` |
| M3 输入进程序 | 点 (520,297) → `[MINE] click btn=left sx=28 sy=105 col=0 row=0 state=1 opened=48`（首跑）/`opened=1`（复跑，首击命中带雷邻格） |
| M4 像素上屏 | `new_dark_ink` **7,303**（首跑）/ **11,126**（出厂镜像复跑），门限 300 |
| M5 被子点格子真变 | 中心像素 `(174,189,232)` 壁纸 → `(224,224,224)` = `CO_OPEN` |
| M6 Dock 登记 | `[DOCK64] ext-add surf=1` |
| 帧 | `[MINE] frame f=…` 共 **113** 帧 |

**单变量反向对照**（只把 `kernel/app64.cpp` 扫雷那行的 `exec` 改回 `builtin:mines` 再重建，其余不动）：
`[APP] mines opened diff=0` ✔、**无** `[MINE] ver=1` ✔、**无**新 `[WL64] surface create` ✔、`new_dark_ink=25,139` ✔ ⇒ **PASS**（回到内核内置窗口）。验完已改回 `/bin/mines.elf` 并重建最终镜像。

级联落点在小批下仍不重叠：本次 mines 落 `slot=0 pos=490,190`；与上一批 4 窗口实测（`slot 0/1/2/3` → `490,190 / 588,228 / 686,266 / 784,304`）同一套公式，未改。

### 1.2 本批改动面

| 文件 | 改动 |
|---|---|
| `user/apps/mines.c` | **新增 470 行**：ring-3 扫雷（自绘 + 5×7 点阵，零字库/零磁盘依赖；三难度 + 笑脸重开 + LED 雷数/计时 + 洪水展开 + 右键盘标旗） |
| `build64.sh` | 新增 mines 编译/链接/ELF 自检块（+42 行，`$FONTDEMO_OBJS` + `user/apps/evshm_demo.ld`，64 KiB 门禁）；`fontdemo_pack_win.py` 调用加 `--mines` |
| `tools/fontdemo_pack_win.py` | `collect()` 加 `/bin/mines.elf`；新增 `--mines` 参数 |
| `kernel/app64.cpp` | 扫雷那行 `builtin:mines` → **`/bin/mines.elf`**（唯一的开关，一行） |

### 1.3 回归（出厂镜像、串行、每套后 `qemu=0`）

`version64` **8/8** · `store_min` **38/38** · `appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**，`QEMU_LEFT=0`。
（上一批那次 `appstore_icon` 78/79 本轮未重现，首跑即 79/79。）
**M3 站点判据本轮未跑**（没动浏览器、没动 `tests/js_m3_test.py`），如实留。

---

## 2. 没做到的部分（如实登记，不许写成已收）

**本轮只搬了 1 个，不是要求的 2–3 个。** 原因与后续状态：

1. **mines 已搬并绿**（§1.1）。
2. **notepad64（875 行）未搬 —— 可搬，但本批预算不够**。
   前置都具备（`open/write/read` 在 `user/lib` 有；`wl_text_raster`(34) 可借内核 CJK 字形）；
   缺的是工作量：≈700 行（mmap 文本缓冲 + UTF-8 caret/视觉行 + 保存/另存 + 未保存提示），
   且**键盘事件形态不同**（ring-3 收 `Wl64SeatEvent` 的 `code+mods`，Ctrl+S 要按 mods 重判）。
   ⇒ 下一批第一件事。
3. **taskmgr64（2752 行）未搬 —— 结论是"需前置"，本批不能搬**（只读勘察给的定论）：
   它的每一列数据都直读内核全局（`proc64_info64` / `task_info64` / `task64_proc_cpu_permille64` /
   `page_count_*` / `heap_*` / `mem_owner_*` / `gui64_cpu_busy_pct`），而 ring-3 **拿不到**：
   `user/lib` 只有 `getpid/getppid/gettid/kill`；`/proc` 是合成层且**只认 11 个固定名字**
   （`version`、`self/status|cmdline|exe`、`mounts`、`self/mounts`、`vimtu/features|journal|snapshots|quota|drivers`），
   没有 `/proc/<pid>/…`、没有 `/proc/cpuinfo`；合成文件还有 `LX64_PROC_MAX = 512 B` 硬上限。
   **最小前置（下一批必须单独做）**：
   a) 在 `kernel/syscall64.cpp` 的 `lx64_proc_open64()` 里加 4 组**只读**合成文件：
      `vimtu/tasks`（计数）、`vimtu/proc<i>`（i=0..127，逐槽一个文件，每行 ≤128 B）、
      `vimtu/meminfo`、`vimtu/sysinfo`；
   b) 决定"结束**内核任务**"这一列语义：进程可走既有 `kill(62)`，`task_kill64` 在 ring-3 无出口
      （要么放弃该列，要么新增一个专用调用）。
   UI 层（几何/颜色/四页/交互/中文）搬得动：`wl.h` 已有 surface+shm+dispatch+`wl_text_raster`。

---

## 3. 唯一待执行入口（下一批）

四段顺序：① 读回值（完成）→ **② GUI + 内核内应用搬用户态（本批 1 个：mines）** → ③ 地址空间 → ④ 滚轮。

1. **notepad64 → `/bin/notepad.elf`**（补齐本批没搬的第二个）：按 mines 这同一套接线
   （`build64.sh` 块 + `fontdemo_pack_win.py --notepad` + `app64.cpp` 一行 + 端到端夹具 + 单变量反向对照）。
   要点：`mmap` 256 KiB 文本缓冲、UTF-8 caret/视觉行（照 `notepad64.cpp` 的 `np_row_step/np_cpl`）、
   保存走 `open(O_WRONLY|O_CREAT|O_TRUNC)+write`、`wl_text_raster` 画中文、Ctrl+S/N 用 `mods` 重判。
2. **taskmgr 的前置单独一批**：先做 §2.3 的 4 组只读 `/proc/vimtu/*` 合成文件（含逐槽 512 B 切分），
   再搬 UI；"结束内核任务"必须先裁决（放弃 or 新增调用），不许默默砍列。
3. 原样留下一批：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 /
   DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302。
   「Dock 图标 / 点了不弹窗」**不拿本批抵扣**。
4. 表位账（第十九批扩表后，沿用）：不重叠常驻窗口 **6**（第 7 个回落槽 0，已知上限）、surface 表 **12**、
   SHM 对象 **16**；每槽 VA 4 MiB、映射窗 24 MiB。本节新增的窗口只吃 1 槽 1 对象 1 条 surface。

**③ 地址空间（登记，不启动）—— 供它直接用的 VA 余量**（第十九批抬过 `USER64_FB_BYTES64`）：

| 区间 | 基址（VA） | 大小 | 备注 |
|---|---|---|---|
| 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
| 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
| framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
| DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
| **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
| 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
| KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

⇒ ③ 若要再扩槽位（第 7 个窗口），**每加 1 槽 = 4 MiB**，只需继续抬 `USER64_FB_BYTES64`
（副作用：`syscall64.cpp:614` 的 `fb_map` 页上限也用它，会顺带放宽）；
`wl` 窗顶到 KPTI 还有 **904 MiB**，抬 8~16 MiB 不动任何别的区。

**④ 滚轮（登记，不启动）**：只写「滚轮方向 = 拖右侧滑块的方向」；逐面实测、只改反了的面，不全局翻符号。
本批 mines **没有滚轮**（与内核版一致：内核 `mines64.cpp` 也无 `on_wheel`），不是遗漏。

---

## 4. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
  压着的那条大任务（**开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检**）是**另一条**，不混进来。
* **禁止编造串口 / 像素 / PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**；每步只回一行现象。
* 单变量反向对照只能用**改这一个应用的注册表行 + 重建**（本批 `mines_line.py ring3|builtin` 幂等切换），
  **不退回老镜像**（那会把别的变量一起变掉）。
* `appstore_icon` 再红先 `--keep` 复跑再判，**不许改判据**（本批首跑 79/79，未触发）。
* ring-3 三条硬约束（新搬应用都要守）：① 缓冲区第 0..24 行是标题栏，内容从 y=25 起画；
  ② 颜色用 `0xFFRRGGBB`（`/bin/wm` 把 bit31..24 当 alpha，0x00 会被当全透明跳过）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏；改尺寸只能 `wl_surface_resize`(35) 且不得超过已 attach 的 shm。
* 新增应用的三处接线（少一处就"编了但卷里没有/点了还开内核窗口"）：
  `build64.sh` 编译链接自检块 → `tools/fontdemo_pack_win.py --<app>` 装卷 → `kernel/app64.cpp` 一行 exec。
* 程序产物 **≤64 KiB**（用户装载区 4 GiB..4 GiB+64 KiB 的硬门禁，`build64.sh` 里已有断言）。
