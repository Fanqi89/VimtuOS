/* user/apps/rvirtprobe.c —— 回收站虚拟项通道（自有 int 0x80 号 54 recycle_virt）的 ring-3 探针
 *
 * 这是什么：第二十八批「回收站虚拟项 ui.desktop.icons 的 ring-3 读写通道」的验收探针。
 *   本批**不搬应用**（回收站窗口仍在内核里，desktopops64.cpp），所以通道验收不走 /bin/xxx.elf 应用，
 *   而走这个自足的小探针 —— 由 tests/recycle_virt_ev.py 注入到**临时盘副本**的 /bin/rvirtprobe
 *   （build64.sh 只产 build64/rvirtprobe，**不进系统卷、不进内核**：系统卷内容一字不动）。
 *
 * 用法（终端里 `run /bin/rvirtprobe <op> [kind]`；argv 由 crt0.S 从 ELF 入口初始栈取）：
 *   list             调 54 op=0（cap=8），打印虚拟项条数与 kind 列表
 *   restore <kind>   调 54 op=1
 *   delete  <kind>   调 54 op=2
 *   badop            调 54 op=7（期望 -22 EINVAL）
 *   badkind          调 54 op=1 kind=200（期望 -22 EINVAL）
 *
 * 打点契约（tests/recycle_virt_ev.py 按这个 grep，格式别改；一行一次 printf）：
 *   RV54 list rc=<rc> n=<n> kinds=<k0,k1,...|->
 *   RV54 restore kind=<k> rc=<rc>
 *   RV54 delete kind=<k> rc=<rc>
 *   RV54 badop rc=<rc>
 *   RV54 badkind rc=<rc>
 *   RV54 usage: ...
 *   RV54 done=0
 * （rc = 系统调用原始返回值：>=0 = 成功；负数 = -errno；通道被反向对照开关撤掉时是 -38 = -ENOSYS。）
 *
 * 口径：与 /bin/monitor.elf、/bin/about.elf 同一套 user/lib（printf + __v64_int80 + main(argc,argv)）。
 *   **不建窗口、不调 wl**：本探针只验通道（串口 + 内核打点），像素判据由验收脚本对
 *   **内核回收站窗口**截图取（虚拟行在/不在），不由探针画。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "vimtu64.h"

#define RVIRT64_NR 54

static long rv_call(long op, long a2, long a3) {
    return __v64_int80(RVIRT64_NR, op, a2, a3, 0);
}

int main(int argc, char** argv) {
    const char* op = (argc >= 2 && argv && argv[1]) ? argv[1] : "";
    if (!op[0] || !strcmp(op, "list")) {
        unsigned char buf[8];
        for (int i = 0; i < 8; i++) buf[i] = 0xEE;      /* 预置哨兵：没被内核写到的字节一眼看得出 */
        const long rc = rv_call(0, (long)(unsigned long)buf, 8);
        printf("RV54 list rc=%ld n=%ld kinds=", rc, rc);
        if (rc <= 0) {
            printf("-\n");
        } else {
            long n = rc;
            if (n > 8) n = 8;
            for (long i = 0; i < n; i++) {
                if (i) printf(",");
                printf("%ld", (long)buf[i]);
            }
            printf("\n");
        }
    } else if (!strcmp(op, "restore") || !strcmp(op, "delete")) {
        const long kind = (argc >= 3 && argv && argv[2]) ? (long)atoi(argv[2]) : -1;
        const long rc = rv_call(!strcmp(op, "restore") ? 1 : 2, kind, 0);
        printf("RV54 %s kind=%ld rc=%ld\n", op, kind, rc);
    } else if (!strcmp(op, "badop")) {
        const long rc = rv_call(7, 0, 0);
        printf("RV54 badop rc=%ld\n", rc);
    } else if (!strcmp(op, "badkind")) {
        const long rc = rv_call(1, 200, 0);
        printf("RV54 badkind rc=%ld\n", rc);
    } else {
        printf("RV54 usage: list | restore <kind> | delete <kind> | badop | badkind\n");
    }
    printf("RV54 done=0\n");
    return 0;
}
