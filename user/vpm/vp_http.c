/* vp_http.c —— ring3 HTTP/1.1 客户端（只做 GET）
 *
 * 为什么自己写：VimtuOS 用户态只有 vp_os.h 那几个 socket 原语（vp_tcp_connect / vp_net_send /
 * vp_net_recv / vp_net_close），没有 libcurl、也没有 TLS 运行时。索引与包都是纯字节流，
 * 只要处理好三种 body 长度协商（Content-Length / chunked / 读到 EOF）就能吃 Python
 * SimpleHTTPRequestHandler 的响应（它给 Content-Length + Connection: close）。
 *
 * 几个刻意的取舍：
 *  - 大缓冲一律 vp_map：用户栈只有 16 KiB，响应头 2 KiB + recv 块 2 KiB 放栈上会和调用方叠加。
 *  - 头是**边收边解析**的：一次 recv 里可能既有响应头又有 body 开头，所以 header 从同一个
 *    带缓冲的读取器里逐字节取，剩下的字节天然就是 body 的前缀，不丢也不重读。
 *  - 3xx 不跟随：把状态码如实报出去（vp_index_update 会把它当成"该源失败"继续下一个源），
 *    绝不偷偷换成别的 URL —— 那会让"哪个源配错了"这件事彻底消失。
 *  - 没有 Content-Length 也没有 chunked：读到对端关闭（EOF）为止，全程受 cap 保护。
 */

#include "vpm.h"

#define VP_HTTP_HOST_MAX  64
#define VP_HTTP_PATH_MAX  256
#define VP_HTTP_REQ_MAX   (VP_HTTP_PATH_MAX + VP_HTTP_HOST_MAX + 160)
#define VP_HTTP_HDR_MAX   2048
#define VP_HTTP_CHUNK_MAX 2048
#define VP_HTTP_IDLE_MAX  20       /* 连续 20 次无进展就放弃 */
#define VP_HTTP_TIMEOUT_S 10       /* 或 10 秒无进展 */

#define VP_HTTP_REQ_OFF   VP_HTTP_HDR_MAX
#define VP_HTTP_CHK_OFF   (VP_HTTP_REQ_OFF + VP_HTTP_REQ_MAX)
#define VP_HTTP_SCRATCH   (VP_HTTP_CHK_OFF + VP_HTTP_CHUNK_MAX)

static unsigned char* s_scratch;   /* vp_map：响应头累加区 + 请求行区 + recv 块 */

struct VpUrl {
    char host[VP_HTTP_HOST_MAX];
    int  port;
    char path[VP_HTTP_PATH_MAX];
};

/* 带缓冲的响应读取器：idle 计数 + 最后一次有进展的时刻就是全部超时策略 */
struct VpRd {
    int  fd;
    unsigned char* buf;
    int  cap;
    int  len;
    int  pos;
    int  idle;
    long long t_prog;
    long long body;      /* 已交付的 body 字节数（超时/截断报错里要带这个数） */
};

/* ------------------------------------------------------------------ 小工具 */

static int scratch(void)
{
    if (!s_scratch) s_scratch = (unsigned char*)vp_map(VP_HTTP_SCRATCH);
    return s_scratch ? VP_OK : VP_E_NOMEM;
}

/* 点分十进制（IPv4 字面量）：直连，不走 DNS。域名才调 vp_dns。 */
static int is_dotted_ip(const char* s)
{
    int digits = 0, dots = 0, i;
    for (i = 0; s[i]; i++) {
        if (s[i] == '.') { dots++; continue; }
        if (s[i] < '0' || s[i] > '9') return 0;
        digits++;
    }
    return digits > 0 && dots == 3;
}

/* header 名大小写不敏感比较（HTTP 头就是大小写不敏感的） */
static int key_ci(const char* k, int klen, const char* want)
{
    int i;
    for (i = 0; i < klen; i++) {
        int a = (unsigned char)k[i], b = (unsigned char)want[i];
        if (!b) return 0;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
    }
    return want[klen] == 0;
}

static int url_split(const char* url, struct VpUrl* u, char* err, int errcap)
{
    const char* p;
    const char* slash;
    const char* colon = 0;
    const char* q;
    int hl, pl;

    if (!url || !*url) {
        vp_fmt(err, errcap, "empty url");
        return VP_E_USAGE;
    }
    if (vp_starts(url, "https://")) {
        vp_fmt(err, errcap, "https not supported（工程三）");
        return VP_E_UNSUP;
    }
    if (!vp_starts(url, "http://")) {
        vp_fmt(err, errcap, "scheme not supported %s", url);
        return VP_E_UNSUP;
    }
    p = url + 7;
    slash = p;
    while (*slash && *slash != '/') slash++;
    for (q = p; q < slash; q++) {
        if (*q == ':') { colon = q; break; }
    }
    hl = (int)((colon ? colon : slash) - p);
    if (hl <= 0) {
        vp_fmt(err, errcap, "url has empty host %s", url);
        return VP_E_USAGE;
    }
    if (hl >= (int)sizeof u->host) {
        vp_fmt(err, errcap, "url host too long (%d >= %d)", hl, (int)sizeof u->host);
        return VP_E_USAGE;
    }
    for (q = p, hl = 0; *q && q < (colon ? colon : slash); q++) u->host[hl++] = *q;
    u->host[hl] = 0;

    u->port = 80;
    if (colon) {
        int d = 0, n = 0;
        for (q = colon + 1; q < slash; q++) {
            if (*q < '0' || *q > '9') {
                vp_fmt(err, errcap, "bad port in %s", url);
                return VP_E_USAGE;
            }
            d = d * 10 + (*q - '0');
            n++;
            if (d > 65535) {
                vp_fmt(err, errcap, "bad port in %s", url);
                return VP_E_USAGE;
            }
        }
        if (n == 0) {
            vp_fmt(err, errcap, "bad port in %s", url);
            return VP_E_USAGE;
        }
        u->port = d > 0 ? d : 80;
    }

    if (!*slash) {
        u->path[0] = '/';
        u->path[1] = 0;
        return VP_OK;
    }
    pl = vp_strlen(slash);
    if (pl >= (int)sizeof u->path) {
        vp_fmt(err, errcap, "url path too long (%d >= %d)", pl, (int)sizeof u->path);
        return VP_E_USAGE;
    }
    vp_strcpy_cap(u->path, (int)sizeof u->path, slash);
    return VP_OK;
}

/* 建请求。★ v0.14.0：多了 extra/nextra（条件请求头，比如 If-None-Match），
 * 每一条自己带完整 "Name: value"（不带 CRLF），这里负责补 CRLF；
 * 旧调用（extra==0/nextra==0）建出来的字节与改动前**逐字节相同**。 */
static int build_req(char* req, int cap, const struct VpUrl* u,
                     const char* const* extra, int nextra)
{
    int k = vp_fmt(req, cap,
                   "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: vpm/1.0 (VimtuOS)\r\n"
                   "Connection: close\r\nAccept: */*\r\n", u->path, u->host);
    int L;
    if (k <= 0 || k >= cap) return -1;
    L = vp_strlen(req);
    for (int i = 0; extra && i < nextra; i++) {
        const char* h = extra[i];
        int hl, o = L;
        if (!h || !h[0]) continue;
        hl = vp_strlen(h);
        if (o + hl + 2 >= cap) return -1;            /* 头放不下：如实失败，不截断 */
        for (int j = 0; j < hl; j++) req[o++] = h[j];
        req[o++] = '\r';
        req[o++] = '\n';
        req[o] = 0;
        L = o;
    }
    if (L + 2 >= cap) return -1;
    req[L++] = '\r';
    req[L++] = '\n';
    req[L] = 0;
    /* 头必须完整：末 4 字节是 CRLFCRLF（vp_fmt 的截断行为不写进契约，所以自己验一遍） */
    if (L < 4 || req[L - 1] != '\n' || req[L - 2] != '\r' || req[L - 3] != '\n' || req[L - 4] != '\r') {
        return -1;
    }
    return L;
}

/* 建 dst_path 的**父目录**（下载前必须先有目录，否则 open 必失败） */
static int mkdir_parents(const char* path)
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
            (void)m;
        }
        buf[i] = '/';
    }
    return 0;
}

/* ------------------------------------------------------------------ 读取器 */

/* 1 = 有数据；0 = 对端关闭；<0 = 失败/超时 */
static int rd_fill(struct VpRd* r, char* err, int errcap)
{
    for (;;) {
        long got = vp_net_recv(r->fd, r->buf, r->cap);
        if (got > 0) {
            r->len = (int)got;
            r->pos = 0;
            r->idle = 0;
            r->t_prog = vp_now();
            return 1;
        }
        r->idle++;
        if (r->idle >= VP_HTTP_IDLE_MAX) {
            /* 本项目的 recv 是阻塞的：连续 20 次没有任何进展 = 对端没了或链路断了 */
            if (got == 0) return 0;      /* 全是 0 -> 真的 EOF（对端 close） */
            vp_fmt(err, errcap, "recv timeout after %lld bytes", r->body);
            return VP_E_IO;
        }
        if (r->idle > 0 && vp_now() - r->t_prog >= VP_HTTP_TIMEOUT_S) {
            vp_fmt(err, errcap, "recv timeout after %lld bytes", r->body);
            return VP_E_IO;
        }
    }
}

/* 读一行（\n 或 \r\n 结尾，返回去掉行尾的文本） */
static int rd_line(struct VpRd* r, char* dst, int cap, char* err, int errcap)
{
    int n = 0;
    for (;;) {
        int g;
        if (r->pos >= r->len) {
            int rc = rd_fill(r, err, errcap);
            if (rc == 0) {
                vp_fmt(err, errcap, "closed in middle of line after %lld bytes", r->body);
                return VP_E_IO;
            }
            if (rc < 0) return rc;
        }
        g = r->buf[r->pos++];
        if (g == '\n') {
            if (n > 0 && dst[n - 1] == '\r') n--;
            dst[n] = 0;
            return VP_OK;
        }
        if (n >= cap - 1) {
            vp_fmt(err, errcap, "line too long (>%d bytes)", cap);
            return VP_E_FORMAT;
        }
        dst[n++] = (char)g;
    }
}

/* 把 n 字节交付到 sink；n < 0 = 一直搬到 EOF（既没 Content-Length 也没 chunked 的收尾） */
static int rd_copy(struct VpRd* r, long long n, int ofd, unsigned char* out, int cap,
                   char* err, int errcap)
{
    long long left = n;
    for (;;) {
        int avail, take, i;
        if (r->pos >= r->len) {
            int rc = rd_fill(r, err, errcap);
            if (rc == 0) {
                if (left > 0) {
                    vp_fmt(err, errcap, "closed after %lld bytes (want %lld)", r->body, n);
                    return VP_E_IO;
                }
                return VP_OK;      /* 没声明长度时：EOF 就是 body 的终点 */
            }
            if (rc < 0) return rc;
        }
        avail = r->len - r->pos;
        take = avail;
        if (left >= 0 && (long long)take > left) take = (int)left;
        if (ofd >= 0) {
            int done = 0;
            while (done < take) {
                long w = vp_write(ofd, r->buf + r->pos + done, take - done);
                if (w <= 0) {
                    vp_fmt(err, errcap, "write fail after %lld bytes", r->body);
                    return VP_E_IO;
                }
                done += (int)w;
            }
        } else {
            if ((long long)cap < r->body + take) {
                /* 已知总长就报总长（"该不该加大 cap"一眼可判）；不知道就报这一块够到哪儿 */
                long long need = (left >= 0) ? (r->body + left) : (r->body + take);
                vp_fmt(err, errcap, "need>cap need=%lld cap=%d", need, cap);
                return VP_E_SIZE;
            }
            for (i = 0; i < take; i++) out[r->body + i] = r->buf[r->pos + i];
        }
        r->pos += take;
        r->body += take;
        if (left >= 0) {
            left -= take;
            if (left == 0) return VP_OK;
        }
    }
}

static long long hex_val(const char* s)
{
    long long v = 0;
    int got = 0;
    while (*s) {
        char c = *s;
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else break;
        v = v * 16 + d;
        if (v > 0x7fffffffLL) return -1;   /* 荒谬的 chunk 大小 = 坏响应 */
        got = 1;
        s++;
    }
    return got ? v : -1;
}

/* chunked 解码：<hex>[;ext]CRLF <data>CRLF ... 0CRLF [trailer CRLF]* CRLF */
static int rd_chunked(struct VpRd* r, int ofd, unsigned char* out, int cap,
                      char* err, int errcap)
{
    char line[48];
    for (;;) {
        long long sz;
        int rc = rd_line(r, line, (int)sizeof line, err, errcap);
        if (rc != VP_OK) return rc;
        sz = hex_val(line);
        if (sz < 0) {
            vp_fmt(err, errcap, "bad chunk size '%s'", line);
            return VP_E_FORMAT;
        }
        if (sz == 0) {
            /* 末尾 trailer：一直读到空行（没有 trailer 时这就是那一个空行） */
            for (;;) {
                rc = rd_line(r, line, (int)sizeof line, err, errcap);
                if (rc != VP_OK) return rc;
                if (!line[0]) return VP_OK;
            }
        }
        rc = rd_copy(r, sz, ofd, out, cap, err, errcap);
        if (rc != VP_OK) return rc;
        rc = rd_line(r, line, (int)sizeof line, err, errcap);   /* 数据块后的 CRLF */
        if (rc != VP_OK) return rc;
        if (line[0]) {
            vp_fmt(err, errcap, "bad chunk terminator '%s'", line);
            return VP_E_FORMAT;
        }
    }
}

/* ------------------------------------------------------------------ 响应头 */

/* 解析响应头。★ v0.14.0：多一个 rsp（可为 0）—— 把 status / etag / lastmod / content_length /
 * chunked 回传出去（条件请求与 304 判定要用）。旧调用传 0 时行为与改动前完全一致。 */
static int hdr_parse(char* h, int len, int* code_out, long long* cl_out,
                     int* chunked_out, struct VpHttpResp* rsp, char* err, int errcap)
{
    int pos = 0, first = 1;
    *code_out = 0;
    *cl_out = -1;
    *chunked_out = 0;
    while (pos < len) {
        char* ls = h + pos;
        char* nl = ls;
        char* colon;
        int kl, L;
        while (*nl && *nl != '\n') nl++;
        if (*nl) { *nl = 0; pos = (int)(nl - h) + 1; }
        else pos = len;
        L = vp_strlen(ls);
        if (L > 0 && ls[L - 1] == '\r') ls[L - 1] = 0;
        if (first) {
            char* sp = ls;
            first = 0;
            while (*sp && *sp != ' ') sp++;
            if (*sp != ' ') {
                vp_fmt(err, errcap, "bad status line '%s'", ls);
                return VP_E_FORMAT;
            }
            sp++;
            if (sp[0] < '0' || sp[0] > '9' || sp[1] < '0' || sp[1] > '9' || sp[2] < '0' || sp[2] > '9') {
                vp_fmt(err, errcap, "bad status line '%s'", ls);
                return VP_E_FORMAT;
            }
            *code_out = (sp[0] - '0') * 100 + (sp[1] - '0') * 10 + (sp[2] - '0');
            continue;
        }
        if (!*ls) continue;
        colon = ls;
        while (*colon && *colon != ':') colon++;
        if (!*colon) continue;      /* 不是 header 行：放过（不静默丢 body，见下面 body 处理） */
        kl = (int)(colon - ls);
        *colon = 0;
        {
            char* v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (key_ci(ls, kl, "content-length")) {
                long long n = 0;
                int got = 0;
                while (*v >= '0' && *v <= '9') { n = n * 10 + (*v - '0'); v++; got = 1; }
                if (!got) {
                    vp_fmt(err, errcap, "bad Content-Length '%s'", ls);
                    return VP_E_FORMAT;
                }
                *cl_out = n;
            } else if (key_ci(ls, kl, "transfer-encoding")) {
                if (vp_icontains(v, "chunked")) *chunked_out = 1;
            } else if (rsp && key_ci(ls, kl, "etag")) {
                vp_strcpy_cap(rsp->etag, (int)sizeof rsp->etag, v);
            } else if (rsp && key_ci(ls, kl, "last-modified")) {
                vp_strcpy_cap(rsp->lastmod, (int)sizeof rsp->lastmod, v);
            }
        }
    }
    if (*code_out == 0) {
        vp_fmt(err, errcap, "no HTTP status line in response");
        return VP_E_FORMAT;
    }
    return VP_OK;
}

/* ------------------------------------------------------------------ 主流程 */

/* ★ v0.14.0：多三个入口参数（extra/nextra 条件请求头、rsp 状态回传），
 * 旧的两个公开函数在文件末尾用 0/0/0 调它 —— 它们的**行为与签名一个字都没改**。 */
static int http_do(const char* url, unsigned char* out, int cap, int* out_len,
                   const char* dst_path, long long* out_bytes,
                   const char* const* extra, int nextra, struct VpHttpResp* rsp,
                   char* err, int errcap)
{
    struct VpUrl u;
    struct VpRd r;
    char e_local[96];
    char ip[64];
    char ce[96];
    char* req;
    char* hb;
    unsigned char* chk;
    int fd = -1, ofd = -1, rc, hl, hdr_done, code, chunked;
    long long cl, t0, ms, sent;

    if (!err || errcap <= 0) { err = e_local; errcap = (int)sizeof e_local; }
    err[0] = 0;
    if (out_len) *out_len = 0;
    if (out_bytes) *out_bytes = 0;

    rc = scratch();
    if (rc != VP_OK) {
        vp_fmt(err, errcap, "nomem (map %d bytes)", (int)VP_HTTP_SCRATCH);
        vp_log(VP_TAG, "http fail url=%s reason=nomem", url);
        return rc;
    }
    hb = (char*)s_scratch;
    req = (char*)s_scratch + VP_HTTP_REQ_OFF;
    chk = s_scratch + VP_HTTP_CHK_OFF;

    rc = url_split(url, &u, err, errcap);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "http fail url=%s reason=%s", url, err);
        return rc;
    }
    if (is_dotted_ip(u.host)) {
        vp_strcpy_cap(ip, (int)sizeof ip, u.host);
    } else {
        int dr;
        ce[0] = 0;
        dr = vp_dns(u.host, ip, (int)sizeof ip, ce, (int)sizeof ce);
        if (dr != 0 || !ip[0]) {
            /* DNS 失败必须如实报，不能拿"空地址"去 connect 再报一个莫名的错 */
            vp_fmt(err, errcap, "dns fail host=%s", u.host);
            vp_log(VP_TAG, "http fail url=%s reason=%s", url, err);
            return VP_E_IO;
        }
    }

    t0 = vp_now();
    ce[0] = 0;
    ce[0] = 0;
    fd = vp_tcp_connect(ip, u.port, ce, (int)sizeof ce);
    if (fd < 0) {
        vp_fmt(err, errcap, "connect fail host=%s port=%d %s", u.host, u.port, ce[0] ? ce : "");
        vp_log(VP_TAG, "http fail url=%s reason=%s", url, err);
        return VP_E_IO;
    }
    rc = build_req(req, VP_HTTP_REQ_MAX, &u, extra, nextra);
    if (rc < 0) {
        vp_fmt(err, errcap, "request head too long (%d)", (int)VP_HTTP_REQ_MAX);
        rc = VP_E_SIZE;
        goto done;
    }
    {
        long total = (long)rc;
        sent = 0;
        while (sent < total) {
            long w = vp_net_send(fd, req + sent, total - sent);
            if (w <= 0) {
                vp_fmt(err, errcap, "send fail after %lld bytes", sent);
                rc = VP_E_IO;
                goto done;
            }
            sent += w;
        }
    }

    /* 边收边解析响应头：header 取完，recv 块里剩下的就是 body 的前缀 */
    r.fd = fd;
    r.buf = chk;
    r.cap = VP_HTTP_CHUNK_MAX;
    r.len = 0;
    r.pos = 0;
    r.idle = 0;
    r.t_prog = vp_now();
    r.body = 0;
    hl = 0;
    hdr_done = 0;
    while (!hdr_done) {
        int c;
        if (r.pos >= r.len) {
            int fr = rd_fill(&r, err, errcap);
            if (fr == 0) {
                vp_fmt(err, errcap, "closed before response header");
                rc = VP_E_IO;
                goto done;
            }
            if (fr < 0) { rc = fr; goto done; }
        }
        c = r.buf[r.pos++];
        if (hl >= VP_HTTP_HDR_MAX - 1) {
            vp_fmt(err, errcap, "response header too long (>%d)", (int)VP_HTTP_HDR_MAX);
            rc = VP_E_FORMAT;
            goto done;
        }
        hb[hl++] = (char)c;
        if (hl >= 4 && hb[hl - 1] == '\n' && hb[hl - 2] == '\r' &&
            hb[hl - 3] == '\n' && hb[hl - 4] == '\r') hdr_done = 1;
        else if (hl >= 2 && hb[hl - 1] == '\n' && hb[hl - 2] == '\n') hdr_done = 1;
    }
    hb[hl] = 0;

    code = 0;
    cl = -1;
    chunked = 0;
    rc = hdr_parse(hb, hl, &code, &cl, &chunked, rsp, err, errcap);
    if (rc != VP_OK) goto done;
    if (rsp) {
        rsp->status = code;
        rsp->content_length = cl;
        rsp->chunked = chunked;
    }
    /* ★ 304 Not Modified：**成功**，不是错误，也不许当 200 解析空 body。
     * 只有"要状态码"的调用方（rsp != 0）能拿到它；旧调用（rsp == 0）走的还是老路
     * -> 落到下面的非 2xx 分支 = VP_E_FORMAT，**旧行为逐字不变**。
     * 不读 body、不建/不写 dst_path（调用方自己决定 lists 一个字节都不动）。 */
    if (code == 304 && rsp) {
        if (ofd >= 0) { (void)vp_close(ofd); ofd = -1; }
        if (fd >= 0) { (void)vp_net_close(fd); fd = -1; }
        if (out_len) *out_len = 0;
        if (out_bytes) *out_bytes = 0;
        vp_log(VP_TAG, "http notmod url=%s code=304 etag=%s", url, rsp->etag[0] ? rsp->etag : "-");
        return VP_HTTP_NOTMOD;
    }
    if (code == 404) {
        vp_fmt(err, errcap, "http 404 %s", url);
        rc = VP_E_UNKNOWN;
        goto done;
    }
    if (code < 200 || code >= 300) {
        /* 3xx 一律不跟随：跟着跳会让"配错源"变成"静默用了别的源" */
        vp_fmt(err, errcap, "http %d %s", code, url);
        rc = VP_E_FORMAT;
        goto done;
    }

    if (dst_path) {
        if (mkdir_parents(dst_path) < 0) {
            vp_fmt(err, errcap, "dst path too long %s", dst_path);
            rc = VP_E_PATH;
            goto done;
        }
        ofd = vp_open(dst_path, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
        if (ofd < 0) {
            vp_fmt(err, errcap, "open fail %s (%d)", dst_path, ofd);
            rc = VP_E_IO;
            goto done;
        }
    }

    if (chunked)            rc = rd_chunked(&r, ofd, out, cap, err, errcap);
    else if (cl >= 0)       rc = rd_copy(&r, cl, ofd, out, cap, err, errcap);
    else                    rc = rd_copy(&r, -1, ofd, out, cap, err, errcap);
    if (rc != VP_OK) goto done;

    if (ofd >= 0) { vp_close(ofd); ofd = -1; }
    if (fd >= 0) { vp_net_close(fd); fd = -1; }
    ms = (vp_now() - t0) * 1000;
    if (ms < 0) ms = 0;
    vp_log(VP_TAG, "http get url=%s code=%d bytes=%lld ms=%lld", url, code, r.body, ms);
    if (out_len) *out_len = (int)r.body;
    if (out_bytes) *out_bytes = r.body;
    return VP_OK;

done:
    if (ofd >= 0) {
        vp_close(ofd);
        ofd = -1;
        if (dst_path) vp_unlink(dst_path);   /* 半截文件比没有文件更坏 */
    }
    if (fd >= 0) { vp_net_close(fd); fd = -1; }
    if (!err[0]) vp_fmt(err, errcap, "http fail %s", url);
    vp_log(VP_TAG, "http fail url=%s reason=%s", url, err);
    return rc != VP_OK ? rc : VP_E_IO;
}

int vp_http_get(const char* url, unsigned char* out, int cap, int* out_len,
                char* err, int errcap)
{
    if (!out || cap <= 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "bad out buffer");
        return VP_E_USAGE;
    }
    return http_do(url, out, cap, out_len, 0, 0, 0, 0, 0, err, errcap);
}

int vp_http_get_file(const char* url, const char* dst_path, long long* out_bytes,
                     char* err, int errcap)
{
    if (!dst_path || !*dst_path) {
        if (err && errcap > 0) vp_fmt(err, errcap, "empty dst path");
        return VP_E_USAGE;
    }
    return http_do(url, 0, 0, 0, dst_path, out_bytes, 0, 0, 0, err, errcap);
}

/* ★ v0.14.0：要状态码 / 条件请求头的两个入口（304 = VP_HTTP_NOTMOD，是**成功**）。
 * 语义与旧函数一致（404 -> VP_E_UNKNOWN，其它非 2xx -> VP_E_FORMAT），只是多了 extra 头与 rsp。 */
int vp_http_get_hdr(const char* url, const char* const* extra, int nextra,
                    unsigned char* out, int cap, int* out_len,
                    struct VpHttpResp* rsp, char* err, int errcap)
{
    if (rsp) {
        rsp->status = 0;
        rsp->etag[0] = 0;
        rsp->lastmod[0] = 0;
        rsp->content_length = -1;
        rsp->chunked = 0;
    }
    if (!out || cap <= 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "bad out buffer");
        return VP_E_USAGE;
    }
    return http_do(url, out, cap, out_len, 0, 0, extra, nextra, rsp, err, errcap);
}

int vp_http_get_file_hdr(const char* url, const char* const* extra, int nextra,
                         const char* dst_path, long long* out_bytes,
                         struct VpHttpResp* rsp, char* err, int errcap)
{
    if (rsp) {
        rsp->status = 0;
        rsp->etag[0] = 0;
        rsp->lastmod[0] = 0;
        rsp->content_length = -1;
        rsp->chunked = 0;
    }
    if (!dst_path || !*dst_path) {
        if (err && errcap > 0) vp_fmt(err, errcap, "empty dst path");
        return VP_E_USAGE;
    }
    return http_do(url, 0, 0, 0, dst_path, out_bytes, extra, nextra, rsp, err, errcap);
}
