# HANDOVER v0.14.2 —— 第十五批：「读盘慢」归因被推翻，真因是浏览器崩溃

> 版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件与软件库仓库未动
> （https://github.com/Fanqi89/VimtuOS-Software）。
> 前序：[HANDOVER_v0142_m3a_rename_m0.md](HANDOVER_v0142_m3a_rename_m0.md)（§6 四块 = 本批起点）。
> 本批证据表：[M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md)（两条件对照 + 30 站崩溃表）。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | 本批收尾提交（本地 `main`）；上一批 `3d09faaa` 已 **push**（`origin/main` = `3d09faaa`） |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | **未打、未发**；已发布附件与软件库仓库未动 |
| `qemu-system-x86_64` | **0**（本批两次开机跑完都核过） |
| 镜像 | **本批零构建、零内核改动**：`build64/sysdisk.img` 与 `vimtu64-64.iso` 一字未动 |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |

### 本批做完的三件事

1. **推送**：`3d09faaa` 推到 `origin/main`（`cc518093..3d09faaa`，已核 `git rev-parse origin/main` 相等）。
2. **最小对照（零构建）**：同一页面两条件，见 §2 与 [M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md)。
   * 条件 B（同字节从系统卷 `file://` 读）：`render boxes=18`、`[PLOT]=12`、**22.1 s**；
     读盘 3.47 MiB 全在 t≈18 s 内结束，之后 0。
   * 条件 A（真站走网络，611 s 窗口）：`boxes` 一次都没有；读盘 3.34 MiB 全在 t≈24 s 内结束，
     **t=30.06 s→611.52 s 共 96 次采样累计值完全不变（0 读盘，581 s）**。
3. **30 站交叉核对（机读原始日志）**：`[SIG64] fault pid=26`（26 = `/bin/browser`）
   **17/17 个 `read=FAIL` 站全有，13/13 个 `PASS` 站一个都没有**；
   脚本输出 `crash-only=[]`、`fail-not-crash=[]` ⇒ 两个集合**完全相等**。
   崩溃签名写进 `M3_SITES_v0142.csv` 的 `crash` / `crash_sig` 两列。

**因此本批不开 DMA**（按用户裁决：证伪即登记"归因推翻"，不实施 DMA）。

---

## 2. 被推翻的旧结论（逐条留痕，防重走弯路）

1. **「12 站 600 s 没出 `render boxes` ⇒ 本机读盘 ≈160 KB/s + 无并发，门户页跑不动」**
   —— **推翻**。真站窗口里 581 s 零读盘；同页字节从本地卷读 22.1 s 就出盒。
   （上一批 `HANDOVER_v0142_m3a_rename_m0.md` §5.3、§6.1、`M3_EVIDENCE_v0142.md` 分类段都写错了，
   已在 `M3_EVIDENCE_v0142.md` 就地标 `~~删线~~` + 「分类更正」并链到新证据表。）
2. **「读盘慢是主因，得先开 DMA 才能让 M3 达标」** —— **推翻**。DMA 优化的是 ELF 装载（`copy_ms≈16 s`）
   与图标读盘那条线；与这 17 站的失败无关。**本批不开 DMA。**
3. **「12 站是能力/性能门槛，不是判据放宽」** —— 不是门槛，是**崩溃**。
   M3 在 `[PROC64] exit pid=26 code=139 sig=11` 之后还继续等满 600 s，等的是一个**已死的进程**。
4. **「`code=139` 是内核 `sigdemo` 自检」** —— 对 `pid=21` 那条（`err=0x6 cr2=0x100800000
   rip=0x100001981`，30 站全有、且在浏览器启动之前）成立；**不能套用到 `pid=26`**。上一批把它套用成
   "浏览器没崩"，是本批被推翻的关键误判。
5. **「HTTP 层断 5 站（sina 302 / zhihu 302 / csdn 521 / zju 403 / douban 404）所以没内容」**
   —— 不完整：这 5 站**同时也崩了**。HTTP 状态码是崩溃前的事实，不是失败的唯一解释。
6. **（本批新立）崩溃不是 17 个独立 bug**：`rip=0x3030303030303030`（ASCII "00000000"，jd）、
   `rip=cr2=0x94/0x1C/0x0`（thepaper/so/zju/douban）、`cr2=0x10000FFF8/FFE8/FF98`
   （csdn/qq/ifeng，写指针只差 8/24/104 B 就越过 `0x100010000`）、`err=0x15` 取指保护违例
   （moe/pku/zju/so/douban）—— 地址随页面内容飘、错误类型五花八门 ⇒ **同一类上游越界/坏指针**，
   被不同页面内容打到不同受害人地址。**具体行号本轮未定位，不许猜。**

---

## 3. ★ 唯一待执行入口（照顺序做，别自己加塞）

① **先修"量错了什么"（夹具侧，不降门限）**：`tests/js_m3_test.py` 的 `run_site()` 在等待
   `render boxes` 的循环里同时匹配 `\[SIG64\] fault pid=<browser_pid>`（pid 从
   `[APPREG64] appload exec=/bin/browser pid=(\d+)` 取）；命中即**立即结束等待**、判 `read=FAIL`、
   把 `crash_sig`（`#向量 err= cr2= rip=`）写进 CSV。**门限不动**（没出 boxes 仍是 FAIL），
   只是不再等死人。自证两站：`--only moe,people`（一个崩、一个好），并保留 `--build-only` 的 B3/B4。

② **再找溢出点**：从那 17 站的共性路径入手，优先 `cr2=0x10000FFF8`（csdn / zhihu / qq / ifeng
   四站同一形态，写指针差 8 B 越过 `0x100010000`）。手段：在 `[HTML]` 转换 / `box_construct` /
   `dom_event` / 绘制入口加有界打点，或用调试器抓 `cr2` 附近的写者。**定位到行之前不许改代码。**

③ **本批不碰、留下一批**（用户点名）：
   * `vimtu_tab_new` 焦点分流（JS/`target=_blank` 新 Tab 应把焦点交给页面；修时带
     people/v2ex/cnbeta/solidot 不退化）；
   * `document.title`（`tools/netsurf_patch_html.py` 加 hunk：父节点是 `htmlc->title` 时也
     `html_process_title()`）；
   * 10 Tab × 1 MiB（`/etc/browser.home` 多行 = 多 Tab，前端无"开第 N 个 Tab"入口）；
   * sina 302 / TLS 跟随。
   * **DMA**：四块（AHCI 零改动对照、机制打点基线、`copy_ms` ±25% 多次同条件、PRD/BM/完成等待/
     失败回退）一块没做，本批也不做。批大小与 READ MULTIPLE 已证伪，**别重试刷数据**。

④ **暂不回扫 30 站**（用户明确）：`M3_SITES_v0142.csv` 与 `M3_EVIDENCE_v0142.md` 已按最终 30 站
   实数写实（read 13 / FAIL 17 / inter 4），FAIL 分类已改成"浏览器崩溃 + 签名"，旧"作废"行不回判定列。

---

## 4. 硬纪律

* QEMU **独占串行**；本批两条件各一次开机，第二次因宿主繁忙 boot 变慢（同一镜像 `[EV64] poll pid=24`
  240 s 只走了 13 次，快的跑 49 次）—— **夹具给足 `--login` 上限，别把宿主慢当成产品行为**。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库。
* **禁止编造串口/像素/PASS 数**；未知写 `UNVERIFIED`；**禁止改期望值凑绿**（只许修"测错了什么"）。
  本批"读盘归因"的推翻靠的是**量出来的数**，不是推理。
* **`code=139` 必须先分清 pid**：`pid=21` 是内核 `sigdemo`；浏览器 pid 从
  `[APPREG64] appload exec=/bin/browser pid=` 取，别想当然。
* QMP 的 `rd_total_time_ns` 是**后端服务时间**，不是访客可见 PIO 代价（真机 93.7% 在访客侧空转 DRQ）
  —— 判读用 `rd_bytes` / `rd_operations`。
* `Edit` 的 `PUT` 行号会漂（本批又踩 3 次：`Qmp.cmd/blockstats` 被覆盖、`res = run(...)` 重复、CSV 读编码改错行）。
  **每次 PUT 前先 Read 目标区并核行号，改完 `py -m py_compile` + 通读改动区。**
* commit message 用 `Write` 生成并核前三字节不是 `EF BB BF`；`git push` 断 `github.com:443` 时走
  Git Data API（技能 `github-api-push-fallback-when-git-blocked`）。

---

## 5. 恢复后第一件事

先读本节 + [M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md) §0/§3，再按 §3① 改夹具
（崩溃即停），**不要重跑 30 站、不要先开 DMA**。`build64/sysdisk.img` 与 `vimtu64-64.iso` 仍是可用镜像。
