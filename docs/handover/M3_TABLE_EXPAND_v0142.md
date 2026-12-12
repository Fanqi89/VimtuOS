# v0.14.2 第十八批（续）—— 扩表批：Shm 对象 / WL surface / 合成器映射槽

> 版本仍 **0.14.1**；未打 tag、未发 Release；已发布附件与软件库仓库未动。
> 四段顺序：① 读回值（完成）→ **② GUI + 内核内应用搬用户态（本批只做"扩表"这一前置）** → ③④ 登记不启动。
> 前一刀（calc 搬用户态 + 窗口重贴修复）见 [M3_REPLAY_FIX_v0142.md](M3_REPLAY_FIX_v0142.md)、[M3_B_REVERSE_CONTROL_v0142.md](M3_B_REVERSE_CONTROL_v0142.md)。

---

## 1. 三张表：旧上限 → 新上限（逐项给依据）

| 表 | 旧 | 新 | 依据（不是"随手放大"） |
|---|---|---|---|
| 全局 SHM 对象 `SHM64_MAX_OBJS64` | **8** | **16** | 桌面稳态就贴着 8：`/lib/wm` 自建 2 个（整屏背景快照 2×2 MiB）、`/bin/store` 会 fork 一个 wm 再占 2 个、viewer/browser/calc.elf/store 各 1 个 ⇒ 4 个常驻窗口 + 合成器底盘 = 6，双缓冲应用一进来就满。代价只有 `.bss`：16 × 8216 B ≈ 128 KiB（原 64 KiB），内核 15 MiB 容量闸门当前约 3.8 MB。 |
| WL surface 表 `WL64_MAX_SURFACES64` | **8** | **12** | 同上需求，另加启动期 `/lib/wm` 的演示残留；`user/wm/wm.c` 的 `WM_MAX_SURF`、`gui64.cpp` 的 `DOCK_EXT_MAX` 同步 8 → 12（两处都是"手工镜像"，不跟上就会出现"内核建了、合成器/ Dock 不认"）。`.bss` 12 × 8424 B ≈ 101 KiB（原 66 KiB）。 |
| 合成器映射槽 `WL64_MAX_SLOTS64` | **2** | **6** | **硬依据是地址**：每槽 = 4 MiB（= 单 surface 缓冲上限 `WL64_MAX_PIXELS64 × 4`），映射窗 VA = `USER64_FB_BYTES64 − USER64_FB_DRM_END64`。本批把 `USER64_FB_BYTES64` 由 88 MiB 抬到 **96 MiB** ⇒ 窗 24 MiB ⇒ 正好 6 槽，一个不多。FB 区上方到 KPTI(6 GiB) 还有 936 MiB 空隙，抬 8 MiB 不动任何别的区；`drm64.cpp` 的 `static_assert(≥ DRM_END+16MiB)`、`syscall64.cpp:4476`（≥3840×2160×4）都仍满足。 |

**为什么"只扩表"不够 —— 落点必须一起改（本批真踩到）**：
`wl64_place64()` 对大 surface（> 面板 320×200）一直是**纯屏幕居中** `(fb−w)/2, (fb−h)/2`，**与槽位无关**。
所以 4 个常驻大窗口的落点天然是同一个点 —— 交接单里"第 4 个常驻窗口开不了"的真实现场是**位置全撞在一起**
（不是崩溃、也不是表满）。扩表批因此同时把大 surface 改为**居中 + 按槽位斜向铺开**：
余量 = 屏 − 窗口，第 k 槽偏移 = `余量 × k / (2×(n−1))` ⇒ k=0 仍正中、k=n−1 贴右/下边，
**任何尺寸都不会被裁**、任意两槽落点必然不同。小 surface（≤320×200）**不动**：
面板里只安排 2 个落点、其余槽位刻意复用（`wl64.h` 第 6 条的既有语义，`wl64_test` 的"槽位不同 + 矩形重叠"判据依赖它）。

---

## 2. 改前 / 改后（同一夹具 `win4.py`，判据四条全中才算 PASS）

夹具：开始菜单搜索 `calc` + 回车，连开 **4 个** `/bin/calc.elf`（4 个独立进程 / 4 条 surface / 4 个 shm），
落点全部从串口读，不写死坐标。判据：W1 数≥4、**W2 落点互不相同**、**W3 槽位互不相同**、W4 四个落点中心像素不是壁纸。

| | 有效上限（串口 `[WL64] init`） | 4 条 surface 的 slot / pos | distinct rects / slots | `new_dark_ink` | 结果 |
|---|---|---|---|---|---|
| **改前**（原镜像） | `slots=2 surf_max=8` | `0/490,190` `1/490,190` `0/490,190` `1/490,190` | **1 / 2** | 23,744 | **FAIL**（W2/W3 红） |
| **改后** | `slots=6 surf_max=12 shm_objs=16` | `0/490,190` `1/588,228` `2/686,266` `3/784,304` | **4 / 4** | **53,788** | **PASS** |
| **反向对照**（同一镜像 + `/etc/tbl_small.on`） | `slots=2 surf_max=8 shm_objs=8` `tbl=small(gate)` | `0/490,190` `1/490,190` `0/490,190` `1/490,190` | **1 / 2** | 23,729 | **FAIL**（与改前逐位同款） |

反向对照手法：`mkgate.py` 在**已构建镜像**里新建 2 B 的 `/etc/tbl_small.on`（全镜像字节差异 **29 B**，独立读回 PASS），
内核侧 `wl64_small_tables64()` / `shm64_cap64()` 查**同一个门文件** ⇒ 三张表一起回到旧上限、落点回到纯居中。
**不带这个文件时产品行为就是扩表后的行为。**

新增/变更打点契约：

```
[WL64] init fb=1280x800 panel=… slots=6 surf_max=12 shm_objs=16 out=1 tsc_per_ms=…   ← 编译期表大小
[WL64] tables gate=default (expanded) slots=6 surf_max=12 shm_objs=16                 ← 挂载后一次性：**有效**上限
[WL64] tables gate=/etc/tbl_small.on (small) slots=2 surf_max=8 shm_objs=8            ← 反向对照
[SHM64] cap objs=16 (default)   /   [SHM64] cap objs=8 (legacy gate /etc/tbl_small.on)
[SHM64] create FAILED pid=… reason=object-table-full cap=16 err=4                     ← cap 现在打**有效值**
[WL64] surface create FAILED pid=… reason=table-full cap=12 err=-6                    ← 同上
[WL64] surface create … slot=3 pos=784,304                                            ← 槽位/落点
```

---

## 3. 本批踩到并修掉的三个坑（留痕）

1. **只扩表不够**：见 §1 末段 —— 大窗口落点与槽位无关，扩了槽位也只有一个位置。必须同时改落点。
2. **`[WL64] init` 被 VFS 提示切断**：`wl64_init64()` 在系统卷挂载**之前**跑，
   在拼 `slots=` 时探门会触发一条 `[VFS64] path component not found`，
   把拼了一半的 init 行切成两行（实测 `slots=[VFS64] path component not found path=/etc/tbl_small.on`）。
   ⇒ init 只打**编译期**表大小；门的有效上限改在**第一次建 surface 时**由 `wl64_tables_log64()` 补一行（那时已在挂载后）。
3. **`Edit` 工具会把我写在 C 字符串里的 `"` 转义成 `\"`**（本批踩了 3 次：`wl64.cpp` init 行、`proc64.cpp` 表满日志、`win4.py` 正则）。
   ⇒ 含双引号的代码块一律"先写块文件 + `splice.py` 定点替换 + 落地后 `py_compile`/语法预检"，
   落地后再用 `fixbq.py` 扫一遍 `\\"`（注意仓库里本来就有既有的 `\"` 用法，不能全局替换）。

---

## 4. 表位账（扩完如实报，别默默吃光）

| 项 | 值 | 备注 |
|---|---|---|
| 不重叠的常驻 ring-3 窗口上限 | **6** | = 槽位数；第 7 个会与第 1 个共用槽 0（**已知上限，登记**） |
| 每槽 VA | 4 MiB | = 单 surface 缓冲上限（`WL64_MAX_PIXELS64 × 4`） |
| 映射窗总 VA | 24 MiB | FB 区 96 = 8(fb) + 64(DRM) + 24(wl) |
| 全局 SHM 对象 | 16 | 每进程句柄 4、每进程映射窗 4 槽 × 2 MiB 未动 |
| surface 表 | 12 | `WM_MAX_SURF` / `DOCK_EXT_MAX` 同步 12 |
| 4 个窗口实测占用 | SHM 4 个 / surface 4 条 / 槽 4 个 | `[SHM64] create … live=` 与 `surface create` 逐条对账 |
| 单 surface 上限 | 1,048,576 px = 4 MiB | 未动（`= SHM64_MAX_PAGES64`，被自检断言钉死） |
