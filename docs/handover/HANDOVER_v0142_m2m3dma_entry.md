# HANDOVER v0.14.2 —— 交接点（store_min 封口 → 下一批 M2 / M3 / DMA）

> 这是**当前唯一记忆起点**：压缩后只读这一份就能开工。
> 版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件（v0.13.1 / v0.14.1）一字未动。
> 前序细节：[HANDOVER_v0142_m14_storemin_dma.md](HANDOVER_v0142_m14_storemin_dma.md)（§3.1/§3.2 是 store_min 的完整账）、
> [HANDOVER_v0142_css_ok2_and_late.md](HANDOVER_v0142_css_ok2_and_late.md)（CSS/重建判据）、
> [HANDOVER_v0142_css_nodedata_clear.md](HANDOVER_v0142_css_nodedata_clear.md)（清 node data）。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`5f6018c3`** = 远端 `origin/main`（`git status -sb` 无 ahead/behind） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | **未打 tag、未发 Release**；已发布附件未动 |
| `qemu-system-x86_64` | **0** |
| 镜像 | **可用**（`build64/sysdisk.img` / `vimtu64-64.img` / `vimtu64-64.iso` 均出自 `EXIT=0` 的构建） |
| 工作区遗留 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，按纪律不提交） |

**store_min 尾巴已封口（本轮实跑数，非照抄）**：
`store_min64_test` **38/38 PASS（UNVERIFIED 0）**、`store_resize64_test` **41/41**、
`appstore_icon_test` **79/79**、`appstore64_test` **50/50**；每套跑完 `qemu=0`。
关键实测：`[3c] 窗口矩形=(190,120,320,240)`（客户区 318×214）、
`R4e 卡片 188,64,120x112 右缘 308<=320`、`R4d 关闭按钮 x=212..316<=320`、
`R4f 「安装/卸载」按钮 234,152,28x38（x+w=262<=320）`、
`R4c 像素腿：S1 面板矩形内 1B1F27 占 47.4%`、`R8a [WM] resize reject want=325x178 reason=min`。

**两条遗留如实登记（不冒充绿）**：
1. **日志面板（logp）本轮从未被打开**（`hit=btn-log` 一次都没有）⇒ R4c 里它按"未显示跳过"处理，
   **不宣称**"日志面板在 318 宽下不越界"。
2. **`appstore_icon` 的 `g1`（截图段宽 vs `[STORE] grid card=W`）在非 900 宽时结构上会失配**：
   像素侧来自运行时夹取 `st_card_w(a)`，打点侧仍来自宏 `ST_CARD_W`。本轮 900×560 实跑 79/79 通过，
   但换窗口宽会假红/假绿 —— 下一批要换口径（打点也打运行时值，或 g1 改成像素自洽）。

---

## 2. 被推翻的旧结论（逐条留痕，防恢复后重走弯路）

- **`.ok2` 一直生效**：上一轮判"不上色"是**判据测错了帧**（那帧 `page rect x0=-1 y0=-1`，且截图早于
  首绘 `firstpaint ms=6712`）。证据是绘制器自己打的点 `/m1css`：`DDDDDD / FF0000 / 00CC00`。
  → 工具改成 `wait_painted()` + `last_page_rect()`。
- **定时器 `(cb,p)` 去重误删续跑 —— 已排除**：`run=1`/`run=2` 的 `ctx` 地址不同、`dedup` 命中 0、
  第二趟连 `yield` 都没走到；调度器一行未改，环形退役默认关闭（`?retire=1` 才开）。
- **真阻断是 libcss 不许同一份 DOM 二次选样式**：`assert(old_node_data == NULL)` → `sig=6` → `#GP`；
  解法 = 第二趟 `dom_to_box()` 前 `nscss_clear_libcss_node_data()`（`?clear=0` 是反向对照）。
- **串口里的 `code=139` 是内核 `sigdemo` 自检**（坏指针验 SIGSEGV），**不是浏览器崩**。
- **D2「填充色 R/B 互换」已修**：NetSurf 的 `colour` 是 `0x00BBGGRR`、画布是 `0x00RRGGBB`，
  换算收在 `user/browser/vimtu_plot.c` 的 `ns_col()`（`?rgbsw=0` 反向对照）。
  **基准随之重立**：旧 `M1-1=1081` 那块"红"其实是 `.ok3(#0000ff)` 被互换后的红 ⇒
  修后 `M1-1 1081→0`、`M1-3 0→1081`（**不是产品退化**）。
- **D1「classList 改了类不生效」已修**：libdom 的 `_dom_element_set_attr` 替换分支从不重建
  `ele->classes` 缓存。补丁固化在 `tools/libdom_patch_classes.py`（幂等、`--check`/`--revert`，
  revert 与上游 `e4150b65e4e7` 逐字节相同），接进 `netsurf_lib_build_win.sh` 与
  `fetch_port_sources.py`；浏览器侧 `?clsfix=0` / `?clsdbg=1` 是反向对照与打点开关。
- **M1-4 `querySelector(All)` 空桩已补**：根因是 nsgenbind 对 WebIDL `ParentNode` 的默认空体；
  解法在 `user/browser/vimtu_js_bridge.c` 的胶水 `selector` 段（**不动 .bnd / nsgenbind**），
  并用"把 window 的 `document` 访问器包一层、第一次取用时再装方法"解决时机问题。
  正向 `--case m1a --glue selector` 5/5、不装胶水 `qn=-1` 回灰。
- **判据③（重建→重排→重绘）已像素绿**：`/m1a` 的 `setTimeout(300ms)` 实测早于第一趟转换
  ⇒ 改用 `/m1late` + `?box2=once&box2ms=5000`，L2 实测 `(0,204,0)`、整屏 1081 px，反向对照灰。
- **读盘 160 KB/s**：**批大小与 READ MULTIPLE 都已证伪**（批大小落在 `copy_ms` ±25% 抖动区间；
  QEMU 对 `SET MULTIPLE` 直接 ABRT）；真因是 **93.7% 时间在等 DRQ**；**DMA 未实现**，
  只交了可行性实测：`[ATA64] bmdma probe … vendor=0x8086 device=0x7010 class=0x01
  cmd=0x0103 bar4=0xC041 is_io=1 base=0xC040 bme=0 => BMDMA regs present`。
- **store_min 的"结构性必红 9 条"不是产品缺陷**：根因是判据/驱动侧两处机制错误 ——
  纵向抓点多加了 26 px（`[WM] place` 与 `[WM] surf` 同原点，不许加 DECO）、
  `frame_rect()` 的正则把 `[WM] resize end   id=`（三空格）写成单空格；
  `R3e` 是拿固定 320×240 一刀切（真实的 325×240 当时合法）。

---

## 3. ★ 唯一待执行任务（压缩后靠它开工，整段照抄）

M2 → M3 → DMA，严格串行，每项证据齐了才进下一项。
· M2 真实状态：POST / gzip-deflate 与 chunked 长度行修复已接但实机 1/7；
  history / localStorage 胶水因赋值错误与卡死被默认关；两条 JS 日志是否改
  write(1) 未定 → 先让 throw 页面出明确 [JS] error。
  按 Glue 二分逐段开：console → XHR → localStorage → rAF → IO → history，
  每段判据「glue ready installed=_ 且 load stage=window 仍出现」，
  哪段一开就消失停在那段。XHR/fetch 复用 vimtu_js_bridge.c 胶水模式，
  确需动 nsgenbind 先交最小影响面。交一条 >4096 B 响应判据查截断；
  Storage 6 / History 8 的 C 实现、CORS、br、grid/woff2 能补就补，
  补不了登记；绑定已生成但没实现的别写成可用，逐条回填 CSV 55 条。
  回归 css 8/8 · cssswap 4/4 · late 2/2 · m1a · js64 · browsertab 不退化。
· M3：30 个中文站逐个交像素+串口，≥18 可读可交互；
  不挑简单站凑数、不降门限、达不到如实写哪类站挡住；
  顺手收 M0 三条 UNVERIFIED（document.title 文字 / 10 Tab×1 MiB / 10s 超时真触发）。
  WebGL / WASM / Service Worker / 扩展明确不做。
· DMA：先跑「系统卷挂 AHCI」零内核改动对照，补机制性打点基线；
  copy_ms 抖动 ±25% 要多次同条件测量；PRD / BM 命令 / 完成等待 /
  失败回退四块写齐后二选一——可行就实现并交改前/改后同条件 copy_ms 与 KB/s，
  不可行就交最小方案 + 登记「未优化、DMA 属下一批」。
  未实测前不许写任何提速结论，实现后只交实测值不写倍数；
  启动反馈不倒退、version64 8/8、viewer64 137/137、qemu=0。

---

## 4. 硬纪律

每项各自整构建、QEMU 独占串行（约 3 次 × 15 min），失败保持可用镜像；
每步只回一行现象，覆盖旧版四方对账/三档自评契约；
三项收完写总交接单，逐项标「已收 / 带条件 / 未做」+ CSV 回填；
版本仍 0.14.1，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库；
禁止编造串口/像素/PASS 数，未知写 UNVERIFIED，禁止改期望值凑绿。

---

## 5. 本仓库的具体坑（都踩过，别再踩）

- 构建与 QEMU **独占串行**；`bash` 必须用 `C:\msys64\usr\bin\bash.exe`（裸 `bash` 会落到 WSL 空壳）。
- 串口/像素判据一律来自实机产物；做不到写 `UNVERIFIED`；判据红就是红。
- `third_party/` 被 `.gitignore` 忽略 ⇒ 手改必须固化成 `tools/*_patch*.py` 并接进构建与拉取脚本。
- 判据**不许用固定 sleep**：首绘在启动后 6.7 s（`firstpaint ms=6712`），要轮询。
- `[PLOT]` 打点有 armed 闸门（只记首帧）；"没有新 `[PLOT]` 行" ≠ 没重绘。
- 判据正则要容忍日志里的多空格对齐（`[WM] resize end   id=`）。
- 测试的 `consts()` / `store_geometry()` 靠 `^#define X <int>$` 读常量 ⇒
  `st.h` 的几何宏**必须保持纯整数字面量**，夹取写在 inline 函数里。
- PowerShell 的 `Set-Content/Out-File -Encoding utf8` 会写 BOM，进 commit message 会让 subject 带 `﻿`。
- `git push` 可能只断 `github.com:443`（`api.github.com` 仍 200）⇒ 见
  `github-api-push-fallback-when-git-blocked` 技能走 Git Data API 逐位复现同一 sha。
