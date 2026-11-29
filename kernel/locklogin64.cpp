// locklogin64.cpp - 锁屏 / 登录界面 / 密码框 的实现（Windows 11 风格；数字与打点见 locklogin64.h）
//
// 结构（从上到下）：
//   1) 小工具 + 打点上限
//   2) 像素/文字原语（后备缓冲直写 + "字形墨高"可控的大号文字：先按 natural size 光栅化到左上角
//      scratch，读回墨迹掩膜，再**按墨高缩放**画到目标位置 —— 这样"时间 64–80px / 年月日 16–20px"
//      是按**字形墨高**（不是行高）成立的，且可被自动验收按像素量出来）
//   3) 背景：清晰 = gfx64 的整屏壁纸面；模糊 = 自算的 20px 盒式模糊（一次性，缓存在 g_blur）
//      "清晰 <-> 模糊" 用逐像素线性插值 + Token 缓动做动画（250–350ms，可反向）
//   4) 头像（内置程序化 3 种 / VimtuFS2 图片）/ 亚克力面板 / 登录按钮 / 密码框
//   5) 状态机（LOCK -> LOGIN -> DESKTOP）+ 输入 + 每帧 tick
#include "locklogin64.h"
#include "trans64.h"      // ★ v0.9.3：统一状态机 + delta_time 时间轴（两段过渡共用）
#include "userdb64.h"
#include "userconf64.h"   // /etc/user.conf（安装向导写的用户名/口令策略/时区）
#include "theme64.h"
#include "gfx64.h"
#include "img64.h"
#include "config64.h"
#include "fb.h"
#include "font.h"
#include "input.h"
#include "debug64.h"
#include "mem_64.h"
#include "x86_64.h"
#include "panic64.h"      // 看门狗心跳（锁屏循环里也要踢）
#include "hda64.h"        // ★ 系统音效：解锁/开机完成 -> startup（用已有驱动播内置素材）

// ==================== 打点（每类上限，防刷屏）====================
enum { LK_LOG_LOCK = 0, LK_LOG_LOGIN, LK_LOG_ANIM, LK_LOG_ERR, LK_LOG_N };
// 每类上限（防刷屏）：LOCK（锁屏事件）/ LOGIN（登录流程）/ ANIM（动画采样）/ ERR
//   实测：LOGGIN 类在"多次锁屏+多次登录+口令流程"的验收里 16 条不够（`password wrong` 会被吞掉），
//   所以给到 64；动画采样本身在 anim_tick64 里还有"每 60ms 一条"的节流。
static const int kLkCap[LK_LOG_N] = { 24, 64, 48, 32 };
static int g_lk_used[LK_LOG_N];

static int lk_log_ok64(int kind) {
    if (kind < 0 || kind >= LK_LOG_N) return 0;
    if (g_lk_used[kind] >= kLkCap[kind]) {
        if (g_lk_used[kind] == kLkCap[kind]) {
            g_lk_used[kind]++;
            dbg64_line_begin64();
            dbg64_str("[LOCK64] log budget reached kind=");
            dbg64_dec((uint64_t)kind);
            dbg64_str(" cap=");
            dbg64_dec((uint64_t)kLkCap[kind]);
            dbg64_nl();
            dbg64_line_end64();
        }
        return 0;
    }
    g_lk_used[kind]++;
    return 1;
}

// ==================== 小工具 ====================
static int   s_len(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static int   s_eq(const char* a, const char* b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
    return a[i] == b[i];
}
static void  put2d64(char* out, int v) {         // 两位十进制（不足补 0）
    out[0] = (char)('0' + (v / 10) % 10);
    out[1] = (char)('0' + v % 10);
}
static void  put4d64(char* out, int v) {
    out[0] = (char)('0' + (v / 1000) % 10);
    out[1] = (char)('0' + (v / 100) % 10);
    out[2] = (char)('0' + (v / 10) % 10);
    out[3] = (char)('0' + v % 10);
}

// Zeller 同余：0=周日 … 6=周六（QEMU/真机的 RTC 星期字段不一定可信，这里用日期自己算）
static int weekday_ymd64(int y, int m, int d) {
    if (m < 1 || m > 12 || d < 1 || d > 31) return -1;
    int yy = y, mm = m;
    if (mm < 3) { mm += 12; yy -= 1; }
    const int k = ((yy % 100) + 100) % 100;
    const int j = yy / 100 + (yy < 0 ? -1 : 0);
    int h = (d + (13 * (mm + 1)) / 5 + k + k / 4 + j / 4 + 5 * j) % 7;
    h = ((h % 7) + 7) % 7;
    return (h + 6) % 7;                          // 0=周日
}
static const char* weekday_zh64(int wd) {
    switch (wd) {
        case 0: return "星期日";
        case 1: return "星期一";
        case 2: return "星期二";
        case 3: return "星期三";
        case 4: return "星期四";
        case 5: return "星期五";
        case 6: return "星期六";
        default: return "星期?";
    }
}
static const char* weekday_en64(int wd) {
    switch (wd) {
        case 0: return "Sunday";
        case 1: return "Monday";
        case 2: return "Tuesday";
        case 3: return "Wednesday";
        case 4: return "Thursday";
        case 5: return "Friday";
        case 6: return "Saturday";
        default: return "?";
    }
}

// ==================== 状态 ====================
static int      g_state = LOCKLOGIN_STATE_LOCK;
static int      g_sel = 0;                 // 选中的"可见用户"下标（0 起）
static int      g_pw_active = 0;           // 密码框是否弹出
static char     g_pw[40];                  // 输入的密码（只在内存里，绝不打日志）
static int      g_pw_len = 0;
static int      g_pw_fail = 0;             // 1 = 上一次输错（显示提示）
static uint32_t g_pw_attempts = 0;
static uint32_t g_caret_t0 = 0;
static int      g_caret_on = 1;

static uint32_t g_lock_t0 = 0;             // 进入锁屏的时刻（自动登录计时）
static int      g_auto_login = 0;          // ★ 缺陷 4 修复：ui.login.auto **默认 0** = 必须等用户显式输入
                                           //   （回车/点登录按钮）才进桌面；无密码用户也不许自动跳过。
                                           //   置 1 才恢复"空闲 N 秒自动登录"的旧行为（只对无密码用户）。
static uint32_t g_auto_ms = 8000;          // ui.login.auto_delay_ms（仅 auto=1 时有意义）
static int      g_auto_fired = 0;

static int      g_blur_cur = 0;            // 当前背景模糊强度 0..255
static int      g_anim_active = 0;
static int      g_anim_from = 0, g_anim_to = 0;
static uint32_t g_anim_t0 = 0;
static uint32_t g_anim_ms = LOCKLOGIN_ANIM_MS;
static int      g_anim_dir_in = 1;
static uint32_t g_anim_logged = 0;
static int      g_anim_last_v = -1;
static uint32_t* g_blur = nullptr;         // 20px 模糊后的整屏背景
static int       g_blur_w = 0, g_blur_h = 0;
static int       g_blur_ok = 0;
static const uint32_t* g_blur_src = nullptr;
static int       g_blur_fail_logged = 0;
static int       g_time_y = 0, g_time_mo = 0, g_time_d = 0;   // RTC 日期（int：直接喂 rtc_get_date64）
static uint32_t  g_blur_ms = 0;

static int      g_time_h = 0, g_time_mi = 0, g_time_s = 0;
static int      g_time_wd = 0;
static char     g_time_str[8] = "00:00";
static char     g_date_str[40] = "";
static uint32_t g_sec_tick = 0;            // 每秒刷新一次的 tick 标记

static int      g_cur_x = -1, g_cur_y = -1;
static int      g_prev_cur_x = -1, g_prev_cur_y = -1;   // 光标旧位置（局部重绘用）
static uint32_t g_bg_tile_var = 0;         // 锁屏时的背景局部方差（清晰证据）
static int      g_wall_logged = 0;
static int      g_lock_logged = 0;

// 布局（每次 paint 时按屏幕尺寸算一遍）
struct LkGeom64 {
    int W, H;
    // 锁屏
    int panel_x, panel_y, panel_w, panel_h;
    int time_cx, time_y, date_cx, date_y;
    int time_box_x, time_box_y, time_box_w, time_box_h;
    int date_box_x, date_box_y, date_box_w, date_box_h;
    // 登录
    int av_cx, av_cy, av_d;
    int name_cx, name_y;
    int small_y, small_d, small_gap, small_x0;
    int btn_x, btn_y, btn_w, btn_h;
    int pw_x, pw_y, pw_w, pw_h, pw_btn_x, pw_btn_y, pw_btn_d;
    int err_y, hint_y;
    // 动画中间帧的"覆盖层矩形"（里面的像素在淡入期间保持不变，用来省掉整屏重画）
    int hole_x, hole_y, hole_w, hole_h;
};
static LkGeom64 g_geo;

static void geom64(int W, int H) {
    g_geo.W = W; g_geo.H = H;
    g_geo.panel_w = 720;
    g_geo.panel_h = 240;
    g_geo.panel_x = (W - g_geo.panel_w) / 2;
    g_geo.panel_y = H / 2 - 170;                      // 居中偏上
    if (g_geo.panel_y < 24) g_geo.panel_y = 24;
    g_geo.time_cx = W / 2;
    g_geo.time_y  = g_geo.panel_y + 40;
    g_geo.date_cx = W / 2;
    g_geo.date_y  = g_geo.panel_y + 150;
    g_geo.time_box_x = 0; g_geo.time_box_y = 0; g_geo.time_box_w = 0; g_geo.time_box_h = 0;
    g_geo.date_box_x = 0; g_geo.date_box_y = 0; g_geo.date_box_w = 0; g_geo.date_box_h = 0;

    g_geo.av_d = LOCKLOGIN_AVATAR_PX;
    g_geo.av_cx = W / 2;
    g_geo.av_cy = 190;
    g_geo.name_cx = W / 2;
    g_geo.name_y = g_geo.av_cy + g_geo.av_d / 2 + 18;
    g_geo.small_d = 44;
    g_geo.small_gap = 18;
    g_geo.small_y = g_geo.name_y + 34;
    g_geo.btn_w = LOCKLOGIN_BTN_PX;
    g_geo.btn_h = LOCKLOGIN_BTN_PX;
    g_geo.btn_x = W / 2 - LOCKLOGIN_BTN_PX / 2;
    g_geo.btn_y = g_geo.small_y + g_geo.small_d + 26;
    g_geo.pw_w = LOCKLOGIN_PW_W;
    g_geo.pw_h = LOCKLOGIN_PW_H;
    g_geo.pw_btn_d = LOCKLOGIN_PW_BTN;
    g_geo.pw_x = W / 2 - (LOCKLOGIN_PW_W + 8 + LOCKLOGIN_PW_BTN) / 2;
    g_geo.pw_y = g_geo.btn_y + LOCKLOGIN_BTN_PX + 46;
    g_geo.pw_btn_x = g_geo.pw_x + LOCKLOGIN_PW_W + 8;
    g_geo.pw_btn_y = g_geo.pw_y;
    g_geo.err_y = g_geo.pw_y + LOCKLOGIN_PW_H + 10;
    g_geo.hint_y = H - 44;
    // 覆盖层矩形：头像/用户名/小头像/登录按钮/密码框/错误提示 的并集（两侧各留 8px 余量）
    {
        const int x0 = g_geo.pw_x - 8;
        const int x1 = g_geo.pw_btn_x + g_geo.pw_btn_d + 8;
        const int y0 = g_geo.av_cy - g_geo.av_d / 2 - 20;
        const int y1 = g_geo.err_y + 28;
        g_geo.hole_x = x0 < 0 ? 0 : x0;
        g_geo.hole_y = y0 < 0 ? 0 : y0;
        g_geo.hole_w = (x1 > W ? W : x1) - g_geo.hole_x;
        g_geo.hole_h = (y1 > H ? H : y1) - g_geo.hole_y;
    }
}

// ==================== 后备缓冲直写（裁剪按 paint 开始时设定）====================
static uint32_t* g_fb = nullptr;
static int g_fw = 0, g_fh = 0;
static int g_cx0 = 0, g_cy0 = 0, g_cx1 = 0, g_cy1 = 0;

static inline void putpx64(int x, int y, uint32_t c) {
    if (x < g_cx0 || y < g_cy0 || x >= g_cx1 || y >= g_cy1) return;
    g_fb[(uint64_t)y * g_fw + x] = c;
}
static inline uint32_t blend64(uint32_t bg, uint32_t fg, int a) {
    if (a <= 0) return bg;
    if (a >= 255) return fg;
    const int ia = 255 - a;
    const int r = (int)((fg >> 16) & 0xFF), g = (int)((fg >> 8) & 0xFF), b = (int)(fg & 0xFF);
    const int br = (int)((bg >> 16) & 0xFF), bgc = (int)((bg >> 8) & 0xFF), bb = (int)(bg & 0xFF);
    return 0xFF000000u | ((uint32_t)((r * a + br * ia) / 255) << 16) |
                         ((uint32_t)((g * a + bgc * ia) / 255) << 8) |
                          (uint32_t)((b * a + bb * ia) / 255);
}

// ==================== 背景：清晰 <-> 模糊（20px）====================
// 一维盒式模糊（**就地**；边界复制；ring 保存即将离开窗口的原值）
static void box_blur_line64(uint32_t* v, int n, int r) {
    if (n <= 0 || r <= 0 || r > 30) return;
    if (n <= 2 * r + 2) return;                      // 太短：直接不动（避免越界读）
    static uint32_t ring[32];                        // 保存即将离开窗口的原值（r <= 30 -> 31 个足够）
    const int win = 2 * r + 1;
    const uint32_t edge_l = v[0];
    const uint32_t edge_r = v[n - 1];
    // ★ 除法无关：1/win 预先算成定点倒数（QEMU TCG 里 idiv 极慢，每像素 3 次除法 = 实测 5.7 秒）
    const uint32_t recip = (uint32_t)(65536u / (uint32_t)win);
    int sr = 0, sg = 0, sb = 0;
    for (int i = -r; i <= r; i++) {
        const uint32_t c = (i < 0) ? edge_l : v[i];
        sr += (int)((c >> 16) & 0xFF); sg += (int)((c >> 8) & 0xFF); sb += (int)(c & 0xFF);
    }
    for (int x = 0; x < n; x++) {
        const uint32_t orig = v[x];                  // 原值（还没被覆盖）
        ring[x & 31] = orig;
        // 输出（就地写；右端 x+r+1 还没被写过，所以还是原值）
        v[x] = 0xFF000000u | (((uint32_t)sr * recip >> 16) << 16) |
                              (((uint32_t)sg * recip >> 16) << 8) |
                               ((uint32_t)sb * recip >> 16);
        // 窗口右移：加入 x+r+1（越界复制右边界），剔除 x-r（越界复制左边界）
        const int xn = x + r + 1;
        const uint32_t cadd = (xn < n) ? v[xn] : edge_r;
        const uint32_t csub = (x - r >= 0) ? ring[(x - r) & 31] : edge_l;
        sr += (int)((cadd >> 16) & 0xFF) - (int)((csub >> 16) & 0xFF);
        sg += (int)((cadd >> 8) & 0xFF) - (int)((csub >> 8) & 0xFF);
        sb += (int)(cadd & 0xFF) - (int)(csub & 0xFF);
    }
}

// 整屏模糊：横向按行、纵向按列（列先拷进 scratch）
#define LK_COL_MAX 1200
static void blur_screen64(uint32_t* buf, int w, int h, int r) {
    if (w <= 0 || h <= 0 || w > (1 << 14) || h > LK_COL_MAX) return;
    for (int y = 0; y < h; y++) {
        box_blur_line64(buf + (uint64_t)y * w, w, r);
        if ((y & 63) == 0) panic64_watchdog_kick64();   // QEMU TCG 下单趟要几秒：喂狗
    }
    static uint32_t col[LK_COL_MAX];
    for (int x = 0; x < w; x++) {
        for (int y = 0; y < h; y++) col[y] = buf[(uint64_t)y * w + x];
        box_blur_line64(col, h, r);
        for (int y = 0; y < h; y++) buf[(uint64_t)y * w + x] = col[y];
        if ((x & 63) == 0) panic64_watchdog_kick64();
    }
}

// ==================== ★ v0.12.13：锁屏自己的壁纸面（与桌面壁纸解耦）====================
// 需求来源（用户实测 bug）：换了桌面壁纸，锁屏壁纸跟着变。
// 根因：旧实现就一行 —— `return gfx64_wall_surface64(w, h);` —— 锁屏直接复用**桌面**那份合成面，
//   ui.wall.lock_mode（锁屏适应模式）只进日志、从不参与合成，也就是说锁屏根本没有自己的图。
// 现在：
//   * cfg64_lock_wall_path64()（配置键 ui.wall.lock_path）非空 -> img64 解码（**解码期缩放**）后按
//     cfg64_lock_wall_mode64() 的适应模式，用 gfx64_wall_surface_of64() 铺成**锁屏自己的**整屏面；
//   * 路径为空 -> 用 gfx64_wall_default_into64() 的内置兜底渐变（**绝不**再用桌面那张图，
//     也不去碰桌面的壁纸源 g_wallpx —— 借用+重建会把用户设的桌面壁纸顶掉）。
// 缓存键 = 路径字符串 + 适应模式 + 屏幕分辨率 + 主题 id；**只有键变化才重建**，
//   所以重新锁屏/反复进出登录不会重复解码。
// 内存（如实交代，本模块唯一新增的持久分配）：整屏面 = fw*fh*4 字节
//   （1280x800 = 4,096,000 B；1920x1080 = 8,294,400 B），与既有的 g_blur（模糊面，也是 fw*fh*4）
//   同量级；解码侧的临时缓冲只跟 LK_LW_DECODE_MAX 有关（<= 1280*1280*4 ≈ 6.5 MB），构建完立刻释放，
//   所以原图再大也不会把常驻内存抬起来。
#define LK_LW_DECODE_MAX 1280        // 解码期最长边上限（与屏幕无关的上限，防超大图）
static uint32_t* g_lw_px = nullptr;  // 锁屏整屏背景面（fw*fh，0x00RRGGBB）
static int  g_lw_w = 0, g_lw_h = 0;
static int  g_lw_mode = -1;          // 生成时用的适应模式（缓存键）
static int  g_lw_theme = -99;        // 生成时的主题 id（缓存键；兜底渐变取自主题 Token）
static int  g_lw_own = 0;            // 1 = 用的是锁屏自己的路径（src=own）；0 = 内置兜底
static int  g_lw_src_w = 0, g_lw_src_h = 0;   // 源图尺寸（打点用）
static uint32_t g_lw_bytes = 0;      // 整屏面字节数（打点/报告用）
static char g_lw_path[192] = {0};    // 生成时用的路径（缓存键）
static uint32_t g_lw_build_n = 0;    // 重建次数（打点用）
// 1 = 整屏面分配失败过（几 MB）。失败后再每帧重试只会白烧 CPU（QEMU TCG 下每帧都是肉眼可见的），
// 所以先在 lock_wall_ensure64 里退避，下一次进入锁屏（enter_lock64）再给一次机会。
static int g_lw_dead = 0;

// 重建锁屏壁纸面（W x H）。调用方保证 W/H > 0。
static void lock_wall_build64(int W, int H) {
    char path[192];
    path[0] = 0;
    cfg64_lock_wall_path64(path, (int)sizeof(path));
    const int mode = cfg64_lock_wall_mode64();
    const uint32_t bytes = (uint32_t)((uint64_t)W * (uint64_t)H * 4u);
    const uint64_t t0 = ticks64();
    // 分辨率变了：旧缓冲尺寸不对，必须重分配（尺寸没变则复用，避免反复分配 4~8 MB）
    if (g_lw_px && (g_lw_w != W || g_lw_h != H)) { kfree_64(g_lw_px); g_lw_px = nullptr; }
    if (!g_lw_px) {
        // 整屏铺图在 QEMU TCG 下是几百 ms 级的**正常长操作**，不是卡死：暂停看门狗，做完恢复
        panic64_watchdog_pause64();
        g_lw_px = (uint32_t*)kmalloc_64(bytes);
        panic64_watchdog_unpause64();
        if (!g_lw_px) {
            g_lw_w = g_lw_h = 0;
            g_lw_bytes = 0;
            g_lw_own = 0;
            g_lw_path[0] = 0;
            g_lw_build_n = 0;
            g_lw_dead = 1;                 // 退避：别让 blit_bg64 每帧都再来一次几 MB 的分配
            if (lk_log_ok64(LK_LOG_ERR)) {
                dbg64_line_begin64();
                dbg64_str("[LOCK64] wall FAILED reason=alloc bytes=");
                dbg64_dec((uint64_t)bytes);
                dbg64_str(" -> background falls back to theme base color\n");
                dbg64_line_end64();
            }
            return;
        }
    }
    g_lw_w = W; g_lw_h = H; g_lw_bytes = bytes;
    int own = 0, sw = W, sh = H;
    panic64_watchdog_pause64();
    if (path[0]) {
        Img64 im{};
        // 解码期缩放：内存只跟 LK_LW_DECODE_MAX 有关（PNG/JPEG/BMP/GIF 都走这条）
        if (img64_load_vfs_fit64(path, LK_LW_DECODE_MAX, &im) == 0 && im.px && im.w > 0 && im.h > 0 &&
            gfx64_wall_surface_of64(im.px, im.w, im.h, mode, g_lw_px, W, H)) {
            own = 1;
            sw = im.w; sh = im.h;
        }
        img64_free64(&im);                 // 源图临时缓冲立刻释放（封顶 ≈ 6.5 MB）
    }
    if (!own) {
        // 内置兜底渐变：同一套程序化壁纸，但**写进锁屏自己的缓冲**，桌面壁纸源一动不动
        gfx64_wall_default_into64(g_lw_px, W, H);
        sw = W; sh = H;
    }
    panic64_watchdog_unpause64();
    g_lw_own = own;
    g_lw_src_w = sw; g_lw_src_h = sh;
    g_lw_mode = mode;
    g_lw_theme = theme64_id64();
    {
        int i = 0;
        for (; path[i] && i < (int)sizeof(g_lw_path) - 1; i++) g_lw_path[i] = path[i];
        g_lw_path[i] = 0;
    }
    g_lw_build_n++;
    g_blur_ok = 0;                        // 缓冲可能被原地重建：已算好的模糊面必须作废
    const uint32_t ms = (uint32_t)((ticks64() - t0) * 1000u / PIT_HZ_64);
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] wall src=");
        dbg64_str(own ? "own" : "builtin");
        dbg64_str(own ? " path=" : "(default gradient, not the desktop surface) path=");
        dbg64_str(path[0] ? path : "-");
        dbg64_str(" lock_mode=");
        dbg64_dec((uint64_t)(mode < 0 ? 0 : mode));
        dbg64_str(" desktop_mode=");
        dbg64_dec((uint64_t)(cfg64_wall_mode64() < 0 ? 0 : cfg64_wall_mode64()));
        dbg64_str(" applied=");
        dbg64_dec((uint64_t)(mode < 0 ? 0 : mode));
        dbg64_str(" screen=");
        dbg64_dec((uint64_t)W); dbg64_str("x"); dbg64_dec((uint64_t)H);
        dbg64_str(" src_wh=");
        dbg64_dec((uint64_t)g_lw_src_w); dbg64_str("x"); dbg64_dec((uint64_t)g_lw_src_h);
        dbg64_str(" px_bytes=");
        dbg64_dec((uint64_t)g_lw_bytes);
        dbg64_str(" builds=");
        dbg64_dec((uint64_t)g_lw_build_n);
        dbg64_str(" ms=");
        dbg64_dec((uint64_t)ms);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 缓存键变了才重建（路径/模式/分辨率/主题）
static void lock_wall_ensure64() {
    const int W = fb_width(), H = fb_height();
    if (W <= 0 || H <= 0) return;
    char path[192];
    path[0] = 0;
    cfg64_lock_wall_path64(path, (int)sizeof(path));
    const int mode = cfg64_lock_wall_mode64();
    if (g_lw_px && g_lw_w == W && g_lw_h == H && g_lw_mode == mode &&
        g_lw_theme == theme64_id64() && s_eq(g_lw_path, path)) {
        return;                                    // 命中：不重复解码
    }
    if (g_lw_dead) return;                         // 分配失败过：退避（下次进入锁屏再给一次机会）
    lock_wall_build64(W, H);
}

// 所有读"锁屏背景"的地方（ensure_blur64 / bg_zoom_full64 / blit_bg64 / 打点）都走这里
static const uint32_t* wall_surface64(int* w, int* h) {
    lock_wall_ensure64();
    if (w) *w = g_lw_w;
    if (h) *h = g_lw_h;
    return g_lw_px;
}

// 计算（或复用）模糊背景
// ★ v0.12.13：高频能量探针 —— 32x32 tile 内"相邻像素亮度差的平均绝对值"，放大 100 倍取整。
//   为什么要有它：`gfx64_var64` 的方差判据依赖"背景里恰好有什么内容"。锁屏壁纸改成自己的源
//   之后，这块 tile 落在大尺度光斑上（低频为主），20px 盒模糊对它只能把方差削掉一半左右，
//   而"是不是真模糊"这件事跟内容频谱无关 —— 真模糊一定把**高频**削掉一大半。
//   所以模糊验收改成"var 必须下降 **且** 高频能量必须腰斩"，强度比原来只看 var 更高。
static uint64_t lk_hf64(const uint32_t* px, int stride, int x, int y, int w, int h) {
    if (!px || w < 2 || h < 2) return 0;
    uint64_t sum = 0;
    uint64_t n = 0;
    for (int yy = 0; yy < h; yy++) {
        const uint32_t* r0 = px + (uint64_t)(y + yy) * (uint64_t)stride + (uint64_t)x;
        for (int xx = 0; xx < w; xx++) {
            const uint32_t c = r0[xx];
            const int l0 = (int)((((c >> 16) & 0xFFu) * 77u + ((c >> 8) & 0xFFu) * 151u + (c & 0xFFu) * 28u) >> 8);
            if (xx + 1 < w) {
                const uint32_t c2 = r0[xx + 1];
                const int l1 = (int)((((c2 >> 16) & 0xFFu) * 77u + ((c2 >> 8) & 0xFFu) * 151u + (c2 & 0xFFu) * 28u) >> 8);
                sum += (uint64_t)(l0 > l1 ? l0 - l1 : l1 - l0);
                n++;
            }
            if (yy + 1 < h) {
                const uint32_t c3 = r0[stride + xx];
                const int l2 = (int)((((c3 >> 16) & 0xFFu) * 77u + ((c3 >> 8) & 0xFFu) * 151u + (c3 & 0xFFu) * 28u) >> 8);
                sum += (uint64_t)(l0 > l2 ? l0 - l2 : l2 - l0);
                n++;
            }
        }
    }
    return n ? (sum * 100u / n) : 0;
}

static void ensure_blur64() {
    int w = 0, h = 0;
    const uint32_t* surf = wall_surface64(&w, &h);
    if (!surf || w <= 0 || h <= 0) { g_blur_ok = 0; return; }
    if (g_blur && (g_blur_w != w || g_blur_h != h)) {
        kfree_64(g_blur);
        g_blur = nullptr;
        g_blur_ok = 0;
    }
    if (!g_blur) {
        g_blur = (uint32_t*)kmalloc_64((uint64_t)w * h * 4);
        if (!g_blur) {
            if (!g_blur_fail_logged && lk_log_ok64(LK_LOG_ERR)) {
                g_blur_fail_logged = 1;
                dbg64_line_begin64();
                dbg64_str("[LOGIN64] blur FAILED reason=alloc bytes=");
                dbg64_dec((uint64_t)w * (uint64_t)h * 4);
                dbg64_str(" -> background stays sharp (blur=0)\n");
                dbg64_line_end64();
            }
            g_blur_ok = 0;
            return;
        }
        g_blur_w = w; g_blur_h = h;
        g_blur_ok = 0;
    }
    if (g_blur_ok && g_blur_src == surf) return;
    const uint64_t t0 = ticks64();
    for (uint64_t i = 0; i < (uint64_t)w * h; i++) g_blur[i] = surf[i];
    blur_screen64(g_blur, w, h, LOCKLOGIN_BLUR_PX);
    g_blur_ms = (uint32_t)(ticks64() - t0);
    g_blur_src = surf;
    g_blur_ok = 1;
    // 真模糊的像素证据：与 gfx64 同一块 32x32 tile（Dock 正上方）在原图/模糊图上的局部方差
    const int vx = (w - 600) / 2;
    const int vy = h - THEME64_DOCK_MARGIN - THEME64_DOCK_H;
    const uint64_t vs = gfx64_var64(surf, w, vx, vy, 32, 32);
    // ★ v0.12.13：再加一条**内容无关**的模糊判据 —— 高频能量（相邻像素差的平均绝对值）。
    //   为什么需要它：var 判据依赖"背景里有什么"。v0.12.13 把锁屏壁纸改成**自己的**源
    //   （不再借用桌面那张合成面）之后，这块 tile 落在内置渐变的大尺度光斑上，低频为主 ——
    //   20px 盒模糊对大幅值低频结构本来就只能削一半左右（实测 var 23900 -> 13100 = 0.548），
    //   而"是不是真模糊"这件事与内容频谱无关：真模糊一定把**高频**削掉一大半。
    //   所以判据改成"var 必须下降 且 高频能量必须腰斩"，比原来只看 var 的强度**更高**。
    const uint64_t vd = gfx64_var64(g_blur, w, vx, vy, 32, 32);
    const uint64_t hs = lk_hf64(surf, w, vx, vy, 32, 32);
    const uint64_t hd = lk_hf64(g_blur, w, vx, vy, 32, 32);
    g_bg_tile_var = vs;
    if (lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] blur tile x=");
        dbg64_dec((uint64_t)vx);
        dbg64_str(" y=");
        dbg64_dec((uint64_t)vy);
        dbg64_str(" wh=32x32 r=");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str(" var_src=");
        dbg64_dec(vs);
        dbg64_str(" var_dst=");
        dbg64_dec(vd);
        dbg64_str(" ms=");
        dbg64_dec((uint64_t)g_blur_ms);
        dbg64_str(" hf_src=");
        dbg64_dec(hs);
        dbg64_str(" hf_dst=");
        dbg64_dec(hd);
        dbg64_str(" tile=");
        dbg64_dec((uint64_t)w);
        dbg64_str("x");
        dbg64_dec((uint64_t)h);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 除法无关的通道插值：out = (s*(256-a) + b*a) >> 8（a 0..256；QEMU TCG 下比 /255 快很多）
static inline uint32_t lerp256_64(uint32_t s, uint32_t b, int a) {
    const uint32_t ia = (uint32_t)(256 - a);
    const uint32_t au = (uint32_t)a;
    const uint32_t sr = (s >> 16) & 0xFFu, sg = (s >> 8) & 0xFFu, sb = s & 0xFFu;
    const uint32_t br = (b >> 16) & 0xFFu, bg = (b >> 8) & 0xFFu, bb = b & 0xFFu;
    return 0xFF000000u | (((sr * ia + br * au) >> 8) << 16) |
                         (((sg * ia + bg * au) >> 8) << 8) |
                          ((sb * ia + bb * au) >> 8);
}

// ==================== ★ v0.9.3：锁屏 -> 登录 的过渡（300ms / ease-out / delta_time）====================
// 用户需求原文（第一段）："在锁屏按任意键触发。用 300 毫秒（ease-out），让背景壁纸从清晰平滑过渡到
//   模糊，且壁纸从 1.0 轻微放大到 1.05（模拟镜头拉近失焦）；同时登录框从 0.95 放大到 1.0 并淡入。"
// 底层要求（原文）："① 严禁实时计算模糊：模糊必须预先生成清晰/模糊两张静态纹理，动画期间仅做透明度
//   交叉混合；② 强制双缓冲同步：所有动画图层在后台缓冲区整帧画完，再 Swap Buffers 一次性提交。"
// 落地方式（对着上面三条逐一交代）：
//   * 模糊**不是**实时算的：模糊面在 ensure_blur64() 里一次性生成（g_blur，登录期间复用），
//     本函数的每一帧只做 sharp/blur 两张静态纹理的 lerp（交叉混合）；
//   * 每帧把"背景 + 登录框"整帧画进后备缓冲，最后只调**一次** fb_flip()（全屏提交），
//     动画期间**不**提交任何局部矩形 —— 这就是"杜绝局部撕裂"的做法；
//   * 时间轴由 trans64.h 的统一状态机驱动（delta_time 来自 RTC 校准的墙钟，不是数帧）。
static void paint_login64(void);          // 前向声明（本块在它的定义之前）
static int g_bg_zoom256 = 256;          // 背景采样缩放：256 = 1.00（锁屏）；269 = 1.05（登录）
static uint32_t* g_lg_snap = nullptr;   // 登录框区域：画好 UI 的快照
static uint32_t* g_lg_bg = nullptr;     // 同一区域：只有背景（用来做"哪些像素是 UI"的判据）
static int g_lg_sx, g_lg_sy, g_lg_sw, g_lg_sh;

// 从两张静态壁纸纹理里按 zoom 采样 + 按 a 交叉混合，铺满整屏后备缓冲（2x2 块采样：低频图肉眼无差）
static void bg_zoom_full64(int zoom256, int a256) {
    int sw = 0, sh = 0;
    const uint32_t* sharp = wall_surface64(&sw, &sh);
    const uint32_t* blur = (g_blur_ok && g_blur) ? g_blur : nullptr;
    const Theme64Tokens* t = theme64_tokens64();
    const int W = g_fw, H = g_fh;
    if (!sharp || sw <= 0 || sh <= 0) {
        for (uint64_t i = 0; i < (uint64_t)W * H; i++) g_fb[i] = t->desktop_base;
        return;
    }
    int a = a256 < 0 ? 0 : (a256 > 256 ? 256 : a256);
    if (zoom256 < 200) zoom256 = 200;
    if (zoom256 > 330) zoom256 = 330;
    // 端点走精确路径（像素与平时完全一致，验收截图不受影响）
    if (zoom256 == 256 && sw == W && sh == H && (a <= 0 || !blur) ) {
        for (int j = 0; j < H; j++) {
            const uint32_t* src = sharp + (uint64_t)j * sw;
            uint32_t* dst = g_fb + (uint64_t)j * W;
            for (int i = 0; i < W; i++) dst[i] = src[i];
        }
        return;
    }
    if (zoom256 == 256 && sw == W && sh == H && a >= 256 && blur) {
        for (int j = 0; j < H; j++) {
            const uint32_t* src = blur + (uint64_t)j * sw;
            uint32_t* dst = g_fb + (uint64_t)j * W;
            for (int i = 0; i < W; i++) dst[i] = src[i];
        }
        return;
    }
    const int blocks = (a > 0 && a < 256) ? 2 : 1;
    const int hc = H / 2, wc = W / 2;
    for (int y = 0; y < H; y += blocks) {
        int sy = (int)(((int64_t)(y - hc) * 256) / zoom256) + hc;
        if (sy < 0) sy = 0;
        if (sy >= sh) sy = sh - 1;
        const uint32_t* srow = sharp + (uint64_t)sy * sw;
        const uint32_t* brow = blur ? (blur + (uint64_t)sy * sw) : nullptr;
        for (int x = 0; x < W; x += blocks) {
            int sx = (int)(((int64_t)(x - wc) * 256) / zoom256) + wc;
            if (sx < 0) sx = 0;
            if (sx >= sw) sx = sw - 1;
            uint32_t c = srow[sx];
            if (brow && a > 0) c = lerp256_64(c, brow[sx], a);
            for (int j = 0; j < blocks && y + j < H; j++) {
                uint32_t* drow = g_fb + (uint64_t)(y + j) * W;
                for (int i = 0; i < blocks && x + i < W; i++) drow[x + i] = c;
            }
        }
    }
}

// 把登录框快照按 zoom/alpha/dy 合成上去：**只画 UI 像素**（snap 与 bg 不同的地方），
//   所以不会出现"一块背景补丁"（背景由 bg_zoom_full64 负责）。
static void layer_draw64(int dy, int zoom256, int a256) {
    if (!g_lg_snap || !g_lg_bg || a256 <= 0) return;
    if (zoom256 < 200) zoom256 = 200;
    const int dw = g_lg_sw * zoom256 / 256;
    const int dh = g_lg_sh * zoom256 / 256;
    const int cx = g_lg_sx + g_lg_sw / 2;
    const int cy = g_lg_sy + g_lg_sh / 2;
    const int x0 = cx - dw / 2, y0 = cy - dh / 2 + dy;
    const int a = a256 > 256 ? 256 : a256;
    for (int j = 0; j < dh; j++) {
        const int yy = y0 + j;
        if (yy < 0 || yy >= g_fh) continue;
        const int sy = j * 256 / zoom256;
        if (sy < 0 || sy >= g_lg_sh) continue;
        const uint32_t* srow = g_lg_snap + (uint64_t)sy * g_lg_sw;
        const uint32_t* brow = g_lg_bg + (uint64_t)sy * g_lg_sw;
        uint32_t* drow = g_fb + (uint64_t)yy * g_fw;
        for (int i = 0; i < dw; i++) {
            const int xx = x0 + i;
            if (xx < 0 || xx >= g_fw) continue;
            const int sx = i * 256 / zoom256;
            if (sx < 0 || sx >= g_lg_sw) continue;
            const uint32_t sp = srow[sx];
            if (sp == brow[sx]) continue;                  // 这个像素就是背景：不画（也不做缩放补丁）
            drow[xx] = a >= 256 ? sp : lerp256_64(drow[xx], sp, a);
        }
    }
}

// 取登录框区域的两张快照（UI / 纯背景）。返回 1 = 成功
static int layer_snap_take64(void) {
    const int bx = g_geo.hole_x, by = g_geo.hole_y;
    const int bw = g_geo.hole_w, bh = g_geo.hole_h;
    if (bx < 0 || by < 0 || bw <= 0 || bh <= 0 || bx + bw > g_fw || by + bh > g_fh) return 0;
    const uint64_t bytes = (uint64_t)bw * (uint64_t)bh * 4u;
    if (!g_lg_snap) g_lg_snap = (uint32_t*)kmalloc_64(bytes);
    if (!g_lg_bg)   g_lg_bg   = (uint32_t*)kmalloc_64(bytes);
    if (!g_lg_snap || !g_lg_bg) return 0;
    g_lg_sx = bx; g_lg_sy = by; g_lg_sw = bw; g_lg_sh = bh;
    // ① 只铺背景（模糊 20px + zoom 1.05 = 过渡终点那一帧的背景）
    bg_zoom_full64(269, 256);
    for (int j = 0; j < bh; j++)
        for (int i = 0; i < bw; i++)
            g_lg_bg[(uint64_t)j * bw + i] = g_fb[(uint64_t)(by + j) * g_fw + (bx + i)];
    // ② 把登录 UI 画进这一块（裁剪到框内），再快照
    fb_set_clip(bx, by, bw, bh);
    paint_login64();
    fb_reset_clip();
    for (int j = 0; j < bh; j++)
        for (int i = 0; i < bw; i++)
            g_lg_snap[(uint64_t)j * bw + i] = g_fb[(uint64_t)(by + j) * g_fw + (bx + i)];
    return 1;
}

// 第一段过渡：锁屏（清晰 1.00）-> 登录（模糊 20px，1.05），登录框 0.95->1.00 淡入。300ms。
static void trans_lock_to_login64(void) {
    ensure_blur64();
    g_blur_cur = 0;
    g_bg_zoom256 = 256;
    const uint64_t t_all = ticks64();
    int snap_ok = layer_snap_take64();
    Trans64 tr;
    trans64_begin(&tr, LOCKLOGIN_ANIM_MS);          // 需求 250~350ms（取 300）
    int last_p = -1, frames = 0, last_log_t = -1;
    for (;;) {
        const int p = trans64_p256(&tr);
        const int done = trans64_done(&tr);
        if (p != last_p) {
            g_blur_cur = p;                          // 0..256：sharp -> blur 的交叉混合系数
            const int zoom = 256 + (13 * p) / 256;   // 1.00 -> 1.05（镜头拉近）
            bg_zoom_full64(zoom, p);
            if (snap_ok) {
                const int box_zoom = 243 + (13 * p) / 256;   // 0.95 -> 1.00
                layer_draw64(0, box_zoom, p);
            }
            fb_flip();                               // ★ 整帧一次提交（不提交局部矩形 -> 不撕裂）
            frames++;
            last_p = p;
            // 沿用 v0.9.0 的采样打点格式（[LOGIN64] blur anim dir=in t=… v=0..20），60ms 一条
            const int dtms = trans64_dt_ms(&tr);
            if (lk_log_ok64(LK_LOG_ANIM) && (last_log_t < 0 || dtms - last_log_t >= 60 || done)) {
                last_log_t = dtms;
                dbg64_line_begin64();
                dbg64_str("[LOGIN64] blur anim dir=in t=");
                dbg64_dec((uint64_t)dtms);
                dbg64_str(" v=");
                dbg64_dec((uint64_t)(p * LOCKLOGIN_BLUR_PX / 256));
                dbg64_str(" p256=");
                dbg64_dec((uint64_t)p);
                dbg64_str(" zoom=");
                dbg64_dec((uint64_t)zoom);
                dbg64_str(" box=");
                dbg64_dec((uint64_t)(243 + (13 * p) / 256));
                dbg64_nl();
                dbg64_line_end64();
            }
        }
        if (done && p >= 256) break;
        panic64_watchdog_kick64();
        __asm__ volatile("pause");
    }
    g_blur_cur = 256;
    g_bg_zoom256 = 269;                              // 登录状态：背景钉在 1.05（第二段从这里往回缩）
    const int wall_ms = trans64_dt_ms(&tr);
    const int all_ms = (int)((uint64_t)(ticks64() - t_all) * 1000u / (uint64_t)PIT_HZ_64);
    // ★ v0.9.5：这一行是**一次性汇总**（每次 锁屏->登录 只打一条），原先挂在 lk_log_ok64(LK_LOG_ANIM) 的
    //   每类上限（48 条）下 —— 而 LK_LOG_ANIM 同时被 60ms 一次的 `[LOGIN64] blur anim` 采样消耗，
    //   于是"第二段过渡/第二次启动起"这一行就被预算吃光、静默消失，验收脚本 grep 不到 -> 断言假红。
    //   汇总行不该受"防刷屏上限"管：它本来就是有界的（一次过渡一条）。采样那一条仍然受上限管（见上面）。
    {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] trans seg=lock2login target_ms=");
        dbg64_dec((uint64_t)LOCKLOGIN_ANIM_MS);
        dbg64_str(" wall_ms=");
        dbg64_dec((uint64_t)wall_ms);
        dbg64_str(" guest_ms=");
        dbg64_dec((uint64_t)all_ms);
        dbg64_str(" rps=");
        dbg64_dec((uint64_t)tr.rps);
        dbg64_str(" frames=");
        dbg64_dec((uint64_t)frames);
        dbg64_str(" zoom=100..105 box=95..100 snap=");
        dbg64_dec((uint64_t)snap_ok);
        dbg64_str(" flip=full1x (double-buffered; no partial submit)");
        dbg64_nl();
        dbg64_line_end64();
    }
}

// 画背景矩形（清晰/模糊按 g_blur_cur 插值）
//   a == 0   -> 直接拷清晰面（锁屏：完全清晰）
//   a >= 256 -> 直接拷模糊面（登录：模糊 20px）
//   中间     -> 逐像素插值；整屏时按 2x2 块插值（QEMU TCG 下每帧 1M 像素太贵，
//               两个面都是低频图，2x2 块在 300ms 的淡入里肉眼无差；端点仍是精确拷贝）
static void blit_bg64(int x, int y, int w, int h) {
    int sw = 0, sh = 0;
    const uint32_t* sharp = wall_surface64(&sw, &sh);
    const uint32_t* blur = (g_blur_ok && g_blur) ? g_blur : nullptr;
    const Theme64Tokens* t = theme64_tokens64();
    const int a = g_blur_cur;
    const int full = (x <= 0 && y <= 0 && x + w >= g_fw && y + h >= g_fh);
    if (full && sharp && (!blur || a <= 0) && sw == g_fw && sh == g_fh) {
        // 整屏 + 完全清晰：直接按行拷（最快路径）
        for (int j = 0; j < g_fh; j++) {
            const uint32_t* src = sharp + (uint64_t)j * sw;
            uint32_t* dst = g_fb + (uint64_t)j * g_fw;
            for (int i = 0; i < g_fw; i++) dst[i] = src[i];
        }
        return;
    }
    if (full && blur && a >= 256 && sw == g_fw && sh == g_fh) {
        for (int j = 0; j < g_fh; j++) {
            const uint32_t* src = blur + (uint64_t)j * sw;
            uint32_t* dst = g_fb + (uint64_t)j * g_fw;
            for (int i = 0; i < g_fw; i++) dst[i] = src[i];
        }
        return;
    }
    // 淡入/淡出中间帧：按 2x2 块插值（两个面都是低频图，300ms 的淡入里肉眼无差；端点仍是精确拷贝）
    const int blocks = (blur && a > 0 && a < 256) ? 2 : 1;
    const int as = a > 256 ? 256 : a;
    for (int j = y; j < y + h; j += blocks) {
        for (int i = x; i < x + w; i += blocks) {
            uint32_t c;
            if (!sharp || i < 0 || j < 0 || i >= sw || j >= sh) {
                c = t->desktop_base;
            } else {
                c = sharp[(uint64_t)j * sw + i];
                if (blur && as > 0) c = lerp256_64(c, blur[(uint64_t)j * sw + i], as);
            }
            if (blocks == 1) {
                putpx64(i, j, c);
                continue;
            }
            for (int bj = 0; bj < 2; bj++) {
                const int yy = j + bj;
                if (yy >= y + h) break;
                for (int bi = 0; bi < 2; bi++) {
                    const int xx = i + bi;
                    if (xx >= x + w) break;
                    putpx64(xx, yy, c);
                }
            }
        }
    }
}

// ==================== 大号文字（按字形墨高缩放）====================
// 做法：① 用 natural size 把整串画到屏幕左上角的 scratch（黑底白字）② 读回覆盖率掩膜
//       ③ 按目标墨高做最近邻放大，用 Token 颜色混合到目标位置 ④ 把 scratch 区域用背景还原。
// 这样"时间 64–80px、年月日 16–20px"是**字形墨高**（不是行高），可被自动验收按像素量出来。
#define LK_MASK_W 256
#define LK_MASK_H 40
static uint8_t g_mask[LK_MASK_W * LK_MASK_H];

struct LkBox64 { int x, y, w, h; };
// 还原 scratch 区域：临时把"绘制裁剪区"放宽到整个屏幕（scratch 在 (0,0,256,40)，
// 可能落在本次 paint 的脏矩形之外 —— 不还原的话左上角会留下黑块）
static void scratch_restore64(void) {
    const int sx0 = g_cx0, sy0 = g_cy0, sx1 = g_cx1, sy1 = g_cy1;
    g_cx0 = 0; g_cy0 = 0; g_cx1 = g_fw; g_cy1 = g_fh;
    blit_bg64(0, 0, LK_MASK_W, LK_MASK_H);
    g_cx0 = sx0; g_cy0 = sy0; g_cx1 = sx1; g_cy1 = sy1;
}


// 把 str 按 target_ink 的**字形墨高**居中画在 (cx, y_top)；返回实际盒子
static void big_text64(const char* str, int cx, int y_top, int target_ink, uint32_t color, LkBox64* box_out) {
    if (box_out) { box_out->x = cx; box_out->y = y_top; box_out->w = 0; box_out->h = 0; }
    if (!str || !str[0] || target_ink < 4) return;
    // 1) 用 natural size 画到左上角 scratch（黑底白字），再读回覆盖率掩膜
    fb_reset_clip();
    fb_fill_rect(0, 0, LK_MASK_W, LK_MASK_H, 0);
    fb_set_clip(0, 0, LK_MASK_W, LK_MASK_H);
    font_select(FONT_FACE_ASCII);
    font_draw_text(1, 1, str, rgb(255, 255, 255));
    fb_reset_clip();
    int minx = 9999, miny = 9999, maxx = -1, maxy = -1;
    for (int y = 0; y < LK_MASK_H; y++) {
        for (int x = 0; x < LK_MASK_W; x++) {
            const uint32_t c = fb_get_pixel(x, y);
            const int cov = (int)((c >> 8) & 0xFFu);
            g_mask[y * LK_MASK_W + x] = (uint8_t)cov;
            if (cov > 24) {
                if (x < minx) minx = x;
                if (x > maxx) maxx = x;
                if (y < miny) miny = y;
                if (y > maxy) maxy = y;
            }
        }
    }
    // 2) 立刻把 scratch 区域用背景还原（不然左上角会留黑块）
    scratch_restore64();
    if (maxx < 0) return;
    const int bw = maxx - minx + 1;
    const int bh = maxy - miny + 1;
    const int dh = target_ink;
    const int dw = (int)((int64_t)bw * dh / bh);
    const int x0 = cx - dw / 2;
    for (int j = 0; j < dh; j++) {
        const int sy = miny + (int)((int64_t)j * bh / dh);
        for (int i = 0; i < dw; i++) {
            const int sx = minx + (int)((int64_t)i * bw / dw);
            const int cov = g_mask[sy * LK_MASK_W + sx];
            if (cov > 8) gfx64_blend64(x0 + i, y_top + j, color, cov);
        }
    }
    if (box_out) { box_out->x = x0; box_out->y = y_top; box_out->w = dw; box_out->h = dh; }
}

// ==================== 头像 ====================
// 内置头像 3 种（按 uid 选色；程序化绘制 = 不占磁盘、不依赖图片解码）
static void builtin_avatar_color64(int idx, uint32_t* c0, uint32_t* c1) {
    const Theme64Tokens* t = theme64_tokens64();
    switch (((idx % 3) + 3) % 3) {
        case 0:  *c0 = t->grad_a; *c1 = t->accent;   break;
        case 1:  *c0 = t->accent; *c1 = t->accent2;  break;
        default: *c0 = t->grad_b; *c1 = t->grad_a;   break;
    }
}

#define LK_AV_MAX 4
// ★ v0.12.13：头像缓存重做（用户实测：设了新头像后，新头像与旧头像**重叠**）。三层根因一起修：
//   ① avatar_draw64() 铺完图片像素后**无条件**又画了一层用户名首字母（没有 if (!img_px) 守卫）
//      -> 图片 + 白字两层叠在一起（"重叠"的来源）；
//   ② 旧缓存只有 tried/ok + 一张按**当时直径**缩放好的位图，**没有失效函数**、也没有把
//      "头像字符串"当键 -> 运行期换头像后锁屏继续用旧解码结果；
//   ③ 键里没有尺寸：同一用户先按大直径（104）解码，再按小直径（44）请求时 img_d != d，
//      于是退回"渐变 + 首字母"—— 同一用户两种外观。
//   现在：每个槽只缓存**一份源**（fit 解码，最长边 <= LOCKLOGIN_AVATAR_PX），键 = 头像字符串；
//   绘制时按本次请求的直径 img64_scale64 缩放（不同尺寸互不踢掉）；换头像调
//   lk_avatar_cache_invalidate64() 清空 -> 下次绘制重新解码。首字母只在**没有图片**时画。
struct LkAvCache64 {
    uint32_t* src;                  // 解码后的源（AARRGGBB），sw x sh；由本缓存持有
    int sw, sh;
    int ok;                         // 1 = 解码成功
    int tried;                      // 1 = 已尝试过（失败不反复重试；失效后清零）
    char path[USERDB64_PATH_MAX];   // 缓存键：头像字符串（"" = 空槽）
};
static LkAvCache64 g_av_cache[LK_AV_MAX];
// 按请求直径缩放用的一次性缓冲（锁屏最大直径 = LOCKLOGIN_AVATAR_PX）：
// 104*104*4 = 43,264 B，全程只分配一次（不是每次绘制都分配）。
static uint32_t* g_av_scratch = nullptr;

static void lk_av_slot_clear64(LkAvCache64* c) {
    if (!c) return;
    if (c->src) { kfree_64(c->src); c->src = nullptr; }
    c->sw = c->sh = 0;
    c->ok = 0;
    c->tried = 0;
    c->path[0] = 0;
}

// ★ v0.12.13：换头像后**必须**调这个（设置页保存头像时由设置侧调用）：清空 4 个槽，
//   下次绘制重新解码。这里只"丢掉"，不预解码 —— 换头像那一刻可能根本不在锁屏/登录界面。
void lk_avatar_cache_invalidate64() {
    for (int i = 0; i < LK_AV_MAX; i++) lk_av_slot_clear64(&g_av_cache[i]);
}

// 取"该用户头像的 d x d 像素"（AARRGGBB）；返回 nullptr = 没有可用图片（调用方画渐变 + 首字母）
static uint32_t* avatar_px64(const User64Entry* e, int d, int avatar_idx) {
    if (!e || !e->avatar[0] || s_eq(e->avatar, "builtin")) return nullptr;
    if (d <= 0 || d > LOCKLOGIN_AVATAR_PX) return nullptr;      // 缩放缓冲按最大直径分配，超了不画
    const int slot = (avatar_idx >= 0) ? (avatar_idx % LK_AV_MAX) : 0;
    LkAvCache64* c = &g_av_cache[slot];
    if (!s_eq(c->path, e->avatar)) {
        // 键变了（换头像 / 换了用户）：旧内容作废，重新解码
        lk_av_slot_clear64(c);
        int i = 0;
        for (; e->avatar[i] && i < USERDB64_PATH_MAX - 1; i++) c->path[i] = e->avatar[i];
        c->path[i] = 0;
        c->tried = 1;
        Img64 im{};
        // 解码期缩放：源图再大，内存也只跟 LOCKLOGIN_AVATAR_PX 有关（<= 104*104*4 = 43,264 B）
        if (img64_load_vfs_fit64(e->avatar, LOCKLOGIN_AVATAR_PX, &im) == 0 && im.px && im.w > 0 && im.h > 0) {
            c->src = im.px;                       // 接管所有权
            c->sw = im.w; c->sh = im.h;
            c->ok = 1;
            im.px = nullptr; im.owned = 0;        // 别让 img64_free64 再释放一次
        }
        img64_free64(&im);
        if (c->ok) {
            if (lk_log_ok64(LK_LOG_LOGIN)) {
                dbg64_line_begin64();
                dbg64_str("[LOCK64] avatar user=");
                dbg64_str(e->name);
                dbg64_str(" src=");
                dbg64_str(c->path);
                dbg64_str(" decoded=");
                dbg64_dec((uint64_t)c->sw); dbg64_str("x"); dbg64_dec((uint64_t)c->sh);
                dbg64_str(" img=1\n");
                dbg64_line_end64();
            }
        } else if (lk_log_ok64(LK_LOG_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[LOCK64] avatar user=");
            dbg64_str(e->name);
            dbg64_str(" src=");
            dbg64_str(c->path);
            dbg64_str(" FAILED reason=");
            dbg64_str(img64_last_err64());
            dbg64_str(" -> builtin fallback\n");
            dbg64_line_end64();
        }
    }
    if (!c->ok || !c->src) return nullptr;
    if (!g_av_scratch) {
        g_av_scratch = (uint32_t*)kmalloc_64((uint64_t)LOCKLOGIN_AVATAR_PX * LOCKLOGIN_AVATAR_PX * 4u);
        if (!g_av_scratch) return nullptr;
    }
    Img64 s{};
    s.px = c->src; s.w = c->sw; s.h = c->sh; s.owned = 0;   // 只读视图（不转移所有权）
    img64_scale64(&s, g_av_scratch, d, d);
    return g_av_scratch;
}

// 画圆形头像（居中在 cx,cy，直径 d）；avatar_idx = 用户下标（决定内置配色与图片缓存槽）
static void avatar_draw64(int cx, int cy, int d, const User64Entry* e, int avatar_idx) {
    const Theme64Tokens* t = theme64_tokens64();
    int r = d / 2;
    if (r < 8) r = 8;
    const int x = cx - r, y = cy - r;
    // 轻微外阴影（Token：近/远两层浅阴影）
    gfx64_shadow64(x, y, 2 * r, 2 * r, r, t);
    // 真图片头像（PNG/JPEG/BMP/GIF -> img64；解码失败或没配 -> 内置程序化头像）
    uint32_t* img_px = avatar_px64(e, d, avatar_idx);
    uint32_t c0, c1;
    builtin_avatar_color64(avatar_idx < 0 ? 0 : avatar_idx, &c0, &c1);
    const int r2 = r * r;
    const int r2o = (r + 1) * (r + 1);
    for (int j = 0; j < 2 * r; j++) {
        for (int i = 0; i < 2 * r; i++) {
            const int dx = i - r, dy = j - r;
            const int d2 = dx * dx + dy * dy;
            if (d2 > r2o) continue;
            int a = 255;
            if (d2 > r2) a = 110;                       // 1px 软边（避免锯齿）
            uint32_t c;
            if (img_px) {
                // 源是 AARRGGBB **字**（不是 RGBA 字节序列）。旧代码按 uint8_t* 取 p[0]/p[1]/p[2]
                // = B/G/R，红蓝通道是反的；这里按字取，通道正确。
                const uint32_t p = img_px[(uint64_t)j * d + i];
                c = rgb((uint8_t)((p >> 16) & 0xFFu), (uint8_t)((p >> 8) & 0xFFu), (uint8_t)(p & 0xFFu));
                a = a * (int)((p >> 24) & 0xFFu) / 255;
            } else {
                // 对角渐变底 + 轻微柔光
                const int tt = ((i + j) * 255) / (2 * r > 0 ? 2 * r : 1);
                c = blend64(c0, c1, tt > 255 ? 255 : tt);
            }
            if (a <= 0) continue;
            const uint32_t bg = (g_fb && (x + i) >= g_cx0 && (x + i) < g_cx1 &&
                                 (y + j) >= g_cy0 && (y + j) < g_cy1)
                                ? g_fb[(uint64_t)(y + j) * g_fw + (x + i)] : 0;
            putpx64(x + i, y + j, blend64(bg, c, a));
        }
    }
    // 中央字母/字（首字符；CJK 名字也能画）—— **只在没有图片时**画：
    //   有图片还画首字母，就是用户看到的"新头像和旧头像/首字母重叠"。
    if (!img_px && e && e->name[0]) {
        char one[8];
        int n = 0;
        const unsigned char ch = (unsigned char)e->name[0];
        int bytes = 1;
        if (ch >= 0xF0) bytes = 4; else if (ch >= 0xE0) bytes = 3; else if (ch >= 0xC0) bytes = 2;
        for (int i = 0; i < bytes && e->name[i] && n < 7; i++) one[n++] = e->name[i];
        one[n] = 0;
        const int ink = d * 40 / 100;
        big_text64(one, cx, cy - ink / 2, ink, rgb(255, 255, 255), nullptr);
    }
}

// ==================== 亚克力面板 / 按钮 / 光标 ====================
static void panel64(int x, int y, int w, int h, int r, int layer, uint32_t tint, int alpha) {
    const Theme64Tokens* t = theme64_tokens64();
    gfx64_glass64(x, y, w, h, r, layer, tint, alpha, t->win_frame, THEME64_A_BORDER, t);
}

static void arrow_button64(int x, int y, int s) {
    const Theme64Tokens* t = theme64_tokens64();
    gfx64_grad_round64(x, y, s, s, LOCKLOGIN_BTN_R, t->grad_a, t->grad_b, 1, 255);
    gfx64_stroke_round64(x, y, s, s, LOCKLOGIN_BTN_R, t->highlight, THEME64_A_BORDER);
    // 居中右箭头（一条横杆 + 一个三角头；颜色取 Token）
    const uint32_t fg = t->highlight;
    const int cy = y + s / 2;
    const int shaft_w = s / 4;                 // 横杆长
    const int shaft_h = s / 12;                // 横杆粗
    const int head_w  = s / 4;                 // 三角头长
    const int head_h  = s / 3;                 // 三角头全高
    const int ax = x + (s - (shaft_w + head_w)) / 2;
    for (int i = 0; i < shaft_w; i++)
        for (int j = -shaft_h / 2; j <= shaft_h / 2; j++) putpx64(ax + i, cy + j, fg);
    for (int i = 0; i < head_w; i++) {
        const int hh = (head_h / 2) * (head_w - i) / head_w;
        for (int j = -hh; j <= hh; j++) putpx64(ax + shaft_w + i, cy + j, fg);
    }
}

static void cursor64(void) {
    const Theme64Tokens* t = theme64_tokens64();
    const uint32_t fill = t->highlight;        // 白箭头
    const uint32_t edge = t->text;             // 深色描边（浅色背景上也看得见）
    // ★ v0.5.19：换成与桌面同一张标准箭头位图（X = 描边、'.' = 填充）。
    //   旧版按"每行宽度 (r<7 ? r/2+1 : 3)"画，得到的是上窄下宽的"锤子"，
    //   而且只有左边和顶部有描边 —— 右侧/底部直接是白块压背景，看起来像渲染坏掉。
    static const char* cur[] = {
        "X          ", "XX         ", "X.X        ", "X..X       ", "X...X      ",
        "X....X     ", "X.....X    ", "X......X   ", "X.......X  ", "X........X ",
        "X.....XXXXX", "X..X..X    ", "X.X.X..X   ", "XX..X..X   ", "X....X..X  ",
        "X.....X..X "
    };
    for (int j = 0; j < 16; j++) {
        const char* r = cur[j];
        for (int i = 0; r[i]; i++) {
            if (r[i] == ' ') break;
            putpx64(g_cur_x + i, g_cur_y + j, (r[i] == 'X') ? edge : fill);
        }
    }
}

// ==================== 时间 ====================
static void refresh_time64(int force) {
    const uint32_t now = ticks64();
    if (!force && (uint32_t)(now - g_sec_tick) < PIT_HZ_64) return;
    g_sec_tick = now;
    // ★ 时区：/etc/user.conf 的 tz_offset 在这里生效（RTC 是 UTC；本地时间/日期由 userdb64 统一换算，
    //   跨零点连日期一起进位）。没有 user.conf 时偏移默认 = +480（Asia/Shanghai）。
    userdb64_local_time64(&g_time_h, &g_time_mi, &g_time_s);
    int rtc_wd = 0;
    userdb64_local_date64(&g_time_y, &g_time_mo, &g_time_d, &rtc_wd);
    if (g_time_y < 2000 || g_time_y > 2063 || g_time_mo < 1 || g_time_mo > 12 || g_time_d < 1 || g_time_d > 31) {
        g_time_y = 2000; g_time_mo = 1; g_time_d = 1;      // RTC 读坏了也不要画 0000-00-00
    }
    g_time_wd = weekday_ymd64(g_time_y, g_time_mo, g_time_d);
    if (g_time_wd < 0) g_time_wd = ((rtc_wd % 7) + 7) % 7;
    put2d64(g_time_str, g_time_h);
    g_time_str[2] = ':';
    put2d64(g_time_str + 3, g_time_mi);
    g_time_str[5] = 0;
    char* p = g_date_str;
    put4d64(p, g_time_y); p += 4;
    *p++ = '-'; put2d64(p, g_time_mo); p += 2;
    *p++ = '-'; put2d64(p, g_time_d); p += 2;
    *p++ = ' ';
    const char* wdstr = weekday_zh64(g_time_wd);
    for (int i = 0; wdstr[i] && p < g_date_str + (int)sizeof(g_date_str) - 1; i++) *p++ = wdstr[i];
    *p = 0;
    (void)weekday_en64;                        // 英文星期名给未来 P3 设置页用（此处保留）
}

// ==================== 绘制：锁屏 ====================
static void paint_lock64(void) {
    const Theme64Tokens* t = theme64_tokens64();
    // 白色亚克力面板（Token：卡片 alpha + 卡片圆角）
    panel64(g_geo.panel_x, g_geo.panel_y, g_geo.panel_w, g_geo.panel_h,
            THEME64_R_CARD, 1, t->title_bg, THEME64_A_CARD);
    // 时间（大号，墨高 72）
    LkBox64 tb{};
    big_text64(g_time_str, g_geo.time_cx, g_geo.time_y, LOCKLOGIN_TIME_INK, t->text, &tb);
    // 年月日 + 星期几（墨高 18）
    LkBox64 db{};
    big_text64(g_date_str, g_geo.date_cx, g_geo.date_y, LOCKLOGIN_DATE_INK, t->title_txt, &db);
    // 底部提示（natural size；英文/中文各一行）
    font_select(FONT_FACE_ASCII);
    const char* hint = "Press Enter or click to sign in";
    const int hw = font_text_width(hint);
    font_draw_text(g_geo.W / 2 - hw / 2, g_geo.hint_y, hint, t->text_dim);
    // 打点（每次进入锁屏只打一遍）
    if (!g_lock_logged) {
        g_lock_logged = 1;
        g_geo.time_box_x = tb.x; g_geo.time_box_y = tb.y; g_geo.time_box_w = tb.w; g_geo.time_box_h = tb.h;
        g_geo.date_box_x = db.x; g_geo.date_box_y = db.y; g_geo.date_box_w = db.w; g_geo.date_box_h = db.h;
        if (lk_log_ok64(LK_LOG_LOCK)) {
            dbg64_line_begin64();
            dbg64_str("[LOCK64] lock text time_ink=");
            dbg64_dec((uint64_t)tb.h);
            dbg64_str("px time_box=");
            dbg64_dec((uint64_t)tb.x); dbg64_str(",");
            dbg64_dec((uint64_t)tb.y); dbg64_str(",");
            dbg64_dec((uint64_t)tb.w); dbg64_str(",");
            dbg64_dec((uint64_t)tb.h);
            dbg64_str(" date_ink=");
            dbg64_dec((uint64_t)db.h);
            dbg64_str("px date_box=");
            dbg64_dec((uint64_t)db.x); dbg64_str(",");
            dbg64_dec((uint64_t)db.y); dbg64_str(",");
            dbg64_dec((uint64_t)db.w); dbg64_str(",");
            dbg64_dec((uint64_t)db.h);
            dbg64_str(" panel_box=");
            dbg64_dec((uint64_t)g_geo.panel_x); dbg64_str(",");
            dbg64_dec((uint64_t)g_geo.panel_y); dbg64_str(",");
            dbg64_dec((uint64_t)g_geo.panel_w); dbg64_str(",");
            dbg64_dec((uint64_t)g_geo.panel_h);
            dbg64_nl();
            dbg64_line_end64();
        }
    }
}

// ==================== 绘制：登录 ====================
static void paint_login64(void) {
    const Theme64Tokens* t = theme64_tokens64();
    const User64Entry* e = userdb64_visible64(g_sel);
    // 头像（圆形 104 + 轻微外阴影）
    avatar_draw64(g_geo.av_cx, g_geo.av_cy, g_geo.av_d, e, g_sel);
    // 用户名（墨高 22）
    if (e) {
        LkBox64 nb{};
        big_text64(e->name, g_geo.name_cx, g_geo.name_y, 22, t->text, &nb);
    }
    // 其他普通用户的小头像（可点；root 不会出现在这里）
    const int nvis = userdb64_normal_count64();
    if (nvis > 1) {
        const int total = nvis * g_geo.small_d + (nvis - 1) * g_geo.small_gap;
        int x0 = (g_geo.W - total) / 2;
        if (x0 < 8) x0 = 8;
        for (int i = 0; i < nvis; i++) {
            const int x = x0 + i * (g_geo.small_d + g_geo.small_gap);
            const User64Entry* u = userdb64_visible64(i);
            if (!u) continue;
            if (i == g_sel) {
                // 选中：加一圈高亮描边（Token 强调色）
                gfx64_stroke_round64(x - 3, g_geo.small_y - 3, g_geo.small_d + 6, g_geo.small_d + 6,
                                     (g_geo.small_d + 6) / 2, t->accent, 200);
            }
            avatar_draw64(x + g_geo.small_d / 2, g_geo.small_y + g_geo.small_d / 2, g_geo.small_d, u, i);
        }
        g_geo.small_x0 = x0;
    } else {
        g_geo.small_x0 = 0;
    }
    // 登录按钮（96×96 / 圆角 24 / 主题渐变）
    arrow_button64(g_geo.btn_x, g_geo.btn_y, g_geo.btn_w);
    // 密码框 + 确认按钮
    if (g_pw_active) {
        panel64(g_geo.pw_x, g_geo.pw_y, g_geo.pw_w, g_geo.pw_h, THEME64_R_BUTTON, 1, t->title_bg, THEME64_A_CARD);
        font_select(FONT_FACE_ASCII);
        char stars[48];
        int n = 0;
        for (int i = 0; i < g_pw_len && n < (int)sizeof(stars) - 2; i++) stars[n++] = '*';
        if (g_caret_on) stars[n++] = '|';
        stars[n] = 0;
        font_draw_text(g_geo.pw_x + 14, g_geo.pw_y + (g_geo.pw_h - font_line_height()) / 2, stars, t->text);
        if (g_pw_len == 0 && !g_pw_fail) {
            const char* ph = "password";
            font_draw_text(g_geo.pw_x + 14, g_geo.pw_y + (g_geo.pw_h - font_line_height()) / 2, ph, t->text_dim);
        }
        // 确认按钮：白底半透明 + 黑字「确认」
        const uint32_t white = rgb(255, 255, 255);
        gfx64_fill_round64(g_geo.pw_btn_x, g_geo.pw_btn_y, g_geo.pw_btn_d, g_geo.pw_btn_d,
                          THEME64_R_BUTTON, white, 210);
        gfx64_stroke_round64(g_geo.pw_btn_x, g_geo.pw_btn_y, g_geo.pw_btn_d, g_geo.pw_btn_d,
                            THEME64_R_BUTTON, t->win_frame, 160);
        {
            const char* ok = "确认";
            font_select(FONT_FACE_CJK);
            const int tw = font_text_width(ok);
            font_draw_text(g_geo.pw_btn_x + (g_geo.pw_btn_d - tw) / 2,
                           g_geo.pw_btn_y + (g_geo.pw_btn_d - font_line_height()) / 2, ok, rgb(0, 0, 0));
        }
        if (g_pw_fail) {
            const char* err = "密码错误，请重试";
            font_select(FONT_FACE_CJK);
            const int ew = font_text_width(err);
            font_draw_text(g_geo.W / 2 - ew / 2, g_geo.err_y, err, t->btn_close);
        }
    }
}

// ==================== 绘制：整块 / 局部 ====================
// 淡入/淡出中的省算优化（QEMU TCG 没有 GPU，整屏逐像素插值太贵）：
//   中间帧只重画"背景 - 中央覆盖层矩形"，并且覆盖层本身（玻璃面板/文字/头像/按钮）不重画 ——
//   它们在动画期间**内容不变**（面板玻璃取的是 gfx64 的壁纸面，不取屏幕背景），端点帧会完整重画。
static int g_overlay_valid = 0;                  // 1 = 覆盖层已经画在当前屏上
static int g_paint_ms_budget = 6;
static uint32_t g_lock_paint_n = 0;

// ★ v0.9.0：1 = paint64 只画不提交（启动动画 -> 锁屏淡入时先把锁屏画进后备缓冲）
static int g_hold_flip = 0;
static void paint64(int px, int py, int pw, int ph) {
    int fw = 0, fh = 0;
    g_fb = fb_surface64(&fw, &fh);
    if (!g_fb) return;                              // 没有后备缓冲：不画（绝不解引用空指针）
    g_fw = fw ? fw : fb_width();
    g_fh = fh ? fh : fb_height();
    g_cx0 = px; g_cy0 = py; g_cx1 = px + pw; g_cy1 = py + ph;
    if (g_cx0 < 0) g_cx0 = 0;
    if (g_cy0 < 0) g_cy0 = 0;
    if (g_cx1 > g_fw) g_cx1 = g_fw;
    if (g_cy1 > g_fh) g_cy1 = g_fh;
    geom64(g_fw, g_fh);                             // 每次绘制按屏幕尺寸重算布局
    if (g_cx1 <= g_cx0 || g_cy1 <= g_cy0) return;
    const uint64_t t0 = ticks64();
    // gfx64 的原语走 fb 的裁剪矩形；这里把它设成同一块
    fb_set_clip(g_cx0, g_cy0, g_cx1 - g_cx0, g_cy1 - g_cy0);
    const int mid_fade = (g_anim_active && g_blur_cur > 0 && g_blur_cur < 256);
    if (mid_fade && g_overlay_valid) {
        // 中间帧：背景拆成"覆盖层矩形之外"的 4 块画（覆盖层矩形里保留上一帧的面板像素）
        const int hx = g_geo.hole_x, hy = g_geo.hole_y, hw = g_geo.hole_w, hh = g_geo.hole_h;
        const int ix0 = g_cx0 > hx ? g_cx0 : hx;
        const int iy0 = g_cy0 > hy ? g_cy0 : hy;
        const int ix1 = g_cx1 < hx + hw ? g_cx1 : hx + hw;
        const int iy1 = g_cy1 < hy + hh ? g_cy1 : hy + hh;
        if (ix1 <= ix0 || iy1 <= iy0) {
            blit_bg64(g_cx0, g_cy0, g_cx1 - g_cx0, g_cy1 - g_cy0);      // 没有交集：整块画
        } else {
            blit_bg64(g_cx0, g_cy0, g_cx1 - g_cx0, iy0 - g_cy0);                 // 上
            blit_bg64(g_cx0, iy1, g_cx1 - g_cx0, g_cy1 - iy1);                   // 下
            blit_bg64(g_cx0, iy0, ix0 - g_cx0, iy1 - iy0);                       // 左
            blit_bg64(ix1, iy0, g_cx1 - ix1, iy1 - iy0);                         // 右
        }
    } else {
        blit_bg64(g_cx0, g_cy0, g_cx1 - g_cx0, g_cy1 - g_cy0);
        if (g_state == LOCKLOGIN_STATE_LOCK) paint_lock64();
        else paint_login64();
        g_overlay_valid = 1;
    }
    cursor64();
    fb_reset_clip();
    if (!g_hold_flip) fb_flip_region(g_cx0, g_cy0, g_cx1 - g_cx0, g_cy1 - g_cy0);
    // ★ v0.9.0：淡入期间 g_hold_flip=1（只画不提交），由 fade_in_lock64() 统一提交帧
    // 帧耗时证据（前 6 次整屏绘制；QEMU TCG 下的真实性能）
    const uint32_t ms = (uint32_t)((ticks64() - t0) * 1000u / PIT_HZ_64);
    if (g_paint_ms_budget > 0 && (g_cx1 - g_cx0) >= g_fw / 2) {
        g_paint_ms_budget--;
        g_lock_paint_n++;
        dbg64_line_begin64();
        dbg64_str("[LOCK64] paint full frame=");
        dbg64_dec((uint64_t)g_lock_paint_n);
        dbg64_str(" ms=");
        dbg64_dec((uint64_t)ms);
        dbg64_str(" rect=");
        dbg64_dec((uint64_t)(g_cx1 - g_cx0));
        dbg64_str("x");
        dbg64_dec((uint64_t)(g_cy1 - g_cy0));
        dbg64_str(" blur=");
        dbg64_dec((uint64_t)(g_blur_cur * LOCKLOGIN_BLUR_PX / 256));
        dbg64_str("/");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ★ v0.9.0：启动动画 -> 锁屏的**淡入**（从黑场里浮出真正的锁屏画面）
//   需求：启动动画淡出 -> 锁屏界面淡入。上一段（gui64 的 boot_logo_fade_in）末尾已把画面拉黑。
//   做法：① 先"只画不提交"地把锁屏画进后备缓冲（paint64 受 g_hold_flip 控制）；
//        ② 快照一份；③ 整屏拉黑提交（冷场）；④ 按 4x4 Bayer 有序抖动分 16 步
//        把快照逐像素"揭示"出来（每个像素全程只写一次，总搬运量 = 1 个全屏）。
//   为什么不用"每帧按亮度乘"：那要每帧读+乘+写整屏（1.0M px），TCG 下一帧就几百 ms。
//   证据：[BOOT64] fade in steps=16 target_ms=… ms=… pattern=bayer-4x4
static const uint8_t kBootBayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
static void fade_in_lock64(int ms) {
    int w = 0, h = 0;
    uint32_t* px = fb_surface64(&w, &h);
    if (!px || w <= 0 || h <= 0) return;
    const uint64_t npx = (uint64_t)w * (uint64_t)h;
    uint32_t* snap = (uint32_t*)kmalloc_64(npx * 4u);
    if (!snap) { fb_flip(); return; }        // 分配不到：直接显示（如实不假装有淡入）
    for (uint64_t i = 0; i < npx; i++) snap[i] = px[i];
    for (uint64_t i = 0; i < npx; i++) px[i] = 0xFF000000u;
    fb_flip();                                // 冷场（全黑）
    const uint32_t t0 = ticks64();
    // ★ v0.9.2：16 步 -> 8 步。用户要求的降级方案是"全屏叠加黑色遮罩、每次按 ~10% 透明度步进"；
    //   这里用等价的低开销实现：4x4 Bayer 有序抖动，每一步把**再 12.5% 的像素**从黑场揭示出来
    //   （step 覆盖率 12.5% -> 25% -> ... -> 100%）。每个像素全程只写一次，总写入量 = 1 屏；
    //   步数减半 = 提交次数减半（每步一次 fb_flip，全屏提交是本函数最贵的部分）。
    const int steps = 8;                      // 12.5%/步（≈ 用户要求的 10% 步进）
    for (int k = 1; k <= steps; k++) {
        panic64_watchdog_kick64();
        const int thr0 = (k - 1) * 16 / steps;    // 这一步新揭示的 Bayer 等级区间 [thr0, thr1)
        const int thr1 = k * 16 / steps;
        int rowmask[4];
        for (int r = 0; r < 4; r++) {
            int m = 0;
            for (int j = 0; j < 4; j++) {
                const int lv = kBootBayer4[r * 4 + j];
                if (lv >= thr0 && lv < thr1) m |= (1 << j);
            }
            rowmask[r] = m;
        }
        for (int y = 0; y < h; y++) {
            const int m = rowmask[y & 3];
            if (!m) continue;
            uint32_t* row = px + (uint64_t)y * w;
            const uint32_t* srow = snap + (uint64_t)y * w;
            for (int x = 0; x < w; x += 4) {
                if (m & 1) row[x] = srow[x];
                if ((m & 2) && x + 1 < w) row[x + 1] = srow[x + 1];
                if ((m & 4) && x + 2 < w) row[x + 2] = srow[x + 2];
                if ((m & 8) && x + 3 < w) row[x + 3] = srow[x + 3];
            }
        }
        fb_flip();
        const uint32_t want = (uint32_t)ms * (uint32_t)k / (uint32_t)steps;
        for (;;) {                            // 摊到 ms 上（落后就不等）
            const uint32_t el = (uint32_t)((uint64_t)(ticks64() - t0) * 1000u / PIT_HZ_64);
            if (el >= want) break;
            panic64_watchdog_kick64();
            __asm__ volatile("pause");
        }
    }
    kfree_64(snap);
    const uint32_t dt = (uint32_t)((uint64_t)(ticks64() - t0) * 1000u / PIT_HZ_64);
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[BOOT64] fade in steps=");
        dbg64_dec((uint64_t)steps);
        dbg64_str(" target_ms=");
        dbg64_dec((uint64_t)ms);
        dbg64_str(" ms=");
        dbg64_dec((uint64_t)dt);
        dbg64_str(" pattern=bayer-4x4 pct=");
        dbg64_dec((uint64_t)(100 / steps));
        dbg64_str(" (lock screen revealed from black after the boot animation)");
        dbg64_nl();
        dbg64_line_end64();
    }
}

static void paint_full64(void) { paint64(0, 0, fb_width(), fb_height()); }

// ==================== 动画 ====================
static void anim_start64(int from, int to, int dir_in) {
    g_anim_from = from;
    g_anim_to = to;
    g_anim_t0 = ticks64();
    g_anim_ms = theme64_dur64(LOCKLOGIN_ANIM_MS);
    if (g_anim_ms < 250) g_anim_ms = 250;       // 需求：250–350ms（减少动画开关最多把它压到 250）
    if (g_anim_ms > 350) g_anim_ms = 350;
    g_anim_active = 1;
    g_anim_dir_in = dir_in;
    g_anim_logged = 0;
    g_anim_last_v = -1;
}

// 推进动画；返回 1 = 需要重绘
static int anim_tick64(void) {
    if (!g_anim_active) return 0;
    const uint32_t now = ticks64();
    const uint32_t el = (uint32_t)(now - g_anim_t0);
    const uint32_t wall_ms = el * 1000u / PIT_HZ_64;
    int done = 0;
    uint32_t t_ms = wall_ms;
    if (wall_ms >= g_anim_ms) {
        g_blur_cur = g_anim_to;
        g_anim_active = 0;
        done = 1;
        t_ms = g_anim_ms;                    // 动画的**逻辑时钟**封顶在时长（帧可能落得更晚）
        g_overlay_valid = 0;                 // 结束帧要完整重画（覆盖层与最终背景一起）
    } else {
        int tt = (int)((uint64_t)wall_ms * 256u / (g_anim_ms ? g_anim_ms : 1));
        if (tt > 256) tt = 256;
        const int ev = theme64_ease64(tt);
        g_blur_cur = g_anim_from + (g_anim_to - g_anim_from) * ev / 256;
    }
    // 采样打点（同一动画里 v 变化且间隔 >= 60ms 才打；上限 12 行/类，防刷屏）
    const int v = (g_blur_cur * LOCKLOGIN_BLUR_PX) / 256;
    if (done || (v != g_anim_last_v && (g_anim_logged == 0 || t_ms - g_anim_logged >= 60))) {
        if (lk_log_ok64(LK_LOG_ANIM)) {
            g_anim_logged = t_ms;
            g_anim_last_v = v;
            dbg64_line_begin64();
            dbg64_str("[LOGIN64] blur anim dir=");
            dbg64_str(g_anim_dir_in ? "in" : "out");
            dbg64_str(" t=");
            dbg64_dec((uint64_t)t_ms);
            dbg64_str("ms v=");
            dbg64_dec((uint64_t)v);
            dbg64_str("/");
            dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
            dbg64_str(" wall=");
            dbg64_dec((uint64_t)wall_ms);
            dbg64_str("ms anim=");
            dbg64_dec((uint64_t)g_anim_ms);
            dbg64_str("ms\n");
            dbg64_line_end64();
        }
    }
    return 1;
}

// ==================== 状态切换 ====================
static const User64Entry* sel_user64() { return userdb64_visible64(g_sel); }

static void clamp_sel64() {
    const int n = userdb64_normal_count64();
    if (n <= 0) { g_sel = 0; return; }
    if (g_sel < 0) g_sel = 0;
    if (g_sel >= n) g_sel = n - 1;
}

static void log_userlist64() {
    if (!lk_log_ok64(LK_LOG_LOGIN)) return;
    dbg64_line_begin64();
    dbg64_str("[LOGIN64] userlist n=");
    dbg64_dec((uint64_t)userdb64_normal_count64());
    dbg64_str(" names=");
    const int n = userdb64_normal_count64();
    for (int i = 0; i < n; i++) {
        const User64Entry* u = userdb64_visible64(i);
        if (i) dbg64_str(",");
        dbg64_str(u ? u->name : "?");
    }
    if (n == 0) dbg64_str("(none)");
    dbg64_str(" root=hidden=1 sel=");
    dbg64_dec((uint64_t)g_sel);
    dbg64_nl();
    dbg64_line_end64();
}

static void enter_lock64(const char* why) {
    g_overlay_valid = 0;                   // 界面换了：覆盖层必须重画
    g_lw_dead = 0;                         // ★ v0.12.13：每次进入锁屏给锁屏壁纸面一次重分配机会
    g_state = LOCKLOGIN_STATE_LOCK;
    g_pw_active = 0;
    g_pw_len = 0;
    g_pw[0] = 0;
    g_pw_fail = 0;
    g_lock_t0 = ticks64();
    clamp_sel64();
    ensure_blur64();                       // 让 [LOGIN64] blur tile 行提前备好（模糊结果可复用）
    // ★ v0.12.13：[LOCK64] wall 行改由 lock_wall_build64() 在**每次重建**时打（锁屏壁纸现在有自己的
    //   缓存键，运行期换壁纸也能看到新的一行）；这里只保留"背景清晰"的像素证据。
    if (!g_wall_logged) {
        g_wall_logged = 1;
        // （旧版这里打 [LOCK64] wall src=<桌面壁纸描述> —— 已随"锁屏壁纸解耦"移到 lock_wall_build64()）
        // 清晰证据：背景 tile 的局部方差（与 [GFX64] blur tile 的 var_src 同源同位置）
        const int w = fb_width(), h = fb_height();
        int sw = 0, sh = 0;
        const uint32_t* surf = wall_surface64(&sw, &sh);
        const int vx = (w - 600) / 2, vy = h - THEME64_DOCK_MARGIN - THEME64_DOCK_H;
        const uint64_t var = surf ? gfx64_var64(surf, sw, vx, vy, 32, 32) : 0;
        g_bg_tile_var = var;
        if (lk_log_ok64(LK_LOG_LOCK)) {
            dbg64_line_begin64();
            dbg64_str("[LOCK64] bg tile x=");
            dbg64_dec((uint64_t)vx);
            dbg64_str(" y=");
            dbg64_dec((uint64_t)vy);
            dbg64_str(" wh=32x32 var=");
            dbg64_dec(var);
            dbg64_str(" src=wall-surface blur=0 (sharp)");
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] lock screen shown time=");
        dbg64_str(g_time_str);
        dbg64_str(" date=");
        dbg64_str(g_date_str);
        dbg64_str(" weekday=");
        dbg64_str(weekday_zh64(g_time_wd));
        dbg64_str(" blur_bg=0 why=");
        dbg64_str(why ? why : "-");
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ★ 口令策略判定（定义在下方；这里先声明，因为 enter_login64 的 login screen 打点要用）
static int lk_need_pw64(const User64Entry* u);
static void enter_login64(const char* why) {
    g_state = LOCKLOGIN_STATE_LOGIN;
    g_pw_active = 0;
    g_pw_len = 0;
    g_pw[0] = 0;
    g_pw_fail = 0;
    ensure_blur64();
    // ★ v0.9.3：锁屏 -> 登录 改成 300ms 的过渡（背景 清晰->模糊 + 1.00->1.05，登录框 0.95->1.00 淡入）。
    //   老路径是 anim_start64(...) 由主循环逐帧增量重绘 + 局部提交（会撕裂/看起来像硬切），已由
    //   trans_lock_to_login64() 取代：整帧画完后**一次** fb_flip()，时长按 delta_time 走墙钟。
    g_overlay_valid = 0;                     // 界面换了（锁屏->登录）：覆盖层必须重画
    const User64Entry* u = sel_user64();
    if (lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] login screen shown blur=");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str(" anim=");
        dbg64_dec((uint64_t)g_anim_ms);
        dbg64_str("ms user=");
        dbg64_str(u ? u->name : "-");
        dbg64_str(" password=");
        dbg64_str(lk_need_pw64(u) ? "required" : "none");
        dbg64_str(" avatar=");
        dbg64_str((u && u->avatar[0]) ? u->avatar : "builtin");
        dbg64_str(" why=");
        dbg64_str(why ? why : "-");
        dbg64_nl();
        dbg64_line_end64();
    }
    log_userlist64();
    trans_lock_to_login64();                 // ★ v0.9.3：300ms 过渡（阻塞；结束即登录界面就绪）
    if (u && !u->avatar[0] && lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] avatar user=");
        dbg64_str(u->name);
        dbg64_str(" src=builtin:");
        dbg64_dec((uint64_t)(g_sel % 3));
        dbg64_str(" (procedural)\n");
        dbg64_line_end64();
    }
}

static void back_to_lock64(const char* why) {
    g_state = LOCKLOGIN_STATE_LOCK;
    g_bg_zoom256 = 256;                    // ★ v0.9.3：回锁屏 -> 背景缩放复位到 1.00（同一动画反向）
    g_overlay_valid = 0;                   // 回锁屏：覆盖层（面板+大号时间）必须重画
    g_pw_active = 0;
    g_pw_len = 0;
    g_pw[0] = 0;
    g_pw_fail = 0;
    if (lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] lock screen restored (ESC) anim=");
        dbg64_dec((uint64_t)g_anim_ms);
        dbg64_str("ms blur ");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str("->0 why=");
        dbg64_str(why ? why : "-");
        dbg64_nl();
        dbg64_line_end64();
    }
    anim_start64(g_blur_cur, 0, 0);
}

static void do_login64(const char* how) {
    const User64Entry* u = sel_user64();
    if (!u) return;
    if (userdb64_login64(u->name) != 0) return;
    g_pw_active = 0;
    g_pw_len = 0;
    g_pw[0] = 0;
    g_pw_fail = 0;
    g_state = LOCKLOGIN_STATE_DESKTOP;
    g_anim_active = 0;
    g_blur_cur = 0;
    if (lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] login ok user=");
        dbg64_str(u->name);
        dbg64_str(" uid=");
        dbg64_dec((uint64_t)u->uid);
        dbg64_str(" via=");
        dbg64_str(how ? how : "-");
        dbg64_str(" blur=");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str(" (session identity set; GUI user fixed)\n");
        dbg64_line_end64();
    }
    // ★ 系统音效：开机/解锁完成 -> startup（后续锁屏解锁也走这里；用已有 hda64 驱动播内置素材）
    (void)hda64_play_named64("startup", "login-ok");
}

// ★ /etc/user.conf（安装向导写入）决定的"这台机器的用户名与口令策略"：
//   * 只对"配置里那个用户"生效 —— 别的账户仍按 /etc/users.db 自己的 hash 走（多用户语义不变）
//   * pass_set=0（安装时密码留空）-> 不需要口令，直接进桌面（需求原文）
static int lk_uc_applies64(const User64Entry* u) {
    if (!u) return 0;
    const char* cu = userdb64_userconf_user64();
    if (!cu || !cu[0]) return 0;
    int i = 0;
    for (; cu[i] && u->name[i]; i++) if (cu[i] != u->name[i]) return 0;
    return cu[i] == 0 && u->name[i] == 0;
}
static int lk_need_pw64(const User64Entry* u) {
    if (!u) return 0;
    if (lk_uc_applies64(u)) return userdb64_userconf_pass_set64() ? 1 : 0;
    return u->hash[0] ? 1 : 0;
}
// 尝试提交登录（按需弹密码框）
static void submit_login64(const char* how) {
    const User64Entry* u = sel_user64();
    if (!u) return;
    if (!lk_need_pw64(u)) {                // 没设密码（或安装时留空）：直接进桌面
        do_login64(how);
        return;
    }
    if (!g_pw_active) {                    // 第一次回车/点击：弹密码框
        g_pw_active = 1;
        g_pw_len = 0;
        g_pw[0] = 0;
        g_pw_fail = 0;
        g_caret_t0 = ticks64();
        g_caret_on = 1;
        if (lk_log_ok64(LK_LOG_LOGIN)) {
            dbg64_line_begin64();
            dbg64_str("[LOGIN64] password prompt user=");
            dbg64_str(u->name);
            dbg64_str(" box=");
            dbg64_dec((uint64_t)LOCKLOGIN_PW_W);
            dbg64_str("x");
            dbg64_dec((uint64_t)LOCKLOGIN_PW_H);
            dbg64_str(" btn=");
            dbg64_dec((uint64_t)LOCKLOGIN_PW_BTN);
            dbg64_str("x");
            dbg64_dec((uint64_t)LOCKLOGIN_PW_BTN);
            dbg64_str(" (frosted glass; white button with black text)\n");
            dbg64_line_end64();
        }
        return;
    }
    // 已有密码输入：校验
    //   安装配置里那个用户 -> 按 /etc/user.conf 的 salt+hash 算；其他用户仍按 /etc/users.db
    const int idx = userdb64_find64(u->name);
    int pw_ok = 0;
    if (lk_uc_applies64(u)) pw_ok = (userdb64_userconf_check_pw64(g_pw) == 1) ? 1 : 0;
    else if (idx >= 0)      pw_ok = (userdb64_check_password64(idx, g_pw) == 1) ? 1 : 0;
    if (pw_ok) {
        do_login64(how);
        return;
    }
    g_pw_attempts++;
    g_pw_fail = 1;
    for (int i = 0; i < (int)sizeof(g_pw); i++) g_pw[i] = 0;   // 失败就丢掉输入（不留内存明文）
    g_pw_len = 0;
    if (lk_log_ok64(LK_LOG_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[LOGIN64] password wrong user=");
        dbg64_str(u->name);
        dbg64_str(" attempt=");
        dbg64_dec((uint64_t)g_pw_attempts);
        dbg64_str(" (input discarded; hash mismatch)\n");
        dbg64_line_end64();
    }
}

// ==================== 输入 ====================
static int hit64(int mx, int my, int x, int y, int w, int h) {
    return (mx >= x && my >= y && mx < x + w && my < y + h);
}

static void lock_input_touch64() { g_lock_t0 = ticks64(); }

static void handle_click64(int mx, int my) {
    if (g_state == LOCKLOGIN_STATE_LOCK) {
        enter_login64("click");
        return;
    }
    if (g_state != LOCKLOGIN_STATE_LOGIN) return;
    // 小头像（切换用户）
    const int nvis = userdb64_normal_count64();
    if (nvis > 1) {
        const int total = nvis * g_geo.small_d + (nvis - 1) * g_geo.small_gap;
        int x0 = (g_geo.W - total) / 2;
        if (x0 < 8) x0 = 8;
        for (int i = 0; i < nvis; i++) {
            const int x = x0 + i * (g_geo.small_d + g_geo.small_gap);
            if (hit64(mx, my, x, g_geo.small_y, g_geo.small_d, g_geo.small_d)) {
                if (i != g_sel) {
                    g_sel = i;
                    g_pw_active = 0;
                    g_pw_len = 0;
                    g_pw_fail = 0;
                    const User64Entry* u = sel_user64();
                    if (lk_log_ok64(LK_LOG_LOGIN)) {
                        dbg64_line_begin64();
                        dbg64_str("[LOGIN64] user select idx=");
                        dbg64_dec((uint64_t)i);
                        dbg64_str(" user=");
                        dbg64_str(u ? u->name : "-");
                        dbg64_str(" avatar=");
                        dbg64_str((u && u->avatar[0]) ? u->avatar : "builtin");
                        dbg64_nl();
                        dbg64_line_end64();
                    }
                }
                return;
            }
        }
    }
    // 确认按钮
    if (g_pw_active && hit64(mx, my, g_geo.pw_btn_x, g_geo.pw_btn_y, g_geo.pw_btn_d, g_geo.pw_btn_d)) {
        if (lk_log_ok64(LK_LOG_LOGIN)) {
            dbg64_line_begin64();
            dbg64_str("[LOGIN64] login button key=click\n");
            dbg64_line_end64();
        }
        submit_login64("click-confirm");
        return;
    }
    // 密码框本体：点击 = 聚焦（无操作，保持焦点）
    if (g_pw_active && hit64(mx, my, g_geo.pw_x, g_geo.pw_y, g_geo.pw_w, g_geo.pw_h)) return;
    // 登录按钮
    if (hit64(mx, my, g_geo.btn_x, g_geo.btn_y, g_geo.btn_w, g_geo.btn_h)) {
        if (lk_log_ok64(LK_LOG_LOGIN)) {
            dbg64_line_begin64();
            dbg64_str("[LOGIN64] login button key=click\n");
            dbg64_line_end64();
        }
        submit_login64("click");
        return;
    }
}

static void handle_key64(uint8_t c) {
    lock_input_touch64();
    if (g_state == LOCKLOGIN_STATE_LOCK) {
        if (c == '\n' || c == '\r' || c == ' ') enter_login64("key");
        return;
    }
    if (g_state != LOCKLOGIN_STATE_LOGIN) return;
    if (g_pw_active) {
        if (c == 0x1B) {                          // ESC：取消密码框（留在登录界面）
            g_pw_active = 0;
            g_pw_len = 0;
            for (int i = 0; i < (int)sizeof(g_pw); i++) g_pw[i] = 0;
            if (lk_log_ok64(LK_LOG_LOGIN)) {
                dbg64_line_begin64();
                dbg64_str("[LOGIN64] login cancel (ESC from password box)\n");
                dbg64_line_end64();
            }
            return;
        }
        if (c == '\n' || c == '\r') {
            if (lk_log_ok64(LK_LOG_LOGIN)) {
                dbg64_line_begin64();
                dbg64_str("[LOGIN64] login button key=enter\n");
                dbg64_line_end64();
            }
            submit_login64("key-enter");
            return;
        }
        if (c == '\b' || c == 0x7F) {
            if (g_pw_len > 0) g_pw[--g_pw_len] = 0;
            g_pw_fail = 0;
            return;
        }
        if (c >= 0x20 && c < 0x7F && g_pw_len < (int)sizeof(g_pw) - 1) {
            g_pw[g_pw_len++] = (char)c;
            g_pw[g_pw_len] = 0;
            g_pw_fail = 0;
        }
        return;
    }
    if (c == 0x1B) { back_to_lock64("esc"); return; }
    // 左右方向键：切换选中的普通用户（Windows 风格；也给自动验收一条**确定性**的切换路径，
    // 不依赖鼠标闭环定位。0xFB/0xFC = input.cpp 的 NAV_LEFT/NAV_RIGHT）
    if (c == 0xFB || c == 0xFC) {
        const int n = userdb64_normal_count64();
        if (n > 0) {
            g_sel = (c == 0xFC) ? (g_sel + 1) % n : (g_sel + n - 1) % n;
            g_pw_active = 0;
            g_pw_len = 0;
            g_pw_fail = 0;
            g_overlay_valid = 0;
            const User64Entry* u = sel_user64();
            if (lk_log_ok64(LK_LOG_LOGIN)) {
                dbg64_line_begin64();
                dbg64_str("[LOGIN64] user select idx=");
                dbg64_dec((uint64_t)g_sel);
                dbg64_str(" user=");
                dbg64_str(u ? u->name : "-");
                dbg64_str(" avatar=");
                dbg64_str((u && u->avatar[0]) ? u->avatar : "builtin");
                dbg64_str(" via=arrow\n");
                dbg64_line_end64();
            }
        }
        return;
    }
    if (c == '\n' || c == '\r' || c == ' ') {
        if (lk_log_ok64(LK_LOG_LOGIN)) {
            dbg64_line_begin64();
            dbg64_str("[LOGIN64] login button key=enter\n");
            dbg64_line_end64();
        }
        submit_login64("key-enter");
    }
}

// ==================== 每帧 tick（gui64 主循环 / 开机循环共用）====================
static void locklogin64_tick_once64() {
    // 1) 时间（每秒）：字符串变了就重画"时间/日期盒子"那一小块（不整屏，QEMU 下整屏很贵）
    {
        char prev[48];
        int k = 0;
        for (int i = 0; g_time_str[i] && k < 47; i++) prev[k++] = g_time_str[i];
        prev[k] = 0;
        refresh_time64(0);
        if (g_state == LOCKLOGIN_STATE_LOCK && (s_eq(prev, g_time_str) == 0)) {
            const int x0 = (g_geo.time_box_x < g_geo.date_box_x ? g_geo.time_box_x : g_geo.date_box_x) - 8;
            const int y0 = g_geo.time_box_y - 8;
            const int x1 = (g_geo.time_box_x + g_geo.time_box_w > g_geo.date_box_x + g_geo.date_box_w
                            ? g_geo.time_box_x + g_geo.time_box_w : g_geo.date_box_x + g_geo.date_box_w) + 8;
            const int y1 = g_geo.date_box_y + g_geo.date_box_h + 8;
            if (x1 > x0 && y1 > y0) paint64(x0, y0, x1 - x0, y1 - y0);
        }
    }
    // 2) 输入
    const int mx = mouse_get_x(), my = mouse_get_y();
    if (mx != g_cur_x || my != g_cur_y) {
        const int ox = g_cur_x, oy = g_cur_y;
        g_prev_cur_x = ox; g_prev_cur_y = oy;
        g_cur_x = mx; g_cur_y = my;
        if (ox >= 0) paint64(ox - 2, oy - 2, 18, 22);
        paint64(mx - 2, my - 2, 18, 22);
    }
    if (mouse_button_pressed(0)) { mouse_consume_pressed(0); handle_click64(mx, my); }
    uint8_t c = 0;
    int had_key = 0;
    while (kbd_pop_char(&c)) { had_key = 1; handle_key64(c); }
    // 2b) 口令框区域局部重画（输入/闪烁；比整屏便宜一个数量级）
    if (g_pw_active && g_state != LOCKLOGIN_STATE_DESKTOP) {
        const int x0 = g_geo.pw_x - 8, y0 = g_geo.pw_y - 8;
        const int x1 = g_geo.pw_btn_x + g_geo.pw_btn_d + 8;
        const int y1 = g_geo.err_y + 26;
        if (had_key) paint64(x0, y0, x1 - x0, y1 - y0);
        if ((uint32_t)(ticks64() - g_caret_t0) >= PIT_HZ_64 / 2) {     // 光标闪烁
            g_caret_t0 = ticks64();
            g_caret_on = !g_caret_on;
            paint64(x0, y0, x1 - x0, y1 - y0);
        }
    } else if (had_key && g_state != LOCKLOGIN_STATE_DESKTOP) {
        g_overlay_valid = 0;                     // 其他按键：下一次绘制重画覆盖层
    }
    // 4) 动画
    if (anim_tick64()) paint_full64();
    // 5) 自动登录（★ 缺陷 4 修复：**默认关闭**。）
    //    需求：登录界面必须等用户**显式输入**（回车 / 点登录按钮）才进桌面；无密码用户也不许自动跳过。
    //    所以 ui.login.auto 的默认值从 1 改成 0；只有显式 `cfg set ui.login.auto 1`（或打了这个键的老盘）
    //    才恢复"空闲 N 秒自动进桌面"的旧行为，且只对**无密码**用户生效。
    //    ★ 每秒重读一次配置：终端里 `cfg set ui.login.auto 1` 能立刻生效。
    {
        static uint32_t cfg_recheck = 0;
        if ((uint32_t)(ticks64() - cfg_recheck) >= PIT_HZ_64) {
            cfg_recheck = ticks64();
            g_auto_login = config64_get_bool64("ui.login.auto", 0);
            const int ms = config64_get_int64("ui.login.auto_delay_ms", (int)g_auto_ms);
            if (ms >= 1000 && ms <= 60000) g_auto_ms = (uint32_t)ms;
        }
    }
    if (g_state != LOCKLOGIN_STATE_DESKTOP && g_auto_login && !g_pw_active && !g_auto_fired) {
        const User64Entry* u = sel_user64();
        if (u && !u->hash[0] && g_auto_ms > 0 && (uint32_t)(ticks64() - g_lock_t0) >= ms_to_ticks64(g_auto_ms)) {
            g_auto_fired = 1;
            if (lk_log_ok64(LK_LOG_LOCK)) {
                dbg64_line_begin64();
                dbg64_str("[LOCK64] auto login user=");
                dbg64_str(u->name);
                dbg64_str(" delay=");
                dbg64_dec((uint64_t)g_auto_ms);
                dbg64_str("ms (ui.login.auto=1; set 0 to require a key/click)\n");
                dbg64_line_end64();
            }
            if (g_state == LOCKLOGIN_STATE_LOCK) enter_login64("auto");
            submit_login64("auto");
            paint_full64();
        }
    }
    // 6) 状态切换时整屏重绘
    if (g_state != LOCKLOGIN_STATE_DESKTOP) {
        static int last_state = -1;
        if (last_state != g_state) {
            last_state = g_state;
            paint_full64();
        }
    }
}

// 开机路径：锁屏 -> 登录 -> 桌面（返回时 state == DESKTOP）
void locklogin64_run64() {
    locklogin64_init64();
    (void)locklogin64_selftest64();      // 纯逻辑自检（数字区间/星期换算/用户过滤）→ [LOCK64] selftest PASS
    refresh_time64(1);
    g_lock_logged = 0;
    g_wall_logged = 0;
    g_auto_fired = 0;
    g_blur_cur = 0;
    g_anim_active = 0;
    g_cur_x = mouse_get_x(); g_cur_y = mouse_get_y();
    g_prev_cur_x = g_cur_x; g_prev_cur_y = g_cur_y;
    g_state = LOCKLOGIN_STATE_LOCK;
    enter_lock64("boot");
    // ★ v0.9.0：启动动画淡出 -> 锁屏淡入。先把锁屏**画进后备缓冲但不提交**（g_hold_flip），
    //   再交给 fade_in_lock64() 从黑场逐像素揭示（见该函数上面的说明与 [BOOT64] fade in 打点）。
    g_hold_flip = 1;
    paint_full64();                  // 画进后备缓冲（清晰背景 + 大号时间），此刻不提交
    g_hold_flip = 0;
    fade_in_lock64(500);        // ★ v0.9.2：8 步 x ~62ms（比 16 步省一半全屏提交）
    // 20px 背景模糊**算一次**缓存起来（QEMU TCG 下要几百 ms）——放在首帧之后，
    // 锁屏先可见；登录时（清晰->模糊）直接用缓存，动画才跑得动。
    ensure_blur64();
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] bg blur ready r=");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str(" ticks=");
        dbg64_dec((uint64_t)g_blur_ms);
        dbg64_str("ms=");
        dbg64_dec((uint64_t)(g_blur_ms * 1000u / PIT_HZ_64));
        dbg64_str(" cached=1 (computed once, reused by the login fade)\n");
        dbg64_line_end64();
    }
    // ★ 自动登录计时从"锁屏真正可交互"开始算：开机时那一次 20px 背景模糊（QEMU TCG 下几秒）
    //   不该吃掉用户看到的锁屏时间，也不该让绘制/模糊期间注入的输入被自动登录抢先。
    g_lock_t0 = ticks64();
    while (g_state != LOCKLOGIN_STATE_DESKTOP) {
        panic64_watchdog_kick64();
        (void)config64_tick64();
        locklogin64_tick_once64();
        __asm__ volatile("pause");
    }
    fb_reset_clip();
}

// 终端 `loginctl lock`：回到锁屏（gui64 主循环的 hook 会接管输入与重绘）
void locklogin64_lock64(const char* why) {
    if (g_state == LOCKLOGIN_STATE_LOCK) return;
    kbd_drain();                    // 丢掉残留按键（含刚刚那个回车）
    mouse_drain();
    g_auto_fired = 0;
    g_lock_logged = 0;
    g_cur_x = mouse_get_x(); g_cur_y = mouse_get_y();
    g_prev_cur_x = g_cur_x; g_prev_cur_y = g_cur_y;
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] lock requested by=");
        dbg64_str(why ? why : "?");
        dbg64_str(" (loginctl lock)\n");
        dbg64_line_end64();
    }
    g_blur_cur = 0;
    g_anim_active = 0;
    enter_lock64("loginctl lock");
    locklogin64_tick_once64();
    (void)locklogin64_selftest64();
    // ★ 修复（②）：锁定后**立刻整屏重绘一次锁屏**。原因是这一帧里 gui64 的帧尾本来还会 render()
    //   一次（画桌面/窗口/Dock/开始菜单），而覆盖层（锁屏）原来只靠 ~300ms 的模糊动画结束帧才整屏
    //   重画 —— 那之前屏幕上留下的就是"锁屏仍显示 Dock/开始菜单"的像素。现在：
    //   (1) gui64 帧尾见到锁屏就整帧跳过渲染（见 kernel/gui64.cpp 的帧尾判定）；
    //   (2) 这里立即整屏重画覆盖层，进锁屏的第一帧就是锁屏自己的画面（不等动画）。
    g_overlay_valid = 0;
    paint_full64();
    if (lk_log_ok64(LK_LOG_LOCK)) {
        dbg64_line_begin64();
        dbg64_str("[LOCK64] lock repaint immediate full rect=");
        dbg64_dec((uint64_t)fb_width());
        dbg64_str("x");
        dbg64_dec((uint64_t)fb_height());
        dbg64_str(" blur=");
        dbg64_dec((uint64_t)(g_blur_cur * LOCKLOGIN_BLUR_PX / 256));
        dbg64_str("/");
        dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
        dbg64_str(" (no 300ms wait; desktop layer skipped this frame)\n");
        dbg64_line_end64();
    }
}

void locklogin64_init64() {
    for (int i = 0; i < LK_LOG_N; i++) g_lk_used[i] = 0;
    g_auto_login = config64_get_bool64("ui.login.auto", 0);   // ★ 缺陷 4：默认 0 = 只等用户输入
    g_auto_ms = (uint32_t)config64_get_int64("ui.login.auto_delay_ms", 8000);
    // 默认选中"上次登录的用户"（找不到就第一个普通用户）
    const char* last = userdb64_last_user64();
    g_sel = 0;
    if (last && last[0]) {
        const int n = userdb64_normal_count64();
        for (int i = 0; i < n; i++) {
            const User64Entry* u = userdb64_visible64(i);
            if (u && s_eq(u->name, last)) { g_sel = i; break; }
        }
    }
    clamp_sel64();
    g_lock_t0 = ticks64();
    // ★ 读取安装向导写下的 /etc/user.conf（名字/口令策略/时区）；幂等，读不到就用默认值
    (void)userdb64_userconf_load64();
    // ★ 默认选中项**保持原契约**：优先"上次登录的用户"（上面的 last）。
    //    只有在**没有任何历史记录**时，才拿安装时填的用户名当兜底。
    //    （踩过：直接让 user.conf 覆盖默认选中项，会把 locklogin64_test 的
    //      "默认选中上次登录用户 alice" 那条判据弄红 —— 那是既有可用性契约，不该改。）
    if (!(last && last[0])) {
        const char* cu = userdb64_userconf_user64();
        if (cu && cu[0]) {
            const int n = userdb64_normal_count64();
            for (int i = 0; i < n; i++) {
                const User64Entry* u = userdb64_visible64(i);
                if (u && s_eq(u->name, cu)) { g_sel = i; break; }
            }
        }
    }
    clamp_sel64();
    refresh_time64(1);      // ★ 时区一进来就生效（否则首帧先画 UTC 一秒再跳）
}

int locklogin64_state64() { return g_state; }
const char* locklogin64_state_name64() {
    switch (g_state) {
        case LOCKLOGIN_STATE_LOCK: return "LOCK";
        case LOCKLOGIN_STATE_LOGIN: return "LOGIN";
        default: return "DESKTOP";
    }
}
int locklogin64_active64() { return g_state != LOCKLOGIN_STATE_DESKTOP; }

// gui64 主循环的 hook：状态 != DESKTOP 时由本层接管（返回 1 = 本帧已被消费）
// ★ v0.9.3：把登录层快照交给 gui64（第二段过渡要把登录层淡出/上移）
int locklogin64_layer64(const uint32_t** snap, const uint32_t** bg,
                        int* x, int* y, int* w, int* h) {
    if (!g_lg_snap || !g_lg_bg || g_lg_sw <= 0 || g_lg_sh <= 0) return 0;
    if (snap) *snap = g_lg_snap;
    if (bg)   *bg = g_lg_bg;
    if (x) *x = g_lg_sx;
    if (y) *y = g_lg_sy;
    if (w) *w = g_lg_sw;
    if (h) *h = g_lg_sh;
    return 1;
}

int locklogin64_tick64() {
    if (g_state == LOCKLOGIN_STATE_DESKTOP) return 0;
    locklogin64_tick_once64();
    return 1;
}

// ==================== 自检 ====================
int locklogin64_selftest64() {
    int fails = 0;
    // 1) 需求里的数字必须落在区间里（改坏了这里立刻红）
    if (LOCKLOGIN_TIME_INK < 64 || LOCKLOGIN_TIME_INK > 80) fails |= 1;
    if (LOCKLOGIN_DATE_INK < 16 || LOCKLOGIN_DATE_INK > 20) fails |= 2;
    if (LOCKLOGIN_ANIM_MS < 250 || LOCKLOGIN_ANIM_MS > 350) fails |= 4;
    if (LOCKLOGIN_AVATAR_PX < 96 || LOCKLOGIN_AVATAR_PX > 112) fails |= 8;
    if (LOCKLOGIN_BTN_PX != 96 || LOCKLOGIN_BTN_R != 24) fails |= 16;
    if (LOCKLOGIN_PW_W != 360 || LOCKLOGIN_PW_H != 48 || LOCKLOGIN_PW_BTN != 48) fails |= 32;
    if (LOCKLOGIN_BLUR_PX != 20) fails |= 64;
    // 2) 星期换算（Zeller）：2026-09-25 = 星期五(5)、2000-01-01 = 星期六(6)
    if (weekday_ymd64(2026, 9, 25) != 5) fails |= 128;
    if (weekday_ymd64(2000, 1, 1) != 6) fails |= 256;
    // 3) 登录界面代码路径只看普通用户（root 不进列表）
    const int n = userdb64_normal_count64();
    for (int i = 0; i < n; i++) {
        const User64Entry* u = userdb64_visible64(i);
        if (!u || (u->flags & USERDB64_F_ROOT) || u->hidden) fails |= 512;
    }
    if (userdb64_find_root64() == nullptr) fails |= 512;
    // 4) 时间/日期字符串格式（HH:MM / YYYY-MM-DD 星期X）
    refresh_time64(1);
    if (s_len(g_time_str) != 5 || g_time_str[2] != ':') fails |= 1024;
    if (s_len(g_date_str) < 10 || g_date_str[4] != '-' || g_date_str[7] != '-') fails |= 1024;
    // 5) 一秒宽度 > 0（动画时间基）
    if (PIT_HZ_64 == 0) fails |= 2048;

    dbg64_line_begin64();
    dbg64_str("[LOCK64] selftest ");
    dbg64_str(fails == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fails);
    dbg64_str(" time_ink=");
    dbg64_dec((uint64_t)LOCKLOGIN_TIME_INK);
    dbg64_str(" date_ink=");
    dbg64_dec((uint64_t)LOCKLOGIN_DATE_INK);
    dbg64_str(" blur=");
    dbg64_dec((uint64_t)LOCKLOGIN_BLUR_PX);
    dbg64_str(" anim=");
    dbg64_dec((uint64_t)LOCKLOGIN_ANIM_MS);
    dbg64_str("ms avatar=");
    dbg64_dec((uint64_t)LOCKLOGIN_AVATAR_PX);
    dbg64_str(" btn=");
    dbg64_dec((uint64_t)LOCKLOGIN_BTN_PX);
    dbg64_str("x");
    dbg64_dec((uint64_t)LOCKLOGIN_BTN_PX);
    dbg64_str(" r=");
    dbg64_dec((uint64_t)LOCKLOGIN_BTN_R);
    dbg64_str(" pw=");
    dbg64_dec((uint64_t)LOCKLOGIN_PW_W);
    dbg64_str("x");
    dbg64_dec((uint64_t)LOCKLOGIN_PW_H);
    dbg64_nl();
    dbg64_line_end64();
    return fails;
}
