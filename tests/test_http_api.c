/* OkCore 0.2 consumer HTTP API: ok_req_header, ok_res_cache,
 * ok_res_not_modified and ok_res_header. White-box setter checks, then raw
 * HTTP against in-process servers (inline and with workers), GET and HEAD.
 * Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: struct ok_response, ok__parse_request */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int g_run, g_fail;

#define CHECK(name, cond)                                                  \
    do {                                                                   \
        int ok_ = (cond);                                                  \
        g_run++;                                                           \
        if (!ok_) g_fail++;                                                \
        printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));      \
        if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        fflush(stdout);                                                    \
    } while (0)

#define BIG (64 * 1024 + 3)
static unsigned char g_big[OK_MAX_BYTES];

/* ------------------------------------------------------------ white-box */

static int parse(char *buf, ok_request *req)
{
    memset(req, 0, sizeof *req);
    return ok__parse_request(buf, strlen(buf), 8080, req);
}

static void test_req_header_unit(void)
{
    char buf[1024], out[16];
    ok_request req;
    snprintf(buf, sizeof buf,
             "GET /x?a=1 HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nx-okdisk-admin:  \t1 \t \r\n"
             "Sec-Fetch-Site:same-origin\r\nEmpty:\r\nSpaces:   \r\nDup: a\r\nDUP: b\r\n"
             "Long: 0123456789abcdef\r\nInner: a  b\tc\r\nHigh: caf\xc3\xa9\r\n\r\n");
    CHECK("parse ok", parse(buf, &req) == 0);
    CHECK("case-insensitive, OWS trimmed",
          ok_req_header(&req, "X-OKDisk-Admin", out, sizeof out) == OK_PARAM_OK && strcmp(out, "1") == 0);
    CHECK("no OWS", ok_req_header(&req, "sec-fetch-site", out, sizeof out) == OK_PARAM_OK &&
                        strcmp(out, "same-origin") == 0);
    CHECK("empty value is OK", ok_req_header(&req, "empty", out, sizeof out) == OK_PARAM_OK && !out[0]);
    CHECK("whitespace-only value is OK and empty",
          ok_req_header(&req, "Spaces", out, sizeof out) == OK_PARAM_OK && !out[0]);
    CHECK("inner spaces/tabs kept", ok_req_header(&req, "inner", out, sizeof out) == OK_PARAM_OK &&
                                        strcmp(out, "a  b\tc") == 0);
    strcpy(out, "junk");
    CHECK("missing", ok_req_header(&req, "If-None-Match", out, sizeof out) == OK_PARAM_MISSING && !out[0]);
    strcpy(out, "junk");
    CHECK("duplicate (any case) invalid", ok_req_header(&req, "dup", out, sizeof out) == OK_PARAM_INVALID &&
                                              !out[0]);
    strcpy(out, "junk");
    CHECK("too long (16 bytes, cap 16)", ok_req_header(&req, "long", out, sizeof out) == OK_PARAM_TOO_LONG &&
                                             !out[0]);
    {
        char big[17];
        CHECK("exact fit", ok_req_header(&req, "long", big, sizeof big) == OK_PARAM_OK &&
                               strcmp(big, "0123456789abcdef") == 0);
    }
    CHECK("obs-text invalid", ok_req_header(&req, "high", out, sizeof out) == OK_PARAM_INVALID);
    CHECK("Host readable", ok_req_header(&req, "host", out, sizeof out) == OK_PARAM_OK &&
                               strcmp(out, "127.0.0.1:8080") == 0);
    CHECK("bad name invalid", ok_req_header(&req, "Dup:", out, sizeof out) == OK_PARAM_INVALID &&
                                  ok_req_header(&req, "", out, sizeof out) == OK_PARAM_INVALID &&
                                  ok_req_header(&req, NULL, out, sizeof out) == OK_PARAM_INVALID);
    CHECK("bad out invalid", ok_req_header(&req, "host", NULL, 4) == OK_PARAM_INVALID &&
                                 ok_req_header(&req, "host", out, 0) == OK_PARAM_INVALID);
    CHECK("NULL req invalid", ok_req_header(NULL, "host", out, sizeof out) == OK_PARAM_INVALID);
    memset(&req, 0, sizeof req);
    CHECK("request without headers -> missing",
          ok_req_header(&req, "host", out, sizeof out) == OK_PARAM_MISSING);
}

static void test_res_unit(void)
{
    static ok_response res; /* large: keep off the stack */
    ok_budget b;
    memset(&res, 0, sizeof res);
    memset(&b, 0, sizeof b);
    pthread_mutex_init(&b.mu, NULL);
    b.cap = OK_MAX_REPLY_MEMORY;
    res.budget = &b;

    errno = 0;
    CHECK("cache before body: EINVAL", ok_res_cache(&res, "v1", 1) == -1 && errno == EINVAL);
    CHECK("header before body: EINVAL", ok_res_header(&res, "X-A", "1") == -1 && errno == EINVAL);
    CHECK("error body then cache: EINVAL (not 200)",
          ok_res_error(&res, 404, "x") == 0 && ok_res_cache(&res, "v1", 1) == -1 && errno == EINVAL);
    CHECK("200 body + cache", ok_res_bytes(&res, 200, "image/jpeg", g_big, BIG) == 0 &&
                                  ok_res_cache(&res, "v1-AZaz09._~:+/=", 1) == 0 && res.immutable &&
                                  strcmp(res.etag, "v1-AZaz09._~:+/=") == 0 && b.used == BIG);
    {
        static const char *bad[] = { "", "\"v1\"", "a b", "a,b", "a\r\nX: y", "caf\xc3\xa9",
                                     ("0123456789012345678901234567890123456789012345678901234567890123"
                                      "01234567890123456789012345678901x") };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad); i++) {
            errno = 0;
            if (ok_res_cache(&res, bad[i], 0) != -1 || errno != EINVAL) all = 0;
            if (ok_res_not_modified(&res, bad[i]) != -1 || errno != EINVAL) all = 0;
        }
        CHECK("bad etags rejected, response kept",
              all && res.status == 200 && res.immutable && strcmp(res.etag, "v1-AZaz09._~:+/=") == 0 &&
                  res.heap && b.used == BIG);
        CHECK("96-byte etag ok", ok_res_cache(&res, bad[OK_COUNTOF(bad) - 1] + 1, 1) == 0);
    }
    CHECK("immutable must be 0/1", ok_res_cache(&res, "v1", 2) == -1 && errno == EINVAL &&
                                       ok_res_cache(&res, "v1", -1) == -1);
    CHECK("etag NULL, no-store", ok_res_cache(&res, NULL, 0) == 0 && !res.immutable && !res.etag[0]);
    CHECK("set again", ok_res_cache(&res, "v2", 1) == 0);

    {
        static const char *bad_names[] = { "X-", "Y-A", "XA", "X-A:", "X-A B", "X-A\r\n", "X_A", "X-\xc3\xa9",
                                           "x-content-type-options", "Content-Type", "Set-Cookie", "",
                                           "X-012345678901234567890123456789012345678901234567890123456789012" };
        static const char *bad_vals[] = { "", " 1", "1 ", "a\r\nX-B: c", "a\tb", "caf\xc3\xa9" };
        static char long_val[OK_MAX_RES_HEADER_VALUE + 2];
        int all = 1;
        memset(long_val, 'v', OK_MAX_RES_HEADER_VALUE + 1);
        long_val[OK_MAX_RES_HEADER_VALUE + 1] = '\0';
        for (size_t i = 0; i < OK_COUNTOF(bad_names); i++)
            if (ok_res_header(&res, bad_names[i], "1") != -1 || errno != EINVAL) all = 0;
        for (size_t i = 0; i < OK_COUNTOF(bad_vals); i++)
            if (ok_res_header(&res, "X-A", bad_vals[i]) != -1 || errno != EINVAL) all = 0;
        if (ok_res_header(&res, "X-A", long_val) != -1 || errno != EINVAL) all = 0;
        if (ok_res_header(&res, NULL, "1") != -1 || ok_res_header(&res, "X-A", NULL) != -1) all = 0;
        CHECK("bad header names/values: EINVAL, nothing added", all && res.nextra == 0 && !res.extra[0]);
        CHECK("OK_MAX_RES_HEADER_VALUE-byte value ok", ok_res_header(&res, "X-Long", long_val + 1) == 0 && res.nextra == 1);
    }
    CHECK("X-OKPhotos-Rev added", ok_res_header(&res, "X-OKPhotos-Rev", "42") == 0 && res.nextra == 2);
    CHECK("duplicate (case-insensitive): EEXIST",
          ok_res_header(&res, "x-okphotos-REV", "43") == -1 && errno == EEXIST &&
              ok_res_header(&res, "X-Long", "1") == -1 && errno == EEXIST);
    CHECK("prefix name is not a duplicate", ok_res_header(&res, "X-OKPhotos", "1") == 0 &&
                                                ok_res_header(&res, "X-OKPhotos-Rev2", "1") == 0);
    {
        int all = 1;
        char n[16];
        for (int i = 4; i < OK_MAX_RES_HEADERS; i++) {
            snprintf(n, sizeof n, "X-F%d", i);
            if (ok_res_header(&res, n, "1") != 0) all = 0;
        }
        CHECK("OK_MAX_RES_HEADERS (16) lines fit", all && res.nextra == OK_MAX_RES_HEADERS);
    }
    CHECK("17th header: ENOSPC", ok_res_header(&res, "X-E", "1") == -1 && errno == ENOSPC &&
                                     res.nextra == OK_MAX_RES_HEADERS);
    CHECK("extra lines exact", strstr(res.extra, "X-OKPhotos-Rev: 42\r\nX-OKPhotos: 1\r\nX-OKPhotos-Rev2: 1\r\n") != NULL);
    {
        static char head[OK_HEAD_MAX];
        size_t n = ok__head(head, sizeof head, 200, res.mime, res.len, &res);
        CHECK("head with 16 extras (one of 1024 bytes) + etag fits",
              n > 0 && strstr(head, "ETag: \"v2\"\r\n") && !strstr(head, "no-store") &&
                  strstr(head, "\r\nX-F15: 1\r\n\r\n"));
    }
    {
        /* Worst-case head: longest reason, OK_MIME_MAX type, 20-digit length,
         * immutable, OK_MAX_ETAG tag, full extras. */
        static ok_response w;
        static char head[OK_HEAD_MAX];
        char mime[OK_MIME_MAX + 1];
        size_t n;
        memset(mime, 'm', OK_MIME_MAX);
        mime[OK_MIME_MAX] = '\0';
        w.immutable = 1;
        memset(w.etag, 'e', OK_MAX_ETAG);
        memset(w.extra, 'x', OK_RES_EXTRA_MAX - 2);
        memcpy(w.extra + OK_RES_EXTRA_MAX - 2, "\r\n", 3); /* all OK_RES_EXTRA_MAX bytes */
        n = ok__head(head, sizeof head, 431, mime, (size_t)-1, &w);
        CHECK("worst-case head fits OK_HEAD_MAX", n > 0 && n < sizeof head && strstr(head, "\r\n\r\n"));
    }
    ok__res_reset(&res);
    {
        /* 64-byte names + 1024-byte values: 1092-byte lines, 7 fit (7644). */
        static char v[OK_MAX_RES_HEADER_VALUE + 1];
        char name[65];
        int a = ok_res_bytes(&res, 200, "a/b", "x", 1) == 0, b2;
        memset(v, 'v', OK_MAX_RES_HEADER_VALUE);
        memset(name, 'A', 64);
        name[0] = 'X', name[1] = '-', name[64] = '\0';
        for (int i = 0; i < 7; i++) {
            name[63] = (char)('1' + i);
            if (ok_res_header(&res, name, v) != 0) a = 0;
        }
        name[63] = '8';
        errno = 0;
        b2 = ok_res_header(&res, name, v) == -1 && errno == ENOSPC;
        CHECK("byte budget: ENOSPC before 16 lines", a && b2 && res.nextra == 7 &&
                                                         strlen(res.extra) == 7 * 1092);
        /* 7644 + 64 + 2 + 480 + 2 = 8192 = exactly OK_RES_EXTRA_MAX bytes. */
        errno = 0;
        b2 = ok_res_header(&res, name, v + OK_MAX_RES_HEADER_VALUE - 481) == -1 && errno == ENOSPC &&
             res.nextra == 7;
        a = ok_res_header(&res, name, v + OK_MAX_RES_HEADER_VALUE - 480) == 0 && res.nextra == 8;
        CHECK("byte budget: exactly OK_MAX_RES_HEADER_BYTES fit, one over is ENOSPC",
              a && b2 && OK_RES_EXTRA_MAX == OK_MAX_RES_HEADER_BYTES && strlen(res.extra) == OK_RES_EXTRA_MAX &&
                  res.extra[OK_RES_EXTRA_MAX] == '\0');
        errno = 0;
        CHECK("full byte budget: next header ENOSPC", ok_res_header(&res, "X-B", "1") == -1 && errno == ENOSPC);
        {
            static char head[OK_HEAD_MAX];
            size_t n = ok__head_ex(head, sizeof head, 405, res.mime, res.len, &res,
                                   OK_HEAD_WRITES | OK_HEAD_HTML_ISOLATION);
            CHECK("full 8192-byte extras render once, after the base headers",
                  n > OK_MAX_RES_HEADER_BYTES && n < sizeof head && strstr(head, "Connection: close\r\nAllow: ") &&
                      strstr(head, res.extra) && strcmp(head + n - 4, "\r\n\r\n") == 0);
        }
    }
    ok__res_reset(&res);

    /* Every successful body setter clears the metadata; a failed one keeps it. */
    CHECK("prep", ok_res_bytes(&res, 200, "image/jpeg", g_big, BIG) == 0 && ok_res_cache(&res, "v1", 1) == 0 &&
                      ok_res_header(&res, "X-OKPhotos-Rev", "1") == 0);
    CHECK("failed setter keeps metadata",
          ok_res_bytes(&res, 200, "a/b", g_big, OK_MAX_BYTES + 1) == -1 && res.immutable && res.nextra == 1);
    CHECK("error overwrite clears metadata and heap",
          ok_res_error(&res, 404, "gone") == 0 && !res.immutable && !res.etag[0] && !res.extra[0] &&
              !res.nextra && !res.heap && b.used == 0);
    CHECK("prep 2", ok_res_bytes(&res, 200, "image/jpeg", g_big, BIG) == 0 && ok_res_cache(&res, "v1", 0) == 0 &&
                        ok_res_header(&res, "X-OKPhotos-Rev", "1") == 0 && b.used == BIG);
    CHECK("not_modified frees heap, sets 304 immutable, clears extras",
          ok_res_not_modified(&res, "v9") == 0 && res.status == 304 && !res.heap && res.len == 0 &&
              b.used == 0 && res.immutable && strcmp(res.etag, "v9") == 0 && !res.nextra && !res.extra[0]);
    CHECK("header after 304 ok", ok_res_header(&res, "X-OKPhotos-Rev", "2") == 0);
    CHECK("cache after 304: EINVAL", ok_res_cache(&res, "v1", 1) == -1 && errno == EINVAL);
    {
        char head[1024];
        size_t n = ok__head(head, sizeof head, 304, res.mime, 0, &res);
        CHECK("304 head exact",
              n > 0 && strcmp(head, "HTTP/1.1 304 Not Modified\r\n"
                                    "Cache-Control: private, max-age=31536000, immutable\r\n"
                                    "ETag: \"v9\"\r\n"
                                    "X-Content-Type-Options: nosniff\r\n"
                                    "Referrer-Policy: no-referrer\r\n"
                                    "Cross-Origin-Resource-Policy: same-origin\r\n"
                                    "Connection: close\r\n"
                                    "X-OKPhotos-Rev: 2\r\n\r\n") == 0);
    }
    CHECK("json after 304 resets to normal",
          ok_res_error(&res, 200, "x") == 0 && res.status == 200 && !res.immutable && !res.etag[0]);
    ok__res_reset(&res);
    CHECK("NULL res", ok_res_cache(NULL, "v", 1) == -1 && ok_res_not_modified(NULL, "v") == -1 &&
                          ok_res_header(NULL, "X-A", "1") == -1);
    pthread_mutex_destroy(&b.mu);
}

/* ------------------------------------------------------------ server */

/* /hdr: echo what ok_req_header returns for the consumer's headers. */
static int h_hdr(const ok_request *req, ok_response *res, void *user)
{
    char admin[8], site[32], inm[80];
    int ra = ok_req_header(req, "X-OKDisk-Admin", admin, sizeof admin);
    int rs = ok_req_header(req, "Sec-Fetch-Site", site, sizeof site);
    int ri = ok_req_header(req, "If-None-Match", inm, sizeof inm);
    ok_json_field f[] = { OK_JSON_NUM("a", ra), OK_JSON_STR("av", admin), OK_JSON_NUM("s", rs),
                          OK_JSON_STR("sv", site), OK_JSON_NUM("i", ri), OK_JSON_STR("iv", inm) };
    (void)user;
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

/* /photo: revalidating immutable photo with a revision header.
 * ?big=1 uses a heap body; ?mode=err overwrites with 404 after caching;
 * ?mode=fail sets everything then fails; ?mode=nostore keeps no-store. */
static int h_photo(const ok_request *req, ok_response *res, void *user)
{
    char inm[80], mode[16];
    int big = 0;
    (void)user;
    if (ok_req_param(req, "mode", mode, sizeof mode, NULL) != OK_PARAM_OK) mode[0] = '\0';
    if (ok_req_param(req, "big", inm, sizeof inm, NULL) == OK_PARAM_OK) big = inm[0] == '2' ? 2 : 1;
    if (ok_req_header(req, "If-None-Match", inm, sizeof inm) == OK_PARAM_OK && strcmp(inm, "\"p7\"") == 0) {
        if (ok_res_not_modified(res, "p7") != 0) return -1;
        return ok_res_header(res, "X-OKPhotos-Rev", "7");
    }
    if (ok_res_bytes(res, 200, "image/jpeg", big ? g_big : (const unsigned char *)"JPEG",
                     big == 2 ? OK_MAX_BYTES : big ? BIG : 4) != 0 ||
        ok_res_cache(res, "p7", strcmp(mode, "nostore") != 0) != 0 ||
        ok_res_header(res, "X-OKPhotos-Rev", "7") != 0)
        return -1;
    if (strcmp(mode, "err") == 0) return ok_res_error(res, 404, "gone");
    if (strcmp(mode, "fail") == 0) return -1;
    return 0;
}

/* /real: OkPhotos-shaped ETag t-<64 hex>-<int64> (86 bytes, 88 quoted). */
#define REAL_ETAG "t-0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef-9223372036854775807"
static int h_real(const ok_request *req, ok_response *res, void *user)
{
    char inm[OK_MAX_ETAG + 3];
    (void)user;
    if (ok_req_header(req, "If-None-Match", inm, sizeof inm) == OK_PARAM_OK &&
        strcmp(inm, "\"" REAL_ETAG "\"") == 0)
        return ok_res_not_modified(res, REAL_ETAG) != 0 ? -1 : ok_res_header(res, "X-OKPhotos-Rev", "9223372036854775807");
    if (ok_res_bytes(res, 200, "image/jpeg", "JPEG", 4) != 0 || ok_res_cache(res, REAL_ETAG, 1) != 0)
        return -1;
    return ok_res_header(res, "X-OKPhotos-Rev", "9223372036854775807");
}

/* /two: 304 then overwritten by a fresh 200 body (no cache call). */
static int h_two(const ok_request *req, ok_response *res, void *user)
{
    (void)req, (void)user;
    if (ok_res_not_modified(res, "x") != 0 || ok_res_header(res, "X-Old", "1") != 0) return -1;
    return ok_res_bytes(res, 200, "text/plain", "fresh", 5);
}

static const ok_route routes[] = { { "/hdr", h_hdr }, { "/photo", h_photo }, { "/two", h_two }, { "/real", h_real } };
static const ok_asset assets[] = { { "/a.txt", "text/plain", (const unsigned char *)"asset", 5 } };

typedef struct server {
    ok_app *app;
    pthread_t th;
    int rc;
    unsigned port;
} server;

static void *run_main(void *arg)
{
    server *s = arg;
    s->rc = ok_app_run(s->app);
    return NULL;
}

static int srv_start(server *s, unsigned workers)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    memset(&cfg, 0, sizeof cfg);
    cfg.routes = routes;
    cfg.route_count = OK_COUNTOF(routes);
    cfg.assets = assets;
    cfg.asset_count = OK_COUNTOF(assets);
    cfg.workers = workers;
    if (!(s->app = ok_app_open(&cfg))) return -1;
    s->port = ok_app_port(s->app);
    if (pthread_create(&s->th, NULL, run_main, s) != 0) {
        ok_app_free(s->app);
        return -1;
    }
    return 0;
}

static int srv_stop(server *s)
{
    ok_app_stop(s->app);
    pthread_join(s->th, NULL);
    ok_app_free(s->app);
    return s->rc;
}

/* ------------------------------------------------------------ client */

typedef struct hresp {
    int status;
    char *buf;  /* whole reply, NUL-terminated */
    size_t len;
    char head[2048]; /* header block incl. final CRLF CRLF, NUL-terminated */
    const char *body;
    size_t body_len;
} hresp;

/* Send `extra` header lines (each ending in CRLF) and read to EOF. */
static int fetch(unsigned port, const char *method, const char *target, const char *extra, hresp *r)
{
    struct sockaddr_in sa;
    struct timeval tv = { 10, 0 };
    char req[2048];
    size_t cap = 1 << 16;
    int fd, n;
    char *e;
    memset(r, 0, sizeof *r);
    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    n = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s\r\n", method, target, port,
                 extra ? extra : "");
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || send(fd, req, (size_t)n, MSG_NOSIGNAL) != n ||
        !(r->buf = malloc(cap))) {
        close(fd);
        return -1;
    }
    for (;;) {
        ssize_t k;
        if (r->len + 1 >= cap) {
            char *nb = realloc(r->buf, cap * 2);
            if (!nb) break;
            r->buf = nb, cap *= 2;
        }
        if ((k = recv(fd, r->buf + r->len, cap - 1 - r->len, 0)) <= 0) break;
        r->len += (size_t)k;
    }
    close(fd);
    r->buf[r->len] = '\0';
    if (sscanf(r->buf, "HTTP/1.1 %d", &r->status) != 1) r->status = 0;
    if ((e = strstr(r->buf, "\r\n\r\n")) != NULL && (size_t)(e + 4 - r->buf) < sizeof r->head) {
        memcpy(r->head, r->buf, (size_t)(e + 4 - r->buf));
        r->body = e + 4;
        r->body_len = r->len - (size_t)(r->body - r->buf);
    }
    return 0;
}

static int has(const hresp *r, const char *line) { return strstr(r->head, line) != NULL; }

static int body_is(const hresp *r, const char *s)
{
    return r->body && r->body_len == strlen(s) && memcmp(r->body, s, r->body_len) == 0;
}

#define IMM "\r\nCache-Control: private, max-age=31536000, immutable\r\n"
#define NOSTORE "\r\nCache-Control: no-store\r\n"

static void test_http(unsigned workers)
{
    server s;
    hresp r;
    char name[160];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)

    if (srv_start(&s, workers) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    fetch(s.port, "GET", "/hdr",
          "x-okdisk-admin: \t1 \r\nSEC-FETCH-SITE: same-origin\r\nIf-None-Match: \"p7\", W/\"q\"\r\n", &r);
    CHECK(T("headers read case-insensitively, trimmed"),
          r.status == 200 && body_is(&r, "{\"a\":0,\"av\":\"1\",\"s\":0,\"sv\":\"same-origin\",\"i\":0,"
                                         "\"iv\":\"\\\"p7\\\", W/\\\"q\\\"\"}"));
    free(r.buf);
    fetch(s.port, "GET", "/hdr", "X-OKDisk-Admin: 1\r\nx-okdisk-admin: 1\r\nX-OKDisk-Admin: 12345678\r\n", &r);
    CHECK(T("duplicate -> invalid, missing, (s,i)"),
          r.status == 200 && body_is(&r, "{\"a\":-1,\"av\":\"\",\"s\":1,\"sv\":\"\",\"i\":1,\"iv\":\"\"}"));
    free(r.buf);
    fetch(s.port, "GET", "/hdr", "X-OKDisk-Admin: 12345678\r\nSec-Fetch-Site: cross-\xff\r\n", &r);
    CHECK(T("too long and obs-text"),
          r.status == 200 && body_is(&r, "{\"a\":-2,\"av\":\"\",\"s\":-1,\"sv\":\"\",\"i\":1,\"iv\":\"\"}"));
    free(r.buf);

    for (int head = 0; head < 2; head++) {
        const char *m = head ? "HEAD" : "GET";
        char what[64];
        snprintf(what, sizeof what, "%s photo 200", m);
        fetch(s.port, m, "/photo", NULL, &r);
        CHECK(T(what), r.status == 200 && has(&r, IMM) && has(&r, "\r\nETag: \"p7\"\r\n") &&
                           has(&r, "\r\nX-OKPhotos-Rev: 7\r\n") && !has(&r, "no-store") &&
                           has(&r, "\r\nContent-Type: image/jpeg\r\nContent-Length: 4\r\n") &&
                           has(&r, "\r\nX-Content-Type-Options: nosniff\r\n") &&
                           (head ? r.body_len == 0 : body_is(&r, "JPEG")));
        free(r.buf);
        snprintf(what, sizeof what, "%s photo 304", m);
        fetch(s.port, m, "/photo?big=1", "If-None-Match:  \"p7\"  \r\n", &r);
        CHECK(T(what), r.status == 304 && has(&r, "HTTP/1.1 304 Not Modified\r\n") && has(&r, IMM) &&
                           has(&r, "\r\nETag: \"p7\"\r\n") && has(&r, "\r\nX-OKPhotos-Rev: 7\r\n") &&
                           !has(&r, "\r\nContent-Length:") && !has(&r, "\r\nContent-Type:") && r.body_len == 0 &&
                           has(&r, "\r\nConnection: close\r\n"));
        free(r.buf);
        snprintf(what, sizeof what, "%s real-length ETag 200", m);
        fetch(s.port, m, "/real", NULL, &r);
        CHECK(T(what), r.status == 200 && has(&r, IMM) && has(&r, "\r\nETag: \"" REAL_ETAG "\"\r\n") &&
                           has(&r, "\r\nX-OKPhotos-Rev: 9223372036854775807\r\n") &&
                           has(&r, "\r\nContent-Length: 4\r\n") && (head ? r.body_len == 0 : body_is(&r, "JPEG")));
        free(r.buf);
        snprintf(what, sizeof what, "%s real-length ETag 304", m);
        fetch(s.port, m, "/real", "If-None-Match: \"" REAL_ETAG "\"\r\n", &r);
        CHECK(T(what), r.status == 304 && has(&r, IMM) && has(&r, "\r\nETag: \"" REAL_ETAG "\"\r\n") &&
                           has(&r, "\r\nX-OKPhotos-Rev: 9223372036854775807\r\n") &&
                           !has(&r, "\r\nContent-Length:") && !has(&r, "\r\nContent-Type:") && r.body_len == 0);
        free(r.buf);
        snprintf(what, sizeof what, "%s photo big (heap) cached", m);
        fetch(s.port, m, "/photo?big=1", "If-None-Match: \"other\"\r\n", &r);
        CHECK(T(what), r.status == 200 && has(&r, IMM) && has(&r, "\r\nETag: \"p7\"\r\n") &&
                           has(&r, "\r\nX-OKPhotos-Rev: 7\r\n") && has(&r, "\r\nContent-Length: 65539\r\n") &&
                           (head ? r.body_len == 0 : r.body_len == BIG && memcmp(r.body, g_big, BIG) == 0));
        free(r.buf);
        snprintf(what, sizeof what, "%s nostore keeps ETag + no-store", m);
        fetch(s.port, m, "/photo?mode=nostore", NULL, &r);
        CHECK(T(what), r.status == 200 && has(&r, NOSTORE) && has(&r, "\r\nETag: \"p7\"\r\n") &&
                           !has(&r, "immutable"));
        free(r.buf);
        snprintf(what, sizeof what, "%s error overwrite drops cache", m);
        fetch(s.port, m, "/photo?big=1&mode=err", NULL, &r);
        CHECK(T(what), r.status == 404 && has(&r, NOSTORE) && !has(&r, "ETag") && !has(&r, "X-OKPhotos") &&
                           (head ? r.body_len == 0 : body_is(&r, "{\"error\":\"gone\"}")));
        free(r.buf);
        snprintf(what, sizeof what, "%s failed handler: plain 500", m);
        fetch(s.port, m, "/photo?big=1&mode=fail", NULL, &r);
        CHECK(T(what), r.status == 500 && has(&r, NOSTORE) && !has(&r, "ETag") && !has(&r, "X-OKPhotos") &&
                           !has(&r, "immutable"));
        free(r.buf);
        snprintf(what, sizeof what, "%s 304 overwritten by body", m);
        fetch(s.port, m, "/two", NULL, &r);
        CHECK(T(what), r.status == 200 && has(&r, NOSTORE) && !has(&r, "ETag") && !has(&r, "X-Old") &&
                           has(&r, "\r\nContent-Length: 5\r\n"));
        free(r.buf);
        snprintf(what, sizeof what, "%s asset still no-store", m);
        fetch(s.port, m, "/a.txt", "If-None-Match: \"p7\"\r\n", &r);
        CHECK(T(what), r.status == 200 && has(&r, NOSTORE) && !has(&r, "ETag"));
        free(r.buf);
    }

    /* Guards unchanged: Host check, method check, bodies refused. */
    fetch(s.port, "GET", "/photo", "Origin: http://evil.example\r\n", &r);
    CHECK(T("foreign Origin still 403"), r.status == 403 && !has(&r, "ETag"));
    free(r.buf);
    fetch(s.port, "POST", "/photo", NULL, &r);
    CHECK(T("POST still 405"), r.status == 405 && has(&r, "\r\nAllow: GET, HEAD\r\n"));
    free(r.buf);

    /* 20 x 2 MiB cached HEAD/overwritten replies: a leak would hit the 16 MiB budget. */
    {
        int all = 1;
        for (int i = 0; i < 20; i++) {
            fetch(s.port, i % 2 ? "HEAD" : "GET", i % 4 < 2 ? "/photo?big=2&mode=err" : "/photo?big=2", NULL, &r);
            if (r.status != (i % 4 < 2 ? 404 : 200)) all = 0;
            free(r.buf);
        }
        CHECK(T("no reply-memory leak after 20 overwrites/HEADs"), all);
    }
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

int main(void)
{
    for (size_t i = 0; i < sizeof g_big; i++) g_big[i] = (unsigned char)(i * 131u + 7u);
    test_req_header_unit();
    test_res_unit();
    test_http(0);
    test_http(2);
    printf("1..%d\n# %d passed, %d failed\n", g_run, g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
