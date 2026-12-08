/* user/browser/fetchers/vimtu.c - ★ v0.12.6：NetSurf 的 http/https fetcher，用**我们自己的** socket + mbedTLS
 *
 * 这份文件替换上游的 content/fetchers/curl.c（libcurl 我们不要、也移植不动）：
 *   上游 curl.c  = libcurl 多句柄 + select + 回调；
 *   本文件       = 内核 socket(41/42/44/45) + poll(7) + mbedTLS SSL 上下文 + NetSurf 的 fetch 回调协议。
 *
 * 关键设计（每一条都是被现场逼出来的）：
 *   ① **绝不阻塞事件循环**：内核的 recv 在没数据时会 sleep 最多 3000 ms（sock64.cpp 的默认限）。
 *      所以本 fetcher 每次先用 poll(fd, 4ms) 探可读/可写（★ 超时不能是 0，见 fd_readable 注释），
 *      再 recv/send —— 探不到就 return，
 *      等 NetSurf 下一次 fetch_poll（约 10 ms 后）再来。BIO 回调同样遵守这一点。
 *   ② mbedTLS 非阻塞：BIO 回 WANT_READ/WANT_WRITE，握手里靠上层重试，而不是在 BIO 里睡死。
 *   ③ 只有在 establish 阶段（DNS + connect）会短暂阻塞：那一步内核侧是 SYN/ACK 等待，
 *      偶尔几十毫秒，可以接受（GUI 会掉 1~2 帧）。
 *   ④ 证书校验**必须**开：CA 读 /etc/ssl/certs/ca.pem（v0.12.4 已随系统卷交付，118 份根证书）。
 *      校验失败 → FETCH_ERROR，绝不静默降级（v0.12.4 的负向对照已经证明错证书必须失败）。
 *   ⑤ 有界时间：每个 fetch 90 秒硬超时 → FETCH_TIMEDOUT（NetSurf 会显示自己的错误页）。
 *
 * 回调协议（NetSurf 的约定，不许自创）：
 *   fetch_set_http_code() → FETCH_HEADER（状态行之外的头逐行发）→ FETCH_DATA（正文可分块）
 *   → FETCH_FINISHED；或 FETCH_REDIRECT / FETCH_ERROR / FETCH_TIMEDOUT。
 *   ★ 每次回调之后都要重新检查 ctx->aborted —— 回调可能让上层把这个 fetch 释放掉。
 *
 * 交付：本文件被 tools/netsurf_core_build_win.sh 编进 libnetsurfcore.a（fetchers 组），
 *       fetch.c 里由 tools/netsurf_patch_fetch.py 幂等插入 fetch_vimtu_register() 调用。
 */

#include <stdbool.h>
#include <stdarg.h>   /* va_list/va_start：send_header_line 用 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
/* zlib：响应解压必须自己干（llcache 没有 inflate 钩子），依赖早已就位：
 *   tools/netsurf_core_build_win.sh 的 INC_FLAGS 里有 -Ithird_party/zlib，
 *   libzlib.a 也已在 browser_build_win.sh 的 LIBS 里，utils/hashtable.c 已在用。
 *   所以这一行**零构建改动**。 */
#include <zlib.h>

#include <libwapcaplet/libwapcaplet.h>

#include "utils/nsurl.h"
#include "utils/log.h"
#include "utils/corestrings.h"
#include "utils/ring.h"
#include "utils/utils.h"

#include "content/fetch.h"
#include "content/fetchers.h"

/* mbedTLS */
#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/error.h"

#ifndef MBEDTLS_ERR_NET_RECV_FAILED
#define MBEDTLS_ERR_NET_RECV_FAILED   -0x004C
#endif
#ifndef MBEDTLS_ERR_NET_SEND_FAILED
#define MBEDTLS_ERR_NET_SEND_FAILED   -0x004E
#endif

// ★ v0.12.16f：4 KiB -> 32 KiB。原来应用每次只读 4096，窗口就只能在 0~4096 之间来回摆，
//   这正是"窗口贴边"的应用侧成因：内核缓冲再大，窗口也打不开。读块放大后窗口一次能开 32 KiB。
#define VIMTU_RX_CHUNK     32768
#define VIMTU_HDR_MAX      (64 * 1024)
#define VIMTU_STALL_MS     90000
#define VIMTU_CA_PATH      "/etc/ssl/certs/ca.pem"

/* inflate / de-chunk 的输出块：够大（不至于一字节一次回调），
 * 又小到不会让每个 ctx 变胖 */
#define VIMTU_PLAIN_CHUNK  16384
/* POST 请求体上限（含读进来的文件内容）：防止一个畸形表单把内存吃光 */
#define VIMTU_POST_MAX     (8u * 1024u * 1024u)
/* 状态机 */
enum vimtu_state {
    VIMTU_IDLE = 0,
    VIMTU_TLS_HANDSHAKE,
    VIMTU_SEND_REQ,
    VIMTU_RECV_HDR,
    VIMTU_RECV_BODY,
    VIMTU_DONE,
    VIMTU_FAILED
};

/* Content-Encoding：我们自己解压，不指望 llcache 有钩子 */
enum vimtu_enc {
    VIMTU_ENC_NONE = 0,
    VIMTU_ENC_GZIP,
    VIMTU_ENC_DEFLATE
};

/* chunked 去框架的状态机 */
enum vimtu_ck {
    VIMTU_CK_SIZE = 0,       /* 读 "<hex>[;ext]\r\n" */
    VIMTU_CK_DATA,           /* 读 len 字节载荷 */
    VIMTU_CK_CRLF,           /* 吃掉载荷尾部的 CRLF */
    VIMTU_CK_TRAILER         /* trailer 行，直到空行 */
};

struct fetch_vimtu_context {
    struct fetch *parent_fetch;
    nsurl *url;

    /* 目标 */
    bool https;
    int port;
    char *host;          /* ★ v0.12.16：**裸主机名**（getaddrinfo / SNI / 日志都用它） */
    char *hosthdr;       /* ★ v0.12.16：`Host:` 头用（非默认端口带 :port）—— 不能和 host 混用 */
    char *reqpath;       /* 请求行里的路径（含 query） */

    int fd;

    enum vimtu_state state;

    /* 请求 */
    char *req;
    size_t req_len, req_off;

    /* 响应头累积区 */
    char *hdr;
    size_t hdr_len;

    /* 正文 */
    size_t content_len;      /* (size_t)-1 = 未知 */
    size_t body_got;         /* 已交给**上层**的字节数（解框+解压之后） */
    bool hdr_sent;           /* 头已解析并发给上层 */
    bool finish_sent;
    unsigned body_logs;      /* v0.12.15 诊断：正文进度打点计数 */

    /* POST 数据：fetch_vimtu_setup 里自己深拷贝一份，绝不持有上游指针
     * （上游 form.c 在 fetch 结束就把它销毁） */
    char *post_urlenc;
    struct fetch_multipart_data *post_multi;

    /* 传输解码：先 de-chunk，再 inflate（服务端是"先压缩、后分块"） */
    int enc;                 /* enum vimtu_enc */
    bool gz_live;            /* inflateInit2 成功、inflateEnd 还没做 */
    bool gz_done;            /* 已经见过 Z_STREAM_END */
    bool gz_retried;         /* 裸 deflate 重试过（只给一次机会） */
    size_t raw_got;          /* 解码**前**收到的正文字节数（打点用） */
    z_stream zs;             /* 只有 gz_live 为真时有效 */

    /* chunked 去框架 */
    bool chunked;
    int ck_state;            /* enum vimtu_ck */
    size_t chunk_left;       /* 当前数据块还剩多少载荷字节 */
    size_t ck_digits;        /* 正在累积的块长（hex） */
    size_t ck_bytes;         /* 累计拆出来的载荷字节数 */
    unsigned ck_chunks;      /* 已完成的数据块数 */
    bool ck_ext;             /* 正在跳过 ";ext" */
    bool ck_trail_has;       /* trailer 当前行里已经有内容 */
    bool ck_done;            /* 见过收尾 0 块 + 空行 */

    /* TLS */
    mbedtls_ssl_context *ssl;
    mbedtls_ssl_config *conf;
    mbedtls_ctr_drbg_context *drbg;
    mbedtls_entropy_context *entropy;
    mbedtls_x509_crt *cacert;
    bool tls_inited;

    /* 收包原始缓冲（TLS 走 mbedtls_ssl_read 直接进上层，不用它） */
    uint8_t rx[VIMTU_RX_CHUNK];
    /* de-chunk 的产物缓冲：满 16 KiB 就 flush，因此不必和 rx 一样大
     * （一次读块最大 64 KiB —— 头缓冲里带下来的正文就有这么多 —— 靠 dec_put
     *  的分片循环兜住，不会溢出）。 */
    uint8_t dec[VIMTU_PLAIN_CHUNK];
    size_t dec_len;
    /* inflate 的输出缓冲 */
    uint8_t plain[VIMTU_PLAIN_CHUNK];

    uint64_t deadline_ms;

    bool aborted;
    bool locked;

    struct fetch_vimtu_context *r_next, *r_prev;
};

static struct fetch_vimtu_context *ring = NULL;
static bool vimtu_ca_loaded = false;
static mbedtls_x509_crt *vimtu_ca = NULL;      /* 进程内共享一份 CA（200 KB，不能每个 fetch 一份） */

/* ------------------------------------------------------------------ */
/* 小工具                                                             */
/* ------------------------------------------------------------------ */

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return (uint64_t)time(NULL) * 1000u;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

/* ★ v0.12.6 关键修复：就绪探测必须带**非零超时**。
 *   本内核的网卡是轮询式的（没有收包中断），kernel/syscall64.cpp 的 lx64_poll_core64() 只在
 *   "要等待"的分支里才调 net64_poll64() 去收包：
 *       if (ready) return ready;
 *       if (timeout_ms == 0) return 0;        // timeout=0 -> 立刻返回，**一个包都不收**
 *       ... if (has_sock) net64_poll64();     // timeout>0 -> 等的时候顺便收包
 *   原来这里写 poll(&p, 1, 0)，于是 sock64 的 rxlen 永远是 0、BIO 永远回 WANT_READ、
 *   mbedtls_ssl_handshake() 既不成功也不报错 —— 现场症状就是"卡在 WANT_READ"。
 *   4 ms 足够让内核收一轮包，又不会拖住 10 ms 一帧的 fetch_poll。 */
#define VIMTU_POLL_WAIT_MS 4

static bool fd_readable(int fd)
{
    struct pollfd p;
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    return poll(&p, 1, VIMTU_POLL_WAIT_MS) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}

static bool fd_writable(int fd)
{
    struct pollfd p;
    p.fd = fd;
    p.events = POLLOUT;
    p.revents = 0;
    /* 可写是状态量（不受"要不要收包"影响），但同样给 1 ms，避免空转时把 CPU 打满 */
    return poll(&p, 1, 1) > 0 && (p.revents & (POLLOUT | POLLHUP | POLLERR)) != 0;
}

/* ★ 直连 fd 1 的判据：NetSurf 的 NSLOG 受 log_filter/缓冲影响，串口上不一定看得到；
 *   验收只认"串口里真的有这一行"。 */
static void vimtu_say(const char *fmt, ...)
{
    char buf[320];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        ssize_t w = write(1, buf, (size_t)((n > (int)sizeof(buf) - 2) ? (int)sizeof(buf) - 2 : n));
        (void)w;
    }
}

static void send_cb(const fetch_msg *msg, struct fetch_vimtu_context *c)
{
    c->locked = true;
    fetch_send_callback(msg, c->parent_fetch);
    c->locked = false;
}

static void send_error(struct fetch_vimtu_context *c, const char *err)
{
    fetch_msg msg;
    msg.type = FETCH_ERROR;
    msg.data.error = err;
    send_cb(&msg, c);
    vimtu_say("[VIMTU] err %s host=%s\n", err, c->host ? c->host : "(null)");
    c->state = VIMTU_FAILED;
}

static void send_header_line(struct fetch_vimtu_context *c, const char *fmt, ...)
{
    char line[512];
    fetch_msg msg;
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n <= 0 || n >= (int)sizeof(line)) {
        return;
    }
    msg.type = FETCH_HEADER;
    msg.data.header_or_data.buf = (const uint8_t *)line;
    msg.data.header_or_data.len = (size_t)n;
    send_cb(&msg, c);
}

/* ------------------------------------------------------------------ */
/* mbedTLS BIO（非阻塞：先探再读写）                                   */
/* ------------------------------------------------------------------ */

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    struct fetch_vimtu_context *c = ctx;
    size_t off = 0;

    while (off < len) {
        if (!fd_writable(c->fd)) {
            if (off == 0) {
                return MBEDTLS_ERR_SSL_WANT_WRITE;
            }
            break;
        }
        ssize_t n = send(c->fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (off == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
                break;
            }
            return MBEDTLS_ERR_NET_SEND_FAILED;
        }
        if (n == 0) return MBEDTLS_ERR_NET_SEND_FAILED;
        off += (size_t)n;
    }
    return (int)off;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    struct fetch_vimtu_context *c = ctx;

    if (!fd_readable(c->fd)) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    for (;;) {
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
            return MBEDTLS_ERR_NET_RECV_FAILED;
        }
        return (int)n;
    }
}

/* ------------------------------------------------------------------ */
/* URL 解析（不用 nsurl 的组件枚举，直接从规范化字符串切）              */
/* ------------------------------------------------------------------ */

static bool parse_url(struct fetch_vimtu_context *c)
{
    const char *u = nsurl_access(c->url);
    const char *p, *host_start, *host_end, *path;
    char *hp;
    size_t host_len;

    if (u == NULL) return false;

    if (strncasecmp(u, "https://", 8) == 0) {
        c->https = true;
        p = u + 8;
        c->port = 443;
    } else if (strncasecmp(u, "http://", 7) == 0) {
        c->https = false;
        p = u + 7;
        c->port = 80;
    } else {
        return false;
    }

    host_start = p;
    /* host 结束于 '/' 或 '?' 或 '#' 或串尾 */
    while (*p && *p != '/' && *p != '?' && *p != '#') {
        /* userinfo@：跳过（我们不发 basic auth） */
        if (*p == '@') {
            host_start = p + 1;
        }
        p++;
    }
    host_end = p;

    path = (*p == '\0') ? "/" : (*p == '#' ? "/" : p);

    /* host[:port] */
    host_len = (size_t)(host_end - host_start);
    hp = strchr(host_start, ':');
    if (hp != NULL && hp < host_end) {
        c->port = atoi(hp + 1);
        host_len = (size_t)(hp - host_start);
    }
    if (host_len == 0 || host_len > 255) {
        return false;
    }

    c->reqpath = strdup(path);
    if (c->reqpath == NULL) return false;

    /* ★ v0.12.16（真 Bug，实测挡住 http://10.0.2.2:8765/）：
     *   旧代码把 ":port" 拼进 c->host，而 c->host 同时喂给 getaddrinfo() 与
     *   mbedtls_ssl_set_hostname()（SNI）—— 于是
     *     ① getaddrinfo("10.0.2.2:8765") 必失败 -> [VIMTU] err DNS 解析失败；
     *     ② HTTPS 打在非 443 端口时 SNI 也带端口，对端不认。
     *   现在：c->host = 裸主机名；端口只出现在 Host: 头（c->hosthdr）。 */
    c->host = malloc(host_len + 1);
    if (c->host == NULL) return false;
    memcpy(c->host, host_start, host_len);
    c->host[host_len] = '\0';
    c->hosthdr = malloc(host_len + 16);
    if (c->hosthdr == NULL) return false;
    memcpy(c->hosthdr, host_start, host_len);
    c->hosthdr[host_len] = '\0';
    if (!((c->https && c->port == 443) || (!c->https && c->port == 80))) {
        snprintf(c->hosthdr + host_len, 16, ":%d", c->port);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* 建立连接（唯一会短暂阻塞的地方）                                    */
/* ------------------------------------------------------------------ */

static bool do_connect(struct fetch_vimtu_context *c)
{
    struct addrinfo hints, *res = NULL;
    char portstr[16];
    struct sockaddr_in *sin;
    int rc;

    snprintf(portstr, sizeof(portstr), "%d", c->port);
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    rc = getaddrinfo(c->host, portstr, &hints, &res);
    if (rc != 0 || res == NULL) {
        NSLOG(netsurf, INFO, "vimtu: dns failed host=%s gai=%d", c->host, rc);
        send_error(c, "DNS 解析失败（检查 /etc/resolv.conf 与网关）");
        return false;
    }
    sin = (struct sockaddr_in *)res->ai_addr;

    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) {
        freeaddrinfo(res);
        send_error(c, "socket() 失败");
        return false;
    }
    if (connect(c->fd, (struct sockaddr *)sin, sizeof(*sin)) != 0) {
        char ip[64] = {0};
        inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip));
        freeaddrinfo(res);
        NSLOG(netsurf, INFO, "vimtu: connect failed %s:%d errno=%d", ip, c->port, errno);
        send_error(c, "TCP 连接失败");
        return false;
    }
    freeaddrinfo(res);
    return true;
}

/* ------------------------------------------------------------------ */
/* POST 请求体：multipart 编码 + 深拷贝/释放                           */
/* ------------------------------------------------------------------ */

/* 可增长字节缓冲：请求体大小事先不知道（multipart 要读文件、字段数不定），
 * 又不想一上来就 malloc 8 MB，所以按倍增来。所有分配都查 NULL。 */
struct vbuf {
    char *p;
    size_t len, cap;
};

static bool vbuf_add(struct vbuf *b, const void *data, size_t n)
{
    if (n == 0) return true;
    if (b->len + n > VIMTU_POST_MAX) return false;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        char *np;
        while (cap < b->len + n) {
            cap *= 2;
        }
        np = realloc(b->p, cap);
        if (np == NULL) return false;
        b->p = np;
        b->cap = cap;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
    return true;
}

static bool vbuf_str(struct vbuf *b, const char *s)
{
    return vbuf_add(b, s, strlen(s));
}

/* 把文件内容追加进 part。打不开就留空 part（和上游 curl "file 但值为空" 的
 * 行为一致），但一定打一行日志 —— 静默吞掉会让"上传后服务器说没收到"变成悬案。 */
static bool vbuf_add_file(struct vbuf *b, const char *path)
{
    FILE *f = fopen(path, "rb");
    char tmp[8192];
    size_t n;

    if (f == NULL) {
        vimtu_say("[VIMTU] post file open FAIL path=%s\n", path);
        return true;
    }
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) {
        if (!vbuf_add(b, tmp, n)) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

/* boundary 必须**每次请求唯一**：复用固定串的话，只要某个字段值里恰好含有它，
 * 服务端就会把正文切错（这是 multipart 的经典坑）。用单调时钟 + 墙上时间 +
 * 进程号 + 序号拼，够长够随机；前缀也刻意选成人类不会输入的形状。 */
static void make_boundary(char *out, size_t outsz)
{
    static unsigned seq = 0;
    unsigned long long t = (unsigned long long)now_ms();
    unsigned long long w = (unsigned long long)time(NULL);
    unsigned p = (unsigned)getpid();
    unsigned s = ++seq;

    /* 四个字段：单调毫秒 / 进程号 / 墙上秒 / 本进程内序号。
     * 32 位 hex ×4 = 128 bit 的候选空间，字段值（用户输入）撞上的概率可以忽略。 */
    snprintf(out, outsz, "----VimtuFormBoundary%08x%08x%08x%08x",
             (unsigned)t, p, (unsigned)w, s);
}

/* RFC 7578 / HTML 规范的最小 multipart/form-data 编码。
 * 注意 file 字段：value 是"给用户看的文件名"（上传框里的那个），rawfile 才是
 * 磁盘上的真路径（见 content/handlers/html/form.c 的 form_dom_to_data：
 * rawfile != NULL 时就置 file = true）。所以 filename 用 value、正文读 rawfile。 */
static bool multipart_build(struct fetch_vimtu_context *c, const char *bnd, struct vbuf *b)
{
    const struct fetch_multipart_data *m;
    char hdr[1024];
    int n;

    for (m = c->post_multi; m != NULL; m = m->next) {
        if (!vbuf_str(b, "--") || !vbuf_str(b, bnd) || !vbuf_str(b, "\r\n")) {
            return false;
        }
        if (m->file) {
            n = snprintf(hdr, sizeof(hdr),
                "Content-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"
                "Content-Type: application/octet-stream\r\n"
                "\r\n",
                m->name ? m->name : "", m->value ? m->value : "");
            if (n < 0 || (size_t)n >= sizeof(hdr)) return false;
            if (!vbuf_add(b, hdr, (size_t)n)) return false;
            if (m->rawfile != NULL && m->rawfile[0] != '\0') {
                if (!vbuf_add_file(b, m->rawfile)) return false;
            }
        } else {
            n = snprintf(hdr, sizeof(hdr),
                "Content-Disposition: form-data; name=\"%s\"\r\n\r\n",
                m->name ? m->name : "");
            if (n < 0 || (size_t)n >= sizeof(hdr)) return false;
            if (!vbuf_add(b, hdr, (size_t)n)) return false;
            if (!vbuf_str(b, m->value ? m->value : "")) return false;
        }
        if (!vbuf_str(b, "\r\n")) return false;
    }
    return vbuf_str(b, "--") && vbuf_str(b, bnd) && vbuf_str(b, "--\r\n");
}

/* 释放自己那份 multipart 链表（vimtu_ctx_free 里调） */
static void free_multipart(struct fetch_multipart_data *m)
{
    while (m != NULL) {
        struct fetch_multipart_data *next = m->next;
        free(m->name);
        free(m->value);
        free(m->rawfile);
        free(m);
        m = next;
    }
}

/* 深拷贝上游的 multipart 链表：上游（form.c）在 fetch 结束就销毁它，
 * 我们这边要活到 build_request 之后，只能自己留一份。 */
static struct fetch_multipart_data *clone_multipart(const struct fetch_multipart_data *src)
{
    struct fetch_multipart_data *head = NULL, **tail = &head;

    for (; src != NULL; src = src->next) {
        struct fetch_multipart_data *d = calloc(1, sizeof(*d));
        if (d == NULL) goto fail;
        d->file = src->file;
        d->name = strdup(src->name ? src->name : "");
        d->value = strdup(src->value ? src->value : "");
        if (src->rawfile != NULL) {
            d->rawfile = strdup(src->rawfile);
        }
        if (d->name == NULL || d->value == NULL ||
            (src->rawfile != NULL && d->rawfile == NULL)) {
            free(d->name);
            free(d->value);
            free(d->rawfile);
            free(d);
            goto fail;
        }
        *tail = d;
        tail = &d->next;
    }
    return head;

fail:
    free_multipart(head);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* 发请求                                                             */
/* ------------------------------------------------------------------ */

static bool build_request(struct fetch_vimtu_context *c)
{
    const char *method = "GET";
    const char *host = c->hosthdr ? c->hosthdr : c->host;
    char bnd[80];
    char extra[256];
    char *body = NULL;          /* multipart 编码结果；urlenc 直接用 c->post_urlenc */
    size_t body_len = 0;
    size_t cap;
    int n;

    bnd[0] = '\0';
    extra[0] = '\0';

    if (c->post_urlenc != NULL) {
        method = "POST";
        body_len = strlen(c->post_urlenc);
        n = snprintf(extra, sizeof(extra),
            "Content-Type: application/x-www-form-urlencoded\r\n"
            "Content-Length: %zu\r\n", body_len);
        if (n < 0 || (size_t)n >= sizeof(extra)) return false;
    } else if (c->post_multi != NULL) {
        struct vbuf b = { NULL, 0, 0 };

        method = "POST";
        make_boundary(bnd, sizeof(bnd));
        if (!multipart_build(c, bnd, &b)) {
            vimtu_say("[VIMTU] post FAIL url=%s reason=encode\n",
                      c->url ? nsurl_access(c->url) : "(null)");
            free(b.p);
            return false;
        }
        body = b.p;
        body_len = b.len;
        n = snprintf(extra, sizeof(extra),
            "Content-Type: multipart/form-data; boundary=%s\r\n"
            "Content-Length: %zu\r\n", bnd, body_len);
        if (n < 0 || (size_t)n >= sizeof(extra)) {
            free(body);
            return false;
        }
    }
    if (body_len > 0) {
        vimtu_say("[VIMTU] post method=%s body=%zu host=%s\n",
                  method, body_len, c->host ? c->host : "?");
    }

    /* 头 + body 一次拼进**同一块** c->req：VIMTU_SEND_REQ 的续传循环一行都不用改
     * （它本来就按 req_off/req_len 发，body 在不在里面它不在乎）。 */
    cap = (host ? strlen(host) : 0) + strlen(c->reqpath) + 2048 + body_len + 1;
    c->req = malloc(cap);
    if (c->req == NULL) {
        free(body);
        return false;
    }
    /* HTTP/1.1 + Connection: close：我们不做 keep-alive（一次 fetch 一条连接，
     * 简单且不会因为复用连接把 TLS 状态搞乱）。头的样子保持 v0.12.6 不变，
     * 只有两处差异：
     *   · Accept-Encoding 改成 gzip（我们自己解压，见 gz_feed）
     *   · 有 body 时多 Content-Type / Content-Length
     * ★ 绝**不**发 Expect: 100-continue —— 上游 curl 路径是主动删掉这个头的，
     *   lighttpd/部分 nginx 配置会把"等 100 再发"拖成挂死。 */
    n = snprintf(c->req, cap,
        "%s %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: VimtuOS/0.12.6 (NetSurf 3.12; vimtu frontend)\r\n"
        "Accept: text/html,application/xhtml+xml,image/svg+xml,image/*;q=0.8,*/*;q=0.5\r\n"
        "Accept-Language: zh-CN,zh;q=0.9,en;q=0.8\r\n"
        "Accept-Encoding: gzip, identity\r\n"
        "%s"
        "Connection: close\r\n"
        "\r\n",
        method, c->reqpath, host, extra);
    if (n < 0 || (size_t)n >= cap) {
        free(c->req);
        c->req = NULL;
        free(body);
        return false;
    }
    if (body_len > 0) {
        memcpy(c->req + (size_t)n, body != NULL ? body : c->post_urlenc, body_len);
    }
    free(body);
    c->req_len = (size_t)n + body_len;
    c->req_off = 0;
    return true;
}

/* ------------------------------------------------------------------ */
/* TLS 初始化（每连接一次）                                            */
/* ------------------------------------------------------------------ */

static bool load_ca(void)
{
    FILE *f;
    long sz;
    unsigned char *buf;
    size_t got;
    int rc;

    if (vimtu_ca_loaded) {
        return vimtu_ca != NULL;
    }
    vimtu_ca_loaded = true;

    f = fopen(VIMTU_CA_PATH, "rb");
    if (f == NULL) {
        NSLOG(netsurf, INFO, "vimtu: CA 缺失 %s", VIMTU_CA_PATH);
        return false;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 1024 * 1024) {
        fclose(f);
        return false;
    }
    /* ★ 多分配 1 字节并**写结尾 0**：mbedtls_x509_crt_parse 判 PEM 靠
     *   `buf[buflen-1]=='\0' && strstr(...)`；少这一字节 PEM 会被当 DER，
     *   结果是 certs=0 却握手“成功”（v0.12.4 踩过的假绿）。 */
    buf = malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(f);
        return false;
    }
    got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;

    vimtu_ca = calloc(1, sizeof(*vimtu_ca));
    if (vimtu_ca == NULL) {
        free(buf);
        return false;
    }
    mbedtls_x509_crt_init(vimtu_ca);
    rc = mbedtls_x509_crt_parse(vimtu_ca, buf, got + 1);
    free(buf);
    if (rc != 0) {
        NSLOG(netsurf, INFO, "vimtu: CA parse ret=-0x%04X", (unsigned)-rc);
        mbedtls_x509_crt_free(vimtu_ca);
        free(vimtu_ca);
        vimtu_ca = NULL;
        return false;
    }
    return true;
}

static bool tls_setup(struct fetch_vimtu_context *c)
{
    int rc;
    static const char *pers = "vimtu-fetch";

    if (!load_ca()) {
        send_error(c, "CA 证书包缺失或无法解析（/etc/ssl/certs/ca.pem）");
        return false;
    }

    c->ssl = calloc(1, sizeof(*c->ssl));
    c->conf = calloc(1, sizeof(*c->conf));
    c->drbg = calloc(1, sizeof(*c->drbg));
    c->entropy = calloc(1, sizeof(*c->entropy));
    c->cacert = vimtu_ca;          /* 共享，不释放 */
    if (c->ssl == NULL || c->conf == NULL || c->drbg == NULL || c->entropy == NULL) {
        send_error(c, "内存不足（TLS 上下文）");
        return false;
    }

    mbedtls_ssl_init(c->ssl);
    mbedtls_ssl_config_init(c->conf);
    mbedtls_ctr_drbg_init(c->drbg);
    mbedtls_entropy_init(c->entropy);
    c->tls_inited = true;

    rc = mbedtls_ctr_drbg_seed(c->drbg, mbedtls_entropy_func, c->entropy,
                               (const unsigned char *)pers, strlen(pers));
    if (rc != 0) {
        send_error(c, "TLS 熵源初始化失败");
        return false;
    }
    rc = mbedtls_ssl_config_defaults(c->conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        send_error(c, "TLS 默认配置失败");
        return false;
    }
    mbedtls_ssl_conf_authmode(c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(c->conf, c->cacert, NULL);
    mbedtls_ssl_conf_rng(c->conf, mbedtls_ctr_drbg_random, c->drbg);
    mbedtls_ssl_conf_read_timeout(c->conf, 0);

    rc = mbedtls_ssl_setup(c->ssl, c->conf);
    if (rc != 0) {
        send_error(c, "TLS ssl_setup 失败");
        return false;
    }
    rc = mbedtls_ssl_set_hostname(c->ssl, c->host);
    if (rc != 0) {
        send_error(c, "TLS set_hostname 失败");
        return false;
    }
    mbedtls_ssl_set_bio(c->ssl, c, bio_send, bio_recv, NULL);

    c->state = VIMTU_TLS_HANDSHAKE;
    return true;
}

/* ------------------------------------------------------------------ */
/* 响应头解析                                                         */
/* ------------------------------------------------------------------ */

static int parse_status_line(const char *hdr, int *code_out)
{
    /* "HTTP/1.1 200 OK\r\n" */
    const char *sp = strchr(hdr, ' ');
    if (sp == NULL) return -1;
    *code_out = atoi(sp + 1);
    return 0;
}

/* 在头里找某个字段（大小写不敏感），返回值指针到值起点，长度写入 *vlen */
static const char *find_hdr_value(const char *hdr, size_t hlen, const char *name,
                                 size_t *vlen)
{
    size_t nlen = strlen(name);
    const char *p = hdr;
    const char *end = hdr + hlen;

    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        if (eol == NULL) break;
        if ((size_t)(eol - p) > nlen && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            const char *ve = eol;
            while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) ve--;
            *vlen = (size_t)(ve - v);
            return v;
        }
        p = eol + 1;
    }
    return NULL;
}

/* 把响应头（每行）发给上层；返回 false 表示被 abort */
static bool emit_headers(struct fetch_vimtu_context *c, int code)
{
    const char *p = strstr(c->hdr, "\r\n");
    size_t vlen;
    const char *v;
    char line[512];

    /* 状态行之后的每一行 */
    while (p != NULL && (size_t)(p - c->hdr) < c->hdr_len) {
        const char *line_start = p + 2;
        const char *eol = strstr(line_start, "\r\n");
        size_t llen;
        if (eol == NULL) break;
        llen = (size_t)(eol - line_start);
        if (llen == 0) break;
        if (llen < sizeof(line)) {
            memcpy(line, line_start, llen);
            line[llen] = '\0';
            /* ★ 解压/解框由本 fetcher 负责，这两个头就**不能**再往上传：
             *   · Content-Length 会被 handler 当成"正文总长度"，而现在收到的是
             *     解压后的字节数，两者必然对不上（LLCACHE / html 都会误判截断）；
             *   · Content-Encoding 会让上层以为正文还是压缩的。
             *   留着它们唯一的效果就是误判，所以干脆不上行。 */
            if (c->enc != VIMTU_ENC_NONE &&
                (strncasecmp(line, "Content-Encoding:", 17) == 0 ||
                 strncasecmp(line, "Content-Length:", 15) == 0)) {
                p = eol;
                continue;
            }
            send_header_line(c, "%s", line);
            if (c->aborted) return false;
        }
        p = eol;
    }

    /* Set-Cookie：交给 urldb 的 cookie 罐（llcache 会调 fetch_set_cookie） */
    v = find_hdr_value(c->hdr, c->hdr_len, "Set-Cookie", &vlen);
    if (v != NULL && vlen < 400) {
        char ck[420];
        memcpy(ck, v, vlen);
        ck[vlen] = '\0';
        fetch_set_cookie(c->parent_fetch, ck);
    }

    (void)code;
    return true;
}

/* ------------------------------------------------------------------ */
/* 传输解码：chunked 去框架 → inflate 解压                              */
/*                                                                     */
/* 顺序不能反：服务端是"先压缩、再按块切"，所以我们必须"先拼块、再解压"。 */
/* ------------------------------------------------------------------ */

static int hexval(uint8_t b)
{
    if (b >= '0' && b <= '9') return (int)(b - '0');
    if (b >= 'a' && b <= 'f') return (int)(b - 'a') + 10;
    if (b >= 'A' && b <= 'F') return (int)(b - 'A') + 10;
    return -1;
}

static const char *enc_name(int enc)
{
    if (enc == VIMTU_ENC_GZIP) return "gzip";
    if (enc == VIMTU_ENC_DEFLATE) return "deflate";
    return "none";
}

/* 把正文交给上层；返回 false 表示被 abort（上层可能已经把我们释放了） */
static bool emit_data(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    fetch_msg msg;

    if (len == 0) return true;
    msg.type = FETCH_DATA;
    msg.data.header_or_data.buf = buf;
    msg.data.header_or_data.len = len;
    send_cb(&msg, c);
    c->body_got += len;
    return !c->aborted;
}

/* 解压失败：此时可能已经把**一部分解压后的字节**送上去了。绝不能再把原始压缩
 * 字节接着送 —— 否则上层拿到的是"半截明文 + 半截压缩流"的怪物，页面上表现为
 * 随机乱码，比直接报错难查一百倍。所以一旦失败就整条 fetch 报错。 */
static void gz_fail(struct fetch_vimtu_context *c, const char *reason)
{
    vimtu_say("[VIMTU] gzip FAIL url=%s reason=%s\n",
              c->url ? nsurl_access(c->url) : "(null)", reason);
    vimtu_say("[VIMTU] gzip off reason=err\n");
    send_error(c, "正文解压失败（Content-Encoding 与内容不符）");
}

/* 把一段**已经拆过块**的字节喂给 inflate，解出来的立刻送上层。
 * 返回 false = 出错（已发 FETCH_ERROR）或被上层 abort。 */
static bool gz_feed(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    size_t plain_at_entry = c->body_got;
    int ret;

    if (len == 0) return true;
    if (!c->gz_live) return false;             /* 不该发生：开解压时就 init 了 */
    c->raw_got += len;

    c->zs.next_in = (Bytef *)(void *)buf;
    c->zs.avail_in = (uInt)len;                /* 单次读块，远小于 4 GiB */

    for (;;) {
        uInt in_before = c->zs.avail_in;
        size_t produced;

        c->zs.next_out = c->plain;
        c->zs.avail_out = (uInt)sizeof(c->plain);
        ret = inflate(&c->zs, Z_NO_FLUSH);
        produced = sizeof(c->plain) - (size_t)c->zs.avail_out;
        if (produced > 0 && !emit_data(c, c->plain, produced)) {
            return false;                      /* aborted */
        }
        if (ret == Z_STREAM_END) {
            c->gz_done = true;
            return true;                       /* 之后若还有原始字节，忽略 */
        }
        if (ret == Z_DATA_ERROR && c->enc == VIMTU_ENC_DEFLATE &&
            !c->gz_retried && c->body_got == plain_at_entry && c->raw_got == len) {
            /* 有的服务器把 "Content-Encoding: deflate" 发成**裸 deflate**
             * （没有 zlib 2 字节头）。此时 32+MAX_WBITS 一上来就 Z_DATA_ERROR。
             * 条件：还没吐出任何字节、且这是第一次喂数据 —— 可以原地用
             * wbits=-MAX_WBITS 重开一次，不丢不重。只给一次机会。 */
            c->gz_retried = true;
            inflateEnd(&c->zs);
            memset(&c->zs, 0, sizeof(c->zs));
            c->raw_got -= len;
            if (inflateInit2(&c->zs, -MAX_WBITS) == Z_OK) {
                c->raw_got += len;
                c->zs.next_in = (Bytef *)(void *)buf;
                c->zs.avail_in = (uInt)len;
                continue;                      /* next_in/avail_in 已重置 */
            }
            vimtu_say("[VIMTU] gzip FAIL url=%s reason=init\n",
                      c->url ? nsurl_access(c->url) : "(null)");
            send_error(c, "gzip 解压初始化失败");
            return false;
        }
        if (ret != Z_OK && ret != Z_BUF_ERROR) {
            gz_fail(c, "inflate");
            return false;
        }
        if (c->zs.avail_in == 0) return true;              /* 输入用尽 */
        if (produced == 0 && c->zs.avail_in == in_before) {
            return true;                       /* 无进展：等下一块输入 */
        }
    }
}

/* EOF 时的收尾：用 Z_FINISH 把 inflate 内部还压着的尾巴吐完，再 inflateEnd。
 * 少了这一步，最后几百字节（gzip 的 deflate 尾块）会永远留在窗口里。 */
static bool gz_finish(struct fetch_vimtu_context *c)
{
    if (!c->gz_live) return true;
    if (c->gz_done || c->raw_got == 0) {
        /* 已经见到 Z_STREAM_END，或者服务器声明了编码却一个字节正文都没发
         * （204/304、HEAD）：没有可解的数据，不算错误。 */
        inflateEnd(&c->zs);
        c->gz_live = false;
        return true;
    }
    for (;;) {
        size_t produced;
        int ret;

        c->zs.next_in = Z_NULL;
        c->zs.avail_in = 0;
        c->zs.next_out = c->plain;
        c->zs.avail_out = (uInt)sizeof(c->plain);
        ret = inflate(&c->zs, Z_FINISH);
        produced = sizeof(c->plain) - (size_t)c->zs.avail_out;
        if (produced > 0 && !emit_data(c, c->plain, produced)) {
            inflateEnd(&c->zs);
            c->gz_live = false;
            return false;                      /* aborted */
        }
        if (ret == Z_STREAM_END) break;
        if (ret != Z_OK && ret != Z_BUF_ERROR) {
            inflateEnd(&c->zs);
            c->gz_live = false;
            gz_fail(c, "finish");
            return false;
        }
        if (produced == 0) {
            /* 输入已经没有了、Z_FINISH 还吐不出东西 = 压缩流不完整 */
            inflateEnd(&c->zs);
            c->gz_live = false;
            gz_fail(c, "truncated");
            return false;
        }
    }
    inflateEnd(&c->zs);
    c->gz_live = false;
    return true;
}

/* 拆完块（或本来就没分块）之后的载荷：要解压就进 inflate，否则直接上行 */
static bool plain_sink(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    if (len == 0) return true;
    if (c->enc != VIMTU_ENC_NONE) return gz_feed(c, buf, len);
    return emit_data(c, buf, len);
}

/* de-chunk 的产出先攒在 c->dec 里，满 16 KiB 就整块 flush。
 * 这样一次读块（最多 64 KiB，头缓冲里带下来的正文）也不会溢出。 */
static bool dec_flush(struct fetch_vimtu_context *c)
{
    size_t n = c->dec_len;

    if (n == 0) return true;
    c->dec_len = 0;
    return plain_sink(c, c->dec, n);
}

static bool dec_put(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        size_t room = sizeof(c->dec) - c->dec_len;
        size_t n = (len < room) ? len : room;

        memcpy(c->dec + c->dec_len, buf, n);
        c->dec_len += n;
        buf += n;
        len -= n;
        if (c->dec_len == sizeof(c->dec) && !dec_flush(c)) {
            return false;
        }
    }
    return true;
}

/* chunked 状态机：<hex>[;ext]\r\n → <len> 字节 → \r\n → … → 0\r\n → trailer → \r\n */
static bool chunk_feed(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    size_t i = 0;

    if (c->ck_done) return true;               /* 收尾之后的字节一律忽略 */

    while (i < len) {
        switch (c->ck_state) {
        case VIMTU_CK_SIZE: {
            uint8_t b = buf[i++];

            if (b == '\n') {
                size_t n = c->ck_digits;
                c->ck_digits = 0;
                c->ck_ext = false;
                if (n == 0) {
                    c->ck_state = VIMTU_CK_TRAILER;
                    c->ck_trail_has = false;
                } else {
                    c->chunk_left = n;
                    c->ck_chunks++;
                    c->ck_state = VIMTU_CK_DATA;
                }
                break;
            }
            if (b == ';') {
                c->ck_ext = true;              /* ";ext" 之后到行尾全部忽略 */
                break;
            }
            if (b == '\r' || c->ck_ext) break;
            {
                int d = hexval(b);
                if (d < 0 || c->ck_digits > (size_t)0x0FFFFFFF) {
                    vimtu_say("[VIMTU] chunked FAIL url=%s reason=size\n",
                              c->url ? nsurl_access(c->url) : "(null)");
                    send_error(c, "chunked 块长非法");
                    return false;
                }
                c->ck_digits = c->ck_digits * 16 + (size_t)d;
            }
            break;
        }
        case VIMTU_CK_DATA: {
            size_t avail = len - i;
            size_t n = (c->chunk_left < avail) ? c->chunk_left : avail;

            c->ck_bytes += n;
            if (!dec_put(c, buf + i, n)) return false;
            i += n;
            c->chunk_left -= n;
            if (c->chunk_left == 0) c->ck_state = VIMTU_CK_CRLF;
            break;
        }
        case VIMTU_CK_CRLF: {
            /* 载荷后面的 CRLF：见到 '\n' 就算结束（多/少一个 '\r' 都容忍，
             * 真实站点里把 \r\n 写成 \n 的并不罕见） */
            uint8_t b = buf[i++];
            if (b == '\n') {
                c->ck_state = VIMTU_CK_SIZE;
                c->ck_digits = 0;
                c->ck_ext = false;
            }
            break;
        }
        case VIMTU_CK_TRAILER: {
            uint8_t b = buf[i++];
            if (b == '\n') {
                if (!c->ck_trail_has) {
                    c->ck_done = true;
                    vimtu_say("[VIMTU] chunked done chunks=%u bytes=%zu\n",
                              c->ck_chunks, c->ck_bytes);
                    i = len;                   /* 后面（如果还有）都是多余的 */
                } else {
                    c->ck_trail_has = false;
                }
            } else if (b != '\r') {
                c->ck_trail_has = true;
            }
            break;
        }
        default:
            i = len;
            break;
        }
    }
    return dec_flush(c);
}

/* 正文的唯一入口：所有原始字节都必须经过这里 */
static bool body_accept(struct fetch_vimtu_context *c, const uint8_t *buf, size_t len)
{
    if (len == 0) return true;
    if (c->chunked) return chunk_feed(c, buf, len);
    return plain_sink(c, buf, len);
}


/* ------------------------------------------------------------------ */
/* 状态机一次步进                                                     */
/* ------------------------------------------------------------------ */

static void step(struct fetch_vimtu_context *c)
{
    if (c->aborted || c->state == VIMTU_DONE || c->state == VIMTU_FAILED) {
        return;
    }

    if (now_ms() > c->deadline_ms) {
        fetch_msg msg;
        vimtu_say("[VIMTU] TIMEOUT host=%s body=%zu state=%d\n",
                  c->host ? c->host : "?", c->body_got, (int)c->state);
        msg.type = FETCH_TIMEDOUT;
        send_cb(&msg, c);
        c->state = VIMTU_FAILED;
        return;
    }

    switch (c->state) {
    case VIMTU_TLS_HANDSHAKE: {
        int rc = mbedtls_ssl_handshake(c->ssl);
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            return;                                  /* 下次 poll 再来 */
        }
        if (rc != 0) {
            char ebuf[128];
            mbedtls_strerror(rc, ebuf, sizeof(ebuf));
            NSLOG(netsurf, INFO, "vimtu: TLS handshake FAILED ret=-0x%04X %s",
                  (unsigned)-rc, ebuf);
            vimtu_say("[VIMTU] tls FAILED ret=-0x%04X %s host=%s\n",
                      (unsigned)-rc, ebuf, c->host);
            send_error(c, "TLS 握手/证书校验失败");
            return;
        }
        NSLOG(netsurf, INFO, "vimtu: TLS ok %s %s",
              mbedtls_ssl_get_version(c->ssl), mbedtls_ssl_get_ciphersuite(c->ssl));
        vimtu_say("[VIMTU] tls ok %s %s host=%s\n",
                  mbedtls_ssl_get_version(c->ssl),
                  mbedtls_ssl_get_ciphersuite(c->ssl), c->host);
        c->state = VIMTU_SEND_REQ;
        /* 落到 SEND_REQ，同一次 poll 里把请求发出去 */
    }
    /* fallthrough */
    case VIMTU_SEND_REQ: {
        while (c->req_off < c->req_len) {
            ssize_t n;
            if (c->https) {
                int rc = mbedtls_ssl_write(c->ssl, (const unsigned char *)c->req + c->req_off,
                                           c->req_len - c->req_off);
                if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    return;
                }
                if (rc < 0) {
                    send_error(c, "TLS 发送失败");
                    return;
                }
                n = rc;
            } else {
                if (!fd_writable(c->fd)) {
                    return;
                }
                n = send(c->fd, c->req + c->req_off, c->req_len - c->req_off, 0);
                if (n < 0) {
                    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return;
                    send_error(c, "TCP 发送失败");
                    return;
                }
            }
            c->req_off += (size_t)n;
        }
        c->state = VIMTU_RECV_HDR;
        c->hdr = malloc(VIMTU_HDR_MAX);
        if (c->hdr == NULL) {
            send_error(c, "内存不足（响应头缓冲）");
            return;
        }
        c->hdr_len = 0;
        c->content_len = (size_t)-1;
    }
    /* fallthrough */
    case VIMTU_RECV_HDR:
    case VIMTU_RECV_BODY: {
        uint8_t *dst;
        size_t want;
        int got;

        /* ① 先把可读的数据读进来：头还没完就读进 hdr，头完了就直发正文 */
        if (c->state == VIMTU_RECV_HDR) {
            dst = (uint8_t *)c->hdr + c->hdr_len;
            want = VIMTU_HDR_MAX - c->hdr_len - 1;
            if (want == 0) {
                send_error(c, "响应头过大");
                return;
            }
        } else {
            dst = c->rx;
            want = sizeof(c->rx);
        }

        if (c->https) {
            got = mbedtls_ssl_read(c->ssl, dst, want);
            if (got == MBEDTLS_ERR_SSL_WANT_READ || got == MBEDTLS_ERR_SSL_WANT_WRITE) {
                return;
            }
            if (got == 0) got = 0;                    /* close_notify / EOF */
        } else {
            if (!fd_readable(c->fd)) {
                return;
            }
            got = (int)recv(c->fd, dst, want, 0);
            if (got < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return;
                send_error(c, "TCP 接收失败");
                return;
            }
        }

        if (c->state == VIMTU_RECV_HDR) {
            c->hdr_len += (size_t)got;
            c->hdr[c->hdr_len] = '\0';

            char *hend = strstr(c->hdr, "\r\n\r\n");
            if (hend == NULL) {
                if (got == 0) {
                    /* 机制打点：这条错误分两种完全不同的原因 ——
                     *   ① 请求还没发完对端就关了（req_off < req_len）
                     *   ② 请求发完了、对端真在头发完之前 close（hdr_len == 0 说明一个字节都没来）
                     * 不打这三个数就只能靠猜。 */
                    vimtu_say("[VIMTU] hdr eof url=%s hdr_len=%lu req=%lu/%lu\n",
                              c->url != NULL ? nsurl_access(c->url) : "(null)",
                              (unsigned long) c->hdr_len,
                              (unsigned long) c->req_off,
                              (unsigned long) c->req_len);
                    send_error(c, "服务器在响应头之前断开");
                }
                return;                              /* 继续收头 */
            }

            /* 头齐了 */
            {
                size_t hlen = (size_t)(hend + 4 - c->hdr);
                size_t body_off = hlen;
                size_t body_in_buf = c->hdr_len - body_off;
                int code = 0;
                size_t vlen = 0;
                const char *v;
                fetch_msg msg;

                if (parse_status_line(c->hdr, &code) != 0 || code == 0) {
                    send_error(c, "无法解析 HTTP 状态行");
                    return;
                }
                fetch_set_http_code(c->parent_fetch, (http_response_code)code);
                NSLOG(netsurf, INFO, "vimtu: HTTP %d %s", code, c->host);
                vimtu_say("[VIMTU] http code=%d host=%s\n", code, c->host);

                /* 3xx 且有 Location → 让 llcache 去跟（它自己会重定向） */
                v = find_hdr_value(c->hdr, hlen, "Location", &vlen);
                if (code >= 300 && code < 400 && v != NULL && vlen > 0 && vlen < 2048) {
                    char loc[2048];
                    memcpy(loc, v, vlen);
                    loc[vlen] = '\0';
                    msg.type = FETCH_REDIRECT;
                    msg.data.redirect = loc;
                    send_cb(&msg, c);
                    c->state = VIMTU_DONE;
                    return;
                }

                v = find_hdr_value(c->hdr, hlen, "Content-Length", &vlen);
                if (v != NULL && vlen > 0) {
                    char tmp[32];
                    if (vlen < sizeof(tmp)) {
                        memcpy(tmp, v, vlen);
                        tmp[vlen] = '\0';
                        c->content_len = (size_t)strtoull(tmp, NULL, 10);
                    }
                }
                /* ★ Transfer-Encoding: chunked 以前只置一个标志、全文件再没有一处
                 *   用它（只送原文），而已上线的站点几乎都发 chunked —— 等于把
                 *   "<hex>\r\n" 这些框架字节混进正文。这里真的拆（chunk_feed）。 */
                v = find_hdr_value(c->hdr, hlen, "Transfer-Encoding", &vlen);
                if (v != NULL && vlen >= 7 && strncasecmp(v, "chunked", 7) == 0) {
                    c->chunked = true;
                    c->ck_state = VIMTU_CK_SIZE;
                    vimtu_say("[VIMTU] chunked on\n");
                }
                /* ★ Content-Encoding：llcache 完全不看它、也没有 inflate 钩子
                 *   （content/llcache.c 搜 inflate/gzip/Content-Encoding 零命中），
                 *   所以解压只能在这里做，而且必须在**发头之前**定下来 —— 因为
                 *   一旦解压，Content-Length/Content-Encoding 就不能再往上传。 */
                v = find_hdr_value(c->hdr, hlen, "Content-Encoding", &vlen);
                if (v != NULL && vlen > 0) {
                    if (vlen >= 4 && strncasecmp(v, "gzip", 4) == 0) {
                        c->enc = VIMTU_ENC_GZIP;
                    } else if (vlen >= 7 && strncasecmp(v, "deflate", 7) == 0) {
                        c->enc = VIMTU_ENC_DEFLATE;
                    } else if (vlen >= 8 && strncasecmp(v, "identity", 8) == 0) {
                        c->enc = VIMTU_ENC_NONE;
                    } else {
                        /* 我们只声明了 gzip/identity；服务器发别的（br/compress）
                         * 就是不讲规矩，硬送上去只会是乱码 —— 明确失败。 */
                        vimtu_say("[VIMTU] gzip FAIL url=%s reason=unsupported\n",
                                  c->url ? nsurl_access(c->url) : "(null)");
                        send_error(c, "不支持的 Content-Encoding（本 fetcher 只解 gzip/deflate）");
                        return;
                    }
                }
                if (c->enc != VIMTU_ENC_NONE) {
                    /* 32 + MAX_WBITS：同时吃 gzip 头与 zlib 头（utils/hashtable.c
                     * 的 hash_add_inline_gzip 也是这么开的）。裸 deflate 在
                     * gz_feed() 里另有一次重试机会。 */
                    memset(&c->zs, 0, sizeof(c->zs));
                    c->zs.zalloc = Z_NULL;
                    c->zs.zfree = Z_NULL;
                    c->zs.opaque = Z_NULL;
                    if (inflateInit2(&c->zs, 32 + MAX_WBITS) != Z_OK) {
                        vimtu_say("[VIMTU] gzip FAIL url=%s reason=init\n",
                                  c->url ? nsurl_access(c->url) : "(null)");
                        send_error(c, "gzip 解压初始化失败");
                        return;
                    }
                    c->gz_live = true;
                } else {
                    vimtu_say("[VIMTU] gzip off reason=none\n");
                }

                if (!emit_headers(c, code)) {
                    return;                          /* aborted */
                }
                c->hdr_sent = true;
                c->state = VIMTU_RECV_BODY;

                /* 头缓冲里已经带上的正文部分：走和后续正文**完全相同**的路径
                 * （de-chunk → inflate）。绕过它就会出现"头尾分界处一半解码、
                 * 一半没解码"的脏数据——这是最容易漏的一条分支。 */
                if (body_in_buf > 0) {
                    if (!body_accept(c, (const uint8_t *)c->hdr + body_off, body_in_buf)) {
                        return;                      /* 出错已发 / 被 abort */
                    }
                }
                return;
            }
        }

        /* 正文路径 */
        if (got > 0) {
            /* 头 3 块与每 16 块打一条：能看出"在哪一档停下" */
            if (c->body_logs < 3u || (c->body_logs % 16u) == 0u) {
                vimtu_say("[VIMTU] body host=%s got=%zu last=%d\n",
                          c->host ? c->host : "?", c->body_got, got);
            }
            c->body_logs++;
            /* ★ 送上去的必须是"拆过 chunk + 解过压"之后的字节：
             *   llcache 既不拆 Transfer-Encoding 也不看 Content-Encoding
             *   （content/llcache.c 里 inflate/gzip/Content-Encoding 零命中），
             *   原来那句"chunked 在 llcache 里有一份解析"是错的，真实站点
             *   （几乎所有 CDN 都发 chunked + gzip）因此拿到的是脏数据。 */
            if (!body_accept(c, dst, (size_t)got)) {
                return;                          /* 出错已发消息 / 被 abort */
            }
            return;
        }

        /* got == 0：对端关闭 = 响应结束 */
        {
            fetch_msg msg;

            /* ① 把 inflate 的尾巴用 Z_FINISH 吐干净，并 inflateEnd */
            if (c->gz_live) {
                if (!gz_finish(c)) {
                    return;                      /* 已发 FETCH_ERROR */
                }
                if (c->aborted) return;
            }
            if (c->enc != VIMTU_ENC_NONE) {
                /* 判据行：body_raw 是解压前、body_plain 是交给上层的字节数 */
                vimtu_say("[VIMTU] gzip on enc=%s body_raw=%zu body_plain=%zu\n",
                          enc_name(c->enc), c->raw_got, c->body_got);
            }
            /* ② chunked 没见到收尾 0 块就断了：还欠着载荷字节 = 真的截断，
             *    不能把半截页面当完整渲染；只是缺最后的 CRLF 则放过。 */
            if (c->chunked && !c->ck_done && c->chunk_left > 0) {
                vimtu_say("[VIMTU] chunked FAIL url=%s reason=truncated\n",
                          c->url ? nsurl_access(c->url) : "(null)");
                send_error(c, "正文不完整（chunked 截断）");
                return;
            }
            /* ③ 只有"原样传输"时 Content-Length 才有判定意义：gzip/chunked 下
             *    它指的是**原始**线上的长度，拿来跟解压后的字节数比必然误报。 */
            if (!c->chunked && c->enc == VIMTU_ENC_NONE &&
                c->content_len != (size_t)-1 && c->body_got < c->content_len) {
                NSLOG(netsurf, INFO, "vimtu: 正文截断 got=%zu want=%zu",
                      c->body_got, c->content_len);
                send_error(c, "正文不完整（连接提前关闭）");
                return;
            }
            /* ★ 这行格式被多个测试套件按 content_len= 计数，不许改。
             *   content_len 一栏现在填"送给上层的最后总字节数"（已解框/解压）。 */
            vimtu_say("[VIMTU] fin body=%zu content_len=%zu host=%s\n",
                      c->body_got, c->body_got, c->host);
            msg.type = FETCH_FINISHED;
            send_cb(&msg, c);
            c->finish_sent = true;
            c->state = VIMTU_DONE;
        }
        return;
    }

    case VIMTU_IDLE:
    case VIMTU_DONE:
    case VIMTU_FAILED:
    default:
        return;
    }
}

/* ------------------------------------------------------------------ */
/* fetcher 操作表                                                     */
/* ------------------------------------------------------------------ */

static void vimtu_ctx_free(struct fetch_vimtu_context *c)
{
    if (c->fd >= 0) {
        /* 先 close_notify 再 close：不给服务器留半开连接 */
        if (c->https && c->ssl != NULL && c->tls_inited) {
            (void)mbedtls_ssl_close_notify(c->ssl);
        }
        close(c->fd);
        c->fd = -1;
    }
    if (c->tls_inited) {
        mbedtls_ssl_free(c->ssl);
        mbedtls_ssl_config_free(c->conf);
        mbedtls_ctr_drbg_free(c->drbg);
        mbedtls_entropy_free(c->entropy);
        free(c->ssl);
        free(c->conf);
        free(c->drbg);
        free(c->entropy);
        c->ssl = NULL;
        c->conf = NULL;
        c->drbg = NULL;
        c->entropy = NULL;
        c->tls_inited = false;
    }
    free(c->host);
    free(c->hosthdr);
    free(c->reqpath);
    free(c->req);
    free(c->hdr);
    if (c->gz_live) {
        /* 解压到一半就被 abort/失败：z_stream 必须收尾，否则 zlib 内部窗口泄漏 */
        inflateEnd(&c->zs);
        c->gz_live = false;
    }
    free_multipart(c->post_multi);
    c->post_multi = NULL;
    free(c->post_urlenc);
    c->post_urlenc = NULL;
    if (c->url != NULL) {
        nsurl_unref(c->url);
        c->url = NULL;
    }
    free(c);
}

static bool fetch_vimtu_initialise(lwc_string *scheme)
{
    NSLOG(netsurf, INFO, "vimtu: initialise %s", lwc_string_data(scheme));
    return true;
}

static void fetch_vimtu_finalise(lwc_string *scheme)
{
    NSLOG(netsurf, INFO, "vimtu: finalise %s", lwc_string_data(scheme));
    if (vimtu_ca != NULL) {
        mbedtls_x509_crt_free(vimtu_ca);
        free(vimtu_ca);
        vimtu_ca = NULL;
        vimtu_ca_loaded = false;
    }
}

static bool fetch_vimtu_can_fetch(const nsurl *url)
{
    const char *u = nsurl_access(url);
    if (u == NULL) return false;
    return (strncasecmp(u, "http://", 7) == 0 || strncasecmp(u, "https://", 8) == 0);
}

static void *fetch_vimtu_setup(struct fetch *parent_fetch, nsurl *url,
                               bool only_2xx, bool downgrade_tls,
                               const char *post_urlenc,
                               const struct fetch_multipart_data *post_multipart,
                               const char **headers)
{
    struct fetch_vimtu_context *c;

    (void)only_2xx;
    (void)downgrade_tls;
    (void)headers;

    c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    /* ★ POST 数据必须**自己深拷贝一份**：上游（html/form.c → fetch_start）在
     *   fetch 结束时就把它释放了；这里只存指针的话，build_request 读到的是野内存
     *   —— 而且这种崩溃只在"表单提交"路径出现，最难查。 */
    if (post_urlenc != NULL) {
        c->post_urlenc = strdup(post_urlenc);
        if (c->post_urlenc == NULL) {
            free(c);
            return NULL;
        }
    } else if (post_multipart != NULL) {
        c->post_multi = clone_multipart(post_multipart);
        if (c->post_multi == NULL) {
            free(c);
            return NULL;
        }
    }
    c->parent_fetch = parent_fetch;
    c->url = nsurl_ref(url);
    c->fd = -1;
    c->state = VIMTU_IDLE;
    c->content_len = (size_t)-1;
    c->ck_state = VIMTU_CK_SIZE;
    c->deadline_ms = now_ms() + VIMTU_STALL_MS;

    RING_INSERT(ring, c);
    return c;
}

static bool fetch_vimtu_start(void *ctx)
{
    struct fetch_vimtu_context *c = ctx;

    /* ★ v0.12.15：每一条 fetch 的"起手式"必须留痕。
     *   现场：图片（ts1.tc.mm.bing.net）拿得到 200，但串口上再没有任何后续，
     *   分不清"没取到""收不完""解码被拒"——所以 start / body / timeout 三段都要打。 */
    vimtu_say("[VIMTU] start url=%s\n", nsurl_access(c->url) ? nsurl_access(c->url) : "(null)");
    if (!parse_url(c)) {
        send_error(c, "不支持的 URL（本 fetcher 只做 http/https）");
        return true;
    }
    if (!do_connect(c)) {
        return true;             /* 错误已发给上层，poll 里会收尾 */
    }
    if (!build_request(c)) {
        /* build_request 现在还会因为 POST 体编码失败（含过大）而返回 false，
         * 具体原因它自己已经用 [VIMTU] post FAIL 打过了。 */
        send_error(c, "请求构造失败（内存不足或 POST 体过大）");
        return true;
    }
    c->deadline_ms = now_ms() + VIMTU_STALL_MS;

    if (c->https) {
        if (!tls_setup(c)) {
            return true;
        }
    } else {
        c->state = VIMTU_SEND_REQ;
    }
    return true;
}

static void fetch_vimtu_abort(void *ctx)
{
    struct fetch_vimtu_context *c = ctx;
    /* 只打标记：可能正处在回调里，真正的释放放到 poll 里做 */
    c->aborted = true;
}

static void fetch_vimtu_free(void *ctx)
{
    struct fetch_vimtu_context *c = ctx;
    vimtu_ctx_free(c);
}

static void fetch_vimtu_poll(lwc_string *scheme)
{
    struct fetch_vimtu_context *c, *save_ring = NULL;

    (void)scheme;

    while (ring != NULL) {
        c = ring;
        RING_REMOVE(ring, c);

        if (c->locked) {
            RING_INSERT(save_ring, c);
            continue;
        }

        if (!c->aborted) {
            step(c);
        }

        if (c->aborted || c->state == VIMTU_DONE || c->state == VIMTU_FAILED) {
            fetch_remove_from_queues(c->parent_fetch);
            fetch_free(c->parent_fetch);
            continue;
        }

        RING_INSERT(save_ring, c);
    }

    ring = save_ring;
}

nserror fetch_vimtu_register(void)
{
    lwc_string *scheme;
    const struct fetcher_operation_table fetcher_ops = {
        .initialise = fetch_vimtu_initialise,
        .acceptable = fetch_vimtu_can_fetch,
        .setup = fetch_vimtu_setup,
        .start = fetch_vimtu_start,
        .abort = fetch_vimtu_abort,
        .free = fetch_vimtu_free,
        .poll = fetch_vimtu_poll,
        .fdset = NULL,
        .finalise = fetch_vimtu_finalise
    };
    nserror err;

    scheme = lwc_string_ref(corestring_lwc_http);
    err = fetcher_add(scheme, &fetcher_ops);
    if (err != NSERROR_OK) {
        NSLOG(netsurf, INFO, "vimtu: 注册 http 失败");
        return err;
    }

    scheme = lwc_string_ref(corestring_lwc_https);
    err = fetcher_add(scheme, &fetcher_ops);
    if (err != NSERROR_OK) {
        NSLOG(netsurf, INFO, "vimtu: 注册 https 失败");
        return err;
    }

    NSLOG(netsurf, INFO, "vimtu: 已接管 http/https（socket+mbedTLS）");
    return NSERROR_OK;
}
