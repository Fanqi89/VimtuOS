/* user/apps/p2probe.c —— 「P2 用户态 GUI 工具箱/重写样板批」（第三十七批）的 ring-3 样板
 *
 * 这是什么：本批**不搬应用**（explorer.c 仍未写），只在用户态落一份可复用的 GUI 工具箱
 *   `user/lib/utk.{h,c}`（theme tokens / 圆角·描边·阴影 / 弹层·线·圆·文字 / 图标几何 / 双语串表），
 *   并用这个样板窗口把它画出来、过串口 + 像素判据。
 *   （照 expprobe / crossprobe / p1probe 同一条纪律：探针不进系统卷、不进内核；
 *    build64.sh 只产 build64/p2probe；tests/p2_toolkit_ev.py 把它注入临时盘副本的 /bin/p2probe，
 *    终端 `elfrun bg /bin/p2probe` 发射。）
 *
 * 单变量开关 = user/lib/p2_64.h 的 EXPLORER_P2_CHANNEL（scratch/p2_line.py on|off 只改这一行）：
 *   on  = 工具箱打开（出厂）：圆角 / 描边 / 阴影 / 弹层 / 图标几何 / 中文串
 *   off = 只撤本批接口：圆角→直角、描边→直框、阴影→无、弹层→平填、图标→实心方块占位、utk_tr→永远 en
 *
 * 打点契约（tests/p2_toolkit_ev.py 按这个 grep；**每行一次 printf** —— 多 printf 拼行会被 PIT 插行；
 *   格式别改）：
 *   [P2] ver=1 pid=<n>
 *   [P2] geom q=<rc> x=<n> y=<n> w=<n> h=<n>          （36 号 wl_surface_geom 读回装饰框矩形）
 *   [P2] tr lang=<0|1> s0=[<str>] s1=[<str>]          （utk_tr 的双语选择：on=中文 / off=英文）
 *   [P2] phase=base|panel|popup|icons
 *   [P2] done=0
 *
 * 相位机（与 p1probe 同口径：每相位先整窗重画、再一行 printf、再 sleep 8000 tick-ms 让测试截图；
 *   TCG 下 PIT tick 比墙钟快 ~1.4× -> 窗口按 3-4 倍余量取）：
 *     sleep 6000（等测试 Ctrl+Shift+W 最小化终端）
 *     phase=base  : 整面 client_bg 平铺（干净基线帧）
 *     phase=panel : 卡片（utk_shadow + utk_fill_round + utk_stroke_round）
 *     phase=popup : 弹层（utk_popup + utk_text + utk_fill_circle + utk_line）
 *     phase=icons : 8 个图标几何（utk_icon kind 1/3/7/10/13/14/15/19）+ utk_text（utk_tr 的串）
 *
 * 画布：XRGB8888，stride = P2_W；★ 所有像素必须是 0xFFRRGGBB（/lib/wm.elf 合成器把顶字节当 alpha）。
 * 客户区从 y=25 起画（0..24 是合成器装饰带；utk_canvas 的 y_min 就是干这个的）。
 *
 * 退出码恒 0（判据看串口 + 像素）。
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "vimtu64.h"
#include "wl.h"
#include "utk.h"

/* ---- 窗口与布局（与 tests/p2_toolkit_ev.py 同一把尺子：屏幕坐标 = geom + surface 坐标） ---- */
#define P2_W            520
#define P2_H            380
#define P2_DECO         25          /* 合成器标题带：0..24；内容从 y=25 起 */

#define P2_CARD_X       40
#define P2_CARD_Y       56
#define P2_CARD_W       180
#define P2_CARD_H       104

#define P2_POP_X        70
#define P2_POP_Y        196
#define P2_POP_W        220
#define P2_POP_H        100

#define P2_ICON_X0      40
#define P2_ICON_Y       64
#define P2_ICON_SZ      32
#define P2_ICON_STEP    52

#define P2_TEXT_X       40
#define P2_TEXT_Y       300

#define P2_ICON_COLOR   0xFF30343Cu     /* = 内核 p2ui_icon_color64 的浅色主题值 rgb(48,52,60) */
#define P2_ICON_N       8

static int g_surf = 0, g_shm = 0, g_seat = 0;
static uint32_t* g_px = 0;
static const struct UtkTokens* g_tk = 0;

/* utk_tr 的两对字面量（与内核 gui64_tr 同式：调用点同时给 en / zh） */
static const char* const kTr0En = "Recycle Bin";
static const char* const kTr0Zh = "回收站";
static const char* const kTr1En = "Properties";
static const char* const kTr1Zh = "属性";

static const int kIconKinds[P2_ICON_N] = { 1, 3, 7, 10, 13, 14, 15, 19 };
/*  1 GLOBE  3 WIFI  7 SEARCH  10 GEAR  13 CHEV_L  14 CHEV_R  15 PLUS  19 CHECK */

static void p2_submit(void) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, P2_W, P2_H);
    (void)wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
}

static void p2_base(void) {
    utk_fill(0, 0, P2_W, P2_H, g_tk->client_bg);
}

static void p2_phase_panel(void) {
    p2_base();
    utk_shadow(P2_CARD_X, P2_CARD_Y, P2_CARD_W, P2_CARD_H, UTK_R_CARD, g_tk);
    utk_fill_round(P2_CARD_X, P2_CARD_Y, P2_CARD_W, P2_CARD_H, UTK_R_CARD, g_tk->sel_bg, 255);
    utk_stroke_round(P2_CARD_X, P2_CARD_Y, P2_CARD_W, P2_CARD_H, UTK_R_CARD, g_tk->sel_border, 255);
}

static void p2_phase_popup(void) {
    p2_base();
    /* 弹层：底色用主题 sel_bg 令牌（白主题 = 0,120,215）+ A_POP 232，圆角上 14 / 下 10 */
    utk_popup(P2_POP_X, P2_POP_Y, P2_POP_W, P2_POP_H, UTK_POP_R, UTK_POP_R_SMALL, g_tk,
              g_tk->sel_bg, UTK_A_POP);
    (void)utk_text(P2_POP_X + 16, P2_POP_Y + 14, utk_tr(kTr1En, kTr1Zh), g_tk->sel_border);
    utk_fill_circle(P2_POP_X + 16, P2_POP_Y + 66, 3, g_tk->accent, 220);
    utk_line(P2_POP_X + 28, P2_POP_Y + 66, P2_POP_X + 196, P2_POP_Y + 66, 1, g_tk->client_bg, 255);
}

static void p2_phase_icons(void) {
    p2_base();
    for (int i = 0; i < P2_ICON_N; i++)
        utk_icon(kIconKinds[i], P2_ICON_X0 + i * P2_ICON_STEP, P2_ICON_Y, P2_ICON_SZ,
                 P2_ICON_COLOR, 255);
    (void)utk_text(P2_TEXT_X, P2_TEXT_Y, utk_tr(kTr1En, kTr1Zh), g_tk->text);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("[P2] ver=1 pid=%d\n", getpid());

    /* ---------- 0) 先睡 6000 tick-ms：测试在这段时间按 Ctrl+Shift+W 把终端最小化 -> 桌面可见 ---------- */
    vimtu64_sleep_ms(6000);

    g_tk = utk_theme();
    g_seat = wl_seat_get();
    g_surf = wl_surface_create(P2_W, P2_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(P2_W * P2_H * 4));
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[P2] FAILED seat=%d surf=%d shm=%d\n", g_seat, g_surf, g_shm);
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(P2_W * P2_H * 4), &va) != 0 || !va) {
        printf("[P2] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    utk_canvas(g_px, P2_W, P2_H, P2_DECO);
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "P2 工具箱样板");
    (void)wl_surface_set_app(g_surf, "p2probe");

    {
        int xy[4] = { 0, 0, 0, 0 };
        const int q = wl_surface_geom(g_surf, xy);
        printf("[P2] geom q=%d x=%d y=%d w=%d h=%d\n", q, xy[0], xy[1], xy[2], xy[3]);
    }
    printf("[P2] tr lang=%d s0=[%s] s1=[%s]\n", utk_lang_zh(),
           utk_tr(kTr0En, kTr0Zh), utk_tr(kTr1En, kTr1Zh));

    /* ---------- 1) 基线帧：整面 client_bg ---------- */
    printf("[P2] phase=base\n");
    p2_base();
    p2_submit();
    vimtu64_sleep_ms(8000);

    /* ---------- 2) 卡片：阴影 + 圆角填充 + 1px 描边 ---------- */
    printf("[P2] phase=panel\n");
    p2_phase_panel();
    p2_submit();
    vimtu64_sleep_ms(8000);

    /* ---------- 3) 弹层：popup + 文字 + 圆点 + 线 ---------- */
    printf("[P2] phase=popup\n");
    p2_phase_popup();
    p2_submit();
    vimtu64_sleep_ms(8000);

    /* ---------- 4) 图标几何 + 双语文字 ---------- */
    printf("[P2] phase=icons\n");
    p2_phase_icons();
    p2_submit();
    vimtu64_sleep_ms(8000);

    printf("[P2] done=0\n");
    (void)wl_surface_destroy(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    return 0;
}
