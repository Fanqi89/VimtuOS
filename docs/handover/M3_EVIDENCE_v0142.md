# M3 真实中文站证据表（v0.14.2，判据 v2）

> 判据三证：`render boxes>0` + `[PLOT] >= 1` + 截图"相对桌面新出现的暗像素 >= 300"；
> 可动=滚动键 `handled=1` 且 scrolly 变化 + 两帧差异 >= 1% + 第二帧仍是页面。
> 原始证据（不进展库，体积大）在会话 scratch：`m3_<site>.log`、
> `m3_<site>_base.ppm` / `_page.ppm` / `_scroll.ppm`，都由 `tests/js_m3_test.py` 产生。

| # | 站 | read | inter | boxes | [PLOT] | 页墨(新暗像素) | fin_max | DOM 突变 | JS err | HTTP | 截图 |
|---|---|---|---|---|---|---|---|---|---|---|---|
|  | people | **PASS** | PASS | 3414 | 19 | 14526 | 776672 | 7910 | 130 | 200,403 | bps |
|  | xinhua | **PASS** | FAIL | 3300 | 24 | 36373 | 808100 | 8406 | 5 | 200 | bps |
|  | sina_news | **FAIL** | FAIL | - | 0 | 21 | 399752 | 15875 | 12 | 200,302 | bps |
|  | thepaper | **FAIL** | FAIL | - | 0 | 20 | 919611 | 1761 | 6 | 200 | bps |
|  | cnblogs | **PASS** | UNVERIFIED | 16 | 11 | 1845 | 86927 | 5053 | 1 | 200 | bps |
|  | csdn | **FAIL** | FAIL | - | 0 | 24 | 848029 | 9887 | 3 | 200,521 | bps |
|  | oschina | **PASS** | UNVERIFIED | 3 | 1 | 842 | 749894 | 155 | 4 | 200 | bps |
|  | ruanyf | **PASS** | UNVERIFIED | 16 | 11 | 1893 | 0 | 67 | 0 | - | bps |
|  | gov | **PASS** | UNVERIFIED | 11 | 5 | 1142 | 382817 | 3603 | 8 | 200,301 | bps |
|  | moe | **FAIL** | FAIL | - | 0 | 617 | 104721 | 4838 | 1 | 200 | bps |
|  | tsinghua | **FAIL** | FAIL | - | 0 | 16 | 270478 | 5739 | 19 | 200 | bps |
|  | pku | **FAIL** | FAIL | - | 0 | 33 | 151752 | 7576 | 0 | 200 | bps |
|  | zju | **FAIL** | FAIL | - | 0 | 19 | 1307856 | 1776 | 5 | 200,403 | bps |
|  | zhihu | **FAIL** | FAIL | - | 0 | 37 | 226554 | 884 | 7 | 200,302 | bps |
|  | v2ex | **PASS** | PASS | 29 | 9 | 4153 | 0 | 26 | 0 | - | bps |
|  | 36kr | **PASS** | UNVERIFIED | 26 | 7 | 1638 | 25361 | 123 | 1 | 200 | bps |
|  | jd | **FAIL** | FAIL | - | 0 | 18 | 475551 | 4363 | 10 | 200 | bps |
|  | dangdang | **FAIL** | FAIL | - | 0 | 6 | 218734 | 70 | 0 | 200 | bps |
|  | 163 | **FAIL** | FAIL | - | 0 | 11 | 964301 | 11650 | 6 | 200 | bps |
|  | qq | **FAIL** | FAIL | - | 0 | 26 | 249211 | 121 | 0 | 200 | bps |
|  | ifeng | **FAIL** | FAIL | - | 0 | 27 | 566700 | 7074 | 2 | 200 | bps |
|  | baidu | **FAIL** | FAIL | - | 0 | 18 | 26009 | 140 | 0 | 200 | bps |
|  | so | **FAIL** | FAIL | - | 0 | 12 | 267871 | 986 | 1 | 200 | bps |
|  | chinanews | **PASS** | FAIL | 3480 | 21 | 12045 | 489451 | 10507 | 288 | 200,301 | bps |
|  | cnbeta | **PASS** | PASS | 29 | 9 | 4154 | 0 | 26 | 0 | - | bps |
|  | solidot | **PASS** | PASS | 2231 | 13 | 812 | 136925 | 5873 | 2 | 200,301,403 | bps |
|  | sspai | **PASS** | FAIL | 1322 | 16 | 1436 | 116213 | 7392 | 5 | 200,403 | bps |
|  | ithome | **FAIL** | FAIL | - | 0 | 10 | 143837 | 9761 | 3 | 200 | bps |
|  | hupu | **PASS** | UNVERIFIED | 16 | 11 | 1836 | 0 | 10176 | 0 | 200 | bps |
|  | douban | **FAIL** | FAIL | - | 0 | 17 | 173875 | 224 | 2 | 200,404 | bps |

**合计（30 站表）**：read PASS **13** / FAIL **17** / UNVERIFIED **0**；inter PASS **4**。

分类（按串口事实，不是按站"难易"）：
- **可读且可动（inter=PASS 4 站）**：people、v2ex、cnbeta、solidot。
- **可读但内容不足一屏**（无可滚区间 → inter 记 UNVERIFIED，不冒充可动）：cnblogs、oschina、ruanyf、gov、36kr、hupu。
- **可读但 inter=FAIL**：xinhua（新 Tab 抢焦点，`addr key` 吃掉 PageDown）、chinanews、sspai（需逐站再定因）。
- **read=FAIL 17 站**（★ 2026-12-10 更正：见下方"分类更正"，读完 30 份原始日志后发现真因是浏览器崩溃）：
  · ~~HTTP 层断 5 站~~：sina_news(302)、zhihu(302)、csdn(521)、zju(403 子资源)、douban(404)
    —— 状态码是事实，但这 5 站**同时也崩了**，不是失败的唯一解释；
  · ~~600 s 内没出 `render boxes>` 12 站 ⇒ 读盘慢 / 能力门槛~~：thepaper、moe、tsinghua、pku、jd、
    dangdang、163、qq、ifeng、baidu、so、ithome —— HTML 已收（fin_max 104 KB–1.31 MB）、
    `[HTML] mut evt` 上千条，耗时卡在 600 s 上限（734-758 s/站）。
- **分类更正（2026-12-10，证据见 [M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md)）**：
  17 个 `read=FAIL` 站**全部**有 `[SIG64] fault pid=26`（pid 26 = `/bin/browser`）+ `[PROC64] exit …
  code=139 sig=11`；13 个 PASS 站**一个都没有**（脚本核对：`crash-only=[]`、`fail-not-crash=[]`）。
  ⇒ 失败原因不是"排不完 / 读盘慢"，是**浏览器进程崩溃**；M3 那 600 s 是在等一个已经死掉的进程。
  同一页面（moe，宿主抓取副本 104,868 B）走本地卷 `file://` 只 **22.1 s** 就 `render boxes=18`；
  真站走网络那 611 s 里，t=30 s 之后**读盘恒为 0**（96 次采样）。
  逐站崩溃签名（err / cr2 / rip）见上表 CSV 的 `crash` / `crash_sig` 两列。

## 口径说明（别把这几项读成产品结论）

1. `paint … ink=` **不参与判定**：它只在前 10 帧与每 30 帧才打印（vimtu_table.c:1280），
   转换完成后的帧常常抽不到 —— people 就出现过 `boxes=3414 / [PLOT]=19 / 页墨 14526` 但 ink 采样 0.0%。
   表里保留它只为交叉参考。
2. `fin_max` / `HTTP` 来自自建 fetcher 的 `[VIMTU] fin body=` / `[VIMTU] http code=` 打点。
   **v2ex 与 ruanyf 两站这两项是空的**（`http=-`、`fin_max=0`），但三证（boxes/PLOT/页墨）齐、判定 PASS。
   这条路本轮**没有查清**（可能走了内容缓存或另一条 fetch 路径），如实留作下一批的独立问题。
3. 表里 `boxes=-` 表示 600 s 内一次都没出现 `[BROWSER] render boxes=`，**不是"盒子数为 0"**。
4. 原始串口日志与三张截图（base/page/scroll）在会话 scratch 的 `m3_<site>*`，未进仓库（体积大）。
