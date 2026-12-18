// gui64.cpp - VimtuOS 64 位桌面外壳（桌面 + 图标 + 任务栏 + 开始菜单 + 窗口管理 + 消息循环）
//
// 这是 32 位 gui.cpp（4214 行）里"外壳"那一半的 64 位重写。应用本体已拆到各自文件
// （calc64/mines64/terminal64/settings64/taskmgr64），本文件只负责：
//   * 窗口生命周期与 z 序、拖拽移动、右键缩放、标题栏三按钮、最小化/最大化
//   * 桌面背景 + 图标（双击打开）+ 任务栏（开始按钮/窗口按钮/时钟）
//   * 开始菜单 10 项（与 32 位同名同序）+ 键盘导航
//   * 消息循环：输入分发 + **脏矩形重绘** + 光标
//   * 内置轻量窗口：我的电脑 / 系统监视器 / 关于 / 回收站
//   * 重启 / 关机（照抄 32 位那条"8042 -> 0xCF9 -> 三重故障"回退链）
//
// 关键设计（都吃过教训，别改回去）：
//   1) 脏矩形而不是整屏重绘：安装界面已经证明整屏重绘会把鼠标包读慢十几倍，
//      进而放大位移聚合（光标乱飞）。桌面同理：拖窗口/移光标只重画受影响的小块，
//      用 fb_set_clip + fb_flip_region 提交。缩放 != 100% 时 fb_flip_region 自己
//      退化成整帧（驱动里已处理），这里不用管。
//   2) 光标不做 save-under：每一帧都把光标区域**重画一遍底色再画光标**，
//      因为后备缓冲里本来就留着正确的背景像素，省一套存/取逻辑就不会有残影 bug。
//   3) 文字统一用 simhei 面（face 2）：它的子集含 ASCII + 常用汉字，标题里中英混排
//      不会出现豆腐块。每次自己画字前都 font_select(2)（应用会改 face）。
//   4) 应用的 userdata 一律由应用自己释放：外壳只调 on_close 回调，绝不 kfree，
//      否则会和应用自己的回收逻辑双释放（kfree_64 会拦住并刷日志）。

#include "x86_64.h"      // ★ v0.9.2：wall64_ratio_x1000()（动画时长的墙钟校准）
#include "trans64.h"     // ★ v0.9.3：统一状态机 + delta_time 时间轴
#include "gui64.h"
// ★ v0.9.3：1 = render() 只画不提交（登录->桌面过渡期间由 desktop_transition64() 统一整帧提交）
static int g_hold_flip_anim = 0;
#include "dock64.h"      // ★ v0.8.0：Dock 运行时列表 + 上下文菜单公开 API
#include "fb.h"
#include "virtio_gpu64.h"   // ★ v0.5.5：硬件光标平面（cursor_on / cursor_move）
#include "font.h"
#include "input.h"
#include "input64.h"     // ★ v0.14.0：ev64_focus_set64（appload 装载成功后把键盘焦点交给新应用）
#include "debug64.h"
#include "mem_64.h"
#include "x86_64.h"
#include "port.h"
#include "ata64.h"      // ★ v0.10.1：关机/重启前把每条盘的写缓存刷到介质（ata64_flush_all64）
#include "acpi64.h"      // ★ 本批：关机/重启走固件（FADT PM1a_CNT_BLK + DSDT \_S5 + RESET_REG）
// ---- 本轮接线：config64（配置）/ session64（会话策略）/ sysstate64（状态机+ring log）/ panic64（看门狗）----
#include "config64.h"
#include "session64.h"
#include "sysstate64.h"
#include "panic64.h"
#include "explorer64.h"   // 我的电脑/文件资源管理器（本轮：外壳只做钩子，实现全在 explorer64.cpp）
// ---- 本批（Windows 11 现代外观）：设计 Token（theme64）/ 现代图元（gfx64）/ 图像解码（img64）----
#include "theme64.h"
#include "gfx64.h"
#include "img64.h"
// ★ 本批（P1c）：锁屏 / 登录界面 / 多用户骨架（实现全在 locklogin64.cpp + userdb64.cpp）
#include "locklogin64.h"
// ★ P2：开始菜单（startmenu64）+ 四个二级弹窗/通知/设备 toast（panels64）
#include "startmenu64.h"
#include "panels64.h"
#include "settings64.h"      // ★ P3：设置页的启动期生效点（字体大小档 + 自定义渐变壁纸）
#include "desktopops64.h"     // ★ P5：桌面右键菜单 / 玻璃选择框 / 回收站 / 桌面图标集合
#include "icons64.h"         // ★ 本批：外置图标包（真图标）—— 内核里不含图标字节，见 icons64.h
#include "app64.h"            // ★ 应用注册表（/etc/apps.json）+ VAP64 启动器（app_launch_exec64 用）
#include "notepad64.h"        // ★ v0.14.0：内核内记事本（builtin:notepad → notepad64_new64）
#include "vfs64.h"            // 启动前读文件头判 ELF/VAP64
#include "proc64.h"           // 用户应用以**真进程**跑（create + start_elf）
#include "hda64.h"            // ★ 系统音效：startup/click/error 触发点 + 开机动画之外的既有驱动

// ★ 缺陷 6①：settings64.cpp 里的按用户偏好同步（theme/lock_mode）—— settings64.h 不在本批可改文件里，
//   所以在这里给出声明（实现在 settings64.cpp）。
void settings64_sync_user_prefs64(int theme_id, int lock_mode);

// ==================== 资源符号（build64.sh 用 objcopy 生成）====================
// ★ 本批（资源外置）：这里**曾经**有 5 个 raw 资源符号 —— 它们的内嵌字节合计 356,992 B：
//     _binary_logo_rgba_bin_start      144,000 B（240x150，开机/关机画面）
//     _binary_icon_mycomputer_bin_start 65,536 B（128x128，桌面/Dock 的"我的电脑"）
//     _binary_icon_recyclebin_bin_start 65,536 B（回收站）
//     _binary_icon_terminal_bin_start   65,536 B（终端）
//     _binary_icon_start_bin_start      16,384 B（64x64 开始按钮兜底图）
//   本轮按 /bin/shell.bin、/lib/tcc.bin、/etc/iconpack.bin 的既有模式把它们**搬进系统卷**
//   （构建期 tools/assets_pack_win.py 写进 /etc/logo.bin、/etc/icon_mypc.bin、/etc/icon_recycle.bin、
//   /etc/icon_term.bin、/etc/icon_start.bin），运行期只从卷里读（img64_load_asset64），
//   读不到就按下面各取用点的兜底顺序走（每一步都打点）。**内嵌数组一个都不留**。
// 仍然内嵌的两份（另有用途，不属本轮搬迁对象）：
//   * logo/kaisi.png 原始字节 —— 启动期幂等装进系统卷（/logo/kaisi.png + /kaisi.png），开始按钮读真图；
//     同时它是开机 logo 的**内置兜底**画源（见 logo_fallback_rgba64）。
//   * icon_start_mini.bin（24x24 = 2,304 B）—— 开始按钮的**内置兜底** mip（裸 system.img 无卷时用；
//     Dock 显示 46px、老接口显示 START_ICON_DISP=24px，24x24 的 mip 两边都够用）。
extern "C" const uint8_t _binary_kaisi_png_start[];
extern "C" const uint8_t _binary_kaisi_png_end[];
extern "C" const uint8_t _binary_icon_start_mini_bin_start[];
extern "C" const uint8_t _binary_icon_start_mini_bin_end[];

#define ICON_SRC_W 128          // 图标源图尺寸（RGBA，见 _make_icons.py）

// ==================== ★ 本批（资源外置）：内核外置资源的**卷内路径** ====================
// 与 tools/assets_pack_win.py 的 ASSETS 表一一对应（改一处就得改另一处；字节数在两侧都是钉死的）：
//   /etc/logo.bin        144,000 B = 240x150 RGBA（构建前的 logo_rgba.bin，逐字节搬）
//   /etc/icon_mypc.bin    65,536 B = 128x128 RGBA（构建前 icon_mycomputer.bin）
//   /etc/icon_recycle.bin 65,536 B = 128x128 RGBA（构建前 icon_recyclebin.bin）
//   /etc/icon_term.bin    65,536 B = 128x128 RGBA（构建前 icon_terminal.bin）
//   /etc/icon_start.bin   16,384 B = 64x64  RGBA（构建前 icon_start.bin）
// 为什么都在 /etc：那个目录在夹具卷/装好的卷里**一定存在**（新建根级目录会改卷根条目数，
// 见 kernel/icons64.h 的 ★ 段）；名字都 ≤ 31 B（NAME_MAX）。
#define LOGO64_ASSET_PATH   "/etc/logo.bin"
#define ICON64_ASSET_MYPC   "/etc/icon_mypc.bin"
#define ICON64_ASSET_RECYC  "/etc/icon_recycle.bin"
#define ICON64_ASSET_TERM   "/etc/icon_term.bin"
#define START64_ASSET_PATH  "/etc/icon_start.bin"
#define START_ICON_MIP_SIDE 24  // 内置兜底 mip 的边长（= build64.sh 生成的 icon_start_mini.bin）

// ==================== 几何常量 ====================
// ★ 本批（Windows 11 现代外观）：底部 32px 老任务栏 → Dock（高 60 + 离底 16 = 76）。
//   TASKBAR_H 这个名字**保留**，语义改为"底部保留区高度"（窗口最大化/拖拽钳制、图标拖动边界、
#define GUI64_GRIP   6          // ★ P5：窗口边缘/四角抓取带宽（px；窗口布局常数，不是视觉 Token）
#define TITLE_H      24         // 标题栏高（★ v0.12.13：原来这几行被重复定义两次，去掉一份）
#define BORDER       1          // 边框
#define DECO_H       (TITLE_H + BORDER)     // 客户区相对窗口顶部的偏移
#define DECO_W       (BORDER * 2)           // 客户区相对窗口左侧的偏移
#define TASKBAR_H    (THEME64_DOCK_H + THEME64_DOCK_MARGIN)
#define DOCK_H       THEME64_DOCK_H
#define DOCK_MARGIN  THEME64_DOCK_MARGIN
#define BTN_W        30         // 标题栏按钮宽
#define ICON_W       48         // 桌面图标位图边长
#define ICON_CELL_W  88         // 图标单元格（含标签）
#define ICON_CELL_H  84
#define MAX_WINS     16
#define CLOCK_W      210        // 右下角时钟玻璃片宽度（[UI] clock text 打点仍在这里）
#define LOGO_W       240        // 开机/关机画面用的 logo 嵌入尺寸（logo/logo.png，见 _make_logo.py）
#define LOGO_H       150
#define START_ICON_SRC   64     // 开始按钮图标源尺寸（logo/kaisi.png，见 _make_start_icon.py）
#define START_ICON_DISP  24     // 老接口（gui64_draw_start_icon64）的绘制尺寸；Dock 用 BEGIN_START_DISP
#define DOCK_START_DISP  THEME64_DOCK_ICON   // Dock 开始按钮图标 46（Token 44–48）

// ==================== 配色（Win10 风格）====================
#define C_DESKTOP    rgb(0, 84, 158)
#define C_TITLE_ACT  rgb(32, 32, 32)
#define C_TITLE_INA  rgb(88, 88, 88)
#define C_TITLE_TXT  rgb(255, 255, 255)
#define C_BORDER     rgb(120, 120, 120)
#define C_CLIENT     rgb(240, 240, 240)
#define C_BTN_HOVER  rgb(200, 60, 60)
#define C_TASKBAR    rgb(20, 20, 20)
#define C_TASK_BTN   rgb(48, 48, 48)
#define C_TASK_ACT   rgb(70, 70, 70)
#define C_MENU_BG    rgb(32, 32, 32)
#define C_MENU_SEL   rgb(0, 120, 215)
#define C_MENU_TXT   rgb(240, 240, 240)
#define C_ICON_TXT   rgb(255, 255, 255)
#define C_ICON_SEL   rgb(0, 120, 215)
// 标题栏三按钮（必须肉眼可区分）
#define C_BTN_BG      rgb(64, 64, 64)
#define C_BTN_BG_HOV  rgb(96, 96, 96)
#define C_BTN_CLOSE   rgb(180, 52, 52)
#define C_BTN_CLOSE_H rgb(232, 17, 35)
#define C_BTN_GLYPH   rgb(255, 255, 255)

// ==================== 状态 ====================
static Window   g_wins[MAX_WINS];
static bool     g_used[MAX_WINS];
static Window*  g_z = nullptr;              // z 序链表：头 = 最前
static int      g_screen_w = 0, g_screen_h = 0;
static bool     g_lang_zh = true;
static bool     g_click_right = false;
static int      g_dirty_x0, g_dirty_y0, g_dirty_x1, g_dirty_y1;   // 半开区间（= 当前要画的那一块）
static bool     g_dirty_any = false;
// ★ v0.8.0 修：后续待画的脏块（当前块画完再一块一块画，中间不丢输入）。
//   为什么：原来只有**一个包围盒**，"开始菜单左上角时间"与"Dock 右下角时钟"在同一秒内
//   都被弄脏时会合成 824x491（屏幕 39%）的巨块：实测一次重绘 ~490ms，
//   期间 PS/2 鼠标队列会溢出 -> 点击丢失（startmenu64_test 的 10 条点击用例就这么挂的）。
#define DIRTY_PEND_MAX 4
static int g_pend_x0[DIRTY_PEND_MAX], g_pend_y0[DIRTY_PEND_MAX];
static int g_pend_x1[DIRTY_PEND_MAX], g_pend_y1[DIRTY_PEND_MAX];
static int g_pend_n = 0;
static int      g_cur_x = 0, g_cur_y = 0, g_prev_cur_x = -1, g_prev_cur_y = -1;
static bool     g_first_frame = true;

// ==================== ★ P5：拖拽（移动 + 八向缩放）====================
enum { DRAG_NONE = 0, DRAG_MOVE, DRAG_RESIZE };
// 缩放方向位（八向）：L/R/T/B 组合，例如 RZ_L|RZ_T = 左上角
#define RZ_L   1
#define RZ_R   2
#define RZ_T   4
#define RZ_B   8
static int  g_drag = DRAG_NONE;
static int  g_resize_dir = 0;                 // DRAG_RESIZE 时的方向位
static int  g_drag_dx = 0, g_drag_dy = 0;
static Window* g_drag_w = nullptr;

// 桌面图标（★ P5：项的集合与持久化在 desktopops64.cpp —— 这里只留"选中/拖动"的交互状态）
static int  g_icon_sel = -1;
static uint32_t g_icon_last_tick = 0;
// 桌面图标拖动（>5px 才算拖动）与空白处玻璃选择框的状态（移植自 legacy32/kernel/gui.cpp）
static int  g_icon_drag_idx = -1;              // 正在拖动的图标（-1=无）
static int  g_icon_press_x = 0, g_icon_press_y = 0;            // 按下位置
static int  g_icon_press_icon_x = 0, g_icon_press_icon_y = 0;  // 按下时的图标位置
static bool g_icon_drag_moved = false;
#if GHOST64_DRAG
static int  g_icon_ghost_dx = 0, g_icon_ghost_dy = 0;   // ★ 第三十批：上一帧残影位移（用来擦掉旧残影位置）
#endif
// ★ 第三十批：带符号十进制打点（残影位移可能是负的；dbg64_dec 是无符号的）
static void dbg64_sdec64(int v) {
    if (v < 0) { dbg64_str("-"); dbg64_dec((uint64_t)(-v)); }
    else dbg64_dec((uint64_t)v);
}
// ★ 告警清理：g_start_icon_logged 已无任何引用（-Wextra unused-variable）—— 删掉变量本身，行为不变
// 外壳自检期间（gui64_selftest 建/销临时窗口、来回切语言）不触发会话/配置钩子：
// 那些临时窗口不是真实应用实例，自检的语言切换也不该写进持久化配置。
static bool g_in_selftest = false;
static bool g_title_btn_logged = false;

// ==================== ★ P5：光标形状（状态在 input.cpp，切换在下面的命中判定里）====================
static int  g_cursor_shape = MOUSE_CUR_ARROW;
static uint32_t g_cursor_log_budget = 200;

// ==================== ★ P5：最小化飞向 Dock（缩小 + 透明度渐隐）====================
#define FLY_MAX 2
#define FLY_SNAP_W 72
#define FLY_SNAP_H 48
struct FlyAnim {
    Window*  w;
    uint32_t t0;
    int      dur, frame;
    int      fx, fy, fw, fh;      // 起点（窗口几何）
    int      tx, ty, tw, th;      // 终点（Dock 图标）
    int      px, py, pw, ph;      // 上一帧的绘制矩形（擦旧帧用）
};
static FlyAnim g_fly[FLY_MAX];
static int     g_fly_n = 0;
static int     g_fly_evict = 0;             // ★ P7a-1：OOB 护栏命中次数（有值即证明曾经 pending >= FLY_MAX）
static uint32_t g_fly_snap[FLY_SNAP_W * FLY_SNAP_H];
static bool    g_fly_snap_ok = false;

// ==================== ★ P5：Dock 悬停窗口列表（可选择恢复指定窗口）====================
static int g_winlist_idx = -1;          // Dock 项下标（-1 = 不显示）
static int g_winlist_row = -1;          // 悬停行
static int g_winlist_x = 0, g_winlist_y = 0, g_winlist_w = 0, g_winlist_h = 0;
static int g_winlist_logged = 0;
static int g_rz_log_frames = 0;      // ★ P5：一次缩放拖动最多打 24 行"帧"（begin 处清零）

// ==================== ★ P5：程序加载中的"转圈"光标 + 恢复时的 scale/opacity 弹出 ====================
static Window*  g_load_w = nullptr;
static uint32_t g_load_t0 = 0;
static Window*  g_pop_w = nullptr;
static int      g_load_paints = 0;           // ★ P5：加载中的窗口已经画了几帧
static uint32_t g_pop_t0 = 0;
static bool     g_load_done = true;          // ★ P5：加载中的窗口是否已经画完第一帧（转圈结束条件）
static int      g_pop_dur = 0;
static int      g_pop_frame = 0;

// ---- ★ P5：本批新增函数的**前置声明**（定义在文件后半段"桌面交互细节"一节里）----
static int  resize_dir64(const Window* w, int mx, int my);
static int  resize_dir_shape64(int dir);
static const char* resize_dir_name64(int dir);
static void cursor_shape_update64(int mx, int my);
static Window* top_visible_win64(void);
static void fly_begin64(Window* w);
static int  fly_tick64(void);
static void fly_draw64(void);
static void pop_begin64(Window* w, const char* why);
static int  pop_active64(void);
static void pop_geom64(const Window* w, int* x, int* y, int* ww, int* hh);
static void pop_tick64(void);
static void winlist_update64(int mx, int my);
static void winlist_draw64(void);
static int  winlist_press64(int mx, int my);
static int  dock_anim_tick64(void);
static void log_win_geom64(const Window* win, const char* tag);
// ★ C10：装载期可见反馈（"正在启动 …"面板，定义在 appload 一节里；render() 每帧调一次）
static void appload_busy_draw64(void);
// ==================== 配置接线状态（config64 读到外壳里的值）====================
static bool g_text_mirror = false;      // ui.text_mirror：外壳 TrueType 文本水平镜像
static int  g_mouse_sens = 1700;        // mouse.sens（千分比）：1700 = 驱动基线（默认不变）
static bool g_mouse_sens_off = false;   // sens != 1700 才启用缩放（默认路径零行为变化）
static int  g_sens_base_x = -1, g_sens_base_y = -1;   // 上一次**写回驱动**的值（= g_sens_virt_*）
static int  g_sens_rem_x = 0, g_sens_rem_y = 0;       // 缩放余数（避免整数除法丢位移）
static int  g_sens_virt_x = 0, g_sens_virt_y = 0;     // 客人侧虚拟光标（缩放后的唯一真源）

// 鼠标灵敏度：把驱动**自上次写回以来累积的位移**按 sens/1700 缩放**恰好一次**，写回客人侧虚拟光标。
// ★ 修复（非线性 / 二次缩放；实测 1700→1.600、800→1.040、1500→1.420、2500→3.010 px/宿主计数，
//   而线性语义应为 sens/1000）：根因 = 基准取的是"从驱动**读回**的值"（旧代码 g_sens_base_x = rx）。
//   驱动位置里已经含了上一帧写回去的缩放值，于是 dx = rx_new - rx_old 把上一帧的缩放残差当成
//   **新位移**又缩放一次 —— 每步等效增益变成 1.6*(1-κ+κ²)（κ = sens/1700），κ 越大越离谱
//   （2500 档实测 +20%）。
//   修法：基准只认"我们**写回去**的值"（= virt）——于是 dx 恒等于驱动这段时间累积的**纯宿主位移**，
//   缩放恰好一次 -> 比值 = 1.6 × sens/1700（1.6 而非 1.7 是 input.cpp 每包 `dx*17/10` 的整数截断；
//   实测表见 tests/mouseperf64_test.py 的四档）。
// sens == 1700 时整个函数直接返回 —— 默认路径与改动前逐字节一致（既有鼠标验收不受影响）。
static void mouse_apply_sensitivity() {
    if (!g_mouse_sens_off) return;
    const int rx = mouse_get_x(), ry = mouse_get_y();
    if (g_sens_base_x < 0) {                    // 首次（含刚改完 sens）：只建立基准，不动光标
        g_sens_base_x = rx; g_sens_base_y = ry;
        g_sens_virt_x = rx; g_sens_virt_y = ry;
        return;
    }
    const int dx = rx - g_sens_base_x, dy = ry - g_sens_base_y;   // 纯宿主位移（自上次写回起）
    if (!dx && !dy) return;
    g_sens_rem_x += dx * g_mouse_sens;
    g_sens_rem_y += dy * g_mouse_sens;
    const int sx = g_sens_rem_x / 1700, sy = g_sens_rem_y / 1700;
    g_sens_rem_x -= sx * 1700;
    g_sens_rem_y -= sy * 1700;
    if (!sx && !sy) return;                     // 不足 1px：留在余数里，基准不动（下次接着算）
    g_sens_virt_x += sx;
    g_sens_virt_y += sy;
    // 与驱动同一个边界（input.cpp 每包把位置钳在 [0, w-1]）：不钳的话 virt 会跑到屏外，
    // 下一帧 dx 变成负数（幻影回移）—— 光标会贴边抖。
    if (g_screen_w > 1) {
        if (g_sens_virt_x < 0) g_sens_virt_x = 0;
        else if (g_sens_virt_x > g_screen_w - 1) g_sens_virt_x = g_screen_w - 1;
    }
    if (g_screen_h > 1) {
        if (g_sens_virt_y < 0) g_sens_virt_y = 0;
        else if (g_sens_virt_y > g_screen_h - 1) g_sens_virt_y = g_screen_h - 1;
    }
    mouse_set_pos(g_sens_virt_x, g_sens_virt_y);
    g_sens_base_x = g_sens_virt_x;              // ★ 基准 = 写回值（不是读回值 rx）
    g_sens_base_y = g_sens_virt_y;
}

// ★ 修复（④）：灵敏度改动的**运行期生效**入口。设置应用改滑轨时调它 —— 一次搞定三件事：
//   持久化（cfg64_set_mouse_sens64 写 config64/store64）、外壳实时生效（g_mouse_sens）、
//   重置缩放基准（否则会把"改设置那一帧的位移"当成一次跳变）。
//   旧行为：全仓没有一处调用 cfg64_set_mouse_sens64 —— 设置里怎么拖重启都不生效（本次修的就是它）。
void gui64_set_mouse_sens64(int permille) {
    cfg64_set_mouse_sens64(permille);                 // 钳制 800..2500 并落 store（持久化）
    g_mouse_sens = cfg64_mouse_sens64();              // 以配置里的最终值为准
    g_mouse_sens_off = (g_mouse_sens != 1700);
    g_sens_base_x = g_sens_base_y = -1;              // -1 = 下一帧重建基准（virt 也跟着重取）
    g_sens_virt_x = g_sens_virt_y = 0;
    g_sens_rem_x = g_sens_rem_y = 0;
    dbg64_line_begin64();
    dbg64_str("[CONF64] mouse sens set to=");
    dbg64_dec((uint64_t)g_mouse_sens);
    dbg64_str(" permille scaling=");
    dbg64_dec(g_mouse_sens_off ? 1 : 0);
    dbg64_str(" (baseline 1700)");
    hda64_play_named64("click", "sens-apply");        // 改动有即时反馈（系统音效触发点之一）
    dbg64_nl();
    dbg64_line_end64();
}
int gui64_get_mouse_sens64() { return g_mouse_sens; }

// 帧率/忙占比统计
static uint32_t g_frames = 0;
static uint32_t g_fps = 0;
// ★ 告警清理：g_fps_t0 已无任何引用（-Wextra unused-variable）—— 删掉变量本身，行为不变
static uint32_t g_fps_count = 0;
static uint64_t g_busy_cycles = 0, g_total_cycles = 0;
static uint8_t  g_busy_pct = 0;

// ==================== ★ P7a-14 取证：每秒一行"性能 / 输入"打点 ====================
// 为什么量在外壳里：鼠标**报告级**事件数、每帧重绘的 TSC 周期、整屏重绘占比，只有帧循环看得到。
// 口径（都在这一处算清，避免逐帧打日志刷爆串口 / 干扰既有验收）：
//   ev        本秒处理的鼠标**报告**数（input.cpp 的 mouse_has_event 边沿，消费后清零）
//   rn        本秒 render() 次数（= 实际提交的帧数）；full = 其中脏矩形 >= 90% 屏面积的"整屏重绘"次数
//   redraw_us 每次 render() 的平均耗时（TSC 周期 / 本秒实测 TSC 频率 -> µs）
//   mv/cur    本秒客人侧指针累计位移 / 当前指针位置（px）—— 用来量"宿主位移 -> 客人位移"
//   sens      mouse.sens（千分比；1700 = 驱动基线）
static uint32_t g_perf_ev = 0;
static uint64_t g_perf_rcyc = 0;
static uint32_t g_perf_rn = 0;
static uint32_t g_perf_full = 0;
static uint32_t g_perf_mv_x = 0, g_perf_mv_y = 0;
static uint64_t g_perf_tsc = 0;
static uint32_t g_perf_sec = 0;

static inline uint64_t rdtsc64() {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

// ==================== 脏矩形 ====================
// 某个图层包围盒是否与**当前**脏区相交（不相交 = 该图层整段可以跳过，像素结果不变）
static inline bool rect_hit64(int x, int y, int w, int h) {
    return !(x >= g_dirty_x1 || y >= g_dirty_y1 || x + w <= g_dirty_x0 || y + h <= g_dirty_y0);
}
// 开始菜单包围盒：菜单本体 + 远层阴影 68px + 电源二级菜单向上弹出（实测 pm 面板高 ~140）
static bool sm_box_hit64() {
    int mx = 0, my = 0, mw = 0, mh = 0;
    startmenu64_geom64(&mx, &my, &mw, &mh);
    return rect_hit64(mx - 72, my - 220, mw + 144, mh + 292);
}
static void dirty_coalesce64();     // 把后面队列里与前面（含当前块）相交的块合并
static void dirty_add(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > g_screen_w) x1 = g_screen_w;
    if (y1 > g_screen_h) y1 = g_screen_h;
    if (x1 <= x || y1 <= y) return;
    if (!g_dirty_any) {
        g_dirty_x0 = x; g_dirty_y0 = y; g_dirty_x1 = x1; g_dirty_y1 = y1;
        g_dirty_any = true;
        return;
    }
    // ★ v0.8.0：**相交才合并**。不相交就排到后面的队列（分次重绘），
    //   避免把屏幕两头的小块合成一个大包围盒。
    if (!(x >= g_dirty_x1 || y >= g_dirty_y1 || x1 <= g_dirty_x0 || y1 <= g_dirty_y0)) {
        if (x < g_dirty_x0) g_dirty_x0 = x;
        if (y < g_dirty_y0) g_dirty_y0 = y;
        if (x1 > g_dirty_x1) g_dirty_x1 = x1;
        if (y1 > g_dirty_y1) g_dirty_y1 = y1;
        dirty_coalesce64();
        return;
    }
    for (int i = 0; i < g_pend_n; i++) {
        if (x >= g_pend_x1[i] || y >= g_pend_y1[i] || x1 <= g_pend_x0[i] || y1 <= g_pend_y0[i]) continue;
        if (x < g_pend_x0[i]) g_pend_x0[i] = x;
        if (y < g_pend_y0[i]) g_pend_y0[i] = y;
        if (x1 > g_pend_x1[i]) g_pend_x1[i] = x1;
        if (y1 > g_pend_y1[i]) g_pend_y1[i] = y1;
        dirty_coalesce64();
        return;
    }
    if (g_pend_n < DIRTY_PEND_MAX) {
        g_pend_x0[g_pend_n] = x;  g_pend_y0[g_pend_n] = y;
        g_pend_x1[g_pend_n] = x1; g_pend_y1[g_pend_n] = y1;
        g_pend_n++;
        return;
    }
    // 队列满：并进"面积增量最小"的那一块（宁可多画小块，不画漏）
    {
        int best = -1, best_grow = 0;
        for (int i = 0; i <= g_pend_n; i++) {
            const int bx0 = (i < g_pend_n) ? g_pend_x0[i] : g_dirty_x0;
            const int by0 = (i < g_pend_n) ? g_pend_y0[i] : g_dirty_y0;
            const int bx1 = (i < g_pend_n) ? g_pend_x1[i] : g_dirty_x1;
            const int by1 = (i < g_pend_n) ? g_pend_y1[i] : g_dirty_y1;
            const int nx0 = (x < bx0) ? x : bx0, ny0 = (y < by0) ? y : by0;
            const int nx1 = (x1 > bx1) ? x1 : bx1, ny1 = (y1 > by1) ? y1 : by1;
            const int grow = (nx1 - nx0) * (ny1 - ny0) - (bx1 - bx0) * (by1 - by0);
            if (best < 0 || grow < best_grow) { best = i; best_grow = grow; }
        }
        if (best == g_pend_n) {
            if (x < g_dirty_x0) g_dirty_x0 = x;
            if (y < g_dirty_y0) g_dirty_y0 = y;
            if (x1 > g_dirty_x1) g_dirty_x1 = x1;
            if (y1 > g_dirty_y1) g_dirty_y1 = y1;
        } else {
            if (x < g_pend_x0[best]) g_pend_x0[best] = x;
            if (y < g_pend_y0[best]) g_pend_y0[best] = y;
            if (x1 > g_pend_x1[best]) g_pend_x1[best] = x1;
            if (y1 > g_pend_y1[best]) g_pend_y1[best] = y1;
        }
        dirty_coalesce64();
    }
}
// 合并：任意两块相交就并成一块（O(n^2)、n <= 4，很便宜）
static void dirty_coalesce64() {
    bool again = true;
    while (again) {
        again = false;
        // 队列内部
        for (int i = 0; i < g_pend_n && !again; i++) {
            for (int j = i + 1; j < g_pend_n; j++) {
                if (g_pend_x0[i] >= g_pend_x1[j] || g_pend_y0[i] >= g_pend_y1[j] ||
                    g_pend_x1[i] <= g_pend_x0[j] || g_pend_y1[i] <= g_pend_y0[j]) continue;
                if (g_pend_x0[j] < g_pend_x0[i]) g_pend_x0[i] = g_pend_x0[j];
                if (g_pend_y0[j] < g_pend_y0[i]) g_pend_y0[i] = g_pend_y0[j];
                if (g_pend_x1[j] > g_pend_x1[i]) g_pend_x1[i] = g_pend_x1[j];
                if (g_pend_y1[j] > g_pend_y1[i]) g_pend_y1[i] = g_pend_y1[j];
                for (int k = j; k + 1 < g_pend_n; k++) {
                    g_pend_x0[k] = g_pend_x0[k + 1]; g_pend_y0[k] = g_pend_y0[k + 1];
                    g_pend_x1[k] = g_pend_x1[k + 1]; g_pend_y1[k] = g_pend_y1[k + 1];
                }
                g_pend_n--;
                again = true;
                break;
            }
        }
        if (again) continue;
        // 队列 vs 当前块
        for (int j = 0; j < g_pend_n; j++) {
            if (g_pend_x0[j] >= g_dirty_x1 || g_pend_y0[j] >= g_dirty_y1 ||
                g_pend_x1[j] <= g_dirty_x0 || g_pend_y1[j] <= g_dirty_y0) continue;
            if (g_pend_x0[j] < g_dirty_x0) g_dirty_x0 = g_pend_x0[j];
            if (g_pend_y0[j] < g_dirty_y0) g_dirty_y0 = g_pend_y0[j];
            if (g_pend_x1[j] > g_dirty_x1) g_dirty_x1 = g_pend_x1[j];
            if (g_pend_y1[j] > g_dirty_y1) g_dirty_y1 = g_pend_y1[j];
            for (int k = j; k + 1 < g_pend_n; k++) {
                g_pend_x0[k] = g_pend_x0[k + 1]; g_pend_y0[k] = g_pend_y0[k + 1];
                g_pend_x1[k] = g_pend_x1[k + 1]; g_pend_y1[k] = g_pend_y1[k + 1];
            }
            g_pend_n--;
            again = true;
            break;
        }
    }
}
// 一块画完：把下一块装进当前槽；没有就清 g_dirty_any（= 本轮脏区全部提交完）
static void dirty_next64() {
    if (g_pend_n <= 0) { g_dirty_any = false; return; }
    g_dirty_x0 = g_pend_x0[0]; g_dirty_y0 = g_pend_y0[0];
    g_dirty_x1 = g_pend_x1[0]; g_dirty_y1 = g_pend_y1[0];
    for (int k = 0; k + 1 < g_pend_n; k++) {
        g_pend_x0[k] = g_pend_x0[k + 1]; g_pend_y0[k] = g_pend_y0[k + 1];
        g_pend_x1[k] = g_pend_x1[k + 1]; g_pend_y1[k] = g_pend_y1[k + 1];
    }
    g_pend_n--;
    g_dirty_any = true;
    dirty_coalesce64();       // 新当前块与剩下块相交就并（少画一次）
}
void gui64_dirty(int x, int y, int w, int h) { dirty_add(x, y, w, h); }
void gui64_invalidate() { dirty_add(0, 0, g_screen_w, g_screen_h); }

// hover 高亮用：把 (x,y) 处窗口的标题栏三按钮区域标脏（光标移入/移出都要重画）
static void dirty_title_buttons_at(int x, int y) {
    for (Window* w = g_z; w; w = w->next) {
        if (!w->visible || w->minimized) continue;
        const int bx = w->x + w->w - BORDER - BTN_W * 3;
        if (x >= bx - 2 && x < bx + BTN_W * 3 + 4 && y >= w->y && y < w->y + TITLE_H + BORDER) {
            dirty_add(bx - 2, w->y, BTN_W * 3 + 8, TITLE_H + BORDER);
            return;
        }
    }
}

// ==================== 窗口内部工具 ====================
static int win_index(Window* w) {
    if (!w) return -1;
    for (int i = 0; i < MAX_WINS; i++) if (&g_wins[i] == w) return i;
    return -1;
}
bool gui64_window_alive(Window* w) {
    int i = win_index(w);
    return i >= 0 && g_used[i] && !g_wins[i].closing;
}
static void recompute_client(Window* w) {
    w->client_x = w->x + BORDER;
    w->client_y = w->y + DECO_H;
    w->client_w = w->w - DECO_W;
    w->client_h = w->h - DECO_H - BORDER;
    if (w->client_w < 1) w->client_w = 1;
    if (w->client_h < 1) w->client_h = 1;
}
static void z_unlink(Window* w) {
    Window** pp = &g_z;
    while (*pp) {
        if (*pp == w) { *pp = w->next; return; }
        pp = &(*pp)->next;
    }
}
static void z_push_front(Window* w) {         // 置顶
    z_unlink(w);
    w->next = g_z;
    g_z = w;
}
static Window* win_at(int x, int y) {         // 命中测试（从最前开始）
    for (Window* w = g_z; w; w = w->next) {
        if (!w->visible || w->minimized) continue;
        if (x >= w->x && x < w->x + w->w && y >= w->y && y < w->y + w->h) return w;
    }
    return nullptr;
}

// ==================== 窗口 API ====================
Window* gui64_create_window(const char* title, int x, int y, int w, int h,
                            WindowDrawFn draw, WindowKeyFn on_key,
                            WindowClickFn on_click, int app_id) {
    int slot = -1;
    for (int i = 0; i < MAX_WINS; i++) if (!g_used[i]) { slot = i; break; }
    if (slot < 0) {
        dbg64_str("[GUI64] create_window: no free slot");
        dbg64_nl();
        return nullptr;
    }
    Window* win = &g_wins[slot];
    // 手工清零（不用 memset 以免依赖外部符号；也避免动到 next 指针）
    win->x = x; win->y = y; win->w = w; win->h = h;
    win->min_w = 120; win->min_h = 80;
    win->visible = true; win->active = false;
    win->minimized = false; win->maximized = false;
    win->norm_x = x; win->norm_y = y; win->norm_w = w; win->norm_h = h;
    win->draw = draw; win->on_key = on_key; win->on_click = on_click;
    win->on_click2 = nullptr; win->on_tick = nullptr; win->on_close = nullptr;
    win->on_mouse_move = nullptr; win->on_mouse_up = nullptr;   // ★ v0.12.7：捕获投递默认不挂
    win->on_wheel = nullptr;
    win->userdata = nullptr;
    win->app_id = (uint8_t)app_id;
    win->mem_owner = MEM_OWNER_APPS_64;
    win->next = nullptr;
    win->anim_t0 = 0; win->anim_dur = 0; win->anim_kind = 0;
    win->closing = 0; win->resizing = 0;
    win->cpu_cycles = 0; win->cpu_pct = 0;
    for (int i = 0; i < 32; i++) win->title[i] = 0;
    if (title) {
        int i = 0;
        for (; title[i] && i < 31; i++) win->title[i] = title[i];
        win->title[i] = 0;
    }
    // 夹到屏幕内
    if (w > g_screen_w) win->w = w = g_screen_w;
    if (h > g_screen_h - TASKBAR_H) win->h = h = g_screen_h - TASKBAR_H;
    if (win->x + w > g_screen_w) win->x = g_screen_w - w;
    if (win->y < 0) win->y = 0;
    if (win->x < 0) win->x = 0;
    recompute_client(win);
    g_used[slot] = true;
    // ★ v0.8.0（需求）：窗口创建 -> 向 Dock 发事件（window_id/app_id/title），Dock 动态加一个运行图标
    if (!g_in_selftest) dock64_on_window_create64(slot, app_id, win->title);
    z_push_front(win);
    gui64_set_active(win);
    dirty_add(win->x, win->y, win->w, win->h);
    // ★ 玻璃/亚克力模糊缓存只按矩形做键、不校验底层内容 —— 窗口出现后必须清，
    //   否则菜单/面板会把"窗口还不在时"的模糊结果贴上来（textstress64 实测的 1 级差来源）。
    gfx64_blur_invalidate64();
    // ★ P5：窗口刚建出来 = "程序加载中" —— 光标移到它上面会变成转圈（[INPUT64] cursor shape=wait）
    g_load_w = win;
    g_load_done = false;         // ★ P5：新窗口还没画完第一帧 -> 光标移到它上面是转圈
    g_load_paints = 0;
    g_load_t0 = ticks64();
    log_win_geom64(win, "new");   // ★ P5：窗口几何打点（自动验收要知道窗口在哪）
    if (!g_in_selftest)                        // 自检的临时窗口不算应用实例
        session64_app_opened64(app_id);        // 会话策略：清掉"待清理"标志（关掉又立刻打开的场景）
    return win;
}

void gui64_destroy_window(Window* w) {
    int i = win_index(w);
    if (i < 0 || !g_used[i]) return;
    // ★ v0.8.0（需求）：窗口关闭 -> 通知 Dock 按 window_id 移除对应运行图标（不影响固定图标）
    if (!g_in_selftest) dock64_on_window_close64(i);
    const int w_app = (int)w->app_id;         // 销毁后 app_id 会留在槽里，但语义上属于"已关"
    // ★ 修（v0.4.6）：旧位置的脏区要**连阴影一起**擦。原来只脏 (x,y,w,h)，远层阴影
    //   （blur/ dy 见 THEME64_SH_F_*）露在窗口外那一圈擦不到 —— 关窗后窗框没了、阴影留在
    //   壁纸上（与 P7a-4 的拖动残影同一类）。口径与 render()/拖动结束处一致。
    //   实测证据：tests/textstress64_test.py 的"菜单外壁纸右下"区域 base 与循环帧 max=34、
    //   差异像素 13.5%，而同一帧干净区域（左上）max=0。
    dirty_add(w->x - (THEME64_SH_F_BLUR * 2 + 4), w->y - (THEME64_SH_F_BLUR * 2 + 4),
              w->w + (THEME64_SH_F_BLUR * 2 + 4) * 2,
              w->h + (THEME64_SH_F_BLUR * 2 + 4) * 2 + THEME64_SH_F_DY);
    // 原窗口矩形也保留（阴影口径已覆盖，这里不重复加）
    gfx64_blur_invalidate64();                // 同上：窗口消失后，缓存里那份模糊已经过期
    if (w->on_close) w->on_close(w);          // 应用在这里释放 userdata（外壳绝不代劳）
    z_unlink(w);
    w->next = nullptr;
    w->draw = nullptr; w->on_key = nullptr; w->on_click = nullptr;
    w->on_click2 = nullptr; w->on_tick = nullptr; w->on_close = nullptr;
    w->on_mouse_move = nullptr; w->on_mouse_up = nullptr;       // ★ v0.12.7：捕获投递默认不挂
    w->userdata = nullptr;
    w->visible = false;
    g_used[i] = false;
    // 会话策略（session64）：关窗后是否清该应用的内容状态。这里只登记，真正的 reset 在
    // gui64 主循环的 session64_tick64() 里执行 —— 那是唯一"没有窗口销毁在栈上"的安全点。
    if (!g_in_selftest) session64_app_closed64(w_app);
    if (g_drag_w == w) { g_drag_w = nullptr; g_drag = DRAG_NONE; }
    // 焦点交给最上面的窗口
    Window* top = g_z;
    while (top && (!top->visible || top->minimized)) top = top->next;
    if (top) gui64_set_active(top);
}

// ★ P5：窗口几何打点（自动验收定位窗口用；创建与每次改几何都打一行）
static void log_win_geom64(const Window* win, const char* tag) {
    dbg64_line_begin64();
    dbg64_str("[UI] win geom tag=");
    dbg64_str(tag);
    dbg64_str(" title=");
    dbg64_str(win->title);
    dbg64_str(" app=");
    dbg64_dec((uint64_t)win->app_id);
    dbg64_str(" x=");
    dbg64_dec((uint64_t)win->x);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)win->y);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)win->w);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)win->h);
    dbg64_str(" client=");
    dbg64_dec((uint64_t)win->client_w);
    dbg64_str("x");
    dbg64_dec((uint64_t)win->client_h);
    dbg64_str(" grip=");
    dbg64_dec((uint64_t)GUI64_GRIP);
    dbg64_nl();
    dbg64_line_end64();
}


void gui64_set_active(Window* w) {
    for (Window* p = g_z; p; p = p->next) p->active = false;
    if (!w) return;
    w->active = true;
    w->minimized = false;
    z_push_front(w);
    dirty_add(w->x, w->y, w->w, w->h);
}

void gui64_set_title(Window* w, const char* utf8) {
    if (!gui64_window_alive(w)) return;
    int i = 0;
    for (; utf8 && utf8[i] && i < 31; i++) w->title[i] = utf8[i];
    w->title[i] = 0;
    dirty_add(w->x, w->y, w->w, TITLE_H + BORDER);
}

void gui64_set_min_size(Window* w, int mw, int mh) {
    if (!gui64_window_alive(w)) return;
    w->min_w = mw > 40 ? mw : 40;
    w->min_h = mh > 40 ? mh : 40;
}

void gui64_set_click2(Window* w, WindowClick2Fn fn) { if (gui64_window_alive(w)) w->on_click2 = fn; }
void gui64_set_tick(Window* w, WindowTickFn fn)     { if (gui64_window_alive(w)) w->on_tick = fn; }
void gui64_set_wheel(Window* w, WindowWheelFn fn)   { if (gui64_window_alive(w)) w->on_wheel = fn; }

void gui64_set_geom(Window* w, int x, int y, int cw, int ch) {
    if (!gui64_window_alive(w)) return;
    dirty_add(w->x, w->y, w->w, w->h);
    w->x = x; w->y = y;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    w->w = cw + DECO_W;
    w->h = ch + DECO_H + BORDER;
    if (w->w < w->min_w) w->w = w->min_w;
    if (w->h < w->min_h) w->h = w->min_h;
    recompute_client(w);
    dirty_add(w->x, w->y, w->w, w->h);
    log_win_geom64(w, "set");    // ★ P5：应用调用 set_geom 后几何变了 -> 打点（自动验收按它定位）
}

// 只在不违反最小尺寸时把窗口调整到指定客户区尺寸（返回 1 = 已应用）
int gui64_fit_window_to_client(Window* w, int cw, int ch) {
    if (!gui64_window_alive(w)) return 0;
    const int nw = cw + DECO_W, nh = ch + DECO_H + BORDER;
    if (nw < w->min_w || nh < w->min_h) return 0;
    if (nw == w->w && nh == w->h) return 1;
    dirty_add(w->x, w->y, w->w, w->h);
    w->w = nw; w->h = nh;
    if (w->x + w->w > g_screen_w) w->x = g_screen_w - w->w;
    if (w->y + w->h > g_screen_h - TASKBAR_H) w->y = g_screen_h - TASKBAR_H - w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
    recompute_client(w);
    log_win_geom64(w, "fit");    // ★ P5：应用自己改了几何（终端按列/行排版）也要能定位
    dirty_add(w->x, w->y, w->w, w->h);
    return 1;
}

void gui64_invalidate_window(Window* w) {
    if (!gui64_window_alive(w)) return;
    dirty_add(w->x, w->y, w->w, w->h);
}
void gui64_flip_window(Window* w) {
    if (!gui64_window_alive(w)) return;
    fb_flip_region(w->x, w->y, w->w, w->h);
}

int     gui64_screen_w()        { return g_screen_w; }
int     gui64_screen_h()        { return g_screen_h; }
int     gui64_taskbar_h()       { return TASKBAR_H; }
// ★ Dock 顶边（窗口默认尺寸的上限边界）：Dock 在窗口之后绘制（覆盖层），窗口压到它下面
//   就会被盖住 —— 终端最后 1~2 行日志因此看不见（v0.5.9 实测：client=964x724、窗口底 765、
//   Dock 顶 724 -> 最底两行被 Dock 遮住）。这里给出 Dock 顶边，让应用自己把默认高度收在上面。
int     gui64_dock_top64() {
    int top = g_screen_h - DOCK_MARGIN - DOCK_H;
    return (top > 0) ? top : 0;
}
Window* gui64_top_window()      { return g_z; }
bool    gui64_click_is_right()  { return g_click_right; }
int     gui64_window_count() {
    int n = 0;
    for (Window* w = g_z; w; w = w->next) if (w->visible) n++;
    return n;
}
Window* gui64_window_at(int i) {
    int k = 0;
    for (Window* w = g_z; w; w = w->next) {
        if (!w->visible) continue;
        if (k == i) return w;
        k++;
    }
    return nullptr;
}
// ★ v0.8.0：按窗口槽取（= Dock 运行项的 window_id）。与 gui64_window_at（z 序下标）不同。
Window* gui64_window_by_id64(int id) {
    if (id < 0 || id >= MAX_WINS || !g_used[id]) return nullptr;
    return &g_wins[id];
}
int gui64_app_windows(int app_id) {
    int n = 0;
    for (Window* w = g_z; w; w = w->next)
        if (w->visible && w->app_id == (uint8_t)app_id) n++;
    return n;
}
void gui64_close_all_windows() {
    for (int i = 0; i < MAX_WINS; i++)
        if (g_used[i]) gui64_destroy_window(&g_wins[i]);
}
int gui64_close_app(int app_id) {
    int n = 0;
    // 先收集再销毁：销毁会改链表
    for (int i = 0; i < MAX_WINS; i++) {
        if (g_used[i] && g_wins[i].app_id == (uint8_t)app_id) {
            gui64_destroy_window(&g_wins[i]);
            n++;
        }
    }
    return n;
}
bool        gui64_lang_zh() { return g_lang_zh; }
void        gui64_set_lang_zh(bool zh) {
    // 界面语言是 config64 的 ui.lang（-> store64 持久化）：这样"设置页切语言 -> 重启后还是该语言"成立。
    // 自检（gui64_selftest 会来回切语言）只改内存，不写持久化配置 —— 否则每次启动都会写盘。
    if (g_in_selftest) { g_lang_zh = zh; return; }
    cfg64_set_lang_zh64(zh ? 1 : 0);
    if (g_lang_zh == zh) return;
    g_lang_zh = zh;
    gui64_invalidate();
    dbg64_str(zh ? "[UI] lang zh" : "[UI] lang en");
    dbg64_nl();
    dbg64_line_begin64();
    dbg64_str("[CONF64] set key=ui.lang value=");
    dbg64_dec(zh ? 1 : 0);
    dbg64_str(" type=int (persisted via store64)");
    dbg64_nl();
    dbg64_line_end64();
}
const char* gui64_tr(const char* en, const char* zh) { return g_lang_zh ? zh : en; }
uint32_t    gui64_fps() { return g_fps; }
uint8_t     gui64_cpu_busy_pct() { return g_busy_pct; }


// 关机/重启画面（实现放在后面的"绘制区"：要用那里的 blit_rgba/text_ttf/text_w）
static void power_anim_screen(const char* txt, const char* log_tag);
// ==================== 重启 / 关机（★ 本批：走固件，不再硬编码 QEMU 端口）====================
// 等待工具：进了这里中断可能已经停，不能用 sleep；只要"足够长"的忙等。
static void power_wait_ms(int ms) {
    for (int i = 0; i < ms; i++)
        for (volatile int j = 0; j < 200000; j++) { }
}
void sys_reboot64() {
    // ★ v0.10.1：复位同样会丢设备缓存 —— 与关机同一条刷盘路径（打点里 why=reboot）。
    ata64_flush_all64("reboot");
    // 优雅停止：状态机 STOPPING -> 逆序停模块（含关窗）-> 会话快照 + 配置落盘 flush（store64）。
    // 看门狗在这里被挂起（sysstate64_stop_all64 内部调 panic64_watchdog_suspend64）。
    (void)sysstate64_stop_all64("reboot");
    power_anim_screen(gui64_tr("Restarting...", "正在重启..."), "[UI] reboot anim start");
    // ★ 本批：先走 ACPI 2.0+ 规定的复位寄存器（FADT RESET_REG + RESET_VALUE）。
    //   它比 8042 脉冲 / 0xCF9 更通用 —— 不少真机只认这一条，而 0xCF9 只有芯片组认。
    {
        const uint64_t rr = acpi_reset_reg_addr64();
        if (rr != 0 && rr <= 0xFFFFu) {
            dbg64_str("[RESET] sys_reboot64: FADT reset_reg port=0x");
            dbg64_hex64(rr);
            dbg64_str(" val=0x");
            dbg64_hex64((uint64_t)acpi_reset_reg_value64());
            dbg64_nl();
            outb((uint16_t)rr, acpi_reset_reg_value64());
            power_wait_ms(1000);
        } else {
            dbg64_str("[RESET] sys_reboot64: 无 FADT reset_reg（表里没给合法 IO 端口）");
            dbg64_nl();
        }
    }
    dbg64_str("[RESET] sys_reboot64: 8042 pulse");
    dbg64_nl();
    while (inb(0x64) & 1) (void)inb(0x60);     // 排空
    outb(0x64, 0xFE);
    for (volatile int i = 0; i < 3000000; i++) { }
    dbg64_str("[RESET] 8042 failed -> PCI reset (0xCF9)");
    dbg64_nl();
    outb(0xCF9, 0x02);
    for (volatile int i = 0; i < 2000; i++) { }
    outb(0xCF9, 0x06);
    for (volatile int i = 0; i < 3000000; i++) { }
    dbg64_str("[RESET] 0xCF9 failed -> triple fault");
    dbg64_nl();
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) null_idt = {0, 0};
    __asm__ volatile("lidt %0" ::"m"(null_idt));
    __asm__ volatile("int $0x03");
    dbg64_str("[RESET] FAILED (hardware refuses to reset)");
    dbg64_nl();
    for (;;) __asm__ volatile("cli; hlt");
}

void sys_shutdown64() {
    // ★ v0.10.1：先停服务（不再有新写进来），再刷盘，最后才断电。
    //   顺序不能反：刷完还有人写，等于白刷。
    (void)sysstate64_stop_all64("shutdown");
    ata64_flush_all64("shutdown");
    power_anim_screen(gui64_tr("Shutting down...", "正在关机..."), "[UI] shutdown anim start");
    // ★ 本批：真 ACPI S5 —— 端口和睡眠类型都来自固件（FADT PM1a_CNT_BLK + DSDT \_S5），
    //   不再是"硬编码 QEMU 的 0x604"。阶梯（每一级都打点，只有没断电才往下走）：
    //     ① S5，SLP_TYPa = \_S5（拿不到就是 5）
    //     ② S5，SLP_TYPa = 0（QEMU / 一部分固件的 \_S5 就是 0，① 在它们上面会被忽略）
    //     ③ 0x604 = 0x2000：QEMU piix4 的历史兼容口（FADT 没给端口时兜底）
    //     ④ halt —— ★ 绝不写 8042 0xFE：那是**复位**，会把"关机"变成"重启"（本批修掉的缺陷）
    const uint32_t pm_port = acpi_pm1a_cnt_blk64();
    const int      typ     = acpi_s5_slp_typa64();
    dbg64_str("[SHUTDOWN] acpi s5 pm1a_cnt=");
    if (pm_port != 0) { dbg64_str("0x"); dbg64_hex64(pm_port); } else dbg64_str("none");
    dbg64_str(" slp_typa=");
    dbg64_dec((uint64_t)typ);
    dbg64_str(" src=");
    dbg64_str(acpi_s5_source64());
    dbg64_nl();

    if (acpi_poweroff64()) {                    // ①
        power_wait_ms(1500);
        dbg64_str("[SHUTDOWN] s5 slp_typa=");
        dbg64_dec((uint64_t)typ);
        dbg64_str(" ignored (still running) -> next");
        dbg64_nl();
        if (typ != 0 && acpi_poweroff_typ64(0)) {   // ②
            power_wait_ms(1500);
            dbg64_str("[SHUTDOWN] s5 slp_typa=0 ignored (still running) -> next");
            dbg64_nl();
        }
    } else {
        dbg64_str("[SHUTDOWN] acpi s5 unavailable (no FADT / illegal port) -> next");
        dbg64_nl();
    }

    if (pm_port != 0x604u) {                    // ③
        dbg64_str("[SHUTDOWN] legacy compat port 0x604 val=0x2000");
        dbg64_nl();
        outw(0x604, 0x2000);
        power_wait_ms(1500);
    }
    dbg64_str("[SHUTDOWN] FAILED -> halt (deliberately NOT 8042 0xFE: that is a RESET)");
    dbg64_nl();
    for (;;) __asm__ volatile("cli; hlt");
}

// ==================== 图标绘制 ====================
// 把任意尺寸 RGBA 源图最近邻缩放到 dw×dh，并**与后备缓冲现有像素做 alpha 混合**
// （驱动自带的 fb_blit_rgba 是"对黑底混合"，直接铺在蓝色桌面上会发暗，所以这里自己混）。
// a_scale：0..255 的整体不透明度乘数（开机 logo 淡入用；255 = 原样）。
static void blit_rgba(int x, int y, int dw, int dh, const uint8_t* src, int sw, int sh, int a_scale) {
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    for (int j = 0; j < dh; j++) {
        const int sy = j * sh / dh;
        for (int i = 0; i < dw; i++) {
            const int sx = i * sw / dw;
            const uint8_t* p = src + (((size_t)sy * (size_t)sw) + (size_t)sx) * 4;
            int a = p[3];
            if (a == 0 || a_scale <= 0) continue;
            if (a_scale < 255) a = a * a_scale / 255;
            if (a <= 0) continue;
            const int px = x + i, py = y + j;
            if (px < 0 || py < 0 || px >= g_screen_w || py >= g_screen_h) continue;
            uint32_t out;
            if (a >= 252) {
                out = 0xFF000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            } else {
                const uint32_t bg = fb_get_pixel(px, py);
                const uint32_t r = ((uint32_t)p[0] * (uint32_t)a + ((bg >> 16) & 0xFF) * (uint32_t)(255 - a)) / 255;
                const uint32_t g = ((uint32_t)p[1] * (uint32_t)a + ((bg >> 8) & 0xFF) * (uint32_t)(255 - a)) / 255;
                const uint32_t b = ((uint32_t)p[2] * (uint32_t)a + (bg & 0xFF) * (uint32_t)(255 - a)) / 255;
                out = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
            fb_putpixel(px, py, out);
        }
    }
}
// 前置声明（定义在下面 Dock 那一节）：把 Img64（0xAARRGGBB）转成 RGBA 字节流 + 最近邻缩放到 dw×dh
static void dock_rgba_from_img64(const Img64* im, uint8_t* dst, int dw, int dh);


// ==================== ★ 本批（资源外置）：开机/关机画面的 logo ====================
// 240x150 RGBA（144,000 B）原本内嵌在内核里（_binary_logo_rgba_bin_start），本轮搬进系统卷
// 的 /etc/logo.bin。取用顺序（每一步都打点，验收 grep 用）：
//   ① 卷里 /etc/logo.bin（构建期由 tools/assets_pack_win.py 写进去的那份 240x150 RGBA）；
//      成功 -> 打点 [IMG64] asset path=/etc/logo.bin want=144000 bytes=144000 src=vfs ok=1
//   ② 内置兜底：内核里**仍在**的 logo/kaisi.png 原始字节解成 132x132 RGBA 居中画 + 一行 "VimtuOS"。
//      这是"读不到时回落内置绘制"，界面绝不空 —— 并由 [UI] boot logo show 行如实标出 src=。
// 为什么缓存：开机 logo 与关机画面都要用同一张图，读一次（144 KB）留在堆上（48 MB 堆，占比可忽略）。
static const char* g_logo_src_desc = "builtin:kaisi.png";   // [UI] boot logo show 行的 src=

static uint8_t* logo_asset_rgba64() {
    static uint8_t* buf = nullptr;
    static int state = 0;                                   // 0 = 未试；1 = 卷里有；-1 = 没有
    if (state == 0) {
        state = -1;
        const int want = LOGO_W * LOGO_H * 4;
        if (img64_load_asset64(LOGO64_ASSET_PATH, (uint32_t)want, &buf) == want && buf) {
            state = 1;
            g_logo_src_desc = "vfs:" LOGO64_ASSET_PATH;
        } else {
            buf = nullptr;
        }
    }
    return state > 0 ? buf : nullptr;
}

// 内置兜底画源：把内核里仍在的 logo/kaisi.png（158x158 PNG）解码后缩成 132x132 RGBA
static const uint8_t* logo_fallback_rgba64() {
    static uint8_t fb[132 * 132 * 4];
    static int state = 0;
    if (state == 0) {
        state = -1;
        const uint32_t n = (uint32_t)(_binary_kaisi_png_end - _binary_kaisi_png_start);
        Img64 im{};
        if (n > 0 && img64_decode64(_binary_kaisi_png_start, (int)n, &im) == 0) {
            dock_rgba_from_img64(&im, fb, 132, 132);
            img64_free64(&im);
            state = 1;
        }
    }
    return state > 0 ? fb : nullptr;
}

// 画一帧开机 logo（含兜底），并把"这一帧真正提交的矩形"通过 out 参数回给调用方（只 flip 这一块）。
static void boot_logo_draw64(int a_scale, int* rx, int* ry, int* rw, int* rh) {
    const int x0 = (g_screen_w - LOGO_W) / 2;
    const int y0 = (g_screen_h - LOGO_H) / 2;
    *rx = x0; *ry = y0; *rw = LOGO_W; *rh = LOGO_H;
    const uint8_t* src = logo_asset_rgba64();
    if (src) {
        blit_rgba(x0, y0, LOGO_W, LOGO_H, src, LOGO_W, LOGO_H, a_scale);
        return;
    }
    // 兜底：居中 132x132 的 kaisi 图标 + 一行 "VimtuOS"（同一条 alpha 淡入；不动字号档位）
    const int s = 132;
    const int fx = (g_screen_w - s) / 2;
    const int fy = (g_screen_h - s) / 2 - 14;
    const uint8_t* fb = logo_fallback_rgba64();
    if (fb) blit_rgba(fx, fy, s, s, fb, s, s, a_scale);
    const int v = 200 * a_scale / 255;
    const uint32_t fg = ((uint32_t)v << 16) | ((uint32_t)v << 8) | (uint32_t)v;
    const int face_save = font_current_face();
    font_select(FONT_FACE_ASCII);
    const int tw = font_text_width("VimtuOS");
    font_draw_text((g_screen_w - tw) / 2, fy + s + 6, "VimtuOS", fg);
    font_select(face_save);
    *rx = fx - 8; *ry = fy - 8; *rw = s + 16; *rh = s + 16 + font_line_height() + 8;
}
// ==================== ★ v0.9.0：开机动画（Windows 11 风格：居中 logo + 环形点阵转圈，3~5 秒）====================
// 需求（用户原文）：启动日志自动滚动（**真日志**，kernel/console64.cpp 回放）-> 启动动画（Win11 风格、
//   logo 是我们的、3~5 秒）-> 淡出淡入过渡 -> 锁屏。本函数是第二段：
//   * 黑底 + 屏幕居中 logo（来源顺序不变：卷里 /etc/logo.bin -> 内置 kaisi 图标 + 一行 "VimtuOS"）；
//   * logo 下方 12 个点排成环形、整环匀速转（约 1.2s 一圈），头部最亮、尾部渐暗 —— Win11 观感；
//   * 时长按 **elapsed_ms** 推进（不是帧数）：TCG 下帧率不稳也不会跑出 3~5 秒；实测值打在 elapsed_ms=，
//     不是声称；
//   * 末尾 300ms 把画面淡到全黑 = "启动动画淡出"；紧跟的"锁屏淡入"在 kernel/locklogin64.cpp 的
//     fade_in_lock64()（先只画不提交、快照，再用 4x4 Bayer 抖动把真正的锁屏画面逐像素揭示出来）；
//   * ★ v0.9.1：启动动画**不可跳过**（用户要求「绝对不可以」）。这段时间按的键全部被
//     kbd_drain() 吞掉：不跳过、也不会变成锁屏上的回车。
// 打点（前缀原样保留，新字段追加在行尾）：
//   [BOOT64] anim start target_ms=4000 fin_ms=300 hold_ms=3400 fout_ms=300 dots=12 rev_ms=1200 src=…
//   [UI] boot logo show frames=N fade=ok src=… fadein_ms=… hold_ms=… fadeout_ms=… target_ms=… drawn=N
//        elapsed_ms=N skipped=0 style=win11-dots dots=12 dot_r=4 rev_ms=1200 skippable=0
//   [BOOT64] anim done frames=N elapsed_ms=N skipped=0

// 整数 sin/cos（度 -> -1024..1024）：Bhaskara 近似，误差 < 0.2%，内核里不引 libm。
//   sin(d°) ≈ 4d(180-d) / (40500 - d(180-d))，0 <= d <= 180
static int boot_sin1024_64(int deg) {
    deg %= 360;
    if (deg < 0) deg += 360;
    int sign = 1;
    if (deg > 180) { deg -= 180; sign = -1; }
    const int v = 4 * deg * (180 - deg);
    const int d = 40500 - deg * (180 - deg);
    const int r = (v * 1024 + d / 2) / d;
    return sign * r;
}
static int boot_cos1024_64(int deg) { return boot_sin1024_64(deg + 90); }

// ★ v0.9.2：开机动画重写（用户要求：纯黑底 + 屏幕正中我们的 logo + **logo 正下方一排 5 个小圆点**
//   做波浪形依次亮起/跳跃；3~5 秒；只重画点所在的那一行像素；同步阻塞；**绝对不可以按任意键跳过**）。
// 关键实现约束（为什么这么写）：
//   * 时长按 **elapsed_ms** 推进（不是帧数）：TCG 下帧率不稳，按帧数会跑出 3~5 秒的窗口；
//   * 每帧只清两块矩形（logo 框 + 点阵行框），只提交这两块的并集 —— 绝不整屏重绘；
//   * 波浪用整数查表 sin（boot_sin1024_64，Bhaskara 近似，误差 < 0.2%，内核里不引 libm）：
//     第 i 个点的相位 = elapsed 相位 + i*(360/DOTS)，亮度/上跳都取它的值 —— 5 个点依次亮起；
//   * 末尾 fout_ms 把 logo/点按 alpha 淡到黑（= 启动动画淡出到纯黑）；锁屏的淡入在
//     kernel/locklogin64.cpp 的 fade_in_lock64()；
//   * 动画期间按的键全部被 kbd_drain() 吞掉：不跳过、也不会变成锁屏上的回车。
// 打点（前缀原样保留，新字段一律追加在行尾，验收脚本 grep）：
//   [BOOT64] anim start target_ms=4000 fin_ms=400 hold_ms=3200 fout_ms=400 dots=5 rev_ms=1200 src=…
//            wave_ms=1200 dot_r=6 gap=34 bounce=6 layout=row skippable=0
//   [UI] boot logo show frames=N fade=ok src=… fadein_ms=… hold_ms=… fadeout_ms=… target_ms=… drawn=N
//        elapsed_ms=N skipped=0 style=win11-dots dots=5 dot_r=6 rev_ms=1200 skippable=0 layout=row
//   [BOOT64] anim done frames=N elapsed_ms=N skipped=0
static void boot_logo_fade_in(void) {
    // ★ v0.9.2：时长按**真实墙钟**换算（需求 3~5 秒说的是"眼睛看到的秒"）。
    //   rps = 每个墙钟秒对应多少 guest 毫秒：原生机型 ≈1000，TCG 实测 ≈1900（虚拟 PIT 比墙钟快）。
    //   拿不到锚点/值离谱就按 1000 走（= 老行为），并在打点里如实写 rps=。
    int rps = wall64_ratio_x1000();
    if (rps < 300 || rps > 8000) rps = 1000;
    const int fin_ms = 400 * rps / 1000, hold_ms = 3200 * rps / 1000, fout_ms = 400 * rps / 1000;
    const int total_ms = fin_ms + hold_ms + fout_ms;           // 墙钟 4000ms（需求 3~5s）
    const int DOTS = 5, WAVE_MS = 1200, DOT_R = 6, GAP = 34, BOUNCE = 6;
    fb_clear(rgb(0, 0, 0));
    fb_flip();
    const int cx = g_screen_w / 2, cy = g_screen_h / 2;
    // logo 框：**必须覆盖 boot_logo_draw64() 真正画的矩形**（它把 logo 画在屏幕正中，
    //   兜底分支还要再往下占一行 "VimtuOS"）—— 所以清屏框就是这块 280x200 的居中盒，别自己挪。
    const int lbx = cx - 140, lby = cy - 110, lbw = 280, lbh = 200;
    // 点阵行框：5 个点等距排在 logo 正下方（含上跳余量）
    const int dy0 = cy + 112;                                  // logo 盒下沿 cy+90 再留 22px
    const int row_w = (DOTS - 1) * GAP + 2 * (DOT_R + BOUNCE) + 8;
    const int sbx = cx - row_w / 2, sby = dy0 - (DOT_R + BOUNCE) - 8;
    const int sbw = row_w, sbh = 2 * (DOT_R + BOUNCE) + 16;
    const int ux = (lbx < sbx) ? lbx : sbx;
    const int uy = (lby < sby) ? lby : sby;
    const int ux1 = ((lbx + lbw) > (sbx + sbw)) ? (lbx + lbw) : (sbx + sbw);
    const int uy1 = ((lby + lbh) > (sby + sbh)) ? (lby + lbh) : (sby + sbh);

    // ★ v0.9.1：不再记 k0、也不再判"任意键跳过"——启动动画不可跳过。
    dbg64_line_begin64();
    dbg64_str("[BOOT64] anim start target_ms=");
    dbg64_dec((uint64_t)total_ms);
    dbg64_str(" fin_ms=");  dbg64_dec((uint64_t)fin_ms);
    dbg64_str(" hold_ms="); dbg64_dec((uint64_t)hold_ms);
    dbg64_str(" fout_ms="); dbg64_dec((uint64_t)fout_ms);
    dbg64_str(" dots=");    dbg64_dec((uint64_t)DOTS);
    dbg64_str(" rev_ms=");  dbg64_dec((uint64_t)WAVE_MS);
    dbg64_str(" src=");     dbg64_str(g_logo_src_desc);
    dbg64_str(" wave_ms="); dbg64_dec((uint64_t)WAVE_MS);
    dbg64_str(" dot_r=");   dbg64_dec((uint64_t)DOT_R);
    dbg64_str(" gap=");     dbg64_dec((uint64_t)GAP);
    dbg64_str(" bounce=");  dbg64_dec((uint64_t)BOUNCE);
    dbg64_str(" layout=row skippable=0 rps=");
    dbg64_dec((uint64_t)rps);
    dbg64_str(" wall_target_ms=4000 (log 回放 -> 本动画 -> 淡出 -> 锁屏淡入)");
    dbg64_nl();
    dbg64_line_end64();

    const uint32_t t0 = ticks64();
    uint32_t next = t0;
    int frames = 0, drawn = 0, skipped = 0;
    for (;;) {
        const uint32_t now = ticks64();
        const uint32_t el_ms = (uint32_t)((uint64_t)(now - t0) * 1000u / PIT_HZ_64);
        if ((int)el_ms >= total_ms) break;
        if ((int32_t)(now - next) < 0) { __asm__ volatile("pause"); continue; }
        next += PIT_HZ_64 / 60;                             // 60Hz 节拍（落后就丢帧，不补）
        panic64_watchdog_kick64();
        int a;
        if ((int)el_ms < fin_ms)                     a = (int)(el_ms * 255u / (uint32_t)fin_ms);
        else if ((int)el_ms < fin_ms + hold_ms)      a = 255;
        else a = (int)((uint32_t)(total_ms - (int)el_ms) * 255u / (uint32_t)fout_ms);
        if (a > 255) a = 255;
        if (a < 0) a = 0;
        // 1) 只清这两块（黑底；其余像素一个都不碰）
        fb_fill_rect(lbx, lby, lbw, lbh, rgb(0, 0, 0));
        fb_fill_rect(sbx, sby, sbw, sbh, rgb(0, 0, 0));
        // 2) logo（alpha = a；来源与兜底都在 boot_logo_draw64 里）
        {
            int rx = 0, ry = 0, rw = 0, rh = 0;
            boot_logo_draw64(a, &rx, &ry, &rw, &rh);
        }
        // 3) 一排 5 个点：相位错开 360/5 = 72°，亮度和上跳都跟着相位走（波浪）
        const int base = (int)((el_ms % (uint32_t)WAVE_MS) * 360u / (uint32_t)WAVE_MS);
        for (int i = 0; i < DOTS; i++) {
            const int ang = (base + i * (360 / DOTS)) % 360;
            const int sn = boot_sin1024_64(ang);            // -1024..1024
            const int u = (sn + 1024) / 2;                   // 0..1024（0.0..1.0）
            const int da = a * (70 + 185 * u / 1024) / 255;  // 亮度 70..255（再乘整体淡入/淡出）
            if (da <= 0) continue;
            const int px = cx + (i - (DOTS - 1) / 2) * GAP;
            const int py = dy0 - (BOUNCE * u) / 1024;        // 最亮的那个点跳起来
            gfx64_fill_round64(px - DOT_R, py - DOT_R, DOT_R * 2, DOT_R * 2, DOT_R,
                               rgb(232, 238, 248), da);
        }
        fb_flip_region(ux, uy, ux1 - ux, uy1 - uy);          // 只提交这两块的并集
        frames++;
        drawn++;
    }
    const uint32_t elapsed_ms = (uint32_t)((uint64_t)(ticks64() - t0) * 1000u / PIT_HZ_64);
    // ★ v0.9.1：动画期间按的键全部吞掉（既不跳过，也不让它们变成锁屏上的回车）。
    kbd_drain();
    skipped = 0;                        // 字段保留（日志格式不变），但从此恒为 0
    dbg64_line_begin64();
    dbg64_str("[UI] boot logo show frames=");
    dbg64_dec((uint64_t)frames);
    dbg64_str(" fade=ok src=");
    dbg64_str(g_logo_src_desc);
    dbg64_str(" fadein_ms=");  dbg64_dec((uint64_t)fin_ms);
    dbg64_str(" hold_ms=");    dbg64_dec((uint64_t)hold_ms);
    dbg64_str(" fadeout_ms="); dbg64_dec((uint64_t)fout_ms);
    dbg64_str(" target_ms=");  dbg64_dec((uint64_t)total_ms);
    dbg64_str(" drawn=");      dbg64_dec((uint64_t)drawn);
    dbg64_str(" elapsed_ms="); dbg64_dec((uint64_t)elapsed_ms);
    dbg64_str(" skipped=");    dbg64_dec((uint64_t)skipped);
    dbg64_str(" style=win11-dots dots="); dbg64_dec((uint64_t)DOTS);
    dbg64_str(" dot_r=");      dbg64_dec((uint64_t)DOT_R);
    dbg64_str(" rev_ms=");     dbg64_dec((uint64_t)WAVE_MS);
    dbg64_str(" skippable=0");   // ★ v0.9.1：启动动画不可跳过（按任意键也走满 3~5 秒）
    dbg64_str(" layout=row");    // ★ v0.9.2：一排 5 点波浪（不是环形转圈）
    dbg64_str(" wall_ms=");
    dbg64_dec((uint64_t)elapsed_ms * 1000u / (uint64_t)(rps > 0 ? rps : 1000));
    dbg64_nl();
    dbg64_line_end64();
    dbg64_line_begin64();
    dbg64_str("[BOOT64] anim done frames=");
    dbg64_dec((uint64_t)frames);
    dbg64_str(" elapsed_ms=");
    dbg64_dec((uint64_t)elapsed_ms);
    dbg64_str(" wall_ms=");
    dbg64_dec((uint64_t)elapsed_ms * 1000u / (uint64_t)(rps > 0 ? rps : 1000));
    dbg64_str(" rps=");
    dbg64_dec((uint64_t)rps);
    dbg64_str(" skipped=");
    dbg64_dec((uint64_t)skipped);
    dbg64_nl();
    dbg64_line_end64();
}

// ★ 本批（资源外置）：**这里原来有 icon_src(kind)** —— 它直接返回内核内嵌的 3 张 128x128 RGBA 位图
//   （各 65,536 B，合计 196,608 B），Dock / 桌面图标都靠它。本轮这三张位图搬进了系统卷的
//   /etc/icon_mypc.bin、/etc/icon_recycle.bin、/etc/icon_term.bin，内核侧改成"从卷里读一次 +
//   预缩放进缓存"（见下面的 icon_rgba_from_asset64），读不到就按下面的顺序兜底（每一步都打点）。
// ★ 本批（真图标）：桌面图标 kind 0..2 <-> 外置图标包里的应用 kind
static const int kIcon64AppKind[3] = { ICON64_A_MYPC, ICON64_A_RECYCLE, ICON64_A_TERMINAL };
// 卷里那三份 raw 位图的路径（与 tools/assets_pack_win.py 的 ASSETS 表一一对应）——
// 顺序与 kind 一致（0 = 我的电脑 / 1 = 回收站 / 2 = 终端）。
static const char* const kIcon64AssetPath[3] = {
    ICON64_ASSET_MYPC, ICON64_ASSET_RECYC, ICON64_ASSET_TERM
};
// 程序化兜底（包与卷里那两份都没有时）用的 1 个字：中文名字与英文名字各一套
static const char* const kIcon64GlyphZh[3] = { "我", "回", "终" };
static const char* const kIcon64GlyphEn[3] = { "M", "R", "T" };
static uint8_t     g_icon_fb_logged[3];
static bool        g_start_fb_logged = false;
// （icon_name 已随桌面图标绘制一起搬到 desktopops64.cpp：item_name()）

// ==================== 桌面图标预缩放缓存（preload64 预热用） ====================
// 背景：draw_icons()/draw_taskbar() 原来**每帧**对 128x128 源图做最近邻缩放（桌面图标 3 张 +
//   开始图标 1 张）；preload64 在进桌面之前把缩小后的位图算好放进缓存，绘制时只做 alpha 混合。
// 缓存与 blit_rgba 的采样公式完全一致（sx = i*sw/dw，sy = j*sh/dh），所以**像素结果逐点相同**，
//   只是把"缩放"从每帧挪到启动期一次（32 位 preload.cpp 的 gui_preload_icons 同一思路）。
static uint8_t g_icon48_cache[3][ICON_W * ICON_W * 4];
static uint8_t g_icon48_ok[3];
static uint8_t g_start24_cache[START_ICON_DISP * START_ICON_DISP * 4];
static bool    g_start24_ok = false;

// 最近邻预缩放（RGBA 原样拷贝 alpha；公式与 blit_rgba 相同）
static void scale_rgba64(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh) {
    for (int j = 0; j < dh; j++) {
        const int sy = j * sh / dh;
        for (int i = 0; i < dw; i++) {
            const int sx = i * sw / dw;
            const uint8_t* p = src + (((size_t)sy * (size_t)sw) + (size_t)sx) * 4;
            uint8_t* q = dst + (((size_t)j * (size_t)dw) + (size_t)i) * 4;
            q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = p[3];
        }
    }
}

// 预缩放后的位图直接混合上屏（步长 = dw，不再缩放；混合公式与 blit_rgba 相同）
static void blit_rgba_scaled(int x, int y, int dw, int dh, const uint8_t* src) {
    for (int j = 0; j < dh; j++) {
        for (int i = 0; i < dw; i++) {
            const uint8_t* p = src + (((size_t)j * (size_t)dw) + (size_t)i) * 4;
            int a = p[3];
            if (a == 0) continue;
            const int px = x + i, py = y + j;
            // 边界用 fb_width/fb_height（= 渲染缓冲的真实尺寸；gui64_run 里 g_screen_* 就等于它们）。
            // 为什么不用 g_screen_*：preload64 在 gui64_run **之前**跑，那时 g_screen_w=0，
            // 用它会一像素都不画，预热前后的测量就都不成立。
            if (px < 0 || py < 0 || px >= fb_width() || py >= fb_height()) continue;
            uint32_t out;
            if (a >= 252) {
                out = 0xFF000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            } else {
                const uint32_t bg = fb_get_pixel(px, py);
                const uint32_t r = ((uint32_t)p[0] * (uint32_t)a + ((bg >> 16) & 0xFF) * (uint32_t)(255 - a)) / 255;
                const uint32_t g = ((uint32_t)p[1] * (uint32_t)a + ((bg >> 8) & 0xFF) * (uint32_t)(255 - a)) / 255;
                const uint32_t b = ((uint32_t)p[2] * (uint32_t)a + (bg & 0xFF) * (uint32_t)(255 - a)) / 255;
                out = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
            fb_putpixel(px, py, out);
        }
    }
}
// ==================== ★ 本批（资源外置）：从卷里取 raw 位图 ====================
// 读 /etc/icon_mypc.bin 等（128x128 RGBA = 65,536 B）并按老采样公式缩到 ICON_W 缓存里。
// 返回 0 = 成功（缓存可用）；-1 = 卷里没有/大小不符/读了失败（img64_load_asset64 已打点）。
static int icon_rgba_from_asset64(int kind, uint8_t* dst) {
    const int want = ICON_SRC_W * ICON_SRC_W * 4;
    uint8_t* raw = nullptr;
    const int got = img64_load_asset64(kIcon64AssetPath[kind], (uint32_t)want, &raw);
    if (got != want || !raw) {
        if (raw) kfree_64(raw);
        return -1;
    }
    scale_rgba64(raw, ICON_SRC_W, ICON_SRC_W, dst, ICON_W, ICON_W);
    kfree_64(raw);
    return 0;
}

// 开始按钮的兜底源：① 卷里 /etc/icon_start.bin（64x64 RGBA，构建期搬进去的那份）；② 内核里仅剩的
// 24x24 mip（2,304 B，build64.sh 生成）。*side 回填源图边长（调用方按它缩放，不写死尺寸）。
static const uint8_t* start_icon_src64(int* side) {
    static uint8_t* asset = nullptr;
    static int state = 0;                       // 0 = 未试；1 = 卷里有；-1 = 没有
    if (state == 0) {
        state = -1;
        const int want = START_ICON_SRC * START_ICON_SRC * 4;
        if (img64_load_asset64(START64_ASSET_PATH, (uint32_t)want, &asset) == want && asset) state = 1;
        else asset = nullptr;
    }
    if (state > 0) { if (side) *side = START_ICON_SRC; return asset; }
    // 内置 mip：长度当场对一遍（构建期生成的字节数钉死 24*24*4），不对就如实不打图（界面照旧不空：
    // Dock 会画渐变底、桌面画渐变底板 + 下面 icon_draw_prog64 的字）
    const int mip_bytes = (int)(_binary_icon_start_mini_bin_end - _binary_icon_start_mini_bin_start);
    if (mip_bytes != START_ICON_MIP_SIDE * START_ICON_MIP_SIDE * 4) {
        if (!g_start_fb_logged) {
            g_start_fb_logged = true;
            dbg64_str("[GUI64] start icon fallback bytes=");
            dbg64_dec((uint64_t)mip_bytes);
            dbg64_str(" expected=");
            dbg64_dec((uint64_t)(START_ICON_MIP_SIDE * START_ICON_MIP_SIDE * 4));
            dbg64_str(" draw=skip (programmatic plate kept)");
            dbg64_nl();
        }
        return nullptr;
    }
    if (side) *side = START_ICON_MIP_SIDE;
    return _binary_icon_start_mini_bin_start;
}

// 桌面图标（kind 0..2）的**程序化兜底**：包和卷里那两份都取不到时画 1 个字（TTF，白字）。
// 底板是 desktopops64 画的主题渐变圆角方块，所以这里只补字形 —— "绝不因为缺文件把界面画空"。
static void icon_draw_prog64(int x, int y, int size, int kind) {
    const char* s = g_lang_zh ? kIcon64GlyphZh[kind] : kIcon64GlyphEn[kind];
    font_select(2);                              // 与界面其它文字同一条字体查询链
    const int tw = font_text_width(s);
    const int lh = font_line_height();
    font_draw_text(x + (size - tw) / 2, y + (size - lh) / 2, s, rgb(255, 255, 255));
    if (!g_icon_fb_logged[kind]) {
        g_icon_fb_logged[kind] = 1;
        // ★ v0.10.9：这一行原先用 4 次 dbg64_* 直接拼，没进行锁 —— 心跳
        //   `[TASK64] kheart` 会插到中间，串口上出现"一行两个 TAG"（实测被
        //   tests/sh64_test.py 的行原子性自检抓到）。改用 line_begin/line_end。
        dbg64_line_begin64();
        dbg64_str("[GUI64] icon fallback kind=");
        dbg64_dec((uint64_t)kind);
        dbg64_str(" reason=no-asset (programmatic glyph kept)");
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 预缩放：3 个桌面图标（128x128 -> ICON_W）与开始图标（64x64 -> START_ICON_DISP）。
// 每个图标的取用顺序（与 icons64 的"包优先"一致，逐级兜底、逐级打点）：
//   ① 外置图标包 icons64（卷 /etc/iconpack.bin；打点 [ICON64] load … src=vfs）；
//   ② 系统卷里的 raw 位图 /etc/icon_*.bin（本轮从内核搬出去的那三份；打点 [IMG64] asset … src=vfs）；
//   ③ 都没有 -> 不建缓存，绘制点走程序化兜底 icon_draw_prog64（打点 [GUI64] icon fallback …）。
// 返回建好的缓存位图数（4 = 全部成功；资源缺失时如实返回较小的数）。
int gui64_preload_icons64() {
    int n = 0;
    for (int k = 0; k < 3; k++) {
        const int ak = kIcon64AppKind[k];
        if (ak > 0 && icons64_export_rgba64(ak, ICON_W, g_icon48_cache[k], ICON_W, ICON_W,
                                            icons64_app_color64(ak)) == 0) {
            g_icon48_ok[k] = 1;
            n++;
            continue;
        }
        if (icon_rgba_from_asset64(k, g_icon48_cache[k]) == 0) {   // ★ 卷里的 raw 位图（外置资源）
            g_icon48_ok[k] = 1;
            n++;
            continue;
        }
        // 两级都没有：留空缓存，交给 icon_draw_prog64（不在这条路上打点：绘制点会打一次）
    }
    int side = 0;
    const uint8_t* s = start_icon_src64(&side);
    if (s && side > 0) {
        scale_rgba64(s, side, side, g_start24_cache, START_ICON_DISP, START_ICON_DISP);
        g_start24_ok = true;
        n++;
    }
    return n;
}

int gui64_icon_cache_count64() {
    int n = 0;
    for (int k = 0; k < 3; k++) if (g_icon48_ok[k]) n++;
    if (g_start24_ok) n++;
    return n;
}

// 画桌面图标（kind 0..2）：有缓存只做混合；没有缓存（包与卷里都没有）走程序化兜底（1 个字）。
void gui64_draw_icon_kind64(int x, int y, int kind) {
    if (x < 0 || y < 0 || kind < 0 || kind > 2) return;
    if (g_icon48_ok[kind]) { blit_rgba_scaled(x, y, ICON_W, ICON_W, g_icon48_cache[kind]); return; }
    icon_draw_prog64(x, y, ICON_W, kind);
}

// 开始按钮图标的**老接口**（24x24 显示；Dock 走另一条路径）：有 24x24 缓存就混合；没有就现取现缩
// （卷里 /etc/icon_start.bin 优先，其次内核里仅剩的 24x24 mip）。两者都没有时如实打点并不画 ——
// 调用点（Dock/桌面）自己会画渐变底板，界面不会空。
void gui64_draw_start_icon64(int x, int y) {
    if (x < 0 || y < 0) return;
    if (g_start24_ok) { blit_rgba_scaled(x, y, START_ICON_DISP, START_ICON_DISP, g_start24_cache); return; }
    int side = 0;
    const uint8_t* s = start_icon_src64(&side);
    if (!s || side <= 0) return;
    static uint8_t scratch[START_ICON_DISP * START_ICON_DISP * 4];
    scale_rgba64(s, side, side, scratch, START_ICON_DISP, START_ICON_DISP);
    blit_rgba_scaled(x, y, START_ICON_DISP, START_ICON_DISP, scratch);
}

// 选择框与图标格（图标 + 名字标签）是否相交（移植 32 位的 icon_intersects_sel）
// （icon_hits_sel 已搬到 desktopops64.cpp：desktopops64_rect_hit64）
static void mirror_rect_h(int x, int y, int w, int h) {
    if (w <= 1) return;
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w / 2; i++) {
            const int xa = x + i, xb = x + w - 1 - i;
            const uint32_t a = fb_get_pixel(xa, y + j);
            const uint32_t b = fb_get_pixel(xb, y + j);
            fb_putpixel(xa, y + j, b);
            fb_putpixel(xb, y + j, a);
        }
    }
}
static void text_ttf(int x, int y, const char* s, uint32_t fg) {
    font_select(2);                 // simhei 子集：ASCII + 常用汉字，混排不出豆腐块
    font_draw_text(x, y, s, fg);
    if (g_text_mirror) {            // ui.text_mirror（config64 -> store64 持久化）
        const int w = font_text_width(s);
        const int h = font_line_height();
        if (w > 1 && h > 0) mirror_rect_h(x, y, w, h);
    }
}
static int text_w(const char* s) { font_select(2); return font_text_width(s); }

// 小工具：字符串比较/复制（内核里没有 libc）
static bool str_eq64(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void str_copy64(char* dst, const char* src, int cap) {
    int i = 0;
    for (; src[i] && i < cap - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}
static char g_clock_log[40] = {0};   // 上一次打点的时钟文本（变化时才打，避免每秒刷屏以外的噪声）

// ==================== 关机 / 重启画面 ====================
// 黑底 + 居中 logo + 一行提示 + 进度条动画，停留约 1 秒，再走复位/断电链。
// 每帧只提交进度条那条小矩形（不整屏拷贝），用 ticks64() 计时。
static void power_anim_screen(const char* txt, const char* log_tag) {
    dbg64_str(log_tag);
    dbg64_nl();
    const int pw = 360, ph = 12;
    const int px = (g_screen_w - pw) / 2;
    const int py = (g_screen_h - LOGO_H) / 2 - 20 + LOGO_H + 56;
    fb_clear(rgb(0, 0, 0));
    // ★ 本批（资源外置）：logo 不再内嵌 —— 用与开机画面同一个取用点（卷里 /etc/logo.bin，读不到走
    //   内置 kaisi 图标兜底），这样"开机/关机看到的是同一张图"这条性质保持不变。
    int rx = 0, ry = 0, rw = 0, rh = 0;
    boot_logo_draw64(255, &rx, &ry, &rw, &rh);
    const int tw = text_w(txt);
    text_ttf((g_screen_w - tw) / 2, (g_screen_h - LOGO_H) / 2 - 20 + LOGO_H + 22, txt, rgb(240, 240, 240));
    fb_draw_rect(px - 1, py - 1, pw + 2, ph + 2, rgb(120, 120, 120));
    fb_flip();
    const uint32_t t0 = ticks64();
    uint32_t next = t0;
    int frames = 0;
    while ((int32_t)(ticks64() - t0) < (int32_t)PIT_HZ_64 && frames < 240) {   // ~1s
        const uint32_t now = ticks64();
        if ((int32_t)(now - next) >= 0) {
            next += PIT_HZ_64 / 60;
            int pct = frames * 100 / 60;
            if (pct > 100) pct = 100;
            const int fill = pw * pct / 100;
            fb_fill_rect(px, py, pw, ph, rgb(32, 32, 32));
            if (fill > 0) fb_fill_rect(px, py, fill, ph, rgb(0, 120, 215));
            fb_flip_region(px - 1, py - 1, pw + 2, ph + 2);
            frames++;
        }
        __asm__ volatile("pause");
    }
    dbg64_str("[UI] power anim frames=");
    dbg64_dec((uint64_t)frames);
    dbg64_nl();
}

// ==================== Windows 11 风格 Dock（本批：替换老任务栏）====================
// 几何（需求原文）：居中靠下、离屏幕底边 16px、高 60 → dock_y = 屏高 − 76；圆角 24、图标 44–48（取 46）、
//   图标间距 10–12（取 11）；最左固定开始按钮（图标 = logo/kaisi.png）；运行中应用底部小圆点；
//   最小化后图标下方"小横杠"（宽≈图标 40%、跟随主题强调色、**纯视觉不可点击**）。
// 动效：悬停放大 1.20 且邻位 1.04 轻微让位；点击上下回弹（弹簧曲线 THEME64_MS_DOCK=260ms）；
//   减少动画开关打开时全部 0ms/1 帧到位（theme64_dur64）。
// 打点：[DOCK64] geom/items/hover/press/bounce/minbar/clock（都有行数上限，防刷屏）。
// 前置声明：老开始菜单开关（dock_press64 的开始按钮要开它；定义在下面菜单一节）
// ★ 缺陷 1：老开始菜单（menu_toggle/draw_menu/menu_activate/g_menu_open）**整体删除**——
//   Win 键与 Dock 开始按钮现在都只操作 startmenu64 的新开始菜单（见 handle_keyboard / dock_press64）。

// ==================== ★ v0.8.0：Dock = **运行时动态列表** ====================
// 需求要点（原文）：固定图标在左、运行图标在右；固定列表**持久化**（首次的默认固定项也写进持久化，
//   渲染逻辑里不再硬编码）；窗口**创建/关闭向 Dock 发事件**，每窗口一个运行图标（不合并）；
//   宽度 = max(默认正常宽度, 内容宽度)；右键 Dock 图标 / 开始菜单应用图标 → 上下文菜单。
// 列表元素对应需求里的 TaskbarItem：app_id / window_id / title / icon / kind / is_running。
#define DOCK_MAX          32         // 运行时列表上限（开始按钮 + 固定 + 运行）
#define DOCK_RUN_MAX      16         // 运行项上限（不合并窗口：每窗口一项）
#define DOCK_DEFAULT_N    9          // 默认正常宽度对应的项数（开始 + 8 个默认固定；**只用于宽度下限**）
#define DOCK_PINS_PATH64  "/etc/dock.conf"
enum { DOCK_KIND_START = 0, DOCK_KIND_PIN = 1, DOCK_KIND_RUN = 2 };

struct DockItem64 {
    int  kind;        // DOCK_KIND_*
    int  app_id;
    int  win_id;      // RUN：窗口槽（= window_id）；其他 -1
    int  icon_kind;   // 图标包 kind（>=0；-1 = 无）
    int  icon64;      // ICON64_A_*（icons64_draw_kind64 的 kind）
    char title[64];   // 显示名（RUN 用窗口标题；PIN/START 用注册表名）★ v0.11.4：32 -> 64 B（中文标题）
};

static DockItem64 g_dock[DOCK_MAX];
static int  g_dock_n = 0;
// 固定列表（顺序 = 显示顺序；持久化到 /etc/dock.conf）与运行列表（按添加顺序；不持久化）
static int  g_pins[DOCK_MAX];   static int g_pins_n = 0;
static bool g_pins_loaded = false;
struct DockRun64 { int win_id; int app_id; int icon_kind; char title[64]; };   // ★ v0.11.4：带图标 kind
static DockRun64 g_runs[DOCK_RUN_MAX]; static int g_runs_n = 0;

static int  g_dock_x = 0, g_dock_y = 0, g_dock_w = 0, g_dock_h = DOCK_H;
static int  g_dock_icon = THEME64_DOCK_ICON, g_dock_gap = THEME64_DOCK_GAP;
static int  g_dock_pressed = -1;            // 当前按下的项（-1 = 无）
static int  g_dock_hover = -1;              // 悬停项
static int  g_dock_scale[DOCK_MAX];         // 当前缩放（256 = 100%）
static int  g_dock_shift[DOCK_MAX];         // 当前横向让位（px）
static int  g_dock_clock_x = 0, g_dock_clock_w = CLOCK_W;
static bool g_dock_geom_logged = false;
// ★ v0.8.0：列表变化（开/关窗口、固定/取消固定）后要**重新打** geom + item 行（验收靠它定位），但有上限防刷屏
static int  g_dock_geom_dumps  = 0;
#define DOCK_GEOM_DUMPS_MAX 48
static int  g_dock_log_budget = 220;         // [DOCK64] press/bounce/minbar 行上限（防刷屏）
static int  g_dock_bounce_total = 0;
// 点击回弹动画状态
static int      g_dock_bounce_idx = -1;
static uint32_t g_dock_bounce_t0 = 0;
static int      g_dock_bounce_dur = 0;
static int      g_dock_bounce_frame = 0;
static int      g_dock_bounce_dy = 0;
// ★ 本批：整段动画里 |dy| 的**峰值**（每个 tick 跟踪；与测试采样帧率无关 —— 验收判据用它，
//   避免"帧数/采样点绑机器性能"）。按下时清零，done 行里打出来。
static int      g_dock_bounce_peak = 0;
// Dock 开始按钮图标（46x46 RGBA），四条来源（按优先级；哪一条生效由 [DOCK64] start icon src= 如实写出）：
//   ① VimtuFS2 的 /logo/kaisi.png、② /kaisi.png（二者都是**真图**；启动期由内核把内嵌 PNG 幂等装进卷）
//   ③ 系统卷里的 /etc/icon_start.bin（64x64 RGBA，本轮从内核搬出去的那份外置资源）
//   ④ 内核内嵌的 icon_start_mini.bin（24x24 mip = 2,304 B）—— 裸 system.img（无卷）时的**内置兜底**
// 为什么保留第 ④ 条：tests/gui_modern64_test.py 的裸盘断言要求"无卷时如实用内置兜底图"
//   （src=builtin:icon_start.bin + 该区域彩色像素足够），它同时也是"绝不把界面画空"的最后一道。
static uint8_t g_dock_start_rgba[DOCK_START_DISP * DOCK_START_DISP * 4];
static bool    g_dock_start_ok = false;
static const char* g_dock_start_src = "builtin:icon_start.bin";
static int     g_dock_start_srcside = START_ICON_MIP_SIDE;   // 生效来源的源图边长（打点用）

static void dock_log_start64() {
    dbg64_line_begin64();
    dbg64_str("[DOCK64] start icon src=");
    dbg64_str(g_dock_start_src);
    dbg64_str(" size=");
    dbg64_dec((uint64_t)DOCK_START_DISP);
    dbg64_str(" ok=");
    dbg64_dec((uint64_t)(g_dock_start_ok ? 1 : 0));
    dbg64_str(" srcside=");                 // 源图边长（158 = 盘上真图 PNG；64 = 卷里 raw；24 = 内置 mip）
    dbg64_dec((uint64_t)g_dock_start_srcside);
    dbg64_str(" mip=");
    dbg64_dec((uint64_t)(g_dock_start_srcside == START_ICON_MIP_SIDE ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
}

// 把 Img64（0xAARRGGBB）转成 RGBA 字节流（blit_rgba_scaled 的格式）
static void dock_rgba_from_img64(const Img64* im, uint8_t* dst, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        const int sy = (int)((int64_t)y * im->h / dh);
        for (int x = 0; x < dw; x++) {
            const int sx = (int)((int64_t)x * im->w / dw);
            const uint32_t c = im->px[(uint64_t)sy * im->w + sx];
            uint8_t* q = dst + (((size_t)y * dw) + x) * 4;
            q[0] = (uint8_t)((c >> 16) & 0xFF);
            q[1] = (uint8_t)((c >> 8) & 0xFF);
            q[2] = (uint8_t)(c & 0xFF);
            q[3] = (uint8_t)((c >> 24) & 0xFF);
        }
    }
}

static void dock_start_icon_init64() {
    // ★ 先把内嵌的**真 PNG 字节**幂等装进系统卷（照 /hello.vap 的既有做法），再按"VimtuFS2 优先"加载：
    //   这样任何带 VimtuFS2 系统卷的盘（安装器装出来的盘、测试夹具盘）上，开始按钮用的都是
    //   logo/kaisi.png 这个真文件的像素；裸 system.img（没有卷）时 install 如实 skip、走内置兜底。
    {
        const uint32_t plen = (uint32_t)(_binary_kaisi_png_end - _binary_kaisi_png_start);
        (void)img64_install_blob64("/logo/kaisi.png", _binary_kaisi_png_start, plen, "logo/kaisi.png");
        (void)img64_install_blob64("/kaisi.png", _binary_kaisi_png_start, plen, "logo/kaisi.png");
    }
    // 1) 优先 VimtuFS2（需求：图标/壁纸/头像优先从 VimtuFS2 读）
    const char* cand[2] = { "/logo/kaisi.png", "/kaisi.png" };
    // 打点的 src 用 `vfs:` 前缀（明确这是从 VimtuFS2 卷里读到的真图）；加载仍用裸路径。
    const char* cand_src[2] = { "vfs:/logo/kaisi.png", "vfs:/kaisi.png" };
    for (int i = 0; i < 2; i++) {
        Img64 im{};
        if (img64_load_vfs64(cand[i], &im) == 0) {
            const int src_side = im.h;   // 真图的源边长（158）：打点里如实写出，别留着初始的 mip 值
            dock_rgba_from_img64(&im, g_dock_start_rgba, DOCK_START_DISP, DOCK_START_DISP);
            img64_free64(&im);           // 注意：free 会把 w/h 归零，所以边长先取出来
            g_dock_start_ok = true;
            g_dock_start_src = cand_src[i];  // 打点里写实际路径（验收要求 src=vfs:/logo/kaisi.png）
            g_dock_start_srcside = src_side;
            dock_log_start64();
            return;
        }
    }
    // 2) 兜底一：系统卷里的 /etc/icon_start.bin（64x64 RGBA，本轮搬出去的那份外置资源）
    {
        const int want = START_ICON_SRC * START_ICON_SRC * 4;
        uint8_t* raw = nullptr;
        if (img64_load_asset64(START64_ASSET_PATH, (uint32_t)want, &raw) == want && raw) {
            scale_rgba64(raw, START_ICON_SRC, START_ICON_SRC,
                         g_dock_start_rgba, DOCK_START_DISP, DOCK_START_DISP);
            kfree_64(raw);
            g_dock_start_ok = true;
            g_dock_start_src = "vfs:" START64_ASSET_PATH;
            g_dock_start_srcside = START_ICON_SRC;
            dock_log_start64();
            return;
        }
        if (raw) kfree_64(raw);
    }
    // 3) 兜底二（**内置**）：icon_start_mini.bin = 24x24 mip（build64.sh 从 64x64 原图子采样生成）
    {
        int mip_side = 0;
        const uint8_t* mip = start_icon_src64(&mip_side);
        if (mip && mip_side == START_ICON_MIP_SIDE) {
            scale_rgba64(mip, mip_side, mip_side, g_dock_start_rgba, DOCK_START_DISP, DOCK_START_DISP);
            g_dock_start_ok = true;
            g_dock_start_src = "builtin:icon_start.bin";
            g_dock_start_srcside = mip_side;
        }
    }
    dock_log_start64();
}

// ==================== ★ v0.8.0：Dock 列表数据层（元信息 / 持久化 / 构建）====================
// 应用名与图标**全部来自注册表**（/etc/apps.json，app64_reg_*）：Dock 渲染里不写死任何应用名，
//   新增应用只要在注册表里就能被固定。取不到就如实落回"app"+无图标（界面不空、不假造）。
static int dock_reg_index64(int app_id) {
    if (app_id == APP_ID_NONE) return -1;
    const int n = app64_registry_count64();
    for (int i = 0; i < n; i++) if (app64_reg_id64(i) == app_id) return i;
    return -1;
}
static void dock_app_title64(int app_id, char* out, int cap) {
    if (cap <= 0) return;
    out[0] = 0;
    const int r = dock_reg_index64(app_id);
    const char* s = nullptr;
    if (r >= 0) s = g_lang_zh ? app64_reg_name64(r) : app64_reg_en64(r);
    if (!s || !s[0]) s = (r >= 0) ? app64_reg_name64(r) : "app";
    if (!s) s = "app";
    int n = 0;
    for (; s[n] && n < cap - 1; n++) out[n] = s[n];
    out[n] = 0;
}
// 返回 icons64 kind（>=0；-1 = 无）；*out_kind = 老的内置 128x128 位图下标（0..2；-1 = 无）
static int dock_app_icon_of64(int app_id, int* out_kind) {
    if (out_kind) *out_kind = -1;
    const int r = dock_reg_index64(app_id);
    if (r < 0) return -1;
    const int k = icons64_kind_by_name64(app64_reg_icon64(r));
    if (out_kind) {
        if (k == ICON64_A_MYPC) *out_kind = 0;
        else if (k == ICON64_A_RECYCLE) *out_kind = 1;
        else if (k == ICON64_A_TERMINAL) *out_kind = 2;
    }
    return k;
}
// 默认固定项（**只在首次初始化时**写进持久化文件，之后一律以文件为准）
static const int kDockDefaultPins64[] = {
    APP_ID_MYPC, APP_ID_RECYCLE, APP_ID_TERM, APP_ID_CALC,
    APP_ID_MINES, APP_ID_SETTINGS, APP_ID_TMGR, APP_ID_MONITOR
};

static void dock_pins_log64(const char* src) {
    dbg64_line_begin64();
    dbg64_str("[DOCK64] pins src=");
    dbg64_str(src);
    dbg64_str(" n=");
    dbg64_dec((uint64_t)g_pins_n);
    dbg64_str(" path=");
    dbg64_str(DOCK_PINS_PATH64);
    dbg64_str(" ids=");
    for (int i = 0; i < g_pins_n; i++) {
        if (i) dbg64_str(",");
        dbg64_dec((uint64_t)g_pins[i]);
    }
    dbg64_nl();
    dbg64_line_end64();
}
static void dock_pins_save64() {
    char buf[256];
    int n = 0;
    const char* head = "# VimtuOS dock pinned apps (order = left to right)";
    for (int i = 0; head[i] && n < (int)sizeof(buf) - 2; i++) buf[n++] = head[i];
    buf[n++] = '\n';
    for (int i = 0; i < g_pins_n; i++) {
        const char* k = "pinned=";
        for (int j = 0; k[j] && n < (int)sizeof(buf) - 8; j++) buf[n++] = k[j];
        int v = g_pins[i];
        char d[8];
        int dn = 0;
        if (v == 0) d[dn++] = '0';
        while (v > 0 && dn < 7) { d[dn++] = (char)('0' + v % 10); v /= 10; }
        while (dn > 0 && n < (int)sizeof(buf) - 2) buf[n++] = d[--dn];
        buf[n++] = '\n';
    }
    buf[n] = 0;
    // ★ v0.8.0：用 **系统卷 + root 身份** 写（`_on64`）。
    //   为何：登录后当前凭证是 uid=1000，而 /etc 属于 root 0755 → 普通写会 -EACCES，
    //   实测就是"取消固定后没写进盘、重启又变回 8 个"。
    const int sys = vfs64_system_slot64();
    const int w = (sys >= 0) ? vfs64_write_on64(sys, DOCK_PINS_PATH64, buf, n)
                             : vfs64_write64(DOCK_PINS_PATH64, buf, n);
    dbg64_line_begin64();
    dbg64_str("[DOCK64] pins save n=");
    dbg64_dec((uint64_t)g_pins_n);
    dbg64_str(" bytes=");
    dbg64_dec((uint64_t)n);
    dbg64_str(" ok=");
    dbg64_dec((uint64_t)(w == n ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
}
static bool dock_pins_load64() {
    g_pins_loaded = true;
    g_pins_n = 0;
    char buf[512];
    const int sys = vfs64_system_slot64();
    const int got = (sys >= 0) ? vfs64_read_on64(sys, DOCK_PINS_PATH64, buf, (int)sizeof(buf) - 1)
                               : vfs64_read64(DOCK_PINS_PATH64, buf, (int)sizeof(buf) - 1);
    if (got <= 0) {
        const int dn = (int)(sizeof(kDockDefaultPins64) / sizeof(kDockDefaultPins64[0]));
        for (int i = 0; i < dn && g_pins_n < DOCK_MAX; i++) g_pins[g_pins_n++] = kDockDefaultPins64[i];
        dock_pins_save64();
        dock_pins_log64("seed");
        return true;
    }
    buf[got] = 0;
    for (int i = 0; i < got; ) {
        while (i < got && (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ' || buf[i] == '\t')) i++;
        if (i >= got) break;
        if (buf[i] == '#') { while (i < got && buf[i] != '\n') i++; continue; }
        const bool is_pin = (i + 6 < got) && buf[i] == 'p' && buf[i + 1] == 'i' && buf[i + 2] == 'n' &&
                            buf[i + 3] == 'n' && buf[i + 4] == 'e' && buf[i + 5] == 'd' && buf[i + 6] == '=';
        if (is_pin) {
            i += 7;
            int v = 0, any = 0;
            while (i < got && buf[i] >= '0' && buf[i] <= '9') { v = v * 10 + (int)(buf[i] - '0'); i++; any = 1; }
            if (any && v > 0 && g_pins_n < DOCK_MAX) g_pins[g_pins_n++] = v;
            while (i < got && buf[i] != '\n') i++;
            continue;
        }
        while (i < got && buf[i] != '\n') i++;      // 无法识别的行：如实忽略（不猜）
    }
    dock_pins_log64("file");
    return true;
}
static int dock_pin_index64(int app_id) {
    for (int i = 0; i < g_pins_n; i++) if (g_pins[i] == app_id) return i;
    return -1;
}
static bool dock_is_pinned64(int app_id) { return dock_pin_index64(app_id) >= 0; }
static int  dock_run_index64(int win_id) {
    for (int i = 0; i < g_runs_n; i++) if (g_runs[i].win_id == win_id) return i;
    return -1;
}
// 列表构建：[0] = 开始，接着固定（持久化顺序），最后运行（添加顺序）
static void dock_list_build64() {
    int n = 0;
    DockItem64* it = &g_dock[n++];
    it->kind = DOCK_KIND_START; it->app_id = APP_ID_NONE; it->win_id = -1;
    it->icon_kind = -1; it->icon64 = -1; it->title[0] = 0;
    for (int i = 0; i < g_pins_n && n < DOCK_MAX; i++) {
        DockItem64* p = &g_dock[n++];
        p->kind = DOCK_KIND_PIN; p->app_id = g_pins[i]; p->win_id = -1;
        p->icon64 = dock_app_icon_of64(p->app_id, &p->icon_kind);
        dock_app_title64(p->app_id, p->title, (int)sizeof(p->title));
    }
    int merged = 0;
    for (int i = 0; i < g_runs_n && n < DOCK_MAX; i++) {
        // ★ v0.9.21（用户实测缺陷，必须修）：**固定项与运行状态合并**。
        //   原来这里无条件"每窗口一项"，于是点**已固定**的图标（如"设置"）启动后，
        //   Dock 在最右边又长出一个同应用的运行图标（固定 1 个 + 运行 1 个 = 重复）。
        //   现在：该应用已经固定在 Dock 上 -> **不再为它生成运行项**，运行状态归固定项自己：
        //   * 小横条：draw_dock 对 PIN 项走 dock_app_state64(app)（应用级，多窗口共用一根）；
        //   * 点击：dock_press64 的 PIN 分支已经按"恢复/置前/最小化"处理该应用的全部窗口；
        //   * 悬停窗口列表：winlist_collect64 的 PIN 分支列出该应用的所有窗口。
        //   于是 App ID 匹配就合并到左边那个固定图标上（用户要求原文）。
        if (dock_is_pinned64(g_runs[i].app_id)) { merged++; continue; }
        DockItem64* r = &g_dock[n++];
        r->kind = DOCK_KIND_RUN; r->app_id = g_runs[i].app_id; r->win_id = g_runs[i].win_id;
        // ★ v0.11.4：运行项自带图标 kind（外部窗口）优先；内核窗口仍按注册表查
        r->icon_kind = (g_runs[i].icon_kind > 0) ? g_runs[i].icon_kind : -1;
        r->icon64 = (r->icon_kind > 0) ? r->icon_kind : dock_app_icon_of64(r->app_id, &r->icon_kind);
        int k = 0;
        for (; g_runs[i].title[k] && k < (int)sizeof(r->title) - 1; k++) r->title[k] = g_runs[i].title[k];
        r->title[k] = 0;
        if (!r->title[0]) dock_app_title64(r->app_id, r->title, (int)sizeof(r->title));
    }
    g_dock_n = n;
    // 合并打点（验收用）：只在真的合并时出现，且有预算防刷屏
    if (merged > 0 && g_dock_log_budget > 0) {
        g_dock_log_budget--;
        dbg64_line_begin64();
        dbg64_str("[DOCK64] merge pinned_runs=");
        dbg64_dec((uint64_t)merged);
        dbg64_str(" items=");
        dbg64_dec((uint64_t)g_dock_n);
        dbg64_str(" dedup=1");
        dbg64_nl();
        dbg64_line_end64();
    }
}
static void dock_rebuild64();
static void dock_pin_set64(int app_id, int on) {
    if (app_id == APP_ID_NONE) return;
    const int at = dock_pin_index64(app_id);
    if (on && at < 0) {
        if (g_pins_n >= DOCK_MAX - 1) return;
        g_pins[g_pins_n++] = app_id;
    } else if (!on && at >= 0) {
        for (int i = at; i + 1 < g_pins_n; i++) g_pins[i] = g_pins[i + 1];   // 后面的固定项依次向左补位
        g_pins_n--;
    } else {
        return;                                        // 状态没变：不写盘、不打点
    }
    dock_pins_save64();                                // 固定/取消固定 **立即保存**
    dock_pins_log64(on ? "pin" : "unpin");
    dock_rebuild64();
}
// ★ v0.11.4：多一个 icon_kind —— 外部窗口（ring3）的应用身份由 32 号 set_app 给出，
//   Dock 运行项要画那个真图标（原来 app_id = APP_ID_NONE -> 默认图标）。
static void dock_run_add64(int win_id, int app_id, const char* title, int icon_kind) {
    if (dock_run_index64(win_id) >= 0) return;         // 幂等
    if (g_runs_n >= DOCK_RUN_MAX) {
        dbg64_line_begin64();
        dbg64_str("[DOCK64] run-add skipped (full) win=");
        dbg64_dec((uint64_t)win_id);
        dbg64_nl();
        dbg64_line_end64();
        return;
    }
    DockRun64* r = &g_runs[g_runs_n++];
    r->win_id = win_id; r->app_id = app_id; r->icon_kind = icon_kind;
    int k = 0;
    if (title) for (; title[k] && k < (int)sizeof(r->title) - 1; k++) r->title[k] = title[k];
    r->title[k] = 0;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] run-add win=");
    dbg64_dec((uint64_t)win_id);
    dbg64_str(" app=");
    dbg64_dec((uint64_t)app_id);
    dbg64_str(" running=");
    dbg64_dec((uint64_t)g_runs_n);
    dbg64_str(" title=");
    dbg64_str(r->title[0] ? r->title : "-");
    // ★ v0.9.21：行尾补 merged=<0|1> —— 1 = 该应用已固定，运行状态合并到固定图标（不新增图标）
    dbg64_str(" merged=");
    dbg64_dec((uint64_t)(dock_is_pinned64(app_id) ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
    dock_rebuild64();
}
static void dock_run_del64(int win_id) {
    const int at = dock_run_index64(win_id);
    if (at < 0) return;
    const int app = g_runs[at].app_id;
    for (int i = at; i + 1 < g_runs_n; i++) g_runs[i] = g_runs[i + 1];
    g_runs_n--;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] run-del win=");
    dbg64_dec((uint64_t)win_id);
    dbg64_str(" app=");
    dbg64_dec((uint64_t)app);
    dbg64_str(" running=");
    dbg64_dec((uint64_t)g_runs_n);
    dbg64_nl();
    dbg64_line_end64();
    dock_rebuild64();
}
// 窗口事件入口（gui64_create_window / gui64_destroy_window 调）
void dock64_on_window_create64(int win_id, int app_id, const char* title) { dock_run_add64(win_id, app_id, title, -1); }
// ★ v0.11.3：改某条运行项的标题（外部窗口的标题文字变了 —— 右键菜单/悬停列表要跟着变）
static void dock_run_title64(int win_id, const char* title) {
    const int at = dock_run_index64(win_id);
    if (at < 0 || !title) return;
    int k = 0;
    for (; title[k] && k < (int)sizeof(g_runs[at].title) - 1; k++) g_runs[at].title[k] = title[k];
    g_runs[at].title[k] = 0;
    dock_rebuild64();
}
void dock64_on_window_close64(int win_id) { dock_run_del64(win_id); }

// ==================== ★ v0.11.3：外部窗口（ring3 wl_surface 装饰窗口）====================
// 语义与数据见 kernel/dock64.h。要点：**状态不复制**——这里只存 {surf, title, minimized}，
//   几何/内容/命中仍以内核 wl64 的 surface 表为唯一真源；Dock 只是"看得见 + 点得到"。
int64_t wl64_surface_ctl64(uint64_t surf, uint64_t action) __attribute__((weak));
// ★ v0.11.3：与 kernel/wl64.h 的 WL64_CTL_* **逐值相同**（本文件不包含 wl64.h：
//   wl64.h 里那批常量是给 wl64.cpp 用的，gui64 只要动作号；数量少，抄值不改语义）。
static const uint64_t GUI_CTL_CLOSE64    = 1;
static const uint64_t GUI_CTL_MIN2DOCK64 = 4;
static const uint64_t GUI_CTL_RESTORE64  = 5;
int     wl64_active_surface64() __attribute__((weak));

#define DOCK_EXT_MAX 12   /* ★ v0.14.2 第十八批：8 -> 12，与 WL64_MAX_SURFACES64 对齐（Dock 运行项） */
// ★ v0.11.4：title 40 -> 64 B（中文标题），并记下应用图标 kind（外部窗口的真图标）
struct DockExt64 { int used; int surf; int icon_kind; char title[64]; int minimized; };
static DockExt64 g_extw[DOCK_EXT_MAX];
static int dock_ext_index64(int surf) {
    for (int i = 0; i < DOCK_EXT_MAX; i++)
        if (g_extw[i].used && g_extw[i].surf == surf) return i;
    return -1;
}
int dock64_ext_add64(int surf, const char* title, int icon_kind) {
    if (surf <= 0) return -2;
    if (dock_ext_index64(surf) >= 0) return 1;
    for (int i = 0; i < DOCK_EXT_MAX; i++) {
        if (g_extw[i].used) continue;
        g_extw[i].used = 1;
        g_extw[i].surf = surf;
        g_extw[i].minimized = 0;
        g_extw[i].icon_kind = icon_kind;
        int k = 0;
        if (title) for (; title[k] && k < (int)sizeof(g_extw[i].title) - 1; k++) g_extw[i].title[k] = title[k];
        g_extw[i].title[k] = 0;
        dock_run_add64(DOCK_EXT_WIN_BASE + surf, APP_ID_NONE, g_extw[i].title, icon_kind);
        dbg64_line_begin64();
        dbg64_str("[DOCK64] ext-add surf="); dbg64_dec((uint64_t)surf);
        dbg64_str(" win=");                  dbg64_dec((uint64_t)(DOCK_EXT_WIN_BASE + surf));
        dbg64_str(" title=");                dbg64_str(g_extw[i].title[0] ? g_extw[i].title : "-");
        dbg64_str(" icon=");                 dbg64_dec((uint64_t)icon_kind);
        dbg64_nl();
        dbg64_line_end64();
        gui64_invalidate();
        return 0;
    }
    return -1;                       // 表满：如实失败（wl64 只打日志，不影响窗口本身）
}
void dock64_ext_del64(int surf) {
    const int at = dock_ext_index64(surf);
    if (at < 0) return;
    g_extw[at].used = 0;
    dock_run_del64(DOCK_EXT_WIN_BASE + surf);
    dbg64_line_begin64();
    dbg64_str("[DOCK64] ext-del surf="); dbg64_dec((uint64_t)surf);
    dbg64_str(" running=");              dbg64_dec((uint64_t)dock64_run_count64());
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}
void dock64_ext_state64(int surf, int minimized) {
    const int at = dock_ext_index64(surf);
    if (at < 0) return;
    g_extw[at].minimized = minimized ? 1 : 0;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] ext-state surf="); dbg64_dec((uint64_t)surf);
    dbg64_str(" minimized=");              dbg64_dec((uint64_t)(minimized ? 1 : 0));
    dbg64_nl();
    dbg64_line_end64();
    gui64_invalidate();
}
void dock64_ext_title64(int surf, const char* title) {
    const int at = dock_ext_index64(surf);
    if (at < 0 || !title) return;
    int k = 0;
    for (; title[k] && k < (int)sizeof(g_extw[at].title) - 1; k++) g_extw[at].title[k] = title[k];
    g_extw[at].title[k] = 0;
    dock_run_title64(DOCK_EXT_WIN_BASE + surf, g_extw[at].title);   // 运行项标题跟着改（右键菜单/悬停用）
    gui64_invalidate();
}
// ★ v0.11.4：外部窗口拿到应用身份后，Dock 运行项的图标跟着换成真图标（32 号 set_app 调）
void dock64_ext_icon64(int surf, int icon_kind) {
    const int at = dock_ext_index64(surf);
    if (at < 0) return;
    if (g_extw[at].icon_kind == icon_kind) return;      // 幂等：没变就什么都不做（不刷打点）
    g_extw[at].icon_kind = icon_kind;
    const int ri = dock_run_index64(DOCK_EXT_WIN_BASE + surf);
    if (ri >= 0) g_runs[ri].icon_kind = icon_kind;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] ext-icon surf="); dbg64_dec((uint64_t)surf);
    dbg64_str(" kind=");                  dbg64_dec((uint64_t)icon_kind);
    dbg64_str(" name=");                  dbg64_str(icon_kind ? icons64_kind_name64(icon_kind) : "-");
    dbg64_nl();
    dbg64_line_end64();
    dock_rebuild64();
}

// 第 i 项的**基准**左边界（不含悬停让位）
static int dock_item_x64(int i) {
    return g_dock_x + THEME64_DOCK_PAD + i * (g_dock_icon + g_dock_gap);
}
// 第 i 项的当前绘制左边界（含让位；回弹只作用于 y，所以 x 与基准一致）
static int dock_item_draw_x64(int i) { return dock_item_x64(i) + g_dock_shift[i]; }

// Dock 几何：全部由 Token + config64（dock.size/icon/gap/len）算出
static void dock_geom_init64() {
    g_dock_h = DOCK_H;
    g_dock_icon = cfg64_dock_icon64();
    g_dock_gap = cfg64_dock_gap64();
    // ★ v0.8.0：固定列表来自**持久化**（首次 seed 默认项并写盘）；运行项来自窗口事件
    if (!g_pins_loaded) dock_pins_load64();
    dock_list_build64();
    // 宽度规则（需求原文）：默认正常宽度是**下限**；内容更宽才变宽，图标变少最窄只回到默认宽度
    const int len_cfg = cfg64_dock_len64();
    //   默认正常宽度 = 设置里显式给的 dock.len（>0），否则按**默认固定项数**算出来（不读运行时项数）
    const int def_w = (len_cfg > 0) ? len_cfg
                                  : (g_dock_icon * DOCK_DEFAULT_N + g_dock_gap * (DOCK_DEFAULT_N - 1) + THEME64_DOCK_PAD * 2);
    const int n = (g_dock_n > 0) ? g_dock_n : 1;
    const int content_w = g_dock_icon * n + g_dock_gap * (n - 1) + THEME64_DOCK_PAD * 2;
    g_dock_w = (content_w > def_w) ? content_w : def_w;
    if (g_dock_w > g_screen_w - 32) g_dock_w = g_screen_w - 32;
    g_dock_x = (g_screen_w - g_dock_w) / 2;                       // 水平居中
    g_dock_y = g_screen_h - DOCK_MARGIN - g_dock_h;               // 离屏幕底边 16px
    g_dock_clock_w = CLOCK_W;
    g_dock_clock_x = g_screen_w - DOCK_MARGIN - g_dock_clock_w;
    for (int i = 0; i < DOCK_MAX; i++) { g_dock_scale[i] = 256; g_dock_shift[i] = 0; }
    if (g_dock_geom_dumps >= DOCK_GEOM_DUMPS_MAX) return;   // ★ v0.8.0：每次列表变化都重打（有上限）
    g_dock_geom_dumps++;
    g_dock_geom_logged = true;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] geom x=");
    dbg64_dec((uint64_t)g_dock_x);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)g_dock_y);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)g_dock_w);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)g_dock_h);
    dbg64_str(" r=");
    dbg64_dec((uint64_t)THEME64_R_DOCK);
    dbg64_str(" icon=");
    dbg64_dec((uint64_t)g_dock_icon);
    dbg64_str(" gap=");
    dbg64_dec((uint64_t)g_dock_gap);
    dbg64_str(" items=");
    dbg64_dec((uint64_t)g_dock_n);
    dbg64_str(" margin=");
    dbg64_dec((uint64_t)DOCK_MARGIN);
    dbg64_str(" center=1 screen=");
    dbg64_dec((uint64_t)g_screen_w);
    dbg64_str("x");
    dbg64_dec((uint64_t)g_screen_h);
    dbg64_nl();
    dbg64_line_end64();
    for (int i = 0; i < g_dock_n; i++) {
        dbg64_line_begin64();
        dbg64_str("[DOCK64] item idx=");
        dbg64_dec((uint64_t)i);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)g_dock[i].app_id);
        dbg64_str(" name=");
        dbg64_str(g_dock[i].kind == DOCK_KIND_START ? (g_lang_zh ? "开始" : "Start") :
                  (g_dock[i].title[0] ? g_dock[i].title : "-"));
        dbg64_str(" x=");
        dbg64_dec((uint64_t)dock_item_x64(i));
        dbg64_str(" y=");
        dbg64_dec((uint64_t)(g_dock_y + (g_dock_h - g_dock_icon) / 2));
        dbg64_str(" w=");
        dbg64_dec((uint64_t)g_dock_icon);
        dbg64_str(" h=");
        dbg64_dec((uint64_t)g_dock_icon);
        dbg64_str(" cx=");
        dbg64_dec((uint64_t)(dock_item_x64(i) + g_dock_icon / 2));
        dbg64_str(" cy=");
        dbg64_dec((uint64_t)(g_dock_y + g_dock_h / 2));
        // ★ v0.8.0：运行时列表的额外信息放**行尾**（保持老前缀格式，既有正则不受影响）
        dbg64_str(" kind=");
        dbg64_str(g_dock[i].kind == DOCK_KIND_START ? "start" :
                  (g_dock[i].kind == DOCK_KIND_PIN ? "pinned" : "running"));
        dbg64_str(" win=");
        dbg64_dec((uint64_t)(g_dock[i].win_id < 0 ? 0 : g_dock[i].win_id));
        // ★ v0.12.1：行尾追加图标判据（icons64 kind；-1 = 没有真图标 -> 界面上会画兜底字母）。
        //   "从开始菜单固定到 Dock 后变成黑底白字 A"这条 bug 的验收就靠它：
        //   固定项这里必须是 74（image-viewer）之类的真值，不许是 -1。
        dbg64_str(" icon=");
        dbg64_dec((uint64_t)g_dock[i].icon64);
        dbg64_nl();
        dbg64_line_end64();
    }
    dbg64_line_begin64();
    dbg64_str("[DOCK64] clock chip x=");
    dbg64_dec((uint64_t)g_dock_clock_x);
    dbg64_str(" y=");
    dbg64_dec((uint64_t)g_dock_y);
    dbg64_str(" w=");
    dbg64_dec((uint64_t)g_dock_clock_w);
    dbg64_str(" h=");
    dbg64_dec((uint64_t)g_dock_h);
    dbg64_str(" r=");
    dbg64_dec((uint64_t)THEME64_R_DOCK);
    dbg64_nl();
    dbg64_line_end64();
}

// ★ P3（设置应用）：Dock 长度/图标尺寸/图标间距被设置页改过之后调一次：
//   清掉"已打点"标记 -> 重新按 config64 算几何（于是会**再打一行 [DOCK64] geom**，
//   这就是"改完 DOCK64 geom 变化"的证据）-> 整屏重绘。
//   不动任何既有绘制逻辑；只有设置页会调它（gui64.h 里没有声明，设置页自己 extern 声明）。
void gui64_dock_reload64() {
    g_dock_geom_logged = false;
    g_dock_geom_dumps = 0;                  // ★ v0.8.0：设置页改完要重新打一次（计数归零）
    dock_geom_init64();
    gui64_invalidate();
}

// 目标缩放/让位：悬停项 120%（Token），紧邻两项 104% 且向外让位
static void dock_targets64(int* tgt_scale, int* tgt_shift) {
    for (int i = 0; i < DOCK_MAX; i++) { tgt_scale[i] = 256; tgt_shift[i] = 0; }
    if (g_dock_hover < 0) return;
    const int hi = g_dock_hover;
    tgt_scale[hi] = 256 * THEME64_DOCK_HOVER_PCT / 100;
    const int grow = g_dock_icon * (THEME64_DOCK_HOVER_PCT - 100) / 100;   // 悬停多出来的宽度
    for (int i = 0; i < g_dock_n; i++) {
        if (i == hi) continue;
        if (i == hi - 1 || i == hi + 1) {
            const int d = (i < hi) ? -1 : 1;
            tgt_shift[i] = d * (grow / 2 + 2);
            tgt_scale[i] = 256 * THEME64_DOCK_NEIGH_PCT / 100;
        }
    }
}

// 每帧推进 Dock 动效（悬停缩放/让位 + 点击回弹）；返回 1 = 画面有变化（需要重画 Dock 区）
static int dock_anim_tick64() {
    int changed = 0;
    int tgt_scale[DOCK_MAX], tgt_shift[DOCK_MAX];
    dock_targets64(tgt_scale, tgt_shift);
    const int reduce = theme64_reduce_motion64();
    for (int i = 0; i < g_dock_n; i++) {
        if (reduce) {                                  // 减少动画：0ms / 1 帧到位
            if (g_dock_scale[i] != tgt_scale[i] || g_dock_shift[i] != tgt_shift[i]) changed = 1;
            g_dock_scale[i] = tgt_scale[i];
            g_dock_shift[i] = tgt_shift[i];
            continue;
        }
        // 快动效 150ms：每帧按定步长逼近（60Hz 下约 9 帧到位）
        const int step = 30;
        int ds = tgt_scale[i] - g_dock_scale[i];
        int dsh = tgt_shift[i] - g_dock_shift[i];
        if (ds > -step && ds < step) {          // 快到位：直接落到目标（否则会停在 109% 这种非整数档）
            if (ds != 0) changed = 1;
            g_dock_scale[i] = tgt_scale[i];
        } else {
            g_dock_scale[i] += ds * step / 256;
            changed = 1;
        }
        // ★ v0.8.0 修：这里原来是 `g_dock_shift[i] += dsh / 3;`，而收敛分支只认 dsh == 0
        //   → dsh = -2 时 -2/3 截断为 0：让位永远停在 2px，`changed = 1` 每帧都成立，
        //   Dock 每帧重画（实测 idle 13~15fps、开开始菜单 2fps）。
        //   修法：步长至少 1px（向目标方向）+ |dsh| <= 1 直接落到目标。
        if (dsh > -2 && dsh < 2) {
            if (dsh != 0) changed = 1;
            g_dock_shift[i] = tgt_shift[i];
        } else {
            int st = dsh / 3;
            if (st == 0) st = (dsh > 0) ? 1 : -1;   // 不能留在 0 步长上（否则永远到不了目标）
            g_dock_shift[i] += st;
            changed = 1;
        }
    }
    if (g_dock_bounce_idx >= 0) {
        const uint32_t now = ticks64();
        const uint32_t dur = (uint32_t)g_dock_bounce_dur;
        if (dur == 0) {                                 // 减少动画：1 帧到位
            g_dock_bounce_dy = 0;
            dbg64_line_begin64();
            dbg64_str("[DOCK64] bounce idx=");
            dbg64_dec((uint64_t)g_dock_bounce_idx);
            dbg64_str(" frames=1 motion=reduced");
            dbg64_nl();
            dbg64_line_end64();
            g_dock_bounce_idx = -1;
            changed = 1;
        } else {
            const uint32_t el = now - g_dock_bounce_t0;
            if ((int32_t)el >= (int32_t)dur) {
                g_dock_bounce_dy = 0;
                dbg64_line_begin64();
                dbg64_str("[DOCK64] bounce idx=");
                dbg64_dec((uint64_t)g_dock_bounce_idx);
                dbg64_str(" done frames=");
                dbg64_dec((uint64_t)g_dock_bounce_frame);
                // ★ 本批：把"从按下到收敛"的实测时长 el 也打出来（毫秒）——验收改成与机器帧率无关的
                //   形态学判据后，用 el <= Token(260ms) x 1.5 = 390ms 证明"在 Token 时长内回到 0"，
                //   而不是靠"采样到 >=6 帧"这种绑机器性能的阈值（TCG 下每帧 ~65ms，永远到不了 6 帧）。
                dbg64_str(" motion=spring(260ms) el=");
                dbg64_dec((uint64_t)el);
                dbg64_str(" peak=");
                dbg64_dec((uint64_t)(unsigned)g_dock_bounce_peak);   // 整段动画的位移峰值（不依赖采样）
                dbg64_nl();
                dbg64_line_end64();
                g_dock_bounce_idx = -1;
                changed = 1;
            } else {
                const int t = (int)(el * 256 / dur);
                g_dock_bounce_dy = -(int)((int64_t)9 * theme64_spring64(t) / 256);  // 向上最多 9px + 回弹
                if (-g_dock_bounce_dy > g_dock_bounce_peak) g_dock_bounce_peak = -g_dock_bounce_dy;  // 峰值（不依赖采样）
                if (g_dock_bounce_frame < 24) {   // 每次回弹最多打 24 帧（防刷屏；帧计数不受影响）
                dbg64_line_begin64();
                dbg64_str("[DOCK64] bounce idx=");
                dbg64_dec((uint64_t)g_dock_bounce_idx);
                dbg64_str(" frame=");
                dbg64_dec((uint64_t)g_dock_bounce_frame);
                dbg64_str(" t=");
                dbg64_dec((uint64_t)t);
                dbg64_str(" dy=");
                dbg64_dec((uint64_t)(unsigned)(-g_dock_bounce_dy));
                dbg64_str(" dir=");
                dbg64_str(g_dock_bounce_dy < 0 ? "up" : (g_dock_bounce_dy > 0 ? "down" : "rest"));
                dbg64_nl();
                dbg64_line_end64();
                }
                g_dock_bounce_frame++;
                changed = 1;
            }
        }
    }
    return changed;
}

// 命中测试：返回 Dock 项下标（-1 = 不在 Dock 项上）；*on_clock = 落在右下时钟玻璃片上
static int dock_hit64(int mx, int my, int* on_clock) {
    if (on_clock) *on_clock = 0;
    if (my < g_dock_y || my >= g_dock_y + g_dock_h) return -1;
    // ★ 面板最下面 6px 是"运行中小圆点 / 最小化小横杠"那一行：**纯视觉，不可点击**
    //   （要求原文：最小化小横杠"纯视觉不可点击"；这一行也不该把点击落到图标上。）
    if (my >= g_dock_y + g_dock_h - 6) return -1;
    if (mx >= g_dock_clock_x && mx < g_dock_clock_x + g_dock_clock_w) {
        if (on_clock) *on_clock = 1;
        return -1;
    }
    for (int i = 0; i < g_dock_n; i++) {
        const int cx = dock_item_draw_x64(i) + g_dock_icon / 2;
        const int w = g_dock_icon * g_dock_scale[i] / 256;
        const int h = w;
        const int yy = g_dock_y + (g_dock_h - h) / 2 + (g_dock_bounce_idx == i ? g_dock_bounce_dy : 0);
        if (mx >= cx - w / 2 && mx < cx - w / 2 + w && my >= yy && my < yy + h) return i;
    }
    return -1;
}

// ==================== ★ v0.8.0：dock64 公开 API（上下文菜单/UI 工具用）====================
static void dock_rebuild64() {
    dock_geom_init64();                 // 重算列表（固定+运行）与宽度/位置
    gui64_invalidate();
}
int  dock64_count64() { return g_dock_n; }
int  dock64_kind64(int i) { return (i >= 0 && i < g_dock_n) ? g_dock[i].kind : -1; }
int  dock64_app64(int i) { return (i >= 0 && i < g_dock_n) ? g_dock[i].app_id : -1; }
int  dock64_win64(int i) { return (i >= 0 && i < g_dock_n) ? g_dock[i].win_id : -1; }
const char* dock64_title64(int i) {
    if (i < 0 || i >= g_dock_n) return "";
    return g_dock[i].title[0] ? g_dock[i].title : "";
}
int  dock64_is_pinned64(int app_id) { return dock_is_pinned64(app_id) ? 1 : 0; }
int  dock64_pin_count64() { return g_pins_n; }
int  dock64_run_count64() { return g_runs_n; }
void dock64_pin_set64(int app_id, int on) { dock_pin_set64(app_id, on); }
int  dock64_app_windows64(int app_id) { return gui64_app_windows(app_id); }
void dock64_close_window64(int win_id) {
    // ★ v0.11.3：外部窗口（ring3 wl_surface）—— 走 30 号 close（内核先投 CLOSE 事件再销毁
    //   surface，Dock 项由 destroy 路径 dock64_ext_del64 收掉）。直接 run-del 会把
    //   "Dock 项没了、窗口还在"这种幽灵状态留下。
    if (win_id >= DOCK_EXT_WIN_BASE) {
        if (wl64_surface_ctl64) (void)wl64_surface_ctl64((uint64_t)(win_id - DOCK_EXT_WIN_BASE),
                                                        (uint64_t)GUI_CTL_CLOSE64);
        return;
    }
    Window* w = gui64_window_by_id64(win_id);
    if (w) gui64_destroy_window(w);
}
void dock64_close_app_windows64(int app_id) { (void)gui64_close_app(app_id); }
void dock64_geom64(int* x, int* y, int* w, int* h) {
    if (x) *x = g_dock_x;
    if (y) *y = g_dock_y;
    if (w) *w = g_dock_w;
    if (h) *h = g_dock_h;
}
int  dock64_hit64(int mx, int my) { return dock_hit64(mx, my, nullptr); }

// 某应用当前窗口数 / 是否全部最小化
static void dock_app_state64(int app_id, int* nwin, int* nvis, int* all_min) {
    int n = 0, vis = 0, mn = 0;
    for (int i = 0; i < MAX_WINS; i++) {
        if (!g_used[i]) continue;
        Window* w = &g_wins[i];
        if ((int)w->app_id != app_id) continue;
        n++;
        if (w->visible) vis++;
        if (w->minimized) mn++;
    }
    *nwin = n; *nvis = vis;
    *all_min = (n > 0 && mn == n) ? 1 : 0;
}

// ★ v0.14.2 第十七批：**注册表优先、内置窗口退居兜底**。
//   为什么要改这里：下面那 8 个 case 直接调用内核窗口（app_calc_open64 等），**绕过了注册表的
//   exec** —— 只把 /etc/apps.json 里的 exec 改成 /bin/calc.elf 是没用的（实测：点 Dock 仍然开
//   内核窗口，串口只有 [APP] calc opened、没有 [CALC] ver=1）。
//   改法：先按 app_id 查注册表；exec 以 '/' 开头（卷内程序）就走与开始菜单**同一条**启动链
//   app_launch_exec64 -> appload -> proc64；查不到、或仍是 builtin: 的，才退回内核窗口。
//   于是"搬走"与"回退"都只改注册表一行（反向对照不必重编内核）。
static int dock_exec_is_builtin64(const char* s) {
    static const char k[] = "builtin:";
    for (int i = 0; k[i]; i++) if (!s || s[i] != k[i]) return 0;
    return 1;
}

static int dock_reg_launch64(int app_id) {
    const int rn = app64_registry_count64();
    const char* ex = nullptr;
    for (int i = 0; i < rn; i++) {
        if (app64_reg_id64(i) != app_id) continue;
        const char* e = app64_reg_exec64(i);
        if (e && e[0] == '/' && !dock_exec_is_builtin64(e)) ex = e;
        break;
    }
    if (!ex) return 0;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] press app=");
    dbg64_dec((uint64_t)app_id);
    dbg64_str(" action=reg-launch exec=");
    dbg64_str(ex);
    dbg64_nl();
    dbg64_line_end64();
    (void)app_launch_exec64(ex, "dock");
    return 1;
}
static void dock_open_app64(int app_id) {
    if (dock_reg_launch64(app_id)) return;
    switch (app_id) {
        case APP_ID_MYPC:     app_mypc_open64();     break;
        case APP_ID_RECYCLE:  app_recycle_open64();  break;
        case APP_ID_TERM:     app_term_open64();     break;
        case APP_ID_CALC:     app_calc_open64();     break;
        case APP_ID_MINES:    app_mines_open64();    break;
        case APP_ID_SETTINGS: app_settings_open64(); break;
        case APP_ID_TMGR:     app_tmgr_open64();     break;
        case APP_ID_MONITOR:  app_monitor_open64();  break;
        default: {
            // ★ v0.12.9：**卷程序**（app_id 来自注册表的稳定哈希，>=1000）—— 以前这里是
            //   `default: break;`，点 Dock 上固定的 图片查看器/浏览器 什么都不发生、连日志都没有。
            //   "除终端外不能多开"的直接原因就在这一行：终端是内核窗口（app_id=3）走得到 case，
            //   卷程序全是 ring3 进程，只能从这里出发。
            //   现在按 app_id 反查注册表里的 exec，走**开始菜单同一条**启动链
            //   （app_launch_exec64 -> appload -> proc64，每按一次 = 一个新进程 = 真多开）。
            const int rn = app64_registry_count64();
            const char* ex = nullptr;
            for (int i = 0; i < rn; i++) {
                if (app64_reg_id64(i) == app_id) { ex = app64_reg_exec64(i); break; }
            }
            dbg64_line_begin64();
            dbg64_str("[DOCK64] press app=");
            dbg64_dec((uint64_t)app_id);
            if (ex && ex[0] == '/') {
                dbg64_str(" action=open-launch exec=");
                dbg64_str(ex);
                dbg64_nl();
                dbg64_line_end64();
                (void)app_launch_exec64(ex, "dock");
            } else {
                dbg64_str(" action=open-miss (no registry exec)");
                dbg64_nl();
                dbg64_line_end64();
            }
            break;
        }
    }
}

static void dock_press64(int idx, int button, int mx, int my) {
    if (idx < 0 || idx >= g_dock_n) return;
    // 点击回弹：减少动画时 0ms（1 帧到位）
    g_dock_bounce_idx = idx;
    g_dock_bounce_t0 = ticks64();
    g_dock_bounce_dur = (int)theme64_dur64(THEME64_MS_DOCK);
    g_dock_bounce_frame = 0;
    g_dock_bounce_peak = 0;                     // 峰值跟踪清零（每次点击独立）
    g_dock_bounce_dy = 0;
    g_dock_bounce_total++;
    // ★ v0.8.0（需求）：右键 Dock 图标 -> 上下文菜单（固定/取消固定 + 关闭窗口）
    if (button == 1) {
        dockmenu64_open_for_dock64(idx, mx, my);
        return;
    }
    if (idx == 0) {
        // 需求：本批点开始按钮只需要"被按下 + 打点"（真正的开始菜单是 P2）。
        // 老开始菜单仍可开（Win 键或此项），既有验收与用户习惯不被打断。
        if (g_dock_log_budget > 0) {
            g_dock_log_budget--;
            dbg64_line_begin64();
            dbg64_str("[DOCK64] start press idx=0 pressed=1 bounce=1 menu=start64 (P2 真开始菜单)");
            dbg64_nl();
            dbg64_line_end64();
        }
        startmenu64_toggle64();
        return;
    }
    // ★ v0.8.0：RUN 项（一窗口一项）——点它就是点那个窗口；PIN 项保持原来的应用级语义
    if (g_dock[idx].kind == DOCK_KIND_RUN) {
        const int widx = g_dock[idx].win_id;
        const char* ract = "run-gone";
        int rn = 0;
        if (widx >= DOCK_EXT_WIN_BASE) {
            /* ★ v0.11.3：外部窗口（ring3 wl_surface）—— 点 Dock 项 = 30 号 ctl。
             *   最小化 -> RESTORE（几何一个像素不动）；可见但不是活动 -> 也走 RESTORE
             *   （等价"置前"，几何同样不变，因为内核的唯一状态是 minimized）；
             *   已经是活动窗口 -> MIN2DOCK（收容）。 */
            const int surf2 = widx - DOCK_EXT_WIN_BASE;
            const int ei = dock_ext_index64(surf2);
            if (ei >= 0) {
                const int is_act = (wl64_active_surface64 && wl64_active_surface64() == surf2) ? 1 : 0;
                const uint64_t act2 = (g_extw[ei].minimized || !is_act)
                                    ? (uint64_t)GUI_CTL_RESTORE64 : (uint64_t)GUI_CTL_MIN2DOCK64;
                const int rc = wl64_surface_ctl64 ? (int)wl64_surface_ctl64((uint64_t)surf2, act2) : -1;
                ract = (act2 == (uint64_t)GUI_CTL_RESTORE64) ? "ext-restore" : "ext-minimize";
                rn = 1;
                /* Dock 这条自身要重画（横杠/圆点/胶囊换一种），窗口那块由 30 号 pending=1 驱动 */
                gui64_invalidate();
                dbg64_line_begin64();
                dbg64_str("[DOCK64] press idx=");   dbg64_dec((uint64_t)idx);
                dbg64_str(" app=");                 dbg64_dec((uint64_t)g_dock[idx].app_id);
                dbg64_str(" action=");              dbg64_str(ract);
                dbg64_str(" wins=1 win=");          dbg64_dec((uint64_t)widx);
                dbg64_str(" surf=");                dbg64_dec((uint64_t)surf2);
                dbg64_str(" rc=");                  dbg64_dec((uint64_t)(int64_t)rc);
                dbg64_nl();
                dbg64_line_end64();
                return;
            }
        }
        Window* rw = gui64_window_by_id64(widx);
        if (rw) {
            if (rw->minimized) { rw->minimized = false; gui64_set_active(rw); pop_begin64(rw, "dock"); ract = "run-restore"; }
            else if (!rw->active) { gui64_set_active(rw); dirty_add(rw->x, rw->y, rw->w, rw->h); ract = "run-activate"; }
            else { rw->minimized = true; fly_begin64(rw); gui64_invalidate(); ract = "run-minimize"; }
            rn = 1;
        }
        if (g_dock_log_budget > 0) {
            g_dock_log_budget--;
            dbg64_line_begin64();
            dbg64_str("[DOCK64] press idx=");
            dbg64_dec((uint64_t)idx);
            dbg64_str(" app=");
            dbg64_dec((uint64_t)g_dock[idx].app_id);
            dbg64_str(" action=");
            dbg64_str(ract);
            dbg64_str(" wins=");
            dbg64_dec((uint64_t)rn);
            dbg64_str(" win=");
            dbg64_dec((uint64_t)g_dock[idx].win_id);
            dbg64_nl();
            dbg64_line_end64();
        }
        return;
    }
    const int app = g_dock[idx].app_id;
    int n = 0, vis = 0, mn = 0;
    dock_app_state64(app, &n, &vis, &mn);
    const char* action = "open";
    if (n == 0) {
        dock_open_app64(app);
        action = "open";
    } else {
        // ★ P5（需求原文"点击 Dock 图标"的语义）：
        //   * 有小横杠（该应用全部窗口都最小化）-> 恢复**最后最小化的那个**窗口（scale+opacity 弹出）；
        //   * 没有小横杠但窗口在桌面上可见 -> 置前/聚焦；**已经在最前面（活动）时**才最小化
        //     （Windows 11 同语义，也是既有 gui_modern64_test 断言 action=minimize 的那条路径）；
        //   * 一个应用的多个窗口共用**一根**小横杠（draw_dock 里按 mn 画一次）。
        Window* last_min = nullptr;
        Window* first_vis = nullptr;
        Window* act = nullptr;
        for (int i = 0; i < MAX_WINS; i++) {
            if (!g_used[i]) continue;
            Window* w = &g_wins[i];
            if ((int)w->app_id != app) continue;
            if (w->minimized) last_min = w;            // 槽位序 ≈ 最后最小化的那个（见 gui64.h 的窗口表）
            else if (!first_vis) first_vis = w;
            if (!w->minimized && w->active) act = w;
        }
        if (act) {
            action = "minimize";
            for (int i = 0; i < MAX_WINS; i++)
                if (g_used[i] && (int)g_wins[i].app_id == app) g_wins[i].minimized = true;
            fly_begin64(act);                          // 缩小 + 渐隐飞向 Dock 图标（需求原文）
            gui64_invalidate();
        } else if (first_vis) {
            action = "activate";                       // 可见但不活动：只置前/聚焦，**不最小化**
            gui64_set_active(first_vis);
            dirty_add(first_vis->x, first_vis->y, first_vis->w, first_vis->h);
        } else if (last_min) {
            action = "restore-last-min";               // 全部最小化：恢复最后最小化的那个
            last_min->minimized = false;
            gui64_set_active(last_min);
            pop_begin64(last_min, "dock");
        } else {
            action = "restore-all";
            for (int i = 0; i < MAX_WINS; i++)
                if (g_used[i] && (int)g_wins[i].app_id == app) { g_wins[i].minimized = false; gui64_set_active(&g_wins[i]); }
            gui64_invalidate();
        }
    }
    if (g_dock_log_budget > 0) {
        g_dock_log_budget--;
        dbg64_line_begin64();
        dbg64_str("[DOCK64] press idx=");
        dbg64_dec((uint64_t)idx);
        dbg64_str(" app=");
        dbg64_dec((uint64_t)app);
        dbg64_str(" action=");
        dbg64_str(action);
        dbg64_str(" wins=");
        dbg64_dec((uint64_t)n);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 单个图标：圆角正方形彩色渐变底 + 中心字母（前三个内置图标用真位图）；悬停先铺 hover 底色
static void dock_draw_one64(int idx, int cx, int icon_px, int hovered, const Theme64Tokens* t) {
    const int x = cx - icon_px / 2;
    const int y = g_dock_y + (g_dock_h - icon_px) / 2 + (g_dock_bounce_idx == idx ? g_dock_bounce_dy : 0);
    if (hovered) {
        gfx64_fill_round64(x - 4, y - 4, icon_px + 8, icon_px + 8, THEME64_R_ICON + 2,
                           t->dock_hover_bg, 200);
    }
    if (idx == 0) {
        // 开始按钮：真文件 logo/kaisi.png（VimtuFS2 优先，兜底内核内嵌 RGBA）
        if (g_dock_start_ok) {
            // ★ 缺陷 2 根因修复（BSOD：点"扫雷"/开始菜单"关机·重启" -> CPU_EXCEPTION 0xD #GP err=0）：
            //   悬停放大时 icon_px = g_dock_icon * 120%（DOCK_HOVER_PCT）> DOCK_START_DISP(46)，
            //   而这里原来的 scratch 只按 DOCK_START_DISP 开 46*46*4 —— 55*55*4 起的**越界写**
            //   会连踩后面 3.6KB 的 BSS 静态量（calc64 的 g_slots、mines64 的 g_ms_slot/g_ms_last、
            //   gui64 的 g_icon_press_* 等）-> 点扫雷读 `st->magic`（#GP，CR2=0）/ 关机复位路径
            //   kfree 野指针（[MEM64] kfree: bad pointer）。缓冲按**最大**绘制尺寸开 + 入口夹取。
            //   上限：dock.icon <= 48（config64 夹取）+ 120% = 57 -> 取 64 留余量。
            #define DOCK_ICON_PX_MAX 64
            static uint8_t scratch[DOCK_ICON_PX_MAX * DOCK_ICON_PX_MAX * 4];
            int disp = icon_px;
            if (disp > DOCK_ICON_PX_MAX) disp = DOCK_ICON_PX_MAX;      // 任何配置下都不越界
            if (disp < 1) disp = 1;
            if (disp != DOCK_START_DISP) {
                scale_rgba64(g_dock_start_rgba, DOCK_START_DISP, DOCK_START_DISP, scratch, disp, disp);
                blit_rgba_scaled(x, y, disp, disp, scratch);
            } else {
                blit_rgba_scaled(x, y, disp, disp, g_dock_start_rgba);
            }
        } else {
            gfx64_grad_round64(x, y, icon_px, icon_px, THEME64_R_ICON, t->grad_a, t->grad_b, 1, 255);
        }
        return;
    }
    const int kind = g_dock[idx].icon_kind;
    const int app64 = g_dock[idx].icon64;
    // ★ 本批（真图标）：Dock 上的应用图标统一走"圆角渐变底 + 外置图标包里的真图标"；
    //   包缺失/解码失败 -> 落回下面的预缩放缓存（包或卷里 /etc/icon_*.bin 的 48x48）/ 渐变底 + 首字母
    //   （界面不会空）。（不先问 icons64_available64：让"取不到"这条路真的走到 icons64 里打
    //   [ICON64] fallback 点）
    if (app64 > 0) {
        uint32_t a0 = t->grad_a, a1 = t->grad_b;
        if (idx % 3 == 1) { a0 = t->grad_b; a1 = t->accent; }
        else if (idx % 3 == 2) { a0 = t->accent; a1 = t->grad_a; }
        gfx64_grad_round64(x, y, icon_px, icon_px, THEME64_R_ICON, a0, a1, 1, 255);
        gfx64_stroke_round64(x, y, icon_px, icon_px, THEME64_R_ICON, rgb(255, 255, 255), 90);
        const int pad = icon_px / 8;
        if (icon_px - 2 * pad > 0 &&
            icons64_draw_kind64(app64, x + pad, y + pad, icon_px - 2 * pad,
                                icons64_app_color64(app64), 255) == 0) {
            return;
        }
    }
    if (kind >= 0 && kind <= 2) {
        // 我的电脑 / 回收站 / 终端：★ 本批**内核里不再有** 128x128 的 raw 位图（搬进系统卷了）——
        //   用预缩放缓存 g_icon48_cache（来源：图标包 或 卷里 /etc/icon_*.bin）缩放到 icon_px 混合；
        //   缓存也没有（包坏 + 卷里缺文件）就落回下面的"渐变底 + 首字母"，并在绘制点打过点。
        if (g_icon48_ok[kind]) {
            blit_rgba(x, y, icon_px, icon_px, g_icon48_cache[kind], ICON_W, ICON_W, 255);
            return;
        }
    }
    // 其它应用：圆角正方形 + 主题渐变（扁平但有立体感：渐变 + 1px 高光边）
    uint32_t c0 = t->grad_a, c1 = t->grad_b;
    if (idx % 3 == 1) { c0 = t->grad_b; c1 = t->accent; }
    else if (idx % 3 == 2) { c0 = t->accent; c1 = t->grad_a; }
    gfx64_grad_round64(x, y, icon_px, icon_px, THEME64_R_ICON, c0, c1, 1, 255);
    gfx64_stroke_round64(x, y, icon_px, icon_px, THEME64_R_ICON, rgb(255, 255, 255), 90);
    // 中心字母（8x8 位图字体；图标 >=40px 时 scale 3 ≈ 24px）
    const char* nm = g_dock[idx].title[0] ? g_dock[idx].title : (g_lang_zh ? "应用" : "App");
    char ch = nm[0];
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    const int sc = icon_px >= 40 ? 3 : 2;
    const int tx = x + (icon_px - 8 * sc) / 2;
    const int ty = y + (icon_px - 8 * sc) / 2;
    fb_draw_char(tx, ty, ch, rgb(255, 255, 255), rgb(0, 0, 0), sc);
}

// Dock 阴影的包围盒（面板 + 远层阴影的最大外扩）：render 用它判断脏区是否需要补画阴影
static void dock_shadow_box64(int* bx, int* by, int* bw, int* bh) {
    const int pad = THEME64_SH_F_BLUR * 2 + 4;
    *bx = g_dock_x - pad;
    *by = g_dock_y - pad;
    *bw = g_dock_w + pad * 2;
    *bh = g_dock_h + pad * 2 + THEME64_SH_F_DY;
}
// Dock 的双层浅阴影（近层 0/2/4 a=0.08 + 远层 0/12/32 a=0.12，Token）——
// ★ 它是"壁纸之上、窗口之下"的**静态图层**：任何一块脏区重画了壁纸，落在阴影里的那部分都会消失，
//   所以 render() 在脏区压到阴影包围盒时会按脏区补画（mask 的 blit 本来就与裁剪求交，代价 = 脏区大小）。
static void draw_dock_shadow(void) {
    const Theme64Tokens* t = theme64_tokens64();
    gfx64_shadow64(g_dock_x, g_dock_y, g_dock_w, g_dock_h, THEME64_R_DOCK, t);
    gfx64_shadow64(g_dock_clock_x, g_dock_y, g_dock_clock_w, g_dock_h, THEME64_R_DOCK, t);
}

// Dock 面板 + 图标 + 运行点/最小化小横杠 + 右下角时钟玻璃片（替换老 32px 任务栏）
static void draw_dock(void) {
    const Theme64Tokens* t = theme64_tokens64();
    // 1) 阴影不在这里画（见 draw_dock_shadow：它由 render 按脏区补画，避免被壁纸重绘抹掉）
    // 2) 毛玻璃(亚克力)：非暗色主题 = **固定默认色**（Token dock_bg，+ 一点背景材质感）；
    //    暗色主题 = 深灰半透（Token 0.45）+ 内高光
    const int alpha = t->dark ? THEME64_A_BACKDROP : (THEME64_A_CARD + 40);
    gfx64_glass64(g_dock_x, g_dock_y, g_dock_w, g_dock_h, THEME64_R_DOCK, 0,
                  t->dock_bg, alpha, t->dock_border, THEME64_A_BORDER, t);
    gfx64_glass64(g_dock_clock_x, g_dock_y, g_dock_clock_w, g_dock_h, THEME64_R_DOCK, 0,
                  t->dock_bg, alpha, t->dock_border, THEME64_A_BORDER, t);
    // 3) 图标 + 运行中小圆点 / 最小化小横杠
    for (int i = 0; i < g_dock_n; i++) {
        const int cx = dock_item_draw_x64(i) + g_dock_icon / 2;
        const int icon_px = g_dock_icon * g_dock_scale[i] / 256;
        dock_draw_one64(i, cx, icon_px, g_dock_hover == i, t);
        if (i == 0) continue;
        int n = 0, vis = 0, mn = 0, ext_act = 0, ext_surf = 0;
        if (g_dock[i].kind == DOCK_KIND_RUN) {
            const int wid2 = g_dock[i].win_id;
            if (wid2 >= DOCK_EXT_WIN_BASE) {
                /* ★ v0.11.3：外部窗口（ring3 wl_surface）—— 存在性/最小化态在外窗口表里取，
                 *   活动窗口由内核 wl64 的"最高 id 且未最小化"判定（唯一真源，不在这里猜）。 */
                const int ei = dock_ext_index64(wid2 - DOCK_EXT_WIN_BASE);
                if (ei >= 0) {
                    n = 1; vis = 1; mn = g_extw[ei].minimized ? 1 : 0;
                    ext_surf = g_extw[ei].surf;
                    if (!mn && wl64_active_surface64 && wl64_active_surface64() == ext_surf) ext_act = 1;
                }
            } else {
                Window* rw = gui64_window_by_id64(wid2);   // 运行项：看这一个窗口
                if (rw && rw->visible) { n = 1; vis = 1; mn = rw->minimized ? 1 : 0; }
            }
        } else {
            dock_app_state64(g_dock[i].app_id, &n, &vis, &mn);
        }
        (void)vis;
        if (n > 0 && ext_act) {
            /* 活动窗口 = 加宽的强调色胶囊（70% 图标宽 × 4px 高）；未活动 = 4px 圆点；
             * 最小化 = 40% × 3px 横杠。三种几何**互不相同**，像素判据能分开数。 */
            const int aw = g_dock_icon * THEME64_DOCK_BAR_PCT / 100 * 7 / 4;   // 40% * 1.75 = 70%
            const int ay = g_dock_y + g_dock_h - 6;
            gfx64_fill_round64(cx - aw / 2, ay, aw, 4, 2, t->accent, 255);
            if (g_dock_log_budget > 0) {
                g_dock_log_budget--;
                dbg64_line_begin64();
                dbg64_str("[DOCK64] extactive idx="); dbg64_dec((uint64_t)i);
                dbg64_str(" surf=");                  dbg64_dec((uint64_t)ext_surf);
                dbg64_str(" x=");                     dbg64_dec((uint64_t)(cx - aw / 2));
                dbg64_str(" y=");                     dbg64_dec((uint64_t)ay);
                dbg64_str(" w=");                     dbg64_dec((uint64_t)aw);
                dbg64_str(" h=4 color=#");
                {
                    static const char* H = "0123456789ABCDEF";
                    const char hx[7] = {
                        H[(t->accent >> 20) & 0xF], H[(t->accent >> 16) & 0xF],
                        H[(t->accent >> 12) & 0xF], H[(t->accent >> 8) & 0xF],
                        H[(t->accent >> 4) & 0xF], H[t->accent & 0xF], 0
                    };
                    dbg64_str(hx);
                }
                dbg64_nl();
                dbg64_line_end64();
            }
            continue;                       // 胶囊顶上不再画圆点/横杠
        }
        if (n > 0) {
            const int bw = g_dock_icon * THEME64_DOCK_BAR_PCT / 100;   // 小横杠宽 = 图标宽 40%
            const int by = g_dock_y + g_dock_h - 5;
            if (mn) {
                // 最小化：图标下方"小横杠"（跟随主题强调色；纯视觉、不可点击）
                gfx64_fill_round64(cx - bw / 2, by, bw, 3, 1, t->dock_bar, 255);
                if (g_dock_log_budget > 0) {
                    g_dock_log_budget--;
                    dbg64_line_begin64();
                    dbg64_str("[DOCK64] minbar idx=");
                    dbg64_dec((uint64_t)i);
                    dbg64_str(" x=");
                    dbg64_dec((uint64_t)(cx - bw / 2));
                    dbg64_str(" y=");
                    dbg64_dec((uint64_t)by);
                    dbg64_str(" w=");
                    dbg64_dec((uint64_t)bw);
                    dbg64_str(" h=3 color=#");
                    // 6 位十六进制（不要用 dbg64_hex64：它是 16 位零填充，验收正则不好写）
                    {
                        static const char* H = "0123456789ABCDEF";
                        const char hx[7] = {
                            H[(t->dock_bar >> 20) & 0xF], H[(t->dock_bar >> 16) & 0xF],
                            H[(t->dock_bar >> 12) & 0xF], H[(t->dock_bar >> 8) & 0xF],
                            H[(t->dock_bar >> 4) & 0xF], H[t->dock_bar & 0xF], 0
                        };
                        dbg64_str(hx);
                    }
                    dbg64_str(" clickable=0");
                    dbg64_nl();
                    dbg64_line_end64();
                    // ★ 确定性证据：对横杠中心做一次命中测试，必须**不命中任何 Dock 项**
                    //   （横杠只是视觉提示；点它既不激活也不恢复。）
                    const int hit = dock_hit64(cx, by + 1, nullptr);
                    dbg64_line_begin64();
                    dbg64_str("[DOCK64] minbar hit_test idx=");
                    dbg64_dec((uint64_t)i);
                    dbg64_str(" x=");
                    dbg64_dec((uint64_t)cx);
                    dbg64_str(" y=");
                    dbg64_dec((uint64_t)(by + 1));
                    dbg64_str(" -> hit=");
                    if (hit < 0) dbg64_str("none");
                    else dbg64_dec((uint64_t)hit);
                    dbg64_str(" (visual only, not clickable)");
                    dbg64_nl();
                    dbg64_line_end64();
                }
            } else {
                // 运行中：底部小圆点（主题强调色）
                gfx64_fill_round64(cx - THEME64_DOCK_DOT_W / 2, by, THEME64_DOCK_DOT_W,
                                   THEME64_DOCK_DOT_W, THEME64_DOCK_DOT_W / 2, t->dock_dot, 255);
            }
        }
    }
    // 4) 右下角时钟玻璃片（保留老的 [UI] clock text 打点与年月日语义）
    int hh = 0, mm = 0, ss = 0, yy = 0, mo = 0, dd = 0, wd = 0;
    rtc_get_time64(&hh, &mm, &ss);
    rtc_get_date64(&yy, &mo, &dd, &wd);
    char buf[40];
    int n = 0;
    buf[n++] = (char)('0' + (yy / 1000) % 10);
    buf[n++] = (char)('0' + (yy / 100) % 10);
    buf[n++] = (char)('0' + (yy / 10) % 10);
    buf[n++] = (char)('0' + yy % 10);
    buf[n++] = '-';
    buf[n++] = (char)('0' + (mo / 10) % 10);
    buf[n++] = (char)('0' + mo % 10);
    buf[n++] = '-';
    buf[n++] = (char)('0' + (dd / 10) % 10);
    buf[n++] = (char)('0' + dd % 10);
    buf[n++] = ' ';
    buf[n++] = (char)('0' + (hh / 10) % 10);
    buf[n++] = (char)('0' + hh % 10);
    buf[n++] = ':';
    buf[n++] = (char)('0' + (mm / 10) % 10);
    buf[n++] = (char)('0' + mm % 10);
    buf[n++] = ':';
    buf[n++] = (char)('0' + (ss / 10) % 10);
    buf[n++] = (char)('0' + ss % 10);
    buf[n] = 0;
    font_select(2);
    const int tw = font_text_width(buf);
    text_ttf(g_dock_clock_x + (g_dock_clock_w - tw) / 2,
             g_dock_y + (g_dock_h - THEME64_FS_NORMAL) / 2, buf, t->dock_txt);
    if (!str_eq64(buf, g_clock_log)) {
        str_copy64(g_clock_log, buf, (int)sizeof(g_clock_log));
        dbg64_line_begin64();                       // ★ 行原子：[UI] clock 是每秒一行的高频打点，
        dbg64_str("[UI] clock text=");              //   前缀/内容/换行必须一次写完（实测被 [TASK64] 插过行）
        dbg64_str(buf);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ==================== 中间层绘制 ====================
// 桌面背景：壁纸 + 适应模式（gfx64 把 6 种模式铺好的整屏壁纸面缓存着，这里只按脏矩形拷贝；
// 绝不每帧重算缩放/模糊 —— 见 kernel/gfx64.cpp 的 wall_ensure64/wall_compose64）。
static void draw_desktop_bg(int x0, int y0, int x1, int y1) {
    gfx64_wall_draw64(x0, y0, x1 - x0, y1 - y0);
}
// 桌面图标（★ P5：项集合/持久化/圆角正方形底板 + 位图绘制都在 desktopops64.cpp，
// 这里只把"当前选中项"传下去；选中态的像素语义与旧实现一致 = Token sel_bg 不透明色块）。
static void draw_icons(void) {
    desktopops64_draw_icons64(g_icon_sel);
}
// ★ v0.11.1（第二步 wl_surface→Window）：改成**按矩形**画，而不是按 Window*。
//   为什么：内核窗口（gui64 的 Window）与 ring3 的 wl_surface 窗口必须长成同一个样子，
//   而装饰只能有**一份实现**（见本文件下方的 gui64_deco_frame64 / gui64_deco_edge64，
//   wl_surface 那条路由 kernel/wl64.cpp 直接调用它们）。窗口对象只负责把几何传进来。
static void draw_title_buttons_rect64(int x, int y, int w) {
    // 三个按钮必须**肉眼可区分**：最小化=短横线、最大化=方框、关闭=红底 ✕；hover 高亮。
    // 几何与 handle_mouse_press 的点击判定一致（bx = 窗口右缘 - 3*BTN_W，点击 y ∈ [y+2, y+24)）。
    // 颜色本批改为从 Token 取（theme64）：浅色主题用浅灰按钮 + 白字，暗色主题用深灰按钮 + 白字。
    const Theme64Tokens* t = theme64_tokens64();
    const int bx = x + w - BORDER - BTN_W * 3;
    const int by = y + BORDER + 4;
    for (int b = 0; b < 3; b++) {
        const int x = bx + b * BTN_W + 3;
        const int bw = BTN_W - 6, bh = 16;
        const bool hov = (g_cur_x >= bx + b * BTN_W) && (g_cur_x < bx + (b + 1) * BTN_W) &&
                         (g_cur_y >= y + BORDER + 1) && (g_cur_y < y + TITLE_H);
        uint32_t bg;
        if (b == 2) bg = hov ? t->btn_close_hover : t->btn_close;
        else        bg = hov ? t->btn_bg_hover : t->btn_bg;
        // ★ v0.12.13（UI 打磨）：圆角原来直接传 THEME64_R_BUTTON(9)，而按钮是 24x16，
        //   fill_round 会把半径夹到 h/2=8 —— 24x16 + r8 实际画出来是**胶囊形**（两端半圆），
        //   和 Windows 10/11 的"圆角小方块"观感差很远。这里按 h 夹到 5，得到明确的圆角方块，
        //   同时保留 Token 更小时以 Token 为准（主题可继续调小）。
        const int r_btn = (THEME64_R_BUTTON < 5) ? THEME64_R_BUTTON : 5;
        gfx64_fill_round64(x, by, bw, bh, r_btn, bg, 255);
        const int cx = x + bw / 2;
        const int cy = by + bh / 2;
        if (b == 0) {                       // 最小化：底部短横线
            fb_fill_rect(cx - 5, cy + 2, 11, 2, t->btn_glyph);
        } else if (b == 1) {                // 最大化：空心方框
            fb_draw_rect(cx - 5, cy - 5, 11, 11, t->btn_glyph);
        } else {                            // 关闭：✕
            for (int i = -4; i <= 4; i++) {
                fb_putpixel(cx + i, cy + i, t->btn_glyph);
                fb_putpixel(cx - i, cy + i, t->btn_glyph);
            }
        }
    }
    if (!g_title_btn_logged) {
        g_title_btn_logged = true;
        dbg64_str("[UI] title btn min/max/close draw ok");
        dbg64_nl();
    }
}
// （旧的 Window* 版本 draw_title_buttons 已删：装饰统一走下面的 rect 版，
//   避免"两份按钮绘制"漂移；handle_mouse_press 的点击判定几何没变。）

// ==================== ★ v0.11.1：窗口装饰的**单一真源** ====================
// 同一份装饰同时服务两条合成路：
//   ① 内核窗口：本文件的 draw_window() 调它（几何 = Window::x/y/w/h）；
//   ② ring3 的 wl_surface 窗口：kernel/wl64.cpp 在合成时调它（几何 = surface 的屏幕矩形）。
// 拆成"前半 / 后半"是因为客户区内容必须画在两者之间（前半画标题栏与阴影，客户区内容，
// 后半描 1px 玻璃边框 + 四角圆角裁切）。
// ★ 两个函数都是**逐像素确定**的（同一像素画两次结果相同），所以 wl64 那条路可以按遮挡
//   把窗口切成若干子矩形、逐块设 clip 反复调用它们 —— 不会出现叠色。
void gui64_deco_frame64(int x, int y, int w, int h, const char* title, int active, int icon_kind) {
    const Theme64Tokens* t = theme64_tokens64();
    // 1) 双层浅阴影（预生成 alpha mask，按 w/h/r 缓存复用）
    gfx64_shadow64(x, y, w, h, THEME64_R_WINDOW, t);
    // 2) 标题栏玻璃：**只铺标题栏那条**（内容层区域模糊 r=12；整窗面积铺会把每帧开销拉到卡住
    //    看门狗的程度 —— 实测 7 个窗口时 5s 超时 PANIC）。
    const uint32_t tb = active ? t->title_bg : t->title_bg_ina;
    // ★ v0.11.6：改用"只有上面两角是弧"的版本 —— 旧调用（四角圆角）会把 r 夹到 h/2，
    //   标题带左右各成一个 180° 半圆端帽（用户点名的渲染 bug）。语义不变：还是一整条玻璃。
    gfx64_glass_top64(x, y, w, DECO_H + 2, THEME64_R_WINDOW, 1, tb, THEME64_A_TITLE, t);
    // 3) 应用图标（★ v0.11.4）：图标包 kind > 0 才画；画成了标题文字才右移。
    //    槽位与 wm.c 的 wm_deco_frame 逐像素同一把尺子：图标 16x16 @ (x+6, y+BORDER+4)，
    //    文字左边界 = x+26。没图标时文字仍在 x+8（老口径，验收判据不变）。
    const int ty = y + BORDER + (TITLE_H - 14) / 2;
    int tx = x + 8;
    if (icon_kind > 0 &&
        icons64_draw_kind64(icon_kind, x + 6, y + BORDER + 4, 16,
                            icons64_app_color64(icon_kind), 255) == 0) {
        tx = x + 26;
    }
    // ★ v0.12.13（UI 打磨 · 焦点线索）：标题栏与客户区之间补一条 1px 分隔线。
    //   原来两者之间什么都没有 —— 标题栏玻璃直接压在内容上，观感"糊成一片"、
    //   而且看不出哪个窗口是活动的（v0.12.10 把焦点做成"指针按下才迁移"之后更需要这个线索）。
    //   线画在标题带的**最后一行**（y + DECO_H - 1，仍在客户区之外），
    //   所以不会被客户区内容覆盖，也不需要改任何 clip；两端各留 6px 避开圆角。
    {
        const int sy = y + DECO_H - 1;
        const uint32_t lc = active ? t->accent : t->win_frame;
        const int la = active ? 130 : 70;
        for (int i = BORDER + 6; i < w - BORDER - 6; i++)
            gfx64_blend64(x + i, sy, lc, la);
    }
    text_ttf(tx, ty, (title && title[0]) ? title : "", t->title_txt);
    // 4) 三个按钮（简化绘制：三条横线/方块；关闭按钮红底）
    draw_title_buttons_rect64(x, y, w);
}
void gui64_deco_edge64(int x, int y, int w, int h) {
    const Theme64Tokens* t = theme64_tokens64();
    // 1) 整窗 1px 玻璃边框（1px 半透明白/黑 = 玻璃厚度与高光边缘）
    gfx64_stroke_round64(x, y, w, h, THEME64_R_WINDOW, t->win_frame, THEME64_A_BORDER);
    // 2) 圆角裁切：客户区是方形，把 4 个角"圆角外"的像素用模糊壁纸采样补回（= 玻璃圆角）
    // ★ v0.12.8：**四个角全切**（mask=0b1111）。v0.11.6 曾只切上面两角（0b0011），
    //   结果是"上两角圆、下两角方"——用户点名的视觉毒瘤：底角外还留着窗口底色，
    //   1px 玻璃描边却在里面画成圆弧，看着就是"白边全是直线 + 底角是空的"。
    //   覆盖率表 cov_table64(r) 逐像素确定，四角与上面两角**同一把尺子**，所以不会出现
    //   端帽/半圆之类的畸变（那个坑在标题栏玻璃 gfx64_glass_top64 里，与此处无关）。
    gfx64_corner_cut_mask64(x, y, w, h, THEME64_R_WINDOW, 0xF, 0);
}
// 装饰占掉的高度（标题栏 24 + 上边框 1）：客户区内容从这一行往下才有意义。
int gui64_deco_h64() { return DECO_H; }

// ★ P5 防回归断言（内核侧）：应用自绘**之后**，客户区不能是一片 client_bg（= 应用什么都没画）。
//   两个成因（详见交付报告）：
//     1) gui64 的 render() 提交后没清 g_dirty_any -> 每帧整屏重绘；
//     2) settings64 的 set_draw() 把"实际绘制"关在 if (cw/ch 变化) 里 -> 不带尺寸变化的重绘
//        只铺 client_bg。
//   这里只对内容型应用（设置）取 4 个角（客户区四角都恰好等于 client_bg 才算"空白"，
//   所以不会因为某个角本来就是底色而误报）；命中时打一行自动验收可以 grep 的失败行：
//     [GUI64] app blank app=5 c=15790320 client=898x594 (client_bg fill only; app painted nothing)
static void check_app_painted64(const Window* w) {
    if (!w || w->app_id != 5 /*APP_ID_SETTINGS*/) return;
    if (w->client_w < 320 || w->client_h < 200) return;
    const uint32_t bg = theme64_tokens64()->client_bg & 0xFFFFFFu;
    const int x0 = w->client_x, y0 = w->client_y;
    const int x1 = x0 + w->client_w - 8, y1 = y0 + w->client_h - 8;
    const uint32_t p0 = fb_get_pixel(x0 + 8, y0 + 8) & 0xFFFFFFu;
    const uint32_t p1 = fb_get_pixel(x0 + 8, y1) & 0xFFFFFFu;
    const uint32_t p2 = fb_get_pixel(x1, y0 + 8) & 0xFFFFFFu;
    const uint32_t p3 = fb_get_pixel(x1, y1) & 0xFFFFFFu;
    if (p0 != bg || p1 != bg || p2 != bg || p3 != bg) return;
    dbg64_line_begin64();
    dbg64_str("[GUI64] app blank app=");
    dbg64_dec((uint64_t)w->app_id);
    dbg64_str(" c=");
    dbg64_dec((uint64_t)p0);
    dbg64_str(" client=");
    dbg64_dec((uint64_t)w->client_w);
    dbg64_str("x");
    dbg64_dec((uint64_t)w->client_h);
    dbg64_str(" (client_bg fill only; app painted nothing)");
    dbg64_nl();
    dbg64_line_end64();
}
// 窗口外观（本批改版）：大圆角 14（Token）+ 双层浅阴影 + 标题栏毛玻璃(内容层 12 模糊缓存) +
// 1px 玻璃边框。**几何完全不变**：边框 1px、标题栏 24、客户区偏移与老实现逐像素一致，
// 所以所有应用布局与老验收（标题栏三按钮/客户区几何）都不受影响。
static void draw_window(Window* w) {
    // ★ v0.11.1：装饰全部走共享真源（gui64_deco_frame64 / gui64_deco_edge64），
    //   这样 ring3 的 wl_surface 窗口（kernel/wl64.cpp）与内核窗口**逐像素同一套外观**。
    const Theme64Tokens* t = theme64_tokens64();
    gui64_deco_frame64(w->x, w->y, w->w, w->h, w->title, w->active,
                       dock_app_icon_of64(w->app_id, nullptr));   // ★ v0.11.4：标题栏应用图标
    // 客户区底色 + 应用内容（内容卡片：不透明底，老验收依赖 240,240,240）
    fb_fill_rect(w->client_x, w->client_y, w->client_w, w->client_h, t->client_bg);
    if (w->draw) {
        fb_set_clip(w->client_x, w->client_y, w->client_w, w->client_h);
        const uint64_t t0 = rdtsc64();
        w->draw(w);
        check_app_painted64(w);      // ★ P5 防回归：应用画完之后不能是一片 client_bg
        w->cpu_cycles += rdtsc64() - t0;
        fb_reset_clip();
    }
    // 整窗 1px 玻璃边框 + 圆角裁切（后半段装饰）
    gui64_deco_edge64(w->x, w->y, w->w, w->h);
}
// 老 32px 任务栏已在批次"Windows 11 现代外观"里被 draw_dock()（Dock 栏 + 右下时钟玻璃片）取代；
// 这里保留这条注释作为考古标记：时钟 [UI] clock text= 打点与窗口按钮语义都迁到了 draw_dock/dock_press64。
// ★ 缺陷 1（新 GUI 替换旧 GUI）：老开始菜单的**条目表 / 几何 / 绘制**（menu_zh/menu_en/MENU_* /
//   draw_menu）整体删除。Win 键与 Dock 开始按钮 → startmenu64 的新开始菜单；老菜单的
//   app 入口（终端…关机）现在由 startmenu64 的固定网格 / 搜索 / 电源菜单提供。

// 光标：按 input.cpp 里的形状状态画不同指针（箭头 / 文本 I 形 / 转圈 / 四向 + 对角缩放）
static void cur_px64(int x, int y, uint32_t c) { fb_putpixel(x, y, c); }
static void cur_line64(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = x1 - x0, dy = y1 - y0;
    const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    const int n = (ax > ay ? ax : ay) + 1;
    for (int i = 0; i < n; i++) {
        const int x = n > 1 ? x0 + dx * i / (n - 1) : x0;
        const int y = n > 1 ? y0 + dy * i / (n - 1) : y0;
        cur_px64(x, y, c);
    }
}
// ★ v0.11.3：Ring 3 合成器在跑时**指针归它画**（单一写者）。为什么必须让出：
//   合成器每收到一个输入事件就会把自己那块窗口重画一遍（user/wm/wm.c ⑪ -> wm_paint_rect），
//   而软件光标是先画进后备缓冲的 —— 谁后画谁留下。实测（本批取证）：
//   悬停在图片查看器上时 `perf cur=638,398` 位置**一个指针像素都没有**
//   （(638,398) 在图片纯蓝里，16x16 箭头被合成器整块抹掉）——
//   用户看到的就是"鼠标悬停变成透明窟窿"。改由合成器自己画（wm_ptr_paint）之后，
//   指针永远是它那一帧的最上层；内核这层必须停手，否则两把箭头同时出现。
//   没有合成器时（内核 GUI 正常桌面）走下面的老路径，一个像素不变。
extern int wl64_composer_pid64() __attribute__((weak));
extern int wl64_composite_all64() __attribute__((weak));   // ★ v0.12.12：无合成器时的常驻合成
// ★ v0.14.2 第十八批：render() 窗口层画完之后，把与脏区相交的 ring3 surface 重贴回来。
extern uint32_t wl64_replay_dirty64(int x0, int y0, int x1, int y1) __attribute__((weak));
static void draw_cursor(void) {
    if (wl64_composer_pid64 && wl64_composer_pid64() != 0) {
        static int skip_logged = 0;
        if (skip_logged < 2) {
            skip_logged++;
            dbg64_line_begin64();
            dbg64_str("[GUI64] cursor skip (ring3 composer owns pointer) pid=");
            dbg64_dec((uint64_t)wl64_composer_pid64());
            dbg64_nl();
            dbg64_line_end64();
        }
        return;
    }
    // ★ v0.5.5：硬件光标平面接管时**不再画软件光标**（否则两层叠加：设备那层在扫描出画面的
    //   最后一步叠加，软件这层会留在后备缓冲里，两把箭头同时出现）。
    //   这条打点是验收的证据链：`software-skip` 出现 = 屏幕上的光标不可能是软件画的，
    //   配合 `[VGPU] cursor on` / `cursor move … dev=1` 就构成"设备真的在画"的完整链条。
    if (vgpu64_cursor_on64()) {
        static int skip_logged = 0;
        if (skip_logged < 3) {
            skip_logged++;
            dbg64_line_begin64();
            dbg64_str("[VGPU] cursor software-skip (hardware plane owns the pointer) n=");
            dbg64_dec((uint64_t)skip_logged);
            dbg64_nl();
            dbg64_line_end64();
        }
        return;
    }
    // ★ 标准箭头位图（16 行）：X = 深色描边、'.' = 白色填充、空格 = 透明。
    //   踩过的坑：这里原先是 **19 行**，row16..18（"X......X"/"X.......X"/"X........X"）是把
    //   row7..9 又抄了一遍 —— 于是箭头底部多出一块与三角**不相连**的白块，屏幕上就是
    //   "鼠标箭头渲染不对/断了一截"。箭头只能到 row15 为止。
    static const char* cur[] = {
        "X          ", "XX         ", "X.X        ", "X..X       ", "X...X      ",
        "X....X     ", "X.....X    ", "X......X   ", "X.......X  ", "X........X ",
        "X.....XXXXX", "X..X..X    ", "X.X.X..X   ", "XX..X..X   ", "X....X..X  ",
        "X.....X..X "
    };
    const uint32_t black = rgb(0, 0, 0), white = rgb(255, 255, 255);
    const int shape = mouse_get_cursor64();
    if (shape == MOUSE_CUR_ARROW || shape == MOUSE_CUR_MOVE) {
        const int rows = 16;                     // ★ v0.5.19：19 -> 16（位图只有 16 行有内容）
        for (int j = 0; j < rows; j++) {
            const char* r = cur[j];
            for (int i = 0; r[i]; i++) {
                if (r[i] == ' ') break;
                // ★ v0.12.7：光标基准 = GUI64_CURSOR_HOT_X/Y（与拖拽幽灵同一个真源，见 gui64.h）。
                //   以前这里是裸的 g_cur_x + i / g_cur_y + j，幽灵那边写死 +14/+12 —— 两套基准，
                //   于是用户看到"小白框和真图标差 3cm"。现在两边只读同一组常量，改一处两边一起动。
                cur_px64(g_cur_x + GUI64_CURSOR_HOT_X + i, g_cur_y + GUI64_CURSOR_HOT_Y + j,
                         (r[i] == 'X') ? black : white);
            }
        }
        if (shape == MOUSE_CUR_MOVE) {          // 四向移动：箭头 + 十字
            cur_line64(g_cur_x + 16, g_cur_y + 2, g_cur_x + 16, g_cur_y + 14, black);
            cur_line64(g_cur_x + 12, g_cur_y + 8, g_cur_x + 20, g_cur_y + 8, black);
        }
        return;
    }
    if (shape == MOUSE_CUR_TEXT) {              // 文本 I 形
        const int x = g_cur_x + 6, y = g_cur_y + 2, h = 16;
        cur_line64(x, y, x, y + h, black);
        cur_line64(x - 3, y, x + 3, y, black);
        cur_line64(x - 3, y + h, x + 3, y + h, black);
        cur_line64(x + 1, y + 1, x + 1, y + h - 1, white);
        return;
    }
    if (shape == MOUSE_CUR_WAIT) {              // 转圈（缺口随帧转动）
        const int cx = g_cur_x + 8, cy = g_cur_y + 8;
        const int rot = (int)((ticks64() / 3) % 8);
        for (int a = 0; a < 8; a++) {
            if (a == rot) continue;
            const int ang = a * 45;
            const int dx = (ang == 0) ? 6 : (ang == 45 ? 4 : (ang == 90 ? 0 : (ang == 135 ? -4 : (ang == 180 ? -6 : (ang == 225 ? -4 : (ang == 270 ? 0 : 4))))));
            const int dy = (ang == 0) ? 0 : (ang == 45 ? 4 : (ang == 90 ? 6 : (ang == 135 ? 4 : (ang == 180 ? 0 : (ang == 225 ? -4 : (ang == 270 ? -6 : -4))))));
            cur_px64(cx + dx, cy + dy, black);
            if ((dx + dy) % 2 == 0) cur_px64(cx + dx, cy + dy - 1, white);
        }
        return;
    }
    // 缩放箭头：左右 / 上下 / 两条对角线
    const bool hz = (shape == MOUSE_CUR_H);
    const bool vt = (shape == MOUSE_CUR_V);
    const bool d1 = (shape == MOUSE_CUR_D1);
    const int cx = g_cur_x + 8, cy = g_cur_y + 8;
    for (int i = -7; i <= 7; i++) {
        if (hz || d1) cur_px64(cx + i, cy + i, black);
        if (hz) cur_px64(cx + i, cy, black);
        if (vt) cur_px64(cx, cy + i, black);
        if (!hz && !vt && !d1) cur_px64(cx + i, cy - i, black);
    }
    for (int i = 0; i < 4; i++) {
        if (hz) { cur_px64(cx - 7 + i, cy - i, black); cur_px64(cx - 7 + i, cy + i, black);
                  cur_px64(cx + 7 - i, cy - i, black); cur_px64(cx + 7 - i, cy + i, black); }
        if (vt) { cur_px64(cx - i, cy - 7 + i, black); cur_px64(cx + i, cy - 7 + i, black);
                  cur_px64(cx - i, cy + 7 - i, black); cur_px64(cx + i, cy + 7 - i, black); }
        if (d1) { cur_px64(cx - 7 + i, cy - 7 + i, black); cur_px64(cx + 7 - i, cy + 7 - i, black); }
        if (!hz && !vt && !d1) { cur_px64(cx + 7 - i, cy - 7 + i, black); cur_px64(cx - 7 + i, cy + 7 - i, black); }
    }
    if (hz)  cur_line64(cx - 5, cy, cx + 5, cy, white);
    if (vt)  cur_line64(cx, cy - 5, cx, cy + 5, white);
    if (d1)  cur_line64(cx - 5, cy - 5, cx + 5, cy + 5, white);
    if (!hz && !vt && !d1) cur_line64(cx - 5, cy + 5, cx + 5, cy - 5, white);
}

// ★ v0.8.0 排查：render() 分段耗时（rdtsc）—— 每秒汇总成一行 [UI] rseg。
//   它只读 rdtsc（~30 周期），不改任何绘制结果；用来把"帧时间 490ms"
//   拆成 壁纸/阴影/窗口/Dock/开始菜单/其它/提交 七段。
static uint64_t g_rseg_cyc[7];
static uint32_t g_rseg_n;        // 本秒帧数
static uint64_t g_rseg_max;      // 本秒单帧最大总耗时（周期）
static uint64_t g_rseg_amax;     // 本秒单帧最大脏区面积（px）—— 证明脐块合并已消失
static inline void rseg64(int i, uint64_t* ts) {
    const uint64_t n = rdtsc64();
    g_rseg_cyc[i] += n - *ts;
    *ts = n;
}
// 全部图层按脏矩形裁剪重绘，然后只提交脏矩形
static void render(void) {
    const uint64_t t0 = rdtsc64();
    const int x0 = g_dirty_x0, y0 = g_dirty_y0, x1 = g_dirty_x1, y1 = g_dirty_y1;
    const int dw = x1 - x0, dh = y1 - y0;
    if (dw <= 0 || dh <= 0) { dirty_next64(); return; }

    uint64_t ts = rdtsc64();      // ★ v0.8.0 排查：分段计时起点
    fb_set_clip(x0, y0, dw, dh);
    draw_desktop_bg(x0, y0, x1, y1);
    draw_icons();
    // ★ P5：鼠标左键拖出的**玻璃选择框**（框内全透明、只有突出边缘；桌面层、窗口之下）
    desktopops64_selbox_draw64();
    rseg64(0, &ts);
    // Dock 双层阴影：脏区压到它的包围盒就补画（壁纸/图标已画完，窗口还没画 → 层次正确）
    {
        int bx, by, bw, bh;
        dock_shadow_box64(&bx, &by, &bw, &bh);
        if (!(bx >= x1 || by >= y1 || bx + bw <= x0 || by + bh <= y0)) draw_dock_shadow();
    }
    rseg64(1, &ts);
    // 窗口从底到顶画：先把 z 序反转
    Window* stack[MAX_WINS];
    int n = 0;
    for (Window* w = g_z; w && n < MAX_WINS; w = w->next) stack[n++] = w;
    for (int i = n - 1; i >= 0; i--) {
        Window* w = stack[i];
        if (!w->visible || w->minimized) continue;
        // ★ 参与判定扩到"窗口 + 阴影包围盒"：脏区落在窗口外的阴影里也要重画阴影（否则会被壁纸重绘抹掉）
        const int sp = THEME64_SH_F_BLUR * 2 + 4;
        if (w->x - sp >= x1 || w->y - sp >= y1 || w->x + w->w + sp <= x0 || w->y + w->h + sp + THEME64_SH_F_DY <= y0)
            continue;
        if (pop_active64() && g_pop_w == w) {
            int px = 0, py = 0, pw = 0, ph = 0;
            pop_geom64(w, &px, &py, &pw, &ph);
            const int sx = w->x, sy = w->y, sw = w->w, sh = w->h;
            w->x = px; w->y = py; w->w = pw; w->h = ph;
            recompute_client(w);
            draw_window(w);
            w->x = sx; w->y = sy; w->w = sw; w->h = sh;
            recompute_client(w);
        } else {
            draw_window(w);
        }
    }
    rseg64(2, &ts);
    // ★ v0.14.2 第十八批：ring3 surface **不是** gui64 的 Window —— 上面的 draw_window() 画不到它，
    //   而下面任何一次脏区重绘都会把壁纸铺到它身上（实测：按键/单击穿透桌面触发一次整屏重绘
    //   amax=1024000，窗口就永久回到壁纸）。所以窗口层画完之后，把与脏区相交的 surface 重贴回来。
    //   放在这里（而不是最后）是为了让 Dock/菜单/面板/拖拽幽灵/指针继续压在它上面。
    if (wl64_replay_dirty64) (void)wl64_replay_dirty64(x0, y0, x1, y1);
    fly_draw64();                // ★ P5：最小化飞向 Dock 的缩略图（窗口之上、Dock 之下）
    // ★ v0.8.0 修：Dock 面板 / 右下角时钟片都没和脏区相交就整段跳过。
    //   为什么：draw_dock() 会把 9 个图标 + 两块毛玻璃 + 两个阴影全重画一遍，只有落在裁剪框内的像素真正写进去；
    //   实测（[UI] rseg）一帧 35ms，而开始菜单开着时每帧还会多算上它。外扩 12/14px 是悬停放大(120%)、
    //   点击回弹(±10px)与 hover 底色(±4px) 的最大溢出量。
    if (rect_hit64(g_dock_x - 12, g_dock_y - 14, g_dock_w + 24, g_dock_h + 28) ||
        rect_hit64(g_dock_clock_x - 12, g_dock_y - 14, g_dock_clock_w + 24, g_dock_h + 28))
        draw_dock();                 // ★ 本批：Windows 11 风格 Dock（替换老 32px 任务栏）
    winlist_draw64();            // ★ P5：Dock 悬停窗口列表
    desktopops64_menu_draw64();  // ★ P5：桌面右键菜单
    rseg64(3, &ts);
    // ★ P2：开始菜单（窗口之上）→ 四个二级弹窗/设备 toast（更靠前）
    // ★ v0.8.0 修：开始菜单也是"整块重画"（实测一帧 sm=280ms，其中 ≈219 个字形）。
    //   脏区跟菜单框（含阴影 72px）+电源二级菜单（向上）都不相交时就不画。
    if (!startmenu64_is_open64() || sm_box_hit64()) startmenu64_draw64();
    dockmenu64_draw64();         // ★ v0.8.0：Dock/开始菜单图标的右键上下文菜单（最靠前）
    rseg64(4, &ts);
    // ★ 缺陷 P7a-11：指针必须画在**所有**面板之上（二级菜单/通知/音量/网络弹层原本盖住指针）。
    //   旧顺序是 startmenu -> draw_cursor -> panels，弹层覆盖光标区域时就把指针吞了。
    panels64_draw64();
    appload_busy_draw64();       // ★ C10：装载期"正在启动 <应用名>…"面板（面板之上、指针之下）
    // ★ v0.11.1：拖拽幽灵（explorer -> 桌面）。画在**所有窗口/面板之上、指针之下**：
    //   用户把文件从资源管理器拖到桌面上时，幽灵必须压过窗口与 Dock 才看得见。
    explorer64_drag_paint64();
    draw_cursor();               // ★ P5：按形状画指针（箭头/文本/转圈/缩放）
    rseg64(5, &ts);
    fb_reset_clip();
    if (!g_hold_flip_anim) fb_flip_region(x0, y0, dw, dh);   // ★ v0.9.3：过渡里整帧画完再统一提交
    rseg64(6, &ts);
    { const uint64_t tot = rdtsc64() - t0; if (tot > g_rseg_max) g_rseg_max = tot; g_rseg_n++;
      const uint64_t ar = (uint64_t)dw * (uint64_t)dh; if (ar > g_rseg_amax) g_rseg_amax = ar; }

    const uint64_t t1 = rdtsc64();
    g_busy_cycles += t1 - t0;
    g_total_cycles += t1 - t0 + 1;
    // ★ P5 回归修复：脏矩形**必须在提交后清掉**（上一轮接线版把这两行连同 g_frames++ 一起
    //   替换成了下面的 g_load_done 块 → g_dirty_any 永远为真 → 每帧都整屏重绘：
    //   壁纸重铺 + 每个窗口重铺 client_bg，而应用自己的重绘是有条件的（settings64 只在
    //   尺寸变化时画内容）→ 设置窗口内容每帧被抹成纯 240,240,240。见报告里的像素证据。）
    g_frames++;
    dirty_next64();      // ★ v0.8.0：还有待画块就接着画（下一轮主循环，中间照常处理输入）
    // ★ P7a-14：本帧的取证计数（重绘耗时之和 / 是否整屏重绘）—— 每秒汇总成一行 [UI] perf
    g_perf_rcyc += t1 - t0;
    g_perf_rn++;
    if ((int64_t)dw * dh >= (int64_t)g_screen_w * g_screen_h * 9 / 10) g_perf_full++;
    if (!g_load_done) {
        // ★ P5：窗口画完**两帧**才算"加载完"（保证至少一次光标判定能看到"加载中"，
        //   也保证转圈在慢机型上真的能被用户看到）
        g_load_paints++;
        if (g_load_paints >= 2) g_load_done = true;
    }
}

// ==================== ★ v0.9.3：登录 -> 桌面 的过渡（400ms / ease-out / delta_time）====================
// 用户需求原文（第二段）："总时长 400 毫秒（ease-out），登录层在前 200 毫秒内淡出并向上平移退场；
//   桌面层（壁纸、Dock、图标）从 1.05 缩小到 1.0 且透明度从 0 变为 1（与登录层退场重叠进行），
//   其中 Dock 和图标需延迟 100 毫秒再触发上浮和淡入。"
// 底层要求：① 不在动画里算模糊（模糊面用 gfx64_wall_blur64() 的**预算好**纹理，动画只做交叉混合）；
//   ② 所有图层在后台缓冲整帧画完 → **一次** fb_flip()（动画期间 render() 不提交局部矩形）。
// 时间轴：trans64.h 的统一状态机（delta_time 来自 RTC 校准的墙钟）。
static int g_desk_trans_logged = 0;

static inline uint32_t tgl64(uint32_t b, uint32_t f, int a) {
    const uint32_t ia = (uint32_t)(256 - a), au = (uint32_t)a;
    return 0xFF000000u |
           (((((f >> 16) & 0xFFu) * au + ((b >> 16) & 0xFFu) * ia) >> 8) << 16) |
           (((((f >> 8) & 0xFFu) * au + ((b >> 8) & 0xFFu) * ia) >> 8) << 8) |
            (((f & 0xFFu) * au + (b & 0xFFu) * ia) >> 8);
}

// 把"层"（snap，配一份纯背景 bg 用来区分 UI 像素）按 zoom/alpha/dy 合成到后备缓冲
static void trans_layer_blit64b(uint32_t* fb, int W, int H,
                                const uint32_t* snap, const uint32_t* bg,
                                int lx, int ly, int lw, int lh,
                                int dy, int zoom256, int a256) {
    if (!snap || !bg || a256 <= 0 || lw <= 0 || lh <= 0) return;
    if (zoom256 < 200) zoom256 = 200;
    const int dw = lw * zoom256 / 256, dh = lh * zoom256 / 256;
    const int x0 = lx + (lw - dw) / 2, y0 = ly + (lh - dh) / 2 + dy;
    const int a = a256 > 256 ? 256 : a256;
    for (int j = 0; j < dh; j++) {
        const int yy = y0 + j;
        if (yy < 0 || yy >= H) continue;
        const int sy = j * 256 / zoom256;
        if (sy < 0 || sy >= lh) continue;
        const uint32_t* srow = snap + (uint64_t)sy * lw;
        const uint32_t* brow = bg + (uint64_t)sy * lw;
        uint32_t* drow = fb + (uint64_t)yy * W;
        for (int i = 0; i < dw; i++) {
            const int xx = x0 + i;
            if (xx < 0 || xx >= W) continue;
            const int sx = i * 256 / zoom256;
            if (sx < 0 || sx >= lw) continue;
            const uint32_t sp = srow[sx];
            if (sp == brow[sx]) continue;              // 背景像素：不画（否则留下缩放补丁）
            drow[xx] = a >= 256 ? sp : tgl64(drow[xx], sp, a);
        }
    }
}

static void desktop_transition64(void) {
    int W = 0, H = 0;
    uint32_t* fb = fb_surface64(&W, &H);
    if (!fb || W <= 0 || H <= 0) return;
    const Theme64Tokens* th = theme64_tokens64();

    // ---- ① 预生成"桌面层"静态纹理：整屏画一遍（不提交）----
    g_hold_flip_anim = 1;
    fb_clear(th->desktop_base);
    gui64_invalidate();
    render();
    g_hold_flip_anim = 0;
    const uint64_t npx = (uint64_t)W * (uint64_t)H;
    uint32_t* desk = (uint32_t*)kmalloc_64(npx * 4u);
    if (!desk) { fb_clear(th->desktop_base); gui64_invalidate(); render(); return; }   // 分不到：硬切（如实降级）
    for (uint64_t i = 0; i < npx; i++) desk[i] = fb[i];

    // ---- ② 模糊面（预算好的）与登录层快照 ----
    int bw = 0, bh = 0;
    const uint32_t* blurw = gfx64_wall_blur64(&bw, &bh);
    if (!blurw || bw <= 0 || bh <= 0) { blurw = desk; bw = W; bh = H; }
    const uint32_t* lsnap = nullptr; const uint32_t* lbg = nullptr;
    int lx = 0, ly = 0, lw = 0, lh = 0;
    const int have_layer = locklogin64_layer64(&lsnap, &lbg, &lx, &ly, &lw, &lh);

    // ---- ③ Dock/图标 延迟层（延迟 100ms 后上浮 18px + 淡入）----
    int cx0 = g_dock_x - 18, cy0 = g_dock_y - 20;
    int cx1 = g_dock_x + g_dock_w + 18, cy1 = g_dock_y + g_dock_h + 26;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > W) cx1 = W;
    if (cy1 > H) cy1 = H;
    const int chrome_ok = (cx1 > cx0 && cy1 > cy0);

    Trans64 tr;
    trans64_begin(&tr, 400);
    const int DELAY_MS = 100, LOGIN_OUT_MS = 200;
    const int rps = tr.rps;
    int frames = 0, last_p = -1;
    for (;;) {
        const int p = trans64_p256(&tr);
        const int dt = trans64_dt_ms(&tr);
        if (p != last_p || frames == 0) {
            const int dz = 269 - (13 * p) / 256;       // 桌面层 1.05 -> 1.00
            const int da = p;                          // 桌面层透明度 0 -> 256
            const int blocks = (da > 0 && da < 256) ? 2 : 1;
            const int wc = W / 2, hc = H / 2;
            for (int y = 0; y < H; y += blocks) {
                int syb = (int)(((int64_t)(y - hc) * 256) / 269) + hc;
                if (syb < 0) syb = 0;
                if (syb >= bh) syb = bh - 1;
                int syd = (int)(((int64_t)(y - hc) * 256) / dz) + hc;
                if (syd < 0) syd = 0;
                if (syd >= H) syd = H - 1;
                const uint32_t* brow = blurw + (uint64_t)syb * bw;
                const uint32_t* drow = desk + (uint64_t)syd * W;
                for (int x = 0; x < W; x += blocks) {
                    int sxb = (int)(((int64_t)(x - wc) * 256) / 269) + wc;
                    if (sxb < 0) sxb = 0;
                    if (sxb >= bw) sxb = bw - 1;
                    int sxd = (int)(((int64_t)(x - wc) * 256) / dz) + wc;
                    if (sxd < 0) sxd = 0;
                    if (sxd >= W) sxd = W - 1;
                    const uint32_t c = (da >= 256) ? drow[sxd] : tgl64(brow[sxb], drow[sxd], da);
                    for (int j = 0; j < blocks && y + j < H; j++) {
                        uint32_t* o = fb + (uint64_t)(y + j) * W;
                        for (int i = 0; i < blocks && x + i < W; i++) o[x + i] = c;
                    }
                }
            }
            // Dock/图标：延迟 100ms，上浮 18px -> 0 并淡入
            if (chrome_ok && dt >= DELAY_MS) {
                int cp = (dt - DELAY_MS) * 256 / (400 - DELAY_MS);
                if (cp > 256) cp = 256;
                const int dy = 18 - (18 * cp) / 256;
                for (int y = cy0; y < cy1; y++) {
                    const int sy = y - dy;
                    if (sy < cy0 || sy >= cy1) continue;
                    const uint32_t* srow = desk + (uint64_t)sy * W;
                    uint32_t* drow = fb + (uint64_t)y * W;
                    for (int x = cx0; x < cx1; x++) {
                        const uint32_t sp = srow[x];
                        drow[x] = (cp >= 256) ? sp : tgl64(drow[x], sp, cp);
                    }
                }
            }
            // 登录层：前 200ms 淡出 + 向上平移 24px
            if (have_layer && dt < LOGIN_OUT_MS) {
                int outp = dt * 256 / LOGIN_OUT_MS;
                if (outp > 256) outp = 256;
                trans_layer_blit64b(fb, W, H, lsnap, lbg, lx, ly, lw, lh, -(24 * outp) / 256, 256, 256 - outp);
            }
    // ★★ v0.12.12（用户实机报的"加载了但没弹窗"）：没有 Ring3 合成器时，把活着的客户
    //   surface 在本帧**最后一次**提交之前重新贴一遍 —— 否则这一帧的脏矩形重绘会把
    //   浏览器/看图器的窗口盖回壁纸（它们的 paint 循环还在刷，屏幕上却没有窗口）。
    if (wl64_composite_all64 && !(wl64_composer_pid64 && wl64_composer_pid64()))
        (void)wl64_composite_all64();
            fb_flip();                                  // ★ 整帧一次提交（不撕裂）
            frames++;
            last_p = p;
        }
        if (trans64_done(&tr) && p >= 256) break;
        panic64_watchdog_kick64();
        __asm__ volatile("pause");
    }
    kfree_64(desk);
    const int wall_ms = trans64_dt_ms(&tr);
    if (!g_desk_trans_logged) {
        g_desk_trans_logged = 1;
        dbg64_line_begin64();
        dbg64_str("[GUI64] trans seg=login2desk target_ms=400 wall_ms=");
        dbg64_dec((uint64_t)wall_ms);
        dbg64_str(" rps=");
        dbg64_dec((uint64_t)rps);
        dbg64_str(" frames=");
        dbg64_dec((uint64_t)frames);
        dbg64_str(" layers=desk(zoom 105..100 alpha 0..256)+chrome(delay_ms=100 up_px=18)+login(fade_ms=200 up_px=24)");
        dbg64_str(" login_layer=");
        dbg64_dec((uint64_t)have_layer);
        dbg64_str(" flip=full1x (double-buffered; no partial submit)");
        dbg64_nl();
        dbg64_line_end64();
    }
    // 收尾：画一帧"真实"桌面（与原路径逐像素一致）
    fb_clear(th->desktop_base);
    gui64_invalidate();
    render();
}

// ==================== 内置轻量窗口 ====================
static Window* g_mon_win = nullptr;
static void mon_draw(Window* w) {
    const int x = w->client_x + 12;
    int y = w->client_y + 10;
    const int lh = 20;
    char buf[80];
    // 小工具：把十进制写进 buf
    struct L {
        static int u(char* b, uint64_t v) {
            char t[24]; int n = 0;
            if (v == 0) t[n++] = '0';
            while (v) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
            int k = 0;
            while (n) b[k++] = t[--n];
            b[k] = 0;
            return k;
        }
        static int s(char* b, const char* s) { int k = 0; while (s[k]) { b[k] = s[k]; k++; } b[k] = 0; return k; }
        static int cat(char* b, const char* s) { int k = 0; while (b[k]) k++; while (*s) b[k++] = *s++; b[k] = 0; return k; }
    };
    text_ttf(x, y, gui64_tr("System Monitor (live)", "系统监视器（实时）"), rgb(0, 60, 120));
    y += lh + 6;

    // CPU 行
    L::s(buf, gui64_tr("Shell busy : ", "外壳忙占比 : "));
    L::u(buf + 14, g_busy_pct);
    L::cat(buf, "%    ");
    L::cat(buf, gui64_tr("FPS ", "帧率 "));
    { char t[8]; L::u(t, g_fps); L::cat(buf, t); }
    text_ttf(x, y, buf, rgb(40, 40, 40));
    y += lh;

    // 中断 / tick
    L::s(buf, gui64_tr("IRQs ", "中断总数 "));
    { char t[24]; L::u(t, g_irq_total64); L::cat(buf, t); L::cat(buf, "   ticks "); L::u(t, (uint64_t)ticks64()); L::cat(buf, t); }
    text_ttf(x, y, buf, rgb(40, 40, 40));   // ★ P5 回归修复：接线版漏掉了这一行 + y += lh（内容少画一行）
    y += lh;

    // 内存
    uint64_t total_kb = 0, free_kb = 0, heap_kb = 0;
    mem_info_64(&total_kb, &free_kb, &heap_kb);
    L::s(buf, gui64_tr("RAM total ", "物理内存 "));
    { char t[24]; L::u(t, mem_total_ram_64() / (1024 * 1024)); L::cat(buf, t); L::cat(buf, " MB"); }
    text_ttf(x, y, buf, rgb(40, 40, 40));
    y += lh;
    L::s(buf, gui64_tr("Page pool ", "页池 "));
    { char t[24];
      L::u(t, free_kb / 1024); L::cat(buf, t); L::cat(buf, " / ");
      L::u(t, total_kb / 1024); L::cat(buf, t); L::cat(buf, " MB free"); }
    text_ttf(x, y, buf, rgb(40, 40, 40));
    y += lh;
    L::s(buf, gui64_tr("Kernel heap ", "内核堆 "));
    { char t[24]; L::u(t, heap_used_64() / 1024); L::cat(buf, t); L::cat(buf, " / ");
      L::u(t, heap_total_64() / 1024); L::cat(buf, t); L::cat(buf, " KB"); }
    text_ttf(x, y, buf, rgb(40, 40, 40));
    y += lh + 4;

    // 按 owner 的内存占用（条状）
    text_ttf(x, y, gui64_tr("Heap by owner:", "堆归属明细："), rgb(0, 60, 120));
    y += lh;
    for (int i = 0; i < MEM_OWNER_COUNT_64; i++) {
        const uint64_t b = mem_owner_bytes_64(i);
        if (b == 0) continue;
        L::s(buf, mem_owner_name_64(i));
        L::cat(buf, " ");
        { char t[24]; L::u(t, b / 1024); L::cat(buf, t); L::cat(buf, " KB"); }
        text_ttf(x + 8, y, buf, rgb(60, 60, 60));
        y += lh - 4;
    }
    // 窗口数
    L::s(buf, gui64_tr("Windows: ", "窗口数："));
    { char t[8]; L::u(t, (uint64_t)gui64_window_count()); L::cat(buf, t); }
    text_ttf(x, y + 4, buf, rgb(40, 40, 40));
}
void app_monitor_open64() {
    if (gui64_window_alive(g_mon_win)) { gui64_set_active(g_mon_win); return; }
    g_mon_win = gui64_create_window(gui64_tr("System Monitor", "系统监视器"),
                                    150, 90, 420, 340, mon_draw, nullptr, nullptr, APP_ID_MONITOR);
    if (!g_mon_win) return;
    gui64_set_min_size(g_mon_win, 340, 260);
    dbg64_str("[APP] monitor opened");
    dbg64_nl();
}
void app_monitor_reset64() {
    if (gui64_window_alive(g_mon_win)) gui64_destroy_window(g_mon_win);
    g_mon_win = nullptr;
    dbg64_str("[APP] monitor reset");
    dbg64_nl();
}

// ==================== 我的电脑 / 文件资源管理器（转调 kernel/explorer64.cpp）====================
// 本轮把 32 位风格的"静态统计页"换成了真正的 Win10 风格文件管理器（此电脑 + 盘内导航）。
// 外壳这里只保留**钩子**：窗口本身、导航状态机、绘制与交互都在 kernel/explorer64.cpp，
// 理由见 kernel/explorer64.h 顶部（避免把 gui64.cpp 撑成第二个 32 位 gui.cpp）。
// 注意："[APP] mypc opened" / "[APP] mypc closed" 这两行由 explorer64 打印（历史断言依赖）。
void app_mypc_open64() {
    // ★ 第三十八批（P3）：explorer 搬 ring-3 —— 入口按**注册表 exec** 分派（唯一开关 = kernel/app64.cpp 的
    //   APP_ID_MYPC 那一行）：exec 以 '/' 开头（出厂 = /bin/explorer.elf）-> 起 ring-3 进程（与 recycle/calc 同一套
    //   appload_push）；否则（builtin:mypc = 单变量反向对照）-> 内核 explorer64_open64()（共存期）。
    //   `[APP] mypc opened` 打点两边各自照原格式打（ring-3 应用自己打）。
    //   所有入口（桌面图标双击 / 右键「打开」/ Dock / 开始菜单 / 会话恢复 / builtin:mypc 分派）都走这里。
    const int n = app64_registry_count64();
    for (int i = 0; i < n; i++) {
        if (app64_reg_id64(i) == APP_ID_MYPC) {
            const char* ex = app64_reg_exec64(i);
            if (ex && ex[0] == '/') { (void)app_launch_exec64(ex, "mypc"); return; }
            break;
        }
    }
    explorer64_open64();
}

static Window* g_about_win = nullptr;
static void about_draw(Window* w) {
    const int x = w->client_x + 14;
    int y = w->client_y + 12;
    const int lh = 22;
    text_ttf(x, y, "VimtuOS 64-bit", rgb(0, 60, 120)); y += lh + 4;
    text_ttf(x, y, gui64_tr("Pure x86_64 long mode kernel, hand-written.",
                            "纯 x86_64 长模式内核，全手写。"), rgb(40, 40, 40)); y += lh;
    {
        char buf[64]; int n = 0;
        const char* s = "build: clang++ -target x86_64-elf";
        while (s[n]) { buf[n] = s[n]; n++; }
        buf[n] = 0;
        text_ttf(x, y, buf, rgb(90, 90, 90)); y += lh - 4;
    }
    text_ttf(x, y, gui64_tr("Boot: BIOS El Torito / hybrid USB / UEFI",
                            "引导：BIOS 光盘 / U 盘 hybrid / UEFI"), rgb(90, 90, 90)); y += lh;
    text_ttf(x, y, gui64_tr("Desktop: ported apps (mines/calc/term/settings/tmgr)",
                            "桌面：已移植应用（扫雷/计算器/终端/设置/任务管理器）"), rgb(90, 90, 90)); y += lh + 6;
    {
        char buf[64]; int n = 0;
        const char* s = "RAM ";
        while (s[n]) { buf[n] = s[n]; n++; }
        uint64_t mb = mem_total_ram_64() / (1024 * 1024);
        char t[24]; int k = 0;
        if (mb == 0) t[k++] = '0';
        while (mb) { t[k++] = (char)('0' + (mb % 10)); mb /= 10; }
        while (k) buf[n++] = t[--k];
        buf[n++] = ' '; buf[n++] = 'M'; buf[n++] = 'B'; buf[n] = 0;
        text_ttf(x, y, buf, rgb(40, 40, 40));
    }
}
void app_about_open64() {
    if (gui64_window_alive(g_about_win)) { gui64_set_active(g_about_win); return; }
    g_about_win = gui64_create_window(gui64_tr("About VimtuOS", "关于 VimtuOS"),
                                      200, 100, 400, 260, about_draw, nullptr, nullptr, APP_ID_ABOUT);
    if (g_about_win) gui64_set_min_size(g_about_win, 320, 220);
    dbg64_str("[APP] about opened");
    dbg64_nl();
}

// ★ P5：回收站窗口整个搬到 desktopops64.cpp（内容/恢复/永久删除+二次确认/空状态都在那里）；
// 这里保留 app_recycle_open64 这个应用契约入口（[APP] recycle opened 打点也在那边打）。
// ★ 第三十一批：回收站窗口搬 ring-3 —— 入口按**注册表 exec** 分派（唯一开关 = kernel/app64.cpp 的
//   APP_ID_RECYCLE 那一行）：exec 以 '/' 开头（出厂 = /bin/recycle.elf）-> 起 ring-3 进程（与
//   calc/notepad 同一套 appload_push）；否则（builtin:recycle = 单变量反向对照）-> 原来的内核窗口。
//   `[APP] recycle opened` 打点两边各自照原格式打（ring-3 应用自己打）。
//   所有入口（桌面图标双击 / 右键「打开」/ Dock / 开始菜单 / 会话恢复 / builtin:recycle 分派）都走这里。
void app_recycle_open64() {
    const int n = app64_registry_count64();
    for (int i = 0; i < n; i++) {
        if (app64_reg_id64(i) == APP_ID_RECYCLE) {
            const char* ex = app64_reg_exec64(i);
            if (ex && ex[0] == '/') { (void)app_launch_exec64(ex, "recycle"); return; }
            break;
        }
    }
    desktopops64_recycle_open64();
}

// ==================== ★ 应用注册表启动入口（开始菜单 / 桌面快捷方式共用）====================
// 谁调用：startmenu64（固定格/全部应用列表/搜索结果）与 desktopops64（双击/右键打开）。
// 分派（见 kernel/app64.h 的注册表说明）：
//   * "builtin:<短名>" -> 既有窗口应用契约入口（app_*_open64），与其它入口行为一致；
//   * "/..." 且文件头是 ELF   -> **真进程**（proc64 create + start_elf；GUI 不等它，pid 进日志）；
//   * "/..." 且文件头是 VAP64 -> app64_launch64（平铺代码段进 ring3；同步跑完，rc 进日志）；
//   * 其它 / 文件不在          -> 如实失败并打点（绝不假装成功）。
static int la_eq64(const char* a, const char* b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i] ? 1 : 0;
}
// ==================== ★ v0.5.7：应用装载从 GUI 帧线程挪到独立内核任务 ====================
// 真缺陷（实测，用户报"点了浏览器/办公套件/编辑器不弹窗、没有界面"）：
//   `app_launch_exec64` 原来在 **GUI 帧线程里同步**调 proc64_start_elf64 装载 ELF。点浏览器时串口原文：
//       [PROC64] create pid=27 name=app ...
//       [WD64] watchdog fire stale=5200ms timeout=5000ms
//       [PANIC64] stop=WATCHDOG_TIMEOUT detail=0000000000001450 state=RUNNING
//   也就是**装载那 5.2 秒里 GUI 一帧都画不出来、一次都没喂狗** -> 看门狗把系统打成蓝屏，
//   之后所有点击当然都没反应。用户看到的现象就是"没有 UI、点了不弹窗"。
//   为什么 shell 里的 `run /bin/browser` 没这个问题：shell 是**另一个任务**，GUI 帧在并行跑并喂狗。
// 修法：launch 只把"要启动什么"放进单槽队列，由 **appload 内核任务**在帧外做 create+load；
//   GUI 帧立刻返回继续渲染/喂狗。装载完新进程进 READY，下一帧就被 GUI 正常服务。
//   顺带把真实装载耗时打进串口（`load_ms=`），以后性能回归有数可查。
int  task_create64(const char* name, void (*entry)(void*), void* arg);   // kernel/task64.h
void task_sleep64(uint32_t ms);
#define APPLOAD_VIA_MAX 24
// ★ v0.12.9：**队列深度 1 -> 4**。原来只有一个槽 + 一份 exec 字符串：
//   连点两下时第一个请求会被直接覆盖而且**无日志无错码**（多开偶发“没反应”的一个来源）。
//   现在是环形队列，队满时如实打 DROPPED。
#define APPLOAD_Q 4
static char g_aload_exec[APPLOAD_Q][PROC64_PATH_MAX];
static char g_aload_via[APPLOAD_Q][APPLOAD_VIA_MAX];
// ★ v0.14.0：每个队列项再带一个 **arg1**（程序收到的 argv[1]）。为什么：资源管理器双击是
//   `proc64_start_elf64_argv64(pid, path, av, 2)`（argv[1] = 文件绝对路径），而开始菜单/Dock
//   只有 exec —— /bin/viewer 没有 argv[1] 就一个窗口都不开（用户报的"点不开"）。这里把
//   **同一个** argv 通道补进来，装载口径与资源管理器那条完全一致。
static char g_aload_arg[APPLOAD_Q][PROC64_PATH_MAX];
static volatile int g_aload_head = 0;      // 哪一条在等（读）
static volatile int g_aload_tail = 0;      // 下一个空位（写）
static volatile int g_aload_pending = 0;   // 队列里的条数（持续跟踪，供诊断）
static int g_aload_task = -1;

static void appload_copy(char* d, const char* s, int cap) {
    int i = 0;
    if (!d || cap <= 0) return;
    if (s) { for (; i < cap - 1 && s[i]; i++) d[i] = s[i]; }
    d[i] = 0;
}

// ==================== ★ v0.14.0：appload 链路的**实机取证**打点 ====================
// 三行格式**勿改**（tests/clicklaunch64_test.py 与实机取证都按它 grep）：
//   [APPREG64] launch exec=<exec> via=<via> arg=<arg|-> isolate=<0|1> queued=<0|1> rc=<n>
//   [APPREG64] appload exec=<exec> pid=<n> kind=<elf|vap|builtin|fail> rc=<n> load_ms=<n> layout=<0|1> size=<bytes>
//   [APPREG64] appload FAILED exec=<exec> stage=<create|isolate|load> rc=<n> need=<bytes>
// 为什么要有这三行：/bin/browser 是 2.89 MB 的大映像，"点了没反应"可能是 create 失败 /
//   isolate 失败 / ELF 装载失败三种完全不同的原因；老打点把 launch 与装载结果挤在同一行，
//   "这一行没出现"根本分不出是哪一步 —— 现在一步一行。
// 字段口径（如实，不猜）：
//   * layout = proc64_isolate64()：1 = 每进程 CR3 的隔离布局生效，0 = 共享地址空间模式。
//     kernel/elf64.h 里没有"内存布局"查询入口，所以这里不假装给出 ELF 的段布局 —— 装载器自己
//     的真实口径看它的 `[ELF64] load … size=<n>` 行。
//   * size / need = 卷上该文件的字节数（vfs64_stat64 的真实值；stat 失败打 0，不猜）。
//   * rc = 失败码的**绝对值**（内核装载器返回 -1 -> rc=1），只用十进制打印。
static uint64_t appload_file_bytes64(const char* exec) {
    Vfs64Info64 info;
    if (!exec || !exec[0]) return 0;
    if (vfs64_stat64(exec, &info) != 0) return 0;
    return (uint64_t)info.size;
}

static void appload_failed_log64(const char* exec, const char* stage, int rc, uint64_t need) {
    dbg64_line_begin64();
    dbg64_str("[APPREG64] appload FAILED exec=");
    dbg64_str(exec ? exec : "?");
    dbg64_str(" stage=");
    dbg64_str(stage);
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(rc < 0 ? -rc : rc));
    dbg64_str(" need=");
    dbg64_dec(need);
    dbg64_nl();
    dbg64_line_end64();
}

// ==================== ★ C10：装载期可见反馈（右下角"正在启动 …"面板 + 转圈指针）====================
// 缺陷：点开始菜单/Dock 里的应用（尤其 2.89 MB 映像的 /bin/browser）后屏幕上**零反馈**，要等 ~17 s
//   才出窗口 —— g_aload_pending 有真值但没人画。这里在 appload_push 成功那一刻点亮面板 + 转圈指针，
//   队列清空（appload_task 看到 pending==0）时收掉。
// ★ 焦点**一个字都不碰**：仍然只在装载成功后由既有 ev64_focus_set64(pid,"appload") 设置。
// ★ 不新开定时器（点的相位按 g_ticks64 取模）、不每帧查盘（名字在 push 时拷进 64 B 静态缓冲）。
#define APPLOAD_BUSY_W64    248
#define APPLOAD_BUSY_H64    44
#define APPLOAD_BUSY_DOT64  24                 // 每 24 tick（96 ms）推进一格
// 补脏区的外扩量：p2ui_popup64 的双层浅阴影（远层 0/12/32）也会画到面板框外，
// 外扩不够就会在"收面板"时留下阴影残痕，或首次出现时阴影被裁掉一角。
#define APPLOAD_BUSY_PAD64  36
static volatile int g_aload_busy = 0;          // 1 = 面板在屏上（= 外壳正在装载）
static char     g_aload_busy_name[64];         // 面板文字用的程序名（push 时拷贝，绝不每帧查盘）
static char     g_aload_busy_exec[PROC64_PATH_MAX];   // busy end 打点用的 exec
static uint32_t g_aload_busy_t0 = 0;           // busy 起点 tick（busy end 的 ms）
static uint32_t g_aload_busy_dot = 0xFFFFFFFFu;// 上一帧的点相位（变了才补脏区）
static uint64_t g_appload_last_ms = 0;         // 最近一次成功的 load_ms（busy end 的 lats=）

static void appload_busy_geom64(int* x, int* y, int* w, int* h) {
    *w = APPLOAD_BUSY_W64;
    *h = APPLOAD_BUSY_H64;
    *x = g_screen_w - APPLOAD_BUSY_W64 - 18;                 // 右下角
    *y = g_screen_h - TASKBAR_H - APPLOAD_BUSY_H64 - 18;     // Dock 保留区（TASKBAR_H）之上
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
}

// ★ C10：四段打点（成功 rc=0 不打印 rc；失败多带 rc=<绝对值>）
static void appload_stage_log64(const char* stage, uint64_t t0, int rc, const char* exec) {
    dbg64_line_begin64();
    dbg64_str("[APPREG64] appload stage=");
    dbg64_str(stage ? stage : "?");
    dbg64_str(" ms=");
    dbg64_dec((uint64_t)(ticks64() - (uint32_t)t0) * (uint64_t)TICK_MS_64);
    if (rc != 0) {
        dbg64_str(" rc=");
        dbg64_dec((uint64_t)(rc < 0 ? -rc : rc));
    }
    dbg64_str(" exec=");
    dbg64_str(exec ? exec : "?");
    dbg64_nl();
    dbg64_line_end64();
}

static void appload_busy_begin64(const char* exec) {
    appload_copy(g_aload_busy_exec, exec, PROC64_PATH_MAX);
    const char* base = exec ? exec : "?";                    // 面板只显示程序名（exec 的最后一段）
    if (exec) for (const char* p = exec; *p; p++) if (*p == '/') base = p + 1;
    appload_copy(g_aload_busy_name, base, (int)sizeof(g_aload_busy_name));
    g_aload_busy_t0  = ticks64();
    g_aload_busy_dot = 0xFFFFFFFFu;
    g_aload_busy     = 1;
    {   // 让面板这一块立刻重画（不等鼠标动）
        int x = 0, y = 0, w = 0, h = 0;
        appload_busy_geom64(&x, &y, &w, &h);
        dirty_add(x - APPLOAD_BUSY_PAD64, y - APPLOAD_BUSY_PAD64,
                  w + 2 * APPLOAD_BUSY_PAD64, h + 2 * APPLOAD_BUSY_PAD64);
    }
    mouse_set_cursor64(MOUSE_CUR_WAIT);          // ★ 点完立刻看到"转圈"（不只在悬停时）
    g_cursor_shape = MOUSE_CUR_WAIT;             // 与外壳光标状态机对齐，免得下一帧被 hover 改写
    dbg64_line_begin64();
    dbg64_str("[APPREG64] busy begin exec=");
    dbg64_str(exec ? exec : "?");
    dbg64_str(" pending=");
    dbg64_dec((uint64_t)(g_aload_pending > 0 ? g_aload_pending : 0));
    dbg64_nl();
    dbg64_line_end64();
}

static void appload_busy_end64(void) {
    if (!g_aload_busy) return;
    g_aload_busy = 0;
    mouse_set_cursor64(MOUSE_CUR_ARROW);         // 恢复默认箭头（input.h 里没有 MOUSE_CUR_DEFAULT）
    g_cursor_shape = MOUSE_CUR_ARROW;
    {   // 面板那块交给下一帧重画（窗口/壁纸会把它盖回去）
        int x = 0, y = 0, w = 0, h = 0;
        appload_busy_geom64(&x, &y, &w, &h);
        dirty_add(x - APPLOAD_BUSY_PAD64, y - APPLOAD_BUSY_PAD64,
                  w + 2 * APPLOAD_BUSY_PAD64, h + 2 * APPLOAD_BUSY_PAD64);
    }
    dbg64_line_begin64();
    dbg64_str("[APPREG64] busy end exec=");
    dbg64_str(g_aload_busy_exec);
    dbg64_str(" ms=");
    dbg64_dec((uint64_t)(ticks64() - g_aload_busy_t0) * (uint64_t)TICK_MS_64);
    dbg64_str(" lats=");
    dbg64_dec(g_appload_last_ms);
    dbg64_nl();
    dbg64_line_end64();
}

// 每帧钩子：render() 里 panels64_draw64() 之后、draw_cursor() 之前调用（面板与指针之下、其它面板之上）
static void appload_busy_draw64(void) {
    if (!g_aload_busy) return;
    int x = 0, y = 0, w = 0, h = 0;
    appload_busy_geom64(&x, &y, &w, &h);
    const uint32_t ph = (uint32_t)((g_ticks64 / APPLOAD_BUSY_DOT64) & 3u);
    if (ph != g_aload_busy_dot) {                // 点推进一格 -> 只补这一块脏区（自驱动的动画）
        g_aload_busy_dot = ph;
        dirty_add(x - APPLOAD_BUSY_PAD64, y - APPLOAD_BUSY_PAD64,
                  w + 2 * APPLOAD_BUSY_PAD64, h + 2 * APPLOAD_BUSY_PAD64);
    }
    // 与本帧脏区不相交：整段跳过（像素结果不变）。判定用**含阴影**的外扩框。
    if (!rect_hit64(x - APPLOAD_BUSY_PAD64, y - APPLOAD_BUSY_PAD64,
                    w + 2 * APPLOAD_BUSY_PAD64, h + 2 * APPLOAD_BUSY_PAD64)) return;
    const Theme64Tokens* t = theme64_tokens64();
    p2ui_popup64(x, y, w, h, THEME64_POP_R_SMALL, THEME64_POP_R_SMALL, t, t->dock_bg,
                 t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    const uint32_t txt = t->dark ? t->text : rgb(24, 26, 32);
    char buf[96];
    int n = 0;
    const char* pre = gui64_tr("Starting ", "正在启动 ");
    for (int i = 0; pre[i] && n < (int)sizeof(buf) - 8; i++) buf[n++] = pre[i];
    const int npre = n;
    for (int i = 0; g_aload_busy_name[i] && n < (int)sizeof(buf) - 8; i++) buf[n++] = g_aload_busy_name[i];
    int namelen = n - npre;
    buf[npre + namelen] = 0;
    // 名字按**像素宽度**截断（右侧要给 4 个推进点留位），否则长程序名会画出面板外
    const int maxw = w - 28 - 46;
    while (namelen > 0 && p2ui_text_w64(buf) > maxw) {
        namelen--;
        while (namelen > 0 && ((unsigned char)buf[npre + namelen] & 0xC0) == 0x80) namelen--;
        buf[npre + namelen] = 0;
    }
    n = npre + namelen;
    buf[n++] = '.'; buf[n++] = '.'; buf[n++] = '.'; buf[n] = 0;
    p2ui_text64(x + 14, y + (h - p2ui_line_h64()) / 2, buf, txt);
    for (uint32_t i = 0; i < 4u; i++) {          // 推进的点：4 个，当前相位那个亮
        const int dx = x + w - 18 - (int)(3u - i) * 9;
        const uint32_t c = (i == ph) ? t->accent : t->text_dim;
        p2ui_fill_circle64(dx, y + h / 2, 3, c, (i == ph) ? 255 : 110);
    }
}

static void appload_task(void* arg) {
    (void)arg;
    for (;;) {
        if (!g_aload_pending) {
            appload_busy_end64();                    // ★ C10：队列清空 -> 收面板 + 恢复指针
            task_sleep64(2);
            continue;
        }
        char exec[PROC64_PATH_MAX];
        char arg1[PROC64_PATH_MAX];
        const int hd = g_aload_head;
        appload_copy(exec, g_aload_exec[hd], PROC64_PATH_MAX);
        appload_copy(arg1, g_aload_arg[hd], PROC64_PATH_MAX);
        g_aload_head = (hd + 1) % APPLOAD_Q;
        g_aload_pending--;
        const uint64_t need = appload_file_bytes64(exec);
        const uint64_t t0 = ticks64();
        // ★ C10：四段计时（tick 粒度 TICK_MS_64 = 4 ms）。每段一条打点，失败段多带 rc=<绝对值>；
        //   末尾再来一条 total。**执行顺序**沿用既有语义：isolate 必须在 create 之前（见下），
        //   所以打点顺序是 isolate -> create -> load -> focus（真实耗时顺序，不为了好看重排）。
        uint64_t tseg = t0;
        // ★ v0.14.0：**结构上对齐资源管理器那条路**（explorer64.cpp 的 exp_spawn64：
        //   先 proc64_isolate64()，再 create + start_elf_argv64）。为什么装载前要明确判一次：
        //   proc64_start_elf64_argv64 在共享地址空间模式下是**静默返回 -1**
        //   （proc64.cpp 的 `if (!g_isolate64) { p64_shared_note64(); return -1; }`），
        //   以前从 [APPREG64] 这边完全看不出是"没隔离"还是"映像装不上"。
        if (!proc64_isolate64()) {
            appload_stage_log64("isolate", tseg, 1, exec);
            appload_failed_log64(exec, "isolate", 1, need);
            continue;
        }
        appload_stage_log64("isolate", tseg, 0, exec);   // ★ C10 段 1：地址空间隔离
        tseg = ticks64();
        const int pid = proc64_create64("app", 0);
        if (pid <= 0) {
            appload_stage_log64("create", tseg, 1, exec);
            appload_failed_log64(exec, "create", 1, need);
            continue;
        }
        appload_stage_log64("create", tseg, 0, exec);    // ★ C10 段 2：进程对象
        tseg = ticks64();
        int rc;
        if (arg1[0]) {                                  // ★ 带 argv：与资源管理器同一装载口径
            const char* av[2];
            av[0] = exec;
            av[1] = arg1;
            rc = proc64_start_elf64_argv64(pid, exec, av, 2u);
        } else {
            rc = proc64_start_elf64(pid, exec);         // 老路：argc=1（argv={exec,nullptr}）
        }
        if (rc != 0) {
            if (proc64_find64(pid)) proc64_destroy64(pid);
            appload_stage_log64("load", tseg, rc, exec);
            appload_failed_log64(exec, "load", rc, need);
            continue;
        }
        appload_stage_log64("load", tseg, 0, exec);      // ★ C10 段 3：ELF 装载（最慢的一段）
        tseg = ticks64();
        // ★ v0.14.0：**装载成功即把键盘焦点交给这个新应用**。
        //   为什么在这里而不是"每个 surface 创建时"：一开始在 wl64 的 surface create 里设，
        //   结果是**合成器/后台服务**建窗也会抢焦点，焦点来回跳，实测 `version64_test` 直接
        //   "起桌面超时"、`viewer64_test` 掉到 126/134。加载器这条路径只对**用户刚点的那个应用**
        //   生效，语义正好是"新开的窗口拿键盘"，也不会碰内核/合成器的窗口。
        //   （对应缺陷：焦点原本只有"鼠标按下命中客户窗口"和"客户端自己 poll(FOCUS)"两条路，
        //     `/bin/browser` 从开始菜单起来后只有 surface create、没有 focus 行，用户打字没反应。）
        // ★ C10：**不动**这一行——焦点只在这里设置，busy 面板/转圈指针一个字都不碰焦点。
        ev64_focus_set64(pid, "appload");
        appload_stage_log64("focus", tseg, 0, exec);     // ★ C10 段 4：焦点交接
        const uint64_t dt = (ticks64() - t0) * (uint64_t)TICK_MS_64;
        g_appload_last_ms = dt;                          // ★ C10：busy end 的 lats=
        dbg64_line_begin64();
        dbg64_str("[APPREG64] appload exec=");
        dbg64_str(exec);
        dbg64_str(" pid=");
        dbg64_dec((uint64_t)pid);
        dbg64_str(" kind=elf rc=0 load_ms=");
        dbg64_dec(dt);
        dbg64_str(" layout=");
        dbg64_dec((uint64_t)(proc64_isolate64() ? 1 : 0));
        dbg64_str(" size=");
        dbg64_dec(need);
        dbg64_nl();
        dbg64_line_end64();
        // ★ C10：四段合计（判据：`[APPREG64] appload total ms=` 与上一行 load_ms= 对得上）
        dbg64_line_begin64();
        dbg64_str("[APPREG64] appload total ms=");
        dbg64_dec((ticks64() - t0) * (uint64_t)TICK_MS_64);
        dbg64_str(" exec=");
        dbg64_str(exec);
        dbg64_str(" size=");
        dbg64_dec(need);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 返回 1 = 已入队（appload 任务会去装载）；0 = 队满被丢（已打 DROPPED，不假装成功）
static int appload_push(const char* exec, const char* arg1, const char* via) {
    // 队满（已有 APPLOAD_Q 条在等）：如实打 DROPPED，不假装成功
    if (g_aload_pending >= APPLOAD_Q) {
        dbg64_line_begin64();
        dbg64_str("[APPREG64] launch DROPPED exec=");
        dbg64_str(exec ? exec : "?");
        dbg64_str(" via=");
        dbg64_str(via ? via : "-");
        dbg64_str(" reason=queue-full depth=");
        dbg64_dec((uint64_t)g_aload_pending);
        dbg64_nl();
        dbg64_line_end64();
        return 0;
    }
    const int tl = g_aload_tail;
    appload_copy(g_aload_exec[tl], exec, PROC64_PATH_MAX);
    appload_copy(g_aload_arg[tl], (arg1 && arg1[0]) ? arg1 : "", PROC64_PATH_MAX);
    appload_copy(g_aload_via[tl], via ? via : "-", APPLOAD_VIA_MAX);
    g_aload_tail = (tl + 1) % APPLOAD_Q;
    g_aload_pending++;
    appload_busy_begin64(exec);                 // ★ C10：点完**立刻**有反馈（面板 + 转圈指针）
    if (g_aload_task < 0) g_aload_task = task_create64("appload", appload_task, nullptr);
    return 1;
}

// launch 行（格式勿改）。rc 口径：0 = 成功/已受理，非 0 = 失败（打印绝对值）。
static void applaunch_log64(const char* exec, const char* via, const char* arg,
                            int isolate, int queued, int rc) {
    dbg64_line_begin64();
    dbg64_str("[APPREG64] launch exec=");
    dbg64_str(exec ? exec : "?");
    dbg64_str(" via=");
    dbg64_str(via ? via : "-");
    dbg64_str(" arg=");
    dbg64_str((arg && arg[0]) ? arg : "-");
    dbg64_str(" isolate=");
    dbg64_dec((uint64_t)(isolate ? 1 : 0));
    dbg64_str(" queued=");
    dbg64_dec((uint64_t)(queued ? 1 : 0));
    dbg64_str(" rc=");
    dbg64_dec((uint64_t)(rc < 0 ? -rc : rc));
    dbg64_nl();
    dbg64_line_end64();
}

// ★ v0.14.0：**带 argv 的注册表启动入口**（老 app_launch_exec64 = 只带 1 个参数的薄壳，见下）。
// 缺陷背景（用户报"从开始菜单点不开图片查看器/浏览器"，资源管理器双击却可以）：
//   资源管理器走 exp_spawn64 -> proc64_start_elf64_argv64(pid, path, av, 2)，argv[1] =
//   被双击文件的绝对路径；开始菜单/Dock/桌面图标这条只有 exec，于是 /bin/viewer 拿到
//   argc=1 -> user/viewer/viewer.c 老代码直接 `done frames=0 reason=error` 退出（窗口都不开）。
//   arg1 就是把那条 argv 通道搬进注册表入口；传 nullptr = 与老行为逐字一致。
int app_launch_exec_argv64(const char* exec, const char* arg1, const char* via) {
    const char* v = via ? via : "-";
    const char* a = (arg1 && arg1[0]) ? arg1 : "";
    if (!exec || !exec[0]) return -1;
    if (exec[0] != '/') {                                   // builtin:<短名>
        const char* name = exec;
        for (int i = 0; exec[i]; i++) if (exec[i] == ':') { name = exec + i + 1; break; }
        int rc = 0;
        if      (la_eq64(name, "term"))     app_term_open64();
        else if (la_eq64(name, "mypc"))     app_mypc_open64();
        else if (la_eq64(name, "settings")) app_settings_open64();
        else if (la_eq64(name, "calc"))     app_calc_open64();
        else if (la_eq64(name, "mines"))    app_mines_open64();
        else if (la_eq64(name, "tmgr"))     app_tmgr_open64();
        else if (la_eq64(name, "monitor"))  app_monitor_open64();
        else if (la_eq64(name, "about"))    app_about_open64();
        else if (la_eq64(name, "recycle"))  app_recycle_open64();
        else if (la_eq64(name, "recycle"))  app_recycle_open64();
        else if (la_eq64(name, "notepad"))  (void)notepad64_new64();   // ★ v0.14.0：记事本
        applaunch_log64(exec, v, a, 0, 0, rc);              // 内置窗口：不隔离、不入队
        return rc;
    }
    // 卷里的程序：按**文件头魔数**分派（与 app64_run_any64 同口径）
    uint8_t head[8];
    if (vfs64_read64(exec, head, 8) != 8) {
        dbg64_line_begin64();
        dbg64_str("[APPREG64] launch FAILED exec=");
        dbg64_str(exec);
        dbg64_str(" via=");
        dbg64_str(v);
        dbg64_str(" reason=read\n");
        dbg64_line_end64();
        applaunch_log64(exec, v, a, 0, 0, -1);
        return -1;
    }
    const int is_elf  = (head[0] == 0x7F && head[1] == 'E' && head[2] == 'L' && head[3] == 'F');
    const int is_vap  = (head[0] == 'V' && head[1] == 'A' && head[2] == 'P' && head[3] == '6' &&
                         head[4] == '4' && head[5] == 0 && head[6] == 0 && head[7] == 0);
    if (is_elf) {
        const int iso = proc64_isolate64() ? 1 : 0;
        if (iso) {                                          // 真进程：**交给 appload 内核任务**，GUI 帧不阻塞
            const int q = appload_push(exec, a, v);
            applaunch_log64(exec, v, a, 1, q, q ? 0 : -1);
            return q ? 0 : -1;                              // 队满被丢 = 如实失败，不假装成功
        }
        // 共享地址空间模式（UEFI 固件页表）：没有每进程 CR3，起不了真进程 —— 退回老的同步
        // 共享模式装载（与 v0.13 行为一致），如实标 isolate=0 queued=0。
        const int rc = app64_run_any64(exec);
        applaunch_log64(exec, v, a, 0, 0, rc);
        return rc;
    }
    if (is_vap) {                                           // VAP64：平铺代码段，同步跑完
        const int rc = app64_run_any64(exec);
        applaunch_log64(exec, v, a, 0, 0, rc);
        return rc;
    }
    dbg64_line_begin64();
    dbg64_str("[APPREG64] launch FAILED exec=");
    dbg64_str(exec);
    dbg64_str(" via=");
    dbg64_str(v);
    dbg64_str(" reason=format\n");
    dbg64_line_end64();
    applaunch_log64(exec, v, a, 0, 0, -1);
    return -1;
}

// 老入口 = **薄壳**：既有调用点（开始菜单 / Dock / 桌面双击 / 桌面右键菜单）一行不改，
// 行为与 v0.13 逐字一致（arg1 = nullptr -> argc=1）。
int app_launch_exec64(const char* exec, const char* via) {
    return app_launch_exec_argv64(exec, nullptr, via);
}
// ★ v0.11.1：拖拽落点判定要问"光标下有没有窗口"（桌面 = 没有）。win_at 是本文件的静态命中测试，
//   这里只做一次薄封装（不改变任何既有分发逻辑）。
int gui64_hit_window64(int x, int y) { return win_at(x, y) ? 1 : 0; }


// ★ 缺陷 1：老开始菜单的**动作分派**（menu_activate）与**开关**（menu_toggle）整体删除。
//   新开始菜单的应用启动 / 关机·重启·锁定都在 kernel/startmenu64.cpp（固定网格 / 搜索 / 电源菜单），
//   走的是同一个 app_*_open64 / sys_reboot64 / sys_shutdown64 契约入口，所以行为语义不变。

// ==================== 输入处理 ====================
static int g_prev_btn = 0;      // 上一帧的鼠标按键位

// ==================== ★ v0.12.7：鼠标捕获（drag capture）====================
// 现场（用户报的"拖拽移动失效 + 幽灵跟丢"）：gui64 的鼠标分发一直是**命中测试路由**
//   （win_at / 窗口矩形决定事件给谁），指针一离开窗口，motion 与 up 就投给了别人；
//   explorer 只能靠 on_tick 每 16ms 采样 mouse_get_buttons() 兜底 —— 采样漏一次边沿，
//   松手就永远结算不了，deskdir64_move_in64 一次也不会被调用。
// 现在：拖拽模块在越过阈值那一刻申请捕获，此后**所有**鼠标事件无条件只投给它（命中测试旁路），
//   松手 / 窗口销毁 / 关窗 一律释放，绝不把整台桌面卡成"点不动"。
static Window* g_mouse_cap = nullptr;      // 捕获者（nullptr = 没有捕获，正常路由）
static int     g_mouse_cap_win = -1;       // 捕获时窗口槽号（打点用；窗口已销毁也还记得）

Window* gui64_mouse_capture64(void) { return g_mouse_cap; }

void gui64_capture_mouse64(Window* w, const char* why) {
    if (!w || !gui64_window_alive(w)) return;
    if (g_mouse_cap == w) return;                       // 幂等：同一窗口重复申请不打点
    if (g_mouse_cap && g_mouse_cap != w) {
        // 换捕获者：先如实把旧的收掉（不留两个"我在拖"）
        dbg64_line_begin64();
        dbg64_str("[GUI] drag capture off why=takeover");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ★ 这一行是**真状态**，不是日志装饰：漏了它 = 捕获从未建立，而后面的 "capture on" 日志照样打印
    //   （本轮就踩过：Log 说 on，行为全是 off —— 靠"松手必须打出 capture off"的断言才抓到）。
    g_mouse_cap = w;
    g_mouse_cap_win = win_index(w);
    dbg64_line_begin64();
    dbg64_str("[GUI] drag capture on win=");
    dbg64_dec((uint64_t)(g_mouse_cap_win < 0 ? 0 : g_mouse_cap_win));
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
}

void gui64_release_mouse64(const char* why) {
    if (!g_mouse_cap) return;
    g_mouse_cap = nullptr;
    dbg64_line_begin64();
    dbg64_str("[GUI] drag capture off why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
    g_mouse_cap_win = -1;
}

static void press_in_client(Window* w, int mx, int my, int button) {
    const int cx = mx - w->client_x;
    const int cy = my - w->client_y;
    g_click_right = (button == 1);
    if (w->on_click && button == 0) w->on_click(w, cx, cy);
    if (w->on_click2) w->on_click2(w, cx, cy, button);
}

static void handle_mouse_press(int mx, int my, int button) {
    // ★ v0.12.7：**捕获旁路** —— 有捕获者时，一切命中测试（窗口/Dock/开始菜单/桌面图标）全部跳过，
    //   事件无条件投给捕获窗口的客户区。这是"拖拽越界后仍然跟手"的唯一正确语义：
    //   指针此刻在别人身上（桌面/另一个窗口），但**手势的主人**还是发起拖拽的那个窗口。
    if (g_mouse_cap) {
        if (!gui64_window_alive(g_mouse_cap)) {          // 捕获者已经没了：立刻放手
            gui64_release_mouse64("owner-gone");
        } else {
            press_in_client(g_mouse_cap, mx, my, button);
            return;
        }
    }
    // ★ 系统音效：按钮/图标点击 -> click（只对左键按下；用已有 hda64 驱动播内置素材，~30ms）
    if (button == 0) (void)hda64_play_named64("click", "mouse-press");
    // ★ P2（最先）：设备 toast 关闭按钮 → 二级弹窗 → 开始菜单（层级栈：弹窗 > 菜单 > Dock/窗口/桌面）
    if (panels64_handle_mouse_press64(mx, my, button)) return;
    // ★ v0.8.0：Dock/开始菜单右键菜单在最上层（点菜单行 = 执行；点外面 = 关闭并吐掉这一次点击）
    if (dockmenu64_press64(mx, my, button)) return;
    if (startmenu64_is_open64()) {
        int sx = 0, sy = 0, sw = 0, sh = 0;
        startmenu64_geom64(&sx, &sy, &sw, &sh);
        const bool in_menu = (mx >= sx && mx < sx + sw && my >= sy && my < sy + sh);
        if (in_menu) {
            (void)startmenu64_handle_mouse_press64(mx, my, button);
            dirty_add(sx - 8, sy - 8, sw + 16, sh + 16);
            return;
        }
    }
    // ★ P5：桌面右键菜单 / Dock 悬停窗口列表（层级：弹窗 > 开始菜单 > 右键菜单/窗口列表 > Dock）
    if (desktopops64_menu_press64(mx, my, button)) return;
    if (winlist_press64(mx, my)) return;
    {
        int on_clock = 0;
        const int idx = dock_hit64(mx, my, &on_clock);
        if (idx >= 0) {
            g_dock_pressed = idx;
            dock_press64(idx, button, mx, my);
            dirty_add(g_dock_x, g_dock_y, g_dock_w, g_dock_h);
            return;
        }
        if (on_clock) {
            // 时钟玻璃片：纯显示，不响应点击（只是把事件吃掉，避免穿透到桌面拉选择框）
            return;
        }
        if (my >= g_dock_y) {
            // Dock 行内的空白（面板两端留白/图标之间）：也吞掉，不穿透桌面
            return;
        }
    }
    // 2) 开始菜单（P2 新菜单：点菜单外部关闭；不消费点击，让点击继续落到桌面 —— 与老菜单同语义）
    if (startmenu64_is_open64()) startmenu64_handle_mouse_press64(mx, my, button);
    // ★ 缺陷 1：老菜单的"点菜单项 = 执行"分支已删除；新菜单的点击在 startmenu64_handle_mouse_press64
    //   （上面那行按几何命中处理；点菜单外部由它自己关）。
    // 3) 窗口
    Window* w = win_at(mx, my);
    if (w) {
        gui64_set_active(w);
        // 标题栏按钮
        const int by = w->y + BORDER + 7;
        const int bx = w->x + w->w - BORDER - BTN_W * 3;
        if (my >= by - 6 && my < by + 16 && mx >= bx) {
            const int b = (mx - bx) / BTN_W;
            if (b == 2) {                       // 关闭
                gui64_destroy_window(w);
            } else if (b == 1) {                // 最大化 / 还原
                if (!w->maximized) {
                    w->norm_x = w->x; w->norm_y = w->y; w->norm_w = w->w; w->norm_h = w->h;
                    w->x = 0; w->y = 0; w->w = g_screen_w; w->h = g_screen_h - TASKBAR_H;
                    w->maximized = true;
                } else {
                    w->x = w->norm_x; w->y = w->norm_y; w->w = w->norm_w; w->h = w->norm_h;
                    w->maximized = false;
                }
                recompute_client(w);
                gui64_invalidate();
            } else {                            // 最小化（★ P5：缩小 + 渐隐飞向 Dock 图标）
                w->minimized = true;
                fly_begin64(w);
                gui64_invalidate();
            }
            return;
        }
        // 标题栏 -> 拖动
        if (my < w->y + DECO_H) {
            g_drag = DRAG_MOVE;
            g_drag_w = w;
            g_drag_dx = mx - w->x;
            g_drag_dy = my - w->y;
            return;
        }
        // ★ P5：边缘/四角 -> 八向缩放（左右 / 上下 / 四个角各一种，和 Windows 11 一样）
        {
            const int dir = resize_dir64(w, mx, my);
            if (dir) {
                g_drag = DRAG_RESIZE;
                g_resize_dir = dir;
                g_rz_log_frames = 0;
                g_drag_w = w;
                g_drag_dx = w->w - (mx - w->x);          // 右/下边缘用
                g_drag_dy = w->h - (my - w->y);
                dbg64_line_begin64();
                dbg64_str("[UI] win resize begin dir=");
                dbg64_str(resize_dir_name64(dir));
                dbg64_str(" x=");
                dbg64_dec((uint64_t)w->x);
                dbg64_str(" y=");
                dbg64_dec((uint64_t)w->y);
                dbg64_str(" w=");
                dbg64_dec((uint64_t)w->w);
                dbg64_str(" h=");
                dbg64_dec((uint64_t)w->h);
                dbg64_str(" client=");
                dbg64_dec((uint64_t)w->client_w);
                dbg64_str("x");
                dbg64_dec((uint64_t)w->client_h);
                dbg64_nl();
                dbg64_line_end64();
                return;
            }
        }
        // 客户区 -> 交给应用
        press_in_client(w, mx, my, button);
        return;
    }
    // ★ P5：桌面图标 —— 命中项（集合/持久化在 desktopops64）按下 = 选中 + 记录拖动基准
    //   ★ P7a-8：右键点在图标上 -> 弹出**针对该图标**的菜单（打开/重命名/删除/属性）
    //   ★ P7a-9：Ctrl = 加选/反选；Shift = 范围选；单击未选中项 = 只选它（Windows 方案）
    {
        const int hit = desktopops64_hit64(mx, my);
        if (hit >= 0) {
            if (button == 1) {
                desktopops64_icon_menu_open64(hit, mx, my);
                dirty_add(mx - 4, my - 4, 8, 8);
                return;
            }
            if (kbd_shift_pressed())      desktopops64_select_range64(hit);
            else if (kbd_ctrl_pressed())  desktopops64_select_toggle64(hit);
            else if (!desktopops64_is_selected64(hit)) desktopops64_select_only64(hit);
            int icx = 0, icy = 0;
            desktopops64_pos64(hit, &icx, &icy);
            g_icon_sel = hit;
            g_icon_drag_idx = hit;
            g_icon_drag_moved = false;
#if GHOST64_DRAG
            desktopops64_ghost_clear64();          // ★ 第三十批：新按下 = 残影态复位（上一轮若没收尾也别漏）
            g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
#endif
            g_icon_press_x = mx;
            g_icon_press_y = my;
            g_icon_press_icon_x = icx;
            g_icon_press_icon_y = icy;
            dbg64_str("[UI] desktop icon select kind=");
            dbg64_dec((uint64_t)desktopops64_kind64(hit));
            dbg64_nl();
            // ★ v0.12.13：图标脏区必须盖住**中文标签底板**的真实范围（缺陷 #2）。
            //   根因：底板宽度是"标签实测宽 + 8"且按 48 的图标居中，"我的电脑/新建文件夹"这类 4~5 汉字
            //   名字会让底板左缘跑到 x-12/x-20，而旧脏区只到 x-6 —— 左边 6~14px 永远不被重绘（半截字/残影）。
            //   现在左侧外扩 20（= desktopops64 的 DOPS_DIRTY_L，那边同时把标签按整字符截到 72px 以内），
            //   与 desktopops64 的 sel_dirty_one 逐字一致：画到哪里就脏到哪里。
            dirty_add(icx - 20, icy - 6, ICON_CELL_W + 28, ICON_CELL_H + 12);
            return;
        }
    }
    // ★ P5：桌面空白 —— 右键打开桌面右键菜单；左键取消选择并开始拉**玻璃选择框**
    //   ★ P7a-9：单击空白 = 清除选择（Ctrl 按住则保留，便于"先 Ctrl 加选、再框选"）
    if (!kbd_ctrl_pressed()) desktopops64_select_clear64();
    g_icon_sel = -1;
    if (button == 1) {                       // 右键（需求：桌面空白处右键 -> 现代风格菜单）
        desktopops64_menu_open64(mx, my);
        return;
    }
    if (button == 0) desktopops64_selbox_begin64(mx, my);
    dirty_add(0, 0, g_screen_w, g_screen_h);
}

static void handle_mouse(void) {
    // ★ P7a-14：报告级事件计数（每个 PS/2 报告置位一次 mouse_has_data；这里消费一次算一个事件）
    if (mouse_has_event()) { mouse_clear_event_flag(); g_perf_ev++; }
    mouse_apply_sensitivity();               // mouse.sens != 1700 时才动（默认路径零变化）
    const int mx = mouse_get_x(), my = mouse_get_y();
    const int btn = (int)mouse_get_buttons();
    // ★ P5：释放用**事件计数**（帧采样漏边沿 -> 双击/拖拽结束会失效）；按钮位比对只作兜底
    const bool rel_left_evt = mouse_button_released64(0);
    if (rel_left_evt) mouse_consume_released64(0);
    const bool rel_left = rel_left_evt || ((g_prev_btn & 1) && !(btn & 1));
    // 光标移动 -> 新旧两块脏区（标题栏三按钮要跟着重画：hover 高亮）
    if (mx != g_cur_x || my != g_cur_y) {
        // ★ P7a-14：客人侧指针本秒累计位移（|Δ|，用来量"宿主位移 -> 客人位移"）
        g_perf_mv_x += (mx > g_cur_x) ? (uint32_t)(mx - g_cur_x) : (uint32_t)(g_cur_x - mx);
        g_perf_mv_y += (my > g_cur_y) ? (uint32_t)(my - g_cur_y) : (uint32_t)(g_cur_y - my);
        dirty_add(g_prev_cur_x - 6, g_prev_cur_y - 4, 24, 24);   // ★ P5：光标图案变大（转圈/对角箭头）
        dirty_add(g_cur_x - 6, g_cur_y - 4, 24, 24);
        dirty_title_buttons_at(g_cur_x, g_cur_y);
        dirty_title_buttons_at(mx, my);
        g_prev_cur_x = g_cur_x; g_prev_cur_y = g_cur_y;
        g_cur_x = mx; g_cur_y = my;
        dirty_add(mx - 6, my - 4, 24, 24);
    }
    // ★ v0.5.5：硬件光标平面接管时把位置直接告诉设备（MOVE_CURSOR）。
    //   软件路径**一个字节不变**：没开硬件光标时这是空操作（vgpu64_cursor_on64() == 0 立即返回），
    //   上面的脏区照旧 —— 也就是说这条只是"多一条把坐标送出去的支路"，不改任何绘制逻辑。
    if (vgpu64_cursor_on64()) vgpu64_cursor_move64(g_cur_x, g_cur_y);
    // 按下（边沿）
    if (mouse_button_pressed(0)) { mouse_consume_pressed(0); handle_mouse_press(mx, my, 0); }
    if (mouse_button_pressed(1)) { mouse_consume_pressed(1); handle_mouse_press(mx, my, 1); }
    if (mouse_button_pressed(2)) { mouse_consume_pressed(2); handle_mouse_press(mx, my, 2); }
    // ★ v0.12.7：捕获期投递 —— motion 直投捕获窗口（屏幕坐标），左键松开再投一次 up 并**立即释放**。
    //   为什么要在这里做而不是继续靠 on_tick 轮询：60Hz 采样会漏边沿（快速拖放 = 一次 up 都没采到），
    //   而"拖拽"这个手势的每一帧都必须到达同一个主人。
    if (g_mouse_cap) {
        if (!gui64_window_alive(g_mouse_cap)) {
            gui64_release_mouse64("owner-gone");
        } else {
            Window* cw = g_mouse_cap;
            if (cw->on_mouse_move) cw->on_mouse_move(cw, mx, my, btn);
            if (rel_left) {
                if (cw->on_mouse_up) cw->on_mouse_up(cw, mx, my);
                gui64_release_mouse64("mouse-up");
            }
        }
    }
    // ★ P2：二级弹窗/开始菜单的悬停 + 拖动（音量滑块 / 日历左右拖切月 / WiFi 滚动条）
    panels64_handle_mouse_move64(mx, my, btn);
    startmenu64_handle_mouse_move64(mx, my, btn);
    dockmenu64_move64(mx, my);          // ★ v0.8.0：上下文菜单悬停高亮
    // ★ P5：桌面右键菜单的悬停高亮（菜单开着时鼠标移动换行；模块内部去重 + 只脏菜单矩形）
    if (desktopops64_menu_is_open64()) desktopops64_menu_move64(mx, my);
    // ★ P2：滚轮（PS/2 4 字节包的 Z；弹窗优先 -> 开始菜单 -> 光标下最前的窗口）
    //   v0.9.25：前两档（弹窗 / 开始菜单）保持原样；两档都不吃时把 dz 交给窗口自己的
    //   on_wheel（终端滚历史 / 设置滚内容 / 文本预览滚行）。窗口没挂 on_wheel = 不消费。
    {
        const int dz = mouse_pop_wheel64();
        if (dz != 0) {
            if (!panels64_wheel64(dz) && !startmenu64_wheel64(dz)) {
                Window* ww = win_at(g_cur_x, g_cur_y);
                if (ww && ww->on_wheel) ww->on_wheel(ww, dz);
            }
        }
    }
    // ---- Dock：悬停命中 + 动效推进（悬停放大/邻位让位/点击回弹）----
    {
        int on_clock = 0;
        const int hov = dock_hit64(mx, my, &on_clock);
        if (hov != g_dock_hover) {
            g_dock_hover = hov;
            if (g_dock_log_budget > 0) {
                g_dock_log_budget--;
                dbg64_line_begin64();
                dbg64_str("[DOCK64] hover idx=");
                dbg64_dec((uint64_t)(hov < 0 ? 0 : hov));
                dbg64_str(hov < 0 ? " none" : " scale=");
                if (hov >= 0) dbg64_dec((uint64_t)THEME64_DOCK_HOVER_PCT);
                dbg64_str(" neighbor_shift=");
                dbg64_dec((uint64_t)THEME64_DOCK_NEIGH_PCT);
                dbg64_str(" motion=150ms");
                dbg64_nl();
                dbg64_line_end64();
            }
            dirty_add(g_dock_x, g_dock_y, g_dock_w, g_dock_h);
        }
        if (dock_anim_tick64()) {
            // 动效每帧都在变 → 只重画 Dock 那一条（脏矩形小，不整屏）
            dirty_add(g_dock_x, g_dock_y, g_dock_w, g_dock_h);
        }
    }

    // 桌面图标拖动：位移 >5px（dx²+dy²>25）才算拖动，从而区分单击/双击/拖动
    //   ★ P7a-9：按住**任一已选图标** = 移动整个选中组（组内相对位置保持；单选时就是 1 元组）
    if ((btn & 1) && g_icon_drag_idx >= 0) {
        const int dx = mx - g_icon_press_x, dy = my - g_icon_press_y;
        if (!g_icon_drag_moved && dx * dx + dy * dy > 25) {
            g_icon_drag_moved = true;
            desktopops64_drag_begin64();          // 记住整组起点（相对位移基准）
#if GHOST64_DRAG
            desktopops64_ghost_begin64();          // ★ 第三十批：进入残影态（本体留在原位）
            g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
            dbg64_line_begin64();
            dbg64_str("[DESK64] ghost begin idx=");
            dbg64_dec((uint64_t)g_icon_drag_idx);
            dbg64_str(" x=");
            dbg64_dec((uint64_t)g_icon_press_icon_x);
            dbg64_str(" y=");
            dbg64_dec((uint64_t)g_icon_press_icon_y);
            dbg64_str(" body=moved=0");
            dbg64_nl();
            dbg64_line_end64();
#endif
            dbg64_str("[UI] icon drag idx=");
            dbg64_dec((uint64_t)g_icon_drag_idx);
            dbg64_str(" x=");
            dbg64_dec((uint64_t)g_icon_press_icon_x);
            dbg64_str(" y=");
            dbg64_dec((uint64_t)g_icon_press_icon_y);
            dbg64_nl();
        }
        if (g_icon_drag_moved) {
#if GHOST64_DRAG
            // ★ 第三十批：残影拖动 —— **本体留在原位不动**（不调 drag_group64），只有残影跟光标。
            //   旧残影位置 / 新残影位置各脏一块（尺寸 = 桌面图标脏区口径 116x96）；
            //   本体那一格没动，所以不用擦（画在 desktopops64_draw_icons64 的残影分支里）。
            if (desktopops64_ghost_move64(dx, dy)) {
                for (int k = 0; ; k++) {
                    const int ii = desktopops64_sel_at64(k);
                    if (ii < 0) break;
                    int ox = 0, oy = 0;
                    desktopops64_pos64(ii, &ox, &oy);
                    dirty_add(ox + g_icon_ghost_dx - 20, oy + g_icon_ghost_dy - 6,
                              ICON_CELL_W + 28, ICON_CELL_H + 12);
                    dirty_add(ox + dx - 20, oy + dy - 6, ICON_CELL_W + 28, ICON_CELL_H + 12);
                }
                g_icon_ghost_dx = dx; g_icon_ghost_dy = dy;
            }
#else
            // 旧行为（无残影）：拖动中本体实时跟着光标走（每组项的旧/新位置都脏）
            // 组内每项的"旧位置"都要擦
            for (int k = 0; ; k++) {
                const int ii = desktopops64_sel_at64(k);
                if (ii < 0) break;
                int ox = 0, oy = 0;
                desktopops64_pos64(ii, &ox, &oy);
                // ★ v0.12.13：旧位置的脏区同样要左扩 20（中文标签底板越界，见 3847 处的说明）
                dirty_add(ox - 20, oy - 6, ICON_CELL_W + 28, ICON_CELL_H + 12);
            }
            if (desktopops64_drag_group64(dx, dy)) {
                // 组内每项的"新位置"
                for (int k = 0; ; k++) {
                    const int ii = desktopops64_sel_at64(k);
                    if (ii < 0) break;
                    int nx = 0, ny = 0;
                    desktopops64_pos64(ii, &nx, &ny);
                    dirty_add(nx - 20, ny - 6, ICON_CELL_W + 28, ICON_CELL_H + 12);   // ★ v0.12.13：同上（左扩 20）
                }
            }
#endif
        }
    }
    // 玻璃选择框：拖动更新矩形 + 实时选中框内图标
    //   ★ P7a-9（Windows 方案）：框选 = 选中**一组**（选中集合在 desktopops64；这里只触发重算与重绘）
    if ((btn & 1) && desktopops64_selbox_active64()) {
        if (desktopops64_selbox_update64(mx, my)) {
            desktopops64_select_rect64();
            // 重绘所有图标格（选中底色变化）：取全部图标格的并集作为脏区
            // ★ v0.12.13：左边界同样左扩 20（= 中文标签底板的最大越界），右/下边界沿用 6/6 ——
            //   与 gui64 里其它图标脏区、desktopops64 的 sel_dirty_one 用的是**同一组数字**。
            int ux0 = 1 << 30, uy0 = 1 << 30, ux1 = -1, uy1 = -1;
            for (int ii = 0; ii < desktopops64_count64(); ii++) {
                int x = 0, y = 0;
                desktopops64_pos64(ii, &x, &y);
                if (x - 20 < ux0) ux0 = x - 20;
                if (y - 6 < uy0) uy0 = y - 6;
                if (x + ICON_CELL_W + 8 > ux1) ux1 = x + ICON_CELL_W + 8;
                if (y + ICON_CELL_H + 6 > uy1) uy1 = y + ICON_CELL_H + 6;
            }
            if (ux1 > ux0) dirty_add(ux0, uy0, ux1 - ux0, uy1 - uy0);
        }
    }
    // 左键释放：结束图标拖动/选择框；位移未超阈值 = 单击（累计双击打开应用，不变）
    // 左键释放：结束图标拖动/选择框；位移未超阈值 = 单击（累计双击打开应用）
    if (rel_left) {
        if (g_icon_drag_idx >= 0) {
            const int i = g_icon_drag_idx;
            const int kind = desktopops64_kind64(i);
            int icx = 0, icy = 0;
            desktopops64_pos64(i, &icx, &icy);
            // ★ P7a-9：多选组拖动（单图标拖动 = 1 元组的同一路径）
            const int group_n = desktopops64_sel_count64();
            // ★ P5：拖到回收站图标上 -> 进回收站（只在单选拖动时判定，避免把整组一起丢进回收站）
            int recv = -1;
            if (g_icon_drag_moved && group_n <= 1) recv = desktopops64_is_recycle_hit64(mx, my);
#if GHOST64_DRAG
            // ★ 第三十批：残影结束打点（一次拖动一行）；commit=1 = 走提交，commit=0 = 进了回收站
            if (g_icon_drag_moved) {
                dbg64_line_begin64();
                dbg64_str("[DESK64] ghost end idx=");
                dbg64_dec((uint64_t)i);
                dbg64_str(" dx=");
                dbg64_sdec64(mx - g_icon_press_x);
                dbg64_str(" dy=");
                dbg64_sdec64(my - g_icon_press_y);
                dbg64_str(" commit=");
                dbg64_dec((uint64_t)((recv >= 0 && recv != i) ? 0 : 1));
                dbg64_nl();
                dbg64_line_end64();
            }
#endif
            if (g_icon_drag_moved && recv >= 0 && recv != i) {
                dbg64_line_begin64();
                dbg64_str("[DESK64] drag to recycle idx=");
                dbg64_dec((uint64_t)i);
                dbg64_str(" kind=");
                dbg64_dec((uint64_t)kind);
                dbg64_str(" target=");
                dbg64_dec((uint64_t)recv);
                dbg64_nl();
                dbg64_line_end64();
#if GHOST64_DRAG
                desktopops64_ghost_clear64();      // ★ 第三十批：残影态收尾（recycle_add -> gui64_invalidate 整屏重画）
                g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
#endif
                (void)desktopops64_recycle_add64(i);
                desktopops64_select_clear64();
                g_icon_sel = -1;
                if (desktopops64_menu_is_open64()) desktopops64_menu_close64("drag");
            } else if (!g_icon_drag_moved) {
                const uint32_t now = ticks64();
                const bool dbl = (g_icon_sel == i) && (now - g_icon_last_tick <= ms_to_ticks64(500));
                if (dbl) {
                    dbg64_str("[UI] desktop icon open kind=");
                    dbg64_dec((uint64_t)kind);
                    dbg64_nl();
                    if (kind == DESKOPS_KIND_MYPC) app_mypc_open64();
                    else if (kind == DESKOPS_KIND_RECYCLE) app_recycle_open64();
                    else if (kind == DESKOPS_KIND_APP) {
                        // ★ 用户安装的应用快捷方式：双击 -> 注册表里的 exec（与开始菜单同一入口）
                        const int reg = desktopops64_app64(i);
                        if (reg >= 0) {
                            dbg64_str("[DESK64] dblclick app=");
                            dbg64_dec((uint64_t)reg);
                            dbg64_str(" exec=");
                            dbg64_str(app64_reg_exec64(reg));
                            dbg64_nl();
                            (void)app_launch_exec64(app64_reg_exec64(reg), "desktop-dblclick");
                        }
                    }
                    else if (kind == DESKOPS_KIND_FILE) {
                        // ★ v0.11.1：拖到桌面上的文件快捷方式：双击 -> 资源管理器打开它所在目录并选中它
                        char fpath[DESKOPS_LINK_PATH_MAX];
                        if (desktopops64_file_path64(i, fpath, (int)sizeof(fpath)) >= 0) {
                            dbg64_line_begin64();
                            dbg64_str("[DESK64] dblclick file path=");
                            dbg64_str(fpath);
                            dbg64_nl();
                            dbg64_line_end64();
                            explorer64_open_path64(fpath, desktopops64_file_letter64(i));
                        }
                    }
                    else app_term_open64();
                    g_icon_sel = -1;
                    g_icon_last_tick = 0;
                } else {
                    g_icon_last_tick = now;
                }
            } else {
                // ★ P7a-7 / P7a-9：拖动结束 —— 整组吸附到网格 + 占用避让 + 持久化
                //   （[DESK64] snap idx=.. to=.. grid=88x84 origin=24,24 avoid=0|1 打点在 desktopops64）
#if GHOST64_DRAG
                // ★ 第三十批：**松手才提交** —— 先擦掉残影（旧残影块）、把本体搬到松手位置（新块），
                //   再走原有 drag_commit64（吸附网格 + 占用避让 + 持久化 + [DESK64] snap 打点）。
                desktopops64_ghost_clear64();
                for (int k = 0; ; k++) {
                    const int ii = desktopops64_sel_at64(k);
                    if (ii < 0) break;
                    int ox = 0, oy = 0;
                    desktopops64_pos64(ii, &ox, &oy);
                    dirty_add(ox + g_icon_ghost_dx - 20, oy + g_icon_ghost_dy - 6,
                              ICON_CELL_W + 28, ICON_CELL_H + 12);
                    dirty_add(ox + (mx - g_icon_press_x) - 20, oy + (my - g_icon_press_y) - 6,
                              ICON_CELL_W + 28, ICON_CELL_H + 12);
                }
                (void)desktopops64_drag_group64(mx - g_icon_press_x, my - g_icon_press_y);
                g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
#endif
                desktopops64_drag_commit64();
                desktopops64_pos64(i, &icx, &icy);
                dbg64_str("[UI] icon drag idx=");
                dbg64_dec((uint64_t)i);
                dbg64_str(" x=");
                dbg64_dec((uint64_t)icx);
                dbg64_str(" y=");
                dbg64_dec((uint64_t)icy);
                dbg64_str(" group=");
                dbg64_dec((uint64_t)group_n);
                dbg64_nl();
                dbg64_line_begin64();
                dbg64_str("[CONF64] icon ");
                dbg64_dec((uint64_t)kind);
                dbg64_str(" moved to ");
                dbg64_dec((uint64_t)icx);
                dbg64_str(",");
                dbg64_dec((uint64_t)icy);
                dbg64_str(" (persisted via config64/store64)");
                dbg64_nl();
                dbg64_line_end64();
            }
#if GHOST64_DRAG
            desktopops64_ghost_clear64();          // ★ 第三十批：任何释放路径都把残影态收尾
            g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
#endif
            dirty_add(icx - 6, icy - 6, ICON_CELL_W + 12, ICON_CELL_H + 12);
            g_icon_drag_idx = -1;
            g_icon_drag_moved = false;
        }
        if (desktopops64_selbox_active64()) desktopops64_selbox_end64();
    }
    // 拖拽窗口（移动 / ★ P5 八向缩放）
    if (g_drag != DRAG_NONE && g_drag_w && gui64_window_alive(g_drag_w)) {
        if (btn & 1) {
            Window* w = g_drag_w;
            // ★ 缺陷 P7a-4（拖动阴影残影）：旧位置的脏区要**连阴影一起**擦 —— 原来只脏
            //   (w->x,w->y,w->w,w->h)，远层阴影（blur 32 / dy 12）露在窗口外那一圈擦不到，
            //   拖完窗框走了、旧阴影留在壁纸上。这里按 render() 的同一包围盒口径补足。
            dirty_add(w->x - (THEME64_SH_F_BLUR * 2 + 4), w->y - (THEME64_SH_F_BLUR * 2 + 4),
                      w->w + (THEME64_SH_F_BLUR * 2 + 4) * 2,
                      w->h + (THEME64_SH_F_BLUR * 2 + 4) * 2 + THEME64_SH_F_DY);
            if (g_drag == DRAG_MOVE) {
                int nx = mx - g_drag_dx, ny = my - g_drag_dy;
                if (nx < -w->w + 40) nx = -w->w + 40;
                if (nx > g_screen_w - 40) nx = g_screen_w - 40;
                if (ny < 0) ny = 0;
                if (ny > g_screen_h - TASKBAR_H - TITLE_H) ny = g_screen_h - TASKBAR_H - TITLE_H;
                w->x = nx; w->y = ny;
                recompute_client(w);
            } else {
                // ★ P5：八向缩放 —— 左/上边缘同时改 x/y（窗口"朝外"长），右下用 g_drag_dx/dy 保持抓取点
                const int dir = g_resize_dir;
                const int ox = w->x, oy = w->y, ow = w->w, oh = w->h;
                int nw = ow, nh = oh;
                if (dir & RZ_R) nw = mx - w->x + g_drag_dx;
                if (dir & RZ_B) nh = my - w->y + g_drag_dy;
                if (dir & RZ_L) nw = ow + (ox - mx);
                if (dir & RZ_T) nh = oh + (oy - my);
                if (nw < w->min_w) nw = w->min_w;
                if (nh < w->min_h) nh = w->min_h;
                int nx = w->x, ny = w->y;
                if (dir & RZ_L) { nx = ox + ow - nw; if (nx < 0) { nw += nx; nx = 0; } }
                if (dir & RZ_T) { ny = oy + oh - nh; if (ny < 0) { nh += ny; ny = 0; } }
                if (nx + nw > g_screen_w) nw = g_screen_w - nx;
                if (ny + nh > g_screen_h - TASKBAR_H) nh = g_screen_h - TASKBAR_H - ny;
                if (nw >= w->min_w && nh >= w->min_h) {
                    w->x = nx; w->y = ny;
                    w->w = nw; w->h = nh;
                    recompute_client(w);
                    // 窗口内容随尺寸变化（应用每帧按 client_w/h 重排）—— 打点让验收能看到几何 + 客户区一起变
                    // 每帧都打一行（一次拖动最多 24 行；验收要看到"帧"在动）—— 计数在 resize begin 处清零
                    if (dir != 0 && g_rz_log_frames < 24) {
                        g_rz_log_frames++;
                        dbg64_line_begin64();
                        dbg64_str("[UI] win resize dir=");
                        dbg64_str(resize_dir_name64(dir));
                        dbg64_str(" x=");
                        dbg64_dec((uint64_t)w->x);
                        dbg64_str(" y=");
                        dbg64_dec((uint64_t)w->y);
                        dbg64_str(" w=");
                        dbg64_dec((uint64_t)w->w);
                        dbg64_str(" h=");
                        dbg64_dec((uint64_t)w->h);
                        dbg64_str(" client=");
                        dbg64_dec((uint64_t)w->client_w);
                        dbg64_str("x");
                        dbg64_dec((uint64_t)w->client_h);
                        dbg64_nl();
                        dbg64_line_end64();
                        // 会话策略：把新尺寸记进 config64（按应用名，跨重启）
                        if ((int)w->app_id == APP_ID_TERM)     cfg64_set_win64("term", w->w, w->h);
                        else if ((int)w->app_id == APP_ID_MYPC) cfg64_set_win64("mypc", w->w, w->h);
                    }
                }
            }
            // ★ 缺陷 P7a-4：新位置的脏区必须含**阴影包围盒**（否则旧位置/新位置的阴影会被漏擦）
            dirty_add(w->x - (THEME64_SH_F_BLUR * 2 + 4), w->y - (THEME64_SH_F_BLUR * 2 + 4),
                      w->w + (THEME64_SH_F_BLUR * 2 + 4) * 2,
                      w->h + (THEME64_SH_F_BLUR * 2 + 4) * 2 + THEME64_SH_F_DY);
        } else {
            if (g_drag == DRAG_RESIZE) {
                const Window* w = g_drag_w;
                dbg64_line_begin64();
                dbg64_str("[UI] win resize end dir=");
                dbg64_str(resize_dir_name64(g_resize_dir));
                dbg64_str(" x=");
                dbg64_dec((uint64_t)w->x);
                dbg64_str(" y=");
                dbg64_dec((uint64_t)w->y);
                dbg64_str(" w=");
                dbg64_dec((uint64_t)w->w);
                dbg64_str(" h=");
                dbg64_dec((uint64_t)w->h);
                dbg64_str(" client=");
                dbg64_dec((uint64_t)w->client_w);
                dbg64_str("x");
                dbg64_dec((uint64_t)w->client_h);
                dbg64_nl();
                dbg64_line_end64();
            }
            if (g_drag == DRAG_MOVE) {
                // ★ 拖动**完成**时打一条几何（拖动中不打，避免刷屏）：验收要能自证
                //   "窗口真的按拖拽距离搬走了"，而不是只看像素猜。
                //   格式：[UI] win move end x= y= w= h= client=WxH
                //   ★ x/y 用**有符号**打印：窗口可以被拖到屏幕左侧（x<0），
                //     直接 dbg64_dec((uint64_t)-100) 会打印成 18446744073709551516，
                //     验收脚本按整数解析会炸（本版踩过）。
                const Window* w = g_drag_w;
                dbg64_line_begin64();
                dbg64_str("[UI] win move end x=");
                dbg64_sdec64(w->x);
                dbg64_str(" y=");
                dbg64_sdec64(w->y);
                dbg64_str(" w=");
                dbg64_dec((uint64_t)w->w);
                dbg64_str(" h=");
                dbg64_dec((uint64_t)w->h);
                dbg64_str(" client=");
                dbg64_dec((uint64_t)w->client_w);
                dbg64_str("x");
                dbg64_dec((uint64_t)w->client_h);
                dbg64_nl();
                dbg64_line_end64();
            }
            g_drag = DRAG_NONE;
            g_resize_dir = 0;
            g_drag_w = nullptr;
            // 拖拽/缩放结束：窗口几何定了，模糊缓存里那份（拖动中的）结果一律作废
            gfx64_blur_invalidate64();
        }
    }
    // ★ P5：动效推进（Dock 窗口列表 / 最小化飞行 / 恢复弹出）+ 光标形状（按命中区域切换）
    winlist_update64(mx, my);
    (void)fly_tick64();        // 飞行帧只脏自己那两块小矩形（见 fly_tick64 里的 prev/cur dirty）
    pop_tick64();
    cursor_shape_update64(mx, my);
    g_prev_btn = btn;
}

// ★ v0.12.10：上一个拿到按键的窗口（只在目标变化时打 [GUI64] key target 一行）
static const Window* g_key_target_last = nullptr;
static void handle_keyboard(void) {
    // 热键：Ctrl+Shift+Esc -> 任务管理器
    if (kbd_tm_hotkey()) {
        kbd_consume_tm_hotkey();
        dbg64_str("[UI] hotkey ctrl+shift+esc");
        dbg64_nl();
        app_tmgr_open64();
        return;
    }
    // 热键：Win -> 开始菜单（★ 缺陷 1 修复：只开**新**开始菜单 startmenu64；
    //   老菜单已整体删除，Win 键不可能再弹出旧 GUI。再按一次 Win = 关掉它）
    if (kbd_win_pressed()) {
        kbd_consume_win();
        if (panels64_any_open64()) {
            (void)panels64_close_all64("win-key");
            return;
        }
        startmenu64_win_key_toggle64();  // 未开 -> open why=win-key；已开 -> close why=win-key
        return;
    }
    uint8_t c = 0;
    while (kbd_pop_char(&c)) {
        // ★ P5：Ctrl+Shift+<字母> 组合热键 —— 统一走"按键时刻记录"（input.cpp kbd_ctrl_shift_char64）。
        //   为什么：QEMU sendkey 的按下/释放只隔几毫秒，外壳忙一帧再处理时 kbd_ctrl_pressed()
        //   已经变回 false，组合热键会**偶发漏掉**（实测 gui_modern64_test 的 Ctrl+Shift+R 会红）。
        //   覆盖：Ctrl+Shift+T/N/R（主题 / 壁纸适应 / 减动效）+ Ctrl+Shift+W（最小化活动窗口）
        //       + ★ Ctrl+Shift+M（缺陷 5：切换内置壁纸的四角定位标记 ui.wall.markers，测试用）
        {
            char csw = 0;
            const bool cs_key = kbd_ctrl_shift_char64(&csw);       // 取走即清空
            if (cs_key && (csw == 'T' || csw == 'N' || csw == 'R')) {
                if (theme64_hotkey64((uint8_t)csw, 1, 1)) {
                    // ★ 缺陷 6①：主题热键改的是全局 ui.theme；按用户字段（userdb64）登录时会写回
                    //   全局 —— 不同步就会"登录后被旧值拉回去"。这里和设置页一样同步当前用户。
                    if (csw == 'T') settings64_sync_user_prefs64(theme64_id64(), -1);
                    gui64_invalidate();
                    continue;
                }
            }
            // ★ 缺陷 5：Ctrl+Shift+M —— 内置壁纸四角定位标记开关（ui.wall.markers，默认 0 不可见）。
            //   写成 config 键（和主题/壁纸模式同一套持久化语义），gfx64_wall_tick64 会重建壁纸。
            if (cs_key && csw == 'M') {
                const int on = cfg64_wall_markers64() ? 0 : 1;
                cfg64_set_wall_markers64(on);
                dbg64_line_begin64();
                dbg64_str("[UI] hotkey ctrl+shift+m wall.markers=");
                dbg64_dec((uint64_t)on);
                dbg64_str(cfg64_wall_markers64() ? " (4 test markers visible)" : " (invisible)");
                dbg64_nl();
                dbg64_line_end64();
                (void)gfx64_wall_tick64();          // 立即重建内置壁纸（不等下一帧）
                gui64_invalidate();
                continue;
            }
            if (cs_key && csw == 'W') {
                Window* aw = top_visible_win64();
                dbg64_str("[UI] hotkey ctrl+shift+w minimize");
                dbg64_nl();
                if (aw) {
                    aw->minimized = true;
                    fly_begin64(aw);                   // 缩小 + 渐隐飞向 Dock 图标
                    gui64_invalidate();
                }
                continue;                              // 消费这一次按键（不再落到应用/菜单）
            }
        }
        // 老路径：不带 Shift 的 Ctrl+<字母>（键盘层折成的控制码）—— 保持既有行为
        if (kbd_ctrl_pressed() && theme64_hotkey64(c, 1, kbd_shift_pressed() ? 1 : 0)) {
            char drain = 0;
            (void)kbd_ctrl_shift_char64(&drain);       // 同一按键的"按键时刻记录"一并取走，避免重复触发
            gui64_invalidate();
            continue;
        }
        // ★ P2：二级弹窗优先吃键（ESC 一级）→ 开始菜单（ESC 二级 + 数字快捷键）→ ★ P5 桌面右键菜单
        //   （老菜单那一整段"上下选/回车/数字"的分支已随老菜单一起删除）
        if (panels64_handle_key64(c)) continue;
        if (dockmenu64_key64(c)) continue;   // ★ v0.8.0：右键菜单打开时先吃键（Up/Down/Enter/ESC）
        if (startmenu64_handle_key64(c)) continue;
        if (desktopops64_menu_key64(c)) continue;
        // 归一化回车：应用两种都认，但统一成 '\n' 更省心（保留原码给终端也无妨）
        // ★★ v0.12.10（Bug 1）：键盘目标 = **活动窗口**（最后一次被点中或刚建出来的那个），
        //   没有活动窗口才退回 z 序最上面。旧代码只看 g_z：外部窗口（ring3 合成器层）最小化/
        //   恢复、以及“点了 A 却被 z 序插队”都会让键进错窗口。
        Window* w = nullptr;
        for (Window* p = g_z; p; p = p->next)
            if (p->visible && !p->minimized && p->active) { w = p; break; }
        if (!w) {
            w = g_z;
            while (w && (!w->visible || w->minimized)) w = w->next;
        }
        if (w && w != g_key_target_last) {           // 目标变了才打点（每键都打会刷屏）
            g_key_target_last = w;
            dbg64_line_begin64();
            dbg64_str("[GUI64] key target title=");
            dbg64_str(w->title);
            dbg64_str(" active=");
            dbg64_dec(w->active ? 1u : 0u);
            dbg64_nl();
            dbg64_line_end64();
        }
        if (w && w->on_key) w->on_key(w, (char)c);
    }
}

// ==================== ★ P5：桌面交互细节（光标形状 / 八向缩放 / 最小化飞行 / 恢复弹出 / Dock 窗口列表）====================
// 需求原文落点：
//   * 鼠标移到窗口**边缘/四角** -> 左右 / 上下 / 对角箭头（四角各有对应）；
//   * 移到**文本输入框**上 -> I 形文本指针；**程序加载时** -> 转圈；其余 -> 普通箭头。
//   形状**状态**在 input.cpp（mouse_set_cursor64 会打 [INPUT64] cursor shape=...），
//   本文件只按命中区域切换（这是需求原文的分工）。

static void cur_log_set64(int shape, const char* why) {
    if (shape == g_cursor_shape) return;
    g_cursor_shape = shape;
    mouse_set_cursor64(shape);
    if (g_cursor_log_budget > 0) {
        g_cursor_log_budget--;
        dbg64_line_begin64();
        dbg64_str("[GUI64] cursor switch shape=");
        dbg64_str(mouse_cursor_name64(shape));
        dbg64_str(" why=");
        dbg64_str(why);
        dbg64_nl();
        dbg64_line_end64();
    }
}

static Window* top_visible_win64(void) {
    for (Window* w = g_z; w; w = w->next) if (w->visible && !w->minimized) return w;
    return nullptr;
}

// 八向缩放命中：返回方向位（0 = 不在抓取带上）
static int resize_dir64(const Window* w, int mx, int my) {
    if (!w || !w->visible || w->minimized || w->maximized) return 0;
    if (mx < w->x - GUI64_GRIP || mx >= w->x + w->w + GUI64_GRIP) return 0;
    if (my < w->y - GUI64_GRIP || my >= w->y + w->h + GUI64_GRIP) return 0;
    int dir = 0;
    if (mx < w->x + GUI64_GRIP) dir |= RZ_L;
    else if (mx >= w->x + w->w - GUI64_GRIP) dir |= RZ_R;
    if (my < w->y + GUI64_GRIP) dir |= RZ_T;
    else if (my >= w->y + w->h - GUI64_GRIP) dir |= RZ_B;
    return dir;
}
static int resize_dir_shape64(int dir) {
    const bool lr = (dir & (RZ_L | RZ_R)) != 0;
    const bool tb = (dir & (RZ_T | RZ_B)) != 0;
    if (lr && !tb) return MOUSE_CUR_H;
    if (tb && !lr) return MOUSE_CUR_V;
    if ((dir & RZ_L) && (dir & RZ_T)) return MOUSE_CUR_D1;      // 左上 - 右下
    if ((dir & RZ_R) && (dir & RZ_B)) return MOUSE_CUR_D1;
    return MOUSE_CUR_D2;                                        // 右上 - 左下
}
static const char* resize_dir_name64(int dir) {
    switch (dir) {
        case RZ_L:          return "l";
        case RZ_R:          return "r";
        case RZ_T:          return "t";
        case RZ_B:          return "b";
        case RZ_L | RZ_T:   return "tl";
        case RZ_R | RZ_T:   return "tr";
        case RZ_L | RZ_B:   return "bl";
        case RZ_R | RZ_B:   return "br";
        default:            return "?";
    }
}

// 文本输入区（"移到输入框上变成文本指针"）：终端命令行、资源管理器地址栏、开始菜单搜索框
static bool point_in_text_zone64(Window* w, int mx, int my) {
    if (!w) return false;
    // ★ 缺陷 P7a-10：文本指针只在**客户区**内的真实输入区域生效。
    //   旧实现两处误判：① 终端把**整窗**（含标题栏/最小化/关闭按钮、边框、滚动区）都当输入区，
    //   所以移到关闭按钮上也会显示 I 形；② 资源管理器把整个顶栏宽度当地址栏。
    //   先按客户区矩形裁剪，再按各应用输入控件的几何判定。
    if (mx < w->client_x || mx >= w->client_x + w->client_w) return false;
    if (my < w->client_y || my >= w->client_y + w->client_h) return false;
    if (w->app_id == APP_ID_TERM) return true;                       // 终端客户区整块都是文本输入
    if (w->app_id == APP_ID_MYPC) {                                  // 资源管理器顶部地址栏
        const int bar_h = THEME64_POP_BTN_H;
        return (my >= w->client_y && my < w->client_y + bar_h + 4);
    }
    if (startmenu64_is_open64()) {
        int x = 0, y = 0, ww = 0, hh = 0;
        if (startmenu64_search_rect64(&x, &y, &ww, &hh) &&
            mx >= x && mx < x + ww && my >= y && my < y + hh) return true;
    }
    return false;
}

static void cursor_shape_update64(int mx, int my) {
    int shape = MOUSE_CUR_ARROW;
    const char* why = "default";
    // 0) ★ C10：appload 队列非空 = 外壳正在装载（面板也在屏上）-> 指针**始终**转圈，
    //    与悬停位置无关（用户点完立刻有反馈；队列清空后由 appload_busy_end64 复位）。
    if (g_aload_busy) { cur_log_set64(MOUSE_CUR_WAIT, "appload-busy"); return; }
    // 1) 程序加载中：窗口已创建但**第一帧还没画完**（且至少持续 ~400ms 让人看得见转圈）-> wait
    if (g_load_w && gui64_window_alive(g_load_w) &&
        (!g_load_done || (int32_t)(ticks64() - g_load_t0) < (int32_t)ms_to_ticks64(400))) {
        if (mx >= g_load_w->x && mx < g_load_w->x + g_load_w->w &&
            my >= g_load_w->y && my < g_load_w->y + g_load_w->h) {
            shape = MOUSE_CUR_WAIT;
            why = "app-load";
        }
    }
    // 2) 窗口边缘/四角 -> 缩放箭头。**先于文本指针判定**：抓取带含窗口内侧 6px，
    //    与 Windows 11 同语义（边缘就是边缘；文本指针只在窗口内部、远离边缘处生效）。
    if (shape == MOUSE_CUR_ARROW && !startmenu64_is_open64() && !panels64_any_open64()) {
        for (Window* p = g_z; p; p = p->next) {
            const int dir = resize_dir64(p, mx, my);
            if (dir) { shape = resize_dir_shape64(dir); why = "window-edge"; break; }
            if (p->visible && !p->minimized &&
                mx >= p->x && mx < p->x + p->w && my >= p->y && my < p->y + p->h) break;
        }
    }
    // 3) 文本输入框（终端命令行 / 资源管理器地址栏 / 开始菜单搜索框）-> I 形指针
    if (shape == MOUSE_CUR_ARROW) {
        Window* wt = win_at(mx, my);
        if (wt && point_in_text_zone64(wt, mx, my)) { shape = MOUSE_CUR_TEXT; why = "text-input"; }
    }
    cur_log_set64(shape, why);
}

// ---- 最小化飞行：抓一张降采样快照（从后备缓冲读；72x48 省内存）----
static void fly_snapshot64(const Window* w) {
    g_fly_snap_ok = false;
    if (!w || w->w < 4 || w->h < 4) return;
    for (int j = 0; j < FLY_SNAP_H; j++) {
        const int sy = w->y + j * w->h / FLY_SNAP_H;
        for (int i = 0; i < FLY_SNAP_W; i++) {
            const int sx = w->x + i * w->w / FLY_SNAP_W;
            g_fly_snap[j * FLY_SNAP_W + i] = fb_get_pixel(sx, sy);
        }
    }
    g_fly_snap_ok = true;
}

// 找一个应用在 Dock 里的下标（★ v0.8.0：优先**运行项**，其次固定项；-1 = 不在 Dock 上）
static int dock_index_of_app64(int app_id) {
    for (int i = 1; i < g_dock_n; i++)
        if (g_dock[i].kind == DOCK_KIND_RUN && g_dock[i].app_id == app_id) return i;
    for (int i = 1; i < g_dock_n; i++)
        if (g_dock[i].kind == DOCK_KIND_PIN && g_dock[i].app_id == app_id) return i;
    return -1;
}

static void fly_begin64(Window* w) {
    if (!w) return;
    const int idx = dock_index_of_app64((int)w->app_id);
    if (idx < 0) {
        dbg64_str("[DOCK64] minimize fly skipped (app not pinned)");
        dbg64_nl();
        return;
    }
    // ★ 缺陷 P7a-1（"快速点击 Dock 图标 -> 弹出窗口 -> 再最小化 -> 蓝屏"）根因：
    //   g_fly 只有 FLY_MAX(=2) 条，这里原来是 `g_fly[g_fly_n++]` —— 连续/快速最小化
    //   （多窗口、或同一应用反复 最小化→恢复→最小化，或 Ctrl+Shift+W 连按）时 g_fly_n
    //   会超过 FLY_MAX，越界写 g_fly[2..] 直接踩掉后面的 BSS（g_fly_n / g_fly_snap 等），
    //   主循环随后读坏指针 -> CPU_EXCEPTION 蓝屏。
    //   修法：满了就丢掉最旧的一条（数组左移），任何输入节奏下都不越界。
    if (g_fly_n >= FLY_MAX) {
        for (int i = 1; i < g_fly_n; i++) g_fly[i - 1] = g_fly[i];
        g_fly_n = FLY_MAX - 1;
        g_fly_evict++;
        if (g_fly_evict <= 60) {                 // 打点上限，防刷屏
            dbg64_line_begin64();
            dbg64_str("[DOCK64] fly evict pending=");
            dbg64_dec((uint64_t)FLY_MAX);
            dbg64_str(" total=");
            dbg64_dec((uint64_t)g_fly_evict);
            dbg64_str(" dropped_oldest=1 OOB-guard=1");
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    FlyAnim* f = &g_fly[g_fly_n++];
    f->w = w;
    f->t0 = ticks64();
    f->dur = (int)theme64_dur64(THEME64_MS_MINIMIZE);      // P7a-5：Token 化（140ms；原 THEME64_MS_NORMAL 225ms）
    f->frame = 0;
    f->fx = w->x; f->fy = w->y; f->fw = w->w; f->fh = w->h;
    const int ipx = g_dock_icon;
    f->tw = ipx; f->th = ipx;
    f->tx = dock_item_draw_x64(idx) + g_dock_icon / 2 - ipx / 2;
    f->ty = g_dock_y + (g_dock_h - ipx) / 2;
    f->px = f->fx; f->py = f->fy; f->pw = f->fw; f->ph = f->fh;
    fly_snapshot64(w);
    dbg64_line_begin64();
    dbg64_str("[DOCK64] minimize fly app=");
    dbg64_dec((uint64_t)w->app_id);
    dbg64_str(" dock_idx=");
    dbg64_dec((uint64_t)idx);
    dbg64_str(" from=");
    dbg64_dec((uint64_t)f->fx); dbg64_str(","); dbg64_dec((uint64_t)f->fy);
    dbg64_str(" ");
    dbg64_dec((uint64_t)f->fw); dbg64_str("x"); dbg64_dec((uint64_t)f->fh);
    dbg64_str(" to=");
    dbg64_dec((uint64_t)f->tx); dbg64_str(","); dbg64_dec((uint64_t)f->ty);
    dbg64_str(" ");
    dbg64_dec((uint64_t)f->tw); dbg64_str("x"); dbg64_dec((uint64_t)f->th);
    dbg64_str(" dur=");
    dbg64_dec((uint64_t)f->dur);
    dbg64_str("ms anim=scale+fade");
    dbg64_nl();
    dbg64_line_end64();
}

// 每帧推进飞行；返回 1 = 画面有变化
static int fly_tick64(void) {
    if (g_fly_n == 0) return 0;
    int changed = 0;
    const uint32_t now = ticks64();
    for (int i = 0; i < g_fly_n; i++) {
        FlyAnim* f = &g_fly[i];
        if (f->w == nullptr) continue;
        const int el = (int)(now - f->t0);
        if (el >= f->dur) {
            dbg64_line_begin64();
            dbg64_str("[DOCK64] minimize fly done app=");
            dbg64_dec((uint64_t)f->w->app_id);
            dbg64_str(" frames=");
            dbg64_dec((uint64_t)f->frame);
            dbg64_str(" anim=scale+fade");
            dbg64_nl();
            dbg64_line_end64();
            f->w = nullptr;
            changed = 1;
            continue;
        }
        f->frame++;
        const int t = (int)((int64_t)el * 256 / (f->dur > 0 ? f->dur : 1));
        const int e = theme64_ease64(t);
        const int cx = f->fx + (f->tx - f->fx) * e / 256;
        const int cy = f->fy + (f->ty - f->fy) * e / 256;
        const int cw = f->fw + (f->tw - f->fw) * e / 256;
        const int ch = f->fh + (f->th - f->fh) * e / 256;
        const int alpha = 255 - (255 * t / 256);
        if (f->frame <= 12) {
            dbg64_line_begin64();
            dbg64_str("[DOCK64] minimize fly frame=");
            dbg64_dec((uint64_t)f->frame);
            dbg64_str(" t=");
            dbg64_dec((uint64_t)t);
            dbg64_str(" rect=");
            dbg64_dec((uint64_t)cx); dbg64_str(","); dbg64_dec((uint64_t)cy);
            dbg64_str(" ");
            dbg64_dec((uint64_t)cw); dbg64_str("x"); dbg64_dec((uint64_t)ch);
            dbg64_str(" scale=");
            dbg64_dec((uint64_t)(cw * 100 / (f->fw > 0 ? f->fw : 1)));
            dbg64_str(" alpha=");
            dbg64_dec((uint64_t)alpha);
            dbg64_nl();
            dbg64_line_end64();
        }
        dirty_add(f->px - 2, f->py - 2, f->pw + 4, f->ph + 4);   // 擦上一帧
        f->px = cx; f->py = cy; f->pw = cw; f->ph = ch;
        dirty_add(cx - 2, cy - 2, cw + 4, ch + 4);              // 画本帧
        changed = 1;
    }
    int n = 0;
    for (int i = 0; i < g_fly_n; i++) if (g_fly[i].w) g_fly[n++] = g_fly[i];
    g_fly_n = n;
    return changed;
}

// 画飞行中的缩略图（缩放 + 透明度渐隐）——窗口已 minimized，不会再被正常路径画出来
static void fly_draw64(void) {
    if (g_fly_n == 0 || !g_fly_snap_ok) return;
    const uint32_t now = ticks64();
    for (int i = 0; i < g_fly_n; i++) {
        FlyAnim* f = &g_fly[i];
        if (!f->w) continue;
        const int el = (int)(now - f->t0);
        if (el >= f->dur) continue;
        const int t = (int)((int64_t)el * 256 / (f->dur > 0 ? f->dur : 1));
        const int e = theme64_ease64(t);
        const int cx = f->fx + (f->tx - f->fx) * e / 256;
        const int cy = f->fy + (f->ty - f->fy) * e / 256;
        const int cw = f->fw + (f->tw - f->fw) * e / 256;
        const int ch = f->fh + (f->th - f->fh) * e / 256;
        if (cw < 2 || ch < 2) continue;
        const int alpha = 255 - (255 * t / 256);
        for (int j = 0; j < ch; j++) {
            const int sy = j * FLY_SNAP_H / ch;
            if (sy < 0 || sy >= FLY_SNAP_H) continue;
            for (int k = 0; k < cw; k++) {
                const int sx = k * FLY_SNAP_W / cw;
                if (sx < 0 || sx >= FLY_SNAP_W) continue;
                const uint32_t c = g_fly_snap[sy * FLY_SNAP_W + sx];
                gfx64_blend64(cx + k, cy + j,
                              rgb((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF), alpha);
            }
        }
    }
}

// ---- 恢复时的 scale + opacity 弹出（几何插值 + 逐帧重排；窗口内容随尺寸变化）----
static void pop_begin64(Window* w, const char* why) {
    if (!w) return;
    g_pop_w = w;
    g_pop_t0 = ticks64();
    g_pop_dur = (int)theme64_dur64(THEME64_MS_MINIMIZE);   // P7a-5：与最小化飞行同一个 Token（原 MS_NORMAL 225ms）
    g_pop_frame = 0;
    dirty_add(w->x, w->y, w->w, w->h);
    dbg64_line_begin64();
    dbg64_str("[DOCK64] restore pop app=");
    dbg64_dec((uint64_t)w->app_id);
    dbg64_str(" dur=");
    dbg64_dec((uint64_t)g_pop_dur);
    dbg64_str("ms anim=scale0.88->1.00+opacity why=");
    dbg64_str(why);
    dbg64_nl();
    dbg64_line_end64();
}
static int pop_active64(void) {
    return g_pop_w && gui64_window_alive(g_pop_w) && g_pop_dur > 0 &&
           (int32_t)(ticks64() - g_pop_t0) < (int32_t)g_pop_dur;
}
// 返回窗口该按哪个几何画（弹出动画期间是插值出来的"缩小版"）
static void pop_geom64(const Window* w, int* x, int* y, int* ww, int* hh) {
    *x = w->x; *y = w->y; *ww = w->w; *hh = w->h;
    if (!pop_active64() || g_pop_w != w) return;
    int t = (int)((int64_t)(ticks64() - g_pop_t0) * 256 / (g_pop_dur > 0 ? g_pop_dur : 1));
    if (t > 256) t = 256;
    const int e = theme64_ease64(t);
    const int sc = 880 + 120 * e / 256;                 // 0.88 -> 1.00
    *x = w->x + w->w / 2 - w->w * sc / 2560;
    *y = w->y + w->h / 2 - w->h * sc / 2560;
    *ww = w->w * sc / 2560;
    *hh = w->h * sc / 2560;
}
static void pop_tick64(void) {
    if (g_pop_w == nullptr) return;
    if (!gui64_window_alive(g_pop_w)) { g_pop_w = nullptr; return; }
    if ((int32_t)(ticks64() - g_pop_t0) >= (int32_t)g_pop_dur) {
        dbg64_line_begin64();
        dbg64_str("[DOCK64] restore pop done app=");
        dbg64_dec((uint64_t)g_pop_w->app_id);
        dbg64_str(" frames=");
        dbg64_dec((uint64_t)g_pop_frame);
        dbg64_str(" scale=100 opacity=255");
        dbg64_nl();
        dbg64_line_end64();
        dirty_add(g_pop_w->x, g_pop_w->y, g_pop_w->w, g_pop_w->h);
        g_pop_w = nullptr;
        return;
    }
    g_pop_frame++;
    dirty_add(g_pop_w->x - 2, g_pop_w->y - 2, g_pop_w->w + 4, g_pop_w->h + 4);
}

// ---- Dock 悬停窗口列表（同一应用多窗口：可选择恢复"指定窗口"；一应用只有一根小横杠）----
static void winlist_collect64(int idx, Window** out, int* n) {
    *n = 0;
    if (idx <= 0 || idx >= g_dock_n) return;
    if (g_dock[idx].kind == DOCK_KIND_RUN) {          // ★ v0.8.0：运行项 = 就是这一个窗口
        Window* w = gui64_window_by_id64(g_dock[idx].win_id);
        if (w && w->visible) out[(*n)++] = w;
        return;
    }
    const int app = g_dock[idx].app_id;
    for (int i = 0; i < MAX_WINS; i++) {
        if (!g_used[i]) continue;
        Window* w = &g_wins[i];
        if (!w->visible || (int)w->app_id != app) continue;
        out[(*n)++] = w;
    }
}
static void winlist_update64(int mx, int my) {
    static uint32_t dwell_t0 = 0;
    static int      dwell_idx = -1;
    int want = -1;
    // 光标已经在弹出的窗口列表里：保持它开着（否则鼠标一移过去就关，永远点不到行）
    if (g_winlist_idx >= 0 &&
        mx >= g_winlist_x && mx < g_winlist_x + g_winlist_w &&
        my >= g_winlist_y && my < g_winlist_y + g_winlist_h) {
        want = g_winlist_idx;
    } else if (g_dock_hover > 0 && !panels64_any_open64() && !startmenu64_is_open64()) {
        Window* tmp[MAX_WINS];
        int n = 0;
        winlist_collect64(g_dock_hover, tmp, &n);
        if (n > 0) {
            if (dwell_idx != g_dock_hover) { dwell_idx = g_dock_hover; dwell_t0 = ticks64(); }
            if (g_winlist_idx == g_dock_hover) want = g_dock_hover;
            // 悬停 ~150ms（Token：快动效）就弹出窗口列表 —— 需求："鼠标放到 Dock 图标上方就会弹出窗口列表"
            else if (g_dock_hover >= 0 && (int32_t)(ticks64() - dwell_t0) >= (int32_t)theme64_dur64(THEME64_MS_FAST))
                want = g_dock_hover;
        }
    }
    if (want < 0) {
        if (g_winlist_idx >= 0) { g_winlist_idx = -1; g_winlist_logged = 0; gui64_invalidate(); }
        {
            // 悬停换了图标（或第一次悬停）就允许重新打点 —— 否则"窗口列表一直开着"会吞掉后续验收证据
            static int logged_for = -1;
            if (logged_for != g_dock_hover) { logged_for = g_dock_hover; g_winlist_logged = 0; }
        }
        return;
    }
    Window* tmp[MAX_WINS];
    int n = 0;
    winlist_collect64(want, tmp, &n);
    int maxw = 0;
    for (int i = 0; i < n; i++) { const int w2 = text_w(tmp[i]->title); if (w2 > maxw) maxw = w2; }
    g_winlist_w = maxw + THEME64_POP_PAD * 2 + 24;
    if (g_winlist_w < 180) g_winlist_w = 180;
    if (g_winlist_w > 360) g_winlist_w = 360;
    g_winlist_h = n * THEME64_POP_ROW + THEME64_POP_PAD;
    const int icx = dock_item_draw_x64(want) + g_dock_icon / 2;
    g_winlist_x = icx - g_winlist_w / 2;
    g_winlist_y = g_dock_y - THEME64_POP_GAP - g_winlist_h;
    if (g_winlist_x < 4) g_winlist_x = 4;
    if (g_winlist_x + g_winlist_w > g_screen_w - 4) g_winlist_x = g_screen_w - 4 - g_winlist_w;
    if (g_winlist_y < 4) g_winlist_y = 4;
    if (!g_winlist_logged) {
        g_winlist_logged = 1;
        dbg64_line_begin64();
        dbg64_str("[DOCK64] winlist idx=");
        dbg64_dec((uint64_t)want);
        dbg64_str(" n=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" x=");
        dbg64_dec((uint64_t)g_winlist_x);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)g_winlist_y);
        dbg64_str(" w=");
        dbg64_dec((uint64_t)g_winlist_w);
        dbg64_str(" h=");
        dbg64_dec((uint64_t)g_winlist_h);
        dbg64_str(" row=");
        dbg64_dec((uint64_t)THEME64_POP_ROW);
        dbg64_str(" one-bar-per-app=1");
        dbg64_nl();
        dbg64_line_end64();
        for (int i = 0; i < n; i++) {
            dbg64_line_begin64();
            dbg64_str("[DOCK64] winlist item idx=");
            dbg64_dec((uint64_t)want);
            dbg64_str(" row=");
            dbg64_dec((uint64_t)i);
            dbg64_str(" title=");
            dbg64_str(tmp[i]->title);
            dbg64_str(" minimized=");
            dbg64_dec(tmp[i]->minimized ? 1 : 0);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    g_winlist_idx = want;
    g_winlist_row = -1;
    if (mx >= g_winlist_x && mx < g_winlist_x + g_winlist_w &&
        my >= g_winlist_y && my < g_winlist_y + g_winlist_h) {
        const int r = (my - g_winlist_y - THEME64_POP_PAD / 2) / THEME64_POP_ROW;
        if (r >= 0 && r < n) g_winlist_row = r;
    }
}
static void winlist_draw64(void) {
    if (g_winlist_idx < 0) return;
    Window* tmp[MAX_WINS];
    int n = 0;
    winlist_collect64(g_winlist_idx, tmp, &n);
    if (n == 0) return;
    const Theme64Tokens* t = theme64_tokens64();
    p2ui_popup64(g_winlist_x, g_winlist_y, g_winlist_w, g_winlist_h, THEME64_POP_R, THEME64_POP_R,
                 t, t->client_bg, t->dark ? THEME64_A_POP_DARK : THEME64_A_POP);
    for (int i = 0; i < n; i++) {
        const int iy = g_winlist_y + THEME64_POP_PAD / 2 + i * THEME64_POP_ROW;
        if (i == g_winlist_row)
            gfx64_fill_round64(g_winlist_x + 4, iy + 2, g_winlist_w - 8, THEME64_POP_ROW - 4,
                               THEME64_R_BUTTON, t->sel_bg, 110);
        p2ui_text64(g_winlist_x + THEME64_POP_PAD, iy + (THEME64_POP_ROW - p2ui_line_h64()) / 2,
                    tmp[i]->title, tmp[i]->minimized ? t->text_dim : t->text);
        p2ui_fill_circle64(g_winlist_x + g_winlist_w - THEME64_POP_PAD - 4,
                           iy + THEME64_POP_ROW / 2, 3,
                           tmp[i]->minimized ? t->text_dim : t->accent, 220);
    }
}
static int winlist_press64(int mx, int my) {
    if (g_winlist_idx < 0) return 0;
    if (mx < g_winlist_x || mx >= g_winlist_x + g_winlist_w ||
        my < g_winlist_y || my >= g_winlist_y + g_winlist_h) return 0;
    Window* tmp[MAX_WINS];
    int n = 0;
    winlist_collect64(g_winlist_idx, tmp, &n);
    const int r = (my - g_winlist_y - THEME64_POP_PAD / 2) / THEME64_POP_ROW;
    if (r < 0 || r >= n) return 1;
    Window* w = tmp[r];
    const bool was_min = w->minimized;
    dbg64_line_begin64();
    dbg64_str("[DOCK64] winlist restore idx=");
    dbg64_dec((uint64_t)g_winlist_idx);
    dbg64_str(" row=");
    dbg64_dec((uint64_t)r);
    dbg64_str(" title=");
    dbg64_str(w->title);
    dbg64_str(" was_minimized=");
    dbg64_dec(was_min ? 1 : 0);
    dbg64_nl();
    dbg64_line_end64();
    w->minimized = false;
    gui64_set_active(w);
    if (was_min) pop_begin64(w, "winlist");
    g_winlist_idx = -1;
    g_winlist_logged = 0;
    gui64_invalidate();
    return 1;
}

// ==================== 外壳自检 ====================
int gui64_selftest() {
    int fails = 0;
    // 1) 建/销 + app 计数
    Window* a = gui64_create_window("t1", 10, 10, 200, 200, nullptr, nullptr, nullptr, APP_ID_CALC);
    Window* b = gui64_create_window("t2", 20, 20, 300, 260, nullptr, nullptr, nullptr, APP_ID_CALC);
    if (!a || !b) fails |= 1;
    if (gui64_app_windows(APP_ID_CALC) != 2) fails |= 2;
    if (gui64_window_count() != 2) fails |= 4;
    // 2) 客户区几何：client_w = w - 2, client_h = h - 25
    if (a && (a->client_w != a->w - DECO_W || a->client_h != a->h - DECO_H - BORDER)) fails |= 8;
    // 3) fit_window_to_client 精确命中
    if (a) {
        gui64_set_min_size(a, 100, 100);
        if (!gui64_fit_window_to_client(a, 286, 368)) fails |= 16;
        if (a->client_w != 286 || a->client_h != 368) fails |= 32;
        // 违反最小尺寸时必须拒绝
        gui64_set_min_size(a, 400, 400);
        if (gui64_fit_window_to_client(a, 10, 10)) fails |= 64;
        gui64_set_min_size(a, 100, 100);
    }
    // 4) z 序：后建的在前
    if (gui64_top_window() != b) fails |= 128;
    // 5) close_app 关掉全部对应窗口
    if (gui64_close_app(APP_ID_CALC) != 2) fails |= 256;
    if (gui64_window_count() != 0) fails |= 512;
    // 6) 死指针判定
    if (gui64_window_alive(a)) fails |= 1024;
    // 7) 语言切换
    const bool save = g_lang_zh;
    gui64_set_lang_zh(false);
    if (gui64_lang_zh()) fails |= 2048;
    if (gui64_tr("E", "Z")[0] != 'E') fails |= 4096;
    gui64_set_lang_zh(save);
    // 8) 菜单表完整性
    // 8) ★ 缺陷 1：老菜单表（menu_zh/menu_en/MENU_ITEMS）已删除 —— 检查位保留但不参与失败判定；
    //    新开始菜单的条目/几何自检在 startmenu64_selftest64()（[START64] selftest PASS）。
    // 9) 脏矩形：★ v0.8.0 起的契约 = **相交才合并、不相交排队**（最多 4 块）。
    //    为什么改契约：原来只一个包围盒，开始菜单时间与 Dock 时钟在同一秒内都脏会合成
    //    824x491（屏 39%）的巨块，一次重绘 ~490ms（实测）。现在分成多块逐次画。
    g_dirty_any = false;
    g_pend_n = 0;
    gui64_dirty(10, 10, 20, 20);
    if (!g_dirty_any || g_dirty_x0 != 10 || g_dirty_y0 != 10 || g_dirty_x1 != 30 || g_dirty_y1 != 30)
        fails |= 16384;
    gui64_dirty(40, 30, 10, 10);          // 不相交 -> 排队，当前框不变
    if (g_pend_n != 1 || g_dirty_x1 != 30 || g_dirty_y1 != 30) fails |= 16384;
    gui64_dirty(25, 25, 10, 10);          // 与当前框相交 -> 并进当前框
    if (g_dirty_x1 != 35 || g_dirty_y1 != 35 || g_dirty_x0 != 10 || g_dirty_y0 != 10) fails |= 16384;
    g_dirty_any = false;
    g_pend_n = 0;

    dbg64_str("[GUI64] selftest ");
    dbg64_str(fails == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fails);
    dbg64_str(" slots=");
    dbg64_dec((uint64_t)MAX_WINS);
    dbg64_nl();
    return fails;
}

static int deskpos_x64(int i) { int x = 0, y = 0; desktopops64_pos64(i, &x, &y); return x; }
static int deskpos_y64(int i) { int x = 0, y = 0; desktopops64_pos64(i, &x, &y); return y; }

// ==================== 主循环 ====================
[[noreturn]] void gui64_run(const BootInfo* bi) {
    (void)bi;
    // ---- 先读系统配置（config64 -> store64 持久化；默认表见 kernel/config64.cpp）----
    // 必须在算屏幕尺寸之前读：display.zoom 会改变**渲染分辨率**（fb_width/fb_height）。
    {
        const int z = cfg64_zoom64();
        if (z != fb_get_zoom()) fb_set_zoom(z);
        g_lang_zh    = cfg64_lang_zh64() ? true : false;
        g_text_mirror = cfg64_text_mirror64() ? true : false;
        g_mouse_sens  = cfg64_mouse_sens64();
        // ★ P7a-15（持久化审计）：字号原来**只有打开"设置 -> 字体"页那一步才应用**（settings64:3188），
        //   重启后一直用默认 16px —— 这里是"读的顺序晚于使用"的典型：实测改了字号重启就回默认。
        //   修法：与 lang/mirror/sens 同一处、在同一时机（算屏幕尺寸之前）从 config64 读回并应用。
        font_set_size64(cfg64_font_size64());
        g_mouse_sens_off = (g_mouse_sens != 1700);
    }
    g_screen_w = fb_width();
    g_screen_h = fb_height();
    mouse_set_bounds(g_screen_w, g_screen_h);
    for (int i = 0; i < MAX_WINS; i++) g_used[i] = false;
    g_z = nullptr;
    g_icon_sel = -1;
    g_icon_drag_idx = -1;
    g_icon_drag_moved = false;
#if GHOST64_DRAG
    desktopops64_ghost_clear64();
    g_icon_ghost_dx = 0; g_icon_ghost_dy = 0;
#endif
    // ★ P5：桌面图标集合（项/位置/回收站内容）由 desktopops64 从 config64 载入
    // ---- ★ 应用注册表（/etc/apps.json，构建期内置 + vpkg 用户应用追加）----
    // 必须在 desktopops64_init64 之前：桌面快捷方式（用户安装的应用）从注册表建。
    (void)app64_registry_init64();
    (void)app64_reg_selftest64();
    desktopops64_init64();
    {
        dbg64_line_begin64();
        dbg64_str("[CONF64] apply lang=");
        dbg64_str(g_lang_zh ? "zh" : "en");
        dbg64_str(" zoom=");
        dbg64_dec((uint64_t)fb_get_zoom());
        dbg64_str(" mirror=");
        dbg64_dec(g_text_mirror ? 1 : 0);
        dbg64_str(" sens=");
        dbg64_dec((uint64_t)g_mouse_sens);
        dbg64_str(" font=");
        dbg64_dec((uint64_t)cfg64_font_size64());   // P7a-15：字号是**启动期生效**的（见上面 font_set_size64）
        dbg64_str(" icon0=");
        dbg64_dec((uint64_t)deskpos_x64(0)); dbg64_str(","); dbg64_dec((uint64_t)deskpos_y64(0));
        dbg64_str(" icon1=");
        dbg64_dec((uint64_t)deskpos_x64(1)); dbg64_str(","); dbg64_dec((uint64_t)deskpos_y64(1));
        dbg64_str(" icon2=");
        dbg64_dec((uint64_t)deskpos_x64(2)); dbg64_str(","); dbg64_dec((uint64_t)deskpos_y64(2));
        dbg64_str(" startup=t");
        dbg64_dec((uint64_t)cfg64_startup64("terminal"));
        dbg64_str(",m");
        dbg64_dec((uint64_t)cfg64_startup64("monitor"));
        dbg64_str(",d");
        dbg64_dec((uint64_t)cfg64_startup64("desktop"));
        dbg64_str(",h");
        dbg64_dec((uint64_t)cfg64_startup64("health"));
        dbg64_nl();
        dbg64_line_end64();
        if (g_mouse_sens_off) {
            dbg64_line_begin64();
            dbg64_str("[CONF64] mouse sens=");
            dbg64_dec((uint64_t)g_mouse_sens);
            dbg64_str("permille applied (baseline 1700 = driver default)");
            dbg64_nl();
            dbg64_line_end64();
        }
    }

    // ---- ★ 本批（真图标）：读外置图标包（系统镜像内核区尾部的固定区间；读不到就一路回落程序化绘制）----
    // 位置讲究：进桌面前、theme/dock 之前 —— 之后所有绘制（Dock/桌面图标/开始菜单/面板/设置）都用它。
    // 为什么不在 kernel64.cpp 里初始化：那一层不链本模块（icons64 只进系统内核），且此处已在启动路径上。
    (void)icons64_init64();
    (void)icons64_selftest64();

    dbg64_str("[GUI64] desktop init ");
    dbg64_dec((uint64_t)g_screen_w);
    dbg64_str("x");
    dbg64_dec((uint64_t)g_screen_h);
    dbg64_str(" taskbar=");
    dbg64_dec((uint64_t)TASKBAR_H);
    dbg64_str(" title_h=");
    dbg64_dec((uint64_t)TITLE_H);
    dbg64_nl();
    // ---- ★ 本批：主题 Token 生效 + 壁纸（VimtuFS2 优先，兜底内置）+ Dock 几何 + 图像解码自检 ----
    // 顺序：theme64_init64（读 ui.theme/ui.reduce_motion）→ wall（读 ui.wall.path → img64 解码）→ dock。
    theme64_init64();
    {
        const Theme64Tokens* t0 = theme64_tokens64();
        char wpath[CFG64_STR_MAX];
        wpath[0] = 0;
        cfg64_wall_path64(wpath, (int)sizeof(wpath));
        bool loaded = false;
        if (wpath[0]) {
            Img64 wim{};
            if (img64_load_vfs_fit64(wpath, 2048, &wim) == 0) {
                loaded = (gfx64_wall_set_source64(wim.px, wim.w, wim.h, 1, "vfs:wallpaper") == 0);
                img64_free64(&wim);
            }
        }
        if (!loaded) {
            // 未配置/读不到 → 内核内置兜底壁纸（程序化渐变 + 柔光斑 + 定位标记）
            gfx64_wall_build_default64();
            dbg64_line_begin64();
            dbg64_str("[GFX64] init surface=");
            dbg64_dec((uint64_t)g_screen_w);
            dbg64_str("x");
            dbg64_dec((uint64_t)g_screen_h);
            dbg64_str(" wall=");
            dbg64_dec((uint64_t)gfx64_wall_src_w64());
            dbg64_str("x");
            dbg64_dec((uint64_t)gfx64_wall_src_h64());
            dbg64_str(" src=");
            dbg64_str(gfx64_wall_src_desc64());
            dbg64_str(" theme=");
            dbg64_dec((uint64_t)theme64_id64());
            dbg64_str(" name=");
            dbg64_str(t0->name);
            dbg64_nl();
            dbg64_line_end64();
        }
        const int rc_img = img64_selftest64();
        if (rc_img != 0) {
            dbg64_str("[IMG64] selftest mask=");
            dbg64_dec((uint64_t)rc_img);
            dbg64_nl();
        }
        // ★ P3：设置页持久化的项在这里生效（字体大小档 + 自定义渐变壁纸）。必须在壁纸装载决定
        //   **之后**（否则会被 gfx64_wall_build_default64 覆盖）、锁屏/桌面首帧之前（字号要先生效）。
        settings64_boot_apply64();
        dock_start_icon_init64();
        dock_geom_init64();
        g_dock_hover = -1;
        // ★ P2：开始菜单（几何/自检）与四个二级弹窗 + 设备 toast（锚点全在这里定型）
        startmenu64_init64();
        panels64_init64();
    }
    // ---- 开机 logo（P7a-6 目标时长：淡入 300ms + 停留 600ms + 淡出 300ms = 1.2s，任意键跳过）----
    boot_logo_fade_in();
    // ---- ★ 本批（P1c）：锁屏 -> 登录（开机顺序：滚屏 -> 开机动画 -> 锁屏 -> 登录 -> 桌面）----
    // 这个调用**不返回**直到登录成功，所以下面的自检/首帧/[GUI64] ready（桌面出现）一定晚于
    // "[LOCK64] lock screen shown"。安装介质内核不链 locklogin64（见 build64.sh），
    // 所以安装向导路径上不会出现锁屏。
    locklogin64_run64();
    desktop_transition64();   // ★ v0.9.3：登录 -> 桌面 400ms 过渡


    g_in_selftest = true;          // 自检里的临时窗口 / 语言来回切 不触发会话与配置钩子
    const int st = gui64_selftest() | desktopops64_selftest64();
    g_in_selftest = false;
    if (st != 0) {
        dbg64_str("[GUI64] selftest FAILED mask=");
        dbg64_dec((uint64_t)st);
        dbg64_nl();
    }

    fb_clear(theme64_tokens64()->desktop_base);   // 首帧背景：主题底色（随后 render 铺壁纸+适应模式）
    g_cur_x = mouse_get_x();
    g_cur_y = mouse_get_y();
    g_prev_cur_x = g_cur_x;
    g_prev_cur_y = g_cur_y;
    gui64_invalidate();
    render();
    gfx64_report64("first_frame");   // 缓存统计（blur_hit/miss、shadow_hit/miss、wall_builds）

    // 这两行都是自动验收的断言行：
    //   "[GUI64] ready"      —— 桌面验收（tests/desktop64_test.py）
    //   "[OS] ready (idle)"  —— 历史断言（install_flow_test / vmware_install_test 依赖，勿删）
    // ★ v0.9.29：这两行**必须**包在行级原子里。实测缺陷（fs_tree_test 阶段 3 偶发红）：
    //   没包的时候，本流程写完 "[GUI64] ready" 的 `[` 就被 PIT 抢占切到 kheart 线程，那边写完
    //   一整行 "[TASK64] kheart beat=..." 再把控制权还回来 —— 串口里变成
    //   `[[TASK64] kheart beat=62 ...` + `GUI64] ready` 两行，"[GUI64] ready" 从此搜不到，
    //   桌面明明起来了却判 FAIL（证据见 fstree 日志第 2846/2847 行）。行级锁在 debug64.h。
    dbg64_line_begin64();
    dbg64_str("[GUI64] ready");
    dbg64_nl();
    dbg64_str("[OS] ready (idle)");
    dbg64_nl();
    dbg64_line_end64();
    // ★ v0.9.35 诊断（默认关）：`/etc/gpu3d_probe` 的取证启动会在桌面就绪这一刻再武装一次
    //   后备缓冲/LFB 采样（6 次、每 64 帧一次）。留下一份可复用的取证钩子，不写死常量。
    {
        uint32_t mt = 0, msz = 0;
        if (vfs64_stat("/etc/gpu3d_probe", &mt, &msz) == 0) fb64_mixprobe_arm64(6);
    }
    // ---- 启动项（config64 的 startup.*）+ 会话恢复（session64 的策略）----
    // 放在 "[GUI64] ready" 之后：既有验收看到的启动顺序不变，多出来的只有"按配置自动开窗"。
    if (cfg64_startup64("terminal")) app_term_open64();
    if (cfg64_startup64("monitor")) app_monitor_open64();
    if (cfg64_startup64("health")) (void)sysstate64_health_report64(1, nullptr, 0);
    (void)session64_restore64();
    gui64_invalidate();

    uint32_t next_frame = ticks64();
    uint32_t next_tick = ticks64();
    uint32_t next_cpu_sample = ticks64() + ms_to_ticks64(500);
    uint32_t next_fps = ticks64() + ms_to_ticks64(1000);

    for (;;) {
        const uint32_t now = ticks64();
        // ---- 看门狗心跳（gui64 帧/tick 就是它的心跳源）+ 状态机推进 + 会话/配置推进 ----
        panic64_watchdog_kick64();
        if (sysstate64_tick64()) {
            // 本帧刚进入 RUNNING（桌面首帧）：健康报告已在 tick 里打过；这里武装看门狗
            panic64_watchdog_arm64();
        }
        session64_tick64();          // 关窗后的"清状态"延迟落到这里（避免在销毁路径里递归销毁）
        (void)config64_tick64();     // 配置改动后的延迟落盘（3 秒去抖）
        // ★ 本批：主题/壁纸模式被外部改过（终端 cfg set / 热键）→ 实时生效 + 整屏重建（壁纸+玻璃缓存）
        if (theme64_tick64() | gfx64_wall_tick64()) {
            g_dock_geom_logged = false;
            dock_geom_init64();
            gui64_invalidate();
        }
        // ★ P5：桌面图标集合被外部改过（设置页按钮 / 终端 `cfg set ui.desktop.icons ...`）→ 实时同步
        if (desktopops64_tick64()) {
            desktopops64_clamp64(g_screen_w, g_screen_h);
            gui64_invalidate();
        }
        // ★ P2：开始菜单/弹窗锚在菜单几何上 —— 分辨率/缩放变了（dock 几何重建）时，收起它们免得错位
        if (startmenu64_is_open64() || panels64_any_open64()) {
            static int last_sw = -1, last_sh = -1;
            if (last_sw < 0) {
                last_sw = g_screen_w;      // 第一次看到：只记录，不关（否则一打开就被自己关掉）
                last_sh = g_screen_h;
            } else if (last_sw != g_screen_w || last_sh != g_screen_h) {
                if (startmenu64_is_open64()) startmenu64_close64("screen-change");
                (void)panels64_close_all64("screen-change");
                last_sw = g_screen_w;
                last_sh = g_screen_h;
            }
        }
        // 只有这一个 hook：终端 `loginctl lock` 把状态切回 LOCK 之后，这里会接管输入与整屏重绘，
        // 桌面外壳在锁屏期间既不派发按键也不画窗口。
        // 解锁（登录成功）后的第一帧：整屏重绘一次，把锁屏/登录画面换成桌面。
        {
            static int lock_active = 0;
            if (locklogin64_active64()) {
                if (lock_active == 0) {
                    // ★ P2：切到锁屏/登录层 -> 收起开始菜单与所有弹窗（不留残影/不吃键）
                    if (startmenu64_is_open64()) startmenu64_close64("lock");
                    (void)panels64_close_all64("lock");
                }
                lock_active = 1;
                (void)locklogin64_tick64();
                __asm__ volatile("pause");
                continue;
            }
            if (lock_active) {
                lock_active = 0;
                gui64_invalidate();          // 从锁屏/登录回到桌面：整屏重绘
            }
        }
        handle_mouse();
        handle_keyboard();

        // 每 ~60Hz：跑应用的 tick 回调 + 重绘
        if ((int32_t)(now - next_frame) >= 0) {
            next_frame = now + (PIT_HZ_64 / 60);
            // ★ P2：开始菜单 + 二级弹窗/设备 toast 的每帧推进（动画、时间、设备轮询、toast 生命周期）
            startmenu64_tick64();
            panels64_tick64();
            // 应用的定时回调（计时器等）
            for (Window* w = g_z; w; w = w->next) {
                if (!w->visible) continue;
                if (w->on_tick) {
                    const uint64_t t0 = rdtsc64();
                    w->on_tick(w);
                    w->cpu_cycles += rdtsc64() - t0;
                }
            }
            // 时钟/监视器每秒重画一次
            if ((int32_t)(now - next_tick) >= 0) {
                next_tick = now + PIT_HZ_64;
                dirty_add(g_dock_clock_x, g_dock_y, g_dock_clock_w, g_dock_h);   // 右下角时钟玻璃片
                if (gui64_window_alive(g_mon_win)) gui64_invalidate_window(g_mon_win);
                if (explorer64_window64()) gui64_invalidate_window(explorer64_window64());
                if (gui64_window_alive(g_about_win)) gui64_invalidate_window(g_about_win);
            }
            // ★ 修复（②）：帧尾的 render() 必须**再判一次**锁屏。帧首那个 hook（见上面
            //   locklogin64_active64() 的块）只覆盖"进帧时就已经锁着"的情况；若锁定是**本帧内**
            //   被触发的（设置页/开始菜单的"锁定"项、终端 `loginctl lock`、快捷键），帧首看到的是
            //   DESKTOP，于是这一行仍会把桌面/窗口/Dock/开始菜单画在**刚画好的锁屏之上**
            //   —— 用户看到的就是"锁定后锁屏仍显示 Dock/开始菜单"的残留。
            //   锁屏层自己每帧都会重画（locklogin64_tick64 -> paint64，含指针），所以这里整帧跳过渲染。
            if (g_dirty_any || g_first_frame) {
                g_first_frame = false;
                if (locklogin64_active64()) {
                    g_pend_n = 0;
                    g_dirty_any = false;      // 锁屏期间桌面层一概不画（脏区直接丢弃，由锁屏层整屏/局部重绘接管）
                } else {
                    render();
                }
            }
        }

        // 每 500ms：算 CPU 占比 + 各窗口 CPU%
        if ((int32_t)(now - next_cpu_sample) >= 0) {
            next_cpu_sample = now + ms_to_ticks64(500);
            if (g_total_cycles > 0) {
                uint8_t p = (uint8_t)(g_busy_cycles * 100 / g_total_cycles);
                g_busy_pct = p > 100 ? 100 : p;
            }
            g_busy_cycles = 0;
            g_total_cycles = 0;
            uint64_t total = 0;
            for (Window* w = g_z; w; w = w->next) total += w->cpu_cycles;
            for (Window* w = g_z; w; w = w->next) {
                w->cpu_pct = total ? (uint8_t)(w->cpu_cycles * 100 / (total ? total : 1)) : 0;
                w->cpu_cycles = 0;
            }
        }
        // 每秒：帧率 + ★ P7a-14 性能/输入取证（前 60 秒每秒一行，之后停 —— 日志有界）
        if ((int32_t)(now - next_fps) >= 0) {
            next_fps = now + ms_to_ticks64(1000);
            g_fps = g_frames;
            g_frames = 0;
            g_fps_count++;
            const uint64_t tsc_now = rdtsc64();
            const uint64_t tsc_dt = (g_perf_tsc && tsc_now > g_perf_tsc) ? (tsc_now - g_perf_tsc) : 0;
            g_perf_tsc = tsc_now;
            g_perf_sec++;
            if (g_perf_sec >= 2 && g_perf_sec <= 1800) {   // 前 1800 秒每秒一行，之后停（日志有界）
            // ★ W3 第二批：180 -> 1800。perf 行是夹具拿光标绝对坐标的唯一实时手段（cur=x,y），
            //   TCG 下开机到桌面就要 ~150 s，180 s 的预算根本不够拖拽/点击用。
                const uint32_t rn = g_perf_rn ? g_perf_rn : 1;
                const uint64_t cyc_per_frame = g_perf_rcyc / rn;
                // µs = 周期 / (周期每秒) * 1e6；TSC 频率就用本秒实测值（不写死任何机器常数）
                const uint64_t us = (tsc_dt && cyc_per_frame < (uint64_t)1 << 40)
                                        ? (cyc_per_frame * 1000000ull / tsc_dt) : 0;
                const uint64_t tsc_mhz = tsc_dt / 1000000ull;
                dbg64_line_begin64();
                dbg64_str("[UI] perf sec=");
                dbg64_dec((uint64_t)g_perf_sec);
                dbg64_str(" ev=");
                dbg64_dec((uint64_t)g_perf_ev);
                dbg64_str("/s fps=");
                dbg64_dec((uint64_t)g_fps);
                dbg64_str(" rn=");
                dbg64_dec((uint64_t)g_perf_rn);
                dbg64_str(" redraw_us=");
                dbg64_dec(us);
                dbg64_str(" full=");
                dbg64_dec((uint64_t)g_perf_full);
                dbg64_str("/");
                dbg64_dec((uint64_t)g_perf_rn);
                dbg64_str(" full_pct=");
                dbg64_dec((uint64_t)(g_perf_rn ? (g_perf_full * 100ull / g_perf_rn) : 0));
                dbg64_str(" mv=");
                dbg64_dec((uint64_t)g_perf_mv_x); dbg64_str(","); dbg64_dec((uint64_t)g_perf_mv_y);
                dbg64_str(" cur=");
                dbg64_dec((uint64_t)g_cur_x); dbg64_str(","); dbg64_dec((uint64_t)g_cur_y);
                dbg64_str(" sens=");
                dbg64_dec((uint64_t)g_mouse_sens);
                dbg64_str(" tsc_mhz=");
                dbg64_dec(tsc_mhz);
                dbg64_nl();
                dbg64_line_end64();
                // ★ v0.8.0 排查：上一秒内 render() 各段累计耗时（us）+ 两个缓存的命中率
                {
                    const uint64_t d = tsc_dt ? tsc_dt : 1;
                    uint32_t bh = 0, bm = 0, sh = 0, sm = 0;
                    gfx64_perf_stats64(&bh, &bm, &sh, &sm, 1);
                    static const char* NM7[7] = {" bg=", " shdw=", " win=", " dock=", " sm=", " misc=", " flip="};
                    dbg64_line_begin64();
                    dbg64_str("[UI] rseg sec=");
                    dbg64_dec((uint64_t)g_perf_sec);
                    dbg64_str(" n=");
                    dbg64_dec((uint64_t)g_rseg_n);
                    for (int i = 0; i < 7; i++) {
                        dbg64_str(NM7[i]);
                        dbg64_dec(g_rseg_cyc[i] * 1000000ull / d);
                    }
                    dbg64_str(" maxtot=");
                    dbg64_dec(g_rseg_max * 1000000ull / d);
                    dbg64_str(" bh=");
                    dbg64_dec((uint64_t)bh);
                    dbg64_str(" bm=");
                    dbg64_dec((uint64_t)bm);
                    dbg64_str(" sh=");
                    dbg64_dec((uint64_t)sh);
                    dbg64_str(" shm=");      // 阴影 mask 缓存未命中数（与上面分段里的 " sm=" 开始菜单耗时分清）
                    dbg64_dec((uint64_t)sm);
                    dbg64_str(" fr=");
                    {
                        uint32_t frs = 0, fdr = 0;
                        font64_perf_stats64(&frs, &fdr, 1);
                        dbg64_dec((uint64_t)frs);
                        dbg64_str("/");
                        dbg64_dec((uint64_t)fdr);
                    }
                    dbg64_str(" amax=");
                    dbg64_dec((uint64_t)g_rseg_amax);
                    dbg64_str(" dw=");
                    dbg64_dec((uint64_t)g_dock_w);
                    dbg64_str(" items=");
                    dbg64_dec((uint64_t)g_dock_n);
                    dbg64_nl();
                    dbg64_line_end64();
                    for (int i = 0; i < 7; i++) g_rseg_cyc[i] = 0;
                    g_rseg_n = 0; g_rseg_max = 0; g_rseg_amax = 0;
                }
            }
            g_perf_ev = 0; g_perf_rcyc = 0; g_perf_rn = 0; g_perf_full = 0;
            g_perf_mv_x = 0; g_perf_mv_y = 0;
            // ★ P7a-14 附带修：terminal 的 `set mouse.sens <n>` 只写 config64，**运行期不生效**
            //   （gui64 只在启动读一次；文档/终端帮助里却把它列为即时示例，与 theme/lang 的
            //   "外部改动即时生效"不一致）。这里每秒比对一次，改了就走与设置滑轨同一条生效路径
            //   （同一个 cfg64 真源 + 重置缩放基准）。设置滑轨那条路（gui64_set_mouse_sens64）
            //   写的就是同一个值，所以这里对它永远是 no-op。
            {
                const int cs = cfg64_mouse_sens64();
                if (cs != g_mouse_sens) {
                    gui64_set_mouse_sens64(cs);
                    dbg64_line_begin64();
                    dbg64_str("[CONF64] mouse sens applied from cfg=");
                    dbg64_dec((uint64_t)g_mouse_sens);
                    dbg64_str(" (terminal `set mouse.sens` / 外部改写 config64 -> 运行期生效)\n");
                    dbg64_line_end64();
                }
            }
        }
        __asm__ volatile("pause");
    }
}
