/* st_input.c - ★ v0.14.0：商店的**唯一事件入口**（鼠标/滚轮/键盘 → 动作）+ 动作实现
 *
 * 关键设计（与 v0.12.19 相同，别改）：**真实鼠标事件和任务文件（/etc/store/task）走同一条路**。
 *   store_main.c 把 seat 事件解成 (type,x,y,dy 或 key) 交给 st_click / st_scroll / st_hover / st_key；
 *   st_task.c 把任务文件的一行解成同样的调用。
 * 所以验收脚本看到的 [STORE] click / [STORE] scroll / [STORE] hover 打点，就是用户真的操作时
 * 走的那段代码，不存在"测试专用旁路"。
 *
 * ★ v0.14.0 的三处结构性变化（旧路径整体删除，不留半套）：
 *   ① 数据：`vpm list --json` 全量灌 `StPkg p[64]` 作废。浏览态用 st_db.c 按偏移只读一页
 *      （st_action_reload / st_append_db_page），搜索态用 `vpm search --json --limit 24 --skip m`。
 *   ② 布局：56px 单列 → 216×112 卡片网格 3×3（见 st.h 的网格公式）。命中测试改成**反解列/行**。
 *   ③ 脏区：滚动只在自家 shm 里 memmove 条带 + 只标新露出的那一条带；悬停只标两张卡片矩形。
 *      旧代码里"整列表区 478px"与"侧栏+列表+状态栏并成一整块"的那两处已收窄（见下面注释）。
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] db open/page/ERR                （st_db.c）
 *   [STORE] grid cols=<运行时> rows=<运行时> card=200x112 gap=12 page=24 loaded=<n> total=<n>
 *   [STORE] render refresh=<auto|boot|clear> page=1 pkgs=<总数> shown=<本页条数>
 *   [STORE] repo cmd=list packages=<总数> installed=<已加载里已装数> rc=<n> lines=<n> src=db
 *   [STORE] reload cats all=.. installed=.. upgradable=.. native=.. linux=.. windows=.. total=..
 *           （★ v0.14.1：reload 之后那行带 `reload` 前缀；任务命令 `cats` 打的是
 *             `[STORE] cats …`，两个标记**不许相同** —— 见 st_action_reload 里的说明）
 *   [STORE] click x=.. y=.. hit=<region> idx=..        （region: search/btn-log/btn-refresh/nav/
 *                                                      detail-action/detail-close/detail-body/
 *                                                      list-row（卡片）/list-empty（空态）/none）
 *   [STORE] clickrow n=<slot> card=<i> row=<r> col=<c> x=<x> y=<y> hit=<region> idx=<i> vis=<0|1>
 *            （任务文件 clickrow：几何只用 st_card_rect，命中只用 st_hit_card；vis=0 表示没点、
 *              hit=none 且 y 已夹进可见区；reason= 说明是 off-view / bad-slot / detail-open / geom）
 *   [STORE] hover idx=<n> prev=<n> hit=<region> top=<top>   （同一个 st_hit_card 反解，同一个词表）
 *   [STORE] scroll from=<top> to=<top2> rows=<n> dy=<px> repaint=<px> blith=<px>
 *   [STORE] search kw=<kw> hits=<n> shown=<n> skip=<m>
 *   [STORE] install name=<pkg> pid=<n> / install done name=<pkg> code=<n> state=<..>
 *   [STORE] remove name=<pkg> pid=<n> / remove done name=<pkg> code=<n> state=<..>
 *   [STORE] open file=<path> mode=detail / detail name=<name> version=<ver> type=<type> size=<n>
 *   ★ v0.14.1（B6/B8）：窗口尺寸事件（wm 拖边 -> 35 号 -> V64_WL_EV_RESIZE）
 *   [STORE] resize w=<w> h=<h> cols=<n> cards=<cols*rows> px=<w*h> changed=<0|1>
 *   [STORE] resize reject reason=<invalid|overflow|enospc> want=<w>x<h> px=<n> cap=1048576
 *           （reject 分支**不改**本地尺寸；changed=1 才允许那一次整窗 damage。见 st_action_resize）
 */
#include "st.h"
#include <string.h>

/* ==================== 几何 ==================== */
/* ★ v0.14.1（§B8）：**列数的唯一真源**（纯函数：只吃窗口宽，不读任何全局状态）。
 *   cols(w) = clamp((w - ST_SIDE_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP), 1, ST_COLS_MAX)
 *           = clamp((w - 188) / 212, 1, 5)                    （ST_CARD_W=200 / GAP=12 / PAD=12）
 *   逐值对照：900 -> 712/212 = 3（与旧编译期 ST_GRID_COLS 相同）、
 *             612 -> 424/212 = 2、1036 -> 848/212 = 4、1248 -> 1060/212 = 5、1280 -> 5（上限夹住）、
 *             320 -> 132/212 = 0 -> 夹到 1。窗口最窄（wm 最小 320 外框）也至少 1 列，绝不 0 列。 */
int st_cols(int w) {
    if (w <= 0) return 1;
    int n = (w - ST_SIDE_W - 2 * ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP);
    if (n < 1) n = 1;
    if (n > ST_COLS_MAX) n = ST_COLS_MAX;
    return n;
}

/* ★ v0.14.2：侧栏条目矩形改成**运行时**（步距/条目高随客户区高夹取）。
 * 900×560 下 st_nav_step=40 / st_nav_h=36，与旧常量逐值相同、像素零差；
 * 318×214 下变成 22 / 18，6 条正好落在侧栏底 210 以内（R10a）。
 * a 允许为 NULL（少数纯几何调用点），那时退回设计值常量。 */
void st_nav_rect(struct StApp* a, int i, int* x, int* y, int* w, int* h) {
    const int step = a ? st_nav_step(a) : ST_NAV_STEP;
    const int hh   = a ? st_nav_h(a)    : ST_NAV_H;
    *x = ST_NAV_X;
    *y = ST_NAV_Y + i * step;
    *w = ST_NAV_W;
    *h = hh;
}

/* 卡片矩形：vis = **可见序**
 *   x = ST_LIST_X + ST_PAD + (vis % cols) * (ST_CARD_W + ST_GAP)
 *   y = ST_LIST_Y + ST_PAD + (vis / cols) * ST_ROW_H - scroll_y,   scroll_y = top * ST_ROW_H
 * （公式原文在 st.h 的网格段；这里只是把它写成函数，别在两处各写一份）
 * ★ v0.14.1：cols = a->cols（运行时；900 宽时 = 3，与旧的编译期常量逐值相同）。 */
void st_card_rect(struct StApp* a, int vis, int* x, int* y, int* w, int* h) {
    const int cols = (a && a->cols > 0) ? a->cols : 1;
    const int col = (vis >= 0) ? (vis % cols) : 0;
    const int row = (vis >= 0) ? (vis / cols) : 0;
    const int top = a ? a->m.top : 0;
    if (x) *x = ST_LIST_X + ST_PAD + col * ST_GRID_STEP;
    if (y) *y = ST_LIST_Y + ST_PAD + (row - top) * ST_ROW_H;
    if (w) *w = st_card_w(a);
    if (h) *h = ST_CARD_H;
}

static int inside(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

/* 命中测试的反解（方案 §3 的最后一行）：
 *   col = (mx - ST_LIST_X - ST_PAD) / (ST_CARD_W + ST_GAP)，行号同理由 scroll_y 还原。
 * ★ 落在列/行**间隙**里不算命中（取模判定），越界也不算 —— 绝不"挨着就算点中"。 */
int st_hit_card(struct StApp* a, int mx, int my) {
    if (!a) return -1;
    const int cols = (a->cols > 0) ? a->cols : 1;
    if (!inside(mx, my, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a))) return -1;
    const int lx = mx - (ST_LIST_X + ST_PAD);
    const int ly = my - (ST_LIST_Y + ST_PAD);
    if (lx < 0 || ly < 0) return -1;
    const int col = lx / ST_GRID_STEP;
    if (col < 0 || col >= cols) return -1;
    if ((lx % ST_GRID_STEP) >= st_card_w(a)) return -1;  /* 列间隙（宽度随窗口夹取） */
    const int rowv = ly / ST_ROW_H;
    if (rowv < 0 || rowv >= ST_ROWS(a)) return -1;
    if ((ly % ST_ROW_H) >= ST_CARD_H) return -1;         /* 行间隙 */
    const int vi = (a->m.top + rowv) * cols + col;
    if (vi < 0 || vi >= a->m.nview) return -1;
    return vi;
}

/* ==================== 任务文件 clickrow：点「视口内第 n 张卡片」====================
 * 语义（沿用 56px 单列时代的约定，**0 基**，不改成 1 基）：
 *   n = 当前**可见视口**里第 n 个卡片槽（0..ST_CARDS_VIS(a)-1；行优先：先左后右、先上后下）。
 *   逻辑卡片号 = top*cols + n —— 也就是"滚到哪一屏，就点那一屏的第 n 张"。
 *   例：top=5 时 clickrow 1 = 第 5 行第 1 列那张（= 全局第 16 张）。
 *
 * 几何只有一个真源：矩形用 st_card_rect()（滚动量 top*ST_ROW_H 在里面已经减掉），
 * 命中判定用 st_hit_card() 反解 —— **点之前先反解一次**，解回同一张才真的点，
 * 所以打点里的 hit=/idx= 与真实命中永远一致（不存在"两套公式各算一遍"的余地）。
 *
 * 落不到可见视口里（n 超出一屏 / 卡片号越过 nview / 矩形出了列表区 / 详情面板开着）→ **不点**，
 * 打 hit=none 给 vis=0，并在 reason= 里说清是哪一种；打点里的 y 一律是可见区内的点
 * （ST_LIST_Y..ST_LIST_Y+ST_LIST_H(a)-1），不会出现 -500 这种负数：滚动量已在几何里扣掉，
 * 越界只降级成 vis=0，绝不偷偷点到别的卡片上（那会让 hit=/idx= 撒谎）。
 */
int st_click_card_slot(struct StApp* a, int slot) {
    if (!a) return -1;
    const int lg = (slot >= 0) ? (a->m.top * a->cols + slot) : -1;   /* 视口槽 -> 逻辑卡片号 */
    int x = 0, y = 0, w = 0, h = 0;
    if (lg >= 0) st_card_rect(a, lg, &x, &y, &w, &h);

    /* 点在卡片正文区（左上角往右 30 px、垂直居中）：与"真鼠标点卡片"落点同一类位置 */
    int cx = (lg >= 0) ? (x + 30) : 0;
    int cy = (lg >= 0) ? (y + h / 2) : 0;
    if (cy < ST_LIST_Y) cy = ST_LIST_Y;
    if (cy > ST_LIST_Y + ST_LIST_H(a) - 1) cy = ST_LIST_Y + ST_LIST_H(a) - 1;

    /* 可见性 + 反解自检：st_card_rect 算出来的矩形，用 st_hit_card 必须解回同一张卡片。
     * 详情面板是**模态**的（它盖住列表，st_click 会把点落成 detail-*）—— 那时卡片不可点，
     * 所以先如实拒绝，保证 clickrow 的 hit= 与随后 [STORE] click 行的 hit= 不打架。 */
    const int in_view = (!a->detail && lg >= 0 && lg < a->m.nview &&
                         y >= ST_LIST_Y && y + h <= ST_LIST_Y + ST_LIST_H(a));
    const int real = in_view ? st_hit_card(a, cx, cy) : -1;
    const int ok = (in_view && real == lg);
    const char* why = ok ? "ok"
                    : (a->detail ? "detail-open"
                    : (slot < 0 ? "bad-slot" : (in_view ? "geom" : "off-view")));

    printf("[STORE] clickrow n=%d card=%d row=%d col=%d x=%d y=%d hit=%s idx=%d vis=%d top=%d nview=%d reason=%s\n",
           slot, lg, (lg >= 0) ? (lg / a->cols) : -1, (lg >= 0) ? (lg % a->cols) : -1,
           cx, cy, ok ? "list-row" : "none", ok ? lg : -1, ok ? 1 : 0,
           a->m.top, a->m.nview, why);
    if (!ok) return -1;
    (void)st_click(a, cx, cy);        /* 与真鼠标同一条路：st_click 自己会再打 [STORE] click … 行 */
    return lg;
}

/* ==================== 动作：选中 / 悬停 ==================== */
/* 选中只脏**两张卡片**（旧选中 + 新选中），不再整列表重画 —— 旧实现 (v0.12.19) 是整列表，
 * 理由当时是"行高固定、代价恒定"；现在列表区 724×478 里有 9 张卡片，逐卡片脏区更省。 */
void st_action_setsel(struct StApp* a, int vis) {
    if (a->m.sel == vis) return;
    const int prev = a->m.sel;
    a->m.sel = vis;
    int x, y, w, h;
    if (prev >= 0) { st_card_rect(a, prev, &x, &y, &w, &h); st_dirty_add(&a->dirty, x, y, w, h); }
    if (vis >= 0)  { st_card_rect(a, vis, &x, &y, &w, &h);  st_dirty_add(&a->dirty, x, y, w, h); }
}

int st_hover(struct StApp* a, int mx, int my) {
    if (!a) return 0;
    a->ptr_x = mx;
    a->ptr_y = my;
    if (a->detail) return 0;              /* 详情面板是模态的：它盖住列表，不做卡片悬停 */
    const int prev = a->hot_card;
    const int hit = st_hit_card(a, mx, my);
    if (hit == prev) return 0;
    a->hot_card = hit;
    int x, y, w, h;
    if (prev >= 0) { st_card_rect(a, prev, &x, &y, &w, &h); st_dirty_add(&a->dirty, x, y, w, h); }
    if (hit >= 0)  { st_card_rect(a, hit, &x, &y, &w, &h);  st_dirty_add(&a->dirty, x, y, w, h); }
    /* 与 click / clickrow 同一个词表（list-row = 命中一张卡片 / none = 不在任何卡片上） */
    printf("[STORE] hover idx=%d prev=%d hit=%s top=%d\n",
           hit, prev, (hit >= 0) ? "list-row" : "none", a->m.top);
    return 1;
}

/* ==================== 分页：追加一页（浏览态）==================== */
/* 网格打点：cols/rows 都是**运行时**值（cols = a->cols，rows = ST_ROWS(a)）；
 * 900×560 / 3 列时与原打点**逐字相同**（cols=3 rows=3 card=200x112 gap=12 page=24 …）。 */
static void grid_report(struct StApp* a) {
    printf("[STORE] grid cols=%d rows=%d card=%dx%d gap=%d page=%d loaded=%d total=%d\n",
           a->cols, ST_ROWS(a), ST_CARD_W, ST_CARD_H, ST_GAP, ST_PAGE,
           a->m.n_loaded, a->m.total);
}

/* 追加脏区 = **新增行矩形**（从"追加前最后一个可见行"到列表区底部），绝不整列表/整窗。
 * 只有丢弃最早一页（buffer 满）时才整列表区重画一次（可见序整体位移，逐卡片脏区已无意义）。 */
static int st_append_db_page(struct StApp* a) {
    if (a->m.n_loaded >= a->m.total) return 0;
    struct VpIdxRec buf[ST_PAGE];
    int got = 0;
    const int page = a->m.page_next;
    const int rc = st_db_page(page, buf, ST_PAGE, &got);
    if (rc != ST_DB_OK || got <= 0) {
        printf("[STORE] page ERR page=%d rc=%d\n", page, rc);
        (void)fflush(0);
        a->m.page_next = page + 1;        /* 跳过坏页，避免同一个错页每帧重试（错误已如实打点） */
        return -1;
    }
    const int rows_before = st_model_rows(&a->m, a->cols);
    int dropped = 0;
    const int take = st_model_append(&a->m, buf, got, &dropped, a->cols);
    a->m.page_next = page + 1;
    st_model_counts(&a->m, a->cols, ST_ROWS(a));

    const int lw = ST_LIST_W(a), lh = ST_LIST_H(a);
    if (dropped > 0) {
        st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, lw, lh);
    } else {
        int y0 = ST_LIST_Y + ST_PAD + (rows_before - a->m.top) * ST_ROW_H;
        if (y0 < ST_LIST_Y) y0 = ST_LIST_Y;
        if (y0 < ST_LIST_Y + lh)
            st_dirty_add(&a->dirty, ST_LIST_X, y0, lw, ST_LIST_Y + lh - y0);
    }
    grid_report(a);
    return take;
}

/* "已加载卡片只剩最后一行可见"时自动拉下一页（浏览态）／下一段 --skip（搜索态）。
 * 搜索态由另一条路（vpm search）实现，见 st_search_submit。 */
static int st_search_submit(struct StApp* a, int skip);

static void maybe_lazy_load(struct StApp* a) {
    if (a->vcmd != ST_CMD_NONE) return;                 /* 有命令在跑，别排队 */
    const int rows = st_model_rows(&a->m, a->cols);
    if (rows <= 0) return;
    if (a->m.top + ST_ROWS(a) < rows) return;           /* 还有富余，不用拉 */
    if (a->m.search) {
        if (a->m.n_loaded >= a->m.hits) return;         /* 命中已全部取回 */
        if (a->m.n_loaded >= ST_PAGE_CAP) return;       /* 缓冲满（如实停住，不假装能无限拉） */
        (void)st_search_submit(a, a->m.n_loaded);
        return;
    }
    (void)st_append_db_page(a);
}

/* ==================== 动作：重载第 1 页（update/refresh 的收尾）====================
 * ★ 任务书要求：update/refresh 的 ##ST-DONE **必须**走这一步，304/无变化也一样 ——
 *   因为"没有变化"是指源侧没有新 stanza，索引仍然被整份重建过（rename 生效），
 *   商店必须重新打开它、重读第 1 页、重建分类计数、清脏区、重绘四个分区。
 */
int st_action_reload(struct StApp* a, const char* why) {
    struct StModel* m = &a->m;
    /* 详情面板若开着：按**包名**记住它，重载后同名还在就继续开着（不按旧下标硬套，
     * 因为整份索引重读之后下标与记录的对应关系属于"读出来的事实"，不该被假设） */
    char keep[VPIDX_NAME];
    keep[0] = 0;
    if (a->detail && a->detail_pkg >= 0 && a->detail_pkg < m->n_loaded) {
        int i = 0;
        while (m->pg[a->detail_pkg].name[i] && i < (int)sizeof(keep) - 1) {
            keep[i] = m->pg[a->detail_pkg].name[i];
            i++;
        }
        keep[i] = 0;
    }

    const int rc = st_db_open();
    st_model_clear(m);                       /* 清空已加载页（search/hits/top/sel 一起归零） */
    m->total = (rc == ST_DB_OK) ? st_db_total() : 0;
    m->kw[0] = 0;                            /* 回"索引浏览"态：搜索框与结果页一起清掉 */
    a->kwcaret = 0;
    int got = 0;
    if (rc == ST_DB_OK && m->total > 0) {
        if (st_db_page(1, m->pg, ST_PAGE, &got) == ST_DB_OK && got > 0) {
            m->n_loaded = got;
            m->page_next = 2;
        } else {
            m->page_next = 1;
        }
    } else {
        m->page_next = 1;
    }
    a->cols = st_cols(ST_WIN_W(a));          /* ★ 列数按**当前**窗口重算（reload 时也算一次） */
    st_model_counts(m, a->cols, ST_ROWS(a));
    m->top = 0;
    m->sel = -1;
    a->hot_card = -1;
    a->detail_pkg = -1;
    if (keep[0]) {
        const int k = st_model_find(m, keep);
        if (k >= 0) { a->detail_pkg = k; a->detail = 1; }
        else a->detail = 0;                  /* 记录没了就如实关掉面板（不显示幽灵详情） */
    } else {
        a->detail = 0;
    }

    int inst = 0;
    for (int i = 0; i < m->n_loaded; i++)
        if (st_model_state(&m->pg[i]) != ST_AVAIL) inst++;

    /* 打点（顺序固定：render → repo → cats → grid；验收脚本按行 grep） */
    printf("[STORE] render refresh=%s page=1 pkgs=%d shown=%d\n",
           why ? why : "auto", m->total, m->n_loaded);
    printf("[STORE] repo cmd=list packages=%d installed=%d rc=%d lines=%d src=db\n",
           m->total, inst, a->vcmd_code, a->vcmd_lines);
    /* ★ v0.14.1：**前缀改成 `[STORE] reload cats …`**（原来与任务命令 `cats` 打的是同一串）。
     *   为什么必须区分（实测踩到）：宿主的截图同步标记就是 `[STORE] cats `（见
     *   tests/appstore_icon_test.py:676 "等到第一条 [STORE] cats 再连拍"），而本行在**开机第一次
     *   reload** 就会打出来 —— 于是验收脚本在"还没装任何图标包"的时刻就截图，三张卡片只是色块，
     *   像素判据（a9 覆盖率>=0.5）必然红，而实现其实是好的（install 之后 decode ok + blit 都在）。
     *   `cats` 这个 token 的契约是"任务命令 cats 打分类计数"（tests/appstore64_test.py 的 R7 判据），
     *   所以这里用 `reload cats` 保留全部数字、只把**标记**分开：两边都还能按自己的语义 grep。
     *   ★ 数字一个都没少（all/installed/upgradable/native/linux/windows/total）。 */
    printf("[STORE] reload cats all=%d installed=%d upgradable=%d native=%d linux=%d windows=%d total=%d\n",
           m->cnt[ST_CAT_ALL], m->cnt[ST_CAT_INST], m->cnt[ST_CAT_UPG],
           m->cnt[ST_CAT_NATIVE], m->cnt[ST_CAT_LINUX], m->cnt[ST_CAT_WINDOWS], m->total);
    grid_report(a);

    /* 强制刷新 = 允许 full=1 的三种场合之一（首屏 / 本行 / 列数变化的那次 resize）：
     * 清脏区后整窗重绘（尺寸用**当前**窗口，不是 900×560）。 */
    st_dirty_reset(&a->dirty);
    st_dirty_add(&a->dirty, 0, 0, ST_WIN_W(a), ST_WIN_H(a));
    return rc;
}

/* ==================== 动作：窗口尺寸变了（★ v0.14.1 §B6/§B8）====================
 * 触发链：wm 拖边/拖角 -> 35 号 wl_surface_resize -> 内核改 s->w/h 并投一条
 *   V64_WL_EV_RESIZE（复用 40 B 结构：ev.x = 新 w、ev.y = 新 h）-> store_main.c 的事件分派
 *   调本函数。
 *
 * 校验顺序（三条 reject 分支都**不改本地尺寸** —— 画布尺寸与内核 surface 尺寸绝不脱节）：
 *   ① w<=0 或 h<=0                            -> reason=invalid
 *   ② (long)w*h > ST_CAP_PX(1048576)          -> reason=overflow（4 MiB 缓冲装不下）
 *   ③ (long)w*h*4 > ST_BYTES（= 内核 35 号的缓冲闸门公式）-> reason=enospc
 *      ★ ③ 是本地复算，**不**在这里再调 35 号：那条 syscall 会为尺寸真的变化**再投一条事件**
 *        （回执），而拖拽时一帧内收到多条（A=1000、B=1100，内核已在 1100）会让"应用 A ->
 *        改回 1000 -> 新事件 -> 应用 B -> 改回 1100 -> 新事件 …"永不收敛。详见 ③ 那段的长注释。
 *
 * 通过之后：
 *   a->cv.w/h = w/h（**画布尺寸唯一真源**，shm 不重映射：按上限 4 MiB 一次性分配过）
 *   新列数 = st_cols(w)；与 a->cols 不同即 changed=1：
 *     st_model_counts(a->cols, ST_ROWS) + top=0 + hot_card=-1 + 整窗 damage 一次
 *     （§B8 明文允许的**唯一**整窗 damage）。
 *   changed=0：只按新 w/h 重排，damage **真正变了的四块**（顶栏右锚按钮 / 状态栏右锚进度条 /
 *     新露出的右边带或下边带 / 被顶走的日志与详情面板），不做 st_dirty_reset、不做 st_paint_all。
 *     ★ 如实说明：damage 只维护**包围盒**（见 st.h 的 StDirty 段），而右锚控件真的移动了，
 *       所以这些矩形的 bbox 合并后很可能仍覆盖整窗 —— 那是"窗口尺寸变了"的几何事实，
 *       不是"没变也整窗刷"；changed=0 的路径里**没有**任何整窗 st_dirty_add。
 */
int st_action_resize(struct StApp* a, int w, int h) {
    if (!a) return -1;

    /* ① 参数：非正数直接拒（inner 尺寸不会为 0，除非合成器那边坏了） */
    if (w <= 0 || h <= 0) {
        printf("[STORE] resize reject reason=invalid want=%dx%d px=%d cap=%d\n",
               w, h, 0, ST_CAP_PX);
        return -1;
    }
    /* ② 像素上限：用 long 算，绝不在这里回绕（w/h 各自已经被内核夹到 <= cap，但商店不假设上游） */
    const long px64 = (long)w * (long)h;
    if (w > ST_CAP_PX || h > ST_CAP_PX || px64 > (long)ST_CAP_PX) {
        printf("[STORE] resize reject reason=overflow want=%dx%d px=%d cap=%d\n",
               w, h, (px64 > 0x7FFFFFFFL) ? 0x7FFFFFFF : (int)px64, ST_CAP_PX);
        return -2;
    }
    /* ③ 缓冲闸门：**内核 35 号用的是同一个公式**（w*h*4 <= 该 surface 的 shm 可用字节），
     *   这里在本地把它复算一遍（ST_BYTES = ST_CAP_PX*4 = 4 MiB），装不下就如实拒绝、
     *   **本地尺寸一个像素都不动**（画布与 surface 绝不脱节）。
     *   ★★ 为什么不在这里再调一次 35 号 wl_surface_resize(w,h)（重要的取舍，实测推演过）：
     *     那条 syscall 在尺寸**真的变了**的时候会**再投一条 RESIZE 事件**（内核的"回执"）。
     *     而拖边时一次 dispatch 里收到 2 条以上事件是常态（A=1000、B=1100，内核已经在 1100）：
     *       应用 A(1000) -> 调 35 -> 内核被改回 1000 -> 新事件 C(1000) 入队
     *       应用 B(1100) -> 调 35 -> 内核改回 1100 -> 新事件 D(1100) 入队
     *       应用 C(1000) -> 调 35 -> ... 队列**永远排不空**，商店与 wm 互相把对方拽回去。
     *     事件本身**就是内核已经改过 s->w/h 的回执**（上游已经做过同样的校验），所以这里以
     *     事件为权威、只做本地闸门；enospc 因此是"理论上可达、本配置下恒不触发"的护栏
     *     （ST_BYTES 恰好等于上限，合法 w*h 永远装得下）。 */
    if ((long)w * (long)h * 4L > (long)ST_BYTES) {
        printf("[STORE] resize reject reason=enospc want=%dx%d px=%d cap=%d\n",
               w, h, (int)px64, ST_CAP_PX);
        return -3;
    }

    const int old_w = ST_WIN_W(a), old_h = ST_WIN_H(a);
    const int old_cols = a->cols;
    const int old_logp_h = ST_LOGP_H(a);
    const int old_det_h = ST_DET_H(a);

    /* 通过：先改画布尺寸，再算新的布局量（下面所有 ST_*(a) 立刻按新尺寸取值） */
    a->cv.w = w;
    a->cv.h = h;
    a->cols = st_cols(w);
    const int changed = (a->cols != old_cols) ? 1 : 0;

    if (changed) {
        /* 列数变了：可见序的"行"含义整体变了 -> 重算 + 回到第一行 + 清悬停 */
        st_model_counts(&a->m, a->cols, ST_ROWS(a));
        a->m.top = 0;
        a->hot_card = -1;
        st_dirty_add(&a->dirty, 0, 0, w, h);            /* 唯一允许的整窗 damage（§B8） */
    } else {
        /* 列数没变：只重排。damage 只标**真的变了**的地方，逐条都能说出理由。
         * top 仍要夹回合法范围：列数没变，但"一屏能放几行"随高度变了（max_top 跟着变）。 */
        {
            const int mt = st_model_max_top(&a->m, a->cols, ST_ROWS(a));
            if (a->m.top > mt) a->m.top = mt;
            if (a->m.top < 0) a->m.top = 0;
        }
        st_dirty_add(&a->dirty, 0, 0, w, ST_TOP_H);                        /* 顶栏：右锚按钮挪了 */
        st_dirty_add(&a->dirty, 0, h - ST_STATUS_H, w, ST_STATUS_H);       /* 状态栏：进度条右锚 */
        if (w > old_w)                                                     /* 变宽：右边新露出的带 */
            st_dirty_add(&a->dirty, old_w, 0, w - old_w, h);
        if (h > old_h)                                                     /* 变高：下边新露出的带 */
            st_dirty_add(&a->dirty, 0, old_h, w, h - old_h);
        if (a->logopen && ST_LOGP_H(a) != old_logp_h) {                    /* 日志面板跟着列表底下走 */
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y + ST_LIST_H(a) - old_logp_h,
                         ST_LIST_W(a), old_logp_h);
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LOGP_Y(a), ST_LIST_W(a), ST_LOGP_H(a));
        }
        if (a->detail && ST_DET_H(a) != old_det_h) {                        /* 详情面板可能被高度夹住 */
            st_dirty_add(&a->dirty, ST_DET_X(a), ST_DET_Y, ST_DET_W(a), old_det_h);
            st_dirty_add(&a->dirty, ST_DET_X(a), ST_DET_Y, ST_DET_W(a), ST_DET_H(a));
        }
        /* 列表区右/下边界也变了（背景色块），一并纳入（grow 时已被上面两条带覆盖，这里补齐 shrink） */
        if (w < old_w || h < old_h)
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
    }

    /* 打点（测试按这两行计数）：cards = 一屏可见卡片槽数 = cols*rows */
    printf("[STORE] resize w=%d h=%d cols=%d cards=%d px=%d changed=%d\n",
           w, h, a->cols, ST_CARDS_VIS(a), w * h, changed);
    return 0;
}

/* ==================== 动作：vpm 命令 ==================== */
/* ★ update 是**唯一**能重建落盘索引（/var/lib/vpm/index/vpm.db）的命令；
 *   收尾后 st_action_on_done 会调 st_action_reload 重载第 1 页。
 *   v0.14.0 起商店**不再**跑 `vpm list --json` —— 那条全量灌数组的链路整体删除。 */
int st_action_update(struct StApp* a) {
    if (a->vcmd != ST_CMD_NONE) {
        printf("[STORE] update skipped busy cmd=%d\n", a->vcmd);
        return -1;
    }
    a->vcmd = ST_CMD_UPDATE;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    printf("[STORE] vpm spawn cmd=update arg=-\n");
    if (st_run_submit_named("update", "update") != 0) {
        printf("[STORE] FAILED stage=submit cmd=update\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    return 0;
}

/* 顶栏「刷新索引」/ 任务文件 refresh：与 update 同一条路（重建索引 + 重载第 1 页）。 */
int st_action_refresh(struct StApp* a) {
    int rc = st_action_update(a);
    printf("[STORE] refresh cmd=update rc=%d\n", rc);
    return rc;
}

int st_action_install(struct StApp* a, const char* name) {
    if (!name || !name[0]) return -1;
    int i = 0;
    while (name[i] && i < ST_NAME_MAX - 1) { a->vname[i] = name[i]; i++; }
    a->vname[i] = 0;
    a->vcmd = ST_CMD_INSTALL;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    st_logf(a, ">>> 安装 %s（vpm install）", a->vname);
    printf("[STORE] vpm spawn cmd=install arg=%s\n", a->vname);
    char line[ST_NAME_MAX + 12];
    (void)st_fmt(line, (int)sizeof(line), "install %s", a->vname);
    if (st_run_submit_named(line, "install") != 0) {
        printf("[STORE] FAILED stage=submit cmd=install\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    a->logopen = 1;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
    st_dirty_add(&a->dirty, 0, ST_WIN_H(a) - ST_STATUS_H, ST_WIN_W(a), ST_STATUS_H);   /* 状态栏：进度条 */
    return 0;
}

int st_action_remove(struct StApp* a, const char* name) {
    if (!name || !name[0]) return -1;
    int i = 0;
    while (name[i] && i < ST_NAME_MAX - 1) { a->vname[i] = name[i]; i++; }
    a->vname[i] = 0;
    a->vcmd = ST_CMD_REMOVE;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    st_logf(a, ">>> 卸载 %s（vpm remove）", a->vname);
    printf("[STORE] vpm spawn cmd=remove arg=%s\n", a->vname);
    char line[ST_NAME_MAX + 12];
    (void)st_fmt(line, (int)sizeof(line), "remove %s", a->vname);
    if (st_run_submit_named(line, "remove") != 0) {
        printf("[STORE] FAILED stage=submit cmd=remove\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    a->logopen = 1;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
    st_dirty_add(&a->dirty, 0, ST_WIN_H(a) - ST_STATUS_H, ST_WIN_W(a), ST_STATUS_H);
    return 0;
}

/* ==================== 搜索（★ 落盘流式，不在内存里过滤全库）====================
 * 命令形态（方案 §2.4，vpm 侧实现由另一路负责；商店只负责发与解析）：
 *   search --json --limit 24 --skip <m> <kw>
 * 语义：vpm 按 4 KiB 块顺序扫**落盘索引记录区**，命中够 limit 条就停；skip 跳过的也是"命中"。
 * 所以商店可以一直滚到底再发 --skip <已取回条数> 拉下一段 —— 记忆里永远只有 ≤ ST_PAGE_CAP 条。
 */
static int st_search_submit(struct StApp* a, int skip) {
    if (a->vcmd != ST_CMD_NONE) {
        printf("[STORE] search skipped busy cmd=%d\n", a->vcmd);
        return -1;
    }
    a->vcmd = ST_CMD_SEARCH;
    a->vskip = skip;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    a->vjson_n = 0;
    a->vjson[0] = 0;
    char line[96];
    (void)st_fmt(line, (int)sizeof(line), "search --json --limit %d --skip %d %s",
                 ST_PAGE, skip, a->m.kw);
    printf("[STORE] vpm spawn cmd=search arg=--json --limit %d --skip %d kw=%s\n",
           ST_PAGE, skip, a->m.kw);
    if (st_run_submit_named(line, "search") != 0) {
        printf("[STORE] FAILED stage=submit cmd=search\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    return 0;
}

int st_action_search(struct StApp* a, const char* kw) {
    int i = 0;
    if (!kw) kw = "";
    while (kw[i] && i < ST_KW_MAX - 1) { a->m.kw[i] = kw[i]; i++; }
    a->m.kw[i] = 0;
    a->m.top = 0;
    a->m.sel = -1;
    a->kwcaret = i;                 /* 光标跟到词尾（Enter 搜索之后接着打字） */
    st_dirty_add(&a->dirty, 0, 0, ST_WIN_W(a), ST_TOP_H);
    if (!a->m.kw[0]) {
        /* 空词 = 回到索引浏览（重新读第 1 页；不是"在内存里过滤"） */
        (void)st_action_reload(a, "clear");
        return 0;
    }
    return st_search_submit(a, 0);
}

/* 把 vpm 的 JSON 记录（search --json 的输出）逐对象装进 VpIdxRec。
 * 只在**本次命令的输出缓冲**里扫（a->vjson），不碰索引文件、也不扫全库。 */
static int json_to_recs(const char* json, struct VpIdxRec* out, int cap) {
    if (!json || !out || cap <= 0) return 0;
    const char* starts[ST_PAGE_CAP];
    const int want = (cap > ST_PAGE_CAP) ? ST_PAGE_CAP : cap;
    const int n = st_json_objects(json, starts, want);
    int got = 0;
    for (int i = 0; i < n && got < cap; i++) {
        struct VpIdxRec r;
        memset(&r, 0, sizeof(r));
        if (!st_json_str(starts[i], "name", r.name, VPIDX_NAME)) continue;
        if (!st_json_str(starts[i], "version", r.ver, VPIDX_VER_S))
            (void)st_json_str(starts[i], "ver", r.ver, VPIDX_VER_S);
        (void)st_json_str(starts[i], "type", r.type, VPIDX_TYPE);
        (void)st_json_str(starts[i], "summary", r.summary, VPIDX_SUM);
        /* ★ v0.14.1：搜索结果的对象也带 icon（vpm search --json 的尾部字段）。
         *   拿到就进模型 -> 卡片能画真图标；拿不到就留空串 -> 回退色块（不猜）。 */
        (void)st_json_str(starts[i], "icon", r.icon, VPIDX_ICON);
        int sz = 0;
        if (st_json_int(starts[i], "size", &sz) && sz > 0) r.size = (uint32_t)sz;
        r.state = VPIDX_ST_AVAIL;
        {
            char st[16];
            if (st_json_str(starts[i], "state", st, (int)sizeof(st))) {
                if (st[0] == 'i') r.state = VPIDX_ST_INST;
                else if (st[0] == 'u') r.state = VPIDX_ST_UPG;
            }
        }
        out[got++] = r;
    }
    return got;
}

/* 搜索结果页落地：base = 本次提交的 --skip（0 = 新搜索，>0 = 拉下一段） */
static void st_search_done(struct StApp* a, int code) {
    const int base = (a->vskip > 0) ? a->vskip : 0;
    struct VpIdxRec tmp[ST_PAGE];
    int hits = 0;
    if (!st_json_int(a->vjson, "hits", &hits)) {
        if (!st_json_int(a->vjson, "total", &hits)) hits = 0;
    }
    if (base == 0) {
        a->m.n_loaded = 0;
        a->m.nview = 0;
        a->m.hits = 0;
        a->m.top = 0;
        a->m.sel = -1;
        a->hot_card = -1;
    }
    int got = 0;
    if (a->m.n_loaded < ST_PAGE_CAP) {
        const int before = a->m.n_loaded;
        got = json_to_recs(a->vjson, tmp, ST_PAGE_CAP - before);
        if (got > 0) {
            int dropped = 0;
            (void)st_model_append(&a->m, tmp, got, &dropped, a->cols);
        }
    }
    a->m.search = 1;
    a->m.hits = (hits > 0) ? hits : a->m.n_loaded;
    a->m.page_next = a->m.n_loaded;        /* 搜索页：下一次的 --skip */
    st_model_counts(&a->m, a->cols, ST_ROWS(a));
    if (base == 0) a->m.top = 0;
    printf("[STORE] search kw=%s hits=%d shown=%d skip=%d\n",
           a->m.kw, a->m.hits, got, base);
    if (code != 0) printf("[STORE] search rc=%d kw=%s\n", code, a->m.kw);
    grid_report(a);
    /* 结果集变了 → 列表区整块重画（list_h < 窗口高，仍不是整窗） */
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
    st_dirty_add(&a->dirty, 0, ST_WIN_H(a) - ST_STATUS_H, ST_WIN_W(a) - 240, ST_STATUS_H);
}

/* ==================== 动作：打开包文件 / 详情 ==================== */
int st_action_open(struct StApp* a, const char* path) {
    printf("[STORE] open file=%s mode=detail\n", path ? path : "-");
    a->detail = 1;

    /* 从文件名猜包名：去掉目录、去掉扩展名、去掉 "_<版本>" / "-<版本>" 尾巴。
     * 只有"名字对得上**已加载记录**"时才展示详情 —— 猜不出来就如实说索引里没有。 */
    char base[ST_NAME_MAX];
    int b = 0;
    if (path) {
        const char* nm = path;
        for (const char* p = path; *p; p++) if (*p == '/' || *p == '\\') nm = p + 1;
        while (nm[b] && nm[b] != '.' && b < (int)sizeof(base) - 1) { base[b] = nm[b]; b++; }
    }
    base[b] = 0;
    for (int i = 0; base[i]; i++) {
        if (base[i] == '_') { base[i] = 0; break; }
        if (base[i] == '-' && base[i + 1] >= '0' && base[i + 1] <= '9') { base[i] = 0; break; }
    }

    const int idx = st_model_find(&a->m, base);
    a->detail_pkg = idx;
    if (idx >= 0) {
        const struct VpIdxRec* r = &a->m.pg[idx];
        printf("[STORE] detail name=%s version=%s type=%s size=%u\n",
               r->name, r->ver, r->type[0] ? r->type : "-", (unsigned)r->size);
    } else {
        printf("[STORE] detail name=%s version=- type=- size=0\n", base);
    }
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
    return idx;
}

/* 命令结束的统一回调（store_main.c 在收到 runner 的 ##ST-DONE 时调） */
void st_action_on_done(struct StApp* a, int code) {
    const int cmd = a->vcmd;
    a->vcmd = ST_CMD_NONE;
    a->vcmd_code = code;

    if (cmd == ST_CMD_UPDATE) {
        printf("[STORE] repo cmd=update rc=%d lines=%d\n", code, a->vcmd_lines);
        /* ★ v0.14.1：update 把索引**整份重建**（记录里的 icon 全可能变）-> 图标缓存**整片**清。
         *   与 install/remove 的"按包清"不同：那两条只影响一个包的文件，不该连累别人的缓存。 */
        (void)st_img_cache_clear(0);
        /* ★ 不管 304/无变化还是真的改了：一律重载第 1 页并重绘（任务书硬要求） */
        (void)st_action_reload(a, "auto");
        return;
    }
    if (cmd == ST_CMD_SEARCH) {
        st_search_done(a, code);
        return;
    }
    if (cmd == ST_CMD_INSTALL || cmd == ST_CMD_REMOVE) {
        const int pkg = st_model_find(&a->m, a->vname);
        const char* state = (pkg >= 0)
            ? (st_model_state(&a->m.pg[pkg]) == ST_AVAIL ? "available" : "installed")
            : "unknown";
        if (cmd == ST_CMD_INSTALL)
            printf("[STORE] install done name=%s code=%d state=%s progress=%d\n",
                   a->vname, code, (code == 0) ? "installed" : state, a->pct);
        else
            printf("[STORE] remove done name=%s code=%d state=%s\n", a->vname, code,
                   (code == 0) ? "available" : state);
        st_logf(a, "<<< %s %s code=%d", cmd == ST_CMD_INSTALL ? "安装" : "卸载", a->vname, code);
        /* ★ v0.14.1：安装/卸载之后**按包清**图标缓存（不是整片清）—— 图标文件可能刚出现
         *   （installed 才有包内文件）或刚消失。只丢掉 path 里含 "/<pkg>/" 的槽，
         *   别的包的图标照旧命中（打点 `[STORE] icon clear scope=<pkg> n=<n>`）。 */
        (void)st_img_cache_clear(a->vname);
        (void)st_action_reload(a, "auto");   /* 立刻重载：不重启就能看到 available -> installed */
    }
}

/* ==================== 点击 ====================
 * ★ 点击是**键盘焦点**的唯一迁移点（与内核 ev64_route64 的"指针按下才迁焦点"同一条设计）：
 *   点搜索框 = 拿走焦点，点别处 = 放掉焦点。外壳 st_click 做这件事，真正的分派在
 *   st_click_body 里（它有很多提前 return，放外壳里才漏不掉）。 */
static int st_click_body(struct StApp* a, int x, int y) {
    /* 详情面板优先（它是模态的） */
    if (a->detail) {
        /* ★ v0.14.1：详情面板的命中矩形与 st_paint_detail 用**同一组派生量**（dx/dy/dw/dh） */
        const int dx = ST_DET_X(a), dy = ST_DET_Y, dw = ST_DET_W(a), dh = ST_DET_H(a);
        const int by = dy + dh - 58;
        const int pkg = a->detail_pkg;
        const int has = (pkg >= 0 && pkg < a->m.n_loaded);
        if (inside(x, y, dx + 22, by, st_det_act_w(a), 38)) {
            printf("[STORE] click x=%d y=%d hit=detail-action idx=%d\n", x, y, pkg);
            if (has) {
                if (st_model_state(&a->m.pg[pkg]) == ST_AVAIL)
                    (void)st_action_install(a, a->m.pg[pkg].name);
                else
                    (void)st_action_remove(a, a->m.pg[pkg].name);
            }
            return 1;
        }
        if (inside(x, y, st_det_btn_x(a), by, 104, 38) ||
            !inside(x, y, dx, dy, dw, dh)) {
            printf("[STORE] click x=%d y=%d hit=detail-close idx=-1\n", x, y);
            a->detail = 0;
            a->detail_pkg = -1;
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
            return 1;
        }
        printf("[STORE] click x=%d y=%d hit=detail-body idx=%d\n", x, y, a->detail_pkg);
        return 1;
    }

    /* 顶栏：搜索框 / 日志 / 刷新 */
    if (inside(x, y, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W(a), ST_SEARCH_H)) {
        printf("[STORE] click x=%d y=%d hit=search idx=-1\n", x, y);
        return 1;               /* 焦点已由 st_click 外壳迁移过来 */
    }
    if (inside(x, y, ST_BTN_LOG_X(a), ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H)) {
        printf("[STORE] click x=%d y=%d hit=btn-log idx=-1\n", x, y);
        st_ui_layout_log(a);
        st_dirty_add(&a->dirty, 0, 0, ST_WIN_W(a), ST_TOP_H);
        return 1;
    }
    if (inside(x, y, ST_BTN_REF_X(a), ST_BTN_Y, ST_BTN_REF_W, ST_BTN_H)) {
        printf("[STORE] click x=%d y=%d hit=btn-refresh idx=-1\n", x, y);
        (void)st_action_refresh(a);
        return 1;
    }

    /* 侧栏分类。★ 脏区**收窄**（v0.12.19 是"侧栏整条 478 + 列表 + 状态栏整条 900"并成一块
     * y0=52..530 的巨块）：分类切换真正会变的是
     *   ① 旧分类条目高亮（160×36）② 新分类条目高亮（160×36）
     *   ③ 列表区内容（list_h < 窗口高）④ 状态栏的**文字**部分（进度条不变，所以只到 win_w-240）。 */
    for (int i = 0; i < ST_CATS; i++) {
        int nx, ny, nw, nh;
        st_nav_rect(a, i, &nx, &ny, &nw, &nh);
        if (inside(x, y, nx, ny, nw, nh)) {
            printf("[STORE] click x=%d y=%d hit=nav idx=%d\n", x, y, i);
            const int old = a->m.cat;
            st_model_set_cat(&a->m, i, a->cols, ST_ROWS(a));
            a->hot_card = -1;
            if (old >= 0) { int ox, oy, ow, oh; st_nav_rect(a, old, &ox, &oy, &ow, &oh);
                            st_dirty_add(&a->dirty, ox, oy, ow, oh); }
            if (i != old) st_dirty_add(&a->dirty, nx, ny, nw, nh);
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
            st_dirty_add(&a->dirty, 0, ST_WIN_H(a) - ST_STATUS_H, ST_WIN_W(a) - 240, ST_STATUS_H);
            maybe_lazy_load(a);
            return 1;
        }
    }

    /* 卡片：点 = 选中 + 进详情（保留现有详情/日志面板逻辑） */
    if (inside(x, y, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a))) {
        const int vi = st_hit_card(a, x, y);
        if (vi >= 0) {
            const int rec = a->m.view[vi];
            /* hit=list-row 这个名字从 56px 单列时代沿用下来：语义务实是"列表区里的一张卡片" */
            printf("[STORE] click x=%d y=%d hit=list-row idx=%d\n", x, y, vi);
            st_action_setsel(a, vi);
            (void)st_action_open(a, a->m.pg[rec].name);
            return 1;
        }
        printf("[STORE] click x=%d y=%d hit=list-empty idx=-1\n", x, y);
        return 1;
    }
    printf("[STORE] click x=%d y=%d hit=none idx=-1\n", x, y);
    return 0;
}

/* ==================== 滚轮 / 滚动条带搬运 ==================== */
/* 把列表区内容整体**上移** dy 像素（= 往下滚）：只在自家 shm 里搬，一个像素都不提交内核。
 * 调用方随后只把"新露出的那一条带"标脏（st_scroll 里那两行 st_dirty_add）。 */
static void list_shift_up(struct StApp* a, int dy) {
    const int cw = ST_WIN_W(a), lh = ST_LIST_H(a);      /* ★ 行距 = 当前窗口宽 */
    if (!a->px || dy <= 0 || dy >= lh) return;
    const size_t bytes = (size_t)ST_LIST_W(a) * sizeof(uint32_t);
    for (int y = ST_LIST_Y; y + dy < ST_LIST_Y + lh; y++) {
        uint32_t* dst = a->px + (unsigned long)y * (unsigned long)cw + ST_LIST_X;
        const uint32_t* src = dst + (unsigned long)dy * (unsigned long)cw;
        memmove(dst, src, bytes);
    }
}

/* 内容整体下移 dy 像素（= 往上滚）；从下往上搬，避免覆盖未搬的源行 */
static void list_shift_down(struct StApp* a, int dy) {
    const int cw = ST_WIN_W(a), lh = ST_LIST_H(a);
    if (!a->px || dy <= 0 || dy >= lh) return;
    const size_t bytes = (size_t)ST_LIST_W(a) * sizeof(uint32_t);
    for (int y = ST_LIST_Y + lh - 1; y - dy >= ST_LIST_Y; y--) {
        uint32_t* dst = a->px + (unsigned long)y * (unsigned long)cw + ST_LIST_X;
        const uint32_t* src = dst - (unsigned long)dy * (unsigned long)cw;
        memmove(dst, src, bytes);
    }
}

int st_scroll(struct StApp* a, int n) {
    const int before = a->m.top;
    const int maxtop = st_model_max_top(&a->m, a->cols, ST_ROWS(a));
    int after = before + n;
    if (after < 0) after = 0;
    if (after > maxtop) after = maxtop;
    const int dtop = after - before;
    const int repaint = (dtop != 0) ? ((dtop > 0 ? dtop : -dtop) * ST_ROW_H) : 0;

    if (dtop != 0) {
        const int prev_hot = a->hot_card;
        a->hot_card = -1;
        const int dy = (dtop > 0 ? dtop : -dtop) * ST_ROW_H;
        if (!a->detail && !a->logopen && dy < ST_LIST_H(a)) {
            /* ★ 滚动条带搬运：先 memmove，再只标**新露出的条带**
             *   往下滚（内容上移）→ 露出的是底部一条：y = ST_LIST_Y + ST_LIST_H(a) - dy, h = dy
             *   往上滚（内容下移）→ 露出的是顶部一条：y = ST_LIST_Y,                 h = dy */
            a->m.top = after;
            if (dtop > 0) {
                list_shift_up(a, dy);
                st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y + ST_LIST_H(a) - dy, ST_LIST_W(a), dy);
            } else {
                list_shift_down(a, dy);
                st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), dy);
            }
        } else {
            /* 面板打开（或一次滚超过一屏）：列表区整体重画 —— 高 list_h < 窗口高，仍不是整窗 */
            a->m.top = after;
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
        }
        /* 悬停高亮：内容搬走了，旧高亮的像素也跟着搬 ——
         *   把"旧悬停卡片的新位置"标脏一次清掉，再按**最近一次指针位置**重新判定悬停。 */
        if (prev_hot >= 0) {
            int x, y, w, h;
            st_card_rect(a, prev_hot, &x, &y, &w, &h);
            if (y + h > ST_LIST_Y && y < ST_LIST_Y + ST_LIST_H(a)) st_dirty_add(&a->dirty, x, y, w, h);
        }
        {
            const int nh = st_hit_card(a, a->ptr_x, a->ptr_y);
            if (nh >= 0) {
                int x, y, w, h;
                st_card_rect(a, nh, &x, &y, &w, &h);
                st_dirty_add(&a->dirty, x, y, w, h);
                a->hot_card = nh;
            }
        }
        maybe_lazy_load(a);
    }

    /* repaint = 这次动作**提交出去的重绘高度**（滚动只重画新条带；夹住不动就是 0）。
     * 真正的 blit 由合成器那侧独立见证（[WM] blitpolicy … rect_px=），这两条互相印证。 */
    printf("[STORE] scroll from=%d to=%d rows=%d dy=%d repaint=%d blith=%d\n",
           before, after, n, (after - before) * ST_ROW_H, repaint, repaint);
    return after;
}

/* 点击外壳：唯一的**键盘焦点迁移点**（点搜索框拿走焦点，点别处放掉）。
 * 为什么放在外壳：st_click_body 里有 10 多个提前 return，逐个加清理必然漏一个。 */
int st_click(struct StApp* a, int x, int y) {
    a->ptr_x = x;
    a->ptr_y = y;
    const int on_kw = inside(x, y, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W(a), ST_SEARCH_H);
    if (on_kw && !a->kwfocus) {
        a->kwfocus = 1;
        printf("[STORE] kw focus=1 caret=%d kw=%s\n", a->kwcaret, a->m.kw);
        st_dirty_add(&a->dirty, 0, 0, ST_WIN_W(a), ST_TOP_H);
    } else if (!on_kw && a->kwfocus) {
        a->kwfocus = 0;
        printf("[STORE] kw focus=0\n");
        st_dirty_add(&a->dirty, 0, 0, ST_WIN_W(a), ST_TOP_H);
    }
    return st_click_body(a, x, y);
}

/* ==================== 键盘（真的能打字；没有输入法只有 ASCII）====================
 * 内核 ev64_key_press64 送来的 `code` 就是**解码后的字符**（kernel/input.cpp 的 kbd_map /
 * kbd_map_shift 已经做完 Shift/Caps 的换算），所以这里不需要任何扫描码表：
 *   0x20..0x7E  可打印 ASCII -> 插到光标处
 *   0x08        退格（kbd_map 里 Backspace 就是 '\b'）
 *   0x0A / 0x0D 回车 = 把 kw 交给 vpm search（落盘流式）
 *   V64_KEY_*   方向键/翻页/Esc 等特殊键
 * 焦点规则：只有搜索框有焦点（a->kwfocus）时字符才进 kw；否则方向键照旧滚列表。
 * 如实边界：**没有输入法**（内核 kbd_ime_available64() 恒 0），只能输入 ASCII。 */
static void kw_repaint(struct StApp* a) {
    /* 打字只影响搜索框本身（v0.14.0：过滤不在内存里做了，列表要等 vpm 回话才变） */
    st_dirty_add(&a->dirty, ST_SEARCH_X - 2, ST_SEARCH_Y - 2, ST_SEARCH_W(a) + 4, ST_SEARCH_H + 4);
}

int st_key(struct StApp* a, uint32_t code) {
    if (code == V64_KEY_ESC) {
        if (a->kwfocus) {                                  /* 先退焦点，再关面板，最后关窗 */
            a->kwfocus = 0;
            kw_repaint(a);
            printf("[STORE] key esc target=search kw=%s\n", a->m.kw);
            return 1;
        }
        if (a->detail) {
            a->detail = 0;
            a->detail_pkg = -1;
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a));
            printf("[STORE] key esc target=detail\n");
            return 1;
        }
        printf("[STORE] key esc target=window\n");
        a->quit = 1;
        return 1;
    }
    if (code == V64_KEY_LEFT) {
        if (a->kwfocus && a->kwcaret > 0) { a->kwcaret--; kw_repaint(a); }
        else (void)st_scroll(a, 0);
        return 1;
    }
    if (code == V64_KEY_RIGHT) {
        if (a->kwfocus) {
            int n = 0;
            while (a->m.kw[n]) n++;
            if (a->kwcaret < n) a->kwcaret++;
            kw_repaint(a);
        }
        return 1;
    }
    if (code == V64_KEY_DOWN) return st_scroll(a, 1) >= 0;
    if (code == V64_KEY_UP) return st_scroll(a, -1) >= 0;
    if (code == V64_KEY_PAGEDOWN) return st_scroll(a, ST_ROWS(a)) >= 0;
    if (code == V64_KEY_PAGEUP) return st_scroll(a, -ST_ROWS(a)) >= 0;

    /* ---- 文本编辑（只在搜索框有焦点时生效）---- */
    if (!a->kwfocus) return 0;
    int n = 0;
    while (a->m.kw[n]) n++;
    if (code == 0x08 || code == 0x7F) {                    /* 退格 / DEL */
        if (a->kwcaret > 0 && n > 0) {
            for (int i = a->kwcaret - 1; i < n; i++) a->m.kw[i] = a->m.kw[i + 1];
            a->kwcaret--;
            printf("[STORE] kw backspace caret=%d kw=%s\n", a->kwcaret, a->m.kw);
            kw_repaint(a);
            return 1;
        }
        return 1;
    }
    if (code == 0x0A || code == 0x0D) {                    /* 回车 = 把当前 kw 交给 vpm search */
        const int rc = st_action_search(a, a->m.kw);
        /* hits 由 vpm 回来之后才知道（[STORE] search 行在 st_search_done 里打）——
         * 这里**不猜**命中数，只如实说明命令有没有发出去。 */
        printf("[STORE] kw enter kw=%s queued=%d\n", a->m.kw, (rc == 0) ? 1 : 0);
        return 1;
    }
    if (code >= 0x20 && code <= 0x7E) {                    /* 可打印 ASCII */
        if (n >= ST_KW_MAX - 1) { printf("[STORE] kw full n=%d\n", n); return 1; }
        if (a->kwcaret < 0) a->kwcaret = 0;
        if (a->kwcaret > n) a->kwcaret = n;
        for (int i = n; i >= a->kwcaret; i--) a->m.kw[i + 1] = a->m.kw[i];
        a->m.kw[a->kwcaret] = (char)code;
        a->kwcaret++;
        printf("[STORE] kw type ch=%c caret=%d kw=%s\n", (char)code, a->kwcaret, a->m.kw);
        kw_repaint(a);
        return 1;
    }
    return 0;
}
