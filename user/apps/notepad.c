// user/apps/notepad.c —— 内核内记事本（kernel/notepad64.cpp, 875 行）搬到 ring-3 的第二刀。
//
// 为什么要搬（而不是调内核）：② 的终局是"内核里只留通道，应用全在用户态"。
// 这一版搬走的：文本编辑模型（256 KiB 单缓冲 / UTF-8 字符边界 / 视觉行折行 / caret 跟随滚动）、
//   整窗自绘（文本、caret、状态栏、消息框）、键盘（含 Ctrl 组合键按 mods 重判）、鼠标定位 caret、
//   滚轮/翻页、Ctrl+S 存盘（真实写盘）。
// 留在内核的：surface 表 / shm / seat 事件 / 合成上屏（wl64 那一层）+ 字形光栅化（34 号 text_raster）。
//
// ★ 与内核版的四处**有意**差异（都写在这里，不藏）：
//   1) 缓冲区第 0..24 行属于标题栏（合成器会盖住，也不会把点击路由进来），所以画布高 NP_H=420 里
//      有 25 行是"装饰区"，客户区从 NP_DECO=25 开始画；
//   2) 颜色用 0xFFRRGGBB（/bin/wm 把 bit31..24 当 alpha，0x00 = 全透明跳过）；
//   3) 文本**不走**内核的裸 framebuffer + font_draw_text，而是向内核要 8-bit 覆盖率（34 号
//      wl_text_raster，与内核正文同一条字体查询链 ⇒ 汉字真有字形），自己在 shm 里按 alpha 合成颜色。
//      代价：行高只能是常量 NP_LH（内核 font_line_height() = g_em_px + 4，默认 em=16 ⇒ 20），
//      **用户在设置里改字号时本程序的行高不跟随**（如实登记为已知限制）。列宽不猜：启动时用
//      10 个 'M' 光栅化量出真实 advance（与内核 np_adv() 同一口径）；
//   4) ring-3 没有 fs64_*，存盘走 open(O_WRONLY|O_CREAT|O_TRUNC) + write + close；
//      未命名文档落到 NP_UNTITLED（/home/vimtu/Documents 在出厂卷里已存在，见第二十一批取证）；
//      没有"另存为"、没有"未保存提示"（与内核版一致：关窗只打点）。
//
// 打点契约（验收夹具按这个 grep，格式别改）：
//   [NPAD] ver=1 pid=%d cap=%d adv=%d lh=%d cpl=%d rows=%d
//   [NPAD] seat=%d surf=%d shm=%d bytes=%d
//   [NPAD] map va=0x%x deco=%d w=%d h=%d
//   [NPAD] key code=0x%x mods=0x%x
//   [NPAD] edit key=%s pos=%d len=%d dirty=%d
//   [NPAD] caret pos=%d line=%d col=%d
//   [NPAD] click sx=%d sy=%d pos=%d
//   [NPAD] save path=%s bytes=%d ok=%d reason=%s
//   [NPAD] open path=%s bytes=%d ok=%d reason=%s        ← ★ 第二十四批（argv[1] 载入）
//   [NPAD] msg kind=%d text=%s
//   [NPAD] frame f=%d rc=%d
//   [NPAD] exit reason=%s frames=%d keys=%d dirty=%d

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何（与内核版逐值一致，除了 DECO） ---------------- */
#define NP_W        620            /* surface 宽 = 窗口宽 */
#define NP_H        420            /* surface 高（含 25 行装饰区） */
#define NP_DECO     25             /* 合成器画标题栏的那 25 行：内容不许画进去 */
#define NP_PAD_X    10
#define NP_PAD_Y    6
#define NP_STATUS_H 20
#define NP_CAP      (256 * 1024)   /* 文本缓冲上限（mmap 来的） */
#define NP_LH       20             /* 行高 = 内核默认 em 16 + 4（见文件头第 3 条） */
#define NP_RAST_H   24             /* 单次光栅化的覆盖率盒高（>= NP_LH，缩放字号时不切顶） */
#define NP_COV_W    512            /* 覆盖率盒宽上限 = 内核 SC64_TEXT_W_MAX64 */
#define NP_IN_MAX   180            /* 单次 UTF-8 字节上限（内核硬上限 191，留余量） */
#define NP_ROW_MAX  1024           /* 一行展开后（Tab -> 4 空格）的最大字节数 */
#define NP_PATH_MAX 128
#define NP_UNTITLED "/home/vimtu/Documents/untitled.txt"

/* 客户区（surface 坐标）：内容从这里开始 */
#define NP_CLIENT_Y   NP_DECO
#define NP_CLIENT_H   (NP_H - NP_DECO)
#define NP_TX         NP_PAD_X
#define NP_TY         (NP_CLIENT_Y + NP_PAD_Y)
#define NP_AREA_H     (NP_CLIENT_H - 2 * NP_PAD_Y - NP_STATUS_H)
#define NP_STATUS_Y   (NP_CLIENT_Y + NP_CLIENT_H - NP_STATUS_H)

/* ---------------- 颜色（0xFFRRGGBB） ---------------- */
#define CO_BG         0xFFFFFFFFu
#define CO_TEXT       0xFF26262Au
#define CO_CARET      0xFF145AC8u
#define CO_STAT_BG    0xFFEEF0F4u
#define CO_STAT_LINE  0xFFCED2DAu
#define CO_STAT_TEXT  0xFF3C4048u
#define CO_HINT       0xFF82868Eu
#define CO_EMPTY      0xFF96989Eu
#define CO_MSG_BG     0xFFFFFFFFu
#define CO_MSG_SHADE  0xFFCED2DAu
#define CO_MSG_OK     0xFF145AC8u
#define CO_MSG_ERR    0xFFB02828u
#define CO_MSG_OK_BG  0xFFE4EEFCu
#define CO_MSG_ER_BG  0xFFFAEAEAu
#define CO_MSG_TEXT   0xFF28282Eu
#define CO_MSG_HINT   0xFF6E727Au

/* ---------------- 状态 ---------------- */
static uint32_t* g_px = 0;
static int  g_surf = 0, g_shm = 0, g_seat = 0;
static char* g_buf = 0;                  /* mmap 的 256 KiB+1 文本缓冲 */
static int  g_len = 0;
static int  g_dirty = 0;
static int  g_caret = 0;                 /* 字节偏移 */
static int  g_desired_col = -1;
static char g_path[NP_PATH_MAX] = {0};
static int  g_named = 0;

static int  g_top = 0;
static int  g_vis_rows = 1;
static int  g_follow = 1;
static int  g_map_dirty = 1;
static int  g_map_cpl = 0, g_map_len = -1;
static int  g_caret_row = 0, g_caret_col = 0, g_total_rows = 1;
static int  g_line_no = 1, g_col_no = 1;

static int  g_msg_kind = 0;              /* 1 = 提示  2 = 错误  3 = 确认 */
static char g_msg[160] = {0};

static int  g_adv = 8;                   /* 等宽面单字符 advance（启动时量出来） */
static int  g_cpl = 60;                  /* 客户区放得下的字符列数 */
static char g_row[NP_ROW_MAX];           /* 一行展开缓冲 */
static unsigned char g_cov[NP_COV_W * NP_RAST_H];
static struct v64_text_req g_req;

/* ================= 小工具（运行时只有 4 KiB 堆，全部静态） ================= */
static int np_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void np_scpy(char* d, const char* s, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void np_scat(char* d, const char* s, int cap) {
    int n = np_slen(d);
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    if (cap > 0) d[n] = 0;
}
/* 取路径的最后一段（文件名）。★ 第二十四批：标题栏与状态栏都要用（argv[1] 递进来的名字）。 */
static void np_path_base(const char* p, char* out, int cap) {
    if (!out || cap < 2) return;
    out[0] = 0;
    if (!p) return;
    int last = 0;
    for (int i = 0; p[i]; i++) if (p[i] == '/') last = i + 1;
    int k = 0;
    for (int i = last; p[i] && k < cap - 1; i++) out[k++] = p[i];
    out[k] = 0;
}
static void np_sdec(char* d, int cap, int v) {
    char t[16]; int k = 0;
    if (v < 0) v = 0;
    if (v == 0) t[k++] = '0';
    while (v > 0) { t[k++] = (char)('0' + (v % 10)); v /= 10; }
    int n = np_slen(d);
    while (k > 0 && n < cap - 1) d[n++] = t[--k];
    if (cap > 0) d[n] = 0;
}

/* ================= UTF-8 边界（与内核版逐式一致） ================= */
static int np_char_len(int i) {
    if (i < 0 || i >= g_len) return 1;
    const unsigned char b = (unsigned char)g_buf[i];
    int n = 1;
    if (b >= 0xC2u && b <= 0xDFu) n = 2;
    else if (b >= 0xE0u && b <= 0xEFu) n = 3;
    else if (b >= 0xF0u && b <= 0xF4u) n = 4;
    else return 1;
    int k = 1;
    for (; k < n; k++) {
        if (i + k >= g_len) return k;
        const unsigned char c = (unsigned char)g_buf[i + k];
        if (c < 0x80u || c > 0xBFu) return k;
    }
    return n;
}
static int np_prev_char(int i) {
    if (i <= 0) return 0;
    int k = i - 1;
    while (k > 0 && (i - k) < 4 && (((unsigned char)g_buf[k]) & 0xC0u) == 0x80u) k--;
    return k;
}
static int np_chars(int from, int to) {
    if (from < 0) from = 0;
    if (to > g_len) to = g_len;
    int n = 0;
    for (int i = from; i < to; i++) if ((((unsigned char)g_buf[i]) & 0xC0u) != 0x80u) n++;
    return n;
}
/* 字符串里从 off 起一个字符的字节数（只看首字节；本程序自己的缓冲，不校验续字节） */
static int np_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}

/* ================= 视觉行切分（唯一实现，与内核版同源） ================= */
static int np_row_step(int i, int cpl, int* next) {
    int j = i, n = 0;
    while (j < g_len && g_buf[j] != '\n' && n < cpl) { j += np_char_len(j); n++; }
    if (j > g_len) j = g_len;
    *next = (j < g_len && g_buf[j] == '\n') ? j + 1 : j;
    if (*next <= i) *next = i + 1;
    return j - i;
}

/* ================= caret 映射 ================= */
static void np_caret_linecol(void) {
    int line = 1, last = 0;
    for (int i = 0; i < g_caret; i++) if (g_buf[i] == '\n') { line++; last = i + 1; }
    int col = 1;
    for (int i = last; i < g_caret; i++)
        if ((((unsigned char)g_buf[i]) & 0xC0u) != 0x80u) col++;
    g_line_no = line; g_col_no = col;
}
static void np_remap(void) {
    const int cpl = g_cpl;
    if (!g_map_dirty && cpl == g_map_cpl && g_len == g_map_len) return;
    g_map_cpl = cpl; g_map_len = g_len; g_map_dirty = 0;
    if (g_caret < 0) g_caret = 0;
    if (g_caret > g_len) g_caret = g_len;
    int i = 0, row = 0, found = 0;
    g_caret_row = 0; g_caret_col = 0;
    for (;;) {
        int nx = 0;
        const int len = np_row_step(i, cpl, &nx);
        if (!found && g_caret >= i && g_caret <= i + len) {
            g_caret_row = row;
            g_caret_col = np_chars(i, g_caret);
            found = 1;
        }
        if (i >= g_len) break;
        i = nx; row++;
        if (row > g_len + 2) break;
    }
    g_total_rows = row + 1;
    np_caret_linecol();
}

/* ================= 打点 ================= */
static void np_log_caret(void) {
    np_remap();
    printf("[NPAD] caret pos=%d line=%d col=%d\n", g_caret, g_line_no, g_col_no);
}
static void np_log_edit(const char* key) {
    printf("[NPAD] edit key=%s pos=%d len=%d dirty=%d\n", key, g_caret, g_len, g_dirty ? 1 : 0);
    np_log_caret();
}

/* ================= 画布基础（全部带边界夹取） ================= */
static void np_fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > NP_W) x1 = NP_W;
    int y1 = y + h; if (y1 > NP_H) y1 = NP_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* r = g_px + (long)yy * NP_W;
        for (int xx = x0; xx < x1; xx++) r[xx] = c;
    }
}
static void np_hline(int x, int y, int w, uint32_t c) { np_fill(x, y, w, 1, c); }
static void np_vline(int x, int y, int h, uint32_t c) { np_fill(x, y, 1, h, c); }
static void np_rect(int x, int y, int w, int h, uint32_t c) {
    np_hline(x, y, w, c);
    np_hline(x, y + h - 1, w, c);
    np_vline(x, y, h, c);
    np_vline(x + w - 1, y, h, c);
}

/* ================= 文本：向内核要 8-bit 覆盖率，自己按 alpha 合成 ================= */
static int np_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > NP_IN_MAX) k = NP_IN_MAX;
    if (box > NP_COV_W) box = NP_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = NP_COV_W;
    g_req.out_w = box;
    g_req.out_h = NP_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
static inline uint32_t np_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int r = (((fg >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    const int g = (((fg >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    const int b = (((fg) & 0xFF) * a + ((dst) & 0xFF) * ia) / 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 在 (x,y) 画一段文字（左上角 = em 框顶端，与内核 font_draw_text 同锚点）。返回总宽。 */
static int np_text(int x, int y, const char* s, uint32_t color, int maxw) {
    const int n = np_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < NP_IN_MAX) {
            const int st = np_u8_step(s, off + k);
            if (k + st > NP_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int box = maxw - total;
        const int w = np_raster_chunk(s + off, k, box);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < NP_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < 0 || dy >= NP_H) continue;
            const unsigned char* rw = g_cov + ry * NP_COV_W;
            uint32_t* dr = g_px + (long)dy * NP_W;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= NP_W) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = np_blend(dr[dx], color, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}
/* 只量不画（与 np_text 同一口径）。 */
static int np_measure(const char* s, int maxw) {
    const int n = np_slen(s);
    int off = 0, total = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < NP_IN_MAX) {
            const int st = np_u8_step(s, off + k);
            if (k + st > NP_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = np_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) break;
        total += w;
        off += k;
    }
    return total;
}

/* ================= 消息框 ================= */
static void np_msg_show(int kind, const char* text) {
    g_msg_kind = kind;
    np_scpy(g_msg, text ? text : "", (int)sizeof(g_msg));
    printf("[NPAD] msg kind=%d text=%s\n", kind, g_msg);
}
static void np_msg_close(void) { g_msg_kind = 0; g_msg[0] = 0; }
static void np_draw_msg(int area_w, int area_h) {
    int bw = 400;
    if (bw > area_w - 16) bw = area_w - 16;
    if (bw < 180) bw = 180;
    const int bh = 84;
    int bx = NP_TX + (area_w - bw) / 2;
    int by = NP_TY + (area_h - bh) / 3;
    if (bx < NP_TX) bx = NP_TX;
    if (by < NP_TY) by = NP_TY;
    const uint32_t accent = (g_msg_kind == 3) ? CO_MSG_OK : CO_MSG_ERR;
    np_fill(bx + 3, by + 3, bw, bh, CO_MSG_SHADE);
    np_fill(bx, by, bw, bh, CO_MSG_BG);
    np_rect(bx, by, bw, bh, accent);
    np_fill(bx + 1, by + 1, bw - 2, 22, (g_msg_kind == 3) ? CO_MSG_OK_BG : CO_MSG_ER_BG);
    (void)np_text(bx + 10, by + 4, (g_msg_kind == 2) ? "记事本 - 错误" : "记事本", accent, bw - 20);
    (void)np_text(bx + 10, by + 34, g_msg, CO_MSG_TEXT, bw - 20);
    (void)np_text(bx + 10, by + bh - 24,
                  (g_msg_kind == 3) ? "Enter = 放弃修改并新建    Esc = 取消" : "Enter / Esc / 点击 关闭",
                  CO_MSG_HINT, bw - 20);
}

/* ================= 一行（Tab 展开成 4 空格） ================= */
static int np_row_expand(int start, int len) {
    int k = 0;
    for (int p = start; p < start + len && k < NP_ROW_MAX - 8; p++) {
        if (g_buf[p] == '\t') { g_row[k++] = ' '; g_row[k++] = ' '; g_row[k++] = ' '; g_row[k++] = ' '; }
        else g_row[k++] = g_buf[p];
    }
    g_row[k] = 0;
    return k;
}
/* 一行里"前 chars 个字符"展开后的像素宽（等宽面：列数 × advance） */
static int np_prefix_w(int start, int chars) {
    int cols = 0, i = start, n = 0;
    while (i < g_len && g_buf[i] != '\n' && n < chars) {
        if (g_buf[i] == '\t') cols += 4;
        else { if ((((unsigned char)g_buf[i]) & 0xC0u) != 0x80u) cols++; }
        i += (g_buf[i] == '\t') ? 1 : np_char_len(i);
        n++;
    }
    return cols * g_adv;
}

/* ================= 状态栏文字 ================= */
static void np_status_text(char* out, int cap) {
    out[0] = 0;
    if (g_named) {                    /* ★ 第二十四批：命名文档先报文件名（像素 + 串口都能对） */
        char b[48];
        np_path_base(g_path, b, (int)sizeof(b));
        np_scat(out, b, cap);
        np_scat(out, "  ", cap);
    }
    np_scat(out, "行 ", cap);  np_sdec(out, cap, g_line_no);
    np_scat(out, " 列 ", cap); np_sdec(out, cap, g_col_no);
    np_scat(out, "  ", cap);   np_sdec(out, cap, g_len);
    np_scat(out, " B  ", cap);
    if (g_dirty) np_scat(out, "[已修改]", cap);
    else np_scat(out, "[已保存]", cap);
}

/* ================= 整帧 ================= */
static void np_draw(void) {
    np_fill(0, NP_DECO, NP_W, NP_H - NP_DECO, CO_BG);

    np_remap();
    g_vis_rows = NP_AREA_H / NP_LH;
    if (g_vis_rows < 1) g_vis_rows = 1;
    if (g_follow) {
        if (g_caret_row < g_top) g_top = g_caret_row;
        if (g_caret_row >= g_top + g_vis_rows) g_top = g_caret_row - g_vis_rows + 1;
    }
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    if (g_top > max_top) g_top = max_top;
    if (g_top < 0) g_top = 0;

    int i = 0, row = 0, y = NP_TY;
    for (;;) {
        int nx = 0;
        const int len = np_row_step(i, g_cpl, &nx);
        if (row >= g_top) {
            if (row >= g_top + g_vis_rows) break;
            if (len > 0) {
                (void)np_row_expand(i, len);
                (void)np_text(NP_TX, y, g_row, CO_TEXT, NP_W - 2 * NP_PAD_X);
            }
            if (row == g_caret_row) {
                const int x = NP_TX + np_prefix_w(i, g_caret_col);
                np_vline(x, y + 1, NP_LH - 3, CO_CARET);
                np_vline(x + 1, y + 1, NP_LH - 3, CO_CARET);
            }
            y += NP_LH;
        }
        if (i >= g_len) break;
        i = nx; row++;
        if (row > g_len + 2) break;
    }
    if (g_len == 0 && row == 0) {
        (void)np_text(NP_TX, NP_TY, "（空文档 —— 直接输入即可开始编辑）", CO_EMPTY, NP_W - 2 * NP_PAD_X);
    }

    /* ---- 状态栏 ---- */
    np_fill(0, NP_STATUS_Y, NP_W, NP_STATUS_H, CO_STAT_BG);
    np_hline(0, NP_STATUS_Y, NP_W, CO_STAT_LINE);
    char sb[128];
    np_status_text(sb, (int)sizeof(sb));
    const int sw = np_text(NP_TX, NP_STATUS_Y + 4, sb, CO_STAT_TEXT, 400);
    {
        const char* hint = "Ctrl+S 保存  -  Ctrl+N 新建";
        const int hw = np_measure(hint, 400);
        if (NP_TX + sw + 16 + hw < NP_W - NP_PAD_X)
            (void)np_text(NP_W - NP_PAD_X - hw, NP_STATUS_Y + 4, hint, CO_HINT, 400);
    }

    if (g_msg_kind) np_draw_msg(NP_W - 2 * NP_PAD_X, NP_AREA_H);
}

static int np_submit(int f) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, NP_W, NP_H);
    const int rc = wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    if (f <= 3 || (f % 25) == 0) printf("[NPAD] frame f=%d rc=%d\n", f, rc);
    return rc;
}

/* ================= 文本操作（与内核版同源） ================= */
static int np_insert_bytes(const char* src, int n) {
    if (n <= 0) return 0;
    if (g_len + n > NP_CAP) return -1;
    for (int k = g_len; k > g_caret; k--) g_buf[k + n - 1] = g_buf[k - 1];
    for (int k = 0; k < n; k++) g_buf[g_caret + k] = src[k];
    g_len += n;
    g_caret += n;
    g_buf[g_len] = 0;
    g_dirty = 1; g_map_dirty = 1; g_follow = 1; g_desired_col = -1;
    return 0;
}
static void np_delete_range(int a, int b) {
    if (a < 0) a = 0;
    if (b > g_len) b = g_len;
    if (b <= a) return;
    const int n = b - a;
    for (int k = a; k + n <= g_len; k++) g_buf[k] = g_buf[k + n];
    g_len -= n;
    if (g_caret >= b) g_caret -= n;
    else if (g_caret > a) g_caret = a;
    g_buf[g_len] = 0;
    g_dirty = 1; g_map_dirty = 1; g_follow = 1; g_desired_col = -1;
}
static int np_offset_in_line(int start, int chars) {
    int i = start, n = 0;
    if (i < 0) i = 0;
    while (i < g_len && g_buf[i] != '\n' && n < chars) { i += np_char_len(i); n++; }
    return i;
}
static int np_line_start(int pos) {
    int ls = 0;
    if (pos > g_len) pos = g_len;
    for (int i = 0; i < pos; i++) if (g_buf[i] == '\n') ls = i + 1;
    return ls;
}
static int np_line_end(int pos) {
    int le = (pos < 0) ? 0 : pos;
    while (le < g_len && g_buf[le] != '\n') le++;
    return le;
}
static void np_move_vert(int dir) {
    const int ls = np_line_start(g_caret);
    const int cur_col = np_chars(ls, g_caret);
    if (g_desired_col < 0) g_desired_col = cur_col;
    int target;
    if (dir > 0) {
        const int le = np_line_end(g_caret);
        if (le >= g_len) return;
        target = np_offset_in_line(le + 1, g_desired_col);
    } else {
        if (ls <= 0) return;
        const int pstart = np_line_start(ls - 1);
        target = np_offset_in_line(pstart, g_desired_col);
    }
    g_caret = target;
    g_map_dirty = 1; g_follow = 1;
}
static void np_caret_move(int to) {
    if (to < 0) to = 0;
    if (to > g_len) to = g_len;
    g_caret = to;
    g_desired_col = -1;
    g_map_dirty = 1; g_follow = 1;
}

/* ================= 存盘（ring-3：open/write/close） ================= */
static void np_save(void) {
    char path[NP_PATH_MAX];
    np_scpy(path, g_named ? g_path : NP_UNTITLED, (int)sizeof(path));
    const char* reason = "none";
    int ok = 0, wrote = 0;

    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) reason = "io";
    else {
        while (wrote < g_len) {
            const int rc = (int)write(fd, g_buf + wrote, (unsigned)(g_len - wrote));
            if (rc <= 0) { reason = "io"; break; }
            wrote += rc;
        }
        (void)close(fd);
    }
    ok = (reason[0] == 'n' && wrote == g_len) ? 1 : 0;
    if (ok) {
        g_dirty = 0;
        if (!g_named) { np_scpy(g_path, path, (int)sizeof(g_path)); g_named = 1; }
        np_msg_show(1, "已保存。");
    } else {
        np_msg_show(2, "保存失败：路径失效、卷只读或写盘出错。");
    }
    printf("[NPAD] save path=%s bytes=%d ok=%d reason=%s\n", path, wrote, ok, reason);
}
/* ================= 打开（ring-3：argv[1] 指定的文本文件） ================= */
/* 为什么这么写：ring-3 没有 fs64_*，只能用自有 ABI 的只读 open(6)/read(7)/close(8)，
   与 /bin/viewer 完全同一条（user/viewer/viewer.c:449 起）。**不向内核要任何新接口。** */
/* 标题栏：命名文档显示「文件名 - 记事本」，未命名仍是「记事本」。
   （标题会进 [DOCK64] ext-add title=…，是"路径真的递到了应用"的串口证据之一。） */
static void np_title(char* out, int cap) {
    if (!out || cap < 2) return;
    out[0] = 0;
    if (!g_named) { np_scat(out, "记事本", cap); return; }
    char b[48];
    np_path_base(g_path, b, (int)sizeof(b));
    np_scat(out, b, cap);
    np_scat(out, " - 记事本", cap);
}
/* 读进 g_buf（上限 NP_CAP = 256 KiB）。返回 0 = 读成功，-1 = 打不开/读出错。
   ★ 打点契约（验收按这一行 grep，格式别改）：
   [NPAD] open path=%s bytes=%d ok=%d reason=%s     reason ∈ none|trunc|open|io|nopath */
static int np_open_path(const char* p) {
    g_len = 0;
    if (g_buf) g_buf[0] = 0;
    if (!p || !p[0]) {
        printf("[NPAD] open path=- bytes=0 ok=0 reason=nopath\n");
        return -1;
    }
    const int fd = open(p, O_RDONLY);
    if (fd < 0) {
        printf("[NPAD] open path=%s bytes=0 ok=0 reason=open\n", p);
        return -1;
    }
    const char* reason = "none";
    int got = 0;
    while (got < NP_CAP) {
        const int rc = (int)read(fd, g_buf + got, (unsigned)(NP_CAP - got));
        if (rc < 0) { reason = "io"; break; }
        if (rc == 0) break;
        got += rc;
    }
    (void)close(fd);
    if (got >= NP_CAP) reason = "trunc";     /* 截断是**如实**报，不假装读完 */
    g_len = got;
    if (g_buf) g_buf[g_len] = 0;
    np_scpy(g_path, p, (int)sizeof(g_path));
    g_named = 1;
    g_caret = 0; g_desired_col = -1; g_dirty = 0;
    g_top = 0; g_follow = 1; g_map_dirty = 1; g_msg_kind = 0;
    const int ok = (reason[0] == 'n' || reason[0] == 't') ? 1 : 0;
    printf("[NPAD] open path=%s bytes=%d ok=%d reason=%s\n", p, g_len, ok, reason);
    return ok ? 0 : -1;
}
static void np_new_doc(void) {
    g_len = 0; if (g_buf) g_buf[0] = 0;
    g_caret = 0; g_desired_col = -1; g_dirty = 0;
    g_path[0] = 0; g_named = 0;
    g_top = 0; g_follow = 1; g_map_dirty = 1; g_msg_kind = 0;
}

/* ================= 输入 ================= */
static void np_wheel(int dz) {
    np_remap();
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    int kk = g_top - dz * 3;
    if (kk < 0) kk = 0;
    if (kk > max_top) kk = max_top;
    if (kk == g_top) return;
    g_top = kk;
    g_follow = 0;
}
static void np_page(int dir) {
    np_remap();
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    const int step = (g_vis_rows > 1) ? (g_vis_rows - 1) : 1;
    int kk = g_top + dir * step;
    if (kk < 0) kk = 0;
    if (kk > max_top) kk = max_top;
    g_top = kk;
    g_follow = 0;
    np_log_edit(dir > 0 ? "pgdn" : "pgup");
}
/* 点击定位 caret（sx/sy = surface 局部坐标，含 25 行装饰区） */
static void np_click(int sx, int sy) {
    if (g_msg_kind) { np_msg_close(); return; }
    const int ccy = sy - NP_CLIENT_Y;
    if (ccy < NP_PAD_Y || ccy >= NP_PAD_Y + NP_AREA_H) return;
    const int row = g_top + (ccy - NP_PAD_Y) / NP_LH;
    if (row < 0) return;
    np_remap();
    int i = 0, r = 0;
    for (;;) {
        int nx = 0;
        (void)np_row_step(i, g_cpl, &nx);
        if (r >= row || i >= g_len) break;
        i = nx; r++;
        if (r > g_len + 2) break;
    }
    const int chars = (sx - NP_PAD_X) / g_adv;
    np_caret_move(np_offset_in_line(i, chars > 0 ? chars : 0));
    printf("[NPAD] click sx=%d sy=%d pos=%d\n", sx, sy, g_caret);
    np_log_caret();
}

/* Ctrl 组合键：内核把 Ctrl+字母折成控制码（0x13/0x0E），seat 路也可能只给 's' + mods=CTRL
   —— 两条都收，并在 [NPAD] key 里如实打出真实 code/mods（取证用，别删）。 */
static void np_key(unsigned code, unsigned mods) {
    const int ctrl = (mods & V64_EV_MOD_CTRL) != 0;
    printf("[NPAD] key code=0x%x mods=0x%x\n", code, mods);
    if (g_msg_kind) {
        const int kind = g_msg_kind;
        np_msg_close();
        if (kind == 3 && (code == '\n' || code == '\r')) np_new_doc();
        return;
    }
    np_remap();

    if (code == 0x13u || (ctrl && (code == 's' || code == 'S'))) { np_save(); return; }
    if (code == 0x0Eu || (ctrl && (code == 'n' || code == 'N')) || code == V64_KEY_F2) {
        if (g_dirty && g_len > 0) { np_msg_show(3, "放弃未保存的修改，新建一个文档？"); return; }
        np_new_doc();
        return;
    }
    if (code == 0x08u || code == 0x7Fu) {
        if (g_caret > 0) { np_delete_range(np_prev_char(g_caret), g_caret); np_log_edit("back"); }
        return;
    }
    if (code == V64_KEY_DELETE) {
        if (g_caret < g_len) { np_delete_range(g_caret, g_caret + np_char_len(g_caret)); np_log_edit("del"); }
        return;
    }
    if (code == '\n' || code == '\r') {
        if (np_insert_bytes("\n", 1) != 0) { np_msg_show(2, "文档已满（256 KiB 上限）。"); return; }
        np_log_edit("enter");
        return;
    }
    if (code == '\t') {
        if (np_insert_bytes("    ", 4) != 0) { np_msg_show(2, "文档已满（256 KiB 上限）。"); return; }
        np_log_edit("tab");
        return;
    }
    if (code == V64_KEY_LEFT)  { np_caret_move(np_prev_char(g_caret)); np_log_edit("left"); return; }
    if (code == V64_KEY_RIGHT) { if (g_caret < g_len) np_caret_move(g_caret + np_char_len(g_caret)); np_log_edit("right"); return; }
    if (code == V64_KEY_UP)    { np_move_vert(-1); np_log_edit("up"); return; }
    if (code == V64_KEY_DOWN)  { np_move_vert(1);  np_log_edit("down"); return; }
    if (code == V64_KEY_HOME)  { np_caret_move(ctrl ? 0 : np_line_start(g_caret)); np_log_edit("home"); return; }
    if (code == V64_KEY_END)   { np_caret_move(ctrl ? g_len : np_line_end(g_caret)); np_log_edit("end"); return; }
    if (code == V64_KEY_PAGEUP)   { np_page(-1); return; }
    if (code == V64_KEY_PAGEDOWN) { np_page(1);  return; }
    if (code == V64_KEY_ESC) return;
    if (ctrl || (mods & V64_EV_MOD_ALT)) return;            /* 其余组合键不当可打印字符 */

    if ((code >= 0x20u && code < 0x7Fu) || (code >= 0x80u && code <= 0xF4u)) {
        const char ch = (char)(unsigned char)code;
        if (np_insert_bytes(&ch, 1) != 0) { np_msg_show(2, "文档已满（256 KiB 上限）。"); return; }
        np_log_edit("ins");
    }
}

int main(int argc, char** argv) {
    /* 第一条 [NPAD] ver=1 等列宽量完、视口算完再打（见下方），这里不重复 */

    /* 文本缓冲走 mmap（运行时堆只有 4 KiB） */
    void* bv = mmap(0, (unsigned long)NP_CAP + 4096ul, 3, 0x22, -1, 0);
    if (!bv) { printf("[NPAD] FAILED mmap buf\n"); return 1; }
    g_buf = (char*)bv;
    g_buf[0] = 0;
    /* ★ 第二十四批：argv[1] = 要打开的文本文件（资源管理器双击递进来的绝对路径）。
       argc < 2 时行为与第二十一批**逐字一致**（空文档，Ctrl+S 落 NP_UNTITLED）。
       为什么放在建 surface 之前：标题栏要用文件名（见下面的 np_title），
       而 g_adv 还没量出来不影响读文件（读文件不碰折行）。 */
    if (argc >= 2 && argv && argv[1] && argv[1][0]) (void)np_open_path(argv[1]);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(NP_W, NP_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(NP_W * NP_H * 4));
    printf("[NPAD] seat=%d surf=%d shm=%d bytes=%d\n", g_seat, g_surf, g_shm, NP_W * NP_H * 4);
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) { printf("[NPAD] FAILED seat/surface/shm\n"); return 1; }

    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(NP_W * NP_H * 4), &va) != 0 || !va) {
        printf("[NPAD] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    char ttl[80];
    np_title(ttl, (int)sizeof(ttl));
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, ttl);
    (void)wl_surface_set_app(g_surf, "files");
    printf("[NPAD] map va=0x%x deco=%d w=%d h=%d\n", (unsigned)(unsigned long)va, NP_DECO, NP_W, NP_H);

    /* 列宽不猜：量出等宽面真实 advance（内核版 np_adv() 的同一口径） */
    g_adv = np_measure("MMMMMMMMMM", NP_COV_W) / 10;
    if (g_adv < 4) g_adv = 8;
    g_cpl = (NP_W - 2 * NP_PAD_X) / g_adv;
    if (g_cpl < 20) g_cpl = 20;
    if (g_cpl > 200) g_cpl = 200;
    g_map_dirty = 1;
    np_remap();
    printf("[NPAD] ver=1 pid=%d cap=%d adv=%d lh=%d cpl=%d rows=%d\n",
           getpid(), NP_CAP, g_adv, NP_LH, g_cpl, g_total_rows);

    np_draw();
    (void)np_submit(1);

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    int f = 1, keys = 0, presses = 0;
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) { printf("[NPAD] dispatch rc=%d\n", n); break; }
        int dirty = 0;
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ 第二十四批（真缺陷，本轮端到端抓到）：CLOSE 是**控制类事件**——按
               kernel/wl64.cpp:1369 的 v0.14.1「B6」契约，控制类事件的 se.surf **恒为 0**
               （只有 x/y 是几何量：CLOSE = 窗口位置、RESIZE = 新宽高），内核把窗口从屏上摘掉
               之后才把 type=7 投给拥有者。所以这里**不能**再要求 `e->surf == g_surf`：
               旧写法（第二十一批搬过来时的）实测后果是——点关闭按钮窗口消失了，但
               `[NPAD] exit` 一行都没有、进程永远留在 dispatch 循环里（窗口与进程双泄漏）。
               一条 type=7 的语义就是"你的窗口被关了"。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[NPAD] exit reason=close frames=%d keys=%d presses=%d dirty=%d\n",
                       f, keys, presses, g_dirty ? 1 : 0);
                return 0;
            }
            if (e->ev.type == V64_EV_KEY_DOWN) {
                if (e->surf == 0 || e->surf == (uint32_t)g_surf) {
                    keys++;
                    np_key(e->ev.code, e->ev.mods);
                    dirty = 1;
                }
                continue;
            }
            if (e->surf != (uint32_t)g_surf || !e->inside) continue;
            if (e->ev.type == V64_EV_MOUSE_DOWN && (e->ev.code & V64_EV_BTN_LEFT)) {
                presses++;
                np_click(e->sx, e->sy);
                dirty = 1;
            } else if (e->ev.type == V64_EV_WHEEL) {
                np_wheel(e->ev.dy);
                dirty = 1;
            }
        }
        if (dirty) { f++; np_draw(); (void)np_submit(f); }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[NPAD] exit reason=loop frames=%d keys=%d presses=%d dirty=%d\n",
           f, keys, presses, g_dirty ? 1 : 0);
    return 0;
}
