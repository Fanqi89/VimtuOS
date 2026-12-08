/* st_ui.c - ★ v0.14.0：商店的全部绘制（顶栏 / 侧栏 / 卡片网格 / 状态栏 / 详情 / 日志）
 *
 * 纯 CPU 渲染（直接写 shm 画布），没有 GPU 后端、没有控件库 —— 只有 st_draw.c 的
 * 矩形/圆角/文字原语。这一层是**唯一**知道"界面长什么样"的地方：
 *
 *   ┌──────────────────────────────────────────────────────────────────┐
 *   │ 顶栏 52px：[搜索框                              ] [日志] [刷新索引] │
 *   ├───────────┬──────────────────────────────────────────────────────┤
 *   │ 侧栏 176px │ 列表区 724×478：Win10 风格卡片网格 3 列 × 3 行         │
 *   │ 全部/已装/ │   ┌────────┐┌────────┐┌────────┐                    │
 *   │ 可升级     │   │216×112 ││        ││        │  card=216x112 gap=12│
 *   │ native ───│   └────────┘└────────┘└────────┘                    │
 *   │ linux     │   （ST_PAD=12 内边距 + row_h=124 行距；公式见 st.h）    │
 *   ├───────────┴──────────────────────────────────────────────────────┤
 *   │ 状态栏 30px：仓库 N 个包 · 已装 x · 已加载 y · 源 z     进度条 [45%] │
 *   └──────────────────────────────────────────────────────────────────┘
 *
 * **局部重绘的硬事实**（验收判据，v0.14.0 收窄之后）：
 *   * 滚动 → 自家 shm 里 memmove 条带 + **只重画新露出的那一条带**（高 = dy = row_h = 124）；
 *   * 悬停 → 只重画旧卡片矩形 + 新卡片矩形（216×112 各一个）；
 *   * 选中 → 同上；
 *   * 追加一页 → 只重画**新增行矩形**；
 *   * 进度变化 → 只重画状态栏（高 30）；
 *   * 详情/日志面板 → 列表区整块（478 < 560，仍不是整窗）；
 *   * full=1 只出现在**首屏**、**强制刷新**（st_action_reload 里那一次 st_dirty_add(0,0,cv.w,cv.h)）
 *     与**列数变化的那一次 resize**（§B8 明文允许的整窗 damage；见 st_action_resize）。
 *   ★ v0.14.1：这里所有几何量都是运行时派生的（ST_LIST_W(a)/ST_LIST_H(a)/ST_DET_*(a)/…），
 *     面板"高度 < 窗口高"的局部重绘判据仍然成立（list_h = win_h - 82）。
 *   st_flush() 交出去的 damage 就是这个 bbox，合成器按它 blit —— 不是"重画全窗再裁"。
 */
#include "st.h"
#include <stdarg.h>
#include <unistd.h>

/* ==================== st_fmt（本 libc 没有 snprintf）==================== */
static int put_uint(char* out, int cap, unsigned v, int base, int upper) {
    char t[16];
    const char* dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int k = 0, o = 0;
    if (v == 0) t[k++] = '0';
    while (v) { t[k++] = dig[v % (unsigned)base]; v /= (unsigned)base; }
    while (k > 0 && o < cap - 1) out[o++] = t[--k];
    return o;
}

int st_fmt(char* out, int cap, const char* fmt, ...) {
    va_list ap;
    int o = 0;
    if (!out || cap <= 0) return 0;
    va_start(ap, fmt);
    for (const char* p = fmt; p && *p && o < cap - 1; p++) {
        if (*p != '%') { out[o++] = *p; continue; }
        p++;
        if (!*p) break;
        if (*p == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "-";
            while (*s && o < cap - 1) out[o++] = *s++;
        } else if (*p == 'd') {
            int v = va_arg(ap, int);
            if (v < 0) { if (o < cap - 1) out[o++] = '-'; v = -v; }
            o += put_uint(out + o, cap - o, (unsigned)v, 10, 0);
        } else if (*p == 'u') {
            o += put_uint(out + o, cap - o, va_arg(ap, unsigned), 10, 0);
        } else if (*p == 'x') {
            o += put_uint(out + o, cap - o, va_arg(ap, unsigned), 16, 0);
        } else if (*p == 'X') {
            o += put_uint(out + o, cap - o, va_arg(ap, unsigned), 16, 1);
        } else if (*p == 'c') {
            out[o++] = (char)va_arg(ap, int);
        } else if (*p == '%') {
            out[o++] = '%';
        } else {
            if (o < cap - 1) out[o++] = '%';
            if (o < cap - 1) out[o++] = *p;
        }
    }
    out[(o < cap) ? o : (cap - 1)] = 0;
    va_end(ap);
    return o;
}

/* ==================== 日志（环形，最近 ST_LOG_MAX 行）==================== */
void st_log(struct StApp* a, const char* s) {
    if (!a || !s) return;
    const int slot = a->logn % ST_LOG_MAX;
    int i = 0;
    char* d = a->log[slot];
    while (s[i] && i < ST_LOG_LINE - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
    if (a->logn < 1 << 20) a->logn++;
}

/* 带参数的日志（日志面板与串口各一份：串口给验收脚本，面板给人看） */
void st_logf(struct StApp* a, const char* fmt, ...) {
    char b[ST_LOG_LINE];
    va_list ap;
    va_start(ap, fmt);
    int o = 0;
    for (const char* p = fmt; p && *p && o < (int)sizeof(b) - 1; p++) {
        if (*p != '%') { b[o++] = *p; continue; }
        p++;
        if (!*p) break;
        if (*p == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "-";
            while (*s && o < (int)sizeof(b) - 1) b[o++] = *s++;
        } else if (*p == 'd') {
            const int v = va_arg(ap, int);
            o += put_uint(b + o, (int)sizeof(b) - o, (unsigned)(v < 0 ? -v : v), 10, 0);
        } else if (*p == 'c') {
            b[o++] = (char)va_arg(ap, int);
        } else if (*p == '%') {
            b[o++] = '%';
        }
    }
    b[o] = 0;
    va_end(ap);
    st_log(a, b);
}

void st_log_dump(struct StApp* a) {
    const int n = (a->logn < ST_LOG_MAX) ? a->logn : ST_LOG_MAX;
    const char* last = n ? a->log[(a->logn - 1) % ST_LOG_MAX] : "";
    printf("[STORE] log lines=%d last=\"%s\"\n", n, last);
}

/* ==================== 小组件 ==================== */
static uint32_t icon_col(const char* nm, int idx) {
    static const uint32_t C[6] = {
        0xFF3A6FD8u, 0xFF8A4BD8u, 0xFF2E9E6Bu, 0xFFD88A3Au, 0xFFC83A5Bu, 0xFF3AB0C8u
    };
    unsigned h = 0;
    for (int i = 0; nm && nm[i]; i++) h = h * 131u + (unsigned char)nm[i];
    /* ★ 加上卡片序号：三个包名字哈希撞到同一个色是常有的事（实测 greet-app/libcore/libgreet
     *   撞成一个颜色，整屏色块一模一样），混入序号后同屏至少不会重样。 */
    return C[(h + (unsigned)idx * 2u) % 6u];
}

static char letter_of(const char* nm, int cap) {
    if (!nm || !nm[0] || cap <= 0) return '#';
    char c = nm[0];
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '#';
    return c;
}

/* 尺寸文本（索引里没有就如实画 "—"，不编一个 0 B 出来） */
static void size_text(char* out, int cap, uint32_t size) {
    if (!size) { (void)st_fmt(out, cap, "—"); return; }
    const unsigned long kb10 = ((unsigned long)size * 10UL + 512UL) / 1024UL;
    if (kb10 < 10240UL) {
        (void)st_fmt(out, cap, "%u.%u KB", (unsigned)(kb10 / 10UL), (unsigned)(kb10 % 10UL));
    } else {
        const unsigned long mb10 = ((unsigned long)size * 10UL + 512UL * 1024UL) / (1024UL * 1024UL);
        (void)st_fmt(out, cap, "%u.%u MB", (unsigned)(mb10 / 10UL), (unsigned)(mb10 % 10UL));
    }
}

/* 按宽度折行绘制（最多 maxlines 行）；返回实际画出的行数 */
static int draw_wrapped(struct StApp* a, int x, int y, int w, const char* s, int px,
                        uint32_t color, int maxlines) {
    if (!a->font || !s || !s[0]) return 0;
    int line = 0, o = 0, acc = 0;
    char buf[VPIDX_SUM + 8];
    const char* p = s;
    while (*p && line < maxlines) {
        int adv = 1;
        const uint32_t cp = (uint32_t)font64_utf8_decode(p, &adv);
        if (!cp || adv <= 0) break;
        const int cw = font64_advance(a->font, cp, px);
        if (acc + cw > w) {
            buf[o] = 0;
            st_text(a, x, y + line * (px + 4), buf, px, color);
            line++;
            o = 0; acc = 0;
            if (line >= maxlines) break;
            continue;
        }
        if (o + adv < (int)sizeof(buf)) { for (int i = 0; i < adv; i++) buf[o++] = p[i]; }
        acc += cw;
        p += adv;
    }
    if (o > 0 && line < maxlines) {
        buf[o] = 0;
        st_text(a, x, y + line * (px + 4), buf, px, color);
        line++;
    }
    return line;
}

/* ==================== 顶栏 ==================== */
void st_paint_top(struct StApp* a) {
    const int ww = ST_WIN_W(a);                    /* ★ 运行时窗口宽（原 ST_W=900） */
    st_vgrad(a, 0, 0, ww, ST_TOP_H, 0xFF232A36u, 0xFF1A1F28u);
    st_fill(a, 0, ST_TOP_H - 1, ww, 1, CO_LINE);

    /* 搜索框：有词就显示词，没词显示提示。宽度随窗口收（900 宽时 = 496，与原常量一致） */
    const int sw = ST_SEARCH_W(a);
    st_round(a, ST_SEARCH_X, ST_SEARCH_Y, sw, ST_SEARCH_H, 8, CO_PANEL2);
    st_round_line(a, ST_SEARCH_X, ST_SEARCH_Y, sw, ST_SEARCH_H, 8, CO_LINE);
    /* 放大镜（三笔：圈 + 柄） */
    {
        const int cx = ST_SEARCH_X + 18, cy = ST_SEARCH_Y + 13;
        st_round_line(a, cx - 5, cy - 5, 11, 11, 5, CO_MUTED);
        st_fill(a, cx + 5, cy + 5, 5, 2, CO_MUTED);
    }
    if (a->m.kw[0]) {
        char b[64];
        (void)st_fmt(b, (int)sizeof(b), "%s", a->m.kw);
        st_text(a, ST_SEARCH_X + 34, ST_SEARCH_Y + 7, b, 14, CO_TEXT);
    } else {
        st_text(a, ST_SEARCH_X + 34, ST_SEARCH_Y + 7, "搜索包名 / 摘要…（回车）", 14, CO_MUTED);
    }
    /* 有焦点时画光标 + 焦点框。光标 x = 前缀（kw[0..caret)）的像素宽 —— 用 st_text_w 量，
     * 不自己算字宽（字库是抗锯齿的，字符宽度不等宽）。 */
    if (a->kwfocus) {
        char pre[ST_KW_MAX];
        int n = 0;
        while (a->m.kw[n] && n < (int)sizeof(pre) - 1 && n < a->kwcaret) { pre[n] = a->m.kw[n]; n++; }
        pre[n] = 0;
        const int cx = ST_SEARCH_X + 34 + (n ? st_text_w(a, pre, 14) : 0);
        st_fill(a, cx + 1, ST_SEARCH_Y + 6, 2, ST_SEARCH_H - 12, CO_ACCENT);
        st_round_line(a, ST_SEARCH_X, ST_SEARCH_Y, sw, ST_SEARCH_H, 8, CO_ACCENT);
    }

    /* 两个按钮（**右锚**：x 跟着窗口宽走，900 宽时 716 / 796） */
    const int logon = a->logopen;
    const int bx_log = ST_BTN_LOG_X(a);
    const int bx_ref = ST_BTN_REF_X(a);
    st_round(a, bx_log, ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H, 8, logon ? CO_ACCENT_D : CO_PANEL2);
    st_round_line(a, bx_log, ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H, 8, CO_LINE);
    st_text(a, bx_log + 18, ST_BTN_Y + 7, "日志", 14, CO_TEXT);

    st_round(a, bx_ref, ST_BTN_Y, ST_BTN_REF_W, ST_BTN_H, 8, CO_ACCENT);
    st_text(a, bx_ref + 27, ST_BTN_Y + 7, "刷新索引", 14, CO_WHITE);
}

/* ==================== 侧栏 ==================== */
static const char* nav_label(int i) { return st_cat_name(i); }

void st_paint_side(struct StApp* a) {
    const int hh = ST_LIST_H(a);           /* ★ 运行时：窗口高 - 顶栏 - 状态栏（560 时 478） */
    st_fill(a, 0, ST_TOP_H, ST_SIDE_W, hh, CO_PANEL);
    st_fill(a, ST_SIDE_W - 1, ST_TOP_H, 1, hh, CO_LINE);
    st_text(a, 16, ST_TOP_H + 10, "分类", 11, CO_MUTED);

    for (int i = 0; i < ST_CATS; i++) {
        int x, y, w, h;
        st_nav_rect(a, i, &x, &y, &w, &h);
        if (i == 3) {   /* 来源分类组之前一条分隔线 */
            st_fill(a, 16, y - 8, ST_SIDE_W - 32, 1, CO_LINE);
        }
        const int on = (a->m.cat == i);
        if (on) {
            st_round(a, x, y, w, h, 8, CO_SEL);
            st_fill(a, x, y + 8, 3, h - 16, CO_ACCENT);
        }
        st_text(a, x + 16, y + 9, nav_label(i), 13, on ? CO_TEXT : CO_MUTED);
        /* 右侧计数：**基于已加载记录**（不是全库 —— 全库总数在下面的"索引"行单独说） */
        {
            char b[16];
            (void)st_fmt(b, (int)sizeof(b), "%d", a->m.cnt[i]);
            const int tw = st_text_w(a, b, 11);
            st_text(a, x + w - 12 - tw, y + 11, b, 11, on ? CO_TEXT : CO_MUTED);
        }
    }

    /* 底部：引擎状态（诚实展示"数据是从哪儿来的"） */
    {
        /* ★ v0.14.2：底部块的 y 也随侧栏夹取；放不下（318×214）就整块跳过，绝不画到框外。 */
        const int y0 = st_side_foot_y(a);
        if (y0 < 0) return;                     /* 318×214：这一块放不下，整块不画（绝不画到框外） */
        char b[64];
        st_fill(a, 16, y0 - 10, ST_SIDE_W - 32, 1, CO_LINE);
        st_text(a, 16, y0, "包管理器", 11, CO_MUTED);
        (void)st_fmt(b, (int)sizeof(b), "/bin/vpm · 源 %d", a->m.sources);
        st_text(a, 16, y0 + 20, b, 11, CO_MUTED);
        (void)st_fmt(b, (int)sizeof(b), "索引 %d 个包", a->m.total);
        st_text(a, 16, y0 + 38, b, 11, CO_MUTED);
        (void)st_fmt(b, (int)sizeof(b), "已加载 %d 条", a->m.n_loaded);
        st_text(a, 16, y0 + 56, b, 11, CO_MUTED);
    }
}

/* ==================== 卡片网格 ==================== */
static void draw_badge(struct StApp* a, int x, int y, const char* txt, uint32_t fill, uint32_t tc) {
    const int tw = st_text_w(a, txt, 10);
    const int w = tw + 14, h = 16;
    st_round(a, x, y, w, h, 8, fill);
    st_text(a, x + 7, y + 3, txt, 10, tc);
}

static void draw_card(struct StApp* a, int vis) {
    if (vis < 0 || vis >= a->m.nview) return;
    const struct VpIdxRec* r = &a->m.pg[a->m.view[vis]];
    int x, y, w, h;
    st_card_rect(a, vis, &x, &y, &w, &h);
    if (y + h <= ST_LIST_Y || y >= ST_LIST_Y + ST_LIST_H(a)) return;     /* 完全在视口外 */
    const int sel = (a->m.sel == vis);
    const int hot = (a->hot_card == vis);
    const int st = st_model_state(r);

    /* 卡面：普通 / 悬停 / 选中 三档（悬停高亮 = 换底色 + 描边，不改布局） */
    st_round(a, x, y, w, h, 10, sel ? CO_SEL : (hot ? CO_CARD_HOT : CO_CARD));
    st_round_line(a, x, y, w, h, 10, (hot || sel) ? CO_ACCENT_D : CO_LINE);

    /* 左上图标位。两条路（★ v0.14.1）：
     *   ① 索引记录的 `icon` 能解出真图 -> 最近邻缩放进 40×40，再用圆角遮罩把四个角盖回卡片底色；
     *   ② 没有真图标（icon 空 / v1 旧库 / 系统图标名 / 解不开）-> **保留原来的色块 + 首字母**。
     *      ★ 这就是 v0.12.19 的原做法，语义照旧：**不假装有真图标** —— 回退时打的是
     *        `[STORE] icon fallback …reason=…`（见 st_img.c），不是"画个假的糊过去"。 */
    {
        const uint32_t base = sel ? CO_SEL : (hot ? CO_CARD_HOT : CO_CARD);
        if (st_img_icon(r->name, r->icon)) {
            int iw = 0, ih = 0;
            const uint8_t* ipx = st_img_pixels();
            (void)st_img_size(&iw, &ih);
            st_blit_fit(a, x + 12, y + 12, ST_CARD_ICON, ST_CARD_ICON,
                        ipx, iw, ih, st_img_comp());
            st_round_cut(a, x + 12, y + 12, ST_CARD_ICON, ST_CARD_ICON, 10, base);
        } else {
            st_round(a, x + 12, y + 12, ST_CARD_ICON, ST_CARD_ICON, 10, icon_col(r->name, vis));
            char L[2];
            L[0] = letter_of(r->name, 1);
            L[1] = 0;
            st_text(a, x + 12 + 14, y + 12 + 11, L, 17, CO_WHITE);
        }
    }

    /* 第一行：包名（截断 + 省略号） */
    st_text_fit(a, x + 60, y + 14, w - 72, r->name, 14, sel ? CO_WHITE : CO_TEXT);
    /* 第二行：summary（截断 + 省略号；st_text_fit 按码点推进，超宽才补 "..."） */
    st_text_fit(a, x + 12, y + 58, w - 24, r->summary[0] ? r->summary : "(无摘要)", 11, CO_MUTED);

    /* 底部一行：左侧状态角标（已安装 / 可升级）+ 版本·源，右下角尺寸（索引没给就画 "—"） */
    {
        int bx = x + 12;
        if (st != ST_AVAIL) {
            const char* txt = (st == ST_INST) ? "已安装" : "可升级";
            const uint32_t fill = (st == ST_INST) ? CO_OK : CO_WARN;
            const int tw = st_text_w(a, txt, 10);
            draw_badge(a, bx, y + h - 24, txt, fill, CO_BLACK);
            bx += tw + 14 + 6;
        }
        {
            char vb[48];
            (void)st_fmt(vb, (int)sizeof(vb), "%s · %s", r->ver[0] ? r->ver : "-",
                         r->type[0] ? r->type : "?");
            const int maxw = (x + w - 12 - 44) - bx;
            if (maxw > 8) st_text_fit(a, bx, y + h - 20, maxw, vb, 10, CO_MUTED);
        }
    }
    {
        char sz[24];
        size_text(sz, (int)sizeof(sz), r->size);
        const int tw = st_text_w(a, sz, 10);
        st_text(a, x + w - 12 - tw, y + h - 20, sz, 10, CO_MUTED);
    }
}

/* 只重画列表区里 [y0,y1) 这一条带（滚动/悬停/选中的落地点） */
void st_paint_list_band(struct StApp* a, int y0, int y1) {
    const int lw = ST_LIST_W(a), lh = ST_LIST_H(a);   /* ★ 运行时列表区宽/高 */
    const int ly1 = ST_LIST_Y + lh;
    if (y1 > ly1) y1 = ly1;
    if (y0 < ST_LIST_Y) y0 = ST_LIST_Y;
    if (y0 >= y1) return;
    st_fill(a, ST_LIST_X, y0, lw, y1 - y0, CO_BG);

    if (a->m.nview == 0) {
        /* 空态：**不白屏**，三种情形分别说清楚（索引没建 ≠ 搜索无结果 ≠ 分类空） */
        const int ey = ST_LIST_Y + 60;
        if (ey + 40 >= y0 && ey <= y1) {
            const char* l1;
            const char* l2;
            if (a->m.search)        { l1 = "没有匹配的包"; l2 = "换一个搜索词，或清空搜索回到索引浏览"; }
            else if (a->m.total == 0) { l1 = "索引还是空的"; l2 = "点顶栏「刷新索引」：vpm update 会建 /var/lib/vpm/index/vpm.db"; }
            else                    { l1 = "这个分类下没有包"; l2 = "切回「全部」看看（分类计数只基于已加载页）"; }
            st_text_fit(a, ST_LIST_X + 24, ey, lw - 48, l1, 15, CO_TEXT);
            st_text_fit(a, ST_LIST_X + 24, ey + 26, lw - 48, l2, 11, CO_MUTED);
        }
        return;
    }

    for (int vis = 0; vis < a->m.nview; vis++) {
        int x, y, w, h;
        st_card_rect(a, vis, &x, &y, &w, &h);
        if (y + h <= y0 || y >= y1) continue;
        draw_card(a, vis);
    }
}

void st_paint_list(struct StApp* a) {
    st_paint_list_band(a, ST_LIST_Y, ST_LIST_Y + ST_LIST_H(a));
}

/* ==================== 状态栏 ==================== */
void st_paint_status(struct StApp* a) {
    const int y = ST_WIN_H(a) - ST_STATUS_H;                 /* ★ 运行时（原 ST_H=560 -> y=530） */
    st_fill(a, 0, y, ST_WIN_W(a), ST_STATUS_H, CO_PANEL);
    st_fill(a, 0, y, ST_WIN_W(a), 1, CO_LINE);

    char b[128];
    int inst = 0;
    for (int i = 0; i < a->m.n_loaded; i++)
        if (st_model_state(&a->m.pg[i]) != ST_AVAIL) inst++;
    if (a->m.search)
        (void)st_fmt(b, (int)sizeof(b), "搜索 %s 命中 %d · 已取回 %d · 全库 %d",
                     a->m.kw, a->m.hits, a->m.n_loaded, a->m.total);
    else
        (void)st_fmt(b, (int)sizeof(b), "仓库 %d 个包 · 已装 %d · 已加载 %d · 源 %d · 分类 %s",
                     a->m.total, inst, a->m.n_loaded, a->m.sources, nav_label(a->m.cat));
    st_text_fit(a, 16, y + 9, ST_WIN_W(a) - 300, b, 11, CO_MUTED);

    /* 进度条（右）：pct >= 0 时填充，否则只画槽 */
    {
        const int bx = ST_WIN_W(a) - 236, by = y + 11, bw = 220, bh = 8;   /* 进度条右锚 */
        st_round(a, bx, by, bw, bh, 4, CO_PANEL2);
        const int pct = (a->pct < 0) ? 0 : (a->pct > 100 ? 100 : a->pct);
        if (pct > 0) st_round(a, bx, by, (bw * pct) / 100, bh, 4, CO_ACCENT);
        char t[48];
        if (a->pct < 0) (void)st_fmt(t, (int)sizeof(t), "空闲");
        else (void)st_fmt(t, (int)sizeof(t), "%s %d%%", a->phase[0] ? a->phase : "-", a->pct);
        const int tw = st_text_w(a, t, 10);
        st_text(a, bx - 10 - tw, y + 10, t, 10, CO_MUTED);
    }
}

/* ==================== 详情面板 ==================== */
void st_paint_detail(struct StApp* a) {
    if (!a->detail) return;
    /* ★ v0.14.1：面板几何全部运行时派生 —— 900×560 下 dx=212 / dw=652 / dh=372（与原常量逐值相同） */
    const int dx = ST_DET_X(a), dy = ST_DET_Y, dw = ST_DET_W(a), dh = ST_DET_H(a);
    st_fill(a, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a), 0xFF0E1015u);   /* 压暗底下的列表 */
    st_round(a, dx, dy, dw, dh, 12, CO_PANEL);
    st_round_line(a, dx, dy, dw, dh, 12, CO_LINE);

    const int pkg = a->detail_pkg;
    const int has = (pkg >= 0 && pkg < a->m.n_loaded);
    const struct VpIdxRec* r = has ? &a->m.pg[pkg] : 0;
    const char* nm = has ? r->name : "(未找到)";
    st_text(a, dx + 22, dy + 16, "包详情", 12, CO_MUTED);

    /* 图标 + 名称 */
    if (has) {
        st_round(a, dx + 22, dy + 40, 48, 48, 12, icon_col(nm, 0));
        {
            char L[2];
            L[0] = letter_of(nm, 1);
            L[1] = 0;
            st_text(a, dx + 22 + 18, dy + 40 + 14, L, 20, CO_WHITE);
        }
        st_text_fit(a, dx + 84, dy + 44, dw - 120, nm, 20, CO_TEXT);
        {
            char b[96];
            const int stt = st_model_state(r);
            (void)st_fmt(b, (int)sizeof(b), "版本 %s · 源 %s · %s",
                         r->ver[0] ? r->ver : "-", r->type[0] ? r->type : "?",
                         stt == ST_INST ? "已安装" : (stt == ST_UPG ? "可升级" : "未安装"));
            st_text(a, dx + 84, dy + 70, b, 12, CO_MUTED);
        }
        draw_wrapped(a, dx + 22, dy + 108, dw - 44,
                     r->summary[0] ? r->summary : "(没有摘要)", 13, CO_TEXT, 4);
        {
            char b[96];
            char sz[24];
            size_text(sz, (int)sizeof(sz), r->size);
            (void)st_fmt(b, (int)sizeof(b), "包名 %s", nm);
            st_text(a, dx + 22, dy + 190, b, 11, CO_MUTED);
            (void)st_fmt(b, (int)sizeof(b), "包体 %s（索引中的 Filename 字节数，没有就是 —）", sz);
            st_text_fit(a, dx + 22, dy + 208, dw - 44, b, 11, CO_MUTED);
            (void)st_fmt(b, (int)sizeof(b), "安装位置 /bin/%s（由 vpm 事务落盘）", nm);
            st_text_fit(a, dx + 22, dy + 226, dw - 44, b, 11, CO_MUTED);
        }
    } else {
        st_text(a, dx + 22, dy + 48, "已加载页里没有这个包", 16, CO_TEXT);
        st_text_fit(a, dx + 22, dy + 76, dw - 44,
                    "它可能来自未加载的索引页、被分类过滤掉了，或文件名与包名不一致", 12, CO_MUTED);
    }

    /* 两个按钮：[安装/卸载] [关闭]（按钮行贴着面板底部，面板高度变时一起动） */
    {
        const int by = dy + dh - 58;
        const int installed = (has && st_model_state(r) != ST_AVAIL);
        /* ★ v0.14.2：宽用 st_det_act_w(a)（900×560 下仍是 132，像素零差；
         *   320 宽下 28、318 宽下 26 —— 按钮与文字都不再越过画布右缘）。 */
        const int act_w = st_det_act_w(a);
        st_round(a, dx + 22, by, act_w, 38, 9, installed ? CO_WARN : CO_ACCENT);
        {
            const char* t = installed ? "卸载" : "安装";
            const int tw = st_text_w(a, t, 15);
            const int tx = dx + 22 + (act_w - tw) / 2;
            st_text(a, (tx < dx + 22) ? (dx + 22) : tx, by + 9, t, 15,
                    installed ? CO_BLACK : CO_WHITE);
        }
        {
            /* ★ v0.14.2：关闭按钮的 x 用 st_det_btn_x(a)（900 时仍是 dx+166=378，像素零差；
             *   318×214 下夹到 210，进画布内 —— R4d 的"控件必须有可见部分"）。 */
            const int bx = st_det_btn_x(a);
            st_round(a, bx, by, 104, 38, 9, CO_PANEL2);
            st_round_line(a, bx, by, 104, 38, 9, CO_LINE);
            st_text(a, bx + 26, by + 9, "关闭", 15, CO_TEXT);
        }
    }
}

/* ==================== 日志面板 ==================== */
void st_ui_layout_log(struct StApp* a) {
    a->logopen = !a->logopen;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
}

void st_paint_log(struct StApp* a) {
    if (!a->logopen) return;
    const int x = ST_LIST_X, y = ST_LOGP_Y(a), w = ST_LIST_W(a), h = ST_LOGP_H(a);
    st_fill(a, x, y, w, h, CO_PANEL);
    st_fill(a, x, y, w, 1, CO_ACCENT);
    st_text(a, x + 14, y + 8, "vpm 输出（实时）", 12, CO_MUTED);

    const int maxl = (h - 34) / 14;
    int total = (a->logn < ST_LOG_MAX) ? a->logn : ST_LOG_MAX;
    if (total > maxl) total = maxl;
    for (int i = 0; i < total; i++) {
        const int idx = (a->logn - 1 - i) % ST_LOG_MAX;
        const int slot = (idx < 0) ? (idx + ST_LOG_MAX) : idx;
        st_text_fit(a, x + 14, y + 28 + i * 14, w - 28, a->log[slot], 11,
                    (i == 0) ? CO_TEXT : CO_MUTED);
    }
}

/* ★ **按脏区重画**（这是"局部重绘"真正落地的地方）
 *
 * 之前的坑（v0.12.19 第一版，screendump 抓出来的）：动作只 st_dirty_add + st_flush，
 * 而 st_flush 只做 damage/commit/dispatch —— **画布一个像素都没重画**，
 * 于是首帧之后屏幕上一直是旧像素（列表空了、详情面板不出现）。
 * 现在每个脏区先按分区重画，再把同一块区域交上去；两者用的是同一个 bbox，
 * 所以"重画了什么"与"上屏了什么"严格一致，不会出现画了没提交/提交了没画。
 *
 * ★ v0.14.0：列表区不再"碰一下就整块重画" —— 没开面板时只重画脏区落进列表区的那一条带
 *   （band）。滚动/悬停/选中的 dirty rect 都很小，缓存友好的同时也让合成器少搬像素。 */
void st_paint_dirty(struct StApp* a) {
    if (st_dirty_empty(&a->dirty)) return;
    /* ★ v0.14.1：一帧的绘制入口就是这里 —— 先把帧号交给图标模块（decode count 打点要它，
     *   并复位"每帧第一次 cache hit 才打一行"的闸门）。 */
    st_img_frame(a->frame);
    const int x0 = a->dirty.x0, y0 = a->dirty.y0, x1 = a->dirty.x1, y1 = a->dirty.y1;

    if (y0 < ST_TOP_H) st_paint_top(a);                       /* 顶栏 */
    if (x0 < ST_SIDE_W && y1 > ST_TOP_H) st_paint_side(a);    /* 侧栏 */
    if (x1 > ST_LIST_X && y1 > ST_LIST_Y && y0 < ST_LIST_Y + ST_LIST_H(a)) {
        if (a->detail || a->logopen) {
            st_paint_list(a);                                 /* 面板是模态的：列表区整块（478 < 560） */
        } else {
            const int by0 = (y0 > ST_LIST_Y) ? y0 : ST_LIST_Y;
            const int by1 = (y1 < ST_LIST_Y + ST_LIST_H(a)) ? y1 : (ST_LIST_Y + ST_LIST_H(a));
            st_paint_list_band(a, by0, by1);                  /* 只画这一条带 */
        }
        st_paint_log(a);
        st_paint_detail(a);
    }
    if (y1 > ST_WIN_H(a) - ST_STATUS_H) st_paint_status(a);   /* 状态栏 */
}

/* ==================== 全量绘制 / 提交 ==================== */
void st_paint_all(struct StApp* a) {
    st_fill(a, 0, 0, ST_WIN_W(a), ST_WIN_H(a), CO_BG);
    st_paint_top(a);
    st_paint_side(a);
    st_paint_list(a);
    st_paint_status(a);
    st_paint_log(a);       /* 盖在列表下半 */
    st_paint_detail(a);    /* 最上层 */
    a->paints++;
}

int st_flush(struct StApp* a) {
    if (st_dirty_empty(&a->dirty)) return 0;
    const int n = a->dirty.n;
    /* ★ v0.14.1：damage 在这里按**当前窗口尺寸**夹一次（st_dirty_add 不再夹 —— 它看不到 a）。
     *   交出去的矩形永远是 surface 的合法子矩形，窗口变大时右/下边不会被旧的 900/560 截掉。 */
    const int cw = a->cv.w, ch = a->cv.h;
    int x = a->dirty.x0, y = a->dirty.y0;
    int w = st_dirty_w(&a->dirty), h = st_dirty_h(&a->dirty);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > cw) w = cw - x;
    if (y + h > ch) h = ch - y;
    if (w <= 0 || h <= 0) { st_dirty_reset(&a->dirty); return 0; }
    int rc = wl_surface_damage(a->surf, x, y, w, h);
    if (rc == 0) rc = wl_surface_commit(a->surf);
    if (rc == 0) rc = wl_display_dispatch(0, 0, 0);

    if (h >= ch) a->full_blits++; else a->partial_blits++;
    if (h < a->blit_min) a->blit_min = h;
    if (h > a->blit_max) a->blit_max = h;
    a->frame++;

    /* ★ 每次 st_flush 一行 damage（验收对账：矩形数 / 面积 / 是不是整窗）。
     *   full=1 只允许出现在**首屏**与**强制刷新**（st_action_reload）两处。 */
    const int full = (w >= cw && h >= ch) ? 1 : 0;
    printf("[STORE] damage n=%d x0=%d y0=%d x1=%d y1=%d area=%d full=%d\n",
           n, x, y, x + w, y + h, w * h, full);

    if (a->frame <= 12 || (a->frame % 25) == 0 || a->task_on) {
        printf("[STORE] frame f=%d dirty=%d,%d,%d,%d blith=%d\n", a->frame, x, y, w, h, h);
        (void)fflush(0);
    }
    st_dirty_reset(&a->dirty);
    return rc;
}
