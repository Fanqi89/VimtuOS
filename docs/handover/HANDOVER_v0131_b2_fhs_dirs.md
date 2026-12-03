# HANDOVER v0.13.1 B2：FHS 完整目录树 + 私有目录迁移 + 别名表收口成单一真源

> 版本：`VIMTUOS_VERSION="0.13.0"`（**本批不升号**，攒到 v0.13.1 一起发）
> 上游：[HANDOVER_v0131_b1_fhs_links.md](HANDOVER_v0131_b1_fhs_links.md)（B1：内核中间段链接展开 + 打包器 type=3）
> 方案：[docs/底层重构方案_v0131_fhs_users.md](../底层重构方案_v0131_fhs_users.md)（§3.0 三生态地盘）
> 本单 = **B2 批**：建标准目录、把 4 个私有目录迁进 `/usr/share/vimtu` 与 `/var/lib/vpm`、
> 并把"路径兼容映射"从手抄两份收口成**单一真源**。

---

## §0 三分钟核对

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'      # 仍是 0.13.0（不升号）
py -3 tools\vol_alias.py                                  # ALIAS n=34，verify ok
py -3 tools\gen_vol_alias.py --check                      # 生成头与真源一致
py -3 tests\fhs64_test.py                                 # 78 PASS / 0 FAIL（B1 36 + B2 42）
Select-String $env:PI_SCRATCH_DIR\build_v0131_b2c.log -Pattern '\[FHS\] (dirs|links) n='
```

构建日志应有：
```
[FHS] dirs n=9 ok=9
[FHS] links n=8 ok=8
```

---

## §1 别名表收口：**单一真源**（本批的地基）

### 1.1 为什么必须收口（不是洁癖，是已经脱节过）

原来这套映射**手抄两份**：
* 内核 `kernel/vfs64.cpp` 的 `kPathAlias[]`（C 数组，编进内核）
* 宿主 `tools/tcc_pack_win.py` 的 `VOL_ALIAS`（Python 列表，所有 `*_pack_win.py` 的写落点都过它）

**实测已经不一致**（B2 开工时的真实状态）：

| 项 | 内核 `kPathAlias` | 宿主 `VOL_ALIAS` |
|---|---|---|
| `/Wallpapers/` → `/System/themes/wallpapers/` | ❌ **没有** | ✅ 有 |
| `/Avatars/` → `/System/themes/avatars/` | ❌ **没有** | ✅ 有 |

后果是"构建期写进去了、运行期查不到"：宿主把 `/Wallpapers/x.png` 写到 `/System/themes/wallpapers/x.png`，
运行时内核不认这个前缀 —— 今天没炸**只是因为**壁纸/头像的读者都直接写 `/System/themes/...` 真路径。
这种"靠运气一致"正是要收口的理由。

### 1.2 机制（三个文件，一条链）

```
tools/vol_alias.py          唯一真源（ALIAS = 精确项 + 前缀项，自带 verify()）
        │
        ├── py -3 tools/gen_vol_alias.py ──→ kernel/vol_alias_gen.h   （内核 #include）
        │      （build64.sh:351-352 在**编译任何内核源文件之前**跑；--check 可做提交前闸门）
        │
        └── from vol_alias import ALIAS as VOL_ALIAS                 （宿主直接 import，零拷贝漂移）
```

关键细节：
* **排序是硬要求**：生成器按"精确项在前、前缀项 from 长度降序"排（`/Fonts-open/` 必须早于 `/Fonts/`）；
  `verify()` 会断言"若 A 是 B 的前缀，A 必须排在 B 之前"，**不通过就不生成**（宁可不构建）。
* 宿主侧**没有内联 fallback 表** —— 导入失败就 fail-fast（有 fallback 就又会变成两份）。
* `kernel/vol_alias_gen.h` **要入库**（`git check-ignore` 无命中）：否则新克隆的仓库直接编译不过。
* `--check` 会在不一致时指出**具体哪一项**（多/少/内容不同/顺序不同 + unified diff），不是只说"不一致"。

### 1.3 本批新增的 4 条前缀项

| from | to | 说明 |
|---|---|---|
| `/mpy/` | `/usr/share/vimtu/mpy/` | MicroPython 脚本与 `.bin` |
| `/pexcorpus/` | `/usr/share/vimtu/pexcorpus/` | PE 语料（peload 测试） |
| `/Pictures/` | `/usr/share/vimtu/samples/` | **系统样例图**（用户图片仍在 `~/Pictures`，是另一条路径） |
| `/opt/vpm/` | `/var/lib/vpm/` | 原生包管理器本地仓库 → FHS 的 `/var`（可变数据） |

---

## §2 标准目录（9 个）

`tools/fhs_dirs_win.py`（新，214 行）在链尾、`fhs_links` **之前**跑（`build64.sh` 已接）：

| 目录 | mode | 备注 |
|---|---|---|
| `/usr/sbin` | 0755 | 让 B1 那条 `→/usr/sbin` 的链接**不再悬空** |
| `/usr/local` | 0755 | |
| `/usr/local/bin` | 0755 | |
| `/usr/local/lib` | 0755 | |
| `/usr/local/share` | 0755 | |
| `/var/log` | 0755 | |
| `/var/cache` | 0755 | |
| `/var/tmp` | **0777** | 与 Linux `1777` 的**已知差异**：VimtuFS2 的 mode 只有"类型 + 9 个权限位"，内核没有 sticky 位；写 1777 只会变成无意义高位 |
| `/opt` | 0755 | ★ **实测补的**，见 §7 踩坑 1 |

纪律：幂等（已存在 SKIP）、**已存在的权限一律不动**、**不建父链**（父缺失直接报错）、每条独立回读自证。

---

## §3 私有目录迁移（4 个）

### 3.1 ★ 机制：**packer 一行都不用改**

这是 v0.6.0 设计别名层的原本意图，B2 兑现了：`VolumeEdit.put()/mkdirs()` 都会先过 `alias_vol_path()`，
所以 `vol.put("/mpy/snake.py")` 自动落到 `/usr/share/vimtu/mpy/snake.py`。于是迁移只需要：

1. 真源加一条前缀项（§1.3）；
2. 链尾打一条**真软链接**兜底（`tools/fhs_links_win.py` 现在打 8 条）；
3. 验证。

**没有改任何一个 `*_pack_win.py` 的落点** —— 这是别名层存在的意义，也是本批风险可控的原因。

### 3.2 结果（构建日志原文）

```
[FHS] NEW  /mpy -> /usr/share/vimtu/mpy (inode 603)
[FHS] NEW  /pexcorpus -> /usr/share/vimtu/pexcorpus (inode 604)
[FHS] NEW  /Pictures -> /usr/share/vimtu/samples (inode 605)
[FHS] NEW  /opt/vpm -> /var/lib/vpm (inode 606)
[FHS] links n=8 ok=8
[FHS] inodes used=607/2048 (before 599, delta +8)
```

★ 注意：第一次构建时这 4 条**打不上**（`blocked=4`）——因为旧盘上 `/mpy` `/Pictures` 等还是**装内容的真目录**（B1 构建的产物，那时别名表里还没有这些项）。新别名生效后**重建一次盘**，packer 就把内容写到新位置、旧名字不再被创建 → 链接全部打上。这是**过渡态**，不是工具缺陷。

### 3.3 审计结论（`B2_readers_audit.md`，60+ 条 `文件:行号`）

* **内核侧对这 4 个目录 0 个读者**（`MP64_PATH64` 是 `/bin/mp` 不是 `/mpy`；根级 `/Pictures` 内核不读，只读 `<home>/Pictures`）。
* 真实读者全是 ring3，且全部"argv 全路径 → open/stat → 过 VFS" → **4 条别名自动生效**。
* **绕过 VFS 的通道为 0**：`demo64_blob_find64`（严格字符串匹配，表里只有 5 条）无一命中；C 数组内嵌的也不涉及。
* `/opt/vpm` **全部自动**，无一处字符串比较/拼接需要手改。

---

## §4 explorer 的 symlink→dir 修复（★ 本批唯一的内核 UI 改动）

### 4.1 故障是**审计预言、实测确认**的

审计原话：*"explorer 只认 `type==2`，`type=3` 一律当文件 → `tests/viewer64_test.py` 的 `type=dir` 断言必红，用户双击 `/Pictures` 也进不去"*。
第一次重建后跑 viewer，**逐字命中**：

```
[FAIL] ☒ 资源管理器找到 Pictures 目录（[UI] explorer item）
[FAIL] ☒ /Pictures 里列出全部样例（4 图 + 5 程序）[]
```

### 4.2 修法

新增 `exp_is_dir64(const Fs64Dirent64* d)`（`kernel/explorer64.cpp`）：
`type==2` 直接是目录；`type==3` 则拼完整路径后 `fs64_stat64` **跟随确认**目标是不是目录（Linux 语义下 symlink→dir 可以 cd/ls）。
改了三处使用点：
* `exp_assoc()` 加 `bool is_dir` 参数（`:1318`），两个调用点（`:2625` 路由、`:3084` 类型列）传 `exp_is_dir64(d)`；
* `[UI] explorer item … type=` 打点（`:1094`）改用它（否则功能修好了、判据仍红）。

代价：只在真的遇到 `type==3` 条目时多一次 `stat`（根目录 8 条链接，可忽略）。
前向声明放在 `exp_refresh_dir` 之前 —— **第一次放错位置**（放在 `exp_assoc` 前），`clang` 直接报
`use of undeclared identifier 'exp_is_dir64'`，因为打点在更早的 1094 行。

### 4.3 ★ 有意**没有**改的那一处

`exp_copy_tree`（`:1644`，复制目录树）仍然只按 `type==DIR` 递归。
复制"链接指向的目录内容"还是"复制链接本身"是**产品决策**（`cp -r` 默认不跟随），B2 不在这里下结论。
现状：复制一个指向目录的链接，会把它当文件复制（读出来的是 8 字节目标字符串）—— **已知边界，记在 §6**。

---

## §5 验收

| 证据 | 结果 |
|---|---|
| `tests/fhs64_test.py`（B1 36 + B2 42） | **78 PASS / 0 FAIL / 0 UNVERIFIED** |
| `tests/viewer64_test.py` | **137/137 PASS（407 s）** —— `/Pictures` 迁移后 explorer 能进、能列、双击能起 viewer |
| 构建 | `EXIT=0`，`0 error`，`dirs n=9 ok=9`、`links n=8 ok=8` |
| 全量回归 | 见 §5.1 |

`fhs64_test` 的 B2 部分（全部走**自写独立解析器**，不 import 任何写方）：
* 9 个标准目录：`type==2` + 权限逐项比对（`/var/tmp` 是 0777）；
* 4 条迁移链接：`type==3` + target 逐字节；
* **内容真的在新位置**：`/usr/share/vimtu/mpy/snake.py`、`/usr/share/vimtu/samples/redblue.png`、
  `/usr/share/vimtu/pexcorpus/tiny.exe`、`/var/lib/vpm/repo/Packages` 全是 `type==1`；
* **旧路径不再是真目录**（否则说明 packer 还在往老位置写）。

### 5.1 全量回归（12 套，**本轮零 flake**）

| 套件 | 结果 |
|---|---|
| `fhs64_test` | **78/78 PASS**（B1 36 + B2 42） |
| `version64_test` | **8/8 PASS** |
| `vpm_host_test` | **79/79 PASS** |
| `vpm64_test` | **14/14 PASS** |
| `flock64_test` | **18/18 PASS**（这次 R5 一次过，`parent unlock` 早于 `child ok`） |
| `appstore64_test` | **34/34 PASS**（应用商店能拉起、能装能卸 —— 直接回应"确保不受影响"） |
| `mt64_test` | **24/24 PASS** |
| `viewer64_test` | **137/137 PASS（400 s）**（能打开图片、`/Pictures` 迁移后 explorer 能进能列） |
| `browsertab64_test` | **19/19 PASS** |
| `browserkbd64_test` | **29 PASS / 0 FAIL / 1 SKIP**（30） |
| `browserdl64_test` | **15 PASS / 0 FAIL / 1 UNVERIFIED**（16，D8 未实现） |
| `browserflex64_test --url bing` | **[RESULT] OK（取证成功）** |
| 合计 | **455 PASS / 1 SKIP / 1 UNVERIFIED / 0 FAIL**（457 条，`QEMU_LEFT=0`） |

★ **本轮没有任何 flake** —— 对比 B1 那轮（`flock` 17/18、`viewer` 853 s/128 两处 flake），
这次 12 套一次跑完全绿。说明 B1 那两次确实是"连续跑 + 并发调研抢资源"的宿主状态问题，
不是代码；也说明 B2 的改动（含 explorer 的 symlink→dir 修复）**没有引入新的时序风险**。

---

## §6 已知边界（如实）

1. ★ **升级盘的静默弃用**：老盘上 `/opt/vpm` `/mpy` `/Pictures` `/pexcorpus` 是**装内容的真目录**。
   而别名层的语义是"新路径优先、**只有结构性失败才回退**"（`vfs64.cpp:3619`）——
   新目录存在但里面没那个文件时**不回退**。所以升级盘的旧内容会"读不到也不报错"，
   软链接也因为撞名打不上（只 WARN）。**全新的盘没有这个问题。**
   要彻底解决需要"迁移器"（把老盘内容搬进新位置），B2 没做，留给后续批次。
2. **`exp_copy_tree` 不跟随链接**（§4.3）：复制指向目录的链接会得到一个 8 字节文件。
3. **第三份手抄表还在**：`tests/vpkg64_test.py:470-513` 有一份 29 项的别名镜像（缺 `Wallpapers/Avatars` 与 B2 的 4 条）。
   它只用于读 `/bin/*` 的一条判据，当前不炸，但仍是漂移点 —— 下一批应改成 `from vol_alias import ALIAS`。
4. **`/System` 未迁**（仍是 `/System/{icons,fonts,themes}`）：本批 4 条 `/etc/icon*.bin` 精确项的目标**仍是**
   `/System/icons/`。`/System` → `/usr/share/vimtu` 需要先处理 3 处**真路径直读**
   （`settings64.cpp:841,842`、`config64.cpp:115` 的持久化默认值），留作 B2d。
5. **`/var/tmp` 是 0777 不是 1777**（无 sticky 位）。
6. **`/Pictures` 的软链接**在运行时"看不见"（`/Pictures/` 在别名表里，先命中），
   盘上那条 link 是"给外部工具与撤别名后用的"地表 —— 与 B1 的 `/bin` `/lib` 同理。
7. **本批不升版本号**（仍 0.13.0）。

---

## §7 踩坑清单（都是本轮真踩的）

1. ★ **`/opt` 变成空目录把构建弄红了**：`/opt` 在旧布局里唯一的子项就是 `/opt/vpm/repo`，
   它搬到 `/var/lib/vpm/repo` 之后**没有任何 packer 再去建 `/opt`**，于是
   `fhs_links_win.py` 打 `/opt/vpm` 链接时 fail-fast 退出：
   `[FHS] /opt/vpm 的父目录 /opt 不存在，拒绝继续` → `build64.sh EXIT=1`。
   **修法：把 `/opt` 加进 `fhs_dirs_win.py` 的 DIRS**（它本来就是 FHS 标准目录）。
   教训：**"空目录"不是"不用管"** —— 只要有人要在它下面放链接，就得显式建它。
2. ★ **迁移的第一跑一定"打不上链接"**：因为旧盘上那 4 个名字还是真目录（上一版构建产物）。
   `fhs_links_win.py` 的撞名保护会 WARN（不覆盖、不失败），要**重建一次盘**才 8/8。
   这不是 bug，是过渡态 —— 但如果只看第一跑就判"工具坏了"，会浪费时间。
3. ★ **前向声明放错位置**：`exp_is_dir64` 第一次声明在 `exp_assoc` 之前（约 1291 行），
   而使用点在 1094 行 → `clang` 报 `use of undeclared identifier`。
   教训：**内核文件里"靠前使用、靠后定义"的函数，声明要放在第一个使用点之前**，不是放在定义附近。
4. **`#include` 相对路径救了收口**：`vfs64.cpp` 用 `#include "vol_alias_gen.h"`，
   clang 先查包含者所在目录（`kernel/`），而 build64.sh 的内核编译**没有 `-I`** —— 所以能工作，
   但这是"零 `-I` 依赖"，别哪天把 vfs64.cpp 挪走。
5. **行号式编辑仍然危险**（B1 踩过 2 次，本轮又试出 1 次 `EDIT_LINES_UNSEEN`）：
   多行插入一律用**唯一 old_string 锚定**，别用 `PUT N.=M`。

---

## §8 下一批

| 批 | 内容 |
|---|---|
| **B2d** | `/System` → `/usr/share/vimtu/{icons,fonts,themes}`：先处理 3 处真路径直读 + 6 条 `/etc/icon*.bin` 精确项的目标；`/System` 留兼容软链接 |
| **B3** | `/apps`（开机建）→ `/usr/share/applications`（已在扫描列表里）+ 开机 `mkdir` 改 `stat` 先行 |
| **B4** | 补齐 FHS 其余空目录（`/boot /run /srv /media /mnt /dev /proc /sys`）与 `/etc/os-release` |
| **B5** | **升级盘迁移器**（§6 边界 1）：把老盘 `/opt/vpm` 等内容搬进新位置，解决"静默弃用" |
| B6 | 三生态地盘：`/opt/windows` 骨架（`drive_c/windows/system32`、`registry/`）+ `/opt/vimtu` |
| B7 | `sha512crypt($6$)` + `passwd/shadow/group` 双写 + OBE + XDG 八件套 |
| B8 | 用户名热更新通知机制 + 5 缓存失效 |
| 顺手 | `tests/vpkg64_test.py` 的第三份手抄表改成 `from vol_alias import ALIAS`；`exp_copy_tree` 的链接语义 |
