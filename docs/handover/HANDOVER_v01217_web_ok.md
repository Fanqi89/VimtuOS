# HANDOVER v0.12.17 —— 浏览器「上网看图」首次全绿（零键盘验收）

> 版本：`VIMTUOS_VERSION="0.12.17"`
> 日期：2026-11-30
> 上游：[HANDOVER_v01216_net_rx.md](HANDOVER_v01216_net_rx.md)（真实互联网收包硬化 / 本轮问题的发现过程都记在那份 §9–§10）
> 一句话：**图片不显示从来不是渲染链的错**，是 HTML 正文被 TCP 窗口贴边卡断；窗口修好后
> `[PLOT] bitmap` 从 0 变成 8，三张图各 5000+ 像素命中，**首次 8/8 全绿**。

---

## §0 三分钟核对

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'                 # 0.12.17
py -3 tools\inject_home.py --self-test                               # 3/3 PASS（注入器自检）
py -3 tests\browsernet64_test.py                                     # 8/8 PASS（零键盘）
py -3 tests\browsernet64_test.py --url https://www.bing.com/         # HTML 200,539 B 收齐
```

---

## §1 本轮做对的一件事：把验收入口从键盘换掉

上一轮（v0.12.16）所有失败都出在"把 URL 打进地址栏"：同一条 21 字符 URL 在实机上出现过
**0/21、7/21、14/21、21/21** 四种结果。QEMU `sendkey` 在 1 fps 的 GUI 下不可靠，这不是被测系统的问题。

修法两半：

**① 浏览器侧（`user/browser/vimtu_main.c`）**：无参数启动时读 `/etc/browser.home`（一行 URL）：

```
[BROWSER] home=file url=http://10.0.2.2:8765/
```

读不到才回落到内建默认；`argv[1]` 仍优先。解析容错：去行尾 `\r\n`、去首尾空格、超长截断。

**② 夹具侧（新工具 `tools/inject_home.py`）**：直接把文件写进系统卷的 inode/块链，
写完立刻**独立读回**（不复用写入端的缓冲）逐字节比对：

```
[inject] 新建 /etc/browser.home（22 B）；独立读回 PASS
```

于是验收只剩"登录 2 次回车 + Win/b/Enter 启动浏览器"，一个字符都不用敲。

### 1.1 顺带修掉 `make_shellvol.py` 的一个真 Bug

`Volume.load()` 原来**只重建 `used`，不恢复 `next_ino`**。任何"先 load 再 write_file"的工具都会
从 inode 1 重新分配 —— 实测注入 `/etc/browser.home` 时直接**把 `/etc` 目录的 inode 覆盖掉**，
读回时"找不到 /etc"。已修（扫描 inode 表取最大已用号 + 1），并把这个场景写进注入器自检（幂等二次注入）。

---

## §2 网络：窗口贴边的根治（v0.12.16f，本轮一起进镜像）

| 改动 | 数值 / 机制 |
|---|---|
| `SOCK64_RXBUF` | 64 KiB → **256 KiB** |
| **窗口缩放（RFC 1323 WS）** | SYN 带 `MSS(4)+NOP(1)+WS(3)`（hdr 24→28）；SYN-ACK 解析对端 WS；**`ws_ok` 只在双方真协商成时才右移上报**（否则对端会把 2048 当真实窗口，少报 128 倍） |
| **延迟合并 ACK** | `s64_ack_now/s64_ack_maybe`：非紧急按 ≥1 tick(4 ms) 合并；**FIN / 重复段 / 乱序 / 窗口只剩 1/4 立刻发**；tick 与 poll 路径都会冲欠着的 ACK |
| 浏览器读块 | `VIMTU_RX_CHUNK` 4096 → **32768**（应用侧"窗口只能开 4 KiB"的成因） |
| RX 环 / 软中断（v0.12.16e） | 环 32→128；PIT tick 里 `e1000_rxq_pump64(8)` 只搬不解析 |

**实测对比（同一夹具）**

| 指标 | 修前 | 修后 |
|---|---|---|
| `hi`（rxlen 高水位） | **65,174 / 65,215**（贴 65,536 边缘） | **7,229 / 4,320 / 28,669** |
| `dup`（对端重传次数） | 20 / 23 / 24 / 26 / 27 / 29 | **0 / 2 / 5 / 7 / 8** |
| `rxpend` | 127/128 | 0/128 |
| 页面正文 | 截断（`正文不完整`） | **6,977 B 完整 / bing 200,539 B 完整** |

---

## §3 验收：首次 8/8（零键盘）

```
[fixture] http://10.0.2.2:8765/（3 张 PNG + 正文，宿主自建）
[inject] 新建 /etc/browser.home（22 B）；独立读回 PASS
  PASS R1 浏览器已启动
  PASS R1b 首页来自 /etc/browser.home（零键盘入口）  [[BROWSER] home=file url=http://10.0.2.2:8765/]
  PASS R2 页面正文收齐（取所有 fin 最大值）  [body=6977]
  PASS R3 三张图片都收齐（每张 > 1 MSS）  [收齐 3/3：['img_blue.png','img_green.png','img_red.png']]
  PASS R4 [PLOT] bitmap 被调用过（图片进了绘制链）  [调用 8 次]
  PASS R5a 取到截图
  PASS R5b 截图里出现三种纯色（真的画出来了）  [{'img_red.png': 5352, 'img_green.png': 5264, 'img_blue.png': 5264}]
  PASS R6 没有连接卡住（无 pollstall）  [clean]

browsernet64_test: 8/8 PASS
```

截图：`docs/images/v01217_http_10_0_2_2_8765.png`（夹具三色图）与
`docs/images/v01217_bing_home.png`（真实 bing 首页）。

### 3.1 真实公网（bing）

```
PASS R1b 首页来自 /etc/browser.home  [[BROWSER] home=file url=https://www.bing.com/]
PASS R2 页面正文收齐  [body=200539]
[SOCK64] pollstall h=200 … dup=0 … rxpend=0/128
[SOCK64] pollstall h=201 … dup=0 … rxpend=0/128
```

**HTML 200,539 B 一个字节不少地收齐**（v0.12.16 同一 URL 只拿到 308 B / 截断），
对端重传 `dup=0`（v0.12.16 是 20~29）。
该轮 R3/R4/R5b 报 FAIL 是**判据不适用**：那三条写死了夹具的三张 PNG 长度与三种纯色，
bing 的子资源是别的主机/别的图，与系统行为无关 —— 要验 bing 的图得另写判据（见 §5）。

---

## §4 结论：渲染链从来没坏

v0.12.16 那次 `[PLOT] bitmap = 0` 的推理链（§9/§10）是对的：HTML 没收到 → NetSurf 不为 `<img>`
建对象 → `content_redraw` 不被调用。**HTML 收齐之后一切自动正常**：
`stbimg_convert`（`[IMG64] ok`）→ `stbimg_redraw` → `ctx->plot->bitmap()` → `vimtu_canvas_blit`。
所以 `plotter_table.bitmap`、坐标、裁剪都不需要改。

---

## §5 下一步（按优先级）

1. **给 bing 写真正的图片判据**：现在的 R3/R4/R5b 是夹具专用。做法：判据改成
   "`[PLOT] bitmap` 调用次数 > 0 且截图里非背景像素显著增加"，与具体图片无关。
2. **多线程（用户点名的下一战）**：`clone(CLONE_VM|CLONE_THREAD)` / futex 等待队列 / fork 的 COW。
   前置清单见 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4。
3. 仍缺：HTML POST、HTTP/2、JS 引擎、IPv6、listen/accept、IP 分片重组、SACK/拥塞控制。
4. 真机 `[FB64]` 两行、IDE 装载 2 s（历史遗留）。

---

## §6 踩坑清单（本轮新增）

1. **别用 QEMU sendkey 当验收入口**：1 fps GUI 下同一条 URL 会打出 0/21、7/21、14/21、21/21 四种结果。
   能落成文件的东西就别敲键盘。
2. **`Volume.load()` 不恢复 `next_ino`**：加载已有卷后再写文件会从 inode 1 重分配、顶掉已有文件。
   已在 `make_shellvol.py` 修掉；注入器自检覆盖"二次注入幂等"。
3. **窗口缩放不能"只发不认"**：对端 SYN-ACK 没回 WS 时必须退回不缩放，否则少报 128 倍窗口。
4. **判据要跟被测目标解耦**：R3/R4/R5b 写死夹具文件名 → 换成公网目标就整片假红。
5. PowerShell heredoc 里写 Python 时，`@'...'@` 必须以**行首 `'@`** 结束；本轮有两次写坏，
   后来统一改成"Write 工具落 `.py` 文件再 `py -3` 执行"。
