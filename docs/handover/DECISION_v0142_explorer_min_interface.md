# 第三十一批后 · 裁决书：我的电脑 / explorer 搬 ring-3 的「影响面 + 最小接口面」

> 口径：**只裁决、不硬啃、不搬半个、不顺手扩表**（本轮 0 行代码改动、0 次构建、0 次 QEMU；qemu=0；版本仍 0.14.1）。
> 前置：ABI 55 切卷已绿；`recycle_virt_ev --expect off` 补遗 44/44 已收（[HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md)）。
> 方法：4 个**只读**子智能体并行审计（explorer64.cpp 本体 / 盘符表 / getdents+mtime+stat / 入口与注册表）+ 组长复核关键行号。
> 原始报告（scratch = `C:\Users\fanqi\.pi-desktop\scratch\4c0423d9-c283-445f-b92c-e7995d916b2f\`）：
> `explorer64_impact_surface.md`（explorer64.cpp 本体）· `delegations/call_02_D5LsVqC5TwwcJWzOYq1F0897/report.md`（getdents/mtime/stat）·
> `delegations/call_03_pz0TIVlERp2GgmVW3QNi3835/report.md`（入口/注册表）· 盘符表报告（子智能体 031ee9f8 回执，行号见下）。

---

## 0. 一句话裁决

**mtime 不挡**（dir64 记录里已带，0 新接口）· **无 ring-3 入口不挡**（`APP_ID_MYPC=7` + 注册表行 + `app_launch_exec_argv64` 的 argv 通道都已在；
按 recycle 同款「注册表 exec 分派」单变量接线，**0 新 ABI、0 扩表**）·
**盘符表要 1 个新 op**（ABI 55 加 `op=3 info`，数值记录，**同号加 op，不扩表**）·
**getdents 要 1 条续读通道**（>64 条静默截断 ≠ 可接受；**不扩 `FD64_DIR_CACHE=64`**）+ **路径规范化放开 UTF-8/空格**（`FD64_PATH_MAX 64→128` 属扩表，**本轮不批**）。
另：explorer 本体 **4815 行 / 249,451 B**，98 个内核符号里 **≈48 个无 ring-3 等价物**，其中 **5 类跨窗口/内核回调机制**（跨窗口残影 / 拖放落点查询 / 鼠标捕获 / 桌面落点 / USB 热插拔推送）必须**单列裁决**——不做就直接搬 = **搬半个**。

---

## 1. 影响面（实测事实）

### 1.1 explorer64.cpp 本体（组长复核）
* `kernel/explorer64.cpp` **4815 行 / 249,451 B**（`kernel/explorer64.h` 109 行 / 9,256 B）；`build64.sh:179` 编进 `SRCS_DESKTOP`（内核窗口）。
* 代码行构成（非空非注释 4148 行）：纯逻辑/状态/字符串 **2951** · 只打点 688 · 存储/OS 调用 **175** · UI 调用 334。
* **98 个不同内核符号、≈1176 处调用**：`dbg64_*` 709 · `gui64_*` 301（其中 `gui64_tr` 184）· `fs64_*` 40 · `drive64_*` 25 · 鼠标/键盘 15 ·
  `gfx64_*` 13 · `p2ui_*` 12 · `vfs64_*` 9 · `fb_*` 8 · `proc64_*` 7 · `theme64_*` 5 · `font_*` 4 · `app64_*` 4 · `fat64_*` 3 · `cfg64_*` 3 · `session64_*` 2 · `trash64_*` 10 …
* **已有 ring-3 等价物**（例）：dir 50/51/52 · open/read/pread 17 · mkdir 83 / rmdir 84 / unlink 87 / rename 82（跨目录走 `fs64_rename_to64`）·
  openat 257（O_CREAT）· 写 = open(O_WRONLY)+write · ABI 55 current/switch/list · ticks 4 · fork 57 / execve 59 / wait4 61 ·
  wl seat 事件（含右键/滚轮/mods/t_ms）· 文本 raster 34（wl_text_raster）· `wl_surface_*` + 28/30/32/35/36。
* **无 ring-3 等价物 ≈48 个**：`drive64_*`(5) · `trash64_*`(6，含 **put-to-trash 无任何 ABI**) · `fat64_ow_*`(3) · `cfg64_*`(2) · `theme64_tokens64`(1) ·
  `p2ui_*`(5) · `gfx64_*`(3) · `icons64_draw_kind64`(1) · `app64_launch64/run_any64`(2) · `session64_app_*`(2) · `desktopops64_add_file64`(1) ·
  `startmenu64_is_open64`(1) · `gui64 hit_window64/dock_top64/taskbar_h/screen_w/h`(5) · `gui64 capture/mouse_capture/release`(3) ·
  `vfs64` 纯帮手(5) · `fs64_write_at64`（**无 pwrite**）(1) · 字体 advance/width 查询(1，34 号只给覆盖率) · `fs64_is_readonly64` 直读(1)。
* **导出 API 的内核调用者**（搬走后都要新机制）：`explorer64_copy_file64`（deskdir64.cpp:346、terminal64.cpp:2029）·
  `explorer64_fmt_bytes64`（terminal64.cpp:2071-2072）· `explorer64_open64`（gui64.cpp:3473 ← `app_mypc_open64`）·
  `explorer64_open_path64(path,letter)`（desktopops64.cpp:154、gui64.cpp:4474、dockmenu64.cpp:223；**explorer64.h:106 声明 1 参、实现 4537 是 2 参**，老 bug 登记）·
  `explorer64_show_system64/set_show_system64`（settings64.cpp:2547/3591）· `explorer64_rescan64`（usb64.cpp:1636）·
  `explorer64_window64`（gui64.cpp:5617 每秒 invalidate）· `explorer64_drag_paint64`（gui64.cpp:3171 外壳 render 叠画在全窗口之上）·
  `explorer64_selftest64`（kernel64.cpp:1314,1483）· 死导出 4 个（`open_trash64` 0 调用者、`reset64`、`drag_active64`、`drag_rect64`）。
* **验收契约**：16 个测试 grep `[UI] explorer`（165 处）+ 9 处 `[EXPL] selftest`；`tests/explorer64_test.py` 钉几何/打点；
  `tests/status_report.py:1549` grep 字面 `app_mypc_open64() { explorer64_open64`（改接线时同批改成「断言新分派」，不是删/放宽）。
* **功能清单 25 项**（逐项「可搬/要机制」）：此电脑卡片(要盘符表) · 目录浏览(可) · 左侧导航(要盘符表) · 面包屑(可) · 后退/前进/上级+16 历史(可) ·
  滚动/翻页(滚动条拖拽要鼠标捕获) · 排序=**无**（后端原生顺序） · 选择/框选/Ctrl+A(可) · 双击打开(目录可；`.vap`→`app64_launch64` **无**；`.elf`→spawn 可；
  路由表 `kExpRoute` 1352-1403 → /bin/viewer、/bin/peload、/bin/store、/bin/notepad.elf) · 右键菜单(UI 可) · 复制/剪切/粘贴(读/开/写可；**无 pwrite**；跨卷可；FAT32 USB 覆写 `fat64_ow_*` 无) ·
  重命名 F2(82 可) · 两步确认删除(→ `trash64_put64` **无 ABI**) · 回收站视图(trash64_* 无 ABI；可像 recycle.c 在用户态重写) · 新建文件夹/文件(83 / openat 257 可) ·
  属性面板(size/kind/mtime：dirent 可，单路径 stat 的 mtime 缺) · 拖到文件夹(82 可，同卷) · **拖到桌面**(`desktopops64_add_file64` **无**) · **拖拽残影叠在全窗口之上**(无) ·
  **USB 热插拔重扫**(无推送) · show_system 开关(cfg64 无 ABI) · 多卷进入/同步(ABI 55 字母 only) · 打开方式对话框(session64/app64 应用列表无 ABI) · 只读卷门控(drive readonly 无直读 ABI) · 文本预览(可)。
* **构建 / 装载面**：**64 KiB 上限只卡 `evshm_demo.ld` 那类小映像**（recycle/notepad/taskmgr/monitor/about/calc/mines 全 <64 KiB）；
  ELF64 加载器另有**大映像**路径（`kernel/elf64.cpp:496-506` mode 1/2）——先例：`build64/viewer.elf` **128,712 B**（`user/viewer/build_viewer.sh` + `viewer64.ld`，
  经 `/apps/image-viewer.lnk` → app_launch → appload），browser 4.6 MB。**explorer.elf 走大映像不需要改加载器**，只需新构建块 + 装卷映射（仿 viewer）。
  它不是「64 KiB 门」挡的（handover 里「244 KB」指的是源码 249 KB，不是 ELF 上限）。

### 1.2 跨窗口 / 外壳机制（无等价物 → 单列裁决，不做 = 搬半个）
* **拖动残影叠在全部窗口之上**（`explorer64_drag_paint64`，gui64.cpp:3171）：单 surface 内做不到。
* **拖放落点查询**（`gui64_hit_window64` / `dock_top64` / `taskbar_h` / `startmenu64_is_open64`，explorer64.cpp:4111-4115）+ **拖到桌面**（`desktopops64_add_file64`，:4333）：无 ABI。
* **鼠标捕获**（滚动条 thumb 拖拽 3056-3111、框选越界）：`gui64_capture_mouse64/mouse_capture64/release_mouse64`；kernel wl64 **没有 grab**。
* **USB 热插拔重扫推送**（`explorer64_rescan64` ← usb64.cpp:1636）· **show_system 开关**（cfg64）· **打开方式应用列表**（session64/app64）· **`.vap` 启动**（app64_launch64）。
* **会话 / 任务管理器 / Dock**：`session64` 只看内核 `Window`（ring-3 窗口不会被存/恢复——现状对所有已搬应用一致，登记）；`taskmgr` 窗口列表/结束任务只枚举 gui64 `Window`；
  ring-3 窗口经 wl 注册 Dock 运行项（app_id=NONE，不与固定项合并；每按一次 = 新进程新窗）。

---

## 2. 四条轴的裁决

### A) 盘符表 —— **是挡点；最小接口 = ABI 55 加 1 个 op（不扩表）**
* **现状**：ABI 55 只有 `op=0 current()`（返回盘符 ASCII）、`op=1 switch(letter)`（0 / -2 / -22）、`op=2 list(out,cap)`（cap≤32，**只给可浏览盘符字母**、返回可浏览总数 n）；
  `VOL64_CHANNEL` 门控整号（`syscall64.cpp:4626`）；打点 `[VOL64] current|switch|list`。另有间接线索：`/proc/mounts` **单行**（卷由 `lx64_proc_root_drive64`（syscall64.cpp:1000-1013）取**系统卷/第一个可浏览卷**、**不随当前卷变**；粗类 `vimtufs2|vfat`、ro/rw；syscall64.cpp:1015-1035）、
  `statfs(137)` **只当前卷**（1390-1490）。
* **内核 explorer 此电脑页实际要**（drive64.h:74-98 `DriveInfo64`；drive64.cpp:148-512 扫描规则；explorer64.cpp:830-871, 605-629, 2947-3008, 3336-3386）：
  `letter / present / browsable / fs 串 / name / total_kb / free_kb / total_known / free_known / readonly / usb_rw / system / fskind / skip(ESP|NOFS|NOSLOT) / slot / fatvol / vol / disk / part`
  → 画卡片（名称、容量条、可用/共、fs、只读）、不可浏览灰卡片（ESP/未识别）、左侧导航每卷一行、状态栏当前卷容量。
* **缺口**：ring-3 拿不到 fs 串、name、total/free（除当前卷切过去）、只读、不可浏览卡片、slot/fatvol/vol、原始条目数 `drive64_count64()`。
* **最小接口（裁决）**：**ABI 55 加 `op=3 info(idx_or_letter, out_va)`**，写一条**定长数值记录**（建议 ≤48 B 打包 LE）：
  `u8 letter, fskind, skip, flags{browsable,system,readonly,total_known,free_known,usb_rw,present}; u32 disk, part; u64 start_lba, sectors, total_kb, free_kb; u8 slot, fatvol; i8 vol`（布局以实现时头文件为准）。
  遍历上界直接用既有 `DRV64_MAX_ENTRIES=24`（**不新增表**）；总条目数可用 `op=2 list` 的返回值（可浏览数）+ op=3 遍历到 `present=0` 或另给哨兵；名称/中文 fs 串由 ring-3 按 `fskind/skip` 本地化映射（内核中文串不进 ABI）。
  错误码沿用本号风格：非法 op/越界 -22、用户指针越界 -14（`user64_range_ok64`）、通道关 -38；走 `drive64_info64`（会刷实时容量）时照 op=2 用 `panic64_watchdog_pause64/unpause` 包裹；加一条打点（如 `[VOL64] info idx= … letter= … fskind= … total_kb= … free_kb= …`）供验收。
  **同号加 op、op 0/1/2 逐字节不变**（旧调用方 volprobe/vol_switch_ev 不受影响）；**不改 drive64.cpp / vfs64 / fs64**；反向对照仍由 `vol_line.py off` 整号门控覆盖（新 op 自动 -38）。
* **不采用**：① 0 新 ABI 的退化方案（只有可浏览盘符字母 + 逐卷切过去 statfs 拿容量）→ 丢不可浏览卡片/fs 串/只读/非当前卷容量 = **搬半个**；
  ② 把 op=2 改成记录列表（破坏 `VP55 list rc=2 letters=CD` 判据）；③ 新 `/proc` 文本节点（把文本变成 ABI、动 proc 白名单，更散）。

### B) getdents 细节 —— **是挡点；最小接口 = 1 条续读通道 + 路径规范化放开（扩表项单列、本轮不批）**
* **ABI 50/51/52 契约**（syscall64.h:270-322；syscall64.cpp:3511-3599）：记录 = 12 B 定长头 `u16 name_len; u8 kind; u8 rsvd; u32 size; u32 mtime` + name + NUL（无 padding；最长 44 B）；
  `DIR64_BUF_MIN64=64`、`DIR64_BUF` 上限 1024（`g_dir64_page64`）、批 ≤ `DIR64_MAX_BATCH64=32` 条；`open` 返回 fd ≥3（当前卷，绝对/相对）；
  `read` 返回写入字节数 / 0=EOF / 负错误码（-22 cap<64、-14、-9，另有 -20 由 `fd64_readdir64` 传播；-24 EMFILE 属 `dir_open` 错误码）；`kind` 只有 1=文件 / 2=目录（符号链接折叠；目录 size 恒 0）；无 `.`/`..`；dotfiles 会列出；无排序（VimtuFS2=inode 序；FAT/ISO=盘序）。
* **>N 截断（真挡点）**：`fd64_readdir64` 首次读就把全目录快照成 **`FD64_DIR_CACHE=64` 条**（fd64.cpp:81, 1253-1296），第 65 条起**静默丢弃**（无错误、无标志；仅内核串口 `[VFS64] ls: truncated at max=64`）；
  游标=一次性快照（长命 fd 列表陈旧；无 rewind/offset；第二个 fd 仍取前 64）；同时最多 **`FD64_DIRC_MAX=4`** 个目录句柄有缓存（第 5 个开始读 → -EMFILE）。
  **>64 的目录（据代码注释/工具；实盘入口数本轮未逐个 stat 验证=UNVERIFIED）**：`/bin` **77**（fd64.cpp:76）、`/tcc/include` **95**（fd64.cpp:80，实为 `/usr/lib/tcc/include` 别名）——**会真丢条目**；`/System/icons/system` 干净构建 **63**（21 种×3 尺寸，`tools/make_iconpack.py:62-82`，在限内；build/icons 残留 @48 才 84）、`/System/icons/apps` 33、`/Wallpapers` 8、根 26。
  内核 explorer 却用 `fs64_list64(..., 1, &cursor)` 无界游标（`explorer64.cpp:1065-1110`，guard 1<<20；只存前 64 条但计数是全量）。
* **路径规则（真挡点，比截断更常踩）**：`fd64_norm_path64`（fd64.cpp:351）把空白当分隔符（`:354` 去前导、`:360` 遇空白即止 → `"a b"` 静默变 `"/a"` 再 -ENOENT），**对任何 `<0x21`（非空白控制字节）或 `>0x7E` 的字节直接 -EINVAL**（fd64.cpp:369）→ **名字含空格或中文（如 `新建文件夹`）ring-3 一律打不开**；
  路径净长上限 **62 字节**（`FD64_PATH_MAX=64`，`n+1>=cap` 即拒）；`rename` 却允许 127 字节路径 → 「能建不能开」。典型 CJK 路径 `/home/vimtu/Desktop/新建文件夹` = 35 B（**不受 64 上限卡**，只受字节白名单卡）。
* **最小接口（裁决）**：
  1. **续读通道 B1**：加 **1 条私有 ABI（新号）或 1 个 op**，语义 = 按游标向**既有** `fs64_list64(vol, path, &one, 1, &cursor)` 取下一页（入参 path + 起始 index，返回总条数 + 本页 ≤32 条 `Dir64Ent64` 记录；或先 count 后逐页）。
     ~40–60 行 `syscall64.cpp` + 头文件常量/文档 + 单变量开关（照 54/55 模式：`#define` + deny/ENOSYS 反向对照）；**0 行 FS 代码**；**不扩 `FD64_DIR_CACHE`（64）/`FD64_DIRC_MAX`（4）**（扩 64→96/128 仍会被更大目录打穿，且是纯扩表）。
     验收：`/bin` 77、`/tcc/include` 95 能取全（总条数=真实条数）；`/System/icons/system` 干净构建 63 条（<64，在限内；只有 build/icons 残留 @48 时才 84）；与 dir64 50/51/52 并存、旧行为逐字节不变。
  2. **路径 B2**：`fd64_norm_path64` **接受 UTF-8 与空格**（只改校验，**不是扩表**，随 B1 同批可做）；
     `FD64_PATH_MAX 64→128` 是**扩表**（+64 B × `FD64_OPEN_MAX=64` = **+4 KB .bss**）→ **本轮不批**，登记；若验收确有 >62 字节路径需求再另立小批写清增量。
  3. **登记不顺手改**：ISO 的 mtime 恒 0 是 `iso966064_stat64` 硬编码（iso9660_64.cpp:318，dirent 里其实有真值 :137）→ 内核侧小修，另立。
* **不采用**：扩 `FD64_DIR_CACHE`（纯扩表、治标不治本）；用多次 `dir_open` 拼（永远拿前 64）。

### C) mtime —— **不是挡点；0 新接口**
* `sc64_dir_read64` **对每条**做 `fs64_stat64(pvol, parent/name)` 填记录 +8 的 mtime（syscall64.cpp:3537-3565，失败填 0 不假装）；
  VimtuFS2 真值（`vfs64.cpp:6203`；v2 卷为 0）· FAT32 真值（`fat_pack_time`，2 秒粒度）· ISO/ext4/`/sys` 恒 0（**内核 explorer 同样是 0**）。
* 编码 = `(year-2000)<<26 | month<<22 | day<<17 | hour<<12 | min<<6 | sec`，0=未知（vfs64.h:62）；内核 `vfs64_time_str64/unpack` 仅内核 → ring-3 自己 5–10 行解码（recycle.c 已自绘文字）。
* 详情视图列（Date modified/Type/Size，explorer64.cpp:3161-3189）与属性日志（`props … mtime=`，783-802）用 dirent 即可复刻。
* **唯一缺口**：**单路径 stat 无 mtime**——Linux `stat 4/5/6/262` 的 `lx64_fill_stat64_ex`（syscall64.cpp:1496-1507）先整块 144 B 清 0，只填 dev / ino（恒 1）/ nlink(1) / mode（含 S_IFDIR|S_IFREG）/ uid / gid / size / blksize / blocks → **`st_mtim` 恒 0**（`st_ino=1`；也没有 explorer 的 vap/elf/text 分类）。
  但属性面板若只对**当前列表里的条目**（dirent 已有 size/mtime/kind）→ 0 新接口；要「任意路径属性」才需 1 个只读 stat op（~30 行转发 `fs64_stat64`）——当前验收无此判据，**裁决：按 dirent 做，不新增**。
* 性能注记（不改）：每条 `dir_read` 一次 stat + `fd64_readdir64` 对 0 字节项 stat，64 条 = 1 次 ls + ≤64 次路径解析（每句柄一次缓存）——不是挡点。
* `kind`（vap/elf/text/bin）ring-3 用 `open+read` 8 字节嗅探或按扩展名（内核 `kExpRoute`/`exp_assoc` 本来就是用户态逻辑）——不是挡点。

### D) 无 ring-3 入口 —— **不是挡点；最小接线 = 1 行 exec + 1 个分派函数（0 新 ABI、0 扩表）**
* **现状**：`APP_ID_MYPC=7` 已存在（gui64.h:38）；**注册表行已有**：`kernel/app64.cpp:520`
  `{ "我的电脑", "My Computer", "builtin:mypc", "mypc", "mypc computer explorer files", APP_ID_MYPC, 1, 0, 0, 0 }`；
  `app_mypc_open64()` = `explorer64_open64()`（gui64.cpp:3473）——**没有** `/bin/explorer.elf`，也**没有**注册表 exec 分派。
* **全部入口**（最终都汇到 `app_mypc_open64()` 或 `explorer64_open_path64`）：开始菜单固定格/全部应用/搜索（`builtin:mypc` → `app_launch_exec64` 的 builtin 分支 gui64.cpp:3912 → `app_mypc_open64`）·
  Dock 固定项 app=7（gui64.cpp:2335；**注意 `dock_reg_launch64` 在 `exec[0]=='/'` 时已直接 `app_launch_exec64`**，gui64.cpp:2312-2331）·
  数字热键 `'2'`（startmenu64.cpp:1027、kDigitApp[1]=APP_ID_MYPC :2009）· 桌面 kind=0 双击（gui64.cpp:4451；desktopops64.cpp:131 右键打开）· 会话恢复（session64.cpp:28）。
  **路径打开 3 处**：gui64.cpp:4474（桌面文件双击 → `explorer64_open_path64(path,letter)`）· desktopops64.cpp:154（右键打开）· dockmenu64.cpp:223（「打开文件所在位置」）；
  `explorer64_open_trash64()` **0 调用者**（死导出）；`explorer64_rescan64` 是 usb64.cpp:1636 的内核内部调用。
* **argv 通道已存在**：`app_launch_exec_argv64(exec, arg1, via)`（gui64.cpp:3903-3968）→ `appload_push(exec,arg1,via)`（gui64.cpp:3852）→ `proc64_start_elf64_argv64(pid, exec, av, 2)`（gui64.cpp:3797-3801）；`app_launch_exec64` 只是 1 参壳（gui64.cpp:3972-3974）；用户侧 `user/lib/crt0.S:10-44` 组 argc/argv；
  **先例**：`user/apps/notepad.c:718-730`、`user/viewer/viewer.c:449-450` 都读 `argv[1]`。→ `open_path64(path, letter)` 的最小映射 = **arg1 传路径**（letter 可由路径/当前卷推，或 `--trash` 作模式串）；无参 = 此电脑。
  **单实例唤醒/路径转发**无任何机制（现状：每次 `app_launch_exec*` = 新进程；已搬应用都是多开）→ 裁决：**接受多开**（或另立 IPC 小批，不顺手做）。
* **最小接线（裁决，照 recycle 第三十一批同款单变量模式）**：
  1. `gui64.cpp` 的 `app_mypc_open64()` 改「查注册表 `APP_ID_MYPC` 的 exec：以 `/` 开头 → `app_launch_exec_argv64(ex, arg, "mypc")`；否则（`builtin:mypc` = 单变量反向对照）→ 原 `explorer64_open64()`」；
     所有入口（桌面 kind=0 / Dock / 开始菜单 / 搜索 / 右键 / 会话 / 数字热键 2）**自动汇入**（与 recycle 完全同构）。
  2. `kernel/app64.cpp:520` exec `builtin:mypc` → **`/bin/explorer.elf`**（**只改这一行 = 反向对照开关**，照 `scratch/rc_line.py` 写 `explorer_line.py`）。
  3. `build64.sh` 新增 explorer.elf 构建块（**大映像**，仿 `user/viewer/build_viewer.sh`+`viewer64.ld`，**不是** 64 KiB 小映像门）+ 打包器映射装卷 `/bin/explorer.elf`。
* **0 扩表的核对**：行保持 `id=7` → 开始菜单 bucket 判定 `id<0` 才进 bucket 0（startmenu64.cpp:560-563）⇒ **bucket 2 不变**、`[START64] grid apps=15` / `apps n=15` / `cells=10` **不变**（夹具 store.lnk 时 apps=16）。
  搬前计数真值：`kBuiltinApps64` **12 行** · 出厂 **15**（12 + 3 个扫描 `.lnk`；4 个种子 .lnk 中 text-editor 与 builtin 第 10 行去重）· `cells=10`（2×5，theme64.h:183-184）·
  `sm_pinned_n64()=min(15,10)=10`（满）。**不加新 APP_ID、不加新行、不扩 `SESS64_APP_ID_MAX=10`、不扩 Dock pins、不扩 startmenu 格。**
* **已知会红的契约（同批改「断言新分派」，不是放宽）**：`tests/status_report.py:1549` grep 字面 `app_mypc_open64() { explorer64_open64`；
  `[APP] mypc opened/closed` 打点必须由 ring-3 应用照原格式打（多测试 grep）；`EXPL` 几何/打点（explorer64_test.py 钉死）与 `[UI] explorer *` 165 处（16 个测试文件）。
* **必须单列决策（不做就不搬）的联动**：session 恢复（ring-3 窗口不入 session64）；taskmgr 窗口列表/结束任务（只枚举 gui64 Window）；
  Dock 运行项不与固定项合并（每次新进程）；gui64 的 `APP_ID_MYPC` 特例（4596 窗口尺寸 cfg、4843 地址栏光标区、5617 每秒 invalidate、`explorer64_window64`）要删/迁；
  内核 5 处 `explorer64_*` 调用者（copy_file64 / fmt_bytes64 / selftest / rescan64 / show_system64）与 5 类跨窗口机制（§1.2）。

---

## 3. 不顺手扩表清单（本轮一个都没动；要动须另立小批并写清增量）
`DRV64_MAX_ENTRIES=24` · `VFS64_SLOT_MAX=4` · `VOL64_LIST_MAX64=32` · `FD64_DIR_CACHE=64` · `FD64_DIRC_MAX=4` · `FD64_OPEN_MAX=64` · `FD64_MAX=32` ·
`FD64_PATH_MAX=64`（改 128 = **+4 KB**）· `WL64_MAX_SURFACES64=12` / wl 映射窗 24 MiB（6×4 MiB 已满）· `DOCK_EXT_MAX=12` / `DOCK_RUN_MAX` ·
`kBuiltinApps64` 12 行 · `THEME64_SM_TILE_COLS×ROWS=10` · `SESS64_APP_ID_MAX=10` · `APP_ID_*` 枚举 · `FD64_NAME_MAX=32` / `VFS64_NAME_MAX=31`。
（运行期：每个 ring-3 explorer 实例占 1 个 wl surface 槽 + 1 个 Dock ext 运行槽；多开受既有槽上限约束，不扩。）

---

## 4. 下一步（建议；本轮不执行）
裁决：**不直接开「搬 explorer」整批**。若用户批准，先做一批「explorer 公共前置接口批」（各带单变量开关 + 反向对照 + 端到端串口/像素 + 复原重建 + 五套回归）：
1. ABI 55 加 `op=3 info`（盘符表；同号加 op、0 新表）；2. 1 条 dir64 续读通道（B1；不扩 `FD64_DIR_CACHE`）+ `fd64_norm_path64` 接受 UTF-8/空格；
   （`FD64_PATH_MAX 64→128`、ISO mtime 修复**不顺手做**，要就单列）。
3. 然后才是「搬 explorer」批：先逐项裁决 §1.2 的 5 类跨窗口机制 + session/taskmgr/dock/status_report/打点契约，再动 `user/apps/explorer.c`。
**若不做接口批直接搬 = 丢不可浏览卡片/fs 串、>64 目录列不全、CJK/空格名打不开、拖到桌面/残影/鼠标捕获/USB 刷新缺失 → 搬半个，本裁决不同意。**

---

## 5. 本轮做了什么 / 没做什么
* 做：4 个只读子智能体 + 组长复核关键行号 → 本裁决书；更新 [HANDOVER_v0142_recycle_port.md](HANDOVER_v0142_recycle_port.md) §2/§3 指向本裁决。
* 没做：**0 行代码改动**（只有文档）· **0 次构建** · **0 次 QEMU（qemu=0）** · 未扩任何表 · 未改版本号 / 未打 tag / 未发 Release / 未动软件库仓库。
* 证据口径：本轮无新串口/像素日志（无 QEMU）；所有事实为源文件 **file:line** 引用 + 4 份只读子智能体报告（见文首 path）。
  未编译验证项已注明（如 `DriveInfo64` 的打包记录尺寸按字段布局推算，实现时以头文件为准）。
