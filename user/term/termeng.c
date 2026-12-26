/* termeng.c —— 第五十一批（terminal64 本体切片 3/4：引擎/格网/回滚/排版）ring-3 终端文本引擎实现
 *
 * 逐式对齐 kernel/terminal64.cpp（行号见 termeng.h 文件头）。纯函数、无 libc、无 syscall：
 * 不碰 Window / gui64_dirty / fb / font / dbg64 —— 那些是 4/4（窗口表面 + 回调 + 会话）的事。
 */
#include "termeng.h"

/* ANSI 16 色（与 kernel/terminal64.cpp:179-184 的 kTermAnsi16 逐值同；0xFFRRGGBB） */
static const uint32_t kAnsi16[16] = {
    0xFF000000u, 0xFFAA0000u, 0xFF00AA00u, 0xFFAA5500u,
    0xFF0000AAu, 0xFFAA00AAu, 0xFF00AAAAu, 0xFFFFFFFFu,
    0xFF555555u, 0xFFFF0000u, 0xFF55FF55u, 0xFFFFFF55u,
    0xFF5555FFu, 0xFFFF55FFu, 0xFF00FFFFu, 0xFFFFFFFFu
};

const uint32_t* te_ansi16(void) { return kAnsi16; }

/* 格内落码点（同内核 ts_cell_set :461：空格不带颜色，底色恒黑） */
static void te_cell_set(TermEng* e, int r, int c, uint16_t cp) {
    if (r < 0 || r >= TE_ROWS_CAP || c < 0 || c >= TE_STRIDE) return;
    e->cells[r * TE_STRIDE + c] = cp;
    e->attrs[r * TE_STRIDE + c] = cp ? e->attr : (uint8_t)0;
}

/* SGR（ESC [ … m）：只做「标准 ANSI 16 色」这一档（同内核 term_sgr_apply :468） */
static void te_sgr_apply(TermEng* e, int v) {
    int idx = e->attr & 0x0F;
    int bold = (e->attr & 0x10) ? 1 : 0;
    if (v == 0) { e->attr = 0; return; }
    if (v == 1) { bold = 1; }
    else if (v == 22) { bold = 0; }
    else if (v == 39) { e->attr = 0; return; }
    else if (v >= 30 && v <= 37) { idx = v - 30; }
    else if (v >= 90 && v <= 97) { idx = (v - 90) + 8; }
    else return;
    e->attr = (uint8_t)(0x40 | (idx & 0x0F) | (bold ? 0x10 : 0));
}

uint32_t te_attr_fg(uint8_t a) {
    if (!(a & 0x40)) return TE_FG;
    int idx = (a & 0x0F) + ((a & 0x10) ? 8 : 0);
    if (idx < 0 || idx > 15) idx = 15;
    return kAnsi16[idx];
}

/* East Asian Wide（简化区间表；见 termeng.h 如实边界 2） */
int te_wide(uint32_t cp) {
    if (cp < 0x1100u) return 0;
    if (cp <= 0x115Fu) return 1;
    if (cp >= 0x2E80u && cp <= 0xA4CFu) return 1;
    if (cp >= 0xAC00u && cp <= 0xD7A3u) return 1;
    if (cp >= 0xF900u && cp <= 0xFAFFu) return 1;
    if (cp >= 0xFE30u && cp <= 0xFE6Fu) return 1;
    if (cp >= 0xFF00u && cp <= 0xFF60u) return 1;
    if (cp >= 0xFFE0u && cp <= 0xFFE6u) return 1;
    return 0;
}

int te_adv(uint32_t cp) { return te_wide(cp) ? (TE_HALF_W * 2) : TE_HALF_W; }

/* 排版算式（同内核 ts_fit :515 / ts_layout :525 的分子分母；钳到本引擎容量） */
int te_layout_cols(int client_w) {
    int c = (client_w - TE_PAD_X) / TE_HALF_W;
    if (c < TE_COLS_MIN) c = TE_COLS_MIN;
    if (c > TE_STRIDE) c = TE_STRIDE;
    return c;
}

int te_layout_rows(int client_h) {
    int r = (client_h - TE_PAD_Y) / TE_CELL_H;
    if (r < TE_ROWS_MIN) r = TE_ROWS_MIN;
    if (r > TE_ROWS_CAP) r = TE_ROWS_CAP;
    return r;
}

void te_init(TermEng* e, uint16_t* cells, uint8_t* attrs, uint16_t* sb, uint8_t* sba,
             int cols, int rows, int usable_w) {
    e->cells = cells;
    e->attrs = attrs;
    e->sb = sb;
    e->sba = sba;
    for (int i = 0; i < TE_ROWS_CAP * TE_STRIDE; i++) { cells[i] = 0; attrs[i] = 0; }
    for (int i = 0; i < TE_SB_LINES * TE_STRIDE; i++) { sb[i] = 0; sba[i] = 0; }
    if (cols > TE_STRIDE) cols = TE_STRIDE;
    if (rows > TE_ROWS_CAP) rows = TE_ROWS_CAP;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    e->cols = cols;
    e->rows = rows;
    e->usable_w = usable_w;
    e->cur_r = 0;
    e->cur_c = 0;
    e->attr = 0;
    e->esc = 0;
    e->sgr = 0;
    e->sb_head = 0;
    e->sb_count = 0;
    e->sb_off = 0;
}

/* 清屏（同内核 ts_clear :489：格网/属性/光标/SGR/历史全清） */
void te_clear(TermEng* e) {
    for (int i = 0; i < TE_ROWS_CAP * TE_STRIDE; i++) { e->cells[i] = 0; e->attrs[i] = 0; }
    e->attr = 0;
    e->cur_r = 0;
    e->cur_c = 0;
    e->sb_head = 0;
    e->sb_count = 0;
    e->sb_off = 0;
}

/* 内容整体上滚一行（同内核 ts_scroll :587：被滚掉的顶层行先进历史环） */
static void te_scroll(TermEng* e) {
    if (e->sb && e->sba && e->cols > 0) {
        uint16_t* dst  = e->sb  + e->sb_head * TE_STRIDE;
        uint8_t*  dsta = e->sba + e->sb_head * TE_STRIDE;
        const uint16_t* src  = e->cells;
        const uint8_t*  srca = e->attrs;
        for (int c = 0; c < TE_STRIDE; c++) {
            dst[c]  = (c < e->cols) ? src[c]  : (uint16_t)0;
            dsta[c] = (c < e->cols) ? srca[c] : (uint8_t)0;
        }
        e->sb_head = (e->sb_head + 1) % TE_SB_LINES;
        if (e->sb_count < TE_SB_LINES) e->sb_count++;
    }
    for (int r = 1; r < e->rows; r++) {
        uint16_t* dst = e->cells + (r - 1) * TE_STRIDE;
        const uint16_t* src = e->cells + r * TE_STRIDE;
        uint8_t* dsta = e->attrs + (r - 1) * TE_STRIDE;
        const uint8_t* srca = e->attrs + r * TE_STRIDE;
        for (int c = 0; c < e->cols; c++) { dst[c] = src[c]; dsta[c] = srca[c]; }
    }
    uint16_t* last = e->cells + (e->rows - 1) * TE_STRIDE;
    uint8_t* lasta = e->attrs + (e->rows - 1) * TE_STRIDE;
    for (int c = 0; c < e->cols; c++) { last[c] = 0; lasta[c] = 0; }
}

/* 换行（同内核 ts_newline :613：到底行则滚动） */
static void te_newline(TermEng* e) {
    e->cur_r++;
    e->cur_c = 0;
    if (e->cur_r >= e->rows) {
        te_scroll(e);
        e->cur_r = e->rows - 1;
    }
}

/* 一行里前 c 个码点的累计像素宽（同内核 ts_row_px :647） */
int te_row_px(const TermEng* e, int r, int c) {
    if (!e || r < 0 || r >= TE_ROWS_CAP) return 0;
    const uint16_t* row = e->cells + r * TE_STRIDE;
    int w = 0;
    for (int i = 0; i < c && i < TE_STRIDE; i++) {
        uint16_t cp = row[i];
        w += (cp >= 0x20) ? te_adv((uint32_t)cp) : TE_HALF_W;
    }
    return w;
}

/* 写一个码点（同内核 ts_putc :659：ESC[..m / '\n' / '\b' / '\t' / >=0x20 落格 + 回绕） */
void te_putc(TermEng* e, uint32_t cp) {
    if (!e || e->cols < 1 || e->rows < 1) return;
    if (e->sb_off) e->sb_off = 0;                 /* 新输出 -> 视口回底部（同内核 :662） */
    if (cp == 0x1Bu) { e->esc = 1; e->sgr = 0; return; }
    if (e->esc == 1) { e->esc = (cp == (uint32_t)'[') ? 2 : 0; e->sgr = 0; return; }
    if (e->esc == 2) {
        if (cp >= (uint32_t)'0' && cp <= (uint32_t)'9') {
            e->sgr = e->sgr * 10 + (int)(cp - (uint32_t)'0');
            if (e->sgr > 999) e->sgr = 999;
            return;
        }
        if (cp == (uint32_t)';') { te_sgr_apply(e, e->sgr); e->sgr = 0; return; }
        if (cp == (uint32_t)'m') { te_sgr_apply(e, e->sgr); e->sgr = 0; e->esc = 0; return; }
        e->esc = 0; e->sgr = 0;                   /* 其它 CSI 终结符：整个序列丢弃 */
        return;
    }
    if (cp == (uint32_t)'\n') {
        te_newline(e);
    } else if (cp == (uint32_t)'\b') {
        if (e->cur_c > 0) e->cur_c--;
        te_cell_set(e, e->cur_r, e->cur_c, 0);
    } else if (cp == (uint32_t)'\t') {
        do { e->cur_c++; } while ((e->cur_c % 4) && e->cur_c < e->cols);
        if (e->cur_c >= e->cols) te_newline(e);
    } else if (cp >= 0x20) {
        if (cp > 0xFFFFu) cp = (uint32_t)'?';     /* 缓冲是 uint16 码点（BMP） */
        int adv = te_adv(cp);
        /* 行满自动换行：格子数满 **或** 像素宽度放不下（同内核 :692） */
        if (e->cur_c >= e->cols
            || (e->usable_w > 0 && te_row_px(e, e->cur_r, e->cur_c) + adv > e->usable_w))
            te_newline(e);
        te_cell_set(e, e->cur_r, e->cur_c, (uint16_t)cp);
        e->cur_c++;
    }
    /* 其它控制字符：忽略（同内核 :696） */
}

/* UTF-8 解码（与内核 utf8_next :336 逐行同：非法首字节按 1 字节、返回 0 跳过） */
static uint32_t te_utf8_next(const char* s, int* adv) {
    const unsigned char* p = (const unsigned char*)s;
    unsigned char c = p[0];
    if (c < 0x80) { *adv = 1; return (uint32_t)c; }
    if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
        *adv = 2; return (uint32_t)(((c & 0x1Fu) << 6) | (p[1] & 0x3Fu));
    }
    if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *adv = 3; return (uint32_t)(((c & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu));
    }
    if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        *adv = 4;
        return (uint32_t)(((c & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu));
    }
    *adv = 1; return 0;
}

void te_puts(TermEng* e, const char* s) {
    if (!e || !s) return;
    const char* p = s;
    while (*p) {
        int adv = 0;
        uint32_t cp = te_utf8_next(p, &adv);
        p += adv;
        if (cp == 0 && adv == 1) continue;        /* 非法字节跳过 */
        te_putc(e, cp);
    }
}

/* 重排（同内核 ts_reflow :538：保留左上交集，其余清空；光标夹回界内） */
void te_reflow(TermEng* e, int cols, int rows, int usable_w) {
    if (cols > TE_STRIDE) cols = TE_STRIDE;
    if (rows > TE_ROWS_CAP) rows = TE_ROWS_CAP;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    e->usable_w = usable_w;
    if (cols == e->cols && rows == e->rows) return;
    int old_c = e->cols, old_r = e->rows;
    for (int r = 0; r < TE_ROWS_CAP; r++) {
        uint16_t* row = e->cells + r * TE_STRIDE;
        uint8_t* rowa = e->attrs + r * TE_STRIDE;
        if (r >= rows || r >= old_r) {
            for (int c = 0; c < TE_STRIDE; c++) { row[c] = 0; rowa[c] = 0; }
            continue;
        }
        int keep_c = (old_c < cols) ? old_c : cols;
        for (int c = keep_c; c < TE_STRIDE; c++) { row[c] = 0; rowa[c] = 0; }
    }
    e->cols = cols;
    e->rows = rows;
    if (e->cur_r >= rows) e->cur_r = rows - 1;
    if (e->cur_c >= cols) e->cur_c = cols - 1;
    if (e->cur_r < 0) e->cur_r = 0;
    if (e->cur_c < 0) e->cur_c = 0;
}

/* 滚轮（同内核 term_wheel :838 的偏移语义；返回 1 = sb_off 变了） */
int te_wheel(TermEng* e, int dz) {
    if (!e) return 0;
    int k = e->sb_off + dz * TE_WHEEL_LINES;
    if (k < 0) k = 0;
    if (k > e->sb_count) k = e->sb_count;
    if (k == e->sb_off) return 0;
    e->sb_off = k;
    return 1;
}

/* 逻辑行 -> cells/attrs（同内核 term_draw :792-808 的行流拼法） */
int te_line(const TermEng* e, int li, const uint16_t** row, const uint8_t** rowa) {
    if (!e) return 0;
    if (li >= e->sb_count) {
        const int lr = li - e->sb_count;
        if (lr >= e->rows) return 0;
        *row  = e->cells + lr * TE_STRIDE;
        *rowa = e->attrs + lr * TE_STRIDE;
    } else {
        int idx = e->sb_head - e->sb_count + li;   /* 历史环里最老的那一行 */
        while (idx < 0) idx += TE_SB_LINES;
        idx %= TE_SB_LINES;
        *row  = e->sb  + idx * TE_STRIDE;
        *rowa = e->sba + idx * TE_STRIDE;
    }
    return 1;
}
