<!-- 本裁决书 = docs/handover/DECISION_v0142_explorer_ring3_gate.md（第三十五批 · 只读门禁核查） -->

# DECISION v0.14.2 —— 第三十五批：explorer 搬 ring-3 的「≤64 KiB 门禁」与「能否一次搬完整」核查

> 需求源：[HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md) §3「下一刀 = explorer 搬用户态批」。
> 前置：[DECISION_v0142_explorer_min_interface.md](DECISION_v0142_explorer_min_interface.md)（第三十二批）·
> [DECISION_v0142_explorer_crosswin.md](DECISION_v0142_explorer_crosswin.md)（第三十四批接口面）。
> **本批 = 只读门禁批：0 行代码改动、0 次构建、0 次 QEMU（`qemu=0`）、0 扩表、不动 `FD64_PATH_MAX`。**

---

## 0. 结论（两道门禁）

| 门禁 | 判定 | 一句话 |
|---|---|---|
| **A. ≤64 KiB 常规装载区** | **可过（不是挡点）** | 常规 `/bin/*.elf` 路（主程序装载区 4GiB..4GiB+64KiB）确实装不下，但**大映像路已存在且有先例**（`/bin/viewer` 128,712 B、`browser.elf` 4,685,080 B、`/bin/httpsprobe` 867,512 B）；mode 由 ELF 头决定，**无路径白名单**。 |
| **B. 能否一次搬完整** | **不通过** | `kernel/explorer64.cpp`（4,815 行 / 249,451 B）对内核的依赖里有 **4 个硬接口缺口** + 一大片**只能用户态重写**的 GUI 工具箱 + **同批必改**的契约耦合；剪掉了就不是 explorer。 |

**本批裁决：核不过 -> 如实登记挡点，不搬半个、不拆半批。** 不写 `user/apps/explorer.c`、不动 `kernel/app64.cpp:1284` 自检、不动 `tests/status_report.py`、不改 83 处 `[UI] explorer` 打点、不扩表。

---

## 1. 门禁 A（≤64 KiB）事实

* 真实来源不是"ELF 规格"，而是**主程序装载区**：`kernel/usermode64.h:38-39` 的 `[USER64_CODE_VA64=4GiB, USER64_STACK_VA64=4GiB+64KiB)`；
  等价宏 `kernel/elf64.cpp:126 ELF64_LEGACY_BYTES64 = USER64_STACK_VA64 - USER64_CODE_VA64`，判据在 `kernel/elf64.cpp:510-514`：
  段全落在 4GiB..+64KiB -> **mode 0**（老装载区）；否则 ET_EXEC -> **mode 1（大映像，原样）**、ET_DYN 且 span>64KiB -> mode 2
  （`kernel/elf64.cpp:496-543`；大映像带 `[USER64_MMAP_VA64=4GiB+576KiB, USER64_LOADER_BIG_TOP_VA64=4GiB+1008MiB)`，`usermode64.h:73/92-93`）。
  大映像的实际上限：文件大小 = 文件系统上限 512 MiB（`elf64.cpp:80-81/1100`）、映像跨度 4096 页 = 16 MiB（`elf64.cpp:125-128`）。
* **常规路**上有 11 条 `assert len(d) <= 65536`（`build64.sh:960/1002/1043/1084/1125/1166/1210/1255/1300/1344/1388`，各管一个产物）
  + 打包期门 `tools/fontdemo_pack_win.py:115`（`if len(d) > 65536: return None`，硬编码 9 条路径清单 `:103-107`）。
  explorer 走这条路必然超限（仅 viewer 的 32.9 KB 源码产物就 128,712 B）。
* **大映像路先例（已进树、已上屏、已有端到端）**：`/bin/viewer` = `build64/viewer.elf` **128,712 B**，由 `user/viewer/build_viewer.sh:56-57`
  用 `-T user/viewer/viewer64.ld` 链接（基址 `0x100090000`，`viewer64.ld:22`），自检在 `build_viewer.sh:60-104`：**没有 64 KiB 断言**，
  判的是 PT_LOAD 落 `[BIGLO=0x100090000, BIGHI=4GiB+998MiB)`、禁 PT_DYNAMIC/PT_INTERP、逐页 W^X；装卷走 `tools/viewer_pack_win.py`
  （`build64.sh:2228-2231`），交付纪律 `probe64.py --mode mid` 断言内核二进制里搜不到它（`build64.sh:2225`）。
  另一条大映像先例：`browser.elf` 4,685,080 B（musl + `0x100090000`，`tools/browser_build_win.sh:4/22/48/59/112/126`）。
* **结论**：门禁 A 不是挡点；但「explorer 尺寸的大映像」**没有先例**（先例是 128 KB 与 4.68 MB 两个量级），需要新增
  `build64.sh` 构建块（照 `user/viewer/build_viewer.sh` / recycle 块 `build64.sh:1170-1213`，把 `:1142` 的 `LO,HI=4GiB..+0x10000`
  换成 viewer 的 BIGLO/BIGHI 并删掉 `:1166` 那条 `<= 65536`）+ **单开一条 packer 路径**（`fontdemo_pack_win.py:103-107/115/145-155`
  无法纳入 >64 KiB 的 explorer）+ 串进 sysdisk 链（`build64.sh:2066-2231`）+ `probe64 --mode mid`。这些是机械活，**不是**本批的挡点。

---

## 2. 门禁 B：**不能一次搬完整** —— 4 个硬接口缺口（有调用点、有内核实现、无 ring-3 等价物）

| # | 缺口 | explorer 调用点 | 内核实现 | 为什么 ring-3 现在做不到 |
|---|---|---|---|---|
| 1 | **`.vap` 应用启动**（exe/关联/双击可跑文件） | `kernel/explorer64.cpp:2693 app64_launch64(full)` · `:2538/:2833 app64_run_any64(...)`（注释 `:2400/:2536` 明写 = VAP64/ELF 自动分派） | `kernel/app64.cpp:1-5/25/69`（VAP64 头解析 + `user64_run_blob64`）· `:358` 按魔数分派 | ring-3 `execve` **只装 ELF**（`kernel/syscall64.cpp:4515`）；仓内没有 VAP64 的用户态装载路径 |
| 2 | **删除 = 移入回收站** | `kernel/explorer64.cpp:2120 trash64_put64(vol, full, moved, sizeof(moved))`（语义注释 `:1967`） | `kernel/trash64.cpp:261`（同卷 rename + 写 `/Recycle/.meta/<n>.txt` 的 `orig=`，`trash64.cpp:197/215`） | ABI 54 `op=6 to_recycle` **只登记未实现**（`kernel/syscall64.h:401`）；`syscall64.cpp` 里 `trash64_` 0 处 |
| 3 | **配置位 / 语言位** | `kernel/explorer64.cpp:831`、`:873 cfg64_explorer_show_system64()`（+ `gui64_tr` 语言选择，全文件 **184 处 `gui64_tr(`**） | `kernel/config64.cpp:843-844`（`ui.explorer.show_system`）· 语言位 `gui64.cpp:159/802` | `syscall64.cpp` 里 `cfg64_`/`config64_` **0 处** —— 读不到也写不了 |
| 4 | **FAT32 U 盘覆写（另存/写入）** | `kernel/explorer64.cpp:1738 fat64_ow_begin64` · `:1746 fat64_ow_write64` · `:1749 fat64_ow_commit64` | `kernel/fat64.cpp:1306/1448/1503` | `syscall64.cpp` 里 `fat64_ow_` **0 处**，无 ABI |

（已核旁证：`grep -n 'cfg64_|config64_|trash64_|fat64_ow_|VAP64' kernel/syscall64.cpp` -> **0 行**。）

### 2.1 非阻塞但必须**重写**的面（纯用户态，量级大）

* 主题令牌 `theme64_tokens64`（`explorer64.cpp:2611/3455/3489/3534/4368` → `kernel/theme64.cpp:366`）；
* 圆角/描边/阴影 `gfx64_fill_round64/stroke_round64/shadow64`（`:2332-2356/3913-3914` → `kernel/gfx64.cpp:181/189/430`）；
* 弹层/文字/圆形 `p2ui_popup64/text64/line_h64/fill_circle64`（`startmenu64.cpp:238/293/331/333`）与图标几何 `icons64_draw_kind64`（`:3284` → `icons64.cpp:796`）；
* `vfs64_*` 5 个纯帮手（`explorer64.cpp:399-4160`）；
* **184 处 `gui64_tr(` 的双语串表**、**83 处 `[UI] explorer` 打点逐字照抄**（本轮实测：`[UI] explorer` **83 次 / 82 行**；另 `[UI] exp layout`×2、`[APP] mypc opened/closed/reset`×3 在 `:4513/:4623/:4640`、`[EXPL] selftest`×2）；
* 窗口/绘制基座：`gui64_*` 调用 **298 处**（`gui64_tr` 184 + `invalidate` 44 + `window_alive` 40 + 其它 30 余），全部要换成 `wl` surface + shm + 自绘
  （已搬应用的样板= `user/apps/recycle.c:141-260` 自己写 `rc_fill/rc_frame_rect/rc_blend/rc_text`；`user/viewer/viewer.c` 自带 `user/lib/font64.c`）。
  explorer 还带**预览窗（第二个窗口）**（`explorer64.cpp:1577-1588`）——每实例 2 个 surface，`WL64_MAX_SURFACES64=12` 不扩。

---

## 3. 「不搬半个」的边界（为什么不能先剪一版）

按 §2 缺口，如果硬把 `explorer64.cpp` 剪成 ring-3：

* 不做 ① → 双击 `.vap` / 关联启动全失效（exe 路由 `app64_launch64` 是 explorer 的主干功能）；
* 不做 ② → 删除变成直删或按钮无反应（回收站链路断）；
* 不做 ③ → 「显示系统分区」开关与语言切换对 explorer 全部失效；
* 不做 ④ → FAT U 盘「另存/写入」必失败（`usbwrite64_test` 的 `[UI] explorer usbfat overwrite … ok` 判据红）。

这就是**功能退化**，等价于「重画一遍窗口但功能倒退」= 搬半个。**不批。**

---

## 4. 下一刀：最小前置批（建议 3 批，逐批各自整构建 + 单变量反向对照 + 复原 + 回归；都不扩表、不动 FD64_PATH_MAX）

* **P1「explorer ring-3 最小前置接口批」**（小、纯接口，沿用 `op 分派 + 只校验转发 + 单变量 #define + -38` 纪律）：
  1. `ABI 54 op=6 to_recycle`（裁决书 §3 早列的带条件项，现在条件成熟：explorer 真要用）；
     或改成**用户态 put**（rename(82) + 写 `/Recycle/.meta`，~100 行，属"仅用户态实现"）——二选一须先裁。
  2. **cfg 只读口**（`ui.explorer.show_system` + 语言位）——最小 1 个 op 的只读 ABI。
  3. **FAT 覆写**：要么开 ABI（`fat64_ow_*` 三个 op），要么**裁定降级**并在 UI 如实失败（登记为带条件）。
  4. **`.vap` 启动**：裁定「新 ABI」/「用户态 VAP64 装载器」/「带条件不做（双击 .vap 如实失败）」。
* **P2「用户态 GUI 工具箱/重写样板」**：theme tokens + gfx 圆角/阴影 + p2ui 弹层 + icons 几何 + 双语串表 —— 先落一份能过像素判据的样板块。
* **P3「explorer 搬用户态主批」**：`user/apps/explorer.c` 主体 + 大映像构建块（§1）+ **同批必改契约**：
  * `kernel/app64.cpp:520` 那行 exec → `/bin/explorer.elf`（单变量反向对照 = **只把这一行改回 `builtin:mypc`**）；
  * **`kernel/app64.cpp:1284` 自检字面断言**（`builtin:mypc` -> 新字面；不改就 `[APPREG64] selftest FAIL mask=4`）；
  * `tests/status_report.py` **10 个 cap / 52 处扫描面**（逐条：`cap_fat_readonly:276-277`、`cap_fs_bigfile:685/697`、`cap_multivol:721/737`、
    `cap_explorer_ui:1540-1571`（**`:1549` 字面钩子 `app_mypc_open64() { explorer64_open64`**、`:1550` `explorer64_selftest64()` in kernel64.cpp）、
    `cap_fileops_ui:1579-1608`、`cap_explorer_adaptive:2791-2794`、`cap_ext4_gui:3863/3880`、`cap_usb_storage:1122`、`cap_usb_storage_rw:1231`、`cap_usb_ehci:1204`）；
  * 内核 10 个符号调用者（`gui64.cpp:2335/3473/3912/4451/4474`、`desktopops64.cpp:131`、`startmenu64.cpp:1027`、`session64.cpp:28`、
    `kernel64.cpp:1314/1483`、`settings64.cpp:239`、`terminal64.cpp:1111`、`usb64.cpp:1636`、`dockmenu64.cpp:223`、`deskdir64.cpp:346`）+ 4 个死导出；
  * tests 面：`[UI] explorer` **16 文件 / 171 处**、`[APP] mypc` **14 文件 / 25 处**；
    不可放弃的端到端：`explorer64_test.py:599 [EXPL] selftest PASS`、`:633-634 thispc + [APP] mypc opened`、`:707 enter letter=C: ok`、
    `:709` 状态栏计数 == 终端 ls、`:799-805 view=details rows=`、`:860-863 run hello.elf + route spawn`；`viewer64_test.py:692-693/710/716/728/777`。
  * 文档面：`docs/应用层与系统调用说明.md`（:48/65/803/813/1763/3054/3070/3371-3373/3389/3428/3666-3677/4211-4220/4263/4281/4381/4418-4420/4459-4469）·
    `docs/项目状态总览.md`（:29/683/3853/4408/4410/4596/4607/4640/4925/4984/5079-5085/5145/5305/6260-6266/6779/6802）· `docs/内核边界与架构规则.md:60/87/114`。
  * 旧内核实现 `kernel/explorer64.cpp` 与已搬 7 个 app 的**共存期**一致（`build64.sh:179-180/:209/:1489-1490/:1577-1578` 仍在链上；calc/mines/taskmgr/notepad 搬走后也没删）。

---

## 5. 反向对照口径（P3 才用，先写死在这里免得走样）

单变量开关 = **`kernel/app64.cpp:520` 的 exec 列**（只把 `/bin/explorer.elf` 改回 `builtin:mypc`）：

* **正向（ring-3）**：`[APPREG64] launch exec=/bin/explorer.elf`（`gui64.cpp:3881`）→ `[APPREG64] appload exec=/bin/explorer.elf pid=… kind=elf rc=0`（`:3826`）
  → `[ELF64] load path=/bin/explorer.elf`（`elf64.cpp:1366/:1412`）→ 新 `surface create` → ring-3 应用逐字打 `[APP] mypc opened` / 83 处 `[UI] explorer …`；
  **无** `[APP] mypc opened` 的内核版本来源（`explorer64.cpp:4623` 不再被调）。
* **反向（builtin:mypc）**：**有** `[APP] mypc opened/closed/reset` + `[EXPL] selftest PASS` + 83 处 `[UI] explorer …`；
  **无** `[APPREG64] launch exec=/bin/explorer.elf`、**无** `appload … kind=elf`、**无** `[ELF64] load path=/bin/explorer.elf`、**无**新 surface；
  且 `[APPREG64] selftest PASS` 必须仍过（`app64.cpp:1284` 同批改字面断言，否则 mask=4）。
* 判据强度只加不减；`/bin/explorer.elf` 走大映像 -> `[ELF64] load … layout=1`（mode 1），这也是一条可判的见证。
* 样板口径：`HANDOVER_v0142_taskmgr_port.md:44`（改回 `builtin:tmgr` ⇒ `[UI] tmgr` 0→387、无 `[TMGR] ver=1`、新 surface 0、ink 5363 ⇒ 9/9 PASS）·
  `HANDOVER_v0142_mines_port.md:41`（改回 `builtin:mines` ⇒ `[APP] mines opened diff=0`、无 `[MINE] ver=1`、无新 surface、new_dark_ink=25,139）。

---

## 6. 本批做了什么

* **只读**：三份只读子智能体核查（尺寸/门禁 · 依赖缺口 · 契约影响面）+ 主 Agent 抽查复核（§2 四个硬缺口的调用点/内核实现/ring-3 缺失、`[UI] explorer` 计数 83 次/82 行、`gui64_tr(` 184、`explorer64.cpp` 4815 行/249,451 B、`viewer.elf` 128,712 B）。
* **两份文档**：本裁决书 + `HANDOVER_v0142_recycle_port.md`（§1/§2/§3 更新），单独一个提交。
* **0 行代码、0 构建、0 QEMU（`qemu=0`）、0 扩表**；不动 `kernel/app64.cpp:1284`、不动 `tests/status_report.py`、不改 83 处打点、不写 `user/apps/explorer.c`。
