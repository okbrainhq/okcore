/* Single-threaded poll(2) host: loopback listener, bounded connections,
 * one request per connection, graceful stop.
 *
 * Stop requests travel only through the non-blocking self-pipe wake[]: the
 * writer side (ok_app_stop, signal handler) does nothing but write(2) one
 * byte, and the loop keeps its "stopping" state in locals. There is no
 * shared flag, so no data race between threads and nothing that is not
 * async-signal-safe. A full pipe (EAGAIN) already holds a pending wake. */
#include "ok_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0 /* SIGPIPE is ignored in ok_app_run instead */
#endif

#define HEAD_MAX 1024
#define LINGER_MS 1000
#define LINGER_MAX 65536
#define DRAIN_MS 1000
#define ACCEPT_BURST 64

enum { C_READ = 1, C_WRITE, C_LINGER };

typedef struct conn {
    int fd, state;
    long long deadline;
    size_t in_len, drained;
    size_t out_len, out_off;      /* head (+ copied body) in out[] */
    const unsigned char *body;    /* static asset body, after out[] */
    size_t body_len, body_off;
    char in[OK_MAX_REQUEST];
    char out[HEAD_MAX + OK_MAX_BODY];
} conn;

struct ok_app {
    ok_config cfg;
    unsigned port;
    int lfd;
    int wake[2];           /* self-pipe; any byte in wake[0] means "stop" */
    long long accept_pause; /* after EMFILE etc.: stop polling the listener */
    size_t nconns;
    conn **conns;          /* cfg.max_clients slots */
    struct pollfd *pfd;    /* max_clients + 2 */
    size_t *pmap;          /* pfd index -> conn slot */
    ok_response res;       /* scratch for handlers */
    int sig_installed;
    struct sigaction old_int, old_term;
};

static volatile sig_atomic_t g_sig_fd = -1;
static ok_app *g_sig_app;

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int set_flags(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return -1;
    return fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static int path_ok(const char *p)
{
    if (!p || p[0] != '/') return 0;
    for (; *p; p++)
        if ((unsigned char)*p <= 0x20 || (unsigned char)*p >= 0x7F || *p == '?' || *p == '#')
            return 0;
    return 1;
}

static int config_ok(const ok_config *c)
{
    if (!c || c->port > 65535 || c->max_clients > 1024 || c->timeout_ms > 60000 ||
        (c->route_count && !c->routes) || (c->asset_count && !c->assets))
        return 0;
    for (size_t i = 0; i < c->route_count; i++) {
        if (!path_ok(c->routes[i].path) || !c->routes[i].handler) return 0;
        for (size_t j = 0; j < i; j++)
            if (strcmp(c->routes[i].path, c->routes[j].path) == 0) return 0;
    }
    for (size_t i = 0; i < c->asset_count; i++) {
        const ok_asset *a = &c->assets[i];
        if (!path_ok(a->path) || !ok__header_value_ok(a->mime) || strlen(a->mime) > 200 ||
            (a->size && !a->data))
            return 0;
        for (size_t j = 0; j < i; j++)
            if (strcmp(a->path, c->assets[j].path) == 0) return 0;
    }
    return 1;
}

ok_app *ok_app_open(const ok_config *cfg)
{
    struct sockaddr_in sa;
    socklen_t slen = sizeof sa;
    int one = 1, e;
    ok_app *app;

    if (!config_ok(cfg)) { errno = EINVAL; return NULL; }
    if (!(app = calloc(1, sizeof *app))) return NULL;
    app->cfg = *cfg;
    if (!app->cfg.max_clients) app->cfg.max_clients = OK_DEFAULT_MAX_CLIENTS;
    if (!app->cfg.timeout_ms) app->cfg.timeout_ms = OK_DEFAULT_TIMEOUT_MS;
    app->lfd = app->wake[0] = app->wake[1] = -1;
    app->conns = calloc(app->cfg.max_clients, sizeof *app->conns);
    app->pfd = calloc(app->cfg.max_clients + 2, sizeof *app->pfd);
    app->pmap = calloc(app->cfg.max_clients + 2, sizeof *app->pmap);
    if (!app->conns || !app->pfd || !app->pmap) goto fail;
    if (pipe(app->wake) < 0 || set_flags(app->wake[0]) < 0 || set_flags(app->wake[1]) < 0)
        goto fail;

    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)cfg->port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if ((app->lfd = socket(AF_INET, SOCK_STREAM, 0)) < 0 || set_flags(app->lfd) < 0 ||
        setsockopt(app->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 ||
        bind(app->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(app->lfd, 64) < 0 ||
        getsockname(app->lfd, (struct sockaddr *)&sa, &slen) < 0)
        goto fail;
    app->port = ntohs(sa.sin_port);
    return app;
fail:
    e = errno;
    ok_app_free(app);
    errno = e;
    return NULL;
}

unsigned ok_app_port(const ok_app *app) { return app ? app->port : 0; }

/* Async-signal-safe: write(2) only. EAGAIN means a byte is already pending,
 * which is just as good; other errors cannot happen on a valid pipe. */
static void wake_write(int fd)
{
    int e = errno;
    char b = 1;
    while (write(fd, &b, 1) < 0 && errno == EINTR) {}
    errno = e;
}

/* Loop side: empty the pipe. Returns 1 if a stop byte was pending. */
static int wake_drain(ok_app *app)
{
    char buf[64];
    ssize_t n;
    int seen = 0;
    while ((n = read(app->wake[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0) seen = 1;
    return seen;
}

void ok_app_stop(ok_app *app)
{
    if (app) wake_write(app->wake[1]);
}

static void on_signal(int sig)
{
    int fd = (int)g_sig_fd;
    (void)sig;
    if (fd >= 0) wake_write(fd);
}

int ok_app_stop_on_signals(ok_app *app)
{
    struct sigaction sa;
    if (!app) { errno = EINVAL; return -1; }
    if (g_sig_app) {
        if (g_sig_app == app) return 0;
        errno = EBUSY;
        return -1;
    }
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigfillset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    g_sig_fd = app->wake[1];
    if (sigaction(SIGINT, &sa, &app->old_int) < 0) { g_sig_fd = -1; return -1; }
    if (sigaction(SIGTERM, &sa, &app->old_term) < 0) {
        sigaction(SIGINT, &app->old_int, NULL);
        g_sig_fd = -1;
        return -1;
    }
    g_sig_app = app;
    app->sig_installed = 1;
    return 0;
}

static void conn_close(ok_app *app, size_t i)
{
    close(app->conns[i]->fd);
    free(app->conns[i]);
    app->conns[i] = NULL;
    app->nconns--;
}

void ok_app_free(ok_app *app)
{
    if (!app) return;
    if (app->sig_installed) {
        g_sig_fd = -1;
        sigaction(SIGINT, &app->old_int, NULL);
        sigaction(SIGTERM, &app->old_term, NULL);
        g_sig_app = NULL;
    }
    for (size_t i = 0; app->conns && i < app->cfg.max_clients; i++)
        if (app->conns[i]) conn_close(app, i);
    if (app->lfd >= 0) close(app->lfd);
    if (app->wake[0] >= 0) close(app->wake[0]);
    if (app->wake[1] >= 0) close(app->wake[1]);
    free(app->conns);
    free(app->pfd);
    free(app->pmap);
    free(app);
}

/* ---- responses ---- */

static void reply(ok_app *app, conn *c, int status, const char *mime, const void *body,
                  size_t len, int copy, int head_only, long long now)
{
    const char *extra = status == 405 ? "Allow: GET, HEAD\r\n" : NULL;
    c->out_len = ok__head(c->out, HEAD_MAX, status, mime, len, extra);
    c->out_off = c->body_off = c->body_len = 0;
    c->body = NULL;
    if (!c->out_len) { /* cannot happen with validated mimes; fail safe */
        status = 500;
        len = 0;
        c->out_len = ok__head(c->out, HEAD_MAX, status, "text/plain", 0, NULL);
    }
    if (!head_only && len) {
        if (copy) {
            memcpy(c->out + c->out_len, body, len);
            c->out_len += len;
        } else {
            c->body = body;
            c->body_len = len;
        }
    }
    c->state = C_WRITE;
    c->deadline = now + app->cfg.timeout_ms;
}

static void reply_error(ok_app *app, conn *c, int status, int head_only, long long now)
{
    const char *msg;
    switch (status) {
    case 403: msg = "forbidden"; break;
    case 404: msg = "not found"; break;
    case 405: msg = "method not allowed"; break;
    case 408: msg = "request timeout"; break;
    case 414: msg = "uri too long"; break;
    case 431: msg = "headers too large"; break;
    case 500: msg = "internal error"; break;
    case 505: msg = "http version not supported"; break;
    default: msg = "bad request"; status = 400; break;
    }
    ok_res_error(&app->res, status, msg);
    reply(app, c, status, app->res.mime, app->res.body, app->res.len, 1, head_only, now);
}

static int dispatch(ok_app *app, conn *c, size_t head_len, long long now)
{
    ok_request req;
    const char *path;
    int st;

    memset(&req, 0, sizeof req);
    st = ok__parse_request(c->in, head_len, app->port, &req);
    if (st) { reply_error(app, c, st, req.is_head, now); return 0; }
    for (size_t i = 0; i < app->cfg.route_count; i++) {
        if (strcmp(app->cfg.routes[i].path, req.path) != 0) continue;
        app->res.status = 0;
        app->res.len = 0;
        if (app->cfg.routes[i].handler(&req, &app->res, app->cfg.user) != 0 || !app->res.status)
            reply_error(app, c, 500, req.is_head, now);
        else
            reply(app, c, app->res.status, app->res.mime, app->res.body, app->res.len, 1,
                  req.is_head, now);
        return 1;
    }
    path = strcmp(req.path, "/") == 0 ? "/index.html" : req.path;
    for (size_t i = 0; i < app->cfg.asset_count; i++) {
        const ok_asset *a = &app->cfg.assets[i];
        if (strcmp(a->path, path) == 0) {
            reply(app, c, 200, a->mime, a->data, a->size, 0, req.is_head, now);
            return 0;
        }
    }
    reply_error(app, c, 404, req.is_head, now);
    return 0;
}

/* ---- connection I/O ---- */

/* Errors raised before the head is parsed (bare LF, 414/431, 408) still
 * honour HEAD: no body if the bytes so far start with the HEAD method. */
static int head_method(const conn *c)
{
    return c->in_len >= 5 && memcmp(c->in, "HEAD ", 5) == 0;
}

/* Returns 1 if a route handler ran (it may have called ok_app_stop). */
static int on_read(ok_app *app, conn *c, long long now)
{
    size_t old = c->in_len;
    ssize_t n = recv(c->fd, c->in + c->in_len, sizeof c->in - c->in_len, 0);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        c->state = 0; /* peer gone before a full request */
        return 0;
    }
    if (n < 0) return 0;
    c->in_len += (size_t)n;
    for (size_t i = old ? old - 1 : 0; i < c->in_len; i++) {
        if (c->in[i] == '\0' || (c->in[i] == '\n' && (i == 0 || c->in[i - 1] != '\r'))) {
            reply_error(app, c, 400, head_method(c), now); /* fail fast on bare LF / NUL */
            return 0;
        }
        if (i >= 3 && memcmp(c->in + i - 3, "\r\n\r\n", 4) == 0)
            return dispatch(app, c, i + 1, now);
    }
    if (c->in_len == sizeof c->in)
        reply_error(app, c, memchr(c->in, '\n', c->in_len) ? 431 : 414, head_method(c), now);
    return 0;
}

static void on_write(ok_app *app, conn *c, int stopping, long long now)
{
    for (;;) {
        const char *p;
        size_t left;
        ssize_t n;
        if (c->out_off < c->out_len) p = c->out + c->out_off, left = c->out_len - c->out_off;
        else if (c->body_off < c->body_len)
            p = (const char *)c->body + c->body_off, left = c->body_len - c->body_off;
        else break;
        n = send(c->fd, p, left, SEND_FLAGS);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            c->state = 0;
            return;
        }
        if (c->out_off < c->out_len) c->out_off += (size_t)n;
        else c->body_off += (size_t)n;
    }
    /* Half-close and drain so unread client bytes do not turn into an RST
     * that could destroy the response in flight. */
    shutdown(c->fd, SHUT_WR);
    c->state = stopping ? 0 : C_LINGER;
    c->deadline = now + (app->cfg.timeout_ms < LINGER_MS ? app->cfg.timeout_ms : LINGER_MS);
}

static void on_linger(conn *c)
{
    char buf[4096];
    ssize_t n = recv(c->fd, buf, sizeof buf, 0);
    if (n > 0) c->drained += (size_t)n;
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
        c->drained > LINGER_MAX)
        c->state = 0;
}

static void accept_some(ok_app *app, long long now)
{
    /* Sent before the request is read, so the method is unknown: no body,
     * which is correct for GET and HEAD alike. */
    char busy[HEAD_MAX];
    size_t busy_len = ok__head(busy, sizeof busy, 503, "text/plain; charset=utf-8", 0, NULL);
    for (int k = 0; k < ACCEPT_BURST; k++) {
        size_t i;
        conn *c;
        int fd = accept(app->lfd, NULL, NULL);
        if (fd < 0) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
                app->accept_pause = now + 100; /* avoid spinning on a readable listener */
            return;
        }
        if (set_flags(fd) < 0) { close(fd); continue; }
        if (app->nconns >= app->cfg.max_clients || !(c = malloc(sizeof *c))) {
            ssize_t r = send(fd, busy, busy_len, SEND_FLAGS);
            (void)r;
            close(fd);
            continue;
        }
        for (i = 0; app->conns[i]; i++) {}
        c->fd = fd;
        c->state = C_READ;
        c->deadline = now + app->cfg.timeout_ms;
        c->in_len = c->drained = 0;
        app->conns[i] = c;
        app->nconns++;
    }
}

/* Enter the stopping phase: no more accepts or reads. Only responses already
 * being written survive, for at most DRAIN_MS. */
static void begin_stop(ok_app *app)
{
    close(app->lfd);
    app->lfd = -1;
    for (size_t i = 0; i < app->cfg.max_clients; i++) /* idle/partial and lingering go now */
        if (app->conns[i] && app->conns[i]->state != C_WRITE) conn_close(app, i);
}

int ok_app_run(ok_app *app)
{
    int stopping = 0, e;
    long long drain_until = 0;

    if (!app || app->lfd < 0) { errno = EINVAL; return -1; }
#ifndef MSG_NOSIGNAL
    signal(SIGPIPE, SIG_IGN);
#endif
    for (;;) {
        size_t n = 0, first, max = app->cfg.max_clients;
        long long now = now_ms(), next = -1;
        int rc, timeout;

        if (stopping && (app->nconns == 0 || now >= drain_until)) break;

        /* Expire deadlines. */
        for (size_t i = 0; i < max; i++) {
            conn *c = app->conns[i];
            if (!c || c->deadline > now) continue;
            if (c->state == C_READ && c->in_len > 0 && !stopping)
                reply_error(app, c, 408, head_method(c), now);
            else conn_close(app, i);
        }

        app->pfd[n].fd = app->wake[0];
        app->pfd[n++].events = POLLIN;
        if (!stopping) { /* slot 1 is always the listener (fd -1 = ignored by poll) */
            app->pfd[n].fd = now >= app->accept_pause ? app->lfd : -1;
            app->pfd[n++].events = POLLIN;
            if (now < app->accept_pause) next = app->accept_pause;
        }
        first = n;
        for (size_t i = 0; i < max; i++) {
            conn *c = app->conns[i];
            if (!c) continue;
            app->pmap[n] = i;
            app->pfd[n].fd = c->fd;
            app->pfd[n++].events = c->state == C_WRITE ? POLLOUT : POLLIN;
            if (next < 0 || c->deadline < next) next = c->deadline;
        }
        if (stopping && (next < 0 || drain_until < next)) next = drain_until;
        timeout = next < 0 ? 1000 : next - now > 1000 ? 1000 : next - now < 0 ? 0 : (int)(next - now);

        rc = poll(app->pfd, (nfds_t)n, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            goto fatal;
        }
        now = now_ms();
        /* A stop seen in this batch wins over every other event in it. */
        if (app->pfd[0].revents && wake_drain(app) && !stopping) {
            stopping = 1;
            drain_until = now + DRAIN_MS;
            begin_stop(app);
        }
        for (size_t k = first; k < n; k++) {
            size_t i = app->pmap[k];
            conn *c = app->conns[i];
            if (!app->pfd[k].revents || !c) continue; /* !c: closed by begin_stop */
            if (c->state == C_READ) {
                /* A handler may have called ok_app_stop: honour it before
                 * reading any further connection of this batch. */
                if (on_read(app, c, now) && !stopping && wake_drain(app)) {
                    stopping = 1;
                    drain_until = now + DRAIN_MS;
                    begin_stop(app); /* keeps c: it is now in C_WRITE */
                }
            } else if (c->state == C_WRITE) on_write(app, c, stopping, now);
            else on_linger(c);
            if (c->state == C_WRITE && app->pfd[k].events == POLLIN)
                on_write(app, c, stopping, now); /* try at once; usually completes */
            if (!c->state) conn_close(app, i);
        }
        if (!stopping && app->pfd[1].revents) accept_some(app, now);
    }
    for (size_t i = 0; i < app->cfg.max_clients; i++)
        if (app->conns[i]) conn_close(app, i);
    if (app->lfd >= 0) close(app->lfd);
    app->lfd = -1;
    return 0;
fatal:
    e = errno;
    for (size_t i = 0; i < app->cfg.max_clients; i++)
        if (app->conns[i]) conn_close(app, i);
    if (app->lfd >= 0) close(app->lfd);
    app->lfd = -1;
    errno = e;
    return -1;
}
