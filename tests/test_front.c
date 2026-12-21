/* ok/front.h: the production HTTP/1.1 front and its loopback relay.
 * Everything runs on 127.0.0.1 with ephemeral ports and a temporary
 * directory: front instances in threads, a scripted upstream in this
 * process, raw-socket clients. No external service, no curl.
 *   A  API guards and helpers
 *   B  local responses: send/HEAD/keep-alive/pipelining, bodies (length,
 *      chunked, Expect), streams, files, cookies, header rules, results
 *   C  defensive conformance: malformed and ambiguous requests
 *   D  relay: header policy, framing in both directions, SSE, backpressure,
 *      cancellation, failures, no replay
 *   E  limits, timeouts and bounded concurrency
 *   F  graceful stop, hard cancel, signals, descriptor leaks
 * Prints "ok N - name"; exit status 0 iff all pass. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#include <ok/front.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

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

#define FNV0 1469598103934665603ULL
#define BIG_LOCAL (8u << 20)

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

static uint64_t fnv(uint64_t h, const unsigned char *p, size_t n)
{
    while (n--) {
        h ^= *p++;
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned char pat(size_t i) { return (unsigned char)((i * 131u + (i >> 8) * 17u + 7u) & 0xFF); }

static uint64_t pat_sum(size_t n)
{
    uint64_t h = FNV0;
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char ch = pat(i);
        h = fnv(h, &ch, 1);
    }
    return h;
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

static const char *find(const char *hay, size_t n, const char *needle)
{
    size_t m = strlen(needle), i;
    if (m > n) return NULL;
    for (i = 0; i + m <= n; i++)
        if (!memcmp(hay + i, needle, m)) return hay + i;
    return NULL;
}

/* ---------------------------------------------------------------- client */

typedef struct client {
    int fd;
    char *buf;
    size_t len, cap;
} client;

static int c_open(client *c, unsigned port)
{
    struct sockaddr_in sa;
    int one = 1;
    memset(c, 0, sizeof *c);
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) return -1;
#ifdef SO_NOSIGPIPE
    (void)setsockopt(c->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    (void)setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(c->fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        close(c->fd);
        c->fd = -1;
        return -1;
    }
    c->cap = 1u << 16;
    c->buf = malloc(c->cap);
    return c->buf ? 0 : -1;
}

static void c_close(client *c)
{
    if (c->fd >= 0) close(c->fd);
    free(c->buf);
    c->fd = -1;
    c->buf = NULL;
    c->len = 0;
}

static int c_sendn(client *c, const char *p, size_t n)
{
    long long end = now_ms() + 10000;
    while (n) {
        struct pollfd pf = { c->fd, POLLOUT, 0 };
        ssize_t k;
        if (now_ms() > end || poll(&pf, 1, 1000) < 0) return -1;
        if (!(pf.revents & POLLOUT)) {
            if (pf.revents) return -1;
            continue;
        }
        k = send(c->fd, p, n, TEST_SEND_FLAGS);
        if (k < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -1;
        }
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int c_send(client *c, const char *s) { return c_sendn(c, s, strlen(s)); }

/* > 0 bytes appended, 0 EOF, -1 timeout, -2 reset. */
static int c_more(client *c, long ms)
{
    struct pollfd pf = { c->fd, POLLIN, 0 };
    ssize_t n;
    if (c->len == c->cap) {
        c->cap *= 2;
        c->buf = realloc(c->buf, c->cap);
        if (!c->buf) abort();
    }
    if (poll(&pf, 1, (int)ms) <= 0) return -1;
    n = recv(c->fd, c->buf + c->len, c->cap - c->len, 0);
    if (n < 0) return -2;
    if (n == 0) return 0;
    c->len += (size_t)n;
    return (int)n;
}

static void c_consume(client *c, size_t n)
{
    memmove(c->buf, c->buf + n, c->len - n);
    c->len -= n;
}

/* 1 if the peer closes within ms without sending anything more. */
static int c_eof(client *c, long ms)
{
    size_t before = c->len;
    int rc = c_more(c, ms);
    return (rc == 0 || rc == -2) && c->len == before;
}

typedef struct resp {
    int status, chunked, has_len, complete, eof, discard, trailers;
    size_t clen;
    char *head; /* NUL-terminated head text */
    unsigned char *body;
    size_t body_len;
    uint64_t sum;
} resp;

static void r_free(resp *r)
{
    free(r->head);
    free(r->body);
    memset(r, 0, sizeof *r);
}

/* idx-th value of header `name` in the response head; 1 if present. */
static int r_hdr(const resp *r, const char *name, unsigned idx, char *out, size_t cap)
{
    const char *p = r->head ? strstr(r->head, "\r\n") : NULL;
    size_t nl = strlen(name);
    if (out && cap) out[0] = '\0';
    while (p && p[2]) {
        const char *line = p + 2, *e = strstr(line, "\r\n");
        if (!e || e == line) break;
        if ((size_t)(e - line) > nl && line[nl] == ':' && !strncasecmp(line, name, nl)) {
            if (!idx--) {
                const char *v = line + nl + 1;
                size_t n;
                while (*v == ' ' || *v == '\t') v++;
                n = (size_t)(e - v);
                if (out && cap) {
                    if (n >= cap) n = cap - 1;
                    memcpy(out, v, n);
                    out[n] = '\0';
                }
                return 1;
            }
        }
        p = e;
    }
    return 0;
}

static unsigned r_count(const resp *r, const char *name)
{
    unsigned n = 0;
    while (r_hdr(r, name, n, NULL, 0)) n++;
    return n;
}

static int r_is(const resp *r, const char *name, const char *value)
{
    char v[4096];
    return r_hdr(r, name, 0, v, sizeof v) && !strcmp(v, value);
}

static void r_add(resp *r, const char *p, size_t n)
{
    r->sum = fnv(r->sum, (const unsigned char *)p, n);
    if (!r->discard) {
        r->body = realloc(r->body, r->body_len + n + 1);
        if (!r->body) abort();
        memcpy(r->body + r->body_len, p, n);
        r->body[r->body_len + n] = '\0';
    }
    r->body_len += n;
}

static int c_head(client *c, resp *r, long ms)
{
    int discard = r->discard;
    memset(r, 0, sizeof *r);
    r->discard = discard;
    r->sum = FNV0;
    for (;;) {
        const char *e = find(c->buf, c->len, "\r\n\r\n");
        int rc;
        if (e) {
            size_t hl = (size_t)(e - c->buf) + 4;
            char v[64];
            r->head = malloc(hl + 1);
            if (!r->head) abort();
            memcpy(r->head, c->buf, hl);
            r->head[hl] = '\0';
            c_consume(c, hl);
            if (sscanf(r->head, "HTTP/1.1 %d", &r->status) != 1) return -1;
            if (r_hdr(r, "content-length", 0, v, sizeof v)) {
                r->has_len = 1;
                r->clen = (size_t)strtoull(v, NULL, 10);
            }
            if (r_hdr(r, "transfer-encoding", 0, v, sizeof v)) r->chunked = !strcasecmp(v, "chunked");
            return 0;
        }
        rc = c_more(c, ms);
        if (rc <= 0) {
            r->eof = rc == 0;
            return -1;
        }
    }
}

/* Reads one chunk: > 0 its size, 0 the last chunk (trailers consumed), -1. */
static long c_chunk(client *c, resp *r, long ms)
{
    const char *e;
    size_t size, line;
    int rc;
    while (!(e = find(c->buf, c->len, "\r\n"))) {
        rc = c_more(c, ms);
        if (rc <= 0) {
            r->eof = rc == 0;
            return -1;
        }
    }
    line = (size_t)(e - c->buf);
    if (!line || line > 16) return -1;
    size = (size_t)strtoull(c->buf, NULL, 16);
    c_consume(c, line + 2);
    if (!size) {
        for (;;) {
            while (!(e = find(c->buf, c->len, "\r\n"))) {
                rc = c_more(c, ms);
                if (rc <= 0) {
                    r->eof = rc == 0;
                    return -1;
                }
            }
            line = (size_t)(e - c->buf);
            c_consume(c, line + 2);
            if (!line) return 0;
            r->trailers++;
        }
    }
    while (c->len < size + 2) {
        rc = c_more(c, ms);
        if (rc <= 0) {
            r->eof = rc == 0;
            return -1;
        }
    }
    if (c->buf[size] != '\r' || c->buf[size + 1] != '\n') return -1;
    r_add(r, c->buf, size);
    c_consume(c, size + 2);
    return (long)size;
}

static int c_body(client *c, resp *r, int head_only, long ms)
{
    int rc;
    if (head_only || r->status == 204 || r->status == 304 || r->status < 200) {
        r->complete = 1;
        return 0;
    }
    if (r->chunked) {
        for (;;) {
            long n = c_chunk(c, r, ms);
            if (n < 0) return -1;
            if (n == 0) {
                r->complete = 1;
                return 0;
            }
        }
    }
    if (r->has_len) {
        size_t left = r->clen;
        while (left) {
            size_t take;
            if (!c->len) {
                rc = c_more(c, ms);
                if (rc <= 0) {
                    r->eof = rc == 0;
                    return -1;
                }
            }
            take = c->len < left ? c->len : left;
            r_add(r, c->buf, take);
            c_consume(c, take);
            left -= take;
        }
        r->complete = 1;
        return 0;
    }
    for (;;) {
        if (c->len) {
            r_add(r, c->buf, c->len);
            c->len = 0;
        }
        rc = c_more(c, ms);
        if (rc == 0) {
            r->eof = r->complete = 1;
            return 0;
        }
        if (rc < 0) return -1;
    }
}

/* Head and body. 0 when a head arrived (see r->complete for the body). */
static int c_resp(client *c, resp *r, int head_only, long ms)
{
    if (c_head(c, r, ms) < 0) return -1;
    (void)c_body(c, r, head_only, ms);
    return 0;
}

static int body_is(const resp *r, const char *text)
{
    return r->body_len == strlen(text) && (!r->body_len || !memcmp(r->body, text, r->body_len));
}

static int body_has(const resp *r, const char *text)
{
    return r->body && strstr((const char *)r->body, text) != NULL;
}

/* One request on a fresh connection; *closed (optional): the server closed
 * the connection after the response. Returns the status, or -1. */
static int once(unsigned port, const char *raw, size_t n, resp *r, int *closed)
{
    client c;
    resp tmp;
    int st = -1;
    if (!r) {
        memset(&tmp, 0, sizeof tmp);
        r = &tmp;
    }
    if (closed) *closed = 0;
    if (c_open(&c, port) < 0) return -1;
    if (c_sendn(&c, raw, n ? n : strlen(raw)) == 0 || 1) {
        if (c_resp(&c, r, !strncmp(raw, "HEAD ", 5), 5000) == 0) st = r->status;
        if (closed) *closed = r->eof || c_eof(&c, 3000);
    }
    c_close(&c);
    if (r == &tmp) r_free(&tmp);
    return st;
}

/* ---------------------------------------------------------------- upstream */

static atomic_int g_up_stop, g_up_conns, g_up_hits, g_up_aborted;
static atomic_int g_sse_gate, g_sse_closed, g_hold_closed;
static atomic_llong g_big_sent;
static unsigned g_up_port, g_dead_port;
static int g_up_lfd = -1;
static pthread_t g_up_thread;
static pthread_mutex_t g_up_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_t g_up_threads[2048];
static int g_up_nthreads;

typedef struct ubuf {
    int fd;
    char b[65536];
    size_t pos, len;
} ubuf;

static int u_sendn(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t k = send(fd, p, n, TEST_SEND_FLAGS);
        if (k < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int u_str(int fd, const char *s) { return u_sendn(fd, s, strlen(s)); }

static int u_chunk(int fd, const char *s)
{
    char line[32];
    snprintf(line, sizeof line, "%zx\r\n", strlen(s));
    return u_str(fd, line) || u_str(fd, s) || u_str(fd, "\r\n") ? -1 : 0;
}

static int ub_fill(ubuf *u)
{
    ssize_t n;
    do n = recv(u->fd, u->b, sizeof u->b, 0);
    while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    u->pos = 0;
    u->len = (size_t)n;
    return 0;
}

static int ub_line(ubuf *u, char *out, size_t cap)
{
    size_t n = 0;
    for (;;) {
        char ch;
        if (u->pos == u->len && ub_fill(u) < 0) return -1;
        ch = u->b[u->pos++];
        if (ch == '\n') {
            if (n && out[n - 1] == '\r') n--;
            out[n] = '\0';
            return (int)n;
        }
        if (n + 1 < cap) out[n++] = ch;
    }
}

static long ub_read(ubuf *u, unsigned char *out, size_t n)
{
    size_t take;
    if (u->pos == u->len && ub_fill(u) < 0) return -1;
    take = u->len - u->pos < n ? u->len - u->pos : n;
    memcpy(out, u->b + u->pos, take);
    u->pos += take;
    return (long)take;
}

/* 1 when the peer has closed (or reset) the connection. */
static int u_peer_closed(int fd, int wait_ms)
{
    struct pollfd pf = { fd, POLLIN, 0 };
    char tmp[4096];
    if (poll(&pf, 1, wait_ms) <= 0) return 0;
    return recv(fd, tmp, sizeof tmp, MSG_DONTWAIT) == 0 || (pf.revents & (POLLERR | POLLHUP));
}

/* Reads the request body; 0 with *n / *sum, -1 if it was cut short. */
static int u_body(ubuf *u, long long cl, int chunked, size_t *n, uint64_t *sum)
{
    unsigned char tmp[16384];
    char line[256];
    *n = 0;
    *sum = FNV0;
    if (chunked) {
        for (;;) {
            size_t size;
            if (ub_line(u, line, sizeof line) < 0) return -1;
            size = (size_t)strtoull(line, NULL, 16);
            if (!size) {
                do
                    if (ub_line(u, line, sizeof line) < 0) return -1;
                while (line[0]);
                return 0;
            }
            while (size) {
                long k = ub_read(u, tmp, size < sizeof tmp ? size : sizeof tmp);
                if (k <= 0) return -1;
                *sum = fnv(*sum, tmp, (size_t)k);
                *n += (size_t)k;
                size -= (size_t)k;
            }
            if (ub_line(u, line, sizeof line) != 0) return -1;
        }
    }
    while (cl > 0) {
        long k = ub_read(u, tmp, (size_t)cl < sizeof tmp ? (size_t)cl : sizeof tmp);
        if (k <= 0) return -1;
        *sum = fnv(*sum, tmp, (size_t)k);
        *n += (size_t)k;
        cl -= k;
    }
    return 0;
}

static void *up_conn(void *arg)
{
    ubuf *u = arg;
    int fd = u->fd, chunked = 0, i;
    static const char ok_len[] = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n";
    char head[20000], line[9000], method[16] = "", path[600] = "", out[21000];
    size_t hl = 0;
    long long cl = -1;
    struct timeval tv = { 8, 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif
    for (i = 0;; i++) {
        int n = ub_line(u, line, sizeof line);
        if (n < 0) goto done;
        if (hl + (size_t)n + 2 < sizeof head) {
            memcpy(head + hl, line, (size_t)n);
            memcpy(head + hl + n, "\r\n", 2);
            hl += (size_t)n + 2;
        }
        if (!n) break;
        if (!i) sscanf(line, "%15s %599s", method, path);
        else if (!strncasecmp(line, "content-length:", 15)) cl = atoll(line + 15);
        else if (!strncasecmp(line, "transfer-encoding:", 18)) chunked = strstr(line, "chunked") != NULL;
    }
    head[hl] = '\0';
    atomic_fetch_add(&g_up_hits, 1);

    if (strstr(path, "/echo-head")) {
        snprintf(out, sizeof out, "%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s", ok_len, hl, head);
        u_str(fd, out);
    } else if (!strcmp(path, "/len")) {
        if (!strcmp(method, "HEAD")) u_str(fd, "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nETag: \"e1\"\r\n\r\n");
        else u_str(fd, "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nETag: \"e1\"\r\n\r\nhello upstream");
    } else if (!strcmp(path, "/chunked")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nTrailer: X-Trailer\r\n\r\n");
        u_str(fd, "5\r\nhello\r\n");
        msleep(30);
        u_str(fd, "1\r\n \r\n8\r\nupstream\r\n0\r\nX-Trailer: 1\r\n\r\n");
    } else if (!strcmp(path, "/eof")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\nuntil ");
        msleep(30);
        u_str(fd, "close");
    } else if (!strcmp(path, "/redirect")) {
        u_str(fd, "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/elsewhere\r\nContent-Length: 0\r\n\r\n");
    } else if (!strcmp(path, "/204")) {
        u_str(fd, "HTTP/1.1 204 No Content\r\nX-Up: 204\r\n\r\n");
    } else if (!strcmp(path, "/304")) {
        u_str(fd, "HTTP/1.1 304 Not Modified\r\nETag: \"e1\"\r\n\r\n");
    } else if (!strcmp(path, "/headers")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nSet-Cookie: u1=1; Path=/\r\nConnection: close, X-Up-Hop\r\n"
                  "X-Up-Hop: 1\r\nKeep-Alive: timeout=5\r\nProxy-Authenticate: Basic\r\n"
                  "X-Secret: s\r\nX-Drop: d\r\nX-Rewrite: original\r\nCache-Control: public\r\n"
                  "Set-Cookie: u2=2; Path=/; HttpOnly\r\nX-Keep: \xC3\xA9\r\nUpgrade: h2c\r\n"
                  "Content-Length: 2\r\n\r\nok");
    } else if (!strcmp(path, "/hints")) {
        u_str(fd, "HTTP/1.1 103 Early Hints\r\nLink: </a.css>; rel=preload\r\n\r\n");
        msleep(30);
        u_str(fd, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nfinal");
    } else if (!strcmp(path, "/sse")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                  "Transfer-Encoding: chunked\r\n\r\n");
        u_chunk(fd, "data: 1\n\n");
        for (i = 0; i < 500 && !atomic_load(&g_sse_gate) && !u_peer_closed(fd, 10); i++) {}
        if (u_chunk(fd, "data: 2\n\n") < 0) atomic_store(&g_sse_closed, 1);
        for (i = 0; i < 400 && !atomic_load(&g_sse_closed); i++)
            if (u_peer_closed(fd, 20) || u_chunk(fd, ": hb\n\n") < 0) atomic_store(&g_sse_closed, 1);
    } else if (!strcmp(path, "/hold")) {
        for (i = 0; i < 300; i++)
            if (u_peer_closed(fd, 10)) {
                atomic_store(&g_hold_closed, 1);
                break;
            }
    } else if (!strcmp(path, "/drop")) {
        /* close without a word */
    } else if (!strcmp(path, "/garbage")) {
        u_str(fd, "NOT-HTTP at all\r\n\r\n");
    } else if (!strcmp(path, "/both")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n");
    } else if (!strcmp(path, "/101")) {
        u_str(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n");
    } else if (!strcmp(path, "/barelf")) {
        u_str(fd, "HTTP/1.1 200 OK\nContent-Length: 2\n\nok");
    } else if (!strcmp(path, "/truncate")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n0123456789");
    } else if (!strcmp(path, "/trunc-chunked")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n");
    } else if (!strcmp(path, "/stall-body")) {
        u_str(fd, "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n0123456789");
        for (i = 0; i < 300 && !u_peer_closed(fd, 10); i++) {}
    } else if (!strcmp(path, "/early")) {
        u_str(fd, "HTTP/1.1 403 Forbidden\r\nContent-Length: 7\r\n\r\ndenied\n");
        msleep(300);
        while (ub_fill(u) == 0) {} /* then read the rest off */
    } else if (!strcmp(path, "/upload")) {
        size_t n;
        uint64_t sum;
        if (u_body(u, cl, chunked, &n, &sum) < 0) {
            atomic_fetch_add(&g_up_aborted, 1);
        } else {
            char body[128];
            int bl = snprintf(body, sizeof body, "n=%zu sum=%llx te=%d cl=%lld", n,
                              (unsigned long long)sum, chunked, cl);
            snprintf(out, sizeof out, "%sContent-Length: %d\r\n\r\n%s", ok_len, bl, body);
            u_str(fd, out);
        }
    } else if (!strncmp(path, "/big/", 5)) {
        size_t total = (size_t)strtoull(path + 5, NULL, 10), sent = 0;
        char *blk = malloc(65536);
        snprintf(out, sizeof out, "%sContent-Length: %zu\r\n\r\n", ok_len, total);
        if (blk && u_str(fd, out) == 0)
            while (sent < total) {
                size_t k = total - sent < 65536 ? total - sent : 65536, j;
                for (j = 0; j < k; j++) blk[j] = (char)pat(sent + j);
                if (u_sendn(fd, blk, k) < 0) break;
                sent += k;
                atomic_store(&g_big_sent, (long long)sent);
            }
        free(blk);
    } else {
        u_str(fd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    }
done:
    close(fd);
    free(u);
    return NULL;
}

static void *up_main(void *arg)
{
    (void)arg;
    while (!atomic_load(&g_up_stop)) {
        struct pollfd pf = { g_up_lfd, POLLIN, 0 };
        ubuf *u;
        int fd;
        if (poll(&pf, 1, 50) <= 0) continue;
        fd = accept(g_up_lfd, NULL, NULL);
        if (fd < 0) continue;
        atomic_fetch_add(&g_up_conns, 1);
        u = calloc(1, sizeof *u);
        if (!u) abort();
        u->fd = fd;
        pthread_mutex_lock(&g_up_mu);
        if (g_up_nthreads == (int)(sizeof g_up_threads / sizeof g_up_threads[0]) ||
            pthread_create(&g_up_threads[g_up_nthreads], NULL, up_conn, u) != 0) {
            close(fd);
            free(u);
        } else {
            g_up_nthreads++;
        }
        pthread_mutex_unlock(&g_up_mu);
    }
    return NULL;
}

static int listen_any(unsigned *port)
{
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return -1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 128) < 0 ||
        getsockname(fd, (struct sockaddr *)&sa, &sl) < 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(sa.sin_port);
    return fd;
}

static int up_start(void)
{
    int dead = listen_any(&g_dead_port); /* a port that refuses: bound once, then closed */
    if (dead < 0) return -1;
    close(dead);
    g_up_lfd = listen_any(&g_up_port);
    if (g_up_lfd < 0) return -1;
    return pthread_create(&g_up_thread, NULL, up_main, NULL);
}

static void up_stop(void)
{
    int i;
    atomic_store(&g_up_stop, 1);
    pthread_join(g_up_thread, NULL);
    for (i = 0; i < g_up_nthreads; i++) pthread_join(g_up_threads[i], NULL);
    close(g_up_lfd);
}

/* ---------------------------------------------------------------- front handler */

static atomic_int g_calls, g_gate, g_in_gate, g_cancel_seen, g_late_hdr, g_late_send;
static char g_dir[128];
static unsigned char *g_big;

static unsigned hdr_ms(ok_front_req *req, const char *name)
{
    const char *v = ok_front_req_header(req, name);
    return v ? (unsigned)atoi(v) : 0;
}

static int test_filter(void *user, int status, const char *name, const char **value)
{
    (void)status;
    if (user != (void *)&g_calls) return 0;
    if (!strcasecmp(name, "x-drop")) return 0;
    if (!strcasecmp(name, "x-rewrite")) *value = "rewritten";
    return 1;
}

static int h_local(ok_front_req *req, ok_front_res *res, const char *path)
{
    static _Thread_local char buf[65536];
    size_t n = 0;
    int rc;
    if (!strcmp(path, "/local/hello"))
        return ok_front_res_send(res, 200, "text/plain; charset=utf-8", "hello\n", 6);
    if (!strcmp(path, "/local/method")) {
        const char *m = ok_front_req_method(req);
        return ok_front_res_send(res, 200, "text/plain", m, strlen(m));
    }
    if (!strcmp(path, "/local/info")) {
        const char *nm, *val;
        unsigned i;
        n = (size_t)snprintf(buf, sizeof buf,
                             "method=%s\npath=%s\nquery=%s\ntarget=%s\npeer=%s\nheaders=%u\n"
                             "x-dup=%u\nfirst=%s\nmissing=%s\nlength=%lld\n",
                             ok_front_req_method(req), ok_front_req_path(req), ok_front_req_query(req),
                             ok_front_req_target(req), ok_front_req_peer(req), ok_front_req_headers(req),
                             ok_front_req_header_count(req, "X-Dup"),
                             ok_front_req_header(req, "x-dup") ? ok_front_req_header(req, "x-dup") : "-",
                             ok_front_req_header(req, "x-none") ? "?" : "null",
                             (long long)ok_front_req_body_length(req));
        for (i = 0; ok_front_req_header_at(req, i, &nm, &val) == OK_FRONT_OK && n < sizeof buf - 600; i++)
            n += (size_t)snprintf(buf + n, sizeof buf - n, "h%u:%s=%s\n", i, nm, val);
        return ok_front_res_send(res, 200, "text/plain", buf, n);
    }
    if (!strcmp(path, "/local/echo")) {
        rc = ok_front_req_read_all(req, buf, sizeof buf, &n);
        if (rc) return rc;
        return ok_front_res_send(res, 200, "application/octet-stream", buf, n);
    }
    if (!strcmp(path, "/local/echo-small")) {
        char small[9];
        rc = ok_front_req_read_all(req, small, sizeof small, &n);
        if (rc) return rc;
        return ok_front_res_send(res, 200, "application/octet-stream", small, n);
    }
    if (!strcmp(path, "/local/count")) {
        uint64_t sum = FNV0;
        long k;
        while ((k = ok_front_req_read(req, buf, 8192)) > 0) {
            sum = fnv(sum, (unsigned char *)buf, (size_t)k);
            n += (size_t)k;
        }
        if (k < 0) return (int)k;
        n = (size_t)snprintf(buf, sizeof buf, "n=%zu sum=%llx", n, (unsigned long long)sum);
        return ok_front_res_send(res, 200, "text/plain", buf, n);
    }
    if (!strcmp(path, "/local/stream")) {
        int i;
        rc = ok_front_res_begin(res, 200, "text/event-stream");
        for (i = 0; i < 3 && !rc; i++) rc = ok_front_res_write(res, "data: x\n\n", 9);
        ok_front_res_write(res, "", 0);
        return 0;
    }
    if (!strcmp(path, "/local/late")) {
        ok_front_res_begin(res, 200, "text/plain");
        atomic_store(&g_late_hdr, ok_front_res_header(res, "X-Late", "1"));
        atomic_store(&g_late_send, ok_front_res_send(res, 200, "text/plain", "x", 1));
        ok_front_res_write(res, "done", 4);
        return 500; /* ignored: the response has started */
    }
    if (!strncmp(path, "/local/file/", 12)) {
        char full[512];
        if (!ok_front_path_ok(path + 11)) return 404;
        snprintf(full, sizeof full, "%s%s", g_dir, path + 11);
        ok_front_res_header(res, "Cache-Control", "public, max-age=60");
        return ok_front_res_file(res, 200, "application/octet-stream", full);
    }
    if (!strcmp(path, "/local/cookie")) {
        char a[32], b[8], q[32];
        int r1, r2, r3, r4, r5, e1, e2, e3, e4;
        e1 = ok_front_res_cookie(res, &(ok_front_cookie){ .name = "bad", .value = "a;b" });
        e2 = ok_front_res_cookie(res, &(ok_front_cookie){ .name = "bad name", .value = "x" });
        e3 = ok_front_res_cookie(res, &(ok_front_cookie){ .name = "n", .value = "x",
                                                         .flags = OK_FRONT_COOKIE_SAMESITE_NONE });
        e4 = ok_front_res_cookie(res, &(ok_front_cookie){ .name = "n", .value = "x", .path = "/a;b" });
        ok_front_res_cookie(res, &(ok_front_cookie){ .name = "sid", .value = "abc123", .max_age = 3600,
            .flags = OK_FRONT_COOKIE_HTTP_ONLY | OK_FRONT_COOKIE_SECURE });
        ok_front_res_cookie(res, &(ok_front_cookie){ .name = "pref", .value = "", .path = "/app",
            .domain = "example.test", .max_age = -1, .flags = OK_FRONT_COOKIE_SAMESITE_STRICT });
        ok_front_res_cookie(res, &(ok_front_cookie){ .name = "x", .value = "1",
            .flags = OK_FRONT_COOKIE_SAMESITE_NONE | OK_FRONT_COOKIE_SECURE });
        r1 = ok_front_req_cookie(req, "a", a, sizeof a);
        r2 = ok_front_req_cookie(req, "big", b, sizeof b);
        r3 = ok_front_req_cookie(req, "nope", q, sizeof q);
        r4 = ok_front_req_cookie(req, "q", q, sizeof q);
        r5 = ok_front_req_cookie(req, "dup", b, sizeof b);
        n = (size_t)snprintf(buf, sizeof buf, "e=%d,%d,%d,%d a=%d:%s big=%d nope=%d q=%d:%s dup=%d", e1, e2,
                             e3, e4, r1, a, r2, r3, r4, q, r5);
        return ok_front_res_send(res, 200, "text/plain", buf, n);
    }
    if (!strcmp(path, "/local/badhdr")) {
        char many[OK_FRONT_MAX_RES_HEADER_BYTES];
        int r[12], i;
        memset(many, 'v', sizeof many - 1);
        many[sizeof many - 1] = '\0';
        r[0] = ok_front_res_header(res, "X-Inject", "a\r\nSet-Cookie: evil=1");
        r[1] = ok_front_res_header(res, "X Bad", "v");
        r[2] = ok_front_res_header(res, "Content-Length", "5");
        r[3] = ok_front_res_header(res, "Transfer-Encoding", "chunked");
        r[4] = ok_front_res_header(res, "connection", "keep-alive");
        r[5] = ok_front_res_header(res, "X-Nul", "a\x01" "b");
        r[6] = ok_front_res_header(res, "X-Utf", "caf\xC3\xA9");
        r[7] = ok_front_res_header(res, "X-Huge", many);
        r[8] = ok_front_res_header(res, "", "v");
        r[9] = ok_front_res_header(res, "X-Ok", "fine \t value");
        r[10] = ok_front_res_send(res, 99, "text/plain", "x", 1);
        r[11] = ok_front_res_send(res, 200, "text/plain\r\nX-Evil: 1", "x", 1);
        for (i = 0; i < 12; i++) n += (size_t)snprintf(buf + n, sizeof buf - n, "%d,", r[i]);
        for (i = 0; ok_front_res_header(res, "X-Fill", "1") == OK_FRONT_OK; i++) {}
        n += (size_t)snprintf(buf + n, sizeof buf - n, " fill=%d", i);
        return ok_front_res_send(res, 200, "text/plain", buf, n);
    }
    if (!strcmp(path, "/local/redirect")) {
        rc = ok_front_res_redirect(res, 302, "/a b");
        if (rc != OK_FRONT_E_INVALID) return 500;
        rc = ok_front_res_redirect(res, 200, "/x");
        if (rc != OK_FRONT_E_INVALID) return 500;
        return ok_front_res_redirect(res, 303, "/next?x=1");
    }
    if (!strcmp(path, "/local/none")) return 0;
    if (!strcmp(path, "/local/ret404")) return 404;
    if (!strcmp(path, "/local/ret777")) return 777;
    if (!strcmp(path, "/local/ret503")) {
        ok_front_res_header(res, "Retry-After", "7");
        return 503;
    }
    if (!strcmp(path, "/local/sec")) {
        ok_front_res_header(res, "x-content-type-options", "nosniff");
        return ok_front_res_send(res, 204, NULL, NULL, 0);
    }
    if (!strcmp(path, "/local/gate")) {
        int i;
        atomic_fetch_add(&g_in_gate, 1);
        for (i = 0; i < 2000 && !atomic_load(&g_gate); i++) msleep(5);
        return ok_front_res_send(res, 200, "text/plain", "gate\n", 5);
    }
    if (!strcmp(path, "/local/big"))
        return ok_front_res_send(res, 200, "application/octet-stream", g_big, BIG_LOCAL);
    if (!strcmp(path, "/local/cancel")) {
        int i;
        atomic_fetch_add(&g_in_gate, 1);
        for (i = 0; i < 1000; i++) {
            if (ok_front_req_cancelled(req)) {
                atomic_store(&g_cancel_seen, 1);
                return OK_FRONT_E_CLOSED;
            }
            msleep(5);
        }
        return 500;
    }
    return 404;
}

static int h_relay(ok_front_req *req, ok_front_res *res, const char *path)
{
    static const char *const strip[] = { "x-app-secret*", "x-strip-me", NULL };
    static const char *const hide[] = { "x-secret", NULL };
    ok_front_field set[3] = { { "X-Front-User", "alice" }, { "X-Internal-Token", "s3cret" }, { NULL, NULL } };
    ok_front_upstream up;
    const char *q = ok_front_req_query(req), *slash = strchr(path + 1, '/');
    char target[1200], body[160];
    int rc, n;

    memset(&up, 0, sizeof up);
    snprintf(target, sizeof target, "%s%s%s", slash, *q ? "?" : "", q);
    up.port = (uint16_t)g_up_port;
    up.target = target;
    up.max_body = hdr_ms(req, "X-T-Max-Body");
    up.head_timeout_ms = hdr_ms(req, "X-T-Head-Ms");
    up.idle_timeout_ms = hdr_ms(req, "X-T-Idle-Ms");

    if (!strncmp(path, "/fwd/", 5)) {
        ok_front_res_header(res, "X-Front", "1");
        ok_front_res_header(res, "Cache-Control", "no-store");
        ok_front_res_cookie(res, &(ok_front_cookie){ .name = "f", .value = "1" });
        up.set = set;
        up.n_set = 2;
        up.strip = strip;
        up.hide = hide;
        up.filter = test_filter;
        up.filter_user = &g_calls;
        return ok_front_forward(req, res, &up);
    }
    if (!strncmp(path, "/plain/", 7)) return ok_front_forward(req, res, &up);
    if (!strncmp(path, "/asis/", 6)) { /* the request-target and Host as sent */
        up.target = NULL;
        up.host = "upstream.internal:3000";
        return ok_front_forward(req, res, &up);
    }
    if (!strncmp(path, "/exact/", 7)) {
        set[0].name = "X-Only";
        set[0].value = "1";
        set[1].name = "Cookie";
        set[1].value = ok_front_req_header(req, "cookie") ? ok_front_req_header(req, "cookie") : "none";
        set[2].name = "X-Only";
        set[2].value = "2";
        up.flags = OK_FRONT_UP_EXACT;
        up.set = set;
        up.n_set = 3;
        return ok_front_forward(req, res, &up);
    }
    if (!strncmp(path, "/down/", 6)) { /* the app's "upstream is down" answer */
        ok_front_res_header(res, "X-Before", "1");
        up.port = (uint16_t)g_dead_port;
        rc = ok_front_forward(req, res, &up);
        if (rc == OK_FRONT_E_UPSTREAM_CONNECT && !ok_front_res_started(res)) {
            ok_front_res_header(res, "Retry-After", "1");
            return ok_front_res_send(res, 503, "text/plain", "down\n", 5);
        }
        return 500;
    }
    if (!strncmp(path, "/auto-down/", 11)) {
        up.port = (uint16_t)g_dead_port;
        return ok_front_forward(req, res, &up);
    }
    if (!strncmp(path, "/twice/", 7)) { /* a refused connect may be followed by another upstream */
        up.port = (uint16_t)g_dead_port;
        rc = ok_front_forward(req, res, &up);
        if (rc != OK_FRONT_E_UPSTREAM_CONNECT) return 500;
        up.port = (uint16_t)g_up_port;
        return ok_front_forward(req, res, &up);
    }
    if (!strncmp(path, "/again/", 7)) { /* once sent, never again */
        int rc2, started;
        rc = ok_front_forward(req, res, &up);
        started = ok_front_res_started(res);
        rc2 = ok_front_forward(req, res, &up);
        n = snprintf(body, sizeof body, "rc1=%d started=%d rc2=%d", rc, started, rc2);
        return ok_front_res_send(res, 200, "text/plain", body, (size_t)n);
    }
    if (!strncmp(path, "/readfirst/", 11)) {
        char one;
        long k = ok_front_req_read(req, &one, 1);
        rc = ok_front_forward(req, res, &up);
        n = snprintf(body, sizeof body, "k=%ld rc=%d", k, rc);
        return ok_front_res_send(res, 200, "text/plain", body, (size_t)n);
    }
    if (!strncmp(path, "/badopts/", 9)) {
        int r[8];
        ok_front_upstream bad = up;
        bad.port = 0;
        r[0] = ok_front_forward(req, res, &bad);
        bad = up;
        bad.target = "no-slash";
        r[1] = ok_front_forward(req, res, &bad);
        bad = up;
        bad.host = "evil host\r\nX: 1";
        r[2] = ok_front_forward(req, res, &bad);
        bad = up;
        set[0].name = "X-Evil";
        set[0].value = "a\r\nInjected: 1";
        bad.set = set;
        bad.n_set = 1;
        r[3] = ok_front_forward(req, res, &bad);
        set[0].name = "Transfer-Encoding";
        set[0].value = "chunked";
        r[4] = ok_front_forward(req, res, &bad);
        set[0].name = "Host";
        set[0].value = "other";
        r[5] = ok_front_forward(req, res, &bad);
        set[0].name = "Content-Length";
        set[0].value = "0";
        r[6] = ok_front_forward(req, res, &bad);
        r[7] = ok_front_forward(req, res, NULL);
        n = snprintf(body, sizeof body, "%d,%d,%d,%d,%d,%d,%d,%d", r[0], r[1], r[2], r[3], r[4], r[5],
                     r[6], r[7]);
        return ok_front_res_send(res, 200, "text/plain", body, (size_t)n);
    }
    return 404;
}

static int handler(ok_front_req *req, ok_front_res *res, void *user)
{
    const char *path = ok_front_req_path(req);
    (void)user;
    atomic_fetch_add(&g_calls, 1);
    if (!strncmp(path, "/local/", 7)) return h_local(req, res, path);
    return h_relay(req, res, path);
}

/* ---------------------------------------------------------------- servers */

typedef struct srv {
    ok_front *f;
    pthread_t th;
    unsigned port;
    int rc, started;
} srv;

static void *srv_main(void *arg)
{
    srv *s = arg;
    s->rc = ok_front_run(s->f);
    return NULL;
}

static int srv_start(srv *s, ok_front_config cfg)
{
    memset(s, 0, sizeof *s);
    cfg.handler = handler;
    s->f = ok_front_open(&cfg);
    if (!s->f) return -1;
    s->port = ok_front_port(s->f);
    if (pthread_create(&s->th, NULL, srv_main, s) != 0) return -1;
    s->started = 1;
    return 0;
}

static int srv_join(srv *s)
{
    if (!s->started) return -1;
    pthread_join(s->th, NULL);
    ok_front_free(s->f);
    s->started = 0;
    return s->rc;
}

static int srv_stop(srv *s)
{
    if (s->started) ok_front_stop(s->f);
    return srv_join(s);
}

#define GET(path) "GET " path " HTTP/1.1\r\nHost: t\r\n\r\n"

/* ---------------------------------------------------------------- A: API */

static int noop(ok_front_req *req, ok_front_res *res, void *user)
{
    (void)req;
    (void)user;
    return ok_front_res_send(res, 204, NULL, NULL, 0);
}

static void test_api(void)
{
    ok_front_config cfg;
    ok_front *f;
    memset(&cfg, 0, sizeof cfg);
    errno = 0;
    CHECK("api: open(NULL) is EINVAL", !ok_front_open(NULL) && errno == EINVAL);
    errno = 0;
    CHECK("api: a handler is required", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.handler = noop;
    cfg.bind_ipv4 = "localhost";
    CHECK("api: bind_ipv4 must be numeric", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.bind_ipv4 = NULL;
    cfg.workers = 257;
    CHECK("api: workers cap", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.workers = 0;
    cfg.max_head = 100;
    CHECK("api: max_head floor", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.max_head = 65537;
    CHECK("api: max_head cap", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.max_head = 2048;
    cfg.max_target = 4096;
    CHECK("api: max_target within max_head", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.max_target = 0;
    cfg.max_head = 0;
    cfg.io_timeout_ms = 86400001u;
    CHECK("api: timeout cap", !ok_front_open(&cfg) && errno == EINVAL);
    cfg.io_timeout_ms = 0;
    f = ok_front_open(&cfg);
    CHECK("api: defaults open on an ephemeral loopback port", f && ok_front_port(f) != 0);
    if (f) {
        ok_front_config again = cfg;
        ok_front *g;
        again.port = ok_front_port(f);
        g = ok_front_open(&again);
        CHECK("api: a taken port fails with errno", !g && errno == EADDRINUSE);
        if (g) ok_front_free(g);
        ok_front_stop(f);
        ok_front_stop(f);
        CHECK("api: stop before run makes run return at once", ok_front_run(f) == 0);
        errno = 0;
        CHECK("api: run is once only", ok_front_run(f) == -1 && errno == EINVAL);
        ok_front_free(f);
    }
    ok_front_free(NULL);
    ok_front_stop(NULL);
    CHECK("api: NULL arguments are safe",
          ok_front_port(NULL) == 0 && ok_front_run(NULL) == -1 && ok_front_req_header(NULL, "a") == NULL &&
              ok_front_res_send(NULL, 200, NULL, NULL, 0) == OK_FRONT_E_INVALID &&
              ok_front_forward(NULL, NULL, NULL) == OK_FRONT_E_INVALID && !ok_front_res_started(NULL) &&
              ok_front_req_method(NULL)[0] == '\0' && ok_front_req_cancelled(NULL) == 1);
    CHECK("api: path_ok accepts plain file paths",
          ok_front_path_ok("/a") && ok_front_path_ok("/a/b-c_d.9.js") && ok_front_path_ok("/A/b.c"));
    CHECK("api: path_ok refuses traversal and odd bytes",
          !ok_front_path_ok(NULL) && !ok_front_path_ok("") && !ok_front_path_ok("/") &&
              !ok_front_path_ok("a") && !ok_front_path_ok("/a/") && !ok_front_path_ok("//a") &&
              !ok_front_path_ok("/a//b") && !ok_front_path_ok("/..") && !ok_front_path_ok("/a/../b") &&
              !ok_front_path_ok("/.env") && !ok_front_path_ok("/a/.b") && !ok_front_path_ok("/a%2e") &&
              !ok_front_path_ok("/a b") && !ok_front_path_ok("/a\\b") && !ok_front_path_ok("/a?b"));
    CHECK("api: header revision", OK_FRONT_API == 1);
}

/* ---------------------------------------------------------------- B: local */

static void test_local(unsigned port)
{
    client c;
    resp r = { 0 }, r2 = { 0 };
    char v[512];
    int closed, st;

    /* basics, keep-alive, HEAD */
    CHECK("local: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/local/hello"));
    CHECK("local: GET 200", c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && body_is(&r, "hello\n"));
    CHECK("local: Content-Type and Content-Length",
          r_is(&r, "content-type", "text/plain; charset=utf-8") && r_is(&r, "content-length", "6"));
    CHECK("local: Date is an IMF-fixdate",
          r_hdr(&r, "date", 0, v, sizeof v) && strlen(v) == 29 && !strcmp(v + 25, " GMT") && v[3] == ',');
    CHECK("local: nosniff once, no Connection header on a kept connection",
          r_count(&r, "x-content-type-options") == 1 && r_count(&r, "connection") == 0);
    r_free(&r);
    c_send(&c, "HEAD /local/hello HTTP/1.1\r\nHost: t\r\n\r\n");
    CHECK("local: HEAD keeps Content-Length without a body",
          c_resp(&c, &r, 1, 5000) == 0 && r.status == 200 && r_is(&r, "content-length", "6") && c.len == 0);
    r_free(&r);
    c_send(&c, GET("/local/hello") GET("/local/method"));
    CHECK("local: pipelined requests are answered in order",
          c_resp(&c, &r, 0, 5000) == 0 && body_is(&r, "hello\n") && c_resp(&c, &r2, 0, 5000) == 0 &&
              body_is(&r2, "GET"));
    r_free(&r);
    r_free(&r2);
    c_send(&c, "\r\n\r\n" GET("/local/hello"));
    CHECK("local: empty lines before a request line are ignored",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200);
    r_free(&r);
    c_send(&c, "GET /local/hello HTTP/1.1\r\nHost: t\r\nConnection: close\r\n\r\n");
    CHECK("local: Connection: close is honoured and announced",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && r_is(&r, "connection", "close") &&
              c_eof(&c, 3000));
    r_free(&r);
    c_close(&c);

    /* request data */
    st = once(port,
              "GET /local/info?a=1&b=%20c HTTP/1.1\r\nHost: t\r\nX-Dup: one\r\nX-Other:   padded \t \r\n"
              "x-dup: two\r\nX-Empty:\r\n\r\n",
              0, &r, NULL);
    CHECK("local: method, raw path, raw query, target",
          st == 200 && body_has(&r, "method=GET\npath=/local/info\nquery=a=1&b=%20c\n"
                                    "target=/local/info?a=1&b=%20c\n"));
    CHECK("local: peer is the TCP peer", body_has(&r, "peer=127.0.0.1\n"));
    CHECK("local: header count, repeats, first value, absent is NULL",
          body_has(&r, "headers=5\nx-dup=2\nfirst=one\nmissing=null\nlength=0\n"));
    CHECK("local: every header line in wire order, values trimmed",
          body_has(&r, "h0:Host=t\nh1:X-Dup=one\nh2:X-Other=padded\nh3:x-dup=two\nh4:X-Empty=\n"));
    r_free(&r);
    {
        static const char *const methods[] = { "POST", "PUT", "PATCH", "DELETE", "OPTIONS", "PROPFIND" };
        size_t i;
        int ok = 1;
        for (i = 0; i < sizeof methods / sizeof methods[0]; i++) {
            char raw[128];
            snprintf(raw, sizeof raw, "%s /local/method HTTP/1.1\r\nHost: t\r\n\r\n", methods[i]);
            ok = ok && once(port, raw, 0, &r, NULL) == 200 && body_is(&r, methods[i]);
            r_free(&r);
        }
        CHECK("local: write methods and OPTIONS reach the handler", ok);
    }

    /* bodies */
    st = once(port, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 11\r\n\r\nhello world", 0, &r,
              NULL);
    CHECK("body: Content-Length body is read", st == 200 && body_is(&r, "hello world"));
    r_free(&r);
    st = once(port, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 0\r\n\r\n", 0, &r, NULL);
    CHECK("body: Content-Length 0 is an empty body", st == 200 && r.body_len == 0);
    r_free(&r);
    CHECK("body: chunked connect", c_open(&c, port) == 0);
    c_send(&c, "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: Chunked\r\n\r\n5\r\nhel");
    msleep(30);
    c_send(&c, "lo\r\n1\r\n \r\n");
    msleep(30);
    c_send(&c, "5\r\nworld\r\n0\r\nX-Trailer: dropped\r\n\r\n" GET("/local/method"));
    CHECK("body: chunked body split over packets is decoded, trailers dropped",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && body_is(&r, "hello world"));
    CHECK("body: a request pipelined behind a chunked body is served",
          c_resp(&c, &r2, 0, 5000) == 0 && r2.status == 200 && body_is(&r2, "GET"));
    r_free(&r);
    r_free(&r2);
    c_send(&c, "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n"
               "3\r\nabc\r\n0\r\n\r\n" GET("/local/hello"));
    CHECK("body: chunked body and next request in one packet",
          c_resp(&c, &r, 0, 5000) == 0 && body_is(&r, "abc") && c_resp(&c, &r2, 0, 5000) == 0 &&
              body_is(&r2, "hello\n"));
    r_free(&r);
    r_free(&r2);
    c_send(&c, "POST /local/hello HTTP/1.1\r\nHost: t\r\nContent-Length: 10\r\n\r\n0123456789"
               GET("/local/method"));
    CHECK("body: a short body the handler ignored is skipped, the connection kept",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && r_count(&r, "connection") == 0 &&
              c_resp(&c, &r2, 0, 5000) == 0 && body_is(&r2, "GET"));
    r_free(&r);
    r_free(&r2);
    c_close(&c);
    {
        size_t n = 1000000, i;
        char *raw = malloc(n + 256), exp[64];
        int hl = snprintf(raw, 256, "POST /local/count HTTP/1.1\r\nHost: t\r\nContent-Length: %zu\r\n\r\n", n);
        for (i = 0; i < n; i++) raw[hl + i] = (char)pat(i);
        st = once(port, raw, (size_t)hl + n, &r, NULL);
        snprintf(exp, sizeof exp, "n=%zu sum=%llx", n, (unsigned long long)pat_sum(n));
        CHECK("body: 1 MB streamed through ok_front_req_read intact", st == 200 && body_is(&r, exp));
        r_free(&r);
        free(raw);
    }
    st = once(port, "POST /local/echo-small HTTP/1.1\r\nHost: t\r\nContent-Length: 8\r\n\r\n12345678", 0, &r,
              NULL);
    CHECK("body: read_all takes exactly cap-1 bytes", st == 200 && body_is(&r, "12345678"));
    r_free(&r);
    st = once(port, "POST /local/echo-small HTTP/1.1\r\nHost: t\r\nContent-Length: 9\r\n\r\n123456789", 0, &r,
              NULL);
    CHECK("body: read_all over the per-route cap is 413", st == 413);
    r_free(&r);
    st = once(port,
              "POST /local/echo-small HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n"
              "9\r\n123456789\r\n0\r\n\r\n",
              0, &r, &closed);
    CHECK("body: a chunked body over the cap is 413 and closes", st == 413 && closed);
    r_free(&r);
    {
        int before = atomic_load(&g_calls);
        st = once(port, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 16777217\r\n\r\n", 0, &r,
                  &closed);
        CHECK("body: a Content-Length over max_body is 413 before the handler",
              st == 413 && closed && atomic_load(&g_calls) == before);
        r_free(&r);
    }
    CHECK("expect: connect", c_open(&c, port) == 0);
    c_send(&c, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n");
    CHECK("expect: 100 Continue is sent when the handler reads the body",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 100);
    r_free(&r);
    c_send(&c, "abcde");
    CHECK("expect: then the final response", c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && body_is(&r, "abcde"));
    r_free(&r);
    c_close(&c);
    st = once(port, "POST /local/hello HTTP/1.1\r\nHost: t\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n", 0,
              &r, &closed);
    CHECK("expect: no 100 when the body is not wanted; the connection closes",
          st == 200 && r_is(&r, "connection", "close") && closed);
    r_free(&r);
    CHECK("expect: anything else is 417",
          once(port, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1\r\nExpect: 200-ok\r\n\r\nx", 0,
               NULL, NULL) == 417);

    /* streams */
    st = once(port, GET("/local/stream"), 0, &r, NULL);
    CHECK("stream: chunked on HTTP/1.1",
          st == 200 && r.chunked && r.complete && body_is(&r, "data: x\n\ndata: x\n\ndata: x\n\n") &&
              r_is(&r, "content-type", "text/event-stream") && !r.has_len);
    r_free(&r);
    st = once(port, "GET /local/stream HTTP/1.0\r\n\r\n", 0, &r, NULL);
    CHECK("stream: close-delimited on HTTP/1.0",
          st == 200 && !r.chunked && !r.has_len && r.eof && body_is(&r, "data: x\n\ndata: x\n\ndata: x\n\n") &&
              r_is(&r, "connection", "close"));
    r_free(&r);
    st = once(port, "HEAD /local/stream HTTP/1.1\r\nHost: t\r\n\r\n", 0, &r, NULL);
    CHECK("stream: HEAD gets the head only", st == 200 && r.body_len == 0);
    r_free(&r);
    st = once(port, GET("/local/late"), 0, &r, NULL);
    CHECK("stream: headers and a second response are refused once started",
          st == 200 && body_is(&r, "done") && atomic_load(&g_late_hdr) == OK_FRONT_E_INVALID &&
              atomic_load(&g_late_send) == OK_FRONT_E_INVALID);
    r_free(&r);

    /* files */
    st = once(port, GET("/local/file/big.bin"), 0, &r, NULL);
    CHECK("file: body is the file, with Content-Length and the handler's headers",
          st == 200 && r.has_len && r.clen == 300000 && r.complete && r.sum == pat_sum(300000) &&
              r_is(&r, "cache-control", "public, max-age=60"));
    r_free(&r);
    st = once(port, "HEAD /local/file/big.bin HTTP/1.1\r\nHost: t\r\n\r\n", 0, &r, NULL);
    CHECK("file: HEAD keeps the length", st == 200 && r.clen == 300000 && r.body_len == 0);
    r_free(&r);
    st = once(port, GET("/local/file/empty.txt"), 0, &r, NULL);
    CHECK("file: an empty file is a 200 with length 0", st == 200 && r.has_len && r.clen == 0);
    r_free(&r);
    CHECK("file: missing file is 404", once(port, GET("/local/file/nope.bin"), 0, NULL, NULL) == 404);
    CHECK("file: a directory is 404", once(port, GET("/local/file/sub"), 0, NULL, NULL) == 404);
    CHECK("file: traversal never reaches the file system",
          once(port, GET("/local/file/../secret"), 0, NULL, NULL) == 404 &&
              once(port, GET("/local/file/sub/..%2fbig.bin"), 0, NULL, NULL) == 404);

    /* cookies and response headers */
    st = once(port, "GET /local/cookie HTTP/1.1\r\nHost: t\r\nCookie: a=1; q=\"quoted v\";big=0123456789 ; dup=1; dup=2\r\n\r\n",
              0, &r, NULL);
    CHECK("cookie: three Set-Cookie lines, never merged", st == 200 && r_count(&r, "set-cookie") == 3);
    CHECK("cookie: attributes",
          r_hdr(&r, "set-cookie", 0, v, sizeof v) &&
              !strcmp(v, "sid=abc123; Path=/; Max-Age=3600; HttpOnly; Secure; SameSite=Lax") &&
              r_hdr(&r, "set-cookie", 1, v, sizeof v) &&
              !strcmp(v, "pref=; Path=/app; Domain=example.test; Max-Age=0; SameSite=Strict") &&
              r_hdr(&r, "set-cookie", 2, v, sizeof v) && !strcmp(v, "x=1; Path=/; Secure; SameSite=None"));
    CHECK("cookie: invalid cookies are refused (value, name, SameSite=None without Secure, path)",
          body_has(&r, "e=-1,-1,-1,-1 "));
    CHECK("cookie: request cookies: found, too long, absent, unquoted, duplicate",
          body_has(&r, "a=0:1 big=-2 nope=-9 q=0:quoted v dup=-3"));
    r_free(&r);
    st = once(port, "GET /local/cookie HTTP/1.1\r\nHost: t\r\nCookie: a=1\r\nCookie: a=2\r\n\r\n", 0, &r, NULL);
    CHECK("cookie: two Cookie headers are ambiguous", st == 200 && body_has(&r, "a=-3:"));
    r_free(&r);
    st = once(port, GET("/local/badhdr"), 0, &r, NULL);
    CHECK("header: injection, bad names, framing names, controls, non-ASCII, oversize refused",
          st == 200 && body_has(&r, "-1,-1,-1,-1,-1,-1,-1,-1,-1,0,-1,-1,"));
    CHECK("header: nothing injected reached the wire",
          r_count(&r, "set-cookie") == 0 && r_count(&r, "x-evil") == 0 && r_count(&r, "x-inject") == 0 &&
              r_is(&r, "x-ok", "fine \t value") && !r.chunked);
    CHECK("header: at most OK_FRONT_MAX_RES_HEADERS lines",
          body_has(&r, " fill=63") && r_count(&r, "x-fill") == 63);
    r_free(&r);
    st = once(port, GET("/local/sec"), 0, &r, NULL);
    CHECK("header: the handler's X-Content-Type-Options is sent once; 204 has no length",
          st == 204 && r_count(&r, "x-content-type-options") == 1 && !r.has_len && !r.chunked);
    r_free(&r);
    st = once(port, GET("/local/redirect"), 0, &r, NULL);
    CHECK("redirect: status and Location; bad status and location refused",
          st == 303 && r_is(&r, "location", "/next?x=1") && r_is(&r, "content-length", "0"));
    r_free(&r);

    /* handler results */
    CHECK("result: no response is a 500", once(port, GET("/local/none"), 0, NULL, NULL) == 500);
    CHECK("result: an unknown return value is a 500", once(port, GET("/local/ret777"), 0, NULL, NULL) == 500);
    CHECK("result: unknown path", once(port, GET("/local/unknown"), 0, NULL, NULL) == 404);
    CHECK("result: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/local/ret404") GET("/local/ret503"));
    CHECK("result: a returned status is answered as plain text and keeps the connection",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 404 && body_is(&r, "404 Not Found\n") &&
              r_count(&r, "connection") == 0);
    CHECK("result: headers added before returning a status are sent",
          c_resp(&c, &r2, 0, 5000) == 0 && r2.status == 503 && r_is(&r2, "retry-after", "7"));
    r_free(&r);
    r_free(&r2);
    c_close(&c);
    r.discard = 1;
    st = once(port, GET("/local/big"), 0, &r, NULL);
    CHECK("send: 8 MiB from memory arrives intact",
          st == 200 && r.complete && r.body_len == BIG_LOCAL && r.sum == pat_sum(BIG_LOCAL));
    r_free(&r);
    {
        int i, ok = 1, last_close = 0;
        CHECK("keep-alive: connect", c_open(&c, port) == 0);
        for (i = 0; i < 8 && ok; i++) {
            c_send(&c, GET("/local/hello"));
            ok = c_resp(&c, &r, 0, 5000) == 0 && r.status == 200;
            last_close = r_is(&r, "connection", "close");
            ok = ok && (i < 7 ? !last_close : last_close);
            r_free(&r);
        }
        CHECK("keep-alive: the request limit closes the connection on its last response",
              ok && c_eof(&c, 3000));
        c_close(&c);
    }
}

/* ---------------------------------------------------------------- C: conformance */

static void test_conformance(unsigned port)
{
    static const struct {
        const char *name, *raw;
        size_t len;
        int want;
    } cases[] = {
        { "bare LF line endings", "GET /local/hello HTTP/1.1\nHost: t\n\n", 0, 400 },
        { "bare LF after the request line only", "GET /local/hello HTTP/1.1\nHost: t\r\n\r\n", 0, 400 },
        { "bare CR in a header value", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX: a\rb\r\n\r\n", 0, 400 },
        { "folded header line", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX: a\r\n b\r\n\r\n", 0, 400 },
        { "whitespace before the colon", "GET /local/hello HTTP/1.1\r\nHost : t\r\n\r\n", 0, 400 },
        { "header without a colon", "GET /local/hello HTTP/1.1\r\nHost: t\r\nNoColon\r\n\r\n", 0, 400 },
        { "empty header name", "GET /local/hello HTTP/1.1\r\nHost: t\r\n: v\r\n\r\n", 0, 400 },
        { "space in a header name", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX Y: v\r\n\r\n", 0, 400 },
        { "NUL in a header value", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX: a\0b\r\n\r\n", 46, 400 },
        { "control byte in a header value", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX: a\x01" "b\r\n\r\n", 0, 400 },
        { "DEL in a header value", "GET /local/hello HTTP/1.1\r\nHost: t\r\nX: a\x7f" "b\r\n\r\n", 0, 400 },
        { "lower-case protocol", "GET /local/hello http/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "no version", "GET /local/hello\r\nHost: t\r\n\r\n", 0, 400 },
        { "two spaces in the request line", "GET  /local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "trailing space in the request line", "GET /local/hello HTTP/1.1 \r\nHost: t\r\n\r\n", 0, 400 },
        { "tab as separator", "GET\t/local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "HTTP/2.0", "GET /local/hello HTTP/2.0\r\nHost: t\r\n\r\n", 0, 505 },
        { "HTTP/1.2", "GET /local/hello HTTP/1.2\r\nHost: t\r\n\r\n", 0, 505 },
        { "HTTP/1.9", "GET /local/hello HTTP/1.9\r\nHost: t\r\n\r\n", 0, 505 },
        { "HTTP/2 preface", "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 0, 505 },
        { "HTTP/0.9 style version", "GET /local/hello HTTP/0.9\r\nHost: t\r\n\r\n", 0, 505 },
        { "invalid method bytes", "G(T /local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "method too long", "GETGETGETGETGETGETGETGETGETGETGETX /local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "absolute-form target", "GET http://t/local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "asterisk-form target", "OPTIONS * HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "target without a leading slash", "GET local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "fragment in the target", "GET /local/hello#x HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "non-ASCII byte in the target", "GET /local/h\xC3\xA9llo HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "control byte in the target", "GET /local/he\x01llo HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "missing Host on HTTP/1.1", "GET /local/hello HTTP/1.1\r\n\r\n", 0, 400 },
        { "two Host headers", "GET /local/hello HTTP/1.1\r\nHost: t\r\nHost: t\r\n\r\n", 0, 400 },
        { "empty Host", "GET /local/hello HTTP/1.1\r\nHost:\r\n\r\n", 0, 400 },
        { "Host with a path", "GET /local/hello HTTP/1.1\r\nHost: t/evil\r\n\r\n", 0, 400 },
        { "Host with userinfo", "GET /local/hello HTTP/1.1\r\nHost: a@t\r\n\r\n", 0, 400 },
        { "Host list", "GET /local/hello HTTP/1.1\r\nHost: a, b\r\n\r\n", 0, 400 },
        { "CONNECT", "CONNECT t:443 HTTP/1.1\r\nHost: t\r\n\r\n", 0, 400 },
        { "CONNECT with an origin-form target", "CONNECT /x HTTP/1.1\r\nHost: t\r\n\r\n", 0, 405 },
        { "TRACE", "TRACE /local/hello HTTP/1.1\r\nHost: t\r\n\r\n", 0, 405 },
        /* framing: anything ambiguous is refused, never guessed */
        { "Content-Length with Transfer-Encoding",
          "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n"
          "0\r\n\r\n", 0, 400 },
        { "Transfer-Encoding with Content-Length",
          "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\nContent-Length: 4\r\n\r\n"
          "0\r\n\r\n", 0, 400 },
        { "two equal Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx", 0, 400 },
        { "two different Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nxx", 0, 400 },
        { "Content-Length list", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1, 1\r\n\r\nx", 0, 400 },
        { "signed Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: +1\r\n\r\nx", 0, 400 },
        { "negative Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: -1\r\n\r\n", 0, 400 },
        { "hex Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 0x1\r\n\r\nx", 0, 400 },
        { "empty Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length:\r\n\r\n", 0, 400 },
        { "Content-Length with inner space", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1 0\r\n\r\n", 0, 400 },
        { "overflowing Content-Length", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 99999999999999999999\r\n\r\n", 0, 400 },
        { "Transfer-Encoding gzip", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: gzip\r\n\r\n", 0, 501 },
        { "Transfer-Encoding gzip, chunked", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n", 0, 501 },
        { "Transfer-Encoding chunked twice in one line", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked, chunked\r\n\r\n0\r\n\r\n", 0, 501 },
        { "Transfer-Encoding identity", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: identity\r\n\r\n", 0, 501 },
        { "obfuscated chunked", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: xchunked\r\n\r\n0\r\n\r\n", 0, 501 },
        { "two Transfer-Encoding headers", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 0, 400 },
        { "Transfer-Encoding with space before the colon", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding : chunked\r\n\r\n0\r\n\r\n", 0, 400 },
        { "Transfer-Encoding on HTTP/1.0", "POST /local/echo HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 0, 400 },
        { "chunk size is not hex", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\nxyz\r\n", 0, 400 },
        { "chunk size with 0x", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n0x5\r\nhello\r\n0\r\n\r\n", 0, 400 },
        { "chunk extension", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n5;ext=1\r\nhello\r\n0\r\n\r\n", 0, 400 },
        { "chunk size with trailing space", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n5 \r\nhello\r\n0\r\n\r\n", 0, 400 },
        { "chunk size ended by a bare LF", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n5\nhello\r\n0\r\n\r\n", 0, 400 },
        { "chunk data not followed by CRLF", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhelloXX0\r\n\r\n", 0, 400 },
        { "empty chunk size line", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n\r\n", 0, 400 },
        { "chunk size of 17 hex digits", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n00000000000000005\r\nhello\r\n0\r\n\r\n", 0, 400 },
        { "huge chunk size", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\nffffffffffffffff\r\nx", 0, 413 },
        { "control byte in a trailer", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nX: a\x01\r\n\r\n", 0, 400 },
        { "bare LF ends the trailers", "POST /local/echo HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\n", 0, 400 },
        { "two Expect headers", "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 1\r\nExpect: 100-continue\r\nExpect: 100-continue\r\n\r\nx", 0, 417 },
    };
    size_t i, n;
    int before = atomic_load(&g_calls), all_closed = 1;
    char *raw;
    client c;
    resp r = { 0 };

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char name[160];
        int closed = 0, st = once(port, cases[i].raw, cases[i].len, &r, &closed);
        snprintf(name, sizeof name, "conformance: %s -> %d", cases[i].name, cases[i].want);
        CHECK(name, st == cases[i].want);
        if (!closed || (st >= 400 && !r_is(&r, "connection", "close"))) {
            all_closed = 0;
            printf("#   not closed after: %s\n", cases[i].name);
        }
        r_free(&r);
    }
    CHECK("conformance: every refusal announces and performs a close", all_closed);
    {
        /* Only the framing cases with a well-formed head reach the handler. */
        int calls = atomic_load(&g_calls) - before;
        CHECK("conformance: malformed heads never reach the handler", calls == 11);
    }

    /* limits */
    raw = malloc(200000);
    n = (size_t)snprintf(raw, 200000, "GET /local/hello HTTP/1.1\r\nHost: t\r\n");
    for (i = 0; i < 99; i++) n += (size_t)snprintf(raw + n, 200000 - n, "X-%zu: v\r\n", i);
    n += (size_t)snprintf(raw + n, 200000 - n, "\r\n");
    CHECK("limit: 100 header lines are accepted", once(port, raw, n, NULL, NULL) == 200);
    n -= 2;
    n += (size_t)snprintf(raw + n, 200000 - n, "X-Last: v\r\n\r\n");
    CHECK("limit: 101 header lines are 431", once(port, raw, n, NULL, NULL) == 431);
    n = (size_t)snprintf(raw, 200000, "GET /local/hello HTTP/1.1\r\nHost: t\r\nX-Big: ");
    memset(raw + n, 'a', 17000);
    n += 17000;
    n += (size_t)snprintf(raw + n, 200000 - n, "\r\n\r\n");
    {
        int closed = 0;
        CHECK("limit: a head over max_head is 431 and closes",
              once(port, raw, n, NULL, &closed) == 431 && closed);
    }
    n = (size_t)snprintf(raw, 200000, "GET /local/hello HTTP/1.1\r\nHost: t\r\nX-Big: ");
    memset(raw + n, 'a', 16384 - n - 4);
    n = 16384 - 4;
    memcpy(raw + n, "\r\n\r\n", 4);
    CHECK("limit: a head of exactly max_head is served", once(port, raw, 16384, NULL, NULL) == 200);
    n = (size_t)snprintf(raw, 200000, "GET /local/hello?");
    memset(raw + n, 'q', 8192 - 13);
    n += 8192 - 13;
    n += (size_t)snprintf(raw + n, 200000 - n, " HTTP/1.1\r\nHost: t\r\n\r\n");
    CHECK("limit: a target of exactly max_target is served", once(port, raw, n, NULL, NULL) == 200);
    n = (size_t)snprintf(raw, 200000, "GET /local/hello?");
    memset(raw + n, 'q', 8192 - 12);
    n += 8192 - 12;
    n += (size_t)snprintf(raw + n, 200000 - n, " HTTP/1.1\r\nHost: t\r\n\r\n");
    CHECK("limit: a longer target is 414", once(port, raw, n, NULL, NULL) == 414);
    free(raw);

    /* a refused request ends the connection: nothing behind it is served */
    CHECK("smuggle: connect", c_open(&c, port) == 0);
    before = atomic_load(&g_calls);
    c_send(&c, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 44\r\nTransfer-Encoding: chunked\r\n\r\n"
               "0\r\n\r\nGET /local/hello HTTP/1.1\r\nHost: t\r\n\r\n");
    CHECK("smuggle: CL+TE is refused", c_resp(&c, &r, 0, 5000) == 0 && r.status == 400);
    r_free(&r);
    CHECK("smuggle: the bytes behind it are never parsed as a request",
          c_eof(&c, 3000) && atomic_load(&g_calls) == before);
    c_close(&c);
    CHECK("smuggle: connect", c_open(&c, port) == 0);
    c_send(&c, "GET /local/hello HTTP/1.1\r\nHost: t\r\n\r\nGARBAGE\r\n\r\n" GET("/local/hello"));
    CHECK("pipeline: a good request before a bad one is answered",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200);
    r_free(&r);
    CHECK("pipeline: the bad one gets 400 and ends the connection",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 400 && c_eof(&c, 3000));
    r_free(&r);
    c_close(&c);
    CHECK("http/1.0: no Host needed, response closes",
          once(port, "GET /local/hello HTTP/1.0\r\n\r\n", 0, &r, NULL) == 200 && r_is(&r, "connection", "close"));
    r_free(&r);
    CHECK("obs-text in a header value is accepted as opaque bytes",
          once(port, "GET /local/hello HTTP/1.1\r\nHost: t\r\nX-Name: caf\xC3\xA9\r\n\r\n", 0, NULL, NULL) == 200);
}

/* ---------------------------------------------------------------- D: relay */

static int ihas(const resp *r, const char *text)
{
    size_t n = strlen(text), i;
    if (!r->body) return 0;
    for (i = 0; i + n <= r->body_len; i++)
        if (!strncasecmp((const char *)r->body + i, text, n)) return 1;
    return 0;
}

static int wait_flag(atomic_int *flag, int want, long ms)
{
    long long end = now_ms() + ms;
    while (atomic_load(flag) != want && now_ms() < end) msleep(5);
    return atomic_load(flag) == want;
}

static void test_relay(unsigned port)
{
    client c;
    resp r = { 0 }, r2 = { 0 };
    char v[512], exp[128];
    int st, closed, before;

    /* request header policy */
    st = once(port,
              "GET /fwd/echo-head?x=1 HTTP/1.1\r\nHost: app.example.test\r\nCookie: sid=1\r\n"
              "Accept: text/html\r\nX-Custom: keep\r\nX-Front-User: mallory\r\nX-Internal-Token: guess\r\n"
              "X-Forwarded-For: 6.6.6.6\r\nX-Forwarded-Host: evil\r\nX-Forwarded-Proto: http\r\n"
              "Forwarded: for=6.6.6.6\r\nX-Real-IP: 6.6.6.6\r\n"
              "x-middleware-subrequest: middleware:middleware:middleware\r\nX-Middleware-Invoke: 1\r\n"
              "x-middleware-prefetch: 1\r\nX-Invoke-Path: /admin\r\nX-Matched-Path: /admin\r\n"
              "x-now-route-matches: 1\r\nX-Prerender-Revalidate: token\r\nx-next-revalidate-tag-token: t\r\n"
              "Next-Resume: 1\r\nRSC: 1\r\nNext-Router-State-Tree: %5B%22%22%5D\r\n"
              "Connection: keep-alive, X-Hop\r\nX-Hop: 1\r\nKeep-Alive: timeout=5\r\n"
              "Proxy-Authorization: Basic abc\r\nTE: trailers\r\nUpgrade: websocket\r\n"
              "X-App-Secret-Key: k\r\nX-Strip-Me: 1\r\n\r\n",
              0, &r, NULL);
    CHECK("relay: request line is the handler's target, HTTP/1.1, Connection: close",
          st == 200 && body_has(&r, "GET /echo-head?x=1 HTTP/1.1\r\n") && body_has(&r, "\r\nConnection: close\r\n"));
    CHECK("relay: the client's Host and ordinary headers pass",
          body_has(&r, "\r\nHost: app.example.test\r\n") && body_has(&r, "\r\nCookie: sid=1\r\n") &&
              body_has(&r, "\r\nAccept: text/html\r\n") && body_has(&r, "\r\nX-Custom: keep\r\n"));
    CHECK("relay: server-added headers replace spoofed copies",
          body_has(&r, "\r\nX-Front-User: alice\r\n") && body_has(&r, "\r\nX-Internal-Token: s3cret\r\n") &&
              !ihas(&r, "mallory") && !ihas(&r, "guess"));
    CHECK("relay: forwarding headers from the client are dropped",
          !ihas(&r, "6.6.6.6") && !ihas(&r, "x-forwarded") && !ihas(&r, "forwarded:") && !ihas(&r, "x-real-ip"));
    CHECK("relay: Next.js internal headers are dropped",
          !ihas(&r, "middleware-subrequest") && !ihas(&r, "middleware-invoke") && !ihas(&r, "x-invoke") &&
              !ihas(&r, "matched-path") && !ihas(&r, "route-matches") && !ihas(&r, "prerender") &&
              !ihas(&r, "revalidate-tag") && !ihas(&r, "next-resume"));
    CHECK("relay: Next.js client headers stay",
          body_has(&r, "\r\nx-middleware-prefetch: 1\r\n") && body_has(&r, "\r\nRSC: 1\r\n") &&
              body_has(&r, "\r\nNext-Router-State-Tree: %5B%22%22%5D\r\n"));
    CHECK("relay: hop-by-hop headers and those named by Connection are dropped",
          !ihas(&r, "x-hop") && !ihas(&r, "keep-alive") && !ihas(&r, "proxy-authorization") &&
              !ihas(&r, "\r\nte:") && !ihas(&r, "upgrade"));
    CHECK("relay: the caller's strip list (name and prefix) applies",
          !ihas(&r, "x-app-secret") && !ihas(&r, "x-strip-me"));
    r_free(&r);

    /* the same rules cannot be dodged by writing '_' for '-' */
    st = once(port,
              "GET /fwd/echo-head HTTP/1.1\r\nHost: app.example.test\r\nX_Front_User: mallory\r\n"
              "x-front_user: mallory\r\nX_Internal-Token: guess\r\nX_Forwarded_For: 6.6.6.6\r\n"
              "X-Real_IP: 6.6.6.6\r\nx_middleware_subrequest: middleware\r\nX_Invoke_Path: /admin\r\n"
              "x_middleware_prefetch: 1\r\nX_Strip_Me: 1\r\nX_App_Secret_Key: k\r\nX_Custom_Name: keep\r\n\r\n",
              0, &r, NULL);
    CHECK("relay: '_' spellings of server-added, forwarding, internal and stripped names are dropped",
          st == 200 && body_has(&r, "\r\nX-Front-User: alice\r\n") &&
              body_has(&r, "\r\nX-Internal-Token: s3cret\r\n") && !ihas(&r, "mallory") && !ihas(&r, "guess") &&
              !ihas(&r, "6.6.6.6") && !ihas(&r, "subrequest") && !ihas(&r, "invoke") && !ihas(&r, "prefetch") &&
              !ihas(&r, "strip") && !ihas(&r, "secret_key"));
    CHECK("relay: other names with '_' pass unchanged", body_has(&r, "\r\nX_Custom_Name: keep\r\n"));
    r_free(&r);

    /* response header policy */
    st = once(port, GET("/fwd/headers"), 0, &r, NULL);
    CHECK("relay: upstream Set-Cookie lines stay separate and ordered, the handler's is added",
          st == 200 && r_count(&r, "set-cookie") == 3 && r_hdr(&r, "set-cookie", 0, v, sizeof v) &&
              !strcmp(v, "u1=1; Path=/") && r_hdr(&r, "set-cookie", 1, v, sizeof v) &&
              !strcmp(v, "u2=2; Path=/; HttpOnly") && r_hdr(&r, "set-cookie", 2, v, sizeof v) &&
              !strcmp(v, "f=1; Path=/; SameSite=Lax"));
    CHECK("relay: hop-by-hop response headers are dropped",
          r_count(&r, "x-up-hop") == 0 && r_count(&r, "keep-alive") == 0 && r_count(&r, "upgrade") == 0 &&
              r_count(&r, "proxy-authenticate") == 0 && r_count(&r, "connection") == 0);
    CHECK("relay: hide list and filter drop lines, the filter rewrites one",
          r_count(&r, "x-secret") == 0 && r_count(&r, "x-drop") == 0 && r_is(&r, "x-rewrite", "rewritten"));
    CHECK("relay: the handler's headers are added and win over the upstream's",
          r_is(&r, "x-front", "1") && r_count(&r, "cache-control") == 1 && r_is(&r, "cache-control", "no-store"));
    CHECK("relay: opaque upstream bytes pass, Date is added once, the body is framed by length",
          r_is(&r, "x-keep", "\xC3\xA9") && r_count(&r, "date") == 1 && r_is(&r, "content-length", "2") &&
              body_is(&r, "ok") && r_count(&r, "x-content-type-options") == 0);
    r_free(&r);

    /* response framing */
    st = once(port, GET("/plain/len"), 0, &r, NULL);
    CHECK("relay: fixed-length response", st == 200 && r.has_len && body_is(&r, "hello upstream") &&
                                               r_is(&r, "etag", "\"e1\""));
    r_free(&r);
    st = once(port, GET("/plain/chunked"), 0, &r, NULL);
    CHECK("relay: chunked response is re-chunked, trailers dropped",
          st == 200 && r.chunked && r.complete && body_is(&r, "hello upstream") && r.trailers == 0 &&
              r_count(&r, "trailer") == 0);
    r_free(&r);
    st = once(port, GET("/plain/eof"), 0, &r, NULL);
    CHECK("relay: close-delimited response becomes chunked on HTTP/1.1",
          st == 200 && r.chunked && r.complete && body_is(&r, "until close"));
    r_free(&r);
    st = once(port, "GET /plain/eof HTTP/1.0\r\n\r\n", 0, &r, NULL);
    CHECK("relay: and close-delimited on HTTP/1.0",
          st == 200 && !r.chunked && !r.has_len && r.eof && body_is(&r, "until close"));
    r_free(&r);
    st = once(port, "GET /plain/chunked HTTP/1.0\r\n\r\n", 0, &r, NULL);
    CHECK("relay: chunked upstream to an HTTP/1.0 client is decoded",
          st == 200 && !r.chunked && r.eof && body_is(&r, "hello upstream"));
    r_free(&r);
    st = once(port, "HEAD /plain/len HTTP/1.1\r\nHost: t\r\n\r\n", 0, &r, NULL);
    CHECK("relay: HEAD keeps the upstream Content-Length, no body",
          st == 200 && r.clen == 14 && r.body_len == 0 && r_is(&r, "etag", "\"e1\""));
    r_free(&r);
    st = once(port, GET("/plain/204"), 0, &r, NULL);
    CHECK("relay: 204 has no body and no length", st == 204 && !r.has_len && !r.chunked && r_is(&r, "x-up", "204"));
    r_free(&r);
    st = once(port, GET("/plain/304"), 0, &r, NULL);
    CHECK("relay: 304 has no body", st == 304 && !r.chunked && r_is(&r, "etag", "\"e1\""));
    r_free(&r);
    before = atomic_load(&g_up_conns);
    st = once(port, GET("/plain/redirect"), 0, &r, NULL);
    CHECK("relay: a redirect is relayed, never followed",
          st == 302 && r_is(&r, "location", "http://127.0.0.1:1/elsewhere") &&
              atomic_load(&g_up_conns) == before + 1);
    r_free(&r);
    st = once(port, GET("/plain/hints"), 0, &r, NULL);
    CHECK("relay: interim 1xx responses are dropped", st == 200 && body_is(&r, "final") && r_count(&r, "link") == 0);
    r_free(&r);
    st = once(port, GET("/asis/echo-head?z=9"), 0, &r, NULL);
    CHECK("relay: default target is the request-target as sent; host override",
          st == 200 && body_has(&r, "GET /asis/echo-head?z=9 HTTP/1.1\r\nHost: upstream.internal:3000\r\n"));
    r_free(&r);
    st = once(port,
              "GET /exact/echo-head HTTP/1.1\r\nHost: t\r\nCookie: c=1\r\nX-Custom: no\r\nAuthorization: secret\r\n\r\n",
              0, &r, NULL);
    CHECK("relay: OK_FRONT_UP_EXACT sends only Host, the set list in order, and framing",
          st == 200 && body_is(&r, "GET /echo-head HTTP/1.1\r\nHost: t\r\nX-Only: 1\r\nCookie: c=1\r\n"
                                   "X-Only: 2\r\nConnection: close\r\n\r\n"));
    r_free(&r);

    /* request bodies */
    {
        size_t n = 3u << 20, i, off;
        char *raw = malloc(n + (n / 1000 + 4) * 16 + 512);
        int hl = snprintf(raw, 256, "POST /plain/upload HTTP/1.1\r\nHost: t\r\nContent-Length: %zu\r\n\r\n", n);
        for (i = 0; i < n; i++) raw[hl + i] = (char)pat(i);
        st = once(port, raw, (size_t)hl + n, &r, NULL);
        snprintf(exp, sizeof exp, "n=%zu sum=%llx te=0 cl=%zu", n, (unsigned long long)pat_sum(n), n);
        CHECK("relay: 3 MiB Content-Length body streamed upstream intact", st == 200 && body_is(&r, exp));
        r_free(&r);
        off = (size_t)snprintf(raw, 256, "POST /plain/upload HTTP/1.1\r\nHost: t\r\nTransfer-Encoding: chunked\r\n\r\n");
        for (i = 0; i < n;) {
            size_t k = 1 + (i * 7919u) % 9000, j;
            if (k > n - i) k = n - i;
            off += (size_t)sprintf(raw + off, "%zx\r\n", k);
            for (j = 0; j < k; j++) raw[off + j] = (char)pat(i + j);
            off += k;
            memcpy(raw + off, "\r\n", 2);
            off += 2;
            i += k;
        }
        off += (size_t)sprintf(raw + off, "0\r\n\r\n");
        st = once(port, raw, off, &r, NULL);
        snprintf(exp, sizeof exp, "n=%zu sum=%llx te=1 cl=-1", n, (unsigned long long)pat_sum(n));
        CHECK("relay: chunked body is decoded and re-chunked upstream intact", st == 200 && body_is(&r, exp));
        r_free(&r);
        free(raw);
    }
    st = once(port, "POST /plain/upload HTTP/1.1\r\nHost: t\r\nContent-Length: 0\r\n\r\n", 0, &r, NULL);
    snprintf(exp, sizeof exp, "n=0 sum=%llx te=0 cl=0", (unsigned long long)FNV0);
    CHECK("relay: Content-Length 0 is passed on", st == 200 && body_is(&r, exp));
    r_free(&r);
    st = once(port, GET("/plain/upload"), 0, &r, NULL);
    snprintf(exp, sizeof exp, "n=0 sum=%llx te=0 cl=-1", (unsigned long long)FNV0);
    CHECK("relay: no framing header is invented for a bodiless request", st == 200 && body_is(&r, exp));
    r_free(&r);
    before = atomic_load(&g_up_conns);
    st = once(port, "POST /plain/upload HTTP/1.1\r\nHost: t\r\nX-T-Max-Body: 1000\r\nContent-Length: 2000\r\n\r\n", 0,
              &r, NULL);
    CHECK("relay: a body over the per-call cap is 413 without contacting the upstream",
          st == 413 && atomic_load(&g_up_conns) == before);
    r_free(&r);
    {
        char raw[4096];
        int aborted = atomic_load(&g_up_aborted);
        size_t off = (size_t)snprintf(raw, sizeof raw, "POST /plain/upload HTTP/1.1\r\nHost: t\r\nX-T-Max-Body: 1000\r\n"
                                                       "Transfer-Encoding: chunked\r\n\r\n320\r\n");
        memset(raw + off, 'a', 800);
        off += 800;
        off += (size_t)sprintf(raw + off, "\r\n320\r\n");
        memset(raw + off, 'b', 800);
        off += 800;
        off += (size_t)sprintf(raw + off, "\r\n0\r\n\r\n");
        st = once(port, raw, off, &r, &closed);
        CHECK("relay: a chunked body growing over the cap is 413, the upstream request is aborted once",
              st == 413 && closed && atomic_load(&g_up_conns) == before + 1 &&
                  wait_flag(&g_up_aborted, aborted + 1, 3000));
        r_free(&r);
    }

    /* failures: distinct results, never a second attempt */
    st = once(port, GET("/down/x"), 0, &r, NULL);
    CHECK("relay: refused connect lets the handler answer 503 with headers from before and after",
          st == 503 && body_is(&r, "down\n") && r_is(&r, "x-before", "1") && r_is(&r, "retry-after", "1"));
    r_free(&r);
    CHECK("relay: a returned connect failure is 502", once(port, GET("/auto-down/x"), 0, NULL, NULL) == 502);
    st = once(port, GET("/twice/len"), 0, &r, NULL);
    CHECK("relay: after a refused connect another upstream may be tried", st == 200 && body_is(&r, "hello upstream"));
    r_free(&r);
    {
        static const char *const bad[] = { "/plain/drop", "/plain/garbage", "/plain/both", "/plain/101",
                                           "/plain/barelf" };
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            char raw[128], name[128];
            snprintf(raw, sizeof raw, "GET %s HTTP/1.1\r\nHost: t\r\n\r\n", bad[i]);
            snprintf(name, sizeof name, "relay: %s is 502, sent once", bad[i]);
            before = atomic_load(&g_up_conns);
            st = once(port, raw, 0, NULL, NULL);
            CHECK(name, st == 502 && atomic_load(&g_up_conns) == before + 1);
        }
    }
    before = atomic_load(&g_up_conns);
    atomic_store(&g_hold_closed, 0);
    {
        long long t0 = now_ms();
        st = once(port, "GET /plain/hold HTTP/1.1\r\nHost: t\r\nX-T-Head-Ms: 300\r\n\r\n", 0, NULL, NULL);
        CHECK("relay: no response head in time is 504, sent once, upstream closed",
              st == 504 && now_ms() - t0 < 2500 && atomic_load(&g_up_conns) == before + 1 &&
                  wait_flag(&g_hold_closed, 1, 3000));
    }
    st = once(port, GET("/again/drop"), 0, &r, NULL);
    CHECK("relay: a request that was sent is never sent again", st == 200 && body_is(&r, "rc1=-8 started=0 rc2=-1"));
    r_free(&r);
    st = once(port, "POST /readfirst/upload HTTP/1.1\r\nHost: t\r\nContent-Length: 3\r\n\r\nabc", 0, &r, NULL);
    CHECK("relay: a body the handler started to read cannot be relayed", st == 200 && body_is(&r, "k=1 rc=-1"));
    r_free(&r);
    before = atomic_load(&g_up_conns);
    st = once(port, GET("/badopts/len"), 0, &r, NULL);
    CHECK("relay: invalid options (port, target, host, injected CRLF, framing names) are refused locally",
          st == 200 && body_is(&r, "-1,-1,-1,-1,-1,-1,-1,-1") && atomic_load(&g_up_conns) == before);
    r_free(&r);
    st = once(port, GET("/plain/truncate"), 0, &r, &closed);
    CHECK("relay: an upstream body cut short is visible to the client",
          st == 200 && r.clen == 1000 && !r.complete && r.body_len == 10 && closed);
    r_free(&r);
    st = once(port, GET("/plain/trunc-chunked"), 0, &r, &closed);
    CHECK("relay: a cut chunked body is not terminated", st == 200 && r.chunked && !r.complete && closed);
    r_free(&r);
    {
        long long t0 = now_ms();
        st = once(port, "GET /plain/stall-body HTTP/1.1\r\nHost: t\r\nX-T-Idle-Ms: 300\r\n\r\n", 0, &r, &closed);
        CHECK("relay: a silent upstream mid-body ends the response after the idle time",
              st == 200 && !r.complete && closed && now_ms() - t0 < 2500);
        r_free(&r);
    }

    /* keep-alive and pipelining across relays */
    CHECK("relay: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/plain/len"));
    CHECK("relay: first relayed response keeps the client connection",
          c_resp(&c, &r, 0, 5000) == 0 && r.status == 200 && r_count(&r, "connection") == 0);
    r_free(&r);
    c_send(&c, GET("/plain/chunked") GET("/local/method"));
    CHECK("relay: a pipelined request behind a relay is served afterwards",
          c_resp(&c, &r, 0, 5000) == 0 && body_is(&r, "hello upstream") && c_resp(&c, &r2, 0, 5000) == 0 &&
              body_is(&r2, "GET"));
    r_free(&r);
    r_free(&r2);
    c_close(&c);

    /* SSE: unbuffered, and cancelled when the client leaves */
    atomic_store(&g_sse_gate, 0);
    atomic_store(&g_sse_closed, 0);
    CHECK("sse: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/fwd/sse"));
    CHECK("sse: head", c_head(&c, &r, 5000) == 0 && r.status == 200 && r.chunked &&
                           r_is(&r, "content-type", "text/event-stream"));
    CHECK("sse: the first event arrives while the upstream is still holding the second",
          c_chunk(&c, &r, 3000) == 9 && body_is(&r, "data: 1\n\n") && !atomic_load(&g_sse_gate));
    atomic_store(&g_sse_gate, 1);
    CHECK("sse: the second event follows", c_chunk(&c, &r, 3000) == 9 && body_is(&r, "data: 1\n\ndata: 2\n\n"));
    c_close(&c);
    r_free(&r);
    CHECK("sse: client disconnect closes the upstream connection", wait_flag(&g_sse_closed, 1, 3000));

#ifdef __linux__
    /* the client's FIN is seen even behind unread pipelined bytes (sent once
     * the relay runs, so they stay in the socket); the client only half-closes,
     * so no write to it fails and nothing else ends the relay */
    atomic_store(&g_sse_gate, 0);
    atomic_store(&g_sse_closed, 0);
    CHECK("sse fin: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/fwd/sse"));
    CHECK("sse fin: first event", c_head(&c, &r, 5000) == 0 && r.status == 200 && c_chunk(&c, &r, 3000) == 9);
    c_send(&c, "GET /local/hel");
    atomic_store(&g_sse_gate, 1);
    msleep(150); /* the relay has seen the pipelined bytes by now */
    shutdown(c.fd, SHUT_WR);
    CHECK("sse fin: a FIN behind pipelined bytes closes the upstream connection",
          wait_flag(&g_sse_closed, 1, 3000));
    c_close(&c);
    r_free(&r);
#endif

    /* backpressure: a client that does not read stops the upstream */
    {
        size_t total = 64u << 20;
        long long s1, s2;
        atomic_store(&g_big_sent, 0);
        CHECK("backpressure: connect", c_open(&c, port) == 0);
        c_send(&c, GET("/plain/big/67108864"));
        r.discard = 1;
        CHECK("backpressure: head", c_head(&c, &r, 5000) == 0 && r.status == 200 && r.clen == total);
        msleep(600);
        s1 = atomic_load(&g_big_sent);
        msleep(400);
        s2 = atomic_load(&g_big_sent);
        CHECK("backpressure: the upstream is stalled, bounded by socket buffers",
              s1 == s2 && s2 > 0 && (size_t)s2 < total / 2);
        printf("#   upstream sent %lld of %zu bytes while the client was not reading\n", s2, total);
        (void)c_body(&c, &r, 0, 10000);
        CHECK("backpressure: once the client reads, all 64 MiB arrive intact",
              r.complete && r.body_len == total && r.sum == pat_sum(total));
        r_free(&r);
        c_close(&c);
    }

    /* an upstream that answers before the body is sent */
    {
        size_t n = 8u << 20, sent = 0, hl;
        char *raw = calloc(1, n + 256);
        int got = 0;
        hl = (size_t)snprintf(raw, 256, "POST /plain/early HTTP/1.1\r\nHost: t\r\nContent-Length: %zu\r\n\r\n", n);
        CHECK("early: connect", c_open(&c, port) == 0);
        (void)fcntl(c.fd, F_SETFL, fcntl(c.fd, F_GETFL) | O_NONBLOCK);
        while (sent < hl + n && !got) {
            struct pollfd pf = { c.fd, POLLIN | POLLOUT, 0 };
            if (poll(&pf, 1, 5000) <= 0) break;
            if (pf.revents & POLLIN) got = 1;
            else if (pf.revents & POLLOUT) {
                ssize_t k = send(c.fd, raw + sent, hl + n - sent < 65536 ? hl + n - sent : 65536, TEST_SEND_FLAGS);
                if (k < 0 && errno != EAGAIN) break;
                if (k > 0) sent += (size_t)k;
            } else break;
        }
        CHECK("early: the upstream's answer is relayed although the body was not finished",
              c_resp(&c, &r, 0, 5000) == 0 && r.status == 403 && body_is(&r, "denied\n") &&
                  r_is(&r, "connection", "close"));
        printf("#   client had sent %zu of %zu bytes\n", sent, hl + n);
        r_free(&r);
        c_close(&c);
        free(raw);
    }

    /* cancellation seen by a local handler */
    atomic_store(&g_cancel_seen, 0);
    atomic_store(&g_in_gate, 0);
    CHECK("cancel: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/local/cancel"));
    CHECK("cancel: handler running", wait_flag(&g_in_gate, 1, 3000));
    c_close(&c);
    CHECK("cancel: ok_front_req_cancelled reports the client disconnect", wait_flag(&g_cancel_seen, 1, 3000));
#ifdef __linux__
    atomic_store(&g_cancel_seen, 0);
    atomic_store(&g_in_gate, 0);
    CHECK("cancel fin: connect", c_open(&c, port) == 0);
    c_send(&c, GET("/local/cancel"));
    CHECK("cancel fin: handler running", wait_flag(&g_in_gate, 1, 3000));
    c_send(&c, "GET /local/hel"); /* stays unread in the socket */
    msleep(50);
    CHECK("cancel fin: pipelined bytes alone do not cancel", !atomic_load(&g_cancel_seen));
    shutdown(c.fd, SHUT_WR);
    CHECK("cancel fin: a FIN behind pipelined bytes is reported too", wait_flag(&g_cancel_seen, 1, 3000));
    c_close(&c);
#endif
}

/* ---------------------------------------------------------------- E: limits */

static void test_limits(void)
{
    static const char *const hosts[] = { "app.example.test", "app.example.test:8443", NULL };
    srv s;
    client c[8];
    resp r = { 0 };
    int i, st, closed, ok;
    long long t0;

    CHECK("limits: start", srv_start(&s, (ok_front_config){ .workers = 2, .queue = 1, .max_conns = 8,
                                                             .head_timeout_ms = 400, .idle_timeout_ms = 400,
                                                             .io_timeout_ms = 500, .drain_ms = 300 }) == 0);
    CHECK("timeout: connect", c_open(&c[0], s.port) == 0);
    t0 = now_ms();
    c_send(&c[0], "GET /local/hello HTTP/1.1\r\nHo");
    CHECK("timeout: an unfinished head gets 408 and a close",
          c_resp(&c[0], &r, 0, 3000) == 0 && r.status == 408 && r_is(&r, "connection", "close") &&
              c_eof(&c[0], 3000) && now_ms() - t0 >= 350);
    r_free(&r);
    c_close(&c[0]);
    CHECK("timeout: connect", c_open(&c[0], s.port) == 0);
    t0 = now_ms();
    CHECK("timeout: a silent connection is closed without a response",
          c_eof(&c[0], 3000) && now_ms() - t0 >= 350);
    c_close(&c[0]);
    CHECK("timeout: connect", c_open(&c[0], s.port) == 0);
    c_send(&c[0], GET("/local/hello"));
    CHECK("timeout: keep-alive response", c_resp(&c[0], &r, 0, 3000) == 0 && r.status == 200);
    r_free(&r);
    CHECK("timeout: an idle kept connection is closed", c_eof(&c[0], 3000));
    c_close(&c[0]);
    t0 = now_ms();
    st = once(s.port, "POST /local/echo HTTP/1.1\r\nHost: t\r\nContent-Length: 100\r\n\r\n0123456789", 0, &r, &closed);
    CHECK("timeout: a stalled body is 408 after the I/O timeout", st == 408 && closed && now_ms() - t0 >= 450);
    r_free(&r);

    /* workers 2, queue 1 */
    atomic_store(&g_gate, 0);
    atomic_store(&g_in_gate, 0);
    for (i = 0; i < 7; i++) c[i].fd = -1;
    ok = c_open(&c[0], s.port) == 0 && c_open(&c[1], s.port) == 0;
    c_send(&c[0], GET("/local/gate"));
    c_send(&c[1], GET("/local/gate"));
    CHECK("bound: both workers busy", ok && wait_flag(&g_in_gate, 2, 3000));
    ok = c_open(&c[2], s.port) == 0;
    c_send(&c[2], GET("/local/gate"));
    msleep(150);
    st = once(s.port, GET("/local/hello"), 0, &r, &closed);
    CHECK("bound: with the queue full the next request gets 503 and Retry-After at once",
          ok && st == 503 && r_is(&r, "retry-after", "1") && closed);
    r_free(&r);
    ok = 1;
    for (i = 3; i < 7; i++) ok = ok && c_open(&c[i], s.port) == 0;
    msleep(100);
    CHECK("bound: waiting requests are held, not answered early", ok && atomic_load(&g_in_gate) == 2 && c[2].len == 0);
    atomic_store(&g_gate, 1);
    ok = 1;
    for (i = 0; i < 3; i++) {
        ok = ok && c_resp(&c[i], &r, 0, 5000) == 0 && r.status == 200 && body_is(&r, "gate\n");
        r_free(&r);
    }
    CHECK("bound: the two in flight and the queued one complete", ok && atomic_load(&g_in_gate) == 3);
    for (i = 0; i < 7; i++) c_close(&c[i]);
    CHECK("limits: stop", srv_stop(&s) == 0);

    /* max_conns 4: idle connections are evicted, busy ones are not */
    CHECK("conns: start", srv_start(&s, (ok_front_config){ .workers = 2, .max_conns = 4,
                                                            .idle_timeout_ms = 5000 }) == 0);
    ok = 1;
    for (i = 0; i < 4; i++) {
        ok = ok && c_open(&c[i], s.port) == 0;
        msleep(30);
    }
    ok = ok && c_open(&c[4], s.port) == 0;
    c_send(&c[4], GET("/local/hello"));
    CHECK("conns: a new connection is served by evicting the longest-idle one",
          ok && c_resp(&c[4], &r, 0, 3000) == 0 && r.status == 200 && c_eof(&c[0], 2000));
    r_free(&r);
    for (i = 1; i < 5; i++) c_send(&c[i], "GET /local/hello HTTP/1.1\r\n");
    msleep(100);
    ok = c_open(&c[5], s.port) == 0;
    CHECK("conns: with every connection busy a further one is closed at accept",
          ok && c_eof(&c[5], 2000) && c[5].len == 0);
    for (i = 1; i < 5; i++) c_send(&c[i], "Host: t\r\n\r\n");
    ok = 1;
    for (i = 1; i < 5; i++) {
        ok = ok && c_resp(&c[i], &r, 0, 3000) == 0 && r.status == 200;
        r_free(&r);
    }
    CHECK("conns: the busy ones are still served", ok);
    for (i = 0; i < 6; i++) c_close(&c[i]);
    CHECK("conns: stop", srv_stop(&s) == 0);

    /* 2 workers, 40 idle connections: idle ones cost no worker */
    CHECK("idle: start", srv_start(&s, (ok_front_config){ .workers = 2, .idle_timeout_ms = 5000 }) == 0);
    {
        client idle[40];
        ok = 1;
        for (i = 0; i < 40; i++) ok = ok && c_open(&idle[i], s.port) == 0;
        for (i = 0; i < 20; i++) c_send(&idle[i], "GET /local/hello HTTP/1.1\r\nHost");
        t0 = now_ms();
        st = once(s.port, GET("/local/hello"), 0, NULL, NULL);
        CHECK("idle: 40 silent or slow connections do not delay a request on 2 workers",
              ok && st == 200 && now_ms() - t0 < 1000);
        for (i = 0; i < 40; i++) c_close(&idle[i]);
    }
    CHECK("idle: stop", srv_stop(&s) == 0);

    /* Host allow list */
    CHECK("hosts: start", srv_start(&s, (ok_front_config){ .workers = 2, .hosts = hosts }) == 0);
    CHECK("hosts: listed host, any case",
          once(s.port, "GET /local/hello HTTP/1.1\r\nHost: APP.example.test\r\n\r\n", 0, NULL, NULL) == 200);
    CHECK("hosts: listed host with port",
          once(s.port, "GET /local/hello HTTP/1.1\r\nHost: app.example.test:8443\r\n\r\n", 0, NULL, NULL) == 200);
    CHECK("hosts: another host is 421",
          once(s.port, "GET /local/hello HTTP/1.1\r\nHost: evil.test\r\n\r\n", 0, NULL, NULL) == 421);
    CHECK("hosts: another port is 421",
          once(s.port, "GET /local/hello HTTP/1.1\r\nHost: app.example.test:1\r\n\r\n", 0, NULL, NULL) == 421);
    CHECK("hosts: HTTP/1.0 without Host is 421",
          once(s.port, "GET /local/hello HTTP/1.0\r\n\r\n", 0, NULL, NULL) == 421);
    CHECK("hosts: stop", srv_stop(&s) == 0);
}

/* ---------------------------------------------------------------- F: stop */

static void test_stop(void)
{
    srv s, s2;
    client c1, c2, c3;
    resp r = { 0 };
    struct sigaction sa;
    long long t0;
    int rc;

    /* graceful */
    CHECK("stop: start", srv_start(&s, (ok_front_config){ .workers = 2, .drain_ms = 5000 }) == 0);
    atomic_store(&g_gate, 0);
    atomic_store(&g_in_gate, 0);
    CHECK("stop: connect", c_open(&c1, s.port) == 0 && c_open(&c2, s.port) == 0);
    c_send(&c2, GET("/local/hello"));
    CHECK("stop: idle kept connection", c_resp(&c2, &r, 0, 3000) == 0 && r.status == 200);
    r_free(&r);
    c_send(&c1, GET("/local/gate"));
    CHECK("stop: request in flight", wait_flag(&g_in_gate, 1, 3000));
    t0 = now_ms();
    ok_front_stop(s.f);
    CHECK("stop: idle connections are closed", c_eof(&c2, 2000));
    msleep(100);
    CHECK("stop: new connections are refused", c_open(&c3, s.port) != 0);
    c_close(&c3);
    atomic_store(&g_gate, 1);
    CHECK("stop: the request in flight completes and announces close",
          c_resp(&c1, &r, 0, 3000) == 0 && r.status == 200 && body_is(&r, "gate\n") &&
              r_is(&r, "connection", "close"));
    r_free(&r);
    c_close(&c1);
    c_close(&c2);
    rc = srv_join(&s);
    CHECK("stop: run returns 0 well before the drain time", rc == 0 && now_ms() - t0 < 3000);

    /* drain time over: requests in flight are cancelled */
    CHECK("cancel: start", srv_start(&s, (ok_front_config){ .workers = 4, .drain_ms = 300 }) == 0);
    atomic_store(&g_sse_gate, 0);
    atomic_store(&g_sse_closed, 0);
    atomic_store(&g_cancel_seen, 0);
    atomic_store(&g_in_gate, 0);
    CHECK("cancel: connect", c_open(&c1, s.port) == 0 && c_open(&c2, s.port) == 0);
    c_send(&c1, GET("/fwd/sse"));
    CHECK("cancel: stream running", c_head(&c1, &r, 3000) == 0 && c_chunk(&c1, &r, 3000) == 9);
    c_send(&c2, GET("/local/cancel"));
    CHECK("cancel: handler running", wait_flag(&g_in_gate, 1, 3000));
    t0 = now_ms();
    ok_front_stop(s.f);
    CHECK("cancel: the stream is cut without a terminating chunk",
          c_chunk(&c1, &r, 3000) == -1 && r.eof && now_ms() - t0 >= 250);
    r_free(&r);
    CHECK("cancel: the upstream connection is closed", wait_flag(&g_sse_closed, 1, 3000));
    CHECK("cancel: a polling handler sees ok_front_req_cancelled", wait_flag(&g_cancel_seen, 1, 3000));
    rc = srv_join(&s);
    CHECK("cancel: run returns 0 soon after the drain time", rc == 0 && now_ms() - t0 < 2500);
    c_close(&c1);
    c_close(&c2);
    atomic_store(&g_sse_gate, 1);

    /* signals */
    CHECK("signal: start", srv_start(&s, (ok_front_config){ .workers = 1 }) == 0 &&
                               srv_start(&s2, (ok_front_config){ .workers = 1 }) == 0);
    CHECK("signal: install", ok_front_stop_on_signals(s.f) == 0 && ok_front_stop_on_signals(s.f) == 0);
    errno = 0;
    CHECK("signal: one front per process", ok_front_stop_on_signals(s2.f) == -1 && errno == EBUSY);
    CHECK("signal: served before", once(s.port, GET("/local/hello"), 0, NULL, NULL) == 200);
    kill(getpid(), SIGTERM);
    CHECK("signal: SIGTERM stops the front", srv_join(&s) == 0);
    CHECK("signal: the other front is unaffected", once(s2.port, GET("/local/hello"), 0, NULL, NULL) == 200);
    CHECK("signal: handlers are restored by ok_front_free",
          sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL && sigaction(SIGINT, NULL, &sa) == 0 &&
              sa.sa_handler == SIG_DFL);
    CHECK("signal: stop the other", srv_stop(&s2) == 0);
}

int main(void)
{
    srv s1;
    char path[256];
    int fds0 = count_fds(), fds1, i;
    FILE *fp;

    snprintf(g_dir, sizeof g_dir, "%s/okfront.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(g_dir)) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(path, sizeof path, "%s/big.bin", g_dir);
    fp = fopen(path, "wb");
    for (i = 0; fp && i < 300000; i++) fputc(pat((size_t)i), fp);
    if (fp) fclose(fp);
    snprintf(path, sizeof path, "%s/empty.txt", g_dir);
    fp = fopen(path, "wb");
    if (fp) fclose(fp);
    snprintf(path, sizeof path, "%s/sub", g_dir);
    mkdir(path, 0700);
    g_big = malloc(BIG_LOCAL);
    if (!g_big || up_start() != 0) return 2;
    for (i = 0; i < (int)BIG_LOCAL; i++) g_big[i] = pat((size_t)i);

    test_api();
    CHECK("main: start", srv_start(&s1, (ok_front_config){ .workers = 8, .max_body = 16u << 20,
                                                            .io_timeout_ms = 3000, .keepalive_requests = 8 }) == 0);
    test_local(s1.port);
    test_conformance(s1.port);
    test_relay(s1.port);
    CHECK("main: stop", srv_stop(&s1) == 0);
    test_limits();
    test_stop();

    up_stop();
    free(g_big);
    snprintf(path, sizeof path, "%s/big.bin", g_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/empty.txt", g_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/sub", g_dir);
    rmdir(path);
    rmdir(g_dir);
    for (i = 0; i < 100 && (fds1 = count_fds()) != fds0; i++) msleep(10);
    CHECK("main: no descriptor leaked", fds1 == fds0);
    printf("# %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
