# HANDOVER v0.12.19→v0.12.20：并发修复 + 键盘输入 + 文件锁（工程三第 1 批）· 下一战：clone/futex 线程

> 版本：`VIMTUOS_VERSION="0.12.20"`
> 日期：2026-12-01
> 上游：[HANDOVER_v01219_store_gui.md](HANDOVER_v01219_store_gui.md)（工程二封存单）
> 本单是**进行中单**：§6 明确写了"还没做完的部分"，不许当成封存单读。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'            # 0.12.20
(Get-Item build64\kernel64_os.bin).Length                       # 3,683,152（见 §5）
git rev-parse v0.12.20                                          # f6978d91…（annotated → fcdea528）
py -3 tests\flock64_test.py                                     # 文件锁跨进程（本批新增）
py -3 tests\appstore64_test.py                                  # 商店（含 R18 键盘 / R19 管道进度）
py -3 tests\vpm64_test.py                                       # vpm 链路（回归）
py -3 tests\vpm_host_test.py                                    # 宿主侧引擎（回归；先 bash user/vpm/build_vpm.sh --host）
```

---

## §1 本版做成了什么

### 1.1 并发 Bug：从**源头**掐掉"商店读进度文件"

v0.12.19 登记的偶发（`install` 约 1/6 概率 `code=11` VP_E_IO，随后被残留 journal
卡成 `code=14`）本轮处理方式：

1. **先复现**：连跑 4 轮旧镜像 `tests/appstore64_test.py --keep` → **4 轮全绿，没复现**
   （1/6 概率下 4 次全绿的概率约 48%，属正常；如实记录，不假装"复现不了就不存在"）。
2. **按结构定位**：商店每 150 ms `open/read/close` 一次 `/var/lib/vpm/progress`，
   而 vpm 同时在**同一块 IDE 盘**上写包文件与状态库。这不是"锁没加"，而是
   **一次完全不必要的并发磁盘访问**。
3. **修法（本版落地）**：
   * vpm 新增开关 `--machine-progress`：每个阶段额外往 **stdout** 打一行
     `##ST-PROG <phase> <pct> <name>`；
   * 商店的 runner 给**每条** vpm 命令追加这个开关，`st_run_poll` 截走协议行 →
     `st_vpm_progress_feed()`；
   * **商店的帧循环里"读进度文件"的那段代码已被整段删除**（`st_vpm_progress_track`
     只剩兼容外壳，无人调用）。
   * 结果：vpm 事务期间商店**一次盘都不读**，并发窗口从"每次 install 几十次"降到 0。
   * 进度文件仍然由 vpm 照写（CLI 用户 `/var/lib/vpm/progress`、外部工具要靠它）。

### 1.2 状态库并发：vpm 事务锁（flock 落地后的第一个使用者）

* 写者（`update` / `install` / `remove` / `recover`）= `VP_LOCK_EX`，**阻塞等**
  （内核有界 30 s）；拿不到 → `VP_E_TXN(14)` + 明确提示"另一个 vpm 正在运行"；
* 读者（`sources` / `list` / `search` / `info`）= `VP_LOCK_SH | LOCK_NB`，
  拿不到就**不打锁继续读**并打 `[VPM] lock read skip`（**已知弱化**，为了不让商店界面
  冻 30 秒；如实登记在这里，不是隐形行为）；
* 释放放在外壳里（`run_one_body` 有 10 多个提前 return，逐个加清理必漏）。

### 1.3 商店键盘输入（v0.12.19 §3 第一条遗留）

* `StApp` 新增 `kwfocus` / `kwcaret`；`st_click` 现在是**唯一的键盘焦点迁移点**
  （点搜索框拿走焦点、点别处放掉；与内核 `ev64_route64` 的"指针按下才迁焦点"同一设计）。
* `st_key` 支持：可打印 ASCII 插入（**中点插入**，不是只能追加）、退格、左右移动光标、
  回车 = 按当前词搜索、Esc = 先退焦点再关面板最后关窗。
* 搜索框有焦点时画**强调色边框 + 光标**（光标 x 用 `st_text_w` 量前缀宽度，
  字库是抗锯齿的，不能按等宽硬算）。
* 内核侧不用改：`ev64_key_press64` 送来的 `code` **就是解码后的字符**
  （`kernel/input.cpp` 的 `kbd_map` / `kbd_map_shift` 已做完 Shift/Caps）。
* 如实边界：**没有输入法**，只能 ASCII。

**键盘的判据**：`tests/appstore64_test.py` 的 R18a..R18e 五条（实机 34/34 里的一部分）+
`[STORE] task type chars=5 kw=greet caret=5`。
★ **像素判据这一轮 UNVERIFIED**（如实登记）：`screendump` 的"未聚焦"那张正常
（客户区定位到 (191,120)、搜索框墨迹 11,116 px），但"聚焦后"那张截在商店**退出之后**
（整屏 640k 纯黑 + 白字 = 终端），所以"强调色焦点框 / 光标竖条"没有拿到像素证据。
取样脚本留在 `$PI_SCRATCH_DIR\shot_kw.py`（时机不对），下一轮改法写在 §3。
### 1.4 文件锁：`flock(73)` + `fcntl(72)` 的记录锁（工程三第 1 批）

新模块 `kernel/flock64.cpp` / [flock64.h](../../kernel/flock64.h)：

| 项 | 实现 |
|---|---|
| 锁表 | 固定 64 槽 `{卷号, 路径, 属主 pid, 模式, 重入计数}`；满了 `-ENOLCK(37)` |
| 键 | `(统一卷号, 规范化路径)`——不是 inode。**差异如实登记**：rename 会换键（dpkg/apt/vpm 干活期间不 rename 锁文件） |
| 归属 | **进程（pid）**，不是打开文件描述。fork 出来的子进程**不继承** |
| 冲突 | 同属主永远成功（重入计数 +1）；不同属主只要有写锁就冲突 |
| 阻塞 | 有界 30 s（`FLOCK64_WAIT_MS`），`task_sleep_ms64(5)` 让出，超时 `-EAGAIN(11)` |
| 退出回收 | `proc64.cpp` 的 `p64_exit64` / `proc64_destroy64` 两条路径都调 |
| close 回收 | `fd64_close64` 调 `flock64_on_close64`（POSIX 记录锁语义） |
| fcntl | `F_GETLK(5)` / `F_SETLK(6)` / `F_SETLKW(7)`，struct flock = Linux x86_64 的 32 B 布局；**只支持整文件锁**，区间锁如实 `-ENOSYS(38)` |
| 打点 | `[FLOCK64] flock|wait|release|fcntl|deny|selftest …`（格式见 flock64.h，已冻结） |

**两条独立证据**（缺一不许说绿）：
1. 内核自检 `[FLOCK64] selftest PASS` —— 只证**记账**（找锁/冲突判定/槽满边界）；
2. ring3 跨进程 `vpm lockprobe`（`tests/flock64_test.py` 判 18 条）：
   ① 自己拿 EX rc=0 ② 同 pid 再拿 rc=0（可重入）③ **子进程**拿 EX|NB 被拒 `rc=-11`
   ④ 子进程阻塞等，**在父进程放锁之后**才拿到（日志顺序可证）⑤ 子进程**带锁退出**后
   父进程立刻拿到（退出自动放锁）⑥ fcntl `F_SETLK` 成功、子进程 `F_GETLK` 报出**父进程 pid**。

---

## §2 本轮修掉的真 Bug（每条都有实机证据）

1. **`flock64.cpp` 的弱引用链接名错了**：`proc64_current_pid64` 用 `extern "C"` 声明，
   而定义是 C++ 链接名 → 编译期报 "different language linkage"。改成不加 `extern "C"`
   （与 `fd64.cpp` 同一写法）。
2. **`flock64_proc_release64` 同一个坑，但这次是静默失效**：`proc64.cpp` 里写成
   `extern "C" ... __attribute__((weak))`，定义是 C++ 名 → **弱符号永远为 0，退出回收整条不执行**。
   实测症状：`[LOCKPROBE] after-child-exit ex nb rc=-11`（子进程死了锁还在），
   而且**一条 `[FLOCK64] release` 都没有**。改成不加 `extern "C"` 后全绿。
   ★ 教训：弱引用 + `extern "C"` 的组合**必须**去头文件核对链接名，否则失败是**无声的**。
3. **两个内核的链接行是显式列对象的**（不是 glob）：`kernel/flock64.cpp` 只加进
   `SRCS_CORE` 会得到 `ld.lld: undefined symbol: flock64_flock64`。必须同时加进
   **两条**链接行（`kernel64.elf` 用 `$BUILD/flock64.o`，`kernel64_os.elf` 用 `$BUILD/os/flock64.o`）。
4. **`##ST-PROG` 与 `##ST-PID` 前 6 个字符完全相同**（都是 `##ST-P`）：判定必须看下标 6
   （`'I'`=PID / `'R'`=PROG）。v0.12.19 在 `##ST-PID`/`##ST-DONE` 上踩过同类坑（当时错用 `acc[3]`）。
5. **vpm 任务模式下不能 fork**：任务模式先 `boot_state(1)`（把几张大表 mmap 出来），
   而 fork 是**整页物理复制、上限 256 页**。实测 `[PROC64] fork FAILED reason=copy-or-limit
   why=3 pages=256 max=256` → `-ENOMEM`，探针一条都没跑完。
   修法：`task_head_is("lockprobe")` 做一次 look-ahead，让锁探针在 `boot_state` **之前**执行
   （顺带补上 `[VPM] task line=1 … rc=ok` / `task done ok=1` 两行，判据形状不变）。
6. **fork 失败原因原来不可分辨**（只打 `reason=copy-or-limit`）：一个 fork 失败卡了两轮才定位。
   `p64_copy_user_area64` 现在给原因码 `why=1..4`（1=1GB 大页 / 2=2MB 大页 /
   3=超 256 页上限 / 4=页池分配失败）并打 `pages=` / `max=`。

---

## §3 已知边界 / 未做（如实）
- ★ **键盘的像素判据还没做**（§1.3 已说明）——下一轮把 `shot_kw.py` 的取样时机改对：
  用 `[STORE] kw type ch=t` 当标记、`screendump` 之前不再 sleep、任务末尾的 `wait` 给到
  30 s（1 fps 下 `st_task_tick` 的 dt 被夹到 200 ms，等待会被拉长，别按墙钟算）。
- **锁键是"卷+路径"而不是 inode**：rename 会换键（Linux 按 inode 不会断锁）。
  dpkg/apt/vpm 的实际用法不受影响，但这是**真差异**。
- **fork 不继承锁**（Linux 的 flock 归属打开文件描述，dup/fork 共享）。vpm 的用法没有影响。
- **区间锁（byte-range）不实现**：`fcntl` 的 `l_whence/l_start/l_len` 非零一律 `-ENOSYS`。
- **读者拿不到锁就直接读**（不打锁）：这是为了不让 GUI 冻住，属于已知弱化。
- **IDE/AHCI 的 PATA 通道仍然没有内核级互斥**：本轮没有做"命令表/DMA 暂存页池串行化证明"。
  并发窗口是从**用户态**掐掉的（商店不再读盘），不是从内核层解决的。
  ★ 下一步如果要给 dpkg/apt 的**真并发**铺路，这一条迟早要做（见 §6）。
- **进度管道只覆盖 vpm 自己**：其它程序要进度条还得自己开通道。
- 其他 v0.12.19 遗留仍在：`.deb` 只支持 gz/无压缩；索引签名未做；分类只到 `type` 三源；
  `tests/vpkg64_test.py` 仍是坏的；`user/store/build_store.sh` 末尾的 `≤96 KiB` 是过期断言；
  真机 `[FB64]` 两行 UNVERIFIED；IDE 装载 2 s 未达成；网络无 IPv6/listen/分片/SACK。

---

## §4 踩坑清单（下一轮开工前务必看）

1. **本内核 GUI 相关的一切都要抓像素**：串口判据证明不了"看起来对不对"
   （v0.12.19 的脏区 Bug 就是这么漏的）。
2. **绝不用 QEMU sendkey 反复敲命令当验收**：能落成文件的就落成文件
   （`/etc/vpm/task`、`/etc/store/task`）。本轮的键盘链路也是走任务文件
   （`kwfocus` / `type <word>` / `key bs|enter|esc|left|right`），
   它们最终调的是**同一个** `st_key`，与真按键同一入口。
3. **`fork` 页预算 256 页（1 MiB）** 是硬约束：vpm 的 `boot_state` 之后、商店的画布之后
   都不能 fork。要 fork 就在**映射大表之前**（本轮 `lockprobe` 就是这么活下来的）。
4. **弱引用 + `extern "C"` 会静默失效**（§2 第 2 条）。加钩子之后一定要在实机日志里
   **看到那一行打点**，不要只看编译过。
5. **两个内核的链接行是显式列表**：新模块进 `SRCS_CORE` 只解决"能编译"，还要进两条链接行。
6. `git add` 逐路径加（避免 `-a` 带进历史遗留的 `D res/wallpapers/5.jpg` + `Fonts/*`）。
7. PowerShell 内联 `py -3 -c` 带引号/中文必挂 → 一律 `Write` 落 `.py` 再 `py -3`。
8. 绝不用 `Get-Content | Set-Content -Encoding UTF8` 碰源码（中文机按 GBK 解码会把
   UTF-8 中文注释不可逆变成 `?`）。

---

## §5 收尾状态

**已发版**（2026-12-01）：`tag v0.12.20` = `f6978d91b46a82dff4405d3097cc3b74931bac28`
（annotated → commit `fcdea528`），GitHub Release **`464777884`**。
本版只含工程三第 1 批（文件锁）；第 2 批（clone/futex）留到下一版，**不塞半条主线**进同一个号。

发布产物（`rel_v01220.py` 双向核对全 PASS，旧版 v0.12.19 附件 id/size/digest/updated_at 全等未动）：

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,523,136 B | `250e5de07ce968c66460d003af7d572c3ffdd4fc2fc293879e7a119ce3fa5f06` |
| `vimtu64-64.img` | 47,749,632 B | `26fdd61365973b6c748e2cb092fd46ae978e00a63fc59ffb818434f8b125635f` |

实测数字（`bash build64.sh` EXIT=0，约 11.8 min）：

| 产物 | 字节 |
|---|---|
| `build64/kernel64_os.bin` | **3,683,152** |
| `build64/store/store.elf` | **98,464** |
| `build64/vpm/vpm.elf` | **153,720** |
| `build64/sysdisk.img` | **43,554,816** |
（卷内 `/bin/store` 与 `/bin/vpm` 走 `alias_vol_path` 落成 `/usr/bin/*`，文件字节同上。）

验收（全绿）：

| 测试 | 结果 |
|---|---|
| `tests/flock64_test.py` | **18/18 PASS**（内核自检 + 6 条跨进程探针 + 汇总/禁止项） |
| `tests/appstore64_test.py` | **34/34 PASS**（原 28 + R18a-e 键盘 + R19 管道进度） |
| `tests/vpm64_test.py` | **14/14 PASS** |
| `tests/vpm_host_test.py` | **79/79 PASS** |
| `tests/viewer64_test.py` | **137/137 PASS** |
| `tests/version64_test.py` | **8/8 PASS** |

- `Get-Process qemu-system-x86_64` = **0**
- `git status --short`：只剩历史遗留 `D res/wallpapers/5.jpg` + `Fonts/*`

---

## §6 下一轮：工程三第 2 批 = clone(CLONE_VM|CLONE_THREAD) + futex

按用户三大工程，工程三还剩：
1. **clone(CLONE_VM|CLONE_THREAD) 多线程**：现状 `clone(56)` 只接受 `flags=0/SIGCHLD`
   （`kernel/syscall64.cpp` 的 `case 56`）。要做的清单：
   * 线程 = 共享同一 PML4/页表的任务（本内核 1 进程 1 任务，需要先让"任务"与"进程"解耦）；
   * `CLONE_VM` 下 fork 式的整页复制必须**不走**（否则线程看到的是自己的副本）；
   * `futex`（202 号，已有轮询式实现）要能唤醒**同地址空间里的另一个任务**；
   * `set_tid_address` / `clear_child_tid` 的唤醒语义（现在 218 号直接返回 0）；
   * 退出语义：`exit_group` 杀全部线程，`exit` 只退当前线程（thread group leader 最后退）。
   前置清单与坑见 [HANDOVER_v01216_capacity.md](HANDOVER_v01216_capacity.md) §4。
2. **dpkg preinst/postinst + pty**：`/bin/vpkg` 现在明确拒绝带维护者脚本的 deb（`VP_E_UNSUP`）。
   要 `fork+exec /bin/sh` + pty（`ioctl(TIOCSCTTY)`）。**本轮已经把 fork 的失败原因
   做成可分辨的**（§2 第 6 条），这条会直接帮上忙。
3. **内核 IDE/AHCI 串行化证明**（§3 最后那条）：一旦 vpm/apt 真的要并发读写同一个卷，
   就得在驱动层给出可证明的互斥，而不是靠"用户态不同时干"。
