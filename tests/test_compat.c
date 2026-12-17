/* Transport compatibility for C app consumers: the ok_res_header allowlist
 * (DAV, Allow, Last-Modified, Content-Location, Location, Lock-Token,
 * Retry-After, ETag, Content-Disposition), OPTIONS through write_handler,
 * and the opt-in cfg.html_isolation CSP/COOP headers (modes 1..3, Date in the
 * strict modes 2/3). White-box setter and
 * head checks, then raw HTTP against in-process servers (inline and with
 * workers). Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: struct ok_response, ok__head_ex */

#include <arpa/inet.h>
#include <errno.h>
#include <locale.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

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

static size_t count(const char *hay, const char *needle)
{
    size_t n = 0;
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p++) n++;
    return n;
}

/* ------------------------------------------------------------ white-box */

static void test_header_unit(void)
{
    static ok_response res; /* large: keep off the stack */
    static char head[OK_HEAD_MAX];
    memset(&res, 0, sizeof res);

    CHECK("body then DAV/Allow/Location", ok_res_empty(&res, 200) == 0 &&
                                              ok_res_header(&res, "dav", "1, 2") == 0 &&
                                              ok_res_header(&res, "ALLOW", "GET, PUT") == 0 &&
                                              ok_res_header(&res, "location", "/files/a%20b") == 0);
    CHECK("canonical spelling", strcmp(res.extra, "DAV: 1, 2\r\nAllow: GET, PUT\r\nLocation: /files/a%20b\r\n") == 0);
    CHECK("std duplicate (any case): EEXIST", ok_res_header(&res, "Dav", "1") == -1 && errno == EEXIST &&
                                                  ok_res_header(&res, "LOCATION", "/x") == -1 && errno == EEXIST);
    {
        int all = ok_res_header(&res, "Retry-After", "120") == 0;
        char n[16];
        for (int i = 4; i < OK_MAX_RES_HEADERS; i++) {
            snprintf(n, sizeof n, "X-L%d", i);
            if (ok_res_header(&res, n, "1") != 0) all = 0;
        }
        CHECK("DAV limits: 16 lines, 17th ENOSPC", all && ok_res_header(&res, "X-A", "1") == -1 &&
                                                       errno == ENOSPC && res.nextra == OK_MAX_RES_HEADERS);
    }
    {
        static const char *bad_names[] = { "Content-Length", "Transfer-Encoding", "Content-Type", "Cache-Control",
                                           "Connection", "Set-Cookie", "Content-Range", "Accept-Ranges",
                                           "Content-Security-Policy", "Cross-Origin-Opener-Policy", "Vary",
                                           "Expires", "Age", "Trailer", "Upgrade", "ETags", "Allow ", " DAV",
                                           "Location:", "Last_Modified", "Content-Encoding", "Host" };
        static const char *bad_vals[] = { "", " x", "x ", "a\r\nSet-Cookie: s=1", "a\nb", "a\rb", "a\tb",
                                          "caf\xc3\xa9" };
        static char long_val[OK_MAX_RES_HEADER_VALUE + 2];
        int all = 1;
        memset(long_val, 'v', OK_MAX_RES_HEADER_VALUE + 1);
        long_val[OK_MAX_RES_HEADER_VALUE + 1] = '\0';
        CHECK("fresh body clears lines", ok_res_bytes(&res, 200, "text/plain", "x", 1) == 0 && res.nextra == 0);
        for (size_t i = 0; i < OK_COUNTOF(bad_names); i++)
            if (ok_res_header(&res, bad_names[i], "1") != -1 || errno != EINVAL) all = 0;
        CHECK("framing/cache/host/policy names refused: EINVAL", all && res.nextra == 0 && !res.extra[0]);
        all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad_vals); i++)
            if (ok_res_header(&res, "Content-Disposition", bad_vals[i]) != -1 || errno != EINVAL) all = 0;
        if (ok_res_header(&res, "Location", long_val) != -1 || errno != EINVAL) all = 0;
        CHECK("CRLF/control/non-ASCII/1025-byte values refused: EINVAL", all && res.nextra == 0);
        CHECK("1024-byte value ok", ok_res_header(&res, "Content-Location", long_val + 1) == 0);
    }
    CHECK("Content-Disposition/Lock-Token/Last-Modified ok",
          ok_res_header(&res, "Content-Disposition", "attachment; filename=\"a b.txt\"") == 0 &&
              ok_res_header(&res, "Lock-Token", "<urn:uuid:e71d4fae-5dec-22d6-fea5-00a0c91e6be4>") == 0 &&
              ok_res_header(&res, "Last-Modified", "Tue, 15 Dec 2026 10:00:00 GMT") == 0);
    CHECK("fresh body: budget back", ok_res_bytes(&res, 200, "a/b", "x", 1) == 0 &&
                                       ok_res_header(&res, "Content-Location", "/a") == 0);

    /* ETag: syntax and no conflict with ok_res_cache / ok_res_not_modified. */
    {
        static const char *bad[] = { "v1", "\"v1", "v1\"", "W/v1", "w/\"v1\"", "\"a\"b\"", "\"a b\"", "\"" };
        int all = 1;
        ok_res_bytes(&res, 200, "a/b", "x", 1);
        for (size_t i = 0; i < OK_COUNTOF(bad); i++)
            if (ok_res_header(&res, "ETag", bad[i]) != -1 || errno != EINVAL) all = 0;
        CHECK("bad entity-tags: EINVAL", all && res.nextra == 0);
    }
    CHECK("weak and strong entity-tags ok",
          ok_res_header(&res, "etag", "W/\"r-1\"") == 0 && strstr(res.extra, "ETag: W/\"r-1\"\r\n") &&
              ok_res_bytes(&res, 200, "a/b", "x", 1) == 0 && ok_res_header(&res, "ETag", "\"\"") == 0);
    CHECK("ETag line then ok_res_cache(tag): EEXIST, kept",
          ok_res_cache(&res, "v2", 1) == -1 && errno == EEXIST && !res.etag[0] && !res.immutable);
    CHECK("ETag line + ok_res_cache(NULL, 1) ok", ok_res_cache(&res, NULL, 1) == 0 && res.immutable);
    {
        size_t n = ok__head(head, sizeof head, 200, res.mime, res.len, &res);
        CHECK("one ETag line in the head", n && count(head, "\r\nETag:") == 1 && strstr(head, "ETag: \"\"\r\n"));
    }
    CHECK("ok_res_cache(tag) then ETag line: EEXIST",
          ok_res_bytes(&res, 200, "a/b", "x", 1) == 0 && ok_res_cache(&res, "v3", 0) == 0 &&
              ok_res_header(&res, "ETag", "\"v4\"") == -1 && errno == EEXIST && res.nextra == 0);
    CHECK("304 then ETag line: EEXIST; Last-Modified ok",
          ok_res_not_modified(&res, "v5") == 0 && ok_res_header(&res, "ETag", "\"v5\"") == -1 && errno == EEXIST &&
              ok_res_header(&res, "Last-Modified", "Tue, 15 Dec 2026 10:00:00 GMT") == 0);

    /* Allow on a handler 405 replaces the host line; no other framing change. */
    CHECK("handler 405 + own Allow", ok_res_error(&res, 405, "no") == 0 &&
                                         ok_res_header(&res, "Allow", "GET, PROPFIND") == 0);
    {
        size_t n = ok__head_ex(head, sizeof head, 405, res.mime, res.len, &res, OK_HEAD_WRITES);
        CHECK("405 head: exactly the handler's Allow", n && count(head, "\r\nAllow:") == 1 &&
                                                           strstr(head, "\r\nAllow: GET, PROPFIND\r\n") &&
                                                           count(head, "Content-Length:") == 1);
    }
    CHECK("handler 405 without Allow keeps host Allow",
          ok_res_error(&res, 405, "no") == 0 &&
              ok__head_ex(head, sizeof head, 405, res.mime, res.len, &res, 0) && count(head, "\r\nAllow:") == 1 &&
              strstr(head, "\r\nAllow: GET, HEAD\r\n"));
    ok__res_reset(&res);
}

static void test_isolation_unit(void)
{
    static ok_response res;
    static char head[OK_HEAD_MAX];
    static const char *html[] = { "text/html", "text/html; charset=utf-8", "TEXT/HTML;charset=utf-8" };
    static const char *other[] = { "text/htmlx", "application/json", "text/plain", "application/xhtml" };
    int all = 1;
    memset(&res, 0, sizeof res);
    for (size_t i = 0; i < OK_COUNTOF(html); i++) {
        if (!ok__head_ex(head, sizeof head, 200, html[i], 3, NULL, OK_HEAD_HTML_ISOLATION) ||
            !strstr(head, "\r\nContent-Security-Policy: default-src 'self'; object-src 'none'; base-uri 'self'; "
                          "form-action 'self'; frame-ancestors 'self'\r\n") ||
            !strstr(head, "\r\nCross-Origin-Opener-Policy: same-origin\r\n"))
            all = 0;
        if (!ok__head_ex(head, sizeof head, 200, html[i], 3, NULL, OK_HEAD_WRITES) ||
            strstr(head, "Content-Security-Policy") || strstr(head, "Cross-Origin-Opener-Policy"))
            all = 0;
    }
    CHECK("html: CSP + COOP only with the flag", all);
    all = 1;
    for (size_t i = 0; i < OK_COUNTOF(other); i++)
        if (!ok__head_ex(head, sizeof head, 200, other[i], 3, NULL, OK_HEAD_HTML_ISOLATION) ||
            strstr(head, "Content-Security-Policy") || strstr(head, "Cross-Origin-Opener-Policy"))
            all = 0;
    CHECK("non-html: never", all);
    CHECK("304 never", ok__head_ex(head, sizeof head, 304, "", 0, NULL, OK_HEAD_HTML_ISOLATION) &&
                           !strstr(head, "Content-Security-Policy"));
    CHECK("handler html + extras: one of each",
          ok_res_bytes(&res, 200, "text/html", "<p>", 3) == 0 && ok_res_header(&res, "X-A", "1") == 0 &&
              ok__head_ex(head, sizeof head, 200, res.mime, res.len, &res, OK_HEAD_HTML_ISOLATION) &&
              count(head, "Content-Security-Policy:") == 1 && count(head, "Cross-Origin-Opener-Policy:") == 1);
    ok__res_reset(&res);
}

#define CSP_BLOB                                                                                   \
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "          \
    "font-src 'self'; connect-src 'self'; img-src 'self' blob:; form-action 'none'; "           \
    "frame-ancestors 'none'; base-uri 'none'\r\n"
#define CSP_FORM                                                                                   \
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "          \
    "font-src 'self'; connect-src 'self'; img-src 'self'; form-action 'self'; "                 \
    "frame-ancestors 'none'; base-uri 'none'\r\n"

/* The one Date line of a head, or NULL. */
static const char *date_of(const char *head, char out[64])
{
    const char *p = strstr(head, "\r\nDate: "), *e;
    if (!p || count(head, "\r\nDate:") != 1 || !(e = strstr(p + 2, "\r\n")) || e - (p + 2) >= 63) return NULL;
    memcpy(out, p + 2, (size_t)(e - (p + 2)));
    out[e - (p + 2)] = '\0';
    return out;
}

/* Reference IMF-fixdates for [t, t + 4] from strftime in the "C" locale. */
static int date_near(const char *line, time_t t)
{
    char want[64];
    struct tm tm;
    for (int i = 0; i <= 4; i++) {
        time_t u = t + i;
        if (gmtime_r(&u, &tm) && strftime(want, sizeof want, "Date: %a, %d %b %Y %H:%M:%S GMT", &tm) &&
            strcmp(want, line) == 0)
            return 1;
    }
    return 0;
}

/* Every strict-mode policy header exactly once (csp = expected CSP line). */
static int strict_ok(const char *head, const char *csp, time_t t)
{
    char d[64];
    return count(head, "Content-Security-Policy:") == 1 && strstr(head, csp) &&
           count(head, "Cross-Origin-Opener-Policy:") == 1 &&
           strstr(head, "\r\nCross-Origin-Opener-Policy: same-origin\r\n") &&
           count(head, "Cross-Origin-Resource-Policy:") == 1 &&
           strstr(head, "\r\nCross-Origin-Resource-Policy: same-origin\r\n") &&
           count(head, "Referrer-Policy:") == 1 && strstr(head, "\r\nReferrer-Policy: no-referrer\r\n") &&
           count(head, "X-Content-Type-Options:") == 1 && strstr(head, "\r\nX-Content-Type-Options: nosniff\r\n") &&
           count(head, "\r\nConnection:") == 1 && strstr(head, "\r\nConnection: close\r\n") &&
           date_of(head, d) && date_near(d, t);
}

static void test_strict_unit(void)
{
    static ok_response res;
    static char head[OK_HEAD_MAX];
    static const int status[] = { 200, 204, 304, 400, 404, 405, 413, 431, 500, 503 };
    static const char *mimes[] = { "text/html", "application/json", "text/javascript", "image/png", "" };
    const int blob = OK_HEAD_POLICY_BLOB | OK_HEAD_DATE, form = OK_HEAD_POLICY_FORM | OK_HEAD_DATE;
    time_t t = time(NULL);
    int all = 1;
    char d[64];
    CHECK("named modes keep the 0/1 values", OK_HTML_POLICY_OFF == 0 && OK_HTML_POLICY_HTML == 1 &&
                                               OK_HTML_POLICY_BLOB == 2 && OK_HTML_POLICY_FORM == 3);
    for (size_t i = 0; i < OK_COUNTOF(status); i++)
        for (size_t j = 0; j < OK_COUNTOF(mimes); j++) {
            if (!ok__head_ex(head, sizeof head, status[i], mimes[j], 3, NULL, blob | OK_HEAD_WRITES) ||
                !strict_ok(head, CSP_BLOB, t))
                all = 0;
            if (!ok__head_ex(head, sizeof head, status[i], mimes[j], 3, NULL, form) ||
                !strict_ok(head, CSP_FORM, t) || strstr(head, "blob:"))
                all = 0;
        }
    CHECK("BLOB/FORM: every status and type, each header once", all);
    CHECK("modes 0/1 send no Date",
          ok__head_ex(head, sizeof head, 200, "text/html", 1, NULL, 0) && !strstr(head, "Date:") &&
              ok__head_ex(head, sizeof head, 200, "text/html", 1, NULL, OK_HEAD_HTML_ISOLATION) &&
              !strstr(head, "Date:") && !strstr(head, "default-src 'none'"));
    CHECK("handler extras + 16 lines of 1 KiB: fits, one of each",
          ok_res_bytes(&res, 200, "text/html; charset=utf-8", "<p>", 3) == 0 && ok_res_cache(&res, "e", 1) == 0 &&
              ok_res_header(&res, "Content-Location", "/a") == 0 &&
              ok__head_ex(head, sizeof head, 405, res.mime, res.len, &res, blob | OK_HEAD_WRITES) &&
              strict_ok(head, CSP_BLOB, t) && count(head, "\r\nAllow:") == 1);
    {
        static char v[OK_MAX_RES_HEADER_VALUE + 1];
        char n[16];
        int fill = 1;
        memset(v, 'v', OK_MAX_RES_HEADER_VALUE);
        ok_res_bytes(&res, 200, "text/html", "<p>", 3);
        for (int i = 0; i < 7; i++) {
            snprintf(n, sizeof n, "X-F%d", i);
            if (ok_res_header(&res, n, v) != 0) fill = 0;
        }
        CHECK("near-full extras still fit with the strict policy",
              fill && ok__head_ex(head, sizeof head, 200, res.mime, res.len, &res, blob | OK_HEAD_WRITES) &&
                  strict_ok(head, CSP_BLOB, t));
    }
    CHECK("Date/CSP/COOP/CORP/Referrer-Policy not settable by handlers",
          ok_res_header(&res, "Date", "Thu, 01 Jan 1970 00:00:00 GMT") == -1 && errno == EINVAL &&
              ok_res_header(&res, "Content-Security-Policy", "x") == -1 &&
              ok_res_header(&res, "Cross-Origin-Resource-Policy", "x") == -1 &&
              ok_res_header(&res, "Referrer-Policy", "x") == -1);
    ok__res_reset(&res);
    {
        /* Locale independence: try a few non-English locales (best effort;
         * the Date must stay the C-locale spelling either way). */
        static const char *loc[] = { "de_DE.UTF-8", "fr_FR.UTF-8", "ja_JP.UTF-8", "C.UTF-8" };
        const char *set = NULL;
        char *old = setlocale(LC_ALL, NULL), saved[128], used[128];
        snprintf(saved, sizeof saved, "%s", old ? old : "C");
        for (size_t i = 0; i < OK_COUNTOF(loc) && !set; i++) set = setlocale(LC_ALL, loc[i]);
        snprintf(used, sizeof used, "%s", set ? set : "C");
        t = time(NULL);
        all = ok__head_ex(head, sizeof head, 200, "text/plain", 0, NULL, form) && date_of(head, d) != NULL;
        setlocale(LC_ALL, saved);
        printf("# Date under locale %s: %s\n", used, all ? d : "(none)");
        CHECK("Date is IMF-fixdate (C names, GMT) whatever the locale",
              all && strlen(d) == strlen("Date: Sun, 06 Nov 1994 08:49:37 GMT") && date_near(d, t));
    }
}

/* ------------------------------------------------------------ server */

static const unsigned char g_index[] = "<!doctype html><p>hi</p>";
static const ok_asset g_assets[] = {
    { "/index.html", "text/html; charset=utf-8", g_index, sizeof g_index - 1 },
    { "/app.js", "text/javascript; charset=utf-8", (const unsigned char *)"1", 1 },
};

static int h_page(const ok_request *req, ok_response *res, void *user)
{
    (void)req, (void)user;
    return ok_res_bytes(res, 200, "text/html", "<p>page</p>", 11);
}

static int h_json(const ok_request *req, ok_response *res, void *user)
{
    ok_json_field f[] = { OK_JSON_BOOLEAN("ok", 1) };
    (void)req, (void)user;
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

static const ok_route g_routes[] = { { "/page", h_page }, { "/api", h_json } };

/* WebDAV-ish consumer: OPTIONS advertises DAV, PROPFIND/LOCK/MOVE reply with
 * standard headers, anything else is the handler's own 405 + Allow. */
static int h_write(const ok_request *req, ok_response *res, void *user)
{
    const char *m = ok_req_method(req);
    (void)user;
    if (strcmp(m, "OPTIONS") == 0)
        return ok_res_empty(res, 200) || ok_res_header(res, "DAV", "1, 2") ||
               ok_res_header(res, "Allow", "GET, HEAD, OPTIONS, PROPFIND, LOCK, UNLOCK, MOVE");
    if (strcmp(m, "PROPFIND") == 0)
        return ok_res_bytes(res, 207, "application/xml; charset=utf-8", "<multistatus/>", 14) ||
               ok_res_header(res, "Content-Location", "/dav/") || ok_res_header(res, "ETag", "W/\"d1\"") ||
               ok_res_header(res, "Last-Modified", "Tue, 15 Dec 2026 10:00:00 GMT");
    if (strcmp(m, "LOCK") == 0)
        return ok_res_bytes(res, 200, "application/xml; charset=utf-8", "<prop/>", 7) ||
               ok_res_header(res, "Lock-Token", "<urn:uuid:1>");
    if (strcmp(m, "MOVE") == 0)
        return ok_res_empty(res, 201) || ok_res_header(res, "Location", "/dav/b") ||
               ok_res_header(res, "Content-Disposition", "attachment; filename=\"b.txt\"");
    if (strcmp(m, "PUT") == 0)
        return ok_res_error(res, 503, "later") || ok_res_header(res, "Retry-After", "5");
    return ok_res_error(res, 405, "method not allowed") ||
           ok_res_header(res, "Allow", "GET, HEAD, OPTIONS, PROPFIND, LOCK, UNLOCK, MOVE");
}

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

static unsigned g_max_clients; /* 0 = default */

static int srv_start(server *s, unsigned workers, int writes, int isolation)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    memset(&cfg, 0, sizeof cfg);
    cfg.routes = g_routes;
    cfg.route_count = OK_COUNTOF(g_routes);
    cfg.assets = g_assets;
    cfg.asset_count = OK_COUNTOF(g_assets);
    cfg.workers = workers;
    cfg.html_isolation = isolation;
    cfg.max_clients = g_max_clients;
    if (writes) cfg.write_handler = h_write;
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

/* One raw request; returns the status and fills resp (head + body). */
static int fetch(unsigned port, const char *method, const char *path, char *resp, size_t cap)
{
    struct sockaddr_in sa;
    struct timeval tv = { 5, 0 };
    char req[512];
    size_t got = 0;
    ssize_t n;
    int fd = socket(AF_INET, SOCK_STREAM, 0), status = -1;
    resp[0] = '\0';
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) goto out;
    snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", method, path, port);
    if (send(fd, req, strlen(req), 0) != (ssize_t)strlen(req)) goto out;
    while (got + 1 < cap && (n = recv(fd, resp + got, cap - 1 - got, 0)) > 0) got += (size_t)n;
    resp[got] = '\0';
    if (sscanf(resp, "HTTP/1.1 %d", &status) != 1) status = -1;
out:
    close(fd);
    return status;
}

static void test_strict_server(unsigned workers, int mode)
{
    server s, b;
    char r[4096], name[160];
    const char *csp = mode == OK_HTML_POLICY_BLOB ? CSP_BLOB : CSP_FORM;
    time_t t = time(NULL);
#define T(what) (snprintf(name, sizeof name, "%s mode %d: %s", workers ? "workers" : "inline", mode, what), name)
    if (srv_start(&s, workers, 1, mode) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    CHECK(T("html asset"), fetch(s.port, "GET", "/", r, sizeof r) == 200 && strict_ok(r, csp, t) &&
                               strstr(r, (const char *)g_index));
    CHECK(T("HEAD html asset, no body"), fetch(s.port, "HEAD", "/index.html", r, sizeof r) == 200 &&
                                             strict_ok(r, csp, t) && !strstr(r, "<p>"));
    CHECK(T("js asset"), fetch(s.port, "GET", "/app.js", r, sizeof r) == 200 && strict_ok(r, csp, t));
    CHECK(T("html route"), fetch(s.port, "GET", "/page", r, sizeof r) == 200 && strict_ok(r, csp, t));
    CHECK(T("JSON route"), fetch(s.port, "GET", "/api", r, sizeof r) == 200 && strict_ok(r, csp, t));
    CHECK(T("404"), fetch(s.port, "GET", "/nope", r, sizeof r) == 404 && strict_ok(r, csp, t));
    CHECK(T("host 400 (absolute-form)"), fetch(s.port, "GET", "http://x/", r, sizeof r) == 400 &&
                                             strict_ok(r, csp, t));
    CHECK(T("host 405 + Allow"), fetch(s.port, "TRACE", "/", r, sizeof r) == 405 && strict_ok(r, csp, t) &&
                                     count(r, "\r\nAllow:") == 1);
    CHECK(T("handler 207 / 201 (no body) / 503"),
          fetch(s.port, "PROPFIND", "/dav/", r, sizeof r) == 207 && strict_ok(r, csp, t) &&
              fetch(s.port, "MOVE", "/dav/a", r, sizeof r) == 201 && strict_ok(r, csp, t) &&
              fetch(s.port, "PUT", "/dav/a", r, sizeof r) == 503 && strict_ok(r, csp, t) &&
              strstr(r, "\r\nRetry-After: 5\r\n"));
    CHECK(T("clean stop"), srv_stop(&s) == 0);

    /* Busy 503 to a connection over max_clients (sent before any read). */
    g_max_clients = 1;
    if (srv_start(&b, workers, 0, mode) != 0) {
        g_max_clients = 0;
        CHECK(T("busy server start"), 0);
        return;
    }
    g_max_clients = 0;
    {
        struct sockaddr_in sa;
        int hold = socket(AF_INET, SOCK_STREAM, 0), st = -1;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons((unsigned short)b.port);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (hold >= 0 && connect(hold, (struct sockaddr *)&sa, sizeof sa) == 0) {
            /* Retry until the held connection has been accepted. */
            for (int i = 0; i < 50 && (st = fetch(b.port, "GET", "/", r, sizeof r)) != 503; i++) {
                struct timespec ts = { 0, 20000000 };
                nanosleep(&ts, NULL);
            }
        }
        CHECK(T("busy 503 carries the policy"), st == 503 && strict_ok(r, csp, t));
        if (hold >= 0) close(hold);
    }
    CHECK(T("busy clean stop"), srv_stop(&b) == 0);
#undef T
}

static void test_server(unsigned workers)
{
    server s;
    char r[4096], name[128];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)
    if (srv_start(&s, workers, 1, 1) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    CHECK(T("OPTIONS -> write_handler: DAV + Allow"),
          fetch(s.port, "OPTIONS", "/dav/", r, sizeof r) == 200 && strstr(r, "\r\nDAV: 1, 2\r\n") &&
              count(r, "\r\nAllow:") == 1 &&
              strstr(r, "\r\nAllow: GET, HEAD, OPTIONS, PROPFIND, LOCK, UNLOCK, MOVE\r\n") &&
              strstr(r, "\r\nContent-Length: 0\r\n") && strstr(r, "Cache-Control: no-store"));
    CHECK(T("PROPFIND 207: Content-Location, weak ETag, Last-Modified"),
          fetch(s.port, "PROPFIND", "/dav/", r, sizeof r) == 207 && strstr(r, "\r\nContent-Location: /dav/\r\n") &&
              strstr(r, "\r\nETag: W/\"d1\"\r\n") && count(r, "ETag:") == 1 &&
              strstr(r, "\r\nLast-Modified: Tue, 15 Dec 2026 10:00:00 GMT\r\n") &&
              strstr(r, "\r\nContent-Length: 14\r\n") && strstr(r, "\r\n\r\n<multistatus/>"));
    CHECK(T("LOCK: Lock-Token"), fetch(s.port, "LOCK", "/dav/a", r, sizeof r) == 200 &&
                                     strstr(r, "\r\nLock-Token: <urn:uuid:1>\r\n"));
    CHECK(T("MOVE 201: Location, Content-Disposition"),
          fetch(s.port, "MOVE", "/dav/a", r, sizeof r) == 201 && strstr(r, "\r\nLocation: /dav/b\r\n") &&
              strstr(r, "\r\nContent-Disposition: attachment; filename=\"b.txt\"\r\n"));
    CHECK(T("503 + Retry-After"), fetch(s.port, "PUT", "/dav/a", r, sizeof r) == 503 &&
                                      strstr(r, "\r\nRetry-After: 5\r\n"));
    CHECK(T("handler 405: its Allow only"),
          fetch(s.port, "DELETE", "/dav/a", r, sizeof r) == 405 && count(r, "\r\nAllow:") == 1 &&
              strstr(r, "\r\nAllow: GET, HEAD, OPTIONS, PROPFIND, LOCK, UNLOCK, MOVE\r\n"));
    CHECK(T("host 405 (TRACE): host Allow incl. OPTIONS"),
          fetch(s.port, "TRACE", "/", r, sizeof r) == 405 &&
              strstr(r, "\r\nAllow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND, PROPPATCH, MKCOL, COPY, MOVE, "
                        "LOCK, UNLOCK, OPTIONS\r\n"));
    CHECK(T("html asset: CSP + COOP"),
          fetch(s.port, "GET", "/", r, sizeof r) == 200 && count(r, "\r\nContent-Security-Policy: ") == 1 &&
              strstr(r, "\r\nCross-Origin-Opener-Policy: same-origin\r\n") && strstr(r, (const char *)g_index));
    CHECK(T("HEAD html asset: CSP + COOP, no body"),
          fetch(s.port, "HEAD", "/index.html", r, sizeof r) == 200 && strstr(r, "Content-Security-Policy: ") &&
              strstr(r, "Cross-Origin-Opener-Policy: ") && !strstr(r, "<p>"));
    CHECK(T("html route: CSP + COOP"), fetch(s.port, "GET", "/page", r, sizeof r) == 200 &&
                                           strstr(r, "Content-Security-Policy: ") &&
                                           strstr(r, "Cross-Origin-Opener-Policy: "));
    CHECK(T("js asset, JSON route, 404: none"),
          fetch(s.port, "GET", "/app.js", r, sizeof r) == 200 && !strstr(r, "Content-Security-Policy") &&
              fetch(s.port, "GET", "/api", r, sizeof r) == 200 && !strstr(r, "Content-Security-Policy") &&
              !strstr(r, "Cross-Origin-Opener-Policy") && fetch(s.port, "GET", "/nope", r, sizeof r) == 404 &&
              !strstr(r, "Content-Security-Policy"));
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

static void test_defaults(void)
{
    server s;
    char r[4096];
    ok_config cfg;
    if (srv_start(&s, 0, 0, 0) != 0) {
        CHECK("defaults: server start", 0);
        return;
    }
    CHECK("defaults: OPTIONS 405 + Allow: GET, HEAD",
          fetch(s.port, "OPTIONS", "/", r, sizeof r) == 405 && strstr(r, "\r\nAllow: GET, HEAD\r\n"));
    CHECK("defaults: html asset without CSP/COOP",
          fetch(s.port, "GET", "/", r, sizeof r) == 200 && !strstr(r, "Content-Security-Policy") &&
              !strstr(r, "Cross-Origin-Opener-Policy"));
    CHECK("defaults: html route without CSP/COOP",
          fetch(s.port, "GET", "/page", r, sizeof r) == 200 && !strstr(r, "Content-Security-Policy"));
    CHECK("defaults: no Date, no COOP on any reply",
          fetch(s.port, "GET", "/api", r, sizeof r) == 200 && !strstr(r, "\r\nDate:") &&
              fetch(s.port, "GET", "/nope", r, sizeof r) == 404 && !strstr(r, "\r\nDate:") &&
              !strstr(r, "Cross-Origin-Opener-Policy"));
    CHECK("defaults: clean stop", srv_stop(&s) == 0);
    memset(&cfg, 0, sizeof cfg);
    cfg.html_isolation = 4;
    errno = 0;
    CHECK("html_isolation 4: EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
    cfg.html_isolation = -1;
    CHECK("html_isolation -1: EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
}

int main(void)
{
    test_header_unit();
    test_isolation_unit();
    test_strict_unit();
    test_server(0);
    test_server(2);
    test_strict_server(0, OK_HTML_POLICY_BLOB);
    test_strict_server(2, OK_HTML_POLICY_BLOB);
    test_strict_server(0, OK_HTML_POLICY_FORM);
    test_strict_server(2, OK_HTML_POLICY_FORM);
    test_defaults();
    printf("# %d passed, %d failed\n", g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
