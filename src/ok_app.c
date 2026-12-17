/* poll(2) host: loopback listener, bounded connections, one request per
 * connection, graceful stop. All sockets and connection state belong to the
 * thread running ok_app_run. Optional worker threads (cfg.workers) only run
 * route/fallback handlers on self-contained jobs: a job carries a copy of the
 * request and its own ok_response, travels main -> queue -> worker -> done
 * list -> main under qmu, and the done pipe wakes the poll loop. Workers
 * never touch connections; a finished job whose connection is gone is freed.
 *
 * Transport (0.2 opt-in): write methods go to cfg.write_handler after their
 * body has been framed (Content-Length or chunked) and spooled to an
 * unlinked temporary file by this thread (C_BODY), so a handler only ever
 * sees a complete body. ok_res_file replies stream from a dup'ed fd with
 * pread into out[] (C_WRITE); ok_res_sse replies relay a pipe into out[]
 * (C_SSE), reading the pipe only when out[] is empty, so the pipe itself is
 * the backpressure. Uploads, file streams and backlogged event streams use a
 * progress deadline (progress(), sent_progress(), stream_moving()); an idle
 * event stream has none. No worker is held by either.
 *
 * Stop requests travel only through the non-blocking self-pipe wake[]: the
 * writer side (ok_app_stop, signal handler) does nothing but write(2) one
 * byte, and the loop keeps its "stopping" state in locals. There is no
 * shared flag, so no data race between threads and nothing that is not
 * async-signal-safe. A full pipe (EAGAIN) already holds a pending wake. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* accept4: atomic close-on-exec while handlers may fork */
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* INADDR_LOOPBACK, SO_NWRITE, SO_NOSIGPIPE, TCP_NODELAY */
#endif
#include "ok_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#if defined(__linux__)
#include <sys/sendfile.h>
#endif
#include <time.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0 /* SIGPIPE is suppressed via SO_NOSIGPIPE or ignored in ok_app_run */
#endif

#define LINGER_MS 1000
#define LINGER_MAX 65536
#define DRAIN_MS 1000
#define ACCEPT_BURST 64
#define OK_IO_BUF (256 * 1024)       /* shared loop I/O buffer (one per app) */
#define WRITE_BURST (2 * 1024 * 1024) /* non-blocking reply bytes per on_write call */
#define BODY_BURST (1024 * 1024)      /* request body bytes per on_body call */
#define SSE_BURST (256 * 1024)        /* event stream bytes per sse_pump call */
#define STREAM_MARK_MS 50             /* min interval between SIOCOUTQ polls while streaming */
#define QUEUE_MAX 64 /* jobs waiting for a free worker; more -> 503 busy */
/* Uploads, file downloads and backlogged event streams must move this many
 * bytes per timeout_ms (a fresh window starts each time they do), so a
 * trickling client cannot hold a slot for long: about 13 KB/s with the
 * default 5 s timeout. Sends are judged by what the client acknowledged
 * (SIOCOUTQ), not by what the kernel buffered (see stream_moving()). */
#define MIN_PROGRESS 65536

enum { C_READ = 1, C_IDLE, C_WRITE, C_LINGER, C_WORK, C_BODY, C_SSE, C_STREAM };
enum { SW_OUT = 0, SW_IN = 1 }; /* C_STREAM: waiting on socket POLLOUT vs source POLLIN */

/* Chunked request body parser states (RFC 9112 7.1, without extensions or
 * trailer fields, which are refused). */
enum { CS_SIZE, CS_SIZE_LF, CS_DATA, CS_DATA_CR, CS_DATA_LF, CS_END_CR, CS_END_LF };

/* A dynamic request handed to a worker. Owned by the queue, then by the
 * worker running it, then by the done list; only the loop thread frees it. */
typedef struct job {
    struct job *next;
    size_t slot;                  /* conns[] index of the requesting client */
    ok_handler handler;
    int rc;
    int body_fd;                  /* owned request body spool, or -1 */
    ok_request req;               /* points into data[] */
    ok_response res;
    char data[];                  /* method NUL path NUL query NUL header lines (ok_req_header) */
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
    int stream;                   /* deadline is a progress window (progress()) */
    size_t win;                   /* bytes moved in the current window */
    unsigned long long sent;      /* stream: reply bytes handed to the kernel */
    unsigned long long mark;      /* stream: bytes acknowledged when the window began */
    long long mark_ms;            /* stream: last SIOCOUTQ sample timestamp */
    unsigned char mark_dirty;     /* stream: defer SIOCOUTQ until EAGAIN or STREAM_MARK_MS */
    unsigned char no_sendfile;    /* C_WRITE: sendfile unsupported on this fd; use pread */
    unsigned char no_splice;      /* C_STREAM: splice unsupported on this fd; use read */
    unsigned char stream_wait;    /* C_STREAM: SW_OUT or SW_IN */
    unsigned char peer_eof;       /* C_STREAM: client half-closed (FIN seen) */
    unsigned char sse_counted;    /* C_SSE: c->sfd is counted in app->nsse */
    unsigned char keepalive;      /* current request eligible to rearm after C_WRITE */
    unsigned ka_reqs;             /* requests dispatched on this connection */
    int spool;                    /* C_BODY / inline write handler: body file, or -1 */
    int ffd;                      /* C_WRITE: file being sent from foff, or -1 */
    int sfd;                      /* C_SSE / C_STREAM: source fd, or -1 */
    long long foff, fleft;
    unsigned long long sleft;     /* C_STREAM: fixed-length bytes remaining from sfd */
    int bmode, cstate;            /* C_BODY: OK_BODY_LENGTH/CHUNKED, CS_* */
    unsigned cdigits;             /* hex digits of the current chunk size */
    unsigned long long bleft;     /* bytes left in the body or the current chunk */
    unsigned long long btotal;    /* body bytes spooled so far */
    char peer[16];                /* numeric IPv4 peer from accept(2), or "" */
    ok_request req;               /* parsed head; points into in[] */
    char in[OK_MAX_REQUEST];
    char out[OK_HEAD_MAX + OK_MAX_BODY]; /* reply head/body; body and stream chunks */
} conn;

struct ok_app {
    ok_config cfg;
    unsigned port;
    int lfd;
    int wake[2];           /* self-pipe; any byte in wake[0] means "stop" */
    long long accept_pause; /* after EMFILE etc.: stop polling the listener */
    size_t nconns, hi;     /* active connections; exclusive upper bound in conns[] */
    conn **conns;          /* cfg.max_clients slots */
    struct pollfd *pfd;    /* max_clients + 2 */
    size_t *pmap;          /* pfd index -> conn slot */
    char *io_buf;          /* OK_IO_BUF shared loop-thread streaming buffer */
    ok_response res;       /* loop-thread scratch: inline handlers, errors */
    ok_budget budget;      /* heap bodies of all responses */
    size_t max_upload;     /* effective body cap (write_handler only) */
    unsigned nsse, sse_cap; /* open event streams; at most max_clients / 2 */
    unsigned nidle, idle_cap; /* C_IDLE keep-alive conns; at most max(1, max_clients / 2) */
    unsigned idle_ms;      /* min(cfg.timeout_ms, OK_KEEPALIVE_IDLE_MS) */
    int service_keepalive; /* opt-in via ok_app_set_service_keepalive (service only) */
    int started;           /* set once ok_app_run starts */
    char spool_dir[256];   /* $TMPDIR if usable, else "" (then /var/tmp, /tmp) */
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

/* cfg.bind_ipv4: exactly four decimal octets (no leading zeros, signs,
 * spaces or short forms), a unicast address: not 0.0.0.0/8 (the wildcard),
 * multicast 224/4, reserved 240/4 or broadcast. Whether it is an address of
 * this host is left to bind(2) (EADDRNOTAVAIL). */
static int parse_ipv4(const char *s, struct in_addr *out)
{
    unsigned long v = 0;
    for (int k = 0; k < 4; k++) {
        unsigned o = 0, d = 0;
        if (k && *s++ != '.') return -1;
        for (; *s >= '0' && *s <= '9'; s++) {
            if (d == 1 && o == 0) return -1; /* leading zero */
            o = o * 10 + (unsigned)(*s - '0');
            if (++d > 3 || o > 255) return -1;
        }
        if (!d) return -1;
        v = v << 8 | o;
    }
    if (*s || (v >> 24) == 0 || (v >> 24) >= 224) return -1;
    out->s_addr = htonl((uint32_t)v);
    return 0;
}

_Static_assert(OK_DEFAULT_MAX_UPLOAD <= OK_MAX_UPLOAD, "OK_DEFAULT_MAX_UPLOAD exceeds OK_MAX_UPLOAD");
_Static_assert(OK_MAX_UPLOAD <= SIZE_MAX, "OK_MAX_UPLOAD must fit in size_t");
_Static_assert(OK_MAX_UPLOAD <= (unsigned long long)LLONG_MAX, "OK_MAX_UPLOAD must fit in long long");
_Static_assert(OK_MAX_UPLOAD <= (~0ULL - 15ULL) / 16ULL, "chunk size accumulation must not overflow");
_Static_assert(OK_MAX_REQUEST < OK_IO_BUF, "OK_IO_BUF must hold a full request tail");
_Static_assert(offsetof(ok_response, body) ==
                   offsetof(ok_response, extra) + sizeof ((ok_response *)0)->extra &&
                   sizeof(ok_response) -
                       (offsetof(ok_response, body) + sizeof ((ok_response *)0)->body) <
                       _Alignof(ok_response),
               "ok_response.extra and body must stay last so start_job clears all other fields");

/* Largest positive value of off_t (signed integer type per POSIX). */
static unsigned long long ok_off_max(void)
{
    return sizeof(off_t) >= sizeof(unsigned long long)
               ? (unsigned long long)LLONG_MAX
               : (1ULL << ((sizeof(off_t) < sizeof(unsigned long long) ? sizeof(off_t) : 1) * CHAR_BIT - 1)) -
                     1ULL;
}

/* Effective upper bound on ok_config.max_upload: OK_MAX_UPLOAD (1 TiB on
 * 64-bit, 1 GiB on 32-bit), bounded by size_t and off_t so body_size and
 * spool offsets/sizes can never overflow or truncate. */
static size_t max_upload_limit(void)
{
    unsigned long long cap = OK_MAX_UPLOAD;
    unsigned long long omax = ok_off_max();
    if (cap > omax) cap = omax;
    if (cap > (unsigned long long)SIZE_MAX) cap = (unsigned long long)SIZE_MAX;
    return (size_t)cap;
}

static int config_ok(const ok_config *c)
{
    struct in_addr a;
    if (!c || c->port > 65535 || c->max_clients > 1024 || c->timeout_ms > 60000 ||
        c->workers > OK_MAX_WORKERS || c->max_upload > max_upload_limit() ||
        c->html_isolation < OK_HTML_POLICY_OFF || c->html_isolation > OK_HTML_POLICY_FORM ||
        (c->route_count && !c->routes) || (c->asset_count && !c->assets))
        return 0;
    /* Service listener: one dedicated file backend, nothing else. The default
     * host never binds anything but 127.0.0.1. */
    if (c->service_listener < OK_SERVICE_OFF || c->service_listener > OK_SERVICE_BROWSER ||
        (c->bind_ipv4 && (!c->service_listener || parse_ipv4(c->bind_ipv4, &a) != 0)) ||
        (c->service_listener && (!c->write_handler || c->route_count || c->asset_count || c->fallback)))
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
    if (app->cfg.write_handler)
        app->max_upload = app->cfg.max_upload ? app->cfg.max_upload : OK_DEFAULT_MAX_UPLOAD;
    app->sse_cap = app->cfg.max_clients / 2 ? app->cfg.max_clients / 2 : 1;
    app->idle_cap = app->cfg.max_clients / 2 ? app->cfg.max_clients / 2 : 1;
    app->idle_ms = app->cfg.timeout_ms < OK_KEEPALIVE_IDLE_MS ? app->cfg.timeout_ms : OK_KEEPALIVE_IDLE_MS;
    {
        const char *t = getenv("TMPDIR"); /* read once, here, not from the loop */
        if (t && t[0] == '/' && strlen(t) < sizeof app->spool_dir)
            memcpy(app->spool_dir, t, strlen(t) + 1);
    }
    app->lfd = app->wake[0] = app->wake[1] = app->done_pipe[0] = app->done_pipe[1] = -1;
    app->conns = calloc(app->cfg.max_clients, sizeof *app->conns);
    /* wake, done, listener + up to two per connection (event stream: socket and pipe) */
    app->pfd = calloc(2 * (size_t)app->cfg.max_clients + 3, sizeof *app->pfd);
    app->pmap = calloc(2 * (size_t)app->cfg.max_clients + 3, sizeof *app->pmap);
    app->io_buf = malloc(OK_IO_BUF);
    if (app->cfg.workers) app->threads = calloc(app->cfg.workers, sizeof *app->threads);
    if (!app->conns || !app->pfd || !app->pmap || !app->io_buf || (app->cfg.workers && !app->threads)) goto fail;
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
    app->res.fd = -1;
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
    if (cfg->bind_ipv4 && parse_ipv4(cfg->bind_ipv4, &sa.sin_addr) != 0) { errno = EINVAL; goto fail; }
    app->cfg.bind_ipv4 = NULL; /* borrowed; not needed after bind */
    int backlog = app->cfg.max_clients > 128 ? (int)app->cfg.max_clients : 128;
    if ((app->lfd = socket(AF_INET, SOCK_STREAM, 0)) < 0 || set_flags(app->lfd) < 0 ||
        setsockopt(app->lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 ||
        bind(app->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(app->lfd, backlog) < 0 ||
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

int ok_app_set_service_keepalive(ok_app *app, int enable)
{
    if (!app || (enable != 0 && enable != 1) || !app->cfg.service_listener) {
        errno = EINVAL;
        return -1;
    }
    if (app->started || app->lfd < 0) {
        errno = EBUSY;
        return -1;
    }
    app->service_keepalive = enable;
    return 0;
}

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

/* Release everything a connection holds besides its socket: heap body,
 * body spool, file and event source (closing it makes the producer's next
 * write fail with EPIPE). */
static void conn_release(ok_app *app, conn *c)
{
    conn_free_heap(app, c);
    if (c->spool >= 0) close(c->spool);
    if (c->ffd >= 0) close(c->ffd);
    if (c->sfd >= 0) {
        close(c->sfd);
        if (c->sse_counted) {
            app->nsse--;
            c->sse_counted = 0;
        }
    }
    c->spool = c->ffd = c->sfd = -1;
    c->fleft = 0;
    c->sleft = 0;
    c->stream = 0;
}

/* A queued job of this conn must already be gone (begin_stop/stop_workers);
 * a running one is orphaned and freed when it reaches the done list. */
static void conn_close(ok_app *app, size_t i)
{
    if (app->conns[i]->state == C_IDLE) app->nidle--;
    conn_release(app, app->conns[i]);
    close(app->conns[i]->fd);
    free(app->conns[i]);
    app->conns[i] = NULL;
    app->nconns--;
    while (app->hi > 0 && !app->conns[app->hi - 1]) app->hi--;
}

static void job_free(job *j)
{
    ok__res_reset(&j->res); /* closes a file/event fd nobody took */
    if (j->body_fd >= 0) close(j->body_fd);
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
    free(app->io_buf);
    free(app->threads);
    free(app);
}

/* ---- responses ---- */

static int stop_pending(ok_app *app);

/* OK_HEAD_* flags for every reply of this app (cfg.html_isolation mode). */
static int head_flags(const ok_config *cfg)
{
    static const int policy[] = { 0, OK_HEAD_HTML_ISOLATION, OK_HEAD_POLICY_BLOB | OK_HEAD_DATE,
                                  OK_HEAD_POLICY_FORM | OK_HEAD_DATE };
    return (cfg->write_handler ? OK_HEAD_WRITES : 0) | policy[cfg->html_isolation];
}

/* True only when no pipelined/read-ahead bytes, peer FIN, or socket error
 * are already waiting on the client socket before response serialization. */
static int peer_clean_for_keepalive(const conn *c)
{
    char probe;
    ssize_t n;
    do n = recv(c->fd, &probe, 1, MSG_PEEK);
    while (n < 0 && errno == EINTR);
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

/* Decide keep-alive eligibility before response head serialization. */
static int response_keepalive_ok(ok_app *app, const conn *c, const ok_response *res, int rc,
                                 int stopping)
{
    if (!app->service_keepalive || !c->keepalive) return 0;
    if (stopping || stop_pending(app)) return 0;
    if (c->ka_reqs >= OK_KEEPALIVE_MAX_REQUESTS) return 0;
    if (app->nidle >= app->idle_cap) return 0;
    if (rc != 0 || !res->status) return 0;
    if (res->kind != OK_RK_BODY && res->kind != OK_RK_FILE) return 0;
    if (!((res->status >= 200 && res->status <= 299) || res->status == 304)) return 0;
    if (!peer_clean_for_keepalive(c)) return 0;
    return 1;
}

/* Returns 0, or -1 if the head did not fit and a bodyless 500 was set.
 * `meta`: a handler's cache policy/ETag/X- lines, NULL for host replies. */
static int reply(ok_app *app, conn *c, int status, const char *mime, const void *body,
                 size_t len, int copy, int head_only, const ok_response *meta, long long now)
{
    int rc = 0, hflags = head_flags(&app->cfg) | (c->keepalive ? OK_HEAD_KEEPALIVE : 0);
    conn_release(app, c);
    c->out_len = ok__head_ex(c->out, OK_HEAD_MAX, status, mime, len, meta, hflags);
    c->out_off = c->body_off = c->body_len = 0;
    c->body = NULL;
    if (!c->out_len) { /* cannot happen with validated mimes; fail safe */
        c->keepalive = 0;
        hflags &= ~OK_HEAD_KEEPALIVE;
        status = 500;
        len = 0;
        rc = -1;
        c->out_len = ok__head_ex(c->out, OK_HEAD_MAX, status, "text/plain", 0, NULL, hflags);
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
    case 413: msg = "content too large"; break;
    case 414: msg = "uri too long"; break;
    case 417: msg = "expectation failed"; break;
    case 431: msg = "headers too large"; break;
    case 500: msg = "internal error"; break;
    case 501: msg = "not implemented"; break;
    case 503: msg = "busy"; break;
    case 505: msg = "http version not supported"; break;
    case 507: msg = "insufficient storage"; break;
    default: msg = "bad request"; status = 400; break;
    }
    c->keepalive = 0; /* error replies never reuse the connection */
    ok_res_error(&app->res, status, msg);
    reply(app, c, status, app->res.mime, app->res.body, app->res.len, 1, head_only, NULL, now);
}

/* Send a handler's result. A heap body, file or event source moves to the
 * connection (released when written or on close); for HEAD it stays in res,
 * which the caller resets. */
static void finish_handler(ok_app *app, conn *c, ok_response *res, int rc, int head_only,
                           long long now, int stopping)
{
    c->keepalive = (unsigned char)response_keepalive_ok(app, c, res, rc, stopping);
    if (rc != 0 || !res->status) {
        reply_error(app, c, res->overload ? 503 : 500, head_only, now);
    } else if (res->kind == OK_RK_SSE && !head_only && app->nsse >= app->sse_cap) {
        reply_error(app, c, 503, 0, now); /* streams may not take every slot */
    } else if (!res->heap && res->kind == OK_RK_BODY) {
        reply(app, c, res->status, res->mime, res->body, res->len, 1, head_only, res, now);
    } else if (reply(app, c, res->status, res->mime, NULL, res->len, 0, 1, res, now) == 0 &&
               !head_only) {
        if (res->heap) {
            c->heap = res->heap;
            c->body = (const unsigned char *)res->heap;
            c->body_len = res->len;
            res->heap = NULL; /* budget moves with it */
            res->len = 0;
        } else if (res->kind == OK_RK_FILE && res->file_len > 0) {
            c->ffd = res->fd;
            c->foff = res->file_off;
            c->fleft = res->file_len;
            c->stream = 1;
            c->win = 0;
            c->sent = c->mark = 0;
            c->mark_ms = now;
            c->mark_dirty = 0;
            c->no_sendfile = 0;
            res->kind = OK_RK_BODY; /* fd moved */
            res->fd = -1;
        } else if (res->kind == OK_RK_SSE) {
            c->sfd = res->fd;
            app->nsse++;
            c->sse_counted = 1;
            c->state = C_SSE; /* the head is pending in out[]; deadline from reply() */
            c->stream = 1;
            c->win = 0;
            c->sent = c->mark = 0;
            c->mark_ms = now;
            c->mark_dirty = 0;
            res->kind = OK_RK_BODY;
            res->fd = -1;
        } else if (res->kind == OK_RK_STREAM && res->stream_len > 0) {
            c->sfd = res->fd;
            c->sleft = res->stream_len;
            c->state = C_STREAM; /* the head is pending in out[]; deadline from reply() */
            c->stream = 1;
            c->stream_wait = SW_OUT;
            c->win = 0;
            c->sent = c->mark = 0;
            c->mark_ms = now;
            c->mark_dirty = 0;
            c->no_splice = 0;
            res->kind = OK_RK_BODY;
            res->fd = -1;
        }
    }
}

/* Queue a handler for the workers, or reply 503 when the queue is full. */
static void start_job(ok_app *app, conn *c, size_t slot, ok_handler h, const ok_request *req,
                      long long now)
{
    size_t ml = strlen(req->method), pl = strlen(req->path), ql = strlen(req->query);
    size_t hl = req->headers_len;
    job *j = NULL;
    char *d;
    int full;

    pthread_mutex_lock(&app->qmu);
    full = app->q_len >= QUEUE_MAX;
    pthread_mutex_unlock(&app->qmu);
    if (full || !(j = malloc(sizeof *j + ml + pl + ql + 3 + hl))) {
        reply_error(app, c, 503, req->is_head, now); /* also drops a body spool */
        return;
    }
    j->next = NULL;
    j->slot = slot;
    j->handler = h;
    j->rc = 0;
    memset(&j->req, 0, sizeof j->req);
    memset(&j->res, 0, offsetof(ok_response, extra));
    j->res.fd = -1;
    j->res.extra[0] = '\0';
    j->res.budget = &app->budget;
    d = j->data;
    memcpy(d, req->method, ml + 1);
    memcpy(d + ml + 1, req->path, pl + 1);
    memcpy(d + ml + pl + 2, req->query, ql + 1);
    if (hl) memcpy(d + ml + pl + ql + 3, req->headers, hl); /* contains NULs */
    j->req.method = d;
    j->req.path = d + ml + 1;
    j->req.query = d + ml + pl + 2;
    j->req.headers = d + ml + pl + ql + 3;
    j->req.headers_len = hl;
    j->req.is_head = req->is_head;
    j->req.is_write = req->is_write;
    memcpy(j->req.peer, req->peer, sizeof j->req.peer); /* the job's own copy */
    /* The body spool moves to the job: it must outlive this connection if
     * the client goes away while the handler runs. */
    j->body_fd = -1;
    j->req.body_fd = -1;
    if (req->body_size) {
        j->body_fd = j->req.body_fd = c->spool;
        j->req.body_size = req->body_size;
        c->spool = -1;
    }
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

/* ---- request bodies (write_handler) ---- */

/* Receiving: grant a fresh deadline window once MIN_PROGRESS body bytes
 * arrived in this one. */
static void progress(const ok_app *app, conn *c, size_t n, long long now)
{
    c->win += n;
    if (c->win >= MIN_PROGRESS) {
        c->win = 0;
        c->deadline = now + app->cfg.timeout_ms;
    }
}

/* Stream bytes the client has acknowledged: sent minus what the kernel still
 * queues (unsent + unacked). -1 where the platform cannot tell. */
static int acked(const conn *c, unsigned long long *out)
{
#ifdef SIOCOUTQ
    int q;
    if (ioctl(c->fd, SIOCOUTQ, &q) != 0 || q < 0) return -1;
    *out = (unsigned long long)q >= c->sent ? 0 : c->sent - (unsigned long long)q;
    return 0;
#elif defined(SO_NWRITE)
    int q = 0;
    socklen_t ql = sizeof q;
    if (getsockopt(c->fd, SOL_SOCKET, SO_NWRITE, &q, &ql) != 0 || q < 0) return -1;
    *out = (unsigned long long)q >= c->sent ? 0 : c->sent - (unsigned long long)q;
    return 0;
#else
    (void)c, (void)out;
    return -1;
#endif
}

static void stream_sample_mark(conn *c, long long now)
{
    unsigned long long a;
    c->mark = acked(c, &a) == 0 ? a : c->sent;
    c->mark_ms = now;
    c->mark_dirty = 0;
}

/* Start a send window: deadline in timeout_ms, judged from what is acked now. */
static void stream_window(const ok_app *app, conn *c, long long now)
{
    c->win = 0;
    c->deadline = now + app->cfg.timeout_ms;
    stream_sample_mark(c, now);
}

/* Commit a deferred SIOCOUTQ sample before returning from on_write/sse_pump:
 * starts a fresh window at `now` so c->mark and c->deadline are always paired
 * at the same instant (never shrinking a window or cutting a steady reader). */
static void stream_flush_mark(const ok_app *app, conn *c, long long now)
{
    if (c->stream && c->mark_dirty) stream_window(app, c, now);
}

/* Sending: n more bytes went into the socket buffer. That is only a hint
 * (the buffer may hold megabytes), but it keeps a fast stream from ever
 * reaching stream_moving(). Defer SIOCOUTQ while streaming rapidly; it is
 * sampled at most every STREAM_MARK_MS (capped by timeout_ms / 4) and
 * committed via stream_flush_mark() before yielding back to poll(). */
static void sent_progress(const ok_app *app, conn *c, size_t n, long long now)
{
    c->sent += n;
    c->win += n;
    if (c->win >= MIN_PROGRESS) {
        long long span = app->cfg.timeout_ms / 4;
        if (span > STREAM_MARK_MS) span = STREAM_MARK_MS;
        c->win = 0;
        c->deadline = now + app->cfg.timeout_ms;
        if (now - c->mark_ms >= span) stream_sample_mark(c, now);
        else c->mark_dirty = 1;
    }
}

/* A stream's deadline has passed. With a large send buffer, POLLOUT can stay
 * off for longer than timeout_ms while a steady client drains it, so judge
 * by acknowledged bytes: if the client took MIN_PROGRESS since the window
 * began (or everything), start a new window; else it is stalled. */
static int stream_moving(const ok_app *app, conn *c, long long now)
{
    unsigned long long a;
    if (!c->stream || acked(c, &a) != 0) return 0;
    if (c->state == C_STREAM && c->stream_wait == SW_IN && c->out_off >= c->out_len) {
        /* Waiting on the producer: only renew if in-flight bytes actually drained. */
        if (a <= c->mark || a - c->mark < MIN_PROGRESS) return 0;
    } else if (a < c->sent && (a <= c->mark || a - c->mark < MIN_PROGRESS)) {
        return 0;
    }
    stream_window(app, c, now);
    return 1;
}

/* An anonymous regular file for a request body: O_TMPFILE (never linked)
 * in $TMPDIR, /var/tmp or /tmp, else a mkstemp file unlinked at once (-1 if
 * that unlink fails: the request is refused rather than spooled to a name). */
static int spool_open(const ok_app *app)
{
    const char *dirs[3] = { app->spool_dir, "/var/tmp", "/tmp" };
    char path[sizeof app->spool_dir + 32];
    for (int k = 0; k < 3; k++) {
        int fd;
        if (!dirs[k][0]) continue;
#ifdef O_TMPFILE
        if ((fd = open(dirs[k], O_TMPFILE | O_RDWR | O_CLOEXEC, 0600)) >= 0) return fd;
        if (errno == EMFILE || errno == ENFILE) return -1;
#endif
        if (snprintf(path, sizeof path, "%s/.okcore-body-XXXXXX", dirs[k]) >= (int)sizeof path) continue;
#if defined(__linux__)
        fd = mkostemp(path, O_CLOEXEC);
#else
        if ((fd = mkstemp(path)) >= 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
            unlink(path);
            close(fd);
            fd = -1;
        }
#endif
        if (fd >= 0) {
            /* Fail closed: a name we could not remove would keep the body
             * reachable after the request, so nothing is written to it. */
            if (unlink(path) != 0) {
                int e = errno;
                close(fd);
                errno = e;
                return -1;
            }
            return fd;
        }
        if (errno == EMFILE || errno == ENFILE) return -1;
    }
    return -1;
}

/* Returns 0, or 507 (disk full / quota / too big) or 500. */
static int spool_write(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return errno == ENOSPC || errno == EFBIG
#ifdef EDQUOT
                           || errno == EDQUOT
#endif
                       ? 507
                       : 500;
        }
        if (w == 0) return 500;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int hexval(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Parse request body bytes in buf[src .. src + n), coalescing decoded body
 * bytes into buf[dst .. *new_dst) with dst <= src. Returns 0 (need more),
 * 1 (complete; any further bytes are ignored, one request per connection) or
 * an HTTP error status. Chunk sizes count against max_upload before their data
 * arrives; extensions, trailer fields, bare LF and >16 hex digits are 400. */
static int body_parse_inplace(const ok_app *app, conn *c, char *buf, size_t dst, size_t src,
                              size_t n, size_t *new_dst)
{
    size_t r = src, end = src + n;
    if (c->bmode == OK_BODY_LENGTH) {
        size_t k = n < c->bleft ? n : (size_t)c->bleft;
        if (c->btotal > (unsigned long long)app->max_upload ||
            k > (unsigned long long)app->max_upload - c->btotal)
            return 413;
        if (k && dst != src) memmove(buf + dst, buf + src, k);
        dst += k;
        c->bleft -= k;
        c->btotal += k;
        *new_dst = dst;
        return c->bleft == 0;
    }
    while (r < end) {
        int ch = (unsigned char)buf[r], v;
        switch (c->cstate) {
        case CS_SIZE:
            if ((v = hexval(ch)) >= 0) {
                unsigned long long rem;
                if (++c->cdigits > 16) return 400;
                if (c->btotal > (unsigned long long)app->max_upload) return 413;
                rem = (unsigned long long)app->max_upload - c->btotal;
                if ((unsigned)v > rem || c->bleft > (rem - (unsigned)v) / 16) return 413;
                c->bleft = c->bleft * 16 + (unsigned)v;
            } else if (ch == '\r' && c->cdigits) {
                c->cstate = CS_SIZE_LF;
            } else {
                return 400;
            }
            r++;
            break;
        case CS_SIZE_LF:
            if (ch != '\n') return 400;
            c->cstate = c->bleft ? CS_DATA : CS_END_CR;
            r++;
            break;
        case CS_DATA: {
            size_t k = end - r < c->bleft ? end - r : (size_t)c->bleft;
            if (c->btotal > (unsigned long long)app->max_upload ||
                k > (unsigned long long)app->max_upload - c->btotal)
                return 413;
            if (k && dst != r) memmove(buf + dst, buf + r, k);
            dst += k;
            r += k;
            c->bleft -= k;
            c->btotal += k;
            if (!c->bleft) c->cstate = CS_DATA_CR;
            break;
        }
        case CS_DATA_CR:
        case CS_END_CR:
            if (ch != '\r') return 400;
            c->cstate = c->cstate == CS_DATA_CR ? CS_DATA_LF : CS_END_LF;
            r++;
            break;
        case CS_DATA_LF:
            if (ch != '\n') return 400;
            c->cstate = CS_SIZE;
            c->cdigits = 0;
            c->bleft = 0;
            r++;
            break;
        default: /* CS_END_LF */
            *new_dst = dst;
            return ch == '\n' ? 1 : 400;
        }
    }
    *new_dst = dst;
    return 0;
}

static int run_write(ok_app *app, conn *c, size_t slot, long long now);

/* Drain C_BODY into app->io_buf (starting with `pending` decoded body bytes
 * already buffered there and `burst` body bytes already consumed in this
 * event) and flush in OK_IO_BUF chunks to c->spool.
 * Returns 1 if the write handler ran inline on this thread.
 * The clock is read before every recv so an inline handler earlier in the
 * batch (or a slow spool flush) cannot let a past-deadline upload advance or
 * reach the handler (408). */
static int on_body_drain(ok_app *app, conn *c, size_t slot, size_t pending, size_t burst)
{
    char *buf = app->io_buf;
    while (burst < BODY_BURST) {
        long long now = now_ms();
        size_t want;
        ssize_t n;
        unsigned long long before;
        int st;
        if (now >= c->deadline) {
            reply_error(app, c, 408, 0, now); /* too slow: the handler never runs */
            return 0;
        }
        if (pending >= OK_IO_BUF) {
            int wst = spool_write(c->spool, buf, pending);
            if (wst != 0) {
                reply_error(app, c, wst, 0, now_ms());
                return 0;
            }
            pending = 0;
            now = now_ms();
            if (now >= c->deadline) {
                reply_error(app, c, 408, 0, now);
                return 0;
            }
        }
        want = OK_IO_BUF - pending;
        if (c->bmode == OK_BODY_LENGTH && c->bleft < (unsigned long long)want)
            want = (size_t)c->bleft;
        if (want > BODY_BURST - burst) want = BODY_BURST - burst;
        if (!want) break;
        n = recv(c->fd, buf + pending, want, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                c->state = 0;
                return 0;
            }
            break;
        }
        if (n == 0) { /* truncated: the handler never sees a partial body */
            reply_error(app, c, 400, 0, now);
            return 0;
        }
        burst += (size_t)n;
        before = c->btotal;
        st = body_parse_inplace(app, c, buf, pending, pending, (size_t)n, &pending);
        progress(app, c, (size_t)(c->btotal - before), now); /* body bytes, not chunk framing */
        if (st == 1) {
            if (pending > 0) {
                int wst = spool_write(c->spool, buf, pending);
                if (wst != 0) {
                    reply_error(app, c, wst, 0, now_ms());
                    return 0;
                }
            }
            return run_write(app, c, slot, now_ms());
        }
        if (st) {
            reply_error(app, c, st, 0, now);
            return 0;
        }
        /* Flush full OK_IO_BUF buffers (or when chunked headroom shrinks). */
        if (pending == OK_IO_BUF || (c->bmode == OK_BODY_CHUNKED && OK_IO_BUF - pending < 32768)) {
            int wst = spool_write(c->spool, buf, pending);
            if (wst != 0) {
                reply_error(app, c, wst, 0, now_ms());
                return 0;
            }
            pending = 0;
        }
    }
    if (pending > 0) {
        int wst = spool_write(c->spool, buf, pending);
        if (wst != 0) reply_error(app, c, wst, 0, now_ms());
    }
    return 0;
}

static int on_body(ok_app *app, conn *c, size_t slot)
{
    return on_body_drain(app, c, slot, 0, 0);
}

/* The body is complete (or there is none): run the write handler. Returns 1
 * if it ran on this thread (it may have called ok_app_stop). */
static int run_write(ok_app *app, conn *c, size_t slot, long long now)
{
    ok_request *req = &c->req;
    int rc;
    /* Last bound before dispatch: a body that completed at or after its
     * upload deadline (fresh clock, not the batch's) is 408, never run. */
    if (c->state == C_BODY) {
        long long t = now_ms();
        if (t >= c->deadline) {
            reply_error(app, c, 408, 0, t);
            return 0;
        }
        now = t;
    }
    if (c->btotal > (unsigned long long)app->max_upload ||
        c->btotal > (unsigned long long)SIZE_MAX ||
        c->btotal > ok_off_max()) {
        reply_error(app, c, 413, 0, now);
        return 0;
    }
    c->stream = 0;
    req->body_size = (size_t)c->btotal;
    req->body_fd = -1;
    if (c->spool >= 0) {
        if (!c->btotal) {
            close(c->spool); /* empty chunked body: the handler sees -1 */
            c->spool = -1;
        } else if (lseek(c->spool, 0, SEEK_SET) != 0) {
            reply_error(app, c, 500, 0, now);
            return 0;
        }
        req->body_fd = c->spool;
    }
    if (app->nthreads) {
        start_job(app, c, slot, app->cfg.write_handler, req, now);
        return 0;
    }
    ok__res_reset(&app->res);
    rc = app->cfg.write_handler(req, &app->res, app->cfg.user);
    finish_handler(app, c, &app->res, rc, 0, now, 0); /* closes the spool (reply -> conn_release) */
    ok__res_reset(&app->res);
    return 1;
}

/* A write request's head is parsed: refuse it early (413) or start reading
 * its body; bytes that came with the head are fed at once. */
static int start_write(ok_app *app, conn *c, size_t slot, size_t head_len, long long now)
{
    static const char cont[] = "HTTP/1.1 100 Continue\r\n\r\n";
    const ok_request *req = &c->req;
    int st;
    c->bmode = req->body_mode;
    c->cstate = CS_SIZE;
    c->cdigits = 0;
    c->bleft = 0;
    c->btotal = 0;
    if (req->body_mode == OK_BODY_NONE) return run_write(app, c, slot, now);
    if (req->body_mode == OK_BODY_LENGTH) {
        if (req->content_length > (unsigned long long)app->max_upload) {
            reply_error(app, c, 413, 0, now); /* before reading a byte of it */
            return 0;
        }
        c->bleft = req->content_length;
    }
    if ((c->spool = spool_open(app)) < 0) {
        int e = errno;
        reply_error(app, c,
                    e == EMFILE || e == ENFILE || e == ENOMEM ? 503
                    : e == ENOSPC
#ifdef EDQUOT
                            || e == EDQUOT
#endif
                        ? 507
                        : 500,
                    0, now);
        return 0;
    }
    /* Interim reply on a socket that has sent nothing yet: it always fits. */
    if (req->expect_continue &&
        send(c->fd, cont, sizeof cont - 1, SEND_FLAGS) != (ssize_t)(sizeof cont - 1)) {
        c->state = 0;
        return 0;
    }
    now = now_ms();
    c->state = C_BODY;
    c->stream = 1;
    c->win = 0;
    c->deadline = now + app->cfg.timeout_ms;
    {
        size_t pending = 0, tail = 0;
        if (c->in_len > head_len) {
            tail = c->in_len - head_len;
            memcpy(app->io_buf, c->in + head_len, tail);
            st = body_parse_inplace(app, c, app->io_buf, 0, 0, tail, &pending);
            progress(app, c, (size_t)c->btotal, now);
            if (st == 1) {
                if (pending > 0) {
                    int wst = spool_write(c->spool, app->io_buf, pending);
                    if (wst != 0) {
                        reply_error(app, c, wst, 0, now_ms());
                        return 0;
                    }
                }
                return run_write(app, c, slot, now_ms());
            }
            if (st) {
                reply_error(app, c, st, 0, now);
                return 0;
            }
        }
        if (!req->expect_continue) return on_body_drain(app, c, slot, pending, tail);
        if (pending > 0) {
            int wst = spool_write(c->spool, app->io_buf, pending);
            if (wst != 0) reply_error(app, c, wst, 0, now_ms());
        }
    }
    return 0;
}

/* Returns 1 if a handler ran on this thread (it may have called ok_app_stop). */
static int dispatch(ok_app *app, conn *c, size_t slot, size_t head_len, long long now)
{
    ok_request *req = &c->req;
    const char *path;
    ok_handler h = NULL;
    int st, rc;

    c->keepalive = 0;
    c->ka_reqs++;
    memset(req, 0, sizeof *req);
    req->body_fd = -1;
    memcpy(req->peer, c->peer, sizeof req->peer); /* from accept(2), never headers */
    st = ok__parse_request_ex(c->in, head_len, app->port,
                              (app->cfg.write_handler ? OK_PARSE_WRITES : 0) |
                                  (app->cfg.service_listener ? OK_PARSE_SERVICE : 0) |
                                  (app->cfg.service_listener == OK_SERVICE_BROWSER ? OK_PARSE_BROWSER : 0),
                              req);
    if (st) { reply_error(app, c, st, req->is_head, now); return 0; }
    if (app->service_keepalive && req->keepalive_req &&
        c->ka_reqs < OK_KEEPALIVE_MAX_REQUESTS) {
        if (req->body_mode == OK_BODY_NONE && c->in_len == head_len)
            c->keepalive = 1;
        else if (req->body_mode == OK_BODY_LENGTH &&
                 (unsigned long long)(c->in_len - head_len) <= req->content_length)
            c->keepalive = 1;
    }
    if (req->is_write) return start_write(app, c, slot, head_len, now);
    /* Service listener: GET/HEAD go to the file backend too (no routes or
     * assets exist there). */
    if (app->cfg.service_listener) h = app->cfg.write_handler;
    for (size_t i = 0; i < app->cfg.route_count && !h; i++)
        if (strcmp(app->cfg.routes[i].path, req->path) == 0) h = app->cfg.routes[i].handler;
    if (!h) {
        path = strcmp(req->path, "/") == 0 ? "/index.html" : req->path;
        for (size_t i = 0; i < app->cfg.asset_count; i++) {
            const ok_asset *a = &app->cfg.assets[i];
            if (strcmp(a->path, path) == 0) {
                reply(app, c, 200, a->mime, a->data, a->size, 0, req->is_head, NULL, now);
                return 0;
            }
        }
        h = app->cfg.fallback;
    }
    if (!h) { reply_error(app, c, 404, req->is_head, now); return 0; }
    if (app->nthreads) { start_job(app, c, slot, h, req, now); return 0; }
    ok__res_reset(&app->res);
    rc = h(req, &app->res, app->cfg.user);
    finish_handler(app, c, &app->res, rc, req->is_head, now, 0);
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
        if (c->state == C_IDLE) app->nidle--;
        c->state = 0; /* peer gone before a full request */
        return 0;
    }
    if (n < 0) return 0;
    if (c->state == C_IDLE) {
        app->nidle--;
        c->state = C_READ;
        c->deadline = now + app->cfg.timeout_ms; /* fresh header deadline */
    }
    c->in_len += (size_t)n;
    for (size_t i = old ? old - 1 : 0; i < c->in_len; i++) {
        if (c->in[i] == '\0' || (c->in[i] == '\n' && (i == 0 || c->in[i - 1] != '\r'))) {
            reply_error(app, c, 400, head_method(c), now); /* fail fast on bare LF / NUL */
            return 0;
        }
        if (i >= 3 && memcmp(c->in + i - 3, "\r\n\r\n", 4) == 0) {
            int ran = dispatch(app, c, slot, i + 1, now);
            if (ran && (c->state == C_WRITE || c->state == C_SSE || c->state == C_STREAM))
                c->deadline = now_ms() + app->cfg.timeout_ms; /* handler time is not write time */
            return ran;
        }
    }
    if (c->in_len == sizeof c->in)
        reply_error(app, c, memchr(c->in, '\n', c->in_len) ? 431 : 414, head_method(c), now);
    return 0;
}

/* Rearm a kept-alive connection after normal C_WRITE completion: release
 * response ownership, reset all per-request state and fd sentinels, and
 * preserve only socket fd, accepted peer and request counter. */
static void rearm_conn(ok_app *app, conn *c, long long now)
{
    int fd = c->fd;
    unsigned ka_reqs = c->ka_reqs;
    char peer[sizeof c->peer];
    memcpy(peer, c->peer, sizeof peer);
    conn_release(app, c);
    memset(c, 0, offsetof(conn, in));
    c->fd = fd;
    c->ka_reqs = ka_reqs;
    memcpy(c->peer, peer, sizeof c->peer);
    c->spool = c->ffd = c->sfd = -1;
    c->req.body_fd = -1;
    c->state = C_IDLE;
    c->deadline = now + app->idle_ms;
    app->nidle++;
}

/* The response is complete: half-close and drain so unread client bytes do
 * not turn into an RST that could destroy the response in flight. */
static void end_response(ok_app *app, conn *c, int stopping)
{
    conn_release(app, c);
    shutdown(c->fd, SHUT_WR);
    c->state = stopping ? 0 : C_LINGER;
    c->deadline = now_ms() + (app->cfg.timeout_ms < LINGER_MS ? app->cfg.timeout_ms : LINGER_MS);
}

/* Too late to touch this reply: its deadline passed without stream progress,
 * or (stopping) the drain ended. Reads the clock itself. */
static int write_late(const ok_app *app, conn *c, int stopping, long long drain_until, long long *now)
{
    long long t = now_ms();
    *now = t;
    return (t >= c->deadline && !stream_moving(app, c, t)) || (stopping && t >= drain_until);
}

#if defined(__linux__)
#define USE_SENDFILE(c) (!(c)->no_sendfile)
#else
#define USE_SENDFILE(c) 0
#endif

#if defined(__linux__)
/* sendfile(2) raises SIGPIPE when the peer closed the socket (it has no
 * MSG_NOSIGNAL flag), including on a partial positive return if the peer
 * disconnects mid-call. Block SIGPIPE on the loop thread for this call and
 * consume any SIGPIPE we caused while preserving any prior pending SIGPIPE,
 * leaving the process disposition and caller's thread mask untouched. On
 * signal-mask failure, decline sendfile with EOPNOTSUPP so the caller falls
 * back to pread + send(MSG_NOSIGNAL). */
static ssize_t sendfile_nosigpipe(int out_fd, int in_fd, off_t *off, size_t count)
{
    sigset_t pipe_set, old, pend;
    int already, was_pending = 0, saved_errno;
    ssize_t n;
    if (sigemptyset(&pipe_set) != 0 || sigaddset(&pipe_set, SIGPIPE) != 0 ||
        pthread_sigmask(SIG_BLOCK, &pipe_set, &old) != 0) {
        errno = EOPNOTSUPP;
        return -1;
    }
    already = sigismember(&old, SIGPIPE) == 1;
    if (already) {
        sigemptyset(&pend);
        if (sigpending(&pend) != 0) {
            errno = EOPNOTSUPP;
            return -1;
        }
        was_pending = sigismember(&pend, SIGPIPE) == 1;
    }
    n = sendfile(out_fd, in_fd, off, count);
    saved_errno = errno;
    if (!was_pending &&
        ((n < 0 && saved_errno != EAGAIN && saved_errno != EWOULDBLOCK) ||
         (n >= 0 && (size_t)n < count))) {
        struct timespec zero = { 0, 0 };
        while (sigtimedwait(&pipe_set, NULL, &zero) < 0 && errno == EINTR) {}
    }
    if (!already) (void)pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = saved_errno;
    return n;
}

#if defined(SPLICE_F_NONBLOCK) && defined(FIONREAD)
/* Zero-copy splice(2) from a pipe to a socket with the same per-call SIGPIPE
 * containment as sendfile_nosigpipe(). */
static ssize_t splice_nosigpipe(int in_fd, int out_fd, size_t count)
{
    sigset_t pipe_set, old, pend;
    int already, was_pending = 0, saved_errno;
    ssize_t n;
    if (sigemptyset(&pipe_set) != 0 || sigaddset(&pipe_set, SIGPIPE) != 0 ||
        pthread_sigmask(SIG_BLOCK, &pipe_set, &old) != 0) {
        errno = EOPNOTSUPP;
        return -1;
    }
    already = sigismember(&old, SIGPIPE) == 1;
    if (already) {
        sigemptyset(&pend);
        if (sigpending(&pend) != 0) {
            errno = EOPNOTSUPP;
            return -1;
        }
        was_pending = sigismember(&pend, SIGPIPE) == 1;
    }
    n = splice(in_fd, NULL, out_fd, NULL, count, SPLICE_F_MOVE | SPLICE_F_NONBLOCK);
    saved_errno = errno;
    if (!was_pending &&
        ((n < 0 && saved_errno != EAGAIN && saved_errno != EWOULDBLOCK) ||
         (n >= 0 && (size_t)n < count))) {
        struct timespec zero = { 0, 0 };
        while (sigtimedwait(&pipe_set, NULL, &zero) < 0 && errno == EINTR) {}
    }
    if (!already) (void)pthread_sigmask(SIG_SETMASK, &old, NULL);
    errno = saved_errno;
    return n;
}
#endif
#endif

/* Sends at most WRITE_BURST bytes, and neither sends nor reads file data at
 * or after the connection's deadline or (stopping) the drain end: the clock
 * is read right before every send, sendfile and pread, so time spent elsewhere
 * in the batch cannot stretch either bound. Small files are coalesced after
 * the reply head in out[]; larger files stream with sendfile(2) on Linux (zero
 * copy, caller's fd offset untouched) and OK_IO_BUF pread/send elsewhere.
 * Static/heap bodies coalesce with the head via sendmsg(2). */
static void on_write(ok_app *app, conn *c, int stopping, long long drain_until)
{
    size_t burst = 0;
    for (;;) {
        long long t;
        if (c->out_off >= c->out_len && c->body_off >= c->body_len &&
            (c->ffd < 0 || c->fleft <= 0))
            break;
        if (burst >= WRITE_BURST) {
            stream_flush_mark(app, c, now_ms());
            return; /* rest on the next POLLOUT */
        }
        if (write_late(app, c, stopping, drain_until, &t)) {
            c->state = 0; /* too late: cut off, nothing more read or sent */
            return;
        }
        /* Coalesce a small file directly after the head in out[] (single send). */
        if (c->out_off == 0 && c->out_len > 0 && c->ffd >= 0 && c->fleft > 0 &&
            c->fleft <= (long long)(sizeof c->out - c->out_len)) {
            size_t want = (size_t)c->fleft;
            ssize_t r;
            do r = pread(c->ffd, c->out + c->out_len, want, (off_t)c->foff);
            while (r < 0 && errno == EINTR);
            if (r <= 0) {
                c->state = 0;
                return;
            }
            c->out_len += (size_t)r;
            c->foff += r;
            c->fleft -= r;
            if (c->fleft == 0) {
                close(c->ffd);
                c->ffd = -1;
            }
            continue; /* re-check write_late() before sending */
        }
        /* Scatter-gather head (out[]) + static/heap body (body[]) in one call. */
        if (c->out_off < c->out_len && c->body_off < c->body_len) {
            size_t oleft = c->out_len - c->out_off;
            size_t bleft = c->body_len - c->body_off;
            size_t budget = WRITE_BURST - burst;
            struct iovec iov[2];
            struct msghdr msg;
            ssize_t n;
            if (oleft > budget) oleft = budget;
            budget -= oleft;
            if (bleft > budget) bleft = budget;
            iov[0].iov_base = c->out + c->out_off;
            iov[0].iov_len = oleft;
            iov[1].iov_base = (void *)(uintptr_t)(c->body + c->body_off);
            iov[1].iov_len = bleft;
            memset(&msg, 0, sizeof msg);
            msg.msg_iov = iov;
            msg.msg_iovlen = bleft ? 2 : 1;
            n = sendmsg(c->fd, &msg, SEND_FLAGS);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    stream_flush_mark(app, c, t);
                    return;
                }
                c->state = 0;
                return;
            }
            burst += (size_t)n;
            if (c->stream) sent_progress(app, c, (size_t)n, t);
            if ((size_t)n <= oleft) {
                c->out_off += (size_t)n;
            } else {
                c->out_off += oleft;
                c->body_off += (size_t)n - oleft;
            }
            continue;
        }
        /* Portable path (non-Linux or sendfile fallback): coalesce the reply
         * head in out[] with the first file chunk via sendmsg(2), so the head
         * never leaves as a standalone small TCP packet. */
        if (c->out_off < c->out_len && c->body_off >= c->body_len &&
            c->ffd >= 0 && c->fleft > 0 && !USE_SENDFILE(c)) {
            size_t oleft = c->out_len - c->out_off;
            size_t want = WRITE_BURST - burst;
            ssize_t r, n;
            struct iovec iov[2];
            struct msghdr msg;
            if (want > oleft) want -= oleft;
            else want = 0;
            if (want > OK_IO_BUF) want = OK_IO_BUF;
            if ((unsigned long long)c->fleft < (unsigned long long)want)
                want = (size_t)c->fleft;
            if (want > 0) {
                r = pread(c->ffd, app->io_buf, want, (off_t)c->foff);
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) {
                    c->state = 0;
                    return;
                }
                if (write_late(app, c, stopping, drain_until, &t)) {
                    c->state = 0;
                    return;
                }
                iov[0].iov_base = c->out + c->out_off;
                iov[0].iov_len = oleft;
                iov[1].iov_base = app->io_buf;
                iov[1].iov_len = (size_t)r;
                memset(&msg, 0, sizeof msg);
                msg.msg_iov = iov;
                msg.msg_iovlen = 2;
                n = sendmsg(c->fd, &msg, SEND_FLAGS);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        stream_flush_mark(app, c, t);
                        return;
                    }
                    c->state = 0;
                    return;
                }
                burst += (size_t)n;
                if (c->stream) sent_progress(app, c, (size_t)n, t);
                if ((size_t)n <= oleft) {
                    c->out_off += (size_t)n;
                } else {
                    size_t fsent = (size_t)n - oleft;
                    c->out_off += oleft;
                    c->foff += (long long)fsent;
                    c->fleft -= (long long)fsent;
                }
                continue;
            }
        }
        /* Send remaining out[] or body[]. */
        if (c->out_off < c->out_len || c->body_off < c->body_len) {
            const char *p;
            size_t left;
            int sflags = SEND_FLAGS;
            ssize_t n;
            if (c->out_off < c->out_len) {
                p = c->out + c->out_off;
                left = c->out_len - c->out_off;
            } else {
                p = (const char *)c->body + c->body_off;
                left = c->body_len - c->body_off;
            }
            if (left > WRITE_BURST - burst) left = WRITE_BURST - burst;
#if defined(__linux__) && defined(MSG_MORE)
            if (c->out_off < c->out_len && c->ffd >= 0 && c->fleft > 0 &&
                !c->no_sendfile && left == c->out_len - c->out_off)
                sflags |= MSG_MORE;
#endif
            n = send(c->fd, p, left, sflags);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    stream_flush_mark(app, c, t);
                    return;
                }
                c->state = 0;
                return;
            }
            burst += (size_t)n;
            if (c->stream) sent_progress(app, c, (size_t)n, t);
            if (c->out_off < c->out_len) c->out_off += (size_t)n;
            else c->body_off += (size_t)n;
            continue;
        }
        /* Stream file data from c->ffd at c->foff (caller's fd offset untouched). */
#if defined(__linux__)
        if (!c->no_sendfile) {
            size_t want = WRITE_BURST - burst;
            off_t off = (off_t)c->foff;
            ssize_t n;
            if ((unsigned long long)c->fleft < (unsigned long long)want)
                want = (size_t)c->fleft;
            n = sendfile_nosigpipe(c->fd, c->ffd, &off, want);
            if (n > 0) {
                c->foff += n;
                c->fleft -= n;
                burst += (size_t)n;
                if (c->stream) sent_progress(app, c, (size_t)n, t);
                continue;
            }
            if (n == 0) { /* shrunk before Content-Length bytes */
                c->state = 0;
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                stream_flush_mark(app, c, t);
                return;
            }
            if (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
                || errno == ENOTSUP
#endif
            ) {
                c->no_sendfile = 1;
                continue;
            } else {
                c->state = 0;
                return;
            }
        }
#endif
        /* Portable pread + send via shared OK_IO_BUF. */
        {
            size_t want = WRITE_BURST - burst, off = 0;
            ssize_t r;
            if (want > OK_IO_BUF) want = OK_IO_BUF;
            if ((unsigned long long)c->fleft < (unsigned long long)want)
                want = (size_t)c->fleft;
            r = pread(c->ffd, app->io_buf, want, (off_t)c->foff);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { /* shrunk or I/O error: Content-Length cannot be kept */
                c->state = 0;
                return;
            }
            while (off < (size_t)r) {
                ssize_t n;
                if (write_late(app, c, stopping, drain_until, &t)) {
                    c->state = 0;
                    return;
                }
                n = send(c->fd, app->io_buf + off, (size_t)r - off, SEND_FLAGS);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        stream_flush_mark(app, c, t);
                        return;
                    }
                    c->state = 0;
                    return;
                }
                off += (size_t)n;
                c->foff += n;
                c->fleft -= n;
                burst += (size_t)n;
                if (c->stream) sent_progress(app, c, (size_t)n, t);
            }
        }
    }
    if (c->keepalive && !stopping && !stop_pending(app) && app->nidle < app->idle_cap)
        rearm_conn(app, c, now_ms());
    else
        end_response(app, c, stopping);
}

/* C_SSE: flush out[], then refill it from the event source, until the
 * socket or the source would block. The source is read only while out[] is
 * empty, so a slow client throttles the producer through the full pipe.
 * Idle (source empty, nothing pending): no deadline. Backlogged: a progress
 * window like file replies, so a client that stops reading is cut. EOF
 * from the producer ends the response. */
static void sse_pump(ok_app *app, conn *c)
{
    size_t burst = 0;
    while (c->state == C_SSE) {
        long long t = now_ms();
        ssize_t n;
        if (c->out_off < c->out_len) {
            n = send(c->fd, c->out + c->out_off, c->out_len - c->out_off, SEND_FLAGS);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) stream_flush_mark(app, c, t);
                else c->state = 0;
                return; /* EAGAIN: wait for POLLOUT, the window runs */
            }
            c->out_off += (size_t)n;
            sent_progress(app, c, (size_t)n, t);
            continue;
        }
        c->out_off = c->out_len = 0;
        if (c->sfd < 0) {
            end_response(app, c, 0);
            return;
        }
        if (burst >= SSE_BURST) { /* fairness; poll comes back for the rest */
            c->deadline = LLONG_MAX;
            c->mark_dirty = 0;
            return;
        }
        n = read(c->sfd, c->out, sizeof c->out);
        if (n > 0) {
            if (c->deadline == LLONG_MAX) stream_window(app, c, t); /* idle -> busy */
            c->out_len = (size_t)n;
            burst += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            c->deadline = LLONG_MAX; /* idle: a quiet stream may last forever */
            c->mark_dirty = 0;
            return;
        } else { /* EOF or error: the stream is over */
            close(c->sfd);
            c->sfd = -1;
            if (c->sse_counted) {
                app->nsse--;
                c->sse_counted = 0;
            }
        }
    }
}

/* C_STREAM: fixed-length async stream from pipe or AF_UNIX socketpair.
 * Sends the head (and any buffered chunk) from out[], then transfers at most
 * c->sleft bytes using zero-copy splice(2) on Linux pipes or bounded read()
 * into out[] elsewhere. Never buffers more than sizeof c->out per conn, never
 * reads past c->sleft (closing c->sfd once satisfied so excess producer writes
 * get EPIPE), and aborts cleanly on premature EOF, error or progress timeout. */
static void stream_pump(ok_app *app, conn *c, int stopping, long long drain_until)
{
    size_t burst = 0;
    while (c->state == C_STREAM) {
        long long t;
        if (c->out_off >= c->out_len && (c->sfd < 0 || c->sleft == 0)) {
            end_response(app, c, stopping);
            return;
        }
        if (burst >= WRITE_BURST) {
            c->stream_wait = SW_OUT;
            stream_flush_mark(app, c, now_ms());
            return; /* fairness: rest on the next poll turn */
        }
        if (write_late(app, c, stopping, drain_until, &t)) {
            c->state = 0;
            return;
        }
        if (c->out_off < c->out_len) {
            size_t left = c->out_len - c->out_off;
            ssize_t n;
            if (left > WRITE_BURST - burst) left = WRITE_BURST - burst;
            n = send(c->fd, c->out + c->out_off, left, SEND_FLAGS);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    c->stream_wait = SW_OUT;
                    stream_flush_mark(app, c, t);
                    return;
                }
                c->state = 0;
                return;
            }
            c->out_off += (size_t)n;
            burst += (size_t)n;
            sent_progress(app, c, (size_t)n, t);
            if (c->out_off >= c->out_len) c->out_off = c->out_len = 0;
            continue;
        }
        c->out_off = c->out_len = 0;
#if defined(__linux__) && defined(SPLICE_F_NONBLOCK) && defined(FIONREAD)
        if (!c->no_splice) {
            size_t want = WRITE_BURST - burst;
            ssize_t n;
            if (c->sleft < (unsigned long long)want) want = (size_t)c->sleft;
            n = splice_nosigpipe(c->sfd, c->fd, want);
            if (n > 0) {
                c->sleft -= (unsigned long long)n;
                burst += (size_t)n;
                sent_progress(app, c, (size_t)n, t);
                if (c->sleft == 0) {
                    close(c->sfd);
                    c->sfd = -1;
                }
                continue;
            }
            if (n == 0) { /* short stream: EOF before Content-Length bytes */
                c->state = 0;
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                int avail = 0;
                if (ioctl(c->sfd, FIONREAD, &avail) != 0) {
                    c->no_splice = 1;
                    continue;
                }
                c->stream_wait = avail > 0 ? SW_OUT : SW_IN;
                stream_flush_mark(app, c, t);
                return;
            }
            if (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
                || errno == ENOTSUP
#endif
            ) {
                c->no_splice = 1;
                continue;
            }
            c->state = 0;
            return;
        }
#endif
        {
            size_t want = sizeof c->out;
            ssize_t n;
            if (want > WRITE_BURST - burst) want = WRITE_BURST - burst;
            if (c->sleft < (unsigned long long)want) want = (size_t)c->sleft;
            n = read(c->sfd, c->out, want);
            if (n > 0) {
                c->out_len = (size_t)n;
                c->out_off = 0;
                c->sleft -= (unsigned long long)n;
                if (c->sleft == 0) {
                    close(c->sfd);
                    c->sfd = -1;
                }
                continue;
            }
            if (n == 0) { /* short stream: EOF before Content-Length bytes */
                c->state = 0;
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                c->stream_wait = SW_IN;
                stream_flush_mark(app, c, t);
                return;
            }
            c->state = 0;
            return;
        }
    }
}

/* C_SSE waiting on source: the socket is readable. A client never sends
 * during the reply, so EOF/error means it left; junk is drained (bounded). */
static void sse_peer(conn *c)
{
    char buf[4096];
    ssize_t n = recv(c->fd, buf, sizeof buf, 0);
    if (n > 0) c->drained += (size_t)n;
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
        c->drained > LINGER_MAX)
        c->state = 0;
}

/* C_STREAM waiting on source: a client may legitimately shutdown(SHUT_WR)
 * after sending its request and still read the fixed-length reply. Drain
 * bounded junk, stop polling POLLIN after peer FIN to avoid a busy loop,
 * and close on socket error, hangup or excess junk. */
static void stream_peer(conn *c, short revents)
{
    if (revents & (POLLERR | POLLNVAL)) {
        c->state = 0;
        return;
    }
#if defined(__APPLE__)
    /* On Darwin, poll(2) sets POLLHUP on a legitimate TCP half-close
     * (shutdown(SHUT_WR)) as well as on RST; check SO_ERROR to drop RSTs
     * while letting half-closed HTTP/1.1 clients finish receiving the body. */
    if (revents & POLLHUP) {
        int err = 0;
        socklen_t el = sizeof err;
        if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err != 0) {
            c->state = 0;
            return;
        }
    }
#else
    if (revents & POLLHUP) {
        c->state = 0;
        return;
    }
#endif
    if (c->peer_eof) return;
    char buf[4096];
    ssize_t n = recv(c->fd, buf, sizeof buf, 0);
    if (n > 0) {
        c->drained += (size_t)n;
        if (c->drained > LINGER_MAX) c->state = 0;
    } else if (n == 0) {
        c->peer_eof = 1;
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        c->state = 0;
    }
}

/* After a read produced a reply: try to send at once; usually completes. */
static void kick(ok_app *app, conn *c, int stopping, long long drain_until)
{
    if (c->state == C_WRITE) on_write(app, c, stopping, drain_until);
    else if (c->state == C_SSE) sse_pump(app, c);
    else if (c->state == C_STREAM) stream_pump(app, c, stopping, drain_until);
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
    /* Formatted lazily on first rejection (method unknown: bodyless 503). */
    char busy[OK_HEAD_MAX];
    size_t busy_len = 0;
    for (int k = 0; k < ACCEPT_BURST; k++) {
        size_t i;
        conn *c;
        struct sockaddr_in sa;
        socklen_t sl = sizeof sa;
#if defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
        int fd = accept4(app->lfd, (struct sockaddr *)&sa, &sl, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
        int fd = accept(app->lfd, (struct sockaddr *)&sa, &sl); /* flags set just below */
#endif
        if (fd < 0) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
                app->accept_pause = now + 100; /* avoid spinning on a readable listener */
            return;
        }
#if !(defined(__linux__) && defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK))
        if (set_flags(fd) < 0) { close(fd); continue; }
#endif
#ifdef SO_NOSIGPIPE
        {
            int one = 1;
            if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) < 0) {
#ifndef MSG_NOSIGNAL
                close(fd);
                continue;
#endif
            }
        }
#endif
#ifdef TCP_NODELAY
        {
            int one = 1;
            (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        }
#endif
        if (app->nconns >= app->cfg.max_clients && app->nidle > 0) {
            size_t victim = app->hi;
            for (size_t j = 0; j < app->hi; j++) {
                conn *ic = app->conns[j];
                if (ic && ic->state == C_IDLE &&
                    (victim == app->hi || ic->deadline < app->conns[victim]->deadline))
                    victim = j;
            }
            if (victim < app->hi) conn_close(app, victim);
        }
        if (app->nconns >= app->cfg.max_clients || !(c = malloc(sizeof *c))) {
            if (!busy_len)
                busy_len = ok__head_ex(busy, sizeof busy, 503, "text/plain; charset=utf-8", 0, NULL,
                                       head_flags(&app->cfg));
            ssize_t r = send(fd, busy, busy_len, SEND_FLAGS);
            (void)r;
            close(fd);
            continue;
        }
        for (i = 0; app->conns[i]; i++) {}
        memset(c, 0, offsetof(conn, in));
        c->fd = fd;
        c->state = C_READ;
        c->deadline = now + app->cfg.timeout_ms;
        c->spool = c->ffd = c->sfd = -1;
        /* The listener is AF_INET; anything else (or a truncated address)
         * leaves the peer "" rather than guessing. */
        if (sl < sizeof sa || sa.sin_family != AF_INET ||
            !inet_ntop(AF_INET, &sa.sin_addr, c->peer, sizeof c->peer))
            c->peer[0] = '\0';
        app->conns[i] = c;
        app->nconns++;
        if (i + 1 > app->hi) app->hi = i + 1;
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
                finish_handler(app, c, &d->res, d->rc, d->req.is_head, t, stopping); /* fresh window */
                if (stopping && c->state == C_SSE) c->state = 0; /* no new streams while stopping */
                kick(app, c, stopping, drain_until);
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
    /* Idle/partial requests, uploads, lingering clients and event streams go
     * now (their producers see EPIPE); finite replies being written get the drain. */
    for (size_t i = 0; i < app->cfg.max_clients; i++) {
        conn *c = app->conns[i];
        if (c && c->state != C_WRITE && c->state != C_STREAM && !(c->state == C_WORK && c->job))
            conn_close(app, i);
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
    app->started = 1;
#if !defined(MSG_NOSIGNAL) && !defined(SO_NOSIGPIPE)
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
        size_t n = 0, first, hi = app->hi;
        long long now = now_ms(), next = -1;
        int rc, timeout, lk = -1, dk = -1;

        if (stopping && (app->nconns == 0 || now >= drain_until)) break;

        /* Expire deadlines (C_WORK has none: handlers bound their own time). */
        for (size_t i = 0; i < hi; i++) {
            conn *c = app->conns[i];
            if (!c || c->deadline > now) continue;
            if ((c->state == C_WRITE || c->state == C_SSE || c->state == C_STREAM) &&
                stream_moving(app, c, now))
                continue; /* still draining a large socket buffer: new window */
            if (c->state == C_READ && c->in_len > 0 && !stopping)
                reply_error(app, c, 408, head_method(c), now);
            else if (c->state == C_BODY && !stopping)
                reply_error(app, c, 408, 0, now); /* too slow: the handler never runs */
            else conn_close(app, i);
        }
        hi = app->hi;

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
        for (size_t i = 0; i < hi; i++) {
            conn *c = app->conns[i];
            int pending;
            if (!c || c->state == C_WORK) continue;
            pending = (c->state == C_SSE && c->out_off < c->out_len) ||
                      (c->state == C_STREAM && (c->out_off < c->out_len || c->stream_wait == SW_OUT));
            app->pmap[n] = 2 * i; /* even: the client socket */
            app->pfd[n].fd = c->fd;
            app->pfd[n++].events = c->state == C_WRITE || pending ? POLLOUT
                                 : c->state == C_STREAM && c->peer_eof ? 0 : POLLIN;
            if ((c->state == C_SSE || c->state == C_STREAM) && !pending && c->sfd >= 0) {
                app->pmap[n] = 2 * i + 1; /* odd: its event/body source */
                app->pfd[n].fd = c->sfd;
                app->pfd[n++].events = POLLIN;
            }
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
            size_t i = app->pmap[k] / 2;
            int source = (int)(app->pmap[k] % 2);
            conn *c = app->conns[i];
            if (!app->pfd[k].revents || !c) continue; /* !c: closed by begin_stop or earlier */
            if (c->state == C_READ || c->state == C_IDLE || c->state == C_BODY) {
                /* A handler may have called ok_app_stop: honour it before
                 * reading any further connection of this batch. (Inline
                 * handlers only: with workers, reads never run one.) */
                int ran = c->state == C_BODY ? on_body(app, c, i) : on_read(app, c, i, now_ms());
                if (ran && (c->state == C_SSE || c->state == C_WRITE || c->state == C_STREAM))
                    c->deadline = now_ms() + app->cfg.timeout_ms;
                if (ran && !stopping && wake_drain(app)) {
                    stopping = 1;
                    drain_until = now_ms() + DRAIN_MS;
                    begin_stop(app); /* keeps c if it is now in C_WRITE or C_STREAM */
                    if (!app->conns[i]) continue;
                }
                kick(app, c, stopping, drain_until);
            } else if (c->state == C_WRITE) {
                on_write(app, c, stopping, drain_until);
            } else if (c->state == C_SSE) {
                if (source || c->out_off < c->out_len) sse_pump(app, c);
                else sse_peer(c);
            } else if (c->state == C_STREAM) {
                if (source || c->out_off < c->out_len || c->stream_wait == SW_OUT)
                    stream_pump(app, c, stopping, drain_until);
                else stream_peer(c, app->pfd[k].revents);
            } else if (!source) {
                on_linger(c);
            }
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
