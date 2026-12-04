/* st_model.c - ★ v0.14.0：商店的数据模型（**一页记录** + 六个分类 + 可见序）
 *
 * 唯一数据来源有两条（都不含内存全量数组）：
 *   ① 索引页：st_db.c 按偏移读出来的一页 `struct VpIdxRec[24]`（浏览态的懒加载）；
 *   ② 搜索结果页：`vpm search --json --limit 24 --skip <m> <kw>` 的 JSON（st_input.c 解析）。
 *
 * 为什么模型里没有 `StPkg p[ST_MAX_PKGS]` 了（v0.14.0）：
 *   那道 64 条静态上限就是"5000 个软件进不来"的两道硬门之一（另一道在 vpm 侧的 4096）。
 *   现在内存里恒定是 `pg[ST_PAGE_CAP=96] * 200 B = 19200 B`，与全库条数无关。
 *
 * 关于分类：用户要求"分类展示 native / linux / windows 源"，而索引记录的 `type` 字段就是
 * 这个三值（vp_idx.h 明确写了 native | linux | windows），所以分类**从数据派生**，
 * 不写死一组假分类；"全部 / 已安装 / 可升级"是三种视图。
 * ★ 六个分类的计数**基于已加载记录**（`pg[]` 里那 96 条），另外单独打 `total=` 表示全库总数
 *   —— 绝不为了算计数把全库读进内存（见 st_input.c 的 cats 打点）。
 */
#include "st.h"
#include <string.h>

/* 只在本文件用到的比较/查找（不链 libc 的 str*：显式写出来更好核对） */
static int eq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* ASCII 不区分大小写的子串查找（中文按字节比较 —— 对 UTF-8 子串匹配是正确的）。
 * ★ v0.14.0：这条只用于**已加载页内**的分类/关键字过滤（例如先搜再切分类的二次筛选）；
 *   搜索本身走 vpm 的落盘流式接口，不在内存里扫全库。 */
static int icontains(const char* hay, const char* ned) {
    if (!hay || !ned || !ned[0]) return 1;
    for (const char* p = hay; *p; p++) {
        const char* a = p;
        const char* b = ned;
        while (*a && *b) {
            char x = *a, y = *b;
            if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
            if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
            if (x != y) break;
            a++; b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

const char* st_cat_name(int cat) {
    switch (cat) {
    case ST_CAT_ALL:     return "全部";
    case ST_CAT_INST:    return "已安装";
    case ST_CAT_UPG:     return "可升级";
    case ST_CAT_NATIVE:  return "native 源";
    case ST_CAT_LINUX:   return "linux 源";
    case ST_CAT_WINDOWS: return "windows 源";
    default:             return "?";
    }
}

/* 记录状态映射：VPIDX_ST_*（索引磁盘格式）-> ST_*（界面口径）。
 * 两边数值今天恰好相同，但**显式映射**：写侧改值时这里会编译不过/走不到默认分支，
 * 不会因为"数值撞对了"而静默错分类。 */
int st_model_state(const struct VpIdxRec* r) {
    if (!r) return ST_AVAIL;
    if (r->state == VPIDX_ST_INST) return ST_INST;
    if (r->state == VPIDX_ST_UPG)  return ST_UPG;
    return ST_AVAIL;
}

void st_model_init(struct StModel* m) {
    memset(m, 0, sizeof(*m));
    m->cat = ST_CAT_ALL;
    m->sel = -1;
    m->top = 0;
    m->page_next = 1;
    m->kw[0] = 0;
    m->search = 0;
}

void st_model_clear(struct StModel* m) {
    m->n_loaded = 0;
    m->nview = 0;
    m->top = 0;
    m->sel = -1;
    m->page_next = 1;
    m->hits = 0;
    m->search = 0;
    m->sources = 0;
    for (int i = 0; i < ST_CATS; i++) m->cnt[i] = 0;
}

static int in_cat(const struct StModel* m, int i, int cat) {
    const struct VpIdxRec* r = &m->pg[i];
    switch (cat) {
    case ST_CAT_ALL:     return 1;
    case ST_CAT_INST:    return st_model_state(r) == ST_INST || st_model_state(r) == ST_UPG;
    case ST_CAT_UPG:     return st_model_state(r) == ST_UPG;
    case ST_CAT_NATIVE:  return eq(r->type, "native");
    case ST_CAT_LINUX:   return eq(r->type, "linux");
    case ST_CAT_WINDOWS: return eq(r->type, "windows");
    default:             return 0;
    }
}

int st_model_match(const struct StModel* m, int i) {
    if (i < 0 || i >= m->n_loaded) return 0;
    if (!in_cat(m, i, m->cat)) return 0;
    if (m->kw[0] && !m->search) {
        /* 浏览态下的已加载页内过滤（例如先按分类切、再按词筛当前页）。
         * ★ 搜索结果页（m->search=1）**不再二次过滤**：结果集是 vpm 按落盘索引流式扫出来的，
         *   这里若再拿 name/summary 过一遍，会把 vpm 用别的匹配路径命中的条目悄悄吃掉。 */
        if (!icontains(m->pg[i].name, m->kw) && !icontains(m->pg[i].summary, m->kw)) return 0;
    }
    return 1;
}

/* ★ v0.14.1：列数与可见行数由调用方传（= a->cols 与 ST_ROWS(a)，都是运行时值）；
 *   本函数只做"计数 + 可见序 + 夹 top"。900×560（cols=3、rows=3）下与改动前**逐值相同**
 *   （唯一的差别是把编译期常量换成了参数）。 */
void st_model_counts(struct StModel* m, int cols, int rows_vis) {
    if (cols < 1) cols = 1;
    for (int c = 0; c < ST_CATS; c++) m->cnt[c] = 0;
    int nat = 0, lin = 0, win = 0;
    for (int i = 0; i < m->n_loaded; i++) {
        for (int c = 0; c < ST_CATS; c++) if (in_cat(m, i, c)) m->cnt[c]++;
        if (eq(m->pg[i].type, "native")) nat = 1;
        else if (eq(m->pg[i].type, "linux")) lin = 1;
        else if (eq(m->pg[i].type, "windows")) win = 1;
    }
    m->sources = nat + lin + win;

    m->nview = 0;
    for (int i = 0; i < m->n_loaded && m->nview < ST_PAGE_CAP; i++)
        if (st_model_match(m, i)) m->view[m->nview++] = i;

    /* top 必须夹回合法范围（分类/搜索/列数一变，行数就变了） */
    const int mt = st_model_max_top(m, cols, rows_vis);
    if (m->top > mt) m->top = mt;
    if (m->top < 0) m->top = 0;
}

int st_model_view(const struct StModel* m, int* out, int cap) {
    int n = 0;
    for (int i = 0; i < m->nview && n < cap; i++) out[n++] = m->view[i];
    return n;
}

int st_model_find(const struct StModel* m, const char* name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < m->n_loaded; i++) if (eq(m->pg[i].name, name)) return i;
    return -1;
}

/* 可见总行数 = ceil(nview / cols)（cols = a->cols，运行时值；<1 时按 1 夹住，绝不除 0） */
int st_model_rows(const struct StModel* m, int cols) {
    if (m->nview <= 0) return 0;
    if (cols < 1) cols = 1;
    return (m->nview + cols - 1) / cols;
}

/* 最大首行号（**行量化**滚动）：见 st.h 网格段对 max_scroll 的说明。
 * ★ v0.14.1：可见行数也是运行时的（窗口高变了，一屏能放几行就变了），所以由调用方
 *   把 cols 与 rows_vis 一起传进来（= a->cols 与 ST_ROWS(a)，两者都只有调用方知道）。 */
int st_model_max_top(const struct StModel* m, int cols, int rows_vis) {
    const int rows = st_model_rows(m, cols);
    if (rows_vis < 1) rows_vis = 1;
    return (rows > rows_vis) ? (rows - rows_vis) : 0;
}

/* 追加一页记录。缓冲满时**丢最早一页**再接（而不是停下不再加载）：
 * 这样 5000 条也能一路滚到底，内存恒定 96*200 B。
 * dropped 回填被丢弃的条数（调用方据此知道要不要整列表重画、并把 top 上移若干行）。
 * ★ v0.14.1：cols 由调用方传（"丢掉几条 = 几行"必须用运行时列数算）。 */
int st_model_append(struct StModel* m, const struct VpIdxRec* recs, int n, int* dropped, int cols) {
    if (cols < 1) cols = 1;
    int drop = 0;
    if (dropped) *dropped = 0;
    if (!recs || n <= 0) return 0;
    if (m->n_loaded + n > ST_PAGE_CAP) {
        drop = m->n_loaded + n - ST_PAGE_CAP;
        if (drop > m->n_loaded) drop = m->n_loaded;
        if (drop > 0) {
            memmove(m->pg, m->pg + drop, (size_t)(m->n_loaded - drop) * sizeof(struct VpIdxRec));
            m->n_loaded -= drop;
            const int rows = drop / cols;
            m->top -= rows;
            if (m->top < 0) m->top = 0;
            m->sel = -1;                     /* 可见序整体位移，旧选中号不再指同一个包 */
        }
    }
    int take = n;
    if (take > ST_PAGE_CAP - m->n_loaded) take = ST_PAGE_CAP - m->n_loaded;
    for (int i = 0; i < take; i++) m->pg[m->n_loaded + i] = recs[i];
    m->n_loaded += take;
    if (dropped) *dropped = drop;
    return take;
}

/* 切分类：top/sel 归零后重算（cols/rows_vis 由调用方给，运行时值） */
void st_model_set_cat(struct StModel* m, int cat, int cols, int rows_vis) {
    if (cat < 0 || cat >= ST_CATS) return;
    m->cat = cat;
    m->top = 0;
    m->sel = -1;
    st_model_counts(m, cols, rows_vis);
}
