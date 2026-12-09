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
