# HANDOVER v0.13.1：底层 FHS 彻底规范化 + sha512crypt + Linux 账号体系 + 安装时按真实分区大小扩容

> 版本：`VIMTUOS_VERSION="0.13.1"`（本单即发版单）
> 上游：[HANDOVER_v0130_browser_ux.md](HANDOVER_v0130_browser_ux.md)（浏览器三件套，已发版）
> 方案：[docs/底层重构方案_v0131_fhs_users.md](../底层重构方案_v0131_fhs_users.md)（含 §3.0 三生态地盘）
> 本版一口气推平 **B1 → B2 → B2d → B3 → B7**（用户裁决：**B5 旧盘迁移器跳过**，快速迭代期直接重刷镜像）。

---

## §0 三分钟核对

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'       # 0.13.1
py -3 tools\vol_alias.py                                   # ALIAS n=36，verify ok
py -3 tools\gen_vol_alias.py --check                       # 生成头与真源一致
py -3 tests\fhs64_test.py                                  # 94 PASS / 0 FAIL（B1+B2+B2d 全部判据）
py -3 tests\version64_test.py                              # 8/8，客户机自报 VimtuOS 0.13.1 x86_64
Select-String $env:PI_SCRATCH_DIR\build_v0131_final.log -Pattern '\[FHS\] (dirs|links) n='
```

构建日志应有 `[FHS] dirs n=9 ok=9` 与 `[FHS] links n=10 ok=10`。

**本版的分批交接单**（细节都在里面，本单只做汇总与发版）：
[B1](HANDOVER_v0131_b1_fhs_links.md)（内核中间段链接 + 打包器 type=3）·
[B2](HANDOVER_v0131_b2_fhs_dirs.md)（标准目录 + 4 个私有目录 + 别名收口）· 本单（B2d/B3/B7/分区）。

---

## §1 FHS：从"10 个私有目录"到"标准树"

### 1.1 根目录演化

| 阶段 | 根目录 |
|---|---|
| v0.13.0 之前 | `/System /etc /home /mpy /opt /Pictures /pexcorpus /tmp /usr /var`（10 个，**没有 `/bin` `/lib` `/sbin` `/opt/vimtu`**） |
| **v0.13.1** | `/bin→ /lib→ /lib64→ /sbin→ /System→ /apps→ /etc /home /mpy→ /opt /Pictures→ /pexcorpus→ /tmp /usr /var` + 新增 `/opt` `/usr/sbin` `/usr/local/{bin,lib,share}` `/var/{log,cache,tmp}`；**10 条真软链接**（`ok=10`） |

（`→` 表示该名字现在是指向 FHS 落点的 **type=3 软链接**，真正的数据都在 `/usr/share/vimtu` 与 `/var/lib/vpm`。）

### 1.2 三件套落地清单

| 批 | 内容 | 关键点 |
|---|---|---|
| **B1** | 内核 `path_resolve_raw` **中间段**链接展开 + `VFS64_ELOOP`；宿主 `make_shellvol.Volume.symlink()`；★ `tcc_pack_win._rec_name()` 放行 type=3 | 打包器不放行 = link 被后置 packer 静默丢弃；4 条基础链接 |
| **B2** | 9 个标准目录；`/mpy` `/pexcorpus` `/Pictures` `/opt/vpm` → `/usr/share/vimtu/*` 与 `/var/lib/vpm`；**别名表收口成单一真源** | ★ 4 个目录迁移**没有改任何 `*_pack_win.py` 的落点** —— 别名层本来就是干这个的 |
| **B2d** | `/System/{icons,fonts,themes}` → `/usr/share/vimtu/`；5 条前缀别名 + 6 条 `/etc/icon*.bin` 精确项的目标全部改指新落点 | 别名只映射**一趟**，所以目标必须直接写新路径，不能指望 `/System/` 那条二次映射 |
| **B3** | `/apps` → `/usr/share/applications` | `app64.cpp:892` 的 `mkdir("/apps")` 返回值本来就没被检查，所以 4 个 `.lnk` 种子照常播种；只加了打点 |

### 1.3 ★ 别名表收口（本版最重要的架构改动）

**收口前的实测脱节**：宿主 `VOL_ALIAS` 有 `/Wallpapers/` `/Avatars/` 两项，内核 `kPathAlias` **根本没有** ——
构建期把文件写进了 `/System/themes/wallpapers/`，运行期内核不认这个前缀。今天没炸**只是运气**
（壁纸/头像的读者都直接写真路径）。

现在：`tools/vol_alias.py`（36 项，`verify()` 自检）→ `tools/gen_vol_alias.py` → `kernel/vol_alias_gen.h`；
宿主 `from vol_alias import ALIAS`（**无内联 fallback**，失败就 fail-fast）。
`build64.sh:351` 在**编译任何内核源文件之前**生成，`--check` 可做提交闸门（不一致时指出具体哪一项 + unified diff）。

### 1.4 两处"看得见但走不到"的链接（如实）

`/bin` `/lib` `/System` `/apps` `/mpy` `/Pictures` `/pexcorpus` `/opt/vpm` 这些名字**都在别名表里**，
而 `path_resolve()` 的顺序是「先查别名 → 再解析（含 link）→ 结构性失败才回退」。
所以运行时 `readlink /bin` 拿不到东西 —— 盘上那 10 条链接是**给外部工具与"撤别名之后"用的地表**。
**`/sbin` 与 `/lib64` 不在别名表里**，它们才是运行时真走中间段展开的路径（这也是 B1 取证挑 `/lib64` 的原因）。

---

## §2 sha512crypt（`$6$`）—— 真实现，靠外部对拍证明

### 2.1 三个新文件

`kernel/sha512_64.h` / `kernel/sha512_64.cpp` / `kernel/crypt_sha512_64.cpp`
（`SRCS_CORE` 追加一行 → **两套内核都编**：系统内核 `userdb64` 用，安装程序内核 `setup64` 用；
三条手写链接行各自行尾追加两个 `.o`，按**内容**匹配而不是行号）。

接口：`sha512_init64/update64/final64`、`crypt_sha512_64(pw, salt, out, cap)`、
`crypt_sha512_rounds64(...)`（显式 `rounds=`）、`crypt_sha512_verify64(pw, stored)`。

### 2.2 验收：**11 组 openssl 向量逐字节一致**

用 `C:\msys64\usr\bin\openssl passwd -6 -salt <s> <pw>` 做外部对拍（另加 musl 自带自测向量）：

| # | password | salt | 备注 |
|---|---|---|---|
| 1 | `""`（空） | `a` | 空口令是最狠的用例（见 §7 踩坑 2） |
| 2 | `hello` | `abcdefgh` | = 我给 agent 的基线 `$6$abcdefgh$bp46WUxDu2…EFn3/` |
| 3 | `a` | `0123456789ABCDEF`（16） | salt 上限 |
| 4 | `12345678` | `Zz09./` | 字符集边界 |
| 5 | 64 字符 | `abcdefgh` | |
| 6 | 100 字符 | `abcdefgh` | |
| 7 | `pässwörd中文` | `abcdefgh` | UTF-8 多字节 |
| 8 | `a$b c d` | `salt.1/2` | 含 `$` 与空格 |
| 9 | `hello` | `abcdefgh` | `rounds=10000` |
| 10 | `hello` | `abcdefgh` | `rounds=5000`（显式前缀） |
| 11 | `""` | `a` | `rounds=1000`（边界） |

每组 `verify64(正确)=1`、`verify64(错口令)=0`。格式拒绝（`$5$`、hash≠86、`rounds=abc`、salt 含 `*`、裸明文）全部 `-1`。

**性能**：默认 5000 轮 **7.79 / 8.11 / 8.69 / 8.69 / 9.11 ms**（宿主 -O2，5 次重复）；100 字符口令 27.9 ms。
→ 锁屏一次校验不会卡。
**无 libc / 无堆 / 无 SSE**：`nm -u` 空、`objdump` 里 `xmm|ymm|movaps|pxor` 全 0；
最深栈链约 1.4 KB。内核 flags 下 `-fsyntax-only` **0 error 0 warning**。

---

## §3 Linux 账号体系：passwd / shadow / group 双写

### 3.1 架构（已裁决，照做）

```
                ┌──────────────────────────────┐
写入口 →        │ userdb64_save64() / 设置页 /  │
                │ 安装向导（有明文的那一刻）      │
                └──────────────┬───────────────┘
                               ├──→ /etc/users.db         ★ 唯一权威（内核只读这个）
                               └──→ passwd_shadow_sync64()（**只写镜像，内核永不读**）
                                        ├──→ /etc/passwd   0644 root:root  7 字段
                                        ├──→ /etc/shadow   0600 root:root  9 字段，$6$
                                        └──→ /etc/group    0644 root:root  4 字段
```

* `users.db` 里的口令仍是 **SHA-256 × 1000**（**现有登录链路一个字都没改**）；
  `/etc/shadow` 里是**标准 `$6$`** —— 同一个明文派生两份哈希，改口令时一起重写。
* `/etc/shadow` 的 9 字段：`名:$6$<16 盐>$<86>:0:0:99999:7:::`（最后修改日不追 / 最短 0 天 / 永不过期 / 到期前 7 天警告 / 无宽限 / 永不作废 / 保留）。
* **0600 的理由**：里面是口令哈希，而本系统桌面/浏览器/终端全跑在 uid=1000，0644 等于把哈希送给普通会话；内核自己不读它，所以 0600 不影响任何链路。
* salt：16 字符、字符集 `[./0-9A-Za-z]`、**用 `kernel/rand64.h` 的 CSPRNG**（不再用 `rdtsc`+xorshift，那是旧盐的做法，别再扩散）。

### 3.2 ★ 一个必须知道的语义（如实）

`users.db` 只存**不可逆**的 SHA-256，所以**重启后无法复原 `$6$`**。
实现策略：`$6$` 只在**明文出现的那一刻**（改口令 / 设置页 / 安装向导）派生并缓存；
本次开机派生不出时，**盘上已有 `/etc/shadow` 就不覆盖**（否则首启会把安装器写好的正确哈希冲成 `!`），
打 `[USERDB] sync shadow keep=1 reason=no-plaintext users=N`，汇总行 `shadow lines=0`。

### 3.3 XDG 八件套（三处都做）

`Desktop Documents Downloads Music Pictures Videos Public Templates`：

* **运行期**：`ensure_user_dirs64()`（root 也建；chown uid:gid 0755；幂等；打 `[USERDB] home dirs user=… made=N skipped=N`）；
* **构建期**：`tools/vpm_pack_win.py` 的 `HOME_PRESET_DIRS` + `verify_home_dirs()` 逐项回读
  ★ 必须构建期做：`/home` 是开机时内核以 root:0755 建的，uid=1000 **建不了它下面的目录**（B1 踩过）；
* **安装期**：`install_write_account_files64()` 直接把 `/etc/passwd` `/etc/shadow` `/etc/group` 写进目标卷
  —— 装的盘插到别的机器、还没第一次开机之前，这三个文件就该是对的。

---

## §4 ★ 安装时按真实分区大小扩容（用户报的"卷大小跟着构建期走"）

### 4.1 根因（实测钉死）

`kernel/part64.cpp:1000` 的版本闸门：

```cpp
if (ver != 5u && ver != 4u && ver != 3u) return 0;   // ← 当前卷是 v6，被静默放行（无日志）
```

同一个坑**第二次踩**：2026-11-08 的 `6d747ef4` 把 v5 补进来时 v6 还没落地；v6 在 `98835b52` 落地后，
这个闸门一直没改。于是**装到任何盘上都不扩容**：

* `build64/sysdisk.img` 的卷 `total` = **52,545 块 = 25.66 MiB**（宿主侧独立解析超级块确认）；
* 装到 100 GiB 盘：分区表声明 `209,584,279` 扇区（**分区跟总容量走**），卷仍是 25.66 MiB，
  **其余 99.97 GiB 全是未格式化空洞**（位图都没覆盖）。

`vfs64_format(drive, start, total_sectors)` 这条"按真实分区大小真格式化"的路**存在且完整**，
但只被向导里的手动"格式化分区"按钮调用；安装主路径是"整盘搬载荷"，从不格式化。

### 4.2 四处修复

| # | 位置 | 改了什么 |
|---|---|---|
| 1 | `part64.cpp:1000` | 闸门放开 **v6**（`ver != 6u && ...`），注释里写明"卷格式版本升级时必须回来检查这个闸门" |
| 2 | `part64.cpp:1174/1197/1210` | inode 类型过滤 `!= 1 && != 2` → 加 **`!= 3`**。★ 链接的目标字节就存在 **d0** 那一块里（绝对块号），漏掉它 = 扩容后 **10 条链接全断** |
| 3 | `part64.cpp:1188` | 新增 **`t_ind`（inode+89，v6 独有）** 的块号重定位。原来这里完全没有它（v4/v5 的 +89 是保留区恒 0，所以"看起来没事"），v6 一旦有 >8.25 MiB 文件就会"大小对、数据错位" |
| 4 | `part64.cpp:1236` | 新增 t_ind 的**三层内容修补**：t1 → t2 → t3 → 数据块（先修 t1 里指向 t2 的旧块号并落盘，再按新 t2 号读内容修 t3，最后用现成的 `pg_patch_ptr_block64` 修数据指针） |

### 4.3 结构的连带约束（审计已逐条查过，记在这里免得下次采坑）

* `bmn / inode_start / data_start / datan` 全由 `total` 派生，**挂载时强校验** → 只改 `total` 必 `SB_ERR_LAYOUT`；
* inode 表**不随卷变大**（2048 硬顶），但**起点随 bmn 移动** → 扩容必须搬 inode 区（原实现已做）；
* `VFS64_L3_FIRST_BLOCK=16516` / `t_ind` 是**文件内块索引**，与卷 `total` 无关；
* 按 total 线性增长的成本只有 `count_free_at()` 扫全张位图（**每次 mount 都数一遍**）：
  100 GiB ≈ 25 MiB 读 ≈ 800 次 ATA 事务（结果进缓存）。块号全 u32 → 2 TiB 才是理论溢出点；
* 最小卷兜底已存在（`part64.cpp:137` 要求 `disk_sectors >= 32584+1024`）。

---

## §5 验收

| 证据 | 结果 |
|---|---|
| `tests/fhs64_test.py` | **94 PASS / 0 FAIL**（B1 36 + B2 42 + B2d 16），全部走**自写独立解析器**（不 import 任何写方） |
| sha512crypt | **11/11 openssl 向量逐字节一致** + musl 自测向量 + `verify` 语义 1/0/-1 |
| 构建 | `EXIT=0`、`0 error`、`dirs n=9 ok=9`、**`links n=10 ok=10`** |
| 全量回归 | 见 §5.1 |

`fhs64_test` 的 B2d 部分断言：`/System` `/apps` 是 type=3 且 target 正确；`/usr/share/vimtu/icons/iconpack.bin`
与 `icon_mypc.bin` 存在（后者证明 `/etc/icon*` 精确项也改指了新落点）；`/usr/share/vimtu/fonts`
与 `themes/wallpapers` 是真目录；`/System` `/apps` **不再是真目录**。

### 5.1 全量回归（12 套：**471 PASS / 1 SKIP / 1 UNVERIFIED / 0 FAIL**）

| 套件 | 结果 |
|---|---|
| `version64_test` | **8/8 PASS**（客户机自报 `VimtuOS 0.13.1 x86_64`） |
| `fhs64_test` | **94/94 PASS**（B1 36 + B2 42 + B2d 16） |
| `vpm_host_test` | **79/79 PASS** |
| `vpm64_test` | **14/14 PASS** |
| `flock64_test` | 首跑 R0 flake（见下）→ 单跑 **18/18 PASS** |
| `appstore64_test` | **34/34 PASS**（应用商店能拉起、能装能卸） |
| `mt64_test` | **24/24 PASS** |
| `viewer64_test` | **137/137 PASS（401 s）**（能打开图片、`/Pictures` 迁移后 explorer 能进能列） |
| `browsertab64_test` | **19/19 PASS** |
| `browserkbd64_test` | **29 PASS / 0 FAIL / 1 SKIP**（30） |
| `browserdl64_test` | **15 PASS / 0 FAIL / 1 UNVERIFIED**（16，D8 未实现） |
| `browserflex64_test --url bing` | **[RESULT] OK（取证成功）** |

★ **如实记录一次 flake（判据问题，不是功能问题）**：

* 回归里 `flock64` 报 `FAIL R0 启动并进入桌面`，耗时 **1203 s**。
  单跑取证：串口**桌面已经起来**（`[LOCKPROBE] done pass=6 fail=0`、`[UI] clock`、`[UI] perf` 都在刷），
  只是夹具盘的 `[UI] perf … fps=4`（4 MiB 夹具卷上的常态）让 `wait_desktop` 的标记在 400 s 窗口里没等到。
* 紧接着单跑又挂 `R5`（`parent unlock @2966 < child ok @2964`）—— **正是 B1 就登记过的同一处判据脆性**：
  父/子**并发写串口**，落盘顺序取决于调度；同一份代码两次跑，一次 `@2823<@2826` 过、一次 `@2966>@2964` 挂，
  而探针自己 `pass=6 fail=0` **两次都是 6/6**（锁语义完全正确）。
* **修法（强度不放宽，反而更强）**：R5 不再比串口行号，改成读**探针自己的结论**
  `[LOCKPROBE] done pass=N fail=0` —— 探针在 child 里真的判断过"我是在父放锁之后才拿到"，这比数日志行序更硬。
  修完 `flock64_test` **18/18 PASS**。

---

## §6 已知边界（如实）

1. **`/apps → /usr/share/applications` 在构建产物里是悬空链接**：目标目录由 `app64.cpp` 开机第一次
   `mkdir("/apps")` 经别名建出来。与 B1 时 `/sbin → /usr/sbin` 同类；区别是它有别名层（`/apps/`）兜底。
2. **`/bin` `/lib` `/System` `/apps` `/mpy` `/Pictures` `/pexcorpus` `/opt/vpm` 的 `readlink` 拿不到**（别名先命中，见 §1.4）。
3. **升级盘静默弃用**（B2 登记的边界 1）：用户已裁决 **B5 迁移器跳过** —— 快速迭代期直接重刷镜像。
   老盘上那 4 个目录仍是真目录，别名只在结构性失败时回退 → 旧内容读不到也不报错。
4. **`exp_copy_tree` 不跟随链接**：复制指向目录的链接会得到 8 字节文件（产品决策未定，`cp -r` 默认不跟随）。
5. **`/var/tmp` 是 0777 不是 1777**（VimtuFS2 的 mode 只有类型 + 9 位权限，没有 sticky）。
6. **sha512crypt 口令长度无上限**（glibc 语义；musl 有 256 的 DoS 防护）。调用方应自行限制。
7. **PATA 只读 LBA28**（128 GiB 硬顶）；AHCI 走 LBA48。`setup64.cpp:360` 把盘容量截成 u32。
8. **分区扩容本身未在 100 GiB 真盘上实测**（结论来自代码路径 + 闸门；回归只覆盖构建产物路径）。

---

## §7 踩坑清单（都是本轮真踩的）

1. ★ **`/opt` 变成空目录把构建弄红了**（B2）：`/opt` 在旧布局里唯一子项就是 `/opt/vpm/repo`，
   它搬走后**没有任何 packer 再建 `/opt`** → `fhs_links` 打 `/opt/vpm` 时父目录缺失 fail-fast → `EXIT=1`。
   **"空目录"不是"不用管"** —— 只要有人要在它下面放链接，就得显式建它。
2. ★★ **我给 sha512 的规范里有两处错，是子 agent 靠对拍抓出来的**：
   ① 位重排表第 10–21 组整体循环左移了一位（正确是 `(9,30,51)(31,52,10)…(62,20,41)`）；
   ② A 的计算漏了一段 **repeat-B**（`SHA512(key||salt||前 keylen 字节的 B||比特循环)`）。
   漏 repeat-B 的症状极具迷惑性：**空口令仍全对、非空口令全错**。
   → **这就是"判据必须靠外部实现对拍"的价值**：只自证自的算法测试会同时"通过"。
3. ★ **二次映射不存在**：别名只映射**一趟**。所以 `/etc/iconpack.bin` 的目标不能写成 `/System/icons/…`
   再指望 `/System/` 那条前缀项接着映射 —— 必须直接写 `/usr/share/vimtu/icons/…`。
4. ★ **判据恒假**：把 `/usr/share/applications/image-viewer.lnk`（开机才播种）写进"构建产物断言"，
   必然红；换成目录本身**同样恒假**（目录也是开机建的）。判据要挂在"读者真的能在那个时刻看到"的东西上。
5. ★ **行号式编辑本轮又踩一次**：`PUT N.=M` 在多个文件里反复漂移（build64.sh 我加了 fhs_dirs 7 行 →
   后面全部 +7）。**多行改动一律用唯一 old_string 锚定**；链接行按**内容**匹配。
6. **`SRCS_OS` 包含 `SRCS_CORE`**：所以 sha512 只要加进 `SRCS_CORE` 一处，两套内核都会编；
   但**链接行是三条手写的**，得逐条加 `.o`（漏一条就是 undefined symbol）。
7. **前向声明要放"第一个使用点之前"**（B2d）：`exp_is_dir64` 放在 `exp_assoc` 前，而使用点在更早的 1094 行 → clang 报 undeclared。
8. **`tree_walk` 只对 type=DIR 下钻**：迁移后 `/apps` 是 type=3，`[VFS64] tree /` 到那就停 →
   `fs_tree_test` 会红。已加 `tree_link_is_dir64()`（对 type=3 做一次 stat 跟随，与 explorer 的修法同源）。
9. **三个 shell 流测试的 `KERNEL_TAGS` 缺 `USERDB`**：B7 起内核会打 `[USERDB] …`，白名单不全会把这些行
   漏进被解析的 shell 输出。已给 `gzip64_test` / `lua64_test` / `make64_test` 各加一条。

---

## §8 发版记录（发版轮填）

| 项 | 值 |
|---|---|
| tag | `__TAG_COMMIT__`（annotated → `__TAG_OBJ__`） |
| Release | `__REL_ID__` |
| ISO | __ISO_SIZE__ B — `__ISO_SHA__` |
| IMG | __IMG_SIZE__ B — `__IMG_SHA__` |
| 旧版 v0.13.0 附件 | id/size/digest/updated_at **全等未动** |

产物：`kernel64_os.bin` 3,743,056 B、`browser.elf` 2,891,528 B。
