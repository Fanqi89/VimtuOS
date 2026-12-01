// mt64.cpp - ★ 本批：线程（clone/CLONE_THREAD）+ 线程退出 + exit_group（实现）
//
// 读完 mt64.h 的一页纸再看这里。本文件只做三件事，做完就交回给既有模块：
//   1) clone(CLONE_VM|CLONE_THREAD) -> **只建任务**（不建进程，见下）；
//   2) 线程从 ring3 回来的收尾（clear_child_tid + FUTEX_WAKE + 摘链 + 退出门控）；
//   3) exit_group：杀同 proc 兄弟 -> 同一个门控。
//
// ★ 三条必须记住的约束（都是本项目踩过的）：
//   1) 帧块必须 kmalloc（理由见 mt64.h 的"帧块为什么必须动态分配"）。静态帧数组按**进程槽位**
//      索引，同进程第二个线程会覆盖第一个的帧。
//   2) 两个线程的 mm_cr3 必须**完全相同**（都填父进程的 p->cr3，不能有谁填 KPTI 的用户表）：
//      task64_load_cr364 有一条"值相同就跳过"的缓存，填不同的值会让每次切换都重载 CR3（昂贵），
//      填**用户表**则会直接把内核换页写错。KPTI 的"进 ring3 换用户表"发生在别处（usermode64）。
//   3) "建任务 -> 绑进程 -> 绑帧块"必须关中断做完（task_create64 建完会变成 SLEEP 一个 tick，
//      但 task_bind_proc64 之前被 PIT 先跑起来的话，线程会看到 proc=nullptr —— 与 proc64 里那条
//      竞态修复同源）。所以三句都在 dbg64_irq_save64() 的窗口里。
//
// 打点格式冻结，见 mt64.h。
#include "mt64.h"
#include "task64.h"      // task_create64 / task_bind_proc64 / task_exit64 / task64_* 原语
#include "proc64.h"      // proc64_current64 / proc64_current_pid64 / proc64_thread_exit64
#include "futex64.h"     // clear_child_tid 的 FUTEX_WAKE + 摘链
#include "mem_64.h"      // kmalloc_64 / kfree_64
#include "debug64.h"     // 串口打点 + dbg64_irq_save64
#include "usermode64.h"  // user64_enter_frame64 / user64_range_ok64
#include "iso64.h"       // SMAP 开窗（ISO64_STAC64/CLAC64）

#ifndef VIMTU_INSTALLER_MEDIA     // 安装介质内核不链 task64/proc64（没有进程、没有 ring3）

// ==================== 线程帧块（从内核堆分配，指针挂 Task64.mt）====================
// 为什么带 ptid/ctid/tid 而不只是 pt_regs64：线程第一次跑起来时（mt64_thread_entry64）只有
// 这一个指针可用 —— clear_child_tid 与 tid 都是"退出那一刻"要用的真值，必须在建线程时就带上。
struct MtFrame64 {
    pt_regs64 f;         // 子线程的 ring3 现场（父帧的拷贝，rax=0、rsp=stack）
    void*     proc;      // 拥有它的进程（只用于打点/防御，真值仍以 TCB 里的为准）
    uint64_t  ctid;      // clear_child_tid 的用户 VA（0 = 没有）
    uint64_t  ptid;      // 父线程要回填 tid 的用户 VA（0 = 没有）
    uint32_t  tid;       // 子 tid（建好后回填）
    uint32_t  pad;       // 显式补齐：将来加字段不许让结构体尺寸悄悄变
};

// 线程入口（任务蹦床 -> 这里 -> ring3 -> 回来 -> 退出）
static void mt64_thread_entry64(void* arg);

// ==================== 小工具：一行打点 ====================
static void mt64_deny64(const char* why) {
    dbg64_line_begin64();
    dbg64_str("[MT] clone deny why=");
    dbg64_str(why ? why : "?");
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== clone(CLONE_VM|CLONE_THREAD) ====================
int64_t mt64_clone_thread64(pt_regs64* r, uint64_t flags, uint64_t stack,
                            uint64_t ptid_va, uint64_t tls, uint64_t ctid_va) {
    if (!r) { mt64_deny64("flags"); return -MT64_EINVAL; }

    // 1) flags 合法性：本入口只处理**线程**（proc64_fork64 负责非线程的 fork 语义）。
    //    CLONE_THREAD 没有 CLONE_VM 在 Linux 里也是非法的（线程必须共享地址空间）。
    if (!(flags & MT64_CLONE_THREAD) || !(flags & MT64_CLONE_VM)) {
        mt64_deny64("flags");
        return -MT64_EINVAL;
    }
    // 2) 子栈：0 = 沿用父的 rsp（允许）；非 0 必须 16 字节对齐（System V ABI 的调用约定）
    if (stack && (stack & 0xFULL)) {
        mt64_deny64("stack");
        return -MT64_EINVAL;
    }

    // 3) 进程上下文：没有它就没有"共享地址空间"可言（内核线程不能 clone 线程）
    Proc64* p = proc64_current64();
    if (!p) return -MT64_ESRCH;
    const int pid = proc64_current_pid64();
    const uint32_t self_tid = task64_current_tid64();

    // 4) 线程数上限（含自己）。口径：task64_proc_threads64 只数**活着**的同 proc 任务
    //    （FREE 空槽与 DEAD 未回收都不算），所以这里读到的是"真在跑的线程数"。
    {
        const int have = task64_proc_threads64(self_tid);
        if (have >= MT64_MAX_THREADS_PER_PROC) {
            dbg64_line_begin64();
            dbg64_str("[MT] clone deny why=limit tid=");
            dbg64_dec((uint64_t)self_tid);
            dbg64_str(" proc=");
            dbg64_dec((uint64_t)pid);
            dbg64_str(" threads=");
            dbg64_dec((uint64_t)have);
            dbg64_nl();
            dbg64_line_end64();
            return -MT64_EAGAIN;
        }
    }

    // 5) 帧块：内核堆分配（理由见 mt64.h）。失败就是 -ENOMEM，绝不退化成"借用父帧"。
    MtFrame64* f = (MtFrame64*)kmalloc_64((uint64_t)sizeof(MtFrame64));
    if (!f) { mt64_deny64("limit"); return -MT64_ENOMEM; }   // 资源不够：打点格式只有 limit/flags/stack
    f->f       = *r;                       // 父线程这一次系统调用的现场（寄存器全拷）
    f->f.rax   = 0;                        // 子线程 clone 返回 0
    f->f.int_no    = 0;                    // 系统调用标记不许带进子帧（否则出口会当 syscall 帧处理）
    f->f.err_code  = 0;
    f->f.gs = SEL64_UDATA; f->f.fs = SEL64_UDATA;
    f->f.es = SEL64_UDATA; f->f.ds = SEL64_UDATA;   // 与 proc64_fork64 的口径完全一致
    if (stack) f->f.rsp = stack;           // 0 = 沿用父的 rsp
    f->proc = p;
    f->ctid = ctid_va;
    f->ptid = ptid_va;
    f->tid  = 0;
    f->pad  = 0;

    // 6) TLS：CLONE_SETTLS 给了 tls 就用它，否则沿用进程的 FS 基址（线程之间默认共享 TLS）
    const uint64_t fs = (tls && (flags & MT64_CLONE_SETTLS)) ? tls : proc64_get_fs_base64();
    // ★ 两个线程的 mm_cr3 必须完全相同：都填 p->cr3（理由见文件头约束 2）。
    const uint64_t cr3 = proc64_current_cr364();

    // 7) 建任务 + 绑进程 + 绑帧块（关中断一次做完，见约束 3）
    int child = -1;
    {
        const uint64_t if0 = dbg64_irq_save64();
        child = task_create64("thr", mt64_thread_entry64, f);
        if (child >= 0) {
            f->tid = (uint32_t)child;
            task_bind_proc64((uint32_t)child, p, cr3, fs);
            task64_bind_mt64((uint32_t)child, f);
        }
        dbg64_irq_restore64(if0);
    }
    if (child < 0) {                       // 任务表满 / 内核栈分配失败（task_create64 已打点）
        kfree_64(f);
        return -MT64_EAGAIN;
    }

    // 8) 父/子的 tid 回填（都在**同一个地址空间**里，直接写即可）：
    //    CLONE_PARENT_SETTID -> 写 ptid（父线程给的那个地址）；
    //    CLONE_CHILD_SETTID  -> 写 ctid（Linux 语义：子线程一出生那里就是它的 tid，
    //                           退出时再由 mt64_exit_tail 清零 + FUTEX_WAKE 1）。
    if (ptid_va && (flags & MT64_CLONE_PARENT_SETTID)) {
        if (user64_range_ok64(ptid_va, 4)) {
            const uint32_t ct = (uint32_t)child;
            ISO64_STAC64();                                  // ★ SMAP：内核写用户页要开窗
            *(volatile uint32_t*)(uintptr_t)ptid_va = ct;
            ISO64_CLAC64();
        }
    }
    if (ctid_va && (flags & MT64_CLONE_CHILD_SETTID)) {
        if (user64_range_ok64(ctid_va, 4)) {
            const uint32_t ct = (uint32_t)child;
            ISO64_STAC64();
            *(volatile uint32_t*)(uintptr_t)ctid_va = ct;
            ISO64_CLAC64();
        }
    }

    dbg64_line_begin64();
    dbg64_str("[MT] clone tid=");
    dbg64_dec((uint64_t)child);
    dbg64_str(" proc=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" threads=");
    dbg64_dec((uint64_t)task64_proc_threads64((uint32_t)child));   // 含新线程自己
    dbg64_str(" stack=0x");
    dbg64_hex64(f->f.rsp);
    dbg64_str(" ctid=0x");
    dbg64_hex64(ctid_va);
    dbg64_nl();
    dbg64_line_end64();
    return (int64_t)child;
}

// ==================== 线程入口（ring3 的去与回）====================
// 与 proc64_task_entry64 同一套手段（user64_enter_frame64），差别只有三处：
//   * 帧来自 MtFrame64（每线程一份），不是进程的 p->frame；
//   * 先把 clear_child_tid 记进 TCB（退出那一刻要用，而那时 MtFrame64 可能已被回收）；
//   * 把自己标成 is_thread（组长是 0），并**不**碰 Proc64 的状态机（进程还活着）。
static void mt64_thread_entry64(void* arg) {
    MtFrame64* f = (MtFrame64*)arg;
    if (!f) task_exit64();                       // 防御：不该发生（建线程时一定给了帧）
    task64_set_thread_flags64(1, 0);             // 1 = 我是 clone 出来的线程；不按组退出
    task64_set_clear_child_tid64(f->ctid);

    // 地址空间自证（幂等）：调度器切过来时已经装过，这里再装一次与 proc64_task_entry64 同源 ——
    //   万一将来有人改了 task_bind_proc64 的调用顺序，这一句能让线程仍然跑在正确的 CR3 上。
    task64_load_cr364(proc64_current_cr364());

    const uint64_t rc = (uint64_t)user64_enter_frame64(&f->f, "thr");
    mt64_thread_exit64((uint32_t)(rc & 0xFFULL));       // 不返回
}

// ==================== 退出的公共尾巴 ====================
// 顺序是硬约束（Linux 语义 + 本项目可观测性）：
//   ① clear_child_tid：**先写 0 再 WAKE**（pthread_join 的判据是"值变成了 0 且被唤醒"；
//      反过来先唤醒、后清零，等待者可能立刻读回旧值又睡回去 —— 那就是 forever）；
//   ② 摘 futex 链（自己可能还挂在别的 uaddr 上：线程被杀时不会走到这里，所以 task64 的
//      回收路径也摘一次 —— 两条路都要有，否则槽位泄漏）；
//   ③ 交给 proc64_thread_exit64 的**统一门控**（others>0 = 只死这个线程；
//      others==0 = 我是最后一个，做完整进程收尾）。门控里会打 [MT] thread exit。
static void mt64_exit_tail64(uint32_t rc) {
    const uint32_t tid = task64_current_tid64();
    const int pid = proc64_current_pid64();
    (void)pid;

    const uint64_t ctid = task64_current_clear_child_tid64();
    if (ctid) {
        int woke = 0;
        if (user64_range_ok64(ctid, 4)) {
            ISO64_STAC64();
            *(volatile uint32_t*)(uintptr_t)ctid = 0;         // ① 先清零
            ISO64_CLAC64();
            woke = (int)futex64_wake64(ctid, 1);              // ① 再唤醒一个等待者
        }
        dbg64_line_begin64();
        dbg64_str("[MT] clear_child_tid tid=");
        dbg64_dec((uint64_t)tid);
        dbg64_str(" va=0x");
        dbg64_hex64(ctid);
        dbg64_str(" wake=");
        dbg64_dec((uint64_t)(woke > 0 ? 1u : 0u));
        dbg64_nl();
        dbg64_line_end64();
    }

    futex64_thread_exit64(tid);                    // ② 摘链（自己）
    proc64_thread_exit64(rc, 0);                   // ③ 门控（内部 task_exit64，不返回）
    task_exit64();                                 // 不可达；防御
}

void mt64_thread_exit64(uint32_t rc) { mt64_exit_tail64(rc); }

void mt64_group_exit64(uint32_t rc) {
    // exit_group 的全部语义都在 proc64_thread_exit64 里（它读 want_group_exit 决定"先杀兄弟"）：
    //   这里只把标志置上，然后走与普通线程退出**完全相同**的尾巴 —— 保证只有一处实现，
    //   也保证 clear_child_tid / futex 摘链在这条路径上不会漏。
    task64_set_want_group_exit64(1);
    mt64_exit_tail64(rc);                          // 不返回
}

// ==================== 启动期自检 ====================
// 只做**不会阻塞、不建任务**的静态检查（boot 期调度器可能还没打开，见 mt64.h 的说明）。
//   bit0 = 线程数上限是 32（这条写死在规格里；改它必须同时想清楚任务槽预算）
//   bit1 = clone flags 两两不同且与 Linux 取值一致（0x100 CLONE_VM / 0x10000 CLONE_THREAD 是硬约定）
//   bit2 = wake 不存在的任务必须是 0（绝不能误唤醒/越界写）
//   bit3 = 当前任务 id 的两条取法一致（task64_current_tid64 是 task_current_id64 的薄封装）
//   bit4 = 当前任务不是线程（idle/kmain 的 is_thread 必须是 0）
int mt64_selftest64() {
    int fail = 0;

    if (MT64_MAX_THREADS_PER_PROC != 32) fail |= 1;
    if ((MT64_MAX_THREADS_PER_PROC * (int)TASK64_STACK_BYTES) > (16 * 1024 * 1024)) fail |= 1;

    if (MT64_CLONE_VM != 0x100ULL || MT64_CLONE_THREAD != 0x10000ULL) fail |= 2;
    if (MT64_CLONE_FS == MT64_CLONE_VM || MT64_CLONE_FILES == MT64_CLONE_FS ||
        MT64_CLONE_SIGHAND == MT64_CLONE_FILES || MT64_CLONE_SETTLS == MT64_CLONE_SIGHAND ||
        MT64_CLONE_PARENT_SETTID == MT64_CLONE_SETTLS ||
        MT64_CLONE_CHILD_CLEARTID == MT64_CLONE_PARENT_SETTID ||
        MT64_CLONE_CHILD_SETTID == MT64_CLONE_CHILD_CLEARTID) fail |= 2;

    if (task64_wake64(0xFFFFFFFEu) != 0) fail |= 4;         // 没有这条任务：必须 0
    if (task64_wake64(0u) != 0) fail |= 4;                  // idle 也不该是 SLEEP

    const uint32_t tid = task64_current_tid64();
    if (tid != 0xFFFFFFFFu) {                               // 有调度器（登记过任务）才检查
        if (tid != task_current_id64()) fail |= 8;
        if (task64_current_is_thread64()) fail |= 16;       // 跑自检的这条是组长/idle
    }

    dbg64_line_begin64();
    dbg64_str("[MT] selftest ");
    dbg64_str(fail == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fail);
    dbg64_nl();
    dbg64_line_end64();
    return fail;
}

#else  // ==================== 安装介质内核：如实不支持 ====================
// 安装介质里没有 task64/proc64（没有进程、没有 ring3），本模块只提供**可链接的空实现**：
// 所有入口返回"没有这个功能"，自检返回 0（不假报 PASS —— 它根本不打点）。
int64_t mt64_clone_thread64(pt_regs64*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) {
    return -MT64_EAGAIN;                     // 没有调度器 = 建不出线程（调用点已判 proc64 是否存在）
}
void mt64_thread_exit64(uint32_t) {}
void mt64_group_exit64(uint32_t) {}
int  mt64_selftest64() { return 0; }
#endif  // VIMTU_INSTALLER_MEDIA
