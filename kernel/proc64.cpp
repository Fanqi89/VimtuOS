// proc64.cpp - Vimtu64 进程与地址空间实现（每进程 CR3 + fork/execve/wait4/kill + 信号投递入口）
//
// 设计、页表共享策略、取舍的完整说明在 kernel/proc64.h 顶部（先读那份）。
// 本文件只额外记三件容易踩的事：
//
// 1) 写"别人的页表"一律走**物理地址**（恒等映射，见 proc64.h 第 2 条）：
//    分配页池页时拿到的指针就是它的物理地址，而 PDPT[0..3] / PML4[511] 在所有进程里共享同一批
//    页表 —— 所以 ring0 用物理地址读写任意进程的页表页永远是安全的，不需要切 CR3。
//    反过来，**改自己的**用户窗口（mmap/brk/elf 装载）必须走用户 VA 助手
//    （user64_map_page64 等），因为它们按当前 CR3 走表并且会重载 CR3 投递 TLB。
//
// 2) 切换 CR3 的时机（只有三处）：
//    * 调度器切任务：task64.cpp 的 task_apply_ctx64（mm_cr3 / mm_fs_base 由本文件算好交进去）；
//    * 本文件显式切：proc64_switch_to64 / proc64_switch_to_kernel64
//      （装载子进程映像、释放地址空间前必须切回内核地址空间 —— 否则会 free 掉正在用的 PML4）；
//    * execve 不切：换映像就是在**当前**进程自己的地址空间里做。
//
// 3) fork 的"整页物理复制"走到哪一步为止（如实边界）：
//    只复制**已映射的 4KB 用户页** + 重建 PT/PD 结构；2MB 大页（用户窗口里不该出现）直接失败；
//    页数上限 PROC64_FORK_MAX_PAGES，超了 -ENOMEM（512MB 机器上页池约 384MB，够 256 页×16 进程，
//    但还是立上限，避免某个大映像把页池吃穿）。
#include "proc64.h"
#include "task64.h"
#include "usermode64.h"     // 用户窗口常量 / 页级助手 / user64_enter_frame64 / 范围校验
#include "elf64.h"          // execve 复用装载逻辑（elf64_load_for_exec64 / elf64_forget64）
#include "vfs64.h"          // /proc64.elf 的安装与读取
#include "syscall64.h"      // SYSCALL64_INSM_FRAME_MARK64（execve 改帧时保持入口标记）
#include "fd64.h"           // 批次 D：每进程 fd 表（fdtab）+ 引用计数对象（fork/execve/退出都要用）
#include "fs64.h"           // ★ 本批：mmap 的文件映射按偏移读（fs64_read_range64 / 统一卷分派）
#include "memlayout64.h"    // ML64_PML4_PHYS（引导期页表自证用）
#include "mem_64.h"         // page_alloc_64 / page_free_64 / PTE_*
#include "kpti64.h"        // ★ v0.11.9：KPTI 的配对/查询（建进程时要给用户表打 [255] 数据槽）
#include "debug64.h"
#include "iso64.h"          // ★ v0.12.0：SMAP（把结果写回用户指针要开窗）      // dbg64_* 打点
#include "demo64.h"       // ★ 本批：演示程序 blob 的"原始区"查找（只有元数据，没有字节）

// ★ 本批（演示程序搬进系统卷）：/proc64.elf、/pipe64.elf、/evshm.elf 的字节**不在内核里** ——
//   交付 = 系统卷里的文件（tools/demo_pack_win.py 构建期写入 + 逐字节回读自检）；
//   启动期的"幂等装卷"只在卷里没有时从构建期"原始区"取字节（空夹具盘的情形，见 kernel/demo64.h）。
static const char PROC64_PIPE_PATH64[] = "/pipe64.elf";
static const char PROC64_PATH64[] = "/proc64.elf";
static const char PROC64_EVSHM_PATH64[] = "/evshm.elf";

// ---- errno（与 syscall64.cpp 的 Linux 号段同一套数值）----
static const int64_t P64_EPERM   = 1;
static const int64_t P64_ENOENT  = 2;
static const int64_t P64_ESRCH   = 3;
static const int64_t P64_EINTR   = 4;
static const int64_t P64_ECHILD  = 10;
static const int64_t P64_EAGAIN  = 11;
static const int64_t P64_ENOMEM  = 12;
static const int64_t P64_EFAULT  = 14;
static const int64_t P64_EINVAL  = 22;
static const int64_t P64_ENOSYS  = 38;
// ★ 本批：mmap 的文件映射/占位语义要用（与 fd64/syscall64 同一口径）
static const int64_t P64_EBADF   = 9;
static const int64_t P64_EEXIST  = 17;

// 这三个 errno 目前没有调用点，但它们是**对外承诺的错误码表**的一部分（与 syscall64 同口径）；
// static_assert 钉住取值，同时消掉 -Wextra 的"未被引用"告警（本文件要求零告警）。
static_assert(P64_EPERM == 1 && P64_EINTR == 4 && P64_EFAULT == 14, "P64_* 错误码表（= -errno）");

// ---- 规模/超时常量 ----
static const uint32_t PROC64_FORK_MAX_PAGES    = 256;   // fork 整页复制的页数上限（≈1MiB）
static const int      PROC64_WAIT_TIMEOUT_SEC  = 5;     // ★ v0.7.7：不再是 wait4 的否决阈值，
//   而是"长等待证据"的打点阈值（阻塞式 wait4 一直等到子进程退出，与 Linux 一致）
static const int      PROC64_DEMO_TIMEOUT_SEC  = 12;    // 启动期演示的有界等待
static const int      PROC64_PIPE_TIMEOUT_SEC  = 12;    // pipe 演示的有界等待（同一口径）
static const int      PROC64_EVSHM_TIMEOUT_SEC = 90;
static const int      PROC64_SIG_MAX           = SIG64_NSIG;   // ★ A4-5：信号位图宽度（32；真投递见 sig64.h）

// ==================== 进程表 ====================
struct Proc64 {
    uint32_t state;
    int32_t  pid;
    int32_t  ppid;
    uint32_t task_id;
    uint32_t exit_code;
    uint32_t term_sig;          // 被哪个信号终止（0 = 正常退出；★ A4-5 起由 sig64 真投递时置位）
    uint32_t death_sig;         // ★ A4-5：本进程"正在因为哪个信号而死"（proc64_task_entry64 把它交给 p64_exit64）
    uint32_t sigchld;           // 有子可收（子进程退出时置位；SIGCHLD 交给既有 wait4，不投递）
    // ★ 本批：exit_group 的退出码/死因由**发起者**记在这里。协作式 kill 之后最后一个退出的
    //   往往是被杀的兄弟线程（它自己只知道 rc=0），p64_exit64 必须用组退出码而不是那个 0 ——
    //   否则 `exit_group(1)` 会变成 `[PROC64] exit pid=N code=0`（wait4 拿到的 status 也跟着错）。
    uint32_t group_exit;
    // ★ 本批：**兜底收尾标记**。协作式终止（kill_req）下"最后一个线程"这个判定存在竞态：
    //   组长（exit_group 发起者）通常最先退、被杀兄弟还没到安全点（还是活任务，仍被
    //   task64_proc_threads64 计入）—— 于是每个线程都看到 others>0，谁都不做进程收尾，
    //   进程永远不转 EXITED、Proc64 槽泄漏（串口实证：只有 thread exit / reap，没有 [PROC64] exit）。
    //   所以 others>0 的分支把退出语义记在进程上并置这一位；真正的收尾由
    //   proc64_finish_pending_exits64（task64 的维护节拍，任务上下文）在"确实没有活任务"时做。
    //   幂等门：只认这一位，收尾前清 0 / 收尾后 state=EXITED，绝不做第二次。
    uint32_t exit_pending;
    int32_t  pgid;              // ★ A4-5：进程组 id（fork 继承；create 时 = 自己的 pid；setpgid(109) 改）
    uint32_t alarm_sec;         // alarm() 记录的秒数（无投递；SIGALRM 不产生信号 —— 如实）
    // ★ v0.9.39：ITIMER_REAL / alarm()（SIGALRM 的**真**来源）。以前 alarm 只记录、不投递，
    //   于是 busybox `ping` 的 setitimer 节拍根本不会发生（只发 1 个包就卡在 recvfrom）。
    uint32_t itimer_iv_ms;      // 重装间隔（0 = 一次性）
    uint64_t itimer_next_tick;  // 下次到期的 tick（0 = 未装）
    uint64_t fs_base;           // IA32_FS_BASE（TLS；glibc 的 arch_prctl(ARCH_SET_FS)）
    uint64_t gs_base;           // ★ v0.9.45（W2）IA32_GS_BASE：Windows PE 的 TEB 基址
                                //   （TEB+0x30 = 自身，TEB+0x60 = PEB）。本内核不用
                                //   swapgs、没有 per-CPU gs，所以这个 MSR 是空闲的。
    uint64_t cr3;               // 该进程的页表根（物理地址）——切任务时装载
    uint64_t pml4_phys;         // 我们自己分配的 PML4 页（释放用）
    uint64_t pdpt_phys;         // 我们自己分配的 PDPT 页（用户窗口 PDPT[4] 的父表）
    uint64_t pml4_user_phys;    // ★ v0.11.9（KPTI）：用户表（PML4[511]=0，只在 ring3 时装进 CR3）
                                //   0 = 这个进程没有配对（页池紧张/配对失败）→ 按老方式跑
    uint64_t brk_start;         // brk 区（每进程独立）
    uint64_t brk_end;
    uint64_t brk_limit;
    uint64_t mmap_next;         // mmap 的 bump 分配器（每进程独立）
    uint64_t frame;             // 用户现场（pt_regs64，仅 fork 出的子进程/启动映像用）
    uint64_t entry;             // 最近一次装载的入口（readlink /proc/self/exe 相关日志用）
    Sig64State64 sig;                   // ★ A4-5：每进程信号状态（未决/屏蔽/handler/restorer；见 sig64.h）
    FdTable64* fdtab;                   // ★ 批次 D：每进程 fd 表（fd64.h；池由 fd64.cpp 管）
    // ★ P4：每进程凭证（uid/gid/euid/egid；root = 0）。fork/execve 继承，setuid/setgid/seteuid 改它；
    //   任务被调度时由 task64_cred_hook64 -> vfs64_set_proc_cred64 发布给 VFS（切回任务 0 恢复会话身份）。
    uint32_t uid, gid, euid, egid;
    // （A4-5 起 sigmask/sighand/sig_pending 三份旧"记录型"字段由上面 Sig64State64 取代）
    char     name[PROC64_NAME_MAX];
    char     exe[PROC64_PATH_MAX];
    // ★ A4-2a：每进程**工作目录**（chdir(80) / getcwd(79) 的真值；相对路径由 syscall64 拼成绝对路径）。
    //   为什么放在进程结构里而不是 VFS：VFS 层没有"当前目录"概念（见 vfs64.h），而 POSIX 的 cwd 是
    //   **进程属性**（fork 继承、各进程独立）—— 放这里才不会被别的进程/终端改掉。
    char     cwd[PROC64_CWD_MAX];
    // ★ A5 前置（1/2）：**每进程输入事件队列**（自有 ABI 12 input_poll 的落点）。
    //   容量/丢最旧/计数/路由语义见 kernel/input64.*；这里只是挂载点。
    //   fork 出来的子进程**不继承事件**（队列随新进程清零）：父子不是同一个前台，
    //   队列内容也跟着父进程的\"我已经读走了哪些事件\"走，复制过去只会让两边都误判。
    Ev64Queue evq;
    // ★ A5 前置（2/2）：**每进程 shm 句柄表**（对象 id；0 = 空槽）。fork 逐槽继承（引用 +1）、
    //   execve 默认关闭（逐槽 -1）、进程退出/销毁时逐槽 -1（归零则由对象表回收页帧）。
    int32_t  shm[SHM64_HANDLES64];
    // ★ 本批：**每进程设备 BAR 映射记账**（pci_map_bar(22) 落地用；语义/窗口/风险见 proc64.h）。
    //   只记"哪个槽属于哪个 (bdf,bar) + 长度"——VA 由槽号算出来，页表本身就是映射的真值。
    //   页帧是设备 MMIO 地址，**不属于页池**，所以退出/fork/munmap 三条路径都要跳过这一段
    //   （判据 = dev64_in_window64，见下面的 p64_release_area64 / p64_copy_user_area64 / munmap）。
    struct Proc64DevMap64 {
        uint32_t bdf;           // (bus<<8)|(dev<<3)|fn
        uint32_t len;           // 映射字节数（= BAR 实际大小）
        uint8_t  bar;           // BAR 序号
        uint8_t  used;          // 1 = 该槽有效
        uint16_t pad;
    } dev[DEV64_SLOTS64];
};
static Proc64   g_procs[PROC64_MAX];
static int      g_proc_count   = 0;
static int32_t  g_next_pid64   = 1;


// fd64 通过弱符号问"当前进程的 fd 表"（没有进程上下文 -> nullptr -> 内核表兜底）。
// 定义放在 p64_current64 之后（它在下面"进程查找"一节里）。
static Proc64* p64_current64();
extern "C" FdTable64* proc64_fdtab_of_current64();
// ★ A5：Wayland 组合器（kernel/wl64.cpp）的回收钩子。**弱引用**：没有链这个模块的构建
//   （安装介质内核不链 proc64.cpp，但这条声明也只在 proc64.cpp 里）里它就解析不到 —— 判空跳过，
//   与 ev64_proc_release64 同一条纪律。为什么不在 proc64.h 里声明：头文件被多个 TU 包含，
//   弱属性一旦与 wl64.h 的强声明在同一个 TU 里重复，编译期会为属性不一致告警（本文件要求零告警）。
extern "C" void wl64_proc_release64(int pid) __attribute__((weak));
// ★ v0.9.15：DRM 的 dumb buffer 回收（同一套弱引用纪律：安装介质内核不链 drm64.cpp）。
//   不加这个 hook 的话，进程异常退出且没 DESTROY_DUMB，那块页会永久占着（4 槽 × <=8 MiB）。
extern "C" void drm64_proc_release64(int pid) __attribute__((weak));
// ★ v0.9.34：ring3 驱动服务死亡**即时**通知（不等监督器下一拍轮询）。
//   只做"打时间戳 + 标记已死"，真正拉起仍在心跳线程里（那里可以读 ELF/碰磁盘）。
//   安装介质内核不编 r3drv64.cpp —— 弱符号为空，这里自然跳过。
extern "C" void r3drv64_on_die64(int pid) __attribute__((weak));
// ★ v0.12.20：文件锁回收（kernel/flock64.cpp）。同一条弱引用纪律：它只进系统内核。
//   没有这条，一个崩溃/退出的进程会永久占着 /var/lib/vpm 的锁（dpkg 的经典死锁故障）。
// ★ 链接名必须与 flock64.cpp 的定义一致：flock64.h 里的声明是 **C++ 链接名**（没有 extern "C"
//   块），所以这里**不能**加 extern "C" —— 加了以后弱引用解析不到（实测：子进程退出后
//   锁没被放掉，`[FLOCK64] release` 一行都没有，父进程 after-child-exit 拿锁直接 -11）。
int flock64_proc_release64(int pid) __attribute__((weak));
// 引导期状态（proc64_init64 探测一次）
static uint64_t g_boot_cr364   = 0;      // 内核地址空间（引导期页表根）
static void p64_publish_cred64(Proc64* p);           // ★ P4：凭证发布（定义在 create 之后）
static int      g_isolate64    = 0;      // 1 = 每进程 CR3 生效；0 = 共享地址空间模式
static bool     g_init_done64  = false;
static bool     g_shared_warn64 = false; // "共享模式"的说明只打一次

// 小工具
static void p64_zero(void* p, uint32_t n) { uint8_t* d = (uint8_t*)p; for (uint32_t i = 0; i < n; i++) d[i] = 0; }
static void p64_memcpy(void* dst, const void* src, uint32_t n) {
    uint8_t* d = (uint8_t*)dst; const uint8_t* s = (const uint8_t*)src;
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}
static void p64_strcpy_n(char* dst, const char* src, int max) {
    int i = 0;
    if (max <= 0) return;
    for (; src && src[i] && i < max - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}
// 取页框物理地址。★ 必须按**物理地址位宽**掩（bit12..51），不能用 ~0xFFFULL：
//   用户页的 PTE 里 NX 在 bit63（栈/mmap/brk 页都带 NX），~0xFFFULL 会把它留下，
//   于是"物理地址"变成非规范地址 —— 后面拿它当指针用就是 #GP err=0（本模块踩过一次：
//   fork 里 memcpy 源页正好是带 NX 的栈页）。
static inline uint64_t p64_page64(uint64_t v) { return v & 0x000FFFFFFFFFF000ULL; }
static inline uint64_t* p64_phys64(uint64_t pa) { return (uint64_t*)(uintptr_t)pa; }   // 恒等映射：物理可直接解引用
static inline uint64_t p64_rd_cr364() { uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
static inline uint64_t p64_align_up64(uint64_t v) { return (v + 0xFFFULL) & ~0xFFFULL; }
static inline bool p64_canonical64(uint64_t v) { return ((v >> 47) == 0) || ((v >> 47) == 0x1FFFFULL); }
// ★ A5 前置：关中断/恢复（"任务 create + 绑定进程"必须原子，见 proc64_start_elf64/fork 的说明）。
int64_t  proc64_mmap64(uint64_t len, uint64_t flags, uint64_t addr, uint64_t prot, int fd, uint64_t off);
//   与 mem64.cpp 的同名助手同一套写法（pushfq/popfq + cli/sti）。
static inline uint64_t p64_irq_save64() {
    uint64_t f = 0;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(f) :: "memory");
    return f;
}
static inline void p64_irq_restore64(uint64_t f) {
    __asm__ volatile("pushq %0; popfq" :: "r"(f) : "memory", "cc");
}

// 日志助手（行锁 + 统一前缀）
static void p64_log2(const char* a, const char* b) {
    dbg64_line_begin64(); dbg64_str(a); dbg64_str(b ? b : "?"); dbg64_nl(); dbg64_line_end64();
}
static void p64_log31(const char* a, uint64_t n, const char* b) {
    dbg64_line_begin64(); dbg64_str(a); dbg64_dec(n); dbg64_str(b); dbg64_nl(); dbg64_line_end64();
}

// ==================== 进程查找 ====================
static Proc64* p64_slot64(int idx) {
    if (idx < 0 || idx >= PROC64_MAX) return nullptr;
    if (g_procs[idx].state == PROC64_FREE) return nullptr;
    return &g_procs[idx];
}
static Proc64* p64_find64(int pid) {
    if (pid <= 0) return nullptr;
    for (int i = 0; i < PROC64_MAX; i++) {
        if (g_procs[i].state != PROC64_FREE && g_procs[i].pid == pid) return &g_procs[i];
    }
    return nullptr;
}
static Proc64* p64_current64() {
    void* p = task_proc_of_current64();          // 任务的 proc 指针（task64 只存不解析）
    if (!p) return nullptr;
    Proc64* q = (Proc64*)p;
    if (q < &g_procs[0] || q >= &g_procs[PROC64_MAX]) return nullptr;   // 防御：不是我们的表
    if (q->state == PROC64_FREE) return nullptr;
    return q;
}

// ==================== ★ 本批：任务/进程解耦的公开入口 ====================
// 链接名提示：与 proc64.h 的声明**逐字一致**（C++ 名字，不是 extern "C"）——
//   mt64.cpp 包含同一个头文件，所以两边的名字一定对得上；写错一处就是"静默失效"（调用点是
//   弱引用/或者干脆链接期才炸），这是本项目 task_slot_current64 踩过的坑。
Proc64* proc64_current64() { return p64_current64(); }

// 当前进程的页表根（0 = 没有进程上下文）。
// ★ 为什么不能直接用 proc64_user_cr364()：那个返回的是 KPTI 的**用户表**（PML4[511]=0），
//   只在 ring3 那一刻装进 CR3；线程的 TCB 要填的是**内核表**（p->cr3），两个线程必须完全一样，
//   否则 task64_load_cr364 的"值相同就跳过"缓存每次都要重载（还会把内核换页写错）。
uint64_t proc64_current_cr364() {
    Proc64* p = p64_current64();
    return p ? p->cr3 : 0;
}

// futex 的 asid = pid（pid 单调分配、不复用，够唯一）。0 = 没有进程上下文。
int proc64_current_asid64() {
    Proc64* p = p64_current64();
    return p ? (int)p->pid : 0;
}

// fd64 的弱引用目标（fd64.cpp 在安装介质内核里也要编，所以那边是 weak 声明 + 判空）
extern "C" FdTable64* proc64_fdtab_of_current64() {
    Proc64* p = p64_current64();
    return p ? p->fdtab : nullptr;
}
// ★ A5 前置：事件层（input64.cpp）的两个弱引用目标 —— 每进程事件队列的挂载点。
extern "C" void* proc64_evq_of64(int pid) {
    Proc64* p = p64_find64(pid);
    return p ? (void*)&p->evq : nullptr;
}
extern "C" void* proc64_evq_of_current64() {
    Proc64* p = p64_current64();
    return p ? (void*)&p->evq : nullptr;
}
static int p64_free_slot64() {
    for (int i = 0; i < PROC64_MAX; i++) if (g_procs[i].state == PROC64_FREE) return i;
    return -1;
}
// ==================== ★ A5 前置：共享内存缓冲（对象表 + 句柄表 + 映射窗）====================
// 语义与边界见 kernel/proc64.h 的 A5 段。这里记两条实现要点：
//   1) 页帧**不属于任何进程**：p64_release_area64 / p64_copy_user_area64 都会**跳过**
//      映射窗那一段（前者不 free、后者不复制）—— 否则进程退出会把共享页当成自己的页还回去
//      （双重释放），fork 也会把\"共享\"退化成\"各一份私有拷贝\"。
//   2) 映射窗在用户窗口（PDPT[4]）**顶部 256 KiB**：仍在用户窗口内（所以验收能断言
//      \"VA 在用户窗口内、u=1\"），但不与 mmap 的 bump 区（从 4GiB+0x90000 往上）打架；
//      proc64_mmap64 也显式拒绝落进这一段。
static const int SHM64_MAX_OBJS64 = 16;     // 同时存在的对象数上限（v0.14.2 第十八批：8 -> 16）
// ★ v0.14.2 第十八批（扩表批）：8 -> 16。为什么：
//   桌面稳态就贴着 8 —— `/lib/wm` 自己开 2 个（整屏背景快照 2x2 MiB），
//   `/bin/store` 会 fork 一个 wm 再开 2 个，viewer/browser/calc.elf/store 各 1 个；
//   4 个常驻窗口 + 合成器底盘就已经 6，做双缓冲的应用（wlclient 那种 3 个）一进来就满。
//   代价只有 .bss：16 x sizeof(Shm64Obj)=8216 B ≈ 128 KiB（原 64 KiB），
//   内核镜像容量闸门 15 MiB、当前约 3.8 MB，余量足够；找不到空位时的失败日志不变。
//   反向门见 shm64_cap64()：系统卷上有 /etc/tbl_small.on 时退回 8（与其余两张表同一个门）。

// ★ v0.10.2（帧预算）：shm 的 2 MiB 大页分配**默认关闭**。
//   为什么关：大页映射本身已验证生效（`[SHM64] map … huge=1 u=1`，物理 2 MiB 对齐、页表项 1 个），
//   但 wm64_test ⑤ 出现像素回归 —— 点击后开关区域读回 0x000000（`[WMPANEL] click … state=1` 仍 PASS），
//   即"合成器把这块重绘成了桌面"。这条路径上唯一的新变量就是"快照两个 shm 对象改成了 512 页块"，
//   本会话没有足够时间定位到具体机制，所以按纪律**关掉**，而不是带着一条红判据发版。
//   重新打开的前提：wm64_test ⑤/⑦ 全绿 + docs/桌面帧预算.md 的判据数字。
static const int SHM64_HUGE_ENABLE = 0;

struct Shm64Obj {
    uint32_t used;
    uint32_t id;
    uint32_t pages;
    uint32_t refs;                          // 持有句柄的进程数
    int32_t  owner;                         // 创建者 pid（诊断用）
    uint64_t frames[SHM64_MAX_PAGES64];
};
static Shm64Obj g_shm64[SHM64_MAX_OBJS64];
static uint32_t g_shm64_next_id = 1;
static uint32_t g_shm64_live64  = 0;        // 活着的对象数（自检/打点）

// ★ v0.14.2 第十八批（扩表批）：对象表上限的**运行时反向门**。
//   系统卷上有 /etc/tbl_small.on ⇒ 退回旧上限 8（表本体仍是 16 条，只是扫描上限收到 8）；
//   不带这个文件时产品行为就是扩表后的行为。口径与 /etc/stack64k.on、/etc/noreplay64.on 一致。
//   ★ 与 kernel/wl64.cpp 的 wl64_small_tables64() 查的是**同一个门文件**（两张表要一起回到旧上限，
//     否则"撤掉扩表"就变成了半个对照）。
static int g_shm64_small_tables64 = -1;
static int shm64_cap64() {
    if (g_shm64_small_tables64 < 0) {
        char probe = 0;
        g_shm64_small_tables64 = (vfs64_read64("/etc/tbl_small.on", &probe, 1) > 0) ? 1 : 0;
        dbg64_line_begin64();
        dbg64_str("[SHM64] cap objs=");
        dbg64_dec((uint64_t)(g_shm64_small_tables64 ? 8 : SHM64_MAX_OBJS64));
        dbg64_str(g_shm64_small_tables64 ? " (legacy gate /etc/tbl_small.on)" : " (default)");
        dbg64_nl();
        dbg64_line_end64();
    }
    return g_shm64_small_tables64 ? 8 : SHM64_MAX_OBJS64;
}

static Shm64Obj* shm64_find64(uint32_t id) {
    for (int i = 0; i < SHM64_MAX_OBJS64; i++) {
        if (g_shm64[i].used && g_shm64[i].id == id) return &g_shm64[i];
    }
    return nullptr;
}
static int shm64_free_handle64(const Proc64* p) {
    for (uint32_t i = 0; i < SHM64_HANDLES64; i++) if (p->shm[i] == 0) return (int)i;
    return -1;
}
static bool shm64_handle_has64(const Proc64* p, int32_t id) {
    for (uint32_t i = 0; i < SHM64_HANDLES64; i++) if (p->shm[i] == id) return true;
    return false;
}

// 句柄 +1 引用（fork 继承用）。返回 0 = 成功；-1 = 没有这个对象（不继承这一槽）。
static int shm64_hold64(uint32_t id) {
    Shm64Obj* o = shm64_find64(id);
    if (!o) return -1;
    o->refs++;
    return 0;
}

// 句柄 -1 引用。返回 1 = 对象已回收（页帧已还池）、0 = 还有引用、-1 = 没有这个对象。
static int shm64_release64(int32_t id, int pid) {
    Shm64Obj* o = shm64_find64((uint32_t)id);
    if (!o) return -1;
    if (o->refs > 0) o->refs--;
    const uint32_t refs = o->refs;
    const uint32_t objid = o->id;
    if (refs == 0) {
        uint32_t freed = 0;
        // ★ v0.10.2：走满整张表，而不是只走到 o->pages —— 2 MiB 块对象把 512 项都填了，
        //   只按 o->pages（可能是 488）释放会漏掉 24 页（wm64_test ⑦ 用页池差值抓到的）。
        //   逐页分配的对象在 o->pages 之后都是 0，下面的 if 会跳过。
        for (uint32_t i = 0; i < SHM64_MAX_PAGES64; i++) {
            if (o->frames[i]) { page_free_64((void*)(uintptr_t)o->frames[i]); o->frames[i] = 0; freed++; }
        }
        p64_zero(o, (uint32_t)sizeof(Shm64Obj));
        if (g_shm64_live64 > 0) g_shm64_live64--;
        dbg64_line_begin64();
        dbg64_str("[SHM64] release pid="); dbg64_dec((uint64_t)(pid < 0 ? 0 : pid));
        dbg64_str(" id=");                 dbg64_dec((uint64_t)objid);
        dbg64_str(" refs=0 freed_pages="); dbg64_dec((uint64_t)freed);
        dbg64_str(" live=");               dbg64_dec((uint64_t)g_shm64_live64);
        dbg64_nl(); dbg64_line_end64();
        return 1;
    }
    dbg64_line_begin64();
    dbg64_str("[SHM64] release pid="); dbg64_dec((uint64_t)(pid < 0 ? 0 : pid));
    dbg64_str(" id=");                 dbg64_dec((uint64_t)objid);
    dbg64_str(" refs=");               dbg64_dec((uint64_t)refs);
    dbg64_str(" freed_pages=0");
    dbg64_nl(); dbg64_line_end64();
    return 0;
}

// 释放该进程持有的全部句柄（退出 / 销毁 / execve 默认关闭都走它）。
static void shm64_drop_all64(Proc64* p) {
    if (!p) return;
    for (uint32_t i = 0; i < SHM64_HANDLES64; i++) {
        if (!p->shm[i]) continue;
        (void)shm64_release64(p->shm[i], (int)p->pid);
        p->shm[i] = 0;
    }
}

// fork：逐槽继承父进程的句柄（每个 +1 引用）。对象已经没了就跳过该槽（不假装继承）。
static void shm64_clone_handles64(Proc64* child, const Proc64* parent) {
    if (!child || !parent) return;
    uint32_t held = 0;
    for (uint32_t i = 0; i < SHM64_HANDLES64; i++) {
        const int32_t id = parent->shm[i];
        if (!id) continue;
        if (shm64_hold64((uint32_t)id) != 0) continue;
        child->shm[i] = id;
        held++;
    }
    dbg64_line_begin64();
    dbg64_str("[SHM64] inherit pid="); dbg64_dec((uint64_t)child->pid);
    dbg64_str(" from=");               dbg64_dec((uint64_t)parent->pid);
    dbg64_str(" held=");               dbg64_dec((uint64_t)held);
    dbg64_str(" refs_plus=1");
    dbg64_nl(); dbg64_line_end64();
}

// 该 VA 是否落在 shm 映射窗内（p64_release_area64 / p64_copy_user_area64 的跳过判据）
static inline bool shm64_in_window64(uint64_t va) {
    return va >= SHM64_WINDOW_VA64 && va < SHM64_WINDOW_VA64 + SHM64_WINDOW_BYTES64;
}

// ==================== 本批：设备 BAR 映射窗（pci_map_bar(48) 的落地/记账/回收）====================
// 窗口定义与理由见 proc64.h 的"设备 BAR 映射窗"一节。这里只强调**回收纪律**：
//   窗里的 PTE 指向设备 MMIO（不是页池的页），所以 p64_release_area64 / p64_copy_user_area64 /
//   proc64_munmap64 三处都必须**跳过**它 —— 否则 page_free_64 会拿一个设备地址去插页池链表。
static inline bool dev64_in_window64(uint64_t va) {
    return va >= DEV64_WINDOW_VA64 && va < DEV64_WINDOW_VA64 + DEV64_WINDOW_BYTES64;
}
static inline uint64_t dev64_slot_va64(uint32_t slot) {
    return DEV64_WINDOW_VA64 + (uint64_t)slot * DEV64_SLOT_BYTES64;
}
// 退出 / execve / 销毁时清记账（PTE 由 p64_release_area64 的跳过分支清掉，这里不碰页表）。
static void dev64_drop_all64(Proc64* p) {
    if (!p) return;
    uint32_t held = 0;
    for (uint32_t i = 0; i < DEV64_SLOTS64; i++) {
        if (!p->dev[i].used) continue;
        p->dev[i].used = 0;
        p->dev[i].bdf  = 0;
        p->dev[i].len  = 0;
        held++;
    }
    if (held) {            // 只在真的映射过时才打点（不刷屏）
        dbg64_line_begin64();
        dbg64_str("[PCIMAP] release pid=");
        dbg64_dec((uint64_t)(p->pid < 0 ? 0 : p->pid));
        dbg64_str(" slots=");
        dbg64_dec((uint64_t)held);
        dbg64_str(" freed=0 (mmio, not page-pool) pool_free=");
        dbg64_dec(page_count_free_64());     // ★ 回收判据：与 [PCIMAP] map 的 pool_free 比（应当相等）
        dbg64_nl();
        dbg64_line_end64();
    }
}


// pci_map_bar(48) 的落地：幂等 + 记账 + 逐页映射（失败回滚）。语义见 proc64.h。
int64_t proc64_devmap64(uint32_t bdf, uint32_t bar_index, uint64_t phys, uint64_t len, uint64_t out_va_uptr) {
    Proc64* p = p64_current64();
    if (!p) return -1;                                   // EPERM：没有进程上下文（映射无处可放）
    if (len == 0 || len > DEV64_SLOT_BYTES64) return -4; // ENOMEM：这一个 BAR 比我们的槽还大
    if (!user64_range_ok64(out_va_uptr, 8)) return -2;    // EFAULT
    if ((phys & (PAGE_SIZE_64 - 1)) != 0 || (len & (PAGE_SIZE_64 - 1)) != 0) return -3;   // EINVAL
    // ★ 幂等：同一个 (bdf, bar) 之前映射过 -> 直接返回同一个 VA（页表不动、不重复分配）
    for (uint32_t i = 0; i < DEV64_SLOTS64; i++) {
        if (!p->dev[i].used) continue;
        if (p->dev[i].bdf == bdf && (uint32_t)p->dev[i].bar == bar_index) {
            ISO64_STAC64();
    *(uint64_t*)(uintptr_t)out_va_uptr = dev64_slot_va64(i);
    ISO64_CLAC64();
            return 1;                                    // 1 = 复用（调用方按 re=1 打点）
        }
    }
    // 找一个空槽（记账空 + 页表空；两者都对上才用 —— 页表是"映射的真值"）
    int slot = -1;
    for (uint32_t s = 0; s < DEV64_SLOTS64; s++) {
        if (p->dev[s].used) continue;
        if (user64_page_is_user_ok64(dev64_slot_va64(s))) continue;
        slot = (int)s;
        break;
    }
    if (slot < 0) return -4;                             // ENOMEM：窗满
    const uint64_t va = dev64_slot_va64((uint32_t)slot);
    const uint32_t npages = (uint32_t)(len / PAGE_SIZE_64);
    for (uint32_t i = 0; i < npages; i++) {
        // ★ 映射标志 = P|U|W|NX **+ PCD（cache disable）**。PCD 是设备 MMIO 的硬要求：
        //   本批实测踩到过 —— 不带 PCD 时，**第一次**读某个刚映射的设备页会被 CPU 缓存/合并成
        //   一个陈旧的 0（或旧值），于是按寄存器内容识别设备的那几个判断全部读到 0，设备认不出来
        //   （同一段地址第二次读又是对的）。加上 PCD 后每次读写都直达设备。
        //   代价：内核驱动走的是**恒等映射**（不带 PCD），同一物理地址因此有两种缓存属性
        //   —— 这正是 kernel/pci64.h 风险段列出的那一条（x86 上表现为"读到的可能是陈旧值"，
        //   不是内存损坏）。要彻底消除得让内核的 MMIO 访问也走 PCD，那超出本批可改范围。
        if (!user64_map_phys_page64(va + (uint64_t)i * PAGE_SIZE_64, phys + (uint64_t)i * PAGE_SIZE_64,
                                   PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64 | PTE_PCD_64)) {
            for (uint32_t k = 0; k < i; k++) (void)user64_unmap_page64(va + (uint64_t)k * PAGE_SIZE_64);
            user64_paging_sync64();
            return -4;                                   // ENOMEM：页表页不足（已回滚）
        }
    }
    user64_paging_sync64();
    p->dev[slot].used = 1;
    p->dev[slot].bdf  = bdf;
    p->dev[slot].bar  = (uint8_t)bar_index;
    p->dev[slot].len  = (uint32_t)len;
    ISO64_STAC64();                               // ★ v0.12.0：写用户指针
    *(uint64_t*)(uintptr_t)out_va_uptr = va;
    ISO64_CLAC64();
    return 0;
}

int proc64_shm_held64() {
    Proc64* p = p64_current64();
    if (!p) return 0;
    int n = 0;
    for (uint32_t i = 0; i < SHM64_HANDLES64; i++) if (p->shm[i]) n++;
    return n;
}

// ==================== ★ A5：给 Wayland 组合器（kernel/wl64.cpp）的 shm 原语 ====================
// 见 proc64.h 的说明：只读视图 + 引用计数加减 + 句柄准入校验。这里不新增任何状态，
// 全部走既有的 shm64_find64/shm64_hold64/shm64_release64/shm64_handle_has64。
int proc64_shm_view64(uint32_t id, uint64_t* out_frames, uint32_t max_frames, uint32_t* out_pages, uint32_t* out_refs) {
    Shm64Obj* o = shm64_find64(id);
    if (!o) return -1;
    if (out_pages) *out_pages = o->pages;
    if (out_refs)  *out_refs  = o->refs;
    if (out_frames) {
        for (uint32_t i = 0; i < max_frames; i++) out_frames[i] = (i < o->pages) ? o->frames[i] : 0;
    }
    return 0;
}
int proc64_shm_hold_id64(uint32_t id) {
    return shm64_hold64(id);            // 0 = 成功；-1 = 没有这个对象
}
int proc64_shm_release_id64(int32_t id, int pid) {
    return shm64_release64(id, pid);    // 1 = 已回收 / 0 = 还有引用 / -1 = 没有这个对象
}

int proc64_shm_has_handle_id64(int32_t id) {
    Proc64* p = p64_current64();
    if (!p || id <= 0) return 0;
    return shm64_handle_has64(p, id) ? 1 : 0;
}

int64_t proc64_shm_create64(uint64_t size) {
    Proc64* p = p64_current64();
    const int pid = p ? (int)p->pid : -1;
    if (!p) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] create FAILED reason=no-process-context err=");
        dbg64_dec((uint64_t)(-SHM64_EPERM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EPERM64;
    }
    if (size == 0 || size > (uint64_t)SHM64_MAX_PAGES64 * PAGE_SIZE_64) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] create FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" reason=bad-size size="); dbg64_dec(size);
        dbg64_str(" cap="); dbg64_dec((uint64_t)SHM64_MAX_PAGES64 * PAGE_SIZE_64);
        dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_EINVAL64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EINVAL64;
    }
    if (shm64_free_handle64(p) < 0) {          // 先看句柄表：满了就别分配对象（免得立刻回滚）
        dbg64_line_begin64();
        dbg64_str("[SHM64] create FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" reason=handle-table-full cap="); dbg64_dec((uint64_t)SHM64_HANDLES64);
        dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_ENOMEM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_ENOMEM64;
    }
    Shm64Obj* o = nullptr;
    const int cap = shm64_cap64();          // ★ 第十八批：扩表后 16，带 /etc/tbl_small.on 时 8
    for (int i = 0; i < cap; i++) if (!g_shm64[i].used) { o = &g_shm64[i]; break; }
    if (!o) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] create FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" reason=object-table-full cap="); dbg64_dec((uint64_t)cap);
        dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_ENOMEM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_ENOMEM64;
    }
    p64_zero(o, (uint32_t)sizeof(Shm64Obj));
    o->used  = 1;
    o->id    = g_shm64_next_id++;
    if (g_shm64_next_id == 0) g_shm64_next_id = 1;
    const uint32_t want_pages = (uint32_t)((size + PAGE_SIZE_64 - 1) / PAGE_SIZE_64);
    o->pages = want_pages;
    o->refs  = 1;
    o->owner = p->pid;
    // ★ v0.10.2（帧预算）：先按 **2 MiB 对齐 + 连续** 拿（大页映射的物理前提）。
    //   拿不到才退回逐页 4 KiB —— 低内存机器行为与旧版完全一致（只是慢）。
    if (!SHM64_HUGE_ENABLE || want_pages < 256u) {
        // 小于 1 MiB 的对象不值得占用一整块 2 MiB（页池会被小对象吃光）——直接逐页分配
        // SHM64_HUGE_ENABLE=0 时全部走逐页（v0.10.2 的发版口径：见下面的常量说明）
    } else {
        void* hb = page_alloc_2mb_64();
        if (hb) {
            const uint64_t base = (uint64_t)(uintptr_t)hb;
            p64_zero(hb, PAGE_SIZE_64 * SHM64_HUGE_PAGES64);   // 一整块 2 MiB 全部清零（不给下一个进程看旧内容）
            // ★ 整块 SHM64_HUGE_PAGES64 项都填满：这样"连续性"对整块成立，
            //   1,998,848 B（488 页）这种"不足 2 MiB"的对象也能整块走大页映射。
            //   ★ v0.14.1：这里的 512 是"一块 2 MiB 有多少页"（SHM64_HUGE_PAGES64），**不是**对象
            //   上限 SHM64_MAX_PAGES64（已抬到 1024）—— 大页块就只有 2 MiB，多填就是越界写 frames[]。
            for (uint32_t i = 0; i < SHM64_HUGE_PAGES64; i++) o->frames[i] = base + (uint64_t)i * PAGE_SIZE_64;
            g_shm64_live64++;
            p->shm[shm64_free_handle64(p)] = (int32_t)o->id;
            dbg64_line_begin64();
            dbg64_str("[SHM64] create pid="); dbg64_dec((uint64_t)pid);
            dbg64_str(" id=");                dbg64_dec((uint64_t)o->id);
            dbg64_str(" size=");              dbg64_dec(size);
            dbg64_str(" pages=");             dbg64_dec((uint64_t)o->pages);
            dbg64_str(" huge=1 pa=0x");       dbg64_hex64(base);
            dbg64_str(" live=");              dbg64_dec((uint64_t)g_shm64_live64);
            dbg64_nl(); dbg64_line_end64();
            return (int64_t)o->id;
        }
    }
    for (uint32_t i = 0; i < want_pages; i++) {
        void* fp = page_alloc_64();
        if (!fp) {                             // 页池空：把已经拿到的页还回去（不泄漏）
            for (uint32_t k = 0; k < i; k++) {
                if (o->frames[k]) page_free_64((void*)(uintptr_t)o->frames[k]);
            }
            p64_zero(o, (uint32_t)sizeof(Shm64Obj));
            dbg64_line_begin64();
            dbg64_str("[SHM64] create FAILED pid="); dbg64_dec((uint64_t)pid);
            dbg64_str(" reason=page-pool-empty pages="); dbg64_dec((uint64_t)want_pages);
            dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_ENOMEM64));
            dbg64_nl(); dbg64_line_end64();
            return SHM64_ENOMEM64;
        }
        p64_zero(fp, PAGE_SIZE_64);            // ★ 页池的页**不清零**：不给下一个进程看旧内容
        o->frames[i] = (uint64_t)(uintptr_t)fp;
    }
    g_shm64_live64++;
    p->shm[shm64_free_handle64(p)] = (int32_t)o->id;
    dbg64_line_begin64();
    dbg64_str("[SHM64] create pid="); dbg64_dec((uint64_t)pid);
    dbg64_str(" id=");                dbg64_dec((uint64_t)o->id);
    dbg64_str(" size=");              dbg64_dec(size);
    dbg64_str(" pages=");             dbg64_dec((uint64_t)o->pages);
    dbg64_str(" refs=1 live=");       dbg64_dec((uint64_t)g_shm64_live64);
    dbg64_nl(); dbg64_line_end64();
    return (int64_t)o->id;
}

int64_t proc64_shm_map64(uint64_t id, uint64_t offset, uint64_t len, uint64_t out_va_uptr) {
    Proc64* p = p64_current64();
    const int pid = p ? (int)p->pid : -1;
    if (!p || id == 0 || id > 0xFFFFFFFFull) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)(pid < 0 ? 0 : pid));
        dbg64_str(" reason=no-process-or-bad-id err="); dbg64_dec((uint64_t)(-SHM64_EPERM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EPERM64;
    }
    Shm64Obj* o = shm64_find64((uint32_t)id);
    if (!o) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" id="); dbg64_dec(id);
        dbg64_str(" reason=no-such-object err="); dbg64_dec((uint64_t)(-SHM64_EINVAL64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EINVAL64;
    }
    if (!shm64_handle_has64(p, (int32_t)id)) {      // 只允许映射\"本进程持有句柄\"的对象
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" id="); dbg64_dec(id);
        dbg64_str(" reason=handle-not-held err="); dbg64_dec((uint64_t)(-SHM64_EPERM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EPERM64;
    }
    const uint64_t obj_bytes = (uint64_t)o->pages * PAGE_SIZE_64;
    if ((offset & (PAGE_SIZE_64 - 1)) || offset >= obj_bytes || len == 0 || len > obj_bytes - offset) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" id="); dbg64_dec(id);
        dbg64_str(" reason=bad-offset-or-len off="); dbg64_dec(offset);
        dbg64_str(" len="); dbg64_dec(len);
        dbg64_str(" obj_bytes="); dbg64_dec(obj_bytes);
        dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_EINVAL64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EINVAL64;
    }
    if (!user64_range_ok64(out_va_uptr, 8)) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" reason=bad-out-ptr err="); dbg64_dec((uint64_t)(-SHM64_EFAULT64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_EFAULT64;
    }
    const uint32_t page_off = (uint32_t)(offset / PAGE_SIZE_64);
    const uint32_t npages   = (uint32_t)((len + PAGE_SIZE_64 - 1) / PAGE_SIZE_64);
    if (page_off + npages > o->pages) return SHM64_EINVAL64;
    // 找一段**连续的、还没被映射的**槽（每个槽 = SHM64_SLOT_BYTES64 = 2 MiB），把同一批**物理页**
    // 挂进当前地址空间。★ v0.14.1：单对象上限抬到 4 MiB（SHM64_MAX_PAGES64 = 1024 页）而映射窗
    // 仍是 4 槽 × 2 MiB，所以 **> 2 MiB 的对象占连续多个槽** —— 槽在窗里是首尾相接的，客户端
    // 拿到的 VA 仍然是一段连续可写区域（这是"4 MiB 缓冲"能被 shm_map 出来的前提）。
    // 槽占用判据与原来一致：该槽基址的第一页已经是用户页 = 被占用（没有别的地方记这张表）。
    const uint64_t need_bytes = (uint64_t)npages * PAGE_SIZE_64;
    const uint32_t need_slots = (uint32_t)((need_bytes + SHM64_SLOT_BYTES64 - 1) / SHM64_SLOT_BYTES64);
    int slot = -1;
    for (uint32_t s = 0; s + need_slots <= SHM64_SLOTS64; s++) {
        uint32_t free_run = 1;
        for (uint32_t k = 0; k < need_slots; k++) {
            const uint64_t base = SHM64_WINDOW_VA64 + (uint64_t)(s + k) * SHM64_SLOT_BYTES64;
            if (user64_page_is_user_ok64(base)) { free_run = 0; break; }
        }
        if (free_run) { slot = (int)s; break; }
    }
    if (slot < 0) {
        dbg64_line_begin64();
        dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
        dbg64_str(" id="); dbg64_dec(id);
        dbg64_str(" reason=window-full slots="); dbg64_dec((uint64_t)SHM64_SLOTS64);
        dbg64_str(" need_slots="); dbg64_dec((uint64_t)need_slots);
        dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_ENOMEM64));
        dbg64_nl(); dbg64_line_end64();
        return SHM64_ENOMEM64;
    }
    const uint64_t va = SHM64_WINDOW_VA64 + (uint64_t)slot * SHM64_SLOT_BYTES64;
    // ★ v0.10.2（帧预算）：对象是"2 MiB 对齐 + 连续"、且这次要映射的正是整块（起点 0、512 页）
    //   时，用一整块 2 MiB 大页 —— 把"一帧跨几百个页"变成 1 个页表项。
    //   ★ v0.14.1：块大小 = SHM64_HUGE_PAGES64（512 页 = 2 MiB），与对象上限 SHM64_MAX_PAGES64
    //   （1024 页 = 4 MiB）无关；4 MiB 对象就是 2 个这样的块（nblk = 2），一块一块建大页。
    {
        const uint64_t PAGES2M = (uint64_t)SHM64_HUGE_PAGES64;                          // 512 = 2 MiB / 4 KiB
        const uint32_t nblk = (uint32_t)(((uint64_t)npages + PAGES2M - 1) / PAGES2M);   // 向上取整
        int contig = ((page_off % PAGES2M) == 0) && (nblk >= 1) &&
                     ((uint64_t)nblk * PAGES2M + page_off <= (uint64_t)SHM64_MAX_PAGES64) &&  // 不越过对象上限
                     ((o->frames[page_off] & (2ull * 1024 * 1024 - 1)) == 0) &&
                     ((va & (2ull * 1024 * 1024 - 1)) == 0);
        if (contig) {
            for (uint64_t i = 0; i < (uint64_t)nblk * PAGES2M; i++) {            // 整块连续性
                if (o->frames[page_off + i] != o->frames[page_off] + i * PAGE_SIZE_64) { contig = 0; break; }
            }
        }
        if (contig) {
            uint32_t done = 0;
            for (; done < nblk; done++) {
                if (!user64_map_phys_2mb64(va + (uint64_t)done * (2ull * 1024 * 1024),
                                           o->frames[page_off + (uint64_t)done * PAGES2M],
                                           PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64)) break;
            }
            if (done == nblk) {
                user64_paging_sync64();
                ISO64_STAC64();                               // ★ v0.12.0：写用户指针
                *(uint64_t*)(uintptr_t)out_va_uptr = va;
                ISO64_CLAC64();
                dbg64_line_begin64();
                dbg64_str("[SHM64] map pid=");  dbg64_dec((uint64_t)pid);
                dbg64_str(" id=");              dbg64_dec(id);
                dbg64_str(" slot=");            dbg64_dec((uint64_t)slot);
                dbg64_str(" va=0x");            dbg64_hex64(va);
                dbg64_str(" pa=0x");            dbg64_hex64(o->frames[page_off]);
                dbg64_str(" pages=");           dbg64_dec((uint64_t)npages);
                dbg64_str(" huge=1 u=1 refs="); dbg64_dec((uint64_t)o->refs);
                dbg64_nl(); dbg64_line_end64();
                return 0;
            }
            for (uint32_t k = 0; k < done; k++)
                (void)user64_unmap_2mb64(va + (uint64_t)k * (2ull * 1024 * 1024));
            /* 大页装不下（例如已有 4 KiB 页表）：退回逐页，绝不假装成功 */
        }
    }
    for (uint32_t i = 0; i < npages; i++) {
        if (!user64_map_phys_page64(va + (uint64_t)i * PAGE_SIZE_64, o->frames[page_off + i],
                                   PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64)) {
            for (uint32_t k = 0; k < i; k++) (void)user64_unmap_page64(va + (uint64_t)k * PAGE_SIZE_64);
            user64_paging_sync64();
            dbg64_line_begin64();
            dbg64_str("[SHM64] map FAILED pid="); dbg64_dec((uint64_t)pid);
            dbg64_str(" id="); dbg64_dec(id);
            dbg64_str(" reason=pagetable page="); dbg64_dec((uint64_t)i);
            dbg64_str(" err="); dbg64_dec((uint64_t)(-SHM64_ENOMEM64));
            dbg64_nl(); dbg64_line_end64();
            return SHM64_ENOMEM64;
        }
    }
    user64_paging_sync64();
    ISO64_STAC64();                               // ★ v0.12.0：写用户指针
    *(uint64_t*)(uintptr_t)out_va_uptr = va;
    ISO64_CLAC64();
    const int u = user64_page_is_user_ok64(va) ? 1 : 0;
    dbg64_line_begin64();
    dbg64_str("[SHM64] map pid=");  dbg64_dec((uint64_t)pid);
    dbg64_str(" id=");              dbg64_dec(id);
    dbg64_str(" slot=");            dbg64_dec((uint64_t)slot);
    dbg64_str(" va=0x");            dbg64_hex64(va);
    dbg64_str(" pa=0x");            dbg64_hex64(o->frames[page_off]);
    dbg64_str(" off=");             dbg64_dec(offset);
    dbg64_str(" len=");             dbg64_dec(len);
    dbg64_str(" pages=");           dbg64_dec((uint64_t)npages);
    dbg64_str(" refs=");            dbg64_dec((uint64_t)o->refs);
    dbg64_str(" u=");               dbg64_dec((uint64_t)u);
    dbg64_nl(); dbg64_line_end64();
    return u ? 0 : SHM64_ENOMEM64;   // 说好\"用户可读写\"：没做到就如实失败
}


// ==================== 地址空间 ====================
// 建一份新地址空间：新 PML4 + 新 PDPT；内核高半区与"前 4GB 恒等映射"共享引导期的页表。
// 用户窗口（PML4[0]/PDPT[4]）私有：PDPT 里那一条留 0，用的时候再分配 PD/PT。
static int p64_build_as64(Proc64* p) {
    void* pml4p = page_alloc_64();
    if (!pml4p) return -1;
    void* pdptp = page_alloc_64();
    if (!pdptp) { page_free_64(pml4p); return -1; }
    p64_zero(pml4p, PAGE_SIZE_64);
    p64_zero(pdptp, PAGE_SIZE_64);

    uint64_t* pml4 = p64_phys64((uint64_t)(uintptr_t)pml4p);
    uint64_t* pdpt = p64_phys64((uint64_t)(uintptr_t)pdptp);
    const uint64_t* boot = p64_phys64(p64_page64(g_boot_cr364));

    // 1) 顶层整表复制（512 项）：内核高半区（PML4[511]）**共享同一批页表**，
    //    前 4GB 恒等映射的那条链（PML4[0] -> PDPT[0..3] 的 PD）也照抄 —— 内核堆/页池/LFB
    //    都是按物理地址直接访问的，这条链必须原样成立。
    for (int i = 0; i < 512; i++) pml4[i] = boot[i];

    // 2) 但 PML4[0] 指向**我们自己**的 PDPT：把引导期那张 PDPT 整表复制过来，
    //    然后**只把 PDPT[4] 清 0** —— VA 4GiB..5GiB（用户窗口）就是这一条，
    //    于是用户窗口对每个进程私有，其余（含固件给我们留下的映射）完全一致。
    const uint64_t e0 = boot[0];
    if (!(e0 & PTE_PRESENT_64)) { page_free_64(pdptp); page_free_64(pml4p); return -1; }
    if (e0 & 0x80ULL) { page_free_64(pdptp); page_free_64(pml4p); return -1; }   // 1GB 大页：不可能
    const uint64_t* boot_pdpt = p64_phys64(p64_page64(e0));
    for (int i = 0; i < 512; i++) pdpt[i] = boot_pdpt[i];
    pdpt[4] = 0;                                        // ★ 用户窗口（4GiB..5GiB）私有
    pml4[0] = (uint64_t)(uintptr_t)pdptp | (e0 & 0xFFFULL);

    // ★ v0.11.9（KPTI）：再给一张"用户表" —— 与内核表**只差两处**：
    //   PML4[511] = 0（没有内核高半区）+ PML4[255] 数据槽里存内核表的物理地址。
    //   两张表共用同一张私有 PDPT：所以 map/unmap 用户页立刻在两张表里都生效，
    //   内核访问用户内存（copy_from_user / 信号帧 / ELF 装载）不受影响。
    uint64_t pml4u_phys = 0;
    if (kpti64_on64()) {
        void* pml4u = page_alloc_64();
        if (pml4u) {
            p64_zero(pml4u, PAGE_SIZE_64);
            uint64_t* u = p64_phys64((uint64_t)(uintptr_t)pml4u);
            for (int i = 0; i < 512; i++) u[i] = pml4[i];
            u[0]   = pml4[0];              // 同一个私有 PDPT
            u[511] = 0;                    // ★ 内核高半区：用户表里没有
            if (kpti64_link_pair64((uint64_t)(uintptr_t)pml4p, (uint64_t)(uintptr_t)pml4u) == 0 &&
                kpti64_on64()) {
                pml4u_phys = (uint64_t)(uintptr_t)pml4u;
            } else {
                page_free_64(pml4u);       // 配对失败：退回"只有内核表"（该进程不享受 KPTI，但功能正常）
            }
        }
        // 分不到页（页池紧张）：如实退化 —— 这个进程只有内核表，按老方式跑，不 KPTI
        // 它一个。不让"建进程"失败（功能优先）。
    }

    p->pml4_phys = (uint64_t)(uintptr_t)pml4p;
    p->pml4_user_phys = pml4u_phys;
    p->pdpt_phys = (uint64_t)(uintptr_t)pdptp;
    p->cr3       = p->pml4_phys;          // ★ 内核态用内核表（用户表只在 ring3 时装）
    return 0;
}
// KPTI：某个进程的"用户表"物理地址（0 = 没有，该进程按老方式跑）
uint64_t proc64_user_cr364(int pid) {
    Proc64* p = p64_find64(pid);
    if (!p) return 0;
    return p->pml4_user_phys ? p->pml4_user_phys : p->cr3;
}

void proc64_switch_to_kernel64() {                      // 内部/给 task64 兜底用
    task64_load_cr364(task64_kernel_cr364());
    task64_load_fs_base64(0);
}
void proc64_switch_to64(int pid) {
    Proc64* p = p64_find64(pid);
    if (!p) return;
    if (p->cr3) task64_load_cr364(p->cr3);
    task64_load_fs_base64(p->fs_base);
    p64_publish_cred64(p);                           // ★ P4：显式切地址空间时也把凭证带上
}
// "当前 CPU 的 CR3 是不是就是这个进程的"：决定释放地址空间前要不要切回内核地址空间。
// ★ 绝不能无条件切：fork 失败回滚时当前任务是**父进程**（它自己的地址空间正在用），
//   若此时切到内核地址空间，父进程回 ring3 时用户窗口没映射 -> 取指 #PF。
static inline bool p64_cr3_is64(const Proc64* p) {
    if (!p->cr3) return false;
    const uint64_t cur = p64_page64(p64_rd_cr364());
    // ★ v0.11.9（KPTI）：ring3 里装着的是**用户表**，内核里装着的是内核表 —— 两张都算"它的"
    if (cur == p64_page64(p->cr3)) return true;
    return p->pml4_user_phys != 0 && cur == p64_page64(p->pml4_user_phys);
}
// 释放用户区：PDPT[4] 子树里的叶子物理页 + PT/PD 页表页，最后清 PDPT[4]。
// 返回释放的页数。**不动** PDPT[0..3]（共享的恒等映射）。
static uint32_t p64_release_area64(Proc64* p) {
    if (!p->pdpt_phys) return 0;
    uint32_t n = 0;
    uint64_t* pdpt = p64_phys64(p->pdpt_phys);
    const uint64_t e3 = pdpt[4];
    if (!(e3 & PTE_PRESENT_64)) return 0;
    if (e3 & 0x80ULL) { pdpt[4] = 0; return 0; }                     // 1GB 大页（防御）
    uint64_t* pd = p64_phys64(p64_page64(e3));
    for (int i2 = 0; i2 < 512; i2++) {
        const uint64_t e2 = pd[i2];
        if (!(e2 & PTE_PRESENT_64)) continue;
        if (e2 & 0x80ULL) { pd[i2] = 0; continue; }                  // 2MB 大页（防御）
        uint64_t* pt = p64_phys64(p64_page64(e2));
        for (int i1 = 0; i1 < 512; i1++) {
            const uint64_t e1 = pt[i1];
            if (!(e1 & PTE_PRESENT_64)) continue;
            // ★ A5 前置：shm 映射窗里的页帧**属于 shm 对象**（不是进程自己的页）——
            //   这里只清 PTE，绝不能 page_free（否则进程退出会把共享页还回页池 = 双重释放，
            //   另一个进程还在用那块内存）。对象在引用数归零时自己回收（shm64_release64）。
            // ★ 本批：**设备 BAR 映射窗同理**（而且更硬）—— 那些"页"是 MMIO 物理地址，
            //   本来就不是页池的页；把它们 page_free 等于往页池链表里插一个设备地址。
            const uint64_t va = USER64_CODE_VA64 + ((uint64_t)i2 << 21) + ((uint64_t)i1 << 12);
            if (shm64_in_window64(va) || dev64_in_window64(va)) { pt[i1] = 0; continue; }
            page_free_64((void*)(uintptr_t)p64_page64(e1));
            pt[i1] = 0;
            n++;
        }
        page_free_64(pt);
        n++;
        pd[i2] = 0;
    }
    page_free_64(pd);
    n++;
    pdpt[4] = 0;
    return n;
}
// 统计用户区里的叶子页数（任务管理器/快照用）
static uint32_t p64_count_pages64(const Proc64* p) {
    if (!p->pdpt_phys) return 0;
    const uint64_t* pdpt = p64_phys64(p->pdpt_phys);
    const uint64_t e3 = pdpt[4];
    if (!(e3 & PTE_PRESENT_64) || (e3 & 0x80ULL)) return 0;
    const uint64_t* pd = p64_phys64(p64_page64(e3));
    uint32_t n = 0;
    for (int i2 = 0; i2 < 512; i2++) {
        const uint64_t e2 = pd[i2];
        if (!(e2 & PTE_PRESENT_64) || (e2 & 0x80ULL)) continue;
        const uint64_t* pt = p64_phys64(p64_page64(e2));
        for (int i1 = 0; i1 < 512; i1++) if (pt[i1] & PTE_PRESENT_64) n++;
    }
    return n;
}

// ==================== 初始化 / 模式探测 ====================
void proc64_init64() {
    if (g_init_done64) return;
    g_init_done64 = true;
    p64_zero(g_procs, (uint32_t)sizeof(g_procs));
    g_boot_cr364 = p64_rd_cr364();

    // ★ 判定"引导期页表是不是我们自己的"（决定能不能安全地 mov cr3）：
    //   BIOS 路径（boot/loader64.asm 的 lm64_build_paging）把 CR3 指到物理 0x40000 并建成
    //   linker 文档里那套结构：PML4[0] -> 0x41000（4GB 恒等映射）、PML4[511] -> 0x46000
    //   （高半区直映）。这两个条件同时成立 => 页表完全由我们掌控，切 CR3 一定安全。
    //   UEFI 路径（boot/efi/uefi64.c）**不换 CR3**，只把高半区映射挂进固件当前活动的 PML4：
    //   那个页表属于固件（只读、格式由固件决定），而且 VMware EFI 下运行期 mov cr3 已知会
    //   立刻复位 —— 所以判定失败时进"共享地址空间模式"，并在串口与文档里如实标注。
    int own = 0;
    uint64_t why = 0;
    if (p64_page64(g_boot_cr364) == (uint64_t)ML64_PML4_PHYS) {
        const uint64_t* pml4 = p64_phys64(p64_page64(g_boot_cr364));
        const uint64_t e0 = pml4[0], ehi = pml4[511];
        if ((e0 & PTE_PRESENT_64) && p64_page64(e0) == 0x41000ULL &&
            (ehi & PTE_PRESENT_64) && p64_page64(ehi) == 0x46000ULL) {
            // 再核对一张 PD 是否真的是 2MB 大页（P|RW|PS），以及高半区 PDPT[510] 存在
            const uint64_t* pdpt = p64_phys64(0x41000ULL);
            const uint64_t* pd = nullptr;
            if ((pdpt[0] & PTE_PRESENT_64) && !(pdpt[0] & 0x80ULL)) pd = p64_phys64(p64_page64(pdpt[0]));
            const uint64_t* pdpt_hi = p64_phys64(0x46000ULL);
            if (pd && (pd[0] & (PTE_PRESENT_64 | PTE_WRITE_64 | 0x80ULL)) == (PTE_PRESENT_64 | PTE_WRITE_64 | 0x80ULL) &&
                (pdpt_hi[510] & PTE_PRESENT_64)) {
                own = 1;
            } else {
                why = 2;
            }
        } else {
            why = 1;
        }
    } else {
        why = 3;
    }
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
    // ★ 实验构建：**不在这里**强行打开隔离（批次 C 的那个占位行为已废弃 —— 它会让"固件页表 +
    //   每进程 CR3"直接上电，复位/失败都看不出是哪一步）。改成：先如实保持 shared，由
    //   proc64_uefi_cr3_experiment_start64() 在**桌面起来之后**按 A -> B 顺序实测，
    //   实测通过（mov cr3 存活 + 真进 ring3）才把 g_isolate64 打开。见本文件末尾的实验段。
    if (!own) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] uefi cr3 experiment armed (mode stays shared until A/B are verified; check=");
        dbg64_dec(why);
        dbg64_str(")\n");
        dbg64_line_end64();
    }
#endif
    g_isolate64 = own;

    dbg64_line_begin64();
    dbg64_str("[PROC64] init mode=");
    dbg64_str(own ? "isolated" : "shared");
    dbg64_str(" cr3=");
    dbg64_hex64(g_boot_cr364);
    dbg64_str(" proc_max=");
    dbg64_dec((uint64_t)PROC64_MAX);
    dbg64_str(" fork_max_pages=");
    dbg64_dec((uint64_t)PROC64_FORK_MAX_PAGES);
    dbg64_nl();
    dbg64_line_end64();

    // ★ 容量自证（验收判据，格式勿改）：三个数都用常量拼出来，改了头文件这行自己就跟着变。
    //   为什么单独打一行：proc_max 只说进程表；fd 表池与任务表是否跟上了，只有并排打印才能一眼核对。
    dbg64_line_begin64();
    dbg64_str("[PROC64] cap proc=");
    dbg64_dec((uint64_t)PROC64_MAX);
    dbg64_str(" task=");
    dbg64_dec((uint64_t)TASK64_MAX);
    dbg64_str(" fd_tables=");
    dbg64_dec((uint64_t)FD64_TABLE_MAX);
    dbg64_nl();
    dbg64_line_end64();

    if (!own) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] cr3 isolation OFF (boot paging is firmware-owned, check=");
        dbg64_dec(why);
        dbg64_str("): shared address space mode -> fork/vfork/clone/execve/wait4 = -ENOSYS");
        dbg64_nl();
        dbg64_line_end64();
    }
}

int proc64_isolate64() { return g_isolate64; }

int proc64_current_ppid64() {
    Proc64* p = p64_current64();
    return (p && p->ppid > 0) ? (int)p->ppid : 0;
}
int proc64_exe_path64(char* out, uint32_t cap) {
    Proc64* p = p64_current64();
    if (!p || !out || cap == 0) return 0;
    uint32_t i = 0;
    for (; i + 1u < cap && p->exe[i]; i++) out[i] = p->exe[i];
    out[i] = 0;
    return 1;
}
static void p64_shared_note64() {
    if (g_shared_warn64) return;
    g_shared_warn64 = true;
    p64_log2("[PROC64] ", "denied (shared address space mode: no per-process cr3)");
}

int proc64_current_pid64() {
    Proc64* p = p64_current64();
    return p ? (int)p->pid : -1;
}
int proc64_find64(int pid) { return p64_find64(pid) ? 1 : 0; }
int proc64_count64() { return g_proc_count; }
// ==================== ★ A4-2a：每进程 cwd + 子进程 fd 表查询 ====================
int proc64_cwd64(char* out, uint32_t cap) {
    Proc64* p = p64_current64();
    if (!p || !out || cap == 0) return 0;
    p64_strcpy_n(out, p->cwd[0] ? p->cwd : "/", cap);
    return 1;
}
// 改当前进程的 cwd。path 必须已经过调用方规范化（绝对路径）；这里只做**存在 + 是目录**判定。
int proc64_chdir64(const char* path) {
    Proc64* p = p64_current64();
    if (!p) return -1;                                        // 没有进程上下文（终端/内核线程）
    if (!path || path[0] != '/') return -1;
    uint32_t ty = 0, sz = 0;
    if (vfs64_stat(path, &ty, &sz) != 0) return -2;            // ENOENT：不存在（或没挂卷）
    if (ty != VFS64_TYPE_DIR) return -20;                     // ENOTDIR
    // 规范化：去掉结尾多余的 '/'、结尾的 "." 段，以及"尾段是 '..'"的情况（把前一段也去掉）。
    // 为什么必须做：cwd 是 getcwd(79) 的返回值，用户会**逐字节**比对（实测 `chdir("..")` 之后
    // 期望 "/" 而不是 "/tmp/.."）。本文件系统没有符号链接，所以按"段"做文本规范化就是正确解。
    char canon[PROC64_CWD_MAX];
    int n = 0;
    for (int i = 0; path[i] && n < (int)sizeof(canon) - 1; i++) canon[n++] = path[i];
    canon[n] = 0;
    for (;;) {
        int len = n;
        while (len > 1 && canon[len - 1] == '/') len--;                     // 结尾 '/'
        if (len > 1 && canon[len - 1] == '.') {
            if (len == 2 || canon[len - 2] == '/') { len--; n = len; canon[n] = 0; continue; }   // "/."
            if (len > 2 && canon[len - 2] == '.' && (len == 3 || canon[len - 3] == '/')) {       // "/.."
                len -= 3;                                                                        // 去掉 "/.."
                while (len > 1 && canon[len - 1] != '/') len--;                                  // 再吃掉前一段
                if (len > 1) len--;                                                              // 连同分隔符（保留根 "/"）
                if (len < 1) len = 1;
                n = len; canon[n] = 0;
                continue;
            }
        }
        n = len;
        canon[n] = 0;
        break;
    }
    if (n <= 0 || n >= (int)PROC64_CWD_MAX) return -1;
    for (int i = 0; i <= n; i++) p->cwd[i] = canon[i];
    dbg64_line_begin64();
    dbg64_str("[PROC64] chdir pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" cwd=");
    dbg64_str(p->cwd);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}
FdTable64* proc64_fdtab_of64(int pid) {
    Proc64* p = p64_find64(pid);
    return p ? p->fdtab : nullptr;
}
const char* proc64_current_name64() {
    Proc64* p = p64_current64();
    return p ? p->name : "none";
}
int proc64_info64(int idx, Proc64Info* out) {
    if (!out || idx < 0 || idx >= PROC64_MAX) return 0;
    Proc64* p = p64_slot64(idx);
    if (!p) { p64_zero(out, (uint32_t)sizeof(Proc64Info)); return 0; }
    Proc64* cur = p64_current64();
    out->pid        = (uint32_t)p->pid;
    out->ppid       = (uint32_t)(p->ppid < 0 ? 0 : p->ppid);
    out->state      = p->state;
    out->task_id    = p->task_id;
    out->is_current = (cur == p) ? 1u : 0u;
    out->pages      = p64_count_pages64(p);
    out->cr3        = p->cr3;
    out->exit_code  = (int32_t)p->exit_code;
    out->term_sig   = p->term_sig;
    for (int i = 0; i < PROC64_NAME_MAX; i++) out->name[i] = p->name[i];
    out->name[PROC64_NAME_MAX - 1] = 0;
    return 1;
}
uint64_t proc64_user_pages64(int pid) {
    Proc64* p = p64_find64(pid);
    return p ? (uint64_t)p64_count_pages64(p) : 0;
}

// ==================== 创建 / 退出 / 释放 ====================
int proc64_create64(const char* name, int ppid) {
    if (!g_isolate64) { p64_shared_note64(); return -1; }
    const int slot = p64_free_slot64();
    if (slot < 0) { p64_log2("[PROC64] create FAILED reason=no-slot name=", name); return -1; }
    Proc64* p = &g_procs[slot];
    p64_zero(p, (uint32_t)sizeof(Proc64));
    // ★ 批次 D：先拿一张 fd 表（池满 = 建不了进程；16 进程 + 内核表 < FD64_TABLE_MAX=20，正常不会）
    p->fdtab = fd64_table_alloc64();
    if (!p->fdtab) {
        p64_zero(p, (uint32_t)sizeof(Proc64));
        p64_log2("[PROC64] create FAILED reason=fd-table name=", name);
        return -1;
    }
    if (p64_build_as64(p) != 0) {
        fd64_table_close_all64(p->fdtab);
        fd64_table_free64(p->fdtab);
        p64_zero(p, (uint32_t)sizeof(Proc64));
        p64_log2("[PROC64] create FAILED reason=pagetable name=", name);
        return -1;
    }
    p->pid     = g_next_pid64++;
    if (g_next_pid64 <= 0) g_next_pid64 = 1;
    p->ppid    = ppid;
    p->state   = PROC64_READY;
    p->exit_pending = 0;                             // ★ 本批：兜底收尾标记（p64_zero 已清；显式再钉一次）
    p->cr3     = p->pml4_phys;
    p->fs_base = 0;
    p->gs_base = 0;                                  // ★ v0.9.45（W2）：TEB 基址清零
    p64_strcpy_n(p->name, name ? name : "proc", PROC64_NAME_MAX);
    p->pgid = (int32_t)p->pid;                          // ★ A4-5：新进程自成一个进程组（fork 会继承）
    sig64_state_init64(&p->sig);                        // ★ A4-5：信号状态清零（handler 全 SIG_DFL）
    p64_strcpy_n(p->exe, "?", PROC64_PATH_MAX);
    p64_strcpy_n(p->cwd, "/", PROC64_CWD_MAX);          // ★ A4-2a：新进程的 cwd = 根
    {   // ★ P4：新进程**继承当前凭证**（内核启动期 = root；fork = 父进程；终端 run = 终端会话身份）
        Vfs64Cred64 cr;
        vfs64_get_cred64(&cr);
        p->uid = cr.uid; p->gid = cr.gid; p->euid = cr.euid; p->egid = cr.egid;
    }
    g_proc_count++;

    dbg64_line_begin64();
    dbg64_str("[PROC64] create pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" name=");
    dbg64_str(p->name);
    dbg64_str(" cr3=");
    dbg64_hex64(p->cr3);
    dbg64_str(" ppid=");
    dbg64_dec((uint64_t)(p->ppid < 0 ? 0 : p->ppid));
    dbg64_str(" uid=");
    dbg64_dec(p->euid);
    dbg64_nl();
    dbg64_line_end64();
    return (int)p->pid;
}

// ==================== ★ P4：每进程凭证（uid/gid/euid/egid）+ 发布给 VFS ====================
// 发布点有两个：
//   * 任务被调度时（task64 的 task_apply_ctx64 -> task64_cred_hook64，见下）；
//   * 显式切地址空间（proc64_switch_to64）。
// have = 0（proc == nullptr，任务 0/内核线程）-> vfs64 恢复**会话身份**（userdb64 设的那份）。
static void p64_publish_cred64(Proc64* p) {
    if (p) vfs64_set_proc_cred64(1, p->uid, p->gid, p->euid, p->egid);
    else   vfs64_set_proc_cred64(0, 0, 0, 0, 0);
}
// task64.cpp 的弱引用目标：每次任务切换都会调用（安装介质内核不链本文件 -> 该符号缺失，弱引用为 0）
extern "C" void task64_cred_hook64(void* proc) {
    Proc64* p = (Proc64*)proc;
    if (p && (p < &g_procs[0] || p >= &g_procs[PROC64_MAX])) p = nullptr;   // 防御：不是我们的表
    if (p && p->state == PROC64_FREE) p = nullptr;
    p64_publish_cred64(p);
}
// 系统调用侧用：取当前进程凭证（返回 -1 = 没有进程上下文，调用方退化为"会话身份"）
int proc64_get_cred64(uint32_t* uid, uint32_t* gid, uint32_t* euid, uint32_t* egid) {
    Proc64* p = p64_current64();
    if (!p) return -1;
    if (uid) *uid = p->uid;
    if (gid) *gid = p->gid;
    if (euid) *euid = p->euid;
    if (egid) *egid = p->egid;
    return 0;
}
// 系统调用侧用：改当前进程凭证（setuid/setgid/seteuid/setegid 的落点）；
//   改完**立刻发布**给 VFS（本进程之后即使不切换任务也按新身份判定）。
int proc64_set_cred64(uint32_t uid, uint32_t gid, uint32_t euid, uint32_t egid) {
    Proc64* p = p64_current64();
    if (!p) return -1;
    p->uid = uid; p->gid = gid; p->euid = euid; p->egid = egid;
    p64_publish_cred64(p);
    return 0;
}

// 释放进程槽（地址空间在 p64_exit64 里已经还了）。调用方保证它的任务已经不会再跑。
void proc64_destroy64(int pid) {
    Proc64* p = p64_find64(pid);
    if (!p) return;
    if (p->state != PROC64_EXITED) {                    // 还活着：先把它的任务全部打死（不该发生）
        // ★ 本批：线程解耦后一个进程可能有多条任务（兄弟线程）。只杀 p->task_id 会留下孤立的
        //   兄弟线程 —— 它们继续在**即将被释放的地址空间**上跑（立刻 #PF），而且释放完 Proc64
        //   结构后它们 TCB 里的 proc 指针还指着这块已被复用的内存。所以按 proc 指针杀**全部**。
        // ★ 本批（协作式 kill）：这里必须用**强杀**变体，不能用 task64_kill_proc64 ——
        //   本函数紧接着就要 free PML4/PDPT/用户页并把槽置 FREE。协作式的 kill_req 会让被杀
        //   任务**还能被调度**，切进去就装载一块已释放的 CR3（立刻 #PF / 三重故障）。
        //   强杀的代价 = 每条任务泄漏 32 KiB 内核栈（kill_forced=1，回收路径不 kfree），
        //   换来"绝不恢复一块已释放的栈 / 绝不装载一块已释放的页表"。见 task64.h 的说明。
        const int killed = task64_kill_proc_force64(p, 0);
        if (killed > 0) {
            dbg64_line_begin64();
            dbg64_str("[PROC64] destroy pid=");
            dbg64_dec((uint64_t)p->pid);
            dbg64_str(" killed=");
            dbg64_dec((uint64_t)killed);
            dbg64_str(" (all threads)\n");
            dbg64_line_end64();
        }
    }
    if (p64_cr3_is64(p)) proc64_switch_to_kernel64();   // ★ 只在"正在用它的地址空间"时才切走
    if (p->fdtab) {                                     // ★ 批次 D：关掉这张表里的所有 fd（引用 -1）
        fd64_table_close_all64(p->fdtab);
        fd64_table_free64(p->fdtab);
        p->fdtab = nullptr;
    }
    // ★ A5 前置：句柄/焦点清理（对\"已经 exit 过\"的进程是空操作：p64_exit64 里已清完、
    //   shm[] 已置 0；对\"没走过 exit 就被销毁\"的进程是真正的回收）。
    shm64_drop_all64(p);
    dev64_drop_all64(p);                 // ★ 本批：设备映射记账（MMIO 页帧不属于页池，只清记账）
    ev64_proc_release64((int)p->pid);
    // ★ A5：Wayland 组合器的 surface/引用回收（弱引用：没有这个模块时按 nullptr 跳过）
    if (wl64_proc_release64) wl64_proc_release64((int)p->pid);
    if (drm64_proc_release64) drm64_proc_release64((int)p->pid);
    if (flock64_proc_release64) (void)flock64_proc_release64((int)p->pid);   // ★ v0.12.20：放掉它持有的文件锁
    if (p->pdpt_phys || p->pml4_phys) {
        p64_release_area64(p);
        if (p->pdpt_phys) page_free_64((void*)(uintptr_t)p->pdpt_phys);
        if (p->pml4_phys) page_free_64((void*)(uintptr_t)p->pml4_phys);
        if (p->pml4_user_phys) page_free_64((void*)(uintptr_t)p->pml4_user_phys);
    }
    const int32_t keep_pid = p->pid;
    p64_zero(p, (uint32_t)sizeof(Proc64));
    p->state = PROC64_FREE;
    if (g_proc_count > 0) g_proc_count--;
    dbg64_line_begin64();
    dbg64_str("[PROC64] reap pid=");
    dbg64_dec((uint64_t)keep_pid);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ 本批：ppid=0 孤儿进程的内核侧收尸 ====================
// 判据集中在这里（自检也用它）：**只收**"僵尸 + ppid==0 + 不是自己"的槽。
//   为什么不做"父进程已死"的推断：槽会复用，任何按"父 pid 现在指向谁"的判定都可能把
//   别人正在用的进程当成孤儿 —— 判错就是杀别人的进程。所以只认 ppid==0 这一种（app64 拉起的）。
static int p64_reapable_orphan64(const Proc64* p, int cur_pid) {
    if (!p) return 0;
    if (p->state != PROC64_EXITED) return 0;            // 只收僵尸（地址空间/fd 已在 p64_exit64 收完）
    if (p->pid <= 0) return 0;
    if (p->ppid != 0) return 0;                         // ★ 只做 ppid==0 这一种
    if (cur_pid > 0 && (int)p->pid == cur_pid) return 0; // 绝不动自己
    return 1;
}

// 周期性扫描（调用点 = task64.cpp 的 task_drain_reap -> task64_maintenance64；每 64 次 drain
// ≈ 256 ms 一次）。为什么必须在**任务上下文**：proc64_destroy64 会关 fd 表、放页表、
// 调 flock64_proc_release64 / wl64 / drm64 的回收钩子 —— 都要拿锁/碰内核堆，IRQ 里绝不许做。
int proc64_reap_orphans64(void) {
    int n = 0;
    Proc64* cur = p64_current64();
    const int cur_pid = cur ? (int)cur->pid : -1;       // -1 = 没有进程上下文（任务 0 / 内核线程）
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64* p = &g_procs[i];
        if (!p64_reapable_orphan64(p, cur_pid)) continue;
        const int pid = (int)p->pid;
        // 名字与 pid 都会被 proc64_destroy64 的 p64_zero 抹掉 —— 先拷出来给取证打点用。
        char nm[PROC64_NAME_MAX];
        p64_strcpy_n(nm, p->name, PROC64_NAME_MAX);
        proc64_destroy64(pid);                          // 既有路径：fd/页表/flock/shm/wl/drm + `[PROC64] reap`
        dbg64_line_begin64();
        dbg64_str("[PROC64] reap orphan pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" name=");
        dbg64_str(nm);
        dbg64_nl();
        dbg64_line_end64();
        n++;
    }
    return n;
}

// ==================== 退出收尾：快/慢两条路**共用**的资源清理段 ====================
// 为什么抽出来（本批）：协作式终止的兜底路径（proc64_finish_pending_exits64，见下）必须在
//   "确实没有活线程"的节拍上做**和快路径一模一样**的收尾：释放地址空间/fd 表/shm/dev/evq/
//   wl/drm + flock + r3drv + `[PROC64] exit …` 打点。两份实现迟早漂移，而那条打点是测试判据
//   （格式一字不改）。所以 p64_exit64 只剩一个幂等门，真正的收尾只在这里。
// 前置条件：p 是活槽（state != FREE/EXITED）；**幂等门由调用方把守**。
// ★ 兜底路径跑在**别人**的 CR3 上，所以这里必须保留 p64_cr3_is64(p) 判据：
//   只有"退出的是**当前任务自己**的进程"时才能动 CR3/TCB，否则会把维护者自己的地址空间切走。
static void p64_teardown64(Proc64* p, uint32_t code, uint32_t sig) {
    const uint32_t pages = p64_count_pages64(p);        // 必须在释放之前取（与既有口径一致）
    // ★ 只有"退出的是**当前任务自己**的进程"时才能动 CR3/TCB：
    //   kill 路径是在**别人**（父进程）的上下文里替目标收尾的，那时当前任务的 CR3 属于父进程、
    //   绝不能切走 —— 否则父进程一回到 ring3 就取指 #PF（实测症状：kill 之后父进程在
    //   0x10000040B 上 instruction-fetch fault）。顺带：PML4 页马上要还给页池，所以**自己**退出
    //   时还必须把 TCB 里的 mm_cr3 清 0，免得被抢占再切回来时去装载一块已释放的页表。
    const bool self = p64_cr3_is64(p);
    if (self) task_set_current_mm64(0, 0);
    p64_release_area64(p);
    if (p->pdpt_phys) { page_free_64((void*)(uintptr_t)p->pdpt_phys); p->pdpt_phys = 0; }
    if (p->pml4_phys) { page_free_64((void*)(uintptr_t)p->pml4_phys); p->pml4_phys = 0; }
    if (p->pml4_user_phys) { page_free_64((void*)(uintptr_t)p->pml4_user_phys); p->pml4_user_phys = 0; }
    // ★ 批次 D：fd 表随进程退出一起收（close_all = 每个 fd 引用计数 -1；fork 出来的兄弟进程
    //   若还共享着同一个 OpenFile64/pipe，对象会活下来 —— 这就是 POSIX 的语义）
    if (p->fdtab) {
        fd64_table_close_all64(p->fdtab);
        fd64_table_free64(p->fdtab);
        p->fdtab = nullptr;
    }
    // ★ A5 前置：进程退出 -> (a) 每个 shm 句柄引用 -1（归零则由对象表回收页帧）；
    //   (b) 如果它正持有键盘焦点/指针捕获，代它释放（打点 reason=exit），
    //   否则焦点会停在一个已经死掉的 pid 上，后面的进程再也收不到键盘。
    shm64_drop_all64(p);
    dev64_drop_all64(p);                 // ★ 本批：同上（进程退出路径）
    ev64_proc_release64((int)p->pid);
    // ★ A5：Wayland 组合器的 surface/引用回收（与上面同一条：弱引用 + 判空）
    if (wl64_proc_release64) wl64_proc_release64((int)p->pid);
    if (drm64_proc_release64) drm64_proc_release64((int)p->pid);
    // ★ v0.12.20：进程退出 = 放掉它的全部文件锁（flock 的"进程一死锁就没了"）
    if (flock64_proc_release64) (void)flock64_proc_release64((int)p->pid);
    ev64_reset64(&p->evq);
    p->exit_pending = 0;                 // ★ 幂等门：收尾之后绝不允许第二次（兜底路径还会先清一次）
    p->cr3       = 0;
    p->exit_code = code & 0xFFu;
    p->term_sig  = sig;
    p->state     = PROC64_EXITED;
    if (r3drv64_on_die64) r3drv64_on_die64((int)p->pid);   // ★ 同一拍把死亡时间戳打给监督器
    p->frame     = 0;
    p->mmap_next = 0;
    p->brk_start = p->brk_end = p->brk_limit = 0;
    // 父进程的"有子可收"（SIGCHLD 语义：只置标志、不投递）
    Proc64* par = (p->ppid > 0) ? p64_find64(p->ppid) : nullptr;
    if (par) par->sigchld = 1;

    dbg64_line_begin64();
    dbg64_str("[PROC64] exit pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" code=");
    dbg64_dec((uint64_t)p->exit_code);
    dbg64_str(" cr3_released=1 pages_freed=");
    dbg64_dec((uint64_t)pages);
    if (p->term_sig) { dbg64_str(" sig="); dbg64_dec((uint64_t)p->term_sig); }
    dbg64_nl();
    dbg64_line_end64();
}

// 退出：记退出码/信号 -> **释放地址空间与 CR3** -> 置 EXITED（僵尸，等父进程 wait4 收）。
// 为什么地址空间立刻还：僵尸只需要"退出码 + 状态"，用户页/页表页没有保留价值（Linux 会保留
// 一部分用于 core dump/调试，本内核没有那些设施）。
// ★ 快路径（原来就有的一条）：**最后一个线程**自己退出时在这里就地收尾。
// ★ 幂等：已 EXITED 的槽再进来直接返回（绝不做第二次）。
static void p64_exit64(Proc64* p, uint32_t code, uint32_t sig) {
    if (!p || p->state == PROC64_EXITED) return;
    p64_teardown64(p, code, sig);
}

// 兜底路径的判据（自检 bit6 与扫描循环共用同一份实现；纯表级，不碰 task64/不分配）。
// `exit_pending` 就是幂等门：只处理置了位的活槽。
static int p64_exit_pending64(const Proc64* p) {
    if (!p) return 0;
    if (p->state == PROC64_FREE || p->state == PROC64_EXITED) return 0;  // 空槽 / 已收尾
    if (p->pid <= 0) return 0;
    if (!p->exit_pending) return 0;                                      // 幂等门
    return 1;
}

// ==================== ★ 本批（①）：强杀也要在进程上记账 ====================
// 为什么需要它（真缺陷，唯一后果是"进程永远不 EXITED"）：
//   task64 的强杀路径（task64_kill_proc_force64 / task64_force_dead64 的 2 秒超时支）把任务
//   置 DEAD，但**没有人**置 p->exit_pending。而兜底收尾 proc64_finish_pending_exits64 的判据
//   正是 exit_pending —— 于是"最后一个活任务被强杀"之后：task64_proc_live64 归零（DEAD 不算
//   活任务），判据却不成立；进程停在非 EXITED，wait4 永远等不到，Proc64 槽泄漏。
//   典型受害者 = **纯 ring3 自旋、不调任何系统调用的线程**：它永远走不到安全点，kill_req
//   2 秒后只能强杀，于是整条进程跟着卡死。
//   proc64_destroy64 / proc64_sig_die_other64 走强杀时也会记一笔（它们紧接着就 p64_exit64 /
//   p64_zero 抹槽，记了无害 —— 好处是两条路的语义完全一致，不用记两套规则）。
// 语义（与 proc64_thread_exit64 的 others>0 分支同一口径，别在这里另发明一套）：
//   * 只记活槽：FREE / EXITED / pid<=0 一律忽略（槽会复用，判错就是动别人的进程）；
//   * 退出码/死因：group_exit=1 时**复用发起者记下的值**（绝不覆盖）；否则只认第一条记录
//     （exit_code = code，death_sig = SIGKILL 9 —— 强杀的唯一口径，与
//      proc64_sig_die_current64 的 `code = 128 + death_sig` 同源）；
//   * 幂等门 = exit_pending：同一个进程被多条任务强杀时只记一次；
//   * **不**在这里置 p->group_exit：置 1 会让 thread_exit 的"以发起者为准"覆盖掉普通强杀的码。
// 返回 1 = 这次真的记了（= 调用方"记账成功"的证据，task64 把它打成 proc_noted=1）；
//      0 = 没记（空槽 / 已收尾 / 已经记过）。
// 上下文：task64 的**任务上下文**（维护节拍 / 销毁路径），可能在一小段关中断里被调用 ——
//   本函数只写字段：不分配、不拿锁、不打点（串口输出留给调用方 / 留给收尾那行 [PROC64] exit）。
int proc64_note_exit_pending64(void* proc, uint32_t code) {
    Proc64* p = (Proc64*)proc;
    if (!p) return 0;
    if (p->state == PROC64_FREE || p->state == PROC64_EXITED) return 0;   // 空槽 / 已收尾
    if (p->pid <= 0) return 0;
    if (p->exit_pending) return 0;                       // 幂等门：已经记过（多条任务强杀同一进程）
    if (!p->group_exit) {                                // 组退出：以发起者记下的码/死因为准
        p->exit_code = code & 0xFFu;
        p->death_sig = (uint32_t)SIG64_KILL;
    }
    p->exit_pending = 1;
    return 1;
}

// ==================== ★ 本批：协作式终止的**兜底收尾** ====================
// 为什么需要（真缺陷，1 红 1 绿）：clone 线程 + exit_group 走协作式终止（kill_req）时，兄弟线程
//   可能已经收到 kill_req、但还没走到安全点、还没置 DEAD —— task64_proc_threads64 仍把它们算作
//   活任务。而 exit_group 的发起者（组长）通常**最先**退：组长看到 others>=1 -> 只死自己；两个
//   被杀者到安全点后也各自看到 others>=1 -> 也只死自己。三个人都没看到 others==0 -> 进程永远
//   不转 EXITED、`[PROC64] exit` 一行不打、Proc64 槽泄漏（串口实证：只有 thread exit / reap，
//   没有 `[PROC64] exit pid=24`）。竞态在"谁是最后一个"的判定上，**不能**靠调计数公式修：
//   必须把收尾搬到"确实没有活任务"的节拍上。
// 判据（三条同时成立才收）：state != EXITED && exit_pending && 该 proc 名下没有活任务。
// 幂等门：只认 exit_pending；调用前先清 0、p64_teardown64 里再清一次 -> 绝不做第二次。
// 上下文：只在 task64.cpp 的 task64_maintenance64（任务上下文，≈256 ms 一拍）调用 ——
//   会关 fd 表/放页表/调 flock64 与 wl64/drm64 的回收钩子，IRQ 里绝不许做。
// 打点顺序（测试判据依赖）：[PROC64] exit（与快路径一字不差）-> [PROC64] exit-late -> reap。
int proc64_finish_pending_exits64(void) {
    int n = 0;
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64* p = &g_procs[i];
        if (!p64_exit_pending64(p)) continue;
        // ★ 必须按 **proc 指针**数活任务，不能再用 p->task_id 去问 task64_proc_threads64：
        //   组长（p->task_id 那条）通常最先退出、先被回收，槽位一变 FREE 那个入口就直接返回 0 ——
        //   兄弟线程还活着却判成"没人了"，于是拆掉它们正在用的地址空间（立刻 #PF）。
        if (task64_proc_live64(p) != 0) continue;        // 还有活任务：等下一拍
        const int pid = (int)p->pid;
        const uint32_t code = p->exit_code;              // 收尾会原样写回；先留一份
        const uint32_t sig  = p->death_sig;
        p->exit_pending = 0;                             // 幂等门：先关（teardown 里再清一次）
        p64_teardown64(p, code, sig);                    // `[PROC64] exit …`（格式与快路径一字不差）
        dbg64_line_begin64();
        dbg64_str("[PROC64] exit-late pid=");
        dbg64_dec((uint64_t)p->pid);
        dbg64_str(" code=");
        dbg64_dec((uint64_t)p->exit_code);
        dbg64_str(" threads=0");
        dbg64_nl();
        dbg64_line_end64();
        proc64_destroy64(pid);                           // 抹槽（打 `[PROC64] reap pid=`）
        n++;
    }
    return n;
}

// ==================== 任务入口：在进程自己的地址空间里跑 ring3 ====================
extern "C" void proc64_task_entry64(void* arg) {
    Proc64* p = (Proc64*)arg;
    if (!p) { task_exit64(); }
    const int pid = p->pid;
    p->state = PROC64_RUNNING;
    // 显式切地址空间：不依赖"调度器已经切过"（任务第一次跑起来时调度器当然切过，
    // 但这里再切一次是幂等的、也让"这个任务属于这个进程"这件事自证——见 proc64.h 第 3 条）。
    if (p->cr3) { task64_load_cr364(p->cr3); task64_load_fs_base64(p->fs_base); }
    // 诊断（启动期演示只有一次，留一行证据：帧/入口/栈/CR3 到底对不对）
    dbg64_line_begin64();
    dbg64_str("[PROC64] task pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" frame=0x");
    dbg64_hex64(p->frame);
    dbg64_str(" cr3=0x");
    dbg64_hex64(p64_rd_cr364());
    if (p->frame) {
        const pt_regs64* f = (const pt_regs64*)(uintptr_t)p->frame;
        dbg64_str(" rip=0x");
        dbg64_hex64(f->rip);
        dbg64_str(" rsp=0x");
        dbg64_hex64(f->rsp);
        dbg64_str(" cs=0x");
        dbg64_hex64(f->cs);
        dbg64_str(" ss=0x");
        dbg64_hex64(f->ss);
    }
    dbg64_nl();
    dbg64_line_end64();
    const uint64_t rc = user64_enter_frame64((const pt_regs64*)(uintptr_t)p->frame, p->name);
    // ★ 本批：**统一退出门控**（原来是无条件 p64_exit64）。
    //   为什么必须门控：线程解耦后"这条任务退出了"不等于"进程退出了"。组长（主任务）先退出、
    //   兄弟线程还在跑的时候如果就 p64_exit64，会把它们正在用的地址空间/fd 表全拆掉
    //   （症状：兄弟线程下一次访存就 #PF，或者 close 掉它正持有的 fd）。
    //   exit_group(231) 的"先杀兄弟"也**在门控里**收口（见 proc64_thread_exit64 的 want_group_exit
    //   分支）：组长路径与线程路径（mt64 的 tail）走的是同一个入口，所以只有一处实现。
    proc64_thread_exit64((uint32_t)(rc & 0xFFULL), p->death_sig);   // ★ A4-5：死因带进退出记录
    task_exit64();                                      // 不返回（任务侧回收交给 task64）
}

// ==================== ★ 本批：线程/进程退出的统一门控 ====================
// 语义（一句话）：**最后一个线程退出时**才拆进程，其它情况只死这一条任务。
//   want_group_exit = 1（exit_group 231）-> 先按 proc 指针杀光除自己以外的全部兄弟；
//     杀完 others 必然是 0（task64_proc_threads64 不数 DEAD），所以直接落到"完整回收"那一支。
//   others = 同 proc 还活着的任务数 - 1。不数 DEAD 的意思是："已被杀但还没回收"的兄弟不会
//     让门控误判成"还有人活着"（否则最后一个线程一退，进程就永远是僵尸、地址空间泄漏）。
//   others > 0  -> 只打 [MT] thread exit，**不拆任何东西**；★ 本批起把退出语义记到进程上并置
//                  p->exit_pending（见下），由 proc64_finish_pending_exits64 兜底收尾，然后 task_exit64；
//   others == 0 -> p64_exit64（原样：flock 释放 / fd close_all / 地址空间回收 / 僵尸记账），
//                  然后 task_exit64。**快路径保留**：它是常态，兜底只为竞态窗口。
// ★ 本批为什么 others>0 也要记账（真缺陷）：并发的协作式终止里"最后一个"不可判定 —— 组长
//   （exit_group 发起者）通常最先退，两个被杀者到安全点之前仍被 task64_proc_threads64 计入，
//   于是三条任务各自都看到 others>=1、谁都不做进程收尾（串口实证：只有 thread exit / reap，
//   没有 [PROC64] exit pid=24）。所以"只死自己"这一支必须留下 exit_pending，把收尾搬到
//   维护节拍（task64_maintenance64 -> proc64_finish_pending_exits64）上做。
//   两条路都只做一次：幂等门 = exit_pending（收尾前清 0、teardown 里再清） + state=EXITED。
// 为什么 p64_exit64 之后还要 task_exit64：p64_exit64 只收**进程**侧资源（并把状态置 EXITED）；
//   任务侧的 TCB / 内核栈 / 线程帧块由 task64 的回收路径负责（task_drain_reap）。
// 为什么"先杀兄弟"只在这里实现一处：组长路径（proc64_task_entry64）、线程路径（mt64 的退出尾巴）、
//   exit_group 入口（mt64_group_exit64）全都走这个函数 —— 三处各写一遍迟早漂移。
void proc64_thread_exit64(uint32_t rc, uint32_t death_sig) {
    Proc64* p = p64_current64();
    if (!p) { task_exit64(); }                          // 没有进程上下文：按普通任务退出（防御）

    const uint32_t tid = task_current_id_64();

    if (task64_current_want_group_exit64()) {           // exit_group：先杀兄弟
        // ★ 本批：**协作式**请求（只置 kill_req + 唤醒，不动 state/帧/栈）。
        //   旧写法在这里把兄弟当场置 DEAD 并挂回收队列 —— 它们可能正阻塞在内核里
        //   （futex 等待 / sleep / poll），内核栈随后被 kfree，再恢复就是 use-after-free。
        //   deadline 兜底在 task64 的周期性维护里（2 秒；超时强杀 + 泄漏栈）。
        // ★ 组退出码/死因先记进 Proc64：协作式之后"最后一个退出的线程"往往是被杀的兄弟
        //   （它自己的 rc 是 0），收尾必须用发起者的组退出码，否则 wait4 拿到的 status 会错。
        p->group_exit = 1;
        p->exit_code  = rc & 0xFFu;
        p->death_sig  = death_sig;
        const int killed = task64_kill_proc64(p, tid);
        // ★ v0.12.21：**只有真杀到兄弟**才打 group exit。
        //   旧写法无条件打，结果单线程进程（信号致死 / 普通 exit_group）也打一条
        //   `[MT] group exit pid=N killed=0`，把 boot 期的 pid=6/13/20… 全刷进串口，
        //   既污染判据（`[TASK64] mt64_test` 的 R17/R19 抓到 pid=6 那条）也让人误判。
        if (killed > 0) {
            dbg64_line_begin64();
            dbg64_str("[MT] group exit pid=");
            dbg64_dec((uint64_t)p->pid);
            dbg64_str(" killed=");
            dbg64_dec((uint64_t)killed);
            dbg64_nl();
            dbg64_line_end64();
        }
    }

    int others = task64_proc_threads64(tid) - 1;
    if (others < 0) others = 0;

    if (others > 0) {                                   // 还有兄弟线程：只死这一条，什么都不拆
        dbg64_line_begin64();
        dbg64_str("[MT] thread exit tid=");
        dbg64_dec((uint64_t)tid);
        dbg64_str(" proc=");
        dbg64_dec((uint64_t)p->pid);
        dbg64_str(" others=");
        dbg64_dec((uint64_t)others);
        dbg64_nl();
        dbg64_line_end64();
        // ★ 本批：把退出语义记到**进程**上，并置兜底收尾标记 —— 这是本修复的核心。
        //   为什么"只死自己"这一支也必须记：协作式终止下最后一个线程可能**永远看不到** others==0
        //   （组长先退、被杀兄弟还在往安全点走的窗口里，各自都看到 others>=1）—— 进程就永远不转
        //   EXITED、`[PROC64] exit` 一行不打、Proc64 槽泄漏。真正的收尾交给维护节拍上的
        //   proc64_finish_pending_exits64（那里按"确实没有活任务"判定，与谁最后退无关）。
        //   退出码/死因：组退出（group_exit=1）时**复用发起者记下的值**（绝不覆盖）；否则
        //   以第一条记录为准（与原来"最后一个线程退出时用它的 rc"同口径，只是提前到了这里）。
        if (!p->group_exit) {
            if (!p->exit_pending) {
                p->exit_code = rc & 0xFFu;
                p->death_sig = death_sig;
            }
        }
        p->exit_pending = 1;
        task_exit64();                                  // 不返回
    }

    // ★ 本批：组退出进行中（p->group_exit=1）时，**退出码/死因以发起者记下的为准** ——
    //   协作式之后最后一个退出的往往是被杀的兄弟线程（rc=0），不能用它覆盖组退出码。
    p64_exit64(p,
               p->group_exit ? p->exit_code : rc,
               p->group_exit ? p->death_sig : death_sig);   // 我是最后一个：完整进程收尾
    task_exit64();                                      // 不返回
}

// ==================== 装载 ELF 并启动（启动期演示 / execve 都复用）====================
// 两个入口：
//   proc64_start_elf64(pid, path)        —— argv = { path }（老行为，一字不改）；
//   proc64_start_elf64_argv64(pid, path, argv, argc) —— ★ A4-5：带**真 argv**（编辑器要文件名参数）。
int proc64_start_elf64_argv64(int pid, const char* path, const char* const* argv, uint32_t argc) {
    Proc64* p = p64_find64(pid);
    if (!p) return -1;
    if (!g_isolate64) { p64_shared_note64(); return -1; }
    if (!path || path[0] != '/') return -1;

    // 1) 切到该进程的地址空间：装载必须在它自己的 CR3 下做（页级助手按当前 CR3 走表）
    if (p->cr3) task_set_current_mm64(p->cr3, 0);        // ★ 装载期间**对抢占安全**地保持在该进程地址空间
    task64_load_fs_base64(p->fs_base);
    elf64_forget64();

    uint64_t entry = 0, rsp = 0;
    if (elf64_load_for_exec64(path, argv, argc, &entry, &rsp) != 0) {
        task_set_current_mm64(0, 0);
        proc64_switch_to_kernel64();
        p64_log2("[PROC64] start FAILED reason=load path=", path);
        return -1;
    }
    dbg64_line_begin64();
    dbg64_str("[PROC64] start loaded entry=0x");
    dbg64_hex64(entry);
    dbg64_str(" rsp=0x");
    dbg64_hex64(rsp);
    dbg64_str(" pages=");
    dbg64_dec((uint64_t)p64_count_pages64(p));
    dbg64_nl();
    dbg64_line_end64();
    task_set_current_mm64(0, 0);                         // 恢复内核地址空间（后面回到任务 0 的内核流程）
    proc64_switch_to_kernel64();
    // 2) 用户帧（ring3 入口）：与 usermode64 的构造口径一致（cs=0x2B / ss=0x23 / IF=1）
    //    ★ 顺序有讲究：任务一旦建好（state=READY）就可能被调度器立刻跑起来 ——
    //      它在 proc64_task_entry64 里第一件事就是读 p->frame，所以帧必须**先装好再挂牌**。
    //      （这里踩过：先 task_create64 再写 frame，任务在下一个 PIT tick 跑起来时 frame 还是 0，
    //       进 ring3 直接失败、进程以 255 退出 —— 症状就是"init 秒退"。）
    static pt_regs64 s_frames[PROC64_MAX];
    const int idx = (int)(p - &g_procs[0]);
    p64_zero(&s_frames[idx], PR64_SIZE);
    s_frames[idx].gs = SEL64_UDATA; s_frames[idx].fs = SEL64_UDATA;
    s_frames[idx].es = SEL64_UDATA; s_frames[idx].ds = SEL64_UDATA;
    s_frames[idx].rip    = entry;
    s_frames[idx].cs     = SEL64_UCODE;
    s_frames[idx].rflags = 0x202;
    s_frames[idx].rsp    = rsp;
    s_frames[idx].ss     = SEL64_UDATA;
    p->frame = (uint64_t)(uintptr_t)&s_frames[idx];
    p->entry = entry;
    p64_strcpy_n(p->exe, path, PROC64_PATH_MAX);

    // 3) 任务：入口 = proc64_task_entry64（它会进 ring3 并等退出）
    // ★ 竞态修复（A5 前置验收实测到，见本文件顶部第 4 条）：**create + bind 必须在关中断的
    //   窗口里完成**。任务一旦进 READY 就可能被 PIT（250Hz）抢占先跑起来，那时 TCB 里的 proc
    //   指针还是 0 —— 它自己的系统调用就会看到"没有进程上下文"（实测症状：同一份内核里
    //   `[FB64] map pid=-1`、`[SHM64] create FAILED reason=no-process-context`，约 1/3 的启动
    //   命中一次；窗口只有几十条指令宽）。关中断把这段变成原子的，代价只是一次 16KiB 栈初始化的时间。
    const uint64_t if0 = p64_irq_save64();
    const int tid = task_create64(p->name, proc64_task_entry64, p);
    if (tid >= 0) {
        p->task_id = (uint32_t)tid;
        task_bind_proc64((uint32_t)tid, p, p->cr3, p->fs_base);
    }
    p64_irq_restore64(if0);
    if (tid < 0) {
        p64_log2("[PROC64] start FAILED reason=task path=", path);
        return -1;
    }
    return 0;
}
// 老入口：argv = { path }（行为与引入 argv 版之前逐字节一致 —— 现有演示都走这条）
int proc64_start_elf64(int pid, const char* path) {
    const char* argv[2] = { path, nullptr };
    return proc64_start_elf64_argv64(pid, path, argv, 1u);
}

// ==================== fork ====================
// 整页物理复制（**不做 COW**，取舍见 proc64.h 第 5 条）。
// 复制顺序：先按父的 PD/PT 结构在子里建出同样的结构，叶子逐页"分配新页 + memcpy 4KB"，
// 权限位（含 NX）原样照抄。返回 0 = 成功（*out_pages = 复制的页数）。
// ★ v0.12.20：失败原因码（0 = 成功）。见 proc64_fork64 里的 why= 打点。
static int g_p64_fork_why64 = 0;
static int p64_copy_user_area64(const Proc64* src, Proc64* dst, uint32_t* out_pages) {
    uint32_t n = 0;
    if (out_pages) *out_pages = 0;
    const uint64_t* spdpt = p64_phys64(src->pdpt_phys);
    const uint64_t e3 = spdpt[4];
    if (!(e3 & PTE_PRESENT_64)) return 0;                       // 父进程没有用户页：空拷贝
    if (e3 & 0x80ULL) { g_p64_fork_why64 = 1; return -1; }
    const uint64_t* spd = p64_phys64(p64_page64(e3));
    uint64_t* dpdpt = p64_phys64(dst->pdpt_phys);
    uint64_t* dpd = nullptr;

    for (int i2 = 0; i2 < 512; i2++) {
        const uint64_t e2 = spd[i2];
        if (!(e2 & PTE_PRESENT_64)) continue;
        if (e2 & 0x80ULL) { g_p64_fork_why64 = 2; return -1; }  // 2MB 大页：不支持（不该出现）
        const uint64_t* spt = p64_phys64(p64_page64(e2));
        uint64_t* dpt = nullptr;
        for (int i1 = 0; i1 < 512; i1++) {
            const uint64_t e1 = spt[i1];
            if (!(e1 & PTE_PRESENT_64)) continue;
            // ★ A5 前置：shm 映射窗**不复制**（子进程拿一份"空的窗外"是刻意的）：
            //   shm 的页帧属于对象而不是父进程，复制它们就等于把"共享"退化成"各一份私有拷贝"；
            //   子进程用 fork 继承到的**句柄**自己 shm_map 同一批页帧（这才是 Wayland 的 buffer 语义）。
            // ★ 本批：设备 BAR 映射窗也**不复制**（复制 MMIO 没有意义：设备是同一个，子进程要用
            //   就自己 pci_map_bar 一次；而且 PhysPage 复制会去读设备寄存器）。
            {
                const uint64_t va = USER64_CODE_VA64 + ((uint64_t)i2 << 21) + ((uint64_t)i1 << 12);
                if (shm64_in_window64(va) || dev64_in_window64(va)) continue;
            }
            if (n >= PROC64_FORK_MAX_PAGES) {
                g_p64_fork_why64 = 3;
                if (out_pages) *out_pages = n;
                return -1;                                      // 超上限：调用方回滚
            }
            void* np = page_alloc_64();
            if (!np) { g_p64_fork_why64 = 4; if (out_pages) *out_pages = n; return -1; }
            p64_memcpy(np, (const void*)(uintptr_t)p64_page64(e1), PAGE_SIZE_64);
            if (!dpd) {                                         // 需要时才分配里的 PD 页
                void* npd = page_alloc_64();
                if (!npd) { page_free_64(np); g_p64_fork_why64 = 4; if (out_pages) *out_pages = n; return -1; }
                p64_zero(npd, PAGE_SIZE_64);
                dpd = p64_phys64((uint64_t)(uintptr_t)npd);
                dpdpt[4] = (uint64_t)(uintptr_t)npd | (e3 & 0xFFFULL);
            }
            if (!dpt) {
                void* npt = page_alloc_64();
                if (!npt) { page_free_64(np); g_p64_fork_why64 = 4; if (out_pages) *out_pages = n; return -1; }
                p64_zero(npt, PAGE_SIZE_64);
                dpt = p64_phys64((uint64_t)(uintptr_t)npt);
                dpd[i2] = (uint64_t)(uintptr_t)npt | (e2 & 0xFFFULL);
            }
            dpt[i1] = ((uint64_t)(uintptr_t)np) | (e1 & (0xFFFULL | PTE_NX_64));
            n++;
        }
    }
    if (out_pages) *out_pages = n;
    return 0;
}

int64_t proc64_fork64(pt_regs64* r) {
    if (!g_isolate64) { p64_shared_note64(); return -P64_ENOSYS; }
    Proc64* par = p64_current64();
    if (!par) return -P64_ENOSYS;                       // 内核线程不能 fork
    if (!r || r->cs != SEL64_UCODE || r->ss != SEL64_UDATA) return -P64_EINVAL;
    if (par->state == PROC64_EXITED) return -P64_ESRCH;

    const int cpid = proc64_create64(par->name, (int)par->pid);
    if (cpid < 0) return -P64_ENOMEM;
    Proc64* c = p64_find64(cpid);
    if (!c) return -P64_ENOMEM;

    // ★ 批次 D：继承父进程整张 fd 表（逐槽共享同一个 OpenFile64 -> 父子共享偏移/pipe 端）。
    //   放在复制用户区之前：失败了才轮到 p64_exit64 去回收（它会 close_all 这张表）。
    const uint32_t fds = fd64_table_used64(par->fdtab);
    if (fd64_table_clone64(c->fdtab, par->fdtab) != 0) {
        p64_exit64(c, 1, 0);
        proc64_destroy64(cpid);
        return -P64_ENOMEM;
    }
    // ★ A5 前置：shm 句柄继承（逐个对象引用 +1；页帧不复制 —— 父子看的是同一块内存）。
    //   放在复制用户区之前，与 fd 表同一条理由：失败路径由 p64_exit64 统一回收。
    shm64_clone_handles64(c, par);

    uint32_t pages = 0;
    g_p64_fork_why64 = 0;
    if (p64_copy_user_area64(par, c, &pages) != 0) {
        p64_exit64(c, 1, 0);                            // 复用退出路径把半成品清干净
        proc64_destroy64(cpid);
        /* ★ v0.12.20：失败原因**必须可分辨**。旧行只说 copy-or-limit，实测一个 fork 失败
         *   卡了两轮：分不清是"超 256 页上限"还是"页池分配失败"（vpm lockprobe 实测）。
         *   why：1 = PDPT 是 1GB 大页 / 2 = 出现 2MB 大页 / 3 = 超 PROC64_FORK_MAX_PAGES
         *        / 4 = page_alloc_64() 拿不到页（页池紧张） */
        dbg64_line_begin64();
        dbg64_str("[PROC64] fork FAILED reason=copy-or-limit why=");
        dbg64_dec((uint64_t)g_p64_fork_why64);
        dbg64_str(" pages=");
        dbg64_dec((uint64_t)pages);
        dbg64_str(" max=");
        dbg64_dec((uint64_t)PROC64_FORK_MAX_PAGES);
        dbg64_str(" parent-name=");
        dbg64_str(par->name);
        dbg64_nl();
        dbg64_line_end64();
        return -P64_ENOMEM;
    }

    // 内存记账继承：brk 区间与 mmap 游标（地址空间是复制来的，所以两者必须一致）
    c->brk_start = par->brk_start;
    c->brk_end   = par->brk_end;
    c->brk_limit = par->brk_limit;
    c->mmap_next = par->mmap_next;
    // ★ A4-5：信号状态与进程组一起继承（handler/mask 继承 = POSIX；未决位**不**继承；pgid 继承）。
    (void)sig64_state_copy64(&c->sig, &par->sig);
    c->pgid      = par->pgid;
    c->fs_base   = par->fs_base;                        // TLS 基址继承（切换时装载）
    c->gs_base   = par->gs_base;                        // ★ v0.9.45（W2）：TEB 基址继承
    p64_strcpy_n(c->cwd, par->cwd[0] ? par->cwd : "/", PROC64_CWD_MAX);   // ★ A4-2a：cwd 继承
    c->fs_base   = par->fs_base;                        // TLS 基址继承（切换时装载）

    // ★ 子进程的用户现场 = 父进程这一次系统调用的帧，只把 rax 改成 0。
    //   为什么这样最稳：帧里已经有"下一条用户指令（rip）/用户 rsp/rflags/全部 GPR"，
    //   而 task_switch_iret64 弹的就是同一份 0xD0 布局 —— 于是"父子从同一点继续、返回值不同"
    //   这条 fork 语义是**帧级的直接对应**，不需要任何手工拼装（这也是最容易出错的一步）。
    static pt_regs64 s_cframes[PROC64_MAX];
    const int cidx = (int)(c - &g_procs[0]);
    s_cframes[cidx] = *r;
    s_cframes[cidx].rax = 0;                            // 子进程 fork 返回 0
    s_cframes[cidx].int_no = 0;
    s_cframes[cidx].err_code = 0;
    s_cframes[cidx].gs = SEL64_UDATA; s_cframes[cidx].fs = SEL64_UDATA;
    s_cframes[cidx].es = SEL64_UDATA; s_cframes[cidx].ds = SEL64_UDATA;
    c->frame = (uint64_t)(uintptr_t)&s_cframes[cidx];
    c->entry = s_cframes[cidx].rip;

    // ★ 竞态修复（与 proc64_start_elf64 同一处道理）：create + bind 关中断原子完成 ——
    //   否则子任务可能在 task_bind_proc64 之前就被 PIT 抢占先跑，它第一件事就是回 ring3 继续
    //   父进程的现场，而 TCB 里还没有 proc 指针 -> 它之后的系统调用全都看到"没有进程上下文"。
    const uint64_t if0 = p64_irq_save64();
    const int tid = task_create64(c->name, proc64_task_entry64, c);
    if (tid >= 0) {
        c->task_id = (uint32_t)tid;
        task_bind_proc64((uint32_t)tid, c, c->cr3, c->fs_base);
    }
    p64_irq_restore64(if0);
    if (tid < 0) {
        p64_exit64(c, 1, 0);
        proc64_destroy64(cpid);
        p64_log2("[PROC64] fork FAILED reason=task parent-name=", par->name);
        return -P64_ENOMEM;
    }

    dbg64_line_begin64();
    dbg64_str("[PROC64] fork parent=");
    dbg64_dec((uint64_t)par->pid);
    dbg64_str(" child=");
    dbg64_dec((uint64_t)c->pid);
    dbg64_str(" cr3=");
    dbg64_hex64(c->cr3);
    dbg64_str(" pages=");
    dbg64_dec((uint64_t)pages);
    dbg64_str(" fds=");
    dbg64_dec((uint64_t)fds);
    dbg64_str(" fds_shared=1");
    dbg64_nl();
    dbg64_line_end64();
    return (int64_t)c->pid;
}

// ==================== execve ====================
// ★ A4-2a：**装载前预检**（不改任何状态）—— 目标必须能打开、不是目录、且是 ELF64 头。
//   为什么需要它（这就是本批修的 #PF 缺陷的根因）：老实现是"先释放旧映像、再装载"，
//   装载失败时进程已没有映像、却还要回 ring3 取指（rax = -ENOENT）-> 用户页不存在 -> #PF -> PANIC。
//   有了预检，"文件不存在 / 不是 ELF"这类**最常见的失败**会保留旧映像继续跑（Linux 语义：
//   execve 返回 -errno，调用者接着执行）；预检之后的失败（内存不足/段越界）走"干净退出"。
// 返回 0 = 可以进入装载；否则返回 -errno（-ENOENT / -EINVAL）。
static int p64_exec_precheck64(const char* path) {
    const int fd = fd64_open64(path, FD64_O_RDONLY);
    if (fd == -FD64_EISDIR) return -P64_EINVAL;              // 目录：不是可执行映像
    if (fd < 0) return -P64_ENOENT;                          // 不存在 / 打不开：**原样保留旧映像**
    int rc = 0;
    uint32_t ty = 0, sz = 0;
    uint8_t head[8];
    if (fd64_stat64(fd, &ty, &sz) != 0 || ty == VFS64_TYPE_DIR) rc = -P64_EINVAL;
    else {
        const int n = fd64_read64(fd, head, (int)sizeof(head));
        if (n < 4 || !elf64_is_elf64(head, (uint32_t)n)) rc = -P64_EINVAL;
    }
    (void)fd64_close64(fd);
    return rc;
}
int64_t proc64_execve64(pt_regs64* r, const char* path, const char* const* argv, uint32_t argc) {
    if (!g_isolate64) { p64_shared_note64(); return -P64_ENOSYS; }
    Proc64* p = p64_current64();
    if (!p) return -P64_ENOSYS;
    if (!r || r->cs != SEL64_UCODE || r->ss != SEL64_UDATA) return -P64_EINVAL;
    if (!path || path[0] != '/') return -P64_EINVAL;

    // 0) ★ A4-2a：预检失败 = **执行失败但不是致命错误**：用户区、页表、帧一个字节都没动，
    //    进程继续跑它原来的映像（这正是 Linux execve 失败的行为）。
    {
        const int prc = p64_exec_precheck64(path);
        if (prc != 0) {
            dbg64_line_begin64();
            dbg64_str("[PROC64] execve FAILED path=");
            dbg64_str(path);
            dbg64_str(" pid=");
            dbg64_dec((uint64_t)p->pid);
            dbg64_str(" rc=");
            dbg64_dec((uint64_t)(prc < 0 ? -prc : prc));
            dbg64_str(" reason=precheck old_image_kept=1");
            dbg64_nl();
            dbg64_line_end64();
            return prc;
        }
    }
    // 1) 释放旧映像（整个用户区 + 页表页）。到这一步已经过预检；若装载仍失败（内存不足/段越界），
    //    进程不能回 ring3（映像已经没了）—— 按退出码 127 **干净退出**（见下），绝不再回旧 RIP。
    const uint32_t old_pages = p64_count_pages64(p);
    p64_release_area64(p);
    elf64_forget64();
    // ★ 批次 D：execve **默认保留**所有 fd（Linux 语义；本内核没有实现 O_CLOEXEC，如实注明）
    const uint32_t fds_kept = fd64_table_used64(p->fdtab);
    // ★ A5 前置：execve **默认关闭**所有 shm 句柄（换映像 = 换一套地址空间语义，
    //   旧句柄不该继续跟着新程序跑）。页帧由对象表在引用归零时回收。
    shm64_drop_all64(p);
    dev64_drop_all64(p);                 // ★ 本批：execve 换映像 -> 旧地址空间语义作废，记账一起清

    uint64_t entry = 0, rsp = 0;
    if (elf64_load_for_exec64(path, argv, argc, &entry, &rsp) != 0) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] execve FAILED path=");
        dbg64_str(path);
        dbg64_str(" pid=");
        dbg64_dec((uint64_t)p->pid);
        dbg64_str(" reason=load -> clean exit code=127 (never returns to ring3)");
        dbg64_nl();
        dbg64_line_end64();
        p64_exit64(p, 127, 0);                              // 记账：僵尸 + 退出码 127
        task_exit64();                                      // ★ 不返回：绝不再回已释放的 ring3 映像
        return -P64_ENOENT;                                 // 到不了（task_exit64 不返回）
    }

    // 2) 内存记账重置（新映像：brk 从零开始、mmap 游标回起点）
    p->brk_start = p->brk_end = p->brk_limit = 0;
    p->mmap_next = 0;
    p->entry     = entry;
    p64_strcpy_n(p->exe, path, PROC64_PATH_MAX);
    // ★ A4-5：execve 的信号语义（POSIX）：**被捕获的 handler 复位成 SIG_DFL**、SIG_IGN 保留、
    //   屏蔽字保留、未决位清 0。为什么必须做：新映像里那个 handler 地址多半已经不存在了，
    //   留着它等于埋一个"跳进垃圾地址"的雷（Linux 也是这么定的）。
    {
        for (int i = 1; i < SIG64_NSIG; i++) {
            if (p->sig.handler[i] > SIG64_IGN64) {
                p->sig.handler[i] = SIG64_DFL64;
                p->sig.flags[i] = 0;
                p->sig.restorer[i] = 0;
                p->sig.act_mask[i] = 0;
            }
        }
        p->sig.pending = 0;
    }

    // 3) 改这一帧：syscall 出口直接回到用户态的**新入口**。
    //    syscall 指令路径的出口汇编取 0xA8(rip)->rcx、0xB8(rflags)->r11、0xC0(rsp)->rsp，
    //    所以这三个槽都要写；GPR 清 0（execve 后旧程序的寄存器状态没有意义，Linux 同样清）。
    r->rip    = entry;
    r->rsp    = rsp;
    r->rflags = 0x202;                                  // IF=1（回到 ring3 后能被 PIT 抢占）
    r->rax    = 0;
    r->rdi = 0; r->rsi = 0; r->rdx = 0; r->rcx = 0; r->rbx = 0; r->rbp = 0;
    r->r8 = 0; r->r9 = 0; r->r10 = 0; r->r11 = 0; r->r12 = 0; r->r13 = 0; r->r14 = 0; r->r15 = 0;
    r->int_no = SYSCALL64_INSM_FRAME_MARK64;            // 保持本帧来自哪条入口（打点/分流用）

    dbg64_line_begin64();
    dbg64_str("[PROC64] execve path=");
    dbg64_str(path);
    dbg64_str(" pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" entry=");
    dbg64_hex64(entry);
    dbg64_str(" rsp=");
    dbg64_hex64(rsp);
    dbg64_str(" argc=");
    dbg64_dec((uint64_t)argc);
    dbg64_str(" old_pages=");
    dbg64_dec((uint64_t)old_pages);
    dbg64_str(" fds_kept=");
    dbg64_dec((uint64_t)fds_kept);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== wait4 ====================
// 为什么用"task_sleep64 轮询"而不是等待队列：
//   本内核的调度器没有"阻塞/唤醒"原语（只有 SLEEP = 睡到某个 tick），也没有等待队列对象；
//   要加一套"进程挂到子进程的 wait queue 上、子退出时唤醒"需要改调度器与回收路径
//   （那条路径刚修过一个回收竞态，见 task64.cpp），而父进程等待子进程在演示场景里只有
//   几十毫秒 —— 用 2ms 粒度轮询 + 有界超时（PROC64_WAIT_TIMEOUT_SEC）在代价与正确性上更划算。
//   轮询期间父进程在睡眠，CPU 交给子进程，语义上就是"阻塞等待"。
int64_t proc64_wait4(int pid, int* status_out, uint32_t options) {
    Proc64* par = p64_current64();
    const int ppid = par ? (int)par->pid : -1;
    int target = -1;
    if (pid > 0) {
        Proc64* c = p64_find64(pid);
        if (!c) return -P64_ECHILD;
        target = pid;
    } else {
        // -1 / 0：任一子进程（0 在 Linux 里是"同进程组"，本内核没有进程组 -> 等同 -1）
        for (int i = 0; i < PROC64_MAX; i++) {
            Proc64* c = &g_procs[i];
            if (c->state == PROC64_FREE) continue;
            if (ppid >= 0 && c->ppid == ppid) { target = (int)c->pid; break; }
        }
        if (target < 0) return -P64_ECHILD;
    }
    Proc64* c = p64_find64(target);
    if (!c) return -P64_ECHILD;
    if ((int)c->ppid != ppid && par) return -P64_ECHILD;    // 只允许等自己的子进程

    if (c->state != PROC64_EXITED) {
        if (options & 1u) return 0;                        // WNOHANG
        // ★ v0.7.7（真缺陷 / Linux 兼容）：**阻塞式 wait4 不能有固定超时**。
        //   原来 5 秒就返回 -EAGAIN（PROC64_WAIT_TIMEOUT_SEC），于是任何"子进程跑超过 5 秒"
        //   的正常用法都会失败：实测 `dpkg -i` 解 data.tar 就撞上——
        //     [PROC64] wait4 TIMEOUT pid=31 (child not exited) -> dpkg 判"解 data 失败"
        //     （7 秒后 [PROC64] exit pid=31 code=0，其实它成功了）。
        //   真正的 Linux wait4 根本没有超时；这里去掉上限，但超过 5 秒仍打**一行证据**
        //   （慢等待要看得见，但不当错误）。循环里父进程仍是 SLEEP + 2ms 轮询，
        //   CPU 交给子进程，GUI 帧循环与看门狗不受影响。
        const uint64_t t0 = g_ticks64;
        int longwait_logged = 0;
        while (c->state != PROC64_EXITED) {
            if (!longwait_logged &&
                (g_ticks64 - t0) > (uint64_t)PIT_HZ_64 * (uint64_t)PROC64_WAIT_TIMEOUT_SEC) {
                longwait_logged = 1;
                p64_log31("[PROC64] wait4 long-wait pid=", (uint64_t)target,
                          " (>5s; Linux blocks until exit)");
            }
            if (par) par->state = PROC64_SLEEP;
            task_sleep_ms64(2);
            if (par) par->state = PROC64_RUNNING;
        }
    }
    const uint32_t code = c->exit_code;
    const int status = (int)((code & 0xFFu) << 8);
    if (status_out) *status_out = status;
    const int rpid = (int)c->pid;
    dbg64_line_begin64();
    dbg64_str("[PROC64] wait4 pid=");
    dbg64_dec((uint64_t)rpid);
    dbg64_str(" status=");
    dbg64_dec((uint64_t)status);
    dbg64_str(" raw_code=");
    dbg64_dec((uint64_t)code);
    if (c->term_sig) { dbg64_str(" by_sig="); dbg64_dec((uint64_t)c->term_sig); }
    dbg64_nl();
    dbg64_line_end64();

    proc64_destroy64(rpid);                                // 收尸（Linux: wait4 之后子进程记录消失）
    return (int64_t)rpid;
}

// ==================== kill（★ A4-5：转 sig64 的真投递）====================
// 语义（单个进程 / 进程组 / 全部）与投递决策都在 sig64.cpp 的 sig64_sys_kill64 里；
// 这里只保留"入口 + 隔离模式护栏"（共享地址空间模式下没有进程上下文，如实 -ENOSYS）。
// ★ 行为变化（A4-5）：**允许自杀**（kill(getpid(), sig)）—— 投递点就在本系统调用返回用户态
//   之前（syscall64 出口的 sig64_deliver64）；有 handler 就进 handler，没有就按默认动作终止。
int64_t proc64_kill64(int pid, int sig) {
    if (!g_isolate64) { p64_shared_note64(); return -P64_ENOSYS; }
    // ★ 保留旧的 `[PROC64] kill pid=<n> sig=<n>` 一行（**打点兼容**）：旧实现打的就是它，
    //   既有验收脚本（tests/proc64_test.py：`[PROC64] kill pid=.. sig=15`）按它 grep；
    //   这一行现在依然是真的（信号确实发给了这个 pid）—— 后面的 [SIG64] send/default action 是新增证据。
    if (pid > 0) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] kill pid=");
        dbg64_dec((uint64_t)(uint32_t)pid);
        dbg64_str(" sig=");
        dbg64_dec((uint64_t)(uint32_t)(sig > 0 ? sig : 0));
        // ★ W3 第三批：钉死"谁在杀我" —— 这条打点过去只有 pid/sig，导致 peload 那条
        //   ~16 s 的 SIGKILL（退出码 137、没有 close 行）查了几轮都指不出调用者。
        //   caller = 直接调用点的返回地址；用 kernel ELF 的符号表一查就能指名函数。
        dbg64_str(" caller=");
        dbg64_hex64((uint64_t)(uintptr_t)__builtin_return_address(0));
        dbg64_nl();
        dbg64_line_end64();
    }
    return sig64_sys_kill64(pid, sig);
}
// ==================== 每进程内存管理 ====================
uint64_t proc64_brk64(uint64_t addr) {
    Proc64* p = p64_current64();
    if (!p) return 0;
    if (p->brk_start == 0) {
        // 首次：把整块 64KiB 可写区映射出来（与既有的全局实现同口径，便于回归对照）
        for (uint64_t a = USER64_BRK_VA64; a < USER64_BRK_VA64 + USER64_BRK_BYTES64; a += PAGE_SIZE_64) {
            uint64_t phys = 0;
            if (!user64_map_page64(a, PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64, 1, &phys)) return 0;
        }
        user64_paging_sync64();
        p->brk_start = USER64_BRK_VA64;
        p->brk_end   = USER64_BRK_VA64;
        p->brk_limit = USER64_BRK_VA64 + USER64_BRK_BYTES64;
    }
    if (addr == 0) return p->brk_end;
    if (addr < p->brk_start || addr > p->brk_limit) return p->brk_end;   // 失败：返回旧 brk（Linux 同）
    p->brk_end = addr;
    return addr;
}

// ★ 本批：与 syscall64 的 lx64_mmap64 同语义（匿名 + **文件映射** + MAP_FIXED/NOREPLACE + 首适配），
//   只是分配起点用**每进程**的 p->mmap_next，并且明确拒绝压到 DEV/SHM 映射窗上。
//   prot 的处理同一条口径：先 P|W|U 写内容，最后按 prot 收紧（CR0.WP=1 时 ring0 写不了只读页）。
int64_t proc64_mmap64(uint64_t len, uint64_t flags, uint64_t addr, uint64_t prot, int fd, uint64_t off) {
    Proc64* p = p64_current64();
    if (!p) return -P64_ENOSYS;
    if (len == 0) return -P64_EINVAL;
    if (len > USER64_WINDOW_BYTES64) return -P64_ENOMEM;
    const uint64_t n = p64_align_up64(len);
    const bool anon = (flags & 0x20u) != 0 || fd < 0;   // ★ fd<0 也算匿名（Linux 同）
    const bool fixed = (flags & 0x10u) != 0;
    const bool noreplace = (flags & 0x100000u) != 0;
    if (!anon && fd >= 0) {
        if (flags & 0x1u) return -P64_EINVAL;                 // MAP_SHARED 文件映射：不支持写回
    } else if (!anon) {
        return -P64_EINVAL;
    }

    uint64_t va = 0;
    if (fixed) {
        va = p64_page64(addr);
        if (va < USER64_MMAP_VA64) return -P64_ENOMEM;
    } else {
        const uint64_t hint = p64_page64(addr);
        if (hint >= USER64_MMAP_VA64 && user64_find_free64(hint, n) == hint) va = hint;
        else va = user64_find_free64(p->mmap_next ? p->mmap_next : USER64_MMAP_VA64, n);
        if (va == 0) return -P64_ENOMEM;
    }
    if (n > (USER64_CODE_VA64 + USER64_WINDOW_BYTES64) - va) return -P64_ENOMEM;
    // ★ A5 前置：mmap 不许落进 shm 映射窗（那一段的页帧属于 shm 对象，被 mmap 覆盖会
    //   变成"进程自己的页"，退出时就会被 page_free —— 把共享页还回页池）。
    if (va + n > SHM64_WINDOW_VA64 && va < SHM64_WINDOW_VA64 + SHM64_WINDOW_BYTES64) return -P64_ENOMEM;
    // ★ 本批：设备 BAR 映射窗同理；DEV/SHM 窗以上的窗口顶区一律不分配。
    if (va + n > DEV64_WINDOW_VA64 && va < DEV64_WINDOW_VA64 + DEV64_WINDOW_BYTES64) return -P64_ENOMEM;
    if (va + n > USER64_LOADER_BIG_TOP_VA64) return -P64_ENOMEM;

    // MAP_FIXED：先丢弃旧内容（Linux 语义）；NOREPLACE：占用就 -EEXIST（给 ld.so 重试用）
    if (fixed) {
        for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) {
            if (user64_page_is_user_ok64(a)) {
                if (noreplace) return -P64_EEXIST;
                const uint64_t ph = user64_unmap_page64(a);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
        }
        user64_paging_sync64();
    }
    for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) {
        uint64_t phys = 0;
        if (!user64_map_page64(a, PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64, 1, &phys)) {
            // 回滚已经映射的页（每进程的映射表要能"可回收"，不能泄漏）
            for (uint64_t b = va; b < a; b += PAGE_SIZE_64) {
                const uint64_t ph = user64_unmap_page64(b);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
            user64_paging_sync64();
            return -P64_ENOMEM;
        }
    }
    user64_paging_sync64();

    // 文件映射：按页从盘上读进来（MAP_PRIVATE 的读副本；末尾不足的页按 0 补齐）
    if (!anon && fd >= 0) {
        int vol = -1;
        char path[FD64_PATH_MAX];
        if (fd64_where64(fd, &vol, path, (int)sizeof(path)) != 0) {
            for (uint64_t b = va; b < va + n; b += PAGE_SIZE_64) {
                const uint64_t ph = user64_unmap_page64(b);
                if (ph) page_free_64((void*)(uintptr_t)ph);
            }
            user64_paging_sync64();
            return -P64_EBADF;
        }
        for (uint64_t k = 0; k < n; k += PAGE_SIZE_64) {
            uint32_t got = 0;
            uint8_t* dstp = (uint8_t*)(uintptr_t)(va + k);
            if (fs64_read_range64(vol, path, (uint32_t)(off + k), dstp, (uint32_t)PAGE_SIZE_64, &got) != 0) got = 0;
            for (uint32_t b = got; b < PAGE_SIZE_64; b++) dstp[b] = 0;
            if (got < PAGE_SIZE_64) break;
        }
    }

    // prot 落地（★ 与 syscall64 的 lx64_mmap_apply_prot64 同一口径：只把 PROT_EXEC 真落地，
    //   PROT_WRITE 不强制 —— 本内核的 mmap 历来给可写页，自有 ldvimtu 依赖这条）。
    {
        const uint64_t f = PTE_USER_64 | PTE_WRITE_64
                         | ((prot & 4u) ? 0u : PTE_NX_64);
        for (uint64_t a = va; a < va + n; a += PAGE_SIZE_64) user64_remap_flags64(a, f);
        user64_paging_sync64();
    }
    if (va + n > p->mmap_next) p->mmap_next = va + n;
    return (int64_t)va;
}
int64_t proc64_munmap64(uint64_t addr, uint64_t len) {
    if (len == 0) return 0;
    const uint64_t n = p64_align_up64(len);
    if (addr < USER64_CODE_VA64 || addr > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) return -P64_EINVAL;
    if (n > (USER64_CODE_VA64 + USER64_WINDOW_BYTES64) - addr) return -P64_EINVAL;
    // ★ 本批：设备映射窗**不许 munmap**（返回 -EINVAL，与"未映射"同一条口径）：
    //   那一段的"物理页"是设备 MMIO 地址，page_free_64 会把设备地址插进页池链表 = 页池损坏。
    if (addr + n > DEV64_WINDOW_VA64 && addr < DEV64_WINDOW_VA64 + DEV64_WINDOW_BYTES64) return -P64_EINVAL;
    for (uint64_t a = addr; a < addr + n; a += PAGE_SIZE_64) {
        const uint64_t phys = user64_unmap_page64(a);
        if (!phys) return -P64_EINVAL;                                   // 未映射：Linux 也返回 -EINVAL
        page_free_64((void*)(uintptr_t)phys);
    }
    user64_paging_sync64();
    return 0;
}

int64_t proc64_mprotect64(uint64_t addr, uint64_t len, uint64_t prot) {
    if (len == 0) return 0;
    const uint64_t n = p64_align_up64(len);
    if (addr < USER64_CODE_VA64 || addr > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) return -P64_EINVAL;
    if (n > (USER64_CODE_VA64 + USER64_WINDOW_BYTES64) - addr) return -P64_EINVAL;
    const uint64_t f = PTE_USER_64
                     | ((prot & 2u) ? PTE_WRITE_64 : 0u)
                     | ((prot & 4u) ? 0u : PTE_NX_64);
    for (uint64_t a = addr; a < addr + n; a += PAGE_SIZE_64) {
        if (!user64_remap_flags64(a, f)) return -P64_EINVAL;
    }
    user64_paging_sync64();
    return 0;
}

// ==================== FS 基址（TLS）====================
int64_t proc64_set_fs_base64(uint64_t v) {
    Proc64* p = p64_current64();
    if (!p) return -P64_EINVAL;
    if (v != 0 && !p64_canonical64(v)) return -P64_EINVAL;              // 非规范地址：wrmsr 会 #GP
    p->fs_base = v;
    task_update_mm64(task_current_id_64(), 0, v);                       // 记账更新（CR3 不变）
    task64_load_fs_base64(v);                                           // ★ 立刻写 MSR（本任务正在跑）
    return 0;
}
uint64_t proc64_get_fs_base64() {
    Proc64* p = p64_current64();
    return p ? p->fs_base : 0;
}

// ★ v0.9.45（W2）：IA32_GS_BASE。与上面 fs_base 完全同构 —— 进程记账 + 当前任务 + MSR
//   三处一起更新（proc64_set 会同时改 task 的 mm_gs_base，任务切换时 task_apply_ctx64
//   会重新装载，所以切走再切回来不会丢）。非规范地址返回 -EINVAL（wrmsr 会 #GP）。
int64_t proc64_set_gs_base64(uint64_t v) {
    Proc64* p = p64_current64();
    if (!p) return -P64_EINVAL;
    if (v != 0 && !p64_canonical64(v)) return -P64_EINVAL;
    p->gs_base = v;
    task_update_gs64(task_current_id_64(), v);
    task64_load_gs_base64(v);
    return 0;
}
uint64_t proc64_get_gs_base64() {
    Proc64* p = p64_current64();
    return p ? p->gs_base : 0;
}

// ==================== ★ A4-5：信号（真投递）====================
// 语义/帧布局/打点**全部在 kernel/sig64.h**；这里只提供"进程表视角"的访问器：
//   * sig64.cpp 用弱引用它们（安装介质内核不链 proc64.cpp -> 那时它们是 0，sig64 如实降级）；
//   * 谁杀谁、进程组怎么解析，见 sig64.cpp 的 sig64_sys_kill64。
Sig64State64* proc64_sig_state_of64(int pid) {
    Proc64* p = p64_find64(pid);
    if (!p) return nullptr;
    if (p->state == PROC64_FREE || p->state == PROC64_EXITED) return nullptr;
    return &p->sig;
}
Sig64State64* proc64_sig_state_current64() {
    Proc64* p = p64_current64();
    if (!p) return nullptr;
    if (p->state == PROC64_FREE || p->state == PROC64_EXITED) return nullptr;
    return &p->sig;
}
int proc64_pgid_of64(int pid) {
    Proc64* p = p64_find64(pid);
    return p ? (int)p->pgid : -1;
}
int proc64_proc_pid_at64(int idx) {
    Proc64* p = p64_slot64(idx);
    if (!p || p->state == PROC64_FREE) return -1;
    return (int)p->pid;
}
// 杀**别的**进程：走既有"打死 + 立刻收尸"路径（task_kill64 -> DEAD/待回收；p64_exit64 置 EXITED）。
// 为什么能立刻做：单核 + 我们正在跑，目标任务此刻一定不在运行；它的非全局 TLB 项在切 CR3 时
// 已经被刷掉。返回 1 = 已终止。**当前进程**不能走这条路（见下面那个）。
int proc64_sig_die_other64(int pid, uint32_t code, int sig) {
    Proc64* t = p64_find64(pid);
    if (!t) return 0;
    Proc64* cur = p64_current64();
    if (cur && cur->pid == (int32_t)pid) return 0;
    dbg64_line_begin64();
    dbg64_str("[PROC64] kill pid=");
    dbg64_dec((uint64_t)t->pid);
    dbg64_str(" sig=");
    dbg64_dec((uint64_t)sig);
    dbg64_str(" task_id=");
    dbg64_dec((uint64_t)t->task_id);
    dbg64_nl();
    dbg64_line_end64();
    // ★ 本批：一个进程可能有多个线程 —— 只杀 t->task_id 会把兄弟线程留在**即将被释放的地址空间**
    //   上继续跑（立刻 #PF），所以按 proc 指针杀全部（与 proc64_destroy64 同一条口径）。
    // ★ 这里必须用**强杀**：下一行 p64_exit64 立刻释放 PML4/PDPT/用户页。协作式的 kill_req
    //   会让被杀任务还能被调度 -> 装载已释放的 CR3。代价 = 每条任务泄漏 32 KiB 内核栈
    //   （kill_forced=1，回收路径不 kfree），换"绝不恢复已释放的栈/页表"。
    (void)task64_kill_proc_force64(t, 0);
    p64_exit64(t, code, (uint32_t)sig);
    return 1;
}
// 杀**当前**进程（默认动作 / 用户态异常）：把我的"死因"记进进程，然后**改写当前帧**让它回到
// 内核蹦床（user64_exit_to_kernel64）—— 那是 ring3 回 ring0 的唯一正规出口：
//   proc64_task_entry64 里的 user64_enter_frame64 会返回，接着 p64_exit64(p, 128+sig, death_sig)，
//   退出码与 term_sig 都如实落到 wait4 能看到的地方（status = ((128+sig)&0xFF)<<8）。
// r == nullptr（拿不到帧）时不能改写：返回 0，由调用方如实处理（绝不做半套）。
int proc64_sig_die_current64(int sig, pt_regs64* r) {
    Proc64* p = p64_current64();
    if (!p || !r) return 0;
    if (p->state == PROC64_EXITED) return 1;
    p->death_sig = (sig > 0) ? (uint32_t)sig : 0u;
    // ★ 本批：致命信号（默认动作 = 终止）= **整组**退出。线程解耦后如果只把当前这条任务的帧
    //   改回内核，它会走退出门控的"others>0 只死自己"那一支 —— 于是 kill -9 一个多线程进程
    //   只能杀掉一个线程。置 want_group_exit 让门控先杀兄弟再完整收尾。
    task64_set_want_group_exit64(1);      // 直接调用（proc64 与 task64 一起链接，不需要判空）
    const uint32_t code = (uint32_t)(128 + p->death_sig);
    dbg64_line_begin64();
    dbg64_str("[SIG64] exit pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" sig=");
    dbg64_dec((uint64_t)p->death_sig);
    dbg64_str(" code=");
    dbg64_dec((uint64_t)code);
    dbg64_str(" by_signal=1");
    dbg64_nl();
    dbg64_line_end64();
    // ★ 先看看这是哪条路径（syscall 指令帧的 int_no 是标记 0x180；int 0x80/中断帧是 0x80/异常号）：
    //   syscall 指令路径用 sysret 出口，帧改成 ring0 之后必须改走内核蹦床（入口看这个全局开关）。
    const bool insn_path = (r->int_no == 0x180ULL);
    if (!user64_exit_to_kernel64(r, code)) return 0;
    if (insn_path) g_syscall64_exit_to_kernel64 = 1;
    return 1;
}
// setpgid(109) 的裁剪实现：pid == 0 -> 自己；pgid == 0 -> 用该进程的 pid 当新进程组。
// ★ 本内核的"最小作业控制替代"：setpgid(0,0)（自立进程组）**同时**把它登记成终端会话的
//   前台进程组（sig64_tty_set_fg64）—— 交互式编辑器靠这一步让终端 Ctrl+C 只打它、不连累 shell。
int proc64_setpgid64(int pid, int pgid) {
    Proc64* cur = p64_current64();
    Proc64* t = (pid == 0) ? cur : p64_find64(pid);
    if (!t) return -P64_ESRCH;
    const int npg = (pgid == 0) ? (int)t->pid : pgid;
    if (npg <= 0) return -P64_EINVAL;
    if (pid != 0 && (!cur || cur->pid != (int32_t)pid)) {  // 只能改自己（没有会话/权限模型；如实）
        return -P64_EPERM;
    }
    t->pgid = npg;
    dbg64_line_begin64();
    dbg64_str("[PROC64] setpgid pid=");
    dbg64_dec((uint64_t)t->pid);
    dbg64_str(" pgid=");
    dbg64_dec((uint64_t)npg);
    dbg64_nl();
    dbg64_line_end64();
    if (npg == (int)t->pid) sig64_tty_set_fg64(npg);      // 自立进程组 = 终端前台作业（见上）
    return 0;
}
int proc64_sig_pending64(int sig) {
    Proc64* p = p64_current64();
    if (!p || sig <= 0 || sig >= PROC64_SIG_MAX) return 0;
    return (int)((p->sig.pending >> (uint32_t)sig) & 1ULL);
}
int proc64_alarm_set64(int sec) {
    Proc64* p = p64_current64();
    if (!p) return -P64_EINVAL;
    const int prev = (int)p->alarm_sec;
    p->alarm_sec = (sec > 0) ? (uint32_t)sec : 0u;
    // ★ v0.9.39：alarm() 现在是**真定时器** —— 到期由 proc64_itimer_tick64() 投递 SIGALRM
    //   （一次性；与 setitimer(ITIMER_REAL) 用同一套状态）。sec<=0 等于取消。
    if (sec > 0) {
        p->itimer_iv_ms     = 0;
        p->itimer_next_tick = g_ticks64 + (uint64_t)sec * (uint64_t)PIT_HZ_64;
    } else {
        p->itimer_iv_ms     = 0;
        p->itimer_next_tick = 0;
    }
    return prev;
}

// ★ v0.9.39：setitimer(ITIMER_REAL) —— Linux 形状，本层收"毫秒"。
//   为什么只做 ITIMER_REAL：它就是 SIGALRM 的那一路（busybox `ping` 的节拍来源）；
//   ITIMER_VIRTUAL/PROF 需要 CPU 时间记账，本内核没有，**如实**返回 -EINVAL 而不是假装成功。
int64_t proc64_setitimer64(int which, uint64_t val_ms, uint64_t iv_ms, uint64_t* out_old) {
    Proc64* p = p64_current64();
    if (!p) return -P64_EINVAL;
    if (which != 0) return -22;                                    // -EINVAL
    const uint64_t prev_left = (p->itimer_next_tick > g_ticks64)
        ? (p->itimer_next_tick - g_ticks64) * 1000u / (uint64_t)PIT_HZ_64 : 0u;
    if (out_old) { out_old[0] = prev_left; out_old[1] = (uint64_t)p->itimer_iv_ms; }
    if (val_ms == 0 && iv_ms == 0) {                               // 解除
        p->itimer_iv_ms = 0;
        p->itimer_next_tick = 0;
        dbg64_str("[PROC64] setitimer pid=");
        dbg64_dec((uint64_t)p->pid);
        dbg64_str(" disarmed");
        dbg64_nl();
        return 0;
    }
    const uint64_t first = val_ms ? val_ms : iv_ms;
    uint64_t ticks = (first * (uint64_t)PIT_HZ_64 + 999u) / 1000u;
    if (ticks == 0) ticks = 1;                                     // 0ms 也要能"立刻"触发一次
    p->itimer_iv_ms     = (uint32_t)iv_ms;
    p->itimer_next_tick = g_ticks64 + ticks;
    dbg64_str("[PROC64] setitimer pid=");
    dbg64_dec((uint64_t)p->pid);
    dbg64_str(" first_ms=");
    dbg64_dec(first);
    dbg64_str(" iv_ms=");
    dbg64_dec(iv_ms);
    dbg64_str(" next_tick=");
    dbg64_dec(p->itimer_next_tick);
    dbg64_nl();
    return 0;
}

// ★ v0.9.39：到期扫描（kheart 的 16 Hz 切片调用）。到期 -> 投递 SIGALRM -> 重装或解除。
void proc64_itimer_tick64() {
    for (int i = 0; i < PROC64_MAX; i++) {
        Proc64* p = &g_procs[i];
        if (p->state == PROC64_FREE) continue;
        if (!p->itimer_next_tick || g_ticks64 < p->itimer_next_tick) continue;
        const int pid = (int)p->pid;
        if (p->itimer_iv_ms) {
            uint64_t d = (uint64_t)p->itimer_iv_ms * (uint64_t)PIT_HZ_64 / 1000u;
            if (d == 0) d = 1;
            p->itimer_next_tick = g_ticks64 + d;
        } else {
            p->itimer_next_tick = 0;
            p->alarm_sec = 0;
        }
        if (pid > 0) (void)sig64_send_itimer64(pid);
    }
}

// ==================== /proc64.elf 的幂等安装（字节在系统卷/原始区，不在内核里）====================
int proc64_install_builtin64(int drive, uint32_t part_lba) {
    uint32_t bytes = 0;
    const uint8_t* blob = demo64_blob_find64(PROC64_PATH64, &bytes);
    if (!blob || bytes < 64 || !elf64_blob_ok64(blob, bytes)) {
        p64_log2("[PROC64] install FAILED reason=blob path=/proc64.elf", "");
        return -1;
    }
    // ★ 多卷（为什么不会写错卷）：/proc64.elf、/pipe64.elf 都是**系统卷**上的文件 —— 挂载用
    //   vfs64_mount_system64（登记系统卷槽，不改别的槽），探/写一律 *_on64(系统卷槽, …)：
    //   用户浏览 D: 时这次安装也只落 C:（on64 只在单次调用期间临时切卷，返回前切回）。
    uint32_t t = 0, sz = 0;
    {
        const int sys0 = vfs64_system_slot64();
        if (sys0 < 0 || vfs64_stat_on64(sys0, "/", &t, &sz) != 0) {
            if (vfs64_mount_system64(drive, part_lba) != 0) { p64_log2("[PROC64] install FAILED reason=", "mount"); return -1; }
        }
    }
    const int sys = vfs64_system_slot64();
    if (vfs64_stat_on64(sys, PROC64_PATH64, &t, &sz) == 0) {            // 幂等
        dbg64_line_begin64();
        dbg64_str("[PROC64] install skipped (exists) /proc64.elf size=");
        dbg64_dec(sz);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    // ★ v0.7.8：空卷/夹具卷上映射后的父链（/usr/share/demo）可能还没建过 → 先补齐
    if (vfs64_mkdirs_on64(sys, PROC64_PATH64) != 0) { p64_log2("[PROC64] install FAILED reason=", "mkdirs"); return -1; }
    const int w = vfs64_write_on64(sys, PROC64_PATH64, blob, (int)bytes);
    if (w != (int)bytes) { p64_log2("[PROC64] install FAILED reason=", "write"); return -1; }
    dbg64_line_begin64();
    dbg64_str("[PROC64] install ok path=/proc64.elf bytes=");
    dbg64_dec(bytes);
    dbg64_nl();
    dbg64_line_end64();
    // 不在这里 return：接着装 /pipe64.elf（下面那段）
    // ★ 批次 D：顺手把 ring3 pipe 演示程序（/pipe64.elf）也幂等装进去 —— 同一套"blob 校验 +
    //   幂等跳过 + 真写盘"的路径，避免再写一份几乎相同的函数。
    {
        uint32_t pbytes = 0;
        const uint8_t* pblob = demo64_blob_find64(PROC64_PIPE_PATH64, &pbytes);
        if (!pblob || pbytes < 64 || !elf64_blob_ok64(pblob, pbytes)) {
            p64_log2("[PROC64] install FAILED reason=blob path=/pipe64.elf", "");
            return -1;
        }
        if (vfs64_stat_on64(sys, PROC64_PIPE_PATH64, &t, &sz) == 0) {
            dbg64_line_begin64();
            dbg64_str("[PROC64] install skipped (exists) /pipe64.elf size=");
            dbg64_dec(sz);
            dbg64_nl();
            dbg64_line_end64();
        } else {
            // ★ v0.7.8：同上（父链）
            if (vfs64_mkdirs_on64(sys, PROC64_PIPE_PATH64) != 0) { p64_log2("[PROC64] install FAILED reason=", "mkdirs(/pipe64.elf)"); return -1; }
            const int w2 = vfs64_write_on64(sys, PROC64_PIPE_PATH64, pblob, (int)pbytes);
            if (w2 != (int)pbytes) { p64_log2("[PROC64] install FAILED reason=", "write(/pipe64.elf)"); return -1; }
            dbg64_line_begin64();
            dbg64_str("[PROC64] install ok path=/pipe64.elf bytes=");
            dbg64_dec(pbytes);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    return 0;
}

// ==================== 批次 D：ring3 pipe 演示（fork 后父子各持一端通信）====================
// 复杂度同样在用户程序（user/pipe64.asm）：pipe(22) -> fork(57) -> 子进程写写端 / 父进程读读端
//   -> 父进程打印收到的内容 -> wait4(61) -> exit(60)。内核这侧只做：建进程 + 有界等待 + 打点。
// 为什么值得单开一个演示而不是塞进 /proc64.elf：proc64_test 断言了那次 fork 的 pages=8（映像 4 页
//   + 栈 4 页），往它里面加代码会挪动页数 —— 新程序不动既有证据。
int proc64_pipe_demo64(const char* path) {
    if (!g_isolate64) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] pipe-demo skipped (shared address space mode: no fork)\n");
        dbg64_line_end64();
        return 0;
    }
    const char* p = (path && path[0] == '/') ? path : PROC64_PIPE_PATH64;
    uint32_t t = 0, sz = 0;
    if (vfs64_stat(p, &t, &sz) != 0) {
        p64_log2("[PROC64] pipe-demo skipped (no elf on vfs) path=", p);
        return 0;
    }
    const int pid = proc64_create64("pipedemo", 0);
    if (pid < 0) { p64_log2("[PROC64] pipe-demo skipped (create failed) path=", p); return 0; }
    if (proc64_start_elf64(pid, p) != 0) {
        proc64_destroy64(pid);
        p64_log2("[PROC64] pipe-demo skipped (start failed) path=", p);
        return 0;
    }
    const uint64_t t0 = g_ticks64;
    Proc64* ip = p64_find64(pid);
    while (ip && ip->state != PROC64_EXITED &&
           (g_ticks64 - t0) < (uint64_t)PIT_HZ_64 * (uint64_t)PROC64_PIPE_TIMEOUT_SEC) {
        task_sleep64(2);
    }
    const int exited = (ip && ip->state == PROC64_EXITED) ? 1 : 0;
    const uint32_t code = ip ? ip->exit_code : 0;
    if (!exited) {
        p64_log31("[PROC64] pipe-demo TIMEOUT pid=", (uint64_t)pid, " (still running)");
        (void)proc64_kill64(pid, 9);
    }
    if (p64_find64(pid)) proc64_destroy64(pid);
    dbg64_line_begin64();
    dbg64_str("[PROC64] pipe-demo done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)exited);
    dbg64_str(" code=");
    dbg64_dec((uint64_t)code);
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== ★ A5 前置：ring3 演示（/evshm.elf：shm + 输入事件投递）====================
// 复杂度都在用户程序（user/apps/evshm_demo.c）里：
//   fb_map(9) -> shm_create(13) -> shm_map(14) -> 往共享缓冲画矩形 -> 拷进后备缓冲 -> fb_flip(10)
//   -> fork(57) -> 子进程用继承到的句柄 shm_map 同一块内存（逐字节核对 + 写一个魔数）-> 父进程读回
//   -> 父进程 input_poll(12)（带 FOCUS|CAPTURE）循环收键鼠事件并计数。
// 内核这侧只做：幂等装卷 + 建进程 + 有界等待 + 页池基线核对 + 收尾 + 打点。
//
// 幂等安装（与 /proc64.elf、/pipe64.elf 同一条路径：blob 校验 + 存在即跳过 + 真写盘）；
// 字节来自系统卷/构建期"原始区"（内核二进制里没有 —— 见 kernel/demo64.h）。
int proc64_evshm_install64(int drive, uint32_t part_lba) {
    uint32_t bytes = 0;
    const uint8_t* blob = demo64_blob_find64(PROC64_EVSHM_PATH64, &bytes);
    if (!blob || bytes < 64 || !elf64_blob_ok64(blob, bytes)) {
        p64_log2("[EVSHM] install FAILED reason=blob path=/evshm.elf", "");
        return -1;
    }
    const int sys0 = vfs64_system_slot64();
    uint32_t t = 0, sz = 0;
    if (sys0 < 0 || vfs64_stat_on64(sys0, "/", &t, &sz) != 0) {
        if (vfs64_mount_system64(drive, part_lba) != 0) { p64_log2("[EVSHM] install FAILED reason=", "mount"); return -1; }
    }
    const int sys = vfs64_system_slot64();
    if (sys < 0) { p64_log2("[EVSHM] install FAILED reason=", "system-slot"); return -1; }
    if (vfs64_stat_on64(sys, PROC64_EVSHM_PATH64, &t, &sz) == 0) {
        dbg64_line_begin64();
        dbg64_str("[EVSHM] install skipped (exists) /evshm.elf size=");
        dbg64_dec(sz);
        dbg64_nl(); dbg64_line_end64();
        return 0;
    }
    // ★ v0.7.8：同上（父链）
    if (vfs64_mkdirs_on64(sys, PROC64_EVSHM_PATH64) != 0) { p64_log2("[EVSHM] install FAILED reason=", "mkdirs"); return -1; }
    const int w = vfs64_write_on64(sys, PROC64_EVSHM_PATH64, blob, (int)bytes);
    if (w != (int)bytes) { p64_log2("[EVSHM] install FAILED reason=", "write(/evshm.elf)"); return -1; }
    dbg64_line_begin64();
    dbg64_str("[EVSHM] install ok path=/evshm.elf bytes=");
    dbg64_dec(bytes);
    dbg64_nl(); dbg64_line_end64();
    return 0;
}

// 跑 /evshm.elf（有界等待 + 页池基线核对：演示跑完页池必须回到基线 = 无泄漏）
int proc64_evshm_demo64(const char* path) {
    if (!g_isolate64) {
        dbg64_line_begin64();
        dbg64_str("[EVSHM] demo skipped (shared address space mode: no per-process address space)\n");
        dbg64_line_end64();
        return 0;
    }
    const char* p = (path && path[0] == '/') ? path : PROC64_EVSHM_PATH64;
    uint32_t t = 0, sz = 0;
    if (vfs64_stat(p, &t, &sz) != 0) {
        p64_log2("[EVSHM] demo skipped (no elf on vfs) path=", p);
        return 0;
    }
    const uint64_t free_before = page_count_free_64();
    const int pid = proc64_create64("evshm", 0);
    if (pid < 0) { p64_log2("[EVSHM] demo skipped (create failed) path=", p); return 0; }
    if (proc64_start_elf64(pid, p) != 0) {
        proc64_destroy64(pid);
        p64_log2("[EVSHM] demo skipped (start failed) path=", p);
        return 0;
    }
    dbg64_line_begin64();
    dbg64_str("[EVSHM] demo start pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" path=");
    dbg64_str(p);
    dbg64_str(" pool_free=");
    dbg64_dec(free_before);
    dbg64_nl(); dbg64_line_end64();

    // 有界等待：演示自己会跑 fork/子进程核对/input_poll 循环（最长 ~30 秒：等注入）。
    const uint64_t t0 = g_ticks64;
    Proc64* ip = p64_find64(pid);
    while (ip && ip->state != PROC64_EXITED &&
           (g_ticks64 - t0) < (uint64_t)PIT_HZ_64 * (uint64_t)PROC64_EVSHM_TIMEOUT_SEC) {
        task_sleep64(2);
    }
    const int exited = (ip && ip->state == PROC64_EXITED) ? 1 : 0;
    const uint32_t code = ip ? ip->exit_code : 0;
    if (!exited) {
        p64_log31("[EVSHM] demo TIMEOUT pid=", (uint64_t)pid, " (still running)");
        (void)proc64_kill64(pid, 9);
    }
    if (p64_find64(pid)) proc64_destroy64(pid);
    const uint64_t free_after = page_count_free_64();
    dbg64_line_begin64();
    dbg64_str("[EVSHM] demo done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)exited);
    dbg64_str(" code=");
    dbg64_dec((uint64_t)code);
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_str(" pool_free=");
    dbg64_dec(free_after);
    dbg64_str(" pool_delta=");
    if (free_after >= free_before) { dbg64_str("+"); dbg64_dec(free_after - free_before); }
    else                           { dbg64_str("-"); dbg64_dec(free_before - free_after); }
    dbg64_str(" shm_live=");
    dbg64_dec((uint64_t)g_shm64_live64);
    dbg64_str(" procs_left=");
    dbg64_dec((uint64_t)g_proc_count);
    dbg64_nl(); dbg64_line_end64();
    return 0;
}


// ==================== 启动期多进程演示 ====================
// 复杂度都在用户程序（user/proc64.asm）里：fork -> 子 execve /hello.elf -> 父 wait4 ->
// 再 fork 两个子（一个 execve 自己带 argv、一个等被 kill）-> 父 wait4 收两次 -> exit(0)。
// 内核这侧只负责：建 init 进程 + 跑它 + 有界等待 + 收尾 + 打点。
int proc64_demo64(const char* path) {
    if (!g_isolate64) {
        dbg64_line_begin64();
        dbg64_str("[PROC64] demo skipped (shared address space mode: no per-process cr3)");
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    const char* p = (path && path[0] == '/') ? path : PROC64_PATH64;
    uint32_t t = 0, sz = 0;
    if (vfs64_stat(p, &t, &sz) != 0) {
        p64_log2("[PROC64] demo skipped (no elf on vfs) path=", p);
        return 0;
    }
    const int pid = proc64_create64("init", 0);
    if (pid < 0) { p64_log2("[PROC64] demo skipped (create failed) path=", p); return 0; }
    if (proc64_start_elf64(pid, p) != 0) {
        proc64_destroy64(pid);
        p64_log2("[PROC64] demo skipped (start failed) path=", p);
        return 0;
    }

    // 有界等待：init 自己会 fork/execve/wait4/kill，最后 exit(0)
    const uint64_t t0 = g_ticks64;
    Proc64* ip = p64_find64(pid);
    uint64_t next_hb = t0 + 250;
    while (ip && ip->state != PROC64_EXITED &&
           (g_ticks64 - t0) < (uint64_t)PIT_HZ_64 * (uint64_t)PROC64_DEMO_TIMEOUT_SEC) {
        if (g_ticks64 >= next_hb) {                     // 心跳：证明"内核还活着 + 目标进程什么状态"
            next_hb = g_ticks64 + 250;
            dbg64_line_begin64();
            dbg64_str("[PROC64] demo alive ticks=");
            dbg64_dec(g_ticks64 - t0);
            dbg64_str(" pid=");
            dbg64_dec((uint64_t)pid);
            dbg64_str(" state=");
            dbg64_dec((uint64_t)ip->state);
            dbg64_str(" exit_after_wake=");
            dbg64_dec((uint64_t)ip->exit_code);
            dbg64_str(" procs=");
            dbg64_dec((uint64_t)g_proc_count);
            dbg64_nl();
            dbg64_line_end64();
        }
        task_sleep64(2);
    }
    const int exited = (ip && ip->state == PROC64_EXITED) ? 1 : 0;
    const uint32_t code = ip ? ip->exit_code : 0;
    if (!exited) {
        p64_log31("[PROC64] demo TIMEOUT pid=", (uint64_t)pid, " (init still running)");
        (void)proc64_kill64(pid, 9);
    }
    if (p64_find64(pid)) proc64_destroy64(pid);

    dbg64_line_begin64();
    dbg64_str("[PROC64] demo done pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" exited=");
    dbg64_dec((uint64_t)exited);
    dbg64_str(" code=");
    dbg64_dec((uint64_t)code);
    dbg64_str(" ticks=");
    dbg64_dec(g_ticks64 - t0);
    dbg64_str(" procs_left=");
    dbg64_dec((uint64_t)g_proc_count);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== 自检 ====================
// 位含义：bit0 模式探测（引导期页表自证一致）、bit1 进程表槽位/pid 递增、
//         bit2 地址空间布局（PML4[511] 共享 + PDPT[0..3] 共享 + PDPT[4] 空）、
//         bit3 常量与上限自洽、bit4 创建/释放往返（用户页与页表页都还回去了）、
//         bit5（★ 本批）孤儿回收判据（reap-orphan：只认 EXITED + ppid==0 + 不是自己）
//         bit6（★ 本批）兜底收尾判据（exit_pending 幂等门：只认活槽 + 已记账，EXITED/FREE/非法 pid 一律不收）
int proc64_selftest64() {
    int fail = 0;

    // ---- bit0：模式探测 ----
    {
        const uint64_t cr3 = p64_rd_cr364();
        if (g_boot_cr364 == 0) fail |= 1;
        if (p64_page64(cr3) != (uint64_t)ML64_PML4_PHYS && g_isolate64) fail |= 1;  // BIOS 路径必须是 0x40000
        if (g_isolate64 && (g_boot_cr364 & ~0xFFFULL) != (uint64_t)ML64_PML4_PHYS) fail |= 1;
    }

    // ---- bit3：常量自洽 ----
    // ★ A4-2b-2：窗口从 1 MiB 放大到 16 MiB（tcc 在 ring3 里真编译的内存账，见 usermode64.h）。
    //   这里只钉**结构性**不变量，不写死具体尺寸（写死会让"以后调窗口"变成改自检）：
    //   (a) 页对齐；(b) 必须完整落在 PDPT[4]（4GiB..5GiB）内 —— p64_build_as64 把这一条
    //   当作"每进程私有用户窗口"（p64_release_area64 也只回收这一条），越出 5GiB 就会撞上
    //   A1 的 fb 区（PDPT[5]，显存页绝不能当进程页回收）。
    if (USER64_WINDOW_BYTES64 & (PAGE_SIZE_64 - 1)) fail |= 8;
    if (USER64_WINDOW_BYTES64 < 1ULL * 1024ULL * 1024ULL) fail |= 8;
    // ★ 本批：设备映射窗 / shm 窗的**位置与不重叠**（两个窗的页帧都不属于页池，靠这段常量钉住）
    if (DEV64_WINDOW_BYTES64 & (PAGE_SIZE_64 - 1)) fail |= 8;
    if (DEV64_SLOT_BYTES64 < PAGE_SIZE_64) fail |= 8;
    if (DEV64_WINDOW_BYTES64 != (uint64_t)DEV64_SLOTS64 * DEV64_SLOT_BYTES64) fail |= 8;
    if (DEV64_WINDOW_VA64 + DEV64_WINDOW_BYTES64 != SHM64_WINDOW_VA64) fail |= 8;      // 紧贴不重叠
    if (SHM64_WINDOW_VA64 + SHM64_WINDOW_BYTES64 != USER64_CODE_VA64 + USER64_WINDOW_BYTES64) fail |= 8;
    if (DEV64_WINDOW_VA64 < USER64_MMAP_VA64 + USER64_MMAP_MIN_BYTES64) fail |= 8;     // 不压 mmap 区
    // ★ 本批：ELF 映像/mmap/大解释器的**可用上界**必须正好等于 DEV 窗下沿（usermode64.h）
    if (USER64_LOADER_BIG_TOP_VA64 != DEV64_WINDOW_VA64) fail |= 8;
    if (USER64_WINDOW_BYTES64 > (1ULL << 30)) fail |= 8;
    if (USER64_MMAP_VA64 < USER64_BRK_VA64 + USER64_BRK_BYTES64) fail |= 8;
    if (USER64_MMAP_VA64 + USER64_MMAP_MIN_BYTES64 > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) fail |= 8;
    if (PROC64_FORK_MAX_PAGES < 16 || PROC64_FORK_MAX_PAGES > 4096) fail |= 8;
    // 为什么只留这两条：进程/任务表已经是 128，其余"16 项静态表"的旧上限检查（> 64 / > 16）随扩容作废；
    // 真正会失配的只剩"两张表容量不一致"（1 进程 1 任务的建模约束）与"小到没法演示"。
    // 注：fork/start 的两张静态帧表（s_frames / s_cframes）本身就是按 PROC64_MAX 声明的，自动跟着走。
    if (PROC64_MAX < 2 || PROC64_MAX != TASK64_MAX) fail |= 8;

    // ---- bit1/bit2/bit4：只在隔离模式下才能真建进程 ----
    if (g_isolate64) {
        const int n0 = g_proc_count;
        const int a = proc64_create64("selftest", 0);
        const int b = proc64_create64("selftest2", 0);
        if (a <= 0 || b <= 0 || a == b) fail |= 2;         // 槽位/pid 递增
        if (!proc64_find64(a) || !proc64_find64(b)) fail |= 2;
        if (g_proc_count != n0 + 2) fail |= 2;
        if (a > 0) {
            Proc64* pa = p64_find64(a);
            Proc64* pb = p64_find64(b);
            // bit2：布局自证
            if (pa) {
                const uint64_t* pml4 = p64_phys64(pa->pml4_phys);
                const uint64_t* boot = p64_phys64(p64_page64(g_boot_cr364));
                if (pml4[511] != boot[511]) fail |= 4;                       // 内核高半区共享
                if (p64_page64(pml4[0]) == p64_page64(boot[0])) fail |= 4;   // 顶层不能共用
                const uint64_t* pdpt = p64_phys64(p64_page64(pml4[0]));
                const uint64_t* bpdpt = p64_phys64(p64_page64(boot[0]));
                for (int i = 0; i < 4; i++) if (pdpt[i] != bpdpt[i]) fail |= 4;  // 前 4GB 恒等映射共享
                if (pdpt[4] != 0) fail |= 4;                                 // 用户窗口私有（初始为空）
                if (pa->cr3 != pa->pml4_phys) fail |= 4;
                // ★ v0.11.9（KPTI）：用户表里**不许**有内核高半区；内核表必须有（且与引导期共享）
                if (kpti64_on64()) {
                    if (!pa->pml4_user_phys) fail |= 4;
                    else {
                        const uint64_t* up = p64_phys64(pa->pml4_user_phys);
                        if (up[511] != 0) fail |= 4;                        // 用户表：内核高半区必须为空
                        if (p64_page64(up[0]) != p64_page64(pml4[0])) fail |= 4;  // 两张表共用同一张私有 PDPT
                        if (kpti64_peer_cr364(pa->cr3) != p64_page64(pa->pml4_user_phys)) fail |= 4;
                        if (kpti64_peer_cr364(pa->pml4_user_phys) != p64_page64(pa->cr3)) fail |= 4;
                        if (up[255] & PTE_PRESENT_64) fail |= 4;            // 数据槽不许 present
                    }
                }
            }
            // bit4：地址空间互不相同 + 释放干净
            if (pb && pa && pa->cr3 == pb->cr3) fail |= 2;
        }
        if (a > 0) proc64_destroy64(a);
        if (b > 0) proc64_destroy64(b);
        if (g_proc_count != n0) fail |= 16;
        if (proc64_find64(a) || proc64_find64(b)) fail |= 16;
    // ---- bit5（★ 本批）：孤儿回收判据（不建进程，只验逻辑）----
    //   为什么用 static：Proc64 内嵌 evq/sig/dev/shm/cwd（几 KB），放栈上没有必要，
    //   而自检只在 task_start64 那一次跑（不重入），static 是安全的；本块只读它。
    {
        static Proc64 probe;                    // BSS；下面每次先 p64_zero
        int m = 0;
        p64_zero(&probe, (uint32_t)sizeof(Proc64));
        probe.pid   = 0x7F01;
        probe.ppid  = 0;
        probe.state = PROC64_EXITED;
        if (!p64_reapable_orphan64(&probe, -1))     m |= 1;    // 正常孤儿（没有进程上下文）：必须收
        if (!p64_reapable_orphan64(&probe, 0x7F02)) m |= 1;    // 别人正在跑：仍然必须收（它是孤儿）
        if (p64_reapable_orphan64(&probe, 0x7F01))  m |= 2;    // ★ 自己：绝不许收
        probe.ppid = 7;
        if (p64_reapable_orphan64(&probe, -1))      m |= 4;    // 有父进程：不许收（只做 ppid==0）
        probe.ppid = 0;
        probe.state = PROC64_RUNNING;
        if (p64_reapable_orphan64(&probe, -1))      m |= 8;    // 还活着：不许收
        probe.state = PROC64_SLEEP;
        if (p64_reapable_orphan64(&probe, -1))      m |= 8;
        probe.state = PROC64_EXITED;
        probe.pid   = 0;
        if (p64_reapable_orphan64(&probe, -1))      m |= 16;   // 非法 pid：不许收
        probe.pid   = 0x7F01;
        probe.state = PROC64_FREE;
        if (p64_reapable_orphan64(&probe, -1))      m |= 16;   // 空槽：不许收

        if (m) fail |= 32;                                     // 失败只打点，不 PANIC
        dbg64_line_begin64();
        dbg64_str("[PROC64] reap-orphan selftest ");
        dbg64_str(m == 0 ? "PASS" : "FAIL");
        dbg64_str(" mask=");
        dbg64_dec((uint64_t)m);
        dbg64_nl();
        dbg64_line_end64();
    }
    }
    // ---- bit6（★ 本批）：兜底收尾的**表级**判据（exit_pending 幂等门；不建进程/不阻塞）----
    //   只验 p64_exit_pending64 这一份实现（扫描循环用的就是它），任何一步失败只打点（fail |= 64）。
    {
        static Proc64 probe6;                   // BSS；每次先 p64_zero（自检只跑一次，static 安全）
        int m = 0;
        p64_zero(&probe6, (uint32_t)sizeof(Proc64));
        probe6.pid          = 0x7F11;
        probe6.state        = PROC64_RUNNING;
        probe6.exit_pending = 1;                // 活槽 + 已记账 -> 扫描必须收
        if (!p64_exit_pending64(&probe6))                       m |= 1;
        probe6.exit_pending = 0;                // 幂等门：没置位 -> 绝不允许收尾
        if (p64_exit_pending64(&probe6))                        m |= 2;
        probe6.exit_pending = 1;
        probe6.state        = PROC64_EXITED;    // 已经收尾过 -> 不许第二次
        if (p64_exit_pending64(&probe6))                        m |= 4;
        probe6.state        = PROC64_FREE;      // 空槽
        if (p64_exit_pending64(&probe6))                        m |= 8;
        probe6.state        = PROC64_SLEEP;     // 阻塞在内核里也算活槽（兄弟还没到安全点）
        if (!p64_exit_pending64(&probe6))                       m |= 16;
        probe6.pid          = 0;                // 非法 pid：不许收
        if (p64_exit_pending64(&probe6))                        m |= 32;
        if (p64_exit_pending64(nullptr))                        m |= 32;
        if (m) fail |= 64;                                      // 失败只打点，不 PANIC
        dbg64_line_begin64();
        dbg64_str("[PROC64] exit-pending selftest ");
        dbg64_str(m == 0 ? "PASS" : "FAIL");
        dbg64_str(" mask=");
        dbg64_dec((uint64_t)m);
        dbg64_nl();
        dbg64_line_end64();
    }
    if (fail == 0) { dbg64_line_begin64(); dbg64_str("[PROC64] selftest PASS"); dbg64_nl(); dbg64_line_end64(); }
    else {
        dbg64_line_begin64();
        dbg64_str("[PROC64] selftest FAIL mask=");
        dbg64_dec((uint64_t)fail);
        dbg64_nl();
        dbg64_line_end64();
    }
    return fail;
}

// ==================== UEFI 运行期 CR3 实验（编译期开关，默认关）====================
// 做什么（完整做法/现象/结论见 docs/UEFI地址空间实验报告.md）：
//   背景：UEFI 路径下内核跑在**固件当前活动的 PML4** 上（EDK2 把页表页标成只读），所以现在
//   UEFI 一律降级成"共享地址空间模式"。这份代码只在 -DPROC64_UEFI_CR3_EXPERIMENT=1 的构建里
//   存在，用来实测两件事：能不能把用户窗口**就地**挂进固件 PML4；运行期 `mov cr3` 到底行不行。
//   方案 A（就地挂载）：临时清 CR0.WP -> 在固件 PML4[0] 的 PDPT[4] 挂自建 PD -> 恢复 WP ->
//     开 WP-kludge（usermode64）+ 覆盖 user64_available64 -> 试进 ring3。
//   方案 B（自带 PML4）：新建 PML4/PDPT，复制固件的 512 项 + 0..4GB 的 PDPTE，PDPT[4] 给用户
//     窗口留空 -> 打 stage=cr3（在 mov cr3 **之前**，复位时这就是最后一行）-> mov cr3 ->
//     活了就打 stage=enter -> 试进 ring3。成功则把隔离模式真的打开（g_isolate64 = 1）。
//   两个方案都做（规格要求），按顺序各打点，最后一行给 result=A|B|none mode=isolated|shared。
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
extern "C" uint64_t g_user64_exit_code64;      // usermode64.cpp：最近一次 ring3 exit 的 code

// ring3 探针（int 0x80 自有 ABI）：write(1, msg, len) + exit(2, 0) + jmp $。
// 字符串放在用户代码页偏移 0x40（同页内，页映射已经覆盖）。
static const char P64_EXP_MSG64[] = "PROC64-UEFI-EXP-RING3\n";
static uint32_t p64_exp_build_blob64(uint8_t* out) {
    const uint32_t slen = (uint32_t)(sizeof(P64_EXP_MSG64) - 1);
    const uint64_t sva  = USER64_CODE_VA64 + 0x40;
    uint32_t n = 0;
    out[n++] = 0xB8; out[n++] = 0x01; out[n++] = 0x00; out[n++] = 0x00; out[n++] = 0x00;  // mov eax,1
    out[n++] = 0xBF; out[n++] = 0x01; out[n++] = 0x00; out[n++] = 0x00; out[n++] = 0x00;  // mov edi,1
    out[n++] = 0x48; out[n++] = 0xBE;                                                    // movabs rsi,str
    for (int i = 0; i < 8; i++) out[n++] = (uint8_t)(sva >> (8 * i));
    out[n++] = 0xBA;                                                                     // mov edx,len
    for (int i = 0; i < 4; i++) out[n++] = (uint8_t)(slen >> (8 * i));
    out[n++] = 0xCD; out[n++] = 0x80;                                                    // int 0x80
    out[n++] = 0xB8; out[n++] = 0x02; out[n++] = 0x00; out[n++] = 0x00; out[n++] = 0x00;  // mov eax,2
    out[n++] = 0x31; out[n++] = 0xFF;                                                     // xor edi,edi
    out[n++] = 0xCD; out[n++] = 0x80;                                                     // int 0x80
    out[n++] = 0xEB; out[n++] = 0xFE;                                                     // jmp $
    while (n < 0x40) out[n++] = 0x00;
    for (uint32_t i = 0; i <= slen; i++) out[n++] = (uint8_t)P64_EXP_MSG64[i];
    return n;
}
// 试进 ring3：返回 0 = 真的跑完且退出码 0；非 0 = 失败（值就是原始退出码/错误）
static int p64_exp_try_ring364(const char* tag) {
    uint8_t blob[128];
    const uint32_t n = p64_exp_build_blob64(blob);
    g_user64_exit_code64 = 0xFFFFFFFFULL;         // 区分"没跑到 exit"（0xFF..FF 会原样出现）
    if (user64_run_blob64(blob, n, tag) != 0) return 1;
    return (int)(g_user64_exit_code64 & 0xFFULL);
}
static void p64_exp_stage64(const char* tag, const char* stage, uint64_t err) {
    dbg64_line_begin64();
    dbg64_str("[PROC64] uefi exp ");
    dbg64_str(tag);
    dbg64_str(" stage=");
    dbg64_str(stage);
    dbg64_str(" err=");
    dbg64_hex64(err);
    dbg64_nl();
    dbg64_line_end64();
}
// 临时关 CR0.WP（写固件只读页表页的唯一手法；与 boot/efi/uefi64.c 同款）
static inline uint64_t p64_wp_off64() {
    uint64_t c0; __asm__ volatile("mov %%cr0, %0" : "=r"(c0));
    const uint64_t off = c0 & ~0x10000ULL;
    __asm__ volatile("mov %0, %%cr0" ::"r"(off) : "memory");
    return c0;
}

static int g_uefi_exp_a_ok64 = 0;     // 方案 A 是否已经成功（B 回滚时要把 WP-kludge 恢复成它的状态）
static inline void p64_wp_on64(uint64_t c0) { __asm__ volatile("mov %0, %%cr0" ::"r"(c0) : "memory"); }

// ---- 方案 A：就地挂载（不换 CR3）----
static int p64_uefi_exp_a64() {
    const uint64_t cr3 = p64_rd_cr364();
    uint64_t* pml4 = p64_phys64(p64_page64(cr3));
    const uint64_t e0 = pml4[0];
    if (!(e0 & PTE_PRESENT_64) || (e0 & 0x80ULL)) { p64_exp_stage64("A", "map", 1); return 1; }
    uint64_t* pdpt = p64_phys64(p64_page64(e0));
    void* pd = page_alloc_64();
    if (!pd) { p64_exp_stage64("A", "map", 2); return 1; }
    p64_zero(pd, PAGE_SIZE_64);
    const uint64_t c0 = p64_wp_off64();
    pml4[0]  = e0 | PTE_WRITE_64 | PTE_USER_64;                    // 顶层打开 U/S + RW
    pdpt[4]  = (uint64_t)(uintptr_t)pd | PTE_PRESENT_64 | PTE_WRITE_64 | PTE_USER_64;  // 用户窗口
    p64_wp_on64(c0);
    // 读回校验：写入真的落地了（读不会 #PF，所以这一步失败是可判定的）
    if (!(pml4[0] & PTE_USER_64) || p64_page64(pdpt[4]) != (uint64_t)(uintptr_t)pd) {
        p64_exp_stage64("A", "map", 3);
        // 只有"确实没挂上"才回收这个 PD 页：挂上了却读回不一致的话，页表里还指着它，
        // 回收会留下悬空项（后面 user64_map_page64 复用同一物理页 -> 页表被踩烂）。
        if (p64_page64(pdpt[4]) != (uint64_t)(uintptr_t)pd) page_free_64(pd);
        return 1;
    }
    p64_exp_stage64("A", "map", 0);

    user64_set_wp_kludge64(1);                                     // 允许挂 PDPTE/PD/PTE（只在本实验里）
    user64_force_available64(1);
    p64_exp_stage64("A", "enter", 0);
    const int rc = p64_exp_try_ring364("cr3expA");
    if (rc == 0) { p64_exp_stage64("A", "ok", 0); g_uefi_exp_a_ok64 = 1; return 0; }
    p64_exp_stage64("A", "fail", (uint64_t)(uint32_t)rc);
    return 1;
}

// ---- 方案 B：自带 PML4 + mov cr3（实验的核心）----
static int p64_uefi_exp_b64() {
    const uint64_t fw_cr3 = p64_rd_cr364();
    const uint64_t* fw = p64_phys64(p64_page64(fw_cr3));
    void* pml4p = page_alloc_64();
    void* pdptp = pml4p ? page_alloc_64() : nullptr;
    if (!pml4p || !pdptp) {
        if (pml4p) page_free_64(pml4p);
        if (pdptp) page_free_64(pdptp);
        p64_exp_stage64("B", "build", 1);
        return 1;
    }
    p64_zero(pml4p, PAGE_SIZE_64);
    p64_zero(pdptp, PAGE_SIZE_64);
    uint64_t* pml4 = p64_phys64((uint64_t)(uintptr_t)pml4p);
    uint64_t* pdpt = p64_phys64((uint64_t)(uintptr_t)pdptp);
    for (int i = 0; i < 512; i++) pml4[i] = fw[i];                 // 内核高半区 + 固件留下的映射
    const uint64_t e0 = fw[0];
    if (!(e0 & PTE_PRESENT_64) || (e0 & 0x80ULL)) {
        page_free_64(pdptp); page_free_64(pml4p);
        p64_exp_stage64("B", "build", 2);
        return 1;
    }
    const uint64_t* fw_pdpt = p64_phys64(p64_page64(e0));
    for (int i = 0; i < 512; i++) pdpt[i] = fw_pdpt[i];            // 前 4GB 恒等映射照抄
    pdpt[4] = 0;                                                   // 用户窗口私有（按需分配）
    pml4[0] = (uint64_t)(uintptr_t)pdptp | (e0 & 0xFFFULL) | PTE_WRITE_64 | PTE_USER_64;
    if (pml4[0] != ((uint64_t)(uintptr_t)pdptp | (e0 & 0xFFFULL) | PTE_WRITE_64 | PTE_USER_64)) {
        page_free_64(pdptp); page_free_64(pml4p);
        p64_exp_stage64("B", "build", 3);
        return 1;
    }
    p64_exp_stage64("B", "build", 0);

    const uint64_t new_cr3 = (uint64_t)(uintptr_t)pml4p;
    p64_exp_stage64("B", "cr3", 0);                                // ★ mov cr3 之前：VMware 若复位，这行是最后一行
    __asm__ volatile("mov %0, %%cr3" ::"r"(new_cr3) : "memory");
    uint64_t got = 0;
    __asm__ volatile("mov %%cr3, %0" : "=r"(got));
    if (p64_page64(got) != new_cr3) {                              // 读回不一致：单 CPU 上不该发生
        __asm__ volatile("mov %0, %%cr3" ::"r"(fw_cr3) : "memory");
        page_free_64(pdptp); page_free_64(pml4p);
        p64_exp_stage64("B", "fail", 4);
        return 1;
    }
    p64_exp_stage64("B", "enter", 0);                              // ★ 能打这行 = 运行期 mov cr3 存活
    user64_set_wp_kludge64(0);                                     // 自带 PML4 都是我们的页：不需要 WP 手法
    user64_force_available64(1);
    const int rc = p64_exp_try_ring364("cr3expB");
    if (rc == 0) {
        p64_exp_stage64("B", "ok", 0);
        g_isolate64  = 1;                                          // ★ 实验成功：隔离模式真的打开
        g_boot_cr364 = new_cr3;                                    // 后续进程从这份 PML4 克隆内核映射
        dbg64_line_begin64();
        dbg64_str("[PROC64] cr3 isolation ON (uefi experiment B verified: per-process cr3 works here)\n");
        dbg64_line_end64();
        return 0;
    }
    p64_exp_stage64("B", "fail", (uint64_t)(uint32_t)rc);
    // 回滚：回到固件 PML4（ring3 没跑起来，别把这个任务留在半成品地址空间里）
    __asm__ volatile("mov %0, %%cr3" ::"r"(fw_cr3) : "memory");
    page_free_64(pdptp);
    page_free_64(pml4p);
    // WP-kludge 恢复成"方案 A 的状态"：A 成功过就还要靠它写共享窗口的页表
    user64_set_wp_kludge64(g_uefi_exp_a_ok64 ? 1 : 0);
    user64_force_available64(g_uefi_exp_a_ok64 ? 1 : 0);
    return 1;
}

static int g_uefi_exp_state64 = 0;    // 0 = 没跑过 1 = 跑过（幂等）
static void p64_uefi_exp_run64() {
    if (g_uefi_exp_state64) return;
    g_uefi_exp_state64 = 1;
    const int a = p64_uefi_exp_a64();
    const int b = p64_uefi_exp_b64();
    dbg64_line_begin64();
    dbg64_str("[PROC64] uefi exp result=");
    dbg64_str((b == 0) ? "B" : (a == 0 ? "A" : "none"));
    dbg64_str(" mode=");
    dbg64_str(g_isolate64 ? "isolated" : "shared");
    dbg64_nl();
    dbg64_line_end64();
}
// 延迟任务入口：先睡 5 秒 —— 保证 [GUI64] ready 已经打出来（实验即使触发 VMware 复位，
// 串口里也已经留下"桌面起来了"这条证据，测试因此能区分"实验失败"与"系统本身起不来"）。
static void p64_uefi_exp_task64(void*) {
    task_sleep64(5000);
    dbg64_line_begin64();
    dbg64_str("[PROC64] uefi exp begin (A: attach into firmware PML4, B: own PML4 + mov cr3)\n");
    dbg64_line_end64();
    p64_uefi_exp_run64();
}
int proc64_uefi_cr3_experiment_start64() {
    if (g_uefi_exp_state64) return 0;
    if (g_isolate64) {                                             // BIOS 路径：本来就隔离，不用实验
        dbg64_line_begin64();
        dbg64_str("[PROC64] uefi exp skipped (boot paging is ours: isolation already on)\n");
        dbg64_line_end64();
        g_uefi_exp_state64 = 1;
        return 0;
    }
    const int tid = task_create64("cr3exp", p64_uefi_exp_task64, nullptr);
    dbg64_line_begin64();
    if (tid < 0) dbg64_str("[PROC64] uefi exp FAILED (task create)\n");
    else {
        dbg64_str("[PROC64] uefi exp task started id=");
        dbg64_dec((uint64_t)tid);
        dbg64_str(" (runs 5s after boot, after GUI ready)\n");
    }
    dbg64_line_end64();
    return (tid < 0) ? -1 : 0;
}
#endif  // PROC64_UEFI_CR3_EXPERIMENT
