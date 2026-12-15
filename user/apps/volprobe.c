/* user/apps/volprobe.c —— 卷切换通道（自有 int 0x80 号 55 vol）的 ring-3 探针
 *
 * 这是什么：第二十九批「无切卷 syscall」的验收探针（② 挡点解锁的公共前置）。
 *   本批**不搬应用**：只开通道。探针由 tests/vol_switch_ev.py 注入**临时盘副本**的 /bin/volprobe
 *   （build64.sh 只产 build64/volprobe，**不进系统卷、不进内核**）。
 *
 * 用法（终端 `run /bin/volprobe [L1 [L2]]`，L = 盘符字母，最多 2 个）：
 *   1) 读当前卷（55 op=0）并试 dir_open("/Recycle")（dir64 50/52）
 *   2) 对每个参数字母：55 op=1 切卷 -> 再读当前卷 -> 再试 /Recycle
 *   3) 若**最后一次** /Recycle 打开成功：在 /Recycle 里写一个标记文件 vp_mark.txt（open+write+close）
 * 退出码恒 0（判据看串口 + 像素 + 宿主解析）。
 *
 * 打点契约（tests/vol_switch_ev.py 按这个 grep，格式别改；一行一次 printf）：
 *   VP55 cur rc=<rc> letter=<C|->             rc = 55 op=0 的原始返回值（>=65&&<=90 才是字母；-38 = 通道撤掉）
 *   VP55 list rc=<n> letters=<CD|->           rc = 55 op=2 的原始返回值（可浏览卷总条数；letters = 前 min(n,8) 个盘符）
 *   VP55 recy rc=<rc>                         rc = dir_open("/Recycle") 的返回值（>=0 = 打开了；-2 = 当前卷上没有）
 *   VP55 switch letter=<L> rc=<rc>            rc = 55 op=1 的原始返回值（0 = 成功；-2 = 没这个盘符；-38 = 通道撤掉）
 *   VP55 marker rc=<rc> bytes=<n>             open("/Recycle/vp_mark.txt", O_WRONLY|O_CREAT|O_TRUNC, 0644)
 *   VP55 done=0
 * 标记文件内容固定 12 字节： "volprobe-55\n"
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

#include "vimtu64.h"

#define VOL64_NR 55
#define VP_MARK_PATH "/Recycle/vp_mark.txt"
#define VP_MARK_TEXT "volprobe-55\n"

static long vol_call(long op, long a2, long a3) {
    return __v64_int80(VOL64_NR, op, a2, a3, 0);
}
static long vp_dir_open(const char* path) {
    return __v64_int80(50, (long)(unsigned long)path, 0, 0, 0);     /* 自有 ABI 50 dir_open */
}
static long vp_dir_close(long fd) {
    return __v64_int80(52, fd, 0, 0, 0);                            /* 自有 ABI 52 dir_close */
}
static void vp_print_cur(long rc) {
    if (rc >= 'A' && rc <= 'Z') printf("VP55 cur rc=%ld letter=%c\n", rc, (int)rc);
    else                        printf("VP55 cur rc=%ld letter=-\n", rc);
}

int main(int argc, char** argv) {
    /* 1) 当前卷 + 当前卷上的 /Recycle */
    vp_print_cur(vol_call(0, 0, 0));
    /* 1b) 可浏览盘符表（op=2 list, cap=8） */
    {
        unsigned char lb[8];
        for (int i = 0; i < 8; i++) lb[i] = 0xEE;
        const long lr = vol_call(2, (long)(unsigned long)lb, 8);
        printf("VP55 list rc=%ld letters=", lr);
        if (lr <= 0) {
            printf("-\n");
        } else {
            long n = lr;
            if (n > 8) n = 8;
            for (long i = 0; i < n; i++) printf("%c", (int)lb[i]);
            printf("\n");
        }
    }
    long fd = vp_dir_open("/Recycle");
    printf("VP55 recy rc=%ld\n", fd);
    int recy_ok = (fd >= 0) ? 1 : 0;
    if (fd >= 0) (void)vp_dir_close(fd);

    /* 2) 每个参数字母切一次卷，每次之后重读当前卷 + 重试 /Recycle */
    for (int i = 1; i < argc && i <= 2; i++) {
        const char L = (argv[i] && argv[i][0]) ? argv[i][0] : 0;
        const long sr = vol_call(1, (long)(unsigned char)L, 0);
        printf("VP55 switch letter=%c rc=%ld\n", L ? (int)L : '-', sr);
        vp_print_cur(vol_call(0, 0, 0));
        const long f2 = vp_dir_open("/Recycle");
        printf("VP55 recy rc=%ld\n", f2);
        recy_ok = (f2 >= 0) ? 1 : 0;
        if (f2 >= 0) (void)vp_dir_close(f2);
    }

    /* 3) 最后一次 /Recycle 打得开 -> 在系统卷 /Recycle 里落一个标记文件（宿主侧独立解析要读它） */
    if (recy_ok) {
        const int mfd = open(VP_MARK_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long wn = -1;
        if (mfd >= 0) {
            wn = (long)write(mfd, VP_MARK_TEXT, (int)sizeof(VP_MARK_TEXT) - 1);
            (void)close(mfd);
        }
        printf("VP55 marker rc=%d bytes=%ld\n", mfd, wn);
    }
    printf("VP55 done=0\n");
    return 0;
}
