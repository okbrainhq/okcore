/* UTF-8 validation, JSON escaping/writing and response setters. */
#include "ok_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *ok_version(void) { return OK_VERSION; }

void ok__put(ok_buf *b, const char *s, size_t n)
{
    if (b->len < b->cap) {
        size_t room = b->cap - b->len;
        memcpy(b->p + b->len, s, n < room ? n : room);
    }
    b->len += n;
}

void ok__puts(ok_buf *b, const char *s) { ok__put(b, s, strlen(s)); }

/* Strict RFC 3629: no overlongs, no surrogates, max U+10FFFF. */
int ok__utf8_valid(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned c = s[i];
        size_t k;
        unsigned lo = 0x80, hi = 0xBF;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) k = 1;
        else if (c >= 0xE0 && c <= 0xEF) {
            k = 2;
            if (c == 0xE0) lo = 0xA0;
            if (c == 0xED) hi = 0x9F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            k = 3;
            if (c == 0xF0) lo = 0x90;
            if (c == 0xF4) hi = 0x8F;
        } else return 0;
        if (n - i - 1 < k) return 0;
        if (s[i + 1] < lo || s[i + 1] > hi) return 0;
        for (size_t j = 2; j <= k; j++)
            if (s[i + j] < 0x80 || s[i + j] > 0xBF) return 0;
        i += k + 1;
    }
    return 1;
}

int ok__put_escaped(ok_buf *b, const char *src, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *s = (const unsigned char *)src;
    if (!ok__utf8_valid(s, n)) return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned c = s[i];
        char u[6] = { '\\', 'u', '0', '0', 0, 0 };
        switch (c) {
        case '"': ok__put(b, "\\\"", 2); continue;
        case '\\': ok__put(b, "\\\\", 2); continue;
        case '\n': ok__put(b, "\\n", 2); continue;
        case '\r': ok__put(b, "\\r", 2); continue;
        case '\t': ok__put(b, "\\t", 2); continue;
        default: break;
        }
        if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == '&') {
            u[4] = hex[c >> 4];
            u[5] = hex[c & 15];
            ok__put(b, u, 6);
        } else if (c == 0xE2 && s[i + 1] == 0x80 && (s[i + 2] == 0xA8 || s[i + 2] == 0xA9)) {
            ok__put(b, s[i + 2] == 0xA8 ? "\\u2028" : "\\u2029", 6); /* valid => i+2 < n */
            i += 2;
        } else {
            ok__put(b, (const char *)s + i, 1);
        }
    }
    return 0;
}

size_t ok_json_escape(char *dst, size_t cap, const char *src, size_t len)
{
    ok_buf b = { dst, cap, 0 };
    if (!src && len) return (size_t)-1;
    if (ok__put_escaped(&b, src ? src : "", len) != 0) {
        if (cap) dst[0] = '\0';
        return (size_t)-1;
    }
    if (cap) dst[b.len < cap ? b.len : cap - 1] = '\0';
    return b.len;
}

int ok_json_write(char *dst, size_t cap, const ok_json_field *f, size_t count,
                  size_t *out_len)
{
    ok_buf b = { dst, cap, 0 };
    if (!dst || cap == 0 || (count && !f)) { errno = EINVAL; return -1; }
    dst[0] = '\0';
    ok__put(&b, "{", 1);
    for (size_t i = 0; i < count; i++) {
        char num[32];
        if (!f[i].key) { errno = EINVAL; return -1; }
        if (i) ok__put(&b, ",", 1);
        ok__put(&b, "\"", 1);
        if (ok__put_escaped(&b, f[i].key, strlen(f[i].key))) { errno = EINVAL; return -1; }
        ok__put(&b, "\":", 2);
        switch (f[i].type) {
        case OK_JSON_STRING:
            if (!f[i].str) { errno = EINVAL; return -1; }
            ok__put(&b, "\"", 1);
            if (ok__put_escaped(&b, f[i].str, strlen(f[i].str))) { errno = EINVAL; return -1; }
            ok__put(&b, "\"", 1);
            break;
        case OK_JSON_INT:
            snprintf(num, sizeof num, "%lld", f[i].num);
            ok__puts(&b, num);
            break;
        case OK_JSON_BOOL: ok__puts(&b, f[i].flag ? "true" : "false"); break;
        case OK_JSON_NULL: ok__puts(&b, "null"); break;
        default: errno = EINVAL; return -1;
        }
    }
    ok__put(&b, "}", 1);
    if (b.len >= cap) { dst[0] = '\0'; errno = ENOSPC; return -1; }
    dst[b.len] = '\0';
    if (out_len) *out_len = b.len;
    return 0;
}

int ok__status_ok(int s) { return s >= 200 && s <= 599 && s != 204 && s != 205 && s != 304; }

const char *ok__reason(int s)
{
    switch (s) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 422: return "Unprocessable Content";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 505: return "HTTP Version Not Supported";
    default: return "";
    }
}

int ok__header_value_ok(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || (unsigned char)*s >= 0x7F) return 0;
    return 1;
}

int ok__budget_take(ok_budget *b, size_t n)
{
    int rc = 0;
    if (!b) return 0;
    pthread_mutex_lock(&b->mu);
    if (n > b->cap - b->used) rc = -1;
    else b->used += n;
    pthread_mutex_unlock(&b->mu);
    return rc;
}

void ok__budget_give(ok_budget *b, size_t n)
{
    if (!b || !n) return;
    pthread_mutex_lock(&b->mu);
    b->used -= n;
    pthread_mutex_unlock(&b->mu);
}

/* Drop the owned heap body, if any (budget returned). */
static void drop_heap(ok_response *res)
{
    if (!res->heap) return;
    free(res->heap);
    ok__budget_give(res->budget, res->len);
    res->heap = NULL;
}

/* Cache policy, ETag and X- lines belong to the body they were set for. */
static void clear_meta(ok_response *res)
{
    res->immutable = 0;
    res->nextra = 0;
    res->etag[0] = '\0';
    res->extra[0] = '\0';
}

void ok__res_reset(ok_response *res)
{
    drop_heap(res);
    clear_meta(res);
    res->status = 0;
    res->overload = 0;
    res->len = 0;
}

int ok_res_json(ok_response *res, int status, const ok_json_field *fields, size_t count)
{
    size_t n;
    char tmp[OK_MAX_BODY + 1];
    if (!res || !ok__status_ok(status)) { errno = EINVAL; return -1; }
    if (ok_json_write(tmp, sizeof tmp, fields, count, &n) != 0) return -1;
    drop_heap(res);
    clear_meta(res);
    memcpy(res->body, tmp, n);
    res->len = n;
    res->status = status;
    memcpy(res->mime, "application/json", sizeof "application/json");
    return 0;
}

int ok_res_error(ok_response *res, int status, const char *message)
{
    ok_json_field f[] = { OK_JSON_STR("error", message ? message : "error") };
    return ok_res_json(res, status, f, 1);
}

/* Small bodies live in res->body. Larger ones get a fresh heap copy that is
 * reserved in the app budget first; the old body is dropped only after the
 * new one is complete, so `data` may even point into the current body. */
int ok_res_bytes(ok_response *res, int status, const char *mime, const void *data, size_t len)
{
    char *heap = NULL;
    size_t mlen;
    if (!res || !ok__status_ok(status) || !ok__header_value_ok(mime) ||
        (mlen = strlen(mime)) >= sizeof res->mime || (len && !data)) {
        errno = EINVAL;
        return -1;
    }
    if (len > OK_MAX_BYTES) { errno = ENOSPC; return -1; }
    if (len > OK_MAX_BODY) {
        if (ok__budget_take(res->budget, len) != 0) {
            res->overload = 1;
            errno = ENOBUFS;
            return -1;
        }
        if (!(heap = malloc(len))) {
            ok__budget_give(res->budget, len);
            res->overload = 1;
            errno = ENOMEM;
            return -1;
        }
        memcpy(heap, data, len);
        drop_heap(res);
        res->heap = heap;
    } else {
        if (len) memmove(res->body, data, len);
        drop_heap(res);
    }
    clear_meta(res);
    res->len = len;
    res->status = status;
    memcpy(res->mime, mime, mlen + 1);
    return 0;
}

/* Opaque strong tag, sent inside quotes: nothing that needs escaping. */
static int etag_ok(const char *s)
{
    size_t n = 0;
    if (!s) return 0;
    for (; s[n]; n++) {
        int c = (unsigned char)s[n];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              strchr("._~:+/=-", c)))
            return 0;
    }
    return n >= 1 && n <= OK_MAX_ETAG;
}

int ok_res_cache(ok_response *res, const char *etag, int immutable)
{
    if (!res || res->status != 200 || (immutable != 0 && immutable != 1) ||
        (etag && !etag_ok(etag))) {
        errno = EINVAL;
        return -1;
    }
    res->immutable = immutable;
    if (etag) memcpy(res->etag, etag, strlen(etag) + 1);
    else res->etag[0] = '\0';
    return 0;
}

int ok_res_not_modified(ok_response *res, const char *etag)
{
    if (!res || !etag_ok(etag)) { errno = EINVAL; return -1; }
    drop_heap(res);
    clear_meta(res);
    res->status = 304;
    res->len = 0;
    res->mime[0] = '\0';
    res->immutable = 1;
    memcpy(res->etag, etag, strlen(etag) + 1);
    return 0;
}

int ok_res_header(ok_response *res, const char *name, const char *value)
{
    size_t nl, vl, used;
    const char *l;
    if (!res || !res->status || !name || !value || (name[0] != 'X' && name[0] != 'x') ||
        name[1] != '-' || !name[2] || ok__ieq(name, "X-Content-Type-Options")) {
        errno = EINVAL;
        return -1;
    }
    for (nl = 2; name[nl]; nl++) {
        int c = (unsigned char)name[nl];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'))
            break;
    }
    vl = strlen(value);
    if (name[nl] || nl > 64 || vl < 1 || vl > 128 || !ok__header_value_ok(value) ||
        value[0] == ' ' || value[vl - 1] == ' ') {
        errno = EINVAL;
        return -1;
    }
    for (l = res->extra; *l; l = strstr(l, "\r\n") + 2) { /* lines we wrote ourselves */
        size_t k = 0;
        while (k < nl && l[k] != ':' && (l[k] | 32) == (name[k] | 32)) k++;
        if (k == nl && l[k] == ':') { errno = EEXIST; return -1; }
    }
    used = (size_t)(l - res->extra);
    if (res->nextra >= OK_MAX_RES_HEADERS || used + nl + vl + 4 >= sizeof res->extra) {
        errno = ENOSPC;
        return -1;
    }
    memcpy(res->extra + used, name, nl);
    memcpy(res->extra + used + nl, ": ", 2);
    memcpy(res->extra + used + nl + 2, value, vl);
    memcpy(res->extra + used + nl + 2 + vl, "\r\n", 3);
    res->nextra++;
    return 0;
}
