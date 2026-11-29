# HANDOVER v0.12.13 · ready —— 用户 15 项实机缺陷批修（含 1 项 UNVERIFIED）

- 日期：2026-11-29
- 版本串：`0.12.13`（`build64.sh` 唯一真源）· 内核 `kernel64_os.bin` = **3,644,784 B**
  （v0.12.12 为 3,614,480 B，**+30,304 B**）
- 本单性质：**收尾封存单**。14 项已交付并有判据，1 项（真机亮屏无画面）只修到可修的两条
  根因，**仍需真机 `[FB64]` 两行**才能定论 → 本单明确标 **UNVERIFIED**。
- 关联单：`HANDOVER_v01212_ready.md`（窗口被壁纸盖住 + 装载提速 + .exe 现状）
- 关联需求原文：`C:\Users\fanqi\Desktop\问题修复.txt`（15 条，本轮逐条对账见 §7）
- **已发版（本单封存时）**：tag **`v0.12.13`** = `d3f52037fa331f0d6080f85c4bf77fea74e2fdf6`（指向 `b2897405`）
  · Release **`462317918`**
  · ISO 98,174,976 B `sha256:88df7d207b53c33d38442c589d5ab8038015a7257df9e73aca7687d01c925e84`
  · IMG 47,400,960 B `sha256:485482f514eafce1ae51cb67bb58a97cb96989121ba2681ade900bdc2c91d743`
  · **v0.12.12 旧附件 id/size/digest/updated_at 逐条未动（脚本 PASS）** · 远端 main == HEAD（tree readback 14823 entries bad=0）

---

## 0. 【必读】这轮最大的一条经验：**"代码写好了" ≠ "功能存在"**

本批 15 项里有 6 项是"代码明明在、调用链却根本不通"：

| 现象 | 真相 |
|---|---|
| 新建文件夹 100% 失败 | 菜单在、`vfs64_mkdir64` 在，**名字校验**把 UTF-8 默认名拒了 → 只留 `rc=65535` |
| 滚轮完全无效 | gui64 的滚轮**分发是对的**，explorer 窗口**根本没挂 `on_wheel`** → 事件被静默丢弃 |
| 滚动条拖不动 | 绘制在、点击翻页在，**thumb 拖拽状态从来没实现**，而 move 事件只在捕获期投递 |
| 多选拖动只动一个 | 选中集合（`g_selmap`）在，**drop 侧从未读过它**；且按下时先把多选塌缩成单选 |
| 锁屏壁纸跟着桌面变 | 锁屏 `wall_surface64()` 就一行 `return gfx64_wall_surface64(w,h)` —— **锁屏没有自己的图** |
| 安装向导用户名不生效 | 向导**写对了** `/etc/user.conf`，首启 `userdb64_init64()` **从不读它**，bootstrap 写死 `"vimtu"` |

**规矩（沿用 v0.12.7）**：凡"能力生效"的断言，必须有**退出路径判据** ——
串口里要有"这件事真的发生了"的那一行（`rc=0` / `pid=` / `n=` / `px=`），
不是"我加了日志"或"函数被调用了"。

---

## 1. 文件管理器 / 桌面（需求 2/3/4/5）

### 1.1 新建文件夹（桌面 + 任意目录）
- 根因（`kernel/vfs64.cpp`）：`name_valid()` 是 `if (c < 0x21 || c > 0x7E || c == '/') return false;`
  —— 只认可打印 ASCII。默认名 `新建文件夹` 每个字节都 ≥0x80，`New folder` 含 0x20，
  两者都被拒 → `vfs64_mkdir64()` 返回 -1 → 图标永远不出现。
- 修法：抽成 `name_utf8_ok64()` 作**唯一一把尺子**（`name_valid` 与 `path_resolve` 的最后一段同源）：
  允许合法 UTF-8（首字节 0xC2..0xF4、续字节 0x80..0xBF 连续性、拒超长编码/代理区/>U+10FFFF），
  **空格仍拒**。英文默认名因此改成 `NewFolder`（`NewFile.txt`）。
  > 为什么不是"顺便把空格也放开"：`tests/fileops64_test.py` 阶段 14 明确断言
  > "名字带空格必须被拒（rc=1）"，那是既有契约（内核没有 argv 引号/转义层）。放宽 = 把一个
  > 已验收的契约弄红。**判据与需求冲突时，改默认值，不改契约。**
- 资源管理器侧：`name_ok_pure()` 同口径；新建默认名预填并置"全选"（回车直接建、敲字即替换）；
  `exp_ctx_enabled/exp_tb_enabled` 入口先 `exp_recompute_ro64()`，陈旧的只读位不再挡住新建。
- 桌面侧：失败不再静默，`[DESK64] newfolder … rc=… why=ok|unique-name-failed|perm-denied|bad-name-or-parent|vfs-error`。

### 1.2 拖影（图标 / 选择框）
三条独立成因，全修：
1. **框选只标脏新矩形**（`desktopops64_selbox_update64`）→ 往回缩/快速换向时旧边线残留。
   现在记住上一帧矩形，update/end 把**旧框与新框都标脏**（同样 3px 外扩）。
2. **中文标签底板越出图标格脏区**：底板按 `p2ui_text_w64()` 真实宽度画，"我的电脑/新建文件夹"
   这类 4~5 个汉字 ≈64~80px，底板左缘跑到 `x-12/x-20`，而图标脏区只有 `(x-6, …, 88+12)`
   → 左侧 6~14px 永不被重绘。现在 `dops_fit_label64()` 按**整字符**截断（超宽补 `..`，绝不截半个汉字），
   脏区同步扩到 `(x-20, y-6, CELL+28, CELL+12)`。**画到哪里就脏到哪里，同一把尺子。**
3. 选中态变化只脏被按的那一个 → 选中集合变化时对所有变化项标脏。

### 1.3 多选整组拖动
- 按下时 `sel_pick(ii,false)` 无条件清空重选 → 多选一按下就塌缩。现在"点已在集合内的条目"只挪焦点
  （与桌面 `gui64.cpp:3834` 同口径）。
- drop 侧只认 `g_drag_arm` 单个源 → 现在遍历 `g_selmap` 全部选中项逐个 `fs64_rename_to64`，
  撞名给唯一名（`(2)`…），跳过"目录拖进自己子孙"，打一行
  `[EXP64] multidrag n=… ok=… fail=… kind=move`。
- **未做**：拖拽=复制（Ctrl+拖）没实现，`kind=` 字段留着以便后续接 `copy`。

### 1.4 滚轮 + 滚动条
- `exp_wheel()` 挂到窗口（`gui64_set_wheel`），`g_scroll` 用 `clamp_scroll_pure` 夹到
  `[0, max(0, items-每页)]`，标脏内容区 + 滚动条。
- 滚动条：`ExpSbGeom64` = 几何唯一真源（绘制与命中同一份）；按下命中 thumb 时申请鼠标捕获，
  `exp_mouse_move` 里按 y 反算 `g_scroll`，释放/关窗/tick 兜底清理。打 `[UI] explorer scrollbar grab thumb_y=… th=… top=…`。

---

## 2. 壁纸 · 锁屏 · 头像（需求 7/8/9/12）

### 2.1 桌面壁纸与锁屏壁纸解耦
- 新配置键 **`ui.wall.lock_path`**（`config64.cpp`，默认 `""` = 内置兜底渐变，**不是**桌面那张）。
- `locklogin64.cpp`：删掉 `wall_surface64()` 的一行转发，改成锁屏自己的面缓存
  `lock_wall_build64()`（`img64_load_vfs_fit64(path, 1280)` → `gfx64_wall_surface_of64()` 按
  `lock_mode` 铺整屏；空/解码失败 → `gfx64_wall_default_into64()` 内置兜底）。
  按「路径 ∥ 模式 ∥ 分辨率 ∥ 主题」失效重建，重建时 `g_blur_ok=0` 作废模糊面。
- `gfx64` 新增两个通用导出（桌面与锁屏共用同一套 fit/adapt 几何，不再各写一份）：
  `gfx64_wall_default_into64()`、`gfx64_wall_surface_of64()`。
- 内存：锁屏面 = `fw*fh*4`（1280×800 = **4,096,000 B**；1920×1080 = 8,294,400 B），
  与既有 `g_blur` 同量级；解码临时 ≤1280×1280×4 且立刻释放。

### 2.2 删除旧头像预设
- 删：3 个程序化头像 `draw_avatar(0/1/2)`、id 段 `140..142`、网格、"预设头像（/Avatars 循环）"按钮
  `CID_AVATAR_PRESET=147` 及其枚举/写入（`avatar_preset_cycle`、`preset_count64`）。
- 留：`CID_AVATAR_FIELD=145` + `CID_AVATAR_APPLY=146` 这条**唯一**写入路径（+ 缩略图网格）。
- 旧数据兼容：读到 `builtin:*` 一律降级成"无头像"（渐变 + 首字母），不崩、不当路径解码。
- `userdb64` 自检样本同步改成文件路径（`/av/x.png`），并把断言改成"路径能原样往返"。

### 2.3 新头像盖掉旧头像
- 根因 A：`avatar_draw64()` 铺完图之后**无条件**再画一层用户名首字符（缺 `if (!img_px)` 守卫）。
- 根因 B：`g_av_cache` 没有失效函数 → 换头像后锁屏继续用旧解码结果。
- 根因 C：缓存按尺寸分档（`img_d == d`），小头像请求与大头像不等就退回"渐变+首字母"。
- 修法：只在无图时画首字母；缓存槽只存一份源（键 = 头像字符串），请求尺寸每次 `img64_scale64`；
  新增 `lk_avatar_cache_invalidate64()`（`locklogin64.h` 声明），**settings64 保存头像后调用**。
- 顺带修：旧代码把 `AARRGGBB` 当 RGBA 字节取（红蓝反了）。

### 2.4 缩略图选择器（Win10 式）
- 桌面壁纸 / 锁屏壁纸 / 用户头像三处都是 **4 列缩略图网格**：`img64_load_vfs_fit64(path, 96)`
  解码期缩放，12 槽缓存（`path[64]+fsize+ok+tried+96*96*4` ≈ **443,280 B**，加头像预览槽共 ≈469 KB BSS）。
- **性能闸门**：`draw_page` 每帧 `g_thumb_budget=1`（一帧最多解 1 张 PNG，避免同帧多张 inflate 撞 5s 看门狗），
  `set_tick` 逐帧补齐；解不出的槽有 `tried` 标记，不会无限空转。
- 点击即生效（不需要再按"应用"），当前生效那张高亮描边。

---

## 3. 安装向导用户名（需求 10）

- 链路真相：向导 `install_write_user_conf()` 把 `user=/pass_salt/pass_hash/tz` 写进**目标盘主分区那卷**的
  `/etc/user.conf`（`lba=32584 rc=0`，安装串口有据）。**首启断在读取侧**：`userdb64_init64()` 从不读它，
  表空时直接 `add_user64("vimtu", …)` → `/home/vimtu` + 空口令 + `lk_uc_applies64()` 永远 false
  （所以向导设的口令策略也一起失效）。
- 修法：bootstrap 先 `userdb64_userconf_load64()`，用户名取向导值（长度/合法性兜底回 `vimtu`），
  并把 `pass_salt/pass_hash` **原样**搬进 `users.db`（同一算法同一格式，不需要重算口令）。
- 打点：`[USER64] userdb firstboot bootstrap user=<name> src=user.conf|default pass_moved=<0|1>`。
- **边界**：只对"表里还没有普通用户"的首启生效。已经装好的老盘上 `users.db` 里已有 `vimtu`，
  不会被追溯改名（如需改名用 `usermod`/设置页）。

---

## 4. 删除旧应用商店（需求 11）

- 下线：`user/store/build_store.sh` 不再编译 `store.c` 与 `store64.ld` 链接（`wl.o` 仍编，`demo_gui` 要用）；
  `build64.sh` 不再把 `store.elf` 传给 `store_pack_win.py`（`collect_files` 缺 `--store` 就不写 `/bin/store`）；
  `app64.cpp` 的内置应用表条目与 `/apps/app-store.lnk` 种子快捷方式删除；`.deb` 路由从 `/bin/store`
  改成 `/bin/vpkg`（`explorer64.cpp` + `tests/viewer64_test.py` 同步）。
- **保留**：`/bin/vpkg`、`/usr/bin/dpkg`、`/usr/bin/apt`、`/opt/vpkg/repo`、`/etc/vpkg/provides`、
  `/etc/fonts.conf`、`/etc/resolv.conf`（后两个由 `store_pack_win.py` 顺带预置，删掉那一步会把字体与
  HTTPS 验收弄红 —— 见 `HANDOVER_v0122_net_l4.md`，所以只去掉 `--store`，不删整个工具）。
- **未做（如实）**：`user/store/store.c` 源码文件**仍在仓库**（本机 API 推送链拒绝"含文件删除的提交"）。
  系统里已经没有任何 `/bin/store`、没有任何入口。

---

## 5. 文字与窗口打磨（需求 13/14）

### 5.1 抗锯齿现状（逐路径盘点，本批实测口径）
- **走同一条 8-bit 覆盖率 AA 光栅化器**（`font.cpp:rasterize_glyph`，16 条子扫描线 + stem 120% +
  gamma 60% + 1/4px 竖直边吸附）：内核 UI 正文（`gui64 text_ttf`）、图标标签、开始菜单、资源管理器、
  设置页、任务管理器、控制台、终端、锁屏/登录、安装向导、panic/panic 之外的 HWUI……
- 本批修掉的两处"不 AA / 不一致"：
  1. `wl64` 的标题字形**漏了 `font_select`**（用全局 `cur`）→ ring3 合成器标题的字宽/字重随后一次
     `font_select` 漂移（同一标题有时比例面、有时等宽面）。现在与内核 UI 同一条查询链。
  2. `ui.antialias=off` 是**死开关**（`g_ui_aa` 只被写、从不被读）→ 现在真的生效
     （低于阈值不落墨的 1-bit 路径），默认仍 = 1（8-bit AA）。
- **仍然不是 AA 的三条路径（如实记账，本批未动）**：
  | 路径 | 现状 | 为什么不在这批动 |
  |---|---|---|
  | `fb.cpp:fb_draw_text`（panic 正文 + ring3 `write` 屏幕回显） | 1-bit `font8x8` | panic 路径**绝不能**依赖字体引擎（字体解码失败时还要能打 BSOD） |
  | `user/win/peload_crt.c` 的 MessageBoxA | 1-bit `peload_font8.h` | Win32 桩自己一套位图；换内核覆盖率要新 syscall 面 |
  | `user/browser/vimtu_font.c` 浏览器正文 | 构建期预烘 4-bit 字模 + **整数倍最近邻放大**，非 ASCII 画短横 → **浏览器没有中文** | 这是独立一块（要接内核 31 号覆盖率 + ring3 缓存），列下一轮 |

### 5.2 窗口（用户："打磨 UI 细节让窗口看上去更好"）
- 标题栏按钮：圆角原来直接传 `THEME64_R_BUTTON(9)`，而按钮是 24×16 → `fill_round` 把半径夹到
  `h/2=8`，实际画出来是**胶囊形**（两端半圆）。现在按 h 夹到 5 = 明确的圆角方块。
- 标题栏与客户区之间补一条 **1px 分隔线**：活动窗口用主题主色（`t->accent`, alpha 130），
  非活动用 `win_frame`（alpha 70）。线画在 `y + DECO_H - 1`（客户区之外），不动任何 clip。
  这条同时是**焦点线索** —— v0.12.10 把焦点改成"指针按下才迁移"之后更需要它。
- 去掉 `TITLE_H` 的重复 `#define`。

---

## 6. 默认壁纸（需求 15）

- `config64.cpp`：`ui.wall.path` 默认值 `""` → **`/System/themes/wallpapers/beijing1920x1080.png`**。
- 落点必须是**卷内真实路径**（`/Wallpapers/` 只是打包期别名 `tcc_pack_win.py:VOL_ALIAS`，
  `vfs64` 的 `kPathAlias` 里没有它）。文件不在卷里时 `gui64` 解码失败 → 回落内置兜底壁纸，不会黑屏。
- 实测（本机）：`[GFX64] wall source set 1920x1080 from=vfs:wallpaper copy=1` +
  `[GFX64] wall mode=0 name=fill src=1920x1080 screen=1280x800`，且**没有** `src=builtin(default wallpaper)`。

---

## 7. 【UNVERIFIED】BIOS/UEFI 实机"亮屏但不显示画面"（需求 6）

### 7.1 已修的两条根因（代码级确定，同一类缺陷）
`kernel/fb.cpp` 里处理帧缓冲页表的三条路都**直接跳过 1 GiB 大页**：

1. `fb64_upgrade_ro64()` 有 `if (e3 & 0x80u) continue;` → LFB 落在 **1 GiB 只读大页**里时：
   走查报 `ro` → `fb64_remap64()` 无项可补（映射已存在）→ 升权又跳过 → `fb_usable = 0` →
   按设计"**一律不碰屏**" → **屏幕亮着，但一块像素都不画**（正是用户描述）。
2. `fb64_set_uc_pages64()` 同样跳过 1 GiB 项 → `[FB64] lfb cache=wb` → 写下去停在 CPU cache，
   带脏页跟踪的显示端（独显 / 虚拟 GPU）看不到我们画的东西。
3. `fb64_remap64()`（只新增）对已存在项不动 —— 这条本来就是对的，不改。

修法（与既有 2 MiB 那条**同一纪律**）：只翻 RW(bit1) / 只加 `PCD|PWT(0x18)`，地址位与页大小一概不动；
**先校验该项确实指向目标物理页**（`(e & FB64_PA_MASK) == chunk`，少了这一句就是随机放开无关物理页的写权限）；
每改一页跟一条 `invlpg`（改的是已存在、可能已被 TLB 缓存的项）；不拆大页。

### 7.2 取证（本机只能做这一半）
- 新增 `[FB64] fb source=… bpp=…`（真机取证第一眼看 bpp/编码假设是否一致）。
- 期望打点：`[FB64] fb source=gop|vbe addr=0x… w=… h=… pitch=… bpp=32 hi4g=<0|1> pt=rw pt_last=rw usable=1 remap=… upgrade=…`
  与 `[FB64] lfb cache=uc pages=…`。

### 7.3 为什么仍然是 UNVERIFIED
QEMU 把 `0..4 GiB` **全量恒等映射且可写**，`usable=0` 与 `cache=wb` 两种情况在这台机器上**复现不出来**。
所以本单**不能**声称"真机亮屏无画面已修好"，只能说"两条可在代码层确定的成因已修"。

**要用户提供的现场材料（任一条即可定位）**：
1. 该机器 `[FB64] fb source=… bpp=… … pt=… pt_last=… usable=… remap=… upgrade=…` 那一行；
2. `[FB64] lfb cache=uc|wb` 那一行；
3. 若装的是 v0.12.13 之前版本：`[FB64] fb source=…` 里 `pt=`/`usable=` 的值。
> 若 `usable=0` 且 `pt=ro`/`unmapped`（不是 1 GiB 大页情形），下一步方向是
> "GOP 帧缓冲在 Above-4G 且固件只映射了 2 MiB 项"与"CR3 是否恒等"两条，需另外一批。

---

## 8. 验证矩阵（本机实测，逐条有输出）

| 项 | 结果 | 证据 |
|---|---|---|
| `version64_test` | **PASS 8/8** | 版本串 0.12.13 与 `build64.sh` 同源 |
| `fileops64_test` | **PASS 117/117** | 含阶段 14「带空格名必须被拒（rc=1）」仍绿 → 证明**没有**放宽契约 |
| `deskfolder64_test` | **PASS 76/76** | 桌面双击目录/新建文件/拖放 |
| `explorer64_test` | **PASS 91/91** | 含新增 5 条纯函数自检（UTF-8 放行 / 空格拒 / 截断 UTF-8 拒） |
| `settings64_test` | **PASS 113/113** | 头像判据按"预设已删除"改写，强度不降 |
| `locklogin64_test` | **PASS 104/104** | 模糊判据 = 「var 下降 **且** 高频能量腰斩」 |
| 默认壁纸 = beijing | **PASS** | `[GFX64] wall mode=0 name=fill src=1920x1080`，无 `src=builtin` |
| 锁屏壁纸解耦 | **PASS** | `[LOCK64] wall src=builtin(default gradient, not the desktop surface) path=-` |
| 终端欢迎信息浅蓝 | **PASS** | 像素计数 `blue_px=957`（#5555FF±18，整屏）；截图 `docs/images/v01213_term_banner_lightblue.png` |
| 桌面截图 | **PASS** | `docs/images/v01213_desktop_default_wallpaper.png` |
| 真机亮屏无画面 | **UNVERIFIED** | 见 §7.3；本机 QEMU 复现不出 `usable=0` / `cache=wb` |

**这两条判据本批都改过（并已写清"为什么不是放宽"）**：
1. `settings64_test` 头像段：旧的"点预设按钮换头像"随功能删除而失效 →
   改成 ①反向断言"`[SET64] avatar preset` 不再出现" ②"路径框 145 + 应用 146 仍登记"
   ③"失败必须给**具体** reason（且不许是 `ok`）"。三条都是硬断言。
2. `locklogin64_test` 模糊段：锁屏壁纸换成独立源之后，探针落在大尺度光斑上（低频为主），
   20px 盒模糊对低频结构只能削 ~45%（实测 var 23900→13100 = 0.548），而"真模糊"这件事成立。
   → 换成「var 必须下降 **且** 高频能量（相邻像素亮度差均值 ×100）必须腰斩」：
   实测 `hf_src=346 hf_dst=2`（**削掉 99.4%**）。这比原来只看方差**更强**，且与内容频谱无关。

## 9. 下一轮开工顺序

1. **真机 `[FB64]` 两行**（§7.3）—— 拿到就能把需求 6 从 UNVERIFIED 变成定论。
2. **浏览器中文 + 抗锯齿**（§5.1 表里第 3 条）：接内核 31 号覆盖率 + ring3 字形缓存，
   顺便把"非 ASCII 画短横"这个假缺字去掉。这是"所有文字都 AA"最后一块。
3. **拖动=复制**（Ctrl+拖）与 `kind=copy`（§1.3 留的字段）。
4. **wm 常驻化**（v0.12.12 单 §0 已列）：把 `wl64_wm64()` 的"有界等待 + SIGKILL"改成服务化，
   再把"保命合成"换成真合成器，之后做窗口拖动/层叠/焦点。
5. 图片查看器无参启动语义（开始菜单点了要能看到窗口）。
6. 装载 `load_ms < 2000`（v0.12.12 单 §1 遗留：`ahci64` 等超时 65 ms/命令、或压缩存盘）。

## 10. 踩坑（本轮新增）

- **行号式 PUT 极易吃掉相邻行**：本轮 `gui64.cpp` 一次 `PUT 2763.=2763` 把 `const int cx`
  整行替换掉，编译报 `use of undeclared identifier 'cx'` 才发现；`explorer64.cpp`
  一次 `PUT 386.=386` 把 `const unsigned char ch` 声明的**上一行**覆盖成校验语句。
  规矩：**PUT 前先 Read 精确区间**，PUT 后立刻 Read 回来核对，并跑 `cc2.sh` 单编。
- **`CUT`/`PUT` 别写进 body**：把 `CUT 2762.=2762` 当 body 行粘进 PUT，文件里真的多了一行
  `CUT 2762.=2762`（编译器没报错之前先 grep 一遍最省事）。
- **测试夹具的判据会随"内容变了"而失准**：`var_dst < var_src*0.5` 这条在锁屏壁纸换源后
  变成 0.548（功能是好的）。这种时候**换更有意义、更强的量**（高频能量），不要调阈值。
- **`wait_new(needle, timeout, since_count)` 的第三参是"出现次数"不是"日志位标"**：
  传 `vm.n()` 会 `AttributeError`；传次数又只给一次机会 —— QEMU 1 fps 下 `sendkey` 丢字
  就会白红一条。判据侧要给"命令是否真的进去"留一条重试通道。
- **`[RAND64] selftest FAIL` 是启动期熵抖动假红**（v0.12.12 已记）：本轮 `fileops64`/`settings64`/
  `locklogin64` 各命中一次，单独跑即绿；不要当成新回归。
