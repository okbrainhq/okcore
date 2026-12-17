/* Opt-in service listener (ok_config.bind_ipv4 / service_listener): config
 * guards, strict request parsing (Host/Origin syntax, ambiguous headers,
 * file-client and POST/PATCH methods, browser markers), the numeric peer
 * address (ok_req_peer_ipv4), the enlarged reply-header budget,
 * and transfers (Content-Length, chunked, Expect: 100-continue, empty,
 * capped, interrupted) against in-process servers, inline and with workers.
 * Only synthetic data and the numeric loopback address 127.0.0.1 are used:
 * nothing binds or connects anywhere else. Prints "ok N - name"; exit
 * status 0 iff all pass. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* mkdtemp, MSG_NOSIGNAL */
#endif
#include <ok/ok.h>

#include "../src/ok_internal.h" /* white-box: ok__parse_request_ex, ok__head_ex */

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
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

#define LOOP "127.0.0.1" /* the only address this suite ever binds or dials */
#define CAP (256 * 1024) /* max_upload of the live servers (> DATA_SIZE) */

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

static int dir_entries(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *e;
    int n = 0;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d);
    return n;
}

static unsigned long long fnv(const unsigned char *p, size_t n, unsigned long long h)
{
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}
#define FNV0 14695981039346656037ULL

#define DATA_SIZE (200 * 1024 + 7)
static unsigned char *g_data;
static char g_dir[64], g_spool[96], g_file[128];

/* ------------------------------------------------------------ handler */

/* The dedicated file backend: it owns the Host/Origin policy (the host
 * only checked syntax), so it records what it saw and allows exactly
 * Host 127.0.0.1:port and, if present, Origin http://127.0.0.1:port. */
typedef struct svc {
    unsigned port;
    pthread_mutex_t mu;
    int calls;
    char host[300], origin[300];
    char peer[32];          /* last ok_req_peer_ipv4 seen ("(null)" if NULL) */
    const char *allow_peer; /* per-peer policy: NULL = any peer */
} svc;

static void svc_peer(svc *s, char *out, size_t cap)
{
    pthread_mutex_lock(&s->mu);
    snprintf(out, cap, "%s", s->peer);
    pthread_mutex_unlock(&s->mu);
}

static void svc_allow(svc *s, const char *peer)
{
    pthread_mutex_lock(&s->mu);
    s->allow_peer = peer;
    pthread_mutex_unlock(&s->mu);
}

static int svc_calls(svc *s)
{
    int n;
    pthread_mutex_lock(&s->mu);
    n = s->calls;
    pthread_mutex_unlock(&s->mu);
    return n;
}

static int s_handler(const ok_request *req, ok_response *res, void *user)
{
    svc *s = user;
    char host[300], origin[300], want[64];
    const char *m = ok_req_method(req), *path = ok_req_path(req);
    int hr = ok_req_header(req, "Host", host, sizeof host), orr = ok_req_header(req, "Origin", origin, sizeof origin);
    const char *peer = ok_req_peer_ipv4(req), *allow;
    pthread_mutex_lock(&s->mu);
    allow = s->allow_peer;
    s->calls++;
    snprintf(s->peer, sizeof s->peer, "%s", peer ? peer : "(null)");
    snprintf(s->host, sizeof s->host, "%s", hr == OK_PARAM_OK ? host : "?");
    snprintf(s->origin, sizeof s->origin, "%s", orr == OK_PARAM_OK ? origin : "-");
    pthread_mutex_unlock(&s->mu);
    snprintf(want, sizeof want, LOOP ":%u", s->port);
    /* Per-peer policy on the accepted address, before anything else. */
    if (!peer || (allow && strcmp(peer, allow) != 0)) return ok_res_error(res, 403, "peer");
    if (hr != OK_PARAM_OK || strcmp(host, want) != 0) return ok_res_error(res, 421, "host");
    if (orr == OK_PARAM_OK && (strncmp(origin, "http://", 7) != 0 || strcmp(origin + 7, want) != 0))
        return ok_res_error(res, 403, "origin");
    if ((strcmp(m, "GET") == 0 || strcmp(m, "HEAD") == 0) && strcmp(path, "/f.bin") == 0) {
        int fd = open(g_file, O_RDONLY), rc;
        if (fd < 0) return -1;
        rc = ok_res_file(res, req, fd, "application/octet-stream");
        close(fd);
        return rc;
    }
    if (strcmp(m, "PROPFIND") == 0) {
        /* DAV metadata: 16 lines, well past the old 4-line/384-byte limit. */
        static const char body[] = "<?xml version=\"1.0\"?><D:multistatus xmlns:D=\"DAV:\"/>";
        char v[OK_MAX_RES_HEADER_VALUE + 1], n[24];
        int rc = ok_res_bytes(res, 207, "application/xml; charset=utf-8", body, sizeof body - 1);
        rc = rc || ok_res_header(res, "DAV", "1, 2");
        rc = rc || ok_res_header(res, "Allow", "GET, HEAD, PUT, PROPFIND");
        rc = rc || ok_res_header(res, "Content-Location", "/dav/a%20b/");
        memset(v, 'm', 400);
        v[400] = '\0';
        for (int i = 3; i < OK_MAX_RES_HEADERS && !rc; i++) {
            snprintf(n, sizeof n, "X-Meta-%d", i);
            rc = ok_res_header(res, n, v);
        }
        return rc;
    }
    {
        int fd = ok_req_body_fd(req);
        size_t n = ok_req_body_size(req), got = 0;
        unsigned long long h = FNV0;
        unsigned char buf[65536];
        ssize_t r;
        char hex[24];
        while (fd >= 0 && (r = read(fd, buf, sizeof buf)) > 0) h = fnv(buf, (size_t)r, h), got += (size_t)r;
        snprintf(hex, sizeof hex, "%016llx", h);
        {
            ok_json_field f[] = { OK_JSON_STR("m", m), OK_JSON_STR("p", path), OK_JSON_NUM("n", (long long)n),
                                  OK_JSON_STR("h", hex), OK_JSON_BOOLEAN("fd", fd >= 0),
                                  OK_JSON_BOOLEAN("good", got == n) };
            return ok_res_json(res, strcmp(m, "PUT") == 0 ? 201 : 200, f, OK_COUNTOF(f));
        }
    }
}

static int h_dummy(const ok_request *req, ok_response *res, void *user)
{
    (void)req, (void)user;
    return ok_res_empty(res, 204);
}

/* ------------------------------------------------------------ server */

typedef struct server {
    ok_app *app;
    pthread_t th;
    int rc;
    unsigned port;
    svc sv;
} server;

static void *run_main(void *arg)
{
    server *s = arg;
    s->rc = ok_app_run(s->app);
    return NULL;
}

static int srv_start(server *s, int mode, const char *bind, unsigned workers)
{
    ok_config cfg;
    memset(s, 0, sizeof *s);
    pthread_mutex_init(&s->sv.mu, NULL);
    memset(&cfg, 0, sizeof cfg);
    cfg.write_handler = s_handler;
    cfg.user = &s->sv;
    cfg.workers = workers;
    cfg.timeout_ms = 2000;
    cfg.max_upload = CAP;
    cfg.service_listener = mode;
    cfg.bind_ipv4 = bind;
    if (!(s->app = ok_app_open(&cfg))) return -1;
    s->port = s->sv.port = ok_app_port(s->app);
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
    pthread_mutex_destroy(&s->sv.mu);
    return s->rc;
}

/* ------------------------------------------------------------ client */

static int lo_connect(unsigned port)
{
    struct sockaddr_in sa;
    struct timeval tv = { 10, 0 };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, LOOP, &sa.sin_addr) != 1 || connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const void *p, size_t n)
{
    const char *s = p;
    while (n) {
        ssize_t w = send(fd, s, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        s += w, n -= (size_t)w;
    }
    return 0;
}

static int send_str(int fd, const char *s) { return send_all(fd, s, strlen(s)); }

typedef struct hres {
    int status;
    char *buf;
    size_t len;
    char head[16384];
    const char *body;
    size_t body_len;
} hres;

static void read_resp(int fd, hres *r)
{
    size_t cap = 1 << 16;
    char *e;
    memset(r, 0, sizeof *r);
    if (!(r->buf = malloc(cap))) return;
    for (;;) {
        ssize_t k;
        if (r->len + 1 >= cap) {
            char *nb = realloc(r->buf, cap * 2);
            if (!nb) break;
            r->buf = nb, cap *= 2;
        }
        if ((k = recv(fd, r->buf + r->len, cap - 1 - r->len, 0)) <= 0) {
            if (k < 0 && errno == EINTR) continue;
            break;
        }
        r->len += (size_t)k;
    }
    r->buf[r->len] = '\0';
    if (sscanf(r->buf, "HTTP/1.1 %d", &r->status) != 1) r->status = 0;
    if ((e = strstr(r->buf, "\r\n\r\n")) != NULL && (size_t)(e + 4 - r->buf) < sizeof r->head) {
        memcpy(r->head, r->buf, (size_t)(e + 4 - r->buf));
        r->head[e + 4 - r->buf] = '\0';
        r->body = e + 4;
        r->body_len = r->len - (size_t)(r->body - r->buf);
    }
}

/* One request with a raw Host value (NULL: 127.0.0.1:port) and extra lines. */
static void fetch_h(unsigned port, const char *method, const char *target, const char *host, const char *extra,
                    const void *body, size_t blen, hres *r)
{
    char head[8192], hv[64];
    int fd = lo_connect(port);
    memset(r, 0, sizeof *r);
    if (fd < 0) return;
    snprintf(hv, sizeof hv, LOOP ":%u", port);
    snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: %s\r\n%s\r\n", method, target, host ? host : hv,
             extra ? extra : "");
    if (send_str(fd, head) == 0 && blen) send_all(fd, body, blen);
    read_resp(fd, r);
    close(fd);
}

static void fetch(unsigned port, const char *method, const char *target, const char *extra, const void *body,
                  size_t blen, hres *r)
{
    fetch_h(port, method, target, NULL, extra, body, blen, r);
}

static int has(const hres *r, const char *s) { return strstr(r->head, s) != NULL; }

static int echo_ok(const hres *r, int status, const char *m, const char *p, const unsigned char *b, size_t n)
{
    char want[256];
    snprintf(want, sizeof want, "{\"m\":\"%s\",\"p\":\"%s\",\"n\":%zu,\"h\":\"%016llx\",\"fd\":%s,\"good\":true}", m,
             p, n, fnv(b, n, FNV0), n ? "true" : "false");
    return r->status == status && r->body && r->body_len == strlen(want) && memcmp(r->body, want, r->body_len) == 0;
}

/* ------------------------------------------------------------ config */

static void test_config(void)
{
    static const ok_route routes[] = { { "/x", h_dummy } };
    static const ok_asset assets[] = { { "/index.html", "text/html", (const unsigned char *)"x", 1 } };
    static const char *bad_addrs[] = { "0.0.0.0", "0.1.2.3", "255.255.255.255", "224.0.0.1", "239.1.2.3",
                                       "240.0.0.1", "1.2.3", "1.2.3.4.5", "01.2.3.4", "127.0.0.01", "127.1",
                                       "localhost", " 127.0.0.1", "127.0.0.1 ", "::1", "", "256.1.1.1",
                                       "+1.2.3.4", "0x7f.0.0.1", "1..2.3", "127.0.0.1:80", "1.2.3.4/24",
                                       "1234.0.0.1", "127.0.0.-1" };
    ok_config c;
    ok_app *app;
    int all = 1;

#define BAD(what, setup)                                                       \
    do {                                                                       \
        memset(&c, 0, sizeof c);                                               \
        c.write_handler = s_handler;                                           \
        c.service_listener = OK_SERVICE_FILES;                                 \
        setup;                                                                 \
        errno = 0;                                                             \
        app = ok_app_open(&c);                                                 \
        CHECK(what, app == NULL && errno == EINVAL);                           \
        if (app) ok_app_free(app);                                             \
    } while (0)

    BAD("bind_ipv4 without service_listener: EINVAL", (c.service_listener = 0, c.bind_ipv4 = LOOP));
    BAD("bind_ipv4 without anything else: EINVAL", (c.service_listener = 0, c.write_handler = NULL, c.bind_ipv4 = LOOP));
    BAD("service_listener without write_handler: EINVAL", c.write_handler = NULL);
    BAD("service_listener 3: EINVAL", c.service_listener = 3);
    BAD("service_listener -1: EINVAL", c.service_listener = -1);
    BAD("service_listener with routes: EINVAL", (c.routes = routes, c.route_count = 1));
    BAD("service_listener with static assets: EINVAL", (c.assets = assets, c.asset_count = 1));
    BAD("service_listener with fallback: EINVAL", c.fallback = h_dummy);
    BAD("service_listener max_upload > OK_MAX_UPLOAD: EINVAL", c.max_upload = (size_t)OK_MAX_UPLOAD + 1);
#undef BAD
    for (size_t i = 0; i < OK_COUNTOF(bad_addrs); i++) {
        memset(&c, 0, sizeof c);
        c.write_handler = s_handler;
        c.service_listener = OK_SERVICE_FILES;
        c.bind_ipv4 = bad_addrs[i];
        errno = 0;
        if ((app = ok_app_open(&c)) != NULL || errno != EINVAL) {
            all = 0;
            printf("# bind_ipv4 \"%s\" accepted (errno %d)\n", bad_addrs[i], errno);
        }
        if (app) ok_app_free(app);
    }
    CHECK("wildcard/broadcast/multicast/non-numeric/short/padded bind_ipv4: EINVAL", all);

    /* Defaults: a zeroed config is the 0.3 loopback host, even with writes. */
    memset(&c, 0, sizeof c);
    c.write_handler = s_handler;
    app = ok_app_open(&c);
    CHECK("default (service off, bind NULL) opens", app != NULL && ok_app_port(app) > 0);
    if (app) ok_app_free(app);
    memset(&c, 0, sizeof c);
    c.write_handler = s_handler;
    c.service_listener = OK_SERVICE_FILES;
    c.bind_ipv4 = LOOP;
    app = ok_app_open(&c);
    CHECK("service listener on explicit " LOOP " opens", app != NULL && ok_app_port(app) > 0);
    if (app) ok_app_free(app);
}

/* ------------------------------------------------------------ parsing */

static int parse(const char *text, int flags, ok_request *req)
{
    static char buf[8192];
    size_t n = strlen(text);
    memcpy(buf, text, n + 1);
    memset(req, 0, sizeof *req);
    return ok__parse_request_ex(buf, n, 8443, flags, req);
}

#define SVC (OK_PARSE_WRITES | OK_PARSE_SERVICE)
#define SVCB (SVC | OK_PARSE_BROWSER)
#define LAN "Host: 192.168.1.20:8443\r\n" /* parsed only: nothing binds or dials it */

static void test_parse(void)
{
    ok_request q;
    char v[300];

    /* Defaults untouched: the 0.3 host keeps its loopback Host/Origin guard. */
    CHECK("default: LAN Host 403", parse("GET / HTTP/1.1\r\n" LAN "\r\n", 0, &q) == 403 &&
                                       parse("PUT / HTTP/1.1\r\n" LAN "\r\n", OK_PARSE_WRITES, &q) == 403);
    CHECK("default: service flag needs writes", parse("GET / HTTP/1.1\r\n" LAN "\r\n", OK_PARSE_SERVICE, &q) == 403);
    CHECK("default: foreign Origin 403",
          parse("GET / HTTP/1.1\r\nHost: 127.0.0.1:8443\r\nOrigin: http://a.example\r\n\r\n", OK_PARSE_WRITES, &q) ==
              403);

    /* Service: Host value is the handler's policy, kept verbatim. */
    CHECK("service: LAN Host accepted", parse("GET /a?b=1 HTTP/1.1\r\n" LAN "\r\n", SVC, &q) == 0 && !q.is_write);
    CHECK("service: Host preserved for ok_req_header",
          ok_req_header(&q, "host", v, sizeof v) == OK_PARAM_OK && strcmp(v, "192.168.1.20:8443") == 0);
    CHECK("service: name / IPv6 literal / no port accepted",
          parse("GET / HTTP/1.1\r\nHost: files.lan\r\n\r\n", SVC, &q) == 0 &&
              parse("GET / HTTP/1.1\r\nHost: [fe80::1]:8443\r\n\r\n", SVC, &q) == 0 &&
              parse("GET / HTTP/1.1\r\nHost: a-b.c_d~e:65535\r\n\r\n", SVC, &q) == 0);
    {
        static const char *bad[] = { "", "a b", "user@host", "host:", "host:65536", "host:123456", "[::1",
                                     "[]", "[x]", "%41", "a,b", "host:80:80", "host/x", "host:8a", ":80",
                                     "h\"x", "[::1]x", "host;x" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(bad); i++) {
            char t[512];
            snprintf(t, sizeof t, "GET / HTTP/1.1\r\nHost: %s\r\n\r\n", bad[i]);
            if (parse(t, SVC, &q) != 400) {
                all = 0;
                printf("# Host \"%s\" accepted\n", bad[i]);
            }
        }
        CHECK("service: malformed Host 400", all);
    }
    CHECK("service: missing/duplicate Host 400",
          parse("GET / HTTP/1.1\r\n\r\n", SVC, &q) == 400 &&
              parse("GET / HTTP/1.1\r\n" LAN "Host: 127.0.0.1:8443\r\n\r\n", SVC, &q) == 400);

    /* Browser markers: refused unless OK_SERVICE_BROWSER. */
    {
        static const char *marks[] = { "Origin: http://192.168.1.20:8443", "Origin: null",
                                       "Sec-Fetch-Site: none", "Sec-Fetch-Mode: navigate",
                                       "sec-fetch-dest: document", "Sec-Fetch-User: ?1" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(marks); i++) {
            char t[512];
            snprintf(t, sizeof t, "GET / HTTP/1.1\r\n" LAN "%s\r\n\r\n", marks[i]);
            if (parse(t, SVC, &q) != 403) all = 0;
            snprintf(t, sizeof t, "PROPFIND / HTTP/1.1\r\n" LAN "%s\r\n\r\n", marks[i]);
            if (parse(t, SVC, &q) != 403) all = 0;
        }
        CHECK("files mode: Origin / Sec-Fetch-* 403", all);
    }
    CHECK("browser mode: Origin passes, preserved",
          parse("GET / HTTP/1.1\r\n" LAN "Origin: https://192.168.1.20:8443\r\nSec-Fetch-Mode: cors\r\n\r\n", SVCB,
                &q) == 0 &&
              ok_req_header(&q, "Origin", v, sizeof v) == OK_PARAM_OK &&
              strcmp(v, "https://192.168.1.20:8443") == 0);
    CHECK("browser mode: Origin null ok, malformed/duplicate 400",
          parse("GET / HTTP/1.1\r\n" LAN "Origin: null\r\n\r\n", SVCB, &q) == 0 &&
              parse("GET / HTTP/1.1\r\n" LAN "Origin: ftp://x\r\n\r\n", SVCB, &q) == 400 &&
              parse("GET / HTTP/1.1\r\n" LAN "Origin: http://a@b\r\n\r\n", SVCB, &q) == 400 &&
              parse("GET / HTTP/1.1\r\n" LAN "Origin: http://x/\r\n\r\n", SVCB, &q) == 400 &&
              parse("GET / HTTP/1.1\r\n" LAN "Origin: http://a\r\nOrigin: http://a\r\n\r\n", SVCB, &q) == 400);
    CHECK("browser mode: cross-site/same-site writes still 403",
          parse("PUT / HTTP/1.1\r\n" LAN "Sec-Fetch-Site: cross-site\r\n\r\n", SVCB, &q) == 403 &&
              parse("DELETE / HTTP/1.1\r\n" LAN "Sec-Fetch-Site: same-site\r\n\r\n", SVCB, &q) == 403 &&
              parse("PUT / HTTP/1.1\r\n" LAN "Sec-Fetch-Site: same-origin\r\n\r\n", SVCB, &q) == 0);

    /* Methods: file-client verbs plus POST/PATCH (file APIs write with them). */
    {
        static const char *ok_m[] = { "POST", "PATCH", "PUT", "DELETE", "PROPFIND", "PROPPATCH", "MKCOL",
                                      "COPY", "MOVE", "LOCK", "UNLOCK", "OPTIONS" };
        static const char *no_m[] = { "TRACE", "CONNECT", "post", "Patch", "SEARCH", "REPORT", "GETX" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(ok_m); i++) {
            char t[256];
            snprintf(t, sizeof t, "%s /d HTTP/1.1\r\n" LAN "\r\n", ok_m[i]);
            if (parse(t, SVC, &q) != 0 || !q.is_write) all = 0;
        }
        CHECK("service: POST/PATCH/DAV/file verbs reach the handler", all);
        all = 1;
        for (size_t i = 0; i < OK_COUNTOF(no_m); i++) {
            char t[256];
            snprintf(t, sizeof t, "%s /d HTTP/1.1\r\n" LAN "\r\n", no_m[i]);
            if (parse(t, SVC, &q) != 405) all = 0;
        }
        CHECK("service: TRACE/CONNECT/lower-case/unknown 405", all);
    }
    /* POST/PATCH get every guard the other write methods get. */
    CHECK("service: POST/PATCH with Origin or Sec-Fetch-* 403 (files mode)",
          parse("POST /v1/f HTTP/1.1\r\n" LAN "Origin: http://192.168.1.20:8443\r\n\r\n", SVC, &q) == 403 &&
              parse("PATCH /v1/f HTTP/1.1\r\n" LAN "Sec-Fetch-Mode: cors\r\n\r\n", SVC, &q) == 403 &&
              parse("POST /v1/f HTTP/1.1\r\n" LAN "Origin: null\r\n\r\n", SVC, &q) == 403);
    CHECK("service: cross-site/same-site POST/PATCH 403 even in browser mode",
          parse("POST /v1/f HTTP/1.1\r\n" LAN "Sec-Fetch-Site: cross-site\r\n\r\n", SVCB, &q) == 403 &&
              parse("PATCH /v1/f HTTP/1.1\r\n" LAN "Sec-Fetch-Site: same-site\r\n\r\n", SVCB, &q) == 403 &&
              parse("POST /v1/f HTTP/1.1\r\n" LAN "Sec-Fetch-Site: same-origin\r\n\r\n", SVCB, &q) == 0);
    CHECK("service: ambiguous POST/PATCH framing 400",
          parse("POST /_okdisk/v1/w HTTP/1.1\r\n" LAN "Content-Length: 1\r\nContent-Length: 1\r\n\r\n", SVC, &q) ==
                  400 &&
              parse("PATCH /v1/f HTTP/1.1\r\n" LAN "Transfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\n", SVC,
                    &q) == 400 &&
              parse("POST /v1/f HTTP/1.1\r\n" LAN "Content-Type: a/b\r\nContent-Type: c/d\r\n\r\n", SVC, &q) ==
                  400 &&
              parse("POST /v1/f HTTP/1.1\r\n" LAN "Content-Length: +1\r\n\r\n", SVC, &q) == 400);
    CHECK("service: chunked POST + Expect parsed",
          parse("POST /_okdisk/v1/w HTTP/1.1\r\n" LAN "Expect: 100-continue\r\nTransfer-Encoding: chunked\r\n\r\n",
                SVC, &q) == 0 &&
              q.is_write && q.body_mode == OK_BODY_CHUNKED && q.expect_continue);
    CHECK("service: X-Forwarded-For/Forwarded are plain headers (no peer)",
          parse("POST /v1/f HTTP/1.1\r\n" LAN "X-Forwarded-For: 10.0.0.9\r\nForwarded: for=10.0.0.9\r\n\r\n", SVC,
                &q) == 0 &&
              q.peer[0] == '\0' && ok_req_peer_ipv4(&q)[0] == '\0');
    CHECK("ok_req_peer_ipv4(NULL) is \"\", never NULL",
          ok_req_peer_ipv4(NULL) != NULL && ok_req_peer_ipv4(NULL)[0] == '\0');

    /* Ambiguous requests. */
    {
        static const char *dups[] = { "Destination: /a\r\nDestination: /b", "Depth: 0\r\nDepth: 1",
                                      "Overwrite: T\r\noverwrite: F", "If: (<a>)\r\nIf: (<b>)",
                                      "Lock-Token: <a>\r\nLock-Token: <b>", "Timeout: Second-1\r\nTimeout: Second-2",
                                      "Range: bytes=0-1\r\nRange: bytes=2-3", "If-Match: \"a\"\r\nIf-Match: \"b\"",
                                      "Content-Type: a/b\r\nContent-Type: c/d",
                                      "Authorization: a\r\nAuthorization: b",
                                      "Content-Length: 1\r\nContent-Length: 1",
                                      "Transfer-Encoding: chunked\r\nContent-Length: 3",
                                      "Transfer-Encoding: chunked\r\nTransfer-Encoding: chunked",
                                      "Expect: 100-continue\r\nExpect: 100-continue" };
        int all = 1;
        for (size_t i = 0; i < OK_COUNTOF(dups); i++) {
            char t[512];
            snprintf(t, sizeof t, "MOVE /a HTTP/1.1\r\n" LAN "%s\r\n\r\n", dups[i]);
            if (parse(t, SVC, &q) != 400) {
                all = 0;
                printf("# duplicate case %zu accepted\n", i);
            }
        }
        CHECK("service: duplicated DAV/precondition/framing headers 400", all);
    }
    CHECK("default host keeps accepting duplicate Depth (unchanged)",
          parse("PROPFIND / HTTP/1.1\r\nHost: 127.0.0.1:8443\r\nDepth: 0\r\nDepth: 1\r\n\r\n", OK_PARSE_WRITES, &q) ==
              0);
    CHECK("service: PUT with Content-Range 400",
          parse("PUT /a HTTP/1.1\r\n" LAN "Content-Range: bytes 0-0/1\r\nContent-Length: 1\r\n\r\n", SVC, &q) == 400);
    CHECK("service: GET/HEAD bodies 400",
          parse("GET / HTTP/1.1\r\n" LAN "Content-Length: 1\r\n\r\n", SVC, &q) == 400 &&
              parse("HEAD / HTTP/1.1\r\n" LAN "Transfer-Encoding: chunked\r\n\r\n", SVC, &q) == 400);
    CHECK("service: chunked PUT + Expect parsed",
          parse("PUT /a HTTP/1.1\r\n" LAN "Expect: 100-continue\r\nTransfer-Encoding: chunked\r\n\r\n", SVC, &q) ==
                  0 &&
              q.body_mode == OK_BODY_CHUNKED && q.expect_continue);
    CHECK("service: other coding 501, other Expect 417",
          parse("PUT /a HTTP/1.1\r\n" LAN "Transfer-Encoding: gzip\r\n\r\n", SVC, &q) == 501 &&
              parse("PUT /a HTTP/1.1\r\n" LAN "Expect: x\r\n\r\n", SVC, &q) == 417);
    CHECK("service: absolute-form / asterisk targets 400",
          parse("GET http://192.168.1.20:8443/ HTTP/1.1\r\n" LAN "\r\n", SVC, &q) == 400 &&
              parse("OPTIONS * HTTP/1.1\r\n" LAN "\r\n", SVC, &q) == 400);
    {
        static char head[OK_HEAD_MAX];
        size_t n = ok__head_ex(head, sizeof head, 405, "text/plain", 0, NULL, OK_HEAD_WRITES);
        CHECK("service 405 Allow lists every accepted method",
              n && strstr(head, "\r\nAllow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND, PROPPATCH, MKCOL, COPY, "
                                "MOVE, LOCK, UNLOCK, OPTIONS\r\n"));
    }
}

/* ------------------------------------------------------------ live */

static void test_live(int mode, const char *bind, unsigned workers)
{
    server s;
    hres r;
    char name[200], hdr[512];
    int c0;
#define T(what) (snprintf(name, sizeof name, "%s/%s/%s: %s", mode == OK_SERVICE_BROWSER ? "browser" : "files", \
                          bind ? "bind" : "default", workers ? "workers" : "inline", what),                       \
                 name)
    if (srv_start(&s, mode, bind, workers) != 0) {
        CHECK(T("server start"), 0);
        return;
    }

    /* Reads go to the backend; it applies its own Host policy. */
    fetch(s.port, "GET", "/f.bin", NULL, NULL, 0, &r);
    CHECK(T("GET file through the backend"),
          r.status == 200 && r.body_len == DATA_SIZE && memcmp(r.body, g_data, DATA_SIZE) == 0 &&
              has(&r, "Accept-Ranges: bytes"));
    free(r.buf);
    fetch(s.port, "GET", "/f.bin", "Range: bytes=10-19\r\n", NULL, 0, &r);
    CHECK(T("ranged GET 206"), r.status == 206 && r.body_len == 10 && memcmp(r.body, g_data + 10, 10) == 0);
    free(r.buf);
    fetch(s.port, "HEAD", "/f.bin", NULL, NULL, 0, &r);
    CHECK(T("HEAD: length, no body"), r.status == 200 && r.body_len == 0 && has(&r, "Content-Length: 204807"));
    free(r.buf);
    fetch(s.port, "GET", "/", NULL, NULL, 0, &r);
    CHECK(T("GET / reaches the backend (no static assets)"),
          echo_ok(&r, 200, "GET", "/", NULL, 0));
    free(r.buf);
    fetch_h(s.port, "GET", "/f.bin", "files.example:80", NULL, NULL, 0, &r);
    CHECK(T("foreign Host: backend policy refuses (421), full value seen"),
          r.status == 421 && strcmp(s.sv.host, "files.example:80") == 0);
    free(r.buf);
    c0 = svc_calls(&s.sv);
    fetch_h(s.port, "GET", "/f.bin", "user@127.0.0.1", NULL, NULL, 0, &r);
    CHECK(T("malformed Host 400 before the backend"), r.status == 400 && svc_calls(&s.sv) == c0);
    free(r.buf);
    snprintf(hdr, sizeof hdr, "Origin: http://" LOOP ":%u\r\n", s.port);
    fetch(s.port, "GET", "/o", hdr, NULL, 0, &r);
    if (mode == OK_SERVICE_BROWSER)
        CHECK(T("browser mode: same Origin reaches the backend"),
              r.status == 200 && strncmp(s.sv.origin, "http://" LOOP ":", 17) == 0);
    else
        CHECK(T("files mode: any Origin 403 before the backend"), r.status == 403 && svc_calls(&s.sv) == c0);
    free(r.buf);
    c0 = svc_calls(&s.sv);
    fetch(s.port, "GET", "/o", "Origin: http://evil.example\r\n", NULL, 0, &r);
    CHECK(T("foreign Origin refused (host or backend)"),
          r.status == 403 && svc_calls(&s.sv) == c0 + (mode == OK_SERVICE_BROWSER));
    free(r.buf);
    c0 = svc_calls(&s.sv);
    fetch(s.port, "PUT", "/o", "Sec-Fetch-Site: cross-site\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("cross-site browser PUT 403, never reaches the backend"), r.status == 403 && svc_calls(&s.sv) == c0);
    free(r.buf);
    fetch(s.port, "TRACE", "/p", NULL, NULL, 0, &r);
    CHECK(T("TRACE 405, Allow lists POST/PATCH too"),
          r.status == 405 && has(&r, "\r\nAllow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND, PROPPATCH, MKCOL, "
                                     "COPY, MOVE, LOCK, UNLOCK, OPTIONS\r\n"));
    free(r.buf);
    fetch(s.port, "POST", "/_okdisk/v1/w", "Origin: http://evil.example\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("foreign-Origin POST refused (host or backend)"), r.status == 403);
    free(r.buf);
    fetch(s.port, "PATCH", "/v1/f", "Sec-Fetch-Site: cross-site\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("cross-site PATCH 403"), r.status == 403);
    free(r.buf);
    fetch(s.port, "POST", "/v1/f", "Content-Length: 1\r\nContent-Length: 2\r\n", "xy", 2, &r);
    CHECK(T("POST with two Content-Lengths 400"), r.status == 400);
    free(r.buf);
    fetch(s.port, "MOVE", "/a", "Destination: /b\r\nDestination: /c\r\n", NULL, 0, &r);
    CHECK(T("MOVE with two Destinations 400"), r.status == 400);
    free(r.buf);
    fetch(s.port, "PUT", "/a", "Content-Range: bytes 0-0/2\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK(T("partial PUT (Content-Range) 400"), r.status == 400);
    free(r.buf);
    CHECK(T("refused requests never reached the backend"),
          svc_calls(&s.sv) == c0 + (mode == OK_SERVICE_BROWSER)); /* browser: backend's own Origin 403 */

    /* POST/PATCH reach the backend like PUT (file APIs write with them). */
    snprintf(hdr, sizeof hdr, "Content-Length: %d\r\n", DATA_SIZE);
    fetch(s.port, "POST", "/_okdisk/v1/w?p=a", hdr, g_data, DATA_SIZE, &r);
    CHECK(T("POST Content-Length byte-exact"), echo_ok(&r, 200, "POST", "/_okdisk/v1/w", g_data, DATA_SIZE));
    free(r.buf);
    fetch(s.port, "PATCH", "/v1/f", "Expect: 100-continue\r\nTransfer-Encoding: chunked\r\n",
          "3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n", 20, &r);
    CHECK(T("chunked PATCH + Expect: 100, then byte-exact"),
          r.buf && strncmp(r.buf, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n", 42) == 0 &&
              strstr(r.buf, "\"m\":\"PATCH\",\"p\":\"/v1/f\",\"n\":5,"));
    free(r.buf);
    fetch(s.port, "POST", "/_okdisk/v1/w", "Content-Length: 0\r\n", NULL, 0, &r);
    CHECK(T("empty POST: size 0, fd -1"), echo_ok(&r, 200, "POST", "/_okdisk/v1/w", NULL, 0));
    free(r.buf);
    c0 = svc_calls(&s.sv);
    snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %d\r\n", CAP + 1);
    fetch(s.port, "POST", "/_okdisk/v1/w", hdr, NULL, 0, &r);
    CHECK(T("POST over cap + Expect: 413, no 100, backend not called"),
          r.status == 413 && strncmp(r.buf, "HTTP/1.1 413", 12) == 0 && svc_calls(&s.sv) == c0);
    free(r.buf);

    /* Peer address: from accept(2) only, the same inline and on workers. */
    {
        char peer[32];
        fetch(s.port, "POST", "/v1/f", "X-Forwarded-For: 10.9.8.7\r\nForwarded: for=10.9.8.7\r\nX-Real-IP: 10.9.8.7\r\n"
                                       "Content-Length: 0\r\n", NULL, 0, &r);
        svc_peer(&s.sv, peer, sizeof peer);
        CHECK(T("ok_req_peer_ipv4 is the accepted address, never a header"),
              r.status == 200 && strcmp(peer, LOOP) == 0);
        free(r.buf);
        svc_allow(&s.sv, "127.0.0.2"); /* policy only: nothing binds or dials it */
        c0 = svc_calls(&s.sv);
        fetch(s.port, "GET", "/f.bin", "X-Forwarded-For: 127.0.0.2\r\n", NULL, 0, &r);
        CHECK(T("per-peer policy: other peer refused by the backend"),
              r.status == 403 && svc_calls(&s.sv) == c0 + 1 && strstr(r.body ? r.body : "", "peer"));
        free(r.buf);
        svc_allow(&s.sv, LOOP);
        fetch(s.port, "GET", "/f.bin", NULL, NULL, 0, &r);
        CHECK(T("per-peer policy: allowed peer served"), r.status == 200 && r.body_len == DATA_SIZE);
        free(r.buf);
        svc_allow(&s.sv, NULL);
    }

    /* DAV metadata: 16 reply lines, about 5.6 KB, rendered verbatim. */
    fetch(s.port, "PROPFIND", "/dav/", "Depth: 1\r\nContent-Length: 0\r\n", NULL, 0, &r);
    {
        int lines = 0;
        for (const char *p = r.head; (p = strstr(p, "\r\nX-Meta-")) != NULL; p++) lines++;
        CHECK(T("PROPFIND 207 with 16 DAV/X- lines (> 4 KB head)"),
              r.status == 207 && has(&r, "\r\nDAV: 1, 2\r\n") && has(&r, "\r\nContent-Location: /dav/a%20b/\r\n") &&
                  lines == OK_MAX_RES_HEADERS - 3 && strlen(r.head) > 5000 && has(&r, "Connection: close\r\n") &&
                  r.body_len > 0);
    }
    free(r.buf);

    /* Uploads: Content-Length, chunked, Expect, empty, cap, interruption. */
    snprintf(hdr, sizeof hdr, "Content-Length: %d\r\n", DATA_SIZE);
    fetch(s.port, "PUT", "/up/a.bin", hdr, g_data, DATA_SIZE, &r);
    CHECK(T("PUT Content-Length byte-exact"), echo_ok(&r, 201, "PUT", "/up/a.bin", g_data, DATA_SIZE));
    free(r.buf);
    {
        int fd = lo_connect(s.port);
        char buf[64], line[32];
        ssize_t n;
        snprintf(hdr, sizeof hdr,
                 "PUT /up/c.bin HTTP/1.1\r\nHost: " LOOP ":%u\r\nExpect: 100-continue\r\n"
                 "Transfer-Encoding: chunked\r\n\r\n",
                 s.port);
        send_str(fd, hdr);
        n = recv(fd, buf, 25, MSG_WAITALL);
        CHECK(T("chunked PUT + Expect: 100 Continue first"),
              n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
        for (size_t off = 0, k = 1; off < DATA_SIZE; off += k, k = k * 7 + 3) {
            if (k > DATA_SIZE - off) k = DATA_SIZE - off;
            snprintf(line, sizeof line, "%zx\r\n", k);
            send_str(fd, line);
            send_all(fd, g_data + off, k);
            send_str(fd, "\r\n");
        }
        send_str(fd, "0\r\n\r\n");
        read_resp(fd, &r);
        CHECK(T("chunked PUT byte-exact"), echo_ok(&r, 201, "PUT", "/up/c.bin", g_data, DATA_SIZE));
        free(r.buf);
        close(fd);
    }
    fetch(s.port, "PUT", "/up/e.bin", "Expect: 100-continue\r\nTransfer-Encoding: chunked\r\n", "0\r\n\r\n", 5, &r);
    CHECK(T("empty chunked PUT: size 0, fd -1"),
          r.buf && strncmp(r.buf, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\n", 47) == 0 &&
              strstr(r.buf, "\"n\":0,") && strstr(r.buf, "\"fd\":false,\"good\":true}"));
    free(r.buf);
    fetch(s.port, "PUT", "/up/z.bin", "Expect: 100-continue\r\nContent-Length: 0\r\n", NULL, 0, &r);
    CHECK(T("Content-Length 0 + Expect: no interim reply"),
          r.status == 201 && strncmp(r.buf, "HTTP/1.1 201", 12) == 0);
    free(r.buf);
    c0 = svc_calls(&s.sv);
    snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %d\r\n", CAP + 1);
    fetch(s.port, "PUT", "/up/big", hdr, NULL, 0, &r);
    CHECK(T("Content-Length over cap + Expect: 413 at once, no 100"),
          r.status == 413 && strncmp(r.buf, "HTTP/1.1 413", 12) == 0);
    free(r.buf);
    snprintf(hdr, sizeof hdr, "%x\r\n", CAP + 1);
    fetch(s.port, "PUT", "/up/big", "Transfer-Encoding: chunked\r\n", hdr, strlen(hdr), &r);
    CHECK(T("chunk over cap: 413 from the size line"), r.status == 413);
    free(r.buf);
    {
        int fd = lo_connect(s.port);
        snprintf(hdr, sizeof hdr, "PUT /up/t HTTP/1.1\r\nHost: " LOOP ":%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "%x\r\n", s.port, CAP);
        send_str(fd, hdr);
        send_all(fd, g_data, CAP);
        send_str(fd, "\r\n1\r\n");
        read_resp(fd, &r);
        CHECK(T("cumulative chunked total over cap: 413"), r.status == 413);
        free(r.buf);
        close(fd);
    }
    {
        int fd = lo_connect(s.port);
        snprintf(hdr, sizeof hdr, "PUT /up/t HTTP/1.1\r\nHost: " LOOP ":%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "1000\r\nabc", s.port);
        send_str(fd, hdr);
        shutdown(fd, SHUT_WR);
        read_resp(fd, &r);
        CHECK(T("interrupted chunk (half-close): 400"), r.status == 400);
        free(r.buf);
        close(fd);
    }
    {
        int fd = lo_connect(s.port);
        struct linger lg = { 1, 0 };
        snprintf(hdr, sizeof hdr, "PUT /up/t HTTP/1.1\r\nHost: " LOOP ":%u\r\nTransfer-Encoding: chunked\r\n\r\n"
                                  "10000\r\n", s.port);
        send_str(fd, hdr);
        send_all(fd, g_data, 30000);
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
        close(fd); /* RST mid-chunk */
        fetch(s.port, "OPTIONS", "/", NULL, NULL, 0, &r);
        CHECK(T("reset mid-chunk: server fine"), echo_ok(&r, 200, "OPTIONS", "/", NULL, 0));
        free(r.buf);
    }
    CHECK(T("capped/interrupted uploads never reached the backend"), svc_calls(&s.sv) == c0 + 1);
    CHECK(T("clean stop"), srv_stop(&s) == 0);
#undef T
}

/* The default host is untouched by the new fields. */
static void test_default_unchanged(void)
{
    static const ok_route routes[] = { { "/x", h_dummy } };
    ok_config c;
    server s;
    hres r;
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    c.routes = routes;
    c.route_count = 1;
    c.write_handler = s_handler;
    c.user = &s.sv;
    pthread_mutex_init(&s.sv.mu, NULL);
    if (!(s.app = ok_app_open(&c)) || pthread_create(&s.th, NULL, run_main, &s) != 0) {
        CHECK("default: start", 0);
        return;
    }
    s.port = s.sv.port = ok_app_port(s.app);
    fetch_h(s.port, "GET", "/x", "192.168.1.20:8443", NULL, NULL, 0, &r);
    CHECK("default host: non-loopback Host still 403", r.status == 403);
    free(r.buf);
    fetch(s.port, "GET", "/x", NULL, NULL, 0, &r);
    CHECK("default host: routes still served", r.status == 204);
    free(r.buf);
    fetch(s.port, "POST", "/x", "Content-Length: 1\r\n", "x", 1, &r);
    CHECK("default host: POST still reaches write_handler", echo_ok(&r, 200, "POST", "/x", (const unsigned char *)"x", 1));
    free(r.buf);
    {
        char peer[32];
        svc_peer(&s.sv, peer, sizeof peer);
        CHECK("default host: ok_req_peer_ipv4 is " LOOP, strcmp(peer, LOOP) == 0);
    }
    fetch(s.port, "PUT", "/x", "Origin: http://192.168.1.20:8443\r\nContent-Length: 1\r\n", "x", 1, &r);
    CHECK("default host: LAN Origin still 403", r.status == 403);
    free(r.buf);
    fetch(s.port, "TRACE", "/x", NULL, NULL, 0, &r);
    CHECK("default host: 405 Allow unchanged",
          r.status == 405 && has(&r, "Allow: GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND"));
    free(r.buf);
    CHECK("default host: clean stop", srv_stop(&s) == 0);
}

/* Service listener with max_upload = OK_MAX_UPLOAD (1 TiB on 64-bit):
 * declared >1 GiB PUT gets 100 Continue and cleans spool on disconnect;
 * cap + 1 gets 413 immediately without 100 Continue. */
static void test_service_large_cap(void)
{
    ok_config c;
    server s;
    hres r;
    char hdr[512], buf[64];
    int fd, base, c0;
    ssize_t n;
    const unsigned long long cap = (unsigned long long)OK_MAX_UPLOAD;
    const unsigned long long decl = cap > (2ULL << 30) ? (2ULL << 30) : (64ULL << 20);
    memset(&s, 0, sizeof s);
    memset(&c, 0, sizeof c);
    pthread_mutex_init(&s.sv.mu, NULL);
    c.write_handler = s_handler;
    c.user = &s.sv;
    c.service_listener = OK_SERVICE_FILES;
    c.bind_ipv4 = LOOP;
    c.max_upload = (size_t)OK_MAX_UPLOAD;
    c.timeout_ms = 2000;
    if (!(s.app = ok_app_open(&c)) || pthread_create(&s.th, NULL, run_main, &s) != 0) {
        CHECK("service large cap: start", 0);
        return;
    }
    s.port = s.sv.port = ok_app_port(s.app);
    base = count_fds();
    c0 = svc_calls(&s.sv);
    snprintf(hdr, sizeof hdr, "Expect: 100-continue\r\nContent-Length: %llu\r\n", cap + 1ULL);
    fetch(s.port, "PUT", "/dav/over", hdr, NULL, 0, &r);
    CHECK("service large cap: cap+1 + Expect -> 413 without 100",
          r.status == 413 && strncmp(r.buf, "HTTP/1.1 413 ", 13) == 0);
    free(r.buf);
    fd = lo_connect(s.port);
    snprintf(hdr, sizeof hdr,
             "PUT /dav/big HTTP/1.1\r\nHost: " LOOP ":%u\r\nExpect: 100-continue\r\nContent-Length: %llu\r\n\r\n",
             s.port, decl);
    send_str(fd, hdr);
    n = recv(fd, buf, 25, MSG_WAITALL);
    CHECK("service large cap: >1 GiB PUT + Expect -> 100 Continue",
          n == 25 && memcmp(buf, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0);
    send_all(fd, g_data, 32768);
    shutdown(fd, SHUT_WR);
    read_resp(fd, &r);
    close(fd);
    CHECK("service large cap: truncated >1 GiB PUT -> 400 + cleanup",
          r.status == 400 && svc_calls(&s.sv) == c0 && fds_settle(base, 2000) == base && dir_entries(g_spool) == 0);
    free(r.buf);
    CHECK("service large cap: clean stop", srv_stop(&s) == 0);
}

int main(void)
{
    char tmpl[] = "/tmp/okservice.XXXXXX";
    int base, fd;
    signal(SIGPIPE, SIG_IGN);
    if (!(g_data = malloc(CAP)) || !mkdtemp(tmpl)) { /* CAP > DATA_SIZE: cap tests send CAP bytes */
        perror("setup");
        return 1;
    }
    for (size_t i = 0; i < CAP; i++) g_data[i] = (unsigned char)(i * 131 + (i >> 9));
    snprintf(g_dir, sizeof g_dir, "%s", tmpl);
    snprintf(g_file, sizeof g_file, "%s/f.bin", g_dir);
    snprintf(g_spool, sizeof g_spool, "%s/spool", g_dir);
    if ((fd = open(g_file, O_WRONLY | O_CREAT | O_TRUNC, 0600)) < 0 || write(fd, g_data, DATA_SIZE) != DATA_SIZE ||
        close(fd) != 0 || mkdir(g_spool, 0700) != 0) {
        perror("setup files");
        return 1;
    }
    setenv("TMPDIR", g_spool, 1); /* upload spools; must stay empty */
    base = count_fds();

    test_config();
    test_parse();
    test_live(OK_SERVICE_FILES, NULL, 0);
    test_live(OK_SERVICE_FILES, LOOP, 2);
    test_live(OK_SERVICE_BROWSER, LOOP, 0);
    test_default_unchanged();
    test_service_large_cap();

    CHECK("no fd leaked", fds_settle(base, 2000) == base);
    CHECK("no spool file left behind", dir_entries(g_spool) == 0);
    rmdir(g_spool);
    unlink(g_file);
    rmdir(g_dir);
    free(g_data);
    printf("1..%d\n# %d passed, %d failed\n", g_run, g_run - g_fail, g_fail);
    return g_fail ? 1 : 0;
}
