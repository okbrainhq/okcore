/* poll(2) host: loopback listener, bounded connections, one request per
 * connection, graceful stop. All sockets and connection state belong to the
 * thread running ok_app_run. Optional worker threads (cfg.workers) only run
 * route/fallback handlers on self-contained jobs: a job carries a copy of the
 * request and its own ok_response, travels main -> queue -> worker -> done
 * list -> main under qmu, and the done pipe wakes the poll loop. Workers
 * never touch connections; a finished job whose connection is gone is freed.
 *
 * Stop requests travel only through the non-blocking self-pipe wake[]: the
 * writer side (ok_app_stop, signal handler) does nothing but write(2) one
 * byte, and the loop keeps its "stopping" state in locals. There is no
 * shared flag, so no data race between threads and nothing that is not
 * async-signal-safe. A full pipe (EAGAIN) already holds a pending wake. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* accept4: atomic close-on-exec while handlers may fork */
#endif
#include "ok_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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

#define LINGER_MS 1000
#define LINGER_MAX 65536
#define DRAIN_MS 1000
#define ACCEPT_BURST 64
#define WRITE_BURST 262144 /* bytes per on_write call; the rest waits for POLLOUT */
#define QUEUE_MAX 64 /* jobs waiting for a free worker; more -> 503 busy */

enum { C_READ = 1, C_WRITE, C_LINGER, C_WORK };

/* A dynamic request handed to a worker. Owned by the queue, then by the
 * worker running it, then by the done list; only the loop thread frees it. */
typedef struct job {
    struct job *next;
    size_t slot;                  /* conns[] index of the requesting client */
    ok_handler handler;
    int rc;
    ok_request req;               /* points into data[] */
    ok_response res;
    char data[];                  /* path NUL query NUL header lines (ok_req_header) */
} job;

typedef struct conn {
    int fd, state;
    long long deadline;
    size_t in_len, drained;
    size_t out_len, out_off;      /* head (+ copied body) in out[] */
    const unsigned char *body;    /* asset or heap body, after out[] */
    size_t body_len, body_off;
    char *heap;                   /* owned, budgeted body (== body) or NULL */
    job *job;                     /* C_WORK: its queued or running job */
    char in[OK_MAX_REQUEST];
    char out[OK_HEAD_MAX + OK_MAX_BODY];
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
    ok_response res;       /* loop-thread scratch: inline handlers, errors */
    ok_budget budget;      /* heap bodies of all responses */
    int sig_installed;
    int sync_init;         /* budget.mu, qmu, qcv initialised */
    struct sigaction old_int, old_term;
    /* workers: queue/done lists and q_stop are guarded by qmu. The loop sets
     * q_stop before it drains a stop byte, so "stop byte pending or q_stop"
     * holds from ok_app_stop until the workers are joined. */
    pthread_mutex_t qmu;
    pthread_cond_t qcv;
    job *q_head, *q_tail, *done;
    size_t q_len;
    int q_stop;
    int done_pipe[2];      /* workers -> loop: "a job finished" */
    pthread_t *threads;
    unsigned nthreads;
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
        c->workers > OK_MAX_WORKERS ||
        (c->route_count && !c->routes) || (c->asset_count && !c->assets))
        return 0;
    for (size_t i = 0; i < c->route_count; i++) {
        if (!path_ok(c->routes[i].path) || !c->routes[i].handler) return 0;
        for (size_t j = 0; j < i; j++)
            if (strcmp(c->routes[i].path, c->routes[j].path) == 0) return 0;
    }
    for (size_t i = 0; i < c->asset_count; i++) {
        const ok_asset *a = &c->assets[i];
        if (!path_ok(a->path) || !ok__header_value_ok(a->mime) || strlen(a->mime) > OK_MIME_MAX ||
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
    app->lfd = app->wake[0] = app->wake[1] = app->done_pipe[0] = app->done_pipe[1] = -1;
    app->conns = calloc(app->cfg.max_clients, sizeof *app->conns);
    app->pfd = calloc(app->cfg.max_clients + 3, sizeof *app->pfd);
    app->pmap = calloc(app->cfg.max_clients + 3, sizeof *app->pmap);
    if (app->cfg.workers) app->threads = calloc(app->cfg.workers, sizeof *app->threads);
    if (!app->conns || !app->pfd || !app->pmap || (app->cfg.workers && !app->threads)) goto fail;
    if ((e = pthread_mutex_init(&app->budget.mu, NULL)) != 0) { errno = e; goto fail; }
    if ((e = pthread_mutex_init(&app->qmu, NULL)) != 0) {
        pthread_mutex_destroy(&app->budget.mu);
        errno = e;
        goto fail;
    }
    if ((e = pthread_cond_init(&app->qcv, NULL)) != 0) {
        pthread_mutex_destroy(&app->qmu);
        pthread_mutex_destroy(&app->budget.mu);
        errno = e;
        goto fail;
    }
    app->sync_init = 1;
    app->budget.cap = OK_MAX_REPLY_MEMORY;
    app->res.budget = &app->budget;
    if (pipe(app->wake) < 0 || set_flags(app->wake[0]) < 0 || set_flags(app->wake[1]) < 0)
        goto fail;
    if (app->cfg.workers && (pipe(app->done_pipe) < 0 || set_flags(app->done_pipe[0]) < 0 ||
                             set_flags(app->done_pipe[1]) < 0))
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

/* Loop side: empty a pipe. Returns 1 if a byte was pending. */
static int pipe_drain(int fd)
{
    char buf[64];
    ssize_t n;
    int seen = 0;
    while ((n = read(fd, buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
        if (n > 0) seen = 1;
    return seen;
}

static int wake_drain(ok_app *app) { return pipe_drain(app->wake[0]); }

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

static void conn_free_heap(ok_app *app, conn *c)
{
    if (!c->heap) return;
    free(c->heap);
    ok__budget_give(&app->budget, c->body_len);
    c->heap = NULL;
    c->body = NULL;
    c->body_len = c->body_off = 0;
}

/* A queued job of this conn must already be gone (begin_stop/stop_workers);
 * a running one is orphaned and freed when it reaches the done list. */
static void conn_close(ok_app *app, size_t i)
{
    conn_free_heap(app, app->conns[i]);
    close(app->conns[i]->fd);
    free(app->conns[i]);
    app->conns[i] = NULL;
    app->nconns--;
}

static void job_free(job *j)
{
    ok__res_reset(&j->res);
    free(j);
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
    if (app->done_pipe[0] >= 0) close(app->done_pipe[0]);
    if (app->done_pipe[1] >= 0) close(app->done_pipe[1]);
    if (app->sync_init) {
        ok__res_reset(&app->res);
        pthread_cond_destroy(&app->qcv);
        pthread_mutex_destroy(&app->qmu);
        pthread_mutex_destroy(&app->budget.mu);
    }
    free(app->conns);
    free(app->pfd);
    free(app->pmap);
    free(app->threads);
    free(app);
}

/* ---- responses ---- */

/* Returns 0, or -1 if the head did not fit and a bodyless 500 was set.
 * `meta`: a handler's cache policy/ETag/X- lines, NULL for host replies. */
static int reply(ok_app *app, conn *c, int status, const char *mime, const void *body,
                 size_t len, int copy, int head_only, const ok_response *meta, long long now)
{
    int rc = 0;
    conn_free_heap(app, c);
    c->out_len = ok__head(c->out, OK_HEAD_MAX, status, mime, len, meta);
    c->out_off = c->body_off = c->body_len = 0;
    c->body = NULL;
    if (!c->out_len) { /* cannot happen with validated mimes; fail safe */
        status = 500;
        len = 0;
        rc = -1;
        c->out_len = ok__head(c->out, OK_HEAD_MAX, status, "text/plain", 0, NULL);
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
    return rc;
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
    case 503: msg = "busy"; break;
    case 505: msg = "http version not supported"; break;
    default: msg = "bad request"; status = 400; break;
    }
    ok_res_error(&app->res, status, msg);
    reply(app, c, status, app->res.mime, app->res.body, app->res.len, 1, head_only, NULL, now);
}

/* Send a handler's result. A heap body moves to the connection (freed when
 * written or on close); for HEAD it stays in res, which the caller resets. */
static void finish_handler(ok_app *app, conn *c, ok_response *res, int rc, int head_only,
                           long long now)
{
    if (rc != 0 || !res->status) {
        reply_error(app, c, res->overload ? 503 : 500, head_only, now);
    } else if (!res->heap) {
        reply(app, c, res->status, res->mime, res->body, res->len, 1, head_only, res, now);
    } else if (reply(app, c, res->status, res->mime, NULL, res->len, 0, 1, res, now) == 0 &&
               !head_only) {
        c->heap = res->heap;
        c->body = (const unsigned char *)res->heap;
        c->body_len = res->len;
        res->heap = NULL; /* budget moves with it */
        res->len = 0;
    }
}

/* Queue a handler for the workers, or reply 503 when the queue is full. */
static void start_job(ok_app *app, conn *c, size_t slot, ok_handler h, const ok_request *req,
                      long long now)
{
    size_t pl = strlen(req->path), ql = strlen(req->query), hl = req->headers_len;
    job *j = NULL;
    int full;

    pthread_mutex_lock(&app->qmu);
    full = app->q_len >= QUEUE_MAX;
    pthread_mutex_unlock(&app->qmu);
    if (full || !(j = malloc(sizeof *j + pl + ql + 2 + hl))) {
        reply_error(app, c, 503, req->is_head, now);
        return;
    }
    j->next = NULL;
    j->slot = slot;
    j->handler = h;
    j->rc = 0;
    memset(&j->res, 0, offsetof(ok_response, body));
    j->res.budget = &app->budget;
    memcpy(j->data, req->path, pl + 1);
    memcpy(j->data + pl + 1, req->query, ql + 1);
    if (hl) memcpy(j->data + pl + ql + 2, req->headers, hl); /* contains NULs */
    j->req.method = req->is_head ? "HEAD" : "GET";
    j->req.path = j->data;
    j->req.query = j->data + pl + 1;
    j->req.headers = j->data + pl + ql + 2;
    j->req.headers_len = hl;
    j->req.is_head = req->is_head;
    c->job = j;
    c->state = C_WORK;
    c->deadline = LLONG_MAX; /* handlers bound their own time; see docs/host.md */
    pthread_mutex_lock(&app->qmu);
    if (app->q_tail) app->q_tail->next = j;
    else app->q_head = j;
    app->q_tail = j;
    app->q_len++;
    pthread_cond_signal(&app->qcv);
    pthread_mutex_unlock(&app->qmu);
}

/* Returns 1 if a handler ran on this thread (it may have called ok_app_stop). */
static int dispatch(ok_app *app, conn *c, size_t slot, size_t head_len, long long now)
{
    ok_request req;
    const char *path;
    ok_handler h = NULL;
    int st, rc;

    memset(&req, 0, sizeof req);
    st = ok__parse_request(c->in, head_len, app->port, &req);
    if (st) { reply_error(app, c, st, req.is_head, now); return 0; }
    for (size_t i = 0; i < app->cfg.route_count && !h; i++)
        if (strcmp(app->cfg.routes[i].path, req.path) == 0) h = app->cfg.routes[i].handler;
    if (!h) {
        path = strcmp(req.path, "/") == 0 ? "/index.html" : req.path;
        for (size_t i = 0; i < app->cfg.asset_count; i++) {
            const ok_asset *a = &app->cfg.assets[i];
            if (strcmp(a->path, path) == 0) {
                reply(app, c, 200, a->mime, a->data, a->size, 0, req.is_head, NULL, now);
                return 0;
            }
        }
        h = app->cfg.fallback;
    }
    if (!h) { reply_error(app, c, 404, req.is_head, now); return 0; }
    if (app->nthreads) { start_job(app, c, slot, h, &req, now); return 0; }
    ok__res_reset(&app->res);
    rc = h(&req, &app->res, app->cfg.user);
    finish_handler(app, c, &app->res, rc, req.is_head, now);
    ok__res_reset(&app->res); /* frees a heap body kept by HEAD or a failed handler */
    return 1;
}

/* ---- connection I/O ---- */

/* Errors raised before the head is parsed (bare LF, 414/431, 408) still
 * honour HEAD: no body if the bytes so far start with the HEAD method. */
static int head_method(const conn *c)
{
    return c->in_len >= 5 && memcmp(c->in, "HEAD ", 5) == 0;
}

/* Returns 1 if a handler ran inline (it may have called ok_app_stop). */
static int on_read(ok_app *app, conn *c, size_t slot, long long now)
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
        if (i >= 3 && memcmp(c->in + i - 3, "\r\n\r\n", 4) == 0) {
            int ran = dispatch(app, c, slot, i + 1, now);
            if (ran && c->state == C_WRITE) /* the handler's time is not write time */
                c->deadline = now_ms() + app->cfg.timeout_ms;
            return ran;
        }
    }
    if (c->in_len == sizeof c->in)
        reply_error(app, c, memchr(c->in, '\n', c->in_len) ? 431 : 414, head_method(c), now);
    return 0;
}

/* Sends at most WRITE_BURST bytes, and nothing at or after the connection's
 * deadline or (stopping) the drain end: the clock is read before every send,
 * so time spent elsewhere in the batch cannot stretch either bound. */
static void on_write(ok_app *app, conn *c, int stopping, long long drain_until)
{
    long long limit = stopping && drain_until < c->deadline ? drain_until : c->deadline;
    size_t burst = 0;
    for (;;) {
        const char *p;
        size_t left;
        ssize_t n;
        if (c->out_off < c->out_len) p = c->out + c->out_off, left = c->out_len - c->out_off;
        else if (c->body_off < c->body_len)
            p = (const char *)c->body + c->body_off, left = c->body_len - c->body_off;
        else break;
        if (burst >= WRITE_BURST) return; /* rest on the next POLLOUT */
        if (now_ms() >= limit) {
            c->state = 0; /* too late: cut off */
            return;
        }
        if (left > WRITE_BURST - burst) left = WRITE_BURST - burst;
        n = send(c->fd, p, left, SEND_FLAGS);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return;
            c->state = 0;
            return;
        }
        burst += (size_t)n;
        if (c->out_off < c->out_len) c->out_off += (size_t)n;
        else c->body_off += (size_t)n;
    }
    /* Half-close and drain so unread client bytes do not turn into an RST
     * that could destroy the response in flight. */
    conn_free_heap(app, c);
    shutdown(c->fd, SHUT_WR);
    c->state = stopping ? 0 : C_LINGER;
    c->deadline = now_ms() + (app->cfg.timeout_ms < LINGER_MS ? app->cfg.timeout_ms : LINGER_MS);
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
    char busy[OK_HEAD_MAX];
    size_t busy_len = ok__head(busy, sizeof busy, 503, "text/plain; charset=utf-8", 0, NULL);
    for (int k = 0; k < ACCEPT_BURST; k++) {
        size_t i;
        conn *c;
#if defined(__linux__) && defined(SOCK_CLOEXEC)
        int fd = accept4(app->lfd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
        int fd = accept(app->lfd, NULL, NULL); /* FD_CLOEXEC set just below */
#endif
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
        c->heap = NULL;
        c->body = NULL;
        c->body_len = c->body_off = 0;
        c->job = NULL;
        app->conns[i] = c;
        app->nconns++;
    }
}

/* ---- workers ---- */

/* Called with qmu held: is a stop byte waiting that the loop has not latched
 * into q_stop yet? Peeks only (the byte stays for the loop), so a handler that
 * called ok_app_stop cannot let its worker take the next queued job first. */
static int stop_pending(ok_app *app)
{
    struct pollfd p;
    int r;
    p.fd = app->wake[0];
    p.events = POLLIN;
    p.revents = 0;
    while ((r = poll(&p, 1, 0)) < 0 && errno == EINTR) {}
    return r != 0; /* error: fail safe, wait for the loop */
}

static void *worker_main(void *arg)
{
    ok_app *app = arg;
    pthread_mutex_lock(&app->qmu);
    for (;;) {
        job *j;
        /* A pending stop parks the worker until the loop latches q_stop and
         * broadcasts; a job it is running still completes and is delivered. */
        while (!app->q_stop && (!app->q_head || stop_pending(app)))
            pthread_cond_wait(&app->qcv, &app->qmu);
        if (app->q_stop) break;
        j = app->q_head;
        app->q_head = j->next;
        if (!app->q_head) app->q_tail = NULL;
        app->q_len--;
        pthread_mutex_unlock(&app->qmu);
        j->rc = j->handler(&j->req, &j->res, app->cfg.user);
        pthread_mutex_lock(&app->qmu);
        j->next = app->done;
        app->done = j;
        pthread_mutex_unlock(&app->qmu);
        wake_write(app->done_pipe[1]); /* EAGAIN: a wake-up is already pending */
        pthread_mutex_lock(&app->qmu);
    }
    pthread_mutex_unlock(&app->qmu);
    return NULL;
}

/* Latch q_stop (workers take no further job and exit after the one they run)
 * and take every job still waiting for a worker; their clients get no reply.
 * Must run before the loop drains the stop byte; see stop_pending. */
static void cancel_queued(ok_app *app)
{
    job *q;
    pthread_mutex_lock(&app->qmu);
    app->q_stop = 1;
    q = app->q_head;
    app->q_head = app->q_tail = NULL;
    app->q_len = 0;
    pthread_cond_broadcast(&app->qcv);
    pthread_mutex_unlock(&app->qmu);
    while (q) {
        job *n = q->next;
        conn *c = app->conns[q->slot];
        if (c && c->job == q) c->job = NULL;
        job_free(q);
        q = n;
    }
}

/* Deliver finished jobs to clients that are still waiting for them. While
 * stopping, a job that completes at or after the drain end gets no reply. */
static void collect_done(ok_app *app, int stopping, long long drain_until)
{
    job *d;
    pipe_drain(app->done_pipe[0]); /* before taking the list: no lost wake-up */
    pthread_mutex_lock(&app->qmu);
    d = app->done;
    app->done = NULL;
    pthread_mutex_unlock(&app->qmu);
    while (d) {
        job *n = d->next;
        conn *c = app->conns[d->slot];
        if (c && c->job == d) {
            long long t = now_ms();
            c->job = NULL;
            if (stopping && t >= drain_until) {
                c->state = 0;
            } else {
                finish_handler(app, c, &d->res, d->rc, d->req.is_head, t); /* fresh window */
                on_write(app, c, stopping, drain_until); /* try at once; usually completes */
            }
            if (!c->state) conn_close(app, d->slot);
        }
        job_free(d);
        d = n;
    }
}

/* Drop queued jobs, wait for running handlers to return (they are never
 * cancelled), join every worker and free what they produced. */
static void stop_workers(ok_app *app)
{
    job *d;
    if (!app->nthreads) return;
    cancel_queued(app); /* latches q_stop */
    for (unsigned k = 0; k < app->nthreads; k++) pthread_join(app->threads[k], NULL);
    app->nthreads = 0;
    d = app->done;
    app->done = NULL;
    while (d) {
        job *n = d->next;
        job_free(d);
        d = n;
    }
    pipe_drain(app->done_pipe[0]);
}

/* Enter the stopping phase: no more accepts or reads. Only responses already
 * being written or computed by a running handler survive, for at most
 * DRAIN_MS; handler jobs still waiting in the queue are dropped. With workers
 * this latches q_stop, so call it before draining the stop byte. */
static void begin_stop(ok_app *app)
{
    close(app->lfd);
    app->lfd = -1;
    if (app->nthreads) cancel_queued(app);
    for (size_t i = 0; i < app->cfg.max_clients; i++) { /* idle/partial and lingering go now */
        conn *c = app->conns[i];
        if (c && c->state != C_WRITE && !(c->state == C_WORK && c->job)) conn_close(app, i);
    }
}

static void run_cleanup(ok_app *app)
{
    for (size_t i = 0; i < app->cfg.max_clients; i++)
        if (app->conns[i]) conn_close(app, i);
    if (app->lfd >= 0) close(app->lfd);
    app->lfd = -1;
    stop_workers(app);
}

int ok_app_run(ok_app *app)
{
    int stopping = 0, e;
    long long drain_until = 0;

    if (!app || app->lfd < 0) { errno = EINVAL; return -1; }
#ifndef MSG_NOSIGNAL
    signal(SIGPIPE, SIG_IGN);
#endif
    app->q_stop = 0;
    if (wake_drain(app)) { /* stopped before run: start no worker at all */
        run_cleanup(app);
        return 0;
    }
    for (unsigned k = 0; k < app->cfg.workers; k++) {
        if ((e = pthread_create(&app->threads[k], NULL, worker_main, app)) != 0) {
            errno = e;
            goto fatal;
        }
        app->nthreads++;
    }
    for (;;) {
        size_t n = 0, first, max = app->cfg.max_clients;
        long long now = now_ms(), next = -1;
        int rc, timeout, lk = -1, dk = -1;

        if (stopping && (app->nconns == 0 || now >= drain_until)) break;

        /* Expire deadlines (C_WORK has none: handlers bound their own time). */
        for (size_t i = 0; i < max; i++) {
            conn *c = app->conns[i];
            if (!c || c->deadline > now) continue;
            if (c->state == C_READ && c->in_len > 0 && !stopping)
                reply_error(app, c, 408, head_method(c), now);
            else conn_close(app, i);
        }

        app->pfd[n].fd = app->wake[0];
        app->pfd[n++].events = POLLIN;
        if (app->nthreads) {
            dk = (int)n;
            app->pfd[n].fd = app->done_pipe[0];
            app->pfd[n++].events = POLLIN;
        }
        if (!stopping) { /* fd -1 = ignored by poll */
            lk = (int)n;
            app->pfd[n].fd = now >= app->accept_pause ? app->lfd : -1;
            app->pfd[n++].events = POLLIN;
            if (now < app->accept_pause) next = app->accept_pause;
        }
        first = n;
        for (size_t i = 0; i < max; i++) {
            conn *c = app->conns[i];
            if (!c || c->state == C_WORK) continue;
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
        /* A stop seen in this batch wins over every other event in it. The
         * queue is stopped (q_stop latched) before the byte is drained. */
        if (app->pfd[0].revents) {
            if (!stopping) {
                stopping = 1;
                drain_until = now + DRAIN_MS;
                begin_stop(app);
            }
            wake_drain(app);
        }
        if (stopping && now >= drain_until) continue; /* the top of the loop ends it */
        if (dk >= 0 && app->pfd[dk].revents) collect_done(app, stopping, drain_until);
        for (size_t k = first; k < n; k++) {
            size_t i = app->pmap[k];
            conn *c = app->conns[i];
            if (!app->pfd[k].revents || !c) continue; /* !c: closed by begin_stop */
            if (c->state == C_READ) {
                /* A handler may have called ok_app_stop: honour it before
                 * reading any further connection of this batch. (Inline
                 * handlers only: with workers, reads never run one.) */
                if (on_read(app, c, i, now_ms()) && !stopping && wake_drain(app)) {
                    stopping = 1;
                    drain_until = now_ms() + DRAIN_MS;
                    begin_stop(app); /* keeps c: it is now in C_WRITE */
                }
            } else if (c->state == C_WRITE) on_write(app, c, stopping, drain_until);
            else on_linger(c);
            if (c->state == C_WRITE && app->pfd[k].events == POLLIN)
                on_write(app, c, stopping, drain_until); /* try at once; usually completes */
            if (!c->state) conn_close(app, i);
        }
        if (!stopping && lk >= 0 && app->pfd[lk].revents) accept_some(app, now_ms());
    }
    run_cleanup(app);
    return 0;
fatal:
    e = errno;
    run_cleanup(app);
    errno = e;
    return -1;
}
