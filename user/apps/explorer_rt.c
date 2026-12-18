/* user/apps/explorer_rt.c —— ★ P3：explorer.c（kernel/explorer64.cpp 的逐字 ring-3 拷贝）的内核 API 兼容层
 *
 * 定位：explorer.c 一行都不改，它调的内核函数 / 用到的内核类型全部由本文件在 ring-3 重实现。
 *   本文件 + explorer_k64.h 合起来 = 「explorer 用到的那 98 个内核符号」的 ring-3 实现。
 *
 * ==================== 映射口径（每条都写清依据）====================
 *   画布        fb_* / font_* / gfx64_* / p2ui_* / icons64_*：内核用屏幕绝对坐标，ring-3 用
 *               wl_surface 的共享缓冲（surface 坐标）。换算：surface = 屏幕坐标 − (win.x, win.y)
 *               （窗口装饰框原点 = wl_surface_move 摆的位置；与 user/apps/recycle.c:27 同口径）。
 *               XRGB8888：**顶字节恒 0xFF**（wm 合成器把顶字节当 alpha，0x00 整块跳过）。
 *               裁剪 = fb_set_clip 记下的屏幕矩形 ∩ 当前窗口客户区（x+1,y+25,w-2,h-26）。
 *   字体        ABI 34 wl_text_raster（face2 等宽面 / em16 / 行高 20 / ASCII 8px、CJK 16px），
 *               8-bit 覆盖率逐像素 alpha 混合（`(fg*a + dst*(255-a))*257+257)>>16`，同 kernel/font.cpp）。
 *   gfx/p2ui   → user/lib/utk.c 的同语义实现（P2 工具箱 = kernel gfx64/startmenu64 的逐式重写）。
 *   dbg64_*    → 行缓冲 1024 B；dbg64_nl() 把整行**一次** write(1, buf, len) 原子发出（不会插行）。
 *   gui64_*    → 一个 wl surface = 一个 Window（shim 结构体）。表面 x/y 来自 wl_surface_move，
 *               回调（draw/on_key/on_click/...）由 explorer64_rt_loop() 的泵调用。
 *   事件        wl_display_dispatch → Wl64SeatEvent；控制类事件（CLOSE/RESIZE/VOLUME）surf 恒 0（只判 type）。
 *   fs64/drive/trash → ABI 50/51/52（dir64）、56（dir_page 续读）、55（vol / 盘符表 48B 记录）、
 *               54 op=6（to_recycle）、37（cfg_read）、82/83/84/87（rename/mkdir/rmdir/unlink）、
 *               Linux stat(4)/open(2)/lseek(8)/pread(17)/read/write（不碰任何内核新状态）。
 *   proc64      → pipe(22) + fork(57) + execve(59)：proc64_create64 里 fork 出一个阻塞在管道读端的
 *               子进程并返回**真实 pid**；proc64_start_elf64_argv64 把 path+argv 写进管道，子进程
 *               收到后 execve。这样 explorer 打出来的 `pid=<n>` 与内核 `[PROC64] execve … pid=<n>` 是同一个号。
 *
 * ==================== 如实边界（做不到 / 只能近似的，逐条写清绝不假装）====================
 *   1) icons64_draw_kind64：ring-3 没有 iconpack 位图解码（images64/PNG 在 ring-3 不存在），
 *      走 utk_icon 的**矢量回落几何**并返回 0（"画了"）。所以 explorer 会打 `[EXP] nav icons pack=3 fallback=0`
 *      —— 三个 chevron 是矢量几何画的，不是图标包位图（像素与内核图标包版本不同）。
 *   2) cfg64_set_explorer_show_system64：**no-op**。ABI 37 只读（cfg_read）；该开关的真源在内核
 *      config64（settings64 那侧写）。explorer 自身在 ring-3 不会调它（只有导出函数 explorer64_set_show_system64 调）。
 *   3) session64_app_ok64 / session64_app_name64：恒 false / nullptr（ring-3 拿不到内核会话应用表）
 *      -> explorer 的「选择应用打开」面板是空表（如实）。
 *   4) startmenu64_is_open64：恒 false（ring-3 看不到 wm 的开始菜单）——桌面拖拽落点判定因此不看开始菜单。
 *   5) app_term_open64：「文件」菜单第 0 项 = 打开终端：ring-3 没有终端 ELF -> 空操作。
 *   6) app64_launch64 / app64_run_any64：`.vap`（VAP64 平铺代码段）在 ring-3 **无法运行** -> 返回 -38
 *      （P1 裁定；explorer 会把负 rc 打成 4294967295 并提示）。ELF 走 fork+execve（成功返回 0）。
 *      其它文件头 -> -1。
 *   7) fat64_ow_begin64 / _write64 / _commit64：U 盘 FAT32 的「就地覆盖写」是内核 fat64 的能力，
 *      ring-3 没有通道 -> 恒失败（-1）。explorer 只在「U 盘上同名覆盖粘贴」这一条路径用它（会打 FAILED）。
 *   8) fs64_stat64 的 mtime：Linux stat(4) 不返回 mtime（kernel/syscall64.cpp:1515-1526 只填 mode/size/uid/gid）。
 *      这里改从**父目录的目录项**里取 mtime（ABI 56 记录 +8 u32 = Fs64Dirent64.mtime，与内核同源）；
 *      取不到（根目录 / 父目录读不了 / 项不在目录里）-> 0 = 未知。kind = 目录 ? DIR : 按名字后缀（vfs64_kind_by_name64）。
 *   9) fs64_list64：目录内容用 ABI 56 dir_page 一次枚举进本文件的静态缓存（≤512 条 / ≤24 KiB），
 *      再按 cursor 分页吐；ABI 56 不可用（-38）时退 ABI 50/51/52（每目录 ≤64 条的老截断语义）。
 *      目录条目超过 512 条的部分看不到（如实上限，explorer 自己也只有 64 条缓存）。
 *  10) trash64_put64 的 out_name：ABI 54 op=6 不回传撞名改后的条目名，这里填**原 basename**
 *      （explorer 拿到后并不使用它，只用 rc）。撞名时内核实际条目名带 (2) 后缀。
 *  11) trash64_empty64 只清**真实 /Recycle 条目**（虚拟桌面项在 ring-3 不可见，见 12）。
 *  12) fs64_current_vol64 / DriveInfo64.vol 的编号 = ABI 55 记录里的统一卷号（i8 @+6），
 *      drive64_info64 的 name/fs 字符串按内核 drive64.cpp:281-381 的同一套规则**从 fskind/skip 推**（ABI 记录里没有字符串）。
 *  13) gui64_hit_window64 只认**本进程**的窗口（wm 上别的 ring-3 窗口看不到；内核 Window 也不在其中）。
 *  14) gui64_screen_w/h/taskbar_h/dock_top64 = 内核常量（1280/800；TASKBAR_H=THEME64_DOCK_H+THEME64_DOCK_MARGIN=76；
 *      dock_top = 800-16-60 = 724），与 kernel/gui64.cpp:750-759 逐式一致。
 *  15) gui64_dirty 只把「当前窗口」标脏（整窗重画）；shm 按上限 ERT_SHM_BYTES（4 MiB）一次分配：
 *      wm 拖边/拖角 -> 35 号 wl_surface_resize -> 内核投 V64_WL_EV_RESIZE（surf 恒 0，x=新 w、y=新 h）；
 *      泵里逐窗 wl_surface_geom 读回新外框，改 win.w/h/client_w/client_h 并整窗重画（store st_action_resize
 *      同一口径）。explorer 自身不调 35 号。
 *      绘制走双缓冲：可见帧在 shm 偏移 0，后缓冲在偏移 2 MiB（同一块 4 MiB shm；不占额外私有页）；画完一次性拷进偏移 0 再 commit（wm 的 150 ms 周期修复读不到半帧）。窗口像素上限 = 2 MiB（≈1115×470）。
 *  16) utk 的圆角/阴影/弹层只受画布边界（y>=25 之上不落笔）裁剪，不按 fb_set_clip 的矩形二次裁剪；
 *      explorer 的 gfx64/p2ui 调用全在客户区内（坐标由 explorer 自己钳制）。
 *  17) dbg64_line_begin64/end64 是空操作：ring-3 单线程单循环 + dbg64_nl 一次 write，行内不会被打断。
 *  18) kind 判定只看**名字后缀**（vfs64_kind_by_name64：.vap/.elf/.txt/.md/.cfg/... + 目录）：ABI 56 的目录项
 *      记录里不带 kind，也不做内容嗅探（内核 vfs64 的 kind 是写盘时按内容判的）。无扩展名的文本文件这里判成 file。
 *  19) Fs64Dirent64 的 index/uid/gid 恒 0、mode 取默认（目录 0755 / 文件 0644）—— ABI 56 记录没有这些字段；
 *      fs64_stat64 的 uid/gid/mode 来自 Linux stat(4)（真实值）。
 */
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>

#include "wl.h"
#include "vimtu64.h"
#include "utk.h"
#include "explorer_k64.h"

/* ==================== 0) 画布 / 窗口状态 ==================== */
#define ERT_WIN_MAX 4
#define ERT_DECO    25          /* 合成器画的装饰带（0..24），与 recycle.c:62 同值 */
#define ERT_BORDER  1           /* 客户区左/右各让 1px 边框 -> client_x = x+1, client_w = w-2 */
#define ERT_RAST_H  24          /* 与 utk/内核字形缓冲高度同口径（em16 行高 20 + 余量） */
#define ERT_COV_W   512         /* ABI 34 单行覆盖率上限宽 */
#define ERT_IN_MAX  191         /* ABI 34 in[] 上限（< 192） */
#define ERT_SHM_BYTES (4u * 1024u * 1024u)   /* ★ P3：= WL64_MAX_PIXELS64*4 = SHM 单对象上限（4 MiB；与 store ST_CAP_BYTES 同值） */
#define ERT_BACK_OFF (ERT_SHM_BYTES / 2u)   /* ★ P3 双缓冲：后缓冲在 shm 内的偏移（2 MiB）；可见帧占 [0, 2 MiB) */

struct ErtWin {
    int used;
    int surf, shm;
    uint32_t* px;               /* 后缓冲（shm 偏移 ERT_BACK_OFF）：绘制目标（双缓冲，见 ert_copy_frame） */
    uint32_t* shm_px;           /* shm 偏移 0：合成器读的那份；只在 commit 前从 px 整块拷入 */
    int w, h;                   /* surface 尺寸（= 窗口外框尺寸） */
    int ox, oy;                 /* 外框屏幕原点（surface 坐标 0,0 的屏幕位置） */
    int dirty;
    uint32_t last_draw;
    Window win;
    int pend_x, pend_y;         /* ★ P3：建窗时的目标落点（wm 的一次性 place 迟到时按它挪回，见 ert_watch_place） */
    uint32_t watch_until;       /* ★ P3：摆位看护截止 tick（0 = 不看护；看到 wm 那次 place 并纠正后立刻清零） */
};
static struct ErtWin g_wins[ERT_WIN_MAX];
static int g_main_idx = -1;         /* explorer 主窗口（拖拽幽灵画它的 surface） */
static struct ErtWin* g_cur = 0;    /* 当前回调所属窗口（坐标换算 / fb_set_clip 的基准） */
static Window* g_cap = 0;           /* 鼠标捕获者 */

/* 裁剪矩形（屏幕坐标，半开区间；默认 = 当前窗口客户区） */
static int g_clip_x0, g_clip_y0, g_clip_x1, g_clip_y1;
/* 输入状态（最近一次 seat 事件） */
static int g_mouse_x = 0, g_mouse_y = 0;
static uint32_t g_mouse_buttons = 0;
static uint32_t g_mods = 0;
static uint32_t g_press_tick = 0;

/* ==================== 1) 小工具 ==================== */
static int ert_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static int ert_streq(const char* a, const char* b) {
    while (a && b && *a && *a == *b) { a++; b++; }
    return (a && b) ? (*a == *b) : 0;
}
static void ert_scpy(char* d, int cap, const char* s) {
    int i = 0;
    if (!d || cap <= 0) return;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void ert_scat(char* d, int cap, const char* s) {
    int n = ert_slen(d);
    if (!d || cap <= 0) return;
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    d[n] = 0;
}
static uint32_t ert_rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t ert_rd64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)p[i];
    return v;
}
static void ert_zero(void* p, int n) { uint8_t* b = (uint8_t*)p; for (int i = 0; i < n; i++) b[i] = 0; }
/* 取 path 的最后一段（不含 '/'）；返回该段起点（path 内） */
static const char* ert_basename(const char* path) {
    const char* base = path;
    for (const char* p = path; p && *p; p++) if (*p == '/') base = p + 1;
    return base;
}
/* 取 path 的父目录（"/a/b" -> "/a"、"/a" -> "/"、"/" -> ""）；返回写入长度 */
static int ert_parent_of(const char* path, char* out, int cap) {
    if (cap <= 0) return 0;
    out[0] = 0;
    int last = -1;
    for (int i = 0; path && path[i]; i++) if (path[i] == '/') last = i;
    if (last < 0) return 0;
    if (last == 0) { if (cap > 1) { out[0] = '/'; out[1] = 0; return 1; } return 0; }
    int n = last; if (n > cap - 1) n = cap - 1;
    for (int i = 0; i < n; i++) out[i] = path[i];
    out[n] = 0;
    return n;
}

static int ert_slot_of(Window* w) {
    if (!w) return -1;
    for (int i = 0; i < ERT_WIN_MAX; i++)
        if (g_wins[i].used && &g_wins[i].win == w) return i;
    return -1;
}
static int ert_first_used(void) {
    for (int i = 0; i < ERT_WIN_MAX; i++) if (g_wins[i].used) return i;
    return -1;
}
static int ert_index_of_surf(uint32_t surf) {
    if (surf == 0) return -1;
    for (int i = 0; i < ERT_WIN_MAX; i++)
        if (g_wins[i].used && (uint32_t)g_wins[i].surf == surf) return i;
    return -1;
}

/* ==================== 2) dbg64_*（串口打点：整行一次 write） ==================== */
#define ERT_DBG_MAX 1024        /* = V64_WRITE_MAX：一次 write 的上限 */
static char g_dbg[ERT_DBG_MAX];
static int  g_dbg_len = 0;

static void ert_dbg_putc(char c) {
    if (g_dbg_len < ERT_DBG_MAX - 1) g_dbg[g_dbg_len++] = c;   /* 超长截断（内核行都 < 300 B；绝不拆成两次写） */
}
void dbg64_str(const char* s) {
    if (!s) s = "(null)";
    for (int i = 0; s[i]; i++) ert_dbg_putc(s[i]);
}
void dbg64_dec(uint64_t v) {
    char tmp[24]; int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v > 0 && n < (int)sizeof(tmp)) { tmp[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    while (n > 0) ert_dbg_putc(tmp[--n]);
}
void dbg64_hex64(uint64_t v) {
    static const char* H = "0123456789ABCDEF";
    for (int i = 15; i >= 0; i--) ert_dbg_putc(H[(v >> (i * 4)) & 0xF]);
}
void dbg64_sdec64(int64_t v) {
    if (v < 0) { ert_dbg_putc('-'); dbg64_dec((uint64_t)(-v)); }
    else dbg64_dec((uint64_t)v);
}
void dbg64_nl(void) {
    ert_dbg_putc('\n');
    /* ★ 整行**一次**写出（内核侧 dbg64_line_begin/end 关中断的效果，在这里由「单次原子 write」达成） */
    (void)__v64_int80(V64_NR_WRITE, 1, (long)(uintptr_t)g_dbg, (long)g_dbg_len, 0);
    g_dbg_len = 0;
}
void dbg64_line_begin64(void) { /* ring-3：单线程 + 单次 write 原子发整行 -> 行锁是空操作（见文件头边界 17） */ }
void dbg64_line_end64(void) { }

/* ==================== 3) 时间 ==================== */
uint32_t ticks64(void) { return (uint32_t)vimtu64_ticks(); }
uint32_t ms_to_ticks64(uint32_t ms) { return (ms + TICK_MS_64 - 1u) / TICK_MS_64; }
uint32_t ticks_to_ms64(uint32_t t) { return t * TICK_MS_64; }

/* ==================== 4) 画布：fb_* ==================== */
static void ert_clip_reset(void) {
    if (!g_cur) { g_clip_x0 = g_clip_y0 = g_clip_x1 = g_clip_y1 = 0; return; }
    g_clip_x0 = g_cur->win.client_x;
    g_clip_y0 = g_cur->win.client_y;
    g_clip_x1 = g_cur->win.client_x + g_cur->win.client_w;
    g_clip_y1 = g_cur->win.client_y + g_cur->win.client_h;
}
void fb_set_clip(int x, int y, int w, int h) {
    if (!g_cur) return;
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    const int cx0 = g_cur->win.client_x, cy0 = g_cur->win.client_y;
    const int cx1 = cx0 + g_cur->win.client_w, cy1 = cy0 + g_cur->win.client_h;
    if (x0 < cx0) x0 = cx0;
    if (y0 < cy0) y0 = cy0;
    if (x1 > cx1) x1 = cx1;
    if (y1 > cy1) y1 = cy1;
    g_clip_x0 = x0; g_clip_y0 = y0; g_clip_x1 = x1; g_clip_y1 = y1;
}
void fb_fill_rect(int x, int y, int w, int h, uint32_t color) {
    if (!g_cur || !g_cur->px || w <= 0 || h <= 0) return;
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    if (x0 < g_clip_x0) x0 = g_clip_x0;
    if (y0 < g_clip_y0) y0 = g_clip_y0;
    if (x1 > g_clip_x1) x1 = g_clip_x1;
    if (y1 > g_clip_y1) y1 = g_clip_y1;
    if (x1 <= x0 || y1 <= y0) return;
    const int sw = g_cur->w, sh = g_cur->h;
    int sx0 = x0 - g_cur->ox, sx1 = x1 - g_cur->ox;
    int sy0 = y0 - g_cur->oy, sy1 = y1 - g_cur->oy;
    if (sx0 < 0) sx0 = 0;
    if (sy0 < ERT_DECO) sy0 = ERT_DECO;
    if (sx1 > sw) sx1 = sw;
    if (sy1 > sh) sy1 = sh;
    if (sx1 <= sx0 || sy1 <= sy0) return;
    const uint32_t v = 0xFF000000u | (color & 0x00FFFFFFu);    /* 顶字节恒 0xFF（wm 当 alpha） */
    for (int yy = sy0; yy < sy1; yy++) {
        uint32_t* row = g_cur->px + (long)yy * sw;
        for (int xx = sx0; xx < sx1; xx++) row[xx] = v;
    }
}
void fb_draw_rect(int x, int y, int w, int h, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    fb_fill_rect(x, y, w, 1, color);
    fb_fill_rect(x, y + h - 1, w, 1, color);
    fb_fill_rect(x, y, 1, h, color);
    fb_fill_rect(x + w - 1, y, 1, h, color);
}
void fb_putpixel(int x, int y, uint32_t color) {
    if (!g_cur || !g_cur->px) return;
    if (x < g_clip_x0 || y < g_clip_y0 || x >= g_clip_x1 || y >= g_clip_y1) return;
    const int sx = x - g_cur->ox, sy = y - g_cur->oy;
    if (sx < 0 || sy < ERT_DECO || sx >= g_cur->w || sy >= g_cur->h) return;
    g_cur->px[(long)sy * g_cur->w + sx] = 0xFF000000u | (color & 0x00FFFFFFu);
}

/* ==================== 5) 字体（ABI 34 wl_text_raster，8-bit 覆盖率 + alpha 混合） ==================== */
static uint8_t g_cov[ERT_COV_W * ERT_RAST_H];
static struct v64_text_req g_treq;
static int g_font_face = 2;

static int ert_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
static int ert_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > ERT_IN_MAX) k = ERT_IN_MAX;
    if (box > ERT_COV_W) box = ERT_COV_W;
    for (int i = 0; i < k; i++) g_treq.in[i] = s[i];
    g_treq.in_len = k;
    g_treq.stride = ERT_COV_W;
    g_treq.out_w = box;
    g_treq.out_h = ERT_RAST_H;
    g_treq.flags = 0;
    g_treq.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_treq);
    return (w > 0) ? w : 0;
}
/* kernel/font.cpp blend_px 的整式：((sr*a + dr*(255-a)) * 257 + 257) >> 16，顶字节写 0xFF */
static inline uint32_t ert_font_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int sr = (int)((fg >> 16) & 0xFF), sg = (int)((fg >> 8) & 0xFF), sb = (int)(fg & 0xFF);
    const int dr = (int)((dst >> 16) & 0xFF), dg = (int)((dst >> 8) & 0xFF), db = (int)(dst & 0xFF);
    const int r = ((sr * a + dr * ia) * 257 + 257) >> 16;
    const int g = ((sg * a + dg * ia) * 257 + 257) >> 16;
    const int b = ((sb * a + db * ia) * 257 + 257) >> 16;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
void font_select(int face) { g_font_face = face; }   /* 只记下（ABI 34 固定 face2 = 等宽面，与内核 UI 同一面） */
int font_text_width(const char* s) {
    (void)g_font_face;
    if (!s) return 0;
    const int n = ert_slen(s);
    int off = 0, total = 0;
    while (off < n) {
        int st = ert_u8_step(s, off);
        if (st < 1) st = 1;
        if (off + st > n) st = n - off;
        const int w = ert_raster_chunk(s + off, st, ERT_COV_W);
        if (w > 0) total += w;
        off += st;
    }
    return total;
}
void font_draw_text(int x, int y, const char* s, uint32_t fg) {
    if (!s || !g_cur || !g_cur->px) return;
    const int ox = g_cur->ox, oy = g_cur->oy, sw = g_cur->w, sh = g_cur->h;
    const int sx = x - ox, sy = y - oy;
    const int cx0 = g_clip_x0 - ox, cx1 = g_clip_x1 - ox;
    const int cy0 = g_clip_y0 - oy, cy1 = g_clip_y1 - oy;
    if (sy >= cy1 || sy + ERT_RAST_H <= cy0 || sy >= sh || sy + ERT_RAST_H <= ERT_DECO) return;
    const int n = ert_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n) {
        int k = 0;
        while (off + k < n && k < ERT_IN_MAX) {
            const int st = ert_u8_step(s, off + k);
            if (k + st > ERT_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = ert_raster_chunk(s + off, k, ERT_COV_W);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < ERT_RAST_H; ry++) {
            const int dy = sy + ry;
            if (dy < ERT_DECO || dy >= sh || dy < cy0 || dy >= cy1) continue;
            const unsigned char* rw = g_cov + ry * ERT_COV_W;
            uint32_t* dr = g_cur->px + (long)dy * sw;
            for (int rx = 0; rx < w; rx++) {
                const int dx = sx + total + rx;
                if (dx < 0 || dx >= sw || dx < cx0 || dx >= cx1) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = ert_font_blend(dr[dx], fg, a);
            }
        }
        total += w;
        off += k;
    }
}

/* ==================== 6) gfx64_* / p2ui_* / theme64 / icons64（→ utk，坐标换算成 surface 坐标） ==================== */
static void ert_utk_setup(void) {
    if (!g_cur || !g_cur->px) return;
    utk_canvas(g_cur->px, g_cur->w, g_cur->h, ERT_DECO);   /* y_min = 25：装饰带不落笔（utk.h:66） */
}
void gfx64_fill_round64(int x, int y, int w, int h, int r, uint32_t c, int a) {
    if (!g_cur) return;
    ert_utk_setup();
    utk_fill_round(x - g_cur->ox, y - g_cur->oy, w, h, r, c, a);
}
void gfx64_stroke_round64(int x, int y, int w, int h, int r, uint32_t c, int a) {
    if (!g_cur) return;
    ert_utk_setup();
    utk_stroke_round(x - g_cur->ox, y - g_cur->oy, w, h, r, c, a);
}
void gfx64_shadow64(int x, int y, int w, int h, int r, const Theme64Tokens* t) {
    if (!g_cur) return;
    ert_utk_setup();
    /* Theme64Tokens 与 struct UtkTokens 字段序/值逐一对齐（P2 已核）→ 直接强转 */
    utk_shadow(x - g_cur->ox, y - g_cur->oy, w, h, r, (const struct UtkTokens*)t);
}
void p2ui_popup64(int x, int y, int w, int h, int rt, int rb, const Theme64Tokens* t, uint32_t tint, int a) {
    if (!g_cur) return;
    ert_utk_setup();
    utk_popup(x - g_cur->ox, y - g_cur->oy, w, h, rt, rb, (const struct UtkTokens*)t, tint, a);
}
void p2ui_fill_circle64(int cx, int cy, int r, uint32_t c, int a) {
    if (!g_cur) return;
    ert_utk_setup();
    utk_fill_circle(cx - g_cur->ox, cy - g_cur->oy, r, c, a);
}
int p2ui_text_w64(const char* s) { return utk_text_w(s); }
int p2ui_line_h64(void) { return utk_line_h(); }
void p2ui_text64(int x, int y, const char* s, uint32_t c) {
    if (!g_cur) return;
    ert_utk_setup();
    (void)utk_text(x - g_cur->ox, y - g_cur->oy, s, c);
}
const Theme64Tokens* theme64_tokens64(void) { return (const Theme64Tokens*)utk_theme(); }
int icons64_draw_kind64(int kind, int x, int y, int size, uint32_t palette, int alpha) {
    /* ★ 如实边界 1：ring-3 没有 iconpack 位图解码 -> 走 utk_icon 的矢量回落几何；返回 0 = "画了"
       （explorer 据此打 pack=3 fallback=0：三个 chevron 是矢量几何，不是图标包位图）。 */
    if (!g_cur) return -1;
    ert_utk_setup();
    utk_icon(kind, x - g_cur->ox, y - g_cur->oy, size, palette, alpha);
    return 0;
}
const char* gui64_tr(const char* en, const char* zh) { return utk_tr(en, zh); }

/* ==================== 7) gui64_*：窗口 + 捕获 + 查询 ==================== */
static void ert_slot_destroy(int i) {
    struct ErtWin* s = &g_wins[i];
    if (!s->used) return;
    if (g_cap == &s->win) {
        g_cap = 0;
        dbg64_line_begin64();
        dbg64_str("[GUI] drag capture off why=owner-gone");
        dbg64_nl();
        dbg64_line_end64();
    }
    if (s->surf > 0) (void)wl_surface_destroy(s->surf);      /* 内核 close 路径已经销毁过 -> 这里拿到 ENOENT，无害 */
    if (g_main_idx == i) g_main_idx = -1;
    s->used = 0; s->surf = 0; s->shm = 0; s->px = 0; s->shm_px = 0; s->dirty = 0;
    if (g_cur == s) g_cur = 0;
}
Window* gui64_create_window(const char* title, int x, int y, int w, int h,
                            WindowDrawFn draw, WindowKeyFn on_key,
                            WindowClickFn on_click, int app_id) {
    int slot = -1;
    for (int i = 0; i < ERT_WIN_MAX; i++) if (!g_wins[i].used) { slot = i; break; }
    if (slot < 0) return nullptr;
    if (w <= 0 || h <= 0) return nullptr;

    (void)wl_seat_get();     /* 触发 seat 注册（与 recycle.c:764 同一条；返回值事件路由不靠它） */
    const int surf = wl_surface_create(w, h, V64_WL_FORMAT_XRGB8888);
    /* ★ P3：shm 一次按上限 4 MiB 分配（ERT_SHM_BYTES = WL64_MAX_PIXELS64*4）—— wm 拖边/拖角 resize 时
       内核的缓冲闸门是 w*h*4 <= 该 surface 的 shm 可用字节（kernel/wl64.cpp:1949-1961），缓冲小了会
       ENOSPC 长不大。与 user/store（ST_CAP_BYTES = 4 MiB）同一口径；开机尺寸仍是调用方给的 w×h。 */
    const int shm  = shm_create(ERT_SHM_BYTES);
    if (surf <= 0 || shm <= 0) {
        if (surf > 0) (void)wl_surface_destroy(surf);
        return nullptr;
    }
    void* va = 0;
    if (shm_map(shm, 0, ERT_SHM_BYTES, &va) != 0 || !va) {
        (void)wl_surface_destroy(surf);
        return nullptr;
    }
    uint32_t* shm_px = (uint32_t*)va;
    for (unsigned i = 0; i < ERT_SHM_BYTES / 4u; i++) shm_px[i] = 0xFF000000u;   /* 首帧前全黑不透明（0x00 顶字节会被合成器整块跳过） */
    /* ★ P3 双缓冲（同一块 4 MiB shm 内分段，**不额外占私有页**）：
         可见帧 = shm 偏移 0（wl_surface_attach 的 off=0，合成器读这份）
         后缓冲 = shm 偏移 ERT_BACK_OFF（2 MiB）—— 整帧先画这里，画完一次 copy 到偏移 0 再 commit。
       为什么不用 mmap 另开 4 MiB：每进程 fork 页预算 fork_max_pages=256（[PROC64] init …），explorer 还要
       fork+execve 拉起 hello.elf/notepad —— mmap 4 MiB（1024 私有页）直接把 fork 顶爆（第三十八批实测
       `[PROC64] fork FAILED reason=copy-or-limit why=3 pages=256 max=256`，阶段 8 红）。shm 页是共享对象页，
       不计入 fork 拷贝预算（本来就已分配）。代价：两段各 2 MiB -> 窗口像素上限 2 MiB（≈1115×470，
       ERT_SHM_BYTES/2；见 ert_refresh_geom 的夹取）；再大 wm 那边会拿到内核 35 号 -6 ENOSPC。 */
    uint32_t* px = (uint32_t*)((uint8_t*)va + ERT_BACK_OFF);

    (void)wl_surface_set_decor(surf, V64_WL_DECOR_WINDOW, title ? title : "");
    (void)wl_surface_set_app(surf, "mypc");
    (void)wl_surface_move(surf, x, y);
    (void)wl_surface_attach(surf, shm, 0);
    (void)wl_surface_damage(surf, 0, 0, w, h);
    (void)wl_surface_commit(surf);
    (void)wl_display_dispatch(0, 0, 0);

    /* 读回装饰框（与 recycle.c:781-786 同口径）：wm 真把它摆在哪，客户区原点就按哪算。
       ★ P3 竞态（第三十八批实测）：wm 对"新 surface"会做一次 place(center+cascade)（27 号）—— 如果那次
       move 落在本函数上面 `wl_surface_move(surf, x, y)` 之后，窗口就被它挪到级联位置（实测第二次打开落到
       (366,221)，阶段 9 的右边缘拖拽全落到窗体内 -> 无 [WM] resize begin）。wm 的 placed 只做一次，
       所以这里给 wm 一帧多的时间落地：连续两次读回都在 (x, y) 才算稳；被挪走就再 move 回来（最多 8 轮）。 */
    int fx = x, fy = y;
    int xy[4] = { 0, 0, 0, 0 };
    int stable = 0;
    for (int k = 0; k < 8; k++) {
        if (wl_surface_geom(surf, xy) == 0 && xy[2] > 0 && xy[3] > 0) {
            fx = xy[0]; fy = xy[1];
            if (xy[0] != x || xy[1] != y) {
                (void)wl_surface_move(surf, x, y);
                (void)wl_display_dispatch(0, 0, 0);
                stable = 0;
            } else if (++stable >= 2) {
                break;
            }
        }
        const uint32_t t0 = ticks64();
        while ((uint32_t)(ticks64() - t0) < 12u) { }   /* ~48 ms：等 wm 的 place 有机会落地 */
    }

    struct ErtWin* s = &g_wins[slot];
    ert_zero(s, (int)sizeof(*s));
    s->used = 1; s->surf = surf; s->shm = shm; s->px = px; s->shm_px = shm_px; s->w = w; s->h = h;
    s->ox = fx; s->oy = fy;
    s->dirty = 1;
    /* ★ P3（第三十八批 test8 实测 flake 修法）：上面的读回循环只等 ~48 ms（连续两次读到 (x,y) 就 break）；
       TCG 高负载下 wm 一帧 ~300 ms，place 落在那之后 -> 窗口留在级联位（(338,193)），按 (120,60) 算的绝对坐标
       点击全落空。所以把看护延伸进事件泵：建窗后 2 s（500 tick）内每轮 ert_watch_place() 读回一次、被挪走就
       move 回来；一旦真的看到 wm 那次 place 并纠正，watch_until 立刻清零（之后的位移是用户拖标题栏，不抢）。 */
    s->pend_x = x; s->pend_y = y;
    s->watch_until = ticks64() + 500u;
    Window* win = &s->win;
    win->x = fx; win->y = fy; win->w = w; win->h = h;
    win->client_x = fx + ERT_BORDER;
    win->client_y = fy + ERT_DECO;
    win->client_w = w - ERT_BORDER * 2;
    win->client_h = h - ERT_DECO - ERT_BORDER;
    win->min_w = 120; win->min_h = 80;
    ert_scpy(win->title, (int)sizeof(win->title), title ? title : "");
    win->visible = true;
    win->active = true;
    win->draw = draw;
    win->on_key = on_key;
    win->on_click = on_click;
    win->app_id = (uint8_t)app_id;
    if (g_main_idx < 0) g_main_idx = slot;    /* 第一个建的窗口 = explorer 主窗口 */
    return win;
}
void gui64_destroy_window(Window* w) {
    const int i = ert_slot_of(w);
    if (i < 0) return;
    WindowCloseFn f = g_wins[i].win.on_close;
    g_cur = &g_wins[i];
    if (f) f(&g_wins[i].win);                 /* 与 kernel/gui64.cpp:634 同口径：先回调，再由外壳销毁 */
    g_cur = 0;
    ert_slot_destroy(i);
}
void gui64_set_active(Window* w) {
    const int i = ert_slot_of(w);
    if (i < 0) return;
    for (int k = 0; k < ERT_WIN_MAX; k++) g_wins[k].win.active = (k == i) ? true : false;
}
void gui64_set_min_size(Window* w, int min_w, int min_h) {
    const int i = ert_slot_of(w);
    if (i < 0) return;
    g_wins[i].win.min_w = min_w;
    g_wins[i].win.min_h = min_h;
}
void gui64_set_click2(Window* w, WindowClick2Fn fn) {
    const int i = ert_slot_of(w);
    if (i >= 0) g_wins[i].win.on_click2 = fn;
}
void gui64_set_tick(Window* w, WindowTickFn fn) {
    const int i = ert_slot_of(w);
    if (i >= 0) g_wins[i].win.on_tick = fn;
}
void gui64_set_wheel(Window* w, WindowWheelFn fn) {
    const int i = ert_slot_of(w);
    if (i >= 0) g_wins[i].win.on_wheel = fn;
}
void gui64_invalidate_window(Window* w) {
    const int i = ert_slot_of(w);
    if (i >= 0) g_wins[i].dirty = 1;
}
void gui64_dirty(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
    if (g_cur) { g_cur->dirty = 1; return; }
    for (int i = 0; i < ERT_WIN_MAX; i++) if (g_wins[i].used) g_wins[i].dirty = 1;
}
bool gui64_window_alive(Window* w) { return ert_slot_of(w) >= 0 ? true : false; }
int gui64_screen_w(void) { return 1280; }
int gui64_screen_h(void) { return 800; }
int gui64_taskbar_h(void) { return 76; }                             /* = THEME64_DOCK_H(60) + THEME64_DOCK_MARGIN(16)，kernel/gui64.cpp:116/752 */
int gui64_dock_top64(void) {
    /* kernel/gui64.cpp:756-759：g_screen_h - DOCK_MARGIN(16) - DOCK_H(60) = 724 */
    const int top = gui64_screen_h() - 16 - 60;
    return (top > 0) ? top : 0;
}
int gui64_hit_window64(int x, int y) {
    /* 如实边界 13：只认本进程的窗口（别的 ring-3 窗口 / 内核 Window 在 ring-3 看不到） */
    for (int i = 0; i < ERT_WIN_MAX; i++) {
        if (!g_wins[i].used) continue;
        const Window* w = &g_wins[i].win;
        if (x >= w->x && y >= w->y && x < w->x + w->w && y < w->y + w->h) return 1;
    }
    return 0;
}
void gui64_capture_mouse64(Window* w, const char* why) {
    if (ert_slot_of(w) < 0) return;
    if (g_cap == w) return;                              /* 幂等（kernel/gui64.cpp:4016） */
    if (g_cap && g_cap != w) {
        dbg64_line_begin64();
        dbg64_str("[GUI] drag capture off why=takeover");
        dbg64_nl();
        dbg64_line_end64();
    }
    g_cap = w;
    dbg64_line_begin64();
    dbg64_str("[GUI] drag capture on win=");
    dbg64_dec((uint64_t)(ert_slot_of(w) < 0 ? 0 : ert_slot_of(w)));
    dbg64_str(" why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
}
void gui64_release_mouse64(const char* why) {
    if (!g_cap) return;
    g_cap = 0;
    dbg64_line_begin64();
    dbg64_str("[GUI] drag capture off why=");
    dbg64_str(why ? why : "-");
    dbg64_nl();
    dbg64_line_end64();
}
Window* gui64_mouse_capture64(void) { return g_cap; }
void app_term_open64(void) {
    /* 如实边界 5：「文件」菜单第 0 项（打开终端）。ring-3 没有终端 ELF（终端是内核窗口应用）-> 空操作。 */
}

/* ==================== 8) 输入（最近一次 seat 事件的状态） ==================== */
int mouse_get_x(void) { return g_mouse_x; }
int mouse_get_y(void) { return g_mouse_y; }
uint8_t mouse_get_buttons(void) { return (uint8_t)(g_mouse_buttons & 7u); }
uint32_t mouse_press_tick64(void) { return g_press_tick; }   /* 最近一次左键按下**包到达**时刻（tick） */
bool kbd_ctrl_pressed(void) { return (g_mods & V64_EV_MOD_CTRL) ? true : false; }
bool kbd_shift_pressed(void) { return (g_mods & V64_EV_MOD_SHIFT) ? true : false; }

/* ==================== 9) 盘符表（ABI 55）+ 统一卷号辅助 ==================== */
static uint8_t g_drv_rec[DRV64_MAX_ENTRIES][48];
static int g_drv_n = 0;
static int g_drv_scanned = 0;

static void ert_ensure_drives(void) { if (!g_drv_scanned) (void)drive64_scan64(); }

int drive64_scan64(void) {
    int n = 0;
    for (int i = 0; i < (int)DRV64_MAX_ENTRIES; i++) {
        uint8_t rec[48];
        for (int k = 0; k < 48; k++) rec[k] = 0xEE;
        const long rc = __v64_int80(55, 3, (long)i, (long)(uintptr_t)rec, 0);
        if (rc != 0) break;                       /* 越界 / 空槽：表是连续的（kernel/drive64.cpp:518） */
        for (int k = 0; k < 48; k++) g_drv_rec[n][k] = rec[k];
        n++;
    }
    g_drv_n = n;
    g_drv_scanned = 1;
    return n;
}
int drive64_info64(int i, DriveInfo64* out) {
    if (!out) return -1;
    ert_ensure_drives();
    if (i < 0 || i >= g_drv_n) return -1;
    uint8_t rec[48];
    if (__v64_int80(55, 3, (long)i, (long)(uintptr_t)rec, 0) != 0) return -1;   /* 每次现取：容量是实时值 */
    for (int k = 0; k < 48; k++) g_drv_rec[i][k] = rec[k];
    ert_zero(out, (int)sizeof(*out));
    const uint8_t fl = rec[3];
    out->present     = (fl & 1u) ? true : false;
    out->browsable   = (fl & 2u) ? true : false;
    out->system      = (fl & 4u) ? true : false;
    out->readonly    = (fl & 8u) ? true : false;
    out->total_known = (fl & 16u) ? true : false;
    out->free_known  = (fl & 32u) ? true : false;
    out->usb_rw      = (fl & 64u) ? 1u : 0u;
    out->letter      = (char)rec[0];
    out->fskind      = rec[1];
    out->skip        = rec[2];
    out->slot        = rec[4];
    out->fatvol      = rec[5];
    out->vol         = (int)(int8_t)rec[6];
    out->disk        = (int)ert_rd32(rec + 8);
    out->part        = (int)ert_rd32(rec + 12);
    out->start_lba   = ert_rd32(rec + 16);
    out->sectors     = ert_rd32(rec + 24);
    out->total_kb    = ert_rd64(rec + 32);
    out->free_kb     = ert_rd64(rec + 40);
    out->vol_version = 0;                       /* ABI 55 的 48B 记录里没有卷版本字段（explorer 不用它） */
    if (!out->present) return -1;
    /* ★ 如实边界 12：48B 记录里只有数值；name / fs 字符串按 kernel/drive64.cpp:281-381 的同一套规则补出 */
    switch (out->fskind) {
        case DRV64_FS_VIMTUFS2:
            ert_scpy(out->fs, (int)sizeof(out->fs), "VimtuFS2");
            ert_scpy(out->name, (int)sizeof(out->name), "本地磁盘");
            break;
        case DRV64_FS_FAT32:
            ert_scpy(out->fs, (int)sizeof(out->fs), "FAT32");
            ert_scpy(out->name, (int)sizeof(out->name),
                     (out->skip == DRV64_SKIP_ESP) ? "EFI 系统分区" : "FAT32 卷");
            break;
        case DRV64_FS_FAT12_16:
            ert_scpy(out->fs, (int)sizeof(out->fs), "FAT16");
            ert_scpy(out->name, (int)sizeof(out->name), "FAT 卷（FAT12/16：本批不浏览）");
            break;
        case DRV64_FS_ISO9660:
            ert_scpy(out->fs, (int)sizeof(out->fs), "ISO9660");
            ert_scpy(out->name, (int)sizeof(out->name), "光盘");
            break;
        case DRV64_FS_EXT4:
            ert_scpy(out->fs, (int)sizeof(out->fs), "ext4");
            ert_scpy(out->name, (int)sizeof(out->name), "ext4 卷（ring3 只读服务）");
            break;
        default:
            ert_scpy(out->fs, (int)sizeof(out->fs), "unknown");
            ert_scpy(out->name, (int)sizeof(out->name),
                     (out->skip == DRV64_SKIP_ESP) ? "EFI 系统分区" : "未识别分区");
            break;
    }
    return 0;
}
int drive64_by_letter64(char letter) {
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    ert_ensure_drives();
    for (int i = 0; i < g_drv_n; i++) {
        if (!(g_drv_rec[i][3] & 1u)) continue;
        if ((char)g_drv_rec[i][0] == letter && letter) return i;
    }
    return -1;
}
int drive64_activate_letter64(char letter) {
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    if (!letter) return -1;
    const long rc = __v64_int80(55, 1, (long)(unsigned char)letter, 0, 0);   /* ABI 55 op=1 switch */
    return (rc == 0) ? 0 : -1;
}
char drive64_current_letter64(void) {
    const long L = __v64_int80(55, 0, 0, 0, 0);                             /* ABI 55 op=0 current */
    return (L > 0) ? (char)L : 0;
}

/* 统一卷号（fs64 vol）相关 —— vol 的编号 = ABI 55 记录 i8 @+6（0..3 = VimtuFS2 槽，4.. = FAT） */
static int ert_rec_by_vol(int vol, uint8_t* out) {
    ert_ensure_drives();
    for (int i = 0; i < g_drv_n; i++) {
        if (!(g_drv_rec[i][3] & 1u)) continue;
        if ((int)(int8_t)g_drv_rec[i][6] == vol) {
            if (out) for (int k = 0; k < 48; k++) out[k] = g_drv_rec[i][k];
            return 1;
        }
    }
    return 0;
}
/* 临时切到 vol（vol<0 = 当前卷 / 已经是它 = 不动）；返回要恢复的盘符（0 = 不用恢复） */
static int ert_vol_enter(int vol) {
    if (vol < 0) return 0;
    ert_ensure_drives();
    if (fs64_current_vol64() == vol) return 0;
    const long cur_l = __v64_int80(55, 0, 0, 0, 0);
    char L = 0;
    for (int i = 0; i < g_drv_n; i++) {
        if (!(g_drv_rec[i][3] & 1u)) continue;
        if ((int)(int8_t)g_drv_rec[i][6] == vol && g_drv_rec[i][0]) { L = (char)g_drv_rec[i][0]; break; }
    }
    if (!L) return 0;                                  /* 找不到盘符：留在当前卷（如实：不假装换了） */
    if (__v64_int80(55, 1, (long)(unsigned char)L, 0, 0) != 0) return 0;
    return (cur_l > 0) ? (int)cur_l : 0;
}
static void ert_vol_leave(int prev_letter) {
    if (prev_letter > 0) (void)__v64_int80(55, 1, (long)prev_letter, 0, 0);
}

int fs64_current_vol64(void) {
    ert_ensure_drives();
    const long L = __v64_int80(55, 0, 0, 0, 0);
    if (L <= 0) return -1;
    for (int i = 0; i < g_drv_n; i++) {
        if (!(g_drv_rec[i][3] & 1u)) continue;
        if ((int)g_drv_rec[i][0] == (int)L) return (int)(int8_t)g_drv_rec[i][6];
    }
    return -1;
}
int fs64_is_readonly64(int vol) {
    ert_ensure_drives();
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (v < 0) return 1;
    uint8_t rec[48];
    if (!ert_rec_by_vol(v, rec)) return 1;             /* 无效卷 = 只读（宁可不写，kernel/fs64.cpp:308 同） */
    return (rec[3] & 8u) ? 1 : 0;
}
int fs64_free64(int vol, uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks) {
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    uint8_t rec[48];
    const int ok = (v >= 0) && ert_rec_by_vol(v, rec);
    const uint64_t tkb = ok ? ert_rd64(rec + 32) : 0, fkb = ok ? ert_rd64(rec + 40) : 0;
    const int tk = ok && (rec[3] & 16u), fk = ok && (rec[3] & 32u);
    if (total_blocks) *total_blocks = (uint32_t)(tk ? tkb * 2u : 0u);          /* KB -> 512B 块（×2） */
    if (free_blocks)  *free_blocks  = (uint32_t)((tk && fk) ? fkb * 2u : 0u);
    if (free_bytes)   *free_bytes   = (uint32_t)((tk && fk) ? fkb * 1024u : 0u);
    return (tk && fk) ? 0 : -1;
}

/* ==================== 10) 目录缓存 + fs64_* ==================== */
#define ERT_DIR_MAX  512
#define ERT_DIR_BUF  24576
static uint8_t g_dir_buf[ERT_DIR_BUF];   /* 原始 Dir64Ent64 记录（12B 头 + 名字 + NUL）拼接 */
static int g_dir_off[ERT_DIR_MAX];
static uint8_t g_dir_link[ERT_DIR_MAX]; /* ★ P3：该条是符号链接（1）还是普通文件（0）；见 ert_dir_mark_links */
static int g_dir_n = 0;
static int g_dir_used = 0;
static char g_dir_path[140];
static int g_dir_vol = -99;
static int g_dir_valid = 0;
static int g_dir_err = 0;

static int ert_rec_nl(const uint8_t* r) { return (int)r[0] | ((int)r[1] << 8); }
static int ert_rec_isdir(const uint8_t* r) { return (r[2] == 2) ? 1 : 0; }
static uint32_t ert_rec_size(const uint8_t* r) { return ert_rd32(r + 4); }
static uint32_t ert_rec_mtime(const uint8_t* r) { return ert_rd32(r + 8); }
static void ert_dir_invalidate(void) { g_dir_valid = 0; }   /* 任何改名的写操作之后都要失效目录缓存（否则同目录重列读到旧内容） */

static int ert_dir_append(const uint8_t* rec, int len) {
    if (g_dir_n >= ERT_DIR_MAX || g_dir_used + len > ERT_DIR_BUF) return 0;   /* 缓存上限：多出来的看不到（边界 9） */
    g_dir_off[g_dir_n++] = g_dir_used;
    for (int i = 0; i < len; i++) g_dir_buf[g_dir_used + i] = rec[i];
    g_dir_used += len;
    return 1;
}
/* ★ P3（第三十八批 reg38_viewer64 实测补回）：在目录缓存里给每条记录标「是不是指向目录的符号链接」。
   为什么要它：ABI 56 dir_page 的记录 +2 只有 FILE64(1)/DIR64(2)，**没有 VFS64_TYPE_LINK(3)**；而内核
   explorer 的 Fs64Dirent64.type 是 LINK，逐字拷贝的 exp_is_dir64() 靠它走 stat 跟随。丢了链接位，
   /Pictures（-> /usr/share/Pictures 之类的链接目录）就被打成 type=file，viewer64_test 阶段 ② 起红。
   判定：记录说是 file、但 Linux stat(4) **跟随链接之后**是目录（S_IFMT == S_IFDIR）的条目 —— 那就只能是
   指向目录的符号链接（普通文件的 stat 不会是目录）。
   ★ 为什么不用 Linux 89 readlink：ring-3 进程有 proc64 exe（lx64_have_proc64），kernel/syscall64.cpp 的
   lx64_readlink64 此时一律走 /proc/self/exe 分支、对**任何**路径都回 exe 路径长度 —— 实测把所有普通文件
   也标成 link（kaisi.png / blob.bin / notes.txt 的 kind 全变 text，explorer64_test 的 kind=elf 也会红）。
   本函数在 ert_dir_load() 里调 —— 那时卷上下文已经切好（见 ert_dir_ensure 的 ert_vol_enter/leave）。
   代价：每目录加载期对每个非目录条目多 1 次 syscall（目录缓存命中时不重复）。 */
static void ert_dir_mark_links(const char* path) {
    char full[160];
    const int pl = ert_slen(path);
    for (int i = 0; i < g_dir_n; i++) {
        g_dir_link[i] = 0;
        const uint8_t* r = g_dir_buf + g_dir_off[i];
        if (ert_rec_isdir(r)) continue;
        const int nl = ert_rec_nl(r);
        if (nl <= 0) continue;
        int p = 0;
        for (int k = 0; k < pl && p < (int)sizeof(full) - 40; k++) full[p++] = path[k];
        if (p == 0 || full[p - 1] != '/') { if (p + 1 < (int)sizeof(full) - 40) full[p++] = '/'; }
        for (int k = 0; k < nl && p < (int)sizeof(full) - 2; k++) full[p++] = (char)r[12 + k];
        full[p] = 0;
        uint8_t st[144];
        const long rc = __v64_syscall(4 /*stat，跟随链接*/, (long)(uintptr_t)full, (long)(uintptr_t)st, 0, 0, 0);
        if (rc != 0) continue;
        const uint32_t mode = ert_rd32(st + 24);
        if ((mode & VFS64_S_IFMT) == VFS64_S_IFDIR) g_dir_link[i] = 1;
    }
}
/* 把 path（目标卷 vol，<0 = 当前卷）整个枚举进缓存。调用方已切好卷（或 vol<0）。 */
static void ert_dir_load(const char* path, int v) {
    g_dir_n = 0; g_dir_used = 0; g_dir_valid = 0; g_dir_err = 0;
    ert_scpy(g_dir_path, (int)sizeof(g_dir_path), path);
    g_dir_vol = v;
    static uint8_t page[1024];
    uint32_t cur = 0;
    int use56 = 1;
    for (int guard = 0; guard < 128 && use56; guard++) {
        const long rc = __v64_int80(56, (long)(uintptr_t)g_dir_path, (long)(uintptr_t)page,
                                    (long)sizeof(page), (long)cur);
        if (rc == -38) { use56 = 0; break; }            /* 通道撤掉 -> 退 ABI 50/51/52 */
        if (rc == 0) break;                             /* EOF */
        if (rc < 0) { g_dir_err = (int)rc; break; }
        const int got = (int)ert_rd32(page + 4);
        const uint32_t next = ert_rd32(page + 8);
        int o = 16;                                     /* 16 B 页头（total/got/next/bytes） */
        for (int i = 0; i < got; i++) {
            if (o + 12 > (int)rc) break;
            const int nl = ert_rec_nl(page + o);
            const int rec = 12 + nl + 1;
            if (o + rec > (int)rc) break;
            (void)ert_dir_append(page + o, rec);
            o += rec;
        }
        if (got <= 0 || next == cur) break;
        cur = next;
    }
    if (!use56) {
        /* 回退：ABI 50 dir_open / 51 dir_read / 52 dir_close（每目录 ≤64 条的旧截断语义，与 recycle.c:356-384 同） */
        const long fd = __v64_int80(50, (long)(uintptr_t)g_dir_path, 0, 0, 0);
        if (fd < 0) {
            g_dir_err = (int)fd;
        } else {
            static uint8_t db[1100];
            for (int guard = 0; guard < 96; guard++) {
                const long n = __v64_int80(51, fd, (long)(uintptr_t)db, (long)sizeof(db), 0);
                if (n <= 0) break;
                int o = 0;
                while (o + 12 <= (int)n) {
                    const int nl = ert_rec_nl(db + o);
                    const int rec = 12 + nl + 1;
                    if (o + rec > (int)n) break;
                    (void)ert_dir_append(db + o, rec);
                    o += rec;
                }
            }
            (void)__v64_int80(52, fd, 0, 0, 0);
        }
    }
    ert_dir_mark_links(path);
    g_dir_valid = 1;
}
/* 保证缓存里是 path（vol）的目录；返回 0 = 可读（哪怕空目录），-1 = 打不开 */
static int ert_dir_ensure(const char* path, int vol) {
    if (!path || !path[0]) return -1;
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (g_dir_valid && g_dir_vol == v && ert_streq(g_dir_path, path)) return (g_dir_err == 0) ? 0 : -1;
    const int prev = ert_vol_enter(vol);
    ert_dir_load(path, v);
    ert_vol_leave(prev);
    return (g_dir_err == 0) ? 0 : -1;
}
int fs64_list64(int vol, const char* path, Fs64Dirent64* out, int max, uint32_t* cursor) {
    if (!out || max <= 0 || !cursor || !path || !path[0]) return -1;
    if (ert_dir_ensure(path, vol) != 0) return -1;
    int k = 0;
    uint32_t cur = *cursor;
    while (k < max && cur < (uint32_t)g_dir_n) {
        const uint8_t* r = g_dir_buf + g_dir_off[cur];
        const int nl = ert_rec_nl(r);
        Fs64Dirent64* d = &out[k];
        ert_zero(d, (int)sizeof(*d));
        const int isdir = ert_rec_isdir(r);
        int cp = nl;
        if (cp > (int)sizeof(d->name) - 1) cp = (int)sizeof(d->name) - 1;
        for (int i = 0; i < cp; i++) d->name[i] = (char)r[12 + i];
        d->name[cp] = 0;
        d->index = 0;                                   /* ABI 记录里没有 inode 号（如实 0） */
        if (isdir) {
            d->type = VFS64_TYPE_DIR;
            d->size = 0u;
            d->kind = VFS64_KIND_DIR;
            d->mode = VFS64_S_IFDIR | 0755u;
        } else if (g_dir_link[cur]) {
            /* ★ P3（第三十八批 reg38_viewer64 实测补回）：符号链接——内核 dirent 里 type 是 VFS64_TYPE_LINK（3），
               但 ABI 56 记录 +2 只带 FILE64(1)/DIR64(2)（kernel/syscall64.cpp:3693 把非目录一律写 FILE64），
               这里按目录缓存里 readlink 判出的链接位把它还原成 VFS64_TYPE_LINK：逐字拷贝的 exp_is_dir64 见到
               LINK 会 stat 跟随（linux stat(4) 跟随后是 S_IFDIR -> type=DIR），所以 /bin、/Pictures、/apps 这些
               链接目录才像内核 explorer 那样打 `[UI] explorer item … type=dir`（reg37 内核版真值；viewer64_test /
               ctrl_o_text_ev / explorer_text_ring3_ev / ow_panel_list_ev 都认这一行）。kind 取卷里链接 inode
               的 kind（make_shellvol.symlink 与 inject_explorer_v3 都写 VFS64_KIND_TEXT -> 打点 kind=text）。 */
            d->type = VFS64_TYPE_LINK;
            d->size = ert_rec_size(r);
            d->kind = VFS64_KIND_TEXT;
            d->mode = VFS64_S_IFLNK | 0777u;
        } else {
            d->type = VFS64_TYPE_FILE;
            d->size = ert_rec_size(r);
            d->kind = vfs64_kind_by_name64(VFS64_TYPE_FILE, d->name, (uint32_t)cp);
            d->mode = VFS64_S_IFREG | 0644u;
        }
        d->mtime = ert_rec_mtime(r);                    /* 与内核同一来源（fs64_stat64 的打包时间） */
        d->attr = 0;
        d->uid = 0; d->gid = 0;
        cur++; k++;
    }
    *cursor = cur;
    return k;
}
/* stat 的 mtime：从父目录的目录项里取（Linux stat(4) 不给 mtime；目录项记录 +8 就是 Fs64Dirent64.mtime） */
static uint32_t ert_mtime_from_parent(int vol, const char* path) {
    const char* base = ert_basename(path);
    const int bl = ert_slen(base);
    if (bl <= 0) return 0;                              /* 根目录（或路径以 '/' 结尾）：没有父目录项 */
    char parent[140];
    if (ert_parent_of(path, parent, (int)sizeof(parent)) <= 0) return 0;
    if (ert_dir_ensure(parent, vol) != 0) return 0;
    for (int i = 0; i < g_dir_n; i++) {
        const uint8_t* r = g_dir_buf + g_dir_off[i];
        if (ert_rec_nl(r) != bl) continue;
        int ok = 1;
        for (int k = 0; k < bl; k++) if ((char)r[12 + k] != base[k]) { ok = 0; break; }
        if (ok) return ert_rec_mtime(r);
    }
    return 0;
}
int fs64_stat64(int vol, const char* path, Fs64Stat64* out) {
    if (!out || !path || !path[0]) return -1;
    const int prev = ert_vol_enter(vol);
    uint8_t st[144];
    const long rc = __v64_syscall(4 /*stat*/, (long)(uintptr_t)path, (long)(uintptr_t)st, 0, 0, 0);
    if (rc != 0) { ert_vol_leave(prev); return (rc == -13) ? -13 : -1; }
    const uint32_t mode = ert_rd32(st + 24);
    const uint64_t size = ert_rd64(st + 48);
    ert_zero(out, (int)sizeof(*out));
    const int isdir = ((mode & VFS64_S_IFMT) == VFS64_S_IFDIR) ? 1 : 0;
    /* ★ P3：stat 走 Linux stat(4)（内核 lx64_stat_path64 用 fs64_stat64 -> 会跟随符号链接，跟随后拿目标 mode）；
       仍保留 S_IFLNK 分支：万一 mode 原样是链接（S_IFLNK|0777），按内核 dirent 的类型语义报 VFS64_TYPE_LINK
       （逐字拷贝的 exp_is_dir64 见 LINK 会再 stat 跟随），不要把链接误报成普通文件。 */
    const int islnk = ((mode & VFS64_S_IFMT) == VFS64_S_IFLNK) ? 1 : 0;
    out->type = islnk ? VFS64_TYPE_LINK : (isdir ? VFS64_TYPE_DIR : VFS64_TYPE_FILE);
    out->size = (isdir || islnk) ? 0u : (uint32_t)(size > 0xFFFFFFFFull ? 0xFFFFFFFFull : size);
    out->attr = 0;
    out->uid = ert_rd32(st + 28);
    out->gid = ert_rd32(st + 32);
    out->mode = mode ? mode : (isdir ? (VFS64_S_IFDIR | 0755u) : (VFS64_S_IFREG | 0644u));
    const char* base = ert_basename(path);
    out->kind = isdir ? VFS64_KIND_DIR
                      : (islnk ? VFS64_KIND_TEXT
                               : vfs64_kind_by_name64(VFS64_TYPE_FILE, base, (uint32_t)ert_slen(base)));
    out->mtime = ert_mtime_from_parent(vol, path);      /* 取不到 = 0（未知；fmt_mtime64(0) 打印空串） */
    ert_vol_leave(prev);
    return 0;
}
int fs64_read64(int vol, const char* path, void* buf, int max) {
    if (!buf || max <= 0) return -1;
    const int prev = ert_vol_enter(vol);
    const int fd = open(path, O_RDONLY);
    if (fd < 0) { ert_vol_leave(prev); return -1; }
    int got = 0;
    while (got < max) {
        int want = max - got;
        if (want > 4096) want = 4096;
        const long r = read(fd, (char*)buf + got, (unsigned)want);
        if (r < 0) { (void)close(fd); ert_vol_leave(prev); return (got > 0) ? got : -1; }
        if (r == 0) break;
        got += (int)r;
    }
    (void)close(fd);
    ert_vol_leave(prev);
    return got;
}
int fs64_read_range64(int vol, const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got) {
    if (!out_got) return -1;
    *out_got = 0;
    if (!buf && len) return -1;
    const int prev = ert_vol_enter(vol);
    const int fd = open(path, O_RDONLY);
    if (fd < 0) { ert_vol_leave(prev); return -1; }
    uint32_t done = 0;
    int rc = 0;
    while (done < len) {
        uint32_t want = len - done;
        if (want > 4096) want = 4096;                    /* pread(17) 单次上限 LX64_READ_MAX = 4096 */
        const long r = __v64_syscall(17 /*pread*/, (long)fd, (long)(uintptr_t)((char*)buf + done),
                                     (long)want, (long)(off + done), 0);
        if (r < 0) { if (done == 0) rc = -1; break; }
        if (r == 0) break;                               /* EOF：短读（正常） */
        done += (uint32_t)r;
    }
    (void)close(fd);
    ert_vol_leave(prev);
    *out_got = done;
    return rc;
}
int fs64_write_at64(int vol, const char* path, uint32_t off, const void* buf, uint32_t len) {
    if (!buf && len) return -1;
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const int fd = open(path, O_WRONLY);                 /* 不 O_CREAT / 不 O_TRUNC：保留原有字节（kernel/fs64.cpp:735） */
    if (fd < 0) { ert_vol_leave(prev); return -1; }
    const long sk = __v64_syscall(8 /*lseek*/, (long)fd, (long)off, 0, 0, 0);
    if (sk < 0) { (void)close(fd); ert_vol_leave(prev); return -1; }
    uint32_t done = 0;
    int rc = 0;
    while (done < len) {
        uint32_t want = len - done;
        if (want > 4096) want = 4096;                    /* write(1) 单次上限 LX64_WRITE_MAX = 4096（包装自己再切 1024） */
        const long w = write(fd, (const char*)buf + done, (unsigned)want);
        if (w <= 0) { rc = -1; break; }
        done += (uint32_t)w;
    }
    (void)close(fd);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    return rc;
}
int fs64_create64(int vol, const char* path) {
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const int fd = open(path, O_WRONLY | O_CREAT, 0644);   /* 存在则幂等成功、内容不动（vfs64_create64 同口径） */
    if (fd >= 0) (void)close(fd);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    return (fd >= 0) ? 0 : -1;
}
int fs64_mkdir64(int vol, const char* path) {
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const long rc = __v64_syscall(83 /*mkdir*/, (long)(uintptr_t)path, 0, 0, 0, 0);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    return (rc == 0) ? 0 : -1;
}
int fs64_unlink64(int vol, const char* path) {
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const long rc = __v64_syscall(87 /*unlink*/, (long)(uintptr_t)path, 0, 0, 0, 0);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    return (rc == 0) ? 0 : -1;
}
int fs64_rmdir64(int vol, const char* path) {
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const long rc = __v64_syscall(84 /*rmdir*/, (long)(uintptr_t)path, 0, 0, 0, 0);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    return (rc == 0) ? 0 : -1;
}
int fs64_rename64(int vol, const char* old_path, const char* new_name) {
    if (!old_path || !old_path[0] || !new_name || !new_name[0]) return -1;
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    char np[140];
    if (ert_parent_of(old_path, np, (int)sizeof(np)) <= 0) return -1;
    if (np[0] != 0 && np[ert_slen(np) - 1] != '/') ert_scat(np, (int)sizeof(np), "/");
    ert_scat(np, (int)sizeof(np), new_name);
    const int prev = ert_vol_enter(vol);
    const long rc = __v64_syscall(82 /*rename*/, (long)(uintptr_t)old_path, (long)(uintptr_t)np, 0, 0, 0);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    if (rc == 0) return 0;
    return (rc == -30) ? -FS64_EROFS : -1;
}
int fs64_rename_to64(int vol, const char* old_path, const char* new_path) {
    if (!old_path || !new_path) return -1;
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    const int prev = ert_vol_enter(vol);
    const long rc = __v64_syscall(82 /*rename*/, (long)(uintptr_t)old_path, (long)(uintptr_t)new_path, 0, 0, 0);
    ert_vol_leave(prev);
    ert_dir_invalidate();
    if (rc == 0) return 0;
    return (rc == -30) ? -FS64_EROFS : -1;
}

/* ==================== 11) trash64_*（/Recycle + .meta，照 user/apps/recycle.c 的 syscall 用法） ==================== */
static int ert_meta_read(int vol, const char* name, char* out, int cap) {
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    char p[200];
    ert_scpy(p, (int)sizeof(p), TRASH64_META_DIR "/");
    ert_scat(p, (int)sizeof(p), name);
    ert_scat(p, (int)sizeof(p), TRASH64_META_EXT);
    const int prev = ert_vol_enter(vol);
    const int fd = open(p, O_RDONLY);
    if (fd < 0) { ert_vol_leave(prev); return 0; }
    static char meta[256];
    int n = 0;
    for (int i = 0; i < 4 && n < (int)sizeof(meta) - 1; i++) {
        const long r = read(fd, meta + n, (unsigned)(sizeof(meta) - 1 - (unsigned)n));
        if (r <= 0) break;
        n += (int)r;
    }
    (void)close(fd);
    ert_vol_leave(prev);
    meta[n] = 0;
    if (n < 6) return 0;
    if (meta[0] != 'o' || meta[1] != 'r' || meta[2] != 'i' || meta[3] != 'g' || meta[4] != '=') return 0;
    int k = 0;
    for (int i = 5; i < n && meta[i] != '\n' && meta[i] != '\r' && k < cap - 1; i++) out[k++] = meta[i];
    out[k] = 0;
    return (k > 0) ? 1 : 0;
}
static void ert_meta_path(char* out, int cap, const char* name) {
    ert_scpy(out, cap, TRASH64_META_DIR "/");
    ert_scat(out, cap, name);
    ert_scat(out, cap, TRASH64_META_EXT);
}
int trash64_orig_of64(int vol, const char* name, char* out, int cap) {
    if (!name || !name[0] || !out || cap <= 0) return -1;
    return ert_meta_read(vol, name, out, cap) ? 0 : -1;
}
int trash64_init64(int vol) {
    const int prev = ert_vol_enter(vol);
    Fs64Stat64 st;
    if (fs64_stat64(-1, TRASH64_DIR, &st) != 0 || st.type != VFS64_TYPE_DIR)
        (void)__v64_syscall(83 /*mkdir*/, (long)(uintptr_t)TRASH64_DIR, 0, 0, 0, 0);
    if (fs64_stat64(-1, TRASH64_META_DIR, &st) != 0 || st.type != VFS64_TYPE_DIR)
        (void)__v64_syscall(83 /*mkdir*/, (long)(uintptr_t)TRASH64_META_DIR, 0, 0, 0, 0);
    const int ok = (fs64_stat64(-1, TRASH64_DIR, &st) == 0 && st.type == VFS64_TYPE_DIR &&
                    fs64_stat64(-1, TRASH64_META_DIR, &st) == 0 && st.type == VFS64_TYPE_DIR);
    ert_vol_leave(prev);
    return ok ? 0 : -1;
}
int trash64_put64(int vol, const char* path, char* out_name, int cap) {
    if (out_name && cap > 0) out_name[0] = 0;
    if (!path || !path[0]) return -1;
    const int v = (vol < 0) ? fs64_current_vol64() : vol;
    if (fs64_is_readonly64(v)) return -FS64_EROFS;
    /* ABI 54 op=6 to_recycle(letter, path)：内核做同卷 rename + 写 /Recycle/.meta/<n>.txt 的 orig= 行 */
    ert_ensure_drives();
    char letter = 0;
    for (int i = 0; i < g_drv_n; i++) {
        if (!(g_drv_rec[i][3] & 1u)) continue;
        if ((int)(int8_t)g_drv_rec[i][6] == v && g_drv_rec[i][0]) { letter = (char)g_drv_rec[i][0]; break; }
    }
    const long rc = __v64_int80(54, 6, (long)(unsigned char)letter, (long)(uintptr_t)path, 0);
    ert_dir_invalidate();
    if (rc != 0) return (rc < 0) ? (int)rc : -1;
    /* ★ 边界 10：op=6 不回传撞名改后的条目名 -> 填原 basename（explorer 只消费 rc，不用 out_name） */
    if (out_name && cap > 0) ert_scpy(out_name, cap, ert_basename(path));
    return 0;
}
int trash64_restore64(int vol, const char* name, const char** why) {
    if (why) *why = "";
    if (!name || !name[0]) { if (why) *why = "badname"; return -1; }
    char src[200], orig[140];
    ert_scpy(src, (int)sizeof(src), TRASH64_DIR "/");
    ert_scat(src, (int)sizeof(src), name);
    const int prev = ert_vol_enter(vol);
    if (!ert_meta_read(-1, name, orig, (int)sizeof(orig))) {
        ert_vol_leave(prev); if (why) *why = "nometa"; return -1;
    }
    Fs64Stat64 st;
    if (fs64_stat64(-1, src, &st) != 0) { ert_vol_leave(prev); if (why) *why = "gone"; return -1; }
    char parent[140];
    if (ert_parent_of(orig, parent, (int)sizeof(parent)) <= 0) {
        ert_vol_leave(prev); if (why) *why = "nometa"; return -1;
    }
    if (orig[0] != '/') { ert_vol_leave(prev); if (why) *why = "nometa"; return -1; }
    if (fs64_stat64(-1, parent, &st) != 0 || st.type != VFS64_TYPE_DIR) {
        ert_vol_leave(prev); if (why) *why = "noparent"; return -1;
    }
    if (fs64_stat64(-1, orig, &st) == 0) {             /* 目标已存在：绝不覆盖（trash64 同口径） */
        ert_vol_leave(prev); if (why) *why = "exists"; return -1;
    }
    const long rr = __v64_syscall(82 /*rename*/, (long)(uintptr_t)src, (long)(uintptr_t)orig, 0, 0, 0);
    if (rr != 0) { ert_vol_leave(prev); if (why) *why = "rename"; return -1; }
    char mp[200];
    ert_meta_path(mp, (int)sizeof(mp), name);
    (void)__v64_syscall(87 /*unlink*/, (long)(uintptr_t)mp, 0, 0, 0, 0);
    ert_dir_invalidate();
    ert_vol_leave(prev);
    return 0;
}
/* 有界递归永久删除（与 kernel/trash64.cpp 的 tr_rm_tree64 同界：节点 ≤96、深度 ≤4、单目录孩子 ≤16） */
#define ERT_RM_KIDS 16
struct ert_rm { int nodes, files, dirs; const char* why; };
static int ert_purge_item(const char* path, int is_dir, int depth, struct ert_rm* c) {
    static char kids[TRASH64_MAX_DEPTH + 1][ERT_RM_KIDS][FS64_NAME_MAX];
    static uint8_t kdir[TRASH64_MAX_DEPTH + 1][ERT_RM_KIDS];
    if (c->nodes >= TRASH64_MAX_NODES) { c->why = "budget"; return -1; }
    if (depth > TRASH64_MAX_DEPTH) { c->why = "budget"; return -1; }
    if (!is_dir) {
        c->nodes++;
        if (__v64_syscall(87 /*unlink*/, (long)(uintptr_t)path, 0, 0, 0, 0) != 0) { c->why = "io"; return -1; }
        ert_dir_invalidate();
        c->files++;
        return 0;
    }
    const int lvl = (depth <= TRASH64_MAX_DEPTH) ? depth : TRASH64_MAX_DEPTH;
    int nk = 0;
    const long fd = __v64_int80(50 /*dir_open*/, (long)(uintptr_t)path, 0, 0, 0);
    if (fd < 0) { c->why = "io"; return -1; }
    static uint8_t db[1100];
    for (int guard = 0; guard < 96; guard++) {
        const long n = __v64_int80(51 /*dir_read*/, fd, (long)(uintptr_t)db, (long)sizeof(db), 0);
        if (n <= 0) break;
        int o = 0;
        while (o + 12 <= (int)n) {
            const int nl = ert_rec_nl(db + o);
            const int rec = 12 + nl + 1;
            if (o + rec > (int)n) break;
            if (nk >= ERT_RM_KIDS) {
                (void)__v64_int80(52, fd, 0, 0, 0);
                c->why = "budget"; return -1;
            }
            int k = 0;
            for (; k < nl && k < FS64_NAME_MAX - 1 && db[o + 12 + k]; k++) kids[lvl][nk][k] = (char)db[o + 12 + k];
            kids[lvl][nk][k] = 0;
            kdir[lvl][nk] = (uint8_t)ert_rec_isdir(db + o);
            nk++;
            o += rec;
        }
    }
    (void)__v64_int80(52 /*dir_close*/, fd, 0, 0, 0);
    for (int i = 0; i < nk; i++) {
        char cp[200];
        ert_scpy(cp, (int)sizeof(cp), path);
        ert_scat(cp, (int)sizeof(cp), "/");
        ert_scat(cp, (int)sizeof(cp), kids[lvl][i]);
        if (ert_purge_item(cp, (int)kdir[lvl][i], depth + 1, c) != 0) return -1;
    }
    c->nodes++;
    if (__v64_syscall(84 /*rmdir*/, (long)(uintptr_t)path, 0, 0, 0, 0) != 0) { c->why = "io"; return -1; }
    ert_dir_invalidate();
    c->dirs++;
    return 0;
}
int trash64_purge64(int vol, const char* name, int* files, int* dirs, const char** why) {
    if (files) *files = 0;
    if (dirs) *dirs = 0;
    if (why) *why = "";
    if (!name || !name[0]) { if (why) *why = "badname"; return -1; }
    char path[200];
    ert_scpy(path, (int)sizeof(path), TRASH64_DIR "/");
    ert_scat(path, (int)sizeof(path), name);
    const int prev = ert_vol_enter(vol);
    Fs64Stat64 st;
    if (fs64_stat64(-1, path, &st) != 0) { ert_vol_leave(prev); if (why) *why = "gone"; return -1; }
    struct ert_rm c;
    c.nodes = 0; c.files = 0; c.dirs = 0; c.why = "";
    const int rc = ert_purge_item(path, st.type == VFS64_TYPE_DIR ? 1 : 0, 0, &c);
    if (files) *files = c.files;
    if (dirs) *dirs = c.dirs;
    if (rc != 0) {
        ert_vol_leave(prev);
        if (why) *why = c.why[0] ? c.why : "io";
        return -1;
    }
    char mp[200];
    ert_meta_path(mp, (int)sizeof(mp), name);
    (void)__v64_syscall(87 /*unlink*/, (long)(uintptr_t)mp, 0, 0, 0, 0);
    ert_vol_leave(prev);
    return 0;
}
int trash64_empty64(int vol, int* fail_out) {
    if (fail_out) *fail_out = 0;
    int n = 0, fail = 0;
    const int prev = ert_vol_enter(vol);
    for (int round = 0; round < 8; round++) {
        g_dir_valid = 0;                                /* 每轮重列（purge 走 ABI 50/51，不碰本文件的目录缓存） */
        if (ert_dir_ensure(TRASH64_DIR, -1) != 0) break;
        const int total = g_dir_n;
        if (total <= 0) break;
        int prog = 0;
        for (int i = 0; i < total; i++) {
            const uint8_t* r = g_dir_buf + g_dir_off[i];
            const int nl = ert_rec_nl(r);
            char nm[FS64_NAME_MAX];
            int cp = nl; if (cp > (int)sizeof(nm) - 1) cp = (int)sizeof(nm) - 1;
            for (int k = 0; k < cp; k++) nm[k] = (char)r[12 + k];
            nm[cp] = 0;
            if (nl == 5 && ert_streq(nm, TRASH64_RO_NAME)) continue;      /* 跳过 .meta */
            char path[200];
            ert_scpy(path, (int)sizeof(path), TRASH64_DIR "/");
            ert_scat(path, (int)sizeof(path), nm);
            struct ert_rm c;
            c.nodes = 0; c.files = 0; c.dirs = 0; c.why = "";
            if (ert_purge_item(path, ert_rec_isdir(r), 0, &c) == 0) {
                char mp[200];
                ert_meta_path(mp, (int)sizeof(mp), nm);
                (void)__v64_syscall(87 /*unlink*/, (long)(uintptr_t)mp, 0, 0, 0, 0);
                n++; prog++;
            } else {
                fail++;
            }
        }
        if (!prog) break;
    }
    ert_vol_leave(prev);
    if (fail_out) *fail_out = fail;
    return n;
}
/* ★ 边界 11：ABI 54 的「虚拟桌面项」不在 /Recycle 里、ring-3 也不该去删桌面图标 -> 这里只清真实条目 */

/* ==================== 12) vfs64 纯函数（照 kernel/vfs64.cpp 原实现抄） ==================== */
uint32_t vfs64_blocks_for_bytes64(uint32_t bytes) {
    if (bytes == 0) return 0;
    const uint32_t data = (bytes + VFS64_BLOCK_BYTES - 1u) / VFS64_BLOCK_BYTES;
    uint32_t n = data;
    if (data > VFS64_DIRECT_BLOCKS) n += 1u;
    if (data > VFS64_L2_FIRST_BLOCK)
        n += 1u + ((data - VFS64_L2_FIRST_BLOCK + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS);
    if (data > VFS64_L3_FIRST_BLOCK) {
        const uint32_t d3 = data - VFS64_L3_FIRST_BLOCK;
        n += 1u;
        n += (d3 + VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS - 1u) /
             (VFS64_INDIRECT_PTRS * VFS64_INDIRECT_PTRS);
        n += (d3 + VFS64_INDIRECT_PTRS - 1u) / VFS64_INDIRECT_PTRS;
    }
    return n;
}
uint32_t vfs64_pack_time64(int year, int month, int day, int hour, int minute, int second) {
    if (year < 2000 || year > 2063) return 0;
    if (month < 1 || month > 12) return 0;
    if (day < 1 || day > 31) return 0;
    if (hour < 0 || hour > 23) return 0;
    if (minute < 0 || minute > 59) return 0;
    if (second < 0 || second > 59) return 0;
    return ((uint32_t)(year - 2000) << 26) | ((uint32_t)month << 22) | ((uint32_t)day << 17) |
           ((uint32_t)hour << 12) | ((uint32_t)minute << 6) | (uint32_t)second;
}
void vfs64_time_str64(uint32_t packed, char* ymd, int ymd_cap, char* hms, int hms_cap) {
    char yb[11];
    char hb[9];
    if (packed == 0) {
        if (ymd && ymd_cap > 10) { const char z1[] = "0000-00-00"; for (int i = 0; i < 11; i++) ymd[i] = z1[i]; }
        if (hms && hms_cap > 8)  { const char z2[] = "00:00:00";   for (int i = 0; i < 9; i++) hms[i] = z2[i]; }
        return;
    }
    const uint32_t yv = 2000u + ((packed >> 26) & 0x3Fu);
    const uint32_t mo = (packed >> 22) & 0xFu;
    const uint32_t dy = (packed >> 17) & 0x1Fu;
    const uint32_t hh = (packed >> 12) & 0x1Fu;
    const uint32_t mi = (packed >> 6) & 0x3Fu;
    const uint32_t ss = packed & 0x3Fu;
    for (int i = 0; i < 10; i++) yb[i] = 0;
    yb[0] = (char)('0' + (yv / 1000u) % 10u);
    yb[1] = (char)('0' + (yv / 100u) % 10u);
    yb[2] = (char)('0' + (yv / 10u) % 10u);
    yb[3] = (char)('0' + yv % 10u);
    yb[4] = '-';
    yb[5] = (char)('0' + (mo / 10u));
    yb[6] = (char)('0' + (mo % 10u));
    yb[7] = '-';
    yb[8] = (char)('0' + (dy / 10u));
    yb[9] = (char)('0' + (dy % 10u));
    hb[0] = (char)('0' + (hh / 10u));
    hb[1] = (char)('0' + (hh % 10u));
    hb[2] = ':';
    hb[3] = (char)('0' + (mi / 10u));
    hb[4] = (char)('0' + (mi % 10u));
    hb[5] = ':';
    hb[6] = (char)('0' + (ss / 10u));
    hb[7] = (char)('0' + (ss % 10u));
    hb[8] = 0;
    if (ymd) {
        int i = 0;
        for (; i < 10 && i + 1 < ymd_cap; i++) ymd[i] = yb[i];
        ymd[i] = 0;
    }
    if (hms) {
        int i = 0;
        for (; i < 8 && i + 1 < hms_cap; i++) hms[i] = hb[i];
        hms[i] = 0;
    }
}
static int ert_ext_is_text(const char* name, uint32_t nlen) {
    if (nlen < 4) return 0;
    const char* e = 0;
    for (uint32_t i = nlen; i > 0; i--) {
        if (name[i - 1] == '.') { e = name + i - 1; break; }
    }
    if (!e) return 0;
    return ert_streq(e, ".txt") || ert_streq(e, ".md") || ert_streq(e, ".cfg") || ert_streq(e, ".log") ||
           ert_streq(e, ".ini") || ert_streq(e, ".json") || ert_streq(e, ".c") || ert_streq(e, ".h");
}
uint32_t vfs64_kind_by_name64(uint32_t type, const char* name, uint32_t name_len) {
    if (type == VFS64_TYPE_DIR) return VFS64_KIND_DIR;
    if (name && name_len >= 4) {
        const char* e = 0;
        for (uint32_t i = name_len; i > 0; i--) if (name[i - 1] == '.') { e = name + i - 1; break; }
        if (e) {
            if (ert_streq(e, ".vap")) return VFS64_KIND_VAP;
            if (ert_streq(e, ".elf")) return VFS64_KIND_ELF;
        }
        if (ert_ext_is_text(name, name_len)) return VFS64_KIND_TEXT;
    }
    return (type == VFS64_TYPE_FILE) ? VFS64_KIND_FILE : VFS64_KIND_NONE;
}
const char* vfs64_kind_str64(uint32_t kind) {
    if (kind == VFS64_KIND_DIR)  return "dir";
    if (kind == VFS64_KIND_VAP)  return "vap";
    if (kind == VFS64_KIND_ELF)  return "elf";
    if (kind == VFS64_KIND_TEXT) return "text";
    if (kind == VFS64_KIND_BIN)  return "bin";
    if (kind == VFS64_KIND_FILE) return "file";
    return "unknown";
}

/* ==================== 13) app64 / proc64 / notepad64 / desktopops64 / cfg64 / session64 / startmenu64 ==================== */
#define ERT_PROC_MAX 8
static struct { int pid; int wfd; } g_procs[ERT_PROC_MAX];
static int g_proc_n = 0;

static int ert_fork_execve(const char* path, const char* arg1) {
    char* av[3];
    char* env[1];
    av[0] = (char*)path;
    av[1] = arg1 ? (char*)arg1 : 0;
    av[2] = 0;
    env[0] = 0;
    const int pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        (void)__v64_syscall(59 /*execve*/, (long)(uintptr_t)path, (long)(uintptr_t)av,
                            (long)(uintptr_t)env, 0, 0);
        _exit(127);
    }
    return 0;
}
/* 文件头分派：\x7fELF -> 真进程；VAP64 -> -38（ring-3 不能跑平铺代码段，P1 裁定）；其它 -> -1 */
static int ert_run_file(const char* path) {
    if (!path || !path[0]) return -1;
    uint8_t hdr[8];
    uint32_t got = 0;
    if (fs64_read_range64(-1, path, 0, hdr, 8, &got) != 0) return -1;
    if (got >= 4 && hdr[0] == 0x7F && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F')
        return ert_fork_execve(path, 0);
    if (got >= 8 && hdr[0] == 'V' && hdr[1] == 'A' && hdr[2] == 'P' && hdr[3] == '6' && hdr[4] == '4')
        return -38;                                    /* P1 裁定：.vap 在 ring-3 如实失败 */
    return -1;
}
int app64_run_any64(const char* path) { return ert_run_file(path); }
int app64_launch64(const char* path) { return ert_run_file(path); }
int notepad64_open64(const char* path) {
    if (!path || !path[0]) return -1;
    return ert_fork_execve("/bin/notepad.elf", path);
}
int desktopops64_add_file64(const char* path, int is_dir, int sx, int sy, char letter, const char* why) {
    (void)why;
    /* ABI 54 op=5 drop_file(letter|is_dir<<8, xy, path)（与 user/apps/crossprobe.c:64-67 同一条） */
    const long sel = ((long)(unsigned char)letter & 0xFF) | (is_dir ? 0x100 : 0);
    const long xy = (long)((uint64_t)(uint32_t)(int32_t)sx | ((uint64_t)(uint32_t)(int32_t)sy << 32));
    const long rc = __v64_int80(54, 5, sel, xy, (long)(uintptr_t)path);
    ert_dir_invalidate();
    return (rc == 0) ? 1 : 0;                          /* 内核语义：非 0 = 已放到桌面 */
}
int cfg64_explorer_show_system64(void) {
    const long rc = __v64_int80(37, 0, 0, 0, 0);       /* ABI 37 op=0 = ui.explorer.show_system（只读） */
    return (rc < 0) ? 0 : (int)rc;                     /* 读不到 -> 0（隐藏系统分区，与内核默认一致） */
}
void cfg64_set_explorer_show_system64(int on) {
    /* ★ 边界 2：ABI 37 只读（cfg_read）；写开关的真源在内核 config64（settings64 那侧）。这里 no-op。 */
    (void)on;
}
bool session64_app_ok64(int app_id) {
    /* ★ 边界 3：ring-3 拿不到内核会话应用表 -> 面板空表（如实，不编应用名） */
    (void)app_id;
    return false;
}
const char* session64_app_name64(int app_id) { (void)app_id; return nullptr; }
bool startmenu64_is_open64(void) {
    /* ★ 边界 4：ring-3 看不到 wm 的开始菜单 -> 恒 false */
    return false;
}
int fat64_ow_begin64(int vol, const char* path, uint32_t len) {
    /* ★ 边界 7：内核 fat64 的 U 盘 FAT32 就地覆盖写三段式，ring-3 没有通道 -> 恒失败 */
    (void)vol; (void)path; (void)len;
    return -1;
}
int fat64_ow_write64(int vol, uint32_t off, const void* data, uint32_t len, uint32_t* out_done) {
    (void)vol; (void)off; (void)data; (void)len;
    if (out_done) *out_done = 0;
    return -1;
}
int fat64_ow_commit64(int vol, int ok) { (void)vol; (void)ok; return -1; }

/* ---- proc64：pipe(22) + fork(57) + execve(59)（见文件头「proc64」段）---- */
static int ert_proc_find(int pid) {
    for (int i = 0; i < g_proc_n; i++) if (g_procs[i].pid == pid) return i;
    return -1;
}
int proc64_isolate64(void) {
    return 1;   /* ring-3 进程本身就在隔离地址空间里（能跑这段代码就说明 fork/execve 可用） */
}
int proc64_create64(const char* name, int ppid) {
    (void)name; (void)ppid;
    if (g_proc_n >= ERT_PROC_MAX) return -1;
    int fds[2];
    if (__v64_syscall(22 /*pipe*/, (long)(uintptr_t)fds, 0, 0, 0, 0) != 0) return -1;
    const int pid = fork();
    if (pid < 0) { (void)close(fds[0]); (void)close(fds[1]); return -1; }
    if (pid == 0) {
        /* 子进程：阻塞读管道，等父进程在 proc64_start_elf64_argv64 里把 path+argv 写过来，然后 execve */
        (void)close(fds[1]);
        uint8_t lenb[4];
        int got = 0;
        while (got < 4) {
            const long r = read(fds[0], lenb + got, (unsigned)(4 - got));
            if (r <= 0) _exit(126);                   /* 父进程没 start 就关了写端（destroy）-> 直接退，不留孤儿 */
            got += (int)r;
        }
        const uint32_t n = (uint32_t)lenb[0] | ((uint32_t)lenb[1] << 8) | ((uint32_t)lenb[2] << 16) | ((uint32_t)lenb[3] << 24);
        static char payload[1024];
        if (n == 0 || n >= (uint32_t)sizeof(payload)) _exit(126);
        got = 0;
        while (got < (int)n) {
            const long r = read(fds[0], payload + got, (unsigned)((int)n - got));
            if (r <= 0) _exit(126);
            got += (int)r;
        }
        (void)close(fds[0]);
        char* argv[18];
        int argc = 0;
        char* q = payload;
        char* end = payload + n;
        const char* exe = q;
        while (q < end && *q) q++;
        if (q >= end) _exit(126);
        q++;
        argv[argc++] = (char*)exe;
        while (q < end && argc < 16) {
            if (*q == 0) break;
            argv[argc++] = q;
            while (q < end && *q) q++;
            q++;
        }
        argv[argc] = 0;
        char* env[1];
        env[0] = 0;
        (void)__v64_syscall(59 /*execve*/, (long)(uintptr_t)exe, (long)(uintptr_t)argv,
                            (long)(uintptr_t)env, 0, 0);
        _exit(127);
    }
    /* 父进程：返回的是 fork 出来的**真实 pid**（与内核 [PROC64] execve 打的那个号一致） */
    (void)close(fds[0]);
    g_procs[g_proc_n].pid = pid;
    g_procs[g_proc_n].wfd = fds[1];
    g_proc_n++;
    return pid;
}
int proc64_start_elf64_argv64(int pid, const char* path, const char* const* argv, uint32_t argc) {
    const int i = ert_proc_find(pid);
    if (i < 0 || g_procs[i].wfd < 0) return -1;
    if (!path) return -1;
    static char out[1024];
    int n = 0;
    for (int k = 0; path[k] && n < (int)sizeof(out) - 2; k++) out[n++] = path[k];
    out[n++] = 0;
    /* ★ P3（第三十八批 reg38c_viewer64 实测修法）：内核版 proc64_start_elf64_argv64 把 argv[0..argc-1]
       原样透传给 elf64_load_for_exec64；而这条 ring-3 管道里，子进程（上面 proc64_create64 的 child 分支）
       把**第一串**当 exe 并顺便当 argv[0]（argv[0]=exe，后面的串才是 argv[1..]）。所以 path 之后只写
       argv[1..]；argv[0] 与 path 相同就跳过（exp_spawn64 的 av[0]=path 正是这条）。
       不修的话 argv 变成 [path, path, arg]（argc=3）——实测 /bin/viewer 的 argv[1] 变成 /bin/viewer：
       `[VIEWER] ver=1 pid=37 file=/bin/viewer`（不是 /Pictures/redblue.png）-> 阶段 ③ 全红；notepad 同理
       打开的是自己（`[NPAD] open path=/bin/notepad.elf`）。 */
    uint32_t a0 = 0;
    if (argv && argc > 0 && argv[0]) {
        int same = 1;
        for (int k = 0; ; k++) {
            const char ca = argv[0][k], cb = path[k];
            if (ca != cb) { same = 0; break; }
            if (ca == 0) break;
        }
        if (same) a0 = 1;
    }
    for (uint32_t a = a0; a < argc && a < 16; a++) {
        const char* s = argv ? argv[a] : 0;
        if (!s) continue;
        for (int k = 0; s[k] && n < (int)sizeof(out) - 1; k++) out[n++] = s[k];
        if (n >= (int)sizeof(out) - 1) { n--; break; }
        out[n++] = 0;
    }
    uint8_t lenb[4];
    lenb[0] = (uint8_t)((uint32_t)n & 0xFFu);
    lenb[1] = (uint8_t)(((uint32_t)n >> 8) & 0xFFu);
    lenb[2] = (uint8_t)(((uint32_t)n >> 16) & 0xFFu);
    lenb[3] = (uint8_t)(((uint32_t)n >> 24) & 0xFFu);
    const int wfd = g_procs[i].wfd;
    long w = write(wfd, lenb, 4);
    if (w != 4) { (void)close(wfd); g_procs[i].wfd = -1; return -1; }
    int done = 0;
    while (done < n) {
        const long r = write(wfd, out + done, (unsigned)(n - done));
        if (r <= 0) break;
        done += (int)r;
    }
    (void)close(wfd);                                   /* 关写端：子进程读满 n 字节后 execve */
    g_procs[i].wfd = -1;
    return (done == n) ? 0 : -1;
}
int proc64_find64(int pid) { return (ert_proc_find(pid) >= 0) ? 1 : 0; }
void proc64_destroy64(int pid) {
    const int i = ert_proc_find(pid);
    if (i < 0) return;
    if (g_procs[i].wfd >= 0) (void)close(g_procs[i].wfd);   /* 子进程读到 EOF -> _exit(126) */
    for (int k = i + 1; k < g_proc_n; k++) g_procs[k - 1] = g_procs[k];
    g_proc_n--;
}

/* ==================== 14) 事件泵：explorer64_rt_loop ==================== */
static void ert_press_in_client(int ci, int mx, int my, int btn) {
    Window* w = &g_wins[ci].win;
    const int cx = mx - w->client_x;
    const int cy = my - w->client_y;
    if (btn == 0 && w->on_click) w->on_click(w, cx, cy);                 /* kernel/gui64.cpp:4048-4054 同口径 */
    if (g_wins[ci].used && w->on_click2) w->on_click2(w, cx, cy, btn);
}
static int ert_btn_index(unsigned code) {
    if (code & V64_EV_BTN_LEFT) return 0;
    if (code & V64_EV_BTN_RIGHT) return 1;
    if (code & V64_EV_BTN_MIDDLE) return 2;
    return 0;
}
static void ert_refresh_geom(struct ErtWin* s) {
    /* wm 可能把窗口挪过（贴边/吸附）或改过尺寸（拖边/拖角 -> 35 号 wl_surface_resize -> RESIZE 事件）：
       每次画前读回装饰框 (x,y,w,h)，位置与尺寸都跟着 wm 的同一把尺子走（与 recycle.c:781-786 同口径）。
       缓冲按 ERT_SHM_BYTES（4 MiB）一次分配，其中偏移 0 = 可见帧、偏移 2 MiB = 后缓冲（双缓冲）：
       explorer 只跟随 w*h*4 <= 2 MiB 的新尺寸（≈1115×470）；更大的尺寸内核 35 号会按闸门回 -6 ENOSPC。 */
    if (!s || !s->used || s->surf <= 0) return;
    int xy[4] = { 0, 0, 0, 0 };
    if (wl_surface_geom(s->surf, xy) != 0) return;
    if (xy[2] <= 0 || xy[3] <= 0) return;
    if ((long)xy[2] * (long)xy[3] * 4 <= (long)(ERT_SHM_BYTES / 2u)) {   /* 双缓冲：两段各 2 MiB */
        s->w = xy[2]; s->h = xy[3];
        s->win.w = xy[2]; s->win.h = xy[3];
        s->win.client_w = xy[2] - ERT_BORDER * 2;
        s->win.client_h = xy[3] - ERT_DECO - ERT_BORDER;
    }
    if (xy[0] != s->ox || xy[1] != s->oy) {
        s->ox = xy[0]; s->oy = xy[1];
        s->win.x = xy[0]; s->win.y = xy[1];
        s->win.client_x = xy[0] + ERT_BORDER;
        s->win.client_y = xy[1] + ERT_DECO;
    }
}
static void ert_copy_frame(struct ErtWin* s) {
    /* ★ P3 双缓冲的"翻页"：把整帧从 shm 后缓冲（偏移 ERT_BACK_OFF）一次性拷进 shm 偏移 0（只在 commit 前调）。 */
    if (!s || !s->px || !s->shm_px || s->w <= 0 || s->h <= 0) return;
    const long n = (long)s->w * (long)s->h;
    uint32_t* d = s->shm_px;
    const uint32_t* src = s->px;
    for (long i = 0; i < n; i++) d[i] = src[i];
}
static void ert_draw_win(int i) {
    if (i < 0 || i >= ERT_WIN_MAX || !g_wins[i].used) return;
    struct ErtWin* s = &g_wins[i];
    ert_refresh_geom(s);
    g_cur = s;
    s->dirty = 0;
    ert_clip_reset();
    utk_canvas(s->px, s->w, s->h, ERT_DECO);          /* s->px = shm 后缓冲（偏移 ERT_BACK_OFF；不是偏移 0 的可见帧） */
    if (s->win.draw) s->win.draw(&s->win);
    /* 拖拽幽灵：内核里由 gui64 的 render() 在所有窗口之后调（explorer64.cpp:4364 / gui64.h:102）——
       ring-3 只能画进自己的 surface -> 画在主窗口的 surface 上（屏幕坐标 -> surface 坐标同一套换算） */
    if (g_wins[i].used && i == g_main_idx) explorer64_drag_paint64();
    if (g_wins[i].used) {
        /* ★ P3 双缓冲：wm 的周期修复（WM_REPAIR_MS=150 ms）会随时重 blit 窗口矩形；若撞上 explorer 往
           shm 里画到一半，屏上就是「底色 + 内容白 + 半截图标」的撕裂帧（第三十八批实测：layout_before.ppm
           锚点全 None）。所以画在 shm 后缓冲（偏移 ERT_BACK_OFF）里，画完一次性拷进偏移 0 再 attach/commit ——
           wm 永远读不到半帧。 */
        ert_copy_frame(s);
        (void)wl_surface_attach(s->surf, s->shm, 0);
        (void)wl_surface_damage(s->surf, 0, 0, s->w, s->h);
        (void)wl_surface_commit(s->surf);
        (void)wl_display_dispatch(0, 0, 0);              /* 未 commit + dispatch 不上屏（wl.h:20） */
        s->last_draw = ticks64();
    }
    g_cur = 0;
}
/* CLOSE 控制事件（surf 恒 0）：按 ev.x/ev.y = 窗口位置认窗口（kernel/wl64.cpp:1819-1822 填的是 s->x/s->y） */
static void ert_on_close_event(int x, int y) {
    int wi = -1;
    for (int i = 0; i < ERT_WIN_MAX; i++)
        if (g_wins[i].used && g_wins[i].ox == x && g_wins[i].oy == y) { wi = i; break; }
    if (wi < 0) wi = ert_first_used();
    if (wi < 0) return;
    WindowCloseFn f = g_wins[wi].win.on_close;
    g_cur = &g_wins[wi];
    if (f) f(&g_wins[wi].win);                           /* exp_close：只清状态（不销毁窗口） */
    g_cur = 0;
    if (g_wins[wi].used) ert_slot_destroy(wi);           /* 窗口本身由「外壳」销毁（内核 close 也是窗口没了） */
}

/* ★ P3（第三十八批 test8 实测 flake 修法）：wm 摆位看护 —— 与 gui64_create_window 里 watch_until 的注释配套。
   wm 对新 surface 的 place(center+cascade)（27 号）在 TCG 高负载下会迟到数百毫秒（该轮 wm 帧周期 ~300 ms）：
   建窗时那 48 ms 的读回循环早已 break，place 才到 -> 窗口留在级联位（实测 (338,193)），按 (120,60) 算的
   绝对坐标点击全落空（explorer64_test 阶段 4 起级联红）。事件泵每轮（wl_display_dispatch(16,…) 最多 ~64 ms
   一轮）读一次 wl_surface_geom：位置 != 建窗目标 -> wl_surface_move 挪回并立刻收手（wm 的 place 只有一次；
   之后的位移是用户拖标题栏，不能抢）。看护最多 2 s（500 tick）后自动过期。 */
static void ert_watch_place(void) {
    for (int i = 0; i < ERT_WIN_MAX; i++) {
        struct ErtWin* s = &g_wins[i];
        if (!s->used || s->surf <= 0 || !s->watch_until) continue;
        if ((int32_t)(ticks64() - s->watch_until) >= 0) { s->watch_until = 0; continue; }
        int xy[4] = { 0, 0, 0, 0 };
        if (wl_surface_geom(s->surf, xy) != 0) continue;
        if (xy[2] <= 0 || xy[3] <= 0) continue;
        if (xy[0] == s->pend_x && xy[1] == s->pend_y) continue;
        (void)wl_surface_move(s->surf, s->pend_x, s->pend_y);
        s->ox = s->pend_x; s->oy = s->pend_y;
        s->win.x = s->pend_x; s->win.y = s->pend_y;
        s->win.client_x = s->pend_x + ERT_BORDER;
        s->win.client_y = s->pend_y + ERT_DECO;
        s->watch_until = 0;               /* wm 的一次性 place 已落地并纠正 -> 收手，不抢用户拖动 */
        s->dirty = 1;
    }
}

int explorer64_rt_loop(void) {
    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    uint32_t next_tick = ticks64();
    uint32_t settle_tick = 0;        /* ★ P3：输入事件后 ~180 ms 的收尾重画时刻（0 = 无） */
    for (int guard = 0; guard < 2000000; guard++) {
        if (ert_first_used() < 0) break;                 /* 所有窗口都关了 -> 退出（主窗口关了还有预览窗口就继续） */
        const int n = wl_display_dispatch(16, evs, V64_WL_MAX_EVENTS);
        if (n < 0) break;
        for (int k = 0; k < n; k++) {
            const struct Wl64SeatEvent* e = &evs[k];
            const struct Ev64Event* ev = &e->ev;
            g_mods = ev->mods;
            /* ★ P3：任何输入事件后 ~180 ms（45 tick）安排一次收尾重画（清 press 高亮等，见循环末尾 settle_tick） */
            settle_tick = ticks64() + 45u;
            /* ---- 控制类事件（surf 恒 0，只能判 type；与 notepad.c:772-784 / recycle.c:821-836 同口径）---- */
            if (ev->type == V64_WL_EV_CLOSE) { ert_on_close_event(ev->x, ev->y); continue; }
            if (ev->type == V64_WL_EV_RESIZE) {
                /* ★ P3：wm 拖边/拖角 -> 35 号 wl_surface_resize -> 内核投 RESIZE（surf 恒 0；x=新 w、y=新 h）。
                   事件只带新尺寸、不带 surf 号 -> 逐窗 wl_surface_geom 读回：被改的那个 w/h 变了就更新
                   win.w/h/client_w/client_h 并整窗重画（explorer.c 的 exp_log_layout64 尺寸/列数变了会重打
                   [UI] exp layout）。explorer 自身不调 35 号（尺寸真源 = wm）。 */
                for (int wi = 0; wi < ERT_WIN_MAX; wi++) {
                    if (!g_wins[wi].used) continue;
                    ert_refresh_geom(&g_wins[wi]);
                    g_wins[wi].dirty = 1;
                }
                continue;
            }
            if (ev->type == V64_WL_EV_VOLUME) {          /* 卷/盘符表变了（热插拔广播）：重扫盘符（同 usb64 的 rescan） */
                explorer64_rescan64("volume-event");
                for (int wi = 0; wi < ERT_WIN_MAX; wi++) if (g_wins[wi].used) g_wins[wi].dirty = 1;
                continue;
            }
            /* ---- 键盘（EV64_TYPE_KEY_DOWN = 1；Ctrl+字母已被驱动折成控制字符，原样投给 on_key）---- */
            if (ev->type == V64_EV_KEY_DOWN || ev->type == V64_EV_KEY_UP) {
                if (ev->type != V64_EV_KEY_DOWN) continue;
                int wi = ert_index_of_surf(e->surf);
                if (wi < 0) wi = ert_first_used();       /* 键盘事件 surf=0（没有焦点 surface）：投给主窗口 */
                if (wi < 0) continue;
                if (g_wins[wi].win.on_key) {
                    g_cur = &g_wins[wi];
                    g_wins[wi].win.on_key(&g_wins[wi].win, (char)ev->code);
                    g_cur = 0;
                }
                if (g_wins[wi].used) g_wins[wi].dirty = 1;
                continue;
            }
            /* ---- 鼠标：先更新位置 / 按键 / 按下包时刻 ---- */
            if (ev->type == V64_EV_MOUSE_MOVE || ev->type == V64_EV_MOUSE_DOWN ||
                ev->type == V64_EV_MOUSE_UP || ev->type == V64_EV_WHEEL) {
                g_mouse_x = ev->x;
                g_mouse_y = ev->y;
                g_mouse_buttons = ev->buttons & 7u;
                if (ev->type == V64_EV_MOUSE_DOWN) g_mouse_buttons |= (ev->code & 7u);
                if (ev->type == V64_EV_MOUSE_UP) g_mouse_buttons &= ~(ev->code & 7u);
            }
            if (ev->type == V64_EV_MOUSE_MOVE) {
                if (g_cap) {
                    /* 捕获期：motion 直投捕获窗口（屏幕坐标 + 按键位），kernel/gui64.cpp:4265-4276 */
                    const int ci = ert_slot_of(g_cap);
                    if (ci < 0) { gui64_release_mouse64("owner-gone"); continue; }
                    g_cur = &g_wins[ci];
                    if (g_wins[ci].used && g_wins[ci].win.on_mouse_move)
                        g_wins[ci].win.on_mouse_move(&g_wins[ci].win, ev->x, ev->y, (int)g_mouse_buttons);
                    g_cur = 0;
                    if (g_wins[ci].used) g_wins[ci].dirty = 1;
                } else if (e->inside) {
                    const int wi = ert_index_of_surf(e->surf);
                    if (wi >= 0) g_wins[wi].dirty = 1;   /* 鼠标在窗口上：重画一帧让 hover 跟上 */
                }
                continue;
            }
            if (ev->type == V64_EV_MOUSE_DOWN) {
                const int btn = ert_btn_index(ev->code ? ev->code : ev->buttons);
                if ((ev->code & V64_EV_BTN_LEFT) || (ev->buttons & V64_EV_BTN_LEFT))
                    g_press_tick = (uint32_t)(ev->t_ms / TICK_MS_64);    /* 按下**包到达**时刻（tick 域） */
                if (g_cap) {                             /* 捕获期：按下的命中测试旁路，直接投给捕获窗口 */
                    const int ci = ert_slot_of(g_cap);
                    if (ci < 0) { gui64_release_mouse64("owner-gone"); continue; }
                    g_cur = &g_wins[ci];
                    ert_press_in_client(ci, g_mouse_x, g_mouse_y, btn);
                    g_cur = 0;
                    if (g_wins[ci].used) g_wins[ci].dirty = 1;
                    continue;
                }
                if (!e->inside || e->surf == 0) continue;
                const int wi = ert_index_of_surf(e->surf);
                if (wi < 0) continue;
                /* sx/sy = surface 局部坐标；客户区原点在 surface (1, 25)（recycle.c:63-66 同口径） */
                const int cx = (int)e->sx - ERT_BORDER;
                const int cy = (int)e->sy - ERT_DECO;
                g_cur = &g_wins[wi];
                Window* w = &g_wins[wi].win;
                if (btn == 0 && w->on_click) w->on_click(w, cx, cy);
                if (g_wins[wi].used && w->on_click2) w->on_click2(w, cx, cy, btn);
                g_cur = 0;
                if (g_wins[wi].used) g_wins[wi].dirty = 1;
                continue;
            }
            if (ev->type == V64_EV_MOUSE_UP) {
                if (g_cap) {
                    const int ci = ert_slot_of(g_cap);
                    if (ci < 0) { gui64_release_mouse64("owner-gone"); continue; }
                    if (ev->code & V64_EV_BTN_LEFT) {
                        g_cur = &g_wins[ci];
                        if (g_wins[ci].used && g_wins[ci].win.on_mouse_up)
                            g_wins[ci].win.on_mouse_up(&g_wins[ci].win, ev->x, ev->y);
                        g_cur = 0;
                        /* 投完 up 立即释放捕获（kernel/gui64.cpp:4271-4274，why=mouse-up） */
                        if (g_cap == &g_wins[ci].win) gui64_release_mouse64("mouse-up");
                    }
                    if (g_wins[ci].used) g_wins[ci].dirty = 1;
                }
                continue;
            }
            if (ev->type == V64_EV_WHEEL) {
                /* 滚轮：只给「光标下最前的窗口」的 on_wheel（kernel/gui64.cpp:4286-4293）；dz = ev.dy */
                if (e->inside && e->surf != 0) {
                    const int wi = ert_index_of_surf(e->surf);
                    if (wi >= 0 && g_wins[wi].win.on_wheel) {
                        g_cur = &g_wins[wi];
                        g_wins[wi].win.on_wheel(&g_wins[wi].win, ev->dy);
                        g_cur = 0;
                        if (g_wins[wi].used) g_wins[wi].dirty = 1;
                    }
                }
                continue;
            }
        }
        ert_watch_place();               /* ★ P3：wm 迟到的一次性 place 看护（见 ert_watch_place） */
        /* ---- 约 60Hz：跑 on_tick（拖拽/框选的 60Hz 兜底就靠它，kernel/gui64.cpp:5619-5626）---- */
        const uint32_t now = ticks64();
        if ((int32_t)(now - next_tick) >= 0) {
            next_tick = now + (PIT_HZ_64 / 60);
            for (int i = 0; i < ERT_WIN_MAX; i++) {
                if (!g_wins[i].used) continue;
                g_cur = &g_wins[i];
                if (g_wins[i].win.on_tick) g_wins[i].win.on_tick(&g_wins[i].win);
                g_cur = 0;
            }
        }
        /* ---- 重画：**只脏才画**（事件驱动）----
           ★ 第三十八批实测（wm 路 + 3 个 explorer 实例）：原来「脏了立刻画；否则每 100 ms 一帧」=
           每秒几十次「整窗重画 + 1.24 MB 后缓冲拷贝 + commit」——wm 每合成一帧实测 126~141 ms（TCG），
           VM 被拖到双击 500 ms 窗口都判不出来（阶段 4 `dbl src=item` 一条都没有，整条链级联红）。
           现在：鼠标/键盘事件才置脏（explorer.c 的 on_click/on_key/on_mouse/on_tick 自己 gui64_dirty），
           空闲实例 0 帧、wm 也空闲。输入后再等 ~180 ms（45 tick）做一次收尾重画（清按下高亮/延迟状态）。 */
        const uint32_t now2 = ticks64();
        if (settle_tick && (int32_t)(now2 - settle_tick) >= 0) {
            settle_tick = 0;
            for (int i = 0; i < ERT_WIN_MAX; i++) if (g_wins[i].used) g_wins[i].dirty = 1;
        }
        for (int i = 0; i < ERT_WIN_MAX; i++) {
            if (!g_wins[i].used) continue;
            if (!g_wins[i].dirty) continue;
            ert_draw_win(i);
        }
    }
    for (int i = 0; i < ERT_WIN_MAX; i++) if (g_wins[i].used) ert_slot_destroy(i);
    return 0;
}
