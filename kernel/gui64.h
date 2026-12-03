// gui64.h - 64 位桌面外壳与应用的公共契约（移植自 32 位 gui.h，接口 64 位化）
//
// 设计原则（与 32 位 gui.cpp 的关系）：
//   * 行为/功能以 32 位为准（完整参考实现见 Vimtu32/kernel/gui.cpp，4214 行），
//     但接口按 64 位重排：应用拆成独立 .cpp，不再全部塞进 gui.cpp。
//   * 32 位那套"按槽位下标查会话表"的缺陷（APP_ID_TERM==3 会命中毒 TaskMgr 槽）
//     在这里修掉：一切以 app_id 为键。
//   * 窗口内容绘制约定：应用在 draw 回调里用**屏幕绝对坐标**绘制，外壳负责把
//     绘制裁剪到客户区（fb_set_clip）并做脏矩形提交（fb_flip_region）。
//     这与 kernel/fb.h 的裁剪接口、以及安装界面的脏矩形做法一致。
//
// 绘制可用面（都由外壳/驱动提供，应用直接用）：
//   fb_*     ：像素级原语 + 文字（8x8 位图字体，带 fg/bg/scale）
//   font_*   ：TrueType（UTF-8，**只有前景色、没有背景色、没有缩放**）
//              -> 需要底色时自己先 fb_fill_rect 清一块再 font_draw_text
//   rgb(r,g,b) 造色
// 输入：
//   kbd_pop_char()/kbd_has_char()/kbd_win_pressed()+kbd_consume_win()/kbd_tm_hotkey()
//   mouse_get_x()/mouse_get_y()/mouse_get_buttons()/mouse_button_pressed()/mouse_consume_pressed()
// 时间： ticks64()（250Hz）、ms_to_ticks64(ms)、rtc_get_time64/rtc_get_date64
// 内存： kmalloc_64/kfree_64/krealloc_64 + mem_owner_set_64(MEM_OWNER_*_64)
// 串口： dbg64_str/dbg64_dec/dbg64_hex64/dbg64_nl（自动验收靠它读日志，务必打关键行）
#pragma once
#include <stdint.h>

struct BootInfo;
struct Window;

// ==================== 应用 ID ====================
// 与 32 位 APP_ID_* 对齐（1..5），并补齐 32 位里没有独立 ID 的三个内置窗口。
#define APP_ID_NONE      0
#define APP_ID_CALC      1
#define APP_ID_MINES     2
#define APP_ID_TERM      3
#define APP_ID_TMGR      4
#define APP_ID_SETTINGS  5
#define APP_ID_MONITOR   6      // 系统监视器
#define APP_ID_MYPC      7      // 我的电脑
#define APP_ID_ABOUT     8      // 关于 VimtuOS
#define APP_ID_RECYCLE   9      // 回收站
#define APP_ID_NOTEPAD   10     // ★ v0.14.0：记事本（内核窗口；文本双击 / 开始菜单「记事本」）

// ==================== 窗口回调 ====================
typedef void (*WindowDrawFn)(Window*);
typedef void (*WindowKeyFn)(Window*, char c);
typedef void (*WindowClickFn)(Window*, int cx, int cy);              // 客户区坐标
typedef void (*WindowClick2Fn)(Window*, int cx, int cy, int button); // 0=左 1=右 2=中
typedef void (*WindowTickFn)(Window*);                               // 每个外壳 tick（约 60Hz）
// ★ 滚轮（v0.9.25）：dz > 0 = 上滚（看更早的内容）、dz < 0 = 下滚。外壳把滚轮事件只发给
//   **光标下最前的窗口**（弹窗/开始菜单优先，见 gui64.cpp 的 handle_mouse），应用自己决定
//   滚动语义（终端 = 滚历史、设置 = 滚内容、文本预览 = 滚行）。
typedef void (*WindowCloseFn)(Window*);                              // 窗口即将销毁（释放 userdata 用）
typedef void (*WindowWheelFn)(Window*, int dz);
// ★ v0.12.7：鼠标捕获期间的 motion / up 投递（屏幕坐标；只有持有捕获的窗口才收得到）。
//   为什么必须新开这两个钩子：外壳原本**没有**鼠标移动分发（窗口靠 on_tick 自己 poll），
//   于是"指针出窗口"之后一切靠 60Hz 采样，快速松手会整段丢失。捕获后按事件直投才不丢。
typedef void (*WindowMouseFn)(Window*, int mx, int my, int btn);      // 屏幕坐标 + 按键位
typedef void (*WindowMouseUpFn)(Window*, int mx, int my);             // 屏幕坐标

// ==================== ★ v0.12.7：指针热点 / 拖拽幽灵偏移（**单一真源**）====================
// 用户报的"拖拽幽灵 3cm 错位"= 两个绘制者各写一套基准：draw_cursor() 按 g_cur_x/g_cur_y，
//   exp_drag_ghost_rect() 按写死的 +14/+12。现在两处都只读下面这几个常量，谁也不许再写字面量。
#define GUI64_CURSOR_HOT_X  0    // 指针热点 = 箭头尖 = 位图 (0,0)；g_cur_x/g_cur_y 即热点坐标
#define GUI64_CURSOR_HOT_Y  0
#define GUI64_DRAG_OFF_X    10   // 幽灵底板左上角相对**热点**的固定偏移（不挡落点，且恒等）
#define GUI64_DRAG_OFF_Y    8

// ==================== 窗口 ====================
// 注意：应用**只读**几何字段（x/y/w/h/client_*），改动一律走 gui64_* 接口，
// 这样外壳才能正确维护脏矩形与 z 序。
struct Window {
    int  x, y, w, h;            // 窗口整体几何（含标题栏与 1px 边框）
    int  client_x, client_y;    // 客户区左上角（屏幕坐标）
    int  client_w, client_h;    // 客户区尺寸
    int  min_w, min_h;          // 最小尺寸（拖拽缩放时钳制）
    char title[64];             // UTF-8 标题（★ v0.11.4：32 -> 64 B，中文标题 3 B/字）
    bool visible;
    bool active;
    bool minimized;
    bool maximized;
    int  norm_x, norm_y, norm_w, norm_h;   // 最大化前的几何

    WindowDrawFn   draw;        // 画客户区内容（外壳已设好裁剪）
    WindowKeyFn    on_key;      // 键盘字符（可空）
    WindowClickFn  on_click;    // 左键（可空）
    WindowClick2Fn on_click2;   // 任意键（可空；扫雷右键标旗用这个）
    WindowTickFn   on_tick;     // 定时回调（可空；计时器用这个）
    WindowWheelFn  on_wheel;    // 滚轮（可空）
    WindowCloseFn  on_close;    // 外壳销毁窗口前调用（可空）；在此释放 userdata
                                // 注：带该字段前，应用靠 gui64_window_alive() 轮询发现关窗，
                                // 两种方式并存都安全（外壳不会替你释放 userdata）
    // ★ v0.12.7：捕获期间的鼠标投递（可空）。只有 gui64_capture_mouse64() 的持有者会收到；
    //   坐标是**屏幕**坐标（不是客户区），因为拖拽语义天然是屏幕级的（落点判定要跨窗口/桌面）。
    WindowMouseFn on_mouse_move;
    WindowMouseUpFn on_mouse_up;

    void*   userdata;           // 应用私有状态（关窗时外壳不会替你释放，自己 on_close 里放）
    uint8_t app_id;             // APP_ID_*
    uint8_t mem_owner;          // MEM_OWNER_*_64（内存归属统计用）
    uint64_t cpu_cycles;        // 外壳用 TSC 统计的该窗口回调耗时（任务管理器的 CPU% 列）
    uint8_t  cpu_pct;           // 最近一个采样周期的 CPU 占比（%）

    Window* next;               // z 序链表（外壳内部，应用勿动）
    // 外壳内部字段
    uint32_t anim_t0, anim_dur;
    uint8_t  anim_kind;         // 0=无 1=打开 2=最大化/还原
    uint8_t  closing;           // 已请求关闭
    uint8_t  resizing;
};

// ==================== 外壳 API（应用可用）====================
// --- 窗口生命周期 ---
Window* gui64_create_window(const char* title, int x, int y, int w, int h,
                            WindowDrawFn draw, WindowKeyFn on_key,
                            WindowClickFn on_click, int app_id);
void    gui64_destroy_window(Window* w);
void    gui64_set_active(Window* w);
void    gui64_set_title(Window* w, const char* utf8);
void    gui64_set_min_size(Window* w, int min_w, int min_h);
void    gui64_set_click2(Window* w, WindowClick2Fn fn);     // 补挂右键回调
void    gui64_set_tick(Window* w, WindowTickFn fn);         // 补挂定时回调
void    gui64_set_wheel(Window* w, WindowWheelFn fn);       // 补挂滚轮回调
void    gui64_set_geom(Window* w, int x, int y, int cw, int ch);  // 按客户区尺寸重排窗口
int     gui64_fit_window_to_client(Window* w, int cw, int ch);    // 只在不小于最小尺寸时改

// --- 重绘 ---
void    gui64_invalidate();                  // 整屏重绘
void    gui64_invalidate_window(Window* w);  // 只重绘某个窗口
void    gui64_flip_window(Window* w);        // 立即把该窗口区域提交上屏
void    gui64_dirty(int x, int y, int w, int h);

// --- ★ v0.11.1：窗口装饰的单一真源（内核窗口与 ring3 的 wl_surface 窗口共用）---
// 为什么导出：ring3 的 wl_surface 没有"标题栏/圆角"概念（客户端自绘会一人一个样），
// 所以**合成器接管装饰**：gui64 的 draw_window() 与 kernel/wl64.cpp 的合成路径调同一对函数。
//   前半（画在客户区内容**之前**）：阴影 + 标题栏玻璃 + 标题文字 + 三个按钮；
//   后半（画在客户区内容**之后**）：1px 玻璃边框 + 四角圆角裁切。
// 两个函数都是逐像素确定的（同一像素重复画结果相同），所以可以按遮挡切子矩形、设 clip 反复调用。
// 它们**不设 clip**（调用方负责）—— wl_surface 那条路必须先 fb_set_clip 再调。
// ★ v0.11.4：多做一件事 —— 标题栏左侧画**应用图标**（icon_kind = icons64 的 kind；0 = 不画，
//   标题文字仍在 x+8，逐像素与 v0.11.3 一致）。有图标时标题文字右移到 x+26。
void    gui64_deco_frame64(int x, int y, int w, int h, const char* title, int active, int icon_kind);
void    gui64_deco_edge64(int x, int y, int w, int h);
int     gui64_deco_h64();                    // 装饰占掉的高度（标题栏 24 + 上边框 1 = 25）

// --- 查询 ---
int     gui64_screen_w();
int     gui64_screen_h();
int     gui64_taskbar_h();
// ★ Dock 顶边 y：Dock 是最后绘制的覆盖层，压在窗口上面 —— 窗口默认尺寸必须留在它之上，
//   否则终端最后 1~2 行日志被 Dock 盖住（"日志跟到底部"却看不见）。0 = 没有 Dock。
int     gui64_dock_top64();
// （★ 缺陷 1：老朋友 gui64_start_menu_open() 已随老开始菜单一起删除 —— 用
//   kernel/startmenu64.h 的 startmenu64_is_open64() 查询"开始菜单是否打开"。）
Window* gui64_top_window();
Window* gui64_window_at(int i);              // 遍历所有窗口（0..gui64_window_count()-1）
Window* gui64_window_by_id64(int id);        // ★ v0.8.0：按**窗口槽**取（= Dock 运行项的 window_id）
int     gui64_window_count();
int     gui64_app_windows(int app_id);
bool    gui64_click_is_right();
// ★ v0.11.1：光标下有没有窗口（1 = 有）。拖拽落点判定用：桌面 = 没有窗口的地方。
int     gui64_hit_window64(int x, int y);
bool    gui64_window_alive(Window* w);       // 指针是否仍是活动窗口（防重复打开时用悬空指针）

// ==================== ★ v0.12.7：鼠标捕获（drag capture）====================
// 语义与 Win32 SetCapture 一致：捕获期间**所有**鼠标事件只投给捕获窗口，命中测试整体旁路。
// 为什么必须有它：外壳的鼠标分发一直按命中测试（gui64_hit_window64 / 窗口矩形）路由，指针一出
//   窗口事件就交给了别人 —— 拖拽越界后 motion/up 全丢，幽灵定格在窗口边缘、真移动永远不结算。
// 纪律：只有"我确实在拖"的模块才允许申请；松手（或窗口销毁）必须释放，否则整个桌面点不动。
// 打点：[GUI] drag capture on win=<slot> why=<why>   /   [GUI] drag capture off why=<why>
void    gui64_capture_mouse64(Window* w, const char* why);
void    gui64_release_mouse64(const char* why);
Window* gui64_mouse_capture64(void);         // 当前捕获者（nullptr = 没有）
void    gui64_close_all_windows();
int     gui64_close_app(int app_id);         // 关掉某应用的全部窗口（任务管理器"结束任务"用）

// --- 语言（中/英切换；外壳提供，应用用它选标题与文案）---
bool        gui64_lang_zh();
const char* gui64_tr(const char* en, const char* zh);
void        gui64_set_lang_zh(bool zh);      // 设置页切换中/英

// --- ★ 修复（④）：鼠标灵敏度（mouse.sens，千分比）--- 
// set：持久化（cfg64_set_mouse_sens64 -> store64）+ 外壳**立即生效**（改缩放基准，不等重启）
// get：设置页显示当前值（= 启动期从 config64 读回的那个 g_mouse_sens）
void        gui64_set_mouse_sens64(int permille);
int         gui64_get_mouse_sens64();

uint32_t    gui64_fps();                     // 外壳实测帧率（性能页/系统监视器用）
uint8_t     gui64_cpu_busy_pct();            // 外壳忙占比（性能页用）
// --- 桌面图标预缩放缓存（preload64 在进桌面之前调用；draw 路径自动使用缓存）---
int  gui64_preload_icons64();                     // 预缩放 3 桌面图标(48) + 开始图标(24)；返回缓存位图数
int  gui64_icon_cache_count64();                  // 当前缓存位图数（0..4）
void gui64_draw_icon_kind64(int x, int y, int kind);   // 桌面图标 kind 0..2（有缓存则只做混合）
void gui64_draw_start_icon64(int x, int y);            // 开始按钮图标（24x24）
// --- 重启 / 关机（外壳实现，终端/开始菜单都调）---
void    sys_reboot64();
void    sys_shutdown64();

// ==================== 各应用入口（一个应用一个 .cpp）====================
// 约定：xxx_open64() 创建（或激活已有的）窗口；xxx_reset64() 清空会话状态。
// 打开时必须在串口打一行 "[APP] xxx opened ..."，关闭打 "[APP] xxx closed"，
// 自动验收靠这些行判定。（文案见各应用文件顶部注释）
void app_calc_open64();
void app_calc_reset64();

void app_mines_open64();
void app_mines_reset64();

void app_term_open64();
void app_term_reset64();

void app_tmgr_open64();
void app_tmgr_reset64();

void app_settings_open64();
void app_settings_reset64();

// 这三个是轻量内置窗口（"我的电脑 / 系统监视器 / 关于"），32 位里没有独立文件；
// 由 shell 提供实现（见 kernel/gui64.cpp），此处只声明。
void app_monitor_open64();
void app_monitor_reset64();
void app_mypc_open64();
void app_about_open64();
void app_recycle_open64();

// ★ 应用注册表启动入口（实现见 gui64.cpp；kernel/app64.cpp 只做注册表读写）：
//   exec = "builtin:<短名>" 或卷内路径（ELF/VAP64 按文件头分派，见函数注释）。
//   开始菜单与桌面快捷方式都走这一条路（"一处登记、各入口同一行为"）。
int app_launch_exec64(const char* exec, const char* via);

// ★ v0.14.0：**带 argv 的注册表启动入口**（`arg1` = 程序收到的 argv[1]，NULL/空串 = 等价于
//   老入口）。为什么需要它：资源管理器双击走的是 `exp_spawn64` -> `proc64_start_elf64_argv64`
//   （argv[1] = 被双击文件的绝对路径），而开始菜单 / Dock / 桌面图标原来只有 exec、没有 arg ——
//   同一个程序从两条入口拿到**不同的 argv**（/bin/viewer 没有 argv[1] 就一个窗口都不开）。
//   老入口 `app_launch_exec64` 保留为只带 1 个参数的薄壳（`arg1 = nullptr`），所有既有调用点
//   行为不变。
int app_launch_exec_argv64(const char* exec, const char* arg1, const char* via);

// ==================== 桌面外壳主入口 ====================
// 由 kernel64.cpp 的已安装系统启动路径调用（不返回）。内部会：
//   初始化外壳状态 -> 注册内置窗口 -> 跑消息循环（输入分发 + 脏矩形重绘）。
[[noreturn]] void gui64_run(const BootInfo* bi);

// 外壳自检（启动期调用，返回 0 = 通过；打印 "[GUI64] selftest PASS"）
int gui64_selftest();
