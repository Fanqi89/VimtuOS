/* termeng.h —— 第五十一批（terminal64 本体切片 3/4：引擎/格网/回滚/排版）的 ring-3 终端文本引擎
 *
 * 语义来源（唯一定义点）：kernel/terminal64.cpp 的
 *   ts_cell_set :461 · term_sgr_apply :468 · term_attr_fg :482 · ts_clear :489 · ts_fit :515 ·
 *   ts_layout :525 · ts_reflow :538 · ts_sync_layout :566 · ts_scroll :587 · ts_newline :613 ·
 *   term_adv :626 · ts_usable_w :640 · ts_row_px :647 · ts_putc :659 · ts_puts :708 ·
 *   utf8_next :336 · term_wheel :838 · term_draw 的「历史环 + 活网格」行流 :792-808。
 * 本引擎把上面这些**逐式对齐**地落到 ring-3（没有 Window*、没有 gui64_dirty、没有 fb/font 调用）：
 *   - 格网：cells（uint16 码点）+ attrs（uint8：0 = 默认前景；否则 0x40|idx|bold<<4）
 *   - 行回绕：`cur_c >= cols` **或** 本行累计像素宽 + 本字推进 > usable_w（同内核 ts_putc :692）
 *   - 回滚：活网格顶行进历史环（TE_SB_LINES 行，行距 TE_STRIDE）；sb_off = 视口上滚行数
 *   - 排版：cols = (client_w - PAD_X) / 半格宽；rows = (client_h - PAD_Y) / 行高；reflow 保留左上交集
 *
 * ★ 与内核的**如实边界**（第 3 号缺口 #3/#4 的登记，判据不许放宽）：
 *   1) 字形/度量：ring-3 没有 font_cell_height64 / font_set_stem_curve64 口 → 用既有 ABI 34
 *      （user/lib/utk：face2 em16）的常量：ASCII 推进 8px、汉字 16px、行高 20；
 *      内核终端实测 cell_h = 18（font_cell_height64）且带终端专属笔画曲线（font_set_stem_curve64）→
 *      同一窗口尺寸下 ring-3 排出的 rows 会与内核终端不同（那是 4/4 切默认终端时才要一起裁的事）。
 *   2) 宽度判定：ring-3 无「逐码点推进」ABI → te_wide() 用 East Asian Wide 区间表（ASCII/窄=8，宽=16）。
 *   3) 容量：本引擎物理步长 TE_STRIDE=96 半格、行上限 TE_ROWS_CAP=24、回滚 64 行
 *      （内核是 256 半格 / 72 行 / 128 行；ring-3 探针要落在 64 KiB 老装载窗口里）。
 */
#ifndef VIMTU64_TERMENG_H
#define VIMTU64_TERMENG_H
#include <stdint.h>

#define TE_STRIDE       96      /* 物理行步长（半格单位；cols <= TE_STRIDE） */
#define TE_ROWS_CAP     24      /* 物理行数上限（rows <= TE_ROWS_CAP） */
#define TE_SB_LINES     64      /* 回滚历史环行数（内核 TERM_SB_LINES=128） */
#define TE_COLS_MIN     20      /* 排版列下限（与内核 TERM_COLS_MIN 同值） */
#define TE_ROWS_MIN      6      /* 排版行下限（与内核 TERM_ROWS_MIN 同值） */
#define TE_WHEEL_LINES   3      /* 一格滚轮滚几行（与内核 TERM_WHEEL_LINES 同值） */
#define TE_PAD_X         4      /* 排版可用宽 = client_w - PAD_X（同内核 TERM_PAD_X） */
#define TE_PAD_Y         4      /* 排版可用高 = client_h - PAD_Y（同内核 TERM_PAD_Y） */
#define TE_HALF_W        8      /* ABI 34 face2：ASCII 推进 8px（= 汉字 16px 的一半） */
#define TE_CELL_H       20      /* utk_line_h()：ABI 34 face2 em16 行高 20 */

/* 颜色（0xFFRRGGBB —— 与内核 rgb()/kTermAnsi16 同字节序；utk 画布也要求顶字节 0xFF） */
#define TE_BG     0xFF000000u
#define TE_FG     0xFFFFFFFFu
#define TE_CUR    0xFF00C000u
#define TE_CURFG  0xFF000000u

typedef struct TermEng {
    uint16_t* cells;                /* [TE_ROWS_CAP * TE_STRIDE] */
    uint8_t*  attrs;                /* [TE_ROWS_CAP * TE_STRIDE] */
    uint16_t* sb;                   /* [TE_SB_LINES * TE_STRIDE] 历史行码点 */
    uint8_t*  sba;                  /* [TE_SB_LINES * TE_STRIDE] 历史行属性 */
    int cols, rows;                 /* 当前排版（cols 半格单位；<= TE_STRIDE） */
    int usable_w;                   /* client_w - TE_PAD_X（像素；回绕用；<=0 表示不限） */
    int cur_r, cur_c;               /* 光标（内容坐标） */
    uint8_t attr;                   /* 当前 SGR 前景属性 */
    uint8_t esc;                    /* ESC 状态机：0 无 / 1 已见 ESC / 2 已见 CSI */
    int     sgr;                    /* 正在解析的 SGR 参数值 */
    int sb_head, sb_count, sb_off;  /* 历史环：写位置 / 已存行数 / 视口上滚行数 */
} TermEng;

/* 初始化：清空三块缓冲并把 cols/rows 钳到本引擎的容量内（同内核 ts_reflow 的钳制口径）。 */
void te_init(TermEng* e, uint16_t* cells, uint8_t* attrs, uint16_t* sb, uint8_t* sba,
             int cols, int rows, int usable_w);
/* 清屏（同内核 ts_clear：格网/属性/光标/SGR/历史全清）。 */
void te_clear(TermEng* e);
/* 写一个码点（同内核 ts_putc：ESC[..m 吃进 SGR、'\n' 换行滚动、'\b' 回退清格、'\t' 4 格制表、>=0x20 落格+回绕）。 */
void te_putc(TermEng* e, uint32_t cp);
/* 写 UTF-8 串（同内核 ts_puts + utf8_next：非法首字节按 1 字节跳过）。 */
void te_puts(TermEng* e, const char* s);
/* 重排（同内核 ts_reflow：保留「旧区域 ∩ 新区域」= 左上角，其余清空；光标夹回界内）。 */
void te_reflow(TermEng* e, int cols, int rows, int usable_w);
/* 滚轮（同内核 term_wheel 的偏移语义：k = sb_off + dz*TE_WHEEL_LINES，钳到 [0, sb_count]）。
 * 返回 1 = sb_off 变了（调用方负责重画）；0 = 没变（越界/原地）。 */
int  te_wheel(TermEng* e, int dz);
/* 一行里前 c 格的累计像素宽（同内核 ts_row_px）。 */
int  te_row_px(const TermEng* e, int r, int c);
/* 逻辑行 li 的 cells/attrs 指针（同内核 term_draw 的行流：li < sb_count = 历史行，否则活网格行）。
 * 返回 1 = 有效；0 = 越界（活网格行 >= rows）。 */
int  te_line(const TermEng* e, int li, const uint16_t** row, const uint8_t** rowa);
/* 属性 -> 前景色（同内核 term_attr_fg：0x40 位=着色；bold 位折成亮色 8..15）。 */
uint32_t te_attr_fg(uint8_t a);
/* 码点推进宽度（px）：宽字符 16，其它 8（见文件头「如实边界 2」）。 */
int  te_adv(uint32_t cp);
/* East Asian Wide 判定（1 = 宽 / 0 = 窄）。 */
int  te_wide(uint32_t cp);
/* ANSI 16 色表（与内核 kTermAnsi16 逐值同）。 */
const uint32_t* te_ansi16(void);
/* 排版算式（同内核 ts_fit/ts_layout 的分子/分母，钳到本引擎容量）：client 像素 -> cols / rows。 */
int  te_layout_cols(int client_w);
int  te_layout_rows(int client_h);
#endif
