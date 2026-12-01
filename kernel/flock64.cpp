// kernel/flock64.cpp - ★ v0.12.20：文件锁（flock(73) + fcntl(72) 的 F_GETLK/F_SETLK/F_SETLKW）
//
// 语义与**与 Linux 的差异**全部写在 kernel/flock64.h 的文件头里（先读那份）。
// 这里只记实现上的三个要点：
//   1) 一张**固定槽**表（FLOCK64_SLOTS 条）：{ 卷号, 路径, 属主 pid, 模式, 重入计数 }。
//      键 = (卷号, 路径) —— 不按 inode 记的原因：本内核的 VFS 没有把 inode 号暴露给
//      上层（fd64_where64 给的就是"卷 + 规范化路径"），而同一路径在同一卷上就是同一个
//      文件；rename 之后键会变 —— 这是**如实登记的差异**（Linux 按 inode，rename 不断锁）。
//      dpkg/apt/vpm 都是"锁 -> 干活 -> 释放"，干活期间不 rename 锁文件本身，所以不受影响。
//   2) 冲突判定：同属主 -> 永远成功（重入，计数 +1）；不同属主 -> 只要任一方是写锁就冲突
//      （两个读锁不冲突）。这与 flock 的语义一致。
//   3) 阻塞等待**不持任何内核锁**：先关中断做一次判定，冲突就开中断、task_sleep_ms64 让出，
//      再回来重判。等待期间绝不碰设备寄存器、绝不持有锁表的中断窗口不放。
#include "flock64.h"
#include "fd64.h"        // fd64_where64 / fd64_slot_is_tty64 / 错误码口径
#include "debug64.h"
#include "x86_64.h"      // g_ticks64 / ms_to_ticks64
// ---- 进程 / 调度器的弱引用（安装介质内核里为 0：那里没有进程，也就不用等）----
// ★ 链接名必须与 fd64.cpp 一致：proc64.h 里的这两个声明是 **C++ 链接名**（不在 extern "C"
//   块里），所以这里也不能加 extern "C" —— 加了就是"语言链接不同"的编译错误（实测）。
//   task_sleep_ms64 在 kernel/fd64.cpp 里就是以 extern "C" 声明的（那边定义也是 extern "C"）。
int  proc64_current_pid64() __attribute__((weak));
extern "C" void task_sleep_ms64(uint32_t ms) __attribute__((weak));

// ==================== 锁表 ====================
#define FLK_FREE 0
#define FLK_SH   1
#define FLK_EX   2

struct Flock64Ent {
    uint8_t used;
    uint8_t mode;                      // FLK_SH / FLK_EX
    uint8_t pad[2];
    int32_t owner;                     // pid（0 = 内核表 / 任务 0）
    int32_t cnt;                       // 同一属主的重入计数
    int32_t vol;                       // 统一卷号
    char    path[FLOCK64_PATH_MAX];
};

static Flock64Ent g_flk64[FLOCK64_SLOTS];
static uint32_t  g_flk64_used = 0;
static int g_flk64_wait_logged = 0;    // [FLOCK64] wait 行上限（防刷屏，但每把锁只打第一条）

static int flk_owner64() {
    if (proc64_current_pid64) {
        const int p = proc64_current_pid64();
        if (p >= 0) return p;
    }
    return 0;                          // 内核上下文（桌面/终端/安装介质）
}

static int flk_str_eq(const char* a, const char* b) {
    int i = 0;
    for (; a[i] && b[i]; i++) if (a[i] != b[i]) return 0;
    return a[i] == b[i];
}

// 找 (vol, path) 那一条；没有返回 -1
static int flk_find64(int vol, const char* path) {
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) {
        if (!g_flk64[i].used) continue;
        if (g_flk64[i].vol != vol) continue;
        if (flk_str_eq(g_flk64[i].path, path)) return i;
    }
    return -1;
}

// 冲突判定：want 模式 vs 现任模式（同属主不算冲突，由调用方先判）
static int flk_conflict64(int have, int want) {
    if (have == FLK_EX || want == FLK_EX) return 1;
    return 0;                          // 两个共享锁不冲突
}

// 取一条空槽；满了返回 -1
static int flk_alloc64() {
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) {
        if (!g_flk64[i].used) return i;
    }
    return -1;
}

static void flk_dbg_entry64(const char* tag, int pid, const char* path, const char* op,
                            int nb, int rc) {
    dbg64_line_begin64();
    dbg64_str("[FLOCK64] ");
    dbg64_str(tag);
    dbg64_str(" pid=");
    dbg64_dec((uint64_t)(pid < 0 ? 0 : pid));
    dbg64_str(" path=");
    dbg64_str(path ? path : "-");
    if (op) {
        dbg64_str(" op=");
        dbg64_str(op);
        dbg64_str(" nb=");
        dbg64_dec((uint64_t)(nb ? 1 : 0));
    }
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(rc < 0 ? (uint64_t)(-rc) : (uint64_t)rc));
    if (rc < 0) dbg64_str(" (err)");
    dbg64_str(" hold=");
    dbg64_dec((uint64_t)g_flk64_used);
    dbg64_nl();
    dbg64_line_end64();
}

static void flk_dbg_deny64(int pid, const char* why, const char* path) {
    dbg64_line_begin64();
    dbg64_str("[FLOCK64] deny pid=");
    dbg64_dec((uint64_t)(pid < 0 ? 0 : pid));
    dbg64_str(" why=");
    dbg64_str(why);
    dbg64_str(" path=");
    dbg64_str(path ? path : "-");
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 核心：取 / 放 ====================
// 返回 0 成功；-EBADF/-EINVAL/-ENOLCK/-EAGAIN。blocking=1 时冲突会让出等待。
static int flk_take64(int vol, const char* path, int want, int blocking, int nb) {
    const int pid = flk_owner64();
    const uint64_t t0 = (uint64_t)g_ticks64;
    const uint64_t wait_max = (uint64_t)ms_to_ticks64(FLOCK64_WAIT_MS);
    int logged_wait = 0;

    for (;;) {
        uint64_t fl = dbg64_irq_save64();
        const int idx = flk_find64(vol, path);
        if (idx >= 0) {
            if (g_flk64[idx].owner == pid) {
                // 同属主：模式取"更强者"，计数 +1（flock 里 dup 出来的 fd 反复加锁就是这个语义）
                if (want == FLK_EX) g_flk64[idx].mode = FLK_EX;
                if (g_flk64[idx].cnt < 0x7FFFFFFF) g_flk64[idx].cnt++;
                dbg64_irq_restore64(fl);
                return 0;
            }
            if (!flk_conflict64(g_flk64[idx].mode, want)) {
                // 不冲突（两个共享锁）：**各自一条**（属主不同，必须分开记）
                const int slot = flk_alloc64();
                if (slot < 0) { dbg64_irq_restore64(fl); flk_dbg_deny64(pid, "slot", path); return -FLOCK64_ENOLCK; }
                g_flk64[slot].used = 1;
                g_flk64[slot].mode = (uint8_t)want;
                g_flk64[slot].owner = pid;
                g_flk64[slot].cnt = 1;
                g_flk64[slot].vol = vol;
                int i = 0;
                for (; path[i] && i < FLOCK64_PATH_MAX - 1; i++) g_flk64[slot].path[i] = path[i];
                g_flk64[slot].path[i] = 0;
                g_flk64_used++;
                dbg64_irq_restore64(fl);
                return 0;
            }
            // 冲突
            const int holder = g_flk64[idx].owner;
            dbg64_irq_restore64(fl);
            if (nb || !blocking) return -FLOCK64_EAGAIN;
            if (!task_sleep_ms64) return -FLOCK64_EAGAIN;      // 没有调度器：无处可等（如实）
            if (!logged_wait && g_flk64_wait_logged < 16) {
                logged_wait = 1;
                g_flk64_wait_logged++;
                dbg64_line_begin64();
                dbg64_str("[FLOCK64] wait pid=");
                dbg64_dec((uint64_t)pid);
                dbg64_str(" path=");
                dbg64_str(path);
                dbg64_str(" holder=");
                dbg64_dec((uint64_t)holder);
                dbg64_str(" ms=0");
                dbg64_nl();
                dbg64_line_end64();
            }
        } else {
            const int slot = flk_alloc64();
            if (slot < 0) { dbg64_irq_restore64(fl); flk_dbg_deny64(pid, "slot", path); return -FLOCK64_ENOLCK; }
            g_flk64[slot].used = 1;
            g_flk64[slot].mode = (uint8_t)want;
            g_flk64[slot].owner = pid;
            g_flk64[slot].cnt = 1;
            g_flk64[slot].vol = vol;
            int i = 0;
            for (; path[i] && i < FLOCK64_PATH_MAX - 1; i++) g_flk64[slot].path[i] = path[i];
            g_flk64[slot].path[i] = 0;
            g_flk64_used++;
            dbg64_irq_restore64(fl);
            return 0;
        }
        // 真阻塞：让出 CPU 再回来重判
        if ((uint64_t)g_ticks64 - t0 >= wait_max) return -FLOCK64_EAGAIN;
        task_sleep_ms64(FLOCK64_POLL_MS);
    }
}

// 放一把（(vol,path) + 本 pid）。返回 1 = 放下了，0 = 本来就没拿。
static int flk_drop64(int vol, const char* path) {
    const int pid = flk_owner64();
    const uint64_t fl = dbg64_irq_save64();
    const int idx = flk_find64(vol, path);
    int dropped = 0;
    if (idx >= 0 && g_flk64[idx].owner == pid) {
        if (g_flk64[idx].cnt > 1) {
            g_flk64[idx].cnt--;
        } else {
            g_flk64[idx].used = 0;
            g_flk64[idx].cnt = 0;
            g_flk64[idx].path[0] = 0;
            if (g_flk64_used > 0) g_flk64_used--;
            dropped = 1;
        }
    }
    dbg64_irq_restore64(fl);
    return dropped;
}

// fd -> (vol, path)。失败写错误码。is_tty / pipe 一律 -EINVAL（Linux 同）。
static int flk_where64(int fd, int* out_vol, char* path, int cap) {
    if (fd < 0 || fd >= (int)FD64_MAX) return -FLOCK64_EBADF;
    if (!fd64_slot_used64(fd)) return -FLOCK64_EBADF;
    if (fd64_slot_is_tty64(fd)) return -FLOCK64_EINVAL;
    const int r = fd64_where64(fd, out_vol, path, cap);
    if (r == -FD64_EINVAL) return -FLOCK64_EINVAL;   // pipe / 目录没有锁语义
    if (r != 0) return -FLOCK64_EBADF;
    return 0;
}

// ==================== flock(73) ====================
int flock64_flock64(int fd, int op) {
    const int pid = flk_owner64();
    const int want_sh = (op & FLOCK64_LOCK_SH) != 0;
    const int want_ex = (op & FLOCK64_LOCK_EX) != 0;
    const int want_un = (op & FLOCK64_LOCK_UN) != 0;
    const int nb = (op & FLOCK64_LOCK_NB) != 0;
    // 必须**恰好**一个动作（Linux 同：SH|EX 同时给 = EINVAL）
    if ((want_sh + want_ex + want_un) != 1) {
        flk_dbg_deny64(pid, "badop", "-");
        return -FLOCK64_EINVAL;
    }
    char path[FLOCK64_PATH_MAX];
    int vol = -1;
    path[0] = 0;
    const int wr = flk_where64(fd, &vol, path, (int)sizeof(path));
    if (wr != 0) {
        if (wr == -FLOCK64_EINVAL) flk_dbg_deny64(pid, "badfd", "(pipe)");
        else flk_dbg_deny64(pid, "badfd", "-");
        return wr;
    }
    int rc;
    if (want_un) {
        (void)flk_drop64(vol, path);
        rc = 0;
    } else {
        rc = flk_take64(vol, path, want_ex ? FLK_EX : FLK_SH, 1, nb);
    }
    flk_dbg_entry64("flock", pid, path, want_un ? "un" : (want_ex ? "ex" : "sh"), nb, rc);
    return rc;
}

// ==================== fcntl(72) 的记录锁 ====================
static int flk_type_to_mode64(int type) {
    if (type == FLOCK64_F_RDLCK) return FLK_SH;
    if (type == FLOCK64_F_WRLCK) return FLK_EX;
    return 0;
}
static const char* flk_type_name64(int type) {
    if (type == FLOCK64_F_RDLCK) return "rd";
    if (type == FLOCK64_F_WRLCK) return "wr";
    return "un";
}

int flock64_setlk64(int fd, int type, int blocking) {
    const int pid = flk_owner64();
    if (type != FLOCK64_F_RDLCK && type != FLOCK64_F_WRLCK && type != FLOCK64_F_UNLCK) {
        flk_dbg_deny64(pid, "badop", "-");
        return -FLOCK64_EINVAL;
    }
    char path[FLOCK64_PATH_MAX];
    int vol = -1;
    path[0] = 0;
    const int wr = flk_where64(fd, &vol, path, (int)sizeof(path));
    if (wr != 0) { flk_dbg_deny64(pid, "badfd", "-"); return wr; }
    int rc;
    if (type == FLOCK64_F_UNLCK) {
        (void)flk_drop64(vol, path);
        rc = 0;
    } else {
        rc = flk_take64(vol, path, flk_type_to_mode64(type), blocking ? 1 : 0, blocking ? 0 : 1);
    }
    flk_dbg_entry64(blocking ? "fcntl setlkw" : "fcntl setlk", pid, path,
                    flk_type_name64(type), blocking ? 0 : 1, rc);
    return rc;
}

int flock64_getlk64(int fd, int type, int* out_type, int* out_pid) {
    const int pid = flk_owner64();
    if (!out_type || !out_pid) return -FLOCK64_EINVAL;
    *out_type = FLOCK64_F_UNLCK;
    *out_pid = 0;
    char path[FLOCK64_PATH_MAX];
    int vol = -1;
    path[0] = 0;
    const int wr = flk_where64(fd, &vol, path, (int)sizeof(path));
    if (wr != 0) { flk_dbg_deny64(pid, "badfd", "-"); return wr; }
    const int want = flk_type_to_mode64(type);
    const uint64_t fl = dbg64_irq_save64();
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) {
        if (!g_flk64[i].used) continue;
        if (g_flk64[i].vol != vol) continue;
        if (!flk_str_eq(g_flk64[i].path, path)) continue;
        if (g_flk64[i].owner == pid) continue;                     // 自己的锁不算冲突
        if (!want) continue;                                      // F_UNLCK 查询：没有冲突可言
        if (flk_conflict64(g_flk64[i].mode, want)) {
            *out_type = (g_flk64[i].mode == FLK_EX) ? FLOCK64_F_WRLCK : FLOCK64_F_RDLCK;
            *out_pid = g_flk64[i].owner;
            break;
        }
    }
    const int rep_type = *out_type;
    const int rep_pid = *out_pid;
    dbg64_irq_restore64(fl);
    dbg64_line_begin64();
    dbg64_str("[FLOCK64] fcntl pid=");
    dbg64_dec((uint64_t)pid);
    dbg64_str(" path=");
    dbg64_str(path);
    dbg64_str(" cmd=getlk type=");
    dbg64_str(flk_type_name64(rep_type));
    dbg64_str(" holder=");
    dbg64_dec((uint64_t)rep_pid);
    dbg64_str(" rc=0 hold=");
    dbg64_dec((uint64_t)g_flk64_used);
    dbg64_nl();
    dbg64_line_end64();
    return 0;
}

// ==================== 生命周期 ====================
int flock64_proc_release64(int pid) {
    if (pid < 0) return 0;
    int n = 0;
    const uint64_t fl = dbg64_irq_save64();
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) {
        if (!g_flk64[i].used) continue;
        if (g_flk64[i].owner != pid) continue;
        g_flk64[i].used = 0;
        g_flk64[i].cnt = 0;
        g_flk64[i].path[0] = 0;
        if (g_flk64_used > 0) g_flk64_used--;
        n++;
    }
    dbg64_irq_restore64(fl);
    if (n > 0) {
        dbg64_line_begin64();
        dbg64_str("[FLOCK64] release pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" n=");
        dbg64_dec((uint64_t)n);
        dbg64_nl();
        dbg64_line_end64();
    }
    return n;
}

// fd 关闭时放掉"本进程在 (vol,path) 上的锁"（POSIX 记录锁语义；也贴近 flock 的
// "所有引用该打开文件的 fd 都关了才释放"）。由 fd64_close64 用 weak 引用调用 ——
// 没有这条，一个程序 close 了锁文件却没退出，锁会一直被它占着。
void flock64_on_close64(int fd) {
    if (fd < 0) return;
    char path[FLOCK64_PATH_MAX];
    int vol = -1;
    path[0] = 0;
    if (flk_where64(fd, &vol, path, (int)sizeof(path)) != 0) return;
    (void)flk_drop64(vol, path);
}

int flock64_held_count64() { return (int)g_flk64_used; }

// ==================== 自检（只验表逻辑，不碰磁盘、不需要第二个进程）====================
// 用**假 pid** 直接操作 flk_take64/flk_drop64 做不到（它们用 flk_owner64() 取当前 pid），
// 所以这里直接操作表：这是"书的记账对不对"的自检，**不是**跨进程阻塞的证明。
// 跨进程阻塞由 ring3 夹具（tests/flock64_test.py + vpm lockprobe）证明。
int flock64_selftest64() {
    int fail = 0;
    // ① 槽位分配 / 查找 / 释放
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) { g_flk64[i].used = 0; g_flk64[i].path[0] = 0; }
    g_flk64_used = 0;
    Flock64Ent* a = &g_flk64[0];
    a->used = 1; a->mode = FLK_EX; a->owner = 111; a->cnt = 1; a->vol = 0;
    const char* pth = "/var/lib/vpm/lock";
    int k = 0;
    for (; pth[k] && k < FLOCK64_PATH_MAX - 1; k++) a->path[k] = pth[k];
    a->path[k] = 0;
    g_flk64_used = 1;
    if (flk_find64(0, "/var/lib/vpm/lock") != 0) fail |= 1;      // 找得到
    if (flk_find64(1, "/var/lib/vpm/lock") >= 0) fail |= 2;      // 卷号不同 = 不是同一把
    if (flk_find64(0, "/var/lib/vpm/lockX") >= 0) fail |= 4;     // 路径严格比较
    // ② 冲突判定
    if (!flk_conflict64(FLK_EX, FLK_SH)) fail |= 8;              // 写锁挡读锁
    if (!flk_conflict64(FLK_SH, FLK_EX)) fail |= 16;             // 读锁挡写锁
    if (flk_conflict64(FLK_SH, FLK_SH)) fail |= 32;              // 两个读锁不冲突
    // ③ 上限：槽满要能如实报 -ENOLCK（这里只验 flk_alloc64 的边界）
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) g_flk64[i].used = 1;
    if (flk_alloc64() >= 0) fail |= 64;
    g_flk64[FLOCK64_SLOTS - 1].used = 0;
    if (flk_alloc64() != (int)FLOCK64_SLOTS - 1) fail |= 128;
    // 收尾：清空（自检不能留下任何锁）
    for (int i = 0; i < (int)FLOCK64_SLOTS; i++) { g_flk64[i].used = 0; g_flk64[i].cnt = 0; g_flk64[i].path[0] = 0; }
    g_flk64_used = 0;
    dbg64_line_begin64();
    dbg64_str("[FLOCK64] selftest ");
    if (fail == 0) dbg64_str("PASS");
    else { dbg64_str("FAIL mask="); dbg64_dec((uint64_t)fail); }
    dbg64_nl();
    dbg64_line_end64();
    return fail;
}
