/* OkCore 0.2 tests: worker threads, fallback handler, large ok_res_bytes
 * bodies with a bounded reply budget, overload, cancellation and stop races.
 * Servers run in-process on a thread (127.0.0.1, ephemeral ports), so ASan
 * sees every leak and TSan every race. White-box parts include the private
 * src/ok_internal.h. Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: struct ok_response, ok_budget */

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
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

static int g_run, g_fail;
static pthread_mutex_t g_check_mu = PTHREAD_MUTEX_INITIALIZER;

#define CHECK(name, cond)                                                     \
    do {                                                                      \
        int ok_ = (cond);                                                     \
        pthread_mutex_lock(&g_check_mu);                                      \
        g_run++;                                                              \
        if (!ok_) g_fail++;                                                   \
        printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));         \
        if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
        fflush(stdout);                                                       \
        pthread_mutex_unlock(&g_check_mu);                                    \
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

/* Deterministic binary pattern with NUL, CR and LF bytes. */
static unsigned char *g_pat;
#define PAT_LEN (OK_MAX_BYTES + 1)

static void make_pattern(void)
{
    g_pat = malloc(PAT_LEN);
    for (size_t i = 0; g_pat && i < PAT_LEN; i++) g_pat[i] = (unsigned char)(i * 131u + i / 251u + 7u);
}

/* ------------------------------------------------------------ white-box */

static void test_res_bytes(void)
{
    static ok_response res; /* large: keep off the stack */
    ok_budget b;
    char small[100];
    memset(&res, 0, sizeof res);
    memset(&b, 0, sizeof b);
    pthread_mutex_init(&b.mu, NULL);
    b.cap = 3 * (size_t)OK_MAX_BODY + 10;
    res.budget = &b;
    memset(small, 'x', sizeof small);

    CHECK("bytes: small stays inline", ok_res_bytes(&res, 200, "a/b", small, 100) == 0 && !res.heap &&
                                           res.len == 100 && b.used == 0);
    CHECK("bytes: OK_MAX_BODY stays inline",
          ok_res_bytes(&res, 200, "a/b", g_pat, OK_MAX_BODY) == 0 && !res.heap && b.used == 0 &&
              memcmp(res.body, g_pat, OK_MAX_BODY) == 0);
    CHECK("bytes: OK_MAX_BODY+1 goes to heap, budgeted",
          ok_res_bytes(&res, 201, "x/y", g_pat, OK_MAX_BODY + 1) == 0 && res.heap &&
              res.len == OK_MAX_BODY + 1 && b.used == OK_MAX_BODY + 1 && res.status == 201 &&
              memcmp(res.heap, g_pat, OK_MAX_BODY + 1) == 0);
    /* Over budget: fails with ENOBUFS, previous response untouched. */
    errno = 0;
    CHECK("bytes: over budget -> ENOBUFS, previous kept",
          ok_res_bytes(&res, 200, "a/b", g_pat, 3 * OK_MAX_BODY) == -1 && errno == ENOBUFS &&
              res.overload && res.status == 201 && res.len == OK_MAX_BODY + 1 &&
              b.used == OK_MAX_BODY + 1 && strcmp(res.mime, "x/y") == 0);
    errno = 0;
    CHECK("bytes: > OK_MAX_BYTES -> ENOSPC", ok_res_bytes(&res, 200, "a/b", g_pat, OK_MAX_BYTES + 1) == -1 &&
                                                 errno == ENOSPC && b.used == OK_MAX_BODY + 1);
    errno = 0;
    CHECK("bytes: bad mime -> EINVAL, kept",
          ok_res_bytes(&res, 200, "a\r\nb", g_pat, 20000) == -1 && errno == EINVAL && res.status == 201 &&
              b.used == OK_MAX_BODY + 1);
    /* Data that aliases the current heap body is copied before it is freed. */
    CHECK("bytes: source aliasing own heap body",
          ok_res_bytes(&res, 200, "a/b", res.heap + 1, OK_MAX_BODY) == 0 && !res.heap && b.used == 0 &&
              memcmp(res.body, g_pat + 1, OK_MAX_BODY) == 0);
    CHECK("bytes: large again", ok_res_bytes(&res, 200, "a/b", g_pat, 20000) == 0 && b.used == 20000);
    CHECK("bytes: large->large overwrite accounts once",
          ok_res_bytes(&res, 200, "a/b", res.heap + 5, 19000) == 0 && b.used == 19000 &&
              memcmp(res.heap, g_pat + 5, 19000) == 0);
    {
        ok_json_field f[] = { OK_JSON_STR("k", "v") };
        CHECK("json overwrite frees heap", ok_res_json(&res, 200, f, 1) == 0 && !res.heap && b.used == 0 &&
                                               res.len == 9 && strcmp(res.mime, "application/json") == 0);
    }
    CHECK("bytes: 2 MiB with no budget (NULL = unlimited)",
          (res.budget = NULL, ok_res_bytes(&res, 200, "a/b", g_pat, OK_MAX_BYTES) == 0) && res.heap &&
              memcmp(res.heap, g_pat, OK_MAX_BYTES) == 0);
    ok__res_reset(&res);
    CHECK("reset frees and clears", !res.heap && res.len == 0 && res.status == 0 && !res.overload);
    res.budget = &b;
    CHECK("error overwrite of heap", ok_res_bytes(&res, 200, "a/b", g_pat, 30000) == 0 &&
                                         ok_res_error(&res, 500, "x") == 0 && b.used == 0 && !res.heap);
    pthread_mutex_destroy(&b.mu);
}

/* ------------------------------------------------------------ server */

typedef struct ctx {
    ok_app *app;
    pthread_mutex_t mu;
    int started, finished;
} ctx;

static int count_param(const ok_request *req, const char *key, long dflt)
{
    char v[16];
    if (ok_req_param(req, key, v, sizeof v, NULL) != OK_PARAM_OK || !v[0]) return (int)dflt;
    return atoi(v);
}

static int h_fast(const ok_request *req, ok_response *res, void *user)
{
    ok_json_field f[] = { OK_JSON_BOOLEAN("ok", 1), OK_JSON_STR("method", ok_req_method(req)) };
    (void)user;
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

/* Blocks like a CLI/thumbnail job, but with its own finite deadline. */
static int h_slow(const ok_request *req, ok_response *res, void *user)
{
    ctx *cx = user;
    int ms = count_param(req, "ms", 500);
    ok_json_field f[] = { OK_JSON_NUM("slept", ms) };
    if (ms < 0 || ms > 5000) ms = 5000;
    pthread_mutex_lock(&cx->mu);
    cx->started++;
    pthread_mutex_unlock(&cx->mu);
    msleep(ms);
    pthread_mutex_lock(&cx->mu);
    cx->finished++;
    pthread_mutex_unlock(&cx->mu);
    return ok_res_json(res, 200, f, 1);
}

/* n bytes of the pattern; fail=1 returns -1 after setting it; over=1
 * replaces it with small JSON; ms delays before setting the body; hold
 * delays after it, so the (budgeted) body is held by the running handler. */
static int h_blob(const ok_request *req, ok_response *res, void *user)
{
    int n = count_param(req, "n", 0), ms = count_param(req, "ms", 0), rc;
    int hold = count_param(req, "hold", 0);
    (void)user;
    if (ms > 0) msleep(ms > 5000 ? 5000 : ms);
    rc = ok_res_bytes(res, 200, "application/octet-stream", g_pat, n < 0 ? 0 : (size_t)n);
    if (hold > 0) msleep(hold > 5000 ? 5000 : hold);
    if (count_param(req, "fail", 0)) return -1;
    if (count_param(req, "over", 0)) return ok_res_error(res, 200, "replaced");
    return rc;
}

/* ms delays first; ok_app_stop is the last thing before returning, so the
 * worker is back at the queue right after the stop request. */
static int h_stop(const ok_request *req, ok_response *res, void *user)
{
    ctx *cx = user;
    int ms = count_param(req, "ms", 0), rc;
    if (ms > 0) msleep(ms > 5000 ? 5000 : ms);
    rc = ok_res_error(res, 200, "stopping");
    ok_app_stop(cx->app);
    return rc;
}

/* App-validated dynamic paths: /thumb/<[a-z0-9.]+>. */
static int h_fallback(const ok_request *req, ok_response *res, void *user)
{
    const char *p = ok_req_path(req), *name;
    char out[300];
    (void)user;
    if (strncmp(p, "/thumb/", 7) != 0 || !p[7]) return ok_res_error(res, 404, "no such thumb");
    for (name = p + 7; *name; name++)
        if (!((*name >= 'a' && *name <= 'z') || (*name >= '0' && *name <= '9') || *name == '.'))
            return ok_res_error(res, 400, "bad thumb");
    snprintf(out, sizeof out, "thumb:%s?%s", p + 7, ok_req_query(req));
    return ok_res_bytes(res, 200, "text/plain", out, strlen(out));
}

static const ok_route routes[] = {
    { "/api/fast", h_fast }, { "/api/slow", h_slow }, { "/api/blob", h_blob }, { "/api/stop", h_stop },
};
static const ok_asset assets[] = {
    { "/index.html", "text/html; charset=utf-8", (const unsigned char *)"<h1>hi</h1>", 11 },
    { "/thumb/asset.png", "image/png", (const unsigned char *)"PNG", 3 },
};

typedef struct server {
    ok_app *app;
    pthread_t th;
    int running, rc;
    unsigned port;
    long long ended; /* when ok_app_run returned */
    ctx cx;
} server;

static void *run_main(void *arg)
{
    server *s = arg;
    s->rc = ok_app_run(s->app);
    s->ended = now_ms();
    return NULL;
}

static int srv_open(server *s, unsigned workers, ok_handler fallback, unsigned max_clients,
                    unsigned timeout_ms)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    pthread_mutex_init(&s->cx.mu, NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.routes = routes;
    cfg.route_count = OK_COUNTOF(routes);
    cfg.assets = assets;
    cfg.asset_count = OK_COUNTOF(assets);
    cfg.user = &s->cx;
    cfg.workers = workers;
    cfg.fallback = fallback;
    cfg.max_clients = max_clients;
    cfg.timeout_ms = timeout_ms;
    s->app = s->cx.app = ok_app_open(&cfg);
    if (!s->app) return -1;
    s->port = ok_app_port(s->app);
    return 0;
}

static int srv_start_t(server *s, unsigned workers, ok_handler fallback, unsigned max_clients,
                       unsigned timeout_ms)
{
    if (srv_open(s, workers, fallback, max_clients, timeout_ms) != 0) return -1;
    if (pthread_create(&s->th, NULL, run_main, s) != 0) {
        ok_app_free(s->app);
        s->app = NULL;
        return -1;
    }
    s->running = 1;
    return 0;
}

static int srv_start(server *s, unsigned workers, ok_handler fallback, unsigned max_clients)
{
    return srv_start_t(s, workers, fallback, max_clients, 5000);
}

static int srv_stop(server *s)
{
    int rc = -1;
    if (s->running) {
        ok_app_stop(s->app);
        pthread_join(s->th, NULL);
        s->running = 0;
        rc = s->rc;
    }
    ok_app_free(s->app);
    s->app = NULL;
    pthread_mutex_destroy(&s->cx.mu);
    return rc;
}

static int ctx_get(server *s, int *started, int *finished)
{
    pthread_mutex_lock(&s->cx.mu);
    if (started) *started = s->cx.started;
    if (finished) *finished = s->cx.finished;
    pthread_mutex_unlock(&s->cx.mu);
    return 0;
}

/* ------------------------------------------------------------ client */

static int dial(unsigned port, int rcvbuf)
{
    struct sockaddr_in sa;
    struct timeval tv = { 10, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (rcvbuf) setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) { close(fd); return -1; }
    return fd;
}

static int send_req(int fd, unsigned port, const char *method, const char *target)
{
    char req[1024];
    int n = snprintf(req, sizeof req, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n", method, target, port);
    const char *p = req;
    while (n > 0) {
        ssize_t w = send(fd, p, (size_t)n, MSG_NOSIGNAL);
        if (w <= 0) return -1;
        p += w, n -= (int)w;
    }
    return 0;
}

typedef struct hresp {
    int status;
    long clen;       /* Content-Length or -1 */
    char *buf;       /* whole reply, NUL-terminated */
    size_t len;
    const char *body;
    size_t body_len;
} hresp;

static void hresp_free(hresp *r)
{
    free(r->buf);
    memset(r, 0, sizeof *r);
}

/* Read to EOF (the server closes every connection) and parse. */
static int read_resp(int fd, hresp *r)
{
    size_t cap = 4096;
    char *e;
    memset(r, 0, sizeof *r);
    r->clen = -1;
    r->buf = malloc(cap);
    for (;;) {
        ssize_t n;
        if (!r->buf) return -1;
        if (r->len + 1 >= cap) {
            char *nb = realloc(r->buf, cap * 2);
            if (!nb) return -1;
            r->buf = nb, cap *= 2;
        }
        n = recv(fd, r->buf + r->len, cap - 1 - r->len, 0);
        if (n <= 0) break;
        r->len += (size_t)n;
    }
    r->buf[r->len] = '\0';
    if (sscanf(r->buf, "HTTP/1.1 %d", &r->status) != 1) r->status = 0;
    if ((e = strstr(r->buf, "\r\n\r\n")) != NULL) {
        const char *cl = strstr(r->buf, "\r\nContent-Length: ");
        r->body = e + 4;
        r->body_len = r->len - (size_t)(r->body - r->buf);
        if (cl && cl < e) r->clen = atol(cl + 18);
    }
    return 0;
}

static int fetch(unsigned port, const char *method, const char *target, hresp *r)
{
    int fd = dial(port, 0), rc = -1;
    memset(r, 0, sizeof *r);
    if (fd < 0) return -1;
    if (send_req(fd, port, method, target) == 0) rc = read_resp(fd, r);
    close(fd);
    return rc;
}

/* Block (SO_RCVTIMEO) until a whole response head is readable, without
 * consuming it. Returns its status, 0 on EOF/timeout before a head. A
 * deterministic sync point: the server has produced this reply. */
static int wait_head(int fd)
{
    char buf[512];
    ssize_t n, last = -1;
    long long until = now_ms() + 10000;
    while (now_ms() < until) {
        int st;
        n = recv(fd, buf, sizeof buf - 1, MSG_PEEK);
        if (n <= 0) return 0;
        buf[n] = '\0';
        if (strstr(buf, "\r\n\r\n") || n == (ssize_t)sizeof buf - 1)
            return sscanf(buf, "HTTP/1.1 %d", &st) == 1 ? st : 0;
        if (n == last) msleep(2); /* no new bytes yet: PEEK would not block */
        last = n;
    }
    return 0;
}

static int body_is(const hresp *r, const char *s)
{
    return r->body && r->body_len == strlen(s) && memcmp(r->body, s, r->body_len) == 0;
}

static int blob_ok(const hresp *r, size_t n)
{
    return r->status == 200 && r->clen == (long)n && r->body && r->body_len == n &&
           memcmp(r->body, g_pat, n) == 0;
}

/* ------------------------------------------------------------ HTTP tests */

static void test_config(void)
{
    ok_config cfg;
    ok_app *a;
    memset(&cfg, 0, sizeof cfg);
    cfg.workers = OK_MAX_WORKERS + 1;
    errno = 0;
    CHECK("workers > OK_MAX_WORKERS -> EINVAL", ok_app_open(&cfg) == NULL && errno == EINVAL);
    cfg.workers = OK_MAX_WORKERS;
    cfg.fallback = h_fallback;
    a = ok_app_open(&cfg);
    CHECK("workers = 16 with fallback opens", a != NULL);
    if (a) {
        ok_app_stop(a);
        CHECK("16 workers: stop before run returns 0 (threads joined)", ok_app_run(a) == 0);
        errno = 0;
        CHECK("16 workers: second run EINVAL", ok_app_run(a) == -1 && errno == EINVAL);
        ok_app_free(a);
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.workers = 2;
    a = ok_app_open(&cfg);
    CHECK("workers app freed without ever running", a != NULL);
    ok_app_free(a);
}

/* Behaviour shared by inline (workers = 0) and threaded modes. */
static void test_common(unsigned workers)
{
    server s;
    hresp r;
    char name[96], t[128];
    static const size_t sizes[] = { 0, 1, OK_MAX_BODY, OK_MAX_BODY + 1, 65536, 1048576 + 3, OK_MAX_BYTES };
    int all;

#define NAME(x) (snprintf(name, sizeof name, "w=%u: %s", workers, (x)), name)
    CHECK(NAME("server starts"), srv_start(&s, workers, h_fallback, 0) == 0);
    if (!s.running) return;

    all = 1;
    for (size_t i = 0; i < OK_COUNTOF(sizes); i++) {
        snprintf(t, sizeof t, "/api/blob?n=%zu", sizes[i]);
        all &= fetch(s.port, "GET", t, &r) == 0 && blob_ok(&r, sizes[i]) &&
               strstr(r.buf, "\r\nContent-Type: application/octet-stream\r\n") != NULL;
        hresp_free(&r);
    }
    CHECK(NAME("GET blob 0..2 MiB: exact bytes and Content-Length"), all);
    snprintf(t, sizeof t, "/api/blob?n=%d", OK_MAX_BYTES + 1);
    CHECK(NAME("blob over OK_MAX_BYTES -> 500"), fetch(s.port, "GET", t, &r) == 0 && r.status == 500 &&
                                                     body_is(&r, "{\"error\":\"internal error\"}"));
    hresp_free(&r);

    /* Each of these would leak budget if a heap body were not released:
     * 20 x 2 MiB > OK_MAX_REPLY_MEMORY, so a leak turns into 503. */
    all = 1;
    for (int i = 0; i < 20; i++) {
        snprintf(t, sizeof t, "/api/blob?n=%d", OK_MAX_BYTES);
        all &= fetch(s.port, "HEAD", t, &r) == 0 && r.status == 200 && r.clen == OK_MAX_BYTES && r.body_len == 0;
        hresp_free(&r);
    }
    CHECK(NAME("HEAD 2 MiB x20: Content-Length, no body, no budget leak"), all);
    all = 1;
    for (int i = 0; i < 20; i++) {
        snprintf(t, sizeof t, "/api/blob?n=%d&fail=1", OK_MAX_BYTES);
        all &= fetch(s.port, "GET", t, &r) == 0 && r.status == 500;
        hresp_free(&r);
        snprintf(t, sizeof t, "/api/blob?n=%d&over=1", OK_MAX_BYTES);
        all &= fetch(s.port, "GET", t, &r) == 0 && r.status == 200 && body_is(&r, "{\"error\":\"replaced\"}");
        hresp_free(&r);
    }
    CHECK(NAME("failed handler / overwritten 2 MiB x20: no budget leak"), all);
    snprintf(t, sizeof t, "/api/blob?n=%d", OK_MAX_BYTES);
    CHECK(NAME("2 MiB still served after churn"), fetch(s.port, "GET", t, &r) == 0 && blob_ok(&r, OK_MAX_BYTES));
    hresp_free(&r);

    /* Fallback: routes and assets win; the app validates everything else. */
    CHECK(NAME("fallback serves validated dynamic path"),
          fetch(s.port, "GET", "/thumb/a1.jpg?w=64", &r) == 0 && r.status == 200 &&
              body_is(&r, "thumb:a1.jpg?w=64"));
    hresp_free(&r);
    CHECK(NAME("fallback HEAD: length, no body"),
          fetch(s.port, "HEAD", "/thumb/a1.jpg", &r) == 0 && r.status == 200 && r.clen == 13 && r.body_len == 0);
    hresp_free(&r);
    CHECK(NAME("asset wins over fallback"), fetch(s.port, "GET", "/thumb/asset.png", &r) == 0 &&
                                                r.status == 200 && body_is(&r, "PNG"));
    hresp_free(&r);
    CHECK(NAME("route wins over fallback"), fetch(s.port, "GET", "/api/fast", &r) == 0 && r.status == 200 &&
                                                body_is(&r, "{\"ok\":true,\"method\":\"GET\"}"));
    hresp_free(&r);
    CHECK(NAME("fallback rejects raw %-escapes itself"),
          fetch(s.port, "GET", "/thumb/%2e%2e", &r) == 0 && r.status == 400);
    hresp_free(&r);
    CHECK(NAME("fallback own 404"), fetch(s.port, "GET", "/other", &r) == 0 && r.status == 404 &&
                                        body_is(&r, "{\"error\":\"no such thumb\"}"));
    hresp_free(&r);
    CHECK(NAME("host checks still apply before fallback"),
          fetch(s.port, "POST", "/thumb/a", &r) == 0 && r.status == 405);
    hresp_free(&r);
    CHECK(NAME("stops cleanly"), srv_stop(&s) == 0);

    CHECK(NAME("no fallback: 404 as before"), srv_start(&s, workers, NULL, 0) == 0 &&
                                                  fetch(s.port, "GET", "/thumb/a1.jpg", &r) == 0 &&
                                                  r.status == 404 && body_is(&r, "{\"error\":\"not found\"}"));
    hresp_free(&r);
    srv_stop(&s);
#undef NAME
}

typedef struct bg { unsigned port; const char *method; char target[128]; hresp r; int rc; long long done; } bg;

static void *bg_fetch(void *arg)
{
    bg *b = arg;
    b->rc = fetch(b->port, b->method, b->target, &b->r);
    b->done = now_ms();
    return NULL;
}

static void test_slow_handler(void)
{
    server s;
    pthread_t th[2];
    bg b[2];
    hresp r;
    long long t0;
    int made = 0;

    CHECK("slow: server with 2 workers", srv_start(&s, 2, h_fallback, 0) == 0);
    if (!s.running) return;
    memset(b, 0, sizeof b);
    for (int i = 0; i < 2; i++) {
        b[i].port = s.port;
        b[i].method = "GET";
        snprintf(b[i].target, sizeof b[i].target, "/api/slow?ms=1200");
    }
    t0 = now_ms();
    while (made < 1 && pthread_create(&th[made], NULL, bg_fetch, &b[made]) == 0) made++;
    msleep(150);
    CHECK("slow: asset served while a handler blocks",
          fetch(s.port, "GET", "/", &r) == 0 && r.status == 200 && body_is(&r, "<h1>hi</h1>") &&
              now_ms() - t0 < 900);
    hresp_free(&r);
    CHECK("slow: other dynamic route served by the free worker",
          fetch(s.port, "GET", "/api/fast", &r) == 0 && r.status == 200 && now_ms() - t0 < 900);
    hresp_free(&r);
    CHECK("slow: 64 KiB blob while blocked", fetch(s.port, "GET", "/api/blob?n=65536", &r) == 0 &&
                                                 blob_ok(&r, 65536) && now_ms() - t0 < 900);
    hresp_free(&r);
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
    CHECK("slow: slow response arrives intact",
          made == 1 && b[0].rc == 0 && b[0].r.status == 200 && body_is(&b[0].r, "{\"slept\":1200}") &&
              b[0].done - t0 >= 1150);
    hresp_free(&b[0].r);

    /* A client that gives up does not leak the result (2 MiB, so a leak
     * would exhaust the budget within the loop). */
    {
        int all = 1;
        for (int i = 0; i < 12; i++) {
            char t[96];
            int fd = dial(s.port, 0);
            snprintf(t, sizeof t, "/api/blob?n=%d&ms=30", OK_MAX_BYTES);
            all &= fd >= 0 && send_req(fd, s.port, "GET", t) == 0;
            if (fd >= 0) close(fd);
        }
        msleep(500);
        CHECK("cancelled clients: results discarded, budget released", all &&
              fetch(s.port, "GET", "/api/blob?n=2097152", &r) == 0 && blob_ok(&r, OK_MAX_BYTES));
        hresp_free(&r);
    }
    CHECK("slow: stops cleanly", srv_stop(&s) == 0);
}

/* Many simultaneous clients across all request kinds, byte-exact. Every
 * reply is classified: exact, dropped (no byte at all: refused or closed
 * by a stop), truncated (an exact prefix cut at the drain deadline) or
 * corrupt (anything else: wrong status, length or bytes). */
typedef struct hammer { unsigned port; int id, iters, bad, done, dropped, truncated, corrupt; } hammer;

enum { R_EXACT, R_DROPPED, R_TRUNCATED, R_CORRUPT };

static int classify(const hresp *r, int fetched, const void *want, size_t want_len)
{
    static const char st[] = "HTTP/1.1 200 ";
    if (!fetched || r->len == 0) return R_DROPPED;
    if (!r->body) /* head incomplete: a prefix of a 200 head is a truncation */
        return memcmp(r->buf, st, r->len < sizeof st - 1 ? r->len : sizeof st - 1) == 0 ? R_TRUNCATED
                                                                                      : R_CORRUPT;
    if (r->status != 200 || r->clen != (long)want_len || r->body_len > want_len ||
        memcmp(r->body, want, r->body_len) != 0)
        return R_CORRUPT;
    return r->body_len < want_len ? R_TRUNCATED : R_EXACT;
}

static void *hammer_main(void *arg)
{
    hammer *h = arg;
    for (int i = 0; i < h->iters; i++) {
        hresp r;
        char t[96], want[64];
        const void *w = want;
        int kind = (h->id + i) % 5, got;
        size_t n = (size_t)(h->id * 7919 + i * 104729) % (OK_MAX_BYTES / 4) + 1;
        switch (kind) {
        case 0: snprintf(t, sizeof t, "/api/blob?n=%zu", n); w = g_pat; break;
        case 1: snprintf(t, sizeof t, "/api/fast"); snprintf(want, sizeof want, "{\"ok\":true,\"method\":\"GET\"}"); break;
        case 2: snprintf(t, sizeof t, "/"); snprintf(want, sizeof want, "<h1>hi</h1>"); break;
        case 3: snprintf(t, sizeof t, "/thumb/t%d.png", i); snprintf(want, sizeof want, "thumb:t%d.png?", i); break;
        default: snprintf(t, sizeof t, "/api/slow?ms=20"); snprintf(want, sizeof want, "{\"slept\":20}"); break;
        }
        if (kind != 0) n = strlen(want);
        got = fetch(h->port, "GET", t, &r) == 0;
        switch (classify(&r, got, w, n)) {
        case R_EXACT: h->done++; break;
        case R_DROPPED: h->dropped++, h->bad++; break;
        case R_TRUNCATED: h->truncated++, h->bad++; break;
        default: h->corrupt++, h->bad++; break;
        }
        hresp_free(&r);
    }
    return NULL;
}

static void test_simultaneous(unsigned workers)
{
    enum { N = 16 };
    server s;
    pthread_t th[N];
    hammer h[N];
    int made = 0, bad = 0, done = 0;
    char name[96];
    CHECK("hammer: server starts", srv_start(&s, workers, h_fallback, 64) == 0);
    if (!s.running) return;
    for (int i = 0; i < N; i++) {
        memset(&h[i], 0, sizeof h[i]);
        h[i].port = s.port, h[i].id = i, h[i].iters = 15;
        if (pthread_create(&th[made], NULL, hammer_main, &h[i]) == 0) made++;
    }
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL), bad += h[i].bad, done += h[i].done;
    snprintf(name, sizeof name, "w=%u: %d clients x 15 mixed requests, all byte-exact", workers, N);
    CHECK(name, made == N && bad == 0 && done == N * 15);
    CHECK("hammer: stops cleanly", srv_stop(&s) == 0);
}

/* Large bodies held at once are bounded by OK_MAX_REPLY_MEMORY; excess gets
 * 503. Deterministic: each handler sets 2 MiB and then holds it (hold=) on
 * its own worker, so all N bodies are wanted at the same time, whatever the
 * socket buffers would absorb. Every reply is read whole (status and body). */
static void test_reply_budget(void)
{
    enum { N = 14, FIT = OK_MAX_REPLY_MEMORY / OK_MAX_BYTES };
    server s;
    int fds[N], n503 = 0, n200 = 0, sent = 0;
    char t[64];
    hresp r;
    CHECK("budget: 14-worker server starts", srv_start(&s, N, NULL, 64) == 0);
    if (!s.running) return;
    snprintf(t, sizeof t, "/api/blob?n=%d&hold=1200", OK_MAX_BYTES);
    for (int i = 0; i < N; i++) {
        fds[i] = dial(s.port, 0);
        if (fds[i] >= 0 && send_req(fds[i], s.port, "GET", t) == 0) sent++;
    }
    msleep(300);
    CHECK("budget: assets still served meanwhile", fetch(s.port, "GET", "/", &r) == 0 && r.status == 200);
    hresp_free(&r);
    for (int i = 0; i < N; i++) {
        if (fds[i] < 0) continue;
        read_resp(fds[i], &r);
        if (r.status == 503 && body_is(&r, "{\"error\":\"busy\"}")) n503++;
        else if (blob_ok(&r, OK_MAX_BYTES)) n200++;
        hresp_free(&r);
        close(fds[i]);
    }
    {
        char name[128];
        snprintf(name, sizeof name, "budget: %d concurrent 2 MiB bodies -> %d x 200 (exact), %d x 503 busy", N,
                 n200, n503);
        CHECK(name, sent == N && n200 == FIT && n503 == N - FIT);
    }
    CHECK("budget: released after the replies", fetch(s.port, "GET", "/api/blob?n=2097152", &r) == 0 &&
                                                    blob_ok(&r, OK_MAX_BYTES));
    hresp_free(&r);
    CHECK("budget: stops cleanly", srv_stop(&s) == 0);
}

/* Readers that never read: whether a 2 MiB reply stalls depends on kernel
 * socket buffers, so only the guaranteed outcome is checked: by the write
 * deadline (timeout_ms, counted from the reply) every such reply is done or
 * cut off and its budget is back, so a full 2 MiB reply fits again. */
static void test_stalled_writes(void)
{
    enum { N = 12 };
    server s;
    int fds[N], heads = 0;
    char t[64];
    hresp r;
    long long t0;
    CHECK("stalled: server with 4 workers, timeout 400 ms", srv_start_t(&s, 4, NULL, 64, 400) == 0);
    if (!s.running) return;
    snprintf(t, sizeof t, "/api/blob?n=%d", OK_MAX_BYTES);
    for (int i = 0; i < N; i++) {
        fds[i] = dial(s.port, 4096);
        if (fds[i] >= 0 && send_req(fds[i], s.port, "GET", t) != 0) { close(fds[i]); fds[i] = -1; }
    }
    for (int i = 0; i < N; i++) heads += fds[i] >= 0 && wait_head(fds[i]) != 0;
    t0 = now_ms();
    CHECK("stalled: every client got a head (200 or 503)", heads == N);
    CHECK("stalled: assets served while they stall", fetch(s.port, "GET", "/", &r) == 0 && r.status == 200);
    hresp_free(&r);
    /* every reply started before t0, so each write deadline is <= t0 + 400 */
    msleep(400 + 250 - (now_ms() - t0 > 400 ? 400 : (long)(now_ms() - t0)));
    CHECK("stalled: budget recovered after the write deadline (2 MiB fits)",
          fetch(s.port, "GET", t, &r) == 0 && blob_ok(&r, OK_MAX_BYTES));
    hresp_free(&r);
    for (int i = 0; i < N; i++)
        if (fds[i] >= 0) close(fds[i]);
    CHECK("stalled: stops cleanly", srv_stop(&s) == 0);
}

/* More jobs than QUEUE_MAX waiting behind one busy worker -> some 503. */
static void test_queue_overload(void)
{
    enum { N = 80 };
    server s;
    int fds[N], n503 = 0, n200 = 0, other = 0;
    hresp r;
    pthread_t th;
    bg b;
    CHECK("queue: 1-worker server starts", srv_start(&s, 1, NULL, 200) == 0);
    if (!s.running) return;
    memset(&b, 0, sizeof b);
    b.port = s.port, b.method = "GET";
    snprintf(b.target, sizeof b.target, "/api/slow?ms=800");
    if (pthread_create(&th, NULL, bg_fetch, &b) != 0) { srv_stop(&s); return; }
    msleep(100);
    for (int i = 0; i < N; i++) {
        fds[i] = dial(s.port, 0);
        if (fds[i] >= 0 && send_req(fds[i], s.port, "GET", "/api/fast") != 0) { close(fds[i]); fds[i] = -1; }
    }
    for (int i = 0; i < N; i++) {
        if (fds[i] < 0) { other++; continue; }
        read_resp(fds[i], &r);
        if (r.status == 503 && body_is(&r, "{\"error\":\"busy\"}")) n503++;
        else if (r.status == 200) n200++;
        else other++;
        hresp_free(&r);
        close(fds[i]);
    }
    pthread_join(th, NULL);
    {
        char name[128];
        snprintf(name, sizeof name, "queue: %d queued behind a busy worker -> %d x 200, %d x 503 busy", N, n200, n503);
        CHECK(name, other == 0 && n200 >= 64 && n503 >= 1 && n200 + n503 == N && b.r.status == 200);
    }
    hresp_free(&b.r);
    CHECK("queue: stops cleanly", srv_stop(&s) == 0);
}

/* ------------------------------------------------------------ stop */

static void test_stop_drain(void)
{
    server s;
    pthread_t th[4];
    bg b[4];
    int made = 0, started, finished;
    long long t0;

    /* 1 worker: a running 300 ms job finishes within the drain and is
     * delivered; jobs still queued behind it are dropped. */
    CHECK("drain: server starts", srv_start(&s, 1, NULL, 0) == 0);
    if (!s.running) return;
    memset(b, 0, sizeof b);
    for (int i = 0; i < 4; i++) {
        b[i].port = s.port, b[i].method = "GET";
        snprintf(b[i].target, sizeof b[i].target, "/api/slow?ms=300");
        if (pthread_create(&th[made], NULL, bg_fetch, &b[i]) == 0) made++;
        msleep(i == 0 ? 80 : 20);
    }
    t0 = now_ms();
    ok_app_stop(s.app);
    pthread_join(s.th, NULL);
    s.running = 0;
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
    ctx_get(&s, &started, &finished);
    CHECK("drain: run returns 0 promptly", s.rc == 0 && s.ended - t0 < 900);
    CHECK("drain: running handler's response delivered", made == 4 && b[0].r.status == 200 &&
                                                             body_is(&b[0].r, "{\"slept\":300}"));
    CHECK("drain: queued jobs dropped, never started", started == 1 && finished == 1 &&
                                                          b[1].r.status == 0 && b[2].r.status == 0 &&
                                                          b[3].r.status == 0);
    for (int i = 0; i < made; i++) hresp_free(&b[i].r);
    srv_stop(&s);

    /* A handler longer than the 1 s drain: the client is closed at the drain
     * deadline, but run still waits for the handler to return. */
    made = 0;
    CHECK("drain: long handler server starts", srv_start(&s, 2, NULL, 0) == 0);
    if (!s.running) return;
    memset(b, 0, sizeof b);
    b[0].port = s.port, b[0].method = "GET";
    snprintf(b[0].target, sizeof b[0].target, "/api/slow?ms=1800");
    if (pthread_create(&th[0], NULL, bg_fetch, &b[0]) == 0) made = 1;
    msleep(100);
    t0 = now_ms();
    ok_app_stop(s.app);
    pthread_join(s.th, NULL);
    s.running = 0;
    ctx_get(&s, &started, &finished);
    CHECK("drain: run waits for the running handler (no forced cancel)",
          s.rc == 0 && started == 1 && finished == 1 && s.ended - t0 >= 1600);
    if (made) pthread_join(th[0], NULL);
    CHECK("drain: its client was closed at the drain deadline without a reply",
          made && b[0].r.status == 0 && b[0].done - t0 >= 900 && b[0].done - t0 < 1600);
    hresp_free(&b[0].r);
    srv_stop(&s);

    /* ok_app_stop from a worker handler: its own response is delivered. */
    CHECK("worker stop: server starts", srv_start(&s, 3, NULL, 0) == 0);
    if (!s.running) return;
    {
        hresp r;
        CHECK("worker stop: own response delivered", fetch(s.port, "GET", "/api/stop", &r) == 0 &&
                                                         r.status == 200 &&
                                                         body_is(&r, "{\"error\":\"stopping\"}"));
        hresp_free(&r);
        pthread_join(s.th, NULL);
        s.running = 0;
        CHECK("worker stop: run returns 0", s.rc == 0);
        srv_stop(&s);
    }
}

/* One worker runs a handler that calls ok_app_stop while a follower job is
 * queued behind it: the worker must not take the follower (its handler never
 * starts, its client is closed without a reply); the stopping handler's own
 * response is delivered. Repeated, since the window is microseconds wide. */
static void test_stop_follower(void)
{
    int all = 1, started_total = 0, rounds = 0;
    for (int round = 0; round < 8; round++) {
        server s;
        pthread_t ta, tb;
        bg a, b;
        int ma = 0, mb = 0, started;
        if (srv_start(&s, 1, NULL, 0) != 0) { all = 0; continue; }
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        a.port = b.port = s.port, a.method = b.method = "GET";
        snprintf(a.target, sizeof a.target, "/api/stop?ms=250");
        snprintf(b.target, sizeof b.target, "/api/slow?ms=50");
        ma = pthread_create(&ta, NULL, bg_fetch, &a) == 0;
        msleep(60); /* the stop handler is running on the only worker */
        mb = pthread_create(&tb, NULL, bg_fetch, &b) == 0; /* queued behind it */
        pthread_join(s.th, NULL); /* the handler's own stop ends the run */
        s.running = 0;
        if (ma) pthread_join(ta, NULL);
        if (mb) pthread_join(tb, NULL);
        ctx_get(&s, &started, NULL);
        started_total += started;
        all &= ma && mb && s.rc == 0 && a.r.status == 200 && body_is(&a.r, "{\"error\":\"stopping\"}") &&
               started == 0 && b.r.len == 0;
        hresp_free(&a.r);
        hresp_free(&b.r);
        srv_stop(&s);
        rounds++;
    }
    CHECK("stop follower: stopping worker takes no queued job; own reply delivered (8 rounds)",
          all && rounds == 8 && started_total == 0);
}

/* Late completion while stopping: a job that finishes inside the drain is
 * delivered whole; one that finishes after it gets no byte at all, its
 * 2 MiB result is freed (ASan), and run still waits for it. */
static void test_stop_late_completion(void)
{
    server s;
    pthread_t th[2];
    bg b[2];
    int made = 0;
    long long t0;
    CHECK("late: server with 2 workers", srv_start(&s, 2, NULL, 0) == 0);
    if (!s.running) return;
    memset(b, 0, sizeof b);
    for (int i = 0; i < 2; i++) {
        b[i].port = s.port, b[i].method = "GET";
        snprintf(b[i].target, sizeof b[i].target, "/api/blob?n=%d&ms=%d", OK_MAX_BYTES, i ? 1300 : 400);
        if (pthread_create(&th[i], NULL, bg_fetch, &b[i]) == 0) made++;
    }
    msleep(100);
    t0 = now_ms();
    ok_app_stop(s.app);
    pthread_join(s.th, NULL);
    s.running = 0;
    for (int i = 0; i < made; i++) pthread_join(th[i], NULL);
    CHECK("late: completion inside the drain delivered whole", made == 2 && blob_ok(&b[0].r, OK_MAX_BYTES));
    CHECK("late: completion after the drain sends nothing; client closed by the deadline",
          made == 2 && b[1].r.len == 0 && b[1].done - t0 < 1250);
    CHECK("late: run returned 0 after the late handler", s.rc == 0 && s.ended - t0 >= 1100);
    hresp_free(&b[0].r);
    hresp_free(&b[1].r);
    srv_stop(&s);
}

typedef struct stopper { ok_app *app; pthread_mutex_t *mu; pthread_cond_t *cv; int *go; int sig; } stopper;

/* Waits for the gate, then requests a stop: ok_app_stop, or SIGTERM to its
 * own thread (the async-signal path) when sig is set. */
static void *stopper_main(void *arg)
{
    stopper *st = arg;
    pthread_mutex_lock(st->mu);
    while (!*st->go) pthread_cond_wait(st->cv, st->mu);
    pthread_mutex_unlock(st->mu);
    if (st->sig) raise(SIGTERM);
    else ok_app_stop(st->app);
    return NULL;
}

/* Stop at random moments while clients hammer the app. Every reply must be
 * exact or dropped (or a truncated exact prefix: the drain deadline); a
 * corrupt one fails. Odd rounds stop from 3 threads released together,
 * one of them through SIGTERM (ok_app_stop_on_signals) every other time;
 * run must return 0 and leave nothing behind. */
static void test_stop_race(void)
{
    int bad = 0, rounds = 0, dropped = 0, truncated = 0, corrupt = 0, exact = 0;
    for (int round = 0; round < 12; round++) {
        enum { N = 6, S = 3 };
        server s;
        pthread_t th[N], sth[S];
        hammer h[N];
        stopper st[S];
        pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
        pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
        int made = 0, smade = 0, go = 0, sig = 0;
        if (srv_start(&s, round % 3 == 0 ? 0 : (unsigned)(1 + round % 4), h_fallback, 32) != 0) { bad++; continue; }
        if (round % 4 == 3) { /* only raise SIGTERM once the handler is in place */
            if (ok_app_stop_on_signals(s.app) == 0) sig = 1;
            else bad++;
        }
        for (int i = 0; i < N; i++) {
            memset(&h[i], 0, sizeof h[i]);
            h[i].port = s.port, h[i].id = i + round, h[i].iters = 40;
            if (pthread_create(&th[made], NULL, hammer_main, &h[i]) == 0) made++;
        }
        if (round % 2) {
            for (int i = 0; i < S; i++) {
                st[i].app = s.app, st[i].mu = &mu, st[i].cv = &cv, st[i].go = &go;
                st[i].sig = sig && i == 0;
                if (pthread_create(&sth[smade], NULL, stopper_main, &st[i]) == 0) smade++;
            }
        }
        msleep(5 + (round * 37) % 60);
        if (round % 2) {
            pthread_mutex_lock(&mu);
            go = 1;
            pthread_cond_broadcast(&cv);
            pthread_mutex_unlock(&mu);
            ok_app_stop(s.app); /* races the released stoppers */
            for (int i = 0; i < smade; i++) pthread_join(sth[i], NULL); /* before free */
            if (smade != S) bad++;
        }
        if (srv_stop(&s) != 0) bad++;
        for (int i = 0; i < made; i++) {
            pthread_join(th[i], NULL);
            exact += h[i].done, dropped += h[i].dropped, truncated += h[i].truncated, corrupt += h[i].corrupt;
        }
        if (made != N) bad++;
        pthread_cond_destroy(&cv);
        pthread_mutex_destroy(&mu);
        rounds++;
    }
    CHECK("stop race: 12 rounds (inline and 1..4 workers, concurrent and signal stops), run returns 0",
          bad == 0 && rounds == 12);
    CHECK("stop race: no corrupt reply (each exact, dropped or a truncated exact prefix)", corrupt == 0);
    printf("# stop race: %d exact, %d dropped, %d truncated, %d corrupt\n", exact, dropped, truncated, corrupt);
}

/* A full 2 MiB body is in flight to a slow reader when stop arrives: the
 * drain is bounded (1 s) and the heap body is freed (ASan) either way. */
static void test_stop_with_large_inflight(void)
{
    server s;
    int fd;
    char t[64];
    long long t0;
    CHECK("inflight: server starts", srv_start(&s, 2, NULL, 0) == 0);
    if (!s.running) return;
    fd = dial(s.port, 4096);
    snprintf(t, sizeof t, "/api/blob?n=%d", OK_MAX_BYTES);
    /* Sync on the reply head instead of sleeping: the 2 MiB reply exists and
     * is being (or has been) written when stop arrives. Whether it is still
     * stalled then depends on kernel buffers; the drain bound holds either way. */
    CHECK("inflight: 2 MiB reply under way before stop",
          fd >= 0 && send_req(fd, s.port, "GET", t) == 0 && wait_head(fd) == 200);
    t0 = now_ms();
    CHECK("inflight: stop with a stalled 2 MiB reply returns within the drain",
          srv_stop(&s) == 0 && now_ms() - t0 < 1600);
    if (fd >= 0) close(fd);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    make_pattern();
    if (!g_pat) return 1;
    test_res_bytes();
    test_config();
    test_common(0);
    test_common(4);
    test_slow_handler();
    test_simultaneous(0);
    test_simultaneous(4);
    test_reply_budget();
    test_stalled_writes();
    test_queue_overload();
    test_stop_drain();
    test_stop_follower();
    test_stop_late_completion();
    test_stop_race();
    test_stop_with_large_inflight();
    free(g_pat);
    printf("1..%d\n# %d passed, %d failed\n", g_run, g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
