# v0.14.2 第二十批 —— 扫雷搬 ring-3：动作、判据、反向对照

> 版本仍 **0.14.1**；未打 tag、未发 Release；已发布附件与软件库仓库未动。
> 交接单：[HANDOVER_v0142_mines_port.md](HANDOVER_v0142_mines_port.md)。

---

## 1. 搬了什么 / 留了什么

| | 内容 |
|---|---|
| **搬走**（`user/apps/mines.c`，470 行，`/bin/mines.elf` 31,072 B） | 窗口内容自绘、棋盘状态机、布雷（LCG + 首击保护）、洪水展开、左键翻开 / 右键标旗、笑脸重开、LED 雷数与计时、三档难度按钮、点击命中 |
| **留在内核** | surface 表 / shm / seat 事件 / 合成上屏（`wl64`）、注册表（`app64.cpp` 一行）、图标与装饰（合成器画） |
| 用户态零依赖 | 不用字库（自带 5×7 点阵画数字）、不读盘、不 fork；随机用 `vimtu64_ticks()` 播种与内核同款 LCG |

**与内核版的四处有意差异**（写进 `mines.c` 头注释）：
1. 缓冲区第 0..24 行是标题栏（合成器盖住且不路由点击）⇒ 客户区从 `DECO_Y = 25` 起画；
2. 颜色用 `0xFFRRGGBB`（`/bin/wm` 把 bit31..24 当 alpha，`0x00` 会被当全透明跳过；内核合成路不看 alpha）；
3. 固定 300×420 一块画布，三档难度靠 `cell` 自适应（内核版是换窗口尺寸），因此不吃 `wl_surface_resize`；
4. 内核版的多实例上限(4)/`on_tick` 回调在 ring-3 没有对应物 —— 每次启动是新进程，计时在 dispatch 循环里比 `vimtu64_ticks()/250`。

## 2. 端到端判据（`mines_ev.py`，出厂镜像）

链路：开始菜单搜索 `mines` + 回车 → 注册表 `exec=/bin/mines.elf` → 真进程 → surface → 点击 → 像素 → Dock。

| 判据 | 门限 | 实测 |
|---|---|---|
| M1 ring-3 进程起来 | 出现 `[MINE] ver=1` | `[MINE] ver=1 pid=26` ✔ |
| M2 内核给落点 | `[WL64] surface create … pos=` | `id=1 w=300 h=420 … slot=0 pos=490,190` ✔ |
| M3 输入进程序 | `[MINE] click` 且 `opened ≥ 1` | 点 (520,297) → `sx=28 sy=105 col=0 row=0 state=1 opened=48`（首跑）/`opened=1`（复跑）✔ |
| M4 像素上屏 | `new_dark_ink ≥ 300` | **7,303**（首跑）/ **11,126**（出厂镜像复跑）✔ |
| M5 被点格子真变 | 中心像素变化 > 12/通道 | `(174,189,232)` 壁纸 → `(224,224,224)` = `CO_OPEN` ✔ |
| M6 Dock 登记 | `[DOCK64] ext-add surf=<id>` | `ext-add surf=1` ✔ |
| 帧 | — | `[MINE] frame f=…` 共 113 帧 |

## 3. 单变量反向对照（`mines_rev.py`）

**只改一个变量**：`kernel/app64.cpp` 扫雷那行 `exec` `/bin/mines.elf` → `builtin:mines`，其余源码一字不动，重建后再跑同一路径。

| 判据 | 期望（撤掉搬移后） | 实测 |
|---|---|---|
| R1 回内置窗口 | 出现 `[APP] mines opened` | `[APP] mines opened diff=0` ✔ |
| R2 没有 ring-3 | **无** `[MINE] ver=1` | 无 ✔ |
| R3 没有新 surface | `[WL64] surface create` 计数 = 0 | 0 ✔ |
| R4 内置窗口真上屏 | `new_dark_ink ≥ 300` | **25,139** ✔ |

⇒ PASS。验完已把 exec 改回 `/bin/mines.elf` 并**重建最终镜像**（`build64/sysdisk.img` 45,615,104 B）。

## 4. 构建与接线（新增应用的三处，缺一处就"编了但卷里没有/点了还开内核窗口"）

1. `build64.sh`：mines 编译 + 链接（`$FONTDEMO_OBJS` + `user/apps/evshm_demo.ld`）+ 内联 Python ELF 自检
   （禁 `PT_INTERP`/`PT_DYNAMIC`、`PT_LOAD` 落在 `[0x1_0000_0000, 0x1_0001_0000)`、**≤64 KiB**）；
2. `tools/fontdemo_pack_win.py`：`--mines` + `collect()` 装 `/bin/mines.elf` 进系统卷；
3. `kernel/app64.cpp`：扫雷那行的 `exec`（唯一开关）。

三次整构建全 `EXIT=0`：搬入（ring3）→ 反向（builtin）→ 复原（ring3）。

## 5. 回归（出厂镜像、串行、每套后 `qemu=0`）

`version64` **8/8** · `store_min` **38/38** · `appstore_icon` **79/79** · `appstore` **50/50** · `viewer64` **137/137**；`QEMU_LEFT=0`。
`appstore_icon` 上一批那次 78/79 本轮未重现（首跑即 79/79，未触发 `--keep` 复跑）。
**M3 站点判据本轮未跑**（没动浏览器/夹具），如实留。
