/* user/browser/vimtu_app.h - 前端的进程内共享状态（只有一扇窗口，所以一个全局结构就够）
 *
 * 为什么用"全局 g_app"而不是把状态挂到 gui_window 上：本前端只有一个 surface（像素预算
 * 只够一块 960x540），窗口/画布/地址栏/按钮状态天然只有一份。核心要求 gui_window 是
 * 一个不透明指针，但它只要求"能通过它找到 browser_window"，所以让多扇窗口共享画布、
 * 只让第一扇（primary）真正绘制 —— 这样"点了个 target=_blank 链接"不会让程序崩掉，
 * 只是新窗口不显示（打 UNVERIFIED）。
 */
#ifndef VIMTU_APP_H
#define VIMTU_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vimtu_canvas.h"

#include "utils/errors.h"

struct browser_window;
struct gui_window;
struct browser_window;
struct vimtu_app {
    struct vimtu_canvas canvas;
    bool canvas_ok;

    struct gui_window *win;              /* 主窗口（第一扇） */
    struct browser_window *bw;           /* = win->bw，给外壳用 */

    unsigned frame;                      /* 已绘制帧号 */
    bool need_paint;

    char url[512];                       /* 地址栏文本（当前导航 URL） */
    char title[128];
    char status[256];

    /* Chrome 三个按钮的"真值"：只有当前真能后退/前进才亮 */
    bool can_back;
    bool can_forward;
    bool can_reload;
    bool throbber;                       /* 正在加载（↻ 按钮画成高亮） */
    /* ★ v0.13：二态焦点。键盘事件的**唯一**分派依据。
     *   为什么要有它：v0.12.6 的隐式聚焦规则（"只要来了可打印键就抢进地址栏"）让
     *   网页里的输入框永远收不到字母 —— 前端必须先说清"这一次按键归谁"。
     *   迁移点只有一处：vimtu_focus_set()（vimtu_main.c，原型见文件末尾）。 */
    enum vimtu_focus {
        VIMTU_FOCUS_ADDR = 0,            /* 地址栏吃键（URL 编辑） */
        VIMTU_FOCUS_PAGE = 1             /* 页面吃键（转给 browser_window_key_press） */
    } focus;
    bool url_editing;                    /* 派生量：恒等于 (focus == VIMTU_FOCUS_ADDR)，
                                          * 只由 vimtu_focus_set() 写，别处只读 */
    bool url_fresh;                      /* 刚进地址栏：第一个字符把旧 URL 清掉（像 Edge 的"全选"） */
    bool addr_dirty;                     /* ★ v0.13：用户真的动过地址栏的文字（打字/退格）。
                                          * 只有它为真时 set_url 才不许改写地址栏 —— 原来是拿
                                          * url_editing 当这个条件；改成二态焦点后 url_editing
                                          * 一直是真，地址栏就再也显示不出导航后的真实 URL。 */
    bool quit;
    bool sb_drag;                        /* 正在拖竖直滚动条（v0.12.15） */
};

extern struct vimtu_app g_app;
/* ---- vimtu_main.c ---- */
void vimtu_log(const char *fmt, ...);
/* ★ v0.13：**焦点迁移的唯一入口**（实现和全部调用点都在 vimtu_main.c）。
 *   reason 只用于串口打点，取值口径见 docs/browser_kbd_v013.md：
 *   start / click-addr / click-page / tab / esc / nav。 */
void vimtu_focus_set(enum vimtu_focus f, const char *reason);

/* ---- vimtu_table.c ---- */
nserror vimtu_table_register(void);        /* 填 netsurf_table 并 netsurf_register() */
void vimtu_window_paint(void);             /* 重绘一帧（页面 + Chrome）并 flush */
void vimtu_window_mark_dirty(void);        /* 核心 invalidate -> 本帧结束前重画 */
int vimtu_schedule_run(void);              /* 跑一轮到期回调；返回距下一到期 ms（-1 = 无） */
unsigned vimtu_schedule_pending(void);     /* 诊断：还挂着的定时器个数 */
unsigned vimtu_schedule_runs(void);        /* 诊断：累计执行过的回调数 */
void vimtu_window_back(void);
void vimtu_window_forward(void);
void vimtu_window_reload(void);

/* ---- vimtu_shell.c ---- */
void vimtu_shell_draw(struct vimtu_app *app);          /* 画 44px 的 Edge 风格工具条 */
bool vimtu_shell_click(struct vimtu_app *app, int x, int y);  /* true = 被 Chrome 吃掉 */
void vimtu_shell_motion(struct vimtu_app *app, int x, int y);

/* ---- vimtu_table.c（滚动条几何的唯一真源）---- */
int vimtu_sb_scroll_from_mouse64(int extent_h, int mouse_y);
#endif /* VIMTU_APP_H */
