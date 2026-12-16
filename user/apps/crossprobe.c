/* user/apps/crossprobe.c —— 「explorer 跨窗口接口批」（第三十四批）的 ring-3 探针
 *
 * 这是什么：本批**不搬应用**、只开接口（与 expprobe / volprobe 同一条纪律：探针不进系统卷、
 *   不进内核；build64.sh 只产 build64/crossprobe；tests/explorer_cross_ev.py 把它注入临时盘副本的
 *   /bin/crossprobe（卷内落点 /usr/bin/crossprobe，mode 0755），再 `run /bin/crossprobe <11 个坐标>` 取证）。
 *
 * 本批新增的面（单变量开关 = kernel/cross64.h 的 EXPLORER_CROSS64_CHANNEL）：
 *   1) ABI 54 op=4 lookup(xy, out)      —— 落点查询（24 B 定长记录；kind 0..6）
 *   2) ABI 54 op=5 drop_file(letter|is_dir, xy, path) —— 放到桌面（源卷 = 入参）
 *   3) wl 事件类型 9 WL64_EV_VOLUME64   —— USB 热插拔重扫后的广播（测试在 wm 阶段 device_del 触发）
 *   4) decor 新位 NOHIT（28 号 flags=0x2）—— 幽灵 = 第二张裸 surface，不当 wm 命中目标
 *   5) /bin/wm 的「抓取者」—— 客户端内容区按下后，出窗 MOVE/UP 仍投给它
 *
 * 打点契约（tests/explorer_cross_ev.py 按这个 grep；**每行一次 printf** —— 多 printf 拼行会被 PIT 插行，
 *   volprobe 35/36 红点就是这么来的；格式别改）：
 *   [CP] ver=1 pid=<n> argc=<n>
 *   [CP] phase=lookup|drop|ghost|wm
 *   CP lookup tag=<blank|recycle|icon|dock> x=<n> y=<n> rc=<rc> kind=<k|-> idx=<n|-> rx=.. ry=.. rw=.. rh=..
 *   CP lkerr badptr=<rc> far=<rc> neg=<rc> op9=<rc>
 *   CP drop mk rc=<fd> bytes=<n>
 *   CP drop call rc=<rc> before=<n> after=<n>
 *   CP drop err e1=<rc> e2=<rc> e3=<rc> e4=<rc> e5=<rc> e6=<rc>
 *   CP ghost surf=<id> deco=<rc> move=<rc> x=<n> y=<n> w=<n> h=<n> ready=1
 *   CP ghost down=1
 *   CP wm spawn pid=<n>
 *   CP wm surf=<id> w=<n> h=<n> ready=1
 *   CP ghost2 surf=<id> w=<n> h=<n> ready=1        （wm 阶段第二张 NOHIT 裸面：wm 自己摆位）
 *   CP ev type=<n> code=0x<hex> x=<n> y=<n> buttons=0x<hex> surf=<n> inside=<n> sx=<n> sy=<n>
 *   CP done=0
 *
 * 退出码恒 0（判据看串口 + 像素 + 宿主解析）。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

#define RVIRT_NR        54
#define CP_GHOST_FLAG   0x2u        /* WL64_DECOR_F_NOHIT64（纯覆盖层：不装饰、不登记 Dock、不当 wm 命中目标） */
#define CP_DROP_PATH    "/tmp/cp_drop.txt"
#define CP_DROP_TEXT    "cross-drop\n"
/* ★ 幽灵 1（无 wm 的内核合成路）：必须**大于遗留面板 320x200** —— kernel/wl64.cpp:948 / 2197 的既有口径
 *   只贴「decor 窗口」或「比面板大的裸面」；120x64 会被跳过（如实边界，登记在交接单）。
 *   像素填充用 **0xFFRRGGBB**（合成器/kernel blit 把顶字节当 alpha：0x00 会被整块跳过）。 */
#define CP_GHOST_W      360
#define CP_GHOST_H      64
#define CP_WIN_W        320
#define CP_WIN_H        200
#define CP_EV_TOTAL     300         /* CP ev 行的总预算（防刷屏） */

static long rv_call(long op, long a2, long a3, long a4) {
    return __v64_int80(RVIRT_NR, op, a2, a3, a4);
}
static long pack_xy(long x, long y) {
    return (long)(((uint64_t)(uint32_t)(int32_t)x) | ((uint64_t)(uint32_t)(int32_t)y << 32));
}
static long cp_lookup(long x, long y, void* out) {
    return rv_call(4, pack_xy(x, y), (long)(unsigned long)out, 0);
}
static long cp_dropfile(long letter, int is_dir, long x, long y, const char* path) {
    const long sel = (letter & 0xFF) | ((is_dir ? 1 : 0) << 8);
    return rv_call(5, sel, pack_xy(x, y), (long)(unsigned long)path);
}
static unsigned cp_rd32(const unsigned char* p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}
static int cp_rd_i32(const unsigned char* p) { return (int)cp_rd32(p); }

static void cp_do_lookup(const char* tag, long x, long y) {
    unsigned char rec[24];
    for (int i = 0; i < 24; i++) rec[i] = 0xAA;
    const long rc = cp_lookup(x, y, rec);
    if (rc == 0) {
        printf("CP lookup tag=%s x=%d y=%d rc=0 kind=%d idx=%d rx=%d ry=%d rw=%d rh=%d\n",
               tag, (int)x, (int)y, (int)rec[0], cp_rd_i32(rec + 4),
               cp_rd_i32(rec + 8), cp_rd_i32(rec + 12), cp_rd_i32(rec + 16), cp_rd_i32(rec + 20));
    } else {
        printf("CP lookup tag=%s x=%d y=%d rc=%d kind=-1 idx=-1 rx=0 ry=0 rw=0 rh=0\n",
               tag, (int)x, (int)y, (int)rc);
    }
}

int main(int argc, char** argv) {
    /* argv：1..11 = blank_x blank_y recy_x recy_y icon_x icon_y ghost_x ghost_y drop_x drop_y dock_y
     * （`elfrun bg` 不带 argv -> 一律走缺省；缺省 = 桌面项默认位 我的电脑(24,24)->中心(48,48)、
     *  回收站(24,108)->中心(48,132)，测试另有「桌面项在默认位」判据。argv 仍保留兼容 `run`。） */
    int A[11] = { 640, 300, 48, 132, 48, 48, 320, 200, 600, 420, 760 };
    for (int i = 1; i < argc && i <= 11; i++) A[i - 1] = atoi(argv[i]);
    printf("[CP] ver=1 pid=%d argc=%d\n", getpid(), argc);

    /* ---------- 0) 先睡 6000 tick-ms：测试在这段时间按 Ctrl+Shift+W 把终端最小化 -> 桌面可见
     *   ★ TCG 下 PIT tick 比墙钟快（首次验收实测 ~1.4×；kernel/terminal64.cpp:4630 记过"好几倍"）
     *   -> 本探针所有等待窗都按 3-4 倍余量取（6000 tick-ms ≈ 1.6-6 s 墙钟）。 ---------- */
    vimtu64_sleep_ms(6000);

    /* ---------- 1) ABI 54 op=4 lookup ---------- */
    printf("[CP] phase=lookup\n");
    cp_do_lookup("blank", A[0], A[1]);
    cp_do_lookup("recycle", A[2], A[3]);
    cp_do_lookup("icon", A[4], A[5]);
    cp_do_lookup("dock", 640, A[10]);
    {
        unsigned char rec[24];
        for (int i = 0; i < 24; i++) rec[i] = 0;
        const long badptr = cp_lookup(10, 10, (void*)0x10);
        const long farp = cp_lookup(5000, 10, rec);
        const long negp = cp_lookup(-1, 10, rec);
        const long op9 = rv_call(9, 0, 0, 0);
        printf("CP lkerr badptr=%d far=%d neg=%d op9=%d\n",
               (int)badptr, (int)farp, (int)negp, (int)op9);
    }

    /* ---------- 2) ABI 54 op=5 drop_file（源卷 = 入参） ---------- */
    printf("[CP] phase=drop\n");
    {
        const int fd = open(CP_DROP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        long wn = -1;
        if (fd >= 0) {
            wn = (long)write(fd, CP_DROP_TEXT, (int)sizeof(CP_DROP_TEXT) - 1);
            (void)close(fd);
        }
        printf("CP drop mk rc=%d bytes=%d\n", fd, (int)wn);
        const long before = rv_call(3, 0, 0, 0);
        const long rc0 = cp_dropfile('C', 0, A[8], A[9], CP_DROP_PATH);
        const long after = rv_call(3, 0, 0, 0);
        printf("CP drop call rc=%d before=%d after=%d\n", (int)rc0, (int)before, (int)after);
        const long e1 = cp_dropfile('C', 0, 100, 100, "/no/such/cp.txt");   /* 源不存在 -> -2 */
        const long e2 = cp_dropfile('1', 0, 100, 100, CP_DROP_PATH);       /* letter 非法 -> -22 */
        const long e3 = cp_dropfile('C', 0, 100, 100, (const char*)0x10);  /* 坏指针 -> -14 */
        const long e4 = cp_dropfile('C', 0, 100, 100, "tmp/rel.txt");      /* 非绝对路径 -> -22 */
        const long e5 = rv_call(5, (long)((1 << 16) | 'C'), pack_xy(100, 100),
                                (long)(unsigned long)CP_DROP_PATH);        /* a2 高位脏 -> -22 */
        const long e6 = cp_dropfile('Q', 0, 100, 100, CP_DROP_PATH);       /* 没有这个盘符 -> -2 */
        printf("CP drop err e1=%d e2=%d e3=%d e4=%d e5=%d e6=%d\n",
               (int)e1, (int)e2, (int)e3, (int)e4, (int)e5, (int)e6);
    }

    /* ---------- 3) 幽灵：第二张裸 surface（decor=0x2 NOHIT），纯色，move 到 (A[6],A[7]) ---------- */
    printf("[CP] phase=ghost\n");
    {
        const int gsurf = wl_surface_create(CP_GHOST_W, CP_GHOST_H, V64_WL_FORMAT_XRGB8888);
        const int gshm = shm_create((unsigned)(CP_GHOST_W * CP_GHOST_H * 4));
        void* gva = 0;
        if (gsurf > 0 && gshm > 0 &&
            shm_map(gshm, 0, (unsigned)(CP_GHOST_W * CP_GHOST_H * 4), &gva) == 0 && gva) {
            uint32_t* px = (uint32_t*)gva;
            for (int k = 0; k < CP_GHOST_W * CP_GHOST_H; k++) px[k] = 0xFFE04020u;  /* 0xAARRGGBB：不透明纯色 */
            const int deco = wl_surface_set_decor(gsurf, CP_GHOST_FLAG, 0);
            (void)wl_surface_attach(gsurf, gshm, 0);
            (void)wl_surface_damage(gsurf, 0, 0, CP_GHOST_W, CP_GHOST_H);
            (void)wl_surface_commit(gsurf);
            const int mv = wl_surface_move(gsurf, A[6], A[7]);
            (void)wl_surface_damage(gsurf, 0, 0, CP_GHOST_W, CP_GHOST_H);
            (void)wl_surface_commit(gsurf);
            for (int k = 0; k < 4; k++) (void)wl_display_dispatch(30, 0, 0);
            printf("CP ghost surf=%d deco=%d move=%d x=%d y=%d w=%d h=%d ready=1\n",
                   gsurf, deco, mv, A[6], A[7], CP_GHOST_W, CP_GHOST_H);
            vimtu64_sleep_ms(10000);                    /* 测试在这 10 s（tick）里截图取像素（tick 偏快 -> 放大） */
            (void)wl_surface_destroy(gsurf);
            (void)wl_display_dispatch(30, 0, 0);
            printf("CP ghost down=1\n");
        } else {
            printf("CP ghost FAILED surf=%d shm=%d\n", gsurf, gshm);
        }
    }

    /* ---------- 4) wm 阶段：fork+exec /lib/wm.elf -> 建窗口 surface -> 事件循环（抓取 / 类型 9） ---------- */
    printf("[CP] phase=wm\n");
    {
        const char* WMP = "/lib/wm.elf";
        const int wmpid = fork();
        if (wmpid == 0) {
            char* av[2];
            char* env[1];
            av[0] = (char*)WMP;
            av[1] = 0;
            env[0] = 0;
            (void)__v64_syscall(59 /*execve*/, (long)(unsigned long)WMP,
                                (long)(unsigned long)av, (long)(unsigned long)env, 0, 0);
            _exit(127);
        }
        printf("CP wm spawn pid=%d\n", wmpid);
        vimtu64_sleep_ms(6000);                         /* 合成器 fork -> 注册（22）约 1.5-2 s（tick 偏快 -> 放大） */
        const int asurf = wl_surface_create(CP_WIN_W, CP_WIN_H, V64_WL_FORMAT_XRGB8888);
        const int ashm = shm_create((unsigned)(CP_WIN_W * CP_WIN_H * 4));
        void* ava = 0;
        if (asurf > 0 && ashm > 0 &&
            shm_map(ashm, 0, (unsigned)(CP_WIN_W * CP_WIN_H * 4), &ava) == 0 && ava) {
            uint32_t* px = (uint32_t*)ava;
            for (int k = 0; k < CP_WIN_W * CP_WIN_H; k++) px[k] = 0xFF302A24u;
            (void)wl_surface_set_decor(asurf, V64_WL_DECOR_WINDOW, "crossprobe");
            (void)wl_surface_set_app(asurf, "crossprobe");
            (void)wl_surface_attach(asurf, ashm, 0);
            (void)wl_surface_damage(asurf, 0, 0, CP_WIN_W, CP_WIN_H);
            (void)wl_surface_commit(asurf);
            for (int k = 0; k < 6; k++) (void)wl_display_dispatch(30, 0, 0);
            printf("CP wm surf=%d w=%d h=%d ready=1\n", asurf, CP_WIN_W, CP_WIN_H);

            /* ★ wm 阶段的第二张 NOHIT 裸面（ghost2）：**不自己 move** —— 让 wm 按它的摆放规则摆
             *   （wm.c:1096 wm_place center+cascade）；测试从 [WM] surf id=<g2> … rect= 读位置做像素/点击。
             *   颜色 0xFF20C0E0（不透明）；on: wm_hit 跳过 NOHIT → 点击 route none / 不投给探针；
             *   off: wm 旧命中路由命中它 → [WM] route surf=<g2> + 探针收到 CP ev type=4。 */
            const int G2W = 120, G2H = 64;
            int g2surf = -1;
            {
                g2surf = wl_surface_create(G2W, G2H, V64_WL_FORMAT_XRGB8888);
                const int g2shm = shm_create((unsigned)(G2W * G2H * 4));
                void* g2va = 0;
                if (g2surf > 0 && g2shm > 0 &&
                    shm_map(g2shm, 0, (unsigned)(G2W * G2H * 4), &g2va) == 0 && g2va) {
                    uint32_t* px2 = (uint32_t*)g2va;
                    for (int k = 0; k < G2W * G2H; k++) px2[k] = 0xFF20C0E0u;
                    (void)wl_surface_set_decor(g2surf, 0x2u, 0);
                    (void)wl_surface_attach(g2surf, g2shm, 0);
                    (void)wl_surface_damage(g2surf, 0, 0, G2W, G2H);
                    (void)wl_surface_commit(g2surf);
                    for (int k = 0; k < 4; k++) (void)wl_display_dispatch(30, 0, 0);
                    printf("CP ghost2 surf=%d w=%d h=%d ready=1\n", g2surf, G2W, G2H);
                } else {
                    printf("CP ghost2 FAILED surf=%d shm=%d\n", g2surf, g2shm);
                }
            }

            struct Wl64SeatEvent evs[16];
            int printed = 0;
            const unsigned long t0 = vimtu64_ticks();
            while (vimtu64_ticks() - t0 < (unsigned long)(75u * 250u)) {   /* 75 s tick 预算（PIT 250 Hz；tick 偏快 -> 实测墙钟 50-75 s，覆盖测试 14 s 动作） */
                const int n = wl_display_dispatch(40, evs, 16);
                if (n <= 0) continue;
                for (int i = 0; i < n && printed < CP_EV_TOTAL; i++) {
                    const unsigned t = (unsigned)evs[i].ev.type;
                    if (t == 1u || t == 2u) continue;      /* 键盘不记（不是本批的面） */
                    printed++;
                    printf("CP ev type=%u code=0x%x x=%d y=%d buttons=0x%x surf=%u inside=%u sx=%d sy=%d\n",
                           t, (unsigned)evs[i].ev.code, (int)evs[i].ev.x, (int)evs[i].ev.y,
                           (unsigned)evs[i].ev.buttons, (unsigned)evs[i].surf, (unsigned)evs[i].inside,
                           (int)evs[i].sx, (int)evs[i].sy);
                }
            }
            if (g2surf > 0) (void)wl_surface_destroy(g2surf);
            (void)wl_surface_destroy(asurf);
            (void)wl_display_dispatch(30, 0, 0);
        } else {
            printf("CP wm FAILED surf=%d shm=%d\n", asurf, ashm);
        }
    }

    printf("CP done=0\n");
    return 0;
}
