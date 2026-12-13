# M3 · 第二十三批证据：窗口应用两连搬（monitor + about）+ crt0 argv 只读勘察

> 版本仍 **0.14.1**；未打 tag、未发 Release、不动已发布附件与软件库仓库。
> 交接单：[HANDOVER_v0142_monitor_about.md](HANDOVER_v0142_monitor_about.md)
> 前序：[M3_TASKMGR_PORT_v0142.md](M3_TASKMGR_PORT_v0142.md)（第二十二批：任务管理器 + /proc 4 组前置）

## 1. 本批搬了两个「窗口应用」（都在 gui64 这一桶里，各自**一次搬完**）

| 应用 | 内核原实现 | ring-3 版 | 产物 |
|---|---|---|---|
| 系统监视器 | `kernel/gui64.cpp:3371-3452`（`mon_draw` / `app_monitor_open64`，420×340） | `user/apps/monitor.c`（520 行） | `/bin/monitor.elf` **23,376 B** |
| 关于 VimtuOS | `kernel/gui64.cpp:3460-3506`（`about_draw` / `app_about_open64`，400×260） | `user/apps/about.c`（377 行） | `/bin/about.elf` **14,808 B** |

两个都：卷交付、内核零字节、≤64 KiB 门禁内、文字走 34 号 `wl_text_raster` 的 8-bit 覆盖率自合成、
不内置字库/字符串表（`.bss` 分别 13.8 KiB / 13.8 KiB）。

**为什么是这两个**（归属裁决，见交接单 §2.1）：24 项清单里 §2 第 2 顺位的下一项 `terminal64`
被"shell 服务协议先要有 ABI 替代"卡住；`settings64`（202 KB、6+ 页控件）与 `explorer64`（244 KB）
一次搬不完。这两个窗口属于 **gui64 这一桶**（§3 第 3 顺位第 1 项），**各自是完整单元**、数据面已经由
上一批的 `/proc` 合成文件覆盖 ⇒ 本批能一次搬完并端到端证明。**不把"部分搬"冒充"整桶搬完"。**

## 2. 枢纽面改动（本批只有一处，且是纯追加）

`kernel/vimtufiles64.cpp` 的 `vimtu_meminfo64()`：首行末尾追加 **` ram=<MiB>`**（= `mem_total_ram_64()`，
mem_64.h:252，E820 usable 总量）。
理由：这两个窗口在内核版里直接用 `mem_total_ram_64()` 显示"物理内存 / RAM"；不补这一格，搬过去就得把那行
删掉或换成页池 —— 那是**降级**，不是等价搬迁。纯追加 token，按 key 解析的旧读者（taskmgr）不受影响。
实测 meminfo 从 **301 B → 309 B**（+8 B），仍在 512 B 上限内。契约文档已同步
（`TASKMGR_PROC_FILES_v0142.md` + `M3_TASKMGR_PORT_v0142.md`）。

其余三处接线（组长独占）：
* `build64.sh`：两个应用块（clang → `$LD -T evshm_demo.ld` → 内联 ELF 自检 → 体积打印）+ 装卷调用加 `--monitor/--about`；
* `tools/fontdemo_pack_win.py`：`collect()` 两条 + 两个 `add_argument`；
* `kernel/app64.cpp`：**两行独立开关**（`APP_ID_MONITOR`、`APP_ID_ABOUT`），由 `app_line.py <app> <ring3|builtin>` 幂等切换。

构建日志实证：
```
==> ★ 第二十三批：/bin/monitor.elf（内核内置窗口搬用户态；**不内嵌**内核）
    monitor.elf 自检 OK：entry=0x100000200 phnum=8 segs=5 size=23376 B
==> ★ 第二十三批：/bin/about.elf（内核内置窗口搬用户态；**不内嵌**内核）
    about.elf 自检 OK：entry=0x100000200 phnum=8 segs=5 size=14808 B
```

## 3. 端到端判据（出厂镜像）

### 3.1 系统监视器 `tests/monitor_ev.py --expect ring3` → **13/13 PASS**

```
[APPREG64] appload exec=/bin/monitor.elf pid=26 kind=elf rc=0 load_ms=332 layout=1 size=23376
[MON] ver=1 pid=26 w=420 h=340
[MON] seat=1 surf=1 shm=3 bytes=571200
[WL64] surface create id=1 w=420 h=340 ... slot=0 pos=430,230
[DOCK64] ext-add surf=1 win=10001 title=系统监视器 icon=0
[MON] src name=vimtu/sysinfo bytes=55 ok=1
[MON] src name=vimtu/meminfo bytes=309 ok=1
[MON] sys cpu=99 pct fps=3 wins=0
[MON] mem ram=510 total=90080 free=89707 heap=31209536 hypertotal=50331648
[MON] rows=10
```
| 判据 | 实测 |
|---|---|
| M1 ring-3 进程 | 上面 `appload` + `[MON] ver=1 pid=26` |
| M2 内核给落点 | `id=1 slot=0 pos=430,230 w=420 h=340` |
| M3 两组文件真读到 | `sysinfo bytes=55 ok=1`、`meminfo bytes=309 ok=1` |
| M4 数值可解析 | `sys cpu=99 pct fps=3 wins=0`、`mem ram=510`（>0） |
| M5 像素上屏 | `new_dark_ink` **1533**（首跑）/ **复核 PASS**，门限 300 |
| M6 文本真落墨 | 窗内首 3 行暗像素 **2027**，门限 60 |
| M7 Dock 登记 | `[DOCK64] ext-add surf=1` |
| 附加 | `rows=10`、无 PANIC / 无 TRIPLE FAULT |

### 3.2 关于 `tests/about_ev.py --expect ring3` → **12/12 PASS**

```
[APPREG64] appload exec=/bin/about.elf pid=26 kind=elf rc=0 load_ms=292 layout=1 size=14808
[ABOUT] ver=1 pid=26 w=400 h=260
[ABOUT] seat=1 surf=1 shm=3 bytes=416000
[WL64] surface create id=1 w=400 h=260 ... slot=0 pos=440,270
[DOCK64] ext-add surf=1 win=10001 title=关于 VimtuOS icon=0
[ABOUT] src name=version bytes=58 ok=1
[ABOUT] verline text=VimtuOS 0.14.1 x86_64 (VimtuOS kernel; /proc is synthetic)
[ABOUT] src name=vimtu/meminfo bytes=309 ok=1
[ABOUT] ram mb=510
```
| 判据 | 实测 |
|---|---|
| A1 ring-3 进程 | 上面 `appload` + `[ABOUT] ver=1 pid=26` |
| A2 内核给落点 | `id=1 slot=0 pos=440,270 w=400 h=260` |
| A3 `/proc/version` 真读到 | `src name=version bytes=58 ok=1` |
| A4 版本行是真值 + RAM | `verline text=VimtuOS 0.14.1 ...`（含 `VimtuOS`）且 `ram mb=510`（>0） |
| A5 像素上屏 | `new_dark_ink` **1713**（首跑）/ **复核 PASS**，门限 300 |
| A6 文本真落墨 | 窗内 content 区暗像素 **1617**，门限 60 |
| A7 Dock 登记 | `[DOCK64] ext-add surf=1` |
| 附加 | 无 PANIC / 无 TRIPLE FAULT |

## 4. 单变量反向对照（逐个撤、逐个复原）

**monitor**（只把 `APP_ID_MONITOR` 那行改回 `builtin:monitor` 重建）：`--expect builtin` → **9/9 PASS**
* R1 `[APP] monitor opened` 出现（内核窗口那条既有日志）
* R2 整份日志 `[MON] ver=1` **0 条**
* R3 回车之后新增 `[WL64] surface create` **0**（mark 前 242,272 字节，之后新增 0）
* R4 `new_dark_ink` **1706**

**about**（只把 `APP_ID_ABOUT` 那行改回 `builtin:about` 重建）：`--expect builtin` → **9/9 PASS**
* R1 `[APP] about opened` / R2 无 `[ABOUT] ver=1` / R3 新 surface **0**
* R4 `new_dark_ink` **1836**

**复原复核**：两行都改回 `/bin/*.elf` 重建出厂镜像 → `--expect ring3` 再跑：monitor **13/13**、about **12/12** 全 PASS。

## 5. crt0 argv 只读勘察（本批只核、不实现）

**结论：argv 通路存在，而且标准。**

| 段 | 状态 | 依据 |
|---|---|---|
| 装载栈布局（argc/argv/envp/auxv，SysV） | **已有** | `kernel/elf64.cpp:757`（`e64_build_stack_argv64`，788-791 依次写 argc/argv[]/0/0）+ `:1362` |
| 入口 GPR | 全 0（参数只走栈） | `kernel/proc64.cpp:1675-1678`、`kernel/usermode64.cpp:646-655` |
| ring-3 crt0 取参 | **已有** | `user/lib/crt0.S:26-34`：`movq (%rsp),%rax` → `cmpq $1/$16` → `rdi=argc`、`rsi=8(%rsp)`、`rdx=envp` → `call main` |
| 现有程序在用 | **已有** | `user/viewer/viewer.c:449-450`（`main(int argc,char** argv)` 读 `argv[1]`）、`user/busybox/bbstart.c:14-17`、`user/drivers/r3drv_start.S:14-15` |
| `notepad.elf` 接参 | **缺失** | `user/apps/notepad.c:651` 是 `int main(void)` |
| explorer 双击分支 | **缺失** | `kernel/explorer64.cpp:2722` 仍调内核 `notepad64_open64(full)` |

**另外两条既有死代码（有人写、没人用）**：
1. `kernel/gui64.cpp:3774-3781`（按 `arg1[0]` 走 argv 版启动）+ `app_launch_exec_argv64`（`:3880`）
   —— 全仓库**没有任何调用点**传非空 `arg1`（唯一调用点 `:3950` 传 `nullptr`）。
2. `kernel/wl64.cpp:2441-2446` 给 full 模式准备 `av_full[1]="--full"`，而 `user/apps/wlclient.c:133` 是 `main(void)`。

**影响面裁决（下一批实现时只需动 3 处 + 1 个开关，不碰装载栈/crt0）**：
① `notepad.c` 改 `int main(int argc, char** argv)` 并在 `argc>=2` 时打开 `argv[1]`；
② `explorer64.cpp:2722` 加一个分支开关：文本文件走 `/bin/notepad.elf` + argv；
③ 走既有的 `app_launch_exec_argv64`（或 explorer 直接 `proc64_start_elf64_argv64`）。
约束（实测事实，不是猜）：`PROC64_PATH_MAX = 32`（`kernel/proc64.h:75`）是**进程路径字段**上限，
argv 单参在 `elf64.cpp:767` 处有 **128 B** 截断 —— 长路径要留意这两条。
**本批没实现、没改任何一行相关代码。**

## 6. 表位（先核再搬，本批不扩表）

窗口 **6** / surface **12** / SHM **16** 未动；第 7 个常驻窗口回落槽 0 仍是已知上限。
本批两个应用是**测试里各开一个**（monitor 落 `slot=0 pos=430,230`、about 落 `slot=0 pos=440,270`），
同时常驻最多 2 个 ⇒ **不需要扩表**，也就没有"扩表单独一批"的前置。

## 7. 已知限制（不许写成已收）

* monitor 的**行距**照内核原版：标题→`lh+6`、owner→`lh-4`，所以不是所有行都严格等距 20（1:1 对齐 mon_draw 的直接结果）。
* about 是**静态页**：启动时各读一次 `/proc/version` 与 `/proc/vimtu/meminfo`，之后每秒只重绘同一帧（不重读）。
* 两个窗口都没有滚轮/缩放/最小尺寸协商（`wl_surface_resize` 本批不碰）。
* `taskmgr` 只读第一版的四条限制（结束按钮 / kill(62) / 滚动 / 15 行 / 全量重绘 / 行高 20）**原样留**，本批未动。
