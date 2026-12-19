#include "lume.h"
#include "iquest.h"
#include "builtins_internal.h" /* list_push (roles list construction) */
#include "minijson.h"
#include "llm.h"
#include <stdlib.h> /* getenv(LUME_BIND) */
#include <string.h> /* strchr/memchr/strlen */
#include <ctype.h>  /* isalnum (envelope header-name validation) */
#include <strings.h> /* strncasecmp (Accept: text/event-stream 匹配) */
#include <unistd.h>  /* write (SSE 逐事件写出) */
#include <unistd.h>  /* write (SSE 逐事件写出) */

/* from agent-httpd util.c (internal.h) — URL-decode a query segment */
extern void url_decode(char *dst, const char *src);
/* from agent-httpd auth.c — base64-decode a Basic-auth header payload */
extern void b64_decode(const char *in, char *out, size_t out_size);
/* from lang/builtins_http.c — stream an upstream response to a client fd.
 * hook_vm/hook_fn 非空时启用 on_chunk 流拦截（逐块回调 DSL）。 */
extern long lume_http_relay(const char *url0, Obj *hdrs, const char *method,
                            const char *body, size_t body_len,
                            int allow_private, long timeout_ms, size_t max_bytes,
                            int out_fd, VM *hook_vm, Value hook_fn);
extern long lume_http_relay_multi(const LumeRelayTarget *targets, int ntargets,
                                  int allow_private, long timeout_ms, size_t max_bytes,
                                  int out_fd, VM *hook_vm, Value hook_fn,
                                  Value on_attempt);

/* bridge.c — the language's runtime translated into libagenthttpd.a calls.
 *
 *   server { ... }           -> agenthttpd_config fields
 *   route "M", "p", fn       -> agenthttpd_route (C shim executes the DSL fn)
 *   tool "n", "d", {...}, fn -> agenthttpd_tool (shim runs fn on tool calls)
 *   run();                   -> agenthttpd_run() (blocks the process)
 *
 * Requests, results and tool arguments cross the C <-> DSL boundary as
 * JSON-ish maps. The shims run on the master's fast loop (GET/HEAD) or on a
 * prefork worker (everything else); each worker inherits its own VM copy at
 * fork time, so one VM instance per process is exactly the concurrency model
 * the embed library assumes. */

static VM *g_vm = NULL; /* single instance per process (single-instance lib) */

/* Reset per-request interpreter state: an error is sticky (stops the whole
 * program) during top-level setup, but a shim handles many requests in one
 * worker and must recover between them. */
static void vm_after_request(VM *vm) {
    vm->error = false;
    vm->error_msg[0] = '\0';
    vm->stack_count = 0;
    /* leave call_result alone — it is re-initialized per function call */
    vm->call_result = val_null();
    /* 请求边界回收。GC 平时只在 bytes_allocated 撞到 threshold（上限
     * LUME_GC_CEILING，默认 16MB）时收一次，所以一个「每次请求处理多少数据
     * 就分配多少堆」的 handler（实测：/metrics 把 2.4MB 的 runs/deployments
     * 全表解析成对象）峰值会随数据量线性放大，24 个 prefork worker 各自到
     * ~100MB，把 2GB 的容器顶穿。这里在请求结束时兜一次：本次请求攒下的垃圾
     * 超过 LUME_GC_REQUEST_BYTES（默认 2MB）就立刻回收 + malloc_trim，
     * 把峰值压在「一个请求的开销」而不是「积到 16MB 的开销」。设 0 关闭。 */
    if (vm->gc_request_bytes > 0 && vm->bytes_allocated > vm->gc_request_bytes)
        gc_collect(vm);
}

/* ---------- request <-> DSL map ---------- */

/* Writes the authenticated username into buf (NUL-terminated) and returns 1
 * when an identity is available, 0 otherwise. The framework already ran
 * check_basic_auth (event.c fast path / http.c worker path) before dispatch,
 * so a Basic payload here matched an htpasswd entry; with no Basic header the
 * request may instead be riding a session cookie, so fall through to
 * auth_session_verify for that identity. Decoding from the per-request
 * HttpRequest (not a process global) keeps this correct under the prefork
 * worker pool. g_auth_file (set once at startup) gates it.
 *
 * 优先级：**session cookie 在前，Basic 只作兜底**。浏览器按 (origin, realm) 缓存
 * Basic 凭据，并在之后每个请求上自动重发，用户自己无从察觉也清不掉。实测踩过：
 * 同一 origin 先登 admin、再用 /login 表单登 viewer，浏览器仍在发
 * Authorization: Basic admin:...，这里的 Basic 分支先命中，viewer 的会话被判成
 * admin —— 界面永远显示 admin、Tab 永远 4 个，怎么登都切不过来；而服务端日志里
 * /login 明明签发了 viewer 的 token。显式 Set-Cookie 刚签发的 session 才是当下
 * 最新的意图，ambient 的 Basic 凭据不该压过它。 */
static int auth_username(const HttpRequest *req, char *buf, size_t buf_size) {
    /* g_auth_file via agenthttpd.h/httpd.h (included by lumi.h) */
    if (!g_auth_file[0]) return 0;
    /* 1) session cookie 优先。cookie 无效/过期时返回 0，继续走 Basic 兜底，
     *    所以 Basic-only 部署与「死 cookie + 有效 Basic」的组合都不受影响。 */
    if (req->cookie[0] && auth_session_verify(req->cookie, buf, buf_size)) {
        return 1;
    }
    /* 2) Basic 兜底：没有 cookie，或 cookie 已失效。门（event.c/http.c）已经
     *    校验过 Basic 载荷能对上 htpasswd，所以解出来的用户名可直接采信。 */
    const char *ah = req->authorization;
    if (ah && strncasecmp(ah, "Basic ", 6) == 0) {
        char creds[512];
        b64_decode(ah + 6, creds, sizeof(creds));
        char *colon = strchr(creds, ':');
        if (!colon) return 0;
        *colon = '\0';
        if (!creds[0]) return 0;
        /* creds 最多 512B,用户名缓冲更小:显式截断,不要靠 snprintf 的隐式
         * 截断(GCC 会静态判成 -Wformat-truncation,fatal-warning 构建下
         * 直接红)。buf_size>0 由两个调用点的 sizeof 数组保证。 */
        if (buf_size == 0) return 0;
        size_t n = strlen(creds);
        if (n >= buf_size) n = buf_size - 1;
        memcpy(buf, creds, n);
        buf[n] = '\0';
        return 1;
    }
    return 0;
}

static Value request_to_value(VM *vm, const HttpRequest *req, const char *label) {
    Obj *m = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj((Obj *)m)); /* root while filling */

    if (label) map_set(vm, m, "label", make_string_cstr(vm, label));
    map_set(vm, m, "method", make_string_cstr(vm, req->method));
    map_set(vm, m, "path", make_string_cstr(vm, req->path));
    {
        /* req.user is a STRING by contract (agent-httpd TODO, "req.user
         * (string, empty when signed out)"): signed-out requests yield ""
         * rather than null so DSL code can always treat it as a string. */
        char user_buf[64];
        map_set(vm, m, "user",
                auth_username(req, user_buf, sizeof(user_buf))
                    ? make_string_cstr(vm, user_buf)
                    : make_string_cstr(vm, ""));
    }
    {
        /* req.roles is a LIST by contract: the htpasswd line's optional
         * third column (user:hash:g1,g2), split on commas with blanks
         * trimmed. Signed-out or role-less users get an empty list, so DSL
         * code can always iterate without null-checks. The values come from
         * auth_user_roles() (agent-httpd side, refreshed against the
         * htpasswd file inside the call) — never from a client header. */
        Obj *roles = AS_OBJ(make_list(vm));
        vm_push(vm, val_obj((Obj *)roles)); /* root while filling */
        char ruser_buf[64];
        char roles_buf[128];
        if (auth_username(req, ruser_buf, sizeof(ruser_buf)) &&
            auth_user_roles(ruser_buf, roles_buf, sizeof(roles_buf))) {
            const char *start = roles_buf;
            for (const char *p = roles_buf;; p++) {
                if (*p == ',' || *p == '\0') {
                    size_t len = (size_t)(p - start);
                    if (len > 0) list_push(vm, roles,
                                           make_string(vm, start, len));
                    if (*p == '\0') break;
                    start = p + 1;
                }
            }
        }
        map_set(vm, m, "roles", vm_pop(vm));
    }
    map_set(vm, m, "remote_addr",
            req->remote_addr[0] ? make_string_cstr(vm, req->remote_addr)
                                : val_null());
    map_set(vm, m, "x_forwarded_for",
            req->x_forwarded_for[0]
                ? make_string_cstr(vm, req->x_forwarded_for)
                : val_null());
    map_set(vm, m, "host", req->host[0] ? make_string_cstr(vm, req->host)
                                        : val_null());
    map_set(vm, m, "origin",
            req->origin[0] ? make_string_cstr(vm, req->origin) : val_null());
    map_set(vm, m, "referer",
            req->referer[0] ? make_string_cstr(vm, req->referer) : val_null());
    map_set(vm, m, "content_type",
            req->content_type[0] ? make_string_cstr(vm, req->content_type)
                                 : val_null());
    map_set(vm, m, "content_length", val_int(req->content_length));
    map_set(vm, m, "user_agent",
            req->user_agent[0] ? make_string_cstr(vm, req->user_agent)
                               : val_null());
    /* Accept-Encoding has a dedicated parser field (http_parse.c writes it;
     * like User-Agent it is NOT captured in extra_headers, so without this
     * the DSL cannot see it). Expose it so scripts can negotiate content
     * encoding — e.g. serve a pre-compressed .gz sibling only when the
     * client actually accepts gzip, falling back to the raw file otherwise.
     * Empty -> null, matching the other optional header fields above. */
    map_set(vm, m, "accept_encoding",
            req->accept_encoding[0]
              ? make_string_cstr(vm, req->accept_encoding) : val_null());
    /* Body bytes are not C-string data: a multipart file part may contain
     * NUL. agent-httpd NUL-terminates req->body, but req->content_length is
     * the exact byte count (declared length for CL bodies, decoded length
     * for chunked ones). Pass it explicitly: strlen() would hand the
     * multipart() parser a body truncated at the first NUL. Lume VM strings
     * carry a length, so the whole payload survives to the builtin. */
    map_set(vm, m, "body",
            req->body
              ? make_string(vm, req->body,
                            req->content_length > 0
                              ? (size_t)req->content_length : 0)
              : val_null());
    /* Bodies above MAX_REQUEST_SIZE are spooled to a temp file by the
     * transport (req->body stays null); this names that file so a handler
     * can read_file() it. Null when the body was buffered in memory. */
    map_set(vm, m, "body_temp_path",
            req->body_temp_path ? make_string_cstr(vm, req->body_temp_path)
                                : val_null());

    /* Authorization has a dedicated parser field (http_parse.c writes it;
     * it is NOT captured in extra_headers), so expose it explicitly for
     * DSL-side PIN / Bearer checks. Empty -> null, like the other optional
     * header fields above. */
    map_set(vm, m, "authorization",
            req->authorization[0] ? make_string_cstr(vm, req->authorization)
                                  : val_null());

    /* Cookie likewise has a dedicated parser field (http_parse.c writes the
     * raw "Cookie:" value unsplit; it is NOT captured in extra_headers).
     * Expose it so DSL can read session cookies for page navigation that
     * cannot carry a custom header. */
    map_set(vm, m, "cookie",
            req->cookie[0] ? make_string_cstr(vm, req->cookie) : val_null());

    /* Query string: req->path may carry "?a=1&b=2" (route matching already
     * strips it). Expose the raw string (no '?') plus a decoded params map:
     * '+' -> space, %XX -> byte, a segment without '=' gets an empty value,
     * repeated keys overwrite (last wins). */
    Obj *pm = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj((Obj *)pm)); /* root while filling */
    const char *q = strchr(req->path, '?');
    if (q) {
        map_set(vm, m, "query", make_string(vm, q + 1, strlen(q + 1)));
        const char *seg = q + 1;
        while (*seg) {
            const char *amp = strchr(seg, '&');
            size_t len = amp ? (size_t)(amp - seg) : strlen(seg);
            const char *eq = memchr(seg, '=', len);
            size_t kn = eq ? (size_t)(eq - seg) : len;
            size_t vn = eq ? len - kn - 1 : 0;
            char key_raw[MAX_PATH_SIZE], key[MAX_PATH_SIZE];
            char val_raw[MAX_PATH_SIZE], val[MAX_PATH_SIZE];
            if (kn >= sizeof key_raw || vn >= sizeof val_raw) {
                seg += len + (amp ? 1 : 0);
                continue; /* oversized segment: skip, keep the rest */
            }
            memcpy(key_raw, seg, kn); key_raw[kn] = '\0';
            if (eq) { memcpy(val_raw, eq + 1, vn); val_raw[vn] = '\0'; url_decode(val, val_raw); }
            else val[0] = '\0';
            url_decode(key, key_raw);
            map_set(vm, pm, key, make_string(vm, val, strlen(val)));
            seg += len;
            if (amp) seg++;
        }
    } else {
        map_set(vm, m, "query", val_null());
    }
    map_set(vm, m, "query_params", val_obj((Obj *)pm));
    vm_pop(vm);

    /* Generic request headers. The framework parser keeps every header it
     * has no dedicated field for verbatim ("Name: value\r\n" lines, 4KB
     * cap); split them here so scripts can do Origin/CSRF-style checks
     * against any header. Name: trimmed, value: leading spaces skipped,
     * both as-is otherwise (header values are opaque bytes). Absent when
     * the request carried no unknown headers. */
    Obj *hm = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj((Obj *)hm)); /* root while filling */
    {
        char kbuf[256];
        const char *p = req->extra_headers;
        while (p && *p) {
            const char *eol = strchr(p, '\n');
            const char *colon = memchr(p, ':', eol ? (size_t)(eol - p) : strlen(p));
            if (colon) {
                const char *ks = p, *ke = colon;
                while (ks < ke && (*ks == ' ' || *ks == '\t')) ks++;
                while (ke > ks && (ke[-1] == ' ' || ke[-1] == '\t' || ke[-1] == '\r')) ke--;
                const char *vs = colon + 1;
                const char *ve = eol ? eol : p + strlen(p);
                while (vs < ve && (*vs == ' ' || *vs == '\t')) vs++;
                while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r')) ve--;
                if (ke > ks && (size_t)(ke - ks) < sizeof kbuf) {
                    memcpy(kbuf, ks, (size_t)(ke - ks));
                    kbuf[ke - ks] = '\0';
                    map_set(vm, hm, kbuf,
                            make_string(vm, vs, (size_t)(ve - vs)));
                }
            }
            if (!eol) break;
            p = eol + 1;
        }
    }
    map_set(vm, m, "headers", val_obj((Obj *)hm));
    vm_pop(vm);

    /* Parser-dedicated fields the generic header map cannot carry: the
     * framework keeps Range and Origin in their own slots (httpd.h
     * HttpRequest.range / .origin), so they never reach extra_headers.
     * Expose them verbatim; "" (absent) maps to null so scripts can tell
     * "no Range" from "Range: ...". */
    if (req->range[0]) map_set(vm, m, "range", make_string_cstr(vm, req->range));

    /* Path params from dynamic route segments (":name"), captured by the
     * framework route matcher into the request. Empty map for literal
     * routes. Exposed as req.params (segment name -> decoded value). */
    Obj *pp = AS_OBJ(make_map(vm));
    vm_push(vm, val_obj((Obj *)pp)); /* root while filling */
    for (int i = 0; i < req->path_param_count; i++) {
        map_set(vm, pp, req->path_param_names[i],
                make_string_cstr(vm, req->path_param_values[i]));
    }
    map_set(vm, m, "params", val_obj((Obj *)pp));
    vm_pop(vm);

    return val_obj((Obj *)m); /* still rooted on the stack */
}

static bool map_str(VM *vm, Obj *m, const char *key, const char **out,
                    const char **defval) {
    int found = 0;
    Value v = map_get(vm, m, key, &found);
    if (!found || IS_NULL(v)) { *out = defval ? *defval : NULL; return true; }
    if (!IS_OBJ(v) || AS_OBJ(v)->type != OBJ_STRING) {
        vm_set_error(vm, "route result field '%s' must be a string", key);
        return false;
    }
    *out = obj_string(AS_OBJ(v));
    return true;
}

static bool map_int(VM *vm, Obj *m, const char *key, int *out, int defval) {
    int found = 0;
    Value v = map_get(vm, m, key, &found);
    if (!found || IS_NULL(v)) { *out = defval; return true; }
    if (!IS_NUM(v)) {
        vm_set_error(vm, "route result field '%s' must be a number", key);
        return false;
    }
    *out = (int)AS_NUM(v);
    return true;
}

/* Reason phrase for the status line (common codes; default OK). */
static const char *status_text_for(int code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 307: return "Temporary Redirect";
        case 308: return "Permanent Redirect";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 416: return "Range Not Satisfiable";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default:  return "OK";
    }
}

/* JSON-encode a value into a malloc'd NUL-terminated string (caller frees). */
static char *value_to_json(VM *vm, Value v, size_t *len) {
    sbuf b = {0};
    json_append_value(vm, &b, v);
    *len = b.len;
    char *out = malloc(b.len + 1);
    if (out) {
        memcpy(out, b.p ? b.p : "", b.len);
        out[b.len] = '\0';
    }
    free(b.p);
    return out;
}

/* Fill res->extra_headers from the envelope `headers` map. Validation is
 * loud (500, like the other envelope fields): a name must be a header
 * token, a value must not carry CR/LF (header injection). The lines are
 * appended verbatim as "Name: value\r\n"; the framework serializer
 * suppresses a default security header whose name appears here, so
 * X-Frame-Options / CSP / Referrer-Policy are overridable per route.
 * Returns false on the first invalid entry (error already set). */
static bool envelope_headers(VM *vm, Obj *m, HttpResponse *res) {
    int found = 0;
    Value hv = map_get(vm, m, "headers", &found);
    if (!found || IS_NULL(hv)) return true;
    if (!IS_OBJ(hv) || AS_OBJ(hv)->type != OBJ_MAP) {
        vm_set_error(vm, "route result field 'headers' must be a map");
        return false;
    }
    Obj *hm = AS_OBJ(hv);
    size_t used = 0;
    for (int i = 0; i < hm->as.map.count; i++) {
        const char *name = hm->as.map.keys[i];
        Value val = hm->as.map.vals[i];
        if (!IS_OBJ(val) || AS_OBJ(val)->type != OBJ_STRING) {
            vm_set_error(vm, "route header '%s' must be a string", name);
            return false;
        }
        const char *value = obj_string(AS_OBJ(val));
        /* name: header token = letters/digits/!#$%&'*+-.^_`|~ (RFC 9110
         * 5.6.2); being strict here costs nothing and blocks header
         * splitting at the only place scripts can produce one. */
        if (!name[0]) {
            vm_set_error(vm, "route header name must not be empty");
            return false;
        }
        for (const char *p = name; *p; p++) {
            if (!(isalnum((unsigned char)*p) || strchr("!#$%&'*+-.^_`|~", *p))) {
                vm_set_error(vm, "route header name '%s' has invalid characters", name);
                return false;
            }
        }
        if (strpbrk(value, "\r\n")) {
            vm_set_error(vm, "route header '%s' value must not contain CR/LF", name);
            return false;
        }
        /* P3-1: fail closed on bytes that are not legal in an HTTP field
         * value. C copies UTF-8 verbatim onto the wire, so a Chinese notice
         * would silently produce an invalid field (and, worse, after the
         * handler may already have written a row). Allow HTAB / SP / VCHAR
         * only — no obs-text, no control bytes. Do not strip or replace: a
         * handler that needs human-readable text puts it in `body`.
         * Checked here, before a single byte is appended to extra_headers. */
        for (const unsigned char *p = (const unsigned char *)value; *p; p++) {
            if (*p == '\t' || (*p >= 0x20 && *p <= 0x7e)) continue;
            vm_set_error(vm, "route header '%s' value has a non-ASCII or "
                             "control byte (use body for human-readable text)",
                         name);
            return false;
        }
        size_t nl = strlen(name), vl = strlen(value);
        if (used + nl + vl + 4 > sizeof(res->extra_headers)) {
            vm_set_error(vm, "route headers exceed the %d-byte response budget",
                         (int)sizeof(res->extra_headers));
            return false;
        }
        memcpy(res->extra_headers + used, name, nl); used += nl;
        res->extra_headers[used++] = ':';
        res->extra_headers[used++] = ' ';
        memcpy(res->extra_headers + used, value, vl); used += vl;
        res->extra_headers[used++] = '\r';
        res->extra_headers[used++] = '\n';
        res->extra_headers[used] = '\0';
    }
    return true;
}

/* Translate a handler return value into an HttpResponse. Ergonomics:
 *   - a bare string            -> 200 text/html
 *   - { status?, type?, body } -> envelope; body auto-JSON if it isn't a string
 *   - any other map            -> 200 application/json, map is the payload
 *   - list/number/bool/null    -> 200 application/json, JSON-encoded payload
 * So `return { message: "hi" };` and `return { status: 201, body: {...} };`
 * need no explicit stringify()/type. */
/* ---- SSE: 路由返回 { sse: [...] } 时走流式 ---------------------------------
 * 为什么放这里而不是 result_to_response 内部: 流式不走"填 res.body 再序列化"
 * 那条路 —— SSE 没有 Content-Length, 结束靠关闭连接。所以它需要 client_fd 与
 * 一个"我来写完整响应"的钩子(httpd 的 HttpResponse.stream_fn)。
 *
 * 两个前提条件(缺一就退回普通 JSON):
 *   1. 客户端 Accept 里带 text/event-stream —— 否则浏览器/缓冲中间层会"空白
 *      到结束", 比一次性返回更糟
 *   2. agent-httpd 版本带 stream_fn(旧版没有该字段, 由编译期决定)
 * 满足时把事件数组挂在 res->stream_data, 由 sse_flush 真正写出去。
 *
 * 数组元素: 字符串原样作为 data, 其它值 JSON 序列化(与 lume-core 一致)。 */

typedef struct {
    Obj *items;         /* OBJ_LIST, GC 存活期内有效(本请求内) */
} SsePayload;

static long sse_flush(void *data, int fd, const HttpRequest *req, int *handled) {
    (void)req;
    SsePayload *p = (SsePayload *)data;
    static const char head[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream; charset=utf-8\r\n"
        "Cache-Control: no-cache\r\n"
        "X-Accel-Buffering: no\r\n"
        "Connection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "\r\n";
    long sent = 0;
    size_t n = sizeof head - 1;
    if (write(fd, head, n) != (ssize_t)n) { *handled = 1; return 0; }
    sent += (long)n;
    for (int i = 0; p && p->items && i < p->items->as.list.count; i++) {
        Value it = p->items->as.list.items[i];
        /* 事件体: "data: " + <text> + "\n\n" */
        static const char pre[] = "data: ";
        if (write(fd, pre, sizeof pre - 1) != (ssize_t)(sizeof pre - 1)) break;
        sent += (long)(sizeof pre - 1);
        if (IS_OBJ(it) && AS_OBJ(it)->type == OBJ_STRING) {
            Obj *o = AS_OBJ(it);
            const char *txt = obj_string(o);
            size_t len = obj_string_len(o);
            if (len && write(fd, txt, len) != (ssize_t)len) break;
            sent += (long)len;
        } else {
            /* 非字符串: 用 httpd 侧已有的 JSON 序列化? 这里没有 VM 上下文,
             * 简化处理为 "null" —— 调用方应只传字符串。文档写明。 */
            static const char nul[] = "null";
            if (write(fd, nul, 4) != 4) break;
            sent += 4;
        }
        static const char end[] = "\n\n";
        if (write(fd, end, 2) != 2) break;
        sent += 2;
    }
    *handled = 1;
    return sent;
}

/* 未实现: 非字符串元素需要 VM 才能序列化。为保持行为一致, 这里在发现非字符串
 * 元素时直接拒(返回 false, 调用方退回普通 JSON), 而不是悄悄写成 "null"。 */
static bool sse_all_strings(Obj *list) {
    for (int i = 0; i < list->as.list.count; i++) {
        Value it = list->as.list.items[i];
        if (!IS_OBJ(it) || AS_OBJ(it)->type != OBJ_STRING) return false;
    }
    return true;
}

/* 尝试把 { sse: [...] } 装成流式响应。返回 true 表示已接管。 */
static bool try_sse(VM *vm, Value result, HttpResponse *res,
                    const char *method, const char *path) {
    if (!IS_OBJ(result) || AS_OBJ(result)->type != OBJ_MAP) return false;
    int found = 0;
    Value sv = map_get(vm, AS_OBJ(result), "sse", &found);
    if (!found || !IS_OBJ(sv) || AS_OBJ(sv)->type != OBJ_LIST) return false;
    Obj *list = AS_OBJ(sv);

    (void)method; (void)path;
    /* 非字符串元素: 退回 JSON(见上), 保证至少数据完整 */
    if (!sse_all_strings(list)) return false;

    static SsePayload payload;   /* 单线程请求处理, 无并发写 */
    payload.items = list;
    res->stream_fn = sse_flush;
    res->stream_data = &payload;
    strcpy(res->content_type, "text/event-stream; charset=utf-8");
    res->status_code = 200;
    strcpy(res->status_text, "OK");
    /* body 留空: 序列化会被 handled 跳过, 这里只是满足"非 NULL"避免错误页 */
    res->body = strdup("");
    res->body_length = 0;
    return true;
}

/* ---- proxy_stream: 路由返回 { proxy_stream: {...} } 时走流式透传 ----
 * 与 { sse } 同理：不走"填 res.body 再序列化"那条路 —— 流式没有
 * Content-Length，结束靠关闭连接，需要 client_fd 与"我来写完整响应"的钩子。
 * 与 sse 的区别：数据源不在内存（预生成事件），而在上游 HTTP 响应 ——
 * stream_fn 用 lume_http_relay 连上游，读一块写一块到 client_fd（真流式）。
 *
 *   return { proxy_stream: {
 *     url, method?, headers?, body?, timeout?, allow_private?,
 *     on_chunk? } };
 *
 * 字段：url 必填；method 默认 GET；headers 为请求头 map（可选）；
 * body 为字符串（可选，POST 用）；timeout 秒（默认 300，长生成/SSE 放宽）；
 * allow_private 默认 false（上游是私网/回环时开 true）；
 * on_chunk 为 DSL 函数（可选）——每个上游块回调一次，入参为块字符串，
 * 返回改写后的块（null/非字符串 = 原样透传）。用于流式计费（累加 SSE 帧、
 * 末尾解析 usage）与流式协议适配（Anthropic SSE → OpenAI SSE 逐帧改写）。 */

typedef struct {
    LumeRelayTarget *targets; /* NULL = 旧单 URL 模式 */
    int ntargets;
    int failover;             /* 1 = targets 列表，允许首帧前换候选 */
    long timeout_ms;
    int allow_private;
    VM *vm;                   /* 回调所在 VM；NULL = 未启用流拦截 */
    Value on_chunk;           /* 逐块改写/计费 */
    Value on_attempt;         /* 每个候选读头后回调 (id, status) */
} ProxyStreamPayload;

static void proxy_payload_free(ProxyStreamPayload *p) {
    if (!p->targets) return;
    for (int i = 0; i < p->ntargets; i++) {
        free((char *)p->targets[i].url);
        free((char *)p->targets[i].body);
        free((char *)p->targets[i].id);
    }
    free(p->targets);
    p->targets = NULL;
    p->ntargets = 0;
}

/* 解析一个候选 map：url 必填，method/headers/body/id 可选。字符串全部
 * strdup 成 C 生命周期，避免 flush 阶段依赖已出栈的请求 GC 对象。 */
static bool parse_stream_target(VM *vm, Obj *o, LumeRelayTarget *t) {
    memset(t, 0, sizeof *t);
    int f = 0;
    Value uv = map_get(vm, o, "url", &f);
    if (!f || !IS_OBJ(uv) || AS_OBJ(uv)->type != OBJ_STRING) return false;
    t->url = strdup(obj_string(AS_OBJ(uv)));
    if (!t->url) return false;
    Value mv = map_get(vm, o, "method", &f);
    if (f && IS_OBJ(mv) && AS_OBJ(mv)->type == OBJ_STRING)
        snprintf(t->method, sizeof t->method, "%s", obj_string(AS_OBJ(mv)));
    else
        snprintf(t->method, sizeof t->method, "GET");
    Value hv = map_get(vm, o, "headers", &f);
    if (f && IS_OBJ(hv) && AS_OBJ(hv)->type == OBJ_MAP) t->headers = AS_OBJ(hv);
    Value bv = map_get(vm, o, "body", &f);
    if (f && IS_OBJ(bv) && AS_OBJ(bv)->type == OBJ_STRING) {
        Obj *s = AS_OBJ(bv);
        t->body_len = s->as.str.len;
        if (t->body_len > 0) {
            t->body = malloc(t->body_len);
            if (!t->body) { free((char *)t->url); t->url = NULL; return false; }
            memcpy((char *)t->body, obj_string(s), t->body_len);
        }
    }
    Value iv = map_get(vm, o, "id", &f);
    if (f && IS_OBJ(iv) && AS_OBJ(iv)->type == OBJ_STRING) {
        t->id = strdup(obj_string(AS_OBJ(iv)));
        if (!t->id) { free((char *)t->url); free((char *)t->body); t->url = NULL; return false; }
    }
    return true;
}

static long proxy_stream_flush(void *data, int fd, const HttpRequest *req, int *handled) {
    (void)req;
    ProxyStreamPayload *p = (ProxyStreamPayload *)data;
    /* 根住回调：flush 时 VM 栈已被 vm_after_request 清空，任何分配都可能
     * 触发 GC 回收未根的函数。结束再弹掉。 */
    if (p->vm && !IS_NULL(p->on_chunk)) vm_push(p->vm, p->on_chunk);
    if (p->vm && !IS_NULL(p->on_attempt)) vm_push(p->vm, p->on_attempt);
    long n;
    if (p->failover) {
        n = lume_http_relay_multi(p->targets, p->ntargets,
                                  p->allow_private, p->timeout_ms, 0, fd,
                                  p->vm, p->on_chunk, p->on_attempt);
    } else {
        LumeRelayTarget *t = &p->targets[0];
        n = lume_http_relay(t->url, t->headers, t->method,
                            t->body, t->body_len, p->allow_private,
                            p->timeout_ms, 0, fd, p->vm, p->on_chunk);
    }
    if (p->vm && !IS_NULL(p->on_attempt)) vm_pop(p->vm);
    if (p->vm && !IS_NULL(p->on_chunk)) vm_pop(p->vm);
    proxy_payload_free(p);
    *handled = 1;
    return n > 0 ? n : 0;
}

static bool try_proxy_stream(VM *vm, Value result, HttpResponse *res) {
    if (!IS_OBJ(result) || AS_OBJ(result)->type != OBJ_MAP) return false;
    int found = 0;
    Value pv = map_get(vm, AS_OBJ(result), "proxy_stream", &found);
    if (!found || !IS_OBJ(pv) || AS_OBJ(pv)->type != OBJ_MAP) return false;
    Obj *o = AS_OBJ(pv);
    static ProxyStreamPayload payload;   /* 单线程请求处理，无并发写 */
    memset(&payload, 0, sizeof payload);

    int f = 0;
    Value tv = map_get(vm, o, "targets", &f);
    if (f && IS_OBJ(tv) && AS_OBJ(tv)->type == OBJ_LIST && AS_OBJ(tv)->as.list.count > 0) {
        Obj *list = AS_OBJ(tv);
        payload.ntargets = list->as.list.count;
        payload.failover = 1;
        payload.targets = calloc((size_t)payload.ntargets, sizeof(LumeRelayTarget));
        if (!payload.targets) return false;
        for (int i = 0; i < payload.ntargets; i++) {
            Value it = list->as.list.items[i];
            if (!IS_OBJ(it) || AS_OBJ(it)->type != OBJ_MAP ||
                !parse_stream_target(vm, AS_OBJ(it), &payload.targets[i])) {
                proxy_payload_free(&payload);
                return false;
            }
        }
    } else {
        payload.ntargets = 1;
        payload.failover = 0;
        payload.targets = calloc(1, sizeof(LumeRelayTarget));
        if (!payload.targets) return false;
        if (!parse_stream_target(vm, o, &payload.targets[0])) {
            proxy_payload_free(&payload);
            return false;
        }
    }

    Value mv = map_get(vm, o, "timeout", &f);
    if (f && IS_NUM(mv)) payload.timeout_ms = (long)(AS_NUM(mv) * 1000.0);
    else payload.timeout_ms = 300000L;
    Value av = map_get(vm, o, "allow_private", &f);
    if (f && IS_BOOL(av)) payload.allow_private = AS_BOOL(av) ? 1 : 0;
    Value ocv = map_get(vm, o, "on_chunk", &f);
    if (f && IS_OBJ(ocv) &&
        (AS_OBJ(ocv)->type == OBJ_FUNC || AS_OBJ(ocv)->type == OBJ_NATIVE)) {
        payload.on_chunk = ocv;
    }
    Value oav = map_get(vm, o, "on_attempt", &f);
    if (f && IS_OBJ(oav) &&
        (AS_OBJ(oav)->type == OBJ_FUNC || AS_OBJ(oav)->type == OBJ_NATIVE)) {
        payload.on_attempt = oav;
    }
    if (!IS_NULL(payload.on_chunk) || !IS_NULL(payload.on_attempt)) payload.vm = vm;
    /* 注：不在这里根住。result 此刻仍在 VM 栈上（route_shim 持有），
     * 且到 proxy_stream_flush 之间零分配（无 GC），函数必存活；
     * flush 开始时由 proxy_stream_flush 压栈根住。 */
    res->stream_fn = proxy_stream_flush;
    res->stream_data = &payload;
    res->status_code = 200;       /* 会被 handled 跳过，占位 */
    res->body = strdup("");
    res->body_length = 0;
    return true;
}

static void result_to_response(VM *vm, Value result, HttpResponse *res,
                               const char *method, const char *path) {
    if (vm->error) {
        /* 500 黑盒排查代价高:把 handler 的具体错误打到 stderr,
         * 与 main.c 的 parse/load error 同一通道,终端立即可见。 */
        fprintf(stderr, "lume: route %s %s: %s\n", method, path,
                vm->error_msg[0] ? vm->error_msg : "handler error");
        set_error_response(res, 500, "Lume handler error");
        return;
    }
    int status = 200;
    const char *mime = NULL;
    char *owned_body = NULL;
    const char *body = NULL;
    size_t body_len = 0;
    const char *explicit_cc = NULL;

    if (IS_OBJ(result) && AS_OBJ(result)->type == OBJ_STRING) {
        body = obj_string(AS_OBJ(result));
        body_len = obj_string_len(AS_OBJ(result));
        mime = "text/html";
    } else if (IS_OBJ(result) && AS_OBJ(result)->type == OBJ_MAP) {
        Obj *m = AS_OBJ(result);
        int has_body = 0;
        (void)map_get(vm, m, "body", &has_body);
        if (has_body) {
            int found = 0;
            Value bv = map_get(vm, m, "body", &found);
            const char *explicit_type = NULL;
            if (!map_int(vm, m, "status", &status, 200)) goto fail;
            if (!map_str(vm, m, "type", &explicit_type, NULL)) goto fail;
            /* Optional response header. The DSL envelope can only express
             * status/type/body today, but agent-httpd's HttpResponse already
             * carries a cache_control field (httpd.h) that http_resp.c emits
             * verbatim -- the static-file handler and the built-in /login page
             * both use it. Only route responses never copied a DSL value into
             * it, so "no-store" was unreachable from a script. Allow the
             * envelope to name one; it is the honest fix for responses that
             * embed a per-user identity (username in HTML, /api/account/info)
             * and must never be served from a cache.
             *
             * Scope limit worth knowing before relying on it: this is read only
             * on the envelope path -- i.e. when the returned map HAS a "body"
             * key. A route returning a bare map (serialised to JSON as the body
             * itself, the else-branch below) gets no cache_control, silently.
             * So a route that both returns a bare map and needs no-store cannot
             * express it today; it must switch to the envelope form. Nothing
             * shipped uses that shape, but it is the trap to watch for, and it
             * fails open (no header) rather than loudly. */
            if (!map_str(vm, m, "cache_control", &explicit_cc, NULL)) goto fail;
            if (!envelope_headers(vm, m, res)) goto fail;
            if (IS_OBJ(bv) && AS_OBJ(bv)->type == OBJ_STRING) {
                body = obj_string(AS_OBJ(bv));
                body_len = obj_string_len(AS_OBJ(bv));
                mime = explicit_type ? explicit_type : "text/html";
            } else {
                owned_body = value_to_json(vm, bv, &body_len);
                body = owned_body;
                mime = explicit_type ? explicit_type : "application/json";
            }
        } else {
            owned_body = value_to_json(vm, result, &body_len);
            body = owned_body;
            mime = "application/json";
        }
    } else {
        owned_body = value_to_json(vm, result, &body_len);
        body = owned_body;
        mime = "application/json";
    }

    /* Copy the header value before touching owned_body/VM-owned strings:
     * both `body` and `explicit_cc` may point into VM heap that is freed just
     * below, so res must own a private copy by the time we get there.
     * cache_control is char[64] -- snprintf truncates at sizeof, which is
     * exactly the right failure mode for a cache policy we cannot verify. */
    if (explicit_cc) {
        snprintf(res->cache_control, sizeof(res->cache_control), "%s", explicit_cc);
    }
    if (body) {
        res->body = malloc(body_len + 1);
        memcpy(res->body, body, body_len);
        res->body[body_len] = '\0';
        res->body_length = (int)body_len;
    }
    res->status_code = status;
    snprintf(res->status_text, sizeof(res->status_text), "%s",
             status_text_for(status));
    /* DSL 返回的 HTML 必须显式带 UTF-8 声明:浏览器在 Content-Type 无
     * charset 时会按本机区域猜编码,中文页面会乱码。静态文件与 FastCGI
     * 响应不经这里(各自携带 charset/meta),只有 handler 直出的
     * text/html 会被补上 "; charset=utf-8"(显式已带 charset 则不动)。 */
    if (mime && strncmp(mime, "text/html", 9) == 0 && !strstr(mime, "charset")) {
        snprintf(res->content_type, sizeof(res->content_type),
                 "%s; charset=utf-8", mime);
    } else if (mime) {
        snprintf(res->content_type, sizeof(res->content_type), "%s", mime);
    }
    free(owned_body);
    return;

fail:
    free(owned_body);
    fprintf(stderr, "lume: route %s %s: %s\n", method, path,
            vm->error_msg[0] ? vm->error_msg : "handler failed to serialize");
    set_error_response(res, 500, "Lume handler error");
    return;
}

/* ---------- route shim ---------- */

static int route_pattern_match(const char *pattern, const char *path) {
    /* A request may carry a query string ("/echo?a=1"); match against the
     * path only, like the framework's route_path_matches — otherwise the
     * shim finds no handler for a URL the framework already dispatched. */
    const char *q = strchr(path, '?');
    size_t plen = strlen(pattern);
    size_t n = q ? (size_t)(q - path) : strlen(path);
    if (plen && pattern[plen - 1] == '*')
        return n >= plen - 1 && strncmp(pattern, path, plen - 1) == 0;
    if (n == plen && strncmp(pattern, path, plen) == 0) return 1;
    if (!memchr(pattern, ':', plen)) return 0;

    /* Dynamic ':name' segments: match exactly one path segment (never '/'),
     * any value. No capture here — the framework matcher already wrote the
     * decoded values into the request (request_to_value exposes req.params).
     *
     * Copy the query-stripped prefix first: the last segment's length must
     * stop at '?' (otherwise "/:slug/" vs "/kb_abac/?lang=en" sees a segment
     * value of "kb_abac/?lang=en" and never matches), and a '/' inside the
     * query ("?from=https://…") must not be treated as a path separator. */
    char clean[MAX_PATH_SIZE];
    if (n >= sizeof clean) return 0;
    memcpy(clean, path, n);
    clean[n] = '\0';
    const char *pp = pattern, *cp = clean;
    for (;;) {
        const char *pe = strchr(pp, '/');
        const char *ce = strchr(cp, '/');
        size_t pl = pe ? (size_t)(pe - pp) : strlen(pp);
        size_t cl = ce ? (size_t)(ce - cp) : strlen(cp);
        if (pl > 1 && pp[0] == ':') {
            /* dynamic segment: matches any single segment */
        } else if (pl == cl && strncmp(pp, cp, pl) == 0) {
            /* literal segment equal */
        } else {
            return 0;
        }
        if (!pe && !ce) return 1; /* both ended */
        if (!pe || !ce) return 0; /* segment count mismatch */
        pp = pe + 1;
        cp = ce + 1;
    }
}

/* HEAD 是否隐式复用 GET 路由（RFC 9110 9.3.2）。默认开启以保持历史行为；
 * `AGENT_HEAD_AS_GET=0` 时只匹配显式 HEAD 路由（FastAPI 默认不发 HEAD，复刻用）。 */
static int head_get_fallback(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("AGENT_HEAD_AS_GET");
        cached = (v == NULL || strcmp(v, "0") != 0);
    }
    return cached;
}

/* C callback registered via agenthttpd_route. A single shim serves every DSL
 * route; it finds its handler by matching (method, path) against the table. */
static int route_shim(HttpRequest *req, HttpResponse *res) {
    VM *vm = g_vm;
    for (int i = 0; i < vm->route_count; i++) {
        RouteRec *r = &vm->routes[i];
        /* HEAD falls through to GET routes (RFC 9110 9.3.2): the handler runs,
         * the framework drops the body but keeps Content-Length. */
        if (strcmp(r->method, "*") != 0 &&
            strcmp(r->method, req->method) != 0 &&
            !(head_get_fallback() && strcmp(req->method, "HEAD") == 0 &&
              strcmp(r->method, "GET") == 0)) continue;
        if (!route_pattern_match(r->path, req->path)) continue;

        request_to_value(vm, req, r->label);   /* request map pushed */
        Value argval = vm_pop(vm);
        vm_push(vm, r->handler);     /* callee first, then args */
        vm_push(vm, argval);         /* [callee, arg] */
        call_function(vm, r->handler, 1);
        /* call_function replaced [callee,arg] with the single result */
        Value result = vm_peek(vm, 0);

        if (!IS_OBJ(result) ||
            (AS_OBJ(result)->type != OBJ_MAP && AS_OBJ(result)->type != OBJ_STRING)) {
            if (!vm->error)
                vm_set_error(vm, "route handler for %s %s returned a bad value",
                             req->method, req->path);
        }
        /* SSE 优先: 只有客户端明确要 text/event-stream 才走流式。
         * 不这样做的话, 浏览器/缓冲代理会"空白到结束" —— 比一次性返回更糟。 */
        bool wants_sse = false;
        if (req && req->accept[0]) {
            for (const char *a = req->accept; *a; a++) {
                if (strncasecmp(a, "text/event-stream", 17) == 0) {
                    wants_sse = true;
                    break;
                }
            }
        }
        if (!(wants_sse && try_sse(vm, result, res, req->method, req->path))) {
            if (!try_proxy_stream(vm, result, res)) {
                result_to_response(vm, result, res, req->method, req->path);
            }
        }
        vm_pop(vm);
        vm_after_request(vm);
        /* Return 0 = handled; the framework serializes the filled response.
         * Do NOT set res->handled: that flag signals a self-streaming handler
         * and makes http.c skip response serialization entirely. */
        return 0;
    }
    return -1; /* fall through to the default dispatch */
}

int bridge_define_route(VM *vm, const char *method, const char *path, Value handler,
                        const char *label) {
    if (vm->route_count >= MAX_AL_ROUTES) return -1;
    if (!IS_OBJ(handler) ||
        (AS_OBJ(handler)->type != OBJ_FUNC && AS_OBJ(handler)->type != OBJ_NATIVE))
        return -1;

    RouteRec *r = &vm->routes[vm->route_count++];
    r->method = strdup(method);
    r->path = strdup(path);
    r->label = label ? strdup(label) : NULL;
    r->handler = handler;

    if (agenthttpd_route(method, path, route_shim) != 0) {
        vm->route_count--; /* registration refused; roll back */
        return -1;
    }
    return 0;
}

/* ---------- tool shim ---------- */

typedef struct {
    VM *vm;
    int index;
} ToolCtx;

/* The DSL registers tool params as { name: "string", ... } — property names
 * mapped straight to a bare scalar type word. The OpenAI tool schema that
 * agent-httpd relays upstream requires each property to be a *schema object*
 * ({"type":"string"}); strict gateways (e.g. the agnes provider behind the
 * demo llm-router) reject the bare form with HTTP 400, while lenient ones
 * (sensenova) silently accept it — hence the intermittent upstream 400.
 * Upgrade at registration time so the emitted schema is valid everywhere:
 *   {"name":"string","age":"int"}   -> {"name":{"type":"string"},...}
 *   {"name":{"type":"string"}}      -> unchanged (already structured)
 * Malformed input passes through untouched so registration still works. */
static void upgrade_tool_params(const char *in, sbuf *out) {
    if (!in || !*in) in = "{}";
    sbuf tmp = {0};
    const char *p = jws(in);
    if (*p != '{') { sb_str(out, in); return; }
    p++;
    sb_chr(&tmp, '{');
    int first = 1;
    for (;;) {
        p = jws(p);
        if (*p == ',') p = jws(p + 1); /* advance past a pair separator */
        if (*p == '}' || *p == '\0') { sb_chr(&tmp, '}'); break; }
        if (*p != '"') goto malformed;
        const char *key_start = p;
        do { p++; } while (*p && *p != '"');
        if (!*p) goto malformed;
        p++; /* past the closing quote */
        const char *key_end = p;
        p = jws(p);
        if (*p != ':') goto malformed;
        p = jws(p + 1);

        const char *val_start = p;
        size_t val_len;
        if (*p == '{' || *p == '[') {
            /* structured (possibly already a schema object): copy verbatim */
            int depth = 0;
            do {
                if (*p == '{' || *p == '[') depth++;
                else if (*p == '}' || *p == ']') depth--;
                p++;
            } while (depth > 0 && *p);
            val_len = (size_t)(p - val_start);
        } else if (*p == '"') {
            /* bare scalar type word: wrap into {"type":<word>} */
            do { p++; } while (*p && *p != '"');
            p++;
            val_len = (size_t)(p - val_start);
            if (!first) sb_chr(&tmp, ',');
            first = 0;
            sb_mem(&tmp, key_start, (size_t)(key_end - key_start));
            sb_chr(&tmp, ':');
            sb_str(&tmp, "{\"type\":");
            sb_mem(&tmp, val_start, val_len);
            sb_chr(&tmp, '}');
            continue;
        } else if (!*p || *p == '}') {
            goto malformed;
        } else {
            /* number / bool / raw token: copy untouched */
            do { p++; } while (*p && *p != ',' && *p != '}');
            val_len = (size_t)(p - val_start);
        }
        if (!first) sb_chr(&tmp, ',');
        first = 0;
        sb_mem(&tmp, key_start, (size_t)(key_end - key_start));
        sb_chr(&tmp, ':');
        sb_mem(&tmp, val_start, val_len);
    }
    sb_str(out, tmp.p ? tmp.p : "{}");
    free(tmp.p);
    return;
malformed:
    free(tmp.p);
    sb_str(out, in);
}

/* C callback registered via agenthttpd_tool. Args arrive as a raw JSON
 * object; the DSL handler receives it as a map and its return value is JSON-
 * encoded into the tool result buffer. */
static void tool_shim(void *data, const char *args_json,
                      const char *session_id, sbuf *out) {
    (void)session_id;
    ToolCtx *ctx = data;
    VM *vm = ctx->vm;
    if (ctx->index < 0 || ctx->index >= vm->tool_count) return;

    Value handler = vm->tool_records[ctx->index].handler;

    Value args = val_null();
    if (args_json && args_json[0] && strcmp(args_json, "{}") != 0) {
        char err[256] = {0};
        json_parse(vm, args_json, err, sizeof(err));
        if (vm->error) {
            sb_str(out, "tool arguments failed to parse");
            vm_after_request(vm);
            return;
        }
        args = vm_pop(vm); /* json result, now a plain local */
    } else {
        vm_push(vm, make_map(vm)); /* empty args: root it immediately */
        args = vm_pop(vm);
    }

    vm_push(vm, handler);  /* callee first, then the single arg */
    vm_push(vm, args);     /* args is now rooted: allocations below are safe */
    if (session_id && session_id[0]) {
        /* conversation id for the agent loop -> DSL side, as `session` */
        map_set(vm, AS_OBJ(args), "session", make_string_cstr(vm, session_id));
    }
    call_function(vm, handler, 1);
    Value result = vm_peek(vm, 0);

    if (vm->error) {
        sb_str(out, vm->error_msg);
    } else {
        json_append_value(vm, out, result);
    }
    vm_pop(vm);
    vm_after_request(vm);
}

int bridge_define_tool(VM *vm, const char *name, const char *desc,
                       const char *params_json, Value handler) {
    if (vm->tool_count >= MAX_AL_TOOLS) return -1;
    if (!IS_OBJ(handler) ||
        (AS_OBJ(handler)->type != OBJ_FUNC && AS_OBJ(handler)->type != OBJ_NATIVE))
        return -1;

    ToolRec *rec = &vm->tool_records[vm->tool_count];
    memset(rec, 0, sizeof(*rec));
    snprintf(rec->name, sizeof(rec->name), "%s", name);
    snprintf(rec->desc, sizeof(rec->desc), "%s", desc);
    sbuf schema = {0};
    upgrade_tool_params(params_json, &schema);
    const char *final_params =
        schema.p ? schema.p : (params_json ? params_json : "{}");
    snprintf(rec->params, sizeof(rec->params), "%s", final_params);
    rec->handler = handler;

    ToolCtx *ctx = malloc(sizeof(ToolCtx));
    ctx->vm = vm;
    ctx->index = vm->tool_count;

    /* Profile allow-list (HARNESS_TOOLS_ALLOW): excluding a demo tool is a
     * trim, not a load error — the rest of the example keeps running. */
    if (!agenthttpd_tool_allowed(name)) {
        fprintf(stderr, "[tools] DSL skip (profile) %s\n", name);
        free(ctx);
        free(schema.p);
        return 0;
    }

    int rc = agenthttpd_tool(name, desc, rec->params, tool_shim, ctx);
    free(schema.p);
    if (rc != 0) {
        free(ctx);
        return -1;
    }
    vm->tool_count++;
    return 0;
}

/* ---------- run(): config -> agenthttpd_run ---------- */

/* Environment fallbacks: a .lume `server { ... }` literal always wins; when a
 * field is omitted we consult the process env (which llm_env_init() fills from
 * a CWD .env); finally the framework default applies. */
static int env_int_or(const char *name, int dflt) {
    const char *v = getenv(name);
    if (!v || !*v) return dflt;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return dflt; /* not numeric */
    return (int)n;
}

static const char *env_str_or(const char *name, const char *dflt) {
    const char *v = getenv(name);
    return (v && *v) ? v : dflt;
}

void bridge_run(VM *vm) {
    llm_env_init(); /* load CWD .env before reading PORT/WORKERS/DOCROOT/LLM_* */

    agenthttpd_config cfg;
    memset(&cfg, 0, sizeof(cfg));

    /* env fallbacks; overridden by server{...} below, 0/NULL = framework default */
    cfg.port = env_int_or("PORT", 0);
    cfg.workers = env_int_or("WORKERS", 0);
    cfg.docroot = env_str_or("DOCROOT", NULL);
    /* stdio transport: AGENTHTTPD_STDIO=1 makes the host speak the
     * stdin/stdout protocol instead of listening on a TCP port (agent-httpd
     * src/http/stdio_serve.h). It stays an env-level switch on purpose — the
     * transport is a host concern, not a language one, so the DSL and every
     * .lume script keep working unchanged over either carrier. */
    cfg.stdio_mode = env_int_or("AGENTHTTPD_STDIO", 0);

    if (vm->server_config) {
        Obj *m = vm->server_config;
        /* numbered fields */
        int found = 0;
        Value v = map_get(vm, m, "port", &found);
        if (found && IS_NUM(v)) cfg.port = (int)AS_NUM(v);
        v = map_get(vm, m, "workers", &found);
        if (found && IS_NUM(v)) cfg.workers = (int)AS_NUM(v);
        v = map_get(vm, m, "rate_limit_rps", &found);
        if (found && IS_NUM(v)) cfg.rate_limit_rps = (int)AS_NUM(v);
        v = map_get(vm, m, "vite_upstream_port", &found);
        if (found && IS_NUM(v)) cfg.vite_upstream_port = (int)AS_NUM(v);
        v = map_get(vm, m, "no_directory_listing", &found);
        if (found && value_truthy(v)) cfg.no_directory_listing = 1;
        v = map_get(vm, m, "spa", &found);
        if (found && value_truthy(v)) cfg.spa = 1; /* SPA history-mode fallback */

        /* string fields are strdup'd: agenthttpd_run blocks for the process
         * lifetime, so these intentionally leak. */
        struct { const char *key; const char **dst; } strs[] = {
            {"bind", &cfg.bind_host},
            {"docroot", &cfg.docroot},
            {"views", &cfg.views},
            {"cgi_bin", &cfg.cgi_bin},
            {"access_log", &cfg.access_log},
            {"htpasswd", &cfg.htpasswd},
            {"auth_realm", &cfg.auth_realm},
            {"fcgi_socket", &cfg.fcgi_socket},
            {"react_socket", &cfg.react_socket},
            {"react_prefix", &cfg.react_prefix},
            {"csp", &cfg.csp},
        };
        for (size_t i = 0; i < sizeof(strs) / sizeof(strs[0]); i++) {
            v = map_get(vm, m, strs[i].key, &found);
            if (found && IS_OBJ(v) && AS_OBJ(v)->type == OBJ_STRING) {
                const char *s = obj_string(AS_OBJ(v));
                char *copy = strdup(s);
                if (copy) *strs[i].dst = copy;
            }
        }

        /* LUME_BIND 环境变量覆盖脚本里的 bind: 本地默认 127.0.0.1 是安全
         * 基线(防止裸跑 invest.lume 时对网卡全接口暴露), 容器编排场景
         * (k8s NodePort 从 pod 网络栈访问 pod IP) 需要监听 0.0.0.0,
         * 暴露面由编排层(Namespace/NodePort 绑定)控制。 */
        const char *env_bind = getenv("LUME_BIND");
        if (env_bind && env_bind[0]) {
            char *copy = strdup(env_bind);
            if (copy) cfg.bind_host = copy;
        }
    }

    vm->run_called = true;
    iquest_register(); /* 产品 API 路由(POST /api/settings 等),fork 前注册 */
    /* stdio transport: stdout carries the protocol, so this banner must not
     * land there — it would be read as frame noise by the client. */
    if (cfg.stdio_mode) {
        fprintf(stderr, "[lume] run(): stdio transport (no port bound)\n");
    } else {
        printf("[lume] run(): port=%d workers=%d docroot=%s\n",
               cfg.port > 0 ? cfg.port : DEFAULT_PORT,
               cfg.workers, /* 0 = fork-per-connection (framework default) */
               cfg.docroot ? cfg.docroot : "./www");
        fflush(stdout);
    }

    agenthttpd_run(&cfg);
}

void bridge_init(VM *vm) { g_vm = vm; }