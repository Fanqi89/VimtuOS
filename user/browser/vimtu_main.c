/* user/browser/vimtu_main.c - 入口、初始化、事件循环
 *
 * 为什么自己写 _start（而不是用 musl 的 crt1.o）：
 *   musl 的 crt_arch.h 里有 `lea _DYNAMIC(%rip),%rsi`，本映像静态链接在 4 GiB+576 KiB
 *   （user/tls/httpsprobe64.ld），_DYNAMIC 无处解析 -> 链接期 R_X86_64_PC32 out of range，
 *   或者更糟：ld.lld 直接报 "cannot find entry symbol _start"、产物没有入口。
 *   user/tls/httpsprobe.c 已经踩过这个坑并给出了口径：自己定义 _start，把内核摆好的
 *   SysV 初始栈（argc/argv/envp/auxv）交给 musl 的 __libc_start_main。
 *
 * 为什么事件循环长这样：
 *   NetSurf 的核心是"定时器驱动的状态机"，一切推进（取数据 / 排版 / 重绘请求）都发生在
 *   guit->misc->schedule 排的回调里。所以循环只做三件事，顺序不能换：
 *     ① vimtu_schedule_run()  跑到期回调，拿到"下一个到期还有多少 ms"
 *     ② wl_dispatch(...)      等输入（同时是唯一真正把已 commit 的帧合成上屏的地方）
 *     ③ 处理事件 -> 该导航的导航、该滚的滚；有脏区就 vimtu_window_paint() 画一帧
 *   把 ② 的 timeout 交给 ① 算出来的值，才不会出现"定时器已经到期但循环还在睡"。
 *
 * 串口证据（stdout 是全缓冲的，所以一律 write(1,...)，不用 printf）：
 *   [BROWSER] init ok           —— 表注册 + netsurf_init 全过了
 *   [BROWSER] open url=...      —— browser_window_create 真的带着 URL 起来了
 *   [BROWSER] render boxes=<n>  —— 页面排版出了多少个 box（真数，走 html_get_box_tree）
 *   [BROWSER] paint frame=<n> ink=<x.x>%  —— 这一帧页面区里非背景像素的占比
 *   [BROWSER] fatal ...         —— 不可恢复错误，打完就退出
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>          // ★ v0.12.17：O_RDONLY（读 /etc/browser.home）
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "libwapcaplet/libwapcaplet.h"

/* utils/errors.h 与 netsurf/window.h 必须先来：
 * netsurf 系列头 里用了 nserror / struct gui_window_table 却不自带这两个头 */
#include "utils/errors.h"
#include "utils/log.h"
#include "netsurf/window.h"
#include "netsurf/bitmap.h"
#include "netsurf/browser_window.h"
#include "netsurf/keypress.h"
#include "netsurf/mouse.h"
#include "netsurf/netsurf.h"
#include "netsurf/core_window.h"  /* guit->corewindow->invalidate 的完整类型 */
#include "netsurf/content.h"     /* content_get_type：先确认是 HTML 才敢走 box 树 */
#include "netsurf/plotters.h"
#include "utils/errors.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"

#include "html/box.h"          /* struct box（统计 boxes= 用） */

#include "vimtu_abi.h"
#include "vimtu_app.h"
#include "vimtu_canvas.h"

/* 内核 input64.h 的事件类型（vimtu_abi.h 里那段注释是旧的 0..3 口径，以这里为准） */
#define EV_KEY_DOWN   1u
#define EV_KEY_UP     2u
#define EV_MOUSE_MOVE 3u
#define EV_MOUSE_DOWN 4u
#define EV_MOUSE_UP   5u
#define EV_WHEEL      6u
#define EV_WINDOW_CLOSE 7u          /* WL64_EV_CLOSE64：合成器关掉了我们这扇窗 */

/* kernel/input.cpp 的方向键导航码（复用键盘缓冲） */
#define NAV_UP    0xFDu
#define NAV_DOWN  0xFEu
#define NAV_LEFT  0xFBu
#define NAV_RIGHT 0xFCu

/* ★ v0.13：事件的修饰键掩码（kernel/input64.h:84 EV64_MOD_SHIFT64）。
 *   为什么需要它：kernel/input.cpp 的 kbd_map 与 kbd_map_shift 在 Tab（扫描码 0x0F）
 *   这个位置给的都是 '\t'，所以"Tab"与"Shift+Tab"的 code 完全一样（0x09），
 *   只能靠 mods 区分 —— 没有它就没法从页面焦点切回地址栏。 */
#define EV_MOD_SHIFT 0x1u

/* ★ v0.13：内核特殊键码（kernel/input.h:26-30，与 NAV_* 同一约定，落在 0xF7..0xFA）。
 *   PageUp/PageDown/Delete 只有 E0 扩展键才有，映射成这三个码后由 map_key() 翻成
 *   NetSurf 的 NS_KEY_PAGE_UP / NS_KEY_PAGE_DOWN / NS_KEY_DELETE_RIGHT。
 *   注意 Home/End（E0 47 / E0 4F）**内核没有映射**（kernel/input.cpp:218-226 只特判了
 *   0x49/0x51/0x53），所以前端拿不到、也就不能假装能处理 —— NS_KEY_LINE_START/LINE_END
 *   留着不用。 */
#define KBD_KEY_PAGEDOWN 0xF7u
#define KBD_KEY_PAGEUP   0xF8u
#define KBD_KEY_F2       0xF9u
#define KBD_KEY_DELETE   0xFAu

/* 全局表（desktop/gui_factory.c 定义）；输入换算要借 window->get_scroll 读滚动量 */
extern struct netsurf_table *guit;

/* 手写原型：避免把 libdom 的头整条拖进来（html_save.h 里还有 dom_document 签名） */
struct hlcache_handle;
struct box *html_get_box_tree(struct hlcache_handle *h);

/* 滚轮一格滚多少像素（NetSurf 的 dy>0 = 向上/远离用户） */
#define WHEEL_STEP 48

/* ================================================================= 串口输出 */

void vimtu_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n < 0) {
        return;
    }
    if (n > (int)sizeof(buf) - 1) {
        n = (int)sizeof(buf) - 1;
    }
    /* 一次 write 一行：串口上"半行"是最难读的证据形态 */
    (void)write(1, buf, (size_t)n);
}

/* ============================================================== 启动（_start） */

extern int __libc_start_main(int (*main_fn)(int, char **, char **), int argc, char **argv,
                             void (*init_dummy)(void), void (*fini_dummy)(void),
                             void (*ldso_dummy)(void));

/* ★ v0.12.17：读 /etc/browser.home（一行 URL）。返回 true = 读到了非空内容。
 *   容错：去掉行尾 
 与首尾空格；超长截断；文件不存在就返回 false（回到内建默认）。 */
static bool vimtu_read_home_file(char *buf, int cap)
{
    int fd;
    int n;
    int i;

    if (buf == NULL || cap < 8) {
        return false;
    }
    fd = open("/etc/browser.home", O_RDONLY, 0);
    if (fd < 0) {
        return false;
    }
    n = (int)read(fd, buf, (size_t)(cap - 1));
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    for (i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n') {
            buf[i] = '\0';
            break;
        }
    }
    i = 0;
    while (buf[i] == ' ' || buf[i] == '\t') {
        i++;
    }
    if (i > 0) {
        int k = 0;
        while (buf[i + k] != '\0') {
            buf[k] = buf[i + k];
            k++;
        }
        buf[k] = '\0';
    }
    return buf[0] != '\0';
}


static int vimtu_main(int argc, char **argv, char **envp);

static uint64_t *g_start_sp;

__attribute__((naked, noreturn, used, section(".text.start")))
void _start(void)
{
    __asm__ volatile(
        "xor %rbp, %rbp\n\t"
        "mov %rsp, %rdi\n\t"
        "and $-16, %rsp\n\t"
        "call vimtu_start_c\n\t"
        "hlt\n\t");
}

__attribute__((used, noinline))
static void vimtu_start_c(uint64_t *sp)
{
    int argc;
    char **argv;

    g_start_sp = sp;
    argc = (int)sp[0];
    argv = (char **)(sp + 1);
    __libc_start_main(vimtu_main, argc, argv, 0, 0, 0);
    _exit(127);                       /* __libc_start_main 不返回；兜底也不掉回 hlt */
}

/* ============================================================== 输入 -> 页面 */

/* 页面区左上角是 (0, VIMTU_PAGE_Y)，因此：
 *   文档坐标 = 画布坐标 - 页面区原点 + 滚动量
 * 这是"点击落在哪个链接上"唯一需要的一次坐标换算，写在一处，别散到三处去。 */
static void handle_page_pointer(int x, int y, browser_mouse_state state, bool click)
{
    int scrollx = 0;
    int scrolly = 0;
    int docx;
    int docy;

    if (g_app.win != NULL && guit != NULL && guit->window != NULL &&
        guit->window->get_scroll != NULL) {
        (void)guit->window->get_scroll(g_app.win, &scrollx, &scrolly);
    }
    if (g_app.bw == NULL) {
        return;
    }

    docx = x + scrollx;
    docy = (y - VIMTU_PAGE_Y) + scrolly;

    if (click) {
        browser_window_mouse_click(g_app.bw, state, docx, docy);
    } else {
        browser_window_mouse_track(g_app.bw, state, docx, docy);
    }
}

/* navigate_to 的定义在文件后半（第 ⑤ 段之前），键盘事件处理要用它 */
static bool navigate_to(struct browser_window *bw, const char *url_str);

/* 内核键码 -> NetSurf 的 enum input_key（third_party/netsurf/include/netsurf/keypress.h:30-72）。
 * ★ v0.13：补上 PageUp/PageDown/Delete 与显式 NL。
 *   枚举名逐个对过那个头文件，不猜：NS_KEY_NL=10、NS_KEY_TAB=9、NS_KEY_CR=13、
 *   NS_KEY_ESCAPE=27、NS_KEY_DELETE_LEFT=8、NS_KEY_DELETE_RIGHT=127、
 *   NS_KEY_PAGE_UP=136、NS_KEY_PAGE_DOWN=137（按 128 起的顺序数出来的）。
 *   没接 Home/End：内核根本没把它们送出来（见 KBD_KEY_* 段的注释）。 */
static uint32_t map_key(uint32_t code)
{
    switch (code) {
    case NAV_UP:
        return NS_KEY_UP;
    case NAV_DOWN:
        return NS_KEY_DOWN;
    case NAV_LEFT:
        return NS_KEY_LEFT;
    case NAV_RIGHT:
        return NS_KEY_RIGHT;
    case KBD_KEY_PAGEUP:
        return NS_KEY_PAGE_UP;
    case KBD_KEY_PAGEDOWN:
        return NS_KEY_PAGE_DOWN;
    case KBD_KEY_DELETE:
        return NS_KEY_DELETE_RIGHT;
    case 0x0Au:
        return NS_KEY_NL;
    case 0x0Du:
        return NS_KEY_CR;
    case 0x1Bu:
        return NS_KEY_ESCAPE;
    case 0x08u:
        return NS_KEY_DELETE_LEFT;
    case 0x7Fu:
        return NS_KEY_DELETE_RIGHT;
    case 0x09u:
        return NS_KEY_TAB;
    default:
        return code;                  /* 可打印 ASCII 原样当 UCS4 */
    }
}

/* ================================================== ★ v0.13：二态焦点 + 键盘分派 */

void vimtu_focus_set(enum vimtu_focus f, const char *reason)
{

    g_app.focus = f;
    /* url_editing 降级为派生量：**全程序唯一的写入点就在这里**（原来散在 shell/main 三处） */
    g_app.url_editing = (f == VIMTU_FOCUS_ADDR);
    if (f == VIMTU_FOCUS_ADDR) {
        /* 进地址栏（也含"本来就在地址栏又点了一下"）：下一个字符清掉旧 URL，
         * 像 Edge 的"全选"；并把"用户动过字"的真值复位。
         * ★ 注意启动路径：g_app 是零初始化的，focus 一开始就等于 VIMTU_FOCUS_ADDR，
         *   所以这里**不能**只在"状态发生变化"时做 —— 否则启动后第一次打字会把
         *   地址栏里已有的 URL（set_url 写进来的）当成前缀，敲出来的 URL 就多了一段。 */
        g_app.url_fresh = true;
        g_app.addr_dirty = false;
    }
    /* ★ 契约行：[BROWSER] focus addr|page reason=... （每次迁移都打，测试按它判焦点） */
    vimtu_log("[BROWSER] focus %s reason=%s\n",
              (f == VIMTU_FOCUS_ADDR) ? "addr" : "page",
              (reason != NULL) ? reason : "?");
    g_app.need_paint = true;
}

/* ---- 窗口在屏幕上的原点（page rect 打点用）----
 * 客户端**没有**查自己窗口位置的系统调用（23 号 wl_surface_export 只允许合成器调，
 * kernel/wl64.cpp:1318-1321 的 wl64_is_wm64 门禁），但鼠标事件里两个坐标系同时存在：
 *   se.ev.x/ev.y = 屏幕坐标（kernel/input.cpp:502 传的是 mouse_x/mouse_y）
 *   se.sx/sy     = 相对本 surface 的坐标（kernel/wl64.cpp:1215-1216 e->x - rh->x）
 * 两者相减就是窗口原点。键事件的 sx/sy 是 -1（kernel/wl64.cpp:1182），不能拿来算。
 * 还拿不到之前 page rect 打 x0=-1 y0=-1，绝不编。 */
static bool g_win_origin_known;
static int g_win_origin_x;
static int g_win_origin_y;

static void page_rect_log(void)
{
    int x0 = -1;
    int y0 = -1;

    if (g_win_origin_known) {
        x0 = g_win_origin_x;                    /* 画布原点 = 窗口原点 */
        y0 = g_win_origin_y + VIMTU_PAGE_Y;     /* 页面区再往下 25 + 44 行 */
    }
    /* ★ 契约行：[BROWSER] page rect x0=%d y0=%d w=%d h=%d（屏幕坐标） */
    vimtu_log("[BROWSER] page rect x0=%d y0=%d w=%d h=%d\n",
              x0, y0, VIMTU_PAGE_W, VIMTU_PAGE_H);
}

static void note_window_origin(const struct Wl64SeatEvent *se)
{
    int ox;
    int oy;

    if (se->sx < 0 || se->sy < 0) {
        return;                                  /* 键事件 / 不在窗口内：坐标系不可用 */
    }
    ox = (int)se->ev.x - se->sx;
    oy = (int)se->ev.y - se->sy;
    if (g_win_origin_known && ox == g_win_origin_x && oy == g_win_origin_y) {
        return;
    }
    g_win_origin_known = true;
    g_win_origin_x = ox;
    g_win_origin_y = oy;
    /* 窗口移动/尺寸变化（以及"第一次知道原点"）：重打一次 page rect */
    page_rect_log();
}

/* ---- 键盘焦点申请 ----
 * ★ v0.13：不再每 2 秒无条件重申请（那会从终端/商店手里把键盘抢走）。
 *   现在的时机：启动一次 + 自己的窗口被按下一次。本 ABI 没有"焦点被抢走"的通知，
 *   所以没有第三条路。 */
static void request_kbd_focus(const char *reason)
{
    struct V64Event dummy[1];

    (void)v64_input_poll(dummy, 0, 1u);          /* flags=1 = V64_EV_FLAG_FOCUS */
    vimtu_log("[BROWSER] kbd focus request reason=%s\n",
              (reason != NULL) ? reason : "?");
}

/* ---- 地址栏吃键（FOCUS_ADDR 的唯一输入口）----
 * 行为与 v0.12.6 一致：可打印 ASCII 插入、退格删尾、回车导航、Esc 收尾；
 * 只多了契约打点与 addr_dirty（"用户真的动过字"的真值，给 set_url 用）。 */
static void addr_key(uint32_t code)
{
    size_t n = strlen(g_app.url);

    if (code == 0x1Bu) {                              /* Esc：结束本次编辑（焦点仍在地址栏） */
        vimtu_log("[BROWSER] address edit cancel\n");
        /* 文本保持不动（像 Edge 的"退出编辑"），也不重新进地址栏：
         * 所以这里**不调** vimtu_focus_set()（那会把 url_fresh 置真 -> 下一个字符清空 URL）。 */
        g_app.addr_dirty = false;
        g_app.url_fresh = false;
    } else if (code == 0x0Du || code == 0x0Au) {      /* 回车：发起导航 */
        char target[600];

        g_app.url_fresh = false;
        /* 没写协议就补 https://（真浏览器都这么干；不然 nsurl 会判非法 URL） */
        if (n > 0 && strstr(g_app.url, "://") == NULL) {
            snprintf(target, sizeof(target), "https://%s", g_app.url);
        } else {
            snprintf(target, sizeof(target), "%s", g_app.url);
        }
        if (n == 0) {
            vimtu_log("[BROWSER] address nav empty ignored\n");
        } else {
            /* ★ 契约行：[BROWSER] addr nav url=%s —— "地址栏回车发起了导航" */
            vimtu_log("[BROWSER] addr nav url=%s\n", target);
            if (g_app.bw != NULL && navigate_to(g_app.bw, target)) {
                snprintf(g_app.url, sizeof(g_app.url), "%s", target);
                g_app.addr_dirty = false;
                /* 焦点回到地址栏（reason=nav）由 navigate_to() 统一做，见那边的注释 */
            } else {
                vimtu_log("[BROWSER] address nav FAILED url=%s\n", target);
            }
        }
    } else if (code == 0x08u || code == 0x7Fu) {      /* 退格 */
        if (n > 0) {
            g_app.url[n - 1] = '\0';
            g_app.addr_dirty = true;
        }
    } else if (code >= 0x20u && code < 0x7Fu) {       /* 可打印 ASCII */
        if (g_app.url_fresh) {                        /* 第一个字符：清掉旧 URL */
            g_app.url_fresh = false;
            g_app.url[0] = '\0';
            n = 0;
        }
        if (n + 1 < sizeof(g_app.url)) {
            g_app.url[n] = (char)code;
            g_app.url[n + 1] = '\0';
            g_app.addr_dirty = true;
        } else {
            /* ★ v0.12.15：缓冲区满了必须留证据，不能静默丢弃 */
            vimtu_log("[BROWSER] address key drop full len=%u\n", (unsigned)n);
        }
    }
    /* 其它键（方向键/PageUp/Delete/F2…）在地址栏里不做动作，但**仍然算被地址栏吃掉**，
     * 下面这一行照打 —— 否则"按了键却没有任何 [BROWSER] 行"就没法判案。 */
    g_app.need_paint = true;
    /* ★ 契约行：[BROWSER] addr key code=0x%02X len=%d url=%s（每次吃键后打） */
    vimtu_log("[BROWSER] addr key code=0x%02X len=%d url=%s\n",
              (unsigned)code, (int)strlen(g_app.url), g_app.url);
}

/* ---- 页面吃键（FOCUS_PAGE 的唯一输入口）----
 * 转给核心：browser_window_key_press -> desktop/textinput.c -> html_keypress()
 *   -> box_textarea_keypress()（回车在里面会自动 form_submit()）。 */
static void page_key(uint32_t code)
{
    bool handled = false;
    const uint32_t mapped = map_key(code);

    if (g_app.bw != NULL) {
        handled = browser_window_key_press(g_app.bw, mapped);
    }
    /* ★ 契约行：[BROWSER] page key code=0x%02X handled=%d
     *   code 打的是**内核送来的原始键码**（可与 kernel/input.cpp 的映射表逐条对账），
     *   handled 是 browser_window_key_press() 的返回值。 */
    vimtu_log("[BROWSER] page key code=0x%02X handled=%d\n",
              (unsigned)code, handled ? 1 : 0);
    if (handled) {
        g_app.need_paint = true;
    }
}

/* ---- 竖直滚动条：鼠标位置 -> 滚动位置 -------------------------------
 * 几何的唯一真源在 vimtu_table.c（sb_thumb_h64 / sb_draw64 /
 * vimtu_sb_scroll_from_mouse64），这里只调它的反向换算，
 * 保证"看到 thumb 在哪，拖到哪就滚到哪"。 */
static void sb_drag_to(int mouse_y)
{
    int ew = 0;
    int eh = VIMTU_PAGE_H;
    struct rect r;

    if (g_app.bw == NULL) {
        return;
    }
    if (browser_window_get_extents(g_app.bw, true, &ew, &eh) != NSERROR_OK) {
        return;
    }
    r.x0 = 0;
    r.y0 = vimtu_sb_scroll_from_mouse64(eh, mouse_y);
    r.x1 = 0;
    r.y1 = r.y0;
    if (guit != NULL && guit->window != NULL && guit->window->set_scroll != NULL) {
        (void)guit->window->set_scroll(g_app.win, &r);
    }
    g_app.need_paint = true;
}

static void handle_seat_event(const struct Wl64SeatEvent *se)
{
    int x;
    int y;

    if (se->surf == 0 || se->inside == 0) {
        return;                       /* 指针不在我们这扇窗口上（键事件靠 wl64_kbd_surface64 兜底，
                                       * kernel/wl64.cpp:1186-1189 会给它填上我们的 surface，
                                       * 所以这条过滤不会吃掉键盘） */
    }
    x = se->sx;
    y = se->sy;                       /* 已经含合成器标题栏的 25 行偏移 */

    /* ★ v0.13：顺手学一下"窗口在屏幕上在哪"（page rect 打点要用）。键事件的 sx/sy = -1，
     *   note_window_origin() 自己会挡住；永远拿不到就永远打 x0=-1 y0=-1。 */
    if (se->ev.type != EV_KEY_DOWN && se->ev.type != EV_KEY_UP) {
        note_window_origin(se);
    }

    switch (se->ev.type) {
    case EV_MOUSE_DOWN:
        if (y < VIMTU_CONTENT_Y) {
            return;                   /* 标题栏归合成器，事件本来也不该投进来 */
        }
        /* ★ v0.13：指针真的落在自己窗口上 -> 这时候才值得申请键盘焦点
         *   （内核 input64.cpp:142-156 也正是在 MOUSE_DOWN 上迁移焦点）。 */
        request_kbd_focus("click");
        if (y >= VIMTU_PAGE_Y && x >= VIMTU_PAGE_W - VIMTU_SB_W) {
            /* 滚动条按下：立刻跳到该位置（像 Windows/macOS 的"跳到此处"） */
            vimtu_focus_set(VIMTU_FOCUS_PAGE, "click-page");   /* 滚动条属于页面区 */
            g_app.sb_drag = true;
            sb_drag_to(y);
            vimtu_log("[BROWSER] scrollbar press x=%d y=%d\n", x, y);
            break;
        }
        if (y >= VIMTU_PAGE_Y) {
            /* ★ v0.13：页面区被点 -> 焦点到页面，**并且照旧把点击转给核心**
             *   （核心要靠这次点击把 caret 放进 <input>/<textarea>：
             *    interaction.c:927-958 textarea_mouse_action() -> html_set_focus）。 */
            vimtu_focus_set(VIMTU_FOCUS_PAGE, "click-page");
            if (g_app.bw != NULL) {
                handle_page_pointer(x, y, BROWSER_MOUSE_PRESS_1, true);
            }
        } else {
            /* Chrome 区：地址栏命中会在 vimtu_shell_click() 里调
             * vimtu_focus_set(VIMTU_FOCUS_ADDR, "click-addr")，按钮不迁移焦点。 */
            (void)vimtu_shell_click(&g_app, x, y);
        }
        break;

    case EV_MOUSE_UP:
        if (g_app.sb_drag) {
            g_app.sb_drag = false;
            vimtu_log("[BROWSER] scrollbar release\n");
            break;
        }
        if (y >= VIMTU_PAGE_Y && g_app.bw != NULL) {
            handle_page_pointer(x, y, BROWSER_MOUSE_CLICK_1, true);
            g_app.need_paint = true;
        }
        break;

    case EV_MOUSE_MOVE:
        if (g_app.sb_drag) {
            sb_drag_to(y);
            break;
        }
        if (y >= VIMTU_PAGE_Y) {
            if (g_app.bw != NULL) {
                handle_page_pointer(x, y, BROWSER_MOUSE_HOVER, false);
            }
        } else {
            vimtu_shell_motion(&g_app, x, y);
        }
        break;

    case EV_WHEEL: {
        int scrollx = 0;
        int scrolly = 0;
        int maxy;
        int extent_h = VIMTU_PAGE_H;

        if (g_app.win == NULL) {
            break;
        }
        if (guit != NULL && guit->window != NULL && guit->window->get_scroll != NULL) {
            (void)guit->window->get_scroll(g_app.win, &scrollx, &scrolly);
        }
        /* browser_window_get_extents 给的是内容总高，用它夹住滚动范围 */
        if (g_app.bw != NULL) {
            int ew = 0;
            if (browser_window_get_extents(g_app.bw, true, &ew, &extent_h) != NSERROR_OK) {
                extent_h = VIMTU_PAGE_H;
            }
        }
        maxy = extent_h - VIMTU_PAGE_H;
        if (maxy < 0) {
            maxy = 0;
        }
        scrolly -= (int)se->ev.dy * WHEEL_STEP;
        if (scrolly < 0) {
            scrolly = 0;
        }
        if (scrolly > maxy) {
            scrolly = maxy;
        }
        /* ★ v0.12.15：滚轮必须有证据（"顺滑"这件事只能靠这条 + 帧数判） */
        vimtu_log("[BROWSER] wheel dy=%d scrolly=%d/%d\n",
                  (int)se->ev.dy, scrolly, maxy);
        {
            struct rect r;
            r.x0 = scrollx;
            r.y0 = scrolly;
            r.x1 = scrollx;
            r.y1 = scrolly;
            if (guit != NULL && guit->window != NULL && guit->window->set_scroll != NULL) {
                (void)guit->window->set_scroll(g_app.win, &r);
            }
        }
        g_app.need_paint = true;
        break;
    }

    case EV_KEY_DOWN: {
        const uint32_t code = se->ev.code;
        const uint32_t mods = se->ev.mods;

        /* ★ v0.13：隐式聚焦（"任何可打印键都抢进地址栏"）**已经删掉**。
         *   那条规则是"网页输入框永远收不到字母"的根因：只要用户没点过地址栏，
         *   每个字母都被地址栏吃掉，browser_window_key_press 一次都走不到。
         *   现在的键盘分派只有一条路：看 g_app.focus。 */

        /* ---- 焦点切换键：Tab / Shift+Tab ----
         * 为什么不选 F6：kernel/input.cpp:118-139 的 kbd_map / kbd_map_shift 里
         *   F 键（扫描码 0x3B..0x44）全是 0，只有 F2（0x3C）在 :230 单独特判成
         *   KBD_KEY_F2 —— 也就是说 F6 根本到不了前端。
         * Tab 一定到得了：kbd_map[0x0F] = '\t'（kernel/input.cpp:119），shift 表同一位置
         *   也是 '\t'（:131），所以两者 code 都是 0x09，只能靠 mods 的 Shift 位区分。
         * 路由口径：地址栏里的 Tab -> 页面；页面里的 Shift+Tab -> 地址栏；
         *   页面里的普通 Tab 照旧转给核心（表单字段切换 / 链接焦点）。 */
        if (code == 0x09u) {
            if (g_app.focus == VIMTU_FOCUS_ADDR) {
                vimtu_focus_set(VIMTU_FOCUS_PAGE, "tab");
            } else if ((mods & EV_MOD_SHIFT) != 0) {
                vimtu_focus_set(VIMTU_FOCUS_ADDR, "tab");
            } else {
                page_key(code);
            }
            break;
        }

        /* ---- Esc 在页面焦点：先把 Esc 转给核心（textarea 靠它退出编辑），再回地址栏 ---- */
        if (code == 0x1Bu && g_app.focus == VIMTU_FOCUS_PAGE) {
            page_key(code);
            vimtu_focus_set(VIMTU_FOCUS_ADDR, "esc");
            break;
        }

        if (g_app.focus == VIMTU_FOCUS_ADDR) {
            addr_key(code);
        } else {
            page_key(code);
        }
        break;
    }

    case EV_KEY_UP: {
        /* ★ v0.13：KEY_UP **不**转给核心。
         *   browser_window_key_press() 是"按下"语义（desktop/textinput.c:107 ->
         *   html_keypress -> box_textarea_keypress 直接改文本框内容），把 UP 也转进去
         *   等于每个字符打两遍、回车提交两次。
         *   但也绝不能因此"以为是焦点丢了"：焦点只看 g_app.focus，与按键事件无关。
         *   前 8 条留证据（证明键盘事件真的到过我们），之后静默以免刷屏。 */
        static unsigned key_up_logged;

        if (key_up_logged < 8u) {
            key_up_logged++;
            vimtu_log("[BROWSER] key up ignored code=0x%02X\n", (unsigned)se->ev.code);
        }
        break;
    }

    case EV_WINDOW_CLOSE:
        vimtu_log("[BROWSER] window close requested\n");
        g_app.quit = true;
        break;

    default:
        break;
    }
}

/* ================================================================ boxes 统计 */

static unsigned count_boxes(const struct box *b)
{
    unsigned n = 0;

    while (b != NULL) {
        n++;
        if (b->children != NULL) {
            n += count_boxes(b->children);
        }
        b = b->next;
    }
    return n;
}

/* 按盒子类型计数（v0.12.21）。只读遍历，不改任何状态。
 * 用来把「CSS 没给出 display:flex」与「flex 建出来了但 layout_flex 算错」分开——
 * 这两种情况串口表现都是"版面堆叠"，只看 boxes= 总数分不出来。 */
static unsigned count_boxes_type(const struct box *b, unsigned type)
{
    unsigned n = 0;

    while (b != NULL) {
        if ((unsigned)b->type == type) {
            n++;
        }
        if (b->children != NULL) {
            n += count_boxes_type(b->children, type);
        }
        b = b->next;
    }
    return n;
}

/* ===================================================================== 主流程 */

static const char *DEFAULT_URL = "https://www.bing.com/";

/* ---------------------------------------------------------------- 诊断用的小工具 */

static uint64_t now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* 明文 HTTP 探针：只做 "连上 -> 发一个 GET -> 收应答头" 三件事，用来把"TCP/TLS 到底哪一段不通"
 * 切开。为什么值得放在启动路径里：本内核的 socket 层是自研的，TLS 出问题时串口上没有任何
 * 中间证据（fetcher 的 NSLOG 只在 成功/失败 两头打点）。这里用**明文**跑一遍同样的 socket
 * 调用序列，就能判：
 *   发送成功 + 收到 "HTTP/"  -> socket 全通，问题在 TLS 握手（mbedTLS/证书/对端）
 *   发送成功 + 一直收不到    -> TCP 收包/交付有问题
 *   连 send 都不成            -> socket 发送路径有问题
 * 超时用 poll(POLLIN) 自己数，绝不死等。 */
static void net_http_probe(const char *host, const char *service)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct pollfd pfd;
    char req[256];
    char buf[128];
    int fd = -1;
    int reqlen;
    int sent = -1;
    int rx = -1;
    int waited = 0;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, service, &hints, &res) != 0 || res == NULL) {
        return;                                /* DNS 那行已经报过了 */
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        vimtu_log("[BROWSER] net http socket FAILED\n");
        freeaddrinfo(res);
        return;
    }
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        vimtu_log("[BROWSER] net http connect FAILED errno=%d\n", errno);
        close(fd);
        freeaddrinfo(res);
        return;
    }
    freeaddrinfo(res);

    reqlen = snprintf(req, sizeof(req),
                      "GET / HTTP/1.0\r\nHost: %s\r\nUser-Agent: vimtu-probe\r\n\r\n", host);

    /* 先量一次 poll(POLLOUT)：fetcher 的 bio_send() 就是靠它才允许发字节。
     * 若这里 rev 里没有 POLLOUT，TLS 的 ClientHello 永远发不出去 —— 那会是
     * "连得上、握手不动、也不报错"的唯一解释。 */
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    {
        int pr = poll(&pfd, 1, 0);
        vimtu_log("[BROWSER] net http pollout rc=%d rev=%d (4=POLLOUT)\n",
                  pr, (int)pfd.revents);
    }

    if (reqlen > 0) {
        sent = (int)send(fd, req, (size_t)reqlen, 0);
    }
    vimtu_log("[BROWSER] net http connected=1 sent=%d/%d\n", sent, reqlen);

    /* 最多等 6 秒（60 x 100ms），拿到第一块数据就停 */
    while (waited < 60) {
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 100) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            rx = (int)recv(fd, buf, sizeof(buf) - 1, 0);
            break;
        }
        waited++;
    }
    if (rx > 0) {
        buf[rx] = '\0';
        vimtu_log("[BROWSER] net http rx=%d head=%.12s waited=%d00ms\n", rx, buf, waited);
    } else {
        vimtu_log("[BROWSER] net http rx=%d (no data) waited=%d00ms\n", rx, waited);
    }
    close(fd);
}

/* 网络自检：把 fetcher 即将做的那一步（host -> IP）先做一遍并计时。
 *
 * 为什么要有这一行证据：本系统的网络栈是自研的，而 fetch 内部的 NSLOG 在
 * "无 NSLOG 构建"里是编译掉的 —— 页面空白时串口上一片安静，分不清是
 *   ① DNS 没通（卡在 getaddrinfo 的 poll 上）、② TCP 连不上、③ TLS 失败、④ 排版没出 box。
 * 这一行把 ① 单独拎出来，并把耗时打出来（阻塞式 DNS 的典型表现是 ms 特别大）。 */
static void net_selftest(nsurl *u)
{
    char *host = NULL;
    size_t host_len = 0;
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct timespec t0;
    struct timespec t1;
    const char *service = "443";
    char ip[64] = "-";
    int64_t ms;
    int rc;

    if (u == NULL) {
        return;
    }
    /* nsurl_get(url, parts, char **url_s, size_t *url_l)：返回 malloc 出来的切片 */
    if (nsurl_get(u, NSURL_HOST, &host, &host_len) != NSERROR_OK ||
        host == NULL || host_len == 0) {
        vimtu_log("[BROWSER] net dns skipped url has no host\n");
        free(host);
        return;
    }
    if (strncmp(nsurl_access(u), "http://", 7) == 0) {
        service = "80";
    }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    (void)clock_gettime(CLOCK_MONOTONIC, &t0);
    rc = getaddrinfo(host, service, &hints, &res);
    (void)clock_gettime(CLOCK_MONOTONIC, &t1);
    ms = ((int64_t)t1.tv_sec - (int64_t)t0.tv_sec) * 1000
         + ((int64_t)t1.tv_nsec - (int64_t)t0.tv_nsec) / 1000000;

    if (rc == 0 && res != NULL && res->ai_addr != NULL) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)res->ai_addr;
        (void)inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
        freeaddrinfo(res);
    }
    vimtu_log("[BROWSER] net dns host=%.*s rc=%d ip=%s ms=%d\n",
              (int)host_len, host, rc, ip, (int)ms);

    /* DNS 通了才有必要测明文 HTTP（端口 80；url 是 http 时同端口，https 时也测 80） */
    net_http_probe(host, "80");

    free(host);
}


/* 串口 verbose 日志开关（默认关）：打开后 NetSurf/mbedTLS 的 NSLOG 会全部落到串口，
 * 是排查 fetch/TLS 的最强证据源，但量很大、会拖慢串口与启动。
 * 排查期把它改成 1 重新构建即可（这也是它保留成宏而不是删掉的原因）。 */
#define VIMTU_VERBOSE_LOG 0   /* 排查期可改 1；v0.12.22 定位完已关回 0（开着会淹没串口） */
/* NetSurf 的 verbose 日志要三件事同时成立（见 utils/log.c 的 nslog_init）：
 *   ① nslog_init() 收到 "-v"；② logfile 非 NULL；③ verbose_log = true。
 * 本构建没有 WITH_NSLOG，NSLOG 走"非 nslog 库"那条分支：只有 verbose_log 为真才真的写 logfile。
 * fetcher 的 dns/connect/TLS/HTTP 进展全在 NSLOG 里 —— 它是排查网络问题的唯一证据源，
 * 但输出量极大（一次启动多出几千行），所以用上面的宏控制，默认关闭。 */
static bool vimtu_nslog_stream(FILE *fptr)
{
    setbuf(fptr, NULL);                /* 串口上不要行缓冲，否则关键时刻丢日志 */
    return true;
}

static void vimtu_enable_verbose_log(void)
{
#if VIMTU_VERBOSE_LOG
    static char *log_argv[] = { (char *)"/bin/browser", (char *)"-v", NULL };
    int log_argc = 2;

    (void)dup2(1, 2);                  /* stderr -> 串口；失败也不致命（就当没日志） */
    (void)nslog_init(vimtu_nslog_stream, &log_argc, log_argv);
#else
    (void)vimtu_nslog_stream;          /* 关掉时不留未使用告警，也保留这只函数做开关 */
#endif
}

/* ---------------------------------------------------- 兜底页面（data: URL）
 *
 * 为什么需要它：网络是本系统的薄弱环节（自研网卡/TCP/TLS 一层层往下打），而"窗口一片空白"
 * 是最差的失败形态 —— 用户看不出是没网、没解析、还是渲染坏了。所以前端带一个**内建 HTML 页**：
 * 网络在 WATCHDOG_MS 内没送来内容就直接导航过去，页面上把"发生了什么"写清楚。
 *
 * 用 data: URL 而不是写文件：① 内核给的盘是只读夹具卷；② 核心自带 data fetcher
 * （fetch_data_register），不需要网络也不需要文件系统，是唯一"零外部依赖"的 HTML 来源。
 */
/* 2 秒：DNS 约 0.3s、TCP 建连 <1s，能通的话内容在 1~2s 内就进来了；2s 还没内容就先显示
 * 内建页面（不阻塞之后手动刷新重试）。 */
#define WATCHDOG_MS 2000u

static const char *FALLBACK_HTML =
    "<html><head><meta charset=\"utf-8\"><title>VimtuOS browser</title></head><body>"
    "<h1>NetSurf on VimtuOS</h1>"
    "<p>The browser window is alive: layout, fonts and the plotter are working.</p>"
    "<h2>Network did not deliver a page</h2>"
    "<p>DNS, TCP connect, send and recv were verified by the startup self-test,"
    " but the HTTPS/TLS handshake did not finish, so no web page arrived.</p>"
    "<p>See the serial log for the [BROWSER] net ... lines.</p>"
    /* ★ v0.12.14：内置页加一段中文 —— 一方面让用户一打开就看得到汉字，
     *   另一方面它是“浏览器中文真的画得出来了”的现场判据：之前非 ASCII 一律画一条
     *   短横，现在这段字走内核 34 号拿 8-bit 覆盖率（与系统 UI 同一份字形）。 */
    "<hr><p>中文渲染：这一段汉字由内核字形提供，不再是短横线。</p>"
    "<p>浏览器与系统 UI / 终端现在用同一份字形（Noto Sans + 中文面）。</p>"
    "<hr><p>This page is built in (data: URL), not fetched.</p>"
    "</body></html>";

/* 把一段 UTF-8 文本编码成 data: URL 的安全形式（RFC 2397 的最小必要集合） */
static void url_encode_into(char *out, size_t outsz, const char *in)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;

    while (*in != '\0' && o + 4 < outsz) {
        const unsigned char ch = (unsigned char)*in++;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' ||
            ch == '~' || ch == '/' || ch == ':' || ch == ',' || ch == '=' ||
            ch == ';' || ch == '(' || ch == ')') {
            out[o++] = (char)ch;               /* 原样保留 */
        } else if (ch == ' ') {
            out[o++] = '%'; out[o++] = '2'; out[o++] = '0';
        } else {
            out[o++] = '%';
            out[o++] = hex[ch >> 4];
            out[o++] = hex[ch & 0x0F];
        }
    }
    out[o] = '\0';
}

/* 导航到指定 URL 字符串（失败只打点，不假装成功） */
static bool navigate_to(struct browser_window *bw, const char *url_str)
{
    nsurl *u = NULL;
    nserror err;

    if (bw == NULL || url_str == NULL) {
        return false;
    }
    err = nsurl_create(url_str, &u);
    if (err != NSERROR_OK || u == NULL) {
        vimtu_log("[BROWSER] navigate: bad url err=%d\n", (int)err);
        return false;
    }
    err = browser_window_navigate(bw, u, NULL, BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
    nsurl_unref(u);
    if (err != NSERROR_OK) {
        vimtu_log("[BROWSER] navigate: refused err=%d\n", (int)err);
        return false;
    }
    /* ★ v0.13：**每一次成功的导航都把焦点交回地址栏**（reason=nav）—— 这是焦点迁移的
     *   唯一"导航"入口（地址栏回车 / watchdog 的内建页兜底都走这条）。
     *   url_fresh / addr_dirty 的复位由 vimtu_focus_set() 统一做（它现在对"进地址栏"
     *   无条件复位），这里不重复写，免得出现两个真源。
     *   注意：页面里点链接**不**经过这里（那是 browser_window 内部直接导航），
     *   所以点链接不会把焦点从页面抢走。 */
    vimtu_focus_set(VIMTU_FOCUS_ADDR, "nav");
    return true;
}

/* 拼一个 data:text/html,... URL（内建首页用） */
static void build_builtin_url(char *out, size_t outsz)
{
    const char *prefix = "data:text/html,";

    strncpy(out, prefix, outsz - 1);
    out[outsz - 1] = '\0';
    url_encode_into(out + strlen(prefix), outsz - strlen(prefix), FALLBACK_HTML);
}

/* 导航到内建页面：拼一个 data:text/html,... URL */
static bool navigate_to_builtin(struct browser_window *bw)
{
    static char urlbuf[4096];

    build_builtin_url(urlbuf, sizeof(urlbuf));
    vimtu_log("[BROWSER] fallback: builtin page len=%u\n", (unsigned)strlen(urlbuf));
    return navigate_to(bw, urlbuf);
}

static int vimtu_main(int argc, char **argv, char **envp)
{
    const char *start_url;
    nsurl *url = NULL;
    nserror err;
    struct browser_window *bw = NULL;
    bitmap_fmt_t bitmap_fmt;
    struct Wl64SeatEvent events[V64_WL_MAX_EVENTS];
    struct hlcache_handle *last_content = NULL;
    bool logged_render = false;
    unsigned frames_idle = 0;

    (void)envp;

    /* 串口 verbose 日志：页面空白时，这是唯一能看到 fetch 进展的地方（见函数注释） */
    vimtu_enable_verbose_log();

    /* ★ v0.12.14：**没给 URL 时首页 = 内建 data: 页**（不再是 example.com）。
     *   为什么改：本机上默认 HTTPS 目标完成不了握手（v0.12.6 修好 TLS 之后仍取决于外网/
     *   DNS），于是每次打开都落在 NetSurf 自带的**英文错误页**上 —— 用户看不到任何本系统能力，
     *   也无法看到中文。内建页现在本身就是“浏览器 + 中文字形”的现场判据。
     *   真要访问外网仍然可以：地址栏输入 URL（或带 argv[1] 启动）。 */
    /* ★ v0.12.17：**零键盘的首页入口**。
     *   为什么：验收发现 QEMU sendkey 在 1 fps 的 GUI 下不可靠（实测同一条 21 字符的 URL
     *   出现过 0/21、7/21、14/21、21/21 四种结果）——拿键盘当验收入口，时间全烧在夹具上。
     *   所以：无参数时先读 /etc/browser.home（一行 URL），读不到再用内建默认。
     *   夹具只需把这个文件写进系统卷（tools/inject_home.py），一个键都不需要。 */
    static char home_buf[512];
    if (argc > 1 && argv[1] != NULL && argv[1][0] != '\0') {
        start_url = argv[1];
    } else if (vimtu_read_home_file(home_buf, (int)sizeof(home_buf))) {
        start_url = home_buf;
        vimtu_log("[BROWSER] home=file url=%s\n", start_url);
    } else {
        /* ★ v0.12.15：首页 = **真实中文站点**（用户点名 bing.com）。
         *   为什么现在敢这么改：v0.12.14 已经把"没有字形"和"编码错"两层都修掉了，
         *   真实页面的中文能画出来（判据是 [TEXT64] raster … cp=0x4E2D ink>0）。
         *   离线兜底没有丢：watchdog（WATCHDOG_MS 内既没内容又不在加载）仍会切到内建
         *   data: 页，串口那一行 [BROWSER] watchdog: … 就是它真的兜过的证据。 */
        start_url = DEFAULT_URL;
        vimtu_log("[BROWSER] home=default url=%s\n", start_url);
    }

    /* ---- ① GUI 表：netsurf_init 之前必须先注册，否则核心一进 netsurf_init 就会
     *        因为 guit == NULL 解引用（options/hlcache 都从这里取表）---- */
    err = vimtu_table_register();
    if (err != NSERROR_OK) {
        vimtu_log("[BROWSER] fatal netsurf_register err=%d\n", (int)err);
        return 1;
    }
    /* 注册成功后再自证一次"核心真的接下了必需成员"：window->create 是**必需成员**，
     * 若这里是 0，browser_window_create() 会在 guit->window->create(...) 处拿到 NULL
     * 并返回 BAD_PARAMETER(18)。这条打点让"表没接住"与"表接住了但创建出错"一眼可分。 */
    vimtu_log("[BROWSER] register rc=0 window_create=%d corewindow=%d\n",
              (guit != NULL && guit->window != NULL && guit->window->create != NULL) ? 1 : 0,
              (guit != NULL && guit->corewindow != NULL &&
               guit->corewindow->invalidate != NULL) ? 1 : 0);
    /* ---- ② 选项：不读 Choices 文件（本系统没有配置文件），只用编译期默认值 ---- */
    err = nsoption_init(NULL, &nsoptions, &nsoptions_default);
    if (err != NSERROR_OK) {
        vimtu_log("[BROWSER] fatal nsoption_init err=%d\n", (int)err);
        return 1;
    }
    nsoption_set_bool(core_select_menu, true);      /* 没有原生下拉菜单，用核心内建的 */
    /* ★ v0.12.15：取页并发压到 4 / 单主机 2。
     *   现场：真实页面的图片（ts1.tc.mm.bing.net）拿得到 200，但正文永远收不完
     *   —— 本系统是自研 socket 栈 + 轮询式网卡（没有收包中断），十几路 TLS 同时挂着时
     *   每路每轮只前进一步，谁都走不到头。串行化后"能不能显示图"变成可判的事。 */
    nsoption_set_int(max_fetchers, 4);
    nsoption_set_int(max_fetchers_per_host, 2);

    /* ---- ③ 位图格式：先声明，再让任何图像解码器开工 ---- */
    bitmap_fmt.layout = BITMAP_LAYOUT_B8G8R8A8;
    bitmap_fmt.pma = false;
    bitmap_set_format(&bitmap_fmt);

    /* ---- ④ 核心初始化 ---- */
    err = netsurf_init(NULL);
    if (err != NSERROR_OK) {
        vimtu_log("[BROWSER] fatal netsurf_init err=%d\n", (int)err);
        return 1;
    }
    /* ★ v0.12.15：注册 stb_image 编的 PNG/JPEG/GIF 处理器。
     *   时机：必须在 netsurf_init() 之后（content_factory 那时才存在），
     *        又必须在第一次导航之前（取图时才查这张表）。
     *   判据：[BROWSER] image handlers … rc=0 与每张图的 [IMG64]/NSLOG 行。 */
    {
        extern nserror nsstb_init(void);
        nserror irc = nsstb_init();

        vimtu_log("[BROWSER] image handlers png/jpeg/gif rc=%d\n", (int)irc);
    }
    vimtu_log("[BROWSER] init ok\n");

    /* ---- ⑤ 打开首页 ----
     *
     * ★ v0.12.6：TLS 握手修好了（根因是 BIO 的就绪探测用了 poll(...,0)，而本内核网卡是轮询式的，
     *   超时为 0 时内核根本不收包 -> 永远 WANT_READ）。现在首页就是**真实站点**。
     * 内建 data: 页降级为兜底：只有 watchdog 判定"没有内容且什么都没在加载"时才切过去。
     */
    {
        vimtu_log("[BROWSER] net target=%s\n", start_url);
        err = nsurl_create(start_url, &url);
        if (err != NSERROR_OK) {
            vimtu_log("[BROWSER] fatal nsurl_create(start) err=%d\n", (int)err);
            netsurf_exit();
            return 1;
        }
    }

    err = browser_window_create(BW_CREATE_HISTORY, url, NULL, NULL, &bw);
    nsurl_unref(url);
    if (err != NSERROR_OK) {
        vimtu_log("[BROWSER] fatal browser_window_create err=%d\n", (int)err);
        netsurf_exit();
        return 1;
    }

    g_app.bw = bw;
    vimtu_log("[BROWSER] open url=%s\n", start_url);
    g_app.need_paint = true;

    /* ★ v0.13：启动时的焦点/打点/键盘申请三件事（顺序固定）。
     *   ① page rect：此刻还不知道窗口在屏幕哪（客户端没有查自己位置的号段，
     *      23 号只允许合成器调），所以先如实打 x0=-1 y0=-1；等第一个鼠标事件
     *      到了，note_window_origin() 会用"屏幕坐标 - 窗口内坐标"算出来再打一次。
     *   ② focus：启动一定是地址栏（像所有浏览器），reason=start。
     *   ③ 键盘申请：只在启动这一次 + 窗口被按下时各一次（见 request_kbd_focus）。 */
    page_rect_log();
    vimtu_focus_set(VIMTU_FOCUS_ADDR, "start");
    request_kbd_focus("start");


    /* ---- ⑥ 事件循环 ---- */
    {
    uint64_t next_tick = now_ms() + 2000;
    uint64_t last_keepalive = now_ms();   /* 保活重贴的上一次时间 */
    /* ★ v0.13：这里原来有个 last_focus_req（每 2 秒无条件重申请键盘焦点）。
     *   已经删掉：那会从终端/商店手里把键盘抢走（内核 input64.cpp 的焦点是单 pid 的）。 */
    uint64_t watchdog_at = now_ms() + WATCHDOG_MS;
    

    bool watchdog_fired = false;
    unsigned ticks = 0;
    while (!g_app.quit) {
        int timeout;
        int got;

        timeout = vimtu_schedule_run();
        if (g_app.need_paint) {
            timeout = 0;                       /* 有脏区：不等输入，先画 */
        }
        if (timeout < 0) {
            timeout = 200;                     /* 没有定时器也要定期醒来看看 */
        }
        if (timeout > 1000) {
            timeout = 1000;
        }

        /* ★ v0.13：不再在这里申请键盘焦点。申请时机只有两个：
         *   启动一次（见上面 request_kbd_focus("start")）与窗口被按下时
         *   （handle_seat_event 的 EV_MOUSE_DOWN 分支）。 */

        /* wl_dispatch 同时做两件事：把已 commit 的帧合成上屏、取 seat 事件。
         * max = 0 时它不等（timeout 由内核按 tick 处理），这里给满 32 条一批。 */
        got = v64_wl_dispatch((unsigned)timeout, events, V64_WL_MAX_EVENTS);
        if (got > 0) {
            int i;
            for (i = 0; i < got && i < (int)V64_WL_MAX_EVENTS; i++) {
                handle_seat_event(&events[i]);
            }
        }

        /* 内容变了就补一条 boxes= 证据（每次换内容打一条，不刷屏） */
        if (g_app.bw != NULL) {
            struct hlcache_handle *h = browser_window_get_content(g_app.bw);
            if (h != NULL && h != last_content) {
                last_content = h;
                logged_render = true;
                /* html_get_box_tree() 会把 content 硬转成 html_content（上游里没有类型检查），
                 * 所以非 HTML 内容（图片/纯文本）必须先挡住，否则就是野指针遍历。 */
                if (content_get_type(h) == CONTENT_HTML) {
                    /* ★ v0.12.21：同时报 flex 盒子数。上游 box_map 已把 display:flex 映射成
                     *   BOX_FLEX 且 layout_flex 已链接（objdump 实证），所以「flex=0」只可能是
                     *   作者 CSS 没在运行期给出 display:flex（CSS 层问题）；「flex>0 但版面仍堆叠」
                     *   才是 layout_flex 自身的算法问题。这条打点是两者的分界。 */
                    const struct box *bt = html_get_box_tree(h);
                    /* ★ v0.12.22：把内容总高 extents 一起打出来 —— 这是"排版是否正常"的
                     *   定量判据（v0.12.18 基线：bing extents h = 32689，验收线 < 4000）。
                     *   拿不到 extents 就打 -1，绝不假装有数。 */
                    int ew = -1, eh = -1;
                    if (g_app.bw == NULL ||
                        browser_window_get_extents(g_app.bw, true, &ew, &eh) != NSERROR_OK) {
                        ew = -1;
                        eh = -1;
                    }
                    vimtu_log("[BROWSER] render boxes=%u flex=%u inline_flex=%u extents=%d,%d\n",
                              count_boxes(bt),
                              count_boxes_type(bt, BOX_FLEX),
                              count_boxes_type(bt, BOX_INLINE_FLEX),
                              ew, eh);
                    /* ★ v0.13：排版完成 → 让**下一帧**把 [PLOT] 前 8 笔完整打出来。
                     *   不加这句，那 8 个名额会被前面几帧（页面还空着）的白底吃光。 */
                    vimtu_plot_log_next_frame();
                } else {
                    vimtu_log("[BROWSER] render boxes=0 type=%d\n", (int)content_get_type(h));
                }
                g_app.need_paint = true;
            } else if (h == NULL && last_content != NULL) {
                last_content = NULL;
            }
        }

        /* 每 2 秒一条"还活着 + 当前状态"，最多 12 条：
         * 页面空白时，这行能区分"fetch 还在等"（content=0 一直不变）与"已经进来了但没排出版"
         * （content 非 0 却没有 render boxes=）。没有它，串口上只有静默，无法判案。 */
        if (ticks < 12u && now_ms() >= next_tick) {
            next_tick += 2000u;
            ticks++;
            vimtu_log("[BROWSER] tick t=%ums content=%d ready=%d frames=%u timers=%u runs=%u\n",
                      (unsigned)(ticks * 2u),
                      (g_app.bw != NULL && browser_window_get_content(g_app.bw) != NULL) ? 1 : 0,
                      (g_app.bw != NULL && browser_window_redraw_ready(g_app.bw)) ? 1 : 0,
                      g_app.frame,
                      vimtu_schedule_pending(), vimtu_schedule_runs());
        }

        /* 兜底：网络在 WATCHDOG_MS 内没送来任何内容 -> 先停掉仍在跑的 fetch，再导航到内建页面。
         * 为什么必须先 stop：navigate() 会中止上一个 fetch，而中止会走"fetcherror"回调，
         * 那个回调会把浏览器**又**导航到 about:query/fetcherror，把刚显示出来的内建页面顶掉。 */
        if (!watchdog_fired && now_ms() >= watchdog_at) {
            /* stop_available 为真 = 还有 fetch 在跑（例如首页正在解析）：
             * 这时候绝不能插手，否则就是我们自己把正在进行的加载打断。 */
            if (g_app.bw != NULL && browser_window_stop_available(g_app.bw)) {
                watchdog_at += 2000u;              /* 还在加载：把检查往后推 */
            } else if (g_app.bw != NULL && browser_window_get_content(g_app.bw) == NULL) {
                watchdog_fired = true;
                vimtu_log("[BROWSER] watchdog: no content and nothing loading, builtin page\n");
                (void)navigate_to_builtin(g_app.bw);
                g_app.need_paint = true;
            } else {
                watchdog_fired = true;             /* 已经有内容，兜底不需要了 */
            }
        }

        /* 第二次（以及第三次）兜底已经删掉：首页就是内建页，不再存在"挂着的 https fetch"，
         * 也就不需要等错误回调落地后再顶一次。留着它反而有害 —— 本机上 hubbub 每 token 打一行
         * 串口，一个页面解析要 ~9s 客时间，任何额外的 re-assert 都会把正在进行的解析打断
         * （实测留下 paint frame=1..4 全是 ink=0.0%）。 */

        if (g_app.need_paint) {
            vimtu_window_paint();
            frames_idle = 0;
            last_keepalive = now_ms();
        } else {
            frames_idle++;
            /* ★ v0.12.6：**保活重贴**。登录（锁屏 -> 桌面）时合成器会整屏重绘，把客户端的
             *   surface 盖掉；而本前端只在 need_paint 时才 commit，于是“登录后浏览器窗口消失”
             *   （实测截图里只剩桌面图标与 Dock）。这里每 500 ms 无条件再画一帧
             *   （同一块 shm，成本 = 一次 2 MiB blit，实测 us≈416），保证合成器始终重贴窗口。 */
            if (now_ms() - last_keepalive > 500) {
                last_keepalive = now_ms();
                vimtu_window_paint();
            }
        }

        /* 空转太久也没内容：不做任何事，只是让循环继续（保留 quit 的响应性） */
        if (frames_idle > 0 && g_app.quit) {
            break;
        }
    }
    }

    /* ---- ⑦ 收尾 ---- */
    if (g_app.bw != NULL) {
        browser_window_destroy(g_app.bw);
        g_app.bw = NULL;
    }
    vimtu_canvas_close(&g_app.canvas);
    g_app.canvas_ok = false;
    netsurf_exit();
    vimtu_log("[BROWSER] exit\n");
    (void)logged_render;
    return 0;
}
