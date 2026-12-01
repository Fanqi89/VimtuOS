// usermode64.cpp - Vimtu64 用户态（ring3）：用户页映射、进 ring3、退出回到 ring0
//
// ============================ 机制说明（为什么这么做）============================
// 1) 用户 VA 选在 4GiB 以上（USER64_CODE_VA64/STACK_VA64，见 usermode64.h）：
//    前 4GB 是 loader 的恒等映射（内核自己正在用），4GiB 以上在 PML4[0] 里还没有 PDPT
//    项 —— 干净。用户页必须把 PML4E[0]/PDPTE/PDE/PTE 四级都补上并打开 U/S 位，
//    缺任何一级 ring3 都会 #PF。给 PML4E[0] 打开 U/S 不危险：低 4GB 的 PDPTE 仍是
//    U/S=0，ring3 到不了任何内核页。
//
// 2) 进 ring3：手工构造 0xD0 的**用户态 iretq 帧**（格式 = kernel/isr_stubs64.asm 的
//    权威定义）：cs=0x2B、ss=0x23、rflags=0x202（IF=1，用户程序可被 PIT 抢占）、
//    rip=用户入口、rsp=用户栈顶；然后用 task_switch_iret64(帧) 抬栈 iretq。
//    注意 task_switch_iret64 出口只 add rsp,32 跳过 4 个段槽（长模式不能 pop ds/es），
//    但 iretq 弹出的 cs/ss 来自帧里的 0xB0/0xC8 槽 —— 那两个值必须正确。
//
// 3) 回内核（最容易出错的一段，做法与理由）：
//    用户程序用 int 0x80 的 exit(2) 退出。此时 CPU 已经把完整的 5 字用户帧
//    （rip/cs/rflags/rsp/ss）连同桩压的字段放在 TSS.rsp0 指向的内核栈上，所以**不需要**
//    另建"内核返回帧"：直接**改写当前系统调用帧**——rip=user64_resume_tramp64、
//    cs=0x08（内核代码段）、rflags=0x002（IF=0）——然后正常从 isr_handler64 返回，
//    由 isr64_common 的出口 iretq 落到蹦床。这是同特权级（0->0）iretq：只弹
//    rip/cs/rflags，不弹 rsp/ss（与内核 PIT 路径同一行为，既有系统一直这么跑）。
//    蹦床 user64_resume_tramp64 进去时 rsp 落在 syscall 栈帧上方（内核栈内，安全），
//    它立刻 cli + 用进 ring3 前保存的 rsp/callee-saved 复位，再 ret 回到
//    user64_run_blob64 的调用点 —— 保存/恢复的都是真实值，不依赖任何"魔法偏移"，
//    内核继续正常跑（后面 os_boot_path 继续 gui64_run 进桌面）。
//
// 4) 进 ring3 前把 TSS.rsp0 指向当前任务内核栈顶（task_kstack_top_current64）：
//    ring3 里来的中断/系统调用只能由 CPU 用 rsp0 切栈；调度器每次切换任务也会更新它
//    （kernel/task64.cpp）。
//
// 5) EFER.NXE：loader 只置了 LME，没置 NXE。用户栈页要打 PTE.NX（数据页不可执行），
//    所以这里显式打开 NXE（只影响"bit63 的含义"，现有页表项 bit63 全为 0，无副作用）。
//
// 串口打点（自动验收 grep，格式勿改）：
//   [USER64] map code=<va> stack=<va> code_pages=<n> stack_pages=<n>
//   [USER64] enter ring3 entry=<va> rsp=<va>
//   [USER64] back to kernel (ring0)
//   [USER64] selftest PASS / [USER64] selftest FAIL mask=<n>
#include "usermode64.h"
#include "debug64.h"
#include "memlayout64.h"    // ML64_PML4_PHYS（判断"引导期页表是不是我们自己的"）
#include "mem_64.h"       // page_alloc_64 / page_free_64 / PTE_* / PAGE_SIZE_64
#include "syscall64.h"  // g_syscall64_kstack64：SYSCALL 入口的切栈目标（每任务一份，见 u64_set_kernel_stack64）
#include "fb.h"         // ★ A1：用户态绘图演示期间关掉内核侧绘制/提交（fb_kernel_paint64）
#include "task64.h"     // 只为 TASK64_MAX：本文件的用户态保存区/在ring3 位图按任务槽位定容（见 U64_CTX_MAX）
// 页表助手（自己走表）里的 CR3 读法；u64_rd_cr364 在下面定义，这里先用一个前置声明式的小函数。
static inline uint64_t u64_rd_cr364();


// ==================== 用户窗口是否可用（批次 C：UEFI 下必须如实说"不可用"）====================
// 为什么需要这个判断（实测驱动，不是保守起见）：
//   用户窗口要能用，必须往**引导期页表的顶层**写东西（给 PML4[0]/PDPTE/PDE/PTE 打开 U/S —— 见
//   u64_walk64）。BIOS 路径（boot/loader64.asm）那张 PML4（物理 0x40000）是我们自己建的、可写；
//   UEFI 路径（boot/efi/uefi64.c）**不换 CR3**，内核跑在固件当前活动的 PML4 上，而 EDK2 把
//   自己的页表页标成**只读** —— 于是任何"顺手把顶层项打开 U/S"的写入都会立刻 #PF
//   （实测：err=0000000000000003、cr2=0x1F801000，正是固件 PML4 那一页）。
// 结论：UEFI 下**这个用户窗口根本建立不起来**，所以这里如实返回 0，由调用方（os_boot_path /
//   proc64）打一行说明并跳过 ring3 演示，绝不假装成功、更不装作隔离成立。
//   （真正的修法是引导期就把固件页表克隆到自己的页面上再切 CR3 —— 但 VMware EFI 下 mov cr3
//    会立刻复位，见 boot/efi/uefi64.c 的说明；那是引导期的事，本批次不做。）
static int g_user64_avail64 = -1;                 // -1 = 还没判过
int user64_available64() {
    if (g_user64_avail64 >= 0) return g_user64_avail64;
    const uint64_t cr3 = u64_rd_cr364();
    g_user64_avail64 = (cr3 == (uint64_t)ML64_PML4_PHYS) ? 1 : 0;
    dbg64_line_begin64();
    if (g_user64_avail64) {
        dbg64_str("[USER64] user window available (boot paging is ours, cr3=0x");
        dbg64_hex64(cr3);
        dbg64_str(")");
    } else {
        dbg64_str("[USER64] user window NOT available (boot paging is firmware-owned, cr3=0x");
        dbg64_hex64(cr3);
        dbg64_str("): firmware page tables are read-only -> ring3 demos skipped (UEFI path)");
    }
    dbg64_nl();
    dbg64_line_end64();
    return g_user64_avail64;
}
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
// 实验路径专用：proc64 手工把用户窗口挂进"固件活动 PML4"（或用自带 PML4 切过去）之后，
// 由它覆盖上面那条缓存判定 —— 否则启动早期已经判过 0，后面再修好也不会被重新采纳。
void user64_force_available64(int on) {
    if (on) g_user64_avail64 = 1;
    dbg64_line_begin64();
    dbg64_str("[USER64] available overridden by UEFI cr3 experiment -> ");
    dbg64_str(on ? "1 (user window usable)\n" : "0\n");
    dbg64_line_end64();
}
#endif
// ==================== 与汇编桥共享的保存区（批次 C：**每任务一份**）====================
// 为什么改成每任务一份（真缺陷级的设计约束）：
//   原来 g_user64_k_rsp64 / g_user64_k_rbx64 ... 是**单份全局**的，前提是"同时只有一个用户
//   程序在 ring3"。多进程后：任务 A 进 ring3 被 PIT 抢占 -> 任务 B 也进 ring3（覆盖这批全局）
//   -> B 先退出（蹦床复位到 B 的 rsp，没问题）-> 之后 A 退出时蹦床会复位到 **B 的** rsp，
//   也就是从 A 的"退出"跳到 B 的调用栈上继续跑 —— 直接踩烂内核。所以：
//     * 每个任务槽位一份 User64Ctx64（rsp + callee-saved）；
//     * 汇编只认一个指针 g_user64_ctxp64（进 ring3 前由 C 侧按"当前任务槽位"设好，
//       exit 的时候由 user64_exit_to_kernel64 再设一次 —— 同一任务，所以两者必然一致）；
//     * in_ring3 也变成按槽位的位图（多进程时"我这一帧该不该改写"只能问自己）。
// extern "C"：汇编块按名字引用（见下面 user64_enter64/user64_resume_tramp64）。
// 为什么 = TASK64_MAX 而不是写死的 20：保存区是**按任务槽位**下标的（见下面 u64_ctx_bind64），
// 任务表 16 -> 128 之后少一个槽就少一份保存区，越界会被 u64_ctx_slot64 判掉（打点 + 归 0）。
// 为什么不再"+几个兜底"：槽位号来自 task_slot_current64()，它只会返回 [0, TASK64_MAX)；
// 多出来的兜底槽永远不会被用到，只是白占内存（每份 User64Ctx64 = 64 B）。
static const int U64_CTX_MAX = TASK64_MAX;          // == 任务槽数（usermode64.cpp 的保存区容量）
// ★ v0.7.6：末尾加 ret —— 进 ring3 时的返回地址也存进**静态**保存区。
//   为什么必须（真缺陷，断点级实测）：原来蹦床靠 `ret` 从内核栈里弹返回地址，
//   而 exit 之前处理器链可能已经压穿了"入口帧"那块栈：实测子进程
//   execve /hello.elf  时 dev_read_at 的序言 push（r15=0x20 r14=0 r13=0x20 r12=0 rbx=0x40）
//   + ata_wait_* 的 pushf/push rbp 落在入口 rsp 那个槽上 —— 弹出来是 0x40，直接跳飞
//   （[PANIC] cpu exception 6 rip=0x47）。放静态区就与栈深度彻底解耦。
struct User64Ctx64 { uint64_t rsp, rbx, rbp, r12, r13, r14, r15, ret; };
// 任何"回内核"的返回地址都必须 >= 这个值（kernel/linker64.ld 的链接基址）
static const uint64_t U64_KERNEL_TEXT_LO64 = 0xFFFFFFFF80100000ULL;
static User64Ctx64 g_user64_ctx64[U64_CTX_MAX];
extern "C" uint64_t g_user64_ctxp64 = (uint64_t)(uintptr_t)&g_user64_ctx64[0];  // 当前任务的保存区
extern "C" uint64_t g_user64_exit_code64 = 0;  // 最近一次用户 exit(code) 的 code（蹦床写进 rax）
// 是否正处在"用户程序跑在 ring3"的状态：按槽位位图（exit 只对**本任务**这种状态才改写帧）
// ★ 扩容（任务表 16 -> 128）：128 槽 = 4 个字，索引 = slot/32、位 = 1u << (slot%32)。
//   为什么必须拆成 4 个字：原来 1×u32 只覆盖 0..31，槽位 >= 32 时 `1u << 32` 是**未定义行为**
//   （x86 上实际移位量只取低 5 位 -> 32 号槽会去改 0 号槽的位：退出时误清别人的 in_ring3，
//   或者死循环不被识别成"还在 ring3"）。拆字之后 0..127 全覆盖，每个槽一个独立位。
static const int U64_MASK_WORDS64 = (U64_CTX_MAX + 31) / 32;      // 128 槽 -> 4 个字
static uint32_t g_user64_in_ring3_mask64[U64_MASK_WORDS64];
// 槽位 -> 位图里的字与位（唯一口径：置位 / 清位 / 查询 / 回收四处的位运算全部走这两个助手）
static inline uint32_t* u64_mask_word64(int slot) { return &g_user64_in_ring3_mask64[(uint32_t)slot / 32u]; }
static inline uint32_t  u64_mask_bit64 (int slot) { return 1u << ((uint32_t)slot % 32u); }

// 进 ring3 用的用户帧**必须放在调用它的那个任务的内核栈上**（v0.12.21 修）：
//   旧实现是一块静态全局 g_user64_frame64，注释称「iretq 立刻消费所以多任务共用安全」——
//   不成立：从复制完到 user64_enter64 里的 cli 之间还有 NXE 开关、内核栈设置和一串
//   串口打印，PIT 抢占能让另一个任务把同一块覆盖掉，结果本任务弹回**别人**的
//   rip/rsp（两个线程同时第一次进 ring3 时必现）。现在三个入口各自用栈上的
//   pt_regs64，iretq 消费的是自己那份，天然隔离。

extern "C" uint64_t user64_enter64(uint64_t next_frame);   // 不返回：exit 后从 call 之后继续
extern "C" void     user64_resume_tramp64();               // 由被改写的 syscall 帧 iretq 落到这里
// task64.cpp 提供（安装程序内核不链它 -> weak 引用，见下面对每个引用的判空）
extern "C" uint64_t task_kstack_top_current64() __attribute__((weak));
extern "C" uint64_t task_syscall_stack_top64()  __attribute__((weak));
extern "C" int      task_slot_current64()       __attribute__((weak));

// 当前任务槽位（0 = 任务 0 / 没有调度器）。多进程的"每任务一份"就靠它。
// ★ 越界**不再静默归 0**：先打一条日志（只打一次，防刷屏）再归 0。
//   为什么归 0 而不是返回 -1：四个调用方（u64_ctx_bind64 / 置位 / 清位 / 查询）都拿它直接当下标，
//   返回 -1 会把一次越界立刻变成野写；归 0 = 退化到"任务 0 的那份静态保存区"，
//   与没有调度器时逐字相同，而日志已经把事故现场（越界的槽号 + 上界）留下来了。
//   正常情况下这条日志**不该出现**：槽号来自 task_slot_current64()，上界 = TASK64_MAX = U64_CTX_MAX。
static int g_user64_slot_warn64 = 0;      // 越界日志只打一次
static int u64_ctx_slot64() {
    if (!task_slot_current64) return 0;
    const int s = task_slot_current64();
    if (s >= 0 && s < U64_CTX_MAX) return s;
    if (!g_user64_slot_warn64) {
        g_user64_slot_warn64 = 1;
        dbg64_line_begin64();
        dbg64_str("[USER64] ctx slot OUT OF RANGE slot=");
        dbg64_dec(s < 0 ? (uint64_t)0xFFFFFFFFu : (uint64_t)(uint32_t)s);   // 负槽位打 0xFFFFFFFF，如实
        dbg64_str(" max=");
        dbg64_dec((uint64_t)U64_CTX_MAX);
        dbg64_str(" -> fallback slot 0（任务槽数与 U64_CTX_MAX 不一致，见 usermode64.cpp）\n");
        dbg64_line_end64();
    }
    return 0;
}
// 把汇编用的保存区指针指向当前任务那一份（进 ring3 前 / exit 改写帧前各一次）
static void u64_ctx_bind64() { g_user64_ctxp64 = (uint64_t)(uintptr_t)&g_user64_ctx64[u64_ctx_slot64()]; }

// ★ A3：ring3 的 SSE 开关（只做一次；CR4 是全局寄存器，开了就一直有效）。
//   为什么需要：musl 的默认静态构建（libc.a）里大量用了 SSE —— 编译器自动向量化出来的
//   `movaps/xorps/movups`（__init_libc 清 auxv 数组、mallocng 清元数据、open 保存 xmm…）。
//   长模式启动只设了 CR4.PAE（见 boot/loader64.asm 的 lm64 入口），CR4.OSFXSR=0 时 ring3
//   执行任何 SSE 指令 = #UD（实测症状：musl 程序跑到 malloc 就 `[PANIC] cpu exception 6`，
//   rip 指向一条 movaps）。所以进 ring3 之前必须打开 CR4.OSFXSR/OSXMMEXCPT 并清 CR0.EM/TS。
//   ★ 如实标注的边界：**没有 FPU/xmm 上下文切换**（kernel/switch64.asm 不保存 xmm 寄存器），
//     所以只保证"同一进程内 SSE 状态连续"；两个进程同时用 SSE 会互相污染。本轮唯一使用者
//     是启动期那个 musl 程序（单进程），见 docs/应用层与系统调用说明.md 的"musl（A3 第一步）"。
//   打点（只打一次，留现场证据）：[USER64] fpu sse=1 cr4=… cr0=…
static void u64_fpu_enable64() {
    static int done = 0;
    if (done) return;
    done = 1;
    uint64_t cr0 = 0, cr4 = 0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((uint64_t)0x4u | (uint64_t)0x8u);     // CR0.EM=0（SSE/FP 指令不 #UD）、CR0.TS=0（不做惰性切换）
    __asm__ volatile("mov %0, %%cr0" :: "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= ((uint64_t)1u << 9) | ((uint64_t)1u << 10);   // CR4.OSFXSR=1 + CR4.OSXMMEXCPT=1
    __asm__ volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
    dbg64_line_begin64();
    dbg64_str("[USER64] fpu sse=1 cr4=");
    dbg64_hex64(cr4);
    dbg64_str(" cr0=");
    dbg64_hex64(cr0);
    dbg64_str(" (ring3 可使用 SSE/SSE2；无 FPU 上下文切换，如实标注)\n");
    dbg64_line_end64();
}
// 置位 / 清位 / 查询：全部走 u64_mask_word64 + u64_mask_bit64（slot/32 + 1u<<(slot%32)）。
// 为什么不再 `1u << slot`：槽位 32..127 在 32 位字上是未定义移位（见上面位图那段），必须按字散开。
static inline void u64_in_ring3_set64(int on) {
    const int      slot = u64_ctx_slot64();
    const uint32_t bit  = u64_mask_bit64(slot);
    uint32_t*      w    = u64_mask_word64(slot);
    if (on) *w |= bit; else *w &= ~bit;
}
static inline bool u64_in_ring3_get64() {
    const int slot = u64_ctx_slot64();
    return (*u64_mask_word64(slot) & u64_mask_bit64(slot)) != 0;
}

// ==================== 槽位回收（给 task64 的回收/强杀路径调用）====================
// 缺陷与修法见 usermode64.h 的同名声明。三条不可少的动作：
//   1) 清 in_ring3 位（不这么做，复用该槽的新任务就是 reason=2 进不去）；
//   2) 清每任务保存区（rsp/callee-saved）—— 死任务永远不会再读它，但留着脏数据没有意义，
//      也会让"槽位到底干净不干净"这件事无从核对；
//   3) 如果汇编指针 g_user64_ctxp64 正好指着这一槽，就把它挪回 0 号槽（防御：任何后续
//      误用都指向一块静态内存，而不是某个已被 memset 的任务状态）。
// 调用时机关中断（task_drain_reap 的临界区）/ 单 CPU：位图与保存区的读改写不会被并发穿插。
extern "C" void user64_slot_release64(int slot) {
    if (slot < 0 || slot >= U64_CTX_MAX) return;
    const uint32_t bit = u64_mask_bit64(slot);            // 128 槽 = 4 个字：先定位到 slot/32 那个字
    uint32_t* const mw = u64_mask_word64(slot);           // 名字避开下面保存区清零用的 w
    const bool was_in_ring3 = (*mw & bit) != 0;
    *mw &= ~bit;
    uint64_t* w = (uint64_t*)&g_user64_ctx64[slot];
    for (uint32_t i = 0; i < (uint32_t)(sizeof(User64Ctx64) / sizeof(uint64_t)); i++) w[i] = 0;
    if (g_user64_ctxp64 == (uint64_t)(uintptr_t)&g_user64_ctx64[slot]) {
        g_user64_ctxp64 = (uint64_t)(uintptr_t)&g_user64_ctx64[0];
    }
    fb_kernel_paint64(1);                   // ★ A1：被 kill 的绘图演示也要把内核绘制恢复（否则屏幕不再更新）
    if (was_in_ring3) {                         // 只有真的清掉脏位才打点（正常退出/普通任务不打）
        dbg64_line_begin64();
        dbg64_str("[USER64] slot release slot=");
        dbg64_dec((uint64_t)slot);
        dbg64_str(" in_ring3=1 -> cleared\n");
        dbg64_line_end64();
    }
}

// ==================== 进出 ring3 的汇编桥 ====================
// 只能写在文件作用域的 asm 块里：这两段是"半个函数"的跳转目标，C++ 表达不出来。
//   user64_enter64(rdi = 目标帧)：保存内核继续点（rsp + callee-saved）后跳 task_switch_iret64。
//   user64_resume_tramp64       ：复位栈/寄存器后 jmp 到静态保存区里的返回地址
//                                 （v0.7.6 起不再从内核栈 ret），回到 user64_run_blob64 /
//                                 user64_enter_frame64 的调用点。
__asm__(
".text\n"
".globl user64_enter64\n"
".type user64_enter64,@function\n"
"user64_enter64:\n"
"    cli\n"                                     // 保存期间不能被 PIT 抢占（下面写同一批全局）
"    movq g_user64_ctxp64(%rip), %rax\n"          // ★ 每任务一份的保存区（C 侧已按槽位设好）
"    movq %rbx, 8(%rax)\n"
"    movq %rbp, 16(%rax)\n"
"    movq %r12, 24(%rax)\n"
"    movq %r13, 32(%rax)\n"
"    movq %r14, 40(%rax)\n"
"    movq %r15, 48(%rax)\n"
"    movq (%rsp), %rcx\n"                       // ★ v0.7.6：返回地址存进**静态**保存区
"    movq %rcx, 56(%rax)\n"
"    leaq 8(%rsp), %rcx\n"                      // 弹掉返回地址后的 rsp（= call 已返回 的状态）
"    movq %rcx, 0(%rax)\n"                      // rsp 最后写（rax 被上面用掉；帧里的 rax 另行弹出）
"    jmp task_switch_iret64\n"                  // 不返回：按 rdi 指向的帧 iretq（可切到 ring3）
".size user64_enter64, .-user64_enter64\n"
".globl user64_resume_tramp64\n"
".type user64_resume_tramp64,@function\n"
"user64_resume_tramp64:\n"                       // 入口处 cs=0x08（内核），rsp 在内核栈内但不保证位置
"    cli\n"
"    movw $0x10, %ax\n"
"    movw %ax, %ss\n"                            // 恢复内核 SS（长模式下基址无意义，只为与 entry64 一致）
"    movq g_user64_ctxp64(%rip), %rax\n"          // ★ 同一份保存区（exit 前 C 侧刚设过；IF=0 期间不会被换）
"    movq 0(%rax), %rsp\n"                       // ★ 复位到进 ring3 前的内核栈
"    movq 8(%rax), %rbx\n"
"    movq 16(%rax), %rbp\n"
"    movq 24(%rax), %r12\n"
"    movq 32(%rax), %r13\n"
"    movq 40(%rax), %r14\n"
"    movq 48(%rax), %r15\n"
"    movq 56(%rax), %rcx\n"                      // ★ v0.7.6：返回地址取自静态保存区（不再从栈里 ret）
"    movq g_user64_exit_code64(%rip), %rax\n"    // 返回值 = 退出码（C 侧同时用返回值，见 enter_at64）
"    sti\n"                                      // 栈已复位，可以开中断
"    jmp *%rcx\n"                                // 等价于 ret，但内核栈被压穿也不受影响
".size user64_resume_tramp64, .-user64_resume_tramp64\n"
);

// ==================== 页表助手（自己走表）====================
// 注意：kernel/mem_64.h 里的 map_page_64 / pml4_set_entry_64 / pt_set_entry_64 ... 只有
// **声明**没有实现（恒等映射时代留下的接口），引用它们会链接失败；所以这里自己走四级表。
// 恒等映射：页池地址（物理）可以直接解引用（< 4GB，PDPTE[0..3] 的 2MB 大页映射）。
static const uint64_t U64_PS = 0x80;      // PDPTE/PDE 的 PS 位（大页）
static const uint64_t U64_TBL_FLAGS = PTE_PRESENT_64 | PTE_WRITE_64 | PTE_USER_64;  // 中间层统一 P|RW|US

static inline uint64_t u64_rd_cr364() {
    uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v;
}
static inline void u64_flush_tlb64() {                       // 重载 CR3：清 TLB + 分页结构缓存
    __asm__ volatile("mov %0, %%cr3" : : "r"(u64_rd_cr364()) : "memory");
}
static inline void u64_invlpg64(uint64_t va) {
    __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
}
static inline uint64_t* u64_tbl64(uint64_t phys) { return (uint64_t*)(uintptr_t)phys; }
static inline void u64_zero_page64(void* p) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < PAGE_SIZE_64; i++) b[i] = 0;
}

// ==================== UEFI CR3 实验：允许写"固件只读"页表页（编译期开关，默认关）====================
// 背景：UEFI 路径下内核跑在**固件当前活动的 PML4** 上，EDK2 把页表页标成只读 —— 任何
//   "顺手把顶层项打开 U/S"的写都会 #PF err=3（cr2 = 固件 PML4）。引导期挂高半区映射时用的
//   手法是**临时清 CR0.WP**（见 boot/efi/uefi64.c）。这里把同一手法做成可开关的页表写包装：
//   开启（user64_set_wp_kludge64(1)）后，u64_walk64 的每一次页表写都包在
//   "保存 CR0 -> WP=0 -> 写 -> 恢复 CR0" 里；关闭时是**零开销**的空操作（默认构建就是它）。
// ★ 安全说明（必须写进文档）：WP=0 的窗口里 ring0 写任何只读页都不会 #PF，所以窗口要尽量短
//   （只有一条 8 字节的页表项写），且只在**实验路径**里开、用完立刻关。
#if defined(PROC64_UEFI_CR3_EXPERIMENT) && (PROC64_UEFI_CR3_EXPERIMENT == 1)
static int g_u64_wp_kludge64 = 0;
void user64_set_wp_kludge64(int on) { g_u64_wp_kludge64 = on ? 1 : 0; }
static inline uint64_t u64_cr0_get64() { uint64_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void u64_cr0_set64(uint64_t v) { __asm__ volatile("mov %0, %%cr0" ::"r"(v) : "memory"); }
static inline uint64_t u64_wp_enter64() {
    const uint64_t c0 = u64_cr0_get64();
    if (g_u64_wp_kludge64) u64_cr0_set64(c0 & ~0x10000ULL);      // CR0.WP = 0
    return c0;
}
static inline void u64_wp_leave64(uint64_t c0) { if (g_u64_wp_kludge64) u64_cr0_set64(c0); }
#else
static inline uint64_t u64_wp_enter64() { return 0; }
static inline void u64_wp_leave64(uint64_t) {}
#endif

// 走到 va 的叶子 PTE。alloc=1 时按需分配缺失的 PD/PT（页表页**不回收**，见 run_blob 收尾说明）。
// 返回 nullptr：PML4 项不存在 / 撞上大页 / 需要分配但页池空了。
static uint64_t* u64_walk64(uint64_t va, int alloc) {
    uint64_t* pml4 = u64_tbl64(u64_rd_cr364() & ~0xFFFULL);
    const uint64_t i4 = (va >> 39) & 0x1FF, i3 = (va >> 30) & 0x1FF,
                   i2 = (va >> 21) & 0x1FF, i1 = (va >> 12) & 0x1FF;

    uint64_t e = pml4[i4];
    if (!(e & PTE_PRESENT_64)) return nullptr;      // 顶层项必须存在（实验路径由 proc64 先挂好）
    // ★ 顶层打开 U/S：低 4GB 的 PDPTE 仍是 U/S=0，所以不扩大 ring3 的可达范围
    if ((e & (PTE_WRITE_64 | PTE_USER_64)) != (PTE_WRITE_64 | PTE_USER_64)) {
        const uint64_t c0 = u64_wp_enter64();
        pml4[i4] = e | PTE_WRITE_64 | PTE_USER_64;
        u64_wp_leave64(c0);
        u64_flush_tlb64();
    }
    uint64_t* pdpt = u64_tbl64(pml4[i4] & ~0xFFFULL);
    e = pdpt[i3];
    if (e & PTE_PRESENT_64) {
        if (e & U64_PS) return nullptr;                  // 1GiB 大页：用户窗口不该出现
        if ((e & (PTE_WRITE_64 | PTE_USER_64)) != (PTE_WRITE_64 | PTE_USER_64)) {
            const uint64_t c0 = u64_wp_enter64();
            pdpt[i3] = e | PTE_WRITE_64 | PTE_USER_64;
            u64_wp_leave64(c0);
        }
    } else {
        if (!alloc) return nullptr;
        void* np = page_alloc_64();
        if (!np) return nullptr;
        u64_zero_page64(np);
        const uint64_t c0 = u64_wp_enter64();
        pdpt[i3] = (uint64_t)(uintptr_t)np | U64_TBL_FLAGS;
        u64_wp_leave64(c0);
    }
    uint64_t* pd = u64_tbl64(pdpt[i3] & ~0xFFFULL);
    e = pd[i2];
    if (e & PTE_PRESENT_64) {
        if (e & U64_PS) return nullptr;                  // 2MB 大页：同上
        if ((e & (PTE_WRITE_64 | PTE_USER_64)) != (PTE_WRITE_64 | PTE_USER_64)) {
            const uint64_t c0 = u64_wp_enter64();
            pd[i2] = e | PTE_WRITE_64 | PTE_USER_64;
            u64_wp_leave64(c0);
        }
    } else {
        if (!alloc) return nullptr;
        void* np = page_alloc_64();
        if (!np) return nullptr;
        u64_zero_page64(np);
        const uint64_t c0 = u64_wp_enter64();
        pd[i2] = (uint64_t)(uintptr_t)np | U64_TBL_FLAGS;
        u64_wp_leave64(c0);
    }
    uint64_t* pt = u64_tbl64(pd[i2] & ~0xFFFULL);
    return &pt[i1];
}

// ==================== 给 syscall64 / elf64 用的页级原语 ====================
// 说明见 usermode64.h。这里只是把上面的静态页表助手包一层，保证"用户窗口/权限位"只有一套实现。
//
// ★ 权限位掩码（踩过的坑，别改回去）：PTE 的低 12 位就是权限位（P/W/U/PWT/PCD/A/D/G），
//   高位里只有 bit63(NX) 是权限，中间 bit12..51 是物理地址位。两个助手各自只做一件事：
//     u64_leaf_keep64(f)  = f 的权限位（低 12 位 + NX）——"这次要设成什么权限"；
//     u64_phys_bits64(p)  = p 的物理地址位（**不含** NX）——"别把物理地址写坏"。
//   ★ A3 下半修的真缺陷：原来取物理地址写的是 `*pte & ~0xFFFULL`。那是个 64 位取反，
//   **bit63(NX) 会留下来**，于是 mmap 给用户页打上的 NX 在 mprotect(PROT_EXEC) 之后清不掉
//   （系统调用返回 0"成功"，页却还是 NX）。症状：动态链接器把 .so 代码段 mprotect 成 R|X
//   之后一执行就 #PF err=0x15（P=1,U=1,I/D=1 = 取指撞 NX 页）——ld.so 完全跑不起来。
//   同一个坑 user64_unmap_page64 早踩过并修好（那里写着"不能用 ~0xFFFULL"），这两处漏了。
static inline uint64_t u64_leaf_keep64(uint64_t leaf_flags) {
    return (leaf_flags & 0xFFFULL) | (leaf_flags & PTE_NX_64);
}
static inline uint64_t u64_phys_bits64(uint64_t pte) {
    return pte & 0x000FFFFFFFFFF000ULL;                          // 只取 bit12..51（物理地址）
}
// A1/A4-2b-2：这个 VA 是否落在"用户区"（用户窗口 4GiB..4GiB+16MiB，或 FB 映射区 5GiB..+40MiB）。
// 页级原语的**唯一**范围判据：加一个用户区就只改这里，别在各个调用点各写一份。
static inline bool u64_va_in_user_area64(uint64_t va) {
    if (va >= USER64_CODE_VA64 && va < USER64_CODE_VA64 + USER64_WINDOW_BYTES64) return true;
    if (va >= USER64_FB_VA64 && va < USER64_FB_VA64 + USER64_FB_BYTES64) return true;
    return false;
}

// ★ v0.10.2（帧预算）：只走到 **PD** 那一级，返回 PD 项本身的指针。
//   为什么单独一个走查：2 MiB 大页要写的是 **PD 项**（PS=1），而 u64_walk64 会继续建 PT。
//   语义（与 u64_walk64 保持一致，只是少一层）：
//     * PML4 项必须已存在（用户窗口由 proc64 挂好），缺 U/S 就补；
//     * PDPT 项缺就分配 PD 表（alloc=1 时），否则返回 nullptr；
//     * **PD 项不在这里判断**——已存在 4 KiB 页表还是空的，由调用方决定写什么。
static uint64_t* u64_pd_slot64(uint64_t va, int alloc) {
    uint64_t* pml4 = u64_tbl64(u64_rd_cr364() & ~0xFFFULL);
    const uint64_t i4 = (va >> 39) & 0x1FF, i3 = (va >> 30) & 0x1FF, i2 = (va >> 21) & 0x1FF;
    uint64_t e = pml4[i4];
    if (!(e & PTE_PRESENT_64)) return nullptr;
    if ((e & (PTE_WRITE_64 | PTE_USER_64)) != (PTE_WRITE_64 | PTE_USER_64)) {
        const uint64_t c0 = u64_wp_enter64();
        pml4[i4] = e | PTE_WRITE_64 | PTE_USER_64;
        u64_wp_leave64(c0);
        u64_flush_tlb64();
    }
    uint64_t* pdpt = u64_tbl64(pml4[i4] & ~0xFFFULL);
    e = pdpt[i3];
    if (e & PTE_PRESENT_64) {
        if (e & U64_PS) return nullptr;                           // 1 GiB 大页：用户窗口不该出现
        if ((e & (PTE_WRITE_64 | PTE_USER_64)) != (PTE_WRITE_64 | PTE_USER_64)) {
            const uint64_t c0 = u64_wp_enter64();
            pdpt[i3] = e | PTE_WRITE_64 | PTE_USER_64;
            u64_wp_leave64(c0);
        }
    } else {
        if (!alloc) return nullptr;
        void* np = page_alloc_64();
        if (!np) return nullptr;
        u64_zero_page64(np);
        const uint64_t c0 = u64_wp_enter64();
        pdpt[i3] = (uint64_t)(uintptr_t)np | U64_TBL_FLAGS;
        u64_wp_leave64(c0);
    }
    uint64_t* pd = u64_tbl64(pdpt[i3] & ~0xFFFULL);
    return &pd[i2];
}

// ★ v0.10.2（帧预算）：2 MiB 大页映射。两条硬件前提，任一不满足就如实拒绝：
//   ① va 与 phys 都 2 MiB 对齐；② 整块落在 4 GiB 恒等直映区内（内核只直映 0..4 GiB）。
//   若该 VA 已经有 4 KiB 页表（PS=0），**不覆盖**、如实失败——把两种页混在同一 2 MiB 里
//   会得到"一半新一半旧"的映射，比失败更难查。
int user64_map_phys_2mb64(uint64_t va, uint64_t phys, uint64_t leaf_flags) {
    if (va & (PAGE_SIZE_2MB_64 - 1)) return 0;
    if (phys & (PAGE_SIZE_2MB_64 - 1)) return 0;
    if (!u64_va_in_user_area64(va)) return 0;
    if (phys + PAGE_SIZE_2MB_64 > 0x100000000ULL) return 0;
    uint64_t* pde = u64_pd_slot64(va, 1);
    if (!pde) return 0;
    if ((*pde & PTE_PRESENT_64) && !(*pde & PTE_2MB_64)) return 0;
    const uint64_t c0 = u64_wp_enter64();
    *pde = phys | u64_leaf_keep64(leaf_flags) | PTE_PRESENT_64 | PTE_2MB_64;
    u64_wp_leave64(c0);
    u64_invlpg64(va);
    return 1;
}

int user64_unmap_2mb64(uint64_t va) {
    if (va & (PAGE_SIZE_2MB_64 - 1)) return 0;
    uint64_t* pde = u64_pd_slot64(va, 0);
    if (!pde || !(*pde & PTE_PRESENT_64) || !(*pde & PTE_2MB_64)) return 0;
    const uint64_t c0 = u64_wp_enter64();
    *pde = 0;
    u64_wp_leave64(c0);
    u64_invlpg64(va);
    return 1;
}

int user64_map_page64(uint64_t va, uint64_t leaf_flags, int alloc, uint64_t* out_phys) {
    if (va & 0xFFFULL) return 0;                                          // 必须页对齐
    if (!u64_va_in_user_area64(va)) return 0;                             // 用户窗口 或 A1 的 FB 映射区
    uint64_t* pte = u64_walk64(va, alloc ? 1 : 0);
    if (!pte) return 0;
    const uint64_t keep = u64_leaf_keep64(leaf_flags);
    if (*pte & PTE_PRESENT_64) {                                          // 已映射：复用物理页，只改权限
        const uint64_t phys = u64_phys_bits64(*pte);                      // ★ 不能 & ~0xFFFULL（会留下 NX）
        *pte = phys | keep | PTE_PRESENT_64;
        if (out_phys) *out_phys = phys;
        return 1;
    }
    if (!alloc) return 0;
    void* p = page_alloc_64();
    if (!p) return 0;
    u64_zero_page64(p);                                                   // 新页清零（ELF 的 .bss/栈都靠这条）
    *pte = ((uint64_t)(uintptr_t)p & 0x000FFFFFFFFFF000ULL) | keep | PTE_PRESENT_64;
    if (out_phys) *out_phys = (uint64_t)(uintptr_t)p;
    return 1;
}

// ==================== A1：把**指定物理页**映射进用户地址空间（显存/后备缓冲共享）====================
// 与 user64_map_page64 的分工：这里**不分配物理页**（页是内核的，用户只是"另一份可读写映射"），
// 也因此**不负责回收** —— 调用方（syscall64 的 fb_map）只把 fb_surface_phys64() 给的物理页挂上去。
int user64_map_phys_page64(uint64_t va, uint64_t phys, uint64_t leaf_flags) {
    if ((va & 0xFFFULL) || (phys & 0xFFFULL)) return 0;                   // 两个都必须页对齐
    if (!u64_va_in_user_area64(va)) return 0;                             // 越出用户区：拒绝
    if (phys >= 0x100000000ULL) return 0;                                 // 只映射恒等直映区（<4GB）的物理页
    uint64_t* pte = u64_walk64(va, 1);                                    // 1 = 缺 PD/PT 就分配（页表页）
    if (!pte) return 0;
    *pte = (phys & 0x000FFFFFFFFFF000ULL) | u64_leaf_keep64(leaf_flags) | PTE_PRESENT_64;
    return 1;
}

// ★ 唯一"改权限"的落点（mprotect / ELF 装载收紧权限都走它）。物理地址位与权限位必须
//   分开取：`~0xFFFULL` 会留下 bit63(NX)，于是"清 NX"永远清不掉（详见上面 u64_phys_bits64
//   的说明；A3 下半的动态链接就是被这条挡住的）。
int user64_remap_flags64(uint64_t va, uint64_t leaf_flags) {
    uint64_t* pte = u64_walk64(va, 0);
    if (!pte || !(*pte & PTE_PRESENT_64)) return 0;
    *pte = u64_phys_bits64(*pte) | u64_leaf_keep64(leaf_flags) | PTE_PRESENT_64;
    return 1;
}

uint64_t user64_unmap_page64(uint64_t va) {
    // ★ v0.10.2：2 MiB 大页不能按 4 KiB 拆 —— 如实拒绝（否则会把 PTE 写进大页的物理页里）
    {
        uint64_t* pde = u64_pd_slot64(va, 0);
        if (pde && (*pde & PTE_PRESENT_64) && (*pde & PTE_2MB_64)) return 0;
    }
    uint64_t* pte = u64_walk64(va, 0);
    if (!pte || !(*pte & PTE_PRESENT_64)) return 0;
    // ★ 只取物理地址位（bit12..51）：不能用 ~0xFFFULL —— 它会留下 bit63(NX)，
    //   于是调用方拿到一个"非规范地址"再去 page_free_64，等于把野指针交给页池
    //   （栈/mmap/brk 页都带 NX，这条路径每次都会踩）。
    const uint64_t phys = *pte & 0x000FFFFFFFFFF000ULL;
    *pte = 0;
    u64_invlpg64(va);
    return phys;
}

void user64_paging_sync64() { u64_flush_tlb64(); }
// ---- 进 ring3 前的内核栈：TSS.rsp0（ring3 中断/异常）与 SYSCALL 入口栈 ----
// 两者不能共用同一块内存：中断帧压在 [rsp0-0xD0, rsp0)，而 SYSCALL 入口也自己压 0xD0 的帧，
// 一旦共用就会互相覆盖 rip/cs/rsp 槽（既有模块为此开过一个全局专用栈）。
// 批次 C 起每个任务都有**自己**的 syscall 栈（= 自己内核栈顶下方 4KB，见 task64.cpp），
// 因为多进程下每个任务都可能阻塞在系统调用里（例如父进程在 wait4 里等子进程）。
static void u64_set_kernel_stack64() {
    uint64_t rsp0 = 0x80000;                                             // 兜底：与 tss_init64/task64 任务 0 一致
    if (task_kstack_top_current64) rsp0 = task_kstack_top_current64();
    tss_set_rsp0(rsp0);
    if (task_syscall_stack_top64) {
        const uint64_t sk = task_syscall_stack_top64();
        if (sk) g_syscall64_kstack64 = sk;                                // SYSCALL 入口的切栈目标
    }
}

static bool u64_map64(uint64_t va, uint64_t phys, uint64_t leaf_flags) {
    uint64_t* pte = u64_walk64(va, 1);
    if (!pte) return false;
    *pte = (phys & ~0xFFFULL) | leaf_flags | PTE_PRESENT_64;
    return true;
}

static void u64_unmap64(uint64_t va) {
    uint64_t* pte = u64_walk64(va, 0);
    if (!pte) return;
    *pte = 0;
    u64_invlpg64(va);
}

// 该 VA 是否是"已映射且 ring3 可访问"的用户页（四级都要 present + U/S，且不能是大页）
static bool u64_page_is_user64(uint64_t va) {
    const uint64_t* pml4 = u64_tbl64(u64_rd_cr364() & ~0xFFFULL);
    uint64_t e = pml4[(va >> 39) & 0x1FF];
    if (!(e & PTE_PRESENT_64) || !(e & PTE_USER_64)) return false;
    const uint64_t* pdpt = u64_tbl64(e & ~0xFFFULL);
    e = pdpt[(va >> 30) & 0x1FF];
    if (!(e & PTE_PRESENT_64) || !(e & PTE_USER_64) || (e & U64_PS)) return false;
    const uint64_t* pd = u64_tbl64(e & ~0xFFFULL);
    e = pd[(va >> 21) & 0x1FF];
    if (!(e & PTE_PRESENT_64) || !(e & PTE_USER_64)) return false;
    if (e & PTE_2MB_64) return true;                 // ★ v0.10.2：PS=1 的 PD 项**就是叶子**（2 MiB 大页）
    const uint64_t* pt = u64_tbl64(e & ~0xFFFULL);
    e = pt[(va >> 12) & 0x1FF];
    if (!(e & PTE_PRESENT_64) || !(e & PTE_USER_64)) return false;
    return true;
}

uint64_t user64_page_flags64(uint64_t va) {
    // ★ v0.10.2：大页要单独取（否则 u64_walk64 会把大页的物理地址当成 PT 去读）
    {
        uint64_t* pde = u64_pd_slot64(va, 0);
        if (pde && (*pde & PTE_PRESENT_64) && (*pde & PTE_2MB_64)) return u64_leaf_keep64(*pde);
    }
    uint64_t* pte = u64_walk64(va, 0);
    if (!pte) return 0;
    // ★ 低 12 位就是权限位（P/W/U/...），bit63 是 NX；中间是物理地址位（不外泄）。
    //   这里踩过一次：写成 & ~0xFFF 会把 P|U 全滤掉，调用方就以为"没映射/权限不对"。
    return u64_leaf_keep64(*pte);
}

int user64_page_is_user_ok64(uint64_t va) { return u64_page_is_user64(va) ? 1 : 0; }

// ★ 本批（Linux 应用）：首适配地找连续空闲区间（见 usermode64.h 的说明）。
//   实现要点（为什么这样写）：
//     * 逐页问页表（u64_page_is_user64）而不是查"记账表" —— 映射的真实来源是页表，
//       映像/解释器/上一轮 mmap 留下的页都能被如实看见；
//     * 页表页本身不限量（u64_walk64 会按需建中间层），所以只是读，不分配；
//     * 上界停在 DEV/SHM 窗下沿（它们里面的页是设备 BAR/shm 共享页，绝不能当成"空闲"）。
uint64_t user64_find_free64(uint64_t hint, uint64_t bytes) {
    if (bytes == 0) return 0;
    const uint64_t n = (bytes + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1);
    const uint64_t top = USER64_LOADER_BIG_TOP_VA64;
    uint64_t a = (hint >= USER64_MMAP_VA64) ? ((hint + PAGE_SIZE_64 - 1) & ~((uint64_t)PAGE_SIZE_64 - 1))
                                            : USER64_MMAP_VA64;
    if (a < USER64_MMAP_VA64) a = USER64_MMAP_VA64;
    while (a + n <= top) {
        uint64_t b = a;
        while (b < a + n && !u64_page_is_user64(b)) b += PAGE_SIZE_64;
        if (b >= a + n) return a;                            // 整段都空
        a = b + PAGE_SIZE_64;                                // 撞到已映射页：从它后面接着找
    }
    if (hint > USER64_MMAP_VA64) return user64_find_free64(0, bytes);   // 从 hint 起没找到：从头再找一遍
    return 0;
}

// ==================== EFER.NXE ====================
static void u64_enable_nxe64() {
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080u));
    if (lo & (1u << 11)) return;                        // EFER.NXE 已开
    lo |= (1u << 11);
    __asm__ volatile("wrmsr" : : "c"(0xC0000080u), "a"(lo), "d"(hi));
    dbg64_line_begin64();
    dbg64_str("[USER64] EFER.NXE enabled (user stack pages use PTE.NX)\n");
    dbg64_line_end64();
}

// ==================== 用户态 iretq 帧 ====================
// 帧格式 = isr_stubs64.asm 的 0xD0 布局（逐字段对齐，改布局必须同步这里）
static void u64_build_user_frame64(pt_regs64* f, uint64_t entry, uint64_t rsp) {
    uint8_t* p = (uint8_t*)f;
    for (uint32_t i = 0; i < PR64_SIZE; i++) p[i] = 0;
    f->gs = SEL64_UDATA; f->fs = SEL64_UDATA; f->es = SEL64_UDATA; f->ds = SEL64_UDATA;  // 占位：出口跳过
    f->rip    = entry;
    f->cs     = SEL64_UCODE;      // 0x2B：iretq 弹出后 CPL=3（描述符 DPL=3）
    f->rflags = 0x202;            // IF=1：用户程序可被 PIT 抢占；IOPL=0（in/out 会 #GP）
    f->rsp    = rsp;
    f->ss     = SEL64_UDATA;      // 0x23：特权级切换时 iretq 真的会弹它并加载
}

// ==================== 范围校验（syscall64 的安全闸门）====================
int user64_range_ok64(uint64_t va, uint64_t len) {
    if (len == 0) return 0;
    const uint64_t base  = USER64_CODE_VA64;
    const uint64_t limit = USER64_CODE_VA64 + USER64_WINDOW_BYTES64;
    if (va < base || va >= limit) return 0;
    if (len > USER64_WINDOW_BYTES64) return 0;              // 先挡住溢出（va+len）
    const uint64_t end = va + len;
    if (end > limit) return 0;
    for (uint64_t a = va & ~0xFFFULL; a < end; a += PAGE_SIZE_64) {
        if (!u64_page_is_user64(a)) return 0;               // 未映射/内核页一律拒绝
    }
    return 1;
}

// ==================== exit(2)：改写当前系统调用帧回内核 ====================
// ★ 批次 C：改成**按任务槽位**判"我是不是在 ring3"，并把汇编蹦床用的保存区指针
//   重新指向**当前任务**那一份 —— exit 与进入永远是同一个任务，所以指针必然一致；
//   多进程时这一步是把"退出回到哪个任务的调用点"钉死的唯一依据（见文件头说明）。
int user64_exit_to_kernel64(pt_regs64* r, uint64_t code) {
    if (!r || !u64_in_ring3_get64()) return 0;              // 本任务不在 ring3：按普通返回处理
    u64_ctx_bind64();                                       // 蹦床读的就是它（IF=0，期间不会被换走）
    // ★ v0.7.6：蹦床改成 jmp 到 ctx.ret（不再从内核栈 ret），这里把它打印出来并核对。
    //   它是"阈值下跳飞"的唯一防线：不是内核代码地址就不回蹦床。
    {
        const uint64_t* c = (const uint64_t*)(uintptr_t)g_user64_ctxp64;
        const uint64_t rs = c[0], ra = c[7];
        const int ok = (rs != 0) && (ra >= U64_KERNEL_TEXT_LO64);
        dbg64_line_begin64();
        dbg64_str("[USER64] exit resume rsp=0x");
        dbg64_hex64(rs);
        dbg64_str(" ret=0x");
        dbg64_hex64(ra);
        dbg64_str(ok ? " verdict=ok\n" : " verdict=bad (no kernel return addr)\n");
        dbg64_line_end64();
        if (!ok) return 0;                                  // 宁可把 exit 当普通调用返回，也不跳飞
    }
    g_user64_exit_code64 = code;
    r->rip    = (uint64_t)(uintptr_t)user64_resume_tramp64; // 内核蹦床
    r->cs     = SEL64_KCODE;                                // 0x08：同特权级 iretq（只弹 3 个字）
    r->rflags = 0x002;                                      // IF=0：蹦床复位栈后再 sti
    r->rsp    = 0;                                          // 占位（同特权级 iretq 不弹 rsp）
    r->ss     = SEL64_KDATA;                                // 占位
    fb_kernel_paint64(1);                                  // ★ A1：退出 ring3 就恢复内核侧绘制/提交
    return 1;
}

// ==================== 进 ring3 跑一个 blob ====================
// 失败路径（页池耗尽等）只打印并返回 -1：此时最多泄漏已分配的几个 4KB 页（本函数
// 只跑启动期一次演示），不值得为它把回收逻辑写得更容易出错。
//
// ★ A2：`writable` 决定**代码页的叶子权限**：
//   writable = 0（A1 的汇编 blob）：只读 + 可执行 —— 老行为一字不改；
//   writable = 1（**用 C 写**的程序，见 user/apps/*.c）：可读可写可执行 —— C 程序有 .data/.bss
//     （errno / printf 的行缓冲 / malloc 竞技场），只读页一写就 #PF。C 程序的 .data/.bss 就落在
//     同一个 blob 里（链接脚本 user/lib/user64.ld 用 .image_end 哨兵保证 .bss 也进 blob 长度），
//     所以"让代码页可写"是唯一需要的改动；栈页本来就可写（见下面）。
//   两个包装（user64_run_blob64 / user64_run_capp64）对外行为一致，只有这一处权限不同。
static int u64_run_blob_ex64(const void* blob, uint32_t size, const char* name, int writable) {
    static bool busy = false;
    if (busy) {
        dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (busy)\n"); dbg64_line_end64();
        return -1;
    }
    if (!blob || size == 0) {
        dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (bad blob)\n"); dbg64_line_end64();
        return -1;
    }

    const uint32_t code_pages  = (size + (uint32_t)PAGE_SIZE_64 - 1) / (uint32_t)PAGE_SIZE_64;
    const uint32_t stack_pages = (uint32_t)(USER64_STACK_BYTES64 / PAGE_SIZE_64);
    if (code_pages == 0 || code_pages > 8) {
        dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (blob too big)\n"); dbg64_line_end64();
        return -1;
    }
    busy = true;

    u64_enable_nxe64();

    // ★ v0.12.4：**这个数组以前是写死的 16**（最多 8 代码页 + 4 栈页 = 12，余 4）——
    //   本轮把用户栈从 16 KiB 放大到 64 KiB（16 页）后，8 + 16 = 24 > 16，**越界写**，
    //   把旁边几个局部变量（code_pages 等）踩成垃圾值（现场：[USER64] map … code_pages=168468480，
    //   紧接着第三次 user64 演示在 exit 后卡死）。
    //   修法不是"把 16 改成 40"这种魔法数，而是**按常量算**：代码页上限 8 + 栈页数。
    //   于是改 USER64_STACK_BYTES64 时这里自动跟随，不可能再漂。
    static const uint32_t kPhysPagesMax = 8u + (uint32_t)(USER64_STACK_BYTES64 / PAGE_SIZE_64);
    uint64_t phys_pages[8u + (USER64_STACK_BYTES64 / PAGE_SIZE_64)];
    uint32_t phys_n = 0;
    const uint8_t* src = (const uint8_t*)blob;
    // 编译期就把"容量够不够"钉死：代码页最多 8（上面 code_pages > 8 直接拒绝）+ 栈页数。
    static_assert(kPhysPagesMax == sizeof(phys_pages) / sizeof(phys_pages[0]),
                  "phys_pages 的容量必须等于 8 代码页 + 栈页数");

    // ---- 代码页：拷 blob -> 映射 用户可读可执行（writable=1 时同时可写，见函数头说明）----
    const uint64_t code_leaf = writable ? (PTE_USER_64 | PTE_WRITE_64) : PTE_USER_64;
    for (uint32_t i = 0; i < code_pages; i++) {
        void* p = page_alloc_64();
        if (!p) {
            dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (no page)\n"); dbg64_line_end64();
            busy = false; return -1;
        }
        uint8_t* dst = (uint8_t*)p;
        const uint32_t off = i * (uint32_t)PAGE_SIZE_64;
        uint32_t n = size - off;
        if (n > PAGE_SIZE_64) n = PAGE_SIZE_64;
        for (uint32_t k = 0; k < PAGE_SIZE_64; k++) dst[k] = (k < n) ? src[off + k] : 0;
        phys_pages[phys_n++] = (uint64_t)(uintptr_t)p;
        if (!u64_map64(USER64_CODE_VA64 + i * PAGE_SIZE_64, (uint64_t)(uintptr_t)p, code_leaf)) {
            dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (map code)\n"); dbg64_line_end64();
            busy = false; return -1;
        }
    }

    // ---- 栈页：零页 -> 映射 用户可读写 + NX（数据页不可执行）----
    for (uint32_t i = 0; i < stack_pages; i++) {
        void* p = page_alloc_64();
        if (!p) {
            dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (no page)\n"); dbg64_line_end64();
            busy = false; return -1;
        }
        u64_zero_page64(p);
        phys_pages[phys_n++] = (uint64_t)(uintptr_t)p;
        if (!u64_map64(USER64_STACK_VA64 + i * PAGE_SIZE_64, (uint64_t)(uintptr_t)p,
                       PTE_USER_64 | PTE_WRITE_64 | PTE_NX_64)) {
            dbg64_line_begin64(); dbg64_str("[USER64] run FAILED (map stack)\n"); dbg64_line_end64();
            busy = false; return -1;
        }
    }

    u64_flush_tlb64();      // 把新页表项投递到 TLB/分页结构缓存（新 VA 本无 TLB 项，重载最稳）

    // ---- 进 ring3 前把 TSS.rsp0（以及 syscall 指令路径用的镜像）指到当前任务内核栈顶 ----
    // ring3 的中断靠 TSS.rsp0 切栈；SYSCALL 不换栈，靠 g_syscall64_kstack64 切栈。
    u64_set_kernel_stack64();

    const uint64_t user_rsp = USER64_STACK_VA64 + USER64_STACK_BYTES64 - 16;   // 16 字节对齐的栈顶
    // ★ A2：C 程序那条路额外打一行（**不改**上面那行既有格式：既有测试按前缀 grep 它）
    if (writable) {
        dbg64_line_begin64();
        dbg64_str("[USER64] capp map writable=1 size=");
        dbg64_dec((uint64_t)size);
        dbg64_str(" name=");
        dbg64_str(name ? name : "?");
        dbg64_nl();
        dbg64_line_end64();
    }
    dbg64_line_begin64();
    dbg64_str("[USER64] map code=");
    dbg64_hex64(USER64_CODE_VA64);
    dbg64_str(" stack=");
    dbg64_hex64(USER64_STACK_VA64);
    dbg64_str(" code_pages=");
    dbg64_dec((uint64_t)code_pages);
    dbg64_str(" stack_pages=");
    dbg64_dec((uint64_t)stack_pages);
    dbg64_str(" name=");
    dbg64_str(name ? name : "?");
    dbg64_nl();
    dbg64_line_end64();

    pt_regs64 lf;                                          // ★ v0.12.21：帧放本任务内核栈（不再共用全局）
    u64_build_user_frame64(&lf, USER64_CODE_VA64, user_rsp);
    dbg64_line_begin64();
    dbg64_str("[USER64] enter ring3 entry=");
    dbg64_hex64(USER64_CODE_VA64);
    dbg64_str(" rsp=");
    dbg64_hex64(user_rsp);
    dbg64_nl();
    dbg64_line_end64();

    g_user64_exit_code64 = 0;
    u64_ctx_bind64();                       // ★ 保存区指向**本任务**那一份（多进程关键）
    u64_in_ring3_set64(1);
    // ★ 从这里进入 ring3；用户程序 exit(2) 时由被改写的 syscall 帧回到下面这行之后。
    //   返回值 = 用户 exit 的退出码（汇编蹦床把 code 放在 rax 里返回）——不读全局量，
    //   因为 sti 之后本任务可能被抢占、另一个进程的 exit 会覆盖全局量。
    u64_fpu_enable64();                     // ★ A3：ring3 的 SSE（musl 的静态库要用；只开一次）
    const uint64_t u64_rc = user64_enter64((uint64_t)(uintptr_t)&lf);
    (void)u64_rc;
    u64_in_ring3_set64(0);

    // ---- 收尾：清叶子 PTE（对应 VA 不会再被访问）+ 释放用户数据页 ----
    // 中间页表页（PDPTE/PD/PT）**保留不回收**：一是它们只有 8~12KB、且是"用户窗口"的
    // 一次性基础设施；二是立即释放会让页表里留下指向已释放页的悬空项（下次映射到同一
    // VA 时可能读到被重分配的垃圾），保留最稳。
    for (uint32_t i = 0; i < code_pages; i++)  u64_unmap64(USER64_CODE_VA64 + i * PAGE_SIZE_64);
    for (uint32_t i = 0; i < stack_pages; i++) u64_unmap64(USER64_STACK_VA64 + i * PAGE_SIZE_64);
    for (uint32_t i = 0; i < phys_n; i++) page_free_64((void*)(uintptr_t)phys_pages[i]);

    dbg64_line_begin64();
    dbg64_str("[USER64] back to kernel (ring0)");
    dbg64_nl();
    dbg64_str("[USER64] demo done name=");
    dbg64_str(name ? name : "?");
    dbg64_str(" rc=");
    dbg64_dec(g_user64_exit_code64);
    dbg64_nl();
    dbg64_line_end64();

    busy = false;
    return 0;
}

// ---- blob 加载器的两个公开入口（差别只有**代码页的可写性**，见 u64_run_blob_ex64 的函数头）----
// user64_run_blob64：A1/既有的**平铺汇编 blob**（纯代码 + 只读数据，用栈做临时区）——只读代码页。
int user64_run_blob64(const void* blob, uint32_t size, const char* name) {
    return u64_run_blob_ex64(blob, size, name, 0);
}
// ★ A2：user64_run_capp64：**用 C 写**的用户程序 blob（user/apps/*.c 编出来的）——代码页可写，
//   因为它的 .data/.bss（errno / printf 行缓冲 / malloc 竞技场 / 画图循环的局部静态量）就在里面。
//   除权限外与 user64_run_blob64 完全同一条路（同样的栈、同样的 iretq 帧、同样的回收）。
int user64_run_capp64(const void* blob, uint32_t size, const char* name) {
    return u64_run_blob_ex64(blob, size, name, 1);
}

// ==================== A1/A2：用户态绘图演示（内核侧绘制关掉，屏幕交给用户程序）====================
// 位置：os_boot_path 里紧跟 demo64（kernel/kernel64.cpp）——"用户窗口可用"时才跑。
// 做什么：把内核侧绘制/提交整个关掉（fb_kernel_paint64(0)）-> 跑 fbdemo 的 blob
//   （它在 ring3 用 fb_map(9) 拿后备缓冲、自己画、fb_flip(10) 局部提交）-> 恢复开关。
// 为什么关内核绘制：验收要证明"屏幕上这一块确实是用户程序在画"，所以演示期间
//   内核侧一个像素都不许写（含 write(1,..) 的屏幕回显、启动期的局部提交）。
// 恢复的两条路径都写了：正常 exit（user64_exit_to_kernel64）与 kill 回收（user64_slot_release64）——
//   否则用户程序一异常退出，整个系统的屏幕就再也不更新了（很难查）。
//
// ★ A2：**两个入口共用下面这段实现**（差在 blob 的代码页要不要可写）：
//   user64_run_fbdemo64      <- A1 的汇编版（user/fbdemo.asm，只读代码页）
//   user64_run_fbdemo_capp64 <- A2 的 **C 版**（user/apps/fbdemo.c，代码页可写）
//   ★ 这段逻辑必须由**两边**都走：拿掉它（例如让 C 版直接调 user64_run_capp64）内核在演示期间
//     会继续画屏 —— 实测踩过：串口里 "[FB64] user-draw demo start/done" 两个标记消失，
//     "屏幕只有用户程序在画" 这条证据也就不成立了。
static int u64_run_fbdemo_ex64(const void* blob, uint32_t size, int writable) {
    if (!blob || size == 0) return -1;
    fb_kernel_paint64(0);
    dbg64_line_begin64();
    dbg64_str("[FB64] user-draw demo start: kernel paint off, blob=");
    dbg64_dec(size);
    dbg64_str(writable ? " bytes (C 版 fbdemo_c; fb_map/fb_flip own the screen)\n"
                       : " bytes (fb_map/fb_flip own the screen)\n");
    dbg64_line_end64();
    const int rc = u64_run_blob_ex64(blob, size, writable ? "fbdemo_c" : "fbdemo64", writable);
    fb_kernel_paint64(1);
    dbg64_line_begin64();
    dbg64_str("[FB64] user-draw demo done rc=");
    dbg64_dec((uint64_t)(rc == 0 ? 0 : 1));
    dbg64_str(" kernel paint on\n");
    dbg64_line_end64();
    return rc;
}
int user64_run_fbdemo64(const void* blob, uint32_t size) {
    return u64_run_fbdemo_ex64(blob, size, 0);          // A1 汇编版：只读代码页（老行为不变）
}
// ★ A2：C 版 fbdemo（user/apps/fbdemo.c）—— 唯一差别是代码页可写（它有 .data/.bss）。
int user64_run_fbdemo_capp64(const void* blob, uint32_t size) {
    return u64_run_fbdemo_ex64(blob, size, 1);
}
// ==================== 从 ELF 入口进 ring3 ====================
// 与 user64_run_blob64 的分工：这里**不映射、不回收任何页** —— 段与初始栈由 ELF64 加载器
// （kernel/elf64.cpp）自己在用户窗口里建好，本函数只负责"把 TSS.rsp0/内核栈切好、抬栈
// iretq 进 ring3、exit 后回到这里"。所以它返回的是**用户 exit 的退出码**（不是 0/-1）。
int user64_enter_at64(uint64_t entry, uint64_t user_rsp, const char* name) {
    // ★ 批次 C：不再用"全局 busy"判断（多进程下允许多个用户任务同时处在 ring3，
    //   各自被 PIT 抢占）。真正的互斥单位是**任务**：同一个任务不可能两次进 ring3
    //   （进 ring3 后只能通过 exit 回来，中途没有"再次进入"的路径），所以这里只做
    //   "本任务是否已经在 ring3"的自检。
    if (u64_in_ring3_get64()) {
        dbg64_line_begin64();
        dbg64_str("[USER64] enter FAILED (this task already in ring3)");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    const uint64_t base = USER64_CODE_VA64, limit = base + USER64_WINDOW_BYTES64;
    if (entry < base || entry >= limit) {                     // 入口必须在用户窗口内
        dbg64_line_begin64(); dbg64_str("[USER64] enter FAILED (entry outside window)"); dbg64_nl(); dbg64_line_end64();
        return -1;
    }
    if (user_rsp <= base || user_rsp > limit) {
        dbg64_line_begin64(); dbg64_str("[USER64] enter FAILED (rsp outside window)"); dbg64_nl(); dbg64_line_end64();
        return -1;
    }
    if (!u64_page_is_user64(entry & ~0xFFFULL)) {             // 入口那一页必须已映射为用户页
        dbg64_line_begin64(); dbg64_str("[USER64] enter FAILED (entry page not mapped user)"); dbg64_nl(); dbg64_line_end64();
        return -1;
    }

    u64_enable_nxe64();
    u64_set_kernel_stack64();

    pt_regs64 lf;                                          // ★ v0.12.21：帧放本任务内核栈（不再共用全局）
    u64_build_user_frame64(&lf, entry, user_rsp);
    dbg64_line_begin64();
    dbg64_str("[USER64] enter ring3 entry=");
    dbg64_hex64(entry);
    dbg64_str(" rsp=");
    dbg64_hex64(user_rsp);
    dbg64_str(" name=");
    dbg64_str(name ? name : "?");
    dbg64_nl();
    dbg64_line_end64();

    g_user64_exit_code64 = 0;
    u64_ctx_bind64();                       // ★ 保存区指向本任务那一份
    u64_in_ring3_set64(1);
    u64_fpu_enable64();                     // ★ A3：ring3 的 SSE（musl 的静态库要用；只开一次）
    // ★ 进入 ring3；exit（int 0x80 或 syscall 指令）后由内核蹦床回到下面这行之后。
    const uint64_t rc = user64_enter64((uint64_t)(uintptr_t)&lf);
    u64_in_ring3_set64(0);

    const uint32_t code = (uint32_t)(rc & 0xFF);
    dbg64_line_begin64();
    dbg64_str("[USER64] back to kernel (ring0) exit_code=");
    dbg64_dec((uint64_t)code);
    dbg64_nl();
    dbg64_line_end64();
    return (int)code;
}

// ==================== 从一份"现成的用户帧"进 ring3（批次 C：fork 的子进程／execve）====================
// 与 user64_enter_at64 的区别：入口/栈/GPR 全部来自调用方给的帧（fork 复制的是**父进程的
// syscall 帧** —— 父子除了 rax 之外寄存器完全相同，这正是 Linux fork 的语义），
// 本函数只做安全校验 + 抬栈 iretq。返回用户 exit 的退出码。
int user64_enter_frame64(const pt_regs64* frame, const char* name) {
    // 每一处失败都留一个原因码（多进程后"进不去 ring3"必须能一眼定位到是哪一条校验）
    uint32_t why = 0;
    if (!frame) why = 1;
    else if (u64_in_ring3_get64()) why = 2;
    else if (frame->cs != SEL64_UCODE || frame->ss != SEL64_UDATA) why = 3;
    else if (frame->rip < USER64_CODE_VA64 || frame->rip >= USER64_CODE_VA64 + USER64_WINDOW_BYTES64) why = 4;
    else if (frame->rsp <= USER64_CODE_VA64 || frame->rsp > USER64_CODE_VA64 + USER64_WINDOW_BYTES64) why = 5;
    else if (!u64_page_is_user64(frame->rip & ~0xFFFULL)) why = 6;
    else if (!u64_page_is_user64((frame->rsp - 1) & ~0xFFFULL)) why = 7;
    if (why) {
        dbg64_line_begin64();
        dbg64_str("[USER64] enter FAILED (frame) reason=");
        dbg64_dec((uint64_t)why);
        dbg64_str(" name=");
        dbg64_str(name ? name : "?");
        dbg64_str(" cr3=0x");
        dbg64_hex64(u64_rd_cr364());
        if (frame) {
            dbg64_str(" rip=0x");
            dbg64_hex64(frame->rip);
            dbg64_str(" rsp=0x");
            dbg64_hex64(frame->rsp);
            dbg64_str(" cs=0x");
            dbg64_hex64(frame->cs);
            dbg64_str(" ss=0x");
            dbg64_hex64(frame->ss);
        }
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }

    // 帧拷进**本任务内核栈**上的局部变量（v0.12.21 修）：
    //   旧实现拷进静态全局，注释称「iretq 立刻消费所以共用安全」——错的：复制完到 cli 之间
    //   还有 NXE/内核栈/一串串口打印，PIT 抢占能让另一个任务把同一块覆盖掉，
    //   于是本任务弹回**别人**的 rip/rsp（多线程下必现）。
    pt_regs64 lf = *frame;
    lf.gs = SEL64_UDATA; lf.fs = SEL64_UDATA;
    lf.es = SEL64_UDATA; lf.ds = SEL64_UDATA;  // 占位：出口跳过
    if ((lf.rflags & 0x202ULL) != 0x202ULL) lf.rflags = 0x202;

    u64_enable_nxe64();
    u64_set_kernel_stack64();

    dbg64_line_begin64();
    dbg64_str("[USER64] enter ring3 entry=");
    dbg64_hex64(lf.rip);
    dbg64_str(" rsp=");
    dbg64_hex64(lf.rsp);
    dbg64_str(" name=");
    dbg64_str(name ? name : "?");
    dbg64_str(" frame=1");
    dbg64_nl();
    dbg64_line_end64();

    g_user64_exit_code64 = 0;
    u64_ctx_bind64();
    u64_in_ring3_set64(1);
    u64_fpu_enable64();                     // ★ A3：ring3 的 SSE（musl 的静态库要用；只开一次）
    const uint64_t rc = user64_enter64((uint64_t)(uintptr_t)&lf);
    u64_in_ring3_set64(0);

    dbg64_line_begin64();
    dbg64_str("[USER64] back to kernel (ring0) exit_code=");
    dbg64_dec(rc & 0xFFULL);
    dbg64_str(" frame=1");
    dbg64_nl();
    dbg64_line_end64();
    return (int)(rc & 0xFFULL);
}

// ==================== 自检 ====================
// 位含义：bit0 用户页映射 + VA 读写 + 权限位、bit1 iretq 帧字段、bit2 选择子/GDT 现场、
//         bit3 范围校验（正例/负例）、bit4 页分配回收往返
int user64_selftest64() {
    int fail = 0;

    u64_enable_nxe64();

    // ---- bit0/bit3：映射一个测试页 -> 通过 VA 写读 -> 权限位/范围校验正确 ----
    {
        void* p = page_alloc_64();
        if (!p) {
            fail |= 1 | 16;
        } else {
            u64_zero_page64(p);
            const uint64_t testva = USER64_TEST_VA64;
            if (!u64_map64(testva, (uint64_t)(uintptr_t)p, PTE_USER_64 | PTE_WRITE_64)) {
                fail |= 1;
            } else {
                u64_flush_tlb64();
                volatile uint64_t* q = (volatile uint64_t*)(uintptr_t)testva;
                const uint64_t pat = 0x5A5A1234DEADBEEFULL;
                q[0] = pat;
                if (q[0] != pat) fail |= 1;                          // 映射后的 VA 能读到写进的内容
                if (q[3] != 0) fail |= 1;                             // 新页是 0（顺便读别的偏移）

                // 叶子权限位：P|W|U，且非 NX（测试页当数据页）
                uint64_t* pte = u64_walk64(testva, 0);
                if (!pte || ((*pte & (PTE_PRESENT_64 | PTE_WRITE_64 | PTE_USER_64)) !=
                             (PTE_PRESENT_64 | PTE_WRITE_64 | PTE_USER_64))) fail |= 1;

                // 范围校验：已映射的页必须放行；窗口内未映射地址必须拒绝
                if (!user64_range_ok64(testva, 8)) fail |= 8;
                if (user64_range_ok64(testva + 0x20000, 8)) fail |= 8;
            }
            u64_unmap64(testva);
            page_free_64(p);
        }
    }

    // ---- bit1：用户态 iretq 帧逐字段（用静态帧缓冲，不动真帧）----
    {
        static pt_regs64 f;
        u64_build_user_frame64(&f, 0x1111222233334444ULL, 0x5555666677778888ULL);
        if (PR64_SIZE != 0xD0) fail |= 2;
        if (f.rip != 0x1111222233334444ULL) fail |= 2;
        if (f.rsp != 0x5555666677778888ULL) fail |= 2;
        if (f.cs != 0x2B || f.ss != 0x23) fail |= 2;
        if (f.rflags != 0x202) fail |= 2;
        if (f.gs != 0x23 || f.fs != 0x23 || f.es != 0x23 || f.ds != 0x23) fail |= 2;
        if (f.int_no != 0 || f.err_code != 0) fail |= 2;
    }

    // ---- bit2：选择子数值 + GDT 现场（内核选择子必须仍是 08/10）----
    {
        if (SEL64_KCODE != 0x08 || SEL64_KDATA != 0x10) fail |= 4;
        if (SEL64_UCODE != 0x2B || SEL64_UDATA != 0x23) fail |= 4;
        if ((SEL64_UCODE >> 3) != 5 || (SEL64_UDATA >> 3) != 4) fail |= 4;   // sysret 顺序约束
        if ((SEL64_UCODE & 3) != 3 || (SEL64_UDATA & 3) != 3) fail |= 4;     // RPL=3
        // ★ 比较前屏蔽掉 **CPU 自己会置的位**：加载段时置"访问位 A"（type bit0），
        //   ltr 会把 TSS 类型从 0x9（可用）置成 0xB（忙）。屏蔽后才是描述符的静态编码。
        if (((gdt_entry_raw64(1) >> 40) & 0xFE) != 0x9A) fail |= 4;          // 内核代码 DPL0
        if (((gdt_entry_raw64(2) >> 40) & 0xFE) != 0x92) fail |= 4;          // 内核数据 DPL0
        if (((gdt_entry_raw64(4) >> 40) & 0xFE) != 0xF2) fail |= 4;          // 用户数据 DPL3
        if (((gdt_entry_raw64(5) >> 40) & 0xFE) != 0xFA) fail |= 4;          // 用户代码 DPL3
        if (((gdt_entry_raw64(5) >> 48) & 0x20) != 0x20) fail |= 4;          // 代码段 L=1（64 位）
        if (((gdt_entry_raw64(6) >> 40) & 0xFD) != 0x89) fail |= 4;          // TSS 已挪到 index 6
        uint16_t cs; __asm__ volatile("mov %%cs, %0" : "=r"(cs));
        if ((cs & 0xFFFF) != 0x08) fail |= 4;                                // 当前内核 CS 没变
    }

    // ---- bit3：范围校验负例（绝不能放行内核地址/窗口外/溢出）----
    {
        if (user64_range_ok64(0x100000, 16)) fail |= 8;                              // 内核镜像
        if (user64_range_ok64(0xFFFFFFFF80100000ULL, 16)) fail |= 8;                 // 内核高半区
        if (user64_range_ok64(USER64_CODE_VA64 - 1, 2)) fail |= 8;                   // 窗口下界前
        if (user64_range_ok64(USER64_CODE_VA64 + USER64_WINDOW_BYTES64, 8)) fail |= 8;// 窗口上界外
        if (user64_range_ok64(USER64_CODE_VA64 + USER64_WINDOW_BYTES64 - 1, 4096)) fail |= 8; // 跨上界
        if (user64_range_ok64(USER64_CODE_VA64, 0)) fail |= 8;                       // len=0
        if (user64_range_ok64(0xFFFFFFFFFFFFFFFFULL, 4096)) fail |= 8;               // 溢出
    }

    // ---- bit4：页分配/回收往返 ----
    {
        void* a = page_alloc_64();
        void* b = page_alloc_64();
        if (!a || !b || a == b) fail |= 16;
        if (a) page_free_64(a);
        if (b) page_free_64(b);
    }

    if (fail == 0) {
        dbg64_line_begin64();
        dbg64_str("[USER64] selftest PASS\n");
        dbg64_line_end64();
    } else {
        dbg64_line_begin64();
        dbg64_str("[USER64] selftest FAIL mask=");
        dbg64_dec((uint64_t)fail);
        dbg64_nl();
        dbg64_line_end64();
    }

    // ★ A4-2b-2：窗口放大后的**惰性映射**对照证据（boot 打点，自动验收按前缀 grep）：
    //   本行打印"窗口字节数 + 当前页池空闲页数"。窗口 1 MiB 与 16 MiB 两份内核在**同一启动点**
    //   上必须打出相同的 free_pages —— 因为尺寸只进范围判定，页表页/物理页只在
    //   user64_map_page64()/user64_map_phys_page64() 里按被触碰的 VA 分配，没有任何
    //   "按窗口尺寸预建页表/预占页"的循环（见 usermode64.h 的布局段与 u64_walk64）。
    // 打点：[USER64] window bytes=<n> free_pages=<n>/<n> lazy=1
    dbg64_line_begin64();
    dbg64_str("[USER64] window bytes=");
    dbg64_dec(USER64_WINDOW_BYTES64);
    dbg64_str(" free_pages=");
    dbg64_dec(page_count_free_64());
    dbg64_str("/");
    dbg64_dec(page_count_total_64());
    dbg64_str(" lazy=1");
    dbg64_nl();
    dbg64_line_end64();
    return fail;
}
