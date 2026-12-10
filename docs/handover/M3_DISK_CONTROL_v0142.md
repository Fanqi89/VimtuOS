# M3「读盘慢是主因」最小对照（v0.14.2，零构建 / 零内核改动）

> 意图：把 `HANDOVER_v0142_m3a_rename_m0.md` §6.3② 那条**归因**（"12 站 600 s 没出 `render boxes`
> 是因为本机读盘 ≈160 KB/s"）升级成结论，或者推翻它。**结论二选一，不留中间态。**
>
> 本文件所有数字都是跑出来读出来的；机器生成部分由 `scratch/m3_crash.py` 从原始串口日志机读，
> 不经手打。原始产物（会话 scratch，未进仓库）：`file_moe.json` / `net_moe.json` /
> `file_moe.serial.log` / `net_moe.serial.log` / `*_page.ppm`。

---

## 0. 结论（先说结果）

**归因推翻。** 12 个"600 s 没出 `render boxes`"的站，不是读盘慢，是**浏览器进程崩了**（`SIGSEGV`）。

三条互相独立的证据：

1. **量出来的读盘**：真站 `http://www.moe.gov.cn/` 的 611 s 窗口里，读盘在 **t≈24 s 就停了**；
   从 t=30.06 s 到 t=611.52 s 共 **581 s / 96 次采样，累计读盘量一字未变**（10,942,464 B）。
   页面这 10 分钟里连一个盘块都没读。
2. **同一份字节在本地卷上 22 s 就排完**：把同一页面 HTML（宿主抓取副本 104,868 B，与访客实收
   104,797 B 同一页面）写进系统卷、用 `file:///etc/p.html` 打开 → `render boxes=18`、
   `[PLOT]=12`、22.1 s。同字节并非"排不动"。
3. **崩溃是事实**：`[SIG64] fault pid=26 no=14 #PF err=0x15 cr2=0x1004F5100 rip=0x1004F5100 -> sig=11`
   → `[PROC64] exit pid=26 code=139`。pid=26 = `/bin/browser`
   （`[APPREG64] appload exec=/bin/browser pid=26 kind=elf`）。崩溃之后 M3 还在等 600 s —— 等的是一个
   **已经死掉的进程**。

⇒ 按批次纪律：**本轮不开 DMA**（DMA 解决的是 ELF 装载/图标读盘那条线，与这 12 站的失败无关）。

---

## 1. 怎么做的（两条件，同一份字节）

| | 条件 A（网络） | 条件 B（本地卷） |
|---|---|---|
| 打开方式 | `/etc/browser.home` = `http://www.moe.gov.cn/` | `/etc/browser.home` = `file:///etc/p.html` |
| 页面字节 | 访客自己抓：`[VIMTU] fin body=104797`（http 200） | 宿主抓的同页副本 104,868 B，注入 `/etc/p.html` 后**独立读回逐字节一致** |
| 子资源 | 走真站（`.ico` / 5 个 css / 2 个 js） | 无（相对路径解析不到本地文件） |
| 判据 | 与 M3 完全相同（等 `[BROWSER] render boxes>0`） | 同左 |

**零构建 / 零内核改动**：
* 磁盘 = `build64/sysdisk.img` 的**临时拷贝**，只离线改两个文件（`tools/inject_home.py` 的卷编辑器
  + `tools/make_shellvol.py` 的 `write_file`，块链走 direct → ind → dind，读回独立解析）；
* 读盘量 = QEMU `-qmp tcp:127.0.0.1:<port>` + `query-blockstats`，取 `rd_bytes` / `rd_operations` /
  `rd_total_time_ns`（**访客发起的**块层请求，与宿主页缓存命中无关），每 ≈6 s 采一次；
* 其余（QEMU 参数、登录手势、`screendump`）全部复用 `tests/fs_tree_test.qemu_args` 与
  `tests/dragdrop64_test`，一个字节都没改产品。

### 口径说明（别把这几项读成结论）

1. `rd_total_time_ns` 是 **QEMU 后端服务时间**，不是访客可见的 PIO 代价 —— 真机上的等待主要在
   访客驱动里空转 DRQ（`[ATA64] pio stat` 的 `drq_cyc`，实测占 93.7%）。所以**判读用 `rd_bytes` /
   `rd_operations`，不用 `rd_total_time_ns` 反推"读盘花了多少秒"**。
2. 条件 B 的页面字节是**宿主抓取的同一页面副本**，不是访客那次抓的同一字节流（访客自己的 HTTP
   响应体没有落盘导出）。两者差 71 B（104868 vs 104797），属同一页面。这一点不隐藏。
3. 条件 B 的子资源不可达（本地卷上只有 HTML），所以它证明的是"**同一份 HTML 字节的解析/布局/上屏
   在本机 22 s 内能完成**"，不能反过来证明"真站的全部子资源也都能跑完"。

---

## 2. 读数

### 2.1 条件 B：同一份字节，从系统卷读（`file:///etc/p.html`）

```
[BROWSER] home=file url=file:///etc/p.html
render boxes=18            t_render = 22.1 s        [PLOT] = 12      mut evt = 68
读盘窗口（browser-launched → end，32.06 s）：
  rd_bytes = 3,643,904 B (3.47 MiB)   rd_operations = 7117
  t  0.0 s  累计 6.953 MB   ← 浏览器 ELF（size=4,685,080）与首屏装载
  t  6.0 s  累计 8.599 MB   (+1686 KB / +3371 op)
  t 12.0 s  累计 10.258 MB  (+1699 KB / +3398 op)
  t 18.0 s  累计 10.428 MB  (+174 KB / +348 op)   ← 读盘到此为止
  t 32.1 s  累计 10.428 MB  (+0)                  ← 之后 14 s 一个字节都没读
访客侧（[ATA64] pio stat，本次启动累计）：cmds=713 sectors=12311 drq_cyc=52,730,502,512 data_cyc=4,202,363,257
```

要点：**一次 512 B 一个块请求**（`d_ops ≈ d_KB × 2`），所以"读盘慢"的观感来自
"每扇区一次 DRQ 握手"，不是来自总字节数 —— 这与既有的 160 KB/s / 280 KB/s PIO 上限一致。

### 2.2 条件 A：真站，网络（`http://www.moe.gov.cn/`）

```
[BROWSER] home=file url=http://www.moe.gov.cn/
[VIMTU] http code=200 / fin body=104797
render boxes = 一次都没有（等满 600 s）；[PLOT] = 0；mut evt = 160；JS err = 0
读盘窗口（browser-launched → end，611.52 s）：
  rd_bytes = 3,497,472 B (3.34 MiB)   rd_operations = 6831
  t  0.0 s  累计 7.100 MB   ← 浏览器 ELF 装载
  t  6.0 s  累计 9.037 MB   (+1983 KB)
  t 12.0 s  累计 10.428 MB  (+1424 KB)
  t 18.0 s  累计 10.430 MB  (+2 KB)      ← 之后只有 6 KB 收尾
  t 24.0 s  累计 10.436 MB  (+6 KB)
  t 30.06 s 起 → t 611.52 s：**96 次采样，累计值全部等于 10,942,464 B（0 读盘，581 s）**
```

崩溃现场（同一份日志）：

```
[SIG64] fault pid=26 no=14 #PF err=0x0000000000000015 cr2=0x00000001004F5100 rip=0x00000001004F5100 -> sig=11
[SIG64] default action pid=26 sig=11 exit=139
[SIG64] exit pid=26 sig=11 code=139 by_signal=1
[PROC64] exit pid=26 code=139 cr3_released=1 pages_freed=2130 sig=11
```

崩溃前最后一条页面打点是 `[VIMTU] fin body=85578 ... jquery.min.js` 收全；此后到 600 s 结束，
`[BROWSER]`/`[VIMTU]`/`[HTML]` 再无任何非心跳打点，屏幕侧只剩桌面自己 1 fps 重绘
（`[UI] rseg ... dock=45,685 µs`）。

### 2.3 期望 vs 实测（判据必须能红）

| 检查 | 期望 | 实测 |
|---|---|---|
| 条件 B 读回夹具是否逐字节一致 | 一致 | PASS（104,868 B） |
| 条件 B 的 `home=` 是否真的走了 `file:` | `home=file url=file:///etc/p.html` | 一致 |
| 条件 B 是否真画出东西 | `boxes>0` 且 `[PLOT]≥1` | `boxes=18` / `[PLOT]=12` |
| 条件 A 是否复现 M3 的失败 | 600 s 内无 `render boxes` | 复现（`boxes=-1`） |
| 条件 A 的读盘是否停止 | 停止（这是"归因推翻"的关键） | 581 s / 96 次采样恒定 |
| 反向对照：不存在的文件读回 | `None`，不是空串 | PASS（`selftest_put.py`） |

---

## 3. 30 站交叉核对：崩溃集合 == read=FAIL 集合（17/17，无例外）

用机器从 30 份原始串口日志里读 `[SIG64] fault pid=<浏览器 pid>`：

* `pid=26` = `/bin/browser`（由 `[APPREG64] appload exec=/bin/browser pid=26` 定）；
* 日志里另有一条 `pid=21` 的 `#PF err=0x6 cr2=0x100800000 rip=0x100001981` —— **30 站全有、
  且在浏览器启动之前**，那是内核 `sigdemo` 自检（坏指针验 SIGSEGV），**不算**浏览器崩溃。
  上一版交接单里"code=139 是 sigdemo"的结论对那条成立，但**不能套用到本次的 pid=26**。

| 站 | read | 浏览器崩溃 | 向量/err | cr2 | rip | 崩溃前最后一条 [VIMTU] |
|---|---|---|---|---|---|---|
| people | PASS | no | — | — | — | — |
| xinhua | PASS | no | — | — | — | — |
| sina_news | FAIL | **yes** | #PF err=0x0000000000000007 | 0x0000000000000018 | 0x00000001001824B0 | `[VIMTU] fin body=14140 content_len=14140 host=cdn.leju.com` |
| thepaper | FAIL | **yes** | #PF err=0x0000000000000015 | 0x0000000000000094 | 0x0000000000000094 | `[VIMTU] fin body=919611 content_len=919611 host=www.thepaper.cn` |
| cnblogs | PASS | no | — | — | — | — |
| csdn | FAIL | **yes** | #PF err=0x0000000000000006 | 0x000000010000FFF8 | 0x000000010027BD31 | `[VIMTU] fin body=109762 content_len=109762 host=img-bss.csdnimg.cn` |
| oschina | PASS | no | — | — | — | — |
| ruanyf | PASS | no | — | — | — | — |
| gov | PASS | no | — | — | — | — |
| moe | FAIL | **yes** | #PF err=0x0000000000000015 | 0x000000010001F1F8 | 0x000000010001F1F8 | `[VIMTU] start url=http://www.moe.gov.cn/jyb_sy/sy_jdt/202408/W020250122373119494` |
| tsinghua | FAIL | **yes** | #GP err=0x0000000000000000 | 0x0000000100800000 | 0x0000000100090BCC | `[VIMTU] start url=https://www.tsinghua.edu.cn/image/search24.png` |
| pku | FAIL | **yes** | #PF err=0x0000000000000015 | 0x00000001004F5100 | 0x00000001004F5100 | `[VIMTU] fin body=17444 content_len=17444 host=www.pku.edu.cn` |
| zju | FAIL | **yes** | #PF err=0x0000000000000015 | 0x0000000000000000 | 0x0000000000000000 | `[VIMTU] fin body=1307856 content_len=1307856 host=www.zju.edu.cn` |
| zhihu | FAIL | **yes** | #PF err=0x0000000000000006 | 0x000000010000FFF8 | 0x000000010027BD35 | `[VIMTU] fin body=70097 content_len=70097 host=static.zhihu.com` |
| v2ex | PASS | no | — | — | — | — |
| 36kr | PASS | no | — | — | — | — |
| jd | FAIL | **yes** | #GP err=0x0000000000000000 | 0x0000000100800000 | 0x3030303030303030 | `[VIMTU] fin body=157067 content_len=157067 host=storage.360buyimg.com` |
| dangdang | FAIL | **yes** | #PF err=0x0000000000000007 | 0x000000010029A374 | 0x000000010029A026 | `[VIMTU] fin body=218734 content_len=218734 host=o.alicdn.com` |
| 163 | FAIL | **yes** | #PF err=0x0000000000000014 | 0x0000000100000037 | 0x0000000100000037 | `[VIMTU] fin body=34079 content_len=34079 host=static.ws.126.net` |
| qq | FAIL | **yes** | #PF err=0x0000000000000006 | 0x000000010000FFE8 | 0x000000010028B73A | `[VIMTU] fin body=249211 content_len=249211 host=mat1.gtimg.com` |
| ifeng | FAIL | **yes** | #PF err=0x0000000000000006 | 0x000000010000FF98 | 0x000000010028B73A | `[VIMTU] fin body=566700 content_len=566700 host=www.googletagmanager.com` |
| baidu | FAIL | **yes** | #PF err=0x0000000000000004 | 0xFFFFFFFFFFFFFFFD | 0x0000000100093D4B | `[VIMTU] fin body=26009 content_len=26009 host=pss.bdstatic.com` |
| so | FAIL | **yes** | #PF err=0x0000000000000015 | 0x000000000000001C | 0x000000000000001C | `[VIMTU] fin body=145020 content_len=145020 host=ss1.360tres.com` |
| chinanews | PASS | no | — | — | — | — |
| cnbeta | PASS | no | — | — | — | — |
| solidot | PASS | no | — | — | — | — |
| sspai | PASS | no | — | — | — | — |
| ithome | FAIL | **yes** | #PF err=0x0000000000000005 | 0x000000000000004A | 0x00000001002C67E3 | `[VIMTU] fin body=1300 content_len=1300 host=s4.zstatic.net` |
| hupu | PASS | no | — | — | — | — |
| douban | FAIL | **yes** | #PF err=0x0000000000000015 | 0x0000000000000000 | 0x0000000000000000 | `[VIMTU] fin body=1270 content_len=1270 host=asset.doubanio.com` |

**交集核对（脚本输出，非手写）**：`crash-only=[]`、`fail-not-crash=[]`
⇒ 崩溃集合与 `read=FAIL` 集合**完全相等**：13 个 PASS 站一个都没崩，17 个 FAIL 站一个不落全崩。

### 崩溃不是"17 个独立 bug"，是同一类内存安全问题

看 `err` / `rip` / `cr2` 的分布：

* `rip=0x3030303030303030`（= ASCII `"00000000"`，jd）—— 把**数据当代码跳进去了**；
* `rip=cr2=0x94 / 0x1C / 0x0`（thepaper / so / zju / douban）—— 跳到近零地址；
* `cr2 = 0x10000FFF8 / 0x10000FFE8 / 0x10000FF98`（csdn / qq / ifeng，`err=0x6` 写不存在的用户页）
  —— 写指针**只差 8/24/104 B 就越过 0x100010000 这条区边界**，典型缓冲区欠/越界；
* `err=0x15`（P=1,W=0,U=1,I/D=1，取指保护违例，moe/pku/zju/so/douban）—— 从**不可执行页**取指；
* `err=0x7`（写只读用户页，sina_news / dangdang）、`err=0x5`（读保护，ithome）、
  `err=0x4`（读不存在，baidu，cr2=-3）。

地址随页面内容飘、错误类型五花八门 ⇒ 指向**同一个上游写入越界/坏指针**在布局/绘制/脚本路径里，
被不同页面内容打到不同受害人地址上。**具体位置本轮未定位**（需要打点/调试器，是下一批第一件事），
这里只登记"是这一类"，不猜是哪一行。

---

## 4. 因此被推翻的旧结论（逐条留痕）

1. ~~"12 站 600 s 没出 `render boxes` ⇒ 本机读盘 ≈160 KB/s + 无并发，门户页就是跑不动"~~
   —— **推翻**。真站窗口里 581 s 零读盘；同页字节从本地卷读 22.1 s 就出盒。
2. ~~"读盘慢是主因，所以要先开 DMA 才能让 M3 达标"~~ —— **推翻**。DMA 优化的是 ELF/图标那条
   装载路径；这 12 站的失败与盘无关。**本轮不开 DMA。**
3. ~~"12 站是'能力/性能门槛'"~~ —— 不是门槛，是**崩溃**。M3 等 600 s 等的是一个已死的进程
   （`code=139`）。
4. ~~"HTTP 层就断了 5 站（302/521/403/404）所以读不出内容"~~ —— 不完整：这 5 站**同时**也崩了；
   HTTP 状态码只是崩溃前的事实，不是失败的唯一解释。
5. （保留成立）"`code=139` 是内核 `sigdemo` 自检" —— 对 `pid=21` 那条成立；但**不能套用到
   `pid=26`**，那是浏览器真的崩了。这条误用在上一版交接单里存在过，此处更正。

---

## 5. 下一批唯一入口（不在本批做）

**第一步先修"量错了什么"**：M3 夹具在 `[SIG64] fault pid=<browser>` 出现时应立即判 FAIL 并
记录崩溃签名，而不是继续等满 `RENDER_WAIT_S=600` —— 这一步不降门限（仍然是"没出 boxes 就是 FAIL"），
只是不再等死人，并且让失败原因可读。改完用 `moe` + `people` 两站自证（一个崩、一个好）。

**第二步才找溢出点**：在那 17 站的共性路径上加打点/用调试器，从最可复现的
`cr2 = 0x10000FFF8`（csdn / zhihu / qq / ifeng 四站同一形态）入手。

**DMA 那条线**（AHCI 对照 + `copy_ms` 多次同条件基线 + PRD/BM/完成等待/失败回退四块）
**不是本批的下一站**：它解决的是 ELF 装载 16 s、图标读盘这类真实但**与 M3 失败无关**的代价。
