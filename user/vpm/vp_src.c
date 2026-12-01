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

/* 原子落盘：写 .tmp -> rename；不支持 rename 就退化成直接覆盖（内容仍逐字节一致） */
static int write_lists_atomic(const char* path, const char* tmp,
                              const unsigned char* buf, int len)
{
    int rc = vp_write_file(tmp, buf, len);
    if (rc == 0) {
        if (vp_rename(tmp, path) == 0) return VP_OK;
        vp_unlink(tmp);   /* rename 不可用（跨卷/老 FS）-> 退化 */
    }
    rc = vp_write_file(path, buf, len);
    if (rc != 0) return VP_E_IO;
    return VP_OK;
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

int vp_index_update(char* err, int errcap)
{
    char dir[VP_MAX_PATH];
    int i, nok = 0, nfail = 0, nskip = 0, last = VP_OK, rc;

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

    for (i = 0; i < g_nsrc; i++) {
        const char* nm = vp_pool_str(&g_pool, g_src[i].o_name);
        const char* ty = vp_pool_str(&g_pool, g_src[i].o_type);
        const char* ur = vp_pool_str(&g_pool, g_src[i].o_url);
        const char* bs = vp_pool_str(&g_pool, g_src[i].o_base);
        char lp[VP_MAX_PATH];
        char tp[VP_MAX_PATH];
        char re[96];
        int len = -1, pk;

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
        if (vp_starts(ur, "file://")) {
            char rel[VP_MAX_PATH], sp[VP_MAX_PATH];
            int n;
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
        } else if (vp_starts(ur, "http://")) {
            char ug[VP_MAX_URL + 16], le[96];
            int n2 = 0;
            if (cat2(ug, (int)sizeof ug, ur, "Packages", 1) < 0) {
                last = VP_E_PATH;
                vp_strcpy_cap(re, (int)sizeof re, "url too long");
                goto sfail;
            }
            le[0] = 0;
            rc = vp_http_get(ug, s_pkgs, VP_LIST_READ_MAX, &n2, le, (int)sizeof le);
            if (rc != VP_OK) {
                last = rc;
                vp_fmt(re, (int)sizeof re, "http: %s", le[0] ? le : "fail");
                goto sfail;
            }
            len = n2;
        } else {
            last = VP_E_UNSUP;
            vp_strcpy_cap(re, (int)sizeof re, "url scheme is neither file:// nor http://");
            goto sfail;
        }

        rc = write_lists_atomic(lp, tp, s_pkgs, len);
        if (rc != VP_OK) {
            last = rc;
            vp_fmt(re, (int)sizeof re, "write fail %s", lp);
            goto sfail;
        }
        pk = count_pkgs((const char*)s_pkgs, len);
        g_src[i].fetched = 1;
        g_src[i].npkgs = pk;
        nok++;
        vp_log(VP_TAG, "update source=%s type=%s url=%s pkgs=%d bytes=%d", nm, ty, ur, pk, len);
        continue;
    sfail:
        nfail++;
        if (err && errcap > 0 && !err[0]) vp_fmt(err, errcap, "source=%s %s", nm, re);
        vp_log(VP_TAG, "update source=%s state=failed reason=%s", nm, re);
        continue;
    }

    if (nok == 0) {
        if (nfail == 0) {
            if (err && errcap > 0) vp_fmt(err, errcap, "no enabled sources (%d skipped)", nskip);
            vp_log(VP_TAG, "update fail sources=%d enabled=0 skipped=%d", g_nsrc, nskip);
            return VP_E_USAGE;
        }
        if (last == VP_OK) last = VP_E_IO;
        vp_log(VP_TAG, "update fail sources=%d failed=%d skipped=%d", g_nsrc, nfail, nskip);
        return last;
    }
    rc = vp_index_merge(err, errcap);
    if (rc != VP_OK) return rc;
    vp_log(VP_TAG, "update ok sources=%d packages=%d", nok, g_nindex);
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
    if (g_nindex >= VP_MAX_PKGS) {
        return merge_err(VP_E_NOMEM, stanza, st->line, "index full (VP_MAX_PKGS=4096)");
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

int vp_index_merge(char* err, int errcap)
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
