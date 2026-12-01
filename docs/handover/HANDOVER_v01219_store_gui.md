# HANDOVER v0.12.18→v0.12.19：手搓统一应用商店 GUI（工程二落地）· 下一战：工程三 apt 底层

> 版本：`VIMTUOS_VERSION="0.12.19"`
> 日期：2026-12-01
> 上游：[HANDOVER_v01217_vpm_ok.md](HANDOVER_v01217_vpm_ok.md)（工程一封存单）、
> [HANDOVER_vpm_engineering1.md](HANDOVER_vpm_engineering1.md)（vpm 实现过程）
> 本单是**封存单**：只记"现在能做什么、下一步做什么、别踩什么坑"。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'            # 0.12.19
(Get-Item build64\kernel64_os.bin).Length                       # 3,666,480
(Get-Item build64\store\store.elf).Length                       # 96,568
Select-String build64\store\store.elf -Pattern 'store' -List     # 只是确认文件在
py -3 tests\appstore64_test.py                                  # 28/28 PASS（约 6 min，需 QEMU）
py -3 tests\vpm64_test.py                                       # 14/14 PASS（约 5 min）
py -3 tests\viewer64_test.py                                    # 137/137 PASS（.deb 路由已改判据）
py -3 tests\vpm_host_test.py                                    # 79/79 PASS（宿主侧引擎）
py -3 tests\vpm_host_test.py 之前先跑 bash user/vpm/build_vpm.sh --host
```

发布产物（GitHub Release `464497913`，tag `v0.12.19` = `130450d6` → commit `d534452d`）：

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,668,544 B | `c350e137e48b80dd132d50fa99e67479ae5fe2c3a54a286ed4b8222b17743c3e` |
| `vimtu64-64.img` | 47,893,504 B | `646d884621a3d6ed88fdf3fefb147e9ee2bfa7ad579a51649f9c63ad328882ac` |

（旧版 v0.12.18 的附件 id/size/digest/updated_at 与发布前快照**全等**，一字未动。）

---

## §1 本版做成了什么：商店 GUI 实机 28/28 + 像素 21/21

### 1.1 一条命令、一个文件

```
run /bin/store          ← 实机只敲这 15 个字符
```
无参数时商店逐行执行 `/etc/store/task`（`tools/store_fixture_task.txt` 被装进夹具卷）。
链路：`update` → 分类 → 滚动 → 点行 → 搜索 → 安装（带 2 个依赖）→ 卸载 3 个包 → 打开 `.vpm`/`.deb` 进详情。

### 1.2 实机判据（tests/appstore64_test.py，28/28）

```
R1  启动并进入桌面
R1b task 跑完（[STORE] done frames=28 blit_min=30 blit_max=560 full=1 partial=27 paints=1）
R2  [STORE] ver=1 pid=25
R3  [STORE] wm path=/lib/wm.elf pid=26      R3b [WL64] composer pid=26
R4  [STORE] surf id=1 w=900 h=560 shm=5 map=0
R5  [STORE] fonts latin=12220 cjk=1119440 ok=1        R5b cjk > 0
R6  [STORE] repo cmd=list packages=3 installed=0 rc=0 lines=6
R7  [STORE] cats all=3 installed=0 upgradable=0 native=3 linux=0 windows=0
R8  [STORE] frame … blith=<560（见过 30/478/508/530/560）   R8b done … partial=27
R8c [WM] blitpolicy … rect_px < 504000（合成器侧独立见证）
R9  [STORE] scroll from=0 to=0 rows=6 repaint=0 blith=0（夹具只有 3 包 → 夹住即不重绘）
R10 [STORE] click x=206 y=136 hit=list-row idx=1
R11 [STORE] search kw=greet hits=2
R12 [STORE] install name=greet-app pid=31
R12b/R12c progress 5 条、distinct=4、pct 单调不减 [20,45,90,100,100]
R13 [STORE] install done name=greet-app code=0 state=installed progress=100
R14 装完不重启：repo cmd=list packages=3 installed=3
R15 [STORE] remove done name=greet-app code=0 state=available
R15b 三个包卸完：repo cmd=list … installed=0
R16 [STORE] open file=/opt/store/deb/vpkg-debdemo.deb mode=detail
R16b [STORE] detail name=vpkg-debdemo …
R17 无 PANIC / 无 TRIPLE FAULT / 无 [STORE] FAILED
```

### 1.3 像素判据（scratch 工具 `shot_store.py` + `check_shots.py`，21/21）

`screendump` 抓 1280x800 的 PPM，宿主侧自己按颜色找到商店客户区（不假设居中，也不受 25px 标题带影响），
再逐区域核对：

```
列表页 PASS×11：顶栏渐变 / 搜索框 0x232833 / 刷新按钮 0x4C8DFF / 侧栏卡 0x1B1F27 /
              侧栏选中 0x2A3A57 / 三行图标色互不相同 / 图标色块 >200 px /
              行内状态按钮强调色 / 列表区抗锯齿墨迹 >300 px / 亮暗两种文字都在 / 状态栏进度槽
详情页 PASS×10：同上（详情面板里图标 48x48 + 标题 + 摘要 + 两个按钮都画出来了）
```

工具留在 `$PI_SCRATCH_DIR\shot_store.py`、`check_shots.py`（下一轮可以直接复用：
**GUI 必须抓像素，串口判据证明不了"看起来对不对"**）。

---

## §2 下一轮最高优先级：工程三（apt 底层）

按用户的三大工程，工程一（vpm）、工程二（商店）已完成，剩工程三：

1. **fcntl/flock**：`fcntl(72)` 已在（F_GETFL/F_SETFL/F_GETFD/F_SETFD），**没有 flock**。
   dpkg 的 `flock` 走 73 号（未实现）。最小实现：按 inode 记一个属主表 + 阻塞等待。
2. **clone(CLONE_VM|CLONE_THREAD) + futex + COW**：前置清单见
   [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4。dpkg 的 `dpkg-deb` 子进程与
   `--force-*` 并发要靠它。
3. **dpkg preinst/postinst + pty**：`/bin/vpkg` 现在**明确拒绝**带维护者脚本的 deb（`VP_E_UNSUP`）。
   要跑脚本就得有 `fork+exec /bin/sh` + pty（`ioctl(TIOCSCTTY)` 之类）。
4. 顺手：`tests/vpkg64_test.py` 仍是坏的（v0.12.13 起硬要求 `build64/store/store.elf`，
   文件名变了但断言没改）→ 要么改判据，要么以 `tests/vpm64_test.py` 为准并删除旧脚本。
5. `user/store/build_store.sh` 末尾那条 `≤96 KiB` 断言仍是过期判据（只对 64 KiB 装载区的小程序成立）；
   `store.elf` 走 `tools/vpm_check_elf.py` 的**大映像窗口 + 8 MiB 上限**。

---

## §3 已知边界 / 未做（如实）

- **商店不接受键盘输入**：搜索框只显示关键词，实际搜索由任务脚本 / `st_action_search()` 驱动。
  下一步要真输入就得接 `V64_NV_KEY_DOWN` 的字符映射 + 光标。
- **分类只到 `type` 三源**（native/linux/windows）+ 三种视图（全部/已安装/可升级）。
  索引里 `Section` 被 vpm 解析了但**没进 JSON**（`user/vpm/vp_src.c:714` 有 `o_section`，
  `cmd_list` 的 JSON 里没有这个字段）→ 想要"游戏/开发/系统"这类分区，得先扩 JSON。
- **`.deb` 详情只按文件名猜包名**：`open` 拿到的路径去掉目录/扩展名/`_版本` 尾巴后去索引里查；
  查不到就如实显示"索引里没有这个包"。不解析 deb 的 control。
- **夹具只有 3 个包**：列表填不满 8 行 → 滚轮走的是"夹住不动 = 不重绘"（`repaint=0 blith=0`）。
  真正的滚动重绘要包数 > 8 才能触发（代码路径与判据都在）。
- **索引签名仍未做**：`VP_E_SIG` 只是占位。
- `.deb` 只支持 gz / 无压缩（xz/zstd 明确拒绝，提示用 `/bin/vpkg`）。
- 真机 `[FB64]` 两行仍 UNVERIFIED（历史遗留）；IDE 装载 2 s 未达成。
- **⚠ 已知偶发（未修，如实登记）**：`install` 大约 **1/6** 概率返回 `code=11`（`VP_E_IO`），
  紧接着的那条命令会被残留 journal 卡成 `code=14`（`VP_E_TXN`）。
  实测分布：同一镜像 6 次里 5 次全绿、1 次红；v0.12.18 的 CLI 链路（无并发读者）14/14 稳定。
  **怀疑**：商店每 150 ms 读一次 `/var/lib/vpm/progress`，与 vpm 自己的写盘在同一块 IDE 盘上并发
  （`kernel/ata64.cpp` 的注释写过"命令列表/DMA 暂存页池全驱动共享 → 静默坏读"）。
  已做的缓解：限速到 150 ms（原本每帧 60 Hz）。**没有做的**：失败重试（那会掩盖真问题）。
  复现办法：连跑 `py -3 tests\appstore64_test.py --keep`，失败时保留的 `serial.log` 里有
  vpm 自己的失败原因（`[VPM] install FAILED …`）。下一步要么把 vpm 的写盘与商店的读盘彻底错开
  （例如 vpm 写进度改成写内存页 + 商店读 shm），要么在内核 IDE 层给出可证明的串行化。

---

## §4 踩坑清单（下一轮开工前务必看）

1. **脏区 ≠ 重画**。`wl_surface_damage` 只负责"提交上屏"，**画布还得自己重画**。
   v0.12.19 第一版就是只 damage 不重画，屏幕上一直是首帧（列表空白、详情不出现），
   而串口判据全绿 —— 只有 screendump 才抓出来。现在的落地方式：
   `st_paint_dirty()`（按脏区画对应分区）→ `st_flush()`（把同一个 bbox 交上去）。
2. **`##ST-PID` 与 `##ST-DONE` 只差第 6 个字符**（`acc[5]` 是 'P'/'D'，别用 `acc[3]`，它恒为 'T'）。
   写错的症状很隐蔽：`repo cmd=update rc=28 lines=0` —— 28 其实是 vpm 的 pid。
3. **管道读不要一字节一次**。`read(fd, &c, 1)` 连读 11 次时实测出现过命令行变 `pist` 的串味
   （内核每个字节都打一行 `[FD64] pipe read n=1`）。改成**整块读 64 B + 用户态切行**后稳定。
4. **`vpm list` 读的是 `/var/lib/vpm/lists` 缓存**，不先 `vpm update` 就是
   `[VPM] merge sources=0 packages=0 skipped=2`（列表空）。商店启动流程因此是 update → list。
5. **`vpm list --json` 的对象之间没有换行**（`cmd_list` 用 `out_raw` 拼一行）。
   按行切只能解析到第 1 个包；要按 `"name":"` 找对象起点、回退到 `{`。
6. **`int 0x80` 的 `write` 旧行为只认 fd==1**（`kernel/syscall64.cpp`），于是 ring3 的
   `dup2(stdout→pipe)` 完全不成立。本版改成"fd 表里有非 tty 槽位就走 fd64"。
   这条也是工程三（抓子进程输出）的地基。
7. **fork 页预算 256 页**：商店映射 2 MB 画布 + 1.1 MB 字库后**不能再 fork**，
   所以 vpm 调用走"预 fork 的 runner"（在字体/画布之前 fork）。
8. **夹具卷 `--fresh-vol 9000`** 实际落成 8192 扇区（4.00 MiB）：四份子集字库 1.16 MB +
   store 96 KB + vpm 148 KB + repo，够用；再塞东西要加大。
9. `--src`/`--store` 的卷内路径会被 `alias_vol_path` 改写（`/bin/`→`/usr/bin/`、
   `/Fonts*`→`/System/fonts/`），盘上是别名路径，guest 里按原名照样打开（双向都验过）。
10. **构建链**：卷链是"每个 packer 读上一块卷、写下一块"，**最后一个 packer 必须带
    `--system $BUILD/system.img --disk $BUILD/sysdisk.img`**，否则新文件只落在 `xxxvol.img` 里、
    `sysdisk.img` 还是上一版（v0.12.19 第一跑就是这么踩的：`sysdisk` 的卷扇区数没变）。

---

## §5 收尾状态

- `Get-Process qemu-system-x86_64` = **0**
- `git status --short`：只剩历史遗留 `D res/wallpapers/5.jpg` + `Fonts/*`（故意不提交）
- 本轮新增文件全部入库；工作区干净。
