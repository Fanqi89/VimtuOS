# M3 真实中文站证据表（v0.14.2，判据 v2）

> 判据三证：`render boxes>0` + `[PLOT] >= 1` + 截图"相对桌面新出现的暗像素 >= 300"；
> 可动=滚动键 `handled=1` 且 scrolly 变化 + 两帧差异 >= 1% + 第二帧仍是页面。
> 原始证据（不进展库，体积大）在会话 scratch：`m3_<site>.log`、
> `m3_<site>_base.ppm` / `_page.ppm` / `_scroll.ppm`，都由 `tests/js_m3_test.py` 产生。

| # | 站 | read | inter | boxes | [PLOT] | 页墨(新暗像素) | fin_max | DOM 突变 | JS err | HTTP | 截图 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | people | **PASS** | PASS | 3414 | 19 | 14526 | 776672 | 7910 | 130 | 200,403 | bps |
| 2 | xinhua | **PASS** | FAIL | 3300 | 24 | 36373 | 808100 | 8406 | 5 | 200 | bps |
| 3 | sina_news | **FAIL** | FAIL | - | 0 | 21 | 399752 | 15875 | 12 | 200,302 | bps |
| 4 | thepaper | **FAIL** | FAIL | - | 0 | 20 | 919611 | 1761 | 6 | 200 | bps |
| 5 | cnblogs | **PASS** | UNVERIFIED | 16 | 11 | 1845 | 86927 | 5053 | 1 | 200 | bps |
| 6 | csdn | **FAIL** | FAIL | - | 0 | 24 | 848029 | 9887 | 3 | 200,521 | bps |
| 7 | oschina | **PASS** | UNVERIFIED | 3 | 1 | 842 | 749894 | 155 | 4 | 200 | bps |
| 8 | ruanyf | **PASS** | UNVERIFIED | 16 | 11 | 1893 | 0 | 67 | 0 | - | bps |
| 9 | gov | **PASS** | UNVERIFIED | 11 | 5 | 1142 | 382817 | 3603 | 8 | 200,301 | bps |
| 10 | moe | **FAIL** | FAIL | - | 0 | 617 | 104721 | 4838 | 1 | 200 | bps |
| 11 | tsinghua | **FAIL** | FAIL | - | 0 | 16 | 270478 | 5739 | 19 | 200 | bps |
| 12 | pku | **FAIL** | FAIL | - | 0 | 33 | 151752 | 7576 | 0 | 200 | bps |
| 13 | zju | **FAIL** | FAIL | - | 0 | 19 | 1307856 | 1776 | 5 | 200,403 | bps |
| 14 | zhihu | **FAIL** | FAIL | - | 0 | 37 | 226554 | 884 | 7 | 200,302 | bps |
| 15 | v2ex | **PASS** | PASS | 29 | 9 | 4153 | 0 | 26 | 0 | - | bps |
| 16 | 36kr | **PASS** | UNVERIFIED | 26 | 7 | 1638 | 25361 | 123 | 1 | 200 | bps |
| 17 | jd | **FAIL** | FAIL | - | 0 | 18 | 475551 | 4363 | 10 | 200 | bps |
| 18 | dangdang | **FAIL** | FAIL | - | 0 | 6 | 218734 | 70 | 0 | 200 | bps |
| 19 | 163 | **FAIL** | FAIL | - | 0 | 11 | 964301 | 11650 | 6 | 200 | bps |
| 20 | qq | **FAIL** | FAIL | - | 0 | 26 | 249211 | 121 | 0 | 200 | bps |
| 21 | ifeng | **FAIL** | FAIL | - | 0 | 27 | 566700 | 7074 | 2 | 200 | bps |
| 22 | baidu | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 23 | so | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 24 | chinanews | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 25 | cnbeta | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 26 | solidot | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 27 | sspai | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 28 | ithome | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 29 | hupu | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |
| 30 | douban | UNVERIFIED | UNVERIFIED | – | – | – | – | – | – | – | 未扫描 |

**合计（30 站表）**：read PASS **8** / FAIL **13** / UNVERIFIED **9**；inter PASS **2**。

分类（按串口事实，不是按站"难易"）：
- **可读且可动**：people、v2ex。
- **可读但内容不足一屏**（无滚动区间 → inter 记 UNVERIFIED，不冒充可动）：cnblogs、oschina、ruanyf、gov、36kr。
- **600 s 内没排出来**（HTML 已收、DOM 在突变，但 `render boxes>0` 始终没出现；本机读盘 ≈160 KB/s、无 DMA）：thepaper、csdn、moe、tsinghua、pku、zju、jd、dangdang、163、qq、ifeng。
- **HTTP 层就断了**：sina_news（302）、zhihu（302）、csdn（521）、zju（403 子资源）。
- **未扫描**：见上表"未扫描"行。

## 口径说明（别把这几项读成产品结论）

1. `paint … ink=` **不参与判定**：它只在前 10 帧与每 30 帧才打印（vimtu_table.c:1280），
   转换完成后的帧常常抽不到 —— people 就出现过 `boxes=3414 / [PLOT]=19 / 页墨 14526` 但 ink 采样 0.0%。
   表里保留它只为交叉参考。
2. `fin_max` / `HTTP` 来自自建 fetcher 的 `[VIMTU] fin body=` / `[VIMTU] http code=` 打点。
   **v2ex 与 ruanyf 两站这两项是空的**（`http=-`、`fin_max=0`），但三证（boxes/PLOT/页墨）齐、判定 PASS。
   这条路本轮**没有查清**（可能走了内容缓存或另一条 fetch 路径），如实留作下一批的独立问题。
3. 表里 `boxes=-` 表示 600 s 内一次都没出现 `[BROWSER] render boxes=`，**不是"盒子数为 0"**。
4. 原始串口日志与三张截图（base/page/scroll）在会话 scratch 的 `m3_<site>*`，未进仓库（体积大）。
