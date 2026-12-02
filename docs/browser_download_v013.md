# 浏览器网页文件下载（v0.13）

> 一句话：**非 HTML 内容不再"点了没反应"** —— 核心判定"这份东西渲染不了"之后，前端把
> llcache 推上来的每一块**直接 write 到 `/home/vimtu/Downloads/<文件名>`**，全程不把文件
> 攒进内存，串口留 7 条冻结打点，地址栏右端一行 `DL <file> 12%` 当进度提示。
>
> 实现：`user/browser/vimtu_download.c`（新）+ `vimtu_table.c` 接线 + `vimtu_shell.c` 进度 UI
> + `vimtu_main.c` 一条"这是下载还是渲染"的打点。
> 验收：`tests/browserdl64_test.py`（真 QEMU + 真键盘 + **宿主侧读卷比 sha256**）。

---

## 1. 触发路径（两条，各自条件）

### ① 不可渲染 MIME（主路，本版唯一实际用到的）

```
地址栏回车 / watchdog 兜底
  → browser_window_navigate(..., BW_NAVIGATE_HISTORY, ...)
  → browser_window.c:3544-3547   ← 只要 flag 不含 BW_NAVIGATE_UNVERIFIABLE，
                                   就自动加上 HLCACHE_RETRIEVE_MAY_DOWNLOAD
  → hlcache_handle_retrieve(... CONTENT_ANY ...)
  → content_factory 查不到 handler（application/octet-stream / .zip / .pdf / .deb …）
  → type == CONTENT_NONE 且 flags 有 MAY_DOWNLOAD
  → content/hlcache.c:376-392    ← llcache_handle_force_stream() + CONTENT_MSG_DOWNLOAD
  → desktop/browser_window.c:1470-1473 → convert_to_download()(:673-692)
  → download_context_create()（desktop/download.c:248-267，只挂回调）
  → 第一块数据到达 → download_context_process_headers()（download.c:93-168）
        · Content-Type / Content-Length / Content-Disposition 都在这里解析
        · download.c:158  **guit->download->create(ctx, parent)** ← 我们的 create()
  → 之后每块 → download.c:211-213  **guit->download->data(dw, buf, len)** ← 我们的 data()
  → 传完     → LLCACHE_EVENT_DONE → **guit->download->done(dw)**       ← 我们的 done()
```

**以前为什么"点了没反应"**：`vimtu_table.c` 把 `table.download` 留成 `NULL`，`gui_factory.c:845-850`
就把默认表 `default_download_table` 填进去（`gui_factory.c:299-305`），而它的 `create` 是
**直接 `return NULL`** → `download.c:158-165` 返回 `NSERROR_NOMEM` → 调用方
`llcache_handle_abort` → **串口一个字都没有**。所以这一版缺的只是四个回调，不是"下载引擎"。

### ② 显式 `BW_NAVIGATE_DOWNLOAD`

`browser_window.c:3386-3397 → browser_window_download():320-357`。本前端目前**不发**这个 flag
（没有"另存为"/右键菜单入口）。表接上之后这条路自动可用，但**本版没有 UI 能走到它**。

### ③ `Content-Disposition: attachment` —— 本版**未实现**（见 §6）

---

## 2. 为什么"流式"是写在 `data()` 里，而不是收完再写

* `llcache_handle_force_stream()`（`hlcache.c:379`）之后，llcache **不再缓存源码**，
  每收到一块就把 `LLCACHE_EVENT_HAD_DATA` 往上抛（`llcache.c:3524-3531` 把
  `object->source_len` / `handle->bytes` 归零，就是这条语义）。
* `download.c:197-218` 在**那个回调栈里同步**调 `guit->download->data(dw, buf, len)`。
  也就是说：**`data()` 就是"磁盘写"的唯一落点**，只要在这里 `write()` 就是流式；
  反过来，如果这里 memcpy 到一块 malloc 的缓冲里熬到 `done()` 再一次性写，
  峰值内存立刻变成"文件大小"。
* 一块多大：我们的 fetcher 每次 `recv` 最多 `VIMTU_RX_CHUNK = 32768`
  （`user/browser/fetchers/vimtu.c:70`，缓冲 `:128`）。
* 峰值内存怎么算（与文件总大小**无关**）：

  | 项 | 大小 | 出处 |
  |---|---|---|
  | fetcher 的接收缓冲（本来就有） | 32 KiB | `fetchers/vimtu.c:70,128` |
  | **本模块的缓冲** | **0 B**（直接 `write`，不做中转 memcpy） | `vimtu_download.c` 的 `vimtu_dl_data` |
  | 内核 write 的 bounce 缓冲 | 4 KiB | `kernel/syscall64.cpp:1164-1183`（`g_lx_writebuf64`） |
  | 槽表（4 个槽） | < 1 KiB 静态 | `struct dl_slot` × 4 |

  ⇒ **峰值 ≈ 96 KiB/对象**（32 + 4 + 零碎），256 KiB 与 8 MiB 的文件**占用一样**。
* ★ 一个必须写死的细节：`LX64_WRITE_MAX = 4096`（`kernel/syscall64.cpp:293`）。
  单次 `write()` 超过 4 KiB 内核**直接 `-EINVAL`**，所以写盘循环自己切片：

  ```c
  while (off < size) {
      want = min(size - off, 4096);
      n = write(fd, data + off, want);
      if (n > 0) { off += n; got += n; continue; }      /* 短写继续写 */
      if (n < 0 && errno == EINTR) continue;
      → 失败：关 fd + unlink + 标记 failed + return NSERROR_SAVE_FAILED
  }
  ```

---

## 3. 目录与命名规则

* 目录：`/home/vimtu/Downloads`（常量 `VIMTU_DL_DIR`）。
  * **★ v0.13 修（"落盘失败"的真因）**：`build64/sysdisk.img` 里**根本没有 `/home`**。
    宿主侧读卷取证（`tests/volreloc64_test.py` 的 `Vol`，主分区 `base_lba = 32584`）：
    `/` 在（ino=0，root:0755），而 `/home`、`/home/vimtu`、`/home/vimtu/Desktop`、
    `/root`、`/root/Desktop` **全部 MISSING**。它们只在**开机时**由
    `kernel/userdb64.cpp:512` 的 `ensure_dir64("/home")` 现建 —— 首启时序不能依赖；
    浏览器（uid=1000）自己去 `mkdir("/home")` 就是 EPERM（`/home` 是 root:0755）。
  * 所以现在改成**建卷时预置**：`tools/vpm_pack_win.py` 的 `preset_home_dirs()` 在卷链里
    建好 `/home`(root:0755)、`/home/vimtu`(1000:1000 0755)、`/home/vimtu/Downloads`
    (1000:1000 0755)，**幂等**（已存在就跳过，不改别人定下的属主/模式），并在
    `finish()` 之后用**独立解析器**回读 uid/gid/mode 自证（`verify_home_dirs()`，不一致退出码 1）。
    为什么属主给 1000 而不是 0777：桌面会话就是 uid=1000，给属主比"所有人可写"更严。
  * `vimtu_download.c` 的 `create()` 仍保留一次兜底（`dl_ensure_dir()`）：缺就建一次，
    **建不出来 / 在但不可写就当场返回 NULL** —— 不静默重试、不硬往下开文件。
  * **内核 errno 的两条硬事实（如实记录，本版不动内核）**：
    1. `mkdir(83)`：`vfs64_mkdir64` 对"已存在"（`kernel/vfs64.cpp:5431`）与"父目录找不到"
       （`:5429`）都返回 `-1`，缺 w+x 返回 `-13`（`:5427`/`:5436`），而
       `kernel/syscall64.cpp:2175` 把**所有非 0** 压成 `-LX64_ENOENT(-2)` ——
       于是 ring3 **分辨不出 EEXIST 与 EPERM**（实测那轮两条 `dir mkdir` 都是 `rc=-1`）。
       所以实现改成按 `stat()` + `access()` 的**事实**判就绪，`rc` 只用于如实打点。
    2. `open(O_CREAT)`：父目录不存在时 `kernel/fd64.cpp:431-434` 把失败一律改写成
       `-FD64_ENOSPC(-28)` —— 串口上的 `[DL] open FAILED path=… rc=-28` 真实含义是
       **"父目录不在"**，不是"卷满"。**判据没有为这条让步**：`open` 仍然必须成功。
  * 三个打点（详见 §5）：`[DL] dir mkdir=… rc=0`（就绪）、`[DL] dir exists path=…`（EEXIST 的
    等效证据）、`[DL] dir not-writable path=… uid=…`（EPERM 的真身，随后 `create()` 返回 NULL）。
  * `mkdir` 走 Linux 兼容号段 **83**（`v64_sys(83, path, 0755, ...)`，用的就是
    `user/browser/vimtu_abi.h` 里的 `v64_sys`）；就绪判定用的 `stat(4/6/262)` 与
    `access(21)` 内核都已实现（`kernel/syscall64.cpp:3846/3853/3862`）。
* 文件名：
  1. 先用核心给的建议名 `download_context_get_filename(ctx)` —— 它来自
     `Content-Disposition: filename=` 或 URL 末段（`download.c:144-147` → `nsurl_nice`）；
  2. **必须清理**（文件名是外部输入）：拒 `/`、`\`、`:`、控制字符、任何位置的 `..`、
     `.`/`..` 本身，以及 ≥120 字节的名字；
  3. 不合法就回落到 `download-<n>.bin`（`n` 是进程内单调递增的序号）。
  4. 整条路径超过 120 B 也回落 —— 因为内核 `LX64_PATHR_MAX = 128`
     （`kernel/syscall64.cpp:792`），**绝不截断文件名**（截断会撞名）。
* 打开方式：`open(path, O_WRONLY|O_CREAT|O_TRUNC, 0644)`。
  `O_TRUNC` 是刻意的：同名再下一次就是覆盖，不会留旧文件的尾巴。
* 失败就是失败：`open` 失败 → `[DL] open FAILED path=… rc=…` 并返回 NULL
  （核心会 `llcache_handle_abort`），**没有"换个目录偷偷写"的兜底** ——
  路径写不对就该在串口上看见，而不是在别的目录里出现一个文件。

---

## 4. 上限的真相（"几 MiB 的锁"分两层，别混）

| 层 | 值 | 依据 |
|---|---|---|
| **内核天花板（按卷布局现算）** | v6 卷 = **512 MiB**；v3/v4/v5 = **8 MiB**；v2 = 67584 B | `kernel/vfs64.cpp:3161-3167` 的 `vfs64_max_file_bytes64()`；常量在 `kernel/vfs64.h:194-196` |
| **本前端策略上限** | **8 MiB**（`VIMTU_DL_LIMIT_BYTES`） | `user/browser/vimtu_download.c` |

**实测（本次改动期间复核，别照抄旧结论）**：`build64/sysdisk.img` 的超级块
`ver = 6`、`total = 52545` 扇区（≈25.7 MB）、`inon = 2048`、`inosz = 128`、
`data_start = 526`、`datan = 52019` —— 用 `tests/volreloc64_test.py` 的 `Vol`
（主分区 `base_lba = 32584`）读出来的。也就是说：

* 内核里**"8 MiB 锁"只对 v3/v4/v5 卷成立**；当前这块 v6 卷的天花板是 512 MiB。
  （交接单里"发行卷是 v4 → 8 MiB"这句**对当前构建不成立**。）
* 本前端仍然把上限设成 **8 MiB**，理由是**策略**而不是内核限制：
  这块系统卷总共只有 ~25 MB，8 MiB 已经占三分之一；而且本版没有断点续传、没有取消、
  没有"另存为"，把一个装不下的文件硬写进去只会把卷写满（那时连日志都写不下）。
  所以在 v6 卷上我们**比内核更严**，在 v4/v5 卷上正好等于内核上限。

**两层口径的最终写法（一句话）**：`[DL] too-big file=… limit=8388608` 里的 `8388608`
**就是本前端的策略常量 `VIMTU_DL_LIMIT_BYTES` 的十进制值**（`8ull * 1024 * 1024`），
既不是内核天花板（v6 卷 = 536870912），也不是"卷剩余空间"。要改策略只改这一个常量，
打点自动跟着变（`vimtu_download.c` 的 `create()` 与 `dl_too_big()` 都直接打这个宏）。

**超限怎么处理（两条，都不许"写到一半才发现"）**：

1. `Content-Length` 已知且 `> limit` → **在 `create()` 里就拒绝**，打
   `[DL] too-big file=… limit=…`，**连空文件都不建**，返回 NULL；
2. `Content-Length` 未知（`data()` 才会知道有多少）→ 每次 `data()` **先判后写**：
   `got + size > limit` 就 `[DL] too-big` + 关 fd + `unlink` 半成品 + `failed=1` +
   返回 `NSERROR_NOSPACE`，核心随后 abort。

这两条是**唯一**两处超限判断，`vimtu_download.c` 的 `create()` 与 `vimtu_dl_data()`
（`grep -n "too-big" user/browser/vimtu_download.c` 一眼能看到）。

---

## 5. 打点契约（★ 冻结，测试按这个匹配）

```
[DL] start file=%s total=%lld slot=%d
[DL] progress file=%s got=%llu total=%lld
[DL] done file=%s bytes=%llu ok=%d
[DL] error file=%s code=%d
[DL] too-big file=%s limit=%llu
[DL] open FAILED path=%s rc=%d
[DL] dir mkdir=%s rc=%d
[DL] dir exists path=%s
[DL] dir not-writable path=%s uid=%d
```

约定：

* `file=` 是**基名**（不带目录），`path=` 是**整条路径**；
* `total=-1` 表示服务器没给 `Content-Length`（`download_context_get_total_length()` 返回 0）；
* `progress` **有节流**：每 ≥256 KiB **或** 每 16 次 `data()` 才一条。块大小不可预知 ——
  fetcher 每次 `recv`（≤32 KiB）就当一块送上来，TCP 实际可能 1448 B～32768 B ——
  所以 256 KiB 的包通常只有 1～11 条 `[DL] progress`，8 MiB 的包也就几十条，
  不会把 `[BROWSER]/[VIMTU]` 那些判案用的行淹掉；
* `done … ok=0` = 失败收尾（文件已删）；`ok=1` = 字节全在地上了；
* `error … code=` 是**负 errno**（写失败）或 `NSERROR_*` 数值；
  一次失败的下载**只会有一条** `[DL] error`（`data()` 报的那条，
  随后的 `error()` 回调看到 `failed=1` 就不再重复打）；
* `open FAILED` 的 `rc`：
  * 负 errno（例：`-13` = EACCES，`-30` = EROFS，`-5` = EIO）；
  * **`rc=-16`（-EBUSY）= 4 个槽全被占**（契约里没有单独的"槽满"行，复用这一条，
    `path=-` 表示"连名字都还没取到"）；
* `dir mkdir` 的 `rc`（**语义 v0.13 重定**，别按旧文档读）：
  * `0` = **目录就绪** —— 本次新建成功，**或者**本来就在且当前身份 w+x 成立
    （实现按 `stat()` + `access(W_OK|X_OK)` 的事实判，不看 `mkdir` 的返回码）；
  * 非 0 = **确实不可用**，打的是 `mkdir` 的内核原始返回（见下条）；
  * 历史口径 `-2`（= 旧内核把 mkdir 的所有失败压成 `-ENOENT`）仍然被验收接受，
    但它**分辨不出** EEXIST 与 EPERM —— 这就是为什么要重定语义；
* `dir exists` = `mkdir` 报了失败但目录确实已经在（**EEXIST 的等效证据**）：
  以前 EEXIST 与 EPERM 都打 `rc=-1`，看串口的人会误以为"目录建好了，只是内核啰嗦"；
* `dir not-writable … uid=` = 目录在，但当前身份**不可写**（EPERM 的真身）。
  这一条出现时 `create()` **当场返回 NULL**（不再静默重试），下载不会启动。

配套的**一条前端打点**（在 `vimtu_main.c` 的 `check_render` 里）：

```
[BROWSER] content type=%d download=1|0 tab=%d
```
* `download=1` + `type=-1`：窗口里**没有 content**且有下载在跑 ——
  因为 `convert_to_download()` 把 `bw->loading_content` release 掉并置 NULL 了
  （`browser_window.c:687-689`）。这就是"这份东西没被当成页面"的证据。
* `download=0` + `type=<非 1>`：非 HTML 但**可渲染**的内容（图片/纯文本），
  它是被当成页面渲染的，不是下载。

---

## 6. `Content-Disposition: attachment`：**没做**，原因与改动量

**结论：本版不支持"服务器声明 attachment 就下载"。**

* 在这棵树里，`Content-Disposition` 只在 `desktop/download.c:117-140` 被解析，
  而且**只用来取文件名**（`http_parameter_list_find_item(..., filename)`），
  **没有任何代码把它当成"这是附件"的触发器**。全仓 `grep attachment` 只有这一处。
* 所以一支 `Content-Type: text/html` + `Content-Disposition: attachment` 的响应，
  在本版会**被当成网页渲染**（`CONTENT_HTML` → 不走 ① 的 `CONTENT_NONE` 分支）。
* 要真做，最小改动是两处（约 40~60 行）：
  1. **`user/browser/fetchers/vimtu.c`**（`emit_headers()` 附近，:583-618）：
     在收到响应头时解析 `Content-Disposition`，置一个 per-fetch 标志
     `disposition_attachment = 1`。注意 fetcher 拿不到 `llcache` 的上层决策，
     只能通过 `fetch_msg` 的扩展字段或一个进程内全局把标志交出去。
  2. **前端（`vimtu_main.c` 的地址栏导航 / 链接点击路径）**：
     导航前若该标志为真，改用
     `browser_window_navigate(bw, url, NULL, BW_NAVIGATE_HISTORY | BW_NAVIGATE_DOWNLOAD, …)`
     走 ② 那条路（`browser_window.c:3386-3397`）。
  3. 顺带还要处理：HEAD/重定向、`Content-Disposition` 只在最终响应上有效、
     以及"先渲染成页面再发现是 attachment"的回退（本版没有这个能力，所以只能前置判定）。
* **为什么这一刀没做**：`user/browser/fetchers/vimtu.c` **不在本次允许改动的文件清单里**
  （清单：`vimtu_download.c / vimtu_app.h / vimtu_table.c / vimtu_shell.c / vimtu_main.c /
  tests/browserdl64_test.py / docs/browser_download_v013.md`），而这条路**必须**动 fetcher。
  按交接单的要求：**不判 PASS**，验收里记 `UNVERIFIED`（rc=2），夹具已经把
  `/att.bin`（HTML MIME + `attachment` 头）准备好了，实现之后一跑就能验。

---

## 7. 进度 UI（画在哪、百分比怎么算）

* 画在**地址栏右端**（`vimtu_shell.c` 的 `vimtu_shell_draw()`）：
  `ax1 - 6 - 宽度` 右对齐，颜色 `COL_DL_TEXT (0x1A6FE0)`。
* 文本来自 `dl_label()`，全部读 `vimtu_download.c` 的槽表真值（`vimtu_dl_active()` /
  `vimtu_dl_peek(0, …)`），**不是本地估算**：
  * 有 `total`：`DL <file> 12%` —— `pct = got * 100 / total`（夹到 100；`total` 是"预算"，
    服务器少报时也不能显示 >100%）；
  * 无 `total`（`total == 0`）：`DL <file> 128K` —— 只报已收 KiB，**绝不假装知道百分比**；
  * 还有别的下载在跑：末尾加 ` +N`（`N = vimtu_dl_active() - 1`）。
* **最多只详细显示 1 个**：Chrome 只有 22 px 高的一行，画两个必然把 URL 挤没。
* 先量后画：URL 的可用宽度**先扣掉**进度串的宽度（`room -= dlw`），所以长 URL 不会和
  进度提示重叠；进度串自己宽到超过半条地址栏时，整条进度提示**不画**（宁可没有，
  也不能把 URL 挤没）。
* 另外地址栏底部那 1 px 改成**真比例**进度条（`got/total`，有 `total` 才画），
  画在 throbber 的"固定 1/3 假进度"之后 —— 下载期间它盖住假进度。

---

## 8. 验收映射（`tests/browserdl64_test.py`）

夹具：`/page.html`（普通 HTML，**反向对照**）、`/dl.bin`
（`Content-Type: application/octet-stream`，正文 = 256 KiB 确定性伪随机，固定种子 LCG，
sha256 写死在脚本里）、`/att.bin`（HTML MIME + `attachment`，给 §6 的将来用）。
流程：`/etc/browser.home = http://10.0.2.2:<port>/page.html` → 开始菜单起浏览器 →
确认首页**渲染**出来了 → 地址栏逐键敲 `/dl.bin` + 回车（键丢就重发）→ 等 `[DL] done` →
VM 停下 → **宿主侧读卷**比字节。

| 判据 | 内容 | 依赖 |
|---|---|---|
| D0a/D0b | `/bin/browser` 起来、首页排出版（`[BROWSER] render`） | 环境 |
| D1 | `[DL] dir mkdir=/home/vimtu/Downloads rc=0 或 -2` | 打点 7 |
| D1b | `[BROWSER] addr nav url=…/dl.bin` | 键盘 |
| D1c | 夹具真的收到 `GET /dl.bin`（宿主侧独立证据） | 网络 |
| D2 | `[DL] start file=dl.bin total=262144` | 打点 1 |
| D3/D3b | `[DL] done file=dl.bin bytes=262144 ok=1` | 打点 3 |
| **D4** | **宿主侧从盘里读 `/home/vimtu/Downloads/dl.bin`：`len == 262144` 且 `sha256` 与夹具逐字节相同**（最强证据） | `tests/volreloc64_test.py` 的 `Vol` + 本脚本的路径行走 |
| D5 | 全文没有 `[DL] error` / `[DL] too-big` | 打点 4/5 |
| D5b | `[DL] progress` 有节流地出现（1..64 条；实际通常 1..11） | 打点 2 |
| D5c | `[BROWSER] content type=… download=1` 出现过 | 前端打点 |
| D6 | 没有 `[PANIC]` / `cpu exception` | 稳定 |
| **D7** | 访问 `/page.html`（普通 HTML）**不产生** `[DL] start`（不许把网页当下载） | 反向对照 |
| D8 | `attachment` 也会下载 | **未实现 → UNVERIFIED（rc=2）** |

**D4 用的宿主侧读卷工具**：`tests/volreloc64_test.py` 的 `class Vol`
（`Vol.__init__(path_or_blob, base_lba)` / `Vol.inode(i)` / `Vol.file_blocks(rec)` /
`Vol.read_file(rec)`；块链解析**含 dind**，见 `file_blocks` 里的 `dind = rec[71]`）。
本脚本自己写的只有"从根往下按名字走 inode"（`vol_find_rec`），**没有**另写一个块链解析器。
`base_lba = 32584`（`MAIN_LBA`，与 `tools/inject_home.py` 的 `PART_MAIN_LBA` 同值）。
读不到就判 **UNVERIFIED**（rc=2），**绝不**拿串口自报的 `done` 当 PASS。

**★ v0.13 加：读卷路线自证（`vol_route_probe()`）** —— 判 D4 之前先证明"这条路本身是通的"：
用同一套 `Vol` 去读**本脚本自己 inject 进去的** `/etc/browser.home`
（内容 = 夹具地址，已知），读到且字节一致才算"路线通"。理由：D4 的全部结论都建立在这条
路线上，路线坏了时"读回 None"只能判 **UNVERIFIED**，不能判 FAIL（不许假红）；
反过来路线通了之后，文件读不到/字节不对就是**真 FAIL**（也不许假绿）。
自检结论（本轮实跑）：**这条路线通** —— 从 `build64/sysdisk.img` 用 `Vol` 读
`/etc/sh64hello.txt` 得到 55 B、`sha256 = afccdaeabfa6597…`；`/etc/browser.home`
在夹具盘里同样能读回（即 `vol_route_probe` 的探针有效）。

---

## 9. 如实边界（本版**没有**做的事）

1. **`Content-Disposition: attachment` 不是触发器** —— 见 §6，本版未实现，D8 判 UNVERIFIED。
2. **并发上限 4**，槽满就打 `[DL] open FAILED … rc=-16` 并让核心 abort。
   没有排队机制（第 5 个下载直接失败，不会自动重试）。
3. **没有断点续传**：重下一遍就是 `O_TRUNC` 从头写。半成品在失败时被 `unlink`，
   所以卷里不会留垃圾，但也**没有**"恢复上次的 3 MB"。
4. **没有"另存为"对话框**：文件名由服务器/URL 决定，用户不能改；也没有下载列表面板、
   没有"取消"按钮（只有关进程/断网让 core abort）。
5. **没有进度 UI 以外的视觉反馈**：没有提示音、没有通知气泡、没有任务栏图标变化。
6. **没有目录选择**：写死 `/home/vimtu/Downloads`（策略，不是配置）。
7. **上限是前端的 8 MiB 策略**（§4）：v6 卷内核能放 512 MiB，我们主动拒绝 >8 MiB。
8. **没有"下载中重绘频率"优化**：进度是**顺带**在每帧 Chrome 重绘里更新的，
   下载不额外触发重绘（`done` 前后会经由 `need_paint` 刷一帧）。

---

## 10. 自检命令

```powershell
# 前端编译（★ 不是 build64.sh，不碰内核）
& "C:\msys64\usr\bin\bash.exe" tools/browser_build_win.sh
#   -> [BROWSER] cc ok=22 fail=0
#   -> [BROWSER] link ok elf=2891360 PT_LOAD=5 span=2912440 base=0x100090000

# 接线自检
Select-String -Path user\browser\vimtu_table.c -Pattern "table.download"

# 验收（需要 build64/sysdisk.img 与 qemu）
py -3 -m py_compile tests/browserdl64_test.py
py -3 tests/browserdl64_test.py --keep
#   -> D1/D2/D3/D4/D5/D7 PASS，D8 UNVERIFIED -> 退出码 2（不是 0）
```

---

## 11. v0.13 修复记录：落盘失败 = 目录根本不存在（本轮）

**实机症状（本轮串口原文）**：

```
[DL] dir mkdir=/home/vimtu rc=-1
[DL] dir mkdir=/home/vimtu/Downloads rc=-1
[DL] open FAILED path=/home/vimtu/Downloads/dl.bin rc=-28
```

`[DL] start / progress / done` 一条都没有，文件也没落盘（`tests/browserdl64_test.py`
本轮 8 PASS / 7 FAIL / 1 UNVERIFIED）。

**取证（宿主侧读 `build64/sysdisk.img`，`base_lba = 32584`）**：

| 路径 | 结论 |
|---|---|
| `/` | 在，ino=0，uid=0 gid=0 mode=040755，inode CRC32 自洽 |
| `/home` | **MISSING** |
| `/home/vimtu` | **MISSING** |
| `/home/vimtu/Desktop` | **MISSING** |
| `/home/vimtu/Downloads` | **MISSING** |
| `/root`、`/root/Desktop` | **MISSING** |
| 超级块 | ver=6，total=52545，inon=2048，inosz=128，data_start=526 |

⇒ 浏览器（uid=1000）在 `/home`（root:0755）下建目录**必然 EPERM**；`/home/vimtu`
只在开机时由内核现建，首启时序上不可依赖。**这不是前端逻辑错，是卷里缺目录。**

**改法（三处，最小改动）**：

1. `tools/vpm_pack_win.py`：新增 `HOME_PRESET_DIRS` + `preset_home_dirs()` —— 建卷时把
   `/home`(root:0755)、`/home/vimtu`(1000:1000 0755)、`/home/vimtu/Downloads`
   (1000:1000 0755) 建好，**幂等**（已存在就跳过）；`finish()` 之后用**独立解析器**
   `verify_home_dirs()` 回读 uid/gid/mode，不一致直接退出码 1。
   该工具是 `build64.sh` 卷链的成员（vpm 装卷 + 商店装卷两处），**下次 `build64.sh`
   一跑就生效**（本轮按要求**没有**跑 `build64.sh`，也没有整卷重建 `build64/`）。
2. `user/browser/vimtu_download.c`：`create()` 用 `dl_ensure_dir()` 兜底；
   `dl_dir_state()` 用 `stat()` + `access(W_OK|X_OK)` 判"就绪/不在/不可写"，
   把 EEXIST（`dir exists`）与 EPERM（`dir not-writable`）**分开打点**，
   不可写就**当场返回 NULL**。`[DL]` 契约格式不变（只是新增两条 additive 行）。
3. `tests/browserdl64_test.py`：D4 前加"读卷路线自证"（见 §8）；
   D1 收紧为"`rc=0` 就绪 **且** 没有 `dir not-writable`"。

**没有动的东西**：`kernel/**`（两条 errno 压码只记录不改，见 §3）、
`third_party/**`、`user/browser/` 其它文件、`user/wm/**`、`build64.sh`、其它 `tests/*`。
