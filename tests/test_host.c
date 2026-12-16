/* OkCore host tests: unit tests for JSON/query helpers plus real loopback
 * HTTP against forked servers. Uses <ok/ok.h> and libokcore.a; only the
 * white-box parser tests also use the private src/ok_internal.h.
 * Prints "ok N - name" / "not ok N - name"; exit status 0 iff all pass. */
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: ok__parse_request */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int g_run, g_fail;

#define CHECK(name, cond)                                                     \
    do {                                                                      \
        int ok_ = (cond);                                                     \
        g_run++;                                                              \
        if (!ok_) g_fail++;                                                   \
        printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));         \
        if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
    } while (0)

static void msleep(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------------------------------------------------------------- units */

static void test_version(void)
{
    /* Derive the expected string from the numeric parts so a version bump
     * only touches ok.h; this still catches macro/part/function drift. */
    char want[32];
    snprintf(want, sizeof want, "%d.%d.%d", OK_VERSION_MAJOR, OK_VERSION_MINOR, OK_VERSION_PATCH);
    CHECK("version macro", strcmp(OK_VERSION, want) == 0);
    CHECK("version fn", strcmp(ok_version(), OK_VERSION) == 0);
    CHECK("version parts", OK_VERSION_MAJOR >= 0 && OK_VERSION_MINOR >= 0 && OK_VERSION_PATCH >= 0);
}

static void test_json(void)
{
    char b[256];
    size_t n;
    const char *in = "a\"b\\c\n\t\x01<>&\x7f \xc3\xbc \xe2\x80\xa8";
    const char *want = "a\\\"b\\\\c\\n\\t\\u0001\\u003c\\u003e\\u0026\\u007f \xc3\xbc \\u2028";
    n = ok_json_escape(b, sizeof b, in, strlen(in));
    CHECK("escape specials", n == strlen(want) && strcmp(b, want) == 0);
    CHECK("escape embedded NUL", ok_json_escape(b, sizeof b, "a\0b", 3) == 8 && strcmp(b, "a\\u0000b") == 0);
    n = ok_json_escape(b, 4, "\"\"\"", 3);
    CHECK("escape truncates snprintf-style", n == 6 && strcmp(b, "\\\"\\") == 0);
    CHECK("escape rejects bad UTF-8", ok_json_escape(b, sizeof b, "\xff", 1) == (size_t)-1 && b[0] == 0);
    CHECK("escape rejects overlong", ok_json_escape(b, sizeof b, "\xc0\xaf", 2) == (size_t)-1);
    CHECK("escape rejects surrogate", ok_json_escape(b, sizeof b, "\xed\xa0\x80", 3) == (size_t)-1);
    CHECK("escape rejects truncated seq", ok_json_escape(b, sizeof b, "\xe2\x82", 2) == (size_t)-1);
    CHECK("escape 4-byte ok", ok_json_escape(b, sizeof b, "\xf0\x9f\x98\x80", 4) == 4);

    {
        ok_json_field f[] = { OK_JSON_STR("s", "x\"y"), OK_JSON_NUM("n", -42), OK_JSON_BOOLEAN("t", 1),
                              OK_JSON_BOOLEAN("f", 0), OK_JSON_NIL("z") };
        CHECK("write object", ok_json_write(b, sizeof b, f, OK_COUNTOF(f), &n) == 0 &&
                                  strcmp(b, "{\"s\":\"x\\\"y\",\"n\":-42,\"t\":true,\"f\":false,\"z\":null}") == 0 &&
                                  n == strlen(b));
        CHECK("write empty", ok_json_write(b, sizeof b, NULL, 0, &n) == 0 && strcmp(b, "{}") == 0);
        errno = 0;
        CHECK("write too small -> ENOSPC", ok_json_write(b, 12, f, 1, &n) == -1 && errno == ENOSPC && b[0] == 0);
        CHECK("write exact fit", ok_json_write(b, 13, f, 1, &n) == 0 && n == 12);
    }
    {
        ok_json_field bad1[] = { OK_JSON_STR("s", NULL) };
        ok_json_field bad2[] = { OK_JSON_STR("s", "\xc3") };
        ok_json_field bad3[] = { OK_JSON_STR(NULL, "x") };
        errno = 0;
        CHECK("write NULL string -> EINVAL", ok_json_write(b, sizeof b, bad1, 1, NULL) == -1 && errno == EINVAL);
        CHECK("write bad UTF-8 -> EINVAL", ok_json_write(b, sizeof b, bad2, 1, NULL) == -1 && errno == EINVAL);
        CHECK("write NULL key -> EINVAL", ok_json_write(b, sizeof b, bad3, 1, NULL) == -1);
    }
}

static void test_query(void)
{
    char v[8];
    size_t n = 99;
    CHECK("param plain", ok_query_param("a=1&name=Bob", "name", v, sizeof v, &n) == OK_PARAM_OK &&
                             strcmp(v, "Bob") == 0 && n == 3);
    CHECK("param plus+pct", ok_query_param("name=a+b%20c", "name", v, sizeof v, &n) == OK_PARAM_OK &&
                                strcmp(v, "a b c") == 0);
    CHECK("param utf8", ok_query_param("name=%C3%BC", "name", v, sizeof v, &n) == OK_PARAM_OK &&
                            strcmp(v, "\xc3\xbc") == 0 && n == 2);
    CHECK("param encoded key", ok_query_param("na%6De=x", "name", v, sizeof v, &n) == OK_PARAM_OK);
    CHECK("param empty", ok_query_param("name=", "name", v, sizeof v, &n) == OK_PARAM_OK && n == 0);
    CHECK("param bare key", ok_query_param("x&name", "name", v, sizeof v, &n) == OK_PARAM_OK && n == 0);
    CHECK("param missing", ok_query_param("names=x&nam=y", "name", v, sizeof v, &n) == OK_PARAM_MISSING &&
                               v[0] == 0 && n == 0);
    CHECK("param missing NULL query", ok_query_param(NULL, "name", v, sizeof v, NULL) == OK_PARAM_MISSING);
    CHECK("param fits cap-1", ok_query_param("name=1234567", "name", v, sizeof v, &n) == OK_PARAM_OK && n == 7);
    CHECK("param too long", ok_query_param("name=12345678", "name", v, sizeof v, &n) == OK_PARAM_TOO_LONG && v[0] == 0);
    CHECK("param bad hex", ok_query_param("name=%G1", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param short pct", ok_query_param("name=a%4", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param bad utf8", ok_query_param("name=%FF", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param overlong", ok_query_param("name=%C0%AF", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param NUL", ok_query_param("name=a%00b", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param duplicate", ok_query_param("name=a&name=b", "name", v, sizeof v, &n) == OK_PARAM_INVALID);
    CHECK("param other bad pair ignored", ok_query_param("x=%ZZ&name=ok", "name", v, sizeof v, &n) == OK_PARAM_OK);
    {   /* Keys longer than any internal buffer: compared while decoding. */
        char key[301], q[1400], esc[1000];
        size_t o = 0;
        memset(key, 'k', 300);
        key[300] = '\0';
        for (int i = 0; i < 300; i++) o += (size_t)snprintf(esc + o, sizeof esc - o, "%%%02X", 'k');
        snprintf(q, sizeof q, "a=1&%s=long", key);
        CHECK("param 300-byte key", ok_query_param(q, key, v, sizeof v, &n) == OK_PARAM_OK && strcmp(v, "long") == 0);
        snprintf(q, sizeof q, "%s=esc", esc);
        CHECK("param 300-byte %-escaped key", ok_query_param(q, key, v, sizeof v, &n) == OK_PARAM_OK &&
                                                  strcmp(v, "esc") == 0);
        snprintf(q, sizeof q, "%s=1&%s=2", key, esc);
        CHECK("param long duplicate key", ok_query_param(q, key, v, sizeof v, &n) == OK_PARAM_INVALID && v[0] == 0);
        snprintf(q, sizeof q, "%sk=1&%.299s=2", key, key);
        CHECK("param long key: prefix/extension missing", ok_query_param(q, key, v, sizeof v, &n) == OK_PARAM_MISSING);
        CHECK("param key+space via plus", ok_query_param("a+b=1", "a b", v, sizeof v, &n) == OK_PARAM_OK);
        CHECK("param key with bad escape ignored", ok_query_param("na%G=1", "na%G", v, sizeof v, &n) == OK_PARAM_MISSING);
    }
}

/* White-box: Host/Origin authority rules for a given bound port. */
static int parse(const char *head, unsigned port, int *is_head)
{
    static char buf[1024];
    ok_request req;
    int st;
    size_t len = strlen(head);
    memcpy(buf, head, len + 1);
    memset(&req, 0, sizeof req);
    st = ok__parse_request(buf, len, port, &req);
    if (is_head) *is_head = req.is_head;
    return st;
}

static void test_parser(void)
{
    int h = 0;
    CHECK("port 80: Host without port ok", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", 80, NULL) == 0);
    CHECK("port 80: localhost without port ok", parse("GET / HTTP/1.1\r\nHost: LOCALHOST\r\n\r\n", 80, NULL) == 0);
    CHECK("port 80: explicit :80 ok", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:80\r\n\r\n", 80, NULL) == 0);
    CHECK("port 80: Origin without port ok",
          parse("GET / HTTP/1.1\r\nHost: localhost\r\nOrigin: http://127.0.0.1\r\n\r\n", 80, NULL) == 0);
    CHECK("port 80: empty port 403", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:\r\n\r\n", 80, NULL) == 403);
    CHECK("port 80: :080 403", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:080\r\n\r\n", 80, NULL) == 403);
    CHECK("port 80: suffix host 403", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1.evil\r\n\r\n", 80, NULL) == 403);
    CHECK("port 80: other port 403", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n", 80, NULL) == 403);
    CHECK("port 8080: Host without port 403", parse("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", 8080, NULL) == 403);
    CHECK("port 8080: Origin without port 403",
          parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nOrigin: http://localhost\r\n\r\n", 8080, NULL) == 403);
    CHECK("port 8080: explicit port ok", parse("GET / HTTP/1.1\r\nHost: localhost:8080\r\n\r\n", 8080, NULL) == 0);
    CHECK("bare CR on HEAD: 400, is_head",
          parse("HEAD / HTTP/1.1\r\nHost: 127.0.0.1:80\rX\r\n\r\n", 80, &h) == 400 && h == 1);
    CHECK("bad version on HEAD: is_head", parse("HEAD / HTTP/1.0\r\n\r\n", 80, &h) == 505 && h == 1);
}

/* ------------------------------------------------------------ server fixture */

static const unsigned char bin_data[] = { 0, 1, 2, 255, '\r', '\n', 0 };
static const ok_asset assets[] = {
    { "/index.html", "text/html; charset=utf-8", (const unsigned char *)"<h1>hi</h1>", 11 },
    { "/bin", "application/octet-stream", bin_data, sizeof bin_data },
    { "/empty.txt", "text/plain", NULL, 0 },
};

typedef struct fixture { const char *tag; ok_app *app; } fixture;

static int h_echo(const ok_request *req, ok_response *res, void *user)
{
    char v[33];
    fixture *fx = user;
    int rc = ok_req_param(req, "name", v, sizeof v, NULL);
    ok_json_field f[] = { OK_JSON_STR("name", v), OK_JSON_STR("app", fx->tag),
                          OK_JSON_STR("method", ok_req_method(req)) };
    if (rc == OK_PARAM_TOO_LONG) return ok_res_error(res, 400, "too long");
    if (rc < 0) return ok_res_error(res, 400, "invalid");
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

static int h_big(const ok_request *req, ok_response *res, void *user)
{
    static char big[OK_MAX_BODY];
    ok_json_field f[] = { OK_JSON_STR("x", big) };
    (void)req, (void)user;
    memset(big, 'a', sizeof big - 1);
    return ok_res_json(res, 200, f, 1); /* -1: does not fit -> host sends 500 */
}

static int h_none(const ok_request *req, ok_response *res, void *user)
{
    (void)req, (void)res, (void)user;
    return 0;
}

static int h_fail(const ok_request *req, ok_response *res, void *user)
{
    (void)req, (void)user;
    ok_res_error(res, 200, "ignored");
    return -1;
}

static int h_text(const ok_request *req, ok_response *res, void *user)
{
    char mime[32];
    (void)req, (void)user;
    strcpy(mime, "text/plain"); /* stack string: must be copied by the host */
    if (ok_res_bytes(res, 201, mime, "abc", 3) != 0) return -1;
    strcpy(mime, "garbage\r\nX: y");
    return ok_res_bytes(res, 200, mime, "x", 1) == 0 ? -1 : 0; /* rejected; 201 stands */
}

static int h_stop(const ok_request *req, ok_response *res, void *user)
{
    fixture *fx = user;
    (void)req;
    ok_app_stop(fx->app);
    return ok_res_error(res, 200, "stopping");
}

static const ok_route routes_a[] = {
    { "/api/echo", h_echo }, { "/api/big", h_big }, { "/api/none", h_none },
    { "/api/fail", h_fail }, { "/api/text", h_text }, { "/api/stop", h_stop },
};
static const ok_route routes_b[] = { { "/api/b-only", h_echo } };

typedef struct server { pid_t pid; unsigned port; } server;

/* Fork a child that opens and runs an app, reporting the port over a pipe. */
static server spawn(const ok_route *routes, size_t nroutes, const char *tag, unsigned max_clients,
                    unsigned timeout_ms)
{
    server s = { -1, 0 };
    int p[2];
    if (pipe(p) != 0) return s;
    fflush(stdout);
    s.pid = fork();
    if (s.pid == 0) {
        static fixture fx;
        ok_config cfg;
        unsigned port = 0;
        ssize_t w;
        close(p[0]);
        memset(&cfg, 0, sizeof cfg);
        fx.tag = tag;
        cfg.routes = routes;
        cfg.route_count = nroutes;
        cfg.assets = assets;
        cfg.asset_count = OK_COUNTOF(assets);
        cfg.user = &fx;
        cfg.max_clients = max_clients;
        cfg.timeout_ms = timeout_ms;
        fx.app = ok_app_open(&cfg);
        if (fx.app && ok_app_stop_on_signals(fx.app) == 0) port = ok_app_port(fx.app);
        w = write(p[1], &port, sizeof port);
        close(p[1]);
        if (!port || w != sizeof port) _exit(3);
        _exit(ok_app_run(fx.app) == 0 ? 0 : 4); /* exit without free: tests run() cleanup */
    }
    close(p[1]);
    if (s.pid < 0 || read(p[0], &s.port, sizeof s.port) != sizeof s.port) s.port = 0;
    close(p[0]);
    return s;
}

/* Wait up to ms for exit; returns exit status, -2 on timeout (then kills). */
static int reap(server *s, long ms)
{
    long long until = now_ms() + ms;
    int st;
    if (s->pid <= 0) return -1;
    for (;;) {
        pid_t r = waitpid(s->pid, &st, WNOHANG);
        if (r == s->pid) break;
        if (r < 0 || now_ms() > until) {
            kill(s->pid, SIGKILL);
            waitpid(s->pid, &st, 0);
            s->pid = -1;
            return -2;
        }
        msleep(5);
    }
    s->pid = -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int stop_server(server *s, long ms)
{
    if (s->pid > 0) kill(s->pid, SIGTERM);
    return reap(s, ms);
}

/* ---------------------------------------------------------------- client */

static int dial_addr(const char *ip, unsigned port)
{
    struct sockaddr_in sa;
    struct timeval tv = { 3, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) { close(fd); return -1; }
    return fd;
}

static int dial(unsigned port) { return dial_addr("127.0.0.1", port); }

static int send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, 0);
        if (w <= 0) return -1;
        p += w, n -= (size_t)w;
    }
    return 0;
}

/* Read until EOF (server closes every connection). */
static size_t recv_all(int fd, char *buf, size_t cap)
{
    size_t n = 0;
    ssize_t r;
    while (n + 1 < cap && (r = recv(fd, buf + n, cap - 1 - n, 0)) > 0) n += (size_t)r;
    buf[n] = '\0';
    return n;
}

typedef struct resp { int status; char raw[32768]; size_t len; const char *body; } resp;

static void parse_resp(resp *r)
{
    char *e;
    r->status = 0;
    r->body = NULL;
    if (sscanf(r->raw, "HTTP/1.1 %d", &r->status) != 1) r->status = 0;
    if ((e = strstr(r->raw, "\r\n\r\n")) != NULL) r->body = e + 4;
}

static resp R; /* large: keep off the stack */

static resp *raw(unsigned port, const char *req, size_t len)
{
    int fd = dial(port);
    memset(&R, 0, sizeof R);
    if (fd < 0) return &R;
    if (send_all(fd, req, len) == 0) R.len = recv_all(fd, R.raw, sizeof R.raw);
    close(fd);
    parse_resp(&R);
    return &R;
}

static resp *get(unsigned port, const char *method, const char *target, const char *extra)
{
    char req[1024];
    snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n%s\r\n", method, target, port,
             extra ? extra : "");
    return raw(port, req, strlen(req));
}

/* Expand "{H}" to "127.0.0.1:PORT" and "{P}" to "PORT". */
static size_t tmpl(char *dst, size_t cap, const char *t, unsigned port)
{
    size_t n = 0;
    while (*t && n + 32 < cap) {
        if (strncmp(t, "{H}", 3) == 0) n += (size_t)snprintf(dst + n, cap - n, "127.0.0.1:%u", port), t += 3;
        else if (strncmp(t, "{P}", 3) == 0) n += (size_t)snprintf(dst + n, cap - n, "%u", port), t += 3;
        else dst[n++] = *t++;
    }
    dst[n] = '\0';
    return n;
}

static int has_header(const resp *r, const char *line)
{
    const char *end = r->body ? r->body : r->raw + r->len;
    const char *h = strstr(r->raw, line);
    return h && h < end;
}

static int body_is(const resp *r, const char *s) { return r->body && strcmp(r->body, s) == 0; }

/* ------------------------------------------------------------- HTTP tests */

static void test_http_ok(unsigned port)
{
    resp *r;
    char hdr[64];

    r = get(port, "GET", "/api/echo?name=A%20b+c", NULL);
    CHECK("GET route 200", r->status == 200);
    CHECK("GET route body", body_is(r, "{\"name\":\"A b c\",\"app\":\"A\",\"method\":\"GET\"}"));
    CHECK("json content-type", has_header(r, "\r\nContent-Type: application/json\r\n"));
    CHECK("connection close", has_header(r, "\r\nConnection: close\r\n"));
    CHECK("nosniff + no-store", has_header(r, "X-Content-Type-Options: nosniff") &&
                                    has_header(r, "Cache-Control: no-store"));
    CHECK("no CORS allow header", !strstr(r->raw, "Access-Control-Allow"));

    r = get(port, "HEAD", "/api/echo", NULL);
    snprintf(hdr, sizeof hdr, "Content-Length: %zu\r\n",
             strlen("{\"name\":\"\",\"app\":\"A\",\"method\":\"HEAD\"}"));
    CHECK("HEAD route: length, no body", r->status == 200 && has_header(r, hdr) && body_is(r, ""));

    r = get(port, "GET", "/", NULL);
    CHECK("/ serves /index.html", r->status == 200 && body_is(r, "<h1>hi</h1>") &&
                                      has_header(r, "Content-Type: text/html; charset=utf-8\r\n"));
    r = get(port, "GET", "/index.html?v=1", NULL);
    CHECK("asset ignores query", r->status == 200 && body_is(r, "<h1>hi</h1>"));
    r = get(port, "GET", "/bin", NULL);
    CHECK("binary asset exact bytes", r->status == 200 && has_header(r, "Content-Length: 7\r\n") && r->body &&
                                          (size_t)(r->raw + r->len - r->body) == sizeof bin_data &&
                                          memcmp(r->body, bin_data, sizeof bin_data) == 0);
    r = get(port, "HEAD", "/bin", NULL);
    CHECK("HEAD asset", r->status == 200 && has_header(r, "Content-Length: 7\r\n") && body_is(r, ""));
    r = get(port, "GET", "/empty.txt", NULL);
    CHECK("empty asset", r->status == 200 && has_header(r, "Content-Length: 0\r\n") && body_is(r, ""));

    r = get(port, "GET", "/api/echo", "Host2: x\r\nUser-Agent:  t \r\nX-Empty:\r\nContent-Length: 0\r\n");
    CHECK("extra headers, CL 0 ok", r->status == 200);
    r = get(port, "GET", "/api/echo", "Origin: http://localhost:0\r\n");
    CHECK("wrong-port Origin 403", r->status == 403);
    {
        char o[96];
        snprintf(o, sizeof o, "Origin: http://LocalHost:%u\r\n", port);
        r = get(port, "GET", "/api/echo", o);
        CHECK("same-origin Origin ok", r->status == 200);
    }
    {
        char req[160];
        snprintf(req, sizeof req, "GET /api/echo HTTP/1.1\r\nhost: localhost:%u\r\n\r\n", port);
        r = raw(port, req, strlen(req));
        CHECK("Host localhost:PORT ok", r->status == 200);
    }
    r = get(port, "GET", "/api/text", NULL);
    CHECK("ok_res_bytes copies mime, rejects CRLF", r->status == 201 && body_is(r, "abc") &&
                                                       has_header(r, "Content-Type: text/plain\r\n"));
}

static void test_http_errors(unsigned port)
{
    char req[12000];
    resp *r;

    r = get(port, "GET", "/nope", NULL);
    CHECK("404 json", r->status == 404 && body_is(r, "{\"error\":\"not found\"}"));
    r = get(port, "HEAD", "/nope", NULL);
    CHECK("HEAD 404 no body", r->status == 404 && body_is(r, ""));
    r = get(port, "GET", "/api/echo/", NULL);
    CHECK("exact path match", r->status == 404);
    r = get(port, "GET", "/api/%65cho", NULL);
    CHECK("no path decoding", r->status == 404);
    r = get(port, "GET", "/api/echo?name=%ZZ", NULL);
    CHECK("handler 400 invalid", r->status == 400 && body_is(r, "{\"error\":\"invalid\"}"));
    r = get(port, "POST", "/api/echo", "Content-Length: 0\r\n");
    CHECK("POST 405 + Allow", r->status == 405 && has_header(r, "\r\nAllow: GET, HEAD\r\n"));
    r = get(port, "DELETE", "/", NULL);
    CHECK("DELETE 405", r->status == 405);
    r = get(port, "get", "/", NULL);
    CHECK("methods case-sensitive", r->status == 405);
    r = get(port, "G@T", "/", NULL);
    CHECK("bad method token 400", r->status == 400);

    r = get(port, "GET", "/api/big", NULL);
    CHECK("oversized json -> 500", r->status == 500 && body_is(r, "{\"error\":\"internal error\"}"));
    r = get(port, "GET", "/api/none", NULL);
    CHECK("no response set -> 500", r->status == 500);
    r = get(port, "GET", "/api/fail", NULL);
    CHECK("handler -1 -> 500", r->status == 500);

#define RAW(name, code, s)                                  \
    do {                                                    \
        size_t n_ = tmpl(req, sizeof req, s, port);         \
        CHECK(name, raw(port, req, n_)->status == code);    \
    } while (0)
    RAW("HTTP/1.0 -> 505", 505, "GET / HTTP/1.0\r\nHost: {H}\r\n\r\n");
    RAW("HTTP/2.0 -> 505", 505, "GET / HTTP/2.0\r\nHost: {H}\r\n\r\n");
    RAW("HTTP/1.10 -> 400", 400, "GET / HTTP/1.10\r\nHost: {H}\r\n\r\n");
    RAW("lowercase version 400", 400, "GET / http/1.1\r\nHost: {H}\r\n\r\n");
    RAW("double space 400", 400, "GET  / HTTP/1.1\r\nHost: {H}\r\n\r\n");
    RAW("bare LF 400", 400, "GET / HTTP/1.1\nHost: {H}\n\n");
    RAW("bare CR 400", 400, "GET / HTTP/1.1\r\nHost: {H}\rX: y\r\n\r\n");
    RAW("missing Host 400", 400, "GET / HTTP/1.1\r\nX-Port: {P}\r\n\r\n");
    RAW("duplicate Host 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\nHost: {H}\r\n\r\n");
    RAW("foreign Host 403", 403, "GET / HTTP/1.1\r\nHost: evil.example:{P}\r\n\r\n");
    RAW("Host without port 403", 403, "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    RAW("Host port padded 403", 403, "GET / HTTP/1.1\r\nHost: 127.0.0.1:0{P}\r\n\r\n");
    RAW("Host ::1 403", 403, "GET / HTTP/1.1\r\nHost: [::1]:{P}\r\n\r\n");
    RAW("foreign Origin 403", 403, "GET / HTTP/1.1\r\nHost: {H}\r\nOrigin: http://evil.example\r\n\r\n");
    RAW("null Origin 403", 403, "GET / HTTP/1.1\r\nHost: {H}\r\nOrigin: null\r\n\r\n");
    RAW("https Origin 403", 403, "GET / HTTP/1.1\r\nHost: {H}\r\nOrigin: https://{H}\r\n\r\n");
    RAW("duplicate Origin 400", 400,
        "GET / HTTP/1.1\r\nHost: {H}\r\nOrigin: http://{H}\r\nOrigin: x\r\n\r\n");
    RAW("obs-fold 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\nX: a\r\n  b\r\n\r\n");
    RAW("space before colon 400", 400, "GET / HTTP/1.1\r\nHost : {H}\r\n\r\n");
    RAW("empty header name 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\n: x\r\n\r\n");
    RAW("control char in value 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\nX: a\x01" "b\r\n\r\n");
    RAW("body (Content-Length) 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\nContent-Length: 3\r\n\r\nabc");
    RAW("Transfer-Encoding 400", 400, "GET / HTTP/1.1\r\nHost: {H}\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n");
    RAW("absolute-form 400", 400, "GET http://{H}/ HTTP/1.1\r\nHost: {H}\r\n\r\n");
    RAW("asterisk-form 400", 400, "OPTIONS * HTTP/1.1\r\nHost: {H}\r\n\r\n");
    RAW("fragment 400", 400, "GET /#x HTTP/1.1\r\nHost: {H}\r\n\r\n");
    RAW("non-ASCII target 400", 400, "GET /\xc3\xbc HTTP/1.1\r\nHost: {H}\r\n\r\n");
    RAW("leading CRLF 400", 400, "\r\nGET / HTTP/1.1\r\nHost: {H}\r\n\r\n");
#undef RAW
    /* HEAD error replies never carry a body, however early they are raised. */
#define RAWH(name, code, s)                                                   \
    do {                                                                      \
        size_t n_ = tmpl(req, sizeof req, s, port);                           \
        r = raw(port, req, n_);                                               \
        CHECK(name, r->status == code && body_is(r, "") && has_header(r, "\r\nContent-Length: ")); \
    } while (0)
    RAWH("HEAD bare LF: bodyless 400", 400, "HEAD / HTTP/1.1\nHost: {H}\n\n");
    RAWH("HEAD bare CR: bodyless 400", 400, "HEAD / HTTP/1.1\r\nHost: {H}\rX: y\r\n\r\n");
    RAWH("HEAD foreign Host: bodyless 403", 403, "HEAD / HTTP/1.1\r\nHost: evil.example\r\n\r\n");
    RAWH("HEAD HTTP/1.0: bodyless 505", 505, "HEAD / HTTP/1.0\r\nHost: {H}\r\n\r\n");
#undef RAWH
    {
        size_t n = tmpl(req, sizeof req, "GET / HTTP/1.1\r\nHost: {H}\r\nX: a#b\r\n\r\n", port);
        *strchr(req, '#') = '\0';
        CHECK("NUL byte 400", raw(port, req, n)->status == 400);
    }

    /* Limits. */
    {
        char *t = req + snprintf(req, sizeof req, "GET /");
        memset(t, 'a', OK_MAX_TARGET);
        snprintf(t + OK_MAX_TARGET - 1, 64, " HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
        CHECK("target at limit ok (404)", raw(port, req, strlen(req))->status == 404);
        t[OK_MAX_TARGET - 1] = 'a';
        snprintf(t + OK_MAX_TARGET, 64, " HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
        CHECK("target over limit 414", raw(port, req, strlen(req))->status == 414);
        memset(t, 'a', sizeof req - 16);
        req[sizeof req - 1] = '\0';
        CHECK("endless request line 414", raw(port, req, OK_MAX_REQUEST + 100)->status == 414);
        memcpy(req, "HEAD /", 6);
        r = raw(port, req, OK_MAX_REQUEST + 100);
        CHECK("HEAD endless request line: bodyless 414", r->status == 414 && body_is(r, ""));
        t = req + snprintf(req, sizeof req, "HEAD /");
        memset(t, 'a', OK_MAX_TARGET + 1);
        snprintf(t + OK_MAX_TARGET + 1, 64, " HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
        r = raw(port, req, strlen(req));
        CHECK("HEAD target over limit: bodyless 414", r->status == 414 && body_is(r, ""));
    }
    for (int head = 0; head < 2; head++) {
        size_t n = (size_t)snprintf(req, sizeof req, "%s / HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n",
                                    head ? "HEAD" : "GET", port);
        while (n < OK_MAX_REQUEST + 200) n += (size_t)snprintf(req + n, sizeof req - n, "X-Pad: %0100d\r\n", 0);
        n += (size_t)snprintf(req + n, sizeof req - n, "\r\n");
        r = raw(port, req, n);
        if (!head) CHECK("huge headers 431", r->status == 431);
        else CHECK("HEAD huge headers: bodyless 431", r->status == 431 && body_is(r, ""));
    }
    {
        size_t n = (size_t)snprintf(req, sizeof req, "GET / HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n", port);
        for (int i = 0; i < OK_MAX_HEADERS; i++) n += (size_t)snprintf(req + n, sizeof req - n, "X: %d\r\n", i);
        n += (size_t)snprintf(req + n, sizeof req - n, "\r\n");
        CHECK("too many headers 431", raw(port, req, n)->status == 431);
    }
    /* Pipelined second request is ignored; first response arrives intact. */
    {
        size_t n = tmpl(req, sizeof req,
                        "GET /api/echo?name=one HTTP/1.1\r\nHost: {H}\r\n\r\n"
                        "GET /api/echo?name=two HTTP/1.1\r\nHost: {H}\r\n\r\n", port);
        r = raw(port, req, n);
        CHECK("pipelining: one response only", r->status == 200 && r->body && strstr(r->raw, "one") &&
                                                   !strstr(r->raw, "two") && !strstr(r->body, "HTTP/1.1"));
    }
    /* Byte-by-byte request still works. */
    {
        int fd = dial(port), okay = fd >= 0;
        int n = snprintf(req, sizeof req, "GET /api/echo?name=slow HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port);
        for (int i = 0; okay && i < n; i++) okay = send_all(fd, req + i, 1) == 0;
        memset(&R, 0, sizeof R);
        if (okay) R.len = recv_all(fd, R.raw, sizeof R.raw);
        if (fd >= 0) close(fd);
        parse_resp(&R);
        CHECK("byte-at-a-time request", R.status == 200 && strstr(R.raw, "slow"));
    }
}

static void test_isolation(unsigned port_a)
{
    server b = spawn(routes_b, OK_COUNTOF(routes_b), "B", 0, 0);
    resp *r;
    char req[256];
    CHECK("second app starts", b.port != 0 && b.port != port_a);
    if (!b.port) return;
    r = get(b.port, "GET", "/api/b-only", NULL);
    CHECK("B serves own route with own user ptr", r->status == 200 && strstr(r->raw, "\"app\":\"B\""));
    r = get(b.port, "GET", "/api/echo", NULL);
    CHECK("A's route absent on B", r->status == 404);
    r = get(port_a, "GET", "/api/b-only", NULL);
    CHECK("B's route absent on A", r->status == 404);
    snprintf(req, sizeof req, "GET /api/b-only HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", port_a);
    CHECK("Host for A rejected by B", raw(b.port, req, strlen(req))->status == 403);
    CHECK("B stops on SIGTERM", stop_server(&b, 3000) == 0);
    r = get(port_a, "GET", "/api/echo?name=still", NULL);
    CHECK("A unaffected by B stop", r->status == 200);
}

static void test_loopback_only(unsigned port)
{
#ifdef __linux__ /* all of 127/8 is local on Linux; a 0.0.0.0 bind would answer */
    int fd = dial_addr("127.0.0.2", port);
    CHECK("not reachable via 127.0.0.2", fd < 0);
    if (fd >= 0) close(fd);
#else
    (void)port;
#endif
}

static void test_timeouts_and_limits(void)
{
    server s = spawn(routes_a, OK_COUNTOF(routes_a), "T", 3, 300);
    int fds[3], extra, fd;
    char buf[512];
    long long t0;
    CHECK("small server starts", s.port != 0);
    if (!s.port) return;

    /* Idle client is closed silently after timeout. */
    fd = dial(s.port);
    t0 = now_ms();
    CHECK("idle client closed after timeout", fd >= 0 && recv_all(fd, buf, sizeof buf) == 0 &&
                                                  now_ms() - t0 >= 250 && now_ms() - t0 < 2500);
    if (fd >= 0) close(fd);

    /* Partial request gets 408. */
    fd = dial(s.port);
    if (fd >= 0) send_all(fd, "GET / HTTP/1.1\r\nHo", 18);
    memset(&R, 0, sizeof R);
    if (fd >= 0) R.len = recv_all(fd, R.raw, sizeof R.raw);
    parse_resp(&R);
    CHECK("slow client gets 408", R.status == 408);
    if (fd >= 0) close(fd);
    fd = dial(s.port);
    if (fd >= 0) send_all(fd, "HEAD / HTTP/1.1\r\nHo", 19);
    memset(&R, 0, sizeof R);
    if (fd >= 0) R.len = recv_all(fd, R.raw, sizeof R.raw);
    parse_resp(&R);
    CHECK("slow HEAD client gets bodyless 408", R.status == 408 && body_is(&R, ""));
    if (fd >= 0) close(fd);

    /* Slot limit: 3 idle clients, the 4th gets 503. */
    for (int i = 0; i < 3; i++) fds[i] = dial(s.port);
    msleep(50);
    extra = dial(s.port);
    memset(&R, 0, sizeof R);
    if (extra >= 0) R.len = recv_all(extra, R.raw, sizeof R.raw);
    parse_resp(&R);
    CHECK("over max_clients -> bodyless 503", R.status == 503 && body_is(&R, "") &&
                                                  has_header(&R, "\r\nContent-Length: 0\r\n") &&
                                                  has_header(&R, "\r\nConnection: close\r\n"));
    if (extra >= 0) close(extra);
    for (int i = 0; i < 3; i++)
        if (fds[i] >= 0) close(fds[i]);
    msleep(50);
    CHECK("slots freed after clients leave", get(s.port, "GET", "/api/echo", NULL)->status == 200);

    /* Graceful stop with idle and partial clients connected. */
    fds[0] = dial(s.port);
    fds[1] = dial(s.port);
    if (fds[1] >= 0) send_all(fds[1], "GET / HT", 8);
    msleep(30);
    t0 = now_ms();
    CHECK("SIGTERM with idle clients exits 0", stop_server(&s, 2000) == 0);
    CHECK("shutdown is prompt", now_ms() - t0 < 250); /* well under the 300 ms timeout */
    CHECK("idle client sees EOF", fds[0] >= 0 && recv_all(fds[0], buf, sizeof buf) == 0);
    for (int i = 0; i < 2; i++)
        if (fds[i] >= 0) close(fds[i]);
    CHECK("port released after stop", dial(s.port) < 0);
}

static void test_lifecycle(void)
{
    ok_config cfg;
    ok_app *a, *b;
    server s;
    static const ok_route bad_path[] = { { "api", h_none } };
    static const ok_route bad_q[] = { { "/a?b", h_none } };
    static const ok_route null_h[] = { { "/a", NULL } };
    static const ok_route dup[] = { { "/a", h_none }, { "/a", h_none } };
    static const ok_asset bad_asset[] = { { "/a", "text/plain", NULL, 3 } };
    static const ok_asset bad_mime[] = { { "/a", "text/plain\r\nX: y", (const unsigned char *)"x", 1 } };
    static const ok_asset dup_asset[] = { { "/a", "text/plain", NULL, 0 }, { "/a", "text/plain", NULL, 0 } };

    errno = 0;
    CHECK("open(NULL) EINVAL", ok_app_open(NULL) == NULL && errno == EINVAL);
#define BAD(name, field, cfield, value, count)                          \
    do {                                                                \
        memset(&cfg, 0, sizeof cfg);                                    \
        cfg.field = value;                                              \
        cfg.cfield = count;                                             \
        errno = 0;                                                      \
        CHECK(name, ok_app_open(&cfg) == NULL && errno == EINVAL);      \
    } while (0)
    BAD("route path without slash", routes, route_count, bad_path, 1);
    BAD("route path with query", routes, route_count, bad_q, 1);
    BAD("route NULL handler", routes, route_count, null_h, 1);
    BAD("duplicate route", routes, route_count, dup, 2);
    BAD("routes NULL with count", routes, route_count, NULL, 1);
    BAD("asset NULL data size 3", assets, asset_count, bad_asset, 1);
    BAD("asset mime CRLF", assets, asset_count, bad_mime, 1);
    BAD("duplicate asset", assets, asset_count, dup_asset, 2);
#undef BAD
    memset(&cfg, 0, sizeof cfg);
    cfg.port = 65536;
    CHECK("port > 65535 EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
    cfg.port = 0;
    cfg.timeout_ms = 60001;
    CHECK("timeout > 60000 EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);

    memset(&cfg, 0, sizeof cfg);
    a = ok_app_open(&cfg);
    CHECK("open empty app on ephemeral port", a && ok_app_port(a) > 0);
    if (!a) return;
    cfg.port = ok_app_port(a);
    errno = 0;
    b = ok_app_open(&cfg);
    CHECK("same port twice EADDRINUSE", b == NULL && errno == EADDRINUSE);
    cfg.port = 0;
    b = ok_app_open(&cfg);
    CHECK("two apps coexist", b && ok_app_port(b) != ok_app_port(a));
    CHECK("signals: first app registers", ok_app_stop_on_signals(a) == 0);
    CHECK("signals: re-register same app ok", ok_app_stop_on_signals(a) == 0);
    errno = 0;
    CHECK("signals: second app EBUSY", b && ok_app_stop_on_signals(b) == -1 && errno == EBUSY);
    ok_app_stop(a);
    CHECK("stop before run -> run returns 0", ok_app_run(a) == 0);
    errno = 0;
    CHECK("run after stop -> EINVAL", ok_app_run(a) == -1 && errno == EINVAL);
    ok_app_free(a);
    CHECK("signals: free releases registration", b && ok_app_stop_on_signals(b) == 0);
    ok_app_free(b);
    ok_app_free(NULL);
    ok_app_stop(NULL);
    CHECK("NULL-safe port", ok_app_port(NULL) == 0);

    /* Stop from inside a handler. */
    s = spawn(routes_a, OK_COUNTOF(routes_a), "S", 0, 0);
    CHECK("stop-route server starts", s.port != 0);
    if (s.port) {
        resp *r = get(s.port, "GET", "/api/stop", NULL);
        CHECK("in-flight response delivered on stop", r->status == 200 && body_is(r, "{\"error\":\"stopping\"}"));
        CHECK("ok_app_stop from handler exits run", reap(&s, 2000) == 0);
    }
    /* SIGINT also stops. */
    s = spawn(routes_a, OK_COUNTOF(routes_a), "I", 0, 0);
    if (s.pid > 0) kill(s.pid, SIGINT);
    CHECK("SIGINT exits 0", s.port != 0 && reap(&s, 2000) == 0);
}

/* ------------------------------------------------- stop (in-process) */

static ok_app *open_local(fixture *fx, const char *tag)
{
    ok_config cfg;
    memset(&cfg, 0, sizeof cfg);
    fx->tag = tag;
    cfg.routes = routes_a;
    cfg.route_count = OK_COUNTOF(routes_a);
    cfg.user = fx;
    cfg.timeout_ms = 2000;
    return fx->app = ok_app_open(&cfg);
}

/* Connect and send a full request; the server need not be running yet
 * (the connection waits in the listen backlog). */
static int queue_get(unsigned port, const char *target)
{
    char req[256];
    int fd = dial(port);
    snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", target, port);
    if (fd >= 0 && send_all(fd, req, strlen(req)) != 0) { close(fd); fd = -1; }
    return fd;
}

typedef struct worker {
    ok_app *app;
    unsigned port;
    int status, stops;
} worker;

static void *stop_only(void *arg)
{
    worker *w = arg;
    for (int i = 0; i < w->stops; i++) ok_app_stop(w->app);
    return NULL;
}

/* Get one response from the running app, then stop it from 4 threads at once. */
static void *stop_worker(void *arg)
{
    worker *w = arg;
    pthread_t th[3];
    int made = 0, fd = queue_get(w->port, "/api/echo?name=w");
    memset(&R, 0, sizeof R); /* only this thread touches R until joined */
    if (fd >= 0) { R.len = recv_all(fd, R.raw, sizeof R.raw); close(fd); }
    parse_resp(&R);
    w->status = R.status;
    while (made < 3 && pthread_create(&th[made], NULL, stop_only, w) == 0) made++;
    stop_only(w);
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
    return NULL;
}

static void test_stop(void)
{
    fixture fx;
    ok_app *app;
    int fd, fd2;
    long long t0;
    char buf[512];

    /* Stop before run wins over a request already waiting to be accepted. */
    app = open_local(&fx, "P");
    CHECK("stop: app opens", app != NULL);
    if (!app) return;
    fd = queue_get(ok_app_port(app), "/api/echo");
    ok_app_stop(app);
    t0 = now_ms();
    CHECK("stop before run, client queued: run returns 0", ok_app_run(app) == 0 && now_ms() - t0 < 500);
    CHECK("queued client is not served", fd >= 0 && recv_all(fd, buf, sizeof buf) == 0);
    if (fd >= 0) close(fd);
    ok_app_free(app);

    /* More stops than the pipe holds: EAGAIN is a pending wake, never a block. */
    app = open_local(&fx, "F");
    if (app) {
        for (int i = 0; i < 200000; i++) ok_app_stop(app);
        CHECK("stop x200000 before run: no block, run returns 0", ok_app_run(app) == 0);
        ok_app_free(app);
    }

    /* A handler's stop is honoured before the next ready request of the same
     * poll batch is read; the stopping handler's own response is delivered. */
    app = open_local(&fx, "H");
    if (app) {
        fd = queue_get(ok_app_port(app), "/api/stop");
        fd2 = queue_get(ok_app_port(app), "/api/echo?name=late");
        CHECK("handler stop: run returns 0", ok_app_run(app) == 0);
        memset(&R, 0, sizeof R);
        if (fd >= 0) R.len = recv_all(fd, R.raw, sizeof R.raw);
        parse_resp(&R);
        CHECK("handler stop: own response delivered", R.status == 200 && body_is(&R, "{\"error\":\"stopping\"}"));
        CHECK("handler stop: later request in same batch not served",
              fd2 >= 0 && recv_all(fd2, buf, sizeof buf) == 0);
        if (fd >= 0) close(fd);
        if (fd2 >= 0) close(fd2);
        ok_app_free(app);
    }

    /* Another thread stops a running app (run under TSan to check races). */
    app = open_local(&fx, "W");
    if (app) {
        pthread_t th;
        worker w = { app, ok_app_port(app), 0, 1000 };
        int made = pthread_create(&th, NULL, stop_worker, &w) == 0;
        t0 = now_ms();
        CHECK("thread stop: run returns 0", made && ok_app_run(app) == 0 && now_ms() - t0 < 2000);
        if (made) pthread_join(th, NULL);
        CHECK("thread stop: request served, then 4 threads stop it", w.status == 200);
        ok_app_free(app);
    }
}

int main(void)
{
    server a;
    signal(SIGPIPE, SIG_IGN);
    test_version();
    test_json();
    test_query();
    test_parser();
    test_lifecycle();
    test_stop();

    a = spawn(routes_a, OK_COUNTOF(routes_a), "A", 0, 2000);
    CHECK("server A starts", a.port != 0);
    if (a.port) {
        test_http_ok(a.port);
        test_http_errors(a.port);
        test_isolation(a.port);
        test_loopback_only(a.port);
        CHECK("server A alive after abuse", get(a.port, "GET", "/api/echo", NULL)->status == 200);
        CHECK("server A stops on SIGTERM", stop_server(&a, 3000) == 0);
    } else {
        reap(&a, 100);
    }
    test_timeouts_and_limits();

    printf("1..%d\n# %d passed, %d failed\n", g_run, g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
