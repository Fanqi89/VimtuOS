# HANDOVER v0.12.20→v0.12.21：真线程 clone(CLONE_VM|CLONE_THREAD) + 真 futex 等待队列（工程三第 2 批）

> 版本：`VIMTUOS_VERSION="0.12.21"`（`build64.sh:88`）
> 上游：[HANDOVER_v01220_flock_threads.md](HANDOVER_v01220_flock_threads.md)（第 1 批 flock/fcntl）
> 本单是**进行中单**：§3 写了已知边界，§6 写了下一批。
> 本轮并行战线：浏览器 A 路线只做了「ELF 上限对齐 + flex 断点定位」，**没有**动布局引擎。

---

## §0 三分钟核对（每条都能自己跑）

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'          # 0.12.21
(Get-Item build64\kernel64_os.bin).Length                     # 3,707,xxx（见 §5）
(Get-Item build64\mt\mtprobe.elf).Length                      # 11,848
py -3 tests\mt64_test.py                                      # 24/24（本批新增，唯一判据）
py -3 tests\flock64_test.py                                   # 18/18（回归）
py -3 tests\appstore64_test.py                                # 34/34（回归）
py -3 tests\vpm64_test.py                                     # 14/14（回归）
py -3 tests\version64_test.py                                 # 8/8（回归）
```

★ 五个测试脚本前**必须**设 `$env:PYTHONIOENCODING='utf-8'`：`tests/vpm64_test.py:136` 把子进程
输出按 UTF-8 解码后 `print`，中文 Windows 控制台是 GBK（`chcp 936`），遇到 `U+FFFD` 直接
`UnicodeEncodeError` 崩在启动阶段、一条断言都不跑。**这是既有缺陷，本轮只记录未修。**

---

## §1 本轮做成了什么

### 1.1 「任务」与「进程」解耦（不新增线程结构体）

设计口径：**`Proc64` = 进程(TGID)，`Task64` = 线程(TID)**，只**解除**「1 进程 1 任务」的不变量。
依据是代码里**本来就有**逆向指针：`Task64.proc`（`kernel/task64.cpp:64`）与
`task64_proc_threads64()`（`task64.cpp:1356`，按 proc 指针统计同进程活任务、跳过 DEAD）。

| 资源 | 线程间 | 落地方式 |
|---|---|---|
| PML4 对（`p->cr3` + `p->pml4_user_phys`） | 共享 | 两个线程 `mm_cr3` **完全相同**都填 `p->cr3`（`task64_load_cr364` 值相同就跳过 TLB 重载） |
| `FdTable64*` | 共享 | 经 `proc64_fdtab_of_current64()` → `task->proc` 取；**从不**调 `fd64_table_clone64` |
| 凭证 / cwd / sig / evq / shm / dev / flock 记账 | 共享 | 全在 `Proc64` 上，无需改 |
| TLS（`IA32_FS_BASE`） | **不共享** | `Task64.mm_fs_base` 每任务，`CLONE_SETTLS` 写子任务 |
| 寄存器现场 / 内核栈 / 用户栈 | **不共享** | 各 32 KiB 内核栈；用户栈由 `clone` 的 a2 传入 |

`Task64` 只新增 4 个字段（`clear_child_tid` / `is_thread` / `want_group_exit` / `mt`）。
`Proc64` **零新增字段**，`PROC64_MAX == TASK64_MAX == 128` **数值一律没动**（只改注释语义）。

### 1.2 `clone(56)` 真线程

`flags & (CLONE_THREAD|CLONE_VM)` → `mt64_clone_thread64()`；否则原 fork 路径（`flags=0/17`）一字未改。
**参数顺序按 Linux x86_64 真实顺序**：`rdi=flags / rsi=stack / rdx=ptid / r10=ctid / r8=tls`
（`syscall64.cpp` 的 a4=r10、a5=r8）。写反是**致命**的：ctid 拿到 TLS 基址，线程退出会往 TLS 区写 0
——本轮实测就是这么炸的（§2 第 1 条）。

* 单进程线程上限 **32**（`MT64_MAX_THREADS_PER_PROC`），第 33 个 `clone` → `-EAGAIN` +
  `[MT] clone deny why=limit`（同时是判据⑤的反向对照）。
* 每线程用户帧 **kmalloc**（`MtFrame64`），指针放 `Task64.mt`。**不用静态数组**：
  原 `s_frames[PROC64_MAX]` / `s_cframes[PROC64_MAX]` 按**进程槽位**索引，同进程第二个线程会覆盖第一个线程的帧。
* `CLONE_PARENT_SETTID` / `CLONE_CHILD_SETTID` / `CLONE_CHILD_CLEARTID` 都落地。

### 1.3 真 futex 等待队列（`kernel/futex64.{h,cpp}`）

* 键 = **(pid, uaddr)**（pid 单调分配不复用 → 天然唯一，不需要新的 asid 访问器）；64 桶 × 4 路 = 256 项；
  表用 `__atomic_compare_exchange_n` 自旋锁保护（**不是 cli**，内核是 SMP）。
* `WAIT`：**临界区内重读** `*uaddr` → 不等立刻 `-EAGAIN`（这就是「值已变」竞态的答案）→ 登记 →
  `task64_sleep_arm64` 关中断窗口内挂牌 → 放锁 → `task64_block64(deadline)`。
  用户没给 timeout 时用 **60 s 安全上限**（`FUTEX64_SAFETY_SEC`），绝不无限挂死。
* `WAKE`：只唤醒该键上的等待者，返回**实际唤醒数**（旧实现错在 `return val`）。
* 线程退出/被杀必须 `futex64_thread_exit64(tid)` 摘链（在 `task_drain_reap` 里）。
* 用户内存读写加了 `ISO64_STAC64/CLAC64`（v0.12.0 起 SMAP 会打开，旧实现是裸解引用）。

### 1.4 退出语义与回收门控

* `exit(60)` → `want_group_exit=0`：只退当前线程。
* `exit_group(231)` → `want_group_exit=1`：`task64_kill_proc64()` 杀同 proc 兄弟，自己走完整回收。
* **门控** `proc64_thread_exit64()`：`others = task64_proc_threads64(tid) - 1`；`others > 0` 只打
  `[MT] thread exit` 后 `task_exit64()`（**什么都不拆**）；`others == 0` 才走原 `p64_exit64()`
  —— fd close_all / shm/dev/evq/wl/drm / `flock64_proc_release64` / `r3drv64_on_die64` /
  释放 PML4 对**各做一次**。**flock 的退出回收因此不重不漏**（回归 `flock64_test` 18/18 就是这条的证据）。
* `proc64_destroy64` 里改成 `task64_kill_proc64(p, 0)`（杀全部同 proc 任务）。

### 1.5 `usermode64.cpp` 进 ring3 的帧改成本任务内核栈（**多线程的必需前提**）

原来 `user64_enter_frame64()` / `user64_run_blob64()` / `user64_enter_at64()` 三个入口都往**一块静态全局**
`g_user64_frame64` 里拷帧，注释还写着「iretq 立刻消费所以多任务共用安全」。**不成立**：从复制完到
`user64_enter64` 里的 `cli` 之间还有 NXE 开关、内核栈设置和一串串口打印，PIT 抢占能让另一个任务把同一块
覆盖掉 → 本任务弹回**别人**的 rip/rsp。三个入口现在各用栈上的 `pt_regs64`，全局变量已删除。

### 1.6 浏览器战线（并行，只到「定位」为止）

* `kernel/elf64.h:99`：`ELF64_MAX_FILE_BYTES64` 从写死的 `8 MiB` 改成**引用** `VFS64_MAX_FILE_BYTES`
  （= 512 MiB，`kernel/vfs64.h:194`），`elf64.cpp` 加 `static_assert` 钉死；过期注释按 v6 事实重写。
  放大只放宽 `elf64.cpp:905/1040` 两道 size 门，**没有任何缓冲按它分配**（读盘是 `ELF64_READ_CHUNK64=16384` 分段）。
* **flex 断点定位：静态链是通的**。(A)「box 构造层缺 `display:flex → BOX_FLEX` 映射」**被证伪**：
  `content/handlers/html/box_construct.c:92-114` 的 `box_map` 里
  `BOX_FLEX, /* CSS_DISPLAY_FLEX */` 赫然在列，且 `objdump` 交付的 `build64/browser.elf` 的 `.rodata`
  `box_map` 索引 17 = `0x0e` = `BOX_FLEX`（二进制级证据）；`layout.c:3763/4810` 的派发与
  `layout_flex` 的链接（`layout.o` 有 `*UND* layout_flex`，`browser.elf` 里 `layout_flex 0x1b34`）都成立。
  `display:grid` 则是**主动降级**成 block（`content/handlers/css/utils.h:39-43`）。
* 所以「flex 没生效」只剩两种可能，都**需要运行期证据**：(1) 作者 CSS 在运行期没给出 `display:flex`；
  (2) `BOX_FLEX` 建出来了但 `layout_flex.c`（1117 行的裁剪版）算错。
  **本轮加了分界打点**：`[BROWSER] render boxes=<n> flex=<n> inline_flex=<n>`
  （`user/browser/vimtu_main.c` 的新 `count_boxes_type()`）。下次跑真页，`flex=0` → 断点在 CSS 层；
  `flex>0` 且版面仍堆叠 → 断点在 `layout_flex` 内部。

---

## §2 本轮修掉的真 Bug（每条都有实机证据）

1. **`clone` 的 ctid/tls 传参错位（用户态 `user/mt/mt_sys.c`）**：按 `(ptid, tls, ctid)` 填 a3/a4/a5，
   而 Linux 是 `r10=ctid`、`r8=tls`。后果：内核把 **TLS 基址**当 `clear_child_tid`，
   线程退出时往 TLS 区写 0，而主线程 join 等的是另一格 → **lost wake，join 永远不返回**。
   实机证据：`[MT] clear_child_tid tid=230 va=0x…8440 wake=0` 与
   `[FUTEX] wait tid=229 key=…:0x…8480 val=230 sleepers=1`（两个地址差 0x40）。第一次跑 24 条断言红 13 条。
2. **`futex64_selftest64` 桶满用例是假红**（`mask=16`）：旧写法直接按 `ua + w*4` 硬写桶内 4 路，
   再拿 `ua+0x1000` 试插 —— 桶是按 `(asid,uaddr)` **哈希**出来的，`ua+0x1000` 很可能落到**别的**桶，
   于是插入成功、`full=0`、自检假红。改成「先找 5 个**真的同桶**的 uaddr 再走正规入口」。
3. **`[MT] group exit` 没有门控**：单线程进程（信号致死 / 普通 `exit_group`）也打
   `[MT] group exit pid=N killed=0`，把 boot 期 pid=6/13/20/21/22/23 全刷进串口 —— 既污染判据
   （`mt64_test` 的 R17/R19 抓到 pid=6 那条）也误导人。改成 `killed > 0` 才打。
4. **`g_user64_frame64` 全局帧**（§1.5）：两个线程同时第一次进 ring3 会互相覆盖 rip/rsp。
5. **判据过严（R20）**：`[TASK64] kill denied reason=critical id=2 name=kwork` 是 **boot 自检的故意行**
   （`task64.cpp:930` 把一个关键任务杀掉并期望 `-2`），扫全文必红。判据改成只扫 `[MT] probe start` 之后
   —— 探针期间真出现 `kill denied` 依然判红，**强度没降**。
6. **判据要求了一件结构上不会发生的事（R18）**：探针是 app64 拉起的（`[PROC64] create … ppid=0`），
   **没有父进程在 `wait4`**，而 `[PROC64] reap pid=` 只由父进程 wait4 收尸时打印 → 这条进程永远没有 reap 行。
   改成更强的内核证据：`[PROC64] exit pid=<pid> code=0 cr3_released=1 pages_freed=<n>` +
   每个被杀线程各有 `[TASK64] reap name=thr`（证明 32 KiB 内核栈都回收了）。
7. **判据的「回收时点」竞态（R18 第二次红）**：改成「group 之后数 reap 条数 >= killed」之后，
   两次跑一次 2/2、一次 1/2 —— 因为 `[TASK64] reap` 由**调度器 drain** 打印，时点可能落在
   `[MT] group exit` 行之前也可能之后。改成与调度时机无关的不变量：统计**整个探针段**的
   `[TASK64] reap name=thr` 数 == `[TASK64] exit name=thr` 数 + `[TASK64] kill … name=thr` 数
   （每次线程退出/被杀都必须有一次栈回收）。**这条不是放宽，是把观察窗口从「之后」扩到「全程」**，
   同时把「栈泄漏」这件事真正核上了。

---

## §3 已知边界 / 未做（如实）

* ❌ **没有 pthread**：只有 4 条裸系统调用 + 一个手写探针。没有 libc 线程层 / per-thread 信号 /
  `pthread_cancel` / TLS 初始化器 / 栈护栏。**口径写死：「能交替执行 + join 能返回」≠「pthread 可用」。**
* futex 只做 `WAIT`/`WAKE`。`REQUEUE`/`CMP_REQUEUE`/`WAIT_BITSET`/PI/robust 仍 `-ENOSYS`。
* 信号仍按**进程**（`Proc64.sig`），`pthread_kill` 级别的 per-thread 信号没做。
* **`g_syscall64_exit_to_kernel64` 仍是全局开关**（`syscall64.h:390`）。本轮 24 条断言里没有复现误判，
  但多线程同时阻塞在 syscall 里理论上仍会互相误置 —— **没有修**，如实留档。
* ✅ **ppid=0 的进程没有 reaper（已修，v0.12.21 第二轮）**：`[PROC64] exit` 之后槽停在 EXITED，
  只有父进程 `wait4` 才会 `proc64_destroy64`。新增 `proc64_reap_orphans64()`，挂在
  **任务上下文**的 `task_drain_reap()` 里（每 `TASK64_MAINT_PERIOD64=64` 次 drain 一次；
  IRQ 路径只挂回收队列、从不进这里，因为 `proc64_destroy64` 要关 fd 表/放页表/调 flock 释放）。
  判据只认 `EXITED + ppid==0 + pid != 当前进程`（**不判"父进程已死"** —— pid 会复用，判错就是杀别人的进程）。
  打点 `[PROC64] reap orphan pid=<n> name=<s>`；自检 `[PROC64] reap-orphan selftest PASS|FAIL mask=<n>`（bit5）。
* ✅ **`task64_kill_proc64` 的 use-after-free（已修，v0.12.21 第二轮）**：改成**协作式终止**。
  `kill_req=1 + wake`（**不碰** state/frame/栈）→ 被唤醒者从 `task64_block64`/`task_sleep64` 返回处
  或两个 syscall 出口的**安全点**自己走 `futex64_thread_exit64`（幂等摘链）→ `proc64_thread_exit64`
  → `task_exit64` 退栈 → 才进回收队列。`task_drain_reap` 里 `if (!t->kill_forced)` 是**唯一的栈回收门**。
  **超时兜底 2 s**：`task64_force_dead64()` 置 DEAD 但**绝不 kfree 那 32 KiB 栈与 mt 帧块**，
  打 `[TASK64] kill force id=<n> name=<thr> stack_leaked=1 why=deadline|proc-teardown`
  —— **用泄漏换安全**，泄漏账本就在日志里。自检 `[TASK64] kill-gate selftest`（bit4）。
  ★ 残余（如实）：① 一个**纯 ring3 自旋且不调系统调用**的线程到不了安全点 → 2 s 后被强杀，
  任务槽与内核栈泄漏，且它所属进程不会转 EXITED（`wait4` 会一直等）；
  ② `task_kill64`（任务管理器/终端 kill）仍是老路径，未做安全点收口；
  ③ `proc64_sig_die_other64` / `proc64_destroy64` 走**强杀**（它们紧接着就拆地址空间，
  让被杀者还能被调度装已释放的 CR3 会更糟），所以每次强拆每线程泄漏 32 KiB。
* IDE/AHCI 的 PATA 通道仍无内核级互斥（v0.12.20 §3 遗留，本批未动）。
* dpkg preinst/postinst + pty（工程三第 3 项）**本批明确不碰**。
* 浏览器（**已真页取证**，见 `docs/flex_evidence_v01221.md`）：`flex` 实测**生效** ——
  bing `render boxes=2050 flex=2 inline_flex=1`、本地 flex 夹具 `flex=1`、
  example.com `flex=0`（反向对照，证明打点不假阳性）。所以**断点不在 CSS 层、也不在前端接缝，
  而在 `layout_flex.c` 内部**：`[PLOT] rect n=5 0,89..9,109` 显示 flex 子项被画成 9×20，
  而作者写的是 120×60 → item 主尺寸被压成 min-content。三个候选（`place_line_items_main:843-849`
  用 `target_main_size` 覆盖 `b->width`、`layout_flex_ctx__create:140-175` + `layout_flex_item:217-250`
  对非 BLOCK/TABLE/FLEX 子项走 `default: assert`、`collect_items_into_lines:898-933`
  的 `line->cross_size` 可能为 0 导致行重叠）都已带行号登记，**但本轮按指令自带的止损线
  「不硬啃布局引擎」未改 third_party**。
  ELF 上限放大到 512 MiB 之后**仍未做**「装载 9 MiB 静态 ELF 成功」的实机用例。
* ✅ **测试夹具在 GBK 控制台启动即崩（已修）**：`print(<bytes>.decode("utf-8","replace"))`
  会造出 `U+FFFD`，GBK 编不出来 → `UnicodeEncodeError` 崩在启动阶段、一条断言都不跑。
  修法：8 个脚本加「入口 reconfigure 守卫」（`sys.stdout.reconfigure(encoding="utf-8", errors="replace")`）
  + 解码改 `backslashreplace`；`tests/qemuhelp.py:read_log()` 也改 `backslashreplace`（治二阶污染）。
  另有 `dock64_test.py` / `vpkg64_test.py` 的断言名里带 `⑪`–`㉓`（GB2312 只到 `⑩`）——
  **靠修输出编码救活，断言名逐字保留**。`tests/mt64_test.py` 同款模式也一并修了。
* `tests/status_report.py` 的「应用商店 + 包管理器」项显示**未做**（`--full` 未跑），与事实不符，未修。

---

## §4 踩坑清单（下一轮开工前务必看）

1. **`clone` 的参数顺序按 Linux 真实顺序**（`rdi=flags rsi=stack rdx=ptid r10=ctid r8=tls`）：
   ctid/tls 写反不会报错，只会「join 永远不返回」+「TLS 被写坏」。
2. **不要用「按进程槽位索引的静态数组」存每线程的东西**（帧、栈、状态）。`s_frames[PROC64_MAX]`
   这个坑本轮又出现一次（mt64 绕开了它，但 usermode64 的全局帧是同一类错误）。
3. **自检/判据要能分辨「被测对象错」与「判据错」**：本轮 3 条红是**判据错**（futex 桶满假红、
   R20 扫到 boot 自检、R18 要求不该出现的 reap 行）。判据必须与被测目标解耦，错了就改成诚实判据
   （`[PROC64] exit … cr3_released=1` 比 `[PROC64] reap` 更贴近「退干净」），**不许为了变绿放宽强度**。
4. **`[TASK64] kill denied reason=critical` 是 boot 自检的正常输出**，任何「不得出现 XXX」类判据都要
   把它排除在探针窗口之外。
5. **PPID=0 的进程没有 reaper**：想验证「进程被回收」，别指望 `[PROC64] reap`。
6. **中文 Windows 控制台是 GBK**：任何 `py -3 tests\*_test.py` 之前设 `PYTHONIOENCODING=utf-8`，
   否则 `vpm64_test.py:136` 会在启动阶段崩。
7. 行号式编辑极易错位（本轮又踩到两次：`recon_release.py` 被我连改两次都错位，最后整文件重写才对）。
   **改文件前先 Read 精确区域；拿不到 tag 就整文件 Write。**
8. PowerShell 双引号内 `$?` / `$env:X` 会被 PS 展开；`bash -lc '...for...'` 这种带循环的单引号串
   在 PowerShell 里会被截断 → **写成 .sh 文件再跑**（本轮 `cc_check.sh` 就是这么救回来的）。

---

## §5 收尾状态

**已发版**（2026-12-02）：`tag v0.12.21` = `c0134e61e9d74dc3c0e821e0d8d328d2da0df145`
（annotated → commit `8280ba49`），GitHub Release **`465646250`**。
发布产物（`rel_v01221.py` 双向核对全 PASS，旧版 v0.12.20 附件 id/size/digest/updated_at 全等未动）：

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,523,136 B | `886d7065ebd3f42f735465d22af4654ef66166c9b8a865128e2bd3489c5235a9` |
| `vimtu64-64.img` | 47,749,632 B | `b5bd767bfc54f35b55feef528959fbe7f776439d7a868839d01b6f4394fdef97` |

★ 本版号内含**两轮**：第一轮（真线程 + futex + usermode64 帧加固 + ELF 上限 + flex 计数打点），
第二轮（协作式杀线程 + 孤儿 reaper + 收尾竞态 + flex 真页取证 + GBK 夹具修复）。第二轮没有升版本号，
因为它修的是第一轮引入的竞态与隐患，对外仍是同一批能力。

实测数字（`bash build64.sh` EXIT=0，约 11 min）：

| 产物 | 字节 |
|---|---|
| `build64/kernel64_os.bin` | **3,716,432**（v0.12.20 是 3,683,152，+33,280；距 4 MiB 介质上限 `KERNEL_MEDIA_MAX_BYTES` 余 **477,872 B**） |
| `vimtu64-64.iso` | **98,523,136**（ISO 里 `0.12.21` 出现 14 次、`0.12.20` 0 次 = 真重出过） |
| `vimtu64-64.img` | **47,749,632** |
| `build64/mt/mtprobe.elf` | **11,848** |
| `build64/browser.elf` | **2,860,888** |
| `build64/store/store.elf` | 98,464 |
| `build64/vpm/vpm.elf` | 153,720 |

验收：

| 测试 | 结果 |
|---|---|
| `tests/mt64_test.py` | **24/24 PASS ×2**（连跑两次，收尾竞态修掉后两次一致） |
| `tests/appstore64_test.py` | **34/34 PASS ×3**（连跑三次；此前两次红见 §2 第 7 条的同族竞态） |
| `tests/flock64_test.py` | **18/18 PASS**（flock 退出回收未被线程门控破坏） |
| `tests/vpm64_test.py` | **14/14 PASS** |
| `tests/vpm_host_test.py` | **79/79 PASS** |
| `tests/version64_test.py` | **8/8 PASS**（串口自报 `VimtuOS 0.12.21 x86_64`） |
| `tests/https64_test.py` | **22/22 PASS**（GBK 修复顺带验证） |

---

## §6 下一轮

1. **被杀线程的「先摘链再回收」**（§3 的 use-after-free 风险）：`task64_kill_proc64` 置 DEAD 之前，
   先 `futex64_thread_exit64(tid)` + 从所有等待队列/pipe/socket 等待里摘掉。
2. **`g_syscall64_exit_to_kernel64` 按任务化**（改成一个 per-task 的 `uint32_t`），彻底关死
   「别的任务把本任务的退出开关置位」。
3. **ppid=0 的孤儿进程 reaper**（否则 128 个 `Proc64` 槽会泄漏）。
4. 真 pthread **不做**；若真要做，最少要素是：`pthread_create` 栈分配 + TLS 初始化器
   （`%fs` 指向自己那块）+ `pthread_join` 用 ctid futex + `pthread_mutex` 用 futex。**先要 per-thread 信号。**
5. dpkg preinst/postinst + pty（工程三第 3 项）。
6. IDE/AHCI 串行化证明。
7. 浏览器：跑一次真页（bing / example.com / 本地夹具），用 `flex=` 打点判定断点在 CSS 层还是
   `layout_flex` 内部；补「装载 9 MiB 静态 ELF 成功」用例。
