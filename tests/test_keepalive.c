/* Opt-in service-listener HTTP/1.1 keep-alive (ok_app_set_service_keepalive,
 * OK_HAS_SERVICE_KEEPALIVE): API/default guards, white-box parser/head checks,
 * GET/HEAD/206/PROPFIND/POST/PUT reuse, framing & disqualification checks
 * (SSE, ok_res_stream, errors, Expect, Upgrade, chunked, Connection: close,
 * pipelining/read-ahead, peer half-close), reparse/reauthorization & state
 * reset, split requests & fresh header deadlines, resource limits (idle
 * expiry, idle cap, max requests, idle eviction, fd/heap-budget leaks),
 * shutdown (inline + workers), and SIGPIPE=SIG_DFL safety.
 * Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK, mkdtemp, SO_NOSIGPIPE, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: ok__parse_request_ex, ok__head_ex */

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#if !defined(OK_HAS_SERVICE_KEEPALIVE) || OK_HAS_SERVICE_KEEPALIVE != 1
#error "OK_HAS_SERVICE_KEEPALIVE must be defined to 1"
#endif

#ifdef MSG_NOSIGNAL
#define TEST_SEND_FLAGS MSG_NOSIGNAL
#else
#define TEST_SEND_FLAGS 0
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

#define LOOP "127.0.0.1"
#define SMALL_SIZE 4096
#define LARGE_SIZE (200 * 1024 + 13)
#define HEAP_SIZE (64 * 1024)

static unsigned char g_small[SMALL_SIZE];
static unsigned char *g_large;
static unsigned char *g_heap_buf;
static char g_dir[64], g_small_file[128], g_large_file[128];

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void msleep(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static int count_fds(void)
{
#if defined(__APPLE__)
    DIR *d = opendir("/dev/fd");
#else
    DIR *d = opendir("/proc/self/fd");
#endif
    struct dirent *e;
    int n = 0;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL)
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n - 1;
}

static int fds_settle(int want, long ms)
{
    long long end = now_ms() + ms;
    int n;
    while ((n = count_fds()) != want && now_ms() < end) msleep(10);
    return n;
}

/* ------------------------------------------------------------ socket / HTTP */

static int lo_connect(unsigned port)
{
    struct sockaddr_in sa;
    struct timeval tv = { 5, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const void *p, size_t n)
{
    const char *s = p;
    while (n) {
        ssize_t w = send(fd, s, n, TEST_SEND_FLAGS);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

static int send_str(int fd, const char *s) { return send_all(fd, s, strlen(s)); }

typedef struct hres {
    int status;
    int interim_100;
    char head[16384];
    char *body;
    size_t body_len;
    int has_cl;
    unsigned long long cl;
} hres;

static void hres_free(hres *r)
{
    free(r->body);
    r->body = NULL;
    r->body_len = 0;
}

static int has_hdr(const hres *r, const char *s) { return strstr(r->head, s) != NULL; }
static int has_close(const hres *r) { return strstr(r->head, "\r\nConnection: close\r\n") != NULL; }

/* Read exactly one HTTP/1.1 response on a potentially persistent socket,
 * without over-reading into a subsequent response (reads header 1 byte at a
 * time, then reads exact Content-Length bytes when applicable). */
static int read_one_resp(int fd, int is_head, hres *r)
{
    size_t hlen = 0;
    memset(r, 0, sizeof *r);
again:
    hlen = 0;
    for (;;) {
        char ch;
        ssize_t n;
        if (hlen + 1 >= sizeof r->head) return -1;
        do n = recv(fd, &ch, 1, 0);
        while (n < 0 && errno == EINTR);
        if (n <= 0) return -1;
        r->head[hlen++] = ch;
        if (hlen >= 4 && memcmp(r->head + hlen - 4, "\r\n\r\n", 4) == 0) break;
    }
    r->head[hlen] = '\0';
    if (sscanf(r->head, "HTTP/1.1 %d", &r->status) != 1) return -1;
    if (r->status == 100) {
        r->interim_100 = 1;
        goto again;
    }
    {
        const char *p = strstr(r->head, "\r\nContent-Length: ");
        if (p) {
            r->has_cl = 1;
            r->cl = strtoull(p + 18, NULL, 10);
        }
    }
    if (is_head || r->status == 204 || r->status == 304) return 0;
    if (r->has_cl) {
        if (r->cl == 0) return 0;
        r->body = malloc((size_t)r->cl + 1);
        if (!r->body) return -1;
        while (r->body_len < (size_t)r->cl) {
            ssize_t n = recv(fd, r->body + r->body_len, (size_t)r->cl - r->body_len, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return -1;
            r->body_len += (size_t)n;
        }
        r->body[r->body_len] = '\0';
        return 0;
    }
    /* No Content-Length (e.g. SSE): read until EOF. */
    {
        size_t cap = 4096;
        r->body = malloc(cap);
        if (!r->body) return -1;
        for (;;) {
            ssize_t n;
            if (r->body_len + 1 >= cap) {
                char *nb = realloc(r->body, cap * 2);
                if (!nb) return -1;
                r->body = nb;
                cap *= 2;
            }
            n = recv(fd, r->body + r->body_len, cap - 1 - r->body_len, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            r->body_len += (size_t)n;
        }
        r->body[r->body_len] = '\0';
    }
    return 0;
}

/* Verify that the peer closes fd cleanly (0 bytes / EOF, no extra data)
 * within timeout_ms. */
static int wait_eof(int fd, int timeout_ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    int rc;
    long long end = now_ms() + timeout_ms;
    for (;;) {
        long long rem = end - now_ms();
        if (rem < 0) return 0;
        rc = poll(&p, 1, (int)rem);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return 0;
        char b;
        ssize_t n = recv(fd, &b, 1, 0);
        if (n == 0) return 1;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == ECONNRESET || errno == EPIPE)) return 1;
        return 0; /* unexpected data or timeout */
    }
}

static int send_req(int fd, unsigned port, const char *method, const char *target, const char *extra,
                    const void *body, size_t blen)
{
    char head[4096];
    int n = snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: " LOOP ":%u\r\n%s\r\n", method, target,
                     port, extra ? extra : "");
    if (n <= 0 || (size_t)n >= sizeof head) return -1;
    if (send_all(fd, head, (size_t)n) != 0) return -1;
    if (blen && send_all(fd, body, blen) != 0) return -1;
    return 0;
}

/* ------------------------------------------------------------ handler */

typedef struct ka_ctx {
    ok_app *app;
    unsigned port;
    atomic_int calls;
    atomic_int stop_on_req;
    atomic_int slow_ms;
    atomic_int set_ka_during_run_rc;
    atomic_int set_ka_during_run_errno;
} ka_ctx;

static int ka_handler(const ok_request *req, ok_response *res, void *user)
{
    ka_ctx *ctx = user;
    const char *m = ok_req_method(req);
    const char *path = ok_req_path(req);
    const char *peer = ok_req_peer_ipv4(req);
    char host[256], auth[64], want[64];
    int hr = ok_req_header(req, "Host", host, sizeof host);
    int call_no = atomic_fetch_add(&ctx->calls, 1) + 1;

    snprintf(want, sizeof want, LOOP ":%u", ctx->port);
    if (hr != OK_PARAM_OK || strcmp(host, want) != 0)
        return ok_res_error(res, 421, "bad host");

    if (strcmp(path, "/check-busy") == 0) {
        errno = 0;
        int r = ok_app_set_service_keepalive(ctx->app, 1);
        atomic_store(&ctx->set_ka_during_run_errno, errno);
        atomic_store(&ctx->set_ka_during_run_rc, r);
        return ok_res_empty(res, 200);
    }

    if (strcmp(path, "/auth") == 0) {
        if (ok_req_header(req, "X-Auth", auth, sizeof auth) != OK_PARAM_OK || strcmp(auth, "secret") != 0)
            return ok_res_error(res, 403, "unauthorized");
        return ok_res_bytes(res, 200, "text/plain", peer, strlen(peer)) ||
               ok_res_cache(res, "auth-v1", 1) || ok_res_header(res, "X-Tag", "tagged");
    }

    if (strcmp(path, "/peer") == 0) {
        return ok_res_bytes(res, 200, "text/plain", peer, strlen(peer));
    }

    if (strcmp(path, "/small") == 0) {
        int fd = open(g_small_file, O_RDONLY), rc;
        if (fd < 0) return -1;
        rc = ok_res_file(res, req, fd, "application/octet-stream");
        close(fd);
        return rc;
    }

    if (strcmp(path, "/large") == 0) {
        int fd = open(g_large_file, O_RDONLY), rc;
        if (fd < 0) return -1;
        rc = ok_res_file(res, req, fd, "application/octet-stream");
        close(fd);
        return rc;
    }

    if (strcmp(path, "/heap") == 0) {
        return ok_res_bytes(res, 200, "application/octet-stream", g_heap_buf, HEAP_SIZE);
    }

    if (strcmp(path, "/bytes206") == 0) {
        return ok_res_bytes(res, 206, "application/octet-stream", g_small + 100, 64) ||
               ok_res_header(res, "Content-Range", "bytes 100-163/4096") ||
               ok_res_header(res, "Accept-Ranges", "bytes");
    }

    if (strcmp(path, "/304") == 0) {
        return ok_res_not_modified(res, "rev-42");
    }

    if (strcmp(path, "/204") == 0) {
        return ok_res_empty(res, 204);
    }

    if (strcmp(path, "/err404") == 0) {
        return ok_res_error(res, 404, "missing");
    }

    if (strcmp(path, "/fail500") == 0) {
        return -1;
    }

    if (strcmp(path, "/sse") == 0) {
        int p[2];
        if (pipe(p) != 0) return -1;
        if (ok_res_sse(res, p[0]) != 0) {
            close(p[0]);
            close(p[1]);
            return -1;
        }
        close(p[0]);
        ssize_t w = write(p[1], "data: hi\n\n", 10);
        (void)w;
        close(p[1]);
        return 0;
    }

    if (strcmp(path, "/stream") == 0 || strcmp(path, "/stream0") == 0) {
        int p[2];
        unsigned long long slen = strcmp(path, "/stream0") == 0 ? 0 : 8;
        if (pipe(p) != 0) return -1;
        if (ok_res_stream(res, 200, p[0], slen, "application/octet-stream") != 0) {
            close(p[0]);
            close(p[1]);
            return -1;
        }
        close(p[0]);
        if (slen && strcmp(m, "HEAD") != 0) {
            ssize_t w = write(p[1], "STREAMED", 8);
            (void)w;
        }
        close(p[1]);
        return 0;
    }

    if (strcmp(path, "/slow") == 0) {
        int ms = atomic_load(&ctx->slow_ms);
        if (ms > 0) msleep(ms);
        return ok_res_bytes(res, 200, "text/plain", "slow-ok", 7);
    }

    if (strcmp(path, "/stop") == 0) {
        ok_app_stop(ctx->app);
        return ok_res_bytes(res, 200, "text/plain", "stopping", 8);
    }

    if (strcmp(m, "PROPFIND") == 0) {
        char buf[256];
        int fd = ok_req_body_fd(req);
        size_t sz = ok_req_body_size(req);
        char xml[512];
        int n;
        if (fd >= 0 && sz > 0 && sz < sizeof buf) {
            ssize_t r = read(fd, buf, sz);
            if (r != (ssize_t)sz) return -1;
            buf[sz] = '\0';
        } else {
            buf[0] = '\0';
        }
        n = snprintf(xml, sizeof xml, "<D:ms c=\"%d\" n=\"%zu\">%s</D:ms>", call_no, sz, buf);
        return ok_res_bytes(res, 207, "application/xml; charset=utf-8", xml, (size_t)n) ||
               ok_res_header(res, "DAV", "1, 2");
    }

    if (strcmp(m, "PUT") == 0 || strcmp(m, "POST") == 0) {
        int fd = ok_req_body_fd(req);
        size_t sz = ok_req_body_size(req);
        unsigned long long sum = 0;
        unsigned char b[4096];
        size_t got = 0;
        ssize_t r;
        while (fd >= 0 && (r = read(fd, b, sizeof b)) > 0) {
            for (ssize_t i = 0; i < r; i++) sum += b[i];
            got += (size_t)r;
        }
        if (got != sz) return -1;
        ok_json_field f[] = {
            OK_JSON_STR("m", m),
            OK_JSON_NUM("n", (long long)sz),
            OK_JSON_NUM("sum", (long long)sum),
            OK_JSON_NUM("call", call_no),
            OK_JSON_STR("peer", peer),
        };
        return ok_res_json(res, strcmp(m, "PUT") == 0 ? 201 : 200, f, OK_COUNTOF(f));
    }

    if (strcmp(m, "DELETE") == 0 || strcmp(m, "OPTIONS") == 0 || strcmp(m, "MOVE") == 0) {
        return ok_res_empty(res, 200);
    }

    return ok_res_bytes(res, 200, "text/plain", "ok", 2);
}

typedef struct server {
    ok_app *app;
    pthread_t th;
    int rc;
    unsigned port;
    ka_ctx ctx;
} server;

static void *run_main(void *arg)
{
    server *s = arg;
    s->rc = ok_app_run(s->app);
    return NULL;
}

static int srv_start(server *s, unsigned workers, unsigned max_clients, unsigned timeout_ms, int enable_ka)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    memset(&cfg, 0, sizeof cfg);
    cfg.write_handler = ka_handler;
    cfg.user = &s->ctx;
    cfg.workers = workers;
    cfg.max_clients = max_clients;
    cfg.timeout_ms = timeout_ms;
    cfg.max_upload = 256 * 1024;
    cfg.service_listener = OK_SERVICE_FILES;
    cfg.bind_ipv4 = LOOP;
    if (!(s->app = ok_app_open(&cfg))) return -1;
    s->ctx.app = s->app;
    s->port = s->ctx.port = ok_app_port(s->app);
    if (enable_ka && ok_app_set_service_keepalive(s->app, 1) != 0) {
        ok_app_free(s->app);
        return -1;
    }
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

/* ------------------------------------------------------------ white-box */

static int parse_req(const char *text, int flags, ok_request *req)
{
    static char buf[8192];
    size_t n = strlen(text);
    memcpy(buf, text, n + 1);
    memset(req, 0, sizeof *req);
    return ok__parse_request_ex(buf, n, 8443, flags, req);
}

#define SVC (OK_PARSE_WRITES | OK_PARSE_SERVICE)
#define HOSTH "Host: 127.0.0.1:8443\r\n"

static void test_unit(void)
{
    ok_request q;
    static char head[OK_HEAD_MAX];

    /* Parser keepalive_req checks. */
    CHECK("unit: non-service GET never keepalive_req",
          parse_req("GET / HTTP/1.1\r\n" HOSTH "\r\n", 0, &q) == 0 && !q.keepalive_req &&
              parse_req("GET / HTTP/1.1\r\n" HOSTH "\r\n", OK_PARSE_WRITES, &q) == 0 && !q.keepalive_req);
    CHECK("unit: service GET/HEAD/PROPFIND/POST/PUT eligible",
          parse_req("GET /a HTTP/1.1\r\n" HOSTH "\r\n", SVC, &q) == 0 && q.keepalive_req &&
              parse_req("HEAD /a HTTP/1.1\r\n" HOSTH "Connection: Keep-Alive\r\n\r\n", SVC, &q) == 0 &&
                  q.keepalive_req &&
              parse_req("PROPFIND /a HTTP/1.1\r\n" HOSTH "Content-Length: 10\r\n\r\n", SVC, &q) == 0 &&
                  q.keepalive_req &&
              parse_req("POST /a HTTP/1.1\r\n" HOSTH "Content-Length: 0\r\n\r\n", SVC, &q) == 0 &&
                  q.keepalive_req &&
              parse_req("PUT /a HTTP/1.1\r\n" HOSTH "Connection: keep-alive, Keep-Alive\r\nContent-Length: 4\r\n\r\n",
                        SVC, &q) == 0 &&
                  q.keepalive_req);
    {
        static const char *bad_conn[] = {
            "Connection: close\r\n",
            "Connection: CLOSE\r\n",
            "Connection: keep-alive, close\r\n",
            "Connection: upgrade\r\n",
            "Connection: keep-alive, upgrade\r\n",
            "Connection: \r\n",
            "Connection: keep-alive,\r\n",
            "Connection: keep-alive, x-hop\r\n",
            "Connection: keep-alive\r\nConnection: close\r\n",
            "Upgrade: websocket\r\n",
            "Expect: 100-continue\r\n",
            "Proxy-Connection: keep-alive\r\n",
            "Trailer: X-Sum\r\n",
            "TE: trailers\r\n",
            "Content-Length: 0\r\nContent-Length: 0\r\n",
        };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad_conn); i++) {
            char t[512];
            snprintf(t, sizeof t, "GET / HTTP/1.1\r\n" HOSTH "%s\r\n", bad_conn[i]);
            if (parse_req(t, SVC, &q) != 0 || q.keepalive_req) {
                all = 0;
                printf("# bad_conn[%zu] allowed keepalive_req\n", i);
            }
        }
        CHECK("unit: close/upgrade/expect/proxy/trailer/te/dup-CL forbid keepalive", all);
    }
    CHECK("unit: chunked and Expect:100-continue on PUT forbid keepalive",
          parse_req("PUT /a HTTP/1.1\r\n" HOSTH "Transfer-Encoding: chunked\r\n\r\n", SVC, &q) == 0 &&
                  !q.keepalive_req &&
              parse_req("PUT /a HTTP/1.1\r\n" HOSTH "Expect: 100-continue\r\nContent-Length: 4\r\n\r\n", SVC, &q) ==
                      0 &&
                  !q.keepalive_req);
    {
        static const char *other_m[] = { "DELETE", "OPTIONS", "MOVE", "COPY", "MKCOL", "LOCK", "UNLOCK", "PATCH",
                                         "PROPPATCH" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(other_m); i++) {
            char t[256];
            snprintf(t, sizeof t, "%s /a HTTP/1.1\r\n" HOSTH "\r\n", other_m[i]);
            if (parse_req(t, SVC, &q) != 0 || q.keepalive_req) all = 0;
        }
        CHECK("unit: non-allowlisted methods forbid keepalive", all);
    }

    /* Head serialization: omit Connection: close ONLY with OK_HEAD_KEEPALIVE. */
    CHECK("unit: ok__head_ex default emits Connection: close",
          ok__head_ex(head, sizeof head, 200, "text/plain", 2, NULL, 0) > 0 &&
              strstr(head, "\r\nConnection: close\r\n") != NULL);
    CHECK("unit: ok__head_ex with OK_HEAD_KEEPALIVE omits Connection: close, keeps security headers",
          ok__head_ex(head, sizeof head, 200, "text/plain", 2, NULL, OK_HEAD_KEEPALIVE) > 0 &&
              strstr(head, "Connection:") == NULL &&
              strstr(head, "\r\nX-Content-Type-Options: nosniff\r\n") != NULL &&
              strstr(head, "\r\nReferrer-Policy: no-referrer\r\n") != NULL &&
              strstr(head, "\r\nCross-Origin-Resource-Policy: same-origin\r\n") != NULL);
}

/* ------------------------------------------------------------ API & defaults */

static void test_api_and_defaults(void)
{
    ok_config cfg;
    ok_app *def_app, *svc_app;
    server s;
    hres r;

    errno = 0;
    CHECK("api: NULL app -> EINVAL", ok_app_set_service_keepalive(NULL, 1) == -1 && errno == EINVAL);

    memset(&cfg, 0, sizeof cfg);
    cfg.write_handler = ka_handler;
    def_app = ok_app_open(&cfg);
    CHECK("api: non-service listener rejects enable=1 and enable=0 (EINVAL)",
          def_app != NULL &&
              (errno = 0, ok_app_set_service_keepalive(def_app, 1) == -1 && errno == EINVAL) &&
              (errno = 0, ok_app_set_service_keepalive(def_app, 0) == -1 && errno == EINVAL));
    if (def_app) ok_app_free(def_app);

    memset(&cfg, 0, sizeof cfg);
    cfg.write_handler = ka_handler;
    cfg.service_listener = OK_SERVICE_FILES;
    svc_app = ok_app_open(&cfg);
    CHECK("api: service listener rejects invalid enable values (EINVAL)",
          svc_app != NULL &&
              (errno = 0, ok_app_set_service_keepalive(svc_app, 2) == -1 && errno == EINVAL) &&
              (errno = 0, ok_app_set_service_keepalive(svc_app, -1) == -1 && errno == EINVAL));
    CHECK("api: service listener toggle 1 -> 0 -> 1 before run succeeds",
          svc_app != NULL && ok_app_set_service_keepalive(svc_app, 1) == 0 &&
              ok_app_set_service_keepalive(svc_app, 0) == 0 && ok_app_set_service_keepalive(svc_app, 1) == 0);
    if (svc_app) ok_app_free(svc_app);

    /* Default service listener (without opt-in) STILL emits Connection: close and closes. */
    if (srv_start(&s, 0, 16, 2000, 0) != 0) {
        CHECK("defaults: server start", 0);
        return;
    }
    {
        int fd = lo_connect(s.port);
        CHECK("defaults: service listener without opt-in sends Connection: close + EOF",
              fd >= 0 && send_req(fd, s.port, "GET", "/small", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
                  r.body_len == SMALL_SIZE && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Also verify EBUSY during ok_app_run. */
        fd = lo_connect(s.port);
        CHECK("api: set_service_keepalive during ok_app_run -> EBUSY",
              fd >= 0 && send_req(fd, s.port, "GET", "/check-busy", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 &&
                  atomic_load(&s.ctx.set_ka_during_run_rc) == -1 &&
                  atomic_load(&s.ctx.set_ka_during_run_errno) == EBUSY);
        hres_free(&r);
        if (fd >= 0) close(fd);
    }
    ok_app_stop(s.app);
    pthread_join(s.th, NULL);
    errno = 0;
    CHECK("api: set_service_keepalive after ok_app_run returned -> EBUSY",
          ok_app_set_service_keepalive(s.app, 1) == -1 && errno == EBUSY);
    ok_app_free(s.app);
}

/* ------------------------------------------------------------ live core */

static void test_live_mode(unsigned workers)
{
    server s;
    hres r;
    char name[200];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s: %s", mode, what), name)

    if (srv_start(&s, workers, 32, 2000, 1) != 0) {
        CHECK(T("server start"), 0);
        return;
    }
    int fd0 = count_fds();

    /* 1. Multi-request reuse on ONE TCP socket: small file, 206 range, HEAD,
     *    ranged HEAD, bytes206, 304, 204, large file, PROPFIND, PUT, POST. */
    {
        int fd = lo_connect(s.port);
        int ok = fd >= 0;

        /* Small file GET (4 KiB) */
        ok = ok && send_req(fd, s.port, "GET", "/small", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
             r.body_len == SMALL_SIZE && memcmp(r.body, g_small, SMALL_SIZE) == 0;
        hres_free(&r);

        /* Ranged GET 206 */
        ok = ok && send_req(fd, s.port, "GET", "/small", "Range: bytes=100-599\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 206 && !has_close(&r) &&
             has_hdr(&r, "Content-Range: bytes 100-599/4096\r\n") &&
             r.body_len == 500 && memcmp(r.body, g_small + 100, 500) == 0;
        hres_free(&r);

        /* HEAD small file */
        ok = ok && send_req(fd, s.port, "HEAD", "/small", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 1, &r) == 0 && r.status == 200 && !has_close(&r) &&
             r.has_cl && r.cl == SMALL_SIZE && r.body_len == 0;
        hres_free(&r);

        /* Ranged HEAD 206 */
        ok = ok && send_req(fd, s.port, "HEAD", "/small", "Range: bytes=0-63\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 1, &r) == 0 && r.status == 206 && !has_close(&r) &&
             r.has_cl && r.cl == 64 && r.body_len == 0;
        hres_free(&r);

        /* Non-file bytes 206 */
        ok = ok && send_req(fd, s.port, "GET", "/bytes206", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 206 && !has_close(&r) &&
             r.body_len == 64 && memcmp(r.body, g_small + 100, 64) == 0;
        hres_free(&r);

        /* 304 Not Modified */
        ok = ok && send_req(fd, s.port, "GET", "/304", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 304 && !has_close(&r) &&
             !r.has_cl && has_hdr(&r, "ETag: \"rev-42\"\r\n");
        hres_free(&r);

        /* 204 No Content */
        ok = ok && send_req(fd, s.port, "GET", "/204", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 204 && !has_close(&r) && !r.has_cl;
        hres_free(&r);

        /* Large regular file (200 KiB, non-coalesced) */
        ok = ok && send_req(fd, s.port, "GET", "/large", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
             r.body_len == LARGE_SIZE && memcmp(r.body, g_large, LARGE_SIZE) == 0;
        hres_free(&r);

        /* PROPFIND (no body) */
        ok = ok && send_req(fd, s.port, "PROPFIND", "/dav", "Depth: 0\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 207 && !has_close(&r) &&
             has_hdr(&r, "DAV: 1, 2\r\n") && strstr(r.body, "n=\"0\"") != NULL;
        hres_free(&r);

        /* PROPFIND (exact Content-Length XML body) */
        {
            static const char pf[] = "<propfind/>";
            char cl[64];
            snprintf(cl, sizeof cl, "Depth: 1\r\nContent-Length: %zu\r\n", sizeof pf - 1);
            ok = ok && send_req(fd, s.port, "PROPFIND", "/dav", cl, pf, sizeof pf - 1) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 207 && !has_close(&r) &&
                 strstr(r.body, "<propfind/>") != NULL;
            hres_free(&r);
        }

        /* PUT (Content-Length: 0) */
        ok = ok && send_req(fd, s.port, "PUT", "/up0", "Content-Length: 0\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 201 && !has_close(&r) &&
             strstr(r.body, "\"m\":\"PUT\",\"n\":0,") != NULL;
        hres_free(&r);

        /* PUT (exact Content-Length body) */
        {
            static const char pb[] = "ABCDE"; /* sum = 65+66+67+68+69 = 335 */
            ok = ok && send_req(fd, s.port, "PUT", "/up5", "Content-Length: 5\r\n", pb, 5) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 201 && !has_close(&r) &&
                 strstr(r.body, "\"m\":\"PUT\",\"n\":5,\"sum\":335,") != NULL;
            hres_free(&r);
        }

        /* POST (exact Content-Length body) */
        {
            static const char po[] = "hello"; /* 104+101+108+108+111 = 532 */
            ok = ok && send_req(fd, s.port, "POST", "/p", "Content-Length: 5\r\n", po, 5) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
                 strstr(r.body, "\"m\":\"POST\",\"n\":5,\"sum\":532,") != NULL;
            hres_free(&r);
        }

        /* Final GET with explicit Connection: close closes cleanly */
        ok = ok && send_req(fd, s.port, "GET", "/peer", "Connection: close\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
             r.body_len == strlen(LOOP) && memcmp(r.body, LOOP, r.body_len) == 0 &&
             wait_eof(fd, 1000);
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("single conn reuses GET/206/HEAD/304/204/large/PROPFIND/PUT/POST then closes"), ok);
    }

    /* 2. Heap body budget release across reuse: 300 * 64 KiB = 19.2 MiB > 16 MiB
     *    OK_MAX_REPLY_MEMORY across 3 persistent connections (100 reqs each). */
    {
        int ok = 1;
        for (int c = 0; c < 3 && ok; c++) {
            int fd = lo_connect(s.port);
            if (fd < 0) { ok = 0; break; }
            for (int k = 0; k < 100 && ok; k++) {
                if (send_req(fd, s.port, "GET", "/heap", NULL, NULL, 0) != 0 ||
                    read_one_resp(fd, 0, &r) != 0 || r.status != 200 || has_close(&r) ||
                    r.body_len != HEAP_SIZE || memcmp(r.body, g_heap_buf, HEAP_SIZE) != 0)
                    ok = 0;
                hres_free(&r);
            }
            close(fd);
        }
        CHECK(T("heap body budget released on rearm (300 x 64 KiB > 16 MiB cap)"), ok);
    }

    /* 3. Disqualified requests/responses MUST emit Connection: close AND close socket. */
    {
        /* SSE */
        int fd = lo_connect(s.port);
        CHECK(T("disqualify: ok_res_sse sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/sse", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
                  r.body && strcmp(r.body, "data: hi\n\n") == 0);
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* ok_res_stream (non-empty, 0-length, HEAD) */
        fd = lo_connect(s.port);
        CHECK(T("disqualify: ok_res_stream non-empty sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/stream", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
                  r.body_len == 8 && memcmp(r.body, "STREAMED", 8) == 0 && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: ok_res_stream 0-length sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/stream0", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
                  r.body_len == 0 && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: HEAD ok_res_stream sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "HEAD", "/stream", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 1, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Errors: 404, 416 range error, handler failure 500, host 405 */
        fd = lo_connect(s.port);
        CHECK(T("disqualify: 404 error sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/err404", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 404 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: 416 unsatisfiable range sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/small", "Range: bytes=99999-\r\n", NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 416 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: failed handler 500 sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/fail500", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 500 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Upgrade, Expect, chunked, DELETE */
        fd = lo_connect(s.port);
        CHECK(T("disqualify: Upgrade header sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/peer", "Upgrade: h2c\r\n", NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: Expect on GET sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "GET", "/peer", "Expect: 100-continue\r\n", NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: Expect: 100-continue PUT sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "PUT", "/e", "Expect: 100-continue\r\nContent-Length: 4\r\n",
                                  "test", 4) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.interim_100 && r.status == 201 && has_close(&r) &&
                  wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: chunked PUT sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "PUT", "/ch", "Transfer-Encoding: chunked\r\n",
                                  "3\r\nabc\r\n0\r\n\r\n", 13) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 201 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        fd = lo_connect(s.port);
        CHECK(T("disqualify: DELETE sends Connection: close + EOF"),
              fd >= 0 && send_req(fd, s.port, "DELETE", "/d", NULL, NULL, 0) == 0 &&
                  read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Client half-close (SHUT_WR) after Request 1 */
        fd = lo_connect(s.port);
        if (fd >= 0) {
            send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0);
            shutdown(fd, SHUT_WR);
            msleep(10); /* let FIN arrive before/with request */
        }
        CHECK(T("disqualify: peer SHUT_WR closes cleanly (no idle hang)"),
              fd >= 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 200 && wait_eof(fd, 1000));
        hres_free(&r);
        if (fd >= 0) close(fd);
    }

    /* 4. Pipelining / read-ahead: MUST emit Connection: close, close, and NEVER
     *    execute the pipelined 2nd request! */
    {
        char two[512];
        int c0 = atomic_load(&s.ctx.calls);
        int fd = lo_connect(s.port);
        snprintf(two, sizeof two,
                 "GET /peer HTTP/1.1\r\nHost: " LOOP ":%u\r\n\r\n"
                 "GET /peer HTTP/1.1\r\nHost: " LOOP ":%u\r\n\r\n",
                 s.port, s.port);
        CHECK(T("pipelining: same-packet GET+GET -> Connection: close, 2nd never runs"),
              fd >= 0 && send_str(fd, two) == 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 200 &&
                  has_close(&r) && wait_eof(fd, 1000) && atomic_load(&s.ctx.calls) == c0 + 1);
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* PUT with extra trailing pipelined bytes past Content-Length */
        c0 = atomic_load(&s.ctx.calls);
        fd = lo_connect(s.port);
        snprintf(two, sizeof two,
                 "PUT /up HTTP/1.1\r\nHost: " LOOP ":%u\r\nContent-Length: 3\r\n\r\nabc"
                 "GET /peer HTTP/1.1\r\nHost: " LOOP ":%u\r\n\r\n",
                 s.port, s.port);
        CHECK(T("pipelining: same-packet PUT+GET -> Connection: close, 2nd never runs"),
              fd >= 0 && send_str(fd, two) == 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 201 &&
                  has_close(&r) && wait_eof(fd, 1000) && atomic_load(&s.ctx.calls) == c0 + 1);
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Split-body PUT with trailing pipelined GET in the 2nd TCP segment */
        c0 = atomic_load(&s.ctx.calls);
        fd = lo_connect(s.port);
        if (fd >= 0) {
            char p1[256], p2[256];
            snprintf(p1, sizeof p1,
                     "PUT /up HTTP/1.1\r\nHost: " LOOP ":%u\r\nContent-Length: 5\r\n\r\nab", s.port);
            snprintf(p2, sizeof p2, "cdeGET /peer HTTP/1.1\r\nHost: " LOOP ":%u\r\n\r\n", s.port);
            send_str(fd, p1);
            msleep(15);
            send_str(fd, p2);
        }
        CHECK(T("pipelining: split-body PUT + trailing GET -> Connection: close, 2nd never runs"),
              fd >= 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 201 && has_close(&r) &&
                  wait_eof(fd, 1000) && atomic_load(&s.ctx.calls) == c0 + 1);
        hres_free(&r);
        if (fd >= 0) close(fd);

        /* Split-packet pipelining: 2nd request arrives while handler is executing */
        atomic_store(&s.ctx.slow_ms, 80);
        c0 = atomic_load(&s.ctx.calls);
        fd = lo_connect(s.port);
        if (fd >= 0) {
            send_req(fd, s.port, "GET", "/slow", NULL, NULL, 0);
            msleep(20);
            send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0);
        }
        CHECK(T("pipelining: split-packet GET during handler -> Connection: close, 2nd never runs"),
              fd >= 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) &&
                  wait_eof(fd, 1000) && atomic_load(&s.ctx.calls) == c0 + 1);
        atomic_store(&s.ctx.slow_ms, 0);
        hres_free(&r);
        if (fd >= 0) close(fd);
    }

    /* 5. Re-parse, re-authorize, peer preservation, no header/meta bleed. */
    {
        int fd = lo_connect(s.port);
        int ok = fd >= 0;
        /* Req 1: authorized with ETag + X-Tag */
        ok = ok && send_req(fd, s.port, "GET", "/auth", "X-Auth: secret\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
             has_hdr(&r, "ETag: \"auth-v1\"\r\n") && has_hdr(&r, "X-Tag: tagged\r\n") &&
             r.body_len == strlen(LOOP) && memcmp(r.body, LOOP, r.body_len) == 0;
        hres_free(&r);

        /* Req 2: /peer with spoofed X-Forwarded-For -> peer preserved, no ETag/X-Tag bleed */
        ok = ok && send_req(fd, s.port, "GET", "/peer", "X-Forwarded-For: 10.9.8.7\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
             !has_hdr(&r, "ETag:") && !has_hdr(&r, "X-Tag:") &&
             r.body_len == strlen(LOOP) && memcmp(r.body, LOOP, r.body_len) == 0;
        hres_free(&r);

        /* Req 3: /auth WITHOUT X-Auth -> 403 + Connection: close + EOF */
        ok = ok && send_req(fd, s.port, "GET", "/auth", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 403 && has_close(&r) && wait_eof(fd, 1000);
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("reauth: peer preserved, no header/meta bleed, missing auth 403 closes"), ok);

        /* Req 1 ok -> Req 2 Origin in files mode -> 403 before handler + close */
        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        int c0 = atomic_load(&s.ctx.calls);
        ok = ok && send_req(fd, s.port, "GET", "/peer", "Origin: http://evil.example\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 403 && has_close(&r) && wait_eof(fd, 1000) &&
             atomic_load(&s.ctx.calls) == c0;
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("reauth: 2nd req with Origin in files mode -> 403 before handler + close"), ok);

        /* Req 1 ok -> Req 2 foreign Host -> 421 + close */
        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        ok = ok && send_str(fd, "GET /peer HTTP/1.1\r\nHost: evil.example:80\r\n\r\n") == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 421 && has_close(&r) && wait_eof(fd, 1000);
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("reauth: 2nd req with foreign Host -> 421 + close"), ok);

        /* Req 1 ok -> Req 2 malformed Host / dup CL / oversized PUT -> 400/413 before handler + close */
        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        c0 = atomic_load(&s.ctx.calls);
        ok = ok && send_req(fd, s.port, "PUT", "/x",
                            "Content-Length: 1\r\nContent-Length: 1\r\n", "a", 1) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 400 && has_close(&r) && wait_eof(fd, 1000) &&
             atomic_load(&s.ctx.calls) == c0;
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("reauth: 2nd req with dup Content-Length -> 400 before handler + close"), ok);

        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        c0 = atomic_load(&s.ctx.calls);
        ok = ok && send_req(fd, s.port, "PUT", "/big", "Content-Length: 9999999\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 413 && has_close(&r) && wait_eof(fd, 1000) &&
             atomic_load(&s.ctx.calls) == c0;
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("reauth: 2nd req with oversized PUT -> 413 before handler + close"), ok);
    }

    /* 6. Split requests (byte-by-byte headers + split PUT body) on reused socket. */
    {
        int fd = lo_connect(s.port);
        int ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        if (ok) {
            char req2[256];
            int n = snprintf(req2, sizeof req2,
                             "PUT /split HTTP/1.1\r\nHost: " LOOP ":%u\r\nContent-Length: 6\r\n\r\n123456",
                             s.port);
            for (int i = 0; i < n && ok; i++) {
                if (send_all(fd, req2 + i, 1) != 0) ok = 0;
                if ((i % 17) == 0) msleep(2);
            }
            ok = ok && read_one_resp(fd, 0, &r) == 0 && r.status == 201 && !has_close(&r) &&
                 strstr(r.body, "\"m\":\"PUT\",\"n\":6,\"sum\":309,") != NULL;
            hres_free(&r);
        }
        /* Still reusable for Request 3! */
        ok = ok && send_req(fd, s.port, "GET", "/small", "Range: bytes=0-7\r\n", NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 206 && !has_close(&r) &&
             r.body_len == 8 && memcmp(r.body, g_small, 8) == 0;
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("split: byte-by-byte PUT on reused conn succeeds and stays reusable"), ok);
    }

    /* 7. Request count cap (OK_KEEPALIVE_MAX_REQUESTS = 128). */
    {
        int fd = lo_connect(s.port);
        int ok = fd >= 0;
        for (int k = 1; k <= OK_KEEPALIVE_MAX_REQUESTS && ok; k++) {
            int want_close = (k == OK_KEEPALIVE_MAX_REQUESTS);
            if (send_req(fd, s.port, "GET", "/small", "Range: bytes=0-15\r\n", NULL, 0) != 0 ||
                read_one_resp(fd, 0, &r) != 0 || r.status != 206 || has_close(&r) != want_close ||
                r.body_len != 16 || memcmp(r.body, g_small, 16) != 0) {
                ok = 0;
                printf("# max_reqs failed at k=%d status=%d close=%d\n", k, r.status, has_close(&r));
            }
            hres_free(&r);
        }
        ok = ok && wait_eof(fd, 1000);
        if (fd >= 0) close(fd);
        CHECK(T("limits: OK_KEEPALIVE_MAX_REQUESTS (128th sends Connection: close + EOF)"), ok);
    }

    CHECK(T("no fd leak after all reuse tests"), fds_settle(fd0, 1000) == fd0);
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

/* ------------------------------------------------------------ limits & timers */

static void test_timers_and_limits(unsigned workers)
{
    server s;
    hres r;
    char name[200];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s limits: %s", mode, what), name)

    /* 1. Short idle expiry (silent close, no 408) + fresh header deadline + 408 on partial header. */
    if (srv_start(&s, workers, 8, 350, 1) != 0) {
        CHECK(T("timer server start"), 0);
        return;
    }
    {
        /* Idle expiry: silent close without 408 */
        int fd = lo_connect(s.port);
        long long t0 = 0;
        int ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        t0 = now_ms();
        int eof = ok && wait_eof(fd, 1200);
        long long dt = now_ms() - t0;
        if (fd >= 0) close(fd);
        CHECK(T("idle expiry silently closes near idle_ms (no 408)"), eof && dt >= 250 && dt < 1000);

        /* Fresh header deadline: wait 220ms (< 350ms), send 4 bytes -> resets deadline to +350ms,
         * wait another 220ms (total 440ms > original 350ms idle deadline!), finish headers -> 200 OK! */
        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        if (ok) {
            char rest[128];
            msleep(220);
            ok = send_str(fd, "GET ") == 0;
            msleep(220); /* past original 350ms idle deadline, within fresh 350ms header deadline */
            snprintf(rest, sizeof rest, "/peer HTTP/1.1\r\nHost: " LOOP ":%u\r\n\r\n", s.port);
            ok = ok && send_str(fd, rest) == 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 200 &&
                 !has_close(&r);
            hres_free(&r);
        }
        if (fd >= 0) close(fd);
        CHECK(T("fresh header deadline granted when next request starts"), ok);

        /* Stalled partial header on reused socket -> 408 + Connection: close + EOF */
        fd = lo_connect(s.port);
        ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        ok = ok && send_str(fd, "GET /partial") == 0 && read_one_resp(fd, 0, &r) == 0 && r.status == 408 &&
             has_close(&r) && wait_eof(fd, 1000);
        hres_free(&r);
        if (fd >= 0) close(fd);
        CHECK(T("partial header stall on reused conn -> 408 + Connection: close"), ok);
    }
    CHECK(T("timer server clean stop"), srv_stop(&s) == 0);

    /* 2. Idle connection count cap: max_clients = 4 -> idle_cap = 2. */
    if (srv_start(&s, workers, 4, 2000, 1) != 0) {
        CHECK(T("idle cap server start"), 0);
        return;
    }
    {
        int f1 = lo_connect(s.port), f2 = lo_connect(s.port), f3 = lo_connect(s.port);
        int ok = f1 >= 0 && f2 >= 0 && f3 >= 0;
        ok = ok && send_req(f1, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f1, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        ok = ok && send_req(f2, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f2, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        /* 3rd connection sees idle_cap == 2 already full -> gets Connection: close + EOF! */
        ok = ok && send_req(f3, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f3, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(f3, 1000);
        hres_free(&r);
        /* First two idle connections still work! */
        ok = ok && send_req(f1, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f1, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        ok = ok && send_req(f2, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f2, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        if (f1 >= 0) close(f1);
        if (f2 >= 0) close(f2);
        if (f3 >= 0) close(f3);
        CHECK(T("idle_cap bounds idle connections (max_clients=4 -> 2 idle, 3rd gets close)"), ok);
    }
    CHECK(T("idle cap server clean stop"), srv_stop(&s) == 0);

    /* 3. Idle eviction under max_clients = 2 (idle_cap = 1): an idle connection
     *    never starves a new incoming connection with 503. */
    if (srv_start(&s, workers, 2, 2000, 1) != 0) {
        CHECK(T("evict server start"), 0);
        return;
    }
    {
        int f1 = lo_connect(s.port);
        int ok = f1 >= 0 && send_req(f1, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
                 read_one_resp(f1, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        /* f2 holds the 2nd slot in C_READ (partial request). */
        int f2 = lo_connect(s.port);
        ok = ok && f2 >= 0 && send_str(f2, "GET /") == 0;
        msleep(30);
        /* f3 arrives while nconns==2 and f1 is C_IDLE -> f1 evicted, f3 gets 200! */
        int f3 = lo_connect(s.port);
        ok = ok && f3 >= 0 && send_req(f3, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f3, 0, &r) == 0 && r.status == 200 && wait_eof(f1, 1000);
        hres_free(&r);
        if (f1 >= 0) close(f1);
        if (f2 >= 0) close(f2);
        if (f3 >= 0) close(f3);
        CHECK(T("idle conn evicted when max_clients reached (no 503 starvation)"), ok);
    }
    CHECK(T("evict server clean stop"), srv_stop(&s) == 0);
#undef T
}

/* ------------------------------------------------------------ shutdown */

static void test_shutdown(unsigned workers)
{
    server s;
    hres r;
    char name[200];
    const char *mode = workers ? "workers" : "inline";
#define T(what) (snprintf(name, sizeof name, "%s shutdown: %s", mode, what), name)

    /* 1. Idle connections close immediately on ok_app_stop (not waiting for idle_ms). */
    if (srv_start(&s, workers, 8, 5000, 1) != 0) {
        CHECK(T("idle stop server start"), 0);
        return;
    }
    {
        int f1 = lo_connect(s.port), f2 = lo_connect(s.port);
        int ok = f1 >= 0 && f2 >= 0 &&
                 send_req(f1, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
                 read_one_resp(f1, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        ok = ok && send_req(f2, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
             read_one_resp(f2, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        long long t0 = now_ms();
        int rc = srv_stop(&s);
        long long dt = now_ms() - t0;
        CHECK(T("idle conns dropped immediately on stop (< 500 ms)"),
              ok && rc == 0 && dt < 500 && wait_eof(f1, 500) && wait_eof(f2, 500));
        if (f1 >= 0) close(f1);
        if (f2 >= 0) close(f2);
    }

    /* 2. Handler calls ok_app_stop(app): reply emits Connection: close and does NOT rearm! */
    if (srv_start(&s, workers, 8, 5000, 1) != 0) {
        CHECK(T("handler-stop server start"), 0);
        return;
    }
    {
        int fd = lo_connect(s.port);
        int ok = fd >= 0 && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
                 read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
        hres_free(&r);
        long long t0 = now_ms();
        ok = ok && send_req(fd, s.port, "GET", "/stop", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000);
        hres_free(&r);
        pthread_join(s.th, NULL);
        long long dt = now_ms() - t0;
        ok_app_free(s.app);
        if (fd >= 0) close(fd);
        CHECK(T("handler calling ok_app_stop sends Connection: close + no rearm"),
              ok && s.rc == 0 && dt < 1000);
    }

    /* 3. External ok_app_stop while worker/slow handler is in flight: reply finishes
     *    with Connection: close and does NOT rearm! */
    if (workers > 0) {
        if (srv_start(&s, workers, 8, 5000, 1) != 0) {
            CHECK(T("inflight-stop server start"), 0);
            return;
        }
        atomic_store(&s.ctx.slow_ms, 120);
        int fd = lo_connect(s.port);
        int ok = fd >= 0 && send_req(fd, s.port, "GET", "/slow", NULL, NULL, 0) == 0;
        msleep(30);
        ok_app_stop(s.app);
        ok = ok && read_one_resp(fd, 0, &r) == 0 && r.status == 200 && has_close(&r) && wait_eof(fd, 1000);
        hres_free(&r);
        pthread_join(s.th, NULL);
        ok_app_free(s.app);
        if (fd >= 0) close(fd);
        CHECK(T("in-flight worker during stop gets Connection: close + no rearm"), ok && s.rc == 0);
    }
#undef T
}

/* ------------------------------------------------------------ concurrent stress */

typedef struct stress_arg {
    unsigned port;
    int id;
    int ok;
} stress_arg;

static void *stress_client(void *arg)
{
    stress_arg *a = arg;
    hres r;
    int fd = lo_connect(a->port);
    a->ok = 0;
    if (fd < 0) return NULL;
    for (int k = 0; k < 64; k++) {
        int kind = (k + a->id) % 4;
        if (kind == 0) {
            if (send_req(fd, a->port, "GET", "/small", NULL, NULL, 0) != 0 ||
                read_one_resp(fd, 0, &r) != 0 || r.status != 200 || has_close(&r) ||
                r.body_len != SMALL_SIZE || memcmp(r.body, g_small, SMALL_SIZE) != 0) {
                hres_free(&r);
                close(fd);
                return NULL;
            }
        } else if (kind == 1) {
            size_t off = (size_t)((k * 37 + a->id * 13) % (SMALL_SIZE - 128));
            char hdr[64];
            snprintf(hdr, sizeof hdr, "Range: bytes=%zu-%zu\r\n", off, off + 127);
            if (send_req(fd, a->port, "GET", "/small", hdr, NULL, 0) != 0 ||
                read_one_resp(fd, 0, &r) != 0 || r.status != 206 || has_close(&r) ||
                r.body_len != 128 || memcmp(r.body, g_small + off, 128) != 0) {
                hres_free(&r);
                close(fd);
                return NULL;
            }
        } else if (kind == 2) {
            if (send_req(fd, a->port, "HEAD", "/small", NULL, NULL, 0) != 0 ||
                read_one_resp(fd, 1, &r) != 0 || r.status != 200 || has_close(&r) ||
                !r.has_cl || r.cl != SMALL_SIZE) {
                hres_free(&r);
                close(fd);
                return NULL;
            }
        } else {
            static const char msg[] = "0123456789"; /* sum = 525 */
            if (send_req(fd, a->port, "PUT", "/s", "Content-Length: 10\r\n", msg, 10) != 0 ||
                read_one_resp(fd, 0, &r) != 0 || r.status != 201 || has_close(&r) ||
                !strstr(r.body, "\"n\":10,\"sum\":525,")) {
                hres_free(&r);
                close(fd);
                return NULL;
            }
        }
        hres_free(&r);
    }
    close(fd);
    a->ok = 1;
    return NULL;
}

static void test_concurrent_stress(void)
{
    server s;
    pthread_t th[8];
    stress_arg args[8];
    int all = 1;
    if (srv_start(&s, 4, 32, 3000, 1) != 0) {
        CHECK("stress: server start", 0);
        return;
    }
    int fd0 = count_fds();
    for (int i = 0; i < 8; i++) {
        args[i].port = s.port;
        args[i].id = i;
        args[i].ok = 0;
        if (pthread_create(&th[i], NULL, stress_client, &args[i]) != 0) all = 0;
    }
    for (int i = 0; i < 8; i++) {
        pthread_join(th[i], NULL);
        if (!args[i].ok) all = 0;
    }
    CHECK("stress: 8 concurrent clients x 64 reused GET/206/HEAD/PUT (workers=4)",
          all && atomic_load(&s.ctx.calls) == 8 * 64);
    CHECK("stress: no fd leak", fds_settle(fd0, 1000) == fd0);
    CHECK("stress: clean stop", srv_stop(&s) == 0);
}

/* ------------------------------------------------------------ SIGPIPE */

static void test_sigpipe_default_disposition(void)
{
    server s;
    hres r;
    void (*old_pipe)(int) = signal(SIGPIPE, SIG_DFL);
    if (srv_start(&s, 0, 8, 2000, 1) != 0) {
        signal(SIGPIPE, old_pipe);
        CHECK("sigpipe: server start", 0);
        return;
    }
    /* Trigger abrupt client RST mid-transfer with SIGPIPE=SIG_DFL: process must survive! */
    for (int i = 0; i < 5; i++) {
        int fd = lo_connect(s.port);
        if (fd >= 0) {
            struct linger lg = { 1, 0 };
            int rcv = 4096;
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof rcv);
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
            send_req(fd, s.port, "GET", "/large", NULL, NULL, 0);
            char b[64];
            ssize_t n = recv(fd, b, sizeof b, 0);
            (void)n;
            close(fd); /* RST */
        }
    }
    /* Server is still alive and serves a kept-alive sequence cleanly. */
    int fd = lo_connect(s.port);
    int ok = fd >= 0 &&
             send_req(fd, s.port, "GET", "/small", NULL, NULL, 0) == 0 &&
             read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r) &&
             r.body_len == SMALL_SIZE;
    hres_free(&r);
    ok = ok && send_req(fd, s.port, "GET", "/peer", NULL, NULL, 0) == 0 &&
         read_one_resp(fd, 0, &r) == 0 && r.status == 200 && !has_close(&r);
    hres_free(&r);
    if (fd >= 0) close(fd);
    int rc = srv_stop(&s);
    signal(SIGPIPE, old_pipe);
    CHECK("sigpipe: SIG_DFL survives abrupt RST mid-send and stays healthy", ok && rc == 0);
}

int main(void)
{
    g_large = malloc(LARGE_SIZE);
    g_heap_buf = malloc(HEAP_SIZE);
    if (!g_large || !g_heap_buf) return 2;
    for (size_t i = 0; i < SMALL_SIZE; i++) g_small[i] = (unsigned char)((i * 31 + 7) & 0xFF);
    for (size_t i = 0; i < LARGE_SIZE; i++) g_large[i] = (unsigned char)((i * 17 + 3) & 0xFF);
    for (size_t i = 0; i < HEAP_SIZE; i++) g_heap_buf[i] = (unsigned char)((i * 13 + 5) & 0xFF);

    snprintf(g_dir, sizeof g_dir, "/tmp/okka-XXXXXX");
    if (!mkdtemp(g_dir)) return 2;
    snprintf(g_small_file, sizeof g_small_file, "%s/small.bin", g_dir);
    snprintf(g_large_file, sizeof g_large_file, "%s/large.bin", g_dir);
    {
        int f = open(g_small_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (f < 0 || write(f, g_small, SMALL_SIZE) != SMALL_SIZE) return 2;
        close(f);
        f = open(g_large_file, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (f < 0 || write(f, g_large, LARGE_SIZE) != LARGE_SIZE) return 2;
        close(f);
    }

    test_unit();
    test_api_and_defaults();
    test_live_mode(0);
    test_live_mode(4);
    test_timers_and_limits(0);
    test_timers_and_limits(4);
    test_shutdown(0);
    test_shutdown(4);
    test_concurrent_stress();
    test_sigpipe_default_disposition();

    unlink(g_small_file);
    unlink(g_large_file);
    rmdir(g_dir);
    free(g_large);
    free(g_heap_buf);
    printf("# %d passed, %d failed\n", g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
