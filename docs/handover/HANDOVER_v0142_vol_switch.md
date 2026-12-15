# HANDOVER v0.14.2 —— 第二十九批：② 挡点解锁 —— 无切卷 syscall（自有 ABI 55 `vol`）〔② 仍 6/24；连续两批 0 搬运〕

> 版本真源 `build64.sh:106` = **`"0.14.1"`**；**未打 tag、未发 Release**；已发布附件与软件库仓库（VimtuOS-Software）未动。
> 前序：[HANDOVER_v0142_recycle_virt_channel.md](HANDOVER_v0142_recycle_virt_channel.md)（第二十八批）。
> 本批证据（scratch）：`vol29_on.log`（--expect on **36/36**）·`vol29_off.log`（--expect off **32/32** 单变量）·`vol29_on_final.log`（**开机 sigdemo panic 的那次失败轮，--keep 串口在 `%TEMP%\vimtu64_vol55_o72c_49m`**）·`vol29_on_final2.log`（**同镜像复跑 36/36**）·`reg29_summary.log`。
> 附的 GitHub 首页 / 旧 Release 页 / 软件库 README / api 根 / bing 页脚都是**过期快照**，只作背景、不作现状。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump；`v0.14.2` 只是**批次名**） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（`QEMU_LEFT=0`） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |
| 镜像 | 本批 **3 次整构建全 `EXIT=0`**（ON → OFF 反向对照 → ON 复原）；`sysdisk.img` **45,711,872 B**、ISO **100,681,728 B**、`build64/volprobe` **7,512 B** |

**② 仍 6/24 —— 连续两批（第二十八、二十九）0 搬运是实情**，不许包装成「已收口」。
本批只做「无切卷 syscall」这一条公共前置（我的电脑/explorer 与回收站同时缺的通道）；不搬应用、不写 ② 已收。

### 本批交付：自有 int 0x80 号 **55 `vol`** —— ring-3 首个能读/切「当前卷」的通道

* **契约（唯一权威 = `kernel/syscall64.h` 的 55 号段）**：`rdi=op`、`rsi=a2`、`rdx=a3`
  * `op=0 current()` → `>= 'A'..'Z'`（大写字母码，67='C'）= 当前卷盘符；`0` = 没有可浏览卷；
  * `op=1 switch(letter)`（'A'..'Z' 或 'a'..'z'）→ `0` 成功；`-2 ENOENT`（没这个盘符/不可浏览/激活失败）；`-22 EINVAL`（不是字母）；
  * `op=2 list(out_va, cap)`（cap 1..32）→ `>=0` = 可浏览卷总条数 n（写前 min(n,cap) 个盘符字节，按盘符表顺序，如 `"CD"`）；`-22 EINVAL`（cap 0/>32）；`-14 EFAULT`；
  * 其它 op → `-22 EINVAL`。
* **内核只做「校验 + 转发」**：`syscall64.cpp` 的 `sc64_volume64` + `case 55` + `#include "drive64.h"`；
  切卷 = `drive64_activate_letter64(letter)`（→ VimtuFS2 卷走 `fs64_activate64` → `vfs64_activate_slot64`）——
  **与内核终端 `vol D:` 同一条路径**（不新增卷策略、不碰盘符表）；`switch`/`list` 期间 `panic64_watchdog_pause64` 暂停看门狗。
  **drive64.cpp 两个内核都链 ⇒ 强引用（不是 weak）**。
* 单变量反向对照开关：`#define VOL64_CHANNEL`（`syscall64.cpp`；0 → `case 55` 直接 `-38` + `[SYSCALL] deny`）。开关脚本 `scratch/vol_line.py on|off`。
* **没做成 /proc 文件**（合成层只认固定名字、512 B、只读）；没有路径级卷前缀（`"D:/x"` 仍不认）；**当前卷是全局状态**（不是 per-process，与终端 `vol` 同语义）。
* 交付面：`kernel/syscall64.{h,cpp}`（36 + 92 行）、`build64.sh`（volprobe 构建块 45 行，**只落 `build64/volprobe`、不进系统卷/内核**）、
  `user/apps/volprobe.c`（新 86 行）、`tests/vol_switch_ev.py`（新 832 行）、`docs/应用层与系统调用说明.md`（55 号段）、本交接单。
* **打点契约（新）**：`[VOL64] current letter=<C|-> code=<n>` · `[VOL64] switch letter=<L> rc=<0|-2>` · `[VOL64] list n=<n> cap=<cap> letters=<C,D|->`；
  切卷照打 drive64 既有 `[DRV64] activate letter=D: … ok|FAILED reason=…`（VimtuFS2 卷另带 `[VFS64] activate slot=…`）；
  被拒 `[SYSCALL] deny nr=55 arg=<16 位大写零填 hex>`。
* 探针打点：`VP55 cur rc=<rc> letter=<C|->` · `VP55 list rc=<n> letters=<CD|->` · `VP55 recy rc=<rc>`（dir_open("/Recycle")）·
  `VP55 switch letter=<L> rc=<rc>` · `VP55 marker rc=<fd> bytes=12`（只在最后一次 /Recycle 打得开时写 `/Recycle/vp_mark.txt` = `volprobe-55\n`）· `VP55 done=0`。

### 实机取证（出厂镜像；串口 + 像素 + 宿主侧独立解析）

`tests/vol_switch_ev.py --expect on --keep` → **36/36 PASS（192 s，rc=0，qemu=0）**：
* 夹具：disk0 = sysdisk 临时副本（`VolumeEdit` 注入 `/bin/volprobe` mode 0755）；**disk1 = 宿主侧造的 MBR + 48 MB FAT32**（`Fat32Builder`，clusters=96736、spc=1）——
  用 FAT32 当 D: 的关键原因：FAT 卷 `fs64_activate64` **不动 vfs64 当前槽** ⇒ 当前卷是 D: 时 `run /bin/volprobe` 仍能从 C: 装 ELF；
  若用 VimtuFS2 D:，`vfs64_read_at64` 会按当前槽读 → `run` 就起不来了（写进测试 docstring）。
* 启动表：`[DRV64] letter=C: disk=0 part=2 fs=VimtuFS2 …` 与 `[DRV64] letter=D: disk=1 part=1 fs=FAT32 …` 都在。
* `run /bin/volprobe D C` 的串口链（逐条 PASS）：
  `[VOL64] current letter=C code=67` + `VP55 cur rc=67 letter=C` ·
  `[VOL64] list n=2 cap=8 letters=C,D` + `VP55 list rc=2 letters=CD` ·
  `VP55 recy rc=3`（C: 上 /Recycle 打得开）·
  `[DRV64] activate letter=D: fatvol=0 disk=1 lba=2048 ok` + `[VOL64] switch letter=D rc=0` + `VP55 switch letter=D rc=0` ·
  `[VOL64] current letter=D code=68` + `VP55 cur rc=68 letter=D` · **`VP55 recy rc=-2`**（当前卷是 D: ⇒ /Recycle 打不开 = ring-3 路径只落当前卷）·
  `[DRV64] activate letter=C: slot=0 disk=0 lba=32584 ok` + `[VOL64] switch letter=C rc=0` + `VP55 switch letter=C rc=0` ·
  `VP55 cur rc=67 letter=C` · `VP55 recy rc=3`（切回又打得开）· `VP55 marker rc=3 bytes=12` · `VP55 done=0`。
* 终端 `vol`（内核既有命令交叉核对）：`[VOL] list n=2 current=C:`。
* **P1 像素**（打开内核回收站窗口）：`[RECYCLE64] files why=open n=1 virt=0`（ring-3 落的 vp_mark.txt 成了真 /Recycle 条目）、
  `[RECYCLE64] row idx=0 x=419 y=289 w=442 h=24`、行矩形内暗像素 **317**（≥40，3 帧同值）。
* **宿主侧独立解析**（`vpm_pack_win.vol_read` 读临时 disk0）：`/Recycle/vp_mark.txt` 存在且字节 == `b"volprobe-55\n"`（12 B）。

### 单变量反向对照（只改 `#define VOL64_CHANNEL 1→0`，重建 #2）

`vol_line.py off` → 整构建（EXIT=0）→ `--expect off --keep` → **32/32 PASS（129 s，rc=0，qemu=0）**：
* 先终端 `vol D:`（**内核既有路径**，通道关也能切）→ `[VOL] switch letter=D:` + `[DRV64] activate letter=D: … ok`；`vol` → `[VOL] list n=2 current=D:`；
* `run /bin/volprobe C`：
  `[SYSCALL] deny nr=55 arg=0000000000000000` + `VP55 cur rc=-38 letter=-` · `deny …0000000000000002` + `VP55 list rc=-38 letters=-` ·
  `VP55 recy rc=-2`（当前卷 FAT D:，无 /Recycle）· `deny …0000000000000001` + `VP55 switch letter=C rc=-38` ·
  `VP55 cur rc=-38 letter=-`（第 2 次）+ `VP55 recy rc=-2`（第 2 次）· `VP55 done=0`；
  **整份日志没有 `VP55 marker`、没有 `[VOL64]` 行**；`vol` 仍报 `current=D:`（切卷从未发生）；
  回收站窗口 `[RECYCLE64] files why=open n=0 virt=0`（没文件）；宿主 `vol_read("/Recycle/vp_mark.txt") == None`。
⇒ 复现「**ring-3 路径只落当前卷、拿不到系统卷**」。之后 `vol_line.py on` 复原 → 整构建 #3（EXIT=0）。

### 复原后复核 + 一次**开机 panic**（如实记录）

* 复原（build #3）后首跑 `--expect on` **失败在 boot**：`[GUI64] ready` 没出现（544 s 超时）。串口里是**内核 PANIC**：
  `[PANIC] cpu exception 14 err=0000000000000003 rip=FFFFFFFF801BF7F7 cs=0000000000000008 rflags=0000000000010046 rsp=0000000007017E68 cr2=000000010000020A`（串口原行；在 `%TEMP%\vimtu64_vol55_o72c_49m\serial.log:1814`，`vol29_on_final.log` 里只有 traceback 引用该路径）
  → addr2line：rip = **`sig64_sys_rt_sigprocmask64`**。发生时机 = **开机内核自检 `sigdemo`（pid=17，/sig64.elf）**，紧接
  `[SIG64] sigreturn pid=17 sig=2 rip=0x000000010000020A` 之后的一次 `rt_sigprocmask(SIG_BLOCK, …)`：
  **内核 `sig64_copy_to_user64` 往用户代码页（RX，0x10000020A）写 8 字节 → 内核态 #PF（err=3 present+write）→ PANIC**。
  根因（静态）：`user64_range_ok64(va, n)` **只校验"落在用户窗口"，不校验该页可写**；`sig64_copy_to_user64` 的
  `STAC→写→CLAC` 对**存在但只读（RX）**的用户页仍会 #PF，而内核 fault 处理不修 → panic（同类风险对所有"往用户指针写"的 syscall 都成立）。
* **与本批改动无关**：panic 发生在桌面之前（`sigdemo` 属内核开机自检），而当轮 **55 号一次都没被调用**；
  `git diff` 只动了 `case 55` / `sc64_volume64` / `#include "drive64.h"` / 探针构建块。**同镜像（build #3）复跑 `--expect on --keep` → 36/36 PASS（134 s，qemu=0）**
  ⇒ 判**偶发（1/5 boot）pre-existing**，**未修、只登记**（下一批建议：`sig64_copy_to_user64` 加"页可写"检查或改用 safe-copy；`sigdemo` 的那次调用为何拿到代码页地址也待查）。

### 五套回归（最终出厂镜像，串行，每套后 `qemu=0`；`QEMU_LEFT=0`）

| 套 | 结果 | 耗时 |
|---|---|---|
| `version64` | **8/8 PASS** | 109 s |
| `store_min` | **38/38 PASS** | 238 s |
| `appstore_icon` | **79/79 PASS** | 319 s |
| `appstore` | **50/50 PASS** | 147 s |
| `viewer64` | **137/137 PASS** | 401 s |

起跑/回归前各自报负载（构建前 36/56/39、验收前 16/12/11、复跑 2、回归前 38/`LOAD_BEFORE=31`）。
`startmenu64_test` 单列不进五套汇总（本轮未改未跑）；**M3 站点判据本轮未跑**（没动浏览器），如实留。

---

## 2. ★ ② 未收口项（逐条标「带条件 · 下一批」，一条都不许写成已收）

1. **② 仍 6/24，连续两批 0 搬运** —— 带条件 · 下一批。剩：终端（`sh64_serve64` ABI 替代）、我的电脑=explorer64（244 KB + 缺通道）、
   设置（202 KB）、回收站、dockmenu（弹层无窗口）、hwui（非窗口/进安装内核）、附录 A 壳级件（startmenu64/panels64/desktopops64/gui64/locklogin64）。
2. **两块挡点的「影响面 + 最小接口面」（本批按要求先列，只做了第 2 块）**：
   * **A) trash64 语义在 ring-3 重写**（搬回收站窗口时做）——**最小接口面 = 0 条新内核 ABI**（55 号已补卷身份；dir64 50/51/52、rename 82 跨目录、
     unlink 87、rmdir 84、mkdir 83、open/read/write 都在）。要逐条对齐的语义（缺一条就是「搬半个」）：
     list（读 `<vol>/Recycle`、**跳过 `.meta` 点目录**、按 name 读 `/Recycle/.meta/<name>.txt` 的 `orig=`/`type=` 两行，缺 meta 时 meta_ok=0 不假装）／
     restore（按 orig **跨目录 rename**；**目标已存在 → 拒绝不覆盖**（why=exists）；原父目录没了 → why=noparent）／
     purge（**有界递归：深度 ≤4、节点 ≤96**，超界如实 why=budget 并保留未删部分）／empty（逐条 purge + fail 计数）／
     常量：`TRASH64_LIST_MAX=64`、`TRASH64_NAME_MAX=FS64_NAME_MAX`、`TRASH64_DIR="/Recycle"`、`TRASH64_META_DIR="/Recycle/.meta"`、`TRASH64_META_EXT=".txt"`。
     边界：ring-3 以 uid 1000 跑，`/Recycle` 只在**系统卷** boot-ensure（`trash64_boot_ensure64(fs64_current_vol64())`，0777）；**不要试图 mkdir**（root 才能 `/` 下建目录）；
     只读卷（FAT/ISO）上的删除由 fs64 如实 `-EROFS`；ring-3 dir64 枚举**>64 条目会截断**（`FD64_DIR_CACHE`）。
     工作量 ≈ 400–600 行 C。
   * **B) 卷身份边界** —— **本批已交付 ABI 55**。仍留边界（如实）：
     当前卷是**全局**（非每进程）；explorer 的 `exp_sync_volume()` 每刷新一次会把当前卷拉回它正在浏览的盘符（一边浏览 D: 一边 ring-3 切卷会被拉回——搬 explorer 那批处理）；
     无路径级卷前缀（`D:/x` 不认）；A:/B: 不存在、被跳过的条目（ESP/未知/卷槽满）不占字母；`VFS64_SLOT_MAX=4` 个 VimtuFS2 卷槽；
     FAT32 卷只读（切到 FAT 后 ring-3 路径也落在 FAT 上）。
3. **★ 新登记（本批发现，pre-existing，本批未修）**：**开机自检 `sigdemo` 偶发内核 PANIC**（1/5 boot，同镜像复跑即过）——
   `sig64_copy_to_user64` 往**存在但只读（RX）的用户代码页**写 → 内核态 #PF(err=3) → `[PANIC] cpu exception 14 … rip=sig64_sys_rt_sigprocmask64 cr2=0x10000020A`。
   根因：`user64_range_ok64(va,n)` 只查"用户窗口"，不查页可写；同类风险对所有"往用户指针写"的 syscall 成立。复现串口：`%TEMP%\vimtu64_vol55_o72c_49m\serial.log`（--keep）。
   **不改判据、不当成产品退化**；下一批另立修复（加页可写检查 / safe-copy + 查 `sigdemo` 为啥传了代码页地址）。
4. **两条未定因：只登记、不修、不据此下结论** —— 带条件 · 不排期（字体墙钟 → 16 B 漂移；`stop_vm` kill 未 reap）。
5. **根索引 `HANDOVER.md` 停在第二十三批** —— 只登记、不顺手修。
6. **真值留痕（原样，不再改口径）**：注册表 `kBuiltinApps64` **12 条**；出厂 15 条（12 内置 + 3 扫描 `.lnk`）；`[START64] grid apps=16` = 15 + 夹具注入 `/apps/store.lnk`；
   `cells=10`、`sm_pinned_n64()=min(16,10)=10` ⇒ **10/10 满、零空格**；「余量 2」是 8→10 扩容增量、不是空格；**搬 `APP_ID_*` 行不改 bucket（id>0 仍 bucket 2）⇒ 不占格**；
   表位 **6/12/16**、**第 7 个回落槽 0**；**页表只在 ③ 动一次，本批没碰**；`/proc` 四条事实（合成层只认固定名字 / 无 `/proc/<pid>` 之外 / 无 `cpuinfo` / 单文件 `LX64_PROC_MAX=512 B`）；
   taskmgr 只读第一版限制；notepad 行高 20；「双击的文件能存回去」受权限语义约束未做（不许提权）；
   给 ③ 的 VA 余量表：

   | 区间 | 基址（VA） | 大小 | 备注 |
   |---|---|---|---|
   | 用户窗口（ELF/栈/brk/mmap） | `0x1_0000_0000` (4 GiB) | 1008 MiB | 顶 = `0x1_3F00_0000` |
   | 空隙 | `0x1_3F00_0000` | **16 MiB** | 窗口顶 → FB 底 |
   | framebuffer 映射 | `0x1_4000_0000` (5 GiB) | 8 MiB | `fb_map` |
   | DRM 映射窗 | `+8 MiB` | 64 MiB（8 槽 × 8 MiB） | 顶 = `+72 MiB` |
   | **wl surface 映射窗** | `+72 MiB` = `0x1_4480_0000` | **24 MiB（6 槽 × 4 MiB，已用满）** | 顶 = `+96 MiB` |
   | 空隙 | `0x1_4600_0000` | **904 MiB** | wl 窗顶 → KPTI |
   | KPTI 共享入口区 | `0x1_8000_0000` (6 GiB) | — | 硬天花板 |

7. **原样留下一批**（不许写成已收）：qq `rip=0xFFFFFFFF` / ifeng `rip=0x100153B61` / csdn `page2_ink=20` / moe 非确定 / DMA 四块 / xinhua 焦点分流 /
   `document.title` / 10 Tab×1 MiB / sina 302；4 个应用无各自反向对照（`calc`/`mines`/`taskmgr`/`about`，UNVERIFIED）；`calc` 循环上限 6000；
   数字快捷键 1..8 扩到 10 另立一批；terminal/settings/explorer 未动；「Dock 图标 / 点了不弹窗」不拿本批抵扣；
   **`我的电脑 kind=0` 拖进回收站不生效（drag_group64 → hit64 先命中自身 → snap）**：仍只登记不修（验收夹具别改回 kind=0）。

---

## 3. 唯一待执行入口（四段顺序钉死）

四段：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（进行中，6/24）** → ③ 地址空间 → ④ 页面滚轮。
**本批只做 ② 的挡点解锁（ABI 55）；③④ 登记不启动。**

1. **下一步（回 ②）**：搬「回收站」窗口到 ring-3（前置 ABI 54 + 55 已绿；按第 2 节 2.A 的语义清单一次搬完，`/Recycle` 只读目录 + 有界递归，
   用 55 号切到系统卷；同时把 `我的电脑 kind=0` 拖拽 hit 顺序缺陷与 sigdemo panic 各自另立小批或同批登记）。
   每批最多 2 个应用；搬前先数 `[START64] grid apps=` 与 `cells=`（**别拿「数格子」当门槛**：搬 APP_ID 行不占格）。
2. 接线照旧：`build64.sh`（编译块 + 装卷参数）→ `kernel/app64.cpp` 注册表 exec 行 → `tools/fontdemo_pack_win.py`；整构建 → 端到端 → 单变量反向对照。
3. 回归五套不退化、每套后 `qemu=0`；flake 纪律：再红先带 `--keep` 复跑再判，别默认 flake、不改判据；`startmenu64_test` 单列；M3 站点判据未跑如实留。

**③ 地址空间（不是「添加」）**：补 UEFI 固件页表下**如实降级面**，BIOS/UEFI 双路径**同一组判据**；KPTI 双页表**不重做**；
零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool` 全要重验；动前先核 **wl 窗 24 MiB 与 KPTI 不冲突**（窗顶 `0x1_4600_0000` → KPTI `0x1_8000_0000` 余 904 MiB）。

**④ 滚轮**：只写「**滚轮方向 = 拖右侧滑块的方向**」；拖拽滑块当基准，滚轮 / PageDown / 方向键向它对齐；**逐面实测、只改反了的面，不全局翻符号**；范围是系统所有带滚动的面。**两段各自单独整构建。**

---

## 4. 发版口径（防压缩后误判）

* 版本真源仍 **0.14.1**，**未打 tag、未发 Release**；`v0.14.2` 只是**批次名**。
* 「不打 tag、不发 Release、不碰已发布附件」是**每批硬纪律**（同样不动软件库仓库）。
* **发版 ≠ 欠账清零**：当前 HEAD 已是回归全绿、可回读 sha256 的快照，技术上随时能发一个如实登记边界的 0.14.2；
  **但用户没明确说发就不发，别自己动 `VIMTUOS_VERSION`**。

---

## 5. 硬纪律

* 每段**单独整构建**、QEMU **独占串行**，失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、**不动软件库仓库**；「开始菜单自动收编 / Dock 图标 / 弹窗 / 全仓体检」是**另一条**，不混进来。
* **禁止编造串口/像素/PASS 数**，未知写 `UNVERIFIED`，**禁止改期望值凑绿**，**每步只回一行现象**。
* **构建时间戳渗进内核 → 跨构建字节不可复现**（16 B 漂移机制已证）：改前/改后对照一律串口/像素功能判据，
  **不许拿内核镜像字节/CRC 或「余量 N B」打印当证据**（本批三次构建 bin 3,804,080 / 3,799,936 / 3,804,096 各自漂，不当证据）。
* **组长制**：主 Agent = 组长独占枢纽集成（`build64.sh` / 装卷脚本 / `app64.cpp` / `syscall64.cpp` / `vimtufiles64.*` / `session64.*` /
  `theme64.h` / `startmenu64.cpp` / `explorer64.cpp` / 两个显式链接清单 / `app64.cpp` 的 `APP_ID_TMGR` 行）、整构建、QEMU、取证、回归、提交；
  **队员只做只读核查 / 写互不重叠的新文件**（Bash 收回），不碰枢纽、不跑构建/QEMU、不提交、不改期望值。
* 单变量反向对照开关清单：`text_line.py`、`close_line.py`、`app_line.py`、`sm_grid_line.py`、`ow_np_line.py`、
  `rvirt_line.py on|off`（第二十八批）、**`vol_line.py on|off`（第二十九批，只切 `syscall64.cpp` 的 `#define VOL64_CHANNEL` 那一行）**。
* ring-3 三条硬约束：① 0..24 行标题栏，内容从 `y=25` 起画；② 颜色 `0xFFRRGGBB`；③ 未 `commit` + `wl_display_dispatch` 不上屏；产物 **≤64 KiB**。
* **★ 已踩过的坑（本批新增）**：
  1. **`Select-Object -First N` 会把管道提前关掉、把 python 杀在写盘之前**（本批：给文档追加 55 号段用 `| Select-Object -First 2`，
     输出打了「INSERTED」但 `git status` 没变 —— 文件根本没写）。要么不接 `-First`，要么重定向到文件。
  2. **python 输出重定向到文件时 stdout 变 gbk**，打印 `⇒`/中文会 `UnicodeEncodeError`：重定向时加 `PYTHONIOENCODING=utf-8`（或用 `> $null` 前设它）。
  3. **想拿"当前卷 = D:"做验收，第二块盘必须是 FAT32（不是 VimtuFS2）**：`fs64_activate64` 对 VimtuFS2 会 `vfs64_activate_slot64`，
     `vfs64_read_at64`（elf64 装载）就按新槽读 → `run /bin/x` 找不到 C: 的文件；FAT32 只改 `g_cur`、不动 vfs 槽，`run` 照常可用。
     造盘：`tests/fatread64_test.py` 的 `Fat32Builder`（PART_LBA=2048/PART_SECTORS=98304/SPC=1）+ 512B MBR（一栏 `[4]=0x0C`）。
  4. **终端 `run` 是同步的**（等子进程退出，最长 120 tick-秒）；探针/夹具想验"跑完"就 grep `[TERM] run redir path=/bin/<probe>`。
  5. **`[VOL] switch letter=D: slot=-`**（FAT 卷 slot 打印为 `-`）与 `[VOL] list n=<n> current=<C:> slots=4` 是两个不同格式（别按同一条 grep）。
  6. **`[DRV64] activate letter=D: fatvol=0 disk=1 lba=2048 ok`**（FAT）与 `… slot=0 disk=0 lba=32584 ok`（VimtuFS2）字段不同 → 用前缀 + `.*\bok\b` 匹配。
  7. **开机自检 `sigdemo` 偶发内核 panic**（见第 2 节 3）：见 `[PANIC] cpu exception 14` 先 addr2line 真因（`scratch/addr2line.sh`），
     别急着当产品退化，也别当 flake 无脑复跑 —— 先确认 panic 阶段是不是在桌面之前。
* 老坑：`Edit` 的 `PUT` 行号会漂（先 Read 再 PUT，PUT 完立刻 grep）；`syscall64.cpp` 是 CRLF（用 `scratch/edlines.py` 保行尾，本批实测 4776 CRLF / 0 lone-LF）；
  PowerShell 里不要给 bash 脚本套管道；`Out-File -Encoding UTF8` 会写 BOM；PowerShell 不支持 heredoc；字符串里套 `$(...)` 会报错。
* `git push` 被挡时走 Git Data API：**三处 sha 必须 MATCH 才 PATCH**，父不是远端 main 就停手。
