// futex64.cpp - ★ 本批：真 futex 等待队列（WAIT/WAKE）实现
//
// 读完 futex64.h 的一页纸再看这里。三个实现要点：
//   1) **锁**：表是内核全局数据，可能被多个 CPU 同时摸（kernel/smp64.cpp 会启 AP）。
//      所以用 __atomic_compare_exchange_n 的自旋锁，**不是** cli —— cli 在 SMP 上根本不算锁。
//      临界区里只做"数组读写 + 桶内查找"，绝不阻塞/唤醒/分配/打点（打点要拿串口锁，会把
//      临界区拉长到毫秒级）。
//   2) **丢失唤醒**：登记之后、真正把当前任务置 SLEEP 之前的那个窗口，如果被 PIT 抢占、
//      而唤醒方在这段时间里跑了，唤醒动作会看不见"SLEEP 的等待者" → 这一次唤醒就丢了
//      （只能等超时兜底）。做法（见 futex64_wait64 的 ④）：**先关中断，再放锁 + 挂牌**，
//      然后才进阻塞。单核上这个窗口是零；SMP 上仍有理论窗口（如实注明，不假装没有）。
//   3) **摘链**：正常退出走 futex64_thread_exit64（mt64 调），被杀走 task64 的回收路径
//      （task_drain_reap 调）—— 两条都要有，否则槽位会泄漏、wake 会指向死任务。
#include "futex64.h"
#include "task64.h"      // task64_block64 / task64_wake64 / task64_current_tid64
#include "proc64.h"      // proc64_current_pid64（asid = 进程 pid）
#include "usermode64.h"  // user64_range_ok64（用户指针校验）
#include "iso64.h"       // SMAP 开窗（读/写用户内存）
#include "debug64.h"     // 打点 + dbg64_irq_save64
#include "x86_64.h"      // g_ticks64 / PIT_HZ_64 / ms_to_ticks64

#ifndef VIMTU_INSTALLER_MEDIA     // 安装介质内核不链 task64/proc64（没有进程、没有调度器）

// ==================== 等待表 ====================
struct Futex64Slot {
    uint64_t asid;      // 地址空间标识（= 进程 pid；0 = 空槽）
    uint64_t uaddr;     // 用户地址（4 字节 futex 字）
    uint32_t tid;       // 等待者任务 id
    uint32_t used;      // 1 = 该槽有效
};
static Futex64Slot g_futex64[FUTEX64_SLOTS];      // ≈ 6 KiB BSS（64*4*24B）
static volatile int g_futex64_lock64 = 0;         // 0 = 空闲 1 = 持有（CAS 自旋锁）

static inline void futex64_lock64() {
    int expected = 0;
    while (!__atomic_compare_exchange_n(&g_futex64_lock64, &expected, 1, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        expected = 0;
        __asm__ volatile("pause");                // 超线程友好：让出流水线
    }
}
static inline void futex64_unlock64() {
    __atomic_store_n(&g_futex64_lock64, 0, __ATOMIC_RELEASE);
}

// 桶：只要求**同一 (asid,uaddr) 落在同一个桶**（这样 wake 只扫一个桶的 4 路）
static inline int futex64_bucket64(uint64_t asid, uint64_t uaddr) {
    uint64_t h = (uaddr >> 2) ^ (asid * 0x9E3779B97F4A7C15ULL);
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 32;
    return (int)(h & (uint64_t)(FUTEX64_BUCKETS - 1));
}

// ---- 以下四个助手**必须在持锁状态**下调用（临界区里只有它们）----
static int futex64_find64(uint64_t asid, uint64_t uaddr, uint32_t tid) {   // -1 = 没有
    const int b = futex64_bucket64(asid, uaddr);
    for (int w = 0; w < FUTEX64_WAYS; w++) {
        const Futex64Slot* s = &g_futex64[b * FUTEX64_WAYS + w];
        if (s->used && s->asid == asid && s->uaddr == uaddr && s->tid == tid) return b * FUTEX64_WAYS + w;
    }
    return -1;
}
static int futex64_count64(uint64_t asid, uint64_t uaddr) {                // 该键上活着的等待者数
    const int b = futex64_bucket64(asid, uaddr);
    int n = 0;
    for (int w = 0; w < FUTEX64_WAYS; w++) {
        const Futex64Slot* s = &g_futex64[b * FUTEX64_WAYS + w];
        if (s->used && s->asid == asid && s->uaddr == uaddr) n++;
    }
    return n;
}
static int futex64_insert64(uint64_t asid, uint64_t uaddr, uint32_t tid) { // 0 = 成功；-1 = 桶满
    if (futex64_find64(asid, uaddr, tid) >= 0) return 0;                   // 重复等待：幂等
    const int b = futex64_bucket64(asid, uaddr);
    for (int w = 0; w < FUTEX64_WAYS; w++) {
        Futex64Slot* s = &g_futex64[b * FUTEX64_WAYS + w];
        if (s->used) continue;
        s->asid = asid; s->uaddr = uaddr; s->tid = tid; s->used = 1;
        return 0;
    }
    return -1;
}
static void futex64_drop64(int idx) {                                      // 摘一个槽（idx 必须有效）
    if (idx < 0 || idx >= FUTEX64_SLOTS) return;
    g_futex64[idx].asid  = 0;
    g_futex64[idx].uaddr = 0;
    g_futex64[idx].tid   = 0;
    g_futex64[idx].used  = 0;
}

// ==================== 用户内存读写（SMAP 开窗）====================
// 为什么不像旧实现那样直接解引用：v0.12.0 起 CR4.SMAP 在支持的 CPU 上打开了，
// 内核态碰用户页必须 STAC。ISO64_STAC64/CLAC64 在"SMAP 没开/没链接"时是空操作。
static inline int32_t futex64_load32_64(uint64_t uaddr) {
    ISO64_STAC64();
    const int32_t v = *(volatile int32_t*)(uintptr_t)uaddr;
    ISO64_CLAC64();
    return v;
}

// ==================== FUTEX_WAIT ====================
int64_t futex64_wait64(uint64_t uaddr, int32_t val, uint64_t timeout_va) {
    if (uaddr == 0) return -FUTEX64_EINVAL;
    if (!user64_range_ok64(uaddr, 4)) return -FUTEX64_EFAULT;
    const int pid = proc64_current_pid64();
    if (pid <= 0) return -FUTEX64_ENOSYS;                 // 没有进程上下文：futex 无处可挂
    const uint64_t asid = (uint64_t)(uint32_t)pid;
    const uint32_t tid  = task64_current_tid64();

    // ---- deadline：用户 timespec（相对时间）或 60 秒安全上限 ----
    //   注意"有 timeout"时取 min(用户值, 60s)：用户给 1 小时我们也只等 60 秒 ——
    //   这是本项目"绝不无限期挂死"的既有纪律（与 nanosleep/pipe 的有界等待同一口径）。
    uint64_t deadline = g_ticks64 + (uint64_t)PIT_HZ_64 * (uint64_t)FUTEX64_SAFETY_SEC;
    if (timeout_va) {
        if (!user64_range_ok64(timeout_va, 16)) return -FUTEX64_EFAULT;
        int64_t sec = 0, nsec = 0;
        ISO64_STAC64();
        sec  = *(volatile int64_t*)(uintptr_t)timeout_va;
        nsec = *(volatile int64_t*)(uintptr_t)(timeout_va + 8);
        ISO64_CLAC64();
        if (sec < 0 || nsec < 0) return -FUTEX64_EINVAL;
        uint64_t ms = (uint64_t)sec * 1000ULL + (uint64_t)nsec / 1000000ULL;
        if (ms > (uint64_t)FUTEX64_SAFETY_SEC * 1000ULL) ms = (uint64_t)FUTEX64_SAFETY_SEC * 1000ULL;
        deadline = g_ticks64 + (uint64_t)ms_to_ticks64(ms ? (uint32_t)ms : 1u);
    }

    // ---- ① 进临界区：重新读一次用户字（值已变 -> -EAGAIN，这就是竞态的答案）----
    futex64_lock64();
    const int32_t now = futex64_load32_64(uaddr);
    if (now != val) {
        futex64_unlock64();
        dbg64_line_begin64();
        dbg64_str("[FUTEX] eagain tid=");
        dbg64_dec((uint64_t)tid);
        dbg64_str(" key=0x");
        dbg64_hex64(asid);
        dbg64_str(":0x");
        dbg64_hex64(uaddr);
        dbg64_str(" val=");
        dbg64_dec((uint64_t)(uint32_t)now);
        dbg64_nl();
        dbg64_line_end64();
        return -FUTEX64_EAGAIN;
    }

    // ---- ② 登记 ----
    if (futex64_insert64(asid, uaddr, tid) != 0) {
        futex64_unlock64();
        return -FUTEX64_ENOMEM;                            // 该桶 4 路都占满：如实拒绝（不静默丢）
    }

    // ---- ③ 关中断 -> 放锁 -> 把自己挂牌成 SLEEP（把丢失唤醒的窗口压成 0）----
    const uint64_t if0 = dbg64_irq_save64();
    const int nwait = futex64_count64(asid, uaddr);        // 含自己
    futex64_unlock64();
    task64_sleep_arm64(deadline);

    // ---- ④ 打点（现在才打：临界区里不许碰串口）----
    dbg64_line_begin64();
    dbg64_str("[FUTEX] wait tid=");
    dbg64_dec((uint64_t)tid);
    dbg64_str(" key=0x");
    dbg64_hex64(asid);
    dbg64_str(":0x");
    dbg64_hex64(uaddr);
    dbg64_str(" val=");
    dbg64_dec((uint64_t)(uint32_t)val);
    dbg64_str(" sleepers=");
    dbg64_dec((uint64_t)nwait);
    dbg64_nl();
    dbg64_line_end64();

    // ---- ⑤ 真睡（第一个 task_yield64 里的 sti 会把上面关掉的中断重新打开）----
    const int rc = task64_block64(deadline);
    dbg64_irq_restore64(if0);                              // 幂等：IF 本来就是 1 了

    // ---- ⑥ 摘链 + 统计 ----
    futex64_lock64();
    futex64_drop64(futex64_find64(asid, uaddr, tid));
    futex64_unlock64();

    if (rc == 1) {                                         // 超时（或被 task_kill 打醒）
        dbg64_line_begin64();
        dbg64_str("[FUTEX] timeout tid=");
        dbg64_dec((uint64_t)tid);
        dbg64_str(" key=0x");
        dbg64_hex64(asid);
        dbg64_str(":0x");
        dbg64_hex64(uaddr);
        dbg64_nl();
        dbg64_line_end64();
        return -FUTEX64_ETIMEDOUT;
    }
    return 0;                                              // 被 FUTEX_WAKE 精确唤醒
}

// ==================== FUTEX_WAKE ====================
int64_t futex64_wake64(uint64_t uaddr, int32_t nwake) {
    if (uaddr == 0) return -FUTEX64_EINVAL;
    if (!user64_range_ok64(uaddr, 4)) return -FUTEX64_EFAULT;
    const int pid = proc64_current_pid64();
    if (pid <= 0) return -FUTEX64_ENOSYS;
    const uint64_t asid = (uint64_t)(uint32_t)pid;
    const uint32_t tid  = task64_current_tid64();

    // Linux 语义：nwake <= 0 -> 什么都不唤醒，直接返回 0（INT_MAX 表示"全部"）
    uint32_t want = (nwake <= 0) ? 0u : (uint32_t)nwake;

    uint32_t pick[FUTEX64_WAYS];                            // 同键等待者一定在同一个桶里（<= WAYS 个）
    int npick = 0, left = 0;
    futex64_lock64();
    {
        const int b = futex64_bucket64(asid, uaddr);
        for (int w = 0; w < FUTEX64_WAYS; w++) {
            const int idx = b * FUTEX64_WAYS + w;
            Futex64Slot* s = &g_futex64[idx];
            if (!s->used || s->asid != asid || s->uaddr != uaddr) continue;
            if ((uint32_t)npick < want) {
                pick[npick++] = s->tid;
                futex64_drop64(idx);                        // 先摘再唤醒：同一个等待者不会被唤醒两次
            } else {
                left++;                                     // 剩下的留着（打点用）
            }
        }
    }
    futex64_unlock64();

    // 唤醒在临界区**外面**做（task64_wake64 会摸任务表；虽然不阻塞，但没必要占着表锁）
    int woke = 0;
    for (int i = 0; i < npick; i++) {
        if (task64_wake64(pick[i])) woke++;
    }

    dbg64_line_begin64();
    dbg64_str("[FUTEX] wake tid=");
    dbg64_dec((uint64_t)tid);
    dbg64_str(" key=0x");
    dbg64_hex64(asid);
    dbg64_str(":0x");
    dbg64_hex64(uaddr);
    dbg64_str(" woke=");
    dbg64_dec((uint64_t)woke);
    dbg64_str(" sleepers=");
    dbg64_dec((uint64_t)left);
    dbg64_nl();
    dbg64_line_end64();
    return (int64_t)woke;                                   // ★ 实际唤醒数（不是 nwake，也不是 val）
}

// ==================== 摘链（线程退出 / 被回收）====================
void futex64_thread_exit64(uint32_t tid) {
    if (tid == 0xFFFFFFFFu) return;
    int n = 0;
    futex64_lock64();
    for (int i = 0; i < FUTEX64_SLOTS; i++) {
        if (g_futex64[i].used && g_futex64[i].tid == tid) { futex64_drop64(i); n++; }
    }
    futex64_unlock64();
    (void)n;                                                // 不单独打点（退出门控已有 [MT] 行）
}

// ==================== 启动期自检 ====================
// 只用显式 asid 的助手：不需要进程上下文、不碰用户内存、不睡、不建任务。
//   bit0 = 表规模常量自洽（64 桶 × 4 路 = 256 项）
//   bit1 = 桶映射确定且在范围内
//   bit2 = 自旋锁能拿能放
//   bit3 = 登记/计数/按 tid 摘除的记账正确
//   bit4 = 桶满边界：同桶第 5 个等待者必须被拒（-1），且前面的不受影响
int futex64_selftest64() {
    int fail = 0;
    const uint64_t asid = 0xF000000000000001ULL;            // 假 asid：绝不与真 pid（小整数）撞
    const uint64_t ua   = 0x0000000123456780ULL;

    if (FUTEX64_SLOTS != 256) fail |= 1;
    if ((uint64_t)FUTEX64_SLOTS * sizeof(Futex64Slot) > (16ULL * 1024ULL)) fail |= 1;

    {
        const int b0 = futex64_bucket64(asid, ua);
        const int b1 = futex64_bucket64(asid, ua);
        if (b0 != b1) fail |= 2;                            // 确定性
        if (b0 < 0 || b0 >= FUTEX64_BUCKETS) fail |= 2;     // 范围
    }

    futex64_lock64();
    const int lock_held = g_futex64_lock64;
    futex64_unlock64();
    if (lock_held != 1 || g_futex64_lock64 != 0) fail |= 4;

    // 登记 3 个等待者 -> 计数 3 -> 按 tid 摘 1 个 -> 计数 2 -> 全摘 -> 计数 0
    futex64_lock64();
    int ins_ok = 1;
    for (int k = 0; k < 3; k++) if (futex64_insert64(asid, ua, 0x900u + (uint32_t)k) != 0) ins_ok = 0;
    const int c3 = futex64_count64(asid, ua);
    futex64_drop64(futex64_find64(asid, ua, 0x901u));
    const int c2 = futex64_count64(asid, ua);
    for (int k = 0; k < 3; k++) futex64_drop64(futex64_find64(asid, ua, 0x900u + (uint32_t)k));
    const int c0 = futex64_count64(asid, ua);
    futex64_unlock64();
    if (!ins_ok || c3 != 3 || c2 != 2 || c0 != 0) fail |= 8;

    // 桶满：同一个桶的第 5 个等待者必须被拒（-1），且前面的 4 个不受影响。
    // ★ v0.12.21 修：旧写法直接按 `ua + w*4` 硬写桶内 4 槽，再拿 `ua+0x1000` 试插 ——
    //   桶是按 (asid,uaddr) 哈希出来的，`ua+0x1000` 很可能落到**别的**桶，
    //   于是插入成功、full=0、自检假红（实测 `[FUTEX] selftest FAIL mask=16`）。
    //   正确做法：先找 5 个**真的落在同一个桶**的 uaddr，再用它们走正规入口。
    {
        const int b = futex64_bucket64(asid, ua);
        uint64_t keys[FUTEX64_WAYS + 1];
        int nk = 0;
        for (uint64_t d = 0; d < 8192ULL && nk <= FUTEX64_WAYS; d++) {
            const uint64_t k = ua + d * 8ULL;
            if (futex64_bucket64(asid, k) == b) keys[nk++] = k;
        }
        int full = 1;
        if (nk <= FUTEX64_WAYS) {
            full = 0;                                   // 找不到 5 个同桶键：自检本身不成立，报红
        } else {
            futex64_lock64();
            for (int w = 0; w < FUTEX64_WAYS; w++) {
                if (futex64_insert64(asid, keys[w], 0xA00u + (uint32_t)w) != 0) full = 0;
            }
            if (futex64_count64(asid, keys[0]) != 1) full = 0;
            if (futex64_insert64(asid, keys[FUTEX64_WAYS], 0xAFFu) == 0) full = 0;   // 必须被拒
            for (int w = 0; w < FUTEX64_WAYS; w++) {
                futex64_drop64(futex64_find64(asid, keys[w], 0xA00u + (uint32_t)w));
            }
            if (futex64_count64(asid, keys[0]) != 0) full = 0;
            futex64_unlock64();
        }
        if (!full) fail |= 16;
    }

    dbg64_line_begin64();
    dbg64_str("[FUTEX] selftest ");
    dbg64_str(fail == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fail);
    dbg64_nl();
    dbg64_line_end64();
    return fail;
}

#else  // ==================== 安装介质内核：如实不支持 ====================
// 安装介质内核没有调度器/进程表，futex 无从落地：所有入口返回 -ENOSYS（调用点如实转发）。
int64_t futex64_wait64(uint64_t, int32_t, uint64_t) { return -FUTEX64_ENOSYS; }
int64_t futex64_wake64(uint64_t, int32_t)           { return -FUTEX64_ENOSYS; }
void    futex64_thread_exit64(uint32_t)             {}
int     futex64_selftest64()                        { return 0; }
#endif  // VIMTU_INSTALLER_MEDIA
