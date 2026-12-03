// notepad64.cpp - 内核内 GUI 记事本（文本编辑器）
//
// 为什么要这个模块：双击文本文件过去进的是 explorer64.cpp 的**只读预览**（prev_draw 只画不编辑、
//   缓冲 16 KiB、超过即截断），用户拍的需求原文是"把文本查看器升级为文本编辑器（类似于 windows 的
//   记事本）" —— 也就是要能改、能存。预览那一套**原样保留**作为回退路径（本文件一个字都不改
//   explorer 的 prev_* 静态函数），这里独立实现一个编辑模型。
//
// 编辑模型（v1，记本级，不是 IDE）：
//   * 单缓冲 256 KiB（g_buf 在 .bss，不进内核镜像），g_len / g_dirty / g_caret（**字节**偏移）；
//   * caret 的"列"按**字符**算（UTF-8 前导字节计数），Backspace/Delete/左右键都落在**完整字符**
//     边界上 —— 半个汉字永远不会被删掉；
//   * 视口按"视觉行"滚动（视觉行 = 一个逻辑行按客户区列数 cpl 折行后的一段）。g_top 是视口第一
//     个视觉行的行号；改字/移光标时 g_follow = 1（视口跟着 caret 走），滚轮/翻页把它置 0（用户自己
//     滚到哪就停在哪）。视觉行切分的唯一实现是 np_row_step()，行数统计、绘制、caret 定位全走它。
//   * 不做选中/剪贴板/撤销 —— 记事本一级的最小集（如实标注为未做项）。
//
// 打点见 notepad64.h 顶部（格式勿改，每行一次 write）。
#include <stdint.h>
#include "notepad64.h"
#include "gui64.h"
#include "fb.h"
#include "font.h"
#include "input.h"       // KBD_KEY_* / kbd_ctrl_pressed
#include "debug64.h"
#include "fs64.h"
#include "vfs64.h"
#include "startmenu64.h" // p2ui_text_w64 / p2ui_line_h64（与预览同一套字体度量口径）

// ==================== 参数 ====================
#define NP_CAP       (256 * 1024)          // 文本缓冲上限（字节）
#define NP_CHUNK     32768                 // 保存分块大小（字节）
#define NP_ROW_TMP   1608                  // 一行折行后的最大字节数（cpl<=400 字符，Tab 展开 x4）
#define NP_UNTITLED  "/home/vimtu/Documents/untitled.txt"
#define NP_WIN_W     620
#define NP_WIN_H     420
#define NP_PAD_X     10
#define NP_PAD_Y     6
#define NP_STATUS_H  20
#define NP_SLOTS     32                    // 把 Window* 换成 window_id 时的搜索上界（gui64 MAX_WINS=16）
#define NP_UNTITLED_DIR "/home/vimtu/Documents"       // 未命名文档的落点目录（不存在就逐级建）
// 方向键键码（kernel/input.cpp 的 NAV_* 口径；input.h 只公开了 0xF5..0xFA 这一段）
#define NP_KEY_LEFT  0xFBu
#define NP_KEY_RIGHT 0xFCu
#define NP_KEY_UP    0xFDu
#define NP_KEY_DOWN  0xFEu

// ==================== 状态（全部静态，放 .bss）====================
static char   g_buf[NP_CAP + 1];             // 文本（永不越界：g_buf[len] = 0）
static int    g_len = 0;
static int    g_dirty = 0;                   // 1 = 有未保存修改
static int    g_caret = 0;                   // 字节偏移
static int    g_desired_col = -1;            // ↑↓ 的"想去的列"（字符列；-1 = 按当前列重取）
static char   g_path[VFS64_PATH_MAX] = {0};  // 空 = 未命名
static int    g_named = 0;
static int    g_vol = -1;                    // 打开时的卷号（保存写回同一个卷）
static int    g_ro = 0;                      // 1 = 卷只读（FAT32/光盘）—— 状态栏与保存用
static Window* g_win = nullptr;

static int    g_top = 0;                     // 视口第一视觉行
static int    g_vis_rows = 1;                // 可见视觉行数（每帧算）
static int    g_follow = 1;                  // 1 = 视口跟随 caret
static int    g_map_dirty = 1;
static int    g_map_cpl = 0, g_map_len = -1;
static int    g_caret_row = 0, g_caret_col = 0, g_total_rows = 1;
static int    g_line_no = 1, g_col_no = 1;   // 逻辑行/列（1 起，列按字符）

// 消息框（记事本自己的"弹窗"：画在客户区中央；Enter/Esc/点击关闭）
//   1 = 提示  2 = 错误  3 = 确认（Ctrl+N 丢弃修改）
static int    g_msg_kind = 0;
static char   g_msg[160] = {0};

static char   g_row_tmp[NP_ROW_TMP];         // 一行绘制缓冲

// ==================== 小工具（内核里没有 libc）====================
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
static void np_sdec(char* d, int cap, int v) {          // 十进制追加（负数按 0）
    char t[16]; int k = 0;
    if (v < 0) v = 0;
    if (v == 0) t[k++] = '0';
    while (v > 0) { t[k++] = (char)('0' + (v % 10)); v /= 10; }
    int n = np_slen(d);
    while (k > 0 && n < cap - 1) d[n++] = t[--k];
    if (cap > 0) d[n] = 0;
}
static const char* np_base(const char* p) {             // 路径最后一段
    const char* b = p;
    for (const char* s = p; s && *s; s++) if (*s == '/') b = s + 1;
    return b;
}

// ==================== UTF-8 边界 ====================
// 位置 i 处一个"完整字符"的字节数（>= 1）：首字节非法/续字节一律当 1，绝不越过 g_len。
static int np_char_len(int i) {
    if (i < 0 || i >= g_len) return 1;
    const uint8_t b = (uint8_t)g_buf[i];
    int n = 1;
    if (b >= 0xC2u && b <= 0xDFu) n = 2;
    else if (b >= 0xE0u && b <= 0xEFu) n = 3;
    else if (b >= 0xF0u && b <= 0xF4u) n = 4;
    else return 1;
    int k = 1;
    for (; k < n; k++) {
        if (i + k >= g_len) return k;                    // 截断的半个字符：只吃已有的
        const uint8_t c = (uint8_t)g_buf[i + k];
        if (c < 0x80u || c > 0xBFu) return k;            // 续字节坏了：停在这里
    }
    return n;
}
// i 之前一个完整字符的起点（Backspace / ← 用）
static int np_prev_char(int i) {
    if (i <= 0) return 0;
    int k = i - 1;
    while (k > 0 && (i - k) < 4 && (((uint8_t)g_buf[k]) & 0xC0u) == 0x80u) k--;
    return k;
}
// [from,to) 里的**字符**数（只数前导字节）
static int np_chars(int from, int to) {
    if (from < 0) from = 0;
    if (to > g_len) to = g_len;
    int n = 0;
    for (int i = from; i < to; i++) if ((((uint8_t)g_buf[i]) & 0xC0u) != 0x80u) n++;
    return n;
}

// ==================== 视觉行切分（唯一实现）====================
// 从 i 起走一个视觉行：遇 '\n' 断行，或满 cpl 个字符折行。返回该行字节长度，*next = 下一行起点。
static int np_row_step(int i, int cpl, int* next) {
    int j = i, n = 0;
    while (j < g_len && g_buf[j] != '\n' && n < cpl) { j += np_char_len(j); n++; }
    if (j > g_len) j = g_len;
    *next = (j < g_len && g_buf[j] == '\n') ? j + 1 : j;
    if (*next <= i) *next = i + 1;                       // 防御：绝不原地踏步
    return j - i;
}
static int np_line_h(void) {
    int lh = p2ui_line_h64();
    if (lh < 12) lh = font_line_height();
    if (lh < 12) lh = 16;
    if (lh > 32) lh = 32;
    return lh;
}
static int np_adv(void) {
    int adv = p2ui_text_w64("MMMMMMMMMM") / 10;
    if (adv < 4) adv = 8;
    return adv;
}
// 客户区放得下的字符列数（与预览 prev_cpl 同一口径，但在本文件独立实现）
static int np_cpl(const Window* w) {
    if (!w) return 80;
    int cpl = (w->client_w - 2 * NP_PAD_X) / np_adv();
    if (cpl < 20) cpl = 20;
    if (cpl > 400) cpl = 400;
    return cpl;
}

// ==================== caret 映射（视觉行 / 逻辑行列）====================
static void np_caret_linecol(void) {
    int line = 1, last = 0;
    for (int i = 0; i < g_caret; i++) if (g_buf[i] == '\n') { line++; last = i + 1; }
    int col = 1;
    for (int i = last; i < g_caret; i++)
        if ((((uint8_t)g_buf[i]) & 0xC0u) != 0x80u) col++;
    g_line_no = line; g_col_no = col;
}
static void np_remap(const Window* w) {
    const int cpl = np_cpl(w);
    if (!g_map_dirty && cpl == g_map_cpl && g_len == g_map_len) return;
    g_map_cpl = cpl; g_map_len = g_len; g_map_dirty = 0;
    if (g_caret < 0) g_caret = 0;
    if (g_caret > g_len) g_caret = g_len;
    int i = 0, row = 0;
    bool found = false;
    g_caret_row = 0; g_caret_col = 0;
    for (;;) {
        int nx = 0;
        const int len = np_row_step(i, cpl, &nx);
        if (!found && g_caret >= i && g_caret <= i + len) {
            g_caret_row = row;
            g_caret_col = np_chars(i, g_caret);
            found = true;
        }
        if (i >= g_len) break;
        i = nx; row++;
        if (row > g_len + 2) break;                      // 防御：不可能发生
    }
    g_total_rows = row + 1;
    np_caret_linecol();
}

// ==================== 打点（每行一次 write）====================
static void np_log_caret(void) {
    np_remap(g_win);                                     // 先把 caret 的行/列算到最新（改字后立刻打点）
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] caret pos=");
    dbg64_dec((uint64_t)g_caret);
    dbg64_str(" line=");
    dbg64_dec((uint64_t)g_line_no);
    dbg64_str(" col=");
    dbg64_dec((uint64_t)g_col_no);
    dbg64_nl();
    dbg64_line_end64();
}
static void np_log_edit(const char* key) {
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] edit key=");
    dbg64_str(key);
    dbg64_str(" pos=");
    dbg64_dec((uint64_t)g_caret);
    dbg64_str(" len=");
    dbg64_dec((uint64_t)g_len);
    dbg64_str(" dirty=");
    dbg64_dec(g_dirty ? 1u : 0u);
    dbg64_nl();
    dbg64_line_end64();
    np_log_caret();
}
static void np_log_new(void) {
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] new cap=");
    dbg64_dec((uint64_t)NP_CAP);
    dbg64_nl();
    dbg64_line_end64();
}
static void np_log_open(const char* path, int bytes, int lines, int ok) {
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] open path=");
    dbg64_str(path ? path : "-");
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)(bytes < 0 ? 0 : bytes));
    dbg64_str(" lines=");
    dbg64_dec((uint64_t)(lines < 0 ? 0 : lines));
    dbg64_str(" ok=");
    dbg64_dec(ok ? 1u : 0u);
    dbg64_nl();
    dbg64_line_end64();
}
static void np_log_too_large(const char* path, int bytes) {
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] too large path=");
    dbg64_str(path ? path : "-");
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)(bytes < 0 ? 0 : bytes));
    dbg64_str(" cap=");
    dbg64_dec((uint64_t)NP_CAP);
    dbg64_nl();
    dbg64_line_end64();
}
static void np_log_save(const char* path, int ok, const char* reason) {
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] save path=");
    dbg64_str(path ? path : "-");
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)g_len);
    dbg64_str(" ok=");
    dbg64_dec(ok ? 1u : 0u);
    dbg64_str(" reason=");
    dbg64_str(reason ? reason : "none");
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 标题 / 状态栏 ====================
static void np_title(void) {
    if (!gui64_window_alive(g_win)) return;
    char t[64];
    t[0] = 0;
    if (g_dirty) np_scat(t, "*", (int)sizeof(t));
    np_scat(t, g_named ? np_base(g_path) : gui64_tr("Untitled", "无标题"), (int)sizeof(t));
    np_scat(t, gui64_tr(" - Notepad", " - 记事本"), (int)sizeof(t));
    gui64_set_title(g_win, t);                            // gui64 只留 31 字节，够用（名字段 <=31）
}
static void np_status_text(char* out, int cap) {
    out[0] = 0;
    np_scat(out, gui64_tr("Line ", "行 "), cap);
    np_sdec(out, cap, g_line_no);
    np_scat(out, gui64_tr("  Col ", " 列 "), cap);
    np_sdec(out, cap, g_col_no);
    np_scat(out, "  ", cap);
    np_sdec(out, cap, g_len);
    np_scat(out, " B  ", cap);
    if (g_dirty) np_scat(out, gui64_tr("[modified]", "[已修改]"), cap);
    else if (g_ro) np_scat(out, gui64_tr("[read-only]", "[只读]"), cap);
    else np_scat(out, gui64_tr("[saved]", "[已保存]"), cap);
}

// ==================== 消息框 ====================
static void np_msg_show(int kind, const char* text) {
    g_msg_kind = kind;
    np_scpy(g_msg, text ? text : "", (int)sizeof(g_msg));
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void np_msg_close(void) {
    g_msg_kind = 0;
    g_msg[0] = 0;
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void np_text_clip(int x, int y, const char* s, uint32_t fg, int maxw) {
    char b[200];
    int i = 0;
    for (; s && s[i] && i < (int)sizeof(b) - 1; i++) b[i] = s[i];
    b[i] = 0;
    font_select(2);
    while (i > 0 && font_text_width(b) > maxw) b[--i] = 0;
    if (b[0]) font_draw_text(x, y, b, fg);
}
static void np_draw_msg(int tx, int ty, int area_w, int area_h) {
    int bw = 400;
    if (bw > area_w - 16) bw = area_w - 16;
    if (bw < 180) bw = 180;
    const int bh = 84;
    int bx = tx + (area_w - bw) / 2;
    int by = ty + (area_h - bh) / 3;
    if (bx < tx) bx = tx;
    if (by < ty) by = ty;
    const uint32_t accent = (g_msg_kind == 3) ? rgb(20, 90, 200) : rgb(176, 40, 40);
    fb_fill_rect(bx + 3, by + 3, bw, bh, rgb(206, 210, 218));      // 底板（"阴影"）
    fb_fill_rect(bx, by, bw, bh, rgb(255, 255, 255));
    fb_draw_rect(bx, by, bw, bh, accent);
    fb_fill_rect(bx + 1, by + 1, bw - 2, 22, (g_msg_kind == 3) ? rgb(228, 238, 252) : rgb(252, 234, 234));
    np_text_clip(bx + 10, by + 6,
                 (g_msg_kind == 2) ? gui64_tr("Notepad - error", "记事本 - 错误")
                                   : gui64_tr("Notepad", "记事本"),
                 accent, bw - 20);
    np_text_clip(bx + 10, by + 34, g_msg, rgb(40, 40, 46), bw - 20);
    np_text_clip(bx + 10, by + bh - 22,
                 (g_msg_kind == 3)
                     ? gui64_tr("Enter = discard and start new   Esc = cancel",
                                "Enter = 放弃修改并新建    Esc = 取消")
                     : gui64_tr("Enter / Esc / click to close", "Enter / Esc / 点击 关闭"),
                 rgb(110, 114, 122), bw - 20);
}

// ==================== 文本操作 ====================
static int np_insert_bytes(const char* src, int n) {     // 成功 0 / 满 -1
    if (n <= 0) return 0;
    if (g_len + n > NP_CAP) return -1;                   // 如实拒绝（绝不截断）
    for (int k = g_len; k > g_caret; k--) g_buf[k + n - 1] = g_buf[k - 1];
    for (int k = 0; k < n; k++) g_buf[g_caret + k] = src[k];
    g_len += n;
    g_caret += n;
    g_buf[g_len] = 0;
    g_dirty = 1; g_map_dirty = 1; g_follow = 1; g_desired_col = -1;
    return 0;
}
static void np_delete_range(int a, int b) {              // 删 [a,b)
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
// 某逻辑行（起点 start）里"第 chars 个字符处"的字节偏移（不够就停在行尾/文末）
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
// ↑↓：按**逻辑行**移动，尽量保持"想要的列"（字符列）
static void np_move_vert(int dir) {
    const int ls = np_line_start(g_caret);
    const int cur_col = np_chars(ls, g_caret);
    if (g_desired_col < 0) g_desired_col = cur_col;
    int target;
    if (dir > 0) {
        const int le = np_line_end(g_caret);
        if (le >= g_len) return;                         // 已是最后一行
        target = np_offset_in_line(le + 1, g_desired_col);
    } else {
        if (ls <= 0) return;                             // 已是第一行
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

// ==================== 保存 ====================
static int np_ensure_dir(const char* dir) {              // 逐级建目录（已存在当成功）
    char tmp[VFS64_PATH_MAX];
    np_scpy(tmp, dir, (int)sizeof(tmp));
    for (int i = 1; tmp[i]; i++) {
        if (tmp[i] != '/') continue;
        tmp[i] = 0;
        Fs64Stat64 st;
        if (fs64_stat64(g_vol, tmp, &st) != 0) (void)fs64_mkdir64(g_vol, tmp);
        else if (st.type != VFS64_TYPE_DIR) return -1;
        tmp[i] = '/';
    }
    Fs64Stat64 st;
    if (fs64_stat64(g_vol, tmp, &st) == 0) return (st.type == VFS64_TYPE_DIR) ? 0 : -1;
    return (fs64_mkdir64(g_vol, tmp) == 0) ? 0 : -1;
}

// Ctrl+S / 未命名文档的"另存为"：分块写回原路径。所有失败都**明确报**（弹窗 + 打点）。
static void np_save(void) {
    char path[VFS64_PATH_MAX];
    np_scpy(path, g_named ? g_path : NP_UNTITLED, (int)sizeof(path));
    int vol = (g_vol >= 0) ? g_vol : fs64_current_vol64();
    const char* reason = "none";
    int ok = 0;

    if (vol < 0) reason = "io";
    else if (fs64_is_readonly64(vol)) reason = "readonly";
    else if (g_len > NP_CAP) reason = "too-large";
    else {
        if (!g_named) {                                  // 未命名：先保证 /home/vimtu/Documents 在
            if (np_ensure_dir(NP_UNTITLED_DIR) != 0) reason = "io";
        }
        if (reason[0] == 'n') {                          // 空间预检（只读卷已在上面拦掉）
            Fs64Stat64 st;
            const bool exists = (fs64_stat64(vol, path, &st) == 0);
            if (exists && st.type != VFS64_TYPE_FILE) reason = "io";
            else {
                uint32_t fb = 0, fby = 0;
                const uint32_t need = vfs64_blocks_for_bytes64((uint32_t)g_len) + 1u;
                if (fs64_free64(vol, &fb, &fby, nullptr) == 0 && fb < need) reason = "space";
            }
        }
        if (reason[0] == 'n') {                          // 目标不存在就先建空文件（父目录必须已在）
            Fs64Stat64 st;
            if (fs64_stat64(vol, path, &st) == 0) {
                if (st.type != VFS64_TYPE_FILE) reason = "io";
            } else if (fs64_create64(vol, path) != 0) {
                reason = "io";
            }
        }
        for (uint32_t off = 0; reason[0] == 'n' && (int)off < g_len; ) {
            uint32_t want = (uint32_t)g_len - off;
            if (want > (uint32_t)NP_CHUNK) want = (uint32_t)NP_CHUNK;
            const int rc = fs64_write_at64(vol, path, off, g_buf + off, want);
            if (rc != 0) { reason = (rc == -FS64_EROFS) ? "readonly" : "io"; break; }
            off += want;
        }
        if (reason[0] == 'n') {
            const int rc = fs64_truncate64(vol, path, (uint32_t)g_len);
            if (rc != 0) reason = (rc == -FS64_EROFS) ? "readonly" : "io";
        }
    }

    ok = (reason[0] == 'n') ? 1 : 0;
    if (ok) {
        g_dirty = 0;
        g_ro = fs64_is_readonly64(vol) ? 1 : 0;
        if (!g_named) { np_scpy(g_path, path, (int)sizeof(g_path)); g_named = 1; g_vol = vol; }
        np_title();
        np_msg_show(1, gui64_tr("Saved.", "已保存。"));
    } else if (reason[0] == 'r') {
        np_msg_show(2, gui64_tr("Cannot save: the volume is read-only (FAT32/ISO).",
                                "保存失败：该卷只读（FAT32/光盘），无法写入。"));
    } else if (reason[0] == 's') {
        np_msg_show(2, gui64_tr("Cannot save: not enough free space.",
                                "保存失败：卷上空间不足。"));
    } else if (reason[0] == 't') {
        np_msg_show(2, gui64_tr("Cannot save: document exceeds 256 KiB.",
                                "保存失败：文档超过 256 KiB 上限。"));
    } else {
        np_msg_show(2, gui64_tr("Cannot save: path invalid or I/O error.",
                                "保存失败：路径失效或写盘出错。"));
    }
    np_log_save(path, ok, reason);
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

// ==================== 新建文档 ====================
static int np_win_id(void) {
    if (!g_win) return -1;
    for (int i = 0; i < NP_SLOTS; i++) if (gui64_window_by_id64(i) == g_win) return i;
    return -1;
}
static void np_new_doc(void) {
    g_len = 0; g_buf[0] = 0;
    g_caret = 0; g_desired_col = -1;
    g_dirty = 0;
    g_path[0] = 0; g_named = 0;
    g_vol = fs64_current_vol64();
    g_ro = (g_vol >= 0 && fs64_is_readonly64(g_vol)) ? 1 : 0;
    g_top = 0; g_follow = 1; g_map_dirty = 1; g_msg_kind = 0;
    np_title();
    np_log_new();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

// ==================== 绘制 ====================
// 一行里"前 chars 个字符"的像素宽（Tab 按 4 空格展开，与 np_draw_row 同口径）
static int np_row_prefix_w(int start, int chars) {
    int k = 0, i = start, n = 0;
    while (i < g_len && g_buf[i] != '\n' && n < chars) {
        if (g_buf[i] == '\t') {
            for (int t = 0; t < 4 && k < NP_ROW_TMP - 2; t++) g_row_tmp[k++] = ' ';
        } else {
            const int cb = np_char_len(i);
            for (int q = 0; q < cb && k < NP_ROW_TMP - 2; q++) g_row_tmp[k++] = g_buf[i + q];
        }
        i += (g_buf[i] == '\t') ? 1 : np_char_len(i);
        n++;
    }
    g_row_tmp[k] = 0;
    font_select(2);
    return font_text_width(g_row_tmp);
}
static void np_draw_row(int start, int len, int x, int y) {
    int k = 0;
    for (int p = start; p < start + len && k < NP_ROW_TMP - 8; p++) {
        if (g_buf[p] == '\t') {
            g_row_tmp[k++] = ' '; g_row_tmp[k++] = ' '; g_row_tmp[k++] = ' '; g_row_tmp[k++] = ' ';
        } else {
            g_row_tmp[k++] = g_buf[p];
        }
    }
    g_row_tmp[k] = 0;
    font_select(2);
    font_draw_text(x, y, g_row_tmp, rgb(38, 38, 42));
}
static void np_draw(Window* w) {
    const int cx = w->client_x, cy = w->client_y;
    const int cw = w->client_w, ch = w->client_h;
    fb_fill_rect(cx, cy, cw, ch, rgb(255, 255, 255));
    if (cw < 40 || ch < 40) return;

    const int lh = np_line_h();
    const int tx = cx + NP_PAD_X;
    const int ty = cy + NP_PAD_Y;
    const int area_w = cw - 2 * NP_PAD_X;
    int area_h = ch - 2 * NP_PAD_Y - NP_STATUS_H;
    if (area_h < lh) area_h = lh;
    const int cpl = np_cpl(w);
    g_vis_rows = area_h / lh;
    if (g_vis_rows < 1) g_vis_rows = 1;

    np_remap(w);
    if (g_follow) {                                      // 视口跟着 caret 走
        if (g_caret_row < g_top) g_top = g_caret_row;
        if (g_caret_row >= g_top + g_vis_rows) g_top = g_caret_row - g_vis_rows + 1;
    }
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    if (g_top > max_top) g_top = max_top;
    if (g_top < 0) g_top = 0;

    int i = 0, row = 0, y = ty;
    for (;;) {
        int nx = 0;
        const int len = np_row_step(i, cpl, &nx);
        if (row >= g_top) {
            if (row >= g_top + g_vis_rows) break;
            if (len > 0) np_draw_row(i, len, tx, y);
            if (row == g_caret_row) {                    // caret：一条 2px 竖线（常亮，不做定时器）
                const int x = tx + np_row_prefix_w(i, g_caret_col);
                fb_draw_vline(x, y + 1, lh - 3, rgb(20, 90, 200));
                fb_draw_vline(x + 1, y + 1, lh - 3, rgb(20, 90, 200));
            }
            y += lh;
        }
        if (i >= g_len) break;
        i = nx; row++;
        if (row > g_len + 2) break;                      // 防御
    }
    if (g_len == 0 && row == 0) {
        font_select(2);
        font_draw_text(tx, ty, gui64_tr("(empty document - just start typing)",
                                        "（空文档 —— 直接输入即可开始编辑）"),
                       rgb(150, 152, 158));
    }

    // ---- 状态栏 ----
    const int sy = cy + ch - NP_STATUS_H;
    fb_fill_rect(cx, sy, cw, NP_STATUS_H, rgb(238, 240, 244));
    fb_draw_hline(cx, sy, cw, rgb(206, 210, 218));
    char sb[128];
    np_status_text(sb, (int)sizeof(sb));
    font_select(2);
    font_draw_text(tx, sy + 4, sb, rgb(60, 64, 72));
    {
        const char* hint = gui64_tr("Ctrl+S save  -  Ctrl+N new", "Ctrl+S 保存  -  Ctrl+N 新建");
        const int hw = font_text_width(hint);
        const int sw = font_text_width(sb);
        if (tx + sw + 16 + hw < cx + cw - NP_PAD_X)          // 不与左边状态文字打架才画
            font_draw_text(cx + cw - NP_PAD_X - hw, sy + 4, hint, rgb(130, 134, 142));
    }

    if (g_msg_kind) np_draw_msg(tx, ty, area_w, area_h);
}

// ==================== 输入 ====================
static void np_wheel(Window* w, int dz) {
    np_remap(w);
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    int kk = g_top - dz * 3;                             // dz > 0 = 上滚
    if (kk < 0) kk = 0;
    if (kk > max_top) kk = max_top;
    if (kk == g_top) return;
    g_top = kk;
    g_follow = 0;                                        // 用户自己滚了：不要被 caret 拽回去
    gui64_invalidate_window(w);
}
static void np_page(int dir, Window* w) {                // dir > 0 = 向下
    np_remap(w);
    int max_top = g_total_rows - g_vis_rows;
    if (max_top < 0) max_top = 0;
    int step = (g_vis_rows > 1) ? (g_vis_rows - 1) : 1;
    int kk = g_top + dir * step;
    if (kk < 0) kk = 0;
    if (kk > max_top) kk = max_top;
    g_top = kk;
    g_follow = 0;
    np_log_edit(dir > 0 ? "pgdn" : "pgup");
    gui64_invalidate_window(w);
}
// 鼠标点击定位 caret（客户区坐标）
static void np_click(Window* w, int ccx, int ccy) {
    if (g_msg_kind) { np_msg_close(); return; }
    const int lh = np_line_h();
    const int ty = NP_PAD_Y;
    int area_h = w->client_h - 2 * NP_PAD_Y - NP_STATUS_H;
    if (area_h < lh) area_h = lh;
    const int cpl = np_cpl(w);
    np_remap(w);
    if (ccy < ty || ccy >= ty + area_h) return;           // 状态栏/留边：不动 caret
    const int row = g_top + (ccy - ty) / lh;
    if (row < 0) return;
    // 找到该视觉行的起点（视口外的行走一遍就够 —— 与绘制同一套切分）
    int i = 0, r = 0;
    for (;;) {
        int nx = 0;
        (void)np_row_step(i, cpl, &nx);
        if (r >= row || i >= g_len) break;
        i = nx; r++;
        if (r > g_len + 2) break;
    }
    const int chars = (ccx - NP_PAD_X) / np_adv();
    np_caret_move(np_offset_in_line(i, chars > 0 ? chars : 0));
    np_log_caret();
    gui64_invalidate_window(w);
}
static void np_close(Window* w) {
    (void)w;
    dbg64_line_begin64();
    dbg64_str("[NOTEPAD] close dirty=");
    dbg64_dec(g_dirty ? 1u : 0u);
    dbg64_nl();
    dbg64_line_end64();
    g_win = nullptr;
    g_msg_kind = 0;
}

static void np_key(Window* w, char c0) {
    const uint8_t c = (uint8_t)c0;
    // ---- 消息框优先吃键（简单模态：任何键都先关掉它，不落到编辑）----
    if (g_msg_kind) {
        const int kind = g_msg_kind;
        np_msg_close();
        if (kind == 3 && (c == '\n' || c == '\r')) np_new_doc();
        gui64_invalidate_window(w);
        return;
    }
    np_remap(w);

    switch (c) {
        case 0x13:                                        // Ctrl+S（键盘层折成控制码）
            np_save();
            return;
        case 0x0E:                                        // Ctrl+N（gui64 当前会把它当壁纸热键吃掉）
        case KBD_KEY_F2:                                  // F2 = 新建（可达的等价入口）
            if (g_dirty && g_len > 0) {
                np_msg_show(3, gui64_tr("Discard unsaved changes and start a new document?",
                                        "放弃未保存的修改，新建一个文档？"));
                return;
            }
            np_new_doc();
            return;
        case 0x08:                                        // Backspace：删前一个完整字符
            if (g_caret > 0) {
                const int p = np_prev_char(g_caret);
                np_delete_range(p, g_caret);
                np_log_edit("back");
                gui64_invalidate_window(w);
            }
            return;
        case KBD_KEY_DELETE:                              // Delete：删后一个完整字符
            if (g_caret < g_len) {
                np_delete_range(g_caret, g_caret + np_char_len(g_caret));
                np_log_edit("del");
                gui64_invalidate_window(w);
            }
            return;
        case '\n': case '\r':
            if (np_insert_bytes("\n", 1) != 0) { np_msg_show(2, gui64_tr("Document is full (256 KiB).", "文档已满（256 KiB 上限）。")); return; }
            np_log_edit("enter");
            gui64_invalidate_window(w);
            return;
        case '\t':
            if (np_insert_bytes("    ", 4) != 0) { np_msg_show(2, gui64_tr("Document is full (256 KiB).", "文档已满（256 KiB 上限）。")); return; }
            np_log_edit("tab");
            gui64_invalidate_window(w);
            return;
        case NP_KEY_LEFT:
            np_caret_move(np_prev_char(g_caret));
            np_log_edit("left");
            gui64_invalidate_window(w);
            return;
        case NP_KEY_RIGHT:
            if (g_caret < g_len) np_caret_move(g_caret + np_char_len(g_caret));
            np_log_edit("right");
            gui64_invalidate_window(w);
            return;
        case NP_KEY_UP:
            np_move_vert(-1);
            np_log_edit("up");
            gui64_invalidate_window(w);
            return;
        case NP_KEY_DOWN:
            np_move_vert(1);
            np_log_edit("down");
            gui64_invalidate_window(w);
            return;
        case KBD_KEY_HOME:                                // Ctrl+Home = 文首
            np_caret_move(kbd_ctrl_pressed() ? 0 : np_line_start(g_caret));
            np_log_edit("home");
            gui64_invalidate_window(w);
            return;
        case KBD_KEY_END:                                 // Ctrl+End = 文末
            np_caret_move(kbd_ctrl_pressed() ? g_len : np_line_end(g_caret));
            np_log_edit("end");
            gui64_invalidate_window(w);
            return;
        case KBD_KEY_PAGEUP:
            np_page(-1, w);
            return;
        case KBD_KEY_PAGEDOWN:
            np_page(1, w);
            return;
        default:
            break;
    }
    // ---- 可打印字符（含 UTF-8 多字节：键盘给的是字节流，就按字节插入）----
    if ((c >= 0x20u && c < 0x7Fu) || (c >= 0x80u && c <= 0xF4u)) {
        const char ch = (char)c;
        if (np_insert_bytes(&ch, 1) != 0) {
            np_msg_show(2, gui64_tr("Document is full (256 KiB).", "文档已满（256 KiB 上限）。"));
            return;
        }
        np_log_edit("ins");
        gui64_invalidate_window(w);
    }
}

// ==================== 窗口 / 装载 ====================
static Window* np_ensure_window(void) {
    if (gui64_window_alive(g_win)) {
        gui64_set_active(g_win);
        return g_win;
    }
    int x = (gui64_screen_w() - NP_WIN_W) / 2;
    int y = (gui64_screen_h() - NP_WIN_H) / 3;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    const int dock = gui64_dock_top64();
    if (dock > 0 && y + NP_WIN_H > dock) y = (dock - NP_WIN_H > 0) ? (dock - NP_WIN_H) : 0;
    g_win = gui64_create_window(gui64_tr("Notepad", "记事本"), x, y, NP_WIN_W, NP_WIN_H,
                                np_draw, np_key, np_click, APP_ID_MYPC);
    if (!g_win) return nullptr;
    g_win->on_close = np_close;
    gui64_set_min_size(g_win, 320, 200);
    gui64_set_wheel(g_win, np_wheel);
    return g_win;
}
static int np_count_lines(void) {                        // 逻辑行数（与编辑器口径一致）
    if (g_len <= 0) return 0;
    int n = 1;
    for (int i = 0; i < g_len; i++) if (g_buf[i] == '\n') n++;
    return n;
}

// ==================== 对外 API ====================
int notepad64_is_open64(void) { return gui64_window_alive(g_win) ? 1 : 0; }

int notepad64_new64(void) {
    if (!np_ensure_window()) return -3;
    np_new_doc();
    return np_win_id();
}

int notepad64_open64(const char* path) {
    if (!path || !path[0]) return -1;
    Fs64Stat64 st;
    const bool have = (fs64_stat64(-1, path, &st) == 0);
    if (have && st.type != VFS64_TYPE_FILE) return -1;

    const int vol = fs64_current_vol64();
    const uint32_t fsz = have ? st.size : 0u;
    const int fsize = (fsz > 0x7FFFFFFFu) ? 0x7FFFFFFF : (int)fsz;
    int ok = 1, lines = 0;

    if (have && fsz > (uint32_t)NP_CAP) {                // ★ 超长：一个字都不装载（不截断！）
        ok = 0;
        np_log_too_large(path, fsize);
    } else {
        const int n = fs64_read64(-1, path, g_buf, NP_CAP);
        if (n < 0) {                                     // 读不出来 = 真失败（调用方回退预览）
            np_log_open(path, fsize, 0, 0);
            g_len = 0;
            g_buf[0] = 0;
            return -1;
        }
        g_len = n;
        g_buf[g_len] = 0;
        lines = np_count_lines();
    }

    if (!np_ensure_window()) return -3;

    if (ok) {
        np_scpy(g_path, path, (int)sizeof(g_path));
        g_named = 1;
        g_vol = vol;
        g_ro = (vol >= 0 && fs64_is_readonly64(vol)) ? 1 : 0;
        g_dirty = 0;
        g_msg_kind = 0;
    } else {
        // 拒绝装载：缓冲区已是空的、没有路径 -> Ctrl+S 只会写 untitled.txt，原文件不动
        g_buf[0] = 0;
        g_len = 0;
        g_path[0] = 0;
        g_named = 0;
        g_vol = vol;
        g_ro = (vol >= 0 && fs64_is_readonly64(vol)) ? 1 : 0;
        g_dirty = 0;
        np_msg_show(2, gui64_tr("File too large - Notepad holds at most 256 KiB.",
                                "文件太大，记事本最多 256 KiB"));
    }
    g_caret = 0; g_desired_col = -1;
    g_top = 0; g_follow = 1; g_map_dirty = 1;
    np_remap(g_win);
    np_title();
    np_log_open(path, ok ? g_len : fsize, lines, ok);
    if (ok) np_log_caret();
    gui64_invalidate_window(g_win);
    return np_win_id();
}
