# HANDOVER vpm 工程一（原生包管理器）· 2026-12-01

> 基线：`VIMTUOS_VERSION="0.12.17"`（tag `8df76720`，未发新版）
> 上游：[HANDOVER_v01217_browser_ok.md](HANDOVER_v01217_browser_ok.md)（封存单）
> 任务来源：用户《自家和apt包管理器应用商店开发.txt》（工程一 vpm / 工程二商店 / 工程三 apt）
> 本单只记**这一轮真做成了什么、判据在哪、还差什么**。

---

## §1 家底盘点（工程的输入，已成文）

[`docs/盘点报告_vpkg_vpm_v0.12.17.md`](../盘点报告_vpkg_vpm_v0.12.17.md) 三问逐条给了 `文件:行号`：

1. **vpkg 有状态库**（`/var/lib/vpkg/installed.json` + 文件清单池），但**写库不原子**（`vs_io.c:160` 直接 `O_TRUNC`）、
   **读库把错当空**（`vs_pkg.c:293`）、**没有事务**（失败路径零 unlink）。
2. **.deb 解包能当底座**（ar + control.tar.{gz,xz,zst} + data.tar.*，三种解压器边界清晰），
   但**依赖只解一层、不认版本约束、不认 Conflicts/Provides、无拓扑排序、无 HTTP、无多源、8 个包封顶**。
3. **GUI 商店已不存在**（`user/store/store.c` 于 v0.12.13 删除 551 行），
   双击 `.deb` 拉起 `/bin/vpkg` 但**第三个参数是 0**（文件路径没传）→ 只打 usage 退出。
   附带发现：`tests/vpkg64_test.py` 因硬要求 `build64/store/store.elf` 已**整体 `return 2`**，一条断言跑不到。

---

## §2 工程一：vpm（本轮做成的东西）

### 2.1 新增文件

| 文件 | 行数量级 | 作用 |
|---|---|---|
| `user/vpm/vpm.h` | 440 | **唯一契约**：错误码、上限、三个真源格式（VPM1 包 / Packages 索引 / 状态库） |
| `user/vpm/vp_globals.c` | 144 | 全局表（全部 mmap，**指针不是数组**）、`vp_global_init`、`vp_err_name` |
| `user/vpm/vp_util.c` | 581 | 字符串/`vp_fmt`/**一次 write 的 vp_log**/sha256/crc32/vp_path/路径校验/池 |
| `user/vpm/vp_os_ring3.c` | 349 | ring3 I/O 后端（Linux 号段 + 自有 ABI 50/51/52；`rename(82)`、`rmdir(84)`） |
| `user/vpm/vp_os_host.c` | 377 | **宿主**后端（mingw，`MoveFileExA` 真原子替换）→ 同一份引擎源码可在 Windows 上测 |
| `user/vpm/vp_fmt.c` | 850 | VPM1 解析/校验/解包（逐文件写完**从盘上读回**比 sha256）+ `vp_gunzip` 转发 `vs_gunzip` |
| `user/vpm/vp_deb.c` | 497 | .deb（ar+tar，gz/无压缩；xz/zstd/bz2 与维护者脚本**如实拒绝**） |
| `user/vpm/vp_rel.c` | 959 | **dpkg 语义 vercmp** + 依赖闭包 + **Kahn 拓扑排序** + 冲突/反向依赖 |
| `user/vpm/vp_db.c` | 1056 | 状态库：**严格读**（不存在=空库 / 0 字节=CORRUPT）+ **原子写**（tmp→回读→替换，退化路径） |
| `user/vpm/vp_txn.c` | 1130 | 事务：journal 先落盘再动作 / 逆序回滚 / 崩溃恢复 |
| `user/vpm/vp_src.c` | 916 | 多源 `sources.list`（type=native/linux/windows）+ 索引拉取 + 合并（确定性 tie-break） |
| `user/vpm/vp_http.c` | 605 | ring3 HTTP/1.1（Content-Length + chunked + EOF 三态；https 如实 UNSUP） |
| `user/vpm/vpm.c` | 1042 | CLI 编排 + 注册表 + 进度 + 自检 + **任务文件模式** |
| `user/vpm/build_vpm.sh` / `vpm64.ld` | — | 双目标构建（ring3 clang / 宿主 gcc） |
| `tools/vpm_build.py` | 961 | `.vpm` 打包器 + **独立解析器**回读自检（117/117） |
| `tools/vpm_repo.py` | 674 | `Packages` 索引（.vpm 与 .deb 都能扫，确定性排序，97/97） |
| `tools/vpm_serve.py` | 154 | 本地 HTTP 服务器（QEMU 用 `10.0.2.2` 访问） |
| `tools/vpm_pack_win.py` | 250 | 装卷：`/bin/vpm` + `sources.list` + `/opt/vpm/repo` + `/var/lib/vpm/*`，**逐字节回读自检** |
| `tools/vpm_check_elf.py` | 101 | ELF 构建期硬断言（大映像窗口 / W^X / 尺寸） |
| `tools/vpm_shipped_spec.json` | — | 发行仓库 spec（三层链 libcore → libgreet → greet-app） |
| `tools/vpm_fixture_task.txt` | — | 实机验收任务（update/install/list/verify/remove 全链路） |
| `tests/vpm_host_test.py` | 521 | **宿主侧引擎验收**（秒级） |
| `tests/vpm64_test.py` | 263 | 实机验收（QEMU + HTTP + 零键盘） |

### 2.2 五条用户要求逐条落地

| 要求 | 落地 | 证据 |
|---|---|---|
| 自定义完整包格式 + 构建工具 | VPM1：64B 前导（magic/header_len/flags/file_count/crc32/**u64 payload_len**）+ control 文本 + 逐文件 `File: <sha256> <size> <mode> <path>` + gz payload | `vpm_build.py --self-test` **117/117**；头 dump 逐字段解释见 §5 |
| 完整依赖解析（远程索引 + 拓扑排序 + 自动装齐） | `vp_rel.c` 闭包 + Kahn（tie-break：名字字典序 / 版本最高 / 源序号小 / 下标小）；`vp_src.c` + `vp_http.c` 拉远程 | `resolve plan=3 order=libcore,libgreet,app`（两次逐字节相同） |
| 本地状态库 + list/remove（连带清文件） | `vp_db.c` + 反向依赖拒绝 + 空目录清理 + `/etc/apps.json` 条目删除 | `remove FAILED … reverse-deps` / `remove ok` / `apps.json` 条目增删 |
| 事务与回滚 | journal（`TXN/BEGIN/MKDIR/CREAT/BACKUP/APPEND/COMMIT`）先落盘再动作；失败逆序回滚；启动自动 recover | 装到第 3 个文件失败 → a1/a2 撤销、journal 清空、库不变 |
| 多源 sources.list（type=linux/windows/native） | `vp_src.c` 解析 + 合并；`type=native` 走 `.vpm`、`linux` 走 `.deb`、`windows` 走带 PE 载荷的包（peload） | `update ok sources=2`（file:// + http://） |

### 2.3 验收状态（**只报跑过的**）

```
py -3 tests/vpm_host_test.py         →  79/79 PASS   （本轮真跑，两次）
py -3 tools/vpm_build.py --self-test → 117/117 PASS
py -3 tools/vpm_repo.py  --self-test →  97/97 PASS
bash user/vpm/build_vpm.sh           → vpm.elf 144,448 B  PT_LOAD=4 memsz=134,840  W^X 通过
bash user/vpm/build_vpm.sh --host    → vpm.exe 编译通过
py -3 tools/vpm_pack_win.py …        → 6 个文件写进卷 + 逐字节回读一致（vpmvol.img 26,609,664 B）
```

宿主侧覆盖的判据（全部对着**真实二进制**断言，不是模拟）：
自检 / `file://` 索引 / 三层依赖链顺序 / 落盘字节（含 UTF-8）/ 状态库 3 条 + File 清单 6 条 /
apps.json 两条且行格式与内核一致 / **确定性（两次 plan 行完全相同）** / 版本约束不满足（`no candidate satisfies libcore >= 9.0`）/
成环（`dependency cycle: cycA -> cycB -> cycA`）/ Conflicts / **文件归属冲突**（`is owned by installed package 'libcore'`，且原文件未被覆盖）/
**事务回滚** / **崩溃恢复（手写 journal）** / verify 抓篡改 / 反向依赖拒绝 / 卸载连带清理 / **HTTP 源 update + 装齐三包**。

### 2.4 本轮抓到的真 Bug（都是"看起来对"的类型）

1. **清单区被覆写（数据损坏）**：`vp_pkg_open` 把清单写进调用方数组，装第 3 个包时覆盖了第 1 个包仍在引用的
   `g_files[0..n)` → 库落盘后 libcore 的 `File:` 行变成 **app 的文件**，而 `verify` 还会"全绿"（照着被污染的库比）。
   修法：包清单先写**独立暂存区**，装完再追加到 `g_files` 尾部（`g_files` 只增不改）。
2. **apps.json 缺引号**：`json_esc_put` 只转义不包围引号 → 写出 `{"name":Greeter,...}`，内核 app64 认字符串值，整行作废。
3. **`recover` 把"目录删不掉"当失败**：用 `unlink` 删目录两边都失败 → 一切正常的恢复也报红。修法：新增 `vp_rmdir`
   （ring3 `rmdir(84)` / host `_rmdir`），`vp_txn` 与卸载清理都改用它。
4. **`vp_read_file` 的 cap 语义**是"必须严格大于文件长度"（等于会返回 -2），`vp_src` 的超限文案据此改成 "at or above"。

---

## §3 未完成 / 下一轮必看

### 3.1 工程一还差
- **实机验收没跑**（`tests/vpm64_test.py` 已写好、`py_compile` 通过，但**本轮没执行**）。需要一次 `bash build64.sh`
  （25–35 min）让 `/bin/vpm` 进卷，然后 `py -3 tests/vpm64_test.py`。**这是 UNVERIFIED，不要当成已验。**
  - 已知风险点：`build64.sh` 里 vpm 装卷块放在浏览器 `fi` 之后、`payload_embed` 之前（`bash -n` 通过），
    但**整链没跑过**；`tests/vpm64_test.py` 里打开终端的路径（`meta_l` → `1`）照抄 vpkg64_test，未复测。
- `.deb` 的 xz/zstd 压缩由 vpm **如实拒绝**（提示用 `/bin/vpkg`）：`vp_deb.c` 只做 gz/无压缩。
  工程一要"一个二进制 ≤ 1 MiB"，xz 解码核进来就装不下。
- 索引签名（用户要求里提到"现有 mbedTLS 可做"）**没做**，`VP_E_SIG` 只是占位。

### 3.2 一处工具事故（必须记账）
`user/vpm/vpm.c` 曾被 PowerShell `Get-Content | Set-Content -Encoding UTF8` 往返一次，
在中文机上按 GBK 解码 → **注释里的中文被 '?' 替换**（不可逆）。已整文件重写修复（现为干净的 UTF-8），
但**教训**：**永远不要用 PowerShell 改仓库里的源码文件**（本项目的老坑，这次又中一次）。
以后只走编辑工具或 python 的 `open(..., encoding='utf-8', newline='\n')`。

### 3.3 一个**过期判据**（顺手纠正，供后续参考）
`user/store/build_store.sh:144` 的 `len(d) <= 96 * 1024` 是**旧装载器**时代的断言。
现在的内核按段、按 16 KiB 分块从文件偏移读进已映射页（`kernel/elf64.cpp:79-84`），
`.bss` 里没有整文件缓冲，**大小上限 = VFS 单文件 8 MiB**（`kernel/elf64.h:71-90`，拒绝点 `elf64.cpp:1040`）。
`tools/vpm_check_elf.py` 按真实上限写（自选 1 MiB 余量），并在注释里写清了依据。
**`build_store.sh` 那条断言没有改**（不在本轮范围），下次动 store 时应一并更正。

---

## §4 工程二 / 工程三（未开工，附现状）

- **工程二 商店 GUI**：`user/store/store.c` 已删，需**从零手搓**。可依赖的现成件：
  `/lib/wm.elf` 合成器 + `user/lib/wl.c`（已有 demo）、`user/lib/font64.h`、vpm 的 `--json` 输出与进度文件
  （`/var/lib/vpm/progress`，`phase= pct= name=`）。
  文件关联：`kernel/explorer64.cpp` 的 `kExpRoute` 表（`:1345`）+ `exp_open_item`（`:2670`），
  `exp_spawn64` **只支持一个 argv 参数**（`:1411`）→ "双击即装"必须改签名或加 `--open <path>`。
- **工程三 apt 底层**：①`fcntl`/`flock`（内核 syscall 层没有）；②`clone(CLONE_VM|CLONE_THREAD)` + futex + COW
  （前置清单见 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4）；③`dpkg` 的 preinst/postinst + pty。

---

## §5 三分钟核对（都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
py -3 tests\vpm_host_test.py                 # 79/79 PASS（约 10 s）
py -3 tools\vpm_build.py --self-test         # 117/117
py -3 tools\vpm_repo.py  --self-test         # 97/97
bash user/vpm/build_vpm.sh                   # vpm.elf 144,448 B + W^X/窗口断言
py -3 tools\vpm_check_elf.py build64\vpm\vpm.elf
# 实机（未跑过，需要完整构建）：
#   bash build64.sh ; py -3 tests\vpm64_test.py
```

`.vpm` 头 64 字节实测（`libgreet_1.0.0_vimtu64.vpm`，整包 819 B）：

```
0000  56 50 4d 36 34 00 00 00   VPM64\0\0\0        magic
0008  f2 02 00 00               header_len=754     = 64 + 690 control
000c  01 00 00 00               flags=1            bit0 = payload gzip
0010  03 00 00 00               file_count=3       = control 里 3 条 File:
0014  d6 2e 0b 9f               header_crc32       = zlib.crc32(control)
0018  2c 00 00 00 00 00 00 00   payload_len=44     解压后
0020  41 00 00 00               payload_stored=65  盘上（819 = 754 + 65）
0024  00 00 00 00               reserved
0028  00×24                     reserved
```
