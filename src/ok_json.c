/* UTF-8 validation, JSON escaping/writing and response setters. */
#include "ok_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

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
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 207: return "Multi-Status";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 416: return "Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 422: return "Unprocessable Content";
    case 423: return "Locked";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    case 505: return "HTTP Version Not Supported";
    case 507: return "Insufficient Storage";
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

/* Drop the heap body and a file/event-stream fd, if any. */
static void drop_body(ok_response *res)
{
    drop_heap(res);
    if (res->kind != OK_RK_BODY) {
        close(res->fd);
        res->fd = -1;
        res->kind = OK_RK_BODY;
    }
    res->crange = 0;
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
    drop_body(res);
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
    drop_body(res);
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
        drop_body(res);
        res->heap = heap;
    } else {
        if (len) memmove(res->body, data, len);
        drop_body(res);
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
    if (!res || (immutable != 0 && immutable != 1) || (etag && !etag_ok(etag)) ||
        !((res->kind == OK_RK_BODY && res->status == 200) ||
          ((res->kind == OK_RK_FILE || res->kind == OK_RK_STREAM) &&
           (res->status == 200 || res->status == 206)))) {
        errno = EINVAL;
        return -1;
    }
    if (etag && ok__extra_has(res->extra, "ETag")) { errno = EEXIST; return -1; }
    res->immutable = immutable;
    if (etag) memcpy(res->etag, etag, strlen(etag) + 1);
    else res->etag[0] = '\0';
    return 0;
}

int ok_res_not_modified(ok_response *res, const char *etag)
{
    if (!res || !etag_ok(etag)) { errno = EINVAL; return -1; }
    drop_body(res);
    clear_meta(res);
    res->status = 304;
    res->len = 0;
    res->mime[0] = '\0';
    res->immutable = 1;
    memcpy(res->etag, etag, strlen(etag) + 1);
    return 0;
}

/* Standard reply headers an app may add besides X-*, sent in this canonical
 * spelling. None of them frames the body, sets the cache policy or is a host
 * header (ETag is checked against ok_res_cache / ok_res_not_modified;
 * Content-Range and Accept-Ranges are validated and refused on ok_res_file). */
static const char *const std_headers[] = { "DAV", "Allow", "Last-Modified", "Content-Location",
                                           "Location", "Lock-Token", "Retry-After", "ETag",
                                           "Content-Disposition", "Content-Range", "Accept-Ranges" };

/* entity-tag = [ "W/" ] DQUOTE *etagc DQUOTE, etagc = %x21 / %x23-7E */
static int entity_tag_ok(const char *v)
{
    size_t n;
    if (v[0] == 'W' && v[1] == '/') v += 2;
    n = strlen(v);
    if (n < 2 || v[0] != '"' || v[n - 1] != '"') return 0;
    for (size_t i = 1; i + 1 < n; i++)
        if (v[i] == '"' || (unsigned char)v[i] < 0x21 || (unsigned char)v[i] > 0x7E) return 0;
    return 1;
}

/* Parse 1..20 ASCII digits into *out without overflow; 0 on bad input/overflow. */
static size_t parse_u64(const char *s, unsigned long long *out)
{
    unsigned long long n = 0;
    size_t i = 0;
    while (s[i] >= '0' && s[i] <= '9') {
        unsigned d = (unsigned)(s[i] - '0');
        if (n > (~0ULL - d) / 10ULL) return 0;
        n = n * 10ULL + d;
        i++;
    }
    if (i == 0) return 0;
    *out = n;
    return i;
}

/* Validate RFC 9110 §14.4 Content-Range on non-file 206 / 416 replies. */
static int content_range_ok(const ok_response *res, const char *v)
{
    unsigned long long first = 0, last = 0, total = 0, blen;
    size_t n;
    if (strncmp(v, "bytes ", 6) != 0) return 0;
    v += 6;
    if (res->status == 416) {
        if (v[0] != '*' || v[1] != '/') return 0;
        v += 2;
        n = parse_u64(v, &total);
        return n > 0 && v[n] == '\0';
    }
    if (res->status != 206) return 0;
    n = parse_u64(v, &first);
    if (!n || v[n] != '-') return 0;
    v += n + 1;
    n = parse_u64(v, &last);
    if (!n || v[n] != '/' || first > last) return 0;
    v += n + 1;
    if (!(v[0] == '*' && v[1] == '\0')) {
        n = parse_u64(v, &total);
        if (!n || v[n] != '\0' || last >= total) return 0;
    }
    blen = res->kind == OK_RK_STREAM ? res->stream_len : (unsigned long long)res->len;
    return blen > 0 && (last - first) == blen - 1ULL;
}

int ok__extra_has(const char *extra, const char *name)
{
    size_t nl = strlen(name);
    for (const char *l = extra; *l; l = strstr(l, "\r\n") + 2) { /* lines we wrote ourselves */
        size_t k = 0;
        while (k < nl && l[k] != ':' && (l[k] | 32) == (name[k] | 32)) k++;
        if (k == nl && l[k] == ':') return 1;
    }
    return 0;
}

int ok_res_header(ok_response *res, const char *name, const char *value)
{
    size_t nl, vl, used;
    const char *std = NULL;
    if (!res || !res->status || !name || !value) { errno = EINVAL; return -1; }
    for (size_t i = 0; i < sizeof std_headers / sizeof std_headers[0] && !std; i++)
        if (ok__ieq(name, std_headers[i])) std = std_headers[i];
    if (std) {
        name = std; /* canonical spelling */
        nl = strlen(name);
    } else {
        if ((name[0] != 'X' && name[0] != 'x') || name[1] != '-' || !name[2] ||
            ok__ieq(name, "X-Content-Type-Options")) {
            errno = EINVAL;
            return -1;
        }
        for (nl = 2; name[nl]; nl++) {
            int c = (unsigned char)name[nl];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-'))
                break;
        }
    }
    vl = strlen(value);
    if (name[nl] || nl > 64 || vl < 1 || vl > OK_MAX_RES_HEADER_VALUE || !ok__header_value_ok(value) ||
        value[0] == ' ' || value[vl - 1] == ' ' || (std && strcmp(std, "ETag") == 0 && !entity_tag_ok(value))) {
        errno = EINVAL;
        return -1;
    }
    if (std && strcmp(std, "Content-Range") == 0) {
        if (res->crange) { errno = EEXIST; return -1; }
        if (res->kind == OK_RK_FILE || !content_range_ok(res, value)) { errno = EINVAL; return -1; }
    } else if (std && strcmp(std, "Accept-Ranges") == 0) {
        if (res->kind == OK_RK_FILE) { errno = EEXIST; return -1; }
        if (strcmp(value, "bytes") != 0 && strcmp(value, "none") != 0) { errno = EINVAL; return -1; }
    }
    /* One line per name; an ETag line never joins ok_res_cache's tag. */
    if (ok__extra_has(res->extra, name) || (std && strcmp(std, "ETag") == 0 && res->etag[0])) {
        errno = EEXIST;
        return -1;
    }
    used = strlen(res->extra);
    if (res->nextra >= OK_MAX_RES_HEADERS || used + nl + vl + 4 > OK_RES_EXTRA_MAX) {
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

int ok_res_empty(ok_response *res, int status)
{
    if (!res || (status != 204 && !ok__status_ok(status))) { errno = EINVAL; return -1; }
    drop_body(res);
    clear_meta(res);
    res->status = status;
    res->len = 0;
    res->mime[0] = '\0';
    return 0;
}

/* Saturating 1..19+ DIGIT; returns digits consumed. */
static size_t range_num(const char *s, unsigned long long *out)
{
    unsigned long long n = 0;
    size_t i;
    for (i = 0; s[i] >= '0' && s[i] <= '9'; i++)
        n = n > (~0ULL - 9) / 10 ? ~0ULL : n * 10 + (unsigned)(s[i] - '0');
    *out = n;
    return i;
}

/* One "bytes=" range-spec (RFC 9110 14.1.2) against a representation of
 * `size` bytes. 0 = ignore the header (serve everything), 1 = satisfiable
 * [*first, *first + *len), 2 = unsatisfiable (416). */
static int parse_range(const char *v, long long size, long long *first, long long *len)
{
    static const char unit[] = "bytes=";
    unsigned long long a = 0, b = 0, sz = (unsigned long long)size;
    size_t na, nb;
    for (size_t i = 0; i < sizeof unit - 1; i++)
        if ((v[i] | (v[i] >= 'A' && v[i] <= 'Z' ? 32 : 0)) != unit[i]) return 0;
    v += sizeof unit - 1;
    na = range_num(v, &a);
    if (v[na] != '-') return 0; /* also rejects lists: one range only */
    nb = range_num(v + na + 1, &b);
    if (v[na + 1 + nb] != '\0' || (!na && !nb)) return 0;
    if (!na) { /* suffix-range: the last b bytes */
        if (b == 0) return 2;
        if (sz == 0) return 0; /* satisfiable (RFC 9110 14.1.3) but no 206 can say so: 200 */
        if (b > sz) b = sz;
        *first = (long long)(sz - b);
        *len = (long long)b;
        return 1;
    }
    if (nb && b < a) return 0; /* invalid int-range: ignored */
    if (a >= sz) return 2;
    if (!nb || b >= sz) b = sz - 1;
    *first = (long long)a;
    *len = (long long)(b - a + 1);
    return 1;
}

static int dup_owned(ok_response *res, int fd)
{
    int d = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (d < 0 && (errno == EMFILE || errno == ENFILE || errno == ENOMEM)) res->overload = 1;
    return d;
}

static int mime_ok(const char *mime, size_t *mlen)
{
    return ok__header_value_ok(mime) && (*mlen = strlen(mime)) < sizeof ((ok_response *)0)->mime;
}

int ok_res_file(ok_response *res, const ok_request *req, int fd, const char *mime)
{
    struct stat st;
    long long first = 0, len, size;
    size_t mlen = 0;
    int fl, r = 0, d;
    char range[128], ifr[8], probe;
    /* The 0-byte pread also refuses fds that cannot be read (e.g. O_PATH). */
    if (!res || fd < 0 || !mime_ok(mime, &mlen) || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (fl = fcntl(fd, F_GETFL)) < 0 || (fl & O_ACCMODE) == O_WRONLY ||
        pread(fd, &probe, 0, 0) < 0) {
        errno = EINVAL;
        return -1;
    }
    size = (long long)st.st_size;
    len = size;
    if (req && req->method && (strcmp(req->method, "GET") == 0 || strcmp(req->method, "HEAD") == 0) &&
        ok_req_header(req, "Range", range, sizeof range) == OK_PARAM_OK &&
        ok_req_header(req, "If-Range", ifr, sizeof ifr) == OK_PARAM_MISSING)
        r = parse_range(range, size, &first, &len);
    if (r == 2) {
        if (ok_res_error(res, 416, "range not satisfiable") != 0) return -1;
        res->crange = 2;
        res->file_size = size;
        return 0;
    }
    if ((d = dup_owned(res, fd)) < 0) return -1;
    drop_body(res);
    clear_meta(res);
    res->kind = OK_RK_FILE;
    res->fd = d;
    res->file_off = first;
    res->file_len = len;
    res->file_size = size;
    res->crange = r == 1;
    res->status = r == 1 ? 206 : 200;
    res->len = 0;
    memcpy(res->mime, mime, mlen + 1);
    return 0;
}

/* Readable pipe or AF_UNIX stream socket; a 0-byte read never blocks and
 * refuses fds that cannot be read (e.g. O_PATH or write-only). */
static int stream_fd_ok(int fd)
{
    struct stat st;
    int fl;
    char probe;
    if (fd < 0 || fstat(fd, &st) != 0 || (fl = fcntl(fd, F_GETFL)) < 0 ||
        (fl & O_ACCMODE) == O_WRONLY || read(fd, &probe, 0) < 0)
        return 0;
    if (S_ISFIFO(st.st_mode)) return 1;
    if (S_ISSOCK(st.st_mode)) {
        struct sockaddr_storage sa;
        socklen_t sl = sizeof sa;
        int type = 0;
        socklen_t tl = sizeof type;
        return getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) == 0 && type == SOCK_STREAM &&
               getsockname(fd, (struct sockaddr *)&sa, &sl) == 0 && sa.ss_family == AF_UNIX;
    }
    return 0;
}

static int dup_nonblock(ok_response *res, int fd)
{
    int fl, d = dup_owned(res, fd);
    if (d < 0) return -1;
    if ((fl = fcntl(d, F_GETFL)) < 0 || fcntl(d, F_SETFL, fl | O_NONBLOCK) < 0) {
        int e = errno;
        close(d);
        errno = e;
        return -1;
    }
    return d;
}

int ok_res_sse(ok_response *res, int read_fd)
{
    static const char mime[] = "text/event-stream";
    int d;
    if (!res || !stream_fd_ok(read_fd)) { errno = EINVAL; return -1; }
    if ((d = dup_nonblock(res, read_fd)) < 0) return -1;
    drop_body(res);
    clear_meta(res);
    res->kind = OK_RK_SSE;
    res->fd = d;
    res->status = 200;
    res->len = 0;
    memcpy(res->mime, mime, sizeof mime);
    return 0;
}

int ok_res_stream(ok_response *res, int status, int read_fd, unsigned long long length,
                  const char *mime)
{
    size_t mlen = 0;
    int d;
    if (!res || (status != 200 && status != 206) || (status == 206 && length == 0) ||
        !mime_ok(mime, &mlen) || !stream_fd_ok(read_fd)) {
        errno = EINVAL;
        return -1;
    }
    if ((d = dup_nonblock(res, read_fd)) < 0) return -1;
    drop_body(res);
    clear_meta(res);
    res->kind = OK_RK_STREAM;
    res->fd = d;
    res->status = status;
    res->stream_len = length;
    res->len = 0;
    memcpy(res->mime, mime, mlen + 1);
    return 0;
}
