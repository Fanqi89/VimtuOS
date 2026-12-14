// explorer64.cpp - 文件资源管理器 / "此电脑"（Win10 风格的 UI 与交互）
//
// 分工（见 kernel/explorer64.h 的说明）：gui64.cpp 只做外壳钩子（app_mypc_open64 转调本文件），
// 窗口回调、导航状态机、绘制、命中测试全在这里。
//
// 实现要点（都写在这，方便后来人改）：
//   1) **一个窗口里导航**：mode 0 = 此电脑（驱动器卡片），mode 1 = 目录浏览；历史栈 16 条。
//   2) 绘制全部用简单几何图形（无位图资源）：文件夹 = 琥珀色带标签的方块、VAP64 = 蓝色方块 +
//      白色三角、ELF64 = 绿色方块 + 白色 ">_"、文本 = 白纸 + 灰线、二进制/未知 = 灰纸 + 点。
//   3) 打点集中在 exp_log_* 里，全部走 dbg64_line_begin64()/dbg64_line_end64() 行锁。
//   4) 双击（同一条目上两次按下，间隔 <= 500ms）= 进入/运行/预览；单击 = 选中。
//      ★ 批次 L：间隔按**鼠标包到达时刻**算（input.h mouse_press_tick64），不是 GUI 回调时刻 ——
//      渲染/调度延迟不再把双击判成两次单击。鼠标滚轮在内核里没有（kernel/input.h 的 PS/2 鼠标只报 3 字节包），
//      所以滚动用：上下方向键（NAV_UP/DOWN，0xFD/0xFE）+ 点击内容区右侧的滚动条（上/下半页）+ 翻页按钮语义。
//   5) 所有下标/坐标先钳制再用：滚动、选中、命中测试都有界，越界一律不写不画。
//
// ★ 自动验收（tests/explorer64_test.py）依赖的**几何常量**（改这里必须同步改脚本）：
//     窗口: x=120 y=60 w=660 h=470  ->  客户区原点 (121,85)，客户区 658x444
//     工具栏 26px（文件[8..72] 计算机[76..140] 查看[144..208]）、地址栏 28px
//     （后退[6..32] 前进[34..60] 上级[62..88]、面包屑 x>=96）
//     导航窗格 150px；内容区 x=151..657、y=54..421；状态栏 22px
//     此电脑卡片: x=161 宽 487，第 i 张卡片顶部 y = 84 + i*88（高 78 + 间距 10）
//               容量条: x=card_x+52 y=card_y+34 宽 300 高 12
//     详细信息: 表头 y=58 高 20；行 y=78 起，行高 20；列分隔线 x=内容区+206/+362/+488
#include "explorer64.h"
#include "gui64.h"
#include "fb.h"
#include "font.h"
#include "input.h"
#include "debug64.h"
#include "x86_64.h"
#include "vfs64.h"     // 常量/名字上限（VimtuFS2 的具体实现由 fs64 分派层调用）
#include "fs64.h"      // ★ 批次 K：统一文件系统接口（VimtuFS2 读写 / FAT32 只读）
#include "drive64.h"
#include "app64.h"
#include "config64.h"  // ★ P5：ui.explorer.show_system（系统分区默认隐藏 + 开关）
#include "theme64.h"   // ★ P5：文件管理器地址栏的文本指针命中区用 Token 高度
#include "elf64.h"
#include "gfx64.h"      // ★ P8：选择应用打开对话框的圆角/半透明/双层阴影（Token 图形原语）
#include "startmenu64.h"  // ★ v0.9.25：p2ui_text_w64（预览按 UI 字体实测列宽换行）
#include "session64.h"  // ★ P8：应用清单（外壳按 APP_ID_* 登记的那一份 = 开始菜单/设置同一来源）
#include "proc64.h"     // ★ v0.10.5：文件关联路由要**后台拉起** ring3 程序（proc64_start_elf64_argv64）
#include "desktopops64.h"   // ★ v0.11.1：拖到桌面的落点（desktopops64_add_file64）
#include "icons64.h"   // ★ v0.11.4：地址栏三按钮换成图标包里的 chevron 真图标（回落像素三角）
#include "trash64.h"   // ★ v0.11.6：删除 = 移入 /Recycle（回收站）；恢复 / 永久删除 / 清空都在这一层
#include "notepad64.h"  // ★ v0.14.0：文本 = 内核记事本（可编辑 + Ctrl+S）；预览仍是回退路径

// ==================== 几何常量（与脚本共享，勿乱改）====================
#define EXP_WIN_X 120
#define EXP_WIN_Y 60
#define EXP_WIN_W 660
#define EXP_WIN_H 470

#define EXP_TOOLBAR_H 26
#define EXP_ADDR_H    28
#define EXP_NAV_W     150
#define EXP_STATUS_H  22

#define EXP_CONTENT_X (EXP_NAV_W + 1)                      // 151
#define EXP_CONTENT_Y (EXP_TOOLBAR_H + EXP_ADDR_H)         // 54
// ★ 修复（① 布局写死）：内容区宽高**不再**是编译期常量，而是随当前窗口客户区算（见
//   exp_content_w64/exp_content_h64）。下面两个 _DEF 只是"没有窗口可用"时的兜底（= 660x470 的旧值）：
//   旧值 EXP_CONTENT_W = EXP_WIN_W-2-EXP_CONTENT_X = 507，EXP_CONTENT_H = 444-54-22 = 368。
#define EXP_CONTENT_W_DEF 507                              // (660-2-151) 兜底
#define EXP_CONTENT_H_DEF 368                              // (444-54-22) 兜底

#define EXP_CARD_TOP   (EXP_CONTENT_Y + 30)                // 84
#define EXP_CARD_X     (EXP_CONTENT_X + 10)                // 161
#define EXP_CARD_W_DEF (EXP_CONTENT_W_DEF - 20)            // 487（兜底；运行时用 exp_card_w64()）
#define EXP_CARD_H     78
#define EXP_CARD_GAP   10
#define EXP_BAR_W      300
#define EXP_BAR_H      12

#define EXP_DET_HEAD_Y (EXP_CONTENT_Y + 4)                 // 58
#define EXP_DET_HEAD_H 20
#define EXP_DET_ROW_Y  (EXP_CONTENT_Y + 24)                // 78
#define EXP_DET_ROW_H  20
#define EXP_COL_NAME_X 6
#define EXP_COL_NAME_W 200
#define EXP_COL_DATE_X 212
#define EXP_COL_DATE_W 150
#define EXP_COL_TYPE_X 368
#define EXP_COL_TYPE_W 120
#define EXP_COL_SIZE_X 494
#define EXP_COL_SIZE_W 160

#define EXP_ICON_CELL_W 96
#define EXP_ICON_CELL_H 74
#define EXP_ICON_SIZE   32

#define EXP_TB_BTN_W 64                                    // 工具栏按钮固定宽（脚本按固定坐标定位）
#define EXP_NAV_TOP   30                                   // 导航窗格首项 y
#define EXP_NAV_ROW_H 22

#define EXP_MAX_ITEMS 64       // 单页缓存的条目数（更多条目靠翻页，扫描计数仍然完整）
#define EXP_NAV_DEPTH 16       // 路径段上限（与 VFS64_PATH_DEPTH_MAX 对齐）
#define EXP_HIST_MAX  16       // 历史栈深度
#define EXP_CLICK_MS  500      // 双击判定窗口（与外壳桌面图标一致）

// ==================== 配色 ====================
#define C_EXP_BG        rgb(240, 240, 240)     // 客户区底色
#define C_EXP_TOOLBAR   rgb(247, 247, 247)
#define C_EXP_ADDR      rgb(255, 255, 255)
#define C_EXP_NAV       rgb(250, 250, 250)
#define C_EXP_LINE      rgb(190, 190, 190)
#define C_EXP_TEXT      rgb(32, 32, 32)
#define C_EXP_DIM       rgb(120, 120, 120)
#define C_EXP_BTN_HOV   rgb(224, 232, 244)
#define C_EXP_BTN_PRESS rgb(196, 214, 240)
#define C_EXP_NAV_SEL   rgb(204, 232, 255)
#define C_EXP_SEL       rgb(204, 232, 255)     // 列表选中（浅蓝，与容量条深蓝区分）
#define C_EXP_CARD      rgb(255, 255, 255)
#define C_EXP_BAR_BG    rgb(224, 224, 224)
#define C_EXP_BAR_FILL  rgb(0, 120, 215)       // 容量条已用部分（自动验收按这个颜色判定）
#define C_EXP_HEAD      rgb(240, 240, 240)
#define C_EXP_SEP       rgb(200, 200, 200)
#define C_EXP_STATUS    rgb(245, 245, 245)
// 文本预览窗口几何（特意放在资源管理器窗口右侧，互不遮挡；脚本按这个位置判像素）
#define PREV_WIN_X 820
#define PREV_WIN_Y 430
#define PREV_WIN_W 440
#define PREV_WIN_H 300
#define C_EXP_MENU      rgb(255, 255, 255)
#define C_EXP_MENU_HOV  rgb(229, 243, 255)
// ★ 批次 J（文件操作）配色
// ★★ v0.11.1：以下三个宏**已废弃**（不再用于任何绘制）。
//   它们正是"资源管理器右键菜单不跟主题"的根源：直角白底 + 灰边 + 硬编码 hover 色。
//   现在统一走 p2ui_popup64 + Theme64Tokens（同桌面右键菜单/开始菜单/停靠栏）。
//   保留定义只为不动别处的历史引用；新代码**禁止**再用它们画菜单。
#define C_EXP_CTX_BG    rgb(255, 255, 255)     // [DEPRECATED] 仅供历史引用
#define C_EXP_CTX_HOV   rgb(229, 243, 255)     // [DEPRECATED] 仅供历史引用
#define C_EXP_CTX_LINE  rgb(130, 130, 130)     // [DEPRECATED] 仅供历史引用
#define C_EXP_DIS       rgb(160, 160, 160)     // 置灰（不可用按钮 / 不可用菜单项）
#define C_EXP_BOX_IN    rgb(214, 232, 248)     // 框选填充（内核没有 alpha 混合 -> 用浅蓝近似"半透明"）
#define C_EXP_BOX_LINE  rgb(0, 120, 215)       // 框选边框
#define C_EXP_EDIT_BG   rgb(255, 255, 255)     // 内联编辑底
#define C_EXP_EDIT_LINE rgb(0, 120, 215)       // 内联编辑边框
#define C_EXP_PROPS_BG  rgb(252, 252, 252)     // 属性面板底
// ★ 批次 J：文件操作按钮（工具栏第 2 组；x=212 起 6 个，宽 56 间距 4 -> 212..556，客户区宽 658）
#define EXP_TB2_X      212
#define EXP_TB2_W      56
#define EXP_TB2_GAP    4
#define EXP_TB2_H      (EXP_TOOLBAR_H - 7)
#define EXP_TB2_N      6
// ★ 批次 J：右键菜单几何（菜单项高 26）
#define EXP_CTX_W      176
#define EXP_CTX_ITEM_H 26
#define EXP_CTX_ITEM_N 6                       // 条目标 6 项：打开/复制/剪切/重命名/删除/属性
// ★★ v0.11.1：空白处 5 项（新增「新建文本文件」）：新建文件夹/新建文本文件/粘贴/刷新/属性
#define EXP_CTX_BLANK_N 5
// ★ 批次 J：剪贴板与复制上限（如实写清：内核内剪贴板、最多 8 个源、递归复制有界）
#define EXP_CLIP_MAX   8
#define EXP_COPY_DEPTH 4                       // 目录递归复制深度上限（含根）
#define EXP_COPY_LIST  16                      // 单层一次最多列的条目
#define EXP_COPY_ITEMS 96                      // 一棵树最多复制的条目总数（超了如实计入 skipped）
#define EXP_BOX_MIN    4                       // 拖动小于 4px 不算框选（与单击区分）

// 工具栏按钮 id（hit 打点用）
enum { IDC_NONE = 0, IDC_FILE, IDC_COMPUTER, IDC_VIEW, IDC_BACK, IDC_FWD, IDC_UP, IDC_CRUMB, IDC_NAV,
       IDC_MKDIR, IDC_COPY, IDC_CUT, IDC_PASTE, IDC_RENAME, IDC_DEL,
       IDC_CTX_BASE = 40 };                 // ★ 右键菜单项 = IDC_CTX_BASE + k（与"文件"菜单的 IDC_FILE+10 不撞）

// 内容条目关联的应用（双击行为）
enum { ASSOC_NONE = 0, ASSOC_DIR, ASSOC_VAP, ASSOC_ELF, ASSOC_TEXT };

// ==================== 状态 ====================
struct ExpNav {
    int  mode;                        // 0 = 此电脑，1 = 目录
    char letter;                      // 盘符（mode 1）
    char path[VFS64_PATH_MAX];        // 目录路径（mode 1）
};

static Window* g_win = nullptr;

// ==================== ★ 修复（① 布局写死）：客户区自适应几何 ====================
// 缺陷：内容区宽高是编译期常量（507x368 = 660x470 窗口的值），工具栏/状态栏按 EXP_WIN_W-2 铺，
//       文件列表的裁剪矩形（exp_draw）也写死成常量 —— 于是拖边框把窗口放大后，多出来的区域
//       只有外壳铺的 client_bg，应用一个像素都不画（"内容不随尺寸变化"）。
// 修法：所有"随客户区变"的量都改成**按当前窗口客户区现算**（无窗口时退回旧常量），
//       网格列数 = 内容宽/格子宽（至少 1）。每次重排打一行 [UI] exp layout 作为验收证据。
static int exp_client_w64(void) {
    const Window* w = g_win;
    const int v = (w && w->client_w > 0) ? w->client_w : (EXP_WIN_W - 2);
    return v > 0 ? v : 1;
}
static int exp_client_h64(void) {
    const Window* w = g_win;
    const int v = (w && w->client_h > 0) ? w->client_h : (EXP_WIN_H - 25 - 1);
    return v > 0 ? v : 1;
}
static int exp_content_w64(void) {
    int v = exp_client_w64() - EXP_CONTENT_X;
    if (v < EXP_ICON_CELL_W) v = EXP_ICON_CELL_W;        // 至少一格宽 -> 列数 >= 1
    return v;
}
static int exp_content_h64(void) {
    int v = exp_client_h64() - EXP_CONTENT_Y - EXP_STATUS_H;
    if (v < EXP_DET_ROW_H) v = EXP_DET_ROW_H;            // 至少一行高（导航/状态栏不能被挤掉）
    return v;
}
static int exp_card_w64(void) {                          // 驱动器卡片宽（原来 = EXP_CONTENT_W - 20）
    int v = exp_content_w64() - 20;
    if (v < 60) v = 60;
    return v;
}
static Window* g_prev_win = nullptr;

static int  g_mode = 0;
// ★ v0.11.6：回收站视图标志（= 当前路径就是 /Recycle）。每帧不重算，只在 exp_refresh_dir 里更新一次。
static int  g_trash = 0;
static char g_path[VFS64_PATH_MAX] = "/";
static char g_letter = 'C';
static DriveInfo64 g_cur_drive;
static bool g_cur_drive_ok = false;

static int  g_view = 0;               // 0 = 图标视图，1 = 详细信息
static int  g_sel = -1;               // 选中条目（-1 = 无）
static int  g_scroll = 0;             // 首个可见条目下标
// ★ v0.12.13：滚动条 thumb 拖动（缺陷 #4 的后半）。
//   根因：gui64 只在**捕获期**投递 on_mouse_move（gui64.cpp:3897-3908），而捕获只有条目拖拽才申请
//   （exp_drag_begin -> gui64_capture_mouse64）。于是 thumb 拖拽的每一帧位移都收不到 —— 表现就是
//   "thumb 拖不动"。这里给 thumb 自己申请一次捕获，g_sb_drag_dy 记下"按下点离 thumb 顶的距离"，
//   拖动时按 y 反算 g_scroll，松手（或 tick 兜底发现左键已松）释放捕获。
static int  g_sb_drag = 0;            // 1 = 正在拖 thumb
static int  g_sb_drag_dy = 0;         // 按下点相对 thumb 顶的偏移（保持"抓取点"不跳）
static int  g_items = 0;              // 当前目录条目数（完整计数）
static Fs64Dirent64 g_ents[EXP_MAX_ITEMS];   // ★ 批次 K：统一目录项（VimtuFS2 与 FAT32 都走这一个结构）
static bool g_ro = false;                     // ★ 当前卷是否只读（FAT32）—— 文件操作按钮/菜单的置灰依据
static bool g_usb_rw = false;                 // ★ P8：当前卷是**可写的 U 盘 FAT32 卷**（同名覆盖写唯一入口）

static DriveInfo64 g_drives[DRV64_MAX_ENTRIES];
static int  g_drive_n = 0;

static ExpNav g_hist[EXP_HIST_MAX];
static int  g_hist_n = 0, g_hist_pos = -1;

static int  g_menu_open = 0;          // 文件菜单
static int  g_press_id = IDC_NONE;    // 按下反馈（可见）
static uint32_t g_press_tick = 0;
static int  g_hover_id = IDC_NONE;    // hover 高亮（状态变化时标脏）
static uint32_t g_msg_tick = 0;       // 状态栏提示的过期时间
static char g_msg[72] = {0};
static int  g_last_item = -1;         // 双击判定：上一次按下的条目
static uint32_t g_last_tick = 0;

static char g_prev_name[40] = {0};
// ★ v0.9.25：预览缓冲 1 KiB -> 16 KiB（滚轮要"有东西可滚"；超过 16 KiB 的如实截断，
//   标题行与 [UI] explorer preview bytes= 打点里给的就是**实际读入字节数**，不谎报全文）。
#define PREV_BUF_BYTES 16384
static char g_prev_buf[PREV_BUF_BYTES + 1] = {0};
static int  g_prev_len = 0;
static int  g_prev_off = 0;      // ★ v0.9.25：视口第一行的行号（0 = 文件头）
static int  g_prev_total = 0;    // 总行数（按当前窗口宽度换行后算；每帧重算）
static int  g_prev_vis = 0;      // 可见行数（每帧重算；滚轮用它算上限）

// ==================== ★ 批次 J：文件操作状态（多选 / 剪贴板 / 右键菜单 / 内联编辑 / 属性 / 框选）====================
// 多选：位图（下标 < EXP_MAX_ITEMS）；g_sel 仍然是"焦点条目"（状态栏/回车/双击都看它），向后兼容旧逻辑。
static uint8_t g_selmap[(EXP_MAX_ITEMS + 7) / 8] = {0};
static int  g_sel_n = 0;                   // 选中总数（0 = 无选中）

// 内核内剪贴板（记录 **卷槽 + 完整路径**；op：0 = 空、1 = 复制、2 = 剪切）
struct ExpClipEnt64 { int vol; char path[VFS64_PATH_MAX]; };   // ★ 统一卷号（FAT 源也能复制出来）
static ExpClipEnt64 g_clip[EXP_CLIP_MAX];
static int  g_clip_n = 0;
static int  g_clip_op = 0;

// 右键菜单
static int  g_ctx_open = 0;
static int  g_ctx_blank = 0;               // 1 = 空白处菜单（新建/粘贴/刷新/属性）
static int  g_ctx_x = 0, g_ctx_y = 0;      // 菜单左上角（客户区坐标，已钳在内容区内）
static int  g_ctx_item = -1;               // 右键点中的条目（-1 = 空白）
static int  g_ctx_hover = -1;              // hover 的菜单项下标
static int  g_ctx_n = 0;                    // 本菜单项数

// 内联编辑（重命名 / 新建文件夹）
// ★★ v0.11.1：EXP_EDIT_MKFILE = 新建**文本文件**（0 字节落盘，走 fs64_create64）
enum { EXP_EDIT_NONE = 0, EXP_EDIT_RENAME, EXP_EDIT_MKDIR, EXP_EDIT_MKFILE };
static int  g_edit_mode = EXP_EDIT_NONE;
static int  g_edit_item = -1;              // 重命名：g_ents 下标
static char g_edit_buf[VFS64_NAME_MAX + 1] = {0};
static int  g_edit_len = 0;
// ★ v0.12.13："新建"的默认名**预填且全选**：预填是为了让用户直接回车就能建出来（旧实现默认名是空串，
//   回车必然撞上 name_ok_pure 的 len<=0 拒绝）；全选是为了"一敲字就替换默认名"，
//   所以在 g_edit_selall 置位时收到的第一个字符先清空缓冲（否则会变成 "新建文件夹abc"）。
static int  g_edit_selall = 0;

// 删除确认（两次 Delete / 两次菜单：第一次只提示，10 秒内第二次才真做）
// ★ v0.11.6：g_del_confirm 现在装的是**哪一类**删除被"武装"了（EXP_DEL_KIND_*）——
//   删除进回收站 / 永久删除 / 清空回收站 三件事共用同一个 10 秒窗口，但绝不互相串味。
static int  g_del_confirm = 0;
static uint32_t g_del_confirm_tick = 0;

// 属性面板（内容区里的小窗；Esc/点别处关闭）
static int  g_props_open = 0;
static char g_props_name[48] = {0};
static char g_props_kind[16] = {0};
static char g_props_size[24] = {0};
static char g_props_mtime[32] = {0};
static char g_props_vol[4] = {0};
static char g_props_path[VFS64_PATH_MAX] = {0};

// 框选（空白处按下拖动；由 on_tick 跟踪鼠标，因为窗口 API 没有"移动/释放"回调）
static int  g_box_active = 0;
static int  g_box_x0 = 0, g_box_y0 = 0, g_box_x1 = 0, g_box_y1 = 0;

// ==================== ★ v0.11.1：跨层拖拽（资源管理器 -> 桌面）====================
// 为什么也挂 on_tick：窗口 API 没有"移动/释放"回调（与上面的框选同一个理由），而拖拽必须
//   在**光标离开窗口之后**继续跟（用户要把文件拖到桌面上）。on_tick 每帧都跑，且
//   mouse_get_x/y() 是**屏幕坐标**，所以出了客户区照样跟得住。
// 状态机：arm（按下命中条目）-> active（位移 > EXP_DRAG_MIN）-> drop（左键松开）
//   * 双击仍然优先：exp_click 里判到 dbl 就把 arm 清掉（不会一拖就双击、也不会双击就拖）；
//   * 落点判定：不在任何窗口上 + 不在 Dock/任务栏上 = 桌面空白 -> 通知 desktopops 建快捷方式；
//   * 幽灵：本文件画（draw 走 gfx64，受外壳的脏矩形裁剪），外壳在 render 里调到它。
#define EXP_DRAG_MIN 8          // 位移阈值（px；平方比较）
#define EXP_DRAG_GW  124        // 幽灵底板宽
#define EXP_DRAG_GH  66         // 幽灵底板高（图标 40 + 名字一行 + 边距）
static int  g_drag_arm = -1;        // 按下时命中的条目下标（-1 = 没按在条目上）
static int  g_drag_active = 0;      // 1 = 已越过阈值，真的在拖
static int  g_drag_sx = 0, g_drag_sy = 0;   // 按下点（屏幕坐标）
static int  g_drag_x = 0, g_drag_y = 0;     // 当前指针（屏幕坐标）
static int  g_drag_drop = 0;        // 1 = 当前落点是桌面空白（可以放）
static Fs64Dirent64 g_drag_ent;     // arm 时的条目快照（列表刷新也不会画错图标/画空指针）

// 复制缓冲（**分块**复制用的 64 KiB 主缓冲；单文件上限已经是 8 MiB，不可能再"整文件读进内存"）
// ★ 批次 M：粘贴 = 逐块 fs64_read_range64(源) -> fs64_write_at64(目标)，缓冲区由这里给；
//   复制大文件不再占大内存，而且**不会静默截断**（源变大/读失败都如实计入 skipped 并打点）。
// ★ 批次 M：复制的分块缓冲（64 KiB）；★ P8：往 U 盘写时分块取 32 KiB（跟 fat64 的读回校验缓冲同量级）
#define EXP_COPY_CHUNK 65536u
#define EXP_FAT_WR_CHUNK 32768u
static uint8_t g_copy_buf[EXP_COPY_CHUNK];

// ==================== 小工具（内核里没有 libc）====================
static void e_strcpy(char* dst, const char* src, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; src && src[i] && i < cap - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}
static int e_strlen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static bool e_streq(const char* a, const char* b) {
    while (a && b && *a && *a == *b) { a++; b++; }
    return (a && b) ? (*a == *b) : false;
}
static void e_strcat(char* dst, const char* src, int cap) {
    int n = e_strlen(dst);
    int i = 0;
    for (; src[i] && n < cap - 1; i++) dst[n++] = src[i];
    dst[n] = 0;
}
static int u2s(char* b, uint64_t v) {        // 十进制 -> 字符串，返回写入长度
    char t[24]; int n = 0, k = 0;
    if (v == 0) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n) b[k++] = t[--n];
    b[k] = 0;
    return k;
}
static void text(int x, int y, const char* s, uint32_t fg) {
    font_select(2);                 // simhei 子集：ASCII + 常用汉字（标题栏/应用共用同一面）
    font_draw_text(x, y, s, fg);
}
static int tw(const char* s) { font_select(2); return font_text_width(s); }
static void text_clip(int x, int y, const char* s, uint32_t fg, int maxw) {
    char b[64];
    int i = 0;
    for (; s && s[i] && i < 63; i++) b[i] = s[i];
    b[i] = 0;
    while (i > 0 && tw(b) > maxw) b[--i] = 0;       // 简单截断（够用：名字上限 31B）
    if (b[0]) text(x, y, b, fg);
}

// ---- ★ 批次 J 纯函数（自检直接调；不碰盘、不改状态）----
// ★ v0.12.13：名字合法性 —— 与 kernel/vfs64.cpp 的 name_valid **同口径**（UTF-8；空格仍拒）。
//   根因：旧实现只收可打印 ASCII 0x21..0x7E，而默认名 `新建文件夹` 是 UTF-8 多字节（每字节
//   >= 0x80）→ 在**界面这一关就先被拒**（连盘都碰不到），用户只看到"名字不合法"。
//   现在两边都放宽到"合法 UTF-8 序列"，但**空格 0x20 仍然拒**（既有契约：名字里带空格
//   在内核无引号/转义层的 argv 路径上会碎成两个参数，tests/fileops64_test.py 阶段 14 明确断言它必须被拒）。
//   于是英文默认名用 NewFolder（无空格）而不是"New folder"。仍拒 '/'、控制字符 0x00..0x1F、
//   0x7F 与 "."/".."，长度上限不变（VFS64_NAME_MAX 字节）。
static bool name_ok_pure(const char* s, int len) {
    if (!s || len <= 0 || len > (int)VFS64_NAME_MAX) return false;
    if (len == 1 && s[0] == '.') return false;
    if (len == 2 && s[0] == '.' && s[1] == '.') return false;
    int i = 0;
    while (i < len) {
        const unsigned char ch = (unsigned char)s[i];
        if (ch < 0x80u) {                       // 单字节 ASCII
            if (ch < 0x21u || ch == 0x7Fu || ch == '/') return false;   // 空格(0x20)/控制/DEL/分隔符：拒
            i++;
            continue;
        }
        int need = 0;
        if (ch >= 0xC2u && ch <= 0xDFu) need = 1;
        else if (ch >= 0xE0u && ch <= 0xEFu) need = 2;
        else if (ch >= 0xF0u && ch <= 0xF4u) need = 3;
        else return false;                                              // 孤立续字节 / 超长首字节
        if (i + need >= len) return false;                              // 序列被截断（半个汉字）
        for (int k = 1; k <= need; k++) {
            const unsigned char cc = (unsigned char)s[i + k];
            if (cc < 0x80u || cc > 0xBFu) return false;                 // 续字节必须 0x80..0xBF
        }
        i += need + 1;
    }
    if (s[0] == ' ' || s[len - 1] == ' ') return false;                  // 首尾空格：拒
    return true;
}
// 重名策略（**本批选定并写清**）：粘贴 / 新建文件夹撞名时**自动追加 "(2)"、"(3)"…**（最多到 (32)）。
// ★ v0.12.13：为什么仍然**不带**空格（与 Windows 的 "readme (2).txt" 不同）：现在空格在 VFS 侧已经合法
//   （name_valid 允许内部空格），但去掉空格是**既有验收的既定口径**（不改格式以免把已绿的断言改红），
//   而且 "readme(2).txt" 在任何输入法/字体下都不会因为空格宽窄而跳位；插在扩展名之前，基名太长就截断基名，
//   保证总长 <= 31 B。
// 重命名（F2）**不自动改名**：用户明确输入的名字撞名一律拒绝（打点 rc=1）。
static void suffix_name_pure(const char* name, int n, char* out, int cap) {
    if (!name || !out || cap <= 0) return;
    int len = 0;
    while (name[len]) len++;
    int dot = -1;
    for (int i = len - 1; i > 0; i--) if (name[i] == '.') { dot = i; break; }
    const int ext_len = (dot >= 0) ? (len - dot) : 0;
    char tail[8];
    int tl = 0;
    tail[tl++] = '(';
    if (n >= 10) tail[tl++] = (char)('0' + (n / 10));
    tail[tl++] = (char)('0' + (n % 10));
    tail[tl++] = ')';
    tail[tl] = 0;
    const int room = (int)VFS64_NAME_MAX - tl - ext_len;      // 基名可用字节数
    int k = 0;
    const int base_len = (dot >= 0) ? dot : len;
    for (int i = 0; i < base_len && k < room && k < cap - 1; i++) out[k++] = name[i];
    for (int i = 0; i < tl && k < cap - 1; i++) out[k++] = tail[i];
    if (ext_len > 0) for (int i = dot; i < len && k < cap - 1; i++) out[k++] = name[i];
    out[k] = 0;
}
// 路径的最后一段（"a/b/c.txt" -> "c.txt"；"/" -> ""）
static void path_last_seg_pure(const char* path, char* out, int cap) {
    if (cap > 0) out[0] = 0;
    if (!path) return;
    int len = e_strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    int start = 0;
    for (int i = 0; i < len; i++) if (path[i] == '/') start = i + 1;
    int k = 0;
    for (int i = start; i < len && k < cap - 1; i++) out[k++] = path[i];
    if (cap > 0) out[k] = 0;
}
// a 是否是 b 的**祖先目录**（"a" 与 "a/b" -> true；"a" 与 "ab" -> false）。
// 复制目录时用它拒绝"把目录复制进自己的子树"（否则递归会自己喂自己，永远停不下来）。
static bool path_is_ancestor_pure(const char* a, const char* b) {
    if (!a || !b) return false;
    int n = e_strlen(a);
    while (n > 1 && a[n - 1] == '/') n--;
    if (n == 1 && a[0] == '/') return b[0] == '/' && b[1] != 0;
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return false;
    return b[n] == '/';
}

// ---- 人读单位换算（KB -> GB/MB，保留一位小数；自动验收断言换算正确）----
static void fmt_kb64(uint64_t kb, char* out, int cap) {
    // 先按整数运算做"一位小数"：x10 = round(v * 10)
    if (kb >= 1024ull * 1024ull) {
        const uint64_t v10 = (kb * 10ull + (1024ull * 1024ull) / 2) / (1024ull * 1024ull);
        char t[24]; int n = u2s(t, v10 / 10);
        char b[40]; int k = 0;
        for (int i = 0; i < n && k < 30; i++) b[k++] = t[i];
        b[k++] = '.'; b[k++] = (char)('0' + (int)(v10 % 10)); b[k] = 0;
        e_strcpy(out, b, cap); e_strcat(out, " GB", cap);
    } else if (kb >= 1024ull) {
        const uint64_t v10 = (kb * 10ull + 512ull) / 1024ull;
        char t[24]; int n = u2s(t, v10 / 10);
        char b[40]; int k = 0;
        for (int i = 0; i < n && k < 30; i++) b[k++] = t[i];
        b[k++] = '.'; b[k++] = (char)('0' + (int)(v10 % 10)); b[k] = 0;
        e_strcpy(out, b, cap); e_strcat(out, " MB", cap);
    } else {
        char t[24]; u2s(t, kb);
        e_strcpy(out, t, cap); e_strcat(out, " KB", cap);
    }
}
// 字节 -> "N B" / "N.N KB" / "N.N MB"
static void fmt_bytes64(uint64_t b, char* out, int cap) {
    if (b >= 1024ull * 1024ull) {
        const uint64_t v10 = (b * 10ull + (1024ull * 1024ull) / 2) / (1024ull * 1024ull);
        char t[24]; int n = u2s(t, v10 / 10);
        char x[40]; int k = 0;
        for (int i = 0; i < n && k < 30; i++) x[k++] = t[i];
        x[k++] = '.'; x[k++] = (char)('0' + (int)(v10 % 10)); x[k] = 0;
        e_strcpy(out, x, cap); e_strcat(out, " MB", cap);
    } else if (b >= 1024ull) {
        const uint64_t v10 = (b * 10ull + 512ull) / 1024ull;
        char t[24]; int n = u2s(t, v10 / 10);
        char x[40]; int k = 0;
        for (int i = 0; i < n && k < 30; i++) x[k++] = t[i];
        x[k++] = '.'; x[k++] = (char)('0' + (int)(v10 % 10)); x[k] = 0;
        e_strcpy(out, x, cap); e_strcat(out, " KB", cap);
    } else {
        char t[24]; u2s(t, b);
        e_strcpy(out, t, cap); e_strcat(out, " B", cap);
    }
}

// ★ 批次 M：导出给终端 bigtest（见 explorer64.h）—— 就是上面 fmt_bytes64 的本体，UI 各处用的同一份
void explorer64_fmt_bytes64(uint64_t bytes, char* out, int cap) { fmt_bytes64(bytes, out, cap); }

// "YYYY-MM-DD HH:MM"（mtime = 0 时给空串：v2 卷/未知）
static void fmt_mtime64(uint32_t packed, char* out, int cap) {
    if (packed == 0) { if (cap > 0) out[0] = 0; return; }
    char ymd[16], hms[16];
    vfs64_time_str64(packed, ymd, (int)sizeof(ymd), hms, (int)sizeof(hms));
    e_strcpy(out, ymd, cap);
    e_strcat(out, " ", cap);
    char hm[8];
    int i = 0;
    for (; i < 5 && hms[i]; i++) hm[i] = hms[i];
    hm[i] = 0;
    e_strcat(out, hm, cap);
}

// ---- 纯函数：滚动钳制 / 父路径 / 段数（自检直接调）----
static int clamp_scroll_pure(int scroll, int items, int per_page) {
    if (items <= 0) return 0;
    if (per_page <= 0) return 0;
    if (items <= per_page) return 0;
    const int maxs = items - per_page;
    if (scroll < 0) return 0;
    if (scroll > maxs) return maxs;
    return scroll;
}
// "/apps/demo" -> "/apps"；"/apps" -> "/"；"/" -> ""（"" 表示"上级 = 此电脑"）
static void path_parent_pure(const char* path, char* out, int cap) {
    out[0] = 0;
    if (!path || !path[0] || (path[0] == '/' && path[1] == 0)) return;
    int n = e_strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    while (n > 1 && path[n - 1] != '/') n--;
    if (n <= 1) { out[0] = '/'; out[1] = 0; return; }
    int i = 0;
    for (; i < n - 1 && i < cap - 1; i++) out[i] = path[i];
    out[i] = 0;
}
static int path_seg_count(const char* path) {
    if (!path) return 0;
    int n = 0, segs = 0, in_seg = 0;
    for (; path[n]; n++) {
        if (path[n] == '/') { in_seg = 0; }
        else if (!in_seg) { in_seg = 1; segs++; }
    }
    return segs;
}
// 取路径的第 k 段（1..segs）写进 out
static void path_seg(const char* path, int k, char* out, int cap) {
    int n = 0, seg = 0, p = 0;
    out[0] = 0;
    if (!path) return;
    while (path[n]) {
        if (path[n] == '/') { n++; continue; }
        seg++;
        p = 0;
        while (path[n] && path[n] != '/') { if (p < cap - 1) out[p++] = path[n]; n++; }
        out[p] = 0;
        if (seg == k) return;
    }
    out[0] = 0;
}
// 历史栈（纯函数，自检可用局部数组驱动）
static void hist_push_pure(ExpNav* h, int* n, int* pos, const ExpNav* rec, int cap) {
    if (*pos + 1 < *n) *n = *pos + 1;              // 截断"前进"分支
    if (*n >= cap) {                               // 满了：丢最旧的一条
        for (int i = 1; i < cap; i++) h[i - 1] = h[i];
        *n = cap - 1;
    }
    h[*n] = *rec;
    (*n)++;
    *pos = *n - 1;
}

// ==================== 打点 ====================
static void exp_log_thispc(int drives, int browsable) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer thispc drives=");
    dbg64_dec((uint64_t)drives);
    dbg64_str(" browsable=");
    dbg64_dec((uint64_t)browsable);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_card(int idx, const DriveInfo64* d) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer card idx=");
    dbg64_dec((uint64_t)idx);
    dbg64_str(" letter=");
    if (d->letter) { char l[3]; l[0] = d->letter; l[1] = ':'; l[2] = 0; dbg64_str(l); }
    else dbg64_str("-");
    dbg64_str(" kind=");
    dbg64_str(d->browsable ? "browsable" : "skip");
    dbg64_str(" name=");
    dbg64_str(d->name);
    if (!d->browsable) {
        dbg64_str(" reason=");
        dbg64_str(d->skip == DRV64_SKIP_ESP ? "esp" : "no-fs");
    }
    dbg64_nl();
    dbg64_line_end64();
    if (d->browsable) {
        dbg64_line_begin64();
        dbg64_str("[UI] explorer drive letter=");
        char l[3]; l[0] = d->letter ? d->letter : '?'; l[1] = ':'; l[2] = 0;
        dbg64_str(l);
        dbg64_str(" fs=");
        dbg64_str(d->fs);
        dbg64_str(" total_kb=");
        dbg64_dec(d->total_kb);
        dbg64_str(" free_kb=");
        dbg64_dec(d->free_kb);
        if (d->readonly) dbg64_str(" ro=1");              // ★ 批次 K：FAT32 只读卷
        dbg64_nl();
        dbg64_line_end64();
    } else {
        dbg64_line_begin64();
        dbg64_str("[UI] explorer notbrowsable name=");
        dbg64_str(d->name);
        dbg64_str(" fs=");
        dbg64_str(d->fs);
        dbg64_str(" reason=");
        dbg64_str(d->skip == DRV64_SKIP_ESP ? "esp" : "no-fs");
        dbg64_nl();
        dbg64_line_end64();
    }
}
static void exp_log_nav() {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer nav path=");
    dbg64_str(g_mode == 0 ? "/" : g_path);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_items);
    dbg64_str(" view=");
    dbg64_str(g_view ? "details" : "icons");
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_view() {
    dbg64_line_begin64();
    dbg64_str(g_view ? "[UI] explorer view=details rows=" : "[UI] explorer view=icons rows=");
    dbg64_dec((uint64_t)g_items);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_click(int cx, int cy, int sx, int sy, const char* hit) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer click x=");
    dbg64_dec((uint64_t)cx);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)cy);
    dbg64_str(" sx=");
    dbg64_dec((uint64_t)sx);
    dbg64_str(" sy=");
    dbg64_dec((uint64_t)sy);
    dbg64_str(" hit=");
    dbg64_str(hit);
    dbg64_nl();
    dbg64_line_end64();
}

// ★ 批次 L：双击成立打点（自动验收 grep）：gap = 两次按下**包到达**的间隔（tick，250Hz -> 500ms 窗口 = 125）。
//   为什么要打这一行：双击窗口以前按"GUI 回调时刻"算，宿主负载高时回调被拖到相隔 >500ms，
//   明明设备侧两次按下只隔 200ms 却被判成两次单击。改按到达时刻之后，这行就是判定依据的证据。
static void exp_log_dbl(const char* src, int idx, int32_t gap) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer dbl src=");
    dbg64_str(src ? src : "?");
    dbg64_str(" idx=");
    dbg64_dec((uint64_t)(idx < 0 ? 0 : idx));
    dbg64_str(" gap=");
    dbg64_dec((uint64_t)(gap < 0 ? 0 : gap));
    dbg64_nl();
    dbg64_line_end64();
}

// 状态栏提示（到期后自动消失 -> 打点 + 标脏）
static void exp_msg(const char* s) {
    e_strcpy(g_msg, s, (int)sizeof(g_msg));
    g_msg_tick = ticks64() + ms_to_ticks64(4000);
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

// ★ 批次 K：在只读卷（FAT32）上尝试了写类操作 —— 统一打点（自动验收 grep），并给用户一句明确提示。
// 上层（按钮/菜单）会先置灰；这里覆盖键盘快捷键/右键菜单等仍能触发到的路径，绝不静默。
// ★ P8：reason != null 时追加 why=<原因>（U 盘上"新建文件没做"这类如实说明就走这条路）。
static void exp_roact_reason(const char* op, const char* reason) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer roact op=");
    dbg64_str(op ? op : "?");
    if (g_letter) {
        char lb[3]; lb[0] = g_letter; lb[1] = ':'; lb[2] = 0;
        dbg64_str(" letter=");
        dbg64_str(lb);
    }
    dbg64_str(" fs=FAT32 ro=1 (read-only volume: not allowed)");
    if (reason) {
        dbg64_str(" why=");
        dbg64_str(reason);
    }
    dbg64_nl();
    dbg64_line_end64();
    exp_msg(reason ? gui64_tr("Not supported on this volume yet", "该卷上这个操作还没做")
                   : gui64_tr("Read-only volume (FAT32)", "只读卷（FAT32）"));
}
static void exp_roact(const char* op) { exp_roact_reason(op, nullptr); }


// ==================== ★ 批次 J：文件操作打点（格式见 explorer64.h；行锁）====================
static void exp_log_ctxmenu(int items, int blank) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer ctxmenu items=");
    dbg64_dec((uint64_t)items);
    dbg64_str(" at=");
    dbg64_str(blank ? "blank" : "sel");
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_clip(const char* op, int n) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer clip op=");
    dbg64_str(op);
    dbg64_str(" n=");
    dbg64_dec((uint64_t)n);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_paste(int okn, const char* dst, int skipped) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer paste ok n=");
    dbg64_dec((uint64_t)okn);
    dbg64_str(" dst=");
    dbg64_str(dst ? dst : "/");
    dbg64_str(" skipped=");
    dbg64_dec((uint64_t)skipped);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_rename(const char* oldn, const char* newn, int rc) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer rename old=");
    dbg64_str(oldn ? oldn : "?");
    dbg64_str(" new=");
    dbg64_str(newn ? newn : "?");
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(uint32_t)rc);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_delete(const char* p, const char* kind, int rc, const char* why) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer delete path=");
    dbg64_str(p ? p : "?");
    dbg64_str(" kind=");
    dbg64_str(kind);
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(uint32_t)rc);
    if (why && why[0]) { dbg64_str(" reason="); dbg64_str(why); }
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_mkdir(const char* p, int rc) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer mkdir path=");
    dbg64_str(p ? p : "?");
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(uint32_t)rc);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_sel(int n, const char* mode) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer sel n=");
    dbg64_dec((uint64_t)n);
    dbg64_str(" mode=");
    dbg64_str(mode);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_log_props(const char* name, const char* kind, uint32_t size,
                          const char* mtime, char vol) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer props name=");
    dbg64_str(name ? name : "?");
    dbg64_str(" kind=");
    dbg64_str(kind ? kind : "?");
    dbg64_str(" size=");
    dbg64_dec(size);
    dbg64_str(" mtime=");
    dbg64_str((mtime && mtime[0]) ? mtime : "-");
    dbg64_str(" vol=");
    char v[3];
    v[0] = vol ? vol : '?';
    v[1] = ':';
    v[2] = 0;
    dbg64_str(v);
    dbg64_nl();
    dbg64_line_end64();
}
// ==================== 驱动器扫描 / 此电脑页 ====================
static int  g_boot_disk = -1;          // 系统盘所在的驱动器号（每次扫描重算）
static int  g_hidden_n = 0;            // 本次扫描被隐藏的系统分区条目数

static void exp_log_hidden(const DriveInfo64* d, int idx) {
    dbg64_line_begin64();
    dbg64_str("[EXPL64] hidden idx=");
    dbg64_dec((uint64_t)idx);
    dbg64_str(" disk=");
    dbg64_dec((uint64_t)d->disk);
    dbg64_str(" part=");
    dbg64_dec((uint64_t)d->part);
    dbg64_str(" name=");
    dbg64_str(d->name);
    dbg64_str(" reason=system-partition (ui.explorer.show_system=0)");
    dbg64_nl();
    dbg64_line_end64();
}

// ★ P5（需求原文："文件资源管理器只能显示可见分区，系统分区默认是隐藏状态的"）
// 实现与取舍：
//   * **非引导盘**上的系统分区（MBR 0xEF / EFI 系统分区 = drive64 的 skip=esp 条目）默认**不列出**；
//     config64 键 `ui.explorer.show_system` = 1 时全部列出（终端 `cfg set ui.explorer.show_system 1`
//     或 设置 → 个性化 的开关都会立刻重扫并打点）。
//   * 引导盘（系统盘 C: 所在的那块盘）上的条目保持既有界面不动 —— 既有 explorer64_test 明确断言
//     "C: 是卡片列表里的可浏览项"、"EFI 系统分区条目带 reason=esp 且画在卡片上"；把引导盘的
//     系统分区也藏起来会直接打断那条既有验收，所以本轮只对**非引导盘**生效（报告里如实说明）。
static void exp_scan_drives() {
    const int show_sys = cfg64_explorer_show_system64();
    g_drive_n = drive64_scan64();
    if (g_drive_n < 0) g_drive_n = 0;
    if (g_drive_n > (int)DRV64_MAX_ENTRIES) g_drive_n = (int)DRV64_MAX_ENTRIES;
    // 先找系统盘（drive64 只把"挂成系统卷"的那条标 system=true）
    g_boot_disk = -1;
    for (int i = 0; i < g_drive_n; i++) {
        DriveInfo64 d;
        if (drive64_info64(i, &d) != 0 || !d.present) continue;
        if (d.system) { g_boot_disk = d.disk; break; }
    }
    int browsable = 0, got = 0, hidden = 0;
    for (int i = 0; i < g_drive_n; i++) {
        DriveInfo64 d;
        if (drive64_info64(i, &d) != 0 || !d.present) continue;
        const bool sys_part = (d.skip == DRV64_SKIP_ESP);
        const bool other_disk = (g_boot_disk >= 0) ? (d.disk != g_boot_disk) : true;
        if (sys_part && other_disk && !show_sys) {       // 隐藏：系统分区（非引导盘）+ 开关关闭
            exp_log_hidden(&d, i);
            hidden++;
            continue;
        }
        g_drives[got++] = d;
        if (d.browsable) browsable++;
        exp_log_card(got - 1, &d);
    }
    g_drive_n = got;
    g_hidden_n = hidden;
    exp_log_thispc(g_drive_n, browsable);
    dbg64_line_begin64();
    dbg64_str("[EXPL64] visible partitions only list=");
    dbg64_dec((uint64_t)g_drive_n);
    dbg64_str(" hidden=");
    dbg64_dec((uint64_t)hidden);
    dbg64_str(" show_system=");
    dbg64_dec((uint64_t)show_sys);
    dbg64_str(" boot_disk=");
    if (g_boot_disk < 0) dbg64_str("-"); else dbg64_dec((uint64_t)g_boot_disk);
    dbg64_nl();
    dbg64_line_end64();
}

int  explorer64_show_system64() { return cfg64_explorer_show_system64(); }
void explorer64_set_show_system64(int on, const char* why) {
    cfg64_set_explorer_show_system64(on ? 1 : 0);
    dbg64_line_begin64();
    dbg64_str("[EXPL64] show_system=");
    dbg64_dec(on ? 1 : 0);
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_str(" persisted=1 (0 = visible partitions only)");
    dbg64_nl();
    dbg64_line_end64();
    exp_scan_drives();                 // 立刻重扫：隐藏项随之变化
    if (g_win) gui64_invalidate_window(g_win);
}
static void exp_enter_thispc();            // 前向声明（热插拔：盘被拔掉后退回此电脑）
static void exp_refresh_dir();             // 前向声明（热插拔：卷还在时自动重列目录）
// ★ P8：把"当前卷可写"标记同步成 drive64 的实时值（真源 = fat64 的卷级开关，只有 U 盘为真）
static void exp_refresh_writable_flags() {
    g_usb_rw = false;
    const char cur = drive64_current_letter64();
    const int di = cur ? drive64_by_letter64(cur) : -1;
    if (di < 0) return;
    DriveInfo64 d;
    if (drive64_info64(di, &d) != 0) return;
    g_usb_rw = (d.usb_rw != 0);
}
void explorer64_rescan64(const char* why) {
    dbg64_line_begin64();
    dbg64_str("[EXPL64] rescan why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
    exp_scan_drives();
    // ★ P8（热插拔）：正在浏览的盘**被拔掉**了（盘符已不在新表里 / 不再可浏览）——退回"此电脑"并
    //   给一句明确提示。绝不继续拿着已消失的卷读目录（那样只会一路报错），更不许崩。
    if (g_mode == 1 && g_letter) {
        const int di = drive64_by_letter64(g_letter);
        DriveInfo64 d;
        const bool alive = (di >= 0) && (drive64_info64(di, &d) == 0) && d.browsable;
        if (!alive) {
            char lb[3]; lb[0] = g_letter; lb[1] = ':'; lb[2] = 0;
            dbg64_line_begin64();
            dbg64_str("[EXPL64] browsed drive gone letter=");
            dbg64_str(lb);
            dbg64_str(" -> back to This PC (drive detached)");
            dbg64_nl();
            dbg64_line_end64();
            exp_enter_thispc();
            exp_msg(gui64_tr("The drive was removed", "该驱动器已被拔出"));
            return;
        }
        exp_refresh_dir();                     // 卷还在：内容重列一次（插入/拔出后自动刷新）
    }
}

// 目录内容刷新（游标分页扫描：完整计数 + 只缓存前 EXP_MAX_ITEMS 条）
// ★ 多卷：先保证"当前卷"与界面盘符一致 —— 别的组件（终端 `vol C:|D:` 等）也可能切卷，
// 目录内容必须来自界面上写着的那块盘（而不是"碰巧当前挂着的那块"）。失败就如实打点并原样列出。
static void exp_sync_volume() {
    if (g_mode != 1 || !g_letter) return;
    const char cur = drive64_current_letter64();
    if (cur == g_letter) return;
    if (drive64_activate_letter64(g_letter) == 0) {
        dbg64_line_begin64();
        dbg64_str("[UI] explorer volume sync letter=");
        char lb[3]; lb[0] = g_letter; lb[1] = ':'; lb[2] = 0;
        dbg64_str(lb);
        dbg64_str(" from=");
        if (cur) { char cb[3]; cb[0] = cur; cb[1] = ':'; cb[2] = 0; dbg64_str(cb); } else dbg64_str("-");
        dbg64_nl();
        dbg64_line_end64();
    } else {
        dbg64_line_begin64();
        dbg64_str("[UI] explorer volume sync FAILED letter=");
        char lb[3]; lb[0] = g_letter; lb[1] = ':'; lb[2] = 0;
        dbg64_str(lb);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ==================== ★ 批次 J：多选（位图 + 焦点条目）====================
// 设计取舍：g_sel（焦点）保持原样（状态栏/回车/双击都看它），多选信息另存一份位图 ——
// 这样旧逻辑（单选手势、导航后 -1）一行都不用重写，而框选/Ctrl+A 只要把位图填满。
static bool sel_has(int i) {
    if (i < 0 || i >= EXP_MAX_ITEMS) return false;
    return (g_selmap[i >> 3] & (uint8_t)(1u << (i & 7))) != 0;
}
static void sel_mark(int i, bool on) {
    if (i < 0 || i >= EXP_MAX_ITEMS) return;
    const uint8_t mask = (uint8_t)(1u << (i & 7));
    if (on) g_selmap[i >> 3] |= mask;
    else    g_selmap[i >> 3] = (uint8_t)(g_selmap[i >> 3] & (uint8_t)~mask);
}
static void sel_clear() {
    for (unsigned k = 0; k < sizeof(g_selmap); k++) g_selmap[k] = 0;
    g_sel_n = 0;
}
static int sel_count() { return g_sel_n; }
// 加选/单选：add = true 时保留已有选中（Ctrl 点选/框选累积）
static void sel_pick(int i, bool add) {
    if (!add) sel_clear();
    if (!sel_has(i)) { sel_mark(i, true); g_sel_n++; }
    g_sel = i;
}
static void sel_toggle(int i) {
    if (sel_has(i)) { sel_mark(i, false); if (g_sel_n > 0) g_sel_n--; }
    else { sel_mark(i, true); g_sel_n++; }
    g_sel = i;
}
// Shift 范围选：从锚点 g_sel 到 i（含两端）
static void sel_range(int i) {
    const int a = (g_sel < 0) ? i : g_sel;
    const int lo = (a < i) ? a : i;
    const int hi = (a < i) ? i : a;
    sel_clear();
    for (int k = lo; k <= hi && k < EXP_MAX_ITEMS; k++) { sel_mark(k, true); g_sel_n++; }
    g_sel = i;
}
static void exp_select_all() {
    if (g_mode != 1) { exp_msg(gui64_tr("No items here", "这里没有条目")); return; }
    sel_clear();
    const int lim = (g_items < EXP_MAX_ITEMS) ? g_items : (int)EXP_MAX_ITEMS;
    for (int i = 0; i < lim; i++) { sel_mark(i, true); g_sel_n++; }
    if (lim > 0) g_sel = lim - 1;
    exp_log_sel(g_sel_n, "all");
    exp_msg(gui64_tr("Select all", "已全选"));
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
// 目录内容变了：选中集里越界/失效的下标清掉（否则状态栏会显示不存在的名字）
static void sel_prune() {
    const int lim = (g_items < EXP_MAX_ITEMS) ? g_items : (int)EXP_MAX_ITEMS;
    for (int i = 0; i < EXP_MAX_ITEMS; i++) {
        if (!sel_has(i)) continue;
        if (i >= lim) { sel_mark(i, false); if (g_sel_n > 0) g_sel_n--; }
    }
    if (g_sel >= lim) g_sel = -1;
}
// ---- 条目在客户区里的"单元格"矩形（图标格 / 详细行都算）----
// 传 i == g_items 得到"下一个空位"（内联新建文件夹时在那里画编辑框）。
static void exp_cell_rect(int i, int* x, int* y, int* w, int* h) {
    const int k = (i < 0) ? 0 : (i - g_scroll);
    if (k < 0) { *x = EXP_CONTENT_X; *y = EXP_CONTENT_Y; *w = EXP_ICON_CELL_W; *h = EXP_ICON_CELL_H; return; }
    if (g_view == 0) {
        int cols = exp_content_w64() / EXP_ICON_CELL_W;
        if (cols < 1) cols = 1;
        const int col = k % cols, row = k / cols;
        *x = EXP_CONTENT_X + col * EXP_ICON_CELL_W;
        *y = EXP_CONTENT_Y + 2 + row * EXP_ICON_CELL_H;
        *w = EXP_ICON_CELL_W;
        *h = EXP_ICON_CELL_H;
    } else {
        *x = EXP_CONTENT_X + 2;
        *y = EXP_DET_ROW_Y + k * EXP_DET_ROW_H;
        *w = EXP_COL_NAME_W + EXP_COL_NAME_X - 4;
        *h = EXP_DET_ROW_H;
    }
    // 画到内容区外就钳回可见区最后一行（有界：绝不写到导航窗格/状态栏上）
    if (*y + *h > EXP_CONTENT_Y + exp_content_h64() - 2) {
        *y = EXP_CONTENT_Y + exp_content_h64() - 2 - *h;
        if (*y < EXP_CONTENT_Y) *y = EXP_CONTENT_Y;
    }
    if (*x + *w > EXP_CONTENT_X + exp_content_w64() - 2) *x = EXP_CONTENT_X + exp_content_w64() - 2 - *w;
}
// 框选命中：条目单元格与框有交集就算命中（与桌面 selbox 的 icon_hits_sel 同思路）
static bool exp_cell_hits_box(int i) {
    int x = 0, y = 0, w = 0, h = 0;
    exp_cell_rect(i, &x, &y, &w, &h);
    const int bx0 = (g_box_x0 < g_box_x1) ? g_box_x0 : g_box_x1;
    const int by0 = (g_box_y0 < g_box_y1) ? g_box_y0 : g_box_y1;
    const int bx1 = (g_box_x0 < g_box_x1) ? g_box_x1 : g_box_x0;
    const int by1 = (g_box_y0 < g_box_y1) ? g_box_y1 : g_box_y0;
    return !(x + w < bx0 || x > bx1 || y + h < by0 || y > by1);
}
// 界面上写着哪个盘 -> vfs64 卷槽；并保证"当前卷"就是它（文件操作必须落在用户看到的盘上）。
static int exp_ensure_volume() {
    if (g_mode != 1 || !g_letter) return -1;
    const int di = drive64_by_letter64(g_letter);
    if (di < 0) return -1;
    DriveInfo64 d;
    if (drive64_info64(di, &d) != 0 || !d.browsable) return -1;
    g_ro = d.readonly ? true : false;                     // ★ 只读卷（FAT32）：所有写操作都要被拦
    g_usb_rw = (d.usb_rw != 0);                           // ★ P8：可写的 U 盘 FAT32 卷（同名覆盖写）
    if (fs64_current_vol64() != d.vol) {
        if (drive64_activate_letter64(g_letter) != 0) return -1;
    }
    return d.vol;                                          // 返回**统一卷号**（FAT 卷 >= FS64_VOL_FAT_BASE）
}
// ★ v0.13.1（B2）：前向声明 —— 下面 `exp_refresh_dir` 的 `[UI] explorer item` 打点要用它
//   （实现放在 `exp_build_path` 之后，因为它要拼完整路径再 stat）
static bool exp_is_dir64(const Fs64Dirent64* d);

static void exp_refresh_dir() {
    exp_sync_volume();                                   // ★ 多卷：目录内容必须来自界面上的盘
    g_items = 0;
    g_sel = -1;
    sel_clear();                                         // ★ 批次 J：目录内容变了，多选集一起清（下标已失效）
    if (g_scroll < 0) g_scroll = 0;
    uint32_t cursor = 0;
    Fs64Dirent64 one;                                   // ★ 批次 K：统一目录项（VimtuFS2 / FAT32 同一个结构）
    int guard = 0;
    g_ro = fs64_is_readonly64(-1) ? true : false;       // 当前卷是否只读（FAT32）—— 置灰/拦截的依据
    exp_refresh_writable_flags();                       // ★ P8：可写的 U 盘 FAT32 卷标记（真源 drive64/fat64）
    // ★ v0.11.6：回收站视图标志。判据只有一条：**当前路径就是 /Recycle**（不另设"模式位"，
    //   于是导航/历史栈/后退/前进/刷新都不需要额外同步）。
    g_trash = ((g_mode == 1) && e_streq(g_path, TRASH64_DIR)) ? 1 : 0;
    for (;;) {
        const int r = fs64_list64(-1, g_path, &one, 1, &cursor);
        if (r <= 0) break;
        if (++guard > (int)FAT64_CHAIN_MAX) break;       // 护栏：绝不无界循环（FAT 卷的条目上限）
        // 回收站里的 `.meta`（元数据目录）不列给用户 —— 点开头 = 隐藏，用户只该看到被删的那几项
        if (g_trash && e_streq(one.name, TRASH64_RO_NAME)) continue;
        if (g_items < EXP_MAX_ITEMS) g_ents[g_items] = one;
        g_items++;
    }
    g_scroll = clamp_scroll_pure(g_scroll, g_items, 1);
    // 每个条目一行（自动验收按 idx 定位单元格/行；同时把"详细信息"四列的内容也留成证据）
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
        char mt[32];
        fmt_mtime64(g_ents[i].mtime, mt, (int)sizeof(mt));
        dbg64_line_begin64();
        dbg64_str("[UI] explorer item idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" name=");
        dbg64_str(g_ents[i].name);
        dbg64_str(" type=");
        dbg64_str(exp_is_dir64(&g_ents[i]) ? "dir" : "file");
        dbg64_str(" size=");
        dbg64_dec(g_ents[i].size);
        dbg64_str(" mtime=");
        dbg64_str(mt[0] ? mt : "-");
        dbg64_str(" kind=");
        dbg64_str(vfs64_kind_str64(g_ents[i].kind));
        dbg64_nl();
        dbg64_line_end64();
    }
    exp_log_nav();
}

static void exp_enter_thispc() {
    g_mode = 0;
    g_scroll = 0;
    g_sel = -1;
    exp_scan_drives();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

// 进入某个盘符的根目录：**先把这个盘对应的卷激活**（vfs64_activate_slot64），再列目录。
// ★ 多卷：以前这里只能列"当前挂载的那个卷"（= C:），D:/E: 点进来其实还是 C: 的内容 —— 那是假的。
// 现在盘符 -> 卷槽 -> 当前卷这条链是真的：打点 [UI] explorer enter letter=D: slot=1 ok 就是证据。
static int exp_enter_drive_letter(char letter) {
    if (!letter) return -1;
    const int di = drive64_by_letter64(letter);
    if (di < 0) {
        exp_msg(gui64_tr("No such drive letter", "没有这个盘符"));
        return -1;
    }
    DriveInfo64 d;
    if (drive64_info64(di, &d) != 0 || !d.browsable) {
        exp_msg(gui64_tr("This entry is not browsable", "该条目不可浏览"));
        return -1;
    }
    const char* why = nullptr;
    if (drive64_activate_letter64(letter) != 0) why = "activate";
    if (!why) {                                          // 激活之后容量/只读标记再取一次（实时值）
        (void)drive64_info64(di, &d);
        if (fs64_current_vol64() != d.vol) why = "vol-mismatch";
    }
    if (why) {
        char lb[3];
        lb[0] = letter; lb[1] = ':'; lb[2] = 0;
        dbg64_line_begin64();
        dbg64_str("[UI] explorer enter letter=");
        dbg64_str(lb);
        dbg64_str(" vol=");
        dbg64_dec((uint64_t)(d.vol < 0 ? 0 : d.vol));
        dbg64_str(" FAILED reason=");
        dbg64_str(why);
        dbg64_nl();
        dbg64_line_end64();
        exp_msg(gui64_tr("Cannot switch to this volume", "无法切换到该卷"));
        return -1;
    }

    g_cur_drive = d;
    g_cur_drive_ok = true;
    g_mode = 1;
    g_letter = letter;
    g_ro = d.readonly ? true : false;                    // ★ 只读卷（FAT32）：写操作全部置灰/拦截
    e_strcpy(g_path, "/", (int)sizeof(g_path));
    g_scroll = 0;
    exp_refresh_dir();
    dbg64_line_begin64();
    dbg64_str("[UI] explorer enter letter=");            // ★ 多卷证据行（验收 grep）
    char l[3]; l[0] = letter; l[1] = ':'; l[2] = 0;
    dbg64_str(l);
    if (d.fskind == DRV64_FS_FAT32) {
        dbg64_str(" fatvol=");                           // ★ 批次 K：FAT32 卷用 fat64 卷号（不占 vfs64 槽）
        dbg64_dec((uint64_t)d.fatvol);
    } else {
        dbg64_str(" slot=");
        dbg64_dec((uint64_t)d.slot);
    }
    dbg64_str(" ok items=");
    dbg64_dec((uint64_t)g_items);
    dbg64_nl();
    dbg64_line_end64();
    dbg64_line_begin64();
    dbg64_str("[UI] explorer drive letter=");
    dbg64_str(l);
    dbg64_str(" fs=");
    dbg64_str(d.fs);
    dbg64_str(" total_kb=");
    dbg64_dec(d.total_kb);
    dbg64_str(" free_kb=");
    dbg64_dec(d.free_kb);
    dbg64_str(" ro=");
    dbg64_dec(d.readonly ? 1 : 0);
    dbg64_nl();
    dbg64_line_end64();
    if (d.readonly) {                                    // ★ 批次 K：只读卷打点（自动验收 grep）
        dbg64_line_begin64();
        dbg64_str("[UI] explorer vol letter=");
        dbg64_str(l);
        dbg64_str(" fs=");
        dbg64_str(d.fs);
        dbg64_str(" ro=1 readonly (paste/cut/delete/rename/mkdir disabled)");
        dbg64_nl();
        dbg64_line_end64();
    }
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
    return 0;
}
// 导航 + 历史（push = 1 时压栈）
static int exp_browsable_count() {
    int n = 0;
    for (int i = 0; i < g_drive_n; i++) if (g_drives[i].browsable) n++;
    return n;
}
static void exp_nav_apply(const ExpNav* r) {
    if (r->mode == 0) {
        g_mode = 0;
        e_strcpy(g_path, "/", (int)sizeof(g_path));
        g_items = g_drive_n;
        g_sel = -1;
        g_scroll = 0;
        exp_log_thispc(g_drive_n, exp_browsable_count());   // 回到"此电脑"也要有打点（自动验收据此断言）
    } else {
        // ★ 多卷：历史记录里的盘符可能不是当前卷 —— 先把对应的卷激活，再列目录。
        // （此前这里只能"假设当前卷就是它"，切到 D: 后按后退/前进会列错卷；现在按盘符重新激活。）
        g_mode = 1;
        g_letter = r->letter;
        if (r->letter) {
            char cur = drive64_current_letter64();
            if (cur != r->letter) {
                if (drive64_activate_letter64(r->letter) == 0) {
                    cur = r->letter;
                } else {
                    dbg64_line_begin64();
                    dbg64_str("[UI] explorer nav volume switch FAILED letter=");
                    char lb[3]; lb[0] = r->letter; lb[1] = ':'; lb[2] = 0;
                    dbg64_str(lb);
                    dbg64_nl();
                    dbg64_line_end64();
                }
            }
            const int di = drive64_by_letter64(r->letter);
            if (di >= 0 && drive64_info64(di, &g_cur_drive) == 0) g_cur_drive_ok = true;
        }
        e_strcpy(g_path, r->path, (int)sizeof(g_path));
        g_scroll = 0;
        exp_refresh_dir();
    }
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_nav_to(int mode, char letter, const char* path) {
    ExpNav r;
    r.mode = mode;
    r.letter = letter;
    e_strcpy(r.path, (path && path[0]) ? path : "/", (int)sizeof(r.path));
    hist_push_pure(g_hist, &g_hist_n, &g_hist_pos, &r, EXP_HIST_MAX);
    exp_nav_apply(&r);
}
static void exp_back() {
    if (g_hist_pos <= 0) { exp_msg(gui64_tr("No history entry", "已经没有历史记录")); return; }
    g_hist_pos--;
    exp_nav_apply(&g_hist[g_hist_pos]);
    dbg64_line_begin64();
    dbg64_str("[UI] explorer back path=");
    dbg64_str(g_hist[g_hist_pos].mode == 0 ? "/" : g_hist[g_hist_pos].path);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_forward() {
    if (g_hist_pos < 0 || g_hist_pos + 1 >= g_hist_n) { exp_msg(gui64_tr("No forward entry", "没有前进记录")); return; }
    g_hist_pos++;
    exp_nav_apply(&g_hist[g_hist_pos]);
    dbg64_line_begin64();
    dbg64_str("[UI] explorer forward path=");
    dbg64_str(g_hist[g_hist_pos].mode == 0 ? "/" : g_hist[g_hist_pos].path);
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_up() {
    if (g_mode == 0) { exp_msg(gui64_tr("Already at This PC", "已经在\"此电脑\"了")); return; }
    char parent[VFS64_PATH_MAX];
    path_parent_pure(g_path, parent, (int)sizeof(parent));
    if (parent[0] == 0) {                       // 根目录的上级 = 此电脑
        exp_nav_to(0, 0, "/");
        dbg64_line_begin64();
        dbg64_str("[UI] explorer up path=/ (this pc)");
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    exp_nav_to(1, g_letter, parent);
    dbg64_line_begin64();
    dbg64_str("[UI] explorer up path=");
    dbg64_str(parent);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 打开条目（双击）====================
static void exp_build_path(char* out, int cap, const char* dir, const char* name) {
    e_strcpy(out, dir, cap);
    if (e_strlen(dir) > 1) e_strcat(out, "/", cap);
    e_strcat(out, name, cap);
}
// ★ v0.13.1（B2）：目录判断要认得"**指向目录的软链接**"。
//   背景：B2 把 `/Pictures` `/mpy` `/pexcorpus` `/opt/vpm` 迁到 `/usr/share/vimtu/*` 与
//   `/var/lib/vpm`，旧路径留的是 type=3 的软链接。旧实现只看 dirent 的 `type==2`，
//   于是这些链接被当成**文件**：双击进不去、`[UI] explorer item … type=file` 打点也对不上 ——
//   实测 `viewer64_test` 的"找到 Pictures 目录"与"/Pictures 里列出全部样例"直接红。
//   Linux 语义下 symlink 到目录是可以 cd / ls 的，所以这里对 type==3 做一次 stat 跟随确认。
//   代价：只在真的遇到 type==3 条目时多一次 stat（根目录 8 条链接，可忽略）。
//   ★ 有意**没有**去改 `exp_copy_tree`（复制目录树）那处判断：复制时"跟随链接复制目标内容"
//     还是"复制链接本身"是个产品决策（`cp -r` 默认不跟随），B2 不在这里下结论，已记入交接单。
static bool exp_is_dir64(const Fs64Dirent64* d) {
    if (!d) return false;
    if (d->type == VFS64_TYPE_DIR) return true;
    if (d->type != VFS64_TYPE_LINK) return false;
    char full[VFS64_PATH_MAX];
    exp_build_path(full, (int)sizeof(full), g_path, d->name);
    Fs64Stat64 si;
    return fs64_stat64(-1, full, &si) == 0 && si.type == VFS64_TYPE_DIR;
}
static int exp_assoc(uint32_t type, uint32_t kind, bool is_dir) {
    if (is_dir || type == VFS64_TYPE_DIR) return ASSOC_DIR;
    if (kind == VFS64_KIND_VAP) return ASSOC_VAP;
    if (kind == VFS64_KIND_ELF) return ASSOC_ELF;
    if (kind == VFS64_KIND_TEXT) return ASSOC_TEXT;
    return ASSOC_NONE;
}
static const char* exp_assoc_name(int a) {
    switch (a) {
        case ASSOC_DIR:  return gui64_tr("File folder", "文件夹");
        case ASSOC_VAP:  return gui64_tr("VAP64 application", "VAP64 应用");
        case ASSOC_ELF:  return gui64_tr("ELF64 program", "ELF64 程序");
        case ASSOC_TEXT: return gui64_tr("Text document", "文本文档");
        default:         return gui64_tr("File", "文件");
    }
}

// ==================== ★ v0.10.5：全量文件关联路由表 ====================
// 为什么要有它（用户实测的痛点）：以前双击**任何**非原生文件都走"只读文本预览"，
// 一张 .png / 一个 .deb / 一个 .mp3 都被当文本打开 —— 满屏乱码，而且系统里没有
// 独立的图片查看器。现在判据是**扩展名优先**（不再靠内容嗅探猜），逐条对应：
//
//   ① .exe                                     -> /bin/peload <path>（PE 装载器）
//   ② .deb                                     -> /bin/store <path>（★ v0.12.19：GUI 应用商店，进「包详情 + 确认安装」）
//   ③ .png .jpg .jpeg .bmp                      -> /bin/viewer <path>（图片查看器）
//   ④ .txt .md .c .cpp .py .sh .json .log       -> 只读文本预览（本系统的文本编辑器）
//   ⑤ .o .obj .a .so .bin .elf .dll .sys .img .iso .ttf .ttc
//                                              -> **禁止**打开，弹窗"二进制文件不可预览"
//   ⑥ 其余（.mp3 之类）                          -> **禁止**打开，弹窗"未找到关联应用"
//
// 两条保底（都不放宽，只是不丢 v0.5 起就有的能力）：
//   * 扩展名不在表里、但**文件内容**是 VAP64/ELF 的（例如没有扩展名的可执行文件）仍然跑；
//   * 目录仍然双击进入。
//
// 打点（tests/viewer64_test.py / tests/explorer64_test.py grep，格式勿改）：
//   [UI] explorer route name=<n> ext=<e> route=<text|image|pe|deb|binary|unknown>
//   [UI] explorer route spawn app=<p> pid=<n> arg=<a>         拉起成功（不等它退出）
//   [UI] explorer route spawn FAILED app=<p> reason=<r>       如实失败，不假装跑过
// ==================== ★ 第二十四批：文本文件的双击 / 打开方式改走 ring-3 记事本 ====================
// **唯一开关**（单变量反向对照只改这一行 + 重建，不许退回老镜像）：
//   1 = 双击文本文件 → 拉起 /bin/notepad.elf，argv[1] = 文件绝对路径；
//        Ctrl+O「用其它程序打开」的文本分支走同一条（否则两个入口行为不一致）。
//   0 = 回到第二十三批行为（双击 → 内核 notepad64.cpp；Ctrl+O → 内核只读预览 exp_open_preview）。
// 为什么现在才能搬：argv 通路一直是好的（kernel/elf64.cpp:757 的 e64_build_stack_argv64，
//   proc64_start_elf64_argv64 递真 argv；/bin/viewer 早在用），缺的只是两处业务：
//   ① 记事本收 argv（user/apps/notepad.c 的 main(argc,argv) + np_open_path）；
//   ② 资源管理器把路径递进去（本文件的 EXP_RT_TEXT 分支）。
// 约束实测（现场核过，不是猜）：
//   * 单参硬上限 128 B（kernel/elf64.cpp:767）= VFS64_PATH_MAX（kernel/vfs64.h:210），
//     所以整条 VFS 路径**不会被截断**；将来改任一个，两个数字必须一起改；
//   * PROC64_PATH_MAX = 32 是**进程可执行文件路径字段**（kernel/proc64.h:75），与 argv 无关；
//     /bin/notepad.elf = 16 字节，装得下。
#ifndef EXP_TEXT_RING3
#define EXP_TEXT_RING3 1
#endif
enum {
    EXP_RT_UNKNOWN = 0,
    EXP_RT_TEXT,
    EXP_RT_IMAGE,
    EXP_RT_PE,
    EXP_RT_DEB,
    EXP_RT_BINARY,
};

// 表项 = {扩展名（不含 '.'，全小写）, 路由}。查表是**精确匹配**，所以顺序无关。
static const struct { const char* ext; int route; } kExpRoute[] = {
    // ⑤ 二进制拦截（放最前只是可读性；精确匹配不受顺序影响）
    { "o",   EXP_RT_BINARY }, { "obj", EXP_RT_BINARY }, { "a",   EXP_RT_BINARY },
    { "so",  EXP_RT_BINARY }, { "bin", EXP_RT_BINARY }, { "elf", EXP_RT_BINARY },
    { "dll", EXP_RT_BINARY }, { "sys", EXP_RT_BINARY }, { "img", EXP_RT_BINARY },
    { "iso", EXP_RT_BINARY }, { "ttf", EXP_RT_BINARY }, { "ttc", EXP_RT_BINARY },
    // ① 运行
    { "exe", EXP_RT_PE },
    // ② 安装包
    { "deb", EXP_RT_DEB },
    // ③ 图片
    { "png", EXP_RT_IMAGE }, { "jpg", EXP_RT_IMAGE }, { "jpeg", EXP_RT_IMAGE },
    { "bmp", EXP_RT_IMAGE },
    // ④ 文本 / 代码（用户点名的 8 个）
    { "txt", EXP_RT_TEXT }, { "md",  EXP_RT_TEXT }, { "c",    EXP_RT_TEXT },
    { "cpp", EXP_RT_TEXT }, { "py",  EXP_RT_TEXT }, { "sh",   EXP_RT_TEXT },
    { "json", EXP_RT_TEXT }, { "log", EXP_RT_TEXT },
};
#define EXP_ROUTE_N ((int)(sizeof(kExpRoute) / sizeof(kExpRoute[0])))

// 取扩展名（小写，无 '.'）到 out；没有/太长/隐藏文件（".bashrc"）返回 0。
// 只看**最后一段路径**上的最后一个 '.'，所以 "/a.b/c" 这种目录名里的点不会误判。
static int exp_ext_of(const char* name, char* out, int cap) {
    if (!name || cap < 2) return 0;
    int last = -1;
    for (int i = 0; name[i]; i++) if (name[i] == '.') last = i;
    if (last <= 0 || !name[last + 1]) return 0;          // 没有扩展名 / 隐藏文件
    int k = 0;
    for (int i = last + 1; name[i] && k < cap - 1; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[k++] = c;
    }
    out[k] = 0;
    if (k == 0 || k > 8) return 0;                       // ".tar.gz" 只认最后一段；超长不算
    for (int i = 0; i < k; i++) {                        // 只允许字母数字（".tar.gz." 之类不算）
        const char c = out[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return 0;
    }
    return 1;
}

static int exp_route_of(const char* name, char* ext_out, int cap) {
    if (!exp_ext_of(name, ext_out, cap)) { ext_out[0] = 0; return EXP_RT_UNKNOWN; }
    for (int i = 0; i < EXP_ROUTE_N; i++) {
        if (e_streq(kExpRoute[i].ext, ext_out)) return kExpRoute[i].route;
    }
    return EXP_RT_UNKNOWN;
}

static const char* exp_route_name(int r) {
    switch (r) {
        case EXP_RT_TEXT:   return "text";
        case EXP_RT_IMAGE:  return "image";
        case EXP_RT_PE:     return "pe";
        case EXP_RT_DEB:    return "deb";
        case EXP_RT_BINARY: return "binary";
        default:            return "unknown";
    }
}

// 后台拉起一个 ring3 程序（带 argv），**不等它退出**（GUI 程序要一直开着）。
// 走真进程路径（proc64），与 kernel/terminal64.cpp 的 `elfrun bg` 完全同一条；
// 共享地址空间模式（UEFI 固件页表那套）下 proc64_isolate64()=0，这里如实返回
// EXP_SPAWN_NOPROC，由调用方打印 reason=no-proc —— 绝不当成"已经跑起来了"。
#define EXP_SPAWN_NOPROC (-2)
static int exp_spawn64(const char* path, const char* arg1) {
    if (!proc64_isolate64()) return EXP_SPAWN_NOPROC;
    const char* av[2];
    av[0] = path;
    av[1] = arg1;
    const uint32_t argc = (arg1 && arg1[0]) ? 2u : 1u;
    const int pid = proc64_create64("explorer-open", 0);
    if (pid <= 0) return -1;
    if (proc64_start_elf64_argv64(pid, path, av, argc) != 0) {
        if (proc64_find64(pid)) proc64_destroy64(pid);
        return -1;
    }
    return pid;
}

// 拉起 + 打点（统一一行，验收只认这一种格式）
static int exp_route_spawn64(const char* tag, const char* app, const char* arg) {
    const int pid = exp_spawn64(app, arg);
    dbg64_line_begin64();
    if (pid > 0) {
        dbg64_str("[UI] explorer route spawn app=");
        dbg64_str(app);
        dbg64_str(" pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" arg=");
        dbg64_str(arg ? arg : "-");
        dbg64_nl();
    } else {
        dbg64_str("[UI] explorer route spawn FAILED app=");
        dbg64_str(app);
        dbg64_str(" reason=");
        dbg64_str(pid == EXP_SPAWN_NOPROC ? "no-proc" : "start-failed");
        dbg64_str(" tag=");
        dbg64_str(tag);
        dbg64_nl();
    }
    dbg64_line_end64();
    return pid;
}

// 绘制用的客户区原点偏移（每个窗口的 draw 回调开始时设置；预览窗口自己用绝对坐标 -> 置 0）
static int g_ox = 0, g_oy = 0;

// ★ v0.9.25：预览的行宽 = 客户区放得下的 ASCII 列数（用 UI 字体实测推进宽度，不写死 100 列）。
//   换行口径与改造前一致：遇 '\n' 断行；一行超过列数就**折行续画**（不丢字符）。
static int prev_cpl(const Window* w) {
    int adv = p2ui_text_w64("MMMMMMMMMM") / 10;
    if (adv < 4) adv = 8;
    int cpl = (w->client_w - 20) / adv;
    if (cpl < 20) cpl = 20;
    if (cpl > 400) cpl = 400;
    return cpl;
}
// 走一行：i = 行起点（相对 g_prev_buf），返回该行长度，*next = 下一行起点（>= g_prev_len = 到头）。
// ★ 这是行切分的**唯一实现**：行数统计、绘制、内核自检都走它 —— 自检通过 = 绘制用的同一段逻辑正确。
static int prev_line_step(int i, int cpl, int* next) {
    int j = i;
    while (j < g_prev_len && g_prev_buf[j] != '\n' && (j - i) < cpl) j++;
    const int len = j - i;
    *next = (j < g_prev_len && g_prev_buf[j] == '\n') ? j + 1 : j;
    if (*next <= i) *next = i + 1;                  // 防御：绝不原地踏步（cpl<=0 时也不会死循环）
    return len;
}
static int prev_count_lines(int cpl) {
    int line = 0, i = 0;
    while (i < g_prev_len) { int nx = 0; (void)prev_line_step(i, cpl, &nx); line++; i = nx; }
    return line;
}
// 只读文本预览窗口（可滚：滚轮 / 视口行偏移；一行 16px）
static void prev_draw(Window* w) {
    const int x = w->client_x + 10;
    int y = w->client_y + 8;
    fb_fill_rect(w->client_x, w->client_y, w->client_w, w->client_h, rgb(255, 255, 255));
    char hdr[80];
    e_strcpy(hdr, gui64_tr("Read-only preview: ", "只读预览："), (int)sizeof(hdr));
    e_strcat(hdr, g_prev_name, (int)sizeof(hdr));
    text(x, y, hdr, rgb(0, 60, 120));
    y += 20;
    const int lh = 16;
    const int cpl = prev_cpl(w);
    int vis = (w->client_y + w->client_h - y) / lh;
    if (vis < 1) vis = 1;
    g_prev_vis = vis;
    g_prev_total = prev_count_lines(cpl);
    g_prev_off = clamp_scroll_pure(g_prev_off, g_prev_total, vis);   // 与列表滚动同一口径
    int line = 0, i = 0;
    while (i < g_prev_len && line < g_prev_off + vis) {
        int j = 0;
        const int len = prev_line_step(i, cpl, &j);
        if (line >= g_prev_off) {                       // 视口外的行只数不画（大文件才不卡）
            char tmp[420];
            int k = 0;
            for (int p = i; p < i + len && k < (int)sizeof(tmp) - 1; p++) tmp[k++] = g_prev_buf[p];
            tmp[k] = 0;
            text(x, y, tmp, rgb(40, 40, 40));
            y += lh;
        }
        line++;
        i = j;
    }
    if (g_prev_len == 0) text(x, y, gui64_tr("(empty file)", "（空文件）"), rgb(120, 120, 120));
}
// ★ v0.9.25：滚轮（外壳只在"弹窗 / 开始菜单都没消费"时才送来）
//   dz > 0 = 上滚（看更早的行）；dz < 0 = 下滚。一格 = 3 行。
//   判据行：[UI] explorer preview scroll off=<n> lines=<n> vis=<n> dz=<±n>
static void prev_wheel(Window* w, int dz) {
    const int vis = (g_prev_vis > 0) ? g_prev_vis : 1;
    const int k = clamp_scroll_pure(g_prev_off - dz * 3, g_prev_total, vis);   // dz>0 = 上滚
    if (g_prev_total <= vis) return;                       // 一屏放得下：不消费
    if (k == g_prev_off) return;
    g_prev_off = k;
    dbg64_line_begin64();
    dbg64_str("[UI] explorer preview scroll off=");
    dbg64_dec((uint64_t)k);
    dbg64_str(" lines=");
    dbg64_dec((uint64_t)g_prev_total);
    dbg64_str(" vis=");
    dbg64_dec((uint64_t)vis);
    dbg64_str(" dz=");
    dbg64_dec((uint64_t)(dz < 0 ? -dz : dz));
    dbg64_str(dz < 0 ? " (down)" : " (up)");
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate_window(w);
}
static void prev_close(Window* w) { (void)w; g_prev_win = nullptr; }
static void exp_open_preview(const char* full, const char* name) {
    g_prev_len = fs64_read64(-1, full, g_prev_buf, (int)sizeof(g_prev_buf) - 1);   // ★ 统一接口（FAT 文本也能预览）
    g_prev_off = 0;                       // ★ v0.9.25：换文件回文件头
    if (g_prev_len < 0) g_prev_len = 0;
    g_prev_buf[g_prev_len] = 0;
    e_strcpy(g_prev_name, name, (int)sizeof(g_prev_name));
    if (!gui64_window_alive(g_prev_win)) {
        g_prev_win = gui64_create_window(gui64_tr("Text preview", "文本预览"),
                                          PREV_WIN_X, PREV_WIN_Y, PREV_WIN_W, PREV_WIN_H,
                                          prev_draw, nullptr, nullptr, APP_ID_MYPC);
        if (g_prev_win) {
            g_prev_win->on_close = prev_close;
            gui64_set_min_size(g_prev_win, 300, 200);
        }
    } else {
        gui64_set_active(g_prev_win);
    }
    if (gui64_window_alive(g_prev_win)) gui64_set_wheel(g_prev_win, prev_wheel);   // ★ v0.9.25
    dbg64_line_begin64();
    dbg64_str("[UI] explorer preview name=");
    dbg64_str(name);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)g_prev_len);
    dbg64_nl();
    dbg64_line_end64();
}

// ★ 批次 J：本节的函数（新建文件夹/属性/右键菜单）会回调 exp_open_item（菜单里的"打开"），
static void exp_open_item(int i);

// ★ 批次 J：剪贴板/复制粘贴那一节里 exp_ctx_activate 也要用它。
// ==================== ★ 批次 J：复制 / 剪切 / 粘贴（内核内剪贴板）====================
//   * 空间检查：写前用 fs64_free64 估目标卷的空闲块（`vfs64_blocks_for_bytes64(size)` = 数据块 +
//     一级/二级间接块 + 子块，再 +1 块余量）；不够就**整条跳过，不写一半**。
//   * 单文件上限 **8 MiB**（VFS64_MAX_FILE_BYTES，v2 旧卷 67584 B，由 vfs64 按卷布局把关）：
//     超过的源会被拒绝（skipped，打点 size=too-large），**不是**截断复制。
//   * ★ 批次 M：文件内容**分块复制**（每块 EXP_COPY_CHUNK = 64 KiB，缓冲区由本文件给）——
//     源用 fs64_read_range64(源卷) 按偏移读、目标用 fs64_write_at64(目标卷) 按偏移写；
//     大文件不再需要"整文件读进内存"，也不会静默截断（短读/写失败一律如实报 skipped 并打点）。
//   * 跨卷（C: ↔ D: ↔ FAT32 只读卷）：源用 fs64_*_on64(源卷) 读、目标按界面盘符写 ——
//     与"当前卷"无关。**只读卷（FAT32）可以做源**（复制出来），但目标侧 fs64 会直接 -FS64_EROFS。
//   * 剪切 = 复制成功后删源（**先全部复制成功再删**；某一条失败就保留它的源，绝不半删）。
// 拼路径 + 在同目录里挑一个不撞名的名字（撞了就按 "(2)"、"(3)"… 追加；见 suffix_name_pure）
static int exp_unique_name(char* out, int cap, int vol, const char* dir, const char* name) {
    char cand[VFS64_NAME_MAX + 1];
    e_strcpy(cand, name, (int)sizeof(cand));
    char full[VFS64_PATH_MAX];
    Fs64Stat64 info;
    for (int k = 1; k <= 32; k++) {
        exp_build_path(full, (int)sizeof(full), dir, cand);
        if (fs64_stat64(vol, full, &info) != 0) { e_strcpy(out, cand, cap); return 0; }
        if (k == 32) break;
        suffix_name_pure(name, k + 1, cand, (int)sizeof(cand));
    }
    return -1;                                  // 32 次都撞名：如实放弃
}
// ★ 批次 M：本函数导出去（explorer64.h 的 explorer64_copy_file64），终端 `bigtest copy` 用它做跨卷大文件验收
int explorer64_copy_file64(int svol, const char* sp, int dvol, const char* dp, int* why) {
    if (why) *why = 0;
    Fs64Stat64 si;
    if (fs64_stat64(svol, sp, &si) != 0) { if (why) *why = 1; return -1; }               // 源没了
    if (si.type != VFS64_TYPE_FILE) { if (why) *why = 2; return -1; }
    // 上限：8 MiB（v2 旧卷的 inode 根本存不下 >67584 B，vfs64 自己会拒 —— 这里只是形式化的一道闸）
    if (si.size > VFS64_MAX_FILE_BYTES) { if (why) *why = 3; return -1; }                // 超过单文件上限
    if (fs64_is_readonly64(dvol)) { if (why) *why = 6; return -1; }                      // ★ 目标只读（FAT32）
    uint32_t fb = 0, fby = 0;
    if (fs64_free64(dvol, &fb, &fby, nullptr) != 0) { if (why) *why = 4; return -1; }
    // 需要的数据块 + 间接块（一级/二级/子块）+ 1 块余量（vfs64_blocks_for_bytes64 就是这条口径）
    const uint32_t need = vfs64_blocks_for_bytes64(si.size) + 1u;
    if (fb < need) { if (why) *why = 5; return -1; }                                     // 空间不足
    if (fs64_create64(dvol, dp) != 0) {                                                  // 目标：先建空文件
        Fs64Stat64 di;
        if (fs64_stat64(dvol, dp, &di) != 0 || di.type != VFS64_TYPE_FILE) { if (why) *why = 4; return -1; }
    }
    uint32_t off = 0;
    while (off < si.size) {
        uint32_t want = si.size - off;
        if (want > (uint32_t)sizeof(g_copy_buf)) want = (uint32_t)sizeof(g_copy_buf);
        uint32_t got = 0;
        if (fs64_read_range64(svol, sp, off, g_copy_buf, want, &got) != 0 || got == 0) { if (why) *why = 1; return -1; }
        if (fs64_write_at64(dvol, dp, off, g_copy_buf, got) != 0) { if (why) *why = 4; return -1; }
        off += got;
    }
    return 0;
}
// 递归复制一棵目录树（有界；budget 是"还剩多少条目可复制"的共享计数器）
static int exp_copy_tree(int svol, const char* sp, int dvol, const char* dp,
                         int depth, int* budget, int* skipped) {
    if (depth > EXP_COPY_DEPTH) { (*skipped)++; return -1; }
    if (path_is_ancestor_pure(sp, dp)) { (*skipped)++; return -1; }   // 目标在自己的子树里 -> 拒绝（防自喂）
    if (fs64_mkdir64(dvol, dp) != 0) {
        Fs64Stat64 di;                                                // 已存在：是目录就合并，不是目录算失败
        if (fs64_stat64(dvol, dp, &di) != 0 || di.type != VFS64_TYPE_DIR) { (*skipped)++; return -1; }
    }
    Fs64Dirent64 ents[EXP_COPY_LIST];
    uint32_t cursor = 0;
    for (;;) {
        const int got = fs64_list64(svol, sp, ents, (int)EXP_COPY_LIST, &cursor);
        if (got < 0) { (*skipped)++; return -1; }
        if (got == 0) break;
        for (int i = 0; i < got; i++) {
            if (*budget <= 0) { (*skipped)++; continue; }            // 预算用完：如实计入 skipped
            (*budget)--;
            char csrc[VFS64_PATH_MAX], cdst[VFS64_PATH_MAX], uniq[VFS64_NAME_MAX + 1];
            exp_build_path(csrc, (int)sizeof(csrc), sp, ents[i].name);
            if (exp_unique_name(uniq, (int)sizeof(uniq), dvol, dp, ents[i].name) != 0) { (*skipped)++; continue; }
            exp_build_path(cdst, (int)sizeof(cdst), dp, uniq);
            if (ents[i].type == VFS64_TYPE_DIR) {
                if (exp_copy_tree(svol, csrc, dvol, cdst, depth + 1, budget, skipped) != 0) return -1;
            } else {
                if (explorer64_copy_file64(svol, csrc, dvol, cdst, nullptr) != 0) { (*skipped)++; return -1; }
            }
        }
        if (got < (int)EXP_COPY_LIST) break;
    }
    return 0;
}
static void exp_clip_set(int op) {          // 1 = 复制、2 = 剪切：把当前选中项收进剪贴板
    if (g_mode != 1) { exp_msg(gui64_tr("Not in a folder", "不在文件夹里")); return; }
    if (op == 2 && g_ro) {                  // ★ 只读卷不能剪切（源删不掉）
        exp_roact("cut");                   // ★ 只读卷不能剪切（源删不掉）
        return;
    }
    const int vol = exp_ensure_volume();
    if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    int n = 0;
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS && n < EXP_CLIP_MAX; i++) {
        if (!sel_has(i)) continue;
        g_clip[n].vol = vol;
        exp_build_path(g_clip[n].path, (int)sizeof(g_clip[n].path), g_path, g_ents[i].name);
        n++;
    }
    if (n == 0) { exp_msg(gui64_tr("Nothing selected", "没有选中任何项")); return; }
    g_clip_n = n;
    g_clip_op = op;
    exp_log_clip(op == 2 ? "cut" : "copy", n);
    char m[72];
    e_strcpy(m, op == 2 ? gui64_tr("Cut ", "已剪切 ") : gui64_tr("Copied ", "已复制 "), (int)sizeof(m));
    char t[8];
    u2s(t, (uint64_t)n);
    e_strcat(m, t, (int)sizeof(m));
    e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
    exp_msg(m);
}
// ==================== ★ P8：U 盘 FAT32 卷上的"就地覆盖写"（同名已存在）====================
// 为什么需要它：fs64 对 FAT 卷一律 -FS64_EROFS（只读入口不变），而 U 盘现在是可写的 ——
//   所以**只有这一条**路径直接用 fat64 的覆盖写 API，并且只认"目标名字已经存在"这一种情况。
// 打点：[UI] explorer usbfat overwrite name=<n> bytes=<n> ok|FAILED reason=<...>
static int exp_usbfat_overwrite(int svol, const char* sp, int dvol, const char* dp, const char* name) {
    const int fatvol = dvol - FS64_VOL_FAT_BASE;
    if (fatvol < 0) return -1;
    Fs64Stat64 si;
    if (fs64_stat64(svol, sp, &si) != 0 || si.type != VFS64_TYPE_FILE) {
        dbg64_line_begin64();
        dbg64_str("[UI] explorer usbfat overwrite name=");
        dbg64_str(name ? name : "?");
        dbg64_str(" FAILED reason=source-not-a-file");
        dbg64_nl();
        dbg64_line_end64();
        return -1;
    }
    int rc = fat64_ow_begin64(fatvol, dp, (uint32_t)si.size);
    uint32_t off = 0;
    while (rc == 0 && off < si.size) {
        uint32_t want = si.size - off;
        if (want > EXP_FAT_WR_CHUNK) want = EXP_FAT_WR_CHUNK;      // 32KB：fat64 的读回校验缓冲同量级
        uint32_t got = 0;
        if (fs64_read_range64(svol, sp, off, g_copy_buf, want, &got) != 0 || got == 0) { rc = -1; break; }
        uint32_t wr = 0;
        if (fat64_ow_write64(fatvol, off, g_copy_buf, got, &wr) != 0 || wr != got) { rc = -1; break; }
        off += got;
    }
    if (fat64_ow_commit64(fatvol, rc == 0 ? 1 : 0) != 0) rc = -1;
    dbg64_line_begin64();
    dbg64_str("[UI] explorer usbfat overwrite name=");
    dbg64_str(name ? name : "?");
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)si.size);
    if (rc == 0) {
        dbg64_str(" ok (in place, FAT32 chain + directory entry updated, verified)");
    } else {
        dbg64_str(" FAILED (nothing left half-written on purpose; see [FAT64] lines)");
    }
    dbg64_nl();
    dbg64_line_end64();
    if (rc == 0) exp_msg(gui64_tr("Overwrote the file on the USB drive", "已就地覆盖 U 盘上的文件"));
    else exp_msg(gui64_tr("Failed to write the file to the USB drive", "写入 U 盘失败"));
    return rc;
}
static void exp_paste() {
    if (g_clip_op == 0 || g_clip_n <= 0) {
        exp_msg(gui64_tr("Clipboard is empty", "剪贴板是空的"));
        exp_log_paste(0, g_mode == 1 ? g_path : "/", 0);            // 空剪贴板：如实报 0，无副作用
        return;
    }
    if (g_mode != 1) { exp_msg(gui64_tr("Open a folder first", "先进入一个文件夹")); return; }
    if (g_ro && !g_usb_rw) {                                           // ★ 批次 K：只读卷不能被粘贴
        exp_roact("paste");                 // ★ 只读卷不能被粘贴
        exp_log_paste(0, g_path, g_clip_n);
        return;
    }
    const int dvol = exp_ensure_volume();
    if (dvol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    int okn = 0, skipped = 0, budget = EXP_COPY_ITEMS;
    char pasted[EXP_CLIP_MAX][VFS64_PATH_MAX];                       // 剪切：只删真正复制过来的源
    int pasted_vol[EXP_CLIP_MAX];
    for (int i = 0; i < g_clip_n; i++) {
        char nm[VFS64_NAME_MAX + 1];
        path_last_seg_pure(g_clip[i].path, nm, (int)sizeof(nm));
        if (!nm[0]) { skipped++; continue; }
        // ★ P8：目标 = **可写的 U 盘 FAT32 卷** —— 只认"同名已存在 -> 就地覆盖写"这一种情况；
        //   新建文件没做（如实 skipped + 打点 roact why=new-file-on-fat-not-implemented），绝不假装成功。
        if (g_usb_rw) {
            char dp0[VFS64_PATH_MAX];
            exp_build_path(dp0, (int)sizeof(dp0), g_path, nm);
            Fs64Stat64 ex;
            if (fs64_stat64(dvol, dp0, &ex) == 0 && ex.type == VFS64_TYPE_FILE) {
                if (exp_usbfat_overwrite(g_clip[i].vol, g_clip[i].path, dvol, dp0, nm) == 0) {
                    e_strcpy(pasted[okn], g_clip[i].path, (int)sizeof(pasted[0]));
                    pasted_vol[okn] = g_clip[i].vol;
                    okn++;
                } else {
                    skipped++;
                }
            } else {
                skipped++;
                exp_roact_reason("paste", "new-file-on-fat-not-implemented");
            }
            continue;
        }
        char uniq[VFS64_NAME_MAX + 1];
        if (exp_unique_name(uniq, (int)sizeof(uniq), dvol, g_path, nm) != 0) { skipped++; continue; }
        char dp[VFS64_PATH_MAX];
        exp_build_path(dp, (int)sizeof(dp), g_path, uniq);
        Fs64Stat64 si;
        if (fs64_stat64(g_clip[i].vol, g_clip[i].path, &si) != 0) { skipped++; continue; }
        int rc = -1;
        if (si.type == VFS64_TYPE_DIR) {
            int sub_skip = 0;
            rc = exp_copy_tree(g_clip[i].vol, g_clip[i].path, dvol, dp, 0, &budget, &sub_skip);
            skipped += sub_skip;
        } else {
            int why = 0;
            rc = explorer64_copy_file64(g_clip[i].vol, g_clip[i].path, dvol, dp, &why);
            if (rc != 0) skipped++;
        }
        if (rc == 0) {
            e_strcpy(pasted[okn], g_clip[i].path, (int)sizeof(pasted[0]));
            pasted_vol[okn] = g_clip[i].vol;
            okn++;
        }
    }
    exp_log_paste(okn, g_path, skipped);
    if (g_clip_op == 2) {                                           // 剪切：复制成功后删源
        int cut_ok = 0;
        for (int i = 0; i < okn; i++) {
            Fs64Stat64 si;
            if (fs64_stat64(pasted_vol[i], pasted[i], &si) != 0) continue;
            const int r = (si.type == VFS64_TYPE_DIR) ? fs64_rmdir64(pasted_vol[i], pasted[i])
                                                      : fs64_unlink64(pasted_vol[i], pasted[i]);
            if (r == 0) cut_ok++;
            else exp_log_delete(pasted[i], si.type == VFS64_TYPE_DIR ? "dir" : "file", 1, "cut-src-keep");
        }
        if (cut_ok > 0) { g_clip_op = 0; g_clip_n = 0; }            // 源已删 -> 剪贴板清空（Windows 语义）
    }
    char m[72];
    e_strcpy(m, gui64_tr("Pasted ", "已粘贴 "), (int)sizeof(m));
    { char t[8]; u2s(t, (uint64_t)okn); e_strcat(m, t, (int)sizeof(m)); }
    if (skipped > 0) e_strcat(m, gui64_tr(" item(s), some skipped", " 项（有跳过）"), (int)sizeof(m));
    else e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
    exp_msg(m);
    exp_refresh_dir();
}

// ==================== ★ 批次 J：重命名 / 删除 / 新建文件夹 / 属性 ====================
/* ★ v0.12.7：**每次动作前按目标盘重新取只读位**，不信缓存 g_ro。
 *   为什么：g_ro 只在 exp_refresh_dir() 里由 fs64_is_readonly64(-1)（= 当前卷）算一次；
 *   只要"当前卷"和"界面上这个目录所属的卷"曾经不一致（切过盘、终端换过卷、先看了 D:…），
 *   g_ro 就是上一次的结论 —— 于是新建/粘贴/重命名在 C: 的普通目录里被整体拦死，
 *   用户看到的就是"随便哪个目录都建不了"。这里改成按 g_letter 直接问 drive64（盘自己的只读位），
 *   与 fs64 的"当前卷"解耦，并顺手把 g_ro 纠正回真值。 */
static bool exp_recompute_ro64(void) {
    if (g_mode != 1) return g_ro;
    const int di = g_letter ? drive64_by_letter64(g_letter) : -1;
    if (di < 0) return g_ro;
    DriveInfo64 d;
    if (drive64_info64(di, &d) != 0) return g_ro;
    g_ro = d.readonly ? true : false;
    return g_ro;
}

static void exp_edit_begin(int mode, int item) {   // 进入内联编辑（重命名 / 新建文件夹）
    if (g_mode != 1) { exp_msg(gui64_tr("Not in a folder", "不在文件夹里")); return; }
    if (exp_recompute_ro64()) { exp_roact("rename/mkdir"); return; }   // ★ 每次重取，不信缓存
    // ★ v0.12.13：默认名不再是空串 —— 空串一定会被 name_ok_pure 拒（len<=0），
    //   用户看到的就是"点了新建文件夹、什么都没发生"。现在预填 + 全选，回车直接成功，敲字直接替换。
    g_edit_selall = 0;
    if (mode == EXP_EDIT_RENAME) {
        if (item < 0 || item >= g_items || item >= EXP_MAX_ITEMS) { exp_msg(gui64_tr("Nothing selected", "没有选中任何项")); return; }
        e_strcpy(g_edit_buf, g_ents[item].name, (int)sizeof(g_edit_buf));
        g_edit_item = item;
    } else if (mode == EXP_EDIT_MKFILE) {
        e_strcpy(g_edit_buf, gui64_tr("NewFile.txt", "新建文本文件.txt"), (int)sizeof(g_edit_buf));
        g_edit_item = -1;
        g_edit_selall = 1;
    } else {
        e_strcpy(g_edit_buf, gui64_tr("NewFolder", "新建文件夹"), (int)sizeof(g_edit_buf));
        g_edit_item = -1;
        g_edit_selall = 1;
    }
    g_edit_len = e_strlen(g_edit_buf);                 // ★ v0.12.13：长度按**预填后的缓冲**算（原来是空串 -> 0）
    g_edit_mode = mode;
    exp_msg(mode == EXP_EDIT_RENAME ? gui64_tr("Type a new name, Enter = OK, Esc = cancel",
                                              "输入新名字，回车确认，Esc 取消")
                     : (mode == EXP_EDIT_MKFILE
                        ? gui64_tr("Type a file name (e.g. note.txt), Enter = OK, Esc = cancel",
                                   "输入文件名（例如 note.txt），回车确认，Esc 取消")
                        : gui64_tr("Type a folder name, Enter = OK, Esc = cancel",
                                   "输入文件夹名字，回车确认，Esc 取消")));
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_edit_cancel() {
    g_edit_mode = EXP_EDIT_NONE;
    g_edit_item = -1;
    g_edit_len = 0;
    g_edit_buf[0] = 0;
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
    g_edit_selall = 0;                                 // ★ v0.12.13：取消编辑时"全选"状态一起作废
}
static void exp_edit_commit() {                    // 回车：按模式落到盘上
    if (g_edit_mode == EXP_EDIT_NONE) return;
    const int mode = g_edit_mode;
    const int item = g_edit_item;
    char nm[VFS64_NAME_MAX + 1];
    e_strcpy(nm, g_edit_buf, (int)sizeof(nm));
    g_edit_mode = EXP_EDIT_NONE;
    g_edit_item = -1;
    // ★ v0.12.13：校验口径与 kernel/vfs64.cpp 的 name_valid 一致（UTF-8 + 内部空格）；提示语跟着改，
    //   不再对用户说"不能含空格"这种已经不成立的话。
    if (!name_ok_pure(nm, g_edit_len)) {          // 长度 1..31 B、合法 UTF-8、允许内部空格、不含 '/'
        exp_msg(gui64_tr("Bad name (1..31 bytes, no '/', no leading/trailing space)",
                         "名字不合法（1..31 字节，不能含 /，首尾不能是空格）"));
        if (mode == EXP_EDIT_RENAME && item >= 0 && item < EXP_MAX_ITEMS) exp_log_rename(g_ents[item].name, nm, 1);
        if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
        return;
    }
    if (mode == EXP_EDIT_RENAME) {
        if (item < 0 || item >= g_items || item >= EXP_MAX_ITEMS) { exp_edit_cancel(); return; }
        char full[VFS64_PATH_MAX];
        exp_build_path(full, (int)sizeof(full), g_path, g_ents[item].name);
        const int rc = fs64_rename64(-1, full, nm);
        exp_log_rename(g_ents[item].name, nm, rc == 0 ? 0 : 1);
        exp_msg(rc == 0 ? gui64_tr("Renamed", "已重命名")
                        : gui64_tr("Rename failed (name exists or volume error)", "重命名失败（重名或卷错误）"));
    } else {
        const int vol = exp_ensure_volume();
        if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
        char uniq[VFS64_NAME_MAX + 1];
        if (exp_unique_name(uniq, (int)sizeof(uniq), vol, g_path, nm) != 0) {
            exp_log_mkdir(nm, 1);
            exp_msg(gui64_tr("Too many name conflicts", "同名冲突太多"));
            return;
        }
        char full[VFS64_PATH_MAX];
        exp_build_path(full, (int)sizeof(full), g_path, uniq);
        if (mode == EXP_EDIT_MKFILE) {
            // ★★ v0.11.1：新建**文本文件** —— 真调 VimtuFS2 的 create（0 字节文件），
            //   不是只改内存。打点与 mkdir 分开（[UI] explorer mkfile），验收可以据此断言"真落盘"。
            const int rc = fs64_create64(vol, full);
            dbg64_line_begin64();
            dbg64_str("[UI] explorer mkfile path=");
            dbg64_str(full);
            dbg64_str(" rc=");
            dbg64_dec((uint64_t)(uint32_t)rc);
            dbg64_nl();
            dbg64_line_end64();
            exp_msg(rc == 0 ? gui64_tr("File created", "已新建文本文件")
                            : gui64_tr("Cannot create file", "无法新建文件"));
        } else {
            const int rc = fs64_mkdir64(vol, full);
            exp_log_mkdir(full, rc == 0 ? 0 : 1);
            exp_msg(rc == 0 ? gui64_tr("Folder created", "已新建文件夹")
                            : gui64_tr("Cannot create folder", "无法新建文件夹"));
        }
    }
    exp_refresh_dir();
}
// ==================== ★ v0.11.6：回收站（删除的第二条真实语义）====================
// 为什么改：旧版两段式确认之后直接 fs64_unlink64 —— 文件当场就没了，手滑一次无法挽回
//   （用户 2026-11-25 的原话："右键删除后能进回收站，防止误删"）。现在的语义分成两条：
//     * 普通文件夹里删除 = **移入回收站**（trash64_put64：同卷改名进 /Recycle，一个字节都没动）；
//     * 回收站里删除 = **永久删除**（同卷有界递归真删），并且仍然要两段式确认。
// 视图判据只有一条：**当前路径 == /Recycle**（不另设"模式位"）—— 这样导航/历史栈/后退/刷新
//   全部自动正确，不用在每个回调里同步一个枚举。
// 顺带解决的旧边界：**非空目录现在能删了**（进回收站只是一次改名，与内容多少无关）；
//   真正的"递归删除"只发生在回收站的永久删除上（有界：深度 <= 4、条目 <= 96）。
#define EXP_DEL_KIND_NONE  0
#define EXP_DEL_KIND_TRASH 1                     // 删除 -> 回收站
#define EXP_DEL_KIND_PURGE 2                     // 回收站里永久删除
#define EXP_DEL_KIND_EMPTY 3                     // 清空回收站
static bool exp_trash_mode() { return (g_mode == 1) && e_streq(g_path, TRASH64_DIR); }
static int exp_trash_vol() {
    const int v = exp_ensure_volume();
    return (v >= 0) ? v : fs64_current_vol64();
}
// 导航到回收站（从"此电脑"页也能进：先落到一个可浏览的卷上）
static void exp_trash_enter() {
    char letter = g_letter;
    if (g_mode != 1 || !letter) {
        letter = 0;
        const int di = drive64_by_letter64('C');
        DriveInfo64 d;
        if (di >= 0 && drive64_info64(di, &d) == 0 && d.browsable) letter = 'C';
        if (!letter) {
            for (int i = 0; i < g_drive_n; i++)
                if (g_drives[i].browsable && g_drives[i].letter) { letter = g_drives[i].letter; break; }
        }
        if (!letter) { exp_msg(gui64_tr("No browsable volume for a Recycle Bin", "没有可用于回收站的卷")); return; }
        if (exp_enter_drive_letter(letter) != 0) return;
    }
    const int vol = exp_trash_vol();
    if (vol >= 0) (void)trash64_init64(vol);          // 幂等：目录不在就建
    exp_nav_to(1, letter, TRASH64_DIR);
    dbg64_line_begin64();
    dbg64_str("[TRASH64] view open vol=");
    dbg64_dec((uint64_t)(uint32_t)(vol < 0 ? 0 : vol));
    dbg64_str(" items=");
    dbg64_dec((uint64_t)(uint32_t)(g_items > 0 ? g_items : 0));
    dbg64_str(" path=");
    dbg64_str(g_path);
    dbg64_nl();
    dbg64_line_end64();
}
// 恢复选中项：逐条搬回原路径（目标已存在/原父目录没了就如实失败，绝不覆盖）
static void exp_trash_restore() {
    const int vol = exp_trash_vol();
    if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    if (sel_count() <= 0) { exp_msg(gui64_tr("Nothing selected", "没有选中任何项")); return; }
    int ok = 0, bad = 0;
    char first_why[24];
    first_why[0] = 0;
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
        if (!sel_has(i)) continue;
        const char* why = "";
        if (trash64_restore64(vol, g_ents[i].name, &why) == 0) ok++;
        else { bad++; if (!first_why[0]) e_strcpy(first_why, why ? why : "?", (int)sizeof(first_why)); }
    }
    char m[80];
    if (ok > 0) {
        e_strcpy(m, gui64_tr("Restored ", "已恢复 "), (int)sizeof(m));
        { char t[8]; u2s(t, (uint64_t)ok); e_strcat(m, t, (int)sizeof(m)); }
        e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
        if (bad > 0) {
            e_strcat(m, gui64_tr(" (some failed: ", "（有失败："), (int)sizeof(m));
            e_strcat(m, first_why, (int)sizeof(m));
            e_strcat(m, ")", (int)sizeof(m));
        }
    } else {
        e_strcpy(m, gui64_tr("Restore failed: ", "恢复失败："), (int)sizeof(m));
        e_strcat(m, first_why[0] ? first_why : "?", (int)sizeof(m));
    }
    exp_msg(m);
    exp_refresh_dir();
}
// 打开原位置（右键"打开原位置"）：把资源管理器开到它原来所在的目录
static void exp_trash_open_orig(int item) {
    const int vol = exp_trash_vol();
    char orig[VFS64_PATH_MAX], dir[VFS64_PATH_MAX];
    if (vol < 0 || item < 0 || item >= g_items || item >= EXP_MAX_ITEMS) return;
    if (trash64_orig_of64(vol, g_ents[item].name, orig, (int)sizeof(orig)) != 0) {
        exp_msg(gui64_tr("Original location unknown", "不知道它原来在哪"));
        return;
    }
    path_parent_pure(orig, dir, (int)sizeof(dir));
    if (!dir[0]) e_strcpy(dir, "/", (int)sizeof(dir));
    explorer64_open_path64(dir, g_letter);
}
static void exp_delete_now();                     // 前向声明（两段式确认的第二段）
static void exp_trash_purge_now();
static void exp_trash_empty_now();
// 删除请求：普通文件夹 -> 进回收站；回收站里 -> 永久删除（两段式确认，10 秒窗口）
static void exp_delete_request() {
    if (g_mode != 1) { exp_msg(gui64_tr("Not in a folder", "不在文件夹里")); return; }
    if (g_ro) { exp_roact("delete"); return; }        // ★ 只读卷（FAT32）上不能删除
    if (sel_count() <= 0) { exp_msg(gui64_tr("Nothing selected", "没有选中任何项")); return; }
    if (exp_trash_mode()) {                           // 回收站里按 Delete = 永久删除
        if (g_del_confirm == EXP_DEL_KIND_PURGE && (int32_t)(ticks64() - g_del_confirm_tick) < 0) {
            g_del_confirm = EXP_DEL_KIND_NONE;
            exp_trash_purge_now();
            return;
        }
        g_del_confirm = EXP_DEL_KIND_PURGE;
        g_del_confirm_tick = ticks64() + ms_to_ticks64(10000);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer delete confirm n=");
        dbg64_dec((uint64_t)sel_count());
        dbg64_str(" path=");
        for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
            if (!sel_has(i)) continue;
            dbg64_str(g_ents[i].name);
            break;
        }
        dbg64_str(" (permanent)");
        dbg64_nl();
        dbg64_line_end64();
        exp_msg(gui64_tr("Press Delete again to delete permanently (10s)", "再按一次 Delete 永久删除（10 秒内有效）"));
        return;
    }
    if (g_del_confirm == EXP_DEL_KIND_TRASH && (int32_t)(ticks64() - g_del_confirm_tick) < 0) {
        g_del_confirm = EXP_DEL_KIND_NONE;
        exp_delete_now();
        return;
    }
    g_del_confirm = EXP_DEL_KIND_TRASH;
    g_del_confirm_tick = ticks64() + ms_to_ticks64(10000);
    // 打点：两段式的第一段（表明这次按 Delete 只提示、什么都没删；验收据此断言"没假装成功"）
    dbg64_line_begin64();
    dbg64_str("[UI] explorer delete confirm n=");
    dbg64_dec((uint64_t)sel_count());
    dbg64_str(" path=");
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
        if (!sel_has(i)) continue;
        char full[VFS64_PATH_MAX];
        exp_build_path(full, (int)sizeof(full), g_path, g_ents[i].name);
        dbg64_str(full);
        break;
    }
    dbg64_str(" (to-recycle)");
    dbg64_nl();
    dbg64_line_end64();
    exp_msg(gui64_tr("Press Delete again to move to Recycle Bin (10s)", "再按一次 Delete 移入回收站（10 秒内有效）"));
}
static void exp_delete_now() {
    const int vol = exp_ensure_volume();
    if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    if (g_ro) { exp_roact("delete"); return; }        // 防御：只读卷的删除在这里也被拦（UI 已置灰）
    int done = 0, refused = 0;
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
        if (!sel_has(i)) continue;
        const Fs64Dirent64* d = &g_ents[i];
        char full[VFS64_PATH_MAX];
        exp_build_path(full, (int)sizeof(full), g_path, d->name);
        char moved[TRASH64_NAME_MAX + 1];
        const int rc = trash64_put64(vol, full, moved, (int)sizeof(moved));
        exp_log_delete(full, d->type == VFS64_TYPE_DIR ? "dir" : "file",
                       rc == 0 ? 0 : 1, rc == 0 ? "" : "trash-failed");
        if (rc == 0) done++; else refused++;
    }
    if (done > 0) {
        char m[80];
        e_strcpy(m, gui64_tr("Moved to Recycle Bin: ", "已移入回收站："), (int)sizeof(m));
        { char t[8]; u2s(t, (uint64_t)done); e_strcat(m, t, (int)sizeof(m)); }
        e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
        if (refused > 0) e_strcat(m, gui64_tr(" (some failed)", "（有失败）"), (int)sizeof(m));
        exp_msg(m);
    }
    exp_refresh_dir();
}
// 永久删除（回收站里）：第一段只提示，10 秒内第二次才真删
static void exp_trash_purge_request() {
    if (g_ro) { exp_roact("delete"); return; }
    if (sel_count() <= 0) { exp_msg(gui64_tr("Nothing selected", "没有选中任何项")); return; }
    if (g_del_confirm == EXP_DEL_KIND_PURGE && (int32_t)(ticks64() - g_del_confirm_tick) < 0) {
        g_del_confirm = EXP_DEL_KIND_NONE;
        exp_trash_purge_now();
        return;
    }
    g_del_confirm = EXP_DEL_KIND_PURGE;
    g_del_confirm_tick = ticks64() + ms_to_ticks64(10000);
    dbg64_line_begin64();
    dbg64_str("[TRASH64] purge ask n=");
    dbg64_dec((uint64_t)sel_count());
    dbg64_str(" confirm=1");
    dbg64_nl();
    dbg64_line_end64();
    exp_msg(gui64_tr("Press again to delete permanently (10s)", "再按一次永久删除（10 秒内有效）"));
}
static void exp_trash_purge_now() {
    const int vol = exp_trash_vol();
    if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    int ok = 0, bad = 0;
    char first_why[24];
    first_why[0] = 0;
    for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
        if (!sel_has(i)) continue;
        int f = 0, d = 0;
        const char* why = "";
        if (trash64_purge64(vol, g_ents[i].name, &f, &d, &why) == 0) ok++;
        else { bad++; if (!first_why[0]) e_strcpy(first_why, why ? why : "?", (int)sizeof(first_why)); }
    }
    char m[96];
    if (ok > 0) {
        e_strcpy(m, gui64_tr("Permanently deleted ", "已永久删除 "), (int)sizeof(m));
        { char t[8]; u2s(t, (uint64_t)ok); e_strcat(m, t, (int)sizeof(m)); }
        e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
        if (bad > 0) {
            e_strcat(m, gui64_tr(" (failed: ", "（失败："), (int)sizeof(m));
            e_strcat(m, first_why, (int)sizeof(m));
            e_strcat(m, ")", (int)sizeof(m));
        }
    } else {
        e_strcpy(m, gui64_tr("Permanent delete failed: ", "永久删除失败："), (int)sizeof(m));
        e_strcat(m, first_why[0] ? first_why : "?", (int)sizeof(m));
    }
    exp_msg(m);
    exp_refresh_dir();
}
// 清空回收站：同样两段式（一次删掉所有条目，误点的代价最大）
static void exp_trash_empty_request() {
    if (g_ro) { exp_roact("delete"); return; }
    if (g_items <= 0) { exp_msg(gui64_tr("Recycle Bin is already empty", "回收站已经是空的")); return; }
    if (g_del_confirm == EXP_DEL_KIND_EMPTY && (int32_t)(ticks64() - g_del_confirm_tick) < 0) {
        g_del_confirm = EXP_DEL_KIND_NONE;
        exp_trash_empty_now();
        return;
    }
    g_del_confirm = EXP_DEL_KIND_EMPTY;
    g_del_confirm_tick = ticks64() + ms_to_ticks64(10000);
    dbg64_line_begin64();
    dbg64_str("[TRASH64] empty ask items=");
    dbg64_dec((uint64_t)(g_items > 0 ? g_items : 0));
    dbg64_str(" confirm=1");
    dbg64_nl();
    dbg64_line_end64();
    exp_msg(gui64_tr("Press again to empty the Recycle Bin (10s)", "再按一次清空回收站（10 秒内有效）"));
}
static void exp_trash_empty_now() {
    const int vol = exp_trash_vol();
    if (vol < 0) { exp_msg(gui64_tr("Volume not available", "卷不可用")); return; }
    int fail = 0;
    const int n = trash64_empty64(vol, &fail);
    char m[80];
    e_strcpy(m, gui64_tr("Recycle Bin emptied: ", "已清空回收站："), (int)sizeof(m));
    { char t[8]; u2s(t, (uint64_t)(n > 0 ? n : 0)); e_strcat(m, t, (int)sizeof(m)); }
    e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
    if (fail > 0) e_strcat(m, gui64_tr(" (some failed)", "（有失败）"), (int)sizeof(m));
    exp_msg(m);
    exp_refresh_dir();
}
// 属性：数据全从 fs64_stat64 来（名称/类型/大小/修改日期/所在卷；FAT 卷的日期也是同一编码），
// 画成内容区里的小面板 + 打点。
static void exp_props_show(int item) {
    char full[VFS64_PATH_MAX];
    char nm[48];
    if (item >= 0 && item < g_items && item < EXP_MAX_ITEMS) {
        exp_build_path(full, (int)sizeof(full), g_path, g_ents[item].name);
        e_strcpy(nm, g_ents[item].name, (int)sizeof(nm));
    } else {                                            // 空白处属性 = 当前目录自己
        e_strcpy(full, g_path, (int)sizeof(full));
        path_last_seg_pure(g_path, nm, (int)sizeof(nm));
        if (!nm[0]) e_strcpy(nm, "/", (int)sizeof(nm));
    }
    Fs64Stat64 info;
    if (fs64_stat64(-1, full, &info) != 0) {
        exp_msg(gui64_tr("Cannot read properties", "读不到属性"));
        exp_log_props(nm, "unknown", 0, "-", g_letter);
        return;
    }
    e_strcpy(g_props_name, nm, (int)sizeof(g_props_name));
    e_strcpy(g_props_kind, (info.type == VFS64_TYPE_DIR) ? "dir" : vfs64_kind_str64(info.kind),
             (int)sizeof(g_props_kind));
    if (info.type == VFS64_TYPE_DIR) e_strcpy(g_props_size, "-", (int)sizeof(g_props_size));
    else fmt_bytes64(info.size, g_props_size, (int)sizeof(g_props_size));
    fmt_mtime64(info.mtime, g_props_mtime, (int)sizeof(g_props_mtime));
    g_props_vol[0] = g_letter ? g_letter : '?';
    g_props_vol[1] = ':';
    g_props_vol[2] = 0;
    e_strcpy(g_props_path, full, (int)sizeof(g_props_path));
    // ★ v0.11.6：回收站里的条目，属性面板的"路径"给**原位置**（用户最想知道它原来在哪；
    //   条目自己现在的物理位置 /Recycle/x 反而没有信息量）。
    if (g_trash && item >= 0) {
        char orig[VFS64_PATH_MAX];
        const int tv = exp_ensure_volume();
        if (tv >= 0 && trash64_orig_of64(tv, g_ents[item].name, orig, (int)sizeof(orig)) == 0)
            e_strcpy(g_props_path, orig, (int)sizeof(g_props_path));
    }
    g_props_open = 1;
    exp_log_props(g_props_name, g_props_kind, info.type == VFS64_TYPE_DIR ? 0 : info.size,
                  g_props_mtime, g_props_vol[0]);
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

// ==================== ★ 批次 J：右键菜单（打开/复制/剪切/重命名/删除/属性 或 新建/粘贴/刷新/属性）====
static int exp_ctx_count() { return g_ctx_blank ? EXP_CTX_BLANK_N : EXP_CTX_ITEM_N; }
static int exp_ctx_height() { return exp_ctx_count() * EXP_CTX_ITEM_H + 4; }
static const char* exp_ctx_label(int k) {
    // ★ v0.11.6：回收站里的右键菜单 —— 条目菜单 6 项全换成"回收站语言"（几何/行数一字不改，
    //   既有验收脚本按菜单矩形和行高定位，因此照旧）。
    if (g_trash) {
        if (g_ctx_blank) {
            if (k == 0) return gui64_tr("Empty Recycle Bin", "清空回收站");
            if (k == 3) return gui64_tr("Refresh", "刷新");
            if (k == 4) return gui64_tr("Properties", "属性");
            return gui64_tr("Restore", "恢复");      // k == 1/2：置灰的两个占位（对齐行高）
        }
        if (k == 0) return gui64_tr("Restore", "恢复");
        if (k == 1) return gui64_tr("Delete permanently", "永久删除");
        if (k == 2) return gui64_tr("Open original location", "打开原位置");
        if (k == 3) return gui64_tr("Properties", "属性");
        if (k == 4) return gui64_tr("Refresh", "刷新");
        return gui64_tr("Empty Recycle Bin", "清空回收站");
    }
    if (g_ctx_blank) {
        if (k == 0) return gui64_tr("NewFolder", "新建文件夹");
        if (k == 1) return gui64_tr("New text file", "新建文本文件");
        if (k == 2) return gui64_tr("Paste", "粘贴");
        if (k == 3) return gui64_tr("Refresh", "刷新");
        return gui64_tr("Properties", "属性");
    }
    if (k == 0) return gui64_tr("Open", "打开");
    if (k == 1) return gui64_tr("Copy", "复制");
    if (k == 2) return gui64_tr("Cut", "剪切");
    if (k == 3) return gui64_tr("Rename", "重命名");
    if (k == 4) return gui64_tr("Delete", "删除");
    return gui64_tr("Properties", "属性");
}
static bool exp_ctx_enabled(int k) {              // 与工具栏按钮同一套置灰规则
    // ★ v0.12.13：判置灰前**现算**只读位（缺陷 #1 的"置灰陷阱"）。
    //   根因：g_ro 只在 exp_refresh_dir()/exp_edit_begin() 里重算；一旦"界面上的目录所属卷"与
    //   "上次刷新时问过的卷"不一致（切过盘、终端换过卷、先看了 D:），g_ro 就是上一次的结论 ——
    //   菜单里的"新建文件夹"被**陈旧的只读位**置灰，点了只回一句"该操作当前不可用"，
    //   跟盘上到底能不能建毫无关系。菜单的绘制与点击判定都走本函数，所以在入口处纠正一次即可。
    (void)exp_recompute_ro64();
    // ★ v0.11.6：回收站菜单的可用性（只读卷上恢复/永久删除/清空一律置灰）
    if (g_trash) {
        if (g_ctx_blank) return (k == 0) && (g_items > 0) && !g_ro;   // 清空
        if (g_ro) return false;
        if (k == 0) return sel_count() > 0;                            // 恢复
        if (k == 1) return sel_count() > 0;                            // 永久删除
        if (k == 2) return sel_count() > 0;                            // 打开原位置
        return true;                                                   // 属性/刷新/清空
    }
    if (g_ctx_blank) {
        if (g_ro) {                                  // ★ 只读卷：空白菜单只有"刷新/属性"可用
            if (k == 2) return false;                // 粘贴
            if (k == 0) return false;                // 新建文件夹
            if (k == 1) return false;                // 新建文本文件
            return true;
        }
        if (k == 2) return g_clip_op != 0 && g_clip_n > 0;   // 粘贴
        return true;
    }
    if (g_ro) return (k == 1) && sel_count() > 0;    // ★ 只读卷：条目菜单里只有"复制"可用
    if (k == 1) return sel_count() > 0;           // 复制
    if (k == 2) return sel_count() > 0;           // 剪切
    if (k == 3 || k == 4) return sel_count() > 0; // 重命名/删除
    return true;                                  // 打开/属性：右键点中的那一项总是可以
}
static void exp_ctx_close() {
    if (!g_ctx_open) return;
    g_ctx_open = 0;
    g_ctx_hover = -1;
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_ctx_open_at(int cx, int cy, int blank, int item) {
    g_ctx_blank = blank ? 1 : 0;
    g_ctx_item = blank ? -1 : item;
    g_ctx_n = exp_ctx_count();
    int x = cx, y = cy;
    const int h = exp_ctx_height();
    if (x + EXP_CTX_W > EXP_CONTENT_X + exp_content_w64() - 2) x = EXP_CONTENT_X + exp_content_w64() - 2 - EXP_CTX_W;
    if (y + h > EXP_CONTENT_Y + exp_content_h64() - 2) y = EXP_CONTENT_Y + exp_content_h64() - 2 - h;
    if (x < EXP_CONTENT_X) x = EXP_CONTENT_X;
    if (y < EXP_CONTENT_Y) y = EXP_CONTENT_Y;
    g_ctx_x = x;
    g_ctx_y = y;
    g_ctx_hover = -1;
    g_ctx_open = 1;
    exp_log_ctxmenu(g_ctx_n, g_ctx_blank);
    dbg64_line_begin64();                           // 菜单矩形（验收按它定位像素；与上面那行分开，格式互不影响）
    dbg64_str("[UI] explorer ctxmenu rect x=");
    dbg64_dec((uint64_t)x);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)y);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)EXP_CTX_W);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)h);
    dbg64_nl();
    dbg64_line_end64();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_ctx_activate(int k) {              // 菜单项动作（k = 下标）
    const int blank = g_ctx_blank;
    const int item = g_ctx_item;
    exp_ctx_close();
    // ★ v0.11.6：回收站菜单的动作分派（与上面的文案/置灰表一一对应）
    if (g_trash) {
        if (blank) {
            if (k == 0) exp_trash_empty_request();
            else if (k == 3) { exp_refresh_dir(); exp_msg(gui64_tr("Refreshed", "已刷新")); }
            else if (k == 4) exp_props_show(-1);
            return;
        }
        if (k == 0) exp_trash_restore();
        else if (k == 1) exp_trash_purge_request();
        else if (k == 2) exp_trash_open_orig(item);
        else if (k == 3) exp_props_show(item);
        else if (k == 4) { exp_refresh_dir(); exp_msg(gui64_tr("Refreshed", "已刷新")); }
        else exp_trash_empty_request();
        return;
    }
    if (blank) {
        if (k == 0) exp_edit_begin(EXP_EDIT_MKDIR, -1);
        else if (k == 1) exp_edit_begin(EXP_EDIT_MKFILE, -1);
        else if (k == 2) exp_paste();
        else if (k == 3) { exp_refresh_dir(); exp_msg(gui64_tr("Refreshed", "已刷新")); }
        else exp_props_show(-1);
        return;
    }
    if (k == 0) exp_open_item(item);
    else if (k == 1) exp_clip_set(1);
    else if (k == 2) exp_clip_set(2);
    else if (k == 3) exp_edit_begin(EXP_EDIT_RENAME, item);
    else if (k == 4) exp_delete_request();
    else exp_props_show(item);
}

// ==================== ★ P8：选择应用打开（无法直接打开的文件）====================
// 触发：双击/回车一个**不能直接运行/打开**的文件（exp_assoc == ASSOC_NONE —— 未知扩展名 / .exe / 二进制…）。
// 数据源（复用既有清单，不新建表）：**session64 的应用表** —— 外壳按 gui64.h 的 APP_ID_* 登记的那一份
//   （session64_app_ok64/app_name64），与开始菜单/设置里的应用清单是同一个来源。
// 启动路径（复用既有，不新写执行器）：
//   （1）内容可跑（VAP64/ELF）-> app64_run_any64()（elf64_run64/app64_launch64 的自动分派，终端 `run` 同一条）；
//   （2）文本 -> 既有只读预览窗口 exp_open_preview()；
//   （3）.exe/Windows PE（扩展名或 MZ 头）-> **明确"打开失败"**：VimtuOS 无法运行 Windows 可执行文件；
//   （4）其它二进制 -> 如实"打开失败：没有能打开此类型的应用"。
// 绝不静默失败、绝不 PANIC：每一步都有 [UI] explorer openwith … 打点 + 面板里的一行红字。
// 视觉（Token）：gfx64_shadow64 双层阴影 + gfx64_fill_round64 半透明面板（THEME64_A_POP）+ 圆角描边。
// ★ 第二十七批：9 -> 10。这是"打开方式"面板**数组的大小**（g_ow_ids / g_ow_lab），
//   也是遍历时的条数闸门（`exp_openwith_begin` 里 `g_ow_n < EXP_OW_LIST_MAX`）。
//   补上记事本后 session64 表有 10 条，若不跟着改，第 10 项会被**静默截断**（面板里看不到记事本）。
//   ⚠ 这两张表别混：这里是 **session64 面板清单**，不是开始菜单的注册表（app64 / /apps/*.lnk）。
#define EXP_OW_LIST_MAX 10
static int  g_ow_dlg = 0;                              // 1 = 对话框打开
static char g_ow_name[VFS64_NAME_MAX + 1] = {0};
static char g_ow_path[VFS64_PATH_MAX] = {0};
static char g_ow_msg[96] = {0};                        // 失败提示（空 = 没有）
static int  g_ow_ids[EXP_OW_LIST_MAX] = {0};           // 应用 id（来自 session64 应用表）
static char g_ow_lab[EXP_OW_LIST_MAX][28] = {{0}};     // 显示名（同上）
static int  g_ow_n = 0;
static int  g_ow_sel = 0;
static int  g_ow_hover = -1;
static uint32_t g_ow_kind = 0;                         // 打开时的 VFS64_KIND_*（fs64 的判定，直接用）
static int ow_w(void) { return 440; }
static int ow_h(void) { const int n = (g_ow_n > 0) ? g_ow_n : 1; return 74 + n * 26 + 58; }
static int ow_x(void) { return EXP_CONTENT_X + (exp_content_w64() - ow_w()) / 2; }
static int ow_y(void) { const int v = EXP_CONTENT_Y + (exp_content_h64() - ow_h()) / 3; return v > EXP_CONTENT_Y ? v : EXP_CONTENT_Y; }
static void ow_btn_rect(int which, int* bx, int* by, int* bw, int* bh) {
    const int w = 92, h = 26;
    const int y = ow_y() + ow_h() - h - 12;
    *bw = w; *bh = h; *by = y;
    *bx = (which == 0) ? (ow_x() + ow_w() - 2 * w - 20) : (ow_x() + ow_w() - w - 12);
}
// 扩展名是不是 Windows 可执行（大小写不敏感；只看这一段，不做别的解释）
static bool ow_ext_win(const char* n) {
    static const char* k[] = { "exe", "dll", "sys", "msi", "bat", "cmd", "com", "scr", "ocx" };
    int len = e_strlen(n);
    int dot = -1;
    for (int i = len - 1; i > 0; i--) if (n[i] == '.') { dot = i; break; }
    if (dot < 0) return false;
    const char* e = n + dot + 1;
    for (unsigned kk = 0; kk < sizeof(k) / sizeof(k[0]); kk++) {
        const char* p = k[kk];
        int i = 0;
        for (; p[i] && e[i]; i++) {
            char c = e[i];
            if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
            if (c != p[i]) break;
        }
        if (p[i] == 0 && e[i] == 0) return true;
    }
    return false;
}
static void exp_openwith_begin(int item) {
    if (item < 0 || item >= g_items || item >= EXP_MAX_ITEMS) return;
    e_strcpy(g_ow_name, g_ents[item].name, (int)sizeof(g_ow_name));
    exp_build_path(g_ow_path, (int)sizeof(g_ow_path), g_path, g_ents[item].name);
    g_ow_msg[0] = 0;
    g_ow_n = 0;
        // ★ 第二十七批：上界从 `SESS64_APPS_MAX` 改成 **`SESS64_APP_ID_MAX`** ——
        //   这里遍历的是**应用 id**（1..最大 id），不是"表项数"。两个宏现在都是 10，
        //   但语义不同（见 kernel/session64.h 的注释）：将来加应用时要分别看。
        for (int id = 1; id <= SESS64_APP_ID_MAX && g_ow_n < EXP_OW_LIST_MAX; id++) {
        if (!session64_app_ok64(id)) continue;
        g_ow_ids[g_ow_n] = id;
        e_strcpy(g_ow_lab[g_ow_n], session64_app_name64(id), (int)sizeof(g_ow_lab[0]));
        g_ow_n++;
    }
    g_ow_sel = 0;
    g_ow_kind = g_ents[item].kind;
    g_ow_hover = -1;
    g_ow_dlg = 1;
    dbg64_line_begin64();
    dbg64_str("[UI] explorer openwith name=");
    dbg64_str(g_ow_name);
    dbg64_str(" kind=");
    dbg64_str(vfs64_kind_str64(g_ents[item].kind));
    dbg64_str(" apps=");
    dbg64_dec((uint64_t)g_ow_n);
    dbg64_str(" (cannot be opened directly: choose an application)");
    dbg64_nl();
    dbg64_line_end64();
    for (int i = 0; i < g_ow_n; i++) {                  // 清单本身也是证据（验收按这些行核对）
        dbg64_line_begin64();
        dbg64_str("[UI] explorer openwith app idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" id=");
        dbg64_dec((uint64_t)g_ow_ids[i]);
        dbg64_str(" name=");
        dbg64_str(g_ow_lab[i]);
        dbg64_nl();
        dbg64_line_end64();
    }
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_openwith_close(const char* why) {
    g_ow_dlg = 0;
    dbg64_line_begin64();
    dbg64_str("[UI] explorer openwith close why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
// 面板里的失败提示（同时把原文打进串口 —— 验收两条都有）
static void exp_openwith_fail(const char* name, int app_id, const char* reason, const char* msg) {
    e_strcpy(g_ow_msg, msg, (int)sizeof(g_ow_msg));
    dbg64_line_begin64();
    dbg64_str("[UI] explorer openwith FAILED name=");
    dbg64_str(name ? name : "?");
    dbg64_str(" app=");
    dbg64_dec((uint64_t)(app_id >= 0 ? (uint32_t)app_id : 0u));
    dbg64_str(" reason=");
    dbg64_str(reason ? reason : "?");
    dbg64_nl();
    dbg64_line_end64();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
// 选中一个应用 -> 打开（返回 0 = 真的打开了；-1 = 打开失败，提示留在面板里）
static int exp_openwith_commit(void) {
    if (!g_ow_dlg || g_ow_n <= 0) return -1;
    const int app_id = g_ow_ids[g_ow_sel];
    const char* app_name = g_ow_lab[g_ow_sel];
    // ---- 头 8 字节（判定 Windows PE / VAP64 / ELF 用；读不到就按扩展名走）----
    uint8_t hdr[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t got = 0;
    (void)fs64_read_range64(-1, g_ow_path, 0, hdr, 8, &got);
    const bool mz = (got >= 2 && hdr[0] == 'M' && hdr[1] == 'Z');
    const bool vap = (got >= 8 && hdr[0] == 'V' && hdr[1] == 'A' && hdr[2] == 'P' && hdr[3] == '6' && hdr[4] == '4');
    const bool elf = (got >= 4 && hdr[0] == 0x7F && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F');
    // ---- （3）Windows PE：**明确打开失败**（扩展名或 MZ 头都算）----
    if (ow_ext_win(g_ow_name) || mz) {
        exp_openwith_fail(g_ow_name, app_id, "win-pe",
                          gui64_tr("Open failed: VimtuOS cannot run Windows executables",
                                   "打开失败：VimtuOS 无法运行 Windows 可执行文件"));
        exp_msg(gui64_tr("Open failed: not a VimtuOS executable", "打开失败：不是 VimtuOS 能运行的程序"));
        return -1;
    }
    // ---- （1）内容可跑：走既有启动路径（app64_run_any64 = VAP64/ELF 自动分派）----
    if (vap || elf) {
        const int rc = app64_run_any64(g_ow_path);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer openwith run name=");
        dbg64_str(g_ow_name);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)app_id);
        dbg64_str(" appname=");
        dbg64_str(app_name);
        dbg64_str(" rc=");
        dbg64_dec((uint64_t)(rc < 0 ? 0xFFFFFFFFu : (uint32_t)rc));
        dbg64_str(" (existing launch path: app64_run_any64)");
        dbg64_nl();
        dbg64_line_end64();
        if (rc == 0) {
            exp_openwith_close("ran");
            exp_msg(gui64_tr("Opened with the chosen application", "已用选中的应用打开"));
            return 0;
        }
        exp_openwith_fail(g_ow_name, app_id, "run-failed",
                          gui64_tr("Open failed: the program could not be started",
                                   "打开失败：程序没能跑起来"));
        return -1;
    }
    // ---- （2）文本：★ 第二十四批 —— 与双击同一个开关（EXP_TEXT_RING3），走 ring-3 记事本；
    //      撤成 0 或真进程拉不起来时，回落到既有只读预览窗口（老路一字未删）。
    const uint32_t nm_kind = vfs64_kind_by_name64(VFS64_TYPE_FILE, g_ow_name, (uint32_t)e_strlen(g_ow_name));
    if (g_ow_kind == VFS64_KIND_TEXT || nm_kind == VFS64_KIND_TEXT) {
#if EXP_TEXT_RING3
        {
            const int tpid = exp_route_spawn64("text-openwith", "/bin/notepad.elf", g_ow_path);
            if (tpid > 0) {
                dbg64_line_begin64();
                dbg64_str("[UI] explorer openwith run name=");
                dbg64_str(g_ow_name);
                dbg64_str(" app=");
                dbg64_dec((uint64_t)app_id);
                dbg64_str(" appname=");
                dbg64_str(app_name);
                dbg64_str(" rc=0 (ring3: /bin/notepad.elf)");
                dbg64_nl();
                dbg64_line_end64();
                exp_openwith_close("notepad");
                exp_msg(gui64_tr("Opened in the text editor", "已用文本编辑器打开"));
                return 0;
            }
            dbg64_line_begin64();
            dbg64_str("[UI] explorer openwith fallback=preview reason=ring3");
            dbg64_nl();
            dbg64_line_end64();
        }
#endif
        exp_open_preview(g_ow_path, g_ow_name);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer openwith run name=");
        dbg64_str(g_ow_name);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)app_id);
        dbg64_str(" appname=");
        dbg64_str(app_name);
        dbg64_str(" rc=0 (existing path: text preview)");
        dbg64_nl();
        dbg64_line_end64();
        exp_openwith_close("preview");
        return 0;
    }
    // ---- （4）其它：如实"没有能打开它的应用" ----
    exp_openwith_fail(g_ow_name, app_id, "no-handler",
                      gui64_tr("Open failed: no application can open this file",
                               "打开失败：没有能打开此文件的应用"));
    return -1;
}
static void draw_openwith(void) {
    if (!g_ow_dlg) return;
    const Theme64Tokens* tk = theme64_tokens64();
    const int x = ow_x(), y = ow_y(), w = ow_w(), h = ow_h();
    // 单次调用内部就是近/远两层（Token 阴影）—— 屏幕绝对坐标
    gfx64_shadow64(g_ox + x, g_oy + y, w, h, THEME64_R_CARD, tk);
    gfx64_fill_round64(g_ox + x, g_oy + y, w, h, THEME64_R_CARD, tk->client_bg, THEME64_A_POP);
    gfx64_stroke_round64(g_ox + x, g_oy + y, w, h, THEME64_R_CARD, tk->accent, THEME64_A_BORDER);
    text_clip(g_ox + x + 14, g_oy + y + 12, gui64_tr("Choose an app to open this file", "选择用来打开此文件的应用"),
              tk->text, w - 28);
    text_clip(g_ox + x + 14, g_oy + y + 32, g_ow_name, tk->text_dim, w - 28);
    const int lx = x + 12, lw = w - 24;
    for (int i = 0; i < g_ow_n; i++) {
        const int ry = y + 54 + i * 26;
        const bool sel = (i == g_ow_sel);
        const bool hov = (i == g_ow_hover);
        if (sel)      gfx64_fill_round64(g_ox + lx, g_oy + ry, lw, 24, THEME64_R_BUTTON, tk->accent, 96);
        else if (hov) gfx64_fill_round64(g_ox + lx, g_oy + ry, lw, 24, THEME64_R_BUTTON, tk->accent, 40);
        text_clip(g_ox + lx + 10, g_oy + ry + 5, g_ow_lab[i], sel ? tk->text : tk->text_dim, lw - 20);
    }
    if (g_ow_msg[0]) {
        text_clip(g_ox + x + 14, g_oy + y + h - 44, g_ow_msg, rgb(190, 30, 30), w - 28);
    }
    for (int b = 0; b < 2; b++) {
        int bx = 0, by = 0, bw = 0, bh = 0;
        ow_btn_rect(b, &bx, &by, &bw, &bh);
        const int alpha = (b == 0) ? 210 : 120;
        gfx64_fill_round64(g_ox + bx, g_oy + by, bw, bh, THEME64_R_BUTTON,
                           (b == 0) ? tk->accent : tk->client_bg, alpha);
        gfx64_stroke_round64(g_ox + bx, g_oy + by, bw, bh, THEME64_R_BUTTON, tk->accent, THEME64_A_BORDER);
        const char* lab = (b == 0) ? gui64_tr("Open", "打开") : gui64_tr("Cancel", "取消");
        const int tw2 = tw(lab);
        text(g_ox + bx + (bw - tw2) / 2, g_oy + by + 6, lab, (b == 0) ? rgb(255, 255, 255) : tk->text);
    }
}
// 鼠标命中（客户区坐标，返回 1 = 已消费）：
//   列表行 -> 选中；打开/取消按钮 -> 动作；面板内其它地方 -> 吃掉（不透传到内容区）
static int exp_openwith_click(int cx, int cy) {
    if (!g_ow_dlg) return 0;
    const int x = ow_x(), y = ow_y(), w = ow_w(), h = ow_h();
    const int lx = x + 12, lw = w - 24;
    for (int i = 0; i < g_ow_n; i++) {
        const int ry = y + 54 + i * 26;
        if (cx >= lx && cx < lx + lw && cy >= ry && cy < ry + 24) {
            if (g_ow_sel == i) { exp_openwith_commit(); }             // 再点已选中项 = 直接打开
            else { g_ow_sel = i; if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win); }
            return 1;
        }
    }
    for (int b = 0; b < 2; b++) {
        int bx = 0, by = 0, bw = 0, bh = 0;
        ow_btn_rect(b, &bx, &by, &bw, &bh);
        if (cx >= bx && cx < bx + bw && cy >= by && cy < by + bh) {
            if (b == 0) { exp_openwith_commit(); }
            else { exp_openwith_close("cancel-button"); exp_msg(gui64_tr("Cancelled", "已取消")); }
            return 1;
        }
    }
    if (cx >= x && cx < x + w && cy >= y && cy < y + h) return 1;     // 面板上其它处：吃掉
    exp_openwith_close("click-outside");                              // 面板外：按取消处理（明确）
    return 1;
}

// ==================== 打开条目（双击 / 回车 / 菜单"打开"）====================
static void exp_open_item(int i) {
    if (i < 0 || i >= g_items || i >= EXP_MAX_ITEMS) return;
    const Fs64Dirent64* d = &g_ents[i];
    const int a = exp_assoc(d->type, d->kind, exp_is_dir64(d));
    const char* kstr = vfs64_kind_str64(d->kind);
    char full[VFS64_PATH_MAX];
    exp_build_path(full, (int)sizeof(full), g_path, d->name);
    dbg64_line_begin64();
    dbg64_str("[UI] explorer enter name=");
    dbg64_str(d->name);
    dbg64_str(" kind=");
    dbg64_str(kstr);
    dbg64_nl();
    dbg64_line_end64();

    if (a == ASSOC_DIR) {
        exp_nav_to(1, g_letter, full);
        return;
    }
    if (a == ASSOC_VAP) {
        const int rc = app64_launch64(full);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer run name=");
        dbg64_str(d->name);
        dbg64_str(" kind=vap rc=");
        dbg64_dec((uint64_t)(rc < 0 ? 0xFFFFFFFFu : (uint32_t)rc));
        dbg64_nl();
        dbg64_line_end64();
        exp_msg(gui64_tr("Launched VAP64 application", "已运行 VAP64 应用"));
        return;
    }
    if (a == ASSOC_ELF) {
        // ★ v0.10.5 修：以前这里是 `elf64_run64(full)` —— 内核上下文的**单例装载器**
        //   （elf64.cpp: `if (g_loaded64.used) return E64_BUSY;`）。只要有一份镜像没 unload
        //   就永久 busy：实测引导期自检跑过 /hello.elf 之后，双击得到
        //   `[ELF64] reject reason=busy` + `rc=4294967295` —— "双击运行 ELF" 整条路是死的。
        //   改成真进程（proc64_create64 + proc64_start_elf64_argv64），
        //   与终端 `elfrun bg` 以及本文件的 image/pe/deb 路由**完全同一条**。
        //   打点兼容：rc=0 现在表示"已受理，真进程已经起来了"（不再是"跑完返回 0"）。
        const int pid = exp_route_spawn64("elf", full, (const char*)0);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer run name=");
        dbg64_str(d->name);
        dbg64_str(" kind=elf rc=");
        dbg64_dec((uint64_t)(pid > 0 ? 0u : 0xFFFFFFFFu));
        dbg64_nl();
        dbg64_line_end64();
        exp_msg(pid > 0 ? gui64_tr("Ran ELF64 program", "已运行 ELF64 程序")
                        : gui64_tr("ELF64 program is not runnable", "ELF64 程序无法运行"));
        return;
    }
    // ==================== ★ v0.10.5：文件关联路由（扩展名优先）====================
    // 以前这里只有一个 `a == ASSOC_TEXT -> 文本预览` 的分支：任何"内容不像 ELF/VAP 的
    // 文件"都被当文本打开（一张 png 就是满屏乱码）。现在按扩展名走全量表，
    // **未知后缀与二进制一律不打开**，只弹窗说明 —— 逐条见 kExpRoute 上方的大注释。
    {
        char ext[16];
        const int rt = exp_route_of(d->name, ext, (int)sizeof(ext));
        int pid = -1;
        dbg64_line_begin64();
        dbg64_str("[UI] explorer route name=");
        dbg64_str(d->name);
        dbg64_str(" ext=");
        dbg64_str(ext[0] ? ext : "-");
        dbg64_str(" route=");
        dbg64_str(exp_route_name(rt));
        dbg64_nl();
        dbg64_line_end64();

        switch (rt) {
            case EXP_RT_IMAGE:
                pid = exp_route_spawn64("image", "/bin/viewer", full);
                if (pid > 0) { exp_msg(gui64_tr("Opened in Image Viewer", "已用图片查看器打开")); return; }
                exp_msg(gui64_tr("Image Viewer is not available", "图片查看器不可用"));
                return;
            case EXP_RT_PE:
                pid = exp_route_spawn64("pe", "/bin/peload", full);
                if (pid > 0) { exp_msg(gui64_tr("Opened with the PE loader", "已用 PE 装载器打开")); return; }
                exp_msg(gui64_tr("PE loader is not available", "PE 装载器不可用"));
                return;
            case EXP_RT_DEB:
                // ★ v0.12.19：双击 .deb 改为拉起**新的 GUI 应用商店** /bin/store，把被双击文件的
                //   全路径当 argv[1] 传进去（与上面 EXP_RT_IMAGE 的 /bin/viewer 同一条用法）。
                //   商店见到 argv[1]=文件路径就走「包详情 + 确认安装」模式（v0.12.13 下线的旧商店
                //   由这一版的新商店取代）。命令行包管理器仍是 /bin/vpkg —— 不带 argv 时打印用法，
                //   适合在终端里直接用（dpkg -i <路径> / vpkg install <名字>）。
                pid = exp_route_spawn64("deb", "/bin/store", full);
                if (pid > 0) {
                    exp_msg(gui64_tr("App store opened - review the package, then install from there",
                                     "已打开应用商店（先看包详情，确认后再安装）"));
                    return;
                }
                exp_msg(gui64_tr("App store is not available", "应用商店不可用"));
                return;
            case EXP_RT_TEXT: {
                // ★ v0.14.0：文本从"只能看"升级成内核记事本（kernel/notepad64.*：可编辑 + Ctrl+S 保存）。
                // ★ 第二十四批：**默认改走 ring-3 记事本**（开关 EXP_TEXT_RING3，见文件上方那段注释）。
                //   内核 notepad64 与只读预览 exp_open_preview 两条老路**原样保留**做回退：
                //   ① 开关撤成 0 -> 直接走内核 notepad64（这就是单变量反向对照）；
                //   ② 开关为 1 但真进程拉不起来（共享地址空间/UEFI 固件页表那套 proc64_isolate64()=0，
                //      或 /bin/notepad.elf 不在卷上）-> 落到内核 notepad64，并留一行可 grep 的证据。
#if EXP_TEXT_RING3
                {
                    const int tpid = exp_route_spawn64("text", "/bin/notepad.elf", full);
                    if (tpid > 0) {
                        // 既有打点**照旧**（tests/viewer64_test.py、tests/explorer64_test.py、
                        // tests/fileops64_test.py、tests/fatread64_test.py、tests/ext4gui64_test.py
                        // 全部按 `[UI] explorer preview name=<n> bytes=<b>` 这一行 grep）：
                        // bytes = **目录项**里的字节数，不是应用自己读到的字节数 —— 别混。
                        // 应用侧真读到了多少，看它自己的 `[NPAD] open path=… bytes=… ok=…` 那一行。
                        dbg64_line_begin64();
                        dbg64_str("[UI] explorer preview name=");
                        dbg64_str(d->name);
                        dbg64_str(" bytes=");
                        dbg64_dec((uint64_t)d->size);
                        dbg64_str(" by=ring3 exec=/bin/notepad.elf");
                        dbg64_nl();
                        dbg64_line_end64();
                        exp_msg(gui64_tr("Opened in the text editor", "已用文本编辑器打开"));
                        return;
                    }
                    dbg64_line_begin64();
                    dbg64_str("[UI] explorer route fallback=notepad reason=ring3");
                    dbg64_nl();
                    dbg64_line_end64();
                    // 落到下面的内核老路（**不能** return：否则文本文件彻底打不开）
                }
#endif
                const int nid = notepad64_open64(full);
                if (nid >= 0) {
                    // 既有打点**照旧**：tests/viewer64_test.py 与 tests/explorer64_test.py 按这一行计数
                    // （bytes = 目录项里的字节数；装载成功时它与记事本实际读入的 len 相同）。
                    dbg64_line_begin64();
                    dbg64_str("[UI] explorer preview name=");
                    dbg64_str(d->name);
                    dbg64_str(" bytes=");
                    dbg64_dec((uint64_t)d->size);
                    dbg64_nl();
                    dbg64_line_end64();
                    return;
                }
                dbg64_line_begin64();
                dbg64_str("[UI] explorer route fallback=preview reason=notepad");
                dbg64_nl();
                dbg64_line_end64();
                exp_open_preview(full, d->name);       // 文本/代码：回退到只读预览（既有路径，不删）
                return;
            }
            case EXP_RT_BINARY:
                // ⑤ 绝对禁止文本打开
                exp_msg(gui64_tr("Binary file cannot be previewed (Ctrl+O to choose an app)",
                                 "二进制文件不可预览（Ctrl+O 可选择程序打开）"));
                return;
            default:
                break;                                  // ⑥ 未知：落到下面统一兜底
        }
    }

    // ---- 保底①：扩展名不认识，但内容是 VAP64/ELF -> 仍然按可执行跑（v0.5 起的老能力）----
    if (a == ASSOC_VAP || a == ASSOC_ELF) {
        const int rc = app64_run_any64(full);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer run name=");
        dbg64_str(d->name);
        dbg64_str(" kind=");
        dbg64_str(a == ASSOC_VAP ? "vap" : "elf");
        dbg64_str(" rc=");
        dbg64_dec((uint64_t)(rc < 0 ? 0xFFFFFFFFu : (uint32_t)rc));
        dbg64_str(" by=no-ext-exec");
        dbg64_nl();
        dbg64_line_end64();
        return;
    }

    // ---- ⑥ 未知后缀：绝对禁止文本打开，弹窗"未找到关联应用" ----
    //   注意这行 `noassoc` 打点**必须保留原格式**：tests/fatread64_test.py 断言
    //   双击 BOOTX64.EFI 会出现 `[UI] explorer noassoc name=BOOTX64.EFI kind=…`。
    dbg64_line_begin64();
    dbg64_str("[UI] explorer noassoc name=");
    dbg64_str(d->name);
    dbg64_str(" kind=");
    dbg64_str(kstr);
    dbg64_str(" -> no application associated (refused, not opened as text)");
    dbg64_nl();
    dbg64_line_end64();
    exp_msg(gui64_tr("No application is associated with this file (Ctrl+O to choose one)",
                     "未找到关联应用（Ctrl+O 可选择程序打开）"));
}

// ---- 绘制坐标约定（重要）：应用回调里一律用**窗口客户区相对坐标**画，这里统一加客户区原点偏移再落到屏幕
//      （外壳的约定：fb_* 用屏幕绝对坐标；见 kernel/gui64.h 的"窗口内容绘制约定"）。----
static void frect(int x, int y, int w, int h, uint32_t c) { fb_fill_rect(g_ox + x, g_oy + y, w, h, c); }
static void drect(int x, int y, int w, int h, uint32_t c) { fb_draw_rect(g_ox + x, g_oy + y, w, h, c); }
static void px(int x, int y, uint32_t c) { fb_putpixel(g_ox + x, g_oy + y, c); }
static void txt(int x, int y, const char* s, uint32_t c) { text(g_ox + x, g_oy + y, s, c); }
static void txt_clip(int x, int y, const char* s, uint32_t c, int maxw) { text_clip(g_ox + x, g_oy + y, s, c, maxw); }

// ==================== 绘制 ====================
static int vis_rows(void) {
    if (g_view == 1) return (exp_content_h64() - 24) / EXP_DET_ROW_H;
    return (exp_content_h64() - 4) / EXP_ICON_CELL_H;
}
static int icon_cols(void) {
    const int c = exp_content_w64() / EXP_ICON_CELL_W;
    return c > 0 ? c : 1;
}
static int per_page(void) {
    return g_view == 1 ? vis_rows() : vis_rows() * icon_cols();
}
static int btn_id_at(int cx, int cy, int* crumb_idx) {
    if (crumb_idx) *crumb_idx = -1;
    if (cy < 0 || cy >= EXP_TOOLBAR_H + EXP_ADDR_H) return IDC_NONE;
    if (cy < EXP_TOOLBAR_H) {                       // 工具栏：固定三按钮 + ★ 批次 J 的 6 个文件操作按钮
        if (cx >= 8 && cx < 8 + EXP_TB_BTN_W) return IDC_FILE;
        if (cx >= 8 + EXP_TB_BTN_W + 4 && cx < 8 + EXP_TB_BTN_W * 2 + 4) return IDC_COMPUTER;
        if (cx >= 8 + EXP_TB_BTN_W * 2 + 8 && cx < 8 + EXP_TB_BTN_W * 3 + 8) return IDC_VIEW;
        for (int i = 0; i < EXP_TB2_N; i++) {
            const int bx = EXP_TB2_X + i * (EXP_TB2_W + EXP_TB2_GAP);
            if (cx >= bx && cx < bx + EXP_TB2_W) return IDC_MKDIR + i;
        }
        return IDC_NONE;
    }
    if (cy < EXP_TOOLBAR_H + EXP_ADDR_H) {          // 地址栏
        if (cx >= 6 && cx < 32) return IDC_BACK;
        if (cx >= 34 && cx < 60) return IDC_FWD;
        if (cx >= 62 && cx < 88) return IDC_UP;
        if (cx >= 96) {                              // 面包屑（每段可点）
            char seg[48];
            int x = 96;
            // 第 0 段 = 此电脑
            int w0 = tw(gui64_tr("This PC", "此电脑")) + 14;
            if (cx < x + w0) { if (crumb_idx) *crumb_idx = 0; return IDC_CRUMB; }
            x += w0 + 12;
            if (g_mode == 0) return IDC_NONE;
            char lb[24];
            e_strcpy(lb, gui64_tr("Local Disk", "本地磁盘"), (int)sizeof(lb));
            e_strcat(lb, " (", (int)sizeof(lb));
            { char t[3]; t[0] = g_letter; t[1] = ')'; t[2] = 0; e_strcat(lb, t, (int)sizeof(lb)); }
            int w1 = tw(lb) + 14;
            if (cx < x + w1) { if (crumb_idx) *crumb_idx = 1; return IDC_CRUMB; }
            x += w1 + 12;
            const int segs = path_seg_count(g_path);
            for (int k = 1; k <= segs; k++) {
                path_seg(g_path, k, seg, (int)sizeof(seg));
                const int wk = tw(seg) + 14;
                if (cx < x + wk) { if (crumb_idx) *crumb_idx = k + 1; return IDC_CRUMB; }
                x += wk + 12;
                if (x > EXP_CONTENT_X + exp_content_w64()) break;   // 画不下就不再看（有界）
            }
        }
        return IDC_NONE;
    }
    return IDC_NONE;
}
// 面包屑第 k 段 -> 跳转
static void crumb_activate(int k) {
    if (k == 0) { exp_nav_to(0, 0, "/"); return; }
    if (g_mode == 0) return;
    if (k == 1) { exp_nav_to(1, g_letter, "/"); return; }
    char p[VFS64_PATH_MAX];
    p[0] = 0;
    const int want = k - 1;
    for (int i = 1; i <= want; i++) {
        char seg[48];
        path_seg(g_path, i, seg, (int)sizeof(seg));
        if (!seg[0]) return;
        if (p[0]) e_strcat(p, "/", (int)sizeof(p));
        e_strcat(p, seg, (int)sizeof(p));
    }
    if (!p[0]) return;
    exp_nav_to(1, g_letter, p);
}

// 驱动卡片（图标 + 卷标(盘符) + 容量条 + "X 可用，共 Y"）
static void draw_drive_card(const DriveInfo64* d, int cx0, int cy0, int selected) {
    const int x = EXP_CONTENT_X + cx0, y = EXP_CONTENT_Y + cy0;
    frect(x, y, exp_card_w64(), EXP_CARD_H, C_EXP_CARD);
    drect(x, y, exp_card_w64(), EXP_CARD_H, selected ? rgb(0, 120, 215) : C_EXP_LINE);
    // 盘图标（几何：蓝灰盘体 + 面）
    frect(x + 12, y + 20, 34, 26, d->browsable ? rgb(120, 144, 176) : rgb(176, 176, 176));
    frect(x + 12, y + 26, 34, 8, rgb(232, 240, 250));
    frect(x + 16, y + 40, 6, 3, rgb(240, 240, 240));
    // 名字
    const uint32_t name_fg = d->browsable ? C_EXP_TEXT : C_EXP_DIM;
    char nm[64];
    if (d->letter) {
        e_strcpy(nm, d->name, (int)sizeof(nm));
        e_strcat(nm, " (", (int)sizeof(nm));
        char t[3]; t[0] = d->letter; t[1] = ')'; t[2] = 0;
        e_strcat(nm, t, (int)sizeof(nm));
    } else {
        e_strcpy(nm, d->name, (int)sizeof(nm));
    }
    txt_clip(x + 58, y + 10, nm, name_fg, exp_card_w64() - 70);
    // 容量条
    const int bx = x + 58, by = y + 34;
    frect(bx, by, EXP_BAR_W, EXP_BAR_H, C_EXP_BAR_BG);
    drect(bx, by, EXP_BAR_W, EXP_BAR_H, C_EXP_LINE);
    int fill = 0;
    if (d->browsable && d->total_known && d->free_known && d->total_kb > 0) {
        const uint64_t used = (d->total_kb > d->free_kb) ? (d->total_kb - d->free_kb) : 0;
        if (used > 0) {
            fill = (int)((used * (uint64_t)(EXP_BAR_W - 2)) / d->total_kb);
            if (fill < 4) fill = 4;                     // 已用非 0 就给最小可见宽度（Win10 也是这样）
            if (fill > EXP_BAR_W - 2) fill = EXP_BAR_W - 2;
        }
    }
    if (fill > 0) frect(bx + 1, by + 1, fill, EXP_BAR_H - 2, C_EXP_BAR_FILL);
    // 容量文字
    char txt[96];
    txt[0] = 0;
    if (d->browsable && d->total_known && d->free_known) {
        char a[32], b[32];
        fmt_kb64(d->free_kb, a, (int)sizeof(a));
        fmt_kb64(d->total_kb, b, (int)sizeof(b));
        e_strcpy(txt, a, (int)sizeof(txt));
        e_strcat(txt, gui64_tr(" free, ", " 可用，共 "), (int)sizeof(txt));
        e_strcat(txt, b, (int)sizeof(txt));
    } else if (d->total_known) {
        char b[32];
        fmt_kb64(d->total_kb, b, (int)sizeof(b));
        e_strcat(txt, b, (int)sizeof(txt));
    } else {
        e_strcpy(txt, gui64_tr("(capacity unknown)", "（容量未知）"), (int)sizeof(txt));
    }
    e_strcat(txt, "  ", (int)sizeof(txt));
    e_strcat(txt, d->fs, (int)sizeof(txt));
    if (d->readonly) e_strcat(txt, gui64_tr(" (read-only)", "（只读）"), (int)sizeof(txt));   // ★ 批次 K
    // 不可浏览的条目：灰字说明原因（不假装能点进去）
    if (!d->browsable) {
        const char* why = (d->skip == DRV64_SKIP_ESP)
            ? gui64_tr("EFI System Partition (not browsable)", "EFI 系统分区（不浏览）")
            : gui64_tr("Unknown file system (not browsable)", "未识别文件系统（不浏览）");
        txt_clip(x + 58, y + 52 + 18, why, C_EXP_DIM, exp_card_w64() - 70);
    }
}

// 条目图标（几何画法；不做位图资源）
static void draw_item_icon(int x, int y, const Fs64Dirent64* d) {
    const int s = EXP_ICON_SIZE;
    if (d->type == VFS64_TYPE_DIR) {                       // 文件夹：琥珀色 + 标签
        frect(x, y + 4, s, s - 6, rgb(240, 190, 80));
        frect(x, y + 4, 14, 6, rgb(214, 160, 56));
        drect(x, y + 4, s, s - 6, rgb(190, 140, 40));
        frect(x + 2, y + 12, s - 4, 3, rgb(255, 222, 150));
    } else if (d->kind == VFS64_KIND_VAP) {                // VAP64：蓝方块 + 播放三角
        frect(x + 2, y + 3, s - 4, s - 6, rgb(0, 120, 215));
        drect(x + 2, y + 3, s - 4, s - 6, rgb(0, 80, 150));
        // ★ 修复：旧版用 vline 逐列拼"播放三角"，但每列的起点和长度**同向增长**
        //   （top = 12 - i/2 越来越靠上、len = 1 + i 同时越来越长）-> 右端被钉在 x+19 一条竖边、
        //   左端收成尖，实测画出来是"左尖右平"的反向色块，屏幕上就像一个画歪的鼠标箭头。
        //   改成逐行画水平线：左竖边对齐、宽度按到中线的距离收窄 -> 真正的实心 ▶。
        {
            const int th = 14;                 // 三角高（= 宽），在 32px 图标里居中
            for (int j = 0; j < th; j++) {
                const int d = (j < th / 2) ? (th / 2 - 1 - j) : (j - th / 2);
                frect(x + 9, y + 9 + j, th - 2 * d, 1, rgb(255, 255, 255));
            }
        }
    } else if (d->kind == VFS64_KIND_ELF) {                // ELF64：绿方块 + ">_"
        frect(x + 2, y + 3, s - 4, s - 6, rgb(40, 150, 90));
        drect(x + 2, y + 3, s - 4, s - 6, rgb(24, 100, 60));
        frect(x + 7, y + 13, 3, 3, rgb(255, 255, 255));
        frect(x + 11, y + 16, 3, 3, rgb(255, 255, 255));
        frect(x + 15, y + 19, 3, 3, rgb(255, 255, 255));
        frect(x + 19, y + 22, 7, 2, rgb(255, 255, 255));
    } else if (d->kind == VFS64_KIND_TEXT) {               // 文本：白纸 + 灰线
        frect(x + 4, y + 2, s - 8, s - 4, rgb(255, 255, 255));
        drect(x + 4, y + 2, s - 8, s - 4, rgb(160, 160, 160));
        for (int i = 0; i < 5; i++) frect(x + 7, y + 7 + i * 4, s - 14, 1, rgb(150, 150, 150));
    } else {                                               // 二进制 / 未知：灰纸 + 点
        frect(x + 4, y + 2, s - 8, s - 4, rgb(238, 238, 238));
        drect(x + 4, y + 2, s - 8, s - 4, rgb(150, 150, 150));
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                px(x + 8 + i * 4, y + 8 + j * 4, rgb(140, 140, 140));
    }
}

// ★ v0.12.13：滚动条几何 = **唯一一把尺子**（绘制 / 命中 / thumb 拖动共用）。
//   根因：旧实现的 thumb 几何只存在于 draw_content 里的几行算式，命中判定（exp_click）根本不知道
//   thumb 在哪，于是"拖 thumb"永远落到"上半页/下半页"的分支上；即使能算也一定是两份会漂移的算式。
struct ExpSbGeom64 { int x, y, h, th, ty; };
static bool exp_sb_geom64(ExpSbGeom64* o) {
    const int pp = per_page();
    if (g_items <= pp || g_items <= 0) return false;         // 不满一页 = 没有滚动条
    const int ax = EXP_CONTENT_X, ay = EXP_CONTENT_Y;
    const int aw = exp_content_w64(), ah = exp_content_h64();
    o->x = ax + aw - 12;
    o->y = ay + 2;
    o->h = ah - 4;
    int th = o->h * pp / g_items;
    if (th < 20) th = 20;
    if (th > o->h) th = o->h;
    o->th = th;
    const int maxs = g_items - pp;
    o->ty = o->y + (maxs > 0 ? (o->h - th) * g_scroll / maxs : 0);
    return true;
}
// 滚动打点（格式沿用旧的 "[UI] explorer scroll top=.. items=.."，验收脚本照旧能 grep）
static void exp_log_scroll64(void) {
    dbg64_line_begin64();
    dbg64_str("[UI] explorer scroll top=");
    dbg64_dec((uint64_t)g_scroll);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_items);
    dbg64_nl();
    dbg64_line_end64();
}
// ★ v0.12.13：thumb 拖动的一帧（按 y 反算 g_scroll；几何仍取 exp_sb_geom64，绘制/命中/拖动三者同一把尺子）
static void exp_sb_drag_track(Window* w, int my) {
    if (!g_sb_drag) return;
    if (!gui64_window_alive(w)) { g_sb_drag = 0; return; }
    ExpSbGeom64 sb;
    if (!exp_sb_geom64(&sb)) { g_sb_drag = 0; return; }        // 条目少到不需要滚动条：手势自然结束
    const int pp = per_page();
    const int maxs = g_items - pp;
    const int span = sb.h - sb.th;                            // thumb 能走的像素范围
    int s = g_scroll;
    if (span > 0 && maxs > 0) {
        int want = (my - w->client_y) - sb.y - g_sb_drag_dy;  // thumb 顶相对滚动槽顶的目标位置
        if (want < 0) want = 0;
        if (want > span) want = span;
        s = (want * maxs + span / 2) / span;                  // 四舍五入到条目下标
    }
    s = clamp_scroll_pure(s, g_items, pp);
    if (s != g_scroll) { g_scroll = s; exp_log_scroll64(); }
    gui64_invalidate_window(w);                               // 内容区 + 滚动条一起重画
}
// ★ v0.12.13：thumb 拖动收场（松手 / 条目数变化 / 关窗都要走到这里；release 是幂等的）
static void exp_sb_drag_end(void) {
    if (!g_sb_drag) return;
    g_sb_drag = 0;
    g_sb_drag_dy = 0;
    if (gui64_mouse_capture64() == g_win) gui64_release_mouse64("explorer-scrollbar-end");
}
// ★ v0.12.13：滚轮（缺陷 #4 的前半）。
//   根因：gui64 的滚轮分发（gui64.cpp:3918-3926）只把 dz 交给**挂了 on_wheel 的窗口**，
//   而本文件以前根本没挂（只注册了 on_close/click2/tick/mouse_move/mouse_up）——
//   于是资源管理器里的滚轮被静默丢弃，一帧都不动。
static void exp_wheel(Window* w, int dz) {
    (void)w;
    if (dz == 0) return;
    if (g_items <= 0) return;
    const int pp = per_page();
    if (g_items <= pp) return;                                // 不满一页：不消费也不动（滚动条都没有）
    const int ns = clamp_scroll_pure(g_scroll - dz * 3, g_items, pp);
    if (ns == g_scroll) return;                               // 已经在头/尾：不再重绘
    g_scroll = ns;
    exp_log_scroll64();
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);   // 内容区 + 滚动条一起重画
}
static void draw_content(void) {
    const int ax = EXP_CONTENT_X, ay = EXP_CONTENT_Y;
    const int aw = exp_content_w64(), ah = exp_content_h64();
    frect(ax, ay, aw, ah, rgb(255, 255, 255));
    if (g_mode == 0) {
        // ---- 此电脑：设备和驱动器 (N) ----
        char hdr[64];
        e_strcpy(hdr, gui64_tr("Devices and drives", "设备和驱动器"), (int)sizeof(hdr));
        e_strcat(hdr, " (", (int)sizeof(hdr));
        { char t[8]; u2s(t, (uint64_t)g_items); e_strcat(hdr, t, (int)sizeof(hdr)); }
        e_strcat(hdr, ")", (int)sizeof(hdr));
        txt(ax + 10, ay + 6, hdr, rgb(0, 60, 120));
        int shown = 0;
        const int rows = (ah - 30) / (EXP_CARD_H + EXP_CARD_GAP) + 1;
        for (int i = g_scroll; i < g_drive_n && shown < rows + 1; i++, shown++) {
            const int cy = EXP_CARD_TOP - EXP_CONTENT_Y + (i - g_scroll) * (EXP_CARD_H + EXP_CARD_GAP);
            if (cy + EXP_CARD_H > ah) break;
            draw_drive_card(&g_drives[i], 10, cy, i == g_sel);
        }
        if (g_drive_n == 0) txt(ax + 12, ay + 40, gui64_tr("No drives found", "没有找到驱动器"), C_EXP_DIM);
    } else if (g_view == 0) {
        // ---- 图标视图 ----
        const int cols = icon_cols();
        const int rows = vis_rows();
        for (int i = g_scroll; i < g_items && i < EXP_MAX_ITEMS; i++) {
            const int k = i - g_scroll;
            const int col = k % cols, row = k / cols;
            if (row >= rows) break;
            const int cx = ax + col * EXP_ICON_CELL_W;
            const int cy = ay + 2 + row * EXP_ICON_CELL_H;
            if (sel_has(i)) frect(cx + 2, cy, EXP_ICON_CELL_W - 4, EXP_ICON_CELL_H - 6, C_EXP_SEL);
            if (i == g_sel && sel_has(i)) drect(cx + 2, cy, EXP_ICON_CELL_W - 4, EXP_ICON_CELL_H - 6, C_EXP_BOX_LINE);
            draw_item_icon(cx + (EXP_ICON_CELL_W - EXP_ICON_SIZE) / 2, cy + 6, &g_ents[i]);
            txt_clip(cx + 4, cy + 44, g_ents[i].name, C_EXP_TEXT, EXP_ICON_CELL_W - 8);
        }
    } else {
        // ---- 详细信息：名称 / 修改日期 / 类型 / 大小（四列 + 分隔线）----
        frect(ax, EXP_DET_HEAD_Y, aw, EXP_DET_HEAD_H, C_EXP_HEAD);
        frect(ax, EXP_DET_HEAD_Y + EXP_DET_HEAD_H - 1, aw, 1, C_EXP_LINE);
        const int seps[3] = { EXP_COL_NAME_X + EXP_COL_NAME_W, EXP_COL_DATE_X + EXP_COL_DATE_W,
                              EXP_COL_TYPE_X + EXP_COL_TYPE_W };
        for (int i = 0; i < 3; i++)
            frect(ax + seps[i], EXP_DET_HEAD_Y, 1, EXP_DET_HEAD_H, C_EXP_SEP);
        txt(ax + EXP_COL_NAME_X + 3, EXP_DET_HEAD_Y + 3, gui64_tr("Name", "名称"), C_EXP_DIM);
        txt(ax + EXP_COL_DATE_X + 3, EXP_DET_HEAD_Y + 3, gui64_tr("Date modified", "修改日期"), C_EXP_DIM);
        txt(ax + EXP_COL_TYPE_X + 3, EXP_DET_HEAD_Y + 3, gui64_tr("Type", "类型"), C_EXP_DIM);
        txt(ax + EXP_COL_SIZE_X + 3, EXP_DET_HEAD_Y + 3, gui64_tr("Size", "大小"), C_EXP_DIM);
        const int rows = vis_rows();
        for (int i = g_scroll; i < g_items && i < EXP_MAX_ITEMS; i++) {
            const int r = i - g_scroll;
            if (r >= rows) break;
            const int ry = EXP_DET_ROW_Y + r * EXP_DET_ROW_H;
            if (sel_has(i)) frect(ax + 1, ry, aw - 2, EXP_DET_ROW_H, C_EXP_SEL);
            if (i == g_sel && sel_has(i)) drect(ax + 1, ry, aw - 2, EXP_DET_ROW_H, C_EXP_BOX_LINE);
            const Fs64Dirent64* d = &g_ents[i];
            char date[32], size[32];
            fmt_mtime64(d->mtime, date, (int)sizeof(date));
            if (d->type == VFS64_TYPE_DIR) e_strcpy(size, "-", (int)sizeof(size));
            else fmt_bytes64(d->size, size, (int)sizeof(size));
            txt_clip(ax + EXP_COL_NAME_X + 3, ry + 3, d->name, C_EXP_TEXT, EXP_COL_NAME_W - 6);
            txt(ax + EXP_COL_DATE_X + 3, ry + 3, date, C_EXP_DIM);
            txt_clip(ax + EXP_COL_TYPE_X + 3, ry + 3, exp_assoc_name(exp_assoc(d->type, d->kind, exp_is_dir64(d))),
                      C_EXP_DIM, EXP_COL_TYPE_W - 6);
            txt(ax + EXP_COL_SIZE_X + 3, ry + 3, size, C_EXP_DIM);
        }
    }
    // ★ v0.12.13：滚动条（几何全部取自 exp_sb_geom64，与命中/拖动同一把尺子）
    {
        ExpSbGeom64 sb;
        if (exp_sb_geom64(&sb)) {
            frect(sb.x, sb.y, 12, sb.h, rgb(245, 245, 245));
            drect(sb.x, sb.y, 12, sb.h, C_EXP_LINE);
            frect(sb.x + 2, sb.ty + 1, 8, (sb.th > 2 ? sb.th - 2 : sb.th), rgb(190, 200, 210));
            frect(sb.x + 3, sb.y + 2, 6, 8, rgb(160, 160, 160));           // 上箭头
            frect(sb.x + 3, sb.y + sb.h - 10, 6, 8, rgb(160, 160, 160));   // 下箭头
        }
    }
    frect(ax, ay + ah - 1, aw, 1, C_EXP_LINE);      // 内容区底边
}

// ★ 批次 J：6 个文件操作按钮的可用状态（与右键菜单同一套规则；置灰就是真的不能点，点了只给提示）
static bool exp_tb_enabled(int id) {
    // ★ v0.12.13：与 exp_ctx_enabled 同一条纪律 —— 先按当前盘现算只读位，再判置灰。
    //   根因同一个：缓存的 g_ro 可能是"上一次问过的卷"的结论，工具栏上的"新建"因此被陈旧只读位挡死
    //   （绘制与点击判定都走本函数，入口纠正一次就够了）。
    (void)exp_recompute_ro64();
    if (g_mode != 1) return false;                     // "此电脑"页没有文件操作对象
    // ★ v0.11.6：回收站视图 —— 同一组按钮 = 恢复 / 永久删除 / 清空（只读卷上这三件事都做不了）
    if (g_trash) {
        if (g_ro) return false;
        if (id == IDC_MKDIR) return sel_count() > 0;   // 恢复
        if (id == IDC_COPY)  return sel_count() > 0;   // 永久删除
        if (id == IDC_CUT)   return g_items > 0;       // 清空回收站
        return false;
    }
    // ★ 批次 K：只读卷（FAT32）上 新建/粘贴/剪切/重命名/删除 一律置灰；复制（从只读卷读出来）仍可用
    if (g_ro) return (id == IDC_COPY) && sel_count() > 0;
    if (id == IDC_MKDIR) return true;
    if (id == IDC_PASTE) return g_clip_op != 0 && g_clip_n > 0;
    return sel_count() > 0;                            // 复制/剪切/重命名/删除
}
static void draw_toolbar(void) {
    frect(0, 0, exp_client_w64(), EXP_TOOLBAR_H, C_EXP_TOOLBAR);   // ★ 批次 J：铺满整行（第 2 组按钮也在这一行）
    frect(0, EXP_TOOLBAR_H - 1, exp_client_w64(), 1, C_EXP_LINE);
    const char* labels[3];
    labels[0] = gui64_tr("File", "文件");
    labels[1] = gui64_tr("Computer", "计算机");
    labels[2] = gui64_tr("View", "查看");
    const int ids[3] = { IDC_FILE, IDC_COMPUTER, IDC_VIEW };
    for (int i = 0; i < 3; i++) {
        const int x = 8 + i * (EXP_TB_BTN_W + 4);
        uint32_t bg = C_EXP_TOOLBAR;
        if (g_press_id == ids[i]) bg = C_EXP_BTN_PRESS;
        else if (g_hover_id == ids[i]) bg = C_EXP_BTN_HOV;
        if (bg != C_EXP_TOOLBAR) frect(x, 3, EXP_TB_BTN_W, EXP_TOOLBAR_H - 7, bg);
        const int lw = tw(labels[i]);
        txt(x + (EXP_TB_BTN_W - lw) / 2, 6, labels[i], C_EXP_TEXT);
    }
    static const char* lbl_en_file[EXP_TB2_N] = { "New", "Copy", "Cut", "Paste", "Rename", "Delete" };
    static const char* lbl_zh_file[EXP_TB2_N] = { "新建", "复制", "剪切", "粘贴", "重命名", "删除" };
    // ★ 批次 J：6 个文件操作按钮（无选中/剪贴板为空 -> 置灰；hover 高亮、按下变深）
    // ★ v0.11.6：回收站视图里换成「恢复 / 永久删除 / 清空」（同一组坐标、同一个 id，只换文案与语义）
    static const char* lb_en_trash[EXP_TB2_N] = { "Restore", "Delete", "Empty", "", "", "" };
    static const char* lb_zh_trash[EXP_TB2_N] = { "恢复", "永久删除", "清空", "", "", "" };
    const char* const* lbl_en = g_trash ? lb_en_trash : lbl_en_file;
    const char* const* lbl_zh = g_trash ? lb_zh_trash : lbl_zh_file;
    const int ids2[EXP_TB2_N] = { IDC_MKDIR, IDC_COPY, IDC_CUT, IDC_PASTE, IDC_RENAME, IDC_DEL };
    for (int i = 0; i < EXP_TB2_N; i++) {
        const int x = EXP_TB2_X + i * (EXP_TB2_W + EXP_TB2_GAP);
        const bool en = exp_tb_enabled(ids2[i]);
        uint32_t bg = C_EXP_TOOLBAR;
        if (en && g_press_id == ids2[i]) bg = C_EXP_BTN_PRESS;
        else if (en && g_hover_id == ids2[i]) bg = C_EXP_BTN_HOV;
        if (bg != C_EXP_TOOLBAR) frect(x, 3, EXP_TB2_W, EXP_TB2_H, bg);
        drect(x, 3, EXP_TB2_W, EXP_TB2_H, en ? C_EXP_LINE : rgb(214, 214, 214));
        const char* lb = gui64_tr(lbl_en[i], lbl_zh[i]);
        const int lw = tw(lb);
        txt(x + (EXP_TB2_W - lw) / 2, 6, lb, en ? C_EXP_TEXT : C_EXP_DIS);
    }
}
static void draw_addr(void) {
    const int y0 = EXP_TOOLBAR_H;
    frect(0, y0, EXP_CONTENT_X, EXP_ADDR_H, C_EXP_BG);
    const int ids[3] = { IDC_BACK, IDC_FWD, IDC_UP };
    static int s_nav_icon_logged = 0;      /* ★ v0.11.4：[EXP] nav icons 打点只打一次 */
    int nav_pack = 0, nav_fb = 0;
    for (int i = 0; i < 3; i++) {
        const int x = 6 + i * 28;
        uint32_t bg = rgb(232, 232, 232);
        if (g_press_id == ids[i]) bg = C_EXP_BTN_PRESS;
        else if (g_hover_id == ids[i]) bg = C_EXP_BTN_HOV;
        frect(x, y0 + 3, 26, EXP_ADDR_H - 6, bg);
        drect(x, y0 + 3, 26, EXP_ADDR_H - 6, C_EXP_LINE);
        const int cx = x + 13, cy = y0 + EXP_ADDR_H / 2;
        const uint32_t gl = (i == 2) ? rgb(0, 90, 160) : ((i == 0 && g_hist_pos <= 0) || (i == 1 && g_hist_pos + 1 >= g_hist_n) ? rgb(170, 170, 170) : rgb(0, 90, 160));
        /* ★ v0.11.4：三个按钮从"纯像素三角"换成图标包里的同族真图标
         *   （chevron-left / chevron-right / chevron-up，Bootstrap Icons 同族 -> 粗细、圆角、
         *   端点一致）。取不到图标包时**如实回落**原来的像素三角绘制（界面不空、行为不变）。 */
        const int kind = (i == 0) ? ICON64_K_CHEV_L : (i == 1) ? ICON64_K_CHEV_R : ICON64_K_CHEV_UP;
        if (icons64_draw_kind64(kind, cx - 8, cy - 8, 16, gl, 255) != 0) {
            nav_fb++;                      /* 图标包取不到 -> 如实回落像素三角 */
            if (i == 0) { frect(cx - 4, cy - 5, 2, 11, gl); for (int k = 0; k < 5; k++) frect(cx - 2 + k, cy - 4 + k, 1, 9 - 2 * k, gl); }
            else if (i == 1) { frect(cx + 2, cy - 5, 2, 11, gl); for (int k = 0; k < 5; k++) frect(cx + 1 - k, cy - 4 + k, 1, 9 - 2 * k, gl); }
            else { for (int k = 0; k < 6; k++) frect(cx - 5 + k, cy + 4 - k, 11 - 2 * k, 1, gl); }
        } else {
            nav_pack++;                    /* 真图标（图标包 chevron 同族）画出来了 */
        }
    }
    /* ★ v0.11.4 取证：三个按钮到底用的是图标包真图标还是回落三角（一次一行，防刷屏） */
    if (!s_nav_icon_logged) {
        s_nav_icon_logged = 1;
        dbg64_line_begin64();
        dbg64_str("[EXP] nav icons pack="); dbg64_dec((uint64_t)nav_pack);
        dbg64_str(" fallback=");            dbg64_dec((uint64_t)nav_fb);
        dbg64_str(" kinds=");               dbg64_dec((uint64_t)ICON64_K_CHEV_L);
        dbg64_str(",");                     dbg64_dec((uint64_t)ICON64_K_CHEV_R);
        dbg64_str(",");                     dbg64_dec((uint64_t)ICON64_K_CHEV_UP);
        dbg64_str(" size=16");
        dbg64_nl();
        dbg64_line_end64();
    }
    // 面包屑（白底 + 边框 + 每段一个可点区域）
    const int bx = 96, bw = EXP_CONTENT_X + exp_content_w64() - 96 - 6;
    frect(bx, y0 + 3, bw, EXP_ADDR_H - 6, C_EXP_ADDR);
    drect(bx, y0 + 3, bw, EXP_ADDR_H - 6, C_EXP_LINE);
    int x = bx + 7;
    const int ty = y0 + 8;
    char nm[64];
    e_strcpy(nm, gui64_tr("This PC", "此电脑"), (int)sizeof(nm));
    txt(x, ty, nm, C_EXP_TEXT);
    x += tw(nm) + 7;
    if (x < bx + bw - 12) { txt(x, ty, ">", C_EXP_DIM); x += 12; }
    if (g_mode == 1) {
        e_strcpy(nm, gui64_tr("Local Disk", "本地磁盘"), (int)sizeof(nm));
        e_strcat(nm, " (", (int)sizeof(nm));
        { char t[3]; t[0] = g_letter; t[1] = ')'; t[2] = 0; e_strcat(nm, t, (int)sizeof(nm)); }
        if (x + tw(nm) > bx + bw - 12) { e_strcpy(nm, gui64_tr("Disk", "磁盘"), (int)sizeof(nm)); }
        txt(x, ty, nm, C_EXP_TEXT);
        x += tw(nm) + 7;
        const int segs = path_seg_count(g_path);
        for (int k = 1; k <= segs; k++) {
            if (x > bx + bw - 24) break;
            char seg[48];
            path_seg(g_path, k, seg, (int)sizeof(seg));
            if (x + tw(seg) > bx + bw - 12) break;
            if (x + 12 < bx + bw - 12) { txt(x, ty, ">", C_EXP_DIM); x += 12; }
            txt(x, ty, seg, C_EXP_TEXT);
            x += tw(seg) + 7;
        }
    }
}
static void draw_nav(void) {
    const int nh = EXP_CONTENT_Y + exp_content_h64() - (EXP_TOOLBAR_H + EXP_ADDR_H);
    frect(0, EXP_CONTENT_Y, EXP_NAV_W, nh, C_EXP_NAV);
    frect(EXP_NAV_W, EXP_CONTENT_Y, 1, nh, C_EXP_LINE);
    txt(8, EXP_CONTENT_Y + 6, gui64_tr("Quick access", "快速访问"), C_EXP_DIM);
    // 节点 0 = 此电脑；节点 1..n = 每个驱动器（可浏览的带盘符，不可浏览的灰字）
    // 节点 0 = 此电脑；节点 1..n = 每个驱动器（可浏览的带盘符，不可浏览的灰字）；
    // ★ v0.11.6：节点 n+1 = **回收站**（永远追加在最后一行 —— 驱动器节点号一个都没变，
    //   既有验收脚本按行号点的坐标因此照旧；这里不做任何磁盘 I/O，纯内存绘制）。
    for (int i = 0; i <= g_drive_n + 1; i++) {
        const int y = EXP_CONTENT_Y + EXP_NAV_TOP + i * EXP_NAV_ROW_H;
        if (y + EXP_NAV_ROW_H > EXP_CONTENT_Y + nh) break;
        const bool is_thispc = (i == 0);
        const bool is_trash  = (i == g_drive_n + 1);
        const DriveInfo64* d = (is_thispc || is_trash) ? nullptr : &g_drives[i - 1];
        bool sel;
        if (is_thispc)     sel = (g_mode == 0);
        else if (is_trash) sel = (g_trash != 0);
        else               sel = (g_mode == 1 && g_trash == 0 && d && d->letter && d->letter == g_letter);
        if (sel) frect(2, y, EXP_NAV_W - 5, EXP_NAV_ROW_H - 2, C_EXP_NAV_SEL);
        // 小图标：此电脑 = 蓝灰方块；驱动器 = 盘形；回收站 = 灰桶（两侧竖纹）
        if (is_thispc) {
            frect(8, y + 4, 12, 9, rgb(120, 144, 176));
            frect(6, y + 12, 16, 2, rgb(90, 110, 140));
        } else if (is_trash) {
            frect(8, y + 6, 12, 10, rgb(150, 160, 175));
            frect(7, y + 4, 14, 2, rgb(110, 120, 135));
            frect(11, y + 3, 6, 1, rgb(110, 120, 135));
            frect(10, y + 9, 1, 6, rgb(214, 220, 230));
            frect(13, y + 9, 1, 6, rgb(214, 220, 230));
        } else {
            frect(8, y + 6, 13, 9, d->browsable ? rgb(120, 144, 176) : rgb(180, 180, 180));
            frect(8, y + 9, 13, 3, rgb(232, 240, 250));
        }
        char lb[64];
        if (is_thispc) {
            e_strcpy(lb, gui64_tr("This PC", "此电脑"), (int)sizeof(lb));
        } else if (is_trash) {
            e_strcpy(lb, gui64_tr("Recycle Bin", "回收站"), (int)sizeof(lb));
        } else {
            e_strcpy(lb, d->name, (int)sizeof(lb));
            if (d->letter) {
                e_strcat(lb, " (", (int)sizeof(lb));
                char t[3]; t[0] = d->letter; t[1] = ')'; t[2] = 0;
                e_strcat(lb, t, (int)sizeof(lb));
            }
        }
        const bool bright = is_thispc || is_trash || (d && d->browsable);
        txt_clip(26, y + 4, lb, bright ? C_EXP_TEXT : C_EXP_DIM, EXP_NAV_W - 30);
    }
}
static void draw_status(void) {
    const int y = EXP_CONTENT_Y + exp_content_h64();
    frect(0, y, exp_client_w64(), EXP_STATUS_H, C_EXP_STATUS);
    frect(0, y, exp_client_w64(), 1, C_EXP_LINE);
    char buf[96];
    e_strcpy(buf, "", (int)sizeof(buf));
    if (g_mode == 1) {
        char t[16];
        u2s(t, (uint64_t)g_items);
        e_strcat(buf, t, (int)sizeof(buf));
        // ★ v0.11.6：回收站视图明说是回收站（状态栏是用户唯一一眼能看出"这里不是普通文件夹"的地方）
        if (g_trash) e_strcat(buf, gui64_tr(" items in Recycle Bin", " 个项目（回收站）"), (int)sizeof(buf));
        else e_strcat(buf, gui64_tr(" items", " 个项目"), (int)sizeof(buf));
    } else {
        char t[16];
        u2s(t, (uint64_t)g_items);
        e_strcat(buf, t, (int)sizeof(buf));
        e_strcat(buf, gui64_tr(" drives", " 个驱动器"), (int)sizeof(buf));
    }
    if (g_mode == 1 && g_sel >= 0 && g_sel < g_items && g_sel < EXP_MAX_ITEMS) {
        e_strcat(buf, gui64_tr("   |  selected: ", "   |  选中："), (int)sizeof(buf));
        e_strcat(buf, g_ents[g_sel].name, (int)sizeof(buf));
        if (g_ents[g_sel].type == VFS64_TYPE_FILE) {
            char s[32];
            fmt_bytes64(g_ents[g_sel].size, s, (int)sizeof(s));
            e_strcat(buf, "  ", (int)sizeof(buf));
            e_strcat(buf, s, (int)sizeof(buf));
        }
        if (sel_count() > 1) {                         // ★ 批次 J：多选时补一句"等 N 项"
            char t[16];
            u2s(t, (uint64_t)sel_count());
            e_strcat(buf, gui64_tr(" (+", "（共 "), (int)sizeof(buf));
            e_strcat(buf, t, (int)sizeof(buf));
            e_strcat(buf, gui64_tr(")", " 项）"), (int)sizeof(buf));
        }
        // ★ v0.11.6：回收站里选中的是"删掉的那一项"，用户最想知道它原来在哪
        if (g_trash) {
            char orig[VFS64_PATH_MAX];
            const int v = exp_trash_vol();
            if (v >= 0 && trash64_orig_of64(v, g_ents[g_sel].name, orig, (int)sizeof(orig)) == 0) {
                e_strcat(buf, "  <- ", (int)sizeof(buf));
                e_strcat(buf, orig, (int)sizeof(buf));
            }
        }
    }
    txt_clip(8, y + 4, buf, C_EXP_DIM, 300);
    // 当前盘符容量（Win10 状态栏右侧也有容量信息）
    if (g_mode == 1 && g_cur_drive_ok && g_cur_drive.total_known && g_cur_drive.free_known) {
        char a[32], b[32], r[96];
        fmt_kb64(g_cur_drive.free_kb, a, (int)sizeof(a));
        fmt_kb64(g_cur_drive.total_kb, b, (int)sizeof(b));
        e_strcpy(r, a, (int)sizeof(r));
        e_strcat(r, gui64_tr(" free of ", " 可用，共 "), (int)sizeof(r));
        e_strcat(r, b, (int)sizeof(r));
        txt_clip(EXP_CONTENT_X + exp_content_w64() - tw(r) - 6, y + 4, r, C_EXP_DIM, exp_content_w64());
    }
    // ★ 批次 J：操作提示（"再按一次 Delete 确认"等）—— 原来画在工具栏行，现在工具栏放了文件操作按钮，
    // 提示移到状态栏中段（红棕色，肉眼可见；自动验收按颜色像素判定"用户真的看到了提示"）。
    if (g_msg[0] && (int32_t)(ticks64() - g_msg_tick) < 0)
        txt_clip(310, y + 4, g_msg, rgb(160, 60, 60), EXP_CONTENT_X + exp_content_w64() - 316);
}
static void draw_filemenu(void) {
    if (!g_menu_open) return;
    // ★★ v0.11.1 统一 UI：旧版是 `frect` 直角白底 + `drect` 灰边 + 硬编码颜色 ——
    //   与桌面右键菜单/开始菜单/停靠栏菜单**完全不是一套**（用户实测的"样式脱节"）。
    //   现在走全系统同一个弹层组件：p2ui_popup64 = 亚克力 + 圆角（THEME64_POP_R_SMALL）
    //   + 双层浅阴影 + 1px 高光边，颜色全部来自 Theme64Tokens（暗色主题自动跟随）。
    //   几何一字不改（170x56 / 行高 26）：命中与既有验收坐标保持不变，只改"怎么画"。
    const Theme64Tokens* t = theme64_tokens64();
    const int x = 8, y = EXP_TOOLBAR_H, w = 170, h = 56;
    const char* items[2];
    items[0] = gui64_tr("Open Terminal", "打开终端");
    items[1] = gui64_tr("Close window", "关闭窗口");
    // ★ v0.12.8：圆角/行距/高亮与**桌面右键菜单**逐像素同一口径（原来用 POP_R_SMALL=10 且行内
    //   文字按 +5 硬定位 -> 26px 行高里 22px 字身溢到下一条，看着"崩坏"）。
    // ★★ v0.12.10（Bug 2 坐标系撕裂）：本文件的绘制有**两套坐标空间**，混用就会撕裂：
    //     * frect/drect/txt/txt_clip  -> 内部加 g_ox/g_oy（客户区原点），吃**客户区坐标**
    //     * p2ui_*/gfx64_*（以及 text_clip）-> 屏幕**绝对坐标**
    //   旧代码把客户区坐标直接喂给 p2ui_popup64：底板画在 (x,y) 绝对位置，而文字走
    //   txt_clip 画在 (client_x+x, client_y+y) —— 两者相差**整个窗口原点**，正是用户看到的
    //   "底板在左上、文字/圆点飘到右下、角对角叠在一起"。这里统一：弹层里所有 p2ui/gfx 调用
    //   都从同一个绝对原点 (px,py) 出发，原点 = 底板左上角。
    const int px = g_ox + x, py = g_oy + y;
    p2ui_popup64(px, py, w, h, THEME64_POP_R, THEME64_POP_R,
                 t, t->client_bg, t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    for (int i = 0; i < 2; i++) {
        const int iy = py + 2 + i * 26;
        if (g_hover_id == IDC_FILE + 10 + i)
            gfx64_fill_round64(px + 4, iy + 2, w - 8, 24 - 4 + 2, THEME64_R_BUTTON, t->sel_bg, 110);
        p2ui_text64(px + 12, iy + (24 - p2ui_line_h64()) / 2, items[i], t->text);
    }
}
// ==================== ★ 批次 J：右键菜单 / 内联编辑 / 属性面板 / 框选 的绘制 ====================
static void draw_ctxmenu(void) {
    if (!g_ctx_open) return;
    // ★★ v0.11.1 统一 UI：右键菜单是用户点名的那条"视觉毒瘤"。
    //   旧版 `frect(255,255,255)` 直角白底 + `drect` 灰边，与桌面右键菜单（desktopops64.cpp
    //   的 p2ui_popup64 + THEME64_POP_R=14）不是一套。现在统一：
    //     * 底：p2ui_popup64（亚克力 + 圆角 + 双层阴影 + 1px 高光边）
    //     * hover：gfx64_fill_round64(..., THEME64_R_BUTTON, t->sel_bg, 110) —— 与桌面菜单同一个圆角高亮
    //     * 文字颜色：t->text / t->text_dim（不再硬编码 C_EXP_TEXT/C_EXP_DIS）
    //   几何（EXP_CTX_W / EXP_CTX_ITEM_H / 偏移 2）保持不变 —— 命中测试与既有验收坐标不受影响。
    const Theme64Tokens* t = theme64_tokens64();
    const int x = g_ctx_x, y = g_ctx_y, h = exp_ctx_height();
    // ★ v0.12.8：与桌面菜单**同一口径**（半径 POP_R、左侧强调圆点、行内垂直居中、圆角 hover 内缩 2px）
    // ★★ v0.12.10（Bug 2 坐标系撕裂）：底板 + 高亮 + 圆点 + 文字**全部从同一个绝对原点
    //   (px,py) 出发**（px,py = 底板左上角 = 客户区坐标 + 窗口原点）。原来底板/高亮/圆点吃
    //   客户区坐标当绝对坐标用，文字走 txt_clip 又加了一遍原点 -> 相差一个窗口原点，用户实测
    //   就是"底板在左边、文字和图标飞到右下角、角对角叠"。文字改用 text_clip（绝对坐标版本），
    //   与底板同一个原点，不再有第二套坐标。
    const int px = g_ox + x, py = g_oy + y;
    p2ui_popup64(px, py, EXP_CTX_W, h, THEME64_POP_R, THEME64_POP_R,
                 t, t->client_bg, t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    const int line_h = p2ui_line_h64();
    for (int k = 0; k < exp_ctx_count(); k++) {
        const int iy = py + 2 + k * EXP_CTX_ITEM_H;
        const bool en = exp_ctx_enabled(k);
        if (en && g_hover_id == IDC_CTX_BASE + k)
            gfx64_fill_round64(px + 4, iy + 2, EXP_CTX_W - 8, EXP_CTX_ITEM_H - 4,
                               THEME64_R_BUTTON, t->sel_bg, 110);
        const uint32_t fg = en ? t->text : t->text_dim;
        // 左侧圆点：可用项 = 强调色（与桌面菜单同一个 3px 圆点），置灰项 = 暗色小点
        if (en) p2ui_fill_circle64(px + 10, iy + EXP_CTX_ITEM_H / 2, 3, t->accent, 220);
        else    p2ui_fill_circle64(px + 10, iy + EXP_CTX_ITEM_H / 2, 3, fg, 200);
        // 文字垂直居中（原来硬编码 +5，26px 行里 22px 字身会溢到下一条 —— 看着像"排版崩了"）
        int ty = iy + (EXP_CTX_ITEM_H - line_h) / 2;
        if (ty < iy + 1) ty = iy + 1;
        text_clip(px + 22, ty, exp_ctx_label(k), fg, EXP_CTX_W - 30);
    }
}
// 内联编辑框（重命名：画在条目自己的名字行上；新建文件夹：画在"下一个空位"）
static void draw_edit(void) {
    if (g_edit_mode == EXP_EDIT_NONE) return;
    int cx = 0, cy = 0, cw = 0, ch = 0;
    const int anchor = (g_edit_mode == EXP_EDIT_RENAME) ? g_edit_item : g_items;
    exp_cell_rect(anchor, &cx, &cy, &cw, &ch);
    if (g_view == 0) { cy += 40; ch = 16; }        // 图标视图：名字在图标下面那一行
    frect(cx, cy, cw, ch, C_EXP_EDIT_BG);
    drect(cx, cy, cw, ch, C_EXP_EDIT_LINE);
    txt_clip(cx + 2, cy + 2, g_edit_buf, C_EXP_TEXT, cw - 6);
    frect(cx + 3 + tw(g_edit_buf), cy + 3, 1, 10, C_EXP_EDIT_LINE);   // 光标（简单竖线）
}
static void draw_props(void) {
    if (!g_props_open) return;
    const int x = EXP_CONTENT_X + 20, y = EXP_CONTENT_Y + 18, w = 330, h = 132;
    // ★★ v0.11.1 统一 UI：属性面板原来也是直角白底 + 硬编码 rgb(240,240,240)/rgb(0,60,120)。
    //   现在与菜单同一套：圆角弹窗底 + 主题标题色 + 主题分隔线。
    const Theme64Tokens* t = theme64_tokens64();
    // ★ v0.12.10（同 Bug 2）：p2ui_popup64 / p2ui_text64 吃**绝对坐标**，下面的
    //   txt/txt_clip/frect 自己加 g_ox/g_oy —— 这里给 p2ui 那两处补上窗口原点，
    //   否则属性面板的底板与标题会相对正文整体错开一个窗口原点。
    const int px = g_ox + x, py = g_oy + y;
    p2ui_popup64(px, py, w, h, THEME64_POP_R, THEME64_POP_R,
                 t, t->client_bg, t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    p2ui_text64(px + 12, py + 6, gui64_tr("Properties", "属性"), t->accent);
    frect(x + 8, y + 24, w - 16, 1, t->sel_border);   // 主题分隔线（Theme64Tokens 没有 line 字段）
    int ly = y + 24;
    const int lh = 19;
    txt(x + 12, ly, gui64_tr("Name:", "名称："), t->text_dim);
    txt_clip(x + 84, ly, g_props_name, t->text, w - 96); ly += lh;
    txt(x + 12, ly, gui64_tr("Type:", "类型："), t->text_dim);
    txt_clip(x + 84, ly, g_props_kind, t->text, w - 96); ly += lh;
    txt(x + 12, ly, gui64_tr("Size:", "大小："), t->text_dim);
    txt_clip(x + 84, ly, g_props_size, t->text, w - 96); ly += lh;
    txt(x + 12, ly, gui64_tr("Modified:", "修改日期："), t->text_dim);
    txt_clip(x + 84, ly, g_props_mtime[0] ? g_props_mtime : "-", t->text, w - 96); ly += lh;
    txt(x + 12, ly, gui64_tr("Volume:", "所在卷："), t->text_dim);
    txt_clip(x + 84, ly, g_props_vol, t->text, w - 96);
    txt_clip(x + 12, y + h - 16, g_props_path, t->text_dim, w - 24);
}
// 框选矩形（内核没有 alpha 混合：用浅蓝填充 + 蓝边框近似 Win10 的半透明选择框）
static void draw_selbox(void) {
    if (!g_box_active) return;
    const int x0 = (g_box_x0 < g_box_x1) ? g_box_x0 : g_box_x1;
    const int y0 = (g_box_y0 < g_box_y1) ? g_box_y0 : g_box_y1;
    const int bw = (g_box_x0 < g_box_x1) ? (g_box_x1 - g_box_x0) : (g_box_x0 - g_box_x1);
    const int bh = (g_box_y0 < g_box_y1) ? (g_box_y1 - g_box_y0) : (g_box_y0 - g_box_y1);
    if (bw < 2 || bh < 2) return;
    frect(x0, y0, bw, bh, C_EXP_BOX_IN);
    drect(x0, y0, bw, bh, C_EXP_BOX_LINE);
}
// ★ 修复（①）证据行：客户区/内容区几何 + 网格列行数。只在**重排发生时**打（拖边框缩放会各打一行），
//   验收脚本靠它拿"缩放前的列数"与"缩放后的列数"（列数随宽度变化）+ 裁剪矩形 = 客户区派生值。
static void exp_log_layout64(const Window* w) {
    static int last_cw = -1, last_ch = -1, last_cols = -1, last_rows = -1;
    const int cw = w ? w->client_w : exp_client_w64();
    const int ch = w ? w->client_h : exp_client_h64();
    const int cols = icon_cols(), rows = vis_rows();
    if (cw == last_cw && ch == last_ch && cols == last_cols && rows == last_rows) return;
    last_cw = cw; last_ch = ch; last_cols = cols; last_rows = rows;
    dbg64_line_begin64();
    dbg64_str("[UI] exp layout client=");
    dbg64_dec((uint64_t)cw);
    dbg64_str("x");
    dbg64_dec((uint64_t)ch);
    dbg64_str(" content=");
    dbg64_dec((uint64_t)EXP_CONTENT_X);
    dbg64_str(",");
    dbg64_dec((uint64_t)EXP_CONTENT_Y);
    dbg64_str(" ");
    dbg64_dec((uint64_t)exp_content_w64());
    dbg64_str("x");
    dbg64_dec((uint64_t)exp_content_h64());
    dbg64_str(" cols=");
    dbg64_dec((uint64_t)cols);
    dbg64_str(" rows=");
    dbg64_dec((uint64_t)rows);
    dbg64_str(" view=");
    dbg64_str(g_view ? "details" : "icons");
    dbg64_str(" card_w=");
    dbg64_dec((uint64_t)exp_card_w64());
    dbg64_nl();
    dbg64_line_end64();
}
static void exp_draw(Window* w) {
    g_ox = w->client_x;             // 客户区相对坐标 -> 屏幕坐标（见上面的绘制坐标约定）
    g_oy = w->client_y;
    // 按下反馈到期 -> 清掉并标脏（"点击有可见反馈"的收尾）
    if (g_press_id != IDC_NONE && (int32_t)(ticks64() - g_press_tick) >= 0) {
        g_press_id = IDC_NONE;
        gui64_dirty(w->client_x, w->client_y, w->client_w, EXP_TOOLBAR_H + EXP_ADDR_H);
    }
    fb_fill_rect(w->client_x, w->client_y, w->client_w, w->client_h, C_EXP_BG);   // 绝对坐标：客户区底色
    // hover 计算（鼠标在客户区内才高亮；状态变化时把两处按钮都标脏）
    int hov = IDC_NONE;
    {
        const int mx = mouse_get_x() - w->client_x;
        const int my = mouse_get_y() - w->client_y;
        if (mx >= 0 && my >= 0 && mx < w->client_w && my < w->client_h) {
            int ci = -1;
            hov = btn_id_at(mx, my, &ci);
            if (hov == IDC_NONE && g_menu_open && mx >= 8 && mx < 178 && my >= EXP_TOOLBAR_H && my < EXP_TOOLBAR_H + 56)
                hov = IDC_FILE + 10 + (my - EXP_TOOLBAR_H - 2) / 26;
            if (hov == IDC_NONE && g_ctx_open && mx >= g_ctx_x && mx < g_ctx_x + EXP_CTX_W &&
                my >= g_ctx_y + 2 && my < g_ctx_y + 2 + exp_ctx_count() * EXP_CTX_ITEM_H)
                hov = IDC_CTX_BASE + (my - g_ctx_y - 2) / EXP_CTX_ITEM_H;
        }
    }
    if (hov != g_hover_id) {
        g_hover_id = hov;
        gui64_dirty(w->client_x, w->client_y, w->client_w, EXP_TOOLBAR_H + EXP_ADDR_H);
        if (hov >= IDC_FILE + 10 && hov < IDC_CTX_BASE) gui64_dirty(w->client_x + 8, w->client_y + EXP_TOOLBAR_H, 176, 60);
        if (g_ctx_open) gui64_dirty(w->client_x + g_ctx_x, w->client_y + g_ctx_y, EXP_CTX_W, exp_ctx_height());
    }
    // 内容区（自己再设一次裁剪：内容不得溢出到导航窗格/状态栏）
    // ★ 修复（①）：裁剪矩形 = **当前客户区**里的内容区（原来是编译期常量，放大窗口后多出来的
    //   区域画不到 -> "内容不随尺寸变化"）。参数逐一取自 exp_content_w64()/h64()。
    exp_log_layout64(w);
    fb_set_clip(w->client_x + EXP_CONTENT_X, w->client_y + EXP_CONTENT_Y,
                exp_content_w64(), exp_content_h64());
    draw_content();
    draw_selbox();                                     // ★ 批次 J：框选矩形（画在内容之上、菜单之下）
    fb_set_clip(w->client_x, w->client_y, w->client_w, w->client_h);
    draw_toolbar();
    draw_addr();
    draw_nav();
    draw_filemenu();
    draw_props();                                      // ★ 批次 J：属性面板
    draw_ctxmenu();                                    // ★ 批次 J：右键菜单（最上层）
    draw_edit();                                       // ★ 批次 J：内联编辑框（菜单之上，避免被盖）
    draw_openwith();                                   // ★ P8：选择应用打开（最上层；Token 阴影+圆角+半透明）
    draw_status();
    fb_set_clip(w->client_x, w->client_y, w->client_w, w->client_h);   // 把外壳的客户区裁剪还回去（勿 reset）
}

// ==================== 命中测试 / 点击 ====================
static int hit_card(int cx, int cy) {
    if (g_mode != 0) return -1;
    if (cx < EXP_CARD_X || cx >= EXP_CARD_X + exp_card_w64()) return -1;
    for (int i = g_scroll; i < g_drive_n; i++) {
        const int y = EXP_CARD_TOP + (i - g_scroll) * (EXP_CARD_H + EXP_CARD_GAP);
        if (cy >= y && cy < y + EXP_CARD_H) return i;
        if (cy < y) break;
    }
    return -1;
}
static int hit_item(int cx, int cy) {
    if (g_mode != 1) return -1;
    const int rx = cx - EXP_CONTENT_X, ry = cy - EXP_CONTENT_Y;
    if (rx < 0 || ry < 0 || rx >= exp_content_w64() || ry >= exp_content_h64()) return -1;
    if (g_view == 0) {
        if (ry < 2) return -1;
        const int cols = icon_cols();
        const int col = rx / EXP_ICON_CELL_W, row = (ry - 2) / EXP_ICON_CELL_H;
        const int k = row * cols + col;
        const int i = g_scroll + k;
        if (k < 0 || i >= g_items) return -1;
        return i;
    }
    if (ry < EXP_DET_ROW_Y - EXP_CONTENT_Y) return -1;
    const int row = (ry - (EXP_DET_ROW_Y - EXP_CONTENT_Y)) / EXP_DET_ROW_H;
    const int i = g_scroll + row;
    if (i >= g_items) return -1;
    return i;
}
static int hit_nav(int cx, int cy, int* out_kind) {
    // 返回节点下标（0 = 此电脑，1..n = 驱动器）；-1 = 没命中。out_kind: 0 此电脑 1 可浏览盘 2 不可浏览
    if (out_kind) *out_kind = 0;
    if (cx < 0 || cx >= EXP_NAV_W) return -1;
    const int ry = cy - (EXP_CONTENT_Y + EXP_NAV_TOP);
    if (ry < 0) return -1;
    const int i = ry / EXP_NAV_ROW_H;
    if (i > g_drive_n + 1) return -1;                 // ★ v0.11.6：多一行"回收站"（节点号 g_drive_n+1）
    if (i == 0) return 0;
    if (i == g_drive_n + 1) { if (out_kind) *out_kind = 1; return i; }
    const int di = i - 1;
    if (out_kind) *out_kind = g_drives[di].browsable ? 1 : 2;
    return i;
}

static void exp_click(Window* w, int cx, int cy) {
    const int sx = w->client_x + cx, sy = w->client_y + cy;
    // ★ P8：选择应用打开对话框打开时，鼠标事件先给它（面板内不穿透到内容区）
    if (g_ow_dlg) {
        exp_log_click(cx, cy, sx, sy, "openwith");
        (void)exp_openwith_click(cx, cy);
        return;
    }
    int crumb = -1;
    int id = btn_id_at(cx, cy, &crumb);
    char hit[24];
    e_strcpy(hit, "none", (int)sizeof(hit));
    if (id == IDC_CRUMB) { e_strcpy(hit, "crumb:", (int)sizeof(hit)); { char t[8]; u2s(t, (uint64_t)crumb); e_strcat(hit, t, (int)sizeof(hit)); } }
    else if (id == IDC_FILE) e_strcpy(hit, "btn:file", (int)sizeof(hit));
    else if (id == IDC_COMPUTER) e_strcpy(hit, "btn:computer", (int)sizeof(hit));
    else if (id == IDC_VIEW) e_strcpy(hit, "btn:view", (int)sizeof(hit));
    else if (id == IDC_BACK) e_strcpy(hit, "btn:back", (int)sizeof(hit));
    else if (id == IDC_FWD) e_strcpy(hit, "btn:fwd", (int)sizeof(hit));
    else if (id == IDC_UP) e_strcpy(hit, "btn:up", (int)sizeof(hit));
    else if (id == IDC_MKDIR)  e_strcpy(hit, "btn:mkdir", (int)sizeof(hit));
    else if (id == IDC_COPY)   e_strcpy(hit, "btn:copy", (int)sizeof(hit));
    else if (id == IDC_CUT)    e_strcpy(hit, "btn:cut", (int)sizeof(hit));
    else if (id == IDC_PASTE)  e_strcpy(hit, "btn:paste", (int)sizeof(hit));
    else if (id == IDC_RENAME) e_strcpy(hit, "btn:rename", (int)sizeof(hit));
    else if (id == IDC_DEL)    e_strcpy(hit, "btn:del", (int)sizeof(hit));
    if (id == IDC_NONE) {
        const int ic = hit_card(cx, cy);
        const int ii = hit_item(cx, cy);
        int nk = 0;
        const int ni = hit_nav(cx, cy, &nk);
        if (ic >= 0) { e_strcpy(hit, "card:", (int)sizeof(hit)); { char t[8]; u2s(t, (uint64_t)ic); e_strcat(hit, t, (int)sizeof(hit)); } }
        else if (ii >= 0) { e_strcpy(hit, "item:", (int)sizeof(hit)); { char t[8]; u2s(t, (uint64_t)ii); e_strcat(hit, t, (int)sizeof(hit)); } }
        else if (ni >= 0) { e_strcpy(hit, "nav:", (int)sizeof(hit)); { char t[8]; u2s(t, (uint64_t)ni); e_strcat(hit, t, (int)sizeof(hit)); } }
    }
    exp_log_click(cx, cy, sx, sy, hit);
    g_press_id = (id != IDC_NONE) ? id : IDC_NONE;
    g_press_tick = ticks64() + ms_to_ticks64(120);      // 120ms 的按下反馈
    // ★ 批次 L：双击窗口按**包到达时刻**判定（input.h 的 mouse_press_tick64）：GUI 回调可能被一帧
    //   重绘/调度拖后，用回调时刻会把用户/注入的双击误判成两次单击（实测宿主负载高时回调间隔 >500ms，
    //   虽然两次按下包只隔 ~200ms -> 目录双击丢了、后面一串操作跟着错位）。
    const uint32_t pt = mouse_press_tick64();
    const int32_t pt_gap = (int32_t)(pt - g_last_tick);
    const bool dbl_ok = (pt_gap >= 0) && (pt_gap <= (int32_t)ms_to_ticks64(EXP_CLICK_MS));

    // ---- 文件菜单打开时优先处理菜单 ----
    if (g_menu_open) {
        const int mx = cx, my = cy;
        if (mx >= 8 && mx < 178 && my >= EXP_TOOLBAR_H && my < EXP_TOOLBAR_H + 56) {
            const int it = (my - EXP_TOOLBAR_H - 2) / 26;
            g_menu_open = 0;
            dbg64_line_begin64();
            dbg64_str("[UI] explorer menu item=");
            dbg64_dec((uint64_t)it);
            dbg64_nl();
            dbg64_line_end64();
            if (it == 0) { app_term_open64(); return; }
            if (it == 1) { gui64_destroy_window(w); return; }
            return;
        }
        g_menu_open = 0;
        gui64_invalidate_window(w);
        return;
    }
    // ---- ★ 批次 J：内联编辑 / 右键菜单 / 属性面板：点别处 = 关掉（Win10 语义），且这一下不再做别的 ----
    if (g_edit_mode != EXP_EDIT_NONE) {
        int ex = 0, ey = 0, ew = 0, eh = 0;
        const int anchor = (g_edit_mode == EXP_EDIT_RENAME) ? g_edit_item : g_items;
        exp_cell_rect(anchor, &ex, &ey, &ew, &eh);
        if (g_view == 0) { ey += 40; eh = 16; }
        if (!(cx >= ex && cx < ex + ew && cy >= ey && cy < ey + eh)) exp_edit_cancel();
        return;
    }
    if (g_ctx_open) {
        const int k = (cy - g_ctx_y - 2) / EXP_CTX_ITEM_H;
        if (cx >= g_ctx_x && cx < g_ctx_x + EXP_CTX_W && cy >= g_ctx_y + 2 && k >= 0 && k < exp_ctx_count()) {
            if (exp_ctx_enabled(k)) { exp_ctx_activate(k); return; }
            if (g_ro) exp_roact("menu");
            else exp_msg(gui64_tr("That action is not available", "该操作当前不可用"));
            exp_ctx_close();
            return;
        }
        exp_ctx_close();
        return;                                    // 点菜单外面：这一下只关菜单（不误触发下面的按钮/条目）
    }
    if (g_props_open) { g_props_open = 0; gui64_invalidate_window(w); return; }
    // ---- ★ 批次 J：文件操作按钮（置灰的点了只给提示，不做事）----
    if (id >= IDC_MKDIR && id <= IDC_DEL) {
        if (!exp_tb_enabled(id)) { if (g_ro) exp_roact("toolbar"); else exp_msg(gui64_tr("That action is not available", "该操作当前不可用")); return; }
        // ★ v0.11.6：回收站视图里同一组按钮换成「恢复 / 永久删除 / 清空」（几何与 id 一字不改，
        //   只换语义 —— 既有验收脚本按坐标点按钮的位置因此全部照旧）。
        if (exp_trash_mode()) {
            if (id == IDC_MKDIR)      exp_trash_restore();
            else if (id == IDC_COPY)  exp_trash_purge_request();
            else                      exp_trash_empty_request();
            return;
        }
        if (id == IDC_MKDIR)       exp_edit_begin(EXP_EDIT_MKDIR, -1);
        else if (id == IDC_COPY)   exp_clip_set(1);
        else if (id == IDC_CUT)    exp_clip_set(2);
        else if (id == IDC_PASTE)  exp_paste();
        else if (id == IDC_RENAME) exp_edit_begin(EXP_EDIT_RENAME, g_sel);
        else                       exp_delete_request();
        return;
    }
    // ---- 工具栏 / 地址栏 ----
    if (id == IDC_FILE) { g_menu_open = 1; gui64_invalidate_window(w); return; }
    if (id == IDC_COMPUTER) { exp_nav_to(0, 0, "/"); return; }
    if (id == IDC_VIEW) {
        g_view = g_view ? 0 : 1;
        g_scroll = clamp_scroll_pure(g_scroll, g_items, per_page());
        exp_log_view();
        gui64_invalidate_window(w);
        return;
    }
    if (id == IDC_BACK) { exp_back(); return; }
    if (id == IDC_FWD) { exp_forward(); return; }
    if (id == IDC_UP) { exp_up(); return; }
    if (id == IDC_CRUMB) { crumb_activate(crumb); return; }

    // ---- 导航窗格 ----
    {
        int nk = 0;
        const int ni = hit_nav(cx, cy, &nk);
        if (ni >= 0) {
            if (ni == 0) { exp_nav_to(0, 0, "/"); return; }
            // ★ v0.11.6：导航窗格最后一行 = 回收站（节点号 = g_drive_n + 1，驱动器节点号不变）
            if (ni == g_drive_n + 1) { exp_trash_enter(); return; }
            const DriveInfo64* d = &g_drives[ni - 1];
            if (!d->browsable) {
                exp_msg(gui64_tr("This entry is not browsable", "该条目不可浏览"));
                dbg64_line_begin64();
                dbg64_str("[UI] explorer nav skip name=");
                dbg64_str(d->name);
                dbg64_str(" reason=not-browsable");
                dbg64_nl();
                dbg64_line_end64();
                return;
            }
            if (d->letter != g_letter || g_mode == 0) {
                if (exp_enter_drive_letter(d->letter) == 0) exp_nav_to(1, d->letter, "/");
            }
            return;
        }
    }
    // ---- 内容区 ----
    if (g_mode == 0) {
        const int ci = hit_card(cx, cy);
        if (ci < 0) { g_sel = -1; return; }
        g_sel = ci;
        const DriveInfo64* d = &g_drives[ci];
        if (dbl_ok && g_last_item == ci) {
            g_last_item = -1;
            exp_log_dbl("card", ci, pt_gap);           // ★ 批次 L：双击成立（gap = 包到达间隔）
            if (!d->browsable) {
                exp_msg((d->skip == DRV64_SKIP_ESP)
                        ? gui64_tr("EFI System Partition: not browsable",
                                   "EFI 系统分区：不浏览（避免碰坏引导）")
                        : gui64_tr("Unknown file system: not browsable", "未识别文件系统：不浏览"));
                return;
            }
            if (exp_enter_drive_letter(d->letter) == 0) exp_nav_to(1, d->letter, "/");
            return;
        }
        g_last_item = ci;
        g_last_tick = pt;                              // ★ 批次 L：存**包到达**时刻（双击窗口的基准）
        gui64_invalidate_window(w);
        return;
    }
    // 目录视图：滚动条 / 条目
    {
        const int rx = cx - EXP_CONTENT_X, ry = cy - EXP_CONTENT_Y;
        ExpSbGeom64 sb;
        const bool sb_on = exp_sb_geom64(&sb);
        if (sb_on && rx >= exp_content_w64() - 12 && ry >= 0 && ry < exp_content_h64()) {
            // ★ v0.12.13：**先判 thumb**（缺陷 #4）。旧实现里这个分支只有"箭头 1 行 / 上下半页"，
            //   thumb 上的按下被当成"翻页"，松开也不结算 —— 用户看到的就是"thumb 拖不动"。
            //   命中用 exp_sb_geom64 的同一份几何（与绘制同源），抓起后申请捕获，
            //   之后的每一帧位移由 exp_mouse_move -> exp_sb_drag_track 处理。
            if (cy >= sb.ty && cy < sb.ty + sb.th && sb.th < sb.h) {
                g_sb_drag = 1;
                g_sb_drag_dy = cy - sb.ty;                       // 抓取点相对 thumb 顶的偏移（不跳）
                gui64_capture_mouse64(w, "explorer-scrollbar");
                dbg64_line_begin64();
                dbg64_str("[UI] explorer scrollbar grab thumb_y=");
                dbg64_dec((uint64_t)sb.ty);
                dbg64_str(" th=");
                dbg64_dec((uint64_t)sb.th);
                dbg64_str(" top=");
                dbg64_dec((uint64_t)g_scroll);
                dbg64_nl();
                dbg64_line_end64();
                return;
            }
            int s = g_scroll;
            if (ry < 14) s -= 1;                               // 上箭头
            else if (ry > exp_content_h64() - 14) s += 1;          // 下箭头
            else if (ry < exp_content_h64() / 2) s -= per_page();  // 上半页
            else s += per_page();
            s = clamp_scroll_pure(s, g_items, per_page());
            if (s != g_scroll) {
                g_scroll = s;
                exp_log_scroll64();                            // ★ v0.12.13：打点收进一个函数，格式不变
            }
            gui64_invalidate_window(w);
            return;
        }
        const int ii = hit_item(cx, cy);
        if (ii < 0) {
            // 空白处：清选择 + **开始框选**（左键按下起框，由 on_tick 跟踪拖动/松开）
            sel_clear();
            g_sel = -1;
            if (rx >= 0 && ry >= 0 && rx < exp_content_w64() && ry < exp_content_h64()) {
                g_box_active = 1;
                g_box_x0 = g_box_x1 = cx;
                g_box_y0 = g_box_y1 = cy;
            }
            gui64_invalidate_window(w);
            return;
        }
        // ★ 批次 J：Ctrl = 加选/取消，Shift = 范围选，裸点 = 单选（键状态读得到，见 input.cpp 的 kbd_*_pressed）
        // ★ v0.12.13：裸点**已在选中集合里的条目**不再清空重选（缺陷 #3 的根因）。
        //   旧实现无条件 sel_pick(ii,false)，等于"一按下就把多选塌缩成单选"，
        //   后面的多选拖动永远只有一个源。与桌面侧 gui64.cpp:3834 的口径一致：
        //   点未选中项 = 只选它；点已选中项 = 保持集合不变（只把它当拖动源）。
        if (kbd_ctrl_pressed())       { sel_toggle(ii); exp_log_sel(sel_count(), "click"); }
        else if (kbd_shift_pressed()) { sel_range(ii);  exp_log_sel(sel_count(), "click"); }
        else if (!sel_has(ii))        { sel_pick(ii, false); exp_log_sel(sel_count(), "click"); }
        else                          { g_sel = ii; }        // 集合不变，只挪焦点
        // ★ v0.11.1：**装填拖拽源**（按下在条目上且不是双击）。只是"待命"，位移越过阈值才真拖，
        //   所以单击/双击/多选的行为一位都不变。
        if (dbl_ok && g_last_item == ii) {
            g_drag_arm = -1;                           // 双击成立 -> 拖拽源作废
            g_last_item = -1;
            exp_log_dbl("item", ii, pt_gap);           // ★ 批次 L：双击成立（gap = 包到达间隔）
            exp_open_item(ii);
            gui64_invalidate_window(w);
            return;
        }
        g_drag_arm = ii;                               // 待命（屏幕坐标：按下点）
        g_drag_active = 0;
        g_drag_sx = sx;
        g_drag_sy = sy;
        g_last_item = ii;
        g_last_tick = pt;                              // ★ 批次 L：存**包到达**时刻（双击窗口的基准）
        exp_msg("");                                   // 单击条目 = 清掉上一条提示
        gui64_invalidate_window(w);
    }
}

// ==================== 键盘（上下 = 选择/滚动；回车 = 打开；左右 = 后退/前进）====================
static void exp_select_move(int delta) {
    if (g_items <= 0) return;
    int s = (g_sel < 0) ? 0 : g_sel + delta;
    if (s < 0) s = 0;
    if (s > g_items - 1) s = g_items - 1;
    g_sel = s;
    if (s >= 0) sel_pick(s, false);                    // ★ 批次 J：方向键走位 = 单选该条目
    const int pp = per_page();
    int sc = g_scroll;
    if (g_sel < sc) sc = g_sel;
    if (g_sel >= sc + pp) sc = g_sel - pp + 1;
    const int nsc = clamp_scroll_pure(sc, g_items, pp);
    if (nsc != g_scroll) {
        g_scroll = nsc;
        dbg64_line_begin64();
        dbg64_str("[UI] explorer scroll top=");
        dbg64_dec((uint64_t)g_scroll);
        dbg64_str(" items=");
        dbg64_dec((uint64_t)g_items);
        dbg64_nl();
        dbg64_line_end64();
    }
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}
static void exp_tick(Window* w);                       // ★ 批次 J：框选跟踪（窗口 tick，见下）
static void exp_key(Window* w, char c) {
    (void)w;
    const unsigned char uc = (unsigned char)c;
    // ★ P8：选择应用打开对话框打开时，键盘先给它（上/下选择、回车 = 打开、Esc = 取消）
    if (g_ow_dlg) {
        if (uc == 0x1B) { exp_openwith_close("esc"); exp_msg(gui64_tr("Cancelled", "已取消")); return; }
        if (uc == '\n' || uc == '\r') { (void)exp_openwith_commit(); return; }
        if (uc == 0xFD) { if (g_ow_n > 0) g_ow_sel = (g_ow_sel + g_ow_n - 1) % g_ow_n; }      // NAV_UP
        else if (uc == 0xFE) { if (g_ow_n > 0) g_ow_sel = (g_ow_sel + 1) % g_ow_n; }         // NAV_DOWN
        if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
        return;                                                                              // 其它键吃掉
    }
    // ---- ★ 批次 J：内联编辑优先吃键（字符 / 退格 / 回车 / Esc）----
    if (g_edit_mode != EXP_EDIT_NONE) {
        if (uc == 0x1B) { exp_edit_cancel(); return; }                        // Esc = 取消
        if (uc == '\n' || uc == '\r') { exp_edit_commit(); return; }          // 回车 = 确认
        if (uc == 0x08) {                                                     // 退格
            if (g_edit_selall) { g_edit_selall = 0; g_edit_len = 0; g_edit_buf[0] = 0; }   // 全选态的退格 = 清空
            else if (g_edit_len > 0) { g_edit_buf[--g_edit_len] = 0; }
            if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
            return;
        }
        if (uc >= 0x20 && uc <= 0x7E && uc != '/') {                          // 可打印字符（'/' 是路径分隔符，不收）
            // ★ v0.12.13：预填的默认名处于"全选"状态 —— 第一个字符进来先清空，
            //   否则"新建文件夹"再敲 "abc" 会变成 "新建文件夹abc"（用户看不到"全选"，只会觉得输入被吞了前缀）。
            if (g_edit_selall) { g_edit_selall = 0; g_edit_len = 0; g_edit_buf[0] = 0; }
            if (g_edit_len < (int)VFS64_NAME_MAX) {
                g_edit_buf[g_edit_len++] = (char)uc;
                g_edit_buf[g_edit_len] = 0;
            }
            if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
            return;
        }
        return;                                                               // 编辑中其它键不穿透到导航
    }
    switch (uc) {
        // ---- ★ 批次 J：快捷键（键码见 input.h 的 KBD_KEY_*；Ctrl 组合按老口径折成控制字符）----
        case KBD_KEY_DELETE: exp_delete_request(); break;      // Delete = 删除（两次确认）
        case KBD_KEY_F2:     exp_edit_begin(EXP_EDIT_RENAME, g_sel); break;   // F2 = 重命名
        case 0x03: exp_clip_set(1); break;                     // Ctrl+C = 复制
        case 0x18: exp_clip_set(2); break;                     // Ctrl+X = 剪切
        case 0x16: exp_paste(); break;                         // Ctrl+V = 粘贴
        case 0x01: exp_select_all(); break;                    // Ctrl+A = 全选
        // ★ v0.10.5：Ctrl+O = "用其它程序打开"（P8 的选择应用面板）。
        //   为什么放在键盘上而不是右键菜单：EXP_CTX_ITEM_N = 6 的菜单几何已经被
        //   tests/explorer64_test.py 断言，加一项会把绿的测试改红；而双击的默认路由
        //   已经由 kExpRoute 决定（二进制/未知后缀直接拒绝），这里给用户一条
        //   显式的逃生口。Ctrl+字母按老口径折成控制字符：'o' 是第 15 个字母 -> 0x0F。
        case 0x0F:
            if (g_mode == 1 && g_sel >= 0 && g_sel < g_items) {
                exp_openwith_begin(g_sel);
                if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
            }
            break;
        case 0x1B:                                             // Esc = 关菜单/属性，其次取消选择
            if (g_ctx_open) { exp_ctx_close(); break; }
            if (g_props_open) { g_props_open = 0; if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win); break; }
            if (sel_count() > 0) { sel_clear(); g_sel = -1; exp_msg(gui64_tr("Selection cleared", "已取消选择")); }
            if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
            break;
        case 0xFD: exp_select_move(-1); break;         // NAV_UP
        case 0xFE: exp_select_move(+1); break;         // NAV_DOWN
        case 0xFB: exp_back(); break;                  // NAV_LEFT
        case 0xFC: exp_forward(); break;               // NAV_RIGHT
        case '\t':                                     // Tab = 图标视图 <-> 详细信息视图（键盘等同"查看"）
            g_view = g_view ? 0 : 1;
            g_scroll = clamp_scroll_pure(g_scroll, g_items, per_page());
            exp_log_view();
            if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
            break;
        case '\n': case '\r':
            if (g_items > 0 && g_sel < 0) g_sel = g_scroll;
            if (g_mode == 0) {
                if (g_sel >= 0 && g_sel < g_drive_n && g_drives[g_sel].browsable) {
                    if (exp_enter_drive_letter(g_drives[g_sel].letter) == 0)
                        exp_nav_to(1, g_drives[g_sel].letter, "/");
                }
            } else if (g_sel >= 0) {
                exp_open_item(g_sel);
            }
            break;
        default: break;
    }
}
// ==================== ★ 批次 J：框选（空白拖动；窗口 API 没有"移动/释放"回调，所以用 on_tick 跟）====
// 每帧读一次鼠标：左键还按着就更新矩形 + 实时选中框内条目；左键松开就收敛 + 打点。
// 与桌面外壳的 selbox（gui64.cpp）同一思路，只是这里没有独立的消息循环，所以挂在窗口 tick 上。
static void exp_box_finish(Window* w) {
    g_box_active = 0;
    const int bw = (g_box_x0 < g_box_x1) ? (g_box_x1 - g_box_x0) : (g_box_x0 - g_box_x1);
    const int bh = (g_box_y0 < g_box_y1) ? (g_box_y1 - g_box_y0) : (g_box_y0 - g_box_y1);
    if (bw < EXP_BOX_MIN && bh < EXP_BOX_MIN) {          // 太小的拖动 = 单击空白：只清选择
        if (gui64_window_alive(w)) gui64_invalidate_window(w);
        return;
    }
    sel_clear();
    int n = 0, last = -1;
    const int lim = (g_items < EXP_MAX_ITEMS) ? g_items : (int)EXP_MAX_ITEMS;
    for (int i = 0; i < lim; i++) {
        if (!exp_cell_hits_box(i)) continue;
        sel_mark(i, true);
        n++;
        last = i;
    }
    g_sel_n = n;
    g_sel = last;
    exp_log_sel(n, "box");                               // 验收按这行断言"框选 N 个"
    char m[64];
    e_strcpy(m, gui64_tr("Box selected ", "框选 "), (int)sizeof(m));
    { char t[8]; u2s(t, (uint64_t)n); e_strcat(m, t, (int)sizeof(m)); }
    e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
    exp_msg(m);
    if (gui64_window_alive(w)) gui64_invalidate_window(w);
}
// ==================== ★ v0.11.1：跨层拖拽实现（起草/跟踪/落点/幽灵）====================
// 幽灵矩形（屏幕坐标）：跟着指针右下偏移 14/12，出屏时贴边钳回来（与桌面右键菜单同一口径）。
static void exp_drag_ghost_rect(int* x, int* y, int* w, int* h) {
    // ★ v0.12.7：偏移只读 gui64.h 的单一真源（与 draw_cursor 同一组常量）。以前写死 +14/+12，
    //   与指针对不上，用户看到的就是"小白框 + 3cm 外的真图标"。
    int gx = g_drag_x + GUI64_DRAG_OFF_X, gy = g_drag_y + GUI64_DRAG_OFF_Y;
    const int sw = gui64_screen_w(), sh = gui64_screen_h();
    if (gx + EXP_DRAG_GW > sw) gx = sw - EXP_DRAG_GW;
    if (gy + EXP_DRAG_GH > sh) gy = sh - EXP_DRAG_GH;
    if (gx < 0) gx = 0;
    if (gy < 0) gy = 0;
    if (x) *x = gx;
    if (y) *y = gy;
    if (w) *w = EXP_DRAG_GW;
    if (h) *h = EXP_DRAG_GH;
}
static void exp_drag_dirty(void) {
    int x = 0, y = 0, w = 0, h = 0;
    exp_drag_ghost_rect(&x, &y, &w, &h);
    gui64_dirty(x - 2, y - 2, w + 4, h + 4);
}
// 落点是不是"桌面空白"：不在任何窗口上、不在 Dock/任务栏行内、开始菜单开着时不算。
//   （保守：判不准就当不能放 —— 宁可这一下没落成，也不往奇怪的地方放图标）
static int exp_desktop_target(int mx, int my) {
    if (mx < 0 || my < 0 || mx >= gui64_screen_w() || my >= gui64_screen_h()) return 0;
    if (gui64_hit_window64(mx, my)) return 0;
    const int dock_top = gui64_dock_top64();
    if (dock_top > 0 && my >= dock_top) return 0;
    if (my >= gui64_screen_h() - gui64_taskbar_h()) return 0;
    if (startmenu64_is_open64()) return 0;
    return 1;
}
// ==================== ★ v0.11.5：拖拽落点扩成"桌面 / 文件夹"两种 ====================
// 为什么必须补：v0.11.1 的拖拽**只认桌面空白**这一个落点（exp_desktop_target），拖到列表里的
//   文件夹上就是 `target=none` —— 文件管理器最基本的一件事"把文件拖着挪进子目录"根本没有。
// 规则（写死，不留解释空间）：
//   * 拖到自己身上 -> 不落（既不移动也不打 ok）；
//   * 目录拖进自己的子孙 -> **拒绝**（打点 why=self；绝不产生环）；
//   * 撞名 -> **拒绝**（与 F2 重命名同口径；不偷偷改成 "(2)" —— "移动到哪个名字"必须是用户点的那个）；
//   * 只读卷（FAT32）-> 拦下并 exp_roact（与删除/新建同一条纪律）；
//   * 同卷移动 = fs64_rename_to64（跨目录改名原语）；**不做跨卷移动**（那不叫 move，叫 copy+delete）。
static int exp_streq64(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return (*a == 0 && *b == 0) ? 1 : 0;
}
static int exp_starts_with64(const char* s, const char* pre) {
    if (!s || !pre) return 0;
    while (*pre) { if (!*s || *s != *pre) return 0; s++; pre++; }
    return 1;
}
// 落点是不是本窗口里的一个**目录条目**（是 -> *out_idx = 它的下标）
static int exp_drop_dir64(Window* w, int mx, int my, int* out_idx) {
    if (out_idx) *out_idx = -1;
    if (!gui64_window_alive(w)) return 0;
    if (mx < w->client_x || my < w->client_y) return 0;
    if (mx >= w->client_x + w->client_w || my >= w->client_y + w->client_h) return 0;
    const int ii = hit_item(mx - w->client_x, my - w->client_y);
    if (ii < 0 || ii >= g_items) return 0;
    if (g_ents[ii].type != VFS64_TYPE_DIR) return 0;
    if (g_drag_arm >= 0 && ii == g_drag_arm) return 0;      // 拖到自己身上：不落
    if (out_idx) *out_idx = ii;
    return 1;
}
// 条目 -> 绝对路径（VimtuFS2 语义：根目录不要再补一个 '/'）
static void exp_item_path64(int idx, char* out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (idx < 0 || idx >= g_items) return;
    exp_build_path(out, cap, g_path, g_ents[idx].name);
}
static void exp_drag_begin(void) {
    if (g_drag_arm < 0 || g_drag_arm >= g_items) { g_drag_arm = -1; return; }
    g_drag_ent = g_ents[g_drag_arm];
    g_drag_active = 1;
    // ★ v0.12.7：越过阈值 = 真的在拖 -> 立刻申请**鼠标捕获**。此后指针跑到窗口外/桌面上/别的窗口上，
    //   motion 与 up 也只会投给本窗口（gui64 的命中测试整体旁路）。这是"拖出去仍然跟手、
    //   松手能结算"的唯一机制；没有它，松手靠 60Hz 采样，一漏边沿就永远不落。
    gui64_capture_mouse64(g_win ? g_win : nullptr, "explorer-drag");
    g_drag_x = mouse_get_x();
    g_drag_y = mouse_get_y();
    // 起点在条目行上：只有"桌面空白"能算可放（文件夹落点要等指针真的挪到目录行上，见 exp_tick）
    g_drag_drop = exp_desktop_target(g_drag_x, g_drag_y);
    dbg64_line_begin64();
    dbg64_str("[UI] explorer drag begin idx=");
    dbg64_dec((uint64_t)g_drag_arm);
    dbg64_str(" name=");
    dbg64_str(g_drag_ent.name);
    dbg64_str(" dir=");
    dbg64_dec((uint64_t)(g_drag_ent.type == VFS64_TYPE_DIR ? 1 : 0));
    dbg64_str(" sx=");
    dbg64_dec((uint64_t)g_drag_sx);
    dbg64_str(" sy=");
    dbg64_dec((uint64_t)g_drag_sy);
    dbg64_str(" min=");
    dbg64_dec((uint64_t)EXP_DRAG_MIN);
    dbg64_nl();
    dbg64_line_end64();
    exp_drag_dirty();
}
// 松开：结算落点。三种目标（★ v0.11.5 起）：
//   target=dir      拖进本窗口的文件夹 -> **真移动**（fs64_rename_to64，同卷跨目录改名）
//   target=desktop  桌面空白 -> 交给 desktopops64（吸附/避让/落盘，v0.11.1 的老语义不变）
//   target=none     哪儿也不是 -> 如实记一行，什么都不做
static void exp_drag_finish(Window* w) {
    // ★ v0.12.7：结算前先放掉捕获（无论落点成不成立都必须放，否则整个桌面点不动）
    gui64_release_mouse64("explorer-drag-drop");
    const int idx = g_drag_arm;
    const int mx = g_drag_x, my = g_drag_y;
    const int was_active = g_drag_active;
    int drop_dir = -1;
    const int over_dir = was_active ? exp_drop_dir64(w, mx, my, &drop_dir) : 0;
    const int drop = (was_active && !over_dir) ? exp_desktop_target(mx, my) : 0;
    g_drag_active = 0;
    g_drag_arm = -1;
    if (was_active) exp_drag_dirty();           // 擦掉幽灵（它可能落在桌面上，也可能落在窗口上）
    if (!was_active || idx < 0 || idx >= g_items) {
        if (gui64_window_alive(w)) gui64_invalidate_window(w);
        return;
    }
    char full[VFS64_PATH_MAX];
    exp_item_path64(idx, full, (int)sizeof(full));
    const int is_dir = (g_ents[idx].type == VFS64_TYPE_DIR) ? 1 : 0;
    int ok = 0;
    const char* tgt = over_dir ? "dir" : (drop ? "desktop" : "none");
    if (over_dir && drop_dir >= 0) {
        /* ---- 移动进文件夹（★ v0.12.13：多选 = 整组一起搬）---- */
        char dirpath[VFS64_PATH_MAX];
        exp_build_path(dirpath, (int)sizeof(dirpath), g_path, g_ents[drop_dir].name);
        // ★ v0.12.13：拖动源在选中集合内且集合 > 1 -> 搬**整组**（缺陷 #3 的 drop 侧根因）。
        //   旧实现只搬 g_drag_arm 这一个下标，g_selmap 从头到尾没被读过 ——
        //   于是"选中 5 个、拖一次只动 1 个"，而界面上看起来像操作成功。
        const int multi = (sel_has(idx) && sel_count() > 1) ? 1 : 0;
        // ★ v0.12.7：只读位按**目标盘**现算（exp_recompute_ro64），不信缓存的 g_ro ——
        //   与"新建/粘贴/重命名"同一条纪律（缺陷 #1 的同一个盲区）。
        const bool ro_now = exp_recompute_ro64();
        int n = 0, nok = 0, nfail = 0;
        const char* last_why = "-";
        for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
            if (multi) { if (!sel_has(i)) continue; }
            else if (i != idx) continue;
            if (i == drop_dir) continue;                // 目标目录自己在选中集合里：跳过（搬进自己 = 环）
            const int item_is_dir = (g_ents[i].type == VFS64_TYPE_DIR) ? 1 : 0;
            char srcp[VFS64_PATH_MAX], dest[VFS64_PATH_MAX];
            exp_item_path64(i, srcp, (int)sizeof(srcp));
            exp_build_path(dest, (int)sizeof(dest), dirpath, g_ents[i].name);
            int rc = -1;
            const char* why = "-";
            int one_ok = 0;
            if (ro_now) {
                why = "readonly";                       // FAT32 只读卷：看得见，动不了（如实）
            } else if (item_is_dir && e_strlen(dest) > e_strlen(srcp) && exp_starts_with64(dest, srcp)) {
                why = "self";                           // 目录拖进自己的子孙 = 环，拒绝
            } else if (exp_streq64(srcp, dest)) {
                why = "same";                           // 同名同路径：什么都不做（不是失败，计成功）
                one_ok = 1;
            } else {
                // ★ v0.12.13：**多选**撞名 -> 自动给唯一名（"(2)"…，与 Ctrl+V 粘贴同一策略）；
                //   单选保持 v0.11.5 的老口径（撞名拒绝，不偷偷改名），既有语义一位不改。
                if (multi) {
                    Fs64Stat64 exist;
                    if (fs64_stat64(-1, dest, &exist) == 0) {
                        char uniq[VFS64_NAME_MAX + 1];
                        if (exp_unique_name(uniq, (int)sizeof(uniq), -1, dirpath, g_ents[i].name) != 0) {
                            why = "conflict";
                        } else {
                            exp_build_path(dest, (int)sizeof(dest), dirpath, uniq);
                        }
                    }
                }
                if (why[0] == '-') {                    // 没被判失败才真动手
                    rc = fs64_rename_to64(-1, srcp, dest);
                    if (rc == 0) one_ok = 1;
                    else why = "rc";
                }
            }
            n++;
            if (one_ok) { nok++; ok = 1; } else { nfail++; last_why = why; }
            dbg64_line_begin64();
            dbg64_str("[UI] explorer drag move name="); dbg64_str(g_ents[i].name);
            dbg64_str(" dir=");   dbg64_dec((uint64_t)item_is_dir);
            dbg64_str(" from=");  dbg64_str(srcp);
            dbg64_str(" to=");    dbg64_str(dest);
            dbg64_str(" rc=");    dbg64_dec((uint64_t)(int64_t)rc);
            dbg64_str(" why=");   dbg64_str(why);
            dbg64_str(one_ok ? " ok=1" : " ok=0");
            dbg64_nl();
            dbg64_line_end64();
        }
        if (multi) {
            // ★ v0.12.13：整组拖动**如实统计**（部分成功/部分失败都写清，绝不谎报"全部成功"）
            dbg64_line_begin64();
            dbg64_str("[EXP64] multidrag n=");
            dbg64_dec((uint64_t)n);
            dbg64_str(" ok=");
            dbg64_dec((uint64_t)nok);
            dbg64_str(" fail=");
            dbg64_dec((uint64_t)nfail);
            dbg64_str(" kind=move");
            dbg64_nl();
            dbg64_line_end64();
        }
        if (ro_now) {
            exp_roact("drag-move");
        } else if (nok > 0) {
            if (multi) {
                char m[96];
                e_strcpy(m, gui64_tr("Moved ", "已移动 "), (int)sizeof(m));
                { char t[8]; u2s(t, (uint64_t)nok); e_strcat(m, t, (int)sizeof(m)); }
                e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
                if (nfail > 0) {
                    e_strcat(m, gui64_tr(", failed ", "，失败 "), (int)sizeof(m));
                    { char t[8]; u2s(t, (uint64_t)nfail); e_strcat(m, t, (int)sizeof(m)); }
                    e_strcat(m, gui64_tr(" item(s)", " 项"), (int)sizeof(m));
                }
                exp_msg(m);
            } else {
                exp_msg(gui64_tr("Moved", "已移动"));
            }
        } else if (!exp_streq64(last_why, "same")) {
            exp_msg(exp_streq64(last_why, "self")
                    ? gui64_tr("Cannot move a folder into itself", "不能把文件夹移进它自己")
                    : gui64_tr("Move failed (name exists or volume error)",
                               "移动失败（目标里已有同名项或卷错误）"));
        }
        if (ok || nok > 0) exp_refresh_dir();       // 目录内容变了：重列（选中集会被清，与删除同口径）
    } else if (drop) {
        /* ---- 拖到桌面 --------------------------------------------------------------
         * ★ v0.12.14（用户实测“拖拽变成复制”）：这一支有三个真缺陷：
         *   ① **源卷用错**：desktopops64_add_file64 内部拿 fs64_current_vol64() 当“源卷”，
         *      而 deskdir64_move_in64 只有 src_vol == 系统卷时才走 rename，否则走
         *      **copy + unlink**。一旦 unlink 失败（FAT/D: 盘）就在桌面上留下**副本**，
         *      源文件还在 —— 用户看到的就是“拖拽变成了复制”。
         *      修法：先 exp_ensure_volume() 把当前卷切回**条目真的所在的那个盘**（它还会
         *      把只读位 g_ro 重算一遍）。
         *   ② **多选只搬一个**：与目录分支同构，整组循环。
         *   ③ **搬完不刷新**：窗口里那一行还在，看起来像“没搬走 / 又多了一份”。 */
        (void)exp_ensure_volume();
        const int multi_d = (sel_has(idx) && sel_count() > 1) ? 1 : 0;
        int dmoved = 0, dfail = 0;
        for (int i = 0; i < g_items && i < EXP_MAX_ITEMS; i++) {
            if (multi_d) { if (!sel_has(i)) continue; }
            else if (i != idx) continue;
            char sp[VFS64_PATH_MAX];
            exp_item_path64(i, sp, (int)sizeof(sp));
            const int idir = (g_ents[i].type == VFS64_TYPE_DIR) ? 1 : 0;
            // 落点错开一点点，避免多个桌面图标完全重叠在同一个像素
            if (desktopops64_add_file64(sp, idir, mx + i * 18, my + i * 18, g_letter, "explorer-drag")) dmoved++;
            else dfail++;
        }
        ok = (dmoved > 0) ? 1 : 0;
        if (dmoved + dfail > 0) exp_refresh_dir();   // 目录内容变了：重列（与目录分支同一口径）
        if (dmoved > 0 && dfail > 0) {
            exp_msg(gui64_tr("Moved some items to the desktop (see the log for failures)",
                             "部分项已移到桌面（失败项见串口日志）"));
        } else if (dmoved == 0 && dfail > 0) {
            exp_msg(gui64_tr("Cannot move to the desktop (read-only or volume error)",
                             "无法移到桌面（只读卷或卷错误）"));
        }
    }
    dbg64_line_begin64();
    dbg64_str("[UI] explorer drag drop path=");
    dbg64_str(full);
    dbg64_str(" dir=");
    dbg64_dec((uint64_t)is_dir);
    dbg64_str(" x=");
    dbg64_dec((uint64_t)mx);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)my);
    dbg64_str(" target=");  dbg64_str(tgt);
    dbg64_str(ok ? " ok=1" : " ok=0");
    dbg64_nl();
    dbg64_line_end64();
    if (drop && g_ro) exp_roact("drag");        // 只读卷：拖出来也只能是"看得见放不下"
    if (gui64_window_alive(w)) gui64_invalidate_window(w);
}
// 外壳 render() 调它：把一个"半透明圆角底板 + 条目图标 + 文件名"的幽灵画在指针右下；
//   能放 = 强调色描边（更实），不能放 = 更淡、无描边。裁剪由外壳的脏矩形负责。
void explorer64_drag_paint64(void) {
    if (!g_drag_active) return;
    int gx = 0, gy = 0, gw = 0, gh = 0;
    exp_drag_ghost_rect(&gx, &gy, &gw, &gh);
    const Theme64Tokens* t = theme64_tokens64();
    const int can = g_drag_drop ? 1 : 0;
    const int plate_a = can ? 226 : 150;
    const uint32_t plate = t->client_bg;
    // 底板 + 1px 高光边 + 圆角
    gfx64_fill_round64(gx, gy, gw, gh, THEME64_R_BUTTON, plate, plate_a);
    gfx64_stroke_round64(gx, gy, gw, gh, THEME64_R_BUTTON, rgb(255, 255, 255), can ? THEME64_A_EDGE : 90);
    if (can) gfx64_stroke_round64(gx - 1, gy - 1, gw + 2, gh + 2, THEME64_R_BUTTON + 1, t->accent2, 200);
    // 图标（与列表同一套自绘几何，32px：底板 40，居中）
    draw_item_icon(gx + 6, gy + 6, &g_drag_ent);
    // 名字（过长截断；磁盘上真名可能很长，幽灵里只给一行的空间）
    char nm[24];
    int n = 0;
    for (; g_drag_ent.name[n] && n < (int)sizeof(nm) - 1; n++) nm[n] = g_drag_ent.name[n];
    if (g_drag_ent.name[n]) { if (n >= 3) { nm[n - 3] = '.'; nm[n - 2] = '.'; nm[n - 1] = '.'; } nm[n] = 0; }
    else nm[n] = 0;
    p2ui_text64(gx + 44, gy + 10, nm, t->text);
    p2ui_text64(gx + 44, gy + 30, can ? gui64_tr("Drop on desktop", "放到桌面")
                                       : gui64_tr("Not a drop target", "这里不能放"),
                can ? t->accent2 : t->text_dim);
}
int explorer64_drag_active64(void) { return g_drag_active; }
void explorer64_drag_rect64(int* x, int* y, int* w, int* h) { exp_drag_ghost_rect(x, y, w, h); }

// ==================== ★ v0.12.7：拖拽跟踪的**唯一实现** ====================
// 两个入口都走这里：① 捕获期间外壳按事件直投（exp_mouse_move，不漏边沿）；
//   ② on_tick 60Hz 兜底（万一捕获丢了/被接管，手势仍然能收场）。
// 为什么必须只有一份：以前只有 tick 一份 60Hz 采样 —— 指针快速拖放时一次 up 都采不到，
//   于是幽灵定格、落点永不结算（用户报的"拖拽移动失效 + 幽灵跟丢"就是它）。
static void exp_drag_track(Window* w, int dmx, int dmy, int btn) {
    if (g_drag_arm < 0) return;
    if (!(btn & 1)) { exp_drag_finish(w); return; }                 // 左键已松开 -> 结算落点
    const int ddx = dmx - g_drag_sx, ddy = dmy - g_drag_sy;
    if (!g_drag_active && (ddx * ddx + ddy * ddy) > (EXP_DRAG_MIN * EXP_DRAG_MIN)) exp_drag_begin();
    if (g_drag_active && (dmx != g_drag_x || dmy != g_drag_y)) {
        exp_drag_dirty();                                           // 先擦掉旧位置的幽灵
        g_drag_x = dmx;
        g_drag_y = dmy;
        // 落点 = 桌面空白 **或** 本窗口里的文件夹（后者 = 移动进文件夹）
        g_drag_drop = exp_desktop_target(dmx, dmy) || exp_drop_dir64(w, dmx, dmy, nullptr);
        exp_drag_dirty();                                           // 再标脏新位置
    }
}
// ★ v0.12.7：捕获期间的 motion（屏幕坐标 + 按键位）—— 事件级，绝不错过任何一帧位移
// ★ v0.12.13：同一个回调也要喂 thumb 拖拽（见 g_sb_drag）：否则拖滚动条只能靠 60Hz 采样，
//   而它根本没有采样路径（旧实现连状态都没有）。
static void exp_mouse_move(Window* w, int mx, int my, int btn) {
    if (g_sb_drag) {
        if (!(btn & 1)) { exp_sb_drag_end(); return; }     // 松开边沿在这一路先到
        exp_sb_drag_track(w, my);
        return;
    }
    exp_drag_track(w, mx, my, btn);
}
// ★ v0.12.7：捕获期间的左键松开（事件级）。落点用**松手点**，不是最后一个采样点。
//   注意：外壳投完这一下就会释放捕获，所以这里不重复做 release（exp_drag_finish 里也会 release，
//   幂等；两条路都留着，谁先到谁收场）。
static void exp_mouse_up(Window* w, int mx, int my) {
    if (g_sb_drag) { exp_sb_drag_end(); return; }          // ★ v0.12.13：thumb 拖拽收场
    if (g_drag_arm < 0) return;
    g_drag_x = mx;
    g_drag_y = my;
    exp_drag_finish(w);
}

static void exp_tick(Window* w) {
    if (!gui64_window_alive(w)) {
        g_box_active = 0; g_drag_arm = -1; g_drag_active = 0;
        g_sb_drag = 0; g_sb_drag_dy = 0;                   // ★ v0.12.13：窗口没了，thumb 状态一起作废
        return;
    }

    // ★ v0.12.13：thumb 拖拽的 60Hz 兜底（捕获被别人抢走时手势仍然能收场）
    if (g_sb_drag) {
        if (!(mouse_get_buttons() & 1)) { exp_sb_drag_end(); }
        else { exp_sb_drag_track(w, mouse_get_y()); return; }   // 拖滚动条期间不做框选
    }

    // ---- ★ v0.11.1：跨层拖拽跟踪（与框选共用这一个 tick；两者互斥：条目上按下 = 拖拽，空白 = 框选）----
    //   ★ v0.12.7：具体逻辑搬到 exp_drag_track（与捕获直投同一份实现），这里只做 60Hz 兜底采样。
    if (g_drag_arm >= 0) exp_drag_track(w, mouse_get_x(), mouse_get_y(), (int)mouse_get_buttons());

    if (!g_box_active) return;
    if (!(mouse_get_buttons() & 1)) { exp_box_finish(w); return; }     // 左键已松开
    const int mx = mouse_get_x() - w->client_x;
    const int my = mouse_get_y() - w->client_y;
    if (mx == g_box_x1 && my == g_box_y1) return;
    g_box_x1 = mx;
    g_box_y1 = my;
    sel_clear();                                                        // 实时选中（框走一次算一次，绝不累积旧的）
    int n = 0, last = -1;
    const int lim = (g_items < EXP_MAX_ITEMS) ? g_items : (int)EXP_MAX_ITEMS;
    for (int i = 0; i < lim; i++) {
        if (!exp_cell_hits_box(i)) continue;
        sel_mark(i, true);
        n++;
        last = i;
    }
    g_sel_n = n;
    g_sel = last;
    gui64_invalidate_window(w);
}
// ★ 批次 J：右键（on_click2 的 button == 1）。内容区右键 -> 条目菜单 / 空白菜单。
static void exp_click2(Window* w, int cx, int cy, int button) {
    (void)w;
    if (button != 1) return;
    if (g_edit_mode != EXP_EDIT_NONE) return;            // 编辑中右键不弹菜单（先回车/Esc 收场）
    const int rx = cx - EXP_CONTENT_X, ry = cy - EXP_CONTENT_Y;
    const bool in_content = (rx >= 0 && ry >= 0 && rx < exp_content_w64() && ry < exp_content_h64());
    if (!in_content) { exp_ctx_close(); return; }
    g_props_open = 0;
    const int ii = hit_item(cx, cy);
    if (ii >= 0) {
        if (!sel_has(ii)) { sel_clear(); sel_pick(ii, false); exp_log_sel(sel_count(), "click"); }
        else g_sel = ii;
        exp_ctx_open_at(cx, cy, 0, ii);
    } else {
        sel_clear();                                     // 空白右键：清选择（与 Win10 一致）
        g_sel = -1;
        exp_ctx_open_at(cx, cy, 1, -1);
    }
}
static void exp_close(Window* w) {
    (void)w;
    g_win = nullptr;
    g_menu_open = 0;
    g_last_item = -1;
    g_ctx_open = 0;                                      // ★ 批次 J：关窗 = 清掉所有覆盖层/中间态
    g_ctx_hover = -1;
    g_edit_mode = EXP_EDIT_NONE;
    g_edit_item = -1;
    g_props_open = 0;
    g_ow_dlg = 0;                                        // ★ P8：关窗时收掉"选择应用"对话框
    g_del_confirm = 0;
    if (g_drag_active) exp_drag_dirty();                 // ★ v0.11.1：关窗 = 收掉拖拽源 + 擦掉幽灵
    g_drag_arm = -1;
    g_drag_active = 0;
    g_sb_drag = 0; g_sb_drag_dy = 0;                     // ★ v0.12.13：关窗 = thumb 拖拽状态一起作废
    // ★ v0.12.7：拖拽源随窗口一起死掉 -> 捕获必须当场放掉（否则整台桌面点不动）
    if (gui64_mouse_capture64() == (Window*)w) gui64_release_mouse64("explorer-close");
    sel_clear();
    // ★ 行级原子（line_begin/end）：这行是十几个验收脚本的 grep 目标。不拿行锁时，
    //   PIT 的 kheartbeat 会插在 '[' 与其余字节之间，日志里变成
    //   "[[TASK64] kheart …\nAPP] mypc opened" —— 真绿被判成假红（实测抓过原文）。
    dbg64_line_begin64();
    dbg64_str("[APP] mypc closed");
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 公共 API ====================
Window* explorer64_window64() { return gui64_window_alive(g_win) ? g_win : nullptr; }
// ★ v0.11.6：打开资源管理器并进回收站（桌面回收站图标 / 终端 recycle 命令 / 验收脚本共用）
void explorer64_open_trash64() {
    if (!gui64_window_alive(g_win)) explorer64_open64();     // 没窗口就先开一个（开完在"此电脑"页）
    if (!gui64_window_alive(g_win)) {
        dbg64_line_begin64();
        dbg64_str("[TRASH64] view open FAILED reason=no-window");
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    exp_trash_enter();
    gui64_invalidate_window(g_win);
}
// ==================== ★ v0.11.1：按路径打开（桌面文件快捷方式双击/右键"打开"）====================
// 语义：打开**它所在的目录**并选中它（"用什么程序打开文件"仍由双击条目那条既有路由负责，
//   这里不另造一套）。边界（如实）：只定位**当前盘/指定盘**上的绝对路径；换盘先切卷再列目录；
//   路径已不存在或切卷失败就只开窗口 + 打 `ok=0 reason=...`，不假装跳过去了。
void explorer64_open_path64(const char* path, char letter) {
    if (!path || path[0] != '/') return;
    // 换盘：letter 与本窗口当前盘不同 -> 先切卷（失败就如实打 ok=0，窗口照开）
    const char want = (letter >= 'A' && letter <= 'Z') ? letter : 'C';
    if (want != g_letter) {
        const int left = exp_enter_drive_letter(want);
        dbg64_line_begin64();
        dbg64_str("[UI] explorer open switch letter=");
        dbg64_dec((uint64_t)(uint8_t)want);
        dbg64_str(" ok=");
        dbg64_dec((uint64_t)(left == 0 ? 1 : 0));
        dbg64_nl();
        dbg64_line_end64();
        if (left != 0) return;
    }
    explorer64_open64();                    // 没有窗口就建（已有就激活）
    char dir[VFS64_PATH_MAX];
    char name[VFS64_NAME_MAX + 1];
    int last = -1;
    for (int i = 0; path[i]; i++) if (path[i] == '/') last = i;
    if (last <= 0) { e_strcpy(dir, "/", (int)sizeof(dir)); }
    else { int k = 0; for (int i = 0; i < last && k < (int)sizeof(dir) - 1; i++) dir[k++] = path[i]; dir[k] = 0; }
    int n = 0;
    for (int i = last + 1; path[i] && n < (int)sizeof(name) - 1; i++) name[n++] = path[i];
    name[n] = 0;
    Fs64Stat64 st;
    const int vol = fs64_current_vol64();
    const int ok = (vol >= 0 && fs64_stat64(vol, dir, &st) == 0 && st.type == VFS64_TYPE_DIR) ? 1 : 0;
    dbg64_line_begin64();
    dbg64_str("[UI] explorer open path=");
    dbg64_str(path);
    dbg64_str(" dir=");
    dbg64_str(dir);
    dbg64_str(ok ? " ok=1" : " ok=0");
    if (!ok) dbg64_str(" reason=not-on-current-volume");
    dbg64_nl();
    dbg64_line_end64();
    if (!ok) return;
    exp_nav_to(1, g_letter, dir);
    for (int i = 0; i < g_items; i++) {
        if (!e_streq(g_ents[i].name, name)) continue;
        g_sel = i;
        sel_pick(i, false);
        break;
    }
    if (gui64_window_alive(g_win)) gui64_invalidate_window(g_win);
}

void explorer64_open64() {
    if (gui64_window_alive(g_win)) { gui64_set_active(g_win); gui64_invalidate_window(g_win); return; }
    g_view = 0;
    g_menu_open = 0;
    g_last_item = -1;
    g_hist_n = 0;
    g_hist_pos = -1;
    g_ctx_open = 0;                                      // ★ 批次 J：每次打开从干净状态开始
    g_ctx_hover = -1;
    g_edit_mode = EXP_EDIT_NONE;
    g_edit_item = -1;
    g_props_open = 0;
    g_box_active = 0;
    g_drag_arm = -1;                                    // ★ v0.11.1：每次打开从干净状态开始
    g_drag_active = 0;
    g_del_confirm = 0;
    g_props_open = 0;
    g_ow_dlg = 0;                                        // ★ P8：打开时也从干净状态开始
    g_win = gui64_create_window(gui64_tr("File Explorer - This PC", "文件资源管理器 - 此电脑"),
                                EXP_WIN_X, EXP_WIN_Y, EXP_WIN_W, EXP_WIN_H,
                                exp_draw, exp_key, exp_click, APP_ID_MYPC);
    if (!g_win) {
        dbg64_str("[UI] explorer open failed: no window slot");
        dbg64_nl();
        return;
    }
    g_win->on_close = exp_close;
    gui64_set_click2(g_win, exp_click2);                 // ★ 批次 J：右键菜单
    gui64_set_tick(g_win, exp_tick);                     // ★ 批次 J：框选跟踪
    g_win->on_mouse_move = exp_mouse_move;               // ★ v0.12.7：捕获期 motion 事件级直投
    g_win->on_mouse_up = exp_mouse_up;                   // ★ v0.12.7：捕获期左键松开（事件级，不漏边沿）
    gui64_set_wheel(g_win, exp_wheel);                   // ★ v0.12.13：滚轮（此前没挂 -> gui64 的滚轮分发静默丢弃）
    gui64_set_min_size(g_win, 420, 300);
    exp_enter_thispc();
    // ★ 行级原子（line_begin/end）：这行是十几个验收脚本的 grep 目标。不拿行锁时，
    //   PIT 的 kheartbeat 会插在 '[' 与其余字节之间，日志里变成
    //   "[[TASK64] kheart …\nAPP] mypc opened" —— 真绿被判成假红（实测抓过原文）。
    dbg64_line_begin64();
    dbg64_str("[APP] mypc opened");
    dbg64_nl();
    dbg64_line_end64();
}

void explorer64_reset64() {
    if (gui64_window_alive(g_win)) gui64_destroy_window(g_win);
    if (gui64_window_alive(g_prev_win)) gui64_destroy_window(g_prev_win);
    g_win = nullptr;
    g_prev_win = nullptr;
    g_items = 0;
    g_sel = -1;
    g_scroll = 0;
    // ★ 行级原子（line_begin/end）：这行是十几个验收脚本的 grep 目标。不拿行锁时，
    //   PIT 的 kheartbeat 会插在 '[' 与其余字节之间，日志里变成
    //   "[[TASK64] kheart …\nAPP] mypc opened" —— 真绿被判成假红（实测抓过原文）。
    dbg64_line_begin64();
    dbg64_str("[APP] mypc reset");
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== 自检（纯逻辑，不建窗口、不碰盘）====================
int explorer64_selftest64() {
    int fails = 0;
    char b[40];
    // 1) KB -> 人读单位：1.0 GB / 76.1 MB / 512 KB
    fmt_kb64(1024ull * 1024ull, b, (int)sizeof(b));
    if (!e_streq(b, "1.0 GB")) fails |= 1;
    fmt_kb64(77899ull, b, (int)sizeof(b));
    if (!e_streq(b, "76.1 MB")) fails |= 2;
    fmt_kb64(512ull, b, (int)sizeof(b));
    if (!e_streq(b, "512 KB")) fails |= 4;
    // 2) 字节 -> 人读单位：2.0 KB / 512 B / 5.0 MB
    fmt_bytes64(2048ull, b, (int)sizeof(b));
    if (!e_streq(b, "2.0 KB")) fails |= 8;
    fmt_bytes64(512ull, b, (int)sizeof(b));
    if (!e_streq(b, "512 B")) fails |= 16;
    fmt_bytes64(5ull * 1024 * 1024, b, (int)sizeof(b));
    if (!e_streq(b, "5.0 MB")) fails |= 32;
    // 3) mtime 格式化（0 = 未知 -> 空串）
    fmt_mtime64(0, b, (int)sizeof(b));
    if (b[0] != 0) fails |= 64;
    {
        const uint32_t t = vfs64_pack_time64(2026, 9, 20, 12, 34, 56);
        char t2[32];
        fmt_mtime64(t, t2, (int)sizeof(t2));
        if (!e_streq(t2, "2026-09-20 12:34")) fails |= 128;
    }
    // 4) 父路径 / 段数
    {
        char p[VFS64_PATH_MAX];
        path_parent_pure("/apps/demo", p, (int)sizeof(p));
        if (!e_streq(p, "/apps")) fails |= 256;
        path_parent_pure("/apps", p, (int)sizeof(p));
        if (!e_streq(p, "/")) fails |= 512;
        path_parent_pure("/", p, (int)sizeof(p));
        if (p[0] != 0) fails |= 1024;
        if (path_seg_count("/") != 0) fails |= 2048;
        if (path_seg_count("/apps/demo") != 2) fails |= 4096;
        if (path_seg_count("/a/b/c/d") != 4) fails |= 8192;
        path_seg("/a/b/c/d", 3, p, (int)sizeof(p));
        if (!e_streq(p, "c")) fails |= 16384;
    }
    // 5) 滚动钳制（绝不越界）
    if (clamp_scroll_pure(-5, 100, 10) != 0) fails |= 32768;
    if (clamp_scroll_pure(95, 100, 10) != 90) fails |= 65536;
    if (clamp_scroll_pure(5, 3, 10) != 0) fails |= 131072;
    if (clamp_scroll_pure(7, 0, 10) != 0) fails |= 262144;
    // 6) 历史栈（push 截断前进分支 / 深度有界）
    {
        ExpNav h[4];
        int n = 0, pos = -1;
        ExpNav r;
        for (int i = 0; i < 6; i++) {
            r.mode = 1;
            r.letter = 'C';
            r.path[0] = '/';
            r.path[1] = (char)('a' + i);
            r.path[2] = 0;
            hist_push_pure(h, &n, &pos, &r, 4);
        }
        if (n != 4) fails |= 524288;                       // 深度有界
        if (pos != 3) fails |= 1048576;
        if (h[3].path[1] != 'f') fails |= 2097152;         // 最新在栈顶
        r.mode = 1; r.letter = 'C'; e_strcpy(r.path, "/x", (int)sizeof(r.path));
        pos = 1;                                           // 模拟"后退后再进入" -> 截断
        hist_push_pure(h, &n, &pos, &r, 4);
        if (n != 3) fails |= 4194304;
        if (pos != 2) fails |= 8388608;
    }
    // 7) ★ 批次 J：名字校验 / 重名后缀 / 路径最后一段 / 祖先判定（文件操作的纯逻辑；位图 extra 单独记，
    //    免得跟旧检查的 bit 撞号 —— 只要有失败，fails 就非 0，自检照样 FAIL 并打出 extra）。
    int extra = 0;
    {
        if (!name_ok_pure("readme.txt", 10)) extra |= 1;
        if (name_ok_pure("", 0)) extra |= 2;                    // 空名字不许
        if (name_ok_pure("..", 2)) extra |= 4;                  // ".." 不许
        if (name_ok_pure(".", 1)) extra |= 8;                   // "." 不许
        {
            char longname[40];
            for (int i = 0; i < 32; i++) longname[i] = 'a';     // 32 B > 上限 31 -> 必须被拒
            longname[32] = 0;
            if (name_ok_pure(longname, 32)) extra |= 16;
        }
        if (name_ok_pure("a/b", 3)) extra |= 32;                // 含 '/' 不许
        // ★ v0.12.13：名字口径要有**纯逻辑证据**（缺陷 #1：合法 UTF-8 必须放行、截断 UTF-8 必须拒、
        //   空格必须拒 —— 后者是既有契约，fileops64 阶段 14 会从 UI 侧再验一次）。
        if (!name_ok_pure("NewFolder", 9)) extra |= (1 << 25);                         // ASCII 默认名：放行
        if (!name_ok_pure("\xE6\x96\xB0\xE5\xBB\xBA", 6)) extra |= (1 << 26);           // "新建"（合法 UTF-8 三字节 x2）：放行
        if (name_ok_pure("New folder", 10)) extra |= (1 << 27);                          // 内部空格：拒（契约）
        if (name_ok_pure(" a", 2)) extra |= (1 << 28);                                   // 首位空格：拒
        if (name_ok_pure("a ", 2)) extra |= (1 << 27);                                   // 末位空格：拒
        if (name_ok_pure("\xE6\x96", 2)) extra |= (1 << 29);                             // 半个汉字（截断的 UTF-8）：拒
        char s[40];
        suffix_name_pure("readme.txt", 2, s, (int)sizeof(s));
        if (!e_streq(s, "readme(2).txt")) extra |= 64;          // 重名策略：插在扩展名之前（无空格，空格非法）
        suffix_name_pure("dir", 3, s, (int)sizeof(s));
        if (!e_streq(s, "dir(3)")) extra |= 128;
        {
            char huge[40];
            for (int i = 0; i < 31; i++) huge[i] = 'x';
            huge[31] = 0;
            suffix_name_pure(huge, 2, s, (int)sizeof(s));
            if (e_strlen(s) > (int)VFS64_NAME_MAX) extra |= 256;   // 加后缀后绝不超 31 B
            if (e_strlen(s) < 6) extra |= 512;
        }
        path_last_seg_pure("/apps/demo/readme.txt", s, (int)sizeof(s));
        if (!e_streq(s, "readme.txt")) extra |= 1024;
        path_last_seg_pure("/", s, (int)sizeof(s));
        if (s[0] != 0) extra |= 2048;
        if (!path_is_ancestor_pure("/apps", "/apps/demo/x")) extra |= 4096;   // 真祖先
        if (path_is_ancestor_pure("/apps", "/appsies")) extra |= 8192;        // 前缀但不同目录：不算
        if (path_is_ancestor_pure("/apps/demo", "/apps")) extra |= 16384;
    }
    // 8) ★ 批次 J：多选位图（加选/取消/范围选/有界）—— 用真实状态机跑一遍，跑完清干净
    {
        sel_clear();
        sel_pick(2, false);
        sel_pick(5, true);
        if (sel_count() != 2 || !sel_has(2) || !sel_has(5) || sel_has(0)) extra |= 32768;
        sel_toggle(2);
        if (sel_count() != 1 || sel_has(2)) extra |= 65536;
        sel_range(0);                                           // 锚点 = 刚 toggle 过的 2 -> 0..2 共 3 条
        if (sel_count() != 3) extra |= 131072;
        sel_mark(70, true);                                     // 越界下标：不写不崩
        if (sel_has(70)) extra |= 262144;
        sel_clear();
        if (sel_count() != 0) extra |= 524288;
    }
    // 9) ★ v0.9.25：文本预览的行切分 + 视口夹取（滚轮滚的就是它）
    //    合成串：3 行短行 + 1 行 250 字符（要在 90 列处折成 3 行）+ 末尾无换行的一行。
    {
        int save_len = g_prev_len;
        int n = 0;
        const char* head = "ab\ncd\n\n";
        for (int i = 0; head[i] && n < (int)sizeof(g_prev_buf) - 400; i++) g_prev_buf[n++] = head[i];
        for (int i = 0; i < 250 && n < (int)sizeof(g_prev_buf) - 40; i++) g_prev_buf[n++] = 'x';
        g_prev_buf[n++] = '\n';
        g_prev_buf[n++] = 'z';
        g_prev_len = n;
        // 行数：ab / cd / (空) / 250x 折 3 行（90+90+70）/ z = 7 行
        if (prev_count_lines(90) != 7) extra |= 1048576;
        if (prev_count_lines(250) != 5) extra |= 2097152;        // 250 列：长行不再折（1 行）+ 其余 4
        // 第 4 行（长行第一段）起点与长度：走 prev_line_step 逐行推进
        {
            int i = 0, line = 0, seg = 0, start = 0;
            while (i < g_prev_len && line < 4) { int nx = 0; (void)prev_line_step(i, 90, &nx); i = nx; line++; }
            start = i;
            int nx2 = 0;
            seg = prev_line_step(start, 90, &nx2);
            if (line != 4 || seg != 90) extra |= 4194304;        // 长行第一段必须正好 90 列
            // 夹取（与列表滚动同一函数）：总数 7、可见 3 -> 最大 4；负数回 0
            if (clamp_scroll_pure(999, 7, 3) != 4) extra |= 8388608;
            if (clamp_scroll_pure(-3, 7, 3) != 0) extra |= (1 << 24);
            if (clamp_scroll_pure(7, 5, 20) != 0) extra |= (1 << 25);   // 一屏放得下：恒 0（滚轮不消费）
        }
        g_prev_len = save_len;
        g_prev_buf[g_prev_len] = 0;
    }
    if (extra != 0) {
        fails |= (1 << 30);                                     // 旧位图满了，用 bit30 表示"批次 J 的检查有失败"
        dbg64_str("[EXPL] selftest extra=");
        dbg64_dec((uint64_t)extra);
        dbg64_nl();
    }
    dbg64_str("[EXPL] selftest ");
    dbg64_str(fails == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fails);
    dbg64_nl();
    return fails;
}
