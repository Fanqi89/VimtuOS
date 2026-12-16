// desktopops64.cpp - ★ P5：桌面交互细节实现（右键菜单 / 玻璃选择框 / 回收站 / 桌面图标集合）
//   设计说明、打点格式、持久化键都在 desktopops64.h 顶部；这里只写实现。
//
// 几条硬约束（改之前先读）：
//   1) **所有颜色/圆角/阴影/时长都从 theme64 Token（+ p2ui 工具箱）取**，本文件不写死视觉数字；
//      唯一例外是"桌面图标单元格尺寸"（与 gui64.cpp 的 ICON_W/ICON_CELL 一致的那组布局常数，
//      它是外壳布局的一部分，不是视觉 Token）。
//   2) **兼容既有验收**：`[UI] selbox x0=...`（鼠标闭环定位）、`[UI] desktop icon select kind=`、
//      `[UI] desktop icon open kind=`、`[UI] icon drag idx=..`、`[CONF64] icon i moved to x,y`
//      这几行由本模块原样打出（gui_modern64_test 的闭环探测依赖第一行）。
//   3) 选择框**框内一个像素都不铺**（需求：框中间全透明，能看到被框选的图标/文件）。
#include "desktopops64.h"
#include "gui64.h"
#include "fb.h"
#include "font.h"
#include "theme64.h"
#include "gfx64.h"
#include "startmenu64.h"     // P2 UI 工具箱（p2ui_*：亚克力/混合圆角/线性图标/文本）
#include "config64.h"
#include "debug64.h"
#include "x86_64.h"
#include "icons64.h"          // ★ 应用快捷方式的图标：包里的系统图标 / 注册表里的 PNG 文件
#include "panic64.h"          // ★ v0.11.1：帧内写 /etc/desktop.links 时临时停看门狗
#include "app64.h"            // ★ 应用注册表（/etc/apps.json）：桌面快捷方式的单一真源
#include "vfs64.h"            // ★ v0.11.1：/etc/desktop.links 的读写（系统卷按槽操作，见 vfs64_write_on64）
#include "fs64.h"              // ★ v0.11.7：fs64_current_vol64（拖拽源卷）
#include "deskdir64.h"        // ★ v0.11.7：桌面 = 真实文件夹（<home>/Desktop 的唯一读写入口）
#include "trash64.h"          // ★ v0.11.7：删桌面条目 = 真的进 /Recycle（与 explorer 共用同一套回收站）
// ---- 桌面图标单元格（与 gui64.cpp 的 ICON_W/ICON_CELL_W/ICON_CELL_H 一致）----
#define DOPS_ICON_W      48
#define DOPS_CELL_W      88
#define DOPS_CELL_H      84
#define DOPS_ICON_X0     24      // 默认位置（= config64 的 ui.icon*.x/y 默认值）
#define DOPS_ICON_Y0     24
#define DOPS_ICON_DY     84
// ★ v0.12.13：桌面标签的三条尺子（标签宽度 / 脏区外扩）必须是**同一套数字**。
//   根因：旧实现把 tw = p2ui_text_w64(名字) 原样铺成"文字宽 + 8"的底板，而底板是按 48 的图标居中的 ——
//   "我的电脑/新建文件夹"这类 4~5 个汉字 ≈64~80px，底板左缘跑到 x-12/x-20，
//   而图标脏区固定是 (x-6, y-6, 100, 96)（gui64.cpp），左侧 6~14px 永远不被重绘 -> 残影/半截字。
//   现在：① 标签**按整字符**截断到 DOPS_LABEL_MAX_W（超了补 ".."），底板因此最多左越界
//   (DOPS_LABEL_MAX_W - DOPS_ICON_W)/2 + 4 = 16px；② 脏区左右外扩到 DOPS_DIRTY_L/W 覆盖这段越界，
//   与 gui64.cpp 里的 dirty_add 算式逐字一致（画到哪里就脏到哪里）。
#define DOPS_LABEL_MAX_W 72      // 标签可用宽度上限（≈4 个汉字；再宽就 ".." 掉）
#define DOPS_DIRTY_L     20      // 脏区左外扩（= 底板最大左越界 16 + 余量 4）
#define DOPS_DIRTY_W     (DOPS_CELL_W + 28)   // 脏区宽（= 左外扩 20 + 单元格 88 + 右余量 8）
#define DOPS_DIRTY_H     (DOPS_CELL_H + 12)   // 脏区高（与旧口径一致：上下各 6px 余量）
// ★ P7a-7：桌面网格（吸附 + 占用避让；与图标单元格同尺寸，改单元格=改网格）
#define DOPS_GRID_W   DOPS_CELL_W
#define DOPS_GRID_H   DOPS_CELL_H
#define DOPS_GRID_X0  DOPS_ICON_X0
#define DOPS_GRID_Y0  DOPS_ICON_Y0

// ==================== 状态 ====================
struct DeskItem {
    int  kind;
    int  app;                              // kind == DESKOPS_KIND_APP 时有效（注册表下标）
    int  x, y;
    int  dir;                              // ★ v0.11.1：kind == DESKOPS_KIND_FILE 时有效（1 = 文件夹）
    char letter;                           // ★ v0.11.1：文件快捷方式所在卷字母（'C' 等；0 = 未知）
char path[DESKOPS_LINK_PATH_MAX];      // 桌面文件项：**卷内完整路径**（= <home>/Desktop/<名字>）
    uint32_t size;                         // ★ v0.11.7：字节数（目录 = 0；属性面板/日志用）
};
static DeskItem g_items[DESKOPS_MAX_ITEMS];
static int      g_n = 0;
static int      g_recycle[DESKOPS_RECYCLE_MAX];
static int      g_rec_n = 0;
static char     g_set_cache[CFG64_STR_MAX];
static uint32_t g_tick_div = 0;
static uint32_t g_reg_gen_seen = 0;  // ★ 已消化的注册表世代号（纯内存比较；说明见 desktopops64_tick64）
static int      g_rec_empty_logged = 0;      // "空回收站" 打点只在状态变化时打一次（防刷屏）
static int      g_tr_dirty = 1;              // ★ v0.11.7：/Recycle 的真实条目行缓存需要重读
static uint32_t g_fs_gen_seen = 0;           // ★ v0.11.7：已消化的 VFS 变更世代号（纯内存比较）
// ★ P7a-9：桌面**多选集合**（Windows 方案；详见 desktopops64.h 的说明）。
static int  g_sel[DESKOPS_MAX_ITEMS];
static int  g_sel_n = 0;
static int  g_sel_anchor = -1;                            // Shift 范围选锚点（最近一次单选的下标）
static int  g_drag_base_x[DESKOPS_MAX_ITEMS];             // 组拖动：每个选中项的起点
static int  g_drag_base_y[DESKOPS_MAX_ITEMS];
static int  g_drag_active = 0;

// 右键菜单
struct DeskMenuItem { unsigned char id; const char* en; const char* zh; unsigned char enabled; const char* why; };
static const DeskMenuItem kMenu[] = {
    { 0, "View",            "查看",      0, "no submenu in this batch"          },
    { 1, "Sort by",         "排序方式",  0, "no submenu in this batch"          },
    { 2, "Refresh",         "刷新",      1, nullptr                             },
    { 3, "NewFolder",       "新建文件夹", 1, nullptr                            },
    { 4, "Paste",           "粘贴",      0, "no clipboard in this batch"         },
    { 5, "Personalize",     "个性化",    1, nullptr                             },
    { 6, "Display settings","显示设置",  1, nullptr                             },
    { 7, "Open terminal",   "打开终端",  1, nullptr                             },
};
#define DOPS_MENU_N ((int)(sizeof(kMenu) / sizeof(kMenu[0])))
#define DOPS_MENU_ID_VIEW      0
#define DOPS_MENU_ID_SORT      1
#define DOPS_MENU_ID_REFRESH   2
#define DOPS_MENU_ID_NEWFOLDER 3
#define DOPS_MENU_ID_PASTE     4
#define DOPS_MENU_ID_PERSON    5
#define DOPS_MENU_ID_DISPLAY   6
#define DOPS_MENU_ID_TERM      7
// ★ P7a-8：当前打开的菜单用哪张条目表（桌面空白菜单 = kMenu；图标右键 = kIconMenu）
static const DeskMenuItem* g_menu_tbl = kMenu;
static int  g_menu_n = DOPS_MENU_N;
static int  g_menu_icon = -1;                // >=0 = 图标右键菜单的目标项下标

// ★ P7a-8：**针对某个桌面图标**的右键菜单（复用同一套菜单绘制/命中，只换条目表）
static const DeskMenuItem kIconMenu[] = {
    { 0, "Open",       "打开",   1, nullptr },
    { 1, "Rename",     "重命名", 0, "no inline rename editor in this batch" },
    { 2, "Delete",     "删除",   1, nullptr },
    { 3, "Properties", "属性",   1, nullptr },
};
#define DOPS_ICONMENU_N ((int)(sizeof(kIconMenu) / sizeof(kIconMenu[0])))
#define DOPS_ICONMENU_ID_OPEN   0
#define DOPS_ICONMENU_ID_RENAME 1
#define DOPS_ICONMENU_ID_DELETE 2
#define DOPS_ICONMENU_ID_PROPS  3

static void icon_menu_action(int idx) {
    if (idx < 0 || idx >= DOPS_ICONMENU_N) return;
    const DeskMenuItem& it = kIconMenu[idx];
    const int target = g_menu_icon;
    const int kind = (target >= 0 && target < g_n) ? g_items[target].kind : -1;
    const char* done = "1";
    const char* why = "";
    if (!it.enabled) { done = "0"; why = it.why ? it.why : "disabled"; }
    else {
        switch (it.id) {
            case DOPS_ICONMENU_ID_OPEN:
                if (kind == DESKOPS_KIND_MYPC) app_mypc_open64();
                else if (kind == DESKOPS_KIND_RECYCLE) app_recycle_open64();
                else if (kind == DESKOPS_KIND_APP) {
                    // ★ 应用快捷方式：走注册表启动入口（与开始菜单同一条路）
                    if (target >= 0) {
                        dbg64_line_begin64();
                        dbg64_str("[DESK64] icon menu open app=");
                        dbg64_dec((uint64_t)g_items[target].app);
                        dbg64_str(" exec=");
                        dbg64_str(app64_reg_exec64(g_items[target].app));
                        dbg64_nl();
                        dbg64_line_end64();
                        (void)app_launch_exec64(app64_reg_exec64(g_items[target].app), "desktop-menu");
                    }
                }
                else if (kind == DESKOPS_KIND_FILE) {
                    // ★ v0.11.1：文件快捷方式 —— 打开它所在的目录（explorer 里选中该条目）
                    if (target >= 0) {
                        dbg64_line_begin64();
                        dbg64_str("[DESK64] icon menu open file path=");
                        dbg64_str(g_items[target].path);
                        dbg64_nl();
                        dbg64_line_end64();
                        explorer64_open_path64(g_items[target].path, desktopops64_file_letter64(target));
                    }
                }
                else app_term_open64();
                why = "opened";
                break;
            case DOPS_ICONMENU_ID_DELETE:
                if (target >= 0) { (void)desktopops64_recycle_add64(target); why = "moved to recycle bin"; }
                break;
            case DOPS_ICONMENU_ID_PROPS:
                why = "kind/pos reported by [DESK64] item line";
                break;
            default:
                done = "0"; why = "not implemented";
                break;
        }
    }
    dbg64_line_begin64();
    dbg64_str("[DESK64] icon menu action idx=");
    dbg64_dec((uint64_t)target);
    dbg64_str(" kind=");
    dbg64_dec((uint64_t)(kind < 0 ? 0 : kind));
    dbg64_str(" id=");
    dbg64_dec((uint64_t)it.id);
    dbg64_str(" name=");
    dbg64_str(gui64_lang_zh() ? it.zh : it.en);
    dbg64_str(" done=");
    dbg64_str(done);
    dbg64_str(" why=");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}

static int  g_menu_open = 0;
static int  g_menu_x = 0, g_menu_y = 0, g_menu_w = 0, g_menu_h = 0;
static int  g_menu_hover = -1;
static int  g_menu_item_h = THEME64_POP_ROW;

// 玻璃选择框
static int  g_sel_active = 0;
static int  g_sel_x0 = 0, g_sel_y0 = 0, g_sel_x1 = 0, g_sel_y1 = 0;
static int  g_sel_sel = -1;
static int  g_sel_logged = 0;
// ★ v0.12.13：**上一帧**的选择框矩形（框选残影的根因就在这里补）。
//   旧实现每帧只把**新**矩形标脏，旧矩形从来不标 —— 往回缩或快速换向时，旧边线没有任何人重绘，
//   屏幕上就留下多条残框（用户报的"框选拖影"）。现在 update/end 都把旧框与新框一起标脏。
static int  g_sel_px = 0, g_sel_py = 0, g_sel_pw = 0, g_sel_ph = 0;
static int  g_sel_pvalid = 0;

// 回收站窗口
static Window* g_rec_win = nullptr;
static int  g_rec_sel = -1;
static int  g_rec_confirm = -1;              // >= 0 = 二次确认中的回收站项（**确认前不删**）

// ==================== 小工具（内核里没有 libc）====================
static bool s_eq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void s_cpy(char* d, const char* s, int cap) {
    int i = 0;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}

// 图标名（按 kind；语言跟随外壳）
static const char* item_name(int kind) {
    if (kind == DESKOPS_KIND_MYPC)    return gui64_tr("My Computer", "我的电脑");
    if (kind == DESKOPS_KIND_RECYCLE) return gui64_tr("Recycle Bin", "回收站");
    if (kind == DESKOPS_KIND_TERM)    return gui64_tr("Terminal", "终端");
    if (kind == DESKOPS_KIND_FILE)    return gui64_tr("File", "文件");
    return gui64_tr("NewFolder", "新建文件夹");
}

// 路径的 basename（不含目录；结尾是 '/' 时返回空串 —— 桌面不显示这种路径）
static const char* base_name64(const char* path) {
    if (!path) return "";
    const char* b = path;
    for (const char* p = path; *p; p++) if (*p == '/') b = p + 1;
    return b;
}

// ★ 应用快捷方式的名字：注册表里那条（用户应用显示名）；内置项仍按 kind 翻译
// ★ v0.11.1：文件快捷方式的名字 = 路径 basename（**不读盘**，纯字符串切分）
static const char* item_name_of(const DeskItem& it) {
    if (it.kind == DESKOPS_KIND_APP) {
        const char* n = app64_reg_name64(it.app);
        return (n && n[0]) ? n : gui64_tr("Application", "应用");
    }
    if (it.kind == DESKOPS_KIND_FILE) {
        const char* b = base_name64(it.path);
        return b[0] ? b : gui64_tr("File", "文件");
    }
    return item_name(it.kind);
}

// ★ 应用快捷方式同步：桌面项 = 内置集合（config）+ 注册表里 desktop=1 的用户应用。
//   返回 1 = 有变化（调用方重绘）。位置：注册表里有就用；否则挑第一个空格并写回注册表。
static int app_items_sync64();
static int app_item_at64(int reg);
// 第一个空闲网格单元（不含任何项）
static void first_free_cell64(int* ox, int* oy) {
    for (int r = 0; r < 32; r++) {
        for (int c = 0; c < 32; c++) {
            const int x = DOPS_GRID_X0 + c * DOPS_GRID_W;
            const int y = DOPS_GRID_Y0 + r * DOPS_GRID_H;
            const int sw = gui64_screen_w(), sh = gui64_screen_h() - gui64_taskbar_h();
            if (sw > 0 && x > sw - DOPS_CELL_W - 2) continue;
            if (sh > 0 && y > sh - DOPS_CELL_H) continue;
            int taken = 0;
            for (int k = 0; k < g_n; k++) if (g_items[k].x == x && g_items[k].y == y) { taken = 1; break; }
            if (!taken) { *ox = x; *oy = y; return; }
        }
    }
    *ox = DOPS_ICON_X0; *oy = DOPS_ICON_Y0;
}
// 注册表下标 -> 画图标（三层优先级，与开始菜单同一条口径：文件 -> 系统图标名 -> 程序化）
static void draw_app_shortcut_icon64(int reg, int x, int y, int size) {
    const char* icon = app64_reg_icon64(reg);
    if (icon && icon[0] == '/' && icons64_draw_file64(icon, x, y, size, 255) == 0) return;
    const int kind = icons64_kind_by_name64(icon);
    const uint32_t pal = (kind > 0) ? icons64_app_color64(kind) : rgb(255, 255, 255);
    if (kind > 0 && icons64_draw_kind64(kind, x, y, size, pal, 255) == 0) return;
    p2ui_icon64(P2UI_ICON_PLUS, x, y, size, pal, 255);
}

// ==================== 持久化（ui.desktop.icons = "桌面集合|回收站集合"）====================
// ★ v0.11.1：**文件快捷方式（kind 9）不进这个串** —— 只编码 0..7 的内置项，
//   它们自己的持久化在 /etc/desktop.links（见下面的 links_*）。这里统一跳过，
//   于是既有键的字节与 v0.11.0 完全一致（既有验收对 ui.desktop.icons 的断言不受影响）。
static void build_set_str64(char* buf, int cap) {
    int n = 0, k = 0;
    for (int i = 0; i < g_n && n < cap - 3; i++) {
        const int kind = g_items[i].kind;
        if (kind < 0 || kind > 7) continue;          // 应用(8)/文件(9) 都有各自的真源
        if (k++) buf[n++] = ',';
        buf[n++] = (char)('0' + (kind % 10));
    }
    if (n < cap - 1) buf[n++] = '|';
    for (int i = 0; i < g_rec_n && n < cap - 3; i++) {
        if (i) buf[n++] = ',';
        buf[n++] = (char)('0' + (g_recycle[i] % 10));
    }
    if (n >= cap) n = cap - 1;
    buf[n] = 0;
}
static void set_cache_sync(void) {
    char buf[CFG64_STR_MAX];
    build_set_str64(buf, (int)sizeof(buf));
    s_cpy(g_set_cache, buf, (int)sizeof(g_set_cache));
    cfg64_set_desktop_icons64(buf);
}
static void set_cache_only(void) {
    char buf[CFG64_STR_MAX];
    build_set_str64(buf, (int)sizeof(buf));
    s_cpy(g_set_cache, buf, (int)sizeof(g_set_cache));
}

// 项的默认位置（内置 3 项用既有 ui.icon*.x/y；文件夹按槽位排）
static void item_default_pos(int kind, int* x, int* y) {
    if (kind >= 0 && kind <= 2) { *x = cfg64_icon_x64(kind); *y = cfg64_icon_y64(kind); }
    else { *x = DOPS_ICON_X0; *y = DOPS_ICON_Y0 + kind * DOPS_ICON_DY; }
    const int sw = gui64_screen_w(), sh = gui64_screen_h();
    if (sw > 0 && sh > 0) {
        if (*x > sw - DOPS_CELL_W - 2) *x = sw - DOPS_CELL_W - 2;
        if (*y > sh - gui64_taskbar_h() - DOPS_CELL_H) *y = sh - gui64_taskbar_h() - DOPS_CELL_H;
    }
    if (*x < 2) *x = 2;
    if (*y < 2) *y = 2;
}

// 解析 "a,b|c,d" 并重建集合（不写回配置；写回只发生在用户动作时）
static void apply_set(const char* s) {
    int wd[DESKOPS_MAX_ITEMS], nd = 0;
    int wr[DESKOPS_RECYCLE_MAX], nr = 0;
    int i = 0;
    bool in_bin = false;
    while (s && s[i]) {
        const char c = s[i++];
        if (c == '|') { in_bin = true; continue; }
        if (c == ',') continue;
        if (c < '0' || c > '9') continue;
        const int k = c - '0';
        if (in_bin) { if (nr < DESKOPS_RECYCLE_MAX) wr[nr++] = k; }
        else         { if (nd < DESKOPS_MAX_ITEMS) wd[nd++] = k; }
    }
    // ★ v0.11.1：**这里保持纯净** —— 只按 kind 串重建内置项（0..7）与回收站。
    //   文件快捷方式（kind 9）不在这条串里，所以它的保留必须由**调用方**做
    //   （desktopops64_tick64 / restore_defaults 用 items_keep_files64/items_restore_files64）。
    //   为什么不在本函数里顺手保住：`desktopops64_selftest64` 的两条判据就是
    //   "apply_set(\"0,1,2|\") 之后必须正好 3 项"—— 把保留逻辑塞进来会直接把 selftest 判红
    //   （v0.11.1 实测 `[DESK64] selftest FAIL mask=28`，正是本批自己踩的坑）。
    g_n = 0;
    for (int a = 0; a < nd; a++) {
        if (wd[a] > 7) continue;
        DeskItem it{};
        it.kind = wd[a];
        item_default_pos(it.kind, &it.x, &it.y);
        g_items[g_n++] = it;
    }
    g_rec_n = 0;
    for (int a = 0; a < nr; a++) {
        if (wr[a] > 7) continue;
        g_recycle[g_rec_n++] = wr[a];
    }
    g_sel_n = 0; g_sel_anchor = -1;             // ★ P7a-9：集合重建 -> 选择集合作废
    set_cache_only();
}

// ★ v0.11.1：把文件快捷方式从"重建前"搬到"重建后"（apply_set 只认 kind 串，不含 kind 9）
static int items_keep_files64(DeskItem* keep) {
    int n = 0;
    for (int a = 0; a < g_n && n < DESKOPS_LINK_MAX; a++)
        if (g_items[a].kind == DESKOPS_KIND_FILE) keep[n++] = g_items[a];
    return n;
}
static void items_restore_files64(const DeskItem* keep, int n) {
    for (int a = 0; a < n && g_n < DESKOPS_MAX_ITEMS; a++) g_items[g_n++] = keep[a];
}

// 文件图标档位（0 文件夹 / 1 文本 / 2 图片 / 3 可执行 / 4 其它；实现在 draw_icons 附近）
int desk_file_glyph_kind64(const char* name, int is_dir);
static void log_items(void) {
    for (int i = 0; i < g_n; i++) {
        dbg64_line_begin64();
        dbg64_str("[DESK64] item idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" kind=");
        dbg64_dec((uint64_t)g_items[i].kind);
        dbg64_str(" name=");
        dbg64_str(item_name_of(g_items[i]));
        dbg64_str(" x=");
        dbg64_dec((uint64_t)g_items[i].x);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)g_items[i].y);
        dbg64_str(" w=");
        dbg64_dec((uint64_t)DOPS_ICON_W);
        dbg64_str(" h=");
        dbg64_dec((uint64_t)DOPS_ICON_W);
        if (g_items[i].kind == DESKOPS_KIND_FILE) {
            dbg64_str(" glyph=");
            dbg64_dec((uint64_t)desk_file_glyph_kind64(item_name_of(g_items[i]), g_items[i].dir));
        }
        dbg64_str(" cell=");
        dbg64_dec((uint64_t)DOPS_CELL_W);
        dbg64_str("x");
        dbg64_dec((uint64_t)DOPS_CELL_H);
        dbg64_nl();
        dbg64_line_end64();
    }
}

static void log_set_line(const char* tag) {
    dbg64_line_begin64();
    dbg64_str(tag);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_n);
    dbg64_str(" set=");
    dbg64_str(g_set_cache);
    dbg64_str(" recycle=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_nl();
    dbg64_line_end64();
}
// ★ v0.11.1：文件项的位置缓存（/etc/desktop.links）—— 实现在下面（依赖网格吸附/避让，故前置声明）
static int links_save64(const char* why);      // 1 = 真写成功（rc == bytes）
// ★ v0.11.7：桌面 = 真实文件夹 —— "目录条目 <-> 桌面文件项" 的同步（实现在 links_save64 之后）
static int  desk_sync64(const char* why);
static int  desk_path_in_dir64(const char* path);

void desktopops64_init64() {
    char buf[CFG64_STR_MAX];
    cfg64_desktop_icons64(buf, (int)sizeof(buf));
    apply_set(buf);
    (void)app_items_sync64();          // ★ 用户安装的应用（注册表 desktop=1）-> 桌面快捷方式
    g_reg_gen_seen = app64_registry_gen64();   // 启动期这一遍已经消化过了（见 desktopops64_tick64）
    // ★ v0.11.7：桌面 = 真实文件夹 —— 绑定 <home>/Desktop、首次扫描；文件项由**目录条目**生成
    (void)deskdir64_init64("gui");
    desk_sync64("init");               // 打 [DESK64] links load why=init（既有格式不变）
    g_fs_gen_seen = vfs64_mut_gen64(); // 首帧不重复扫
    log_set_line("[DESK64] init");
    log_items();
}

// 每帧（约 4Hz 抽查）：终端 `cfg set ui.desktop.icons 1,2` / 设置页按钮改了配置 -> 实时同步桌面；
// ★ 同一处也抽查应用注册表：/bin/vpkg 刚装完的应用 -> desktop=1 条目 -> 桌面上自动出现快捷方式。
//
// ★★ 注册表变化：这里**只比较一个内存世代号**，一次磁盘 I/O 都没有。
//    变化的**唯一**来源是"有人关闭了可写的 /etc/apps.json"（/bin/vpkg 装/卸应用，或内核自己
//    改快捷方式位置/桌面标志）—— 内核在那一刻已经于**写者自己的上下文里**重读过一遍了
//    （kernel/fd64.cpp 的 fd64_close64 挂钩 -> app64_registry_on_close64，见 kernel/app64.h）。
//
//    为什么不是"帧里轮询读盘"（原来是这么写的，两个真缺陷都实测踩到）：
//      ① **vfs64 不可重入**：帧读注册表时若 /bin/vpkg 正在装包，会读到半截/别人的字节
//         （实测 `[APPREG64] app idx=13 … exec=/usr/share/gui-demo/gui-dem8\u0004G…`），
//         还让 execve 预检读到非 ELF 头（`[PROC64] execve FAILED … rc=22 reason=precheck`）；
//      ② 为了把帧里那一小段做成原子而**关中断**同样不行：ATA 一旦走"IRQ14 超时 -> 回退轮询"，
//         一次读要 1 秒以上，那 1 秒里 IRQ1/IRQ12 全丢 -> 鼠标/键盘失灵（实测：商店装完包之后
//         再也点不动，"启动"按钮一次都没命中 `hit=launch`）。
//    现在的写法：帧零 I/O，只有一次整数比较（配置抽查仍是 15 tick 的纯内存比较，实时性不变）。
int desktopops64_tick64() {
    if (++g_tick_div < 15) return 0;
    g_tick_div = 0;
    int changed = 0;
    char buf[CFG64_STR_MAX];
    cfg64_desktop_icons64(buf, (int)sizeof(buf));
    if (!s_eq(buf, g_set_cache)) {
        // ★ v0.11.1：文件快捷方式（kind 9）不在 kind 串里 —— 重建前后要**自己接住**
        DeskItem keep[DESKOPS_LINK_MAX];
        const int keep_n = items_keep_files64(keep);
        apply_set(buf);
        items_restore_files64(keep, keep_n);
        log_set_line("[DESK64] set changed");
        changed = 1;
    }
    if (app64_registry_gen64() != g_reg_gen_seen) {
        g_reg_gen_seen = app64_registry_gen64();
        if (app_items_sync64()) changed = 1;           // 幂等：没变化时返回 0（纯内存）
    }
    // ★ v0.11.7：GUI 用户换了（登录/切换）-> 桌面目录跟着换（root=/root/Desktop，普通=/home/<name>/Desktop）
    if (deskdir64_rebind64("tick")) { desk_sync64("rebind"); changed = 1; }
    // ★ v0.11.7：桌面 = 真实文件夹的**实时刷新**——只比较一个纯内存世代号（vfs64_mut_gen64）：
    //   任何写类操作（终端 `touch`、explorer 移动、自己拖拽）都会 +1；变了才去重列目录。
    //   于是 ① 终端里新建文件 -> 0.25s 内桌面出图标；② 平时帧内一个字节的磁盘 I/O 都没有。
    const uint32_t gfs = vfs64_mut_gen64();
    if (gfs != g_fs_gen_seen) {
        g_fs_gen_seen = gfs;
        if (desk_sync64("fs")) changed = 1;
        g_fs_gen_seen = vfs64_mut_gen64();     // sync 自己可能写位置缓存 -> 吃掉这次自增（不空转）
        if (gui64_window_alive(g_rec_win)) g_tr_dirty = 1;
    }
    return changed;
}

// ==================== 桌面项访问 ====================
int desktopops64_count64() { return g_n; }
int desktopops64_kind64(int i) { return (i >= 0 && i < g_n) ? g_items[i].kind : -1; }
const char* desktopops64_name64(int i) { return (i >= 0 && i < g_n) ? item_name_of(g_items[i]) : "?"; }
void desktopops64_pos64(int i, int* x, int* y) {
    if (i < 0 || i >= g_n) { if (x) *x = 0; if (y) *y = 0; return; }
    if (x) *x = g_items[i].x;
    if (y) *y = g_items[i].y;
}
int desktopops64_sel_target64(int i) { return (i >= 0 && i < g_n) ? g_items[i].kind : -1; }

void desktopops64_set_pos64(int i, int x, int y) {
    if (i < 0 || i >= g_n) return;
    g_items[i].x = x; g_items[i].y = y;
    if (g_items[i].kind <= 2) cfg64_set_icon64(g_items[i].kind, x, y);   // 既有键（跨重启）
    else if (g_items[i].kind == DESKOPS_KIND_APP)                        // ★ 应用快捷方式：位置写注册表
        (void)app64_reg_set_pos64(g_items[i].app, x, y);
    else if (g_items[i].kind == DESKOPS_KIND_FILE) links_save64("setpos");  // ★ v0.11.1：位置写 /etc/desktop.links
}
int desktopops64_app64(int i) {
    return (i >= 0 && i < g_n && g_items[i].kind == DESKOPS_KIND_APP) ? g_items[i].app : -1;
}

// ==================== ★ P7a-7：网格吸附 + 占用避让 ====================
void desktopops64_snap64(int* x, int* y) {
    if (!x || !y) return;
    int col = (*x - DOPS_GRID_X0 + DOPS_GRID_W / 2) / DOPS_GRID_W;
    int row = (*y - DOPS_GRID_Y0 + DOPS_GRID_H / 2) / DOPS_GRID_H;
    if (col < 0) col = 0;
    if (row < 0) row = 0;
    *x = DOPS_GRID_X0 + col * DOPS_GRID_W;
    *y = DOPS_GRID_Y0 + row * DOPS_GRID_H;
}
static int grid_cols64(void) {
    const int sw = gui64_screen_w();
    int cols = (sw - DOPS_GRID_X0) / DOPS_GRID_W;
    if (cols < 1) cols = 1;
    return cols;
}
static int grid_rows64(void) {
    const int sh = gui64_screen_h() - gui64_taskbar_h();
    int rows = (sh - DOPS_GRID_Y0) / DOPS_GRID_H;
    if (rows < 1) rows = 1;
    return rows;
}
// 某格是否被"别的项"占用（除 except）
static int cell_taken64(int except, int x, int y) {
    for (int k = 0; k < g_n; k++) {
        if (k == except) continue;
        if (g_items[k].x == x && g_items[k].y == y) return 1;
    }
    return 0;
}
// 落点 -> 吸附到最近网格；该格被占则按"环"就近找最近空格（返回 1 = 避让过；-1 = 无目标项）
int desktopops64_place64(int i, int x, int y, int* ox, int* oy) {
    if (i < 0 || i >= g_n) return -1;
    desktopops64_snap64(&x, &y);
    int col = (x - DOPS_GRID_X0) / DOPS_GRID_W;
    int row = (y - DOPS_GRID_Y0) / DOPS_GRID_H;
    const int cols = grid_cols64(), rows = grid_rows64();
    if (col < 0) col = 0; if (col >= cols) col = cols - 1;
    if (row < 0) row = 0; if (row >= rows) row = rows - 1;
    int avoid = 0;
    if (cell_taken64(i, DOPS_GRID_X0 + col * DOPS_GRID_W, DOPS_GRID_Y0 + row * DOPS_GRID_H)) {
        int best = -1, bc = col, br = row;
        for (int ring = 1; ring <= 16 && best < 0; ring++) {
            for (int dc = -ring; dc <= ring; dc++) {
                for (int dr = -ring; dr <= ring; dr++) {
                    if (dc != -ring && dc != ring && dr != -ring && dr != ring) continue;
                    const int c = col + dc, r = row + dr;
                    if (c < 0 || r < 0 || c >= cols || r >= rows) continue;
                    if (cell_taken64(i, DOPS_GRID_X0 + c * DOPS_GRID_W, DOPS_GRID_Y0 + r * DOPS_GRID_H)) continue;
                    const int d = dc * dc + dr * dr;
                    if (best < 0 || d < best) { best = d; bc = c; br = r; }
                }
            }
        }
        col = bc; row = br; avoid = 1;
    }
    if (ox) *ox = DOPS_GRID_X0 + col * DOPS_GRID_W;
    if (oy) *oy = DOPS_GRID_Y0 + row * DOPS_GRID_H;
    return avoid;
}
void desktopops64_drop64(int i, int x, int y) {
    if (i < 0 || i >= g_n) return;
    int nx = x, ny = y;
    const int avoid = desktopops64_place64(i, x, y, &nx, &ny);
    g_items[i].x = nx; g_items[i].y = ny;
    if (g_items[i].kind <= 2) cfg64_set_icon64(g_items[i].kind, nx, ny);
    else if (g_items[i].kind == DESKOPS_KIND_APP) (void)app64_reg_set_pos64(g_items[i].app, nx, ny);
    dbg64_line_begin64();
    dbg64_str("[DESK64] snap idx=");
    dbg64_dec((uint64_t)i);
    dbg64_str(" from=");
    dbg64_dec((uint64_t)x); dbg64_str(","); dbg64_dec((uint64_t)y);
    dbg64_str(" to=");
    dbg64_dec((uint64_t)nx); dbg64_str(","); dbg64_dec((uint64_t)ny);
    dbg64_str(" grid=");
    dbg64_dec((uint64_t)DOPS_GRID_W); dbg64_str("x"); dbg64_dec((uint64_t)DOPS_GRID_H);
    dbg64_str(" origin=");
    dbg64_dec((uint64_t)DOPS_GRID_X0); dbg64_str(","); dbg64_dec((uint64_t)DOPS_GRID_Y0);
    dbg64_str(" avoid=");
    dbg64_dec((uint64_t)(avoid > 0 ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ v0.11.1：文件快捷方式（/etc/desktop.links）====================
// 为什么是文件而不是 config 键：CFG64_STR_MAX = 64 B，连两条路径都放不下；而这个集合是
// "用户在桌面上放的东西"，与 ui.desktop.icons（0..7 的 kind 串）是两套语义。
// 格式（纯文本，一行一条，UTF-8）：`<dir>|<x>|<y>|<path>\n`   （dir: 0 = 文件，1 = 文件夹）
//   * 写：**整体重写**（vfs64_write_on64 走系统卷槽，与 app64 写 /etc/apps.json 同一套）；
//   * 读：坏行整行跳过（不猜、不修），并在 [DESK64] links load 行里如实报 skipped=；
//   * /etc 目录由构建期造卷建好；万一不在就 mkdir 一次（失败如实打 rc=）。
#define DOPS_LINKS_PATH "/etc/desktop.links"
const char* desktopops64_links_path64() { return DOPS_LINKS_PATH; }
// ★ v0.11.7：当前桌面目录（真源）—— 验收脚本/日志按它判"桌面 = 哪个文件夹"
const char* desktopops64_desk_dir64() { return deskdir64_dir64(); }
// 十进制（本地小工具：本文件原本只靠 dbg64_dec 打印数字，不需要通用转换）
static void dops_u2s(char* out, int cap, uint64_t v) {
    char t[24];
    int n = 0;
    if (v == 0) t[n++] = '0';
    while (v && n < (int)sizeof(t)) { t[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    int k = 0;
    while (n > 0 && k < cap - 1) out[k++] = t[--n];
    out[k] = 0;
}


// 把当前所有文件快捷方式整体写回 /etc/desktop.links（**真落盘**；失败如实打 rc=，不假装成功）
static int links_save64(const char* why) {
    char buf[DESKOPS_LINK_MAX * (DESKOPS_LINK_PATH_MAX + 24) + 8];
    int n = 0, cnt = 0;
    for (int i = 0; i < g_n; i++) {
        if (g_items[i].kind != DESKOPS_KIND_FILE) continue;
        if (!g_items[i].path[0]) continue;
        if (n > (int)sizeof(buf) - (DESKOPS_LINK_PATH_MAX + 24)) break;
        // dir | letter
        buf[n++] = g_items[i].dir ? '1' : '0';
        buf[n++] = '|';
        buf[n++] = (g_items[i].letter >= 'A' && g_items[i].letter <= 'Z') ? g_items[i].letter : 'C';
        buf[n++] = '|';
        // x
        {
            char t[12]; dops_u2s(t, (int)sizeof(t), (uint64_t)(g_items[i].x < 0 ? 0 : g_items[i].x));
            for (int k = 0; t[k] && n < (int)sizeof(buf) - 1; k++) buf[n++] = t[k];
        }
        buf[n++] = '|';
        {
            char t[12]; dops_u2s(t, (int)sizeof(t), (uint64_t)(g_items[i].y < 0 ? 0 : g_items[i].y));
            for (int k = 0; t[k] && n < (int)sizeof(buf) - 1; k++) buf[n++] = t[k];
        }
        buf[n++] = '|';
        for (int k = 0; g_items[i].path[k] && n < (int)sizeof(buf) - 2; k++) buf[n++] = g_items[i].path[k];
        buf[n++] = '\n';
        cnt++;
    }
    const int32_t sys = vfs64_system_slot64();
    int rc = -1;
    // ★ 帧内写盘：临时停看门狗（与 app64 写 /etc/apps.json、terminal 装 blob 同款做法）。
    //   写的是**用户动作那一下**（拖放/删除），不是每帧，所以不会把帧预算吃掉。
    if (sys >= 0) {
        panic64_watchdog_pause64();
        rc = vfs64_write_on64(sys, DOPS_LINKS_PATH, buf, n);
        panic64_watchdog_unpause64();
    }
    dbg64_line_begin64();
    dbg64_str("[DESK64] links save why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" n=");
    dbg64_dec((uint64_t)cnt);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)n);
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(uint32_t)rc);
    dbg64_str(rc == n ? " ok=1" : " ok=0");
    dbg64_str(" path=");
    dbg64_str(DOPS_LINKS_PATH);
    dbg64_nl();
    dbg64_line_end64();
    return (rc == n) ? 1 : 0;
}

// ==================== ★ v0.11.7：桌面 = 真实文件夹的同步 ====================
// 真源 = `<home>/Desktop` 的目录条目；/etc/desktop.links 退化成**位置缓存**（只供 x/y）。
//   * 为什么位置还要落盘：网格吸附是"用户摆的位置"，重启后要一模一样；
//     但**哪个条目在桌面上**不再由这个文件决定 —— 目录里有什么，桌面就有什么。
//   * 缓存行格式沿用 v0.11.1 的 5 段 `dir|letter|x|y|path`（4 段旧格式也认），
//     只有 `path` 落在当前桌面目录里的行才算数；其它行计入 skipped=（换过用户的旧缓存自然失效）。
struct PosCache64 { char path[DESKOPS_LINK_PATH_MAX]; int x, y; };
static PosCache64 g_pc[DESKOPS_MAX_ITEMS];
static int g_pc_n = 0;
static int g_pc_inited = 0;      // 缓存只读一次（之后位置由 g_items 自己带着）
static int g_pc_bytes = 0, g_pc_bad = 0, g_pc_stale = 0, g_pc_ok = 0;

// path 是否在桌面目录里（前缀 + 紧跟 '/'）——换用户后旧缓存靠这一条自然失效
static int desk_path_in_dir64(const char* path) {
    if (!path || path[0] != '/') return 0;
    const char* d = deskdir64_dir64();
    int i = 0;
    for (; d[i]; i++) if (d[i] != path[i]) return 0;
    return (path[i] == '/') ? 1 : 0;
}

// 读位置缓存（**只在 init / reload 时读一次**；每帧不碰盘）
static void pos_cache_load64(const char* why) {
    (void)why;
    g_pc_n = 0;
    const int32_t sys = vfs64_system_slot64();
    static char rd[(DESKOPS_LINK_MAX + 2) * (DESKOPS_LINK_PATH_MAX + 24) + 8];
    int len = -1;
    if (sys >= 0) {
        panic64_watchdog_pause64();
        len = vfs64_read_on64(sys, DOPS_LINKS_PATH, rd, (int)sizeof(rd) - 1);
        panic64_watchdog_unpause64();
    }
    int bad = 0, stale = 0;
    if (len > 0) {
        rd[len] = 0;
        int i = 0;
        while (i < len) {
            char line[DESKOPS_LINK_PATH_MAX + 32];
            int ln = 0;
            while (i < len && rd[i] != '\n' && ln < (int)sizeof(line) - 1) line[ln++] = rd[i++];
            while (i < len && rd[i] != '\n') i++;          // 超长行：整行丢弃
            if (i < len && rd[i] == '\n') i++;
            line[ln] = 0;
            if (ln < 7) continue;                          // 空行 / 太短
            char fld[5][DESKOPS_LINK_PATH_MAX];
            int nf = 0, fld_pos = 0;
            for (int k = 0; k < 5; k++) fld[k][0] = 0;
            for (int k = 0; ; k++) {
                const char c = line[k];
                if (c == '|' || c == 0) {
                    if (nf < 5) { fld[nf][fld_pos] = 0; nf++; }
                    fld_pos = 0;
                    if (c == 0) break;
                    continue;
                }
                if (nf < 5 && fld_pos < DESKOPS_LINK_PATH_MAX - 1) fld[nf][fld_pos++] = c;
            }
            if (nf != 4 && nf != 5) { bad++; continue; }
            int dir = -1, x = 0, y = 0, ix = 0;
            bool ok = true;
            if (fld[0][0] && fld[0][1] == 0 && fld[0][0] >= '0' && fld[0][0] <= '1') dir = fld[0][0] - '0';
            else ok = false;
            if (ok && nf == 5) {
                const char c0 = fld[1][0];
                if (!c0 || fld[1][1] || c0 < 'A' || c0 > 'Z') ok = false;
                ix = 2;
            }
            if (ok) {
                for (int k = 0; fld[ix][k]; k++) {
                    if (fld[ix][k] < '0' || fld[ix][k] > '9') { ok = false; break; }
                    x = x * 10 + (fld[ix][k] - '0');
                    if (x > 100000) { ok = false; break; }
                }
                for (int k = 0; ok && fld[ix + 1][k]; k++) {
                    if (fld[ix + 1][k] < '0' || fld[ix + 1][k] > '9') { ok = false; break; }
                    y = y * 10 + (fld[ix + 1][k] - '0');
                    if (y > 100000) { ok = false; break; }
                }
                const char* fp = ok ? fld[ix + 2] : "";
                if (!fp[0] || fp[0] != '/') ok = false;
            }
            if (!ok || dir < 0) { bad++; continue; }
            if (!desk_path_in_dir64(fld[ix + 2])) { stale++; continue; }
            if (g_pc_n < DESKOPS_MAX_ITEMS) {
                s_cpy(g_pc[g_pc_n].path, fld[ix + 2], (int)sizeof(g_pc[0].path));
                g_pc[g_pc_n].x = x;
                g_pc[g_pc_n].y = y;
                g_pc_n++;
            } else stale++;
        }
    }
    g_pc_bytes = (len > 0) ? len : 0;
    g_pc_bad = bad;
    g_pc_stale = stale;
    g_pc_ok = (len >= 0) ? 1 : 0;
}

// 目录条目 -> 桌面文件项（**这是"桌面 = 文件夹"的唯一那条路**）
//   顺序：虚拟项（我的电脑/回收站/终端/文件夹）+ 应用快捷方式都保持原下标，文件项永远排在最后。
//   位置优先级：① 上一次的同一路径 ② /etc/desktop.links 的位置缓存 ③ 第一个空闲网格单元。
//   返回 1 = 目录条目集合变了（增/删/换类型）——调用方据此重绘。
static int desk_sync64(const char* why) {
    static char old_path[DESKOPS_MAX_ITEMS][DESKOPS_LINK_PATH_MAX];
    static int  old_x[DESKOPS_MAX_ITEMS], old_y[DESKOPS_MAX_ITEMS];
    int old_n = 0;
    for (int i = 0; i < g_n && old_n < DESKOPS_MAX_ITEMS; i++) {
        if (g_items[i].kind != DESKOPS_KIND_FILE) continue;
        s_cpy(old_path[old_n], g_items[i].path, DESKOPS_LINK_PATH_MAX);
        old_x[old_n] = g_items[i].x;
        old_y[old_n] = g_items[i].y;
        old_n++;
    }
    // 摘掉旧的文件项（其余项保持原序 -> 内置项/应用项的下标一位都不动，既有验收的坐标不变）
    for (int i = 0; i < g_n;) {
        if (g_items[i].kind != DESKOPS_KIND_FILE) { i++; continue; }
        for (int k = i; k + 1 < g_n; k++) g_items[k] = g_items[k + 1];
        g_n--;
    }
    const int dir_changed = deskdir64_scan64(why ? why : "-");
    if (!g_pc_inited) { g_pc_inited = 1; pos_cache_load64(why ? why : "-"); }   // 位置缓存只读一次
    int fresh = 0, from_cache = 0;
    for (int i = 0; i < deskdir64_count64() && g_n < DESKOPS_MAX_ITEMS; i++) {
        const char* nm = deskdir64_name64(i);
        if (!nm || !nm[0]) continue;
        DeskItem it{};
        it.kind = DESKOPS_KIND_FILE;
        it.app = -1;
        it.dir = deskdir64_is_dir64(i);
        it.letter = 'C';                        // 桌面永远在系统卷（C:）上
        it.size = deskdir64_size64(i);
        char full[DESKOPS_LINK_PATH_MAX];
        deskdir64_path64(i, full, (int)sizeof(full));
        s_cpy(it.path, full, (int)sizeof(it.path));
        int px = -1, py = -1;
        for (int k = 0; k < old_n; k++) if (s_eq(old_path[k], full)) { px = old_x[k]; py = old_y[k]; break; }
        if (px < 0) for (int k = 0; k < g_pc_n; k++) if (s_eq(g_pc[k].path, full)) { px = g_pc[k].x; py = g_pc[k].y; from_cache++; break; }
        if (px < 0) { first_free_cell64(&px, &py); fresh++; }
        it.x = px;
        it.y = py;
        g_items[g_n++] = it;
    }
    // 选择集合只在条目集合真的变了时作废（否则"终端里写个文件"都会把桌面选中项清掉）
    if (dir_changed) { g_sel_n = 0; g_sel_anchor = -1; }
    if (fresh) links_save64("sync");             // 新条目立刻进位置缓存（一次小写盘，不是每帧）
    // 目录条目真的变了 -> 把新的桌面项表打一遍（含 glyph= 图标档位，验收与排障都靠它）
    if (dir_changed) log_items();
    // 既有格式（dragdrop64_test / 既有验收都按这一行判）：bytes/n/skipped/ok/items/path 一个不少
    dbg64_line_begin64();
    dbg64_str("[DESK64] links load why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" bytes=");   dbg64_dec((uint64_t)g_pc_bytes);
    dbg64_str(" n=");       dbg64_dec((uint64_t)from_cache);
    dbg64_str(" skipped="); dbg64_dec((uint64_t)(g_pc_bad + g_pc_stale));
    dbg64_str(g_pc_ok ? " ok=1" : " ok=0");
    dbg64_str(" items=");   dbg64_dec((uint64_t)g_n);
    dbg64_str(" files=");   dbg64_dec((uint64_t)deskdir64_count64());
    dbg64_str(" dir=");     dbg64_str(deskdir64_dir64());
    dbg64_str(" path=");    dbg64_str(DOPS_LINKS_PATH);
    dbg64_nl();
    dbg64_line_end64();
    return dir_changed;
}

void desktopops64_links_reload64(const char* why) {
    pos_cache_load64(why ? why : "reload");
    desk_sync64(why ? why : "reload");
    gui64_invalidate();
}

int desktopops64_is_file64(int i) {
    return (i >= 0 && i < g_n && g_items[i].kind == DESKOPS_KIND_FILE) ? 1 : 0;
}
int desktopops64_file_path64(int i, char* out, int cap) {
    if (i < 0 || i >= g_n || g_items[i].kind != DESKOPS_KIND_FILE || !out || cap <= 0) return -1;
    int k = 0;
    for (; g_items[i].path[k] && k < cap - 1; k++) out[k] = g_items[i].path[k];
    out[k] = 0;
    return k;
}
char desktopops64_file_letter64(int i) {
    if (i < 0 || i >= g_n || g_items[i].kind != DESKOPS_KIND_FILE) return 0;
    return (g_items[i].letter >= 'A' && g_items[i].letter <= 'Z') ? g_items[i].letter : 'C';
}
int desktopops64_file_count64() {
    int n = 0;
    for (int i = 0; i < g_n; i++) if (g_items[i].kind == DESKOPS_KIND_FILE) n++;
    return n;
}

// ★ v0.11.7：**拖到桌面 = 真移动**（用户原话："拖拽即移动 … 必须真实调用底层接口将文件移动过去"）。
//   落点 = <home>/Desktop/<名字>；同卷 = 一次 rename（字节不动、不占双倍空间），
//   跨卷单文件 = 复制 + 删源（explorer64_copy_file64 同一套分块复制）；撞名 -> stem(2).ext，绝不覆盖。
//   位置 = 网格吸附 + 占用避让（与"摆图标"同一条路）；写盘失败**不撤文件**（文件真的搬过了），
//   只如实打 links save ok=0 —— 位置丢了下次开机按空格重排，文件不会丢。
// ★ 第三十四批（explorer 跨窗口接口批）：旧 add_file64 = **薄壳**（行为逐字不变：源卷仍取当前卷），
//   新增 ex 版把源卷改成入参（ABI 54 op=5 drop_file 的转发目标；替掉跨窗口全局卷）。
int desktopops64_add_file64(const char* path, int is_dir, int sx, int sy, char letter, const char* why) {
    (void)letter;                                  // 源卷 = "当前卷"（explorer 的拖拽永远发生在当前卷上）
    return desktopops64_add_file_ex64(fs64_current_vol64(), path, is_dir, sx, sy, why);
}
int desktopops64_add_file_ex64(int src_vol, const char* path, int is_dir, int sx, int sy, const char* why) {
    if (!path || path[0] != '/') {
        dbg64_str("[DESK64] file add reject reason=bad-path\n");
        return 0;
    }
    char nm[DESKOPS_LINK_PATH_MAX];
    if (!deskdir64_move_in64(src_vol, path, why ? why : "desktop-drop", nm, (int)sizeof(nm))) {
        dbg64_line_begin64();
        dbg64_str("[DESK64] file add reject reason=move-failed path=");
        dbg64_str(path);
        dbg64_str(" dir=");
        dbg64_dec((uint64_t)(is_dir ? 1 : 0));
        dbg64_str(" vol=");
        dbg64_dec((uint64_t)(src_vol < 0 ? 0xFFFF : (uint32_t)src_vol));
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    desk_sync64("add");                            // 目录已变 -> 立刻重建文件项（世代号也会触发，但这里要马上定位）
    char full[DESKOPS_LINK_PATH_MAX];
    {
        s_cpy(full, deskdir64_dir64(), (int)sizeof(full));
        int n = 0; while (full[n]) n++;
        if (n > 0 && full[n - 1] != '/' && n < (int)sizeof(full) - 1) { full[n++] = '/'; full[n] = 0; }
        int k = n;
        for (int i = 0; nm[i] && k < (int)sizeof(full) - 1; i++) full[k++] = nm[i];
        full[k] = 0;
    }
    int idx = -1;
    for (int i = 0; i < g_n; i++)
        if (g_items[i].kind == DESKOPS_KIND_FILE && s_eq(g_items[i].path, full)) { idx = i; break; }
    if (idx < 0) {                                 // 搬是搬了，但目录里没读到（极罕见：并发改名）
        dbg64_line_begin64();
        dbg64_str("[DESK64] file add reject reason=not-in-listing path=");
        dbg64_str(full);
        dbg64_nl();
        dbg64_line_end64();
        gui64_invalidate();
        return 0;
    }
    desktopops64_drop64(idx, sx, sy);              // snap + 占用避让 + [DESK64] snap 打点
    const int nx = g_items[idx].x, ny = g_items[idx].y;
    // 位置落盘（why=add）：文件项的位置只存在 /etc/desktop.links 里（kind 9 不进 ui.desktop.icons）
    (void)links_save64("add");
    dbg64_line_begin64();
    dbg64_str("[DESK64] file add idx=");
    dbg64_dec((uint64_t)idx);
    dbg64_str(" kind=");
    dbg64_dec((uint64_t)DESKOPS_KIND_FILE);
    dbg64_str(" dir=");
    dbg64_dec((uint64_t)(is_dir ? 1 : 0));
    dbg64_str(" vol=");
    dbg64_dec((uint64_t)(src_vol < 0 ? 0xFFFF : (uint32_t)src_vol));
    dbg64_str(" path=");
    dbg64_str(full);
    dbg64_str(" x="); dbg64_dec((uint64_t)nx);
    dbg64_str(" y="); dbg64_dec((uint64_t)ny);
    dbg64_str(" total="); dbg64_dec((uint64_t)g_n);
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" moved=1");
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
    return 1;
}

// ★ v0.11.7：摘掉一个桌面文件项 = **把真实条目送进 /Recycle**（同卷改名，不复制、不漏数据）。
//   返回 1 = 真搬进回收站了（图标随后由 desk_sync64 从目录条目里消失）。
int desktopops64_remove_file64(int i, const char* why) {
    if (i < 0 || i >= g_n || g_items[i].kind != DESKOPS_KIND_FILE) return 0;
    char nm[DESKOPS_LINK_PATH_MAX];
    s_cpy(nm, base_name64(g_items[i].path), (int)sizeof(nm));
    dbg64_line_begin64();
    dbg64_str("[DESK64] file remove idx=");
    dbg64_dec((uint64_t)i);
    dbg64_str(" path=");
    dbg64_str(g_items[i].path);
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
    char entry[TRASH64_NAME_MAX + 1];
    const int ok = deskdir64_trash64(nm, why ? why : "desktop-remove", entry, (int)sizeof(entry));
    g_tr_dirty = 1;
    desk_sync64("remove");
    g_fs_gen_seen = vfs64_mut_gen64();
    gui64_invalidate();
    return ok;
}

// ==================== ★ 应用快捷方式（注册表 desktop=1）====================
static int app_item_at64(int reg) {
    for (int i = 0; i < g_n; i++)
        if (g_items[i].kind == DESKOPS_KIND_APP && g_items[i].app == reg) return i;
    return -1;
}
static int app_items_sync64() {
    int changed = 0;
    const int n = app64_registry_count64();
    // ① 注册表里 desktop=0 / 已经没有了 -> 从桌面移除
    for (int i = 0; i < g_n;) {
        if (g_items[i].kind != DESKOPS_KIND_APP) { i++; continue; }
        const int reg = g_items[i].app;
        if (reg >= 0 && reg < n && app64_reg_desktop64(reg)) { i++; continue; }
        dbg64_line_begin64();
        dbg64_str("[DESK64] app remove idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)reg);
        dbg64_str(" reason=registry-desktop-0\n");
        dbg64_line_end64();
        for (int k = i; k + 1 < g_n; k++) g_items[k] = g_items[k + 1];
        g_n--;
        changed = 1;
    }
    // ② 注册表里 desktop=1 但桌面上还没有 -> 追加（用户装的应用默认在这里出现）
    for (int reg = 0; reg < n; reg++) {
        if (!app64_reg_desktop64(reg)) continue;
        if (app_item_at64(reg) >= 0) continue;
        if (g_n >= DESKOPS_MAX_ITEMS) {
            dbg64_line_begin64();
            dbg64_str("[DESK64] app item skip app=");
            dbg64_dec((uint64_t)reg);
            dbg64_str(" reason=desktop-full items=");
            dbg64_dec((uint64_t)g_n);
            dbg64_str(" cap=");
            dbg64_dec((uint64_t)DESKOPS_MAX_ITEMS);
            dbg64_nl();
            dbg64_line_end64();
            break;
        }
        DeskItem it{};
        it.kind = DESKOPS_KIND_APP;
        it.app = reg;
        int x = 0, y = 0;
        app64_reg_pos64(reg, &x, &y);
        if (x <= 0 && y <= 0) {                       // 还没定过位置：只挑第一个空格（**不写盘**，见下）
            // ★★ 这里**绝不能写回注册表**（实测踩到的真缺陷）：桌面帧与"/bin/vpkg 正在装包"
            //   是并发的，两边都进 vfs64 —— 而 vfs64 不是可重入的（没有锁）。原先这里调
            //   app64_reg_set_pos64() 会在**装包那一刻**真写一遍 /etc/apps.json，与 vpkg 的
            //   VFS 写互相踩，实测后果有两个（tests/vpkg64_test.py 第 2 遍 GUI 装包抓到）：
            //     ① 注册表被**读成半截**：`[APPREG64] app idx=12 … exec=builtin\u0002 icon=-`
            //        （半截 JSON），因为帧正好读在 vpkg 重写文件的中途；
            //     ② 更严重：vpkg 刚 vs_mkdir_p() 建出来的 /usr/share/gui-demo **没了** ——
            //        紧接着的写文件报 `[VFS64] write: bad path` + `[FD64] open FAILED … rc=28`。
            //   所以：**帧只读内存，位置只在用户真拖动时落盘**
            //   （desktopops64_drop64 / drag_commit64 / set_pos64，那是用户动作，不在装包并发窗口里）。
            //   代价：用户装完应用后、还没拖过它之前，快捷方式位置不跨重启 —— 如实边界，写在报告里。
            first_free_cell64(&x, &y);
        }
        // 该格被别人占了（用户拖动过）-> 就近避让；只改内存，用户没拖就不改盘
        {
            const int cols = grid_cols64(), rows = grid_rows64();
            if (cell_taken64(-1, x, y)) {
                int best = -1, bc = 0, br = 0;
                const int c0 = (x - DOPS_GRID_X0) / DOPS_GRID_W, r0 = (y - DOPS_GRID_Y0) / DOPS_GRID_H;
                for (int ring = 1; ring <= 16 && best < 0; ring++) {
                    for (int dc = -ring; dc <= ring; dc++) {
                        for (int dr = -ring; dr <= ring; dr++) {
                            if (dc != -ring && dc != ring && dr != -ring && dr != ring) continue;
                            const int c = c0 + dc, r = r0 + dr;
                            if (c < 0 || r < 0 || c >= cols || r >= rows) continue;
                            const int cx = DOPS_GRID_X0 + c * DOPS_GRID_W;
                            const int cy = DOPS_GRID_Y0 + r * DOPS_GRID_H;
                            if (cell_taken64(-1, cx, cy)) continue;
                            const int d = dc * dc + dr * dr;
                            if (best < 0 || d < best) { best = d; bc = c; br = r; }
                        }
                    }
                }
                if (best >= 0) { x = DOPS_GRID_X0 + bc * DOPS_GRID_W; y = DOPS_GRID_Y0 + br * DOPS_GRID_H; }
            }
        }
        it.x = x; it.y = y;
        g_items[g_n++] = it;
        changed = 1;
        dbg64_line_begin64();
        dbg64_str("[DESK64] app item idx=");
        dbg64_dec((uint64_t)(g_n - 1));
        dbg64_str(" app=");
        dbg64_dec((uint64_t)reg);
        dbg64_str(" name=");
        dbg64_str(item_name_of(it));
        dbg64_str(" exec=");
        dbg64_str(app64_reg_exec64(reg));
        dbg64_str(" icon=");
        dbg64_str(app64_reg_icon64(reg)[0] ? app64_reg_icon64(reg) : "-");
        dbg64_str(" desktop=1 x=");
        dbg64_dec((uint64_t)x);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)y);
        dbg64_str(" total=");
        dbg64_dec((uint64_t)g_n);
        dbg64_nl();
        dbg64_line_end64();
    }
    return changed;
}

// ==================== ★ P7a-9：多选集合 + 组拖动 ====================
int desktopops64_sel_count64(void) { return g_sel_n; }
int desktopops64_is_selected64(int i) {
    if (i < 0 || i >= g_n) return 0;
    for (int k = 0; k < g_sel_n; k++) if (g_sel[k] == i) return 1;
    return 0;
}
int desktopops64_sel_at64(int k) { return (k >= 0 && k < g_sel_n && g_sel[k] < g_n) ? g_sel[k] : -1; }
static void sel_add(int i) {
    if (i < 0 || i >= g_n || desktopops64_is_selected64(i)) return;
    if (g_sel_n >= DESKOPS_MAX_ITEMS) return;
    g_sel[g_sel_n++] = i;
}
static void sel_remove(int i) {
    for (int k = 0; k < g_sel_n; k++) if (g_sel[k] == i) { g_sel[k] = g_sel[--g_sel_n]; return; }
}
// ★ v0.12.13：选中集合变化 -> 把**变化到的每一个图标**标脏（缺陷 #2 的第三处）。
//   根因：这些 select_* 只改状态、一个像素都不标脏；而 gui64 的按下路径只脏"被按下的那个图标"
//   （gui64.cpp:3847），于是 Ctrl 加选/Shift 范围选/框选/清除时，其它图标的选中底色
//   在屏幕上**永久停留**（下次被别的东西重绘才消失）。脏区算式与 gui64 完全一致，
//   因此"画到哪里就脏到哪里"是同一条尺子（DOPS_DIRTY_L/W/H 见文件头）。
static void sel_dirty_one(int i) {
    if (i < 0 || i >= g_n) return;
    gui64_dirty(g_items[i].x - DOPS_DIRTY_L, g_items[i].y - 6, DOPS_DIRTY_W, DOPS_DIRTY_H);
}
static void sel_dirty_selected(void) {
    for (int k = 0; k < g_sel_n; k++) sel_dirty_one(g_sel[k]);
}
void desktopops64_select_only64(int i) {
    sel_dirty_selected();                              // 旧选中：擦
    g_sel_n = 0; sel_add(i); g_sel_anchor = i;
    sel_dirty_selected();                              // 新选中：画
}
void desktopops64_select_toggle64(int i) {
    sel_dirty_selected();
    if (desktopops64_is_selected64(i)) sel_remove(i);
    else { sel_add(i); g_sel_anchor = i; }
    sel_dirty_selected();
}
void desktopops64_select_range64(int i) {
    if (g_sel_anchor < 0 || g_sel_anchor >= g_n) { desktopops64_select_only64(i); return; }
    sel_dirty_selected();
    g_sel_n = 0;
    int a = g_sel_anchor, b = i;
    if (a > b) { const int t = a; a = b; b = t; }
    for (int k = a; k <= b; k++) sel_add(k);
    sel_dirty_selected();
}
void desktopops64_select_clear64(void) {
    sel_dirty_selected();                              // 清空 = 被清掉的那些全要重画
    g_sel_n = 0; g_sel_anchor = -1;
}
void desktopops64_select_rect64(void) {
    sel_dirty_selected();
    g_sel_n = 0;
    for (int i = 0; i < g_n; i++)
        if (desktopops64_rect_hit64(i, g_sel_x0, g_sel_y0, g_sel_x1, g_sel_y1)) sel_add(i);
    sel_dirty_selected();
}
void desktopops64_drag_begin64(void) {
    for (int i = 0; i < g_n; i++) { g_drag_base_x[i] = g_items[i].x; g_drag_base_y[i] = g_items[i].y; }
    g_drag_active = 1;
}
int desktopops64_drag_group64(int dx, int dy) {
    if (!g_drag_active) return 0;
    int changed = 0;
    const int sw = gui64_screen_w(), sh = gui64_screen_h() - gui64_taskbar_h();
    for (int k = 0; k < g_sel_n; k++) {
        const int i = g_sel[k];
        if (i < 0 || i >= g_n) continue;
        int nx = g_drag_base_x[i] + dx;
        int ny = g_drag_base_y[i] + dy;
        if (nx < 2) nx = 2;
        if (ny < 2) ny = 2;
        if (nx > sw - DOPS_CELL_W - 2) nx = sw - DOPS_CELL_W - 2;
        if (ny > sh - DOPS_CELL_H) ny = sh - DOPS_CELL_H;
        if (nx != g_items[i].x || ny != g_items[i].y) { g_items[i].x = nx; g_items[i].y = ny; changed = 1; }
    }
    return changed;
}
void desktopops64_drag_commit64(void) {
    if (!g_drag_active) return;
    g_drag_active = 0;
    // 先把整组吸附到网格（保持组内相对位置），再逐项避让并持久化
    for (int k = 0; k < g_sel_n; k++) {
        const int i = g_sel[k];
        if (i < 0 || i >= g_n) continue;
        int nx = g_items[i].x, ny = g_items[i].y;
        desktopops64_snap64(&nx, &ny);
        const int sw = gui64_screen_w(), sh = gui64_screen_h() - gui64_taskbar_h();
        if (nx < 2) nx = 2;
        if (ny < 2) ny = 2;
        if (nx > sw - DOPS_CELL_W - 2) nx = sw - DOPS_CELL_W - 2;
        if (ny > sh - DOPS_CELL_H) ny = sh - DOPS_CELL_H;
        g_items[i].x = nx; g_items[i].y = ny;
    }
    for (int k = 0; k < g_sel_n; k++) {
        const int i = g_sel[k];
        if (i < 0 || i >= g_n) continue;
        int nx = g_items[i].x, ny = g_items[i].y;
        const int avoid = desktopops64_place64(i, nx, ny, &nx, &ny);
        g_items[i].x = nx; g_items[i].y = ny;
        if (g_items[i].kind <= 2) cfg64_set_icon64(g_items[i].kind, nx, ny);
        else if (g_items[i].kind == DESKOPS_KIND_APP) (void)app64_reg_set_pos64(g_items[i].app, nx, ny);
        dbg64_line_begin64();
        dbg64_str("[DESK64] snap idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" to=");
        dbg64_dec((uint64_t)nx); dbg64_str(","); dbg64_dec((uint64_t)ny);
        dbg64_str(" grid=");
        dbg64_dec((uint64_t)DOPS_GRID_W); dbg64_str("x"); dbg64_dec((uint64_t)DOPS_GRID_H);
        dbg64_str(" origin=");
        dbg64_dec((uint64_t)DOPS_GRID_X0); dbg64_str(","); dbg64_dec((uint64_t)DOPS_GRID_Y0);
        dbg64_str(" avoid=");
        dbg64_dec((uint64_t)(avoid > 0 ? 1 : 0));
        dbg64_str(" group=1");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ★ v0.11.1：这一组里只要有文件快捷方式，位置就**真落盘**（一次写，不是每项一次）
    for (int k = 0; k < g_sel_n; k++) {
        const int i = g_sel[k];
        if (i < 0 || i >= g_n) continue;
        if (g_items[i].kind == DESKOPS_KIND_FILE) { links_save64("drag"); break; }
    }
}

// ==================== ★ 第三十批：残影拖动（本体留原位，残影跟光标）====================
//   状态放这里而不是 gui64.cpp：残影要画在 desktopops64_draw_icons64 里（与 g_items 的绘制同源），
//   起点 g_drag_base_x/y 也只在本文件。外壳只管生命周期（begin -> move -> clear）。
//   ★ 拖动过程中**不写 g_items[i].x/y** —— 这也是 kind=0 我的电脑能拖进回收站的原因：
//     松手时光标下的回收站图标先被 desktopops64_hit64 命中（本体不在光标下，不会先命中自己）。
static int g_ghost_active = 0;              // 1 = 残影态进行中（本体仍在原位）
static int g_ghost_dx = 0, g_ghost_dy = 0;  // 残影位移（相对 drag_begin 记下的起点）

void desktopops64_ghost_begin64(void) {
    g_ghost_active = 1;
    g_ghost_dx = 0; g_ghost_dy = 0;
}
int desktopops64_ghost_move64(int dx, int dy) {
    if (!g_ghost_active) return 0;
    if (dx == g_ghost_dx && dy == g_ghost_dy) return 0;
    g_ghost_dx = dx; g_ghost_dy = dy;
    return 1;
}
int desktopops64_ghost_active64(void) { return g_ghost_active; }
void desktopops64_ghost_clear64(void) { g_ghost_active = 0; g_ghost_dx = 0; g_ghost_dy = 0; }
int desktopops64_ghost_dx64(void) { return g_ghost_dx; }
int desktopops64_ghost_dy64(void) { return g_ghost_dy; }

void desktopops64_clamp64(int x, int y) {
    for (int i = 0; i < g_n; i++) {
        if (g_items[i].x < 2) g_items[i].x = 2;
        if (g_items[i].y < 2) g_items[i].y = 2;
        if (g_items[i].x > x - DOPS_CELL_W - 2) g_items[i].x = x - DOPS_CELL_W - 2;
        if (g_items[i].y > y - 2 - DOPS_CELL_H) g_items[i].y = y - 2 - DOPS_CELL_H;
    }
}

int desktopops64_hit64(int mx, int my) {
    for (int i = 0; i < g_n; i++) {
        const int x = g_items[i].x, y = g_items[i].y;
        if (mx >= x - 4 && mx < x + DOPS_ICON_W + 4 && my >= y - 4 && my < y + DOPS_ICON_W + 18) return i;
    }
    return -1;
}
int desktopops64_is_recycle_hit64(int mx, int my) {
    const int i = desktopops64_hit64(mx, my);
    return (i >= 0 && g_items[i].kind == DESKOPS_KIND_RECYCLE) ? i : -1;
}

// 命中某矩形（框选判定；与 gui64 的 icon_hits_sel 同语义：图标格 + 名字标签）
int desktopops64_rect_hit64(int i, int x0, int y0, int x1, int y1) {
    if (i < 0 || i >= g_n) return 0;
    if (x0 > x1) { const int t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { const int t = y0; y0 = y1; y1 = t; }
    const int ix0 = g_items[i].x - 6, iy0 = g_items[i].y - 6;
    const int ix1 = ix0 + DOPS_CELL_W, iy1 = iy0 + DOPS_CELL_H;
    return !(ix1 < x0 || ix0 > x1 || iy1 < y0 || iy0 > y1) ? 1 : 0;
}

// ==================== 桌面项绘制（简约圆角正方形底板 + 位图/文件夹）====================
static void draw_folder_glyph64(int x, int y, int size, const Theme64Tokens* t) {
    // 简约圆角正方形底板（与 Dock 图标一致：主题渐变 + 1px 高光边）
    gfx64_grad_round64(x, y, size, size, THEME64_R_ICON, t->grad_a, t->grad_b, 1, 255);
    gfx64_stroke_round64(x, y, size, size, THEME64_R_ICON, rgb(255, 255, 255), THEME64_A_EDGE);
    // 文件夹几何：外框 + 顶边小台阶（画进底板内）
    const int inset = size / 6;
    const int fx = x + inset, fy = y + inset + size / 8;
    const int fw = size - inset * 2, fh = size - inset * 2 - size / 8;
    const int tab = fw / 3;
    gfx64_fill_round64(fx, fy - size / 10, tab, size / 10 + 2, 2, t->accent, 220);
    gfx64_fill_round64(fx, fy, fw, fh, THEME64_R_ICON / 2, t->accent2, 235);
    gfx64_stroke_round64(fx, fy, fw, fh, THEME64_R_ICON / 2, rgb(255, 255, 255), THEME64_A_EDGE);
}
// ★ v0.11.1：文件/文件夹的图标（白纸 + 折角 + 行；文件夹复用上面的琥珀文件夹）
// ★ v0.11.7：**按扩展名匹配图标库**（用户原话："txt 就是文本编辑器图标"；
//   自家/第三方应用自己的图标走 draw_app_shortcut_icon64，两者不是一回事）。
//   档位：0 文件夹 / 1 文本 / 2 图片 / 3 可执行 / 4 其它
int desk_file_glyph_kind64(const char* name, int is_dir) {
    if (is_dir) return 0;
    if (!name) return 4;
    int dot = -1;
    for (int i = 0; name[i]; i++) if (name[i] == '.') dot = i;
    if (dot < 0) return 4;
    const char* e = name + dot;
    static const char* k_text[] = { ".txt", ".md", ".log", ".c", ".cpp", ".h", ".hpp", ".py", ".sh",
                                    ".json", ".cfg", ".ini", ".xml", ".html", ".css", ".js", nullptr };
    static const char* k_img[]  = { ".png", ".bmp", ".jpg", ".jpeg", ".gif", ".ico", nullptr };
    static const char* k_exec[] = { ".elf", ".vap", ".bin", nullptr };
    for (int i = 0; k_text[i]; i++) if (s_eq(e, k_text[i])) return 1;
    for (int i = 0; k_img[i]; i++)  if (s_eq(e, k_img[i]))  return 2;
    for (int i = 0; k_exec[i]; i++) if (s_eq(e, k_exec[i])) return 3;
    return 4;
}
static void draw_file_glyph64(int x, int y, int size, const Theme64Tokens* t, int gk) {
    if (gk == 0) { draw_folder_glyph64(x, y, size, t); return; }
    gfx64_grad_round64(x, y, size, size, THEME64_R_ICON, t->grad_a, t->grad_b, 1, 255);
    gfx64_stroke_round64(x, y, size, size, THEME64_R_ICON, rgb(255, 255, 255), THEME64_A_EDGE);
    const int inset = size / 6;
    const int px0 = x + inset, py0 = y + inset - size / 24;
    const int pw = size - inset * 2, ph = size - inset * 2 + size / 12;
    const int fold = pw / 4;
    gfx64_fill_round64(px0, py0, pw, ph, 3, rgb(255, 255, 255), 244);
    gfx64_stroke_round64(px0, py0, pw, ph, 3, t->accent, THEME64_A_EDGE);
    // 折角
    for (int j = 0; j < fold; j++)
        gfx64_fill_round64(px0 + pw - fold + j, py0, fold - j, 1, 0, t->accent, 120);
    if (gk == 2) {
        // 图片：小画框 + 太阳 + 山（自绘几何，与整个系统的图标口径一致）
        gfx64_fill_round64(px0 + 4, py0 + fold + 3, pw - 8, ph - fold - 9, 2, t->accent2, 200);
        const int sw = (pw - 12) / 3;
        gfx64_fill_round64(px0 + 6, py0 + fold + 5, sw > 0 ? sw : 1, (sw > 0 ? sw : 1), 1, rgb(255, 255, 255), 235);
        for (int j = 0; j < (pw - 13) / 2; j++)
            gfx64_fill_round64(px0 + 5 + j, py0 + ph - 6 - j / 2, 2, 2 + j, 0, rgb(255, 255, 255), 200);
    } else if (gk == 3) {
        // 可执行：一个实心三角（"能跑起来"）
        const int cx = px0 + pw / 2 - 2, cy = py0 + fold + (ph - fold) / 2;
        const int half = (pw - 12) / 2;
        for (int r = 1; r <= half; r++)
            gfx64_fill_round64(cx - half / 2, cy - (half - r), r, 1, 0, t->accent, 220);
    } else {
        // 文本 = 5 行（偏蓝）；其它 = 4 行（灰）
        const int rows = (gk == 1) ? 5 : 4;
        for (int r = 0; r < rows; r++) {
            const int ln = pw - 8 - (r == rows - 1 ? pw / 3 : 0);
            if (ln <= 0) continue;
            gfx64_fill_round64(px0 + 4, py0 + fold + 3 + r * 3, ln, 1, 0,
                               (gk == 1) ? t->accent2 : t->accent, (gk == 1) ? 190 : 150);
        }
    }
}

// ★ v0.12.13：把标签**按整字符**塞进格内可用宽度（超了补 ".."，绝不截半个汉字）。
//   为什么必须有它：桌面标签底板宽度是"文字实测宽 + 8"，而图标脏区是固定的单元格盒；
//   只要名字里有汉字，原始宽度就会让底板越出脏区（残影）。截断之后底板的越界量是有界的
//   （<= (DOPS_LABEL_MAX_W - DOPS_ICON_W)/2 + 4 = 16px），gui64 的脏区外扩 DOPS_DIRTY_L 正好盖住。
static void dops_fit_label64(const char* nm, int maxw, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!nm || !nm[0] || maxw <= 0) return;
    int i = 0, o = 0;
    // ① 逐个**整字符**追加（UTF-8 首字节定步长；非法字节按 1 字节处理，不影响显示）
    while (nm[i]) {
        const unsigned char c = (unsigned char)nm[i];
        int step = 1;
        if (c >= 0xF0u) step = 4;
        else if (c >= 0xE0u) step = 3;
        else if (c >= 0xC0u) step = 2;
        if (o + step >= cap - 2) break;                    // 留 2 字节给 ".."
        for (int k = 0; k < step; k++) out[o + k] = nm[i + k];
        out[o + step] = 0;
        if (p2ui_text_w64(out) > maxw) { out[o] = 0; break; }   // 这个字符放不下：回退到上一个整字符
        o += step;
        i += step;
    }
    if (!nm[i]) return;                                    // 全放得下：原样返回
    // ② 被截断：在不超宽的前提下补 ".."；左边退的时候也按整字符退
    for (;;) {
        out[o] = '.'; out[o + 1] = '.'; out[o + 2] = 0;
        if (p2ui_text_w64(out) <= maxw) return;
        if (o == 0) { out[0] = '.'; out[1] = '.'; out[2] = 0; return; }
        int back = 1;
        while (o - back > 0 && (((unsigned char)out[o - back]) & 0xC0u) == 0x80u) back++;   // 退到整字符边界
        o -= back;
        out[o] = 0;
    }
}
// ★ 第三十批：把「画一项」从循环体里抽出来（ghost=0 正常 / ghost=1 残影：半透明底板 + 亮描边）。
//   正常路径 alpha 全是 255（blend_c64 对 a>=255 是直写）⇒ 像素与抽出前逐字节相同。
static void dops_draw_item64(int i, int x, int y, int ghost) {
    const Theme64Tokens* t = theme64_tokens64();
    const int k = g_items[i].kind;
    if (k <= 2) {
        // 软件快捷方式：**简约圆角正方形**底板（主题渐变 + 1px 高光边）+ 真图标位图居中
        gfx64_grad_round64(x, y, DOPS_ICON_W, DOPS_ICON_W, THEME64_R_ICON, t->grad_a, t->grad_b, 1,
                           ghost ? 150 : 255);
        gui64_draw_icon_kind64(x + 4, y + 4, k);     // 40x40 位图落在 48 的圆角底板内
        gfx64_stroke_round64(x, y, DOPS_ICON_W, DOPS_ICON_W, THEME64_R_ICON, rgb(255, 255, 255),
                             ghost ? 200 : THEME64_A_EDGE);
    } else if (k == DESKOPS_KIND_APP) {
        // ★ 用户安装的应用：同一块"简约圆角正方形"底板 + **应用自己的图标**
        //   （注册表 icon：包里的 PNG / 系统图标名 / 程序化兜底，见 draw_app_shortcut_icon64）
        gfx64_grad_round64(x, y, DOPS_ICON_W, DOPS_ICON_W, THEME64_R_ICON, t->grad_a, t->grad_b, 1,
                           ghost ? 150 : 255);
        draw_app_shortcut_icon64(g_items[i].app, x + 4, y + 4, DOPS_ICON_W - 8);
        gfx64_stroke_round64(x, y, DOPS_ICON_W, DOPS_ICON_W, THEME64_R_ICON, rgb(255, 255, 255),
                             ghost ? 200 : THEME64_A_EDGE);
    } else if (k == DESKOPS_KIND_FILE) {
        // ★ v0.11.7：真正的文件/文件夹 —— 图标按扩展名匹配（.txt/.md -> 文本，.png -> 图片，
        //   .elf/.vap -> 可执行），名字就是文件名（下面那一行，不是"文件"二字）。
        draw_file_glyph64(x, y, DOPS_ICON_W, t,
                          desk_file_glyph_kind64(item_name_of(g_items[i]), g_items[i].dir));
    } else {
        draw_folder_glyph64(x, y, DOPS_ICON_W, t);
    }
    // ★ v0.12.13：标签先**按整字符**截到格内可用宽度，底板与文字共用同一个 tx/tw ——
    //   这样"底板画到哪"和"脏区盖到哪"是同一条尺子（旧实现用原始 tw，汉字名字必然越界）。
    const char* nm = item_name_of(g_items[i]);
    char lb[80];
    dops_fit_label64(nm, DOPS_LABEL_MAX_W, lb, (int)sizeof(lb));
    const int tw = p2ui_text_w64(lb);
    int tx = x + (DOPS_ICON_W - tw) / 2;
    if (tx < 0) tx = 0;
    const uint32_t plate = t->dark ? rgb(0, 0, 0) : rgb(255, 255, 255);
    gfx64_fill_round64(tx - 4, y + DOPS_ICON_W + 1, tw + 8, 18, THEME64_R_BUTTON, plate,
                       ghost ? 110 : 150);
    p2ui_text64(tx, y + DOPS_ICON_W + 3, lb, t->icon_txt);
}
void desktopops64_draw_icons64(int selected) {
    const Theme64Tokens* t = theme64_tokens64();
    for (int i = 0; i < g_n; i++) {
        const int x = g_items[i].x, y = g_items[i].y;
        if (selected == i || desktopops64_is_selected64(i))
            gfx64_fill_round64(x - 4, y - 4, DOPS_ICON_W + 8, DOPS_ICON_W + 20, THEME64_R_ICON, t->sel_bg, 255);
        dops_draw_item64(i, x, y, 0);
    }
#if GHOST64_DRAG
    // ★ 第三十批：**残影** —— 本体留在原位不动，这里只画一个跟着光标的半透明副本。
    //   位置 = drag_begin 记下的起点 + ghost 位移；钳法与 desktopops64_drag_group64 逐字一致。
    if (g_ghost_active && (g_ghost_dx || g_ghost_dy)) {
        const int sw = gui64_screen_w(), sh = gui64_screen_h() - gui64_taskbar_h();
        for (int k = 0; k < g_sel_n; k++) {
            const int i = g_sel[k];
            if (i < 0 || i >= g_n) continue;
            int gx = g_drag_base_x[i] + g_ghost_dx;
            int gy = g_drag_base_y[i] + g_ghost_dy;
            if (gx < 2) gx = 2;
            if (gy < 2) gy = 2;
            if (gx > sw - DOPS_CELL_W - 2) gx = sw - DOPS_CELL_W - 2;
            if (gy > sh - DOPS_CELL_H) gy = sh - DOPS_CELL_H;
            dops_draw_item64(i, gx, gy, 1);
        }
    }
#endif
}

// ==================== 恢复默认桌面图标 ====================
void desktopops64_restore_defaults64(const char* why) {
    // ★ v0.11.1：恢复默认只重置**内置 3 项 + 回收站**；用户拖到桌面的文件快捷方式不动
    DeskItem keep[DESKOPS_LINK_MAX];
    const int keep_n = items_keep_files64(keep);
    g_n = 0;
    g_sel_n = 0; g_sel_anchor = -1;             // ★ P7a-9：图标集合变化 -> 选择集合作废
    for (int k = 0; k <= 2; k++) {
        DeskItem it{};
        it.kind = k;
        it.x = DOPS_ICON_X0;
        it.y = DOPS_ICON_Y0 + k * DOPS_ICON_DY;
        g_items[g_n++] = it;
        cfg64_set_icon64(k, it.x, it.y);            // 位置键也回到默认
    }
    items_restore_files64(keep, keep_n);        // ★ v0.11.1：文件快捷方式原样接回来
    g_rec_n = 0;
    g_rec_confirm = -1;
    g_rec_empty_logged = 0;
    set_cache_sync();
    log_set_line("[DESK64] icons reset");
    dbg64_line_begin64();
    dbg64_str("[DESK64] icons reset why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" defaults=3 persisted=1 via=ui.desktop.icons");
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}

// ==================== 回收站 ====================
int desktopops64_recycle_count64() { return g_rec_n; }

static void rec_log_count(const char* tag) {
    dbg64_line_begin64();
    dbg64_str(tag);
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" desktop=");
    dbg64_dec((uint64_t)g_n);
    dbg64_nl();
    dbg64_line_end64();
}

int desktopops64_recycle_add64(int icon_idx) {
    if (icon_idx < 0 || icon_idx >= g_n) return 0;
    const int kind = g_items[icon_idx].kind;
    if (kind == DESKOPS_KIND_RECYCLE) return 0;                 // 回收站自己不能被拖进去
    // ★ 应用快捷方式（注册表来的）：进回收站 = **把快捷方式从桌面删掉**（注册表 desktop=0）。
    //   如实边界：注册表里没有"快捷方式本体"的副本，所以回收站不保留它（不假装能恢复）；
    //   应用本体还在（开始菜单照旧能启动），重新装/重新登记就会再出现。
    if (kind == DESKOPS_KIND_APP) {
        const int reg = g_items[icon_idx].app;
        const int done = (app64_reg_set_desktop64(reg, 0) == 0) ? 1 : 0;
        const char* nm = item_name_of(g_items[icon_idx]);
        for (int i = icon_idx; i + 1 < g_n; i++) g_items[i] = g_items[i + 1];
        g_n--;
        g_rec_confirm = -1;
        dbg64_line_begin64();
        dbg64_str("[RECYCLE64] add kind=");
        dbg64_dec((uint64_t)kind);
        dbg64_str(" name=");
        dbg64_str(nm);
        dbg64_str(" n=");
        dbg64_dec((uint64_t)g_rec_n);
        dbg64_str(" desktop=");
        dbg64_dec((uint64_t)g_n);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)reg);
        dbg64_str(" shortcut-removed=");
        dbg64_dec((uint64_t)done);
        dbg64_str(" (uninstall keeps the app; registry desktop=0)\n");
        dbg64_line_end64();
        gui64_invalidate();
        return done;
    }
    // ★ v0.11.7：文件/文件夹项 —— 删的是**真实条目**：同卷改名进 /Recycle（trash64_put64），
    //   桌面图标由目录扫描自己消失。与 explorer 的删除**同一条路、同一个回收站**（不再存"快捷方式"）。
    if (kind == DESKOPS_KIND_FILE) {
        char nm[DESKOPS_LINK_PATH_MAX];
        s_cpy(nm, base_name64(g_items[icon_idx].path), (int)sizeof(nm));
        char entry[TRASH64_NAME_MAX + 1];
        const int ok = deskdir64_trash64(nm, "desktop-icon", entry, (int)sizeof(entry));
        g_tr_dirty = 1;
        desk_sync64("recycle");
        g_fs_gen_seen = vfs64_mut_gen64();
        dbg64_line_begin64();
        dbg64_str("[RECYCLE64] add kind=");
        dbg64_dec((uint64_t)kind);
        dbg64_str(" name=");
        dbg64_str(nm);
        dbg64_str(" n=");
        dbg64_dec((uint64_t)g_rec_n);
        dbg64_str(" desktop=");
        dbg64_dec((uint64_t)g_n);
        dbg64_str(ok ? " real=1 ok=1 entry=" : " real=1 ok=0 entry=");
        dbg64_str(entry[0] ? entry : "-");
        dbg64_nl();
        dbg64_line_end64();
        gui64_invalidate();
        return ok;
    }
    if (g_rec_n >= DESKOPS_RECYCLE_MAX) return 0;
    g_recycle[g_rec_n++] = kind;
    for (int i = icon_idx; i + 1 < g_n; i++) g_items[i] = g_items[i + 1];
    g_n--;
    g_rec_confirm = -1;
    set_cache_sync();
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] add kind=");
    dbg64_dec((uint64_t)kind);
    dbg64_str(" name=");
    dbg64_str(item_name(kind));
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" desktop=");
    dbg64_dec((uint64_t)g_n);
    dbg64_str(" persisted=1");
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
    return 1;
}

// ==================== ★ v0.11.7：回收站 = **一套数据** ====================
//   /Recycle 由 trash64 维护；资源管理器的"回收站"视图看的就是它。这里只是**第二个视图**，
//   于是"桌面回收站"与"资源管理器回收站"不再各存一份（旧版是"内存集合 + 快捷方式集合"两套）。
//   行 = 先虚拟项（我的电脑/终端/文件夹：删的是桌面集合里的一位，没有文件），再 /Recycle 的真实条目。
static Trash64Ent64 g_trow[TRASH64_LIST_MAX];
static int g_tr_n = 0;

static int rec_vol64() { return deskdir64_vol64(); }

static void rec_files_sync(const char* why) {
    g_tr_n = 0;
    const int vol = rec_vol64();
    if (vol >= 0) {
        panic64_watchdog_pause64();
        const int n = trash64_list64(vol, g_trow, TRASH64_LIST_MAX);
        panic64_watchdog_unpause64();
        if (n > 0) g_tr_n = (n > TRASH64_LIST_MAX) ? TRASH64_LIST_MAX : n;
    }
    g_tr_dirty = 0;
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] files why="); dbg64_str(why ? why : "-");
    dbg64_str(" n=");    dbg64_dec((uint64_t)g_tr_n);
    dbg64_str(" virt="); dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" vol=");  dbg64_dec((uint64_t)(vol < 0 ? 0xFFFF : (uint32_t)vol));
    dbg64_nl();
    dbg64_line_end64();
}
static int rec_total() { return g_rec_n + g_tr_n; }
static int rec_is_real(int i) { return (i >= g_rec_n && i < rec_total()) ? 1 : 0; }
static const char* rec_row_name(int i) {
    if (i < 0) return "";
    if (i < g_rec_n) return item_name(g_recycle[i]);
    const int k = i - g_rec_n;
    return (k >= 0 && k < g_tr_n) ? g_trow[k].name : "";
}
static int rec_row_kind(int i) {
    if (i < 0 || i >= rec_total()) return -1;
    if (i < g_rec_n) return g_recycle[i];
    const int k = i - g_rec_n;
    return g_trow[k].type ? DESKOPS_KIND_FOLDER : DESKOPS_KIND_FILE;
}
static const char* rec_row_tag(int i) {
    if (i < 0) return "";
    if (i < g_rec_n) return gui64_tr("shortcut", "\u5feb\u6377\u65b9\u5f0f");
    const int k = i - g_rec_n;
    if (k < 0 || k >= g_tr_n) return "";
    return g_trow[k].orig[0] ? g_trow[k].orig : TRASH64_DIR;
}

// ★ 本批（回收站虚拟项 ring-3 通道）：虚拟行的「还原」原子动作。
//   窗口行点击 rec_restore 与 desktopops64_vrecycle_restore64（自有 ABI 54）**共用这一份**，
//   语义与打点与开通道之前逐字相同（通道开关不改这条路径）。
static void rec_virt_restore_index(int i) {
    // 虚拟项：回到桌面 = 写回 ui.desktop.icons（本来就没有文件）
    const int kind = g_recycle[i];
    for (int k = i; k + 1 < g_rec_n; k++) g_recycle[k] = g_recycle[k + 1];
    g_rec_n--;
    if (g_n < DESKOPS_MAX_ITEMS) {
        DeskItem it{};
        it.kind = kind;
        item_default_pos(kind, &it.x, &it.y);
        g_items[g_n++] = it;
    }
    g_rec_confirm = -1;
    set_cache_sync();
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] restore kind=");
    dbg64_dec((uint64_t)kind);
    dbg64_str(" name=");
    dbg64_str(item_name(kind));
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" desktop=");
    dbg64_dec((uint64_t)g_n);
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}

static void rec_restore(int i) {
    if (i < 0 || i >= rec_total()) return;
    if (i < g_rec_n) {
        rec_virt_restore_index(i);
        return;
    }
    // 真实条目：从 /Recycle 搬回**原路径**（trash64_restore64 不覆盖；目标已存在 -> why=exists）
    const int k = i - g_rec_n;
    const char* why = "-";
    const int vol = rec_vol64();
    int rc = -1;
    if (vol >= 0) {
        panic64_watchdog_pause64();
        rc = trash64_restore64(vol, g_trow[k].name, &why);
        panic64_watchdog_unpause64();
    }
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] restore kind=");
    dbg64_dec((uint64_t)rec_row_kind(i));
    dbg64_str(" name=");
    dbg64_str(g_trow[k].name);
    dbg64_str(" to=");
    dbg64_str(g_trow[k].orig[0] ? g_trow[k].orig : "-");
    dbg64_str(rc == 0 ? " rc=0" : " rc=-1");
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" real=1 n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" desktop=");
    dbg64_dec((uint64_t)g_n);
    dbg64_nl();
    dbg64_line_end64();
    g_rec_confirm = -1;
    rec_files_sync("restore");
    g_fs_gen_seen = vfs64_mut_gen64();
    desk_sync64("restore");        // 原位置可能就是桌面：搬回来的东西要立刻出图标
    g_fs_gen_seen = vfs64_mut_gen64();
    gui64_invalidate();
}

// ★ 本批（回收站虚拟项 ring-3 通道）：虚拟行的「永久删除」原子动作。
//   窗口行点击 rec_delete 与 desktopops64_vrecycle_delete64（自有 ABI 54）**共用这一份**，
//   语义与打点与开通道之前逐字相同（通道开关不改这条路径）。
static void rec_virt_delete_index(int i) {
    // 虚拟项：删的就是桌面集合里那一位（没有文件可删）
    const int kind = g_recycle[i];
    for (int k = i; k + 1 < g_rec_n; k++) g_recycle[k] = g_recycle[k + 1];
    g_rec_n--;
    g_rec_confirm = -1;
    if (g_rec_sel >= rec_total()) g_rec_sel = rec_total() - 1;
    set_cache_sync();
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] delete done kind=");
    dbg64_dec((uint64_t)kind);
    dbg64_str(" name=");
    dbg64_str(item_name(kind));
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" permanent=1");
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}

static void rec_delete(int i) {
    if (i < 0 || i >= rec_total()) return;
    if (i < g_rec_n) {
        rec_virt_delete_index(i);
        return;
    }
    // 真实条目：**永久删除**（trash64_purge64：有界递归，超界如实 why=budget 并保留未删部分）
    const int k = i - g_rec_n;
    int files = 0, dirs = 0;
    const char* why = "-";
    const int vol = rec_vol64();
    int rc = -1;
    if (vol >= 0) {
        panic64_watchdog_pause64();
        rc = trash64_purge64(vol, g_trow[k].name, &files, &dirs, &why);
        panic64_watchdog_unpause64();
    }
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] delete done kind=");
    dbg64_dec((uint64_t)rec_row_kind(i));
    dbg64_str(" name=");
    dbg64_str(g_trow[k].name);
    dbg64_str(" files="); dbg64_dec((uint64_t)files);
    dbg64_str(" dirs=");  dbg64_dec((uint64_t)dirs);
    dbg64_str(rc == 0 ? " rc=0" : " rc=-1");
    dbg64_str(" why=");   dbg64_str(why ? why : "-");
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_rec_n);
    dbg64_str(" permanent=1 real=1");
    dbg64_nl();
    dbg64_line_end64();
    g_rec_confirm = -1;
    rec_files_sync("purge");
    g_fs_gen_seen = vfs64_mut_gen64();
    if (g_rec_sel >= rec_total()) g_rec_sel = rec_total() - 1;
    gui64_invalidate();
}

static void rec_empty(void) {
    const int had_virt = g_rec_n;
    g_rec_n = 0;
    int fail = 0;
    const int vol = rec_vol64();
    if (vol >= 0) {
        panic64_watchdog_pause64();
        (void)trash64_empty64(vol, &fail);
        panic64_watchdog_unpause64();
    }
    rec_files_sync("empty");
    g_fs_gen_seen = vfs64_mut_gen64();
    g_rec_sel = -1;
    g_rec_confirm = -1;
    set_cache_sync();
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] delete done empty-all permanent=1 n=0 virt=");
    dbg64_dec((uint64_t)had_virt);
    dbg64_str(" files="); dbg64_dec((uint64_t)g_tr_n);
    dbg64_str(" fail=");  dbg64_dec((uint64_t)fail);
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}


// ==================== ★ 本批：回收站虚拟项的 ring-3 通道（自有 ABI 54 的三个薄接口）====================
// 为什么在这里导出：g_recycle[] / g_rec_n / g_items[] / set_cache_sync 全是本文件的 static 状态，
//   ring-3 通道（kernel/syscall64.cpp 的 case 54）只能转发进来 —— 与窗口行点击走**同一份**代码。
// 边界（如实）：只管虚拟项（kind 0..7，桌面集合里的那几位）；/Recycle 里的真实条目不在本批范围。
int desktopops64_vrecycle_count64() { return g_rec_n; }

int desktopops64_vrecycle_kinds64(int* out, int max) {
    if (!out || max <= 0) return 0;
    int n = 0;
    for (int i = 0; i < g_rec_n && n < max; i++) out[n++] = g_recycle[i];
    return n;
}

int desktopops64_vrecycle_restore64(int kind) {
    for (int i = 0; i < g_rec_n; i++) {
        if (g_recycle[i] == kind) { rec_virt_restore_index(i); return 0; }
    }
    return -2;              // -ENOENT：回收站里没有这个 kind
}

int desktopops64_vrecycle_delete64(int kind) {
    for (int i = 0; i < g_rec_n; i++) {
        if (g_recycle[i] == kind) { rec_virt_delete_index(i); return 0; }
    }
    return -2;              // -ENOENT
}
// ---- 回收站窗口几何/绘制 ----
#define REC_ROW_H  26
static void rec_btn_rect(const Window* w, int idx, int* x, int* y, int* bw, int* bh) {
    const char* lbl0 = gui64_tr("Restore", "恢复");
    const char* lbl1 = gui64_tr("Delete permanently", "永久删除");
    const char* lbl2 = gui64_tr("Empty", "清空");
    const char* lb[3] = { lbl0, lbl1, lbl2 };
    int total = 0;
    int widths[3];
    for (int i = 0; i < 3; i++) {
        widths[i] = p2ui_text_w64(lb[i]) + THEME64_POP_PAD * 2;
        total += widths[i] + THEME64_POP_GAP;
    }
    total -= THEME64_POP_GAP;
    int bx = w->client_x + w->client_w - THEME64_POP_PAD - total;
    if (bx < w->client_x + THEME64_POP_PAD) bx = w->client_x + THEME64_POP_PAD;
    for (int i = 0; i < 3; i++) {
        if (i == idx) {
            *x = bx; *y = w->client_y + w->client_h - THEME64_POP_BTN_H - THEME64_POP_PAD;
            *bw = widths[i]; *bh = THEME64_POP_BTN_H;
            return;
        }
        bx += widths[i] + THEME64_POP_GAP;
    }
    *x = 0; *y = 0; *bw = 0; *bh = 0;
}
static void rec_confirm_rect(const Window* w, int idx, int* x, int* y, int* bw, int* bh) {
    const int cw = 320, ch = 130;
    const int cx = w->client_x + (w->client_w - cw) / 2;
    const int cy = w->client_y + (w->client_h - ch) / 2;
    const int bwd = 110, bht = THEME64_POP_BTN_H;
    if (idx == 0) { *x = cx + cw - bwd * 2 - THEME64_POP_GAP - THEME64_POP_PAD; *y = cy + ch - bht - THEME64_POP_PAD; }
    else          { *x = cx + cw - bwd - THEME64_POP_PAD; *y = cy + ch - bht - THEME64_POP_PAD; }
    *bw = bwd; *bh = bht;
}
// 二次确认对话框的按钮矩形打点（自动验收要点"确认/取消"）
static void rec_log_confirm(const Window* w, int which) {
    int c0x = 0, c0y = 0, c0w = 0, c0h = 0, c1x = 0, c1y = 0, c1w = 0, c1h = 0;
    rec_confirm_rect(w, 0, &c0x, &c0y, &c0w, &c0h);
    rec_confirm_rect(w, 1, &c1x, &c1y, &c1w, &c1h);
    dbg64_line_begin64();
    dbg64_str("[RECYCLE64] confirm dialog which=");
    dbg64_dec((uint64_t)which);
    dbg64_str(" confirm_btn=");
    dbg64_dec((uint64_t)c0x); dbg64_str(","); dbg64_dec((uint64_t)c0y);
    dbg64_str("-"); dbg64_dec((uint64_t)c0w); dbg64_str("x"); dbg64_dec((uint64_t)c0h);
    dbg64_str(" cancel_btn=");
    dbg64_dec((uint64_t)c1x); dbg64_str(","); dbg64_dec((uint64_t)c1y);
    dbg64_str("-"); dbg64_dec((uint64_t)c1w); dbg64_str("x"); dbg64_dec((uint64_t)c1h);
    dbg64_str(" two_step=1 (nothing deleted before confirm)");
    dbg64_nl();
    dbg64_line_end64();
}
static void rec_row_rect(const Window* w, int i, int* x, int* y, int* bw, int* bh) {
    *x = w->client_x + 8;
    *y = w->client_y + 34 + i * REC_ROW_H;
    *bw = w->client_w - 16;
    *bh = REC_ROW_H - 2;
}

static void rec_draw(Window* w) {
    if (g_tr_dirty) rec_files_sync("draw");      // /Recycle 行缓存只在"世代号变过"之后重读一次
    const Theme64Tokens* t = theme64_tokens64();
    const bool zh = gui64_lang_zh();
    const int total = rec_total();
    p2ui_text64(w->client_x + 12, w->client_y + 8,
                zh ? "\u56de\u6536\u7ad9" : "Recycle Bin", t->text);
    {
        char b[16]; int n = 0;
        b[n++] = '(';
        if (total >= 10) b[n++] = (char)('0' + (total / 10) % 10);
        b[n++] = (char)('0' + total % 10);
        b[n++] = ')';
        b[n] = 0;
        p2ui_text64(w->client_x + 12 + p2ui_text_w64(zh ? "\u56de\u6536\u7ad9" : "Recycle Bin") + 6,
                    w->client_y + 8, b, t->text_dim);
    }
    if (total == 0) {
        // 空状态（需求：空回收站要有空状态）
        p2ui_text64(w->client_x + 14, w->client_y + 46,
                    gui64_tr("Recycle Bin is empty.", "\u56de\u6536\u7ad9\u662f\u7a7a\u7684\u3002"), t->text_dim);
        p2ui_text64(w->client_x + 14, w->client_y + 46 + p2ui_line_h64() + 4,
                    gui64_tr("Delete a file to send it here (restorable).",
                             "\u5220\u9664\u7684\u6587\u4ef6\u4f1a\u8fdb\u8fd9\u91cc\uff08\u53ef\u6062\u590d\uff09\u3002"), t->text_dim);
        if (!g_rec_empty_logged) {
            g_rec_empty_logged = 1;
            dbg64_str("[RECYCLE64] empty (recycle bin is empty)");
            dbg64_nl();
        }
    } else {
        g_rec_empty_logged = 0;
        for (int i = 0; i < total; i++) {
            int x, y, bw, bh;
            rec_row_rect(w, i, &x, &y, &bw, &bh);
            if (i == g_rec_sel) gfx64_fill_round64(x - 2, y - 1, bw + 4, bh + 2, THEME64_R_BUTTON, t->sel_bg, 90);
            p2ui_text64(x + 4, y + (bh - p2ui_line_h64()) / 2, rec_row_name(i), t->text);
            p2ui_text64(x + bw - 200, y + (bh - p2ui_line_h64()) / 2, rec_row_tag(i), t->text_dim);
        }
    }
    // 底部按钮
    const char* lb[3] = { gui64_tr("Restore", "\u6062\u590d"), gui64_tr("Delete permanently", "\u6c38\u4e45\u5220\u9664"),
                          gui64_tr("Empty", "\u6e05\u7a7a") };
    for (int i = 0; i < 3; i++) {
        int x, y, bw, bh;
        rec_btn_rect(w, i, &x, &y, &bw, &bh);
        if (bw > 0) {
            const uint32_t bg = (i == 1) ? t->btn_close : t->btn_bg;
            gfx64_fill_round64(x, y, bw, bh, THEME64_R_BUTTON, bg, 235);
            p2ui_text64(x + (bw - p2ui_text_w64(lb[i])) / 2, y + (bh - p2ui_line_h64()) / 2, lb[i], t->btn_glyph);
        }
    }
    // 二次确认（永久删除）
    if (g_rec_confirm != -1) {
        const int cw = 320, ch = 130;
        const int cx = w->client_x + (w->client_w - cw) / 2;
        const int cy = w->client_y + (w->client_h - ch) / 2;
        p2ui_popup64(cx, cy, cw, ch, THEME64_POP_R, THEME64_POP_R, t, t->client_bg, THEME64_A_POP);
        p2ui_text64(cx + 16, cy + 14, gui64_tr("Delete permanently?", "\u6c38\u4e45\u5220\u9664\uff1f"), t->text);
        p2ui_text64(cx + 16, cy + 14 + p2ui_line_h64() + 6,
                    gui64_tr("This cannot be undone.", "\u5220\u9664\u540e\u4e0d\u53ef\u6062\u590d\u3002"), t->text_dim);
        const char* lbl[2] = { gui64_tr("Confirm", "\u786e\u8ba4"), gui64_tr("Cancel", "\u53d6\u6d88") };
        for (int i = 0; i < 2; i++) {
            int x, y, bw, bh;
            rec_confirm_rect(w, i, &x, &y, &bw, &bh);
            gfx64_fill_round64(x, y, bw, bh, THEME64_R_BUTTON, i == 0 ? t->btn_close : t->btn_bg, 240);
            p2ui_text64(x + (bw - p2ui_text_w64(lbl[i])) / 2, y + (bh - p2ui_line_h64()) / 2, lbl[i], t->btn_glyph);
        }
    }
}

static void rec_click(Window* w, int cx, int cy) {
    const int mx = w->client_x + cx, my = w->client_y + cy;
    const int total = rec_total();
    if (g_rec_confirm != -1) {
        for (int i = 0; i < 2; i++) {
            int x, y, bw, bh;
            rec_confirm_rect(w, i, &x, &y, &bw, &bh);
            if (mx >= x && mx < x + bw && my >= y && my < y + bh) {
                if (i == 0) { if (g_rec_confirm == -2) rec_empty(); else rec_delete(g_rec_confirm); }
                else {
                    dbg64_line_begin64();
                    dbg64_str("[RECYCLE64] delete ask cancel idx=");
                    dbg64_dec((uint64_t)g_rec_confirm);
                    dbg64_str(" n=");
                    dbg64_dec((uint64_t)g_rec_n);
                    dbg64_nl();
                    dbg64_line_end64();
                    g_rec_confirm = -1;
                }
                gui64_invalidate_window(w);
                return;
            }
        }
        return;     // 确认框是模态：其余点击先不处理
    }
    for (int i = 0; i < total; i++) {
        int x, y, bw, bh;
        rec_row_rect(w, i, &x, &y, &bw, &bh);
        if (mx >= x && mx < x + bw && my >= y && my < y + bh) {
            g_rec_sel = i;
            dbg64_line_begin64();
            dbg64_str("[RECYCLE64] select idx=");
            dbg64_dec((uint64_t)i);
            dbg64_str(" kind=");
            dbg64_dec((uint64_t)(rec_row_kind(i) < 0 ? 0 : rec_row_kind(i)));
            dbg64_str(" name=");
            dbg64_str(rec_row_name(i));
            dbg64_str(" real=");
            dbg64_dec((uint64_t)rec_is_real(i));
            dbg64_nl();
            dbg64_line_end64();
            gui64_invalidate_window(w);
            return;
        }
    }
    for (int i = 0; i < 3; i++) {
        int x, y, bw, bh;
        rec_btn_rect(w, i, &x, &y, &bw, &bh);
        if (bw > 0 && mx >= x && mx < x + bw && my >= y && my < y + bh) {
            const int s = (g_rec_sel >= 0 && g_rec_sel < total) ? g_rec_sel : 0;
            if (i == 0) {                       // 恢复
                if (total > 0) rec_restore(s);
            } else if (i == 1) {                // 永久删除 -> 先二次确认（确认前不删）
                if (total > 0) {
                    g_rec_confirm = s;
                    dbg64_line_begin64();
                    dbg64_str("[RECYCLE64] delete ask kind=");
                    dbg64_dec((uint64_t)(rec_row_kind(s) < 0 ? 0 : rec_row_kind(s)));
                    dbg64_str(" name=");
                    dbg64_str(rec_row_name(s));
                    dbg64_str(" confirm=1");
                    dbg64_str(" real=");
                    dbg64_dec((uint64_t)rec_is_real(s));
                    dbg64_nl();
                    dbg64_line_end64();
                    rec_log_confirm(w, 1);
                }
            } else if (total > 0) {              // 清空（同样是永久删除，先确认）
                g_rec_confirm = -2;              // -2 = 清空全部待确认
                dbg64_str("[RECYCLE64] delete ask empty-all confirm=1");
                dbg64_nl();
                rec_log_confirm(w, 2);
            }
            gui64_invalidate_window(w);
            return;
        }
    }
}

static void rec_key(Window* w, char c) {
    (void)w;
    if (c == 0x1B) {
        if (g_rec_confirm != -1) { g_rec_confirm = -1; gui64_invalidate_window(g_rec_win); }
    }
}

void desktopops64_recycle_open64() {
    if (gui64_window_alive(g_rec_win)) { gui64_set_active(g_rec_win); return; }
    const int sw = gui64_screen_w(), sh = gui64_screen_h();
    int w = 460, h = 300;
    if (w > sw - 40) w = sw - 40;
    if (h > sh - gui64_taskbar_h() - 40) h = sh - gui64_taskbar_h() - 40;
    g_rec_win = gui64_create_window(gui64_tr("Recycle Bin", "回收站"),
                                    (sw - w) / 2, (sh - h) / 2 - 20, w, h,
                                    rec_draw, rec_key, rec_click, APP_ID_RECYCLE);
    if (!g_rec_win) return;
    gui64_set_min_size(g_rec_win, 360, 220);
    rec_files_sync("open");                        // ★ v0.11.7：把 /Recycle 的真实条目读进同一个列表
    g_rec_sel = rec_total() > 0 ? 0 : -1;
    g_rec_confirm = -1;
    dbg64_str("[APP] recycle opened");
    dbg64_nl();
    rec_log_count("[RECYCLE64] count");
    // ★ 回收站窗口几何 + 按钮矩形（自动验收要点按钮；坐标都是屏幕绝对坐标）
    {
        dbg64_line_begin64();
        dbg64_str("[RECYCLE64] geom x=");
        dbg64_dec((uint64_t)g_rec_win->x);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)g_rec_win->y);
        dbg64_str(" w=");
        dbg64_dec((uint64_t)g_rec_win->w);
        dbg64_str(" h=");
        dbg64_dec((uint64_t)g_rec_win->h);
        dbg64_str(" client=");
        dbg64_dec((uint64_t)g_rec_win->client_w);
        dbg64_str("x");
        dbg64_dec((uint64_t)g_rec_win->client_h);
        dbg64_str(" row_h=");
        dbg64_dec((uint64_t)REC_ROW_H);
        dbg64_nl();
        dbg64_line_end64();
        static const char* nm[3] = { "restore", "delete", "empty" };
        for (int i = 0; i < 3; i++) {
            int bx = 0, by = 0, bw = 0, bh = 0;
            rec_btn_rect(g_rec_win, i, &bx, &by, &bw, &bh);
            dbg64_line_begin64();
            dbg64_str("[RECYCLE64] btn idx=");
            dbg64_dec((uint64_t)i);
            dbg64_str(" name=");
            dbg64_str(nm[i]);
            dbg64_str(" x=");
            dbg64_dec((uint64_t)bx);
            dbg64_str(" y=");
            dbg64_dec((uint64_t)by);
            dbg64_str(" w=");
            dbg64_dec((uint64_t)bw);
            dbg64_str(" h=");
            dbg64_dec((uint64_t)bh);
            dbg64_nl();
            dbg64_line_end64();
        }
for (int i = 0; i < rec_total(); i++) {
            int bx = 0, by = 0, bw = 0, bh = 0;
            rec_row_rect(g_rec_win, i, &bx, &by, &bw, &bh);
            dbg64_line_begin64();
            dbg64_str("[RECYCLE64] row idx=");
            dbg64_dec((uint64_t)i);
            dbg64_str(" x=");
            dbg64_dec((uint64_t)bx);
            dbg64_str(" y=");
            dbg64_dec((uint64_t)by);
            dbg64_str(" w=");
            dbg64_dec((uint64_t)bw);
            dbg64_str(" h=");
            dbg64_dec((uint64_t)bh);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
}
void desktopops64_recycle_reset64() {
    if (gui64_window_alive(g_rec_win)) gui64_destroy_window(g_rec_win);
    g_rec_win = nullptr;
    g_rec_sel = -1;
    g_rec_confirm = -1;
    dbg64_str("[APP] recycle closed");
    dbg64_nl();
}

// ==================== 桌面右键菜单 ====================
static void menu_measure(void) {
    int w = 0;
    for (int i = 0; i < g_menu_n; i++) {
        const int tw = p2ui_text_w64(gui64_lang_zh() ? g_menu_tbl[i].zh : g_menu_tbl[i].en);
        if (tw > w) w = tw;
    }
    g_menu_w = w + THEME64_POP_PAD * 2 + 28;      // 28 = 左侧图标列（Token 组合出来的）
    if (g_menu_w < 180) g_menu_w = 180;
    if (g_menu_w > 320) g_menu_w = 320;
    g_menu_h = g_menu_n * g_menu_item_h + THEME64_POP_PAD;
}

void desktopops64_menu_geom64(int* x, int* y, int* w, int* h) {
    if (x) *x = g_menu_x;
    if (y) *y = g_menu_y;
    if (w) *w = g_menu_w;
    if (h) *h = g_menu_h;
}
int desktopops64_menu_is_open64() { return g_menu_open; }
int desktopops64_menu_items64() { return g_menu_n; }

// 打开菜单的公共几何/打点（两种菜单共用；调用方先设好 g_menu_tbl/g_menu_n/g_menu_icon）
static void menu_do_open64(int mx, int my) {
    menu_measure();
    const int sw = gui64_screen_w(), sh = gui64_screen_h() - gui64_taskbar_h();
    int x = mx, y = my;
    if (x + g_menu_w > sw - 4) x = sw - 4 - g_menu_w;
    if (y + g_menu_h > sh - 4) y = sh - 4 - g_menu_h;
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    g_menu_x = x; g_menu_y = y;
    g_menu_open = 1;
    g_menu_hover = -1;
    gui64_invalidate();
    dbg64_line_begin64();
    dbg64_str("[DESK64] menu open x=");
    dbg64_dec((uint64_t)g_menu_x);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)g_menu_y);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)g_menu_w);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)g_menu_h);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_menu_n);
    {
        int en = 0;
        for (int i = 0; i < g_menu_n; i++) if (g_menu_tbl[i].enabled) en++;
        dbg64_str(" enabled=");
        dbg64_dec((uint64_t)en);
    }
    dbg64_str(" row=");
    dbg64_dec((uint64_t)g_menu_item_h);
    dbg64_str(" r=");
    dbg64_dec((uint64_t)THEME64_POP_R);
    dbg64_str(" shadow=2 edge=1 (acrylic)");
    if (g_menu_icon >= 0) { dbg64_str(" for=icon idx="); dbg64_dec((uint64_t)g_menu_icon); }
    dbg64_nl();
    dbg64_line_end64();
    for (int i = 0; i < g_menu_n; i++) {
        dbg64_line_begin64();
        dbg64_str("[DESK64] menu item idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" id=");
        dbg64_dec((uint64_t)g_menu_tbl[i].id);
        dbg64_str(" name=");
        dbg64_str(gui64_lang_zh() ? g_menu_tbl[i].zh : g_menu_tbl[i].en);
        dbg64_str(" enabled=");
        dbg64_dec((uint64_t)g_menu_tbl[i].enabled);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)(g_menu_y + THEME64_POP_PAD / 2 + i * g_menu_item_h));
        dbg64_str(" h=");
        dbg64_dec((uint64_t)g_menu_item_h);
        if (!g_menu_tbl[i].enabled) { dbg64_str(" why="); dbg64_str(g_menu_tbl[i].why ? g_menu_tbl[i].why : "n/a"); }
        dbg64_nl();
        dbg64_line_end64();
    }
}
void desktopops64_menu_open64(int mx, int my) {
    g_menu_tbl = kMenu;
    g_menu_n = DOPS_MENU_N;
    g_menu_icon = -1;                 // 桌面空白菜单（无目标图标）
    menu_do_open64(mx, my);
}
void desktopops64_icon_menu_open64(int idx, int mx, int my) {
    if (idx < 0 || idx >= g_n) { desktopops64_menu_open64(mx, my); return; }
    g_menu_tbl = kIconMenu;
    g_menu_n = DOPS_ICONMENU_N;
    g_menu_icon = idx;                // ★ P7a-8：绑定目标图标
    // 选出该图标（右键 = 先选中再弹菜单，与 Windows 一致）
    desktopops64_select_only64(idx);
    menu_do_open64(mx, my);
}
int desktopops64_menu_target64() { return g_menu_icon; }

void desktopops64_menu_close64(const char* why) {
    if (!g_menu_open) return;
    g_menu_open = 0;
    g_menu_hover = -1;
    gui64_invalidate();
    dbg64_line_begin64();
    dbg64_str("[DESK64] menu close why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
}

void desktopops64_menu_move64(int mx, int my) {
    if (!g_menu_open) return;
    int hov = -1;
    if (mx >= g_menu_x && mx < g_menu_x + g_menu_w && my >= g_menu_y && my < g_menu_y + g_menu_h) {
        hov = (my - g_menu_y - THEME64_POP_PAD / 2) / g_menu_item_h;
        if (hov < 0 || hov >= g_menu_n) hov = -1;
        else if (!g_menu_tbl[hov].enabled) hov = -1;      // 置灰项不参与高亮
    }
    if (hov != g_menu_hover) {
        g_menu_hover = hov;
        gui64_dirty(g_menu_x, g_menu_y, g_menu_w, g_menu_h);
    }
}

static void menu_action(int idx) {
    // ★ P7a-8：图标右键菜单走**独立** id 空间（与桌面空白菜单不同），先分流。
    if (g_menu_icon >= 0) { icon_menu_action(idx); return; }
    const DeskMenuItem& it = g_menu_tbl[idx];
    const char* done = "1";
    const char* why = "";
    if (!it.enabled) {
        done = "0";
        why = it.why ? it.why : "disabled";
    } else {
        switch (it.id) {
            case DOPS_MENU_ID_REFRESH:
                gui64_invalidate();
                why = "desktop repainted";
                break;
            case DOPS_MENU_ID_NEWFOLDER: {
                /* ★ v0.12.7：**真落盘**。旧实现只往 g_items[] 里塞一条虚拟项，日志自己都写着
                 *   "no /Desktop volume in this batch" —— 于是"桌面新建的文件夹"在 ~/Desktop 里根本不存在
                 *   （用户实测缺陷 #1/#2）。现在：在桌面真实目录里 mkdir（撞名自动 (2)(3)…），
                 *   成功就重扫目录，让图标来自目录而不是内存表。 */
                char uniq[DESKDIR_NAME_MAX + 1];
                char full[DESKOPS_LINK_PATH_MAX];
                uniq[0] = 0;
                full[0] = 0;                                        // ★ v0.12.13：失败路径上日志不会打出未初始化字节
                const char* base = gui64_tr("NewFolder", "新建文件夹");
                const char* dir = deskdir64_dir64();
                const int slot = deskdir64_slot64();
                int rc = -1;
                // ★ v0.12.13：失败原因不再静默。根因：这一整段以前无论怎么失败都只打 rc=65535，
                //   用户/验收都看不出"是名字被拒、卷不可用、还是只读/权限"。现在把原因枚举写进同一行日志
                //   （格式是**追加字段**，既有 grep 的前缀一个字节都不变）。
                const char* nf_why = "ok";
                if (deskdir64_unique_name64(base, uniq, (int)sizeof(uniq)) == 0) {
                    nf_why = "unique-name-failed";              // 99 个候选名都撞了（绝不覆盖）
                } else {
                    s_cpy(full, dir, (int)sizeof(full));
                    int n = 0; while (full[n]) n++;
                    if (n > 0 && full[n - 1] != '/' && n < (int)sizeof(full) - 1) { full[n++] = '/'; full[n] = 0; }
                    int k = n;
                    for (int i = 0; uniq[i] && k < (int)sizeof(full) - 1; i++) full[k++] = uniq[i];
                    full[k] = 0;

                    if (slot >= 0) {
                        rc = vfs64_mkdir_on64(slot, full);
                    } else {
                        rc = vfs64_mkdir64(full);
                    }
                    if (rc == 0) {
                        nf_why = "ok";
                        desk_sync64("newfolder");            /* 目录已变 -> 立刻重建文件项 */
                    } else if (rc == -VFS64_EACCES) {
                        nf_why = "perm-denied";             // 权限错（vfs64 已打 [PERM64] deny 行）
                    } else if (rc == -1) {
                        nf_why = "bad-name-or-parent";      // 名字非法 / 父目录不存在 / 已存在（vfs64 已打 path bad 行）
                    } else {
                        nf_why = "vfs-error";
                    }
                }
                dbg64_line_begin64();
                dbg64_str("[DESK64] newfolder name=");
                dbg64_str(uniq);
                dbg64_str(" path=");
                dbg64_str(full);
                dbg64_str(" rc=");
                dbg64_dec((uint64_t)(uint32_t)(rc < 0 ? 0xFFFFu : (uint32_t)rc));
                // ★ v0.12.13：失败的**原因枚举**（新增字段，放在既有字段之后，前缀格式不变）
                dbg64_str(" why=");
                dbg64_str(nf_why);
                dbg64_str(" persisted=1 real=1 files=");
                dbg64_dec((uint64_t)deskdir64_count64());
                dbg64_nl();
                dbg64_line_end64();
                if (rc == 0) {
                    gui64_invalidate();
                    why = "folder created on volume";
                } else {
                    done = "0";
                    why = nf_why;                                // 外层 menu action 行也带上同一个原因
                }
                break;
            }
            case DOPS_MENU_ID_PERSON:
                app_settings_open64();
                why = "settings opened (personalization group; page switching is another line's file)";
                break;
            case DOPS_MENU_ID_DISPLAY:
                app_settings_open64();
                why = "settings opened (default page = display)";
                break;
            case DOPS_MENU_ID_TERM:
                app_term_open64();
                why = "terminal opened";
                break;
            default:
                done = "0";
                why = "not implemented";
                break;
        }
    }
    dbg64_line_begin64();
    dbg64_str("[DESK64] menu action id=");
    dbg64_dec((uint64_t)it.id);
    dbg64_str(" name=");
    dbg64_str(gui64_lang_zh() ? it.zh : it.en);
    dbg64_str(" done=");
    dbg64_str(done);
    dbg64_str(" why=");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}

int desktopops64_menu_press64(int mx, int my, int button) {
    if (!g_menu_open) return 0;
    (void)button;
    if (mx >= g_menu_x && mx < g_menu_x + g_menu_w && my >= g_menu_y && my < g_menu_y + g_menu_h) {
        const int idx = (my - g_menu_y - THEME64_POP_PAD / 2) / g_menu_item_h;
        desktopops64_menu_close64("action");
        if (idx >= 0 && idx < g_menu_n) menu_action(idx);
        return 1;
    }
    desktopops64_menu_close64("outside");     // 点外部关闭（需求）
    return 1;
}

int desktopops64_menu_key64(uint8_t c) {
    if (!g_menu_open) return 0;
    if (c == 0x1B) { desktopops64_menu_close64("esc"); return 1; }
    if (c == 0xFD) { g_menu_hover = (g_menu_hover <= 0) ? g_menu_n - 1 : g_menu_hover - 1; gui64_dirty(g_menu_x, g_menu_y, g_menu_w, g_menu_h); return 1; }
    if (c == 0xFE) { g_menu_hover = (g_menu_hover + 1) % g_menu_n; gui64_dirty(g_menu_x, g_menu_y, g_menu_w, g_menu_h); return 1; }
    if (c == '\n' || c == '\r') {
        const int idx = (g_menu_hover >= 0) ? g_menu_hover : 0;
        if (idx >= g_menu_n) return 1;
        desktopops64_menu_close64("action");
        menu_action(idx);
        return 1;
    }
    return 1;     // 菜单打开时吞掉其它键（与开始菜单同语义）
}

void desktopops64_menu_draw64() {
    if (!g_menu_open) return;
    const Theme64Tokens* t = theme64_tokens64();
    const bool zh = gui64_lang_zh();
    // 亚克力 + 圆角 + 双层浅阴影 + 1px 高光边（p2ui_popup64 一次到位，数字全在 Token）
    p2ui_popup64(g_menu_x, g_menu_y, g_menu_w, g_menu_h, THEME64_POP_R, THEME64_POP_R,
                 t, t->client_bg, t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    for (int i = 0; i < g_menu_n; i++) {
        const int iy = g_menu_y + THEME64_POP_PAD / 2 + i * g_menu_item_h;
        if (i == g_menu_hover)
            gfx64_fill_round64(g_menu_x + 4, iy + 2, g_menu_w - 8, g_menu_item_h - 4,
                               THEME64_R_BUTTON, t->sel_bg, 110);
        const uint32_t fg = g_menu_tbl[i].enabled ? t->text : t->text_dim;
        const int ty = iy + (g_menu_item_h - p2ui_line_h64()) / 2;
        p2ui_text64(g_menu_x + THEME64_POP_PAD + 22, ty,
                    zh ? g_menu_tbl[i].zh : g_menu_tbl[i].en, fg);
        if (!g_menu_tbl[i].enabled) {
            // 置灰项打点提示（需求：做不到的项如实置灰并打点）—— 画一个小圆点做视觉标记
            p2ui_fill_circle64(g_menu_x + THEME64_POP_PAD + 10, iy + g_menu_item_h / 2, 3, fg, 200);
        } else {
            p2ui_fill_circle64(g_menu_x + THEME64_POP_PAD + 10, iy + g_menu_item_h / 2, 3, t->accent, 220);
        }
    }
}

// ==================== 玻璃选择框 ====================
int desktopops64_selbox_active64() { return g_sel_active; }
void desktopops64_selbox_rect64(int* x, int* y, int* w, int* h) {
    int bx = g_sel_x0 < g_sel_x1 ? g_sel_x0 : g_sel_x1;
    int by = g_sel_y0 < g_sel_y1 ? g_sel_y0 : g_sel_y1;
    int bw = g_sel_x0 < g_sel_x1 ? g_sel_x1 - g_sel_x0 : g_sel_x0 - g_sel_x1;
    int bh = g_sel_y0 < g_sel_y1 ? g_sel_y1 - g_sel_y0 : g_sel_y0 - g_sel_y1;
    if (x) *x = bx;
    if (y) *y = by;
    if (w) *w = bw;
    if (h) *h = bh;
}
int desktopops64_selbox_count64() { return g_sel_sel; }
void desktopops64_selbox_begin64(int x, int y) {
    g_sel_active = 1;
    g_sel_x0 = x; g_sel_y0 = y;
    g_sel_x1 = x; g_sel_y1 = y;
    g_sel_sel = -1;
    g_sel_logged = 0;
    g_sel_pvalid = 0;                                  // ★ v0.12.13：新的一次框选，没有"上一帧矩形"
}
// ★ v0.12.13：旧框与新框**一起**标脏（带同样的 3px 外扩），并记下这一帧的框给下一帧用
static void selbox_dirty_swap(int bx, int by, int bw, int bh) {
    if (g_sel_pvalid) gui64_dirty(g_sel_px - 3, g_sel_py - 3, g_sel_pw + 6, g_sel_ph + 6);   // 旧框：擦
    gui64_dirty(bx - 3, by - 3, bw + 6, bh + 6);                                             // 新框：画
    g_sel_px = bx; g_sel_py = by; g_sel_pw = bw; g_sel_ph = bh;
    g_sel_pvalid = 1;
}
static int sel_recompute(void) {
    int sel = -1;
    for (int i = 0; i < g_n; i++)
        if (desktopops64_rect_hit64(i, g_sel_x0, g_sel_y0, g_sel_x1, g_sel_y1)) sel = i;
    if (sel != g_sel_sel) { g_sel_sel = sel; return 1; }
    return 0;
}
int desktopops64_selbox_update64(int x, int y) {
    if (!g_sel_active) return 0;
    if (x == g_sel_x1 && y == g_sel_y1) return 0;
    g_sel_x1 = x; g_sel_y1 = y;
    sel_recompute();
    int bx, by, bw, bh;
    desktopops64_selbox_rect64(&bx, &by, &bw, &bh);
    selbox_dirty_swap(bx, by, bw, bh);                 // ★ v0.12.13：旧框与新框一起标脏（原来只脏新框）
    // 玻璃选择框的第一帧就打出几何证据（边缘可见 + 框内 alpha=0）
    if (!g_sel_logged && bw > 0 && bh > 0) {
        g_sel_logged = 1;
        dbg64_line_begin64();
        dbg64_str("[DESK64] selbox glass x=");
        dbg64_dec((uint64_t)bx);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)by);
        dbg64_str(" w=");
        dbg64_dec((uint64_t)bw);
        dbg64_str(" h=");
        dbg64_dec((uint64_t)bh);
        dbg64_str(" corner=");
        dbg64_dec((uint64_t)THEME64_R_BUTTON);
        dbg64_str(" edge=1 inside_alpha=0 sel=");
        dbg64_dec((uint64_t)(g_sel_sel < 0 ? 0 : g_sel_sel + 1));
        dbg64_nl();
        dbg64_line_end64();
    }
    return 1;
}
void desktopops64_selbox_end64() {
    if (!g_sel_active) return;
    int bx, by, bw, bh;
    desktopops64_selbox_rect64(&bx, &by, &bw, &bh);
    int sel = 0;
    for (int i = 0; i < g_n; i++) if (desktopops64_rect_hit64(i, g_sel_x0, g_sel_y0, g_sel_x1, g_sel_y1)) sel++;
    // ★ 兼容既有验收的格式（gui_modern64_test 的鼠标闭环靠这一行定位光标）
    dbg64_str("[UI] selbox x0=");
    dbg64_dec((uint64_t)bx);
    dbg64_str(" y0=");
    dbg64_dec((uint64_t)by);
    dbg64_str(" x1=");
    dbg64_dec((uint64_t)(bx + bw));
    dbg64_str(" y1=");
    dbg64_dec((uint64_t)(by + bh));
    dbg64_str(" sel=");
    dbg64_dec((uint64_t)sel);
    dbg64_nl();
    dbg64_str("[DESK64] selbox result sel=");
    dbg64_dec((uint64_t)sel);
    dbg64_str(" glass=1 inside_alpha=0");
    dbg64_nl();
    g_sel_active = 0;
    g_sel_sel = -1;
    // ★ v0.12.13：收尾要把**上一帧的框**和最后一帧的框都擦掉（原来只擦最后一个矩形，
    //   前面几帧的边线就留在屏幕上了 —— 这正是"框选拖影"最容易被看见的一帧）。
    if (g_sel_pvalid) gui64_dirty(g_sel_px - 3, g_sel_py - 3, g_sel_pw + 6, g_sel_ph + 6);
    gui64_dirty(bx - 3, by - 3, bw + 6, bh + 6);
    g_sel_pvalid = 0;
}

// 圆角矩形内部判定（px,py 相对矩形左上角；用于"只画边框环"）
static bool rr_inside(int /*x*/, int /*y*/, int w, int h, int r, int px, int py) {
    if (px < 0 || py < 0 || px >= w || py >= h) return false;
    if (r <= 0) return true;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    const int cx = px - (w - 1) / 2, cy = py - (h - 1) / 2;    // 相对中心
    const int hw = w / 2 - r, hh = h / 2 - r;
    int dx = cx < 0 ? -cx : cx, dy = cy < 0 ? -cy : cy;
    if (dx > hw) dx -= hw; else dx = 0;
    if (dy > hh) dy -= hh; else dy = 0;
    return (dx * dx + dy * dy) <= r * r;
}

// 玻璃选择框绘制：**框内一个像素都不铺**；只画 3px 玻璃环（Token sel_fill）+ 突出边缘（Token sel_edge）
void desktopops64_selbox_draw64() {
    if (!g_sel_active) return;
    int bx, by, bw, bh;
    desktopops64_selbox_rect64(&bx, &by, &bw, &bh);
    if (bw < 2 || bh < 2) return;
    const Theme64Tokens* t = theme64_tokens64();
    const int r = THEME64_R_BUTTON;
    const int ring = 3;
    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            if (!rr_inside(bx, by, bw, bh, r, x, y)) continue;
            const bool outer = rr_inside(bx + ring, by + ring, bw - ring * 2, bh - ring * 2, r - ring, x - ring, y - ring);
            if (outer) continue;                      // 框内：**不落笔**（全透明）
            gfx64_blend64(bx + x, by + y, t->sel_fill, 70);
        }
    }
    gfx64_stroke_round64(bx, by, bw, bh, r, t->sel_edge, 255);                    // 边缘（看得清）
    gfx64_stroke_round64(bx + 1, by + 1, bw - 2, bh - 2, r - 1, rgb(255, 255, 255), 120);   // 玻璃高光
    gfx64_stroke_round64(bx - 1, by - 1, bw + 2, bh + 2, r + 1, t->sel_edge, 90);         // 外扩 1px：更突出
}

// ==================== 自检 ====================
int desktopops64_selftest64() {
    int fails = 0;
    // 1) 圆角内部判定：中心在内、四角在外
    if (!rr_inside(0, 0, 40, 40, 9, 20, 20)) fails |= 1;
    if (rr_inside(0, 0, 40, 40, 9, 0, 0)) fails |= 2;
    // 2) 集合解析：默认 "0,1,2|" 必须是 3 项
    char save[CFG64_STR_MAX];
    s_cpy(save, g_set_cache, (int)sizeof(save));
    const int n_save = g_n, r_save = g_rec_n;
    DeskItem items_save[DESKOPS_MAX_ITEMS];
    for (int i = 0; i < g_n; i++) items_save[i] = g_items[i];
    int rec_save[DESKOPS_RECYCLE_MAX];
    for (int i = 0; i < g_rec_n; i++) rec_save[i] = g_recycle[i];

    apply_set("0,1,2|");
    if (g_n != 3 || g_recycle[0] != 0 || g_rec_n != 0) fails |= 4;
    apply_set("0,1|2");
    if (g_n != 2 || g_rec_n != 1 || g_recycle[0] != 2) fails |= 8;
    apply_set("");
    if (g_n != 0 || g_rec_n != 0) fails |= 16;
    // 恢复现场
    g_n = n_save; g_rec_n = r_save;
    for (int i = 0; i < n_save; i++) g_items[i] = items_save[i];
    for (int i = 0; i < r_save; i++) g_recycle[i] = rec_save[i];
    s_cpy(g_set_cache, save, (int)sizeof(g_set_cache));

    dbg64_str("[DESK64] selftest ");
    dbg64_str(fails == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fails);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_n);
    dbg64_nl();
    return fails;
}
