# HANDOVER v0.14.1 → v0.14.2（未发版）· 系统图标接入解码 / 读盘 160 KB/s 定因 / resize 任务命令

> 版本真源：`build64.sh:106` = `VIMTUOS_VERSION="0.14.1"`（★ **本轮没有改版本串**，理由见 §0）。
> **本轮不发版**：不写新 tag、不发 Release、不碰 v0.13.1 / v0.14.1 的任何附件。
> 方案与全部实测数字：[docs/方案_v0142_读盘与图标.md](../方案_v0142_读盘与图标.md)
> 上一版交接单：[HANDOVER_v0141_icon_resize_browser.md](HANDOVER_v0141_icon_resize_browser.md)

---

## §0 四方对账（本轮实取）+ 与任务书的偏差

| 项 | 任务书口径 | **实取** | 判定 |
|---|---|---|---|
| 版本真源 | 在 `build64.sh:106` | `build64.sh:106` = `VIMTUOS_VERSION="0.14.1"` | 一致（★ 上一版交接单里写"第 97 行"是**过期行号**，已在本文件中更正） |
| HEAD | "可能已到 `a652259c1`" | **`08a90445317da494e4581f7d42f2ef5e9b1d86cd`**（比 `a652259c` 多两个 docs 提交：`3693a887`、`08a90445`） | 任务书是**旧值**，非 OCR 错误 |
| 远端 main | — | API 实取 `08a90445…`（= 本地 HEAD）；本地 `origin/main` 跟踪引用陈旧在 `9fd41cd4` | 无漂移；陈旧的是本地跟踪引用，不是远端 |
| v0.13.1 | 已发布锁死 | tag annotated `49f706e3…` → commit `5e79781c…`；Release `467312772`；附件 ISO 98,555,904 B `463e5e91…`、IMG 47,780,864 B `cc454842…`（`updated_at` 未变） | 一致，**本轮未动** |
| v0.14.0 | "已改版本未发版" | `git tag -l 'v0.14*'` 现在**有** `v0.14.1`；0.14.0 仍无 tag | 一致 |
| v0.14.1 | 任务书说"未发版" | **已发布**：tag `v0.14.1` = annotated `21c20a11…` → commit `a652259c…`；Release **`468685240`**，`published_at 2026-12-04T04:20:14Z`，`draft=false`、`prerelease=false`；附件 ISO 99,022,848 B `d88a5b6a…`、IMG 48,248,832 B `c2ca2367…` | **任务书前提与事实不符**（实为已发版）。本轮据此**不新建 tag / 不发 Release**，红线照旧 |
| 本地资产 | — | 本地 ISO 99,022,848 B `d88a5b6a…`、IMG 48,248,832 B `c2ca2367…`，与 Release `468685240` 附件 size+sha256 **逐字相等**；v0.14.0 的 ISO/IMG 已被覆盖、**取不回**（只有交接单记录：98,623,488 B `a9e95c6a…` / 47,849,984 B `d2833605…`） | 如实登记 |
| OCR 疑似项 | `d2833665_` vs `d2836685_`、`e488b689`、`:97`、`57 58` | ① IMG sha256 真值 = **`d2833605aee9c4452198aa6be9d42127dd19d5bd189fdac93016bbeeec8e84c2`**（`d2833665`/`d2836685` 两个都是笔误）；② 提交号真值 = **`e48b8689`**（`e488b689` 是位序笔误）；③ 版本行真值 = **106**（97 是旧行号）；④ `57 58` **未定位**（仓库里没有可对应的对象，禁止补猜） | ②③ 已核；④ 未取回 |

**为什么本轮不改版本串**：v0.14.1 已经发版并锁死。若此时把源码改成 `0.14.2` 而不发版，`version64_test`
会立刻变红（它断言内核自报的串），要修就得再整跑一次构建；而"不发版"的红线下改版本号只会制造
"本地自称 X、Release 是 Y"的不一致。→ **本轮保留 0.14.1**，把改动作为"待发版内容"登记；
发版那一轮只改 `build64.sh:106` + `tests/version64_test.py` 的期望串，然后重跑 version64。

---

## §1 四条战线结果（一眼看完）

| 任务 | 结果 | 判据真源 |
|---|---|---|
| ① 系统图标名接入解码 | **已落地**：名字→kind→包内条目→PNG→stb→上色→40×40；串口/宿主哈希全绿 | `tests/appstore_icon_test.py` **69/70**（s7 UNVERIFIED，见 §3） |
| ② 读盘 160 KB/s | **定因完成，未解决**：93.7% 时间在"每 512 B 一次 DRQ 握手"；批大小无效；READ MULTIPLE 被该平台 ABRT | `[ATA64] pio stat` / `[ELF64] perf` / `[ATA64] multi off` |
| ③ `resize <w> <h>` 任务命令 | **已完成**：R9 从 UNVERIFIED 转 PASS | `tests/store_resize64_test.py` **41/41，UNVERIFIED 0** |
| ④ frameprobe 20 次统计 | **fails=0 / desktop=20**，但 **`allow=1` 一次都没命中** → 只能写"未复现、风险保留" | `frameprobe_summary.json`（`hits=[]`） |
| ⑤ 图标缓存 mmap 池 | **已完成**：`store.elf` 517,920 → **224,008 B** | 构建输出 + `[STORE] icon pool` |
| ⑥ wm 下限像素验收 | **未做**（如实登记） | — |

---

## §2 任务 ①：系统图标名接入解码链路

### 2.1 数据链（零内核改动、零新 ABI）
```
Manifest-Icon: terminal
  → user/lib/iconpack64.h 的名字表 name→kind（66=terminal；与 kernel/icons64.cpp 的 kIcon64Names 逐条对拍）
  → ring3 读卷内 /etc/iconpack.bin（38,401 B / 96 条目 / 24 B 头 + 32 B 条目，格式见该头文件）
  → 选档「不小于 40 的最小档」= 48 → pread 该条目 blob（48×48 PNG，color type 6 = 白形 + alpha 掩膜）
  → stb 解码 → 按 kind 上色（应用图标用与 icons64_app_color64 同值的品牌色）→ 40×40 最近邻 → mmap 图标池
```
为什么读包而不是 `/icons/<sub>/<name>@<size>.png`：包里那份字节与内核 `icons64` 解码的是**同一段 blob**（sha256 可对拍），
且 `/etc/iconpack.bin` 是每个卷都一定有的单个文件；逐文件 PNG 依赖 `build/icons` 的收集结果（还混着历史 @48 残留）。

### 2.2 实测（`tests/appstore_icon_test.py --keep`）
```
[STORE] icon pool bytes=307200 ok=1 slots=48
[STORE] icon fallback name=icon-z-none icon=no-such-icon reason=name-missing why=not-in-table
[STORE] iconpack open path=/etc/iconpack.bin bytes=38401 entries=96 ok=1
[STORE] icon decode ok name=icon-z-sysnm path=pack:apps/terminal@48.png w=48 h=48 bytes=486 sha256=0e315808aa4f2748 kind=sysname
[STORE] icon cache hit name=icon-z-sysnm path=pack:apps/terminal@48.png
[STORE] icon blit name=icon-z-sysnm px=40x40 src=48x48
```
* 宿主侧（纯 `struct`+`zlib`，**不 import 仓库代码**）独立解析 `build/iconpack.bin`：`ver=1 entries=96 total=38401`，
  `kind=66/size=48` 唯一，其 blob `sha256` 前 16 位 == 串口 `sha256=0e315808aa4f2748`（s5 PASS）。
* 三张真 PNG 的 `decode ok` 与 sysnm 那条**同页共存**、`path` 各不相同、sha256 仍逐字相等（不串图）。
* 回退仍可触发：`name-missing`（名字不在表/包缺失/条目缺失）、`bad-entry`（off/len 越界）、`no-pool`（池分不到）、
  以及原有的 `no-path / old-index / dotdot / url / too-long / ext / open / too-big / decode`。

---

## §3 ★ 诚实欠账（逐条，不许当已做）

1. **`s7` 像素覆盖度判据未过** → `appstore_icon_test` **69/70**。串口已证明图标真画了（`icon blit … src=48x48`），
   宿主 sha256 也对得上，但截图侧"该卡片 40×40 覆盖度 > 0.05"仍红。本轮用独立脚本按
   `x=190+212*col / y=152+124*row` 采 8 张卡片，**三个不同格位采到同一内容** → 采样几何本身就不对
   （列表滚动/详情面板让行基准漂移），因此**不能**据此说"像素是对的"，也不能说"没画"。
   **消解动作**：s7 的定位改成读商店自己的 `[STORE] card=200x112` / `[STORE] grid …` 或直接用 `st_card_rect` 的同一套式子，
   保留"覆盖度 > 0.05"的强度（不许放宽），再判一次。
2. **读盘 160 KB/s 没解决**：真因已定（PATA PIO 每 512 B 一次 DRQ 握手，占 93.7%），
   但两条"便宜"的路都不通（批大小无效、READ MULTIPLE 被 QEMU PATA ABRT）。真解只有 DMA：
   BMDMA（0xC8/0xCA + BAR4 PRDT）或把系统卷挂到 AHCI（内核已有 `ahci64_read64`）。详见方案 §2.5。
3. **frameprobe `allow=1` 20 次内一次没命中**：只能写"KPTI 白名单判据按 H1 保留，20 次冷启动未复现允许路径，风险保留"，
   **不许写"已修"**。下一次要拿到 `[TASK64] frameprobe allow=1 reason=kpti-shared-area` 才算确证。
4. **wm 下限（客户区 ≈318×213）像素级验收未做**。
5. 版本串仍是 0.14.1（见 §0）。
6. 既有旧账不变：`.deb` 只支持 gzip/无压缩、索引签名未做、dpkg preinst/postinst 未执行、
   `Content-Disposition`(D8) 未实现、`vpi_diff` 的"替换"判据不含 `icon`、`st_db` v1 读页非零拷贝、
   软件库联动（VimtuOS-Software 的 `manifest.icon` + `files[]`）。

---

## §4 本轮新踩坑（下轮别重复）

1. **"自校验"的失败条件不能包括"这次数据太小"**：多扇区命令的自校验挂在"第一次读"上，而引导期第一次读是
   `cnt=1` 的超级块 → 第一版把它判成失败并**永久锁死**，多扇区命令一次都没启用（串口只有 `reason=too-small`）。
   太小就**不判**、保持"未试"。
2. **无数据 ATA 命令不能等"完成中断 + DRQ=0"**：`SET MULTIPLE MODE` 用 `ata_wait_done_irq` 判必然失败
   （`reason=setmulti`）。无数据命令只等 BSY=0 + 读错误寄存器。改完才看到真原因：`err=4`（ABRT）= **设备不支持**。
3. **单跑计时会被抖动骗**：同一构建、同一 ELF 的 `copy_ms` 在 13.8–18.4 s 之间波动（±25%）。
   任何"提速 N 倍"的说法必须多跑取中位，并同时给出 `readcmds`/`drq_cyc` 这类**机制性**字段。
4. **改内核文件后 `Edit` 的目标行号会漂**：同一次调用里多个 `PUT` 的行号按**原始**文件算，
   前一个插入会把后一个的目标推走。本轮因此两次写坏 `ata64.cpp`（一次把函数尾 `}` 换掉、一次把日志函数插进别处），
   靠 `chk_kernel.sh` 立刻发现并整段重写修回。**改完必跑语法预检**。
5. **截图判据的几何必须来自被测程序自己的打点**（`card=200x112`/`grid`/`card_rect`），不能写死行高——见 §3.1。

---

## §5 本轮产物与回归（实跑）

| 项 | 值 |
|---|---|
| `kernel64_os.bin` | **3,786,560 B**（v0.14.1 的 3,778,128 → +8,432：PIO 分解打点 + READ MULTIPLE 自校验 + 批大小 128 扇区） |
| `store.elf` | **224,008 B**（v0.14.1 的 517,920 → **-293,912**：307,200 B 图标缓存从 `.data` 挪进 mmap 池；同时新增图标包解析） |
| `vimtu64-64.iso` | **98,727,936 B**（旧 99,022,848） |
| `vimtu64-64.img` | 由 `build64.sh` 重写（`build64/sysdisk.img` = 43,758,080 B 夹具口径） |
| 构建 | `bash build64.sh` **EXIT=0**，`error:` 0 条（只有既有 warning） |

实跑数字（全部在最终构建产物上，串行、不并行）：

| 套件 | 结果 |
|---|---|
| `version64_test` | **8/8 PASS**（`VimtuOS 0.14.1`） |
| `fhs64_test` | **94/94 PASS** |
| `flock64_test` | **18/18 PASS** |
| `mt64_test` | **24/24 PASS** |
| `vpm_host_test` | **79/79 PASS** |
| `vpm64_test --phases P6` | **29/29 PASS** |
| `appstore64_test` | **50/50 PASS**（`card=200x112`、`ver=2 rec=328` 未退） |
| `appstore_icon_test` | **69/70 PASS**（唯一失败 s7，见 §3.1） |
| `store_resize64_test` | **41/41 PASS，UNVERIFIED 0**（R9 转绿） |
| `clicklaunch64_test` | **24/24 PASS** |
| `viewer64_test` | **137/137 PASS** |
| `frameprobe64_test --runs 20` | **runs=20 fails=0 rate=0.000 desktop=20 desktop_fail=0**（`hits=[]` = 没命中 allow 路径） |
| 合计 | **573 PASS / 1 FAIL(s7) / 0 UNVERIFIED(套件内)** |

收尾：`qemu-system-x86_64` 进程数 = 0；`git status --short` 只剩本轮的文件 + 历史遗留的
` D res/wallpapers/5.jpg` 与 `Fonts/*`（**未提交**）。

---

## §6 下一批建议（按优先级）

1. **修 s7 的几何来源**（§3.1）→ 让 `appstore_icon_test` 回到 70/70，或据实把它改成 69/70 的登记项。
2. **读盘 DMA**：先做"把系统卷挂到 AHCI"的零内核改动实验（串口 `[ATA64] read … ahci_base=8` 已证明分支存在，
   先用同一 ELF 量一次 `copy_ms`）；不通再写 BMDMA。
3. **wm 下限像素验收**（客户区 ≈318×213）。
4. `frameprobe` 继续攒 `allow=1`（要拿到那一行才算确证 KPTI 白名单真的救过一次）。
5. 发版那一轮：改版本串 0.14.2 + `version64_test` 期望串 + 重跑 version64，其余附件核对照旧流程。

---

## §7 第二轮收口（本轮 · 仍未发版）

> 这一节是"§3 的三条硬条件 + §1 打回项第 ⑥ 条"的收口。凡与 §1..§6 冲突处，**以本节为准**。

### 7.1 三条硬条件逐条收口

| # | 上一轮的硬条件 | 本轮状态 | 证据 |
|---|---|---|---|
| 1 | `s7` 像素判据未过（69/70） | **已收** | `appstore_icon_test` **79/79 PASS**；串口 `s7 卡片#8（第 2 行第 2 列）图标区 screen=(814,444)（截图自算，无搜索）覆盖=0.235 distinct=21 期望墨迹=0.267` |
| 2 | 读盘 160 KB/s 未解决 | **仍带条件（未解决）** | 见 7.3；本轮**没有**任何提速结论 |
| 3 | `frameprobe allow=1` 20 次零命中 | **仍未复现（换了手段，仍是 0）** | 见 7.4 |

### 7.2 任务 1：s7 真绿（判据侧修几何 + 实现侧修死分支）

**根因（两个，都修了）**：
1. **判据侧**：s7/s8 用写死的行高/行基准算卡片图标区。实测真因有两层：① 截图里列表的纵向基准与公式不符；
   ② **日志面板盖住了列表下半**（`ST_LOGP_Y(a)` 从列表底部往上 200 px），要找的 `icon-z-sysnm` 卡片正好被压住。
   现在：几何**从截图像素自己量**（扫描线找卡片段 → 逐行找上边缘 → 卡片左上角 +(12,12) 取 40×40），
   并与 `[STORE] grid cols= rows= card=200x112 gap=12` 交叉断言（段数==cols、段宽==card W、行距==H+gap）；
   轮 A 任务文件在截图窗口前加一条 `log` 把面板关掉。**找不到网格就 FAIL 并打印原因，绝不退回写死坐标**。
2. **实现侧（真缺陷，v0.14.1 起就有）**：`reason=url` 是**死分支** —— `icon[0] != '/'`（系统图标名）排在
   `"://"` 之前，`http://example.com/i.png` 不以 `/` 开头 → 永远被打成 `name-missing`。
   修法：把 URL 判定提到系统图标名之前（`user/store/st_img.c`）。串口现在有
   `[STORE] icon fallback name=icon-z-url icon=http://example.com/i.png reason=url`。

**改前/改后**：`appstore_icon_test` **69/70 → 79/79**（新增 `g0/g1/g3/n1/n1b/n2` 与 url 的 d1/d2）。
**反向对照（判据会红）**：夹具新增 `icon-z-swap`（`files[]` 里放 `icon-a-red` 的同一份字节、放在**另一个卷内路径**）；
`n2` 实测：swap 卡片（screen 602,444）与 icon-a-red 卡片（screen 814,444）**平均通道差 = 0.00**（同一张图），
而对 green/blue 是 137.47/114.64 —— 证明判据量的是"该屏幕位置上的那张图"，写死坐标或整窗乱扫都会在这里失配。
另有 4 条离线自检（⑬..⑯，`--build-only` 可跑）：合成图里把同一格**错一行（+66 px）**后覆盖必须 < 0.05（= 判据会红）。
**六种回退全绿**：`badpng→decode/open`、`dotdot→dotdot`、`url→url`、`none→name-missing why=not-in-table`、
`gone→open`（且"最后一次结论是回退"）、`old-index`（v1 旧库），每一种都断言**该包不许出现 `icon decode ok`**。

### 7.3 任务 2：读盘（二选一里选 ②：**如实登记未优化**，禁止写提速）

* 已证伪、本轮**没有重试刷数据**：批大小（`readcmds 157→41`，`copy_ms` 13.8–18.4 s 落在抖动内，基线 16.1 s）；
  READ MULTIPLE（`[ATA64] multi off reason=setmulti err=4 st7=65`，QEMU PATA 直接 ABRT）。
* 真因（量化）：`[ATA64] pio stat` 里 `drq_cyc / (drq_cyc+data_cyc)` = **93.7%**，即"每 512 B 一次 DRQ 握手"。
* **本轮结论：未优化。** 真因已定位，DMA（BMDMA 的 `0xC8/0xCA` + BAR4 PRDT，或把系统卷挂到已有的
  `ahci64_read64`）属**下一批**。旁证：`[ATA64] read … ahci_base=8` 证明 AHCI 分支存在；
  `kernel/pci64.h` 的 `pci64_cfg_rd32/bar_probe64` 与 `ahci64.cpp` 的"开 MEM+BUS MASTER"写法可直接复用。
* 侧证：`version64 8/8`（起桌面不超时）、`viewer64 137/137`、装载期"正在启动…"面板与转圈指针未动。

### 7.4 任务 3：frameprobe 允许路径（**仍未命中，但修掉了"命中看不见"这个更糟的问题**）

* **先修判据**：统计器原先只认 `FAIL`/`HALT` —— **就算内核真打了那一行，脚本也看不见**。现在
  `[TASK64] frameprobe allow=1` 是一等公民：`rec["allow"]`、`summary.allows[]`、`summary.allow_lines[]`、
  报告里 `ALLOW=1（KPTI 白名单命中，判据救过一次）`，`--runs N` 汇总行打 `allow_hits=N`；
  没命中时明确打 `KPTI 白名单 allow=1 **未命中**（本轮未复现允许路径，风险保留）`。
* **最小复现的手段与结果**（都做了，都失败，如实登记）：
  * 新增 `--icount N`（给 QEMU 加 `-icount shift=N,align=on`），把"每 tick 覆盖的指令数"按 2^N 缩小，
    以放大命中 syscall 出口窗口（共享区里只有 `kpti_blob64.asm` 的 `sti…cli` 之间 IF=1）的概率。
    **实测 shift=5 / 7 / 8 全部 `desktop_fail=1`（客到不了桌面）、`allows=[]`** → 这条路被证伪。
    踩坑：`align=on` 与 `sleep=off` 在 QEMU 里**互斥**（直接退出，第一版就是"1 秒退出"）。
  * 默认参数 sanity：`--runs 1`（icount=0）→ `desktop=1`、93 s、`kpti=1`、`allow_hits=0`（统计器没被改坏）。
* **下一轮的最小复现步骤（写死，别再猜）**：
  1. 用夹具卷把 `/etc/vpm/task` 塞满 `lockprobe`（`vpm.c` 的阻塞 flock）或 `/etc/mt/task` 塞满 `futex` 行，
     把"带 IF=1 的 syscall 返回"顶到 PIT 上限（≤250 次/秒）；
  2. 或者按"允许改内核 5~10 行"在 `kpti_blob64.asm` 的 `call rax` 与出口之间**临时**加
     `pushfq/test IF/jz/pause` 自旋（约 6 行）人为加宽窗口，拿到一次完整串口后**回滚**并注明"窗口为人為加宽"；
  3. 两条都必须保留：`[TASK64] frameprobe allow=1 …` 整行 + 当时 `slot/name/state` + `g_frame_probe_kpti_allow` 计数。
  * **不许**回退白名单，也**不许**把 `code=7 = 合法内核 rip` 的定性改回去。

### 7.5 任务 4：wm 下限像素验收（**未完成，如实登记**）

* 新建 `tests/store_min64_test.py`（离线自检 `--build-only` **17/17 PASS**），目标：拖到外框 320×240
  （客户区 318×214）后验"不越界 / 不重叠 / 文字不溢出 / 卡片可点 / 搜索可输入 / 更小必拒"。
* **实机驱动失败**：三次尝试（自写拖角 → 复用 `store_resize64_test.drag_corner` → 宽度复用+高度自推）
  都没能让窗口离开开机 900×560（`[WM] resize end` 一条都没有），因此**本轮没有任何 318×213 的像素证据**。
  实跑：`store_min64_test: 16/30 PASS，UNVERIFIED 6`（**不算绿**）。
  已确认不是判据静默：`R2c` 会明白打出"没有 `[WM] resize end` ⇒ 拖角没生效"。
* 同一轮在 900×560 下报出两条像素异常（`R5b` 搜索框占位文字溢到按钮间隙、`R10b` 详情正文越出面板右缘）
  —— **未逐条定性**（可能是判据侧假设错，也可能是 `st_ui.c:211/459` 的 `st_text` 没有 maxw 裁剪），
  登记为 **UNVERIFIED**，下一轮先定性再决定是否改布局（任务书允许"只改一处最小布局"，但必须在定性之后）。
* 现有最强证据仍是 `store_resize64_test` 的 `R8 D7 w=560 → cols=1` 与 `R13` 的像素左边缘序列（down to 1 列），
  但**没有** 320 宽的像素验收。

### 7.6 基线分开登记（**别再混写**）

| 对象 | 身份 | 值 |
|---|---|---|
| 版本真源 | `build64.sh:106` | `VIMTUOS_VERSION="0.14.1"`（★ 本轮仍未改；发版轮改 0.14.2 并同步 `version64_test` 期望值） |
| main | 本轮起点 → 本轮提交 | `08a90445` → `ebff1c82`（本收口文档的提交在其后，以 `git log` 为准） |
| tag v0.14.1 | **已发布**，annotated `21c20a11…` → commit `a652259c…` | 本轮**未动** |
| tag v0.13.1 | **已发布**，annotated `49f706e3…` → commit `5e79781c…` | 本轮**未动** |
| Release 468685240 | v0.14.1，`2026-12-04T04:20:14Z` = 北京 12:20:14，`draft=false` | 附件 ISO 99,022,848 `d88a5b6a…` / IMG 48,248,832 `c2ca2367…`，`updated_at` 未变 |
| Release 467312772 | v0.13.1，`2026-12-03T05:53:16Z` = 北京 13:53:16 | 附件 ISO 98,555,904 `463e5e91…` / IMG 47,780,864 `cc454842…`，`updated_at` 未变 |
| 本地本轮构建 | **不是发布件** | `kernel64_os.bin` 3,786,560 B · `store.elf` **223,992 B** · ISO **98,727,936 B** · IMG **47,952,896 B** |
| v0.14.0 产物 | **已被覆盖、取不回** | 只有历史记录（ISO 98,623,488 `a9e95c6a…` / IMG 47,849,984 `d2833605…`）→ 登记 UNVERIFIED，不补猜 |

**回执笔误逐条留痕**：① `d2833665_` 与 `d2836685_` **两个都错**，真值
`d2833605aee9c4452198aa6be9d42127dd19d5bd189fdac93016bbeeec8e84c2`；② `e488b689` → 真值 `e48b8689`（位序笔误）；
③ `:97` → 真值 `:106`（行号已漂）；④ `57 58` **未定位，不补猜**。

### 7.7 打回项与下一批登记（**明确写死：下列都还没开工**）

* 用户已确认但**尚未下发**、本轮**不启动**、**不得据本交接单推断其已开工**：
  ① 开始菜单全盘扫描自动收编；② Dock 运行时图标（老程序通、新程序不通）；
  ③ 应用商店/浏览器/图片查看器"点了不弹窗"；④ 全仓隐藏 BUG 体检。
* **交叉边界（写死，不得互相抵扣）**：本回执里"浏览器 16.3 s 慢"的真因是 **PIO 逐扇区 DRQ 握手读盘**（§7.3），
  与"浏览器有『正在启动中』但不弹窗"是**两件不同的事**——前者是 I/O 带宽，后者是窗口/焦点/事件链路。
* 浏览器现代化主线（JS 引擎 / Duktape / XHR / CORS / 存储 / nsgenbind）**仍未下发、仍未开工**。
* 本批次遗留（按优先级）：① `store_min64_test` 的**实机拖拽**（§7.5，P1，缺像素证据）；
  ② 读盘 DMA（§7.3，P0，真因已定位）；③ `frameprobe allow=1`（§7.4，P1，复现步骤已写死）；
  ④ 旧账不变：`.deb` 仅 gzip、索引签名、dpkg pre/postinst、D8、软件库联动、`vpi_diff` 不含 icon、
  `st_db` v1 读页非零拷贝。

### 7.8 本轮回归（**在最终产物上重跑，串行**）

| 套件 | 结果 |
|---|---|
| `appstore_icon_test` | **79/79 PASS**（`--build-only` 21/21） |
| `store_resize64_test` | **41/41 PASS**（UNVERIFIED 0，未退化） |
| `store_min64_test`（新） | **16/30 PASS + 6 UNVERIFIED**（驱动失败，见 7.5，**不算绿**） |
| `version64_test` | 8/8 PASS |
| `fhs64_test` | 94/94 PASS |
| `flock64_test` | 18/18 PASS |
| `mt64_test` | 24/24 PASS |
| `vpm64_test --phases P6` | 29/29 PASS |
| `appstore64_test` | 50/50 PASS |
| `clicklaunch64_test` | 24/24 PASS |
| `viewer64_test` | 137/137 PASS（★ 见 7.9 的 flake 记录） |
| `browsertab64_test` / `browserkbd64_test` | 19 PASS / 全绿 |
| `frameprobe64_test --runs 1`（sanity） | desktop=1、kpti=1、`allow_hits=0` |

### 7.9 本轮 flake（如实登记，不当成绿也不当成红）

批次里跑 `viewer64_test` 时出现过一次 **`checks=71 ok=67`（FAIL）**，随后**单跑 137/137 PASS**。
怀疑与同批并发负载（同一时段我还在跑 py_compile / 夹具自检）有关；`viewer64` 历来是最慢的一套（400+ s）。
处置：按仓库既有纪律记 flake，不据此改判据；下次跑批次时**先确认没有其它进程**再开。

### 7.10 收尾状态

* `qemu-system-x86_64` 进程数 = 0；`git status --short` 只剩本轮改动 + 历史遗留 ` D res/wallpapers/5.jpg` 与 `Fonts/*`（**未提交**）。
* 版本号仍 `0.14.1`；**未打 tag、未发 Release、未动 v0.13.1 / v0.14.1 的任何附件**。
