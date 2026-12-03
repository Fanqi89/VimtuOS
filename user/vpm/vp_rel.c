/* vp_rel.c - ★ 版本比较（dpkg 语义）+ 依赖闭包 + 拓扑排序 + 冲突/反向依赖
 *
 * 这一层决定"装哪些包、按什么顺序装、能不能装"。全部判据都是确定性的：
 * 同一份 g_index/g_db 必须给出逐位一致的 plan[]（验收直接比 order=... 那一行）。
 *
 * 三个刻意的设计：
 *  ① **版本比较照 dpkg 的 verrevcmp 逐句实现**（不是"看着像"）：epoch 数字比、
 *     upstream/revision 各走"非数字段 + 数字段"交替扫描，'~' 排最小、字母排在非字母前、
 *     数字段按数值比且忽略前导 0。自测数据见下（1.0~rc1 < 1.0、1:1.0 > 2.0、1.02 = 1.2）。
 *  ② **依赖组整串保留**（字符串池里存 "foo (>= 1.2) | bar" 原文）：只有逐分支解析才能
 *     既不丢版本约束、又能正确判 "a | b"。user/store/vs_pkg.c:644 当年就是把 "(>= 1.2)"
 *     静默吃掉，导致"要求 >= 2.0"变成"有就算满足"。
 *  ③ **工作区一律 vp_map**：用户栈 16 KiB，而计划表/边表是几十 KiB 级别（铁律 2）。
 */
#include "vpm.h"

/* ==================== ① 版本比较（Debian / dpkg 规则）====================
 * dpkg 的 order()：数字 0（最小以外的"占位"）、字母取 ASCII、'~' = -1（比空还小）、
 * 其它可打印字符 = c + 256（排在所有字母之后）。结束符 NUL 取 0。
 * 于是 "1.0~rc1" 与 "1.0" 比较时，后者的 NUL(0) 大于 '~'(-1) —— 这才是 "~ 排最小" 的来历。 */
static int ch_order(int c) {
    if (c >= '0' && c <= '9') return 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return c;
    if (c == '~') return -1;
    if (c) return c + 256;
    return 0;
}

static int ch_digit(int c) { return c >= '0' && c <= '9'; }

/* dpkg 的 verrevcmp，改成 (指针, 长度) 形式省掉临时拷贝：
 *   交替执行 ① 逐个比较"非数字段"（用 order()）② 跳前导 0 后比"数字段"（先记住首个差值）。
 * 为什么要"先记住首个差值"：数字段按长度优先（长的更大），长度相同才比首位差值。 */
static int verrevcmp_n(const char* a, int an, const char* b, int bn) {
    int i = 0, j = 0;
    for (;;) {
        int first_diff = 0;
        while ((i < an && !ch_digit(a[i])) || (j < bn && !ch_digit(b[j]))) {
            const int ac = ch_order(i < an ? (unsigned char)a[i] : 0);
            const int bc = ch_order(j < bn ? (unsigned char)b[j] : 0);
            if (ac != bc) return ac - bc;
            i++;
            j++;
        }
        while (i < an && a[i] == '0') i++;
        while (j < bn && b[j] == '0') j++;
        while (i < an && j < bn && ch_digit(a[i]) && ch_digit(b[j])) {
            if (!first_diff) first_diff = (int)(a[i] - b[j]);
            i++;
            j++;
        }
        if (i < an && ch_digit(a[i])) return 1;          /* a 的数字段更长 */
        if (j < bn && ch_digit(b[j])) return -1;
        if (first_diff) return first_diff;
        if (i >= an && j >= bn) return 0;
    }
}

/* [epoch:]upstream[-revision] 的切分（与 dpkg 的 parseversion 同规则：
 * epoch 只在"冒号前全是数字"时成立；revision = 最后一个 '-' 之后；没有 '-' 则 revision 为空）。 */
struct VpVer {
    unsigned long long epoch;      /* 64 位：Windows/ring3 的 long 只有 32 位，epoch 不能靠它 */
    const char* up;
    int upn;
    const char* rev;
    int revn;
};

static void ver_parse(const char* s, struct VpVer* v) {
    int n = 0, i = 0, digits = 0;
    unsigned long long ep = 0;
    if (!s) s = "";
    n = vp_strlen(s);
    if (n == 0) {                                        /* 空串视为 "0"（vpm.h 明文） */
        v->epoch = 0; v->up = "0"; v->upn = 1; v->rev = ""; v->revn = 0;
        return;
    }
    while (i < n && ch_digit(s[i])) {
        /* 饱和在 2^64 附近：真版本里 epoch 不会有 19 位十进制，这里只是防溢出 */
        if (ep <= 1844674407370955161ULL) ep = ep * 10 + (unsigned long long)(s[i] - '0');
        i++;
        digits = 1;
    }
    if (digits && i < n && s[i] == ':') {
        v->epoch = ep;
        i++;
    } else {
        v->epoch = 0;
        i = 0;
    }
    v->up = s + i;
    v->upn = n - i;
    {
        int dash = -1;
        for (int k = i; k < n; k++) if (s[k] == '-') dash = k;
        if (dash >= 0) {
            v->upn = dash - i;
            v->rev = s + dash + 1;
            v->revn = n - dash - 1;
        } else {
            v->rev = "";
            v->revn = 0;
        }
    }
}

int vp_vercmp(const char* a, const char* b) {
    struct VpVer x, y;
    int d;
    ver_parse(a, &x);
    ver_parse(b, &y);
    if (x.epoch != y.epoch) return (x.epoch < y.epoch) ? -1 : 1;
    d = verrevcmp_n(x.up, x.upn, y.up, y.upn);
    if (d) return (d < 0) ? -1 : 1;
    d = verrevcmp_n(x.rev, x.revn, y.rev, y.revn);
    return (d < 0) ? -1 : ((d > 0) ? 1 : 0);
}

int vp_op_parse(const char* s, int n) {
    if (!s || n <= 0) return -1;
    if (n == 1) {
        if (s[0] == '=') return VP_OP_EQ;
        if (s[0] == '>') return VP_OP_GT;
        if (s[0] == '<') return VP_OP_LT;
        return -1;
    }
    if (n == 2) {
        if (s[0] == '>' && s[1] == '=') return VP_OP_GE;
        if (s[0] == '<' && s[1] == '=') return VP_OP_LE;
        if (s[0] == '>' && s[1] == '>') return VP_OP_GG;
        if (s[0] == '<' && s[1] == '<') return VP_OP_LL;
    }
    return -1;
}

static const char* op_str(int op) {
    switch (op) {
        case VP_OP_EQ: return "=";
        case VP_OP_GE: return ">=";
        case VP_OP_LE: return "<=";
        case VP_OP_GG: return ">>";
        case VP_OP_LL: return "<<";
        case VP_OP_GT: return ">";
        case VP_OP_LT: return "<";
        default: return "";
    }
}

/* op 的语义（vpm.h 119-126 行）：GT 是 "> 的宽松写法 = >="；LT 就是严格的 "<"。
 * 这两个写法在 Debian 里都是"已废弃但必须接受"的历史包袱，日志里保留原样。 */
int vp_ver_satisfies(const char* ver, int op, const char* want) {
    const int c = vp_vercmp(ver, want);
    switch (op) {
        case VP_OP_NONE: return 1;
        case VP_OP_EQ:   return c == 0;
        case VP_OP_GE:   return c >= 0;
        case VP_OP_LE:   return c <= 0;
        case VP_OP_GG:   return c > 0;
        case VP_OP_LL:   return c < 0;
        case VP_OP_GT:   return c >= 0;
        case VP_OP_LT:   return c < 0;
        default:         return 0;                        /* 不认识的约束一律"不满足" */
    }
}

/* ==================== ② 依赖组解析（"foo (>= 1.2) | bar"）==================== */

struct Alt {
    const char* name;
    int namen;
    int op;
    const char* ver;
    int vern;
};

/* 取一段。*pp 前进到 '|' 之后；返回 1 = 有这一段，0 = 到结尾，<0 = 格式错。
 * 为什么自己写扫描器而不是先 split：组字符串在池里**不是** NUL 结尾的拷贝，
 * 只有长度概念；就地扫描既省一次拷贝，也不会把长版本截断。 */
static int alt_parse(const char** pp, struct Alt* a) {
    const char* p = *pp;
    const char* start;
    if (!p) return 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || *p == ',') { *pp = p; return 0; }           /* 逗号 = 组结束（调用方已切过组） */
    start = p;
    a->name = p;
    a->namen = 0;
    while (*p && *p != ' ' && *p != '\t' && *p != '(' && *p != '|' && *p != ',') { p++; a->namen++; }
    if (a->namen == 0) return -1;
    while (*p == ' ' || *p == '\t') p++;
    a->op = VP_OP_NONE;
    a->ver = p;
    a->vern = 0;
    if (*p == '(') {
        const char* os;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        os = p;
        while (*p == '=' || *p == '<' || *p == '>') p++;
        if (p - os < 1 || p - os > 2) return -1;
        a->op = vp_op_parse(os, (int)(p - os));
        if (a->op < 0) return -1;
        while (*p == ' ' || *p == '\t') p++;
        a->ver = p;
        while (*p && *p != ')' && *p != ' ' && *p != '\t') { p++; a->vern++; }
        if (a->vern == 0) return -1;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != ')') return -1;
        p++;
        while (*p == ' ' || *p == '\t') p++;
    }
    if (*p == '|') p++;
    else if (*p && *p != ',') return -1;
    if (p == start) return -1;                             /* 没前进 = 死循环的前兆 */
    *pp = p;
    return 1;
}

static int alt_name_copy(const struct Alt* a, char* out, int cap) {
    int i;
    if (!out || cap <= 0 || a->namen >= cap) return -1;
    for (i = 0; i < a->namen; i++) out[i] = a->name[i];
    out[i] = 0;
    return 0;
}

static int alt_ver_copy(const struct Alt* a, char* out, int cap) {
    int i;
    if (!out || cap <= 0 || a->vern >= cap) return -1;
    for (i = 0; i < a->vern; i++) out[i] = a->ver[i];
    out[i] = 0;
    return 0;
}

int vp_rel_parse(const char* group, int idx, char* name_out, int namecap,
                 int* op_out, char* ver_out, int vercap) {
    struct Alt a;
    const char* p = group;
    if (!group || idx < 0) return -1;
    for (int k = 0;; k++) {
        const int r = alt_parse(&p, &a);
        if (r < 0) return -1;
        if (r == 0) return 0;                              /* 没有第 idx 段 */
        if (k == idx) {
            if (alt_name_copy(&a, name_out, namecap) != 0) return -1;
            if (alt_ver_copy(&a, ver_out, vercap) != 0) return -1;
            if (op_out) *op_out = a.op;
            return 1;
        }
    }
}

/* ==================== ③ 名字 / Provides 的小工具 ==================== */

static int nm_eq(const char* a, int an, const char* b) {
    int i;
    if (!a || !b) return 0;
    for (i = 0; i < an; i++) if (!b[i] || a[i] != b[i]) return 0;
    return b[an] == 0;
}

static const char* pk_name(const struct VpPkg* p) { return vp_pool_str(&g_pool, p->o_name); }
static const char* pk_ver(const struct VpPkg* p) { return vp_pool_str(&g_pool, p->o_ver); }
static const char* in_name(const struct VpInst* p) { return vp_pool_str(&g_pool, p->o_name); }
static const char* in_ver(const struct VpInst* p) { return vp_pool_str(&g_pool, p->o_ver); }

/* 一条关系组是否让 nm 进"提供者"集合（Provides 只认裸名，版本忽略：vpm.h:150）*/
static int alt_has_name(const char* group, const char* nm, int nmn) {
    const char* p = group;
    struct Alt a;
    for (;;) {
        const int r = alt_parse(&p, &a);
        if (r <= 0) break;
        if (nm_eq(a.name, a.namen, nm)) return 1;
        if (nmn >= 0 && a.namen == nmn) {
            int same = 1;
            for (int i = 0; i < nmn; i++) if (a.name[i] != nm[i]) { same = 0; break; }
            if (same) return 1;
        }
    }
    return 0;
}

static int prov_has_pkg(const struct VpPkg* p, const char* nm, int nmn) {
    for (int i = 0; i < p->nprov; i++) {
        const char* g = vp_pool_str(&g_pool, g_ints.v[p->prov_off + i]);
        if (alt_has_name(g, nm, nmn)) return 1;
    }
    return 0;
}

static int prov_has_inst(const struct VpInst* p, const char* nm, int nmn) {
    for (int i = 0; i < p->nprov; i++) {
        const char* g = vp_pool_str(&g_pool, g_ints.v[p->prov_off + i]);
        if (alt_has_name(g, nm, nmn)) return 1;
    }
    return 0;
}

static int db_find_name(const struct VpInst* db, int ndb, const char* nm) {
    for (int i = 0; i < ndb; i++) if (vp_streq(in_name(&db[i]), nm)) return i;
    return -1;
}

/* ==================== ④ vp_rel_satisfied_by ==================== */

int vp_rel_satisfied_by(const char* group, const struct VpInst* db, int ndb,
                        const struct VpPkg* idx, int nidx, const int* plan, int nplan,
                        char* why, int whycap) {
    const char* p;
    struct Alt a;
    if (why && whycap > 0) why[0] = 0;
    if (!group || !group[0]) return 0;

    p = group;
    for (;;) {
        const int r = alt_parse(&p, &a);
        char ver[80];
        if (r <= 0) break;
        if (alt_ver_copy(&a, ver, (int)sizeof(ver)) != 0) continue;   /* 版本长到 80 B：当"判不了"，不是满足 */

        /* ① 已装库：同名 + 版本满足 */
        for (int i = 0; i < ndb; i++) {
            if (nm_eq(a.name, a.namen, in_name(&db[i])) &&
                vp_ver_satisfies(in_ver(&db[i]), a.op, ver)) {
                vp_fmt(why, whycap, "installed=%s-%s", in_name(&db[i]), in_ver(&db[i]));
                return 1;
            }
        }
        /* ② 本次计划内（plan 里是 g_index 下标） */
        for (int k = 0; idx && plan && k < nplan; k++) {
            const int gi = plan[k];
            if (gi < 0 || gi >= nidx) continue;
            if (nm_eq(a.name, a.namen, pk_name(&idx[gi])) &&
                vp_ver_satisfies(pk_ver(&idx[gi]), a.op, ver)) {
                vp_fmt(why, whycap, "plan=%s-%s", pk_name(&idx[gi]), pk_ver(&idx[gi]));
                return 1;
            }
        }
        /* ③ 虚包：已装库或索引里的 Provides（版本不区分） */
        for (int i = 0; i < ndb; i++) {
            if (prov_has_inst(&db[i], a.name, a.namen)) {
                vp_fmt(why, whycap, "via=provides installed=%s", in_name(&db[i]));
                return 1;
            }
        }
        for (int i = 0; idx && i < nidx; i++) {
            if (prov_has_pkg(&idx[i], a.name, a.namen)) {
                vp_fmt(why, whycap, "via=provides %s", pk_name(&idx[i]));
                return 1;
            }
        }
    }
    return 0;
}

/* ==================== ⑤ vp_resolve：闭包 + 拓扑排序 ====================
 * 判据（写死在这里，别处不许再定一套）：
 *  · 版本选择：同名取**版本最高**；版本相同取**源序号最小**（sources.list 顺序）；
 *    再相同取**索引下标最小**。三者合起来唯一确定一个 g_index 下标。
 *  · 满足源顺序：计划内同名 > 已装（且不在计划里）> Provides 虚包 > 从索引新增候选。
 *  · 装序：Kahn 拓扑排序，边 = "依赖 -> 被依赖"；**每层候选按包名字典序**出队。
 */

#define VPR_MAX_EDGES (VP_MAX_PLAN * 8)

/* 名字字典序（不用 libc 的 strcmp：本项目不链 libc，且要按字节稳定排序）*/
static int name_cmp(const char* a, const char* b) {
    int i = 0;
    for (;;) {
        const unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x != y) return (x < y) ? -1 : 1;
        if (!x) return 0;
        i++;
    }
}

/* g_index 里满足 (name, op, ver) 的最高版本；同版本按 src、再按下标。
 * 为什么本文件自己扫而不调 vp_index_best：vp_src.c 由别的模块提供，
 * 解析器不能把"确定性判据"押在另一个模块的实现细节上（顺序承诺两处不一致 = 计划不稳定）。 */
static int best_of_name(const char* nm, int op, const char* ver) {
    int best = -1;
    for (int i = 0; i < g_nindex; i++) {
        if (!vp_streq(pk_name(&g_index[i]), nm)) continue;
        if (op != VP_OP_NONE && !vp_ver_satisfies(pk_ver(&g_index[i]), op, ver)) continue;
        if (best < 0) { best = i; continue; }
        {
            const int c = vp_vercmp(pk_ver(&g_index[i]), pk_ver(&g_index[best]));
            if (c > 0) best = i;
            else if (c == 0 && g_index[i].src < g_index[best].src) best = i;   /* 同版本取源序号最小 */
        }
    }
    return best;
}

static int index_any_name(const char* nm) {
    for (int i = 0; i < g_nindex; i++) if (vp_streq(pk_name(&g_index[i]), nm)) return i;
    return -1;
}

static int prov_in_index(const char* nm, int nmn) {
    int best = -1;
    for (int i = 0; i < g_nindex; i++) {
        if (!prov_has_pkg(&g_index[i], nm, nmn)) continue;
        if (best < 0) { best = i; continue; }
        if (vp_vercmp(pk_ver(&g_index[i]), pk_ver(&g_index[best])) > 0) best = i;
    }
    return best;
}

/* 排序键：名字升序 -> 版本降序 -> 源序号升序 -> 下标升序 */
static int set_less(int ix, int iy) {
    const struct VpPkg* x = &g_index[ix];
    const struct VpPkg* y = &g_index[iy];
    int c = name_cmp(pk_name(x), pk_name(y));
    if (c) return c < 0;
    c = vp_vercmp(pk_ver(x), pk_ver(y));
    if (c) return c > 0;
    if (x->src != y->src) return x->src < y->src;
    return ix < iy;
}

/* 待装集合：set[0..*n) 存 g_index 下标，s_pos[gi] = 集合位置（-1 = 不在集合里）*/
static int set_add(int* set, int* nset, int* s_pos, int gi) {
    if (gi < 0 || !set || !s_pos) return -1;
    if (s_pos[gi] >= 0) return s_pos[gi];
    if (*nset >= VP_MAX_PLAN) return -1;
    set[*nset] = gi;
    s_pos[gi] = *nset;
    (*nset)++;
    return *nset - 1;
}

/* 边 u -> v 表示"u 必须先装"（u 是依赖，v 是用它的包）。去重：入度只加一次。 */
static int edge_add(int* eu, int* ev, int* ne, int u, int v) {
    for (int i = 0; i < *ne; i++) if (eu[i] == u && ev[i] == v) return VP_OK;
    if (*ne >= VPR_MAX_EDGES) return VP_E_NOMEM;
    eu[*ne] = u;
    ev[*ne] = v;
    (*ne)++;
    return VP_OK;
}

/* 计划内已有谁满足这个组（先同名，再 Provides）*/
static int set_satisfier(const char* grp, const int* set, int nset) {
    const char* p = grp;
    struct Alt a;
    /* 第一轮：同名 + 版本 */
    p = grp;
    for (;;) {
        const int r = alt_parse(&p, &a);
        char ver[80];
        if (r <= 0) break;
        if (alt_ver_copy(&a, ver, (int)sizeof(ver)) != 0) continue;
        for (int k = 0; k < nset; k++) {
            if (nm_eq(a.name, a.namen, pk_name(&g_index[set[k]])) &&
                vp_ver_satisfies(pk_ver(&g_index[set[k]]), a.op, ver)) return k;
        }
    }
    /* 第二轮：Provides（版本不区分）*/
    p = grp;
    for (;;) {
        const int r = alt_parse(&p, &a);
        if (r <= 0) break;
        for (int k = 0; k < nset; k++) {
            if (prov_has_pkg(&g_index[set[k]], a.name, a.namen)) return k;
        }
    }
    return -1;
}

/* 已装库（且不在计划里）是否满足这个组 */
static int inst_satisfies(const char* grp) {
    char why[64];
    return vp_rel_satisfied_by(grp, g_db, g_ndb, 0, 0, 0, 0, why, (int)sizeof(why));
}

/* 从索引里挑一个候选；*kind: 0 = 找到，1 = 名字存在但没版本满足约束，2 = 名字根本不存在。
 * 报错要用到"第一个存在但版本不满足"的备选，所以把它的名字/约束也带出来。 */
struct Pick {
    int kind;
    char name[VP_MAX_NAME];
    int op;
    char ver[80];
};

static int pick_candidate(const char* grp, struct Pick* out) {
    const char* p;
    struct Alt a;
    out->kind = 2;
    out->name[0] = 0;
    out->op = VP_OP_NONE;
    out->ver[0] = 0;

    p = grp;
    for (;;) {
        char nm[VP_MAX_NAME], ver[80];
        const int r = alt_parse(&p, &a);
        if (r <= 0) break;
        if (alt_name_copy(&a, nm, (int)sizeof(nm)) != 0) continue;
        if (alt_ver_copy(&a, ver, (int)sizeof(ver)) != 0) continue;
        {
            const int gi = best_of_name(nm, a.op, ver);
            if (gi >= 0) { out->kind = 0; return gi; }
        }
        if (index_any_name(nm) >= 0 && out->kind != 1) {
            out->kind = 1;                                  /* 记第一个"有名字但没版本"的 */
            vp_strcpy_cap(out->name, (int)sizeof(out->name), nm);
            out->op = a.op;
            vp_strcpy_cap(out->ver, (int)sizeof(out->ver), ver);
        }
    }
    /* 虚包：索引里谁 Provides 这个名字 */
    p = grp;
    for (;;) {
        const int r = alt_parse(&p, &a);
        if (r <= 0) break;
        {
            const int gi = prov_in_index(a.name, a.namen);
            if (gi >= 0) { out->kind = 0; return gi; }
        }
    }
    return -1;
}

int vp_resolve(const char* const* want, int nwant,
               int* plan, int* nplan, char* err, int errcap) {
    int *set = 0, *indeg = 0, *done = 0, *s_pos = 0, *eu = 0, *ev = 0, *path = 0, *seen = 0;
    int nset = 0, ne = 0, rc = VP_OK, skipped_paths = 0;

    if (!plan || !nplan) return VP_E_USAGE;
    *nplan = 0;
    if (err && errcap > 0) err[0] = 0;
    if (!want || nwant <= 0) return VP_E_USAGE;
    if (!g_pool.base || !g_ints.v || !g_index) {
        vp_fmt(err, errcap, "resolve: vp_global_init() has not run");
        return VP_E_NOMEM;
    }

    set = (int*)vp_map((long)VP_MAX_PLAN * 4);
    indeg = (int*)vp_map((long)VP_MAX_PLAN * 4);
    done = (int*)vp_map((long)VP_MAX_PLAN * 4);
    /* ★ v0.14.0：s_pos 是"索引下标 -> 计划槽"的标记表，尺寸必须 ≥ 索引条数。
     *   原来按 VP_MAX_PKGS(=4096) 映射；现在按 g_index_cap（= 索引实际条数）映射，
     *   索引多大就多大，不再有 4096 这道暗上限。表没装载（cap==0）时用 1 兜底，
     *   后面任何 gi 都会先被 g_nindex 挡掉。 */
    {
        const long ncap = (g_index_cap > 0) ? (long)g_index_cap : 1L;
        s_pos = (int*)vp_map(ncap * 4);
    }
    eu = (int*)vp_map((long)VPR_MAX_EDGES * 4);
    ev = (int*)vp_map((long)VPR_MAX_EDGES * 4);
    path = (int*)vp_map((long)VP_MAX_PLAN * 4);
    seen = (int*)vp_map((long)VP_MAX_PLAN * 4);
    if (!set || !indeg || !done || !s_pos || !eu || !ev || !path || !seen) {
        vp_fmt(err, errcap, "resolve: nomem (work tables)");
        return VP_E_NOMEM;
    }
    for (int i = 0; i < ((g_index_cap > 0) ? g_index_cap : 1); i++) s_pos[i] = -1;
    for (int i = 0; i < VP_MAX_PLAN; i++) { indeg[i] = 0; done[i] = 0; seen[i] = -1; }

    /* ---- ① 顶层 want：文件路径跳过；已是最新跳过；其余进集合 ---- */
    for (int w = 0; w < nwant; w++) {
        const char* nm = want[w];
        int gi;
        if (!nm || !nm[0]) continue;
        if (vp_find(nm, "/") >= 0) {                        /* 含 '/' = 文件路径，由调用方另行处理 */
            skipped_paths++;
            vp_dbg(VP_TAG, "resolve skip arg=%s reason=file-path (handled by caller)", nm);
            continue;
        }
        gi = best_of_name(nm, VP_OP_NONE, "");
        if (gi < 0) {
            if (db_find_name(g_db, g_ndb, nm) >= 0) {
                vp_dbg(VP_TAG, "resolve skip name=%s reason=installed-but-not-in-index", nm);
                continue;
            }
            if (prov_in_index(nm, vp_strlen(nm)) >= 0) {
                vp_fmt(err, errcap, "'%s' is provided by another package; install the provider", nm);
                return VP_E_UNKNOWN;
            }
            vp_fmt(err, errcap, "unknown package: %s (not in any source)", nm);
            return VP_E_UNKNOWN;
        }
        {
            const int di = db_find_name(g_db, g_ndb, nm);
            if (di >= 0) {
                const int c = vp_vercmp(in_ver(&g_db[di]), pk_ver(&g_index[gi]));
                if (c >= 0) {
                    /* 已装版本 >= 索引最高：已是最新（**不降级**：已装比索引新时也跳过，
                     * 否则一次 update 掉源就会把用户的包降版本）*/
                    vp_dbg(VP_TAG, "resolve skip name=%s reason=up-to-date installed=%s available=%s",
                           nm, in_ver(&g_db[di]), pk_ver(&g_index[gi]));
                    continue;
                }
            }
        }
        if (set_add(set, &nset, s_pos, gi) < 0) {
            vp_fmt(err, errcap, "resolve: plan exceeds %d packages", VP_MAX_PLAN);
            return VP_E_NOMEM;
        }
    }

    /* ---- ② 闭包：set 就是 worklist（边遍历边追加，新节点自然会被展开）---- */
    for (int k = 0; k < nset; k++) {
        const int gi = set[k];
        const struct VpPkg* p = &g_index[gi];
        for (int d = 0; d < p->ndep; d++) {
            const char* grp = vp_pool_str(&g_pool, g_ints.v[p->dep_off + d]);
            int kk, cand, pos2;
            struct Pick pick;

            if (!grp[0]) continue;
            /* 计划内已有满足者 -> 只连边（必须有边，否则装序可能反过来）*/
            kk = set_satisfier(grp, set, nset);
            if (kk >= 0) {
                rc = edge_add(eu, ev, &ne, set[kk], gi);
                if (rc != VP_OK) { vp_fmt(err, errcap, "resolve: nomem (edge table)"); return rc; }
                continue;
            }
            /* 已装（且不在计划里）满足 */
            if (inst_satisfies(grp)) continue;

            cand = pick_candidate(grp, &pick);
            if (cand < 0) {
                if (pick.kind == 1) {
                    /* ★ 验收判据（"候选版本不满足约束"）：名字有、版本都不合 */
                    vp_fmt(err, errcap, "no candidate satisfies %s %s %s (%s requires %s)",
                           pick.name, op_str(pick.op), pick.ver, pk_name(p), grp);
                } else {
                    /* ★ 验收判据（"根本没人提供"）*/
                    vp_fmt(err, errcap, "missing dependency: %s requires %s", pk_name(p), grp);
                }
                vp_dbg(VP_TAG, "resolve FAILED pkg=%s group=\"%s\" kind=%d", pk_name(p), grp, pick.kind);
                return VP_E_DEPENDS;
            }
            pos2 = set_add(set, &nset, s_pos, cand);
            if (pos2 < 0) {
                vp_fmt(err, errcap, "resolve: plan exceeds %d packages", VP_MAX_PLAN);
                return VP_E_NOMEM;
            }
            rc = edge_add(eu, ev, &ne, cand, gi);
            if (rc != VP_OK) { vp_fmt(err, errcap, "resolve: nomem (edge table)"); return rc; }
        }
    }
    if (skipped_paths) vp_dbg(VP_TAG, "resolve skipped_paths=%d (installed by caller)", skipped_paths);

    /* ---- ③ 拓扑排序（Kahn）：入度 = 还有几个依赖没定序 ---- */
    for (int e = 0; e < ne; e++) {
        const int pu = s_pos[eu[e]], pv = s_pos[ev[e]];
        if (pu < 0 || pv < 0 || pu == pv) continue;         /* 自依赖单独看：它必然成环，由下面报 */
        indeg[pv]++;
    }
    {
        int placed = 0;
        while (placed < nset) {
            int best = -1;
            for (int k = 0; k < nset; k++) {
                if (done[k] || indeg[k] != 0) continue;
                if (best < 0 || set_less(set[k], set[best])) best = k;
            }
            if (best < 0) {
                /* ---- 成环：从剩下的最小下标起，沿"依赖 -> 被依赖"走，撞到走过的就是环 ---- */
                int cur = -1, plen = 0, start = -1;
                for (int k = 0; k < nset; k++) if (!done[k]) {
                    if (cur < 0 || set_less(set[k], set[cur])) cur = k;
                }
                for (int guard = 0; guard <= nset && cur >= 0; guard++) {
                    int nxt = -1;
                    path[plen] = cur;
                    seen[cur] = plen;
                    plen++;
                    for (int e = 0; e < ne; e++) {
                        if (ev[e] != set[cur]) continue;
                        {
                            const int pu = s_pos[eu[e]];
                            if (pu < 0 || done[pu]) continue;
                            if (nxt < 0 || set_less(set[pu], set[nxt])) nxt = pu;
                        }
                    }
                    if (nxt < 0) break;
                    if (seen[nxt] >= 0) { start = seen[nxt]; break; }
                    cur = nxt;
                }
                if (start < 0) start = 0;                    /* 兜底：至少把环里的节点报出来 */
                {
                    int o = vp_fmt(err, errcap, "dependency cycle: ");
                    for (int i = start; i < plen && o < errcap - 2; i++) {
                        o += vp_fmt(err + o, errcap - o, "%s%s", (i == start) ? "" : " -> ",
                                    pk_name(&g_index[set[path[i]]]));
                    }
                    if (o < errcap - 2) vp_fmt(err + o, errcap - o, " -> %s", pk_name(&g_index[set[path[start]]]));
                }
                return VP_E_CYCLE;
            }
            plan[placed++] = set[best];
            done[best] = 1;
            for (int e = 0; e < ne; e++) {
                if (eu[e] != set[best]) continue;
                {
                    const int pv = s_pos[ev[e]];
                    if (pv >= 0 && !done[pv] && indeg[pv] > 0) indeg[pv]--;
                }
            }
        }
        *nplan = placed;
    }
    return VP_OK;
}

/* ==================== ⑥ vp_conflict_check ==================== */

/* a 的 Conflicts 是否命中 b 的名字 / 提供名（版本约束按 a 的写法判 b 的版本）*/
static int conflicts_pp(const struct VpPkg* a, const struct VpPkg* b) {
    for (int i = 0; i < a->nconf; i++) {
        const char* g = vp_pool_str(&g_pool, g_ints.v[a->conf_off + i]);
        const char* p = g;
        struct Alt al;
        for (;;) {
            char nm[VP_MAX_NAME], ver[80];
            const int r = alt_parse(&p, &al);
            if (r <= 0) break;
            if (alt_name_copy(&al, nm, (int)sizeof(nm)) != 0) continue;
            if (alt_ver_copy(&al, ver, (int)sizeof(ver)) != 0) continue;
            if (nm_eq(al.name, al.namen, pk_name(b))) {
                if (al.op == VP_OP_NONE || vp_ver_satisfies(pk_ver(b), al.op, ver)) return 1;
            } else if (prov_has_pkg(b, al.name, al.namen)) {
                return 1;                                   /* 虚包命中：版本不区分 */
            }
        }
    }
    return 0;
}

static int conflicts_pi(const struct VpPkg* a, const struct VpInst* b) {
    for (int i = 0; i < a->nconf; i++) {
        const char* g = vp_pool_str(&g_pool, g_ints.v[a->conf_off + i]);
        const char* p = g;
        struct Alt al;
        for (;;) {
            char nm[VP_MAX_NAME], ver[80];
            const int r = alt_parse(&p, &al);
            if (r <= 0) break;
            if (alt_name_copy(&al, nm, (int)sizeof(nm)) != 0) continue;
            if (alt_ver_copy(&al, ver, (int)sizeof(ver)) != 0) continue;
            if (nm_eq(al.name, al.namen, in_name(b))) {
                if (al.op == VP_OP_NONE || vp_ver_satisfies(in_ver(b), al.op, ver)) return 1;
            } else if (prov_has_inst(b, al.name, al.namen)) {
                return 1;
            }
        }
    }
    return 0;
}

static int conflicts_ip(const struct VpInst* a, const struct VpPkg* b) {
    for (int i = 0; i < a->nconf; i++) {
        const char* g = vp_pool_str(&g_pool, g_ints.v[a->conf_off + i]);
        const char* p = g;
        struct Alt al;
        for (;;) {
            char nm[VP_MAX_NAME], ver[80];
            const int r = alt_parse(&p, &al);
            if (r <= 0) break;
            if (alt_name_copy(&al, nm, (int)sizeof(nm)) != 0) continue;
            if (alt_ver_copy(&al, ver, (int)sizeof(ver)) != 0) continue;
            if (nm_eq(al.name, al.namen, pk_name(b))) {
                if (al.op == VP_OP_NONE || vp_ver_satisfies(pk_ver(b), al.op, ver)) return 1;
            } else if (prov_has_pkg(b, al.name, al.namen)) {
                return 1;
            }
        }
    }
    return 0;
}

/* Replaces 命中：只认裸名（Debian 也基本只用裸名）*/
static int repl_hit(const int* ints, int off, int n, const char* nm) {
    for (int i = 0; i < n; i++) {
        if (alt_has_name(vp_pool_str(&g_pool, ints[off + i]), nm, -1)) return 1;
    }
    return 0;
}

/* 把 err 当"记录本"追加（成功路径也写：Replaces 放行 / 跳过原因）*/
static void err_note(char* err, int errcap, const char* fmt, const char* a, const char* b) {
    if (!err || errcap <= 1) return;
    {
        const int o = vp_strlen(err);
        if (o < errcap - 2) vp_fmt(err + o, errcap - o, fmt, a, b);
    }
}

int vp_conflict_check(const int* plan, int nplan, char* err, int errcap) {
    if (!plan || nplan < 0) return VP_E_USAGE;
    if (err && errcap > 0) err[0] = 0;
    if (nplan == 0) return VP_OK;
    if (!g_pool.base || !g_ints.v || !g_index || !g_db) {
        vp_fmt(err, errcap, "conflict: vp_global_init() has not run");
        return VP_E_NOMEM;
    }
    for (int i = 0; i < nplan; i++) {
        if (plan[i] < 0 || plan[i] >= g_nindex) {
            vp_fmt(err, errcap, "conflict: plan[%d]=%d is not a valid index entry (g_nindex=%d)",
                   i, plan[i], g_nindex);
            return VP_E_USAGE;
        }
    }

    /* ① 计划内两两：同名重复 / Conflicts（含 Provides 名字） */
    for (int i = 0; i < nplan; i++) {
        for (int j = i + 1; j < nplan; j++) {
            const struct VpPkg* a = &g_index[plan[i]];
            const struct VpPkg* b = &g_index[plan[j]];
            if (vp_streq(pk_name(a), pk_name(b))) {
                vp_fmt(err, errcap, "conflict: package %s appears twice in the plan", pk_name(a));
                return VP_E_CONFLICT;
            }
            if (conflicts_pp(a, b)) {
                vp_fmt(err, errcap, "conflict: %s conflicts %s", pk_name(a), pk_name(b));
                return VP_E_CONFLICT;
            }
            if (conflicts_pp(b, a)) {
                vp_fmt(err, errcap, "conflict: %s conflicts %s", pk_name(b), pk_name(a));
                return VP_E_CONFLICT;
            }
        }
    }

    /* ② 计划 vs 已装（**双向**：已装包的 Conflicts 也要反查）+ Replaces 放行 */
    for (int i = 0; i < nplan; i++) {
        const struct VpPkg* a = &g_index[plan[i]];
        for (int d = 0; d < g_ndb; d++) {
            const struct VpInst* b = &g_db[d];
            if (vp_streq(pk_name(a), in_name(b))) continue;   /* 同一个包的升级/重装 */
            if (conflicts_pi(a, b)) {
                if (repl_hit(g_ints.v, a->rep_off, a->nrep, in_name(b))) {
                    err_note(err, errcap, "replaces=%s->%s ", pk_name(a), in_name(b));
                    vp_dbg(VP_TAG, "conflict allowed by Replaces pkg=%s installed=%s", pk_name(a), in_name(b));
                    continue;
                }
                vp_fmt(err, errcap, "conflict: %s conflicts installed %s-%s",
                       pk_name(a), in_name(b), in_ver(b));
                return VP_E_CONFLICT;
            }
            if (conflicts_ip(b, a)) {
                /* 反向 Replaces 放行做不了：vpm.h 的 struct VpInst 里**没有** rep_off/nrep
                 * （只有 dep/conf/prov），所以"已装包 Replaces 了新包"这条证据链在本契约下不存在。
                 * 如实处理：不放行（宁可拒绝也不假装查过）。契约补字段后再开这条放行。 */
                vp_fmt(err, errcap, "conflict: installed %s-%s conflicts %s",
                       in_name(b), in_ver(b), pk_name(a));
                return VP_E_CONFLICT;
            }
        }
    }

    /* ③ 文件互相覆盖：**两个计划包写同一个相对路径**必须报冲突（vpkg 时代是静默覆盖）。
     * 如实的能力边界：VpPkg（索引条目）里没有文件清单 —— 清单只在包文件里。
     * 本阶段能拿到的是"已装库里那份"（升级/覆盖场景：g_db[..].file_off -> g_files）。
     * 拿不到清单的计划包一律打 state=skipped reason=filelist-not-loaded，绝不假装查过。 */
    {
        const int kTab = 32768;                             /* 2 × VP_MAX_FILES 的开放寻址表 */
        int* own = (int*)vp_map((long)kTab * 4);
        const char** key = (const char**)vp_map((long)kTab * (long)sizeof(char*));
        int used = 0;
        if (!own || !key) { vp_fmt(err, errcap, "conflict: nomem (file hash)"); return VP_E_NOMEM; }
        for (int i = 0; i < kTab; i++) { own[i] = -1; key[i] = 0; }
        for (int i = 0; i < nplan; i++) {
            const int di = db_find_name(g_db, g_ndb, pk_name(&g_index[plan[i]]));
            if (di < 0) {
                vp_dbg(VP_TAG, "conflict filecheck pkg=%s state=skipped reason=filelist-not-loaded",
                       pk_name(&g_index[plan[i]]));
                continue;
            }
            {
                const struct VpInst* r = &g_db[di];
                const int foff = r->file_off, nf = r->nfiles;
                for (int k = 0; k < nf; k++) {
                    const char* rel = vp_pool_str(&g_pool, g_files[foff + k].o_path);
                    unsigned h = 2166136261u;                /* FNV-1a：不引 libc，够散就行 */
                    int slot, probe = 0;
                    if (!rel[0]) continue;
                    for (int q = 0; rel[q]; q++) { h ^= (unsigned char)rel[q]; h *= 16777619u; }
                    slot = (int)(h & (unsigned)(kTab - 1));
                    for (;;) {
                        if (!key[slot]) {                        /* 空槽：登记 (路径, 计划序号) */
                            if (used >= VP_MAX_FILES) {
                                vp_fmt(err, errcap, "conflict: file table full (%d entries)", VP_MAX_FILES);
                                return VP_E_NOMEM;
                            }
                            key[slot] = rel;
                            own[slot] = i;
                            used++;
                            break;
                        }
                        if (vp_streq(key[slot], rel)) {           /* 同一路径：看是不是同一个包 */
                            if (own[slot] != i) {
                                vp_fmt(err, errcap, "conflict: file /%s written by both %s and %s",
                                       rel, pk_name(&g_index[plan[own[slot]]]), pk_name(&g_index[plan[i]]));
                                return VP_E_CONFLICT;
                            }
                            break;                              /* 同一个包重复列同一路径：跳过 */
                        }
                        slot = (slot + 1) & (kTab - 1);
                        if (++probe > 4096) {
                            vp_fmt(err, errcap, "conflict: file hash probe overflow at '%s'", rel);
                            return VP_E_NOMEM;
                        }
                    }
                }
            }
        }
    }
    return VP_OK;
}

/* ==================== ⑦ vp_reverse_deps ==================== */

int vp_reverse_deps(const char* name, char* err, int errcap) {
    int self, hit = 0, o = 0, ntmp = 0;
    struct VpInst* tmp = 0;

    if (err && errcap > 0) err[0] = 0;
    if (!name || !name[0]) return 0;
    if (!g_pool.base || !g_ints.v || !g_db) return 0;
    self = db_find_name(g_db, g_ndb, name);
    if (self < 0) {
        vp_dbg(VP_TAG, "reverse-deps name=%s state=skipped reason=not-installed", name);
        return 0;
    }

    /* 把 name 从库里"临时摘掉"再判：只复制一份表，**不动** g_db
     * （改全局表会把卸载/落盘的依据弄坏，回滚时又得再拼回来）。 */
    ntmp = g_ndb - 1;
    if (ntmp > 0) {
        tmp = (struct VpInst*)vp_map((long)ntmp * (long)sizeof(struct VpInst) + 8);
        if (!tmp) {
            vp_fmt(err, errcap, "reverse-deps: nomem (copy of %d entries)", ntmp);
            return 1;                                        /* 查不了就不许卸：保守方向 */
        }
        {
            int k = 0;
            for (int i = 0; i < g_ndb; i++) if (i != self) tmp[k++] = g_db[i];
        }
    }

    for (int i = 0; i < g_ndb; i++) {
        const struct VpInst* p = &g_db[i];
        if (i == self) continue;
        for (int d = 0; d < p->ndep; d++) {
            const char* grp = vp_pool_str(&g_pool, g_ints.v[p->dep_off + d]);
            char why[96];
            if (!grp[0]) continue;
            /* 本来就不满足的依赖与本次卸载无关（老系统上残留的破依赖不该挡住卸载）*/
            if (!vp_rel_satisfied_by(grp, g_db, g_ndb, 0, 0, 0, 0, why, (int)sizeof(why))) continue;
            /* 摘掉 name 之后仍然满足 = 还有别的东西能顶上 */
            if (ntmp > 0 && vp_rel_satisfied_by(grp, tmp, ntmp, 0, 0, 0, 0, why, (int)sizeof(why))) continue;
            hit++;
            if (err && errcap > 1 && o < errcap - 8) {
                o += vp_fmt(err + o, errcap - o, "%srequired by %s: %s", (o ? "; " : ""), in_name(p), grp);
            }
            vp_dbg(VP_TAG, "reverse-deps name=%s required_by=%s group=\"%s\"", name, in_name(p), grp);
        }
    }
    return hit ? 1 : 0;
}
