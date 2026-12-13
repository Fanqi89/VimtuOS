# M3 · 任务管理器搬 ring-3（第二十二批）证据 —— /bin/taskmgr.elf + /proc 4 组只读前置

> 版本仍 **0.14.1**；未打 tag、未发 Release、不动已发布附件与软件库仓库。
> 交接单：[HANDOVER_v0142_taskmgr_port.md](HANDOVER_v0142_taskmgr_port.md)
> 前置设计（grep 用的契约与会话）：[TASKMGR_PROC_FILES_v0142.md](TASKMGR_PROC_FILES_v0142.md)
> 前序：[M3_NOTEPAD_PORT_v0142.md](M3_NOTEPAD_PORT_v0142.md)（第二十一批：记事本搬 ring-3）

## 1. 本批做了两刀

**第一刀：/proc 4 组只读合成文件（taskmgr 的**唯一**数据入口）**

| 文件 | 一行格式 | 实测字节 |
|---|---|---|
| `/proc/vimtu/tasks` | `tasks n=<N> procs=<M> max=<K> ver=1` | **32 B** |
| `/proc/vimtu/proc<i>`（逐槽一文件） | `pid=… ppid=… st=… task=… thr=… cpu=… ticks=… sw=… cr3=0x… pages=… name=…` | ≤128 B |
| `/proc/vimtu/meminfo` | `pages total=… free=… heap_used=… heap_total=… ram_top=0x… ram=<MiB>` + 每 owner 一行 | **301 B** |
| `/proc/vimtu/sysinfo` | `cpu=<0..100> pct fps=… wins=… ticks=… irq=… pit=<hz>` | **55 B** |

* 新文件 `kernel/vimtufiles64.cpp`（**326 行**）+ `kernel/vimtufiles64.h`（69 行）：纯 freestanding、
  自带 u64→十/十六进制、无分配、无日志、**零副作用**（只读现有全局）；对 proc64/task64/gui64 的取数走
  `__attribute__((weak))`（安装介质内核不链那些 .cpp，此时如实返回 0，不假装有数据）。
* `kernel/syscall64.cpp` 四处接线（**这是本批最容易踩错的地方，记下来**）：
  1. `lx64_proc_open64()` 加 4 个分支 + `lx64_proc_slot_index64()` 前缀解析（合成层只做等值比较，
     逐槽文件必须自己解析下标）；
  2. **自有 ABI 6/7/8 号也要接 /proc** —— `user/lib` 的 `open()` 在"只读且不带 CREAT/TRUNC"时走
     **自有 6 号**，根本到不了 LX 2 号；`read`/`close` 同理（7/8）。不补这三处，ring-3 开了 /proc
     也读回 -1（fd64 不认 900.. 号段）。这是本批最关键的**前提纠正**。
* 边界：只增只读合成文件，**不动** VFS 写路径、**不动**进程/任务表结构、**不动** KPTI/页表。
  `/proc` 四条事实（11 个固定名字 / 无 `/proc/<pid>` / 无 `cpuinfo` / 单文件 512 B）一条没动、留痕未删。
  「结束内核任务」按上批裁决**放弃该列**，本批**没有**加任何写号。

**第二刀：`/bin/taskmgr.elf`**

`user/apps/taskmgr.c`（**489 行**）→ `/bin/taskmgr.elf` **23,424 B**（≤64 KiB 门禁，卷交付、内核零字节）。
640×420 surface，骨架照抄 mines/notepad；文字走 34 号 `wl_text_raster` 的 8-bit 覆盖率自合成；
每秒（250 tick）重读 4 组 /proc 后重绘。**只读第一版**：不结束任务、不杀进程、无滚动、最多 15 行。

## 2. 三处接线（+ 一处必须显式加的链接项）

| # | 位置 | 内容 |
|---|---|---|
| 1 | `build64.sh` SRCS | `SRCS_DESKTOP="$SRCS_DESKTOP kernel/vimtufiles64.cpp"` |
| 1b | `build64.sh` **链接清单** | `"$BUILD/os"/vimtufiles64.o` 加进 **两个** 链接了 `syscall64.o` 的内核（`kernel64_os.elf` 与可选的 `kernel64_os_cr3exp.elf`）。**只加 SRCS 不加链接 = `ld.lld: undefined symbol: vimtu_tasks64`**（本批真踩到，第一次整构建就红在链接） |
| 2 | `build64.sh` 应用块 + `tools/fontdemo_pack_win.py` | taskmgr 编译/链接/ELF 自检块（≤64 KiB 断言）+ `--taskmgr` 装卷（回读 sha256 一致） |
| 3 | `kernel/app64.cpp` | **「任务管理器 / Task Manager」那一行**（`APP_ID_TMGR`，原 `builtin:tmgr`）→ `/bin/taskmgr.elf`。**唯一开关**，反向对照只改这一行 |

构建日志实证：
```
==> ★ 第二十二批：/bin/taskmgr.elf（内核系统监视器搬用户态；**不内嵌**内核）
    taskmgr.elf 自检 OK：entry=0x100000200 phnum=8 segs=5 size=23424 B
    /bin/taskmgr.elf = 23424 B（**不内嵌**：随 fontvol 装进系统卷）
    /bin/taskmgr.elf       =  23424 B（静态 ELF64；sha256=4ec6a2089a8194bd）
    回读 /bin/taskmgr.elf                         23424 B  … sha256=4ec6a2089a81  一致
```

## 3. 端到端判据（出厂镜像首跑即 PASS：**15/15**）

夹具：`tests/taskmgr_ev.py --expect ring3`（两种模式同一个文件；门限一次没动）。

| 判据 | 实测（首跑 / 复原复核） |
|---|---|
| T1 ring-3 进程 | `[APPREG64] appload exec=/bin/taskmgr.elf pid=26 kind=elf rc=0 load_ms=336 layout=1 size=23424` → `[TMGR] ver=1 pid=26 w=640 h=420` |
| T2 内核给落点 | `[WL64] surface create id=1 w=640 h=420 shm=0 pid=26 px=268800 fmt=0 slot=0 pos=320,190`（两次都是 `slot=0 pos=320,190`） |
| T3a 三组小文件真读到 | `src name=vimtu/tasks bytes=32 ok=1` · `sysinfo bytes=55 ok=1` · `meminfo bytes=301 ok=1` |
| T3b 计数自洽 | `[TMGR] tasks n=7 procs=1 max=128`（N≥1 且 M≥1） |
| T4 逐槽文件真读到 | `[TMGR] slot i=0 pid=26 kind=proc cpu=0 pages=335 name=app`，且 `0 <= i < n` |
| T5 像素上屏 | `new_dark_ink` **1324**（首跑）/ **1224**（复核），门限 300 |
| T6 文本真落墨 | 窗内 content 区首 3 行暗像素 **2540** / **2579**，门限 60 |
| T7 Dock 登记 | `[DOCK64] ext-add surf=1 win=10001 title=任务管理器 icon=0` |
| 附加 | `[TMGR] rows=7 shown=1`、`refresh n=1`、全程无 PANIC / 无 TRIPLE FAULT |

## 4. 单变量反向对照（`--expect builtin`，**9/9 PASS**）

只把 `kernel/app64.cpp` 的 **TMGR 那一行** 改回 `builtin:tmgr` 重建（其余字节不动）：

| 判据 | 实测 |
|---|---|
| R1 回内置窗口 | `[UI] tmgr` 条数 **0 → 387**；末条 `[UI] tmgr rows=1 cpu=99 mem=0 fps=3 tasks=5 switches=43166 ll=1/1` |
| R2 没有 ring-3 进程 | `[TMGR] ver=1` 整份日志 **0 条** |
| R3 没有新 surface | `[WL64] surface create` 计数 `0 → 0`（新增 0） |
| R4 内置窗口真上屏 | `new_dark_ink` **5363**（门限 300） |
| 附加 | 全程无 PANIC / 无 TRIPLE FAULT |

验完复原（`/bin/taskmgr.elf`）重建出厂镜像，**再跑 `--expect ring3` 仍 15/15 PASS**（数字见 §3 括号里那一列）。

## 5. 本批真踩到的三个坑（别重踩）

1. **`open()` 包装的路径分流**：读文件时 `user/lib` 走自有 6/7/8 号，`/proc` 只挂在 LX 2/0/3 上 ——
   不把 6/7/8 接上，ring-3 永远读不到合成文件（症状是 `open` 返回 -1，不是内容不对）。
2. **两个内核都是"逐对象显式列"**：新增一个 .cpp 必须同时加进**链接清单**（而且有两个清单），
   只加 `SRCS_DESKTOP` 会在链接期报 `undefined symbol: vimtu_tasks64`。
3. **`app64.cpp` 里有两行长得像"监视器"的应用**：`builtin:tmgr`（APP_ID_TMGR，内核 `taskmgr64.cpp`，
   打 `[UI] tmgr`）才是本批要搬的那个；`builtin:monitor`（APP_ID_MONITOR）是**另一套**简版窗口。
   本批一度改错行，已还原并留痕（见交接单 §2）。

## 6. 已知限制（不许写成已收）

* **只读第一版**：没有"结束进程"按钮（进程侧 `kill(62)` 存在但本版没接）、没有滚动、最多显示 15 行、
  每秒整体重绘一次（`cpu=99` 是渲染期瞬时值，不是平均值）。
* `[TMGR] slot … name=app`：`Proc64Info.name` 只有 16 B，且这一栏对很多进程是短名/别名，不做美化。
* 行高固定 20（与 notepad 同一条已知限制：ring-3 拿不到 `g_em_px`）。
* 表位未动：不重叠常驻窗口 **6**（第 7 个回落槽 0 = 已知上限）、surface **12**、SHM **16**；
  本批 taskmgr 640×420 落 `slot=0 pos=320,190`。
