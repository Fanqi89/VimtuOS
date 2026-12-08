# HANDOVER v0.14.2 —— M2 收口（全跑 17/17）+ M3 试点定因

> 压缩后读这一份就能开工。版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；
> 已发布附件（v0.13.1 / v0.14.1）与软件库仓库一字未动。
> 前序：[HANDOVER_v0142_m2m3dma_entry.md](HANDOVER_v0142_m2m3dma_entry.md)（四块入口）、
> [HANDOVER_v0142_m14_storemin_dma.md](HANDOVER_v0142_m14_storemin_dma.md)（store_min/DMA 前账）。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | `76f99543`（M2 收口提交）；本地，未 push |
| 版本真源 | `build64.sh:106` = `"0.14.1"`（未 bump） |
| tag / Release | 未打、未发；已发布附件未动 |
| 镜像 | `build64/sysdisk.img` 22:38 构建（EXIT=0）；`vimtu64-64.iso` 同步重出 |
| `qemu-system-x86_64` | **0**（每次跑完都核过） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |

### M2 —— 已收口（实跑数）

* `js_m2_test.py --glue console,xhr,fetch,storage,raf,io,history` → **17/17 PASS**
  M2-1 s1=703 / M2-2 s2=703（`[VIMTU] post method=POST body=7`）/ M2-3 s3=722 /
  M2-4 s4a=703 / M2-4b s4b=0 / **M2-5 跨重启 s4b=703** / M2-6 s5=722 /
  M2-8 `gzip on body_raw=539 body_plain=5884` / M2-9 `chunked done chunks=5 bytes=5887` /
  M2-11 XHR 18648 B 不截断 / M2-10b `gzip off reason=none` / M2-CTRL 反向对照全 0
* Glue 二分（console→xhr→storage→raf→io→history 逐段累加，6 次开机）：
  每段 G1–G6 全绿，**无断点**（36/36 检查），`glue ready … installed=` 每次都对得上掩码
* 回归（同一台镜像）：css **8/8** · cssswap **4/4** · late 正向 **2/2** / 反向 **1/1**（前提成立）·
  m1a **5/5** · js64 **11/11** · browsertab **全绿** · version64 **8/8**

### 本批修掉的真 bug（每条都有串口实证）

1. **XHR 相对 URL** → `nsurl_create("/api/get")` 返回 `NSERROR_BAD_URL(25)`；
   `[JS] xhr FAIL nsurl url=/api/get err=25`。修在 `user/browser/vimtu_js_bridge.c`：
   记住文档 URL，相对路径走 `nsurl_join`（RFC 3986）。
2. **XHR 状态码恒 0**：自建 fetcher 用带外 `fetch_set_http_code()` 写状态码，
   `FETCH_HEADER` 只带 `Key: Value`；旧代码却去 buf 里找 `HTTP/1.1 200`。
   实测 `msg=xhr done id=2 status=0`；改读 `fetch_http_code()` 后 `status=200`。
3. **rename 不覆盖已存在目标**（POSIX 必须替换）—— localStorage 跨重启恒红的根因：
   `[JS] localStorage save FAIL rename errno=17`（EEXIST）。
   两处都改：`kernel/syscall64.cpp` 的预检（目标存在就 `-EEXIST`，根本不进 vfs）+
   `kernel/vfs64.cpp` 的 `vfs64_rename64`（新增 `rename_drop_target64()`）。
   **边界如实登记**：释放目标 + 改源 inode 是两步，不是真原子；目标仍是目录时保持拒绝；
   **跨目录覆盖仍拒绝**（本批只做同目录）。

### 判据侧（只修"测错"，没放宽强度）

4. `[JS] xhr done` 正则永远匹配不上（实际行是 `[JS] console lvl=log msg=xhr done …`）→ 改从 `msg=` 起。
5. `/m1late` 反向对照前提可能不成立（定时器 1500 ms vs 首趟转换 300396/312508 ms 抖动）
   → 先验 `late_mut > done_run1`，前提不成立记 **UNVERIFIED**（新增 `unverified()`；
   有 UNVERIFIED 时退出码 1，不报全绿）。

### 新增判据/入口

* M2-11 >4096 B 响应不截断（18648 B；反向自检 B7 证明"截到 4096 时尾标记必丢"）。
* `js_m2_test.py --glue`：main/big/persist 可在胶水开启下跑；persist 按 `--glue` 复用同一块盘。
* `js_m2_test.py --build-only` B6/B7/B8（B8 抓"夹具常量缺失"这一类自伤）。
* `--case one|two`（单个 GET /api/get，同步 vs 延迟 800 ms）——诊断用，不进默认集合。

### M3 —— 夹具已建，试点 6 站（**未完成**）

* 新夹具 `tests/js_m3_test.py`：30 站表 + 每站一次开机；证据 = 串口（`http code` / `fin` /
  `load stage=firstpaint` / `[JS] error` / `pollstall` / 子资源 `start url`）+ 像素
  （登录后未开浏览器时拍**基线**，页面出来后拍一帧，滚动后拍一帧；阈值是**占整屏比例**，
  同轮自校准，不写死像素绝对值）。结果表 `docs/handover/M3_SITES_v0142.csv`。
* 试点 6 站实测（`--max 6`）：

| 站 | http | fin | firstpaint | READ | 备注 |
|---|---|---|---|---|---|
| people | 200 | 6225~133798 | 1 | **PASS** | 多次跑正文长度会变（首页轮播/推荐位） |
| xinhua | 200 | 20960 | 1 | **PASS** | |
| sina_news | **302** | 6505 | 1 | FAIL | 302 不自动跟随（M2 边界）→ 拿不到首页正文 |
| thepaper | 200 | 60989 | 1 | **PASS** | |
| cnblogs | 200 | 86927 | 1 | **PASS** | `[JS] error` 1 条 |
| csdn | 200 | 80794 | 1 | **PASS** | `[JS] error` 2 条 |

* **可交互 = 0/6，已定因（不是"判据不灵"，是两处真缺陷）**：点击页面后焦点确实进页面
  （`[BROWSER] kbd focus request reason=click` → `focus page reason=click-page`），随后
  ① `[BROWSER] page key code=0xF7 handled=0` —— **PageDown 没接**；
  ② `[BROWSER] paint frame=10 ink=0.0%` —— **点击后重绘把内容清空**（第二帧其实是空白页）。
  CSV 里 `inter` 已如实写 UNVERIFIED 并附这条原因（此前一版"scroll_diff 与 read_diff 同量级"
  是假绿：点击把页面刷白，第二帧与桌面几乎相同；判据已加"第二帧仍须是页面"的反向控制）。

### DMA —— **未开工**

本批全部时间用在 M2 收口 + M3 夹具/试点。DMA 的四块（PRD / BM 命令 / 完成等待 / 失败回退）
与 `copy_ms` 同条件多次测量**一条都没做**；`ata64_bmdma_probe64()` 的可行性实测仍是上一批结论。

### 仍带条件（不冒充绿）

* 事件回调（on*/addEventListener/js_fire_event）内抛异常仍只有 NSLOG，不出 `[JS] error`。
* 胶水默认仍"URL 不给 `?glue=` 就一段不装"：**产品默认路径没有 XHR/fetch/localStorage**。
  要不要默认开、开哪几段是**产品决策**，本批不动。
* M2-7 IntersectionObserver 无判据；10s 超时（hang 页 J4）本批未跑 → UNVERIFIED。
* M3 只跑了 6 站（试点），**M3 未完成**；剩余 24 站的逐站数据在下一轮补。
* `browsernet64_test` / `fileops64_test` / store 系套件本批**未重跑**（rename 语义变了，
  理论上兼容：目标为目录时仍拒绝，`fileops64_test:822` 那条"重名被拒 rc=1"不受影响）——
  下一轮回归必须补跑并如实登记。

---

## 2. 被推翻的旧结论（防重走弯路）

* **"M2 XHR 是产品缺陷"** → 先是两个真 bug（相对 URL、状态码读错通道），修完还剩 M2-1 红，
  但那是**我自己的夹具 bug**：编辑时误删 `API_GET` 常量 → host 端 `NameError` → 无响应直接关连接
  → 被测侧只看到 `[VIMTU] hdr eof url=… hdr_len=0 req=278/278`（请求发完、一个字节没回）。
  为此加了 `--build-only` B8；诊断打点 `[VIMTU] hdr eof …` 留在 fetcher 里（只在失败路径打）。
* **"rename 只要改 vfs64 就够"** → 不够：syscall 层预检根本没进 vfs。
* **"M3 滚动判据 scroll_diff 大就是能滚"** → 假绿：点击后页面被刷白，第二帧≈桌面。
  已加"第二帧与基线的差异仍须 ≥ READ 阈值"的反向控制。
* **"焦点不在页面就该滚动无效"** → 焦点是能给的（点一下即可，`focus page reason=click-page`），
  真正挡住的是 PageDown 未接 + 点击后 ink=0.0%。
* **`late` 反向对照可以无条件判"必须还是灰"** → 前提会被机器速度破坏，改成先验时序。

---

## 3. ★ 唯一待执行任务（下一轮从这里开工）

M3 收尾 → DMA，严格串行；M2 已收口，不要重开。

· M3-a 先修两处交互缺陷（都有串口证据）：
  1) `[BROWSER] page key code=0xF7 handled=0`：页面里的翻页/方向键要进滚动路径（滚动条/滚轮/
     键盘三条至少通一条），判据 = 按键后 `[WL64] commit surf=… damage=…` 的 damage 变化 +
     两张截图差异（且第二帧仍须是页面）；
  2) `[BROWSER] paint frame=10 ink=0.0%`：点击导致焦点切换后重绘清空内容 —— 先定因
     （是重排输入为空还是 plot 路径丢），判据 = 点击后 ink 与点击前同量级。
  两项各自整构建 + 独占 QEMU，交改前/改后同站对比。
· M3-b 跑完剩余 24 站（`py -3 tests/js_m3_test.py`），逐站交像素+串口；
  不挑简单站、不降门限（READ_DIFF_RATIO 0.05 / SCROLL_DIFF_RATIO 0.01 + "第二帧仍是页面"），
  达不到如实写哪类站挡住（302 不跟随、TLS、字体、JS 报错各归各的账）；
  目标 ≥18 站"可读且可动"，没有就写实际数。
· M3-c 顺手收 M0 三条 UNVERIFIED（document.title 文字 / 10 Tab×1 MiB / 10s 超时真触发，
  后者跑 js64 的 J4 hang 页即可拿到 `[JS] timeout ms=`）。
· DMA（M3 之后再开）：先跑「系统卷挂 AHCI」零内核改动对照，补机制性打点基线
  （`[ATA64] dma stat cmds= sectors= wait_cyc=`），`copy_ms` 抖动 ±25% 要多次同条件测量；
  PRD/BM 命令/完成等待/失败回退四块写齐后二选一——可行就实现并交改前/改后同条件
  `copy_ms` 与 KB/s，不可行就交最小方案 + 登记"未优化、DMA 属下一批"。
  **未实测前不许写任何提速结论。**

---

## 4. 硬纪律

* 每项各自整构建、QEMU **独占串行**；构建期间不许有 QEMU 在跑（本批踩过一次：
  页面测试与构建重叠，只能杀掉重跑）。
* 每步只回一行现象；禁止编造串口/像素/PASS 数；未知写 UNVERIFIED；判据红就是红；
  不许改期望值/门限凑绿（只许修"测错了什么"）。
* 版本仍 0.14.1，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库
  （https://github.com/Fanqi89/VimtuOS-Software）。
* 改了内核 / `user/browser` / core 就整跑 `build64.sh`（543–1010 s 波动大）；
  回归不并行，每套跑完核 `qemu=0`。
* `bash` 必须用 `C:\msys64\usr\bin\bash.exe`（裸 `bash` 落到 WSL 空壳）。
* **PowerShell 脚本一律 ASCII 注释**：UTF-8 中文被 PS 5.1 当 ANSI 读时，尾字节会吃掉引号/续行
  （本批实测：注释里的中文把 `$repo = '…'` 整行吃进注释，变量成了 null）。
* **`Edit` 的 `PUT` 行号会漂**：本批三次指错行（把 `CK_TEXT`、`M2-5` 判据、`save()` 的
  `f.write` 覆盖掉）。改完必须 `py -3 -m py_compile` + 通读改动区；`st.h` 那类宏仍守
  "纯整数字面量"纪律。
* 测试的 `consts()`/`store_geometry()` 靠 `^#define X <int>$` 读常量 → 几何宏不许改成表达式。
* `third_party/` 手改必须固化成 `tools/*_patch*.py`（幂等、`--check`/`--revert`）并接进构建与拉取脚本。
* 判据不许用固定 `sleep`；要轮询打点（首绘在启动后数秒，站点页更慢）。
* 判据正则要容忍多空格对齐（`[WM] resize end   id=`）；不许用 `\S+` 吃含空格字段
  （`file=?inline script?` 就是含空格的）。
* PowerShell 的 `Set-Content/Out-File -Encoding utf8` 会写 BOM；进 commit message 会让 subject 带 `﻿`。
  写 commit message 用 `Write` 工具、提交前核前三字节不是 `EF BB BF`。
* `git push` 可能只断 `github.com:443`（`api.github.com` 仍 200）⇒ 走
  `github-api-push-fallback-when-git-blocked` 技能用 Git Data API 逐位复现同一 sha。
