/* st_json.c - ★ v0.12.19：极简 JSON 取值（只服务商店列表，不写完整解析器）
 *
 * 为什么不做完整解析器：
 *   vpm 的 `list --json` 输出是**一行一个对象**（`out_line()` 那次 write 就是一整行），
 *   而且引擎是同一份代码生成的、字段顺序固定（name/version/arch/type/summary/state）。
 *   所以按行扫描 + 按 key 取值比递归下降更省、更好读、更好测；不认识的结构就如实返回 0，
 *   绝不假装解析成功。
 *
 * 本文件**不**处理：转义序列（vpm 的 summary 里不会出现引号 —— 索引格式禁止）、
 * 嵌套对象、数组值、数字的科学计数法。
 */
#include "st.h"

/* 在 s 里找 needle（区分大小写的逐字节比较） */
static const char* find(const char* s, const char* needle) {
    if (!s || !needle || !needle[0]) return 0;
    for (const char* p = s; *p; p++) {
        const char* a = p;
        const char* b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return p;
    }
    return 0;
}

static int copy_until(const char* p, char end, char* out, int cap) {
    int o = 0;
    while (p[o] && p[o] != end) {
        if (o < cap - 1) out[o] = p[o];
        o++;
    }
    if (cap > 0) out[(o < cap - 1) ? o : (cap - 1)] = 0;
    return p[o] == end ? 1 : 0;
}

/* 找 "key":"value" —— key 必须带引号，避免 "summary" 命中 "xsummary" */
int st_json_str(const char* obj, const char* key, char* out, int cap) {
    if (!obj || !key || !out || cap <= 0) return 0;
    out[0] = 0;
    char pat[40];
    int n = 0;
    pat[n++] = '"';
    for (int i = 0; key[i] && n < (int)sizeof(pat) - 4; i++) pat[n++] = key[i];
    pat[n++] = '"';
    pat[n++] = ':';
    pat[n] = 0;
    const char* p = find(obj, pat);
    if (!p) return 0;
    p += n;
    while (*p == ' ') p++;
    if (*p != '"') return 0;
    return copy_until(p + 1, '"', out, cap);
}

int st_json_int(const char* obj, const char* key, int* out) {
    if (!obj || !key || !out) return 0;
    char pat[40];
    int n = 0;
    pat[n++] = '"';
    for (int i = 0; key[i] && n < (int)sizeof(pat) - 4; i++) pat[n++] = key[i];
    pat[n++] = '"';
    pat[n++] = ':';
    pat[n] = 0;
    const char* p = find(obj, pat);
    if (!p) return 0;
    p += n;
    while (*p == ' ') p++;
    int v = 0, any = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; any = 1; }
    if (!any) return 0;
    *out = v;
    return 1;
}

/* 逐对象取出 {"name":...} 片段（★ 不假设"一行一个对象"）
 *
 * v0.12.19 实测纠正：vpm 的 `list --json` 输出是
 *     {"packages":[
 *     {"name":"a",...},{"name":"b",...},{"name":"c",...}
 *     ]}
 * —— 对象之间**没有换行**（cmd_list 走的是 out_raw，只有首尾两行走 out_line）。
 * 所以这里按 `"name":"` 找对象起点、回退到 '{'、再跳到配对 '}' 之后继续，
 * 而不是按行切（按行切只会拿到第 1 个包，症状是 [STORE] repo cmd=list packages=1）。 */
int st_json_objects(const char* text, const char** starts, int cap) {
    if (!text || !starts || cap <= 0) return 0;
    int n = 0;
    const char* p = text;
    while (*p && n < cap) {
        const char* q = find(p, "\"name\":\"");
        if (!q) break;
        const char* b = q;
        while (b > p && *b != '{') b--;
        if (*b != '{') break;
        starts[n++] = b;
        const char* e = b;
        while (*e && *e != '}') e++;
        if (*e == '}') e++;
        if (e <= b) break;
        p = e;
    }
    return n;
}
