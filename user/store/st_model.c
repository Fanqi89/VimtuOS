/* st_model.c - ★ v0.12.19：商店的数据模型（包数组 + 六个分类 + 搜索过滤 + 可见行映射）
 *
 * 唯一数据来源：`vpm list --json`（由 st_vpm.c 拉回来的一行一个对象）。
 * 这里不含任何 I/O，也不认识 vpm 的命令 —— 只做"数组 + 分类 + 过滤"，
 * 所以宿主侧/实机侧都可以单独读它。
 *
 * 关于分类：用户要求"分类展示 native / linux / windows 源"，而索引里的
 * `type` 字段就是这个三值（vpm.h 的 StPkg.o_type 注释：native | linux | windows），
 * 所以分类**从数据派生**（不写死一组假分类）；"全部 / 已安装 / 可升级"是三种视图。
 * 索引里还有 `Section`（vpm 解析了但没进 JSON —— 本轮未扩），所以不假装有细分分类。
 */
#include "st.h"

/* 只在本文件用到的比较/查找（不链 libc 的 str*：本运行时那份的语义与这里要的逐字节比较一致，
 * 但显式写出来更好核对） */
static int eq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* ASCII 不区分大小写的子串查找（中文按字节比较 —— 对 UTF-8 子串匹配是正确的） */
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

void st_model_init(struct StModel* m) {
    st_model_clear(m);
    m->cat = ST_CAT_ALL;
    m->sel = -1;
    m->top = 0;
    m->kw[0] = 0;
    for (int i = 0; i < ST_CATS; i++) m->cnt[i] = 0;
    m->sources = 0;
}

void st_model_clear(struct StModel* m) {
    m->n = 0;
    m->top = 0;
    m->sel = -1;
}

int st_model_add(struct StModel* m, const struct StPkg* p) {
    if (m->n >= ST_MAX_PKGS) return -1;
    m->p[m->n] = *p;
    m->n++;
    return m->n - 1;
}

int st_model_find(const struct StModel* m, const char* name) {
    for (int i = 0; i < m->n; i++) if (eq(m->p[i].name, name)) return i;
    return -1;
}

static int in_cat(const struct StModel* m, int i, int cat) {
    const struct StPkg* p = &m->p[i];
    switch (cat) {
    case ST_CAT_ALL:     return 1;
    case ST_CAT_INST:    return p->state == ST_INST || p->state == ST_UPG;
    case ST_CAT_UPG:     return p->state == ST_UPG;
    case ST_CAT_NATIVE:  return eq(p->type, "native");
    case ST_CAT_LINUX:   return eq(p->type, "linux");
    case ST_CAT_WINDOWS: return eq(p->type, "windows");
    default:             return 0;
    }
}

int st_model_match(const struct StModel* m, int i) {
    if (i < 0 || i >= m->n) return 0;
    if (!in_cat(m, i, m->cat)) return 0;
    if (m->kw[0]) {
        if (!icontains(m->p[i].name, m->kw) && !icontains(m->p[i].summary, m->kw)) return 0;
    }
    return 1;
}

int st_model_view(const struct StModel* m, int* out, int cap) {
    int n = 0;
    for (int i = 0; i < m->n && n < cap; i++) if (st_model_match(m, i)) out[n++] = i;
    return n;
}

void st_model_counts(struct StModel* m) {
    for (int c = 0; c < ST_CATS; c++) m->cnt[c] = 0;
    int nat = 0, lin = 0, win = 0;
    for (int i = 0; i < m->n; i++) {
        for (int c = 0; c < ST_CATS; c++) if (in_cat(m, i, c)) m->cnt[c]++;
        if (eq(m->p[i].type, "native")) nat = 1;
        else if (eq(m->p[i].type, "linux")) lin = 1;
        else if (eq(m->p[i].type, "windows")) win = 1;
    }
    m->sources = nat + lin + win;
}

void st_model_set_cat(struct StModel* m, int cat) {
    if (cat < 0 || cat >= ST_CATS) return;
    m->cat = cat;
    m->top = 0;
    m->sel = -1;
}
