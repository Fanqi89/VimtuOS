/* st.h - ★ v0.14.0：统一应用商店 /bin/store 的**唯一契约**（模块划分 / 布局 / 打点串）
 *
 * 这个文件是七个模块之间的唯一约定，也是验收脚本的对账依据。任何"某个字段该在哪儿"
 * 的问题都以本文件为准。
 *
 * ┌───────────────────────────────────────────────────────────────────────────┐
 * │ 模块               文件          职责（只做这一件事）                        │
 * ├───────────────────────────────────────────────────────────────────────────┤
 * │ 绘制原语/脏矩形     st_draw.c    矩形/圆角/分隔线/文字裁剪 + dirty bbox       │
 * │ 极简 JSON 取值      st_json.c    {"k":"v",...} 按行取值（不写完整解析器）      │
 * │ 落盘索引分页        st_db.c      /var/lib/vpm/index/vpm.db 只读一页（按偏移）  │
 * │ 数据模型            st_model.c   一页记录 + 六个分类 + 可见序                    │
 * │ vpm 子进程          st_vpm.c     **预 fork 的 runner** + 双管道 + 进度轮询    │
 * │ 界面/布局           st_ui.c      顶栏/侧栏/卡片网格/状态栏/详情/日志 的分区绘制  │
 * │ 输入与命中测试      st_input.c   鼠标/滚轮/键盘 → 动作（唯一事件入口）          │
 * │ 任务文件            st_task.c    /etc/store/task 逐行驱动（走的还是上面那条路）  │
 * │ 主程序              store_main.c main + 拉起合成器 + 帧循环                   │
 * └───────────────────────────────────────────────────────────────────────────┘
 *
 * 三条硬纪律（都是本项目踩过坑换来的）：
 *   ① **一条日志行只准一次 printf**：本 libc 的 printf 在换行时落一次 write（user/lib/stdio.c），
 *      一行拆两次会被内核 [SYSCALL] 追踪行插进去，验收脚本按行 grep 会失败。
 *   ② **UI 不 link vpm 引擎**：vpm 是独立 ELF，商店只用 fork/exec 调它 + 读它写的进度文件；
 *      否则商店二进制会被 lzma/gzip/deb 引擎撑到没法维护。
 *   ③ **fork 必须在字体/画布之前**：本内核 fork 是整页物理复制，上限 256 页（≈1 MiB）；
 *      先映射 2 MB 画布 + 1.1 MB 字库再 fork 会如实返回 -ENOMEM。
 *      所以 vpm 调用走"预 fork 的 runner"（见 st_vpm.c），不是每次现 fork。
 *
 * ★ v0.14.0 的两条结构性变化（旧路径已**整体删除**，不留半套）：
 *   ① `ST_MAX_PKGS 64` 静态数组 + `struct StPkg` 作废；
 *      改成 st_db.c 按偏移只读一页（`struct VpIdxRec`）+ 懒加载。索引格式的唯一真源是
 *      `user/vpm/vp_idx.h`，本文件只 `#include` 它，**不手抄一份常量**。
 *   ② `vpm list --json` 全量灌数组作废；搜索改走 `vpm search --json --limit 24 --skip <m> <kw>`
 *      的落盘流式接口（商店只负责发与解析，见 st_input.c 的 st_action_search）。
 */
#ifndef VIMTU_ST_H
#define VIMTU_ST_H

#include <stdint.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

#include "vimtu64.h"
#include "wl.h"
#include "font64.h"
/* ★ 索引磁盘格式的唯一真源（64 B 头 + 定长 200 B 记录，第 i 条偏移 = VPIDX_HDR + i*VPIDX_REC）。
 *   商店**不许**再抄一份 64/200 之类的常量，否则写侧改格式时读侧必然脱节。 */
#include "../vpm/vp_idx.h"

/* ==================== 窗口几何（客户区；标题栏由合成器画在画布之外）====================
 * ★ 单 surface 像素上限 = kernel/wl64.h 的 WL64_MAX_PIXELS64 = 524288 px（2 MiB 缓冲）。
 *   900*560 = 504000 px = 2,016,000 B <= 2 MiB —— 逐值算过，不是"差不多"。
 *   本轮改成卡片网格**没有放大 surface**：ST_PX 仍是 504000（余量 524288-504000 = 20288 px）。 */
#define ST_W            900
#define ST_H            560
#define ST_PX           (ST_W * ST_H)              /* 504000 <= 524288 */
#define ST_BYTES        (ST_PX * 4)                /* 2016000 <= 2 MiB */

/* 分区（像素，客户区坐标；y 向下） */
#define ST_TOP_H        52                         /* 顶栏：搜索框 + 两个按钮 */
#define ST_SIDE_W       176                        /* 侧栏：分类 */
#define ST_STATUS_H     30                         /* 状态栏：仓库计数 + 进度条 */
#define ST_LIST_X       ST_SIDE_W
#define ST_LIST_Y       ST_TOP_H
#define ST_LIST_W       (ST_W - ST_SIDE_W)         /* 724 */
#define ST_LIST_H       (ST_H - ST_TOP_H - ST_STATUS_H)   /* 478 */

/* ==================== Win10 风格卡片网格（docs/商店重构方案_v0140.md §3 的公式，逐字落地）====
 * 客户区固定 900×560；内核**不发尺寸变化通知**（wl64.cpp 无 configure 事件，最大化是按比例
 * 缩放），所以列数按"固定列表区宽 724"算死。窗口放大自动增列是下一批的事。
 *
 *   cols     = (ST_LIST_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP)
 *            = (724 - 24 + 12) / 228 = 712 / 228 = 3
 *   row_h    = ST_CARD_H + ST_GAP = 112 + 12 = 124
 *   vis_rows = (ST_LIST_H - 2*ST_PAD + ST_GAP) / row_h
 *            = (478 - 24 + 12) / 124 = 466 / 124 = 3
 *
 *   第 i 张卡片（i = **可见序**，0 起）：
 *     x(i) = ST_LIST_X + ST_PAD + (i % cols) * (ST_CARD_W + ST_GAP)
 *     y(i) = ST_LIST_Y + ST_PAD + (i / cols) * row_h - scroll_y      scroll_y = top * row_h
 *
 *   rows_all  = ceil(nview / cols)
 *   max_scroll(方案原式, 像素) = max(0, rows_all*row_h - ST_GAP + 2*ST_PAD - ST_LIST_H)
 *   ★ 本实现把滚动**量化为整行**（dy = row_h，滚动条带才能 memmove），所以代码里用
 *     max_top = max(0, rows_all - vis_rows)；它与原式在"整行边界"上一致，
 *     差异只是最后可能少滚 (max_scroll % row_h) 个像素 —— 如实登记在交接单里。
 *
 *   命中测试（反解）：col = (mx - ST_LIST_X - ST_PAD) / (ST_CARD_W + ST_GAP)，
 *     行号同理用 scroll_y 还原，越界不算命中（见 st_input.c 的 st_hit_card）。
 * ============================================================================= */
#define ST_CARD_W       216
#define ST_CARD_H       112
#define ST_GAP          12
#define ST_PAD          12
#define ST_GRID_COLS    ((ST_LIST_W - 2 * ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP))  /* 3 */
/* 行距 = 卡片高 + 间隙。**唯一**的行高常量：56px 单列时代那个 ST_ROW_H 已随旧几何删除，
 * 这里沿用方案 §3 的名字 row_h（不再有 "H2" 这种过渡名，也绝不并存第二套行高）。 */
#define ST_ROW_H        (ST_CARD_H + ST_GAP)                                        /* 124 */
#define ST_GRID_ROWS    ((ST_LIST_H - 2 * ST_PAD + ST_GAP) / ST_ROW_H)               /* 3 */
#define ST_CARDS_VIS    (ST_GRID_COLS * ST_GRID_ROWS)                                /* 3×3 = 9 张一屏 */
#define ST_GRID_STEP    (ST_CARD_W + ST_GAP)                                         /* 228 */
#define ST_CARD_ICON    40                                                           /* 卡片左上圆角色块 */

/* ==================== 分页（绝不整文件读进内存）====================
 * 一页 = 24 条 = 24 × 200 B = 4800 B（方案 §2.5 的读侧口径）。
 * 屏上 3×3 = 9 张卡片，一页 8 行，滚到最后一行前自动拉下一页。
 * ST_PAGE_CAP = 96 = 4 页；满了以后**丢最早一页**再接（见 st_model 的追加逻辑），
 * 所以 5000 条也能一路滚下去，内存恒定 96 × 200 B = 19200 B。 */
#define ST_PAGE         VPIDX_PAGE_DEF    /* 24（vp_idx.h 的默认页长，不另抄一份） */
#define ST_PAGE_CAP     96                /* >= 24*4 */
#define ST_DB_PATH      VP_FILE_INDEX     /* "/var/lib/vpm/index/vpm.db" */

/* 顶栏控件矩形 */
#define ST_SEARCH_X     16
#define ST_SEARCH_Y     11
#define ST_SEARCH_W     496
#define ST_SEARCH_H     30
#define ST_BTN_LOG_X    (ST_W - 16 - 88 - 8 - 72)  /* 716 */
#define ST_BTN_LOG_W    72
#define ST_BTN_REF_X    (ST_W - 16 - 88)           /* 796 */
#define ST_BTN_REF_W    88
#define ST_BTN_Y        11
#define ST_BTN_H        30

/* 侧栏条目：6 项固定；第一项 y / 行距 */
#define ST_NAV_Y        (ST_TOP_H + 26)            /* 78 */
#define ST_NAV_H        36
#define ST_NAV_STEP     40
#define ST_NAV_X        8
#define ST_NAV_W        (ST_SIDE_W - 16)           /* 160 */

/* 详情面板（覆盖列表区；damage 高度 <= ST_LIST_H < ST_H —— 局部重绘的判据靠它） */
#define ST_DET_X         (ST_LIST_X + 36)          /* 212 */
#define ST_DET_Y         (ST_LIST_Y + 22)          /* 74 */
#define ST_DET_W         (ST_LIST_W - 72)          /* 652 */
#define ST_DET_H         372

/* 日志面板（覆盖列表区下半） */
#define ST_LOGP_H        200
#define ST_LOGP_Y        (ST_LIST_Y + ST_LIST_H - ST_LOGP_H)   /* 330 */

/* ==================== 颜色（现代扁平深色：一层底 + 一层卡 + 一根线 + 一个强调色）==================== */
#define CO_BG        0xFF14161Bu
#define CO_PANEL     0xFF1B1F27u
#define CO_PANEL2    0xFF232833u
#define CO_CARD      0xFF1E222Bu
#define CO_CARD_HOT  0xFF2A3040u
#define CO_LINE      0xFF2C3240u
#define CO_TEXT      0xFFE8ECF2u
#define CO_MUTED     0xFF8A93A5u
#define CO_ACCENT    0xFF4C8DFFu
#define CO_ACCENT_D  0xFF2F5FB0u
#define CO_OK        0xFF35C46Au
#define CO_WARN      0xFFE0A03Cu
#define CO_SEL       0xFF2A3A57u
#define CO_WHITE     0xFFFFFFFFu
#define CO_BLACK     0xFF000000u

/* ==================== 数据模型 ==================== */
#define ST_NAME_MAX     33
#define ST_VER_MAX      17
#define ST_TYPE_MAX     9
#define ST_SUM_MAX       81
#define ST_KW_MAX       24
#define ST_PATH_MAX     160

/* 记录状态（与 vp_idx.h 的 VPIDX_ST_* 一一对应；映射写在 st_model.c 的 st_state()，
 * 不靠"数值恰好相同"当口头约定） */
#define ST_AVAIL        0     /* 可安装 */
#define ST_INST         1     /* 已安装 */
#define ST_UPG          2     /* 可升级 */

/* 侧栏六项（顺序即屏幕顺序；索引即分类号） */
#define ST_CAT_ALL      0
#define ST_CAT_INST     1
#define ST_CAT_UPG      2
#define ST_CAT_NATIVE   3
#define ST_CAT_LINUX    4
#define ST_CAT_WINDOWS  5
#define ST_CATS         6

/* ★ v0.14.0：没有 `struct StPkg` 了，也没有 `p[ST_MAX_PKGS]`。
 *   一条记录 = vp_idx.h 的 `struct VpIdxRec`（200 B，定长），一页就是一段 pg[]。 */
struct StModel {
    struct VpIdxRec pg[ST_PAGE_CAP];   /* 已加载记录（4 页 × 24） */
    int n_loaded;                      /* pg 里有效条数（<= ST_PAGE_CAP） */
    int page_next;                     /* 索引分页下一页号（1 起）；搜索页时 = 下一次 --skip */
    int total;                         /* **全库**总条数（vp_idx 头里的 rec_count） */
    int view[ST_PAGE_CAP];             /* 过滤后可见序 -> pg 下标 */
    int nview;                         /* 可见条数（分类/搜索过滤之后） */
    int cat;                           /* 当前分类（ST_CAT_*） */
    int sel;                           /* 选中：**可见序**（-1 = 没选） */
    int top;                           /* 首个可见**行**号（卡片行）；滚动量 = top * ST_ROW_H */
    int cnt[ST_CATS];                  /* 六个分类计数（**基于已加载记录**，见 st_model_counts） */
    int sources;                       /* 已加载记录里出现过的源类型数（native/linux/windows） */
    char kw[ST_KW_MAX];                /* 搜索词（"" = 不过滤） */
    int search;                        /* 1 = 当前是搜索结果页（vpm search 的落盘流式结果） */
    int hits;                          /* 搜索命中总数（vpm 报的；拿不到就是已取回条数） */
};

/* ==================== 落盘索引分页（st_db.c）====================
 * 全部返回下面这些码；错误**可分辨**（文件不存在 / 头部不符 / 越界 各有独立返回值），
 * 并且每次失败都打点 `[STORE] db ERR reason=<…> got=<n> want=<n>`（不静默降级）。 */
#define ST_DB_OK          0
#define ST_DB_E_NOFILE  (-1)   /* 索引文件不存在 = 还没 update 过（reason=no-file） */
#define ST_DB_E_BADMAGIC (-2)  /* magic 不符（reason=bad-magic） */
#define ST_DB_E_BADVER  (-3)   /* ver 不符（reason=bad-ver） */
#define ST_DB_E_BADREC  (-4)   /* rec_size 不符（reason=bad-rec-size） */
#define ST_DB_E_TRUNC   (-5)   /* 记录区被截断（头说的条数 × 200 + 64 > 文件长度）（reason=truncated）*/
#define ST_DB_E_OOB     (-6)   /* 页起点越界 / cap 不足（reason=page-oob） */
#define ST_DB_E_IO      (-7)   /* 打开/短读失败 */

/* ==================== 日志（环形）==================== */
#define ST_LOG_MAX     48
#define ST_LOG_LINE    104

/* ==================== 脏矩形 ====================
 * 只要 bbox：内核的 wl_surface_damage 两次之间会并成包围盒，合成器也只吃一个矩形
 * （kernel/wl64.cpp:731 的注释与 user/wm/wm.c 的 wm_blit_rect 都是这个口径）。
 * 所以这里**诚实地**只维护包围盒，不假装有"多矩形裁剪"。
 * 每次 st_flush 打一行 `[STORE] damage n=… area=… full=<0|1>`，full=1 只允许首屏与强制刷新。 */
struct StDirty {
    int n;
    int x0, y0, x1, y1;
};

/* ==================== 应用状态 ==================== */
#define ST_CMD_NONE     0
#define ST_CMD_SEARCH   1     /* vpm search --json --limit --skip <kw>（落盘流式，不是内存过滤） */
#define ST_CMD_INSTALL  2
#define ST_CMD_REMOVE   3
#define ST_CMD_UPDATE   4     /* vpm update：重建落盘索引（vpm.db），收尾后商店重载第 1 页 */

struct StApp {
    /* 合成器 / 画布 */
    int surf, shm, seat, wm_pid;
    uint32_t* px;
    struct F64Canvas cv;
    struct Font64* font;
    int fl_latin, fl_cjk;                 /* 两个面的字节数（0 = 没装上，如实） */
    char app_title[64];

    /* 数据 */
    struct StModel m;

    /* 脏矩形（局部重绘的唯一依据；st_flush 交出去的 damage 就是它） */
    struct StDirty dirty;
    int dirty_side2;

    /* 交互 */
    int quit;
    int hot_card;                         /* 指针悬停的卡片（**可见序**，-1 = 无） */
    int ptr_x, ptr_y;                     /* 最近一次指针位置（MOUSE_MOVE/DOWN/WHEEL 都更新） */
    int detail;                           /* 1 = 详情面板打开 */
    int detail_pkg;                       /* 详情对应的记录下标（pg 下标，-1） */
    int kwfocus;                          /* 搜索框有键盘焦点（1 = 字符进 kw） */
    int kwcaret;                          /* 搜索框光标位置（0..kw 长度） */
    int logopen;                          /* 1 = 日志面板打开 */
    int dirty_side;                       /* 侧栏是否需要重画 */

    /* 日志 */
    char log[ST_LOG_MAX][ST_LOG_LINE];
    int logn, loghead;

    /* vpm 子进程 */
    int vpid;                             /* runner 的 pid（不是 vpm 的 pid） */
    int vcmd;                             /* 当前命令（ST_CMD_*） */
    int vcmd_pid;                         /* 本次 vpm 自己的 pid（runner 报回来的那个） */
    int vcmd_code;                        /* 上一条命令的退出码 */
    int vcmd_lines;                       /* 上一条命令的输出行数 */
    int vtrunc;                           /* 上一轮管道行被截断的字节数（如实打点，不假装完整） */
    char vjson[16384];                    /* search 命令的 JSON 正文（逐行追加） */
    int vjson_n;
    int vskip;                            /* 本次 search 提交的 --skip（0 = 新搜索，>0 = 拉下一页） */
    char vname[ST_NAME_MAX];              /* 当前安装/卸载的包名 */

    /* 进度（来自 runner 转发的 ##ST-PROG，vpm 自己写的原子覆盖文本） */
    char phase[24];
    int pct;                              /* **单调不减**的进度（= vpm 各阶段 pct 的运行最大值） */
    int pct_raw;                          /* vpm 这一瞬间写的原值（可能回退） */
    int prog_seen[16];                    /* 见过的 pct 原值（去重） */
    int nprog;
    int prog_changed;                     /* 有新的进度行（来自管道），待打点+重画 */

    /* 帧 / 统计 */
    int frame;
    int need_paint;
    int blit_min, blit_max;
    int full_blits, partial_blits, paints;
    int fail;

    /* 任务（验收驱动；/etc/store/task） */
    int task_on, task_line, task_wait_ms, task_done;
};

/* ==================== 模块 API ==================== */

/* --- st_draw.c --- */
void st_dirty_reset(struct StDirty* d);
void st_dirty_add(struct StDirty* d, int x, int y, int w, int h);
int  st_dirty_empty(const struct StDirty* d);
int  st_dirty_w(const struct StDirty* d);
int  st_dirty_h(const struct StDirty* d);

void st_fill(struct StApp* a, int x, int y, int w, int h, uint32_t color);
void st_rect(struct StApp* a, int x, int y, int w, int h, uint32_t color);
void st_round(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color);
void st_round_line(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color);
void st_vgrad(struct StApp* a, int x, int y, int w, int h, uint32_t c0, uint32_t c1);
void st_text(struct StApp* a, int x, int y, const char* s, int px, uint32_t color);
/* 带宽度裁剪：超宽就在末尾画 "..."（按 font64 的逐码点推进裁剪，绝不越界画出本行） */
void st_text_fit(struct StApp* a, int x, int y, int maxw, const char* s, int px, uint32_t color);
int  st_text_w(struct StApp* a, const char* s, int px);
int  st_wrap_lines(struct StApp* a, const char* s, int px, int maxw);   /* 估算行数（给高度用） */
void st_digits(char* out, int cap, int v, const char* suffix);
/* 自己的迷你格式化（本 libc 没有 snprintf：stdio.h 只有 printf/vprintf）—— 支持 %s %d %u %x %c %% */
int  st_fmt(char* out, int cap, const char* fmt, ...);

/* --- st_json.c --- */
/* 在 obj 里找 "key":"..." 的字符串值；返回 1 = 找到。obj 是**单行对象**文本。 */
int st_json_str(const char* obj, const char* key, char* out, int cap);
/* 在 obj 里找 "key":<整数>；返回 1 = 找到。 */
int st_json_int(const char* obj, const char* key, int* out);
/* 在一段 JSON 里逐对象取 {…} 起点；返回取到的对象数（不假设"一行一个对象"）。 */
int st_json_objects(const char* text, const char** starts, int cap);

/* --- st_db.c：落盘索引的**只读分页**（绝不整文件进内存）--- */
int st_db_open(void);                  /* 读头校验 magic/ver/rec_size，回填总数；返回 ST_DB_* */
int st_db_total(void);                 /* 已打开索引的总条数（未打开 = 0） */
/* 按偏移只读一页（1 起）：第 i 条在 VPIDX_HDR + i*VPIDX_REC，读 n*VPIDX_REC 字节。 */
int st_db_page(int page, struct VpIdxRec* out, int cap, int* got);

/* --- st_model.c：一页记录 + 六个分类 + 可见序 --- */
void st_model_init(struct StModel* m);
void st_model_clear(struct StModel* m);                              /* 清空已加载页（保留 kw/cat） */
void st_model_counts(struct StModel* m);                             /* 重算 cnt[]/sources/view[]/nview */
int  st_model_match(const struct StModel* m, int i);                 /* 记录 i 是否属于当前分类+搜索 */
int  st_model_view(const struct StModel* m, int* out, int cap);      /* 可见 pg 下标数组（= view） */
int  st_model_find(const struct StModel* m, const char* name);       /* 已加载页里按包名找（返回 pg 下标） */
const char* st_cat_name(int cat);
void st_model_set_cat(struct StModel* m, int cat);
/* 追加一页记录（cap 由 ST_PAGE_CAP 兜住；满了丢最早一页，返回实际追加条数） */
int  st_model_append(struct StModel* m, const struct VpIdxRec* recs, int n, int* dropped);
int  st_model_state(const struct VpIdxRec* r);                       /* VPIDX_ST_* -> ST_* */
int  st_model_rows(const struct StModel* m);                         /* 可见总行数 = ceil(nview/cols) */
int  st_model_max_top(const struct StModel* m);                      /* 最大首行号（行量化） */

/* --- st_vpm.c --- */
/* ★ 预 fork 的 runner：**必须在 font_load/shm_map 之前**调用一次（fork 页预算 256 页）。 */
int  st_run_init(void);
int  st_run_submit(const char* line);
/* 非阻塞读 runner 的输出并按行切分：内部协议行（##ST-DONE）截走写 *code_out，
 * 其余行进日志（[STORE] vpm line "…"），search 命令同时进 a->vjson。返回处理的行数。 */
int  st_run_poll(struct StApp* a, int* code_out);
/* ==================== 进度（★ v0.12.20：来自管道，不再读盘）====================
 * `##ST-PROG <phase> <pct> <name>` 由 vpm 打到 stdout，商店在 st_run_poll 里截走并
 * 调 st_vpm_progress_feed。文件 /var/lib/vpm/progress 仍由 vpm 写（CLI 要看），
 * 但**商店一次都不读它** —— 那正是 v0.12.19 那个 1/6 概率 VP_E_IO 的来源。 */
int  st_vpm_progress_read(char* phase, int phasecap, int* pct);   /* 仅排障用 */
void st_vpm_progress_reset(struct StApp* a);
int  st_vpm_progress_track(struct StApp* a, int* distinct);       /* 读文件版（兼容） */
int  st_vpm_progress_feed(struct StApp* a, const char* phase, int pct, const char* name);

/* --- st_ui.c --- */
void st_ui_layout_log(struct StApp* a);
void st_paint_all(struct StApp* a);
/* ★ 按当前脏区重画对应分区（局部重绘的落地点；必须在 st_flush 之前调用） */
void st_paint_dirty(struct StApp* a);
void st_paint_list(struct StApp* a);                            /* 整个列表区 */
void st_paint_list_band(struct StApp* a, int y0, int y1);       /* 只重画 [y0,y1) 这条带 */
void st_paint_status(struct StApp* a);
void st_paint_side(struct StApp* a);
void st_paint_top(struct StApp* a);
void st_paint_detail(struct StApp* a);
void st_paint_log(struct StApp* a);
/* 把累积的脏矩形一次交给内核（damage + commit + dispatch 一次合成）+ 打 damage 行 */
int  st_flush(struct StApp* a);

/* --- st_input.c --- */
int  st_click(struct StApp* a, int x, int y);
int  st_scroll(struct StApp* a, int n);
int  st_key(struct StApp* a, uint32_t code);
/* 卡片矩形：vis = **可见序**（第 vis%cols 列 / 第 vis/cols 行，按 top 换算 scroll_y） */
void st_card_rect(struct StApp* a, int vis, int* x, int* y, int* w, int* h);
int  st_click_card_slot(struct StApp* a, int slot);     /* 任务文件 clickrow：点视口内第 slot 张卡片（0 基） */
void st_nav_rect(int i, int* x, int* y, int* w, int* h);
int  st_hit_card(struct StApp* a, int mx, int my);      /* 返回命中卡片的可见序；-1 = 没命中 */
int  st_hover(struct StApp* a, int mx, int my);         /* 悬停切换：只脏旧卡片 + 新卡片两个矩形 */

/* --- 共用动作（输入与任务文件都走这里 —— 验收脚本的证据就是这条路的打点）--- */
/* ★ 重载第 1 页并重绘（update / refresh 的 ##ST-DONE 必走一步，304/无变化也一样） */
int  st_action_reload(struct StApp* a, const char* why);
int  st_action_update(struct StApp* a);           /* vpm update（重建落盘索引）-> 收尾自动 reload */
int  st_action_refresh(struct StApp* a);          /* 顶栏「刷新索引」：同样走 update + reload */
int  st_action_install(struct StApp* a, const char* name);
int  st_action_remove(struct StApp* a, const char* name);
int  st_action_search(struct StApp* a, const char* kw);   /* 落盘流式搜索（vpm search） */
int  st_action_open(struct StApp* a, const char* path);
/* 命令结束的统一回调（收到 runner 的 ##ST-DONE 时由主循环调用） */
void st_action_on_done(struct StApp* a, int code);
void st_action_setsel(struct StApp* a, int vis);

/* --- st_task.c：/etc/store/task（验收链路写成文件；走的是 st_input.c 同一套函数）--- */
void st_task_load(struct StApp* a);
void st_task_tick(struct StApp* a, int dt_ms);

/* --- 日志 --- */
void st_log(struct StApp* a, const char* s);      /* 追加一行（去回车/截断） */
void st_logf(struct StApp* a, const char* fmt, ...);
void st_log_dump(struct StApp* a);                /* 打 [STORE] log 行（行数 + 末行） */

#endif /* VIMTU_ST_H */
