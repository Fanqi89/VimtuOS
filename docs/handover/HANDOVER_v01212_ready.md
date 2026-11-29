# HANDOVER v0.12.12 · ready —— 窗口弹出 + 装载提速（半程）+ .exe 现状

- 日期：2026-11-28
- 版本串：`0.12.12`（`build64.sh` 唯一真源）· 内核 `kernel64_os.bin` = **3,614,480 B**
- 本单性质：**收尾封存单**。含两处已交付修复（窗口被壁纸盖住、成批读盘）、一处未达成目标
  （装载 2 s）、一处已知残留（实机个别 .exe）
- 关联单：`HANDOVER_v01211_term_elf.md`（单例装载器 `busy` 根因）、`HANDOVER_v01212_speed_window.md`（本轮过程记录）
- **已发版**：tag `v0.12.12` = `219836d4…`（指向 `0a39d99f`）· Release **`462207558`**
  · ISO 98,246,656 B `sha256:16d5529a…` · IMG 47,472,640 B `sha256:c30c1b94…`
  · **v0.12.10 旧附件 id/size/digest/updated_at 逐条未动（脚本 PASS）** · 远端 main == HEAD

---

## 0. 【重点】窗口"加载了但没弹出来" —— 被壁纸盖住的完整机制与修法

### 现象
开始菜单点"浏览器/图片查看器"或双击 ELF：进程确实起来了、串口上
`[BROWSER] paint frame=180 ink=1.3%` 一直在刷，**屏幕上却一个窗口都没有**。

### 机制（三段，缺一段都复现不了）

1. **`/bin/wm` 不是常驻服务，是启动期驱动。**
   `kernel64.cpp` 启动时调 `wl64_wm64("/bin/wm.elf")`（wl64.cpp:2153），它把 wm 拉起来之后
   **有界等待** `limit_sec = full ? 90 : 20`，到点走 `[WL64] wm TIMEOUT pid=<n> still_running=1`
   → `proc64_kill64(pid, 9)` → `wl64_proc_release64()` → `[WL64] composer release`
   （wl64.cpp:2219–2243）。**于是桌面会话开始没多久，系统里就没有合成器了。**

2. **没有合成器时，内核只在客户端 commit 的那一瞬间贴一次。**
   `wl64_display_dispatch64(21)`：`g_wl64_wm_pid64 == 0` 时调 `wl64_flush64()`（wl64.cpp:722），
   它**只处理 `pending` 的 surface**，贴完就把 `pending` 清掉（wl64.cpp:738）。
   所以"贴上去"这件事**只发生一次**，没有任何人负责"保持它在屏上"。

3. **外壳 `gui64` 下一帧就把这一块盖回去。**
   外壳重绘自己的脏矩形（壁纸 / 内核窗口 / 光标 / Dock/Dock 悬停）时**完全不知道**
   客户 surface 占了这块地方，于是把壁纸和内核窗口重新画上去 → 客户窗口消失。
   由于 `surface create/attach/commit` 都已经成功（否则 browser 的 `paint frame=` 不会递增），
   串口上看起来一切正常，**只有屏幕是空的**。

> 顺带纠正一个常见误判：内核**没有**"前台激活 / set_active"这类信号给 wl surface。
> `WL64_CTL_*` 只有 CLOSE/COLLAPSE/MAX/MIN2DOCK/RESTORE（wl64.h:239），
> `wl_seat_get(20)` 只管键盘焦点统计。所以"补发一个前台激活信号"这条路不存在。

### 修法（本轮，已验证）
新增 `int wl64_composite_all64()`（wl64.cpp）：
- 仅当 `g_wl64_wm_pid64 == 0`（没有合成器）时生效；有合成器时内核一个像素都不画（保持原语义）；
- **不看 `pending`**：把 `used && content && shm_id` 的 surface **全部**按 `id` 递增叠放
  （`wl64_blit64`），并先调 `wl64_paint_chrome64()` 画窗口装饰，所以看起来是真窗口；
- 循环上限 `WL64_MAX_SURFACES64` 次，绝不会死循环。

调用点：`gui64` 渲染函数的**最后**、最后一次 `fb_flip()` **之前**
（gui64.cpp:3270 附近，`wl64_complete_all64` 以 `__attribute__((weak))` 声明，
装在无 wl64 的内核里也不会链接失败）：

```cpp
if (wl64_composite_all64 && !(wl64_composer_pid64 && wl64_composer_pid64()))
    (void)wl64_composite_all64();
```

**实机证据**：
```
[WL64] composite n=1 bytes=1977600 us=133834        ← 常驻合成每帧在跑
S2 屏幕差分 bbox=1075x662 area=711650 diffpx=537504 ← 一大块内容真的画在屏上
```
截图：`docs/images/v01212_browser_window.png`、`v01212_browser_window_ahci.png`。

**已知边界（下一轮）**：这条是"保命合成"，不是窗口管理器 —— 没有拖动/层叠/焦点。
真要做对，正解是让 wm 常驻（把 `wl64_wm64()` 的"有界等待 + SIGKILL"改成服务化），
再把外壳的内核窗口也交给它。这条已列下一轮第 3 位。

---

## 1. 【重点】磁盘读取优化：30 s → 18 s(IDE) / 3.8 s(AHCI)

### 实测数据（新增 `[ELF64] perf` 诊断行，rdtsc 分段计时）

| 场景 | map_cyc | copy_cyc | total_cyc | load_ms |
|---|---|---|---|---|
| 改前：每 512 B 数据块一条 `dev_read`（5,419 条命令） | — | — | — | **30,444** |
| 改后：物理连续块并批 32 扇区/命令（170 条） | 6.4e6 | **33.2e9（99.5%）** | 33.4e9 | **17,936** |
| 实验：PIO 扇区等待改纯轮询（**已回退**，更慢） | 6.4e6 | 40.3e9 | 40.5e9 | 20,948 |
| **同代码 + AHCI（DMA，128 扇区/命令）** | 6.4e6 | **6.7e9** | 6.9e9 | **3,792** |

`/bin/browser` = 2,774,704 B，676 页，`readcmds=150`。

### 结论（两条，都很硬）
1. **映射/元数据不是瓶颈**：`map_cyc` 占 **0.02%**（676 页逐页映射 + 每段一次 TLB flush）。
2. **装载器没有浪费**：同一份内核换 AHCI 就快 5 倍 → 慢的是**磁盘每命令/每扇区的等待**：
   - IDE PIO：每个扇区都要等一次 IRQ（≈2.5 ms/扇区 × 5,419 扇区）；
   - AHCI：每条 128 扇区命令仍有 ≈65 ms 等待（43 条）→ 说明 `ahci64` 在**等超时**而不是等完成位。

### 本轮已落地
- `kernel/vfs64.cpp` `read_at_inode`：往后扫**物理连续**块，凑一批一次 `dev_read`
  （`VFS_READ_BATCH_SECT64 = 32` = 16 KiB，缓冲 `g_rdbuf`）。命令数 5,419 → 170。
  与既有 `ino_cache_fill` 的 32 扇区窗口读同一思路（那条注释里有同款实测）。
- `kernel/elf64.cpp` `e64_read_at64`：单次请求 4 KiB → **64 KiB**；
  `elf64_yield64()` 从"每 4 KiB 让一次"（678 次 `sti;hlt`，≈2.7 s 纯睡眠）改成"每次调用末尾让一次"。
- 新增 `[ELF64] perf pages= readcmds= map_cyc= copy_cyc= total_cyc= filelen=`
  —— **装载类问题第一眼看它**，别删。

### 【遗留】IDE 模式还需要做的（下一轮第 1 位）
1. **`ahci64` 命令等待路径**：65 ms/命令 → 按完成位轮询。按 2.7 MB / 128 扇区估算应到 **0.2–0.6 s**。
2. **IDE PIO 逐扇区 IRQ**：本轮验证过"改纯轮询更慢"（20.9 s），说明这条路径每个扇区确实要
   IRQ 握手。要提速只能：(a) 让系统盘默认走 AHCI（真实机器都是 AHCI），或
   (b) 把大镜像**压缩存盘 + 装载时解压**（2.7 MB inflate ≈30 ms，磁盘只读 ~1 MB）。
3. 判据直接用 `[ELF64] perf total_cyc` 与 `[APPREG64] launch … load_ms=<n>`，目标 `load_ms < 2000`。

**AHCI 夹具写法（本轮验证可用）**：
```
-drive format=raw,file=disk.img,if=none,id=d0 -device ahci,id=ahci0 -device ide-hd,drive=d0,bus=ahci0.0
```

---

## 2. 【重点】.exe：自动化全绿，但实机有个别程序仍跑不起来

- **`tests/peload64_test.py` = `RESULT: PASS`，checks=38 ok=38 fail=0 skip=1**（本轮在 v0.12.12 上重跑）。
  覆盖：PE 头解析、段映射、导入表、`④ exit=7`（Win64 rcx→SysV rdi 跳板）、
  `⑧ gsprobe`（TEB/PEB/ImageBase 四条检查）、私有 syscall 写 IA32_GS_BASE 等。
- **链路**：`explorer64` 的扩展名/MZ 路由 → `/bin/peload`（它自己是一个**静态 ELF64**）
  → `peload_main(argv[1])` → 手工映射 PE。**不经过** `elf64_run64` 的单例装载器，
  所以 v0.12.11 的 app64 改动碰不到它；反过来它**曾**被 v0.12.10 的
  `[ELF64] reject reason=busy` 连坐（peload 本身是 ELF）—— 那条已修。
- **残留**：用户实机仍有"某些 .exe 跑不起来"。自动化夹具用的是仓库内自带的 PE 样本，
  与用户手上的第三方 .exe 差异可能在这些点（下一轮按此顺序查）：
  1. **PE32（32 位）** vs PE32+：`peload` 是否明确拒绝并打出可诊断的日志；
  2. **依赖的 DLL**（user32/gdi32/kernel32 之外的）：导入表解析失败的日志长什么样；
  3. **重定位/ImageBase 冲突**（`IMAGE_DYN_BASE`）；
  4. **TLS 回调 / 异常目录（.pdata）**：Win64 SEH 依赖它；
  5. **路径与 CWD**：`.exe` 相对路径解析、中文路径。
  需要的现场材料（用户侧）：串口里 `[PELOAD]` 全部行 + 该 .exe 的路径与退出码。

---

## 3. 验证矩阵（v0.12.12）

| 项 | 结果 | 证据 |
|---|---|---|
| 窗口真的出现（浏览器） | **PASS** | `[WL64] composite n=1 bytes=1977600` + 屏幕差分 537,504 px |
| 浏览器/看图器不再 `reject reason=busy` | **PASS** | `[APP64] elf spawn path=/bin/viewer pid=26 via=proc64_start_elf64` |
| 终端深蓝欢迎 / 亮绿提示符 | **PASS**（v0.12.11） | blue_px=1480 / green_px=761 |
| .exe 自动化 | **PASS 38/38** | `tests/peload64_test.py` |
| `fileops64_test` | **PASS 117/117** | 首跑 116/117，唯一红是 `[RAND64] selftest FAIL`（启动期熵抖动假红）：`rand64_test` 单独跑 **PASS**，重跑 fileops **117/117** |
| `deskfolder64_test` | **PASS 76/76** | 首跑出现 4 条红（双击目录条目失效），根因与修法见 §6；修正后 76/76 |
| `rand64_test` | **PASS** | 独立门禁 |
| `peload64_test`（.exe） | **PASS 38/38** | 本轮重跑 |
| 装载 ≤ 2 s | **未达成** | IDE 17,936 ms / AHCI 3,792 ms |

## 4. 下一轮开工顺序

1. `ahci64` 命令等待（目标 `load_ms < 2000`）+ 决定是否默认 AHCI / 压缩存盘。
2. 实机 .exe 残留：按 §2 的五条顺序查，先要用户的 `[PELOAD]` 串口行。
3. wm 常驻化（把"保命合成"换成真正的合成器服务），再做窗口拖动/层叠/焦点。
4. 图片查看器无参启动语义（开始菜单点了要能看到窗口，别静默退出）。

## 5. 踩坑

- **`[ELF64] perf` 不要删**：装载慢/慢在哪，一眼就看出来（本轮靠它把"猜"变成"量"）。
- **PIO 逐扇区 IRQ 是硬成本**：改纯轮询实测更慢（17,936 → 20,948 ms），别再试。
- **外部窗口没有内核 Window 记录**：截图判据必须用"启动前后像素差分"，不要去 grep 窗口标题。
- **`/bin/wm` 会在 ~90 s 后被系统自杀**：任何"窗口不见了"的现象先 grep
  `[WL64] composer release` / `[WL64] wm TIMEOUT`。
- `PowerShell` 内联 `py -3 -c` 带引号必挂（本轮又中一次），一律写 `.py` 文件再跑。

---

## 6. 【必读】v0.12.12 自己踩的一个回归：常驻合成把 explorer 盖住了

第一版 `wl64_composite_all64()` 把**所有**带 shm 的 surface 都贴到整屏。结果是：
开机残留的**小面板 surface**（demo / `wmclock` / `wmpanel` 这类 160×96）被铺满整屏，
把资源管理器窗口盖住 → `deskfolder64_test` 首跑出现 4 条红：

```
FAIL: 在 /home 双击目录条目 home
FAIL: 在 /home/vimtu 双击目录条目 vimtu
FAIL: 桌面上创建的文件 move_me.txt
FAIL: 阶段 3 前置：桌面文件可见
```

**修法**：常驻合成只认"真窗口" —— 与 `wl64_blit64` 的裁剪策略同一把尺子：
```cpp
if (!(s->decor & WL64_DECOR_F_WINDOW64) &&
    s->w <= g_wl64_pw64 && s->h <= g_wl64_ph64) continue;   // 小面板一律不贴整屏
```
修正后 `deskfolder64` **76/76 PASS**、`fileops64` **117/117 PASS**。

**教训**：内核侧"保命合成"必须和 `wl64_blit64` 用同一套"什么算窗口"的判据；
任何"把 surface 全屏化"的改动都要先跑 `deskfolder64`（它会真的点在内容区上）。
