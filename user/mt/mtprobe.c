/* user/mt/mtprobe.c - ★ 多线程验收探针（ring3，单文件）
 *
 * 目的：给内核那一侧的「多线程 + futex」实现出具**用户态证据**。脚本只看串口日志，
 *   所以每一件事都落成一行 `[MT] …` / 内核的 `[MT] …`·`[FUTEX] …` 打点，不靠按键、
 *   不靠时序猜测（v0.12.17 的教训：同一条命令敲 21 个字符实测出现过 0/21..21/21 四种结果）。
 *
 * 入口纪律（与 user/vpm/vpm.c 的任务文件模式同一条）：
 *   * 无参数启动 -> 读 /etc/mt/task（逐行执行；文件缺失就打 `[MT] task missing` 再跑内置全套）；
 *   * 第一行一定是 `[MT] probe start tid=<n> pid=<n>`（自报身份，脚本据此确认探针真的起来了）；
 *   * 末行（跑到文件尾才有的）`[MT] probe done ok=<n> fail=<n>`。
 *   于是整条验收链只需要**一次** `run /bin/mtprobe`。
 *
 * 任务文件支持的指令（一行一条，# 是注释；未知指令打 `[MT] task line=<n> unknown=<w>` 后跳过）：
 *   selftest  只打 `[MT] probe selftest ok`
 *   order     2 个线程 + 主线程轮流打 `[MT] tick`（futex 单向门保证串口里 tid 交替）
 *   futex     两个线程在同一个共享 int 上 WAIT/WAKE 往返 3 轮，末了 sleepers 必须回到 0
 *   join      1 个线程写共享变量后直接 return；主线程在 ctid 上等 clear_child_tid 清零
 *   eagain    故意让值 != 期望 -> FUTEX_WAIT 立刻 -EAGAIN（反向对照）
 *   limit     连起 40 个线程（> 内核 32 上限）-> 必须有 clone 返回 -EAGAIN
 *   exit      1 个线程"睡很久"，主线程 exit(60) **只退自己**（孤儿线程随后还打 3 行 tick）
 *   group     2 个线程长睡，然后 exit_group(231)（整组结束）
 *
 * 三条硬纪律（都踩过坑，别改）：
 *   ① **每个线程一份独立静态栈**（.bss，16 KiB/线程）—— 共用栈 = 互相踩帧，现象是随机崩；
 *   ② futex 等待一律「**先读快照，再 WAIT 快照值**」：值在两步之间被改掉时内核立刻回 -EAGAIN，
 *      重查即可。反过来写（WAIT 时刻才读值）会睡在一个已经过期/已经到来的值上 -> 静默睡死；
 *   ③ 每次改完共享值**必须**跟一次 FUTEX_WAKE（否则对方可能永远醒不过来）。
 *
 * 为什么线程入口要用汇文中转（mt_tramp）：clone 在父线程里"返回子 tid"、在子线程里
 *   "返回 0"，但子线程的 rsp 已经被内核换成了我们给的 stack 参数 —— C 函数后面那段
 *   收尾代码会从新栈上弹垃圾返回地址。标准做法（glibc 同款）是：把 trampoline 地址放在
 *   新栈顶上，让 __v64_syscall 的那条 `ret` 直接弹进 trampoline，帧从头就是干净的。
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <vimtu64.h>

/* ---------------- 规模常量 ---------------- */
#define MT_MAX_THREADS  40          /* 线程槽位数（= limit 段要连起的个数，也超过内核 32 上限） */
#define MT_STACK_BYTES  16384       /* 每个线程 16 KiB 私有栈（.bss 静态数组，见纪律 ①） */
#define MT_ORDER_N      4           /* order 段：每个参与者打几条 tick */
#define MT_FX_ROUNDS    3           /* futex 段：往返轮数（判据是 n=3） */
#define MT_FX_HI        100         /* futex 段：应答值 = 100 + 轮次 */
#define MT_E_NOSLOT     (-1000)     /* 本地错误：槽位用尽（不是内核错误码，日志里一眼能认出来） */
#define MT_ETIMEDOUT    (-110)      /* 内核 FUTEX_WAIT 的 60 秒安全上限到了（见 kernel/futex64.h） */

typedef void (*mt_fn)(long);

struct mt_thread {
    unsigned char stack[MT_STACK_BYTES] __attribute__((aligned(16)));  /* 私有栈（栈顶在数组末尾） */
    unsigned char tls[64] __attribute__((aligned(64)));                /* CLONE_SETTLS 的 fs 基址 */
    volatile int  tid;      /* ★ ptid 与 ctid **同址**：活着 = 子 tid；线程退出时内核清零并 WAKE */
    volatile int  go;       /* order 段：主线程放行令牌 */
    volatile int  done;     /* order 段：线程回执 */
    int           used;     /* 槽位是否被占 */
};

static struct mt_thread g_thr[MT_MAX_THREADS];   /* 640 KiB，全零 -> 真 .bss（不占文件字节） */

/* ---------------- 任务文件状态（exit 段要把"续跑起点"交给孤儿线程，见 cmd_exit）----------------
 * 放在最前面是因为 cmd_exit / task_run_from 都要用它们，而 task_run_from 在文件末尾。 */
static char g_task_buf[8192];          /* 任务文件内容（**只读**；见 task_run_from 的说明） */
static int  g_task_line;               /* 正在执行的行号（1 起） */
static int  g_task_next_line;          /* exit 段留给孤儿的续跑起点 */
static int  g_task_bytes;
static int  g_task_ok;                 /* 全局合计（孤儿线程续跑也往这里累加） */
static int  g_task_fail_total;

/* ==================== 线程入口中转（naked，不生成序言/尾声） ====================
 * 新栈布局（S = 交给 clone 的 stack 参数 = 栈顶往下 16 字节，**16 字节对齐**）：
 *     S-16 : 参数（槽位号）
 *     S-8  : 线程函数
 *     S    : &mt_tramp        <- 子线程的 rsp 起点，__v64_syscall 的 `ret` 消费掉它
 * 为什么 stack 参数取 S 而不是栈顶 top：kernel/mt64.cpp 的 mt64_clone_thread64 会拒绝
 *   **非 16 字节对齐**的 stack（打 `[MT] clone deny why=stack` 并回 -EINVAL）。
 *   而 S ≡ 0 (mod 16) 时：`ret` 之后 rsp = S+8，trampoline 里 `subq $8` -> rsp = S ≡ 0，
 *   再 `callq` 压 8 字节 -> 线程函数入口 rsp ≡ 8 (mod 16) = SysV 约定的样子。
 * 两个参数先读进寄存器再 call —— 线程函数的栈帧往下长会盖掉那两格，那时已经用不着了。 */
__attribute__((naked, noreturn, used)) static void mt_tramp(void) {
    __asm__ volatile(
        "movq -16(%rsp), %rax\n\t"      /* rsp=S+8 -> S-8 = 线程函数 */
        "movq -24(%rsp), %rdi\n\t"      /* rsp=S+8 -> S-16 = 参数（槽位号） */
        "subq $8, %rsp\n\t"             /* rsp = S（16 对齐），给 call 让出对齐位 */
        "callq *%rax\n\t"               /* 线程函数入口 rsp ≡ 8 (mod 16) */
        "movq $60, %rax\n\t"            /* 线程函数返回 -> exit(60)：只退当前线程 */
        "xorl %edi, %edi\n\t"
        "syscall\n\t"
        "jmp .\n\t");                   /* 不该到这里：exit(60) 不返回 */
}

/* ==================== 槽位 / 起线程 / 等线程 ==================== */
static int mt_slot_alloc(void) {
    for (int i = 0; i < MT_MAX_THREADS; i++) {
        if (!g_thr[i].used) { g_thr[i].used = 1; return i; }
    }
    return MT_E_NOSLOT;
}

static void mt_slot_free(int slot) {
    if (slot >= 0 && slot < MT_MAX_THREADS) g_thr[slot].used = 0;
}

/* 起一个线程：成功返回槽位号（>= 0），失败返回**内核的负 errno**（或 MT_E_NOSLOT）。 */
static int mt_spawn(mt_fn fn) {
    const int slot = mt_slot_alloc();
    if (slot < 0) return slot;
    struct mt_thread* t = &g_thr[slot];
    /* S = 交给 clone 的 stack（**必须 16 字节对齐**，否则内核回 -EINVAL + deny why=stack）。
     * 栈顶 top 本身是 64 字节对齐的（struct 的 aligned(64)），取 S = top-16 仍是对齐的，
     * 且 top-16..top 这 16 个字节正好放"返回地址 + 线程函数 + 参数"三格。
     * ★ 一律用 uintptr_t 做地址运算：Windows 宿主演练时 unsigned long 只有 32 位
     *   （LLP64），用它会静默截断成"写低 4 GiB"（本文件在 host 演练里就这样崩过一次）。 */
    const uintptr_t top = (uintptr_t)(t->stack + MT_STACK_BYTES);
    const uintptr_t sp = (top - 16u) & ~(uintptr_t)15u;
    *(uintptr_t*)(sp - 16) = (uintptr_t)(long)slot;      /* 参数 */
    *(uintptr_t*)(sp -  8) = (uintptr_t)fn;              /* 线程函数 */
    *(uintptr_t*)(sp)      = (uintptr_t)mt_tramp;        /* 中转入口（子线程 rsp 指向它） */
    t->tid  = 0;
    t->go   = 0;
    t->done = 0;
    const long rc = vimtu_clone(V64_CLONE_THREAD_FLAGS, (void*)sp,
                                (int*)&t->tid, (void*)t->tls, (int*)&t->tid);
    if (rc < 0) {                                  /* 内核拒绝（-EAGAIN = 线程数超限 等） */
        t->used = 0;
        return (int)rc;
    }
    /* 只有**父线程**会走到这里：子线程的栈已经换掉，它从 mt_tramp 开始跑，绝不返回本函数。
     * rc > 0 = 子 tid（Linux 口径）；万一内核把 0 回给了父线程，就用 PARENT_SETTID 写好的
     * t->tid 兜底 —— 拿不到就如实报失败，不假装成功。 */
    if (t->tid == 0) {
        if (rc > 0) t->tid = (int)rc;
        else { mt_slot_free(slot); return -1; }
    }
    return slot;
}

/* 等 *p 变成 want（**先读快照，再 WAIT 快照值**，见纪律 ②）。返回 0 = 等到了。
 * ★ -ETIMEDOUT（内核 60 秒安全上限）= 没人来唤醒：立刻收手并报失败，绝不无限等下去
 *   （无限等会让整个验收脚本只能靠超时才结束，症状是"卡住"而不是"红了"）。 */
static int mt_wait_flag(volatile int* p, int want) {
    for (int guard = 0; guard < 1000000; guard++) {
        const int cur = *p;
        if (cur == want) return 0;
        if ((int)vimtu_futex((int*)p, V64_FUTEX_WAIT, cur, 0) == MT_ETIMEDOUT) return -1;
    }
    return -1;
}

/* 唤醒 n 个该地址上的睡眠者（返回实际唤醒数；**改值之后一定要跟一次**，见纪律 ③）。 */
static int mt_wake(volatile int* p, int n) {
    return (int)vimtu_futex((int*)p, V64_FUTEX_WAKE, n, 0);
}

/* join：等 ctid 被 clear_child_tid 清零。返回 0 = 线程已退出。 */
static int mt_join(int slot) {
    if (slot < 0 || slot >= MT_MAX_THREADS) return -1;
    struct mt_thread* t = &g_thr[slot];
    int rc = 0;
    for (int guard = 0; guard < 1000000; guard++) {
        const int cur = t->tid;
        if (cur == 0) { rc = 0; break; }
        if ((int)vimtu_futex((int*)&t->tid, V64_FUTEX_WAIT, cur, 0) == MT_ETIMEDOUT) {
            rc = -1;                                  /* 60 秒上限到了：线程没退，如实报失败 */
            break;
        }
        rc = (t->tid == 0) ? 0 : -1;
    }
    if (t->tid != 0) rc = -1;
    mt_slot_free(slot);
    return rc;
}

/* 只退**当前线程**（Linux 号段 60 = exit）。
 * 为什么不用 libc 的 _exit()：那一条走自有 ABI 2（user64_exit_to_kernel64 = **整个程序**回内核），
 * 用它根本验不了「exit 不退全组」这件事 —— 而判据 ⑥ 要的正是"我退了，组还活着"。 */
static void mt_exit_self(int code) {
    (void)__v64_syscall(V64_LX_EXIT, (long)code, 0, 0, 0, 0);
    for (;;) { }
}

/* ==================== ① order：两个线程 + 主线程交替打 tick ====================
 * 单向门 + 回执：
 *   主线程 grant()：go=1 -> WAKE -> 等 done=1 -> done=0；
 *   线程：等 go=1 -> go=0 -> 打 tick -> done=1 -> WAKE。
 * 因为每一步都"等对方点头"，串口里的顺序是**确定**的：主、A、主、B、主、A…，判据①（交替）成立。 */
static void order_grant(int slot) {
    struct mt_thread* t = &g_thr[slot];
    t->done = 0;
    t->go = 1;
    mt_wake(&t->go, 1);
    (void)mt_wait_flag(&t->done, 1);
}

static void order_body(long slot) {
    struct mt_thread* t = &g_thr[slot];
    const int me = vimtu_gettid();
    for (int i = 0; i < MT_ORDER_N; i++) {
        if (mt_wait_flag(&t->go, 1) != 0) break;      /* 等主线程放行 */
        t->go = 0;
        printf("[MT] tick tid=%d n=%d\n", me, i);
        t->done = 1;
        mt_wake(&t->done, 1);                          /* 回执：这一条已经出去了 */
    }
}

static int cmd_order(void) {
    const int me = vimtu_gettid();
    const int a = mt_spawn(order_body);
    const int b = mt_spawn(order_body);
    if (a < 0 || b < 0) {
        printf("[MT] order FAILED spawn a=%d b=%d\n", a, b);
        if (a >= 0) mt_join(a);
        if (b >= 0) mt_join(b);
        return 1;
    }
    for (int i = 0; i < MT_ORDER_N; i++) {
        printf("[MT] tick tid=%d n=%d\n", me, i);
        order_grant((i & 1) ? b : a);                  /* 交替授权 -> 两个 tid 的 tick 交错出现 */
    }
    for (int i = 0; i < MT_ORDER_N; i++) order_grant((i & 1) ? b : a);  /* 补足剩余回合（保持交替） */
    const int ra = mt_join(a);
    const int rb = mt_join(b);
    printf("[MT] order done n=%d threads=2 join_a=%d join_b=%d\n", MT_ORDER_N, ra, rb);
    return (ra == 0 && rb == 0) ? 0 : 1;
}

/* ==================== ② futex：同一个共享 int 上往返 3 轮 ====================
 * 两个**线程**（不是主线程）在同一格 g_fx_word 上互相放行：
 *   B（放行方）：word = r -> WAKE；然后等 A 的应答（除最后一轮）。
 *   A（应答方）：等 word == r -> word = 100+r -> WAKE。
 * 每次改值都跟一次 WAKE（纪律 ③）；等待方一律"先快照再 WAIT"（纪律 ②）。
 * sleepers 是**我们自己**记的账（内核不打这个数）：进 WAIT 前 +1、返回后 -1，末了必须是 0。 */
static volatile int g_fx_word;
static volatile int g_fx_sleepers;

static int fx_wait(int want) {
    for (int guard = 0; guard < 200000; guard++) {
        const int cur = g_fx_word;
        if (cur == want) return 0;
        g_fx_sleepers++;
        const int rc = (int)vimtu_futex((int*)&g_fx_word, V64_FUTEX_WAIT, cur, 0);
        g_fx_sleepers--;
        if (rc == MT_ETIMEDOUT) return -1;      /* 没人放行：不无限等，交给上层报失败 */
    }
    return -1;
}

static void fx_a_body(long slot) {
    (void)slot;
    const int me = vimtu_gettid();
    for (int r = 1; r <= MT_FX_ROUNDS; r++) {
        if (fx_wait(r) != 0) break;                    /* 睡到 B 把 word 放成 r */
        g_fx_word = MT_FX_HI + r;                      /* 应答值 */
        mt_wake(&g_fx_word, 1);
        printf("[MT] futex ack r=%d tid=%d\n", r, me);
    }
}

static void fx_b_body(long slot) {
    (void)slot;
    const int me = vimtu_gettid();
    for (int r = 1; r <= MT_FX_ROUNDS; r++) {
        g_fx_word = r;                                 /* ① 改值 */
        mt_wake(&g_fx_word, 1);                        /* ② 再唤醒（顺序不能反） */
        printf("[MT] futex go r=%d tid=%d\n", r, me);
        if (r == MT_FX_ROUNDS) break;                  /* 最后一轮不再等应答 */
        if (fx_wait(MT_FX_HI + r) != 0) break;
    }
}

static int cmd_futex(void) {
    g_fx_word = 0;
    g_fx_sleepers = 0;
    const int a = mt_spawn(fx_a_body);
    const int b = mt_spawn(fx_b_body);
    if (a < 0 || b < 0) {
        printf("[MT] futex FAILED spawn a=%d b=%d\n", a, b);
        if (a >= 0) mt_join(a);
        if (b >= 0) mt_join(b);
        return 1;
    }
    const int ra = mt_join(a);
    const int rb = mt_join(b);
    printf("[MT] futex round done n=%d sleepers=%d join_a=%d join_b=%d\n",
           MT_FX_ROUNDS, (int)g_fx_sleepers, ra, rb);
    return (ra == 0 && rb == 0 && g_fx_sleepers == 0) ? 0 : 1;
}

/* ==================== ③ join：线程函数直接 return（走 exit 语义） ==================== */
static volatile int g_join_shared;

static void join_body(long slot) {
    (void)slot;
    /* 先让父线程把 PARENT_SETTID 写好的 tid 读出去（否则极端调度下父线程可能读到已清零的 0，
     * 日志里就成了 tid=0，看上去像内核没写）。20 ms 远大于"读一格"的代价。 */
    vimtu64_sleep_ms(20);
    g_join_shared = 0x5A5A;
    /* 直接 return -> mt_tramp 里的 exit(60) -> 内核 clear_child_tid + FUTEX_WAKE */
}

static int cmd_join(void) {
    const int s = mt_spawn(join_body);
    if (s < 0) { printf("[MT] join FAILED spawn rc=%d\n", s); return 1; }
    struct mt_thread* t = &g_thr[s];
    const int tid = t->tid;                            /* PARENT_SETTID 写好的子 tid */
    int woke = 0;
    for (int guard = 0; guard < 1000000; guard++) {
        const int cur = t->tid;
        if (cur == 0) break;
        /* 等 clear_child_tid 清零（内核的唤醒点） */
        if ((int)vimtu_futex((int*)&t->tid, V64_FUTEX_WAIT, cur, 0) == MT_ETIMEDOUT) break;
        woke = 1;
    }
    const int rc = (t->tid == 0) ? 0 : -1;
    printf("[MT] join tid=%d rc=%d woke_by=ctid woke=%d shared=0x%x\n",
           tid, rc, woke, (unsigned)g_join_shared);
    mt_slot_free(s);
    return (rc == 0 && g_join_shared == 0x5A5A) ? 0 : 1;
}

/* ==================== ⑤ 反向对照：值已变 -> FUTEX_WAIT 立刻 -EAGAIN ==================== */
static volatile int g_ea_word;

static int cmd_eagain(void) {
    g_ea_word = 2;                                     /* 故意让当前值 != 期望值 */
    const int rc = (int)vimtu_futex((int*)&g_ea_word, V64_FUTEX_WAIT, 1, 0);
    printf("[MT] eagain ok rc=%d\n", rc);              /* 期望 -11（-EAGAIN），而且必须"立刻" */
    return (rc < 0) ? 0 : 1;
}

/* ==================== ⑤ limit：连起 40 个线程，必须撞到 32 上限 ====================
 * 线程必须**活着**占住名额，否则退得太快根本撞不上上限 —— 所以它们挂在 g_limit_release 上等。
 * ★ 这里**不许** exit_group：后面还有 exit / group 两段要跑，提前把进程干掉就全没了。 */
static volatile int g_limit_release;

static void limit_body(long slot) {
    (void)slot;
    while (!g_limit_release) vimtu64_sleep_ms(10);
}

static int cmd_limit(void) {
    int made = 0, denied = 0, first_rc = 0;
    g_limit_release = 0;
    for (int i = 0; i < MT_MAX_THREADS; i++) {
        const int s = mt_spawn(limit_body);
        if (s < 0) {
            denied++;
            if (first_rc == 0) first_rc = s;
            continue;
        }
        made++;
    }
    printf("[MT] limit hit rc=%d n=%d denied=%d\n", first_rc, made, denied);
    g_limit_release = 1;
    int bad = 0;
    for (int i = 0; i < MT_MAX_THREADS; i++) {
        if (!g_thr[i].used || g_thr[i].tid == 0) continue;      /* 没起出来的槽位跳过 */
        if (mt_join(i) != 0) bad++;
    }
    printf("[MT] limit done made=%d denied=%d bad=%d\n", made, denied, bad);
    return (denied > 0 && first_rc < 0) ? 0 : 1;
}

/* ==================== ⑥ exit：只退自己，不退全组 ====================
 * 主线程自报 `[MT] exit self tid=<n>` 然后 exit(60)。孤儿线程睡一会儿再打 3 行
 * `[MT] orphan tick`（**它的存在本身就证明组还活着**），随后接手续跑任务文件剩下的行
 * —— 主线程已经不在了，group 那一行只能由它跑（见 task_run_from）。 */
static int task_run_from(int from_line);   /* 前置声明 */

static void exit_orphan_body(long slot) {
    (void)slot;
    vimtu64_sleep_ms(150);             /* 保证 `[MT] exit self` 先落进串口 */
    for (int i = 0; i < 3; i++) {
        printf("[MT] orphan tick tid=%d n=%d\n", vimtu_gettid(), i);
        vimtu64_sleep_ms(60);
    }
    printf("[MT] task resume tid=%d line=%d\n", vimtu_gettid(), g_task_next_line);
    (void)task_run_from(g_task_next_line);
    for (;;) vimtu64_sleep_ms(1000);   /* 不该到这里：后面的 group 会 exit_group */
}

static int cmd_exit(void) {
    g_task_next_line = g_task_line + 1;
    const int s = mt_spawn(exit_orphan_body);
    if (s < 0) { printf("[MT] exit FAILED spawn rc=%d\n", s); return 1; }
    printf("[MT] exit self tid=%d next_line=%d\n", vimtu_gettid(), g_task_next_line);
    mt_exit_self(0);                   /* ★ 只退当前线程 */
    return 1;                          /* 到不了 */
}

/* ==================== ④ group：exit_group 打掉整组 ==================== */
static void group_sleeper_body(long slot) {
    (void)slot;
    for (;;) vimtu64_sleep_ms(1000);
}

static int cmd_group(void) {
    const int a = mt_spawn(group_sleeper_body);
    const int b = mt_spawn(group_sleeper_body);
    printf("[MT] group req tid=%d threads=%d\n", vimtu_gettid(), (a >= 0) + (b >= 0));
    vimtu_exit_group(0);               /* 不返回；内核打 [MT] group exit pid=… killed=… */
    return 1;
}

/* ==================== selftest ==================== */
static int cmd_selftest(void) {
    printf("[MT] probe selftest ok\n");
    return 0;
}

/* ==================== 任务文件模式 ==================== */
/* 内置默认全套（任务文件缺失时用；顺序与 tools/mt_fixture_task.txt 一致，group 必须最后）。 */
static const char MT_DEFAULT_TASK[] =
    "selftest\norder\nfutex\njoin\neagain\nlimit\nexit\ngroup\n";

static int task_load(void) {
    const int fd = open("/etc/mt/task", O_RDONLY);
    if (fd < 0) return -1;
    const ssize_t n = read(fd, g_task_buf, (size_t)sizeof(g_task_buf) - 1);
    (void)close(fd);
    if (n <= 0) return -1;
    g_task_bytes = (int)n;
    g_task_buf[g_task_bytes] = 0;
    return 0;
}

/* 一条指令 -> 一个动作。返回 0 = 成功。 */
static int task_dispatch(const char* word) {
    if (strcmp(word, "selftest") == 0) return cmd_selftest();
    if (strcmp(word, "order")    == 0) return cmd_order();
    if (strcmp(word, "futex")    == 0) return cmd_futex();
    if (strcmp(word, "join")     == 0) return cmd_join();
    if (strcmp(word, "eagain")   == 0) return cmd_eagain();
    if (strcmp(word, "limit")    == 0) return cmd_limit();
    if (strcmp(word, "exit")     == 0) return cmd_exit();
    if (strcmp(word, "group")    == 0) return cmd_group();
    return -2;                                    /* 未知指令 */
}

/* 逐行执行 g_task_buf（从 from_line 行起）。ok/fail 计数是**全局**的：exit 段由孤儿线程
 * 接着跑时，最后那行 `[MT] probe done` 仍然给出整份文件的合计。
 *
 * ★ 本函数**只读** g_task_buf，一个字节都不写。原因不是洁癖：
 *   `exit` 段的主线程是**不会返回**的（exit(60)），孤儿线程要靠这同一份缓冲区接着跑后面的行；
 *   只要这里把某一行的 '\n' 临时改成 '\0' 或把行尾空白抹掉，孤儿线程就会在那里**断掉**
 *   （实测后果：group 一条永远不执行，"group 之后没有输出"判据会以"根本没跑 group"的方式假过）。
 *   所以指令名先拷进局部 `word[]` 里再 dispatch。 */
static int task_run_from(int from_line) {
    int line = 0, ok = 0, fail = 0;
    const char* s = g_task_buf;
    while (*s) {
        const char* e = s;
        while (*e && *e != '\n') e++;
        const char save = *e;
        line++;
        const char* p = s;                       /* 去行首空白（含 \r：CRLF 的任务文件也能跑） */
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        const char* w = p;                       /* 第一个词 = 指令名（本探针没有带参指令） */
        while (*w && *w != ' ' && *w != '\t' && *w != '\r' && *w != '\n') w++;
        if (w > p && *p != '#' && line >= from_line) {
            char word[64];
            int k = 0;
            while (p + k < w && k < (int)sizeof(word) - 1) { word[k] = p[k]; k++; }
            word[k] = 0;
            g_task_line = line;
            const int rc = task_dispatch(word);
            if (rc == -2) {
                printf("[MT] task line=%d unknown=%s\n", line, word);
                fail++;
            } else if (rc == 0) {
                ok++;
            } else {
                printf("[MT] task line=%d cmd=%s FAILED rc=%d\n", line, word, rc);
                fail++;
            }
        }
        s = save ? e + 1 : e;
    }
    g_task_ok += ok;
    g_task_fail_total += fail;
    printf("[MT] probe done ok=%d fail=%d\n", g_task_ok, g_task_fail_total);
    return fail ? 1 : 0;
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    printf("[MT] probe start tid=%d pid=%d\n", vimtu_gettid(), getpid());
    /* 顺带验 set_tid_address(218)：返回值必须是**当前 tid**，且这格在主线程退出时被内核清零。
     * 用独立的静态格（不借用某个线程槽位的 ctid，免得两件事互相踩）。 */
    static int main_tid_word;
    const int st = vimtu_set_tid_address(&main_tid_word);
    if (st != vimtu_gettid()) printf("[MT] set_tid_address rc=%d expect=%d\n", st, vimtu_gettid());
    if (task_load() != 0) {
        printf("[MT] task missing\n");
        /* 文件缺失就跑内置全套（同一份文本 -> 同一条执行路径，不另开分支） */
        const size_t n = strlen(MT_DEFAULT_TASK);
        if (n >= sizeof(g_task_buf)) return 1;
        memcpy(g_task_buf, MT_DEFAULT_TASK, n + 1);
        g_task_bytes = (int)n;
    } else {
        printf("[MT] task start path=/etc/mt/task bytes=%d\n", g_task_bytes);
    }
    const int rc = task_run_from(1);
    return rc ? 1 : 0;
}
