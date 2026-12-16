/* Request accessors and query-string decoding. */
#include "ok_internal.h"

#include <string.h>

const char *ok_req_method(const ok_request *r) { return r ? r->method : ""; }
const char *ok_req_path(const ok_request *r) { return r ? r->path : ""; }
const char *ok_req_query(const ok_request *r) { return r ? r->query : ""; }
const char *ok_req_peer_ipv4(const ok_request *r) { return r ? r->peer : ""; }

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode s[n] into out[cap] (NUL-terminated). */
static int decode(const char *s, size_t n, char *out, size_t cap, size_t *len)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        int c = (unsigned char)s[i];
        if (c == '+') c = ' ';
        else if (c == '%') {
            int hi, lo;
            if (n - i < 3 || (hi = hexval(s[i + 1])) < 0 || (lo = hexval(s[i + 2])) < 0)
                return OK_PARAM_INVALID;
            c = hi * 16 + lo;
            i += 2;
        }
        if (c == 0) return OK_PARAM_INVALID;
        if (o + 1 >= cap) return OK_PARAM_TOO_LONG;
        out[o++] = (char)c;
    }
    out[o] = '\0';
    if (!ok__utf8_valid((const unsigned char *)out, o)) return OK_PARAM_INVALID;
    *len = o;
    return OK_PARAM_OK;
}

/* Does the form-decoded s[n] equal key? Decodes on the fly, so keys of any
 * length compare without a buffer. A malformed escape or a decoded NUL never
 * matches (such a pair is ignored, like any other foreign pair). */
static int key_eq(const char *s, size_t n, const char *key)
{
    const unsigned char *k = (const unsigned char *)key;
    for (size_t i = 0; i < n; i++, k++) {
        int c = (unsigned char)s[i];
        if (c == '+') c = ' ';
        else if (c == '%') {
            int hi, lo;
            if (n - i < 3 || (hi = hexval(s[i + 1])) < 0 || (lo = hexval(s[i + 2])) < 0) return 0;
            c = hi * 16 + lo;
            i += 2;
        }
        if (c == 0 || c != *k) return 0;
    }
    return *k == '\0';
}

int ok_query_param(const char *q, const char *key, char *out, size_t cap, size_t *out_len)
{
    int found = 0, rc = OK_PARAM_MISSING;
    size_t len = 0;
    if (!out || cap == 0 || !key) return OK_PARAM_INVALID;
    out[0] = '\0';
    while (q && *q) {
        const char *end = strchr(q, '&');
        size_t seg = end ? (size_t)(end - q) : strlen(q);
        const char *eq = memchr(q, '=', seg);
        size_t klen = eq ? (size_t)(eq - q) : seg;
        if (seg && key_eq(q, klen, key)) {
            if (found++) { out[0] = '\0'; return OK_PARAM_INVALID; } /* duplicate */
            rc = eq ? decode(eq + 1, seg - klen - 1, out, cap, &len) : (out[0] = '\0', OK_PARAM_OK);
            if (rc != OK_PARAM_OK) { out[0] = '\0'; return rc; }
        }
        q = end ? end + 1 : NULL;
    }
    if (out_len) *out_len = rc == OK_PARAM_OK ? len : 0;
    return rc;
}

int ok_req_param(const ok_request *r, const char *key, char *out, size_t cap, size_t *out_len)
{
    return ok_query_param(r ? r->query : NULL, key, out, cap, out_len);
}
