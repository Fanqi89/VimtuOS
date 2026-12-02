/* user/browser/vimtu_shell.c - Edge 风格的窗内 Chrome（Tab 栏 + 44 px 工具条）与按钮真值
 *
 * 为什么自己画 Chrome 而不是让合成器画：内核的 wl_surface 装饰只给"标题栏 + 三个窗口
 * 按钮"（那是窗口管理），浏览器自己的标签页/后退/前进/刷新/地址栏是**应用内容**，必须由
 * 客户端画在客户区里。
 *
 * ★ v0.14 的 Chrome 几何（**这段是关键，改之前先读 vimtu_canvas.h 的 25 行约束**）：
 *     客户内容从 y = VIMTU_CONTENT_Y = 25 起（上面 25 行归合成器，画了也不上屏）；
 *     [25, 47)  22 px  Tab 栏（v0.14 新增：原来这 44 px 全给工具条）
 *     [47, 69)  22 px  工具条：三个 44 px 宽的图标按钮 + 地址栏
 *     69 起      页面区（VIMTU_PAGE_Y 没变 —— 页面不动，所以 page rect / [PLOT] 坐标不变）
 *   为什么把地址栏那一行压到 22 px 而不是把 Tab 栏放到页面区上面：页面区的起点 69 是
 *   已冻结的口径（tests/browserkbd64_test.py 的 PLOT_PAGE_ORIGIN_Y=69），动它等于把
 *   键盘验收全推翻。工具栏的图标本来就是 ≤18 px 的几何图形，22 px 一行装得下。
 *
 * ★ Tab 栏的**几何只有一个真源**：vimtu_shell_layout()。绘制（vimtu_shell_draw）与命中
 *   测试（vimtu_shell_click）都调它，绝不各算一份 —— 否则"看到的位置"和"点的位置"会漂。
 *   每个 Tab 自己的矩形落在 gw->tab_x0/tab_x1（y 由 g_app.tabbar_y0/h 给出），
 *   "×" 的矩形落在 gw->close_x0/close_x1。启动/新建/关闭/切换时由 vimtu_shell_log_tabs()
 *   打成 `[BROWSER] tab bar ...` 与 `[BROWSER] tab rect ...`（验收按这两条算点击坐标，
 *   绝不盲点）。
 *
 * ★ 三个按钮"真值驱动"：颜色由**激活 Tab** 的 can_back / can_forward / can_reload 决定，
 *   而这三个值只在 refresh_chrome_state()（vimtu_table.c）里由
 *   browser_window_{back,forward,reload}_available() 刷新 —— 也就是说，能不能点、亮不亮，
 *   和 NetSurf 的历史状态是同一份真相，不是"点了以后再判断"。
 *
 * ★ 图标全部是几何图元画的，不是字模：字模只有 ASCII 32..126，"←"/"⟳"/"×"/"…" 都不在里面。
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "netsurf/plot_style.h"

#include "vimtu_app.h"
#include "vimtu_canvas.h"
#include "vimtu_font.h"

/* 配色：取 Edge 亮色主题的近似值（深色图标 + 浅灰底 + 白地址栏）
 * ★ v0.14 只新增两个 Tab 专用色（COL_TAB_BG_OFF / COL_TAB_TEXT_OFF），其余全部复用。 */
#define COL_CHROME_BG   0xF3F3F3u
#define COL_CHROME_LINE 0xD2D4D7u
#define COL_ICON_ON     0x202124u
#define COL_ICON_OFF    0xC3C6C9u
#define COL_ADDR_BG     0xFFFFFFu
#define COL_ADDR_EDGE   0xC7CACDu
#define COL_ADDR_TEXT   0x1B1B1Bu
#define COL_PAGE_BG     0xFFFFFFu
#define COL_TAB_BG_OFF  0xE4E6E9u      /* 非激活 Tab 的底色（比 Chrome 底略深一点） */
#define COL_TAB_TEXT_OFF 0x5F6368u     /* 非激活 Tab 的标题（比激活者浅） */
/* ★ v0.13（下载）：进度提示的两个颜色。文字用比 URL 更亮的蓝（一眼能和地址栏正文分开），
 * 进度条沿用 throbber 那条蓝（同一个语义：正在从网上取东西）。 */
#define COL_DL_TEXT     0x1A6FE0u
#define COL_DL_BAR      0x0F6CBDu

/* 三个按钮 + 右边"⋯"的几何（都是 44 宽的方形热区，高度 = 工具条那一行 22 px） */
#define BTN_W       44
#define BTN_BACK_X  0
#define BTN_FWD_X   BTN_W
#define BTN_REL_X   (BTN_W * 2)

/* ---- Tab 栏几何常量（唯一真源的原料）---- */
#define TABBAR_Y0      (VIMTU_CONTENT_Y)               /* 25 */
#define TABBAR_H       22                              /* [25, 47) */
#define TAB_ROW_Y0     (VIMTU_CONTENT_Y + TABBAR_H)    /* 47：按钮 + 地址栏这一行 */
#define TAB_PAD_X      4      /* 第一个 Tab 距离左边界 */
#define TAB_GAP        4      /* Tab 之间的空隙 */
#define TAB_MIN_W      80     /* 再挤也不小于 80 px（不然标题一个字都看不清） */
#define TAB_MAX_W      200    /* 再宽也不超过 200 px（一个 Tab 占半个窗口很难看） */
#define TAB_NEW_W      24     /* 右侧 "+" 按钮 */
#define TAB_MORE_W     24     /* 末尾 "…"（Tab 太多时） */
#define TAB_CLOSE_W    14     /* Tab 右上角的 "×" */
#define TAB_PAD_Y      2      /* Tab 在 Tab 栏里上下各留 2 px */

static int chrome_top(void)
{
    return VIMTU_CONTENT_Y;                      /* = 25：合成器标题栏下面 */
}

static int chrome_bottom(void)
{
    return VIMTU_CONTENT_Y + VIMTU_CHROME_H;     /* = 69 */
}

/* 地址栏矩形（★ v0.14：往下挪到 Tab 栏下面的那一行，高度 18 px） */
static void addr_rect(int *x0, int *y0, int *x1, int *y1)
{
    *x0 = BTN_W * 3 + 8;
    *y0 = TAB_ROW_Y0 + 2;
    *x1 = VIMTU_CANVAS_W - BTN_W - 8;
    *y1 = chrome_bottom() - 2;
}

/* ==================================================== ★ v0.14：Tab 栏几何（唯一真源） */
/* 算 g_app.tabbar_* / g_app.tab_new_* / g_app.tab_more_* 以及每个 gw 的 tab_x0/x1、
 * close_x0/x1。**只算不画**；绘制与命中测试都调它。
 *
 * 分配规则（写死在这里，别在别处再算一遍）：
 *   · "+" 固定在 Tab 栏右端（宽 24），Tab 区在它左边；
 *   · Tab 宽度 = 可用宽度 / 可见个数 - TAB_GAP，夹在 [TAB_MIN_W, TAB_MAX_W]；
 *   · 连 TAB_MIN_W 都放不下时**少画一个**（末尾留出 24 px 画 "…"），被省略的 Tab
 *     打点在 `[BROWSER] tab overflow shown=%d hidden=%d` 里（能在日志里看出来）。 */
void vimtu_shell_layout(void)
{
    int avail;
    int region_x1;
    int n_vis;
    int tab_w;
    int i;

    g_app.tabbar_x0 = 0;
    g_app.tabbar_y0 = TABBAR_Y0;
    g_app.tabbar_w = VIMTU_CANVAS_W;
    g_app.tabbar_h = TABBAR_H;

    g_app.tab_new_w = TAB_NEW_W;
    g_app.tab_new_h = TABBAR_H - 2 * TAB_PAD_Y;
    g_app.tab_new_x0 = VIMTU_CANVAS_W - TAB_PAD_X - g_app.tab_new_w;
    g_app.tab_new_y0 = TABBAR_Y0 + TAB_PAD_Y;

    region_x1 = g_app.tab_new_x0 - TAB_GAP;
    avail = region_x1 - TAB_PAD_X;
    g_app.tab_more_x0 = region_x1;
    g_app.tab_more_w = 0;

    if (g_app.count <= 0) {
        return;
    }

    n_vis = g_app.count;
    for (;;) {
        const int slot = avail / n_vis;
        const int w = slot - TAB_GAP;

        if (w >= TAB_MIN_W) {
            tab_w = (w > TAB_MAX_W) ? TAB_MAX_W : w;
            break;
        }
        if (n_vis <= 1) {
            tab_w = TAB_MIN_W;               /* 一个都没有 80 px 的空间：也照画（会压到 "+"，诚实） */
            break;
        }
        {
            int max_vis = (avail - TAB_MORE_W) / (TAB_MIN_W + TAB_GAP);

            if (max_vis < 1) {
                max_vis = 1;
            }
            if (max_vis >= n_vis) {
                max_vis = n_vis - 1;         /* 每一轮至少少一个，保证收敛 */
            }
            n_vis = max_vis;
        }
    }

    if (n_vis < g_app.count) {
        g_app.tab_more_x0 = TAB_PAD_X + n_vis * (tab_w + TAB_GAP);
        g_app.tab_more_w = TAB_MORE_W;
    }

    for (i = 0; i < g_app.count; i++) {
        struct gui_window *gw = g_app.tabs[i];

        if (i >= n_vis) {
            /* 被省略的 Tab：矩形置 -1，命中测试与绘制都跳过它（打点里看得见） */
            gw->tab_x0 = -1;
            gw->tab_x1 = -1;
            gw->close_x0 = -1;
            gw->close_x1 = -1;
            continue;
        }
        gw->tab_x0 = TAB_PAD_X + i * (tab_w + TAB_GAP);
        gw->tab_x1 = gw->tab_x0 + tab_w;
        gw->close_x1 = gw->tab_x1 - 4;
        gw->close_x0 = gw->close_x1 - TAB_CLOSE_W;
    }
}

/* 把 Tab 栏几何打进串口（**验收按它算点击坐标，不许盲点**）：
 *   [BROWSER] tab bar x0=.. y0=.. w=.. h=.. plus_x0=.. plus_y0=.. plus_w=.. plus_h=..
 *   [BROWSER] tab rect idx=.. x0=.. y0=.. w=.. h=.. close_x0=.. close_y0=.. close_w=.. close_h=..
 *   [BROWSER] tab overflow shown=.. hidden=..      （只有真的省略了才打）
 * 坐标都是**画布坐标**；本 surface 的事件坐标（se->sx/sy）与画布坐标同一口径
 * （见 vimtu_main.c handle_seat_event 的注释），所以点击可以直接用这些数。 */
void vimtu_shell_log_tabs(void)
{
    int i;
    int vis = 0;

    vimtu_shell_layout();
    vimtu_log("[BROWSER] tab bar x0=%d y0=%d w=%d h=%d plus_x0=%d plus_y0=%d plus_w=%d plus_h=%d\n",
              g_app.tabbar_x0, g_app.tabbar_y0, g_app.tabbar_w, g_app.tabbar_h,
              g_app.tab_new_x0, g_app.tab_new_y0, g_app.tab_new_w, g_app.tab_new_h);

    for (i = 0; i < g_app.count; i++) {
        const struct gui_window *gw = g_app.tabs[i];

        if (gw == NULL || gw->tab_x0 < 0) {
            continue;
        }
        vis++;
        vimtu_log("[BROWSER] tab rect idx=%d x0=%d y0=%d w=%d h=%d close_x0=%d close_y0=%d close_w=%d close_h=%d\n",
                  i, gw->tab_x0, TABBAR_Y0 + TAB_PAD_Y, gw->tab_x1 - gw->tab_x0,
                  TABBAR_H - 2 * TAB_PAD_Y,
                  gw->close_x0, TABBAR_Y0 + 2 * TAB_PAD_Y,
                  gw->close_x1 - gw->close_x0, TABBAR_H - 4 * TAB_PAD_Y);
    }
    if (vis < g_app.count) {
        /* ★ 表里明明有更多 Tab，但 Tab 栏只画了前 vis 个 —— 这条就是"被省略"的证据 */
        vimtu_log("[BROWSER] tab overflow shown=%d hidden=%d\n", vis, g_app.count - vis);
    }
}

/* ---- 图标 ---- */

static void icon_back(struct vimtu_canvas *c, int cx, int cy, uint32_t col, bool on)
{
    int th = on ? 2 : 1;
    int i;

    /* 箭头：一条横杠 + 两条斜线（拼成 "<"） */
    vimtu_canvas_fill(c, cx - 6, cy - th / 2, 11, th, col);
    for (i = 0; i < 6; i++) {
        vimtu_canvas_fill(c, cx - 6 + i, cy - i - th / 2, th, th, col);
        vimtu_canvas_fill(c, cx - 6 + i, cy + i - th / 2, th, th, col);
    }
}

static void icon_forward(struct vimtu_canvas *c, int cx, int cy, uint32_t col, bool on)
{
    int th = on ? 2 : 1;
    int i;

    vimtu_canvas_fill(c, cx - 5, cy - th / 2, 11, th, col);
    for (i = 0; i < 6; i++) {
        vimtu_canvas_fill(c, cx + 5 - i, cy - i - th / 2, th, th, col);
        vimtu_canvas_fill(c, cx + 5 - i, cy + i - th / 2, th, th, col);
    }
}

/* 刷新 = 一个带缺口的圆环 + 一个箭头三角。用 12 段折线描出来（不追求光滑） */
static void icon_reload(struct vimtu_canvas *c, int cx, int cy, uint32_t col, bool on)
{
    static const int dx[12] = { 7, 6, 5, 3, 0, -3, -5, -6, -7, -6, -5, -3 };
    static const int dy[12] = { 0, 4, 6, 7, 8, 7, 6, 4, 0, -4, -6, -7 };
    int i;

    (void)on;
    for (i = 0; i < 12; i++) {
        vimtu_canvas_fill(c, cx + dx[i], cy + dy[i], 2, 2, col);       /* 下半环 */
        if (i > 2 && i < 11) {
            vimtu_canvas_fill(c, cx + dx[i], cy - dy[i], 2, 2, col);   /* 上半环（留缺口） */
        }
    }
    /* 缺口处的箭头 */
    vimtu_canvas_fill(c, cx + 4, cy - 9, 2, 6, col);
    vimtu_canvas_fill(c, cx + 6, cy - 8, 2, 4, col);
    vimtu_canvas_fill(c, cx + 8, cy - 6, 2, 2, col);
}

/* "⋯"：三个点 */
static void icon_more(struct vimtu_canvas *c, int cx, int cy, uint32_t col)
{
    int i;

    for (i = -1; i <= 1; i++) {
        vimtu_canvas_fill(c, cx + i * 7 - 1, cy - 1, 3, 3, col);
    }
}

/* "×"：两条斜线（Tab 的关闭按钮） */
static void icon_close(struct vimtu_canvas *c, int x0, int y0, int x1, int y1, uint32_t col)
{
    const int w = x1 - x0;
    const int h = y1 - y0;
    int n = (w < h) ? w : h;
    int i;

    if (n <= 0) {
        return;
    }
    for (i = 0; i < n; i++) {
        vimtu_canvas_fill(c, x0 + i, y0 + i, 1, 1, col);
        vimtu_canvas_fill(c, x1 - 1 - i, y0 + i, 1, 1, col);
    }
}

/* "＋"：一横一竖 */
static void icon_plus(struct vimtu_canvas *c, int cx, int cy, uint32_t col)
{
    vimtu_canvas_fill(c, cx - 5, cy - 1, 11, 2, col);
    vimtu_canvas_fill(c, cx - 1, cy - 5, 2, 11, col);
}

/* 圆角矩形填充：用两次 fill 挖掉四个角（半径 2 px）。
 * 为什么不新写一条圆角光栅化：本前端的 Tab 只有 22x18，2 px 的倒角已经看得出来，
 * 而 vimtu_canvas 只暴露 fill/frame 这两个原语（越界写像素是绝对不允许的）。 */
static void fill_round(struct vimtu_canvas *c, int x, int y, int w, int h, uint32_t col)
{
    if (w <= 4 || h <= 4) {
        vimtu_canvas_fill(c, x, y, w, h, col);
        return;
    }
    vimtu_canvas_fill(c, x + 2, y, w - 4, h, col);
    vimtu_canvas_fill(c, x, y + 2, w, h - 4, col);
}

/* ★ v0.13：一段 UTF-8 文本画出来有多宽（**前缀宽度**，给地址栏光标定位用）。 */
static int text_prefix_w(const struct plot_font_style *fstyle, const char *txt, size_t len)
{
    int w = 0;
    size_t off = 0;

    if (txt == NULL || len == 0) {
        return 0;
    }
    while (off < len) {
        uint32_t ucs4 = 0;
        size_t nxt = vimtu_font_utf8_next(txt, len, off, &ucs4);

        if (nxt <= off) {
            break;                          /* 兜底：任何情况下都不许原地打转 */
        }
        w += vimtu_font_advance_cp(fstyle, ucs4);
        off = nxt;
    }
    return w;
}

/* Tab 上显示什么：标题 -> URL 主机名 -> "新标签页"。
 * 为什么不显示整条 URL：Tab 只有 80..200 px，整条 URL 永远只能看到 "http://"，没信息量。 */
static void tab_label(const struct gui_window *gw, char *out, size_t cap)
{
    const char *p;
    size_t n;

    if (out == NULL || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (gw == NULL) {
        return;
    }
    if (gw->title[0] != '\0') {
        strncpy(out, gw->title, cap - 1);
        out[cap - 1] = '\0';
        return;
    }
    if (gw->url[0] != '\0') {
        p = strstr(gw->url, "://");
        p = (p != NULL) ? (p + 3) : gw->url;
        n = strcspn(p, "/:?#");
        if (n > 0) {
            if (n > cap - 1) {
                n = cap - 1;
            }
            memcpy(out, p, n);
            out[n] = '\0';
            return;
        }
    }
    strncpy(out, "新标签页", cap - 1);
    out[cap - 1] = '\0';
}

/* ---- Tab 栏绘制 ---- */
static void draw_tabbar(struct vimtu_canvas *c, struct vimtu_app *app)
{
    struct plot_font_style fstyle;
    unsigned i;

    /* Tab 栏底色（整条 Chrome 已经刷过 COL_CHROME_BG，这里只画 1 px 分隔线） */
    vimtu_canvas_clip(c, app->tabbar_x0, app->tabbar_y0, VIMTU_CANVAS_W, TAB_ROW_Y0);
    vimtu_canvas_fill(c, 0, TAB_ROW_Y0 - 1, VIMTU_CANVAS_W, 1, COL_CHROME_LINE);

    fstyle.families = NULL;
    fstyle.family = PLOT_FONT_FAMILY_SANS_SERIF;
    fstyle.size = plot_style_int_to_fixed(11);
    fstyle.weight = 400;
    fstyle.flags = FONTF_NONE;
    fstyle.background = COL_ADDR_BG;
    fstyle.foreground = COL_ADDR_TEXT;

    for (i = 0; i < (unsigned)app->count; i++) {
        struct gui_window *gw = app->tabs[i];
        const bool active = (gw == app->active);
        const int x = gw->tab_x0;
        const int w = gw->tab_x1 - gw->tab_x0;
        const int y = app->tabbar_y0 + TAB_PAD_Y;
        const int h = app->tabbar_h - 2 * TAB_PAD_Y;
        char label[128];
        int baseline;
        int room;
        int perchar;
        size_t len;
        size_t maxchars;

        if (gw->tab_x0 < 0 || w <= 0) {
            continue;                       /* 被省略的 Tab（tab overflow 已打点） */
        }
        /* 圆角底 +（激活者）强调边框 */
        fill_round(c, x, y, w, h, active ? COL_ADDR_BG : COL_TAB_BG_OFF);
        if (active) {
            vimtu_canvas_frame(c, x, y, w, h, 1, COL_ICON_ON);
        } else {
            vimtu_canvas_frame(c, x, y, w, h, 1, COL_CHROME_LINE);
        }

        /* 标题（放不下就裁在 Tab 内，不滚动） */
        tab_label(gw, label, sizeof(label));
        baseline = y + h / 2 + VIMTU_FONT_BASELINE / 2;
        room = w - 14 - TAB_CLOSE_W;
        if (room < 8) {
            room = 8;
        }
        perchar = vimtu_font_advance(&fstyle);
        if (perchar < 1) {
            perchar = VIMTU_FONT_ADV;
        }
        len = strlen(label);
        maxchars = (size_t)(room / perchar);
        if (len > maxchars) {
            len = maxchars;
        }
        fstyle.foreground = active ? COL_ADDR_TEXT : COL_TAB_TEXT_OFF;
        fstyle.background = active ? COL_ADDR_BG : COL_TAB_BG_OFF;
        vimtu_canvas_clip(c, x + 6, y, x + w - 6 - TAB_CLOSE_W, y + h);
        vimtu_canvas_text(c, &fstyle, x + 6, baseline, label, len);

        /* "×"（关闭）：只画在最右，命中矩形与绘制用同一份几何（layout 算的） */
        vimtu_canvas_clip(c, gw->close_x0, y, gw->close_x1, y + h);
        icon_close(c, gw->close_x0 + 3, y + 4, gw->close_x1 - 3, y + h - 4,
                   active ? COL_ICON_ON : COL_TAB_TEXT_OFF);
    }

    /* 省略号：Tab 太多时在末尾画 "…"（不可点；真实个数见 tab overflow 打点） */
    if (app->tab_more_w > 0) {
        vimtu_canvas_clip(c, app->tab_more_x0, app->tabbar_y0,
                          app->tab_more_x0 + app->tab_more_w, TAB_ROW_Y0);
        icon_more(c, app->tab_more_x0 + app->tab_more_w / 2,
                  app->tabbar_y0 + app->tabbar_h / 2, COL_TAB_TEXT_OFF);
    }

    /* "+" 新建标签页 */
    vimtu_canvas_clip(c, app->tab_new_x0, app->tab_new_y0,
                      app->tab_new_x0 + app->tab_new_w, app->tab_new_y0 + app->tab_new_h);
    fill_round(c, app->tab_new_x0, app->tab_new_y0, app->tab_new_w, app->tab_new_h,
               COL_CHROME_BG);
    vimtu_canvas_frame(c, app->tab_new_x0, app->tab_new_y0, app->tab_new_w, app->tab_new_h,
                       1, COL_CHROME_LINE);
    icon_plus(c, app->tab_new_x0 + app->tab_new_w / 2,
              app->tab_new_y0 + app->tab_new_h / 2, COL_ICON_ON);

    /* 恢复整条 Chrome 的裁剪 */
    vimtu_canvas_clip(c, 0, chrome_top(), VIMTU_CANVAS_W, chrome_bottom());
}

/* ============================================ ★ v0.13（下载）：极简进度提示
 *
 * 契约（docs/browser_download_v013.md §5）：地址栏**右端**显示一行
 *   "DL <file> 12%"      —— 服务器给了 Content-Length 时（百分比 = got*100/total）
 *   "DL <file> 128K"     —— 没给（total == 0，只报已收字节，绝不假装知道百分比）
 *   "DL <file> 12% +2"   —— 同时还有 2 个下载在跑（只详细显示 1 个，其余按数量排队）
 * 没有任何下载时返回 0，调用方连位置都不留（地址栏宽度一秒都不浪费）。
 *
 * 为什么只画 1 个：Chrome 只有 22 px 高的一行，画两个就必然把 URL 挤没；
 * 而"还有几个在跑"这件事用 +N 就够（真需要详情请开下载面板 —— 本版没有）。
 * 判据来源全部是 vimtu_download.c 的槽表（真值），不是本地估算。 */
static size_t dl_label(char *buf, size_t cap)
{
    const char *file = NULL;
    unsigned long long got = 0;
    unsigned long long total = 0;
    const unsigned active = vimtu_dl_active();
    char name[24];
    size_t nlen;
    int n;

    if (buf == NULL || cap < 16) {
        return 0;
    }
    buf[0] = '\0';
    if (active == 0 || !vimtu_dl_peek(0, &file, &got, &total) || file == NULL) {
        return 0;
    }

    /* 文件名最多 18 字节（超出加 "…" 的替代：这里直接截断 + "~"，因为字模只有 ASCII） */
    nlen = strlen(file);
    if (nlen > sizeof(name) - 2) {
        nlen = sizeof(name) - 2;
    }
    memcpy(name, file, nlen);
    if (nlen > 0 && nlen < strlen(file)) {
        name[nlen - 1] = '~';
    }
    name[nlen] = '\0';

    if (total > 0ull) {
        unsigned long long pct = (got * 100ull) / total;

        if (pct > 100ull) {
            pct = 100ull;           /* total 是"预算"，超收也不能显示 >100% */
        }
        n = snprintf(buf, cap, "DL %s %llu%%", name, pct);
    } else {
        n = snprintf(buf, cap, "DL %s %lluK", name, got / 1024ull);
    }
    if (n < 0 || (size_t)n >= cap) {
        buf[0] = '\0';
        return 0;
    }
    if (active > 1) {
        const int k = snprintf(buf + n, cap - (size_t)n, " +%u", active - 1u);

        if (k > 0 && (size_t)(n + k) < cap) {
            n += k;
        }
    }
    return (size_t)n;
}

/* ---- 工具条绘制 ---- */

void vimtu_shell_draw(struct vimtu_app *app)
{
    struct vimtu_canvas *c;
    struct plot_font_style fstyle;
    struct gui_window *gw;
    int ax0, ay0, ax1, ay1;
    int cy;

    if (app == NULL || !app->canvas_ok) {
        return;
    }
    c = &app->canvas;
    gw = app->active;

    /* 每帧先把 Tab 栏几何算一遍：绘制与命中测试共用这份（count 变了就自动跟上） */
    vimtu_shell_layout();

    /* 整条 Chrome 只允许画在 [25, 69) 这段里 */
    vimtu_canvas_clip(c, 0, chrome_top(), VIMTU_CANVAS_W, chrome_bottom());

    /* 背景 + 底边 1px 分隔线 */
    vimtu_canvas_fill(c, 0, chrome_top(), VIMTU_CANVAS_W, VIMTU_CHROME_H, COL_CHROME_BG);
    vimtu_canvas_fill(c, 0, chrome_bottom() - 1, VIMTU_CANVAS_W, 1, COL_CHROME_LINE);

    /* ① Tab 栏（[25, 47)） */
    draw_tabbar(c, app);

    /* ② 工具条那一行（[47, 69)）：三个按钮 + 地址栏 + "⋯" */
    cy = TAB_ROW_Y0 + (chrome_bottom() - TAB_ROW_Y0) / 2;
    icon_back(c, BTN_BACK_X + BTN_W / 2, cy,
              (gw != NULL && gw->can_back) ? COL_ICON_ON : COL_ICON_OFF,
              (gw != NULL && gw->can_back));
    icon_forward(c, BTN_FWD_X + BTN_W / 2, cy,
                 (gw != NULL && gw->can_forward) ? COL_ICON_ON : COL_ICON_OFF,
                 (gw != NULL && gw->can_forward));
    icon_reload(c, BTN_REL_X + BTN_W / 2, cy,
                (gw != NULL && (gw->can_reload || gw->throbber)) ? COL_ICON_ON : COL_ICON_OFF,
                (gw != NULL && gw->can_reload));

    /* 地址栏：白底 + 1px 边 + 当前 URL 文字（放不下就裁在框内，不滚动）*/
    addr_rect(&ax0, &ay0, &ax1, &ay1);
    vimtu_canvas_fill(c, ax0, ay0, ax1 - ax0, ay1 - ay0, COL_ADDR_BG);
    vimtu_canvas_frame(c, ax0, ay0, ax1 - ax0, ay1 - ay0, 1, COL_ADDR_EDGE);

    fstyle.families = NULL;
    fstyle.family = PLOT_FONT_FAMILY_SANS_SERIF;
    /* 12.8pt -> 16px 字模（与页面正文同一把尺子） */
    fstyle.size = plot_style_int_to_fixed(13);
    fstyle.weight = 400;
    fstyle.flags = FONTF_NONE;
    fstyle.background = COL_ADDR_BG;
    fstyle.foreground = COL_ADDR_TEXT;

    {
        const char *txt = (gw != NULL && gw->url[0] != '\0') ? gw->url : "about:blank";
        size_t len = strlen(txt);
        size_t maxchars;
        size_t caret = (gw != NULL) ? gw->addr_caret : 0;
        int baseline = ay0 + (ay1 - ay0) / 2 + VIMTU_FONT_BASELINE / 2;
        int room = (ax1 - ax0) - 12;
        int perchar = vimtu_font_advance(&fstyle);
        char dltxt[64];
        size_t dllen;
        int dlw = 0;

        if (perchar < 1) {
            perchar = VIMTU_FONT_ADV;
        }

        /* ★ v0.13（下载）：**先量后画** —— 地址栏右端要留给 "DL <file> 12%"，
         * 所以 URL 的可用宽度必须先扣掉它，否则长 URL 会和进度提示重叠。
         * 进度串自己占掉半个地址栏时整条不画（宁可没有进度提示，也不能把 URL 挤没）。 */
        dllen = dl_label(dltxt, sizeof(dltxt));
        if (dllen > 0) {
            dlw = (int)dllen * perchar + 10;
            if (dlw > (ax1 - ax0) / 2) {
                dlw = 0;
                dllen = 0;
            }
        }
        room -= dlw;
        maxchars = (size_t)(room / perchar);
        if (len > maxchars) {
            len = maxchars;                     /* 右侧截断：地址栏不做横向滚动 */
        }
        vimtu_canvas_text(c, &fstyle, ax0 + 6, baseline, txt, len);

        /* ★ v0.13：地址栏的**光标竖线**，位置按插入点 addr_caret 算（见 text_prefix_w）。
         * ★ v0.14：光标只画**激活 Tab** 的那一个（每窗口一份 addr_caret）。 */
        if (gw != NULL && gw->focus == VIMTU_FOCUS_ADDR) {
            int cx;

            if (caret > strlen(txt)) {
                caret = strlen(txt);
            }
            if (caret > len) {
                caret = len;
            }
            cx = ax0 + 6 + text_prefix_w(&fstyle, txt, caret);
            if (cx > ax1 - 2) {
                cx = ax1 - 2;
            }
            if (cx < ax0 + 6) {
                cx = ax0 + 6;
            }
            vimtu_canvas_fill(c, cx, ay0 + 3, 1, (ay1 - ay0) - 6, COL_ADDR_TEXT);
        }

        /* ★ v0.13（下载）：右对齐的进度提示（内容全部来自 vimtu_dl_peek 的真值） */
        if (dlw > 0 && dllen > 0) {
            fstyle.foreground = COL_DL_TEXT;
            vimtu_canvas_text(c, &fstyle, ax1 - 6 - (int)dllen * perchar, baseline,
                              dltxt, dllen);
            fstyle.foreground = COL_ADDR_TEXT;
        }
    }

    /* 右边"⋯" */
    icon_more(c, VIMTU_CANVAS_W - BTN_W / 2, cy, COL_ICON_ON);

    /* 加载中：在地址栏底部画一条进度条（没有真进度，就画一段固定长度，
     * 但只在 throbber 为真时出现 —— 这仍然是"真值驱动"） */
    if (gw != NULL && gw->throbber) {
        int w = (ax1 - ax0) / 3;
        vimtu_canvas_fill(c, ax0 + 1, ay1 - 2, w, 1, 0x0F6CBDu);
    }

    /* ★ v0.13（下载）：地址栏底部那 1 px 改成**真比例**的下载进度条（有 total 才算比例）。
     * 放在 throbber 之后画：下载期间它盖住那条"固定 1/3"的假进度，语义更准。 */
    {
        const char *dlf = NULL;
        unsigned long long dlgot = 0ull;
        unsigned long long dltotal = 0ull;

        if (vimtu_dl_peek(0, &dlf, &dlgot, &dltotal) && dltotal > 0ull) {
            const int full = (ax1 - ax0) - 2;
            int w = (int)((dlgot * (unsigned long long)full) / dltotal);

            if (w < 1) {
                w = 1;                          /* 刚开始也要看得见有人在干活 */
            }
            if (w > full) {
                w = full;
            }
            vimtu_canvas_fill(c, ax0 + 1, ay1 - 2, w, 1, COL_DL_BAR);
        }
    }

    /* 恢复成整面裁剪，别把后面的绘制卡在这条 44 行的带子里 */
    vimtu_canvas_clip(c, 0, 0, c->w, c->h);

    (void)COL_PAGE_BG;
}

/* ---- 命中测试 + 动作 ---- */

bool vimtu_shell_click(struct vimtu_app *app, int x, int y)
{
    int i;

    if (app == NULL) {
        return false;
    }
    /* 只有 Chrome 那一段归外壳；下面交给页面 */
    if (y < chrome_top() || y >= chrome_bottom()) {
        return false;
    }

    /* 命中测试用**同一份**几何（绘制也调它）*/
    vimtu_shell_layout();

    /* ================= ① Tab 栏（[25, 47)）================= */
    if (y < TAB_ROW_Y0) {
        /* "+" 新建标签页 */
        if (x >= app->tab_new_x0 && x < app->tab_new_x0 + app->tab_new_w &&
            y >= app->tab_new_y0 && y < app->tab_new_y0 + app->tab_new_h) {
            vimtu_log("[BROWSER] chrome tab-new click x=%d y=%d n=%d\n", x, y, app->count);
            vimtu_tab_new(NULL);
            return true;
        }
        for (i = 0; i < app->count; i++) {
            struct gui_window *gw = app->tabs[i];

            if (gw == NULL || gw->tab_x0 < 0) {
                continue;                   /* 被省略的 Tab：点不到（tab overflow 打点看得见） */
            }
            if (x < gw->tab_x0 || x >= gw->tab_x1) {
                continue;
            }
            /* "×" 先判：它压在 Tab 右上角，命中就是关闭 */
            if (x >= gw->close_x0 && x < gw->close_x1) {
                vimtu_log("[BROWSER] chrome tab-close click idx=%d x=%d y=%d\n", i, x, y);
                vimtu_tab_close(gw);        /* 之后 gw 可能已被 free：立刻返回，绝不再碰它 */
                return true;
            }
            if (gw != app->active) {
                vimtu_log("[BROWSER] chrome tab-switch click idx=%d x=%d y=%d\n", i, x, y);
                vimtu_tab_select(gw);       /* 切换只改 active + need_paint，重绘一次 */
            }
            return true;                    /* 点激活 Tab 的主体：吃掉，但什么都不做 */
        }
        vimtu_log("[BROWSER] chrome tabbar click x=%d y=%d no-hit\n", x, y);
        return true;
    }

    /* ================= ② 工具条那一行（[47, 69)）================= */
    if (x >= BTN_BACK_X && x < BTN_BACK_X + BTN_W) {
        vimtu_log("[BROWSER] chrome back can=%d\n",
                  (app->active != NULL && app->active->can_back) ? 1 : 0);
        vimtu_window_back();
        return true;
    }
    if (x >= BTN_FWD_X && x < BTN_FWD_X + BTN_W) {
        vimtu_log("[BROWSER] chrome forward can=%d\n",
                  (app->active != NULL && app->active->can_forward) ? 1 : 0);
        vimtu_window_forward();
        return true;
    }
    if (x >= BTN_REL_X && x < BTN_REL_X + BTN_W) {
        vimtu_log("[BROWSER] chrome reload\n");
        vimtu_window_reload();
        return true;
    }
    if (x >= VIMTU_CANVAS_W - BTN_W) {
        /* "⋯"：菜单没有做（不是漏了，是没排进这一刀） */
        vimtu_log("[BROWSER] chrome menu UNVERIFIED\n");
        return true;
    }

    /* 地址栏：★ v0.13 命中就把焦点交给地址栏（焦点迁移的唯一入口是 vimtu_focus_set） */
    {
        int ax0, ay0, ax1, ay1;

        addr_rect(&ax0, &ay0, &ax1, &ay1);
        if (x >= ax0 && x < ax1 && y >= ay0 && y < ay1) {
            /* 原来这里直接写 url_editing = true / url_fresh = true；
             * 现在 url_editing 是派生量，只能由 vimtu_focus_set() 改。 */
            vimtu_focus_set(VIMTU_FOCUS_ADDR, "click-addr");
            vimtu_log("[BROWSER] address edit start\n");
            return true;
        }
    }
    return true;                      /* Chrome 上的其它位置：吃掉，别透给页面 */
}

void vimtu_shell_motion(struct vimtu_app *app, int x, int y)
{
    /* 悬停高亮没做（需要重绘整条 Chrome，收益低）。留一个明确的空实现，
     * 而不是让事件循环里出现"这个分支没人管"的空白。 */
    (void)app;
    (void)x;
    (void)y;
}
