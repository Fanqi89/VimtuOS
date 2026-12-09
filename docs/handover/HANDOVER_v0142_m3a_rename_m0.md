# HANDOVER v0.14.2 —— M3-a 交互修复 + rename 通用回归；M3 30 站判据重写中

> 版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件与软件库仓库未动。
> 前序：[HANDOVER_v0142_m2_done_m3_pilot.md](HANDOVER_v0142_m2_done_m3_pilot.md)（M2 收口 + M3 试点定因）。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| 版本真源 | `build64.sh:106` = `"0.14.1"`（未 bump） |
| tag / Release | 未打、未发；已发布附件未动 |
| 镜像 | 本批两次整构建 `EXIT=0`（含 PageDown/title 改动） |
| `qemu-system-x86_64` | **0**（每次跑完都核过） |

### 本批做完的

1. **M3-a 缺陷 1「PageDown 没接」已修**（`user/browser/vimtu_main.c`）：
   根因 = `browser_window_key_press()` 只把键喂给文本输入链，普通页面上 `handled=0`
   （实机 `[BROWSER] page key code=0xF7 handled=0`）。新增 `page_key_scroll()`：
   PageDown/PageUp 一屏、↑/↓ 一行、Home/End 头尾，走与滚轮/滚动条同一套
   `window->set_scroll` 夹取（`browser_window_get_extents` 内容总高）；核心先吃，核心不吃才落到它。
   新打点：`[BROWSER] page scroll key code=0x%02X scrolly=%d/%d handled=%d`
   （无滚动区间时 `handled=0 reason=no-scroll-range`，不假装滚了）。
   实机（people）：`scroll key … handled=1`、`scroll_diff=0.3221`、第二帧页墨 55689 ⇒ **可动 PASS**。

2. **M3 判据重写（第一版是假绿，必须留痕）**：
   第一版 READ = "整屏与桌面基线差异占比 ≥ 0.05"，6 站全 PASS —— 但它们的串口里
   `[BROWSER] paint … ink=0.0%`、`[PLOT]` **0 条**，即**一帧内容都没画**；"差异"只是
   "浏览器窗口白底 vs 桌面壁纸"。真因是没等页面转换完成就截图：
   example.com（1963 B）也要 **26 s** 才 `render boxes=8`，people.com.cn（133 KB）一次 300 s 排出、
   另一次 240 s 内没排出来（本机读盘 ≈160 KB/s、无 DMA）。
   现行判据（三证）：`render boxes>0` + `[PLOT] rect|text|bitmap ≥1` + 截图"相对桌面**新出现的暗像素** ≥300"；
   `paint … ink=` 只作参考（它只在前 10 帧与每 30 帧才打印，采样不到就会假 0.0%）。
   反向对照（不许撤）：滚动第二帧必须**仍是页面**（新暗像素仍 ≥300）。
   `RENDER_WAIT_S` 已从 240 提到 **600 s**。

3. **rename 通用路径回归（有实证，没被内核改动弄坏）**：
   `vpm64_test` 全量 **141/141 PASS**；`--keep --phases P0` **17/17 PASS** 并留下日志：
   `[VPM] db save entries=1/2 … via=rename`（6 次，`via=copy` 0、`db save downgrade` 0）、
   `[VFS64] rename replace target idx=86`（5 次 = 替换分支真的走到）、
   `[VPM] index commit ok path=/var/lib/vpm/index/vpm.db sha=ece9d1b9e654e039`、
   `[VPM] registry append path=/etc/apps.json … kept=12/13`。
   事实澄清：**只有 vpm 状态库与索引是 tmp→rename**；`apps.json`（`kernel/app64.cpp:704`、
   `user/vpm/vpm.c:235`）与 `dock.conf`（`kernel/gui64.cpp:1707`）都是**就地写**，
   本次 rename 语义改动碰不到它们。

4. **M0 三条**：
   * **10 s 超时真触发 —— 已收**：`[JS] timeout ms=10000`（js64 J4d 绿，`/hang` 页）。
   * **`document.title` —— 仍 UNVERIFIED，但根因已定位**：夹具里 `document.title='…'` 之后
     装饰栏不变。链路事实：`content__set_title()`（content.c:1082）只存字符串、**不发通知**；
     `browser_window` 只在内容就绪时读一次（browser_window.c:753）；
     `dom_default_action_DOMSubtreeModified_cb()`（dom_event.c:724-731）要求 `htmlc->title == node`，
     而 `document.title=` 换的是 `<title>` 的**文本子节点**，事件 target 是文本节点 ⇒ 永不匹配。
     本批已加前端拉取 `vimtu_window_sync_title()`（`vimtu_table.c`，事件循环里一次 strcmp + 变了才推），
     实机 `[BROWSER] title sync` **0 条** ⇒ content 里的 title 根本没变。
     **下一批要动的是第三方补丁**：`tools/netsurf_patch_html.py` 再加一个 hunk，
     让该回调在 `node` 的父节点是 `htmlc->title` 时也 `html_process_title()`。
   * **10 Tab × 1 MiB —— 仍 UNVERIFIED**：前端没有"开第 N 个 Tab"的无键盘入口，
     `browsertab64_test` 只到 2 个 Tab；需要 `/etc/browser.home` 支持多行 = 多 Tab（产品改动）。

### M3 30 站：**未完成**（本轮只拿到 3 站有效数据）

| 站 | 读数 | read | inter |
|---|---|---|---|
| people | boxes=3411 / plot=19 / 页墨 14526 | PASS | PASS（handled=1、diff 0.3221、第二帧墨 55689）|
| xinhua | boxes=3299 / plot=24 / 页墨 36381 | PASS | UNVERIFIED（两帧有差异 0.2023，但没取到 handled=1）|
| cnblogs | boxes=16 / plot=11 / 页墨 1852 | PASS | UNVERIFIED（内容不足一屏，无可滚区间）|
| sina_news | http=**302**、fin=6505 | FAIL | UNVERIFIED（302 不跟随，本轮不修）|
| 其余 26 站 | — | UNVERIFIED | UNVERIFIED |

`docs/handover/M3_SITES_v0142.csv` 已按判据 v2 重写（旧版读数一律标"作废"）。
**离 ≥18 站的目标还差得远**，且不是"站难"，是**每站要 5-6 分钟**（376 s/站实测）：
30 站 ≈ 3 小时独占 QEMU。下一批第一件事就是把这 30 站跑完并逐站填表。

---

## 2. 被推翻的旧结论

* **"试点 6 站可读 5/6"** → 假绿。判据只看整屏差异；串口证明一帧内容都没画（`ink=0.0%`、`[PLOT]=0`）。
  换三证后才敢说"可读"。
* **"点击后 ink=0.0% 是重绘把内容清空"** → 也是误判：`ink=0.0%` 从第 1 帧就是 0（点击前也是），
  真因是"没等转换完成"；点击那条 `paint frame=10 ink=0.0%` 只是**第 10 帧恰好被抽样**。
* **"滚动判据用 scroll_diff 就行"** → 仍保留，但必须配"第二帧仍是页面"的反向控制
  （点击若把窗口弄没，两帧差异照样很大）。
* **"vpm 全绿就说明 rename 替换没问题"** → 不够：`vp_db.c` 有 copy 兜底，全绿也可能是 downgrade。
  必须看 `via=rename` 且 `via=copy`/`downgrade` 计数为 0（本批已按这个口径取证）。
* **"`document.title` 只差内核一行打点"** → 不是，缺的是 libdom 事件 target 与 `htmlc->title`
  不相等这一层（详见 §1.4）。

---

## 3. ★ 唯一待执行任务（下一轮从这里开工）

1. **跑完 M3 30 站**（`py -3 tests/js_m3_test.py`，判据 v2、`RENDER_WAIT_S=600`）：
   逐站填 `M3_SITES_v0142.csv`；不挑站、不降门限；目标 ≥18 站 `read=PASS 且 inter=PASS`，
   达不到就按"超时 / 302 / 无内容 / 无滚动区间"分类写清楚哪类站挡住。
   预计 3 小时独占 QEMU，**期间不跑别的 QEMU 任务**。
2. **M0-1 收尾**：给 `tools/netsurf_patch_html.py` 加 hunk（父节点是 `htmlc->title` 时也
   `html_process_title()`），然后 `js64 --only J1` 断言 J1b 绿；幂等 + `--check`/`--revert` 必须齐。
3. **M0-2（10 Tab × 1 MiB）**：给 `/etc/browser.home` 加"多行 = 多 Tab"（`inject_home.py` +
   前端逐行开窗），再写"10 Tab × 1 MiB 数组"判据；做不到就继续如实登记 UNVERIFIED。
4. M3 收完再回 DMA（按老口径：AHCI 对照 + 机制打点基线 + `copy_ms` 多次同条件，未实测不写提速结论）。

---

## 4. 硬纪律（本批新增/加强）

* 判据**必须能被反向对照证明会红**：M3 的三证现在有 `--build-only` B3（两张纯白图 → 新暗像素 0）
  与 B4（合成 60 行黑条 → 73980 ≥ 300）两条自证。
* **不许拿"差异占比"当"内容存在"**：内容存在只能由"程序自己说画了（`[PLOT]`/`ink`）+ 屏幕上真有的暗像素"证明。
* QEMU 独占串行；构建期间不许有 QEMU（本批踩过一次，只能杀掉重跑）。
* `Edit` 的 PUT 行号会漂 —— 本批又错了三次（`CK_TEXT`、M2-5、csdn 站点行、`save()`）。
  规则：**每次 PUT 前先 Read 目标区**，改完 `py -m py_compile` + 通读。
* PowerShell 脚本一律 ASCII 注释（中文会被 PS5.1 当 ANSI，尾字节吃掉引号/续行）。
* commit message 用 `Write` 工具生成并核前三字节不是 `EF BB BF`。
* 版本仍 0.14.1，不打 tag、不发 Release、不动软件库仓库。

---

## 5. 本轮追加（M3 收尾第 1 步：对账 + xinhua 定因）

### 5.1 扫描进度与口径对齐

* 30 站扫描用判据 v2（三证：`render boxes>0` + `[PLOT]>=1` + 截图新暗像素 >=300；
  `RENDER_WAIT_S=600`）。写 CSV 的时机 = **每站跑完立刻 `save()`**，
  所以"日志第 N 行"与"CSV 已填行数"天然应该相等，不存在两套口径。
* 本轮新增对账脚本（scratch `m3_reconcile.py`）：逐站比 `log read/inter` vs `CSV read/inter`，
  并检查是否还残留"作废"占位行。最新结果：**log_sites=21、不一致=0、旧行未覆盖=0**
  （未扫描的 9 站仍是占位行，标"判据 v2 未测"）。
  ★ 坑：后台扫描日志是 PowerShell `*>` 写的，PS 5.1 写 **UTF-16LE** ——
  第一次对账按 utf-8 读得到 0 行，改成按字节判编码才对上。脚本里已固化。
* 已扫 21 站的口径：**read PASS 8 / FAIL 13，inter PASS 2**。

### 5.2 xinhua 单独定因（**不是**判据没发键，也**不是**内核输入路由）

日志证据（`m3_xinhua.log`）：
```
30769 [EV64] attach pid=26 focus=26           <- 内核侧焦点确实给了浏览器
30771 [BROWSER] kbd focus request reason=click
30772 [BROWSER] focus page reason=click-page
30781 [BROWSER] tab switch from=0 to=1 n=2    <- ★ 点击之后该站自己新开了一个 Tab
30783 [BROWSER] focus addr reason=switch      <- ★ 新 Tab 默认焦点=地址栏，并被重新打成 addr
30785 [BROWSER] tab new n=2 active=1
31130 [BROWSER] addr key code=0xF7 len=49 url=http://www.xinhuanet.com/politics/xxjxs/index.htm
```
结论：PageDown **到了浏览器进程**（`addr key code=0xF7` + `key up ignored code=0xF7` 为证），
但因为"点击 → 该站 window.open/target=_blank 新开 Tab → 新 Tab 激活且焦点在地址栏"，
键走了 `addr_key()`，`page_key()` 一次没调，所以 `page key code=`/`page scroll key=` 都是 0。

排除法：
* 不是测试没发键 —— `addr key` 证明键送达；
* 不是内核没路由 —— `[EV64] attach pid=26 focus=26` 正常，`[EV64] poll FAILED`/`drops` 两份日志都是 0；
* 也不是滚动修复没生效 —— people 同一版代码 `page scroll key … handled=1`。

**修法（下一批）**：`vimtu_tab_new(url)` 里按"谁开的"分流 —— JS/target=_blank 打开的新 Tab
（url != NULL）激活后焦点交给页面；用户按"+"（url == NULL）才是地址栏。
本批**不修**：改它要重建，而 30 站扫描正独占 QEMU（构建/QEMU 必须串行）。

### 5.3 13 个 read=FAIL 的分类（按串口事实，不按"站难"）

* **HTTP 层就断了**：sina_news(302)、zhihu(302)、csdn(521)、zju(403 子资源)。
  302 跟随本轮按单不修。
* **600 s 内没排出来**（9 站，thepaper/csdn/moe/tsinghua/pku/zju/jd/dangdang/163/qq/ifeng 里除上面几站）：
  日志里 HTML 已收（fin_max 104 KB–1.31 MB）、`[HTML] mut evt` 上千条（DOM 在动）、
  但 `[BROWSER] render boxes=` 一次都没出现，且耗时正好卡在 600 s 上限（734-741 s/站 = 等待+开销）。
  ⇒ 这台的读盘 ≈160 KB/s（PIO 等 DRQ，DMA 未实现）+ 无并发，门户页在本机就是"跑不动"。
  **这是能力/性能门槛，不是判据放宽**：判据一条没改，等待上限从 240 s 提到 600 s 也仍然不够。

### 5.4 已交付

* `docs/handover/M3_SITES_v0142.csv`：30 行；已扫行带读数 + 分类注记（含 xinhua 定因原文），
  未扫行仍是"判据 v2 未测"占位（旧读数已作废，不会混回来）。
* `docs/handover/M3_EVIDENCE_v0142.md`：逐站证据表（boxes / [PLOT] / 页墨 / fin_max /
  DOM 突变 / JS err / HTTP / 三张截图是否存在）+ 口径说明。
* 原始串口日志与 base/page/scroll 三张截图在会话 scratch（`m3_<site>*`），未进仓库。

### 5.5 下一批第一件事

1. 等剩余 9 站（baidu/so/chinanews/cnbeta/solidot/sspai/ithome/hupu/douban）跑完，重跑对账脚本到 0 不一致。
2. 修 `vimtu_tab_new` 的焦点分流（xinhua 类"新 Tab 抢焦点"），然后用 `--only xinhua,v2ex` 复验 inter。
3. 再评估"≥18 站可读可动"：以现在的能力，**只有小页能过**（8 站可读、2 站可动），
   要达标必须先解决"大页在本机排不完"（本质是读盘/CPU，回到 DMA 那条线）。

---

## 6. 收尾交接（四块齐全，压缩后只读这一节就能开工）

> 口径声明：本节数字都是**跑完之后**读出来的。任务书里写的"22/30、后台仍在补跑、预计 1–1.5 h"
> 是写任务书那一刻的快照；收尾时 30 站**已全部跑完**（`M3 本轮：可读 13/30，可动 4/30`，qemu=0）。

### 6.1 当前状态

| 项 | 值 |
|---|---|
| HEAD | **`f539fa21`**（本地 `main`）；★ `origin/main` 仍停在 **`cc518093`**，即本地领先 3 个提交、**未 push** |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | **未打、未发**；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（30 站扫描已结束，无残留） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交）；CSV/证据表已落库 |
| M2 | **已收口 17/17**（`js_m2_test --glue console,xhr,fetch,storage,raf,io,history`） |
| M3 | **30/30 跑完**：read PASS **13** / FAIL **17**；inter PASS **4** ⇒ **≥18 站"可读可动"未达标** |
| 落库文件 | `docs/handover/M3_SITES_v0142.csv`（30 行）、`docs/handover/M3_EVIDENCE_v0142.md`（逐站证据表 + 口径说明） |
| 对账 | 日志 vs CSV：**log_sites=30、不一致 0、旧"作废"行 0**（`scratch/m3_reconcile.py`） |

**逐站终值**（read / inter）：
* read PASS 13：people、xinhua、cnblogs、oschina、ruanyf、gov、v2ex、36kr、chinanews、cnbeta、solidot、sspai、hupu
* read FAIL 17：sina_news、thepaper、csdn、moe、tsinghua、pku、zju、zhihu、jd、dangdang、163、qq、ifeng、baidu、so、ithome、douban
* inter PASS 4：people、v2ex、cnbeta、solidot｜inter UNVERIFIED 6（无可滚区间）：cnblogs、oschina、ruanyf、gov、36kr、hupu
* inter FAIL：其余（含 xinhua/chinanews/sspai 属"有焦点但键没进页面"，见 §6.2）

**证据存放**：逐站串口与三张截图在会话 scratch —— `m3_<site>.log`、`m3_<site>_base.ppm` / `_page.ppm` / `_scroll.ppm`；
扫描总日志 `m3_all_v2.log`（★ 是 PowerShell `*>` 写的 **UTF-16LE**，按 utf-8 读会得到 0 行）。

### 6.2 被推翻的旧结论（逐条留痕，防重走弯路）

1. **试点「可读 5/6」是判据假绿**：6 站串口里 `[BROWSER] paint … ink=0.0%`、`[PLOT]` **0 条**，
   一帧内容都没画。"差异"只是"浏览器白底 vs 桌面壁纸"。真因是没等转换完成（example.com 1963 B 也要 26 s）。
2. **「点击后 ink=0.0% 是重绘把内容清空」不成立**：`ink=0.0%` 从第 1 帧就是 0；
   点击那条只是第 10 帧恰好被抽样。`paint ink=` 只在前 10 帧与每 30 帧打印，**不能参与判定**。
3. **xinhua「键没送到浏览器 / 内核路由丢了」不成立**：点击后该站自己**新开 Tab**
   （`tab switch from=0 to=1 n=2` → `focus addr reason=switch`），新 Tab 焦点在地址栏，
   PageDown 被地址栏吃掉（`addr key code=0xF7 len=49 …`），`page_key()` 一次没调。
   内核侧 `[EV64] attach pid=26 focus=26` 正常、无 `poll FAILED`/`drops`。
4. **定时器 `(cb,p)` 嫌疑排除**：真阻断是 libcss 不许同一份 DOM 二次选样式（`assert(old_node_data == NULL)`），
   解法 = 第二趟 `dom_to_box()` 前 `nscss_clear_libcss_node_data()`（`?clear=0` 是反向对照）。
5. **`code=139` 是内核 `sigdemo` 自检**（坏指针验 SIGSEGV），不是浏览器崩。
6. **D2 填充色 R/B 互换已修**在 `user/browser/vimtu_plot.c` 的 `ns_col()`（`?rgbsw=0` 反向）；
   **D1 classList 缓存已修**（`tools/libdom_patch_classes.py`，幂等 + `--revert`）；
   **M1-4 querySelector(All) 胶水已验通**（不动 .bnd/nsgenbind）；**判据③ `/m1late` 重建→重排→重绘已像素绿**。
7. **M2 三个真 bug 已修**：XHR 相对 URL 改用 `nsurl_join`、状态码改读 `fetch_http_code`、
   内核 `rename` 覆盖已存在目标（`vpm64_test` **141/141** 回归过，`via=rename` ×6 / `via=copy` 0）；
   **10 s 超时已收**（js64 J4d：`[JS] timeout ms=10000`）。
8. **读盘「本质就是 160 KB/s」目前是归因、不是对照实验**（PIO `drq_cyc` 占 93.7%），
   **不许写成已证定论**；批大小与 READ MULTIPLE 已证伪；**DMA 未实现**。
9. **"vpm 全绿就说明 rename 替换没问题"不成立**：`vp_db.c` 有 copy 兜底，必须看 `via=rename` 且
   `via=copy`/`downgrade` 计数为 0。
10. **`document.title` 不是"只差一行打点"**：`content__set_title()` 不发通知 +
    `dom_event.c:724-731` 要求 `htmlc->title == node`，而 `document.title=` 换的是文本子节点 ⇒ 永不匹配。

### 6.3 唯一待执行入口（照这个顺序做，别自己加塞）

① **M3 登记为"未达标"并交最终数**：30 站表已在库（CSV + 证据表），终值
   **read 13 / FAIL 17 / inter 4**，三证判据一条没改（`render boxes>0` + `[PLOT]≥1` + 屏幕新暗像素≥300；
   可动另加"滚动键 handled=1 且 scrolly 变化 + 两帧差异 ≥1% + 第二帧仍是页面"）。
   没有 ≥18 就是没有，**不降门限、不挑站、不拿旧数凑**。
② **补一条最小对照再定论**：12 个"600 s 没出 render boxes"的站，究竟卡在读盘还是布局 ——
   在"同页本地夹具 / 同样内容的小页 / DMA 探针 `copy_ms`"三选一里挑**一条**做完，
   做完才能把"读盘慢是主因"从归因升级成结论。
③ **FAIL 分类留痕（按串口事实）**：
   · HTTP 层断 5 站：sina_news(302)、zhihu(302)、csdn(521)、zju(403 子资源)、douban(404)；
   · 600 s 内未出 `render boxes=` 12 站：thepaper、moe、tsinghua、pku、jd、dangdang、163、qq、ifeng、baidu、so、ithome
     —— HTML 已收 `fin_max` 104 KB–1.31 MB、`[HTML] mut evt` 上千条，耗时卡在 734-758 s/站。
④ **以下留下一批，本轮不碰**：
   · `vimtu_tab_new` 焦点分流（JS/target=_blank 开的新 Tab 应把焦点交给页面；修时带 people/v2ex/cnbeta/solidot 不退化）；
   · `document.title`（要给 `tools/netsurf_patch_html.py` 加 hunk：父节点是 `htmlc->title` 时也 `html_process_title()`）；
   · 10 Tab × 1 MiB（前端无"开第 N 个 Tab"入口，`browsertab64_test` 只到 2 个）；
   · sina 302 / TLS 跟随。
⑤ **顺序待用户定，别自己排**：「M3 登记未达标 → 再开 DMA」还是「先 DMA 再回扫 M3」
   （DMA 可能正是 M3 达标的前置）。

### 6.4 硬纪律

* QEMU **独占串行**；每项各自整构建；失败保持当前可用镜像（`build64/sysdisk.img` + `vimtu64-64.iso`）。
* 每步只回一行现象；覆盖旧版四方对账 / 三档自评契约。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库
  （https://github.com/Fanqi89/VimtuOS-Software）。
* **禁止编造串口/像素/PASS 数**；未知写 UNVERIFIED；**禁止改期望值凑绿**（只许修"测错了什么"）。
* 判据必须能被反向对照证明会红：M3 的 `--build-only` 已有 B3（两张纯白图 → 新暗像素 0）与
  B4（合成 60 行黑条 → 73980 ≥ 300）。
* 后台任务日志是 PowerShell `*>` 写的 **UTF-16LE**；用 Python 读要按字节判编码（`m3_reconcile.py` 已固化）。
* `Edit` 的 `PUT` 行号会漂（本批又踩 3 次）；每次 PUT 前先 Read 目标区，改完 `py -m py_compile` + 通读。
* commit message 用 Write 生成并核前三字节不是 `EF BB BF`；`git push` 断 `github.com:443` 时走
  Git Data API（技能 `github-api-push-fallback-when-git-blocked`）。
* 附的 GitHub 首页（停在 `eee9a36`）/ 旧 Release 页 / 软件库 README / bing 页脚都是过期快照，
  **只作背景、不作现状**。

### 6.5 恢复后第一件事

不要重跑、不要重开构建抢 QEMU（扫描已结束、`qemu=0`）。先读
`docs/handover/M3_EVIDENCE_v0142.md` 的合计行与 §6.3，再按用户对 ⑤ 的选择开工。
