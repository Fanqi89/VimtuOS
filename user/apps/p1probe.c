/* user/apps/p1probe.c —— 「P1 explorer ring-3 最小前置接口批」（第三十六批）的 ring-3 探针
 *
 * 这是什么：本批**不搬应用**、只开 P1 的两个接口（与 expprobe / crossprobe 同一条纪律：
 *   探针不进系统卷、不进内核；build64.sh 只产 build64/p1probe；tests/explorer_p1_ev.py 把它
 *   注入临时盘副本的 /bin/p1probe，终端 `elfrun bg /bin/p1probe` 发射）。
 *
 * 本批的面（单变量开关 = kernel/p1_64.h 的 EXPLORER_P1_CHANNEL）：
 *   1) ABI 54 op=6 to_recycle(letter, path_va) —— 删除入回收站（转发 trash64_put64）
 *   2) int 0x80 号 37 cfg_read(op)             —— 只读配置位（op=0 show_system / op=1 lang_zh）
 *   另：用第三十四批已收的 ABI 54 op=5 drop_file 把一个文件放到桌面当 op=6 的前置（像素判据用）。
 *
 * 打点契约（tests/explorer_p1_ev.py 按这个 grep；**每行一次 printf** —— 多 printf 拼行会被 PIT 插行；格式别改）：
 *   [P1] ver=1 pid=<n>
 *   [P1] phase=cfg|drop|icon|recycle|gone|base|err
 *   P1 cfg c0=<rc> c1=<rc> op9=<rc>
 *   P1 drop call rc=<rc> before=<n> after=<n> mk=<fd> bytes=<n>
 *   P1 recyc call rc=<rc> before=<n>
 *   P1 err e1=<rc> e2=<rc> e3=<rc> e4=<rc> e5=<rc> op9=<rc>
 *   P1 recyc again rc=<rc>
 *   P1 done=0
 *
 * 退出码恒 0（判据看串口 + 像素 + 宿主解析）。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"

#define RVIRT_NR        54          /* ABI 54 recycle_virt（op=6 to_recycle 是本批新面） */
#define CFG_NR          37          /* 本批新号：只读配置位 cfg_read */
#define P1_DROP_SRC     "/tmp/p1_drop.txt"
#define P1_DROP_TEXT    "p1-recycle\n"          /* 11 B */
#define P1_DROP_LETTER  'C'
#define P1_DROP_DEST    "/home/vimtu/Desktop/p1_drop.txt"

static long rv_call(long op, long a2, long a3, long a4) {
    return __v64_int80(RVIRT_NR, op, a2, a3, a4);
}
static long cfg_call(long op) {
    return __v64_int80(CFG_NR, op, 0, 0, 0);
}
static long pack_xy(long x, long y) {
    return (long)(((uint64_t)(uint32_t)(int32_t)x) | ((uint64_t)(uint32_t)(int32_t)y << 32));
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("[P1] ver=1 pid=%d\n", getpid());

    /* ---------- 0) 先睡 6000 tick-ms：测试在这段时间按 Ctrl+Shift+W 把终端最小化 -> 桌面可见 ----------
     *   （与 crossprobe 同口径：TCG 下 PIT tick 比墙钟快 ~1.4× -> 窗口按 3-4 倍余量取） */
    vimtu64_sleep_ms(6000);

    /* ---------- 1) cfg 只读口（int 0x80 号 37） ---------- */
    printf("[P1] phase=cfg\n");
    {
        const long c0 = cfg_call(0);            /* ui.explorer.show_system（默认 0） */
        const long c1 = cfg_call(1);            /* ui.lang 中文位（默认 1） */
        const long c9 = cfg_call(9);            /* 非法 op：on -> -22；off -> -38（整条 case 37 被 EXPLORER_P1_CHANNEL 撤掉） */
        printf("P1 cfg c0=%d c1=%d op9=%d\n", (int)c0, (int)c1, (int)c9);
    }

    /* ---------- 2) op=5 drop_file 把文件放到桌面（第三十四批已收接口；op=6 的前置） ---------- */
    printf("[P1] phase=drop\n");
    {
        const int fd = open(P1_DROP_SRC, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long wn = -1;
        if (fd >= 0) {
            wn = (long)write(fd, P1_DROP_TEXT, (int)sizeof(P1_DROP_TEXT) - 1);
            (void)close(fd);
        }
        const long before = rv_call(3, 0, 0, 0);            /* op=3 desktop() -> g_n */
        const long rc0 = rv_call(5, (long)(unsigned char)P1_DROP_LETTER, pack_xy(600, 420),
                                 (long)(uintptr_t)P1_DROP_SRC);
        const long after = rv_call(3, 0, 0, 0);
        printf("P1 drop call rc=%d before=%d after=%d mk=%d bytes=%d\n",
               (int)rc0, (int)before, (int)after, fd, (int)wn);
    }

    /* ---------- 3) 图标窗：测试在这窗口里截「有图标」的桌面像素 ---------- */
    printf("[P1] phase=icon\n");
    vimtu64_sleep_ms(8000);

    /* ---------- 4) op=6 to_recycle：删除入回收站（转发 trash64_put64） ---------- */
    printf("[P1] phase=recycle\n");
    {
        const long before = rv_call(3, 0, 0, 0);
        const long rc = rv_call(6, (long)(unsigned char)P1_DROP_LETTER, (long)(uintptr_t)P1_DROP_DEST, 0);
        printf("P1 recyc call rc=%d before=%d\n", (int)rc, (int)before);
    }

    /* ---------- 5) 消失窗：测试在这窗口里截「图标消失」的桌面像素（桌面项按 vfs 世代实时刷新） ---------- */
    printf("[P1] phase=gone\n");
    vimtu64_sleep_ms(8000);

    /* ---------- 5b) 基线窗（★ 放在最后）：此时桌面已被 drop/recycle 的整屏重绘刷干净 ——
     *   「最小化终端」那一帧在负载高时可能还没把窗口像素刷掉（[DOCK64] minimize fly frames=0），
     *   所以无图标基线不放最前面；这里的视觉状态与「drop 之前的干净桌面」相同（3 个默认项、无 p1_drop 图标）。 */
    printf("[P1] phase=base\n");
    vimtu64_sleep_ms(6000);

    /* ---------- 6) 错面（on: e1=-2 e2=-22 e3=-14 e4=-22 e5=-22 op9=-22；off: e1..e5 全 -38、op9=-22） ---------- */
    printf("[P1] phase=err\n");
    {
        const long e1 = rv_call(6, (long)(unsigned char)'Q', (long)(uintptr_t)P1_DROP_DEST, 0);  /* 没有这个盘符 -> -2 */
        const long e2 = rv_call(6, (long)(unsigned char)'1', (long)(uintptr_t)P1_DROP_DEST, 0);  /* letter 非法 -> -22 */
        const long e3 = rv_call(6, (long)(unsigned char)P1_DROP_LETTER, 0x10, 0);                /* 坏指针 -> -14 */
        const long e4 = rv_call(6, (long)(unsigned char)P1_DROP_LETTER,
                                (long)(uintptr_t)"tmp/rel.txt", 0);                              /* 非绝对路径 -> -22 */
        const long e5 = rv_call(6, (long)((1 << 16) | (unsigned char)P1_DROP_LETTER),
                                (long)(uintptr_t)P1_DROP_DEST, 0);                              /* a2 高位脏 -> -22 */
        const long c9 = rv_call(9, 0, 0, 0);                                                     /* 非法 op -> -22 */
        printf("P1 err e1=%d e2=%d e3=%d e4=%d e5=%d op9=%d\n",
               (int)e1, (int)e2, (int)e3, (int)e4, (int)e5, (int)c9);
    }

    /* ---------- 7) 再试一次同一条目（on: 已被搬走 -> -2；off: -38） ---------- */
    {
        const long again = rv_call(6, (long)(unsigned char)P1_DROP_LETTER,
                                   (long)(uintptr_t)P1_DROP_DEST, 0);
        printf("P1 recyc again rc=%d\n", (int)again);
    }

    printf("P1 done=0\n");
    return 0;
}
