/* user/apps/expprobe.c —— 「explorer 前置接口批」的 ring-3 探针
 *
 * 这是什么：本批**不搬应用**、只开接口（与 volprobe / rvirtprobe 同一条纪律：探针不进系统卷、
 *   不进内核；build64.sh 只产 build64/expprobe；tests/explorer_prep_ev.py 把它注入**临时盘副本**
 *   的 /bin/expprobe（卷内落点 /usr/bin/expprobe，mode 0755），再 `run /bin/expprobe` 取证）。
 *
 * 本批新增的三个面（单变量开关 = kernel/fd64.h 的 EXPLORER_PREP64_CHANNEL）：
 *   1) ABI 55 op=3 info(sel, out_va)：盘符表一条的 48 B 定长数值记录（同号加 op、不扩表）；
 *   2) ABI 56 dir_page(path, out, cap, cursor)：dir64 续读通道（按游标转发既有 fs64_list64；
 *      **不扩 FD64_DIR_CACHE=64**；ABI 50/51/52 一行不动，旧 64 条封顶语义照旧）；
 *   3) fd64_norm_path64 接受 UTF-8 / 空格（与 vfs64 的名字尺子同一口径；与 FD64_PATH_MAX 无关）。
 *
 * 打点契约（tests/explorer_prep_ev.py 按这个 grep，格式别改；一行一次 printf）：
 *   EP56 cur rc=<rc> letter=<C|->
 *   EP56 info idx=<i> rc=0 letter=<L|-> fskind=<n> skip=<n> flags=<02X> disk=<n> part=<n> start=<n> sectors=<n> total_kb=<n> free_kb=<n> slot=<n> fatvol=<n> vol=<n>
 *   EP56 info idx=<i> rc=<rc>                 （rc != 0：越界 -2 等，循环到此为止）
 *   EP56 info n=<present 条数>
 *   EP56 infol sel=<C|D> rc=<rc> letter=<L> fskind=<n> skip=<n> flags=<02X> total_kb=<n> free_kb=<n>
 *   EP56 info badsel rc=<rc>   / EP56 info absent rc=<rc>   / EP56 info wide rc=<rc>   / EP56 info badptr rc=<rc>
 *   EP56 page path=<p> call=<k> rc=<bytes> total=<n> got=<n> next=<n> bytes=<n>
 *   EP56 page path=<p> call=<k> rc=0 total=<n> got=0          （EOF；缓冲里没有写任何东西）
 *   EP56 dir path=<p> items=<n> calls=<k> total=<n>
 *   EP56 page <tinycap|bigcap|badptr|nopath|isfile|widecur|emptypath> rc=<rc>
 *   EP56 old64 path=<p> items=<n>             （ABI 50/51/52 旧语义：64 条封顶）
 *   EP56 cjk mkdir rc=<rc>
 *   EP56 cjk diropen rc=<rc> items=<n>
 *   EP56 cjk write rc=<n> readback rc=<n> data=<文本>
 *   EP56 ctl rc=<rc>                          （控制字符仍拒 -22）
 *   EP56 switch D rc=<rc> / EP56 switch C rc=<rc>
 *   EP56 fat space diropen rc=<rc> items=<n> first=<name>
 *   EP56 marker rc=<fd> bytes=<n>             （/Recycle/ep_mark.txt = "expprobe-56\n" 12 B）
 *   EP56 done=0
 *
 * 退出码恒 0（判据看串口 + 像素 + 宿主解析）。
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>

#include "vimtu64.h"

#define VOL64_NR 55
#define DIRPAGE_NR 56
#define MARK_PATH "/Recycle/ep_mark.txt"
#define MARK_TEXT "expprobe-56\n"
#define CJK_DIR  "/tmp/ep新建"
#define CJK_FILE "/tmp/ep新建/f.txt"

static long ep_vol(long op, long a2, long a3) { return __v64_int80(VOL64_NR, op, a2, a3, 0); }
static long ep_dir_open(const char* p) { return __v64_int80(50, (long)(unsigned long)p, 0, 0, 0); }
static long ep_dir_read(long fd, void* buf, long cap) {
    return __v64_int80(51, fd, (long)(unsigned long)buf, cap, 0);
}
static long ep_dir_close(long fd) { return __v64_int80(52, fd, 0, 0, 0); }
static long ep_dir_page(const char* p, void* out, long cap, long cur) {
    return __v64_int80(DIRPAGE_NR, (long)(unsigned long)p, (long)(unsigned long)out, cap, cur);
}
/* ★ mkdir(83) 是 **Linux 号段**（syscall 指令，不是 int 0x80 —— int 0x80 的 case 83 不存在，走 default 返回 -1）；
 *   与 user/store/vs_io.c:181 的 `__v64_syscall(83, path, 0755, 0,0,0)` 同一条路。 */
static long ep_mkdir83(const char* p) { return __v64_syscall(83, (long)(unsigned long)p, 0755, 0, 0, 0); }

static unsigned ep_rd32(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}
static unsigned long long ep_rd64(const unsigned char* p) {
    return (unsigned long long)ep_rd32(p) | ((unsigned long long)ep_rd32(p + 4) << 32);
}

/* 用 ABI 51 的旧接口把一个目录读到 EOF，按记录头逐条解析计数（不依赖内核文本）。 */
static int ep_count_dir64(const char* path, long* out_fd) {
    static unsigned char b[1024];
    const long fd = ep_dir_open(path);
    if (out_fd) *out_fd = fd;
    if (fd < 0) return -1;
    int items = 0;
    for (int guard = 0; guard < 64; guard++) {
        const long rc = ep_dir_read(fd, b, 1024);
        if (rc <= 0) break;
        unsigned off = 0;
        while (off + 13u <= (unsigned)rc) {
            const unsigned nl = (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
            off += 12u + nl + 1u;
            items++;
        }
    }
    (void)ep_dir_close(fd);
    return items;
}

/* ABI 56：按游标把整个目录取全（页头 16 B + 记录区），打印每页 + 汇总。 */
static void ep_page_dir(const char* path) {
    static unsigned char buf[1024];
    long cur = 0;
    int calls = 0;
    int sum = 0;
    int parsed = 0;
    unsigned last_total = 0;
    for (int guard = 0; guard < 64; guard++) {
        const long rc = ep_dir_page(path, buf, 1024, cur);
        if (rc == 0) {
            printf("EP56 page path=%s call=%d rc=0 total=%u got=0\n", path, calls, last_total);
            break;
        }
        if (rc < 0) {
            printf("EP56 page path=%s call=%d rc=%ld\n", path, calls, rc);
            break;
        }
        const unsigned total = ep_rd32(buf + 0);
        const unsigned got = ep_rd32(buf + 4);
        const unsigned next = ep_rd32(buf + 8);
        const unsigned bytes = ep_rd32(buf + 12);
        printf("EP56 page path=%s call=%d rc=%ld total=%u got=%u next=%u bytes=%u\n",
               path, calls, rc, total, got, next, bytes);
        /* 记录区按 ABI 51 的记录格式逐条解析（12 B 头 + name + NUL）：总和必须 == bytes-16 */
        unsigned off = 16;
        int ok = (bytes == (unsigned)rc);
        int nrec = 0;
        while (off + 13u <= (unsigned)rc) {
            const unsigned nl = (unsigned)buf[off] | ((unsigned)buf[off + 1] << 8);
            if (nl > 31u || off + 12u + nl + 1u > (unsigned)rc) { ok = 0; break; }
            if (calls == 0 && nrec == 0) {
                const unsigned kind = buf[off + 2];
                const unsigned sz = ep_rd32(buf + off + 4);
                char nm[40];
                for (unsigned k = 0; k < nl; k++) nm[k] = (char)buf[off + 12u + k];
                nm[nl] = 0;
                printf("EP56 rec path=%s kind=%u size=%u name=%s\n", path, kind, sz, nm);
            }
            off += 12u + nl + 1u;
            nrec++;
        }
        if (ok && nrec != (int)got) ok = 0;
        if (ok) parsed += nrec;
        sum += (int)got;
        last_total = total;
        cur = (long)next;
        calls++;
        if (got == 0) break;
    }
    /* EOF 不该写任何字节：缓冲填 0x5A 再调一次（游标此刻在末尾）-> rc 必须 0 且哨兵不变 */
    {
        static unsigned char eofb[64];
        for (int k = 0; k < 64; k++) eofb[k] = 0x5A;
        const long rc2 = ep_dir_page(path, eofb, 64, cur);
        int untouched = 1;                       // 只看哨兵：与 rc 无关（ON -> rc=0；OFF -> rc=-38，两种都不许写）
        for (int k = 0; k < 64; k++) if (eofb[k] != 0x5A) untouched = 0;
        printf("EP56 eof path=%s rc=%ld untouched=%d\n", path, rc2, untouched);
    }
    printf("EP56 dir path=%s items=%d calls=%d total=%u parsed=%d\n", path, sum, calls, last_total, parsed);
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    /* ---------- 0) 当前卷（ABI 55 op=0；本批没动它） ---------- */
    {
        const long rc = ep_vol(0, 0, 0);
        if (rc >= 'A' && rc <= 'Z') printf("EP56 cur rc=%ld letter=%c\n", rc, (int)rc);
        else                        printf("EP56 cur rc=%ld letter=-\n", rc);
    }

    /* ---------- 1) ABI 55 op=3 info：按表下标遍历（0..23，越界 -2 停） ---------- */
    {
        unsigned char rec[48];
        int n = 0;
        for (int i = 0; i < 24; i++) {
            for (int k = 0; k < 48; k++) rec[k] = 0xAA;
            const long rc = ep_vol(3, (long)i, (long)(unsigned long)rec);
            if (rc != 0) {
                printf("EP56 info idx=%d rc=%ld\n", i, rc);
                break;
            }
            const unsigned char letter = rec[0], fskind = rec[1], skip = rec[2], flags = rec[3];
            const unsigned char slot = rec[4], fatvol = rec[5];
            const signed char volv = (signed char)rec[6];
            printf("EP56 info idx=%d rc=0 letter=%c fskind=%u skip=%u flags=%02X disk=%u part=%u "
                   "start=%llu sectors=%llu total_kb=%llu free_kb=%llu slot=%u fatvol=%u vol=%d\n",
                   i, letter ? (int)letter : '-', fskind, skip, flags,
                   ep_rd32(rec + 8), ep_rd32(rec + 12),
                   ep_rd64(rec + 16), ep_rd64(rec + 24), ep_rd64(rec + 32), ep_rd64(rec + 40),
                   slot, fatvol, (int)volv);
            n++;
        }
        printf("EP56 info n=%d\n", n);
        /* 48 B 之外不许写：srec[48] 哨兵必须原样 */
        unsigned char srec[49];
        for (int k = 0; k < 49; k++) srec[k] = 0xAA;
        srec[48] = 0x5A;
        const long sr2 = ep_vol(3, 0, (long)(unsigned long)srec);
        printf("EP56 info span rc=%ld tail=%d\n", sr2, (srec[48] == 0x5A) ? 1 : 0);
    }

    /* ---------- 1b) ABI 55 op=3 info：按盘符字母（'C' / 'D'） ---------- */
    {
        unsigned char rec[48];
        for (int t = 0; t < 2; t++) {
            const char L = (t == 0) ? 'C' : 'D';
            for (int k = 0; k < 48; k++) rec[k] = 0xAA;
            const long rc = ep_vol(3, (long)(unsigned char)L, (long)(unsigned long)rec);
            if (rc == 0) {
                printf("EP56 infol sel=%c rc=0 letter=%c fskind=%u skip=%u flags=%02X total_kb=%llu free_kb=%llu\n",
                       L, rec[0] ? (int)rec[0] : '-', rec[1], rec[2], rec[3],
                       ep_rd64(rec + 32), ep_rd64(rec + 40));
            } else {
                printf("EP56 infol sel=%c rc=%ld letter=- fskind=0 skip=0 flags=00 total_kb=0 free_kb=0\n", L, rc);
            }
        }
        /* 错误面：非法 sel（99）/ 表下标存在但没有条目（20）/ 超宽 sel（高 32 位非 0）/ 坏指针 */
        for (int k = 0; k < 48; k++) rec[k] = 0;
        printf("EP56 info badsel rc=%ld\n", ep_vol(3, 99, (long)(unsigned long)rec));
        printf("EP56 info absent rc=%ld\n", ep_vol(3, 20, (long)(unsigned long)rec));
        printf("EP56 info wide rc=%ld\n", ep_vol(3, (long)(0x100000000ll + 3), (long)(unsigned long)rec));
        printf("EP56 info badptr rc=%ld\n", ep_vol(3, 0, (long)0x10));
    }

    /* ---------- 2) ABI 56 dir_page：/bin 与 /tcc/include 取全（宿主侧独立数条数做真值） ---------- */
    ep_page_dir("/bin");
    ep_page_dir("/tcc/include");

    /* ---------- 2b) ABI 56 的错误面（cap / 指针 / 路径 / 游标） ---------- */
    {
        static unsigned char b[1024];
        printf("EP56 page tinycap rc=%ld\n", ep_dir_page("/bin", b, 60, 0));
        printf("EP56 page bigcap rc=%ld\n", ep_dir_page("/bin", b, 2048, 0));
        printf("EP56 page badptr rc=%ld\n", ep_dir_page("/bin", (void*)0x10, 1024, 0));
        printf("EP56 page nopath rc=%ld\n", ep_dir_page("/no/such/dir", b, 1024, 0));
        printf("EP56 page isfile rc=%ld\n", ep_dir_page("/bin/expprobe", b, 1024, 0));
        printf("EP56 page widecur rc=%ld\n", ep_dir_page("/bin", b, 1024, (long)0x100000000ll));
        printf("EP56 page emptypath rc=%ld\n", ep_dir_page("", b, 1024, 0));
    }

    /* ---------- 3) ABI 50/51/52 旧语义照旧：>64 条目录 64 条封顶 ---------- */
    {
        long fd = -1;
        const int n_bin = ep_count_dir64("/bin", &fd);
        printf("EP56 old64 path=/bin items=%d\n", (fd < 0) ? (int)fd : n_bin);
        long fd2 = -1;
        const int n_inc = ep_count_dir64("/tcc/include", &fd2);
        printf("EP56 old64 path=/tcc/include items=%d\n", (fd2 < 0) ? (int)fd2 : n_inc);
    }

    /* ---------- 4) 路径：UTF-8 目录名可建可开可读（与 FD64_PATH_MAX 无关） ---------- */
    {
        printf("EP56 cjk mkdir rc=%ld\n", ep_mkdir83(CJK_DIR));
        long dfd = ep_dir_open(CJK_DIR);
        int items = -1;
        if (dfd >= 0) {
            static unsigned char b[256];
            long r = ep_dir_read(dfd, b, 256);
            items = 0;
            if (r > 0) {
                unsigned off = 0;
                while (off + 13u <= (unsigned)r) {
                    const unsigned nl = (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
                    off += 12u + nl + 1u;
                    items++;
                }
            }
            (void)ep_dir_close(dfd);
        }
        printf("EP56 cjk diropen rc=%ld items=%d\n", dfd, items);

        const int wfd = open(CJK_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long wn = -1;
        if (wfd >= 0) {
            wn = (long)write(wfd, "cjk-ok\n", 7);
            (void)close(wfd);
        }
        char rb[16];
        for (int k = 0; k < 16; k++) rb[k] = 0;
        const int rfd = open(CJK_FILE, O_RDONLY, 0);
        long rn = -1;
        if (rfd >= 0) {
            rn = (long)read(rfd, rb, 7);
            (void)close(rfd);
        }
        rb[7] = 0;
        printf("EP56 cjk write rc=%ld readback rc=%ld data=%s\n", wn, rn, rn > 0 ? rb : "-");
        /* 控制字符仍拒（fd64_norm_path64 只放开 0x20 与 >=0x80；< 0x20 仍 -22） */
        printf("EP56 ctl rc=%ld\n", ep_dir_open("/tmp/ep\001ctl"));
    }

    /* ---------- 5) 路径：空格名（只有 FAT32 允许 —— VFS 名字尺子仍拒空格） ---------- */
    {
        const long sw = ep_vol(1, (long)'D', 0);
        printf("EP56 switch D rc=%ld\n", sw);
        if (sw == 0) {
            const long fd = ep_dir_open("/NEW FOLDER");
            int items = -1;
            char first[40];
            for (int k = 0; k < 40; k++) first[k] = 0;
            if (fd >= 0) {
                static unsigned char b[512];
                const long r = ep_dir_read(fd, b, 512);
                items = 0;
                if (r > 0) {
                    unsigned off = 0;
                    unsigned nl = (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
                    if (nl > 31u) nl = 31u;
                    for (unsigned k = 0; k < nl; k++) first[k] = (char)b[12u + k];
                    first[nl] = 0;
                    while (off + 13u <= (unsigned)r) {
                        const unsigned l2 = (unsigned)b[off] | ((unsigned)b[off + 1] << 8);
                        off += 12u + l2 + 1u;
                        items++;
                    }
                }
                (void)ep_dir_close(fd);
            }
            printf("EP56 fat space diropen rc=%ld items=%d first=%s\n", fd, items, first[0] ? first : "-");
        }
        printf("EP56 switch C rc=%ld\n", ep_vol(1, (long)'C', 0));
    }

    /* ---------- 6) ring-3 写 /Recycle/ep_mark.txt（像素判据 = 回收站窗口那一行真的画上屏） ---------- */
    {
        const int mfd = open(MARK_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long wn = -1;
        if (mfd >= 0) {
            wn = (long)write(mfd, MARK_TEXT, (int)sizeof(MARK_TEXT) - 1);
            (void)close(mfd);
        }
        printf("EP56 marker rc=%d bytes=%ld\n", mfd, wn);
    }

    printf("EP56 done=0\n");
    return 0;
}
