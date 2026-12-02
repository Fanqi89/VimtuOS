# HANDOVER v0.13.1 B1：内核中间段软链接展开 + 宿主打包器 type=3 支持 + 4 条 FHS 基础链接

> 版本：`VIMTUOS_VERSION="0.13.0"`（**本批不升号**，攒到 v0.13.1 一起发）
> 上游：[HANDOVER_v0130_browser_ux.md](HANDOVER_v0130_browser_ux.md)（浏览器三件套，已发版）
> 方案：[docs/底层重构方案_v0131_fhs_users.md](../底层重构方案_v0131_fhs_users.md)（含 §3.0 三生态地盘）
> 本单 = **B1 批（最保守起步批）**：只补"能安全放软链接"的能力 + 4 条基础链接，**不动任何现有目录**。

---

## §0 三分钟核对

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'    # 仍是 0.13.0（本批不升号）
py -3 tests\fhs64_test.py                                # 36 PASS / 0 FAIL（含反向控制，2 次启动，约 1 分钟）
Select-String $env:PI_SCRATCH_DIR\build_v0131_b1b.log -Pattern '\[FHS\] links'  # [FHS] links n=4 ok=4
git log --oneline -3
```

---

## §1 本批做成了什么

### 1.1 四处能力（方案 §3.4 的 C1–C4，全部落地）

| # | 位置 | 改动 |
|---|---|---|
| **C1** | `kernel/vfs64.cpp` `path_resolve_raw()`（`:3717-3778`） | **路径中间段**的软链接现在会展开：`!at_end` 时读 inode，是 `TYPE_LINK` 就取目标（`size<=511` + `VFS_I_D0` 块）、绝对目标整条替换前缀、相对目标用"本段之前的路径前缀 + 目标 + 尾巴"拼回，然后**重启解析**；展开次数 > 8 → `-VFS64_ELOOP` |
| **C2** | `kernel/vfs64.h:321` + `kernel/syscall64.cpp:318-321,334` | 新增 `VFS64_ELOOP 40`；`LX64_ELOOP = 40` 进**对外承诺的错误码表**（`static_assert` 钉住）。本文件的"负错误码 = -errno 同一口径"会把 `-40` 直接透传给用户态，所以只补常量与断言、不改任何派发 |
| **C3** | `tools/make_shellvol.py:116,408-431` | `S_IFLNK = 0o120000` + `Volume.symlink(name, target, parent, uid, gid)`：目标 1..511 B（单块上限，超了 `ValueError`）、写进 `direct[0]` 那一个块、`_mk_inode(ino, 3, len(tb), {"direct":[blk]}, …, S_IFLNK|0o777, KIND_TEXT, name)` |
| **C4** | `tools/tcc_pack_win.py:63-67,245-311,333-361,373-392,474-499` | ★ 这是**本批最关键的一条**：`_rec_name()` 此前只认 `type∈{1,2}`，会把 link 当垃圾槽丢弃（构建链 10+ 个 packer 串联，任何一步都会让 link 静默蒸发）。现在放行 3；另加 `rec_link_target()`（独立回读目标）、`VolumeEdit.symlink()`、以及 `mkdirs()` 的**撞名保护**（同名 type=1/3 一律 `RuntimeError`，宁可构建失败也不静默造出重名 inode 把 link 遮住） |

配套：`tools/fhs_links_win.py`（新，273 行）—— 从 MBR 分区表定位卷（**不写死 32584**）、幂等打 4 条链接、**独立回读自证**、`used/total` 用量、`/usr/sbin` 缺失只 WARN。

### 1.2 四条基础链接（B1 的全部产出）

```
/bin    -> /usr/bin     (inode 591, size=8)
/sbin   -> /usr/sbin    (inode 592, size=9)   ← /usr/sbin 还不存在（B2 建），打 link 不要求目标存在
/lib    -> /usr/lib     (inode 593, size=8)
/lib64  -> /usr/lib     (inode 594, size=8)
```

**位置纪律**：`build64.sh:1865-1876` 把 `fhs_links_win.py` 放在**所有 `_pack_win.py` 之后、`payload_embed_win.py` 之前**。
理由：卷没有 dirent 表（目录 = "parent 相同的 inode 线性扫描"），先建 link 再让某个 packer `mkdirs("/bin")` 会直接撞名保护失败。
`payload_embed` 在它之后，所以卷（含 4 条 link）被原样搬进 `system.img` —— 打出来的 **ISO/IMG 里也带着这 4 条链接**（测试第 ① 项两条都验）。

### 1.3 ★ 三条兜底的现状（**必须记住，否则会误判**）

`path_resolve()` 的顺序是「**先查别名表 → 再解析路径（含 link）→ 结构性失败才回退原路径**」。
`kPathAlias` 里有 `/bin/` 和 `/lib/` 的**前缀项**，而对**裸 `/bin`** 也做同样改写。所以：

| 路径 | 运行时会怎样 |
|---|---|
| `/bin` `/lib` | **被别名改写**成 `/usr/bin` `/usr/lib` → `stat` 看到的是真目录，`readlink` 拿不到 link。这两条 link 目前是"**地表 / 给外部工具 / 撤别名之后**"用的 |
| `/sbin` `/lib64` | **不在别名表里** → 它们才是运行时真的走 `path_resolve_raw` 中间段展开的路径 |
| `/bin/vpm` | 走别名（第 1 层），`aliasstat=1` 证明它没被 link 能力破坏 |

→ **这正是 B1 验收用 `/lib64` 取证的原因**（不是随便挑的）。等 B3/B5 撤掉别名前缀项，这 4 条 link 才全部变成运行时路径。

---

## §2 验收（实机串口 + 宿主侧独立回读 + 反向控制）

`tests/fhs64_test.py` **36 PASS / 0 FAIL / 0 UNVERIFIED**（约 1 分钟，2 次启动）。

| 证据链 | 判据 | 结果 |
|---|---|---|
| ① 宿主侧（**自写独立解析器**，不 import 任何写方） | `sysdisk.img` 与 `system.img` 的根目录下各有 4 条 `type=3`，target 逐字节 `/usr/bin` `/usr/sbin` `/usr/lib` `/usr/lib`，`size==len(target)`，`mode & 0o170000 == 0o120000`，无重名 inode | **20/20 PASS** |
| ② 客户机串口 | `[FHS] selftest link=/lib64 target=/usr/lib readlink=1 midstat=1 aliasstat=1 ok=1`<br>`[VFS64] link follow seg=lib64 depth=1 target=/usr/lib ok=1`<br>无 PANIC、无 ELOOP | **11/11 PASS** |
| ③ **反向控制** | 把副本卷里 `/lib64` 的 inode `type` 改成 0（等于删掉）后再跑：<br>`[FHS] selftest link=/lib64 target=- readlink=0 midstat=0 aliasstat=1 ok=0` | **5/5 PASS**（判据不是恒真） |

③ 的意义：如果判据恒真，"删掉链接"也会 PASS —— 那就等于没验。现在**只在有链接时 ok=1、删掉后 ok=0**，
同时 `aliasstat` 仍为 1 证明"删除只影响那一条、别名兜底照旧"。

构建侧证据（`build_v0131_b1b.log`）：
```
==> FHS 基础软链接（v0.13.1 B1：/bin /sbin /lib /lib64）
[FHS] disk=build64/sysdisk.img vol-lba=32584 (mbr entry 1) vol-sectors=52545 inodes=2048
[FHS] NEW  /bin -> /usr/bin (inode 591)   … 4 条
[FHS] wrote build64/sysdisk.img（+0 B）NEW 4 / SKIP 0
[FHS] link path=/bin target=/usr/bin type=3 size=8 ok=1   … 4 条 ok=1
[FHS] links n=4 ok=4
[FHS] inodes used=595/2048
[FHS] note /sbin -> /usr/sbin but /usr/sbin missing (B2 will create)
```

产物：`kernel64_os.bin` **3,724,944 B**（+4,320：多了自检与展开逻辑）、`sysdisk.img` / `system.img` **43,586,048 B**（**+0**，4 条 link 吃预留 slack）、ISO 98,555,904 B / IMG 47,780,864 B。

---

### 2.1 全量回归：13 套（结论 = 全绿，但有两次 flake 必须如实记录）

| 套件 | 本轮结果 | 备注 |
|---|---|---|
| `fhs64_test`（新） | **36/36 PASS** | 含反向控制 |
| `version64_test` | **8/8 PASS** | |
| `vpm_host_test` | **79/79 PASS** | |
| `vpm64_test` | **14/14 PASS** | |
| `flock64_test` | 首跑 **17/18** → 单跑 **18/18 PASS** | ★ flake，见下 |
| `appstore64_test` | **34/34 PASS** | |
| `mt64_test` | **24/24 PASS** | |
| `viewer64_test` | 首跑 **128 checks/107 ok（853 s）** → 单跑 **137/137 PASS（400 s）** | ★ flake，见下 |
| `browsertab64_test` | **19/19 PASS** | |
| `browserkbd64_test` | **29 PASS / 0 FAIL / 1 SKIP**（30） | |
| `browserdl64_test` | **15 PASS / 0 FAIL / 1 UNVERIFIED**（16，D8 未实现） | |
| `browserflex64_test --url bing` | 回归里 ENV（网络）→ 单跑 **[RESULT] OK** | 页面是精简版（`boxes=29 flex=0`），**不是排版回归**（引擎未改） |

**合计**：12 套全绿 + `browserflex` 取证成功；首跑的两处红与一处 ENV 经单跑全部转绿。

★ **如实记录两次 flake（判据一个字都没放宽）**：

1. **`flock64` R5**：首跑 `parent unlock @2827 < child ok @2825` —— 判据是**串口行号先后**（父先放锁、子后成功），
   两个进程并发写串口，差 2 行就翻。单跑得到 `parent unlock @2823 < child ok @2826` → PASS。
   **这是判据本身的时序脆性**（不是锁坏了：`[LOCKPROBE] done pass=6 fail=0` 两跑都是 6/6）。
   下一轮可考虑把 R5 改成"比较时间戳或父进程显式等待子进程状态"，而不是比串口行号。
2. **`viewer64`**：首跑 **853 s / 128 checks / 107 ok**，失败从 `.bin -> route=binary` 起连锁（跟 v0.13.0 那次同一形状）。
   单跑（空闲）**400 s / 137/137 PASS** —— 而且比 v0.13.0 空闲时的 438 s **还快**，
   所以**没有性能回归**（这点必须说明：否则会误判"中间段多一次 inode_load 拖慢了 VFS"）。
   连续跑 9 套后的宿主状态（页缓存/内存压力）会让它的多个 timeout 叠加 → 853 s 里有大量是干等。

**下一轮建议**：回归脚本把 `viewer64` 放前面跑，或每套之间加 20 s 冷却。

---
## §3 已知边界（如实）

1. **`/bin` 与 `/lib` 的 link 目前"看得见但走不到"**：别名表先命中（见 §1.3）。功能上没问题（别名等价），但
   `readlink /bin` 拿不到东西。撤销别名前缀项是 B3/B5 的事，**B1 刻意不撤**（那是三层兜底的第 1 层）。
2. **`/usr/sbin` 还不存在**：`/sbin -> /usr/sbin` 是**悬空链接**。B1 刻意不建目录（"绝不动现有目录结构"），
   `fhs_links_win.py` 会打 WARN。所以 `/sbin/xxx` 现在一定失败 —— 这是**预期行为**，不是 bug。
3. **相对目标的中间段链接 + 路径含 `..` 时不展开**（返回 -1 并打 `[VFS64] path dotdot link unsupported`）：
   因为"路径前缀"在含 `..` 时不等于 link 所在目录的真实路径，而 VFS 没有 inode→路径的反查函数。
   **有意的最小实现**（我们的链接全是绝对路径），要支持得先做路径反查（成本远大于收益）。
4. **权限检查顺序变了**：中间段展开会"重启解析"，于是从根重新过一遍每级目录的 `x` 位。只会**多查不会少查**，
   但同一个失败场景的 errno 可能从 `ENOENT` 变成 `EACCES`。若有判据钉死 errno，需要核对（本轮 12 套回归覆盖了）。
5. **每中间段多一次 `inode_load`**（走 inode 窗口缓存，命中是 RAM 拷贝）。只在真的遇到 link 段时发生。
6. **inode 的 uid/gid 是 u16**（`vfs64.h:296-297`）→ 上限 65535。B7 做 gid 时别想扩成 32 位。
7. **仍然没有硬链接**（`link(86)` 直接 `-EPERM`）：卷没有 dirent 表，一个 inode 只能有一个名字。
8. **本批不升版本号**（仍 0.13.0）。

---

## §4 踩坑清单（都是本轮真踩的）

1. ★ **行号式编辑连踩两次错位**：我给 `tests/fhs64_test.py` 打 `PUT 60.=60` / `PUT 208.=208` / `PUT 91.=92`，
   结果把常量插进了 `import` 区、把 `parent = …` 插到了 `def` 那一行、把 `ok = ok and bool(cond)` 换成了 WANT 字典。
   **教训**：一个文件改 3 处以上就**整文件重写**，别用行号。重写两次才干净。
2. ★ **裸名 vs 路径**：inode 里存的名字是 `bin`，不是 `/bin`。第一版测试用 `lm.get("/bin")` → 11 条假 FAIL；
   `kill_link(img, "/lib64")` 永远匹配不到 → 反向控制"启动失败"。**凡是拿名字查表，先确认它有没有前导斜杠。**
3. ★ **撞名判据要按 `(parent, name)`**：按裸名分组会把 `/var/lib`、`/usr/lib` 判成"重名 inode"（2 条假 FAIL）。
   卷没有 dirent 表，唯一性的正确口径只有 `(parent, name)`。
4. ★ **自检放在"卷挂载之前"= 白写**：第一版把 `fhs64_selftest64()` 放在 ring3 demo 之后，结果那三次 demo 读的是
   **构建期原始区字节**（不是卷），自检只打 `[FHS] selftest skipped (no system volume)`，判据永远 FAIL 却看不出原因。
   正确位置：`vfs64_mount_system64()` 成功之后的 `if (mounted)` 分支（`kernel64.cpp:1304` 附近）。
5. **`fhs_links_win.py` 不能读 MBR 项 0**：项 0 是内核引导区（type 0xEF、LBA 65），VimtuFS2 卷在**项 1**（LBA 32584）。
   改成"按表内顺序取第一个 magic 为 `VIMTUFS2` 的项"，仍然不写死 LBA、仍然强制校验 magic。
6. **`alias_vol_path("/bin")` → `/usr/bin`**：写方如果直接用它会"在真目录 `/usr/bin` 上建链接"。`VolumeEdit.symlink`
   加了 `no_alias` 开关，FHS 工具传 `True`。
7. **`_vol_file_map()` 不能改成二元组**：`tests/install_flow_test.py:355-366` 把它当 dict 用（`set`/`[]`/`.get`）。
   link 清单因此落成并列的 `_vol_link_map()`。
8. `clang++` 不在默认 PATH：`export PATH="/c/msys64/mingw64/bin:$PATH"` 才跑得通语法预检。

---

## §5 收尾状态

**未发版**（本批不升号）。改动文件：

| 文件 | 改动 |
|---|---|
| `kernel/vfs64.cpp` | +103（中间段展开 + 两个打点函数） |
| `kernel/vfs64.h` | +1（`VFS64_ELOOP`） |
| `kernel/syscall64.cpp` | +6（`LX64_ELOOP` + 断言） |
| `kernel/kernel64.cpp` | +48（`fhs64_selftest64()` + 挂载后调用） |
| `tools/make_shellvol.py` | +89（`S_IFLNK` + `symlink()` + link 清单） |
| `tools/tcc_pack_win.py` | +114（放行 type=3 + 撞名保护 + `symlink()`） |
| `tools/fhs_links_win.py` | 新，273 行 |
| `tests/fhs64_test.py` | 新，约 330 行 |
| `build64.sh` | +12（接入 fhs_links，位置有纪律注释） |
| `docs/底层重构方案_v0131_fhs_users.md` | §3.0 三生态地盘 + §4.3 sha512crypt 裁决 + §8 批次重排 |

---

## §6 下一批（B2）清单

1. 建 `/usr/sbin`、`/usr/local/{bin,lib,share}`、`/var/{log,cache,tmp}`（`/sbin` 的悬空链接就通了）。
2. `/mpy` `/pexcorpus` `/Pictures` `/opt/vpm/repo` 迁移到 `/usr/share/vimtu/*` 与 `/var/lib/vpm/repo`，
   原路径放 link；`vp_src.c:156-157` 的内置默认源与 `sources.conf` 同步改。
3. 别名表**改成单一常量源**（现在 `vfs64.cpp:3480` 与 `tcc_pack_win.py:142` 两处手工同步 —— 迟早漂移）。
4. 每迁移一项加一条 `[FHS] dir=<x> real=<new> link=<old> ok=1` 打点，并扩 `fhs64_test.py`。
5. 可选：给 `path_resolve_raw` 加"相对目标 + `..`"的支持（需要 inode→路径反查，评估后再定）。
