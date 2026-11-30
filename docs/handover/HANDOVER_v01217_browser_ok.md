# HANDOVER v0.12.17（封存）—— 浏览器上网看图全绿 · 下一战 vpm 与多线程

> 版本：`VIMTUOS_VERSION="0.12.17"`（已发布：tag `8df76720` / Release `463438117`）
> 日期：2026-11-30
> 上游：[HANDOVER_v01217_web_ok.md](HANDOVER_v01217_web_ok.md)（详细过程）、
> [HANDOVER_v01216_net_rx.md](HANDOVER_v01216_net_rx.md)（收包硬化 + 窗口贴边的发现过程）、
> [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md)（v6 卷 / 128 进程，多线程前置清单在 §4）
> 本单是**封存单**：只记"现在能做什么、下一步做什么、别踩什么坑"。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'     # 0.12.17
(Get-Item build64\kernel64_os.bin).Length                # 3,666,480
(Get-Item vimtu64-64.iso).Length                         # 98,260,992
(Get-Item vimtu64-64.img).Length                         # 47,487,488
git rev-parse v0.12.17                                   # 8df76720…
py -3 tools\inject_home.py --self-test                   # 3/3 PASS
py -3 tests\browsernet64_test.py                         # 8/8 PASS（零键盘，约 6 min）
py -3 tests\shellvol_v6_tind_test.py                     # 15/15 PASS
```

发布产物（GitHub Release `463438117`）：

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,260,992 B | `2461c8e98b6a683fce0f7dd7558bc69666c63fc63bad5b0892c28e242421bf57` |
| `vimtu64-64.img` | 47,487,488 B | `f76b8b705b666c2b0e36093e81d1796f177c231effc8057cbc0636c26498df19` |

（旧版 v0.12.16 的附件 id/size/digest/updated_at 与发布前快照**全等**，一字未动。）

---

## §1 本版做成了什么（三条，都有实测）

### 1.1 TCP 窗口缩放 + 延迟 ACK：把"窗口贴边"这堵墙推倒了

| 改动 | 机制 |
|---|---|
| `SOCK64_RXBUF` 64 KiB → **256 KiB** | 只是"有地方放"，单独改它没用（见下条） |
| **窗口缩放 RFC 1323（WS）** | SYN 带 `MSS(4)+NOP(1)+WS(3)`（hdr 24→28）；SYN-ACK 解析对端 WS；**`ws_ok` 只在双方真协商成时才右移 7 位上报** —— 否则对端会把 2048 当真实窗口，少报 128 倍 |
| **延迟合并 ACK** | `s64_ack_now/s64_ack_maybe`：非紧急按 ≥1 tick(4 ms) 合并；**FIN / 重复段 / 乱序 / 窗口只剩 1/4 立刻发**；`s64_tcp_tick` 与 `sock64_ready64`（poll 路径）都会把欠着的 ACK 冲出去 |
| 浏览器读块 `VIMTU_RX_CHUNK` 4096 → **32768** | 应用每次只读 4 KiB 时，窗口只能在 0~4096 之间摆 —— 这才是"贴边"的应用侧成因 |
| RX 环 32→128 + PIT tick 软中断 | `net64_tick64()` 每 4 ms 调 `e1000_rxq_pump64(8)`，ISR 里**只 memcpy + 归还描述符**（不发包、不打日志）；线程侧 `e1000_recv64` 先弹 FIFO，空了再用 `pushfq; cli / popfq` 保护的短临界区取环 |

**实测对比（同一夹具，串口 `[SOCK64] pollstall` 行）**

| 指标 | 修前 | 修后 |
|---|---|---|
| `rxlen` 高水位 `hi` | **65,174 / 65,215**（贴 65,536 边缘） | **7,229 / 4,320 / 28,669** |
| 对端重传 `dup` | 20 / 23 / 24 / 26 / 27 / 29 | **0 / 2 / 5 / 7 / 8** |
| RX 环占用 `rxpend` | 127/128 | 0/128 |
| 我们自己的重传 `retx` | 0（一直没动过 → 不是定时器问题） | 0 |
| 页面正文 | 截断（`[VIMTU] err 正文不完整`） | **6,977 B 完整；bing 200,539 B 完整** |

### 1.2 真实带图网页的渲染验收：首次 8/8，`[PLOT] bitmap` 0 → 8

**验收入口不再用键盘**（v0.12.16 的教训见 §4）：
- 浏览器无参启动时读 **`/etc/browser.home`**（一行 URL），读不到才回落内建默认；`argv[1]` 仍优先；
- 新工具 `tools/inject_home.py` 把该文件**直接写进系统卷的 inode/块链**，写完**独立读回**逐字节比对（支持原地覆盖、幂等、`--self-test` 3/3）。

`tests/browsernet64_test.py`（宿主自建页面：3 张 200×120 纯色 PNG 并排 + 正文，走 slirp `10.0.2.2`，纯 HTTP）：

```
[inject] 新建 /etc/browser.home（22 B）；独立读回 PASS
  PASS R1  浏览器已启动
  PASS R1b 首页来自 /etc/browser.home   [[BROWSER] home=file url=http://10.0.2.2:8765/]
  PASS R2  页面正文收齐                 [body=6977]
  PASS R3  三张图片都收齐（每张 > 1 MSS）[收齐 3/3]
  PASS R4  [PLOT] bitmap 被调用过        [调用 8 次]     ← v0.12.16 是 0
  PASS R5a 取到截图
  PASS R5b 截图里出现三种纯色            [red 5352 / green 5264 / blue 5264]
  PASS R6  没有连接卡住（无 pollstall）  [clean]
browsernet64_test: 8/8 PASS
```

截图入库：`docs/images/v01217_http_10_0_2_2_8765.png`（三色图）、`docs/images/v01217_bing_home.png`（真实 bing 首页）。

**真实公网（bing）**：`PASS R2 body=200,539`、`dup=0`、`rxpend=0/128`。
该轮 R3/R4/R5b 报红是**判据不适用**（写死了夹具文件名与纯色），不是系统问题。

### 1.3 结论：渲染链从来没坏

`[PLOT] bitmap = 0` 是**结果**：HTML 没收到 → NetSurf 不为 `<img>` 建对象 → `content_redraw` 不被调用。
正文收齐后 `stbimg_convert`（`[IMG64] ok`）→ `stbimg_redraw` → `ctx->plot->bitmap()` → `vimtu_canvas_blit`
全程自动正常，`plotter_table.bitmap` / 坐标 / 裁剪**一行都不用改**。

---

## §2 下一阶段核心任务（用户已定优先级）

### 2.1 第一优先：完整的原生 **vpm** 包管理器 + 统一应用商店

目标不是"能解包 .deb"，而是**一个真正的包管理器**：

1. **状态库（installed DB）**：已装包的 name/version/arch/依赖/文件清单（file manifest）/校验和，
   放在 `/var/lib/vpm/`；每次安装/卸载都是**事务**（先写日志再落地，崩了能回滚）。
2. **依赖解析**：至少 SAT-lite —— 版本约束（`>=`/`<`/`=`）、虚包/替代（provides/replaces）、
   冲突检测、环检测；输出确定性的安装顺序（同输入同输出，便于验收）。
3. **仓库索引**：本地/HTTP 两种源的 `Packages` 索引（复用现成的 fetcher + TLS），
   带签名校验（现有 mbedTLS 可做）。
4. **安装动作**：解包 → 校验 → 落地 → 更新 DB → 注册应用到 App 注册表（`kernel/app64` 那条路）。
   现有 `deb-format-package-install-compat` 技能里的解包路径可复用，但**状态管理要重写**。
5. **统一应用商店**：GUI 侧一个前端（现有 App Store 壳 `user/store`），列表/搜索/安装/卸载/更新，
   全部走 vpm 的 IPC，不再自己拼命令行。

验收建议（写死在测试里）：
- 同一索引解两次顺序**完全一致**（确定性）；
- 装 A 需要 B、B 需要 C → 一条命令装齐且 DB 里三条都在；
- 制造冲突（A 要求 B<2，B 只有 2.x）→ 明确报错、DB 不变；
- 安装中途断电（模拟：写到一半杀进程）→ 重启后 DB 与文件系统一致（事务回滚）。

### 2.2 第二优先：`clone(CLONE_VM|CLONE_THREAD)` + futex + COW（"多线程总攻"）

前置清单见 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4，摘要：

1. **地址空间与任务解耦**：`Proc64` 现在同时持 `pml4_phys/brk*/mmap_next` 与用户现场 ——
   要把地址空间抽成独立对象，改 `fork/execve/exit` 三个入口；
2. **`exit_group` vs `exit`**：最后一个线程退出才释放页表（按引用计数）；
3. **信号按线程投递**（`tgkill`）：`sig64` 现在按进程表扫；
4. **`TASK64_STACK_BYTES`(32 KiB) 重算**：128 任务已经吃掉 4 MiB 内核堆；
5. futex 等待队列：按 `(uaddr, 值)` 匹配唤醒 + "值已变立刻 EAGAIN" 的竞态；
6. fork 的 COW：父页表清 RW + 每页引用计数 + 写保护 #PF 复制；**`kpti64` 双 PML4 要同步**。

判据形状（照本项目惯例，先定判据再写码）：
`[CLONE] thread tid=… tgid=… shares_vm=1`、`[FUTEX] wait ptr=… val=… sleepers=n`、`[COW] fault va=… refs=n copied=1`。

---

## §3 已知边界 / 未做（如实）

- 网络：仍无 IPv6、listen/accept、IP 分片重组、SACK、拥塞控制（固定 RTO + 单段在途）、
  乱序不缓存（丢乱序等重传）。
- 浏览器：无 JS 引擎、无 HTTP/2、无 POST、无标签页；公网图片的判据还没写（见 §5）。
- 文件系统：ext4 只读、NTFS/exFAT 没有；单文件上限 512 MiB（v6）；inode 上限 2048。
- 真机：`[FB64]` 两行仍需用户提供（"亮屏无画面"仍未定位）；IDE 装载 2 s 未达成（16,212 ms）。
- 多线程：**一行未动**（本轮全部精力在网络与浏览器验收）。

---

## §4 踩坑清单（下一轮开工前务必看，能省几小时）

1. **绝不要把 QEMU `sendkey` 当验收入口**：1 fps GUI 下同一条 21 字符 URL 实测出现过
   **0/21、7/21、14/21、21/21** 四种结果。能落成文件的东西就别敲键盘（`/etc/browser.home` 就是为此而生）。
   同理：**不要盲点鼠标** —— 没有窗口矩形时点屏幕中心，会打断"任意键隐式聚焦地址栏"。
2. **`Volume.load()` 曾不恢复 `next_ino`**（已修）：任何"先 load 再 write_file"的工具都会从 inode 1
   重分配、把已有文件/目录顶掉（实测把 `/etc` 的 inode 覆盖了）。改卷工具务必跑一次独立读回。
3. **窗口缩放不能"只发不认"**：对端 SYN-ACK 没回 WS 时必须退回不缩放。
4. **判据要跟被测目标解耦**：写死夹具文件名的判据，一换公网目标就整片假红。
5. **PowerShell 里别写内联 `py -3 -c` 带引号/换行/中文**：一律 Write 工具落 `.py` 再 `py -3` 跑。
6. **串口打点前缀会撞名**：`[IMG64]` 既是内核图标加载器、也是浏览器 stb 解码器的日志前缀；
   判读时先看清是启动期还是浏览器期。
7. **`rxpend`/`dup`/`retx`/`win0` 四个计数器是网络问题的第一现场**：
   `netrx` 不涨=没到网卡；`rxdrop/noeop` 涨=驱动丢；`nosock` 涨=匹配不上；`ooo` 涨=有洞；
   `win0` 涨=窗口/应用不读；`retx` 涨=我们的段没被收；`dup` 涨=对端在重传（我们的纯 ACK 没被承认）。

---

## §5 开工顺序建议

1. 先读本单 §2，选定 vpm 还是 clone/futex（用户已定：**vpm 优先**）。
2. 无论做哪个，**先写判据/测试的骨架**，再写实现 —— 本项目几次最深的坑都是"看起来修好了但没有判据"。
3. 网络/浏览器侧如果还要动，先跑 `py -3 tests\browsernet64_test.py`（8/8）做基线，
   再跑 `--url https://www.bing.com/` 看 `body=` 是否仍 ≈200 KB（真实公网的回归信号）。
4. 每次收尾：`Get-Process qemu-system-x86_64` 必须为 0；`git status --short` 只允许
   `D res/wallpapers/5.jpg` 与 `Fonts/*`（历史遗留，故意不提交）。
