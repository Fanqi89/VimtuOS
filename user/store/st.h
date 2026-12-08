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
/* ★ 索引磁盘格式的唯一真源（64 B 头 + **定长记录**，第 i 条偏移 = VPIDX_HDR + i*头里的 rec_size）。
 *   v0.14.1 起记录有 v1=200 B / v2=328 B 两种（v2 尾部是 icon[128]），读侧两种都要能读；
 *   商店**不许**再抄一份 64/200/328 之类的常量，否则写侧改格式时读侧必然脱节。 */
#include "../vpm/vp_idx.h"

/* ==================== 窗口几何（客户区；标题栏由合成器画在画布之外）====================
 * ★ v0.14.1（方案 §B7/§B8）：窗口尺寸**运行时可变** —— wm 拖边/拖角 -> 35 号 wl_surface_resize
 *   -> 内核给拥有者投一条 V64_WL_EV_RESIZE(x=新w, y=新h) -> 商店走 st_action_resize 重排。
 *   所以：
 *     · shm 按**上限**一次性分配 ST_CAP_BYTES = 4 MiB（= 内核 WL64_MAX_PIXELS64 1,048,576 px * 4 B，
 *       kernel/wl64.h 的 WL64_MAX_PIXELS64*4 == proc64.h 的 SHM64_MAX_PAGES64*4KiB，逐值钉死）；
 *     · 实际用多少像素由当前 a->cv.w/h 决定（开机 = ST_W × ST_H = 900×560 = 504,000 px）；
 *     · **所有布局量都不再是常量**：见下面「运行时几何」那组宏（一律带参数 a = struct StApp*）。
 *   ST_W/ST_H 从"窗口尺寸"降级成"**开机尺寸**"：只用于 surface 创建、首屏 dirty 与打点。 */
#define ST_W            900                        /* 开机客户区宽（wl_surface_create 用它） */
#define ST_H            560                        /* 开机客户区高 */
#define ST_PX           (ST_W * ST_H)              /* 504000：**开机**像素数（不是上限） */
#define ST_CAP_PX       1048576                    /* 单 surface 像素上限（= WL64_MAX_PIXELS64） */
#define ST_CAP_BYTES    (ST_CAP_PX * 4)            /* 4194304 = 4 MiB（= shm 单对象上限） */
#define ST_BYTES        ST_CAP_BYTES               /* shm_create/shm_map 一次要这么多 */

/* 分区（像素，客户区坐标；y 向下）。这几个**不随窗口变**：顶栏高、侧栏宽、状态栏高。 */
#define ST_TOP_H        52                         /* 顶栏：搜索框 + 两个按钮 */
#define ST_SIDE_W       176                        /* 侧栏：分类 */
#define ST_STATUS_H     30                         /* 状态栏：仓库计数 + 进度条 */
#define ST_LIST_X       ST_SIDE_W                  /* 176 */
#define ST_LIST_Y       ST_TOP_H                   /* 52 */
/* ★ 列表区宽/高**不再是常量**：ST_LIST_W(a) / ST_LIST_H(a) 见「运行时几何」段。 */

/* ==================== Win10 风格卡片网格（★ v0.14.1：列数改成**运行时**，§B8）====
 * 公式（w = **当前**客户区宽，不是 900）： 
 *
 *   cols(w)  = clamp((w - ST_SIDE_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP), 1, ST_COLS_MAX)
 *            = clamp((w - 188) / 212, 1, 5)            ← ST_CARD_W 200 / GAP 12 / PAD 12 / SIDE_W 176
 *     阈值（逐值算过）：3 列 w>=824（900 -> 712/212=3.35 -> 3）
 *                       4 列 w>=1036（1100 -> 912/212=4.30 -> 4）
 *                       5 列 w>=1248（1280 -> 1092/212=5.15 -> 5）
 *                       2 列 w>=612；更窄 -> 1 列
 *   ★ 实现在 st_input.c 的 st_cols(w)（纯函数，唯一的列数真源）；a->cols 存当前值。
 *   ★ 为什么 ST_CARD_W 从 216 降到 200：QEMU 帧缓冲 1280×800 -> 窗口最宽 1280，
 *     5 列在 216 下要 1332 宽（物理不可达），200 下 1248 就够（§B7 的算术）。
 *
 *   row_h    = ST_CARD_H + ST_GAP = 124（**不随宽度/高度变**）
 *   vis_rows = (list_h - 2*ST_PAD + ST_GAP) / row_h       ← list_h = ST_LIST_H(a)（见 ST_ROWS(a)）
 *            = (478 - 24 + 12) / 124 = 3（900×560）
 *
 *   第 i 张卡片（i = **可见序**，0 起）： 
 *     x(i) = ST_LIST_X + ST_PAD + (i % cols) * (ST_CARD_W + ST_GAP)
 *     y(i) = ST_LIST_Y + ST_PAD + (i / cols) * row_h - scroll_y      scroll_y = top * row_h
 *
 *   ★ 列数**变化**了才整体重排（top=0、整窗 damage 一次）；没变化只按新 w/h 重排
 *     （见 st_input.c 的 st_action_resize 与 §B8 的"唯一允许的整窗 damage"）。
 *
 *   rows_all  = ceil(nview / cols)
 *   max_scroll(方案原式, 像素) = max(0, rows_all*row_h - ST_GAP + 2*ST_PAD - list_h)
 *   ★ 本实现把滚动**量化为整行**（dy = row_h，滚动条带才能 memmove），所以代码里用
 *     max_top = max(0, rows_all - vis_rows)；它与原式在"整行边界"上一致，
 *     差异只是最后可能少滚 (max_scroll % row_h) 个像素 —— 如实登记在交接单里。
 *
 *   命中测试（反解）：col = (mx - ST_LIST_X - ST_PAD) / (ST_CARD_W + ST_GAP)，
 *     行号同理用 scroll_y 还原，越界不算命中（见 st_input.c 的 st_hit_card）。
 * ============================================================================= */
#define ST_CARD_W       200
#define ST_CARD_H       112
#define ST_GAP          12
#define ST_PAD          12
#define ST_COLS_MAX     5                                        /* 列数上限（§B8：1280 宽最多 5 列） */
/* 行距 = 卡片高 + 间隙。**唯一**的行高常量：56px 单列时代那个 ST_ROW_H 已随旧几何删除，
 * 这里沿用方案 §3 的名字 row_h（不再有 "H2" 这种过渡名，也绝不并存第二套行高）。 */
#define ST_ROW_H        (ST_CARD_H + ST_GAP)                     /* 124 */
#define ST_GRID_STEP    (ST_CARD_W + ST_GAP)                     /* 212 */
#define ST_CARD_ICON    40                                       /* 卡片左上圆角色块 / 真图标目标区 */

/* 可见行数（纯函数：只吃列表区高，不碰窗口状态）—— 900×560 下 (478-24+12)/124 = 3。
 * 夹到 >= 1：窗口缩到 wm 的最小尺寸时也绝不出现 0 行（否则滚动/翻页会除出 0）。 */
static inline int st_rows_vis(int list_h) {
    const int n = (list_h - 2 * ST_PAD + ST_GAP) / ST_ROW_H;
    return (n < 1) ? 1 : n;
}
/* 覆盖型面板（详情 / 日志）的高度：取 min(设计高度, 列表区高)，再夹 >= 40（按钮行放得下）。
 * 900×560 下 372 / 200 —— 与改动前的常量**逐值相同**。 */
static inline int st_panel_h(int cap_h, int list_h) {
    int h = (list_h < cap_h) ? list_h : cap_h;
    return (h < 40) ? 40 : h;
}

/* ==================== 真图标缓存（★ v0.14.1：方案 §A5）====================
 * 一张卡片图标 = **一次**解码 + 之后每帧只 blit。key = **卷内绝对路径字符串**
 * （同一路径多张卡片只解一次）。
 * ★ v0.14.1 修（测试实测的真缺陷）：缓存**不能**保存 stb 竞技场里的指针 ——
 *   bump 分配器没有 free，第 2/3 次解码就把前一张的像素覆盖掉（解码 ok 与 cache hit 照打 =
 *   假绿，卡片却退成色块）。现在**解码成功后立刻**把图像缩成 ST_CARD_ICON×ST_CARD_ICON 的 RGBA
 *   写进该槽自己的固定缓冲，然后 stbi64_arena_reset() 把 arena 整片回收：
 *     · 槽里的像素与 arena 无关，后续解码永远覆盖不到它；
 *     · 绘制时是 40×40 -> 40×40 的直拷 + alpha 混合（每帧零缩放、零解码）。
 *   ★ v0.14.2：48 × 6400 B = 307,200 B 现在**不再进 .data**，而是启动时 mmap 一块
 *   "图标池"（本目录用 `-fno-zero-initialized-in-bss`，静态数组会把 307 KB 真的写进
 *   ELF 文件字节；mmap 池不进 ELF）。`px` 因此改成**指向池内本槽**的指针：
 *     · 分配失败 = px 为 0 -> st_img_icon 打 `reason=no-pool` 回退（绝不越界写）；
 *     · 槽内缓冲依旧与 stb 竞技场无关，"缓存永不失效"的确定性一分没减。
 */
#define ST_ICON_CACHE   48
#define ST_ICON_MAX_PX  256                                /* 单边像素上限（超过就回退，不解超大图） */
#define ST_ICON_EXT_MAX 5                                  /* ".jpeg" 这种 4 字符扩展名 + NUL */
#define ST_ICON_POOL_BYTES (ST_ICON_CACHE * ST_CARD_ICON * ST_CARD_ICON * 4)  /* 307,200 = mmap 池 */
struct StIcon {
    char     path[VPIDX_ICON];      /* 缓存 key（与索引记录的 icon 同一上限 128 B；系统图标名存 "pack:<sub>/<name>@<size>.png"） */
    int      w, h;                  /* **源图**尺寸（打点 src=<w>x<h> 用；画的时候是 40×40） */
    uint8_t* px;                    /* -> mmap 图标池里本槽的 40×40 RGBA（与 arena 无关） */
    uint32_t sha1;                  /* 解码时算的 sha256 前 4 字节（诊断/身份，不是完整哈希） */
    uint32_t last;                  /* 最近命中的帧号（LRU 依据） */
    uint8_t  used;
};

/* ==================== 分页（绝不整文件读进内存）====================
 * 一页 = 24 条（v2 记录 328 B → 7872 B；v1 旧库 200 B → 4800 B，两种都按头里的 rec_size 读）。
 * 屏上 3×3 = 9 张卡片，一页 8 行，滚到最后一行前自动拉下一页。
 * ST_PAGE_CAP = 96 = 4 页；满了以后**丢最早一页**再接（见 st_model 的追加逻辑），
 * 所以 5000 条也能一路滚下去，内存恒定 96 × sizeof(VpIdxRec) = 31488 B。 */
#define ST_PAGE         VPIDX_PAGE_DEF    /* 24（vp_idx.h 的默认页长，不另抄一份） */
#define ST_PAGE_CAP     96                /* >= 24*4 */
#define ST_DB_PATH      VP_FILE_INDEX     /* "/var/lib/vpm/index/vpm.db" */

/* 顶栏控件矩形。★ 右锚控件（两个按钮）与搜索框宽度**随窗口宽变**：见 ST_BTN_LOG_X(a) /
 * ST_BTN_REF_X(a) / ST_SEARCH_W(a)（「运行时几何」段）。x/y/h/宽高常量不变。 */
#define ST_SEARCH_X     16
#define ST_SEARCH_Y     11
#define ST_SEARCH_W_MAX 496                        /* 搜索框最大宽（900 宽时的原值） */
#define ST_SEARCH_H     30
#define ST_BTN_LOG_W    72
#define ST_BTN_REF_W    88
#define ST_BTN_Y        11
#define ST_BTN_H        30

/* 侧栏条目：6 项固定；第一项 y / 行距 */
#define ST_NAV_Y        (ST_TOP_H + 26)            /* 78 */
#define ST_NAV_H        36
#define ST_NAV_STEP     40
#define ST_NAV_X        8
#define ST_NAV_W        (ST_SIDE_W - 16)           /* 160 */

/* 详情面板（覆盖列表区；damage 高度 <= list_h < win_h —— 局部重绘的判据靠它）
 * ★ 宽度/高度随窗口变：ST_DET_X(a)/ST_DET_W(a)/ST_DET_H(a)（「运行时几何」段）。
 *   下面三个是**设计值**（900×560 时的原值），运行时由 st_panel_h 夹住。 */
#define ST_DET_INSET    36                         /* 面板离列表区左/右各内缩这么多 -> x=212, w=652 */
#define ST_DET_Y        (ST_LIST_Y + 22)           /* 74（不随窗口变） */
#define ST_DET_H_MAX    372

/* 日志面板（覆盖列表区下半）。★ y/高随窗口变：ST_LOGP_Y(a)/ST_LOGP_H(a)。 */
#define ST_LOGP_H_MAX   200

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
#define ST_DB_E_TRUNC   (-5)   /* 记录区被截断（头说的条数 × rec_size + 64 > 文件长度）（reason=truncated）*/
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
    /* 合成器 / 画布
     * ★ v0.14.1：cv.w/h 是**当前窗口尺寸**（初值 ST_W×ST_H=900×560），shm 缓冲按上限 4 MiB 一次分配
     *   —— 所以改窗口尺寸**不需要**重新 shm_create/shm_map，只改 cv.w/h（st_action_resize）。
     *   cols 是当前列数（st_cols(cv.w)），列数变了才整体重排。 */
    int surf, shm, seat, wm_pid;
    uint32_t* px;
    struct F64Canvas cv;
    struct Font64* font;
    int fl_latin, fl_cjk;                 /* 两个面的字节数（0 = 没装上，如实） */
    char app_title[64];
    int cols;                             /* ★ 运行时列数（1..ST_COLS_MAX）；reload/resize 时算 */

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

/* ==================== 运行时几何（★ v0.14.1：唯一真源 = a->cv.w/h + a->cols）====================
 * 纪律：布局里**不许**再出现"按 900×560 写死的量"。下面每一条都从 a->cv.w/h 派生，
 *   并且对下限做过夹取（wm 的最小窗口 = 320×240 外框 -> 客户区约 318×213 也不会算出负宽）。
 * ★ **900×560 下逐值等于改动前的常量**（每条都在行尾标了原值），所以派生化本身
 *   **不产生任何像素差**；本轮唯一的视觉变化是 ST_CARD_W 216 -> 200（§B7/B8 授权的常量改动）。
 *   用法一律是 ST_XXX(a)（a = struct StApp*），函数式宏 -> 漏改的裸用会直接编译失败。 */
#define ST_WIN_W(a)     ((a)->cv.w)                              /* 当前客户区宽 */
#define ST_WIN_H(a)     ((a)->cv.h)                              /* 当前客户区高 */
#define ST_LIST_W(a)    (ST_WIN_W(a) - ST_SIDE_W)                /* 900 时 724 */
#define ST_LIST_H(a)    (ST_WIN_H(a) - ST_TOP_H - ST_STATUS_H)   /* 560 时 478 */
#define ST_ROWS(a)      st_rows_vis(ST_LIST_H(a))                /* 560 时 3（见 st_rows_vis） */
#define ST_CARDS_VIS(a) ((a)->cols * ST_ROWS(a))                 /* 900×560 / 3 列时 9 */
#define ST_DET_X(a)     (ST_LIST_X + ST_DET_INSET)               /* 900 时 212 */
#define ST_DET_W(a)     (ST_LIST_W(a) - 2 * ST_DET_INSET)        /* 900 时 652 */
#define ST_DET_H(a)     st_det_h(ST_DET_H_MAX, ST_LIST_H(a), ST_WIN_H(a))  /* 900 时 372 */
#define ST_LOGP_H(a)    st_panel_h(ST_LOGP_H_MAX, ST_LIST_H(a))  /* 900 时 200 */
#define ST_LOGP_Y(a)    (ST_LIST_Y + ST_LIST_H(a) - ST_LOGP_H(a))/* 900 时 330 */
#define ST_BTN_LOG_X(a) (ST_WIN_W(a) - 16 - 88 - 8 - 72)         /* 900 时 716 */
#define ST_BTN_REF_X(a) (ST_WIN_W(a) - 16 - 88)                  /* 900 时 796 */
/* 搜索框：最大 496；窗口窄到两个右锚按钮要贴上来时按剩余宽度收（下限 120，仍能看清一个字）。
 * 900 宽：900 - (16+88+8+72) - 16 - 8 = 692 -> 取 496（与原常量逐值相同）。 */
#define ST_SEARCH_W(a)  st_search_w(ST_WIN_W(a))                 /* 900 时 496 */
static inline int st_search_w(int win_w) {
    int w = win_w - (16 + 88 + 8 + 72) - 16 - 8;
    if (w > ST_SEARCH_W_MAX) w = ST_SEARCH_W_MAX;
    return (w < 120) ? 120 : w;
}
/* ==================== ★ v0.14.2：小窗口下的**运行时夹取**（store_min64 的 R4c/R4d/R4e/R10a）
 * 背景（实测，见交接单 §3）：客户区缩到 318×214 时
 *   · 卡片宽写死 200 > 列表区宽 142 ⇒ 卡片画到画布外（R4e/R4d）；
 *   · 侧栏 6 条按步距 40 排到 y=318 > 侧栏底 210（R10a）；
 *   · 详情面板底 74+158=232 > 状态栏顶 184（R4c）；关闭按钮 x=dx+166 也可能出画布（R4d）。
 * 纪律：**上面那些 `#define` 一律保持纯整数字面量** —— tests 的 consts() / store_geometry()
 *   都靠 `^#define X (\d+)$` 的正则读值，改成表达式会让判据静默用旧值或直接退出码 2。
 *   所以夹取一律写在这里的 inline 函数里，宏只当"设计值/上限"用。
 * ★ 900×560 下这三个函数逐值等于原常量（200 / 40 / 36 / 372 / 378），像素零差。 */
#define ST_CARD_W_MIN   96                     /* 卡片最窄：图标 40 + 两侧内缩 12*2 + 余量 */
static inline int st_card_w(const struct StApp* a) {
    int w = ST_LIST_W(a) - 2 * ST_PAD;         /* 列表区可用宽：900 时 700 -> 取 200 */
    if (w > ST_CARD_W) w = ST_CARD_W;
    if (w < ST_CARD_W_MIN) w = ST_CARD_W_MIN;
    return w;
}
/* 侧栏条目步距：可用高 = 列表区高 - 首项之前让出的 26 px；6 条平分。
 * 900×560: (478-26)/6 = 75 -> 仍取 ST_NAV_STEP(40)；318×214: (158-26)/6 = 22。 */
static inline int st_nav_step(const struct StApp* a) {
    const int avail = ST_LIST_H(a) - (ST_NAV_Y - ST_LIST_Y);
    int s = avail / ST_CATS;
    if (s > ST_NAV_STEP) s = ST_NAV_STEP;
    return (s < 8) ? 8 : s;
}
static inline int st_nav_h(const struct StApp* a) {
    int h = st_nav_step(a) - 4;
    if (h > ST_NAV_H) h = ST_NAV_H;
    return (h < 6) ? 6 : h;
}
/* 详情面板高：在 st_panel_h 之上再夹"不许压到状态栏"。900 时仍是 372。 */
static inline int st_det_h(int cap_h, int list_h, int win_h) {
    int h = st_panel_h(cap_h, list_h);
    const int maxh = win_h - ST_STATUS_H - ST_DET_Y;   /* 900: 456；318×214: 110 */
    if (maxh >= 40 && h > maxh) h = maxh;
    return (h < 40) ? 40 : h;
}
/* 详情面板"关闭"按钮的 x（宽固定 104）：优先 dx+166（900 下的原值），
 * 但右不出画布。900: 378（与原值逐值相同）；318×214: 夹到 210。 */
static inline int st_det_btn_x(const struct StApp* a) {
    int x = ST_DET_X(a) + 166;
    const int maxx = ST_WIN_W(a) - 4 - 104;
    if (x > maxx) x = maxx;
    return x;
}
/* 「安装/卸载」按钮的宽：132 与 dx+22 是设计值，窄窗口下按面板可用宽收（左右各 22 内缩）。
 * ★ 实测（本轮定因）：318 宽下原来固定 132 => 按钮 x=234..366 > 318（右缘被画布切掉 48 px，
 *   文字也偏出按钮）；900×560 下 dw=652 => 608 -> 仍取 132，像素零差。 */
static inline int st_det_act_w(const struct StApp* a) {
    const int w = ST_DET_W(a) - 44;
    return (w > 132) ? 132 : ((w < 26) ? 26 : w);
}
/* 侧栏底部"引擎状态"块的 y；返回 <0 表示这一块在当前尺寸下放不下（整块跳过，不许画到框外）。 */
static inline int st_side_foot_y(const struct StApp* a) {
    const int y0 = ST_NAV_Y + ST_CATS * st_nav_step(a) + 22;
    const int bottom = ST_WIN_H(a) - ST_STATUS_H;
    return (y0 + 60 > bottom) ? -1 : y0;
}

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
/* ★ v0.14.1：位图原语（**不引入浮点、不用 SSE**）——
 *   最近邻缩放 + 整数 alpha 混合，把 px（comp=3 的 RGB 或 comp=4 的 RGBA）画进目标矩形。
 *   裁剪到画布：越界像素一个都不写。目标区就是 ST_CARD_ICON(40×40)。
 *   为什么是最近邻而不是双线性：卡片图标 40×40，源图 ≤256×256；双线性要权重表/浮点，
 *   而本文件的纪律是纯整数（见 st_fill/st_vgrad 的环形渐变也是逐行整数 lerp）。 */
void st_blit_fit(struct StApp* a, int dx, int dy, int dw, int dh,
                 const uint8_t* px, int sw, int sh, int comp);
/* 圆角遮罩：把 (x,y,w,h,r) 圆角矩形**之外**的四个角填成 color（真图标贴完后盖回卡片底色用）。
 *   复用本文件的 round_inset，与 st_round 同一套整数公式（几何完全一致）。 */
void st_round_cut(struct StApp* a, int x, int y, int w, int h, int r, uint32_t color);
/* ★ v0.14.1：最近邻缩放（**纯函数**，不碰画布、不引入浮点）——
 *   把 src(sw×sh, comp=3 RGB 或 4 RGBA) 缩成 dst(dw×dh) 的 **RGBA**（alpha 缺失补 255）。
 *   st_blit_fit 与 st_img.c 的"解码后立刻缩进缓存槽"共用这**一份**逻辑（不许两套缩放口径）。 */
void st_scale_nn_rgba(uint8_t* dst, int dw, int dh,
                      const uint8_t* src, int sw, int sh, int comp);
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
/* ★ v0.14.1：头里的 ver（1 = 旧库 200 B 记录、2 = 328 B）与记录宽度（字节）。
 *   st_img.c 用它区分 `reason=old-index`（v1 库的 icon 一律是空串）与 `reason=no-path`。 */
int st_db_ver(void);
int st_db_rec(void);
/* 按偏移只读一页（1 起）：第 i 条在 VPIDX_HDR + i*头里的 rec_size，读 n*rec_size 字节。
 * ★ v1 旧库（200 B）也在内部**规整**成 struct VpIdxRec（icon 是空串），调用方不用关心版本。 */
int st_db_page(int page, struct VpIdxRec* out, int cap, int* got);

/* --- st_img.c：真图标解码 + 缓存（★ v0.14.1，唯一编译 stb_image 的商店 TU）--- */
/* 竞技场就绪（mmap 512 KiB）。返回 1 = ok；0 = mmap 失败（之后 st_img_icon 一律回退）。幂等。 */
int  st_img_init(void);
/* 每帧开头调一次：记下帧号（decode count 打点要它）+ 复位"每帧只打一次"的闸门。 */
void st_img_frame(int frame);
/* 解析一条索引记录的 icon 并拿到像素：1 = 有真图（st_img_pixels/size/comp 同步可读）；
 * 0 = 回退（调用方画色块 + 首字母）。**内部缓存**：同一路径第二次起只命中缓存、不再解码。
 * 所有回退分支都打 `[STORE] icon fallback name=<pkg> icon=<原文> reason=<…>`。 */
int  st_img_icon(const char* name, const char* icon);
int  st_img_size(int* w, int* h);      /* 成功时可画的尺寸（= ST_CARD_ICON×ST_CARD_ICON，槽里已缩好） */
int  st_img_comp(void);                /* 恒为 4（槽里统一 RGBA） */
const uint8_t* st_img_pixels(void);    /* 40×40 RGBA（按 st_img_comp 解释）；失败时 NULL */
/* ★ v0.14.1：**按包精确清缓存**（不是整片清）。
 *   pkg 非空 -> 只丢掉 path 里含 "/<pkg>/" 的槽（icon 约定是 /usr/share/<pkg>/icon.png），
 *              清不到就打 evict=none；pkg 为空 -> 整片清（索引被 update 整份重建时才用）。
 *   打点：`[STORE] icon clear scope=<pkg|all> n=<n>`（清不到时再加 `evict=none`）。
 *   返回清掉的槽数。 */
int  st_img_cache_clear(const char* pkg);

/* --- st_model.c：一页记录 + 六个分类 + 可见序 --- */
void st_model_init(struct StModel* m);
void st_model_clear(struct StModel* m);                              /* 清空已加载页（保留 kw/cat） */
/* ★ v0.14.1：列数与可见行数都**运行时**，所以这几个函数的 cols / rows_vis 由调用方传
 *   （= a->cols 与 ST_ROWS(a)，唯一真源在 StApp）。不在 StModel 里另存一份 —— 两份状态必然漂移。 */
void st_model_counts(struct StModel* m, int cols, int rows_vis);     /* 重算 cnt[]/sources/view[]/nview */
int  st_model_match(const struct StModel* m, int i);                 /* 记录 i 是否属于当前分类+搜索 */
int  st_model_view(const struct StModel* m, int* out, int cap);      /* 可见 pg 下标数组（= view） */
int  st_model_find(const struct StModel* m, const char* name);       /* 已加载页里按包名找（返回 pg 下标） */
const char* st_cat_name(int cat);
void st_model_set_cat(struct StModel* m, int cat, int cols, int rows_vis);
/* 追加一页记录（cap 由 ST_PAGE_CAP 兜住；满了丢最早一页，返回实际追加条数） */
int  st_model_append(struct StModel* m, const struct VpIdxRec* recs, int n, int* dropped, int cols);
int  st_model_state(const struct VpIdxRec* r);                       /* VPIDX_ST_* -> ST_* */
int  st_model_rows(const struct StModel* m, int cols);                /* 可见总行数 = ceil(nview/cols) */
int  st_model_max_top(const struct StModel* m, int cols, int rows_vis);  /* 最大首行号（行量化） */

/* --- st_vpm.c --- */
/* ★ 预 fork 的 runner：**必须在 font_load/shm_map 之前**调用一次（fork 页预算 256 页）。 */
int  st_run_init(void);
int  st_run_submit(const char* line);
/* ★ v0.14.1：带命令名的同一入口（失败/重叠时的打点要 `cmd=<name>`，见 st_vpm.c）。
 *   **协议不变**：写给 runner 的字节流仍然是 `<line>\n`（一次写完，不再"先 line 再单独换行"）。 */
int  st_run_submit_named(const char* line, const char* cmd);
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
/* ★ v0.14.1（B8）：列数的**唯一**真源（纯函数，不读任何全局状态）：
 *     cols(w) = clamp((w - ST_SIDE_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP), 1, ST_COLS_MAX)
 *            = clamp((w - 188) / 212, 1, 5)
 *   900 -> 3（与旧的编译期 ST_GRID_COLS 逐值相同）、1100 -> 4、1280 -> 5、612 -> 2、更窄 -> 1。 */
int  st_cols(int w);
int  st_click(struct StApp* a, int x, int y);
int  st_scroll(struct StApp* a, int n);
int  st_key(struct StApp* a, uint32_t code);
/* 卡片矩形：vis = **可见序**（第 vis%cols 列 / 第 vis/cols 行，按 top 换算 scroll_y） */
void st_card_rect(struct StApp* a, int vis, int* x, int* y, int* w, int* h);
int  st_click_card_slot(struct StApp* a, int slot);     /* 任务文件 clickrow：点视口内第 slot 张卡片（0 基） */
void st_nav_rect(struct StApp* a, int i, int* x, int* y, int* w, int* h);
int  st_hit_card(struct StApp* a, int mx, int my);      /* 返回命中卡片的可见序；-1 = 没命中 */
int  st_hover(struct StApp* a, int mx, int my);         /* 悬停切换：只脏旧卡片 + 新卡片两个矩形 */

/* --- 共用动作（输入与任务文件都走这里 —— 验收脚本的证据就是这条路的打点）--- */
/* ★ 重载第 1 页并重绘（update / refresh 的 ##ST-DONE 必走一步，304/无变化也一样） */
int  st_action_reload(struct StApp* a, const char* why);
/* ★ v0.14.1（B6/B8）：窗口尺寸变了（内核 V64_WL_EV_RESIZE 带过来的新 w/h）。
 *   校验（w/h>0、w*h<=ST_CAP_PX、35 号返回 -6 -> enospc 且**不改本地尺寸**）
 *   -> 通过则改 a->cv.w/h、重算 a->cols；**列数变了**才 st_model_counts + top=0 + hot_card=-1
 *   + 整窗 damage 一次（本轮唯一允许的整窗 damage），列数没变只重排（changed=0）。
 *   返回 0 = 接受（尺寸已改）；<0 = 拒绝（画布尺寸一个像素都没动）。 */
int  st_action_resize(struct StApp* a, int w, int h);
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
