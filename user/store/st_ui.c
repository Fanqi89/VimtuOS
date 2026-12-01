/* st_ui.c - ★ v0.12.19：商店的全部绘制（顶栏 / 侧栏 / 列表 / 状态栏 / 详情 / 日志）
 *
 * 纯 CPU 渲染（直接写 shm 画布），没有 GPU 后端、没有控件库 —— 只有 st_draw.c 的
 * 矩形/圆角/文字原语。这一层是**唯一**知道"界面长什么样"的地方：
 *
 *   ┌──────────────────────────────────────────────────────────────┐
 *   │ 顶栏 52px：[搜索框                      ] [日志] [刷新]        │
 *   ├───────────┬──────────────────────────────────────────────────┤
 *   │ 侧栏 176px │ 列表区 724x478：每行 56px（图标/名称/版本/摘要/按钮）          │
 *   │ 全部/已装/ │  8 行可见（8*56 = 448）                            │
 *   │ 可升级     │                                                  │
 *   │ native ───│                                                  │
 *   │ linux     │                                                  │
 *   │ windows   │                                                  │
 *   ├───────────┴──────────────────────────────────────────────────┤
 *   │ 状态栏 30px：仓库 3 个包 · 已装 0 · 源 1        进度条 [45%]      │
 *   └──────────────────────────────────────────────────────────────┘
 *
 * **局部重绘的硬事实**（验收判据）：
 *   * 滚动 → 只重画列表区（脏矩形高 = 478 < 窗口高 560）；
 *   * 点行/选择 → 只重画那一行（高 56）；
 *   * 进度变化 → 只重画状态栏（高 30）；
 *   * 详情/日志面板 → 只重画列表区（它们盖在列表上，最大 478）。
 *   st_flush() 交出去的 damage 就是这些矩形，合成器按它 blit —— 不是"重画全窗再裁"。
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
    /* ★ 加上行号：三个包名字哈希撞到同一个色是常有的事（实测 greet-app/libcore/libgreet
     *   撞成一个颜色，整列图标一模一样），混入行号后同屏至少不会重样。 */
    return C[(h + (unsigned)idx * 2u) % 6u];
}

static char letter_of(const char* nm, int cap) {
    if (!nm || !nm[0] || cap <= 0) return '#';
    char c = nm[0];
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '#';
    return c;
}

/* 按宽度折行绘制（最多 maxlines 行）；返回实际画出的行数 */
static int draw_wrapped(struct StApp* a, int x, int y, int w, const char* s, int px,
                        uint32_t color, int maxlines) {
    if (!a->font || !s || !s[0]) return 0;
    int line = 0, o = 0, acc = 0;
    char buf[ST_SUM_MAX + 8];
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
    st_vgrad(a, 0, 0, ST_W, ST_TOP_H, 0xFF232A36u, 0xFF1A1F28u);
    st_fill(a, 0, ST_TOP_H - 1, ST_W, 1, CO_LINE);

    /* 搜索框：有词就显示词，没词显示提示 */
    st_round(a, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W, ST_SEARCH_H, 8, CO_PANEL2);
    st_round_line(a, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W, ST_SEARCH_H, 8, CO_LINE);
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
        st_text(a, ST_SEARCH_X + 34, ST_SEARCH_Y + 7, "搜索包名 / 摘要…", 14, CO_MUTED);
    }
    /* ★ v0.12.20：有焦点时画光标 + 焦点框。
     *   光标 x = 前缀（kw[0..caret)）的像素宽 —— 用 st_text_w 量，不自己算字宽
     *   （字库是抗锯齿的，字符宽度不等宽）。 */
    if (a->kwfocus) {
        char pre[ST_KW_MAX];
        int n = 0;
        while (a->m.kw[n] && n < (int)sizeof(pre) - 1 && n < a->kwcaret) { pre[n] = a->m.kw[n]; n++; }
        pre[n] = 0;
        const int cx = ST_SEARCH_X + 34 + (n ? st_text_w(a, pre, 14) : 0);
        st_fill(a, cx + 1, ST_SEARCH_Y + 6, 2, ST_SEARCH_H - 12, CO_ACCENT);
        st_round_line(a, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W, ST_SEARCH_H, 8, CO_ACCENT);
    }

    /* 两个按钮 */
    const int logon = a->logopen;
    st_round(a, ST_BTN_LOG_X, ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H, 8, logon ? CO_ACCENT_D : CO_PANEL2);
    st_round_line(a, ST_BTN_LOG_X, ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H, 8, CO_LINE);
    st_text(a, ST_BTN_LOG_X + 18, ST_BTN_Y + 7, "日志", 14, CO_TEXT);

    st_round(a, ST_BTN_REF_X, ST_BTN_Y, ST_BTN_REF_W, ST_BTN_H, 8, CO_ACCENT);
    st_text(a, ST_BTN_REF_X + 27, ST_BTN_Y + 7, "刷新索引", 14, CO_WHITE);
}

/* ==================== 侧栏 ==================== */
static const char* nav_label(int i) { return st_cat_name(i); }

void st_paint_side(struct StApp* a) {
    const int hh = ST_H - ST_TOP_H - ST_STATUS_H;
    st_fill(a, 0, ST_TOP_H, ST_SIDE_W, hh, CO_PANEL);
    st_fill(a, ST_SIDE_W - 1, ST_TOP_H, 1, hh, CO_LINE);
    st_text(a, 16, ST_TOP_H + 10, "分类", 11, CO_MUTED);

    for (int i = 0; i < ST_CATS; i++) {
        int x, y, w, h;
        st_nav_rect(i, &x, &y, &w, &h);
        if (i == 3) {   /* 来源分类组之前一条分隔线 */
            st_fill(a, 16, y - 8, ST_SIDE_W - 32, 1, CO_LINE);
        }
        const int on = (a->m.cat == i);
        if (on) {
            st_round(a, x, y, w, h, 8, CO_SEL);
            st_fill(a, x, y + 8, 3, h - 16, CO_ACCENT);
        }
        st_text(a, x + 16, y + 9, nav_label(i), 13, on ? CO_TEXT : CO_MUTED);
        /* 右侧计数 */
        {
            char b[16];
            (void)st_fmt(b, (int)sizeof(b), "%d", a->m.cnt[i]);
            const int tw = st_text_w(a, b, 11);
            st_text(a, x + w - 12 - tw, y + 11, b, 11, on ? CO_TEXT : CO_MUTED);
        }
    }

    /* 底部：引擎状态（诚实展示"数据是从哪儿来的"） */
    {
        const int y0 = ST_NAV_Y + ST_CATS * ST_NAV_STEP + 22;
        char b[64];
        st_fill(a, 16, y0 - 10, ST_SIDE_W - 32, 1, CO_LINE);
        st_text(a, 16, y0, "包管理器", 11, CO_MUTED);
        (void)st_fmt(b, (int)sizeof(b), "/bin/vpm · 源 %d", a->m.sources);
        st_text(a, 16, y0 + 20, b, 11, CO_MUTED);
        (void)st_fmt(b, (int)sizeof(b), "索引 %d 个包", a->m.n);
        st_text(a, 16, y0 + 38, b, 11, CO_MUTED);
    }
}

/* ==================== 列表 ==================== */
static void draw_row(struct StApp* a, int slot, int pkgidx) {
    const struct StPkg* p = &a->m.p[pkgidx];
    const int x = ST_LIST_X, y = ST_LIST_Y + slot * ST_ROW_H, w = ST_LIST_W;
    const int sel = (a->m.sel == pkgidx);
    const int hot = (a->hot_row == slot);

    if (sel)      st_fill(a, x, y, w, ST_ROW_H - 1, CO_SEL);
    else if (hot) st_fill(a, x, y, w, ST_ROW_H - 1, CO_PANEL2);

    /* 图标：圆角方块 + 首字母（没有图标包时的现代扁平做法，不假装有真图标） */
    st_round(a, x + ST_ICON_X, y + ST_ICON_Y, ST_ICON, ST_ICON, 10, icon_col(p->name, slot));
    {
        char L[2];
        L[0] = letter_of(p->name, 1);
        L[1] = 0;
        st_text(a, x + ST_ICON_X + 14, y + ST_ICON_Y + 11, L, 17, CO_WHITE);
    }

    /* 名称（第一行，靠左）+ 版本/源类型（第二行） */
    st_text_fit(a, x + ST_TEXT_X, y + 7, w - ST_TEXT_X - ST_BTN_ROW_W - 40, p->name, 15,
                sel ? CO_WHITE : CO_TEXT);
    {
        char b[64];
        (void)st_fmt(b, (int)sizeof(b), "%s · %s", p->ver, p->type[0] ? p->type : "?");
        st_text(a, x + ST_TEXT_X, y + 30, b, 11, CO_MUTED);
    }
    /* 摘要（第二行右侧） */
    st_text_fit(a, x + ST_SUM_X, y + 30, w - ST_SUM_X - ST_BTN_ROW_W - 40,
                p->summary[0] ? p->summary : "(无摘要)", 11, CO_MUTED);

    /* 状态按钮 */
    {
        const int bx = x + ST_BTN_ROW_X, by = y + ST_BTN_ROW_Y;
        const char* txt = "安装";
        uint32_t fill = CO_ACCENT, tc = CO_WHITE;
        if (p->state == ST_INST) { txt = "已安装"; fill = CO_PANEL2; tc = CO_OK; }
        else if (p->state == ST_UPG) { txt = "更新"; fill = CO_WARN; tc = CO_BLACK; }
        st_round(a, bx, by, ST_BTN_ROW_W, ST_BTN_ROW_H, 7, fill);
        if (p->state == ST_INST) st_round_line(a, bx, by, ST_BTN_ROW_W, ST_BTN_ROW_H, 7, CO_LINE);
        {
            const int tw = st_text_w(a, txt, 13);
            st_text(a, bx + (ST_BTN_ROW_W - tw) / 2, by + 6, txt, 13, tc);
        }
    }
    st_fill(a, x + 12, y + ST_ROW_H - 1, w - 24, 1, CO_LINE);
}

void st_paint_list(struct StApp* a) {
    st_fill(a, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H, CO_BG);
    int v[ST_MAX_PKGS];
    const int n = st_model_view(&a->m, v, ST_MAX_PKGS);
    if (n == 0) {
        st_text(a, ST_LIST_X + 24, ST_LIST_Y + 40, "没有匹配的包", 15, CO_MUTED);
        if (a->m.kw[0]) st_text(a, ST_LIST_X + 24, ST_LIST_Y + 64, "试试清空搜索或换一个分类", 12, CO_MUTED);
    }
    for (int i = 0; i < ST_ROWS; i++) {
        const int vi = a->m.top + i;
        if (vi >= n) break;
        draw_row(a, i, v[vi]);
    }
}

/* ==================== 状态栏 ==================== */
void st_paint_status(struct StApp* a) {
    const int y = ST_H - ST_STATUS_H;
    st_fill(a, 0, y, ST_W, ST_STATUS_H, CO_PANEL);
    st_fill(a, 0, y, ST_W, 1, CO_LINE);

    char b[96];
    int inst = 0;
    for (int i = 0; i < a->m.n; i++) if (a->m.p[i].state != ST_AVAIL) inst++;
    (void)st_fmt(b, (int)sizeof(b), "仓库 %d 个包 · 已安装 %d · 源 %d · 分类 %s",
                 a->m.n, inst, a->m.sources, nav_label(a->m.cat));
    st_text_fit(a, 16, y + 9, ST_W - 300, b, 11, CO_MUTED);

    /* 进度条（右）：pct >= 0 时填充，否则只画槽 */
    {
        const int bx = ST_W - 236, by = y + 11, bw = 220, bh = 8;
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
    st_fill(a, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H, 0xFF0E1015u);   /* 压暗底下的列表 */
    st_round(a, ST_DET_X, ST_DET_Y, ST_DET_W, ST_DET_H, 12, CO_PANEL);
    st_round_line(a, ST_DET_X, ST_DET_Y, ST_DET_W, ST_DET_H, 12, CO_LINE);

    const int pkg = a->detail_pkg;
    const char* nm = (pkg >= 0 && pkg < a->m.n) ? a->m.p[pkg].name : "(未找到)";
    st_text(a, ST_DET_X + 22, ST_DET_Y + 16, "包详情", 12, CO_MUTED);

    /* 图标 + 名称 */
    if (pkg >= 0 && pkg < a->m.n) {
        st_round(a, ST_DET_X + 22, ST_DET_Y + 40, 48, 48, 12, icon_col(nm, 0));
        {
            char L[2];
            L[0] = letter_of(nm, 1);
            L[1] = 0;
            st_text(a, ST_DET_X + 22 + 18, ST_DET_Y + 40 + 14, L, 20, CO_WHITE);
        }
        st_text_fit(a, ST_DET_X + 84, ST_DET_Y + 44, ST_DET_W - 120, nm, 20, CO_TEXT);
        {
            char b[96];
            (void)st_fmt(b, (int)sizeof(b), "版本 %s · 源 %s · %s",
                         a->m.p[pkg].ver, a->m.p[pkg].type[0] ? a->m.p[pkg].type : "?",
                         a->m.p[pkg].state == ST_INST ? "已安装" :
                         (a->m.p[pkg].state == ST_UPG ? "可升级" : "未安装"));
            st_text(a, ST_DET_X + 84, ST_DET_Y + 70, b, 12, CO_MUTED);
        }
        draw_wrapped(a, ST_DET_X + 22, ST_DET_Y + 108, ST_DET_W - 44,
                     a->m.p[pkg].summary[0] ? a->m.p[pkg].summary : "(没有摘要)", 13, CO_TEXT, 4);
        {
            char b[96];
            (void)st_fmt(b, (int)sizeof(b), "包名 %s", nm);
            st_text(a, ST_DET_X + 22, ST_DET_Y + 196, b, 11, CO_MUTED);
            (void)st_fmt(b, (int)sizeof(b), "安装位置 /bin/%s（由 vpm 事务落盘）", nm);
            st_text(a, ST_DET_X + 22, ST_DET_Y + 216, b, 11, CO_MUTED);
        }
    } else {
        st_text(a, ST_DET_X + 22, ST_DET_Y + 48, "索引里没有这个包", 16, CO_TEXT);
        st_text(a, ST_DET_X + 22, ST_DET_Y + 76, "它可能来自未启用的源，或文件名与包名不一致", 12, CO_MUTED);
    }

    /* 两个按钮：[安装/卸载] [关闭] */
    {
        const int by = ST_DET_Y + ST_DET_H - 58;
        const int installed = (pkg >= 0 && pkg < a->m.n && a->m.p[pkg].state != ST_AVAIL);
        st_round(a, ST_DET_X + 22, by, 132, 38, 9, installed ? CO_WARN : CO_ACCENT);
        {
            const char* t = installed ? "卸载" : "安装";
            const int tw = st_text_w(a, t, 15);
            st_text(a, ST_DET_X + 22 + (132 - tw) / 2, by + 9, t, 15,
                    installed ? CO_BLACK : CO_WHITE);
        }
        st_round(a, ST_DET_X + 166, by, 104, 38, 9, CO_PANEL2);
        st_round_line(a, ST_DET_X + 166, by, 104, 38, 9, CO_LINE);
        st_text(a, ST_DET_X + 166 + 26, by + 9, "关闭", 15, CO_TEXT);
    }
}

/* ==================== 日志面板 ==================== */
void st_ui_layout_log(struct StApp* a) {
    a->logopen = !a->logopen;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
}

void st_paint_log(struct StApp* a) {
    if (!a->logopen) return;
    const int x = ST_LIST_X, y = ST_LOGP_Y, w = ST_LIST_W, h = ST_LOGP_H;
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

/* ★ v0.12.19：**按脏区重画**（这是"局部重绘"真正落地的地方）
 *
 * 之前的坑（v0.12.19 第一版，screendump 抓出来的）：动作只 st_dirty_add + st_flush，
 * 而 st_flush 只做 damage/commit/dispatch —— **画布一个像素都没重画**，
 * 于是首帧之后屏幕上一直是旧像素（列表空了、详情面板不出现）。
 * 现在每个脏区先按分区重画，再把同一块区域交上去；两者用的是同一个 bbox，
 * 所以"重画了什么"与"上屏了什么"严格一致，不会出现画了没提交/提交了没画。 */
void st_paint_dirty(struct StApp* a) {
    if (st_dirty_empty(&a->dirty)) return;
    const int x0 = a->dirty.x0, y0 = a->dirty.y0, x1 = a->dirty.x1, y1 = a->dirty.y1;

    if (y0 < ST_TOP_H) st_paint_top(a);                       /* 顶栏 */
    if (x0 < ST_SIDE_W && y1 > ST_TOP_H) st_paint_side(a);    /* 侧栏 */
    if (x1 > ST_LIST_X && y1 > ST_LIST_Y && y0 < ST_LIST_Y + ST_LIST_H) {
        st_paint_list(a);                                     /* 列表区（含覆盖其上的面板） */
        st_paint_log(a);
        st_paint_detail(a);
    }
    if (y1 > ST_H - ST_STATUS_H) st_paint_status(a);          /* 状态栏 */
}

/* ==================== 全量绘制 / 提交 ==================== */
void st_paint_all(struct StApp* a) {
    st_fill(a, 0, 0, ST_W, ST_H, CO_BG);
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
    const int x = a->dirty.x0, y = a->dirty.y0;
    const int w = st_dirty_w(&a->dirty), h = st_dirty_h(&a->dirty);
    int rc = wl_surface_damage(a->surf, x, y, w, h);
    if (rc == 0) rc = wl_surface_commit(a->surf);
    if (rc == 0) rc = wl_display_dispatch(0, 0, 0);

    if (h >= ST_H) a->full_blits++; else a->partial_blits++;
    if (h < a->blit_min) a->blit_min = h;
    if (h > a->blit_max) a->blit_max = h;
    a->frame++;

    if (a->frame <= 12 || (a->frame % 25) == 0 || a->task_on) {
        printf("[STORE] frame f=%d dirty=%d,%d,%d,%d blith=%d\n", a->frame, x, y, w, h, h);
        (void)fflush(0);
    }
    st_dirty_reset(&a->dirty);
    return rc;
}
