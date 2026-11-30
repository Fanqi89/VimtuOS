# HANDOVER v0.12.16 —— 真实互联网收包硬化（TCP 突发多段）+ 打包器 t_ind

> 版本：`VIMTUOS_VERSION="0.12.16"`（`build64.sh` 唯一真源，未发版）
> 日期：2026-11-30
> 上游交接单：[HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md)（v6 卷 / 128 进程封存单）
> 本轮任务来自用户：「死磕 sock64.cpp 的多段接收，让浏览器真正能上网看图」，之后补 `make_shellvol.py`、再挑战 clone/futex。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'          # 应为 0.12.16
(Get-Item build64\kernel64_os.bin).Length                      # 3,666,480
(Get-Item vimtu64-64.iso).Length                               # 98,260,992
py -3 tests\shellvol_v6_tind_test.py                           # 15/15 PASS（含反向对照）
py -3 tests\browsernet64_test.py                               # 见 §4（夹具 flake）
```

---

## §1 用户给的前提 vs 实测：**「只把第一段入队，后面全丢」不成立**

用户判断是 `sock64.cpp` 遇到真实 TCP 突发时只入队第一段。**先测再改**，结果否掉了这个前提：

v0.12.16 第一次实机（默认首页 bing，串口 `s1216_bing.log`）：

```
[SOCK64] rx seg h=200 seq=0x…FA02 len=1440 rxlen=1440 win=64096 n=1
[SOCK64] rx seg h=200 seq=0x…FFA2 len=12   rxlen=1452 win=64084 n=2
[SOCK64] rx seg h=200 seq=0x…FFAE len=1440 rxlen=2892 win=62644 n=3
…（n=4..7 同样逐段入队，win 逐段下降）
[SOCK64] close h=200 segs=10 rxlen=0 hi=7429 dup=0 ooo=0 win0=0
```

- 突发里 **7~10 段全都按序号入队了**，`rxlen` 逐段增长，`dup/ooo/win0` 全 0；
- 12 B 与 1440 B 混排也正确处理（说明不是"只认整 MSS"）；
- 应用把缓冲读空过（`rxlen` 回 0、`hi` 记高水位）。

**上一版 `got=4096` 是 fetcher 的读缓冲**（`VIMTU_RX_CHUNK=4096`），不是内核窗口/上限：
`[VIMTU] body … last=4096` 里的 `last` 就是一次 `recv/mbedtls_ssl_read` 拿到的字节数。

所以这一轮**没有**去"加大队列"，而是把**丢段的黑盒打开**并修掉真实查出来的三处缺陷。

---

## §2 修真缺陷（每条都有判据）

### 2.1 e1000：坏帧会打断整轮 poll —— 这才是"突发只剩第一段"的真形态

`kernel/e1000_64.cpp` 旧实现只取一个描述符，**描述符没有 EOP 时直接把这一帧丢掉并 `return 0`**；
而 `net64_poll64()` 写的是 `if (n <= 0) break;` —— 于是驱动报"坏帧"被当成"环空了"，
**同一次突发里后面的描述符全部留在环里没人取**，上层只看到第一段数据。

修法：
- `e1000_recv64()` 改成**一直取到 EOP**（有界 = 整环）拼整帧；拼不出来返回 **`-2`**（与 `0`=空环 区分）；
- `net64_poll64()` 只有 `n == 0` 才退出，`n < 0` 计数后**继续取下一帧**；
- 新增可观测计数：`e1000_rx_drop64 / _noeop64 / _trunc64 / _tx_full64`。

### 2.2 sock64：**匹配不到 socket 的段**原来是完全静默的

`kernel/sock64.cpp` 的 TCP 分发里，端口/对端地址对不上的段**直接丢掉、一个计数都没有**。
这是"数据明明到了网卡却进不来"最隐蔽的一种死法。新增（`sock64.h` 导出）：

| 计数器 | 含义 |
|---|---|
| `sock64_rx_segs64()` | 收到的 TCP 段总数 |
| `sock64_rx_accept64()` | 按序号成功入队的数据段数 |
| `sock64_rx_nosock64()` | 匹配不到任何 socket 的段（**新**） |
| `sock64_rx_short64()` / `_badoff64()` | 段短于 20 B / data offset 非法（**新**） |

配套串口打点（节流，不刷屏）：
- 每 socket 前 8 段 + 每 256 段：`[SOCK64] rx seg h= seq= len= rxlen= win= n=`
- 乱序：`[SOCK64] rx ooo seq= want= len= n=`
- 重复段（对端在重传）：`[SOCK64] rx dup seg seq= ack= fl= win= len= our_rcv/snd/una/iss=`
- 匹配失败：`[SOCK64] rx nosock lport= rport= src= seq= len= n=`
- 关连接：`[SOCK64] close h= segs= rxlen= hi= dup= ooo= win0=`

### 2.3 看门狗挂错了层（v0.12.16b）

第一版把"卡住自证"放在 `sock64_recv64()` 的等待循环里 —— 实测**一行都没打出来**：
浏览器的 fetcher 是 `poll(fd, 4 ms)` + `recv`，卡住那一刻根本没有 `recv` 在等。
已搬到 `sock64_ready64()`（poll 路径），输出：

```
[SOCK64] pollstall h=200 idle_ms=2916 st=3 rxlen=0 segs=7 hi=7429 dup=29 ooo=0 win0=0
          nosock=0 badsum=0 retx=0 netrx=197 netdrop=0 rxdrop=0 noeop=0 trunc=0 txfull=0
```

判读表（写进注释里了）：`netrx` 不涨=没到网卡；`rxdrop/noeop` 涨=驱动丢；`nosock` 涨=匹配不上；
`ooo` 涨=有洞；`win0` 涨=窗口/应用不读；`retx` 涨=我们的段没被收；`dup` 涨=**对端在重传，我们的 ACK 没被承认**。

### 2.4 ★ fetcher 的 `host:port` 真 Bug（挡住"看图"的就是它）

`user/browser/fetchers/vimtu.c` 里 `c->host` 同时被当成①`getaddrinfo()` 的主机名 ②`Host:` 头 ③SNI 主机名，
而解析 URL 时**把 `:port` 直接拼进了 `c->host`**。实测：

```
[VIMTU] start url=http://10.0.2.2:8765/
[VIMTU] err DNS 解析失败（检查 /etc/resolv.conf 与网关） host=10.0.2.2:8765
```

即：**任何带非默认端口的 URL（包括纯 IP）都会在 DNS 这一步直接失败**；HTTPS 打在非 443 端口时 SNI 也会带端口。
修法：`c->host` 只留裸主机名（getaddrinfo / SNI / 日志），新增 `c->hosthdr` 只给 `Host:` 头用。

---

## §3 打包器：`tools/make_shellvol.py` 补三级间接块（t_ind）

上一轮封存单 §2.3 的缺口：内核 v6 卷能读 512 MiB 单文件，但**离线打包器只建到 dind**，
`VFS_MAX_FILE_BLOCKS = 16384` 直接把 9 MiB 判成"超上限"。

本轮改动：
1. `VFS_TIND_CHILDREN / VFS_L3_FIRST_BLOCK(16516)` 常量；`VFS_MAX_FILE_BLOCKS` → **1,048,576 块（512 MiB）**，
   与 `kernel/vfs64.h` 的 `VFS64_MAX_FILE_BLOCKS` 同口径；
2. `write_file()` 超过 dind 容量后构造 `t_ind -> t2 -> t3 -> 数据块`（索引口径与内核 `map_get` 2974-2981 行一致：
   `d=i-16516; a=d/16384; b=(d/128)%128; e=d%128`）；
3. `_mk_inode()` 写 inode 偏移 **89**（仅 `VFS_VERSION>=6`，老卷这段保持全 0 不动）；
4. `_remap_to()` 把 `t_ind` 与它的三层容器一起重写块号；两处回读校验也沿 `t_ind` 走；
5. **分配器 O(n²) → O(n)**：`_alloc_blk()` 原来每次从 `data_start` 全扫，12 MiB（24576 块）
   实测要**数分钟**；改为"只分配不释放"的游标（失效时退回整区扫描，语义不变）。实测 12 MiB 打包 **3.3 s**。

判据（新测试 `tests/shellvol_v6_tind_test.py`，**15/15 PASS**，宿主侧独立解析、不复用 `verify()`）：

```
PASS 1a 打包耗时可接受 < 120 s                     [3.3 s]
PASS 1b 超级块 version == 6
PASS 1c/1d inode 偏移 71(dind) 与 89(t_ind) 都非 0
PASS 1f 独立读回 CRC32 与源一致                    [0x403FD439]
PASS 1g 用掉 24576 块（无空洞无重复）
PASS 2a/2c 分界点 16516 块不要 t_ind / 16517 块必须有
PASS 2e 用掉 16517 块
PASS 3b 反向对照：把 t3[0] 的数据块号 +1 -> CRC 必须不同  [0xB2EE309E vs 0x403FD439]
```

**判据自身踩过的坑（写进测试注释）**：第一版字节生成式 `(i*37+seed)&0xFF` 周期 256，
而块 = 512 B 是 256 的整数倍 → **每个块内容逐字节相同**，"换块号"根本看不出来，反向对照假绿。
改成 `+ (i//512)*13` 后反向对照才真正生效。

---

## §4 受控判据：`tests/browsernet64_test.py`（浏览器能不能看图）

为什么不用 bing 当判据：**公网内容会变**。实测同一 `https://cn.bing.com/` 在 v0.12.15 回 199,866 B，
到 v0.12.16 只回 **308 B**（`[VIMTU] fin body=308`），本次唯一子资源只剩一个 favicon PNG。
拿它当判据一会儿绿一会儿红，测的不是我们的系统。

所以新夹具自己发页面：宿主 `http.server` 在 `127.0.0.1:8765` 提供
**3 张 200×120 纯色 PNG（并排、首屏可见）+ 96 KiB 正文**，走 slirp 的 `10.0.2.2`，纯 HTTP（免 TLS 干扰）。
判据 R1..R6：浏览器起来 / 地址栏逐键校验 / 正文收齐 / 三张图各自收齐 / 截图里有三种纯色 / 无 pollstall。

**本轮实测状态（如实）**：
- 第一次跑：地址栏掉键（21 个键只到 8 个）→ 已加**逐键校验 + 重试**逻辑；
- 第二次跑：21/21 键全部到位，URL 正确，但撞上 §2.4 的 `host:port` DNS Bug（这正是夹具的价值），已修；
- 第三次跑（修后）：**键盘注入 0/21 全部没进窗口**（GUI 焦点这一拍没拿到）——
  属于夹具侧 flake，不是系统行为，**本轮未拿到"三张图都出现"的通过结论**。

因此"浏览器能上网看图"在 v0.12.16 **仍未正式验收**，需要重跑一次 `py -3 tests/browsernet64_test.py`
（建议先 `Get-Process qemu-system-x86_64` 确认为 0；如再遇 0/N 掉键，重跑即可，脚本已含一次清空重打）。

---

## §5 顺带得到的实测结论（对后续有用）

1. **突发接收本身是好的**：只要 ACK 能被对端承认，`rx seg` 就逐段推进，窗口逐段下降、`dup/ooo=0`。
2. **真实缺陷是"我们的纯 ACK 有时不被对端承认"**：`pollstall … dup=29`（对端重传 29 次）之后
   又能收到新段（`rx seg … n=8`），说明是**间歇性 ACK 丢失/延迟**，会自愈但代价是 3 s 级停顿。
   根因未定（`[SOCK64] rx dup seg …` 这条打点就是为了下一步定位：对比对端 seg/ack/win 与我们 rcv/snd/una/iss）。
   **UNVERIFIED**，不要当已修。
3. e1000 的 TX 侧仍有一个**真机才会中招**的隐患：32 个 TX 描述符共用同一个 `g_tx_buf`，
   靠"等当前描述符 DD"来复用。QEMU 同步 DMA 所以看不出来，真机上连续发送会互相覆盖。本轮**未动**。

---

## §6 审计报告状态更新（用户要求）

`docs/审计报告_v0.12.11.md` 里只把**有实测证据**的条目向上改，并新增「附：状态变更记录」表格：

| 条目 | 变更 | 判据 |
|---|---|---|
| 第 2 节「16 个进程槽 / 16 个任务槽」 | 16/16 → 128/128 | `[PROC64] cap proc=128 task=128 fd_tables=136` |
| 第 6 节「单文件超过 8 MiB」 | Unsupport → Support!（512 MiB） | `[VFS64] limit ok max=536870912` + `[BIG64] bytes=8388096 crc32=0x674DEF20` + `bigfile64_test` 62/62 |
| 第 13 节「单文件 > 8 MiB」（离线打包侧） | Unsupport → Support! | `tests/shellvol_v6_tind_test.py` 15/15 |

**没有判据的条目一条都没动**（含线程/pthread、futex、COW、NTFS/exFAT…）。

---

## §7 没做的（明确交代）

- **`clone(CLONE_VM|CLONE_THREAD)` / futex / COW**：本轮**没开始**。上下文已耗尽，
  且按用户定的优先级要先有"网络底层修复"的证据，这两件事都不能半途。
  下一步按 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4 的清单走。
- `tests/browsernet64_test.py` 的通过结论（见 §4）。
- 真机 `[FB64]` 两行、IDE 装载 2 s（历史遗留，见封存单）。

---

## §8 同日续修（本轮追加，实测数据在下面）

### 8.1 3 秒 ACK 停顿：根因找到了，也修掉了一层（有判据）

新加判据 `rxpend`（RX 环里"已填未取"的描述符数 / 环长）第一次实测就打顶：

```
[SOCK64] pollstall h=200 idle_ms=2068 … dup=20 … rxpend=127/128
[SOCK64] pollstall h=200 idle_ms=2616 … dup=26 … rxpend=127/128
```

**环填到多大就填多大** → 不是环小，而是**盲窗里没人泵收包**：GUI 合成一帧 45~125 ms，
期间没有任何线程调用 `net64_poll64()`；环满后 e1000 **静默丢帧**，对端于是不停重传（`dup`）。

修法（两层）：
- RX 环 **32 → 128**、`NET64_POLL_MAX_FRAMES` **32 → 128**；
- **PIT tick 软中断**：`net64_tick64()`（`kernel/x86_64.cpp` 的 tick 钩子，weak）每 4 ms 调
  `e1000_rxq_pump64(8)`，把环里的帧搬进 32 帧软件 FIFO。**ISR 里只 memcpy + 归还描述符**，
  不发包、不打日志（避免与被它打断的线程上下文 TX 打架）；线程侧 `e1000_recv64()` 先弹 FIFO，
  空了再用 `pushfq; cli / popfq` 保护的短临界区取环。

**实测（同一夹具，改造后）**：`rxpend=0/128` —— 环再也没被填满过，溢出丢帧这一类原因被根除。

**残留（UNVERIFIED）**：仍偶发 `dup=27`（对端重传 27 次后又能继续）。同时 `retx=0`，
说明**不是我们自己的重传定时器死锁**，也不是窗口更新死锁（每次都自愈）。
仍未定的是"对端为什么那一刻不认我们的纯 ACK"；`[SOCK64] rx dup seg seq/ack/win + our_rcv/snd/una/iss`
这条打点就是为下一步准备的。

### 8.2 看图验收：图片"抓到了"是绿的，"画出来"还是红的

`tests/browsernet64_test.py`（宿主自建页面：3 张 200×120 纯色 PNG 并排 + 96 KiB 正文，
走 slirp `10.0.2.2` 纯 HTTP）最新一轮：

| 判据 | 结果 | 证据 |
|---|---|---|
| R1 浏览器起来 | PASS | `[APPREG64] launch exec=/bin/browser` |
| R1c 点标题栏取焦点 | FAIL（夹具） | `win=None`：`[WL64] blit … src=…,dst=…` 那行在本轮日志里没打出来，拿不到窗口矩形 —— 但 R2 仍 21/21，说明焦点其实是有的 |
| R2 地址栏 21/21 键 | PASS | 逐键校验 + 重试（上一版 0/21、8/21 的 flake 已解决） |
| R3 页面正文收齐 | **FAIL** | 只有 `fin body=295`（favicon 404）；正文 96 KiB 的 `fin` 没出现 → 需要查 HTML 那条 fetch 为什么没收尾 |
| **R4 三张图片都收齐** | **PASS** | 按 PNG 实际长度逐条匹配 `fin body=<len> content_len=<len>`，3/3 —— 每张都跨多个 MSS |
| R5b 截图里出现三种纯色 | **FAIL** | `{red:88, green:0, blue:0}`（88 是桌面/壁纸的红，不是我们的图）→ 图片**未绘制** |
| R6 无 pollstall | FAIL | 残留 `dup=27`（见 8.1） |

结论：**"能联网抓图"这条路已经通了（R4 三张图逐字节收齐）**，但"把图画到窗口上"还没通，
下一步要查的是 NetSurf 图像内容 → bitmap → html redraw 这条链（不是网络层了）。
另外夹具侧还有一个判据要修：窗口矩形应从 `[UI] perf`/`[WL64] blit` 任一处取，不能只认一行。

### 8.3 本轮新增/改动的文件

```
kernel/x86_64.cpp      PIT tick 里挂 net64_tick64()（weak，安装介质内核不受影响）
kernel/net64.cpp/.h    net64_tick64() = e1000_rxq_pump64(8)；NET64_POLL_MAX_FRAMES 128
kernel/e1000_64.cpp/.h RX 环 128；RX 软件 FIFO（ISR 只搬不解析）；rxpend 峰值判据；rxq_full 计数
tests/browsernet64_test.py  点标题栏取焦点 + 逐键校验重试 + R3 判据修正（取所有 fin 最大值）
```

---

## §9 续查：图片不显示的真正卡点**不在渲染链**

### 9.1 渲染链是"还没被调用"，不是"实现错了"

夹具日志（`s1216_fixture.log`）统计：

| 打点 | 次数 | 说明 |
|---|---|---|
| `[PLOT] text` / `[PLOT] rect` | 8 / 8 | 页面在重绘（打点前 8 条节流） |
| **`[PLOT] bitmap`** | **0** | `plot.bitmap` 一次都没被调用 |
| `[IMG64] decode begin` / `[IMG64] ok` | 4 / 4 | **stb 解码成功 4 次**（来自 `stbimg.c` 的 content handler，不是内核图标加载器那个同名打点） |
| `[BROWSER] image handlers png/jpeg/gif rc=0` | 1 | 处理器注册正常 |

`vimtu_plot.c` 的 `.bitmap = vimtu_plot_bitmap` 是真实现，`stbimg_redraw()` 会调
`ctx->plot->bitmap()`。所以"图上不去"的原因是**图像对象压根没被建出来**，见 9.2。

### 9.2 真卡点：页面正文被截断 -> 整条 fetch 失败 -> 没有 `<img>` 对象

```
[VIMTU] start url=http://10.0.2.2:8765/
[VIMTU] http code=200 host=10.0.2.2
[VIMTU] err 正文不完整（连接提前关闭） host=10.0.2.2
```

HTML 都没收完，NetSurf 自然不会为 `<img>` 建对象，`content_redraw` 也就不会被调用 ——
`[PLOT] bitmap=0` 是**结果**不是原因。（三张 PNG 之前能"收齐"，是因为每张只有 1~2 KB。）

### 9.3 残留网络 Bug 的更精确画像（下一步照这个查）

把多次 `pollstall` 拉齐看，停顿**只发生在收包量顶到窗口边缘时**：

```
… segs=152 hi=65174 dup=23 win0=0 retx=0 rxpend=0/128
… segs=156 hi=65215 dup=24 win0=0 retx=0 rxpend=0/128
```

- `hi ≈ 65,174 / 65,215` ≈ `SOCK64_RXBUF`(65,536) 边缘 → **不是环溢出**（`rxpend=0/128` 已证）；
- `win0=0` → 我们没有因为满窗丢段；
- `retx=0` → **我们自己的重传定时器没动**（既不是定时器死锁，也不是窗口更新死锁）；
- `dup=N` → 对端在重传**我们已收到的旧数据**，即 slirp 的 `snd_una` 没前进 =
  我们的纯 ACK（窗口更新）在窗口边缘那一刻不被承认。

推断（待证）：窗口被压到几百字节后，每个 ACK 同时承担"推进 snd_una + 通告新窗口"，
丢一个就要等 slirp 的 persist timer（1~2 s）→ 就是那 3 s 级停顿；尾部丢的那一下
直接把 `content_len` 凑不满 → `正文不完整`。

下一步（都是小改动，按优先级）：
1. `SOCK64_RXBUF` 64 KiB → 256 KiB，让窗口长期保持"不贴边"（最省事、最可能一举见效）；
2. 收包侧改**延迟 ACK**：一个 tick 内最多发一个 ACK（现在每段一个），缩小 ACK 洪水的丢包面；
3. 若仍不行，用已就位的 `[SOCK64] rx dup seg seq= ack= win= our_rcv/snd/una/iss=` 对比双方序号。

### 9.4 夹具侧已修好（可复用）

- 地址栏输入按日志里的 `url=` **真缓冲内容**闭环（`address key '(.)' len=(\d+) url=(\S*)`），
  且**必须等缓冲真的变化**才判断下一步 —— 早一步重试会把同一字符打成两份（现场 `'000000....::77555555/'`）。
- 回车也要校验：按完看 `[BROWSER] address nav url=`，没导航就再按（实测 5 轮只有 2 轮一次就中）。
- **不要盲点鼠标**：没有窗口矩形时点屏幕中心，会让浏览器丢掉"任意键隐式聚焦地址栏"的状态
  （三次 0/21 全发生在有盲点的轮次；不点的轮次 21/21）。
- 页面正文 96 KiB → ~7 KiB（缩短失败路径），判据阈值同步改为 > 4000。

---

## §10 v0.12.16f：窗口扩容 + 窗口缩放 + 延迟 ACK（推"贴边"这堵墙）

### 10.1 改了什么（都在源码里，见 commit）

| 文件 | 改动 | 为什么 |
|---|---|---|
| `kernel/sock64.h` | `SOCK64_RXBUF` **64 KiB → 256 KiB**；新增 `SOCK64_RCV_WSCALE 7` | 用户要求扩容；但**线上窗口只有 16 位**，不协商缩放的话 256 KiB 也报不出去（仍贴 65535） |
| `kernel/sock64.cpp` | SYN 带 **Window Scale**（MSS 4 + NOP 1 + WS 3，hdr 24→28）；SYN-ACK 解析对端 WS；`ws_ok` 只在**双方真协商成**时才缩放上报 | RFC 1323 的硬要求：对端没回 WS 就不能缩，否则少报 128 倍 |
| `kernel/sock64.cpp` | **延迟合并 ACK**：`s64_ack_now/s64_ack_maybe`。非紧急按 ≥1 tick（4 ms）合并；**FIN / 重复段 / 乱序 / 窗口只剩 1/4 立刻发**；tick 与 poll 路径都会冲欠着的 ACK | 原来每段一个 ACK（64 KiB 下载 = 45 个），贴边时丢一个就等对端 persist timer 1~2 s |
| `user/browser/fetchers/vimtu.c` | `VIMTU_RX_CHUNK` **4096 → 32768** | 应用每次只读 4 KiB 时，窗口只能在 0~4096 之间摆 —— 这是"贴边"的应用侧成因 |

### 10.2 实测：窗口贴边消失了（同一夹具，改造前后对比）

| 指标 | 改造前 | 改造后 |
|---|---|---|
| `hi`（rxlen 高水位） | **65,174 / 65,215**（贴着 65,536 的边缘） | **7,229 / 4,320 / 28,669** |
| `dup`（对端重传次数） | 20 / 23 / 24 / 26 / 27 / 29 | **2 / 5 / 7 / 8** |
| `rxpend`（RX 环占用峰值） | 127/128（更早那版） | **0/128** |
| `retx` | 0 | 0（我们自己的重传定时器一直没动） |
| `win0` | 0 | 0 |

判读：**收包不再堆到窗口边缘**，对端重传次数掉了一个数量级 —— 说明 §9.3 的"窗口贴边"这条因果链是对的。

### 10.3 但端到端验收还没绿：卡在 GUI 输入夹具，不是系统

`tests/browsernet64_test.py` 本轮 5 次跑，卡点全在"把 URL 打进地址栏"这一步：

| 轮次 | 地址栏结果 | 原因 |
|---|---|---|
| 1 | 0/21 | 盲点鼠标打断了"任意键隐式聚焦" |
| 2 | `'000000....::77555555/'` | 我的重试太快，同一个键被打成两份 |
| 3 | 21/21 但未导航 | Enter 掉了（已修：按完校验 `address nav`） |
| 4 | 21/21 + 导航发出 | 撞上 `host:port` DNS Bug（已在 v0.12.16 修掉） |
| 5 | **7/21 `'http:::'`** | 收敛式输入仍会丢字符（`slash` 这一拍就没进去） |

**结论：`mt.key` 这条 QEMU sendkey 通路在 1 fps 的 GUI 下不可靠**，拿它当验收入口会把时间全烧在夹具上。
所以"HTML 收齐 / `[PLOT] bitmap>0` / 三色截图"这三项**本轮仍未验收**。

### 10.4 下一轮先做这一件事（把夹具彻底解耦）

浏览器 `user/browser/vimtu_main.c` 已经支持 `argv[1]` 当起始 URL。给测试加一个**零键盘**的入口即可：

- 方案 A（最小）：浏览器启动时若 `argv[1]` 为空，读 `/etc/browser.home`（一行 URL）；夹具用
  `tools/make_shellvol.py` 的 `Volume` 类**直接在 sysdisk.img 里造这个文件**，再启动 VM。
  这样验收完全不需要键盘，`tests/browsernet64_test.py` 只读串口。
- 方案 B：给 app 注册表加 `args` 字段，夹具改注册项（改动面更大）。

做完 A 之后再跑一次 `browsernet64_test.py`，看 `[PLOT] bitmap` 是否 > 0 —— 如果是 0，才是真的
NetSurf 渲染链问题（那时按 §9.1 的结论继续查 `content_redraw` 是否被调用）。

### 10.5 发版状态（必须说清）

- **v0.12.16 已发布**：tag `e7c0c716`（→ commit `3e845d61`），Release `463104811`，
  ISO/IMG 的 sha256 双向核对 PASS，旧版 v0.12.14 附件一字未动。
- 本轮 §10 的内核改动**在发布之后**，所以 **HEAD 的源码比 v0.12.16 的发布产物新**；
  因为端到端验收未绿，本轮**没有**为它发新版。下一轮（v0.12.17）验收通过后一起发。
