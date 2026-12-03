/* vp_src.c —— vpm 多源管理 + 索引合并（工程一）
 *
 * 为什么是这个形状：
 *  1) sources.list 是**用户手改的配置**，所以解析必须严格到"第几行第几个 key"：
 *     静默跳过一个坏源 = 事后"为什么这个包装不上/为什么版本不对"根本无法定位。
 *     只有一种"缺失"是允许的：整份文件不存在 —— 发行镜像里可能就没有 sources.list，
 *     此时 vpm 仍要能用（内置默认源 native/local，并如实打 state=fallback）。
 *  2) 每个源单独落一份 var/lib/vpm/lists/<name>.Packages（内容逐字节等于拉到的字节）：
 *     一个源烂了只要删它一个文件，别的源照旧可用；合并只在内存（g_index）里做。
 *  3) 合并优先级 = sources.list 的顺序（= g_src 下标）：同名同版本只留**源序号最小**的那条。
 *     没有这条确定性规则，"同一份配置跑两次 vpm update 得到不同 g_index"就会传染到依赖解析。
 *  4) 本文件的 stanza 解析是**独立一份**（vp_db.c 另有一份同款）：vpm.h 的 ② 节是两边共同的真源，
 *     但索引与状态库的生命周期/错误语义不同（索引读坏 = VP_E_FORMAT 带源名；库读坏 = VP_E_CORRUPT），
 *     共用一份会让两边的错误码互相污染。
 */

#include "vpm.h"
#include "vp_idx.h"      /* ★ v0.14.0：落盘索引的格式真源（update 写、install 读都只认它） */

#define VP_SRC_CFG_MAX  (16 * 1024)               /* sources.list 读入上限：超了就是配置错，绝不截断 */
#define VP_SRC_PKGS_MAX (VP_LIST_READ_MAX + 8)    /* +8：留 NUL 与"续行改写成空格"的余量 */
#define VP_SRC_SEG_MAX  32                        /* lists/<name>.Packages 的单段名 ≤31B（VimtuFS2 硬约束） */

static unsigned char* s_cfg;      /* sources.list 缓冲（vp_map，不进 .data/.bss） */
static unsigned char* s_pkgs;     /* 每个源 Packages 缓冲（vp_map）；合并期也复用它 */
static int  s_fallback;           /* 1 = 没有 sources.list，用了内置默认源 */
static int  s_srcline[VP_MAX_SOURCES];  /* 每个源的来源行号（报"重名第一次在 line=N"用） */
static char* s_merr;              /* 合并期报错上下文（避免把 err/errcap 传进每个 helper） */
static int  s_merrcap;
static int  s_msrc;               /* 当前正在合并的源下标（报错用） */

/* ------------------------------------------------------------------ 小工具 */

static int s_init(void)
{
    if (!s_cfg) s_cfg = (unsigned char*)vp_map(VP_SRC_CFG_MAX + 8);   /* +8：行尾 NUL 余量 */
    if (!s_pkgs) s_pkgs = (unsigned char*)vp_map(VP_SRC_PKGS_MAX);
    if (!s_cfg || !s_pkgs) return VP_E_NOMEM;
    return VP_OK;
}

static int put_str(const char* s)
{
    return vp_pool_put(&g_pool, s, vp_strlen(s));
}

/* a + ('/'?) + b，超 cap 返回 -1（VP_E_PATH，绝不截断后照写） */
static int cat2(char* out, int cap, const char* a, const char* b, int slash)
{
    int al = vp_strlen(a), bl = vp_strlen(b), i, o = 0;
    int need = al + (slash ? 1 : 0) + bl + 1;
    if (need > cap) return -1;
    for (i = 0; i < al; i++) out[o++] = a[i];
    if (slash && (al == 0 || a[al - 1] != '/')) out[o++] = '/';
    for (i = 0; i < bl; i++) out[o++] = b[i];
    out[o] = 0;
    return o;
}

/* 递归建目录（含最后一段）；已存在当成功。为什么不用 vp_mkdir 直接建：
 * /var/lib/vpm/lists 的父目录在刚装好的系统上未必存在，单层 mkdir 会 ENOENT。 */
static int mkdir_p(const char* path)
{
    char buf[VP_MAX_PATH];
    int i, n = vp_strlen(path);
    if (n <= 0 || n >= (int)sizeof buf) return -1;
    for (i = 0; i < n; i++) buf[i] = path[i];
    buf[n] = 0;
    for (i = 1; i < n; i++) {
        if (buf[i] != '/') continue;
        buf[i] = 0;
        if (!vp_isdir(buf)) {
            int m = vp_mkdir(buf, 0755);
            (void)m;   /* 已存在/竞争失败都不致命，最后由 vp_write_file 的真实错误兜底 */
        }
        buf[i] = '/';
    }
    if (!vp_isdir(buf)) {
        if (vp_mkdir(buf, 0755) != 0 && !vp_isdir(buf)) return -1;
    }
    return 0;
}

static int lists_dir(char* out, int cap)
{
    if (vp_path(out, cap, g_root, VP_DIR_LISTS) != 0) return -1;
    return 0;
}

/* <root>/var/lib/vpm/lists/<name>.Packages */
static int lists_file(int si, char* out, int cap)
{
    char dir[VP_MAX_PATH], seg[VP_SRC_SEG_MAX], fn[VP_SRC_SEG_MAX + 16];
    const char* nm;
    int nl, i;
    if (lists_dir(dir, (int)sizeof dir) != 0) return -1;
    nm = vp_pool_str(&g_pool, g_src[si].o_name);
    nl = vp_strlen(nm);
    if (nl <= 0 || nl >= VP_SRC_SEG_MAX) return -1;   /* 单段名上限，必须如实拒 */
    for (i = 0; i < nl; i++) seg[i] = nm[i];
    seg[nl] = 0;
    if (cat2(fn, (int)sizeof fn, seg, ".Packages", 0) < 0) return -1;
    if (cat2(out, cap, dir, fn, 1) < 0) return -1;
    return 0;
}

/* "Package:" 行数 = 该源 lists 文件里的 stanza 条数（日志 / `vpm sources` 的 pkgs 用） */
static int count_pkgs(const char* buf, int len)
{
    int i, n = 0, bol = 1;
    for (i = 0; i < len; i++) {
        if (bol) {
            if (len - i >= 8 && buf[i] == 'P' && vp_streq_n(buf + i, "Package:", 8)) n++;
            bol = 0;
        }
        if (buf[i] == '\n') bol = 1;
    }
    return n;
}

/* 原子落盘 lists：写 .tmp -> rename；**rename 失败要 unlink 目标再 rename**，不是就地覆盖。
 *
 * ★ v0.14.0 实测根因（P2 三源全 mode=failed reason=write）：
 *   ring3 的 rename(82) **不覆盖已存在目标**（kernel/syscall64.cpp:2131 明确 -EEXIST），
 *   而发行版/夹具里的 `lists/<name>.Packages` 可能是 root:0644 预置的；此时：
 *     · 就地覆盖写（O_TRUNC 打开）→ 非 root 会话 **EACCES**；
 *     · unlink(dst) + rename(tmp→dst) → 只需**目录**写权限（/var/lib/vpm/lists 是 0777）→ 成功。
 *   旧实现 rename 失败后直接 `vp_write_file(path,…)` 就地覆盖，于是"文件在、属主是 root"
 *   这一种完全正常的情形永远更新不了 lists。现在按上面第二条路走，最后才退化成就地写。
 *
 * raw_rc 回传**原始负 errno**（0 = 不是系统调用错）：调用方据此把失败拆成
 * space/eacces/io —— 查不出根因的失败等于没证据。 */
static int write_lists_atomic(const char* path, const char* tmp,
                              const unsigned char* buf, int len, int* raw_rc)
{
    int rc;
    if (raw_rc) *raw_rc = 0;
    rc = vp_write_file(tmp, buf, len);
    if (rc == 0) {
        if (vp_rename(tmp, path) == 0) return VP_OK;
        (void)vp_unlink(path);          /* 目标已存在：删掉再 rename（目录可写就够了） */
        if (vp_rename(tmp, path) == 0) return VP_OK;
        (void)vp_unlink(tmp);
    }
    /* 退化：rename 完全不可用的老 FS 才走到这里（此时就地覆盖是唯一选择） */
    rc = vp_write_file(path, buf, len);
    if (rc != 0) {
        if (raw_rc) *raw_rc = rc;
        return VP_E_IO;
    }
    return VP_OK;
}

/* 写盘失败的原始码 -> 可分辨的 reason（查不出根因等于没证据）：
 *   space  = ENOSPC(-28) 卷满（P1..P3 的 2 MiB 空闲就是这么被撞穿的）
 *   eacces = EACCES(-13) 没权限（典型：root:0644 预置文件 + 非 root 会话）
 *   erofs  = EROFS(-30)  只读卷
 *   io     = 其它 */
static const char* write_reason(int rc)
{
    if (rc == -28) return "space";
    if (rc == -13) return "eacces";
    if (rc == -30) return "erofs";
    if (rc == -5)  return "io";
    return "io";
}

/* ------------------------------------------------------------------ sources.list */

static int type_ok(const char* t)
{
    return vp_streq(t, "native") || vp_streq(t, "linux") || vp_streq(t, "windows");
}

static int cfg_fail(int code, char* err, int errcap, int line, const char* why)
{
    if (err && errcap > 0) {
        if (line > 0) vp_fmt(err, errcap, "sources.list line=%d %s", line, why);
        else          vp_fmt(err, errcap, "sources.list %s", why);
    }
    vp_log(VP_TAG, "sources fail line=%d reason=%s", line, why);
    return code;
}

static int builtin_default(char* err, int errcap)
{
    int a, b, c, d;
    a = put_str("native");
    b = put_str("local");
    c = put_str("file:///opt/vpm/repo");
    d = put_str("/opt/vpm/repo");
    if (a < 0 || b < 0 || c < 0 || d < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (pool) building builtin source");
        return VP_E_NOMEM;
    }
    g_src[0].o_type = a;
    g_src[0].o_name = b;
    g_src[0].o_url  = c;
    g_src[0].o_base = d;
    g_src[0].order  = 1;
    g_src[0].enabled = 1;
    g_src[0].fetched = 0;
    g_src[0].npkgs   = 0;
    g_nsrc = 1;
    s_srcline[0] = 0;
    return VP_OK;
}

int vp_sources_load(char* err, int errcap)
{
    char path[VP_MAX_PATH];
    int n, pos, lineno, rc;
    int got_name_dup;

    if (err && errcap > 0) err[0] = 0;
    g_nsrc = 0;
    s_fallback = 0;
    rc = s_init();
    if (rc != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d bytes)", (int)VP_SRC_PKGS_MAX);
        return rc;
    }
    if (vp_path(path, (int)sizeof path, g_root, VP_FILE_SOURCES) != 0) {
        return cfg_fail(VP_E_PATH, err, errcap, 0, "sources.list path too long");
    }
    if (!vp_exists(path)) {
        /* 文件不存在 = 允许（发行镜像可能没带 sources.list）；有文件但读不出来才是 IO 错。 */
        rc = builtin_default(err, errcap);
        if (rc != VP_OK) return rc;
        s_fallback = 1;
        vp_log(VP_TAG, "sources fallback=builtin");
        return VP_OK;
    }
    n = vp_read_file(path, s_cfg, VP_SRC_CFG_MAX);
    if (n == -2) {
        return cfg_fail(VP_E_SIZE, err, errcap, 0, "sources.list at or above the 16 KiB read cap");
    }
    if (n < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "sources.list read fail %s", path);
        vp_log(VP_TAG, "sources fail file=%s reason=read-fail", path);
        return VP_E_IO;
    }

    pos = 0;
    lineno = 0;
    while (pos <= n) {
        char* line;
        char* s;
        char* q;
        char* hash;
        char ty[VP_MAX_TYPE + 1];
        char nm[VP_SRC_SEG_MAX];
        char url[VP_MAX_URL + 1];
        int got_type = 0, got_url = 0, got_en = 0, enabled = 1;
        int len, i;
        char why[96];

        line = (char*)s_cfg + pos;
        len = 0;
        while (pos + len < n && line[len] != '\n') len++;
        pos = pos + len + 1;
        lineno++;
        line[len] = 0;
        if (len > 0 && line[len - 1] == '\r') line[len - 1] = 0;

        s = vp_trim(line);
        if (!*s) { if (pos > n) break; continue; }
        if (*s == '#') { if (pos > n) break; continue; }
        /* 行内注释：# 之后一律忽略（url 里不会出现 '#'） */
        hash = s;
        while (*hash && *hash != '#') hash++;
        if (*hash == '#') { *hash = 0; s = vp_trim(s); if (!*s) { if (pos > n) break; continue; } }

        ty[0] = 0; nm[0] = 0; url[0] = 0;
        q = s;
        while (*q) {
            char* tok;
            char* eq;
            char save;
            const char* v;
            while (*q == ' ' || *q == '\t') q++;
            if (!*q) break;
            tok = q;
            while (*q && *q != ' ' && *q != '\t') q++;
            save = *q;
            *q = 0;
            eq = tok;
            while (*eq && *eq != '=') eq++;
            if (!*eq) {
                vp_fmt(why, (int)sizeof why, "token '%s' is not key=value", tok);
                return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
            }
            *eq = 0;
            v = eq + 1;
            if (vp_streq(tok, "type")) {
                if (!type_ok(v)) {
                    vp_fmt(why, (int)sizeof why, "type='%s' is not native|linux|windows", v);
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
                }
                if (vp_strcpy_cap(ty, (int)sizeof ty, v) != 0) {
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "type too long");
                }
                got_type = 1;
            } else if (vp_streq(tok, "name")) {
                if (!vp_name_ok(v) || vp_strlen(v) >= VP_SRC_SEG_MAX) {
                    vp_fmt(why, (int)sizeof why,
                           "name='%s' is not a valid source name (<=31B, [A-Za-z0-9._+-])", v);
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
                }
                if (vp_strcpy_cap(nm, (int)sizeof nm, v) != 0) {
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "name too long");
                }
            } else if (vp_streq(tok, "url")) {
                if (vp_starts(v, "https://")) {
                    return cfg_fail(VP_E_UNSUP, err, errcap, lineno, "https not supported（工程三）");
                }
                if (vp_starts(v, "file://")) {
                    if (v[7] != '/') {
                        return cfg_fail(VP_E_FORMAT, err, errcap, lineno,
                                        "file:// url must be absolute (file:///abs/path)");
                    }
                } else if (!vp_starts(v, "http://")) {
                    vp_fmt(why, (int)sizeof why,
                           "url='%s' must start with file:// or http://", v);
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
                }
                if (vp_strlen(v) > VP_MAX_URL) {
                    vp_fmt(why, (int)sizeof why, "url too long (%d > %d)", vp_strlen(v), (int)VP_MAX_URL);
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
                }
                if (vp_strcpy_cap(url, (int)sizeof url, v) != 0) {
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "url too long");
                }
                got_url = 1;
            } else if (vp_streq(tok, "enabled")) {
                if (vp_streq(v, "0")) enabled = 0;
                else if (vp_streq(v, "1")) enabled = 1;
                else {
                    vp_fmt(why, (int)sizeof why, "enabled='%s' must be 0 or 1", v);
                    return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
                }
                got_en = 1;
            } else {
                vp_fmt(why, (int)sizeof why, "unknown key '%s' (only type/name/url/enabled)", tok);
                return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
            }
            (void)got_en;
            if (save) { *q = save; q++; }
        }

        if (!got_type) return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "missing type=");
        if (!got_url)  return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "missing url=");
        if (g_nsrc >= VP_MAX_SOURCES) {
            vp_fmt(why, (int)sizeof why, "too many sources (max %d)", (int)VP_MAX_SOURCES);
            return cfg_fail(VP_E_NOMEM, err, errcap, lineno, why);
        }
        if (!nm[0]) {
            /* 缺 name：用 type+序号补（序号 = 它是第几个源，从 1 起），仍要能当文件名用 */
            int r = vp_fmt(nm, (int)sizeof nm, "%s%d", ty, g_nsrc + 1);
            if (r <= 0 || vp_strlen(nm) >= VP_SRC_SEG_MAX) {
                return cfg_fail(VP_E_FORMAT, err, errcap, lineno, "cannot derive default name");
            }
        }
        /* 重名必须报错：lists/<name>.Packages 是按名字落盘的，重名会互相对冲 */
        got_name_dup = -1;
        for (i = 0; i < g_nsrc; i++) {
            if (vp_streq(vp_pool_str(&g_pool, g_src[i].o_name), nm)) { got_name_dup = i; break; }
        }
        if (got_name_dup >= 0) {
            vp_fmt(why, (int)sizeof why, "duplicate name='%s' (first at line=%d)",
                   nm, s_srcline[got_name_dup]);
            return cfg_fail(VP_E_FORMAT, err, errcap, lineno, why);
        }
        {
            int o1 = put_str(ty), o2 = put_str(nm), o3 = put_str(url), o4;
            o4 = put_str(url + 7);   /* o_base = url 去掉 "file://" / "http://" 之后的部分 */
            if (o1 < 0 || o2 < 0 || o3 < 0 || o4 < 0) {
                return cfg_fail(VP_E_NOMEM, err, errcap, lineno, "nomem (string pool)");
            }
            g_src[g_nsrc].o_type = o1;
            g_src[g_nsrc].o_name = o2;
            g_src[g_nsrc].o_url  = o3;
            g_src[g_nsrc].o_base = o4;
            g_src[g_nsrc].order  = lineno;
            g_src[g_nsrc].enabled = enabled;
            g_src[g_nsrc].fetched = 0;
            g_src[g_nsrc].npkgs   = 0;
            s_srcline[g_nsrc] = lineno;
            g_nsrc++;
        }
        if (pos > n) break;
    }

    if (g_nsrc == 0) {
        /* 文件在、但一条源都没配：这不是"坏格式"，是配置空。仍然要能解释清楚。 */
        if (err && errcap > 0) vp_fmt(err, errcap, "sources.list has no entries (%s)", path);
        vp_log(VP_TAG, "sources state=empty file=%s", path);
        return VP_OK;
    }
    vp_log(VP_TAG, "sources loaded file=%s total=%d fallback=0", path, g_nsrc);
    return VP_OK;
}

int vp_sources_show(void)
{
    int i, nen = 0;
    if (s_init() != VP_OK) {
        vp_log(VP_TAG, "sources fail reason=nomem");
        return VP_E_NOMEM;
    }
    if (s_fallback) {
        vp_log(VP_TAG, "sources state=fallback reason=no %s", VP_FILE_SOURCES);
    }
    for (i = 0; i < g_nsrc; i++) {
        char lp[VP_MAX_PATH];
        int has = 0, pk = 0;
        if (lists_file(i, lp, (int)sizeof lp) == 0) {
            struct VpStat st;
            if (vp_stat(lp, &st) == 0 && st.kind == VP_KIND_FILE) {
                has = 1;
                /* pkgs 以**盘上的 lists 文件**为准：`vpm sources` 不一定刚 merge 过，
                 * 用上次 merge 的 npkgs 会显示陈旧数字。 */
                {
                    int n = vp_read_file(lp, s_pkgs, VP_LIST_READ_MAX);
                    if (n >= 0) pk = count_pkgs((const char*)s_pkgs, n);
                }
            }
        }
        vp_log(VP_TAG, "source name=%s type=%s url=%s enabled=%d lists=%d pkgs=%d",
               vp_pool_str(&g_pool, g_src[i].o_name),
               vp_pool_str(&g_pool, g_src[i].o_type),
               vp_pool_str(&g_pool, g_src[i].o_url),
               g_src[i].enabled ? 1 : 0, has, pk);
        if (g_src[i].enabled) nen++;
    }
    vp_log(VP_TAG, "sources total=%d enabled=%d", g_nsrc, nen);
    return VP_OK;
}

/* ------------------------------------------------------------------ update */
/* ==================== ★ v0.14.0：每源标记文件 lists/<name>.mark ====================
 * 为什么必须有它：判断"这次该走全量还是条件请求"不能靠猜，也不能靠"lists 文件时间戳"
 * （本内核的 stat 只给 size，没有可信的 mtime）。所以把**上次成功时服务端给的验证器**
 * （ETag / Last-Modified）和内容 sha256 落成一份 7 行纯文本，下次原样回带。
 * 字段（key=value，一行一条，缺项=空）：
 *   name= / url= / etag= / lastmod= / sha256= / bytes= / at= / mode=full|unchanged|delta|failed
 * 判据（与方案 §5 逐条对应）：
 *   ① 标记不存在 -> full；② 标记里的 url 与 sources.list 不一致 -> full；
 *   ③ 上次 mode=failed -> full；④ install/remove 之后（vp_index_marks_drop 删标记）-> full；
 *   ⑤ 索引文件不存在/损坏 -> full。
 *   以上都不成立 -> 有 etag 发 If-None-Match，否则有 lastmod 发 If-Modified-Since，
 *   两者都没有 -> 照发普通 GET 并**如实**打 mode=full reason=no-validator。
 */
struct VpMark {
    char      name[40];
    char      url[VP_MAX_URL + 1];
    char      etag[128];
    char      lastmod[64];
    char      sha256[65];
    char      mode[16];
    long long bytes;
    long long at;
    int       exists;      /* 1 = 标记文件存在且读到了 */
};

/* lists/<name>.mark */
static int mark_file(int si, char* out, int cap, const char* suffix)
{
    char dir[VP_MAX_PATH], seg[VP_SRC_SEG_MAX], fn[VP_SRC_SEG_MAX + 16];
    const char* nm;
    int nl, i;
    if (lists_dir(dir, (int)sizeof dir) != 0) return -1;
    nm = vp_pool_str(&g_pool, g_src[si].o_name);
    nl = vp_strlen(nm);
    if (nl <= 0 || nl >= VP_SRC_SEG_MAX) return -1;
    for (i = 0; i < nl; i++) seg[i] = nm[i];
    seg[nl] = 0;
    if (cat2(fn, (int)sizeof fn, seg, suffix, 0) < 0) return -1;
    if (cat2(out, cap, dir, fn, 1) < 0) return -1;
    return 0;
}

static void mark_zero(struct VpMark* m)
{
    m->name[0] = 0; m->url[0] = 0; m->etag[0] = 0; m->lastmod[0] = 0;
    m->sha256[0] = 0; m->mode[0] = 0; m->bytes = 0; m->at = 0; m->exists = 0;
}

/* 读标记：不存在当"没有标记"（exists=0），读坏也当没有（下一次走 full，绝不拿坏标记做判断） */
static void mark_read(int si, struct VpMark* m)
{
    char path[VP_MAX_PATH];
    char buf[512];
    char* p;
    int n;
    mark_zero(m);
    if (mark_file(si, path, (int)sizeof path, ".mark") != 0) return;
    n = vp_read_file(path, (unsigned char*)buf, (int)sizeof buf - 1);
    if (n <= 0) return;
    buf[n] = 0;
    m->exists = 1;
    p = buf;
    while (*p) {
        char* e = p;
        char* eq;
        char save;
        while (*e && *e != '\n') e++;
        save = *e;
        *e = 0;
        eq = p;
        while (*eq && *eq != '=') eq++;
        if (*eq == '=') {
            *eq = 0;
            {
                const char* v = eq + 1;
                int vl = vp_strlen(v);
                while (vl > 0 && v[vl - 1] == '\r') vl--;
                if (vp_streq(p, "name"))         vp_strncpy_cap(m->name, (int)sizeof m->name, v, vl);
                else if (vp_streq(p, "url"))     vp_strncpy_cap(m->url, (int)sizeof m->url, v, vl);
                else if (vp_streq(p, "etag"))    vp_strncpy_cap(m->etag, (int)sizeof m->etag, v, vl);
                else if (vp_streq(p, "lastmod")) vp_strncpy_cap(m->lastmod, (int)sizeof m->lastmod, v, vl);
                else if (vp_streq(p, "sha256"))  vp_strncpy_cap(m->sha256, (int)sizeof m->sha256, v, vl);
                else if (vp_streq(p, "mode"))    vp_strncpy_cap(m->mode, (int)sizeof m->mode, v, vl);
                else if (vp_streq(p, "bytes"))   m->bytes = (long long)vp_atoi(v);
                else if (vp_streq(p, "at"))      m->at = (long long)vp_atoi(v);
            }
        }
        *e = save;
        p = save ? e + 1 : e;
    }
}

/* 写标记（纯文本，一次 vp_write_file；失败只打点，不影响本次 update 的结论） */
static void mark_write(int si, const struct VpMark* m)
{
    char path[VP_MAX_PATH];
    char buf[512];
    int o;
    if (mark_file(si, path, (int)sizeof path, ".mark") != 0) return;
    o = vp_fmt(buf, (int)sizeof buf,
               "name=%s\nurl=%s\netag=%s\nlastmod=%s\nsha256=%s\nbytes=%lld\nat=%lld\nmode=%s\n",
               m->name, m->url, m->etag, m->lastmod, m->sha256, m->bytes, m->at,
               m->mode[0] ? m->mode : "full");
    if (o <= 0) return;
    if (vp_write_file(path, (const unsigned char*)buf, o) != 0)
        vp_log(VP_TAG, "update mark write fail path=%s", path);
}

/* install / remove 之后调用：删掉所有 <name>.mark（判据 ④）。
 * 为什么删而不是改：标记只是"上次服务端给了什么验证器"的缓存，删掉 = 下次走全量，
 * 语义最清楚，也不会让"装了个包"这种本地状态混进服务端比较里。 */
void vp_index_marks_drop(void)
{
    int si, n = 0;
    for (si = 0; si < g_nsrc; si++) {
        char path[VP_MAX_PATH];
        if (mark_file(si, path, (int)sizeof path, ".mark") != 0) continue;
        if (vp_exists(path) && vp_unlink(path) == 0) n++;
    }
    if (n > 0) vp_log(VP_TAG, "update marks dropped=%d reason=install-or-remove", n);
}

/* lists 文件里的 stanza 条数（流式 4 KiB 扫，不整文件进内存）。
 * ★ 必须**跨块安全**：早先的版本用"块内剩余 ≥8 字节"判断 "Package:"，压在 4 KiB 边界上的
 *   那一行会被漏数 —— 实测 5000 条报成 4990（`update source=… pkgs=4990`），日志在说假话。
 *   现在按行累积（与 vp_idx.c 的 pass 0 同一套口径），只在 '\n' 上判断行首。 */
static int count_pkgs_file(const char* path)
{
    char line[16];
    int fd, n, total = 0, linelen = 0, ovf = 0;
    fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return 0;
    for (;;) {
        n = (int)vp_read(fd, s_pkgs, 4096);
        if (n < 0) { (void)vp_close(fd); return 0; }
        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            const char c = (char)s_pkgs[i];
            if (c == '\n') {
                if (!ovf && linelen >= 8 && line[0] == 'P' && vp_streq_n(line, "Package:", 8)) total++;
                linelen = 0;
                ovf = 0;
            } else if (c != '\r') {
                if (linelen < (int)sizeof line) line[linelen++] = c;
                else ovf = 1;                    /* 行太长：肯定不是 "Package:" 行 */
            }
        }
    }
    if (!ovf && linelen >= 8 && line[0] == 'P' && vp_streq_n(line, "Package:", 8)) total++;
    (void)vp_close(fd);
    return total;
}


/* ★ v0.14.0：update = 逐源（full/delta/unchanged/failed）→ 写 lists + mark → **整份重建落盘索引**。
 *
 * 为什么"失败也重建"：索引是 lists 的纯函数。某源这次 404 了，它**上次**的 lists 还在盘上，
 * 那些包就应该继续参与分页（方案 §5："失败源保留上次成功索引参与分页"）。只有"所有源都失败"
 * 才把结果报成失败 —— 但索引照样重建，因为它的输入（lists）没有被破坏。
 */
int vp_index_update(char* err, int errcap)
{
    char dir[VP_MAX_PATH];
    char idxpath[VP_MAX_PATH];
    struct VpIdxHdr ihdr;
    int i, nok = 0, nfail = 0, nskip = 0, n200 = 0;
    int last = VP_OK, rc, need_full = 0;
    int recs = 0, raw = 0;
    struct VpIdxDiff diff;

    if (err && errcap > 0) err[0] = 0;
    if (g_nsrc <= 0) {
        rc = vp_sources_load(err, errcap);
        if (rc != VP_OK) return rc;
    }
    rc = s_init();
    if (rc != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d bytes)", (int)VP_SRC_PKGS_MAX);
        return rc;
    }
    if (lists_dir(dir, (int)sizeof dir) != 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "lists dir path too long");
        vp_log(VP_TAG, "update fail reason=lists-path-too-long");
        return VP_E_PATH;
    }
    if (mkdir_p(dir) != 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "mkdir fail %s", dir);
        vp_log(VP_TAG, "update fail reason=mkdir dir=%s", dir);
        return VP_E_IO;
    }
    /* ⑤ 索引不存在/损坏 -> 本次一律 full（判据 ⑤）。判定一次，循环里复用。
     * ★ 先 vp_exists 再 open：第一次 update 之前"索引不存在"是**正常状态**，
     *   直接调 vp_idx_open 会打一行假的 `index ERR reason=no-index`。 */
    if (vp_path(idxpath, (int)sizeof idxpath, g_root, VP_FILE_INDEX) != 0) need_full = 1;
    else if (!vp_exists(idxpath)) need_full = 1;
    else if (vp_idx_open(idxpath, &ihdr) != VP_OK) need_full = 1;

    for (i = 0; i < g_nsrc; i++) {
        const char* nm = vp_pool_str(&g_pool, g_src[i].o_name);
        const char* ty = vp_pool_str(&g_pool, g_src[i].o_type);
        const char* ur = vp_pool_str(&g_pool, g_src[i].o_url);
        const char* bs = vp_pool_str(&g_pool, g_src[i].o_base);
        struct VpMark mk;
        char lp[VP_MAX_PATH];
        char tp[VP_MAX_PATH];
        char re[96];
        char sha[65];
        const char* mode = "failed";
        int len = -1, pk = 0, got200 = 0, raw_rc = 0;

        mark_zero(&mk);        /* 任何 goto sfail 之前 mk 都必须可安全使用 */
        g_src[i].fetched = 0;
        g_src[i].npkgs = 0;
        re[0] = 0;
        if (!g_src[i].enabled) {
            nskip++;
            vp_log(VP_TAG, "update source=%s state=skipped reason=disabled", nm);
            continue;
        }
        if (lists_file(i, lp, (int)sizeof lp) != 0 ||
            cat2(tp, (int)sizeof tp, lp, ".tmp", 0) < 0) {
            last = VP_E_PATH;
            vp_strcpy_cap(re, (int)sizeof re, "lists path too long");
            goto sfail;
        }
        mark_read(i, &mk);

        if (vp_starts(ur, "file://")) {
            /* file:// 没有验证器可用：读落盘的仓库文件，用 sha256 自己判 unchanged。 */
            char rel[VP_MAX_PATH], sp[VP_MAX_PATH];
            int n, changed;
            if (cat2(rel, (int)sizeof rel, bs, "Packages", 1) < 0) {
                last = VP_E_PATH;
                vp_strcpy_cap(re, (int)sizeof re, "repo path too long");
                goto sfail;
            }
            if (vp_path(sp, (int)sizeof sp, g_root, rel) != 0) {
                last = VP_E_PATH;
                vp_strcpy_cap(re, (int)sizeof re, "repo path too long (root)");
                goto sfail;
            }
            n = vp_read_file(sp, s_pkgs, VP_LIST_READ_MAX);
            if (n == -2) {
                last = VP_E_SIZE;
                vp_strcpy_cap(re, (int)sizeof re, "Packages at or above the 1 MiB read cap");
                goto sfail;
            }
            if (n < 0) {
                last = VP_E_IO;
                vp_fmt(re, (int)sizeof re, "read fail %s", sp);
                goto sfail;
            }
            len = n;
            vp_sha256_buf(s_pkgs, len, sha);
            changed = !(mk.exists && mk.sha256[0] && vp_streq(mk.sha256, sha));
            if (!changed && vp_exists(lp)) {
                mode = "unchanged";
                pk = count_pkgs_file(lp);
            } else {
                rc = write_lists_atomic(lp, tp, s_pkgs, len, &raw_rc);
                if (rc != VP_OK) {
                    last = rc;
                    /* 失败要**可分辨**：space/eacces/io + 原始 errno */
                    vp_fmt(re, (int)sizeof re, "%s", write_reason(raw_rc));
                    goto sfail;
                }
                pk = count_pkgs((const char*)s_pkgs, len);
                /* 条件请求的判据在 file:// 上不成立：如实打 full + reason=no-validator */
                mode = "full";
                re[0] = 0;
                vp_strcpy_cap(re, (int)sizeof re, "no-validator");
            }
            vp_fmt(mk.name, (int)sizeof mk.name, "%s", nm);
            vp_strcpy_cap(mk.url, (int)sizeof mk.url, ur);
            vp_strcpy_cap(mk.sha256, (int)sizeof mk.sha256, sha);
            mk.bytes = len;
            mk.at = vp_now();
            vp_strcpy_cap(mk.mode, (int)sizeof mk.mode, mode);
            mark_write(i, &mk);
        } else if (vp_starts(ur, "http://")) {
            char ug[VP_MAX_URL + 16], le[96];
            char h_if_none[200], h_if_mod[120];
            const char* hdrs[1];
            struct VpHttpResp rsp;
            int nh = 0, n2 = 0;
            int cond = 0;          /* 1 = 发了条件请求 */

            if (cat2(ug, (int)sizeof ug, ur, "Packages", 1) < 0) {
                last = VP_E_PATH;
                vp_strcpy_cap(re, (int)sizeof re, "url too long");
                goto sfail;
            }
            /* 判据 ①②③⑤：任一成立就 full（不带验证器）。 */
            if (need_full)                          { re[0] = 0; vp_strcpy_cap(re, (int)sizeof re, "no-index"); }
            else if (!mk.exists)                    { re[0] = 0; vp_strcpy_cap(re, (int)sizeof re, "no-mark"); }
            else if (!vp_streq(mk.url, ur))         { re[0] = 0; vp_strcpy_cap(re, (int)sizeof re, "url-changed"); }
            else if (vp_streq(mk.mode, "failed"))   { re[0] = 0; vp_strcpy_cap(re, (int)sizeof re, "last-failed"); }
            else if (mk.etag[0]) {
                (void)vp_fmt(h_if_none, (int)sizeof h_if_none, "If-None-Match: %s", mk.etag);
                hdrs[nh++] = h_if_none;
                cond = 1;
            } else if (mk.lastmod[0]) {
                (void)vp_fmt(h_if_mod, (int)sizeof h_if_mod, "If-Modified-Since: %s", mk.lastmod);
                hdrs[nh++] = h_if_mod;
                cond = 1;
            } else {
                re[0] = 0; vp_strcpy_cap(re, (int)sizeof re, "no-validator");
            }
            rsp.status = 0; rsp.etag[0] = 0; rsp.lastmod[0] = 0;
            rsp.content_length = -1; rsp.chunked = 0;
            le[0] = 0;
            rc = vp_http_get_hdr(ug, hdrs, nh, s_pkgs, VP_LIST_READ_MAX, &n2, &rsp, le, (int)sizeof le);
            if (rc == VP_HTTP_NOTMOD) {
                /* ★ 304：**成功**。不读 body、不碰 lists，只刷新 mark 并复用本地 lists 重建索引。 */
                mode = "unchanged";
                pk = count_pkgs_file(lp);
                vp_fmt(mk.name, (int)sizeof mk.name, "%s", nm);
                vp_strcpy_cap(mk.url, (int)sizeof mk.url, ur);
                if (rsp.etag[0]) vp_strcpy_cap(mk.etag, (int)sizeof mk.etag, rsp.etag);
                if (rsp.lastmod[0]) vp_strcpy_cap(mk.lastmod, (int)sizeof mk.lastmod, rsp.lastmod);
                /* 304 没给正文：bytes 保留上次的值（绝不编一个 0 出来） */
                if (pk <= 0) vp_strcpy_cap(re, (int)sizeof re, "304-but-no-lists");
                mk.at = vp_now();
                vp_strcpy_cap(mk.mode, (int)sizeof mk.mode, mode);
                mark_write(i, &mk);
            } else if (rc == VP_OK) {
                int same;
                len = n2;
                vp_sha256_buf(s_pkgs, len, sha);
                /* ★ 内容一模一样就不重写 lists（"若内容一致就不必重写"）：
                 *   ① 少一次 410 KB 写 → P1..P3 的峰值直接砍一半（2 MiB 空闲很紧）；
                 *   ② 少一次替换 → 少一类"预置文件属主/权限"的失败面。
                 *   判据只看**自己上次写下去的 sha256**（mark 里那份），不看服务端承诺。 */
                same = (mk.sha256[0] && vp_streq(mk.sha256, sha) && vp_exists(lp));
                if (!same) {
                    rc = write_lists_atomic(lp, tp, s_pkgs, len, &raw_rc);
                    if (rc != VP_OK) {
                        last = rc;
                        vp_fmt(re, (int)sizeof re, "%s", write_reason(raw_rc));
                        goto sfail;
                    }
                }
                pk = count_pkgs((const char*)s_pkgs, len);
                /* 走条件请求且拿到 200 = 内容真变了 -> delta；否则 full */
                mode = cond ? "delta" : "full";
                got200 = 1;
                vp_fmt(mk.name, (int)sizeof mk.name, "%s", nm);
                vp_strcpy_cap(mk.url, (int)sizeof mk.url, ur);
                if (rsp.etag[0]) vp_strcpy_cap(mk.etag, (int)sizeof mk.etag, rsp.etag);
                else mk.etag[0] = 0;
                if (rsp.lastmod[0]) vp_strcpy_cap(mk.lastmod, (int)sizeof mk.lastmod, rsp.lastmod);
                else mk.lastmod[0] = 0;
                vp_strcpy_cap(mk.sha256, (int)sizeof mk.sha256, sha);
                mk.bytes = len;
                mk.at = vp_now();
                vp_strcpy_cap(mk.mode, (int)sizeof mk.mode, mode);
                mark_write(i, &mk);
                if (same) vp_dbg(VP_TAG, "update lists skip-write source=%s reason=same-sha256", nm);
            } else {
                last = rc;
                vp_fmt(re, (int)sizeof re, "http: %s", le[0] ? le : "fail");
                goto sfail;
            }
        } else {
            last = VP_E_UNSUP;
            vp_strcpy_cap(re, (int)sizeof re, "url scheme is neither file:// nor http://");
            goto sfail;
        }

        g_src[i].fetched = 1;
        g_src[i].npkgs = pk;
        nok++;
        if (got200) n200++;
        /* 逐源一行（格式按 vp_idx.h 的打点契约，勿改）：re 在这里只用于 full 的 reason */
        if (re[0] && vp_streq(mode, "full"))
            vp_log(VP_TAG, "update source=%s type=%s url=%s mode=%s reason=%s pkgs=%d bytes=%d",
                   nm, ty, ur, mode, re, pk, len < 0 ? 0 : len);
        else
            vp_log(VP_TAG, "update source=%s type=%s url=%s mode=%s pkgs=%d bytes=%d",
                   nm, ty, ur, mode, pk, len < 0 ? 0 : len);
        continue;
    sfail:
        nfail++;
        if (err && errcap > 0 && !err[0]) vp_fmt(err, errcap, "source=%s %s", nm, re);
        /* ★ 失败必须**带原始码**：reason 说类别（space/eacces/io/http:…），rc 说 errno。
         *   没有 rc 的 "reason=write" 就是 v0.14.0 第一轮查不出根因的那个坑。 */
        vp_log(VP_TAG, "update source=%s type=%s url=%s mode=failed reason=%s rc=%d pkgs=0 bytes=0",
               nm, ty, ur, re[0] ? re : "fail", raw_rc);
        /* 判据 ③：把 failed 落到 mark 上，下次这个源强制 full */
        vp_fmt(mk.name, (int)sizeof mk.name, "%s", nm);
        vp_strcpy_cap(mk.url, (int)sizeof mk.url, ur);
        vp_strcpy_cap(mk.mode, (int)sizeof mk.mode, "failed");
        mk.at = vp_now();
        mark_write(i, &mk);
        continue;
    }

    /* ---- ★ 一个源都没启用：**不建索引、不碰 vpm.db** ----
     *   理由：这种情况下"重建"只会拿空/旧 lists 覆盖掉上次的好索引 —— 等于用一次
     *   无效配置把用户的索引砸了（P5-3 的判据）。直接如实返回 usage。 */
    if (nok == 0 && nfail == 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "no enabled sources (%d skipped)", nskip);
        vp_log(VP_TAG, "update fail sources=%d enabled=0 skipped=%d", g_nsrc, nskip);
        return VP_E_USAGE;
    }

    /* ---- 否则无论 full/delta/unchanged/failed 都重建索引（unchanged 用本地 lists 重建）---- */
    diff.add = diff.del = diff.chg = 0;
    diff.valid = 0;
    diff.had_old = 0;
    rc = vp_idx_build(need_full ? 1u : 0u, &recs, &raw, &diff, err, errcap);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "update fail reason=index-build rc=%s sources=%d failed=%d skipped=%d",
               vp_err_name(rc), g_nsrc, nfail, nskip);
        return rc;
    }
    /* ★ 索引已经 rename 生效：紧接着把 state 刷成真值（商店侧只信 r->state，读侧不再查 g_db）。
     *   失败**不删索引**（它本身可用），但 update 必须如实报失败 —— 否则商店会拿
     *   "全是能装"的角标去画界面，而用户其实已经装了 3 个包。 */
    rc = vp_idx_sync_state(idxpath);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "update fail reason=index-state rc=%s sources=%d failed=%d skipped=%d",
               vp_err_name(rc), g_nsrc, nfail, nskip);
        return rc;
    }
    /* delta 行只在"**有**旧索引基线 + 本轮真有源拿到 200"时才打（方案 §5：与上一版逐条比对） */
    if (n200 > 0 && diff.valid && diff.had_old)
        vp_log(VP_TAG, "update delta +%d -%d ~%d totals=%d",
               diff.add, diff.del, diff.chg, recs);


    if (nok == 0) {
        if (last == VP_OK) last = VP_E_IO;
        vp_log(VP_TAG, "update fail sources=%d failed=%d skipped=%d", g_nsrc, nfail, nskip);
        return last;
    }
    vp_log(VP_TAG, "update ok sources=%d packages=%d", nok, recs);
    return VP_OK;
}


/* ------------------------------------------------------------------ merge */

struct Stanza {
    const char* name;
    const char* ver;
    const char* arch;
    const char* type;
    const char* sect;
    const char* summ;
    const char* desc;
    const char* file;
    const char* sha;
    const char* md;      /* Manifest-Display */
    const char* me;      /* Manifest-Exec */
    const char* mi;      /* Manifest-Icon */
    const char* dep;
    const char* conf;
    const char* prov;
    const char* rep;
    long long size;
    int line;            /* stanza 首行行号（报错定位用） */
};

static void st_zero(struct Stanza* st)
{
    st->name = 0; st->ver = 0; st->arch = 0; st->type = 0;
    st->sect = 0; st->summ = 0; st->desc = 0; st->file = 0;
    st->sha = 0; st->md = 0; st->me = 0; st->mi = 0;
    st->dep = 0; st->conf = 0; st->prov = 0; st->rep = 0;
    st->size = 0;
    st->line = 0;
}

static int key_is(const char* k, int kl, const char* want)
{
    int i;
    for (i = 0; i < kl; i++) {
        if (!want[i] || k[i] != want[i]) return 0;
    }
    return want[kl] == 0;
}

/* 字段派发。返回 1 = 认识；0 = 不认识（索引里可能有 Debian 的多种附加字段，必须放过）。
 * 注意：vpm.h ② 节列的字段一个都不能漏。 */
static int st_set(struct Stanza* st, const char* k, int kl, const char* v)
{
    if (key_is(k, kl, "Package"))      { st->name = v; return 1; }
    if (key_is(k, kl, "Version"))      { st->ver = v;  return 1; }
    if (key_is(k, kl, "Architecture")) { st->arch = v; return 1; }
    if (key_is(k, kl, "Type"))         { st->type = v; return 1; }
    if (key_is(k, kl, "Section"))      { st->sect = v; return 1; }
    if (key_is(k, kl, "Summary"))      { st->summ = v; return 1; }
    if (key_is(k, kl, "Description"))  { st->desc = v; return 1; }
    if (key_is(k, kl, "Filename"))     { st->file = v; return 1; }
    if (key_is(k, kl, "SHA256"))       { st->sha = v;  return 1; }
    if (key_is(k, kl, "Depends"))      { st->dep = v;  return 1; }
    if (key_is(k, kl, "Conflicts"))    { st->conf = v; return 1; }
    if (key_is(k, kl, "Provides"))     { st->prov = v; return 1; }
    if (key_is(k, kl, "Replaces"))     { st->rep = v;  return 1; }
    if (key_is(k, kl, "Manifest-Display")) { st->md = v; return 1; }
    if (key_is(k, kl, "Manifest-Exec"))    { st->me = v; return 1; }
    if (key_is(k, kl, "Manifest-Icon"))    { st->mi = v; return 1; }
    if (key_is(k, kl, "Size")) {
        long long sz = 0;
        int got = 0;
        while (*v == ' ' || *v == '\t') v++;
        while (*v >= '0' && *v <= '9') { sz = sz * 10 + (*v - '0'); v++; got = 1; }
        if (got) st->size = sz;
        return 1;
    }
    return 0;
}

/* Provides 只支持裸名字：把 "foo (= 1.2)" / "foo:any" 里版本部分砍掉，返回有效长度 */
static int prov_bare(const char* g, int len)
{
    int i;
    for (i = 0; i < len; i++) {
        if (g[i] == ' ' || g[i] == '\t' || g[i] == '(' || g[i] == '|') return i;
    }
    return len;
}

/* 把逗号分隔的关系组写进池 + int 池。p 指向可写缓冲（s_pkgs），原地切 ','。
 * *off 返回 g_ints 的第一项下标，*n 返回条数（契约：off/ndep 是一段连续下标）。 */
static int rel_flush(char* p, int prov, int* off_out, int* n_out)
{
    int off = 0, n = 0;
    *off_out = 0;
    *n_out = 0;
    if (!p) return VP_OK;
    while (*p) {
        char* g = p;
        char tail;
        char* gs;
        int glen, o, idx;
        while (*p && *p != ',') p++;
        tail = *p;
        *p = 0;
        gs = vp_trim(g);
        glen = vp_strlen(gs);
        if (prov) glen = prov_bare(gs, glen);
        if (glen > 0) {
            o = vp_pool_put(&g_pool, gs, glen);
            if (o < 0) return -1;
            idx = vp_iput(&g_ints, o);
            if (idx < 0) return -1;
            if (n == 0) off = idx;
            else if (idx != off + n) return -1;   /* 必须连续，否则契约被破坏 */
            n++;
        }
        if (!tail) break;
        *p = tail;
        p++;
    }
    *off_out = off;
    *n_out = n;
    return 0;
}

static int merge_err(int code, int stanza, int line, const char* why)
{
    const char* nm = "?";
    if (s_msrc >= 0 && s_msrc < g_nsrc) nm = vp_pool_str(&g_pool, g_src[s_msrc].o_name);
    if (s_merr && s_merrcap > 0) {
        vp_fmt(s_merr, s_merrcap, "source=%s stanza=%d line=%d %s", nm, stanza, line, why);
    }
    vp_log(VP_TAG, "merge fail source=%s stanza=%d line=%d reason=%s", nm, stanza, line, why);
    return code;
}

static int st_flush(struct Stanza* st, int si, int stanza)
{
    struct VpPkg* pk;
    const char* typev;
    int o, rc, i;

    if (!st->name || !*st->name) return merge_err(VP_E_FORMAT, stanza, st->line, "missing Package");
    if (!st->ver || !*st->ver)   return merge_err(VP_E_FORMAT, stanza, st->line, "missing Version");

    /* 值都指向 s_pkgs（可写）：先把首尾空白在原位剪掉，**再**做重名重版本的比较与入池。
     * 顺序不能反：反了会拿 "foo " 去和池里的 "foo" 比，同一行尾部多个空格就被当成两条。 */
    vp_trim((char*)st->name);
    vp_trim((char*)st->ver);
    if (st->arch) vp_trim((char*)st->arch);
    if (st->type) vp_trim((char*)st->type);
    if (st->sect) vp_trim((char*)st->sect);
    if (st->summ) vp_trim((char*)st->summ);
    if (st->desc) vp_trim((char*)st->desc);
    if (st->file) vp_trim((char*)st->file);

    /* 同名同版本：只留源序号最小的那条。源按 sources.list 顺序遍历，先到的就是优先级最高的。 */
    for (i = 0; i < g_nindex; i++) {
        if (vp_streq(vp_pool_str(&g_pool, g_index[i].o_name), st->name) &&
            vp_streq(vp_pool_str(&g_pool, g_index[i].o_ver), st->ver)) {
            vp_dbg(VP_TAG, "merge dup name=%s ver=%s src=%d keep-src=%d",
                   st->name, st->ver, si, g_index[i].src);
            return VP_OK;
        }
    }
    /* ★ v0.14.0：表满判据只看**实际容量**（g_index_cap = 索引条数）。
     *   VP_MAX_PKGS 已经降级成硬保护上限（200000），不再是这里的天花板。 */
    if (g_nindex >= g_index_cap) {
        char why[96];
        vp_fmt(why, (int)sizeof why, "index table full (cap=%d, 按索引实际条数映射)", g_index_cap);
        return merge_err(VP_E_NOMEM, stanza, st->line, why);
    }

    /* (空白已在上面剪掉；这里只剩把字段写进池/表) */

    pk = &g_index[g_nindex];
    o = put_str(st->name);                if (o < 0) goto nomem; pk->o_name = o;
    o = put_str(st->ver);                 if (o < 0) goto nomem; pk->o_ver = o;
    o = put_str(st->arch ? st->arch : "");if (o < 0) goto nomem; pk->o_arch = o;
    /* Type 缺省取**源**的 type：Debian 的 Packages 里没有 Type 字段，
     * 不补这一层，linux/windows 源里的包会被当成 native。 */
    typev = (st->type && *st->type) ? st->type : vp_pool_str(&g_pool, g_src[si].o_type);
    o = put_str(typev);                   if (o < 0) goto nomem; pk->o_type = o;
    o = put_str(st->sect ? st->sect : ""); if (o < 0) goto nomem; pk->o_section = o;
    o = put_str(st->file ? st->file : ""); if (o < 0) goto nomem; pk->o_file = o;
    o = put_str(st->summ ? st->summ : ""); if (o < 0) goto nomem; pk->o_summary = o;
    o = put_str(st->desc ? st->desc : ""); if (o < 0) goto nomem; pk->o_desc = o;
    o = put_str(st->md ? st->md : "");     if (o < 0) goto nomem; pk->o_m_display = o;
    o = put_str(st->me ? st->me : "");     if (o < 0) goto nomem; pk->o_m_exec = o;
    o = put_str(st->mi ? st->mi : "");     if (o < 0) goto nomem; pk->o_m_icon = o;
    pk->has_manifest = (st->md && *st->md) || (st->me && *st->me) || (st->mi && *st->mi);

    pk->size = st->size;
    pk->sha256[0] = 0;
    if (st->sha && *st->sha) {
        int sl = vp_strlen(st->sha);
        if (sl != 64) return merge_err(VP_E_FORMAT, stanza, st->line, "SHA256 is not 64 hex chars");
        for (i = 0; i < 64; i++) {
            char ch = st->sha[i];
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) {
                return merge_err(VP_E_FORMAT, stanza, st->line, "SHA256 has non-hex char");
            }
            pk->sha256[i] = ch;
        }
        pk->sha256[64] = 0;
    }

    rc = rel_flush((char*)st->dep, 0, &pk->dep_off, &pk->ndep);
    if (rc < 0) goto nomem;
    rc = rel_flush((char*)st->conf, 0, &pk->conf_off, &pk->nconf);
    if (rc < 0) goto nomem;
    rc = rel_flush((char*)st->prov, 1, &pk->prov_off, &pk->nprov);
    if (rc < 0) goto nomem;
    rc = rel_flush((char*)st->rep, 0, &pk->rep_off, &pk->nrep);
    if (rc < 0) goto nomem;

    pk->src = si;
    g_nindex++;
    g_src[si].npkgs++;
    return VP_OK;

nomem:
    return merge_err(VP_E_NOMEM, stanza, st->line, "pool/ints full");
}

/* 一份 Packages 缓冲的 stanza 解析（原地把 '\n' 改成 '\0'、续行拼接，缓冲是**我们自己的副本**） */
static int lists_merge_buf(char* buf, int len, int si)
{
    struct Stanza st;
    int pos = 0, lineno = 0, nstz = 0, in_stz = 0, rc;
    char* end = buf + len;
    char* cur_nul = 0;   /* 当前字段值末尾那个 NUL 的位置：续行时改成空格把两行接起来 */

    while (pos <= len) {
        char* ls = buf + pos;
        char* nl = ls;
        char* le;
        char* line_nul;
        int has_nl = 0;

        while (nl < end && *nl != '\n') nl++;
        if (nl < end) { *nl = 0; has_nl = 1; }
        else *end = 0;                       /* 最后一行没有 '\n'：映射时留了余量 */
        pos = (int)(nl - buf) + 1;
        lineno++;
        le = ls;
        while (*le) le++;
        line_nul = has_nl ? nl : le;      /* 值末尾 NUL 的位置（续行拼接口） */
        if (le > ls && le[-1] == '\r') { le[-1] = 0; if (has_nl) line_nul = le - 1; }

        if (!*ls) {   /* 空行 = stanza 边界 */
            if (in_stz) {
                rc = st_flush(&st, si, nstz);
                if (rc != VP_OK) return rc;
                in_stz = 0;
                st_zero(&st);
            }
            cur_nul = 0;
            if (!has_nl) break;
            continue;
        }
        if (*ls == '#') { if (!has_nl) break; continue; }   /* 注释行（我们自己的文件不会有，容忍） */
        if (*ls == ' ' || *ls == '\t') {
            /* 续行：把上一行的 NUL 换成空格，值自动延到本行末（Debian 的 Description 常用） */
            if (in_stz && cur_nul && *cur_nul == 0) {
                *cur_nul = ' ';
                cur_nul = line_nul;
            }
            if (!has_nl) break;
            continue;
        }
        {
            char* colon = ls;
            char* val;
            while (*colon && *colon != ':') colon++;
            if (!*colon) return merge_err(VP_E_FORMAT, nstz + 1, lineno, "line is not 'Key: value'");
            *colon = 0;
            val = colon + 1;
            while (*val == ' ' || *val == '\t') val++;
            if (!in_stz) { in_stz = 1; nstz++; st_zero(&st); st.line = lineno; }
            /* 不认识的键一律放过：Debian 的 Packages 里有 MD5sum/Priority/Homepage 等一堆附加字段 */
            (void)st_set(&st, ls, (int)(colon - ls), val);
            cur_nul = line_nul;
        }
        if (!has_nl) break;
    }
    if (in_stz) {
        rc = st_flush(&st, si, nstz);
        if (rc != VP_OK) return rc;
    }
    return VP_OK;
}

/* ==================== ★ v0.14.0：g_index 的**按需定容** ====================
 * 旧实现：vp_global_init() 里 vp_map(VP_MAX_PKGS * sizeof(VpPkg)) = 4096 条定长表，
 * 第 4097 条直接把整次 update 判死。现在容量按**实际条数**来：
 *   need = max(落盘索引的 rec_count, 所有 lists 的 stanza 条数上界)
 * 取上界是因为合并是"同名不同版本都留一条"，所以 g_index 条数 ≥ 去重后的条数、
 * ≤ stanza 总数 —— 用 stanza 上界定容**不会**写越界，也不需要增长拷贝。
 * 一旦定好就不再缩小（单进程一次性运行；vp_map 没有 munmap 原语）。
 */
static int ensure_index_cap(char* err, int errcap)
{
    struct VpIdxHdr h;
    char path[VP_MAX_PATH];
    int need = 0, si;
    struct VpPkg* tbl;

    if (g_index && g_index_cap > 0) return VP_OK;
    /* 索引头（不存在就别去开：vpm 的第一次 update 之前这是正常状态，不该打 ERR） */
    if (vp_path(path, (int)sizeof path, g_root, VP_FILE_INDEX) == 0 && vp_exists(path) &&
        vp_idx_open(path, &h) == VP_OK) need = (int)h.rec_count;
    for (si = 0; si < g_nsrc; si++) {
        char lp[VP_MAX_PATH];
        int n;
        if (!g_src[si].enabled) continue;
        if (lists_file(si, lp, (int)sizeof lp) != 0) continue;
        n = count_pkgs_file(lp);
        if (n > 0) need += n;
    }
    if (need < 1) need = 1;
    if (need > VP_MAX_PKGS) {
        if (err && errcap > 0) vp_fmt(err, errcap, "index too big: %d > hard cap %d", need, VP_MAX_PKGS);
        vp_log(VP_TAG, "index ERR reason=too-big got=%d want=%d", need, VP_MAX_PKGS);
        return VP_E_NOMEM;
    }
    tbl = (struct VpPkg*)vp_map((long)need * (long)sizeof(struct VpPkg));
    if (!tbl) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d pkgs = %d B)",
                                      need, need * (int)sizeof(struct VpPkg));
        vp_log(VP_TAG, "fatal stage=init reason=nomem what=index bytes=%d",
               need * (int)sizeof(struct VpPkg));
        return VP_E_NOMEM;
    }
    g_index = tbl;
    g_index_cap = need;
    g_nindex = 0;
    vp_dbg(VP_TAG, "index map cap=%d bytes=%d (按索引实际条数定容)",
           need, need * (int)sizeof(struct VpPkg));
    return VP_OK;
}


/* 合并的唯一实现（公开的两个入口都走它，不许有第二套）。 */
static int merge_into_index(char* err, int errcap)
{
    int si, used = 0, nskip = 0, rc;
    char lp[VP_MAX_PATH];

    if (err && errcap > 0) err[0] = 0;
    rc = s_init();
    if (rc != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d bytes)", (int)VP_SRC_PKGS_MAX);
        return rc;
    }
    /* 只清 g_index 与计数；g_ints 的已用部分不清 —— 状态库（g_db）的 dep_off 也指向它，
     * 清掉会让已 load 的库记录指向垃圾。重复 merge 只会多占 int 池，不会破坏正确性。 */
    g_nindex = 0;
    s_merr = err;
    s_merrcap = errcap;

    for (si = 0; si < g_nsrc; si++) {
        int n;
        g_src[si].npkgs = 0;
        g_src[si].fetched = 0;
        if (!g_src[si].enabled) { nskip++; continue; }
        s_msrc = si;
        if (lists_file(si, lp, (int)sizeof lp) != 0) {
            return merge_err(VP_E_PATH, 0, 0, "lists path too long");
        }
        if (!vp_exists(lp)) {
            /* 该源从没 update 过：跳过并计数，不算错（用户可能只想用其它源） */
            nskip++;
            vp_dbg(VP_TAG, "merge source=%s state=skipped reason=no-lists",
                   vp_pool_str(&g_pool, g_src[si].o_name));
            continue;
        }
        n = vp_read_file(lp, s_pkgs, VP_LIST_READ_MAX);
        if (n == -2) return merge_err(VP_E_SIZE, 0, 0, "lists file at or above the 1 MiB read cap");
        if (n < 0)   return merge_err(VP_E_IO, 0, 0, "read lists file fail");
        s_pkgs[n] = 0;
        g_src[si].fetched = 1;
        rc = lists_merge_buf((char*)s_pkgs, n, si);
        if (rc != VP_OK) return rc;
        used++;
    }
    s_msrc = -1;
    vp_log(VP_TAG, "merge sources=%d packages=%d skipped=%d", used, g_nindex, nskip);
    return VP_OK;
}

/* ==================== 两个公开入口（同一份合并实现）==================== */
/* install / info / 文本 list：先把 g_index 按**实际条数**定容，再合并。
 * 为什么不能只靠落盘索引：200 B 记录里没有 Filename / SHA256 / Depends，
 * 只装摘要会让 install 静默丢掉依赖链（vp_idx.h 的读侧注释里有同样的登记）。 */
int vp_index_load_full(char* err, int errcap)
{
    int rc;
    if (err && errcap > 0) err[0] = 0;
    if (g_nsrc <= 0) {
        rc = vp_sources_load(err, errcap);
        if (rc != VP_OK) return rc;
    }
    if (s_init() != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d bytes)", (int)VP_SRC_PKGS_MAX);
        return VP_E_NOMEM;
    }
    rc = ensure_index_cap(err, errcap);
    if (rc != VP_OK) return rc;
    return merge_into_index(err, errcap);
}

/* 兼容入口：语义与 vp_index_load_full 完全一致（旧调用点不用改） */
int vp_index_merge(char* err, int errcap)
{
    return vp_index_load_full(err, errcap);
}

/* ------------------------------------------------------------------ 查名字 */

/* 确定性挑最好的那条：版本最高 -> 版本相同取 src 最小 -> 再取下标最小。三种命令都靠它。 */
static int better(int cur, int cand)
{
    int c;
    if (cur < 0) return 1;
    if (cand == cur) return 0;
    c = vp_vercmp(vp_pool_str(&g_pool, g_index[cand].o_ver),
                  vp_pool_str(&g_pool, g_index[cur].o_ver));
    if (c > 0) return 1;
    if (c < 0) return 0;
    if (g_index[cand].src < g_index[cur].src) return 1;
    if (g_index[cand].src > g_index[cur].src) return 0;
    return cand < cur;
}

int vp_index_best(const char* name, int op, const char* ver)
{
    int i, best = -1;
    if (!name || !*name) return -1;
    for (i = 0; i < g_nindex; i++) {
        if (!vp_streq(vp_pool_str(&g_pool, g_index[i].o_name), name)) continue;
        if (op != VP_OP_NONE) {
            if (!vp_ver_satisfies(vp_pool_str(&g_pool, g_index[i].o_ver), op, ver ? ver : "")) continue;
        }
        if (better(best, i)) best = i;
    }
    return best;
}

int vp_index_provides(const char* name)
{
    int i, j, best = -1;
    if (!name || !*name) return -1;
    for (i = 0; i < g_nindex; i++) {
        int hit = 0;
        if (g_index[i].nprov <= 0 || g_index[i].prov_off < 0) continue;
        for (j = 0; j < g_index[i].nprov; j++) {
            int off = g_ints.v[g_index[i].prov_off + j];
            if (vp_streq(vp_pool_str(&g_pool, off), name)) { hit = 1; break; }
        }
        if (hit && better(best, i)) best = i;
    }
    return best;
}
