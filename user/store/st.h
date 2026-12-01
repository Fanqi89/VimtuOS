/* st.h - ★ v0.12.19：统一应用商店 /bin/store 的**唯一契约**（模块划分 / 布局 / 打点串）
 *
 * 这个文件是六个模块之间的唯一约定，也是验收脚本的对账依据。任何"某个字段该在哪儿"
 * 的问题都以本文件为准。
 *
 * ┌───────────────────────────────────────────────────────────────────────────┐
 * │ 模块               文件          职责（只做这一件事）                        │
 * ├───────────────────────────────────────────────────────────────────────────┤
 * │ 绘制原语/脏矩形     st_draw.c    矩形/圆角/分隔线/文字裁剪 + dirty bbox       │
 * │ 极简 JSON 取值      st_json.c    {"k":"v",...} 按行取值（不写完整解析器）      │
 * │ 数据模型            st_model.c   包数组 + 六个分类 + 搜索过滤 + 可见行映射     │
 * │ vpm 子进程          st_vpm.c     **预 fork 的 runner** + 双管道 + 进度轮询    │
 * │ 界面/布局           st_ui.c      顶栏/侧栏/列表/状态栏/详情/日志 的分区绘制     │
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

/* ==================== 窗口几何（客户区；标题栏由合成器画在画布之外）====================
 * ★ 单 surface 像素上限 = kernel/wl64.h 的 WL64_MAX_PIXELS64 = 524288 px（2 MiB 缓冲）。
 *   900*560 = 504000 px = 2,016,000 B <= 2 MiB —— 逐值算过，不是"差不多"。 */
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
#define ST_ROW_H        56
#define ST_ROWS         (ST_LIST_H / ST_ROW_H)     /* 8 行可见（8*56 = 448，余 30 做内边距） */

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

/* 行内元素 */
#define ST_ICON          40
#define ST_ICON_X        14                        /* 相对列表左边缘 */
#define ST_ICON_Y        8                         /* 相对行顶 */
#define ST_TEXT_X        68                        /* 相对列表左边缘 */
#define ST_SUM_X         300                       /* 摘要列（相对列表左边缘） */
#define ST_BTN_ROW_W     84
#define ST_BTN_ROW_H     26
#define ST_BTN_ROW_X     (ST_LIST_W - 16 - ST_BTN_ROW_W)
#define ST_BTN_ROW_Y     ((ST_ROW_H - ST_BTN_ROW_H) / 2)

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
#define ST_MAX_PKGS     64
#define ST_NAME_MAX     33
#define ST_VER_MAX      17
#define ST_TYPE_MAX     9
#define ST_SEC_MAX      25
#define ST_SUM_MAX      81
#define ST_KW_MAX       24
#define ST_PATH_MAX     160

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

struct StPkg {
    char name[ST_NAME_MAX];
    char ver[ST_VER_MAX];
    char type[ST_TYPE_MAX];       /* native | linux | windows */
    char summary[ST_SUM_MAX];
    int  state;                   /* ST_AVAIL / ST_INST / ST_UPG */
    int  size;                    /* 字节（索引里没有就 0，如实） */
};

struct StModel {
    struct StPkg p[ST_MAX_PKGS];
    int n;
    int cat;                      /* 当前分类（ST_CAT_*） */
    int sel;                      /* 选中行：**包下标**（-1 = 没选） */
    int top;                      /* 列表首个可见行（过滤后序号，不是包下标） */
    int cnt[ST_CATS];             /* 六个分类各自的计数（含"全部/已安装/可升级"） */
    int sources;                  /* 索引里出现过的源类型数（native/linux/windows 去重） */
    char kw[ST_KW_MAX];           /* 搜索词（"" = 不过滤） */
};

/* ==================== 日志（环形）==================== */
#define ST_LOG_MAX     48
#define ST_LOG_LINE    104

/* ==================== 脏矩形 ====================
 * 只要 bbox：内核的 wl_surface_damage 两次之间会并成包围盒，合成器也只吃一个矩形
 * （kernel/wl64.cpp:731 的注释与 user/wm/wm.c 的 wm_blit_rect 都是这个口径）。
 * 所以这里**诚实地**只维护包围盒，不假装有"多矩形裁剪"。 */
struct StDirty {
    int n;
    int x0, y0, x1, y1;
};

/* ==================== 应用状态 ==================== */
#define ST_CMD_NONE     0
#define ST_CMD_LIST     1
#define ST_CMD_INSTALL  2
#define ST_CMD_REMOVE   3
#define ST_CMD_UPDATE   4     /* vpm update：先刷索引（list 读的是 lists 缓存，不先 update 会 skipped）*/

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
    int hot_row;                          /* 指针悬停的行（过滤后序号，-1 = 无） */
    int detail;                           /* 1 = 详情面板打开 */
    int detail_pkg;                       /* 详情对应的包下标（-1） */
    int kwfocus;                          /* ★ v0.12.20：搜索框有键盘焦点（1 = 字符进 kw） */
    int kwcaret;                          /* ★ v0.12.20：搜索框光标位置（0..kw 长度） */
    int logopen;                          /* 1 = 日志面板打开 */
    int dirty_side;                       /* 侧栏是否需要重画 */

    /* 日志 */
    char log[ST_LOG_MAX][ST_LOG_LINE];
    int logn, loghead;

    /* vpm 子进程 */
    int vpid;                             /* runner 的 pid（不是 vpm 的 pid） */
    int vcmd;                             /* 当前命令（ST_CMD_*） */
    int vcmd_pid;                         /* 本次 vpm 自己的 pid（runner 报回来更准，这里用 runner 记的） */
    int vcmd_code;                        /* 上一条命令的退出码 */
    int vcmd_lines;                       /* 上一条命令的输出行数 */
    char vjson[8192];                     /* list 命令的 JSON 正文（逐行追加） */
    int vjson_n;
    char vname[ST_NAME_MAX];              /* 当前安装/卸载的包名 */

    /* 进度（来自 /var/lib/vpm/progress，vpm 自己写的原子覆盖文本） */
    char phase[24];
    int pct;                              /* **单调不减**的进度（= vpm 各阶段 pct 的运行最大值） */
    int pct_raw;                          /* vpm 这一瞬间写的原值（可能回退：vpm 每装一个包都从 10 走到 100） */
    int prog_seen[16];                    /* 见过的 pct 原值（去重，用来证明至少 3 个不同阶段） */
    int nprog;
    int prog_changed;                     /* ★ v0.12.20：有新的进度行（来自管道），待打点+重画 */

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
/* 在一段多行 JSON（{"packages":[ {...}, ... ]}）里逐行取对象行；返回取到的对象数。
 * 这里刻意只用行扫描：vpm 的 JSON 是**一行一个对象**（out_line），行扫更省也更好读。 */
int st_json_objects(const char* text, const char** starts, int cap);

/* --- st_model.c --- */
void st_model_init(struct StModel* m);
void st_model_clear(struct StModel* m);
int  st_model_add(struct StModel* m, const struct StPkg* p);
void st_model_counts(struct StModel* m);
int  st_model_match(const struct StModel* m, int i);                 /* 是否属于当前分类+搜索 */
int  st_model_view(const struct StModel* m, int* out, int cap);      /* 可见包下标数组 */
int  st_model_find(const struct StModel* m, const char* name);
const char* st_cat_name(int cat);
void st_model_set_cat(struct StModel* m, int cat);

/* --- st_vpm.c --- */
/* ★ 预 fork 的 runner：**必须在 font_load/shm_map 之前**调用一次（fork 页预算 256 页）。 */
int  st_run_init(void);
int  st_run_submit(const char* line);
/* 非阻塞读 runner 的输出并按行切分：内部协议行（##ST-DONE）截走写 *code_out，
 * 其余行进日志（[STORE] vpm line "…"），list 命令同时进 a->vjson。返回处理的行数。 */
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
void st_paint_list(struct StApp* a);
void st_paint_status(struct StApp* a);
void st_paint_side(struct StApp* a);
void st_paint_top(struct StApp* a);
void st_paint_detail(struct StApp* a);
void st_paint_log(struct StApp* a);
/* 把累积的脏矩形一次交给内核（damage + commit + dispatch 一次合成） */
int  st_flush(struct StApp* a);

/* --- st_input.c --- */
int  st_click(struct StApp* a, int x, int y);
int  st_scroll(struct StApp* a, int n);
int  st_key(struct StApp* a, uint32_t code);
void st_row_rect(struct StApp* a, int vis, int* x, int* y, int* w, int* h);
void st_nav_rect(int i, int* x, int* y, int* w, int* h);

/* --- 共用动作（输入与任务文件都走这里 —— 验收脚本的证据就是这条路的打点）--- */
int  st_action_refresh(struct StApp* a);          /* vpm list --json */
int  st_action_update(struct StApp* a);           /* vpm update -> 接着自动 list */
int  st_action_install(struct StApp* a, const char* name);
int  st_action_remove(struct StApp* a, const char* name);
int  st_action_search(struct StApp* a, const char* kw);
int  st_action_open(struct StApp* a, const char* path);
/* 命令结束的统一回调（收到 runner 的 ##ST-DONE 时由主循环调用） */
void st_action_on_done(struct StApp* a, int code);
void st_action_setsel(struct StApp* a, int pkgidx);

/* --- st_task.c：/etc/store/task（验收链路写成文件；走的是 st_input.c 同一套函数）--- */
void st_task_load(struct StApp* a);
void st_task_tick(struct StApp* a, int dt_ms);

/* --- 日志 --- */
void st_log(struct StApp* a, const char* s);      /* 追加一行（去回车/截断） */
void st_logf(struct StApp* a, const char* fmt, ...);
void st_log_dump(struct StApp* a);                /* 打 [STORE] log 行（行数 + 末行） */

#endif /* VIMTU_ST_H */
