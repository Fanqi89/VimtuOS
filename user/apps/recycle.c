/* user/apps/recycle.c —— 回收站窗口 · ring-3 版（★ 第三十一批：从 kernel/desktopops64.cpp 搬出）
 *
 * 为什么搬：② 「GUI + 内核内应用搬用户态」——内核里只留通道（ABI 54 recycle_virt / 55 vol /
 *   50·51·52 dir64 / 82 rename / 84 rmdir / 87 unlink），回收站窗口本体在用户态。
 *
 * 语义（逐条对齐 kernel/trash64.cpp + desktopops64.cpp 的回收站段；0 条新内核 ABI）：
 *   list    /Recycle 目录条目（dir64 50/51/52；**跳过 .meta**）；每条的 orig 读 /Recycle/.meta/<name>.txt
 *           的 `orig=` 行（缺 meta 时 orig="?" 且 meta_ok=0，不假装）；
 *           + 虚拟项（桌面图标 kind 0..7 被拖进回收站 -> ABI 54 op=0 list）。
 *           行序 = **虚拟项在前**（kind 0..7），真实 /Recycle 条目在后。
 *   restore 虚拟项：ABI 54 op=1（内核 desktopops64_vrecycle_restore64 与窗口行点击同一份代码，日志由内核打）
 *           真实条目：原路径 = meta 的 orig；检查顺序与 trash64_restore64 一致：
 *                     gone（源不在）/ nometa（没 meta）/ noparent（原父目录不在）/ exists（**目标已存在，绝不覆盖**）
 *                     -> rename(82) 搬回 -> 删 .meta；
 *   purge   真实条目：**有界递归**（深度 <=4、节点 <=96、单目录孩子 <=16，超界 why=budget 并保留未删部分；
 *                     与 trash64.cpp 的 tr_rm_tree64 同界）-> unlink(87)/rmdir(84) -> 删 .meta；
 *           虚拟项：ABI 54 op=2（日志由内核打）。
 *   empty   虚拟项逐个 ABI 54 op=2；真实条目循环 list+purge 直到没有进展（fail 如实计数）。
 *   TRASH64_* 常量（trash64.h）：TRASH64_DIR "/Recycle"、TRASH64_META_DIR "/Recycle/.meta"、
 *           TRASH64_META_EXT ".txt"、TRASH64_RO_NAME ".meta"、TRASH64_MAX_DEPTH 4、TRASH64_MAX_NODES 96、
 *           TRASH64_LIST_MAX 64（本文件 RC_MAX）、有界孩子数 16。
 *
 * ★ 窗口几何 = 内核窗口那把尺子（既有自动验收照日志里的**屏幕绝对坐标**点击/量像素）：
 *   surface 460x300（含 25 行装饰区，合成器画）；客户区 = (1,25)-(459,299) -> client=458x274（与内核
 *   gui64 Window 的 (x+1,y+25,w-2,h-26) 同口径）；行高 26、行矩形 (client_x+8, client_y+34+i*26, client_w-16, 24)；
 *   三按钮右对齐（标签实测宽 + 28，间距 8，高 30）；确认框 320x130 居中、按钮 110x30。
 *   屏幕坐标 = 装饰框 (x,y) + surface 坐标；装饰框由 **36 号 wl_surface_geom** 读回（新，第三十一批）。
 *
 * ★ ring-3 三条硬约束：① 0..24 行归合成器，内容从 y=25 起画（rc_fill/rc_text 都夹取）；
 *   ② 颜色 0xFFRRGGBB；③ 未 commit + wl_display_dispatch 不上屏。
 *
 * 打点契约（既有自动验收 grep，格式与内核窗口时期**逐字相同**；一行一次 printf）：
 *   [APP] recycle opened
 *   [RECYCLE64] files why=<why> n=<real> virt=<virt> vol=<当前卷盘符码>
 *   [RECYCLE64] count n=<virt> desktop=<g_n>
 *   [RECYCLE64] geom x= y= w= h= client=458x274 row_h=26
 *   [RECYCLE64] btn idx=<i> name=restore|delete|empty x= y= w= h=
 *   [RECYCLE64] row idx=<i> x= y= w= h=
 *   [RECYCLE64] select idx= kind= name= real=
 *   [RECYCLE64] restore kind= name= to= rc= why= real=1 n= desktop=        （真实条目；虚拟项由内核打）
 *   [RECYCLE64] delete ask kind= name= confirm=1 real= | [RECYCLE64] delete ask empty-all confirm=1
 *   [RECYCLE64] confirm dialog which=<1|2> confirm_btn=x,y-WxH cancel_btn=x,y-WxH two_step=1 (nothing deleted before confirm)
 *   [RECYCLE64] delete ask cancel idx= n=
 *   [RECYCLE64] delete done kind= name= files= dirs= rc= why= n= permanent=1 real=1      （真实条目）
 *   [RECYCLE64] delete done empty-all permanent=1 n=0 virt= files= fail=
 *   [RECYCLE64] empty (recycle bin is empty)
 *   [RECYCLE64] ver=1 pid=<pid> w=460 h=300 · [RECYCLE64] geom_q rc=0 x= y= w= h= · [RECYCLE64] frame f= rc=
 *   [RECYCLE64] exit reason=close|loop frames=<n>
 *   （虚拟项的 [RECYCLE64] restore/delete done 行与 [RV64] 行由内核 desktopops64/syscall64 打，不在这里。）
 */
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

#include "vimtu64.h"
#include "wl.h"

/* ---------------- 几何（surface 坐标） ---------------- */
#define RC_W        460
#define RC_H        300
#define RC_DECO     25          /* 合成器画的标题带：0..24 */
#define RC_CLX      1           /* 客户区原点（与内核 Window 的 x+1 / y+25 同口径） */
#define RC_CLY      25
#define RC_CLW      458         /* 460-2 */
#define RC_CLH      274         /* 300-26 */
#define RC_ROW_H    26
#define RC_ROW_BH   24          /* RC_ROW_H - 2 */
#define RC_POP_PAD  14          /* = THEME64_POP_PAD */
#define RC_POP_GAP  8           /* = THEME64_POP_GAP */
#define RC_BTN_H    30          /* = THEME64_POP_BTN_H */

/* ---------------- 缓冲上限（全部静态；64 KiB 装载区） ---------------- */
#define RC_COV_W     512
#define RC_RAST_H    24
#define RC_IN_MAX    180
#define RC_TEXT_MAX  160
#define RC_MAX       64         /* = TRASH64_LIST_MAX */
#define RC_NAME_MAX  36         /* 目录项名字上限 31 + NUL */
#define RC_ORIG_MAX  84
#define RC_PATH_MAX  128
#define RC_META_MAX  200
#define RC_KIDS_MAX  16         /* = TRASH64_CHILD_MAX */
#define RC_DEPTH_MAX 4          /* = TRASH64_MAX_DEPTH */
#define RC_NODES_MAX 96         /* = TRASH64_MAX_NODES */

/* ---------------- 颜色（0xFFRRGGBB，浅色主题） ---------------- */
#define CO_BG        0xFFF7F8FAu
#define CO_TITLE     0xFF1E2A38u
#define CO_DIM       0xFF8A8E96u
#define CO_TEXT      0xFF26262Au
#define CO_SEL       0xFFDCE6F5u
#define CO_BTN       0xFFE3E6ECu
#define CO_BTN_RED   0xFFE05A5Au
#define CO_BTN_TXT   0xFF1E2228u
#define CO_PANEL     0xFFF2F4F8u
#define CO_EDGE      0xFFCED2DAu

/* ---------------- 状态 ---------------- */
struct rc_ent {
    char name[RC_NAME_MAX];
    char orig[RC_ORIG_MAX];
    unsigned char is_dir;
    unsigned char meta_ok;
};
static uint32_t* g_px = 0;
static int g_surf = 0, g_shm = 0, g_seat = 0;
static int g_fx = 0, g_fy = 0, g_fw = RC_W, g_fh = RC_H;
static int g_vk[32];                    /* 虚拟项 kind（ABI 54 list 的字节序） */
static int g_vn = 0;                    /* 虚拟项条数（通道不可用时 = 0） */
static int g_vok = 0;                   /* 1 = ABI 54 可用 */
static struct rc_ent g_re[RC_MAX];      /* 真实 /Recycle 条目 */
static int g_rn = 0;
static int g_sel = -1, g_confirm = -1, g_empty_logged = 0;
static int g_frame = 0;

static unsigned char g_cov[RC_COV_W * RC_RAST_H];
static struct v64_text_req g_req;
static char g_kids[RC_DEPTH_MAX + 1][RC_KIDS_MAX][RC_NAME_MAX];
static unsigned char g_kiddir[RC_DEPTH_MAX + 1][RC_KIDS_MAX];
static char g_path[RC_PATH_MAX];
static char g_path2[RC_PATH_MAX];
static unsigned char g_dbuf[1100];
static char g_meta[RC_META_MAX];

/* ---------------- 小工具 ---------------- */
static int rc_slen(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void rc_scpy(char* d, const char* s, int cap) {
    int i = 0;
    if (cap <= 0) return;
    for (; s && s[i] && i < cap - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void rc_scat(char* d, const char* s, int cap) {
    int n = rc_slen(d);
    for (int i = 0; s && s[i] && n < cap - 1; i++) d[n++] = s[i];
    if (cap > 0) d[n] = 0;
}

/* ---------------- 自有 ABI 包装（无 user/lib 封装的 50/51/52/54/55/82/84） ---------------- */
static long rv_call(long op, long a2, long a3) { return __v64_int80(54, op, a2, a3, 0); }
static long vol_call(long op, long a2, long a3) { return __v64_int80(55, op, a2, a3, 0); }
static long rc_dir_open(const char* p) { return __v64_int80(50, (long)(unsigned long)p, 0, 0, 0); }
static long rc_dir_read(long fd, void* buf, long cap) {
    return __v64_int80(51, fd, (long)(unsigned long)buf, cap, 0);
}
static long rc_dir_close(long fd) { return __v64_int80(52, fd, 0, 0, 0); }
static long rc_rename(const char* a, const char* b) {
    return __v64_syscall(82, (long)(unsigned long)a, (long)(unsigned long)b, 0, 0, 0);
}
static long rc_rmdir(const char* p) { return __v64_syscall(84, (long)(unsigned long)p, 0, 0, 0, 0); }

/* ---------------- 画布基础（夹取：绝不进入装饰区 y<25） ---------------- */
static void rc_fill(int x, int y, int w, int h, uint32_t c) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < RC_DECO ? RC_DECO : y;
    int x1 = x + w; if (x1 > RC_W) x1 = RC_W;
    int y1 = y + h; if (y1 > RC_H) y1 = RC_H;
    for (int yy = y0; yy < y1; yy++) {
        uint32_t* r = g_px + (long)yy * RC_W;
        for (int xx = x0; xx < x1; xx++) r[xx] = c;
    }
}
static void rc_frame_rect(int x, int y, int w, int h, uint32_t c) {
    rc_fill(x, y, w, 1, c);
    rc_fill(x, y + h - 1, w, 1, c);
    rc_fill(x, y, 1, h, c);
    rc_fill(x + w - 1, y, 1, h, c);
}

/* ---------------- 文字：34 号 wl_text_raster（8-bit 覆盖率），自己按 alpha 合成 ---------------- */
static int rc_u8_step(const char* s, int off) {
    const unsigned char b = (unsigned char)s[off];
    if (b >= 0xC2u && b <= 0xDFu) return 2;
    if (b >= 0xE0u && b <= 0xEFu) return 3;
    if (b >= 0xF0u && b <= 0xF4u) return 4;
    return 1;
}
static int rc_raster_chunk(const char* s, int k, int box) {
    if (k <= 0 || box <= 0) return 0;
    if (k > RC_IN_MAX) k = RC_IN_MAX;
    if (box > RC_COV_W) box = RC_COV_W;
    for (int i = 0; i < k; i++) g_req.in[i] = s[i];
    g_req.in_len = k;
    g_req.stride = RC_COV_W;
    g_req.out_w = box;
    g_req.out_h = RC_RAST_H;
    g_req.flags = 0;
    g_req.out_ptr = (unsigned long long)(unsigned long)g_cov;
    const int w = wl_text_raster(&g_req);
    return (w > 0) ? w : 0;
}
static inline uint32_t rc_blend(uint32_t dst, uint32_t fg, int a) {
    const int ia = 255 - a;
    const int r = (((fg >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    const int g = (((fg >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    const int b = (((fg) & 0xFF) * a + ((dst) & 0xFF) * ia) / 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}
/* 只量宽（光栅化到 g_cov 后丢弃） */
static int rc_text_w(const char* s) {
    if (!s || !g_px) return 0;
    const int n = rc_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n) {
        int k = 0;
        while (off + k < n && k < RC_IN_MAX) {
            const int st = rc_u8_step(s, off + k);
            if (k + st > RC_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = rc_raster_chunk(s + off, k, RC_COV_W);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        total += w;
        off += k;
    }
    return total;
}
static int rc_text(int x, int y, const char* s, uint32_t color, int maxw) {
    if (!s || y < RC_DECO) return 0;
    if (x < 0) x = 0;
    if (maxw > RC_W - x) maxw = RC_W - x;
    const int n = rc_slen(s);
    int off = 0, total = 0, fails = 0;
    while (off < n && total < maxw) {
        int k = 0;
        while (off + k < n && k < RC_IN_MAX) {
            const int st = rc_u8_step(s, off + k);
            if (k + st > RC_IN_MAX) break;
            k += st;
        }
        if (k <= 0) break;
        const int w = rc_raster_chunk(s + off, k, maxw - total);
        if (w <= 0) { if (++fails > 2) break; off += k; continue; }
        for (int ry = 0; ry < RC_RAST_H; ry++) {
            const int dy = y + ry;
            if (dy < RC_DECO || dy >= RC_H) continue;
            const unsigned char* rw = g_cov + ry * RC_COV_W;
            uint32_t* dr = g_px + (long)dy * RC_W;
            for (int rx = 0; rx < w; rx++) {
                const int dx = x + total + rx;
                if (dx < 0 || dx >= RC_W) continue;
                const int a = rw[rx];
                if (!a) continue;
                dr[dx] = rc_blend(dr[dx], color, a);
            }
        }
        total += w;
        off += k;
    }
    return total;
}

/* ================= 行模型（虚拟项在前、真实条目在后） ================= */
static int rc_total(void) { return g_vn + g_rn; }
static int rc_is_real(int i) { return (i >= g_vn && i < rc_total()) ? 1 : 0; }
static const char* rc_kind_name(int k) {
    switch (k) {
        case 0: return "我的电脑";
        case 1: return "回收站";
        case 2: return "终端";
        case 9: return "文件";
        default: return "新建文件夹";
    }
}
static const char* rc_row_name(int i) {
    if (i < 0) return "";
    if (i < g_vn) return rc_kind_name(g_vk[i]);
    const int k = i - g_vn;
    return (k >= 0 && k < g_rn) ? g_re[k].name : "";
}
static int rc_row_kind(int i) {
    if (i < 0 || i >= rc_total()) return -1;
    if (i < g_vn) return g_vk[i];
    const int k = i - g_vn;
    return (k >= 0 && k < g_rn) ? (g_re[k].is_dir ? 3 : 9) : -1;   /* 3=FOLDER 9=FILE（desktopops64 口径） */
}
static const char* rc_row_tag(int i) {
    if (i < 0) return "";
    if (i < g_vn) return "快捷方式";
    const int k = i - g_vn;
    if (k < 0 || k >= g_rn) return "";
    return g_re[k].orig[0] ? g_re[k].orig : "/Recycle";
}

/* ================= 几何（surface 坐标，与内核窗口逐式相同） ================= */
static void rc_row_rect(int i, int* x, int* y, int* w, int* h) {
    *x = RC_CLX + 8;
    *y = RC_CLY + 34 + i * RC_ROW_H;
    *w = RC_CLW - 16;
    *h = RC_ROW_BH;
}
static const char* const RC_LBL[3] = { "恢复", "永久删除", "清空" };
static void rc_btn_rect(int idx, int* x, int* y, int* w, int* h) {
    int total = 0, ws[3];
    for (int i = 0; i < 3; i++) {
        ws[i] = rc_text_w(RC_LBL[i]) + RC_POP_PAD * 2;
        total += ws[i] + RC_POP_GAP;
    }
    total -= RC_POP_GAP;
    int bx = RC_CLX + RC_CLW - RC_POP_PAD - total;
    if (bx < RC_CLX + RC_POP_PAD) bx = RC_CLX + RC_POP_PAD;
    for (int i = 0; i < 3; i++) {
        if (i == idx) {
            *x = bx; *y = RC_CLY + RC_CLH - RC_BTN_H - RC_POP_PAD;
            *w = ws[i]; *h = RC_BTN_H;
            return;
        }
        bx += ws[i] + RC_POP_GAP;
    }
    *x = 0; *y = 0; *w = 0; *h = 0;
}
static void rc_confirm_rect(int idx, int* x, int* y, int* w, int* h) {
    const int cw = 320, ch = 130;
    const int cx = RC_CLX + (RC_CLW - cw) / 2;
    const int cy = RC_CLY + (RC_CLH - ch) / 2;
    const int bwd = 110, bht = RC_BTN_H;
    if (idx == 0) { *x = cx + cw - bwd * 2 - RC_POP_GAP - RC_POP_PAD; *y = cy + ch - bht - RC_POP_PAD; }
    else          { *x = cx + cw - bwd - RC_POP_PAD; *y = cy + ch - bht - RC_POP_PAD; }
    *w = bwd; *h = bht;
}

/* ================= 数据：虚拟项（ABI 54）+ 真实 /Recycle 条目（dir64） ================= */
static int rc_desktop(void) {
    const long d = rv_call(3, 0, 0);          /* ★ 第三十一批：ABI 54 op=3 desktop() -> g_n */
    return (d > 0) ? (int)d : 0;
}
/* 读 /Recycle/.meta/<name>.txt 的 orig= 行；1 = 读到，0 = 没有/坏 */
static int rc_meta_read(const char* name, char* out, int cap) {
    if (cap > 0) out[0] = 0;
    rc_scpy(g_path2, "/Recycle/.meta/", (int)sizeof(g_path2));
    rc_scat(g_path2, name, (int)sizeof(g_path2));
    rc_scat(g_path2, ".txt", (int)sizeof(g_path2));
    const int fd = open(g_path2, O_RDONLY);
    if (fd < 0) return 0;
    int n = 0;
    for (int i = 0; i < 4 && n < RC_META_MAX - 1; i++) {
        const int r = (int)read(fd, g_meta + n, (unsigned)(RC_META_MAX - 1 - n));
        if (r <= 0) break;
        n += r;
    }
    (void)close(fd);
    g_meta[n] = 0;
    if (n < 6) return 0;
    if (g_meta[0] != 'o' || g_meta[1] != 'r' || g_meta[2] != 'i' || g_meta[3] != 'g' || g_meta[4] != '=') return 0;
    int k = 0;
    for (int i = 5; i < n && g_meta[i] != '\n' && g_meta[i] != '\r' && k < cap - 1; i++) out[k++] = g_meta[i];
    out[k] = 0;
    return (k > 0) ? 1 : 0;
}
static int rc_name_is_meta(const char* nm, int nl) {
    return (nl == 5 && nm[0] == '.' && nm[1] == 'm' && nm[2] == 'e' && nm[3] == 't' && nm[4] == 'a') ? 1 : 0;
}
/* 重列真实条目（不打印任何东西）。返回条数。 */
static int rc_list_real(void) {
    g_rn = 0;
    const long fd = rc_dir_open("/Recycle");
    if (fd < 0) return 0;
    for (int guard = 0; guard < 96 && g_rn < RC_MAX; guard++) {
        const long n = rc_dir_read(fd, g_dbuf, (long)sizeof(g_dbuf));
        if (n <= 0) break;
        long o = 0;
        while (o + 12 <= n && g_rn < RC_MAX) {
            const int nl = (int)g_dbuf[o] | ((int)g_dbuf[o + 1] << 8);
            const int kind = (int)g_dbuf[o + 2];
            const long rec = 12 + nl + 1;
            if (o + rec > n) break;
            const char* nm = (const char*)(g_dbuf + o + 12);
            if (!rc_name_is_meta(nm, nl)) {
                struct rc_ent* e = &g_re[g_rn];
                rc_scpy(e->name, nm, (int)sizeof(e->name));
                e->is_dir = (kind == 2) ? 1 : 0;
                e->orig[0] = 0;
                e->meta_ok = (unsigned char)rc_meta_read(e->name, e->orig, (int)sizeof(e->orig));
                if (!e->meta_ok) rc_scpy(e->orig, "?", (int)sizeof(e->orig));
                g_rn++;
            }
            o += rec;
        }
    }
    (void)rc_dir_close(fd);
    return g_rn;
}
/* 重新对齐全部状态并打 files 行 */
static void rc_sync(const char* why) {
    unsigned char kb[32];
    for (int i = 0; i < 32; i++) kb[i] = 0xEE;
    const long rcn = rv_call(0, (long)(unsigned long)kb, 32);
    g_vn = 0; g_vok = 0;
    if (rcn >= 0) {
        g_vok = 1;
        long n = rcn; if (n > 32) n = 32;
        for (long i = 0; i < n; i++) g_vk[g_vn++] = (int)(kb[i] & 0x7F);
    }
    (void)rc_list_real();
    const long cur = vol_call(0, 0, 0);
    const int volc = (cur > 0) ? (int)cur : 0;
    printf("[RECYCLE64] files why=%s n=%d virt=%d vol=%d\n", why ? why : "-", g_rn, g_vn, volc);
}

/* ================= 改：restore / purge / empty ================= */
static void rc_split(const char* path, char* parent, int pcap, char* base, int bcap) {
    int last = -1;
    for (int i = 0; path[i]; i++) if (path[i] == '/') last = i;
    if (last < 0) { rc_scpy(parent, "/", pcap); rc_scpy(base, path, bcap); return; }
    int n = last; if (n == 0) n = 1;
    if (n >= pcap) n = pcap - 1;
    for (int i = 0; i < n; i++) parent[i] = path[i];
    parent[n] = 0;
    rc_scpy(base, path + last + 1, bcap);
}
/* parent 目录里有没有 base 这个名字：1 = 有 / 0 = 没有 / -1 = 目录打不开 */
static int rc_dir_has(const char* dirpath, const char* base) {
    const long fd = rc_dir_open(dirpath);
    if (fd < 0) return -1;
    int found = 0;
    for (int guard = 0; guard < 96 && !found; guard++) {
        const long n = rc_dir_read(fd, g_dbuf, (long)sizeof(g_dbuf));
        if (n <= 0) break;
        long o = 0;
        while (o + 12 <= n) {
            const int nl = (int)g_dbuf[o] | ((int)g_dbuf[o + 1] << 8);
            const long rec = 12 + nl + 1;
            if (o + rec > n) break;
            const char* nm = (const char*)(g_dbuf + o + 12);
            int i = 0;
            while (i < nl && nm[i] && base[i] && nm[i] == base[i]) i++;
            if (i == nl && base[i] == 0) { found = 1; break; }
            o += rec;
        }
    }
    (void)rc_dir_close(fd);
    return found;
}
static int rc_desktop_after(int before) {
    for (int i = 0; i < 16; i++) {
        const int d = rc_desktop();
        if (d != before) return d;
        usleep(50000);
    }
    return rc_desktop();
}
static void rc_draw(void);
static void rc_submit(void);

static void rc_restore_real(int k) {
    struct rc_ent* e = &g_re[k];
    rc_scpy(g_path, "/Recycle/", (int)sizeof(g_path));
    rc_scat(g_path, e->name, (int)sizeof(g_path));
    const char* why = "-";
    int rc = -1;
    char parent[RC_PATH_MAX], base[RC_NAME_MAX];
    const int d_before = rc_desktop();
    if (!e->meta_ok || !e->orig[0] || e->orig[0] == '?') {
        why = "nometa";
    } else {
        rc_split(e->orig, parent, (int)sizeof(parent), base, (int)sizeof(base));
        const int pf = rc_dir_has(parent, base);
        if (pf < 0) why = "noparent";
        else if (pf > 0) why = "exists";            /* 目标已存在：绝不覆盖（trash64_restore64 同口径） */
        else {
            const long rr = rc_rename(g_path, e->orig);
            if (rr == 0) rc = 0; else why = "rename";
        }
    }
    if (rc == 0) {
        rc_scpy(g_path2, "/Recycle/.meta/", (int)sizeof(g_path2));
        rc_scat(g_path2, e->name, (int)sizeof(g_path2));
        rc_scat(g_path2, ".txt", (int)sizeof(g_path2));
        (void)unlink(g_path2);
    }
    const int d_after = (rc == 0) ? rc_desktop_after(d_before) : rc_desktop();
    printf("[RECYCLE64] restore kind=%d name=%s to=%s rc=%d why=%s real=1 n=%d desktop=%d\n",
           e->is_dir ? 3 : 9, e->name, (e->orig[0] && e->orig[0] != '?') ? e->orig : "-", rc, why,
           g_vn, d_after);
    g_confirm = -1;
    rc_sync("restore");
    rc_draw();
    rc_submit();
}

/* 有界递归删除（与 kernel/trash64.cpp 的 tr_rm_tree64 同界：节点 <=96、深度 <=4、单目录孩子 <=16） */
struct rc_rm { int nodes, files, dirs; const char* why; };
static int rc_purge_item(const char* path, int is_dir, int depth, struct rc_rm* c) {
    if (c->nodes >= RC_NODES_MAX) { c->why = "budget"; return -1; }
    if (depth > RC_DEPTH_MAX)     { c->why = "budget"; return -1; }
    if (!is_dir) {
        c->nodes++;
        if (unlink(path) != 0) { c->why = "io"; return -1; }
        c->files++;
        return 0;
    }
    const int lvl = (depth <= RC_DEPTH_MAX) ? depth : RC_DEPTH_MAX;
    int nk = 0;
    const long fd = rc_dir_open(path);
    if (fd < 0) { c->why = "io"; return -1; }
    for (int guard = 0; guard < 96; guard++) {
        const long n = rc_dir_read(fd, g_dbuf, (long)sizeof(g_dbuf));
        if (n <= 0) break;
        long o = 0;
        while (o + 12 <= n) {
            const int nl = (int)g_dbuf[o] | ((int)g_dbuf[o + 1] << 8);
            const int kind = (int)g_dbuf[o + 2];
            const long rec = 12 + nl + 1;
            if (o + rec > n) break;
            const char* nm = (const char*)(g_dbuf + o + 12);
            if (nk >= RC_KIDS_MAX) { (void)rc_dir_close(fd); c->why = "budget"; return -1; }
            rc_scpy(g_kids[lvl][nk], nm, (int)sizeof(g_kids[lvl][nk]));
            g_kiddir[lvl][nk] = (unsigned char)((kind == 2) ? 1 : 0);
            nk++;
            o += rec;
        }
    }
    (void)rc_dir_close(fd);
    for (int i = 0; i < nk; i++) {
        char cp[RC_PATH_MAX];
        rc_scpy(cp, path, (int)sizeof(cp));
        rc_scat(cp, "/", (int)sizeof(cp));
        rc_scat(cp, g_kids[lvl][i], (int)sizeof(cp));
        if (rc_purge_item(cp, (int)g_kiddir[lvl][i], depth + 1, c) != 0) return -1;
    }
    c->nodes++;
    if (rc_rmdir(path) != 0) { c->why = "io"; return -1; }
    c->dirs++;
    return 0;
}
static void rc_delete_real(int k) {
    struct rc_ent* e = &g_re[k];
    rc_scpy(g_path, "/Recycle/", (int)sizeof(g_path));
    rc_scat(g_path, e->name, (int)sizeof(g_path));
    struct rc_rm c;
    c.nodes = 0; c.files = 0; c.dirs = 0; c.why = "";
    const int rc = rc_purge_item(g_path, (int)e->is_dir, 0, &c);
    const char* why = "-";
    if (rc != 0) why = c.why[0] ? c.why : "io";
    if (rc == 0) {
        rc_scpy(g_path2, "/Recycle/.meta/", (int)sizeof(g_path2));
        rc_scat(g_path2, e->name, (int)sizeof(g_path2));
        rc_scat(g_path2, ".txt", (int)sizeof(g_path2));
        (void)unlink(g_path2);
    }
    printf("[RECYCLE64] delete done kind=%d name=%s files=%d dirs=%d rc=%d why=%s n=%d permanent=1 real=1\n",
           e->is_dir ? 3 : 9, e->name, c.files, c.dirs, rc, why, g_vn);
    g_confirm = -1;
    rc_sync("purge");
    rc_draw();
    rc_submit();
}
static void rc_empty(void) {
    const int had_virt = g_vn;
    for (int i = 0; i < had_virt && i < 32; i++) {
        (void)rv_call(2, (long)g_vk[i], 0);         /* 虚拟项：ABI 54 op=2（内核自己打 delete done 行） */
    }
    int fail = 0;
    for (int round = 0; round < 8; round++) {
        (void)rc_list_real();
        const int n = g_rn;
        if (n <= 0) break;
        int prog = 0;
        for (int i = 0; i < n; i++) {
            char nm[RC_NAME_MAX];
            rc_scpy(nm, g_re[i].name, (int)sizeof(nm));
            const int isd = (int)g_re[i].is_dir;
            rc_scpy(g_path, "/Recycle/", (int)sizeof(g_path));
            rc_scat(g_path, nm, (int)sizeof(g_path));
            struct rc_rm c;
            c.nodes = 0; c.files = 0; c.dirs = 0; c.why = "";
            if (rc_purge_item(g_path, isd, 0, &c) == 0) {
                rc_scpy(g_path2, "/Recycle/.meta/", (int)sizeof(g_path2));
                rc_scat(g_path2, nm, (int)sizeof(g_path2));
                rc_scat(g_path2, ".txt", (int)sizeof(g_path2));
                (void)unlink(g_path2);
                prog++;
            } else {
                fail++;
            }
        }
        if (!prog) break;
    }
    g_sel = -1;
    g_confirm = -1;
    rc_sync("empty");
    printf("[RECYCLE64] delete done empty-all permanent=1 n=0 virt=%d files=%d fail=%d\n",
           had_virt, g_rn, fail);
    rc_draw();
    rc_submit();
}
static void rc_delete_row(int i) {
    if (i < 0 || i >= rc_total()) return;
    if (i < g_vn) {
        (void)rv_call(2, (long)g_vk[i], 0);         /* 虚拟项：ABI 54 op=2（内核打 delete done + [RV64]） */
        g_confirm = -1;
        rc_sync("purge");
        rc_draw();
        rc_submit();
        return;
    }
    rc_delete_real(i - g_vn);
}
static void rc_restore_row(int i) {
    if (i < 0 || i >= rc_total()) return;
    if (i < g_vn) {
        (void)rv_call(1, (long)g_vk[i], 0);         /* 虚拟项：ABI 54 op=1（内核打 restore kind=… n= desktop=） */
        g_confirm = -1;
        rc_sync("restore");
        rc_draw();
        rc_submit();
        return;
    }
    rc_restore_real(i - g_vn);
}

/* ================= 确认框打点 ================= */
static void rc_log_confirm(int which) {
    int c0x = 0, c0y = 0, c0w = 0, c0h = 0, c1x = 0, c1y = 0, c1w = 0, c1h = 0;
    rc_confirm_rect(0, &c0x, &c0y, &c0w, &c0h);
    rc_confirm_rect(1, &c1x, &c1y, &c1w, &c1h);
    printf("[RECYCLE64] confirm dialog which=%d confirm_btn=%d,%d-%dx%d cancel_btn=%d,%d-%dx%d "
           "two_step=1 (nothing deleted before confirm)\n",
           which, g_fx + c0x, g_fy + c0y, c0w, c0h, g_fx + c1x, g_fy + c1y, c1w, c1h);
}

/* ================= 画一帧 ================= */
static void rc_draw(void) {
    const int total = rc_total();
    rc_fill(0, RC_DECO, RC_W, RC_H - RC_DECO, CO_BG);
    /* 标题 + (n) */
    (void)rc_text(RC_CLX + 12, RC_CLY + 8, "回收站", CO_TITLE, 200);
    {
        char b[16];
        int v = total, k = 0;
        char t[8];
        int tk = 0;
        if (v == 0) t[tk++] = '0';
        while (v > 0 && tk < 7) { t[tk++] = (char)('0' + (v % 10)); v /= 10; }
        b[k++] = '(';
        while (tk > 0 && k < 14) b[k++] = t[--tk];
        b[k++] = ')';
        b[k] = 0;
        (void)rc_text(RC_CLX + 12 + rc_text_w("回收站") + 6, RC_CLY + 8, b, CO_DIM, 60);
    }
    if (total == 0) {
        (void)rc_text(RC_CLX + 14, RC_CLY + 46, "回收站是空的。", CO_DIM, RC_CLW - 24);
        (void)rc_text(RC_CLX + 14, RC_CLY + 46 + 22, "删除的文件会进这里（可恢复）。", CO_DIM, RC_CLW - 24);
        if (!g_empty_logged) {
            g_empty_logged = 1;
            printf("[RECYCLE64] empty (recycle bin is empty)\n");
        }
    } else {
        g_empty_logged = 0;
        for (int i = 0; i < total; i++) {
            int x, y, w, h;
            rc_row_rect(i, &x, &y, &w, &h);
            if (i == g_sel) rc_fill(x - 2, y - 1, w + 4, h + 2, CO_SEL);
            (void)rc_text(x + 4, y + 3, rc_row_name(i), CO_TEXT, w - 8);
            (void)rc_text(x + w - 200, y + 3, rc_row_tag(i), CO_DIM, 196);
        }
    }
    /* 底部三按钮 */
    for (int i = 0; i < 3; i++) {
        int x, y, w, h;
        rc_btn_rect(i, &x, &y, &w, &h);
        if (w <= 0) continue;
        rc_fill(x, y, w, h, (i == 1) ? CO_BTN_RED : CO_BTN);
        rc_frame_rect(x, y, w, h, CO_EDGE);
        (void)rc_text(x + (w - rc_text_w(RC_LBL[i])) / 2, y + (h - 22) / 2, RC_LBL[i], CO_BTN_TXT, w - 4);
    }
    /* 二次确认框 */
    if (g_confirm != -1) {
        const int cw = 320, ch = 130;
        const int cx = RC_CLX + (RC_CLW - cw) / 2;
        const int cy = RC_CLY + (RC_CLH - ch) / 2;
        rc_fill(cx, cy, cw, ch, CO_PANEL);
        rc_frame_rect(cx, cy, cw, ch, CO_EDGE);
        (void)rc_text(cx + 16, cy + 14, "永久删除？", CO_TITLE, cw - 32);
        (void)rc_text(cx + 16, cy + 14 + 22 + 6, "删除后不可恢复。", CO_DIM, cw - 32);
        const char* lbl[2] = { "确认", "取消" };
        for (int i = 0; i < 2; i++) {
            int x, y, w, h;
            rc_confirm_rect(i, &x, &y, &w, &h);
            rc_fill(x, y, w, h, (i == 0) ? CO_BTN_RED : CO_BTN);
            rc_frame_rect(x, y, w, h, CO_EDGE);
            (void)rc_text(x + (w - rc_text_w(lbl[i])) / 2, y + (h - 22) / 2, lbl[i], CO_BTN_TXT, w - 4);
        }
    }
}

static void rc_submit(void) {
    (void)wl_surface_attach(g_surf, g_shm, 0);
    (void)wl_surface_damage(g_surf, 0, 0, RC_W, RC_H);
    const int rc = wl_surface_commit(g_surf);
    (void)wl_display_dispatch(0, 0, 0);
    g_frame++;
    if (g_frame <= 3) printf("[RECYCLE64] frame f=%d rc=%d\n", g_frame, rc);
}

/* ================= 鼠标（surface 坐标；命中矩形与打点同一把尺子） ================= */
static void rc_click(int sx, int sy) {
    const int total = rc_total();
    if (g_confirm != -1) {
        for (int i = 0; i < 2; i++) {
            int x, y, w, h;
            rc_confirm_rect(i, &x, &y, &w, &h);
            if (sx >= x && sx < x + w && sy >= y && sy < y + h) {
                if (i == 0) {
                    if (g_confirm == -2) rc_empty();
                    else rc_delete_row(g_confirm);
                } else {
                    printf("[RECYCLE64] delete ask cancel idx=%d n=%d\n", g_confirm, g_vn);
                    g_confirm = -1;
                    rc_draw();
                    rc_submit();
                }
                return;
            }
        }
        return;                                 /* 确认框是模态：其余点击先不处理 */
    }
    for (int i = 0; i < total; i++) {
        int x, y, w, h;
        rc_row_rect(i, &x, &y, &w, &h);
        if (sx >= x && sx < x + w && sy >= y && sy < y + h) {
            g_sel = i;
            printf("[RECYCLE64] select idx=%d kind=%d name=%s real=%d\n",
                   i, (rc_row_kind(i) < 0 ? 0 : rc_row_kind(i)), rc_row_name(i), rc_is_real(i));
            rc_draw();
            rc_submit();
            return;
        }
    }
    for (int i = 0; i < 3; i++) {
        int x, y, w, h;
        rc_btn_rect(i, &x, &y, &w, &h);
        if (w > 0 && sx >= x && sx < x + w && sy >= y && sy < y + h) {
            const int s = (g_sel >= 0 && g_sel < total) ? g_sel : 0;
            if (i == 0) {
                if (total > 0) rc_restore_row(s);
            } else if (i == 1) {
                if (total > 0) {
                    g_confirm = s;
                    printf("[RECYCLE64] delete ask kind=%d name=%s confirm=1 real=%d\n",
                           (rc_row_kind(s) < 0 ? 0 : rc_row_kind(s)), rc_row_name(s), rc_is_real(s));
                    rc_log_confirm(1);
                    rc_draw();
                    rc_submit();
                }
            } else if (total > 0) {
                g_confirm = -2;
                printf("[RECYCLE64] delete ask empty-all confirm=1\n");
                rc_log_confirm(2);
                rc_draw();
                rc_submit();
            }
            return;
        }
    }
}

/* ================= main ================= */
int main(void) {
    printf("[RECYCLE64] ver=1 pid=%d w=%d h=%d\n", getpid(), RC_W, RC_H);

    g_seat = wl_seat_get();
    g_surf = wl_surface_create(RC_W, RC_H, V64_WL_FORMAT_XRGB8888);
    g_shm  = shm_create((unsigned)(RC_W * RC_H * 4));
    if (g_seat <= 0 || g_surf <= 0 || g_shm <= 0) {
        printf("[RECYCLE64] FAILED seat=%d surf=%d shm=%d\n", g_seat, g_surf, g_shm);
        return 1;
    }
    void* va = 0;
    if (shm_map(g_shm, 0, (unsigned)(RC_W * RC_H * 4), &va) != 0 || !va) {
        printf("[RECYCLE64] FAILED shm_map\n");
        return 1;
    }
    g_px = (uint32_t*)va;
    (void)wl_surface_set_decor(g_surf, V64_WL_DECOR_WINDOW, "回收站");
    (void)wl_surface_set_app(g_surf, "recycle");

    /* ★ 36 号 wl_surface_geom：读回装饰框矩形（屏幕坐标），下面所有 geom/row/btn 打点都按它换算 */
    {
        int xy[4] = { 0, 0, 0, 0 };
        const int q = wl_surface_geom(g_surf, xy);
        if (q == 0) { g_fx = xy[0]; g_fy = xy[1]; g_fw = xy[2]; g_fh = xy[3]; }
        printf("[RECYCLE64] geom_q rc=%d x=%d y=%d w=%d h=%d\n", q, g_fx, g_fy, g_fw, g_fh);
    }

    rc_sync("open");
    printf("[APP] recycle opened\n");
    printf("[RECYCLE64] count n=%d desktop=%d\n", g_vn, rc_desktop());
    printf("[RECYCLE64] geom x=%d y=%d w=%d h=%d client=%dx%d row_h=%d\n",
           g_fx, g_fy, RC_W, RC_H, RC_CLW, RC_CLH, RC_ROW_H);
    {
        static const char* nm[3] = { "restore", "delete", "empty" };
        for (int i = 0; i < 3; i++) {
            int bx = 0, by = 0, bw = 0, bh = 0;
            rc_btn_rect(i, &bx, &by, &bw, &bh);
            printf("[RECYCLE64] btn idx=%d name=%s x=%d y=%d w=%d h=%d\n",
                   i, nm[i], g_fx + bx, g_fy + by, bw, bh);
        }
        for (int i = 0; i < rc_total(); i++) {
            int bx = 0, by = 0, bw = 0, bh = 0;
            rc_row_rect(i, &bx, &by, &bw, &bh);
            printf("[RECYCLE64] row idx=%d x=%d y=%d w=%d h=%d\n", i, g_fx + bx, g_fy + by, bw, bh);
        }
    }
    g_sel = (rc_total() > 0) ? 0 : -1;
    g_confirm = -1;
    rc_draw();
    rc_submit();

    struct Wl64SeatEvent evs[V64_WL_MAX_EVENTS];
    for (int loop = 0; loop < 200000; loop++) {
        const int n = wl_display_dispatch(50, evs, V64_WL_MAX_EVENTS);
        if (n < 0) {
            printf("[RECYCLE64] dispatch rc=%d\n", n);
            break;
        }
        for (int i = 0; i < n; i++) {
            const struct Wl64SeatEvent* e = &evs[i];
            /* ★ 控制类事件（CLOSE/RESIZE）按 kernel/wl64.cpp 的 v0.14.1「B6」契约 se.surf 恒为 0：
               只能判 ev.type（与 notepad/monitor/about/taskmgr 同一段注释、同一口径）。 */
            if (e->ev.type == V64_WL_EV_CLOSE) {
                (void)wl_surface_destroy(g_surf);
                printf("[RECYCLE64] exit reason=close frames=%d\n", g_frame);
                return 0;
            }
            if (e->ev.type == V64_WL_EV_RESIZE) {
                int xy[4] = { 0, 0, 0, 0 };
                if (wl_surface_geom(g_surf, xy) == 0) {
                    g_fx = xy[0]; g_fy = xy[1]; g_fw = xy[2]; g_fh = xy[3];
                }
                rc_draw();
                rc_submit();
                continue;
            }
            if (e->ev.type != V64_EV_MOUSE_DOWN) continue;
            if (e->surf != (uint32_t)g_surf || !e->inside) continue;
            if (!((e->ev.code & V64_EV_BTN_LEFT) || (e->ev.buttons & V64_EV_BTN_LEFT))) continue;
            rc_click((int)e->sx, (int)e->sy);
        }
    }
    (void)wl_surface_destroy(g_surf);
    printf("[RECYCLE64] exit reason=loop frames=%d\n", g_frame);
    return 0;
}
