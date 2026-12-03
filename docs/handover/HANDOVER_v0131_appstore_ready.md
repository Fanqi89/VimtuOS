# HANDOVER v0.13.1 · AppStore-READY（封存单）

> 用途：**上下文压缩前的封存单**。读完这一份就能直接开始「应用商店终极重构」，不必回看长历史。
> 版本：`VIMTUOS_VERSION="0.13.1"` · 已发版 · tag `v0.13.1` = `5e79781c`（annotated `49f706e3`）· Release `467312772`

---

## §0 三十秒核对现场

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
git log --oneline -3          # 87aabdca（HEAD，已推送）
git status --short            # 只剩两项**历史遗留**，见 §0.2
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'   # 0.13.1
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count   # 0
py -3 tests\appstore64_test.py        # 34/34（约 135 s）
py -3 tests\fhs64_test.py             # 94/94
```

### §0.1 产物（v0.13.1 实机）

| 文件 | 大小 |
|---|---|
| `build64/kernel64_os.bin` | 3,743,056 B |
| `build64/store/store.elf` | 98,464 B |
| `build64/store/vpkg.elf` | 80,112 B |
| `build64/vpm/vpm.elf` | 153,720 B |
| `vimtu64-64.iso` / `.img` | 98,555,904 / 47,780,864 B |

### §0.2 工作区状态（如实）

`git status --short` **只剩两项，都是历史遗留、不是本轮产生的**：

```
 D res/wallpapers/5.jpg          ← 早期就删掉的壁纸占位（一直没有提交这次删除）
?? Fonts/NotoSans-*.ttf (5 个)   ← 外部字体素材，一直没有纳入版本控制
?? Fonts/fms_metadata.xml
```

它们从 v0.11.x 就在了。**我没有擅自提交或删除**（`res/` 是资源占位、`Fonts/` 可能是你有意留在工作区的素材）。
除此之外**没有任何未提交的改动**：所有源码、文档、生成物都已 commit 并推送到远端（远端 main = `87aabdca`）。

> ★ 如果你想让工作区**绝对**干净：`git rm res/wallpapers/5.jpg` + 决定 `Fonts/` 是否入库（或加进 `.gitignore`）。
> 这是一句话的事，但需要你定，因为它改变仓库内容。

---

## §1 应用商店现状（重构的起点）

### 1.1 架构：三层，中间隔着一个「预 fork runner」

```
/bin/store（GUI，store_gui64.ld 大映像）
   │  写 cmd pipe（"list" / "update" / "install <pkg>" / "remove <pkg>"）
   ▼
runner（store 在**加载字库/映射画布之前**就 fork 出来的子进程）
   │  fork + exec（exec 前只 dup2 stdout 到 out pipe）
   ▼
/bin/vpm list|install|remove …（原生包管理器，ring3 静态 ELF64，153,720 B）
```

* **为什么必须先 fork runner**：`fork` 在映射了字库/画布之后会如实返回 `-ENOMEM`（地址空间不够）。
  所以 runner 在那些映射**之前**就 fork 出来 —— 这是 `st_vpm.c:6` 的原话，别改顺序。
* **vpm 一行都没改**：它的 stdout 直接就是 out pipe；runner 只在每条命令结束时写一行内部协议 `##ST-DONE <code>`。
* **进度也走管道**（v0.12.20 起）：runner 给每条 vpm 命令追加 `--machine-progress`，vpm 打 `##ST-PROG <phase> <pct> <name>`。
  ★ 商店**一次盘都不读**（v0.12.20 之前每 150 ms 读 `/var/lib/vpm/progress`，实测约 1/6 次 install 返回 `VP_E_IO`）。

### 1.2 代码规模（重构要看的地方）

| 文件 | 行数 | 职责 |
|---|---|---|
| `user/store/st_vpm.c` | 312 | **商店 ↔ vpm 唯一 IPC**（runner + 双管道 + 协议解析） |
| `user/store/st_ui.c` | 428 | 顶栏/侧栏/列表/状态栏绘制 + 脏矩形局部重绘 |
| `user/store/st_input.c` | 429 | 键盘（焦点迁移/光标/退格/中点插入/回车搜索/Esc）+ 命令下发 |
| `user/store/st_task.c` | 162 | 任务/命令生命周期（`##ST-DONE` 回调） |
| `user/store/st_model.c` | 107 | 包模型（state/cat 计数/find/sort） |
| `user/store/st_draw.c` | 158 | 文本/圆角/滚动条等绘制原语 |
| `user/store/st_json.c` | 87 | 极简 JSON（读 vpm 的 list 输出） |
| `user/store/store_main.c` | 193 | 主循环 + 帧节拍 |
| `user/store/vs_pkg.c` | **1644** | ★ **旧后端 vpkg 的包引擎**（还有 `vs_zstd.c` 882 / `vs_xz.c` 287 / `vs_gzip.c` 208） |

**★ 重构第一刀可以砍这里**：`st_vpm.c` 的文件头明确写着商店与 vpm 是**唯一** IPC，
而 `/bin/vpkg` + `vpkg.elf` + `vs_*.c`（~3000 行解压/包引擎）**仍然是活的**（`tools/store_pack_win.py:54` 还往卷里写 `/bin/vpkg`）。
先确认谁还在用 `vpkg`，能删就是**净减 80 KB + 3000 行**。

### 1.3 商店已经在按「三生态」分类（与 FHS 的 `/opt` 规划天然对齐）

商店侧栏的计数打点是：
```
[STORE] cats all=<n> installed=<n> upgradable=<n> native=<n> linux=<n> windows=<n>
```
即 **native（.vpm，自家）/ linux（.deb）/ windows（PE）** 三个生态已经进了数据模型。
这与 [docs/底层重构方案_v0131_fhs_users.md](../底层重构方案_v0131_fhs_users.md) §3.0 的三生态地盘
（`/opt/vimtu` · Linux FHS · `/opt/windows`）是同一套世界观 —— **重构时请继续保持这个分类轴**。

### 1.4 契约（改任何一层都要守）

* **投递方式**：商店不自己 exec vpm，只往 cmd pipe 写一行；结果只从 out pipe 读行。
* **done 协议**：`##ST-DONE <code>`（code=0 成功）。判据见 `[STORE] install done name=… code=… state=… progress=…`。
* **进度协议**：`##ST-PROG <phase> <pct> <name>`，phase ∈ `start/verify/extract/registry/db/done/rollback`。
* **vpm 退出码**：`VP_E_IO=11`（读写失败）、`VP_E_TXN=14`（残留 journal）等，见 `user/vpm/vpm.h:60-90`。
* ★ **`[STORE] install done` 的 `state` 不是猜的**：它装完立刻再拉一次 `list`，以 vpm 的库为准。

---

## §2 ★ 体积与装载约束（重构最容易撞墙的地方）

**别再信"96 KiB"**：那是**旧装载器的过期断言**。
* 现状：`store.elf` 走 `user/store/store_gui64.ld` 的**大映像基址**（4 GiB+576 KiB 起），
  因为 64 KiB 主程序装载区放不下 stb_truetype；
* **判据真源 = `tools/vpm_check_elf.py`**（`build_store.sh:105` 自己注明了这点）；
* 硬约束仍然是：静态 ELF64 / ET_EXEC / **没有一页同时 W & X** / 大表必须 mmap（老装载区只有 64 KiB）。

---

## §3 已知债务（重构时顺手清，或明确不做）

| # | 债务 | 证据/位置 |
|---|---|---|
| 1 | **`.deb` 只支持 gzip / 无压缩**（xz·zstd 的 `vs_*.c` 有代码但没接进 deb 路径） | `user/store/vs_pkg.c`、`vs_xz.c`、`vs_zstd.c` |
| 2 | **索引签名未做**（没有 GPG/minisign 等价物 → 仓库可被中间人替换） | `user/vpm/vp_src.c`、`tools/vpm_repo.py` |
| 3 | **dpkg 的 `preinst`/`postinst` 未执行**，也没有 pty | `user/vpm/vp_deb.c` |
| 4 | **`/bin/vpkg` 是旧后端残留**（~80 KB + 3000 行 vs_*.c 仍编进 store） | `tools/store_pack_win.py:54` |
| 5 | 商店无「已安装 → 卸载」的二次确认；无取消按钮 | `user/store/st_input.c` |
| 6 | `Content-Disposition` 等浏览器侧欠账与本任务无关，别混进来 | [HANDOVER_v0131_fhs_sha512.md](HANDOVER_v0131_fhs_sha512.md) §6 |

---

## §4 重构开工前必须知道的三件事（v0.13.1 刚换的地基）

1. **路径全走别名层**：`/opt/vpkg/` → `/var/vpkg/`、`/opt/vpm/` → `/var/lib/vpm/` 都在
   [`tools/vol_alias.py`](../../tools/vol_alias.py)（36 项，**唯一真源**）。
   改商店/包管理器的落点时：**加一条别名项就够了，不要改 `*_pack_win.py` 的字面落点**
   （B2 迁移 4 个目录就是这么做到"packer 一行都没改"的）。改完必须 `py -3 tools/gen_vol_alias.py` 重生成内核头。
2. **`/apps` 与 `/usr/share/applications` 是同一处**：商店装完包要注册桌面项时，写 `/apps/x.lnk`
   经别名落到 `/usr/share/applications/x.lnk`；而 `app64.cpp` 会在**开机**幂等播种 4 个种子 `.lnk`。
3. **账号体系已就位**：`/etc/passwd` `/etc/shadow`(`$6$`) `/etc/group` 是 `users.db` 的**只写镜像**（内核永不读）。
   若商店要显示「安装者」或做权限门（例如只有 root 能装系统级包），**读 `users.db` 的 API，别读 passwd**。

---

## §5 建议的开工顺序（我的看法，你可以推翻）

1. **先做"减法审计"**：`/bin/vpkg` 到底还有没有入口在用？能删就删（−80 KB 镜像、−3000 行代码、少一层概念）。
2. **把 IPC 契约定死成文档 + 一条测试**（现在是"代码即契约"）：`st_vpm.c` 的 4 个命令、2 个协议行、
   退出码映射 —— 写进 `docs/商店IPC协议.md`，再让 `appstore64_test` 的 R 项一一对应。
3. **再动 UI**：先做「取消/二次确认」这类**用户真会踩**的洞，再做视觉。
4. 最后才是 `.deb` 的 xz/zstd 与索引签名（这两件是"生态兼容"的硬指标，但可以独立成批）。

---

## §6 交接链路

本单是 v0.13.1 的封存单。要更深的细节时按这个顺序读：

```
本单（appstore-ready）
  └─ HANDOVER_v0131_fhs_sha512.md   ← v0.13.1 发版单（FHS / sha512 / 账号 / 分区扩容，含 §7 九条踩坑）
      ├─ HANDOVER_v0131_b2_fhs_dirs.md   ← 别名收口 + 9 个标准目录 + 4 个目录迁移
      ├─ HANDOVER_v0131_b1_fhs_links.md  ← 内核中间段链接 + 打包器 type=3
      └─ HANDOVER_v0130_browser_ux.md    ← 浏览器三件套（上一版）
底层方案：[docs/底层重构方案_v0131_fhs_users.md](../底层重构方案_v0131_fhs_users.md)（§3.0 三生态地盘）
```

**纪律（沿用，别丢）**：
* 版本号只有一个真源（`build64.sh:88`），标签只增不改，旧 Release 附件一字不动；
* 判据必须与被测目标解耦（串口自报不算数时要有**宿主侧独立回读**）；做不到就写 `UNVERIFIED`，不许"部分绿冒充全绿"；
* 一次只改一层，改完**整跑 `build64.sh`（11–18 min）+ 全量回归**；
* 多行编辑**用唯一 `old_string` 锚定**，别用行号（本轮踩了三次漂移）；
* 跑回归时**不要并行跑重负载任务**（会让 flake 冒充回归）。
