# HANDOVER v0.14.2 —— 第十七批：②GUI + 内核内应用搬用户态（③④ 只登记）

> 版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件与软件库仓库未动。
> 前序：[HANDOVER_v0142_stack_fix.md](HANDOVER_v0142_stack_fix.md)（第十六批：崩溃即停 + 栈 252 KiB）。
>
> **四段顺序钉死**：① 读回值（已完成）→ **② GUI + 内核内应用搬用户态（本轮只开工这一段）**
> → ③ 地址空间（登记，不启动）→ ④ 页面滚轮（登记，不启动）。
> ③④ 本轮**不写代码、不整构建、不抢跑**。

---

## 0. 第 0 步：剩余项登记（逐条标「带条件 / 下一批」，不许写成"已收"）

| # | 项 | 状态标签 | 当前事实（承自上一批实测） | 入口 / 下一步条件 |
|---|---|---|---|---|
| 1 | qq 崩溃 `rip=0xFFFFFFFF`（`err=0x15` 取指保护违例，PC 跑到 -1） | **带条件 · 下一批** | 栈 64→252 KiB 之后**签名已换**：不再是踩栈底，是跳 -1 ⇒ 间接跳转目标被写坏。**未定位到行** | 按 `build64/browser.elf` 的 `.symtab` 反解调用链，查"谁写了那个函数指针" |
| 2 | ifeng 崩溃 `rip=0x100153B61` / `cr2=0x18`（`err=0x5`） | **带条件 · 下一批** | 同上：栈这条已修，这是另一个缺陷。**未定位到行** | 先把 `0x100153B61` 解成符号 |
| 3 | csdn 滚动后 `page2_ink=20`（`<300`，inter=FAIL） | **带条件 · 下一批** | 修完栈后 csdn 已 `read=PASS`（boxes=2325/plot=24/页墨 9893），但 PageDown 之后第二帧不是页面 —— **inter 判据的反向对照抓到的真现象**，未定因 | 别先改判据；查滚动后重绘链路 |
| 4 | moe 非确定性 | **带条件 · 下一批** | 同一镜像同代码：一次 735 s 崩、一次 287 s `read+inter` 全 PASS（boxes=849）⇒「某站稳定复现某签名」**不能跨轮复用** | M3 判据不放宽；每次实测后重新写签名 |
| 5 | DMA 四块（AHCI 零改动对照 / 机制打点基线 / `copy_ms` ±25% 多次同条件 / PRD·BM·完成等待·失败回退） | **下一批 · 未开工** | 一块都没做。批大小与 READ MULTIPLE 已证伪，别重试刷数据 | 顺序待用户定 |
| 6 | xinhua 的 `vimtu_tab_new` 焦点分流（JS/`target=_blank` 新 Tab 应把焦点交给页面；用户按"+"才是地址栏） | **下一批** | 已定因（新 Tab 抢焦点 → PageDown 被 `addr_key()` 吃掉），未修；修时须带 people/v2ex/cnbeta/solidot 不退化 | 改 `user/browser/vimtu_main.c` |
| 7 | `document.title` → 装饰栏 | **带条件 · 下一批** | 根因已定位（`content__set_title()` 不发通知；`dom_event.c:724-731` 要求 `htmlc->title == node`，而 `document.title=` 换的是文本子节点）；前端 `vimtu_window_sync_title()` 在实机 0 条 `title sync` ⇒ content 里 title 未变 | 给 `tools/netsurf_patch_html.py` 加 hunk（父节点是 `htmlc->title` 时也 `html_process_title()`） |
| 8 | 10 Tab × 1 MiB | **UNVERIFIED · 下一批** | 前端没有"开第 N 个 Tab"的无键盘入口，`browsertab64_test` 只到 2 个 Tab | `/etc/browser.home` 多行 = 多 Tab（产品改动），再写判据 |
| 9 | sina 302 / TLS 跟随 | **带条件 · 下一批** | 302 不跟随（`[VIMTU] http code=302` 后无正文） | 未定，得先查重定向处理 |

> 纪律：以上 9 条**一条都没有"已收"**。本批只做 ②，不许在 ② 的收尾里把它们顺手写成做完。

### ③④ 登记（本轮不启动）

* **③ 地址空间**：不是"添加"——要现场核覆盖面，补 UEFI 固件页表下的如实降级面，BIOS/UEFI 双路径共用同一组判据；
  已有 KPTI 双页表**不重做**。跨房间递东西的（零拷贝共享内存 / `/bin/wm` / 图标缓存 mmap 池 / `iconpool`）全要重验
  ——这类失效**常常不报错，只是画面少一块**。页表只在 ③ 动一次。
* **④ 页面滚轮**：不写模型名，只写等价的基准——「滚轮方向 = 拖右侧滑块的方向」：下滚→滑块下→画面往上；
  上滚→滑块上→画面往下。以**拖拽滑块**当基准，滚轮 / PageDown / 方向键向它对齐；逐面实测，**只改反了的面**，
  不全局翻符号；范围是系统所有带滚动的面，不止浏览器。

---

## 1. 先核预算（搬之前先算清楚，别默默吃光）

实测（串口 `[MEM64]`/`[PROC64]`/`[SHM64]` 行，镜像 = 第十六批栈 252 KiB 那一版）：

| 项 | 实测值 | 来源 |
|---|---|---|
| 物理页池 | **90,080 页 = 351.85 MiB**（510 MiB RAM 的 69%，开工时全空闲） | `[MEM64] selftest PASS … pages_free=90080` |
| 每进程固定开销 | 页表 3 页（PML4+PDPT+KPTI 用户表）+ **栈 63 页** + brk 16 页（首次 brk 才真分配） | `elf64.cpp:1153`、`proc64.cpp:788-793` |
| 窗口页表 | 整个 1008 MiB 窗口只占 1 个 PD，PT 按 2 MiB 惰性分配 | `[USER64] window bytes=1056964608 … lazy=1` |
| 重进程实测 | `/bin/browser`：`pages_freed=19318`（73.5 MiB）+ shm 507 页 | `[PROC64] exit pid=26 … pages_freed=19318` |
| 中进程估算 | `/bin/viewer`：32 MiB arena + 4 MiB 文件缓冲 + 30 镜像页 + 63 栈 ≈ **9,331 页（36.4 MiB）** | 由 `vi_img.h:23`/`viewer.c:489` 常量推得；**UNVERIFIED**（没有留下该进程的 `pages_freed` 日志） |
| 轻进程 | 本批 `/bin/calc.elf` 这一档：镜像 ~20 页 + 63 栈 ≈ **83 页** + surface 483 页 | 本批实测（见 §4） |

**真正的天花板不是 RAM，是固定表**：

| 表 | 上限 | 位置 |
|---|---|---|
| 进程 / 任务槽 | 128 / 128 | `proc64.h:73`、`task64.h:39` |
| **全局 SHM 对象** | **8** | `proc64.cpp:291,309` |
| **WL surface 表** | **8** | `wl64.h:107`、`wl64.cpp:156` |
| **合成器映射槽** | **2**（`s->slot = created % 2`） | `wl64.h:108`、`wl64.cpp:335` |
| 全局打开文件对象 | 64 | `fd64.h:77` |
| 每进程 fd | 32 | `fd64.h:71` |

算式：`90080 / 9331 = 9.65` ⇒ viewer 级进程可并发 **9 个**；轻进程受 128 进程上限约束，128×83 ≈ 10,624 页（41 MiB）。960×515 的 surface = 483 页，8 张共 3,864 页（15.1 MiB）。

**结论**：
1. 再加**一个** GUI 进程（本批 `/bin/calc.elf`）在内存上不构成压力（≈83 页 + 483 页 surface，占池 0.6%）。
2. 但 **8 surface / 8 shm 对象 / 2 合成槽** 是硬墙：搬到第 4–5 个常驻窗口就会撞上（`wl_surface_create` 返回 `-ENOSPC`）。
   ⇒ **本批不扩这三张表**（不默默吃光、也不提前乱动），登记为"迁到第 4 个常驻窗口之前必须先扩"的前置条件；
   扩表要动 `SHM64_MAX_OBJS64` / `WL64_MAX_SURFACES64` / `WL64_MAX_SLOTS64` 与合成器映射窗 —— 属于 ③ 地址空间那一段的活。
3. `USER64_STACK_BYTES64` 刚改成 252 KiB，**本轮不再动**；5 个 `*drv.c` 的 `old_top` 与 `[DRVSTACK]` gate 保持同步。

---

## 2. 逐项清单与归属判定（"决定长什么样"的搬走；"传话递东西"的留下）

口径：**搬走** = 窗口怎么摆、装饰、命中、焦点、图标、应用自己的状态机；**留下** = 系统调用入口 / 输入采集 / 扫描输出 / 共享内存 / 调度与地址空间。

### 2.1 ring 0 里的 GUI / 应用（全量，按文件）

| 文件 | 行数 | 是什么 | 判定 |
|---|---|---|---|
| `gui64.cpp` | 5619 | 外壳/合成器：壁纸、桌面图标、Dock、窗口框+标题栏、光标、z 序、命中、脏矩形 | **搬**（计划第 1 步：每个内核窗口变成一块 wm surface） |
| `wl64.cpp` | 2469 | 内核侧迷你合成器（blit shm、画装饰、标题按钮、surface 命中） | 合成那一半**已按第 0 步搬走**（`/lib/wm.elf`）；**留下** surface 表 / z 序 / 焦点 / shm 映射（递东西） |
| `startmenu64.cpp` | 2134 | 开始菜单（时钟/搜索/固定项/全部应用/电源） | **搬**（第 2 步） |
| `panels64.cpp` | 2098 | 4 个浮出面板 + 设备 toast | **搬**（第 2 步） |
| `dockmenu64.cpp` | 353 | Dock / 开始项右键菜单 | **搬**（第 2 步） |
| `desktopops64.cpp` | 2444 | 桌面图标网格、选择框、右键菜单、拖放、回收站窗口 | **搬**（第 3 步） |
| `deskdir64.cpp` | 487 | 不画东西：桌面 = 真目录（VFS） | **留**（文件系统侧） |
| `icons64.cpp` | 978 | 图标包加载/绘制 | **留**（资源；GUI 搬走后仍是"递图标"的那一侧） |
| `img64.cpp` | 2439 | PNG/BMP/GIF 解码 | **留**（资源） |
| `theme64.cpp` | 581 | 主题 token / reduce-motion | **留**（策略数据） |
| `gfx64.cpp` | 1584 | 2D 原语、壁纸、模糊/阴影缓存 | **留**（原语；随外壳搬走而变薄，不在本批） |
| `terminal64.cpp` | 5870 | 网格终端 + 85 命令 shell（含 `elfrun` 拉起 ring3） | **搬**（宪法第 2 顺位第一项）；它是救援通道，搬时须留内核串口/最小终端兜底 |
| `settings64.cpp` | 4074 | 设置（显示/系统/会话/关于） | **搬**（第 4 步） |
| `explorer64.cpp` | 4736 | 我的电脑 / 文件管理 | **搬**（第 4 步） |
| `taskmgr64.cpp` | 2752 | 任务管理器 4 页 | **搬**（宪法第 2 顺位） |
| `notepad64.cpp` | 875 | 记事本 | **搬**（下一批，与 calc 同类） |
| `mines64.cpp` | 903 | 扫雷 | **搬**（下一批） |
| `calc64.cpp` | 639 | 计算器 | **本批搬走**（`/bin/calc.elf`，见 §4）；内核那份暂留作共存与反向对照 |
| `hwui64.cpp` | 728 | 硬件报告页（settings 内复用） | **搬**（第 4 步，并入 settings） |
| `locklogin64.cpp` | 2139 | 锁屏/登录（独立自绘、自有壁纸 surface） | **搬**（第 5 步，最后；安全顺序），见 §3 |
| `panic64.cpp` | 380 | BSOD / 受控 panic | **留**（崩溃现场不能用用户态：可能没有进程/没有盘/页表已坏） |
| `console64.cpp` | 1003 | 启动控制台（滚动文本） | **留**（ring0 早期） |
| `setup64.cpp` | 1761 | 安装向导 | **留**（在**另一个内核**里编译，那个内核没有调度器/进程模型/panic） |
| `preload64.cpp` | 249 | 字库/图标预热 | **留**（装载路径） |
| `app64.cpp` | 1300 | 注册表 + VAP64 装载器（不画） | **留**（递东西：exec/argv/registry） |

### 2.2 必须留下的最小通道（每项为什么）

| 通道 | 为什么必须留 |
|---|---|
| 系统调用入口（`int 0x80` / 系统调用表） | 用户态唯一的越界方式；入口本身不能是用户态的 |
| 输入采集（PS/2 + EV64 队列） | 端口 I/O 与 IRQ 是 ring0 专属；客户端只能从队列取事件 |
| 扫描输出 / 帧缓冲 / shm 物理页 | 显存与物理页分配归内核；客户端只拿到映射 |
| 调度与地址空间（task/proc/CR3/KPTI） | 权限边界；进程模型统一前不能搬 |
| panic / watchdog / 早期控制台 | 用户态挂了、盘没了、页表坏了都还得能显示 |
| 图标解码 / 主题 token / VFS | 是"递东西"的一次性服务，不是"决定长什么样" |

---

## 3. 早期路径逐项实测（本轮只测，不动）

| 路径 | 在哪 | 依赖 | 结论 |
|---|---|---|---|
| 锁屏 / 登录 | `locklogin64.cpp:1929 locklogin64_run64()`；自绘 `paint64()`:1245；自有壁纸 `lock_wall_build64()`:325 | fb 后备缓冲 + PIT + PS/2 直读 + 字库 + 主题；**不需要** WM/shm/任何 ring3 进程 | **登录门在桌面之前**，不能变成"桌面之后才起的服务"；已有两条降级（壁纸分配失败→主题底色、模糊失败→保持清晰，均打点）。本轮留 ring0 |
| 安装向导 | `setup64.cpp:1583 setup64_run()`（`-DVIMTU_INSTALLER_MEDIA` 才编进**安装内核**） | 那个内核**没有调度器、没有 proc64/shm、没有 panic** | **搬不了也不需要搬**；要搬必须先有最小运行时 |
| panic 屏 | `panic64.cpp:184 bsod_draw()` ← `x86_64.cpp:507` / watchdog | 字体压缩内嵌（`font.cpp:488-519`）+ fb + 时钟，**无盘无进程** | **留 ring0**。已知缺陷：只本地 `cli`，**不 SMP 安全**（无 stop-the-world）—— 如实登记，本批不修 |
| 启动反馈面板（"正在启动…"） | `gui64.cpp:3649 appload_busy_draw64()`，由 `render()`:3119 调；启停点 `appload_push()`:3808 / appload 任务收尾 | 内核合成器 + 主题 + 字体；装载期目标进程**还不存在** | 与桌面同一条绘制路径：桌面搬走它跟着搬；但必须留 ring0 兜底或保证合成器先就绪。本轮留 ring0，登记 |

---

## 4. 第一刀：`calc64` → `/bin/calc.elf`（实机证据）

### 4.1 改了什么

| 位置 | 改动 | 为什么 |
|---|---|---|
| `user/apps/calc.c`（新增，295 行） | ring-3 计算器：窗口 300×420、20 个按钮、5×7 点阵数字、`+ - x / % ± C =`、千分位定标状态机、`wl_surface` + `shm` + seat 事件 | "决定长什么样"的全在这边；**不读盘、不 fork 合成器、不依赖字库** |
| `build64.sh` | 新增 `/bin/calc.elf` 编译/链接/自检块（复用 `EVSHM_UCFLAGS` + `user/apps/evshm_demo.ld`），产物 **16,384 B**，`<= 64 KiB` 门禁 | 与 fontdemo 同一套交付纪律：**内核二进制里一个字节都不加** |
| `tools/fontdemo_pack_win.py` | 新增 `--calc`，把 `/bin/calc.elf` 装进系统卷（≤64 KiB 同一道门） | 卷交付 |
| `kernel/app64.cpp` | 计算器那一行的 `exec`：`builtin:calc` → `/bin/calc.elf` | 注册表是"开哪个"的唯一真源 |
| `kernel/gui64.cpp` | `dock_open_app64()` 改成**注册表优先、内置窗口兜底**（+34 行，两个辅助函数） | ★ 实测发现：Dock 上那 8 个 `case` **直接调内核窗口、绕过注册表** —— 只改 apps.json 是没用的（第一次实测 `[APP] calc opened`、没有 `[CALC] ver=1`） |

### 4.2 串口证据（一次开机，全链路）

```
[DOCK64] press app=1 action=reg-launch exec=/bin/calc.elf     ← 注册表优先生效
[APPREG64] launch exec=/bin/calc.elf via=dock arg=- isolate=1 queued=1 rc=0
[APPREG64] appload exec=/bin/calc.elf pid=26 kind=elf rc=0 load_ms=304 layout=1 size=16384
[WL64] seat get id=1 pid=26 flags=3 (focus+capture) users=1   ← 焦点
[WL64] surface create id=1 w=300 h=420 shm=0 pid=26 px=126000 fmt=0 slot=0 pos=490,190
[WL64] decor id=1 pid=26 flags=1 mode=window hdr=25 title="计算器"
[CALC] ver=1 pid=26 / seat=1 surf=1 shm=3 bytes=504000 / map va=0x3e800000 w=300 h=420
[CALC] press key=7 sx=32 sy=193 disp=7
[CALC] press key=+ sx=253 sy=319 disp=7
[CALC] press key=3 sx=182 sy=319 disp=3
[CALC] press key== sx=253 sy=384 disp=10                    ← 7+3=10，程序自己算的
[WL64] commit surf=1 damage=0,0,300,420 / blit surf=1 shm=3 src=0,0,300,420 dst=490,190 bytes=474000 clip=ok
[WL64] composite n=1 bytes=474000 us=54920                  ← ×4 次（每次按键后一次）
[CALC] frame f=1..5
```

**启动 / 开窗 / 焦点 / 输入 / 计算 全部有据**；4 次按键的 `press` 行与 `disp=10` 都是程序自己打的。

### 4.3 像素证据 —— **本轮未达，如实登记**

判据：截图相对桌面基线的"新暗像素 ≥ 300"（与 M3 同一口径）。实测 **113**，而且：

```
窗内（490,190,300x420）隔点采样 31,500 个：只有 53 个像素变了（0.2%），
变化的 bbox = (352,384)-(1232,782) —— 落在 Dock 区，不在窗口里；
窗口中心像素 base=(169,198,235) / page=(169,198,235) 一模一样。
```

⇒ **"ring-3 窗口在桌面期没上屏"**。串口里 `blit … clip=ok` + `composite n=1` 都发生了，
但此后桌面继续以 ~1 fps 重绘（`[UI] rseg …`），窗口区域又回到壁纸。
这与"搬 GUI 外壳"那一步是同一个坑的早期形态，**登记为下一批的第一件事**（§5①），本批不猜不改。

### 4.4 反向对照 —— **未完成，且推翻了本批一开始的设想**（记 UNVERIFIED）

* 一开始的设想（**错的，已推翻**）：注册表是唯一开关，离线把卷内 `/etc/apps.json` 里那条
  `"/bin/calc.elf"` 改回 `"builtin:calc"` 就能回到旧行为、不必重编内核。
* 实测：apps.json（内核第一次开机自己写的 **1841 B**）就地改成 1840 B、**独立读回逐字节 PASS**，
  第二次开机点 Dock —— 仍然 `[DOCK64] press app=1 action=reg-launch exec=/bin/calc.elf`
  ⇒ **`/etc/apps.json` 不生效**：`APP_ID_CALC` 这一条在内置表 `kBuiltinApps64` 里按 id 优先，
  卷里同 id 的行覆盖不了它。
* 因此：**真正的反向对照必须重编内核**（把 `kernel/app64.cpp` 那一行改回 `builtin:calc`）——
  本轮**没做**（要再整构建一次 + 再开一次机），如实记 **UNVERIFIED**，列进 §5④。
* 附带作废一句本批早些时候写在 §4.1 的话：「反向对照不必重编内核」——**不成立**。
* 另外这轮第二次开机又遇到一次 `login FAIL`（日志停在 `[EDIT64]` 自检的 `[EV64] poll pid=24`、
  1990 行、无 `[LOCK64]`、无 PANIC），与本批更早那次"宿主忙 → 同一镜像 boot 慢几倍"同源，
  **不是镜像被判坏**；夹具要给足 `--login` 上限。

### 4.5 本批边界账（两笔分开记，不互相抵扣）

* 本批**只搬了计算器一个应用**。栈/预算/清单/早期路径已核完，但没有搬第二个。
* 「Dock 新程序没图标 / 点了不弹窗」那笔账**没有被本批的改动抵掉**：本批只让 Dock 走注册表，
  图标链与弹窗链一个字没动。要单独验、单独写。

---

## 5. 计划选择与下一批入口

**计划冲突，本批明确选一个**：`docs/内核边界与架构规则.md` §2（外置顺序）与
`docs/应用层与系统调用说明.md` §4（搬家路线图）顺序相反 —— 前者把**内置应用**排在 GUI 专用之前
（terminal64 → settings64 → taskmgr64 → userdb64 → desktopops64 → …），后者把 GUI 外壳排第 1–6。
本批按**宪法（内核边界与架构规则）**执行：它是这套系统写的"规则"，且"内核不再添加新功能、
新功能一律加在用户态"就写在它第 14 行。本批搬的第一个应用（calc）正是这条次序的起点。

**下一批（按优先级）**：

① **修"ring-3 窗口在桌面期不上屏"**（本批新发现，有现场）：`blit`/`composite` 都打了，1 fps 后画面回壁纸，
   要查 `gui64` 每帧重绘与 `wl64_composite_all64()` 的调用关系（`gui64.cpp` 里那段
   "没合成器时内核自己合成"的路径），把现有 surface 在**每帧**都参与合成；判据 = 本批 §4.3 的同一张
   截图 + `new_dark_ink ≥ 300`。**这一条不修，后面搬什么都是"看不见的窗口"。**
② 按宪法顺序继续搬：`notepad64`(875) → `mines64`(903) → `taskmgr64`(2752) → `settings64`(4074) →
   `terminal64`(5870，须先留内核救援终端) → 再谈 GUI 外壳（`gui64`/`startmenu`/`panels`/`desktopops`）。
③ 迁到第 4 个**常驻**窗口之前，先扩 `SHM64_MAX_OBJS64`(8) / `WL64_MAX_SURFACES64`(8) /
   `WL64_MAX_SLOTS64`(2) 与合成器映射窗（属 ③ 地址空间）。
④ 反向对照（§4.4）：**必须重编内核**——把 `kernel/app64.cpp` 那一行改回 `builtin:calc` 整构建一次，
   再点 Dock 期望 `[APP] calc opened` 且**没有** `[CALC] ver=1`；跑完再把行改回来。本轮记 **UNVERIFIED**。

---

## 6. 回归（本批实跑，每套后 `qemu=0`）

| 套 | 结果 |
|---|---|
| `version64_test.py` | **8/8 PASS**（`checks=8 ok=8 fail=0`） |
| `store_min64_test.py` | **38/38 PASS** |
| `appstore_icon_test.py` | **79/79 PASS** |
| `appstore64_test.py` | **50/50 PASS** |
| `viewer64_test.py` | **137/137 PASS**（`checks=137 ok=137`） |
| M3 站点判据 | **本轮未跑**（没改浏览器、也没改 `tests/js_m3_test.py`；按"只重测相关站"本批不涉及） |

判据基准：本批只做加法（新程序 + Dock 走注册表并保留内置兜底），既有判据的期望值一个没改，
不涉及 D1/D2 那类"基准重立"。

---

## 7. 硬纪律（本轮又踩到的，写在这儿防止下轮重犯）

- **`Edit` 的 `PUT` 行号会漂**：本批踩了 **5 次**（`calc.c` 头注释结束符被吃、`usermode64.h` 多吃了两行常量、
  `terminal64.cpp` 改错行、`dockreg.py` 把 `--login` 的 help 行弄重、`calc_ev.py`/`dockreg2.py` 把写盘语句吃掉）。
  规则：**先 Read 目标区、PUT 完立刻通读改动区并 `py_compile`**；结构性插入改用"锚点 + 幂等脚本"（本批 `dockreg2.py`）。
- **CRLF**：`kernel/gui64.cpp` 是 CRLF，脚本里的锚点必须按文件自己的换行风格拼，否则永远匹配不到（第一次就是这样）。
- **`/etc/apps.json` 不是运行时开关**：内置 id 的行按内置表优先（§4.4）。要改行为就改表 + 重建。
- **宿主忙会把 boot 拖慢几倍**：同一镜像出现过 240 s 只走 13 次 `[EV64] poll`（快的时候 49 次）；
  夹具要给足 `--login` 上限，别把宿主慢当成产品行为。
