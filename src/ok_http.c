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

static int ieq(const char *a, const char *b)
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
        if (ieq(name, "host")) nhost++, host = val;
        else if (ieq(name, "origin")) norigin++, origin = val;
        else if (ieq(name, "transfer-encoding")) return 400;
        else if (ieq(name, "content-length") && strcmp(val, "0") != 0) return 400;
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

    req->path = target;
    req->query = "";
    if ((sp = strchr(target, '?')) != NULL) {
        *sp = '\0';
        req->query = sp + 1;
    }
    return 0;
}

size_t ok__head(char *dst, size_t cap, int status, const char *mime, size_t body_len,
                const char *extra)
{
    int n = snprintf(dst, cap,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Cache-Control: no-store\r\n"
                     "X-Content-Type-Options: nosniff\r\n"
                     "Referrer-Policy: no-referrer\r\n"
                     "Cross-Origin-Resource-Policy: same-origin\r\n"
                     "Connection: close\r\n"
                     "%s\r\n",
                     status, ok__reason(status), mime, body_len, extra ? extra : "");
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
