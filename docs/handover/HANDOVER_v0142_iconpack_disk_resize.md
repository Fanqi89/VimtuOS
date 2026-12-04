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
