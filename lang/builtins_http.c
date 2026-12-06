/* 出站 HTTP(S) 内建 —— http_get / http_post / http_put / http_patch / http_delete()。
 *
 * 本树是脱离 agent-httpd 的独立编译器,只链 libc(+ 可选 libLLVM),既没有
 * libcurl,也用不了 agent-httpd 那份 fork-curl 的 fetch_url(它落在子模块
 * 里、跨不过来)。所以传输层是裸 socket + 手写 HTTP/1.1:
 *
 *   http_get(url,    {headers?, timeout?, max_bytes?, allow_private?})
 *   http_post(url,   {headers?, body?, timeout?, max_bytes?, allow_private?})
 *   http_put(url,    ... 同 post,带 body)
 *   http_patch(url,  ... 同 post,带 body)
 *   http_delete(url, ... 同 get,不接受 body(给了也忽略))
 *     -> {ok: bool, status: int, body: string, err: string}
 *
 * 安全模型,与 agent 侧 fetch_url 同款(本树自己实现一遍,因为原版在子模块):
 *   - scheme 白名单 http/https;
 *   - 剥 userinfo,避免 http://evil@169.254.169.254/ 把真实目标藏在 '@' 后面;
 *   - 字面 IP 与 getaddrinfo 之后**每一个**解析结果都要过私有地址闸门
 *     (命中任意一个即拒 —— 只查"第一个"的话,Round-Robin DNS 换个答案
 *     就绕过去了);
 *   - 重定向逐跳再校验(最多 5 跳),代理隧道和 TLS 都不能跳过这一步;
 *     301/302/303 会把带 body 的方法降级成 GET 并丢掉 Content-Length
 *     (RFC 7231 §6.4.4),307/308 保持原方法与 body;
 *   - body 上限(默认 16 KiB,与 fetch_url 一致)、整体超时(默认 10 s)。
 *
 * 默认**拒绝**私有/回环/链路本地/云元数据地址。allow_private 只给测试与
 * 内网脚本用,开了它本内建就挡不住指向本机的请求。
 *
 * 代理:跟随 https_proxy / http_proxy(大小写都认),LUME_HTTP_PROXY 强制覆盖
 * —— 直连 api.github.com 在国内基本不可用,这不是可选功能。http 走绝对 URI
 * 的 GET,https 走 CONNECT 隧道再开 TLS。
 * 绕过:跟随 NO_PROXY / no_proxy(逗号/空格分隔,支持 .domain 后缀、* 通配、
 * 可选 :port),LUME_NO_PROXY 优先级最高且无论是否设了 LUME_HTTP_PROXY 都生效
 * —— 内网地址必须能绕过代理直连。
 *
 * TLS 依赖可选的 libssl(Makefile 用 pkg-config openssl 探测)。没装时
 * http_get 仍可用,但对 https:// 直接报 "needs libssl",不静默降明文。 */

#include "builtins_internal.h"
#include <ctype.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <strings.h>
#include <time.h>

#if defined(HAVE_OPENSSL)
/* err.h 必须和 ssl.h 一起在守卫内：握手失败要用 ERR_get_error 的码。
 * 原来它写在守卫之外，于是「探测失败就降级」并不成立，而是编译期直接
 * 找不到头文件——debian 里不装 libssl-dev/pkg-config 就整个编不过。 */
#include <openssl/ssl.h>
#include <openssl/err.h>
/* 2026-11-08: warmup 的内存 BIO pair 自握手已移除, x509/evp/rsa/bio
 * 四个头随之删掉 —— ssl.h 自带业务路径所需的 X509 / SSL_CTX 声明,
 * 且本文件已无任何 X509、EVP、BIO、RSA 系列调用(见 tls_attach)。
 * 注释里别写那些带星号的函数族缩写, 星号斜杠会提前闭合本块注释。 */
#else
/* 没装 libssl 时把 SSL 声明成不透明类型，Conn.ssl 那个字段才编译得过。
 * 这个构建里它恒为 NULL（tls_attach 走 #if 分支直接返回 1），
 * 下面所有 SSL_* 调用都由 #if defined(HAVE_OPENSSL) 剔除。 */
typedef struct ssl_st SSL;
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdlib.h> /* malloc/free/qsort ... */
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* opts.timeout 以秒为单位(脚本里写 30 表示 30 s),内部一律转毫秒。
 * 别把秒当毫秒用:那样 { timeout: 5 } 会在代理握手前就超时。 */
#define HTTP_DFLT_TIMEOUT_MS 10000L /* 与 fetch_url 的 10 s 窗口一致 */
#define HTTP_SEC_TO_MS(s)    ((long)((s) * 1000.0))
#define HTTP_TLS_TIMEOUT_MS  15000L /* 单次 TLS 握手的上限 */
/* 60s 曾把慢上游(构建统计刷新、重导出类任务)挡死在 502;放宽到 10 min,
 * 调用方仍可用 opts.timeout 收紧。与 lume-core 同款(80ac91a)。 */
#define HTTP_MAX_TIMEOUT_MS  600000L
#define HTTP_DFLT_MAX_BYTES  (16u * 1024u)
#define HTTP_MAX_MAX_BYTES   (8u << 20) /* 上限本身也要封顶 */
#define HTTP_MAX_REDIRECTS   5
#define HTTP_MAX_BODY_BYTES  (1u << 20) /* 请求体上限,与 fetch_url 的 16 KiB 读取上限同量级 */
#define HTTP_MAX_HEADER_SZ   (8u * 1024u)

/* ---- 调试打点:默认关 ----
 * 这三处 fprintf 是排查用输出。无条件写 stderr 的后果不是难看:lume 大多是
 * 长驻 server,一次 http 调用刷一行,调错一次就是几百行噪音,而且没人有理由
 * 在生产日志里存 connect 失败的 errno。要用就编译时给 -DLUME_HTTP_DEBUG
 * (= make CFLAGS_EXTRA='-DLUME_HTTP_DEBUG')。 */
#ifdef LUME_HTTP_DEBUG
#define HTTP_DBG(...) fprintf(stderr, "[http] " __VA_ARGS__)
#else
#define HTTP_DBG(...) ((void)0)
#endif

/* ---- 私有地址判定(SSRF 闸门的地基) ---- */

/* RFC1918 + 回环 + 链路本地 + CGNAT + 保留段。true = 不该从服务端主动打过去。 */
static bool ipv4_is_private(const unsigned char b[4]) {
    if (b[0] == 10) return true;                                  /* 10/8      */
    if (b[0] == 127) return true;                                 /* 127/8     */
    if (b[0] == 169 && b[1] == 254) return true;                  /* 链路本地/元数据 */
    if (b[0] == 172 && b[1] >= 16 && b[1] <= 31) return true;     /* 172.16/12 */
    if (b[0] == 192 && b[1] == 168) return true;                  /* 192.168/16 */
    if (b[0] == 100 && (b[1] & 0xc0) == 64) return true;          /* CGNAT 100.64/10 */
    if (b[0] == 192 && b[1] == 0 && b[2] == 0) return true;       /* IETF 协议预留 */
    if (b[0] == 198 && (b[1] & 0xfe) == 18) return true;          /* 198.18/15 */
    if ((b[0] & 0xf0) == 0xe0) return true;                       /* 组播 + 保留 */
    if (b[0] == 255 && b[1] == 255 && b[2] == 255 && b[3] == 255) return true;
    return false;
}

static bool ip_is_private(const char *ip) {
    struct in_addr a4;
    if (inet_pton(AF_INET, ip, &a4) == 1)
        return ipv4_is_private((const unsigned char *)&a4);
    struct in6_addr a6;
    if (inet_pton(AF_INET6, ip, &a6) == 1) {
        const unsigned char *p = (const unsigned char *)&a6;
        bool all_zero = true;
        for (int i = 0; i < 8; i++) if (p[i]) { all_zero = false; break; }
        if (all_zero) return true;                                /* ::        */
        if (p[0] == 0x00 && p[1] == 0x01) return true;            /* ::1       */
        if ((p[0] & 0xfe) == 0xfc) return true;                   /* fc00::/7 ULA */
        if ((p[0] & 0xfe) == 0xfe) return true;                   /* fe80::/10、ff00::/8 */
        /* IPv4-mapped (::ffff:10.0.0.1): 内嵌的四段才是真相。 */
        if (p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0 &&
            p[5] == 0xff && p[6] == 0xff)
            return ipv4_is_private(p + 12);
        return false;
    }
    return true; /* 认不出来的形式一律按危险处理(fail closed) */
}

/* 解析后逐个 IP 判;任一个命中私有即拒绝。 */
static bool host_resolves_private(const char *host) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_ADDRCONFIG;
    struct addrinfo *res = NULL;
    /* 解析失败 = 打不出去,直接放行(调用方会去连、连不上自然报错);
     * 拿到 0 条目同样放行(连不出去,不等于目标私有)——闸门只拦「私有」,
     * 不拦「不可达」,否则离线环境里所有公网请求都会被误杀成 SSRF。
     * service 必须给非空串:node=NULL 时 getaddrinfo 会 EAI_NONAME,
     * 而 host 常常是 IP 字面量(如代理 127.0.0.1),不能只当域名走。 */
    if (getaddrinfo(host, "0", &hints, &res) != 0 || !res) return false;
    bool hit = false;
    for (struct addrinfo *r = res; r; r = r->ai_next) {
        char buf[INET6_ADDRSTRLEN];
        if (!r->ai_addr) continue;
        if (r->ai_family == AF_INET) {
            hit = true;
            if (inet_ntop(AF_INET, &((struct sockaddr_in *)r->ai_addr)->sin_addr, buf,
                          sizeof buf))
                if (ip_is_private(buf)) { freeaddrinfo(res); return true; }
        } else if (r->ai_family == AF_INET6) {
            hit = true;
            if (inet_ntop(AF_INET6, &((struct sockaddr_in6 *)r->ai_addr)->sin6_addr, buf,
                          sizeof buf))
                if (ip_is_private(buf)) { freeaddrinfo(res); return true; }
        }
    }
    freeaddrinfo(res);
    /* 逐条都看过且都不私有 => 放行;只有一条地址都没拿到(极端情况)才拒。 */
    return !hit;
}

/* ---- URL 解析 ---- */

typedef struct {
    const char *host;   /* 指向 hostbuf */
    const char *path;   /* 指向原串,以 '/' 开头 */
    unsigned port;
    int https;
} Url;

static unsigned parse_port(const char *s, unsigned dflt) {
    if (!s || !*s) return dflt;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || v <= 0 || v > 65535) return 0;
    return (unsigned)v;
}

/* 0 成功,-1 不可解析。host 写进调用方的 hostbuf。 */
static int url_parse(const char *url, char *hostbuf, size_t hostsz, Url *u) {
    const char *rest;
    if (strncasecmp(url, "http://", 7) == 0)       { u->https = 0; u->port = 80;  rest = url + 7; }
    else if (strncasecmp(url, "https://", 8) == 0) { u->https = 1; u->port = 443; rest = url + 8; }
    else return -1;

    size_t seg = 0;
    while (rest[seg] && rest[seg] != '/' && rest[seg] != '?' && rest[seg] != '#') seg++;
    const char *auth = rest, *auth_end = rest + seg;
    for (const char *p = auth; p < auth_end; p++)
        if (*p == '@') { auth = p + 1; break; } /* 剥 userinfo */
    const size_t alen = (size_t)(auth_end - auth);
    u->path = auth_end;
    if (*u->path == '\0') u->path = "/"; /* 裸主机名 => 根路径 */

    if (auth[0] == '[') { /* IPv6 字面量:']' 之前都是 host */
        const char *cb = memchr(auth, ']', alen);
        if (!cb) return -1;
        size_t hlen = (size_t)(cb + 1 - auth);
        if (hlen == 0 || hlen >= hostsz) return -1;
        memcpy(hostbuf, auth, hlen);
        hostbuf[hlen] = '\0';
        u->host = hostbuf;
        if (cb[1] == ':') {
            u->port = parse_port(cb + 2, u->port);
            if (!u->port) return -1;
        }
        return 0;
    }
    size_t i = 0;
    while (i < alen && auth[i] != ':') i++;
    if (i == 0 || i >= hostsz) return -1;
    memcpy(hostbuf, auth, i);
    hostbuf[i] = '\0';
    u->host = hostbuf;
    if (i < alen) {
        u->port = parse_port(auth + i + 1, u->port);
        if (!u->port) return -1;
    }
    return 0;
}

static bool host_blocked(const char *host) {
    struct in_addr a4;
    struct in6_addr a6;
    if (inet_pton(AF_INET, host, &a4) == 1) return ip_is_private(host);
    if (inet_pton(AF_INET6, host, &a6) == 1) return ip_is_private(host);
    return host_resolves_private(host); /* 域名:解析后逐个判 */
}

/* 把 Location 解析成绝对 URL(只处理绝对 URL、"//host/x"、"/x" 三种);
 * 命中返回 1,其余返回 0(调用方据此报错,不做猜测式拼接)。 */
static int resolve_redirect(const char *base, const char *loc, char *out, size_t outsz) {
    if (strncasecmp(loc, "http://", 7) == 0 || strncasecmp(loc, "https://", 8) == 0) {
        size_t n = strlen(loc);
        if (n == 0 || n >= outsz) return 0;
        memcpy(out, loc, n + 1);
        return 1;
    }
    Url b;
    char host[512];
    if (url_parse(base, host, sizeof host, &b) != 0) return 0;
    const char *scheme = b.https ? "https:" : "http:";
    if (loc[0] == '/' && loc[1] == '/') { /* "//host/path" */
        const char *slash = strchr(loc + 2, '/');
        size_t hl = slash ? (size_t)(slash - loc) : strlen(loc);
        if (hl == 0 || strlen(scheme) + hl >= outsz) return 0;
        memcpy(out, scheme, strlen(scheme));
        memcpy(out + strlen(scheme), loc, hl);
        out[strlen(scheme) + hl] = '\0';
        return 1;
    }
    if (loc[0] == '/') { /* 只换路径:保住 scheme://host,别把 '//' 里的斜杠当分隔符 */
        /* 早先这里写的是 strchr(base, '/'),命中的是 "http://" 的第二个
         * 斜杠(下标 5),于是 blen=5、拼出 "http:/final" —— 结果任何
         * Location: /xxx 形式的重定向都解析不出来,静默变成一次失败。 */
        const char *slash = strstr(base, "//");
        if (!slash) return 0;
        const char *after = slash + 2;
        const char *host_end = strchr(after, '/');
        if (!host_end) host_end = base + strlen(base);
        size_t blen = (size_t)(host_end - base); /* "http://host" 的长度 */
        if (blen + strlen(loc) >= outsz) return 0;
        memcpy(out, base, blen);
        memcpy(out + blen, loc, strlen(loc) + 1);
        return 1;
    }
    return 0;
}

/* 释放并复位:只 free 不复位,下一跳/收尾时会再 free 一次(双重释放直接 abort)。 */
static void body_done(sbuf *b) {
    free(b->p);
    b->p = NULL; b->len = 0; b->cap = 0;
}

/* ---- 连接助手:非阻塞 fd + poll,整体 deadline ---- */

typedef struct {
    int fd;   /* 底层 socket;TLS 时它仍是真 fd */
    SSL *ssl; /* NULL => 明文 */
    char why[160]; /* 连接失败原因,给调用方拼错误信息 */
} Conn;

/* why 是 160B 的错误原因缓冲;外部 %s 参数(主机名、CONNECT 回复头)可能远长于
 * 它。经 va_list 转发后由 libc 负责 NUL 截断,gcc 无法静态推导参数长度,
 * 不再告 -Wformat-truncation。与 lume-core 的 set_why 保持同源。 */
static void set_why(char *why, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(why, cap, fmt, ap);
    va_end(ap);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static int wait_writable(int fd, long deadline) {
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0) return -2; /* timeout */
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        int r = poll(&p, 1, (int)(left < 500 ? left : 500));
        /* EINTR 是 poll 的常见返回(定时器/子进程信号):重算剩余时间继续等,
         * 别把它当成「连不上」。 */
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) continue;
        if (p.revents & (POLLERR | POLLNVAL)) return -1;
        if (p.revents & POLLOUT) return 0;
    }
}

static int wait_readable(int fd, long deadline) {
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0) return -2;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int r = poll(&p, 1, (int)(left < 500 ? left : 500));
        /* 同 wait_writable:EINTR 重来,不算超时。 */
        if (r < 0) { if (errno == EINTR) continue;
                     HTTP_DBG("wait_readable poll r=%d errno=%d (%s)\n", r, errno, strerror(errno));
                     return -1; }
        if (r == 0) continue;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
        if (p.revents & POLLIN) return 0;
    }
}

static int conn_write(Conn *c, const char *buf, size_t len, long deadline) {
    size_t off = 0;
    while (off < len) {
#if defined(HAVE_OPENSSL)
        if (c->ssl) {
            int w = SSL_write(c->ssl, buf + off, (int)(len - off));
            if (w < 0) {
                int e = SSL_get_error(c->ssl, w);
                if (e == SSL_ERROR_WANT_WRITE) { if (wait_writable(c->fd, deadline) != 0) return -2; continue; }
                if (e == SSL_ERROR_WANT_READ)  { if (wait_readable(c->fd, deadline) != 0) return -2; continue; }
                return -1;
            }
            if (w == 0) return -1;
            off += (size_t)w;
        } else
#endif
        {
            if (wait_writable(c->fd, deadline) != 0) return -2;
            ssize_t w = send(c->fd, buf + off, len - off, 0);
            if (w < 0) { if (errno == EINTR) continue; return -1; }
            if (w == 0) return -1;
            off += (size_t)w;
        }
    }
    return 0;
}

/* 读一次,got 为实际字节数(0 = EOF)。 */
static int conn_read_some(Conn *c, char *buf, size_t n, size_t *got, long deadline) {
    *got = 0;
    for (;;) {
#if defined(HAVE_OPENSSL)
        if (c->ssl) {
            int r = SSL_read(c->ssl, buf, (int)n);
            if (r > 0) { *got = (size_t)r; return 0; }
            int e = SSL_get_error(c->ssl, r);
            if (e == SSL_ERROR_WANT_READ)  { if (wait_readable(c->fd, deadline) != 0) return -2; continue; }
            if (e == SSL_ERROR_WANT_WRITE) { if (wait_writable(c->fd, deadline) != 0) return -2; continue; }
            return -1;
        }
#endif
        if (wait_readable(c->fd, deadline) != 0) return -2;
        ssize_t r = recv(c->fd, buf, n, 0);
        if (r > 0) { *got = (size_t)r; return 0; }
        if (r == 0) return 0; /* EOF */
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
        return -1;
    }
}

/* 读满 want 字节或 EOF;got 为已收到字节数。 */
static int conn_read_exact(Conn *c, char *buf, size_t want, size_t *got, long deadline) {
    size_t off = 0;
    *got = 0;
    while (off < want) {
        size_t g = 0;
        int r = conn_read_some(c, buf + off, want - off, &g, deadline);
        if (r != 0) return r;
        if (g == 0) break; /* EOF */
        off += g;
        *got = off;
    }
    return 0;
}

static void conn_close(Conn *c) {
#if defined(HAVE_OPENSSL)
    if (c->ssl) { SSL_free(c->ssl); c->ssl = NULL; }
#endif
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
}

#if defined(HAVE_OPENSSL)
/* 证书模式在 CTX 上只装配一次:VERIFY_PEER + 系统 CA 路径。
 * 不校验证书等于在 TLS 上再挖个坑 —— 谁都能做中间人。CA 缺失本来就该响,
 * 让 SSL_do_handshake 吵出来,而不是悄悄放行。 */
static SSL_CTX *g_ssl_ctx;
static int ssl_ctx_ready(void) {
    if (g_ssl_ctx) return 0;
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return -1;
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_AUTO_RETRY);
    SSL_CTX_set_default_verify_paths(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    g_ssl_ctx = ctx;
    return 0;
}

/* 预热: 在**fork 之前**(单线程阶段)把 TLS 上下文与 CA 路径准备好。
 *
 * 为什么必须显式预热 —— macOS 上的 fork 安全闸门:
 * Libcrypto 首次 SSL_CTX_new / set_default_verify_paths 时会摸到系统框架,
 * 顺带初始化 Objective-C 运行时(CFNetwork/Security 那条链)与若干后台线程。
 * 若这一步发生在 worker 里 —— 而 worker 本身就是父进程 fork 出来的 ——
 * 子进程再碰这些已经"半初始化"的框架, libobjc 会直接 abort:
 *   "+[NSString initialize] may have been in progress in another thread
 *    when fork() was called ... Crashing instead."
 * 表现是连接被对端掐断(RemoteDisconnected), 且只在**首次** HTTPS 时出现;
 * 纯 HTTP 因为不碰 TLS 而不受影响 —— 很迷惑。
 *
 * 服务端(prefork 模型)只要在 start_worker_pool() 之前调一次本函数,
 * 之后所有 worker 都继承一份初始化好的 CTX, 各进程独立使用自己的 fds。
 * 注意 fork 后**不能**复用父进程已建立的 SSL*(连接状态是进程私有的),
 * 但共享 CTX 是 OpenSSL 官方支持的用法 —— CTX 只放配置, 不放连接。 */
#endif  /* HAVE_OPENSSL (ssl_ctx_ready) */

/* 注意本函数在 #if 之外: 它是给服务端用的稳定入口, 无 libssl 的构建里也
 * 必须有符号(返回 1 = "没有可预热的东西"), 否则调用方要么反复写 #if,
 * 要么就得靠弱符号去猜。 */
/* 定义在下面; 真实 http_* 请求才走它们, 预热不再拨号、不碰 socket。 */
static int open_conn_impl(Url *u, const char *proxy, Conn *c, long deadline);
static int tls_attach(Conn *c, const char *sni_host, long deadline);

#if defined(HAVE_OPENSSL)
/* 一次性启动诊断。HTTP_DBG 是每次 http_* 调用都可能刷一行的高频开关(要
 * -DLUME_HTTP_DEBUG 才开); warmup 每进程只跑一次, 所以这一行默认输出,
 * 让 CI 日志能确认预热确实在 master 里跑过, 并看到 DNS prime 的返回码。 */
#define WARMUP_NOTE(...) fprintf(stderr, "[http] " __VA_ARGS__)
#endif

int lume_http_warmup(void) {
#if defined(HAVE_OPENSSL)
    /* 预热要在 fork 之前、单线程阶段把 macOS 延迟初始化的系统框架跑一遍,
     * 否则 worker 里首次触发时 libobjc 直接 abort:
     *   "+[NSString initialize] may have been in progress in another
     *    thread when fork() was called ... Crashing instead."
     *
     * 真正的根因(2026-11-07 macOS 实测, 11-08 GitHub runner 复验):
     * 进程**首次解析外部主机名**。4f 的纯 HTTP 控制路径用 127.0.0.1,
     * /probe 才是第一次解析外部名字; 只预热 localhost 仍崩 396 次
     * (走 /etc/hosts, 触发不到那条链), 只做一次外部名字解析即全绿。
     * 解析结果立即丢弃: 不连接、不产生 HTTPS 出站、不 fork/pthread,
     * 所以 /probe 仍是整个进程的首次 HTTPS, 4f 前提不变。
     *
     * 2026-11-07 一版还额外做了 RSA keygen + 自签证书 + 内存 BIO pair
     * 自握手, 当作「系统 CA 读取可能走 Keychain」这条假想路径的保险。
     * A/B 证明它不是修复的必要条件, 却让每次启动多花约 0.1s(ASan 下
     * 更明显)并申请一堆短命 OpenSSL 对象, 2026-11-08 移除; 那行
     * `local handshake` 日志也不再是验收条件。
     * LUME_TLS_WARMUP_PROBE 没有任何作用(4f 的 guard 留作护栏)。 */
    {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        /* IANA 保留域名: 只需要一次真实解析器初始化, 地址从不使用。
         * 不能换成 localhost —— 实测它不走这条初始化链。 */
        int gr = getaddrinfo("example.com", "443", &hints, &res);
        if (res) freeaddrinfo(res);
        WARMUP_NOTE("warmup: dns prime rc=%d\n", gr);
    }
    /* g_ssl_ctx 的惰性初始化也会碰系统框架; 业务首次 HTTPS 本来就要用它,
     * 提前在这里建好, 不让第一次落到 worker。失败时返回 -1, 让
     * framework.c 的调用方能打出诊断(预热本身永远不致命)。 */
    if (ssl_ctx_ready() != 0) return -1;
    return 0;                        /* 预热失败永远不致命 */
#else
    return 1;   /* 无 libssl 的构建: HTTPS 本来就不支持, 无需预热 */
#endif
}

/* 挂 TLS。返回 0 成功,1 = 本构建没有 libssl,-1 = 握手/证书失败。
 * SNI 必须设,否则证书校验拿不到对得上的名字。 */
/* deadline 是绝对时刻:等待函数都按「deadline - now_ms()」算剩余时间,
 * 传相对值(比如 15000)会立刻被判成超时。 */
static int tls_attach(Conn *c, const char *sni_host, long deadline) {
#if !defined(HAVE_OPENSSL)
    (void)c; (void)sni_host;
    return 1;
#else
    if (ssl_ctx_ready() != 0) return -1;
    SSL *ssl = SSL_new(g_ssl_ctx);
    if (!ssl) return -1;
    SSL_set_fd(ssl, c->fd);
    SSL_set_tlsext_host_name(ssl, sni_host);
    SSL_set_connect_state(ssl);
    for (;;) {
        int r = SSL_do_handshake(ssl);
        if (r == 1) break;
        /* 握手不能再超出整体 deadline,但也不让单步被掐死:取两者较小值。 */
        long left = deadline - now_ms();
        if (left <= 0) left = HTTP_TLS_TIMEOUT_MS;
        if (left > HTTP_TLS_TIMEOUT_MS) left = HTTP_TLS_TIMEOUT_MS;
        long step = now_ms() + left;
        int e = SSL_get_error(ssl, r);
        if (e == SSL_ERROR_WANT_READ)  { if (wait_readable(c->fd, step) != 0) { SSL_free(ssl); return -1; } continue; }
        if (e == SSL_ERROR_WANT_WRITE) { if (wait_writable(c->fd, step) != 0) { SSL_free(ssl); return -1; } continue; }
        { unsigned long le = ERR_get_error(); char es[256] = "";
          ERR_error_string(le, es);
          HTTP_DBG("tls handshake failed code=%d err=%lu (%s)\n", e, le, es); }        SSL_free(ssl);
        return -1;
    }
    c->ssl = ssl;
    return 0;
#endif
}

static int connect_with_deadline(int fd, const struct sockaddr *sa, socklen_t len,
                                 long deadline) {
    if (connect(fd, sa, len) == 0) return 0;
    if (errno != EINPROGRESS) return -1;
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        int r = poll(&p, 1, (int)(left < 500 ? left : 500));
        if (r < 0) return -1;
        if (r == 0) continue;
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0) return -1;
        if (soerr != 0) return -1;
        return 0;
    }
}

static const char *proxy_for(int https) {
    const char *p = getenv("LUME_HTTP_PROXY");
    if (!p || !p[0]) p = getenv(https ? "https_proxy" : "http_proxy");
    if (!p || !p[0]) p = getenv(https ? "HTTPS_PROXY" : "HTTP_PROXY");
    return p;
}

/* ---- NO_PROXY / no_proxy 绕过(与 curl/wget 同语义) ----
 * 命中即不走代理、直连目标。支持:
 *   - 域名后缀(.example.com 与 example.com 都匹配 www.example.com / example.com)
 *   - 精确主机 / 字面 IP(localhost、127.0.0.1)
 *   - 通配 * 表示全部绕过
 *   - 可选 :port 约束(http://h:8080 仅该端口命中时绕过;IPv6 字面量跳过端口判定)
 * 优先级: LUME_NO_PROXY > NO_PROXY > no_proxy。即便显式设了 LUME_HTTP_PROXY,
 * 命中 NO_PROXY 也强制直连 —— 内网地址绕过是安全诉求,不应被强制代理覆盖。 */

/* 单条 token 与 host 是否匹配。host 是 URL 解析后的裸主机(IPv6 带方括号)。 */
static bool no_proxy_match_host(const char *host, const char *tok) {
    if (!host || !tok || !*tok) return false;
    if (tok[0] == '*') return true;                       /* 通配:全部绕过 */
    const char *dom = tok;
    if (dom[0] == '.') dom++;                             /* 去前缀点,二者等价 */
    size_t hl = strlen(host), dl = strlen(dom);
    if (dl == 0 || hl < dl) return false;
    if (hl == dl) return strcmp(host, dom) == 0;          /* 精确 */
    /* 比域名长:必须 ".dom" 结尾,避免 ample.com 误中 example.com */
    if (host[hl - dl - 1] == '.' && strcmp(host + hl - dl, dom) == 0) return true;
    return false;
}

static bool proxy_should_bypass(const Url *u) {
    const char *np = getenv("LUME_NO_PROXY");
    if (!np || !np[0]) np = getenv("NO_PROXY");
    if (!np || !np[0]) np = getenv("no_proxy");
    if (!np || !np[0]) return false;
    char buf[1024];
    size_t n = strlen(np);
    if (n >= sizeof buf) n = sizeof buf - 1;   /* 测试规模内不会截到有意义处 */
    memcpy(buf, np, n);
    buf[n] = '\0';
    char *tok = strtok(buf, ", \t\r\n");
    while (tok) {
        size_t tl = strlen(tok);
        while (tl && (tok[tl - 1] == ' ' || tok[tl - 1] == '\t')) tok[--tl] = '\0';
        if (*tok) {
            /* 可选 :port;IPv6 字面量([..])跳过端口判定 */
            if (tok[0] != '[') {
                char *colon = strrchr(tok, ':');
                if (colon && colon != tok &&
                    strspn(colon + 1, "0123456789") == strlen(colon + 1)) {
                    *colon = '\0';
                    unsigned p = (unsigned)strtoul(colon + 1, NULL, 10);
                    if (no_proxy_match_host(u->host, tok) && p == u->port) return true;
                } else if (no_proxy_match_host(u->host, tok)) {
                    return true;
                }
            } else if (no_proxy_match_host(u->host, tok)) {
                return true;
            }
        }
        tok = strtok(NULL, ", \t\r\n");
    }
    return false;
}

/* 综合代理解析:命中 NO_PROXY 时强制直连(NULL),否则走 proxy_for。 */
static const char *effective_proxy(Url *u) {
    if (proxy_should_bypass(u)) return NULL;
    return proxy_for(u->https);
}

/* 连上(必要时先开 CONNECT 隧道)。返回 0 成功,1 = 需要 libssl,-1 = 连不上。 */
static int open_conn_impl(Url *u, const char *proxy, Conn *c, long deadline) {
    c->fd = -1;
    c->ssl = NULL;

    const char *chost = u->host;
    /* phost 必须活到函数结束:chost 会指向它,而 getaddrinfo / 失败原因 /
     * CONNECT 出错分支全都在下面的 if 块之外使用 chost。把缓冲留在块内
     * 就是出作用域后读栈(GCC -Wdangling-pointer 会报),不是无害告警。 */
    char phost[512];
    unsigned cport = u->port;
    int via_proxy = 0;
    if (proxy && proxy[0]) {
        /* 代理可能写成 host:port 或 http://host:port */
        const char *p = proxy;
        if (strncasecmp(proxy, "http://", 7) == 0) p = proxy + 7;
        else if (strncasecmp(proxy, "https://", 8) == 0) p = proxy + 8;
        snprintf(phost, sizeof phost, "%s", p);
        char *colon = strchr(phost, ':');
        if (colon) {
            *colon = '\0';
            unsigned q = parse_port(colon + 1, 8080);
            if (q) cport = q;
        }
        chost = phost;
        if (!cport) cport = 8080;
        via_proxy = 1;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    /* service 必须给真实端口号:① node=NULL 时 service 也不能为空,否则 IP
     * 字面量(如代理 127.0.0.1)会 EAI_NONAME;② 若图省事填 "0",getaddrinfo
     * 返回的 sockaddr 里 sin_port 就是 0,connect 到端口 0 直接 EADDRNOTAVAIL。 */
    char portbuf[16];
    snprintf(portbuf, sizeof portbuf, "%u", cport);
    if (getaddrinfo(chost, portbuf, &hints, &res) != 0) {
        set_why(c->why, sizeof c->why, "name lookup failed for %s", chost);
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *r = res; r; r = r->ai_next) {
        fd = socket(r->ai_family, SOCK_STREAM, 0);
        if (fd < 0) { fd = -1; continue; }
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        if (connect_with_deadline(fd, r->ai_addr, r->ai_addrlen, deadline) != 0) {
            HTTP_DBG("connect(%s) errno=%d %s\n", chost, errno, strerror(errno));
            close(fd);
            fd = -1;
            continue;
        }
        break;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        /* 带出原因:否则「连不上」永远只剩一句没信息的 cannot reach。 */
        set_why(c->why, sizeof c->why, "%s", strerror(errno));
        return -1;
    }
    c->fd = fd;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    if (via_proxy && u->https) {
        /* CONNECT 隧道:读头部直到 \r\n\r\n,2xx/3xx 才算开成。 */
        char req[1024];
        int n = snprintf(req, sizeof req,
                         "CONNECT %s:%u HTTP/1.1\r\nHost: %s:%u\r\n\r\n",
                         u->host, u->port, u->host, u->port);
        if (n < 0 || (size_t)n >= sizeof req) { conn_close(c); return -1; }
        if (conn_write(c, req, (size_t)n, deadline) != 0) {
            set_why(c->why, sizeof c->why, "proxy %s:%u unreachable for CONNECT", chost, cport);
            conn_close(c); return -1;
        }
        char hdr[2048];
        size_t off = 0, got = 0;
        for (;;) {
            if (conn_read_exact(c, hdr + off, 1, &got, deadline) != 0) {
                set_why(c->why, sizeof c->why, "proxy %s:%u sent no CONNECT reply", chost, cport);
                conn_close(c); return -1;
            }
            off += got;
            if (off >= 4 && memcmp(hdr + off - 4, "\r\n\r\n", 4) == 0) break;
            if (off + 1 >= sizeof hdr) {
                hdr[sizeof hdr - 1] = '\0';
                set_why(c->why, sizeof c->why, "proxy CONNECT reply: %s", hdr);
                conn_close(c); return -1;
            }
        }
        /* 代理回 407/403 时不能当成隧道建好往下走。
         * 不能硬编码状态码下标:状态行 "HTTP/1.1 200 OK" 里状态码第一位在
         * 下标 8(HTTP/ 占 0..4,'1' 5,'.' 6,' ' 7);定位第一个空格后取三位
         * 数字,顺带兼容 HTTP/1.0 与多余空格。 */
        int rc = 0;
        const char *sp = strstr(hdr, "HTTP/");
        if (sp && (sp = strchr(sp, ' ')) != NULL &&
            isdigit((unsigned char)sp[1]) && isdigit((unsigned char)sp[2]) &&
            isdigit((unsigned char)sp[3]))
            rc = (sp[1] - '0') * 100 + (sp[2] - '0') * 10 + (sp[3] - '0');
        if (rc < 200 || rc > 399) {
            hdr[off < sizeof hdr ? off : sizeof hdr - 1] = '\0';
            set_why(c->why, sizeof c->why, "proxy refused CONNECT (%d): %s", rc, hdr);
            conn_close(c); return -1;
        }
    }
    if (u->https) {
        int r = tls_attach(c, u->host, deadline);
        if (r == 1) { conn_close(c); return 1; }
        if (r != 0) {
            if (!c->why[0]) set_why(c->why, sizeof c->why, "TLS handshake failed");
            conn_close(c); return -1;
        }
    }
    return 0;
}

/* 代理失败时自动回退直连。代理进程挂了、节点失效、CONNECT 被 RST 等
 * 场景下,http_get/put/delete 不再干等满超时才报错——先直连重试一次。
 * 直连本身不稳时保留直连的错误(比代理原因更贴近实际)。 */
static int open_conn(Url *u, const char *proxy, Conn *c, long deadline) {
    if (!proxy || !proxy[0]) return open_conn_impl(u, NULL, c, deadline);
    int r = open_conn_impl(u, proxy, c, deadline);
    if (r == 0 || r == 1) return r; /* 成功;1 = 缺 libssl,直连也无意义 */
    char why_bak[256];
    snprintf(why_bak, sizeof why_bak, "%s", c->why[0] ? c->why : "proxy connect failed");
    conn_close(c);
    HTTP_DBG("http: proxy failed (%s), retrying direct\n", why_bak);
    if (open_conn_impl(u, NULL, c, deadline) == 0) return 0;
    set_why(c->why, sizeof c->why, "proxy (%s) then direct failed", why_bak);
    return -1;
}

/* ---- 请求报文 ---- */

/* Host 头:默认端口不带 ':port';IPv6 字面量要加方括号。 */
static void append_host_header(sbuf *b, Url *u) {
    char host[600];
    unsigned dflt = u->https ? 443u : 80u;
    if (strchr(u->host, ':'))
        snprintf(host, sizeof host, "[%s]:%u", u->host, u->port);
    else if (u->port != dflt)
        snprintf(host, sizeof host, "%s:%u", u->host, u->port);
    else
        snprintf(host, sizeof host, "%s", u->host);
    sb_str(b, "Host: ");
    sb_str(b, host);
    sb_str(b, "\r\n");
}

/* headers 里有没有这个头(忽略大小写)。 */
static bool hdrs_has(Obj *hdrs, const char *key) {
    if (!hdrs || hdrs->type != OBJ_MAP) return false;
    for (int i = 0; i < hdrs->as.map.count; i++) {
        const char *k = hdrs->as.map.keys[i];
        if (k && k[0] && strcasecmp(k, key) == 0) return true;
    }
    return false;
}

/* 拼一个请求报文。method 是 "GET"/"POST"/… ,body 是带 body 的方法的请求体
 * (GET/DELETE 传 NULL)。skip_hdr 用来在降级成 GET 之后挡掉
 * Content-Length —— 留着一个说「后面还有 N 字节」的头而实际不发,服务端会
 * 一直读到超时。 */
static int build_request(sbuf *b, Url *u, const char *proxy, Obj *hdrs,
                         const char *method, sbuf *body, const char *skip_hdr) {
    int via_proxy = (proxy && proxy[0] && !u->https) ? 1 : 0;
    if (via_proxy) { sb_str(b, method); sb_str(b, " "); sb_str(b, "http://"); sb_str(b, u->host); sb_str(b, u->path); }
    else           { sb_str(b, method); sb_str(b, " "); sb_str(b, u->path); }
    sb_str(b, " HTTP/1.1\r\n");

    append_host_header(b, u);
    sb_str(b, "User-Agent: lume-http/0.1\r\n");
    sb_str(b, "Accept: */*\r\n");
    /* 本实现不做解压,明确要 identity:否则中间代理(或服务端)回 gzip,
     * body 里就是一串二进制,脚本侧拿到的是乱码而非内容。 */
    sb_str(b, "Accept-Encoding: identity\r\n");
    sb_str(b, "Connection: close\r\n"); /* 无 keep-alive:响应读完即收工 */
    /* 带 body 的方法必须带 Content-Length:靠 Connection: close 结尾收尾的
     * 隐式长度对 POST/PUT/PATCH 不成立,服务端会当请求还没发完。
     * 但用户自己在 headers 里给了就别再补一个 —— 报文里出现两个
     * Content-Length 是请求走私的经典诱饵,合规的客户端只会报错。 */
    if (body && body->len > 0 && !hdrs_has(hdrs, "Content-Length")) {
        char cl[64];
        int n = snprintf(cl, sizeof cl, "Content-Length: %zu\r\n", body->len);
        if (n > 0 && (size_t)n < sizeof cl) sb_mem(b, cl, (size_t)n);
    }

    if (hdrs && hdrs->type == OBJ_MAP) {
        for (int i = 0; i < hdrs->as.map.count; i++) {
            const char *k = hdrs->as.map.keys[i];
            if (!k || !k[0]) continue;
            if (skip_hdr && strcasecmp(k, skip_hdr) == 0) continue;
            Value v = hdrs->as.map.vals[i];
            char line[1024];
            if (IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING) {
                int n = snprintf(line, sizeof line, "%s: %s\r\n", k, obj_string(AS_OBJ(v)));
                if (n > 0 && (size_t)n < sizeof line) sb_mem(b, line, (size_t)n);
            } else if (IS_NUM(v)) {
                int n = snprintf(line, sizeof line, "%s: %g\r\n", k, AS_NUM(v));
                if (n > 0 && (size_t)n < sizeof line) sb_mem(b, line, (size_t)n);
            } else if (IS_BOOL(v)) {
                int n = snprintf(line, sizeof line, "%s: %s\r\n", k, AS_BOOL(v) ? "true" : "false");
                if (n > 0 && (size_t)n < sizeof line) sb_mem(b, line, (size_t)n);
            }
        }
    }
    sb_str(b, "\r\n");
    /* body 跟在空行之后 —— 顺序错了就是「头部里混着正文」。 */
    if (body && body->len > 0) sb_mem(b, body->p, body->len);
    return b->oom ? -1 : 0;
}

/* ---- 响应读取 ---- */

/* 读头部到 \r\n\r\n 为止,解析状态码。返回 0 成功,-1 失败,-2 超时。 */
static int read_head(Conn *c, char *hdr, size_t hdrsz, int *status, long deadline) {
    size_t off = 0, got = 0;
    for (;;) {
        if (conn_read_exact(c, hdr + off, 1, &got, deadline) != 0) return -2;
        off += got;
        if (off >= 4 && memcmp(hdr + off - 4, "\r\n\r\n", 4) == 0) break;
        if (off + 1 >= hdrsz) return -1; /* 头太大:当作畸形响应 */
    }
    /* 状态行 "HTTP/1.1 200 OK":'HTTP/' 占 0..4,'1' 5,'.' 6,'1' 7,' ' 8,
     * 状态码第一位在下标 9 —— atoi 会自动吃到末尾空白,直接整段解析即可。 */
    if (isdigit((unsigned char)hdr[9])) *status = atoi(hdr + 9);
    else *status = 0;
    return 0;
}

static bool head_has(const char *hdr, const char *key) {
    return strncasecmp(hdr, key, strlen(key)) == 0;
}

/* 按 Content-Length / chunked / EOF 三种方式读 body,总计不超过 max_bytes。 */
static int read_body(Conn *c, sbuf *b, size_t max_bytes, const char *hdr,
                     long deadline) {
    const char *cl = strstr(hdr, "Content-Length:");
    if (cl) {
        cl += strlen("Content-Length:");
        while (*cl == ' ' || *cl == '\t') cl++;
        long long want = strtoll(cl, NULL, 10);
        if (want > 0) {
            if ((size_t)want > max_bytes) want = (long long)max_bytes;
            char *chunk = malloc((size_t)want + 1);
            if (!chunk) return -1;
            size_t got = 0;
            int r = conn_read_exact(c, chunk, (size_t)want, &got, deadline);
            (void)got;
            if (r == 0) sb_mem(b, chunk, (size_t)want);
            free(chunk);
            return r;
        }
        return 0;
    }
    if (strstr(hdr, "Transfer-Encoding:") && strstr(hdr, "chunked")) {
        /* 逐块:行数 + 十六进制长度 + 数据 + CRLF,遇到 0 长度结束。 */
        for (;;) {
            char line[256];
            size_t n = 0, got = 0;
            for (; n + 1 < sizeof line;) {
                if (conn_read_exact(c, line + n, 1, &got, deadline) != 0) return -2;
                if (got == 0) return -1;
                n += got;
                if (line[n - 1] == '\n') break;
            }
            line[n > 0 ? n - 1 : 0] = '\0';
            long len = strtol(line, NULL, 16); /* hex */
            if (len <= 0) return 0;
            if (b->len + (size_t)len > max_bytes) return 0;
            char *chunk = malloc((size_t)len);
            if (!chunk) return -1;
            size_t g = 0;
            int r = conn_read_exact(c, chunk, (size_t)len, &g, deadline);
            if (r == 0) sb_mem(b, chunk, g);
            free(chunk);
            if (r != 0) return r;
            char crlf[2];
            size_t g2 = 0;
            conn_read_exact(c, crlf, 2, &g2, deadline); /* 吃掉 CRLF */
        }
    }
    /* 没有 Content-Length:读到 EOF 为止(Connection: close 的常规响应)。 */
    for (;;) {
        char buf[16384];
        size_t g = 0;
        int r = conn_read_some(c, buf, sizeof buf, &g, deadline);
        if (r != 0) return r;
        if (g == 0) return 0;
        if (b->len + g > max_bytes) { sb_mem(b, buf, max_bytes - b->len); return 0; }
        sb_mem(b, buf, g);
    }
}

/* ---- 流式转发（供 bridge.c 的 proxy_stream 信封使用）----
 * 与 http_call 的区别：不缓冲整响应体，读一块写一块到 out_fd。用于 DSL 的
 * { proxy_stream: {...} } —— 把上游 SSE / 大响应原样流式转给客户端。
 * 不跟随重定向（3xx 连同 Location 原样转发给客户端，由客户端处理）。
 * 返回：body 字节数；<0 表示失败。 */

/* ---- 流拦截（on_chunk）----
 * 把上游读到的每一块先交给 DSL 的 on_chunk 函数改写（可解析 SSE 计费、或做
 * Anthropic→OpenAI 逐帧转换），再 write 给客户端。vm/fn 任一为空 = 纯透传。
 * 调用约定（来自 bridge.c proxy_stream_flush 的根住）：进入时 fn 已由调用方
 * vm_push 到栈上，因此本函数内再压/弹的参数都是安全的。
 * 返回：写出的字节数；0 = 客户端断开；-1 = DSL 出错（中止流）。 */
static long stream_write_chunk(VM *vm, Value fn, int out_fd,
                               const char *buf, size_t len) {
    const char *wb = buf;
    size_t wl = len;
    if (vm && !IS_NULL(fn)) {
        Value chunk = make_string(vm, buf, len); /* fn 已在栈上，分配安全 */
        vm_push(vm, fn);
        vm_push(vm, chunk);
        call_function(vm, fn, 1); /* [fn, chunk] → [result] */
        if (vm->error) {
            vm_pop(vm); /* 弹掉错误 null */
            return -1;
        }
        Value r = vm_peek(vm, 0);
        if (IS_OBJ(r) && AS_OBJ(r)->type == OBJ_STRING) {
            wb = obj_string(AS_OBJ(r));
            wl = obj_string_len(AS_OBJ(r));
        }
    }
    ssize_t w = write(out_fd, wb, wl);
    if (vm && !IS_NULL(fn)) vm_pop(vm); /* 弹掉回调结果（改写串 / null 透传） */
    return (long)w;
}

/* 按 Content-Length / chunked / EOF 逐块读上游 body 并 write(out_fd)。 */
static long relay_body(Conn *c, const char *hdr, int out_fd, long deadline,
                       VM *hook_vm, Value hook_fn, int *failed, int *client_gone) {
    long sent = 0;
    *failed = 0;
    *client_gone = 0;
    const char *cl = strstr(hdr, "Content-Length:");
    if (cl) {
        cl += strlen("Content-Length:");
        while (*cl == ' ' || *cl == '\t') cl++;
        long long want = strtoll(cl, NULL, 10);
        if (want > 0) {
            char buf[16384];
            size_t remaining = (size_t)want;
            while (remaining > 0) {
                size_t chunk = remaining < sizeof buf ? remaining : sizeof buf;
                size_t got = 0;
                if (conn_read_exact(c, buf, chunk, &got, deadline) != 0 || got == 0) {
                    *failed = 1;   /* 上游提前 EOF / 超时，Content-Length 未读满 */
                    break;
                }
                long w = stream_write_chunk(hook_vm, hook_fn, out_fd, buf, got);
                if (w <= 0) { *client_gone = 1; break; } /* 客户端断开 / DSL 出错 */
                sent += w;
                remaining -= got;
            }
        }
        return sent;
    }
    if (strstr(hdr, "Transfer-Encoding:") && strstr(hdr, "chunked")) {
        for (;;) {
            char line[256]; size_t n = 0, got = 0;
            for (; n + 1 < sizeof line;) {
                if (conn_read_exact(c, line + n, 1, &got, deadline) != 0) return sent;
                if (got == 0) return sent;
                n += got;
                if (line[n - 1] == '\n') break;
            }
            line[n > 0 ? n - 1 : 0] = '\0';
            long len = strtol(line, NULL, 16); /* 十六进制块长 */
            if (len <= 0) return sent;          /* 0 长度块结束 */
            char *chunk = malloc((size_t)len);
            if (!chunk) return sent;
            size_t g = 0;
            int rrc = conn_read_exact(c, chunk, (size_t)len, &g, deadline);
            if (rrc != 0 || g != (size_t)len) {
                free(chunk); *failed = 1; return sent; /* 上游断流/短块 */
            }
            long w = stream_write_chunk(hook_vm, hook_fn, out_fd, chunk, g);
            if (w <= 0) { free(chunk); *client_gone = 1; return sent; }
            sent += w;
            free(chunk);
            char crlf[2]; size_t g2 = 0;
            if (conn_read_exact(c, crlf, 2, &g2, deadline) != 0 || g2 != 2) {
                *failed = 1; return sent;
            }
        }
    }
    /* 无 Content-Length：读到 EOF（Connection: close 的常规响应）。 */
    char buf[16384];
    for (;;) {
        size_t g = 0;
        int r = conn_read_some(c, buf, sizeof buf, &g, deadline);
        if (r != 0) { *failed = 1; return sent; } /* 超时/读错误，不是正常 EOF */
        if (g == 0) return sent;                  /* 无长度响应的正常 EOF */
        long w = stream_write_chunk(hook_vm, hook_fn, out_fd, buf, g);
        if (w <= 0) { *client_gone = 1; return sent; }
        sent += w;
    }
}

/* 写响应状态行 + 透传 Content-Type + 安全头。返回写出的字节数（0 = 失败）。 */
static long relay_write_head(int status, const char *hdr, int out_fd) {
    char reason[96] = "OK";
    const char *sp1 = strchr(hdr, ' ');
    const char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    const char *cr = sp2 ? strpbrk(sp2 + 1, "\r\n") : NULL;
    if (sp2 && cr && cr > sp2 + 1) {
        size_t rl = (size_t)(cr - (sp2 + 1));
        if (rl >= sizeof reason) rl = sizeof reason - 1;
        memcpy(reason, sp2 + 1, rl); reason[rl] = '\0';
    }
    char ctype[256] = "application/octet-stream";
    const char *ct = strstr(hdr, "Content-Type:");
    if (ct) {
        ct += strlen("Content-Type:");
        while (*ct == ' ' || *ct == '\t') ct++;
        const char *ce = strpbrk(ct, "\r\n");
        if (ce) {
            size_t cl = (size_t)(ce - ct);
            if (cl >= sizeof ctype) cl = sizeof ctype - 1;
            memcpy(ctype, ct, cl); ctype[cl] = '\0';
        }
    }
    char head[512];
    int hn = snprintf(head, sizeof head,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Cache-Control: no-cache\r\n"
        "X-Accel-Buffering: no\r\n"
        "Connection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "\r\n",
        status, reason, ctype);
    if (hn <= 0 || (size_t)hn >= sizeof head) return 0;
    return write(out_fd, head, (size_t)hn) == hn ? (long)hn : 0;
}

/* 响应头是否 SSE：只有 SSE 才能在已写出的响应体后面补一个合法错误帧。
 * 非 SSE（JSON/二进制）一旦写出就不能再追加结构，只能直接断开。 */
static int relay_is_sse(const char *hdr) {
    const char *ct = strstr(hdr, "Content-Type:");
    if (!ct) return 0;
    ct += strlen("Content-Type:");
    while (*ct == ' ' || *ct == '\t') ct++;
    return strstr(ct, "text/event-stream") != NULL;
}

/* 上游在响应头之后断流/超时：补一个 OpenAI 兼容的 data 错误帧，避免客户端
 * 只看到半截回答却不知道发生了错误。只写一次，失败也不影响关闭连接。 */
static void relay_write_stream_error(const char *hdr, int out_fd) {
    if (!relay_is_sse(hdr)) return;
    static const char err[] =
        "data: {\"error\":{\"message\":\"upstream stream interrupted\","
        "\"type\":\"upstream_stream_error\",\"code\":\"upstream_interrupted\"}}\n\n";
    ssize_t wr = write(out_fd, err, sizeof err - 1);
    (void)wr;
}

/* 上游状态是否值得换下一个候选重试。只在**还没向客户端写响应头**时使用：
 * 4xx 里的 400/404 是请求或路由问题，换 provider 也不会变好；401/402/403
 * 是凭据/额度问题，429 是限流，5xx 是上游故障——这些都应该切走。 */
static int stream_status_retryable(int status) {
    return status == 401 || status == 402 || status == 403 || status == 408 ||
           status == 429 || status >= 500;
}

/* 通知 DSL：{on_attempt(id, status)}。status=0 表示连接/读头失败。
 * 回调出错不能污染整个请求：健康上报失败就清掉错误继续流。 */
static void notify_attempt(VM *vm, Value fn, const char *id, int status) {
    if (!vm || IS_NULL(fn)) return;
    vm_push(vm, fn);
    const char *sid = id ? id : "";
    vm_push(vm, make_string(vm, sid, strlen(sid)));
    vm_push(vm, val_int(status));
    call_function(vm, fn, 2);
    vm_pop(vm); /* 回调结果（出错时是 null） */
    if (vm->error) {
        vm->error = false;
        vm->error_msg[0] = '\0';
    }
}

/* 尝试一个上游。allow_retry=1 时，连接失败或可重试状态码会只关闭连接、
 * 不写客户端，由调用方换下一个候选；否则原样把状态写出去。
 * status_out 始终回填已读到的状态（连接失败为 0），retry_out 表示可换。 */
static long relay_target(const LumeRelayTarget *t, int allow_private,
                         long head_deadline, long body_deadline, size_t max_bytes,
                         int out_fd, VM *hook_vm, Value hook_fn, Value on_attempt,
                         int allow_retry, int *status_out, int *retry_out) {
    *status_out = 0;
    *retry_out = 0;
    (void)max_bytes; /* 流式转发不截断；上限由连接超时兜底 */
    if (!t || !t->url || !t->url[0]) {
        notify_attempt(hook_vm, on_attempt, t ? t->id : NULL, 0);
        if (allow_retry) *retry_out = 1;
        return -1;
    }
    char cur[1024]; snprintf(cur, sizeof cur, "%s", t->url);
    char hostbuf[512];
    char hdr[HTTP_MAX_HEADER_SZ];
    int status = 0;
    sbuf req_body = {0};
    if (t->body && t->body_len > 0) {
        req_body.p = (char *)t->body;
        req_body.len = t->body_len;
        req_body.cap = t->body_len;
    }

    Url u; memset(&u, 0, sizeof u);
    if (url_parse(cur, hostbuf, sizeof hostbuf, &u) != 0) {
        notify_attempt(hook_vm, on_attempt, t->id, 0);
        if (allow_retry) *retry_out = 1;
        return -2;
    }
    if (!allow_private && host_blocked(u.host)) {
        notify_attempt(hook_vm, on_attempt, t->id, 0);
        if (allow_retry) *retry_out = 1;
        return -3;
    }
    Conn c = { -1, NULL, { 0 } };
    const char *px = effective_proxy(&u);
    int rc = open_conn(&u, px, &c, head_deadline);
    if (rc != 0) {
        conn_close(&c);
        notify_attempt(hook_vm, on_attempt, t->id, 0);
        if (allow_retry) *retry_out = 1;
        return -4;
    }
    sbuf req = {0};
    int brc = build_request(&req, &u, px, t->headers,
                            t->method[0] ? t->method : "GET", &req_body, NULL);
    if (brc == 0) brc = conn_write(&c, req.p, req.len, head_deadline);
    free(req.p);
    if (brc != 0) {
        conn_close(&c);
        notify_attempt(hook_vm, on_attempt, t->id, 0);
        if (allow_retry) *retry_out = 1;
        return -5;
    }
    memset(hdr, 0, sizeof hdr);
    int rrc = read_head(&c, hdr, sizeof hdr, &status, head_deadline);
    if (rrc != 0) {
        conn_close(&c);
        notify_attempt(hook_vm, on_attempt, t->id, 0);
        if (allow_retry) *retry_out = 1;
        return -6;
    }
    *status_out = status;
    notify_attempt(hook_vm, on_attempt, t->id, status);
    if (allow_retry && stream_status_retryable(status)) {
        conn_close(&c);
        *retry_out = 1;
        return -8;
    }
    long hw = relay_write_head(status, hdr, out_fd);
    if (hw <= 0) { conn_close(&c); return -7; } /* 客户端断开 */
    int body_failed = 0, client_gone = 0;
    long sent = relay_body(&c, hdr, out_fd, body_deadline, hook_vm, hook_fn,
                           &body_failed, &client_gone);
    conn_close(&c);
    if (body_failed && !client_gone) {
        relay_write_stream_error(hdr, out_fd);
        /* 响应头已写出，但上游 body 中途失败：补记一次失败，让坏 provider
         * 在后续请求里进入冷却。客户端主动断开的不能算上游失败。 */
        notify_attempt(hook_vm, on_attempt, t->id, 0);
    }
    return sent;
}

/* 单上游兼容入口：语义与旧版一致（不重试，429 也原样写给客户端）。 */
long lume_http_relay(const char *url0, Obj *hdrs, const char *method,
                     const char *body, size_t body_len,
                     int allow_private, long timeout_ms, size_t max_bytes,
                     int out_fd, VM *hook_vm, Value hook_fn) {
    LumeRelayTarget t;
    memset(&t, 0, sizeof t);
    t.url = url0;
    snprintf(t.method, sizeof t.method, "%s", method ? method : "GET");
    t.headers = hdrs;
    t.body = body;
    t.body_len = body_len;
    int status = 0, retry = 0;
    long deadline = now_ms() + timeout_ms;
    return relay_target(&t, allow_private, deadline, deadline, max_bytes,
                        out_fd, hook_vm, hook_fn, val_null(), 0, &status, &retry);
}

/* 多候选入口：在写客户端响应头之前逐个尝试，首个不可重试的状态胜出。
 * 全部候选都失败时写一个 502 JSON，避免客户端收到空 200。 */
long lume_http_relay_multi(const LumeRelayTarget *targets, int ntargets,
                           int allow_private, long timeout_ms, size_t max_bytes,
                           int out_fd, VM *hook_vm, Value hook_fn,
                           Value on_attempt) {
    if (!targets || ntargets <= 0) return -1;
    long deadline = now_ms() + timeout_ms;   /* 所有候选共享总预算 */
    for (int i = 0; i < ntargets; i++) {
        /* 首字节前也要给后面的候选留时间：否则一个挂住的候选会耗尽总预算，
         * 备候选根本没机会被尝试。按剩余候选均分，单次至少 2s；只有“后面
         * 还有候选”时才封顶 60s（生产首字节样本最大 35.8s，30s 会误杀正常
         * 慢模型；单候选/最后候选直接拿剩余全部预算）。响应头一旦读到就换
         * 成总 deadline，长流不会被这个份额截断。 */
        long now = now_ms();
        long remaining = deadline - now;
        if (remaining <= 0) break;
        long share = remaining / (long)(ntargets - i);
        if (share < 2000) share = 2000;
        if (ntargets - i > 1 && share > 60000) share = 60000;
        if (share > remaining) share = remaining;
        int status = 0, retry = 0;
        long sent = relay_target(&targets[i], allow_private, now + share, deadline,
                                 max_bytes, out_fd, hook_vm, hook_fn, on_attempt,
                                 1, &status, &retry);
        if (!retry) return sent;
        if (now_ms() >= deadline) break;
    }
    static const char msg[] = "{\"error\":\"all upstream candidates failed\",\"error_type\":\"upstream_exhausted\"}";
    char head[256];
    int hn = snprintf(head, sizeof head,
        "HTTP/1.1 502 Bad Gateway\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-cache\r\n"
        "Connection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "\r\n", strlen(msg));
    if (hn <= 0 || (size_t)hn >= sizeof head) return 0;
    ssize_t hw = write(out_fd, head, (size_t)hn);
    if (hw <= 0) return 0;
    ssize_t bw = write(out_fd, msg, strlen(msg));
    return (long)(hw + (bw > 0 ? bw : 0));
}

/* ---- 内建 ---- */

/* 五个谓词共用一份实现。复制五遍只会让「哪天补一条 307 的语义」这类改动
 * 漏掉其中四个 —— curl 的坑几乎都长在报文拼装上。
 *   name          脚本里看到的名字,也用作错误前缀
 *   method        HTTP 方法
 *   carries_body  是否读 opts.body(GET/DELETE 不给,传了也当没传) */
static void http_call(VM *vm, int argc, Value *args, Value *out,
                      const char *name, const char *method, int carries_body) {
    if (vm->no_net) {
        vm_set_error(vm, "%s(): network access is disabled in this run "
                         "(--no-net / LUME_NO_NET=1)", name);
        return;
    }
    if (argc < 1) { vm_set_error(vm, "%s() needs a url", name); return; }
    const char *url0 = NULL;
    if (!arg_string(vm, args[0], &url0)) return;

    long timeout_ms = HTTP_DFLT_TIMEOUT_MS;
    size_t max_bytes = HTTP_DFLT_MAX_BYTES;
    int allow_private = 0;
    Obj *hdrs = NULL;
    sbuf body = {0}; /* 请求体;GET/DELETE 恒为空 */
    if (argc >= 2 && IS_OBJ(args[1]) && AS_OBJ(args[1])->type == OBJ_MAP) {
        Obj *o = AS_OBJ(args[1]);
        int f = 0;
        Value v;
        /* timeout 单位是秒;60 s 封顶。 */
        v = map_get(vm, o, "timeout", &f);       if (f && IS_NUM(v)) { double d = AS_NUM(v); if (d > 0) timeout_ms = HTTP_SEC_TO_MS(d) < HTTP_MAX_TIMEOUT_MS ? HTTP_SEC_TO_MS(d) : HTTP_MAX_TIMEOUT_MS; }
        v = map_get(vm, o, "max_bytes", &f);     if (f && IS_NUM(v)) { double d = AS_NUM(v); if (d > 0) max_bytes = (size_t)(d < (double)HTTP_MAX_MAX_BYTES ? d : (double)HTTP_MAX_MAX_BYTES); }
        v = map_get(vm, o, "allow_private", &f); if (f && IS_BOOL(v)) allow_private = AS_BOOL(v) ? 1 : 0;
        v = map_get(vm, o, "headers", &f);
        if (f && IS_OBJ(v) && AS_OBJ(v)->type == OBJ_MAP) hdrs = AS_OBJ(v);
        if (carries_body) {
            v = map_get(vm, o, "body", &f);
            if (f && IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING) {
                Obj *s = AS_OBJ(v);
                size_t n = s->as.str.len;
                if (n > HTTP_MAX_BODY_BYTES) {
                    vm_set_error(vm, "%s(): body too large (%zu bytes, cap %u)",
                                 name, n, (unsigned)HTTP_MAX_BODY_BYTES);
                    return;
                }
                if (n > 0) {
                    /* 拷一份而不是借字符串对象的指针:opts 的解析过程会分配,
                     * 借指针就得赌 args[1] 在整个调用期间一直被栈扎根。 */
                    body.p = malloc(n);
                    if (!body.p) { vm_set_error(vm, "%s(): out of memory for body", name); return; }
                    /* 字符串体是内联在 Obj 后面的(obj_string() == obj + 1),
                     * as.str.data 恒为 NULL —— 拿它当源指针就是空指针解引用。 */
                    memcpy(body.p, obj_string(s), n);
                    body.len = n;
                    body.cap = n;
                }
            }
        }
    }

    char cur[1024];
    snprintf(cur, sizeof cur, "%s", url0);
    /* cur_method 会被 301/302/303 降级成 GET;skip_hdr 是降级后要挡掉的头。 */
    const char *cur_method = method;
    const char *skip_hdr = NULL;
    char hostbuf[512];
    char next[1024];
    char hdr[HTTP_MAX_HEADER_SZ];
    int status = 0;
    bool ok = false;
    bool truncated = false;
    char err[256] = "";
    sbuf resp = {0}; /* 跨循环复用:结果 map 要读最后一跳的 body */

    for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
        Url u;
        memset(&u, 0, sizeof u);
        if (url_parse(cur, hostbuf, sizeof hostbuf, &u) != 0) {
            snprintf(err, sizeof err, "%s(): unsupported url: %s", name, cur);
            break;
        }
        if (!allow_private && host_blocked(u.host)) {
            snprintf(err, sizeof err, "%s(): refused — %s resolves to a "
                                      "private/reserved address", name, u.host);
            break;
        }
        Conn c = { -1, NULL, { 0 } };
        long deadline = now_ms() + timeout_ms;
        const char *px = effective_proxy(&u); /* 命中 NO_PROXY 时为 NULL => 直连 */
        int rc = open_conn(&u, px, &c, deadline);
        if (rc != 0) {
            conn_close(&c);
            if (rc == 1) snprintf(err, sizeof err, "%s(): https:// needs "
                                                   "libssl (rebuild with openssl)", name);
            else snprintf(err, sizeof err, "%s(): cannot reach %s (%s)",
                          name, u.host, c.why[0] ? c.why : "connection refused");
            break;
        }
        sbuf req = {0};
        int brc = build_request(&req, &u, px, hdrs,
                                cur_method, &body, skip_hdr);
        if (brc == 0) brc = conn_write(&c, req.p, req.len, deadline);
        free(req.p);
        if (brc != 0) {
            conn_close(&c);
            snprintf(err, sizeof err, brc == -2
                     ? "%s(): request timed out after %ld ms"
                     : "%s(): send failed", name, timeout_ms);
            break;
        }
        memset(hdr, 0, sizeof hdr);
        int rrc = read_head(&c, hdr, sizeof hdr, &status, deadline);
        if (rrc != 0) {
            conn_close(&c);
            snprintf(err, sizeof err, rrc == -2
                     ? "%s(): response timed out after %ld ms"
                     : "%s(): malformed response head", name, timeout_ms);
            break;
        }
        int drc = read_body(&c, &resp, max_bytes, hdr, deadline);
        if (drc == -2) {
            body_done(&resp);
            conn_close(&c);
            snprintf(err, sizeof err, "%s(): body timed out after %ld ms", name, timeout_ms);
            break;
        }
        if (resp.len >= max_bytes && max_bytes > 0) truncated = true;

        /* 3xx 且给了 Location:逐跳再校验后继续(循环开头会再走一遍闸门)。 */
        const char *loc = strstr(hdr, "\r\nLocation:");
        if (head_has(hdr, "HTTP/") && status >= 300 && status < 400 && loc) {
            loc += strlen("\r\nLocation:");
            while (*loc == ' ' || *loc == '\t') loc++;
            char lb[512];
            snprintf(lb, sizeof lb, "%s", loc);
            char *cr = strpbrk(lb, "\r\n");
            if (cr) *cr = '\0';
            conn_close(&c);
            body_done(&resp); /* 这一跳作废:不带着上一跳的缓冲进下一跳 */
            /* RFC 7231 §6.4.4:301/302/303 对带 body 的请求应当改成 GET 重发;
             * 307/308 原样保留(§6.4.7)。降级时必须连 Content-Length 一起丢 ——
             * 留着一个「后面还有 N 字节」的头却不再发 body,服务端会一直读到超时。 */
            if ((status == 301 || status == 302 || status == 303) &&
                strcmp(cur_method, "GET") != 0) {
                cur_method = "GET";
                skip_hdr = "Content-Length";
                body.len = 0;
            }
            if (resolve_redirect(cur, lb, next, sizeof next)) {
                snprintf(cur, sizeof cur, "%s", next);
                continue;
            }
            snprintf(err, sizeof err, "%s(): unsupported redirect target: %s", name, lb);
            break;
        }
        conn_close(&c);
        ok = true;
        break;
    }

    if (truncated && !err[0])
        snprintf(err, sizeof err, "%s(): body truncated at %zu bytes", name, max_bytes);

    free(body.p);
    body.p = NULL; body.len = 0; body.cap = 0;

    /* 结果 map 要先 vm_push 再 make_string:make_string 可能触发 GC,
     * 没扎根的话 r 会在这一瞬间被回收。 */
    Obj *r = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj(r));
    map_set(vm, r, "ok", val_bool(ok));
    map_set(vm, r, "status", val_int((long long)status));
    /* 顺序要紧:make_string 已经把 body 拷成字符串对象了(body 可能是二进制,
     * length 用 resp.len 而非 strlen),这之后才能释放并复位缓冲区。 */
    map_set(vm, r, "body", make_string(vm, resp.p ? resp.p : "", resp.len));
    map_set(vm, r, "err", make_string_cstr(vm, err[0] ? err : ""));
    /* headers: 最后一跳的响应头, 小写键名 -> 值。
     *
     * 为什么需要: 有些协议把会话状态放在 Set-Cookie 里(典型是家用路由器的
     * 管理后台: 先 GET 首页拿 cookie, 再带这个 cookie 登录, 之后所有请求都
     * 依赖它)。以前这里只返回 body, 调用方拿不到 cookie, 于是这类交互在
     * .lume 里根本写不出来 —— 只能留一个 Python 脚本在镜像里做。
     *
     * 名字统一小写: HTTP 头名大小写不敏感, 但 map 的键是敏感的。
     * 不做归一化的话, 调用方要写 get(h,"Set-Cookie") 还是 "set-cookie"
     * 全靠猜, 猜错的症状是"cookie 明明是有的, 却取不到"。
     *
     * 同名头出现多次时用 ", " 连接(与 curl/浏览器的呈现一致):
     * Set-Cookie 的多个值不该被合并, 但合并后仍可按逗号切开逐条解析,
     * 比"只留最后一条"安全 —— 后者会悄悄丢掉会话 cookie。 */
    Obj *hm = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj(hm));
    if (hdr[0]) {
        char *save = NULL;
        char *line = strtok_r(hdr, "\r\n", &save);
        /* 第一行是状态行, 跳过 */
        if (line) line = strtok_r(NULL, "\r\n", &save);
        while (line) {
            char *colon = strchr(line, ':');
            if (colon) {
                *colon = '\0';
                char *val = colon + 1;
                while (*val == ' ' || *val == '\t') val++;
                size_t vlen = strlen(val);
                while (vlen > 0 && (val[vlen-1] == ' ' || val[vlen-1] == '\t')) {
                    val[--vlen] = '\0';
                }
                char lname[128];
                size_t nl = strlen(line) < sizeof lname - 1 ? strlen(line) : sizeof lname - 1;
                for (size_t i = 0; i < nl; i++) {
                    lname[i] = (char)tolower((unsigned char)line[i]);
                }
                lname[nl] = '\0';
                int found = 0;
                Value prev = map_get(vm, hm, lname, &found);
                if (found && IS_OBJ(prev) && AS_OBJ(prev)->type == OBJ_STRING) {
                    /* 已有同名: 追加而不是覆盖 */
                    size_t plen = strlen(obj_string(AS_OBJ(prev)));
                    char *joined = malloc(plen + vlen + 3);
                    if (joined) {
                        memcpy(joined, obj_string(AS_OBJ(prev)), plen);
                        memcpy(joined + plen, ", ", 2);
                        memcpy(joined + plen + 2, val, vlen + 1);
                        map_set(vm, hm, lname, make_string_cstr(vm, joined));
                        free(joined);
                    }
                } else {
                    map_set(vm, hm, lname, make_string_cstr(vm, val));
                }
            }
            line = strtok_r(NULL, "\r\n", &save);
        }
    }
    map_set(vm, r, "headers", val_obj(hm));
    vm_pop(vm); /* hm */
    body_done(&resp);
    *out = vm_pop(vm);
}

void native_http_get(VM *vm, int argc, Value *args, Value *out) {
    http_call(vm, argc, args, out, "http_get", "GET", 0);
}

void native_http_post(VM *vm, int argc, Value *args, Value *out) {
    http_call(vm, argc, args, out, "http_post", "POST", 1);
}

void native_http_put(VM *vm, int argc, Value *args, Value *out) {
    http_call(vm, argc, args, out, "http_put", "PUT", 1);
}

void native_http_patch(VM *vm, int argc, Value *args, Value *out) {
    http_call(vm, argc, args, out, "http_patch", "PATCH", 1);
}

void native_http_delete(VM *vm, int argc, Value *args, Value *out) {
    http_call(vm, argc, args, out, "http_delete", "DELETE", 0);
}
