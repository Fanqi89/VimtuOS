# 目录重构与用户机制架构方案（v0.13.1 起）

> 目标文档：`C:\Users\fanqi\Desktop\底层文件结构与用户机制.txt`
> 现状依据：3 路只读调研（根目录/硬编码路径、用户机制、应用与图标链路），
> 全部结论带 `文件:行号` 证据；本方案**尚未动任何代码**。
> 一句话：**能安全地做，但必须分 5 批，而且第 1 批是补"宿主打包器看不见软链接"这个致命缺口。**

---

## §0 三条已实测的关键事实（决定方案形状）

| # | 事实 | 证据 | 对方案的影响 |
|---|---|---|---|
| A | **引导链完全不走文件系统**：`boot.bin`(LBA0) → `loader64.bin`(LBA1..64) → `kernel64_os.bin`(LBA65) → 原始区(LBA30785) → 主分区(LBA32584)。系统卷里没有 `/boot`，UEFI 走 ESP 的 FAT32 4 个文件名。 | `kernel/memlayout64.h:24-29,65,76,81,91,93`、`kernel/part64.h:25-27`、`tools/make_esp.py:298-307`、`tools/make_iso64.py:58-66` | ★ **目录迁移对"系统起不来"零风险**。唯一与引导耦合的卷内路径是 `/usr/bin/shell.bin`（内核按 `/bin/shell.bin` 取，靠别名）。这是"可以放心重构"的最大底气。 |
| B | **软链接内核已有，但只跟随最后一级**：`VFS64_TYPE_LINK=3`、`symlink64`/`readlink64` 都在，`path_resolve()` 的跟随循环 `depth<8` 只处理整条路径的最后一段；`path_resolve_raw()` 逐段遍历时**中间段是 link 不展开**。 | `kernel/vfs64.h:366,305,436-437`、`kernel/vfs64.cpp:5328-5394`（symlink）、`:3578-3605`（跟随）、`:3623-3682`（逐段，`:3668-3678` 直接 `cur=idx`）、`:3564-3568`（作者的"只跟最后一级"设计边界原文） | ★ **`/bin -> /usr/bin` 这类目录级软链接今天不成立**。要么扩内核（约 40 行），要么继续靠别名表。方案选"两者都做"。 |
| C | **宿主侧打包器会把软链接当垃圾丢弃**：`_rec_name()` 只认 `type ∈ {1,2}`，`put()` 同名冲突时只清 `type==1` 的槽，`_vol_file_map()` 只校验 `r[0]==1`。 | `tools/tcc_pack_win.py:300-308,265-282,349-363`、`tools/make_shellvol.py:401-418,743-820` | ★★ **这是最大的坑**：即使内核能写 link，只要后面还有任何一个 `*_pack_win.py` 重写卷，link 就会**静默蒸发**。构建链是 10+ 个 packer 串联（`build64.sh:1493→1857`）。**必须第 1 批就修宿主侧。** |

补充事实（同样影响设计）：

- inode 的 `uid/gid` 是 **u16**（`kernel/vfs64.h:296-297`，写入 `vfs64.cpp:5450-5452,5951-5952`）→ uid/gid 上限 65535。够用，但**不允许**把 gid 语义扩成 32 位而不改盘结构。
- 卷格式 `VIMTUFS2 v6`，超级块 `[88,510)` 全空、inode `[89,124)` 只用了 `89..93`（tind）→ **加 link 类型不需要升版本号**（`kernel/vfs64.h:218-236`、`vfs64.cpp:62,69-75`）。
- 磁盘上**没有 dirent 表**（名字嵌在 inode 里，目录 = parent 相同的 inode 线性扫描）→ 硬链接永远做不到，一个 inode 只有一个名字（`kernel/vfs64.h:379-405`、`vfs64.cpp:1712`）。
- `/dev`、`/proc`、`/sys` **永不落盘**，全部是 `fd64.cpp`/`syscall64.cpp`/`sysfs64.cpp` 的合成路径（`kernel/fd64.cpp:443,487`、`kernel/syscall64.cpp:925-928`、`kernel/sysfs64.cpp:192-203`）→ 根目录下建同名空目录只为"看起来合规"，零实现成本。

---

## §1 现状：根目录真实长相

从 `build64/sysdisk.img`（LBA 32584 起）逐字节解析出来的**一级条目只有 10 个目录、0 个文件**：

```
/System  /etc  /home  /mpy  /opt  /Pictures  /pexcorpus  /tmp  /usr  /var
```

**不存在**：`/bin` `/lib` `/sbin` `/boot` `/dev` `/proc` `/sys` `/root` `/run` `/media` `/mnt` `/srv` `/apps`。

其中 `/bin` `/lib` 是**纯别名**：内核 `kPathAlias[]`（`vfs64.cpp:3480-3512`）与宿主 `VOL_ALIAS`（`tcc_pack_win.py:142-174`）各自把 `/bin/x` 重写成 `/usr/bin/x`、`/lib/x` → `/usr/lib/x`。两张表**手工同步**，13 个根级演示文件也是精确项（`vfs64.cpp:3482-3494`）。

开机时内核/用户态才创建的：`/root`、`/root/Desktop`、`/home/<user>`、`/home/<user>/Desktop`、`/home/<user>/Pictures`、`/apps`、`/etc/apps.json`（`kernel/userdb64.cpp:511-521,187-228`、`kernel/app64.cpp:892-908`）。

构建期预置的：`/home`、`/home/vimtu`、`/home/vimtu/Downloads`（`tools/vpm_pack_win.py:168-198,225-235`）、`/opt/vpm/repo`、`/var/lib/vpm{,/lists,/backup,/cache}`、`/etc/vpm/sources.list`。

### 1.1 私有目录（不在标准位置）清单

| 目录 | 谁在写 | 谁在读 | 有没有别名兜底 |
|---|---|---|---|
| `/System/{icons,fonts,themes}` | `icons_pack_win.py:10-12,48`、`presets_pack_win.py:120-122`、`assets_pack_win.py:48-52` | `icons64.cpp:30,270,576-580`、`fontcfg64.cpp:21` | ✅ 别名 `/icons/ /Fonts/ /Wallpapers/ /Avatars/` 指向它 |
| `/mpy` | `micropython_pack_win.py:65` | terminal `MP64_PATH64`、mp 自身 | ❌ 无 |
| `/Pictures` | `viewer_pack_win.py:38,109,119` | viewer | ❌ 无 |
| `/pexcorpus` | `peinfo_pack_win.py:8-13` | peload 测试 | ❌ 无 |
| `/opt/vpm/repo` | `vpm_pack_win.py:58` | `vp_src.c:156-157`（内置默认源）、`sources.list` | ❌ 无 |
| `/var/vpkg`（原 `/opt/vpkg`） | `store_pack_win.py:56-58` | `vs.h`、`vs_pkg.c` | ✅ 别名 `/opt/vpkg/`→`/var/vpkg/` |
| `/apps` | `app64.cpp:892-908`（开机） | `app64.cpp:751` 扫描目录列表 | ❌ 无 |

### 1.2 现状里最危险的一条

`/etc/*` 有 **74 个文件命中 `/etc` 字面串**，而别名表里 `/etc` 只有 6 个**精确项**、**没有 `/etc/` 前缀项**。
也就是说：**只要把任何一个 `/etc/<x>` 文件搬走，读它的人立刻 ENOENT，没有兜底。**
→ 方案里 `/etc` **一个字节都不动**（它本来就合规）。

---

## §2 现状：用户机制真实长相

| 项 | 现状 | 证据 |
|---|---|---|
| 账号存储 | 内存表 `g_ent[16]` + 文本 `/etc/users.db`，格式 `VIMTU-USERSDB 1` + `U\|name\|uid\|home\|hash\|salt\|avatar\|theme\|wall\|lock_mode\|flags` 共 11 字段 | `userdb64.cpp:128,233-276,337` |
| GID | **没有独立的 gid**，恒等于 uid 或 0 | `userdb64.cpp:141-143` |
| 密码 | 16 B 盐 + SHA-256 **×1000 次迭代**，存 64/32 hex；盐由 `rdtsc` 播种的 **xorshift32**（不是 CSPRNG） | `sha256_64.h:110-111,135-153,155-171` |
| 角色 | 只有 `F_ROOT / F_HIDDEN / F_SYSTEM`；语义上就是 root(uid0) 与普通用户(uid≥1000) | `userdb64.h:67-69`、`userdb64.cpp:478` |
| OOBE | **OS 里没有 OOBE**。安装介质的 `PAGE_USER`（默认名写死 `vimtu`）收集用户名/密码 → `install_write_user_conf()` **只写 `/etc/user.conf`**；重启后 `userdb64_init64()` bootstrap 读它建 users.db | `setup64.cpp:454,628-666,1456-1459,1275-1383,1398-1405`、`userdb64.cpp:549-581` |
| 家目录 | 开机建 `/etc /home /root /root/Desktop`；每用户建 `home / Desktop / Pictures` 三件套，chown uid:gid + 0700 | `userdb64.cpp:511-521,215-230,146-157` |
| XDG | **只有 Desktop + Pictures，缺 6 个**（Documents/Downloads/Music/Videos/Public/Templates） | 同上；`vimtu_download.c:112-113` 硬依赖 `/home/vimtu/Downloads` |
| 密码校验 | `submit_login64()` → `userdb64_check_password64()`，**失败只 `g_pw_attempts++`，没有锁定/冷却/上限** | `locklogin64.cpp:1639,1633,1680`、`userdb64.cpp:763` |
| `/etc/passwd` `/etc/shadow` | **全仓零实现**（`vpm.c:927` 里的 `"/etc/passwd"` 只是"绝对路径应被拒"的自检样本串） | `userdb64.cpp`、`userconf64.h:13-30` |
| `/proc` 里的 uid | `/proc/self/status` 的 `Uid:/Gid:` **四个值全硬编码 1000** | `syscall64.cpp:1056` |

### 2.1 好消息：三处"显示用户名"**本来就是实时读**

| 界面 | 取数函数 | 有没有名字缓存 |
|---|---|---|
| 锁屏 | `paint_login64` 每帧 `userdb64_visible64(g_sel)->name` (`locklogin64.cpp:1168,1174`) | 无名字缓存；但**像素缓存** `g_overlay_valid`(:1239,1262) 与**头像缓存** `g_av_cache[4]`(:899-906，键=avatar 路径) 要失效 |
| 终端提示符 | `shell_prompt()` 实时 `userdb64_session_name64()` (`terminal64.cpp:863-875`) | 无；hostname 硬编码 `"vimtu64"`(:870,872) |
| 设置页 | `cur_user()` = `userdb64_gui_user64()` (`settings64.cpp:717-725,2839,2880`) | 无 |

### 2.2 更大的好消息：改名功能**已经存在**，而且**已经没在搬 home**

`settings64.cpp:1357-1426` 的改名路径，`:1396-1399` 处已明确"不重命名物理目录"。
**第三阶段的核心死命令其实已经落地**，缺的只有两件事：① 改名后 5 个缓存不失效；② 没有自动化判据证明"home 没被搬"。

---

## §3 阶段一方案：FHS 根目录重构

### 3.0 三生态地盘（本方案的宪法：Windows / Linux / 自家原生 三界共存）

**终极愿景**：这不是"一个模仿 Linux 的系统"，而是**同一个根目录下三个生态各有明确地盘、互不侵占、互相可调用**的系统。

| 生态 | 可执行 | 库 | 数据 / 配置 | 专属地盘 |
|---|---|---|---|---|
| **Linux**（ELF / `.deb`） | `/usr/bin`（经 `/bin` 软链接）、`/usr/sbin` | `/usr/lib`（经 `/lib`） | `/etc`、`/var/lib`、`/var/cache`、`/usr/share` | 全部按 FHS 原样 —— 这是"零改造就能跑 Linux 软件"的前提 |
| **Windows**（PE / `.exe`） | `/opt/windows/bin`（PE 启动器 shim） | `/opt/windows/lib`（兼容层 DLL 垫片） | `/opt/windows/registry/`（hive）、`/opt/windows/drive_c/`（`C:\`）、`/var/lib/windows`（用户级可变数据） | **整个 `/opt/windows`** |
| **自家原生**（Vimtu 原生 ABI / `.vap` / `.vpm`） | `/usr/bin`（自家 ring3 与 Linux ELF 同为 ELF，可同目录）+ `/opt/vimtu/bin` | `/usr/lib/vimtu`（`libvimtu.so`、`ldvimtu.so`） | `/opt/vimtu/{apps,data,runtime}`、`/var/lib/vpm`（原生包状态）、`/usr/share/vimtu`（图标/字体/主题/资源） | **`/opt/vimtu` + `/usr/lib/vimtu` + `/usr/share/vimtu`** |

**三条铁律**

1. **`/usr` 是公共领土，不是任何一家的私产**：三个生态的库与资源各占 `/usr/lib/<ns>`、`/usr/share/<ns>` 命名空间，
   但 **`/usr/bin` 只放"内核能直接 exec 的本机 ELF"**（Linux ELF 与自家 ring3 ELF）。
   ★ PE 文件**永远不进 `/usr/bin`** —— 它不能被内核 exec，放进去只会让人误以为能跑。
2. **`/opt/<生态>` 是"带自己世界观的生态"**：`/opt/windows` 内部按 Windows 的世界观组织
   （`drive_c/windows/system32`、`Program Files`、注册表 hive），**内部不强行套 FHS** —— 否则兼容层每读一个路径都要翻译一次。
   `/opt/vimtu` 同理，按原生生态自己的组织走。
3. **写数据进 `/var`，配置进 `/etc`**：PE 兼容层的**用户级**可变数据归 `/var/lib/windows`（已装程序清单、prefix 元数据），
   `/opt/windows` 只放**随系统发布、只读**的兼容层本体（等同 FHS 对 `/opt` 的 "static" 要求）。

**跨生态查找顺序（"三界互通"的实现）**

```
shell 输入一个裸名字 foo
 ① /usr/bin/foo            （Linux ELF 或自家 ring3 ELF → 内核直接 exec）
 ② /opt/vimtu/bin/foo      （自家原生工具）
 ③ /opt/windows/bin/foo    （PE 启动器：它自己知道怎么用 PE 层打开 foo.exe）
 ④ 都不是 → command not found（不猜扩展名，不做隐式 .exe 联想）

双击 / 显式打开一个文件
 .exe / .dll   → /opt/windows/bin/pe-launch    （今天既有行为：/bin/peload 经别名）
 .deb          → /bin/vpm（Linux 生态包） / /bin/store（GUI）
 .vpm          → /bin/vpm（自家原生包）        ← 今天已有
 .vap / ELF    → 直接 exec
```

**`C:\` / `Z:\` 映射规则（PE 兼容层唯一的路径翻译点，必须写死在一处）**

```
C:\            → /opt/windows/drive_c
C:\Windows     → /opt/windows/drive_c/windows
Z:\            → /                     （整个根；只读优先，写操作重定向到 /var/lib/windows/redirect）
%APPDATA%      → /var/lib/windows/users/<uid>/AppData
%TEMP%         → /tmp
```

**为什么这样切（避免将来返工）**

- 若把 PE 兼容层塞进 `/usr/lib/windows` 或 `/usr/share/windows`：大量安装程序**硬编码** `C:\Windows`、`%ProgramFiles%`，
  它们会开始往系统目录写，而 `/usr` 在 FHS 语义里是**只读**的 → 迟早要再搬一次。
- 若把自家应用继续散落在 `/usr/bin` 与根级私有目录（今天的 `/mpy`、`/Pictures`、`/pexcorpus` 就是这样）：
  Linux 的 `dpkg -S` / `apt-file` 会把它们当"无主文件"报冲突 → 收到 `/opt/vimtu` 与 `/usr/share/vimtu` 才能让 Linux 生态的包管理干净。
- **`/opt/windows` 与 `/opt/vimtu` 都不进别名表** → 别名表保持只有少数前缀（`/bin` `/lib` `/sbin` `/icons` `/Fonts` …），不会被生态边界污染。

**三生态在批次里的落位**

| 批 | 与三生态的关系 |
|---|---|
| **B1（本批）** | 只打 `/bin /sbin /lib /lib64` 四个 link —— 这是**Linux 生态的大门**，也是三界共存地基的第一块砖。**不建任何 `/opt/*`，不动现有目录。** |
| B2 | 私有目录迁 `/usr/share/vimtu`（自家生态资源归位） |
| B3–B5 | `/System`、`/apps` 归位；FHS 补齐（`/var/log`、`/usr/local`、`/opt` 结构） |
| **B6（新增）** | **建 `/opt/windows` + `/opt/vimtu` 骨架**（`drive_c/windows/system32`、`registry/`、`Program Files`、`users`），`peload` 的路径翻译收进一个函数，打点 `[PE] map C:\ -> /opt/windows/drive_c ok=1` |
| **B7（新增）** | `/etc/passwd`+`shadow`+`group` 双写 + XDG 八件套 → **Linux 生态的账号大门**（原 B5，因 sha512crypt 落地而顺延） |

---
### 3.1 目标树（迁移后）

```
/                根
├── bin      -> /usr/bin          （软链接，同时保留别名表）
├── sbin     -> /usr/sbin         （软链接）
├── lib      -> /usr/lib          （软链接）
├── lib64    -> /usr/lib          （软链接）
├── usr
│   ├── bin       ← 现有真实位置（不动）
│   ├── sbin      ← 新建（放系统管理程序）
│   ├── lib       ← 现有真实位置（不动）
│   ├── local/{bin,lib,share}
│   └── share
│       ├── vimtu/{icons,fonts,themes}   ← 原 /System/*
│       ├── mpy                          ← 原 /mpy
│       ├── pexcorpus                    ← 原 /pexcorpus
│       ├── samples                      ← 原 /Pictures（系统样例图）
│       ├── applications                 ← 原 /apps（已有，已在扫描列表里）
│       └── demo                         ← 已有
├── etc        不动（本来就合规；它是唯一一处"没有兜底能力"的地方）
├── var
│   ├── log     ← 新建（/var/log）
│   ├── cache   ← 新建
│   ├── tmp     ← 新建
│   └── lib/{vpm,vpkg}   ← 已有；新增 lib/vpm/repo（原 /opt/vpm/repo）
├── tmp        已有
├── home       已有（每个用户在其下，XDG 八件套）
├── root       已有（root 家目录 0700）
├── opt                        ← 生态专属领土（见 §3.0）
│   ├── vimtu/                       自家原生生态
│   │   ├── bin/  apps/  data/  runtime/
│   └── windows/                     Windows 生态（PE 兼容层本体，只读）
│       ├── bin/                     PE 启动器 shim
│       ├── lib/                     兼容层 DLL 垫片
│       ├── drive_c/                 C:\ → {windows/,Program Files/,users/}
│       └── registry/                注册表 hive
├── var/lib/windows            PE 兼容层的用户级可变数据（不进 /opt，见铁律 3）
├── dev  proc  sys        合成路径，只在根建空目录占位（让 ls / 合规）
├── boot run srv media mnt  空目录占位（引导不走 FS，见 §0-A）
└── System -> /usr/share/vimtu  （兼容软链接，给老代码兜底）
```

### 3.2 迁移映射表（每项都标清楚"谁来兜底"与风险）

| # | 现有 | 目标 | 兜底手段 | 风险 | 备注 |
|---|---|---|---|---|---|
| 1 | `/bin`（纯别名） | 真软链接 → `/usr/bin` | 别名表 `kPathAlias` + `VOL_ALIAS` **继续保留**（前缀命中优先） | 极低 | 双保险：即使 link 解析失效，别名照样工作 |
| 2 | `/sbin` `/lib` `/lib64` | 真软链接 | 别名表 `/lib/` 已有 | 极低 | 新建 |
| 3 | `/System/{icons,fonts,themes}` | `/usr/share/vimtu/*` | ①别名 `/icons/ /Fonts/ /Wallpapers/ /Avatars/` 重指新路径；②`/System` 兼容软链接 | 中 | **必须两处同时改**：`vfs64.cpp:3480` 与 `tcc_pack_win.py:142`，否则构建期与运行期打架 |
| 4 | `/mpy` | `/usr/share/mpy` | 软链接 `/mpy` | 中 | `micropython_pack_win.py:65` 与 mp 运行时都要改 |
| 5 | `/pexcorpus` | `/usr/share/pexcorpus` | 软链接 | 中 | `peinfo_pack_win.py:8-13` |
| 6 | `/Pictures` | `/usr/share/samples`（系统样例）+ 用户图片进 `~/Pictures` | 软链接 `/Pictures` 保短期兼容 | 中 | `viewer_pack_win.py:38` 与 viewer 默认目录 |
| 7 | `/opt/vpm/repo` | `/var/lib/vpm/repo` | 软链接 `/opt/vpm` | 中 | `vp_src.c:156-157` 内置默认源 + `sources.list` 双改 |
| 8 | `/apps` | `/usr/share/applications`（已在扫描列表 `app64.cpp:751`） | 软链接 `/apps` | **高** | 开机 `app64.cpp:892` 会 mkdir `/apps`；若 `/apps` 是 link，`mkdir` 会失败（缺 EEXIST 分辨）→ 必须先 stat |
| 9 | `/etc/*` | **不动** | 无（也没有兜底能力） | 零 | 唯一纪律：别碰 |
| 10 | `/dev /proc /sys /boot /run /srv /media /mnt` | 建空目录占位 | — | 零 | 合成的路径即使有同名真目录也不冲突（合成在前） |

### 3.3 三层兜底（**这是"绝对不能破坏现有路径"的实现**）

```
第 1 层  别名表（kPathAlias + VOL_ALIAS）   ← 最快、零 IO、永远有效（哪怕 VFS link 挂了）
第 2 层  真软链接（FHS 合规、readlink 语义正确、外部软件能看懂）
第 3 层  卷内兼容桩目录 / 空目录占位
```

顺序是：**先查别名 → 再解析路径（含 link）→ 结构性失败才回退原路径**（现有 `path_resolve()` 已经是这个顺序，`vfs64.cpp:3614-3621`）。
因此第 1 层永远先命中，**即使第 2 层实现有 bug 也不会把系统弄坏**。这是本方案的安全基石。

### 3.4 必须先补的 4 处能力（带精确改动点）

| # | 位置 | 改什么 | 为什么 |
|---|---|---|---|
| C1 | `kernel/vfs64.cpp:3668-3678`（`path_resolve_raw` 的 `cur = idx;` 之前） | 若 `idx` 是 `TYPE_LINK` **且当前段不是最后一段**：取目标（`size<=511`、读 `VFS_I_D0` 那块），若目标绝对则整条替换，否则"父目录 + 目标"；把未消费的剩余段拼回去，**重启解析**；深度上限 8，超限 `-ELOOP` | 今天只跟最后一级，`/bin/x` 走不通 |
| C2 | `kernel/syscall64.cpp` errno 表 | 新增 `ELOOP(40)` 映射 + 打点 `[VFS64] eloop path=…` | 死循环要能看见 |
| C3 | `tools/make_shellvol.py:367-398`（`_mk_inode`，唯一写 inode 的地方）+ 新增 `Volume.symlink()` | `typ=3` 分支：size=目标长度、目标写进第一个数据块、mode=`S_IFLNK\|0777`、CRC | 宿主侧目前**根本写不出** link |
| C4 | `tools/tcc_pack_win.py:300-308` `_rec_name()` / `:349-363` `_entries()` / `:265-282` `put()` / `tools/make_shellvol.py:743-820` `_vol_file_map()` | 放行 `type==3`：枚举时能列出、同名冲突时**不覆盖** link、整卷校验时单独校验 link 目标 | ★★ 不放行的话，link 会被后续任意一个 packer **静默抹掉**（构建链 10+ 个 packer 串联） |

配套新增：`tools/verify_links.py`（或塞进现有 `vpm_pack_win.verify_home_dirs()` 同款风格）—— **从卷里回读每个 link 的 type/target 并打印自证**，学 `verify_home_dirs()` 的写法（`vpm_pack_win.py:225-235`）。

### 3.5 分批与每批判据

| 批 | 内容 | 判据（必须有打点/回读证据） |
|---|---|---|
| **B1** | C1+C2+C3+C4 + `verify_links.py`；**只建** `/bin /sbin /lib /lib64` 4 个 link，不动任何现有目录 | ① 串口 `[VFS64] link follow seg=depth=1 target=/usr/bin ok=1`；② 宿主从卷回读 4 个 inode `type=3` 且 target 字节正确；③ `cat /bin/vpm` 与 `cat /usr/bin/vpm` 内容 sha256 一致；④ 全量回归 11 套不退化 |
| **B2** | `/mpy` `/pexcorpus` `/Pictures` `/opt/vpm/repo` 迁移 + 软链接兜底 + 别名补项 | 每个目录一条 `[FHS] dir=<x> real=<新> link=<旧> ok=1`，并在旧路径 `stat` 成功、`readlink` 返回新路径 |
| **B3** | `/System` → `/usr/share/vimtu` + 别名表双改 | 壁纸/字体/图标三处全部正常显示（`[ICON] kind=… src=…` 打点 + 截图）；`/System` 兼容 link 可用 |
| **B4** | `/apps` → `/usr/share/applications` + 开机 `mkdir` 改 `stat` 先行 | 开始菜单 4 个种子项仍在（`[APP] reg load n=`），`/apps` 兼容 link 可用 |
| **B5** | 建齐 `/var/log /var/cache /var/tmp /usr/local /boot /run /srv /media /mnt /dev /proc /sys` + `/etc/os-release` | `ls /` 输出与 FHS 清单逐项比对（脚本断言） |

---

## §4 阶段二方案：Linux 用户机制

### 4.1 架构选择：**双写**（`users.db` 权威 / `passwd+shadow+group` 镜像）

**为什么不做"passwd 当唯一真源"**：现有登录链路（`userdb64_check_password64`）、权限链（`vfs64 perm_check_ino64`）、
16 个字段的语义（avatar/theme/wall/lock_mode）全绑在 `users.db`。换成 passwd 文本等于重写登录与权限，风险远大于收益。

**为什么必须双写**：Linux 生态（`getpwnam`、busybox `login/su`、`ls -l` 显示用户名、未来 sshd）只认 `/etc/passwd`。

```
           ┌────────────────────────────┐
写入口 →   │  userdb64_save64()  (:387)  │
           └───────────┬────────────────┘
                       ├──→ /etc/users.db          （权威，内核只读这个）
                       └──→ passwd_shadow_sync64() （镜像，内核永不读，只写）
                                 ├──→ /etc/passwd   0644 root:root
                                 ├──→ /etc/shadow   0600 root:root
                                 └──→ /etc/group    0644 root:root
```

**内核纪律**：`passwd`/`shadow` **只写不读**。任何"读 passwd 改行为"的路径一律禁止 —— 否则就有两个真源，迟早不一致。

### 4.2 文件格式（100% Linux 兼容的字段与权限）

```
/etc/passwd
root:x:0:0:root:/root:/bin/sh
vimtu:x:1000:1000:Vimtu User:/home/vimtu:/bin/sh

/etc/shadow
root:$vimtu$1$<salt_hex32>$<hash_hex64>:0:0:99999:7:::
vimtu:$vimtu$1$<salt_hex32>$<hash_hex64>:0:0:99999:7:::

/etc/group
root:x:0:
vimtu:x:1000:
```

* 字段顺序、冒号分隔、`x` 占位符、shadow 的 9 个字段全部按 Linux 规范。
* `gid = uid`（沿用现有 `userdb64.cpp:141-143` 的语义），`/etc/group` 里每个 uid 配一个同名组。
* 权限：`passwd 0644 root:root`、`shadow 0600 root:root`、`group 0644 root:root`（用现有 `vfs64` 的 chmod/chown）。

### 4.3 密码哈希：**已裁决 —— 实现 sha512crypt（`$6$`）**

现在的密码是 `SHA-256 × 1000`。真实 Linux 的 `su`/`login`/PAM 用 `crypt(3)` 校验，
读到 `$vimtu$` 这种自定义前缀会**当成"未知算法/锁定"**，登录失败 —— 那等于"Linux 生态的账号大门是关着的"。

**用户已裁决：必须有标准 `$6$`，多写几百行也要拿下。** 于是本项从"可选加分"升为**必做**：

| 项 | 决定 |
|---|---|
| 算法 | `sha512crypt`（`$6$`），即 `crypt(3)` 的 SHA-512 变体：`$6$<salt>$<hash>` |
| 规范要点 | salt ≤ 16 字符（`[./0-9A-Za-z]`）；迭代 **5000 轮**（Drepper 原规范）；再用 `crypt` 变体 base64（`./0-9A-Za-z`）编码 86 字符 |
| 兼容目标 | glibc `crypt(3)` / busybox `cryptpw` / PAM `pam_unix` 都能直接校验通过 |
| 与现有链路的关系 | **内核登录仍走 `users.db` 的 SHA-256×1000**（不动，风险最低）；`$6$` 哈希作为**同一密码的第二份表示**写进 `/etc/shadow`。两套哈希从同一个明文派生，改密码时一起重写 |
| 读入方向 | 也支持**从 `$6$` 校验**（给将来的 `su`/`login` 用）：`crypt(3)` 校验函数与内核现有 `userdb64_check_password64` 并存，由调用方选路子 |
| 落地位置 | 新增 `kernel/sha512_64.h`（纯函数、无堆、无 libc）+ `kernel/crypt_sha512_64.cpp`（`$6$` 编码/解码/校验），配 `tests/sha512crypt_test.py`（**宿主侧用外部实现独立算同一组向量比对**，不许只自证自） |

**不允许做的事**：把 `$vimtu$` 直接写成 `$6$` 冒充 sha512crypt。那会让 Linux 工具"校验失败"却看不出原因 —— 比不做更坏。
正确做法是**真的把 sha512crypt 算对**，并用外部实现（Python `crypt` 模块 / `openssl passwd -6`）做交叉验证。

**风险提示（如实）**：`sha512crypt` 5000 轮在裸机内核里是纯 CPU 活。先给基准打点（`[CRYPT] sha512 rounds=5000 ms=N`），
若单次超过约 200 ms，就加"每进程只算一次并缓存"的门，**不要**让锁屏每帧去算。

### 4.4 gid：从"隐式等于 uid"改成"显式字段"

* `users.db` 的 11 字段里加**不进去**（格式已发版）→ 两条路：
  * 路 1（推荐，零格式变更）：继续用 `gid = uid`，但在 `/etc/passwd` 与 `/etc/group` 里**显式写出来**。语义正确（Linux 单用户组模型也是这样）。
  * 路 2：`users.db` 加第 12 字段 `gid`，`userdb64_load64` 对旧文件缺字段时回落 `gid=uid`（向后兼容）。
* inode 的 `uid/gid` 是 **u16**（`vfs64.h:296-297`）→ gid 上限 65535，够用；**不要**改成 32 位（那是盘结构变更，要升版本号 + 迁移工具）。

### 4.5 OOBE 与家目录

| 改动点 | 位置 | 做什么 |
|---|---|---|
| 安装向导收尾 | `setup64.cpp:1275-1383`（`install_write_user_conf`） | 除 `/etc/user.conf` 外，**同时写目标卷的 `/etc/passwd` `/etc/shadow` `/etc/group`**（此时已有用户名 + salt/hash，不需要内核参与） |
| 首次启动 bootstrap | `userdb64.cpp:549-581` | 建完 `users.db` 立刻调 `passwd_shadow_sync64()`（幂等） |
| XDG 八件套（运行期） | `userdb64.cpp:215-230`（`ensure_user_dirs64`） | `Desktop, Documents, Downloads, Music, Pictures, Videos, Public, Templates` 八个，全部 chown uid:gid 0755（`Desktop` 保持现行为），`Templates`/`Public` 按 0775 |
| XDG 八件套（构建期） | `tools/vpm_pack_win.py:168-198`（`preset_home_dirs`） | 同一份清单也要预置，否则 uid=1000 的程序建不了（**这就是 v0.13.0 修 `/home` 缺 Downloads 时踩的同一个坑**），并扩 `verify_home_dirs()`（`:225-235`）逐项回读 |
| root 家目录 | `userdb64.cpp:511-521,187-199` | 已是 `/root` 0700，**不动**，只补 XDG 八件套（root 也需要，很多 Linux 程序假设它存在） |

### 4.6 `/proc` 与权限的收口

* `/proc/self/status` 的 `Uid:/Gid:` 四值硬编码 1000（`syscall64.cpp:1056`）→ 改成读 `g_sess_cred`。**这是"假数据"，会骗过移植过来的程序**，优先级高。
* 锁定/冷却：`locklogin64.cpp:1680` 现在只 `g_pw_attempts++`。加"5 次失败冻结 30 s"（与 `/etc/shadow` 第 3/4 字段的语义对齐），并在串口打 `[LOCK] throttle n=5 wait=30s`。

---

## §5 阶段三方案：用户名热更新

### 5.1 死命令的落实（**已经在做，要加断言**）

`settings64.cpp:1396-1399` 已明确不重命名 home。方案把它固化成**可自动验证的判据**：

```
改名前：stat("/home/<old>") 必须成功，stat("/home/<new>") 必须 ENOENT
改名后：stat("/home/<old>") 必须仍成功（inode 号与 mtime 不变），stat("/home/<new>") 必须仍 ENOENT
```
→ 写进 `tests/rename64_test.py`，宿主侧再从卷里回读 inode 名做二次确认（不信串口自报）。

### 5.2 需要失效的 5 个缓存（这是"UI 不刷新"的全部原因）

| # | 缓存 | 位置 | 失效方式 |
|---|---|---|---|
| 1 | 锁屏像素缓存 | `locklogin64.cpp:1239,1262` `g_overlay_valid` | 置 0 |
| 2 | 锁屏头像缓存 | `locklogin64.cpp:899-906` `g_av_cache[4]`（键=avatar 路径） | 清表 |
| 3 | 开始菜单头像 | `startmenu64.cpp:1317-1328` `g_sm_av` | 清表 |
| 4 | 桌面目录 | `deskdir64.cpp:23,65-69` `g_dir` | 置空，下次重取 |
| 5 | 设置页/其它 | `settings64.cpp:717-725`（本身实时） | 只需重绘 |

（终端提示符 `terminal64.cpp:863-875` 是实时的，只要触发一次重绘。）

### 5.3 通知机制（零耦合、可观测）

```c
/* kernel/userdb64.h 新增 */
typedef void (*userdb_changed_fn64)(void);
void userdb64_on_changed64(userdb_changed_fn64 fn);   /* 各模块注册自己的 invalidate */
void userdb64_notify_changed64(const char* why);      /* rename/add/delete/passwd 后调用 */
```

`userdb64_notify_changed64()` 内部：遍历注册表 → 逐个调 fn → 打一行
`[USERDB] changed why=rename n=5 ok=5`（**这条打点就是判据**）。

好处：
- 锁屏/开始菜单/桌面**互不知道对方存在**，只注册一个函数指针；
- 任何新增的用户相关界面只要注册就能刷新，不会漏；
- 打点让"到底有几个订阅者失效了"变成可计数的事实。

### 5.4 改名的完整链路

```
终端 `userrename <new>`  或  设置页改名输入框
   ↓
userdb64_rename64(idx, new_name)      ← 只改 name 字段，home 字段不动（现有逻辑，加断言）
   ↓
userdb64_save64()                     ← 写 users.db
   ↓
passwd_shadow_sync64()                ← 重写 passwd/shadow/group（name 变了，home 路径不变）
   ↓
userdb64_notify_changed64("rename")   ← 打点 + 5 个缓存失效
   ↓
锁屏/开始菜单/桌面/设置 下一帧自动显示新名字（终端下一次 prompt 也是新的）
```

---

## §6 风险矩阵与回滚

| 风险 | 现象 | 防线 | 回滚 |
|---|---|---|---|
| 宿主 packer 丢弃 link（**最高**） | 卷重建后 `/bin` 不见了，开机 `/bin/shell.bin` ENOENT → 进不了桌面 | C4 改完 + `verify_links.py` 每次构建末尾硬断言（学 `vpm_check_elf.py` 的硬断言风格） | 别名表仍在（第 1 层兜底），**即使 link 全丢也能开机** |
| ELOOP / link 成环 | 解析卡死或栈爆 | 深度上限 8 + `-ELOOP` + `[VFS64] eloop` 打点 | link 只是兜底，删掉即回到别名 |
| `/apps` 是 link 导致开机 `mkdir` 失败 | 开始菜单 4 个种子项消失 | 开机分支改 `stat` 先行（`app64.cpp:892`） | 别名/软链接二选一 |
| `/System` 迁移漏改一处 | 壁纸/字体/图标之一空白 | 别名表与 `tcc_pack_win.VOL_ALIAS` **同一个常量数组**驱动（消灭"两处手工同步"） | 保留 `/System` 兼容 link |
| passwd/shadow 与 users.db 不一致 | Linux 工具看到的用户名与系统里不同 | 内核只写不读；`users64_test` 逐字段比对两边 | 删掉 passwd/shadow 即回到今天的状态 |
| 改名把 home 搬了 | 用户文件"丢了" | `rename64_test` 双向 stat 断言 + 宿主侧回读 | git 回滚（纯代码） |
| inode uid/gid 溢出 | chown 后权限错乱 | u16 上限写进文档 + `chown` 前校验 | — |

---

## §7 验收计划（每条判据怎么证）

| 新测试 | 判据 | 证据形态 |
|---|---|---|
| `tests/fhs64_test.py` | ①串口逐目录 `[FHS] dir=<x> kind=link\|dir target=<t> ok=1`；②旧路径 `stat` 成功；③`readlink` 返回新路径；④宿主侧从 `sysdisk.img` 回读 inode `type=3` 且 target 字节一致；⑤`/bin/vpm` 与 `/usr/bin/vpm` sha256 相同 | 串口 + 宿主回读（**两条独立**） |
| `tests/users64_test.py` | ①`/etc/passwd` 行数 = 用户数+1、字段数 7、uid/gid 正确；②`/etc/shadow` 0600、字段数 9、前缀 `$vimtu$1$`；③`/etc/group` 有同名组；④XDG 八件套全部存在且 `uid==1000`；⑤与 `users.db` 逐字段比对；⑥`/proc/self/status` 的 Uid 不再硬编码 1000 | 串口 + 宿主从卷读回文本逐行解析 |
| `tests/rename64_test.py` | ①改名前后 `/home/<old>` inode 号 + mtime **完全不变**、`/home/<new>` 始终 ENOENT；②`[USERDB] changed why=rename n=5 ok=5`；③锁屏/终端 prompt/设置页三处出现新名字（串口打点 `[LOCK] user=`、`[TERM] prompt=`、`[SET] user=`）；④宿主回读 users.db 的 name 字段已变、home 字段未变 | 串口 + 宿主回读 |
| 回归 | 现有 11 套 + 新增 3 套 | 同 v0.13.0 纪律：单套串行、失败先判 flake 再判回归、**判据不许放宽** |

---

## §8 分批交付（建议顺序，每批可独立发版）

| 批 | 内容 | 预估 | 为什么这个顺序 |
|---|---|---|---|
| **B1** | C1–C4 四处能力 + `verify_links.py` + 4 个基础 link（`/bin /sbin /lib /lib64`）+ `fhs64_test` | 大 | **先有"能安全放软链接"的能力**，才敢搬任何目录。这一批不动现有目录，风险最低但价值是所有后续批次的前提 |
| **B2** | 无别名覆盖的私有目录（`/mpy /pexcorpus /Pictures /opt/vpm/repo`）迁移 + link 兜底 | 中 | 这些目录错了也只影响单个应用，**不会挡住开机** |
| **B3** | `/System` → `/usr/share/vimtu` + 别名表改成单一常量源 | 中 | 视觉相关，出错立刻看得见（壁纸/字体/图标） |
| **B4** | `/apps` → `/usr/share/applications` + 开机 `stat` 先行 | 小 | 与 B3 同类但更小 |
| **B5** | FHS 补齐：`/var/log /var/cache /var/tmp /usr/local /boot /run /srv /media /mnt /dev /proc /sys` 空目录占位 + `/etc/os-release` | 小 | 纯加法，零风险；让 `ls /` 立刻合规 |
| **B6** | **三生态地盘（见 §3.0）**：建 `/opt/windows` 骨架（`drive_c/windows/system32`、`Program Files`、`users`、`registry/`）+ `/opt/vimtu` 骨架；`peload` 的 `C:\`/`Z:\` 映射收进**单一函数** + 打点 `[PE] map C:\ -> /opt/windows/drive_c ok=1` | 中 | 与目录重构解耦；越早定地盘，以后越少返工 |
| **B7** | `sha512crypt($6$)`（**必做**，§4.3）+ `passwd/shadow/group` 双写 + OOBE + XDG 八件套（运行期+构建期）+ `/proc` uid 收口 | 大 | Linux 生态的账号大门；先算对哈希再上双写，顺序不能反 |
| **B8** | 用户名热更新通知机制 + 5 缓存失效 + `rename64_test` | 小 | 依赖 B7 的同步器，逻辑最简单 |

**总纪律**：每批都整跑 `build64.sh` + 全量回归；每批独立写交接单；**判据与被测目标解耦**（串口自报不算数时要有宿主侧回读）。

---

## §9 我能立刻给出结论的三件事

1. **不会把系统弄坏**：引导链全裸 LBA（§0-A），加上"别名表永远先命中"的三层兜底，最坏情况是"某个新目录的 link 失效，但别名兜底仍然生效"。
2. **最大的坑不是内核，是宿主打包器**：`tcc_pack_win._rec_name()` 会把 link 当垃圾丢弃（§0-C），这条不修，任何软链接都会在构建链的下一个 packer 里蒸发。
3. **第三阶段（改名）其实已经做了一半**：`settings64.cpp:1396-1399` 已经没在搬 home。真正缺的是 5 个缓存失效 + 一条能自动证明"home 没动"的断言。
