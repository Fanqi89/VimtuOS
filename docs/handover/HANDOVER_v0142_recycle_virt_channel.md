# HANDOVER v0.14.2 —— 第二十八批：② 挡点解锁 —— 回收站虚拟项 `ui.desktop.icons` 的 ring-3 读写通道（自有 ABI 54）〔② 仍 6/24〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_ow_panel_notepad.md](HANDOVER_v0142_ow_panel_notepad.md)（第二十七批）。
> 本批证据（scratch）：`rv28_on_d.log`（--expect on 65/65）·`rv28_off.log`（--expect off 44/44 单变量）·`rv28_on_e.log`（复原后 65/65）·`reg28_summary.log` + `reg28_store_min_keep.log`（flake 复跑）· `rv28_*` 保留临时盘/截图（--keep）。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（回归末尾 `QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（ON → OFF 反向对照 → ON 复原）；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`build64/rvirtprobe` **7,584 B** |

**② 仍 6/24（本批零应用搬迁）**：`calc` · `mines` · `notepad` · `taskmgr` · `monitor` · `about` 不变。

### 本批交付：自有 int 0x80 号 **54 `recycle_virt`** —— ring-3 首个能「看到并写回」回收站虚拟桌面项的通道

* **契约（唯一权威 = `kernel/syscall64.h` 的 54 号段）**：`rdi=op`、`rsi=a2`、`rdx=a3`
  * `op=0 list(out_va, cap)`：`cap` 1..32（`RVIRT64_LIST_MAX64`）→ `>=0` = 虚拟项**总条数** n；
    写进缓冲的是前 min(n,cap) 字节，每字节 = kind 0..7（按回收站行序）；`-22 EINVAL`（cap 0 或 >32）；`-14 EFAULT`。
  * `op=1 restore(kind)`：`0` / `-2 ENOENT`（没有该 kind）/ `-22 EINVAL`（kind 越界）。
  * `op=2 delete(kind)`：同上。
  * 其它 op → `-22 EINVAL`；安装介质内核不链 `desktopops64.cpp` → 弱符号 0 → `-38 ENOSYS` + `[SYSCALL] deny`。
* **内核侧只做「校验 + 转发」**：
  * `kernel/syscall64.cpp`：`sc64_recycle_virt64`（三 op 校验+转发）、`case 54`、weak 声明（与 `wl64_*` 同纪律）；
  * `kernel/desktopops64.cpp`：把虚拟行的「还原」「永久删除」抽成 `rec_virt_restore_index` / `rec_virt_delete_index`
    —— **窗口行点击 `rec_restore`/`rec_delete` 与 ring-3 通道共用同一份代码**（语义/打点与开通道之前逐字相同）；
    导出 `desktopops64_vrecycle_count64 / kinds64 / restore64 / delete64`（`kernel/desktopops64.h`）。
* **落盘不走新时机**：`set_cache_sync()` → `cfg64_set_desktop_icons64()` → store64 内存 KV + `mark_change()`；
  磁盘落盘由 GUI 循环 `config64_tick64()`（3 s 后 autosave）或关机 `config64_flush64` 完成（与之前完全一致）。
  carrier = `/store.a` `/store.b`（各 16,384 B；64 B 头 `VSTORE64`/ver/flags/gen/plen/pcrc/hcrc/count + `u8 klen,u8 vlen,key,val`）。
* **为什么不走 /proc**：`/proc` 合成层只认固定名字（`syscall64.cpp` 的 if-chain）、单文件 512 B、**只读**
  —— 这里既要读也要写。**没加任何 /proc 文件**。
* **BOM / 行尾**：探针 `user/apps/rvirtprobe.c`（74 行，新）+ 构建块（build64.sh，**只落 `build64/rvirtprobe`，不进系统卷/内核**）
  + 验收 `tests/recycle_virt_ev.py`（979 行，新）+ ABI 文档（`docs/应用层与系统调用说明.md` 追加 54 号段）。
* **打点契约（新）**：
  * `[RV64] list n=<n> cap=<cap> kinds=<k0,k1,…|->`
  * `[RV64] restore kind=<k> rc=<0|-2>`
  * `[RV64] delete kind=<k> rc=<0|-2>`
  * 被拒：`[SYSCALL] deny nr=54 arg=<16 位大写零填十六进制>`
  * 成功路径照旧带 `[RECYCLE64] restore kind=… name=… n=… desktop=…` / `[RECYCLE64] delete done kind=… name=… n=… permanent=1`（一个字没改）。

### 实机取证（出厂镜像，串口 + 像素 + 宿主侧独立解析）

`tests/recycle_virt_ev.py --expect on --keep` → **65/65 PASS（379 s，rc=0，qemu=0）**：
* 拖 **终端 kind=2** 到回收站 → `[DESK64] drag to recycle idx=2 kind=2 target=1` + `[RECYCLE64] add kind=2 name=终端 n=1 desktop=2 persisted=1`；
* 内核回收站窗口：`files why=open n=0 virt=1`、`geom x=410 y=230 w=460 h=300 client=458x274 row_h=26`、`row idx=0 x=419 y=289 w=442 h=24`、`count n=1 desktop=2`；
* **P1 像素**（row-0 矩形 x=419 y=289 w=442 h=24）：暗像素 **563**（连拍 3 帧同值）、行文字带（上半 12px）**303**（门限 ≥40）；
* probe（终端 `run /bin/rvirtprobe …`，探针由夹具注入临时盘副本的 `/bin/rvirtprobe`）：
  * `list` → `RV54 list rc=1 n=1 kinds=2` + 内核 `[RV64] list n=1 cap=8 kinds=2`；
  * `restore 2` → `RV54 restore kind=2 rc=0` + `[RV64] restore kind=2 rc=0` + `[RECYCLE64] restore kind=2 name=终端 n=0 desktop=3`；
  * `list` → `RV54 list rc=0 n=0 kinds=-` + `[RV64] list n=0 cap=8 kinds=-`；桌面 kinds 回到 {0,1,2}；
* **P2 像素**（关掉并重开回收站窗口后同一矩形）：全高 **373**（空状态「回收站是空的。」余墨）、行文字带 **0**
  （P1 带 303 → P2 带 0，阈值 101.0）；重开后 `[RECYCLE64] files why=open n=0 virt=0`、`count n=0 desktop=3`、零 `row idx=` 行；
* `badop` → `RV54 badop rc=-22` + `[SYSCALL] deny nr=54 arg=0000000000000007`；`badkind` → `RV54 badkind rc=-22` + `…arg=00000000000000C8`；
* 第二次拖 kind=2 → `add kind=2 … n=1 desktop=2 persisted=1`；`list` → `rc=1 n=1 kinds=2`；`delete 2` → `RV54 delete kind=2 rc=0`
  + `[RV64] delete kind=2 rc=0` + `[RECYCLE64] delete done kind=2 name=终端 n=0 permanent=1`；`list` → `rc=0 n=0`；
* `[CONF64] autosave ok keys=`（3 s 延迟落盘）；
* **宿主侧独立解析**（`tools/vpm_pack_win.py` `vol_read` 读临时盘 `/store.a|/store.b`，按世代号取最新有效槽）：
  `cfg.ui.desktop.icons == '0,1|'`，`slot=/store.a gen=5 count=2`；
* **重启（同一临时盘）**：桌面 kinds 恰好 {0,1}（终端 kind=2 已不在）、`files why=open n=0 virt=0`、`count n=0 desktop=2`、`probe list rc=0 n=0`。

### 单变量反向对照（只改 `#define RVIRT64_CHANNEL 1` → `0`，重建 #2）

`rvirt_line.py off` → 整构建（EXIT=0）→ `--expect off --keep` → **44/44 PASS（276 s，rc=0，qemu=0）**：
* `RV54 list rc=-38 n=-38 kinds=-` + `[SYSCALL] deny nr=54 arg=0000000000000000`；**整份日志没有任何 `[RV64]` 行**；
* `restore 2` → `RV54 restore kind=2 rc=-38` + `deny …0000000000000001`；**没有** `[RECYCLE64] restore kind=2`（还原从未发生）；
* `badop` → `RV54 badop rc=-38` + `deny …0000000000000007`；`count n=1 desktop=2` 仍在；
* **虚拟行仍在屏上**：同一 row-0 矩形暗像素 **563**（与 on 的 P1 同值）；
* 宿主解析：`cfg.ui.desktop.icons == '0,1|2'`（`slot=/store.b gen=2`）—— ring-3 写从未发生；
* 重启后：`files why=open n=0 virt=1`、`count n=1 desktop=2`、`probe list rc=-38`、无 `[RV64]`。
⇒ 复现「**看不到也还原不了虚拟行**」。随后 `rvirt_line.py on` 复原 → 整构建 #3（EXIT=0）→ `--expect on` **65/65 PASS（382 s）**、宿主 `'0,1|'`（`slot=/store.a gen=5`）。

### 五套回归（最终出厂镜像，串行，每套后 `qemu=0`；`QEMU_LEFT=0`）

| 套 | 结果 | 耗时 | 备注 |
|---|---|---|---|
| `version64` | **8/8 PASS** | 105 s | |
| `store_min` | **38/38 PASS** | 238 s | **首跑 17/31 + 6 UNVERIFIED（1495 s）**：`[拖角] 第 1/2/3 次：光标没走到右下角 (1086,676)` → `[WM] resize begin 后没有 resize end` ⇒ 判**鼠标位移抖动**；空闲（load 17）带 `--keep` 复跑 **38/38**，**判据未改**、如实记录 |
| `appstore_icon` | **79/79 PASS** | 321 s | |
| `appstore` | **50/50 PASS** | 151 s | |
| `viewer64` | **137/137 PASS** | 404 s | |

`startmenu64_test` 单列不进五套汇总（本轮未改未跑）；**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **② 仍 6/24，本批只解锁挡点、不搬应用** —— 带条件 · 下一批。
   剩的仍是：终端（`sh64_serve64` ABI 替代）、我的电脑=explorer64（244 KB + 缺 5 通道）、设置（202 KB）、
   **回收站（本批通道已绿 ⇒ 前置解决；搬它仍需：真实条目 trash64 语义在 ring-3 重写（getdents64 217 /
   rename 82 跨目录 / unlink 87 / rmdir 84 / mkdir 83）、以及「内核窗口恒列系统卷 `/Recycle`（deskdir64_vol64 →
   vfs64_system_slot64）而 ring-3 路径只落当前卷、无切卷 syscall」）**、dockmenu（弹层无窗口）、hwui（非窗口、进安装内核）、
   附录 A 壳级件（startmenu64/panels64/desktopops64/gui64/locklogin64）。
2. **★ 新登记（本批发现，pre-existing，本批未修）**：把 `g_items[]` 里**排在回收站（idx 1）之前**的桌面图标
   （即 **我的电脑 kind=0**）拖到回收站图标上**不生效**。根因：拖动中 `desktopops64_drag_group64` 把被拖项挪到光标下，
   release 时 `desktopops64_hit64(mx,my)` 按 idx 顺序先命中**被拖项自身**（`gui64.cpp:4349-4350`）→
   `desktopops64_is_recycle_hit64` 返回 -1 → 走 `desktopops64_drag_commit64` 吸附回原位。
   实测串口：`[UI] icon drag idx=0 x=24 y=24` → `cur=47,129` → `[DESK64] snap idx=0 to=24,24 …`（无 `drag to recycle`）。
   排在回收站之后的项（终端 kind=2、文件项）不受影响。**没有改产品行为**（不在本批范围）——
   验收脚本因此拖 **终端 kind=2**（docstring 里写清「**不要把被拖项改回 kind=0**」）。修法（下一批另立）：
   `desktopops64_is_recycle_hit64` 应**按 kind 找回收站图标**而不是先做 first-hit。
3. **两条未定因：只登记、不修、不据此下结论** —— 带条件 · 不排期。
   * 字体墙钟：`_subset_fonts.py:217` 用 fontTools 写 `head.modified`（墙钟）→ 三个字体 .z 长度抖 → 16 B 填充翻转
     （`.rodata/.data : ALIGN(16)` + `g_ring64` 前 15 B 零填）⇒ **跨构建字节不可复现**。
     本批实证：OFF 那次整构建 `kernel64_os.bin` = **3,795,744 B**，ON 两次都是 **3,799,920 B** ——
     **不许拿 bin 大小当证据**（新纪律），本批对照全走串口/像素功能判据。
   * `stop_vm` kill 未 reap：`tests/appstore_icon_test.py:841-855` 的 `except: proc.kill()` 之后不再 wait。
4. **根索引 `HANDOVER.md` 停在第二十三批** —— 只登记、不顺手修。
5. **真值留痕（本批复核，不再改口径）**：
   * 注册表 `kBuiltinApps64` **12 条**；出厂镜像 `entries=15 builtin=12`（12 内置 + 3 扫描 `.lnk`：viewer/browser/mp）；
     `[START64] grid apps=16` = 15 + 夹具注入的 `/apps/store.lnk`；
   * 格 `cells=10`、`sm_pinned_n64()=min(16,10)=10` ⇒ **10/10 满、零空格**；「余量 2」是 8→10 的扩容增量、不是空格；
     **搬 `APP_ID_*` 行不改 bucket（id>0 仍 bucket 2）⇒ 不占格**；只有新增 bucket0/1（新卷应用 / 用户装应用）才会挤掉
     `builtin:settings` 与 `/bin/calc.elf`；
   * 表位 **6/12/16**（窗口 6 / surface 12 / SHM 16）、**第 7 个回落槽 0 = 已知上限**；**页表只在 ③ 动一次，本批没碰**；
   * `/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` 之外 / 无 `cpuinfo` / 单文件 `LX64_PROC_MAX=512 B` ⇒ 逐槽一文件）；
     `meminfo` 首行 ` ram=<MiB>`；
   * taskmgr 只读第一版限制（无结束进程按钮 / `kill(62)` 未接 / 无滚动 / 15 行 / 每秒全量重绘）；notepad 行高 20；
   * `[UI] explorer preview … bytes=` 是目录项字节数；`/Pictures/notes.txt` 是 root 0:0 0644、「双击的文件能存回去」受权限语义约束未做（不许提权）；
   * 给 ③ 的 VA 余量表：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

6. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` /
   moe 非确定 / DMA 四块 / xinhua 焦点分流 / `document.title` / 10 Tab×1 MiB / sina 302；
   4 个应用无各自反向对照（`calc`/`mines`/`taskmgr`/`about`，UNVERIFIED）；`calc` 循环上限 6000；
   数字快捷键 1..8 扩到 10 另立一批（本批没碰）；terminal/settings/explorer 未动；
   「Dock 图标 / 点了不弹窗」不拿本批抵扣。

---

## 3. 唯一待执行入口（四段顺序钉死）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做 ② 的挡点解锁（回收站虚拟项通道）；③④ 登记不启动。**

1. **下一步（回 ②）**：可选 (a) 搬「回收站」到 ring-3（前置通道已绿；同时要处理第 2 节 1 里的
   trash64 语义重写 + 卷身份边界 + 上面的拖拽 hit 顺序缺陷），或 (b) 先修拖拽 hit 顺序小批，或 (c) 按用户裁决。
   票数：**每批最多 2 个应用**；搬前先数 `[START64] grid apps=` 与 `cells=`；数字快捷键另立一批。
2. 每次接线照旧：`build64.sh`（编译块 + 装卷参数）→ `kernel/app64.cpp` 注册表 exec 行（`builtin:x` → `/bin/x.elf`）
   → `tools/fontdemo_pack_win.py`（卷交付）；整构建 → 端到端像素+串口 → 单变量反向对照（逐个撤、逐个复原重建）。
3. 回归五套不退化、每套后 `qemu=0`；flake 纪律照旧（再红先带 `--keep` 复跑再判，别默认 flake、不改判据）；
   `startmenu64_test` 单列；M3 站点判据本轮未跑如实留。

**③ 地址空间（不是「添加」）**：现场核覆盖面，补 UEFI 固件页表下**如实降级面**，BIOS/UEFI 双路径**同一组判据**；
已有 KPTI 双页表**不重做**；零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` **全要重验**；
动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：不写模型名，只写「**滚轮方向 = 拖右侧滑块的方向**」——
下滚→滑块下→画面往上；上滚→滑块上→画面往下；拖拽滑块当基准，滚轮 / PageDown / 方向键向它对齐；
**逐面实测、只改反了的面，不全局翻符号**；范围是系统**所有**带滚动的面。**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件」是**每批硬纪律**（同样不动软件库仓库）。
* **发版 ≠ 欠账清零**：当前 HEAD 已是回归全绿、可回读 sha256 的快照，技术上随时能发一个**如实登记边界**的 0.14.2；
  **但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；
  「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**大任务，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **★ 新纪律（第二十七批只读核查起）**：构建时间戳渗进内核 → 跨构建字节不可复现（16 B 漂移机制已证）——
  **改前/改后对照一律用串口/像素功能判据，不许拿内核镜像字节/CRC 或「余量 N B」打印当证据**，
  也不许把 16 B 漂移读成产品改动效果。
* **组长制**：主 Agent = 组长，独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` /
  `vimtufiles64.*` / `session64.*` / `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` / 两个显式链接清单 /
  `app64.cpp` 的 `APP_ID_TMGR` 行）、整构建、QEMU、取证、回归、提交；
  **队员只做只读核查 / 写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照只能**改这一个开关 + 重建**，不退回老镜像。现有开关：
  `text_line.py ring3|builtin`、`close_line.py <app> fixed|buggy`、`app_line.py <app> ring3|builtin`、
  `sm_grid_line.py expand|shrink`、`ow_np_line.py add|remove`、
  **`rvirt_line.py on|off`（第二十八批，只切 `syscall64.cpp` 的 `#define RVIRT64_CHANNEL` 那一行）**。
* ring-3 三条硬约束：① 第 0..24 行是标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`（bit31..24 是 alpha）；
  ③ 未 `commit` + `wl_display_dispatch` 不上屏。产物 **≤64 KiB**。
* **★ 已踩过的坑（本批新增，下一批直接用）**：
  1. **`syscall64.cpp` 是 CRLF**：改它用保行尾的工具（`scratch/edlines.py`），别让 Edit 把文件混成半 LF
     （本批实测 `4684 CRLF / 0 lone-LF` 才对）。
  2. **拖桌面图标进回收站有空心陷阱**：被拖项在 `g_items` 里若排在回收站之前（我的电脑 kind=0），
     release 时 `hit64` 先命中它自己 → 不进回收站（见第 2 节 2，pre-existing、未修）。验收/测试要拖 **kind=2（终端）**。
  3. **`desktopops64_tick64()` 每 15 tick 把 `ui.desktop.icons` 与 `g_set_cache` 比对、不等就 `apply_set`**：
     任何改虚拟回收站状态的新通道都必须以 `set_cache_sync()` 收尾，否则会被 tick 悄悄改回去。
  4. **`[RECYCLE64] count` 是 `rec_log_count(tag)` 两段拼接**（`tag` + ` n=`），源码里 grep 不到整串；
     重开窗口后 `desktop=` 是**当前桌面项数**（还原后是 3，不是 2）。
  5. **P2 像素判据的口径**：空回收站窗口会画「回收站是空的。」（`text_dim(84,88,96)`，从 `row.y+12` 起笔），
     落在旧 row-0 矩形下半 ⇒ 不能用「整矩形 < P1/3」；本批用**行文字带（上半 12px）< P1 带 /3** + 整矩形 < P1 整。
  6. **测试/夹具从 `run /bin/<probe>` 起 ring-3 ELF**：argv 从 ELF 入口初始栈取（`crt0.S`），
     探针用 `user/lib`（`printf`/`__v64_int80`）+ `user/apps/evshm_demo.ld`（4 GiB + SIZEOF_HEADERS）。
     **不要打进系统卷**：本批 `build64/rvirtprobe` 只落 build64/，由测试注入**临时盘副本**（`VolumeEdit`，`/bin/rvirtprobe` 经
     `vol_alias` 落 `/usr/bin/rvirtprobe`）。
  7. 夹具的 detail 别写 `hit[0] and (…)`；`%` 格式参数里**别把 `str` 和 `tuple` 混着传**
     （本批踩过：`% (rect_note, rect2 + (...))` → `TypeError: %d format: a real number is required, not tuple`）。
  8. 焦点会跟着新开的窗口走：P2 之后最上面是刚重开的回收站窗口，**敲命令前要先 `minimize_all` + 重开终端**。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；改表结构要「先 Read 整块 → 一次 PUT 整块 →
  `git diff` 逐行核」；`kernel/app64.cpp` 是 CRLF 而属主 `eol=lf` ⇒ 提交走**普通 `git add`**；
  PowerShell 里**不要**给 bash 脚本套管道；`Out-File/-Encoding UTF8` 会写 BOM；
  `Select-Object -First N` 会提前关管道杀掉子进程；PowerShell 不支持 heredoc（`<<'PY'`）；
  字符串里套 `$(...)` 会报 `IncompleteDollarSubexpressionReference`。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
