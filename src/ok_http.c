/* Strict HTTP/1.1 request-head parsing and response-head serialization. */
#include "ok_internal.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int is_tchar(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c != 0 && strchr("!#$%&'*+-.^_`|~", c) != NULL);
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int ok__ieq(const char *a, const char *b)
{
    while (*a && lower((unsigned char)*a) == lower((unsigned char)*b)) a++, b++;
    return *a == '\0' && *b == '\0';
}

/* Case-insensitive prefix match; returns rest or NULL. */
static const char *iprefix(const char *s, const char *p)
{
    while (*p && lower((unsigned char)*s) == lower((unsigned char)*p)) s++, p++;
    return *p ? NULL : s;
}

/* "127.0.0.1:PORT" or "localhost:PORT", port exactly as bound. The port may
 * be omitted only when it is the scheme default, i.e. bound to 80. */
static int authority_ok(const char *v, const char *port)
{
    const char *r = iprefix(v, "127.0.0.1");
    if (!r) r = iprefix(v, "localhost");
    if (!r) return 0;
    if (*r == '\0') return strcmp(port, "80") == 0;
    return *r == ':' && strcmp(r + 1, port) == 0;
}

/* Methods that reach ok_config.write_handler (RFC 9110 + RFC 4918 WebDAV). */
static const char *const write_methods[] = { "POST", "PUT", "PATCH", "DELETE", "PROPFIND", "PROPPATCH",
                                             "MKCOL", "COPY", "MOVE", "LOCK", "UNLOCK", "OPTIONS" };

int ok__is_write_method(const char *m)
{
    for (size_t i = 0; m && i < sizeof write_methods / sizeof write_methods[0]; i++)
        if (strcmp(m, write_methods[i]) == 0) return 1;
    return 0;
}

static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_hex(int c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_alnum(int c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* Service listener authority syntax (the handler checks the value):
 * ( "[" 2*(HEXDIG / ":" / ".") "]" / 1*(ALPHA / DIGIT / "-" / "." / "_" / "~") )
 * [ ":" 1*5DIGIT <= 65535 ], at most 261 bytes. No userinfo, no
 * percent-escapes, no empty port, nothing a parser could read two ways. */
static int authority_syntax_ok(const char *v)
{
    const char *p = v;
    size_t n = 0;
    if (strlen(v) > 261) return 0;
    if (*p == '[') {
        for (p++; is_hex((unsigned char)*p) || *p == ':' || *p == '.'; p++) n++;
        if (*p != ']' || n < 2) return 0;
        p++;
    } else {
        for (; is_alnum((unsigned char)*p) || (*p && strchr("-._~", *p)); p++) n++;
        if (!n) return 0;
    }
    if (*p == ':') {
        unsigned long port = 0;
        for (n = 0, p++; is_digit((unsigned char)*p); p++)
            if (++n > 5 || (port = port * 10 + (unsigned long)(*p - '0')) > 65535) return 0;
        if (!n) return 0;
    }
    return *p == '\0';
}

/* Request headers a file backend reads as one value: a second line makes the
 * request ambiguous (400) on the service listener. */
static const char *const service_single[] = {
    "destination", "depth", "overwrite", "if", "lock-token", "timeout", "range", "if-range",
    "if-match", "if-none-match", "if-modified-since", "if-unmodified-since", "content-type",
    "content-range", "authorization"
};

/* Methods eligible for opt-in service-listener HTTP/1.1 reuse (exact framing only). */
static int keepalive_method_ok(const char *m)
{
    return strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0 || strcmp(m, "PROPFIND") == 0 ||
           strcmp(m, "POST") == 0 || strcmp(m, "PUT") == 0;
}

/* RFC 9110 §7.6.1 Connection header value: allow only explicit "keep-alive"
 * token(s); reject "close", "upgrade", empty values, or any other token. */
static int connection_keepalive_ok(const char *v)
{
    int any = 0;
    const char *p = v;
    for (;;) {
        const char *tok;
        size_t len;
        while (*p == ' ' || *p == '\t') p++;
        tok = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') {
            if (!is_tchar((unsigned char)*p)) return 0;
            p++;
        }
        len = (size_t)(p - tok);
        if (len != 10 || iprefix(tok, "keep-alive") != tok + 10) return 0;
        any = 1;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') return any;
        if (*p != ',') return 0;
        p++;
    }
}

/* Content-Length = 1*DIGIT; at most 19 digits so it cannot overflow. */
static int parse_length(const char *v, unsigned long long *out)
{
    unsigned long long n = 0;
    size_t i;
    for (i = 0; v[i]; i++) {
        if (v[i] < '0' || v[i] > '9' || i >= 19) return -1;
        n = n * 10 + (unsigned)(v[i] - '0');
    }
    if (i == 0) return -1;
    *out = n;
    return 0;
}

int ok__parse_request(char *buf, size_t len, unsigned port, ok_request *req)
{
    return ok__parse_request_ex(buf, len, port, 0, req);
}

int ok__parse_request_ex(char *buf, size_t len, unsigned port, int flags, ok_request *req)
{
    char *p = buf, *end = buf + len, *sp, *target, *line;
    char portstr[8];
    const char *host = NULL, *origin = NULL, *te = NULL, *cl = NULL, *expect = NULL, *fetch_site = NULL;
    int nhost = 0, norigin = 0, nheaders = 0, nte = 0, ncl = 0, nexpect = 0, nsite = 0, body_ok;
    int writes = flags & OK_PARSE_WRITES, service = writes && (flags & OK_PARSE_SERVICE);
    int browser = 0, dup = 0, crange = 0, ka_forbid = 0;
    unsigned nsingle[sizeof service_single / sizeof service_single[0]] = { 0 };
    size_t tlen;

    /* Known before any validation, so even early error replies omit the body. */
    req->is_head = len >= 5 && memcmp(buf, "HEAD ", 5) == 0;
    req->keepalive_req = 0;

    /* No NUL; every CR must start CRLF and every LF must end one. */
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\0') return 400;
        if (buf[i] == '\r' && (i + 1 >= len || buf[i + 1] != '\n')) return 400;
        if (buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r')) return 400;
    }

    /* request-line = method SP request-target SP HTTP-version CRLF */
    for (sp = p; sp < end && is_tchar((unsigned char)*sp); sp++) {}
    if (sp == p || sp >= end || *sp != ' ') return 400;
    *sp = '\0';
    req->method = p;
    body_ok = writes && ok__is_write_method(p);
    target = sp + 1;
    for (sp = target; sp < end && (unsigned char)*sp > 0x20 && (unsigned char)*sp < 0x7F; sp++) {}
    tlen = (size_t)(sp - target);
    if (tlen > OK_MAX_TARGET) return 414;
    if (tlen == 0 || sp >= end || *sp != ' ' || target[0] != '/' || memchr(target, '#', tlen))
        return 400;
    *sp = '\0';
    line = sp + 1;
    if (end - line < 10 || line[8] != '\r') return 400;
    if (memcmp(line, "HTTP/1.1", 8) != 0) {
        if (memcmp(line, "HTTP/", 5) == 0 && line[5] >= '0' && line[5] <= '9' && line[6] == '.' &&
            line[7] >= '0' && line[7] <= '9')
            return 505;
        return 400;
    }
    p = line + 10;

    /* header-field = field-name ":" OWS field-value OWS CRLF */
    while (p < end && *p != '\r') {
        char *name = p, *colon, *val, *eol;
        for (colon = p; colon < end && is_tchar((unsigned char)*colon); colon++) {}
        if (colon == name || colon >= end || *colon != ':') return 400; /* incl. obs-fold */
        eol = memchr(colon, '\r', (size_t)(end - colon));
        if (!eol) return 400;
        if (++nheaders > OK_MAX_HEADERS) return 431;
        *colon = '\0';
        *eol = '\0';
        val = colon + 1;
        while (*val == ' ' || *val == '\t') val++;
        for (char *q = eol; q > val && (q[-1] == ' ' || q[-1] == '\t');) *--q = '\0';
        for (char *q = val; *q; q++)
            if (((unsigned char)*q < 0x20 && *q != '\t') || *q == 0x7F) return 400;
        if (ok__ieq(name, "host")) nhost++, host = val;
        else if (ok__ieq(name, "origin")) norigin++, origin = val;
        else if (ok__ieq(name, "transfer-encoding")) {
            if (!body_ok) return 400; /* no bodies outside write methods */
            nte++, te = val;
        } else if (ok__ieq(name, "content-length")) {
            if (!body_ok && strcmp(val, "0") != 0) return 400;
            ncl++, cl = val;
        } else if (ok__ieq(name, "expect")) {
            ka_forbid = 1;
            if (body_ok) nexpect++, expect = val;
        } else if (body_ok && ok__ieq(name, "sec-fetch-site")) {
            nsite++, fetch_site = val;
        } else if (ok__ieq(name, "connection")) {
            if (!connection_keepalive_ok(val)) ka_forbid = 1;
        } else if (ok__ieq(name, "upgrade") || ok__ieq(name, "proxy-connection") ||
                   ok__ieq(name, "trailer") || ok__ieq(name, "te")) {
            ka_forbid = 1;
        }
        if (service) {
            /* Fetch metadata marks a browser; Origin is counted below. */
            if (iprefix(name, "sec-fetch-")) browser = 1;
            if (ok__ieq(name, "content-range")) crange = 1;
            for (size_t k = 0; k < sizeof service_single / sizeof service_single[0]; k++)
                if (ok__ieq(name, service_single[k]) && ++nsingle[k] > 1) dup = 1;
        }
        p = eol + 2;
    }

    snprintf(portstr, sizeof portstr, "%u", port);
    if (nhost != 1 || norigin > 1) return 400;
    if (service) {
        /* Values are the handler's policy; only unambiguous syntax here. */
        const char *r = origin ? iprefix(origin, "http://") : NULL;
        if (origin && !r) r = iprefix(origin, "https://");
        if (!authority_syntax_ok(host) || (origin && strcmp(origin, "null") != 0 && (!r || !authority_syntax_ok(r))))
            return 400;
        if (dup || (crange && strcmp(req->method, "PUT") == 0)) return 400;
        if ((origin || browser) && !(flags & OK_PARSE_BROWSER)) return 403;
    } else {
        if (!authority_ok(host, portstr)) return 403;
        if (origin) {
            const char *r = iprefix(origin, "http://");
            if (!r || !authority_ok(r, portstr)) return 403;
        }
    }
    if (!req->is_head && strcmp(req->method, "GET") != 0 && !body_ok) return 405;
    if (body_ok) {
        /* Exactly one unambiguous framing; anything a proxy could read
         * differently (duplicates, lists, CL + TE) is refused. */
        req->is_write = 1;
        if (ncl > 1 || nte > 1 || nexpect > 1 || nsite > 1 || (ncl && nte)) return 400;
        /* Browsers send Sec-Fetch-Site; only same-origin pages and direct
         * navigation ("none") may write. Origin was checked above. */
        if (fetch_site && strcmp(fetch_site, "same-origin") != 0 && strcmp(fetch_site, "none") != 0)
            return 403;
        if (te) {
            if (!ok__ieq(te, "chunked")) return 501;
            req->body_mode = OK_BODY_CHUNKED;
        } else if (cl) {
            if (parse_length(cl, &req->content_length) != 0) return 400;
            req->body_mode = req->content_length ? OK_BODY_LENGTH : OK_BODY_NONE;
        }
        if (expect) {
            if (!ok__ieq(expect, "100-continue")) return 417;
            req->expect_continue = 1;
        }
    }

    req->headers = line + 10;
    req->headers_len = (size_t)(p - (line + 10));
    req->path = target;
    req->query = "";
    if ((sp = strchr(target, '?')) != NULL) {
        *sp = '\0';
        req->query = sp + 1;
    }
    req->keepalive_req = service && !ka_forbid && nte == 0 && ncl <= 1 && !req->expect_continue &&
                         req->body_mode != OK_BODY_CHUNKED && keepalive_method_ok(req->method);
    return 0;
}

int ok_req_body_fd(const ok_request *r) { return r && r->body_size ? r->body_fd : -1; }
size_t ok_req_body_size(const ok_request *r) { return r ? r->body_size : 0; }

int ok_req_header(const ok_request *r, const char *name, char *out, size_t cap)
{
    const char *p, *end, *val = NULL;
    size_t n;
    if (!out || cap == 0) return OK_PARAM_INVALID;
    out[0] = '\0';
    if (!r || !name || !*name) return OK_PARAM_INVALID;
    for (p = name; *p; p++)
        if (!is_tchar((unsigned char)*p)) return OK_PARAM_INVALID;
    for (p = r->headers, end = p ? p + r->headers_len : NULL; p && p < end;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        if (ok__ieq(p, name)) {
            if (val) return OK_PARAM_INVALID; /* duplicate */
            val = p + strlen(p) + 1;
        }
        p = nl ? nl + 1 : end;
    }
    if (!val) return OK_PARAM_MISSING;
    while (*val == ' ' || *val == '\t') val++; /* trailing OWS is already gone */
    for (n = 0; val[n]; n++)
        if (((unsigned char)val[n] < 0x20 && val[n] != '\t') || (unsigned char)val[n] > 0x7E)
            return OK_PARAM_INVALID;
    if (n >= cap) return OK_PARAM_TOO_LONG;
    memcpy(out, val, n + 1);
    return OK_PARAM_OK;
}

#define HEAD_IMMUTABLE "Cache-Control: private, max-age=31536000, immutable\r\n"
#define HEAD_BASE                          \
    "X-Content-Type-Options: nosniff\r\n"  \
    "Referrer-Policy: no-referrer\r\n"     \
    "Cross-Origin-Resource-Policy: same-origin\r\n"
#define HEAD_CLOSE "Connection: close\r\n"
#define HEAD_ALLOW "Allow: GET, HEAD\r\n"
#define HEAD_ALLOW_W \
    "Allow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND, PROPPATCH, MKCOL, COPY, MOVE, LOCK, UNLOCK, " \
    "OPTIONS\r\n"
/* cfg.html_isolation: same-origin document policy for text/html replies. */
#define HEAD_CSP                                                                                   \
    "Content-Security-Policy: default-src 'self'; object-src 'none'; base-uri 'self'; "           \
    "form-action 'self'; frame-ancestors 'self'\r\n"
#define HEAD_COOP "Cross-Origin-Opener-Policy: same-origin\r\n"
/* cfg.html_isolation = OK_HTML_POLICY_BLOB / OK_HTML_POLICY_FORM: strict
 * policy on every reply (any type and status, host errors included). */
#define CSP_STRICT(img, form)                                                                      \
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "          \
    "font-src 'self'; connect-src 'self'; img-src " img "; form-action " form "; "              \
    "frame-ancestors 'none'; base-uri 'none'\r\n"
#define HEAD_CSP_BLOB CSP_STRICT("'self' blob:", "'none'")
#define HEAD_CSP_FORM CSP_STRICT("'self'", "'self'")
#define HEAD_DATE_MAX LIT("Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n")
#define HEAD_RANGES "Accept-Ranges: bytes\r\n"
#define LIT(s) (sizeof(s) - 1)
_Static_assert(63 /* status line: num[64] */ +
                   LIT("Content-Type: ") + OK_MIME_MAX + LIT("\r\nContent-Length: ") + 20 + 2 +
                   LIT(HEAD_RANGES) + LIT("Content-Range: bytes -/\r\n") + 3 * 20 +
                   LIT(HEAD_IMMUTABLE) + LIT("ETag: \"\"\r\n") + OK_MAX_ETAG + LIT(HEAD_BASE) +
                   LIT(HEAD_CLOSE) + LIT(HEAD_ALLOW_W) + LIT(HEAD_CSP_BLOB) + LIT(HEAD_COOP) + HEAD_DATE_MAX +
                   OK_RES_EXTRA_MAX + 2 + 1 /* NUL */ <= OK_HEAD_MAX,
               "OK_HEAD_MAX too small for the worst-case reply head");
_Static_assert(LIT(HEAD_CSP_BLOB) >= LIT(HEAD_CSP) && LIT(HEAD_CSP_BLOB) >= LIT(HEAD_CSP_FORM),
               "the worst case above uses the longest CSP");
_Static_assert(LIT("Content-Range: bytes -/\r\n") + 3 * 20 < 96, "Content-Range fits num[96]");

size_t ok__head(char *dst, size_t cap, int status, const char *mime, size_t body_len,
                const ok_response *meta)
{
    return ok__head_ex(dst, cap, status, mime, body_len, meta, 0);
}

/* text/html, any case, with or without parameters. */
static int is_html(const char *mime)
{
    const char *r = mime ? iprefix(mime, "text/html") : NULL;
    return r && (*r == '\0' || *r == ';' || *r == ' ' || *r == '\t');
}

/* RFC 9110 IMF-fixdate ("Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n") from fixed
 * English names, never the locale. "" if the clock is unusable. Cached per
 * thread for the current second to avoid repeated gmtime_r/snprintf calls. */
static void http_date(char out[HEAD_DATE_MAX + 1])
{
    static const char wd[7][4] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char mo[12][4] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    static _Thread_local int cached_valid;
    static _Thread_local time_t cached_sec;
    static _Thread_local char cached_str[HEAD_DATE_MAX + 1];
    struct tm tm;
    time_t t = time(NULL);
    if (t == (time_t)-1) {
        out[0] = '\0';
        return;
    }
    if (cached_valid && t == cached_sec) {
        memcpy(out, cached_str, HEAD_DATE_MAX + 1);
        return;
    }
    out[0] = '\0';
    if (!gmtime_r(&t, &tm) || tm.tm_year < 70 || tm.tm_year > 9999 - 1900 ||
        tm.tm_wday < 0 || tm.tm_wday > 6 || tm.tm_mon < 0 || tm.tm_mon > 11)
        return;
    if (snprintf(out, HEAD_DATE_MAX + 1, "Date: %s, %02d %s %04d %02d:%02d:%02d GMT\r\n", wd[tm.tm_wday],
                 tm.tm_mday, mo[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min,
                 tm.tm_sec) != (int)HEAD_DATE_MAX) {
        out[0] = '\0';
        return;
    }
    cached_sec = t;
    memcpy(cached_str, out, HEAD_DATE_MAX + 1);
    cached_valid = 1;
}

size_t ok__head_ex(char *dst, size_t cap, int status, const char *mime, size_t body_len,
                   const ok_response *meta, int flags)
{
    const char *extra = meta ? meta->extra : "";
    char num[96];
    ok_buf b = { dst, cap, 0 };
    int kind = meta ? meta->kind : OK_RK_BODY;
    snprintf(num, sizeof num, "HTTP/1.1 %d %s\r\n", status, ok__reason(status));
    ok__puts(&b, num);
    /* A 304 describes the cached body and a 204 has none: no type, no length. */
    if (status != 304 && status != 204) {
        if (mime && *mime) {
            ok__puts(&b, "Content-Type: ");
            ok__puts(&b, mime);
            ok__puts(&b, "\r\n");
        }
        if (kind != OK_RK_SSE) { /* an event stream ends with the connection */
            if (kind == OK_RK_FILE)
                snprintf(num, sizeof num, "Content-Length: %lld\r\n", meta->file_len);
            else if (kind == OK_RK_STREAM)
                snprintf(num, sizeof num, "Content-Length: %llu\r\n", meta->stream_len);
            else
                snprintf(num, sizeof num, "Content-Length: %zu\r\n", body_len);
            ok__puts(&b, num);
        }
    }
    if (kind == OK_RK_FILE) ok__puts(&b, HEAD_RANGES);
    if (meta && meta->crange == 1)
        snprintf(num, sizeof num, "Content-Range: bytes %lld-%lld/%lld\r\n", meta->file_off,
                 meta->file_off + meta->file_len - 1, meta->file_size);
    else if (meta && meta->crange == 2)
        snprintf(num, sizeof num, "Content-Range: bytes */%lld\r\n", meta->file_size);
    if (meta && meta->crange) ok__puts(&b, num);
    ok__puts(&b, meta && meta->immutable ? HEAD_IMMUTABLE : "Cache-Control: no-store\r\n");
    if (meta && meta->etag[0]) {
        ok__puts(&b, "ETag: \"");
        ok__puts(&b, meta->etag);
        ok__puts(&b, "\"\r\n");
    }
    ok__puts(&b, HEAD_BASE);
    if (!(flags & OK_HEAD_KEEPALIVE)) ok__puts(&b, HEAD_CLOSE);
    if (status == 405 && !ok__extra_has(extra, "Allow"))
        ok__puts(&b, flags & OK_HEAD_WRITES ? HEAD_ALLOW_W : HEAD_ALLOW);
    if ((flags & OK_HEAD_HTML_ISOLATION) && status != 304 && status != 204 && is_html(mime)) {
        if (!ok__extra_has(extra, "Content-Security-Policy")) ok__puts(&b, HEAD_CSP);
        if (!ok__extra_has(extra, "Cross-Origin-Opener-Policy")) ok__puts(&b, HEAD_COOP);
    } else if (flags & (OK_HEAD_POLICY_BLOB | OK_HEAD_POLICY_FORM)) {
        if (!ok__extra_has(extra, "Content-Security-Policy"))
            ok__puts(&b, flags & OK_HEAD_POLICY_BLOB ? HEAD_CSP_BLOB : HEAD_CSP_FORM);
        if (!ok__extra_has(extra, "Cross-Origin-Opener-Policy")) ok__puts(&b, HEAD_COOP);
    }
    if ((flags & OK_HEAD_DATE) && !ok__extra_has(extra, "Date")) {
        char date[HEAD_DATE_MAX + 1];
        http_date(date);
        ok__puts(&b, date);
    }
    ok__puts(&b, extra);
    ok__puts(&b, "\r\n");
    if (b.len >= cap) return 0;
    dst[b.len] = '\0';
    return b.len;
}
