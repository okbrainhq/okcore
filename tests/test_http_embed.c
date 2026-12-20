/* Embeddable sans-I/O HTTP (ok/http.h, src/ok_web.c): request heads
 * (stateless and incremental, every split), header helpers, the GET/no-body
 * rules, paths and content types, byte-exact response heads and errors
 * against a reference copy of the historical snprintf template, refusal of
 * header injection, the WebSocket upgrade checks (key validity against a
 * strict base64 reference decoder), dispatch order, exact/prefix/reserved
 * routes, handler contract, static files through a fake file callback, and a
 * seeded mutation fuzz. No sockets, files or threads.
 *
 * Built twice: build/test_http_embed against libokcore.a with the OkCore
 * flags, and build/test_http_vendor (tests/test_http_vendor.c) from only
 * include/ok/http.h + src/ok_web.c with strict -Werror flags, as a vendoring
 * project would. Prints "ok N - name"; exit status 0 iff all pass. */
#include <ok/http.h>
#ifndef OK_HTTP_VENDOR_TEST
#include <ok/ok.h>
#endif

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_run, g_fail;

#define CHECK(name, cond)                                                  \
    do {                                                                   \
        int ok_ = (cond);                                                  \
        g_run++;                                                           \
        if (!ok_) g_fail++;                                                \
        if (!ok_ || getenv("OK_VERBOSE")) {                                \
            printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));  \
            if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fflush(stdout);                                                \
        }                                                                  \
    } while (0)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static ok_http_str S(const char *s)
{
    ok_http_str r = { s, strlen(s) };
    return r;
}

/* Parses a copy kept alive until the next call (strings in req point here). */
static char g_keep[OK_HTTP_MAX_HEAD * 3];
static int parse(const char *text, ok_http_request *req)
{
    size_t n = strlen(text);
    memcpy(g_keep, text, n);
    return ok_http_parse(g_keep, n, req);
}

/* ---------------------------------------------------------------- sink */

typedef struct sink {
    char data[65536];
    size_t len;
    int fail_after; /* write() calls that succeed before failing; -1 = never */
    int calls;
} sink;

static int sink_write(void *ctx, const void *p, size_t n)
{
    sink *s = ctx;
    if (s->fail_after >= 0 && s->calls >= s->fail_after) return -1;
    s->calls++;
    if (n > sizeof s->data - s->len) return -1;
    memcpy(s->data + s->len, p, n);
    s->len += n;
    return 0;
}

static void sink_init(sink *s, ok_http_out *out)
{
    s->len = 0;
    s->fail_after = -1;
    s->calls = 0;
    memset(out, 0, sizeof *out);
    out->write = sink_write;
    out->ctx = s;
}

static int sink_is(const sink *s, const char *want)
{
    size_t n = strlen(want);
    if (s->len == n && memcmp(s->data, want, n) == 0) return 1;
    printf("#   got  %zu: [%.*s]\n#   want %zu: [%s]\n", s->len, (int)s->len, s->data, n, want);
    return 0;
}

/* The historical template (BreadMix conn.c respond_head), as the reference. */
static size_t ref_head(char *dst, size_t cap, int status, const char *type, uint64_t length,
                       const char *extra)
{
    int n = snprintf(dst, cap,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %" PRIu64 "\r\n"
                     "Cache-Control: no-cache\r\n"
                     "Connection: close\r\n"
                     "X-Content-Type-Options: nosniff\r\n"
                     "X-Frame-Options: DENY\r\n"
                     "Cross-Origin-Resource-Policy: same-origin\r\n"
                     "%s\r\n",
                     status, ok_http_reason(status), type, length, extra ? extra : "");
    return n < 0 || (size_t)n >= cap ? 0 : (size_t)n;
}

static void ref_error(char *dst, size_t cap, int status, const char *extra, int with_body)
{
    char body[80];
    int n = snprintf(body, sizeof body, "%d %s\n", status, ok_http_reason(status));
    size_t h = ref_head(dst, cap, status, "text/plain; charset=utf-8", (uint64_t)n, extra);
    if (with_body) snprintf(dst + h, cap - h, "%s", body);
}

/* ------------------------------------------------------------ parsing */

static void test_good_requests(void)
{
    ok_http_request r;
    ok_http_str v;
    const char *t = "GET /a/b.js?x=1&y=? HTTP/1.1\r\nHost: localhost:8686\r\n"
                    "Connection:keep-alive ,  Upgrade\r\nX-Empty:\r\nX-Pad: \t a b \t\r\n\r\nrest";
    CHECK("good: head length excludes leftover", parse(t, &r) == (int)strlen(t) - 4);
    CHECK("good: method", ok_http_eq(r.method, "GET"));
    CHECK("good: path without query", ok_http_eq(r.path, "/a/b.js"));
    CHECK("good: query after first ?", ok_http_eq(r.query, "x=1&y=?"));
    CHECK("good: target", ok_http_eq(r.target, "/a/b.js?x=1&y=?"));
    CHECK("good: minor", r.minor == 1);
    CHECK("good: 4 headers", r.n_headers == 4);
    CHECK("good: case-insensitive lookup", ok_http_header(&r, "HOST", &v) == 1 &&
                                               ok_http_eq(v, "localhost:8686"));
    CHECK("good: empty value", ok_http_header(&r, "x-empty", &v) == 1 && v.len == 0);
    CHECK("good: OWS trimmed, inner kept", ok_http_header(&r, "x-pad", &v) == 1 && ok_http_eq(v, "a b"));
    CHECK("good: absent -> 0 and empty", ok_http_header(&r, "absent", &v) == 0 && v.len == 0 && v.s);
    CHECK("good: absent with NULL value", ok_http_header(&r, "absent", NULL) == 0);
    CHECK("tokens: upgrade", ok_http_has_token(&r, "connection", "upgrade"));
    CHECK("tokens: keep-alive", ok_http_has_token(&r, "connection", "keep-alive"));
    CHECK("tokens: no substring", !ok_http_has_token(&r, "connection", "grade"));
    CHECK("tokens: empty value", !ok_http_has_token(&r, "x-empty", "upgrade"));
    CHECK("tokens: absent", !ok_http_has_token(&r, "absent", "x"));

    CHECK("good: other methods parse", parse("DELETE / HTTP/1.0\r\n\r\n", &r) > 0 &&
                                           ok_http_eq(r.method, "DELETE") && r.minor == 0);
    CHECK("good: HTTP/1.7 is 1.1", parse("GET / HTTP/1.7\r\n\r\n", &r) > 0 && r.minor == 1);
    CHECK("good: no query -> empty, non-NULL", parse("GET /x HTTP/1.1\r\n\r\n", &r) > 0 &&
                                                    r.query.len == 0 && r.query.s);
    CHECK("good: empty query", parse("GET /x? HTTP/1.1\r\n\r\n", &r) > 0 &&
                                   ok_http_eq(r.path, "/x") && r.query.len == 0);
    CHECK("good: obs-text value allowed", parse("GET / HTTP/1.1\r\nA: \xc3\xa9\r\n\r\n", &r) > 0);

    /* Multiple headers with the same name: count and first value. */
    parse("GET / HTTP/1.1\r\nA: 1\r\nB: x\r\na: 2\r\nConnection: close\r\nconnection: Upgrade\r\n\r\n", &r);
    CHECK("dup: count 2, first value", ok_http_header(&r, "A", &v) == 2 && ok_http_eq(v, "1"));
    CHECK("dup: tokens across lines", ok_http_has_token(&r, "Connection", "UPGRADE"));

    CHECK("eq: exact", ok_http_eq(S("abc"), "abc") && !ok_http_eq(S("abc"), "ABC") &&
                           !ok_http_eq(S("ab"), "abc") && !ok_http_eq(S("abc"), NULL));
    CHECK("eq: empty", ok_http_eq((ok_http_str){ NULL, 0 }, "") && ok_http_eq_nocase(S(""), ""));
    CHECK("eq_nocase", ok_http_eq_nocase(S("WebSocket"), "websocket") &&
                           !ok_http_eq_nocase(S("websocke"), "websocket"));
    CHECK("starts_with", ok_http_starts_with(S("/api/x"), "/api/") &&
                             ok_http_starts_with(S("/api/"), "/api/") &&
                             !ok_http_starts_with(S("/api"), "/api/") &&
                             ok_http_starts_with(S("/x"), "") && !ok_http_starts_with(S("/x"), NULL));
}

static void test_incomplete_and_incremental(void)
{
    ok_http_request r, r2;
    const char *t = "GET /p?q HTTP/1.1\r\nHost: localhost:8686\r\nA: b\r\n\r\nLEFT";
    size_t n = strlen(t) - 4;
    int every_prefix_zero = 1;
    for (size_t i = 0; i < n; i++) {
        char *copy = malloc(i ? i : 1);
        if (!copy) abort();
        memcpy(copy, t, i);
        if (ok_http_parse(copy, i, &r) != 0) every_prefix_zero = 0;
        free(copy);
    }
    CHECK("incomplete: every proper prefix needs more", every_prefix_zero);
    CHECK("incomplete: whole head", parse(t, &r) == (int)n);

    /* Byte by byte, then in every 2-way split: same result, same fields. */
    int same = 1;
    for (size_t split = 0; split <= strlen(t); split++) {
        ok_http_parser p;
        ok_http_parser_init(&p);
        int a = ok_http_parser_feed(&p, t, split, &r2);
        int b = ok_http_parser_feed(&p, t, strlen(t), &r2);
        int want_a = split >= n ? (int)n : 0;
        if (a != want_a || b != (int)n || !ok_http_eq(r2.path, "/p") || r2.n_headers != 2) same = 0;
    }
    CHECK("incremental: every 2-way split", same);
    ok_http_parser p;
    ok_http_parser_init(&p);
    int rc = 0;
    size_t i;
    for (i = 1; i <= strlen(t) && rc == 0; i++) rc = ok_http_parser_feed(&p, t, i, &r2);
    CHECK("incremental: byte by byte stops at the empty line", rc == (int)n && i - 1 == n);
    CHECK("incremental: re-feed after completion is stateless", ok_http_parser_feed(&p, t, strlen(t), &r2) == (int)n);

    /* Errors found while scanning come out as soon as they are seen. */
    ok_http_parser_init(&p);
    CHECK("incremental: bare LF seen early", ok_http_parser_feed(&p, "GET / HTTP/1.1\n", 15, &r2) == -400);
    ok_http_parser_init(&p);
    CHECK("incremental: CR then not LF across calls", ok_http_parser_feed(&p, "GET /\r", 6, &r2) == 0 &&
                                                          ok_http_parser_feed(&p, "GET /\rx", 7, &r2) == -400);
    /* A shrunken buffer (misuse) restarts the scan instead of reading past it. */
    ok_http_parser_init(&p);
    CHECK("incremental: shrunken buffer rescans", ok_http_parser_feed(&p, "GET / HTTP/1.1\r\n", 16, &r2) == 0 &&
                                                      ok_http_parser_feed(&p, "\r\n\r\n", 4, &r2) == -400);
    CHECK("args: NULL buf with len", ok_http_parse(NULL, 3, &r2) == -400 && ok_http_parse(NULL, 0, &r2) == 0);
    CHECK("args: NULL req / parser", ok_http_parse("x", 1, NULL) == -400 &&
                                         ok_http_parser_feed(NULL, "x", 1, &r2) == -400);
}

static void test_malformed(void)
{
    static const struct {
        int want;
        const char *text;
    } t[] = {
        { -400, "\r\n\r\n" }, { -400, "GET\r\n\r\n" }, { -400, "GET /\r\n\r\n" },
        { -400, "GET  / HTTP/1.1\r\n\r\n" }, { -400, "GET /  HTTP/1.1\r\n\r\n" },
        { -400, "GET / HTTP/1.1 \r\n\r\n" }, { -400, "GET a HTTP/1.1\r\n\r\n" },
        { -400, "GET http://127.0.0.1/ HTTP/1.1\r\n\r\n" }, { -400, "G@T / HTTP/1.1\r\n\r\n" },
        { -400, " GET / HTTP/1.1\r\n\r\n" }, { -400, "GET /\x01 HTTP/1.1\r\n\r\n" },
        { -400, "GET /\xc3\xa9 HTTP/1.1\r\n\r\n" }, { -400, "GET / HTTP/11\r\n\r\n" },
        { -400, "GET / http/1.1\r\n\r\n" }, { -400, "GET / HTTP/1.x\r\n\r\n" },
        { -505, "GET / HTTP/2.0\r\n\r\n" }, { -505, "GET / HTTP/0.9\r\n\r\n" },
        { -400, "GET / HTTP/1.1\n\n" }, { -400, "GET / HTTP/1.1\r\nA: b\n\r\n" },
        { -400, "GET / HTTP/1.1\r\nA: b\rc\r\n\r\n" }, { -400, "GET / HTTP/1.1\r\nno colon\r\n\r\n" },
        { -400, "GET / HTTP/1.1\r\n: v\r\n\r\n" }, { -400, "GET / HTTP/1.1\r\nA : v\r\n\r\n" },
        { -400, "GET / HTTP/1.1\r\nA: v\r\n folded\r\n\r\n" },
        { -400, "GET / HTTP/1.1\r\nA: \x01\r\n\r\n" }, { -400, "GET / HTTP/1.1\r\nA: \x7f\r\n\r\n" },
        { -400, "\x16\x03\x01\x02\r\n\r\n" }, { -400, "GET * HTTP/1.1\r\n\r\n" },
        { -400, "GET /a\tb HTTP/1.1\r\n\r\n" }, { -400, "GET / HTTP/1.1\r\nA\x80: v\r\n\r\n" },
        { -400, "\nGET / HTTP/1.1\r\n\r\n" }, { -400, "\r\nGET / HTTP/1.1\r\n\r\n" },
        { -400, "G@T / HTTP/2.0\r\n\r\n" }, /* the method is looked at before the version */
    };
    ok_http_request r;
    int all = 1;
    for (size_t i = 0; i < COUNT(t); i++) {
        int got = parse(t[i].text, &r);
        if (got != t[i].want) {
            printf("#   case %zu: %d, want %d\n", i, got, t[i].want);
            all = 0;
        }
    }
    CHECK("malformed: every vector", all);
    static const char nul[] = "GET / HTTP/1.1\r\nA: \0\r\n\r\n";
    CHECK("malformed: NUL in a value", ok_http_parse(nul, sizeof nul - 1, &r) == -400);
    static const char nul2[] = "GET /\0 HTTP/1.1\r\n\r\n";
    CHECK("malformed: NUL in the target", ok_http_parse(nul2, sizeof nul2 - 1, &r) == -400);
    static const char nul3[] = "GET / HTTP/1.1\r\nA\0: v\r\n\r\n";
    CHECK("malformed: NUL in a name", ok_http_parse(nul3, sizeof nul3 - 1, &r) == -400);
}

static void test_size_limits(void)
{
    ok_http_request r;
    size_t cap = OK_HTTP_MAX_HEAD + 100;
    char *big = malloc(cap);
    if (!big) abort();
    int n = snprintf(big, cap, "GET / HTTP/1.1\r\nA: ");
    memset(big + n, 'x', OK_HTTP_MAX_HEAD + 50 - (size_t)n);
    memcpy(big + OK_HTTP_MAX_HEAD - 4, "\r\n\r\n", 4);
    CHECK("limit: exactly 8192 is allowed", ok_http_parse(big, OK_HTTP_MAX_HEAD + 10, &r) == OK_HTTP_MAX_HEAD);
    memcpy(big + OK_HTTP_MAX_HEAD - 4, "xx\r\n\r\n", 6);
    CHECK("limit: one more is 431", ok_http_parse(big, OK_HTTP_MAX_HEAD + 10, &r) == -431);
    CHECK("limit: 8191 bytes, no end: more", ok_http_parse(big, OK_HTTP_MAX_HEAD - 1, &r) == 0);
    CHECK("limit: 8192 bytes, no end: 431", ok_http_parse(big, OK_HTTP_MAX_HEAD, &r) == -431);
    ok_http_parser p;
    ok_http_parser_init(&p);
    int rc = 0;
    for (size_t len = 1000; rc == 0 && len < OK_HTTP_MAX_HEAD + 10; len += 1000) {
        if (len > OK_HTTP_MAX_HEAD + 10) len = OK_HTTP_MAX_HEAD + 10;
        rc = ok_http_parser_feed(&p, big, len, &r);
    }
    if (rc == 0) rc = ok_http_parser_feed(&p, big, OK_HTTP_MAX_HEAD + 10, &r);
    CHECK("limit: incremental 431", rc == -431);
    CHECK("limit: constants pinned", OK_HTTP_MAX_HEAD == 8192 && OK_HTTP_MAX_HEADERS == 64);

    for (int count = OK_HTTP_MAX_HEADERS; count <= OK_HTTP_MAX_HEADERS + 1; count++) {
        n = snprintf(big, cap, "GET / HTTP/1.1\r\n");
        for (int i = 0; i < count; i++) n += snprintf(big + n, cap - (size_t)n, "A: b\r\n");
        n += snprintf(big + n, cap - (size_t)n, "\r\n");
        int got = ok_http_parse(big, (size_t)n, &r);
        CHECK(count > OK_HTTP_MAX_HEADERS ? "limit: 65 headers is 431" : "limit: 64 headers ok",
              got == (count > OK_HTTP_MAX_HEADERS ? -431 : n));
    }
    /* A bad 65th line is still 400: the line is checked before it is counted. */
    n = snprintf(big, cap, "GET / HTTP/1.1\r\n");
    for (int i = 0; i < 64; i++) n += snprintf(big + n, cap - (size_t)n, "A: b\r\n");
    n += snprintf(big + n, cap - (size_t)n, "bad line\r\n\r\n");
    CHECK("limit: malformed 65th line is 400", ok_http_parse(big, (size_t)n, &r) == -400);
    free(big);
}

/* ------------------------------------------------------- request rules */

static int get_rule(const char *text)
{
    ok_http_request r;
    if (parse(text, &r) <= 0) return -1;
    return ok_http_check_get(&r);
}

static void test_check_get(void)
{
    CHECK("get: plain GET", get_rule("GET / HTTP/1.1\r\n\r\n") == 0);
    CHECK("get: GET with Content-Length: 0", get_rule("GET / HTTP/1.1\r\nContent-Length: 0\r\n\r\n") == 0);
    CHECK("get: HEAD is 405", get_rule("HEAD / HTTP/1.1\r\n\r\n") == 405);
    CHECK("get: POST is 405", get_rule("POST / HTTP/1.1\r\nContent-Length: 3\r\n\r\n") == 405);
    CHECK("get: lower-case get is 405", get_rule("get / HTTP/1.1\r\n\r\n") == 405);
    CHECK("get: OPTIONS is 405", get_rule("OPTIONS / HTTP/1.1\r\n\r\n") == 405);
    CHECK("get: Transfer-Encoding is 400", get_rule("GET / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n") == 400);
    CHECK("get: empty Transfer-Encoding is 400", get_rule("GET / HTTP/1.1\r\ntransfer-encoding:\r\n\r\n") == 400);
    CHECK("get: Content-Length: 5 is 400", get_rule("GET / HTTP/1.1\r\nContent-Length: 5\r\n\r\n") == 400);
    CHECK("get: Content-Length: 00 is 400", get_rule("GET / HTTP/1.1\r\nContent-Length: 00\r\n\r\n") == 400);
    CHECK("get: empty Content-Length is 400", get_rule("GET / HTTP/1.1\r\nContent-Length:\r\n\r\n") == 400);
    CHECK("get: duplicate Content-Length 0,0 is 400",
          get_rule("GET / HTTP/1.1\r\nContent-Length: 0\r\ncontent-length: 0\r\n\r\n") == 400);
    CHECK("get: list Content-Length is 400", get_rule("GET / HTTP/1.1\r\nContent-Length: 0, 0\r\n\r\n") == 400);
    CHECK("get: CL 0 with TE is 400",
          get_rule("GET / HTTP/1.1\r\nContent-Length: 0\r\nTransfer-Encoding: identity\r\n\r\n") == 400);
    CHECK("get: NULL request is 405", ok_http_check_get(NULL) == 405);
}

static void test_paths_and_types(void)
{
    static const char *const good[] = { "/a", "/index.html", "/js/app-1.2_x.js", "/a/b/c.d.e", "/a..b" };
    static const char *const bad[] = {
        "", "/", "a", "//", "//a", "/a/", "/a//b", "/.", "/..", "/../a", "/a/..", "/a/../b",
        "/.git/config", "/a/.b", "/%2e%2e/a", "/a%2fb", "/a b", "/a\\b", "/..\\a", "/a:b", "/~a",
        "/a;b", "/a*", "/\xc3\xa9", "/...", "/a?b", "/a#b", "/.well-known/x",
    };
    int all = 1;
    for (size_t i = 0; i < COUNT(good); i++)
        if (!ok_http_path_ok(S(good[i]))) { printf("#   refused %s\n", good[i]); all = 0; }
    for (size_t i = 0; i < COUNT(bad); i++)
        if (ok_http_path_ok(S(bad[i]))) { printf("#   accepted %s\n", bad[i]); all = 0; }
    CHECK("paths: vectors", all);
    CHECK("paths: NUL inside", !ok_http_path_ok((ok_http_str){ "/a\0b", 4 }));

    CHECK("type: html", strcmp(ok_http_content_type("/x/index.html"), "text/html; charset=utf-8") == 0);
    CHECK("type: CSS upper", strcmp(ok_http_content_type("/a.CSS"), "text/css; charset=utf-8") == 0);
    CHECK("type: min.js", strcmp(ok_http_content_type("/a.min.js"), "text/javascript; charset=utf-8") == 0);
    CHECK("type: json", strcmp(ok_http_content_type("/a.json"), "application/json") == 0);
    CHECK("type: svg", strcmp(ok_http_content_type("/a.svg"), "image/svg+xml") == 0);
    CHECK("type: png", strcmp(ok_http_content_type("/a.png"), "image/png") == 0);
    CHECK("type: ico", strcmp(ok_http_content_type("/a.ico"), "image/x-icon") == 0);
    CHECK("type: woff2", strcmp(ok_http_content_type("/a.woff2"), "font/woff2") == 0);
    CHECK("type: txt", strcmp(ok_http_content_type("/a.txt"), "text/plain; charset=utf-8") == 0);
    CHECK("type: unknown", strcmp(ok_http_content_type("/a.exe"), "application/octet-stream") == 0);
    CHECK("type: not in table (.mjs, .webp)", strcmp(ok_http_content_type("/a.mjs"), "application/octet-stream") == 0 &&
                                                  strcmp(ok_http_content_type("/a.webp"), "application/octet-stream") == 0);
    CHECK("type: no dot", strcmp(ok_http_content_type("/html"), "application/octet-stream") == 0);
    CHECK("type: dot in dir only", strcmp(ok_http_content_type("/a.js/b"), "application/octet-stream") == 0);
    CHECK("type: dir with dot in a root", strcmp(ok_http_content_type("web.d/x"), "application/octet-stream") == 0);
    CHECK("type: NULL", strcmp(ok_http_content_type(NULL), "application/octet-stream") == 0);
    static const ok_http_type extra[] = { { ".webp", "image/webp" }, { ".JS", "application/x-test" }, { NULL, NULL } };
    CHECK("type_ex: extra ext", strcmp(ok_http_content_type_ex("/a.WEBP", extra, 3), "image/webp") == 0);
    CHECK("type_ex: extra overrides default", strcmp(ok_http_content_type_ex("/a.js", extra, 3), "application/x-test") == 0);
    CHECK("type_ex: falls back to defaults", strcmp(ok_http_content_type_ex("/a.png", extra, 3), "image/png") == 0);

    static const struct {
        int code;
        const char *reason;
    } reasons[] = {
        { 101, "Switching Protocols" }, { 200, "OK" }, { 400, "Bad Request" }, { 403, "Forbidden" },
        { 404, "Not Found" }, { 405, "Method Not Allowed" }, { 408, "Request Timeout" },
        { 426, "Upgrade Required" }, { 431, "Request Header Fields Too Large" },
        { 500, "Internal Server Error" }, { 503, "Service Unavailable" },
        { 505, "HTTP Version Not Supported" }, { 299, "Error" }, { -1, "Error" },
    };
    all = 1;
    for (size_t i = 0; i < COUNT(reasons); i++)
        if (strcmp(ok_http_reason(reasons[i].code), reasons[i].reason) != 0) all = 0;
    CHECK("reasons: historical phrases", all);
}

/* ------------------------------------------------------------ responses */

static void test_heads(void)
{
    char a[2048], b[2048];
    static const struct {
        int status;
        const char *type;
        uint64_t len;
    } cases[] = {
        { 200, "text/html; charset=utf-8", 0 }, { 200, "application/json", 12345 },
        { 404, "text/plain; charset=utf-8", 14 }, { 503, "x/y", UINT64_MAX },
        { 200, "audio/midi", 1 }, { 599, "a/b", 10 },
    };
    int all = 1;
    for (size_t i = 0; i < COUNT(cases); i++) {
        size_t n = ok_http_format_head(a, sizeof a, cases[i].status, cases[i].type, cases[i].len, NULL, 0);
        size_t m = ref_head(b, sizeof b, cases[i].status, cases[i].type, cases[i].len, NULL);
        if (n == 0 || n != m || memcmp(a, b, n) != 0) all = 0;
    }
    CHECK("head: byte-identical to the reference template", all);

    const ok_http_field f[] = {
        { "Content-Disposition", "attachment; filename=\"take-0001.mid\"" },
        { "Allow", "GET" },
    };
    size_t n = ok_http_format_head(a, sizeof a, 200, "audio/midi", 42, f, 2);
    size_t m = ref_head(b, sizeof b, 200, "audio/midi", 42,
                        "Content-Disposition: attachment; filename=\"take-0001.mid\"\r\nAllow: GET\r\n");
    CHECK("head: fields in order, identical", n && n == m && memcmp(a, b, n) == 0);
    CHECK("head: fits exactly / one short", ok_http_format_head(a, n, 200, "audio/midi", 42, f, 2) == n &&
                                                ok_http_format_head(a, n - 1, 200, "audio/midi", 42, f, 2) == 0);
    int caps = 1;
    for (size_t cap = 0; cap < n; cap++)
        if (ok_http_format_head(a, cap, 200, "audio/midi", 42, f, 2) != 0) caps = 0;
    CHECK("head: every smaller cap refused", caps);

    /* Injection and misuse: nothing is formatted. */
    const ok_http_field crlf[] = { { "X-A", "v\r\nSet-Cookie: x=1" } };
    const ok_http_field lf[] = { { "X-A", "v\nX: y" } };
    const ok_http_field nul_name[] = { { "X A", "v" } };
    const ok_http_field colon[] = { { "X-A:", "v" } };
    const ok_http_field empty_name[] = { { "", "v" } };
    const ok_http_field null_value[] = { { "X-A", NULL } };
    const ok_http_field high[] = { { "X-A", "caf\xc3\xa9" } };
    const ok_http_field del[] = { { "X-A", "a\x7f" } };
    const ok_http_field ok_tab[] = { { "X-A", "a\tb" } };
    CHECK("inject: CRLF in value", ok_http_format_head(a, sizeof a, 200, "a/b", 0, crlf, 1) == 0);
    CHECK("inject: LF in value", ok_http_format_head(a, sizeof a, 200, "a/b", 0, lf, 1) == 0);
    CHECK("inject: space in name", ok_http_format_head(a, sizeof a, 200, "a/b", 0, nul_name, 1) == 0);
    CHECK("inject: colon in name", ok_http_format_head(a, sizeof a, 200, "a/b", 0, colon, 1) == 0);
    CHECK("inject: empty name", ok_http_format_head(a, sizeof a, 200, "a/b", 0, empty_name, 1) == 0);
    CHECK("inject: NULL value", ok_http_format_head(a, sizeof a, 200, "a/b", 0, null_value, 1) == 0);
    CHECK("inject: non-ASCII value", ok_http_format_head(a, sizeof a, 200, "a/b", 0, high, 1) == 0);
    CHECK("inject: DEL in value", ok_http_format_head(a, sizeof a, 200, "a/b", 0, del, 1) == 0);
    CHECK("inject: HTAB allowed", ok_http_format_head(a, sizeof a, 200, "a/b", 0, ok_tab, 1) > 0);
    CHECK("inject: CRLF in type", ok_http_format_head(a, sizeof a, 200, "a/b\r\nX: y", 0, NULL, 0) == 0);
    CHECK("inject: empty / NULL type", ok_http_format_head(a, sizeof a, 200, "", 0, NULL, 0) == 0 &&
                                           ok_http_format_head(a, sizeof a, 200, NULL, 0, NULL, 0) == 0);
    CHECK("misuse: fields NULL with n", ok_http_format_head(a, sizeof a, 200, "a/b", 0, NULL, 1) == 0);
    CHECK("misuse: status range", ok_http_format_head(a, sizeof a, 101, "a/b", 0, NULL, 0) == 0 &&
                                      ok_http_format_head(a, sizeof a, 600, "a/b", 0, NULL, 0) == 0 &&
                                      ok_http_format_head(a, sizeof a, 199, "a/b", 0, NULL, 0) == 0 &&
                                      ok_http_format_head(NULL, 10, 200, "a/b", 0, NULL, 0) == 0);
    static const char *const owned[] = {
        "Content-Type", "content-length", "CACHE-CONTROL", "Connection", "x-content-type-options",
        "X-Frame-Options", "Cross-Origin-Resource-Policy", "Transfer-Encoding",
    };
    int refused = 1;
    for (size_t i = 0; i < COUNT(owned); i++) {
        const ok_http_field o = { owned[i], "x" };
        if (ok_http_format_head(a, sizeof a, 200, "a/b", 0, &o, 1) != 0) refused = 0;
    }
    CHECK("fields: headers OkCore owns are refused (any case)", refused);
    const ok_http_field up = { "Upgrade", "websocket" };
    CHECK("fields: Upgrade allowed outside a 101", ok_http_format_head(a, sizeof a, 426, "a/b", 0, &up, 1) > 0);

    /* Long field values up to the response head limit. */
    static char longv[OK_HTTP_MAX_RESPONSE_HEAD];
    memset(longv, 'v', sizeof longv - 1);
    longv[sizeof longv - 1] = '\0';
    const ok_http_field lv = { "X-Long", longv };
    sink s;
    ok_http_out out;
    sink_init(&s, &out);
    CHECK("respond_head: too large is refused, nothing written",
          ok_http_respond_head(&out, 200, "a/b", 0, &lv, 1) == -1 && s.len == 0 && out.bytes == 0 && !out.error);
}

static void test_respond(void)
{
    char want[2048];
    sink s;
    ok_http_out out;

    sink_init(&s, &out);
    ref_error(want, sizeof want, 404, NULL, 1);
    CHECK("error: 404 with body", ok_http_respond_error(&out, 404, NULL, 0, true) == 0 && sink_is(&s, want) &&
                                      out.bytes == s.len);
    sink_init(&s, &out);
    const ok_http_field allow = { "Allow", "GET" };
    ref_error(want, sizeof want, 405, "Allow: GET\r\n", 0);
    CHECK("error: 405 for HEAD, Content-Length but no body",
          ok_http_respond_error(&out, 405, &allow, 1, false) == 0 && sink_is(&s, want) &&
              strstr(s.data, "Content-Length: 23\r\n") != NULL);
    int all = 1;
    static const int codes[] = { 400, 403, 404, 405, 408, 426, 431, 500, 503, 505 };
    for (size_t i = 0; i < COUNT(codes); i++) {
        sink_init(&s, &out);
        ref_error(want, sizeof want, codes[i], NULL, 1);
        if (ok_http_respond_error(&out, codes[i], NULL, 0, true) != 0 || !sink_is(&s, want)) all = 0;
    }
    CHECK("error: every status BreadMix sends, byte-identical", all);

    sink_init(&s, &out);
    ref_head(want, sizeof want, 200, "application/json", 7, NULL);
    strcat(want, "{\"a\":1}");
    CHECK("respond: head + body", ok_http_respond(&out, 200, "application/json", "{\"a\":1}", 7, NULL, 0) == 0 &&
                                      sink_is(&s, want) && s.calls == 2);
    sink_init(&s, &out);
    CHECK("respond: empty body is one write", ok_http_respond(&out, 200, "a/b", NULL, 0, NULL, 0) == 0 && s.calls == 1);
    CHECK("respond: NULL body with length refused", ok_http_respond(&out, 200, "a/b", NULL, 3, NULL, 0) == -1);

    /* Sink failures latch; refusals do not. */
    sink_init(&s, &out);
    s.fail_after = 1;
    CHECK("sink: body write fails -> -1, latched",
          ok_http_respond(&out, 200, "a/b", "xyz", 3, NULL, 0) == -1 && out.error && s.calls == 1);
    s.fail_after = -1;
    CHECK("sink: nothing written after a failure", ok_http_respond_error(&out, 500, NULL, 0, true) == -1 && s.calls == 1);
    sink_init(&s, &out);
    const ok_http_field bad = { "Content-Length", "1" };
    CHECK("sink: refusal does not latch", ok_http_respond_error(&out, 404, &bad, 1, true) == -1 && !out.error &&
                                              ok_http_respond_error(&out, 404, NULL, 0, true) == 0);
    ok_http_out none = { 0 };
    CHECK("sink: missing write() fails", ok_http_respond_error(&none, 404, NULL, 0, true) == -1 &&
                                             ok_http_respond_error(NULL, 404, NULL, 0, true) == -1);

    /* 101 */
    sink_init(&s, &out);
    const ok_http_field proto = { "Sec-WebSocket-Protocol", "chat" };
    CHECK("switch: generic 101", ok_http_respond_switch(&out, "h2c", &proto, 1) == 0 &&
                                     sink_is(&s, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: h2c\r\n"
                                                 "Connection: Upgrade\r\nSec-WebSocket-Protocol: chat\r\n\r\n"));
    const ok_http_field upg = { "upgrade", "x" }, conn = { "Connection", "x" };
    sink_init(&s, &out);
    CHECK("switch: refuses Upgrade/Connection fields, bad protocol",
          ok_http_respond_switch(&out, "h2c", &upg, 1) == -1 && ok_http_respond_switch(&out, "h2c", &conn, 1) == -1 &&
              ok_http_respond_switch(&out, "a b", NULL, 0) == -1 &&
              ok_http_respond_switch(&out, NULL, NULL, 0) == -1 && s.len == 0);
}

/* ---------------------------------------------------------- WebSocket */

/* Strict reference: what an encoder produces, nothing else (BreadMix's
 * bm_base64_decode rules). Returns the byte count or -1. */
static int ref_b64_decode(const char *t, size_t len)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (len % 4) return -1;
    int n = 0;
    for (size_t i = 0; i < len; i += 4) {
        int pad = 0;
        if (i + 4 == len) pad = t[i + 3] != '=' ? 0 : t[i + 2] != '=' ? 1 : 2;
        unsigned long v = 0;
        for (int k = 0; k < 4; k++) {
            int d = 0;
            if (k < 4 - pad) {
                const char *c = t[i + (size_t)k] ? strchr(abc, t[i + (size_t)k]) : NULL;
                if (!c) return -1;
                d = (int)(c - abc);
            }
            v = v << 6 | (unsigned long)d;
        }
        if ((pad == 1 && (v & 0xFF)) || (pad == 2 && (v & 0xFFFF))) return -1;
        n += 3 - pad;
    }
    return n;
}

static int ws(const char *headers, ok_http_str *key)
{
    char t[1024];
    ok_http_request r;
    snprintf(t, sizeof t, "GET /ws HTTP/1.1\r\nHost: localhost:8686\r\n%s\r\n", headers);
    if (parse(t, &r) <= 0) return -1;
    return ok_http_ws_check(&r, key);
}

#define WS_GOOD_KEY "dGhlIHNhbXBsZSBub25jZQ=="
#define WS_UP "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"

static void test_ws(void)
{
    ok_http_str key;
    CHECK("ws: good", ws(WS_UP "Sec-WebSocket-Key: " WS_GOOD_KEY "\r\n", &key) == 0 &&
                          ok_http_eq(key, WS_GOOD_KEY));
    CHECK("ws: tokens in lists, any case",
          ws("Upgrade: foo, WebSocket\r\nConnection: keep-alive, upgrade\r\nSec-WebSocket-Version: 13\r\n"
             "Sec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 0);
    {
        ok_http_request r;
        parse("GET /ws HTTP/1.0\r\n" WS_UP "Sec-WebSocket-Key: " WS_GOOD_KEY "\r\n\r\n", &r);
        CHECK("ws: HTTP/1.0 -> 426", ok_http_ws_check(&r, &key) == 426 && key.len == 0);
    }
    CHECK("ws: no Upgrade -> 426", ws("Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: no Connection token -> 426", ws("Upgrade: websocket\r\nConnection: keep-alive\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: version missing -> 426", ws("Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: version 8 -> 426", ws("Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 8\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: version twice -> 426", ws(WS_UP "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: version list -> 426", ws("Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13, 8\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 426);
    CHECK("ws: version beats key (426 before 400)", ws("Upgrade: websocket\r\nConnection: Upgrade\r\n", NULL) == 426);
    CHECK("ws: key missing -> 400", ws(WS_UP, NULL) == 400);
    CHECK("ws: key twice -> 400", ws(WS_UP "Sec-WebSocket-Key: " WS_GOOD_KEY "\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n", NULL) == 400);
    CHECK("ws: key not canonical -> 400", ws(WS_UP "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZR==\r\n", NULL) == 400);
    CHECK("ws: key wrong length -> 400", ws(WS_UP "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ=\r\n", NULL) == 400);
    CHECK("ws: NULL request", ok_http_ws_check(NULL, &key) == 400);

    /* Key validity equals "decodes to exactly 16 bytes" for every 24-byte
     * candidate built from interesting characters at the tail positions. */
    static const char probe[] = "AQgwBRhx+/=9-_.* a\x80";
    char k[25];
    int same = 1;
    long tried = 0;
    memcpy(k, WS_GOOD_KEY, 25);
    for (size_t a = 0; a < sizeof probe - 1; a++)
        for (size_t b = 0; b < sizeof probe - 1; b++)
            for (size_t c = 0; c < sizeof probe - 1; c++)
                for (size_t d = 0; d < sizeof probe - 1; d++) {
                    k[20] = probe[a], k[21] = probe[b], k[22] = probe[c], k[23] = probe[d];
                    ok_http_request r;
                    memset(&r, 0, sizeof r);
                    r.minor = 1;
                    r.n_headers = 4;
                    r.headers[0].name = S("Upgrade"), r.headers[0].value = S("websocket");
                    r.headers[1].name = S("Connection"), r.headers[1].value = S("Upgrade");
                    r.headers[2].name = S("Sec-WebSocket-Version"), r.headers[2].value = S("13");
                    r.headers[3].name = S("Sec-WebSocket-Key"), r.headers[3].value = (ok_http_str){ k, 24 };
                    int ours = ok_http_ws_check(&r, NULL) == 0;
                    int ref = ref_b64_decode(k, 24) == 16;
                    if (ours != ref) {
                        printf("#   key %.24s: ours %d ref %d\n", k, ours, ref);
                        same = 0;
                    }
                    tried++;
                }
    CHECK("ws: key rule equals strict base64-of-16 (tail sweep)", same && tried > 1000);
    srand(12345);
    same = 1;
    for (int i = 0; i < 200000; i++) {
        static const char pool[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
        for (int j = 0; j < 24; j++) k[j] = pool[rand() % (int)(sizeof pool - 1)];
        if (i % 3 == 0) k[22] = k[23] = '=';
        ok_http_str ks = { k, 24 };
        ok_http_request r;
        memset(&r, 0, sizeof r);
        r.minor = 1;
        r.n_headers = 4;
        r.headers[0].name = S("Upgrade"), r.headers[0].value = S("websocket");
        r.headers[1].name = S("Connection"), r.headers[1].value = S("Upgrade");
        r.headers[2].name = S("Sec-WebSocket-Version"), r.headers[2].value = S("13");
        r.headers[3].name = S("Sec-WebSocket-Key"), r.headers[3].value = ks;
        if ((ok_http_ws_check(&r, NULL) == 0) != (ref_b64_decode(k, 24) == 16)) same = 0;
    }
    CHECK("ws: key rule equals strict base64-of-16 (random)", same);

    sink s;
    ok_http_out out;
    sink_init(&s, &out);
    /* RFC 6455 1.3 sample: that key's accept value. */
    CHECK("ws: 101 head byte-identical",
          ok_http_ws_respond(&out, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0 &&
              sink_is(&s, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n"));
    sink_init(&s, &out);
    CHECK("ws: bad accept refused", ok_http_ws_respond(&out, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo") == -1 &&
                                        ok_http_ws_respond(&out, "s3pPLMBiTxaQ9kYGzzhZRbK+xO\r\n") == -1 &&
                                        ok_http_ws_respond(&out, "s3pPLMBiTxaQ9kYGzzhZRbK+xOoo") == -1 &&
                                        ok_http_ws_respond(&out, NULL) == -1 && s.len == 0);
    char want[1024];
    sink_init(&s, &out);
    ref_error(want, sizeof want, 426, "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\n", 1);
    CHECK("ws: 426 refusal byte-identical", ok_http_ws_refuse(&out, 426) == 0 && sink_is(&s, want));
    sink_init(&s, &out);
    ref_error(want, sizeof want, 503, NULL, 1);
    CHECK("ws: 503 refusal is a plain error", ok_http_ws_refuse(&out, 503) == 0 && sink_is(&s, want));
}

/* ------------------------------------------------------------ dispatch */

typedef struct app {
    int admit_status;   /* what admit() returns */
    int calls[16];      /* per handler id */
    int last_file_calls;
    char last_file[OK_HTTP_MAX_FILE_PATH + 1];
    char last_type[128];
} app;

typedef struct handler_ctx {
    app *a;
    int id;
    int mode; /* see h_generic */
} handler_ctx;

enum { H_JSON, H_NEXT, H_STATUS_503, H_DONE_SILENT, H_DEFER, H_UPGRADE, H_WRITE_THEN_NEXT,
       H_WEIRD, H_WRITE_THEN_STATUS, H_WRITE_THEN_DEFER, H_REFUSED_HEAD };

static int h_generic(ok_http_out *out, const ok_http_request *req, void *user)
{
    handler_ctx *h = user;
    h->a->calls[h->id]++;
    char body[256];
    int n = snprintf(body, sizeof body, "{\"id\":%d,\"path\":\"%.*s\"}", h->id, (int)req->path.len, req->path.s);
    switch (h->mode) {
    case H_JSON:
        return ok_http_respond(out, 200, "application/json", body, (size_t)n, NULL, 0) == 0 ? OK_HTTP_DONE : OK_HTTP_FAILED;
    case H_NEXT: return OK_HTTP_NEXT;
    case H_STATUS_503: return 503;
    case H_DONE_SILENT: return OK_HTTP_DONE;
    case H_DEFER: return OK_HTTP_DEFERRED;
    case H_UPGRADE: {
        ok_http_str key;
        int st = ok_http_ws_check(req, &key);
        if (st) return ok_http_ws_refuse(out, st) == 0 ? OK_HTTP_DONE : OK_HTTP_FAILED;
        return ok_http_ws_respond(out, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0 ? OK_HTTP_UPGRADED : OK_HTTP_FAILED;
    }
    case H_WRITE_THEN_NEXT:
        ok_http_respond_head(out, 200, "a/b", 0, NULL, 0);
        return OK_HTTP_NEXT;
    case H_WEIRD: return 12345;
    case H_WRITE_THEN_STATUS:
        ok_http_respond_head(out, 200, "a/b", 0, NULL, 0);
        return 404;
    case H_WRITE_THEN_DEFER:
        ok_http_respond_head(out, 200, "a/b", 0, NULL, 0);
        return OK_HTTP_DEFERRED;
    case H_REFUSED_HEAD: {
        const ok_http_field bad = { "X", "a\r\nb" };
        ok_http_respond_head(out, 200, "a/b", 0, &bad, 1);
        return OK_HTTP_DONE;
    }
    }
    return -1;
}

typedef struct fake_file {
    const char *path;
    const char *data;
} fake_file;

static const fake_file g_files[] = {
    { "web/index.html", "<!doctype html>" },
    { "web/app.js", "console.log(1)" },
    { "web/js/a-1.2_b.min.js", "x" },
    { "web/style.CSS", "body{}" },
    { "web/api/secret.json", "{\"secret\":1}" },
    { "web/home.html", "home" },
    { "/index.html", "root index" },
    { "web/notes.webp", "RIFF" },
};

static int file_cb(ok_http_out *out, const ok_http_request *req, const char *file, const char *type, void *user)
{
    app *a = user;
    (void)req;
    a->last_file_calls++;
    snprintf(a->last_file, sizeof a->last_file, "%s", file);
    snprintf(a->last_type, sizeof a->last_type, "%s", type);
    for (size_t i = 0; i < COUNT(g_files); i++) {
        if (strcmp(g_files[i].path, file) != 0) continue;
        size_t n = strlen(g_files[i].data);
        if (ok_http_respond_head(out, 200, type, n, NULL, 0) != 0) return OK_HTTP_FAILED;
        /* the caller would stream the file; here it is small */
        return out->write(out->ctx, g_files[i].data, n) == 0 ? OK_HTTP_DONE : OK_HTTP_FAILED;
    }
    if (strstr(file, "next")) return OK_HTTP_NEXT;
    return 404;
}

static int admit_cb(const ok_http_request *req, void *user)
{
    app *a = user;
    ok_http_str host;
    if (a->admit_status) return a->admit_status;
    /* a Host policy: exactly one, ours */
    return ok_http_header(req, "Host", &host) == 1 && ok_http_eq_nocase(host, "localhost:8686") ? 0 : 403;
}

static app g_app;
static handler_ctx g_h[16];

static ok_http_site make_site(ok_http_route *routes, size_t n)
{
    ok_http_site site;
    memset(&site, 0, sizeof site);
    site.routes = routes;
    site.n_routes = n;
    site.admit = admit_cb;
    site.root = "web";
    site.file = file_cb;
    site.user = &g_app;
    return site;
}

static sink g_s;
static ok_http_out g_out;
static size_t g_head;

static int serve(const ok_http_site *site, const char *text)
{
    sink_init(&g_s, &g_out);
    memset(&g_app.calls, 0, sizeof g_app.calls);
    g_app.last_file_calls = 0;
    g_app.last_file[0] = '\0';
    size_t n = strlen(text);
    memcpy(g_keep, text, n);
    return ok_http_serve(site, NULL, &g_out, g_keep, n, &g_head);
}

static int starts(const sink *s, const char *prefix)
{
    size_t n = strlen(prefix);
    if (s->len >= n && memcmp(s->data, prefix, n) == 0) return 1;
    printf("#   got [%.*s], want prefix [%s]\n", (int)(s->len < 200 ? s->len : 200), s->data, prefix);
    return 0;
}

static int body_is(const sink *s, const char *body)
{
    const char *end = NULL;
    for (size_t i = 0; i + 4 <= s->len; i++)
        if (memcmp(s->data + i, "\r\n\r\n", 4) == 0) { end = s->data + i + 4; break; }
    if (!end) return 0;
    size_t n = strlen(body);
    return (size_t)(s->data + s->len - end) == n && memcmp(end, body, n) == 0;
}

#define H(host) "Host: " host "\r\n"
#define GET(path) "GET " path " HTTP/1.1\r\n" H("localhost:8686") "\r\n"

static void test_dispatch(void)
{
    for (int i = 0; i < 16; i++) g_h[i] = (handler_ctx){ &g_app, i, H_JSON };
    g_h[3].mode = H_NEXT;
    g_h[5].mode = H_STATUS_503;
    g_h[6].mode = H_DONE_SILENT;
    g_h[7].mode = H_DEFER;
    g_h[8].mode = H_UPGRADE;
    g_h[9].mode = H_WRITE_THEN_NEXT;
    g_h[10].mode = H_WEIRD;
    g_h[11].mode = H_WRITE_THEN_STATUS;
    g_h[12].mode = H_WRITE_THEN_DEFER;
    g_h[13].mode = H_REFUSED_HEAD;
    ok_http_route routes[] = {
        { "/ws", 0, h_generic, &g_h[8] },
        { "/api/version", 0, h_generic, &g_h[0] },
        { "/api/arrange", 0, h_generic, &g_h[3] },      /* declines -> next match */
        { "/api/arrange", 0, h_generic, &g_h[1] },
        { "/api/busy", 0, h_generic, &g_h[5] },
        { "/api/silent", 0, h_generic, &g_h[6] },
        { "/api/defer", 0, h_generic, &g_h[7] },
        { "/api/wnext", 0, h_generic, &g_h[9] },
        { "/api/weird", 0, h_generic, &g_h[10] },
        { "/api/wstatus", 0, h_generic, &g_h[11] },
        { "/api/wdefer", 0, h_generic, &g_h[12] },
        { "/api/refused", 0, h_generic, &g_h[13] },
        { "/api/takes/", OK_HTTP_PREFIX, h_generic, &g_h[2] },
        { "/api/exports/", OK_HTTP_PREFIX, h_generic, &g_h[3] }, /* declines -> reserved */
        { "/api/", OK_HTTP_PREFIX, NULL, NULL },                  /* reserved namespace */
        { NULL, 0, h_generic, &g_h[4] },                          /* ignored */
    };
    ok_http_site site = make_site(routes, COUNT(routes));
    char want[2048];

    /* --- order of checks --- */
    CHECK("order: parse error first (bad Host too)", serve(&site, "GET / HTTP/2.0\r\nHost: evil\r\n\r\n") == OK_HTTP_DONE &&
                                                         starts(&g_s, "HTTP/1.1 505 HTTP Version Not Supported\r\n") &&
                                                         body_is(&g_s, "505 HTTP Version Not Supported\n") && g_head == 0);
    {
        static char many[4096];
        int n = snprintf(many, sizeof many, "GET / HTTP/1.1\r\n");
        for (int i = 0; i < 65; i++) n += snprintf(many + n, sizeof many - (size_t)n, "A: b\r\n");
        snprintf(many + n, sizeof many - (size_t)n, "\r\n");
        ref_error(want, sizeof want, 431, NULL, 1);
        CHECK("order: 431 answered with body, before admit", serve(&site, many) == OK_HTTP_DONE && sink_is(&g_s, want));
    }
    CHECK("order: no Host -> 403 from the policy", serve(&site, "GET / HTTP/1.1\r\nA: b\r\n\r\n") == OK_HTTP_DONE &&
                                                       starts(&g_s, "HTTP/1.1 403 Forbidden\r\n"));
    CHECK("order: Host (admit) before method", serve(&site, "POST /x HTTP/1.1\r\nHost: evil:8686\r\n\r\n") == OK_HTTP_DONE &&
                                                   starts(&g_s, "HTTP/1.1 403 Forbidden\r\n") && body_is(&g_s, "403 Forbidden\n"));
    CHECK("order: admit refusal of HEAD has no body", serve(&site, "HEAD / HTTP/1.1\r\n\r\n") == OK_HTTP_DONE &&
                                                          starts(&g_s, "HTTP/1.1 403 Forbidden\r\n") && body_is(&g_s, "") &&
                                                          strstr(g_s.data, "Content-Length: 14\r\n"));
    CHECK("order: duplicate Host refused by policy", serve(&site, "GET / HTTP/1.1\r\n" H("localhost:8686") H("localhost:8686") "\r\n") == OK_HTTP_DONE &&
                                                         starts(&g_s, "HTTP/1.1 403 "));
    ref_error(want, sizeof want, 405, "Allow: GET\r\n", 1);
    CHECK("order: method before body (POST with body)",
          serve(&site, "POST /api/version HTTP/1.1\r\n" H("localhost:8686") "Content-Length: 5\r\n\r\nhello") == OK_HTTP_DONE &&
              sink_is(&g_s, want) && g_app.calls[0] == 0);
    ref_error(want, sizeof want, 405, "Allow: GET\r\n", 0);
    CHECK("order: HEAD gets 405 without body", serve(&site, "HEAD /api/version HTTP/1.1\r\n" H("localhost:8686") "\r\n") == OK_HTTP_DONE &&
                                                   sink_is(&g_s, want));
    ref_error(want, sizeof want, 400, NULL, 1);
    CHECK("order: body before path", serve(&site, "GET /api/version HTTP/1.1\r\n" H("localhost:8686") "Transfer-Encoding: chunked\r\n\r\n") == OK_HTTP_DONE &&
                                         sink_is(&g_s, want) && g_app.calls[0] == 0);
    CHECK("order: duplicate Content-Length", serve(&site, "GET / HTTP/1.1\r\n" H("localhost:8686") "Content-Length: 0\r\nContent-Length: 0\r\n\r\n") == OK_HTTP_DONE &&
                                                 sink_is(&g_s, want) && g_app.last_file_calls == 0);
    g_app.admit_status = 418;
    CHECK("admit: any 4xx status is used", serve(&site, GET("/")) == OK_HTTP_DONE && starts(&g_s, "HTTP/1.1 418 Error\r\n"));
    g_app.admit_status = 7;
    CHECK("admit: a non-error status becomes 500", serve(&site, GET("/")) == OK_HTTP_DONE &&
                                                       starts(&g_s, "HTTP/1.1 500 Internal Server Error\r\n"));
    g_app.admit_status = 0;

    /* --- routes --- */
    CHECK("route: exact", serve(&site, GET("/api/version?x=1")) == OK_HTTP_DONE && g_app.calls[0] == 1 &&
                              starts(&g_s, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n") &&
                              body_is(&g_s, "{\"id\":0,\"path\":\"/api/version\"}"));
    CHECK("route: exact is exact", serve(&site, GET("/api/version/")) == OK_HTTP_DONE && g_app.calls[0] == 0 &&
                                       starts(&g_s, "HTTP/1.1 404 "));
    CHECK("route: case-sensitive", serve(&site, GET("/API/version")) == OK_HTTP_DONE && g_app.calls[0] == 0 &&
                                       g_app.last_file_calls == 1 && starts(&g_s, "HTTP/1.1 404 "));
    CHECK("route: NEXT falls through to the next match", serve(&site, GET("/api/arrange")) == OK_HTTP_DONE &&
                                                             g_app.calls[3] == 1 && g_app.calls[1] == 1 &&
                                                             body_is(&g_s, "{\"id\":1,\"path\":\"/api/arrange\"}"));
    CHECK("route: prefix", serve(&site, GET("/api/takes/12/automation.mid")) == OK_HTTP_DONE && g_app.calls[2] == 1);
    CHECK("route: prefix itself", serve(&site, GET("/api/takes/")) == OK_HTTP_DONE && g_app.calls[2] == 1);
    CHECK("route: prefix needs the slash", serve(&site, GET("/api/takes")) == OK_HTTP_DONE && g_app.calls[2] == 0 &&
                                               starts(&g_s, "HTTP/1.1 404 ") && g_app.last_file_calls == 0);
    ref_error(want, sizeof want, 404, NULL, 1);
    CHECK("route: reserved namespace is 404, never a file", serve(&site, GET("/api/secret.json")) == OK_HTTP_DONE &&
                                                                sink_is(&g_s, want) && g_app.last_file_calls == 0);
    CHECK("route: declined prefix falls into the reserved namespace", serve(&site, GET("/api/exports/1/a.wav")) == OK_HTTP_DONE &&
                                                                          g_app.calls[3] == 1 && sink_is(&g_s, want));
    CHECK("route: /api (no slash) is a static path", serve(&site, GET("/api")) == OK_HTTP_DONE &&
                                                         g_app.last_file_calls == 1 && strcmp(g_app.last_file, "web/api") == 0);
    ref_error(want, sizeof want, 503, NULL, 1);
    CHECK("handler: status -> error", serve(&site, GET("/api/busy")) == OK_HTTP_DONE && sink_is(&g_s, want));
    ref_error(want, sizeof want, 500, NULL, 1);
    CHECK("handler: DONE without writing -> 500", serve(&site, GET("/api/silent")) == OK_HTTP_DONE && sink_is(&g_s, want));
    CHECK("handler: unknown result -> 500", serve(&site, GET("/api/weird")) == OK_HTTP_DONE && sink_is(&g_s, want));
    CHECK("handler: refused head -> 500", serve(&site, GET("/api/refused")) == OK_HTTP_DONE && sink_is(&g_s, want));
    CHECK("handler: DEFERRED writes nothing", serve(&site, GET("/api/defer")) == OK_HTTP_DEFERRED && g_s.len == 0 &&
                                                  g_app.calls[7] == 1);
    CHECK("handler: wrote then NEXT -> FAILED", serve(&site, GET("/api/wnext")) == OK_HTTP_FAILED);
    CHECK("handler: wrote then status -> FAILED", serve(&site, GET("/api/wstatus")) == OK_HTTP_FAILED);
    CHECK("handler: wrote then DEFERRED -> FAILED", serve(&site, GET("/api/wdefer")) == OK_HTTP_FAILED);

    /* --- upgrade and leftover bytes --- */
    const char *up = "GET /ws HTTP/1.1\r\n" H("localhost:8686") WS_UP "Sec-WebSocket-Key: " WS_GOOD_KEY "\r\n\r\n";
    char req[1024];
    snprintf(req, sizeof req, "%s\x81\x85\x01\x02\x03\x04" "abcde", up);
    CHECK("upgrade: UPGRADED with leftover frames", serve(&site, req) == OK_HTTP_UPGRADED && g_head == strlen(up) &&
                                                        strlen(req) - g_head == 11 &&
                                                        memcmp(g_keep + g_head, "\x81\x85", 2) == 0 &&
                                                        starts(&g_s, "HTTP/1.1 101 Switching Protocols\r\n"));
    ref_error(want, sizeof want, 426, "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\n", 1);
    CHECK("upgrade: plain GET /ws -> 426", serve(&site, GET("/ws")) == OK_HTTP_DONE && sink_is(&g_s, want));
    CHECK("upgrade: POST /ws -> 405", serve(&site, "POST /ws HTTP/1.1\r\n" H("localhost:8686") "\r\n") == OK_HTTP_DONE &&
                                          starts(&g_s, "HTTP/1.1 405 "));

    /* --- static files --- */
    CHECK("file: / is the index", serve(&site, GET("/")) == OK_HTTP_DONE && strcmp(g_app.last_file, "web/index.html") == 0 &&
                                      starts(&g_s, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: 15\r\n") &&
                                      body_is(&g_s, "<!doctype html>"));
    CHECK("file: query ignored", serve(&site, GET("/app.js?v=2")) == OK_HTTP_DONE && strcmp(g_app.last_file, "web/app.js") == 0 &&
                                     strcmp(g_app.last_type, "text/javascript; charset=utf-8") == 0);
    CHECK("file: nested", serve(&site, GET("/js/a-1.2_b.min.js")) == OK_HTTP_DONE && body_is(&g_s, "x"));
    CHECK("file: type by extension, any case", serve(&site, GET("/style.CSS")) == OK_HTTP_DONE &&
                                                   strcmp(g_app.last_type, "text/css; charset=utf-8") == 0);
    CHECK("file: missing -> callback 404", serve(&site, GET("/nope.txt")) == OK_HTTP_DONE && g_app.last_file_calls == 1 &&
                                               starts(&g_s, "HTTP/1.1 404 Not Found\r\n"));
    CHECK("file: callback NEXT -> 404", serve(&site, GET("/next.txt")) == OK_HTTP_DONE && starts(&g_s, "HTTP/1.1 404 "));
    static const char *const unsafe[] = {
        "/../etc/passwd", "/a/../../x", "/.git/config", "/a//b", "/a/", "/%2e%2e/x", "/a\\b", "/.hidden",
    };
    int none = 1;
    for (size_t i = 0; i < COUNT(unsafe); i++) {
        char t[256];
        snprintf(t, sizeof t, "GET %s HTTP/1.1\r\n" H("localhost:8686") "\r\n", unsafe[i]);
        if (serve(&site, t) != OK_HTTP_DONE || g_app.last_file_calls != 0 || !starts(&g_s, "HTTP/1.1 404 ")) none = 0;
    }
    CHECK("file: unsafe paths are 404 without a callback", none);
    static char longp[OK_HTTP_MAX_FILE_PATH + 64];
    memcpy(longp, "GET /", 5);
    memset(longp + 5, 'a', OK_HTTP_MAX_FILE_PATH);
    strcpy(longp + 5 + OK_HTTP_MAX_FILE_PATH, " HTTP/1.1\r\n" H("localhost:8686") "\r\n");
    CHECK("file: too long for the buffer -> 404", serve(&site, longp) == OK_HTTP_DONE && g_app.last_file_calls == 0 &&
                                                       starts(&g_s, "HTTP/1.1 404 "));
    /* root + "/" + name + NUL: the longest name that fits is cap - 5 bytes for "web/". */
    memset(longp + 5, 'a', OK_HTTP_MAX_FILE_PATH - 5);
    strcpy(longp + 5 + OK_HTTP_MAX_FILE_PATH - 5, " HTTP/1.1\r\n" H("localhost:8686") "\r\n");
    CHECK("file: exactly fitting name reaches the callback", serve(&site, longp) == OK_HTTP_DONE && g_app.last_file_calls == 1 &&
                                                                  strlen(g_app.last_file) == OK_HTTP_MAX_FILE_PATH - 1);
    memset(longp + 5, 'a', OK_HTTP_MAX_FILE_PATH - 4);
    strcpy(longp + 5 + OK_HTTP_MAX_FILE_PATH - 4, " HTTP/1.1\r\n" H("localhost:8686") "\r\n");
    CHECK("file: one byte longer -> 404", serve(&site, longp) == OK_HTTP_DONE && g_app.last_file_calls == 0);

    site.root = "web///";
    CHECK("file: trailing slashes on root dropped", serve(&site, GET("/app.js")) == OK_HTTP_DONE &&
                                                        strcmp(g_app.last_file, "web/app.js") == 0);
    site.root = "/";
    CHECK("file: root \"/\"", serve(&site, GET("/")) == OK_HTTP_DONE && strcmp(g_app.last_file, "/index.html") == 0 &&
                                  body_is(&g_s, "root index"));
    site.root = "web";
    site.index = "/home.html";
    CHECK("file: custom index", serve(&site, GET("/")) == OK_HTTP_DONE && strcmp(g_app.last_file, "web/home.html") == 0 &&
                                    body_is(&g_s, "home"));
    site.index = "/../x";
    CHECK("file: unsafe index -> 404", serve(&site, GET("/")) == OK_HTTP_DONE && g_app.last_file_calls == 0 &&
                                           starts(&g_s, "HTTP/1.1 404 "));
    site.index = NULL;
    static const ok_http_type types[] = { { ".webp", "image/webp" } };
    site.types = types;
    site.n_types = 1;
    CHECK("file: site types", serve(&site, GET("/notes.webp")) == OK_HTTP_DONE && strcmp(g_app.last_type, "image/webp") == 0);
    site.types = NULL;
    site.n_types = 0;
    CHECK("file: without site types, octet-stream", serve(&site, GET("/notes.webp")) == OK_HTTP_DONE &&
                                                        strcmp(g_app.last_type, "application/octet-stream") == 0);
    site.root = NULL;
    CHECK("file: no root -> 404", serve(&site, GET("/")) == OK_HTTP_DONE && g_app.last_file_calls == 0 && starts(&g_s, "HTTP/1.1 404 "));
    site.root = "";
    CHECK("file: empty root -> 404", serve(&site, GET("/")) == OK_HTTP_DONE && g_app.last_file_calls == 0);
    site.root = "web";
    site.file = NULL;
    CHECK("file: no callback -> 404", serve(&site, GET("/")) == OK_HTTP_DONE && starts(&g_s, "HTTP/1.1 404 "));
    site.file = file_cb;

    /* --- an empty site --- */
    ok_http_site empty;
    memset(&empty, 0, sizeof empty);
    CHECK("site: empty site answers 404 to GET", serve(&empty, "GET / HTTP/1.1\r\n\r\n") == OK_HTTP_DONE &&
                                                     starts(&g_s, "HTTP/1.1 404 "));
    CHECK("site: NULL arguments", ok_http_dispatch(NULL, &g_out, NULL) == OK_HTTP_FAILED);

    /* --- route_match helper --- */
    CHECK("route_match: first match", ok_http_route_match(routes, COUNT(routes), S("/api/arrange")) == &routes[2] &&
                                          ok_http_route_match(routes, COUNT(routes), S("/api/zzz")) == &routes[14] &&
                                          ok_http_route_match(routes, COUNT(routes), S("/x")) == NULL &&
                                          ok_http_route_match(NULL, 3, S("/x")) == NULL);

    /* --- serve: incremental, need-more, sink failure --- */
    ok_http_parser p;
    ok_http_parser_init(&p);
    const char *t = GET("/api/version");
    size_t n = strlen(t);
    int rc = OK_HTTP_NEED_MORE, needed = 0;
    sink_init(&g_s, &g_out);
    memcpy(g_keep, t, n);
    for (size_t i = 1; i <= n && rc == OK_HTTP_NEED_MORE; i++) {
        rc = ok_http_serve(&site, &p, &g_out, g_keep, i, &g_head);
        if (rc == OK_HTTP_NEED_MORE) needed++;
    }
    CHECK("serve: byte by byte", rc == OK_HTTP_DONE && needed == (int)n - 1 && g_head == n && starts(&g_s, "HTTP/1.1 200 OK\r\n"));
    sink_init(&g_s, &g_out);
    g_s.fail_after = 0;
    memcpy(g_keep, t, n);
    CHECK("serve: sink failure -> FAILED", ok_http_serve(&site, NULL, &g_out, g_keep, n, NULL) == OK_HTTP_FAILED && g_out.error);
    sink_init(&g_s, &g_out);
    g_s.fail_after = 0;
    memcpy(g_keep, "GET / HTTP/3.0\r\n\r\n", 18);
    CHECK("serve: sink failure on a parse error -> FAILED", ok_http_serve(&site, NULL, &g_out, g_keep, 18, NULL) == OK_HTTP_FAILED);
    CHECK("serve: empty buffer needs more", ok_http_serve(&site, NULL, &g_out, g_keep, 0, NULL) == OK_HTTP_NEED_MORE);
}

/* ---------------------------------------------------------------- fuzz */

static unsigned long g_seed = 20261220;
static unsigned rnd(void)
{
    g_seed = g_seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(g_seed >> 33);
}

static void test_fuzz(void)
{
    static const char *const seeds[] = {
        "GET /a/b.js?x=1 HTTP/1.1\r\nHost: localhost:8686\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
        "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " WS_GOOD_KEY "\r\n\r\n",
        "HEAD / HTTP/1.0\r\nA: b\r\n\r\n",
        "GET /api/takes/1/automation.mid HTTP/1.1\r\nHost: localhost:8686\r\nContent-Length: 0\r\n\r\nxyz",
    };
    static const char alphabet[] = "\r\n :/?.-aZ09\t\x01\x7f\x80\0GETHTP";
    static char buf[OK_HTTP_MAX_HEAD + 512];
    ok_http_route routes[] = {
        { "/ws", 0, h_generic, &g_h[8] },
        { "/api/takes/", OK_HTTP_PREFIX, h_generic, &g_h[2] },
        { "/api/", OK_HTTP_PREFIX, NULL, NULL },
    };
    ok_http_site site = make_site(routes, COUNT(routes));
    int consistent = 1, sane = 1, answered = 1;
    for (int iter = 0; iter < 30000; iter++) {
        const char *s = seeds[rnd() % COUNT(seeds)];
        size_t n = strlen(s);
        memcpy(buf, s, n);
        int muts = 1 + (int)(rnd() % 4);
        for (int m = 0; m < muts; m++) {
            size_t at = n ? rnd() % n : 0;
            switch (rnd() % 4) {
            case 0: buf[at] = alphabet[rnd() % (sizeof alphabet - 1)]; break;
            case 1: if (n > 1) { memmove(buf + at, buf + at + 1, n - at - 1); n--; } break;
            case 2: if (n + 1 < sizeof buf) { memmove(buf + at + 1, buf + at, n - at); buf[at] = alphabet[rnd() % (sizeof alphabet - 1)]; n++; } break;
            case 3: if (rnd() % 50 == 0 && n + 8200 < sizeof buf) { memset(buf + n, 'x', 8200); n += 8200; } break;
            }
        }
        ok_http_request a, b;
        int ra = ok_http_parse(buf, n, &a);
        ok_http_parser p;
        ok_http_parser_init(&p);
        int rb = 0;
        size_t got = 0;
        while (rb == 0 && got < n) {
            got += 1 + rnd() % 64;
            if (got > n) got = n;
            rb = ok_http_parser_feed(&p, buf, got, &b);
        }
        if (ra != rb) consistent = 0;
        if (ra > 0) {
            if (ra > OK_HTTP_MAX_HEAD || a.n_headers > OK_HTTP_MAX_HEADERS || a.path.len == 0 || a.path.s[0] != '/' ||
                a.path.s < buf || a.path.s + a.path.len > buf + ra || a.method.len == 0 ||
                memcmp(a.method.s, b.method.s, a.method.len) != 0 || a.n_headers != b.n_headers)
                sane = 0;
            for (unsigned h = 0; h < a.n_headers; h++) {
                ok_http_str v = a.headers[h].value;
                if (v.s < buf || v.s + v.len > buf + ra) sane = 0;
                for (size_t k = 0; k < v.len; k++)
                    if (v.s[k] == '\r' || v.s[k] == '\n' || v.s[k] == '\0') sane = 0;
            }
        } else if (ra != 0 && ra != -400 && ra != -431 && ra != -505) {
            sane = 0;
        }
        sink_init(&g_s, &g_out);
        int rs = ok_http_serve(&site, NULL, &g_out, buf, n, NULL);
        if (rs == OK_HTTP_NEED_MORE ? (ra != 0 || g_s.len) : (rs == OK_HTTP_FAILED || !g_s.len ||
                                                              memcmp(g_s.data, "HTTP/1.1 ", 9) != 0))
            answered = 0;
    }
    CHECK("fuzz: incremental equals stateless", consistent);
    CHECK("fuzz: parsed fields stay inside the head, no CR/LF/NUL in values", sane);
    CHECK("fuzz: serve always answers a complete head", answered);
}

int main(void)
{
#ifndef OK_HTTP_VENDOR_TEST
    CHECK("version: OK_HTTP_VERSION equals OK_VERSION", strcmp(OK_HTTP_VERSION, OK_VERSION) == 0 &&
                                                           strcmp(ok_version(), OK_HTTP_VERSION) == 0);
#endif
    test_good_requests();
    test_incomplete_and_incremental();
    test_malformed();
    test_size_limits();
    test_check_get();
    test_paths_and_types();
    test_heads();
    test_respond();
    test_ws();
    test_dispatch();
    test_fuzz();
    printf("%s %d checks, %d failed (%s)\n", g_fail ? "not ok" : "ok", g_run, g_fail,
#ifdef OK_HTTP_VENDOR_TEST
           "vendored pair"
#else
           "libokcore.a"
#endif
    );
    return g_fail ? 1 : 0;
}
