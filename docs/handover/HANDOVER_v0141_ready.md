# HANDOVER_v0141_ready —— 开工即可用（6 大核心任务 + 第 0 步复核）

> ## ⚠️ 文件名说明（先读这段，避免误认）
> 文件名 `HANDOVER_v0141_ready.md` 是**用户指定**的。**它描述的不是已发布的 v0.14.1**：
> * 已发布 v0.14.1 的交接单在同目录 → [HANDOVER_v0141_icon_resize_browser.md](HANDOVER_v0141_icon_resize_browser.md)（tag `v0.14.1` = `21c20a11…` → `a652259c…`，Release `468685240`）。
> * **本文件描述的是"未发版批次 v0.14.2（含第二轮收口）"**，即当前 `main` 的最新提交，**没有 tag、没有 Release**。
> * 本批次的完整技术长文：`docs/handover/HANDOVER_v0142_iconpack_disk_resize.md`（§0–§6 第一轮，**§7 第二轮收口**）
>   与 `docs/方案_v0142_读盘与图标.md`（方案与全部实测数字）。本文件是它们的**摘要 + 开工索引**。

---

## §1 三十秒核对现场（开工前必做）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
git rev-parse HEAD                 # 期望 f822bd86（或其后仅 docs 提交）
git log --oneline -4
git status --short                 # 期望只剩： D res/wallpapers/5.jpg  +  ?? Fonts/*
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count   # 期望 0
Select-String -Path build64.sh -Pattern '^VIMTUOS_VERSION='            # 期望唯一一处，第 106 行
```

**本轮收尾实测**：HEAD = `f822bd86545e30672e438b5ae668a8e7545d75e8`；远端 `main` = 同一 sha（API 实取）；
`git status --short` = ` D res/wallpapers/5.jpg` + 6 个 `Fonts/*`（**历史遗留，纪律要求不提交**，所以工作区不是"零改动"而是"零未提交的代码改动"）；
`qemu-system-x86_64` = **0**。

---

## §2 基线（**分开登记，禁止混写**）

| 对象 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = `VIMTUOS_VERSION="0.14.1"`（★ 本批次**未改**；发版轮改 0.14.2 并同步 `tests/version64_test.py` 期望值，然后重跑 version64） |
| main 轨迹 | `08a90445`（起点）→ `ebff1c82`（第一轮 feats）→ **`f822bd86`（第二轮收口）** |
| tag `v0.14.1` | **已发布**，annotated `21c20a1140…` → commit `a652259c…`（本批次未动） |
| tag `v0.13.1` | **已发布**，annotated `49f706e396…` → commit `5e79781c…`（本批次未动） |
| Release `468685240` | v0.14.1，`2026-12-04T04:20:14Z` = 北京 12:20:14，`draft=false`；附件 ISO 99,022,848 `d88a5b6a…` / IMG 48,248,832 `c2ca2367…`（`updated_at` 未变） |
| Release `467312772` | v0.13.1，`2026-12-03T05:53:16Z` = 北京 13:53:16；附件 ISO 98,555,904 `463e5e91…` / IMG 47,780,864 `cc454842…`（未变） |
| **本地本批次构建（不是发布件）** | `kernel64_os.bin` 3,786,560 `5be9c0a1…` · `store.elf` 223,992 `c37585c6…` · ISO 98,727,936 `0a979d83…` · IMG 47,952,896 `64e44979…` |
| v0.14.0 产物 | **已被覆盖、取不回**（历史记录：ISO 98,623,488 `a9e95c6a…` / IMG 47,849,984 `d2833605…`）→ **UNVERIFIED，不补猜** |

**回执/任务书笔误留痕**：① `d2833665_` 与 `d2836685_` **两个都错**，真值
`d2833605aee9c4452198aa6be9d42127dd19d5bd189fdac93016bbeeec8e84c2`；② `e488b689` → 真值 `e48b8689`（位序笔误）；
③ 版本行 `:97` → 真值 `:106`；④ `57 58` **未定位，不补猜**；⑤ 回执自报"18 文件 / 7 目录 / +1391 −173" →
`git show --stat ebff1c82` 实为 **13 文件 / 6 个一级条目 / +1610 −171**（以 git 为准）。

---

## §3 六大核心任务（逐条：状态 / 证据 / 判据真源）

### 任务 0 · 第 0 步复核（**已收**）
* 回执自报数字逐条核准（见 §2 表与笔误 ⑤）；`573 PASS` 的加总成立（8+94+18+24+79+29+50+69+41+24+137），
  但那是**第一轮**的分布；本轮全部**重跑**（见 §4）。
* 逐文件核过点名产物：`user/lib/iconpack64.h`、`user/store/{st.h,st_img.c,st_task.c}`、
  `kernel/{ata64.cpp,elf64.cpp,vfs64.cpp}`、`docs/方案_v0142_读盘与图标.md`、`docs/handover/HANDOVER_v0142_…md`。
* 双证复核（可复现）：串口 `[STORE] icon decode ok … sha256=0e315808aa4f2748` == 宿主侧纯 `struct`+`zlib`
  解析 `build/iconpack.bin` 的 `kind=66/size=48` blob 前 16 位；`peek_pack_png` 实读 IHDR = `48×48, color_type=6`；
  `req.jsonl` 只有 2 条 `GET /native/Packages`；`tests/idxdb_parse.py` 支持 `ver∈{1,2} / rec_size∈{200,328}`。

### 任务 1 · s7 像素判据（**已收**）
* `tests/appstore_icon_test.py`：**69/70 → 79/79**（`--build-only` 离线自检 21/21）。
* **根因两条，都修了**：
  1. **判据侧**：s7/s8 用写死行高/行基准算卡片图标区。真因是①纵向基准与公式不符 ②**日志面板盖住列表下半**
     （`ST_LOGP_Y(a)` 从列表底部往上 200 px），要找的卡片正好被压住。
     现在几何**从截图像素自己量**（扫描线找卡片段 → 逐行找上边缘 → 卡片左上角 +(12,12) 取 40×40），
     并与 `[STORE] grid cols= rows= card=200x112 gap=12` 交叉断言；**找不到就 FAIL，绝不退回写死坐标**。
     轮 A 任务文件在截图窗口前加一条 `log` 关掉日志面板。
  2. **实现侧（真缺陷，v0.14.1 起就有）**：`reason=url` 是**死分支** —— `icon[0] != '/'`（系统图标名）排在
     `"://"` 之前，`http://example.com/i.png` 永远被打成 `name-missing`。修法：URL 判定提到系统图标名之前
     （`user/store/st_img.c`）。串口现在有 `[STORE] icon fallback name=icon-z-url icon=http://example.com/i.png reason=url`。
* **证据**：`s7 卡片#8（第 2 行第 2 列）图标区 screen=(814,444)（截图自算，无搜索）覆盖=0.235 distinct=21 期望墨迹=0.267`；
  `g3 索引 #[2,1,0] -> 第 0 行 0/1/2 列`。
* **反向对照（判据会红）**：夹具 `icon-z-swap`（与 `icon-a-red` **同一份字节**、**另一个卷内路径**）→
  `n2`：两卡片 40×40 **平均通道差 0.00**、对 green/blue 137.47/114.64（证明判据量的是"该屏幕位置上的那张图"）；
  另有离线 ⑬..⑯（把同一格**错一行 +66 px** 后覆盖必须 < 0.05）。
* **六种回退全绿且不许误报**：`badpng→decode/open`、`dotdot`、`url`、`none→name-missing why=not-in-table`、
  `gone→open`（最后一次结论是回退）、`old-index`（v1 旧库）。

### 任务 2 · 读盘 160 KB/s（**带条件：本轮未优化，禁止写提速**）
* 已证伪、**不要重试刷数据**：批大小 32→128 扇区（`readcmds 157→41`，`copy_ms` 13,781/13,903/14,139/17,814/18,433
  vs 基线 16,125 —— 落在同环境抖动内）；READ MULTIPLE（`[ATA64] multi off reason=setmulti err=4 st7=65`，QEMU PATA **ABRT**）。
* 真因（量化，本轮新增打点）：`[ATA64] pio stat` 的 `drq_cyc/(drq_cyc+data_cyc)` = **93.7%** —— 每 512 B 一次 DRQ 握手。
* **下一批唯一真解 = DMA**：① BMDMA（`0xC8/0xCA` + BAR4 PRDT，零端口搬运）；② 先把系统卷挂到 AHCI
  （内核已有 `ahci64_read64`：128 扇区/命令、LBA48、16 PRDT），可复用 `kernel/pci64.h` 的
  `pci64_cfg_rd32/bar_probe64` 与 `ahci64.cpp` 的"开 MEM+BUS MASTER"写法。
* 交付口径（写死）：改前/改后必须**同一 ELF、同一镜像**、同 QEMU 参数、多次取中位，并同时给 `readcmds`/`drq_cyc`
  这类机制字段；**没有这些就不许写"提速 N 倍"**。
* 不倒退（已验）：`version64 8/8` 起桌面不超时、`viewer64 137/137`、装载期"正在启动…"面板与转圈指针未动。

### 任务 3 · frameprobe `allow=1`（**仍未复现；但修掉了"命中看不见"**）
* **先修判据**：统计器原先只认 `FAIL`/`HALT` —— 内核真打了 `[TASK64] frameprobe allow=1`，脚本也**看不见**。
  现在 allow 是一等公民：`rec["allow"]` / `summary.allows[]` / `summary.allow_lines[]` / 报告行
  `ALLOW=1（KPTI 白名单命中，判据救过一次）` / `--runs` 汇总 `allow_hits=N`；未命中时明确打"风险保留"。
* 试过并**证伪**：新增 `--icount shift=N,align=on`（把每 tick 覆盖指令数按 2^N 缩小）→
  **shift=5 / 7 / 8 全部 `desktop_fail=1`（客到不了桌面）、`allows=[]`**。
  踩坑：QEMU 的 `align=on` 与 `sleep=off` **互斥**（会直接退出）。
  sanity：`--runs 1`（icount=0）→ `desktop=1`、93 s、`kpti=1`、`allow_hits=0`。
* **下一轮最小复现（照做，别再猜）**：
  1. 夹具卷把 `/etc/vpm/task` 塞满 `lockprobe`（`vpm.c` 阻塞 flock）或 `/etc/mt/task` 塞满 `futex` 行，
     把"带 IF=1 的 syscall 返回"顶到 PIT 上限（≤250 次/秒）；
  2. 或临时在 `kpti_blob64.asm` 的 `call rax` 与出口之间加 `pushfq/test IF/jz/pause` 自旋（约 6 行）人为加宽窗口，
     拿到一次完整串口后**回滚**并注明"窗口为人為加宽"；
  3. 两条都必须保存：整行 `allow=1 …` + 当时 `slot/name/state` + `g_frame_probe_kpti_allow` 计数。
* **不许**回退白名单，**不许**把 `code=7 = 合法内核 rip（KPTI 共享区）` 的定性改回去。

### 任务 4 · wm 下限像素验收（**未完成，如实登记**）
* 新建 `tests/store_min64_test.py`（离线自检 `--build-only` **17/17 PASS**）：目标外框 320×240（客户区 318×214）。
* **实机驱动失败**：三次尝试都没能让窗口离开开机 900×560（`[WM] resize end` 一条都没有）→
  实跑 **16/30 PASS + 6 UNVERIFIED**，**没有任何 318×213 的像素证据**，**不算绿**。
* 900×560 下另报两条像素异常（`R5b` 搜索框占位文字溢到按钮间隙、`R10b` 详情正文越出面板右缘）——
  **未逐条定性**（可能是 `st_ui.c:211/459` 的 `st_text` 缺 maxw，也可能是判据假设错）→ UNVERIFIED。
* 下一轮：① 先修实机拖拽（可直接读 `tests/store_resize64_test.py:769 drag_corner` 的成功用法，
  它在同环境下能拖成功，说明差异在"进入下限后的闭环/高度轴"）；② 再定性那两条像素异常；
  ③ 任务书允许"只改一处最小布局"，但**必须在定性之后**。

### 任务 5 · 基线统一与下一批登记（**已收 = 本文件 + §7**）
* 基线分开登记见 §2；笔误留痕见 §2；三条硬条件与打回项的标注见 §3 各任务状态。
* 详细版：`docs/handover/HANDOVER_v0142_iconpack_disk_resize.md` §7（7.1 硬条件表 / 7.6 基线 / 7.7 下一批 / 7.9 flake）。

---

## §4 回归（**全部在最终产物上重跑，串行、每套跑完 qemu=0**）

| 套件 | 结果 |
|---|---|
| `appstore_icon_test` | **79/79 PASS**（离线 `--build-only` 21/21） |
| `store_resize64_test` | **41/41 PASS，UNVERIFIED 0**（R9 转绿、四态 3/4/5/3 与像素左边缘未退化） |
| `store_min64_test`（新） | **16/30 PASS + 6 UNVERIFIED** —— **不算绿**（见任务 4） |
| `version64_test` | 8/8 PASS（`VimtuOS 0.14.1`） |
| `fhs64_test` | 94/94 PASS |
| `flock64_test` | 18/18 PASS |
| `mt64_test` | 24/24 PASS |
| `vpm_host_test` | 79/79 PASS |
| `vpm64_test --phases P6` | 29/29 PASS |
| `appstore64_test` | 50/50 PASS |
| `clicklaunch64_test` | 24/24 PASS |
| `viewer64_test` | 137/137 PASS（★ 批次内曾 71/137 红、单跑复现 137，见 §6） |
| `browsertab64_test` / `browserkbd64_test` | 19 PASS 全绿 / 全绿 |
| `frameprobe64_test --runs 1`（sanity） | `desktop=1 kpti=1 allow_hits=0` |
| `frameprobe64_test --runs 20`（第一轮） | `runs=20 fails=0 desktop=20`，`hits=[]`（**allow 零命中**） |

---

## §5 不许回退的修复（回归闸门，动了就别想合）

40×40 自有缓冲 + 每条路径 `stbi64_arena_reset()`（防 arena 指针假绿）· 索引 v1/v2 双读与 `bad-rec-size` 判据 ·
`ev64_focus_set64()` 只在 appload 成功后授焦点 · `changed=1` 时**恰好一条**全区 damage ·
装载期"正在启动…"面板 + 转圈指针 · KPTI 白名单 `[KPTI64_BASE, kpti64_idt_va64()+0x1000)` ·
图标池 mmap（`[STORE] icon pool bytes=307200 slots=48`）+ 名字形态/路径形态双回退 ·
`s7` 的"从截图自己量几何"+ 交叉断言 · `reason=url` 在系统图标名**之前** ·
`frameprobe` 的 `allow` 一等公民记账。

---

## §6 本轮新踩坑（下轮别重复）

1. **拍快照的自检会骗自己**：合成图自检里 `px = bytes(buf)` 只拍一次，之后改 `buf` 扫的仍是旧画面 → 判据"恒绿/恒红"。
   每次扫描前重拍 + 断言 `len == W*H*3`。
2. **判据的几何要么来自被测程序自己的打点，要么从像素里量**；写死行高会被"日志面板遮挡/滚动量"骗。
3. **`-icount` 的 `align=on` 与 `sleep=off` 互斥**（QEMU 直接退出，症状是"1 秒就 desktop=0"）。
4. **判据看不见命中 = 比没命中更糟**：统计器只认 FAIL 时，`allow=1` 命中会被记成 `clean`。
5. **并发会让慢套件 flake**：`viewer64` 批次内 71/137、单跑 137/137 —— 跑批次前先确认没有别的进程。
6. 同一次 `Edit` 里多个 `PUT` 的行号会漂（前一个插入推走后一个目标）→ 本轮把 `ata64.cpp` / `frameprobe64_test.py`
   写坏过多次，**改完必跑 `py -3 -m py_compile` / `chk_kernel.sh`**。

---

## §7 下一批（**明确写死：以下都还没开工**）

* 用户已确认但**尚未下发**、**本轮不启动**、**不得据本文件推断其已开工**：
  ① 开始菜单全盘扫描自动收编；② Dock 运行时图标（老程序通、新程序不通）；
  ③ 应用商店/浏览器/图片查看器"点了不弹窗"；④ 全仓隐藏 BUG 体检。
* **交叉边界（不得互相抵扣）**："浏览器 16.3 s 慢"的真因是 **PIO 逐扇区 DRQ 握手读盘**；
  与"浏览器有『正在启动中』但不弹窗"是**两件不同的事**（前者 I/O 带宽，后者窗口/焦点/事件链路）。
* 浏览器现代化主线（JS 引擎 / Duktape / XHR / CORS / 存储 / nsgenbind）**仍未下发、仍未开工**。
  > **2026-12-04 更新（本行以上是当时的事实，不改写历史）**：主线已下发并开工，
  > P-1 闸门（nsgenbind）+ M0（引擎活着）已收口，见 [HANDOVER_v0142_browser_m0.md](HANDOVER_v0142_browser_m0.md)，
  > 提交 `cfec9b8d`；M1/M2/M3 仍未开工。
* 本批次遗留（按优先级）：① 读盘 DMA（P0）；② `store_min64_test` 实机拖拽 + 那两条像素异常定性（P1）；
  ③ `frameprobe allow=1` 复现（P1）；④ 旧账：`.deb` 仅 gzip、索引签名、dpkg pre/postinst、D8、
  软件库联动、`vpi_diff` 不含 icon、`st_db` v1 读页非零拷贝。
* 发版轮：改 `build64.sh:106` → `0.14.2` + 同步 `tests/version64_test.py` 期望串 + 重跑 version64；
  其余按 `docs/发布流程.md`，附件事后双向核对旧 Release 未动。

---

## §8 收尾状态（本轮实测）

* `git rev-parse HEAD` = `f822bd86`；远端 `main` = `f822bd86`（API 实取 `2026-12-04T10:36:52Z`）。
* `git status --short` = ` D res/wallpapers/5.jpg` + 6 个 `Fonts/*`（**历史遗留，按纪律不提交**）。
* `qemu-system-x86_64` 进程 = **0**。
* 版本串仍 `0.14.1`；**未打 tag、未发 Release、v0.13.1 与 v0.14.1 的任何附件一字未动**（API 快照 id/size/digest/updated_at 全等）。
