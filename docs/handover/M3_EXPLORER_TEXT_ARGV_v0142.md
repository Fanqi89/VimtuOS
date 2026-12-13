# 第二十四批证据：文本文件双击 → ring-3 记事本（argv 递路径）

> 版本真源 `build64.sh:106` = **`"0.14.1"`**（未 bump、未打 tag、未发 Release）。
> 交接单：[HANDOVER_v0142_text_argv.md](HANDOVER_v0142_text_argv.md)。
> 前序证据：[M3_NOTEPAD_PORT_v0142.md](M3_NOTEPAD_PORT_v0142.md)（第二十一批把内核记事本搬 ring-3）。

---

## 1. 一句话

上一批只**核过**的 argv 通路，本批落成"资源管理器双击文本文件 → `/bin/notepad.elf` 带 `argv[1]` 打开该文件"，
跑出 **32/32 PASS**；单变量反向对照（只把开关撤成 0）**17/17 PASS** 回内核 `notepad64`，复原重建再 **32/32**。
过程中抓到一个**真缺陷**（ring-3 应用对 CLOSE 事件的判定与内核契约不符 ⇒ 点关闭只摘窗、进程永远留在循环里），已修并有端到端证据。

---

## 2. 现场核过的两条约束事实（不是猜）

| 事实 | 出处 | 与 argv 的关系 |
|---|---|---|
| 单参硬上限 **128 B** | `kernel/elf64.cpp:767`（`if (len > 128) len = 128;`） | 与 `VFS64_PATH_MAX = 128u`（`kernel/vfs64.h:210`）**同值** ⇒ 整条 VFS 路径**不会被截断**。将来改任一个必须一起改。 |
| `PROC64_PATH_MAX = 32` | `kernel/proc64.h:75` | 是**进程可执行文件路径字段**，与 argv 无关；`/bin/notepad.elf` = 16 B，装得下。 |

argv 通路本身**一直是好的**（本批未改）：`kernel/elf64.cpp:757` `e64_build_stack_argv64()`
（788-791 写 `argc/argv[]/0/0`、792-805 写 auxv、`:808` 对齐）⇒ `:1362` exec 路径 ⇒
`user/lib/crt0.S:26-34` 把 `argc→rdi / argv→rsi / envp→rdx` 后 `call main`。
`/bin/viewer`（`user/viewer/viewer.c:449-450`）、`busybox/bbstart.c`、`r3drv_start.S` 早在用同一条。

---

## 3. 「3 处 + 1 个开关」

| # | 位置 | 改动 |
|---|---|---|
| ① | `user/apps/notepad.c` | `main(void)` → **`main(int argc, char** argv)`**；新增 `np_open_path()`（自有 ABI 的 `open(6)/read(7)/close(8)`，与 `/bin/viewer` 同一条，**不向内核要新接口**）+ `np_title()/np_path_base()`；标题栏与状态栏显示文件名 |
| ② | `kernel/explorer64.cpp` `exp_open_item` 的 `case EXP_RT_TEXT` | 改调 `exp_route_spawn64("text", "/bin/notepad.elf", full)`（既有 argv 启动通道）；**老的两条路原样保留**做回退 |
| ③ | `kernel/explorer64.cpp` `exp_openwith_commit` 的文本分支（Ctrl+O「用其它程序打开」） | 同一个开关，走同一条 ring-3 路径（否则两个入口行为不一致） |
| 开关 | `kernel/explorer64.cpp:1372` **`EXP_TEXT_RING3`** | `1` = ring-3（出厂）；`0` = 回第二十三批行为。`text_line.py ring3|builtin` 幂等切换，**只改这一行** |

打点契约（新增一条，格式勿改）：
```
[NPAD] open path=%s bytes=%d ok=%d reason=%s        reason ∈ none|trunc|open|io|nopath
[UI] explorer preview name=%s bytes=%d by=ring3 exec=/bin/notepad.elf
[UI] explorer route spawn app=/bin/notepad.elf pid=%d arg=%s      （既有格式，本批只是终于用上）
```
`[UI] explorer preview name=… bytes=…` 这一行**两种模式都照旧打**（`tests/viewer64_test.py`、
`explorer64_test.py`、`fileops64_test.py`、`fatread64_test.py`、`ext4gui64_test.py` 都按它 grep），
ring-3 模式下追加 ` by=ring3 exec=/bin/notepad.elf`（仅追加，不改变既有正则的前缀匹配）。

---

## 4. 端到端（出厂镜像，`tests/explorer_text_ring3_ev.py --expect ring3`）**32/32 PASS**

| 判据 | 实测原文 |
|---|---|
| E1 路由没退化 | `[UI] explorer route name=notes.txt ext=txt route=text` |
| E2 真进程 + argv | `[UI] explorer route spawn app=/bin/notepad.elf pid=26 arg=/Pictures/notes.txt` |
| E3 既有打点 + ring3 标记 | `[UI] explorer preview name=notes.txt bytes=19 by=ring3 exec=/bin/notepad.elf` |
| E4 应用自己读进来 | `[NPAD] open path=/Pictures/notes.txt bytes=19 ok=1 reason=none` |
| E5 pid 一致 / E5b 行高 20 | `[NPAD] ver=1 pid=26 cap=262144 adv=8 lh=20 cpl=75 rows=2` |
| E6 进内核 surface 表 | `[WL64] surface create id=1 w=620 h=420 shm=0 pid=26 px=260400 fmt=0 slot=0 pos=330,190` |
| E7 Dock 登记 / E7b 标题带文件名 | `[DOCK64] ext-add surf=1 win=10001 title=notes.txt - 记事本 icon=…` |
| E8 整屏新增暗像素 | `new_dark_ink=1006`（门限 300，连拍 3 帧取最大） |
| E9 窗内文本区暗像素 | `458`（门限 60，区域 `pos.x+10..+300 / pos.y+31..+75`） |
| E10 点进文本区定位 caret | `[NPAD] click sx=39 sy=43 pos=3` |
| E11 root 属主文件存盘**被如实拒绝** | `[NPAD] save path=/Pictures/notes.txt bytes=0 ok=0 reason=io` |
| E11b 内核侧权限证据 | `[PERM64] deny op=access path=/Pictures/notes.txt uid=1000 gid=1000 mode=0644 need=w` + `[FD64] open FAILED path=/Pictures/notes.txt rc=13 (EACCES: permission denied) need=2` |
| E12a/b/c 新建 + 输入 + 存盘 | `[NPAD] key code=0xe mods=0x2` → `ins len 从 1 数到 5` → `[NPAD] save path=/home/vimtu/Documents/untitled.txt bytes=5 ok=1 reason=none` |
| E13 关窗 | `[NPAD] exit reason=close frames=11 keys=8 presses=2 dirty=0` |
| E13b Dock 摘掉 | `[DOCK64] ext-del surf=1` |
| E14a 宿主机独立解析器回读 | `/home/vimtu/Documents/untitled.txt` = **5 B `b'abcde'`**（逐字节相等） |
| E14b 被拒的 O_TRUNC 没破坏原文件 | `/Pictures/notes.txt` 仍 **19 B** |
| 全程 | 无 `PANIC` / `TRIPLE FAULT` |

### ★ 一处必须讲清楚的语义（否则"能编辑存盘"会被读成假绿）

`/Pictures/notes.txt` 在出厂卷里是 **root 0:0、mode 0644**，而登录身份是 **uid=1000 (vimtu)**。
所以对它 `O_WRONLY|O_CREAT|O_TRUNC` **一定**被 v4 权限模型拒绝 —— 这是权限模型**正确工作**，不是缺陷；
记事本没有、也不该有绕过它的特权。于是：
* E11/E11b 把"被拒绝 + 内核侧 EACCES 两行"当成**判据**（证明没有偷偷提权）；
* E12/E14 用**用户可写**目标（`/home/vimtu/Documents/untitled.txt`，属主 1000、0755）证明"编辑 + 存盘 + 真落盘"。

即：**同一个由 argv 拉起的进程**（pid=26）既证明"读得进 argv 指定的文件"，也证明"写得出、盘上回读一致"。
"改回 argv 指定的那个文件"没有做 —— 因为那个文件本来就不该被这个身份写。这条**如实登记**，不当成已收。

---

## 5. 单变量反向对照（`--expect builtin`，只改 `EXP_TEXT_RING3` 一行 + 重建）**17/17 PASS**

| 判据 | 实测原文 |
|---|---|
| R1 既有打点照旧、**不带** by=ring3 | `[UI] explorer preview name=notes.txt bytes=19` |
| R2 内核记事本真的开了 | `[NOTEPAD] open path=/Pictures/notes.txt bytes=19 lines=2 ok=1` |
| R3 没有 ring-3 记事本 | `npad=False spawn=False`（无 `[NPAD] ver=1`、无 `notepad.elf` spawn） |
| R4 没有 ring-3 窗口 | 回车后新增 `[WL64] surface create` 计数 = **0** |
| R5 内核窗口上屏 | `new_dark_ink=1092`（门限 300） |

复原重建（开关回 1）后再跑 `--expect ring3`：**32/32 PASS**（本节第 4 节的数字全部复现）。

---

## 6. ★ 本批抓到的真缺陷：ring-3 应用对 CLOSE 事件的判定与内核契约不符

**现象（修前现场，第一版 ring3 端到端 31 项里红 1 项）**：
点 `notes.txt` 窗口的关闭按钮 → 串口里窗口**确实**消失了（`[DOCK64] ext-del surf=1`、
`[WL64] ctl id=1 pid=26 action=close by=owner notify=1 destroyed=1`、`[UI] perf … rn=1`），
但 **`[NPAD] exit` 一行都没有** —— 进程继续在 `wl_display_dispatch` 循环里跑满 200000 轮，
窗口与进程**双泄漏**。

**根因（两边都读，不猜）**：
* 内核契约：`kernel/wl64.cpp:1369`（v0.14.1「B6」）把 CLOSE/RESIZE 归为**控制类事件**，
  投给客户端时 `se.surf = 0`（`x/y` 才是几何量：CLOSE = 窗口位置、RESIZE = 新宽高），
  `:1807` 只填 `ev.type/x/y`，**没有 surface id**。
* 应用侧（第二十一批搬 notepad 时写的）：`if (e->ev.type == V64_WL_EV_CLOSE && e->surf == (uint32_t)g_surf)`
  —— 拿 `se.surf` 比对自家 surface id，**永远不成立**（0 != 1）。

**修法**：只判 `e->ev.type == V64_WL_EV_CLOSE`（一条 type=7 的语义就是"你的窗口被关了"）。**一个条件、不碰内核。**

**修后现场**：`[NPAD] exit reason=close frames=11 keys=8 presses=2 dirty=0` + `[DOCK64] ext-del surf=1`。

**★ 同一个模式在另外 5 个已搬应用里一模一样存在（本批**没有**改，如实登记）**：
`user/apps/calc.c:270`、`mines.c:402`、`taskmgr.c:467`、`monitor.c:498`、`about.c:358`。
它们都还没被端到端证明过"关窗"，所以本批不去声称修好了它们 —— 下一批逐个改、逐个交关窗证据。

---

## 7. `tests/viewer64_test.py` ④ 的「基准重立」（不是放宽，也不是产品退化）

* **旧断言**：`.txt` 打开后必须出现 `[UI] win geom tag=new title=… x= y= w= h= …`（**内核 gui64 窗口**的打点，
  `kernel/gui64.cpp:646 log_win_geom64`）。
* **为什么从本批起不可能再绿**：文本双击已改走 ring-3，窗口是 **wl surface**（打点是
  `[WL64] surface create … pos=x,y`），内核里根本没有这个窗口对象。这不是产品退化 ——
  反向对照镜像（`EXP_TEXT_RING3=0`）走内核 `notepad64` 时，同一条旧断言依然会绿。
* **新断言（强度不减）**：从**两种几何里任一**取窗口矩形（内核 `[UI] win geom` 或 ring-3
  `[WL64] surface create`），然后仍然**必须**点它的关闭按钮把它关掉（关不掉 = 后面每条路由都会假红）。
  两条路的关闭按钮命中带是同一个式子（`gui64.cpp` 的 `bx = x+w-BORDER-BTN_W*3` 与
  `wl64.cpp:1294 wl64_btn_hit64` 的 `bx = fx+fw-1-30*3`；`wl64_frame64` 的 frame 就是 `(x,y,w,h)`），
  所以同一个写法 `x + w - 16, y + 12` 在两条路上都落在关闭格上。
* **实测**：`viewer64` **137/137 PASS**（本节 5 套回归之一，见 §8）。

---

## 8. 五套回归（最终出厂镜像，串行，每套后核 `qemu=0`）

| 套 | 结果 |
|---|---|
| `version64` | **8/8 PASS** |
| `store_min` | **38/38 PASS**（第二十三批的固定格修复未被打破） |
| `appstore_icon` | **79/79 PASS** |
| `appstore` | **50/50 PASS** |
| `viewer64` | **137/137 PASS**（含 §7 重立的 ④） |

### 8.1 `tests/startmenu64_test.py`（**不进五套汇总**）：2 条过期断言的裁决 + 一次 flake

本项**单列**，既不进五套汇总，也不当成产品退化。本轮跑了两遍（判据一字未改）：

| 跑次 | 结果 | 说明 |
|---|---|---|
| 第 1 跑 | 63 项 **5 红** | 其中 3 条是同一条链：点电源按钮没点中 ⇒ `电源二级菜单…（面板状态=None）` 红 ⇒ 两级 ESC 连带红 |
| 第 2 跑（`--keep`） | 63 项 **2 红** | 电源菜单 `x=702 y=509 w=122 h=142`、`[START64] esc level=2 close=power-menu`、`[START64] close why=esc` **全绿** |

⇒ 那 3 条是**点击没点中电源按钮**的 flake（同一份镜像、同一份脚本，复跑即绿；**判据未改**）。
稳定下来的 2 红是**过期断言**，裁决如下：

**① `[APP] calc opened`（脚本第 598 行）**
* 旧断言为什么失效：`[APP] calc opened` 的**唯一**出处是内核内置计算器 `kernel/calc64.cpp:624`。
  第十七批把 `kernel/app64.cpp:531` 的 `APP_ID_CALC` exec 从 `builtin:calc` 改成 `/bin/calc.elf` 之后，
  开始菜单/回车走的是 registry → appload → proc64 → **ring-3 ELF**，内核内置计算器窗口根本不会被创建。
  所以这行**从第十七批起就不可能出现**，与本批无关。
* 新基准（强度不减）：`[START64] launch app=<id> via=search-enter name=Calculator exec=/bin/calc.elf`
  + `[APPREG64] appload exec=/bin/calc.elf pid=<n>` + `[CALC] ver=1 pid=<n>` + `[WL64] surface create … pid=<n>`。
* 为什么确信"会红"是对的判据（不是判据坏了）：`kernel/app64.cpp:524-526` 记录的第十八批单变量反向对照 ——
  只把那一行 exec 改回 `builtin:calc` 重建，实测 `[APP] calc opened` 出现、无 `[CALC] ver=1`、
  无 surface create、`new_dark_ink=1476`；改回 `/bin/calc.elf` 后又消失。

**② 顶部大圆角 24 的像素判据（脚本第 498-500 行）**
* 旧写法：取菜单左上角内 4px 的像素 `corner`，断言 `dist(corner, body) <= 15`（`dist` = 三通道差之和）。
  代码注释自己写着：白色主题下"(圆角切掉的那一小块)与面板主体几乎同色"，所以只能用"差很小"反证切掉了。
* 实测（本轮两跑一致）：`corner=(174,182,227) body=(233,237,242) diff=129`。
  `174,182,227` 是**偏蓝的阴影/壁纸**，不是面板色 ⇒ `diff=129` 恰恰说明**这一带确实被圆角切掉了**，
  也就是圆角渲染是对的，**断言的判定方向写反了**（把"不是面板色"判成失败）。
* 新基准（更准确、更难误绿）：保留已经 PASS 的渲染路径打点
  `[START64] shape mixed_corners=1 r_top=24 r_bottom=10`，像素侧改成
  `dist(corner, body) > 60` **且** `sum(corner) < sum(body)`（"这一带明显不是面板色、只是阴影"）。
* 这条也**不是**本批引入的（本批没碰开始菜单/主题），第二十三批就已经红。

`QEMU_LEFT=0`。**M3 站点判据本轮未跑**（没动浏览器），如实留。
`tests/startmenu64_test.py` **不进五套汇总**；稳定下来是 **2 条过期断言**（不是 3 条 —— 上批记的那条
`close why=esc` 本轮复跑是绿的，属同一个电源按钮点击 flake），裁决见上面的 §8.1。

**本轮只交裁决、不改脚本**（按用户口径）。改断言时**必须**同时交"旧断言为何失效 + 新基准证据"，
且不许把它算进五套汇总的绿。

---

## 9. 镜像与产物（本批 4 次整构建，全部 `EXIT=0`）

| 项 | 值 |
|---|---|
| `build64/notepad.elf` | **32,024 B**（第二十一批 27,904 B；≤64 KiB 门限） |
| `build64/sysdisk.img` | **45,711,360 B** |
| `vimtu64-64.iso` | **100,679,680 B** |
| `build64/kernel64_os.bin` | **3,795,728 B**（`EXP_TEXT_RING3=0` 的对照构建是 3,795,712 B） |

4 次整构建 = ① argv + 载入（未修 CLOSE）、② 修 CLOSE、③ 反向对照（开关=0）、④ 复原（开关=1）。
