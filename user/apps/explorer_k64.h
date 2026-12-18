/* user/apps/explorer_k64.h —— ★ P3：kernel/explorer64.cpp 逐字搬到 ring-3 的**内核 API 兼容头**
 *
 * 这是什么：explorer.c（= kernel/explorer64.cpp 去掉 22 个内核头、换成这一行 include，其余一字不动）
 *   要用的全部「内核侧类型 / 常量 / 函数声明」，用**原名、原签名**在这里重述一遍。
 *   实现全在 user/apps/explorer_rt.c（ring-3 运行时兼容层：wl_surface + shm 画布、ABI 50..56、
 *   Linux 号段 syscall、fork/execve、/Recycle 元数据文件……）。
 *
 * 口径（与内核头一一对应，改这里必须同步 kernel 侧同名头）：
 *   Window / 回调 typedef      <- kernel/gui64.h:44-109（整段照抄，字段一个不差）
 *   DriveInfo64 / DRV64_*      <- kernel/drive64.h:55-98
 *   Fs64Stat64 / Fs64Dirent64  <- kernel/fs64.h:40-74
 *   Theme64Tokens / THEME64_*  <- kernel/theme64.h:26-134（字段序与 user/lib/utk.h 的 UtkTokens 一致）
 *   VFS64_* / TRASH64_* / FS64_* / ICON64_K_* / KBD_KEY_* / APP_ID_* / SESS64_*  <- 各内核头同值
 *   rgb()                      <- kernel/fb.h:117-119
 *
 * ★ 本文件只提供 **explorer.c 用得到的** 那部分内核面（98 个外部符号 / 1,260 处调用，见
 *   P3 依赖表 §4）；没被 explorer 用到的内核函数不在这里造壳。
 */
#ifndef VIMTU64_EXPLORER_K64_H
#define VIMTU64_EXPLORER_K64_H

#include <stdint.h>
#include "vimtu64.h"   /* Ev64Event / V64_KEY_* / V64_EV_* / __v64_int80 / __v64_syscall */
#include "wl.h"        /* wl_surface_* / Wl64SeatEvent / v64_text_req / wl_text_raster */
#include "utk.h"       /* struct UtkTokens（与 Theme64Tokens 同布局）/ utk_* */

/* ---- C11 兼容（explorer64.cpp 原来是 C++：bool / true / false / nullptr 是关键字）---- */
#ifndef __cplusplus
typedef _Bool bool;
#ifndef true
#define true 1
#endif
#ifndef false
#define false 0
#endif
#endif
#ifndef nullptr
#define nullptr 0
#endif

/* ==================== 应用 ID（kernel/gui64.h:31-41） ==================== */
#define APP_ID_NONE      0
#define APP_ID_CALC      1
#define APP_ID_MINES     2
#define APP_ID_TERM      3
#define APP_ID_TMGR      4
#define APP_ID_SETTINGS  5
#define APP_ID_MONITOR   6
#define APP_ID_MYPC      7
#define APP_ID_ABOUT     8
#define APP_ID_RECYCLE   9
#define APP_ID_NOTEPAD   10

/* ==================== 窗口回调 + struct Window（kernel/gui64.h:44-109 整段照抄） ==================== */
struct Window;
typedef struct Window Window;

typedef void (*WindowDrawFn)(Window*);
typedef void (*WindowKeyFn)(Window*, char c);
typedef void (*WindowClickFn)(Window*, int cx, int cy);              /* 客户区坐标 */
/* ---- explorer.c 自己定义的三个局部 struct：C++ 下可以不带 struct 关键字用，C11 不行。
 *      这里先做前置 typedef（explorer.c 里的 `struct ExpNav { ... };` 定义仍然合法），
 *      这样逐字拷贝过来的代码一个字都不用改。 ---- */
typedef struct ExpNav ExpNav;
typedef struct ExpClipEnt64 ExpClipEnt64;
typedef struct ExpSbGeom64 ExpSbGeom64;

typedef void (*WindowClick2Fn)(Window*, int cx, int cy, int button); /* 0=左 1=右 2=中 */
typedef void (*WindowTickFn)(Window*);                               /* 每个外壳 tick（约 60Hz） */
typedef void (*WindowCloseFn)(Window*);                              /* 窗口即将销毁 */
typedef void (*WindowWheelFn)(Window*, int dz);                      /* dz>0 = 上滚 */
typedef void (*WindowMouseFn)(Window*, int mx, int my, int btn);     /* 捕获期 motion（屏幕坐标） */
typedef void (*WindowMouseUpFn)(Window*, int mx, int my);            /* 捕获期左键松开（屏幕坐标） */

/* ★ v0.12.7：指针热点 / 拖拽幽灵偏移（kernel/gui64.h:63-66） */
#define GUI64_CURSOR_HOT_X  0
#define GUI64_CURSOR_HOT_Y  0
#define GUI64_DRAG_OFF_X    10
#define GUI64_DRAG_OFF_Y    8

struct Window {
    int  x, y, w, h;            /* 窗口整体几何（含标题栏与 1px 边框） */
    int  client_x, client_y;    /* 客户区左上角（屏幕坐标） */
    int  client_w, client_h;    /* 客户区尺寸 */
    int  min_w, min_h;          /* 最小尺寸 */
    char title[64];             /* UTF-8 标题 */
    bool visible;
    bool active;
    bool minimized;
    bool maximized;
    int  norm_x, norm_y, norm_w, norm_h;

    WindowDrawFn   draw;
    WindowKeyFn    on_key;
    WindowClickFn  on_click;
    WindowClick2Fn on_click2;
    WindowTickFn   on_tick;
    WindowWheelFn  on_wheel;
    WindowCloseFn  on_close;
    WindowMouseFn  on_mouse_move;
    WindowMouseUpFn on_mouse_up;

    void*   userdata;
    uint8_t app_id;
    uint8_t mem_owner;
    uint64_t cpu_cycles;
    uint8_t  cpu_pct;

    Window* next;
    uint32_t anim_t0, anim_dur;
    uint8_t  anim_kind;
    uint8_t  closing;
    uint8_t  resizing;
};

/* ==================== 时间（kernel/x86_64.h:98-121） ==================== */
#define PIT_HZ_64    250
#define TICK_MS_64   4
uint32_t ticks64(void);                                         /* PIT 低 32 位（250Hz） */
uint32_t ms_to_ticks64(uint32_t ms);
uint32_t ticks_to_ms64(uint32_t t);

/* ==================== fb_*（kernel/fb.h:10-32） ==================== */
void fb_fill_rect(int x, int y, int w, int h, uint32_t color);
void fb_draw_rect(int x, int y, int w, int h, uint32_t color);   /* 空心 1px */
void fb_putpixel(int x, int y, uint32_t color);
void fb_set_clip(int x, int y, int w, int h);

/* kernel/fb.h:117-119：rgb() 造色（0xFFRRGGBB，顶字节 = alpha 0xFF） */
static inline uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* ==================== font_*（kernel/font.h:6-32） ==================== */
enum {
    FONT_FACE_ASCII    = 0,
    FONT_FACE_CJK      = 1,
    FONT_FACE_MONO     = 2,
    FONT_FACE_FALLBACK = 3,
    FONT_FACE_COUNT    = 4
};
void font_select(int face);
int  font_text_width(const char* s);
void font_draw_text(int x, int y, const char* s, uint32_t fg);

/* ==================== 调试输出（kernel/debug64.h:38-65；ring-3 走 write(1, 整行)） ==================== */
void dbg64_str(const char* s);
void dbg64_dec(uint64_t v);
void dbg64_hex64(uint64_t v);       /* 16 位定宽大写（explorer 未用，备齐） */
void dbg64_sdec64(int64_t v);       /* 有符号十进制（explorer 未用，备齐） */
void dbg64_nl(void);                /* 追加 '\n' 并对整行做**一次** write(1, buf, len) */
void dbg64_line_begin64(void);      /* ring-3 单线程：行锁是空操作（见 explorer_rt.c 注释） */
void dbg64_line_end64(void);

/* ==================== Theme64（kernel/theme64.h） ==================== */
#define THEME64_R_WINDOW     14
#define THEME64_R_CARD       12
#define THEME64_R_BUTTON     9
#define THEME64_R_DOCK       24
#define THEME64_R_ICON       10
#define THEME64_A_CARD       (80 * 255 / 100)
#define THEME64_A_BORDER     110
#define THEME64_A_HIGHLIGHT  38
#define THEME64_A_EDGE       90
#define THEME64_A_POP        232
#define THEME64_A_POP_DARK   190
#define THEME64_POP_R        14
#define THEME64_POP_R_SMALL  10

/* kernel/theme64.h:85-134 —— 字段序与 user/lib/utk.h 的 struct UtkTokens 逐字一致 */
typedef struct Theme64Tokens {
    const char* name;
    int      dark;
    uint32_t win_frame, title_bg, title_bg_ina, title_txt, client_bg, text, text_dim,
             accent, accent2, sel_bg, sel_border, icon_txt, sel_fill, sel_edge,
             dock_bg, dock_border, dock_txt, dock_dot, dock_bar, dock_hover_bg,
             btn_bg, btn_bg_hover, btn_close, btn_close_hover, btn_glyph,
             wall_a, wall_b, wall_blob, grad_a, grad_b, desktop_base,
             shadow_near, shadow_far, highlight;
} Theme64Tokens;
const Theme64Tokens* theme64_tokens64(void);

/* ==================== gfx64 / p2ui / icons64（kernel/gfx64.h / startmenu64.h / icons64.h） ==================== */
void gfx64_fill_round64(int x, int y, int w, int h, int r, uint32_t c, int a);
void gfx64_stroke_round64(int x, int y, int w, int h, int r, uint32_t c, int a);
void gfx64_shadow64(int x, int y, int w, int h, int r, const Theme64Tokens* t);

void p2ui_popup64(int x, int y, int w, int h, int rt, int rb, const Theme64Tokens* t, uint32_t tint, int a);
void p2ui_fill_circle64(int cx, int cy, int r, uint32_t c, int a);
int  p2ui_text_w64(const char* s);
void p2ui_text64(int x, int y, const char* s, uint32_t c);
int  p2ui_line_h64(void);

/* kind 号（kernel/icons64.h:51-87；explorer 只用地址栏三个 chevron） */
#define ICON64_K_GLOBE       1
#define ICON64_K_ETHERNET    2
#define ICON64_K_WIFI        3
#define ICON64_K_VOLUME      4
#define ICON64_K_VOLUME_MUTE 5
#define ICON64_K_BELL        6
#define ICON64_K_SEARCH      7
#define ICON64_K_CLOSE       8
#define ICON64_K_POWER       9
#define ICON64_K_GEAR        10
#define ICON64_K_LOCK        11
#define ICON64_K_REBOOT      12
#define ICON64_K_CHEV_L      13
#define ICON64_K_CHEV_R      14
#define ICON64_K_PLUS        15
#define ICON64_K_PERSON      16
#define ICON64_K_USB         17
#define ICON64_K_MONITOR     18
#define ICON64_K_CHECK       19
#define ICON64_K_BATTERY     20
#define ICON64_K_CHEV_UP     21
int icons64_draw_kind64(int kind, int x, int y, int size, uint32_t palette, int alpha);

/* ==================== gui64_*（kernel/gui64.h:113-208） ==================== */
Window* gui64_create_window(const char* title, int x, int y, int w, int h,
                            WindowDrawFn draw, WindowKeyFn on_key,
                            WindowClickFn on_click, int app_id);
void    gui64_destroy_window(Window* w);
void    gui64_set_active(Window* w);
void    gui64_set_min_size(Window* w, int min_w, int min_h);
void    gui64_set_click2(Window* w, WindowClick2Fn fn);
void    gui64_set_tick(Window* w, WindowTickFn fn);
void    gui64_set_wheel(Window* w, WindowWheelFn fn);
void    gui64_invalidate_window(Window* w);
void    gui64_dirty(int x, int y, int w, int h);
int     gui64_screen_w(void);
int     gui64_screen_h(void);
int     gui64_taskbar_h(void);
int     gui64_dock_top64(void);
int     gui64_hit_window64(int x, int y);
bool    gui64_window_alive(Window* w);
void    gui64_capture_mouse64(Window* w, const char* why);
void    gui64_release_mouse64(const char* why);
Window* gui64_mouse_capture64(void);
const char* gui64_tr(const char* en, const char* zh);
void    app_term_open64(void);                 /* 「文件」菜单第 0 项：ring-3 没有终端 ELF -> 空操作 */

/* ==================== 输入（kernel/input.h:26-108） ==================== */
#define KBD_KEY_DELETE 0xFAu
#define KBD_KEY_F2     0xF9u
#define KBD_KEY_PAGEUP 0xF8u
#define KBD_KEY_PAGEDOWN 0xF7u
#define KBD_KEY_END    0xF5u
#define KBD_KEY_HOME   0xF6u
int  mouse_get_x(void);
int  mouse_get_y(void);
uint8_t mouse_get_buttons(void);               /* bit0=左, bit1=右, bit2=中 */
uint32_t mouse_press_tick64(void);             /* 最近一次左键按下包到达的 tick（与 ticks64 同域） */
bool kbd_ctrl_pressed(void);
bool kbd_shift_pressed(void);

/* ==================== vfs64 常量 + 纯函数（kernel/vfs64.h） ==================== */
#define VFS64_BLOCK_BYTES      512u
#define VFS64_NAME_MAX         31u
#define VFS64_DIRECT_BLOCKS    4u
#define VFS64_INDIRECT_PTRS    128u
#define VFS64_DIND_CHILDREN    128u
#define VFS64_L2_FIRST_BLOCK   (VFS64_DIRECT_BLOCKS + VFS64_INDIRECT_PTRS)
#define VFS64_L3_FIRST_BLOCK   (VFS64_L2_FIRST_BLOCK + VFS64_DIND_CHILDREN * VFS64_INDIRECT_PTRS)
#define VFS64_PATH_MAX         128u
#define VFS64_PATH_DEPTH_MAX   16u
#define VFS64_LS_NAME_BUF      32u
#define VFS64_SLOT_MAX         4u
#define VFS64_MAX_FILE_BLOCKS  1048576u
#define VFS64_MAX_FILE_BYTES   (VFS64_MAX_FILE_BLOCKS * VFS64_BLOCK_BYTES)
#define VFS64_EACCES           13

#define VFS64_TYPE_FREE        0u
#define VFS64_TYPE_FILE        1u
#define VFS64_TYPE_DIR         2u
#define VFS64_TYPE_LINK        3u

#define VFS64_KIND_NONE        0u
#define VFS64_KIND_FILE        1u
#define VFS64_KIND_DIR         2u
#define VFS64_KIND_VAP         3u
#define VFS64_KIND_ELF         4u
#define VFS64_KIND_TEXT        5u
#define VFS64_KIND_BIN         6u
#define VFS64_KIND_MAX         6u

#define VFS64_S_IFMT           0170000u
#define VFS64_S_IFREG          0100000u
#define VFS64_S_IFDIR          0040000u
#define VFS64_S_IFLNK          0120000u

uint32_t vfs64_blocks_for_bytes64(uint32_t bytes);
uint32_t vfs64_pack_time64(int year, int month, int day, int hour, int minute, int second);
void     vfs64_time_str64(uint32_t packed, char* ymd, int ymd_cap, char* hms, int hms_cap);
uint32_t vfs64_kind_by_name64(uint32_t type, const char* name, uint32_t name_len);
const char* vfs64_kind_str64(uint32_t kind);

/* ==================== fat64（kernel/fat64.h:125-129） ==================== */
#define FAT64_NAME_MAX    256
#define FAT64_CHAIN_MAX   (1u << 20)
#define FAT64_VOL_MAX     4
/* U 盘 FAT32 的「就地覆盖写」三段式：ring-3 没有 fat64 通道 -> 恒失败（见 explorer_rt.c） */
int fat64_ow_begin64(int vol, const char* path, uint32_t len);
int fat64_ow_write64(int vol, uint32_t off, const void* data, uint32_t len, uint32_t* out_done);
int fat64_ow_commit64(int vol, int ok);

/* ==================== fs64（kernel/fs64.h:29-164） ==================== */
#define FS64_VOL_FAT_BASE ((int)VFS64_SLOT_MAX)                    /* 4 */
#define FS64_VOL_ISO_BASE (FS64_VOL_FAT_BASE + FAT64_VOL_MAX)      /* 8 */
#define FS64_VOL_EXT4_BASE (FS64_VOL_ISO_BASE + 1)                 /* 9 */
#define FS64_VOL_MAX      (FS64_VOL_EXT4_BASE + 1)                 /* 10 */
#define FS64_VOL_NONE     (-1)
#define FS64_NAME_MAX     FAT64_NAME_MAX                           /* 256 */
#define FS64_EROFS        30

#define FS64_KIND_NONE     0u
#define FS64_KIND_VIMTUFS2 1u
#define FS64_KIND_FAT32    2u
#define FS64_KIND_ISO9660  3u
#define FS64_KIND_EXT4R    4u

struct Fs64Stat64 {
    uint32_t type;
    uint32_t size;
    uint32_t mtime;
    uint32_t kind;
    uint32_t attr;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;
};
typedef struct Fs64Stat64 Fs64Stat64;

struct Fs64Dirent64 {
    char     name[FS64_NAME_MAX];
    uint32_t index;
    uint32_t type;
    uint32_t size;
    uint32_t mtime;
    uint32_t kind;
    uint32_t attr;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;
};
typedef struct Fs64Dirent64 Fs64Dirent64;

int fs64_current_vol64(void);
int fs64_is_readonly64(int vol);
int fs64_list64(int vol, const char* path, Fs64Dirent64* out, int max, uint32_t* cursor);
int fs64_stat64(int vol, const char* path, Fs64Stat64* out);
int fs64_read64(int vol, const char* path, void* buf, int max);
int fs64_read_range64(int vol, const char* path, uint32_t off, void* buf, uint32_t len, uint32_t* out_got);
int fs64_write_at64(int vol, const char* path, uint32_t off, const void* buf, uint32_t len);
int fs64_create64(int vol, const char* path);
int fs64_mkdir64(int vol, const char* path);
int fs64_unlink64(int vol, const char* path);
int fs64_rmdir64(int vol, const char* path);
int fs64_rename64(int vol, const char* old_path, const char* new_name);
int fs64_rename_to64(int vol, const char* old_path, const char* new_path);
int fs64_free64(int vol, uint32_t* free_blocks, uint32_t* free_bytes, uint32_t* total_blocks);

/* ==================== drive64（kernel/drive64.h:55-124） ==================== */
#define DRV64_MAX_ENTRIES 24u
#define DRV64_NAME_MAX    40u
#define DRV64_FS_MAX      16u

#define DRV64_FS_UNKNOWN     0u
#define DRV64_FS_VIMTUFS2    1u
#define DRV64_FS_FAT32       2u
#define DRV64_FS_FAT12_16    3u
#define DRV64_FS_ISO9660     4u
#define DRV64_FS_EXT4        5u

#define DRV64_SKIP_NONE    0u
#define DRV64_SKIP_ESP     1u
#define DRV64_SKIP_NOFS    2u
#define DRV64_SKIP_NOSLOT  3u
#define DRV64_SLOT_NONE    0xFFu

struct DriveInfo64 {
    bool     present;
    char     letter;
    char     name[DRV64_NAME_MAX];
    char     fs[DRV64_FS_MAX];
    int      disk;
    int      part;
    uint32_t start_lba;
    uint32_t sectors;
    uint64_t total_kb;
    uint64_t free_kb;
    bool     total_known;
    bool     free_known;
    bool     browsable;
    bool     system;
    bool     readonly;
    uint8_t  usb_rw;
    uint32_t vol_version;
    uint8_t  fskind;
    uint8_t  skip;
    uint8_t  slot;
    uint8_t  fatvol;
    int      vol;
};
typedef struct DriveInfo64 DriveInfo64;

int  drive64_scan64(void);
int  drive64_info64(int i, DriveInfo64* out);
int  drive64_by_letter64(char letter);
int  drive64_activate_letter64(char letter);
char drive64_current_letter64(void);

/* ==================== trash64（kernel/trash64.h:40-87） ==================== */
#define TRASH64_DIR       "/Recycle"
#define TRASH64_META_DIR  "/Recycle/.meta"
#define TRASH64_META_EXT  ".txt"
#define TRASH64_NAME_MAX  (FS64_NAME_MAX)
#define TRASH64_MAX_DEPTH 4
#define TRASH64_MAX_NODES 96
#define TRASH64_LIST_MAX  64
#define TRASH64_RO_NAME   ".meta"

int trash64_init64(int vol);
int trash64_put64(int vol, const char* path, char* out_name, int cap);
int trash64_restore64(int vol, const char* name, const char** why);
int trash64_purge64(int vol, const char* name, int* files, int* dirs, const char** why);
int trash64_empty64(int vol, int* fail);
int trash64_orig_of64(int vol, const char* name, char* out, int cap);

/* ==================== app64 / cfg64 / proc64 / session64 / startmenu64 / notepad64 / desktopops64 ==================== */
int  app64_launch64(const char* path);
int  app64_run_any64(const char* path);

int  cfg64_explorer_show_system64(void);
void cfg64_set_explorer_show_system64(int on);

int  proc64_isolate64(void);
int  proc64_create64(const char* name, int ppid);
int  proc64_start_elf64_argv64(int pid, const char* path, const char* const* argv, uint32_t argc);
int  proc64_find64(int pid);
void proc64_destroy64(int pid);

#define SESS64_APPS_MAX    10
#define SESS64_APP_ID_MAX  10
bool        session64_app_ok64(int app_id);
const char* session64_app_name64(int app_id);

bool startmenu64_is_open64(void);

int  notepad64_open64(const char* path);

int  desktopops64_add_file64(const char* path, int is_dir, int sx, int sy, char letter, const char* why);

/* ==================== explorer64 自身的公共入口（kernel/explorer64.h 的原声明；签名照定义） ==================== */
void explorer64_open64(void);
void explorer64_reset64(void);
Window* explorer64_window64(void);
void explorer64_open_trash64(void);
void explorer64_open_path64(const char* path, char letter);
int  explorer64_copy_file64(int svol, const char* sp, int dvol, const char* dp, int* why_out);
void explorer64_fmt_bytes64(uint64_t bytes, char* out, int cap);
void explorer64_drag_paint64(void);
int  explorer64_drag_active64(void);
void explorer64_drag_rect64(int* x, int* y, int* w, int* h);
int  explorer64_show_system64(void);
void explorer64_set_show_system64(int on, const char* why);
void explorer64_rescan64(const char* why);
int  explorer64_selftest64(void);

/* explorer_rt.c 里的泵（explorer_main.c 调它；explorer.c 自身不调） */
int explorer64_rt_loop(void);

#endif /* VIMTU64_EXPLORER_K64_H */
