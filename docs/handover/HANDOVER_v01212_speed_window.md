# HANDOVER v0.12.12 · 装载提速（半程）+ 窗口真正弹出

- 日期：2026-11-28 · 版本串 `0.12.12` · 内核 `kernel64_os.bin` = 3,614,480 B
- 关联：`HANDOVER_v01211_term_elf.md`（单例装载器 busy 的根因修复）
- 本单性质：**1 个已交付（窗口弹出）+ 1 个部分交付（装载 30 s→18 s，未达 2 s 目标，含实测拆解）+ 1 个已验绿（.exe）**

---

## 0. 窗口"加载了但没弹出来" —— 已修，实机验证通过

**根因**（不是"没发前台激活信号"，内核压根没有这种信号）：`/bin/wm` 是**启动期驱动** ——
`wl64_wm64()` 起 wm 后**有界等 90 s**（short 模式 20 s），到点 `SIGKILL` + `[WL64] composer release`
（wl64.cpp:2219–2243）。之后：
- 客户端 commit 只触发**一次** `wl64_flush64`（如果没人重绘，这一块就一直在屏上）；
- 但外壳 `gui64` 下一帧重绘自己的脏矩形（壁纸/窗口/光标）就把它盖回壁纸。

所以串口上是 `[BROWSER] paint frame=180` 一直在刷、屏幕上一个窗口都没有。

**修法**：新增 `wl64_composite_all64()`（wl64.cpp）：**无合成器时**由外壳每帧把活着的客户
surface 全部重贴（不看 pending，按 id 递增叠放，带 `wl64_paint_chrome64` 装饰），
在 `gui64` 渲染末尾、最后一次 `fb_flip()` **之前**调用。

**实机证据（v0.12.12）**：
```
[WL64] composite n=1 bytes=1977600 us=133834        <- 常驻合成在跑
S2 屏幕差分 bbox=1075x662 area=711650 diffpx=537504 <- 一大块内容真的画在屏上
截图 docs/images/v01212_browser_window.png（+ _ahci 版）
```

---

## 1. 装载提速：30 s → **18 s（IDE/PIO）** / **3.8 s（AHCI）**；2 s 目标**未达成**

### 实测拆解（`[ELF64] perf` 新增，rdtsc 周期）

| 场景 | pages | readcmds | map_cyc | copy_cyc | total_cyc | load_ms |
|---|---|---|---|---|---|---|
| IDE，改前（每块 512B 一条命令） | 676 | — | — | — | — | **30,444** |
| IDE，成批 32 扇区/命令 | 676 | 150 | 6.4e6 | **33.2e9** | 33.4e9 | **17,936** |
| IDE，把扇区等待改纯轮询（**已回退**） | 676 | 150 | 6.4e6 | 40.3e9 | 40.5e9 | 20,948 |
| **AHCI，同样代码** | 676 | 150 | 6.4e6 | **6.7e9** | 6.9e9 | **3,792** |

结论两条：
1. **映射/元数据不是瓶颈**（`map_cyc` 占 0.02%）；`copy_cyc` 占 **99.5%** = 读盘。
2. 装载器本身没有浪费：**同样的内核，换成 AHCI 就 5 倍**。慢的是磁盘每命令/每扇区的等待：
   IDE PIO 每扇区都要等 IRQ（≈2.5 ms/扇区 × 5,419）；AHCI 每命令仍有 ~65 ms 的等待
   （43 条 128 扇区命令）—— 这是 `ahci64` 的等待实现（轮询/超时）问题，**不是** ELF 层。

### 本轮已落地的改动
- `vfs64.cpp` `read_at_inode`：把**物理连续**的数据块并成一次 `dev_read`（最多 32 扇区 = 16 KiB），
  命令数 5,419 → 170。与 `ino_cache_fill` 的 32 扇区窗口读同一思路。
- `elf64.cpp` `e64_read_at64`：单次请求上限 4 KiB → **64 KiB**；`elf64_yield64()` 从"每 4 KiB 让一次"
  （678 次 `sti;hlt` 空转 ≈2.7 s）改成"每次调用末尾让一次"。

### 已回退的实验（写进踩坑，别重复）
把 PIO 每扇区的等待从 `ata_wait_drq_fast` 改成纯轮询 `ata_wait_drq`：**更慢**
（load_ms 17,936 → 20,948，copy_cyc 33.2e9 → 40.3e9）。这条 PIO 路径每个扇区确实需要 IRQ
握手，纯轮询拿不到 DRQ 只会空转。代码已恢复原状并留了注释。

### 要到 2 s，下一步只有这两条（都要动驱动，不是装载器）
1. **AHCI 等待路径**：43 条命令 × 65 ms 说明 `ahci64` 每条命令在等超时而不是等完成位。
   修好后按 2,774,704 B / 128 扇区命令估算应在 0.2–0.6 s。
2. **或者让系统盘默认走 AHCI**（真实机器都是 AHCI；QEMU 夹具加
   `-drive if=none,id=d0 -device ahci -device ide-hd,bus=ahci.0` 即 3.8 s 已验证）。
3. 兜底方案：把 `/bin/browser` 压缩存盘、装载时解压（2.7 MB inflate ≈30 ms），
   磁盘只需读 ~1 MB。

---

## 2. .exe（PE）链路 —— 当前内核**已验绿**，不是本轮改动搞坏的

`tests/peload64_test.py` 在 v0.12.11 上**全 PASS**（含 ④ exit=7 跳板、⑧ gsprobe TEB/PEB/ImageBase）。
PE 走的是 `explorer64` 的扩展名/MZ 路由 → `/bin/peload`（本身是静态 ELF64）→ `peload_main(argv[1])`，
**不经过** `elf64_run64` 单例装载器，所以 v0.12.11 的 app64 改动碰不到它；反过来它也**曾**被
v0.12.10 的 `[ELF64] reject reason=busy` 连坐（`/bin/peload` 自己是 ELF）—— 那条已修。

若用户实机仍失败，需要这三样之一：串口里 `[PELOAD]` 行、具体 .exe 路径、退出码。

---

## 3. 下一轮开工顺序

1. `ahci64` 命令等待路径（目标 `load_ms` < 2000，判据就用 `[ELF64] perf total_cyc` + `[APPREG64] load_ms`）。
2. 然后把 `fileops64` / `deskfolder64` / `version64` / `peload64` 全量回归（本轮只跑了 peload64）。
3. 图片查看器无参启动语义（开始菜单点了要能看到窗口）。

## 4. 踩坑

- **`[ELF64] perf` 是本轮新加的诊断行**（rdtsc 分段计时），别当噪声删掉：装载类问题先看它。
- PIO 每扇区 IRQ 是这条 IDE 路径的硬成本，**纯轮询会更慢**（实测），别再试。
- 夹具判据锚在像素差分（启动前后两张图）比"找窗口标题"稳，因为外部窗口没有内核 Window 记录。
- AHCI 夹具写法（本轮验证可用）：
  `-drive format=raw,file=disk.img,if=none,id=d0 -device ahci,id=ahci0 -device ide-hd,drive=d0,bus=ahci0.0`
