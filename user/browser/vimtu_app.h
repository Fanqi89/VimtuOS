/* user/browser/vimtu_app.h - 前端的进程内共享状态（★ v0.14：多标签页）
 *
 * 为什么 v0.14 要把状态拆成两层：
 *   v0.13 之前本前端只有一扇窗，于是"窗口状态"（URL/标题/焦点/滚动/光标）和"进程状态"
 *   （画布/帧号/退出标志）混在同一个 g_app 里。多标签页来了以后这个混法有两个硬伤：
 *     ① `target=_blank` / Ctrl+点击 会让核心**再调一次** gui_window->create
 *        （third_party/netsurf/desktop/browser_window.c:4368-4410 走 BW_CREATE_TAB），
 *        两扇窗共用一个 url[512] 就必然串台；
 *     ② 每个 Tab 有自己的 browser_window（各自 jsheap/history/scroll/focus，
 *        browser_window.c:3184/3198 每窗口一份），前端必须按窗口存同样的东西，否则
 *        切回来内容、滚动位置、地址栏文字全被打乱。
 *
 *   所以现在的划分是**按"谁拥有它"分**，不是按"以前在哪"分：
 *     · struct gui_window  —— 每窗口一份（URL/标题/状态/焦点/caret/滚动/extent/挂起位）；
 *     · struct vimtu_app   —— 进程一份（一块画布、Tab 表、激活者、脏标志、帧号、退出）。
 *   `struct gui_window` 的定义从 vimtu_table.c 搬到这里，因为 vimtu_main.c（键盘分派）和
 *   vimtu_shell.c（Tab 栏）都要读它 —— 以前它们只能拿到不透明指针，靠 g_app 里的副本来
 *   绕过去，那正是串台的源头。
 *
 * ★ 画布只有一块（内核硬上限 WL64_MAX_PIXELS64 = 524288 px，960x540 = 518400 已贴顶，
 *   见 vimtu_canvas.h 的注释），所以**绝对不给每个 Tab 开第二块 surface**：
 *   所有 gui_window->canvas 都指向 &g_app.canvas，绘制时只画激活者，切换时整块重绘。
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
struct hlcache_handle;
struct rect;
/* ★ v0.13（下载）：gui_factory 要求的下载表（netsurf/download.h 的 struct gui_download_table）。
 * 只前向声明，表本体与四个回调全在 vimtu_download.c 里。 */
struct gui_download_table;

/* Tab 表的容量。为什么是 16 而不是"想开多少开多少"：Tab 表是定长数组（指针 8 B * 16 =
 * 128 B，比链表省一次 malloc 失败分支），而 Tab 栏按最小 80 px 平均分配（见 vimtu_shell.c），
 * 960 宽的画布在 16 个 Tab 时就已经画不下了 —— 那时 Tab 栏只画前 N 个并画省略号。 */
#define VIMTU_MAX_TABS 16

/* ★ v0.13 的二态焦点，v0.14 起**每窗口一份**（每个 Tab 自己记着"上一次焦点在谁身上"）。 */
enum vimtu_focus {
    VIMTU_FOCUS_ADDR = 0,            /* 地址栏吃键（URL 编辑） */
    VIMTU_FOCUS_PAGE = 1             /* 页面吃键（转给 browser_window_key_press） */
};

/* ==================================================================== 每窗口 */
struct gui_window {
    /* ---- 身份 ---- */
    struct browser_window *bw;           /* 核心侧浏览上下文（每窗口一份，见文件头） */
    struct vimtu_canvas *canvas;         /* 恒等于 &g_app.canvas：共用一块画布 */
    struct hlcache_handle *last_content; /* 上次看到的 content（render 打点去重用，每窗口） */
    bool primary;                        /* 绘制语义：恒等于 (gw == g_app.active) */
    bool suspended;                      /* 非激活：不收输入、不参与重绘 */
    bool dirty;                          /* ★ 挂起期间核心报过脏；切回时由它为真来触发一次重绘 */
    unsigned paints;                     /* 这扇窗被画过多少帧（自证"非激活一次都没画"） */

    int index;                           /* Tab 序号 0..g_app.count-1（从左到右） */

    /* ---- Tab 栏几何（vimtu_shell_layout() 算，命中测试读同一份）---- */
    int tab_x0, tab_x1;                  /* Tab 主体矩形（y 由 tabbar_y0/h 给出） */
    int close_x0, close_x1;              /* × 的矩形（Tab 右上角） */

    /* ---- 每窗口 Chrome 状态（v0.13 时都在 g_app 里）---- */
    char title[128];
    char url[512];                       /* 地址栏文本（本窗口的导航 URL） */
    char status[256];

    int scrollx;
    int scrolly;
    int extent_w;
    int extent_h;

    int caret_x;
    int caret_y;
    int caret_h;
    bool caret;

    int drag_status;                     /* core_window_drag_status */

    enum vimtu_focus focus;
    bool url_editing;                    /* 派生量：恒等于 (focus == VIMTU_FOCUS_ADDR) */
    bool url_fresh;                      /* 刚进地址栏：第一个字符把旧 URL 清掉 */
    bool addr_dirty;                     /* 用户真的动过地址栏的文字 */
    size_t addr_caret;                   /* 地址栏插入点下标（0..strlen(url)） */

    /* ---- 每窗口的 Chrome 真值（都来自本窗口的 browser_window）---- */
    bool can_back;
    bool can_forward;
    bool can_reload;
    bool throbber;                       /* 正在加载（↻ 画成高亮） */
    bool sb_drag;                        /* 正在拖竖直滚动条 */

    /* ★ v0.13（下载）：上一次看到的"活动下载数"，只用来给 `[BROWSER] content type=… download=1`
     * 这条打点去重 —— 内容被核心换成下载时 browser_window_get_content() 会变 NULL，而主循环
     * 每一轮都会走到那个分支，不去重就会刷屏（见 vimtu_main.c 的 check_render）。 */
    unsigned dl_seen;
};

/* ================================================================ 进程（单例） */
struct vimtu_app {
    struct vimtu_canvas canvas;          /* 唯一一块画布 */
    bool canvas_ok;

    struct gui_window *tabs[VIMTU_MAX_TABS];   /* 左 -> 右，tabs[0] 是最左边的 Tab */
    int count;
    struct gui_window *active;                 /* 唯一被绘制/被喂输入的那扇窗 */

    /* Tab 栏几何（vimtu_shell_layout() 每帧算一次；打点与命中测试读同一份） */
    int tabbar_x0;
    int tabbar_y0;
    int tabbar_w;
    int tabbar_h;
    int tab_new_x0;                      /* "+" 按钮 */
    int tab_new_y0;
    int tab_new_w;
    int tab_new_h;
    int tab_more_x0;                     /* "…" 省略标记（只画，不可点） */
    int tab_more_w;

    unsigned frame;                      /* 已绘制帧号 */
    bool need_paint;
    bool quit;
};

extern struct vimtu_app g_app;

/* ============================================== ★ v0.14：Tab 表访问器（table.c）
 * 为什么用访问器而不是 `g_app.bw` 那种字段：g_app 里已经没有"当前窗口的 bw"了，
 * 唯一真源是 active->bw。下面这三个是**只读**访问器，null 安全，给 main/shell 用。 */
struct gui_window *vimtu_active(void);
struct browser_window *vimtu_active_bw(void);
int vimtu_tab_index(const struct gui_window *gw);

/* Tab 动作（实现全在 vimtu_table.c：那里才拿得到 core 的 browser_window 与 window 表） */
void vimtu_tab_select(struct gui_window *gw);   /* 把画布/输入交给这扇窗（并打点） */
void vimtu_tab_new(const char *url);        /* 新建并激活一个标签页（url=NULL = 空白页） */
void vimtu_tab_close(struct gui_window *gw);
void vimtu_tab_reindex(void);               /* 重算 index + Tab 栏几何 */

/* 只打一条 `[BROWSER] focus addr|page reason=...`，**不改任何状态**
 * （Tab 切换时用它把"新激活者的既有焦点"再打一次；改状态仍然只有 vimtu_focus_set）。 */
void vimtu_focus_log(const struct gui_window *gw, const char *reason);

/* ---- vimtu_main.c ---- */
void vimtu_log(const char *fmt, ...);
/* ★ v0.13：**焦点迁移的唯一入口**（对 g_app.active 生效）。 */
void vimtu_focus_set(enum vimtu_focus f, const char *reason);

/* ---- vimtu_table.c ---- */
nserror vimtu_table_register(void);        /* 填 netsurf_table 并 netsurf_register() */
void vimtu_window_paint(void);             /* 重绘一帧（页面 + Chrome）并 flush */
void vimtu_window_mark_dirty(void);        /* 核心 invalidate -> 本帧结束前重画 */
/* ★ v0.14.2 M0-1：把 content 里的 title 拉到窗口装饰。
 *   core 的 content__set_title() 不发通知、browser_window 只在内容就绪时读一次，
 *   所以脚本改 document.title 后装饰栏永远不变 —— 只能由事件循环做"变了才推"。 */
void vimtu_window_sync_title(struct gui_window *gw);
int vimtu_schedule_run(void);              /* 跑一轮到期回调；返回距下一到期 ms（-1 = 无） */
unsigned vimtu_schedule_pending(void);     /* 诊断：还挂着的定时器个数 */
unsigned vimtu_schedule_runs(void);        /* 诊断：累计执行过的回调数 */
/* 诊断：URL 带 sched=1 才打 [SCHED] 记账（不加参数 = 一个字节都不打） */
void vimtu_sched_set_verbose(const char *url);
void vimtu_window_back(void);
void vimtu_window_forward(void);
void vimtu_window_reload(void);

/* ---- vimtu_download.c（★ v0.13：非 HTML 内容 -> 流式写 /home/vimtu/Downloads/）---- */
/* 交给 vimtu_table.c 填 table.download（gui_factory.c 的 verify 要求四个回调都在） */
struct gui_download_table *vimtu_get_download_table(void);
/* 正在写盘的下载数（0..VIMTU_DL_SLOTS=4），给外壳画 "DL … +N" 用 */
unsigned vimtu_dl_active(void);
/* 第 nth 个活动下载的 (文件名, 已收字节, 总字节)；total==0 表示服务器没给 Content-Length */
bool vimtu_dl_peek(int nth, const char **file, unsigned long long *got,
                   unsigned long long *total);

/* ---- vimtu_shell.c ---- */
void vimtu_shell_draw(struct vimtu_app *app);          /* Tab 栏 + 44px 的 Edge 风格工具条 */
bool vimtu_shell_click(struct vimtu_app *app, int x, int y);  /* true = 被 Chrome 吃掉 */
void vimtu_shell_motion(struct vimtu_app *app, int x, int y);
void vimtu_shell_layout(void);             /* 算 Tab 栏/每个 Tab 的矩形（只算，不画） */
void vimtu_shell_log_tabs(void);           /* `[BROWSER] tab bar ...` + 每个 `tab rect ...` */

/* ---- vimtu_table.c（滚动条几何的唯一真源）---- */
int vimtu_sb_scroll_from_mouse64(int extent_h, int mouse_y);
#endif /* VIMTU_APP_H */
