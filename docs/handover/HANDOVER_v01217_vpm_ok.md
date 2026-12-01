# HANDOVER v01217→v0.12.18：vpm 实机验收通过（工程一完成）· 下一战：手搓应用商店 GUI

> 版本：`VIMTUOS_VERSION="0.12.18"`（已发布：tag `2ba0476c` / Release `464313736`）
> 日期：2026-12-01
> 上游：[HANDOVER_vpm_engineering1.md](HANDOVER_vpm_engineering1.md)（工程一实现过程）、
> [HANDOVER_v01217_browser_ok.md](HANDOVER_v01217_browser_ok.md)（上一版封存单）
> 本单是**封存单**：只记"现在能做什么、下一步做什么、别踩什么坑"。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'     # 0.12.18
(Get-Item build64\kernel64_os.bin).Length                # 3,666,480
(Get-Item vimtu64-64.iso).Length                         # 98,260,992
(Get-Item vimtu64-64.img).Length                         # 47,487,488
(Get-Item build64\vpm\vpm.elf).Length                    # 148,736
git rev-parse v0.12.18                                   # 2ba0476c
py -3 tests\vpm_host_test.py                             # 79/79 PASS（约 10 s）
py -3 tests\vpm64_test.py                                # 14/14 PASS（约 5 min，需 QEMU）
py -3 tools\vpm_build.py --self-test                     # 117/117
py -3 tools\vpm_repo.py  --self-test                     # 97/97
```

发布产物（GitHub Release `464313736`）：

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,260,992 B | `61a7ac3bea016d842c3d9ab70c36ed60a92b1190341ea33b1bd2e9805d57e4ac` |
| `vimtu64-64.img` | 47,487,488 B | `d126d5d03c34903ca3eaed8aa6d40b26b767bc9256639c43e75e8d427e4ba437` |

（旧版 v0.12.17 的附件 id/size/digest/updated_at 与发布前快照**全等**，一字未动。）

---

## §1 本版做成了什么：vpm 实机 14/14

### 1.1 一条命令、一个文件、全链路

```
run /bin/vpm          ← 实机只敲这 12 个字符
```

无参数时 vpm 逐行执行 `/etc/vpm/task`（`tools/vpm_fixture_task.txt` 被装进夹具卷）。
**这是本轮最重要的方法学成果**：整条验收链路写在文件里，看得见、可复查、不依赖敲得准
（v0.12.17 的教训：1 fps 界面下同一条 21 字符命令实测 0/21、7/21、14/21、21/21 四种结果）。

### 1.2 实机判据（tests/vpm64_test.py，14/14）

```
R1  启动并进入桌面
R2  [VPM] task start path=/etc/vpm/task bytes=1339
R2b task 行被执行（task done 出现）
R3  [VPM] update ok sources=2 packages=3          ← file:// + http:// 两个源都拉到
R4  [VPM] http get url=http://10.0.2.2:8765/native/Packages code=200 bytes=1372
R5  [VPM] resolve plan=3 order=libcore,libgreet,greet-app   ← 依赖在前
R6  install ok ×3 + [VPM] install all ok plan=3
R7  [VPM] install file path=/bin/greet-app size=… mode=493
R7b [VPM] verify done files=6 bad=0
R8  [VPM] remove FAILED name=libcore reason=reverse-deps required by libgreet: libcore (>= 1.0); required by greet-app: libcore
R9  [VPM] remove ok ×3
R9b [VPM] list ok available=3 installed=0
R10 [VPM] task done lines=36 ok=8 fail=0 expect_fail=1
R11 无 PANIC / 无 TRIPLE FAULT
```

### 1.3 宿主侧引擎验收（tests/vpm_host_test.py，79/79）

同一份 `.c` 编成两个目标（ring3 clang / 宿主 mingw，只换 I/O 后端），宿主侧把**逻辑**钉死：
三层依赖链顺序、**确定性**（同索引解两次 `resolve plan=` 行逐字节相同）、版本约束不满足、
成环、Conflicts、**文件归属冲突**（且原文件未被覆盖）、**事务回滚**（装到第 3 个文件失败 → 前两个撤销、
journal 清空、库不变）、**崩溃恢复**（手写 journal → `vpm recover` 全撤）、verify 抓篡改、
卸载连带清理、**HTTP 源 update + 装齐三包**。

---

## §2 下一轮最高优先级：**手搓应用商店 GUI**（工程二）

### 2.1 为什么是它

vpm 已经能装了，但**用户点不到**：`user/store/store.c` 在 v0.12.13 被整删（551 行），
`/bin/store` 不在卷里，双击 `.deb` 拉起 `/bin/vpkg` 且**路径参数传的是 0**（只打 usage）。

### 2.2 现成的地基（别重写）

| 需要的东西 | 已经有了 | 位置 |
|---|---|---|
| 窗口合成器 | `/lib/wm.elf`（ring3 合成器，客户端 fork 它） | `user/wm/wm.c`、`user/lib/wl.c`、`user/lib/wl.h` |
| 字体/图标 | 内核是唯一字形来源（ABI 34）；`user/lib/font64.h` | `kernel/font.cpp` |
| **包列表数据** | `vpm list --json` / `vpm search <kw> --json` | `user/vpm/vpm.c` 的 `cmd_list/cmd_search` |
| **安装进度** | `/var/lib/vpm/progress`（`phase= pct= name=`），`vp_progress_read()` 已实现 | `user/vpm/vpm.c` |
| 示例 GUI 程序 | `user/store/demo_gui.c`（走 wl + shm surface 的最小骨架） | 直接抄它的启动流程 |
| 验收夹具 | `tools/vpm_pack_win.py --writable-roots` 已把 `/bin /usr/share /etc /var/lib/vpm` 预建成 0777 | — |

### 2.3 设计要点（按本项目踩过的坑）

1. **UI 与引擎分离**：GUI **不 link** vpm 的引擎（否则二进制体积和依赖都会失控），
   而是 `fork/exec /bin/vpm install <name>` 子进程，再**轮询 `/var/lib/vpm/progress`** 驱动进度条。
   进度文件是原子覆盖的 200 字节文本，天然跨进程。
2. **局部重绘**：滚动/拖动只重画受影响的行区间（本项目 GUI 是静态链接 + CPU 渲染，
   全屏重画在 960×600 上会掉帧）。列表行高固定、只算可见窗口内的行。
3. **分类侧边栏**：从 `Packages` 的 `Section:` 字段派生，不要写死一组分类。
4. **双击拦截**：`kernel/explorer64.cpp` 的 `kExpRoute`（`:1345`）+ `exp_open_item`（`:2670`）；
   `exp_route_spawn64("deb", …)` 现在**第三参数是 0**（`:2686`），必须改成把**文件路径**传进去，
   且 `exp_spawn64`（`:1411`）只支持**一个** argv 参数 → 要么扩签名，要么约定 `--open <path>`。
5. **`.exe` 绝不能经过商店**：保持现状（`:2677` → `/bin/peload`）是**正确**的，别"统一路由"。

### 2.4 验收判据（先写判据再写码）

- `run /bin/store` → `[STORE] ver=… pid=…` + `[STORE] repo packages=3 installed=…`（数据来自 vpm --json）
- 点"安装" → `[STORE] install name=greet-app pid=…` + 进度从 0 走到 100（pct 单调不减，且**至少出现 3 个不同 pct**）
- 装完列表状态翻转 `state=available -> installed`，且**不重启**就看得见
- 卸载后回翻，且 `/etc/apps.json` 条目被删
- 像素判据：列表行高亮块 / 进度条填充像素数（参考 `docs/handover/HANDOVER_v01228_ui_visual.md` 的做法）
- **局部重绘**：连续滚动 10 行，`[WL64] blit` 的 dst 高度应 < 全窗口高度（否则就是全屏重画）

---

## §3 已知边界 / 未做（如实）

- **`.deb`**：vpm 只支持 **gz / 无压缩**；xz/zstd/bz2 与维护者脚本**明确拒绝**（提示用 `/bin/vpkg`）。
  xz 解码核进不来：vpm 二进制要控制在 1 MiB 内（现 148,736 B）。
- **索引签名未做**：`VP_E_SIG` 只是占位（用户要求里提到"现有 mbedTLS 可做"，本轮没做）。
- **工程三（apt 底层）未开工**：`fcntl`/`flock` 内核没有；`clone(CLONE_VM|CLONE_THREAD)` + futex + COW
  的前置清单见 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4；`dpkg` 的 preinst/postinst + pty 未做。
- **`tests/vpkg64_test.py` 仍然是坏的**（v0.12.13 起硬要求 `build64/store/store.elf`，文件已不产出 → 整体 `return 2`）。
  等商店 GUI 回来时应顺手重写它（或直接以 `tests/vpm64_test.py` 为准并删除旧测试）。
- **`user/store/build_store.sh:144` 的 `≤96 KiB` 断言是过期判据**（旧装载器时代）；
  现在的内核按 16 KiB 分块按段读，真实上限是 VFS 单文件 8 MiB。`tools/vpm_check_elf.py` 已按真实上限写，
  但 `build_store.sh` 那条**没改**（不在本轮范围）。
- 真机 `[FB64]` 两行仍 UNVERIFIED（历史遗留）；IDE 装载 2 s 未达成。

---

## §4 踩坑清单（下一轮开工前务必看）

1. **本内核 `mkdir(83)` 对"已存在的目录"返回 `-2`（-ENOENT），不是 `-EEXIST`**。
   所有 `mkdir -p` 都不能只认 `-EEXIST` —— 判据要写成"报错但 `vp_isdir()` 为真就算过"。
   本轮 `txn begin` / `db save` 就是被这条卡死的（`txn mkdir state=failed path=/var rc=-2`）。
2. **`for (...; rc == VP_OK; ...)` 之前必须初始化 rc** —— 垃圾值会让整个循环静默不执行，
   日志上表现为"命令打了 usage/直接跳过，一条 start 都没有"。本轮 `remove` 整条被跳过就是这个。
3. **`/etc/apps.json` 的属主/模式**：内核启动时若文件不存在会自己种一份（root:0644），
   之后 uid=1000 的会话**写不进去**（P4 真拦截，`rc=-13`）。夹具要预建 **0 字节 0666**。
4. **绝不要把 PowerShell `Get-Content | Set-Content` 用在源码上**：中文机按 GBK 解码会把注释里的中文
   不可逆地变成 `?`（本轮 `vpm.c` 中过一次，最后整文件重写才干净）。要用就用编辑工具或
   python 的 `open(..., encoding="utf-8", newline="\n")`。
5. **`vp_fmt` 不支持 `%o`**（实机日志打出来是 `mode=0o` 后面什么都没有）；用 `%d`。
6. **实机验收的落地方式**：能写进文件的东西就写进文件（`/etc/vpm/task`），键盘只敲最短的一条命令。
7. **QEMU 需要显式网卡**：`-netdev user,id=n0 -device e1000,netdev=n0`，否则 vpm 的 HTTP 源拿不到索引。
8. `tests/qemuhelp.py` 的 `free_port / Monitor / wait_desktop / read_log / wait_mark` 是**已验证**的工具，
   新测试直接 `import qemuhelp as qh`，不要自己拼 telnet monitor（本轮踩过：ConnectionRefused）。

---

## §5 收尾状态

- `Get-Process qemu-system-x86_64` = **0**
- `git status --short`：只剩历史遗留 `D res/wallpapers/5.jpg` + `Fonts/*`（故意不提交）
- 本轮新增文件全部入库；工作区干净。
