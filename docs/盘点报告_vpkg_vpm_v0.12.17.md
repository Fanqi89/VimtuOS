# 家底盘点报告：vpkg / .deb 解包 / 商店接口（v0.12.17 基线）

> 日期：2026-12-01　基线：`VIMTUOS_VERSION="0.12.17"`（tag `8df76720`）
> 方法：只读盘点，逐条给 `文件:行号` 证据。**没有实测的一律标注 UNVERIFIED。**

---

## 问题一：目前的 `vpkg` 源码里到底实现了什么？有没有状态数据库？

**有，而且不止是个壳子——但它不是包管理器，是"单包安装器"。**

已实现（有代码 + 有测试）：

| 能力 | 证据 |
|---|---|
| 仓库索引 `/opt/vpkg/index.json` 解析（name/version/arch/type/file/size/sha256/depends/manifest） | `user/store/vs_pkg.c:145`、`:212` |
| 已装库 `/var/lib/vpkg/installed.json`（name/version/arch/type/bytes/sha256/src/**files[]**） | `vs_pkg.c:243`/`:320` |
| 落盘文件清单（4096 条/包，全库共用 8192 条池，mmap 增量分块） | `vs.h:65`-`68`、`vs_pkg.c:917` |
| `.vap64` 解析 + 安装（magic/CRC/名字一致性） | `vs_pkg.c:443`/`:1019` |
| 真 `.deb` 解析（ar → control.tar.{gz,xz,zst} → data.tar.*） | `vs_pkg.c:491`/`:554`/`:619`/`:1144` |
| gzip/DEFLATE、xz+LZMA2、zstd 三种解压 | `vs_gzip.c`、`vs_xz.c`（核 = `third_party/lzma`）、`vs_zstd.c` |
| sha256 / 尺寸 / 空间 / 已装 / 依赖 五类前置校验 + 分类退出码 `VS_E_*` | `vs.h:32`-`47`、`vs_pkg.c:1541`-`:1569` |
| 卸载按落盘清单删文件 + 自底向上清空目录 | `vs_pkg.c:1616`-`:1680` |
| 装/卸同步 `/etc/apps.json`（开始菜单 + 桌面） | `vs_pkg.c:709`-`:758`，调用点 `:1089` |
| 同一份字节以 `argv[0]` 变成 `dpkg`/`apt` 前端 | `user/store/vpkg.c:102`-`:128` |

**状态库的致命弱点（三条，都是代码级问题）：**

1. **写库不原子**：`vs_db_write → vs_write_file` 是 `O_WRONLY|O_CREAT|O_TRUNC` 原地截断（`vs_io.c:160`），没有 `tmp + rename`、没有 `.bak`。中途断电 = 半截 JSON。
2. **读库把"错"当"空"**：`vs_db_load` 里 `if (len < 0) return VS_OK;`（`vs_pkg.c:293`）——权限错/超 256 KiB/损坏 一律当 0 条，**下一次 install 会把整库重写成只剩新装的那一条**。索引同理（`:216` 把"超 64 KiB"报成 `index not found`）。
3. **没有任何事务概念**：DB 是安装的**最后一步**（`vs_pkg.c:1602`），文件早已落盘；任何失败路径（`:1342`/`:1351`/`:1360`/`:1093`/`:1596`/`:1604`）**都不删已写文件**。全文件只有两处 `vs_unlink`（`:1314` 符号链接重建、`:1638` 卸载）。典型：第 9 个包在 `:1596` 报"空间不足"时，`/bin` 里已经有它了。

---

## 问题二：之前移植的 `.deb` 解包逻辑，能不能直接作为新系统的底层后端引擎？

**能作为"解包后端"，不能作为"包管理引擎"。** 分开算账：

**可以复用（真金白银，别重写）**
- `ar` 外壳 + `ustar` + `control` 解析：`vs_pkg.c:491`/`:554`/`:619`（含 `Depends` → `ndep`，`:635`-`:653`）。
- 三种解压：`vs_gzip.c` / `vs_xz.c` + `third_party/lzma` / `vs_zstd.c`。xz 是单块 + 单 LZMA2（多块/BCJ/Delta 明确拒绝：`vs_xz.c:22`-`29`），zstd 拒字典帧（`vs_zstd.c:13`）。**边界清晰、失败可分辨**——这是最值钱的部分。
- sha256、statfs、目录枚举（自有 ABI 50/51/52）：`vs_io.c:290`/`:233`/`:243`。

**必须重写（结构性问题，不是打补丁能救的）**

| 缺陷 | 证据 | 工业级要求 |
|---|---|---|
| **上限 8 个包** | `vs.h:53` `VS_MAX_PKGS 8`，触发点 `vs_pkg.c:233`/`:310`/`:1596` | 无硬上限（动态表） |
| **依赖只解一层、不递归** | `vs_pkg.c:989`-`:1016` `dep_check`，文件头 `:18` 自述 | 递归闭包 + 自动装 |
| **不认版本约束** | 索引 depends 是纯字符串（`:166`-`:183`）；deb 的 `(>= 2.34)` 被直接丢弃（`:644`） | `>=`/`<=`/`=`/`<<`/`>>` + 版本比较 |
| **不认 Provides/Conflicts/Replaces/Breaks** | 全文件零命中 | 虚包、替代、冲突检测 |
| **无拓扑排序** | 无装序计算代码 | Kahn + 确定性 tie-break |
| **路径/名字上限** | `VS_FILE_MAX 128`（= 内核 `VFS64_PATH_MAX`，`vfs64.h:210`，**不能改**）、包名 ≤31（`vs_pkg.c:381`） | 长度受内核约束，但长 Debian 包名（`libx86_64-linux-gnu-perl`）**装不上**，必须如实拒绝而不是截断 |
| **tar 名 192 B 缓冲静默截断** | `vs_pkg.c:1189` + `:571`-`:575` | 超长必须报错 |
| **无 HTTP** | `vpkg.c:113`-`:122` 明写"远程仓库需要 HTTP，当前未启用" | 远程索引 + 下载 |
| **无多源** | 常量唯一 `VS_INDEX_PATH`（`vs.h:74`） | `/etc/vpm/sources.list` 多源合并 |
| **无签名** | 全目录无 gpg/signature；索引自身不自校验（改 index.json 即可换 sha256） | 索引签名 |
| **mmap 只 bump 不 free** | `vs_io.c:375`，装一个 deb 要吃 >17 MiB（`:1166`），区内 ~15 MiB（`vs_pkg.c:765`） | 装第二个包就可能 `E_NOMEM` |
| **维护者脚本一律拒** | `vs_pkg.c:1189`-`:1207` `VS_E_SCRIPTS` | 工程三要补 preinst/postinst + pty |

**体积铁律（决定新引擎怎么写）**：ring3 二进制的**唯一硬上限是 96 KiB**（内核读盘缓冲，构建期自检 `user/store/build_store.sh:144`）；装载窗口可挪到 `4GiB+576KiB` 起的大映像区（`vpkg64.ld:27`、`elf64.cpp:480`）。当前 `vpkg.elf = 80,112 B`，**只剩 ~16 KiB 余量**。所以新引擎：`-Os`、无 printf、大表一律 mmap、**xz/zstd 不进 vpm**（gz 进）。

---

## 问题三：现有的图形化应用商店是通过什么接口调用底层安装的？

**答案：它已经不存在了。完成度 0%，不是"半成品"。**

- `user/store/store.c` 在 **v0.12.13** 被整体删除 551 行（commit `16b04ac4`，`git log -- user/store/store.c` 可复现）。
- 构建不再产 `store.elf`（`user/store/build_store.sh:83`-`88`）；卷里也没有 `/bin/store`（`build64.sh:1611`-`1615` 记录下线三动作；`store_pack_win.py:54` 的 `STORE_VOL` 参数位仍在但 build64.sh **从不传**）。
- 历史接口是 **fork/exec `/bin/vpkg install <name>` 子进程**（因为 `-DVS_STORE_GUI` 把 deb 的 ar/tar/control/xz 全裁掉了：`vs_pkg.c:394`/`:474`/`:1114`/`:1576` 等 `#ifndef VS_STORE_GUI`）——今天这条路径**整段不存在**。
- 残留技术债：`vs.h:16`、`build_store.sh:71`、`vs_pkg.c:468` 仍写着 store.c 的注释；`build_store.sh:72` 仍编 `-DVS_STORE_GUI` 的对象但**没有任何链接行用它**（纯空转）。

**验收测试与实现已脱节（必须一起修）**：`tests/vpkg64_test.py` 在夹具阶段硬要求 `build64/store/store.elf`（`:57`/`:408`-`:411`），文件已不产出 → **整个测试 `return 2`，一条断言都跑不到**；后半段 GUI 断言（`:826`-`:1047`）针对已删除的 `/bin/store`。

---

## 文件关联现状（`explorer64.cpp` 路由表）

| 扩展名 | 现状 | 证据 |
|---|---|---|
| `.deb` | **拉起 `/bin/vpkg` 但第三个参数传 0**（文件路径没传）→ 打 usage、`rc=1` | `explorer64.cpp:1354`、`:2681`-`:2693` |
| `.vap64` | 无专属路由（走到未知后缀） | `:1345`-`:1362` |
| `.exe` | **真执行**：`/bin/peload`（ring3 PE32+ 装载器，含重定位 + IAT 桩表） | `:1352`、`:2677` |
| 图片/文本 | `/bin/viewer` / 只读预览 | `:1345`-`:1362` |

补一条如实边界：终端 `run /x.exe` **不走 peload**（`app64_run_any64` 只认 ELF 与 VAP64 魔数，`app64.cpp:358`）。
另：`exp_spawn64` 只支持**一个** argv 参数（`explorer64.cpp:1411`-`:1416`），"双击即装"必须改这个签名。

---

## 差距矩阵：距离"工业级 vpm"还差什么（本轮的工程量清单）

| # | 用户要求 | 现状 | 本轮做法 |
|---|---|---|---|
| 1 | 自定义完整包格式 + 构建工具 | `.vap64` 只有 name/version/arch/depends/manifest，**无 conflicts、无逐文件哈希** | 新 `.vpm`（VPM1）：control 文本头 + 逐文件 `File: <sha256> <size> <mode> <path>` + gz payload；`tools/vpm_build.py` |
| 2 | 完整依赖解析（远程索引 + 拓扑排序 + 自动装齐） | 一层、无版本、无拓扑、无 HTTP | 全部重写：`vp_rel.c` + `vp_src.c` + `vp_http.c` |
| 3 | 本地状态库 + list/remove（连带清文件） | 有，但无事务、8 包上限、读错当空 | 重写 `vp_db.c`（原子写 + 全量清单 + 反向依赖检查 + 清 `/etc/apps.json`） |
| 4 | 事务与回滚 | **完全没有** | `vp_txn.c`：journal → backup → apply → commit；启动时自动回滚未提交事务 |
| 5 | 多源 `sources.list`（type=linux/windows/native）+ 合并 | 无 | `vp_src.c`：解析 + 按优先级合并 + 同包取最高版本 |
| 6 | 判断基线可跑 | `tests/vpkg64_test.py` 已破 | `tests/vpm_host_test.py`（宿主秒级）+ `tests/vpm64_test.py`（QEMU 实机） |

---

## 结论（三句话）

1. **底座是真货**：解包/哈希/压缩/文件清单/注册表这一层能直接用，`.deb` 已经装得进去、装出来的程序跑得起来。
2. **上层是空壳**：没有事务、没有递归依赖、没有版本约束、没有多源、没有 HTTP、8 个包封顶，读库错当空库——**这六条都是"看起来能装，出事全丢"的类型**，必须重写而不是加参数。
3. **商店归零**：GUI 商店已被删除、测试已失效、双击 `.deb` 连路径都不传。工程二是"从零手搓"，不是"修一个 UI"。
