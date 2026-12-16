/* Strict HTTP/1.1 request-head parsing and response-head serialization. */
#include "ok_internal.h"

#include <stdio.h>
#include <string.h>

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

int ok__parse_request(char *buf, size_t len, unsigned port, ok_request *req)
{
    char *p = buf, *end = buf + len, *sp, *target, *line;
    char portstr[8];
    const char *host = NULL, *origin = NULL;
    int nhost = 0, norigin = 0, nheaders = 0;
    size_t tlen;

    /* Known before any validation, so even early error replies omit the body. */
    req->is_head = len >= 5 && memcmp(buf, "HEAD ", 5) == 0;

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
        else if (ok__ieq(name, "transfer-encoding")) return 400;
        else if (ok__ieq(name, "content-length") && strcmp(val, "0") != 0) return 400;
        p = eol + 2;
    }

    snprintf(portstr, sizeof portstr, "%u", port);
    if (nhost != 1 || norigin > 1) return 400;
    if (!authority_ok(host, portstr)) return 403;
    if (origin) {
        const char *r = iprefix(origin, "http://");
        if (!r || !authority_ok(r, portstr)) return 403;
    }
    if (!req->is_head && strcmp(req->method, "GET") != 0) return 405;

    req->headers = line + 10;
    req->headers_len = (size_t)(p - (line + 10));
    req->path = target;
    req->query = "";
    if ((sp = strchr(target, '?')) != NULL) {
        *sp = '\0';
        req->query = sp + 1;
    }
    return 0;
}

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
    "Cross-Origin-Resource-Policy: same-origin\r\n" \
    "Connection: close\r\n"
#define HEAD_ALLOW "Allow: GET, HEAD\r\n"
#define LIT(s) (sizeof(s) - 1)
_Static_assert(63 /* status line: num[64] */ +
                   LIT("Content-Type: ") + OK_MIME_MAX + LIT("\r\nContent-Length: ") + 20 + 2 +
                   LIT(HEAD_IMMUTABLE) + LIT("ETag: \"\"\r\n") + OK_MAX_ETAG + LIT(HEAD_BASE) +
                   LIT(HEAD_ALLOW) + (OK_RES_EXTRA_MAX - 1) + 2 + 1 /* NUL */ <= OK_HEAD_MAX,
               "OK_HEAD_MAX too small for the worst-case reply head");

size_t ok__head(char *dst, size_t cap, int status, const char *mime, size_t body_len,
                const ok_response *meta)
{
    char num[64];
    ok_buf b = { dst, cap, 0 };
    snprintf(num, sizeof num, "HTTP/1.1 %d %s\r\n", status, ok__reason(status));
    ok__puts(&b, num);
    if (status != 304) { /* a 304 describes the cached body: no type, no length */
        snprintf(num, sizeof num, "\r\nContent-Length: %zu\r\n", body_len);
        ok__puts(&b, "Content-Type: ");
        ok__puts(&b, mime);
        ok__puts(&b, num);
    }
    ok__puts(&b, meta && meta->immutable ? HEAD_IMMUTABLE : "Cache-Control: no-store\r\n");
    if (meta && meta->etag[0]) {
        ok__puts(&b, "ETag: \"");
        ok__puts(&b, meta->etag);
        ok__puts(&b, "\"\r\n");
    }
    ok__puts(&b, HEAD_BASE);
    if (status == 405) ok__puts(&b, HEAD_ALLOW);
    if (meta) ok__puts(&b, meta->extra);
    ok__puts(&b, "\r\n");
    if (b.len >= cap) return 0;
    dst[b.len] = '\0';
    return b.len;
}
