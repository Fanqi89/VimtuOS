/* user/browser/vimtu_js_bridge.c —— 宿主侧 JS 扩展桥（M2：能拿数据）
 *
 * 【它解决什么问题】
 *   NetSurf 的 binding 是 nsgenbind 从 WebIDL + .bnd 生成的：`document` / `element` /
 *   `addEventListener` 这些 DOM 侧都齐（EventTarget 的未实现数是 0），但**下面这几样上游根本没有**：
 *     - `XMLHttpRequest` / `fetch`（生成物里没有 xml_http_request.c / xhr.c / fetch.c）
 *     - `localStorage`（storage.c 有壳，6 个方法全是 NOT_IMPLEMENTED）
 *     - `console`（只有一次性的 dukky 错误 dump，没有 console 对象）
 *     - `history.pushState`（history.c 有壳，8 个方法未实现）
 *     - `IntersectionObserver`（连绑定都没有）
 *
 * 【怎么接】
 *   `tools/netsurf_patch_js.py` 在 dukky 里加了一个**宿主钩子**（js.h 的
 *   `js_set_host_global_hook`），每个 JS 线程（每个 browsing context）在 polyfill 求值**之前**
 *   被调用一次。本文件就是那个钩子的实现：先把 C 侧原生函数挂到 global（= Window 对象），
 *   再把一段 JS 胶水 eval 进去，由胶水用这些原生函数拼出上面那些 Web API。
 *
 * 【为什么不是"改上游 .bnd"】
 *   改 .bnd 要重跑 nsgenbind + 重新生成 223 个文件，且会把我们自己的 API 混进上游接口表里，
 *   以后上游一升级就冲突。钩子方案的耦合面只有 dukky.c 的一行调用，且 `--revert` 能回到 pristine。
 *
 * 【已知限制（写死，别当没有）】
 *   1. XHR 是**异步**的（NetSurf fetch 本来就是异步），所以 `xhr.open(...,false)` 同步模式不支持，
 *      传 false 会打一行 `[JS] xhr sync unsupported` 然后仍按异步走。
 *   2. XHR 响应体上限 `XHR_BODY_MAX`（2 MiB），超了直接 onerror（不截断冒充成功）。
 *   3. localStorage 是**进程级单文件**，键按 origin 前缀隔离（由 JS 胶水加前缀）：
 *      `/var/lib/browser/ls.dat`，原子写（tmp → 独立读回校验 → rename）。
 *   4. 每个 JS 线程独立一份 JS 胶水（每个窗口一个 duk_context），C 侧的表是进程级。
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "duktape.h"                    /* -I third_party/netsurf/content/handlers/javascript/duktape */
#include "javascript/js.h"              /* js_set_host_global_hook 的声明 */
#include "content/fetch.h"               /* fetch_start / fetch_msg */
#include "utils/nsurl.h"
#include "utils/errors.h"
#include "nsutils/time.h"                /* nsu_getmonotonic_ms */

/* ------------------------------------------------------------------------- */
/* 小工具                                                                     */
/* ------------------------------------------------------------------------- */
static void jslog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void jslog(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (n > (int) sizeof(buf) - 2) {
        n = (int) sizeof(buf) - 2;
    }
    memmove(buf + 5, buf, (size_t) n);        /* 腾出前缀位置 */
    memcpy(buf, "[JS] ", 5);
    buf[n + 5] = '\n';
    /* ★ 必须走 write(1)，不能用 fprintf(stderr)：
     *   实测（v0.14.2 M2 第一次实机）——`[BROWSER] js bridge init rc=0` 出来了，
     *   但本文件里 fprintf(stderr,...) 打的 "bridge hook installed" **一个字都没有**。
     *   前端用 vimtu_log() 走的是 write(1, …)（user/browser/vimtu_main.c:121），那条路一直通。
     *   所以这里跟 vimtu_log 完全同一条路：一次 write 一行。 */
    (void) write(1, buf, (size_t) n + 6);
}

/* ------------------------------------------------------------------------- */
/* localStorage：/var/lib/browser/ls.dat（percent 转义的行式 KV）              */
/* ------------------------------------------------------------------------- */
#define LS_DIR          "/var/lib/browser"
#define LS_PATH         LS_DIR "/ls.dat"
#define LS_TMP          LS_DIR "/ls.dat.tmp"
#define LS_MAX_ENTRIES  64
#define LS_KEY_MAX      96
#define LS_VAL_MAX      1024
#define LS_DEC_MAX      (LS_KEY_MAX + LS_VAL_MAX + 8)

static struct ls_ent {
    char key[LS_KEY_MAX];
    char val[LS_VAL_MAX];
    int  used;
} g_ls[LS_MAX_ENTRIES];
static int g_ls_loaded;             /* 0 = 还没读过盘 */
static int g_ls_dirty;              /* 有未落盘的改动 */

static int ls_esc(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    const unsigned char *p = (const unsigned char *) in;

    while (*p != 0) {
        unsigned char c = *p++;
        int need = (c < 0x20 || c == '%' || c == 0x7f) ? 1 : 0;
        if (need) {
            if (o + 3 >= cap) {
                return -1;
            }
            out[o++] = '%';
            out[o++] = hex[(c >> 4) & 0xF];
            out[o++] = hex[c & 0xF];
        } else {
            if (o + 1 >= cap) {
                return -1;
            }
            out[o++] = (char) c;
        }
    }
    if (o >= cap) {
        return -1;
    }
    out[o] = 0;
    return (int) o;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int ls_unesc(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    while (*in != 0) {
        char c = *in++;
        if (c == '%') {
            int hi = hexval(in[0]);
            int lo = (hi < 0) ? -1 : hexval(in[1]);
            if (hi < 0 || lo < 0) {
                return -1;
            }
            c = (char) ((hi << 4) | lo);
            in += 2;
        }
        if (o + 1 >= cap) {
            return -1;
        }
        out[o++] = c;
    }
    out[o] = 0;
    return (int) o;
}

static struct ls_ent *ls_find(const char *key)
{
    int i;
    for (i = 0; i < LS_MAX_ENTRIES; i++) {
        if (g_ls[i].used && strcmp(g_ls[i].key, key) == 0) {
            return &g_ls[i];
        }
    }
    return NULL;
}

static struct ls_ent *ls_slot(const char *key)
{
    struct ls_ent *e = ls_find(key);
    int i;
    if (e != NULL) {
        return e;
    }
    for (i = 0; i < LS_MAX_ENTRIES; i++) {
        if (!g_ls[i].used) {
            memset(&g_ls[i], 0, sizeof(g_ls[i]));
            g_ls[i].used = 1;
            snprintf(g_ls[i].key, sizeof(g_ls[i].key), "%s", key);
            return &g_ls[i];
        }
    }
    return NULL;                    /* 满：不静默覆盖别人的键，直接失败 */
}

static void ls_load(void)
{
    FILE *f;
    char line[LS_DEC_MAX * 4];

    if (g_ls_loaded) {
        return;
    }
    g_ls_loaded = 1;
    f = fopen(LS_PATH, "r");
    if (f == NULL) {
        return;                     /* 首次使用：空库，不是错误 */
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char *tab = strchr(line, '\t');
        char *nl;
        char k[LS_KEY_MAX], v[LS_VAL_MAX];
        struct ls_ent *e;
        if (tab == NULL) {
            continue;
        }
        *tab = 0;
        nl = strchr(tab + 1, '\n');
        if (nl != NULL) {
            *nl = 0;
        }
        if (ls_unesc(line, k, sizeof(k)) < 0 || ls_unesc(tab + 1, v, sizeof(v)) < 0) {
            continue;               /* 坏行跳过，不整库报废 */
        }
        e = ls_slot(k);
        if (e != NULL) {
            snprintf(e->val, sizeof(e->val), "%s", v);
        }
    }
    fclose(f);
}

/* 原子落盘：写 tmp -> 独立读回校验长度 -> rename */
static int ls_save(void)
{
    FILE *f;
    int i;
    long want = 0, got;
    char k[LS_KEY_MAX * 3], v[LS_VAL_MAX * 3];

    if (!g_ls_dirty) {
        return 0;
    }
    mkdir(LS_DIR, 0755);            /* 已存在就忽略错误 */
    f = fopen(LS_TMP, "w");
    if (f == NULL) {
        jslog("localStorage save FAIL open tmp errno=%d", errno);
        return -1;
    }
    for (i = 0; i < LS_MAX_ENTRIES; i++) {
        if (!g_ls[i].used) {
            continue;
        }
        if (ls_esc(g_ls[i].key, k, sizeof(k)) < 0 || ls_esc(g_ls[i].val, v, sizeof(v)) < 0) {
            continue;
        }
        want += (long) (fprintf(f, "%s\t%s\n", k, v));
    }
    if (fflush(f) != 0 || fclose(f) != 0) {
        jslog("localStorage save FAIL flush");
        return -1;
    }
    /* 独立读回：不信写入端 */
    f = fopen(LS_TMP, "r");
    if (f == NULL) {
        jslog("localStorage save FAIL reopen");
        return -1;
    }
    fseek(f, 0, SEEK_END);
    got = ftell(f);
    fclose(f);
    if (got != want) {
        jslog("localStorage save FAIL readback got=%ld want=%ld", got, want);
        return -1;
    }
    if (rename(LS_TMP, LS_PATH) != 0) {
        jslog("localStorage save FAIL rename errno=%d", errno);
        return -1;
    }
    g_ls_dirty = 0;
    return 0;
}

static duk_ret_t nat_ls_get(duk_context *ctx)
{
    const char *key = duk_require_string(ctx, 0);
    struct ls_ent *e;
    ls_load();
    e = ls_find(key);
    if (e == NULL) {
        duk_push_null(ctx);
    } else {
        duk_push_string(ctx, e->val);
    }
    return 1;
}

static duk_ret_t nat_ls_set(duk_context *ctx)
{
    const char *key = duk_require_string(ctx, 0);
    const char *val = duk_require_string(ctx, 1);
    struct ls_ent *e;
    int rc;

    if (strlen(key) >= LS_KEY_MAX) {
        jslog("localStorage set FAIL key too long len=%u", (unsigned) strlen(key));
        duk_push_false(ctx);
        return 1;
    }
    if (strlen(val) >= LS_VAL_MAX) {
        jslog("localStorage set FAIL value too long len=%u cap=%d",
              (unsigned) strlen(val), LS_VAL_MAX);
        duk_push_false(ctx);
        return 1;
    }
    ls_load();
    e = ls_slot(key);
    if (e == NULL) {
        jslog("localStorage set FAIL quota entries=%d", LS_MAX_ENTRIES);
        duk_push_false(ctx);
        return 1;
    }
    snprintf(e->val, sizeof(e->val), "%s", val);
    g_ls_dirty = 1;
    rc = ls_save();
    duk_push_boolean(ctx, rc == 0);
    return 1;
}

static duk_ret_t nat_ls_del(duk_context *ctx)
{
    const char *key = duk_require_string(ctx, 0);
    struct ls_ent *e;
    ls_load();
    e = ls_find(key);
    if (e == NULL) {
        duk_push_false(ctx);
        return 1;
    }
    memset(e, 0, sizeof(*e));
    g_ls_dirty = 1;
    duk_push_boolean(ctx, ls_save() == 0);
    return 1;
}

static duk_ret_t nat_ls_keys(duk_context *ctx)
{
    char out[LS_MAX_ENTRIES * (LS_KEY_MAX + 4)];
    size_t o = 0;
    int i, first = 1;
    ls_load();
    out[0] = 0;
    o += (size_t) snprintf(out, sizeof(out), "[");
    for (i = 0; i < LS_MAX_ENTRIES; i++) {
        if (!g_ls[i].used) {
            continue;
        }
        o += (size_t) snprintf(out + o, sizeof(out) - o, "%s\"%s\"", first ? "" : ",", g_ls[i].key);
        first = 0;
        if (o >= sizeof(out) - 8) {
            break;
        }
    }
    snprintf(out + o, sizeof(out) - o, "]");
    duk_push_string(ctx, out);
    return 1;
}

static duk_ret_t nat_ls_clear(duk_context *ctx)
{
    (void) ctx;
    memset(g_ls, 0, sizeof(g_ls));
    g_ls_loaded = 1;
    g_ls_dirty = 1;
    duk_push_boolean(ctx, ls_save() == 0);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* console / 时钟                                                             */
/* ------------------------------------------------------------------------- */
static duk_ret_t nat_log(duk_context *ctx)
{
    const char *lvl = duk_require_string(ctx, 0);
    const char *msg = duk_safe_to_lstring(ctx, 1, NULL);
    char flat[200];
    size_t i, o = 0;

    for (i = 0; msg[i] != 0 && o + 1 < sizeof(flat); i++) {
        flat[o++] = (msg[i] == '\n' || msg[i] == '\r') ? ' ' : msg[i];
    }
    flat[o] = 0;
    jslog("console lvl=%s msg=%s", lvl, flat);
    return 0;
}

static duk_ret_t nat_now(duk_context *ctx)
{
    uint64_t now = 0;
    if (nsu_getmonotonic_ms(&now) != NSUERROR_OK) {
        now = 0;
    }
    duk_push_number(ctx, (duk_double_t) now);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* XHR：走 NetSurf 自己的 fetch（因此 https / cookie / 重定向都复用上游）      */
/* ------------------------------------------------------------------------- */
#define XHR_SLOTS     4
#define XHR_BODY_MAX  (2u * 1024u * 1024u)

struct xhr_slot {
    int      used;
    int      id;
    void    *ctx;                   /* duk_context*（不透明保存，避免头依赖） */
    struct fetch *f;
    int      status;
    char    *body;
    size_t   body_len;
    size_t   body_cap;
    char    *hdrs;
    size_t   hdrs_len;
    int      overflow;
    int      aborted;
};

static struct xhr_slot g_xhr[XHR_SLOTS];
static int g_xhr_next_id = 1;
/* XHR 的相对 URL 必须按文档 URL 解析（见 nat_xhr_start 里的 nsurl_join）。 */
static nsurl *g_xhr_base;
static char g_xhr_base_s[512];

static void xhr_release(struct xhr_slot *s)
{
    if (s->f != NULL) {
        fetch_abort(s->f);
    }
    free(s->body);
    free(s->hdrs);
    memset(s, 0, sizeof(*s));
}

static int append_bytes(char **buf, size_t *len, size_t *cap, const char *src, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t ncap = (*cap == 0) ? 4096 : *cap;
        char *nb;
        while (ncap < *len + n + 1) {
            ncap *= 2;
        }
        nb = realloc(*buf, ncap);
        if (nb == NULL) {
            return -1;
        }
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, src, n);
    *len += n;
    (*buf)[*len] = 0;
    return 0;
}

/* 把结果交给 JS：__vimtu_xhr_done(id, status, headers, body, err) */
static void xhr_deliver(struct xhr_slot *s, int err)
{
    duk_context *ctx = (duk_context *) s->ctx;

    if (ctx == NULL || s->aborted) {
        return;
    }
    duk_get_global_string(ctx, "__vimtu_xhr_done");
    if (!duk_is_function(ctx, -1)) {
        duk_pop(ctx);
        jslog("xhr done: __vimtu_xhr_done 不是函数（胶水没 eval 成功？）");
        return;
    }
    duk_push_int(ctx, s->id);
    duk_push_int(ctx, s->status);
    duk_push_string(ctx, s->hdrs != NULL ? s->hdrs : "");
    if (s->body != NULL) {
        duk_push_lstring(ctx, s->body, (duk_size_t) s->body_len);
    } else {
        duk_push_string(ctx, "");
    }
    duk_push_int(ctx, err);
    if (duk_pcall(ctx, 5) != 0) {
        jslog("xhr done: JS 回调抛异常 msg=%s", duk_safe_to_lstring(ctx, -1, NULL));
        duk_pop(ctx);
    }
}

static void xhr_cb(const fetch_msg *msg, void *p)
{
    struct xhr_slot *s = (struct xhr_slot *) p;

    switch (msg->type) {
    case FETCH_HEADER:
        /* 状态码**不走 fetch_msg**：自建 fetcher 用带外接口 fetch_set_http_code() 写进
         * struct fetch（user/browser/fetchers/vimtu.c:1342），而 FETCH_HEADER 里只有
         * `Key: Value` 头行（vimtu.c:861-894 从状态行之后才开始发）。所以上层要读状态码
         * 只能读 fetch_http_code()。此前这里只在 buf 里找 "HTTP/1.1 200"，命中不了，
         * 于是 status 恒为 0（实测 `xhr done id=2 status=0 bytes=7`，页面判据连坐变红）。 */
        if (s->status == 0 && s->f != NULL) {
            int code = (int) fetch_http_code(s->f);
            if (code > 0) {
                s->status = code;
            }
        }
        /* 兜底：万一换回的传输层真把状态行当 FETCH_HEADER 给（上游 curl 是那样），照旧解析 */
        if (s->status == 0 && msg->data.header_or_data.len >= 12 &&
            memcmp(msg->data.header_or_data.buf, "HTTP/", 5) == 0) {
            const uint8_t *b = msg->data.header_or_data.buf;
            size_t n = msg->data.header_or_data.len;
            size_t i;
            for (i = 0; i + 2 < n; i++) {
                if (b[i] == ' ' && b[i + 1] >= '0' && b[i + 1] <= '9') {
                    s->status = (b[i + 1] - '0') * 100 + (b[i + 2] - '0') * 10 + (b[i + 3] - '0');
                    break;
                }
            }
            if (s->status == 0) {
                s->status = 200;    /* 状态行拿不到就按 200（保守，但会打点） */
                jslog("xhr status line 解析失败 len=%u", (unsigned) n);
            }
        } else if (s->status != 0) {
            /* 头文本：一次给足 8 KiB，够正常站点用；超了就不再追加（不截断到中间冒充完整）。 */
            if (s->hdrs == NULL) {
                s->hdrs = calloc(1, 8192);
                s->hdrs_len = 0;
            }
            if (s->hdrs != NULL &&
                s->hdrs_len + msg->data.header_or_data.len + 2 < 8192) {
                memcpy(s->hdrs + s->hdrs_len, msg->data.header_or_data.buf,
                       msg->data.header_or_data.len);
                s->hdrs_len += msg->data.header_or_data.len;
                s->hdrs[s->hdrs_len++] = '\n';
                s->hdrs[s->hdrs_len] = 0;
            }
        }
        break;

    case FETCH_DATA:
        if (s->overflow) {
            break;
        }
        if (s->body_len + msg->data.header_or_data.len > XHR_BODY_MAX) {
            s->overflow = 1;
            jslog("xhr body overflow cap=%u", (unsigned) XHR_BODY_MAX);
            xhr_release(s);
            break;
        }
        if (append_bytes(&s->body, &s->body_len, &s->body_cap,
                         (const char *) msg->data.header_or_data.buf,
                         msg->data.header_or_data.len) != 0) {
            s->overflow = 1;
            xhr_release(s);
        }
        break;

    case FETCH_FINISHED:
        s->f = NULL;                /* 上游已自行释放，不要再 abort */
        xhr_deliver(s, s->overflow ? 2 : 0);
        xhr_release(s);
        break;

    case FETCH_ERROR:
    case FETCH_TIMEDOUT:
    case FETCH_SSL_ERR:
    case FETCH_CERT_ERR:
        jslog("xhr fetch err type=%d msg=%s", (int) msg->type,
              msg->data.error != NULL ? msg->data.error : "?");
        s->f = NULL;
        xhr_deliver(s, 1);
        xhr_release(s);
        break;

    case FETCH_REDIRECT:
        /* 302 在 XHR 里应当跟随，但这里只做一步：把 Location 交回去，让 JS 自己决定重发。
         * 明确登记：不自动跟随（M2 的边界）。 */
        s->f = NULL;
        if (append_bytes(&s->body, &s->body_len, &s->body_cap,
                         msg->data.redirect != NULL ? msg->data.redirect : "", 
                         msg->data.redirect != NULL ? strlen(msg->data.redirect) : 0) == 0) {
            s->status = 302;
        }
        xhr_deliver(s, 3);
        xhr_release(s);
        break;

    default:
        break;
    }
}

static duk_ret_t nat_xhr_start(duk_context *ctx)
{
    const char *method = duk_require_string(ctx, 0);
    const char *url = duk_require_string(ctx, 1);
    const char *body = duk_is_string(ctx, 2) ? duk_require_string(ctx, 2) : NULL;
    struct xhr_slot *s = NULL;
    nserror err;
    nsurl *nsu = NULL;
    int i;

    for (i = 0; i < XHR_SLOTS; i++) {
        if (!g_xhr[i].used) {
            s = &g_xhr[i];
            break;
        }
    }
    if (s == NULL) {
        jslog("xhr FAIL slots 用满 n=%d", XHR_SLOTS);
        duk_push_int(ctx, 0);
        return 1;
    }
    memset(s, 0, sizeof(*s));
    s->id = g_xhr_next_id++;
    s->ctx = (void *) ctx;
    s->used = 1;

    err = nsurl_create(url, &nsu);
    if (err != NSERROR_OK && g_xhr_base != NULL) {
        /* 相对 URL：真站点的 XHR 绝大多数是 `/api/x` 这种相对/协议相对路径，而
         * nsurl_create("/api/get") 直接返回 NSERROR_BAD_URL(25)（实测串口
         * `[JS] xhr FAIL nsurl url=/api/get err=25`）。按文档 URL 做一次 RFC 3986 合并。 */
        err = nsurl_join(g_xhr_base, url, &nsu);
        if (err == NSERROR_OK) {
            jslog("xhr join rel=%s base=%s abs=%s", url, g_xhr_base_s,
                  nsurl_access(nsu));
        }
    }
    if (err != NSERROR_OK) {
        jslog("xhr FAIL nsurl url=%s err=%d", url, (int) err);
        memset(s, 0, sizeof(*s));
        duk_push_int(ctx, 0);
        return 1;
    }

    jslog("xhr start id=%d method=%s url=%s body=%s", s->id, method, url,
          body != NULL ? body : "(none)");

    err = fetch_start(nsu, NULL, xhr_cb, s, false,
                      (body != NULL) ? body : NULL, NULL,
                      true, false, NULL, &s->f);
    nsurl_unref(nsu);
    if (err != NSERROR_OK) {
        jslog("xhr FAIL fetch_start err=%d", (int) err);
        memset(s, 0, sizeof(*s));
        duk_push_int(ctx, 0);
        return 1;
    }
    duk_push_int(ctx, s->id);
    return 1;
}

static duk_ret_t nat_xhr_abort(duk_context *ctx)
{
    int id = duk_require_int(ctx, 0);
    int i;
    for (i = 0; i < XHR_SLOTS; i++) {
        if (g_xhr[i].used && g_xhr[i].id == id) {
            g_xhr[i].aborted = 1;
            xhr_release(&g_xhr[i]);
            jslog("xhr abort id=%d", id);
            break;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* JS 胶水：用上面这些原生函数拼出 Web API                                     */
/* ------------------------------------------------------------------------- */
static const char VIMTU_JS_GLUE[] =
    "/* vimtu 宿主胶水（由 vimtu_js_bridge.c 注入，不是上游文件）\n"
    " *\n"
    " * ★ 一条硬教训：Window 上的 history / localStorage 是**原型上的访问器**（上游\n"
    " *   history.c / storage.c 生成物），直接 `window.history = {}` 会**静默失败**，\n"
    " *   随后 `window.history.pushState = fn` 就抛 TypeError，把整个 IIFE 炸掉 ——\n"
    " *   表现是\"桥装好了（rc=0）但 XHR/存储/console 全都没有\"。\n"
    " *   所以这里：① 用 Object.defineProperty 覆盖实例属性；② 每段独立 try/catch，\n"
    " *   一段失败不许拖死其它段；③ 每段的成败都打一行到串口（lvl=error/warn）。\n"
    " */\n"
    "(function () {\n"
    "  var g = this;\n"
    "  if (g.__vimtu_ready) { return; }\n"
    "  g.__vimtu_ready = 1;\n"
    "  var LOG = function (lvl, s) { try { __vimtu_log(lvl, s); } catch (e) {} };\n"
    "  /* ★ 段掩码（宿主 eval 前挂到 global 的 __VIMTU_GLUE_SEGS，来自 URL ?glue=a,b）。\n"
    "   *   没有该变量 = '*' = 全装（旧行为，C 侧没给掩码时仍然照旧）。\n"
    "   *   给了就用逗号白名单判断 —— 二分时只装一段，判据仍是 installed=<段> + 页面能加载。 */\n"
    "  var SEGS = '*';\n"
    "  try {\n"
    "    if (typeof __VIMTU_GLUE_SEGS === 'string' && __VIMTU_GLUE_SEGS.length) {\n"
    "      SEGS = __VIMTU_GLUE_SEGS.toLowerCase();\n"
    "    }\n"
    "  } catch (e0) { }\n"
    "  function on(name) { return SEGS === '*' || (',' + SEGS + ',').indexOf(',' + name + ',') >= 0; }\n"
    "\n"
    "  function def(name, val) {\n"
    "    try {\n"
    "      Object.defineProperty(g, name, { value: val, writable: true, configurable: true, enumerable: true });\n"
    "    } catch (e1) {\n"
    "      try { g[name] = val; } catch (e2) { LOG('error', 'glue def ' + name + ' 失败: ' + e1 + ' / ' + e2); }\n"
    "    }\n"
    "    var ok = false;\n"
    "    try { ok = (g[name] === val); } catch (e3) { ok = false; }\n"
    "    return ok;\n"
    "  }\n"
    "  function origin() {\n"
    "    try { var l = g.location; if (l && l.origin) { return String(l.origin); } } catch (e) {}\n"
    "    try { return String(g.location.protocol) + '//' + String(g.location.host); } catch (e) {}\n"
    "    return 'null';\n"
    "  }\n"
    "  var installed = [];\n"
    "\n"
    "  /* ---- 1) console ---- */\n"
    "  if (on('console')) try {\n"
    "    LOG('log', 'c01 enter');\n"
    "    var tcon = (typeof g.console);\n"
    "    LOG('log', 'c02 typeof console=' + tcon);\n"
    "    var con = g.console || {};\n"
    "    try {\n"
    "      var dcon = Object.getOwnPropertyDescriptor(g, 'console');\n"
    "      LOG('log', 'c03 desc=' + (dcon ? ('get:' + (typeof dcon.get) + ' set:' + (typeof dcon.set) +\n"
    "          ' value:' + (typeof dcon.value) + ' writable:' + dcon.writable +\n"
    "          ' configurable:' + dcon.configurable) : 'none'));\n"
    "    } catch (e3) { LOG('log', 'c03 desc threw ' + e3); }\n"
    "    function mk(lvl) {\n"
    "      return function () {\n"
    "        var s = '';\n"
    "        for (var i = 0; i < arguments.length; i++) {\n"
    "          if (i) { s += ' '; }\n"
    "          var a = arguments[i];\n"
    "          try { s += (typeof a === 'string') ? a : JSON.stringify(a); }\n"
    "          catch (e) { s += String(a); }\n"
    "        }\n"
    "        try { __vimtu_log(lvl, s); } catch (e) {}\n"
    "      };\n"
    "    }\n"
    "    LOG('log', 'c04 mk ok');\n"
    "    try { con.log = mk('log'); LOG('log', 'c05 con.log ok'); }\n"
    "    catch (e5) { LOG('log', 'c05 con.log threw ' + e5); }\n"
    "    try {\n"
    "      con.info = mk('info'); con.warn = mk('warn');\n"
    "      con.error = mk('error'); con.debug = mk('debug');\n"
    "      LOG('log', 'c06 rest assign ok');\n"
    "    } catch (e6) { LOG('log', 'c06 rest assign threw ' + e6); }\n"
    "    LOG('log', 'c07 before def');\n"
    "    var okc = def('console', con);\n"
    "    LOG('log', 'c08 def console ok=' + String(okc));\n"
    "    if (okc) { installed.push('console'); }\n"
    "  } catch (e) { LOG('error', 'glue console 失败: ' + e); }\n"
    "\n"
    "  /* ---- 2) requestAnimationFrame ---- */\n"
    "  if (on('raf')) try {\n"
    "    if (!g.requestAnimationFrame) {\n"
    "      def('requestAnimationFrame', function (fn) { return setTimeout(function () { fn(__vimtu_now()); }, 16); });\n"
    "      def('cancelAnimationFrame', function (t) { clearTimeout(t); });\n"
    "    }\n"
    "    installed.push('raf');\n"
    "  } catch (e) { LOG('error', 'glue raf 失败: ' + e); }\n"
    "\n"
    "  /* ---- 3) localStorage / sessionStorage ---- */\n"
    "  if (on('storage')) try {\n"
    "    function mkStore(prefixed, backend) {\n"
    "      var mem = {}, mkeys = [];\n"
    "      function realKey(k) { return prefixed ? (origin() + '|' + k) : ('session|' + k); }\n"
    "      var st = {\n"
    "        getItem: function (k) {\n"
    "          if (backend) { var v = __vimtu_ls_get(realKey(String(k))); return (v === null) ? null : String(v); }\n"
    "          k = String(k); return (k in mem) ? mem[k] : null;\n"
    "        },\n"
    "        setItem: function (k, v) {\n"
    "          k = String(k); v = String(v);\n"
    "          if (backend) {\n"
    "            if (!__vimtu_ls_set(realKey(k), v)) { throw new Error('QuotaExceededError'); }\n"
    "            return;\n"
    "          }\n"
    "          if (!(k in mem)) { mkeys.push(k); }\n"
    "          mem[k] = v;\n"
    "        },\n"
    "        removeItem: function (k) {\n"
    "          k = String(k);\n"
    "          if (backend) { __vimtu_ls_del(realKey(k)); return; }\n"
    "          delete mem[k];\n"
    "        },\n"
    "        clear: function () {\n"
    "          if (backend) { __vimtu_ls_clear(); return; }\n"
    "          mem = {}; mkeys = [];\n"
    "        },\n"
    "        key: function (i) {\n"
    "          if (backend) {\n"
    "            var ks = JSON.parse(__vimtu_ls_keys()), pfx = origin() + '|', out = [];\n"
    "            for (var j = 0; j < ks.length; j++) {\n"
    "              if (ks[j].indexOf(pfx) === 0) { out.push(ks[j].substring(pfx.length)); }\n"
    "            }\n"
    "            return (i < out.length) ? out[i] : null;\n"
    "          }\n"
    "          return (i < mkeys.length) ? mkeys[i] : null;\n"
    "        }\n"
    "      };\n"
    "      try {\n"
    "        Object.defineProperty(st, 'length', { get: function () {\n"
    "          var n = 0; while (st.key(n) !== null) { n++; } return n;\n"
    "        }, configurable: true });\n"
    "      } catch (e) {}\n"
    "      return st;\n"
    "    }\n"
    "    var LS = mkStore(true, true);\n"
    "    if (def('localStorage', LS)) { installed.push('localStorage'); }\n"
    "    var SS = mkStore(false, false);\n"
    "    def('sessionStorage', SS);\n"
    "  } catch (e) { LOG('error', 'glue storage 失败: ' + e); }\n"
    "\n"
    "  /* ---- 4) history.pushState / popstate ---- */\n"
    "  if (on('history')) try {\n"
    "    var hstack = [{ state: null, url: String(g.location.href), title: '' }], hpos = 0;\n"
    "    function firePop() {\n"
    "      var ev = { type: 'popstate', state: hstack[hpos].state };\n"
    "      try { if (typeof g.onpopstate === 'function') { g.onpopstate(ev); } } catch (e) {}\n"
    "      LOG('log', 'popstate depth=' + hpos);\n"
    "    }\n"
    "    var H = {\n"
    "      length: 1,\n"
    "      state: null,\n"
    "      pushState: function (state, title, url) {\n"
    "        hpos++; hstack.length = hpos;\n"
    "        hstack.push({ state: state, url: (url === undefined) ? String(g.location.href) : String(url), title: title || '' });\n"
    "        H.length = hstack.length;\n"
    "        if (url !== undefined && url !== null) {\n"
    "          var u = String(url);\n"
    "          try {\n"
    "            var at = u.indexOf('#');\n"
    "            g.location.hash = (at >= 0) ? u.substring(at) : u;\n"
    "          } catch (e) { LOG('warn', 'pushState 改 hash 失败: ' + e); }\n"
    "        }\n"
    "        LOG('log', 'pushState ' + String(url) + ' depth=' + hpos);\n"
    "      },\n"
    "      replaceState: function (state, title, url) {\n"
    "        hstack[hpos] = { state: state, url: (url === undefined) ? hstack[hpos].url : String(url), title: title || '' };\n"
    "      },\n"
    "      back: function () { if (hpos > 0) { hpos--; firePop(); } },\n"
    "      forward: function () { if (hpos + 1 < hstack.length) { hpos++; firePop(); } },\n"
    "      go: function (n) { var t = hpos + (n | 0); if (t >= 0 && t < hstack.length) { hpos = t; firePop(); } }\n"
    "    };\n"
    "    if (def('history', H)) { installed.push('history'); }\n"
    "    try { g.addEventListener('hashchange', function () { firePop(); }, false); } catch (e) {}\n"
    "  } catch (e) { LOG('error', 'glue history 失败: ' + e); }\n"
    "\n"
    "  /* ---- 5) IntersectionObserver（最小实现：立即认为可见 -> 打开懒加载） ---- */\n"
    "  if (on('io')) try {\n"
    "    if (!g.IntersectionObserver) {\n"
    "      def('IntersectionObserver', function (cb) {\n"
    "        this.observe = function (el) {\n"
    "          try { cb([{ target: el, isIntersecting: true, intersectionRatio: 1 }], this); }\n"
    "          catch (e) { LOG('error', 'IO cb 抛异常: ' + e); }\n"
    "        };\n"
    "        this.unobserve = function () {};\n"
    "        this.disconnect = function () {};\n"
    "        this.takeRecords = function () { return []; };\n"
    "      });\n"
    "      installed.push('IO');\n"
    "    }\n"
    "  } catch (e) { LOG('error', 'glue IO 失败: ' + e); }\n"
    "\n"
    "  /* ---- 6) XMLHttpRequest ---- */\n"
    "  var XHR = null, REG = {};\n"
    "  if (on('xhr')) try {\n"
    "    g.__vimtu_xhr_done = function (id, status, headers, body, err) {\n"
    "      var x = REG[id];\n"
    "      if (!x) { return; }\n"
    "      delete REG[id];\n"
    "      x._status = status | 0;\n"
    "      x._headers = headers || '';\n"
    "      x._body = (body === undefined || body === null) ? '' : String(body);\n"
    "      x._err = err | 0;\n"
    "      x.readyState = 4;\n"
    "      x.status = (x._err === 0) ? x._status : 0;\n"
    "      x.statusText = (x._err === 0) ? 'OK' : 'ERR';\n"
    "      x.responseText = x._body;\n"
    "      x.response = x._body;\n"
    "      try { if (x.onreadystatechange) { x.onreadystatechange(); } } catch (e) { LOG('error', 'xhr rsc 抛异常: ' + e); }\n"
    "      try {\n"
    "        if (x._err === 0) { if (x.onload) { x.onload(); } }\n"
    "        else { if (x.onerror) { x.onerror(); } }\n"
    "      } catch (e) { LOG('error', 'xhr cb 抛异常: ' + e); }\n"
    "      LOG('log', 'xhr done id=' + id + ' status=' + x.status + ' bytes=' + x._body.length + ' err=' + x._err);\n"
    "    };\n"
    "    XHR = function () {\n"
    "      this.readyState = 0; this.status = 0; this.statusText = '';\n"
    "      this.responseText = ''; this.response = ''; this.responseType = '';\n"
    "      this.onreadystatechange = null; this.onload = null; this.onerror = null;\n"
    "      this._m = 'GET'; this._u = ''; this._h = {}; this._id = 0; this._async = true;\n"
    "    };\n"
    "    XHR.prototype.open = function (m, u, async) {\n"
    "      this._m = String(m || 'GET').toUpperCase();\n"
    "      this._u = String(u);\n"
    "      this._async = (async === undefined) ? true : !!async;\n"
    "      if (!this._async) { LOG('warn', 'xhr sync unsupported url=' + this._u); }\n"
    "      this.readyState = 1;\n"
    "      try { if (this.onreadystatechange) { this.onreadystatechange(); } } catch (e) {}\n"
    "    };\n"
    "    XHR.prototype.setRequestHeader = function (k, v) { this._h[String(k)] = String(v); };\n"
    "    XHR.prototype.getResponseHeader = function (k) {\n"
    "      var lines = String(this._headers || '').split('\\n'), kl = String(k).toLowerCase();\n"
    "      for (var i = 0; i < lines.length; i++) {\n"
    "        var c = lines[i].indexOf(':');\n"
    "        if (c > 0 && lines[i].substring(0, c).toLowerCase() === kl) {\n"
    "          return lines[i].substring(c + 1).replace(/^ +/, '');\n"
    "        }\n"
    "      }\n"
    "      return null;\n"
    "    };\n"
    "    XHR.prototype.getAllResponseHeaders = function () { return String(this._headers || ''); };\n"
    "    XHR.prototype.send = function (body) {\n"
    "      var id;\n"
    "      try { id = __vimtu_xhr_start(this._m, this._u, (body === undefined || body === null) ? null : String(body)); }\n"
    "      catch (e) { LOG('error', 'xhr start 抛异常: ' + e); id = 0; }\n"
    "      this._id = id;\n"
    "      this.readyState = 2;\n"
    "      if (id === 0) {\n"
    "        this.readyState = 4; this.status = 0;\n"
    "        try { if (this.onerror) { this.onerror(); } } catch (e) {}\n"
    "        return;\n"
    "      }\n"
    "      REG[id] = this;\n"
    "    };\n"
    "    XHR.prototype.abort = function () { try { __vimtu_xhr_abort(this._id); } catch (e) {} };\n"
    "    if (def('XMLHttpRequest', XHR)) { installed.push('XHR'); }\n"
    "  } catch (e) { LOG('error', 'glue XHR 失败: ' + e); }\n"
    "\n"
    "  /* ---- 7) fetch()：XHR 之上的薄封装 ---- */\n"
    "  if (on('fetch')) try {\n"
    "    if (XHR) {\n"
    "      def('fetch', function (url, opts) {\n"
    "        opts = opts || {};\n"
    "        var exec = function (resolve, reject) {\n"
    "          var x = new XHR();\n"
    "          x.open(opts.method || 'GET', url, true);\n"
    "          if (opts.headers) {\n"
    "            for (var k in opts.headers) {\n"
    "              if (opts.headers.hasOwnProperty(k)) { x.setRequestHeader(k, opts.headers[k]); }\n"
    "            }\n"
    "          }\n"
    "          x.onload = function () {\n"
    "            var hdrs = {};\n"
    "            String(x.getAllResponseHeaders() || '').split('\\n').forEach(function (ln) {\n"
    "              var c = ln.indexOf(':');\n"
    "              if (c > 0) { hdrs[ln.substring(0, c).trim()] = ln.substring(c + 1).trim(); }\n"
    "            });\n"
    "            var res = {\n"
    "              ok: (x.status >= 200 && x.status < 300), status: x.status, statusText: x.statusText,\n"
    "              headers: { get: function (k) { var v = hdrs[k]; return (v === undefined) ? null : v; } },\n"
    "              text: function () { return { then: function (f) { return f && f(x.responseText); } }; },\n"
    "              json: function () {\n"
    "                var s = x.responseText;\n"
    "                return { then: function (f) { return f && f(JSON.parse(s)); } };\n"
    "              },\n"
    "              _body: x.responseText\n"
    "            };\n"
    "            LOG('log', 'fetch ok ' + url + ' status=' + x.status);\n"
    "            if (resolve) { resolve(res); }\n"
    "            if (opts.onload) { opts.onload(res); }\n"
    "          };\n"
    "          x.onerror = function () {\n"
    "            LOG('warn', 'fetch fail ' + url);\n"
    "            if (reject) { reject(new Error('fetch failed: ' + url)); }\n"
    "            if (opts.onerror) { opts.onerror(); }\n"
    "          };\n"
    "          x.send(opts.body || null);\n"
    "        };\n"
    "        if (typeof g.Promise === 'function') { return new g.Promise(exec); }\n"
    "        var thenable = {};\n"
    "        thenable.then = function (f) { exec(function (r) { f(r); }, function () {}); return thenable; };\n"
    "        thenable['catch'] = function () { return thenable; };\n"
    "        return thenable;\n"
    "      });\n"
    "      installed.push('fetch');\n"
    "    }\n"
    "  } catch (e) { LOG('error', 'glue fetch 失败: ' + e); }\n"
    "\n"
    "  /* ---- 8) 全局错误落串口 ---- */\n"
    "  try {\n"
    "    g.addEventListener('error', function (ev) {\n"
    "      LOG('error', 'window error ' + (ev && ev.message ? ev.message : '?') +\n"
    "          ' @line=' + (ev && ev.lineno !== undefined ? ev.lineno : '?'));\n"
    "    }, false);\n"
    "  } catch (e) {}\n"
    "\n"
    "  /* ---- 99) probe：机制微探针（只为定位\"段内到底哪一步冻住\"，不进正式清单） ----\n"
    "   * 为什么会需要它：?glue=console 与 ?glue=raf 都冻住，而 ?glue=nosuch（一段不装）\n"
    "   * 能跑到末尾并打出 glue ready —— 说明冻在段内，且两段唯一的公共动作是 def()\n"
    "   * 里的 Object.defineProperty(global, …)。这里把候选动作逐个打点，最后一行就是凶手。\n"
    "   */\n"
    "  if (on('probe')) try {\n"
    "    LOG('log', 'probe 01 enter');\n"
    "    LOG('log', 'probe 02 typeof defineProperty=' + (typeof Object.defineProperty));\n"
    "    var po = {};\n"
    "    Object.defineProperty(po, 'a', { value: 1, writable: true, configurable: true, enumerable: true });\n"
    "    LOG('log', 'probe 03 defineProperty(plain obj) ok a=' + String(po.a));\n"
    "    LOG('log', 'probe 04 typeof raf=' + (typeof g.requestAnimationFrame) +\n"
    "        ' typeof console=' + (typeof g.console));\n"
    "    Object.defineProperty(g, '__vt_dp', { value: 1, writable: true, configurable: true, enumerable: true });\n"
    "    LOG('log', 'probe 05 defineProperty(global) ok v=' + String(g.__vt_dp));\n"
    "    g.__vt_plain = 5;\n"
    "    LOG('log', 'probe 06 plain set(global) ok v=' + String(g.__vt_plain));\n"
    "    LOG('log', 'probe 07 def() start');\n"
    "    def('__vt_def', 7);\n"
    "    LOG('log', 'probe 08 def() done v=' + String(g.__vt_def));\n"
    "    installed.push('probe');\n"
    "  } catch (e) { LOG('error', 'glue probe 失败: ' + e); }\n"
    "\n"
    "  /* ---- 10) selector：querySelector / querySelectorAll（上游是 nsgenbind 空桩） ----\n"
    "   * 为什么是空桩：WebIDL 的 ParentNode 声明了这两个方法（dom.idl:71-87），但\n"
    "   *   duktape/ 下没有对应的 .bnd method 块，nsgenbind 就生成 `return 0;`\n"
    "   *   （duk-libdom-interface.c:363-396 的 \"can do? No can do.\"）。\n"
    "   * 本段**不动 nsgenbind/.bnd**，在 JS 里补成简单选择器：.class / #id / tag / *\n"
    "   *   加逗号分组。匹配靠 firstChild/nextSibling 手遍历，不依赖 NodeList 代理。\n"
    "   * 时机：本钩子在 js_newthread 里跑，那时还没有 document —— 所以把 window 上的\n"
    "   *   document 访问器包一层，**第一次取 document 时**再把两个方法装到该文档上。\n"
    "   * 覆盖：只装 Document（页面脚本最常用）；Element.prototype 不在本条判据内。\n"
    "   */\n"
    "  if (on('selector')) try {\n"
    "    LOG('log', 'sel 01 enter typeof document=' + (typeof g.document));\n"
    "    function sel_norm(s) { return String(s == null ? '' : s).replace(/^\\s+|\\s+$/g, ''); }\n"
    "    function sel_has_class(cls, want) {\n"
    "      if (!cls) { return false; }\n"
    "      var parts = String(cls).split(/\\s+/), i;\n"
    "      for (i = 0; i < parts.length; i++) { if (parts[i] === want) { return true; } }\n"
    "      return false;\n"
    "    }\n"
    "    function sel_match(el, sel) {\n"
    "      var groups = String(sel).split(','), gi;\n"
    "      var tag = '', id = '', cls = '';\n"
    "      try { tag = String(el.tagName == null ? '' : el.tagName).toLowerCase(); } catch (e) {}\n"
    "      try { id = String(el.id == null ? '' : el.id); } catch (e2) {}\n"
    "      try { cls = String(el.className == null ? '' : el.className); } catch (e3) {}\n"
    "      for (gi = 0; gi < groups.length; gi++) {\n"
    "        var q = sel_norm(groups[gi]);\n"
    "        if (!q) { continue; }\n"
    "        var c0 = q.charAt(0);\n"
    "        if (q === '*') { return true; }\n"
    "        if (c0 === '#') { if (id && id === q.substring(1)) { return true; } }\n"
    "        else if (c0 === '.') { if (sel_has_class(cls, q.substring(1))) { return true; } }\n"
    "        else if (tag && tag === q.toLowerCase()) { return true; }\n"
    "      }\n"
    "      return false;\n"
    "    }\n"
    "    function sel_walk(node, out) {\n"
    "      var n = null;\n"
    "      try { n = node.firstChild; } catch (e) { return; }\n"
    "      while (n) {\n"
    "        try { if (n.nodeType === 1) { out.push(n); sel_walk(n, out); } } catch (e2) {}\n"
    "        try { n = n.nextSibling; } catch (e3) { break; }\n"
    "      }\n"
    "    }\n"
    "    function sel_all(doc, sel) {\n"
    "      var all = [], hit = [], i, root = doc;\n"
    "      try { root = doc.documentElement || doc; } catch (e) {}\n"
    "      try { if (root && root.nodeType === 1 && sel_match(root, sel)) { hit.push(root); } }\n"
    "      catch (e2) {}\n"
    "      sel_walk(root, all);\n"
    "      for (i = 0; i < all.length; i++) {\n"
    "        if (sel_match(all[i], sel)) { hit.push(all[i]); }\n"
    "      }\n"
    "      return hit;\n"
    "    }\n"
    "    function sel_patch(doc) {\n"
    "      if (!doc) { return doc; }\n"
    "      var done = 0;\n"
    "      try { done = doc.__vimtu_sel || 0; } catch (e0) { done = 0; }\n"
    "      if (done) { return doc; }\n"
    "      var fnAll = function (sel) { return sel_all(doc, sel); };\n"
    "      var fnOne = function (sel) {\n"
    "        var a = sel_all(doc, sel);\n"
    "        return a.length ? a[0] : null;\n"
    "      };\n"
    "      var targets = [doc];\n"
    "      try { var pr = Object.getPrototypeOf(doc); if (pr && pr !== doc) { targets.push(pr); } }\n"
    "      catch (e4) {}\n"
    "      var k, okn = 0;\n"
    "      for (k = 0; k < targets.length; k++) {\n"
    "        try {\n"
    "          Object.defineProperty(targets[k], 'querySelectorAll',\n"
    "              { value: fnAll, writable: true, configurable: true, enumerable: false });\n"
    "          Object.defineProperty(targets[k], 'querySelector',\n"
    "              { value: fnOne, writable: true, configurable: true, enumerable: false });\n"
    "          okn++;\n"
    "        } catch (e5) { LOG('warn', 'sel def target#' + k + ' 失败: ' + e5); }\n"
    "      }\n"
    "      try { doc.__vimtu_sel = okn; } catch (e6) {}\n"
    "      LOG('info', 'glue selector installed targets=' + okn +\n"
    "          ' qsa=' + (typeof doc.querySelectorAll));\n"
    "      return doc;\n"
    "    }\n"
    "    /* 把 window 上的 document 包一层：拿到实例的同时把方法装上去。\n"
    "     * 访问器既可能在 window 自身，也可能在它的原型上 —— 两处都试。 */\n"
    "    var wdesc = null, wthis = null;\n"
    "    try { wdesc = Object.getOwnPropertyDescriptor(g, 'document'); } catch (e7) {}\n"
    "    if (wdesc && typeof wdesc.get === 'function') { wthis = g; }\n"
    "    if (!wdesc) {\n"
    "      try { var wp = Object.getPrototypeOf(g);\n"
    "            if (wp) { wdesc = Object.getOwnPropertyDescriptor(wp, 'document'); wthis = g; }\n"
    "      } catch (e8) {}\n"
    "    }\n"
    "    if (wdesc && typeof wdesc.get === 'function') {\n"
    "      var origGet = wdesc.get;\n"
    "      try {\n"
    "        Object.defineProperty(g, 'document', {\n"
    "          get: function () { return sel_patch(origGet.call(g)); },\n"
    "          configurable: true, enumerable: false\n"
    "        });\n"
    "        LOG('log', 'sel 02 document getter wrapped');\n"
    "        installed.push('selector');\n"
    "      } catch (e9) { LOG('error', 'sel 02 wrap document 失败: ' + e9); }\n"
    "    } else {\n"
    "      LOG('warn', 'sel 02 没有 document 访问器（typeof=' + (typeof g.document) + '）' +\n"
    "          ' —— 本段未安装');\n"
    "    }\n"
    "  } catch (e) { LOG('error', 'glue selector 失败: ' + e); }\n"
    "\n"
    "  LOG('info', 'glue ready origin=' + origin() + ' installed=' + installed.join(','));\n"
    "}).call(this);\n";

/* ------------------------------------------------------------------------- */
/* 钩子入口                                                                   */
/* ------------------------------------------------------------------------- */
/* ---- 段掩码（运行期）：首页 URL 的 ?glue=<csv> --------------------------------
 * 为什么要它：上一轮"打开胶水 → 挂死 → 关掉 → 改一处重编 14 min"的二分要 6 次构建。
 * 段掩码搬到运行期以后，一次构建就能把 console/xhr/storage/raf/io/history 逐段试完；
 * 判据一点没松：每轮仍然是"glue ready installed=<段> 且 load stage=window 仍出现"。
 * 不带 glue= 参数 = 空串 = 一段都不装（浏览器保持可用）。
 */
static char g_glue_segs[96];

static void vimtu_glue_segs_from_url(const char *url)
{
    const char *p;
    size_t n = 0;

    g_glue_segs[0] = '\0';
    if (url == NULL) {
        return;
    }
    p = strstr(url, "glue=");
    if (p == NULL) {
        return;
    }
    p += 5;                                   /* strlen("glue=") */
    while (p[n] != '\0' && p[n] != '&' && p[n] != '#' &&
           n + 1 < sizeof(g_glue_segs)) {
        char c = p[n];
        if (c >= 'A' && c <= 'Z') {
            c = (char) (c - 'A' + 'a');       /* 掩码不分大小写 */
        }
        g_glue_segs[n] = c;
        n++;
    }
    g_glue_segs[n] = '\0';
}

static void vimtu_js_install(void *duk_ctx)
{
    duk_context *ctx = (duk_context *) duk_ctx;

    if (ctx == NULL) {
        return;
    }
    duk_push_c_function(ctx, nat_ls_get, 1);
    duk_put_global_string(ctx, "__vimtu_ls_get");
    duk_push_c_function(ctx, nat_ls_set, 2);
    duk_put_global_string(ctx, "__vimtu_ls_set");
    duk_push_c_function(ctx, nat_ls_del, 1);
    duk_put_global_string(ctx, "__vimtu_ls_del");
    duk_push_c_function(ctx, nat_ls_keys, 0);
    duk_put_global_string(ctx, "__vimtu_ls_keys");
    duk_push_c_function(ctx, nat_ls_clear, 0);
    duk_put_global_string(ctx, "__vimtu_ls_clear");
    duk_push_c_function(ctx, nat_log, 2);
    duk_put_global_string(ctx, "__vimtu_log");
    duk_push_c_function(ctx, nat_now, 0);
    duk_put_global_string(ctx, "__vimtu_now");
    duk_push_c_function(ctx, nat_xhr_start, 3);
    duk_put_global_string(ctx, "__vimtu_xhr_start");
    duk_push_c_function(ctx, nat_xhr_abort, 1);
    duk_put_global_string(ctx, "__vimtu_xhr_abort");

    /* ★★ v0.14.2 M2 实机现场（保留原文，别丢）：原生函数（localStorage/XHR/console 的 C 侧）
     *   都已就位，但**注入的 JS 胶水会让 browser_window_create() 挂死**（串口停在
     *   `load stage=url`，之后 `load stage=window` 永不出现，页面一次都取不到）。
     *   glue v1（10.5 KB）能过但 history 是原型访问器、赋值静默失败 → 整个 IIFE 抛
     *   TypeError 全灭；改成 Object.defineProperty + 分段 try/catch（glue v2）后直接挂死。
     *
     * ★ v0.14.2 第二轮：段掩码搬到**运行期**（首页 URL 的 `?glue=<csv>`），不再"改一处重编
     *   14 min 一次"。语义：
     *     ?glue=console          → 只装 console
     *     ?glue=console,xhr      → 装两段（顺序无关，名字见胶水的 on()）
     *     不带 glue= 参数        → 一段都不装（等价上一轮的"可用但没有 JS API"）
     *   判据不变：`[JS] glue ready … installed=<段>` 且 `load stage=window` 仍出现。
     *   一段一段真装，不虚；二分收敛之后把"不带参数"改成全装（见 handover §5）。
     */
#ifndef VIMTU_JS_GLUE_ENABLE
#define VIMTU_JS_GLUE_ENABLE 1
#endif

    if (VIMTU_JS_GLUE_ENABLE && g_glue_segs[0] != '\0') {
        /* 段掩码以 global 变量交给胶水：胶水的 on(name) 按逗号白名单判断 */
        duk_push_string(ctx, g_glue_segs);
        duk_put_global_string(ctx, "__VIMTU_GLUE_SEGS");
        jslog("glue segs=%s", g_glue_segs);
        if (duk_peval_lstring(ctx, VIMTU_JS_GLUE, sizeof(VIMTU_JS_GLUE) - 1) != 0) {
            /* 胶水 eval 失败 = XHR/存储/console 全都没有：必须吼出来，不能静默 */
            jslog("glue eval FAIL msg=%s", duk_safe_to_lstring(ctx, -1, NULL));
        }
        duk_pop(ctx);
    } else if (VIMTU_JS_GLUE_ENABLE) {
        jslog("glue DISABLED（URL 无 glue= 段掩码，原生函数已挂，JS API 未注入）");
    } else {
        jslog("glue DISABLED（VIMTU_JS_GLUE_ENABLE=0，原生函数已挂，JS API 未注入）");
    }
}

nserror vimtu_js_bridge_init(const char *home_url)
{
    /* 段掩码必须先解析：register 之后任何页面加载都会调钩子，那时才决定装哪些段。
     * home_url = 前端解析出来的首页（/etc/browser.home 或 argv[1]），掩码写在它的 query 里。 */
    vimtu_glue_segs_from_url(home_url);
    /* 记下文档 URL 当 XHR 相对路径的 base。失败不拦启动：只是相对 URL 的 XHR 仍然红，
     * 而且会打 `xhr FAIL nsurl … err=25`，不会被静默当成成功。 */
    if (home_url != NULL && home_url[0] != '\0') {
        nsurl *b = NULL;
        if (nsurl_create(home_url, &b) == NSERROR_OK) {
            if (g_xhr_base != NULL) {
                nsurl_unref(g_xhr_base);
            }
            g_xhr_base = b;
            snprintf(g_xhr_base_s, sizeof(g_xhr_base_s), "%s", home_url);
        }
    }
    js_set_host_global_hook(vimtu_js_install);
    /* 顺手把两条日志通道都探一次：fd1（vimtu_log 的路）与 fd2（dup2(1,2) 之后的 stderr 路）。
     * 上一轮实测 fd2 那条打不出来，这条探针把"到底哪条通"变成可观测事实。 */
    {
        static const char p1[] = "[JS] probe fd1 ok\n";
        static const char p2[] = "[JS] probe fd2 ok\n";
        (void) write(1, p1, sizeof(p1) - 1);
        (void) write(2, p2, sizeof(p2) - 1);
    }
    jslog("bridge hook installed");
    return NSERROR_OK;
}
