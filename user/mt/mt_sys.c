/* user/mt/mt_sys.c - ★ 多线程 ABI 的薄封装（clone 56 / futex 202 / gettid 186 /
 *                     set_tid_address 218 / exit_group 231）
 *
 * 为什么单独一个文件（而不再往 user/lib/syscall.c 里塞）：
 *   user/lib/syscall.c 是**所有** ring3 程序共用的运行时，而这 5 条号这一轮才落地
 *   （kernel 侧还在补）；放进公共运行时会改变每个程序的链接结果与体积。放在 user/mt/
 *   下面 = 只有 user/mt/build_mt.sh 编的程序带上它，与"只加不改"的纪律一致。
 *   声明在 user/lib/vimtu64.h 与 user/lib/unistd.h（两份都有，谁先被包含都能用上）。
 *
 * 口径（照抄内核，不猜）：
 *   * 号全在 **Linux 号段**（syscall 指令，不是 int 0x80）—— 自有 ABI 没有它们；
 *   * 返回负数 = errno（本文件**原样**把负值交给调用方，不设 errno：这 5 条的
 *     errno 语义在调用点比 errno 变量更好用，见 mtprobe.c 的用法）。
 */
#include <stdint.h>
#include <vimtu64.h>

long vimtu_clone(unsigned long flags, void* stack, int* ptid, void* tls, int* ctid) {
    /* ★ v0.12.21 修：Linux x86_64 的 raw clone 参数顺序是 flags / stack / ptid / **ctid** / **tls**
     *   （rdi / rsi / rdx / r10 / r8），ctid 在 tls **前面**。这里原来按 (ptid, tls, ctid) 传，
     *   于是内核把 TLS 基址当成 clear_child_tid —— 线程退出时往 TLS 区写 0，join 等的那一格
     *   永远不变 ⇒ 主线程死在 FUTEX_WAIT 上（实测：`[MT] clear_child_tid tid=230 va=0x…8440`
     *   而主线程在 0x…8480 上等 val=230，wake=0）。本函数对外仍保留 (…, tls, ctid) 的签名，
     *   只把落到 a4/a5 的位置换对。 */
    return __v64_syscall(V64_LX_CLONE, (long)flags, (long)(uintptr_t)stack,
                         (long)(uintptr_t)ptid, (long)(uintptr_t)ctid, (long)(uintptr_t)tls);
}

long vimtu_futex(int* uaddr, int op, int val, const void* timeout) {
    return __v64_syscall(V64_LX_FUTEX, (long)(uintptr_t)uaddr, (long)op, (long)val,
                         (long)(uintptr_t)timeout, 0);
}

int vimtu_gettid(void) {
    return (int)__v64_syscall(V64_LX_GETTID, 0, 0, 0, 0, 0);
}

int vimtu_set_tid_address(int* tidptr) {
    return (int)__v64_syscall(V64_LX_SET_TID, (long)(uintptr_t)tidptr, 0, 0, 0, 0);
}

/* 不返回：内核把整组打掉（含调用者自己）。真返回了就停住 —— 绝不落到未映射地址上。 */
void vimtu_exit_group(int code) {
    (void)__v64_syscall(V64_LX_EXIT_GROUP, (long)code, 0, 0, 0, 0);
    for (;;) { }
}
