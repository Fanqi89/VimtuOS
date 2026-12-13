# TASKMGR_PROC_FILES_v0142 — /proc/vimtu/* 四组合成文件（ring-3 任务管理器的只读数据面）

> 交付物：`kernel/vimtufiles64.h` + `kernel/vimtufiles64.cpp`（本文件是它们的规格与字段账本）。
> 状态：**只读合成文件渲染器**，不含任何写路径。等待组长在 `kernel/syscall64.cpp` 的
> `lx64_proc_open64()`（syscall64.cpp:1026）里接线 + 在 `build64.sh` 的 `SRCS_OS` 里加一行。

---

## 0. 为什么是"四个文件 + 逐槽一个文件"

三条既有硬约束决定形状，不是审美选择：

1. ring-3 任务管理器**读不到内核内存**（KPTI 之后连内核页映射都没有，更拿不到 `Proc64*`/`Task64*`）
   ⇒ 内核必须把进程表 / 任务表 / 页池与堆 / 整机状态渲染成**纯文本**。
2. 本内核的 `/proc` 是一层**合成树**（`kernel/syscall64.cpp:920` 起的注释；`lx64_proc_is64()` 在
   syscall64.cpp:931，`lx64_proc_open64()` 在 syscall64.cpp:1026）—— 只认**固定名字**，
   没有目录枚举、没有 `/proc/<pid>` 通配 ⇒ 名字必须有限、可数、可拼。
3. 合成层单文件缓冲上限 `LX64_PROC_MAX = 512`（syscall64.cpp:927），而"一行一个进程"放不下
   128 个槽（128 × ~90 B ≈ 11 KiB）⇒ 进程视图拆成 **`/proc/vimtu/proc<i>` 逐槽一个文件**
   （i = 0..`PROC64_MAX`-1 = 0..127），应用侧逐个 open/read，读到 0 字节 = 该槽不存活。

---

## 1. 契约（**逐字**，应用组与夹具组按此解析，不许改字段名/顺序）

```
/proc/vimtu/tasks     一行:  tasks n=<存活槽数> procs=<其中有进程上下文的数量> max=<表上限> ver=1
/proc/vimtu/proc<i>   一行(每个存活槽一个文件, i=0..max-1, 上限 128 字节):
                            pid=<n> ppid=<n> st=<n> task=<task_id> thr=<n> cpu=<千分比> ticks=<u64> sw=<u64> cr3=0x<hex> pages=<n> name=<ASCII>
/proc/vimtu/meminfo   第一行: pages total=<n> free=<n> heap_used=<n> heap_total=<n> ram_top=0x<hex> ram=<MiB>

> ★ 第二十三批追加：meminfo 首行末尾多了 ` ram=<MiB>`（= `mem_total_ram_64()`，mem_64.h:252，E820 usable 总量，换算成 MiB）。
> 原因：搬「关于」/「系统监视器」两个窗口时它们要显示「物理内存」，ring-3 只能读合成文件。
> 这是**纯追加 token**，按 key 解析的旧读者（taskmgr）不受影响；`ram_top` 与 `ram` 语义不同（页池上界地址 vs 装机总量），别混用。
                           其后每行一个归属条目: owner name=<名称> bytes=<n>
                           总长超过 512 字节时，最后一行写 trunc=1 并停
/proc/vimtu/sysinfo   一行:  cpu=<0..100> pct fps=<n> wins=<n> ticks=<u64> irq=<u64> pit=<hz>
```

`name=` 里凡是 `<0x20` 或 `>=0x7F` 的字节一律写成 `?`（合成文件是 ASCII，应用侧按 ASCII 解析）。
实现在 `kernel/vimtufiles64.cpp` 的 `vf_kv_name()`（vimtufiles64.cpp:140）。

### 渲染样例（真实形态，供夹具组对照）

```
/proc/vimtu/tasks
tasks n=2 procs=1 max=128 ver=1

/proc/vimtu/proc3
pid=3 ppid=0 st=2 task=3 thr=1 cpu=37 ticks=123456 sw=42 cr3=0x41a000 pages=9 name=init

/proc/vimtu/meminfo
pages total=40192 free=31744 heap_used=1048576 heap_total=50331648 ram_top=0x1f400000 ram=511
owner name=kernel bytes=655360
owner name=gui bytes=196608
...（每个归属一行，共 MEM_OWNER_COUNT_64 = 8 行）

/proc/vimtu/sysinfo
cpu=37 pct fps=60 wins=3 ticks=118477 irq=94112 pit=250
```

> 注意 `sysinfo` 的 `pct` 是**字面量单位标记**（契约里逐字写着，没有值）。解析方按"空格分隔的
> token"读：`cpu=<0..100>` 后面紧跟一个独立的 `pct` token。

---

## 2. 逐字段表：格式 / 数据源（头文件:行号）/ 字节预算 / 口径

### 2.1 `/proc/vimtu/tasks`

| 字段 | 格式 | 数据源（头文件:行号） | 最坏宽度 | 口径 |
|---|---|---|---|---|
| `tasks` | 字面量 | — | 5 | 行首标记 |
| `n=` | 十进制 | `task_info64()` **task64.h:76**；状态枚举 `Task64State` **task64.h:25-31**；上限 `TASK64_MAX` **task64.h:39** | 8+3=11 | 任务表里 state ∈ {READY,RUNNING,SLEEP} 的槽数（`TASK64_FREE`/`TASK64_DEAD` 不算"存活"） |
| `procs=` | 十进制 | `proc64_info64()` **proc64.h:209**；`Proc64State` **proc64.h:80-86**；`PROC64_MAX` **proc64.h:73** | 7+3=10 | 进程表里 state ∈ {READY,RUNNING,SLEEP} 的槽数（`PROC64_EXITED` 僵尸与 `PROC64_FREE` 空槽都不算）。**每个活进程至少有一条活任务 ⇒ procs ≤ n 恒成立** |
| `max=` | 十进制 | `TASK64_MAX` **task64.h:39**（== `PROC64_MAX` 128，见 task64.h:33-39 的等式说明） | 5+3=8 | 表上限；两表共用同一容量，所以只写一个 `max` |
| `ver=1` | 字面量 | — | 6 | 格式版本（改了字段就 +1） |

**字节预算**：最坏 `8+3 + 7+3 + 5+3 + 6 + 1(\n)` = **36 B**；内部硬上限 `VIMTUF64_TASKS_CAP64 = 64`。

### 2.2 `/proc/vimtu/proc<i>`（**契约上限 128 B**）

| 字段 | 格式 | 数据源（头文件:行号） | 最坏宽度 | 口径 |
|---|---|---|---|---|
| `pid=` | 十进制 | `Proc64Info::pid` **proc64.h:90** | 4+10=14 | 进程 id |
| ` ppid=` | 十进制 | `Proc64Info::ppid` **proc64.h:91** | 6+10=16 | 父 pid（内核侧已把 ppid<0 归一成 0，proc64.cpp:1134） |
| ` st=` | 十进制 0..4 | `Proc64Info::state` **proc64.h:92**（= `Proc64State` proc64.h:80-86：0 FREE /1 READY /2 RUNNING /3 SLEEP /4 EXITED） | 4+1=5 | 进程状态，"st" 就是 `Proc64State` 的原值（不重新编号） |
| ` task=` | 十进制 | `Proc64Info::task_id` **proc64.h:93** | 6+10=16 | 该进程**主任务**的 task id（0 = 还没建任务） |
| ` thr=` | 十进制 | `task64_proc_threads64(task_id)` **task64.h:198** | 5+3=8 | 绑定到同一进程的任务数（内核线程返回 0） |
| ` cpu=` | 十进制千分比 0..1000 | `task64_proc_cpu_permille64(task_id)` **task64.h:199** | 5+4=9 | 这些任务的 CPU‰ 之和；内核侧已截断到 1000，本文件再加一次防御性钳位（不改任何状态） |
| ` ticks=` | 十进制 u64 | `Task64Info::ticks` **task64.h:53**，经 `task_slot_of_id64()` **task64.h:226** + `task_info64()` **task64.h:76** 取**主任务**的值 | 7+20=27 | 进程级**没有**独立 tick 计数器；取主任务的累计运行 tick 是既有口径里最接近"这个进程跑了多少"的真值。主任务已回收 → 如实写 0 |
| ` sw=` | 十进制 u64 | `Task64Info::switches` **task64.h:54**（同上两个访问器） | 4+20=24 | 主任务被切入次数（同上口径；取不到写 0） |
| ` cr3=0x<hex>` | 小写十六进制，无前导 0 | `Proc64Info::cr3` **proc64.h:97** | 7+16=23 | 进程页表根物理地址（共享地址空间模式下是内核表，见 proc64.h:28-34） |
| ` pages=` | 十进制 | `Proc64Info::pages` **proc64.h:95** | 7+10=17 | 该进程已映射的用户 4 KiB 页数 |
| ` name=` | ASCII，≤15 字符 | `Proc64Info::name[]` **proc64.h:96**，长度上限 `PROC64_NAME_MAX` **proc64.h:74**（= 16，含 NUL） | 6+15=21 | **最后一个字段**；名字里可能有空格，解析方按"行尾"取。非可打印字节已替换为 `?` |

**字节预算**：
- 最坏（所有字段同时取到类型最大值：`14+16+5+16+8+9+27+24+23+17+21`）**180 B + `\n` = 181 B > 128**
  ⇒ 截断规则必要（见 §3）。
- 典型（pid≤128、ticks≤7 位、cr3≤7 位 hex、name≤8 字符）**≈ 88..95 B**，完整落进 128 B。

### 2.3 `/proc/vimtu/meminfo`（**契约上限 512 B**）

| 字段 | 格式 | 数据源（头文件:行号） | 最坏宽度 | 口径 |
|---|---|---|---|---|
| `pages` | 字面量 | — | 5 | 首行标记 |
| ` total=` | 十进制 | `page_count_total_64()` **mem_64.h:17** | 7+20=27 | 页池**可用物理页总数**（单位 = 4 KiB 页） |
| ` free=` | 十进制 | `page_count_free_64()` **mem_64.h:18** | 6+20=26 | 页池当前**空闲页数**（同上单位） |
| ` heap_used=` | 十进制 | `heap_used_64()` **mem_64.h:24** | 11+20=31 | 内核堆已用**字节数** |
| ` heap_total=` | 十进制 | `heap_total_64()` **mem_64.h:25** | 12+20=32 | 内核堆总容量**字节数** |
| ` ram_top=0x<hex>` | 小写十六进制 | `mem_pool_end_64()` **mem_64.h:254**（实现 mem64.cpp:624） | 11+16=27 | **页池物理上界地址**（"RAM 上界"的字面含义）。注意：`mem_total_ram_64()`（mem_64.h:252）是 E820 usable **总量**（不是地址），本字段**不**用它——两者语义不同，别混用 |
| `owner name=` | 字面量 + ASCII 名称 | `mem_owner_name_64(i)` **mem_64.h:44**（实现 mem64.cpp:403-408：kernel/gui/terminal/calc/mines/tmgr/settings/apps，最长 8 字符） | 5+6+16=27 | 归属条目行；名称渲染上限 16 字符（实际最长 8）。名称经 `?` 替换规则 |
| ` bytes=` | 十进制 | `mem_owner_bytes_64(i)` **mem_64.h:43**（实现 mem64.cpp:400-402） | 7+20=27 | 该归属当前占用的堆字节数 |
| 条目数 | — | `MEM_OWNER_COUNT_64` **mem_64.h:39**（= 8） | — | **注意**：没有 `mem_owner_count_64()` 这个函数，条目上界只有这个宏（见 §6） |
| `trunc=1` | 字面量 | — | 8（含 `\n`） | 截断收尾行，见 §3.2 |

**字节预算**：首行最坏 **149 B**（`5+27+26+31+32+27+1`）；owner 行最坏 **52 B**（`5+6+16+7+20+1`）。
典型：首行 ≈ 110 B + 8 行 × ≈ 30..35 B ≈ 350..390 B < 504 B ⇒ 常规情况下**不**截断。

### 2.4 `/proc/vimtu/sysinfo`

| 字段 | 格式 | 数据源（头文件:行号） | 最坏宽度 | 口径 |
|---|---|---|---|---|
| `cpu=` | 十进制 0..100 | `gui64_cpu_busy_pct()` **gui64.h:188**（实现 gui64.cpp:814，纯 getter：`return g_busy_pct;`） | 4+3=7 | 外壳忙占比百分比；本文件再钳到 100 |
| ` pct` | 字面量 | — | 4 | 单位标记（契约逐字要求，无值） |
| ` fps=` | 十进制 | `gui64_fps()` **gui64.h:187**（实现 gui64.cpp:813，`return g_fps;`） | 5+10=15 | 外壳实测帧率 |
| ` wins=` | 十进制 | `gui64_window_count()` **gui64.h:157**（实现 gui64.cpp:754） | 6+3=9 | 当前窗口数（负值 / 无 gui 时写 0） |
| ` ticks=` | 十进制 u64 | `g_ticks64` **x86_64.h:109** | 7+20=27 | 自启动以来的 PIT tick 数 |
| ` irq=` | 十进制 u64 | `g_irq_total64` **x86_64.h:110** | 5+20=25 | 累计中断次数 |
| ` pit=` | 十进制 | `PIT_HZ_64` **x86_64.h:98**（= 250） | 5+3=8 | PIT 频率（Hz），应用侧用它把 ticks 换算成毫秒：`ms = ticks * 1000 / pit` |

**字节预算**：最坏 **96 B**（含 `\n`）；内部硬上限 `VIMTUF64_SYSINFO_CAP64 = 128`，
即真实数据**永不被截断**。

---

## 3. 截断规则（实现见 vimtufiles64.cpp 的 `vf_str()` / `vf_kv_*()`）

### 3.1 通用纪律（`tasks` / `proc<i>` / `sysinfo`）

1. 每次写入前判 `i + 需要字节 < cap`（`cap` 已含结尾 NUL 那 1 字节）。
2. 装不下的 token **整段不写**（`vf_str()` 写不进去时把 `full=1`，此后所有写入被丢弃）——
   绝不写"半个字段"。理由：应用按 `key=value` 解析，`ticks=1844674407`（被切断）比
   缺一个 `ticks=` 危险得多。
3. 因此**截断点永远落在两个字段之间**；被截断的行**可能没有行尾 `\n`**。
   夹具组断言时请只校验"已出现的字段前缀"，不要断言行长或行尾。
4. 内部硬上限：`tasks` 64 B、`proc<i>` **128 B（契约）**、`sysinfo` 128 B；调用方 `cap` 更小时
   以调用方为准。
5. 参数非法返回 `-1`：`out == nullptr`，或 `cap < VIMTUF64_MIN_CAP64`（= 8），
   或 `vimtu_procslot64()` 的 `slot` 越界（不在 0..127）。**该槽不存活返回 0 且不写任何字节**
   （应用侧据此判定"空槽"，与"写失败"区分开）。

### 3.2 `meminfo` 的专属规则

1. 预算 `lim = min(cap, 512)`；其中**固定预留 8 字节**给收尾行 `trunc=1\n`，正文只能用
   `lim - 8` 字节。这样"截断时最后一行一定是 `trunc=1`"**恒成立**（不是尽力而为）。
2. 首行（`pages ...`）先写；随后逐归属写 `owner name=... bytes=...`，**一条一条整条提交**：
   先写进临时视图，放得下才提交；放不下就整条回滚，`trunc` 置 1 并跳出循环。
3. 跳出后追加 `trunc=1\n` 并结束（不再写任何归属条目）。
4. 只有"某条归属放不下"才置 `trunc=1`；全部 8 条都放下了就没有 `trunc` 行。
5. 512 B 是**硬上限**：即使调用方给 4096 B 也绝不越过 512 B（与 `LX64_PROC_MAX` 同口径）。

---

## 4. 边界声明（实现逐条遵守，不含任何写路径）

* **只读**：四个函数只调用既有查询函数 / 读既有全局计数；**不修改**进程表（Proc64）、任务表
  （Task64）、页池位图、内核堆、fd 表、GUI 状态里的任何字段；没有 `kmalloc_64` / 没有全局数组
  （最大缓冲是函数内 48 B 的 token 缓冲 + 24 B 的数字缓冲）。
* **不动 VFS 写路径**：不碰 `vfs64` 的 write/seek/fsync/分配块路径；`/proc` 的 open/read 合成层
  仍在 `kernel/syscall64.cpp`（组长接线），本文件只提供"渲染成一串字节"的纯函数。
* **不动进程表 / 任务表**：没有任何 `proc64_create64` / `proc64_destroy64` / `task_kill64` /
  `task_create64` 之类的调用；`thr=` / `cpu=` 用的是 `task64_proc_threads64` /
  `task64_proc_cpu_permille64`（只读统计，task64.h:198-199）。
* **不动 KPTI**：不切 CR3、不改页表、不碰 `kpti64`；`cr3=` 只是把 `Proc64Info::cr3` 这个数值
  打印出来。
* **无串口日志**：渲染会被任务管理器每秒轮询，任何 `dbg64_*` 都会刷爆串口 ⇒ 本文件一行日志也没有。
* **freestanding**：只 include `<stdint.h>` 与内核自有头（`proc64.h`/`task64.h`/`mem_64.h`/
  `gui64.h`/`x86_64.h`）；**不** include `<string.h>`/`<stdio.h>`/`<stdlib.h>`；u64 →
  十进制/十六进制是本文件自带的两个小函数（风格参照 syscall64.cpp:946 的 `lx64_proc_u64`）。
* **弱引用的诚实退化**：`proc64_*` / `task_*` / `task64_proc_*` / `gui64_*` 全部 `__attribute__((weak))`
  （写法与 kernel/sig64.cpp:14-28 同源）。安装介质内核不链 `proc64.cpp`/`task64.cpp`/`gui64.cpp`，
  那时这些符号是 0，本文件**如实**返回 `tasks n=0 procs=0` / `proc<i>` 一律 0 / `sysinfo` 的
  cpu·fps·wins 写 0 —— 绝不假装有数据。`mem_*` 与 `g_ticks64`/`g_irq_total64`/`PIT_HZ_64`
  在 `SRCS_CORE`（mem64.cpp / x86_64.cpp）里真实存在，所以用**强引用**（链接配置错了要在
  构建期炸，而不是静默显示 0 字节内存）。

---

## 5. 接线（组长做，我没有改任何既有文件）

1. `kernel/syscall64.cpp` 的 `lx64_proc_open64()`（syscall64.cpp:1026 起，与
   `vimtu/features` 同一个 `else if` 链，syscall64.cpp:1088-1104）里加四个分支：
   - `vimtu/tasks` → `vimtu_tasks64(t, (uint32_t)sizeof(t))`
   - `vimtu/meminfo` → `vimtu_meminfo64(t, (uint32_t)sizeof(t))`
   - `vimtu/sysinfo` → `vimtu_sysinfo64(t, (uint32_t)sizeof(t))`
   - `vimtu/proc<0..127>` → 解析名字尾部十进制下标（注意 `f->name` 只有 24 B），
     再 `vimtu_procslot64(slot, t, (uint32_t)sizeof(t))`；返回 0 时按"该文件不存在"处理
     （建议与未知名字一致走 `-9999`/`-ENOENT`，因为"空槽"本来就没有这个文件；最终由组长定）。
   四个函数都是 `extern "C"`（`vimtufiles64.h`），不需要 weak 声明，直接强引用即可。
2. `build64.sh`：把 `kernel/vimtufiles64.cpp` 加到 `SRCS_OS`（推荐；`syscall64.cpp` 在 CORE 里，
   所以也可以放进 `SRCS_CORE` —— 本文件对 proc64/task64/gui64 全是弱引用，安装介质内核照样
   能链接，只是那几个视图会退化成 0）。
3. 目标缓冲建议就用既有的 `char t[LX64_PROC_MAX]`（512 B）—— 与 `lx64_proc_fill64()`
   （syscall64.cpp:940）配套，四个渲染函数在 512 B 下都不会越界。

---

## 6. `UNVERIFIED` / 名字修正（按线索逐个核实后的结论）

组长给的线索名与实际符号**有三处不同**，已按真实名字实现，逐条列出：

| 线索（任务书里写的） | 核实结论 | 本文件实际用法 |
|---|---|---|
| `page_count_total64` / `page_count_free64` | **名字不同，不是缺失**：真实符号带下划线 | `page_count_total_64()` **mem_64.h:17**、`page_count_free_64()` **mem_64.h:18** |
| `mem_owner_count_64` | **UNVERIFIED：这个函数不存在**（`kernel/mem_64.h` 里没有任何 `mem_owner_count_64`，`kernel/mem64.cpp` 也没有定义）。替代物是**宏** `MEM_OWNER_COUNT_64 = 8`（mem_64.h:39，实现里以它为数组长度：mem64.cpp:394） | 循环上界用宏 `MEM_OWNER_COUNT_64`；**没有**退回成占位 0（条目数是真的 8，不是猜的） |
| （`ram_top` 字段） | **UNVERIFIED：没有名为 `ram_top` 的符号**。两个候选语义不同：`mem_pool_end_64()`（mem_64.h:254）= 页池物理上界**地址**；`mem_total_ram_64()`（mem_64.h:252）= E820 usable **总量** | 选 `mem_pool_end_64()`（"ram_top" 的字面含义是上界地址）。若应用组要的是"装机内存总量"，请组长改这一行 + 本文件 §2.3 |
| `proc64_current_pid64` | 存在且可见（proc64.h:181），但**本批未使用**：契约里没有一个字段需要"当前进程"（`tasks` 行没有 pid 字段；`proc<i>` 是逐槽渲染） | 未使用 |

其余线索名全部核实为**存在且签名如头文件所述**：`proc64_info64`（proc64.h:209）、
`task_info64`（task64.h:76）、`task64_proc_threads64`（task64.h:198）、
`task64_proc_cpu_permille64`（task64.h:199）、`page_count_total_64`/`page_count_free_64`
（mem_64.h:17/18）、`mem_owner_name_64`/`mem_owner_bytes_64`（mem_64.h:44/43）、
`gui64_cpu_busy_pct`/`gui64_fps`/`gui64_window_count`（gui64.h:188/187/157）、
`g_ticks64`/`g_irq_total64`（x86_64.h:109/110）、`PIT_HZ_64`（x86_64.h:98）。
另用到两个线索之外的访问器：`task_slot_of_id64`（task64.h:226）用于把 task id 换成槽位
（`task_info64` 吃的是**槽位下标**，不是 id —— 这一点容易踩坑）与 `mem_pool_end_64`（mem_64.h:254）。

**没有改任何既有文件**：本次只新增 `kernel/vimtufiles64.h`、`kernel/vimtufiles64.cpp`、
`docs/handover/TASKMGR_PROC_FILES_v0142.md`；未改 `syscall64.cpp` / `build64.sh` / `proc64.*` /
`task64.*` / `mem_64.*` / `gui64.*` / 任何测试；未跑 build64.sh、未跑 QEMU、未 git 提交。
