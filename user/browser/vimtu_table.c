/* user/browser/vimtu_table.c - 把 NetSurf 的 netsurf_table 填起来（窗口/调度/杂项）
 *
 * 为什么这个文件是"承重墙"：gui_factory.c 的 verify_*_register() 会逐条检查"必需成员"，
 * 少一个 netsurf_register() 就返回 BAD_PARAMETER，浏览器连 netsurf_init() 都进不去。
 * 必需的是：
 *   misc.schedule                     <- 整台发动机：fetch / hlcache / 重排全靠它驱动
 *   window.{create,destroy,invalidate,get_scroll,set_scroll,get_dimensions,event}
 *   corewindow.{invalidate,set_extent,set_scroll,get_scroll,get_dimensions,drag_status}
 *   fetch.filetype                    <- 给 file:// 路径猜 MIME
 *   bitmap.*（见 vimtu_bitmap.c）     layout.*（见 vimtu_layout.c）
 * 其余（file / llcache / clipboard / search / search_web）留 NULL，
 * gui_factory 会填上它自己的默认实现：
 *   * file  -> default_file_table（POSIX 语义，正是我们要的）
 *   * llcache-> null_llcache_table（**不落盘**：本系统没有可写的持久缓存目录，
 *              走 fs_backing_store 会一路 mkdir 失败；内存缓存照样工作）
 *
 * ★ 调度为什么必须自己写、而且用 CLOCK_MONOTONIC：
 *   NetSurf 的核心是"事件驱动 + 定时器"结构（fetch.c 每 10ms 让 fetcher_poll 跑一轮、
 *   hlcache 定期清理、重排请求延后执行）。这些全部只通过 guit->misc->schedule 表达。
 *   所以"浏览器卡住不刷新"的头号原因就是这张表填错/没跑。
 *   PIT 时钟在 VimtuOS 里是 250Hz（4ms 粒度），CLOCK_MONOTONIC 由内核 228 号系统调用给出，
 *   和 QEMU 的墙钟一致 —— 这就是"该什么时候跑回调"的唯一依据。
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdio.h>                       /* [SCHED] 打点用 snprintf */
#include <unistd.h>                      /* [SCHED] 打点用 write(1) */

/* utils/errors.h 必须先来：netsurf 系列头 里用了 nserror 却不自带这个头 */
#include "utils/errors.h"
#include "netsurf/bitmap.h"
#include "netsurf/browser_window.h"
#include "netsurf/core_window.h"
#include "netsurf/fetch.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "netsurf/netsurf.h"
#include "netsurf/plotters.h"
#include "netsurf/types.h"
#include "netsurf/utf8.h"
#include "netsurf/window.h"
#include "utils/errors.h"
#include "utils/nsurl.h"

#include "desktop/browser_history.h"   /* browser_window_history_back/forward */

#include "vimtu_abi.h"
#include "vimtu_app.h"
#include "vimtu_bitmap.h"
#include "vimtu_canvas.h"
#include "vimtu_font.h"

/* 全局笔（vimtu_plot.c） */
extern const struct plotter_table plot;

/* 位图/布局表由各自文件提供 */
struct gui_bitmap_table *vimtu_get_bitmap_table(void);
struct gui_layout_table *vimtu_get_layout_table(void);

struct vimtu_app g_app;

/* ==================================================================== 调度器 */

struct vimtu_timer {
    struct vimtu_timer *next;
    uint64_t due_ms;                 /* CLOCK_MONOTONIC 毫秒 */
    void (*callback)(void *p);
    void *p;
};

static struct vimtu_timer *g_timers;
static unsigned g_sched_runs;           /* 累计执行过的回调数（诊断用） */

/* 诊断出口：还有多少定时器挂着 / 已经跑过多少回调。
 * 为什么要暴露这两个数：fetch 的推进完全依赖 "guit->misc->schedule -> fetcher_poll" 这条链。
 * 页面空白时，"timers=0 runs=0" 说明链子没接上；"runs 暴涨" 说明链子在转、卡的是 fetcher 内部。 */
unsigned vimtu_schedule_pending(void)
{
    unsigned n = 0;
    struct vimtu_timer *t;

    for (t = g_timers; t != NULL; t = t->next) {
        n++;
    }
    return n;
}

unsigned vimtu_schedule_runs(void)
{
    return g_sched_runs;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* ---------------------------------------------------------------- 诊断记账
 * [SCHED] 只为一件事：证明「第二趟盒树转换的续跑定时器被 (cb,p) 去重静默摘掉」。
 * 判据按这几行计数（URL 带 sched=1 才打，产品环境默认静音、一字不刷）：
 *   [SCHED] add    ms=<t> cb=<p> p=<p> hit=0    入队
 *   [SCHED] dedup  ms=<t> cb=<p> p=<p> hit=1    入队前摘掉了同键的已有项（去重契约）
 *   [SCHED] cancel ms=-1 cb=<p> p=<p> hit=<0|1> schedule(-1)：hit=0 说明"取消"是假象
 *   [SCHED] fire   ms=0  cb=<p> p=<p> hit=0     到期取出执行
 * 条数上限 320：超了停打（防刷屏），判据只认前若干条。
 * ★ 纪律：日志停了不等于进程死了（见交接单 §3）—— 存活只看 [VIMTU] fin / 像素。
 */
#define VIMTU_SCHED_LOG_MAX 320u
static bool g_sched_verbose;
static unsigned g_sched_logged;

void vimtu_sched_set_verbose(const char *url)
{
    g_sched_verbose = (url != NULL) && (strstr(url, "sched=1") != NULL);
}

static void vimtu_sched_log(const char *tag, int ms,
                            void (*callback)(void *p), void *p, int hit)
{
    union { void (*cb)(void *p); void *vp; } u;
    char vtb[128];
    int vn;

    if (!g_sched_verbose || g_sched_logged >= VIMTU_SCHED_LOG_MAX) {
        return;
    }
    g_sched_logged++;
    u.cb = callback;
    vn = snprintf(vtb, sizeof(vtb), "[SCHED] %s ms=%d cb=%p p=%p hit=%d\n",
                  tag, ms, u.vp, p, hit);
    if (vn > 0) {
        (void) write(1, vtb,
                     (size_t)((vn < (int)sizeof(vtb)) ? vn : (int)sizeof(vtb) - 1));
    }
}

/* 摘掉 (callback,p) 对应的定时器；返回是否摘掉了 */
static bool timer_remove(void (*callback)(void *p), void *p)
{
    struct vimtu_timer **pp = &g_timers;

    while (*pp != NULL) {
        struct vimtu_timer *t = *pp;
        if (t->callback == callback && t->p == p) {
            *pp = t->next;
            free(t);
            return true;
        }
        pp = &t->next;
    }
    return false;
}

static nserror vimtu_misc_schedule(int t, void (*callback)(void *p), void *p)
{
    struct vimtu_timer *nt;
    bool dumped;

    if (callback == NULL) {
        return NSERROR_BAD_PARAMETER;
    }

    /* 同 (callback,p) 只允许一份挂着的：先摘再挂（NetSurf 的契约：
     * "Additional calls with the same callback and user parameter will reset
     *  the callback time"） */
    dumped = timer_remove(callback, p);

    if (t < 0) {
        /* ★ 语义缺口（交接单 §2.3）：摘不到也返回 NSERROR_OK —— 上游
         *   html.c:1214 的 cancel_dom_to_box() 因此把"取消成功"当真。
         *   这里只记录事实（hit=0 就是假象），不改契约。 */
        vimtu_sched_log("cancel", -1, callback, p, dumped ? 1 : 0);
        return NSERROR_OK;               /* 负值 = 取消 */
    }

    if (dumped) {
        /* 这条就是头号嫌疑的证据：谁的续跑被当成"同键的另一项"摘掉了 */
        vimtu_sched_log("dedup", t, callback, p, 1);
    }

    nt = (struct vimtu_timer *)calloc(1, sizeof(*nt));
    if (nt == NULL) {
        return NSERROR_NOMEM;
    }
    nt->callback = callback;
    nt->p = p;
    nt->due_ms = mono_ms() + (uint64_t)t;

    /* 无序插入即可：run 的时候扫一遍并且只在**快照**上执行，
     * 这样回调里再 schedule/取消 都不会踩到正在遍历的链表 */
    nt->next = g_timers;
    g_timers = nt;
    vimtu_sched_log("add", t, callback, p, 0);
    return NSERROR_OK;
}

/* 跑一轮到期回调，返回"离下一个到期还有多少毫秒"（没有定时器 -> -1，用于阻塞等待） */
int vimtu_schedule_run(void)
{
    uint64_t now = mono_ms();
    struct vimtu_timer *run = NULL;
    struct vimtu_timer *next;

    /* ① 把到期的全部摘到一个临时链表里（摘的时候已经从 g_timers 移除，
     *    回调里再 schedule 同一个 (cb,p) 不会和自己打架） */
    {
        struct vimtu_timer **pp = &g_timers;
        while (*pp != NULL) {
            struct vimtu_timer *t = *pp;
            if (t->due_ms <= now) {
                *pp = t->next;
                t->next = run;
                run = t;
            } else {
                pp = &t->next;
            }
        }
    }

    /* ② 逐个执行（执行期间链表已经独立） */
    while (run != NULL) {
        next = run->next;
        vimtu_sched_log("fire", 0, run->callback, run->p, 0);
        run->callback(run->p);
        g_sched_runs++;
        free(run);
        run = next;
    }

    /* ③ 算下一次到期 */
    if (g_timers == NULL) {
        return -1;
    }
    now = mono_ms();
    {
        uint64_t soonest = (uint64_t)-1;
        struct vimtu_timer *t;
        for (t = g_timers; t != NULL; t = t->next) {
            if (t->due_ms < soonest) {
                soonest = t->due_ms;
            }
        }
        if (soonest <= now) {
            return 0;
        }
        if (soonest - now > 1000u) {
            return 1000;                 /* 别睡太久：输入/脏区还要照看 */
        }
        return (int)(soonest - now);
    }
}

static void vimtu_misc_quit(void)
{
    g_app.quit = true;
}

static struct gui_misc_table vimtu_misc_table = {
    .schedule = vimtu_misc_schedule,
    .quit = vimtu_misc_quit,
};

/* ==================================================================== 窗口 */

/* ★ v0.14：`struct gui_window` 的定义搬到了 vimtu_app.h（vimtu_main.c 的键盘分派和
 *   vimtu_shell.c 的 Tab 栏都要读每窗口状态，而以前它们只有不透明指针）。
 *   这里只留"Tab 表"的操作：入表/出表/index/激活者。 */

/* ---- Tab 表 / 激活者访问器（app.h 声明，全前端只读）---- */
struct gui_window *vimtu_active(void)
{
    return g_app.active;
}

struct browser_window *vimtu_active_bw(void)
{
    return (g_app.active != NULL) ? g_app.active->bw : NULL;
}

int vimtu_tab_index(const struct gui_window *gw)
{
    int i;

    if (gw == NULL) {
        return -1;
    }
    for (i = 0; i < g_app.count; i++) {
        if (g_app.tabs[i] == gw) {
            return i;
        }
    }
    return -1;                           /* 不在表里（detached / 已销毁） */
}

/* 只打一条焦点契约行，**不改任何状态**（Tab 切回来时用它把新激活者的既有焦点再说一遍） */
void vimtu_focus_log(const struct gui_window *gw, const char *reason)
{
    const enum vimtu_focus f = (gw != NULL) ? gw->focus : VIMTU_FOCUS_ADDR;

    vimtu_log("[BROWSER] focus %s reason=%s\n",
              (f == VIMTU_FOCUS_ADDR) ? "addr" : "page",
              (reason != NULL) ? reason : "?");
}

void vimtu_window_mark_dirty(void)
{
    g_app.need_paint = true;
}

/* 刷新三个按钮的真值（每个可能改变历史的动作之后都要调）。
 * ★ v0.14：只刷**激活 Tab** 的那一份真值 —— 非激活 Tab 的 can_* 在它自己切回来时再刷，
 *   否则两扇窗的后退按钮会互相覆盖。 */
static void refresh_chrome_state(void)
{
    struct gui_window *gw = g_app.active;
    struct browser_window *bw = (gw != NULL) ? gw->bw : NULL;

    if (gw == NULL) {
        return;
    }
    if (bw == NULL) {
        gw->can_back = false;
        gw->can_forward = false;
        gw->can_reload = false;
        return;
    }
    gw->can_back = browser_window_back_available(bw);
    gw->can_forward = browser_window_forward_available(bw);
    gw->can_reload = browser_window_reload_available(bw);
}

/* ---- Tab 表：入表 / 出表 ---- */
static int tab_table_add(struct gui_window *gw)
{
    if (g_app.count >= VIMTU_MAX_TABS) {
        return -1;                       /* 表满：调用方打点并降级成 detached */
    }
    g_app.tabs[g_app.count] = gw;
    g_app.count++;
    gw->index = g_app.count - 1;
    return gw->index;
}

static void tab_table_remove(struct gui_window *gw)
{
    const int idx = vimtu_tab_index(gw);
    int i;

    if (idx < 0) {
        return;
    }
    for (i = idx; i + 1 < g_app.count; i++) {
        g_app.tabs[i] = g_app.tabs[i + 1];
    }
    g_app.count--;
    g_app.tabs[g_app.count] = NULL;
    for (i = 0; i < g_app.count; i++) {
        g_app.tabs[i]->index = i;
    }
}

/* 重算 index / primary / suspended，并把 Tab 栏几何重算一遍（几何的唯一实现在 shell.c） */
void vimtu_tab_reindex(void)
{
    int i;

    for (i = 0; i < g_app.count; i++) {
        struct gui_window *gw = g_app.tabs[i];

        gw->index = i;
        gw->primary = (gw == g_app.active);
        gw->suspended = !gw->primary;
    }
    /* 当前激活者永远是 primary（哪怕表算过一遍） */
    if (g_app.active != NULL) {
        g_app.active->primary = true;
        g_app.active->suspended = false;
    }
    vimtu_shell_layout();
}

/* =============================================== ★ v0.14：Tab 切换（唯一入口） */
/* 语义：把"画布 + 输入 + Chrome"整份交给目标窗口。
 *   · 旧激活者 -> suspended（不接收输入、不参与重绘），打 `tab suspend idx=.. reason=switch`；
 *   · 新激活者 -> suspended=0 / dirty=0（挂起期攒的脏到此为止，切回来整块重绘一次）；
 *   · 只置 need_paint，**不**在这里逐帧画所有 Tab（见 vimtu_window_paint 的注释）。 */
void vimtu_tab_select(struct gui_window *gw)
{
    int from;
    int to;

    if (gw == NULL || gw == g_app.active) {
        return;
    }
    to = vimtu_tab_index(gw);
    if (to < 0) {
        /* 不在表里 = detached（表满降级）或已销毁：不接受激活，绝不能把画面交给它 */
        vimtu_log("[BROWSER] tab switch refused: not in tab table\n");
        return;
    }
    from = vimtu_tab_index(g_app.active);

    if (g_app.active != NULL) {
        struct gui_window *old = g_app.active;

        old->suspended = true;
        old->primary = false;
        vimtu_log("[BROWSER] tab suspend idx=%d reason=switch\n", from);
        /* ★ 自证"非激活一次 redraw 都没调"：离开时把它的绘制计数打出来。
         *   下一次它的计数再出现时（切回来）如果没涨过，就等于证明它一帧都没被画。 */
        vimtu_log("[BROWSER] paint counts idx=%d paints=%u\n", from, old->paints);
    }

    g_app.active = gw;
    gw->suspended = false;
    gw->primary = true;
    gw->dirty = false;

    vimtu_log("[BROWSER] tab switch from=%d to=%d n=%d\n", from, to, g_app.count);
    vimtu_log("[BROWSER] tab resume idx=%d\n", to);
    if (from >= 0) {
        /* 每个 Tab 自己记着"上一次焦点在谁身上"：这里只是把它再说一遍，**不改状态**。
         * 启动那一扇不适用（那时还没有"切回来"这件事，焦点由 main 的 reason=start 打）。 */
        vimtu_focus_log(gw, "switch");
    }
    vimtu_log("[BROWSER] paint counts idx=%d paints=%u\n", to, gw->paints);

    refresh_chrome_state();
    vimtu_tab_reindex();
    g_app.need_paint = true;
}

/* =============================================== ★ v0.14：新建 / 关闭标签页 */
/* 新建：url == NULL 就是一张空白标签页（不导航）。
 *
 * ★ flags 里 **BW_CREATE_HISTORY 必须带**：browser_window_create() 在 flags 既没有 HISTORY
 *   也没有 CLONE 时会 `assert(0 && "Failed: Must have existing for history")` 并返回
 *   BAD_PARAMETER（third_party/netsurf/desktop/browser_window.c:3096-3101）。
 *   BW_CREATE_TAB|BW_CREATE_FOREGROUND 就是核心自己在 target=_blank / Ctrl+点击 时用的组合
 *   （同文件 :4369-4389），前端主动新建走同一条口径 —— 两条路径创出来的 Tab 完全一样。 */
void vimtu_tab_new(const char *url)
{
    struct browser_window *existing = vimtu_active_bw();
    struct browser_window *nbw = NULL;
    enum browser_window_create_flags flags;
    nsurl *u = NULL;
    nserror err;

    if (url != NULL && url[0] != '\0') {
        if (nsurl_create(url, &u) != NSERROR_OK) {
            vimtu_log("[BROWSER] tab new FAILED bad-url\n");
            return;
        }
    }
    flags = (enum browser_window_create_flags)(BW_CREATE_HISTORY | BW_CREATE_TAB |
                                               BW_CREATE_FOREGROUND);
    /* gui_window 的分配/入表/激活都发生在 create 回调（vimtu_window_create）里 */
    err = browser_window_create(flags, u, NULL, existing, &nbw);
    if (u != NULL) {
        nsurl_unref(u);
    }
    if (err != NSERROR_OK || nbw == NULL) {
        vimtu_log("[BROWSER] tab new FAILED err=%d\n", (int)err);
        return;
    }
}

/* 关闭一个标签页。
 *
 * ★ 关掉**最后一个** Tab 的语义（实现选择；docs/browser_tabs_v013.md 与验收断言同口径）：
 *   浏览器**不退出**，而是先新建一张空白 Tab、再关掉这一扇 ——
 *   顺序不能反：在 destroy 回调里创窗口会重入 core 的销毁路径
 *   （browser_window.c:1872-1875 正在 guit->window->destroy() 里面）。 */
void vimtu_tab_close(struct gui_window *gw)
{
    const int idx = vimtu_tab_index(gw);

    if (idx < 0) {
        vimtu_log("[BROWSER] tab close ignored: not in tab table\n");
        return;
    }
    if (g_app.count <= 1) {
        vimtu_log("[BROWSER] tab close last n=%d idx=%d -> new blank tab\n", g_app.count, idx);
        vimtu_tab_new(NULL);
        if (gw->bw != NULL) {
            browser_window_destroy(gw->bw);      /* 回调里会把它从表里摘掉并 free */
        }
        g_app.need_paint = true;
        return;
    }
    if (gw->bw != NULL) {
        browser_window_destroy(gw->bw);
    }
    g_app.need_paint = true;
}

/* ---- 窗口创建 ----
 * ★ v0.14 取消"第二扇窗口降级成空白"：每扇窗都指向同一块画布，`primary` 的语义变成
 *   "它是不是 g_app.active"（原来 = "它是不是第一扇"）。这是 target=_blank 能显示出来的关键。 */
static struct gui_window *vimtu_window_create(struct browser_window *bw,
                                             struct gui_window *existing,
                                             gui_window_create_flags flags)
{
    struct gui_window *gw;
    bool foreground;
    int rc;

    (void)existing;                      /* Tab 不继承父窗的滚动/URL（各自独立文档） */

    gw = (struct gui_window *)calloc(1, sizeof(*gw));
    if (gw == NULL) {
        return NULL;
    }
    gw->bw = bw;
    gw->extent_w = VIMTU_PAGE_W;
    gw->extent_h = VIMTU_PAGE_H;
    gw->drag_status = CORE_WINDOW_DRAG_NONE;
    /* 新 Tab 的初始焦点在地址栏（像所有浏览器的"新建标签页"）：url_fresh 为真，
     * 于是第一个字符会清空旧 URL —— 正是"新建标签页直接打字"的期望行为。 */
    gw->focus = VIMTU_FOCUS_ADDR;
    gw->url_editing = true;
    gw->url_fresh = true;
    gw->addr_caret = 0;
    gw->suspended = true;
    gw->primary = false;

    if (!g_app.canvas_ok) {
        /* 画布在这里建（而不是 main 里）：窗口尺寸/装饰都是"窗口"的属性，
         * 而且核心只有在 create 回调里才保证 gui_window 是活的。 */
        rc = vimtu_canvas_open(&g_app.canvas, VIMTU_CANVAS_W, VIMTU_CANVAS_H);
        if (rc != 0) {
            vimtu_log("[BROWSER] fatal canvas open failed rc=%d\n", rc);
            free(gw);
            return NULL;
        }
        g_app.canvas_ok = true;

        /* 声明成"窗口"：标题栏/圆角/三按钮由合成器画，客户区从第 25 行开始 */
        (void)v64_wl_set_decor(g_app.canvas.surf, V64_WL_DECOR_WINDOW, "Vimtu 浏览器");
        (void)v64_wl_set_app(g_app.canvas.surf, "browser");
    }
    /* ★ 共用同一块画布：不再有 canvas == NULL 的"附加窗口" */
    gw->canvas = &g_app.canvas;

    if (tab_table_add(gw) < 0) {
        /* 表满（VIMTU_MAX_TABS）：仍然交出一个**合法的** gui_window（核心要求非 NULL，
         * 否则 browser_window_create 会 BAD_PARAMETER 并把新页丢掉），但它不进 Tab 栏、
         * 永远不会被激活/绘制。这是硬上限下的诚实降级，打点看得见。 */
        vimtu_log("[BROWSER] tab full n=%d window detached UNVERIFIED\n", g_app.count);
        return gw;
    }

    /* 前台/后台：核心在 target=_blank / Ctrl+点击 时给的是 GW_CREATE_TAB|GW_CREATE_FOREGROUND；
     * 第一扇窗（表里原来空的）必须前台，否则没人画。 */
    foreground = (((flags & GW_CREATE_FOREGROUND) != 0) || ((flags & GW_CREATE_TAB) != 0) ||
                  (g_app.active == NULL));
    if (foreground) {
        vimtu_tab_select(gw);
    } else {
        vimtu_log("[BROWSER] tab suspend idx=%d reason=background\n", gw->index);
    }
    vimtu_log("[BROWSER] tab new n=%d active=%d\n", g_app.count, gw->index);
    vimtu_tab_reindex();
    /* 契约行：新建之后 Tab 栏几何一定变了（多了一个），重打一遍给验收算坐标 */
    vimtu_shell_log_tabs();
    g_app.need_paint = true;
    return gw;
}

/* ---- 窗口销毁 ----
 * ★ 从 Tab 表摘除；若销毁的是激活者，则把激活权交给"同一位置上还活着的那扇"
 *   （没有就留空 —— 主循环与 repaint 都必须是 active == NULL 安全的）。 */
static void vimtu_window_destroy(struct gui_window *gw)
{
    int idx;
    bool was_active;
    unsigned paints;

    if (gw == NULL) {
        return;
    }
    idx = vimtu_tab_index(gw);
    was_active = (g_app.active == gw);
    paints = gw->paints;
    tab_table_remove(gw);

    vimtu_log("[BROWSER] tab close n=%d idx=%d\n", g_app.count, idx);
    if (idx >= 0) {
        vimtu_log("[BROWSER] paint counts idx=%d paints=%u\n", idx, paints);
    }

    if (was_active) {
        g_app.active = NULL;
        if (g_app.count > 0) {
            int next = (idx < g_app.count) ? idx : (g_app.count - 1);

            if (next < 0) {
                next = 0;
            }
            g_app.active = g_app.tabs[next];
            g_app.active->suspended = false;
            g_app.active->primary = true;
            g_app.active->dirty = false;
            vimtu_log("[BROWSER] tab resume idx=%d\n", next);
            vimtu_focus_log(g_app.active, "switch");
        }
    }
    free(gw);                            /* 之后绝不能再读 gw（bw 由核心 free） */
    vimtu_tab_reindex();
    refresh_chrome_state();
    /* Tab 栏几何变了（少了一个）：重打 `tab bar` / `tab rect`，并让主循环重绘一次 */
    vimtu_shell_log_tabs();
    g_app.need_paint = true;
}

static nserror vimtu_window_invalidate(struct gui_window *gw, const struct rect *rect)
{
    (void)rect;
    /* 核心说"这块脏了"。真重绘放到事件循环里做：invalidate 可能在 redraw 过程中被调，
     * 这里立刻重画就是递归重绘（NetSurf 文档也明确要求不要在这条回调里开始画）。
     * ★ v0.14：非激活 Tab **只置自己的 dirty** —— 它一帧都不画（见 vimtu_window_paint），
     *   等它切回来时整块重绘一次就把这些脏一起消化掉。 */
    if (gw == NULL) {
        return NSERROR_OK;
    }
    if (gw == g_app.active) {
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
    return NSERROR_OK;
}

static bool vimtu_window_get_scroll(struct gui_window *gw, int *sx, int *sy)
{
    if (gw == NULL || sx == NULL || sy == NULL) {
        return false;
    }
    *sx = gw->scrollx;
    *sy = gw->scrolly;
    return true;
}

static nserror vimtu_window_set_scroll(struct gui_window *gw, const struct rect *rect)
{
    int maxx;
    int maxy;

    if (gw == NULL || rect == NULL) {
        return NSERROR_OK;
    }
    /* NetSurf 的语义："保证 rect 可见"；最简单的合法实现是把指定点滚到左上角。
     * 再按内容范围夹一下，避免滚到页面外的空白里。 */
    maxx = gw->extent_w - VIMTU_PAGE_W;
    maxy = gw->extent_h - VIMTU_PAGE_H;
    if (maxx < 0) {
        maxx = 0;
    }
    if (maxy < 0) {
        maxy = 0;
    }

    gw->scrollx = rect->x0;
    gw->scrolly = rect->y0;
    if (gw->scrollx < 0) {
        gw->scrollx = 0;
    }
    if (gw->scrollx > maxx) {
        gw->scrollx = maxx;
    }
    if (gw->scrolly < 0) {
        gw->scrolly = 0;
    }
    if (gw->scrolly > maxy) {
        gw->scrolly = maxy;
    }
    /* ★ v0.14：滚动属于**这一扇窗**；非激活时只置它自己的 dirty（不画） */
    if (gw == g_app.active) {
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
    return NSERROR_OK;
}

static nserror vimtu_window_get_dimensions(struct gui_window *gw, int *width, int *height)
{
    (void)gw;
    if (width == NULL || height == NULL) {
        return NSERROR_BAD_PARAMETER;
    }
    /* 视口 = 页面区（Chrome 和合成器标题栏已经让开了） */
    *width = VIMTU_PAGE_W;
    *height = VIMTU_PAGE_H;
    return NSERROR_OK;
}

static nserror vimtu_window_event(struct gui_window *gw, enum gui_window_event event)
{
    if (gw == NULL) {
        return NSERROR_OK;
    }
    switch (event) {
    case GW_EVENT_UPDATE_EXTENT:
        if (gw->bw != NULL) {
            (void)browser_window_get_extents(gw->bw, true, &gw->extent_w, &gw->extent_h);
        }
        break;

    case GW_EVENT_REMOVE_CARET:
        gw->caret = false;
        break;

    case GW_EVENT_START_THROBBER:
        gw->throbber = true;
        break;

    case GW_EVENT_STOP_THROBBER:
        gw->throbber = false;
        break;

    default:
        return NSERROR_OK;
    }
    /* ★ v0.14：事件是**每窗口**的；只有激活者的 Chrome 真值要立刻重刷/重画 */
    if (gw == g_app.active) {
        refresh_chrome_state();
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
    return NSERROR_OK;
}

static void vimtu_window_set_title(struct gui_window *gw, const char *title)
{
    if (gw == NULL || title == NULL) {
        return;
    }
    /* ★ v0.14：标题是**每窗口**的（Tab 栏就靠它显示）。 */
    strncpy(gw->title, title, sizeof(gw->title) - 1);
    gw->title[sizeof(gw->title) - 1] = '\0';

    /* 合成器的窗口标题栏只有一条：只有**激活 Tab** 的标题可以往上写，
     * 否则后台 Tab 的标题会把用户正看着的那扇窗改掉。 */
    if (g_app.canvas_ok && gw == g_app.active) {
        (void)v64_wl_set_decor(g_app.canvas.surf, V64_WL_DECOR_WINDOW, gw->title);
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
}

/* ★ v0.14.2 M0-1：把内容里的 title 拉进窗口装饰。
 *   为什么需要这个：`content__set_title()`（content.c:1082）只把字符串存进 content，
 *   **不发任何通知**；browser_window 也只在"内容就绪"那一刻读一次 title
 *   （browser_window.c:753 -> guit->window->set_title）。所以脚本里 `document.title = x`
 *   之后装饰栏永远不变 —— 实机证据：加载后一条 `[WL64] decor … title="js-m0-fixture"`，
 *   脚本改成 vimtu-title-probe-64 之后再没有第二条 decor 行。
 *   这里在事件循环里做一次"字符串比较 + 变化才推"，代价是一次 strcmp，不引入轮询风暴。 */
void vimtu_window_sync_title(struct gui_window *gw)
{
    const char *t;

    if (gw == NULL || gw->bw == NULL) {
        return;
    }
    if (browser_window_get_content(gw->bw) == NULL) {
        return;
    }
    t = browser_window_get_title(gw->bw);
    if (t == NULL || t[0] == '\0') {
        return;
    }
    if (strcmp(t, gw->title) == 0) {
        return;
    }
    vimtu_log("[BROWSER] title sync from=%s to=%s tab=%d\n",
              gw->title[0] ? gw->title : "(empty)", t, gw->index);
    vimtu_window_set_title(gw, t);
}

static nserror vimtu_window_set_url(struct gui_window *gw, struct nsurl *url)
{
    const char *s;

    if (url == NULL) {
        return NSERROR_OK;
    }
    s = nsurl_access(url);
    if (s == NULL) {
        return NSERROR_OK;
    }
    /* ★ v0.12.15：**用户正在地址栏打字时，页面 URL 不许改写它**。
     *   现场（v0.12.14 实机）：首页 data: 页解析完成时 NetSurf 回调 set_url，把 511 字节
     *   的 data: URL 塞满地址栏缓冲；之后每个按键都因 n+1 >= sizeof(url) 被丢弃，
     *   用户看到的是"地址栏只吃进 2 个字符，回车却回到内建页"。
     * ★ v0.13：判据从 url_editing 改成 addr_dirty。
     *   url_editing 现在是"焦点在地址栏"的派生量（光标在那里就会一直是真），拿它当
     *   "用户在打字"会使导航后（focus 按契约回到地址栏）真实 URL 永远写不进去；
     *   addr_dirty 只在真的按过字/退格时为真，正好是这条保护想要的语义。 */
    if (gw->url_editing && gw->addr_dirty) {
        if (gw == g_app.active) {
            refresh_chrome_state();
            g_app.need_paint = true;
        }
        return NSERROR_OK;
    }
    strncpy(gw->url, s, sizeof(gw->url) - 1);
    gw->url[sizeof(gw->url) - 1] = '\0';
    if (strlen(s) >= sizeof(gw->url) - 1) {
        /* 超长 URL（data: 页）只留前面一段：地址栏是"人看的东西"，不是真源 */
        vimtu_log("[BROWSER] address url truncated len=%u\n", (unsigned)strlen(s));
    }

    if (gw == g_app.active) {
        refresh_chrome_state();
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
    return NSERROR_OK;
}

static void vimtu_window_set_status(struct gui_window *gw, const char *text)
{
    if (gw == NULL) {
        return;
    }
    if (text == NULL) {
        gw->status[0] = '\0';
        return;
    }
    strncpy(gw->status, text, sizeof(gw->status) - 1);
    gw->status[sizeof(gw->status) - 1] = '\0';
}

static void vimtu_window_set_pointer(struct gui_window *gw, enum gui_pointer_shape shape)
{
    /* 指针形状由内核/合成器管（本 ABI 没有"设置光标形状"的号段） */
    (void)gw;
    (void)shape;
}

static void vimtu_window_place_caret(struct gui_window *gw, int x, int y, int height,
                                     const struct rect *clip)
{
    (void)clip;
    if (gw == NULL) {
        return;
    }
    gw->caret_x = x;
    gw->caret_y = y;
    gw->caret_h = height;
    gw->caret = true;
    if (gw == g_app.active) {
        g_app.need_paint = true;
    } else {
        gw->dirty = true;
    }
}

static struct gui_window_table vimtu_window_table = {
    .create = vimtu_window_create,
    .destroy = vimtu_window_destroy,
    .invalidate = vimtu_window_invalidate,
    .get_scroll = vimtu_window_get_scroll,
    .set_scroll = vimtu_window_set_scroll,
    .get_dimensions = vimtu_window_get_dimensions,
    .event = vimtu_window_event,

    /* 可选成员：给了就有窗口标题/地址栏/状态栏，没给核心会用空实现 */
    .set_title = vimtu_window_set_title,
    .set_url = vimtu_window_set_url,
    .set_status = vimtu_window_set_status,
    .set_pointer = vimtu_window_set_pointer,
    .place_caret = vimtu_window_place_caret,
};

/* ============================================================ core window 表
 *
 * 本前端的 cookie 管理器/全局历史/本地历史这些 core window 界面都没做，核心只用它
 * （如果将来做的话）来画/滚动。所以这里给一份"能回答尺寸与滚动、但永不 invalidate"
 * 的真实实现：至少 core 内部那些 helper（cw_helper_scroll_visible）不会踩空。
 */
static nserror vimtu_corewindow_invalidate(struct core_window *cw, const struct rect *rect)
{
    (void)cw;
    (void)rect;
    return NSERROR_OK;
}

static nserror vimtu_corewindow_set_extent(struct core_window *cw, int width, int height)
{
    (void)cw;
    (void)width;
    (void)height;
    return NSERROR_OK;
}

static nserror vimtu_corewindow_set_scroll(struct core_window *cw, int x, int y)
{
    (void)cw;
    (void)x;
    (void)y;
    return NSERROR_OK;
}

static nserror vimtu_corewindow_get_scroll(const struct core_window *cw, int *x, int *y)
{
    (void)cw;
    if (x != NULL) {
        *x = 0;
    }
    if (y != NULL) {
        *y = 0;
    }
    return NSERROR_OK;
}

static nserror vimtu_corewindow_get_dimensions(const struct core_window *cw, int *width, int *height)
{
    (void)cw;
    if (width != NULL) {
        *width = VIMTU_PAGE_W;
    }
    if (height != NULL) {
        *height = VIMTU_PAGE_H;
    }
    return NSERROR_OK;
}

static nserror vimtu_corewindow_drag_status(struct core_window *cw, core_window_drag_status ds)
{
    (void)cw;
    (void)ds;
    return NSERROR_OK;
}

static struct core_window_table vimtu_corewindow_table = {
    .invalidate = vimtu_corewindow_invalidate,
    .set_extent = vimtu_corewindow_set_extent,
    .set_scroll = vimtu_corewindow_set_scroll,
    .get_scroll = vimtu_corewindow_get_scroll,
    .get_dimensions = vimtu_corewindow_get_dimensions,
    .drag_status = vimtu_corewindow_drag_status,
};

/* ================================================================ fetch 表 */

/* file:// 的 MIME 猜测。核心只在 file: 协议和表单文件控件里用它，
 * 但 filetype 是**必需成员**（verify_fetch_register 硬性检查）。 */
static const char *vimtu_fetch_filetype(const char *unix_path)
{
    static char mime[64];
    const char *dot;

    if (unix_path == NULL) {
        return "application/octet-stream";
    }
    dot = strrchr(unix_path, '.');
    if (dot == NULL) {
        return "text/plain";
    }

    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) {
        return "text/html";
    }
    if (strcasecmp(dot, ".css") == 0) {
        return "text/css";
    }
    if (strcasecmp(dot, ".txt") == 0) {
        return "text/plain";
    }
    if (strcasecmp(dot, ".js") == 0) {
        return "text/javascript";
    }
    if (strcasecmp(dot, ".png") == 0) {
        return "image/png";
    }
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) {
        return "image/jpeg";
    }
    if (strcasecmp(dot, ".gif") == 0) {
        return "image/gif";
    }
    if (strcasecmp(dot, ".bmp") == 0) {
        return "image/bmp";
    }
    if (strcasecmp(dot, ".ico") == 0) {
        return "image/vnd.microsoft.icon";
    }
    if (strcasecmp(dot, ".svg") == 0) {
        return "image/svg+xml";
    }
    if (strcasecmp(dot, ".webp") == 0) {
        return "image/webp";
    }

    /* 未知扩展名：把扩展名本身当一个私有 MIME 返回（比 "text/plain" 更诚实：
     * 核心会按未知类型处理，不会把二进制当文本渲染成乱码页） */
    strncpy(mime, "application/x.", sizeof(mime) - 1);
    mime[sizeof(mime) - 1] = '\0';
    strncat(mime, dot + 1, sizeof(mime) - strlen(mime) - 1);
    return mime;
}

/* 内建资源（resource: 协议）：NetSurf 每载入一页都要读内建样式表
 *   resource:default.css / quirks.css / internal.css / user.css
 * 前端必须通过 **get_resource_data 交出这些字节**。
 *
 * ★ v0.12.22 真修复（这是"网页挤成一列"的根因）：
 *   此前这里交的是一张**空占位 CSS**。空 CSS 不会报错，但 NetSurf 的 **UA 基础样式**
 *   （`div/p/h1 { display:block }`、边距、默认字体大小……）全在 default.css 里 ——
 *   没有它，所有元素退回 `display:inline`，而 inline 盒**不认 width/height**，
 *   于是整页文字按一个字符宽（9px）挤成一列。实测证据：
 *     · 连 `<div style="width:120px;height:60px">`（不在 flex 里）都只画成 9×20；
 *     · bing `render boxes=2050 flex=2` 但 `extents h=32689`（单列高塔）；
 *   现在把上游 `resources/{default,quirks,internal}.css` 由 tools/browser_res_css.py
 *   编成 C 数组（生成的 vimtu_res_css.h），按路径交回去。user.css 上游没有这个文件，
 *   交空的合法 CSS（这是**正确**行为，不是失败）。
 */
#include "vimtu_res_css.h"

static nserror vimtu_fetch_get_resource_data(const char *path, const uint8_t **data, size_t *data_len)
{
    if (path == NULL || data == NULL || data_len == NULL) {
        return NSERROR_BAD_PARAMETER;
    }

    if (strstr(path, "default.css") != NULL) {
        *data = (const uint8_t *)VIMTU_RES_DEFAULT_CSS;
        *data_len = sizeof(VIMTU_RES_DEFAULT_CSS) - 1;
        return NSERROR_OK;
    }
    if (strstr(path, "quirks.css") != NULL) {
        *data = (const uint8_t *)VIMTU_RES_QUIRKS_CSS;
        *data_len = sizeof(VIMTU_RES_QUIRKS_CSS) - 1;
        return NSERROR_OK;
    }
    if (strstr(path, "internal.css") != NULL) {
        *data = (const uint8_t *)VIMTU_RES_INTERNAL_CSS;
        *data_len = sizeof(VIMTU_RES_INTERNAL_CSS) - 1;
        return NSERROR_OK;
    }
    if (strstr(path, "user.css") != NULL) {
        *data = (const uint8_t *)VIMTU_RES_USER_CSS;
        *data_len = sizeof(VIMTU_RES_USER_CSS) - 1;
        return NSERROR_OK;
    }
    return NSERROR_NOT_FOUND;
}

static nserror vimtu_fetch_release_resource_data(const uint8_t *data)
{
    (void)data;
    return NSERROR_OK;               /* 指向静态字符串，不需要释放 */
}

static struct gui_fetch_table vimtu_fetch_table = {
    .filetype = vimtu_fetch_filetype,
    .get_resource_data = vimtu_fetch_get_resource_data,
    .release_resource_data = vimtu_fetch_release_resource_data,
};

/* ================================================================= utf8 表
 *
 * 本系统的"本地编码"就是 UTF-8（页面、文件名、标题栏都是），所以转换 = 拷贝。
 * 两个成员都是**必需**的（verify_utf8_register 硬性检查）。
 */
static nserror vimtu_utf8_to_local(const char *string, size_t len, char **result)
{
    if (string == NULL || result == NULL) {
        return NSERROR_BAD_PARAMETER;
    }
    if (len == 0) {
        len = strlen(string);
    }
    *result = strndup(string, len);
    return (*result != NULL) ? NSERROR_OK : NSERROR_NOMEM;
}

static struct gui_utf8_table vimtu_utf8_table = {
    .utf8_to_local = vimtu_utf8_to_local,
    .local_to_utf8 = vimtu_utf8_to_local,
};

/* ============================================================ 总表 + 注册 */

nserror vimtu_table_register(void)
{
    static struct netsurf_table table;

    memset(&table, 0, sizeof(table));
    table.misc = &vimtu_misc_table;
    table.window = &vimtu_window_table;
    table.corewindow = &vimtu_corewindow_table;
    table.bitmap = vimtu_get_bitmap_table();
    table.layout = vimtu_get_layout_table();
    table.fetch = &vimtu_fetch_table;
    table.utf8 = &vimtu_utf8_table;
    /* ★ v0.13：下载表（gui_factory.c:307-329 的 verify_download_register 要求 create/data/
     * error/done **四个**都在，缺一个就 BAD_PARAMETER）。这里以前是 NULL -> gui_factory 填
     * 它自己的默认表，而默认 create 直接返回 NULL -> download.c:158-165 返回 NOMEM ->
     * llcache_handle_abort -> 串口静默 = 用户看到的"点了没反应"。四行实现见 vimtu_download.c。 */
    table.download = vimtu_get_download_table();

    /* clipboard / search / search_web / file / llcache 留 NULL：
     * gui_factory.c 会给它们填默认实现（剪贴板=空、搜索=空、file=POSIX、
     * llcache=不落盘的 null 表）。本前端没有可视的剪贴板/搜索界面，
     * 自行实现一遍只会多一份和核心语义漂移的代码。 */

    return netsurf_register(&table);
}

/* ============================================================ 竖直滚动条 */
/* 几何的唯一真源。绘制（sb_draw64）与鼠标（vimtu_sb_scroll_from_mouse64）
 * 都从这里取 thumb 高度，避免"画的地方"和"拖的地方"两把尺子。 */
static int sb_thumb_h64(int extent_h)
{
    int th;

    if (extent_h <= VIMTU_PAGE_H) {
        return VIMTU_PAGE_H;
    }
    th = (int)(((int64_t)VIMTU_PAGE_H * (int64_t)VIMTU_PAGE_H) / (int64_t)extent_h);
    if (th < 24) {
        th = 24;                          /* 再长的页面也留得住一个能抓的 thumb */
    }
    if (th > VIMTU_PAGE_H) {
        th = VIMTU_PAGE_H;
    }
    return th;
}

int vimtu_sb_scroll_from_mouse64(int extent_h, int mouse_y)
{
    int th = sb_thumb_h64(extent_h);
    int track = VIMTU_PAGE_H - th;
    int maxy = extent_h - VIMTU_PAGE_H;
    int pos = mouse_y - VIMTU_PAGE_Y - th / 2;

    if (pos < 0) {
        pos = 0;
    }
    if (pos > track) {
        pos = track;
    }
    if (track <= 0 || maxy <= 0) {
        return 0;
    }
    return (int)(((int64_t)pos * (int64_t)maxy) / (int64_t)track);
}

/* extent_h <= 页面高度时不画（不假装有滚动条）；thumb 位置按滚动比例落 */
static void sb_draw64(struct vimtu_canvas *c, int extent_h, int scroll_y)
{
    int x0 = VIMTU_PAGE_W - VIMTU_SB_W;
    int y0 = VIMTU_PAGE_Y;
    int th;
    int track;
    int maxy;
    int ty;

    if (c == NULL || extent_h <= VIMTU_PAGE_H) {
        return;
    }
    th = sb_thumb_h64(extent_h);
    track = VIMTU_PAGE_H - th;
    maxy = extent_h - VIMTU_PAGE_H;
    ty = y0;
    if (track > 0 && maxy > 0) {
        if (scroll_y < 0) {
            scroll_y = 0;
        }
        if (scroll_y > maxy) {
            scroll_y = maxy;
        }
        ty = y0 + (int)(((int64_t)track * (int64_t)scroll_y) / (int64_t)maxy);
    }

    vimtu_canvas_clip(c, x0, y0, VIMTU_PAGE_W, y0 + VIMTU_PAGE_H);
    vimtu_canvas_fill(c, x0, y0, VIMTU_SB_W, VIMTU_PAGE_H, 0xF2F2F2u);   /* 轨道 */
    vimtu_canvas_fill(c, x0 + 2, ty, VIMTU_SB_W - 4, th, 0x9A9A9Au);     /* thumb */
    vimtu_canvas_clip(c, 0, y0, VIMTU_PAGE_W, y0 + VIMTU_PAGE_H);
}

/* =============================================================== 绘制一帧 */

/* ★ v0.14：**只画激活 Tab**（这是"非激活 Tab 一次 redraw 都不调"的实现点）。
 *
 *   为什么不做"每帧把所有 Tab 各画一遍再合成"：只有一块画布（内核像素上限），
 *   画多份等于把同一块像素反复覆盖 —— 除了浪费，还会让"内容串台"变得看不出来。
 *   切换 Tab 的语义就是"整块重绘一次"（现在的 paint 本来就是全量重绘 + 整面 flush），
 *   所以只要保证"画布上永远是 active 的内容"就够了。
 *
 *   自证：每帧打 `[BROWSER] paint idx=%d active=%d`（前 12 帧），idx 与 active 恒等；
 *   Tab 切换/关闭时打 `[BROWSER] paint counts idx=%d paints=%u`，非激活 Tab 的计数不涨。 */
void vimtu_window_paint(void)
{
    struct gui_window *gw = g_app.active;
    struct vimtu_canvas *c = &g_app.canvas;
    struct rect clip;
    struct redraw_context ctx;
    unsigned ink;
    unsigned total;
    unsigned permille;

    if (!g_app.canvas_ok || gw == NULL || c->px == NULL) {
        g_app.need_paint = false;
        return;
    }
    /* 双保险：挂起态/非 primary 的窗口**绝不**进绘制路径（哪怕有人误把它设成 active） */
    if (gw->suspended || !gw->primary) {
        vimtu_log("[BROWSER] paint skip idx=%d active=%d suspended=%d\n",
                  gw->index, vimtu_tab_index(gw), gw->suspended ? 1 : 0);
        g_app.need_paint = false;
        return;
    }

    /* ---- ① 页面区：先刷白底，再把文档画进去 ---- */
    vimtu_canvas_clip(c, 0, VIMTU_PAGE_Y, VIMTU_PAGE_W, VIMTU_PAGE_Y + VIMTU_PAGE_H);
    vimtu_canvas_fill(c, 0, VIMTU_PAGE_Y, VIMTU_PAGE_W, VIMTU_PAGE_H, 0xFFFFFFu);
    {
        /* ★ v0.12.15 诊断：刷白之后墨量必须为 0。
         *   若这里非 0，说明"页面区没被整块刷白"，那 [BROWSER] paint ink= 就不能当内容判据。 */
        static unsigned dbg_fill;
        if (dbg_fill < 3u) {
            unsigned ink0 = vimtu_canvas_count_ink(c, 0, VIMTU_PAGE_Y,
                                                   VIMTU_PAGE_W, VIMTU_PAGE_H, 0xFFFFFFu);
            dbg_fill++;
            vimtu_log("[BROWSER] pagefill ink=%u\n", ink0);
        }
    }

    clip.x0 = 0;
    clip.y0 = VIMTU_PAGE_Y;
    clip.x1 = VIMTU_PAGE_W;
    clip.y1 = VIMTU_PAGE_Y + VIMTU_PAGE_H;

    ctx.interactive = true;
    ctx.background_images = true;
    ctx.plot = &plot;
    ctx.priv = c;


    /* ★ v0.13：每帧复位 [PLOT] 打点的计数（否则页面背景每帧吃一个名额，
     *   8 帧之后真正的元素永远打不出来 —— 键盘验收就是被这个坑卡住的）。 */
    vimtu_plot_frame_begin();
    if (gw->bw != NULL) {
        (void)browser_window_redraw(gw->bw,
                                   -gw->scrollx,                    /* 文档原点的画布坐标 */
                                   VIMTU_PAGE_Y - gw->scrolly,
                                   &clip, &ctx);
    }

    /* ---- ② 光标（文本框里的竖线）---- */
    if (gw->caret) {
        int cx = gw->caret_x - gw->scrollx;
        int cy = VIMTU_PAGE_Y + gw->caret_y - gw->scrolly;
        vimtu_canvas_clip(c, 0, VIMTU_PAGE_Y, VIMTU_PAGE_W, VIMTU_PAGE_Y + VIMTU_PAGE_H);
        vimtu_canvas_fill(c, cx, cy, 1, gw->caret_h, 0x000000u);
    }

    /* ---- ②c 竖直滚动条（内容比页面高才出现）---- */
    if (gw->bw != NULL) {
        int ew = 0;
        int eh = VIMTU_PAGE_H;
        if (browser_window_get_extents(gw->bw, true, &ew, &eh) == NSERROR_OK) {
            sb_draw64(c, eh, gw->scrolly);
            {
                static unsigned dbg_ext;
                if (dbg_ext < 3u) {
                    dbg_ext++;
                    vimtu_log("[BROWSER] extents w=%d h=%d scroll=%d,%d\n",
                              ew, eh, gw->scrollx, gw->scrolly);
                }
            }
        }
    }

    /* ---- ③ Chrome 最后画（永远压在页面之上，不会被页面内容盖住）---- */
    vimtu_shell_draw(&g_app);

    /* ---- ④ 证据：这一帧到底有没有画出东西 ---- */
    g_app.frame++;
    gw->paints++;
    gw->dirty = false;                   /* 这一帧就是全量的，挂起期的脏到此消化完 */
    total = (unsigned)VIMTU_PAGE_W * (unsigned)VIMTU_PAGE_H;
    ink = vimtu_canvas_count_ink(c, 0, VIMTU_PAGE_Y, VIMTU_PAGE_W, VIMTU_PAGE_H, 0xFFFFFFu);
    permille = (total != 0) ? (unsigned)(((uint64_t)ink * 1000u) / total) : 0u;

    /* ★ v0.14 契约行：[BROWSER] paint idx=%d active=%d —— 只在前 12 帧打。
     *   idx 恒等于 active（只有激活者能被画），测试 "不许出现 idx != active" 就靠它。 */
    if (g_app.frame <= 12u) {
        vimtu_log("[BROWSER] paint idx=%d active=%d\n", gw->index, vimtu_tab_index(gw));
    }

    /* 前 10 帧逐帧打，之后每 30 帧一条（串口是 115200，别把证据刷成噪音） */
    if (g_app.frame <= 10 || (g_app.frame % 30u) == 0) {
        vimtu_log("[BROWSER] paint frame=%u ink=%u.%u%%\n",
                  g_app.frame, permille / 10u, permille % 10u);
    }

    /* ---- ⑤ 上屏（damage + commit + dispatch(0)）---- */
    vimtu_canvas_flush(c, 0, VIMTU_CONTENT_Y, VIMTU_CANVAS_W, VIMTU_CANVAS_H - VIMTU_CONTENT_Y);

    g_app.need_paint = false;
}

/* ========================================================== 导航（给外壳用） */
/* ★ v0.14：这三个动作只对**激活 Tab** 生效（Chrome 的按钮属于当前视图）。
 *   非激活 Tab 的历史不变 —— 它自己的 can_back 在切回来时由 refresh_chrome_state 重算。 */

void vimtu_window_back(void)
{
    struct gui_window *gw = g_app.active;
    struct browser_window *bw = (gw != NULL) ? gw->bw : NULL;

    if (bw == NULL) {
        return;
    }
    if (!browser_window_back_available(bw)) {
        return;                       /* 真值驱动：不能退就不动 */
    }
    (void)browser_window_history_back(bw, false);
    refresh_chrome_state();
    g_app.need_paint = true;
}

void vimtu_window_forward(void)
{
    struct gui_window *gw = g_app.active;
    struct browser_window *bw = (gw != NULL) ? gw->bw : NULL;

    if (bw == NULL) {
        return;
    }
    if (!browser_window_forward_available(bw)) {
        return;
    }
    (void)browser_window_history_forward(bw, false);
    refresh_chrome_state();
    g_app.need_paint = true;
}

void vimtu_window_reload(void)
{
    struct gui_window *gw = g_app.active;
    struct browser_window *bw = (gw != NULL) ? gw->bw : NULL;

    if (bw == NULL) {
        return;
    }
    (void)browser_window_reload(bw, true);
    gw->throbber = true;
    refresh_chrome_state();
    g_app.need_paint = true;
}
